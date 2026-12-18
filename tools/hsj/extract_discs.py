"""Streaming No-CD extractor for hsj v1.06E (CD1..CD3 Wise multi-volume + CD4 PLAY_DISC + Patch106e).

Reads Mode 1 (2352 B/sector, +16 B user payload) .mdf disc images and the 1.06E .7z patch
directly from Jogos/ (strictly read-only), verifies 100% of Wise records by uncomp_size
and CRC32, integrates CD4 Multimedia/{Map,Mov} respecting newer HD/patch precedence,
and applies all 251 CRC32-verified Patch106e.exe files into work/hsj/game/.
"""

from __future__ import annotations

import hashlib
import json
import re
import shutil
import struct
import subprocess
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO, Dict, Iterable, List, Optional, Tuple

SECTOR_SIZE = 2352
USER_SECTOR_SIZE = 2048
CHUNK_SIZE = 1024 * 1024
BATCH_SECTORS = 512

DISC_NAMES = {
    1: "寰神结CD1.mdf",
    2: "寰神结CD2.mdf",
    3: "寰神结CD3.mdf",
    4: "寰神结CD4.mdf",
}
PATCH_7Z_NAME = "寰神结台版1.06E补丁.7z"
PATCH_EXE_NAME = "Patch106e.exe"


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

        last_sec_used = min(USER_SECTOR_SIZE, rem - ((USER_SECTOR_SIZE - in_sec) + (batch - 2) * USER_SECTOR_SIZE))
        raw_len = (batch - 1) * SECTOR_SIZE + data_offset + last_sec_used
        fp.seek(cur_sec * SECTOR_SIZE)
        raw = fp.read(raw_len)
        if len(raw) != raw_len:
            raise EOFError(
                f"Short batch read at sector {cur_sec}..{cur_sec + batch - 1} (wanted {raw_len}, got {len(raw)})"
            )
        first_take = USER_SECTOR_SIZE - in_sec
        out.extend(raw[data_offset + in_sec : data_offset + USER_SECTOR_SIZE])
        rem -= first_take
        for s in range(1, batch - 1):
            base = s * SECTOR_SIZE + data_offset
            out.extend(raw[base : base + USER_SECTOR_SIZE])
            rem -= USER_SECTOR_SIZE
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


def find_wise_script_from_head(head: bytes) -> bytes:
    """Decompress the Wise installation script stream from the start of a Wise stub executable."""
    marker = b"Initializing Wise Installation Wizard...\x00"
    idx = head.find(marker, 0x3A00)
    if idx != -1:
        p = idx + len(marker)
    else:
        font_pos = head.find(b"MS Sans Serif\x00", 0x3A00, 0x3E00)
        if font_pos == -1:
            font_pos = head.find(b"MS Sans Serif\x00")
        if font_pos == -1:
            raise ValueError("Wise installer header marker not found")
        nul1 = head.find(b"\x00", font_pos + len(b"MS Sans Serif\x00"))
        nul2 = head.find(b"\x00", nul1 + 1) if nul1 != -1 else -1
        if nul2 == -1:
            raise ValueError("Wise installer header truncated before compressed streams")
        p = nul2 + 1

    streams: List[bytes] = []
    pos = p
    while pos < len(head) - 16 and len(streams) < 8:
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
        if b"%MAINDIR%\\" in s and len(s) > 4_000:
            return s
    raise ValueError("Wise installation script stream containing %MAINDIR% records not found")


def parse_wise_manifest(script_bytes: bytes, strip_prefix: str = "nascence/") -> List[WiseFileRecord]:
    """Parse all Wise file installation records (op == 0, comp_size > 0) from a Wise script."""
    records: List[WiseFileRecord] = []
    prefix_l = strip_prefix.lower()
    for m in re.finditer(rb"%MAINDIR%\\([^\x00]{1,220})\x00", script_bytes):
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
        if prefix_l and rel_path.lower().startswith(prefix_l):
            rel_path = rel_path[len(strip_prefix) :]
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


def _decode_wise_record_bytes(span: bytes, rec: WiseFileRecord) -> Optional[bytes]:
    """Decode one small Wise record buffer (raw deflate or stored uncompressed) and verify size+CRC32."""
    try:
        dec = zlib.decompressobj(-15)
        out = dec.decompress(span) + dec.flush()
        if dec.eof and len(out) == rec.uncomp_size and (zlib.crc32(out) & 0xFFFFFFFF) == rec.crc32:
            return out
    except zlib.error:
        pass
    for candidate in (span[: rec.uncomp_size], span[:-4] if len(span) >= 4 else b""):
        if len(candidate) == rec.uncomp_size and (zlib.crc32(candidate) & 0xFFFFFFFF) == rec.crc32:
            return candidate
    return None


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

    sized_candidates = [r for r in records if 64 <= r.uncomp_size <= 900_000]
    anchor = (
        min(sized_candidates, key=lambda r: r.uncomp_size)
        if sized_candidates
        else min(records, key=lambda r: r.comp_size)
    )

    window = _read_wise_span(
        volumes,
        vol_fps,
        anchor.start_off,
        min(total_bytes - anchor.start_off, max_delta + anchor.comp_size + 16),
    )
    crc_le = struct.pack("<I", anchor.crc32)
    # Fast scan using CRC32 trailer match first, then full scan fallback
    for d in range(max_delta + 1):
        end_pos = d + anchor.comp_size
        if end_pos <= len(window) and end_pos >= 4 and window[end_pos - 4 : end_pos] == crc_le:
            if _decode_wise_record_bytes(window[d : end_pos + 4], anchor) is not None:
                return d
    for d in range(max_delta + 1):
        if _decode_wise_record_bytes(window[d : d + anchor.comp_size + 4], anchor) is not None:
            return d

    raise RuntimeError("Could not locate Wise archive base delta across Setup volumes")


def _detect_single_exe_wise_delta(pdata: bytes, records: List[WiseFileRecord]) -> int:
    """Detect exact byte offset delta for a single-file Wise installer (e.g. Patch106e.exe)."""
    max_end = max(r.end_off for r in records)
    max_delta = len(pdata) - max_end
    if max_delta < 0:
        raise ValueError(f"Wise executable size {len(pdata)} < max_end {max_end}")

    sized_candidates = [r for r in records if 64 <= r.uncomp_size <= 900_000]
    anchor = (
        min(sized_candidates, key=lambda r: r.uncomp_size)
        if sized_candidates
        else min(records, key=lambda r: r.comp_size)
    )
    crc_le = struct.pack("<I", anchor.crc32)
    for d in range(max_delta + 1):
        end_pos = d + anchor.end_off
        if end_pos <= len(pdata) and end_pos >= 4 and pdata[end_pos - 4 : end_pos] == crc_le:
            if _decode_wise_record_bytes(pdata[d + anchor.start_off : end_pos + 4], anchor) is not None:
                return d
    for d in range(max_delta + 1):
        if _decode_wise_record_bytes(pdata[d + anchor.start_off : d + anchor.end_off + 4], anchor) is not None:
            return d

    raise RuntimeError("Could not locate Wise archive base delta in single executable")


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


def load_patch106e_bytes(isos_dir: Path, fallback_patch_exe: Optional[Path] = None) -> bytes:
    """Read Patch106e.exe bytes from 寰神结台版1.06E补丁.7z (read-only) via 7z or py7zr."""
    archive_path = isos_dir / PATCH_7Z_NAME
    if archive_path.exists():
        seven_z = shutil.which("7z") or shutil.which("7za")
        if seven_z:
            proc = subprocess.run(
                [seven_z, "e", "-so", str(archive_path), PATCH_EXE_NAME],
                capture_output=True,
                stdin=subprocess.DEVNULL,
                timeout=120,
                check=False,
            )
            if proc.returncode == 0 and proc.stdout[:2] == b"MZ":
                return proc.stdout
        try:
            import py7zr  # type: ignore

            with py7zr.SevenZipFile(archive_path, mode="r") as zf:
                extracted = zf.read([PATCH_EXE_NAME])
                if PATCH_EXE_NAME in extracted:
                    return extracted[PATCH_EXE_NAME].read()
        except ImportError:
            pass
    if fallback_patch_exe is not None and fallback_patch_exe.exists():
        return fallback_patch_exe.read_bytes()
    raise FileNotFoundError(f"Could not read {PATCH_EXE_NAME} from {archive_path}")


def _stream_extract_wise_record(
    volumes: List[WiseVolume],
    vol_fps: List[BinaryIO],
    base_delta: int,
    rec: WiseFileRecord,
    dst: Path,
) -> Tuple[int, str, int]:
    """Stream-extract one Wise record (raw deflate with stored fallback) and verify size + CRC32."""
    dec = zlib.decompressobj(-15)
    crc = 0
    sha = hashlib.sha256()
    written = 0
    deflate_failed = False

    with dst.open("wb") as out_fp:
        try:
            for chunk in _iter_wise_span_chunks(volumes, vol_fps, base_delta + rec.start_off, rec.comp_size):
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
        except zlib.error:
            deflate_failed = True

    crc &= 0xFFFFFFFF
    if not deflate_failed and dec.eof and written == rec.uncomp_size and crc == rec.crc32:
        return crc, sha.hexdigest(), written

    # Fallback: stored (uncompressed) payload inside Wise volume (comp_size == uncomp_size or uncomp_size + 4)
    if rec.comp_size in (rec.uncomp_size, rec.uncomp_size + 4):
        crc = 0
        sha = hashlib.sha256()
        written = 0
        with dst.open("wb") as out_fp:
            for chunk in _iter_wise_span_chunks(volumes, vol_fps, base_delta + rec.start_off, rec.uncomp_size):
                out_fp.write(chunk)
                crc = zlib.crc32(chunk, crc)
                sha.update(chunk)
                written += len(chunk)
        crc &= 0xFFFFFFFF
        if written == rec.uncomp_size and crc == rec.crc32:
            return crc, sha.hexdigest(), written

    raise RuntimeError(
        f"Failed to verify Wise record {rec.rel_path}: written={written}/{rec.uncomp_size}, "
        f"crc=0x{crc:08X}/0x{rec.crc32:08X}, deflate_eof={dec.eof}"
    )


def extract_all_discs(
    isos_dir: Path,
    out_game_dir: Path,
    manifest_out: Optional[Path] = None,
    verify_existing: bool = True,
    apply_patch106e: bool = True,
) -> Dict:
    """Extract CD1..CD3 Wise installer + CD4 PLAY_DISC + Patch106e into out_game_dir."""
    isos_dir = Path(isos_dir)
    out_game_dir = Path(out_game_dir)
    out_game_dir.mkdir(parents=True, exist_ok=True)
    out_root = out_game_dir.resolve()

    for cd, name in DISC_NAMES.items():
        p = isos_dir / name
        if not p.exists():
            raise FileNotFoundError(f"Missing CD{cd} disc image: {p}")

    # 1. Inspect CD1..CD3 and build Wise multi-volume table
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

    # Pre-parse Patch106e so we know which paths will be superseded by 1.06E
    patch_bytes = b""
    patch_records: List[WiseFileRecord] = []
    patch_delta = 0
    patch_rel_lower: Dict[str, WiseFileRecord] = {}
    if apply_patch106e:
        fallback_p = out_game_dir.parent / "_diag" / "patch106e" / PATCH_EXE_NAME
        patch_bytes = load_patch106e_bytes(isos_dir, fallback_patch_exe=fallback_p)
        patch_script = find_wise_script_from_head(patch_bytes[: min(len(patch_bytes), 4 * 1024 * 1024)])
        patch_records = parse_wise_manifest(patch_script, strip_prefix="nascence/")
        patch_delta = _detect_single_exe_wise_delta(patch_bytes, patch_records)
        patch_rel_lower = {r.rel_path.lower(): r for r in patch_records}

    final_files: Dict[str, Dict] = {}
    setup_reused = 0
    setup_extracted = 0
    setup_files_info: List[Dict] = []

    vol_fps = [v.mdf_path.open("rb") for v in volumes]
    try:
        setup_head = read_iso_extent(
            vol_fps[0],
            volumes[0].data_offset,
            volumes[0].lba,
            0,
            min(volumes[0].size, 4 * 1024 * 1024),
        )
        script_bytes = find_wise_script_from_head(setup_head)
        records = parse_wise_manifest(script_bytes, strip_prefix="nascence/")
        if not records:
            raise RuntimeError("No Wise installation records parsed from Setup.exe")

        base_delta = _detect_wise_base_delta(volumes, vol_fps, records)

        for rec in records:
            dst = (out_game_dir / rec.rel_path).resolve()
            if not dst.is_relative_to(out_root):
                raise ValueError(f"Unsafe output path in Wise manifest: {rec.rel_path!r}")
            dst.parent.mkdir(parents=True, exist_ok=True)

            # If verify_existing and destination already holds the exact Patch106e file, still verify Setup stream
            # only when force=True, otherwise check if Setup file is already on disk.
            if verify_existing and dst.exists() and dst.stat().st_size == rec.uncomp_size:
                existing_crc, existing_sha, _ = _file_crc32_and_sha256(dst)
                if existing_crc == rec.crc32:
                    setup_reused += 1
                    info = {
                        "path": rec.rel_path,
                        "source": "wise_cd1_3",
                        "size": rec.uncomp_size,
                        "crc32": f"0x{rec.crc32:08X}",
                        "sha256": existing_sha,
                    }
                    setup_files_info.append(info)
                    final_files[rec.rel_path.lower()] = info
                    continue

            if verify_existing and rec.rel_path.lower() in patch_rel_lower:
                prec = patch_rel_lower[rec.rel_path.lower()]
                if dst.exists() and dst.stat().st_size == prec.uncomp_size:
                    existing_crc, existing_sha, _ = _file_crc32_and_sha256(dst)
                    if existing_crc == prec.crc32:
                        setup_reused += 1
                        info = {
                            "path": rec.rel_path,
                            "source": "wise_cd1_3_superseded_by_106e",
                            "size": rec.uncomp_size,
                            "crc32": f"0x{rec.crc32:08X}",
                            "sha256": existing_sha,
                        }
                        setup_files_info.append(info)
                        final_files[rec.rel_path.lower()] = info
                        continue

            crc, sha_hex, written = _stream_extract_wise_record(volumes, vol_fps, base_delta, rec, dst)
            setup_extracted += 1
            info = {
                "path": rec.rel_path,
                "source": "wise_cd1_3",
                "size": written,
                "crc32": f"0x{crc:08X}",
                "sha256": sha_hex,
            }
            setup_files_info.append(info)
            final_files[rec.rel_path.lower()] = info
    finally:
        for fp in vol_fps:
            fp.close()

    # 2. Integrate CD4 PLAY_DISC (Multimedia/Map/MP*.DAT + Multimedia/Mov/1..12.dat)
    cd4_mdf = isos_dir / DISC_NAMES[4]
    cd4_off, cd4_vol_id, cd4_iso_files = list_disc_files(cd4_mdf)
    cd4_files_info: List[Dict] = []
    cd4_reused = 0
    cd4_extracted = 0
    cd4_skipped_identical = 0
    cd4_skipped_superseded_hd = 0
    cd4_superseded_list: List[str] = []

    with cd4_mdf.open("rb") as cd4_fp:
        for item in sorted(cd4_iso_files, key=lambda x: x.path.lower()):
            parts = item.path.replace("\\", "/").split("/")
            if parts[0].lower() == "multimedia":
                parts[0] = "Multimedia"
            rel_path = "/".join(parts)
            rel_low = rel_path.lower()

            existing = final_files.get(rel_low)
            if existing is not None:
                # HD/Setup files take precedence over CD4 PLAY_DISC
                cd4_crc = 0
                for chunk in iter_iso_extent_chunks(cd4_fp, cd4_off, item.lba, 0, item.size):
                    cd4_crc = zlib.crc32(chunk, cd4_crc)
                cd4_crc &= 0xFFFFFFFF
                if f"0x{cd4_crc:08X}" == existing["crc32"]:
                    cd4_skipped_identical += 1
                else:
                    cd4_skipped_superseded_hd += 1
                    cd4_superseded_list.append(rel_path)
                continue

            dst = (out_game_dir / rel_path).resolve()
            if not dst.is_relative_to(out_root):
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
                    info = {
                        "path": rel_path,
                        "source": "cd4_play_disc",
                        "size": item.size,
                        "crc32": f"0x{existing_crc:08X}",
                        "sha256": existing_sha,
                    }
                    cd4_files_info.append(info)
                    final_files[rel_low] = info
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
            info = {
                "path": rel_path,
                "source": "cd4_play_disc",
                "size": written,
                "crc32": f"0x{crc & 0xFFFFFFFF:08X}",
                "sha256": sha.hexdigest(),
            }
            cd4_files_info.append(info)
            final_files[rel_low] = info

    # 3. Apply Patch106e.exe (251 CRC32-verified files overlaid on top)
    patch_extracted = 0
    patch_reused = 0
    patch_overwrote = 0
    patch_added = 0
    patch_files_info: List[Dict] = []

    if apply_patch106e:
        for rec in patch_records:
            dst = (out_game_dir / rec.rel_path).resolve()
            if not dst.is_relative_to(out_root):
                raise ValueError(f"Unsafe Patch106e path: {rec.rel_path!r}")
            dst.parent.mkdir(parents=True, exist_ok=True)
            rel_low = rec.rel_path.lower()
            existed_before = rel_low in final_files

            if verify_existing and dst.exists() and dst.stat().st_size == rec.uncomp_size:
                existing_crc, existing_sha, _ = _file_crc32_and_sha256(dst)
                if existing_crc == rec.crc32:
                    patch_reused += 1
                    if existed_before:
                        patch_overwrote += 1
                    else:
                        patch_added += 1
                    info = {
                        "path": rec.rel_path,
                        "source": "patch_106e",
                        "size": rec.uncomp_size,
                        "crc32": f"0x{rec.crc32:08X}",
                        "sha256": existing_sha,
                    }
                    patch_files_info.append(info)
                    final_files[rel_low] = info
                    continue

            span = patch_bytes[patch_delta + rec.start_off : patch_delta + rec.end_off]
            decoded = _decode_wise_record_bytes(span, rec)
            if decoded is None:
                raise RuntimeError(f"CRC32/size verification failed for Patch106e file {rec.rel_path}")
            dst.write_bytes(decoded)
            patch_extracted += 1
            if existed_before:
                patch_overwrote += 1
            else:
                patch_added += 1
            info = {
                "path": rec.rel_path,
                "source": "patch_106e",
                "size": len(decoded),
                "crc32": f"0x{rec.crc32:08X}",
                "sha256": hashlib.sha256(decoded).hexdigest(),
            }
            patch_files_info.append(info)
            final_files[rel_low] = info

        ver_path = out_game_dir / "Exe" / "version.dat"
        ver_str = ver_path.read_text(encoding="ascii", errors="replace").strip() if ver_path.exists() else ""
        if ver_str != "1.06e":
            raise RuntimeError(f"Expected Exe/version.dat == '1.06e', got {ver_str!r}")
    else:
        ver_str = ""

    final_list = sorted(final_files.values(), key=lambda x: x["path"].lower())
    summary = {
        "game": "hsj",
        "version": ver_str,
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
        "cd4_skipped_superseded_hd": cd4_skipped_superseded_hd,
        "cd4_superseded_files": cd4_superseded_list,
        "cd4_map_files_added": sum(1 for f in cd4_files_info if "/map/" in f["path"].lower()),
        "cd4_mov_files_added": sum(1 for f in cd4_files_info if "/mov/" in f["path"].lower()),
        "patch106e_delta": f"0x{patch_delta:X}" if apply_patch106e else None,
        "patch106e_files_total": len(patch_files_info),
        "patch106e_bytes_total": sum(f["size"] for f in patch_files_info),
        "patch106e_overwrote": patch_overwrote,
        "patch106e_added": patch_added,
        "patch106e_extracted": patch_extracted,
        "patch106e_reused": patch_reused,
        "total_files": len(final_list),
        "total_bytes": sum(f["size"] for f in final_list),
        "files": final_list,
    }

    if manifest_out is not None:
        manifest_out.parent.mkdir(parents=True, exist_ok=True)
        manifest_out.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    return {k: v for k, v in summary.items() if k != "files"}
