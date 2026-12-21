"""Unit and live-asset tests for hsj SF2 codec, Bucket A/B/C asset classifier, and 12 Bink FMV subtitles."""

from __future__ import annotations

import hashlib
import json
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from tools.audit_trilogy_l10n import find_phase6_style_violations
from tools.hsj import classify_assets, dat_codec, fmv_subtitles, sf2_codec

REPO_ROOT = Path(__file__).resolve().parents[2]
_GAME_DIR_CANDIDATES = [
    REPO_ROOT / "work" / "hsj" / "game",
    Path(r"C:\src\Tiandi Jie Project-hsj\work\hsj\game"),
]
GAME_DIR = next((p for p in _GAME_DIR_CANDIDATES if (p / "Multimedia" / "Sys" / "Sys.DAT").is_file()), _GAME_DIR_CANDIDATES[0])
TRAD_FMV_JSON = REPO_ROOT / "traducao" / "hsj" / "fmv_subtitles_en.json"
EN_FMV_JSON = GAME_DIR / "en" / "hsj_fmv_subtitles.json"


class TestHsjSf2Codec(unittest.TestCase):
    def test_tile_rle_roundtrip_rgb555(self) -> None:
        arr = np.zeros((48, 64, 4), dtype=np.uint8)
        # Solid run (quantized RGB555)
        arr[0, 4:24] = (248, 128, 32, 255)
        # Literal run of distinct colors
        for x in range(10, 42):
            arr[5, x] = ((x * 8) & 0xF8, ((x * 16) & 0xF8), ((x * 24) & 0xF8), 255)
        # Mixed transparent + single pixels + 64px full solid row
        arr[10, :] = (255, 255, 255, 255)
        arr[15, 0] = (16, 32, 48, 255)
        arr[15, 63] = (240, 200, 120, 255)

        rle = sf2_codec.encode_sf2_tile_rgba(arr)
        dec = sf2_codec.decode_sf2_tile_rgba(rle, 64, 48)
        # Quantized RGB555 expands top 5 bits into bottom 3 bits: check exact RGB555 equivalence
        expected = np.zeros_like(arr)
        mask = arr[:, :, 3] >= 128
        for c in range(3):
            v5 = arr[:, :, c] >> 3
            expected[:, :, c] = np.where(mask, (v5 << 3) | (v5 >> 2), 0)
        expected[:, :, 3] = np.where(mask, 255, 0)
        np.testing.assert_array_equal(dec, expected)

    @unittest.skipUnless(GAME_DIR.exists(), "work/hsj/game not extracted")
    def test_all_5870_vfs_and_312_loose_sf2_sha256_roundtrip(self) -> None:
        dats = dat_codec.discover_vfs_dat_files(GAME_DIR)
        self.assertEqual(len(dats), 243)
        vfs_count = 0
        for dp in dats:
            arc = dat_codec.parse_dat_bytes(dp.read_bytes())
            for e in arc.iter_files():
                if Path(e.name).suffix.lower() != ".sf2":
                    continue
                self.assertTrue(sf2_codec.is_sf2_bytes(e.payload), f"{dp.name}:{e.rel_path}")
                parsed = sf2_codec.parse_sf2_bytes(e.payload)
                repacked = sf2_codec.pack_sf2_bytes(parsed)
                self.assertEqual(
                    hashlib.sha256(repacked).digest(),
                    hashlib.sha256(e.payload).digest(),
                    f"SHA-256 mismatch on {dp.name}:{e.rel_path}",
                )
                vfs_count += 1
        self.assertEqual(vfs_count, 5870)

        loose_count = 0
        for p in sorted(GAME_DIR.rglob("*.[sS][fF]2")):
            if p.relative_to(GAME_DIR).parts[0].lower() in {"en", "pt-br", "es"}:
                continue
            raw = p.read_bytes()
            parsed = sf2_codec.parse_sf2_bytes(raw)
            repacked = sf2_codec.pack_sf2_bytes(parsed)
            self.assertEqual(repacked, raw, f"SHA-256 mismatch on loose {p}")
            loose_count += 1
        self.assertEqual(loose_count, 312)

    @unittest.skipUnless(GAME_DIR.exists(), "work/hsj/game not extracted")
    def test_replace_frame_and_repack_real_ui_sf2(self) -> None:
        # 1. Test raw (0x00) UI SF2 (`Sys.DAT::F-YESNO.SF2`) frame decode + replace + re-parse
        sys_arc = dat_codec.parse_dat_bytes((GAME_DIR / "Multimedia" / "Sys" / "Sys.DAT").read_bytes())
        entry = sys_arc.get_file("F-YESNO.SF2")
        self.assertIsNotNone(entry)
        sf2 = sf2_codec.parse_sf2_bytes(entry.payload)
        self.assertEqual(sf2.compression_flag, sf2_codec.SF2_COMP_NONE)
        orig_img = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
        self.assertGreater(orig_img.width, 0)
        self.assertGreater(orig_img.height, 0)

        new_arr = np.zeros((orig_img.height, orig_img.width, 4), dtype=np.uint8)
        new_arr[4:-4, 4:-4] = (248, 216, 120, 255)
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, Image.fromarray(new_arr, mode="RGBA"))
        repacked = sf2_codec.pack_sf2_bytes(sf2)
        sf2_rt = sf2_codec.parse_sf2_bytes(repacked)
        dec_img = sf2_codec.decode_sf2_frame_rgba(sf2_rt, 0)
        self.assertEqual(dec_img.size, orig_img.size)
        self.assertEqual(dec_img.getpixel((6, 6))[3], 255)
        self.assertEqual(dec_img.getpixel((0, 0))[3], 0)

    @unittest.skipUnless(GAME_DIR.exists(), "work/hsj/game not extracted")
    def test_replace_frame_zlib_compressed_and_sound_section_relocation(self) -> None:
        # Find a real zlib-compressed (0x6F) SF2 and a real sound-bearing (sound_count > 0) SF2
        zlib_sf2_bytes = None
        sound_sf2_bytes = None
        for rel in ("Multimedia/menusdir.DAT", "Multimedia/Fight/attdir.DAT", "Multimedia/Fight/effdir.DAT"):
            p = GAME_DIR / rel
            if not p.exists():
                continue
            arc = dat_codec.parse_dat_bytes(p.read_bytes())
            for e in arc.iter_files():
                if Path(e.name).suffix.lower() != ".sf2" or not sf2_codec.is_sf2_bytes(e.payload):
                    continue
                comp = e.payload[0x0B]
                nf = struct.unpack_from("<H", e.payload, 0x1E)[0]
                ns = struct.unpack_from("<H", e.payload, 0x32)[0]
                if zlib_sf2_bytes is None and comp == sf2_codec.SF2_COMP_ZLIB and nf > 0:
                    zlib_sf2_bytes = e.payload
                if sound_sf2_bytes is None and ns > 0 and nf > 0:
                    sound_sf2_bytes = e.payload
                if zlib_sf2_bytes is not None and sound_sf2_bytes is not None:
                    break
            if zlib_sf2_bytes is not None and sound_sf2_bytes is not None:
                break

        self.assertIsNotNone(zlib_sf2_bytes, "Expected at least one zlib (0x6F) SF2")
        self.assertIsNotNone(sound_sf2_bytes, "Expected at least one SF2 with sound_count > 0")

        # 1. Modify & recompress a real 0x6F SF2 (exercises zlib.compress path)
        zsf = sf2_codec.parse_sf2_bytes(zlib_sf2_bytes)
        z_img = sf2_codec.decode_sf2_frame_rgba(zsf, 0)
        patch_arr = np.zeros((max(8, z_img.height), max(8, z_img.width), 4), dtype=np.uint8)
        patch_arr[2:-2, 2:-2] = (128, 200, 240, 255)
        sf2_codec.replace_sf2_frame_rgba(zsf, 0, Image.fromarray(patch_arr, mode="RGBA"))
        z_repacked = sf2_codec.pack_sf2_bytes(zsf)
        self.assertEqual(z_repacked[0x0B], sf2_codec.SF2_COMP_ZLIB)
        z_rt = sf2_codec.parse_sf2_bytes(z_repacked)
        self.assertEqual(sf2_codec.decode_sf2_frame_rgba(z_rt, 0).getpixel((3, 3))[3], 255)

        # 2. Modify a real sound_count > 0 SF2 changing tile section size -> verify sound offsets shift + PCM intact
        ssf = sf2_codec.parse_sf2_bytes(sound_sf2_bytes)
        orig_snd_count = ssf.sound_count
        orig_off_snd = struct.unpack_from("<I", ssf.header_raw, 0x34)[0]
        orig_snd_offs = list(struct.unpack_from(f"<{orig_snd_count}I", ssf.sound_section_raw, 0))
        orig_snd_pcm = ssf.sound_section_raw[orig_snd_count * 4 :]

        # Replace frame 0 with a larger noisy pattern so tile section grows and off_snd shifts
        rng = np.random.default_rng(42)
        noisy = np.zeros((ssf.tile_h * 2, ssf.tile_w * 2, 4), dtype=np.uint8)
        noisy[:, :, :3] = rng.integers(0, 256, size=(ssf.tile_h * 2, ssf.tile_w * 2, 3), dtype=np.uint8)
        noisy[:, :, 3] = 255
        sf2_codec.replace_sf2_frame_rgba(ssf, 0, Image.fromarray(noisy, mode="RGBA"))
        s_repacked = sf2_codec.pack_sf2_bytes(ssf)
        s_rt = sf2_codec.parse_sf2_bytes(s_repacked)
        new_off_snd = struct.unpack_from("<I", s_rt.header_raw, 0x34)[0]
        new_snd_offs = list(struct.unpack_from(f"<{orig_snd_count}I", s_rt.sound_section_raw, 0))
        delta = new_off_snd - orig_off_snd
        self.assertNotEqual(delta, 0)
        self.assertEqual(new_snd_offs, [o + delta for o in orig_snd_offs])
        self.assertEqual(s_rt.sound_section_raw[orig_snd_count * 4 :], orig_snd_pcm)


class TestHsjAssetClassifier(unittest.TestCase):
    def test_bucket_c_guard_rejects_violations(self) -> None:
        bad_cases = [
            classify_assets.AssetClassification(
                "Multimedia/Fight/bakdir.DAT", "Bak1040.SF2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"
            ),
            classify_assets.AssetClassification(
                "Multimedia/Fight/recdir.DAT", "Rec0001.SF2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"
            ),
            classify_assets.AssetClassification(
                "<loose>", "Multimedia/Fight/flr/Flr6000.sf2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"
            ),
            classify_assets.AssetClassification(
                "Multimedia/Map/Mp0101.dat", "Npc01.SF2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"
            ),
            classify_assets.AssetClassification(
                "Multimedia/Sys/Sys.DAT", "1.SF2", ".sf2", "SF2\\x05", "B", True, False, 61, 100, 108, "bad"
            ),
            classify_assets.AssetClassification(
                "Multimedia/Map/MP0000.DAT", "bad.jpg", ".jpg", "CORRUPT_JPG", "B", True, False, 0, 0, 0, "bad"
            ),
        ]
        for bad in bad_cases:
            with self.assertRaises(ValueError):
                classify_assets.assert_bucket_c_exclusions([bad])

    def test_corrupt_jpg_falls_back_to_bucket_c(self) -> None:
        res = classify_assets.classify_single_asset("Multimedia/Map/MP0000.DAT", "broken.jpg", payload=b"not-a-jpeg")
        self.assertEqual(res.bucket, "C")
        self.assertFalse(res.upscale_4x)

    def test_zero_dim_sf2_without_payload_falls_back_to_bucket_c(self) -> None:
        cases = [
            classify_assets.classify_single_asset("Multimedia/Sys/Sys.DAT", "1-2.SF2"),
            classify_assets.classify_single_asset("Multimedia/menusdir.DAT", "MEN_0002.SF2", width=0, height=0, frames=0),
            classify_assets.classify_single_asset("Multimedia/menusdir.DAT", "MEN_0001.SF2", width=64, height=0, frames=1),
            classify_assets.classify_single_asset("<loose>", "Multimedia/Fight/Itf/ITF_0012.SF2", width=64, height=64, frames=0),
        ]
        for res in cases:
            self.assertEqual(res.bucket, "C")
            self.assertFalse(res.upscale_4x)
            self.assertFalse(res.localize_zh_en)
        classify_assets.assert_bucket_c_exclusions(cases)

    @unittest.skipUnless(GAME_DIR.exists(), "work/hsj/game not extracted")
    def test_full_game_classification_zero_violations(self) -> None:
        rep = classify_assets.scan_game_assets(GAME_DIR)
        self.assertEqual(rep["vfs_dat_count"], 243)
        self.assertEqual(rep["total_visual_assets"], 6413)
        self.assertEqual(rep["bucket_counts"]["A"], 68)
        self.assertEqual(rep["bucket_counts"]["B"], 288)
        self.assertEqual(rep["bucket_counts"]["C"], 6057)
        self.assertEqual(rep["localize_zh_en_count"], 68)
        self.assertEqual(rep["upscale_4x_count"], 294)  # 288 Bucket B + 6 Bucket A with 2D art
        # Verify all 231 map JPGs are in Bucket B
        b_jpgs = [x for x in rep["bucket_b_entries"] if x["ext"] == ".jpg"]
        self.assertEqual(len(b_jpgs), 231)
        # Verify all 37 Sys.DAT dialogue busts are in Bucket B
        b_sys = [x for x in rep["bucket_b_entries"] if x["container"].lower().endswith("sys.dat")]
        self.assertEqual(len(b_sys), 37)


class TestHsjFmvSubtitles(unittest.TestCase):
    def test_catalog_validation_clean(self) -> None:
        issues = fmv_subtitles.validate_fmv_subtitles_catalog()
        self.assertEqual(issues, [])
        self.assertEqual(len(fmv_subtitles.HSJ_FMV_AUDIT), 12)
        self.assertEqual(len(fmv_subtitles.HSJ_FMV_SUBTITLES_CATALOG), 9)
        total_cues = sum(len(v) for v in fmv_subtitles.HSJ_FMV_SUBTITLES_CATALOG.values())
        self.assertEqual(total_cues, 125)

    def test_catalog_validation_catches_errors(self) -> None:
        bad = {
            "1.dat": [
                {"start_frame": 10, "end_frame": 50, "zh": "漢堂", "en": "Dynasty"},
                {"start_frame": 45, "end_frame": 250, "zh": "測試", "en": "Overlap 漢"},
            ]
        }
        issues = fmv_subtitles.validate_fmv_subtitles_catalog(bad)
        self.assertTrue(any("overlaps" in x for x in issues))
        self.assertTrue(any("invalid frame range" in x for x in issues))
        self.assertTrue(any("non-ASCII" in x for x in issues))
        self.assertTrue(any("missing from subtitle catalog" in x for x in issues))

    @unittest.skipUnless(GAME_DIR.exists(), "work/hsj/game not extracted")
    def test_all_12_bink_headers_match_audit(self) -> None:
        mov_dir = GAME_DIR / "Multimedia" / "Mov"
        for item in fmv_subtitles.HSJ_FMV_AUDIT:
            p = mov_dir / item["file"]
            self.assertTrue(p.exists(), f"Missing FMV {p}")
            hdr = fmv_subtitles.inspect_bink_header(p)
            self.assertEqual(hdr["magic"], "BIKi")
            self.assertEqual(hdr["width"], item["width"])
            self.assertEqual(hdr["height"], item["height"])
            self.assertEqual(hdr["frames"], item["frames"])
            self.assertAlmostEqual(hdr["fps"], item["fps"], delta=0.05)

    def test_exported_json_and_mirror_exist_and_match(self) -> None:
        self.assertTrue(TRAD_FMV_JSON.exists(), f"Missing {TRAD_FMV_JSON}")
        trad = json.loads(TRAD_FMV_JSON.read_text(encoding="utf-8"))
        self.assertEqual(trad["audited_movie_count"], 12)
        self.assertEqual(trad["movie_count"], 9)
        self.assertEqual(trad["total_cues"], 125)
        if GAME_DIR.exists():
            self.assertTrue(EN_FMV_JSON.exists(), f"Missing {EN_FMV_JSON}")
            self.assertEqual(
                TRAD_FMV_JSON.read_text(encoding="utf-8"),
                EN_FMV_JSON.read_text(encoding="utf-8"),
            )

    def test_atomic_export_roundtrip(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "sub.json"
            res = fmv_subtitles.export_fmv_subtitles_json(out)
            self.assertEqual(res["total_cues"], 125)
            loaded = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(loaded["movie_count"], 9)

    def test_phase_6_2c_anti_calque_anti_wooden_anti_archaic(self) -> None:
        sources = [("catalog", fmv_subtitles.HSJ_FMV_SUBTITLES_CATALOG)]
        if TRAD_FMV_JSON.is_file():
            sources.append(("tracked_json", json.loads(TRAD_FMV_JSON.read_text(encoding="utf-8"))["movies"]))
        if EN_FMV_JSON.is_file():
            sources.append(("runtime_json", json.loads(EN_FMV_JSON.read_text(encoding="utf-8"))["movies"]))
        for label, movies in sources:
            for mov, cues in movies.items():
                for i, cue in enumerate(cues):
                    en = cue["en"]
                    hits = find_phase6_style_violations(en)
                    self.assertEqual(
                        hits,
                        [],
                        f"Banned Phase 6.2C phrase {hits!r} in {label} {mov}[{i}]: {en!r}",
                    )
                    self.assertNotIn("....", en, f"Unnormalized 4+ dot ellipsis in {label} {mov}[{i}]: {en!r}")


if __name__ == "__main__":
    unittest.main()
