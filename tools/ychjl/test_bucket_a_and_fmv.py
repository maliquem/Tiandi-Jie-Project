"""Unit and real-asset verification tests for ychjl Phase 4A:
- Complete 7/7 Bink FMV literary EN subtitles (80 cues, mask_bottom_bar on 7.Dat/8.Dat)
- Complete 57/57 Bucket-A .SF2 ZH -> EN graphical localization & container repacking
"""

from __future__ import annotations

import hashlib
import json
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from tools.audit_trilogy_l10n import find_phase6_style_violations
from tools.ychjl import classify_assets, dat_codec, fmv_subtitles, localize_bucket_a_sf2, msg_codec, sf2_codec

REPO_ROOT = Path(__file__).resolve().parents[2]
_GAME_DIR_CANDIDATES = [
    REPO_ROOT / "work" / "ychjl" / "game",
    Path(r"C:\src\Tiandi Jie Project-ychjl\work\ychjl\game"),
]
GAME_DIR = next((p for p in _GAME_DIR_CANDIDATES if (p / "multimedia" / "Sys" / "Sys.dat").is_file()), _GAME_DIR_CANDIDATES[0])
EN_DIR = GAME_DIR / "en"
SOURCE_FMV_JSON = REPO_ROOT / "traducao" / "ychjl" / "fmv_subtitles_en.json"
RUNTIME_FMV_JSON = EN_DIR / "ychjl_fmv_subtitles.json"


class TestFmvSubtitlesComplete(unittest.TestCase):
    def test_catalog_covers_all_7_zh_movies_and_strict_invariants(self) -> None:
        issues = fmv_subtitles.validate_fmv_subtitles_catalog(require_all_zh_movies=True)
        self.assertEqual(issues, [])

        zh_movies = {m["file"] for m in fmv_subtitles.YCHJL_FMV_AUDIT if m["has_zh_text"]}
        self.assertEqual(zh_movies, {"1.Dat", "2.Dat", "3.Dat", "7.Dat", "8.Dat", "9.Dat", "10.Dat"})
        self.assertEqual(set(fmv_subtitles.YCHJL_FMV_SUBTITLES_CATALOG.keys()), zh_movies)

        # Verify expected cue counts per movie (80 total)
        counts = {k: len(v) for k, v in fmv_subtitles.YCHJL_FMV_SUBTITLES_CATALOG.items()}
        self.assertEqual(counts["1.Dat"], 1)
        self.assertEqual(counts["2.Dat"], 2)
        self.assertEqual(counts["3.Dat"], 5)
        self.assertEqual(counts["7.Dat"], 26)
        self.assertEqual(counts["8.Dat"], 26)
        self.assertEqual(counts["9.Dat"], 19)
        self.assertEqual(counts["10.Dat"], 1)
        self.assertEqual(sum(counts.values()), 80)

        # 7.Dat and 8.Dat must mask bottom letterbox bar on 100% of cues
        for mov in ("7.Dat", "8.Dat"):
            for cue in fmv_subtitles.YCHJL_FMV_SUBTITLES_CATALOG[mov]:
                self.assertTrue(cue["mask_bottom_bar"], f"{mov} cue missing mask_bottom_bar=True")

        # All EN subtitles must be printable ASCII (+ newline)
        for mov, cues in fmv_subtitles.YCHJL_FMV_SUBTITLES_CATALOG.items():
            for i, cue in enumerate(cues):
                for ch in cue["en"]:
                    self.assertTrue(
                        ch == "\n" or (0x20 <= ord(ch) <= 0x7E),
                        f"Non-ASCII char {ch!r} in {mov}[{i}]",
                    )

    def test_validator_rejects_unmasked_letterbox_and_missing_movie(self) -> None:
        bad_mask = {"7.Dat": [{"start_frame": 14, "end_frame": 83, "en": "Test", "mask_bottom_bar": False}]}
        issues = fmv_subtitles.validate_fmv_subtitles_catalog(bad_mask)
        self.assertTrue(any("mask_bottom_bar" in msg for msg in issues))

        missing_issues = fmv_subtitles.validate_fmv_subtitles_catalog(
            {"10.Dat": [{"start_frame": 15, "end_frame": 102, "en": "DEFEATED"}]},
            require_all_zh_movies=True,
        )
        self.assertGreaterEqual(len(missing_issues), 6)

    def test_tracked_source_and_runtime_json_parity(self) -> None:
        self.assertTrue(SOURCE_FMV_JSON.is_file(), f"Missing {SOURCE_FMV_JSON}")
        src = json.loads(SOURCE_FMV_JSON.read_text(encoding="utf-8"))
        self.assertEqual(src["movie_count"], 7)
        self.assertEqual(src["total_cues"], 80)
        self.assertEqual(
            fmv_subtitles.validate_fmv_subtitles_catalog(src["movies"], require_all_zh_movies=True),
            [],
        )
        if RUNTIME_FMV_JSON.is_file():
            rt = json.loads(RUNTIME_FMV_JSON.read_text(encoding="utf-8"))
            self.assertEqual(src, rt)

    def test_phase_6_2b_anti_calque_anti_wooden_anti_archaic(self) -> None:
        sources = [("catalog", fmv_subtitles.YCHJL_FMV_SUBTITLES_CATALOG)]
        if SOURCE_FMV_JSON.is_file():
            sources.append(("tracked_json", json.loads(SOURCE_FMV_JSON.read_text(encoding="utf-8"))["movies"]))
        if RUNTIME_FMV_JSON.is_file():
            sources.append(("runtime_json", json.loads(RUNTIME_FMV_JSON.read_text(encoding="utf-8"))["movies"]))
        for label, movies in sources:
            for mov, cues in movies.items():
                for i, cue in enumerate(cues):
                    en = cue["en"]
                    hits = find_phase6_style_violations(en)
                    self.assertEqual(
                        hits,
                        [],
                        f"Banned Phase 6.2B phrase {hits!r} in {label} {mov}[{i}]: {en!r}",
                    )


class TestBucketALocalizerSynthetic(unittest.TestCase):
    def test_inpaint_harmonic_fills_masked_region_cleanly(self) -> None:
        arr = np.full((24, 24, 4), [220, 200, 160, 255], dtype=np.uint8)
        arr[8:16, 8:16] = [20, 10, 5, 255]
        mask = np.zeros((24, 24), dtype=bool)
        mask[8:16, 8:16] = True
        out = localize_bucket_a_sf2._inpaint_harmonic(arr, mask, iterations=80)
        # Interior must converge to surrounding parchment color
        self.assertLess(np.abs(out[12, 12, :3].astype(int) - np.array([220, 200, 160])).max(), 3)
        # Outside pixels must remain untouched
        np.testing.assert_array_equal(out[0:6, 0:6], arr[0:6, 0:6])

    def test_pixel_text_and_glow_pill_helpers(self) -> None:
        arr = np.full((19, 17, 4), [230, 210, 170, 255], dtype=np.uint8)
        localize_bucket_a_sf2._draw_pixel_text(arr, "EV", 8, 9, compact=True)
        self.assertTrue((arr[:, :, 0] < 80).any())

        pill = localize_bucket_a_sf2._render_glow_pill_tab(Image.new("RGBA", (54, 34), (0, 0, 0, 0)), "Attack")
        self.assertEqual(pill.size, (54, 34))
        parr = np.asarray(pill)
        self.assertEqual(parr[0, 0, 3], 0)
        self.assertEqual(parr[17, 27, 3], 255)


class TestBucketARepackedLiveAssets(unittest.TestCase):
    def test_all_72_bucket_a_repacked_in_en_overlay(self) -> None:
        if not (GAME_DIR / "multimedia" / "Sys" / "Sys.dat").is_file():
            self.skipTest("Extracted ychjl game assets not present")
        if not (EN_DIR / "multimedia" / "MenusDir.DAT").is_file():
            self.skipTest("Localized EN containers not generated yet")

        rep = classify_assets.scan_game_assets(GAME_DIR)
        bucket_a = rep["bucket_a_entries"]
        self.assertEqual(len(bucket_a), 81)

        orig_dats = {
            "multimedia/MenusDir.DAT": dat_codec.parse_dat_bytes((GAME_DIR / "multimedia/MenusDir.DAT").read_bytes()),
            "multimedia/fight/ItfDir.DAT": dat_codec.parse_dat_bytes((GAME_DIR / "multimedia/fight/ItfDir.DAT").read_bytes()),
            "multimedia/Sys/Sys.dat": dat_codec.parse_dat_bytes((GAME_DIR / "multimedia/Sys/Sys.dat").read_bytes()),
        }
        en_dats = {
            rel: dat_codec.parse_dat_bytes((EN_DIR / rel).read_bytes())
            for rel in orig_dats
        }

        # 1. Verify merged EN NAMELIST.LIS inside Sys.dat has 0 CJK chars and matches loose EN Namelist.lis
        en_sys_nl = en_dats["multimedia/Sys/Sys.dat"].get_file("NAMELIST.LIS")
        self.assertIsNotNone(en_sys_nl)
        loose_en_nl = EN_DIR / "multimedia/Sys/Namelist.lis"
        if loose_en_nl.is_file():
            self.assertEqual(en_sys_nl.payload, loose_en_nl.read_bytes())
        lis = msg_codec.parse_lis_bytes(en_sys_nl.payload)
        for e in lis.entries:
            self.assertFalse(
                any(0x4E00 <= ord(ch) <= 0x9FFF for ch in e.text),
                f"CJK leaked in Sys.dat::NAMELIST.LIS entry {e.key}: {e.text!r}",
            )

        # 2. Verify loose men4010.SF2 exists and is byte-identical to MenusDir.DAT::MEN4010
        loose_en_4010 = (EN_DIR / "multimedia/menus/men4010.SF2").read_bytes()
        menus_en_4010 = next(
            e.payload for e in en_dats["multimedia/MenusDir.DAT"].iter_files() if Path(e.name).stem.upper() == "MEN4010"
        )
        self.assertEqual(loose_en_4010, menus_en_4010)

        # 3. Verify all 57 Bucket-A SF2s parse cleanly, preserve frame counts & dimensions, and differ from ZH originals
        bucket_a_paths_by_dat = {rel: set() for rel in orig_dats}
        total_frames = 0
        for it in bucket_a:
            c = it["container"]
            ep = it["entry_path"]
            if c == "<loose>":
                orig_raw = (GAME_DIR / ep).read_bytes()
                en_raw = (EN_DIR / ep).read_bytes()
            else:
                bucket_a_paths_by_dat[c].add(ep.lower())
                orig_raw = orig_dats[c].get_file(ep).payload
                en_raw = en_dats[c].get_file(ep).payload
            self.assertNotEqual(
                hashlib.sha256(orig_raw).digest(),
                hashlib.sha256(en_raw).digest(),
                f"Bucket-A asset was not modified: {c}:{ep}",
            )
            orig_sf2 = sf2_codec.parse_sf2_bytes(orig_raw)
            en_sf2 = sf2_codec.parse_sf2_bytes(en_raw)
            self.assertEqual(orig_sf2.frame_count, en_sf2.frame_count)
            self.assertEqual(orig_sf2.anim_count, en_sf2.anim_count)
            numeral_stems = {
                "MEN0028", "MEN0029", "MEN1016", "MEN1017", "MEN1018", "MEN1019",
                "MEN1026", "MEN1027", "MEN1028", "MEN1029",
            }
            is_numeral = Path(ep).stem.upper() in numeral_stems
            for fi in range(orig_sf2.frame_count):
                if is_numeral:
                    # Arabic digits normalize flat '一' (h=3) up to the sheet canvas height for uniform baselines.
                    self.assertGreaterEqual(en_sf2.frames[fi].pixel_w, orig_sf2.frames[fi].pixel_w)
                    self.assertGreaterEqual(en_sf2.frames[fi].pixel_h, orig_sf2.frames[fi].pixel_h)
                    self.assertLessEqual(en_sf2.frames[fi].pixel_w, en_sf2.canvas_w)
                    self.assertLessEqual(en_sf2.frames[fi].pixel_h, en_sf2.canvas_h)
                else:
                    self.assertEqual(
                        (orig_sf2.frames[fi].pixel_w, orig_sf2.frames[fi].pixel_h),
                        (en_sf2.frames[fi].pixel_w, en_sf2.frames[fi].pixel_h),
                        f"Frame dim mismatch on {c}:{ep} f{fi}",
                    )
            total_frames += en_sf2.frame_count
        self.assertGreaterEqual(total_frames, 616)

        # 4. Verify ALL non-Bucket-A entries in MenusDir/ItfDir/Sys.dat (except NAMELIST.LIS) are 100% SHA-256 unchanged
        for rel, orig_arc in orig_dats.items():
            en_arc = en_dats[rel]
            for orig_e in orig_arc.iter_files():
                low = orig_e.rel_path.lower()
                if low in bucket_a_paths_by_dat[rel]:
                    continue
                if rel == "multimedia/Sys/Sys.dat" and low == "namelist.lis":
                    continue
                en_e = en_arc.get_file(orig_e.rel_path)
                self.assertIsNotNone(en_e)
                self.assertEqual(
                    hashlib.sha256(orig_e.payload).digest(),
                    hashlib.sha256(en_e.payload).digest(),
                    f"Non-Bucket-A entry modified unexpectedly: {rel}:{orig_e.rel_path}",
                )

        # 5. Verify MEN4010..4014 left Chinese title strip (x=15..35, y=14..166) matches pristine blank card (f83)
        en_4010_sf2 = sf2_codec.parse_sf2_bytes(menus_en_4010)
        blank_arr = np.asarray(sf2_codec.decode_sf2_frame_rgba(en_4010_sf2, 83))
        for stem in ("MEN4010", "MEN4011", "MEN4012", "MEN4013", "MEN4014"):
            raw = next(
                e.payload for e in en_dats["multimedia/MenusDir.DAT"].iter_files() if Path(e.name).stem.upper() == stem
            )
            sf2 = sf2_codec.parse_sf2_bytes(raw)
            for fi in range(sf2.frame_count):
                arr = np.asarray(sf2_codec.decode_sf2_frame_rgba(sf2, fi))
                # Below the top header ribbon (y=23..166), left title strip x=15..35 must match blank card 100%!
                np.testing.assert_array_equal(
                    arr[23:166, 15:35],
                    blank_arr[23:166, 15:35],
                    f"Left ZH margin not cleanly restored on {stem} f{fi}",
                )


if __name__ == "__main__":
    unittest.main()
