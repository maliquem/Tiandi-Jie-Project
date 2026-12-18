"""Inspector and atlas/metrics exporter for hsj bitmap fonts (sfont20.fnt, font20.fnt, Font24.fnt).

Verified empirically against work/hsj/game/Multimedia/Font/:
  - sfont20.fnt : 827,460 B = 13,791 glyphs * 60 B (20 rows * 3 B/row, 20x20 1bpp MSB-first)
  - font20.fnt  : 827,460 B = 13,791 glyphs * 60 B (20 rows * 3 B/row, 20x20 1bpp MSB-first)
  - Font24.fnt  : 703,341 B = 13,791 glyphs * 51 B (17 rows * 3 B/row, 24x17 1bpp MSB-first)
  - All three share HanTang's 13,791-glyph Big5 table (256 ASCII + 13,535 Big5 Hanzi/Symbols),
    0 empty printable ASCII glyphs (0x21..0x7E).
"""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Tuple

EXPECTED_GLYPHS = 13791


@dataclass(frozen=True)
class FontSpec:
    name: str
    rel_path: str
    glyph_w: int
    glyph_h: int
    glyph_bytes: int
    engine_ascii_advance_px: int
    engine_cjk_advance_px: int
    line_step_px: int


FONT_SPECS: Dict[str, FontSpec] = {
    "sfont20": FontSpec(
        name="sfont20",
        rel_path="Multimedia/Font/sfont20.fnt",
        glyph_w=20,
        glyph_h=20,
        glyph_bytes=60,
        engine_ascii_advance_px=10,
        engine_cjk_advance_px=20,
        line_step_px=22,
    ),
    "font20": FontSpec(
        name="font20",
        rel_path="Multimedia/Font/font20.fnt",
        glyph_w=20,
        glyph_h=20,
        glyph_bytes=60,
        engine_ascii_advance_px=10,
        engine_cjk_advance_px=20,
        line_step_px=22,
    ),
    "Font24": FontSpec(
        name="Font24",
        rel_path="Multimedia/Font/Font24.fnt",
        glyph_w=24,
        glyph_h=17,
        glyph_bytes=51,
        engine_ascii_advance_px=12,
        engine_cjk_advance_px=24,
        line_step_px=19,
    ),
}

# Primary dialogue font defaults (font20.fnt / sfont20.fnt: 20x20, 10 px ASCII / 20 px CJK)
ENGINE_ASCII_ADVANCE_PX = 10
ENGINE_CJK_ADVANCE_PX = 20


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


def read_glyph_rows(font_data: bytes, slot: int, spec: FontSpec) -> List[int]:
    off = slot * spec.glyph_bytes
    rows: List[int] = []
    for r in range(spec.glyph_h):
        b0, b1, b2 = font_data[off + r * 3 : off + r * 3 + 3]
        rows.append((b0 << 16) | (b1 << 8) | b2)
    return rows


def inspect_font(font_path: Path, spec: FontSpec) -> Dict:
    """Parse one hsj 1bpp .fnt file and audit all printable ASCII slots 0x20..0x7E."""
    data = Path(font_path).read_bytes()
    if len(data) % spec.glyph_bytes != 0:
        raise ValueError(f"{font_path.name} size {len(data)} not divisible by {spec.glyph_bytes}")
    glyph_count = len(data) // spec.glyph_bytes
    if glyph_count < 128:
        raise ValueError(f"{font_path.name} has only {glyph_count} glyphs (< 128 ASCII slots)")

    metrics: List[GlyphMetric] = []
    empty_printable: List[str] = []
    overflow_halfwidth: List[str] = []

    for code in range(0x20, 0x7F):
        ch = chr(code)
        rows = read_glyph_rows(data, code, spec)
        min_x, max_x = spec.glyph_w, -1
        min_y, max_y = spec.glyph_h, -1
        for y, val in enumerate(rows):
            for x in range(spec.glyph_w):
                if val & (0x800000 >> x):
                    min_x = min(min_x, x)
                    max_x = max(max_x, x)
                    min_y = min(min_y, y)
                    max_y = max(max_y, y)
        is_blank = max_x < 0
        ink_w = 0 if is_blank else (max_x - min_x + 1)
        overflows = (not is_blank) and (max_x >= spec.engine_ascii_advance_px)

        if code != 0x20 and is_blank:
            empty_printable.append(ch)
        if overflows:
            overflow_halfwidth.append(ch)

        metrics.append(
            GlyphMetric(
                code=code,
                char=ch,
                engine_advance_px=spec.engine_ascii_advance_px,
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
        "name": spec.name,
        "source_font": spec.rel_path,
        "file_size": len(data),
        "glyph_count": glyph_count,
        "glyph_w": spec.glyph_w,
        "glyph_h": spec.glyph_h,
        "glyph_bytes": spec.glyph_bytes,
        "engine_ascii_advance_px": spec.engine_ascii_advance_px,
        "engine_cjk_advance_px": spec.engine_cjk_advance_px,
        "line_step_px": spec.line_step_px,
        "table_layout": {
            "ascii": {"start_slot": 0, "count": 256},
            "big5_cjk_and_symbols": {"start_slot": 256, "count": max(0, glyph_count - 256)},
        },
        "printable_ascii_total": len(metrics),
        "empty_printable_ascii": empty_printable,
        "overflow_halfwidth_chars": overflow_halfwidth,
        "metrics": metrics,
    }


def _compute_vwf_map(metrics: List[GlyphMetric], spec: FontSpec) -> Tuple[Dict[str, int], Dict[str, int], Dict[str, Dict]]:
    fixed_widths_map: Dict[str, int] = {}
    vwf_recommended_px: Dict[str, int] = {}
    glyph_details: Dict[str, Dict] = {}
    space_px = max(4, spec.engine_ascii_advance_px // 2)
    min_w = max(4, spec.engine_ascii_advance_px // 2)
    max_w = spec.engine_ascii_advance_px + 2

    for m in metrics:
        fixed_widths_map[m.char] = m.engine_advance_px
        vwf_w = space_px if m.code == 0x20 else max(min_w, min(max_w, (m.ink_max_x + 2) if not m.is_blank else space_px))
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
    return fixed_widths_map, vwf_recommended_px, glyph_details


def export_font_assets(
    game_dir: Path,
    atlas_out: Path,
    widths_out: Path,
    primary_font: str = "font20",
    scale: int = 1,
) -> Dict:
    """Export combined 3-font atlas/metrics for sfont20.fnt, font20.fnt, and Font24.fnt."""
    from PIL import Image

    if primary_font not in FONT_SPECS:
        raise ValueError(f"Unknown primary_font {primary_font!r}; expected one of {list(FONT_SPECS)}")

    font_dir = Path(game_dir) / "Multimedia" / "Font"
    audits: Dict[str, Dict] = {}
    raw_fonts: Dict[str, bytes] = {}
    for key, spec in FONT_SPECS.items():
        fp = font_dir / Path(spec.rel_path).name
        if not fp.exists():
            raise FileNotFoundError(f"Missing hsj font file: {fp}")
        raw_fonts[key] = fp.read_bytes()
        audits[key] = inspect_font(fp, spec)

    # Render primary font (font20.fnt) 16x6 printable ASCII atlas (0x20..0x7E)
    pspec = FONT_SPECS[primary_font]
    paudit = audits[primary_font]
    pmetrics: List[GlyphMetric] = paudit["metrics"]
    pdata = raw_fonts[primary_font]

    cols, rows_n = 16, 6
    cell_w, cell_h = pspec.glyph_w + 2, pspec.glyph_h + 2
    img = Image.new("RGBA", (cols * cell_w, rows_n * cell_h), (20, 20, 26, 255))
    px = img.load()

    for idx, m in enumerate(pmetrics):
        gx = (idx % cols) * cell_w
        gy = (idx // cols) * cell_h
        for y in range(1, pspec.glyph_h + 1):
            px[gx + 1 + pspec.engine_ascii_advance_px, gy + y] = (48, 48, 70, 255)
        rows = read_glyph_rows(pdata, m.code, pspec)
        for y, val in enumerate(rows):
            for x in range(pspec.glyph_w):
                if val & (0x800000 >> x):
                    color = (255, 190, 90, 255) if x >= pspec.engine_ascii_advance_px else (245, 245, 250, 255)
                    px[gx + 1 + x, gy + 1 + y] = color

    if scale > 1:
        img = img.resize((img.width * scale, img.height * scale), Image.Resampling.NEAREST)

    atlas_out.parent.mkdir(parents=True, exist_ok=True)
    img.save(atlas_out)

    fixed_widths_map, vwf_recommended_px, glyph_details = _compute_vwf_map(pmetrics, pspec)

    # Include compact per-font VWF summaries for all 3 fonts (sfont20, font20, Font24)
    all_fonts_summary: Dict[str, Dict] = {}
    for key, spec in FONT_SPECS.items():
        aud = audits[key]
        f_fix, f_vwf, _ = _compute_vwf_map(aud["metrics"], spec)
        all_fonts_summary[key] = {
            "source_font": spec.rel_path,
            "file_size": aud["file_size"],
            "glyph_count": aud["glyph_count"],
            "glyph_w": spec.glyph_w,
            "glyph_h": spec.glyph_h,
            "glyph_bytes": spec.glyph_bytes,
            "engine_ascii_advance_px": spec.engine_ascii_advance_px,
            "engine_cjk_advance_px": spec.engine_cjk_advance_px,
            "line_step_px": spec.line_step_px,
            "empty_printable_ascii": aud["empty_printable_ascii"],
            "overflow_halfwidth_chars": aud["overflow_halfwidth_chars"],
            "vwf_recommended_widths": f_vwf,
            "fixed_widths": f_fix,
        }

    payload = {
        "source_font": pspec.rel_path,
        "primary_font": primary_font,
        "encoding": "cp950",
        "glyph_w": pspec.glyph_w,
        "glyph_h": pspec.glyph_h,
        "vwf_enabled": True,
        "fixed_halfwidth_px": pspec.engine_ascii_advance_px,
        "default_glyph_px": pspec.engine_ascii_advance_px,
        "space_px": vwf_recommended_px[" "],
        "default_ascii_px": pspec.engine_ascii_advance_px,
        "default_cjk_px": pspec.engine_cjk_advance_px,
        "char_gap_px": 0,
        "tracking_px": 0,
        "line_gap_px": 2,
        "line_step_px": pspec.line_step_px,
        "line_height_px": pspec.line_step_px,
        "default_var_px": 100,
        "tag_widths_px": {
            "=0": 0,
            "=b": 0,
            "=r": 0,
            "/s": 0,
            "/n": 0,
            "/t": 0,
            "/q": 0,
            "/z": 0,
            "%d": 40,
            "%s": 100,
            "#c%x": 0,
            "<VAR:0>": 100,
        },
        "glyph_count": paudit["glyph_count"],
        "table_layout": paudit["table_layout"],
        "empty_printable_ascii": paudit["empty_printable_ascii"],
        "overflow_halfwidth_chars": paudit["overflow_halfwidth_chars"],
        "glyph_widths": vwf_recommended_px,
        "widths": vwf_recommended_px,
        "vwf_recommended_widths": vwf_recommended_px,
        "fixed_widths": fixed_widths_map,
        "glyphs": glyph_details,
        "fonts": all_fonts_summary,
    }
    widths_out.parent.mkdir(parents=True, exist_ok=True)
    widths_out.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    return payload
