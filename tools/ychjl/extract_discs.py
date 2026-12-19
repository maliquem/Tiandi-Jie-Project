"""Streaming No-CD extractor for ychjl V2.0 (CD1..CD3 Wise multi-volume + CD4 PlayDisk).

Reads Mode 1 (2352 B/sector, +16 B user payload) .mdf disc images directly from Jogos/
without writing intermediate disc copies, verifies 100% of Wise records by uncomp_size
and CRC32, and integrates CD4 MultiMedia/{Map,Mov} into work/ychjl/game/multimedia/.
"""

from __future__ import annotations

import hashlib
import json
import re
import struct
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO, Dict, Iterable, List, Optional, Tuple

SECTOR_SIZE = 2352
USER_SECTOR_SIZE = 2048
CHUNK_SIZE = 1024 * 1024
BATCH_SECTORS = 512

DISC_NAMES = {
    1: "幽城幻劍錄CD1.mdf",
    2: "幽城幻劍錄CD2.mdf",
    3: "幽城幻劍錄CD3.mdf",
    4: "幽城幻劍錄CD4.mdf",
}


@dataclass(frozen=True)
class IsoFileEntry:
    path: str
    lba: int
    size: int
    flags: int


@dataclass(frozen=True)
class WiseFileRecord:
    rel_path: str
    start_off: int
    end_off: int
    comp_size: int
    uncomp_size: int
    crc32: int
    dt: int


@dataclass
class WiseVolume:
    cd: int
    mdf_path: Path
    data_offset: int
    lba: int
    size: int
    cum_start: int
    cum_end: int


def detect_sector_mode(fp: BinaryIO) -> int:
    """Detect ISO9660 user-data byte offset within a 2352-byte CD sector."""
    for off in (16, 24, 0):
        fp.seek(16 * SECTOR_SIZE + off)
        if fp.read(7) == b"\x01CD001\x01":
            return off
    for lba in range(64):
        for off in (16, 24, 0):
            fp.seek(lba * SECTOR_SIZE + off)
            if fp.read(7) == b"\x01CD001\x01":
                return off
    raise ValueError("ISO9660 PVD signature not found in disc image")


def read_iso_extent(fp: BinaryIO, data_offset: int, lba: int, byte_offset: int, length: int) -> bytes:
    """Read an arbitrary byte span from an ISO9660 file extent inside a 2352 B/sector .mdf."""
    if length <= 0:
        return b""
    start_sec = lba + (byte_offset // USER_SECTOR_SIZE)
    in_sec = byte_offset % USER_SECTOR_SIZE
    out = bytearray()
    rem = length
    cur_sec = start_sec
    while rem > 0:
        secs_needed = ((in_sec + rem) + USER_SECTOR_SIZE - 1) // USER_SECTOR_SIZE
        batch = min(BATCH_SECTORS, secs_needed)
        if batch == 1:
            take = min(rem, USER_SECTOR_SIZE - in_sec)
            fp.seek(cur_sec * SECTOR_SIZE + data_offset + in_sec)
            chunk = fp.read(take)
            if len(chunk) != take:
                raise EOFError(f"Short read at sector {cur_sec} (wanted {take}, got {len(chunk)})")
            out.extend(chunk)
            rem -= take
            cur_sec += 1
            in_sec = 0
            continue

        # Read up to `batch` contiguous sectors in a single syscall; stop at exact payload end of last sector.
        last_sec_used = min(USER_SECTOR_SIZE, rem - ((USER_SECTOR_SIZE - in_sec) + (batch - 2) * USER_SECTOR_SIZE))
        raw_len = (batch - 1) * SECTOR_SIZE + data_offset + last_sec_used
        fp.seek(cur_sec * SECTOR_SIZE)
        raw = fp.read(raw_len)
        if len(raw) != raw_len:
            raise EOFError(
                f"Short batch read at sector {cur_sec}..{cur_sec + batch - 1} (wanted {raw_len}, got {len(raw)})"
            )
        # First sector in batch
        first_take = USER_SECTOR_SIZE - in_sec
        out.extend(raw[data_offset + in_sec : data_offset + USER_SECTOR_SIZE])
        rem -= first_take
        # Middle sectors
        for s in range(1, batch - 1):
            base = s * SECTOR_SIZE + data_offset
            out.extend(raw[base : base + USER_SECTOR_SIZE])
            rem -= USER_SECTOR_SIZE
        # Final sector in batch
        last_base = (batch - 1) * SECTOR_SIZE + data_offset
        out.extend(raw[last_base : last_base + last_sec_used])
        rem -= last_sec_used
        cur_sec += batch
        in_sec = 0
    return bytes(out)


def iter_iso_extent_chunks(
    fp: BinaryIO,
    data_offset: int,
    lba: int,
    byte_offset: int,
    length: int,
    chunk_size: int = CHUNK_SIZE,
) -> Iterable[bytes]:
    """Stream chunks of an ISO9660 extent without buffering the full file in RAM."""
    rem = length
    cur_off = byte_offset
    while rem > 0:
        take = min(rem, chunk_size)
        yield read_iso_extent(fp, data_offset, lba, cur_off, take)
        cur_off += take
        rem -= take


def _decode_iso_name(raw_name: bytes, is_joliet: bool) -> str:
    if is_joliet:
        name = raw_name.decode("utf-16-be", errors="replace")
    else:
        name = raw_name.decode("cp950", errors="replace")
    return name.split(";", 1)[0]


def _walk_iso_dir(
    fp: BinaryIO, data_offset: int, root_lba: int, root_size: int, is_joliet: bool
) -> List[IsoFileEntry]:
    files: List[IsoFileEntry] = []
    visited: set[tuple[int, int]] = set()

    def walk(lba: int, size: int, prefix: str) -> None:
        key = (lba, size)
        if key in visited:
            raise ValueError(f"ISO9660 directory cycle detected at LBA={lba}, size={size}")
        visited.add(key)
        buf = read_iso_extent(fp, data_offset, lba, 0, size)
        pos = 0
        while pos < len(buf):
            rec_len = buf[pos]
            if rec_len == 0:
                next_sec = ((pos // USER_SECTOR_SIZE) + 1) * USER_SECTOR_SIZE
                if next_sec >= len(buf):
                    break
                pos = next_sec
                continue
            if rec_len < 33 or pos + rec_len > len(buf):
                raise ValueError(
                    f"Corrupt ISO9660 directory record at offset {pos}: rec_len={rec_len}, buf_len={len(buf)}"
                )
            rec = buf[pos : pos + rec_len]
            ext_lba = struct.unpack_from("<I", rec, 2)[0]
            ext_size = struct.unpack_from("<I", rec, 10)[0]
            flags = rec[25]
            name_len = rec[32]
            if 33 + name_len > rec_len:
                raise ValueError(
                    f"Corrupt ISO9660 directory record at offset {pos}: name_len={name_len} exceeds rec_len={rec_len}"
                )
            raw_name = rec[33 : 33 + name_len]
            pos += rec_len

            if raw_name in (b"\x00", b"\x01"):
                continue
            name = _decode_iso_name(raw_name, is_joliet)
            rel_path = f"{prefix}/{name}" if prefix else name
            if flags & 0x02:
                walk(ext_lba, ext_size, rel_path)
            else:
                files.append(IsoFileEntry(rel_path, ext_lba, ext_size, flags))

    walk(root_lba, root_size, "")
    return files


def list_disc_files(mdf_path: Path) -> Tuple[int, str, List[IsoFileEntry]]:
    """Return (data_offset, volume_id, iso_files) for a .mdf disc image."""
    with mdf_path.open("rb") as fp:
        data_offset = detect_sector_mode(fp)
        pvd = None
        svd = None
        lba = 16
        while True:
            sec = read_iso_extent(fp, data_offset, lba, 0, USER_SECTOR_SIZE)
            vd_type = sec[0]
            if sec[1:6] != b"CD001":
                break
            if vd_type == 1 and pvd is None:
                pvd = sec
            elif vd_type == 2 and svd is None:
                svd = sec
            elif vd_type == 255:
                break
            lba += 1

        if pvd is None:
            raise ValueError(f"{mdf_path}: missing Primary Volume Descriptor")

        pvd_vol_id = pvd[40:72].decode("cp950", errors="replace").rstrip(" \x00")
        pvd_root_lba = struct.unpack_from("<I", pvd, 158)[0]
        pvd_root_size = struct.unpack_from("<I", pvd, 166)[0]
        pvd_files = _walk_iso_dir(fp, data_offset, pvd_root_lba, pvd_root_size, False)

        if svd is not None and svd[88:91] in (b"%/@", b"%/C", b"%/E"):
            j_lba = struct.unpack_from("<I", svd, 158)[0]
            j_size = struct.unpack_from("<I", svd, 166)[0]
            j_files = _walk_iso_dir(fp, data_offset, j_lba, j_size, True)
            if len(j_files) >= len(pvd_files):
                return data_offset, pvd_vol_id, j_files

        return data_offset, pvd_vol_id, pvd_files


def _find_wise_script_from_setup_head(head: bytes) -> bytes:
    """Decompress the Wise installation script stream (s01) from the first ~4 MiB of Setup.exe."""
    font_pos = head.find(b"MS Sans Serif\x00", 0x3A00, 0x3C00)
    if font_pos == -1:
        font_pos = head.find(b"MS Sans Serif\x00")
    if font_pos == -1:
        raise ValueError("Wise installer header marker ('MS Sans Serif') not found in Setup.exe")
    nul1 = head.find(b"\x00", font_pos + len(b"MS Sans Serif\x00"))
    if nul1 == -1:
        raise ValueError("Wise installer header truncated after font marker")
    nul2 = head.find(b"\x00", nul1 + 1)
    if nul2 == -1:
        raise ValueError("Wise installer header truncated before compressed streams")
    p = nul2 + 1

    streams: List[bytes] = []
    pos = p
    while pos < len(head) - 16 and len(streams) < 6:
        found = False
        for delta in range(16):
            cand = pos + delta
            if cand >= len(head) - 4:
                break
            try:
                dec = zlib.decompressobj(-15)
                out = dec.decompress(head[cand:]) + dec.flush()
                if dec.eof and out:
                    consumed = len(head[cand:]) - len(dec.unused_data)
                    streams.append(out)
                    pos = cand + consumed
                    found = True
                    break
            except zlib.error:
                pass
        if not found:
            break

    for s in streams:
        if b"%MAINDIR%\\" in s and len(s) > 10_000:
            return s
    raise ValueError("Wise installation script stream containing %MAINDIR% records not found")


def parse_wise_manifest(script_bytes: bytes) -> List[WiseFileRecord]:
    """Parse all Wise file installation records (op == 0, comp_size > 0) from the script."""
    records: List[WiseFileRecord] = []
    for m in re.finditer(rb"%MAINDIR%\\([^\x00]{1,180})\x00", script_bytes):
        pos = m.start()
        if pos < 44:
            continue
        pre = script_bytes[pos - 44 : pos]
        op = struct.unpack_from("<H", pre, 0)[0]
        if op != 0:
            continue
        start_off, end_off, dt, uncomp_size = struct.unpack_from("<IIII", pre, 4)
        crc32 = struct.unpack_from("<I", pre, 40)[0]
        comp_size = end_off - start_off
        if comp_size <= 0:
            continue
        raw_path = m.group(1).decode("cp950")
        rel_path = raw_path.replace("\\", "/").lstrip("/")
        if ".." in rel_path.split("/"):
            raise ValueError(f"Unsafe path traversal in Wise manifest: {raw_path!r}")
        if rel_path.lower().startswith("castle/"):
            rel_path = rel_path[len("castle/") :]
        records.append(
            WiseFileRecord(
                rel_path=rel_path,
                start_off=start_off,
                end_off=end_off,
                comp_size=comp_size,
                uncomp_size=uncomp_size,
                crc32=crc32,
                dt=dt,
            )
        )
    return records


def _iter_wise_span_chunks(
    volumes: List[WiseVolume],
    vol_fps: List[BinaryIO],
    abs_offset: int,
    length: int,
    chunk_size: int = CHUNK_SIZE,
) -> Iterable[bytes]:
    cur = abs_offset
    rem = length
    for vol, fp in zip(volumes, vol_fps):
        if cur >= vol.cum_end:
            continue
        in_vol = cur - vol.cum_start
        take = min(rem, vol.cum_end - cur)
        yield from iter_iso_extent_chunks(fp, vol.data_offset, vol.lba, in_vol, take, chunk_size)
        cur += take
        rem -= take
        if rem == 0:
            break
    if rem != 0:
        raise EOFError(f"Wise span at {abs_offset} len={length} ran past volume end (rem={rem})")


def _read_wise_span(volumes: List[WiseVolume], vol_fps: List[BinaryIO], abs_offset: int, length: int) -> bytes:
    out = bytearray()
    for chunk in _iter_wise_span_chunks(volumes, vol_fps, abs_offset, length):
        out.extend(chunk)
    return bytes(out)


def _detect_wise_base_delta(
    volumes: List[WiseVolume],
    vol_fps: List[BinaryIO],
    records: List[WiseFileRecord],
) -> int:
    """Detect exact byte offset delta for Wise multi-volume file records."""
    total_bytes = volumes[-1].cum_end
    max_end = max(r.end_off for r in records)
    max_delta = total_bytes - max_end
    if max_delta < 0:
        raise ValueError(f"Wise volumes total {total_bytes} < max_end {max_end}")

    # Pick a small, reliable anchor near the end (e.g., RPG.exe or smallest >= 32 B record)
    sized_candidates = [r for r in records if 64 <= r.uncomp_size <= 600_000]
    anchor = (
        min(sized_candidates, key=lambda r: r.uncomp_size)
        if sized_candidates
        else min(records, key=lambda r: r.comp_size)
    )

    # Fast check at known V2.0 delta 0x23D9B first, then full bounded scan if needed
    candidates: List[int] = []
    if 0x23D9B <= max_delta:
        candidates.append(0x23D9B)

    def _matches(delta: int) -> bool:
        avail = total_bytes - (delta + anchor.start_off)
        if avail < anchor.comp_size:
            return False
        span = _read_wise_span(volumes, vol_fps, delta + anchor.start_off, min(avail, anchor.comp_size + 4))
        try:
            dec = zlib.decompressobj(-15)
            out = dec.decompress(span) + dec.flush()
            if dec.eof and len(out) == anchor.uncomp_size and (zlib.crc32(out) & 0xFFFFFFFF) == anchor.crc32:
                return True
        except zlib.error:
            pass
        return False

    for d in candidates:
        if _matches(d):
            return d

    window = _read_wise_span(
        volumes,
        vol_fps,
        anchor.start_off,
        min(total_bytes - anchor.start_off, max_delta + anchor.comp_size + 16),
    )
    for d in range(max_delta + 1):
        try:
            dec = zlib.decompressobj(-15)
            out = dec.decompress(window[d : d + anchor.comp_size + 4]) + dec.flush()
            if dec.eof and len(out) == anchor.uncomp_size and (zlib.crc32(out) & 0xFFFFFFFF) == anchor.crc32:
                return d
        except zlib.error:
            pass

    raise RuntimeError("Could not locate Wise archive base delta across Setup volumes")


def _file_crc32_and_sha256(path: Path) -> Tuple[int, str, int]:
    crc = 0
    h = hashlib.sha256()
    size = 0
    with path.open("rb") as fp:
        while True:
            chunk = fp.read(CHUNK_SIZE)
            if not chunk:
                break
            crc = zlib.crc32(chunk, crc)
            h.update(chunk)
            size += len(chunk)
    return crc & 0xFFFFFFFF, h.hexdigest(), size


def extract_all_discs(
    isos_dir: Path,
    out_game_dir: Path,
    manifest_out: Optional[Path] = None,
    verify_existing: bool = True,
) -> Dict:
    """Extract CD1..CD3 Wise installer + CD4 PlayDisk assets directly into out_game_dir."""
    isos_dir = Path(isos_dir)
    out_game_dir = Path(out_game_dir)
    out_game_dir.mkdir(parents=True, exist_ok=True)

    for cd, name in DISC_NAMES.items():
        p = isos_dir / name
        if not p.exists():
            raise FileNotFoundError(f"Missing CD{cd} disc image: {p}")

    # 1. Inspect CD1..CD3 and build Wise volume table
    vol_specs = [(1, "setup.exe"), (2, "setup.w02"), (3, "setup.w03")]
    volumes: List[WiseVolume] = []
    cum = 0
    for cd, target_name in vol_specs:
        mdf_path = isos_dir / DISC_NAMES[cd]
        data_offset, _, iso_files = list_disc_files(mdf_path)
        item = next((f for f in iso_files if f.path.lower() == target_name), None)
        if item is None:
            raise FileNotFoundError(f"{target_name} not found inside {mdf_path}")
        volumes.append(
            WiseVolume(
                cd=cd,
                mdf_path=mdf_path,
                data_offset=data_offset,
                lba=item.lba,
                size=item.size,
                cum_start=cum,
                cum_end=cum + item.size,
            )
        )
        cum += item.size

    vol_fps = [v.mdf_path.open("rb") for v in volumes]
    try:
        setup_head = read_iso_extent(
            vol_fps[0],
            volumes[0].data_offset,
            volumes[0].lba,
            0,
            min(volumes[0].size, 4 * 1024 * 1024),
        )
        script_bytes = _find_wise_script_from_setup_head(setup_head)
        records = parse_wise_manifest(script_bytes)
        if not records:
            raise RuntimeError("No Wise installation records parsed from Setup.exe")

        base_delta = _detect_wise_base_delta(volumes, vol_fps, records)

        setup_files_info: List[Dict] = []
        setup_reused = 0
        setup_extracted = 0

        for rec in records:
            dst = (out_game_dir / rec.rel_path).resolve()
            if not dst.is_relative_to(out_game_dir.resolve()):
                raise ValueError(f"Unsafe output path in Wise manifest: {rec.rel_path!r}")
            dst.parent.mkdir(parents=True, exist_ok=True)

            if verify_existing and dst.exists() and dst.stat().st_size == rec.uncomp_size:
                existing_crc, existing_sha, _ = _file_crc32_and_sha256(dst)
                if existing_crc == rec.crc32:
                    setup_reused += 1
                    setup_files_info.append(
                        {
                            "path": rec.rel_path,
                            "source": "wise_cd1_3",
                            "size": rec.uncomp_size,
                            "crc32": f"0x{rec.crc32:08X}",
                            "sha256": existing_sha,
                        }
                    )
                    continue

            dec = zlib.decompressobj(-15)
            crc = 0
            sha = hashlib.sha256()
            written = 0
            # Read comp_size + 4 bytes if trailer sits after stream, or exact comp_size
            read_len = rec.comp_size
            with dst.open("wb") as out_fp:
                for chunk in _iter_wise_span_chunks(volumes, vol_fps, base_delta + rec.start_off, read_len):
                    if not dec.eof:
                        piece = dec.decompress(chunk)
                        if piece:
                            out_fp.write(piece)
                            crc = zlib.crc32(piece, crc)
                            sha.update(piece)
                            written += len(piece)
                tail = dec.flush()
                if tail:
                    out_fp.write(tail)
                    crc = zlib.crc32(tail, crc)
                    sha.update(tail)
                    written += len(tail)

            if not dec.eof:
                raise RuntimeError(f"Incomplete deflate stream for {rec.rel_path}")
            if written != rec.uncomp_size:
                raise RuntimeError(
                    f"Size mismatch for {rec.rel_path}: got {written}, expected {rec.uncomp_size}"
                )
            crc &= 0xFFFFFFFF
            if crc != rec.crc32:
                raise RuntimeError(
                    f"CRC32 mismatch for {rec.rel_path}: got 0x{crc:08X}, expected 0x{rec.crc32:08X}"
                )

            setup_extracted += 1
            setup_files_info.append(
                {
                    "path": rec.rel_path,
                    "source": "wise_cd1_3",
                    "size": written,
                    "crc32": f"0x{crc:08X}",
                    "sha256": sha.hexdigest(),
                }
            )
    finally:
        for fp in vol_fps:
            fp.close()

    # 2. Extract CD4 PlayDisk (MultiMedia/Map/*.DAT + MultiMedia/Mov/*.Dat)
    cd4_mdf = isos_dir / DISC_NAMES[4]
    cd4_off, cd4_vol_id, cd4_iso_files = list_disc_files(cd4_mdf)
    cd4_files_info: List[Dict] = []
    cd4_reused = 0
    cd4_extracted = 0

    setup_rel_lower = {f["path"].lower(): f for f in setup_files_info}
    cd4_skipped_identical = 0
    cd4_skipped_superseded_v2 = 0
    cd4_superseded_list: List[str] = []

    with cd4_mdf.open("rb") as cd4_fp:
        for item in sorted(cd4_iso_files, key=lambda x: x.path.lower()):
            # Map MultiMedia/... -> multimedia/... to unify with Setup's Castle\multimedia\
            parts = item.path.replace("\\", "/").split("/")
            if parts[0].lower() == "multimedia":
                parts[0] = "multimedia"
            rel_path = "/".join(parts)
            existing_setup = setup_rel_lower.get(rel_path.lower())
            if existing_setup is not None:
                # Setup V2.0 (2002-03-30) takes precedence over CD4 PlayDisk (2001-11-04) in C_File.cpp
                cd4_crc = 0
                for chunk in iter_iso_extent_chunks(cd4_fp, cd4_off, item.lba, 0, item.size):
                    cd4_crc = zlib.crc32(chunk, cd4_crc)
                cd4_crc &= 0xFFFFFFFF
                if f"0x{cd4_crc:08X}" == existing_setup["crc32"]:
                    cd4_skipped_identical += 1
                else:
                    cd4_skipped_superseded_v2 += 1
                    cd4_superseded_list.append(rel_path)
                continue

            dst = (out_game_dir / rel_path).resolve()
            if not dst.is_relative_to(out_game_dir.resolve()):
                raise ValueError(f"Unsafe CD4 path: {rel_path!r}")
            dst.parent.mkdir(parents=True, exist_ok=True)

            if verify_existing and dst.exists() and dst.stat().st_size == item.size:
                existing_crc, existing_sha, _ = _file_crc32_and_sha256(dst)
                cd4_crc = 0
                for chunk in iter_iso_extent_chunks(cd4_fp, cd4_off, item.lba, 0, item.size):
                    cd4_crc = zlib.crc32(chunk, cd4_crc)
                cd4_crc &= 0xFFFFFFFF
                if existing_crc == cd4_crc:
                    cd4_reused += 1
                    cd4_files_info.append(
                        {
                            "path": rel_path,
                            "source": "cd4_playdisk",
                            "size": item.size,
                            "crc32": f"0x{existing_crc:08X}",
                            "sha256": existing_sha,
                        }
                    )
                    continue

            crc = 0
            sha = hashlib.sha256()
            written = 0
            with dst.open("wb") as out_fp:
                for chunk in iter_iso_extent_chunks(cd4_fp, cd4_off, item.lba, 0, item.size):
                    out_fp.write(chunk)
                    crc = zlib.crc32(chunk, crc)
                    sha.update(chunk)
                    written += len(chunk)

            if written != item.size:
                raise RuntimeError(f"CD4 size mismatch for {rel_path}: {written} != {item.size}")
            cd4_extracted += 1
            cd4_files_info.append(
                {
                    "path": rel_path,
                    "source": "cd4_playdisk",
                    "size": written,
                    "crc32": f"0x{crc & 0xFFFFFFFF:08X}",
                    "sha256": sha.hexdigest(),
                }
            )

    summary = {
        "wise_base_delta": f"0x{base_delta:X}",
        "wise_files_total": len(setup_files_info),
        "wise_bytes_total": sum(f["size"] for f in setup_files_info),
        "wise_extracted": setup_extracted,
        "wise_reused_crc_verified": setup_reused,
        "cd4_volume_id": cd4_vol_id,
        "cd4_files_on_disc": len(cd4_iso_files),
        "cd4_files_added": len(cd4_files_info),
        "cd4_bytes_added": sum(f["size"] for f in cd4_files_info),
        "cd4_skipped_identical": cd4_skipped_identical,
        "cd4_skipped_superseded_v2": cd4_skipped_superseded_v2,
        "cd4_superseded_files": cd4_superseded_list,
        "cd4_map_files_added": sum(1 for f in cd4_files_info if "/map/" in f["path"].lower()),
        "cd4_mov_files_added": sum(1 for f in cd4_files_info if "/mov/" in f["path"].lower()),
        "cd4_extracted": cd4_extracted,
        "cd4_reused": cd4_reused,
        "total_files": len(setup_files_info) + len(cd4_files_info),
        "total_bytes": sum(f["size"] for f in setup_files_info) + sum(f["size"] for f in cd4_files_info),
        "files": setup_files_info + cd4_files_info,
    }

    if manifest_out is not None:
        manifest_out.parent.mkdir(parents=True, exist_ok=True)
        manifest_out.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    return {k: v for k, v in summary.items() if k != "files"}
