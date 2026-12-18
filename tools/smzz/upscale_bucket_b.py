"""Deterministic 4x 2D illustration upscaler exclusively for the 92 smzz Bucket-B .SAF archives.

Strict Upscale Policy (docs/smzz_textures.md §2 & §4):
  - Applies 4x edge-directed super-resolution EXCLUSIVELY to the exact 92 Bucket-B illustrated 2D .SAF files:
      * 50 Face/       (48 FACE*.SAF + FASE07.SAF + Man_Face.saf)
      * 32 Camp/Image/ (camp01..27, camp29..33; excludes Camp00.saf and Camp28.SAF shadows)
      *  7 Shop/       (Shop00, shop01, Shop03, Shop04, Shop05, shop09, Shop11; excludes 5 NPC sprites)
      *  1 Misc/       (MAP_VIE.SAF)
      *  2 Misc/ A+B   (Title.saf, GAMEOVER.SAF — both zh -> hd/Misc/ and en -> en/hd/Misc/)
  - NEVER touches any of the 1,315 Bucket-C pixel-art/sprite/tile/UI-chrome .SAF files or 254 map files.
"""

from __future__ import annotations

import hashlib
import json
import os
import struct
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

from .localize_saf import _draw_styled_text, _inpaint_harmonic, _load_serif_font
from .saf_codec import SAF_HEADER_SIZE, SAF_MAGIC, SafArchive, decode_picture_rgba, parse_saf_bytes

# Exact lowercase relative-path exclusions / inclusions defining the 92 Bucket-B files.
_CAMP_BUCKET_C_EXCLUDED = frozenset({"camp00.saf", "camp28.saf"})
_SHOP_BUCKET_B_INCLUDED = frozenset({
    "shop00.saf",
    "shop01.saf",
    "shop03.saf",
    "shop04.saf",
    "shop05.saf",
    "shop09.saf",
    "shop11.saf",
})
_MISC_BUCKET_B_INCLUDED = frozenset({"map_vie.saf", "title.saf", "gameover.saf"})
_MISC_BUCKET_AB_DUAL_LANG = frozenset({"misc/title.saf", "misc/gameover.saf"})

EXPECTED_BUCKET_B_COUNT = 92


def is_bucket_b_relpath(rel_posix: str) -> bool:
    """Return True iff a game-relative POSIX path belongs to the exact 92-file Bucket-B whitelist."""
    norm = rel_posix.replace("\\", "/").strip("/")
    low = norm.lower()
    if not low.endswith(".saf"):
        return False
    parts = low.split("/")
    if len(parts) == 2 and parts[0] == "face":
        return True
    if len(parts) == 3 and parts[0] == "camp" and parts[1] == "image":
        return parts[2] not in _CAMP_BUCKET_C_EXCLUDED
    if len(parts) == 2 and parts[0] == "shop":
        return parts[1] in _SHOP_BUCKET_B_INCLUDED
    if len(parts) == 2 and parts[0] == "misc":
        return parts[1] in _MISC_BUCKET_B_INCLUDED
    return False


def discover_bucket_b_files(game_dir: Path, strict_count: bool = True) -> List[Path]:
    """Discover the exact 92 Bucket-B .SAF files under `game_dir` (excluding overlay folders)."""
    root = game_dir.resolve()
    found: List[Path] = []
    for sub in ("Face", "Camp/Image", "Shop", "Misc"):
        d = root / sub
        if not d.exists():
            continue
        for p in sorted(d.glob("*.[sS][aA][fF]")):
            rel = p.relative_to(root).as_posix()
            if is_bucket_b_relpath(rel):
                found.append(p)
    found.sort(key=lambda p: p.relative_to(root).as_posix().lower())
    if strict_count and len(found) != EXPECTED_BUCKET_B_COUNT:
        raise ValueError(
            f"Bucket-B whitelist mismatch in {root}: expected {EXPECTED_BUCKET_B_COUNT} files, found {len(found)}"
        )
    return found


def compute_saf_fingerprint(raw: bytes) -> Dict[str, int]:
    """Compute a deterministic CRC32 fingerprint matching runtime CSaf::Init (C++)."""
    if len(raw) < SAF_HEADER_SIZE or raw[:4] != SAF_MAGIC:
        raise ValueError("Not a valid SAF\\x05 buffer for fingerprinting")
    hdr_sz = struct.unpack_from("<H", raw, 5)[0]
    span = int(hdr_sz)
    for off_pos in (0x0C, 0x16, 0x20, 0x2A):
        cnt, off, sz = struct.unpack_from("<HII", raw, off_pos)
        if cnt > 0 and sz > 0:
            end = off + sz
            if end > span:
                span = end
    span = min(span, len(raw))
    hdr_crc = zlib.crc32(raw[:SAF_HEADER_SIZE]) & 0xFFFFFFFF
    full_crc = zlib.crc32(raw[:span]) & 0xFFFFFFFF
    return {
        "span_size": span,
        "hdr_crc32": hdr_crc,
        "full_crc32": full_crc,
    }


def dilate_rgb_into_transparent(rgba: np.ndarray, passes: int = 4) -> np.ndarray:
    """Bleed opaque edge RGB colors outward into transparent pixels to prevent Lanczos black/magenta halos."""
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
        # 8-neighbor shift accumulation (axis-aligned weight 1.0, diagonal 0.7)
        for dy, dx, wt in (
            (-1, 0, 1.0),
            (1, 0, 1.0),
            (0, -1, 1.0),
            (0, 1, 1.0),
            (-1, -1, 0.7),
            (-1, 1, 0.7),
            (1, -1, 0.7),
            (1, 1, 0.7),
        ):
            sy0 = max(0, -dy)
            sy1 = min(h, h - dy)
            sx0 = max(0, -dx)
            sx1 = min(w, w - dx)
            dy0 = max(0, dy)
            dy1 = min(h, h + dy)
            dx0 = max(0, dx)
            dx1 = min(w, w + dx)
            v_slice = valid[sy0:sy1, sx0:sx1]
            acc[dy0:dy1, dx0:dx1] += rgb[sy0:sy1, sx0:sx1] * (v_slice[:, :, None] * wt)
            cnt[dy0:dy1, dx0:dx1] += v_slice * wt

        fill = (~valid) & (cnt > 0.0)
        if not fill.any():
            break
        rgb[fill] = acc[fill] / cnt[fill, None]
        valid = valid | fill

    return np.clip(np.round(rgb), 0, 255).astype(np.uint8)


def _deband_rgb555_edge_preserving(rgb: np.ndarray, sigma_r: float = 12.0) -> np.ndarray:
    """Gentle 3x3 bilateral-like filter that smooths 1-step RGB555 banding while keeping ink outlines crisp."""
    f = rgb.astype(np.float32)
    h, w, _ = f.shape
    if h < 3 or w < 3:
        return rgb.copy()
    inv_2sr2 = 1.0 / (2.0 * sigma_r * sigma_r)
    acc = f * 2.0
    wsum = np.full((h, w, 1), 2.0, dtype=np.float32)

    for dy, dx, sw in (
        (-1, 0, 1.0),
        (1, 0, 1.0),
        (0, -1, 1.0),
        (0, 1, 1.0),
        (-1, -1, 0.5),
        (-1, 1, 0.5),
        (1, -1, 0.5),
        (1, 1, 0.5),
    ):
        # Clamp-to-edge shift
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
    """Deterministic 4x 2D illustration upscale with zero halo and edge-preserving crispness."""
    if rgba.ndim != 3 or rgba.shape[2] != 4:
        raise ValueError(f"Expected (H, W, 4) RGBA array, got {rgba.shape}")
    h, w = rgba.shape[:2]
    if h == 0 or w == 0:
        return np.zeros((h * 4, w * 4, 4), dtype=np.uint8)

    alpha = rgba[:, :, 3]
    fully_transparent = not (alpha >= 128).any()
    if fully_transparent:
        return np.zeros((h * 4, w * 4, 4), dtype=np.uint8)

    fully_opaque = bool((alpha >= 128).all())
    # 1. Dilate opaque RGB into transparent region to prevent dark/magenta halos at borders
    clean_rgb = rgba[:, :, :3].copy() if fully_opaque else dilate_rgb_into_transparent(rgba, passes=4)
    # 2. Gentle RGB555 de-banding in 1x before upscaling
    if deband:
        clean_rgb = _deband_rgb555_edge_preserving(clean_rgb, sigma_r=11.5)

    # 3. Progressive 2x -> 2x Lanczos with mild unsharp crispness (zero oil-paint artifacts)
    im = Image.fromarray(clean_rgb, mode="RGB")
    im2 = im.resize((w * 2, h * 2), Image.Resampling.LANCZOS)
    im2 = im2.filter(ImageFilter.UnsharpMask(radius=0.8, percent=30, threshold=3))
    im4 = im2.resize((w * 4, h * 4), Image.Resampling.LANCZOS)
    im4 = im4.filter(ImageFilter.UnsharpMask(radius=1.1, percent=42, threshold=4))
    rgb4 = np.array(im4, dtype=np.uint8)

    # 4. Clean 4x alpha mask tightly matched to 1x silhouette
    if fully_opaque:
        a4 = np.full((h * 4, w * 4), 255, dtype=np.uint8)
    else:
        bin_a = np.where(alpha >= 128, 255, 0).astype(np.uint8)
        a_im = Image.fromarray(bin_a, mode="L").resize((w * 4, h * 4), Image.Resampling.BICUBIC)
        a_arr = np.array(a_im, dtype=np.float32)
        # Tight smoothstep edge [96..160] -> [0..255] keeps silhouette razor-clean without fringe
        a4 = np.clip(np.round(((a_arr - 96.0) / 64.0) * 255.0), 0, 255).astype(np.uint8)
        rgb4[a4 == 0] = 0

    return np.dstack((rgb4, a4))


def build_title_en_4x_p0(zh_title_arch: SafArchive) -> np.ndarray:
    """Render Misc/Title.saf p0 EN natively at 4x (1320x768) for razor-sharp 1080p/4K typography."""
    p0 = decode_picture_rgba(zh_title_arch, 0).copy()
    h, w = p0.shape[:2]

    # Exact same harmonic plaque healing as localize_saf.localize_title_saf
    lum = p0[:, :, :3].mean(axis=-1)
    mask1 = np.zeros((h, w), dtype=bool)
    mask1[34:134, 22:298] = (p0[34:134, 22:298, 3] < 128) | (lum[34:134, 22:298] < 88)
    mask1 = np.array(Image.fromarray((mask1.astype(np.uint8) * 255), mode="L").filter(ImageFilter.MaxFilter(5))) > 128
    mask1[:24, :] = False

    mask2 = np.zeros((h, w), dtype=bool)
    mask2[139:161, 106:214] = True

    healed = _inpaint_harmonic(p0, mask1, iterations=140)
    healed = _inpaint_harmonic(healed, mask2, iterations=70)
    healed[:, :, 3][mask1 | mask2] = 255

    # Upscale clean healed artwork 4x FIRST, then composite crisp 4x native TrueType typography
    hd = upscale_illustration_4x(healed, deband=True)
    plaque_alpha = hd[:, :, 3].copy()

    f_main = _load_serif_font(40 * 4, bold=True)
    hd = _draw_styled_text(
        hd,
        "TIANDI JIE",
        cx=160 * 4,
        cy=78 * 4,
        font=f_main,
        fill=(18, 8, 4, 255),
        outline=(252, 236, 176, 240),
        outline_px=4,
        glow=(255, 246, 200, 230),
        glow_radius=10.0,
        shadow=(40, 16, 4, 220),
        shadow_offset=(8, 8),
        binarize_alpha=False,
    )

    f_sub1 = _load_serif_font(12 * 4, bold=True)
    hd = _draw_styled_text(
        hd,
        "LEGEND OF THE SOVEREIGN",
        cx=160 * 4,
        cy=114 * 4,
        font=f_sub1,
        fill=(46, 14, 4, 255),
        glow=(255, 238, 178, 220),
        glow_radius=7.0,
        binarize_alpha=False,
    )

    f_sub2 = _load_serif_font(10 * 4, bold=True)
    hd = _draw_styled_text(
        hd,
        "GODS & DEMONS",
        cx=160 * 4,
        cy=150 * 4,
        font=f_sub2,
        fill=(196, 24, 12, 255),
        outline=(36, 8, 2, 255),
        outline_px=3,
        glow=(248, 198, 124, 160),
        glow_radius=4.5,
        binarize_alpha=False,
    )

    # Preserve exact 4x plaque alpha (avoid glow bleeding into transparent notch)
    hd[:, :, 3] = plaque_alpha
    hd[plaque_alpha == 0, :3] = 0
    return hd


def build_gameover_en_4x_frames(zh_go_arch: SafArchive) -> Dict[int, np.ndarray]:
    """Render Misc/GAMEOVER.SAF p54..p139 EN natively at 4x (1320x864) with crisp 4x 'DEFEAT' typography."""
    tcache: Dict[int, np.ndarray] = {}
    pics = [decode_picture_rgba(zh_go_arch, i, tile_cache=tcache) for i in range(len(zh_go_arch.pictures))]
    h, w = pics[139].shape[:2]

    text_mask_full = np.zeros((h, w), dtype=bool)
    for ref_pid in (65, 70, 80, 139):
        roi = pics[ref_pid][12:182, 106:208]
        is_trans = roi[:, :, 3] < 128
        is_charcoal = (roi[:, :, :3].mean(axis=-1) < 92) & (roi[:, :, 3] >= 128)
        is_red_glow = (roi[:, :, 0] > 100) & (roi[:, :, 1] < 65) & (roi[:, :, 2] < 58) & (roi[:, :, 3] >= 128)
        text_mask_full[12:182, 106:208] |= is_trans | is_charcoal | is_red_glow
    tm_dil = np.array(
        Image.fromarray((text_mask_full.astype(np.uint8) * 255), mode="L").filter(ImageFilter.MaxFilter(9))
    ) > 128
    tm_dil[:13, :] = False
    tm_dil[181:, :] = False
    tm_dil[:, :104] = False
    tm_dil[:, 210:] = False

    # Pre-render 4x 'DEFEAT' stamps once
    f_defeat = _load_serif_font(44 * 4, bold=True)
    blank4 = np.zeros((h * 4, w * 4, 4), dtype=np.uint8)
    stamp_full = _draw_styled_text(
        blank4,
        "DEFEAT",
        cx=160 * 4,
        cy=98 * 4,
        font=f_defeat,
        fill=(28, 22, 20, 255),
        outline=(190, 22, 12, 255),
        outline_px=4,
        glow=(235, 34, 18, 240),
        glow_radius=12.0,
        shadow=(12, 4, 4, 245),
        shadow_offset=(8, 8),
        binarize_alpha=False,
    )
    stamp_glow_only = _draw_styled_text(
        blank4,
        "DEFEAT",
        cx=160 * 4,
        cy=98 * 4,
        font=f_defeat,
        fill=(150, 20, 12, 210),
        glow=(225, 28, 14, 225),
        glow_radius=10.0,
        binarize_alpha=False,
    )

    out_frames: Dict[int, np.ndarray] = {}
    dedup_cache: Dict[bytes, np.ndarray] = {}

    for pid in range(54, len(pics)):
        arr = pics[pid].copy()
        # Preserve moving bright crimson petals strictly OUTSIDE the dilated calligraphy+glow zone (mirrors localize_gameover_saf)
        petal_mask = (
            (arr[:, :, 0] > 175)
            & (arr[:, :, 1] < 32)
            & (arr[:, :, 2] < 32)
            & (arr[:, :, 3] >= 128)
            & (~tm_dil)
        )
        flank_opaque = (arr[40:150, 75:105, 3] >= 128).mean() > 0.35
        if flank_opaque:
            healed = _inpaint_harmonic(arr, tm_dil, iterations=90)
            healed[:, :, 3][tm_dil] = 255
        else:
            healed = arr.copy()
            healed[tm_dil] = (0, 0, 0, 0)

        if pid < 60:
            alpha = (pid - 53) / 14.0
            overlay = stamp_glow_only
            stage_key = f"g{pid}"
        elif pid < 70:
            alpha = 0.45 + 0.55 * ((pid - 60) / 10.0)
            overlay = stamp_full
            stage_key = f"f{pid}"
        else:
            alpha = 1.0
            overlay = stamp_full
            stage_key = "full_p" if pid < 95 else "full"

        # Deduplicate identical settled frames (e.g. p95..p139) for speed
        key = hashlib.md5(stage_key.encode() + healed.tobytes()).digest()
        cached = dedup_cache.get(key)
        if cached is not None:
            out_frames[pid] = cached
            continue

        hd = upscale_illustration_4x(healed, deband=True)
        has_petals = pid < 95 and bool(petal_mask.any())
        hd_pre = hd.copy() if has_petals else None
        ov_a = (overlay[:, :, 3:4].astype(np.float32) / 255.0) * alpha
        blended = hd[:, :, :3].astype(np.float32) * (1.0 - ov_a) + overlay[:, :, :3].astype(np.float32) * ov_a
        hd[:, :, :3] = np.clip(np.round(blended), 0, 255).astype(np.uint8)
        hd[:, :, 3] = np.clip(
            np.maximum(hd[:, :, 3].astype(np.float32), ov_a[:, :, 0] * 255.0), 0, 255
        ).astype(np.uint8)
        if has_petals and hd_pre is not None:
            pm_im = Image.fromarray((petal_mask.astype(np.uint8) * 255), mode="L").resize(
                (w * 4, h * 4), Image.Resampling.BICUBIC
            )
            pm_a = np.clip((np.array(pm_im, dtype=np.float32) - 96.0) / 64.0, 0.0, 1.0)[:, :, None]
            hd[:, :, :3] = np.clip(
                np.round(hd[:, :, :3].astype(np.float32) * (1.0 - pm_a) + hd_pre[:, :, :3].astype(np.float32) * pm_a),
                0,
                255,
            ).astype(np.uint8)
            hd[:, :, 3] = np.clip(
                np.maximum(hd[:, :, 3].astype(np.float32), hd_pre[:, :, 3].astype(np.float32) * pm_a[:, :, 0]),
                0,
                255,
            ).astype(np.uint8)
        dedup_cache[key] = hd
        out_frames[pid] = hd

    return out_frames


def _rel_stem_dir(rel_posix: str) -> str:
    """Map 'Face/FACE01.SAF' -> 'Face/FACE01'."""
    p = Path(rel_posix)
    return (p.parent / p.stem).as_posix()


def upscale_all_bucket_b(
    game_dir: Path,
    qa_dir: Optional[Path] = None,
    only_filter: Optional[Sequence[str]] = None,
) -> Dict:
    """Generate 4x HD PNG textures + bucket_b_manifest.json exclusively for the 92 Bucket-B .SAF files."""
    root = game_dir.resolve()
    hd_root = root / "hd"
    en_hd_root = root / "en" / "hd"
    hd_root.mkdir(parents=True, exist_ok=True)
    en_hd_root.mkdir(parents=True, exist_ok=True)

    bucket_b_files = discover_bucket_b_files(root, strict_count=(only_filter is None))
    if only_filter is not None:
        wanted = {s.replace("\\", "/").lower() for s in only_filter}
        bucket_b_files = [
            p for p in bucket_b_files if p.relative_to(root).as_posix().lower() in wanted
        ]

    manifest_entries: List[Dict] = []
    total_pics_written = 0
    total_unique_upscaled = 0

    for saf_path in bucket_b_files:
        rel = saf_path.relative_to(root).as_posix()
        rel_low = rel.lower()
        if not is_bucket_b_relpath(rel):
            raise ValueError(f"Refusing to upscale non-Bucket-B asset: {rel}")

        raw_zh = saf_path.read_bytes()
        arch_zh = parse_saf_bytes(raw_zh)
        fp_zh = compute_saf_fingerprint(raw_zh)
        stem_rel = _rel_stem_dir(rel)
        out_pic_dir = hd_root / stem_rel
        out_pic_dir.mkdir(parents=True, exist_ok=True)

        # Deduplicate identical pictures within the same .SAF (saves huge time on GAMEOVER/Camp/Shop)
        tcache: Dict[int, np.ndarray] = {}
        pic_png_cache: Dict[bytes, bytes] = {}
        for pid in range(len(arch_zh.pictures)):
            arr1x = decode_picture_rgba(arch_zh, pid, tile_cache=tcache)
            sig = hashlib.md5(arr1x.tobytes()).digest()
            png_bytes = pic_png_cache.get(sig)
            dst_png = out_pic_dir / f"p{pid:03d}.png"
            if png_bytes is None:
                hd4 = upscale_illustration_4x(arr1x, deband=True)
                Image.fromarray(hd4, mode="RGBA").save(dst_png, format="PNG", compress_level=4)
                pic_png_cache[sig] = dst_png.read_bytes()
                total_unique_upscaled += 1
            else:
                dst_png.write_bytes(png_bytes)
            total_pics_written += 1

        manifest_entries.append(
            {
                "rel_path": rel,
                "lang": "zh",
                "span_size": fp_zh["span_size"],
                "hdr_crc32": f"0x{fp_zh['hdr_crc32']:08X}",
                "full_crc32": f"0x{fp_zh['full_crc32']:08X}",
                "hd_dir": f"hd/{stem_rel}",
                "fallback_hd_dir": "",
                "picture_count": len(arch_zh.pictures),
            }
        )

        # Dual-language Bucket A+B assets: Misc/Title.saf and Misc/GAMEOVER.SAF in en/
        if rel_low in _MISC_BUCKET_AB_DUAL_LANG:
            en_saf = root / "en" / rel
            if en_saf.exists():
                raw_en = en_saf.read_bytes()
                arch_en = parse_saf_bytes(raw_en)
                fp_en = compute_saf_fingerprint(raw_en)
                en_out_dir = en_hd_root / stem_rel
                en_out_dir.mkdir(parents=True, exist_ok=True)

                if rel_low == "misc/title.saf":
                    hd_p0 = build_title_en_4x_p0(arch_zh)
                    Image.fromarray(hd_p0, mode="RGBA").save(en_out_dir / "p000.png", format="PNG", compress_level=4)
                    total_pics_written += 1
                    total_unique_upscaled += 1
                elif rel_low == "misc/gameover.saf":
                    go_frames = build_gameover_en_4x_frames(arch_zh)
                    go_png_cache: Dict[int, bytes] = {}
                    for pid, hd4 in sorted(go_frames.items()):
                        dst_png = en_out_dir / f"p{pid:03d}.png"
                        obj_id = id(hd4)
                        cached_b = go_png_cache.get(obj_id)
                        if cached_b is None:
                            Image.fromarray(hd4, mode="RGBA").save(dst_png, format="PNG", compress_level=4)
                            go_png_cache[obj_id] = dst_png.read_bytes()
                            total_unique_upscaled += 1
                        else:
                            dst_png.write_bytes(cached_b)
                        total_pics_written += 1

                manifest_entries.append(
                    {
                        "rel_path": rel,
                        "lang": "en",
                        "span_size": fp_en["span_size"],
                        "hdr_crc32": f"0x{fp_en['hdr_crc32']:08X}",
                        "full_crc32": f"0x{fp_en['full_crc32']:08X}",
                        "hd_dir": f"en/hd/{stem_rel}",
                        "fallback_hd_dir": f"hd/{stem_rel}",
                        "picture_count": len(arch_en.pictures),
                    }
                )

    manifest = {
        "version": 1,
        "scale": 4,
        "bucket_b_count": len(bucket_b_files),
        "entry_count": len(manifest_entries),
        "entries": manifest_entries,
    }
    manifest_path = hd_root / "bucket_b_manifest.json"
    tmp_path = manifest_path.with_suffix(manifest_path.suffix + ".tmp")
    tmp_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    os.replace(tmp_path, manifest_path)

    qa_sheets_written: List[str] = []
    if qa_dir is not None:
        qa_sheets_written = export_bucket_b_qa_sheets(root, qa_dir)

    return {
        "bucket_b_files": len(bucket_b_files),
        "manifest_entries": len(manifest_entries),
        "total_pics_written": total_pics_written,
        "total_unique_upscaled": total_unique_upscaled,
        "manifest_path": str(manifest_path),
        "qa_sheets": qa_sheets_written,
    }


def export_bucket_b_qa_sheets(game_dir: Path, qa_dir: Path) -> List[str]:
    """Export 1x vs 4x side-by-side comparison sheets for representative Bucket-B assets."""
    qa_dir.mkdir(parents=True, exist_ok=True)
    samples = [
        ("Face/FACE01.SAF", 0, "zh", "FACE01 (p0)"),
        ("Face/FACE02.SAF", 0, "zh", "FACE02 (p0)"),
        ("Face/Man_Face.saf", 0, "zh", "MAN_FACE (p0)"),
        ("Camp/Image/camp01.saf", 4, "zh", "camp01 backdrop (p4)"),
        ("Shop/Shop00.saf", 2, "zh", "Shop00 backdrop (p2)"),
        ("Misc/MAP_VIE.SAF", 0, "zh", "MAP_VIE (p0)"),
        ("Misc/Title.saf", 0, "en", "Title.saf EN (p0)"),
        ("Misc/GAMEOVER.SAF", 139, "en", "GAMEOVER.SAF EN (p139)"),
    ]

    written: List[str] = []
    for rel, pid, lang, label in samples:
        src_saf = (game_dir / "en" / rel) if (lang == "en" and (game_dir / "en" / rel).exists()) else (game_dir / rel)
        if not src_saf.exists():
            continue
        arch = parse_saf_bytes(src_saf.read_bytes())
        if pid >= len(arch.pictures):
            continue
        arr1x = decode_picture_rgba(arch, pid)
        im1x = Image.fromarray(arr1x, mode="RGBA")
        # Nearest-neighbor 4x of the 1x reference so pixel grid is directly comparable to 4x HD
        im1x_nn = im1x.resize((im1x.width * 4, im1x.height * 4), Image.Resampling.NEAREST)

        stem = _rel_stem_dir(rel)
        hd_png = (game_dir / "en" / "hd" / stem / f"p{pid:03d}.png") if lang == "en" else (game_dir / "hd" / stem / f"p{pid:03d}.png")
        if not hd_png.exists():
            continue
        with Image.open(hd_png) as raw_hd:
            im4x = raw_hd.convert("RGBA")

        pad = 16
        header_h = 32
        cw, ch = im4x.width, im4x.height
        canvas = Image.new("RGB", (cw * 2 + pad * 3, ch + header_h + pad * 2), (22, 24, 30))
        bg_box = Image.new("RGBA", (cw, ch), (36, 40, 48, 255))
        left_comp = Image.alpha_composite(bg_box, im1x_nn).convert("RGB")
        right_comp = Image.alpha_composite(bg_box, im4x).convert("RGB")
        canvas.paste(left_comp, (pad, header_h + pad))
        canvas.paste(right_comp, (pad * 2 + cw, header_h + pad))
        draw = ImageDraw.Draw(canvas)
        draw.text((pad, 8), f"[1x Nearest] {label} ({im1x.width}x{im1x.height})", fill=(190, 210, 235))
        draw.text((pad * 2 + cw, 8), f"[4x HD] {label} ({im4x.width}x{im4x.height})", fill=(250, 230, 145))

        safe = Path(rel).stem + f"_{lang}_p{pid:03d}_1x_vs_4x.png"
        out_path = qa_dir / safe
        canvas.save(out_path, format="PNG", compress_level=4)
        written.append(str(out_path))

    return written
