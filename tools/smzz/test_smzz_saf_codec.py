"""Unit and integration tests for the lossless smzz SAF\\x05 codec."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from tools.smzz.localize_saf import (
    TANM_TITLES,
    _draw_pixel_text,
    _load_serif_font,
    _render_numeral_strip,
    localize_all_bucket_a,
)
from tools.smzz.saf_codec import (
    SAF_HEADER_SIZE,
    SAF_TILE_H,
    SAF_TILE_W,
    SafArchive,
    SafFormatError,
    SafFrame,
    SafLayer,
    SafPicture,
    SafSound,
    _LUT_5_TO_8,
    _LUT_8_TO_5,
    composite_frame_rgba,
    decode_picture_rgba,
    decode_tile_rle,
    encode_tile_rle,
    pack_saf_bytes,
    pack_saf_from_dir,
    parse_saf_bytes,
    rebuild_pictures_from_rgba,
    unpack_saf_to_dir,
    verify_saf_roundtrip_bytes,
)

REPO_ROOT = Path(__file__).resolve().parents[2]
GAME_DIR = REPO_ROOT / "work" / "smzz" / "game"


class TestSafCodecUnit(unittest.TestCase):
    def test_rgb555_lut_bijection(self) -> None:
        for c5 in range(32):
            c8 = int(_LUT_5_TO_8[c5])
            self.assertEqual(int(_LUT_8_TO_5[c8]), c5)

    def test_tile_rle_roundtrip_mixed_runs(self) -> None:
        # Construct a 30x24 tile mixing transparent skips, repeat runs, and literal runs.
        tile = np.zeros((SAF_TILE_H, SAF_TILE_W, 4), dtype=np.uint8)
        for y in range(SAF_TILE_H):
            if y % 3 == 0:
                # Fully transparent scanline
                continue
            if y % 3 == 1:
                # 5 transparent, 12 solid repeat, 13 varying literals
                tile[y, 5:17] = [int(_LUT_5_TO_8[28]), int(_LUT_5_TO_8[14]), int(_LUT_5_TO_8[7]), 255]
                for x in range(17, SAF_TILE_W):
                    c = x % 32
                    tile[y, x] = [int(_LUT_5_TO_8[c]), int(_LUT_5_TO_8[31 - c]), int(_LUT_5_TO_8[(c * 3) % 32]), 255]
            else:
                # Alternating opaque/transparent pixels + end repeat
                for x in range(0, 20, 2):
                    tile[y, x] = [int(_LUT_5_TO_8[31]), int(_LUT_5_TO_8[0]), int(_LUT_5_TO_8[15]), 255]
                tile[y, 20:30] = [int(_LUT_5_TO_8[5]), int(_LUT_5_TO_8[20]), int(_LUT_5_TO_8[31]), 255]

        rle = encode_tile_rle(tile)
        decoded, end = decode_tile_rle(rle, 0)
        self.assertEqual(end, len(rle))
        self.assertTrue(np.array_equal(tile, decoded))

    def test_synthetic_archive_pack_unpack_roundtrip(self) -> None:
        pic0 = np.zeros((SAF_TILE_H * 2, SAF_TILE_W * 2, 4), dtype=np.uint8)
        pic0[4:40, 6:54] = [int(_LUT_5_TO_8[25]), int(_LUT_5_TO_8[12]), int(_LUT_5_TO_8[3]), 255]
        pic0[10:20, 12:30] = [0, 0, 0, 0]

        arch = SafArchive(
            version=2,
            header_size=SAF_HEADER_SIZE,
            tile_w=SAF_TILE_W,
            tile_h=SAF_TILE_H,
            reserved0=0,
            reserved_tail=bytes(range(SAF_HEADER_SIZE - 0x34)),
            frames=[
                SafFrame(
                    header_raw=b"\xff\xff\x01\x00\x00\x00\x00\x00",
                    layers=[SafLayer(pic_idx=0, offset_x=-15, offset_y=8, blend_mode=0, param1=0, param2=0, param3=0)],
                )
            ],
            pictures=[SafPicture(cols=2, rows=2, tile_indices=[])],
            tiles_rle=[],
            sounds=[SafSound(header_raw=b"\x01\x08\x22\x56\x04\x00\x00\x00", payload=b"\x80\x81\x7f\x80")],
        )
        rebuilt = rebuild_pictures_from_rgba(arch, [pic0], deduplicate_tiles=True)
        raw = pack_saf_bytes(rebuilt)
        ok, msg = verify_saf_roundtrip_bytes(raw)
        self.assertTrue(ok, msg)

        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            src = tdir / "sample.saf"
            src.write_bytes(raw)
            unpacked = tdir / "unpacked"
            unpack_saf_to_dir(src, unpacked, include_frames=True)
            self.assertTrue((unpacked / "manifest.json").exists())
            self.assertTrue((unpacked / "pic_000.png").exists())
            self.assertTrue((unpacked / "frames" / "frame_000.png").exists())
            self.assertTrue((unpacked / "sounds" / "snd_000.bin").exists())

            repacked = tdir / "repacked.saf"
            pack_saf_from_dir(unpacked, repacked)
            arch2 = parse_saf_bytes(repacked.read_bytes())
            self.assertEqual(arch2.reserved_tail, arch.reserved_tail)
            self.assertEqual(arch2.frames[0].layers[0].offset_x, -15)
            self.assertEqual(arch2.frames[0].layers[0].offset_y, 8)
            self.assertEqual(arch2.sounds[0].payload, b"\x80\x81\x7f\x80")
            self.assertTrue(np.array_equal(pic0, decode_picture_rgba(arch2, 0)))

            comp = composite_frame_rgba(arch2, 0)
            self.assertIsNotNone(comp)
            arr, origin = comp
            self.assertEqual(origin, (-15, 8))
            self.assertTrue(np.array_equal(pic0, arr))

    def test_rejects_non_saf5_magic(self) -> None:
        with self.assertRaises(SafFormatError):
            parse_saf_bytes(b"SAP\x05" + b"\x00" * 200)

    def test_rejects_truncated_chunks_and_oob_tile_index(self) -> None:
        # Build a valid minimal archive, then corrupt chunk table & tile index
        pic0 = np.zeros((SAF_TILE_H, SAF_TILE_W, 4), dtype=np.uint8)
        arch = SafArchive(
            version=2,
            header_size=SAF_HEADER_SIZE,
            tile_w=SAF_TILE_W,
            tile_h=SAF_TILE_H,
            reserved0=0,
            reserved_tail=b"\x00" * (SAF_HEADER_SIZE - 0x34),
            frames=[],
            pictures=[SafPicture(cols=1, rows=1, tile_indices=[])],
            tiles_rle=[],
            sounds=[SafSound(header_raw=b"\x01\x08\x22\x56\x04\x00\x00\x00", payload=b"\x01\x02\x03\x04")],
        )
        raw = bytearray(pack_saf_bytes(rebuild_pictures_from_rgba(arch, [pic0])))
        # Truncate sound payload by 2 bytes -> must raise SafFormatError
        with self.assertRaises(SafFormatError):
            parse_saf_bytes(bytes(raw[:-2]))
        # Corrupt picture tile index to -1 -> must raise SafFormatError
        corrupt_tidx = bytearray(raw)
        # o2 is at header offset 0x18 (u32); pic record starts at o2 + 4; tile_idx is at +4
        import struct
        o2 = struct.unpack_from("<I", corrupt_tidx, 0x18)[0]
        p0_off = struct.unpack_from("<I", corrupt_tidx, o2)[0]
        struct.pack_into("<h", corrupt_tidx, p0_off + 4, -1)
        with self.assertRaises(SafFormatError):
            parse_saf_bytes(bytes(corrupt_tidx))

    def test_pack_saf_from_dir_rejects_path_traversal(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            (tdir / "manifest.json").write_text(
                '{"version":2,"header_size":116,"tile_w":30,"tile_h":24,"reserved0":0,'
                '"reserved_tail_hex":"' + ("00" * 64) + '","frames":[],'
                '"pictures":[{"cols":1,"rows":1,"file":"../escape.png"}],"sounds":[]}',
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                pack_saf_from_dir(tdir, tdir / "out.saf")

    def test_localize_guards_and_pixel_font_integrity(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with self.assertRaises(ValueError):
                localize_all_bucket_a(root, root)
            with self.assertRaises(ValueError):
                localize_all_bucket_a(root, root / "Misc")

        # Verify _FONT_5X7 'I' renders symmetric 3px-wide top/bottom serifs without clipping
        canvas = np.zeros((16, 16, 4), dtype=np.uint8)
        _draw_pixel_text(canvas, "I", 8, 8, compact=False)
        ys, xs = np.where(canvas[:, :, 3] >= 128)
        self.assertEqual(int(xs.max() - xs.min() + 1), 3)
        self.assertEqual(int(ys.max() - ys.min() + 1), 7)

        # Verify 'GODS & DEMONS' at 10pt fits strictly inside Title.saf's 108px seal gap (x=106..214)
        from PIL import ImageDraw
        bb = ImageDraw.Draw(Image.new("RGBA", (320, 200))).textbbox((0, 0), "GODS & DEMONS", font=_load_serif_font(10, bold=True))
        self.assertLessEqual(bb[2] - bb[0] + 2, 100)

    def test_numeral_strip_preserves_prefix_and_suffix_cells(self) -> None:
        strip = np.zeros((24, 120, 4), dtype=np.uint8)
        strip[2:6, 2:6] = [255, 74, 8, 255]  # '+' marker in cell 0
        strip[3:5, 9:15] = [255, 74, 8, 255]  # '-' marker in cell 1
        out = _render_numeral_strip(strip, digit_cell_start=2, fill_rgb=(255, 74, 8), outline_rgb=(8, 8, 8))
        # Prefix cells 0..1 preserved verbatim; cells 2..11 populated with Arabic digits 0..9
        self.assertTrue(np.array_equal(strip[:, :16], out[:, :16]))
        for cell in range(2, 12):
            self.assertGreater(int((out[:8, cell * 8 : (cell + 1) * 8, 3] >= 128).sum()), 10)
        self.assertEqual(len(TANM_TITLES), 36)


@unittest.skipUnless(GAME_DIR.exists(), "Local work/smzz/game/ extraction not present")
class TestSafCodecRealGameAssets(unittest.TestCase):
    def test_representative_assets_roundtrip_lossless(self) -> None:
        samples = [
            "Misc/Title.saf",
            "Misc/CAMP_MEN.SAF",
            "Misc/Cha_tur.saf",
            "Misc/ITEM_MEN.SAF",
            "Misc/MSG_BOX.SAF",
            "Misc/Cursor.saf",
            "Shop/SHOP00.SAF",
            "Camp/Image/CAMP00.SAF",
            "Face/MAN_FACE.SAF",
            "Face/FACE02.SAF",
            "Stage/Stage00/FLOOR_00.SAF",
            "Rpg/RPGMAN.SAF",
        ]
        tested = 0
        for rel in samples:
            p = GAME_DIR / rel
            if not p.exists():
                # Case-insensitive fallback
                matches = [x for x in p.parent.glob("*") if x.name.lower() == p.name.lower()] if p.parent.exists() else []
                self.assertTrue(matches, f"Expected sample asset not found: {rel}")
                p = matches[0]
            ok, msg = verify_saf_roundtrip_bytes(p.read_bytes())
            self.assertTrue(ok, f"{rel} failed roundtrip: {msg}")
            tested += 1
        self.assertEqual(tested, len(samples))

    def test_unpack_pack_title_saf_disk_roundtrip(self) -> None:
        title = GAME_DIR / "Misc" / "Title.saf"
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            unpack_saf_to_dir(title, tdir / "u")
            out_saf = tdir / "Title_out.saf"
            pack_saf_from_dir(tdir / "u", out_saf)
            arch1 = parse_saf_bytes(title.read_bytes())
            arch2 = parse_saf_bytes(out_saf.read_bytes())
            self.assertEqual(len(arch1.pictures), len(arch2.pictures))
            for i in range(len(arch1.pictures)):
                self.assertTrue(np.array_equal(decode_picture_rgba(arch1, i), decode_picture_rgba(arch2, i)))

    def test_localized_en_bucket_a_saf_files_valid(self) -> None:
        en_dir = GAME_DIR / "en"
        if not en_dir.exists():
            self.skipTest("work/smzz/game/en/ not populated")
        en_safs = sorted(en_dir.rglob("*.[sS][aA][fF]"))
        self.assertEqual(len(en_safs), 51, f"Expected 51 Bucket-A .SAF files in en/, found {len(en_safs)}")
        for p in en_safs:
            arch = parse_saf_bytes(p.read_bytes())
            self.assertGreater(len(arch.pictures), 0, f"Empty pictures in {p.name}")
            # Decode first picture to verify valid RLE RGB555
            arr = decode_picture_rgba(arch, 0)
            self.assertEqual(arr.shape[2], 4)


if __name__ == "__main__":
    unittest.main()
