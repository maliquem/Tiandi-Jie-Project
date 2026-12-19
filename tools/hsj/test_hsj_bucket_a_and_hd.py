"""Unit and live-asset verification tests for hsj Phase 4B:
- Complete 68/68 Bucket-A .SF2 ZH -> EN localization (37 unique stems, 31 byte-identical menu mirrors,
  5 Fight/Itf loose SF2s, Sys.DAT::F-YESNO.SF2 merged with EN NAMELIST.LIS + PROMPT.LST)
- Complete 4x HD Bucket-B 2D illustration pack (0% Bucket-C leakage across 6,059 pixel-art assets,
  dual ZH + EN fingerprints for 3 hybrid A+2D stems, SHA-256 JPG deduplication, <=2048 px tiles)
"""

from __future__ import annotations

import hashlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from tools.hsj import (
    build_hd_pack,
    classify_assets,
    dat_codec,
    localize_bucket_a_sf2,
    msg_codec,
    sf2_codec,
)

REPO_ROOT = Path(__file__).resolve().parents[2]
_GAME_DIR_CANDIDATES = [
    REPO_ROOT / "work" / "hsj" / "game",
    Path(r"C:\src\Tiandi Jie Project-hsj\work\hsj\game"),
]
GAME_DIR = next((p for p in _GAME_DIR_CANDIDATES if (p / "Multimedia" / "Sys" / "Sys.DAT").is_file()), _GAME_DIR_CANDIDATES[0])
EN_DIR = GAME_DIR / "en"
HD_DIR = GAME_DIR / "hd"


class TestHsjBucketALocalizerSynthetic(unittest.TestCase):
    def test_inpaint_harmonic_fills_masked_region_cleanly(self) -> None:
        arr = np.full((24, 24, 4), [220, 200, 160, 255], dtype=np.uint8)
        arr[8:16, 8:16] = [20, 10, 5, 255]
        mask = np.zeros((24, 24), dtype=bool)
        mask[8:16, 8:16] = True
        out = localize_bucket_a_sf2._inpaint_harmonic(arr, mask, iterations=80)
        self.assertLess(np.abs(out[12, 12, :3].astype(int) - np.array([220, 200, 160])).max(), 3)
        np.testing.assert_array_equal(out[0:6, 0:6], arr[0:6, 0:6])

    def test_plate_brightness_and_row_span_helpers(self) -> None:
        light = np.full((24, 80, 4), [185, 165, 130, 255], dtype=np.uint8)
        dark = np.full((24, 80, 4), [78, 72, 54, 255], dtype=np.uint8)
        self.assertFalse(localize_bucket_a_sf2._plate_is_dark(light, (4, 4, 76, 20)))
        self.assertTrue(localize_bucket_a_sf2._plate_is_dark(dark, (4, 4, 76, 20)))

        shifted = np.zeros((24, 94, 4), dtype=np.uint8)
        shifted[:, 21:94] = (180, 160, 125, 255)
        self.assertEqual(localize_bucket_a_sf2._detect_row_x_span(shifted, 0, 24), (21, 93))

    def test_pixel_4x6_and_open_seal_emblem(self) -> None:
        arr = np.full((14, 14, 4), [214, 174, 124, 255], dtype=np.uint8)
        localize_bucket_a_sf2._draw_pixel_4x6(arr, "FR", 7, 7)
        self.assertTrue((arr[:, :, 0] < 60).any())

        im = Image.new("RGBA", (32, 32), (240, 236, 224, 255))
        localize_bucket_a_sf2._draw_seal_emblem(im, (4, 4, 26, 26))
        sarr = np.asarray(im)
        # Border is crimson, interior corner (9, 10) has open pale space (not a solid tofu block)
        self.assertGreater(int(sarr[4, 15, 0]), 150)
        self.assertLess(int(sarr[4, 15, 2]), 50)
        self.assertGreater(int(sarr[9, 10, 2]), 180)

    def test_localize_all_bucket_a_refuses_in_place_out_dir(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "game"
            p.mkdir()
            with self.assertRaises(ValueError):
                localize_bucket_a_sf2.localize_all_bucket_a(p, p)


class TestHsjBucketARepackedLiveAssets(unittest.TestCase):
    @unittest.skipUnless((EN_DIR / "Multimedia" / "menusdir.DAT").is_file(), "Localized EN hsj assets not generated")
    def test_all_66_bucket_a_repacked_and_mirrored_cleanly(self) -> None:
        rep = classify_assets.scan_game_assets(GAME_DIR)
        bucket_a = rep["bucket_a_entries"]
        self.assertEqual(len(bucket_a), 68)

        orig_menus = dat_codec.parse_dat_bytes((GAME_DIR / "Multimedia/menusdir.DAT").read_bytes())
        en_menus = dat_codec.parse_dat_bytes((EN_DIR / "Multimedia/menusdir.DAT").read_bytes())
        orig_sys = dat_codec.parse_dat_bytes((GAME_DIR / "Multimedia/Sys/Sys.DAT").read_bytes())
        en_sys = dat_codec.parse_dat_bytes((EN_DIR / "Multimedia/Sys/Sys.DAT").read_bytes())

        # 1. Sys.DAT preserves translated EN NAMELIST.LIS (97 entries) and PROMPT.LST (56 entries) with 0 CJK
        for table_name, expected_non_empty in (("NAMELIST.LIS", 97), ("PROMPT.LST", 56)):
            ent = en_sys.get_file(table_name)
            self.assertIsNotNone(ent, f"Missing {table_name} in EN Sys.DAT")
            orig_ent = orig_sys.get_file(table_name)
            self.assertNotEqual(ent.payload, orig_ent.payload, f"{table_name} reverted to Chinese!")
            parsed = msg_codec.parse_lis_bytes(ent.payload)
            non_empty = [e for e in parsed.entries if e.text.strip()]
            self.assertEqual(len(non_empty), expected_non_empty)
            for e in non_empty:
                self.assertFalse(
                    any(0x4E00 <= ord(ch) <= 0x9FFF for ch in e.text),
                    f"CJK leaked in EN Sys.DAT::{table_name} [{e.index}]: {e.text!r}",
                )

        # 2. All 66 Bucket-A SF2s parse cleanly, differ from ZH originals, and preserve frame count/dims/anims/sounds
        menus_en_by_stem: dict[str, bytes] = {}
        loose_menus_by_stem: dict[str, bytes] = {}
        bucket_a_menus_paths: set[str] = set()
        total_frames = 0

        for it in bucket_a:
            c = it["container"]
            ep = it["entry_path"]
            stem = Path(ep).stem.upper()
            if c == "<loose>":
                orig_raw = (GAME_DIR / ep).read_bytes()
                en_path = EN_DIR / ep
                self.assertTrue(en_path.is_file(), f"Missing localized loose SF2: {en_path}")
                en_raw = en_path.read_bytes()
                if ep.lower().startswith("multimedia/menus/"):
                    loose_menus_by_stem[stem] = en_raw
            elif c == "Multimedia/menusdir.DAT":
                bucket_a_menus_paths.add(ep.lower())
                orig_raw = orig_menus.get_file(ep).payload
                en_raw = en_menus.get_file(ep).payload
                menus_en_by_stem[stem] = en_raw
            elif c == "Multimedia/Sys/Sys.DAT":
                orig_raw = orig_sys.get_file(ep).payload
                en_raw = en_sys.get_file(ep).payload
            else:
                self.fail(f"Unexpected Bucket-A container: {c}")

            self.assertNotEqual(
                hashlib.sha256(orig_raw).digest(),
                hashlib.sha256(en_raw).digest(),
                f"Bucket-A asset unchanged vs ZH: {c}:{ep}",
            )
            orig_sf2 = sf2_codec.parse_sf2_bytes(orig_raw)
            en_sf2 = sf2_codec.parse_sf2_bytes(en_raw)
            self.assertEqual(orig_sf2.frame_count, en_sf2.frame_count)
            self.assertEqual(orig_sf2.anim_count, en_sf2.anim_count)
            self.assertEqual(orig_sf2.sound_count, en_sf2.sound_count)
            for fi in range(orig_sf2.frame_count):
                self.assertEqual(
                    (orig_sf2.frames[fi].pixel_w, orig_sf2.frames[fi].pixel_h),
                    (en_sf2.frames[fi].pixel_w, en_sf2.frames[fi].pixel_h),
                    f"Frame dim mismatch on {c}:{ep} f{fi}",
                )
            total_frames += en_sf2.frame_count

        self.assertEqual(total_frames, 538)

        # 3. All 31 menu stems are 100% byte-identical between menusdir.DAT and loose Multimedia/menus/*.SF2
        self.assertEqual(len(menus_en_by_stem), 31)
        self.assertEqual(set(menus_en_by_stem.keys()), set(loose_menus_by_stem.keys()))
        for stem in sorted(menus_en_by_stem):
            self.assertEqual(
                menus_en_by_stem[stem],
                loose_menus_by_stem[stem],
                f"Mirror mismatch between menusdir.DAT and loose Multimedia/menus/ for {stem}",
            )

        # 4. ALL non-Bucket-A entries in menusdir.DAT and Sys.DAT (except NAMELIST.LIS/PROMPT.LST) are SHA-256 untouched
        for orig_e in orig_menus.iter_files():
            if orig_e.rel_path.lower() in bucket_a_menus_paths:
                continue
            en_e = en_menus.get_file(orig_e.rel_path)
            self.assertIsNotNone(en_e)
            self.assertEqual(
                hashlib.sha256(orig_e.payload).digest(),
                hashlib.sha256(en_e.payload).digest(),
                f"Non-Bucket-A menusdir entry modified: {orig_e.rel_path}",
            )

        for orig_e in orig_sys.iter_files():
            if orig_e.rel_path.lower() in {"f-yesno.sf2", "namelist.lis", "prompt.lst"}:
                continue
            en_e = en_sys.get_file(orig_e.rel_path)
            self.assertIsNotNone(en_e)
            self.assertEqual(
                hashlib.sha256(orig_e.payload).digest(),
                hashlib.sha256(en_e.payload).digest(),
                f"Non-Bucket-A Sys.DAT entry modified: {orig_e.rel_path}",
            )


class TestHsjHdPack(unittest.TestCase):
    def test_upscale_illustration_4x_preserves_alpha_and_exact_scale(self) -> None:
        arr = np.zeros((24, 32, 4), dtype=np.uint8)
        arr[4:20, 6:26] = (210, 140, 60, 255)
        hd = build_hd_pack.upscale_illustration_4x(arr, deband=True)
        self.assertEqual(hd.shape, (96, 128, 4))
        self.assertEqual(int(hd[0, 0, 3]), 0)
        self.assertEqual(int(hd[48, 64, 3]), 255)
        self.assertGreater(int(hd[48, 64, 0]), 180)

    def test_wide_4288px_backdrop_tiling_respects_d3d11_16384_limit(self) -> None:
        # Simulate widest hsj map (MP0701: 4288x1008 -> 17152x4032 @ 4x > 16384 D3D11 limit!)
        w1, h1 = 4288, 64
        grad = np.zeros((h1, w1, 3), dtype=np.uint8)
        grad[:, :, 0] = np.linspace(20, 240, w1, dtype=np.uint8)[None, :]
        grad[:, :, 1] = 110
        grad[:, :, 2] = 60
        buf = io.BytesIO()
        Image.fromarray(grad, mode="RGB").save(buf, format="JPEG", quality=90)
        jpg_bytes = buf.getvalue()

        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "mp0701"
            info = build_hd_pack.generate_tiled_backdrop_4x(jpg_bytes, out_dir, tile_w_1x=512, tile_h_1x=512)
            self.assertEqual(info["width"], 4288)
            self.assertEqual(info["height"], 64)
            self.assertEqual(info["tile_cols"], 9)
            self.assertEqual(info["tile_rows"], 1)
            self.assertEqual(info["tiles_written"], 9)
            self.assertLessEqual(info["max_tile_dim_4x"], 2048)
            self.assertLess(info["max_tile_dim_4x"], build_hd_pack.D3D11_MAX_TEXTURE_DIM)

            total_w4 = 0
            for tx in range(9):
                with Image.open(out_dir / f"t_{tx}_0.png") as tim:
                    self.assertLessEqual(tim.width, 2048)
                    self.assertEqual(tim.height, 256)
                    total_w4 += tim.width
            self.assertEqual(total_w4, 4288 * 4)

    def test_sf2_fingerprint_invariant_across_compression_flag(self) -> None:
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
        self.assertEqual(
            build_hd_pack.compute_sf2_fingerprint(raw_uncomp),
            build_hd_pack.compute_sf2_fingerprint(raw_zlib),
        )

    def test_sf2_fingerprint_rejects_truncated_and_corrupt_buffers(self) -> None:
        hdr = bytearray(sf2_codec.SF2_HEADER_SIZE)
        hdr[0:4] = sf2_codec.SF2_MAGIC
        hdr[4] = 2
        struct.pack_into("<HHHB", hdr, 5, sf2_codec.SF2_HEADER_SIZE, 64, 48, sf2_codec.SF2_COMP_ZLIB)
        # Truncated before 8-byte uncompressed size header
        with self.assertRaises(ValueError):
            build_hd_pack.compute_sf2_fingerprint(bytes(hdr) + b"\x00\x01")
        # Valid size header but corrupt zlib stream
        with self.assertRaises(ValueError):
            build_hd_pack.compute_sf2_fingerprint(
                bytes(hdr) + struct.pack("<II", sf2_codec.SF2_HEADER_SIZE + 16, sf2_codec.SF2_HEADER_SIZE + 16) + b"badzlib"
            )
        # Uncompressed buffer with tile table pointing outside tile section
        struct.pack_into("<HHHB", hdr, 5, sf2_codec.SF2_HEADER_SIZE, 64, 48, sf2_codec.SF2_COMP_NONE)
        struct.pack_into("<HII", hdr, 0x28, 1, sf2_codec.SF2_HEADER_SIZE, 6)
        bad_tile_buf = bytes(hdr) + struct.pack("<IH", sf2_codec.SF2_HEADER_SIZE + 4, 0x0000)
        with self.assertRaises(ValueError):
            build_hd_pack.compute_sf2_fingerprint(bad_tile_buf)

    def test_build_hd_pack_guards_and_skip_existing_sha_invalidation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            game_dir = Path(tmp) / "game"
            en_dir = Path(tmp) / "en"
            (game_dir / "Multimedia" / "menus").mkdir(parents=True)
            (game_dir / "Multimedia" / "Fight").mkdir(parents=True)
            en_dir.mkdir(parents=True)

            def make_sf2(rgb: tuple[int, int, int]) -> bytes:
                im = Image.new("RGBA", (64, 48), (*rgb, 255))
                cols, rows, tiles, grid = sf2_codec.encode_sf2_frame_rgba(im, tile_w=64, tile_h=48)
                h = bytearray(sf2_codec.SF2_HEADER_SIZE)
                h[0:4] = sf2_codec.SF2_MAGIC
                h[4] = 2
                struct.pack_into("<HHHB", h, 5, sf2_codec.SF2_HEADER_SIZE, 64, 48, sf2_codec.SF2_COMP_NONE)
                struct.pack_into("<II", h, 0x0C, 64, 48)
                sf = sf2_codec.Sf2File(
                    header_raw=bytes(h), tile_w=64, tile_h=48, compression_flag=sf2_codec.SF2_COMP_NONE,
                    canvas_w=64, canvas_h=48, anim_section_raw=b"",
                    frames=[sf2_codec.Sf2Frame(cols, rows, 64, 48, 0, 0, 0, grid)],
                    tiles_raw=tiles, sound_section_raw=b"", sound_count=0, modified=True,
                )
                return sf2_codec.pack_sf2_bytes(sf, force_rebuild=True)

            # Put a Bucket-C combat sprite + one Hybrid A+2D menu SF2 in game_dir
            (game_dir / "Multimedia" / "Fight" / "spr_c.SF2").write_bytes(make_sf2((10, 20, 30)))
            (game_dir / "Multimedia" / "menus" / "MEN_9304.SF2").write_bytes(make_sf2((200, 120, 40)))

            # 1. Reject en_dir == game_dir
            with self.assertRaises(ValueError):
                build_hd_pack.build_hsj_hd_pack(game_dir, en_dir=game_dir, jpg_mode="none")
            # 2. Reject jpg_stems when jpg_mode != 'starter'
            with self.assertRaises(ValueError):
                build_hd_pack.build_hsj_hd_pack(game_dir, jpg_mode="all", jpg_stems=["mp0101"])
            # 3. Reject explicit en_dir missing hybrid entry (FileNotFoundError, not KeyError)
            with self.assertRaises(FileNotFoundError):
                build_hd_pack.build_hsj_hd_pack(game_dir, en_dir=en_dir, jpg_mode="none")

            # 3b. Reject explicit en_dir containing byte-identical ZH hybrid, skip when implicit
            (en_dir / "Multimedia" / "menus").mkdir(parents=True)
            en_sf2_path = en_dir / "Multimedia" / "menus" / "MEN_9304.SF2"
            en_sf2_path.write_bytes((game_dir / "Multimedia" / "menus" / "MEN_9304.SF2").read_bytes())
            with self.assertRaises(ValueError):
                build_hd_pack.build_hsj_hd_pack(game_dir, out_hd_dir=Path(tmp) / "hd_bad", en_dir=en_dir, jpg_mode="none")
            (game_dir / "en" / "Multimedia" / "menus").mkdir(parents=True)
            (game_dir / "en" / "Multimedia" / "menus" / "MEN_9304.SF2").write_bytes(
                (game_dir / "Multimedia" / "menus" / "MEN_9304.SF2").read_bytes()
            )
            res_implicit = build_hd_pack.build_hsj_hd_pack(game_dir, out_hd_dir=Path(tmp) / "hd_imp", jpg_mode="none")
            self.assertEqual(res_implicit["hybrid_ab_en_sf2"], 0)

            # 4. Verify Bucket-C excluded and --skip-existing invalidates stale PNGs when EN SF2 changes
            en_sf2_path.write_bytes(make_sf2((40, 180, 60)))
            hd_out = Path(tmp) / "hd"
            res1 = build_hd_pack.build_hsj_hd_pack(game_dir, out_hd_dir=hd_out, en_dir=en_dir, jpg_mode="none")
            self.assertEqual(res1["bucket_c_excluded"], 1)
            self.assertEqual(res1["hybrid_ab_en_sf2"], 1)
            png_en = hd_out / "sf2_en" / "loose" / "men_9304" / "f000.png"
            with Image.open(png_en) as im1:
                g1 = im1.getpixel((32, 32))[1]
            self.assertGreater(g1, 150)

            # Mutate EN SF2 color and rerun with skip_existing=True -> must detect SHA mismatch and regenerate!
            en_sf2_path.write_bytes(make_sf2((40, 50, 210)))
            build_hd_pack.build_hsj_hd_pack(game_dir, out_hd_dir=hd_out, en_dir=en_dir, jpg_mode="none", skip_existing=True)
            with Image.open(png_en) as im2:
                _, g2, b2, _ = im2.getpixel((32, 32))
            self.assertLess(g2, 90)
            self.assertGreater(b2, 180)

    def test_jpg_hd_dir_unique_c_slug_e_slug_and_thumb_rgb(self) -> None:
        self.assertEqual(
            build_hd_pack._jpg_hd_rel_dir("Multimedia/Map/MP0000.DAT", "MP0101.JPG"),
            "hd/jpg/mp0000__mp0101",
        )
        self.assertEqual(
            build_hd_pack._jpg_hd_rel_dir("Multimedia/Map/Mp0101.dat", "MP0101.JPG"),
            "hd/jpg/mp0101__mp0101",
        )
        self.assertNotEqual(
            build_hd_pack._jpg_hd_rel_dir("Multimedia/Map/MP0000.DAT", "MP0101.JPG"),
            build_hd_pack._jpg_hd_rel_dir("Multimedia/Map/Mp0101.dat", "MP0101.JPG"),
        )
        im = Image.new("RGB", (64, 48), (160, 80, 40))
        buf = io.BytesIO()
        im.save(buf, format="JPEG", quality=98)
        hex_sig = build_hd_pack.compute_jpg_thumb_rgb_hex(buf.getvalue())
        self.assertEqual(len(hex_sig), 96)
        raw_sig = bytes.fromhex(hex_sig)
        self.assertLess(abs(raw_sig[0] - 160), 4)
        self.assertLess(abs(raw_sig[1] - 80), 4)
        self.assertLess(abs(raw_sig[2] - 40), 4)

    def test_jpg_mode_all_and_sha256_deduplication_synthetic(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            game_dir = Path(tmp) / "game"
            map_dir = game_dir / "Multimedia" / "Map"
            map_dir.mkdir(parents=True, exist_ok=True)
            im_a = Image.new("RGB", (64, 48), (120, 80, 40))
            im_b = Image.new("RGB", (64, 48), (40, 90, 150))
            buf_a, buf_b = io.BytesIO(), io.BytesIO()
            im_a.save(buf_a, format="JPEG", quality=92)
            im_b.save(buf_b, format="JPEG", quality=92)
            jpg_a, jpg_b = buf_a.getvalue(), buf_b.getvalue()

            def make_dat(name: str, entry_name: str, payload: bytes) -> bytes:
                arc = dat_codec.DatVfsArchive(
                    version=1, flag1=1, flag2=1, top_count=1, reserved=0, archive_name=name,
                    entries=[dat_codec.DatVfsEntry(0, False, len(payload), 0, entry_name, entry_name, 0, payload)],
                )
                return dat_codec.pack_dat_bytes(arc)

            (map_dir / "MP0101.DAT").write_bytes(make_dat("MP0101", "MP0101.JPG", jpg_a))
            (map_dir / "MP0102.DAT").write_bytes(make_dat("MP0102", "MP0101.JPG", jpg_a))  # duplicate SHA-256
            (map_dir / "MP0103.DAT").write_bytes(make_dat("MP0103", "MP0103.JPG", jpg_b))

            res = build_hd_pack.build_hsj_hd_pack(game_dir, jpg_mode="all", tile_size_1x=64)
            self.assertEqual(res["jpg_registered"], 3)
            self.assertEqual(res["jpg_unique_sha256"], 2)
            self.assertEqual(res["jpg_deduplicated"], 1)
            self.assertEqual(res["jpg_generated_unique"], 2)
            man = json.loads((game_dir / "hd" / "bucket_b_manifest.json").read_text(encoding="utf-8"))
            self.assertTrue(all(e["generated"] for e in man["jpg_entries"]))
            self.assertEqual(man["jpg_entries"][0]["hd_dir"], man["jpg_entries"][1]["hd_dir"])
            self.assertNotEqual(man["jpg_entries"][0]["hd_dir"], man["jpg_entries"][2]["hd_dir"])

            # Verify duplicate backfill when 1st occurrence is NOT in starter stems, 2nd IS
            (map_dir / "MP0999.DAT").write_bytes(make_dat("MP0999", "ZZ_FIRST.JPG", jpg_a))
            (map_dir / "MP0101.DAT").unlink()
            (map_dir / "MP0102.DAT").write_bytes(make_dat("MP0102", "MP0101.JPG", jpg_a))
            res2 = build_hd_pack.build_hsj_hd_pack(
                game_dir, out_hd_dir=game_dir / "hd2", jpg_mode="starter", tile_size_1x=64
            )
            man2 = json.loads((game_dir / "hd2" / "bucket_b_manifest.json").read_text(encoding="utf-8"))
            dup_pair = [e for e in man2["jpg_entries"] if e["jpg_sha256"] == hashlib.sha256(jpg_a).hexdigest()]
            self.assertEqual(len(dup_pair), 2)
            self.assertEqual(dup_pair[0]["hd_dir"], dup_pair[1]["hd_dir"])
            self.assertTrue(all(e["generated"] for e in dup_pair))
            self.assertTrue((game_dir / "hd2" / Path(dup_pair[0]["hd_dir"]).relative_to("hd") / "t_0_0.png").is_file())

    @unittest.skipUnless((HD_DIR / "bucket_b_manifest.json").is_file(), "work/hsj/game/hd/bucket_b_manifest.json not generated")
    def test_real_bucket_b_manifest_zero_bucket_c_and_dual_hybrids(self) -> None:
        man = json.loads((HD_DIR / "bucket_b_manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(man["version"], 1)
        self.assertEqual(man["game"], "hsj")
        self.assertEqual(man["scale"], 4)
        self.assertEqual(man["bucket_b_sf2_count"], 57)
        self.assertEqual(man["hybrid_ab_sf2_count"], 6)
        self.assertEqual(man["hybrid_ab_en_sf2_count"], 6)
        self.assertEqual(man["bucket_b_jpg_count"], 231)
        self.assertEqual(man["bucket_c_excluded_count"], 6057)
        self.assertEqual(len(man["sf2_entries"]), 69)  # 57 Bucket B + 6 hybrid ZH + 6 hybrid EN
        self.assertEqual(len(man["jpg_entries"]), 231)
        self.assertEqual(man["jpg_unique_sha256_count"], 196)
        self.assertEqual(man["jpg_deduplicated_count"], 35)
        self.assertEqual(man["jpg_unique_sha256_count"] + man["jpg_deduplicated_count"], 231)

        # 1. Verify ZERO Bucket-C leakage across every single manifest entry
        for e in man["sf2_entries"] + man["jpg_entries"]:
            c_name = Path(e["container"]).name.lower() if e["container"] != "<loose>" else ""
            self.assertNotIn(c_name, classify_assets.FORBIDDEN_BUCKET_C_DATS)
            self.assertNotEqual(e["bucket"], "C")
            self.assertTrue(e["upscale_4x"])
            if e["entry_path"].lower().endswith(".sf2"):
                self.assertNotIn("/map/", f"/{e['container'].lower()}")
                self.assertNotIn("/map/", f"/{e['entry_path'].lower()}")

        # 2. Verify dual ZH + EN fingerprints, live en/ sync, and 4x PNGs for all 3 hybrid stems (MEN_0001, MEN_9300, MEN_9304)
        en_entries = [e for e in man["sf2_entries"] if e["lang"] == "en"]
        self.assertEqual(len(en_entries), 6)
        en_menus_arc = dat_codec.parse_dat_bytes((EN_DIR / "Multimedia/menusdir.DAT").read_bytes())
        for hybrid_stem in ("MEN_0001", "MEN_9300", "MEN_9304"):
            pair = [e for e in man["sf2_entries"] if Path(e["entry_path"]).stem.upper() == hybrid_stem]
            self.assertEqual({e["lang"] for e in pair}, {"zh", "en"})
            zh_crcs = {e["tile_crc32"] for e in pair if e["lang"] == "zh"}
            en_crcs = {e["tile_crc32"] for e in pair if e["lang"] == "en"}
            self.assertNotEqual(zh_crcs, en_crcs, f"Hybrid {hybrid_stem} ZH and EN tile_crc32 unexpectedly equal")
        for e in en_entries:
            self.assertTrue(e["hd_dir"].startswith("hd/sf2_en/"))
            self.assertTrue((GAME_DIR / e["hd_dir"] / "f000.png").is_file())
            if e["container"] == "<loose>":
                live_raw = (EN_DIR / e["entry_path"]).read_bytes()
            elif e["container"] == "Multimedia/menusdir.DAT":
                live_raw = en_menus_arc.get_file(e["entry_path"]).payload
            else:
                self.fail(f"Unexpected EN hybrid container: {e['container']}")
            self.assertEqual(
                hashlib.sha256(live_raw).hexdigest(),
                e["sf2_sha256"],
                f"Stale HD manifest: {e['container']}:{e['entry_path']} sf2_sha256 drifted from work/hsj/game/en/",
            )
            live_fp = build_hd_pack.compute_sf2_fingerprint(live_raw)
            self.assertEqual(e["span_size"], live_fp["span_size"])
            self.assertEqual(e["hdr_crc32"], f"0x{live_fp['hdr_crc32']:08X}")
            self.assertEqual(e["struct_crc32"], f"0x{live_fp['struct_crc32']:08X}")
            self.assertEqual(e["tile_crc32"], f"0x{live_fp['tile_crc32']:08X}")

        # 3. Verify 100% of all 69 SF2 manifest entries have matching source.sha256 and EVERY frame f000..f<N-1>.png on disk (f000 <= 4096 px)
        for e in man["sf2_entries"]:
            hd_sub = GAME_DIR / e["hd_dir"]
            stamp_path = hd_sub / "source.sha256"
            self.assertTrue(stamp_path.is_file(), f"Missing source.sha256 in {hd_sub}")
            self.assertEqual(
                stamp_path.read_text(encoding="utf-8").strip(),
                e["sf2_sha256"],
                f"source.sha256 mismatch for {e['hd_dir']}",
            )
            for fid in range(e["frame_count"]):
                fp = hd_sub / f"f{fid:03d}.png"
                self.assertTrue(fp.is_file(), f"Missing generated SF2 4x frame: {fp}")
            with Image.open(hd_sub / "f000.png") as im:
                self.assertLessEqual(im.width, build_hd_pack.MAX_TILE_DIM_4X)
                self.assertLessEqual(im.height, build_hd_pack.MAX_TILE_DIM_4X)

        # 4. Verify SHA-256 JPG deduplication bijection: identical SHA-256 => identical hd_dir; distinct => distinct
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

        # 5. Verify widest (MP0701: 4288x1008) & tallest (MB1309: 4096x2544) maps generated with <=2048 px tiles
        for fname, exp_w, exp_h, exp_cols, exp_rows in (
            ("mp0701.jpg", 4288, 1008, 9, 2),
            ("mb1309.jpg", 4096, 2544, 8, 5),
        ):
            hits = [j for j in man["jpg_entries"] if j["basename_lower"] == fname]
            self.assertGreaterEqual(len(hits), 1, f"Missing {fname} in manifest")
            h0 = hits[0]
            self.assertEqual((h0["width"], h0["height"]), (exp_w, exp_h))
            self.assertEqual((h0["tile_cols"], h0["tile_rows"]), (exp_cols, exp_rows))
            self.assertTrue(h0["generated"], f"Starter backdrop {fname} not generated")
            t0 = GAME_DIR / h0["hd_dir"] / "t_0_0.png"
            t_last = GAME_DIR / h0["hd_dir"] / f"t_{exp_cols - 1}_{exp_rows - 1}.png"
            self.assertTrue(t0.is_file() and t_last.is_file())
            with Image.open(t0) as im0, Image.open(t_last) as im_last:
                self.assertEqual(im0.size, (2048, 2048))
                self.assertLessEqual(im_last.width, 2048)
                self.assertLessEqual(im_last.height, 2048)


if __name__ == "__main__":
    unittest.main()
