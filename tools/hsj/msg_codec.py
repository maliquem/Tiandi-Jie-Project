"""Loss-less codec for hsj .MSG dialogue archives, .LIS/.LST tables, and .EVE speaker extraction.

Verified empirically against hsj v1.06E:
  - 225 active loose Mp*.msg files (Multimedia/Map/Dat/Mp*.msg, updated by Patch106e)
  - 227 packed .MSG files inside Multimedia/Map/Dat/Dat.dat (225 shadowed + 2 dev stubs TEST.MSG/TEST1.MSG)
  - 11 loose Mp*.eve files + 230 packed .EVE files inside Dat.dat
  - Sys.DAT::NAMELIST.LIS (102 slots, 97 speaker names) and Sys.DAT::PROMPT.LST (57 slots, 56 quest prompts)

  .MSG Binary layout:
    Header (8 B):
      uint32 num_groups (= 130)
      uint32 first_group_offset (= 8 + num_groups * 16 = 2088)
    Group directory (num_groups * 16 B):
      uint32 group_offset (absolute file offset)
      uint32 line_count
      uint32 reserved (0)
      uint32 group_byte_size
    Group block (at group_offset):
      uint32 group_flags (0)
      uint32 line_offsets[line_count] (absolute file offsets)
      byte[] packed line streams (CP950 + 0x00 0x01 newline + 0x00 0x02 terminator)

  .LIS / .LST Binary layout (NAMELIST.LIS & PROMPT.LST):
    Header (28 B = 0x1C B):
      uint32 version (1), uint32 glyph_w (24), uint32 glyph_h (24),
      uint32 count, uint32 reserved1 (0), uint32 payload_plus_table (len - 24), uint32 reserved2 (0)
    Offset table (count * 4 B at 0x1C):
      uint32 entry_offsets[count] (absolute file offsets)
    Entries:
      CP950 text + 0x00 0x02 terminator

  .EVE dialogue instruction (hsj):
    Opcode 0x05 (12 bytes):
      +0x00 uint32 opcode (0x05)
      +0x04 uint8  speaker_id (index into Sys.DAT::NAMELIST.LIS)
      +0x05 uint8  expression_id
      +0x06 uint8  box_side
      +0x07 uint16 msg_line_index (within same group_index)
      +0x09 uint16 reserved
      +0x0B uint8  box_mode
"""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple

_TAG_RE = re.compile(
    r"<COLOR:#([0-9A-Fa-f]{6}),#([0-9A-Fa-f]{6})>"
    r"|<VAR:(\d+)>"
    r"|<RAW:([0-9A-Fa-f]{2})>"
)

DEV_TEST_MSG_NAMES = {"test.msg", "test1.msg"}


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


@dataclass
class LisEntry:
    index: int
    text: str
    has_terminator: bool = True

    @property
    def key(self) -> str:
        return f"n{self.index:03d}"


@dataclass
class LisArchive:
    version: int
    glyph_w: int
    glyph_h: int
    reserved1: int
    reserved2: int
    entries: List[LisEntry] = field(default_factory=list)


def decode_line_bytes(raw: bytes) -> Tuple[str, bool]:
    """Decode one .MSG/.LIS/.LST entry byte stream into tagged text and terminator flag."""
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
        elif b > 0x80 and pos + 1 < n and raw[pos + 1] != 0x00:
            pair = raw[pos : pos + 2]
            try:
                ch = pair.decode("cp950")
                if ch.encode("cp950") == pair:
                    out.append(ch)
                    pos += 2
                    continue
            except UnicodeDecodeError:
                pass
            out.append(f"<RAW:{b:02X}>")
            pos += 1
        else:
            if b < 0x20 or b >= 0x7F:
                out.append(f"<RAW:{b:02X}>")
            else:
                out.append(chr(b))
            pos += 1

    return "".join(out), has_terminator


def encode_line_text(text: str, has_terminator: bool = True) -> bytes:
    """Encode tagged text back into a .MSG/.LIS/.LST entry byte stream."""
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
    if first_group_offset != expected_hdr or expected_hdr > len(data):
        raise ValueError(
            f".MSG header mismatch: first_group_offset={first_group_offset}, expected={expected_hdr}, len={len(data)}"
        )

    groups: List[MsgGroup] = []
    for g_idx in range(num_groups):
        g_off, line_count, reserved, g_size = struct.unpack_from("<4I", data, 8 + g_idx * 16)
        g_end = g_off + g_size
        if g_off < expected_hdr or g_end > len(data) or g_off + 4 + 4 * line_count > g_end:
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


def parse_lis_bytes(data: bytes) -> LisArchive:
    """Parse a .LIS/.LST binary buffer (NAMELIST.LIS or PROMPT.LST) into a LisArchive."""
    if len(data) < 28:
        raise ValueError(f".LIS buffer too small ({len(data)} B)")
    ver, gw, gh, count, res1, payload_sz, res2 = struct.unpack_from("<7I", data, 0)
    table_end = 28 + count * 4
    if table_end > len(data):
        raise ValueError(f".LIS offset table ({table_end} B) exceeds size ({len(data)} B)")
    offsets = struct.unpack_from(f"<{count}I", data, 28)
    entries: List[LisEntry] = []
    for i in range(count):
        start = offsets[i]
        end = offsets[i + 1] if i + 1 < count else len(data)
        if start < table_end or end < start or end > len(data):
            raise ValueError(f".LIS entry {i} invalid span {start}..{end}")
        text, has_term = decode_line_bytes(data[start:end])
        entries.append(LisEntry(index=i, text=text, has_terminator=has_term))
    return LisArchive(version=ver, glyph_w=gw, glyph_h=gh, reserved1=res1, reserved2=res2, entries=entries)


def pack_lis_bytes(
    archive: LisArchive,
    overrides: Optional[Dict[str, str]] = None,
) -> bytes:
    """Pack a LisArchive back into a .LIS/.LST binary buffer."""
    if overrides is not None:
        valid_keys = {e.key for e in archive.entries}
        unknown = sorted(set(overrides) - valid_keys)
        if unknown:
            raise ValueError(f"Unknown .LIS override key(s): {unknown[:5]}")

    count = len(archive.entries)
    data_start = 28 + count * 4
    offsets: List[int] = []
    payload = bytearray()

    for e in archive.entries:
        offsets.append(data_start + len(payload))
        if overrides is not None and e.key in overrides:
            txt = overrides[e.key]
            encoded = encode_line_text(txt, has_terminator=e.has_terminator or bool(txt))
        else:
            encoded = encode_line_text(e.text, has_terminator=e.has_terminator)
        payload.extend(encoded)

    total_len = data_start + len(payload)
    out = bytearray()
    out.extend(
        struct.pack(
            "<7I",
            archive.version,
            archive.glyph_w,
            archive.glyph_h,
            count,
            archive.reserved1,
            total_len - 24,
            archive.reserved2,
        )
    )
    if count:
        out.extend(struct.pack(f"<{count}I", *offsets))
    out.extend(payload)
    return bytes(out)


def discover_msg_files(game_dir: Path) -> List[Path]:
    """Find all loose .MSG files in work/hsj/game/, excluding localization overlays."""
    found: List[Path] = []
    for p in sorted(game_dir.rglob("*.[mM][sS][gG]")):
        top = p.relative_to(game_dir).parts[0].lower()
        if top in {"en", "pt-br", "es"}:
            continue
        found.append(p)
    return found


def parse_eve_speakers(eve_data: bytes) -> Dict[Tuple[int, int], int]:
    """Map (group_index, msg_line_index) -> NAMELIST.LIS speaker_id via hsj .EVE opcode 0x05."""
    if len(eve_data) < 8:
        return {}
    num_groups, first_off = struct.unpack_from("<II", eve_data, 0)
    if first_off != 8 + num_groups * 16 or first_off > len(eve_data):
        return {}

    speakers: Dict[Tuple[int, int], int] = {}
    for g_idx in range(num_groups):
        g_off, insn_cnt, _, g_size = struct.unpack_from("<4I", eve_data, 8 + g_idx * 16)
        g_end = g_off + g_size
        table_end = g_off + 4 + 4 * insn_cnt
        if insn_cnt == 0 or g_off < first_off or g_end > len(eve_data) or table_end > g_end:
            continue
        offs = struct.unpack_from(f"<{insn_cnt}I", eve_data, g_off + 4)
        for i in range(insn_cnt):
            s = offs[i]
            e = offs[i + 1] if i + 1 < insn_cnt else g_end
            if s < table_end or e > g_end or e < s:
                continue
            if e - s == 12 and struct.unpack_from("<I", eve_data, s)[0] == 0x05:
                spk_id = eve_data[s + 4]
                line_idx = struct.unpack_from("<H", eve_data, s + 7)[0]
                if spk_id > 0:
                    speakers.setdefault((g_idx, line_idx), spk_id)
    return speakers


@dataclass
class LiveMsgSource:
    """Authoritative v1.06E .MSG source (loose file on disk or DAT-only fallback) + resolved .EVE bytes."""

    rel_id: str
    source_kind: str
    msg_bytes: bytes
    eve_bytes: Optional[bytes]
    dat_rel_path: Optional[str] = None
    dat_member: Optional[str] = None


def discover_live_msg_sources(game_dir: Path, include_dev_tests: bool = False) -> List[LiveMsgSource]:
    """Discover all authoritative v1.06E .MSG sources, pairing loose .EVE with Dat.dat::*.EVE fallback."""
    from .dat_codec import discover_vfs_dat_files, list_dat_toc, parse_dat_bytes

    # Pre-index packed .EVE inside Dat.dat (or any VFS .DAT containing .EVE) for speaker attribution
    packed_eves: Dict[str, bytes] = {}
    dat_with_msgs: List[Tuple[Path, object]] = []
    for dat_p in discover_vfs_dat_files(game_dir, max_size_bytes=50_000_000):
        toc = list_dat_toc(dat_p)
        has_msg = any(name.lower().endswith(".msg") for name, _, _ in toc)
        has_eve = any(name.lower().endswith(".eve") for name, _, _ in toc)
        if not (has_msg or has_eve):
            continue
        arch = parse_dat_bytes(dat_p.read_bytes())
        if has_eve:
            for e in arch.iter_files():
                if e.name.lower().endswith(".eve"):
                    packed_eves[e.name.lower()] = e.payload
        if has_msg:
            dat_with_msgs.append((dat_p, arch))

    sources: List[LiveMsgSource] = []
    loose_names: set[str] = set()
    dir_files_cache: Dict[Path, Dict[str, Path]] = {}

    for p in discover_msg_files(game_dir):
        rel = p.relative_to(game_dir).as_posix()
        base_l = p.name.lower()
        loose_names.add(base_l)
        # Prefer loose .eve (Patch106e updated 11 .eve files), else packed Dat.dat::*.EVE
        eve_name = p.with_suffix(".eve").name.lower()
        siblings = dir_files_cache.get(p.parent)
        if siblings is None:
            siblings = {cand.name.lower(): cand for cand in p.parent.iterdir() if cand.is_file()}
            dir_files_cache[p.parent] = siblings
        loose_eve = siblings.get(eve_name)
        if loose_eve is not None:
            eve_bytes = loose_eve.read_bytes()
        else:
            eve_bytes = packed_eves.get(eve_name)
        sources.append(LiveMsgSource(rel_id=rel, source_kind="loose", msg_bytes=p.read_bytes(), eve_bytes=eve_bytes))

    seen_dat_only: set[str] = set()
    for dat_p, arch in dat_with_msgs:
        dat_rel = dat_p.relative_to(game_dir).as_posix()
        for entry in arch.iter_files():
            if not entry.rel_path.lower().endswith(".msg"):
                continue
            base = entry.rel_path.rsplit("/", 1)[-1].lower()
            if base in loose_names or base in seen_dat_only:
                continue
            if not include_dev_tests and base in DEV_TEST_MSG_NAMES:
                continue
            seen_dat_only.add(base)
            eve_key = base[:-4] + ".eve"
            sources.append(
                LiveMsgSource(
                    rel_id=f"{dat_rel}::{entry.rel_path}",
                    source_kind="dat",
                    msg_bytes=entry.payload,
                    eve_bytes=packed_eves.get(eve_key),
                    dat_rel_path=dat_rel,
                    dat_member=entry.rel_path,
                )
            )

    return sources
