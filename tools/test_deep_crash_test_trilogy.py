"""Unit tests for tools/deep_crash_test_trilogy.py."""

from __future__ import annotations

from pathlib import Path
import sys
import unittest

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import deep_crash_test_trilogy as dct


class DeepCrashTestTrilogyUnitTests(unittest.TestCase):
    def test_measure_ychjl_ascii_run_px(self) -> None:
        line = b"\"It's no use. I can't call back anything from that dream..."
        w0 = dct.measure_ychjl_ascii_run_px(line, 0)
        w5 = dct.measure_ychjl_ascii_run_px(line, 5)
        self.assertEqual(w0, 569)
        self.assertEqual(w5, 569 + len(line) * 5)
        self.assertGreaterEqual(124 + w5, 984)
        self.assertLessEqual(60 + w0, 640)

    def test_measure_ignores_inline_tags(self) -> None:
        self.assertEqual(dct.measure_ychjl_ascii_run_px(b"=bHi=0/z", 0), dct.measure_ychjl_ascii_run_px(b"Hi", 0))

    def test_static_audits_against_release(self) -> None:
        for slug, fn in (
            ("smzz", dct.audit_smzz_static),
            ("ychjl", dct.audit_ychjl_static),
            ("hsj", dct.audit_hsj_static),
        ):
            gdir = dct.RELEASE_DIRS[slug]
            if gdir.exists():
                rep = fn(gdir)
                self.assertTrue(rep["ok"], f"{slug} static audit failed: {rep}")
                if slug == "ychjl":
                    self.assertEqual(rep["over_580_compact"], 0)
                    self.assertGreater(rep["legacy_extra5_crash_lines"], 0)


if __name__ == "__main__":
    unittest.main()
