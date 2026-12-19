"""Deterministic ZH -> EN graphical localization generator for all 68 hsj Bucket-A .SF2 assets (37 unique stems).

Produces RGB555-encoded, lossless-packed `.SF2` files and VFS `.DAT` containers strictly under
`<out_dir>` (typically `work/hsj/game/en/`), never modifying original Chinese game assets:
  - `Multimedia/menusdir.DAT` (31 Bucket-A `.SF2` localized, including 3 hybrid A+2D plates and MEN_8008)
  - `Multimedia/menus/*.SF2` (31 loose Bucket-A `.SF2`, synchronized byte-identically with `menusdir.DAT`)
  - `Multimedia/Fight/Itf/*.SF2` (5 loose combat UI `.SF2`: ITF_0020, ITF_0025, ITF_0030, ITF_0053, ITF_0400)
  - `Multimedia/Sys/Sys.DAT` (1 Bucket-A `.SF2` `F-YESNO.SF2` localized while preserving EN `NAMELIST.LIS` & `PROMPT.LST`)
"""

from __future__ import annotations

import functools
import json
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

from tools.hsj import classify_assets, dat_codec, sf2_codec

REPO_ROOT = Path(__file__).resolve().parents[2]

# Crisp compact 4x6 pixel bitmap font for tiny 12x14 elemental resistance tiles (ITF_0020).
_FONT_4X6: Dict[str, List[str]] = {
    "A": [".##.", "#..#", "####", "#..#", "#..#", "#..#"],
    "C": [".###", "#...", "#...", "#...", "#...", ".###"],
    "D": ["###.", "#..#", "#..#", "#..#", "#..#", "###."],
    "E": ["####", "#...", "###.", "#...", "#...", "####"],
    "F": ["####", "#...", "###.", "#...", "#...", "#..."],
    "G": [".###", "#...", "#.##", "#..#", "#..#", ".##."],
    "I": ["###.", ".#..", ".#..", ".#..", ".#..", "###."],
    "K": ["#..#", "#.#.", "##..", "#.#.", "#..#", "#..#"],
    "L": ["#...", "#...", "#...", "#...", "#...", "####"],
    "P": ["###.", "#..#", "###.", "#...", "#...", "#..."],
    "R": ["###.", "#..#", "###.", "#.#.", "#..#", "#..#"],
    "T": ["###.", ".#..", ".#..", ".#..", ".#..", ".#.."],
    "V": ["#..#", "#..#", "#..#", "#..#", ".##.", ".##."],
    "!": [".#..", ".#..", ".#..", ".#..", "....", ".#.."],
    " ": ["....", "....", "....", "....", "....", "...."],
}

# Classical palette aligned to hsj parchment / dark-olive / crimson-gold UI themes.
INK_DARK = (44, 22, 10, 255)
INK_DEEP = (28, 14, 8, 255)
INK_BROWN = (76, 40, 18, 255)
INK_CREAM = (244, 228, 184, 255)
INK_HP_RED = (182, 28, 20, 255)
INK_MP_BLUE = (24, 96, 168, 255)
INK_OUTLINE_DARK = (32, 16, 8, 255)
INK_OUTLINE_WARM = (212, 162, 102, 255)
INK_OUTLINE_LIGHT = (242, 232, 204, 255)

# Locked canonical hsj playable party names (from traducao/hsj/docs/traducao/glossario.md & biblia.md).
HSJ_PARTY_FULL = [
    "Yin Qianyang",
    "Gao Huangjun",
    "Long Ye",
    "Xiao Hao",
    "Qu Muzhi",
    "Wu Yingzhong",
]
# Compact battle-strip forms (for 56..59 x 18..19 px ITF_0053 plates without clipping).
HSJ_PARTY_BATTLE = [
    "Qianyang",
    "Huangjun",
    "Long Ye",
    "Xiao Hao",
    "Qu Muzhi",
    "Yingzhong",
]

# Exact verified pixel coordinates where MEN_9301..9303 sit on MEN_9300 (0.00 px error against f73).
MEN_9300_STRIP_POSITIONS: Tuple[Tuple[str, int, int], ...] = (
    ("New Game", 351, 309),
    ("Load Game", 385, 310),
    ("Quit Game", 416, 325),
)


@functools.lru_cache(maxsize=64)
def _load_serif_font(size: int, bold: bool = True) -> ImageFont.FreeTypeFont:
    candidates = (
        [
            r"C:\Windows\Fonts\palab.ttf",
            r"C:\Windows\Fonts\constanb.ttf",
            r"C:\Windows\Fonts\georgiab.ttf",
            r"C:\Windows\Fonts\timesbd.ttf",
        ]
        if bold
        else [
            r"C:\Windows\Fonts\pala.ttf",
            r"C:\Windows\Fonts\constan.ttf",
            r"C:\Windows\Fonts\georgia.ttf",
            r"C:\Windows\Fonts\times.ttf",
        ]
    )
    for c in candidates:
        if Path(c).exists():
            return ImageFont.truetype(c, size=size)
    raise FileNotFoundError(f"No serif TrueType font found among: {candidates}")


@functools.lru_cache(maxsize=64)
def _load_sans_font(size: int, bold: bool = True) -> ImageFont.FreeTypeFont:
    candidates = (
        [
            r"C:\Windows\Fonts\arialbd.ttf",
            r"C:\Windows\Fonts\tahomabd.ttf",
            r"C:\Windows\Fonts\segoeuib.ttf",
        ]
        if bold
        else [
            r"C:\Windows\Fonts\arial.ttf",
            r"C:\Windows\Fonts\tahoma.ttf",
            r"C:\Windows\Fonts\segoeui.ttf",
        ]
    )
    for c in candidates:
        if Path(c).exists():
            return ImageFont.truetype(c, size=size)
    return _load_serif_font(size, bold=bold)


def _dilate_mask(mask: np.ndarray, radius: int) -> np.ndarray:
    if radius <= 0 or not mask.any():
        return mask
    out = mask.copy()
    for _ in range(radius):
        d = out.copy()
        d[1:, :] |= out[:-1, :]
        d[:-1, :] |= out[1:, :]
        d[:, 1:] |= out[:, :-1]
        d[:, :-1] |= out[:, 1:]
        d[1:, 1:] |= out[:-1, :-1]
        d[1:, :-1] |= out[:-1, 1:]
        d[:-1, 1:] |= out[1:, :-1]
        d[:-1, :-1] |= out[1:, 1:]
        out = d
    return out


def _inpaint_harmonic(rgba: np.ndarray, mask: np.ndarray, iterations: int = 90) -> np.ndarray:
    """Smooth harmonic diffusion inpainting strictly inside boolean `mask`, preserving outside pixels."""
    out = rgba.copy()
    if not mask.any():
        return out
    ys, xs = np.where(mask)
    y0, y1 = max(0, int(ys.min()) - 3), min(rgba.shape[0], int(ys.max()) + 4)
    x0, x1 = max(0, int(xs.min()) - 3), min(rgba.shape[1], int(xs.max()) + 4)

    sub_m = mask[y0:y1, x0:x1]
    sub_rgb = out[y0:y1, x0:x1, :3].astype(np.float32)
    known = (~sub_m) & (out[y0:y1, x0:x1, 3] >= 128)
    init_col = sub_rgb[known].mean(axis=0) if known.any() else np.array([196.0, 174.0, 134.0], dtype=np.float32)
    sub_rgb[sub_m] = init_col

    for _ in range(iterations):
        up = np.roll(sub_rgb, 1, axis=0)
        dn = np.roll(sub_rgb, -1, axis=0)
        lt = np.roll(sub_rgb, 1, axis=1)
        rt = np.roll(sub_rgb, -1, axis=1)
        up[0] = sub_rgb[0]
        dn[-1] = sub_rgb[-1]
        lt[:, 0] = sub_rgb[:, 0]
        rt[:, -1] = sub_rgb[:, -1]
        sub_rgb[sub_m] = (0.25 * (up + dn + lt + rt))[sub_m]

    out[y0:y1, x0:x1, :3] = np.clip(np.round(sub_rgb), 0, 255).astype(np.uint8)
    out[y0:y1, x0:x1, 3][sub_m] = 255
    return out


def _inpaint_rect(arr: np.ndarray, x0: int, y0: int, x1: int, y1: int, iterations: int = 80) -> np.ndarray:
    h, w = arr.shape[:2]
    m = np.zeros((h, w), dtype=bool)
    m[max(0, y0) : min(h, y1), max(0, x0) : min(w, x1)] = True
    return _inpaint_harmonic(arr, m, iterations=iterations)


def _inpaint_dark_in_rect(
    arr: np.ndarray,
    x0: int,
    y0: int,
    x1: int,
    y1: int,
    lum_thresh: int = 160,
    dilate: int = 1,
    iterations: int = 80,
) -> np.ndarray:
    h, w = arr.shape[:2]
    xa, xb = max(0, x0), min(w, x1)
    ya, yb = max(0, y0), min(h, y1)
    sub = arr[ya:yb, xa:xb]
    lum = 0.299 * sub[:, :, 0] + 0.587 * sub[:, :, 1] + 0.114 * sub[:, :, 2]
    ink = (sub[:, :, 3] >= 128) & (lum < lum_thresh)
    ink = _dilate_mask(ink, dilate)
    m = np.zeros((h, w), dtype=bool)
    m[ya:yb, xa:xb] = ink
    return _inpaint_harmonic(arr, m, iterations=iterations)


def _plate_is_dark(arr: np.ndarray, box: Tuple[int, int, int, int]) -> bool:
    """Detect whether a button plate is dark-olive (selected) or light-parchment (normal)."""
    h, w = arr.shape[:2]
    x0, y0, x1, y1 = max(0, box[0]), max(0, box[1]), min(w, box[2]), min(h, box[3])
    sub = arr[y0:y1, x0:x1]
    op = sub[sub[:, :, 3] >= 128, :3]
    if op.size == 0:
        return False
    lum = 0.299 * op[:, 0] + 0.587 * op[:, 1] + 0.114 * op[:, 2]
    # Median cleanly separates dark active plates (~71..96) from light parchment plates (~128..160)
    return float(np.percentile(lum, 50)) < 125.0


def _draw_pixel_4x6(
    arr: np.ndarray,
    text: str,
    cx: int,
    cy: int,
    color: Tuple[int, int, int, int] = INK_DARK,
    spacing: int = 1,
    shadow_color: Optional[Tuple[int, int, int, int]] = None,
) -> None:
    glyphs = []
    for ch in text.upper():
        g = _FONT_4X6.get(ch, _FONT_4X6[" "])
        gw = 3 if ch in ("I", "!") else len(g[0])
        glyphs.append((g, gw))
    total_w = sum(gw for _, gw in glyphs) + spacing * max(0, len(glyphs) - 1)
    x0 = cx - total_w // 2
    y0 = cy - 3
    h_img, w_img = arr.shape[:2]

    def _blit(ox: int, oy: int, col: Tuple[int, int, int, int]) -> None:
        cur_x = ox
        for g, gw in glyphs:
            for r, row_s in enumerate(g):
                py = oy + r
                if not (0 <= py < h_img):
                    continue
                for c in range(gw):
                    if row_s[c] == "#":
                        px = cur_x + c
                        if 0 <= px < w_img:
                            arr[py, px] = col
            cur_x += gw + spacing

    if shadow_color is not None:
        _blit(x0 + 1, y0 + 1, shadow_color)
    _blit(x0, y0, color)


def _fit_font(
    text: str,
    max_w: int,
    max_h: int,
    max_size: int = 16,
    min_size: int = 8,
    bold: bool = True,
    sans: bool = False,
) -> ImageFont.FreeTypeFont:
    loader = _load_sans_font if sans else _load_serif_font
    dummy = ImageDraw.Draw(Image.new("RGBA", (8, 8)))
    for sz in range(max_size, min_size - 1, -1):
        f = loader(sz, bold=bold)
        bb = dummy.textbbox((0, 0), text, font=f)
        if (bb[2] - bb[0]) <= max_w and (bb[3] - bb[1]) <= max_h:
            return f
    return loader(min_size, bold=bold)


def _draw_text_centered(
    im: Image.Image,
    text: str,
    box: Tuple[int, int, int, int],
    color: Tuple[int, int, int, int] = INK_DARK,
    max_size: int = 15,
    min_size: int = 8,
    bold: bool = True,
    sans: bool = False,
    outline: Optional[Tuple[int, int, int, int]] = None,
    outline_w: int = 1,
    shadow: Optional[Tuple[int, int, int, int]] = None,
    align: str = "center",
) -> None:
    x0, y0, x1, y1 = box
    bw, bh = max(1, x1 - x0), max(1, y1 - y0)
    font = _fit_font(text, bw, bh, max_size=max_size, min_size=min_size, bold=bold, sans=sans)
    dr = ImageDraw.Draw(im)
    bb = dr.textbbox((0, 0), text, font=font)
    tw, th = bb[2] - bb[0], bb[3] - bb[1]
    if align == "left":
        tx = x0 - bb[0]
    elif align == "right":
        tx = x1 - tw - bb[0]
    else:
        tx = x0 + (bw - tw) // 2 - bb[0]
    ty = y0 + (bh - th) // 2 - bb[1]
    if shadow is not None:
        dr.text((tx + 1, ty + 1), text, font=font, fill=shadow)
    if outline is not None:
        dr.text((tx, ty), text, font=font, fill=color, stroke_width=outline_w, stroke_fill=outline)
    else:
        dr.text((tx, ty), text, font=font, fill=color)


def _draw_rotated_vertical_text(
    im: Image.Image,
    text: str,
    box: Tuple[int, int, int, int],
    color: Tuple[int, int, int, int] = INK_DARK,
    max_size: int = 14,
    min_size: int = 8,
    bold: bool = True,
    sans: bool = False,
    outline: Optional[Tuple[int, int, int, int]] = None,
    outline_w: int = 1,
    shadow: Optional[Tuple[int, int, int, int]] = None,
    angle: int = -90,
) -> None:
    x0, y0, x1, y1 = box
    bw, bh = max(1, x1 - x0), max(1, y1 - y0)
    pad = max(2, outline_w * 2)
    font = _fit_font(text, max(1, bh - pad), max(1, bw - pad), max_size=max_size, min_size=min_size, bold=bold, sans=sans)
    tmp = Image.new("RGBA", (bh + 12, bw + 12), (0, 0, 0, 0))
    dr = ImageDraw.Draw(tmp)
    bb = dr.textbbox((0, 0), text, font=font)
    tw, th = bb[2] - bb[0], bb[3] - bb[1]
    tx = (tmp.width - tw) // 2 - bb[0]
    ty = (tmp.height - th) // 2 - bb[1]
    if shadow is not None:
        dr.text((tx + 1, ty + 1), text, font=font, fill=shadow)
    if outline is not None:
        dr.text((tx, ty), text, font=font, fill=color, stroke_width=outline_w, stroke_fill=outline)
    else:
        dr.text((tx, ty), text, font=font, fill=color)
    rot = tmp.rotate(angle, expand=True)
    im.alpha_composite(rot, (x0 + (bw - rot.width) // 2, y0 + (bh - rot.height) // 2))


def _replace_panel_labels(
    orig_im: Image.Image,
    specs: Sequence[Tuple[Tuple[int, int, int, int], str, dict]],
) -> Image.Image:
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    for (x0, y0, x1, y1), _text, opts in specs:
        mode = opts.get("erase", "rect")
        if mode == "dark":
            arr = _inpaint_dark_in_rect(
                arr, x0, y0, x1, y1,
                lum_thresh=opts.get("lum", 160),
                dilate=opts.get("dilate", 1),
                iterations=opts.get("iters", 80),
            )
        elif mode == "fill":
            arr[y0:y1, x0:x1] = opts["fill_color"]
        elif mode != "none":
            arr = _inpaint_rect(arr, x0, y0, x1, y1, iterations=opts.get("iters", 80))

    im = Image.fromarray(arr, "RGBA")
    for box, text, opts in specs:
        if not text:
            continue
        draw_box = opts.get("draw_box", box)
        if opts.get("pixel4x6"):
            arr2 = np.asarray(im).copy()
            _draw_pixel_4x6(
                arr2,
                text,
                (draw_box[0] + draw_box[2]) // 2,
                (draw_box[1] + draw_box[3]) // 2,
                color=opts.get("color", INK_DARK),
                spacing=opts.get("spacing", 1),
                shadow_color=opts.get("shadow"),
            )
            im = Image.fromarray(arr2, "RGBA")
        elif opts.get("vertical"):
            _draw_rotated_vertical_text(
                im,
                text,
                draw_box,
                color=opts.get("color", INK_DARK),
                max_size=opts.get("max_size", 13),
                min_size=opts.get("min_size", 8),
                bold=opts.get("bold", True),
                sans=opts.get("sans", False),
                outline=opts.get("outline"),
                outline_w=opts.get("outline_w", 1),
                shadow=opts.get("shadow"),
                angle=opts.get("angle", -90),
            )
        else:
            _draw_text_centered(
                im,
                text,
                draw_box,
                color=opts.get("color", INK_DARK),
                max_size=opts.get("max_size", 14),
                min_size=opts.get("min_size", 8),
                bold=opts.get("bold", True),
                sans=opts.get("sans", False),
                outline=opts.get("outline"),
                outline_w=opts.get("outline_w", 1),
                shadow=opts.get("shadow"),
                align=opts.get("align", "center"),
            )
    return im


def _detect_row_x_span(arr: np.ndarray, y0: int, y1: int) -> Tuple[int, int]:
    """Measure the exact opaque horizontal span [x_min, x_max] of a button row."""
    h, w = arr.shape[:2]
    ya, yb = max(0, y0 + 3), min(h, max(y0 + 4, y1 - 3))
    op = arr[ya:yb, :, 3] >= 128
    xs = np.where(op.any(axis=0))[0]
    if xs.size == 0:
        return (0, w - 1)
    return (int(xs.min()), int(xs.max()))


def _replace_stacked_buttons(
    orig_im: Image.Image,
    rows: Sequence[Tuple[int, int, str]],
    max_size: int = 13,
    min_size: int = 8,
    pad_erase_x: int = 5,
    pad_draw_x: int = 8,
    pad_y: int = 3,
    active_color_override: Optional[Tuple[int, int, int, int]] = None,
) -> Image.Image:
    """Replace stacked green-bordered parchment/olive buttons by auto-measuring each row's exact opaque span."""
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    specs: List[Tuple[Tuple[int, int, int, int], str, dict]] = []
    for y0, y1, label in rows:
        xl, xr = _detect_row_x_span(arr, y0, y1)
        erase_box = (xl + pad_erase_x, y0 + pad_y, xr - pad_erase_x + 1, y1 - pad_y)
        draw_box = (xl + pad_draw_x, y0 + pad_y, xr - pad_draw_x + 1, y1 - pad_y)
        is_dark = _plate_is_dark(arr, erase_box)
        if is_dark:
            col = active_color_override if active_color_override is not None else INK_CREAM
            sh = (18, 12, 6, 255)
        else:
            col = INK_DARK
            sh = (226, 212, 178, 255)
        specs.append((erase_box, label, {
            "erase": "rect",
            "draw_box": draw_box,
            "iters": 95,
            "color": col,
            "max_size": max_size,
            "min_size": min_size,
            "bold": True,
            "shadow": sh,
        }))
    return _replace_panel_labels(orig_im, specs)


def _draw_seal_emblem(im: Image.Image, box: Tuple[int, int, int, int], crimson: Tuple[int, int, int, int] = (176, 30, 24, 255)) -> None:
    """Draw a clean non-CJK open-frame vermilion seal crest (avoids solid-block tofu heuristics)."""
    x0, y0, x1, y1 = box
    dr = ImageDraw.Draw(im)
    dr.rectangle([x0, y0, x1, y1], fill=(244, 234, 212, 235), outline=crimson, width=2)
    dr.rectangle([x0 + 3, y0 + 3, x1 - 3, y1 - 3], fill=None, outline=crimson, width=1)
    cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
    r = max(2, min(x1 - x0, y1 - y0) // 2 - 5)
    dr.polygon([(cx, cy - r), (cx + r, cy), (cx, cy + r), (cx - r, cy)], fill=None, outline=crimson)
    dr.rectangle([cx - 1, cy - 1, cx + 1, cy + 1], fill=crimson)


def _localize_men0001_backdrop(orig_im: Image.Image, fi: int) -> Image.Image:
    """Localize MEN_0001 full-screen menu backdrops (f0..f2): bottom-left badge + f2 carved stone glyphs."""
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    # 1. Erase bottom-left badge (寰神結 + 天地劫外章 + tiny seal) in left bronze meander border.
    arr = _inpaint_rect(arr, 3, 417, 77, 475, iterations=100)

    # 2. On f2 (dark carved stone slab), smoothly blend the high-contrast carved archaic vertical script
    #    across the full stone interior (y=12..468) with fine mottled stone grain so 0 cropped glyphs remain.
    if fi == 2:
        stone_roi = Image.fromarray(arr[:, 96:, :3], mode="RGB")
        soft = np.asarray(stone_roi.filter(ImageFilter.GaussianBlur(radius=14.0)), dtype=np.float32)
        mid = np.asarray(stone_roi.filter(ImageFilter.GaussianBlur(radius=3.5)), dtype=np.float32)
        rng = np.random.default_rng(2002)
        grain = rng.normal(0.0, 2.8, size=(arr.shape[0], arr.shape[1] - 96, 1)).astype(np.float32)
        blended = 0.88 * soft + 0.12 * mid + grain
        arr[12 : arr.shape[0] - 12, 96:, :3] = np.clip(np.round(blended[12 : arr.shape[0] - 12]), 0, 255).astype(np.uint8)

    im = Image.fromarray(arr, "RGBA")
    # Render crisp crimson-and-gold English mini-crest inside bottom-left bronze border
    _draw_text_centered(
        im, "HUAN", (4, 418, 74, 434),
        color=(208, 42, 30, 255), max_size=13, min_size=9, bold=True,
        outline=(242, 214, 152, 255), outline_w=1,
    )
    _draw_text_centered(
        im, "SHEN JIE", (4, 434, 74, 450),
        color=(208, 42, 30, 255), max_size=12, min_size=8, bold=True,
        outline=(242, 214, 152, 255), outline_w=1,
    )
    _draw_text_centered(
        im, "TIANDI JIE", (4, 451, 74, 466),
        color=(236, 216, 166, 255), max_size=9, min_size=7, bold=True, sans=True,
        outline=(36, 20, 10, 255), outline_w=1,
    )
    return im


def _localize_men9304(orig_im: Image.Image) -> Image.Image:
    """Localize MEN_9304 640x480 amber lotus splash screen (selective stroke inpaint preserving lantern art)."""
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    # Selectively mask ONLY neutral obsidian calligraphy strokes (warm amber vignette has R-G ~ 60..70),
    # white-cream calligraphy halo, and the tiny bottom red seal stamp, with soft feathered edge blending.
    h, w = arr.shape[:2]
    mask = np.zeros((h, w), dtype=bool)
    roi = arr[18:458, 2:142]
    r = roi[:, :, 0].astype(np.int16)
    g = roi[:, :, 1].astype(np.int16)
    b = roi[:, :, 2].astype(np.int16)
    lum = 0.299 * r + 0.587 * g + 0.114 * b
    strokes = ((lum < 115) & ((r - g) < 32)) | ((lum > 232) & ((r - b) < 38))
    strokes[406:438, 102:136] = True  # red seal stamp
    strokes = _dilate_mask(strokes, 2)
    mask[18:458, 2:142] = strokes
    inpainted = _inpaint_harmonic(arr, mask, iterations=160)
    # Feather mask edges by 1.5px so transitions into the amber lotus/lantern glow have zero hard boundary seams
    alpha_m = np.asarray(
        Image.fromarray((mask.astype(np.uint8) * 255), mode="L").filter(ImageFilter.GaussianBlur(radius=1.5)),
        dtype=np.float32,
    )[:, :, None] / 255.0
    arr[:, :, :3] = np.clip(
        np.round(arr[:, :, :3].astype(np.float32) * (1.0 - alpha_m) + inpainted[:, :, :3].astype(np.float32) * alpha_m),
        0,
        255,
    ).astype(np.uint8)
    im = Image.fromarray(arr, "RGBA")

    # Regal vertical English title echoing the original obsidian-with-warm-glow calligraphy
    _draw_rotated_vertical_text(
        im, "HUAN SHEN JIE", (14, 28, 98, 420),
        color=(20, 12, 8, 255), max_size=40, min_size=24, bold=True,
        outline=(244, 224, 178, 255), outline_w=2, shadow=(12, 6, 4, 255), angle=-90,
    )
    _draw_rotated_vertical_text(
        im, "TIANDI JIE GAIDEN", (100, 168, 134, 420),
        color=(26, 16, 10, 255), max_size=18, min_size=12, bold=True,
        outline=(236, 204, 146, 255), outline_w=1, angle=-90,
    )
    _draw_seal_emblem(im, (112, 432, 132, 452))
    return im


def _render_men9300_strip(orig_im: Image.Image, label: str) -> Image.Image:
    """Localize one 21x109 vertical title-screen menu strip (MEN_9301 / MEN_9302 / MEN_9303)."""
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    # Preserve green ornate endcaps at y=0..14 and y=94..108; inpaint linen body y=15..93.
    arr = _inpaint_rect(arr, 0, 15, orig_im.width, 94, iterations=75)
    im = Image.fromarray(arr, "RGBA")
    _draw_rotated_vertical_text(
        im,
        label,
        (1, 15, orig_im.width - 1, 93),
        color=INK_DEEP,
        max_size=13,
        min_size=9,
        bold=True,
        shadow=(216, 206, 186, 255),
        angle=-90,
    )
    return im


def _localize_men9300_all_74_frames(sf2: sf2_codec.Sf2File) -> None:
    """Localize all 74 frames of animated 640x480 title screen MEN_9300 with 0 CJK ghosting.

    Uses f23's clean linen underneath the 3 menu strips + harmonic inpainting of the title column on f73,
    then faithfully reproduces the 74-frame animation timeline:
      - f00..f23: white fade-in to clean linen + grey lotus watermark
      - f05..f35: crimson-gold English title + subtitle + geometric seal fade-in
      - f33..f59: 'New Game' vertical strip fade-in at exact MEN_9301 coord (351, 309)
      - f40..f66: 'Load Game' vertical strip fade-in at exact MEN_9302 coord (385, 310)
      - f48..f73: 'Quit Game' vertical strip fade-in at exact MEN_9303 coord (416, 325)
    """
    nf = sf2.frame_count
    orig_frames = [np.asarray(sf2_codec.decode_sf2_frame_rgba(sf2, fi).convert("RGBA")) for fi in range(nf)]
    f73 = orig_frames[-1].copy()
    f23 = orig_frames[min(23, nf - 1)]

    # 1. Reconstruct 100% clean linen+lotus base from f73:
    #    - Menu strip boxes get genuine clean pixels from f23 (before menu text appeared).
    #    - Title/subtitle/seal region gets smooth harmonic inpainting of ink/red/seal pixels.
    clean_base = f73.copy()
    for _lbl, sx, sy in MEN_9300_STRIP_POSITIONS:
        clean_base[sy : sy + 109, sx : sx + 21] = f23[sy : sy + 109, sx : sx + 21]

    h, w = clean_base.shape[:2]
    title_mask = np.zeros((h, w), dtype=bool)
    # Unified title + subtitle ROI (x=130..288, y=14..458): warm beige linen & grey lotus have R ~= G (R-G <= 14),
    # whereas crimson/gold calligraphy has R-G > 18 and dark ink has lum < 120. Using R-G (not R-B) keeps linen & lotus intact!
    roi_t = clean_base[14:458, 130:288]
    rt, gt, bt = roi_t[:, :, 0].astype(np.int16), roi_t[:, :, 1].astype(np.int16), roi_t[:, :, 2].astype(np.int16)
    lum_t = 0.299 * rt + 0.587 * gt + 0.114 * bt
    ink_t = ((rt - gt) > 18) | (lum_t < 120)
    # In narrow subtitle + red seal strip (x=252..288, y=242..458), also catch mid-dark calligraphy strokes
    sub_strip = (lum_t[228:444, 122:158] < 168) | ((rt[228:444, 122:158] - bt[228:444, 122:158]) > 28)
    ink_t[228:444, 122:158] |= sub_strip
    ink_t[412:444, 122:158] = True  # red seal stamp box
    title_mask[14:458, 130:288] = _dilate_mask(ink_t, 2)

    # Clean bottom copyright band cleanly so redrawn ASCII copyright has no residual edge seam
    title_mask[457:477, 114:532] = True
    inpainted = _inpaint_harmonic(clean_base, title_mask, iterations=180)
    # Smoothly feather inpainted strokes into untouched linen+lotus background
    alpha_m = np.asarray(
        Image.fromarray((title_mask.astype(np.uint8) * 255), mode="L").filter(ImageFilter.GaussianBlur(radius=1.2)),
        dtype=np.float32,
    )[:, :, None] / 255.0
    clean_base[:, :, :3] = np.clip(
        np.round(clean_base[:, :, :3].astype(np.float32) * (1.0 - alpha_m) + inpainted[:, :, :3].astype(np.float32) * alpha_m),
        0,
        255,
    ).astype(np.uint8)

    # 2. Render English title + subtitle + geometric seal + crisp ASCII copyright onto transparent RGBA overlay
    title_layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    _draw_rotated_vertical_text(
        title_layer, "HUAN SHEN JIE", (142, 22, 244, 412),
        color=(172, 24, 22, 255), max_size=44, min_size=28, bold=True,
        outline=(236, 198, 122, 255), outline_w=2, shadow=(76, 18, 14, 255), angle=-90,
    )
    _draw_rotated_vertical_text(
        title_layer, "TIANDI JIE GAIDEN", (248, 174, 282, 418),
        color=(36, 24, 16, 255), max_size=18, min_size=12, bold=True,
        outline=(244, 238, 224, 255), outline_w=1, angle=-90,
    )
    _draw_seal_emblem(title_layer, (258, 434, 280, 456))
    _draw_text_centered(
        title_layer, "COPYRIGHT 2002 DYNASTY INTERNATIONAL INFORMATION CO., LTD.",
        (96, 459, 544, 476),
        color=(48, 38, 28, 255), max_size=11, min_size=9, bold=False, sans=True,
    )
    title_arr = np.asarray(title_layer, dtype=np.float32)

    # 3. Render the 3 English menu strips onto transparent RGBA overlays using the EXACT same
    #    text placement as MEN_9301 / MEN_9302 / MEN_9303 so hover swaps have 0 px jump!
    strip_layers: List[np.ndarray] = []
    for label, sx, sy in MEN_9300_STRIP_POSITIONS:
        ov = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        _draw_rotated_vertical_text(
            ov, label, (sx + 1, sy + 15, sx + 20, sy + 93),
            color=INK_DEEP, max_size=13, min_size=9, bold=True,
            shadow=(216, 206, 186, 255), angle=-90,
        )
        strip_layers.append(np.asarray(ov, dtype=np.float32))

    # 4. Measure original background fade factor from outer clean border x=0..75
    f73_border = f73[:, :75, :3].astype(np.float32)
    white_border_dist = float(np.mean(255.0 - f73_border))
    clean_rgb_f = clean_base[:, :, :3].astype(np.float32)
    white_f = np.full_like(clean_rgb_f, 255.0)

    def _smoothstep(val: float, edge0: float, edge1: float) -> float:
        if val <= edge0:
            return 0.0
        if val >= edge1:
            return 1.0
        t = (val - edge0) / (edge1 - edge0)
        return t * t * (3.0 - 2.0 * t)

    for fi in range(nf):
        cur_border = orig_frames[fi][:, :75, :3].astype(np.float32)
        bg_alpha = 1.0 - float(np.mean(cur_border - f73_border)) / max(1.0, white_border_dist)
        bg_alpha = float(np.clip(bg_alpha, 0.0, 1.0))

        # Start from white -> clean linen+lotus base (preserving original copyright fade naturally!)
        comp = white_f * (1.0 - bg_alpha) + clean_rgb_f * bg_alpha

        # Title fades in smoothly f08..f34
        t_alpha = _smoothstep(float(fi), 8.0, 34.0)
        if t_alpha > 0.0:
            a = (title_arr[:, :, 3:4] / 255.0) * t_alpha
            comp = comp * (1.0 - a) + title_arr[:, :, :3] * a

        # 3 menu items fade in sequentially matching the original keyframes
        for s_arr, (s0, s1) in zip(strip_layers, ((33.0, 59.0), (40.0, 66.0), (48.0, 73.0))):
            m_alpha = _smoothstep(float(fi), s0, s1)
            if m_alpha > 0.0:
                a = (s_arr[:, :, 3:4] / 255.0) * m_alpha
                comp = comp * (1.0 - a) + s_arr[:, :, :3] * a

        out_rgba = np.empty((h, w, 4), dtype=np.uint8)
        out_rgba[:, :, :3] = np.clip(np.round(comp), 0, 255).astype(np.uint8)
        out_rgba[:, :, 3] = 255
        sf2_codec.replace_sf2_frame_rgba(sf2, fi, Image.fromarray(out_rgba, mode="RGBA"))


def _localize_soul_orb(orig_im: Image.Image, label: str) -> Image.Image:
    """Replace the black kanji inside a 44x43 glowing Five Souls orb (MEN_6B01..6B05) with English."""
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    h, w = arr.shape[:2]
    yy, xx = np.mgrid[0:h, 0:w]
    cx, cy = (w - 1) / 2.0, (h - 1) / 2.0
    inside = ((xx - cx) ** 2 + (yy - cy) ** 2) <= (17.5 ** 2)
    lum = 0.299 * arr[:, :, 0] + 0.587 * arr[:, :, 1] + 0.114 * arr[:, :, 2]
    ink = inside & (arr[:, :, 3] >= 128) & (lum < 118)
    ink = _dilate_mask(ink, 1) & inside
    arr = _inpaint_harmonic(arr, ink, iterations=90)
    im = Image.fromarray(arr, "RGBA")
    _draw_text_centered(
        im, label, (4, 8, w - 4, h - 8),
        color=INK_DEEP, max_size=14, min_size=10, bold=True,
        outline=(246, 238, 214, 255), outline_w=1,
    )
    return im


def _localize_save_slot_rows(orig_im: Image.Image, y_offsets: Sequence[int]) -> Image.Image:
    """Localize 1 or 4 stacked save-slot cards in MEN_8001 (日期/月/日/時間/時/分 -> Date / Time : )."""
    specs: List[Tuple[Tuple[int, int, int, int], str, dict]] = []
    for yb in y_offsets:
        specs.extend([
            ((9, yb + 6, 44, yb + 24), "Date", {"max_size": 12, "color": INK_DARK, "align": "left"}),
            ((81, yb + 12, 99, yb + 30), "/", {"max_size": 12, "color": INK_DARK}),
            ((146, yb + 12, 164, yb + 30), "", {}),
            ((9, yb + 32, 44, yb + 50), "Time", {"max_size": 12, "color": INK_DARK, "align": "left"}),
            ((94, yb + 40, 114, yb + 57), ":", {"max_size": 12, "color": INK_DARK}),
            ((162, yb + 40, 181, yb + 57), "", {}),
        ])
    return _replace_panel_labels(orig_im, specs)


def localize_single_sf2(sf2: sf2_codec.Sf2File, stem: str) -> None:
    """Localize one Bucket-A `.SF2` asset in-place (preserving frame count, dims, anims, sounds, RGB555 alpha)."""
    s = stem.upper()

    if s == "F-YESNO":
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            arr = np.asarray(im.convert("RGBA"))
            top_dark = _plate_is_dark(arr, (22, 16, 65, 50))
            bot_dark = _plate_is_dark(arr, (22, 55, 65, 88))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, [
                ((20, 16, 67, 50), "Yes", {
                    "color": (INK_CREAM if top_dark else INK_DARK),
                    "max_size": 16, "bold": True,
                    "shadow": ((22, 14, 8, 255) if top_dark else (228, 214, 180, 255)),
                }),
                ((20, 55, 67, 88), "No", {
                    "color": (INK_CREAM if bot_dark else INK_DARK),
                    "max_size": 16, "bold": True,
                    "shadow": ((22, 14, 8, 255) if bot_dark else (228, 214, 180, 255)),
                }),
            ]))
        return

    if s == "ITF_0020":
        # Exact measured interior of each 12x13 orange-tan element tile (inside borders & left of '-' dash).
        elems = [
            ((26, 25, 38, 38), "FR"),
            ((71, 25, 83, 38), "LT"),
            ((116, 25, 128, 38), "DK"),
            ((161, 25, 173, 38), "PR"),
            ((26, 42, 38, 55), "IC"),
            ((71, 42, 83, 55), "LG"),
            ((116, 42, 128, 55), "TR"),
            ((161, 42, 173, 55), "AR"),
        ]
        # f0, f2, f4 have the 8 element tiles; f1, f3, f5 are black silhouette masks with no text.
        for fi in (0, 2, 4):
            if fi < sf2.frame_count:
                im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
                sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, [
                    (box, code, {"erase": "fill", "fill_color": (214, 174, 124, 255), "pixel4x6": True, "color": INK_DEEP})
                    for box, code in elems
                ]))
        return

    if s == "ITF_0025":
        rows = [
            (0, 28, "Attack"),
            (29, 57, "Items"),
            (58, 86, "Skills"),
            (87, 115, "Defend"),
            (116, 145, "Flee"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, pad_erase_x=7, pad_draw_x=10, pad_y=4),
            )
        return

    if s == "ITF_0030":
        rows = [
            (0, 24, "Items"),
            (27, 51, "Arms"),
            (54, 78, "Misc"),
            (81, 105, "Stash"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, pad_erase_x=5, pad_draw_x=7, pad_y=3),
            )
        return

    if s == "ITF_0053":
        for fi, name in enumerate(HSJ_PARTY_BATTLE):
            if fi >= sf2.frame_count:
                break
            orig = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            out = Image.new("RGBA", orig.size, (0, 0, 0, 0))
            _draw_text_centered(
                out, name, (2, 2, orig.width - 2, orig.height - 2),
                color=INK_DEEP, max_size=11, min_size=8, bold=True, sans=True,
                outline=INK_OUTLINE_WARM, outline_w=1,
            )
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, out)
        return

    if s == "ITF_0400":
        # f0 has 歷練\ inside plaque y=26..43 (borders at y=21..23 & 45..47); f1 has no Chinese text.
        im0 = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(im0, [
            ((10, 25, 56, 44), "EXP:", {"max_size": 13, "color": INK_DARK, "align": "left"}),
        ]))
        return

    if s == "MEN9002":
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, [
                ((36, 37, 95, 59), "Status", {"erase": "dark", "lum": 152, "dilate": 1, "max_size": 14, "color": INK_DARK}),
                ((36, 65, 95, 87), "Alchemy", {"erase": "dark", "lum": 152, "dilate": 1, "max_size": 13, "color": INK_DARK}),
                ((36, 93, 95, 115), "Rest", {"erase": "dark", "lum": 152, "dilate": 1, "max_size": 14, "color": INK_DARK}),
            ]))
        return

    if s == "MEN_0001":
        for fi in (0, 1, 2):
            if fi < sf2.frame_count:
                sf2_codec.replace_sf2_frame_rgba(sf2, fi, _localize_men0001_backdrop(sf2_codec.decode_sf2_frame_rgba(sf2, fi), fi))
        return

    if s == "MEN_0003":
        rows = [
            (0, 26, "Back"),
            (54, 78, "Status"),
            (85, 109, "Items"),
            (116, 140, "Skills"),
            (147, 171, "Equip"),
            (178, 202, "5 Souls"),
            (209, 233, "Party"),
            (240, 264, "Save"),
            (267, 292, "Tome"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, min_size=8, pad_erase_x=7, pad_draw_x=10, pad_y=3),
            )
        return

    if s == "MEN_0004":
        for fi, name in enumerate(HSJ_PARTY_FULL):
            if fi >= sf2.frame_count:
                break
            orig = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            out = Image.new("RGBA", orig.size, (0, 0, 0, 0))
            _draw_rotated_vertical_text(
                out, name, (2, 4, orig.width - 2, orig.height - 4),
                color=INK_DEEP, max_size=17, min_size=10, bold=True,
                outline=INK_OUTLINE_LIGHT, outline_w=1, angle=-90,
            )
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, out)
        return

    if s == "MEN_0005":
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            arr = np.asarray(im.convert("RGBA"))
            l_dark = _plate_is_dark(arr, (16, 22, 62, 44))
            r_dark = _plate_is_dark(arr, (88, 22, 134, 44))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, [
                ((16, 22, 62, 44), "Cancel", {
                    "color": (INK_CREAM if l_dark else INK_DARK),
                    "max_size": 12, "min_size": 9, "bold": True,
                }),
                ((88, 22, 134, 44), "OK", {
                    "color": (INK_CREAM if r_dark else INK_DARK),
                    "max_size": 13, "min_size": 9, "bold": True,
                }),
            ]))
        return

    if s == "MEN_0027":
        orig = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
        out = Image.new("RGBA", orig.size, (0, 0, 0, 0))
        _draw_rotated_vertical_text(
            out, "EVADE!", (0, 1, orig.width, orig.height - 1),
            color=(248, 248, 248, 255), max_size=11, min_size=8, bold=True, sans=True,
            outline=(16, 16, 16, 255), outline_w=1, angle=-90,
        )
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, out)
        return

    if s == "MEN_3001":
        rows = [
            (0, 24, "Weapon"),
            (27, 51, "Armor"),
            (54, 78, "Relic"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, pad_erase_x=5, pad_draw_x=7, pad_y=3),
            )
        return

    if s == "MEN_3002":
        # f0: 位階\ / 歷練\ (transparent 49x39)
        f0 = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
        out0 = Image.new("RGBA", f0.size, (0, 0, 0, 0))
        _draw_text_centered(out0, "LV:", (1, 0, f0.width - 1, 19), color=INK_DEEP, max_size=13, bold=True, outline=INK_OUTLINE_WARM, outline_w=1, align="left")
        _draw_text_centered(out0, "EXP:", (1, 19, f0.width - 1, 38), color=INK_DEEP, max_size=13, bold=True, outline=INK_OUTLINE_WARM, outline_w=1, align="left")
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, out0)
        # f1: HP bar with red 命
        f1 = sf2_codec.decode_sf2_frame_rgba(sf2, 1)
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _replace_panel_labels(f1, [
            ((7, 7, 25, 24), "HP", {"erase": "rect", "iters": 75, "color": INK_HP_RED, "max_size": 11, "min_size": 8, "bold": True, "sans": True, "outline": INK_OUTLINE_LIGHT, "outline_w": 1}),
        ]))
        # f2: ATK/DEF/HIT/EVA (erase continuous parchment column 2..43, 2..73 -> zero 1px gap dots!)
        f2 = sf2_codec.decode_sf2_frame_rgba(sf2, 2)
        sf2_codec.replace_sf2_frame_rgba(sf2, 2, _replace_panel_labels(f2, [
            ((2, 2, 43, 73), "", {"erase": "rect", "iters": 95}),
            ((4, 3, 40, 20), "ATK", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
            ((4, 20, 40, 36), "DEF", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
            ((4, 37, 40, 54), "HIT", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
            ((4, 54, 40, 71), "EVA", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
        ]))
        # f3: STR/MAG/CON/AGI/LCK (erase continuous parchment column 2..43, 2..101 -> zero residual dots!)
        f3 = sf2_codec.decode_sf2_frame_rgba(sf2, 3)
        sf2_codec.replace_sf2_frame_rgba(sf2, 3, _replace_panel_labels(f3, [
            ((2, 2, 43, 101), "", {"erase": "rect", "iters": 95}),
            ((3, 3, 38, 19), "STR", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
            ((3, 23, 38, 40), "MAG", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
            ((3, 45, 38, 62), "CON", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
            ((3, 65, 38, 81), "AGI", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
            ((3, 84, 38, 100), "LCK", {"erase": "none", "max_size": 12, "color": INK_DARK, "align": "left"}),
        ]))
        # f4: MP bar with blue 氣
        f4 = sf2_codec.decode_sf2_frame_rgba(sf2, 4)
        sf2_codec.replace_sf2_frame_rgba(sf2, 4, _replace_panel_labels(f4, [
            ((7, 7, 25, 24), "MP", {"erase": "rect", "iters": 75, "color": INK_MP_BLUE, "max_size": 11, "min_size": 8, "bold": True, "sans": True, "outline": INK_OUTLINE_LIGHT, "outline_w": 1}),
        ]))
        # f5: Arms / Armor / Relic (erase continuous parchment column 2..43, 2..60 -> zero residual dots!)
        f5 = sf2_codec.decode_sf2_frame_rgba(sf2, 5)
        sf2_codec.replace_sf2_frame_rgba(sf2, 5, _replace_panel_labels(f5, [
            ((2, 2, 43, 60), "", {"erase": "rect", "iters": 95}),
            ((3, 3, 38, 17), "Arms", {"erase": "none", "max_size": 11, "color": INK_DARK, "align": "left"}),
            ((3, 21, 38, 37), "Armor", {"erase": "none", "max_size": 11, "color": INK_DARK, "align": "left"}),
            ((3, 42, 38, 58), "Relic", {"erase": "none", "max_size": 11, "color": INK_DARK, "align": "left"}),
        ]))
        return

    if s == "MEN_4001":
        rows = [
            (0, 24, "Stash"),
            (27, 51, "Misc"),
            (54, 78, "Relic"),
            (81, 105, "Armor"),
            (108, 132, "Arms"),
            (135, 159, "Items"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, pad_erase_x=5, pad_draw_x=7, pad_y=3),
            )
        return

    if s == "MEN_5005":
        rows = [
            (0, 24, "Magic"),
            (27, 51, "Arts"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, pad_erase_x=5, pad_draw_x=7, pad_y=3),
            )
        return

    if s == "MEN_6006":
        # Exact measured 30px pitch vertical spell-school columns (y=6..41)
        cols = [
            (13, 29, "Fire"),
            (43, 59, "Ice"),
            (72, 89, "Bolt"),
            (103, 120, "Light"),
            (131, 149, "Dark"),
            (162, 179, "Form"),
            (192, 210, "Soul"),
            (223, 240, "Rite"),
        ]
        im0 = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(im0, [
            ((x0, 5, x1, 43), lbl, {"vertical": True, "max_size": 11, "min_size": 8, "color": INK_DEEP, "angle": -90})
            for x0, x1, lbl in cols
        ]))
        return

    if s in {"MEN_6B01", "MEN_6B02", "MEN_6B03", "MEN_6B04", "MEN_6B05"}:
        orb_info = {
            "MEN_6B01": (0, "Xun"),
            "MEN_6B02": (0, "Lie"),
            "MEN_6B03": (0, "Shen"),
            "MEN_6B04": (5, "Mo"),
            "MEN_6B05": (0, "Hun"),
        }
        orb_fi, lbl = orb_info[s]
        sf2_codec.replace_sf2_frame_rgba(sf2, orb_fi, _localize_soul_orb(sf2_codec.decode_sf2_frame_rgba(sf2, orb_fi), lbl))
        return

    if s == "MEN_8001":
        # f0 & f2 have no Chinese text; f1 = 1 slot (y_base=27); f3 = 4 slots (y_base=54,148,242,336 -> exact y0+6=60)
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _localize_save_slot_rows(sf2_codec.decode_sf2_frame_rgba(sf2, 1), [27]))
        sf2_codec.replace_sf2_frame_rgba(sf2, 3, _localize_save_slot_rows(sf2_codec.decode_sf2_frame_rgba(sf2, 3), [54, 148, 242, 336]))
        return

    if s == "MEN_8002":
        rows = [
            (0, 24, "Save Game"),
            (27, 51, "Load Game"),
            (54, 78, "Title Menu"),
        ]
        # f0..f2 highlight row 0..2 in cream; f3..f4 highlight row 0..1 in bright coral-gold on dark red/brown.
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            active_col = (252, 186, 168, 255) if fi >= 3 else INK_CREAM
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, pad_erase_x=6, pad_draw_x=9, pad_y=3, active_color_override=active_col),
            )
        return

    if s == "MEN_8003":
        rows = [
            (0, 24, "Save Game"),
            (27, 51, "Load Game"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, pad_erase_x=6, pad_draw_x=9, pad_y=3),
            )
        return

    if s == "MEN_8004":
        # f0 = audio panel (SFX / Music); f1 = red slider knob (no text).
        im0 = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(im0, [
            ((11, 18, 54, 36), "SFX", {"max_size": 13, "color": INK_DARK}),
            ((11, 65, 54, 83), "Music", {"max_size": 12, "color": INK_DARK}),
        ]))
        return

    if s == "MEN_8008":
        # 62-frame fade-in end card: preserve bottom-left EN copyright (8..396, 463..471), replace right calligraphy.
        ov = Image.new("RGBA", (188, 156), (0, 0, 0, 255))
        od = ImageDraw.Draw(ov)
        od.rounded_rectangle((6, 12, 182, 146), radius=6, fill=(10, 2, 2, 255), outline=(128, 32, 22, 255), width=1)
        _draw_text_centered(ov, "HUAN SHEN", (12, 26, 176, 66), color=(218, 48, 32, 255), max_size=26, min_size=14, bold=True, outline=(64, 10, 8, 255), outline_w=1)
        _draw_text_centered(ov, "JIE", (12, 60, 176, 92), color=(228, 62, 38, 255), max_size=26, min_size=14, bold=True, outline=(64, 10, 8, 255), outline_w=1)
        od.line((28, 99, 160, 99), fill=(182, 138, 74, 255), width=1)
        _draw_text_centered(ov, "TIANDI JIE GAIDEN", (10, 106, 146, 132), color=(216, 178, 112, 255), max_size=12, min_size=8, bold=True)
        od.rectangle((152, 108, 172, 128), fill=(168, 24, 18, 255), outline=(228, 96, 68, 255), width=1)
        _draw_text_centered(ov, "TJ", (153, 109, 171, 127), color=(250, 224, 196, 255), max_size=10, min_size=7, bold=True)
        frames_im = [sf2_codec.decode_sf2_frame_rgba(sf2, fi) for fi in range(sf2.frame_count)]
        avgs = [float(np.asarray(im.convert("RGB"))[324:473:4, 457:615:4].sum(axis=2).mean()) for im in frames_im]
        base_dark, full_bright = avgs[0], max(avgs)
        for fi, im in enumerate(frames_im):
            ratio = max(0.0, min(1.0, (avgs[fi] - base_dark) / max(1.0, full_bright - base_dark)))
            out_f = im.copy().convert("RGBA")
            ImageDraw.Draw(out_f).rectangle((440, 318, 630, 476), fill=(0, 0, 0, 255))
            if ratio > 0.01:
                lut = [min(255, int(round(i * ratio))) for i in range(256)]
                r, g, b, a = ov.split()
                out_f.paste(Image.merge("RGBA", (r.point(lut), g.point(lut), b.point(lut), a)), (440, 320))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, out_f)
        return

    if s == "MEN_9002":
        # Exact tablet interiors strictly inside measured bounds:
        #   Status (33..89, 29..49), Alchemy (7..63, 63..83), Rest (24..80, 99..119)
        # Staying >=1px inside each tablet prevents green-bevel bleed while erasing 100% of 息 (y=101..117).
        boxes = [
            ((37, 31, 88, 48), "Status", 12),
            ((11, 65, 62, 82), "Alchemy", 10),
            ((28, 100, 79, 118), "Rest", 12),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            arr = np.asarray(im.convert("RGBA"))
            specs = []
            for box, lbl, msz in boxes:
                is_dark = _plate_is_dark(arr, box)
                specs.append((box, lbl, {
                    "erase": "rect",
                    "iters": 100,
                    "color": (INK_CREAM if is_dark else INK_DARK),
                    "max_size": msz, "min_size": 8, "bold": True,
                    "shadow": ((18, 12, 6, 255) if is_dark else (226, 212, 178, 255)),
                }))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, specs))
        return

    if s == "MEN_9101":
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            arr = np.asarray(im.convert("RGBA"))
            is_dark = _plate_is_dark(arr, (10, 3, 96, 21))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, [
                ((10, 3, 96, 21), "Transmute", {
                    "color": (INK_CREAM if is_dark else INK_DARK),
                    "max_size": 13, "bold": True,
                }),
            ]))
        return

    if s == "MEN_9200":
        # f0..f4 have no text; f5=Shop, f6=Sell, f7=Buy. Stay strictly inside parchment x=46..98, y=8..28
        # (avoiding green corner ornaments at x<46 / x>98 and brown top bevel at y=6..7) while catching y=8 ink.
        sf2_codec.replace_sf2_frame_rgba(sf2, 5, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 5), [
            ((54, 8, 118, 27), "Shop", {"erase": "dark", "lum": 145, "dilate": 1, "max_size": 13, "color": INK_DARK}),
        ]))
        sf2_codec.replace_sf2_frame_rgba(sf2, 6, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 6), [
            ((46, 8, 98, 28), "Sell", {"erase": "dark", "lum": 145, "dilate": 1, "max_size": 13, "color": INK_DARK}),
        ]))
        sf2_codec.replace_sf2_frame_rgba(sf2, 7, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 7), [
            ((46, 8, 98, 28), "Buy", {"erase": "dark", "lum": 145, "dilate": 1, "max_size": 13, "color": INK_DARK}),
        ]))
        return

    if s == "MEN_9203":
        # Exact measured parchment y-interiors so 0 brown bottom CJK flecks survive.
        rows = [
            (4, 24, "Exit"),
            (56, 78, "Stash"),
            (83, 105, "Misc"),
            (110, 132, "Relic"),
            (137, 158, "Armor"),
            (164, 185, "Arms"),
            (191, 213, "Items"),
        ]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(
                sf2, fi,
                _replace_stacked_buttons(im, rows, max_size=12, min_size=8, pad_erase_x=5, pad_draw_x=8, pad_y=1),
            )
        return

    if s == "MEN_9300":
        _localize_men9300_all_74_frames(sf2)
        return

    if s in {"MEN_9301", "MEN_9302", "MEN_9303"}:
        lbl = {"MEN_9301": "New Game", "MEN_9302": "Load Game", "MEN_9303": "Quit Game"}[s]
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _render_men9300_strip(sf2_codec.decode_sf2_frame_rgba(sf2, fi), lbl))
        return

    if s == "MEN_9304":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _localize_men9304(sf2_codec.decode_sf2_frame_rgba(sf2, 0)))
        return

    if s == "MEN_9305":
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            arr = np.asarray(im.convert("RGBA"))
            is_dark = _plate_is_dark(arr, (12, 5, 61, 22))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, [
                ((12, 5, 61, 22), "Back", {
                    "color": (INK_CREAM if is_dark else INK_DARK),
                    "max_size": 13, "bold": True,
                }),
            ]))
        return

    raise ValueError(f"Unhandled hsj Bucket-A SF2 stem: {stem!r}")


def localize_all_bucket_a(game_dir: Path, out_dir: Path, dump_dir: Optional[Path] = None) -> Dict:
    """Localize all 68 hsj Bucket-A .SF2 assets (37 unique stems) into `out_dir` non-destructively."""
    if out_dir.resolve() == game_dir.resolve():
        raise ValueError("out_dir must differ from game_dir (strictly non-destructive)")

    rep = classify_assets.scan_game_assets(game_dir)
    bucket_a = rep["bucket_a_entries"]
    if len(bucket_a) != 68:
        raise ValueError(f"Expected 68 Bucket-A assets in hsj, got {len(bucket_a)}")

    menus_dat_rel = "Multimedia/menusdir.DAT"
    sys_dat_rel = "Multimedia/Sys/Sys.DAT"

    menus_arc = dat_codec.parse_dat_bytes((game_dir / menus_dat_rel).read_bytes())
    orig_sys_arc = dat_codec.parse_dat_bytes((game_dir / sys_dat_rel).read_bytes())

    # Preserve already-translated EN NAMELIST.LIS & PROMPT.LST from existing out_dir Sys.DAT (idempotent!).
    sys_overrides: Dict[str, bytes] = {}
    existing_en_sys = out_dir / sys_dat_rel
    if existing_en_sys.is_file():
        en_sys_arc = dat_codec.parse_dat_bytes(existing_en_sys.read_bytes())
        for preserve_name in ("NAMELIST.LIS", "PROMPT.LST"):
            ent = en_sys_arc.get_file(preserve_name)
            if ent is not None:
                sys_overrides[ent.rel_path] = ent.payload

    menus_overrides: Dict[str, bytes] = {}
    localized_by_stem: Dict[str, bytes] = {}
    loose_writes: Dict[str, bytes] = {}
    processed: List[Dict] = []

    # Process DAT entries first so loose Multimedia/menus/*.SF2 reuse the EXACT byte-identical localized blob.
    ordered_entries = sorted(bucket_a, key=lambda it: (0 if it["container"] != "<loose>" else 1, it["entry_path"].lower()))

    for it in ordered_entries:
        c, e_path = it["container"], it["entry_path"]
        stem = Path(e_path).stem.upper()

        if c == menus_dat_rel:
            ent = menus_arc.get_file(e_path)
            if ent is None:
                raise FileNotFoundError(f"Entry {e_path} missing in {c}")
            sf2 = sf2_codec.parse_sf2_bytes(ent.payload)
            localize_single_sf2(sf2, stem)
            packed = sf2_codec.pack_sf2_bytes(sf2)
            menus_overrides[ent.rel_path] = packed
            localized_by_stem[stem] = packed
            processed.append({"container": c, "entry_path": e_path, "stem": stem, "frames": sf2.frame_count, "bytes": len(packed)})
        elif c == sys_dat_rel:
            ent = orig_sys_arc.get_file(e_path)
            if ent is None:
                raise FileNotFoundError(f"Entry {e_path} missing in {c}")
            sf2 = sf2_codec.parse_sf2_bytes(ent.payload)
            localize_single_sf2(sf2, stem)
            packed = sf2_codec.pack_sf2_bytes(sf2)
            sys_overrides[ent.rel_path] = packed
            localized_by_stem[stem] = packed
            processed.append({"container": c, "entry_path": e_path, "stem": stem, "frames": sf2.frame_count, "bytes": len(packed)})
        elif c == "<loose>":
            if stem in localized_by_stem:
                # Byte-identical mirror between menusdir.DAT and loose Multimedia/menus/*.SF2!
                packed = localized_by_stem[stem]
                sf2 = sf2_codec.parse_sf2_bytes(packed)
            else:
                sf2 = sf2_codec.parse_sf2_bytes((game_dir / e_path).read_bytes())
                localize_single_sf2(sf2, stem)
                packed = sf2_codec.pack_sf2_bytes(sf2)
                localized_by_stem[stem] = packed
            loose_writes[e_path] = packed
            processed.append({"container": c, "entry_path": e_path, "stem": stem, "frames": sf2.frame_count, "bytes": len(packed)})
        else:
            raise ValueError(f"Unexpected Bucket-A container: {c!r}")

    classify_assets.write_bytes_atomic(out_dir / menus_dat_rel, dat_codec.pack_dat_bytes(menus_arc, overrides=menus_overrides))
    classify_assets.write_bytes_atomic(out_dir / sys_dat_rel, dat_codec.pack_dat_bytes(orig_sys_arc, overrides=sys_overrides))
    for rel_path, blob in sorted(loose_writes.items()):
        classify_assets.write_bytes_atomic(out_dir / rel_path, blob)

    dumped_frames = 0
    if dump_dir is not None:
        dump_dir.mkdir(parents=True, exist_ok=True)
        repacked_menus = dat_codec.parse_dat_bytes((out_dir / menus_dat_rel).read_bytes())
        repacked_sys = dat_codec.parse_dat_bytes((out_dir / sys_dat_rel).read_bytes())
        dump_manifest = []
        for idx, it in enumerate(bucket_a):
            c, e_path = it["container"], it["entry_path"]
            stem = Path(e_path).stem.upper()
            if c == "<loose>":
                raw = (out_dir / e_path).read_bytes()
                c_tag = "loose"
            elif c == menus_dat_rel:
                raw = repacked_menus.get_file(e_path).payload
                c_tag = "menusdir"
            else:
                raw = repacked_sys.get_file(e_path).payload
                c_tag = "Sys"
            sf2 = sf2_codec.parse_sf2_bytes(raw)
            frames_out = []
            for fi in range(sf2.frame_count):
                im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
                out_png = dump_dir / f"{idx:02d}_{c_tag}_{stem}_f{fi:02d}.png"
                im.save(out_png)
                frames_out.append({"frame": fi, "w": im.width, "h": im.height, "png": str(out_png)})
                dumped_frames += 1
            dump_manifest.append({
                "index": idx,
                "container": c,
                "entry_path": e_path,
                "stem": stem,
                "frame_count": sf2.frame_count,
                "frames": frames_out,
            })
        (dump_dir / "repacked_bucket_a_meta.json").write_text(json.dumps(dump_manifest, indent=2) + "\n", encoding="utf-8")

    return {
        "localized_assets": len(processed),
        "unique_stems": len(localized_by_stem),
        "menusdir_overrides": len(menus_overrides),
        "loose_files_written": len(loose_writes),
        "sys_dat_overrides": sorted(sys_overrides.keys()),
        "dumped_frames": dumped_frames,
    }


def main() -> None:
    import argparse

    ap = argparse.ArgumentParser(description="Localize all 68 hsj Bucket-A .SF2 graphics ZH -> EN.")
    ap.add_argument("--game-dir", type=Path, default=REPO_ROOT / "work" / "hsj" / "game")
    ap.add_argument("--out-dir", type=Path, default=REPO_ROOT / "work" / "hsj" / "game" / "en")
    ap.add_argument("--dump-dir", type=Path, default=None)
    args = ap.parse_args()
    print(json.dumps(localize_all_bucket_a(args.game_dir, args.out_dir, dump_dir=args.dump_dir), indent=2))


if __name__ == "__main__":
    main()
