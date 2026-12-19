"""Unit and integration tests for ychjl Phase 4B 4x HD Bucket-B texture pack pipeline."""

from __future__ import annotations

import io
import json
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from tools.ychjl import build_hd_pack, classify_assets, dat_codec, sf2_codec

GAME_DIR_CANDIDATES = (
    Path(r"C:\src\Tiandi Jie Project-ychjl\work\ychjl\game"),
    Path(r"C:\src\Tiandi Jie Project\work\ychjl\game"),
)


def _find_game_dir() -> Path | None:
    for p in GAME_DIR_CANDIDATES:
        if (p / "multimedia" / "Sys" / "Sys.dat").exists():
            return p
    return None


class TestYchjlHdPack(unittest.TestCase):
    def test_upscale_illustration_4x_preserves_alpha_and_exact_scale(self) -> None:
        arr = np.zeros((24, 32, 4), dtype=np.uint8)
        arr[4:20, 6:26] = (210, 140, 60, 255)
        hd = build_hd_pack.upscale_illustration_4x(arr, deband=True)
        self.assertEqual(hd.shape, (96, 128, 4))
        self.assertEqual(int(hd[0, 0, 3]), 0)
        self.assertEqual(int(hd[48, 64, 3]), 255)
        self.assertGreater(int(hd[48, 64, 0]), 180)

    def test_large_4480px_backdrop_tiling_respects_d3d11_16384_limit(self) -> None:
        # Simulate widest real ychjl map (mp1406: 4480x1968 -> 17920x7872 @ 4x > 16384 D3D11 limit!)
        # Use a fast 4480x64 strip (17920x256 @ 4x) to validate horizontal >16K tiling in <1s
        w1, h1 = 4480, 64
        grad = np.zeros((h1, w1, 3), dtype=np.uint8)
        grad[:, :, 0] = np.linspace(20, 240, w1, dtype=np.uint8)[None, :]
        grad[:, :, 1] = 110
        grad[:, :, 2] = 60
        buf = io.BytesIO()
        Image.fromarray(grad, mode="RGB").save(buf, format="JPEG", quality=90)
        jpg_bytes = buf.getvalue()

        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "mp1406"
            info = build_hd_pack.generate_tiled_backdrop_4x(jpg_bytes, out_dir, tile_w_1x=512, tile_h_1x=512)
            self.assertEqual(info["width"], 4480)
            self.assertEqual(info["height"], 64)
            self.assertEqual(info["tile_cols"], 9)
            self.assertEqual(info["tile_rows"], 1)
            self.assertEqual(info["tiles_written"], 9)
            self.assertLessEqual(info["max_tile_dim_4x"], 2048)
            self.assertLess(info["max_tile_dim_4x"], build_hd_pack.D3D11_MAX_TEXTURE_DIM)

            # Verify stitched 4x width == 17,920 px exactly and every tile is <= 2048 px
            total_w4 = 0
            for tx in range(9):
                with Image.open(out_dir / f"t_{tx}_0.png") as tim:
                    self.assertLessEqual(tim.width, 2048)
                    self.assertEqual(tim.height, 256)
                    total_w4 += tim.width
            self.assertEqual(total_w4, 4480 * 4)

    def test_sf2_fingerprint_invariant_across_compression_flag(self) -> None:
        # Build synthetic SF2 uncompressed and zlib-compressed versions -> must yield identical fingerprint
        im = Image.new("RGBA", (64, 48), (0, 0, 0, 0))
        for y in range(16):
            for x in range(64):
                im.putpixel((x, y), (240, 180, 48, 255))
        cols, rows, tiles, grid = sf2_codec.encode_sf2_frame_rgba(im, tile_w=64, tile_h=48)
        hdr = bytearray(sf2_codec.SF2_HEADER_SIZE)
        hdr[0:4] = sf2_codec.SF2_MAGIC
        hdr[4] = 2
        struct.pack_into("<HHHB", hdr, 5, sf2_codec.SF2_HEADER_SIZE, 64, 48, sf2_codec.SF2_COMP_NONE)
        struct.pack_into("<II", hdr, 0x0C, 64, 48)
        sf_raw = sf2_codec.Sf2File(
            header_raw=bytes(hdr),
            tile_w=64,
            tile_h=48,
            compression_flag=sf2_codec.SF2_COMP_NONE,
            canvas_w=64,
            canvas_h=48,
            anim_section_raw=b"",
            frames=[sf2_codec.Sf2Frame(cols, rows, 64, 48, 0, 0, 0, grid)],
            tiles_raw=tiles,
            sound_section_raw=b"",
            sound_count=0,
            modified=True,
        )
        raw_uncomp = sf2_codec.pack_sf2_bytes(sf_raw, force_rebuild=True)
        sf_raw.compression_flag = sf2_codec.SF2_COMP_ZLIB
        raw_zlib = sf2_codec.pack_sf2_bytes(sf_raw, force_rebuild=True)

        fp_uncomp = build_hd_pack.compute_sf2_fingerprint(raw_uncomp)
        fp_zlib = build_hd_pack.compute_sf2_fingerprint(raw_zlib)
        self.assertEqual(fp_uncomp, fp_zlib)

    def test_jpg_hd_dir_collision_disambiguation_and_thumb_rgb(self) -> None:
        self.assertEqual(build_hd_pack._jpg_hd_rel_dir("multimedia/Map/mp1406.DAT", "MP1406.JPG"), "hd/jpg/mp1406")
        self.assertEqual(build_hd_pack._jpg_hd_rel_dir("multimedia/Map/mp0204.DAT", "MP0204.JPG"), "hd/jpg/mp0204")
        self.assertEqual(
            build_hd_pack._jpg_hd_rel_dir("multimedia/Map/mp0209.DAT", "MP0204.JPG"),
            "hd/jpg/mp0209__mp0204",
        )
        self.assertEqual(
            build_hd_pack._jpg_hd_rel_dir("<loose>", "multimedia/Map/mp1403/mp1403.JPG"),
            "hd/jpg/loose__mp1403",
        )
        self.assertNotEqual(
            build_hd_pack._jpg_hd_rel_dir("multimedia/Map/mp1803-1.DAT", "MP1803.JPG"),
            build_hd_pack._jpg_hd_rel_dir("multimedia/Map/mp1803-3.DAT", "MP1803.JPG"),
        )

        # 4x4 block-mean RGB signature is 96 hex chars (48 bytes)
        im = Image.new("RGB", (64, 48), (160, 80, 40))
        buf = io.BytesIO()
        im.save(buf, format="JPEG", quality=98)
        hex_sig = build_hd_pack.compute_jpg_thumb_rgb_hex(buf.getvalue())
        self.assertEqual(len(hex_sig), 96)
        raw_sig = bytes.fromhex(hex_sig)
        self.assertLess(abs(raw_sig[0] - 160), 4)
        self.assertLess(abs(raw_sig[1] - 80), 4)
        self.assertLess(abs(raw_sig[2] - 40), 4)

    def test_real_bucket_b_manifest_and_zero_bucket_c_leakage(self) -> None:
        game_dir = _find_game_dir()
        if game_dir is None:
            self.skipTest("Extracted ychjl game directory not present")

        manifest_path = game_dir / "hd" / "bucket_b_manifest.json"
        if not manifest_path.exists():
            self.skipTest("hd/bucket_b_manifest.json not yet generated")

        man = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(man["version"], 1)
        self.assertEqual(man["scale"], 4)
        self.assertEqual(man["bucket_b_sf2_count"], 69)
        self.assertEqual(man["hybrid_ab_sf2_count"], 9)
        self.assertEqual(man["bucket_b_jpg_count"], 355)
        self.assertEqual(man["bucket_c_excluded_count"], 7838)
        en_hybrid_expected = 9 if (game_dir / "en" / "multimedia" / "MenusDir.DAT").is_file() else 0
        self.assertEqual(man.get("hybrid_ab_en_sf2_count", 0), en_hybrid_expected)
        self.assertEqual(len(man["sf2_entries"]), 78 + en_hybrid_expected)
        self.assertEqual(len(man["jpg_entries"]), 355)
        self.assertEqual(man["jpg_unique_sha256_count"] + man["jpg_deduplicated_count"], 355)
        self.assertGreater(man["jpg_deduplicated_count"], 0)

        # Verify ZERO Bucket-C leakage in manifest
        for e in man["sf2_entries"] + man["jpg_entries"]:
            c_name = Path(e["container"]).name.lower() if e["container"] != "<loose>" else ""
            self.assertNotIn(c_name, classify_assets.FORBIDDEN_BUCKET_C_DATS)
            self.assertNotEqual(e["bucket"], "C")
            self.assertTrue(e["upscale_4x"])
            if e["entry_path"].lower().endswith(".sf2"):
                self.assertNotIn("/map/", f"/{e['container'].lower()}")
                self.assertNotIn("/map/", f"/{e['entry_path'].lower()}")

        # Verify dual ZH + EN fingerprints and 4x frames for hybrid MEN9300 (Title), MEN0001 (Camp), MEN7001, and MEN4010..4014
        if en_hybrid_expected == 9:
            en_entries = [e for e in man["sf2_entries"] if e["lang"] == "en"]
            self.assertEqual(len(en_entries), 9)
            for stem_chk in ("MEN9300", "MEN0001"):
                pair = [e for e in man["sf2_entries"] if Path(e["entry_path"]).stem.upper() == stem_chk]
                self.assertEqual({e["lang"] for e in pair}, {"zh", "en"})
                self.assertNotEqual(pair[0]["tile_crc32"], pair[1]["tile_crc32"])
            for e in en_entries:
                self.assertTrue(e["hd_dir"].startswith("hd/sf2_en/"))
                self.assertTrue((game_dir / e["hd_dir"] / "f000.png").is_file())

        # Verify SHA-256 JPG deduplication: identical SHA-256 share one hd_dir; distinct SHA-256 never share hd_dir
        sha_to_dir: dict[str, str] = {}
        dir_to_sha: dict[str, str] = {}
        for j in man["jpg_entries"]:
            sha = j["jpg_sha256"]
            hd_dir = j["hd_dir"]
            if sha in sha_to_dir:
                self.assertEqual(sha_to_dir[sha], hd_dir)
            else:
                sha_to_dir[sha] = hd_dir
            if hd_dir in dir_to_sha:
                self.assertEqual(dir_to_sha[hd_dir], sha)
            else:
                dir_to_sha[hd_dir] = sha

        # Verify all SF2 assets (ZH + EN hybrids) have their f000.png generated at 4x <= 4096 px
        for e in man["sf2_entries"]:
            f0 = game_dir / e["hd_dir"] / "f000.png"
            self.assertTrue(f0.exists(), f"Missing generated SF2 4x frame: {f0}")

        # Verify mp1406 (4480x1968 -> 17920x7872 @ 4x) is tiled with every tile <= 2048 px
        mp1406 = [j for j in man["jpg_entries"] if j["basename_lower"] == "mp1406.jpg"]
        self.assertEqual(len(mp1406), 1)
        self.assertEqual(mp1406[0]["width"], 4480)
        self.assertEqual(mp1406[0]["height"], 1968)
        self.assertEqual(mp1406[0]["tile_cols"], 9)
        self.assertEqual(mp1406[0]["tile_rows"], 4)
        if mp1406[0]["generated"]:
            t0 = game_dir / mp1406[0]["hd_dir"] / "t_0_0.png"
            t_last = game_dir / mp1406[0]["hd_dir"] / "t_8_3.png"
            self.assertTrue(t0.exists() and t_last.exists())
            with Image.open(t0) as im0, Image.open(t_last) as im_last:
                self.assertEqual(im0.size, (2048, 2048))
                self.assertEqual(im_last.size, ((4480 - 8 * 512) * 4, (1968 - 3 * 512) * 4))


if __name__ == "__main__":
    unittest.main()
