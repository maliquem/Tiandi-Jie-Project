"""Unit tests for tools/smzz/qa_harness.py save/backup/frame/manifest helpers."""

from __future__ import annotations

import json
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from tools.smzz.qa_harness import (
    MIN_GCF_SIZE,
    SaveBackupGuard,
    build_synthetic_gcf,
    build_synthetic_gsf,
    frame_stats,
    is_complete_png,
    write_json_atomic,
    xor_a5,
)


class TestQaHarnessHelpers(unittest.TestCase):
    def _make_fake_gcf(self) -> bytes:
        dec = bytearray(MIN_GCF_SIZE + 16)
        struct.pack_into("<II", dec, 0, 7, 1)
        struct.pack_into("<5i", dec, 8, 0, 1, 5, 0, 0)  # stage=0, turn=1, +0x08=5, rpg=0, camp=0
        return xor_a5(bytes(dec))

    def test_xor_and_synthetic_gcf_and_gsf(self) -> None:
        base_gcf = self._make_fake_gcf()
        self.assertEqual(xor_a5(xor_a5(b"hello")), b"hello")

        gcf_t11 = build_synthetic_gcf(base_gcf, turn=11)
        dec_gcf = xor_a5(gcf_t11)
        self.assertEqual(struct.unpack_from("<I", dec_gcf, 8 + 4)[0], 11)
        self.assertEqual(struct.unpack_from("<i", dec_gcf, 8 + 8)[0], 5)

        gsf = build_synthetic_gsf(base_gcf, stage=2, turn=10, rpg_idx=5, camp_idx=-1, leader_level=14, gold=9999)
        self.assertEqual(len(gsf), 0x1A + 0xF20)
        hdr_stage, hdr_lvl = struct.unpack_from("<ii", gsf, 0)
        self.assertEqual((hdr_stage, hdr_lvl), (2, 14))
        self.assertTrue(gsf[8:22].startswith(b"12/18/26 14:30"))
        gc = xor_a5(gsf[0x1A:])
        self.assertEqual(struct.unpack_from("<5i", gc, 0), (2, 10, 5, 5, -1))

        with self.assertRaises(ValueError):
            build_synthetic_gcf(b"short", turn=1)
        with self.assertRaises(ValueError):
            build_synthetic_gsf(b"short", stage=0)

    def test_save_backup_guard_restores_on_exception(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            game_dir = Path(tmp)
            gcf = game_dir / "GAMEDATA.GCF"
            gsf = game_dir / "GD00.GSF"
            gcf.write_bytes(b"orig_gcf")
            self.assertFalse(gsf.exists())

            with self.assertRaises(RuntimeError):
                with SaveBackupGuard(game_dir):
                    gcf.write_bytes(b"mutated_gcf")
                    gsf.write_bytes(b"temp_gsf")
                    raise RuntimeError("boom")

            self.assertEqual(gcf.read_bytes(), b"orig_gcf")
            self.assertFalse(gsf.exists())

    def test_frame_stats_complete_png_and_atomic_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # 4:3 pillarboxed 1920x1080
            p43 = root / "p43.png"
            arr43 = np.zeros((1080, 1920, 3), dtype=np.uint8)
            arr43[:, 240:1680, :] = 120
            Image.fromarray(arr43).save(p43)
            st43 = frame_stats(p43)
            self.assertTrue(st43["is_1080p"])
            self.assertFalse(st43["is_widescreen_16_9"])
            self.assertEqual(st43["left_bar_luma"], 0.0)
            self.assertTrue(is_complete_png(p43))

            # 16:9 edge-to-edge 1920x1080
            p169 = root / "p169.png"
            arr169 = np.full((1080, 1920, 3), 90, dtype=np.uint8)
            Image.fromarray(arr169).save(p169)
            st169 = frame_stats(p169)
            self.assertTrue(st169["is_1080p"])
            self.assertTrue(st169["is_widescreen_16_9"])

            # Truncated file rejected
            trunc = root / "trunc.png"
            trunc.write_bytes(b"\x89PNG\r\n\x1a\n" + b"0" * 30)
            self.assertFalse(is_complete_png(trunc))

            # Atomic JSON write
            jpath = root / "manifest.json"
            write_json_atomic(jpath, [{"ok": True}])
            self.assertEqual(json.loads(jpath.read_text(encoding="utf-8")), [{"ok": True}])
            self.assertFalse(jpath.with_suffix(".json.tmp").exists())

    def test_alchemy_exe_header_unsigned_shr_cap(self) -> None:
        from tools.smzz.exe_strings import USER_FACING_EXE_STRINGS

        by_id = {e.entry_id: e for e in USER_FACING_EXE_STRINGS}
        for eid in ("exe_ui_select_item", "exe_ui_preview"):
            self.assertLessEqual(by_id[eid].max_width_px, 48, f"{eid} must stay <= 48px (8 ASCII chars)")
        exe_json = Path(__file__).resolve().parents[2] / "work" / "smzz" / "game" / "en" / "smzz_exe_strings.json"
        if exe_json.exists():
            data = json.loads(exe_json.read_text(encoding="utf-8"))
            entries = {e["entry_id"]: e["target"] for e in data.get("overrides", [])}
            for eid in ("exe_ui_select_item", "exe_ui_preview"):
                self.assertLessEqual(
                    len(entries[eid].encode("ascii")),
                    8,
                    f"{eid}={entries[eid]!r} exceeds 8-byte unsigned shr limit @ 0x00413886",
                )

    def test_heal_gameover_plaque_preserves_flank_grain(self) -> None:
        from tools.smzz.localize_saf import heal_gameover_plaque

        # Synthetic 216x330 RGBA plaque with textured left/right flanks and black text cutout in center
        rng = np.random.default_rng(42)
        arr = np.zeros((216, 330, 4), dtype=np.uint8)
        arr[:, :, :3] = rng.integers(120, 175, size=(216, 330, 3), dtype=np.uint8)
        arr[:, :, 3] = 255
        mask = np.zeros((216, 330), dtype=bool)
        mask[20:175, 110:205] = True
        arr[mask] = (0, 0, 0, 0)
        healed = heal_gameover_plaque(arr, mask)
        self.assertTrue((healed[mask, 3] == 255).all())
        # Frequency-split parchment grain keeps realistic texture variance (std ~10 vs <1.5 for flat harmonic fill)
        self.assertGreater(float(healed[mask, 0].std()), 8.0)


if __name__ == "__main__":
    unittest.main()
