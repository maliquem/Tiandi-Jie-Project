"""Loss-less parser and repacker for ychjl VFS .DAT archives.

Verified across all 348 VFS .DAT files in work/ychjl/game/ (9,688 embedded entries):
  Header (49 B = 0x31 B):
    +0x00 uint32 version          (1)
    +0x04 uint16 flag1            (1)
    +0x06 uint32 toc_end_quirk    (39 + n_recs * 39; original packer quirk = data_start - 10)
    +0x0A uint16 flag2            (1)
    +0x0C uint32 top_count        (number of root-level entries)
    +0x10 uint32 reserved         (0)
    +0x14 char[25] archive_name   (NUL-padded CP950)
    +0x2D uint32 first_entry_off  (0x31 = 49)

  TOC entry (39 B each, starting at 0x31):
    +0x00 uint16 is_dir           (1 = directory, 0 = file)
    +0x02 uint32 size_or_count    (child count if is_dir == 1, else byte length)
    +0x06 uint32 reserved         (0)
    +0x0A char[25] name           (NUL-padded CP950)
    +0x23 uint32 offset           (absolute file offset: next TOC record for dir, payload for file)

  Payloads:
    Contiguous byte slices starting at 0x31 + n_recs * 39.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple

VFS_HEADER_SIZE = 49  # 0x31
VFS_RECORD_SIZE = 39  # 0x27


@dataclass
class DatVfsEntry:
    index: int
    is_dir: bool
    size_or_count: int
    reserved: int
    name: str
    rel_path: str
    offset: int
    payload: bytes = b""


@dataclass
class DatVfsArchive:
    version: int
    flag1: int
    flag2: int
    top_count: int
    reserved: int
    archive_name: str
    entries: List[DatVfsEntry] = field(default_factory=list)

    def iter_files(self):
        for entry in self.entries:
            if not entry.is_dir:
                yield entry

    def get_file(self, rel_path: str) -> Optional[DatVfsEntry]:
        target = rel_path.replace("\\", "/").lower()
        for entry in self.entries:
            if not entry.is_dir and entry.rel_path.lower() == target:
                return entry
        return None


def is_vfs_dat_bytes(data: bytes) -> bool:
    """Return True if data begins with a valid ychjl VFS .DAT header."""
    if len(data) < VFS_HEADER_SIZE:
        return False
    ver, flag1, toc_end_quirk, flag2, _, _ = struct.unpack_from("<IHIHII", data, 0)
    first_off = struct.unpack_from("<I", data, 0x2D)[0]
    if ver != 1 or flag1 != 1 or flag2 != 1 or first_off != VFS_HEADER_SIZE:
        return False
    if toc_end_quirk < VFS_RECORD_SIZE or (toc_end_quirk - VFS_RECORD_SIZE) % VFS_RECORD_SIZE != 0:
        return False
    return True


def _decode_fixed_cp950(raw: bytes) -> str:
    nul = raw.find(b"\x00")
    trimmed = raw if nul == -1 else raw[:nul]
    return trimmed.decode("cp950")


def _encode_fixed_cp950(text: str, width: int) -> bytes:
    enc = text.encode("cp950")
    if len(enc) > width:
        raise ValueError(f"VFS entry name {text!r} ({len(enc)} B) exceeds {width} B slot")
    return enc + b"\x00" * (width - len(enc))


def parse_dat_bytes(data: bytes) -> DatVfsArchive:
    """Parse a ychjl VFS .DAT binary buffer into a DatVfsArchive."""
    if not is_vfs_dat_bytes(data):
        raise ValueError("Not a valid ychjl VFS .DAT archive")

    ver, flag1, toc_end_quirk, flag2, top_count, reserved = struct.unpack_from("<IHIHII", data, 0)
    archive_name = _decode_fixed_cp950(data[0x14:0x2D])
    n_recs = (toc_end_quirk - VFS_RECORD_SIZE) // VFS_RECORD_SIZE
    data_start = VFS_HEADER_SIZE + n_recs * VFS_RECORD_SIZE
    if data_start > len(data):
        raise ValueError(f"VFS .DAT TOC ({data_start} B) exceeds file size ({len(data)} B)")

    raw_recs: List[Tuple[int, int, int, str, int]] = []
    for i in range(n_recs):
        base = VFS_HEADER_SIZE + i * VFS_RECORD_SIZE
        is_dir_val, size_or_cnt, rec_res = struct.unpack_from("<HII", data, base)
        name = _decode_fixed_cp950(data[base + 10 : base + 35])
        off = struct.unpack_from("<I", data, base + 35)[0]
        raw_recs.append((is_dir_val, size_or_cnt, rec_res, name, off))

    entries: List[DatVfsEntry] = []

    def _walk(idx: int, count: int, prefix: str) -> int:
        cur = idx
        for _ in range(count):
            if cur >= n_recs:
                raise ValueError(f"VFS .DAT directory walk exceeded record count {n_recs}")
            is_dir_val, size_or_cnt, rec_res, name, off = raw_recs[cur]
            rel_path = f"{prefix}/{name}" if prefix else name
            is_dir = bool(is_dir_val)
            if is_dir:
                entries.append(
                    DatVfsEntry(
                        index=cur,
                        is_dir=True,
                        size_or_count=size_or_cnt,
                        reserved=rec_res,
                        name=name,
                        rel_path=rel_path,
                        offset=off,
                    )
                )
                cur = _walk(cur + 1, size_or_cnt, rel_path)
            else:
                if off < data_start or off + size_or_cnt > len(data):
                    raise ValueError(
                        f"VFS .DAT entry {rel_path!r} out of bounds: {off}..{off + size_or_cnt} > {len(data)}"
                    )
                entries.append(
                    DatVfsEntry(
                        index=cur,
                        is_dir=False,
                        size_or_count=size_or_cnt,
                        reserved=rec_res,
                        name=name,
                        rel_path=rel_path,
                        offset=off,
                        payload=data[off : off + size_or_cnt],
                    )
                )
                cur += 1
        return cur

    end_idx = _walk(0, top_count, "")
    if end_idx != n_recs:
        raise ValueError(f"VFS .DAT record tree consumed {end_idx} of {n_recs} records")

    return DatVfsArchive(
        version=ver,
        flag1=flag1,
        flag2=flag2,
        top_count=top_count,
        reserved=reserved,
        archive_name=archive_name,
        entries=entries,
    )


def pack_dat_bytes(
    archive: DatVfsArchive,
    overrides: Optional[Dict[str, bytes]] = None,
) -> bytes:
    """Pack a DatVfsArchive back into a .DAT binary buffer, recalculating payload offsets."""
    norm_overrides: Dict[str, bytes] = {}
    if overrides is not None:
        valid_paths = {e.rel_path.lower() for e in archive.entries if not e.is_dir}
        for k, v in overrides.items():
            kl = k.replace("\\", "/").lower()
            if kl not in valid_paths:
                raise ValueError(f"Unknown VFS .DAT override path: {k!r}")
            norm_overrides[kl] = v

    n_recs = len(archive.entries)
    toc_end_quirk = VFS_RECORD_SIZE + n_recs * VFS_RECORD_SIZE
    data_start = VFS_HEADER_SIZE + n_recs * VFS_RECORD_SIZE

    toc = bytearray()
    payloads = bytearray()
    cur_off = data_start

    for idx, entry in enumerate(archive.entries):
        name_bytes = _encode_fixed_cp950(entry.name, 25)
        if entry.is_dir:
            dir_off = VFS_HEADER_SIZE + (idx + 1) * VFS_RECORD_SIZE
            toc.extend(struct.pack("<HII", 1, entry.size_or_count, entry.reserved))
            toc.extend(name_bytes)
            toc.extend(struct.pack("<I", dir_off))
        else:
            blob = norm_overrides.get(entry.rel_path.lower(), entry.payload)
            toc.extend(struct.pack("<HII", 0, len(blob), entry.reserved))
            toc.extend(name_bytes)
            toc.extend(struct.pack("<I", cur_off))
            payloads.extend(blob)
            cur_off += len(blob)

    header = bytearray()
    header.extend(
        struct.pack(
            "<IHIHII",
            archive.version,
            archive.flag1,
            toc_end_quirk,
            archive.flag2,
            archive.top_count,
            archive.reserved,
        )
    )
    header.extend(_encode_fixed_cp950(archive.archive_name, 25))
    header.extend(struct.pack("<I", VFS_HEADER_SIZE))

    return bytes(header) + bytes(toc) + bytes(payloads)


def list_dat_toc(path: Path) -> List[Tuple[str, int, int]]:
    """Read only the TOC of a VFS .DAT file without loading payloads into RAM."""
    with path.open("rb") as fp:
        hdr = fp.read(VFS_HEADER_SIZE)
        if not is_vfs_dat_bytes(hdr):
            raise ValueError(f"{path}: not a VFS .DAT archive")
        toc_end_quirk = struct.unpack_from("<I", hdr, 6)[0]
        top_count = struct.unpack_from("<I", hdr, 12)[0]
        n_recs = (toc_end_quirk - VFS_RECORD_SIZE) // VFS_RECORD_SIZE
        fp.seek(VFS_HEADER_SIZE)
        expected_toc_bytes = n_recs * VFS_RECORD_SIZE
        toc_buf = fp.read(expected_toc_bytes)
        if len(toc_buf) < expected_toc_bytes:
            raise ValueError(f"{path}: truncated VFS .DAT TOC ({len(toc_buf)} < {expected_toc_bytes} B)")

    raw_recs: List[Tuple[int, int, str, int]] = []
    for i in range(n_recs):
        base = i * VFS_RECORD_SIZE
        is_dir_val, size_or_cnt, _ = struct.unpack_from("<HII", toc_buf, base)
        name = _decode_fixed_cp950(toc_buf[base + 10 : base + 35])
        off = struct.unpack_from("<I", toc_buf, base + 35)[0]
        raw_recs.append((is_dir_val, size_or_cnt, name, off))

    out: List[Tuple[str, int, int]] = []

    def _walk(idx: int, count: int, prefix: str) -> int:
        cur = idx
        for _ in range(count):
            if cur >= n_recs:
                raise ValueError(f"{path}: VFS .DAT directory walk exceeded record count {n_recs}")
            is_dir_val, size_or_cnt, name, off = raw_recs[cur]
            rel = f"{prefix}/{name}" if prefix else name
            if is_dir_val:
                cur = _walk(cur + 1, size_or_cnt, rel)
            else:
                out.append((rel, off, size_or_cnt))
                cur += 1
        return cur

    end_idx = _walk(0, top_count, "")
    if end_idx != n_recs:
        raise ValueError(f"{path}: VFS .DAT record tree consumed {end_idx} of {n_recs} records")
    return out


def discover_vfs_dat_files(game_dir: Path, max_size_bytes: Optional[int] = None) -> List[Path]:
    """Discover all VFS .DAT archives in work/ychjl/game/ (excluding localization overlays and Bink/Shopitem)."""
    found: List[Path] = []
    for p in sorted(game_dir.rglob("*.[dD][aA][tT]")):
        if not p.is_file():
            continue
        top = p.relative_to(game_dir).parts[0].lower()
        if top in {"en", "pt-br", "es"}:
            continue
        if max_size_bytes is not None and p.stat().st_size > max_size_bytes:
            continue
        with p.open("rb") as fp:
            head = fp.read(VFS_HEADER_SIZE)
        if is_vfs_dat_bytes(head):
            found.append(p)
    return found
