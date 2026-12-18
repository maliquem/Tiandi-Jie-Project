"""Pixel-accurate English word-wrapper and physical budget validator for hsj (640x480, font20/sfont20/Font24)."""

from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Dict, List, Optional

from .font_tool import ENGINE_ASCII_ADVANCE_PX, ENGINE_CJK_ADVANCE_PX
from .msg_codec import encode_line_text

# Inline zero-width control tags measured across all 225 active hsj Mp*.msg files:
#   =0 (reset color), =b (blue), =r (red), /s (slow), /n (normal speed),
#   /t (choice item), /q (end choices), /z (yes/no prompt), #c... (color hex)
_TAG_TOKEN_RE = re.compile(
    r"(=[0br]|/[snqtz]|<COLOR:#[0-9A-Fa-f]{6},#[0-9A-Fa-f]{6}>|<VAR:\d+>|<RAW:[0-9A-Fa-f]{2}>|#c(?:%x|[0-9A-Fa-f]+))"
)


def char_advance_px(
    ch: str,
    widths: Optional[Dict[str, int]] = None,
    char_gap_px: int = 0,
) -> int:
    if widths and ch in widths:
        return widths[ch] + char_gap_px
    return (ENGINE_ASCII_ADVANCE_PX if ord(ch) < 0x80 else ENGINE_CJK_ADVANCE_PX) + char_gap_px


def measure_line_px(
    line: str,
    widths: Optional[Dict[str, int]] = None,
    char_gap_px: int = 0,
    var_reserve_px: int = 100,
    parse_tags: bool = True,
) -> int:
    """Measure rendered pixel width of a single line (excluding zero-width inline control tags)."""
    if not parse_tags:
        return sum(char_advance_px(ch, widths=widths, char_gap_px=char_gap_px) for ch in line)

    total = 0
    for idx, part in enumerate(_TAG_TOKEN_RE.split(line)):
        if not part:
            continue
        if idx % 2 == 1:
            if part.startswith("<VAR:"):
                total += var_reserve_px
            continue
        for ch in part:
            total += char_advance_px(ch, widths=widths, char_gap_px=char_gap_px)
    return total


def wrap_english_msg(
    text: str,
    max_width_px: int = 440,
    widths: Optional[Dict[str, int]] = None,
    char_gap_px: int = 0,
    var_reserve_px: int = 100,
) -> str:
    """Word-wrap English prose to fit within max_width_px using explicit '\\n' (0x00 0x01)."""
    space_w = char_advance_px(" ", widths=widths, char_gap_px=char_gap_px)
    wrapped_paragraphs: List[str] = []

    for para in text.split("\n"):
        if not para.strip():
            wrapped_paragraphs.append(para)
            continue

        lines: List[str] = []
        cur_line = ""
        cur_w = 0
        pending_tags = ""

        for tok in para.split():
            if "<VAR:" not in tok and not _TAG_TOKEN_RE.sub("", tok):
                pending_tags += tok
                continue

            word = pending_tags + tok
            pending_tags = ""
            word_w = measure_line_px(
                word, widths=widths, char_gap_px=char_gap_px, var_reserve_px=var_reserve_px
            )
            if not cur_line:
                cur_line = word
                cur_w = word_w
            elif cur_w + space_w + word_w <= max_width_px:
                cur_line += " " + word
                cur_w += space_w + word_w
            else:
                lines.append(cur_line)
                cur_line = word
                cur_w = word_w

        if pending_tags:
            cur_line += pending_tags
        if cur_line:
            lines.append(cur_line)
        wrapped_paragraphs.append("\n".join(lines))

    return "\n".join(wrapped_paragraphs)


@dataclass
class ValidationIssue:
    entry_id: str
    kind: str
    message: str


def validate_entry_budget(
    entry_id: str,
    text: str,
    *,
    max_width_px: int = 0,
    max_lines: int = 0,
    max_bytes: int = 0,
    is_msg: bool = False,
    widths: Optional[Dict[str, int]] = None,
    var_reserve_px: int = 100,
) -> List[ValidationIssue]:
    """Validate an entry against CP950 encodability, byte cap, pixel width, and line cap."""
    issues: List[ValidationIssue] = []

    try:
        encoded = encode_line_text(text, has_terminator=False) if is_msg else text.encode("cp950")
    except ValueError as exc:
        issues.append(ValidationIssue(entry_id, "encoding", str(exc)))
        return issues
    except UnicodeEncodeError as exc:
        issues.append(ValidationIssue(entry_id, "encoding", f"Non-CP950 char: {exc}"))
        return issues

    if not is_msg and b"\x00" in encoded:
        issues.append(ValidationIssue(entry_id, "encoding", "Embedded NUL byte not allowed"))

    if max_bytes > 0 and len(encoded) > max_bytes:
        issues.append(
            ValidationIssue(
                entry_id,
                "max_bytes",
                f"{len(encoded)} B exceeds max_bytes={max_bytes} B",
            )
        )

    lines = text.split("\n")
    if max_lines > 0 and len(lines) > max_lines:
        issues.append(
            ValidationIssue(
                entry_id,
                "max_lines",
                f"{len(lines)} lines exceeds max_lines={max_lines}",
            )
        )

    if max_width_px > 0:
        for i, line in enumerate(lines):
            w = measure_line_px(line, widths=widths, var_reserve_px=var_reserve_px, parse_tags=is_msg)
            if w > max_width_px:
                issues.append(
                    ValidationIssue(
                        entry_id,
                        "max_width_px",
                        f"line {i + 1} width {w} px exceeds max_width_px={max_width_px} px ({line!r})",
                    )
                )

    return issues
