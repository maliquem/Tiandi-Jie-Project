"""Automated unit & integration test suite for the smzz text/font pipeline.

Run:
  python -m unittest discover -s tools/smzz -p "test_*.py" -v
"""

from __future__ import annotations

import json
import struct
import tempfile
import unittest
from pathlib import Path

from tools.smzz.cli import cmd_extract, cmd_repack, cmd_validate, cmd_verify_roundtrip
from tools.smzz.dat_codec import (
    DAT_SCHEMAS,
    extract_dat_bytes,
    repack_dat_bytes,
)
from tools.smzz.exe_strings import USER_FACING_EXE_STRINGS, verify_and_extract_exe_strings
from tools.smzz.font_tool import (
    ENGINE_ASCII_ADVANCE_PX,
    TFONT_EXPECTED_GLYPHS,
    export_font_assets,
    inspect_tfont,
)
from tools.smzz.msg_codec import (
    decode_line_bytes,
    encode_line_text,
    pack_msg_bytes,
    parse_msg_bytes,
)
from tools.smzz.wordwrap import (
    measure_line_px,
    validate_entry_budget,
    wrap_english_msg,
    wrap_fixed_column_dat,
)

REPO_ROOT = Path(__file__).resolve().parents[2]
GAME_DIR = REPO_ROOT / "work" / "smzz" / "game"


class TestSmzzTextPipeline(unittest.TestCase):
    @unittest.skipUnless(GAME_DIR.exists(), "work/smzz/game not present")
    def test_01_all_msg_and_dat_sha256_roundtrip(self) -> None:
        """100% SHA-256 byte-identical round-trip across ALL 80 .MSG and ALL 40 text .DAT files."""
        n_msg, n_dat, failures = cmd_verify_roundtrip(GAME_DIR)
        self.assertEqual(n_msg, 80, f"Expected 80 .MSG files, got {n_msg}")
        self.assertEqual(n_dat, 40, f"Expected 40 text-bearing .DAT files (4 Misc + 36 SDES), got {n_dat}")
        self.assertEqual(failures, [], f"Round-trip mismatches: {failures[:5]}")

    @unittest.skipUnless(GAME_DIR.exists(), "work/smzz/game not present")
    def test_02_msg_variable_length_english_expansion_and_tags(self) -> None:
        """Variable-length English expansion in .MSG recalculates all offsets and preserves <COLOR>/<VAR>."""
        src = GAME_DIR / "Misc" / "MLEVPRO.MSG"
        orig_bytes = src.read_bytes()
        arch = parse_msg_bytes(orig_bytes)

        # Verify MLEVPRO.MSG contains <VAR:0>
        entries = list(arch.iter_entries())
        self.assertTrue(any("<VAR:0>" in e.text for e in entries))

        # Expand every line substantially in English while preserving <VAR:0> and injecting <COLOR:...>
        overrides = {
            "g000_l00": "<COLOR:#FFCC00,#101010>Gained <VAR:0> experience points!\nNext level approaches.",
            "g001_l00": "Mastered a new arcane technique:\n<VAR:0>",
        }
        repacked = pack_msg_bytes(arch, overrides=overrides)
        self.assertGreater(len(repacked), len(orig_bytes))

        # Re-parse repacked binary and verify pointer table integrity + exact text recovery
        arch2 = parse_msg_bytes(repacked)
        self.assertEqual(len(arch2.groups), len(arch.groups))
        got = {e.key: e.text for e in arch2.iter_entries()}
        self.assertEqual(got["g000_l00"], overrides["g000_l00"])
        self.assertEqual(got["g001_l00"], overrides["g001_l00"])

        # Verify header + group sizes match total file length cleanly
        ng, hsz = struct.unpack_from("<II", repacked, 0)
        self.assertEqual(hsz, 8 + ng * 16)
        last_off, _, _, last_sz = struct.unpack_from("<4I", repacked, 8 + (ng - 1) * 16)
        self.assertEqual(last_off + last_sz, len(repacked))

    def test_03_msg_inline_control_codec_roundtrip(self) -> None:
        """Inline <COLOR> (12 B), <VAR> (8 B), newline (00 01), and terminator (00 02) encode/decode cleanly."""
        sample = "<COLOR:#AA5500,#FFFFFF>Yin Jianping gained <VAR:3> silver.\nPress Enter."
        raw = encode_line_text(sample, has_terminator=True)
        self.assertTrue(raw.endswith(b"\x00\x02"))
        self.assertIn(b"\x00\x00\x01\x00\x00\x00\xaa\x55\x00\xff\xff\xff", raw)
        self.assertIn(b"\x00\x00\x02\x00\x00\x00\x03\x00", raw)
        self.assertIn(b"\x00\x01", raw)
        decoded, has_term = decode_line_bytes(raw)
        self.assertTrue(has_term)
        self.assertEqual(decoded, sample)

    @unittest.skipUnless(GAME_DIR.exists(), "work/smzz/game not present")
    def test_04_dat_fixed_struct_boundary_enforcement(self) -> None:
        """Fixed-size .DAT repacking rejects overflow and never corrupts adjacent binary stats."""
        item_path = GAME_DIR / "Misc" / "Item_dat.dat"
        raw = item_path.read_bytes()
        schema = DAT_SCHEMAS["item_dat"]

        # Valid 10-byte exact name + 60-byte exact desc must succeed and preserve binary prefix 0x00..0x6F
        ok_name = "Long Sword"  # 10 B
        ok_desc = "A balanced iron blade suited for agile swordsmanship styles."  # 60 B
        self.assertEqual(len(ok_name), 10)
        self.assertEqual(len(ok_desc), 60)

        repacked = repack_dat_bytes(raw, schema, {"r000_name": ok_name, "r000_desc": ok_desc})
        self.assertEqual(len(repacked), len(raw))
        # Bytes 0x00..0x6F of record 0 and all of record 1..373 must be untouched
        self.assertEqual(repacked[:0x70], raw[:0x70])
        self.assertEqual(repacked[182:], raw[182:])

        extracted = {e.key: e.text for e in extract_dat_bytes(repacked, schema)}
        self.assertEqual(extracted["r000_name"], ok_name)
        self.assertEqual(extracted["r000_desc"], ok_desc)

        # Overflow by 1 byte must raise ValueError by default
        with self.assertRaises(ValueError):
            repack_dat_bytes(raw, schema, {"r000_name": "ElevenChars"})
        with self.assertRaises(ValueError):
            repack_dat_bytes(raw, schema, {"r000_desc": "A" * 61})

        # STA_SCR.DAT requires NUL inside 24 B slot -> max_bytes=23
        sta_raw = (GAME_DIR / "Misc" / "STA_SCR.DAT").read_bytes()
        with self.assertRaises(ValueError):
            repack_dat_bytes(sta_raw, DAT_SCHEMAS["sta_scr"], {"r000_title": "X" * 24})

    @unittest.skipUnless(GAME_DIR.exists(), "work/smzz/game not present")
    def test_05_exe_string_catalog_verified_against_sm_win2(self) -> None:
        """All 47 user-facing Sm_win2.exe VAs, .data pointer slots, and .text xrefs match disk binary."""
        records = verify_and_extract_exe_strings(GAME_DIR / "Sm_win2.exe")
        self.assertEqual(len(records), len(USER_FACING_EXE_STRINGS))
        self.assertGreaterEqual(len(records), 45)
        ids = {r["entry_id"] for r in records}
        self.assertIn("exe_camp_souls", ids)
        self.assertIn("exe_camp_depart", ids)
        self.assertIn("exe_win_title", ids)

    def test_06_english_wordwrap_and_budget_validation(self) -> None:
        """Pixel-accurate 6x12 English word-wrap preserves tags and respects portrait/SDES budgets."""
        prose = "<COLOR:#FFE080,#000000>Yin Jianping unsheathed his blade and faced the demon legion."
        wrapped = wrap_english_msg(prose, max_width_px=184)
        for line in wrapped.split("\n"):
            self.assertLessEqual(measure_line_px(line), 184)
        self.assertIn("<COLOR:#FFE080,#000000>", wrapped)
        self.assertEqual(
            validate_entry_budget("test_msg", wrapped, max_width_px=184, is_msg=True),
            [],
        )

        # Fixed-column SDES wrapping (26 B/line, max 52 B) pads line 1 cleanly to column 26
        cond = wrap_fixed_column_dat("Defeat all enemies before Yin Jianping falls.", 26, 52)
        self.assertLessEqual(len(cond.encode("cp950")), 52)
        self.assertEqual(cond[:26].rstrip(), "Defeat all enemies before")
        self.assertEqual(cond[26:], "Yin Jianping falls.")

        # Overflow check catches overly wide single-line choice
        issues = validate_entry_budget("choice_too_long", "A" * 35, max_width_px=168, max_lines=1, is_msg=True)
        self.assertEqual(len(issues), 1)
        self.assertEqual(issues[0].kind, "max_width_px")

        # Punctuation glued to <VAR:0> or <COLOR:...> must not gain bogus spaces or wrap orphaned
        var_wrapped = wrap_english_msg("Hello <VAR:0>! Welcome, <VAR:0>'s ally.", max_width_px=184)
        self.assertIn("<VAR:0>!", var_wrapped)
        self.assertIn("<VAR:0>'s", var_wrapped)
        self.assertNotIn("<VAR:0> !", var_wrapped)
        color_wrapped = wrap_english_msg(
            "Welcome to <COLOR:#FF0000,#000000>Mount<COLOR:#FFFFFF,#000000>.",
            max_width_px=80,
        )
        self.assertEqual(
            color_wrapped,
            "Welcome to\n<COLOR:#FF0000,#000000>Mount<COLOR:#FFFFFF,#000000>.",
        )

        # Standalone <COLOR:...> moves with the next word when wrapping
        standalone = wrap_english_msg("Hello <COLOR:#FF0000,#000000> world", max_width_px=40)
        self.assertEqual(standalone, "Hello\n<COLOR:#FF0000,#000000>world")

    def test_09_dat_big5_truncation_and_msg_edge_cases(self) -> None:
        """DAT truncate=True respects 2-byte Big5 boundaries; MSG rejects unknown override keys."""
        schema = DAT_SCHEMAS["man_base"]
        blank = bytearray(schema.stride)
        # 1 ASCII byte + 5 Big5 chars (10 B) = 11 B > max_bytes=10 -> must cut at 9 B (1 ASCII + 4 Big5)
        repacked = repack_dat_bytes(bytes(blank), schema, {"r000_name": "A天地劫神魔"}, truncate=True)
        slot = repacked[0x30 : 0x30 + 10]
        self.assertEqual(slot[9], 0x00)
        self.assertEqual(slot[:9].decode("cp950"), "A天地劫神")

        # Literal newlines in .DAT must be rejected
        with self.assertRaises(ValueError):
            repack_dat_bytes(bytes(blank), schema, {"r000_name": "Line1\nL2"})

        # Lone trailing high byte in .MSG decodes to <RAW:XX> and round-trips losslessly
        decoded, has_term = decode_line_bytes(b"Hi\xA1")
        self.assertFalse(has_term)
        self.assertEqual(decoded, "Hi<RAW:A1>")
        self.assertEqual(encode_line_text(decoded, has_terminator=False), b"Hi\xA1")

        # Unknown override key in pack_msg_bytes must fail fast instead of dropping translation
        msg_raw = pack_msg_bytes(
            parse_msg_bytes(
                struct.pack("<II4II", 1, 24, 24, 1, 0, 12, 0) + struct.pack("<I", 32) + b"Hi\x00\x02"
            )
        )
        arch = parse_msg_bytes(msg_raw)
        with self.assertRaises(ValueError):
            pack_msg_bytes(arch, overrides={"g999_l00": "Dropped"})

    def test_10_cmd_validate_and_repack_safety(self) -> None:
        """cmd_validate handles multi-line fixed-column .DAT budgets and catches violations; repack guards safety."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            wrapped_sdes = wrap_fixed_column_dat(
                "Defeat all enemies before Yin Jianping falls.", 26, 52
            )
            corpus = tmp_p / "corpus.jsonl"
            rows = [
                {
                    "id": "dat::Stage/Stage00/SDES_00.DAT::r000_win_cond",
                    "target": wrapped_sdes,
                    "max_bytes": 52,
                    "max_line_bytes": 26,
                    "max_lines": 2,
                    "max_width_px": 156,
                },
                {
                    "id": "dat::Misc/Item_dat.dat::r000_desc",
                    "target": "A" * 42 + "B" * 18,
                    "max_bytes": 60,
                    "max_line_bytes": 42,
                    "max_lines": 2,
                    "max_width_px": 252,
                },
                {
                    "id": "dat::Misc/Item_dat.dat::r001_name",
                    "target": "TooLongName",
                    "max_bytes": 10,
                    "max_line_bytes": 0,
                    "max_lines": 1,
                    "max_width_px": 60,
                },
                {
                    "id": "dat::Stage/Stage00/SDES_00.DAT::r000_lose_cond",
                    "target": "Line1\nLine2",
                    "max_bytes": 52,
                    "max_line_bytes": 26,
                    "max_lines": 2,
                    "max_width_px": 156,
                },
                {
                    "id": "msg::Misc/CSSCON.MSG::g000_l00",
                    "target": "End turn?",
                    "max_width_px": 297,
                },
            ]
            corpus.write_text("\n".join(json.dumps(r) for r in rows) + "\n", encoding="utf-8")

            issues = cmd_validate(corpus, field="target")
            by_id = {(iss["id"], iss["kind"]) for iss in issues}
            self.assertNotIn(("dat::Stage/Stage00/SDES_00.DAT::r000_win_cond", "max_width_px"), by_id)
            self.assertNotIn(("dat::Misc/Item_dat.dat::r000_desc", "max_width_px"), by_id)
            self.assertIn(("dat::Misc/Item_dat.dat::r001_name", "max_bytes"), by_id)
            self.assertIn(("dat::Stage/Stage00/SDES_00.DAT::r000_lose_cond", "encoding"), by_id)

            # Missing --widths file fails fast
            with self.assertRaises(FileNotFoundError):
                cmd_validate(corpus, widths_path=tmp_p / "missing.json", field="target")

            # cmd_repack refuses destructive out_dir == game_dir, original asset subdirs, and path traversal
            tr_ok = tmp_p / "tr.json"
            tr_ok.write_text(json.dumps([]), encoding="utf-8")
            with self.assertRaises(ValueError):
                cmd_repack(tmp_p, tr_ok, tmp_p)
            with self.assertRaises(ValueError):
                cmd_repack(tmp_p, tr_ok, tmp_p / "Misc")
            # Dedicated overlay subdir (e.g. game_dir/en) is allowed without touching original assets
            self.assertEqual(
                cmd_repack(tmp_p, tr_ok, tmp_p / "en"),
                {"written_msg": 0, "written_dat": 0, "exe_runtime_overrides": 0},
            )

            tr_trav = tmp_p / "trav.json"
            tr_trav.write_text(
                json.dumps([{"file": "../escape.MSG", "key": "g000_l00", "target": "X"}]),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                cmd_repack(tmp_p, tr_trav, tmp_p / "stage")

            # cmd_repack wraps minimal .DAT row using schema defaults without explicit max_bytes/max_line_bytes
            if GAME_DIR.exists():
                tr_min = tmp_p / "min.json"
                tr_min.write_text(
                    json.dumps(
                        [
                            {
                                "id": "dat::Stage/Stage00/SDES_00.DAT::r000_win_cond",
                                "target": "Defeat all enemies before Yin Jianping falls.",
                            }
                        ]
                    ),
                    encoding="utf-8",
                )
                stage = tmp_p / "stage_min"
                res = cmd_repack(GAME_DIR, tr_min, stage)
                self.assertEqual(res["written_dat"], 1)
                sdes = {
                    e.key: e.text
                    for e in extract_dat_bytes(
                        (stage / "Stage" / "Stage00" / "SDES_00.DAT").read_bytes(),
                        DAT_SCHEMAS["sdes"],
                    )
                }
                self.assertEqual(sdes["r000_win_cond"][:26].rstrip(), "Defeat all enemies before")
                self.assertEqual(sdes["r000_win_cond"][26:], "Yin Jianping falls.")

    @unittest.skipUnless(GAME_DIR.exists(), "work/smzz/game not present")
    def test_07_tfont_ascii_integrity_and_export(self) -> None:
        """Misc/Tfont.dat has all 94 visible printable ASCII glyphs (0x21..0x7E) and exports PNG+JSON."""
        tfont = GAME_DIR / "Misc" / "Tfont.dat"
        audit = inspect_tfont(tfont)
        self.assertEqual(audit["glyph_count"], TFONT_EXPECTED_GLYPHS)
        self.assertEqual(audit["engine_ascii_advance_px"], ENGINE_ASCII_ADVANCE_PX)
        self.assertEqual(audit["empty_printable_ascii"], [])
        # Verify wide serif uppercase detection is accurately reported for Fase 3B
        self.assertIn("W", audit["overflow_halfwidth_chars"])
        self.assertIn("M", audit["overflow_halfwidth_chars"])

        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            atlas = tmp_p / "font_atlas.png"
            widths = tmp_p / "font_widths.json"
            payload = export_font_assets(tfont, atlas, widths)
            self.assertTrue(atlas.exists() and atlas.stat().st_size > 500)
            self.assertTrue(widths.exists())
            parsed = json.loads(widths.read_text(encoding="utf-8"))
            self.assertEqual(parsed["fixed_halfwidth_px"], 6)
            self.assertTrue(parsed["vwf_enabled"])
            self.assertEqual(parsed["widths"], parsed["vwf_recommended_widths"])
            self.assertEqual(parsed["widths"][" "], 4)
            self.assertEqual(parsed["widths"]["A"], 8)
            self.assertEqual(parsed["widths"]["W"], 11)
            self.assertEqual(len(parsed["widths"]), 95)  # 0x20..0x7E
            self.assertGreaterEqual(payload["vwf_recommended_widths"]["W"], 9)

    @unittest.skipUnless(GAME_DIR.exists(), "work/smzz/game not present")
    def test_08_extract_and_repack_end_to_end_smoke(self) -> None:
        """End-to-end extract -> staging repack (non-destructive) smoke test."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            ext_dir = tmp_p / "extracted"
            stage_dir = tmp_p / "staged"
            manifest = cmd_extract(GAME_DIR, ext_dir)
            self.assertEqual(manifest["totals"]["msg_files"], 80)
            self.assertEqual(manifest["totals"]["dat_files"], 40)
            self.assertGreater(manifest["totals"]["translatable_entries"], 5000)

            # Sample English repack across one .MSG, one .DAT, and one .EXE string
            sample_tr = tmp_p / "sample_en.json"
            sample_tr.write_text(
                json.dumps(
                    [
                        {
                            "id": "msg::Misc/CSSCON.MSG::g000_l00",
                            "file": "Misc/CSSCON.MSG",
                            "key": "g000_l00",
                            "target": "End the current turn?",
                            "max_width_px": 297,
                        },
                        {
                            "id": "dat::Stage/Stage00/SDES_00.DAT::r000_win_cond",
                            "file": "Stage/Stage00/SDES_00.DAT",
                            "key": "r000_win_cond",
                            "target": "Defeat all enemies.",
                            "max_bytes": 52,
                            "max_line_bytes": 26,
                        },
                        {
                            "id": "exe::Sm_win2.exe::exe_camp_depart",
                            "file": "Sm_win2.exe",
                            "key": "exe_camp_depart",
                            "va_hex": "0x0045E30C",
                            "text_xrefs_hex": ["0x00403D53"],
                            "data_ptr_slots_hex": ["0x0045E308"],
                            "target": "Depart",
                        },
                    ],
                    indent=2,
                ),
                encoding="utf-8",
            )
            summary = cmd_repack(GAME_DIR, sample_tr, stage_dir)
            self.assertEqual(summary, {"written_msg": 1, "written_dat": 1, "exe_runtime_overrides": 1})
            self.assertTrue((stage_dir / "Misc" / "CSSCON.MSG").exists())
            self.assertTrue((stage_dir / "Stage" / "Stage00" / "SDES_00.DAT").exists())
            self.assertTrue((stage_dir / "smzz_exe_strings.json").exists())
            # Verify staged SDES_00.DAT still parses cleanly with English text
            sdes_entries = {
                e.key: e.text
                for e in extract_dat_bytes((stage_dir / "Stage" / "Stage00" / "SDES_00.DAT").read_bytes(), DAT_SCHEMAS["sdes"])
            }
            self.assertEqual(sdes_entries["r000_win_cond"], "Defeat all enemies.")

    def test_11_vwf_fixed_column_dat_wrap_and_repack_budget(self) -> None:
        """VWF wrap_fixed_column_dat + validate_entry_budget ignore trailing pad spaces and fail on overflow."""
        vwf = {chr(c): 8 for c in range(0x21, 0x7F)}
        vwf[" "] = 4
        vwf["M"] = 10
        vwf["W"] = 11
        vwf["I"] = 4
        vwf["."] = 3
        vwf[";"] = 3

        # Fits when wrapped by VWF pixel width and padded to col_bytes=42; trailing pad spaces push raw width > 252 px
        ok_desc = "ARMOR OF MAXIMUM POWER AND MIGHT; STRONG GUARD."
        wrapped_ok = wrap_fixed_column_dat(ok_desc, 42, 60, max_width_px=252, widths=vwf)
        self.assertLessEqual(len(wrapped_ok.encode("cp950")), 60)
        self.assertEqual(wrapped_ok[:42].rstrip(" "), "ARMOR OF MAXIMUM POWER AND MIGHT;")
        self.assertEqual(wrapped_ok[42:], "STRONG GUARD.")
        self.assertGreater(measure_line_px(wrapped_ok[:42], widths=vwf), 252)
        self.assertLessEqual(measure_line_px(wrapped_ok[:42].rstrip(" "), widths=vwf), 252)
        self.assertEqual(
            validate_entry_budget(
                "dat::Misc/Item_dat.dat::r000_desc",
                wrapped_ok,
                max_width_px=252,
                max_lines=2,
                max_bytes=60,
                max_line_bytes=42,
                widths=vwf,
            ),
            [],
        )

        # Wide 58 B description cannot pad to col_bytes=42 within 60 B -> fallback returns clean, which overflows line 1 px
        overflow_desc = "ARMOR OF MAXIMUM POWER AND MIGHT; FORGED FOR GRAND BATTLE."
        wrapped_fb = wrap_fixed_column_dat(overflow_desc, 42, 60, max_width_px=252, widths=vwf)
        self.assertEqual(wrapped_fb, overflow_desc)
        issues = validate_entry_budget(
            "dat::Misc/Item_dat.dat::r000_desc",
            wrapped_fb,
            max_width_px=252,
            max_lines=2,
            max_bytes=60,
            max_line_bytes=42,
            widths=vwf,
        )
        self.assertTrue(any(iss.kind == "max_width_px" for iss in issues), f"Expected max_width_px, got {issues}")

        # cmd_repack must reject the post-wrap overflow instead of silently writing a broken .DAT
        with tempfile.TemporaryDirectory() as tmp:
            tmp_p = Path(tmp)
            misc_dir = tmp_p / "game" / "Misc"
            misc_dir.mkdir(parents=True)
            (misc_dir / "Item_dat.dat").write_bytes(bytes(DAT_SCHEMAS["item_dat"].stride))
            widths_json = tmp_p / "font_widths.json"
            widths_json.write_text(json.dumps({"widths": vwf}), encoding="utf-8")
            tr_bad = tmp_p / "tr_bad.json"
            tr_bad.write_text(
                json.dumps(
                    [
                        {
                            "id": "dat::Misc/Item_dat.dat::r000_desc",
                            "target": overflow_desc,
                        }
                    ]
                ),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "max_width_px"):
                cmd_repack(tmp_p / "game", tr_bad, tmp_p / "out_bad", widths_path=widths_json)

            # And the valid padded description must succeed cleanly through cmd_repack
            tr_ok = tmp_p / "tr_ok.json"
            tr_ok.write_text(
                json.dumps(
                    [
                        {
                            "id": "dat::Misc/Item_dat.dat::r000_desc",
                            "target": ok_desc,
                        }
                    ]
                ),
                encoding="utf-8",
            )
            res = cmd_repack(tmp_p / "game", tr_ok, tmp_p / "out_ok", widths_path=widths_json)
            self.assertEqual(res["written_dat"], 1)


if __name__ == "__main__":
    unittest.main()
