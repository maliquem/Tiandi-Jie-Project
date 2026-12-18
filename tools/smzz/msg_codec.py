"""Loss-less codec for smzz .MSG dialogue/message archives.

Verified against Sm_win2.exe (CMessage::Load 0x0042F830, CMessage::SelectGroup 0x0042F8C0,
CMessageBox::ParseCtrlCode 0x00434240, CMessageBox::DrawLine 0x004342D0,
CMessageBox::TickTypewriter 0x00434C30).

Binary layout:
  Header (8 B):
    uint32 num_groups
    uint32 first_group_offset (= 8 + num_groups * 16)
  Group directory (num_groups * 16 B):
    uint32 group_offset       (absolute file offset)
    uint32 line_count
    uint32 reserved           (0)
    uint32 group_byte_size
  Group block (at group_offset):
    uint32 group_flags        (0)
    uint32 line_offsets[line_count] (absolute file offsets)
    byte[] packed line streams

Line stream encoding:
  - Printable text: single-byte ASCII (<= 0x80) or 2-byte Big5/CP950 (> 0x80).
  - 0x00 0x00 <u32 1> <R_out G_out B_out> <R_fg G_fg B_fg> (12 B): <COLOR:#RRGGBB,#RRGGBB>
  - 0x00 0x00 <u32 2> <u16 slot> (8 B): <VAR:slot>
  - 0x00 0x01 (2 B): explicit newline ('\\n')
  - 0x00 0x02 (2 B): end of message entry
  - Empty slot (0 bytes): preserved via has_terminator=False
"""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

_TAG_RE = re.compile(
    r"<COLOR:#([0-9A-Fa-f]{6}),#([0-9A-Fa-f]{6})>"
    r"|<VAR:(\d+)>"
    r"|<RAW:([0-9A-Fa-f]{2})>"
)


@dataclass
class MsgEntry:
    group_index: int
    line_index: int
    text: str
    has_terminator: bool = True

    @property
    def key(self) -> str:
        return f"g{self.group_index:03d}_l{self.line_index:02d}"


@dataclass
class MsgGroup:
    index: int
    reserved: int = 0
    flags: int = 0
    entries: List[MsgEntry] = field(default_factory=list)


@dataclass
class MsgArchive:
    groups: List[MsgGroup]

    def iter_entries(self, include_empty: bool = False):
        for g in self.groups:
            for e in g.entries:
                if include_empty or e.has_terminator:
                    yield e


def decode_line_bytes(raw: bytes) -> Tuple[str, bool]:
    """Decode one .MSG entry byte stream into tagged text and terminator flag."""
    if not raw:
        return "", False

    out: List[str] = []
    pos = 0
    n = len(raw)
    has_terminator = False

    while pos < n:
        b = raw[pos]
        if b == 0x00:
            if pos + 1 >= n:
                out.append("<RAW:00>")
                pos += 1
                continue
            nxt = raw[pos + 1]
            if nxt == 0x00 and pos + 6 <= n:
                op = struct.unpack_from("<I", raw, pos + 2)[0]
                if op == 1 and pos + 12 <= n:
                    out_rgb = raw[pos + 6 : pos + 9].hex().upper()
                    fg_rgb = raw[pos + 9 : pos + 12].hex().upper()
                    out.append(f"<COLOR:#{out_rgb},#{fg_rgb}>")
                    pos += 12
                    continue
                if op == 2 and pos + 8 <= n:
                    slot = struct.unpack_from("<H", raw, pos + 6)[0]
                    out.append(f"<VAR:{slot}>")
                    pos += 8
                    continue
            elif nxt == 0x01:
                out.append("\n")
                pos += 2
                continue
            elif nxt == 0x02 and pos + 2 == n:
                has_terminator = True
                pos += 2
                continue
            out.append("<RAW:00>")
            pos += 1
        elif b > 0x80 and pos + 1 < n:
            pair = raw[pos : pos + 2]
            try:
                ch = pair.decode("cp950")
                if ch.encode("cp950") == pair:
                    out.append(ch)
                else:
                    out.append(f"<RAW:{pair[0]:02X}><RAW:{pair[1]:02X}>")
            except UnicodeDecodeError:
                out.append(f"<RAW:{pair[0]:02X}><RAW:{pair[1]:02X}>")
            pos += 2
        else:
            if b < 0x20 or b >= 0x7F:
                out.append(f"<RAW:{b:02X}>")
            else:
                out.append(chr(b))
            pos += 1

    return "".join(out), has_terminator


def encode_line_text(text: str, has_terminator: bool = True) -> bytes:
    """Encode tagged text back into a .MSG entry byte stream."""
    if not has_terminator and not text:
        return b""

    buf = bytearray()
    pos = 0
    n = len(text)

    while pos < n:
        if text[pos] == "<":
            m = _TAG_RE.match(text, pos)
            if m:
                if m.group(1) is not None:
                    buf.extend(b"\x00\x00")
                    buf.extend(struct.pack("<I", 1))
                    buf.extend(bytes.fromhex(m.group(1)))
                    buf.extend(bytes.fromhex(m.group(2)))
                elif m.group(3) is not None:
                    slot = int(m.group(3))
                    if not (0 <= slot <= 0xFFFF):
                        raise ValueError(f"Invalid <VAR:{slot}> slot out of uint16 range")
                    buf.extend(b"\x00\x00")
                    buf.extend(struct.pack("<IH", 2, slot))
                else:
                    buf.append(int(m.group(4), 16))
                pos = m.end()
                continue

        ch = text[pos]
        if ch == "\n":
            buf.extend(b"\x00\x01")
        elif ch == "\r":
            pass
        else:
            try:
                enc = ch.encode("cp950")
            except UnicodeEncodeError as exc:
                raise ValueError(
                    f"Character {ch!r} (U+{ord(ch):04X}) cannot be encoded in CP950/Big5"
                ) from exc
            if b"\x00" in enc:
                raise ValueError(f"Null byte produced for character {ch!r}")
            buf.extend(enc)
        pos += 1

    if has_terminator:
        buf.extend(b"\x00\x02")
    return bytes(buf)


def parse_msg_bytes(data: bytes) -> MsgArchive:
    """Parse a .MSG binary buffer into a MsgArchive."""
    if len(data) < 8:
        raise ValueError(f".MSG buffer too small ({len(data)} B)")
    num_groups, first_group_offset = struct.unpack_from("<II", data, 0)
    expected_hdr = 8 + num_groups * 16
    if first_group_offset != expected_hdr:
        raise ValueError(
            f".MSG header mismatch: first_group_offset={first_group_offset} != {expected_hdr}"
        )

    groups: List[MsgGroup] = []
    for g_idx in range(num_groups):
        g_off, line_count, reserved, g_size = struct.unpack_from(
            "<4I", data, 8 + g_idx * 16
        )
        g_end = g_off + g_size
        if g_end > len(data) or g_off + 4 + 4 * line_count > g_end:
            raise ValueError(f".MSG group {g_idx} bounds out of file ({g_off}..{g_end})")

        flags = struct.unpack_from("<I", data, g_off)[0]
        offsets = struct.unpack_from(f"<{line_count}I", data, g_off + 4)

        entries: List[MsgEntry] = []
        for l_idx in range(line_count):
            start = offsets[l_idx]
            end = offsets[l_idx + 1] if l_idx + 1 < line_count else g_end
            if start < g_off + 4 + 4 * line_count or end < start or end > g_end:
                raise ValueError(
                    f".MSG group {g_idx} line {l_idx} invalid span {start}..{end}"
                )
            text, has_term = decode_line_bytes(data[start:end])
            entries.append(MsgEntry(g_idx, l_idx, text, has_term))
        groups.append(MsgGroup(g_idx, reserved=reserved, flags=flags, entries=entries))

    return MsgArchive(groups=groups)


def pack_msg_bytes(
    archive: MsgArchive,
    overrides: Optional[Dict[str, str]] = None,
) -> bytes:
    """Pack a MsgArchive back into a .MSG binary buffer, recalculating all offsets."""
    if overrides is not None:
        valid_keys = {e.key for g in archive.groups for e in g.entries}
        unknown = sorted(set(overrides) - valid_keys)
        if unknown:
            raise ValueError(f"Unknown .MSG override key(s): {unknown[:5]}")

    num_groups = len(archive.groups)
    first_group_offset = 8 + num_groups * 16

    dir_entries: List[Tuple[int, int, int, int]] = []
    group_blobs: List[bytes] = []
    cur_off = first_group_offset

    for g in archive.groups:
        line_count = len(g.entries)
        line_data_start = cur_off + 4 + 4 * line_count
        line_offsets: List[int] = []
        payload = bytearray()

        for e in g.entries:
            line_offsets.append(line_data_start + len(payload))
            if overrides is not None and e.key in overrides:
                txt = overrides[e.key]
                encoded = encode_line_text(txt, has_terminator=e.has_terminator or bool(txt))
            else:
                encoded = encode_line_text(e.text, has_terminator=e.has_terminator)
            payload.extend(encoded)

        g_blob = bytearray()
        g_blob.extend(struct.pack("<I", g.flags))
        if line_count:
            g_blob.extend(struct.pack(f"<{line_count}I", *line_offsets))
        g_blob.extend(payload)

        g_size = len(g_blob)
        dir_entries.append((cur_off, line_count, g.reserved, g_size))
        group_blobs.append(bytes(g_blob))
        cur_off += g_size

    out = bytearray()
    out.extend(struct.pack("<II", num_groups, first_group_offset))
    for tup in dir_entries:
        out.extend(struct.pack("<4I", *tup))
    for blob in group_blobs:
        out.extend(blob)
    return bytes(out)
