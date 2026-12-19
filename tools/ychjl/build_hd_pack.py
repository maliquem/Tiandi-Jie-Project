"""Deterministic 4x HD 2D illustration pack generator exclusively for ychjl Bucket-B assets.

Strict Art Policy (0% exceptions):
  - Upscales 4x EXCLUSIVELY Bucket-B illustrated 2D art:
      * 70 Bucket-B .SF2 assets (57 Sys.dat portraits, 8 ItfDir.DAT, 5 MenusDir.DAT)
      *  8 Hybrid A+B illustrated plates (MEN0001, MEN4010..MEN4014, MEN9300, loose men4010.SF2; dual ZH + EN in hd/sf2_en/)
      * 355 Bucket-B Map/*.DAT *.JPG pre-rendered/painted 2D backdrops (SHA-256 deduplicated: 324 unique + 31 dedup; tiled at 512x512 1x -> <=2048x2048 4x
        so maps up to 4480x1968 [17920x7872 @ 4x] NEVER exceed D3D11's 16384 px texture limit)
  - STRICTLY FORBIDS all 7,838 Bucket-C pixel-art/sprite/tile/combat/BakDir.DAT/FlrDir.DAT/Map-*.SF2 assets
    via `classify_assets.assert_bucket_c_exclusions` before writing a single byte.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import os
import re
import struct
import time
import zlib
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Set, Tuple

import numpy as np
from PIL import Image, ImageFilter

from tools.ychjl import classify_assets, dat_codec, sf2_codec

DEFAULT_TILE_SIZE_1X = 512  # 512x512 @ 1x => 2048x2048 @ 4x (<< 16384 D3D11 limit)
MAX_TILE_DIM_4X = 4096
D3D11_MAX_TEXTURE_DIM = 16384

# Starter set of painted map backdrops: opening maps (incl. NewGame start mp0102b + wide maps >=856px)
# plus widest map in the game (mp1406: 4480x1968 -> 17920x7872 @ 4x).
STARTER_JPG_STEMS = frozenset({
    "mp0000", "mp0101",
    "mp0102", "mp0102a", "mp0102b", "mp0102c", "mp0102d", "mp0102e",
    "mp0103", "mp0104", "mp0104a", "mp0105", "mp0105a", "mp0106",
    "mp0107", "mp0107a", "mp0107b", "mp0107c", "mp0107d", "mp0107e",
    "mp0201a", "mp0202", "mp0211d", "mp1406",
})


def _safe_slug(text: str) -> str:
    s = re.sub(r"[^a-zA-Z0-9._-]+", "_", text.replace("\\", "/").strip("/"))
    return s.lower()


def _decompress_sf2_to_canonical_uncompressed(raw: bytes) -> bytes:
    """Return uncompressed SF2\\x05 bytes (comp flag zeroed at 0x0B) matching RPG.exe in-memory layout."""
    if not sf2_codec.is_sf2_bytes(raw):
        raise ValueError("Not a valid SF2\\x05 buffer")
    comp = raw[0x0B]
    if comp == sf2_codec.SF2_COMP_NONE:
        return raw
    if comp != sf2_codec.SF2_COMP_ZLIB:
        raise ValueError(f"Unsupported SF2 compression flag: 0x{comp:02X}")
    u1, u2 = struct.unpack_from("<II", raw, sf2_codec.SF2_HEADER_SIZE)
    if u1 != u2 or u1 < sf2_codec.SF2_HEADER_SIZE:
        raise ValueError(f"Invalid compressed SF2 size header: {u1}, {u2}")
    body = zlib.decompress(raw[sf2_codec.SF2_HEADER_SIZE + 8 :])
    hdr = bytearray(raw[: sf2_codec.SF2_HEADER_SIZE])
    hdr[0x0B] = 0x00
    return bytes(hdr) + body


def compute_sf2_fingerprint(raw: bytes) -> Dict[str, int]:
    """Compute canonical SF2\\x05 fingerprint matching C++ `ychjl::compute_sf2_fingerprint` bit-for-bit.

    Invariant to zlib compression (`0x6F` vs `0x00`) and RPG.exe's in-place RGB555 -> RGB565 conversion + `0x427C` marker.
    """
    buf = _decompress_sf2_to_canonical_uncompressed(raw)
    hdr_sz, tile_w, tile_h = struct.unpack_from("<HHH", buf, 0x05)
    if hdr_sz != sf2_codec.SF2_HEADER_SIZE or tile_w == 0 or tile_h == 0:
        raise ValueError("Invalid SF2 header dimensions")

    anim_cnt, anim_off, anim_sz = struct.unpack_from("<HII", buf, 0x14)
    frm_cnt, frm_off, frm_sz = struct.unpack_from("<HII", buf, 0x1E)
    tile_cnt, tile_off, tile_sz = struct.unpack_from("<HII", buf, 0x28)

    span = sf2_codec.SF2_HEADER_SIZE
    for cnt, off, sz in ((anim_cnt, anim_off, anim_sz), (frm_cnt, frm_off, frm_sz), (tile_cnt, tile_off, tile_sz)):
        if cnt > 0 or sz > 0:
            end = off + sz
            if end > len(buf):
                raise ValueError(f"SF2 section out of bounds: {off}+{sz} > {len(buf)}")
            if end > span:
                span = end

    # Header CRC32 with compression byte (0x0B) and runtime 565 marker (0x427C..0x427F) zeroed
    hdr_norm = bytearray(buf[: sf2_codec.SF2_HEADER_SIZE])
    hdr_norm[0x0B] = 0
    hdr_norm[0x427C:0x4280] = b"\x00\x00\x00\x00"
    hdr_crc = zlib.crc32(hdr_norm) & 0xFFFFFFFF

    # Anim + Frame structure CRC32
    s_crc = 0
    if anim_sz > 0:
        s_crc = zlib.crc32(buf[anim_off : anim_off + anim_sz], s_crc)
    if frm_sz > 0:
        s_crc = zlib.crc32(buf[frm_off : frm_off + frm_sz], s_crc)
    struct_crc = s_crc & 0xFFFFFFFF

    # Canonical RGB555 tile RLE stream CRC32
    t_crc = 0
    if tile_cnt > 0:
        for t in range(tile_cnt):
            t_off = struct.unpack_from("<I", buf, tile_off + t * 4)[0]
            pos = t_off
            stream = bytearray()
            for _ty in range(tile_h):
                tx = 0
                while tx < tile_w:
                    ctrl = buf[pos]
                    pos += 1
                    stream.append(ctrl)
                    cnt = (ctrl & 0x3F) + 1
                    tag = ctrl >> 6
                    if tag == 1:
                        pass
                    elif tag == 3:
                        px = struct.unpack_from("<H", buf, pos)[0] & 0x7FFF
                        pos += 2
                        stream.append(px & 0xFF)
                        stream.append(px >> 8)
                    else:
                        for _k in range(cnt):
                            px = struct.unpack_from("<H", buf, pos)[0] & 0x7FFF
                            pos += 2
                            stream.append(px & 0xFF)
                            stream.append(px >> 8)
                    tx += cnt
            t_crc = zlib.crc32(stream, t_crc)
    tile_crc = t_crc & 0xFFFFFFFF

    return {
        "span_size": int(span),
        "hdr_crc32": hdr_crc,
        "struct_crc32": struct_crc,
        "tile_crc32": tile_crc,
    }


def dilate_rgb_into_transparent(rgba: np.ndarray, passes: int = 4) -> np.ndarray:
    """Bleed opaque edge RGB outward into transparent pixels to prevent Lanczos dark halos."""
    rgb = rgba[:, :, :3].astype(np.float32).copy()
    valid = rgba[:, :, 3] >= 128
    if valid.all() or not valid.any():
        return np.clip(np.round(rgb), 0, 255).astype(np.uint8)

    h, w = valid.shape
    for _ in range(passes):
        if valid.all():
            break
        acc = np.zeros((h, w, 3), dtype=np.float32)
        cnt = np.zeros((h, w), dtype=np.float32)
        for dy, dx, wt in (
            (-1, 0, 1.0), (1, 0, 1.0), (0, -1, 1.0), (0, 1, 1.0),
            (-1, -1, 0.7), (-1, 1, 0.7), (1, -1, 0.7), (1, 1, 0.7),
        ):
            sy0, sy1 = max(0, -dy), min(h, h - dy)
            sx0, sx1 = max(0, -dx), min(w, w - dx)
            dy0, dy1 = max(0, dy), min(h, h + dy)
            dx0, dx1 = max(0, dx), min(w, w + dx)
            v_slice = valid[sy0:sy1, sx0:sx1]
            acc[dy0:dy1, dx0:dx1] += rgb[sy0:sy1, sx0:sx1] * (v_slice[:, :, None] * wt)
            cnt[dy0:dy1, dx0:dx1] += v_slice * wt

        fill = (~valid) & (cnt > 0.0)
        if not fill.any():
            break
        rgb[fill] = acc[fill] / cnt[fill, None]
        valid = valid | fill

    return np.clip(np.round(rgb), 0, 255).astype(np.uint8)


def _deband_rgb555_edge_preserving(rgb: np.ndarray, sigma_r: float = 11.5) -> np.ndarray:
    """Gentle 3x3 bilateral-like filter smoothing 1-step RGB555 banding while keeping ink lines sharp."""
    f = rgb.astype(np.float32)
    h, w, _ = f.shape
    if h < 3 or w < 3:
        return rgb.copy()
    inv_2sr2 = 1.0 / (2.0 * sigma_r * sigma_r)
    acc = f * 2.0
    wsum = np.full((h, w, 1), 2.0, dtype=np.float32)

    for dy, dx, sw in (
        (-1, 0, 1.0), (1, 0, 1.0), (0, -1, 1.0), (0, 1, 1.0),
        (-1, -1, 0.5), (-1, 1, 0.5), (1, -1, 0.5), (1, 1, 0.5),
    ):
        ys = np.clip(np.arange(h) + dy, 0, h - 1)
        xs = np.clip(np.arange(w) + dx, 0, w - 1)
        shifted = f[np.ix_(ys, xs)]
        diff = shifted - f
        dist2 = (diff * diff).sum(axis=2, keepdims=True) / 3.0
        wt = sw * np.exp(-dist2 * inv_2sr2)
        acc += shifted * wt
        wsum += wt

    return np.clip(np.round(acc / wsum), 0, 255).astype(np.uint8)


def upscale_illustration_4x(rgba: np.ndarray, deband: bool = True) -> np.ndarray:
    """Deterministic 4x 2D illustration upscale (edge-preserving deband + progressive 2x->2x Lanczos + unsharp)."""
    if rgba.ndim != 3 or rgba.shape[2] != 4:
        raise ValueError(f"Expected (H, W, 4) RGBA array, got {rgba.shape}")
    h, w = rgba.shape[:2]
    if h == 0 or w == 0:
        return np.zeros((h * 4, w * 4, 4), dtype=np.uint8)

    alpha = rgba[:, :, 3]
    if not (alpha >= 128).any():
        return np.zeros((h * 4, w * 4, 4), dtype=np.uint8)

    fully_opaque = bool((alpha >= 128).all())
    clean_rgb = rgba[:, :, :3].copy() if fully_opaque else dilate_rgb_into_transparent(rgba, passes=4)
    if deband:
        clean_rgb = _deband_rgb555_edge_preserving(clean_rgb, sigma_r=11.5)

    im = Image.fromarray(clean_rgb, mode="RGB")
    im2 = im.resize((w * 2, h * 2), Image.Resampling.LANCZOS)
    im2 = im2.filter(ImageFilter.UnsharpMask(radius=0.8, percent=30, threshold=3))
    im4 = im2.resize((w * 4, h * 4), Image.Resampling.LANCZOS)
    im4 = im4.filter(ImageFilter.UnsharpMask(radius=1.1, percent=42, threshold=4))
    rgb4 = np.array(im4, dtype=np.uint8)

    if fully_opaque:
        a4 = np.full((h * 4, w * 4), 255, dtype=np.uint8)
    else:
        bin_a = np.where(alpha >= 128, 255, 0).astype(np.uint8)
        a_im = Image.fromarray(bin_a, mode="L").resize((w * 4, h * 4), Image.Resampling.BICUBIC)
        a_arr = np.array(a_im, dtype=np.float32)
        a4 = np.clip(np.round(((a_arr - 96.0) / 64.0) * 255.0), 0, 255).astype(np.uint8)
        rgb4[a4 == 0] = 0

    return np.dstack((rgb4, a4))


def upscale_backdrop_tile_4x(
    full_img_rgb: Image.Image,
    tx: int,
    ty: int,
    tile_w_1x: int = DEFAULT_TILE_SIZE_1X,
    tile_h_1x: int = DEFAULT_TILE_SIZE_1X,
    pad_1x: int = 8,
) -> Image.Image:
    """Upscale one 1x backdrop tile to 4x with seamless overlap padding (prevents seams between adjacent tiles).

    Every emitted tile has dimensions <= tile_w_1x*4 x tile_h_1x*4 (<= 2048x2048 << 16384 D3D11 max).
    """
    w_full, h_full = full_img_rgb.size
    x0 = tx * tile_w_1x
    y0 = ty * tile_h_1x
    tw = min(tile_w_1x, w_full - x0)
    th = min(tile_h_1x, h_full - y0)
    if tw <= 0 or th <= 0:
        raise ValueError(f"Tile ({tx},{ty}) out of bounds for {w_full}x{h_full}")
    if tw * 4 > MAX_TILE_DIM_4X or th * 4 > MAX_TILE_DIM_4X:
        raise ValueError(f"Tile 4x size {tw*4}x{th*4} exceeds MAX_TILE_DIM_4X={MAX_TILE_DIM_4X}")

    # Crop with 1x overlap margin so Lanczos / UnsharpMask kernels are seamless across tile borders
    px0 = max(0, x0 - pad_1x)
    py0 = max(0, y0 - pad_1x)
    px1 = min(w_full, x0 + tw + pad_1x)
    py1 = min(h_full, y0 + th + pad_1x)
    crop = full_img_rgb.crop((px0, py0, px1, py1))
    cw, ch = crop.size

    im2 = crop.resize((cw * 2, ch * 2), Image.Resampling.LANCZOS)
    im2 = im2.filter(ImageFilter.UnsharpMask(radius=0.7, percent=25, threshold=4))
    im4 = im2.resize((cw * 4, ch * 4), Image.Resampling.LANCZOS)
    im4 = im4.filter(ImageFilter.UnsharpMask(radius=1.0, percent=38, threshold=5))

    ox = (x0 - px0) * 4
    oy = (y0 - py0) * 4
    return im4.crop((ox, oy, ox + tw * 4, oy + th * 4))


def generate_tiled_backdrop_4x(
    jpg_bytes: bytes,
    out_dir: Path,
    tile_w_1x: int = DEFAULT_TILE_SIZE_1X,
    tile_h_1x: int = DEFAULT_TILE_SIZE_1X,
) -> Dict[str, int]:
    """Generate tiled 4x PNGs (`t_<tx>_<ty>.png`) for one painted Map .JPG backdrop."""
    with Image.open(io.BytesIO(jpg_bytes)) as raw_im:
        if raw_im.format != "JPEG":
            raise ValueError(f"Expected JPEG backdrop, got {raw_im.format!r}")
        rgb = raw_im.convert("RGB")

    w1, h1 = rgb.size
    cols = math.ceil(w1 / tile_w_1x)
    rows = math.ceil(h1 / tile_h_1x)
    out_dir.mkdir(parents=True, exist_ok=True)

    tiles_written = 0
    max_tile_dim = 0
    for ty in range(rows):
        for tx in range(cols):
            tile_im = upscale_backdrop_tile_4x(rgb, tx, ty, tile_w_1x, tile_h_1x)
            max_tile_dim = max(max_tile_dim, tile_im.width, tile_im.height)
            if tile_im.width > D3D11_MAX_TEXTURE_DIM or tile_im.height > D3D11_MAX_TEXTURE_DIM:
                raise ValueError(f"Tile exceeds D3D11 16384 px limit: {tile_im.size}")
            tile_im.save(out_dir / f"t_{tx}_{ty}.png", format="PNG", compress_level=3)
            tiles_written += 1

    return {
        "width": w1,
        "height": h1,
        "tile_cols": cols,
        "tile_rows": rows,
        "tiles_written": tiles_written,
        "max_tile_dim_4x": max_tile_dim,
    }


def compute_jpg_thumb_rgb_hex(jpg_bytes: bytes) -> str:
    """Compute a 4x4 block-mean RGB signature (48 bytes -> 96 hex chars) matching C++ disambiguation."""
    with Image.open(io.BytesIO(jpg_bytes)) as raw_im:
        rgb = np.asarray(raw_im.convert("RGB"), dtype=np.uint64)
    h, w, _ = rgb.shape
    out = bytearray(48)
    idx = 0
    for gy in range(4):
        y0 = (gy * h) // 4
        y1 = max(y0 + 1, ((gy + 1) * h) // 4)
        for gx in range(4):
            x0 = (gx * w) // 4
            x1 = max(x0 + 1, ((gx + 1) * w) // 4)
            block = rgb[y0:y1, x0:x1]
            cnt = int((y1 - y0) * (x1 - x0))
            for ch in range(3):
                out[idx] = int(block[:, :, ch].sum()) // cnt
                idx += 1
    return out.hex()


def _sf2_hd_rel_dir(container: str, entry_path: str, lang: str = "zh") -> str:
    c_slug = "loose" if container == "<loose>" else _safe_slug(Path(container).stem)
    e_slug = _safe_slug(Path(entry_path).stem)
    prefix = "hd/sf2_en" if lang == "en" else "hd/sf2"
    return f"{prefix}/{c_slug}/{e_slug}"


def _jpg_hd_rel_dir(container: str, entry_path: str) -> str:
    c_slug = "loose" if container == "<loose>" else _safe_slug(Path(container).stem)
    e_slug = _safe_slug(Path(entry_path).stem)
    return f"hd/jpg/{c_slug}" if c_slug == e_slug else f"hd/jpg/{c_slug}__{e_slug}"


def _load_asset_payload(game_dir: Path, container: str, entry_path: str, dat_cache: Dict[str, Dict[str, bytes]]) -> bytes:
    if container == "<loose>":
        return (game_dir / entry_path).read_bytes()
    bucket = dat_cache.get(container)
    if bucket is None:
        arc = dat_codec.parse_dat_bytes((game_dir / container).read_bytes())
        bucket = {e.rel_path: e.payload for e in arc.iter_files()}
        dat_cache[container] = bucket
    return bucket[entry_path]


def _load_en_asset_payload(
    game_dir: Path,
    container: str,
    entry_path: str,
    en_dat_cache: Dict[str, Optional[Dict[str, bytes]]],
) -> Optional[bytes]:
    """Load localized EN counterpart from `<game_dir>/en/` if present (used for 7 Hybrid A+B SF2 assets)."""
    en_root = game_dir / "en"
    if not en_root.is_dir():
        return None
    if container == "<loose>":
        p = en_root / entry_path
        return p.read_bytes() if p.is_file() else None
    bucket = en_dat_cache.get(container)
    if container not in en_dat_cache:
        en_dat_path = en_root / container
        if en_dat_path.is_file():
            arc = dat_codec.parse_dat_bytes(en_dat_path.read_bytes())
            bucket = {e.rel_path.lower(): e.payload for e in arc.iter_files()}
        else:
            bucket = None
        en_dat_cache[container] = bucket
    if bucket is None:
        return None
    return bucket.get(entry_path.lower())


def _upscale_sf2_frames(
    raw: bytes,
    out_dir: Path,
    entry_label: str,
    skip_existing: bool = False,
) -> Tuple[int, int, int]:
    """Decode and upscale all frames of one SF2 buffer to 4x PNGs, deduplicating identical frames within the asset."""
    sf2 = sf2_codec.parse_sf2_bytes(raw)
    out_dir.mkdir(parents=True, exist_ok=True)
    frame_png_cache: Dict[bytes, bytes] = {}
    frames_written = 0
    unique_upscaled = 0
    for fid in range(sf2.frame_count):
        dst_png = out_dir / f"f{fid:03d}.png"
        if skip_existing and dst_png.exists():
            frames_written += 1
            continue
        # Decode FULL tile grid (crop_to_pixel_dims=False) so dimensions match RPG.exe draw & C++ decode_sf2_frame_1x 1:1
        im1x = sf2_codec.decode_sf2_frame_rgba(sf2, fid, crop_to_pixel_dims=False)
        arr1x = np.asarray(im1x, dtype=np.uint8)
        sig = hashlib.md5(arr1x.tobytes()).digest()
        cached = frame_png_cache.get(sig)
        if cached is None:
            hd4 = upscale_illustration_4x(arr1x, deband=True)
            if hd4.shape[1] > MAX_TILE_DIM_4X or hd4.shape[0] > MAX_TILE_DIM_4X:
                raise ValueError(f"SF2 4x frame exceeds {MAX_TILE_DIM_4X} px: {entry_label} f{fid}")
            Image.fromarray(hd4, mode="RGBA").save(dst_png, format="PNG", compress_level=4)
            frame_png_cache[sig] = dst_png.read_bytes()
            unique_upscaled += 1
        else:
            dst_png.write_bytes(cached)
        frames_written += 1
    return sf2.frame_count, frames_written, unique_upscaled


def build_ychjl_hd_pack(
    game_dir: Path,
    out_hd_dir: Optional[Path] = None,
    jpg_mode: str = "starter",
    jpg_stems: Optional[Iterable[str]] = None,
    tile_size_1x: int = DEFAULT_TILE_SIZE_1X,
    skip_existing: bool = False,
) -> Dict:
    """Build ychjl Bucket-B 4x HD texture pack + deterministic `bucket_b_manifest.json`.

    Always scans the entire game directory and enforces `assert_bucket_c_exclusions` BEFORE writing any file.
    """
    t0 = time.perf_counter()
    if tile_size_1x < 64 or tile_size_1x * 4 > MAX_TILE_DIM_4X:
        raise ValueError(f"tile_size_1x={tile_size_1x} out of safe range [64, {MAX_TILE_DIM_4X // 4}]")
    root = game_dir.resolve()
    hd_root = (out_hd_dir or (root / "hd")).resolve()
    hd_root.mkdir(parents=True, exist_ok=True)

    # Full scan + mandatory Bucket-C invariant check BEFORE writing 1 single file!
    scan = classify_assets.scan_game_assets(root)

    # Collect strictly upscale_4x=True items (71 Bucket-B SF2 + 7 Hybrid A+B SF2 + 355 Bucket-B JPG)
    all_candidates = [
        classify_assets.AssetClassification(**d)
        for d in (scan["bucket_b_entries"] + [e for e in scan["bucket_a_entries"] if e["upscale_4x"]])
    ]
    classify_assets.assert_bucket_c_exclusions(all_candidates)

    sf2_items = [it for it in all_candidates if it.ext.lower() == ".sf2"]
    jpg_items = [it for it in all_candidates if it.ext.lower() == ".jpg"]

    # Extra explicit guard: refuse any forbidden DAT or map SF2 even if scan were patched
    for it in sf2_items + jpg_items:
        c_name = Path(it.container).name.lower() if it.container != "<loose>" else ""
        if c_name in classify_assets.FORBIDDEN_BUCKET_C_DATS:
            raise ValueError(f"Refusing forbidden Bucket-C container: {it.container}:{it.entry_path}")
        if it.ext.lower() == ".sf2" and ("/map/" in f"/{it.container.lower()}" or "/map/" in f"/{it.entry_path.lower()}"):
            raise ValueError(f"Refusing forbidden Bucket-C map SF2: {it.container}:{it.entry_path}")
        if not it.upscale_4x or it.bucket == "C":
            raise ValueError(f"Refusing non-upscale Bucket-C item: {it.container}:{it.entry_path}")

    dat_cache: Dict[str, Dict[str, bytes]] = {}
    en_dat_cache: Dict[str, Optional[Dict[str, bytes]]] = {}
    sf2_manifest_entries: List[Dict] = []
    sf2_frames_written = 0
    sf2_unique_upscaled = 0
    sf2_en_hybrid_count = 0
    en_sf2_sha_to_hd_dir: Dict[str, str] = {}

    for it in sf2_items:
        raw = _load_asset_payload(root, it.container, it.entry_path, dat_cache)
        fp = compute_sf2_fingerprint(raw)
        rel_hd_dir = _sf2_hd_rel_dir(it.container, it.entry_path, lang="zh")
        out_dir = hd_root / Path(rel_hd_dir).relative_to("hd")
        frame_count, fw, uu = _upscale_sf2_frames(raw, out_dir, it.entry_path, skip_existing=skip_existing)
        sf2_frames_written += fw
        sf2_unique_upscaled += uu

        sf2_manifest_entries.append({
            "container": it.container,
            "entry_path": it.entry_path,
            "bucket": it.bucket,
            "upscale_4x": True,
            "lang": "zh",
            "hd_dir": rel_hd_dir,
            "fallback_hd_dir": "",
            "span_size": fp["span_size"],
            "hdr_crc32": f"0x{fp['hdr_crc32']:08X}",
            "struct_crc32": f"0x{fp['struct_crc32']:08X}",
            "tile_crc32": f"0x{fp['tile_crc32']:08X}",
            "frame_count": frame_count,
            "width": it.width,
            "height": it.height,
        })

        # Dual ZH+EN support for the 7 Hybrid A+B SF2 assets (MEN9300 title + MEN4010..4014 + loose men4010.SF2):
        # upscale localized EN counterpart from `<game_dir>/en/` so language=en + hd_2d=1 renders 4x HD English!
        if it.localize_zh_en:
            en_raw = _load_en_asset_payload(root, it.container, it.entry_path, en_dat_cache)
            if en_raw is not None and sf2_codec.is_sf2_bytes(en_raw):
                en_fp = compute_sf2_fingerprint(en_raw)
                if en_fp != fp:
                    en_sha = hashlib.sha256(en_raw).hexdigest()
                    shared_en_dir = en_sf2_sha_to_hd_dir.get(en_sha)
                    if shared_en_dir is not None:
                        en_rel_hd_dir = shared_en_dir
                        en_sf2_parsed = sf2_codec.parse_sf2_bytes(en_raw)
                        en_frame_count = en_sf2_parsed.frame_count
                    else:
                        en_rel_hd_dir = _sf2_hd_rel_dir(it.container, it.entry_path, lang="en")
                        en_out_dir = hd_root / Path(en_rel_hd_dir).relative_to("hd")
                        en_frame_count, en_fw, en_uu = _upscale_sf2_frames(
                            en_raw, en_out_dir, f"en:{it.entry_path}", skip_existing=skip_existing
                        )
                        sf2_frames_written += en_fw
                        sf2_unique_upscaled += en_uu
                        en_sf2_sha_to_hd_dir[en_sha] = en_rel_hd_dir

                    sf2_manifest_entries.append({
                        "container": it.container,
                        "entry_path": it.entry_path,
                        "bucket": it.bucket,
                        "upscale_4x": True,
                        "lang": "en",
                        "hd_dir": en_rel_hd_dir,
                        "fallback_hd_dir": rel_hd_dir,
                        "span_size": en_fp["span_size"],
                        "hdr_crc32": f"0x{en_fp['hdr_crc32']:08X}",
                        "struct_crc32": f"0x{en_fp['struct_crc32']:08X}",
                        "tile_crc32": f"0x{en_fp['tile_crc32']:08X}",
                        "frame_count": en_frame_count,
                        "width": it.width,
                        "height": it.height,
                    })
                    sf2_en_hybrid_count += 1

    # Process Bucket-B painted Map .JPG backdrops (all 355 registered in manifest; SHA-256 deduplicated on disk)
    wanted_jpg_stems: Optional[Set[str]] = None
    if jpg_mode == "starter":
        wanted_jpg_stems = set(STARTER_JPG_STEMS)
        if jpg_stems is not None:
            wanted_jpg_stems.update(s.lower() for s in jpg_stems)
    elif jpg_mode == "none":
        wanted_jpg_stems = set()
    elif jpg_mode == "all":
        wanted_jpg_stems = None
    else:
        raise ValueError(f"Invalid jpg_mode: {jpg_mode!r} (expected starter|all|none)")

    jpg_manifest_entries: List[Dict] = []
    jpg_generated_count = 0
    jpg_tiles_written = 0
    max_jpg_tile_dim = 0
    seen_unique_jpg_dirs: Set[str] = set()
    jpg_sha_to_hd_dir: Dict[str, str] = {}
    jpg_sha_generated: Dict[str, bool] = {}
    jpg_sha_entry_indices: Dict[str, List[int]] = {}
    jpg_dedup_count = 0

    for it in jpg_items:
        raw = _load_asset_payload(root, it.container, it.entry_path, dat_cache)
        jpg_crc = zlib.crc32(raw) & 0xFFFFFFFF
        jpg_sha256 = hashlib.sha256(raw).hexdigest()
        thumb_rgb = compute_jpg_thumb_rgb_hex(raw)
        stem_low = Path(it.entry_path).stem.lower()
        c_stem_low = "loose" if it.container == "<loose>" else Path(it.container).stem.lower()
        base_low = Path(it.entry_path).name.lower()

        if jpg_sha256 in jpg_sha_to_hd_dir:
            rel_hd_dir = jpg_sha_to_hd_dir[jpg_sha256]
            jpg_dedup_count += 1
        else:
            rel_hd_dir = _jpg_hd_rel_dir(it.container, it.entry_path)
            if rel_hd_dir in seen_unique_jpg_dirs:
                raise ValueError(f"Colliding JPG hd_dir {rel_hd_dir!r} for {it.container}:{it.entry_path}")
            seen_unique_jpg_dirs.add(rel_hd_dir)
            jpg_sha_to_hd_dir[jpg_sha256] = rel_hd_dir
            jpg_sha_generated[jpg_sha256] = False
            jpg_sha_entry_indices[jpg_sha256] = []

        cols = math.ceil(it.width / tile_size_1x)
        rows = math.ceil(it.height / tile_size_1x)

        should_gen = (
            (wanted_jpg_stems is None)
            or (stem_low in wanted_jpg_stems)
            or (c_stem_low in wanted_jpg_stems)
        )
        generated = jpg_sha_generated[jpg_sha256]
        if should_gen and not generated:
            out_dir = hd_root / Path(rel_hd_dir).relative_to("hd")
            all_exist = (
                skip_existing
                and out_dir.is_dir()
                and all((out_dir / f"t_{tx}_{ty}.png").is_file() for ty in range(rows) for tx in range(cols))
            )
            if all_exist:
                jpg_generated_count += 1
                jpg_tiles_written += cols * rows
                max_jpg_tile_dim = max(max_jpg_tile_dim, min(it.width, tile_size_1x) * 4, min(it.height, tile_size_1x) * 4)
            else:
                info = generate_tiled_backdrop_4x(raw, out_dir, tile_size_1x, tile_size_1x)
                jpg_generated_count += 1
                jpg_tiles_written += info["tiles_written"]
                max_jpg_tile_dim = max(max_jpg_tile_dim, info["max_tile_dim_4x"])
            generated = True
            jpg_sha_generated[jpg_sha256] = True
            for prev_idx in jpg_sha_entry_indices[jpg_sha256]:
                jpg_manifest_entries[prev_idx]["generated"] = True

        entry_idx = len(jpg_manifest_entries)
        jpg_sha_entry_indices[jpg_sha256].append(entry_idx)
        jpg_manifest_entries.append({
            "container": it.container,
            "entry_path": it.entry_path,
            "basename_lower": base_low,
            "bucket": "B",
            "upscale_4x": True,
            "hd_dir": rel_hd_dir,
            "jpg_crc32": f"0x{jpg_crc:08X}",
            "jpg_sha256": jpg_sha256,
            "thumb_rgb": thumb_rgb,
            "width": it.width,
            "height": it.height,
            "tile_w_1x": tile_size_1x,
            "tile_h_1x": tile_size_1x,
            "tile_cols": cols,
            "tile_rows": rows,
            "generated": generated,
        })

    manifest = {
        "version": 1,
        "game": "ychjl",
        "scale": 4,
        "tile_size_1x": tile_size_1x,
        "max_tile_dim_4x": MAX_TILE_DIM_4X,
        "d3d11_max_texture_dim": D3D11_MAX_TEXTURE_DIM,
        "bucket_b_sf2_count": sum(1 for it in sf2_items if it.bucket == "B"),
        "hybrid_ab_sf2_count": sum(1 for it in sf2_items if it.bucket == "A"),
        "hybrid_ab_en_sf2_count": sf2_en_hybrid_count,
        "bucket_b_jpg_count": len(jpg_manifest_entries),
        "jpg_unique_sha256_count": len(jpg_sha_to_hd_dir),
        "jpg_deduplicated_count": jpg_dedup_count,
        "bucket_c_excluded_count": scan["bucket_counts"]["C"],
        "sf2_entries": sf2_manifest_entries,
        "jpg_entries": jpg_manifest_entries,
    }
    manifest_path = hd_root / "bucket_b_manifest.json"
    tmp_path = manifest_path.with_suffix(".json.tmp")
    try:
        tmp_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp_path, manifest_path)
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise

    elapsed = time.perf_counter() - t0
    return {
        "manifest_path": str(manifest_path),
        "sf2_assets": len(sf2_manifest_entries),
        "bucket_b_sf2": manifest["bucket_b_sf2_count"],
        "hybrid_ab_sf2": manifest["hybrid_ab_sf2_count"],
        "hybrid_ab_en_sf2": sf2_en_hybrid_count,
        "sf2_frames_written": sf2_frames_written,
        "sf2_unique_upscaled": sf2_unique_upscaled,
        "jpg_registered": len(jpg_manifest_entries),
        "jpg_unique_sha256": len(jpg_sha_to_hd_dir),
        "jpg_deduplicated": jpg_dedup_count,
        "jpg_generated": jpg_generated_count,
        "jpg_tiles_written": jpg_tiles_written,
        "max_jpg_tile_dim_4x": max_jpg_tile_dim,
        "bucket_c_excluded": scan["bucket_counts"]["C"],
        "elapsed_sec": round(elapsed, 2),
    }


def main() -> None:
    ap = argparse.ArgumentParser(description="Build 4x HD 2D illustration pack exclusively for ychjl Bucket-B assets.")
    ap.add_argument("game_dir", type=Path, help="Path to extracted work/ychjl/game directory")
    ap.add_argument("--out", type=Path, default=None, help="Output hd directory (default: <game_dir>/hd)")
    ap.add_argument("--jpg-mode", choices=("starter", "all", "none"), default="starter",
                    help="Which Bucket-B map JPG backdrops to upscale into 4x tiles (all 355 are always registered)")
    ap.add_argument("--tile-size", type=int, default=DEFAULT_TILE_SIZE_1X,
                    help="1x tile size for tiled JPG backdrops (default 512 -> 2048px @ 4x << 16384 D3D11 limit)")
    ap.add_argument("--skip-existing", action="store_true", help="Skip SF2 frames whose PNG already exists")
    args = ap.parse_args()

    res = build_ychjl_hd_pack(
        args.game_dir,
        out_hd_dir=args.out,
        jpg_mode=args.jpg_mode,
        tile_size_1x=args.tile_size,
        skip_existing=args.skip_existing,
    )
    print(json.dumps(res, indent=2))


if __name__ == "__main__":
    main()
