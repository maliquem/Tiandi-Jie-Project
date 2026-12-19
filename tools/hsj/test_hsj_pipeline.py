"""Unit and integration tests for the hsj v1.06E extraction, codecs, fonts, and corpus pipeline."""

from __future__ import annotations

import hashlib
import io
import json
import re
import struct
import tempfile
import unittest
import zlib
from pathlib import Path

from unittest import mock

from tools.hsj.cli import cmd_merge_export, cmd_repack, cmd_validate, cmd_verify_roundtrip, main as cli_main
from tools.hsj.dat_codec import discover_vfs_dat_files, is_vfs_dat_bytes, pack_dat_bytes, parse_dat_bytes
from tools.hsj.enc_codec import (
    ENC_SCHEMAS,
    decode_enc_bytes,
    encode_enc_bytes,
    extract_enc_bytes,
    repack_enc_and_dat_bytes,
)
from tools.hsj.exe_strings import _va_to_file_offset, inspect_rpg_exe, verify_and_extract_exe_strings
from tools.hsj.extract_discs import (
    SECTOR_SIZE,
    USER_SECTOR_SIZE,
    WiseFileRecord,
    _decode_wise_record_bytes,
    _detect_single_exe_wise_delta,
    detect_sector_mode,
    find_wise_script_from_head,
    iter_iso_extent_chunks,
    list_disc_files,
    parse_wise_manifest,
    read_iso_extent,
)
from tools.hsj.font_tool import EXPECTED_GLYPHS, FONT_SPECS, export_font_assets, inspect_font
from tools.hsj.msg_codec import (
    decode_line_bytes,
    discover_live_msg_sources,
    encode_line_text,
    pack_lis_bytes,
    pack_msg_bytes,
    parse_eve_speakers,
    parse_lis_bytes,
    parse_msg_bytes,
)
from tools.hsj.wordwrap import measure_line_px, validate_entry_budget, wrap_english_msg

REPO_ROOT = Path(__file__).resolve().parents[2]
_WORK_HSJ_CANDIDATES = [
    REPO_ROOT / "work" / "hsj",
    Path(r"C:\src\Tiandi Jie Project-hsj\work\hsj"),
]
_WORK_HSJ = next((p for p in _WORK_HSJ_CANDIDATES if (p / "game" / "Multimedia" / "Sys" / "Sys.DAT").is_file()), _WORK_HSJ_CANDIDATES[0])
GAME_DIR = _WORK_HSJ / "game"
MANIFEST_PATH = _WORK_HSJ / "extract_manifest.json"
_CORPUS_CANDIDATES = [
    REPO_ROOT / "traducao" / "hsj" / "extracted" / "corpus.jsonl",
    Path(r"C:\src\Tiandi Jie Project-hsj\traducao\hsj\extracted\corpus.jsonl"),
]
CORPUS_PATH = next((p for p in _CORPUS_CANDIDATES if p.is_file()), _CORPUS_CANDIDATES[0])
WIDTHS_PATH = REPO_ROOT / "traducao" / "hsj" / "font_widths.json"


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class HsjUnitTests(unittest.TestCase):
    def test_msg_line_tags_roundtrip(self) -> None:
        sample = "Hello =bWorld=0!\nSlow/s.../n Yes/z\nOpt1/t\nOpt2/t/q<VAR:2>"
        enc = encode_line_text(sample, has_terminator=True)
        self.assertTrue(enc.endswith(b"\x00\x02"))
        self.assertIn(b"\x00\x01", enc)
        dec, has_term = decode_line_bytes(enc)
        self.assertTrue(has_term)
        self.assertEqual(dec, sample)

    def test_enc_xor_255_period_and_sync(self) -> None:
        # Verify period is 255 (NOT 256): index 255 wraps back to key 0!
        plain = bytes(range(256)) * 2
        enc = encode_enc_bytes(plain)
        self.assertEqual(enc[0], plain[0] ^ 0)
        self.assertEqual(enc[254], plain[254] ^ 254)
        self.assertEqual(enc[255], plain[255] ^ 0)
        self.assertEqual(enc[256], plain[256] ^ 1)
        self.assertEqual(decode_enc_bytes(enc), plain)

    def test_wordwrap_zero_width_tags_and_budget(self) -> None:
        # All hsj inline tags must contribute 0 px to rendered line width
        self.assertEqual(measure_line_px("=b=r=0/s/n/t/q/z#c00FF00"), 0)
        self.assertEqual(measure_line_px("=bHello=0 /sWorld/n"), measure_line_px("Hello World"))
        # Literal text starting with '/', '=' or after a tag must still be measured (not skipped as 0 px)
        self.assertEqual(measure_line_px("/Attack"), 70)
        self.assertEqual(measure_line_px("= 100"), 50)
        self.assertEqual(measure_line_px("=0/Yes"), 40)
        self.assertEqual(measure_line_px("yes/no", parse_tags=False), 60)
        wrapped = wrap_english_msg(
            "=bYin Qianyang=0 stepped onto the precipice overlooking the mist-veiled valley.",
            max_width_px=260,
        )
        for line in wrapped.split("\n"):
            self.assertLessEqual(measure_line_px(line), 260)

        issues = validate_entry_budget(
            "enc::test::r0000_name",
            "A" * 25,
            max_bytes=19,
            max_lines=1,
            is_msg=False,
        )
        self.assertTrue(any(i.kind == "max_bytes" for i in issues))
        enc_slash_issues = validate_entry_budget(
            "enc::test::r0001_name",
            "yes/no",
            max_width_px=50,
            max_lines=1,
            is_msg=False,
        )
        self.assertTrue(any(i.kind == "max_width_px" for i in enc_slash_issues))

    def test_msg_and_eve_bounds_and_stray_high_byte(self) -> None:
        # Stray high byte right before 0x00 0x02 terminator must preserve the terminator and round-trip
        raw = b"\xA1\x00\x02"
        txt, has_term = decode_line_bytes(raw)
        self.assertEqual(txt, "<RAW:A1>")
        self.assertTrue(has_term)
        self.assertEqual(encode_line_text(txt, has_terminator=has_term), raw)

        # Truncated .MSG header must raise ValueError (not struct.error)
        with self.assertRaises(ValueError):
            parse_msg_bytes(struct.pack("<II", 2, 40))

        # Truncated or out-of-bounds .EVE must return {} safely
        self.assertEqual(parse_eve_speakers(struct.pack("<II", 2, 40)), {})
        bad_eve = struct.pack("<II", 1, 24) + struct.pack("<4I", 24, 1, 0, 100) + struct.pack("<II", 0, 9999)
        self.assertEqual(parse_eve_speakers(bad_eve), {})

    def test_exe_va_to_file_offset_rejects_bss_tail(self) -> None:
        # Minimal PE32 with one section: RVA=0x1000, VSize=0x2000, RSize=0x200, ROff=0x200
        pe_off = 0x80
        opt_size = 0xE0
        buf = bytearray(0x600)
        buf[0:2] = b"MZ"
        struct.pack_into("<I", buf, 0x3C, pe_off)
        buf[pe_off : pe_off + 4] = b"PE\x00\x00"
        struct.pack_into("<H", buf, pe_off + 6, 1)  # NumberOfSections
        struct.pack_into("<H", buf, pe_off + 20, opt_size)
        struct.pack_into("<I", buf, pe_off + 24 + 28, 0x00400000)  # ImageBase
        sec_off = pe_off + 24 + opt_size
        buf[sec_off : sec_off + 5] = b".data"
        struct.pack_into("<IIII", buf, sec_off + 8, 0x2000, 0x1000, 0x200, 0x200)
        raw_pe = bytes(buf)

        self.assertEqual(_va_to_file_offset(raw_pe, 0x00401000), 0x200)
        self.assertEqual(_va_to_file_offset(raw_pe, 0x004011FF), 0x3FF)
        self.assertIsNone(_va_to_file_offset(raw_pe, 0x00401200))  # BSS tail (rsize <= rel < vsize)
        self.assertIsNone(_va_to_file_offset(raw_pe, 0x00402FFF))

    def test_extract_discs_iso_sector_mode_and_walk(self) -> None:
        def make_dir_rec(name: bytes, lba: int, size: int, flags: int) -> bytes:
            rec_len = 33 + len(name) + (0 if (33 + len(name)) % 2 == 0 else 1)
            rec = bytearray(rec_len)
            rec[0] = rec_len
            struct.pack_into("<I", rec, 2, lba)
            struct.pack_into("<I", rec, 10, size)
            rec[25] = flags
            rec[32] = len(name)
            rec[33 : 33 + len(name)] = name
            return bytes(rec)

        def write_sector(img: bytearray, lba: int, payload: bytes, data_off: int = 16) -> None:
            start = lba * SECTOR_SIZE + data_off
            img[start : start + len(payload)] = payload

        # Build synthetic 24-sector Mode 1 (+16 B) .mdf with PVD @ LBA 16, Term @ 17, Root @ 18, Subdir @ 19, File @ 20..22
        file_payload = bytes((i * 37) & 0xFF for i in range(5000))
        img = bytearray(24 * SECTOR_SIZE)

        pvd = bytearray(USER_SECTOR_SIZE)
        pvd[0:7] = b"\x01CD001\x01"
        pvd[40:49] = b"PLAY_DISC"
        struct.pack_into("<I", pvd, 158, 18)
        struct.pack_into("<I", pvd, 166, USER_SECTOR_SIZE)
        write_sector(img, 16, bytes(pvd))

        term = bytearray(USER_SECTOR_SIZE)
        term[0:6] = b"\xFFCD001"
        write_sector(img, 17, bytes(term))

        root_dir = (
            make_dir_rec(b"\x00", 18, USER_SECTOR_SIZE, 0x02)
            + make_dir_rec(b"\x01", 18, USER_SECTOR_SIZE, 0x02)
            + make_dir_rec(b"DATA", 19, USER_SECTOR_SIZE, 0x02)
        )
        write_sector(img, 18, root_dir)

        sub_dir = (
            make_dir_rec(b"\x00", 19, USER_SECTOR_SIZE, 0x02)
            + make_dir_rec(b"\x01", 18, USER_SECTOR_SIZE, 0x02)
            + make_dir_rec(b"TEST.BIN;1", 20, len(file_payload), 0x00)
        )
        write_sector(img, 19, sub_dir)
        for s_idx in range(3):
            chunk = file_payload[s_idx * USER_SECTOR_SIZE : (s_idx + 1) * USER_SECTOR_SIZE]
            write_sector(img, 20 + s_idx, chunk)

        self.assertEqual(detect_sector_mode(io.BytesIO(img)), 16)
        with self.assertRaises(ValueError):
            detect_sector_mode(io.BytesIO(b"\x00" * (20 * SECTOR_SIZE)))

        with tempfile.TemporaryDirectory() as td:
            mdf_path = Path(td) / "test.mdf"
            mdf_path.write_bytes(img)
            data_off, vol_id, files = list_disc_files(mdf_path)
            self.assertEqual(data_off, 16)
            self.assertEqual(vol_id, "PLAY_DISC")
            self.assertEqual(len(files), 1)
            self.assertEqual(files[0].path, "DATA/TEST.BIN")
            self.assertEqual(files[0].lba, 20)
            self.assertEqual(files[0].size, len(file_payload))

            with mdf_path.open("rb") as fp:
                self.assertEqual(read_iso_extent(fp, 16, 20, 0, len(file_payload)), file_payload)
                streamed = b"".join(iter_iso_extent_chunks(fp, 16, 20, 0, len(file_payload), chunk_size=1500))
                self.assertEqual(streamed, file_payload)

    def test_extract_discs_wise_script_manifest_and_decode(self) -> None:
        payload_plain = b"1.06e\r\n" * 16
        crc = zlib.crc32(payload_plain) & 0xFFFFFFFF
        co = zlib.compressobj(level=6, method=zlib.DEFLATED, wbits=-15)
        comp = co.compress(payload_plain) + co.flush()
        trailer = struct.pack("<I", crc)
        blob = comp + trailer

        # Build synthetic Wise script (> 4000 B) containing op=0 valid record + op=1 non-file record
        script = bytearray(b"\x00" * 4096)
        pre = bytearray(44)
        struct.pack_into("<H", pre, 0, 0)  # op == 0
        struct.pack_into("<IIII", pre, 4, 0, len(blob), 0, len(payload_plain))
        struct.pack_into("<I", pre, 40, crc)
        script.extend(pre)
        script.extend(b"%MAINDIR%\\Nascence\\Exe\\version.dat\x00")
        # Non-file op=1 record should be ignored
        pre_skip = bytearray(44)
        struct.pack_into("<H", pre_skip, 0, 1)
        struct.pack_into("<IIII", pre_skip, 4, 0, 10, 0, 10)
        script.extend(pre_skip)
        script.extend(b"%MAINDIR%\\Nascence\\ignored.txt\x00")

        co_s = zlib.compressobj(level=6, method=zlib.DEFLATED, wbits=-15)
        comp_script = co_s.compress(bytes(script)) + co_s.flush()
        stub = bytearray(0x3A20)
        marker = b"Initializing Wise Installation Wizard...\x00"
        stub.extend(marker)
        stub.extend(comp_script)
        delta_expected = len(stub) + 13
        stub.extend(b"\xAA" * 13)
        stub.extend(blob)

        extracted_script = find_wise_script_from_head(bytes(stub))
        self.assertEqual(extracted_script, bytes(script))

        recs = parse_wise_manifest(extracted_script, strip_prefix="nascence/")
        self.assertEqual(len(recs), 1)
        self.assertEqual(recs[0].rel_path, "Exe/version.dat")
        self.assertEqual(recs[0].uncomp_size, len(payload_plain))
        self.assertEqual(recs[0].crc32, crc)

        self.assertEqual(_detect_single_exe_wise_delta(bytes(stub), recs), delta_expected)
        self.assertEqual(_decode_wise_record_bytes(blob, recs[0]), payload_plain)
        # Stored uncompressed fallback + bad CRC rejection
        stored_rec = WiseFileRecord("a.bin", 0, len(payload_plain), len(payload_plain), len(payload_plain), crc, 0)
        self.assertEqual(_decode_wise_record_bytes(payload_plain, stored_rec), payload_plain)
        self.assertIsNone(_decode_wise_record_bytes(b"corrupted", stored_rec))

        # Path traversal in Wise manifest must be rejected
        bad_script = bytearray(44)
        struct.pack_into("<IIII", bad_script, 4, 0, 10, 0, 10)
        bad_script.extend(b"%MAINDIR%\\..\\evil.exe\x00")
        with self.assertRaises(ValueError):
            parse_wise_manifest(bytes(bad_script))

    def test_merge_export_atomic_and_duplicate_rejection(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            corpus_p = td_p / "corpus.jsonl"
            export_p = td_p / "en.json"
            out_p = td_p / "translations_en.jsonl"
            corpus_rows = [
                {"id": "lis::a::n001", "file": "a", "key": "n001", "source": "殷千煬", "target": ""},
                {"id": "lis::a::n002", "file": "a", "key": "n002", "source": "高皇君", "target": ""},
            ]
            corpus_p.write_text("\n".join(json.dumps(r, ensure_ascii=False) for r in corpus_rows) + "\n", encoding="utf-8")

            # Clean merge writes atomically and leaves no .tmp file
            export_p.write_text(
                json.dumps({"s1": {"lis::a::n001": "Yin Qianyang"}, "s2": {"lis::a::n002": "Gao Huangjun"}}),
                encoding="utf-8",
            )
            res = cmd_merge_export(export_p, corpus_p, out_p)
            self.assertEqual(res["scenes"], 2)
            self.assertEqual(res["rows"], 2)
            self.assertFalse(out_p.with_suffix(".jsonl.tmp").exists())
            merged = [json.loads(l) for l in out_p.read_text(encoding="utf-8").splitlines() if l.strip()]
            self.assertEqual([m["target"] for m in merged], ["Yin Qianyang", "Gao Huangjun"])

            # Duplicate line_id across scenes must raise and leave previous output intact
            dup_p = td_p / "dup.json"
            dup_p.write_text(
                json.dumps({"s1": {"lis::a::n001": "A"}, "s2": {"lis::a::n001": "B"}}),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                cmd_merge_export(dup_p, corpus_p, out_p)
            after_err = [json.loads(l) for l in out_p.read_text(encoding="utf-8").splitlines() if l.strip()]
            self.assertEqual([m["target"] for m in after_err], ["Yin Qianyang", "Gao Huangjun"])

            # Unknown line_id must raise
            unk_p = td_p / "unk.json"
            unk_p.write_text(json.dumps({"s1": {"lis::a::n999": "Ghost"}}), encoding="utf-8")
            with self.assertRaises(ValueError):
                cmd_merge_export(unk_p, corpus_p, out_p)

            # Intra-scene duplicate JSON key must raise
            intra_p = td_p / "intra_dup.json"
            intra_p.write_text('{"s1": {"lis::a::n001": "A", "lis::a::n001": "B"}}', encoding="utf-8")
            with self.assertRaises(ValueError):
                cmd_merge_export(intra_p, corpus_p, out_p)

            # Non-string, empty, or whitespace-only translation must raise
            for bad_name, bad_val in (("null_val.json", "null"), ("empty_val.json", '""'), ("ws_val.json", '"   "')):
                bad_p = td_p / bad_name
                bad_p.write_text(f'{{"s1": {{"lis::a::n001": {bad_val}}}}}', encoding="utf-8")
                with self.assertRaises(ValueError):
                    cmd_merge_export(bad_p, corpus_p, out_p)

            # Failed atomic replace must clean up .tmp file
            with mock.patch.object(Path, "replace", side_effect=PermissionError("locked")):
                with self.assertRaises(PermissionError):
                    cmd_merge_export(export_p, corpus_p, out_p)
            self.assertFalse(out_p.with_suffix(".jsonl.tmp").exists())


@unittest.skipUnless(GAME_DIR.exists(), "work/hsj/game not extracted")
class HsjGameDataIntegrationTests(unittest.TestCase):
    def test_extraction_manifest_and_version_106e(self) -> None:
        self.assertTrue(MANIFEST_PATH.exists(), "extract_manifest.json missing")
        m = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
        self.assertEqual(m["version"], "1.06e")
        self.assertEqual(m["wise_files_total"], 465)
        self.assertEqual(m["wise_bytes_total"], 1_595_495_750)
        self.assertEqual(m["cd4_files_on_disc"], 198)
        self.assertEqual(m["patch106e_files_total"], 251)
        ver = (GAME_DIR / "Exe" / "version.dat").read_text(encoding="ascii").strip()
        self.assertEqual(ver, "1.06e")

    def test_starforce_audit_and_backup(self) -> None:
        info = inspect_rpg_exe(GAME_DIR / "Exe" / "Rpg.exe")
        self.assertTrue(info["is_starforce_protected"])
        self.assertEqual(info["size"], 649_728)
        self.assertEqual(info["entry_va"], "0x009BD000")
        self.assertEqual(info["start_stub_bytes"], "68 4a 30 6a 10 ff 25 30 d1 9b 00")
        self.assertEqual(verify_and_extract_exe_strings(GAME_DIR / "Exe" / "Rpg.exe"), [])
        self.assertTrue((GAME_DIR / "Exe" / "Rpg_sforce_orig.exe").exists())

    def test_full_lossless_roundtrip_all_formats(self) -> None:
        counts, failures = cmd_verify_roundtrip(GAME_DIR)
        self.assertEqual(failures, [], f"Round-trip failures: {failures[:5]}")
        self.assertEqual(counts["loose_msg"], 225)
        self.assertEqual(counts["packed_msg"], 227)
        self.assertEqual(counts["lis_and_lst"], 2)
        self.assertEqual(counts["vfs_dat"], 243)
        self.assertEqual(counts["enc_raw"], 19)
        self.assertEqual(counts["enc_dat_pairs_synced"], 12)

    def test_eve_speaker_opcode_0x05_and_sys_dat_tables(self) -> None:
        sys_arch = parse_dat_bytes((GAME_DIR / "Multimedia" / "Sys" / "Sys.DAT").read_bytes())
        nl_entry = sys_arch.get_file("NAMELIST.LIS")
        pr_entry = sys_arch.get_file("PROMPT.LST")
        self.assertIsNotNone(nl_entry)
        self.assertIsNotNone(pr_entry)
        nl = parse_lis_bytes(nl_entry.payload)
        pr = parse_lis_bytes(pr_entry.payload)
        self.assertEqual(len(nl.entries), 102)
        self.assertEqual(nl.entries[1].text.strip(), "殷千煬")
        self.assertEqual(nl.entries[2].text.strip(), "高皇君")
        self.assertEqual(len(pr.entries), 57)
        self.assertIn("方震岳", pr.entries[0].text)

        # Verify Mp0101 speaker mapping via .EVE opcode 0x05
        sources = discover_live_msg_sources(GAME_DIR)
        self.assertEqual(len(sources), 225)
        mp0101 = next(s for s in sources if s.rel_id.lower().endswith("mp0101.msg"))
        self.assertIsNotNone(mp0101.eve_bytes)
        speakers = parse_eve_speakers(mp0101.eve_bytes)
        self.assertEqual(speakers.get((10, 0)), 2)  # 高皇君
        self.assertEqual(speakers.get((10, 1)), 1)  # 殷千煬
        self.assertEqual(speakers.get((10, 2)), 2)  # 高皇君

    def test_three_fonts_audit_and_export(self) -> None:
        for key, spec in FONT_SPECS.items():
            fp = GAME_DIR / spec.rel_path
            aud = inspect_font(fp, spec)
            self.assertEqual(aud["glyph_count"], EXPECTED_GLYPHS, key)
            self.assertEqual(aud["empty_printable_ascii"], [], key)

        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            payload = export_font_assets(GAME_DIR, td_p / "atlas.png", td_p / "widths.json")
            self.assertTrue((td_p / "atlas.png").exists())
            self.assertTrue((td_p / "widths.json").exists())
            self.assertEqual(set(payload["fonts"].keys()), {"sfont20", "font20", "Font24"})
            self.assertEqual(payload["tag_widths_px"]["/s"], 0)
            self.assertEqual(payload["tag_widths_px"]["/n"], 0)
            # CLI export-font mirrors font_widths.json into .gametrans/ when present
            (td_p / ".gametrans").mkdir()
            rc = cli_main(["export-font", "--game-dir", str(GAME_DIR), "--out-dir", str(td_p)])
            self.assertEqual(rc, 0)
            self.assertEqual(
                (td_p / "font_widths.json").read_bytes(),
                (td_p / ".gametrans" / "font_widths.json").read_bytes(),
            )
            self.assertEqual(
                (td_p / "font_atlas.png").read_bytes(),
                (td_p / ".gametrans" / "font_atlas.png").read_bytes(),
            )

    def test_repack_non_destructive_and_enc_dat_sync(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            tr_path = td_p / "sample_translations.json"
            out_dir = td_p / "staging"
            tr_rows = [
                {
                    "id": "msg::Multimedia/Map/Dat/Mp0101.msg::g010_l02",
                    "file": "Multimedia/Map/Dat/Mp0101.msg",
                    "key": "g010_l02",
                    "max_width_px": 500,
                    "target": "Second Senior Brother... are you /sstill/n angry?",
                },
                {
                    "id": "enc::Multimedia/public/Ail2.ENC::r0001_name",
                    "file": "Multimedia/public/Ail2.ENC",
                    "key": "r0001_name",
                    "max_bytes": 19,
                    "max_lines": 1,
                    "max_width_px": 200,
                    "target": "Guard Dagger",
                },
                {
                    "id": "lis::Multimedia/Sys/Sys.DAT::NAMELIST.LIS::n001",
                    "file": "Multimedia/Sys/Sys.DAT::NAMELIST.LIS",
                    "key": "n001",
                    "target": "Yin Qianyang",
                },
                {
                    "id": "lis::Multimedia/Sys/Sys.DAT::PROMPT.LST::n000",
                    "file": "Multimedia/Sys/Sys.DAT::PROMPT.LST",
                    "key": "n000",
                    "target": "* Report to Sect Master Fang Zhenyue at Qingyun Hall.",
                },
            ]
            tr_path.write_text(json.dumps(tr_rows, ensure_ascii=False, indent=2), encoding="utf-8")
            summary = cmd_repack(GAME_DIR, tr_path, out_dir, auto_wrap=True, widths_path=WIDTHS_PATH)
            self.assertEqual(summary["written_msg"], 1)
            self.assertEqual(summary["written_enc_pairs"], 1)
            self.assertEqual(summary["written_dat"], 2)
            self.assertEqual(summary["mirrored_dat_msg"], 1)

            # Verify .MSG updated cleanly (both loose file and mirrored Dat.dat entry)
            loose_msg_bytes = (out_dir / "Multimedia/Map/Dat/Mp0101.msg").read_bytes()
            new_msg = parse_msg_bytes(loose_msg_bytes)
            self.assertEqual(new_msg.groups[10].entries[2].text, "Second Senior Brother... are you /sstill/n angry?")
            new_map_dat = parse_dat_bytes((out_dir / "Multimedia/Map/Dat/Dat.dat").read_bytes())
            mirrored_entry = new_map_dat.get_file("MP0101.MSG")
            self.assertIsNotNone(mirrored_entry)
            self.assertEqual(mirrored_entry.payload, loose_msg_bytes)

            # Verify .ENC AND .DAT written in 100% XOR lockstep!
            new_enc = (out_dir / "Multimedia/public/Ail2.ENC").read_bytes()
            new_dat = (out_dir / "Multimedia/public/Ail2.DAT").read_bytes()
            self.assertEqual(decode_enc_bytes(new_enc), new_dat)
            ail2_entries = extract_enc_bytes(new_enc, ENC_SCHEMAS["ail2"])
            r1_name = next(e for e in ail2_entries if e.key == "r0001_name")
            self.assertEqual(r1_name.text, "Guard Dagger")

            # Verify Sys.DAT repacked both NAMELIST.LIS and PROMPT.LST cleanly
            new_sys = parse_dat_bytes((out_dir / "Multimedia/Sys/Sys.DAT").read_bytes())
            self.assertEqual(parse_lis_bytes(new_sys.get_file("NAMELIST.LIS").payload).entries[1].text, "Yin Qianyang")
            self.assertIn("Fang Zhenyue", parse_lis_bytes(new_sys.get_file("PROMPT.LST").payload).entries[0].text)

            # Duplicate embedded .LIS key (including case-variant path) must raise ValueError
            dup_path = td_p / "dup.json"
            dup_path.write_text(
                json.dumps(
                    [
                        {"file": "Multimedia/Sys/Sys.DAT::NAMELIST.LIS", "key": "n001", "target": "Yin Qianyang"},
                        {"file": "Multimedia/Sys/Sys.DAT::namelist.lis", "key": "n001", "target": "Yin Qianyang 2"},
                    ]
                ),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                cmd_repack(GAME_DIR, dup_path, td_p / "staging_dup", widths_path=WIDTHS_PATH)

            # Budget overflow on embedded .LIS must raise ValueError
            over_path = td_p / "overflow.json"
            over_path.write_text(
                json.dumps(
                    [
                        {
                            "id": "lis::Multimedia/Sys/Sys.DAT::NAMELIST.LIS::n001",
                            "file": "Multimedia/Sys/Sys.DAT::NAMELIST.LIS",
                            "key": "n001",
                            "max_width_px": 140,
                            "max_lines": 1,
                            "target": "This Speaker Name Is Way Too Long For One Hundred Forty Pixels",
                        }
                    ]
                ),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                cmd_repack(GAME_DIR, over_path, td_p / "staging_over", widths_path=WIDTHS_PATH)

    def test_repack_mirrors_loose_msg_into_dat_vfs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            tr_path = td_p / "msg_only.json"
            out_dir = td_p / "staging"
            tr_rows = [
                {
                    "id": "msg::Multimedia/Map/Dat/Mp0102.msg::g000_l00",
                    "file": "Multimedia/Map/Dat/Mp0102.msg",
                    "key": "g000_l00",
                    "max_width_px": 500,
                    "target": "Qingyun Hall -- Inner Courtyard",
                },
                {
                    "id": "msg::Multimedia/Map/Dat/MP0204a.MSG::g000_l00",
                    "file": "Multimedia/Map/Dat/MP0204a.MSG",
                    "key": "g000_l00",
                    "max_width_px": 500,
                    "target": "Aboard the Yellow River Boat",
                },
            ]
            tr_path.write_text(json.dumps(tr_rows, ensure_ascii=False, indent=2), encoding="utf-8")
            summary = cmd_repack(GAME_DIR, tr_path, out_dir, auto_wrap=True, widths_path=WIDTHS_PATH)
            self.assertEqual(summary["written_msg"], 2)
            self.assertEqual(summary["written_dat"], 1)
            self.assertEqual(summary["mirrored_dat_msg"], 2)

            loose_1 = (out_dir / "Multimedia/Map/Dat/Mp0102.msg").read_bytes()
            loose_2 = (out_dir / "Multimedia/Map/Dat/MP0204a.MSG").read_bytes()
            dat_arch = parse_dat_bytes((out_dir / "Multimedia/Map/Dat/Dat.dat").read_bytes())

            entry_1 = dat_arch.get_file("MP0102.MSG")
            entry_2 = dat_arch.get_file("MP0204A.MSG")
            self.assertIsNotNone(entry_1)
            self.assertIsNotNone(entry_2)
            self.assertEqual(entry_1.payload, loose_1)
            self.assertEqual(entry_2.payload, loose_2)
            self.assertEqual(parse_msg_bytes(entry_1.payload).groups[0].entries[0].text, "Qingyun Hall -- Inner Courtyard")
            self.assertEqual(parse_msg_bytes(entry_2.payload).groups[0].entries[0].text, "Aboard the Yellow River Boat")

            # Conflicting loose .MSG + explicit embedded Dat.dat::*.MSG must fail BEFORE writing anything
            conflict_tr = td_p / "conflict.json"
            conflict_out = td_p / "staging_conflict"
            conflict_tr.write_text(
                json.dumps(
                    [
                        {
                            "id": "msg::Multimedia/Map/Dat/Mp0102.msg::g000_l00",
                            "file": "Multimedia/Map/Dat/Mp0102.msg",
                            "key": "g000_l00",
                            "max_width_px": 500,
                            "target": "Loose Variant",
                        },
                        {
                            "id": "dat_msg::Multimedia/Map/Dat/Dat.dat::MP0102.MSG::g000_l00",
                            "file": "Multimedia/Map/Dat/Dat.dat::MP0102.MSG",
                            "key": "g000_l00",
                            "max_width_px": 500,
                            "target": "Embedded Variant",
                        },
                    ]
                ),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                cmd_repack(GAME_DIR, conflict_tr, conflict_out, auto_wrap=True, widths_path=WIDTHS_PATH)
            self.assertFalse((conflict_out / "Multimedia/Map/Dat/Mp0102.msg").exists())
            self.assertFalse((conflict_out / "Multimedia/Map/Dat/Dat.dat").exists())

            # Loose .MSG with no matching entry in sibling Dat.dat skips mirroring cleanly without writing Dat.dat
            syn_game = td_p / "syn_game"
            syn_dat_dir = syn_game / "Multimedia" / "Map" / "Dat"
            syn_dat_dir.mkdir(parents=True)
            (syn_dat_dir / "Mp9999.msg").write_bytes((GAME_DIR / "Multimedia/Map/Dat/Mp0102.msg").read_bytes())
            (syn_dat_dir / "Dat.dat").write_bytes((GAME_DIR / "Multimedia/Map/Dat/Dat.dat").read_bytes())
            syn_tr = td_p / "syn_tr.json"
            syn_out = td_p / "syn_out"
            syn_tr.write_text(
                json.dumps(
                    [
                        {
                            "id": "msg::Multimedia/Map/Dat/Mp9999.msg::g000_l00",
                            "file": "Multimedia/Map/Dat/Mp9999.msg",
                            "key": "g000_l00",
                            "max_width_px": 500,
                            "target": "Unlisted Map",
                        }
                    ]
                ),
                encoding="utf-8",
            )
            syn_summary = cmd_repack(syn_game, syn_tr, syn_out, auto_wrap=True, widths_path=WIDTHS_PATH)
            self.assertEqual(syn_summary["written_msg"], 1)
            self.assertEqual(syn_summary["mirrored_dat_msg"], 0)
            self.assertEqual(syn_summary["written_dat"], 0)
            self.assertTrue((syn_out / "Multimedia/Map/Dat/Mp9999.msg").exists())
            self.assertFalse((syn_out / "Multimedia/Map/Dat/Dat.dat").exists())

    def test_corpus_hygiene_and_zero_validation_issues(self) -> None:
        self.assertTrue(CORPUS_PATH.exists(), "corpus.jsonl missing")
        rows = [json.loads(l) for l in CORPUS_PATH.read_text(encoding="utf-8").splitlines() if l.strip()]
        self.assertEqual(len(rows), 8205)
        for r in rows:
            src = r["source"]
            self.assertNotIn("\ufffd", src, f"Mojibake in {r['id']}")
            self.assertNotIn("<RAW:", src, f"RAW byte in {r['id']}")
            self.assertIsNone(
                re.search(r"\.(sf2|wav|mp3|dat|bik|jpg|eve|msg|sci)\b", src, re.I),
                f"Asset filename leak in {r['id']}: {src!r}",
            )
        issues = cmd_validate(CORPUS_PATH, WIDTHS_PATH, field="source")
        self.assertEqual(issues, [])


if __name__ == "__main__":
    unittest.main()
