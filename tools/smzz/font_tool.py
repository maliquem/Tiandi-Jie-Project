"""Inspector and atlas/metrics exporter for Misc/Tfont.dat (smzz, 1999).

Verified against CFont (0x004162F8..0x00416624 in Sm_win2.exe):
  - File size: 330,984 B = 13,791 glyphs * 24 B (12 rows * 16-bit Big-Endian, top 12 bits)
  - Table layout in CFont::Init (0x004163C2..0x004163F1):
      [0..255]        (256 glyphs):   Single-byte ASCII (<= 0x80), advance = 6 px (sar eax, 1 @ 0x0041647E)
      [256..5656]     (5,401 glyphs): Big5 Level 1 Hanzi (0xA440..0xC67E), advance = 12 px
      [5657..13349]   (7,693 glyphs): Big5 Level 2 Hanzi (0xC940..0xF9FE), advance = 12 px
      [13350..13790]  (441 glyphs):   Big5 Symbols/Punctuation (0xA140..0xA3FE), advance = 12 px
"""

from __future__ import annotations

import json
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List

TFONT_GLYPH_BYTES = 24
TFONT_GLYPH_W = 12
TFONT_GLYPH_H = 12
TFONT_EXPECTED_GLYPHS = 13791
TFONT_EXPECTED_SIZE = TFONT_EXPECTED_GLYPHS * TFONT_GLYPH_BYTES  # 330,984 B
ENGINE_ASCII_ADVANCE_PX = 6
ENGINE_CJK_ADVANCE_PX = 12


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
    off = slot * TFONT_GLYPH_BYTES
    return [struct.unpack_from(">H", font_data, off + r * 2)[0] for r in range(TFONT_GLYPH_H)]


def inspect_tfont(tfont_path: Path) -> Dict:
    """Parse Misc/Tfont.dat and audit all printable ASCII slots 0x20..0x7E."""
    data = Path(tfont_path).read_bytes()
    if len(data) % TFONT_GLYPH_BYTES != 0:
        raise ValueError(f"Tfont.dat size {len(data)} not divisible by {TFONT_GLYPH_BYTES}")
    glyph_count = len(data) // TFONT_GLYPH_BYTES
    if glyph_count < 128:
        raise ValueError(f"Tfont.dat has only {glyph_count} glyphs (< 128 ASCII slots)")

    metrics: List[GlyphMetric] = []
    empty_printable: List[str] = []
    overflow_halfwidth: List[str] = []

    for code in range(0x20, 0x7F):
        ch = chr(code)
        rows = read_glyph_rows(data, code)
        min_x, max_x = 16, -1
        min_y, max_y = 12, -1
        for y, val in enumerate(rows):
            for x in range(12):
                if val & (0x8000 >> x):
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
        "glyph_w": TFONT_GLYPH_W,
        "glyph_h": TFONT_GLYPH_H,
        "engine_ascii_advance_px": ENGINE_ASCII_ADVANCE_PX,
        "engine_cjk_advance_px": ENGINE_CJK_ADVANCE_PX,
        "table_layout": {
            "ascii": {"start_slot": 0, "count": 256},
            "big5_level1": {"start_slot": 256, "count": 5401},
            "big5_level2": {"start_slot": 5657, "count": 7693},
            "big5_symbols": {"start_slot": 13350, "count": max(0, glyph_count - 13350)},
        },
        "printable_ascii_total": len(metrics),
        "empty_printable_ascii": empty_printable,
        "overflow_halfwidth_chars": overflow_halfwidth,
        "metrics": metrics,
    }


def export_font_assets(
    tfont_path: Path,
    atlas_out: Path,
    widths_out: Path,
    scale: int = 2,
) -> Dict:
    """Export printable ASCII (0x20..0x7E) font_atlas.png and font_widths.json."""
    from PIL import Image

    data = Path(tfont_path).read_bytes()
    audit = inspect_tfont(tfont_path)
    metrics: List[GlyphMetric] = audit["metrics"]

    # Build 16x6 grid atlas covering 0x20..0x7E (95 printable chars, 12x12 cells with 1px grid padding)
    cols, rows_n = 16, 6
    cell_w, cell_h = 14, 14  # 12x12 glyph + 1px margin
    img = Image.new("RGBA", (cols * cell_w, rows_n * cell_h), (20, 20, 26, 255))
    px = img.load()

    for idx, m in enumerate(metrics):
        gx = (idx % cols) * cell_w
        gy = (idx // cols) * cell_h
        # Draw subtle 6px half-width boundary guide line inside each cell
        for y in range(1, 13):
            px[gx + 1 + ENGINE_ASCII_ADVANCE_PX, gy + y] = (48, 48, 70, 255)
        rows = read_glyph_rows(data, m.code)
        for y, val in enumerate(rows):
            for x in range(12):
                if val & (0x8000 >> x):
                    # Highlight pixels extending past 6px half-width advance in amber for QA visibility
                    color = (255, 190, 90, 255) if x >= ENGINE_ASCII_ADVANCE_PX else (245, 245, 250, 255)
                    px[gx + 1 + x, gy + 1 + y] = color

    if scale > 1:
        img = img.resize((img.width * scale, img.height * scale), Image.Resampling.NEAREST)

    atlas_out.parent.mkdir(parents=True, exist_ok=True)
    img.save(atlas_out)

    # Export font_widths.json compatible with gametrans / agy-vision & our wordwrap tool.
    # "widths" reflects the live CFont VWF pixel advances patched by runtime/smzz/src/l10n_hook.cpp;
    # "fixed_halfwidth_px" preserves the unmodified 1999 engine advance (6 px) for reference.
    fixed_widths_map: Dict[str, int] = {}
    vwf_recommended_px: Dict[str, int] = {}
    glyph_details: Dict[str, Dict] = {}

    for m in metrics:
        fixed_widths_map[m.char] = m.engine_advance_px
        vwf_w = 4 if m.code == 0x20 else max(3, min(11, (m.ink_max_x + 2) if not m.is_blank else 4))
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
        "source_font": "Misc/Tfont.dat",
        "encoding": "cp950",
        "glyph_w": TFONT_GLYPH_W,
        "glyph_h": TFONT_GLYPH_H,
        "vwf_enabled": True,
        "fixed_halfwidth_px": ENGINE_ASCII_ADVANCE_PX,
        "default_glyph_px": ENGINE_ASCII_ADVANCE_PX,
        "space_px": vwf_recommended_px[" "],
        "default_ascii_px": ENGINE_ASCII_ADVANCE_PX,
        "default_cjk_px": ENGINE_CJK_ADVANCE_PX,
        "char_gap_px": 0,
        "tracking_px": 0,
        "line_gap_px": 1,
        "line_step_px": 13,
        "line_height_px": 13,
        "default_var_px": 60,
        "tag_widths_px": {
            "%X": 24,
            "%d": 24,
            "%s": 60,
            "<VAR:0>": 60,
            "<VAR:1>": 60,
            "<VAR:2>": 60,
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
