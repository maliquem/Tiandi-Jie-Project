"""Pixel-accurate English word-wrapper and physical budget validator for smzz.

All text box dimensions verified against Sm_win2.exe disassembly:
  - CMessageBox (MSG_BOX.SAF frame 0 = 315x61 px):
      no portrait    : X=[9..306]   -> 297 px (49 ASCII @ 6 px), 4 lines/page (Y=4,17,30,43)
      portrait (L/R) : X=[122..306] or [9..193] -> 184 px (30 ASCII @ 6 px), 4 lines/page
      choice option  : single line, <= 168 px safe (after cursor icon + 4 px gap)
  - Item_dat / Mag_dat desc (0x0041C070):
      engine byte-splits at 42 B/line x 2 lines (252 px), max 60 B stored
  - SDES_xx win_cond / lose_cond (0x0042FBC7 / 0x0042FD04):
      engine byte-splits at 26 B/line x 2 lines (156 px), max 52 B stored
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Dict, List, Optional

from .font_tool import ENGINE_ASCII_ADVANCE_PX, ENGINE_CJK_ADVANCE_PX
from .msg_codec import encode_line_text

_TAG_TOKEN_RE = re.compile(
    r"(<COLOR:#[0-9A-Fa-f]{6},#[0-9A-Fa-f]{6}>|<VAR:\d+>|<RAW:[0-9A-Fa-f]{2}>)"
)


def char_advance_px(
    ch: str,
    widths: Optional[Dict[str, int]] = None,
    char_gap_px: int = 0,
) -> int:
    if widths and ch in widths:
        return widths[ch] + char_gap_px
    return (ENGINE_ASCII_ADVANCE_PX if ord(ch) <= 0x80 else ENGINE_CJK_ADVANCE_PX) + char_gap_px


def measure_line_px(
    line: str,
    widths: Optional[Dict[str, int]] = None,
    char_gap_px: int = 0,
    var_reserve_px: int = 60,
) -> int:
    """Measure rendered pixel width of a single line (excluding control tags)."""
    total = 0
    for part in _TAG_TOKEN_RE.split(line):
        if not part:
            continue
        if part.startswith("<VAR:"):
            total += var_reserve_px
        elif part.startswith("<COLOR:") or part.startswith("<RAW:"):
            continue
        else:
            for ch in part:
                total += char_advance_px(ch, widths=widths, char_gap_px=char_gap_px)
    return total


def wrap_english_msg(
    text: str,
    max_width_px: int = 184,
    widths: Optional[Dict[str, int]] = None,
    char_gap_px: int = 0,
    var_reserve_px: int = 60,
) -> str:
    """Word-wrap English prose to fit within max_width_px using explicit '\\n' (0x00 0x01).

    Preserves existing paragraph breaks ('\\n') and inline <COLOR:...>/<VAR:...> tags.
    """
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
            # Standalone zero-width tag token (<COLOR:...>/<RAW:...>) attaches to next word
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


def wrap_fixed_column_dat(
    text: str,
    col_bytes: int,
    max_bytes: int,
    max_width_px: int = 0,
    widths: Optional[Dict[str, int]] = None,
) -> str:
    """Word-wrap English text for engine byte-count splitters (SDES 26 B/line, Item/Mag 42 B/line).

    Because CMisBri (0x0042FBC7) and the help bar (0x0041C070) ignore '\\n' and wrap purely
    at `col_bytes`, padding line 1 with trailing spaces to `col_bytes` makes line 2 start
    cleanly on a word boundary — provided total bytes <= max_bytes and visible line 1 width
    fits max_width_px under the active VWF table.
    """
    clean = " ".join(text.split())
    if col_bytes <= 0:
        return clean
    enc = clean.encode("cp950")
    if len(enc) <= col_bytes and (
        max_width_px <= 0 or measure_line_px(clean, widths=widths) <= max_width_px
    ):
        return clean

    words = clean.split(" ")
    line1_words: List[str] = []
    line1_len = 0
    idx = 0
    while idx < len(words):
        w_len = len(words[idx].encode("cp950"))
        add = w_len if not line1_words else 1 + w_len
        if line1_len + add > col_bytes:
            break
        cand = " ".join(line1_words + [words[idx]])
        if max_width_px > 0 and measure_line_px(cand, widths=widths) > max_width_px:
            break
        line1_words.append(words[idx])
        line1_len += add
        idx += 1

    if not line1_words:
        # Single word exceeds col_bytes; caller validation will catch overflow
        return clean

    line1 = " ".join(line1_words)
    line2 = " ".join(words[idx:])
    padded = line1 + (" " * (col_bytes - len(line1.encode("cp950")))) + line2
    if len(padded.encode("cp950")) <= max_bytes:
        return padded
    return clean


@dataclass
class ValidationIssue:
    entry_id: str
    kind: str
    message: str


def _split_fixed_col_cp950(encoded: bytes, col_bytes: int) -> List[str]:
    """Split CP950 bytes into visual lines matching Sm_win2.exe byte-count wrappers."""
    lines: List[str] = []
    pos = 0
    n = len(encoded)
    while pos < n:
        end = pos
        while end < n:
            step = 2 if encoded[end] > 0x80 else 1
            if end + step - pos > col_bytes:
                if end == pos:
                    end += step
                break
            end += step
        lines.append(encoded[pos:end].decode("cp950"))
        pos = end
    return lines or [""]


def validate_entry_budget(
    entry_id: str,
    text: str,
    *,
    max_width_px: int = 0,
    max_lines: int = 0,
    max_bytes: int = 0,
    max_line_bytes: int = 0,
    is_msg: bool = False,
    widths: Optional[Dict[str, int]] = None,
    var_reserve_px: int = 60,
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
    if not is_msg and (max_bytes > 0 or max_line_bytes > 0) and ("\n" in text or "\r" in text):
        issues.append(
            ValidationIssue(entry_id, "encoding", "Literal CR/LF not supported in fixed .DAT fields")
        )

    if max_bytes > 0 and len(encoded) > max_bytes:
        issues.append(
            ValidationIssue(
                entry_id,
                "max_bytes",
                f"{len(encoded)} B exceeds max_bytes={max_bytes} B",
            )
        )

    lines = _split_fixed_col_cp950(encoded, max_line_bytes) if max_line_bytes > 0 else text.split("\n")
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
            # Fixed-column .DAT lines pad line 1 with trailing spaces to col_bytes; ignore invisible trailing padding.
            vis_line = line.rstrip(" ") if max_line_bytes > 0 else line
            w = measure_line_px(vis_line, widths=widths, var_reserve_px=var_reserve_px)
            if w > max_width_px:
                issues.append(
                    ValidationIssue(
                        entry_id,
                        "max_width_px",
                        f"line {i+1} width {w} px exceeds max_width_px={max_width_px} px ({line!r})",
                    )
                )

    return issues
