"""End-to-end deterministic unit + integration tests for the ychjl toolchain."""

from __future__ import annotations

import hashlib
import io
import json
import re
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from typing import Dict, List, Tuple

_ROOT = Path(__file__).resolve().parents[2]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from tools.ychjl.cli import cmd_merge_export, cmd_repack, cmd_validate, cmd_verify_roundtrip
from tools.ychjl.dat_codec import discover_vfs_dat_files, pack_dat_bytes, parse_dat_bytes
from tools.ychjl.enc_codec import (
    ENC_SCHEMAS,
    decode_enc_bytes,
    encode_enc_bytes,
    extract_enc_bytes,
    repack_enc_bytes,
)
from tools.ychjl.exe_strings import USER_FACING_EXE_STRINGS, verify_and_extract_exe_strings
from tools.ychjl.extract_discs import (
    DISC_NAMES,
    SECTOR_SIZE,
    USER_SECTOR_SIZE,
    _walk_iso_dir,
    extract_all_discs,
    parse_wise_manifest,
    read_iso_extent,
)
from tools.ychjl.font_tool import ENGINE_ASCII_ADVANCE_PX, FONT24_EXPECTED_GLYPHS, inspect_font24
from tools.ychjl.msg_codec import (
    discover_live_msg_sources,
    pack_lis_bytes,
    pack_msg_bytes,
    parse_eve_speakers,
    parse_lis_bytes,
    parse_msg_bytes,
)
from tools.ychjl.wordwrap import measure_line_px, validate_entry_budget, wrap_english_msg

REPO_ROOT = Path(__file__).resolve().parents[2]
_WORK_YCHJL_CANDIDATES = [
    REPO_ROOT / "work" / "ychjl",
    Path(r"C:\src\Tiandi Jie Project-ychjl\work\ychjl"),
]
_WORK_YCHJL = next((p for p in _WORK_YCHJL_CANDIDATES if (p / "game" / "multimedia" / "Sys" / "Sys.dat").is_file()), _WORK_YCHJL_CANDIDATES[0])
GAME_DIR = _WORK_YCHJL / "game"
MANIFEST_PATH = _WORK_YCHJL / "extract_manifest.json"
WIDTHS_PATH = REPO_ROOT / "traducao" / "ychjl" / "font_widths.json"
GAMETRANS_WIDTHS_PATH = REPO_ROOT / "traducao" / "ychjl" / ".gametrans" / "font_widths.json"
ATLAS_PATH = REPO_ROOT / "traducao" / "ychjl" / "font_atlas.png"
_CORPUS_CANDIDATES = [
    REPO_ROOT / "traducao" / "ychjl" / "extracted" / "corpus.jsonl",
    Path(r"C:\src\Tiandi Jie Project-ychjl\traducao\ychjl\extracted\corpus.jsonl"),
]
CORPUS_PATH = next((p for p in _CORPUS_CANDIDATES if p.is_file()), _CORPUS_CANDIDATES[0])

_LEAKED_FILE_EXT_RE = re.compile(r"\.(sf2|wav|mp3|sci|eve|dat|enc|msg)\b", re.IGNORECASE)


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class SyntheticCodecTests(unittest.TestCase):
    """Fast deterministic unit tests without requiring external disc assets."""

    def test_msg_roundtrip_tags_empty_slots_and_overrides(self) -> None:
        raw_l0 = "=b夏侯儀=0：\x00\x01「此物乃/z幽界秘寶！」\x00\x02".encode("cp950")
        raw_l1 = b""
        raw_l2 = "=r注意=0/t不可輕舉妄動。\x00\x02".encode("cp950")

        blob = bytearray()
        blob.extend(int(1).to_bytes(4, "little"))
        blob.extend(int(24).to_bytes(4, "little"))
        # group 0 descriptor: off=24, line_count=3, reserved=0, g_size
        # group local header = 4 bytes flags + 3*4 bytes offsets = 16 bytes
        o0 = 24 + 16
        o1 = o0 + len(raw_l0)
        o2 = o1 + len(raw_l1)
        g_size = 16 + len(raw_l0) + len(raw_l1) + len(raw_l2)
        blob.extend(int(24).to_bytes(4, "little"))
        blob.extend(int(3).to_bytes(4, "little"))
        blob.extend(int(0).to_bytes(4, "little"))
        blob.extend(int(g_size).to_bytes(4, "little"))
        # group local header (flags=0 + 3 global offsets)
        blob.extend(int(0).to_bytes(4, "little"))
        blob.extend(int(o0).to_bytes(4, "little"))
        blob.extend(int(o1).to_bytes(4, "little"))
        blob.extend(int(o2).to_bytes(4, "little"))
        blob.extend(raw_l0)
        blob.extend(raw_l1)
        blob.extend(raw_l2)

        arch = parse_msg_bytes(bytes(blob))
        self.assertEqual(len(arch.groups), 1)
        self.assertEqual(len(arch.groups[0].entries), 3)
        self.assertTrue(arch.groups[0].entries[0].has_terminator)
        self.assertFalse(arch.groups[0].entries[1].has_terminator)
        self.assertEqual(arch.groups[0].entries[0].text, "=b夏侯儀=0：\n「此物乃/z幽界秘寶！」")
        self.assertEqual(pack_msg_bytes(arch), bytes(blob))

        modified = pack_msg_bytes(arch, overrides={"g000_l00": "=bXiahou Yi=0:\n\"A secret of the Underworld!\""})
        arch2 = parse_msg_bytes(modified)
        self.assertEqual(arch2.groups[0].entries[0].text, "=bXiahou Yi=0:\n\"A secret of the Underworld!\"")
        self.assertFalse(arch2.groups[0].entries[1].has_terminator)
        self.assertEqual(arch2.groups[0].entries[2].text, "=r注意=0/t不可輕舉妄動。")

    def test_enc_xor_period_255_not_256(self) -> None:
        sample = bytes(range(256)) + b"Hello-ENC-255"
        enc = encode_enc_bytes(sample)
        self.assertEqual(decode_enc_bytes(enc), sample)
        self.assertEqual(enc[255] ^ 0, sample[255])
        self.assertNotEqual(enc[255] ^ 255, sample[255])

    def test_enc_schema_override_bounds_and_cp950_check(self) -> None:
        schema = ENC_SCHEMAS["magiccon"]
        plain = bytearray(schema.stride * schema.expected_records)
        raw = encode_enc_bytes(bytes(plain))
        repacked = repack_enc_bytes(raw, schema, {"r000_name": "Fire Art"})
        entries = extract_enc_bytes(repacked, schema)
        self.assertEqual(entries[0].text, "Fire Art")
        with self.assertRaises(ValueError):
            repack_enc_bytes(raw, schema, {"r000_name": "X" * 25})
        with self.assertRaises(ValueError):
            repack_enc_bytes(raw, schema, {"r000_name": "Café"})

    def test_wordwrap_preserves_inline_tags(self) -> None:
        msg = "=bWarning=0: /zThis long dialogue sentence should wrap cleanly without splitting inline color or wait tags."
        wrapped = wrap_english_msg(msg, max_width_px=240)
        self.assertIn("=b", wrapped)
        self.assertIn("=0", wrapped)
        self.assertIn("/z", wrapped)
        for line in wrapped.split("\n"):
            self.assertLessEqual(measure_line_px(line), 240)
        self.assertEqual(validate_entry_budget("t1", wrapped, max_width_px=240, is_msg=True), [])

    def test_merge_export_joins_targets_and_rejects_unknown_ids(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            corpus = tdp / "corpus.jsonl"
            corpus.write_text(
                json.dumps({"id": "enc::multimedia/public/Ail2.ENC::r001_name", "source": "護身匕首", "target": "", "max_bytes": 19})
                + "\n",
                encoding="utf-8",
            )
            export = tdp / "ychjl_en.json"
            export.write_text(json.dumps({"enc_ail2_p001": {"enc::multimedia/public/Ail2.ENC::r001_name": "Guardian Dagger"}}), encoding="utf-8")
            out = tdp / "merged.jsonl"
            self.assertEqual(cmd_merge_export(export, corpus, out)["rows"], 1)
            row = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual((row["target"], row["max_bytes"]), ("Guardian Dagger", 19))
            self.assertEqual(cmd_validate(out), [])
            export.write_text(json.dumps({"s": {"enc::nope::r9_name": "X"}}), encoding="utf-8")
            with self.assertRaises(ValueError):
                cmd_merge_export(export, corpus, out)
            dup = {
                "s1": {"enc::multimedia/public/Ail2.ENC::r001_name": "Guardian Dagger"},
                "s2": {"enc::multimedia/public/Ail2.ENC::r001_name": "Duplicate Dagger"},
            }
            export.write_text(json.dumps(dup), encoding="utf-8")
            with self.assertRaises(ValueError):
                cmd_merge_export(export, corpus, out)
            self.assertEqual(json.loads(out.read_text(encoding="utf-8"))["target"], "Guardian Dagger")


@unittest.skipUnless(GAME_DIR.exists(), "work/ychjl/game not extracted")
class LiveGamePipelineTests(unittest.TestCase):
    """Full SHA-256 round-trip, Font24, EXE, and corpus checks against extracted ychjl V2.0."""

    def test_disc_manifest_counts_and_sizes(self) -> None:
        self.assertTrue(MANIFEST_PATH.exists(), "extract_manifest.json missing")
        manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
        self.assertEqual(manifest["wise_base_delta"], "0x23D9B")
        self.assertEqual(manifest["wise_files_total"], 1176)
        self.assertEqual(manifest["cd4_files_added"], 196)
        self.assertEqual(manifest["cd4_skipped_superseded_v2"], 8)
        self.assertEqual(manifest["total_files"], 1372)
        self.assertEqual(manifest["total_bytes"], 3401455754)

    def test_full_sha256_roundtrip_all_formats(self) -> None:
        counts, failures = cmd_verify_roundtrip(GAME_DIR)
        self.assertEqual(failures, [])
        self.assertEqual(counts["loose_msg"], 317)
        self.assertGreaterEqual(counts["packed_msg"], 320)
        self.assertGreaterEqual(counts["vfs_dat"], 348)
        self.assertEqual(counts["enc_raw"], 13)
        self.assertEqual(counts["enc_schema"], 7)

    def test_dat_vfs_payload_override_roundtrip(self) -> None:
        dat_path = GAME_DIR / "multimedia" / "Map" / "mp0209.DAT"
        raw = dat_path.read_bytes()
        arch = parse_dat_bytes(raw)
        self.assertEqual(_sha256(pack_dat_bytes(arch)), _sha256(raw))

        msg_entry = next(e for e in arch.iter_files() if e.name.upper() == "MP0209.MSG")
        msg_arch = parse_msg_bytes(msg_entry.payload)
        patched_msg = pack_msg_bytes(msg_arch, overrides={"g000_l00": "Test DAT Override"} if msg_arch.groups else None)
        repacked_dat = pack_dat_bytes(arch, overrides={msg_entry.rel_path: patched_msg})
        arch2 = parse_dat_bytes(repacked_dat)
        self.assertEqual(_sha256(arch2.get_file(msg_entry.rel_path).payload), _sha256(patched_msg))

    def test_live_msg_discovery_and_eve_speakers(self) -> None:
        sources = discover_live_msg_sources(GAME_DIR)
        self.assertEqual(len(sources), 320)
        loose_cnt = sum(1 for s in sources if s.source_kind == "loose")
        dat_cnt = sum(1 for s in sources if s.source_kind == "dat")
        self.assertEqual(loose_cnt, 317)
        self.assertEqual(dat_cnt, 3)

        with_eve = [s for s in sources if s.eve_bytes]
        self.assertGreater(len(with_eve), 250)
        total_links = sum(len(parse_eve_speakers(s.eve_bytes)) for s in with_eve)
        self.assertGreater(total_links, 5000)

    def test_font24_and_exported_widths(self) -> None:
        font_path = GAME_DIR / "multimedia" / "Font" / "font24.fnt"
        info = inspect_font24(font_path)
        self.assertEqual(info["glyph_count"], FONT24_EXPECTED_GLYPHS)
        self.assertEqual(info["engine_ascii_advance_px"], ENGINE_ASCII_ADVANCE_PX)
        self.assertEqual(info["empty_printable_ascii"], [])
        self.assertEqual(info["overflow_halfwidth_chars"], [])

        self.assertTrue(ATLAS_PATH.exists(), "font_atlas.png missing")
        self.assertTrue(WIDTHS_PATH.exists(), "font_widths.json missing")
        widths_doc = json.loads(WIDTHS_PATH.read_text(encoding="utf-8"))
        self.assertEqual(widths_doc["glyph_count"], 13791)
        self.assertEqual(widths_doc["line_step_px"], 22)
        self.assertEqual(len(widths_doc["widths"]), 95)
        for tag in ("=0", "=b", "=r", "/z", "/t", "/q", "#c%x", "%x"):
            self.assertEqual(widths_doc["tag_widths_px"][tag], 0)
        self.assertTrue(GAMETRANS_WIDTHS_PATH.exists(), ".gametrans/font_widths.json missing")
        self.assertEqual(GAMETRANS_WIDTHS_PATH.read_bytes(), WIDTHS_PATH.read_bytes())

    def test_exe_strings_verified_against_rpg_exe(self) -> None:
        exe_path = GAME_DIR / "exe" / "RPG.exe"
        import zlib

        crc = zlib.crc32(exe_path.read_bytes()) & 0xFFFFFFFF
        self.assertEqual(crc, 0x96F835A0)
        records = verify_and_extract_exe_strings(exe_path)
        self.assertEqual(len(records), len(USER_FACING_EXE_STRINGS))
        self.assertEqual(len(records), 20)

    def test_corpus_integrity_and_zero_leaks(self) -> None:
        self.assertTrue(CORPUS_PATH.exists(), "corpus.jsonl missing")
        rows = [json.loads(line) for line in CORPUS_PATH.read_text(encoding="utf-8").splitlines() if line.strip()]
        self.assertEqual(len(rows), 13031)
        ids = [r["id"] for r in rows]
        self.assertEqual(len(ids), len(set(ids)), "Duplicate entry IDs in corpus.jsonl")

        for r in rows:
            self.assertEqual(r["target"], "", "corpus target must stay untranslated in Phase 1/3A")
            self.assertNotIn("\ufffd", r["source"], f"Mojibake in {r['id']}")
            self.assertIsNone(
                _LEAKED_FILE_EXT_RE.search(r["source"]),
                f"Internal filename leaked into corpus: {r['id']} -> {r['source']!r}",
            )

        self.assertEqual(cmd_validate(CORPUS_PATH, WIDTHS_PATH, field="source"), [])

    def test_non_destructive_repack_all_asset_classes(self) -> None:
        rows = [
            {
                "id": "msg::multimedia/Map/mp0101/Mp0101.msg::g000_l00",
                "target": "=bSoldier=0:\n\"Who goes there?\"",
                "max_width_px": 576,
            },
            {
                "id": "dat_msg::multimedia/Map/mp0209.DAT::MP0209.MSG::g010_l00",
                "target": "A dusty scroll.",
                "max_width_px": 576,
            },
            {
                "id": "lis::multimedia/Sys/Namelist.lis::n001",
                "target": "Xiahou Yi",
                "max_width_px": 144,
            },
            {
                "id": "enc::multimedia/public/Ail2.ENC::r001_name",
                "target": "Short Blade",
                "max_bytes": 19,
                "max_width_px": 228,
            },
            {
                "id": "exe::exe/RPG.exe::exe_win_title",
                "target": "Castle of Illusions",
            },
        ]

        # Make sure the g010_l00 key exists or pick the first valid terminated entry in mp0209.DAT
        mp0209_arch = parse_dat_bytes((GAME_DIR / "multimedia" / "Map" / "mp0209.DAT").read_bytes())
        mp0209_msg = parse_msg_bytes(next(e for e in mp0209_arch.iter_files() if e.name.upper() == "MP0209.MSG").payload)
        first_valid = next(e for g in mp0209_msg.groups for e in g.entries if e.has_terminator)
        rows[1]["id"] = f"dat_msg::multimedia/Map/mp0209.DAT::MP0209.MSG::{first_valid.key}"

        mp0101_msg = parse_msg_bytes((GAME_DIR / "multimedia" / "Map" / "mp0101" / "Mp0101.msg").read_bytes())
        first_loose = next(e for g in mp0101_msg.groups for e in g.entries if e.has_terminator)
        rows[0]["id"] = f"msg::multimedia/Map/mp0101/Mp0101.msg::{first_loose.key}"

        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            trans_file = tmp_p / "trans.json"
            out_dir = tmp_p / "staged"
            trans_file.write_text(json.dumps(rows, ensure_ascii=False), encoding="utf-8")

            summary = cmd_repack(GAME_DIR, trans_file, out_dir, auto_wrap=True, widths_path=WIDTHS_PATH)
            self.assertEqual(summary["written_msg"], 1)
            self.assertEqual(summary["written_dat"], 1)
            self.assertEqual(summary["written_lis"], 1)
            self.assertEqual(summary["written_enc"], 1)
            self.assertEqual(summary["exe_runtime_overrides"], 1)

            re_msg = parse_msg_bytes((out_dir / "multimedia" / "Map" / "mp0101" / "Mp0101.msg").read_bytes())
            got_loose = next(e for g in re_msg.groups for e in g.entries if e.key == first_loose.key)
            self.assertIn("Soldier", got_loose.text)

            re_lis = parse_lis_bytes((out_dir / "multimedia" / "Sys" / "Namelist.lis").read_bytes())
            self.assertEqual(re_lis.entries[1].text, "Xiahou Yi")

            re_enc = extract_enc_bytes((out_dir / "multimedia" / "public" / "Ail2.ENC").read_bytes(), ENC_SCHEMAS["ail2"])
            self.assertEqual(re_enc[2].text if re_enc[2].key == "r001_name" else dict((e.key, e.text) for e in re_enc)["r001_name"], "Short Blade")


def _make_dir_record(raw_name: bytes, ext_lba: int, ext_size: int, flags: int = 0) -> bytes:
    rec_len = 33 + len(raw_name)
    if rec_len % 2 == 1:
        rec_len += 1
    buf = bytearray(rec_len)
    buf[0] = rec_len
    struct.pack_into("<II", buf, 2, ext_lba, ext_lba)
    struct.pack_into("<II", buf, 10, ext_size, ext_size)
    buf[25] = flags
    buf[32] = len(raw_name)
    buf[33 : 33 + len(raw_name)] = raw_name
    return bytes(buf)


def _build_synthetic_mdf(
    files: List[Tuple[str, bytes]],
    volume_id: str = "SYNTH_DISC",
    data_offset: int = 16,
) -> bytes:
    """Build a valid Mode 1 (2352 B/sector) .mdf image with nested directories."""
    dirs: Dict[str, List[Tuple[str, bool, bytes]]] = {"": []}
    for rel, data in files:
        parts = [p for p in rel.split("/") if p]
        for depth in range(1, len(parts)):
            parent = "/".join(parts[: depth - 1])
            sub = "/".join(parts[:depth])
            if sub not in dirs:
                dirs[sub] = []
                dirs[parent].append((parts[depth - 1], True, b""))
        parent = "/".join(parts[:-1])
        dirs[parent].append((parts[-1], False, data))

    dir_order = sorted(dirs.keys())
    dir_lbas: Dict[str, int] = {}
    dir_blobs: Dict[str, bytes] = {}
    next_lba = 18
    for dpath in dir_order:
        dir_lbas[dpath] = next_lba
        next_lba += 1

    file_lbas: Dict[str, int] = {}
    for rel, data in files:
        file_lbas[rel] = next_lba
        next_lba += max(1, (len(data) + USER_SECTOR_SIZE - 1) // USER_SECTOR_SIZE)
    total_lbas = next_lba + 2

    for dpath in dir_order:
        sec = bytearray()
        sec.extend(_make_dir_record(b"\x00", dir_lbas[dpath], USER_SECTOR_SIZE, flags=0x02))
        parent = "/".join(dpath.split("/")[:-1]) if dpath else ""
        sec.extend(_make_dir_record(b"\x01", dir_lbas[parent], USER_SECTOR_SIZE, flags=0x02))
        for name, is_dir, data in dirs[dpath]:
            full = f"{dpath}/{name}" if dpath else name
            if is_dir:
                rec = _make_dir_record(name.encode("ascii"), dir_lbas[full], USER_SECTOR_SIZE, flags=0x02)
            else:
                rec = _make_dir_record(f"{name};1".encode("ascii"), file_lbas[full], len(data), flags=0x00)
            sec.extend(rec)
        sec.extend(b"\x00" * (USER_SECTOR_SIZE - len(sec)))
        dir_blobs[dpath] = bytes(sec)

    img = bytearray(total_lbas * SECTOR_SIZE)

    def _write_user_sector(lba: int, payload: bytes) -> None:
        base = lba * SECTOR_SIZE + data_offset
        img[base : base + len(payload)] = payload

    pvd = bytearray(USER_SECTOR_SIZE)
    pvd[0:7] = b"\x01CD001\x01"
    pvd[40:72] = volume_id.encode("ascii")[:32].ljust(32, b" ")
    struct.pack_into("<II", pvd, 158, dir_lbas[""], dir_lbas[""])
    struct.pack_into("<II", pvd, 166, USER_SECTOR_SIZE, USER_SECTOR_SIZE)
    _write_user_sector(16, pvd)

    term = bytearray(USER_SECTOR_SIZE)
    term[0:7] = b"\xFFCD001\x01"
    _write_user_sector(17, term)

    for dpath, blob in dir_blobs.items():
        _write_user_sector(dir_lbas[dpath], blob)
    for rel, data in files:
        lba = file_lbas[rel]
        for s_idx in range(max(1, (len(data) + USER_SECTOR_SIZE - 1) // USER_SECTOR_SIZE)):
            _write_user_sector(lba + s_idx, data[s_idx * USER_SECTOR_SIZE : (s_idx + 1) * USER_SECTOR_SIZE])
    return bytes(img)


def _deflate_raw(data: bytes) -> bytes:
    comp = zlib.compressobj(level=6, wbits=-15)
    return comp.compress(data) + comp.flush()


class SyntheticDiscExtractorTests(unittest.TestCase):
    """Synthetic fixture tests for ISO9660 sector reads, Wise multi-volume, and CD4 precedence."""

    def test_read_iso_extent_bulk_and_partials(self) -> None:
        payload = bytes((i * 37) & 0xFF for i in range(USER_SECTOR_SIZE * 5 + 333))
        mdf = _build_synthetic_mdf([("blob.bin", payload)], data_offset=16)
        fp = io.BytesIO(mdf)
        entries = _walk_iso_dir(fp, 16, 18, USER_SECTOR_SIZE, False)
        self.assertEqual(len(entries), 1)
        lba = entries[0].lba
        self.assertEqual(read_iso_extent(fp, 16, lba, 0, len(payload)), payload)
        self.assertEqual(read_iso_extent(fp, 16, lba, 1234, 4567), payload[1234 : 1234 + 4567])
        self.assertEqual(read_iso_extent(fp, 16, lba, 100, 0), b"")

    def test_walk_iso_dir_rejects_corrupt_records(self) -> None:
        sec_a = bytearray(USER_SECTOR_SIZE)
        sec_a[0] = 10  # rec_len < 33
        img_a = bytearray(20 * SECTOR_SIZE)
        img_a[18 * SECTOR_SIZE + 16 : 18 * SECTOR_SIZE + 16 + USER_SECTOR_SIZE] = sec_a
        with self.assertRaises(ValueError):
            _walk_iso_dir(io.BytesIO(img_a), 16, 18, USER_SECTOR_SIZE, False)

        sec_b = bytearray(USER_SECTOR_SIZE)
        sec_b[0] = 34
        sec_b[32] = 10  # 33 + 10 > 34
        img_b = bytearray(20 * SECTOR_SIZE)
        img_b[18 * SECTOR_SIZE + 16 : 18 * SECTOR_SIZE + 16 + USER_SECTOR_SIZE] = sec_b
        with self.assertRaises(ValueError):
            _walk_iso_dir(io.BytesIO(img_b), 16, 18, USER_SECTOR_SIZE, False)

    def test_wise_cross_volume_cd4_precedence_and_crc_verify_existing(self) -> None:
        file_a = b"A" * 1500 + b"WiseSetupPayloadA"
        file_b = bytes((i * 13) & 0xFF for i in range(4200))
        file_superseded = b"V2_NEW_MAP_BYTES" * 16
        file_identical = b"SAME_MAP_BYTES" * 12

        comp_a = _deflate_raw(file_a)
        comp_b = _deflate_raw(file_b)
        comp_sup = _deflate_raw(file_superseded)
        comp_id = _deflate_raw(file_identical)

        stub_prefix = bytearray(0x3A20)
        marker = b"MS Sans Serif\x00font\x00extra\x00"
        stub_prefix[0x3A00 : 0x3A00 + len(marker)] = marker

        recs = [
            ("Castle\\exe\\RPG.exe", comp_a, file_a),
            ("Castle\\multimedia\\big.bin", comp_b, file_b),
            ("Castle\\multimedia\\Map\\mp0802a.DAT", comp_sup, file_superseded),
            ("Castle\\multimedia\\Map\\same.DAT", comp_id, file_identical),
        ]
        script = bytearray(b"WISE_SCRIPT_PAD_" * 700)
        cur = 0
        for rel, comp, orig in recs:
            hdr = bytearray(44)
            struct.pack_into("<H", hdr, 0, 0)
            struct.pack_into("<IIII", hdr, 4, cur, cur + len(comp), 0, len(orig))
            struct.pack_into("<I", hdr, 40, zlib.crc32(orig) & 0xFFFFFFFF)
            script.extend(hdr)
            script.extend(b"%MAINDIR%\\" + rel.encode("cp950") + b"\x00")
            cur += len(comp)

        parsed = parse_wise_manifest(bytes(script))
        self.assertEqual(len(parsed), 4)
        self.assertEqual(parsed[0].rel_path, "exe/RPG.exe")

        comp_script = _deflate_raw(bytes(script))
        base_delta = len(stub_prefix) + len(comp_script)
        full_wise = bytes(stub_prefix) + comp_script + comp_a + comp_b + comp_sup + comp_id

        split1 = base_delta + len(comp_a) + 500
        split2 = split1 + 200
        cd1_mdf = _build_synthetic_mdf([("Setup.exe", full_wise[:split1])], "CASTLE_V20_D1")
        cd2_mdf = _build_synthetic_mdf([("Setup.W02", full_wise[split1:split2])], "CASTLE_V20_D2")
        cd3_mdf = _build_synthetic_mdf([("Setup.W03", full_wise[split2:])], "CASTLE_V20_D3")
        cd4_only = b"CD4_UNIQUE_MOVIE_OR_MAP" * 20
        cd4_mdf = _build_synthetic_mdf(
            [
                ("MultiMedia/Map/mp0802a.DAT", b"OLD_CD4_MAP_SHOULD_BE_SKIPPED"),
                ("MultiMedia/Map/same.DAT", file_identical),
                ("MultiMedia/Mov/1.Dat", cd4_only),
            ],
            "CASTLE_V0004_PLAYDISK_5",
        )

        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            isos = tmp_p / "isos"
            isos.mkdir()
            (isos / DISC_NAMES[1]).write_bytes(cd1_mdf)
            (isos / DISC_NAMES[2]).write_bytes(cd2_mdf)
            (isos / DISC_NAMES[3]).write_bytes(cd3_mdf)
            (isos / DISC_NAMES[4]).write_bytes(cd4_mdf)

            out_game = tmp_p / "game"
            manifest_p = tmp_p / "manifest.json"
            summary = extract_all_discs(isos, out_game, manifest_out=manifest_p, verify_existing=True)

            self.assertEqual(summary["wise_files_total"], 4)
            self.assertEqual(summary["cd4_files_added"], 1)
            self.assertEqual(summary["cd4_skipped_identical"], 1)
            self.assertEqual(summary["cd4_skipped_superseded_v2"], 1)
            self.assertEqual((out_game / "multimedia" / "Map" / "mp0802a.DAT").read_bytes(), file_superseded)
            self.assertEqual((out_game / "multimedia" / "big.bin").read_bytes(), file_b)
            self.assertEqual((out_game / "multimedia" / "Mov" / "1.Dat").read_bytes(), cd4_only)

            # Corrupt CD4 file keeping same byte size -> verify_existing=True MUST re-extract!
            mov_dst = out_game / "multimedia" / "Mov" / "1.Dat"
            mov_dst.write_bytes(b"X" * len(cd4_only))
            summary2 = extract_all_discs(isos, out_game, manifest_out=manifest_p, verify_existing=True)
            self.assertEqual(summary2["wise_reused_crc_verified"], 4)
            self.assertEqual(summary2["cd4_reused"], 0)
            self.assertEqual(summary2["cd4_extracted"], 1)
            self.assertEqual(mov_dst.read_bytes(), cd4_only)

            summary3 = extract_all_discs(isos, out_game, manifest_out=manifest_p, verify_existing=True)
            self.assertEqual(summary3["cd4_reused"], 1)
            self.assertEqual(summary3["cd4_extracted"], 0)


if __name__ == "__main__":
    unittest.main()
