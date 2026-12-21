"""Unit tests for pure-stdlib tools/audit_trilogy_l10n.py."""

from __future__ import annotations

import json
from pathlib import Path
import struct
import tempfile
import unittest

from tools import audit_trilogy_l10n as audit
from tools.smzz import msg_codec as smzz_msg


class AuditTrilogyL10nTests(unittest.TestCase):
    def test_cjk_detection_ranges(self) -> None:
        self.assertFalse(audit.has_cjk("Hello, world! — 123 (ATK+5)"))
        self.assertTrue(audit.has_cjk("Hello 天地劫"))
        self.assertTrue(audit.has_cjk("Fullwidth：test"))
        self.assertTrue(audit.has_cjk("CJK punct。"))
        self.assertTrue(audit.has_cjk("Compat 豈"))
        self.assertTrue(audit.has_cjk("ExtA 㐀"))

    def test_raw_msg_stream_high_bytes_skips_control_codes(self) -> None:
        # <COLOR:#FFFFFF,#80FF00> + "OK" + <VAR:300> + "\n" + terminator
        ctrl = (
            b"\x00\x00" + struct.pack("<I", 1) + b"\xFF\xFF\xFF\x80\xFF\x00"
            + b"OK"
            + b"\x00\x00" + struct.pack("<IH", 2, 0x0180)
            + b"\x00\x01"
            + b"\x00\x02"
        )
        self.assertEqual(audit.scan_raw_msg_stream_high_bytes(ctrl), [])

        dirty = b"Hi " + "天".encode("cp950") + b"\x00\x02"
        self.assertEqual(audit.scan_raw_msg_stream_high_bytes(dirty), [3, 4])

    def test_msg_and_lis_binary_high_byte_scanners(self) -> None:
        clean_msg = smzz_msg.pack_msg_bytes(
            smzz_msg.MsgArchive([
                smzz_msg.MsgGroup(0, entries=[smzz_msg.MsgEntry(0, 0, "<COLOR:#FFFFFF,#808080>Ready", True)])
            ])
        )
        self.assertEqual(audit.scan_msg_binary_high_bytes(clean_msg), 0)

        dirty_msg = smzz_msg.pack_msg_bytes(
            smzz_msg.MsgArchive([
                smzz_msg.MsgGroup(0, entries=[smzz_msg.MsgEntry(0, 0, "Test 天", True)])
            ])
        )
        self.assertEqual(audit.scan_msg_binary_high_bytes(dirty_msg), 2)

        lis_payload = b"Hero\x00\x02"
        lis_hdr = struct.pack("<7I", 1, 20, 20, 1, 0, 4 + len(lis_payload), 0) + struct.pack("<I", 32)
        self.assertEqual(audit.scan_lis_binary_high_bytes(lis_hdr + lis_payload), 0)

        lis_bad = "天".encode("cp950") + b"\x00\x02"
        lis_hdr2 = struct.pack("<7I", 1, 20, 20, 1, 0, 4 + len(lis_bad), 0) + struct.pack("<I", 32)
        self.assertEqual(audit.scan_lis_binary_high_bytes(lis_hdr2 + lis_bad), 2)
        self.assertEqual(audit.scan_msg_binary_high_bytes(b"bad"), -1)
        self.assertEqual(audit.scan_lis_binary_high_bytes(b"bad"), -1)

    def test_fmv_json_validation_catches_cjk_and_overlap(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "subs.json"
            p.write_text(
                json.dumps({
                    "movies": {
                        "1.dat": [
                            {"start_frame": 10, "end_frame": 50, "en": "Clean line"},
                            {"start_frame": 45, "end_frame": 80, "en": "Bad 劍"},
                        ]
                    }
                }),
                encoding="utf-8",
            )
            res = audit._check_fmv_json(p, ["1.dat", "2.dat"], expected_cues=2, expected_sub_movies=1)
            self.assertEqual(res["cjk_in_en"], 1)
            self.assertEqual(res["overlaps"], 1)
            self.assertEqual(res["unsubtitled_movies"], ["2.dat"])

    def test_vwf_width_strip_tags(self) -> None:
        widths = {"A": 8, " ": 4, "i": 3}
        self.assertEqual(audit.measure_vwf_line("=b<COLOR:#FFFFFF,#000000>A i/t", widths, 10, 60), 15)
        self.assertEqual(audit.measure_vwf_line("A <VAR:1>", widths, 10, 60), 72)

    def test_tsf_cjk_inspection(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "NewGame.TSF"
            buf = bytearray(0xD000)
            t = "客棧房間".encode("cp950")
            buf[: len(t)] = t
            base = 0xBC00 + 848
            struct.pack_into("<iii", buf, base, 1, 1, 0)
            nm = "夏侯儀".encode("cp950")
            buf[base + 0x0C : base + 0x0C + len(nm)] = nm
            p.write_bytes(buf)
            info = audit._inspect_tsf_cjk(p)
            self.assertTrue(info["title_raw_cjk"])
            self.assertEqual(len(info["party_cjk_slots"]), 1)
            self.assertEqual(info["party_cjk_slots"][0]["name"], "夏侯儀")

    def test_phase6_style_violations_scanner(self) -> None:
        self.assertEqual(
            audit.find_phase6_style_violations("Qianyang, wait! Master Mu said the elders are ready."),
            [],
        )
        calque_hits = audit.find_phase6_style_violations("Second Senior\nBrother, wait for Junior Sister!")
        self.assertEqual([k for k, _ in calque_hits], ["calque", "calque"])
        wooden_hits = audit.find_phase6_style_violations("This lowly one says: Please guide me well.")
        self.assertEqual([k for k, _ in wooden_hits], ["wooden", "wooden"])
        archaic_hits = audit.find_phase6_style_violations("Thou knowest not whither o'er the sea.")
        self.assertEqual([k for k, _ in archaic_hits], ["archaic", "archaic", "archaic"])

    def test_fmv_json_validation_catches_phase6_violations(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "subs.json"
            p.write_text(
                json.dumps({
                    "movies": {
                        "6.dat": [
                            {"start_frame": 10, "end_frame": 50, "en": "Here they come, Junior Sister!"},
                            {"start_frame": 60, "end_frame": 100, "en": "Please guide me well, thou fool."},
                        ]
                    }
                }),
                encoding="utf-8",
            )
            res = audit._check_fmv_json(p, ["6.dat"], expected_cues=2, expected_sub_movies=1)
            self.assertEqual(res["phase6_violations"], 3)
            self.assertTrue(any("Phase 6 calque" in e for e in res["errors"]))
            self.assertTrue(any("Phase 6 wooden" in e for e in res["errors"]))
            self.assertTrue(any("Phase 6 archaic" in e for e in res["errors"]))


if __name__ == "__main__":
    unittest.main()
