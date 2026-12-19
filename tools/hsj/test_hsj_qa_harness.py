"""Pure Python stdlib unit tests for tools/hsj/qa_harness.py."""

from __future__ import annotations

import json
import subprocess
import struct
import tempfile
import unittest
from unittest import mock
import zlib
from pathlib import Path

from tools.hsj import qa_harness


def _write_test_png(path: Path, width: int, height: int, rgb_fn) -> None:
    """Minimal pure-stdlib RGB PNG writer for unit tests."""
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            r, g, b = rgb_fn(x, y)
            raw.extend((r & 0xFF, g & 0xFF, b & 0xFF))

    def chunk(ctype: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=1)
    blob = qa_harness.PNG_SIG + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")
    path.write_bytes(blob)


def _write_test_rqabuf(
    path: Path,
    width: int,
    height: int,
    pixel_fn,
    *,
    fmt: int = 2,
    semantic: int = 7,
    scale_factor: float = 2.25,
) -> None:
    pitch = width * 4
    payload = bytearray(pitch * height)
    for y in range(height):
        for x in range(width):
            r, g, b, a = pixel_fn(x, y)
            off = y * pitch + x * 4
            if fmt == 2:
                payload[off : off + 4] = bytes((b & 0xFF, g & 0xFF, r & 0xFF, a & 0xFF))
            else:
                payload[off : off + 4] = bytes((r & 0xFF, g & 0xFF, b & 0xFF, a & 0xFF))

    hdr = bytearray(64)
    struct.pack_into("<8sIIIHHIf", hdr, 0, b"RQABUF01", width, height, pitch, fmt, semantic, 0, scale_factor)
    struct.pack_into("<IIQ", hdr, 40, 0x0C, 0, len(payload))
    path.write_bytes(bytes(hdr) + bytes(payload))


class TestHsjQaHarness(unittest.TestCase):
    def test_build_synthetic_tsf_patches_place_and_map_without_length_change(self) -> None:
        base = bytearray(122633)
        base[0:6] = b"\xa6\x4c\xa4\xdf\xb4\xcc"
        base[qa_harness.TSF_MAP_OFFSET : qa_harness.TSF_MAP_OFFSET + 19] = b"mp0309\\MPMP0309.SCI"

        patched = qa_harness.build_synthetic_tsf(
            bytes(base),
            place_label="Wuxin Inn",
            map_sci="mp0101\\MPMP0101.SCI",
        )
        self.assertEqual(len(patched), len(base))
        self.assertTrue(patched.startswith(b"Wuxin Inn\x00"))
        self.assertEqual(
            patched[qa_harness.TSF_MAP_OFFSET : qa_harness.TSF_MAP_OFFSET + 20],
            b"mp0101\\MPMP0101.SCI\x00",
        )

        with self.assertRaises(ValueError):
            qa_harness.build_synthetic_tsf(b"short")
        with self.assertRaises(ValueError):
            qa_harness.build_synthetic_tsf(bytes(base), map_sci="A" * 60)

    def test_save_backup_guard_restores_on_normal_exit_and_exception(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            game = Path(td)
            save_dir = game / "Multimedia" / "Save"
            save_dir.mkdir(parents=True)
            s1 = save_dir / "Save01.TSF"
            s2 = save_dir / "Save02.TSF"
            s1.write_bytes(b"ORIG_SAVE_01")

            with qa_harness.SaveBackupGuard(game, ("Save01.TSF", "Save02.TSF")):
                s1.write_bytes(b"TEMP_OVERWRITE")
                s2.write_bytes(b"TEMP_CREATED")
                self.assertEqual(s1.read_bytes(), b"TEMP_OVERWRITE")
                self.assertTrue(s2.is_file())

            self.assertEqual(s1.read_bytes(), b"ORIG_SAVE_01")
            self.assertFalse(s2.exists())

            with self.assertRaises(RuntimeError):
                with qa_harness.SaveBackupGuard(game, ("Save01.TSF", "Save02.TSF")):
                    s1.write_bytes(b"BROKEN_TMP")
                    s2.write_bytes(b"LEAKED_TMP")
                    raise RuntimeError("boom")

            self.assertEqual(s1.read_bytes(), b"ORIG_SAVE_01")
            self.assertFalse(s2.exists())

    def test_read_png_ihdr_and_frame_stats_pillarbox_vs_widescreen(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p43 = Path(td) / "pillar43.png"
            _write_test_png(
                p43,
                1920,
                1080,
                lambda x, y: (120, 100, 80) if (240 <= x < 1680 and (x + y) % 3) else ((40, 30, 20) if 240 <= x < 1680 else (0, 0, 0)),
            )
            ihdr = qa_harness.read_png_ihdr(p43)
            self.assertEqual((ihdr["width"], ihdr["height"]), (1920, 1080))
            self.assertTrue(qa_harness.is_complete_png(p43))

            st43 = qa_harness.frame_stats(p43)
            self.assertTrue(st43["is_1080p"])
            self.assertTrue(st43["has_nonblack_variance"])
            self.assertTrue(st43["is_exact_4_3_pillarbox"])
            self.assertFalse(st43["is_widescreen_16_9"])
            self.assertEqual(st43["left_bar_max"], 0)
            self.assertEqual(st43["right_bar_max"], 0)

            p169 = Path(td) / "ws169.png"
            _write_test_png(
                p169,
                1920,
                1080,
                lambda x, y: (110, 130, 90) if ((x // 8 + y // 8) % 2 == 0) else (70, 90, 60),
            )
            st169 = qa_harness.frame_stats(p169)
            self.assertTrue(st169["is_1080p"])
            self.assertTrue(st169["has_nonblack_variance"])
            self.assertTrue(st169["is_widescreen_16_9"])
            self.assertFalse(st169["is_exact_4_3_pillarbox"])
            self.assertGreater(st169["left_bar_luma"], 5.0)
            self.assertGreater(st169["right_bar_luma"], 5.0)

    def test_inspect_rqabuf_and_validate_dump_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            r_ws = d / "frame_00000_final.rqabuf"
            _write_test_rqabuf(
                r_ws,
                1920,
                1080,
                lambda x, y: (90, 110, 70, 255) if (x % 4) else (50, 60, 40, 255),
                fmt=2,
                semantic=7,
                scale_factor=2.25,
            )
            r_nat = d / "frame_00000_native_1x.rqabuf"
            _write_test_rqabuf(
                r_nat,
                856,
                480,
                lambda x, y: (90, 110, 70, 255) if (x % 4) else (50, 60, 40, 255),
                fmt=2,
                semantic=8,
                scale_factor=1.0,
            )

            info_ws = qa_harness.inspect_rqabuf(r_ws)
            self.assertEqual(info_ws["magic"], "RQABUF01")
            self.assertTrue(info_ws["is_1080p"])
            self.assertTrue(info_ws["is_widescreen_16_9"])
            self.assertTrue(info_ws["has_nonblack_variance"])
            self.assertGreater(info_ws["left_bar_luma"], 5.0)
            self.assertGreater(info_ws["right_bar_luma"], 5.0)

            manifest_path = d / "manifest.json"
            manifest_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "project_id": "hsj",
                        "scene_id": "hsj_qa",
                        "frames": [
                            {
                                "frame_index": 0,
                                "buffers": {
                                    "native_1x": "frame_00000_native_1x.rqabuf",
                                    "final": "frame_00000_final.rqabuf",
                                },
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )
            validated = qa_harness.validate_dump_manifest(manifest_path)
            self.assertEqual(validated["frame_count"], 1)
            self.assertEqual(validated["native_1x"]["width"], 856)
            self.assertEqual(validated["final"]["width"], 1920)

            bad_rqa = d / "bad.rqabuf"
            bad_rqa.write_bytes(b"BADMAGIC" + b"\x00" * 64)
            with self.assertRaises(ValueError):
                qa_harness.inspect_rqabuf(bad_rqa)

    def test_run_headless_session_rejects_timeout_and_nonzero_exit(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            game = Path(td)
            exe_dir = game / "Exe"
            exe_dir.mkdir(parents=True)
            (exe_dir / "HsjNative.exe").write_bytes(b"MZ")
            dump_dir = game / "dump"

            # Non-zero exit code must raise RuntimeError even if a frame exists
            proc_fail = mock.MagicMock()
            proc_fail.pid = 4242
            proc_fail.returncode = 3
            proc_fail.poll.return_value = 3
            with mock.patch("tools.hsj.qa_harness.subprocess.Popen", return_value=proc_fail):
                with self.assertRaises(RuntimeError):
                    qa_harness.run_headless_session(game, dump_dir, ["--qa-scene=title"])

            # TimeoutExpired must terminate/kill exact child PID and raise RuntimeError
            proc_hang = mock.MagicMock()
            proc_hang.pid = 4343
            proc_hang.returncode = -1
            proc_hang.poll.return_value = None
            proc_hang.wait.side_effect = [
                subprocess.TimeoutExpired("HsjNative.exe", 1.0),
                0,
            ]
            with mock.patch("tools.hsj.qa_harness.subprocess.Popen", return_value=proc_hang):
                with self.assertRaises(RuntimeError):
                    qa_harness.run_headless_session(game, dump_dir, ["--qa-scene=title"], timeout_sec=1.0)
            proc_hang.terminate.assert_called_once()


if __name__ == "__main__":
    unittest.main()
