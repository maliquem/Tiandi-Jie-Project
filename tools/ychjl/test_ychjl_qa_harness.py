"""Unit tests for tools/ychjl/qa_harness.py (synthetic TSF builder, save backup guard, frame metrics, RQABUF pairing)."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from tools.ychjl import qa_harness


class TestYchjlQaHarness(unittest.TestCase):
    def test_build_synthetic_tsf_patches_place_and_map_without_length_change(self) -> None:
        base = bytearray(qa_harness.TSF_MIN_SIZE)
        base[0:10] = b"\xae\x4c\xab\x4a\xbb\xf6\xa9\xd0\xb6\xa1"
        base[qa_harness.TSF_MAP_OFFSET : qa_harness.TSF_MAP_OFFSET + 22] = b"MP0102B\\MPMP0102B.SCI\x00"

        patched = qa_harness.build_synthetic_tsf(bytes(base), place_label="Lan Zhou", map_sci="MP0101\\MPMP0101.SCI")
        self.assertEqual(len(patched), len(base))
        self.assertTrue(patched.startswith(b"Lan Zhou\x00"))
        self.assertEqual(
            patched[qa_harness.TSF_MAP_OFFSET : qa_harness.TSF_MAP_OFFSET + 20],
            b"MP0101\\MPMP0101.SCI\x00",
        )

        with self.assertRaises(ValueError):
            qa_harness.build_synthetic_tsf(b"short")
        with self.assertRaises(ValueError):
            qa_harness.build_synthetic_tsf(bytes(base), map_sci="A" * 30)

    def test_save_backup_guard_restores_existing_and_removes_new_saves(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            game = Path(td)
            save_dir = game / "multimedia" / "save"
            save_dir.mkdir(parents=True)
            s1 = save_dir / "Save001.TSF"
            s2 = save_dir / "Save002.TSF"
            s1.write_bytes(b"ORIG_SAVE_1")

            with qa_harness.SaveBackupGuard(game, ("Save001.TSF", "Save002.TSF")):
                s1.write_bytes(b"TEMP_OVERWRITE")
                s2.write_bytes(b"TEMP_NEW")
                self.assertEqual(s1.read_bytes(), b"TEMP_OVERWRITE")
                self.assertTrue(s2.is_file())

            self.assertEqual(s1.read_bytes(), b"ORIG_SAVE_1")
            self.assertFalse(s2.exists())

    def test_frame_stats_distinguishes_4_3_pillarbox_and_16_9_widescreen(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            # 1920x1080 exact 4:3 pillarbox (240px black bars on left and right)
            arr43 = np.zeros((1080, 1920, 3), dtype=np.uint8)
            arr43[:, 240:1680, :] = (120, 100, 80)
            p43 = Path(td) / "f43.png"
            Image.fromarray(arr43, "RGB").save(p43)
            st43 = qa_harness.frame_stats(p43)
            self.assertTrue(st43["is_1080p"])
            self.assertTrue(st43["is_exact_4_3_pillarbox"])
            self.assertFalse(st43["is_widescreen_16_9"])
            self.assertEqual(st43["left_bar_max"], 0)
            self.assertEqual(st43["right_bar_max"], 0)

            # 1920x1080 full 16:9 widescreen
            arr169 = np.full((1080, 1920, 3), (90, 110, 85), dtype=np.uint8)
            p169 = Path(td) / "f169.png"
            Image.fromarray(arr169, "RGB").save(p169)
            st169 = qa_harness.frame_stats(p169)
            self.assertTrue(st169["is_1080p"])
            self.assertTrue(st169["is_widescreen_16_9"])
            self.assertFalse(st169["is_exact_4_3_pillarbox"])

    def test_copy_frame_with_rqabuf_copies_companions_and_validates_png(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src_dir = Path(td) / "raw"
            out_dir = Path(td) / "out"
            src_dir.mkdir()
            p = src_dir / "frame_00001.png"
            Image.new("RGB", (64, 48), (50, 60, 70)).save(p)
            (src_dir / "frame_00001_final.rqabuf").write_bytes(b"RQABUF01_FINAL")
            (src_dir / "frame_00001_native_1x.rqabuf").write_bytes(b"RQABUF01_NATIVE")

            self.assertTrue(qa_harness.is_complete_png(p))
            copied = qa_harness.copy_frame_with_rqabuf(p, out_dir, "01_test")
            self.assertTrue(Path(copied["image"]).is_file())
            self.assertEqual(Path(copied["final_rqabuf"]).read_bytes(), b"RQABUF01_FINAL")
            self.assertEqual(Path(copied["native_rqabuf"]).read_bytes(), b"RQABUF01_NATIVE")

            trunc = src_dir / "frame_00002.png"
            trunc.write_bytes(b"\x89PNG\r\n\x1a\npartial")
            self.assertFalse(qa_harness.is_complete_png(trunc))


if __name__ == "__main__":
    unittest.main()
