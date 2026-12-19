"""Deterministic ZH -> EN graphical localization generator for all 81 ychjl Bucket-A .SF2 assets.

Produces RGB555-encoded, lossless-packed `.SF2` files and VFS `.DAT` containers strictly under
`<out_dir>` (typically `work/ychjl/game/en/`), never modifying original Chinese game assets:
  - `multimedia/MenusDir.DAT` (52 Bucket-A `.SF2` localized, including MEN7001, MEN8008, 335 item cards in MEN4010..4014, MEN0001/0003/0009, numerals MEN0028..1029, and MEN9301..9303)
  - `multimedia/menus/men4010.SF2` (1 loose Bucket-A `.SF2`, synchronized byte-identically with MenusDir::MEN4010)
  - `multimedia/fight/ItfDir.DAT` (27 Bucket-A `.SF2` localized, including ITF0021/021, ITF0022/022, ITF0024/024, ITF0400)
  - `multimedia/Sys/Sys.dat` (1 Bucket-A `.SF2` `F-YESNO.SF2` localized + merged EN `NAMELIST.LIS`)
"""

from __future__ import annotations

import functools
import json
import os
import struct
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from tools.ychjl import classify_assets, dat_codec, enc_codec, sf2_codec

REPO_ROOT = Path(__file__).resolve().parents[2]

_FONT_5X7: Dict[str, List[str]] = {
    "A": [".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "B": ["####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."],
    "C": [".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."],
    "D": ["####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."],
    "E": ["#####", "#....", "#....", "####.", "#....", "#....", "#####"],
    "F": ["#####", "#....", "#....", "####.", "#....", "#....", "#...."],
    "G": [".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".###."],
    "H": ["#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "I": ["###..", ".#...", ".#...", ".#...", ".#...", ".#...", "###.."],
    "K": ["#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"],
    "L": ["#....", "#....", "#....", "#....", "#....", "#....", "#####"],
    "M": ["#...#", "##.##", "#.#.#", "#...#", "#...#", "#...#", "#...#"],
    "N": ["#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#", "#...#"],
    "O": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "P": ["####.", "#...#", "#...#", "####.", "#....", "#....", "#...."],
    "R": ["####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"],
    "S": [".####", "#....", "#....", ".###.", "....#", "....#", "####."],
    "T": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
    "U": ["#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "V": ["#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."],
    "W": ["#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"],
    "X": ["#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"],
    "Y": ["#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."],
    " ": [".....", ".....", ".....", ".....", ".....", ".....", "....."],
}

_FONT_4X6: Dict[str, List[str]] = {
    "A": [".##.", "#..#", "####", "#..#", "#..#", "#..#"],
    "B": ["###.", "#..#", "###.", "#..#", "#..#", "###."],
    "C": [".###", "#...", "#...", "#...", "#...", ".###"],
    "D": ["###.", "#..#", "#..#", "#..#", "#..#", "###."],
    "E": ["####", "#...", "###.", "#...", "#...", "####"],
    "F": ["####", "#...", "###.", "#...", "#...", "#..."],
    "G": [".###", "#...", "#.##", "#..#", "#..#", ".##."],
    "H": ["#..#", "#..#", "####", "#..#", "#..#", "#..#"],
    "I": ["###.", ".#..", ".#..", ".#..", ".#..", "###."],
    "K": ["#..#", "#.#.", "##..", "#.#.", "#..#", "#..#"],
    "L": ["#...", "#...", "#...", "#...", "#...", "####"],
    "M": ["#..#", "####", "#..#", "#..#", "#..#", "#..#"],
    "N": ["#..#", "##.#", "#.##", "#..#", "#..#", "#..#"],
    "O": [".##.", "#..#", "#..#", "#..#", "#..#", ".##."],
    "P": ["###.", "#..#", "###.", "#...", "#...", "#..."],
    "R": ["###.", "#..#", "###.", "#.#.", "#..#", "#..#"],
    "S": [".###", "#...", ".##.", "...#", "...#", "###."],
    "T": ["###.", ".#..", ".#..", ".#..", ".#..", ".#.."],
    "U": ["#..#", "#..#", "#..#", "#..#", "#..#", ".##."],
    "V": ["#..#", "#..#", "#..#", "#..#", ".##.", ".##."],
    "X": ["#..#", "#..#", ".##.", ".##.", "#..#", "#..#"],
    "Y": ["#..#", "#..#", ".##.", ".#..", ".#..", ".#.."],
    " ": ["....", "....", "....", "....", "....", "...."],
}

INK_DARK = (48, 22, 10, 255)
INK_BROWN = (82, 42, 18, 255)
INK_RED = (160, 28, 16, 255)
INK_TEAL = (24, 118, 72, 255)
INK_GOLD = (224, 194, 122, 255)
INK_CREAM = (248, 240, 210, 255)
INK_OUTLINE = (36, 18, 8, 255)

PARTY_NAMES_FULL = ["Xiahou Yi", "Bing Li", "Feng Lingsheng", "Murong Xuanji", "Gulund", "Ge Yunyi", "Huo Yong"]
PARTY_NAMES_SHORT = ["Xiahou Yi", "Bing Li", "Lingsheng", "Xuanji", "Gulund", "Ge Yunyi", "Huo Yong"]
UNMAPPED_ITEM_NAMES: Dict[Tuple[str, int], str] = {("MEN4013", 35): "Water Mirror"}


@functools.lru_cache(maxsize=64)
def _load_serif_font(size: int, bold: bool = True) -> ImageFont.FreeTypeFont:
    candidates = (
        [r"C:\Windows\Fonts\palab.ttf", r"C:\Windows\Fonts\constanb.ttf", r"C:\Windows\Fonts\georgiab.ttf", r"C:\Windows\Fonts\timesbd.ttf"]
        if bold
        else [r"C:\Windows\Fonts\pala.ttf", r"C:\Windows\Fonts\constan.ttf", r"C:\Windows\Fonts\georgia.ttf", r"C:\Windows\Fonts\times.ttf"]
    )
    for c in candidates:
        if Path(c).exists():
            return ImageFont.truetype(c, size=size)
    raise FileNotFoundError(f"No serif TrueType font found among: {candidates}")


@functools.lru_cache(maxsize=32)
def _load_sans_font(size: int, bold: bool = True) -> ImageFont.FreeTypeFont:
    candidates = (
        [r"C:\Windows\Fonts\arialbd.ttf", r"C:\Windows\Fonts\segoeuib.ttf", r"C:\Windows\Fonts\tahomabd.ttf"]
        if bold
        else [r"C:\Windows\Fonts\arial.ttf", r"C:\Windows\Fonts\segoeui.ttf", r"C:\Windows\Fonts\tahoma.ttf"]
    )
    for c in candidates:
        if Path(c).exists():
            return ImageFont.truetype(c, size=size)
    return _load_serif_font(size, bold=bold)


def _inpaint_harmonic(rgba: np.ndarray, mask: np.ndarray, iterations: int = 90) -> np.ndarray:
    """Smooth harmonic diffusion inpainting strictly inside boolean `mask`, leaving outside untouched."""
    out = rgba.copy()
    if not mask.any():
        return out
    ys, xs = np.where(mask)
    y0, y1 = max(0, int(ys.min()) - 3), min(rgba.shape[0], int(ys.max()) + 4)
    x0, x1 = max(0, int(xs.min()) - 3), min(rgba.shape[1], int(xs.max()) + 4)

    sub_m = mask[y0:y1, x0:x1]
    sub_rgb = out[y0:y1, x0:x1, :3].astype(np.float32)
    known = (~sub_m) & (out[y0:y1, x0:x1, 3] >= 128)
    init_col = sub_rgb[known].mean(axis=0) if known.any() else np.array([216.0, 196.0, 152.0], dtype=np.float32)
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
    arr: np.ndarray, x0: int, y0: int, x1: int, y1: int, lum_thresh: int = 168, dilate: int = 1, iterations: int = 70
) -> np.ndarray:
    h, w = arr.shape[:2]
    xa, xb = max(0, x0), min(w, x1)
    ya, yb = max(0, y0), min(h, y1)
    sub = arr[ya:yb, xa:xb]
    lum = 0.299 * sub[:, :, 0] + 0.587 * sub[:, :, 1] + 0.114 * sub[:, :, 2]
    ink = (sub[:, :, 3] >= 128) & (lum < lum_thresh)
    if dilate > 0 and ink.any():
        d = ink.copy()
        for dy in range(-dilate, dilate + 1):
            for dx in range(-dilate, dilate + 1):
                if dy == 0 and dx == 0:
                    continue
                sh = np.roll(np.roll(ink, dy, axis=0), dx, axis=1)
                if dy > 0:
                    sh[:dy, :] = False
                elif dy < 0:
                    sh[dy:, :] = False
                if dx > 0:
                    sh[:, :dx] = False
                elif dx < 0:
                    sh[:, dx:] = False
                d |= sh
        ink = d
    m = np.zeros((h, w), dtype=bool)
    m[ya:yb, xa:xb] = ink
    return _inpaint_harmonic(arr, m, iterations=iterations)


def _draw_pixel_text(
    arr: np.ndarray,
    text: str,
    cx: int,
    cy: int,
    color: Tuple[int, int, int, int] = INK_DARK,
    compact: bool = False,
    spacing: int = 1,
    shadow_color: Optional[Tuple[int, int, int, int]] = None,
) -> None:
    font = _FONT_4X6 if compact else _FONT_5X7
    glyph_h = 6 if compact else 7
    glyphs = []
    for ch in text.upper():
        g = font.get(ch, font[" "])
        gw = 3 if ch == "I" else len(g[0])
        glyphs.append((g, gw))

    total_w = sum(gw for _, gw in glyphs) + spacing * max(0, len(glyphs) - 1)
    x0 = cx - total_w // 2
    y0 = cy - glyph_h // 2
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
    text: str, max_w: int, max_h: int, max_size: int = 18, min_size: int = 8, bold: bool = True, sans: bool = False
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
    max_size: int = 16,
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
    max_size: int = 13,
    min_size: int = 8,
    bold: bool = True,
    outline: Optional[Tuple[int, int, int, int]] = None,
    outline_w: int = 1,
    shadow: Optional[Tuple[int, int, int, int]] = None,
    angle: int = 90,
) -> None:
    x0, y0, x1, y1 = box
    bw, bh = max(1, x1 - x0), max(1, y1 - y0)
    font = _fit_font(text, bh - 2, bw - 2, max_size=max_size, min_size=min_size, bold=bold)
    tmp = Image.new("RGBA", (bh + 8, bw + 8), (0, 0, 0, 0))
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


def _render_glow_pill_tab(orig_im: Image.Image, label: str) -> Image.Image:
    w, h = orig_im.size
    orig_a = np.asarray(orig_im.convert("RGBA"))[:, :, 3]
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    cx, cy = (w - 1) / 2.0, (h - 1) / 2.0
    rx, ry = max(1.0, w * 0.48), max(1.0, h * 0.46)
    dist = np.sqrt(((xx - cx) / rx) ** 2 + ((yy - cy) / ry) ** 2)
    # Match the original opaque silhouette (93-96% opaque dark mask) so active tabs completely cover base labels.
    mask = (orig_a > 0) if (orig_a > 0).mean() >= 0.50 else (dist <= 1.0)
    glow = np.clip(1.0 - dist / 0.90, 0.0, 1.0) ** 1.6
    arr = np.zeros((h, w, 4), dtype=np.uint8)
    arr[:, :, 0] = np.clip(12 + glow * 96, 0, 255).astype(np.uint8)
    arr[:, :, 1] = np.clip(10 + glow * 80, 0, 255).astype(np.uint8)
    arr[:, :, 2] = np.clip(8 + glow * 40, 0, 255).astype(np.uint8)
    arr[:, :, 3] = np.where(mask, 255, 0).astype(np.uint8)
    out = Image.fromarray(arr, "RGBA")
    _draw_text_centered(out, label, (2, 2, w - 2, h - 2), color=INK_CREAM, max_size=13, min_size=9, bold=True, outline=(24, 14, 6, 255), outline_w=1)
    return out


def _render_transparent_tab_label(size: Tuple[int, int], label: str) -> Image.Image:
    w, h = size
    im = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    _draw_text_centered(im, label, (1, 0, w - 1, h), color=INK_GOLD, max_size=13, min_size=9, bold=True, outline=INK_OUTLINE, outline_w=1)
    return im


def _replace_panel_labels(orig_im: Image.Image, specs: Sequence[Tuple[Tuple[int, int, int, int], str, dict]]) -> Image.Image:
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    for (x0, y0, x1, y1), _text, opts in specs:
        mode = opts.get("erase", "rect")
        if mode == "dark":
            arr = _inpaint_dark_in_rect(arr, x0, y0, x1, y1, lum_thresh=opts.get("lum", 170), dilate=opts.get("dilate", 1))
        elif mode == "fill":
            arr[y0:y1, x0:x1] = opts["fill_color"]
        elif mode == "clear":
            arr[y0:y1, x0:x1] = (0, 0, 0, 0)
        elif mode != "none":
            arr = _inpaint_rect(arr, x0, y0, x1, y1, iterations=opts.get("iters", 80))

    im = Image.fromarray(arr, "RGBA")
    for box, text, opts in specs:
        if not text:
            continue
        draw_box = opts.get("draw_box", box)
        if opts.get("pixel"):
            arr2 = np.asarray(im).copy()
            _draw_pixel_text(
                arr2, text, (draw_box[0] + draw_box[2]) // 2, (draw_box[1] + draw_box[3]) // 2,
                color=opts.get("color", INK_DARK), compact=opts.get("compact", False),
                spacing=opts.get("spacing", 1), shadow_color=opts.get("shadow"),
            )
            im = Image.fromarray(arr2, "RGBA")
        elif opts.get("vertical"):
            _draw_rotated_vertical_text(
                im, text, draw_box, color=opts.get("color", INK_DARK), max_size=opts.get("max_size", 13),
                min_size=opts.get("min_size", 8), bold=opts.get("bold", True), outline=opts.get("outline"),
                outline_w=opts.get("outline_w", 1), shadow=opts.get("shadow"), angle=opts.get("angle", 90),
            )
        else:
            _draw_text_centered(
                im, text, draw_box, color=opts.get("color", INK_DARK), max_size=opts.get("max_size", 15),
                min_size=opts.get("min_size", 8), bold=opts.get("bold", True), sans=opts.get("sans", False),
                outline=opts.get("outline"), outline_w=opts.get("outline_w", 1), shadow=opts.get("shadow"),
                align=opts.get("align", "center"),
            )
    return im


def _load_ail2_en_names(en_dir: Path) -> Dict[int, str]:
    en_ail2 = en_dir / "multimedia" / "public" / "Ail2.ENC"
    if not en_ail2.is_file():
        raise FileNotFoundError(f"Translated Ail2.ENC not found: {en_ail2}")
    raw = enc_codec.decode_enc_bytes(en_ail2.read_bytes())
    stride = 926
    names: Dict[int, str] = {}
    for i in range(len(raw) // stride):
        name = raw[i * stride : i * stride + 20].split(b"\x00", 1)[0].decode("ascii", errors="ignore").strip()
        if name:
            names[i] = name
    return names


def _sf2_frame_to_anim_map(sf2: sf2_codec.Sf2File) -> Dict[int, List[int]]:
    n_anim = sf2.anim_count
    if n_anim == 0 or len(sf2.anim_section_raw) < n_anim * 4:
        return {}
    offs = struct.unpack_from(f"<{n_anim}I", sf2.anim_section_raw, 0)
    f_to_a: Dict[int, List[int]] = {}
    for ai, off in enumerate(offs):
        rel = off - sf2_codec.SF2_HEADER_SIZE
        if rel < 0 or rel + 0x60 > len(sf2.anim_section_raw):
            continue
        if struct.unpack_from("<H", sf2.anim_section_raw, rel + 0x54)[0] > 0:
            fi = struct.unpack_from("<H", sf2.anim_section_raw, rel + 0x5E)[0]
            f_to_a.setdefault(fi, []).append(ai)
    return f_to_a


def _localize_item_cards_sf2(sf2: sf2_codec.Sf2File, stem: str, blank_card_rgba: np.ndarray, ail2_names: Dict[int, str]) -> None:
    base_id = int(stem[-1]) * 100
    f_to_a = _sf2_frame_to_anim_map(sf2)
    for fi in range(sf2.frame_count):
        if stem == "MEN4010" and fi == 83:
            continue
        ais = f_to_a.get(fi, [])
        en_name = UNMAPPED_ITEM_NAMES.get((stem, fi), "")
        if not en_name:
            for a in ais:
                cand = ail2_names.get(base_id + a)
                if cand:
                    en_name = cand
                    break
        if not en_name:
            raise ValueError(f"Missing EN item name for {stem} frame {fi} (anims={ais})")
        arr = np.asarray(sf2_codec.decode_sf2_frame_rgba(sf2, fi).convert("RGBA")).copy()
        arr[14:166, 15:35] = blank_card_rgba[14:166, 15:35]
        im = Image.fromarray(arr, "RGBA")
        _draw_text_centered(im, en_name, (22, 6, 160, 19), color=INK_DARK, max_size=12, min_size=8, bold=True)
        sf2_codec.replace_sf2_frame_rgba(sf2, fi, im)


def _localize_men9300(orig_im: Image.Image) -> Image.Image:
    arr = np.asarray(orig_im.convert("RGBA")).copy()
    h, w = arr.shape[:2]
    roi_t = arr[46:168, 124:518]
    r, g, b = roi_t[:, :, 0].astype(np.int16), roi_t[:, :, 1].astype(np.int16), roi_t[:, :, 2].astype(np.int16)
    tmask = np.zeros((h, w), dtype=bool)
    sub_m = ((r > 110) & ((r - g) > 38) & ((r - b) > 38)) | ((r > 195) & (g > 195) & (b > 195))
    for _ in range(3):
        d = sub_m.copy()
        d[1:, :] |= sub_m[:-1, :]
        d[:-1, :] |= sub_m[1:, :]
        d[:, 1:] |= sub_m[:, :-1]
        d[:, :-1] |= sub_m[:, 1:]
        sub_m = d
    tmask[46:168, 124:518] = sub_m
    # Also strip any stray bright/red title strokes peeking above y=46 inside x=115..525
    top_r = arr[10:46, 115:525]
    tr, tg, tb = top_r[:, :, 0].astype(np.int16), top_r[:, :, 1].astype(np.int16), top_r[:, :, 2].astype(np.int16)
    tmask[10:46, 115:525] = ((tr > 110) & ((tr - tg) > 35) & ((tr - tb) > 35)) | ((tr > 190) & (tg > 190) & (tb > 190))

    roi_s = arr[184:268, 202:438]
    rs, gs, bs = roi_s[:, :, 0].astype(np.int16), roi_s[:, :, 1].astype(np.int16), roi_s[:, :, 2].astype(np.int16)
    sm = (rs > 168) & (gs > 170) & (bs > 178)
    for _ in range(2):
        d = sm.copy()
        d[1:, :] |= sm[:-1, :]
        d[:-1, :] |= sm[1:, :]
        d[:, 1:] |= sm[:, :-1]
        d[:, :-1] |= sm[:, 1:]
        sm = d
    tmask[184:268, 202:438] |= sm
    tmask[460:476, 104:544] = True

    arr = _inpaint_harmonic(arr, tmask, iterations=120)
    im = Image.fromarray(arr, "RGBA")
    banner = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    bdr = ImageDraw.Draw(banner)
    bdr.rounded_rectangle([42, 46, 598, 168], radius=10, fill=(14, 18, 34, 188), outline=(188, 152, 84, 235), width=2)
    bdr.rounded_rectangle([46, 50, 594, 164], radius=8, fill=None, outline=(92, 72, 36, 200), width=1)
    bdr.rounded_rectangle([118, 182, 522, 264], radius=8, fill=(14, 18, 34, 196), outline=(168, 140, 88, 220), width=1)
    im = Image.alpha_composite(im, banner)

    _draw_text_centered(im, "GHOSTLY UNDERWORLD", (56, 52, 584, 108), color=(196, 28, 24, 255), max_size=40, min_size=26, bold=True, outline=(248, 236, 206, 255), outline_w=2, shadow=(12, 8, 12, 255))
    _draw_text_centered(im, "CASTLE", (120, 106, 520, 162), color=(196, 28, 24, 255), max_size=44, min_size=28, bold=True, outline=(248, 236, 206, 255), outline_w=2, shadow=(12, 8, 12, 255))
    _draw_text_centered(im, "TIANDI JIE PREQUEL", (132, 188, 508, 224), color=(246, 244, 234, 255), max_size=22, min_size=14, bold=True, outline=(18, 26, 52, 255), outline_w=2, shadow=(8, 10, 20, 255))
    _draw_text_centered(im, "Chronicle of the Phantom Sword", (132, 224, 508, 258), color=(232, 220, 184, 255), max_size=19, min_size=13, bold=True, outline=(16, 22, 44, 255), outline_w=2, shadow=(8, 10, 20, 255))
    _draw_text_centered(im, "COPYRIGHT 2001 DYNASTY INTERNATIONAL INFORMATION CO., LTD.", (60, 459, 580, 476), color=(226, 228, 236, 255), max_size=11, min_size=9, bold=False, sans=True)
    return im


def _localize_equipment_stats_panel(orig_im: Image.Image, variant: str) -> Image.Image:
    if variant == "men3004":
        return _replace_panel_labels(orig_im, [
            ((30, 35, 72, 57), "Weapon", {"max_size": 12, "color": INK_BROWN, "align": "left"}),
            ((30, 69, 72, 91), "Armor", {"max_size": 12, "color": INK_BROWN, "align": "left"}),
            ((30, 103, 73, 125), "Relic", {"max_size": 12, "color": INK_BROWN, "align": "left"}),
            ((14, 151, 68, 176), "Stats", {"erase": "dark", "lum": 172, "dilate": 2, "max_size": 13, "color": INK_DARK, "align": "left"}),
            ((14, 178, 56, 202), "ATK", {"erase": "dark", "lum": 172, "dilate": 2, "max_size": 12, "color": INK_BROWN, "align": "left"}),
            ((14, 204, 56, 228), "DEF", {"erase": "dark", "lum": 172, "dilate": 2, "max_size": 12, "color": INK_BROWN, "align": "left"}),
            ((14, 230, 56, 254), "HIT", {"erase": "dark", "lum": 172, "dilate": 2, "max_size": 12, "color": INK_BROWN, "align": "left"}),
            ((14, 256, 56, 279), "EVA", {"erase": "dark", "lum": 172, "dilate": 2, "max_size": 12, "color": INK_BROWN, "align": "left"}),
        ])
    if variant == "itf040":
        return _replace_panel_labels(orig_im, [
            ((12, 37, 56, 58), "Weapon", {"max_size": 12, "color": INK_DARK, "align": "left"}),
            ((12, 72, 56, 93), "Armor", {"max_size": 12, "color": INK_DARK, "align": "left"}),
            ((12, 105, 56, 126), "Relic", {"max_size": 12, "color": INK_DARK, "align": "left"}),
            ((12, 141, 56, 162), "Stats", {"max_size": 12, "color": INK_DARK, "align": "left"}),
            ((32, 169, 78, 190), "Attack", {"max_size": 12, "color": INK_BROWN}),
            ((32, 194, 78, 215), "Defense", {"max_size": 11, "color": INK_BROWN}),
            ((32, 220, 78, 241), "Hit", {"max_size": 12, "color": INK_BROWN}),
            ((32, 246, 78, 267), "Evade", {"max_size": 12, "color": INK_BROWN}),
        ])
    return _replace_panel_labels(orig_im, [
        ((16, 38, 60, 59), "Weapon", {"max_size": 12, "color": INK_DARK, "align": "left"}),
        ((16, 73, 60, 94), "Armor", {"max_size": 12, "color": INK_DARK, "align": "left"}),
        ((16, 106, 60, 127), "Relic", {"max_size": 12, "color": INK_DARK, "align": "left"}),
        ((16, 142, 62, 163), "Stats", {"max_size": 12, "color": INK_DARK, "align": "left"}),
        ((66, 171, 114, 192), "Attack", {"max_size": 12, "color": INK_BROWN}),
        ((66, 197, 114, 218), "Defense", {"max_size": 11, "color": INK_BROWN}),
        ((66, 222, 114, 243), "Hit", {"max_size": 12, "color": INK_BROWN}),
        ((66, 249, 114, 270), "Evade", {"max_size": 12, "color": INK_BROWN}),
    ])


def _localize_save_slot_card(orig_im: Image.Image, is_empty: bool, is_men9304: bool = False) -> Image.Image:
    if is_empty:
        box = (244, 30, 342, 64) if is_men9304 else (254, 30, 352, 64)
        return _replace_panel_labels(orig_im, [(box, "Empty Slot", {"max_size": 16, "color": INK_DARK})])
    top_y0 = 23 if is_men9304 else 30
    top_y1 = 48 if is_men9304 else 49
    lv_box = (424, top_y0, 463, top_y1) if is_men9304 else (454, top_y0, 494, top_y1)
    return _replace_panel_labels(orig_im, [
        ((206, top_y0, 244, top_y1), "Place", {"max_size": 13, "color": INK_DARK}),
        (lv_box, "LV", {"max_size": 13, "color": INK_DARK}),
        ((206, 62, 244, 81), "Date", {"max_size": 13, "color": INK_DARK}),
        ((291, 62, 308, 81), "/", {"max_size": 13, "color": INK_DARK}),
        ((341, 62, 357, 81), "/", {"max_size": 13, "color": INK_DARK}),
        ((391, 62, 408, 81), "", {}),
        ((424, 62, 463, 81), "Time", {"max_size": 13, "color": INK_DARK}),
    ])


def _localize_qty_dialog(orig_im: Image.Image, fi: int, has_coin: bool) -> Image.Image:
    dx = 6 if has_coin else 0
    dy = -2 if has_coin else 0
    confirm_lbl = "Sell" if fi in (0, 1) else "Buy"
    return _replace_panel_labels(orig_im, [
        ((46 + dx, 13 + dy, 174 + dx, 37 + dy), "Owned:", {"max_size": 14, "color": INK_DARK, "align": "right"}),
        ((210 + dx, 13 + dy, 234 + dx, 37 + dy), "", {}),
        ((48 + dx, 76, 138 + dx, 99), confirm_lbl, {"erase": "dark", "max_size": 14, "color": INK_DARK, "lum": 176, "dilate": 2}),
        ((170 + dx, 76, 242 + dx, 99), "Cancel", {"erase": "dark", "max_size": 14, "color": INK_DARK, "lum": 176, "dilate": 2}),
    ])


def _localize_category_bar_sf2(sf2: sf2_codec.Sf2File, has_right_arrow: bool) -> None:
    f0 = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
    w0, h0 = f0.size
    out0 = Image.new("RGBA", (w0, h0), (0, 0, 0, 0))
    if has_right_arrow:
        arr0 = np.asarray(f0)
        arr_out = np.zeros_like(arr0)
        arr_out[:, 356:] = arr0[:, 356:]
        out0 = Image.fromarray(arr_out, "RGBA")
    for box, lbl in [((0, 0, 44, h0), "Stash"), ((62, 0, 108, h0), "Misc"), ((124, 0, 170, h0), "Relic"), ((185, 0, 230, h0), "Armor"), ((246, 0, 291, h0), "Arms"), ((306, 0, 352, h0), "Items")]:
        _draw_text_centered(out0, lbl, box, color=INK_GOLD, max_size=12, min_size=9, bold=True, outline=INK_OUTLINE, outline_w=1)
    sf2_codec.replace_sf2_frame_rgba(sf2, 0, out0)
    for idx, lbl in enumerate(["Items", "Arms", "Armor", "Relic", "Misc", "Stash"]):
        sf2_codec.replace_sf2_frame_rgba(sf2, 2 + idx, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, 2 + idx), lbl))


def localize_single_sf2(sf2: sf2_codec.Sf2File, stem: str, blank_card_rgba: Optional[np.ndarray] = None, ail2_names: Optional[Dict[int, str]] = None) -> None:
    s = stem.upper()
    if s in {"MEN4010", "MEN4011", "MEN4012", "MEN4013", "MEN4014"}:
        if blank_card_rgba is None or ail2_names is None:
            raise ValueError(f"{s} requires blank_card_rgba and ail2_names")
        _localize_item_cards_sf2(sf2, s, blank_card_rgba, ail2_names)
        return
    if s == "F-YESNO":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((36, 18, 88, 39), "Yes", {"erase": "dark", "max_size": 15, "color": INK_DARK, "lum": 150}),
                ((36, 45, 88, 66), "No", {"erase": "dark", "max_size": 15, "color": INK_DARK, "lum": 150}),
            ]))
        return
    if s in {"ITF0003", "ITF003"}:
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [
            ((48, 0, 78, 14), "LV", {"erase": "clear", "color": INK_CREAM, "max_size": 12, "outline": INK_OUTLINE, "outline_w": 1}),
        ]))
        return
    if s in {"ITF0020", "ITF020", "ITF025"}:
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _render_transparent_tab_label(sf2_codec.decode_sf2_frame_rgba(sf2, 0).size, "Attack"))
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, 1), "Attack"))
        return
    if s in {"ITF0021", "ITF021", "ITF0022", "ITF022", "ITF0024", "ITF024"}:
        lbl = {"ITF0021": "Items", "ITF021": "Items", "ITF0022": "Skills", "ITF022": "Skills", "ITF0024": "Flee", "ITF024": "Flee"}[s]
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _render_transparent_tab_label(sf2_codec.decode_sf2_frame_rgba(sf2, 1).size, lbl))
        sf2_codec.replace_sf2_frame_rgba(sf2, 2, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, 2), lbl))
        return
    if s in {"ITF0023", "ITF023"}:
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _render_transparent_tab_label(sf2_codec.decode_sf2_frame_rgba(sf2, 0).size, "Stats"))
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, 1), "Stats"))
        return
    if s == "ITF0025":
        rows = [((22, 26, 85, 49), "Attack"), ((22, 56, 85, 79), "Items"), ((22, 87, 85, 110), "Skills"), ((22, 118, 85, 141), "Status"), ((22, 148, 85, 171), "Defend"), ((22, 178, 85, 201), "Flee")]
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [(b, t, {"max_size": 14, "color": INK_DARK}) for b, t in rows]))
        return
    if s == "ITF0027":
        for fi, lbl in enumerate(["Attack", "Skills"]):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [((2, 1, 41, 19), lbl, {"max_size": 12, "color": INK_BROWN})]))
        return
    if s == "ITF0028":
        elems = [((113, 38, 131, 51), "FR"), ((113, 55, 131, 68), "IC"), ((113, 72, 131, 85), "LT"), ((113, 89, 131, 102), "LG"), ((166, 38, 184, 51), "DK"), ((166, 55, 184, 68), "TR"), ((166, 72, 184, 85), "PR"), ((166, 89, 184, 102), "AR")]
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [(b, t, {"pixel": True, "compact": True, "color": INK_DARK}) for b, t in elems]))
        return
    if s == "ITF0030":
        rows = [((30, 27, 76, 48), "Items"), ((30, 56, 76, 78), "Arms"), ((30, 87, 76, 109), "Misc"), ((30, 118, 76, 140), "Stash")]
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [(b, t, {"erase": "dark", "max_size": 13, "color": INK_DARK, "lum": 155}) for b, t in rows]))
        return
    if s == "ITF0050":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _localize_equipment_stats_panel(sf2_codec.decode_sf2_frame_rgba(sf2, 0), "itf0050"))
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 1), [
            ((114, 31, 154, 51), "LV", {"max_size": 13, "color": INK_DARK}),
            ((116, 55, 144, 81), "HP", {"max_size": 13, "color": INK_RED}),
            ((116, 84, 144, 110), "MP", {"max_size": 13, "color": INK_TEAL}),
            ((17, 120, 57, 139), "EXP", {"max_size": 12, "color": INK_DARK}),
            ((24, 152, 46, 173), "FR", {"pixel": True, "color": INK_DARK}),
            ((24, 174, 46, 195), "IC", {"pixel": True, "color": INK_DARK}),
            ((24, 196, 46, 217), "LT", {"pixel": True, "color": INK_DARK}),
            ((24, 217, 46, 238), "LG", {"pixel": True, "color": INK_DARK}),
            ((127, 152, 150, 173), "DK", {"pixel": True, "color": INK_DARK}),
            ((127, 174, 150, 195), "TR", {"pixel": True, "color": INK_DARK}),
            ((127, 196, 150, 217), "PR", {"pixel": True, "color": INK_DARK}),
            ((127, 217, 150, 238), "AR", {"pixel": True, "color": INK_DARK}),
        ]))
        return
    if s in {"ITF0053", "ITF053"}:
        for fi, name in enumerate(PARTY_NAMES_SHORT):
            arr = np.asarray(sf2_codec.decode_sf2_frame_rgba(sf2, fi).convert("RGBA")).copy()
            bg = tuple(int(np.median(arr[0:3, :, c])) for c in range(3)) + (255,)
            arr[:, :] = bg
            out = Image.fromarray(arr, "RGBA")
            _draw_rotated_vertical_text(out, name, (1, 2, out.width - 1, out.height - 2), color=INK_DARK, max_size=13, min_size=9)
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, out)
        return
    if s == "ITF030":
        for nf, hf, lbl in [(0, 1, "Items"), (2, 3, "Gear"), (4, 5, "Relic"), (6, 7, "Stash")]:
            sf2_codec.replace_sf2_frame_rgba(sf2, nf, _render_transparent_tab_label(sf2_codec.decode_sf2_frame_rgba(sf2, nf).size, lbl))
            sf2_codec.replace_sf2_frame_rgba(sf2, hf, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, hf), lbl))
        f8 = sf2_codec.decode_sf2_frame_rgba(sf2, 8)
        out8 = Image.new("RGBA", f8.size, (0, 0, 0, 0))
        for box, lbl in [((0, 0, 44, f8.height), "Stash"), ((59, 0, 103, f8.height), "Relic"), ((120, 0, 164, f8.height), "Gear"), ((180, 0, 222, f8.height), "Items")]:
            _draw_text_centered(out8, lbl, box, color=INK_GOLD, max_size=12, min_size=9, bold=True, outline=INK_OUTLINE, outline_w=1)
        sf2_codec.replace_sf2_frame_rgba(sf2, 8, out8)
        return
    if s == "ITF036":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((30, 12, 132, 36), "Use Item?", {"max_size": 15, "color": INK_DARK}),
                ((56, 44, 106, 65), "Yes", {"erase": "dark", "max_size": 14, "color": INK_DARK, "lum": 150}),
                ((56, 71, 106, 92), "No", {"erase": "dark", "max_size": 14, "color": INK_DARK, "lum": 150}),
            ]))
        return
    if s == "ITF040":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _localize_equipment_stats_panel(sf2_codec.decode_sf2_frame_rgba(sf2, 0), "itf040"))
        return
    if s == "ITF050":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [
            ((112, 30, 152, 50), "LV", {"max_size": 13, "color": INK_DARK}),
            ((114, 54, 142, 80), "HP", {"max_size": 13, "color": INK_RED}),
            ((114, 83, 142, 109), "MP", {"max_size": 13, "color": INK_TEAL}),
            ((15, 119, 55, 138), "EXP", {"max_size": 12, "color": INK_DARK}),
        ]))
        return
    if s == "ITF0400":
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 1), [
            ((114, 30, 169, 52), "Level", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_DARK, "align": "left"}),
            ((113, 54, 144, 81), "HP", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_RED}),
            ((113, 83, 144, 110), "MP", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_TEAL}),
            ((16, 118, 72, 140), "EXP", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_DARK, "align": "left"}),
        ]))
        return
    if s == "ITF502":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((30, 27, 76, 49), "Magic", {"erase": "dark", "max_size": 14, "color": INK_DARK, "lum": 155}),
                ((30, 56, 76, 78), "Arts", {"erase": "dark", "max_size": 14, "color": INK_DARK, "lum": 155}),
            ]))
        return
    if s == "ITF503":
        for fi, lbl in enumerate(["Magic", "Arts"]):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [((2, 1, 41, 19), lbl, {"max_size": 12, "color": INK_BROWN})]))
        return
    if s == "MEN0001":
        # Camp Menu shell: f1 (65x70) has baked CJK "位階" in top-left (0,0,26,15) over transparent bg; keep bars & f0/f2/f3/f4 intact.
        if sf2.frame_count > 1:
            im1 = sf2_codec.decode_sf2_frame_rgba(sf2, 1)
            arr1 = np.asarray(im1.convert("RGBA")).copy()
            arr1[0:15, 0:26] = (0, 0, 0, 0)
            out1 = Image.fromarray(arr1, "RGBA")
            _draw_text_centered(
                out1,
                "LV",
                (0, 0, 25, 14),
                color=(212, 184, 134, 255),
                max_size=12,
                min_size=9,
                bold=True,
                outline=(48, 24, 12, 255),
                outline_w=1,
            )
            sf2_codec.replace_sf2_frame_rgba(sf2, 1, out1)
        return
    if s in {"MEN0003", "MEN0009"}:
        # Top Camp Menu bar: f0=bar bg (keep), f1=8 idle tabs on 64px pitch + return icon (keep x>=500),
        # f2..fN=individual highlighted glow pill tabs (except return icon frame f9 in MEN0003 / f8 in MEN0009).
        tabs = ["Status", "Items", "Arts", "Equip", "Souls", "Form", "Codex", "System"]
        f1 = sf2_codec.decode_sf2_frame_rgba(sf2, 1)
        arr1 = np.asarray(f1.convert("RGBA")).copy()
        arr1[:, :500] = (0, 0, 0, 0)  # preserve return arrow icon at x>=500 verbatim
        out1 = Image.fromarray(arr1, "RGBA")
        for idx, lbl in enumerate(tabs):
            dimmed = (s == "MEN0009" and idx == 6)
            col = (128, 114, 92, 255) if dimmed else INK_GOLD
            _draw_text_centered(
                out1,
                lbl,
                (idx * 64, 0, idx * 64 + 48, out1.height),
                color=col,
                max_size=13,
                min_size=9,
                bold=True,
                outline=INK_OUTLINE,
                outline_w=1,
            )
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, out1)
        hl_map = (
            {2: "Status", 3: "Items", 4: "Arts", 5: "Equip", 6: "Souls", 7: "Form", 8: "Codex", 10: "System"}
            if s == "MEN0003"
            else {2: "Status", 3: "Items", 4: "Arts", 5: "Equip", 6: "Souls", 7: "Form", 9: "System"}
        )
        for fi, lbl in hl_map.items():
            if fi < sf2.frame_count:
                sf2_codec.replace_sf2_frame_rgba(sf2, fi, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, fi), lbl))
        return
    if s in {"MEN0028", "MEN0029", "MEN1016", "MEN1017", "MEN1018", "MEN1019", "MEN1026", "MEN1027", "MEN1028", "MEN1029"}:
        # Chinese numeral sprite sheets -> crisp Arabic digits 0..9 preserving exact color, frame order & non-digit icons (?, ▲, ▼).
        digit_frames: Dict[int, str]
        if s in {"MEN0028", "MEN0029", "MEN1016"}:
            digit_frames = {**{i: str(i + 1) for i in range(9)}, 10: "0"}
        elif s == "MEN1019":
            digit_frames = {0: "0", **{i + 1: str(i + 1) for i in range(9)}}
        else:
            digit_frames = {**{i: str(i + 1) for i in range(9)}, 9: "0"}
        # Measure representative ink color from a dense digit frame (e.g. "5" = frame 4)
        sample_fi = 5 if s == "MEN1019" else 4
        s_arr = np.asarray(sf2_codec.decode_sf2_frame_rgba(sf2, sample_fi).convert("RGBA"))
        s_mask = s_arr[:, :, 3] >= 128
        if s_mask.any():
            mean_rgb = tuple(int(round(v)) for v in s_arr[s_mask, :3].mean(axis=0))
        else:
            mean_rgb = (212, 180, 134)
        ink_col = (mean_rgb[0], mean_rgb[1], mean_rgb[2], 255)
        luma = 0.299 * mean_rgb[0] + 0.587 * mean_rgb[1] + 0.114 * mean_rgb[2]
        outline_col = (34, 20, 10, 255) if luma >= 140 else None
        cw = max(8, int(sf2.canvas_w))
        ch = max(10, int(sf2.canvas_h))
        # Fit one uniform font & shared baseline across 0..9 so adjacent digits never stagger vertically.
        dig_font = _fit_font("8", max(1, cw - 1), max(1, ch - 1), max_size=max(9, ch - 1), min_size=8, bold=True, sans=True)
        probe_dr = ImageDraw.Draw(Image.new("RGBA", (cw * 2, ch * 2), (0, 0, 0, 0)))
        ref_bb = probe_dr.textbbox((0, 0), "0123456789", font=dig_font)
        ref_h = max(1, ref_bb[3] - ref_bb[1])
        base_ty = (ch - ref_h) // 2 - ref_bb[1]
        for fi, dig in digit_frames.items():
            if fi >= sf2.frame_count:
                continue
            orig_d = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            tw = max(orig_d.width, cw)
            th = max(orig_d.height, ch)
            out_d = Image.new("RGBA", (tw, th), (0, 0, 0, 0))
            dr_d = ImageDraw.Draw(out_d)
            dbb = dr_d.textbbox((0, 0), dig, font=dig_font)
            dw = dbb[2] - dbb[0]
            tx = (tw - dw) // 2 - dbb[0]
            ty = base_ty + (th - ch) // 2
            if outline_col is not None:
                dr_d.text((tx, ty), dig, font=dig_font, fill=ink_col, stroke_width=1, stroke_fill=outline_col)
            else:
                dr_d.text((tx, ty), dig, font=dig_font, fill=ink_col)
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, out_d)
        # Zero per-anim (dx, dy) offsets on digit entries (e.g. Chinese '一'/'二' had +7..+8px / +3px vertical shifts).
        if sf2.anim_count > 0 and len(sf2.anim_section_raw) >= sf2.anim_count * 4:
            anim_buf = bytearray(sf2.anim_section_raw)
            offs = struct.unpack_from(f"<{sf2.anim_count}I", anim_buf, 0)
            for off in offs:
                rel = off - sf2_codec.SF2_HEADER_SIZE
                if 0 <= rel and rel + 0x64 <= len(anim_buf):
                    n_f = struct.unpack_from("<H", anim_buf, rel + 0x54)[0]
                    if n_f > 0:
                        fi_a = struct.unpack_from("<H", anim_buf, rel + 0x5E)[0]
                        if fi_a in digit_frames:
                            struct.pack_into("<hh", anim_buf, rel + 0x60, 0, 0)
            sf2.anim_section_raw = bytes(anim_buf)
            sf2.modified = True
        return
    if s == "MEN0004":
        for fi, name in enumerate(PARTY_NAMES_FULL):
            orig = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            out = Image.new("RGBA", orig.size, (0, 0, 0, 0))
            _draw_rotated_vertical_text(out, name, (2, 2, out.width - 2, out.height - 2), color=(244, 235, 208, 255), max_size=18, min_size=10, bold=True, outline=(32, 18, 10, 255), outline_w=2, shadow=(18, 10, 6, 255))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, out)
        return
    if s == "MEN0005":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((40, 16, 138, 39), "Use Item", {"erase": "dark", "max_size": 15, "color": INK_DARK, "lum": 150}),
                ((46, 46, 132, 68), "Cancel", {"erase": "dark", "max_size": 15, "color": INK_DARK, "lum": 150}),
            ]))
        return
    if s == "MEN0010":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [
            ((161, 41, 215, 67), "Music", {"max_size": 16, "color": INK_DARK}),
            ((161, 113, 215, 139), "SFX", {"max_size": 16, "color": INK_DARK}),
        ]))
        return
    if s == "MEN0013":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [((44, 11, 148, 35), "Depart", {"max_size": 16, "color": INK_DARK})]))
        return
    if s == "MEN0027":
        orig = sf2_codec.decode_sf2_frame_rgba(sf2, 0)
        arr = np.zeros((orig.height, orig.width, 4), dtype=np.uint8)
        _draw_pixel_text(arr, "EV", orig.width // 2, orig.height // 2, color=(0, 144, 0, 255), shadow_color=(180, 240, 180, 255))
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, Image.fromarray(arr, "RGBA"))
        return
    if s == "MEN2004":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [
            ((17, 28, 62, 50), "LV", {"erase": "dark", "lum": 170, "dilate": 2, "max_size": 13, "color": INK_DARK}),
            ((18, 52, 65, 73), "EXP", {"erase": "dark", "lum": 170, "dilate": 2, "max_size": 13, "color": INK_DARK}),
            ((12, 77, 42, 108), "HP", {"erase": "dark", "lum": 170, "dilate": 2, "max_size": 14, "color": INK_RED}),
            ((12, 115, 42, 146), "MP", {"erase": "dark", "lum": 170, "dilate": 2, "max_size": 14, "color": INK_TEAL}),
            ((15, 156, 33, 212), "STR", {"erase": "dark", "lum": 168, "dilate": 2, "pixel": True, "compact": True, "color": INK_DARK}),
            ((59, 156, 77, 212), "MAG", {"erase": "dark", "lum": 168, "dilate": 2, "pixel": True, "compact": True, "color": INK_DARK}),
            ((102, 156, 120, 212), "CON", {"erase": "dark", "lum": 168, "dilate": 2, "pixel": True, "compact": True, "color": INK_DARK}),
            ((144, 156, 162, 212), "AGI", {"erase": "dark", "lum": 168, "dilate": 2, "pixel": True, "compact": True, "color": INK_DARK}),
            ((188, 156, 206, 212), "LCK", {"erase": "dark", "lum": 168, "dilate": 2, "pixel": True, "compact": True, "color": INK_DARK}),
        ]))
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _localize_equipment_stats_panel(sf2_codec.decode_sf2_frame_rgba(sf2, 1), "men2004"))
        return
    if s in {"MEN3001", "MEN3002", "MEN3003"}:
        lbl = {"MEN3001": "Weapon", "MEN3002": "Armor", "MEN3003": "Relic"}[s]
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(im, [((24, 3, im.width - 1, im.height - 2), lbl, {"max_size": 12, "color": INK_DARK})]))
        return
    if s == "MEN3004":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _localize_equipment_stats_panel(sf2_codec.decode_sf2_frame_rgba(sf2, 0), "men3004"))
        return
    if s == "MEN4001":
        _localize_category_bar_sf2(sf2, has_right_arrow=False)
        return
    if s == "MEN9102":
        _localize_category_bar_sf2(sf2, has_right_arrow=True)
        return
    if s in {"MEN4006", "MEN4008"}:
        lbl = "Give" if s == "MEN4006" else "Drop"
        for fi in range(sf2.frame_count):
            im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
            arr = np.asarray(im.convert("RGBA")).copy()
            w = im.width
            arr[:, 12 : w - 12] = (0, 0, 0, 0)
            out = Image.fromarray(arr, "RGBA")
            is_dark = (s == "MEN4006" and fi == 1) or (s == "MEN4008" and fi == 0)
            _draw_text_centered(out, lbl, (12, 1, w - 12, im.height - 1), color=(INK_DARK if is_dark else (112, 74, 38, 255)), max_size=14, min_size=10, bold=True, sans=True, shadow=(236, 222, 184, 255))
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, out)
        return
    if s == "MEN5005":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, 0), "Magic"))
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _render_glow_pill_tab(sf2_codec.decode_sf2_frame_rgba(sf2, 1), "Arts"))
        f3 = sf2_codec.decode_sf2_frame_rgba(sf2, 3)
        out3 = Image.new("RGBA", f3.size, (0, 0, 0, 0))
        _draw_text_centered(out3, "Arts", (0, 0, 44, f3.height), color=INK_GOLD, max_size=12, bold=True, outline=INK_OUTLINE, outline_w=1)
        _draw_text_centered(out3, "Magic", (56, 0, 100, f3.height), color=INK_GOLD, max_size=12, bold=True, outline=INK_OUTLINE, outline_w=1)
        sf2_codec.replace_sf2_frame_rgba(sf2, 3, out3)
        return
    if s == "MEN6001":
        elem_rows = [((13, 27, 58, 48), "Fire"), ((13, 62, 58, 83), "Ice"), ((13, 97, 58, 118), "Bolt"), ((13, 131, 58, 151), "Light"), ((13, 166, 58, 186), "Dark"), ((13, 201, 58, 221), "Form"), ((13, 235, 58, 255), "Soul"), ((13, 270, 58, 290), "Rite")]
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [(b, t, {"erase": "dark", "lum": 165, "dilate": 1, "max_size": 14, "color": INK_DARK, "align": "left"}) for b, t in elem_rows]))
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 1), [
            ((112, 35, 157, 90), "Lie", {"erase": "dark", "lum": 122, "dilate": 1, "draw_box": (112, 42, 157, 82), "max_size": 22, "color": INK_DARK}),
            ((12, 102, 62, 157), "Xun", {"erase": "dark", "lum": 122, "dilate": 1, "max_size": 22, "color": INK_DARK}),
            ((200, 104, 257, 162), "Shen", {"erase": "dark", "lum": 122, "dilate": 1, "max_size": 22, "color": INK_DARK}),
            ((42, 226, 99, 280), "Hun", {"erase": "dark", "lum": 122, "dilate": 1, "max_size": 22, "color": INK_DARK}),
            ((165, 225, 222, 281), "Mo", {"erase": "dark", "lum": 122, "dilate": 1, "max_size": 22, "color": INK_DARK}),
            ((102, 139, 166, 170), "Souls", {"erase": "dark", "lum": 125, "dilate": 1, "max_size": 15, "color": INK_DARK}),
        ]))
        return
    if s == "MEN7001":
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 1), [
            ((14, 28, 76, 51), "Stats", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 15, "color": INK_DARK, "align": "right"}),
            ((28, 55, 76, 77), "ATK", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_DARK, "align": "right"}),
            ((28, 80, 76, 103), "DEF", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_DARK, "align": "right"}),
            ((28, 107, 76, 129), "HIT", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_DARK, "align": "right"}),
            ((28, 133, 76, 155), "EVA", {"erase": "fill", "fill_color": (239, 206, 156, 255), "max_size": 14, "color": INK_DARK, "align": "right"}),
        ]))
        return
    if s == "MEN8008":
        im1 = sf2_codec.decode_sf2_frame_rgba(sf2, 1)
        arr1 = np.asarray(im1.convert("RGBA")).copy()
        arr1[57:, :] = (0, 0, 0, 0)
        out1 = Image.fromarray(arr1, "RGBA")
        _draw_text_centered(out1, "Loading...", (4, 57, out1.width - 4, out1.height - 1), color=(248, 244, 232, 255), max_size=13, min_size=9, bold=True, sans=True, outline=(18, 18, 24, 255), outline_w=1)
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, out1)
        return
    if s in {"MEN8001", "MEN9304"}:
        is_9304 = s == "MEN9304"
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _localize_save_slot_card(sf2_codec.decode_sf2_frame_rgba(sf2, 0), is_empty=False, is_men9304=is_9304))
        sf2_codec.replace_sf2_frame_rgba(sf2, 1, _localize_save_slot_card(sf2_codec.decode_sf2_frame_rgba(sf2, 1), is_empty=True, is_men9304=is_9304))
        return
    if s == "MEN8002":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((26, 30, 114, 52), "Save", {"erase": "dark", "lum": 150, "max_size": 15, "color": INK_DARK}),
                ((26, 60, 114, 82), "Load", {"erase": "dark", "lum": 150, "max_size": 15, "color": INK_DARK}),
                ((26, 89, 114, 111), "Cancel", {"erase": "dark", "lum": 150, "max_size": 15, "color": INK_DARK}),
            ]))
        return
    if s in {"MEN8003", "MEN8006"}:
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((28, 28, 112, 51), "Confirm", {"erase": "dark", "lum": 150, "max_size": 15, "color": INK_DARK}),
                ((28, 60, 112, 82), "Cancel", {"erase": "dark", "lum": 150, "max_size": 15, "color": INK_DARK}),
            ]))
        return
    if s == "MEN9002":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((32, 36, 100, 58), "Status", {"erase": "dark", "lum": 150, "max_size": 14, "color": INK_DARK}),
                ((32, 64, 100, 86), "Alchemy", {"erase": "dark", "lum": 150, "max_size": 14, "color": INK_DARK}),
                ((32, 91, 100, 113), "Rest", {"erase": "dark", "lum": 150, "max_size": 14, "color": INK_DARK}),
            ]))
        return
    if s == "MEN9201":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [
                ((24, 30, 104, 53), "Buy", {"erase": "dark", "lum": 150, "max_size": 15, "color": INK_DARK}),
                ((24, 62, 104, 84), "Cancel", {"erase": "dark", "lum": 150, "max_size": 15, "color": INK_DARK}),
            ]))
        return
    if s == "MEN9202":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _localize_qty_dialog(sf2_codec.decode_sf2_frame_rgba(sf2, fi), fi, has_coin=False))
        return
    if s == "MEN9204":
        for fi in range(sf2.frame_count):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _localize_qty_dialog(sf2_codec.decode_sf2_frame_rgba(sf2, fi), fi, has_coin=True))
        return
    if s in {"MEN9207", "MEN9209"}:
        for fi, code in enumerate(["EV", "HT", "DF", "AT"]):
            sf2_codec.replace_sf2_frame_rgba(sf2, fi, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, fi), [((2, 2, 15, 17), code, {"pixel": True, "compact": True, "color": INK_DARK})]))
        return
    if s == "MEN9300":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _localize_men9300(sf2_codec.decode_sf2_frame_rgba(sf2, 0)))
        return
    if s in {"MEN9301", "MEN9302", "MEN9303"}:
        # MEN9301 stores its idle label on f00; MEN9302 ("Load Game") & MEN9303 ("Quit") store theirs on f32.
        label, target_fi = {
            "MEN9301": ("New Game", 0),
            "MEN9302": ("Load Game", sf2.frame_count - 1),
            "MEN9303": ("Quit", sf2.frame_count - 1),
        }[s]
        orig_btn = sf2_codec.decode_sf2_frame_rgba(sf2, target_fi)
        out_btn = Image.new("RGBA", orig_btn.size, (0, 0, 0, 0))
        _draw_text_centered(
            out_btn,
            label,
            (2, 2, orig_btn.width - 2, orig_btn.height - 2),
            color=INK_DARK,
            max_size=18,
            min_size=12,
            bold=True,
            outline=(244, 232, 198, 255),
            outline_w=2,
        )
        sf2_codec.replace_sf2_frame_rgba(sf2, target_fi, out_btn)
        return
    if s == "MEN9400":
        sf2_codec.replace_sf2_frame_rgba(sf2, 0, _replace_panel_labels(sf2_codec.decode_sf2_frame_rgba(sf2, 0), [
            ((460, 448, 616, 470), "Loading...", {"erase": "fill", "fill_color": (0, 0, 0, 255), "color": (244, 244, 244, 255), "max_size": 15, "bold": True, "shadow": (40, 40, 40, 255)}),
        ]))
        return
    raise ValueError(f"Unhandled Bucket-A SF2 stem: {stem!r}")


def _write_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    try:
        tmp.write_bytes(data)
        os.replace(tmp, path)
    except BaseException:
        tmp.unlink(missing_ok=True)
        raise


def localize_all_bucket_a(game_dir: Path, out_dir: Path, dump_dir: Optional[Path] = None) -> Dict:
    if out_dir.resolve() == game_dir.resolve():
        raise ValueError("out_dir must differ from game_dir (strictly non-destructive)")
    rep = classify_assets.scan_game_assets(game_dir)
    bucket_a = rep["bucket_a_entries"]
    if len(bucket_a) != 81:
        raise ValueError(f"Expected 81 Bucket-A assets, got {len(bucket_a)}")

    ail2_names = _load_ail2_en_names(out_dir)
    menus_dat_rel = "multimedia/MenusDir.DAT"
    itf_dat_rel = "multimedia/fight/ItfDir.DAT"
    sys_dat_rel = "multimedia/Sys/Sys.dat"
    loose_men4010_rel = "multimedia/menus/men4010.SF2"

    menus_arc = dat_codec.parse_dat_bytes((game_dir / menus_dat_rel).read_bytes())
    itf_arc = dat_codec.parse_dat_bytes((game_dir / itf_dat_rel).read_bytes())
    sys_arc = dat_codec.parse_dat_bytes((game_dir / sys_dat_rel).read_bytes())

    men4010_orig = next(e for e in menus_arc.iter_files() if Path(e.name).stem.upper() == "MEN4010")
    blank_card_rgba = np.asarray(sf2_codec.decode_sf2_frame_rgba(sf2_codec.parse_sf2_bytes(men4010_orig.payload), 83).convert("RGBA")).copy()

    overrides_by_dat: Dict[str, Dict[str, bytes]] = {menus_dat_rel: {}, itf_dat_rel: {}, sys_dat_rel: {}}
    loose_men4010_bytes: Optional[bytes] = None
    processed: List[Dict] = []

    for it in bucket_a:
        c, e_path = it["container"], it["entry_path"]
        stem = Path(e_path).stem.upper()
        if c == "<loose>":
            k_match = next((k for k in overrides_by_dat[menus_dat_rel] if Path(k).stem.upper() == "MEN4010"), None)
            if k_match is not None:
                packed = overrides_by_dat[menus_dat_rel][k_match]
            else:
                sf2 = sf2_codec.parse_sf2_bytes((game_dir / e_path).read_bytes())
                localize_single_sf2(sf2, stem, blank_card_rgba=blank_card_rgba, ail2_names=ail2_names)
                packed = sf2_codec.pack_sf2_bytes(sf2)
            loose_men4010_bytes = packed
            processed.append({"container": c, "entry_path": e_path, "stem": stem, "bytes": len(packed)})
            continue

        arc = {menus_dat_rel: menus_arc, itf_dat_rel: itf_arc, sys_dat_rel: sys_arc}[c]
        ent = arc.get_file(e_path)
        if ent is None:
            raise FileNotFoundError(f"Entry {e_path} missing in {c}")
        sf2 = sf2_codec.parse_sf2_bytes(ent.payload)
        localize_single_sf2(sf2, stem, blank_card_rgba=blank_card_rgba, ail2_names=ail2_names)
        packed = sf2_codec.pack_sf2_bytes(sf2)
        overrides_by_dat[c][e_path] = packed
        processed.append({"container": c, "entry_path": e_path, "stem": stem, "frames": sf2.frame_count, "bytes": len(packed)})

    en_namelist = out_dir / "multimedia" / "Sys" / "Namelist.lis"
    if en_namelist.is_file():
        nl_entry = sys_arc.get_file("NAMELIST.LIS")
        if nl_entry is not None:
            overrides_by_dat[sys_dat_rel][nl_entry.rel_path] = en_namelist.read_bytes()

    _write_atomic(out_dir / menus_dat_rel, dat_codec.pack_dat_bytes(menus_arc, overrides=overrides_by_dat[menus_dat_rel]))
    _write_atomic(out_dir / itf_dat_rel, dat_codec.pack_dat_bytes(itf_arc, overrides=overrides_by_dat[itf_dat_rel]))
    _write_atomic(out_dir / sys_dat_rel, dat_codec.pack_dat_bytes(sys_arc, overrides=overrides_by_dat[sys_dat_rel]))
    if loose_men4010_bytes is None:
        raise RuntimeError("Loose men4010.SF2 was not generated")
    _write_atomic(out_dir / loose_men4010_rel, loose_men4010_bytes)

    dumped_frames = 0
    if dump_dir is not None:
        dump_dir.mkdir(parents=True, exist_ok=True)
        repacked_arcs = {rel: dat_codec.parse_dat_bytes((out_dir / rel).read_bytes()) for rel in overrides_by_dat}
        dump_manifest = []
        for idx, it in enumerate(bucket_a):
            c, e_path = it["container"], it["entry_path"]
            stem = Path(e_path).stem.upper()
            raw = (out_dir / loose_men4010_rel).read_bytes() if c == "<loose>" else repacked_arcs[c].get_file(e_path).payload
            c_tag = "loose" if c == "<loose>" else Path(c).stem
            sf2 = sf2_codec.parse_sf2_bytes(raw)
            frames_out = []
            for fi in range(sf2.frame_count):
                im = sf2_codec.decode_sf2_frame_rgba(sf2, fi)
                out_png = dump_dir / f"{idx:02d}_{c_tag}_{stem}_f{fi:02d}.png"
                im.save(out_png)
                frames_out.append({"frame": fi, "w": im.width, "h": im.height, "png": str(out_png)})
                dumped_frames += 1
            dump_manifest.append({"index": idx, "container": c, "entry_path": e_path, "stem": stem, "frame_count": sf2.frame_count, "frames": frames_out})
        (dump_dir / "repacked_bucket_a_meta.json").write_text(json.dumps(dump_manifest, indent=2), encoding="utf-8")

    return {
        "localized_assets": len(processed),
        "menus_dat_overrides": len(overrides_by_dat[menus_dat_rel]),
        "itf_dat_overrides": len(overrides_by_dat[itf_dat_rel]),
        "sys_dat_overrides": len(overrides_by_dat[sys_dat_rel]),
        "loose_men4010_bytes": len(loose_men4010_bytes),
        "dumped_frames": dumped_frames,
    }


def main() -> None:
    import argparse

    ap = argparse.ArgumentParser(description="Localize all 81 ychjl Bucket-A .SF2 graphics ZH -> EN.")
    ap.add_argument("--game-dir", type=Path, default=REPO_ROOT / "work" / "ychjl" / "game")
    ap.add_argument("--out-dir", type=Path, default=REPO_ROOT / "work" / "ychjl" / "game" / "en")
    ap.add_argument("--dump-dir", type=Path, default=None)
    args = ap.parse_args()
    print(json.dumps(localize_all_bucket_a(args.game_dir, args.out_dir, dump_dir=args.dump_dir), indent=2))


if __name__ == "__main__":
    main()
