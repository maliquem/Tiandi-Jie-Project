"""Unit and live-asset tests for hsj native engine binary formats (Phase N1)."""

from __future__ import annotations

import struct
import unittest
from pathlib import Path

from tools.hsj import audit_engine_formats

REPO_ROOT = Path(__file__).resolve().parents[2]
_GAME_CANDIDATES = [
    REPO_ROOT / "work" / "hsj" / "game",
    Path(r"C:\src\Tiandi Jie Project-hsj\work\hsj\game"),
]
GAME_DIR = next((p for p in _GAME_CANDIDATES if (p / "Multimedia" / "Sys" / "Sys.DAT").is_file()), _GAME_CANDIDATES[0])
YCHJL_EXE = REPO_ROOT / "work" / "ychjl" / "game" / "exe" / "RPG.exe"


class HsjNativeFormatsUnitTests(unittest.TestCase):
    def test_parse_eve_bytes_synthetic_no_flags_prefix(self) -> None:
        # 1 group with 2 instructions starting immediately at g_off (no 4B flags header)
        g_off = 8 + 16
        table_end = g_off + 2 * 4
        i0 = struct.pack("<I", 0x35)
        i1 = struct.pack("<II", 0x01, 2)
        g_size = 2 * 4 + len(i0) + len(i1)
        blob = bytearray()
        blob.extend(struct.pack("<II", 1, g_off))
        blob.extend(struct.pack("<4I", g_off, 2, 0, g_size))
        blob.extend(struct.pack("<2I", table_end, table_end + len(i0)))
        blob.extend(i0)
        blob.extend(i1)

        parsed = audit_engine_formats.parse_eve_bytes(bytes(blob))
        self.assertEqual(parsed.num_groups, 1)
        self.assertEqual(len(parsed.groups[0]), 2)
        self.assertEqual(parsed.groups[0][0].opcode, 0x35)
        self.assertEqual(parsed.groups[0][0].size, 4)
        self.assertEqual(parsed.groups[0][1].opcode, 0x01)
        self.assertEqual(parsed.groups[0][1].size, 8)


@unittest.skipUnless((GAME_DIR / "Multimedia" / "Sys" / "Sys.DAT").is_file(), "Extracted hsj game assets missing")
class HsjNativeFormatsLiveAssetTests(unittest.TestCase):
    def test_full_audit_live_hsj_game_and_ychjl_cross_check(self) -> None:
        ychjl_path = YCHJL_EXE if YCHJL_EXE.is_file() else None
        rep = audit_engine_formats.run_full_audit(GAME_DIR, ychjl_path)

        eve = rep["eve"]
        self.assertEqual(eve["loose_106e_count"], 11)
        self.assertEqual(eve["total_unique_eves"], 230)
        self.assertEqual(eve["total_instructions"], 33765)
        self.assertEqual(eve["distinct_opcodes"], 74)

        op_map = {item["opcode_int"]: item for item in eve["opcodes"]}
        self.assertEqual(op_map[0x05]["size_bytes"], 12)
        self.assertEqual(op_map[0x05]["count"], 4892)
        self.assertEqual(op_map[0x3A]["size_bytes"], 34)
        self.assertEqual(op_map[0x35]["size_bytes"], 4)

        sci = rep["sci_pat_bak_mdt"]
        self.assertEqual(sci["mpmp_sci_count"], 223)
        self.assertEqual(sci["np_sci_count"], 267)
        self.assertEqual(sci["bak_exact_sci_mirrors"], 297)
        self.assertEqual(sci["filenpc_pat_count"], 223)
        self.assertEqual(sci["npvfl_pat_count"], 223)
        self.assertEqual(sci["dddes_sci"]["width"], 640)
        self.assertEqual(sci["dddes_sci"]["height"], 480)
        self.assertEqual(sci["mp3_list_count"], 57)
        self.assertEqual(sci["wav_list_count"], 21)
        self.assertEqual(sci["mdt"]["size"], 4004)

        tsf = rep["newgame_tsf"]
        self.assertEqual(tsf["size"], 122633)
        self.assertEqual(tsf["initial_map_sci"], "mp0309\\MPMP0309.SCI")
        self.assertEqual(len(tsf["party_slots"]), 9)

        pub = rep["public_tables"]
        self.assertEqual(len(pub), 19)
        for tbl_name in ("ail2", "api", "firttech", "magiccon", "battlegb", "enemy_ai", "layoutgr", "layoutteam", "miscinfo", "refinek", "shopitem"):
            self.assertTrue(pub[tbl_name]["exact_xor_pair"], f"{tbl_name} DAT/ENC mismatch")

        if ychjl_path is not None:
            ychjl = rep["ychjl_rpg_cross_check"]
            self.assertIsNotNone(ychjl)
            self.assertEqual(ychjl["eve_unique_handlers"], 88)
            self.assertEqual(ychjl["eve_mapped_opcodes"], 88)


if __name__ == "__main__":
    unittest.main()
