"""Unit tests for tools/build_release.py (pure Python stdlib)."""

from __future__ import annotations

import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import build_release as br


def _write_bytes(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def _write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def _make_png(path: Path, width: int, height: int, rgb: tuple[int, int, int]) -> None:
    row = bytes([0]) + bytes(rgb) * width
    raw = row * height

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png_bytes = br.PNG_SIG + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, level=1)) + chunk(b"IEND", b"")
    _write_bytes(path, png_bytes)


def _populate_mock_work(work_root: Path) -> None:
    # --- smzz ---
    smzz = work_root / "smzz" / "game"
    for rel in ("Sm_win2.exe", "ddraw.dll", "binkw32.dll", "mss32.dll", "MP3DEC.ASI", "GAMEDATA.GCF"):
        _write_bytes(smzz / rel, b"MZ" + rel.encode("ascii"))
    for forbidden in ("Sm_win1.exe", "Swordman.exe", "SWORDMAN.LOG", "GD00.GSF", "SAVE01.SAV", "Stage/x.tmp"):
        _write_bytes(smzz / forbidden, b"JUNK")
    _write_bytes(smzz / "_diag" / "frame_0000.png", b"PNG")
    _write_bytes(smzz / "_diag" / "test.rqabuf", b"RQABUF01")
    _write_bytes(smzz / "Movie" / "Movie_00.mov", b"BIKf" + b"\x11" * (300 * 1024))
    _write_text(smzz / "en" / "smzz_exe_strings.json", "{}")
    _write_text(smzz / "en" / "smzz_fmv_subtitles.json", "{}")
    _write_text(smzz / "hd" / "bucket_b_manifest.json", "{}")
    _write_text(
        smzz / "smzz_runtime.ini",
        "; header\n[video]\nwindow_width=1280\nwindow_height=720\nfullscreen=1\nwidescreen=0\nhd_2d=0\n[l10n]\nlang=zh\n[qa]\nqa_dump_dir=C:\\tmp\\old\n[controls]\nact_confirm_keys=Enter,None\nact_confirm_pads=A,None\n",
    )

    # --- ychjl ---
    ychjl = work_root / "ychjl" / "game"
    for rel in ("exe/RPG.exe", "exe/ddraw.dll", "exe/binkw32.dll", "exe/Bass.dll", "exe/ijl10.dll"):
        _write_bytes(ychjl / rel, b"MZ" + rel.encode("ascii"))
    for junk in ("exe/FDebug.txt", "exe/ychjl_runtime.log", "multimedia/save/Save001.TSF", "multimedia/save/Save002.TSF"):
        _write_bytes(ychjl / junk, b"JUNK")
    _write_bytes(ychjl / "multimedia" / "save" / "NewGame.TSF", b"TSF0")
    _write_bytes(ychjl / "multimedia" / "Map" / "big.dat", b"DAT" + b"\x22" * (300 * 1024))
    _write_text(ychjl / "en" / "ychjl_exe_strings.json", "{}")
    _write_text(ychjl / "en" / "ychjl_fmv_subtitles.json", "{}")
    _write_text(ychjl / "hd" / "bucket_b_manifest.json", "{}")
    _write_text(
        ychjl / "exe" / "ychjl_runtime.ini",
        "[display]\nwindow_width=800\nwindow_height=600\nfullscreen=1\n[l10n]\nlanguage=zh\nvwf=0\nwidescreen=0\nfmv_subtitles=0\nhd_2d=0\n[qa]\nheadless=1\nqa_dump_dir=x\nqa_exit_after_dumps=5\n[controls]\nact_confirm_keys=Enter,None\nact_confirm_pads=A,None\n",
    )

    # --- hsj ---
    hsj = work_root / "hsj" / "game"
    for rel in ("Exe/HsjNative.exe", "Exe/binkw32.dll", "Exe/Bass.dll", "Exe/version.dat", "Nascence.dat"):
        _write_bytes(hsj / rel, b"HSJ" + rel.encode("ascii"))
    for forbidden in (
        "Exe/Rpg.exe",
        "Exe/Rpg_sforce_orig.exe",
        "Exe/protect.dll",
        "Exe/Rpg.mdb",
        "Exe/ExeRPG.MDB",
        "Exe/ddraw.dll",
        "Exe/Debug_pro.TXT",
        "Exe/hsj_runtime.log",
        "Multimedia/Save/Save01.TSF",
        "Multimedia/Save/Save10.TSF",
    ):
        _write_bytes(hsj / forbidden, b"BAD")
    _write_bytes(hsj / "Multimedia" / "Save" / "NewGame.TSF", b"TSF1")
    _write_bytes(hsj / "Multimedia" / "Music" / "Music.DAT", b"MUS" + b"\x33" * (300 * 1024))
    _write_text(hsj / "en" / "font_widths.json", "{}")
    _write_text(hsj / "en" / "hsj_fmv_subtitles.json", "{}")
    _write_text(hsj / "hd" / "bucket_b_manifest.json", "{}")
    _write_text(
        hsj / "Exe" / "hsj_runtime.ini",
        "[display]\nwindow_width=1280\nwindow_height=720\nfullscreen=1\n[l10n]\nlanguage=zh\nvwf=0\nwidescreen=0\nfmv_subtitles=0\nhd_2d=0\n[qa]\nheadless=1\nqa_dump_dir=foo\nqa_exit_after_dumps=1\n[controls]\nact_confirm_keys=Enter,Space\nact_confirm_pads=A,None\n",
    )


class BuildReleaseTests(unittest.TestCase):
    def test_exclusion_filters(self) -> None:
        self.assertFalse(br.should_include_rel_path("hsj", "Exe/Rpg.exe"))
        self.assertFalse(br.should_include_rel_path("hsj", "Exe/Rpg_sforce_orig.exe"))
        self.assertFalse(br.should_include_rel_path("hsj", "Exe/protect.dll"))
        self.assertFalse(br.should_include_rel_path("hsj", "Exe/Rpg.mdb"))
        self.assertFalse(br.should_include_rel_path("hsj", "Exe/ExeRPG.MDB"))
        self.assertFalse(br.should_include_rel_path("hsj", "Exe/ddraw.dll"))
        self.assertFalse(br.should_include_rel_path("hsj", "Exe/Debug_pro.TXT"))
        self.assertTrue(br.should_include_rel_path("hsj", "Exe/HsjNative.exe"))
        self.assertTrue(br.should_include_rel_path("hsj", "Exe/version.dat"))
        self.assertTrue(br.should_include_rel_path("hsj", "Multimedia/Save/NewGame.TSF"))
        self.assertFalse(br.should_include_rel_path("hsj", "Multimedia/Save/Save01.TSF"))

        self.assertFalse(br.should_include_rel_path("ychjl", "exe/FDebug.txt"))
        self.assertFalse(br.should_include_rel_path("ychjl", "exe/ychjl_runtime.log"))
        self.assertFalse(br.should_include_rel_path("ychjl", "multimedia/save/Save001.TSF"))
        self.assertTrue(br.should_include_rel_path("ychjl", "multimedia/save/NewGame.TSF"))

        self.assertFalse(br.should_include_rel_path("smzz", "Sm_win1.exe"))
        self.assertFalse(br.should_include_rel_path("smzz", "Swordman.exe"))
        self.assertFalse(br.should_include_rel_path("smzz", "GD00.GSF"))
        self.assertFalse(br.should_include_rel_path("smzz", "_diag/frame_0000.png"))
        self.assertFalse(br.should_include_rel_path("smzz", "Stage/a.rqabuf"))
        self.assertTrue(br.should_include_rel_path("smzz", "GAMEDATA.GCF"))
        self.assertTrue(br.should_include_rel_path("smzz", "Sm_win2.exe"))

    def test_build_release_isolation_hardlinks_and_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            work_root = root / "work"
            release_root = root / "Release"
            _populate_mock_work(work_root)

            def fake_smoke(slug: str, rroot: Path) -> dict:
                spec = br.GAME_SPECS[slug]
                gdir = rroot / spec.folder_name
                # Simulate runtime log + FDebug.txt emission during smoke and verify cleanup removes them
                _write_text(gdir / Path(spec.exe_rel).parent / f"{slug}_runtime.log", "smoke")
                if slug == "ychjl":
                    _write_text(gdir / "exe" / "FDebug.txt", "debug output")
                cleaned = br.cleanup_release_artifacts(gdir, slug=slug)
                return {
                    "smoke_1080p_passed": True,
                    "returncode": 0,
                    "sample_frame": "frame_0000.png",
                    "frame_stats": {"width": 1920, "height": 1080, "is_1080p": True},
                    "cleaned_smoke_artifacts": cleaned,
                }

            manifest = br.build_all_releases(
                work_root=work_root,
                release_root=release_root,
                verify_smoke=True,
                smoke_runner=fake_smoke,
            )

            self.assertFalse(manifest["starforce_files_present"])
            self.assertTrue(manifest["all_smoke_1080p_passed"])
            manifest_file = release_root / "release_manifest.json"
            self.assertTrue(manifest_file.is_file())
            parsed = json.loads(manifest_file.read_text(encoding="utf-8"))
            self.assertEqual(set(parsed["games"].keys()), {"smzz", "ychjl", "hsj"})

            # Verify no doubled CR (\r\r\n) in generated launchers and READMEs, plus CRT-Lottes default
            for slug, spec in br.GAME_SPECS.items():
                gdir = release_root / spec.folder_name
                for gen_name in (spec.launcher_name, "README.txt"):
                    raw_gen = (gdir / gen_name).read_bytes()
                    self.assertNotIn(b"\r\r\n", raw_gen, f"Doubled CRLF in {slug}/{gen_name}")
                    self.assertIn(b"\r\n", raw_gen)
                readme_text = (gdir / "README.txt").read_text(encoding="utf-8")
                ini_text = (gdir / spec.ini_rel).read_text(encoding="utf-8")
                self.assertIn("Lottes Shadow Mask", readme_text)
                self.assertIn("60 Hz motion & animation interpolation (F8 live toggle)", readme_text)
                self.assertIn("F1 / Home = In-Game Settings, CRT & Controls Menu (Tab 3: Gamepad & Remapping)", readme_text)
                self.assertIn("Start+Back = Pad Menu", readme_text)
                self.assertIn("F11 = Borderless Window", readme_text)
                self.assertIn("F8  : Toggle 60 Hz motion & animation interpolation", readme_text)
                self.assertIn("[controls]", ini_text)
                self.assertIn("act_confirm_pads=A,None", ini_text)
                self.assertIn("crt_mode=lottes", ini_text)
                self.assertIn("motion_interp=1", ini_text)
                self.assertIn("borderless_window=0", ini_text)
                self.assertIn("start_borderless=0", ini_text)
                self.assertIn("borderless_fit=monitor", ini_text)
                self.assertIn("crt_sharpness=3.00", ini_text)
                self.assertIn("crt_curvature=0.000", ini_text)
                self.assertIn("crt_brightness=1.00", ini_text)
                self.assertIn("vwf=1", ini_text)
                self.assertIn("fmv_subtitles=1", ini_text)

            # Check physical copy independence on .ini and NewGame.TSF vs hardlink on >=256KB archives
            hsj_dir = release_root / br.GAME_SPECS["hsj"].folder_name
            self.assertFalse((hsj_dir / "Exe" / "Rpg.exe").exists())
            self.assertFalse((hsj_dir / "Exe" / "protect.dll").exists())
            self.assertFalse((hsj_dir / "Exe" / "ddraw.dll").exists())
            self.assertFalse((hsj_dir / "Exe" / "hsj_runtime.log").exists())
            self.assertFalse((hsj_dir / "Multimedia" / "Save" / "Save01.TSF").exists())
            self.assertTrue((hsj_dir / "Multimedia" / "Save" / "NewGame.TSF").is_file())
            self.assertTrue((hsj_dir / "Play Huan Shen Jie.bat").is_file())
            self.assertTrue((hsj_dir / "README.txt").is_file())

            ini_copy = hsj_dir / "Exe" / "hsj_runtime.ini"
            tsf_copy = hsj_dir / "Multimedia" / "Save" / "NewGame.TSF"
            big_arc = hsj_dir / "Multimedia" / "Music" / "Music.DAT"
            self.assertEqual(os.stat(ini_copy).st_nlink, 1)
            self.assertEqual(os.stat(tsf_copy).st_nlink, 1)
            self.assertGreaterEqual(os.stat(big_arc).st_nlink, 2)

            # Mutating Release INI must never alter work/ INI
            ini_copy.write_text("edited=1\n", encoding="utf-8")
            self.assertIn("language=zh", (work_root / "hsj" / "game" / "Exe" / "hsj_runtime.ini").read_text(encoding="utf-8"))

            # Verify ychjl and smzz folders
            ychjl_dir = release_root / br.GAME_SPECS["ychjl"].folder_name
            self.assertTrue((ychjl_dir / "Play Youcheng Huanjian Lu.bat").is_file())
            self.assertFalse((ychjl_dir / "exe" / "FDebug.txt").exists())
            self.assertFalse((ychjl_dir / "multimedia" / "save" / "Save001.TSF").exists())

            smzz_dir = release_root / br.GAME_SPECS["smzz"].folder_name
            self.assertTrue((smzz_dir / "Play Shenmo Zhizun Zhuan.bat").is_file())
            self.assertFalse((smzz_dir / "Sm_win1.exe").exists())
            self.assertFalse((smzz_dir / "Swordman.exe").exists())
            self.assertFalse((smzz_dir / "GD00.GSF").exists())
            self.assertFalse((smzz_dir / "_diag").exists())
            self.assertIn("headless=0", (smzz_dir / "smzz_runtime.ini").read_text(encoding="utf-8"))

            # Verify verify_release_structure catches forbidden Debug_pro.TXT and FDebug.txt
            _write_text(hsj_dir / "Exe" / "Debug_pro.TXT", "leak")
            _write_text(ychjl_dir / "exe" / "FDebug.txt", "leak")
            audit = br.verify_release_structure(release_root)
            self.assertFalse(audit["valid"])
            self.assertTrue(audit["games"]["hsj"]["starforce_files_present"])
            self.assertIn("exe/FDebug.txt", audit["games"]["ychjl"]["stray_artifacts"])

    def test_inspect_png_1080p_stdlib(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "frame_0000.png"
            _make_png(p, 1920, 1080, (64, 128, 192))
            st = br.inspect_png_1080p(p)
            self.assertTrue(st["is_1080p"])
            self.assertEqual(st["width"], 1920)
            self.assertEqual(st["height"], 1080)
            self.assertGreater(st["mean_luma"], 100.0)
            self.assertEqual(st["nonblack_ratio"], 1.0)
            self.assertTrue(br._is_bright_1080p(st))
            self.assertFalse(br._is_bright_1080p({"is_1080p": True, "mean_luma": 2.5, "nonblack_ratio": 0.005}))


if __name__ == "__main__":
    unittest.main()
