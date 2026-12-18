"""Deterministic ZH -> EN graphic localization generator for all 51 smzz Bucket-A .SAF archives.

Produces RGB555-quantized, lossless-packed .SAF files strictly under `<out_dir>/<relPath>`
(typically `work/smzz/game/en/`), never modifying original Chinese game assets.

Scope (51 Bucket-A .SAF files audited across all 1,456 .SAF archives):
  - 36 Stage chapter title cards: Stage/Stage00..35/TANM_00..35.SAF
  - 2  Hero screens (Bucket A+B): Misc/Title.saf, Misc/GAMEOVER.SAF
  - 1  Phase/turn banner archive: Misc/Cha_tur.saf
  - 7  Parchment UI plates + embedded numeral strips:
       Misc/EE_PRO.SAF, Misc/Man_bri.saf, Misc/Man_pro.saf, Misc/Maplup.saf,
       Misc/MIS_BRI.SAF, Misc/SP_REV.SAF, Misc/Sfman.saf
  - 5  Dedicated kanji numeral strip archives:
       Misc/Fig_misc.saf, Misc/ITEM_PRO.SAF, Misc/Item_win.saf,
       Misc/Man_int.saf, Misc/MAN_RES.SAF
"""

from __future__ import annotations

import functools
import math
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

from .saf_codec import (
    SafArchive,
    decode_picture_rgba,
    pack_saf_bytes,
    parse_saf_bytes,
    rebuild_pictures_from_rgba,
)

# ---------------------------------------------------------------------------
# Crisp 5x7 & 4x6 pixel-art bitmap fonts for 320x200 parchment UI plates
# and 8px-cell Arabic numeral strips (0-9).
# ---------------------------------------------------------------------------

# 5x7 uppercase bitmap font (each row is 5 bits, '#' = ink)
_FONT_5X7: Dict[str, List[str]] = {
    "0": [".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."],
    "1": ["..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "2": [".###.", "#...#", "....#", "..##.", ".#...", "#....", "#####"],
    "3": [".###.", "#...#", "....#", "..##.", "....#", "#...#", ".###."],
    "4": ["...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."],
    "5": ["#####", "#....", "####.", "....#", "....#", "#...#", ".###."],
    "6": [".###.", "#....", "####.", "#...#", "#...#", "#...#", ".###."],
    "7": ["#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."],
    "8": [".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."],
    "9": [".###.", "#...#", "#...#", ".####", "....#", "...#.", ".##.."],
    "A": [".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "B": ["####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."],
    "C": [".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."],
    "D": ["####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."],
    "E": ["#####", "#....", "#....", "####.", "#....", "#....", "#####"],
    "F": ["#####", "#....", "#....", "####.", "#....", "#....", "#...."],
    "G": [".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".###."],
    "H": ["#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "I": ["###..", ".#...", ".#...", ".#...", ".#...", ".#...", "###.."],
    "J": ["..###", "...#.", "...#.", "...#.", "#..#.", "#..#.", ".##.."],
    "K": ["#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"],
    "L": ["#....", "#....", "#....", "#....", "#....", "#....", "#####"],
    "M": ["#...#", "##.##", "#.#.#", "#...#", "#...#", "#...#", "#...#"],
    "N": ["#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#", "#...#"],
    "O": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "P": ["####.", "#...#", "#...#", "####.", "#....", "#....", "#...."],
    "Q": [".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"],
    "R": ["####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"],
    "S": [".####", "#....", "#....", ".###.", "....#", "....#", "####."],
    "T": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
    "U": ["#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "V": ["#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."],
    "W": ["#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"],
    "X": ["#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"],
    "Y": ["#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."],
    "Z": ["#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"],
    "!": [".#...", ".#...", ".#...", ".#...", ".#...", ".....", ".#..."],
    " ": [".....", ".....", ".....", ".....", ".....", ".....", "....."],
}

# Compact 4x6 uppercase font for tight 10-18px badges (e.g., TRN, LV, XP, FI, LT, etc.)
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
    "!": [".#..", ".#..", ".#..", ".#..", "....", ".#.."],
    " ": ["....", "....", "....", "....", "....", "...."],
}

# Crisp 5x5 digits for 8x7 numeral strips (with 1px halo/outline -> fits 7x7 inside 8x7 cell!)
_DIGITS_5X5: Dict[int, List[str]] = {
    0: [".###.", "#..##", "#.#.#", "##..#", ".###."],
    1: ["..#..", ".##..", "..#..", "..#..", ".###."],
    2: [".###.", "....#", ".###.", "#....", "#####"],
    3: ["####.", "....#", ".###.", "....#", "####."],
    4: ["#..#.", "#..#.", "#####", "...#.", "...#."],
    5: ["#####", "#....", "####.", "....#", "####."],
    6: [".###.", "#....", "####.", "#...#", ".###."],
    7: ["#####", "...#.", "..#..", ".#...", ".#..."],
    8: [".###.", "#...#", ".###.", "#...#", ".###."],
    9: [".###.", "#...#", ".####", "....#", ".###."],
}

# Approved Act + Title labels for all 36 Stage/Stage00..35/TANM_00..35.SAF cards,
# synchronized with traducao/serie/series.redb (147 locked terms) and SDES_00..35.DAT.
# Note: Stage 13's TANM_13.SAF calligraphy reads '第拾參幕 真相' ("The Truth"), whereas
# SDES_13.DAT reads '第十三幕 九曜之廳' ("Nine-Star Hall"); we render 'The Truth' faithfully
# to the artwork while documenting the original divergence in docs/smzz_textures.md.
TANM_TITLES: Dict[int, Tuple[str, str]] = {
    0: ("ACT 0", "Lone Path"),
    1: ("ACT 1", "Fateful Ties"),
    2: ("ACT 2", "Royal Violet-Gold Cauldron"),
    3: ("ACT 3", "Mad Swordsman"),
    4: ("ACT 4", "The Hermit"),
    5: ("ACT 5", "Tenfold Ghost Host"),
    6: ("ACT 6", "Eternal Soul Banner"),
    7: ("ACT 7", "Cold Zither of Phantom Vale"),
    8: ("ACT 8", "Killing Array"),
    9: ("ACT 9", "Xuanmo Sigil"),
    10: ("ACT 10", "Ancient Skyward Path"),
    11: ("ACT 11", "Old Friend"),
    12: ("ACT 12", "Secret Passage"),
    13: ("ACT 13", "The Truth"),
    14: ("ACT 14", "Firefly"),
    15: ("ACT 15", "Demon Remains"),
    16: ("ACT 16", "Battle Array"),
    17: ("ACT 17", "Altar Tower"),
    18: ("ACT 18", "Night of a Thousand Demons"),
    19: ("ACT 19", "Skyborne"),
    20: ("ACT 20", "Ambush"),
    21: ("ACT 21", "Divine Blade"),
    22: ("ACT 22", "Breakout"),
    23: ("ACT 23", "Blazing Calamity"),
    24: ("ACT 23", "Netherworld Path"),
    25: ("ACT 24", "Road of No Return"),
    26: ("ACT 25", "Predestined"),
    27: ("ACT 26", "Sword and Not-Sword"),
    28: ("ACT 27", "Ancient Moon"),
    29: ("ACT 28", "Sacred Flame"),
    30: ("ACT 29", "Gate of the Three Realms"),
    31: ("ACT 30", "Fleeting Void"),
    32: ("ACT 31", "World's End, Heaven's Peak"),
    33: ("ACT 32", "Dance of a Thousand Mirages"),
    34: ("ACT 33", "Frozen Peak's Peerless Blade"),
    35: ("EXTRA ACT", "200-Coin Empire"),
}

# Exact colors sampled from smzz parchment UI plates (RGB555 exact)
PARCHMENT_BG = (247, 231, 173, 255)
BADGE_TAN_BG = (231, 189, 107, 255)
HEADER_STRIP_BG = (239, 214, 156, 255)
INK_DARK = (49, 16, 0, 255)
INK_MID = (123, 57, 16, 255)
INK_WATERMARK = (222, 181, 107, 255)


@functools.lru_cache(maxsize=16)
def _load_serif_font(size: int, bold: bool = True) -> ImageFont.FreeTypeFont:
    candidates = (
        [r"C:\Windows\Fonts\palab.ttf", r"C:\Windows\Fonts\constanb.ttf", r"C:\Windows\Fonts\georgiab.ttf", r"C:\Windows\Fonts\timesbd.ttf"]
        if bold
        else [r"C:\Windows\Fonts\pala.ttf", r"C:\Windows\Fonts\constan.ttf", r"C:\Windows\Fonts\georgia.ttf", r"C:\Windows\Fonts\times.ttf"]
    )
    for c in candidates:
        p = Path(c)
        if p.exists():
            return ImageFont.truetype(str(p), size=size)
    raise FileNotFoundError(f"No serif TrueType font found among: {candidates}")


def _inpaint_harmonic(rgba: np.ndarray, mask: np.ndarray, iterations: int = 80) -> np.ndarray:
    """Smooth harmonic diffusion inpainting strictly inside boolean `mask`, leaving outside pixels untouched."""
    out = rgba.copy()
    if not mask.any():
        return out
    ys, xs = np.where(mask)
    y0, y1 = max(0, int(ys.min()) - 2), min(rgba.shape[0], int(ys.max()) + 3)
    x0, x1 = max(0, int(xs.min()) - 2), min(rgba.shape[1], int(xs.max()) + 3)

    sub_m = mask[y0:y1, x0:x1]
    sub_rgb = out[y0:y1, x0:x1, :3].astype(np.float32)
    known = ~sub_m & (out[y0:y1, x0:x1, 3] >= 128)
    # Initialize masked pixels with mean of known border pixels in ROI
    if known.any():
        init_col = sub_rgb[known].mean(axis=0)
    else:
        init_col = np.array([128.0, 96.0, 48.0], dtype=np.float32)
    sub_rgb[sub_m] = init_col

    for _ in range(iterations):
        # 4-neighbor average
        up = np.roll(sub_rgb, 1, axis=0)
        dn = np.roll(sub_rgb, -1, axis=0)
        lt = np.roll(sub_rgb, 1, axis=1)
        rt = np.roll(sub_rgb, -1, axis=1)
        up[0] = sub_rgb[0]
        dn[-1] = sub_rgb[-1]
        lt[:, 0] = sub_rgb[:, 0]
        rt[:, -1] = sub_rgb[:, -1]
        avg = 0.25 * (up + dn + lt + rt)
        sub_rgb[sub_m] = avg[sub_m]

    out[y0:y1, x0:x1, :3] = np.clip(np.round(sub_rgb), 0, 255).astype(np.uint8)
    out[y0:y1, x0:x1, 3][sub_m] = 255
    return out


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
    """Draw centered crisp pixel-art uppercase text directly onto RGBA `arr`."""
    font = _FONT_4X6 if compact else _FONT_5X7
    glyph_h = 6 if compact else 7
    glyphs = []
    for ch in text.upper():
        g = font.get(ch, font[" "])
        # Trim trailing empty columns for tight kerning on I/!
        if ch in {"I", "!"}:
            gw = 3
        else:
            gw = len(g[0])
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


def _render_numeral_strip(
    orig: np.ndarray,
    digit_cell_start: int = 0,
    fill_rgb: Tuple[int, int, int] = (132, 49, 8),
    outline_rgb: Tuple[int, int, int] = (239, 222, 148),
    row_y_offset: int = 1,
) -> np.ndarray:
    """Replace 10 kanji numeral cells (cells `digit_cell_start..+9`, 8px pitch) with crisp Arabic 0..9."""
    out = orig.copy()
    h, w = out.shape[:2]
    # Clear only the 10 digit cells (width 80px, height 8px)
    x_start = digit_cell_start * 8
    out[0:8, x_start : x_start + 80] = (0, 0, 0, 0)

    for digit in range(10):
        cell_x = x_start + digit * 8
        pat = _DIGITS_5X5[digit]
        # Build 7x7 mask (1px padding around 5x5 core for crisp 1px outline/halo)
        core = np.zeros((8, 8), dtype=bool)
        for r in range(5):
            for c in range(5):
                if pat[r][c] == "#":
                    py = row_y_offset + r
                    px = 1 + c
                    if 0 <= py < 8 and 0 <= px < 8:
                        core[py, px] = True
        # 8-neighbor dilation for 1px outline/halo
        halo = np.zeros((8, 8), dtype=bool)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                if dy == 0 and dx == 0:
                    continue
                ys, xs = np.where(core)
                ny, nx = ys + dy, xs + dx
                valid = (ny >= 0) & (ny < 7 if row_y_offset == 1 else ny < 8) & (nx >= 0) & (nx < 8)
                halo[ny[valid], nx[valid]] = True
        halo &= ~core

        for y in range(8):
            for x in range(8):
                gx = cell_x + x
                if gx >= w or y >= h:
                    continue
                if core[y, x]:
                    out[y, gx] = (*fill_rgb, 255)
                elif halo[y, x]:
                    out[y, gx] = (*outline_rgb, 255)
    return out


def _draw_styled_text(
    base_rgba: np.ndarray,
    text: str,
    cx: int,
    cy: int,
    font: ImageFont.FreeTypeFont,
    fill: Tuple[int, int, int, int],
    outline: Optional[Tuple[int, int, int, int]] = None,
    outline_px: int = 1,
    glow: Optional[Tuple[int, int, int, int]] = None,
    glow_radius: float = 2.0,
    shadow: Optional[Tuple[int, int, int, int]] = None,
    shadow_offset: Tuple[int, int] = (1, 1),
    binarize_alpha: bool = True,
) -> np.ndarray:
    """Composite crisp serif display text with optional glow, outline, and drop-shadow onto RGBA array."""
    img = Image.fromarray(base_rgba, mode="RGBA")
    tmp = Image.new("RGBA", img.size, (0, 0, 0, 0))
    draw = ImageDraw.Draw(tmp)
    bbox = draw.textbbox((0, 0), text, font=font)
    tw = bbox[2] - bbox[0]
    th = bbox[3] - bbox[1]
    tx = int(round(cx - tw / 2.0 - bbox[0]))
    ty = int(round(cy - th / 2.0 - bbox[1]))

    if glow is not None:
        g_layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
        gd = ImageDraw.Draw(g_layer)
        for dy in range(-2, 3):
            for dx in range(-2, 3):
                if dx * dx + dy * dy <= 4:
                    gd.text((tx + dx, ty + dy), text, font=font, fill=glow)
        g_layer = g_layer.filter(ImageFilter.GaussianBlur(radius=glow_radius))
        img = Image.alpha_composite(img, g_layer)

    if shadow is not None:
        s_layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
        sd = ImageDraw.Draw(s_layer)
        sd.text((tx + shadow_offset[0], ty + shadow_offset[1]), text, font=font, fill=shadow)
        img = Image.alpha_composite(img, s_layer)

    t_layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
    td = ImageDraw.Draw(t_layer)
    if outline is not None and outline_px > 0:
        for dy in range(-outline_px, outline_px + 1):
            for dx in range(-outline_px, outline_px + 1):
                if dx != 0 or dy != 0:
                    td.text((tx + dx, ty + dy), text, font=font, fill=outline)
    td.text((tx, ty), text, font=font, fill=fill)
    img = Image.alpha_composite(img, t_layer)
    out = np.array(img, dtype=np.uint8)
    if binarize_alpha:
        # Preserve exact original outer alpha mask (binary 0 or 255 for 1-bit SAF transparency)
        out[:, :, 3] = np.where((base_rgba[:, :, 3] >= 128) | (out[:, :, 3] >= 128), 255, 0).astype(np.uint8)
    return out


# ---------------------------------------------------------------------------
# 1. Stage/Stage00..35/TANM_00..35.SAF (36 chapter title cards)
# ---------------------------------------------------------------------------

def build_clean_tanm_background(game_dir: Path) -> Tuple[np.ndarray, List[Tuple[int, Path]]]:
    """Reconstruct the 100% clean golden-brown brocade plate shared by all 36 TANM_00..35.SAF cards."""
    entries: List[Tuple[int, Path]] = []
    for i in range(36):
        matches = list(game_dir.glob(f"Stage/[Ss][Tt][Aa][Gg][Ee]{i:02d}/[Tt][Aa][Nn][Mm]_{i:02d}.[Ss][Aa][Ff]"))
        if not matches:
            raise FileNotFoundError(f"Missing TANM_{i:02d}.SAF in {game_dir}")
        entries.append((i, matches[0]))

    stack = np.stack([decode_picture_rgba(parse_saf_bytes(p.read_bytes()), 0) for _, p in entries], axis=0)
    lums = stack[:, :, :, :3].mean(axis=-1)
    order = np.argsort(lums, axis=0)
    h, w = lums.shape[1:]
    yy, xx = np.meshgrid(np.arange(h), np.arange(w), indexing="ij")
    # 2nd-brightest card at each pixel rejects dark black vertical ink strokes
    bg = stack[order[-2], yy, xx].copy()

    # Heal residual dark/greenish ink strokes (e.g. overlapping '第' in top-left and title strokes over qilin)
    # strictly inside the two vertical calligraphy columns while keeping the golden brocade & dragon relief intact.
    lum = bg[:, :, :3].mean(axis=-1)
    r_ch = bg[:, :, 0].astype(np.int16)
    g_ch = bg[:, :, 1].astype(np.int16)
    b_ch = bg[:, :, 2].astype(np.int16)
    ink_mask = np.zeros((h, w), dtype=bool)
    # Column 1 ('第…幕' vertical strip: x=92..136, y=10..140)
    c1 = (lum[10:140, 92:136] < 72) | (g_ch[10:140, 92:136] >= r_ch[10:140, 92:136] - 4) | (b_ch[10:140, 92:136] > g_ch[10:140, 92:136] + 4)
    ink_mask[10:140, 92:136] = c1
    # Column 2 (chapter title vertical strip: x=136..196, y=28..176)
    c2 = (lum[28:176, 136:196] < 58) | (g_ch[28:176, 136:196] >= r_ch[28:176, 136:196] - 2)
    ink_mask[28:176, 136:196] = c2
    if ink_mask.any():
        ink_dil = np.array(
            Image.fromarray((ink_mask.astype(np.uint8) * 255), mode="L").filter(ImageFilter.MaxFilter(5))
        ) > 128
        bg = _inpaint_harmonic(bg, ink_dil, iterations=100)
    return bg, entries


def render_tanm_card(clean_bg: np.ndarray, act_label: str, title_text: str) -> np.ndarray:
    """Render a classic Wuxia English chapter title card centered on the clean brocade scroll."""
    arr = clean_bg.copy()
    # Center of visible 320x200 scroll area inside 330x216 SAF canvas is (160, 100)
    cx = 160

    # Top Act header
    f_act = _load_serif_font(15, bold=True)
    arr = _draw_styled_text(
        arr,
        act_label,
        cx=cx,
        cy=66,
        font=f_act,
        fill=(32, 10, 0, 255),
        glow=(248, 222, 152, 190),
        glow_radius=2.0,
        shadow=(240, 208, 128, 180),
        shadow_offset=(1, 1),
    )

    # Ornamental sepia/gold divider line with central diamond
    img = Image.fromarray(arr, mode="RGBA")
    d = ImageDraw.Draw(img)
    y_div = 82
    d.line([(cx - 58, y_div), (cx - 7, y_div)], fill=(64, 24, 4, 255), width=1)
    d.line([(cx + 7, y_div), (cx + 58, y_div)], fill=(64, 24, 4, 255), width=1)
    d.line([(cx - 58, y_div + 1), (cx - 7, y_div + 1)], fill=(242, 210, 132, 200), width=1)
    d.line([(cx + 7, y_div + 1), (cx + 58, y_div + 1)], fill=(242, 210, 132, 200), width=1)
    d.polygon([(cx, y_div - 3), (cx + 4, y_div), (cx, y_div + 3), (cx - 4, y_div)], fill=(96, 20, 4, 255))
    arr = np.array(img, dtype=np.uint8)

    # Main Chapter Title — wrap cleanly to 2 lines if wider than 250px
    max_w = 248
    font_size = 24
    f_title = _load_serif_font(font_size, bold=True)
    tmp_draw = ImageDraw.Draw(Image.new("RGBA", (330, 216)))

    def _tw(s: str, f: ImageFont.FreeTypeFont) -> int:
        bb = tmp_draw.textbbox((0, 0), s, font=f)
        return bb[2] - bb[0]

    lines: List[str] = [title_text]
    if _tw(title_text, f_title) > max_w:
        # Try slightly smaller single line first (20px)
        f_try = _load_serif_font(20, bold=True)
        if _tw(title_text, f_try) <= max_w:
            f_title = f_try
        else:
            # Split cleanly near midpoint on space or comma
            words = title_text.split(" ")
            best_split = (title_text, "")
            best_diff = 9999
            for k in range(1, len(words)):
                a = " ".join(words[:k])
                b = " ".join(words[k:])
                diff = abs(_tw(a, f_try) - _tw(b, f_try))
                if diff < best_diff:
                    best_diff = diff
                    best_split = (a, b)
            f_title = _load_serif_font(21, bold=True)
            lines = [best_split[0], best_split[1]]

    if len(lines) == 1:
        arr = _draw_styled_text(
            arr,
            lines[0],
            cx=cx,
            cy=114,
            font=f_title,
            fill=(20, 6, 0, 255),
            outline=(246, 224, 160, 210),
            outline_px=1,
            glow=(252, 232, 168, 220),
            glow_radius=2.5,
        )
    else:
        for idx, line in enumerate(lines):
            arr = _draw_styled_text(
                arr,
                line,
                cx=cx,
                cy=105 + idx * 25,
                font=f_title,
                fill=(20, 6, 0, 255),
                outline=(246, 224, 160, 210),
                outline_px=1,
                glow=(252, 232, 168, 220),
                glow_radius=2.2,
            )

    return arr


# ---------------------------------------------------------------------------
# 2. Hero Screens: Misc/Title.saf & Misc/GAMEOVER.SAF
# ---------------------------------------------------------------------------

def localize_title_saf(arch: SafArchive) -> SafArchive:
    """Localize Misc/Title.saf p0 ('天地劫 / 神魔至尊傳' -> 'TIANDI JIE / GODS & DEMONS')."""
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p0 = pics[0].copy()
    h, w = p0.shape[:2]

    # Mask 1: '天地劫' dark brush calligraphy in (22..298, 34..134)
    # CRITICAL: Pure-black strokes in Title.saf are encoded as alpha=0 (transparent skips over black screen)!
    lum = p0[:, :, :3].mean(axis=-1)
    mask1 = np.zeros((h, w), dtype=bool)
    roi1 = (p0[34:134, 22:298, 3] < 128) | (lum[34:134, 22:298] < 88)
    mask1[34:134, 22:298] = roi1
    # Dilate mask1 by 2px to remove dark ink anti-alias halo cleanly, staying inside y=32..136
    m1_img = Image.fromarray((mask1.astype(np.uint8) * 255), mode="L").filter(ImageFilter.MaxFilter(5))
    mask1 = np.array(m1_img) > 128
    mask1[:24, :] = False  # Never touch top cutout notch (y=0..16)

    # Mask 2: '神魔至尊傳' red/dark text strictly between left seal (x<=103) and right seal (x>=217)
    mask2 = np.zeros((h, w), dtype=bool)
    mask2[139:161, 106:214] = True

    p0 = _inpaint_harmonic(p0, mask1, iterations=140)
    p0 = _inpaint_harmonic(p0, mask2, iterations=70)
    # Guarantee solid opaque plaque over healed text areas (no jagged alpha=0 holes!)
    p0[:, :, 3][mask1 | mask2] = 255

    # Render monumental Wuxia title 'TIANDI JIE' centered in sunburst (cx=160, cy=78)
    f_main = _load_serif_font(40, bold=True)
    p0 = _draw_styled_text(
        p0,
        "TIANDI JIE",
        cx=160,
        cy=78,
        font=f_main,
        fill=(18, 8, 4, 255),
        outline=(252, 236, 176, 240),
        outline_px=1,
        glow=(255, 246, 200, 230),
        glow_radius=3.0,
        shadow=(40, 16, 4, 220),
        shadow_offset=(2, 2),
    )

    # Secondary subtitle line just under main title
    f_sub1 = _load_serif_font(12, bold=True)
    p0 = _draw_styled_text(
        p0,
        "LEGEND OF THE SOVEREIGN",
        cx=160,
        cy=114,
        font=f_sub1,
        fill=(46, 14, 4, 255),
        glow=(255, 238, 178, 220),
        glow_radius=2.0,
    )

    # Crimson subtitle strictly between the two authentic red seals (x=106..214, 108px span -> 10pt = ~90px + 2px outline)
    f_sub2 = _load_serif_font(10, bold=True)
    p0 = _draw_styled_text(
        p0,
        "GODS & DEMONS",
        cx=160,
        cy=150,
        font=f_sub2,
        fill=(196, 24, 12, 255),
        outline=(36, 8, 2, 255),
        outline_px=1,
        glow=(248, 198, 124, 160),
        glow_radius=1.2,
    )

    pics[0] = p0
    return rebuild_pictures_from_rgba(arch, pics, deduplicate_tiles=True)


def heal_gameover_plaque(arr: np.ndarray, mask: np.ndarray) -> np.ndarray:
    """Seam-free frequency-split plaque heal: harmonic low-freq lighting + high-freq parchment grain."""
    # 1. Low-frequency illumination & border color continuity via harmonic diffusion (zero seams!)
    base = _inpaint_harmonic(arr, mask, iterations=85)
    base_rgb = base[:, :, :3].astype(np.float32)

    # 2. Extract pure high-frequency parchment grain from clean upper-mid left flank
    #    (y=30..145, x=50..96 has pure parchment grain with zero petals, glow, or dark borders)
    h, w = arr.shape[:2]
    flank = arr[30:145, 50:96, :3].astype(np.float32)
    flank_blur = np.asarray(
        Image.fromarray(np.clip(flank, 0, 255).astype(np.uint8), mode="RGB").filter(ImageFilter.GaussianBlur(radius=4.0)),
        dtype=np.float32,
    )
    grain = np.clip(flank - flank_blur, -14.0, 14.0)
    # Ping-pong mirror both vertically and horizontally for 100% seamless tileable parchment grain
    g_h = np.concatenate([grain, grain[:, ::-1, :]], axis=1)
    g_hv = np.concatenate([g_h, g_h[::-1, :, :]], axis=0)
    reps_y = (h // g_hv.shape[0]) + 2
    reps_x = (w // g_hv.shape[1]) + 2
    grain_full = np.tile(g_hv, (reps_y, reps_x, 1))[:h, :w, :]

    # 3. Softly feather the mask so grain transitions seamlessly into surrounding original pixels
    m_soft = np.asarray(
        Image.fromarray((mask.astype(np.uint8) * 255), mode="L").filter(ImageFilter.GaussianBlur(radius=3.5)),
        dtype=np.float32,
    ) / 255.0
    m_inner = m_soft[:, :, None] * mask[:, :, None].astype(np.float32)

    healed_rgb = np.clip(np.round(base_rgb + grain_full * m_inner * 0.90), 0, 255).astype(np.uint8)
    out = arr.copy()
    out[:, :, :3] = np.where(mask[:, :, None], healed_rgb, arr[:, :, :3])
    out[:, :, 3][mask] = 255
    return out


def localize_gameover_saf(arch: SafArchive) -> SafArchive:
    """Localize Misc/GAMEOVER.SAF frames p54..p139 ('敗陣' -> 'DEFEAT') while preserving petals & plaque."""
    tcache: Dict[int, np.ndarray] = {}
    pics = [decode_picture_rgba(arch, i, tile_cache=tcache) for i in range(len(arch.pictures))]

    # Extract exact '敗陣' silhouette+glow mask as the UNION of p70 (peak crimson glow) and p139 (settled)
    # CRITICAL: Pure-black '敗陣' brush strokes are encoded as alpha=0 transparent cutouts over the plaque!
    h, w = pics[139].shape[:2]
    text_mask_full = np.zeros((h, w), dtype=bool)
    for ref_pid in (65, 70, 80, 139):
        roi = pics[ref_pid][12:182, 106:208]
        is_trans_cutout = roi[:, :, 3] < 128
        is_charcoal = (roi[:, :, :3].mean(axis=-1) < 92) & (roi[:, :, 3] >= 128)
        is_red_glow = (roi[:, :, 0] > 100) & (roi[:, :, 1] < 65) & (roi[:, :, 2] < 58) & (roi[:, :, 3] >= 128)
        text_mask_full[12:182, 106:208] |= is_trans_cutout | is_charcoal | is_red_glow
    # Dilate by 4px to capture 100% of peak crimson glow fringe across all frames
    tm_dil = np.array(
        Image.fromarray((text_mask_full.astype(np.uint8) * 255), mode="L").filter(ImageFilter.MaxFilter(9))
    ) > 128
    # Clamp strictly inside the plaque interior so dark top/bottom ornate borders stay 100% intact
    tm_dil[:25, :] = False
    tm_dil[171:, :] = False
    tm_dil[:, :104] = False
    tm_dil[:, 210:] = False

    # Pre-render 'DEFEAT' overlay layers with smooth 8-bit alpha for clean compositing onto plaque (p54..p139)
    f_defeat = _load_serif_font(44, bold=True)
    blank = np.zeros((h, w, 4), dtype=np.uint8)
    stamp_full = _draw_styled_text(
        blank,
        "DEFEAT",
        cx=160,
        cy=98,
        font=f_defeat,
        fill=(28, 22, 20, 255),
        outline=(190, 22, 12, 255),
        outline_px=1,
        glow=(235, 34, 18, 240),
        glow_radius=3.5,
        shadow=(12, 4, 4, 245),
        shadow_offset=(2, 2),
        binarize_alpha=False,
    )
    stamp_glow_only = _draw_styled_text(
        blank,
        "DEFEAT",
        cx=160,
        cy=98,
        font=f_defeat,
        fill=(150, 20, 12, 210),
        glow=(225, 28, 14, 225),
        glow_radius=3.0,
        binarize_alpha=False,
    )

    for pid in range(54, len(pics)):
        arr = pics[pid].copy()
        # Preserve moving bright crimson petals strictly OUTSIDE the dilated calligraphy+glow zone
        petal_mask = (arr[:, :, 0] > 175) & (arr[:, :, 1] < 32) & (arr[:, :, 2] < 32) & (arr[:, :, 3] >= 128) & (~tm_dil)
        # Check if plaque exists in this frame (left/right plaque flank opaque)
        flank_opaque = (arr[40:150, 75:105, 3] >= 128).mean() > 0.35
        if flank_opaque:
            # Heal BOTH opaque dark/glow AND alpha=0 transparent cutouts inside tm_dil using mirrored plaque grain!
            arr = heal_gameover_plaque(arr, tm_dil)
        else:
            # Early emergence frame (p54..p59) before plaque fades in: zero out '敗陣' silhouette
            arr[tm_dil] = (0, 0, 0, 0)

        if pid < 60:
            alpha = (pid - 53) / 14.0
            overlay = stamp_glow_only
        elif pid < 70:
            alpha = 0.45 + 0.55 * ((pid - 60) / 10.0)
            overlay = stamp_full
        else:
            alpha = 1.0
            overlay = stamp_full

        ov_a = (overlay[:, :, 3:4].astype(np.float32) / 255.0) * alpha
        blended = arr[:, :, :3].astype(np.float32) * (1.0 - ov_a) + overlay[:, :, :3].astype(np.float32) * ov_a
        arr[:, :, :3] = np.clip(np.round(blended), 0, 255).astype(np.uint8)
        arr[:, :, 3] = np.where((arr[:, :, 3] >= 128) | ((ov_a[:, :, 0] > 0.35)), 255, 0).astype(np.uint8)

        if pid < 95 and petal_mask.any():
            arr[petal_mask] = pics[pid][petal_mask]

        pics[pid] = arr

    return rebuild_pictures_from_rgba(arch, pics, deduplicate_tiles=True)


# ---------------------------------------------------------------------------
# 3. Phase & Turn Banners: Misc/Cha_tur.saf
# ---------------------------------------------------------------------------

def localize_cha_tur_saf(arch: SafArchive) -> SafArchive:
    """Localize Misc/Cha_tur.saf: ALLY PHASE (p0..13), ENEMY PHASE (p39..53), Turn counter (p28..38)."""
    tcache: Dict[int, np.ndarray] = {}
    pics = [decode_picture_rgba(arch, i, tile_cache=tcache) for i in range(len(arch.pictures))]

    f_banner = _load_serif_font(13, bold=True)
    f_iso = _load_serif_font(13, bold=True)
    f_turn = _load_serif_font(17, bold=True)

    # Ally Phase animated banners p0..p12 ('陽之陣' -> 'ALLY PHASE')
    for pid in range(0, 13):
        arr = pics[pid].copy()
        h, w = arr.shape[:2]
        orig_op = arr[:, :, 3] >= 128
        # Erase original '陽之陣' strokes (x=36..114, y=0..27) by horizontal median of intact navy pixels
        roi = arr[0:27, 36:114]
        is_text = (
            (roi[:, :, 3] >= 128)
            & (roi[:, :, 0] > 65)
            & (roi[:, :, 1] > 65)
            & (roi[:, :, 2] > 65)
            & ((roi[:, :, 2].astype(np.int16) - roi[:, :, 0].astype(np.int16)) < 45)
        )
        mask = np.zeros((h, w), dtype=bool)
        mask[0:27, 36:114] = is_text
        mask = np.array(Image.fromarray((mask.astype(np.uint8) * 255), mode="L").filter(ImageFilter.MaxFilter(3))) > 128
        mask &= orig_op
        for y in range(27):
            if mask[y].any():
                clean_row = arr[y, 116:180]
                clean_op = clean_row[:, 3] >= 128
                if clean_op.any():
                    col = np.median(clean_row[clean_op][:, :3], axis=0).astype(np.uint8)
                else:
                    col = np.array([16, 24, 49], dtype=np.uint8)
                arr[y, mask[y], :3] = col
                arr[y, mask[y], 3] = 255
        arr = _draw_styled_text(
            arr,
            "ALLY PHASE",
            cx=82,
            cy=14,
            font=f_banner,
            fill=(255, 255, 255, 255),
            outline=(8, 12, 24, 255),
            outline_px=1,
        )
        pics[pid] = arr

    # Isolated Ally Phase p13 (120x48 transparent)
    p13 = np.zeros_like(pics[13])
    p13 = _draw_styled_text(
        p13,
        "ALLY PHASE",
        cx=60,
        cy=15,
        font=f_iso,
        fill=(255, 255, 255, 255),
        outline=(8, 8, 8, 255),
        outline_px=1,
        shadow=(8, 8, 8, 255),
        shadow_offset=(1, 1),
    )
    pics[13] = p13

    # Enemy Phase animated banners p39..p52 ('陰之陣' -> 'ENEMY PHASE')
    for pid in range(39, 53):
        arr = pics[pid].copy()
        h, w = arr.shape[:2]
        orig_op = arr[:, :, 3] >= 128
        roi = arr[0:27, 36:114]
        is_text = (roi[:, :, 3] >= 128) & ((roi[:, :, 1] > 42) | (roi[:, :, 2] > 42))
        mask = np.zeros((h, w), dtype=bool)
        mask[0:27, 36:114] = is_text
        mask = np.array(Image.fromarray((mask.astype(np.uint8) * 255), mode="L").filter(ImageFilter.MaxFilter(3))) > 128
        mask &= orig_op
        for y in range(27):
            if mask[y].any():
                clean_row = arr[y, 116:180]
                clean_op = clean_row[:, 3] >= 128
                if clean_op.any():
                    col = np.median(clean_row[clean_op][:, :3], axis=0).astype(np.uint8)
                else:
                    col = np.array([107, 0, 0], dtype=np.uint8)
                arr[y, mask[y], :3] = col
                arr[y, mask[y], 3] = 255
        arr = _draw_styled_text(
            arr,
            "ENEMY PHASE",
            cx=84,
            cy=14,
            font=f_banner,
            fill=(255, 255, 255, 255),
            outline=(32, 0, 0, 255),
            outline_px=1,
        )
        pics[pid] = arr

    # Isolated Enemy Phase p53 (120x48 transparent)
    p53 = np.zeros_like(pics[53])
    p53 = _draw_styled_text(
        p53,
        "ENEMY PHASE",
        cx=60,
        cy=15,
        font=f_iso,
        fill=(255, 255, 255, 255),
        outline=(8, 8, 8, 255),
        outline_px=1,
        shadow=(8, 8, 8, 255),
        shadow_offset=(1, 1),
    )
    pics[53] = p53

    # Turn counter prefix + decimal digits p28..p38 ('其, 一..九, 十' -> 'T.', '1'..'9', '0')
    # Paired with the CChaTur::DrawTurnNumber (0x004054A0) decimal patch in l10n_hook.cpp so turns 1..99
    # render cleanly in base-10 ("T. 1".."T. 10", "T. 11", "T. 20", "T. 99") on a level baseline.
    turn_labels = ["T.", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0"]
    for offset, lbl in enumerate(turn_labels):
        pid = 28 + offset
        canvas = np.zeros_like(pics[pid])
        canvas = _draw_styled_text(
            canvas,
            lbl,
            cx=11,
            cy=11,
            font=f_turn,
            fill=(255, 255, 255, 255),
            outline=(16, 16, 16, 255),
            outline_px=1,
            shadow=(16, 16, 16, 255),
            shadow_offset=(1, 1),
        )
        pics[pid] = canvas

    rebuilt = rebuild_pictures_from_rgba(arch, pics, deduplicate_tiles=True)
    # Normalize vertical baseline offset_y=0 on frames 0..10 (original Chinese '一' had offset_y=+8).
    for fidx in range(min(11, len(rebuilt.frames))):
        for lyr in rebuilt.frames[fidx].layers:
            lyr.offset_y = 0
    return rebuilt


# ---------------------------------------------------------------------------
# 4. Parchment UI Plates & Kanji Numeral Strips (12 Misc/*.SAF files)
# ---------------------------------------------------------------------------

def _erase_rect(arr: np.ndarray, x0: int, y0: int, x1: int, y1: int, fill: Tuple[int, int, int, int]) -> None:
    arr[y0:y1, x0:x1] = fill


def localize_misc_ui_and_strips(game_dir: Path, out_dir: Path) -> List[Dict]:
    """Localize all 15 Misc/*.SAF Bucket-A archives into out_dir/Misc/."""
    results: List[Dict] = []

    def _save(rel: str, arch: SafArchive, changed_pics: List[int]) -> None:
        raw = pack_saf_bytes(arch)
        dst = out_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(raw)
        results.append({"rel": rel, "bytes": len(raw), "changed_pics": changed_pics})

    # 1. Misc/Title.saf
    p_title = game_dir / "Misc" / "Title.saf"
    _save("Misc/Title.saf", localize_title_saf(parse_saf_bytes(p_title.read_bytes())), [0])

    # 2. Misc/GAMEOVER.SAF
    p_go = game_dir / "Misc" / "GAMEOVER.SAF"
    _save("Misc/GAMEOVER.SAF", localize_gameover_saf(parse_saf_bytes(p_go.read_bytes())), list(range(54, 140)))

    # 3. Misc/Cha_tur.saf
    p_ct = game_dir / "Misc" / "Cha_tur.saf"
    _save(
        "Misc/Cha_tur.saf",
        localize_cha_tur_saf(parse_saf_bytes(p_ct.read_bytes())),
        list(range(0, 14)) + list(range(28, 54)),
    )

    # 4. Misc/EE_PRO.SAF (p0 element labels + p1,p2,p3 numeral strips)
    arch = parse_saf_bytes((game_dir / "Misc" / "EE_PRO.SAF").read_bytes())
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p0 = pics[0].copy()
    for lbl, (x0, y0, x1, y1) in [
        ("FI", (4, 28, 17, 42)),
        ("LT", (4, 42, 17, 56)),
        ("IC", (4, 56, 17, 72)),
        ("IL", (81, 28, 96, 42)),
        ("LG", (81, 42, 96, 56)),
        ("DK", (81, 56, 96, 72)),
    ]:
        _erase_rect(p0, x0, y0, x1, y1, PARCHMENT_BG)
        _draw_pixel_text(p0, lbl, (x0 + x1) // 2, (y0 + y1) // 2, color=INK_DARK, compact=True)
    pics[0] = p0
    pics[1] = _render_numeral_strip(pics[1], 0, fill_rgb=(222, 49, 0), outline_rgb=(239, 222, 148))
    pics[2] = _render_numeral_strip(pics[2], 0, fill_rgb=(99, 123, 49), outline_rgb=(239, 222, 148))
    pics[3] = _render_numeral_strip(pics[3], 0, fill_rgb=(132, 49, 8), outline_rgb=(239, 222, 148))
    _save("Misc/EE_PRO.SAF", rebuild_pictures_from_rgba(arch, pics), [0, 1, 2, 3])

    # 5. Misc/Man_bri.saf (p0 MV/HP/MP, p1 LV/XP, p6 numeral strip)
    arch = parse_saf_bytes((game_dir / "Misc" / "Man_bri.saf").read_bytes())
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p0 = pics[0].copy()
    for lbl, (x0, y0, x1, y1) in [
        ("MV", (7, 15, 21, 29)),
        ("HP", (60, 3, 73, 16)),
        ("MP", (60, 16, 73, 29)),
    ]:
        _erase_rect(p0, x0, y0, x1, y1, PARCHMENT_BG)
        _draw_pixel_text(p0, lbl, (x0 + x1) // 2, (y0 + y1) // 2, color=INK_DARK, compact=True)
    pics[0] = p0
    p1 = pics[1].copy()
    for lbl, (x0, y0, x1, y1) in [("LV", (58, 3, 68, 13)), ("XP", (58, 16, 68, 26))]:
        _erase_rect(p1, x0, y0, x1, y1, PARCHMENT_BG)
        _draw_pixel_text(p1, lbl, (x0 + x1) // 2, (y0 + y1) // 2, color=INK_DARK, compact=True)
    pics[1] = p1
    pics[6] = _render_numeral_strip(pics[6], 0, fill_rgb=(132, 49, 8), outline_rgb=(239, 222, 148))
    _save("Misc/Man_bri.saf", rebuild_pictures_from_rgba(arch, pics), [0, 1, 6])

    # 6. Misc/Man_pro.saf (p0, p22 SL, p24 PS, p32 numeral strip, p35 elements)
    arch = parse_saf_bytes((game_dir / "Misc" / "Man_pro.saf").read_bytes())
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p0 = pics[0].copy()
    for lbl, (x0, y0, x1, y1), bg in [
        ("LV", (59, 4, 71, 19), PARCHMENT_BG),
        ("XP", (59, 19, 71, 32), PARCHMENT_BG),
        ("MV", (3, 20, 17, 34), PARCHMENT_BG),
        ("HP", (3, 33, 17, 47), PARCHMENT_BG),
        ("MP", (3, 46, 17, 60), PARCHMENT_BG),
        ("XN", (5, 83, 18, 101), BADGE_TAN_BG),
        ("LI", (33, 83, 46, 101), BADGE_TAN_BG),
        ("SH", (61, 83, 74, 101), BADGE_TAN_BG),
        ("MO", (89, 83, 102, 101), BADGE_TAN_BG),
        ("HN", (117, 83, 130, 101), BADGE_TAN_BG),
    ]:
        _erase_rect(p0, x0, y0, x1, y1, bg)
        _draw_pixel_text(p0, lbl, (x0 + x1) // 2, (y0 + y1) // 2, color=INK_DARK, compact=True)
    # Replace faint watermarked 封/毒 glyphs at their exact measured icon slots (x=55,y=144 and x=95,y=144, above y=161 border!)
    for lbl, (wx, wy) in [("SL", (55, 144)), ("PS", (95, 144))]:
        _erase_rect(p0, wx, wy, wx + 17, wy + 16, PARCHMENT_BG)
        _draw_pixel_text(p0, lbl, wx + 8, wy + 8, color=INK_WATERMARK, compact=True)
    pics[0] = p0

    # p22 ('封' -> 'SL') and p24 ('毒' -> 'PS')
    for pid, lbl in [(22, "SL"), (24, "PS")]:
        ico = pics[pid].copy()
        op = ico[:, :, 3] >= 128
        ys, xs = np.where(op)
        if len(ys):
            y0, y1, x0, x1 = int(ys.min()), int(ys.max()) + 1, int(xs.min()), int(xs.max()) + 1
            ico[y0:y1, x0:x1] = PARCHMENT_BG
            _draw_pixel_text(ico, lbl, (x0 + x1) // 2, (y0 + y1) // 2, color=INK_DARK, compact=False)
        pics[pid] = ico

    pics[32] = _render_numeral_strip(pics[32], 0, fill_rgb=(132, 49, 8), outline_rgb=(239, 222, 148))

    p35 = pics[35].copy()
    # Exact 15px vertical pitch measured in Man_pro.saf p35 (y=31..41, 46..56, 61..71, 76..86, 91..101, 106..116)
    for idx_el, lbl in enumerate(("FI", "LT", "IC", "IL", "LG", "DK")):
        y0 = 30 + idx_el * 15
        y1 = y0 + 13
        _erase_rect(p35, 4, y0, 17, y1, BADGE_TAN_BG)
        _draw_pixel_text(p35, lbl, 10, (y0 + y1) // 2, color=INK_DARK, compact=True)
    pics[35] = p35
    _save("Misc/Man_pro.saf", rebuild_pictures_from_rgba(arch, pics), [0, 22, 24, 32, 35])

    # 7. Misc/Maplup.saf (p11 LEVEL UP! + LV/HP/MP/SK, p12 numeral strip)
    arch = parse_saf_bytes((game_dir / "Misc" / "Maplup.saf").read_bytes())
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p11 = pics[11].copy()
    _erase_rect(p11, 18, 4, 77, 17, HEADER_STRIP_BG)
    _draw_pixel_text(p11, "LEVEL UP!", 47, 10, color=INK_DARK, compact=True, spacing=1)
    for lbl, (x0, y0, x1, y1) in [
        ("LV", (4, 17, 18, 29)),
        ("HP", (4, 29, 18, 42)),
        ("MP", (4, 42, 18, 55)),
        ("SK", (4, 111, 18, 124)),
    ]:
        _erase_rect(p11, x0, y0, x1, y1, PARCHMENT_BG)
        _draw_pixel_text(p11, lbl, (x0 + x1) // 2, (y0 + y1) // 2, color=INK_DARK, compact=True)
    pics[11] = p11
    pics[12] = _render_numeral_strip(pics[12], 0, fill_rgb=(132, 49, 8), outline_rgb=(239, 222, 148))
    _save("Misc/Maplup.saf", rebuild_pictures_from_rgba(arch, pics), [11, 12])

    # 8. Misc/MIS_BRI.SAF (p0 TRN, p1 numeral strip)
    arch = parse_saf_bytes((game_dir / "Misc" / "MIS_BRI.SAF").read_bytes())
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p0 = pics[0].copy()
    _erase_rect(p0, 112, 108, 131, 121, PARCHMENT_BG)
    _draw_pixel_text(p0, "TRN", 121, 114, color=INK_DARK, compact=True, spacing=1)
    pics[0] = p0
    pics[1] = _render_numeral_strip(pics[1], 0, fill_rgb=(132, 49, 8), outline_rgb=(239, 222, 148))
    _save("Misc/MIS_BRI.SAF", rebuild_pictures_from_rgba(arch, pics), [0, 1])

    # 9. Misc/SP_REV.SAF (p25 SOUL + XN/LI/SH/MO/HN, p18 & p27 numeral strips)
    arch = parse_saf_bytes((game_dir / "Misc" / "SP_REV.SAF").read_bytes())
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p25 = pics[25].copy()
    _erase_rect(p25, 3, 20, 29, 34, PARCHMENT_BG)
    _draw_pixel_text(p25, "SOUL", 16, 26, color=INK_MID, compact=True, spacing=1)
    for lbl, (x0, y0, x1, y1) in [
        ("XN", (5, 44, 18, 61)),
        ("LI", (33, 44, 46, 61)),
        ("SH", (61, 44, 74, 61)),
        ("MO", (89, 44, 102, 61)),
        ("HN", (117, 44, 130, 61)),
    ]:
        _erase_rect(p25, x0, y0, x1, y1, BADGE_TAN_BG)
        _draw_pixel_text(p25, lbl, (x0 + x1) // 2, (y0 + y1) // 2, color=INK_DARK, compact=True)
    pics[25] = p25
    pics[18] = _render_numeral_strip(pics[18], 0, fill_rgb=(132, 49, 8), outline_rgb=(239, 222, 148))
    pics[27] = _render_numeral_strip(pics[27], 0, fill_rgb=(99, 123, 49), outline_rgb=(239, 222, 148))
    _save("Misc/SP_REV.SAF", rebuild_pictures_from_rgba(arch, pics), [18, 25, 27])

    # 10. Misc/Sfman.saf (p2 LV, p4 numeral strip)
    arch = parse_saf_bytes((game_dir / "Misc" / "Sfman.saf").read_bytes())
    pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
    p2 = pics[2].copy()
    _erase_rect(p2, 111, 9, 125, 22, PARCHMENT_BG)
    _draw_pixel_text(p2, "LV", 118, 15, color=INK_DARK, compact=True)
    pics[2] = p2
    pics[4] = _render_numeral_strip(pics[4], 0, fill_rgb=(132, 49, 8), outline_rgb=(239, 222, 148))
    _save("Misc/Sfman.saf", rebuild_pictures_from_rgba(arch, pics), [2, 4])

    # 11-15. Dedicated kanji numeral strip archives
    strip_specs = [
        (
            "Misc/Fig_misc.saf",
            [
                (2, 0, (239, 222, 148), (8, 8, 8)),
                (4, 2, (255, 74, 8), (8, 8, 8)),
                (5, 2, (148, 206, 239), (8, 8, 8)),
            ],
        ),
        ("Misc/ITEM_PRO.SAF", [(1, 0, (132, 49, 8), (239, 222, 148))]),
        ("Misc/Item_win.saf", [(18, 0, (132, 49, 8), (239, 222, 148))]),
        ("Misc/Man_int.saf", [(44, 0, (132, 49, 8), (239, 222, 148))]),
        (
            "Misc/MAN_RES.SAF",
            [
                (65, 2, (255, 74, 8), (8, 8, 8)),
                (66, 2, (148, 206, 239), (8, 8, 8)),
            ],
        ),
    ]
    for rel, edits in strip_specs:
        arch = parse_saf_bytes((game_dir / rel).read_bytes())
        pics = [decode_picture_rgba(arch, i) for i in range(len(arch.pictures))]
        for pid, cell_start, fill_rgb, outline_rgb in edits:
            pics[pid] = _render_numeral_strip(pics[pid], cell_start, fill_rgb=fill_rgb, outline_rgb=outline_rgb)
        _save(rel, rebuild_pictures_from_rgba(arch, pics), [pid for pid, *_ in edits])

    return results


def localize_all_bucket_a(game_dir: Path, out_dir: Path, qa_dir: Optional[Path] = None) -> Dict:
    """Build all 51 Bucket-A localized .SAF files into `out_dir` (e.g., `work/smzz/game/en/`)."""
    game_root = game_dir.resolve()
    out_root = out_dir.resolve()
    if out_root == game_root:
        raise ValueError("out_dir must differ from game_dir (strictly non-destructive)")
    if out_root.is_relative_to(game_root):
        top_part = out_root.relative_to(game_root).parts[0].upper()
        if top_part in {"MISC", "STAGE", "RPG", "SPRITE", "MAGIC", "FACE", "MOVIE", "SOUND", "MUSIC", "CAMP", "SHOP"}:
            raise ValueError(f"Refusing to write into original game asset folder: {out_root}")

    written: List[Dict] = []

    # 1. All 15 Misc/*.SAF
    written.extend(localize_misc_ui_and_strips(game_root, out_root))

    # 2. All 36 Stage/Stage00..35/TANM_00..35.SAF
    clean_bg, tanm_entries = build_clean_tanm_background(game_root)
    for stage_idx, src_path in tanm_entries:
        rel = src_path.relative_to(game_root).as_posix()
        act_lbl, title_txt = TANM_TITLES[stage_idx]
        arch = parse_saf_bytes(src_path.read_bytes())
        rendered = render_tanm_card(clean_bg, act_lbl, title_txt)
        rebuilt = rebuild_pictures_from_rgba(arch, [rendered], deduplicate_tiles=True)
        raw = pack_saf_bytes(rebuilt)
        dst = out_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(raw)
        written.append({"rel": rel, "bytes": len(raw), "changed_pics": [0], "act": act_lbl, "title": title_txt})

    # Optional QA dump of localized PNGs + side-by-side contact sheets
    if qa_dir is not None:
        qa_dir.mkdir(parents=True, exist_ok=True)
        _export_qa_sheets(game_root, out_root, qa_dir, written, clean_bg)

    return {
        "total_saf_written": len(written),
        "misc_count": sum(1 for r in written if r["rel"].startswith("Misc/")),
        "tanm_count": sum(1 for r in written if r["rel"].startswith("Stage/")),
        "out_dir": str(out_root),
        "files": written,
    }


def _export_qa_sheets(
    game_dir: Path,
    en_dir: Path,
    qa_dir: Path,
    written: List[Dict],
    clean_tanm_bg: np.ndarray,
) -> None:
    """Export individual localized PNGs (for agy-vision av_check_l10n) and before/after sheets."""
    en_pngs_dir = qa_dir / "en_pngs"
    en_pngs_dir.mkdir(parents=True, exist_ok=True)
    Image.fromarray(clean_tanm_bg, mode="RGBA").save(qa_dir / "clean_tanm_bg.png")

    misc_pairs: List[Tuple[str, Image.Image, Image.Image]] = []
    tanm_pairs: List[Tuple[str, Image.Image, Image.Image]] = []

    for rec in written:
        rel = rec["rel"]
        zh_arch = parse_saf_bytes((game_dir / rel).read_bytes())
        en_arch = parse_saf_bytes((en_dir / rel).read_bytes())
        changed = rec["changed_pics"]
        # Pick representative pics for sheets (avoid dumping all 86 frames of GAMEOVER)
        if rel == "Misc/GAMEOVER.SAF":
            show_pics = [60, 70, 100, 139]
        elif rel == "Misc/Cha_tur.saf":
            show_pics = [0, 6, 13, 28, 29, 38, 39, 45, 53]
        else:
            show_pics = changed

        for pid in show_pics:
            zh_im = Image.fromarray(decode_picture_rgba(zh_arch, pid), mode="RGBA")
            en_im = Image.fromarray(decode_picture_rgba(en_arch, pid), mode="RGBA")
            safe = rel.replace("/", "__").replace(".SAF", "").replace(".saf", "")
            en_im.save(en_pngs_dir / f"{safe}_p{pid:03d}.png")
            lbl = f"{Path(rel).name} p{pid}"
            if rel.startswith("Misc/"):
                misc_pairs.append((lbl, zh_im, en_im))
            else:
                tanm_pairs.append((lbl, zh_im, en_im))

    def _save_pair_sheets(pairs: List[Tuple[str, Image.Image, Image.Image]], prefix: str, per_sheet: int = 12) -> None:
        cw, ch = 260, 165
        for bi in range(0, len(pairs), per_sheet):
            sub = pairs[bi : bi + per_sheet]
            cols = 2  # 2 pairs (4 cells) per row
            rows = math.ceil(len(sub) / cols)
            sheet = Image.new("RGB", (cols * 2 * cw, rows * ch), (24, 26, 32))
            draw = ImageDraw.Draw(sheet)
            for idx, (lbl, zh_im, en_im) in enumerate(sub):
                r, c = divmod(idx, cols)
                for side, (tag, im) in enumerate([("ZH", zh_im), ("EN", en_im)]):
                    x0 = (c * 2 + side) * cw
                    y0 = r * ch
                    draw.rectangle([x0 + 2, y0 + 2, x0 + cw - 3, y0 + ch - 18], fill=(42, 46, 54), outline=(80, 86, 98))
                    ic = im.copy()
                    # Scale tiny strips up 2x for readability, shrink huge pics cleanly
                    if max(ic.width, ic.height) <= 125:
                        ic = ic.resize((ic.width * 2, ic.height * 2), Image.NEAREST)
                    ic.thumbnail((cw - 8, ch - 24), Image.NEAREST)
                    px = x0 + (cw - ic.width) // 2
                    py = y0 + 4 + (ch - 24 - ic.height) // 2
                    sheet.paste(ic, (px, py), ic)
                    draw.text((x0 + 6, y0 + ch - 15), f"[{tag}] {lbl}", fill=(240, 235, 190) if tag == "EN" else (180, 195, 220))
            sheet.save(qa_dir / f"{prefix}_{bi // per_sheet:02d}.png")

    _save_pair_sheets(misc_pairs, "qa_misc_before_after", per_sheet=12)
    _save_pair_sheets(tanm_pairs, "qa_tanm_before_after", per_sheet=12)
