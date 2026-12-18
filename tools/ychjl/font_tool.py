"""Inspector and atlas/metrics exporter for multimedia/Font/font24.fnt (ychjl, 2001).

Verified against RPG.exe (0x00402AC0..0x00403300):
  - File size: 992,952 B = 13,791 glyphs * 72 B (24 rows * 3 bytes/row 1bpp Big-Endian)
  - Table layout:
      [0..255]        (256 glyphs):   Single-byte ASCII (<= 0x80), advance = 12 px (sar ebx, 1 @ 0x00402FF8)
      [256..13790]    (13,535 glyphs): Big5 Hanzi & Symbols, advance = 24 px
"""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List

FONT24_GLYPH_BYTES = 72
FONT24_GLYPH_W = 24
FONT24_GLYPH_H = 24
FONT24_EXPECTED_GLYPHS = 13791
FONT24_EXPECTED_SIZE = FONT24_EXPECTED_GLYPHS * FONT24_GLYPH_BYTES  # 992,952 B
ENGINE_ASCII_ADVANCE_PX = 12
ENGINE_CJK_ADVANCE_PX = 24


@dataclass(frozen=True)
class GlyphMetric:
    code: int
    char: str
    engine_advance_px: int
    ink_min_x: int
    ink_max_x: int
    ink_width_px: int
    ink_min_y: int
    ink_max_y: int
    is_blank: bool
    overflows_halfwidth: bool


def read_glyph_rows(font_data: bytes, slot: int) -> List[int]:
    off = slot * FONT24_GLYPH_BYTES
    rows: List[int] = []
    for r in range(FONT24_GLYPH_H):
        b0, b1, b2 = font_data[off + r * 3 : off + r * 3 + 3]
        rows.append((b0 << 16) | (b1 << 8) | b2)
    return rows


def inspect_font24(font_path: Path) -> Dict:
    """Parse multimedia/Font/font24.fnt and audit all printable ASCII slots 0x20..0x7E."""
    data = Path(font_path).read_bytes()
    if len(data) % FONT24_GLYPH_BYTES != 0:
        raise ValueError(f"font24.fnt size {len(data)} not divisible by {FONT24_GLYPH_BYTES}")
    glyph_count = len(data) // FONT24_GLYPH_BYTES
    if glyph_count < 128:
        raise ValueError(f"font24.fnt has only {glyph_count} glyphs (< 128 ASCII slots)")

    metrics: List[GlyphMetric] = []
    empty_printable: List[str] = []
    overflow_halfwidth: List[str] = []

    for code in range(0x20, 0x7F):
        ch = chr(code)
        rows = read_glyph_rows(data, code)
        min_x, max_x = 24, -1
        min_y, max_y = 24, -1
        for y, val in enumerate(rows):
            for x in range(FONT24_GLYPH_W):
                if val & (0x800000 >> x):
                    min_x = min(min_x, x)
                    max_x = max(max_x, x)
                    min_y = min(min_y, y)
                    max_y = max(max_y, y)
        is_blank = max_x < 0
        ink_w = 0 if is_blank else (max_x - min_x + 1)
        overflows = (not is_blank) and (max_x >= ENGINE_ASCII_ADVANCE_PX)

        if code != 0x20 and is_blank:
            empty_printable.append(ch)
        if overflows:
            overflow_halfwidth.append(ch)

        metrics.append(
            GlyphMetric(
                code=code,
                char=ch,
                engine_advance_px=ENGINE_ASCII_ADVANCE_PX,
                ink_min_x=-1 if is_blank else min_x,
                ink_max_x=-1 if is_blank else max_x,
                ink_width_px=ink_w,
                ink_min_y=-1 if is_blank else min_y,
                ink_max_y=-1 if is_blank else max_y,
                is_blank=is_blank,
                overflows_halfwidth=overflows,
            )
        )

    return {
        "file_size": len(data),
        "glyph_count": glyph_count,
        "glyph_w": FONT24_GLYPH_W,
        "glyph_h": FONT24_GLYPH_H,
        "engine_ascii_advance_px": ENGINE_ASCII_ADVANCE_PX,
        "engine_cjk_advance_px": ENGINE_CJK_ADVANCE_PX,
        "table_layout": {
            "ascii": {"start_slot": 0, "count": 256},
            "big5_cjk_and_symbols": {"start_slot": 256, "count": max(0, glyph_count - 256)},
        },
        "printable_ascii_total": len(metrics),
        "empty_printable_ascii": empty_printable,
        "overflow_halfwidth_chars": overflow_halfwidth,
        "metrics": metrics,
    }


def export_font_assets(
    font_path: Path,
    atlas_out: Path,
    widths_out: Path,
    scale: int = 1,
) -> Dict:
    """Export printable ASCII (0x20..0x7E) font_atlas.png and font_widths.json."""
    from PIL import Image

    data = Path(font_path).read_bytes()
    audit = inspect_font24(font_path)
    metrics: List[GlyphMetric] = audit["metrics"]

    cols, rows_n = 16, 6
    cell_w, cell_h = 26, 26  # 24x24 glyph + 1px margin
    img = Image.new("RGBA", (cols * cell_w, rows_n * cell_h), (20, 20, 26, 255))
    px = img.load()

    for idx, m in enumerate(metrics):
        gx = (idx % cols) * cell_w
        gy = (idx // cols) * cell_h
        for y in range(1, 25):
            px[gx + 1 + ENGINE_ASCII_ADVANCE_PX, gy + y] = (48, 48, 70, 255)
        rows = read_glyph_rows(data, m.code)
        for y, val in enumerate(rows):
            for x in range(FONT24_GLYPH_W):
                if val & (0x800000 >> x):
                    color = (255, 190, 90, 255) if x >= ENGINE_ASCII_ADVANCE_PX else (245, 245, 250, 255)
                    px[gx + 1 + x, gy + 1 + y] = color

    if scale > 1:
        img = img.resize((img.width * scale, img.height * scale), Image.Resampling.NEAREST)

    atlas_out.parent.mkdir(parents=True, exist_ok=True)
    img.save(atlas_out)

    fixed_widths_map: Dict[str, int] = {}
    vwf_recommended_px: Dict[str, int] = {}
    glyph_details: Dict[str, Dict] = {}

    for m in metrics:
        fixed_widths_map[m.char] = m.engine_advance_px
        vwf_w = 6 if m.code == 0x20 else max(6, min(14, (m.ink_max_x + 2) if not m.is_blank else 6))
        vwf_recommended_px[m.char] = vwf_w
        glyph_details[m.char] = {
            "code": m.code,
            "engine_advance_px": m.engine_advance_px,
            "vwf_recommended_px": vwf_w,
            "ink_min_x": m.ink_min_x,
            "ink_max_x": m.ink_max_x,
            "ink_width_px": m.ink_width_px,
            "overflows_halfwidth": m.overflows_halfwidth,
        }

    payload = {
        "source_font": "multimedia/Font/font24.fnt",
        "encoding": "cp950",
        "glyph_w": FONT24_GLYPH_W,
        "glyph_h": FONT24_GLYPH_H,
        "vwf_enabled": True,
        "fixed_halfwidth_px": ENGINE_ASCII_ADVANCE_PX,
        "default_glyph_px": ENGINE_ASCII_ADVANCE_PX,
        "space_px": vwf_recommended_px[" "],
        "default_ascii_px": ENGINE_ASCII_ADVANCE_PX,
        "default_cjk_px": ENGINE_CJK_ADVANCE_PX,
        "char_gap_px": 0,
        "tracking_px": 0,
        "line_gap_px": 0,
        "line_step_px": 22,
        "line_height_px": 22,
        "default_var_px": 120,
        "tag_widths_px": {
            "=0": 0,
            "=b": 0,
            "=r": 0,
            "/z": 0,
            "/t": 0,
            "/q": 0,
            "%d": 48,
            "%s": 120,
            "#c%x": 0,
            "%x": 0,  # gametrans tokenizes '#c%x' as '%x'; it is a colour argument, never printed
            "<VAR:0>": 120,
        },
        "glyph_count": audit["glyph_count"],
        "table_layout": audit["table_layout"],
        "empty_printable_ascii": audit["empty_printable_ascii"],
        "overflow_halfwidth_chars": audit["overflow_halfwidth_chars"],
        "glyph_widths": vwf_recommended_px,
        "widths": vwf_recommended_px,
        "vwf_recommended_widths": vwf_recommended_px,
        "fixed_widths": fixed_widths_map,
        "glyphs": glyph_details,
    }
    widths_out.parent.mkdir(parents=True, exist_ok=True)
    widths_out.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    return payload
