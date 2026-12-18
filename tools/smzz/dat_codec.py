"""Schema-driven loss-less codec for text-bearing smzz .DAT files.

Every stride, field offset, and byte capacity below was verified directly in
Sm_win2.exe disassembly (docs/smzz_localization.md):
  - Misc/Item_dat.dat  : stride 182 B (0xB6), 374 records
      name @ +0x70 (10 B, copied 4+4+2 + local NUL at 0x0041EF9D)
      desc @ +0x7A (60 B, copied 15*4  + local NUL at 0x0041EB87; 42 B/line x 2 lines)
  - Misc/Mag_dat.DAT   : stride 144 B (0x90), 106 records
      name @ +0x4A (10 B, copied 4+4+2 + local NUL at 0x00423486)
      desc @ +0x54 (60 B, 42 B/line x 2 lines)
  - Misc/Man_base.dat  : stride 58 B (0x3A), 116 records
      name @ +0x30 (10 B, copied 4+4+2 + local NUL at 0x0042678E)
  - Misc/STA_SCR.DAT   : stride 26 B (0x1A), 36 records
      title @ +0x02 (24 B, NUL-terminated -> max_bytes=23)
  - Stage/*/SDES_*.DAT : fixed 128 B (0x80), 1 record/file (36 files)
      title     @ +0x00 (24 B, copied 6*4 + local NUL at 0x0042FB0B; centered in 144 px)
      win_cond  @ +0x18 (52 B, auto-wrapped 26 B/line x 2 lines at 0x0042FBC7)
      lose_cond @ +0x4C (52 B, auto-wrapped 26 B/line x 2 lines at 0x0042FD04)
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional


@dataclass(frozen=True)
class DatFieldSpec:
    name: str
    offset: int
    slot_bytes: int
    max_bytes: int  # max writable bytes (slot_bytes if engine copies fixed-N + local NUL, else slot_bytes-1)
    max_line_bytes: int  # byte-count wrap column in engine (0 = single line)
    max_lines: int
    max_width_px: int


@dataclass(frozen=True)
class DatSchema:
    schema_id: str
    stride: int
    expected_records: Optional[int]
    fields: tuple[DatFieldSpec, ...]


DAT_SCHEMAS: Dict[str, DatSchema] = {
    "item_dat": DatSchema(
        schema_id="item_dat",
        stride=182,
        expected_records=374,
        fields=(
            DatFieldSpec("name", 0x70, 10, 10, 0, 1, 60),
            DatFieldSpec("desc", 0x7A, 60, 60, 42, 2, 252),
        ),
    ),
    "mag_dat": DatSchema(
        schema_id="mag_dat",
        stride=144,
        expected_records=106,
        fields=(
            DatFieldSpec("name", 0x4A, 10, 10, 0, 1, 60),
            DatFieldSpec("desc", 0x54, 60, 60, 42, 2, 252),
        ),
    ),
    "man_base": DatSchema(
        schema_id="man_base",
        stride=58,
        expected_records=116,
        fields=(
            DatFieldSpec("name", 0x30, 10, 10, 0, 1, 60),
        ),
    ),
    "sta_scr": DatSchema(
        schema_id="sta_scr",
        stride=26,
        expected_records=36,
        fields=(
            DatFieldSpec("title", 0x02, 24, 23, 0, 1, 138),
        ),
    ),
    "sdes": DatSchema(
        schema_id="sdes",
        stride=128,
        expected_records=1,
        fields=(
            DatFieldSpec("title", 0x00, 24, 24, 0, 1, 144),
            DatFieldSpec("win_cond", 0x18, 52, 52, 26, 2, 156),
            DatFieldSpec("lose_cond", 0x4C, 52, 52, 26, 2, 156),
        ),
    ),
}


@dataclass
class DatTextEntry:
    record_index: int
    field_name: str
    text: str
    offset: int
    slot_bytes: int
    max_bytes: int
    max_line_bytes: int
    max_lines: int
    max_width_px: int

    @property
    def key(self) -> str:
        return f"r{self.record_index:03d}_{self.field_name}"


def identify_dat_schema(rel_path: str) -> Optional[DatSchema]:
    """Identify the text-bearing .DAT schema from a game-relative path."""
    norm = rel_path.replace("\\", "/").upper()
    base = norm.rsplit("/", 1)[-1]
    if norm == "MISC/ITEM_DAT.DAT":
        return DAT_SCHEMAS["item_dat"]
    if norm == "MISC/MAG_DAT.DAT":
        return DAT_SCHEMAS["mag_dat"]
    if norm == "MISC/MAN_BASE.DAT":
        return DAT_SCHEMAS["man_base"]
    if norm == "MISC/STA_SCR.DAT":
        return DAT_SCHEMAS["sta_scr"]
    if norm.startswith("STAGE/") and base.startswith("SDES_") and base.endswith(".DAT"):
        return DAT_SCHEMAS["sdes"]
    return None


def extract_dat_bytes(data: bytes, schema: DatSchema) -> List[DatTextEntry]:
    """Extract all text fields from a structured .DAT binary buffer."""
    if len(data) % schema.stride != 0:
        raise ValueError(
            f"{schema.schema_id}: size {len(data)} is not a multiple of stride {schema.stride}"
        )
    count = len(data) // schema.stride
    if schema.expected_records is not None and count != schema.expected_records:
        raise ValueError(
            f"{schema.schema_id}: expected {schema.expected_records} records, got {count}"
        )

    entries: List[DatTextEntry] = []
    for rec_idx in range(count):
        base = rec_idx * schema.stride
        for f in schema.fields:
            raw = data[base + f.offset : base + f.offset + f.slot_bytes]
            nul = raw.find(b"\x00")
            text_bytes = raw if nul == -1 else raw[:nul]
            text = text_bytes.decode("cp950")
            entries.append(
                DatTextEntry(
                    record_index=rec_idx,
                    field_name=f.name,
                    text=text,
                    offset=base + f.offset,
                    slot_bytes=f.slot_bytes,
                    max_bytes=f.max_bytes,
                    max_line_bytes=f.max_line_bytes,
                    max_lines=f.max_lines,
                    max_width_px=f.max_width_px,
                )
            )
    return entries


def repack_dat_bytes(
    original_data: bytes,
    schema: DatSchema,
    replacements: Dict[str, str],
    truncate: bool = False,
) -> bytes:
    """Repack text replacements into a copy of original_data, strictly enforcing field bounds."""
    if len(original_data) % schema.stride != 0:
        raise ValueError(
            f"{schema.schema_id}: size {len(original_data)} is not a multiple of stride {schema.stride}"
        )
    count = len(original_data) // schema.stride
    out = bytearray(original_data)
    field_map = {f.name: f for f in schema.fields}

    for key, text in replacements.items():
        if not key.startswith("r") or "_" not in key:
            raise ValueError(f"Invalid DAT entry key {key!r}")
        rec_s, field_name = key[1:].split("_", 1)
        rec_idx = int(rec_s)
        if not (0 <= rec_idx < count):
            raise ValueError(f"{schema.schema_id}: record index {rec_idx} out of range 0..{count-1}")
        if field_name not in field_map:
            raise ValueError(f"{schema.schema_id}: unknown field {field_name!r}")

        spec = field_map[field_name]
        try:
            enc = text.encode("cp950")
        except UnicodeEncodeError as exc:
            raise ValueError(f"{schema.schema_id}.{key}: non-CP950 text {text!r}") from exc
        if b"\x00" in enc or b"\n" in enc or b"\r" in enc:
            raise ValueError(f"{schema.schema_id}.{key}: control byte (NUL/CR/LF) in {text!r}")

        if len(enc) > spec.max_bytes:
            if not truncate:
                raise ValueError(
                    f"{schema.schema_id}.{key}: {len(enc)} B exceeds max_bytes={spec.max_bytes} B ({text!r})"
                )
            # Safe truncation without splitting a 2-byte Big5 character
            cut = 0
            while cut < len(enc):
                step = 2 if enc[cut] > 0x80 else 1
                if cut + step > spec.max_bytes:
                    break
                cut += step
            enc = enc[:cut]

        padded = enc + b"\x00" * (spec.slot_bytes - len(enc))
        start = rec_idx * schema.stride + spec.offset
        out[start : start + spec.slot_bytes] = padded

    return bytes(out)


def discover_text_dat_files(game_dir: Path) -> List[tuple[Path, DatSchema]]:
    """Find all text-bearing .DAT files in work/smzz/game/ in deterministic order."""
    found: List[tuple[Path, DatSchema]] = []
    for p in sorted(game_dir.rglob("*.[dD][aA][tT]")):
        rel = p.relative_to(game_dir).as_posix()
        schema = identify_dat_schema(rel)
        if schema is not None:
            found.append((p, schema))
    return found
