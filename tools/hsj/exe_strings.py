"""PE32 / StarForce v3.03.017 auditor and .data string catalog for hsj Exe/Rpg.exe.

Current measured state (hsj v1.06E):
  - Exe/Rpg.exe (649,728 B, ImageBase=0x00400000, EP=0x009BD000 in .start) is protected by
    StarForce Copy Protection System v3.03.017 (BuildSignature: 3.03.017, 26.03.03).
  - .start (0x009BD000) executes `push 0x106A304A; jmp [protect.dll!ORD#1]`, delegating
    decryption of .sforce (0x00401000..0x0049B000, entropy 7.999) and IAT/OEP reconstruction
    to protect.dll's 2.43 MB encrypted VM overlay + unsigned x86 kernel drivers
    (prodrv06.sys, prohlp02.sys, prosync1.sys) and PLAY_DISC optical challenge.
  - Until Rpg_clean.exe is dumped/reconstructed in Phase 2 (without installing unsigned kernel
    drivers on Windows 11 x64), verify_and_extract_exe_strings() cleanly detects StarForce
    protection and returns an empty catalog rather than fabricating unverified VAs.
"""

from __future__ import annotations

import hashlib
import math
import shutil
import struct
from collections import Counter
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple

IMAGE_BASE = 0x00400000
EXPECTED_V106E_SFORCE_SIZE = 649_728


@dataclass(frozen=True)
class ExeStringEntry:
    entry_id: str
    va: int
    category: str
    original_zh: str
    text_xrefs: Tuple[int, ...]
    data_ptr_slots: Tuple[int, ...]
    max_width_px: int
    notes: str = ""


# Populated once Rpg_clean.exe (.sforce decrypted) is reconstructed in Phase 2.
USER_FACING_EXE_STRINGS: Tuple[ExeStringEntry, ...] = ()
EXCLUDED_EXE_STRINGS: Tuple[Tuple[int, str, str], ...] = ()


def _shannon_entropy(data: bytes) -> float:
    if not data:
        return 0.0
    counts = Counter(data)
    n = len(data)
    return -sum((c / n) * math.log2(c / n) for c in counts.values())


def inspect_rpg_exe(exe_path: Path) -> Dict:
    """Statically inspect Exe/Rpg.exe and detect StarForce v3.03.017 protection vs clean PE32."""
    data = Path(exe_path).read_bytes()
    if len(data) < 0x100 or data[:2] != b"MZ":
        raise ValueError(f"{exe_path}: not a PE executable")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 0xF8 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        raise ValueError(f"{exe_path}: invalid PE header")

    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    entry_rva = struct.unpack_from("<I", data, pe_off + 24 + 16)[0]
    image_base = struct.unpack_from("<I", data, pe_off + 24 + 28)[0]
    sec_off = pe_off + 24 + opt_size

    sections: List[Dict] = []
    sec_names: List[str] = []
    for i in range(num_sec):
        so = sec_off + i * 40
        name = data[so : so + 8].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        vsize, rva, rsize, roff = struct.unpack_from("<IIII", data, so + 8)
        chars = struct.unpack_from("<I", data, so + 36)[0]
        raw_slice = data[roff : roff + rsize] if rsize and roff < len(data) else b""
        sec_names.append(name)
        sections.append(
            {
                "name": name,
                "va": f"0x{image_base + rva:08X}",
                "rva": f"0x{rva:06X}",
                "vsize": f"0x{vsize:06X}",
                "roff": f"0x{roff:06X}",
                "rsize": f"0x{rsize:06X}",
                "chars": f"0x{chars:08X}",
                "entropy": round(_shannon_entropy(raw_slice), 3),
            }
        )

    is_starforce = ".sforce" in sec_names and ".start" in sec_names
    start_stub_hex = ""
    if is_starforce:
        st_sec = next(s for s in sections if s["name"] == ".start")
        st_roff = int(st_sec["roff"], 16)
        start_stub_hex = data[st_roff : st_roff + 11].hex(" ")

    return {
        "file": str(exe_path),
        "size": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "image_base": f"0x{image_base:08X}",
        "entry_va": f"0x{image_base + entry_rva:08X}",
        "is_starforce_protected": is_starforce,
        "starforce_version": "3.03.017 (26.03.03)" if is_starforce else None,
        "start_stub_bytes": start_stub_hex if is_starforce else None,
        "sections": sections,
    }


def ensure_sforce_backup(game_dir: Path) -> Optional[Path]:
    """Preserve an immutable backup work/hsj/game/Exe/Rpg_sforce_orig.exe if Rpg.exe is StarForce-packed."""
    rpg_path = game_dir / "Exe" / "Rpg.exe"
    backup_path = game_dir / "Exe" / "Rpg_sforce_orig.exe"
    if not rpg_path.exists():
        return None
    info = inspect_rpg_exe(rpg_path)
    if info["is_starforce_protected"] and not backup_path.exists():
        shutil.copy2(rpg_path, backup_path)
    return backup_path if backup_path.exists() else None


def _va_to_file_offset(data: bytes, va: int) -> Optional[int]:
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 24 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return None
    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    image_base = struct.unpack_from("<I", data, pe_off + 24 + 28)[0]
    rva = va - image_base
    sec_off = pe_off + 24 + opt_size
    for i in range(num_sec):
        so = sec_off + i * 40
        _, s_rva, rsize, roff = struct.unpack_from("<IIII", data, so + 8)
        rel = rva - s_rva
        if 0 <= rel < rsize:
            off = roff + rel
            return off if off < len(data) else None
    return None


def verify_and_extract_exe_strings(exe_path: Path) -> List[Dict]:
    """Verify cataloged .data strings if exe_path is an unpacked PE32; return [] if StarForce-encrypted."""
    info = inspect_rpg_exe(exe_path)
    if info["is_starforce_protected"] or not USER_FACING_EXE_STRINGS:
        return []

    data = Path(exe_path).read_bytes()
    records: List[Dict] = []
    for entry in USER_FACING_EXE_STRINGS:
        raw_off = _va_to_file_offset(data, entry.va)
        if raw_off is None:
            raise ValueError(f"{entry.entry_id}: VA 0x{entry.va:08X} out of PE section bounds")
        end = data.find(b"\x00", raw_off)
        if end == -1:
            raise ValueError(f"{entry.entry_id}: missing NUL terminator at 0x{entry.va:08X}")
        actual = data[raw_off:end].decode("cp950")
        if actual != entry.original_zh:
            raise ValueError(
                f"{entry.entry_id} @ 0x{entry.va:08X}: mismatch {actual!r} != {entry.original_zh!r}"
            )
        for slot_va in entry.data_ptr_slots:
            slot_off = _va_to_file_offset(data, slot_va)
            if slot_off is None or slot_off > len(data) - 4:
                raise ValueError(f"{entry.entry_id}: .data slot 0x{slot_va:08X} out of bounds")
            slot_val = struct.unpack_from("<I", data, slot_off)[0]
            if slot_val != entry.va:
                raise ValueError(
                    f"{entry.entry_id}: .data slot 0x{slot_va:08X} holds 0x{slot_val:08X}, expected 0x{entry.va:08X}"
                )
        rec = asdict(entry)
        rec["va_hex"] = f"0x{entry.va:08X}"
        rec["byte_len_zh"] = len(data[raw_off:end])
        rec["text_xrefs_hex"] = [f"0x{x:08X}" for x in entry.text_xrefs]
        rec["data_ptr_slots_hex"] = [f"0x{x:08X}" for x in entry.data_ptr_slots]
        records.append(rec)
    return records
