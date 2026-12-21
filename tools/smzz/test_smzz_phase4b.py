"""Unit and integration tests for Phase 4B: Bucket-B 4x HD whitelist, fingerprints, Cha_tur decimal, and FMV subtitles."""

from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

import numpy as np

from tools.audit_trilogy_l10n import find_phase6_style_violations

from tools.smzz.fmv_subtitles import (
    FMV_SUBTITLES_CATALOG,
    export_fmv_subtitles_json,
    validate_fmv_subtitles_catalog,
)
from tools.smzz.saf_codec import decode_picture_rgba, parse_saf_bytes
from tools.smzz.upscale_bucket_b import (
    EXPECTED_BUCKET_B_COUNT,
    build_gameover_en_4x_frames,
    build_title_en_4x_p0,
    compute_saf_fingerprint,
    discover_bucket_b_files,
    is_bucket_b_relpath,
    upscale_illustration_4x,
)

REPO_ROOT = Path(__file__).resolve().parents[2]
GAME_DIR = REPO_ROOT / "work" / "smzz" / "game"


class TestPhase4BUnit(unittest.TestCase):
    def test_bucket_b_whitelist_rules(self) -> None:
        # Allowed Bucket B
        for rel in (
            "Face/FACE01.SAF",
            "Face/FASE07.SAF",
            "Face/Man_Face.saf",
            "Camp/Image/camp01.saf",
            "Camp/Image/Camp29.saf",
            "Shop/Shop00.saf",
            "Shop/shop01.saf",
            "Shop/Shop11.saf",
            "Misc/MAP_VIE.SAF",
            "Misc/Title.saf",
            "Misc/GAMEOVER.SAF",
        ):
            self.assertTrue(is_bucket_b_relpath(rel), f"Should be Bucket B: {rel}")

        # Forbidden Bucket C (sprites, pixel art, shadows, NPCs, UI chrome, maps)
        for rel in (
            "Camp/Image/Camp00.saf",
            "Camp/Image/Camp28.SAF",
            "Shop/shop02.saf",
            "Shop/Shop06.saf",
            "Shop/Shop07.saf",
            "Shop/Shop08.saf",
            "Shop/Shop10.saf",
            "Misc/Cursor.saf",
            "Misc/MSG_BOX.SAF",
            "Misc/Cha_tur.saf",
            "Misc/FI_PRO.SAF",
            "Sprite/MAN01.SAF",
            "Magic/M2.SAF",
            "Rpg/RPGMAN.SAF",
            "Stage/Stage00/FLOOR_00.SAF",
            "Stage/Stage00/TANM_00.SAF",
            "Stage/Stage00/map00.fb2",
            "Stage/Stage00/map00.mpl",
            "Stage/Stage00/map00.dtl",
        ):
            self.assertFalse(is_bucket_b_relpath(rel), f"Must NOT be Bucket B: {rel}")

    def test_upscale_4x_no_halo_and_dimensions(self) -> None:
        # Bright gold circle on transparent background -> 4x must have zero dark halo along edges
        rgba = np.zeros((24, 30, 4), dtype=np.uint8)
        rgba[6:18, 8:22] = [247, 214, 99, 255]
        hd = upscale_illustration_4x(rgba, deband=True)
        self.assertEqual(hd.shape, (96, 120, 4))

        opaque_px = hd[hd[:, :, 3] >= 128]
        self.assertGreater(len(opaque_px), 1000)
        # Edge dilation guarantees no dark/black halo contamination inside the gold silhouette
        self.assertGreater(int(opaque_px[:, 0].min()), 200)
        self.assertGreater(int(opaque_px[:, 1].min()), 170)
        # Transparent exterior stays strictly transparent
        self.assertEqual(int(hd[0, 0, 3]), 0)
        self.assertEqual(int(hd[95, 119, 3]), 0)

    def test_fmv_subtitles_catalog_and_export(self) -> None:
        expected_movies = {
            "Title.mov",
            "Movie_00.mov",
            "Movie_09.mov",
            "Movie_10.mov",
            "Movie_11.mov",
            "Movie_12.mov",
            "Movie_13.mov",
            "Movie_15.mov",
            "Movie_16.mov",
            "Movie_17.mov",
        }
        self.assertEqual(set(FMV_SUBTITLES_CATALOG.keys()), expected_movies)
        issues = validate_fmv_subtitles_catalog()
        self.assertEqual(issues, [], f"Subtitle validation issues: {issues}")

        # Verify Movie_09 uses bottom-bar masking while Movie_00 does not
        self.assertTrue(all(c["mask_bottom_bar"] for c in FMV_SUBTITLES_CATALOG["Movie_09.mov"]))
        self.assertTrue(all(not c["mask_bottom_bar"] for c in FMV_SUBTITLES_CATALOG["Movie_00.mov"]))

        # Phase 6.2A regression guard: single source of truth via audit_trilogy_l10n
        sources = [("catalog", FMV_SUBTITLES_CATALOG)]
        runtime_json = GAME_DIR / "en" / "smzz_fmv_subtitles.json"
        if runtime_json.is_file():
            sources.append(("runtime_json", json.loads(runtime_json.read_text(encoding="utf-8"))["movies"]))
        for label, movies in sources:
            for mov, cues in movies.items():
                for idx, cue in enumerate(cues):
                    hits = find_phase6_style_violations(cue["en"])
                    self.assertEqual(
                        hits,
                        [],
                        f"Banned Phase 6.2A phrasing {hits!r} in {label} {mov}[{idx}]: {cue['en']!r}",
                    )

        with tempfile.TemporaryDirectory() as tmp:
            out_json = Path(tmp) / "smzz_fmv_subtitles.json"
            summary = export_fmv_subtitles_json(out_json)
            self.assertEqual(summary["movie_count"], 10)
            self.assertGreaterEqual(summary["total_cues"], 100)
            parsed = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertEqual(len(parsed["movies"]), 10)


@unittest.skipUnless(GAME_DIR.exists(), "Local work/smzz/game/ extraction not present")
class TestPhase4BRealGameAssets(unittest.TestCase):
    def test_exact_92_bucket_b_whitelist_and_zero_bucket_c_in_hd(self) -> None:
        files = discover_bucket_b_files(GAME_DIR, strict_count=True)
        self.assertEqual(len(files), EXPECTED_BUCKET_B_COUNT)

        # Breakdown: 50 Face + 32 Camp/Image + 7 Shop + 3 Misc = 92
        rels = [p.relative_to(GAME_DIR).as_posix() for p in files]
        self.assertEqual(sum(1 for r in rels if r.lower().startswith("face/")), 50)
        self.assertEqual(sum(1 for r in rels if r.lower().startswith("camp/image/")), 32)
        self.assertEqual(sum(1 for r in rels if r.lower().startswith("shop/")), 7)
        self.assertEqual(sum(1 for r in rels if r.lower().startswith("misc/")), 3)

        # Verify generated hd/ manifest has strictly 92 Bucket-B + 2 EN A+B = 94 entries and 0 Bucket C
        manifest_path = GAME_DIR / "hd" / "bucket_b_manifest.json"
        if not manifest_path.exists():
            self.skipTest("work/smzz/game/hd/bucket_b_manifest.json not generated yet")
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(manifest["bucket_b_count"], 92)
        self.assertEqual(manifest["entry_count"], 94)

        seen_fps: dict[tuple, tuple[str, str]] = {}
        for entry in manifest["entries"]:
            self.assertTrue(is_bucket_b_relpath(entry["rel_path"]), f"Non-Bucket-B in manifest: {entry['rel_path']}")
            fp_key = (entry["span_size"], entry["hdr_crc32"], entry["full_crc32"])
            if fp_key in seen_fps:
                # Duplicate fingerprints are ONLY legal if the two source .SAF files are byte-for-byte identical
                prev_rel, prev_lang = seen_fps[fp_key]
                p1 = (GAME_DIR / "en" / prev_rel) if (prev_lang == "en" and (GAME_DIR / "en" / prev_rel).exists()) else (GAME_DIR / prev_rel)
                p2 = (GAME_DIR / "en" / entry["rel_path"]) if (entry["lang"] == "en" and (GAME_DIR / "en" / entry["rel_path"]).exists()) else (GAME_DIR / entry["rel_path"])
                self.assertEqual(
                    p1.read_bytes(),
                    p2.read_bytes(),
                    f"Non-identical fingerprint collision: {prev_rel} ({prev_lang}) vs {entry['rel_path']} ({entry['lang']})",
                )
            else:
                seen_fps[fp_key] = (entry["rel_path"], entry["lang"])
            hd_dir = GAME_DIR / entry["hd_dir"]
            self.assertTrue(hd_dir.exists(), f"Missing HD dir: {hd_dir}")

        # Verify zero Bucket-C folders or map files exist inside hd/ or en/hd/
        for forbidden_top in ("Sprite", "Magic", "Rpg", "Stage"):
            self.assertFalse((GAME_DIR / "hd" / forbidden_top).exists(), f"Forbidden Bucket-C dir in hd/: {forbidden_top}")
            self.assertFalse((GAME_DIR / "en" / "hd" / forbidden_top).exists(), f"Forbidden Bucket-C dir in en/hd/: {forbidden_top}")
        for forbidden_stem in ("Camp/Image/Camp00", "Camp/Image/Camp28", "Shop/shop02", "Shop/Shop06", "Shop/Shop07", "Shop/Shop08", "Shop/Shop10"):
            self.assertFalse((GAME_DIR / "hd" / forbidden_stem).exists(), f"Forbidden Bucket-C asset in hd/: {forbidden_stem}")

    def test_zero_fingerprint_collisions_against_all_bucket_c_safs(self) -> None:
        manifest_path = GAME_DIR / "hd" / "bucket_b_manifest.json"
        if not manifest_path.exists():
            self.skipTest("bucket_b_manifest.json not generated yet")
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        bucket_b_fps = {
            (e["span_size"], int(e["hdr_crc32"], 16), int(e["full_crc32"], 16)): e["rel_path"]
            for e in manifest["entries"]
        }
        # Scan every single .SAF in work/smzz/game/ (all 1,456 originals) and verify zero Bucket-C collisions!
        for p in GAME_DIR.rglob("*.[sS][aA][fF]"):
            rel = p.relative_to(GAME_DIR).as_posix()
            top = rel.split("/", 1)[0].lower()
            if top in {"en", "hd", "pt-br", "es"}:
                continue
            if is_bucket_b_relpath(rel):
                continue
            raw = p.read_bytes()
            if raw[:4] != b"SAF\x05":
                continue
            fp = compute_saf_fingerprint(raw)
            key = (fp["span_size"], fp["hdr_crc32"], fp["full_crc32"])
            self.assertNotIn(key, bucket_b_fps, f"Bucket-C file {rel} collided with Bucket-B {bucket_b_fps.get(key)}!")

    def test_cha_tur_en_normalized_baseline_and_zero_glyph(self) -> None:
        en_ct = GAME_DIR / "en" / "Misc" / "Cha_tur.saf"
        if not en_ct.exists():
            self.skipTest("en/Misc/Cha_tur.saf not generated yet")
        arch = parse_saf_bytes(en_ct.read_bytes())
        # Frames 0..10 must have offset_y == 0 for level decimal turn rendering ('T. 10', 'T. 11', 'T. 20')
        for fidx in range(11):
            for lyr in arch.frames[fidx].layers:
                self.assertEqual(lyr.offset_y, 0, f"Cha_tur frame {fidx} has non-zero offset_y={lyr.offset_y}")
        # p38 ('0' glyph) must have opaque pixels
        p38 = decode_picture_rgba(arch, 38)
        self.assertGreater(int((p38[:, :, 3] >= 128).sum()), 30)

    def test_title_en_4x_preserves_transparent_notch_and_gameover_petals(self) -> None:
        zh_title = GAME_DIR / "Misc" / "Title.saf"
        if zh_title.exists():
            arch_t = parse_saf_bytes(zh_title.read_bytes())
            p0_1x = decode_picture_rgba(arch_t, 0)
            hd_t = build_title_en_4x_p0(arch_t)
            # Transparent exterior/notch pixels in 1x (outside healed text boxes) must stay transparent in 4x
            self.assertEqual(int(hd_t[0, 0, 3]), 0)
            # Every pixel with alpha == 0 must have zeroed RGB (no glow color bleed)
            zero_mask = hd_t[:, :, 3] == 0
            self.assertTrue(zero_mask.any())
            self.assertEqual(int(hd_t[zero_mask, :3].max()), 0)
            self.assertEqual(hd_t.shape, (p0_1x.shape[0] * 4, p0_1x.shape[1] * 4, 4))

        zh_go = GAME_DIR / "Misc" / "GAMEOVER.SAF"
        if zh_go.exists():
            arch_g = parse_saf_bytes(zh_go.read_bytes())
            frames = build_gameover_en_4x_frames(arch_g)
            # Verify bright crimson petals outside text zone remain bright crimson in p54..p94
            checked_petals = 0
            for pid in range(54, 95):
                p1x = decode_picture_rgba(arch_g, pid)
                # Sample bright crimson petals strictly outside [13..181, 104..210]
                ys, xs = np.where(
                    (p1x[:, :, 0] > 175)
                    & (p1x[:, :, 1] < 32)
                    & (p1x[:, :, 2] < 32)
                    & (p1x[:, :, 3] >= 128)
                )
                for y, x in zip(ys, xs):
                    if 13 <= y < 181 and 104 <= x < 210:
                        continue
                    px4 = frames[pid][y * 4 + 2, x * 4 + 2]
                    self.assertGreater(int(px4[0]), 150, f"GAMEOVER p{pid} petal darkened at ({x},{y}): {px4}")
                    checked_petals += 1
                    break
            self.assertGreater(checked_petals, 0, "Expected at least one moving crimson petal in GAMEOVER p54..p94")


if __name__ == "__main__":
    unittest.main()
