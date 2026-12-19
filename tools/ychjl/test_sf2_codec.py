"""Unit and real-asset integration tests for ychjl `.SF2` codec, Bucket A/B/C classification, and FMV subtitles."""

from __future__ import annotations

import hashlib
import struct
import tempfile
import unittest
import zlib
from pathlib import Path

import numpy as np
from PIL import Image

from tools.ychjl import classify_assets, dat_codec, fmv_subtitles, sf2_codec

REPO_ROOT = Path(__file__).resolve().parents[2]
GAME_DIR_CANDIDATES = [
    REPO_ROOT / "work" / "ychjl" / "game",
    Path(r"C:\src\Tiandi Jie Project-ychjl\work\ychjl\game"),
]


def _find_game_dir() -> Path | None:
    for p in GAME_DIR_CANDIDATES:
        if (p / "multimedia" / "Sys" / "Sys.dat").is_file():
            return p
    return None


class TestSf2CodecSynthetic(unittest.TestCase):
    def test_rle_tile_encode_decode_roundtrip(self) -> None:
        # Exercise all 3 RLE token modes: transparent skip, solid repeat (>=2), and literal run.
        arr = np.zeros((48, 64, 4), dtype=np.uint8)
        # Row 0: fully transparent (64 px skip -> 1 control byte 0x7F)
        # Row 1: solid opaque RGB555-exact red (248, 0, 0)
        arr[1, :, :] = [248, 0, 0, 255]
        # Row 2: alternating literal pattern
        for x in range(64):
            arr[2, x, :] = [((x * 8) & 0xF8), ((x * 4) & 0xF8), 248 - ((x * 4) & 0xF8), 255]
        # Row 3: mixed transparent + solid + literal
        arr[3, 10:25, :] = [0, 248, 0, 255]
        arr[3, 30:35, :] = [248, 248, 248, 255]
        arr[3, 40, :] = [8, 16, 24, 255]
        arr[3, 41, :] = [24, 16, 8, 255]

        rle = sf2_codec.encode_sf2_tile_rgba(arr)
        dec = sf2_codec.decode_sf2_tile_rgba(rle, 64, 48)
        # Quantize expected RGB555 -> RGB8 expansion for exact equality check
        exp = arr.copy()
        for c in range(3):
            v5 = exp[:, :, c] >> 3
            exp[:, :, c] = np.where(exp[:, :, 3] >= 128, (v5 << 3) | (v5 >> 2), 0)
        np.testing.assert_array_equal(dec, exp)

    def test_encode_sf2_frame_deduplicates_tiles(self) -> None:
        img = Image.new("RGBA", (128, 96), (0, 0, 0, 0))
        # Draw identical solid square in top-left and bottom-right tiles
        arr = np.asarray(img).copy()
        arr[10:20, 10:20] = [248, 248, 0, 255]
        arr[58:68, 74:84] = [248, 248, 0, 255]
        cols, rows, tiles, grid = sf2_codec.encode_sf2_frame_rgba(Image.fromarray(arr, "RGBA"), 64, 48)
        self.assertEqual((cols, rows), (2, 2))
        self.assertEqual(len(grid), 4)
        # Only 2 unique tiles: the pattern tile and the empty transparent tile
        self.assertEqual(len(tiles), 2)
        self.assertEqual(grid[0], grid[3])
        self.assertEqual(grid[1], grid[2])

    def test_replace_sf2_frame_prunes_orphans_and_expands_canvas(self) -> None:
        # Build minimal synthetic uncompressed Sf2File with 2 frames sharing 0 tiles
        header = bytearray(sf2_codec.SF2_HEADER_SIZE)
        header[0:4] = sf2_codec.SF2_MAGIC
        header[4] = 0x02
        t0 = sf2_codec.encode_sf2_tile_rgba(np.full((48, 64, 4), [248, 0, 0, 255], dtype=np.uint8))
        t1 = sf2_codec.encode_sf2_tile_rgba(np.full((48, 64, 4), [0, 248, 0, 255], dtype=np.uint8))
        sf2 = sf2_codec.Sf2File(
            header_raw=bytes(header),
            tile_w=64,
            tile_h=48,
            compression_flag=sf2_codec.SF2_COMP_NONE,
            canvas_w=64,
            canvas_h=48,
            anim_section_raw=b"",
            frames=[
                sf2_codec.Sf2Frame(1, 1, 64, 48, 0, 0, 0, [0]),
                sf2_codec.Sf2Frame(1, 1, 64, 48, 0, 0, 0, [1]),
            ],
            tiles_raw=[t0, t1],
            sound_section_raw=b"",
            sound_count=0,
        )
        # Replace frame 0 twice with wider distinct images: orphaned tiles must be pruned & canvas expanded
        im_a = Image.new("RGBA", (128, 48), (0, 0, 248, 255))
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, im_a)
        self.assertEqual(sf2.canvas_w, 128)
        self.assertEqual(len(sf2.tiles_raw), 2)  # blue tile + frame 1 green tile (old red tile pruned)

        im_b = Image.new("RGBA", (128, 96), (248, 248, 0, 255))
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, im_b)
        self.assertEqual((sf2.canvas_w, sf2.canvas_h), (128, 96))
        self.assertEqual(len(sf2.tiles_raw), 2)  # yellow tile + frame 1 green tile (old blue tile pruned)

        packed = sf2_codec.pack_sf2_bytes(sf2)
        parsed = sf2_codec.parse_sf2_bytes(packed)
        self.assertEqual((parsed.canvas_w, parsed.canvas_h), (128, 96))
        self.assertEqual(sf2_codec.decode_sf2_frame_rgba(parsed, 0).size, (128, 96))
        f1_arr = np.asarray(sf2_codec.decode_sf2_frame_rgba(parsed, 1))
        self.assertEqual(tuple(f1_arr[0, 0]), (0, 255, 0, 255))

    def test_replace_sf2_frame_tile_limit_is_atomic(self) -> None:
        header = bytearray(sf2_codec.SF2_HEADER_SIZE)
        header[0:4] = sf2_codec.SF2_MAGIC
        header[4] = 0x02
        t0 = sf2_codec.encode_sf2_tile_rgba(np.full((48, 64, 4), [248, 0, 0, 255], dtype=np.uint8))
        # Pre-populate 32767 distinct dummy tiles all referenced by frame 1 so adding 1 new tile overflows int16 limit
        tiles = [t0] + [struct.pack("<I", i) for i in range(1, 32767)]
        sf2 = sf2_codec.Sf2File(
            header_raw=bytes(header),
            tile_w=64,
            tile_h=48,
            compression_flag=sf2_codec.SF2_COMP_NONE,
            canvas_w=64,
            canvas_h=48,
            anim_section_raw=b"",
            frames=[
                sf2_codec.Sf2Frame(1, 1, 64, 48, 0, 0, 0, [0]),
                sf2_codec.Sf2Frame(32767, 1, 64, 48, 0, 0, 0, list(range(32767))),
            ],
            tiles_raw=list(tiles),
            sound_section_raw=b"",
            sound_count=0,
        )
        orig_grid0 = list(sf2.frames[0].tile_grid)
        orig_tile_count = len(sf2.tiles_raw)
        im_new = Image.new("RGBA", (64, 48), (0, 248, 0, 255))
        with self.assertRaises(ValueError):
            sf2_codec.replace_sf2_frame_rgba(sf2, 0, im_new)
        # Sf2File must remain completely unmutated on ValueError
        self.assertFalse(sf2.modified)
        self.assertEqual(len(sf2.tiles_raw), orig_tile_count)
        self.assertEqual(sf2.frames[0].tile_grid, orig_grid0)

class TestBucketClassificationInvariants(unittest.TestCase):
    def test_bucket_c_strict_exclusions(self) -> None:
        forbidden_cases = [
            ("multimedia/fight/AttDir.DAT", "ATT/ATT0000.SF2"),
            ("multimedia/fight/BakDir.DAT", "BAK/BAK0000.SF2"),
            ("multimedia/fight/DefDir.DAT", "DEF/DEF0000.SF2"),
            ("multimedia/fight/EffDir.DAT", "EFF/AEFFATK.SF2"),
            ("multimedia/fight/FlrDir.DAT", "FLR/FLR000.SF2"),
            ("multimedia/fight/HitDir.DAT", "HIT/HIT0000.SF2"),
            ("multimedia/fight/MovDir.DAT", "MOV/MOV0000.SF2"),
            ("multimedia/fight/StnDir.DAT", "STN/STN0000.SF2"),
            ("multimedia/Map/mp0101.DAT", "ng001.SF2"),
            ("multimedia/Map/mp0101.DAT", "nb001.SF2"),
            ("multimedia/Sys/Sys.dat", "1.SF2"),
            ("multimedia/Sys/Sys.dat", "CURSOR.SF2"),
            ("multimedia/Sys/Sys.dat", "HIDE.SF2"),
            ("<loose>", "multimedia/fight/att/att1234.sf2"),
            ("<loose>", "multimedia/Map/mp2402/obj.sf2"),
        ]
        results = [
            classify_assets.classify_single_asset(c, e, width=64, height=64, frames=4, magic="SF2\\x05")
            for c, e in forbidden_cases
        ]
        classify_assets.assert_bucket_c_exclusions(results)
        for it in results:
            self.assertEqual(it.bucket, "C", f"Expected Bucket C for {it.container}:{it.entry_path}")
            self.assertFalse(it.upscale_4x, f"Bucket C must never upscale: {it.container}:{it.entry_path}")

    def test_bucket_a_and_b_positive_rules(self) -> None:
        a1 = classify_assets.classify_single_asset("multimedia/MenusDir.DAT", "MENUS/MEN0005.SF2", width=179, height=87, frames=2, magic="SF2\\x05")
        self.assertEqual(a1.bucket, "A")
        self.assertTrue(a1.localize_zh_en)

        a2 = classify_assets.classify_single_asset("multimedia/Sys/Sys.dat", "F-YESNO.SF2", width=124, height=78, frames=3, magic="SF2\\x05")
        self.assertEqual(a2.bucket, "A")
        self.assertTrue(a2.localize_zh_en)

        b1 = classify_assets.classify_single_asset("multimedia/Sys/Sys.dat", "1-2.SF2", width=325, height=365, frames=32, magic="SF2\\x05")
        self.assertEqual(b1.bucket, "B")
        self.assertTrue(b1.upscale_4x)

        b2 = classify_assets.classify_single_asset("multimedia/Map/mp0101.DAT", "MP0101.JPG", width=1920, height=1440, frames=1, magic="JPEG")
        self.assertEqual(b2.bucket, "B")
        self.assertTrue(b2.upscale_4x)

    def test_corrupt_jpg_and_bucket_c_guard_raises_value_error(self) -> None:
        # Corrupted / truncated / non-JPEG payloads under Map/ must stay Bucket C (never upscale)
        bad_jpg = classify_assets.classify_single_asset("multimedia/Map/mp0101.DAT", "BAD.JPG", payload=b"\xff\xd8corrupt")
        self.assertEqual(bad_jpg.bucket, "C")
        self.assertFalse(bad_jpg.upscale_4x)
        self.assertEqual(bad_jpg.reason, "corrupt_or_empty_jpg")

        # Hardened guard must raise ValueError (not AssertionError) on any Bucket C leakage
        violations = [
            classify_assets.AssetClassification("multimedia/fight/BakDir.DAT", "BAK/BAK0000.SF2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"),
            classify_assets.AssetClassification("<loose>", "multimedia/fight/att/a.sf2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"),
            classify_assets.AssetClassification("multimedia\\Map\\mp0101.DAT", "ng001.SF2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"),
            classify_assets.AssetClassification("multimedia/Sys/Sys.dat", "1.SF2", ".sf2", "SF2\\x05", "B", True, False, 64, 64, 1, "bad"),
            classify_assets.AssetClassification("multimedia/Map/mp0101.DAT", "ZERO.JPG", ".jpg", "CORRUPT_JPG", "B", True, False, 0, 0, 0, "bad"),
        ]
        for bad_item in violations:
            with self.assertRaises(ValueError):
                classify_assets.assert_bucket_c_exclusions([bad_item])


class TestFmvSubtitlesCatalog(unittest.TestCase):
    def test_fmv_audit_and_export(self) -> None:
        self.assertEqual(len(fmv_subtitles.YCHJL_FMV_AUDIT), 10)
        issues = fmv_subtitles.validate_fmv_subtitles_catalog(require_all_zh_movies=True)
        self.assertEqual(issues, [])
        src_cat = fmv_subtitles.load_fmv_subtitles_catalog()
        self.assertEqual(len(src_cat), 7)
        self.assertEqual(sum(len(v) for v in src_cat.values()), 80)
        self.assertEqual(fmv_subtitles.validate_fmv_subtitles_catalog(src_cat, require_all_zh_movies=True), [])
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "ychjl_fmv_subtitles.json"
            res = fmv_subtitles.export_fmv_subtitles_json(out, require_all_zh_movies=True)
            self.assertEqual(res["movie_count"], 7)
            self.assertEqual(res["total_cues"], 80)
            self.assertTrue(out.is_file())

            # Cue omitting optional "zh" key must export cleanly without KeyError
            out_no_zh = Path(td) / "no_zh.json"
            res2 = fmv_subtitles.export_fmv_subtitles_json(
                out_no_zh,
                catalog={"10.Dat": [{"start_frame": 1, "end_frame": 30, "en": "DEFEATED"}]},
            )
            self.assertEqual(res2["total_cues"], 1)


class TestRealYchjlAssets(unittest.TestCase):
    def test_real_sf2_sha256_roundtrip_and_rgba_edit(self) -> None:
        game = _find_game_dir()
        if game is None:
            self.skipTest("ychjl game assets not present in work/")

        dats = [
            game / "multimedia/Sys/Sys.dat",
            game / "multimedia/MenusDir.DAT",
            game / "multimedia/fight/ItfDir.DAT",
            game / "multimedia/fight/BakDir.DAT",
            game / "multimedia/Map/mp0101.DAT",
        ]
        checked = 0
        repacked_rgba = 0
        for dp in dats:
            raw_dat = dp.read_bytes()
            arc = dat_codec.parse_dat_bytes(raw_dat)
            if dp.name.lower() == "sys.dat":
                self.assertEqual(
                    hashlib.sha256(raw_dat).digest(),
                    hashlib.sha256(dat_codec.pack_dat_bytes(arc)).digest(),
                    "Sys.dat VFS round-trip SHA-256 mismatch",
                )
            for e in arc.iter_files():
                if not e.name.lower().endswith(".sf2") or not sf2_codec.is_sf2_bytes(e.payload):
                    continue
                raw = e.payload
                sf2 = sf2_codec.parse_sf2_bytes(raw)
                repacked = sf2_codec.pack_sf2_bytes(sf2)
                self.assertEqual(
                    hashlib.sha256(raw).digest(),
                    hashlib.sha256(repacked).digest(),
                    f"SHA-256 mismatch on {dp.name}:{e.rel_path}",
                )
                # Also verify uncompressed body rebuilds 100% byte-identically
                rebuilt = sf2_codec.pack_sf2_bytes(sf2, force_rebuild=True)
                orig_body = zlib.decompress(raw[0x42C4:]) if sf2.compression_flag == 0x6F else raw[0x42BC:]
                new_body = zlib.decompress(rebuilt[0x42C4:]) if sf2.compression_flag == 0x6F else rebuilt[0x42BC:]
                self.assertEqual(orig_body, new_body, f"Rebuilt body mismatch on {dp.name}:{e.rel_path}")
                checked += 1

                if repacked_rgba < 15 and sf2.frames and sf2.frames[0].pixel_w > 0 and sf2.frames[0].pixel_h > 0:
                    im1 = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
                    sf2_codec.replace_sf2_frame_rgba(sf2, 0, im1)
                    mod_bytes = sf2_codec.pack_sf2_bytes(sf2)
                    sf2_back = sf2_codec.parse_sf2_bytes(mod_bytes)
                    im2 = sf2_codec.decode_sf2_frame_rgba(sf2_back, 0)
                    np.testing.assert_array_equal(np.asarray(im1), np.asarray(im2))
                    repacked_rgba += 1

        self.assertGreaterEqual(checked, 400)
        self.assertEqual(repacked_rgba, 15)


if __name__ == "__main__":
    unittest.main()
