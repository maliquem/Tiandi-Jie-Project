"""Loss-less XOR cipher and schema-driven codec for hsj Multimedia/public/*.ENC + *.DAT pairs.

Verified empirically across Multimedia/public/ in hsj v1.06E:
  - Encryption: ENC[i] = DAT[i] ^ (i % 255)   (period 255, NOT 256!)
  - All user-facing tables exist as synchronized (.DAT plaintext + .ENC XOR-encrypted) pairs:
      * Ail2.{ENC,DAT}     : 1,120 x 926 B -> name @ +0x000 (20 B), desc @ +0x188 (300 B)
      * Api.{enc,DAT}      : 1,502 x 848 B -> name @ +0x00C (20 B)
      * Firttech.{enc,DAT} : 1,821 x 560 B -> name @ +0x004 (20 B), desc @ +0x17C (108 B)
      * Magiccon.{enc,DAT} :   500 x  64 B -> name @ +0x004 (20 B)
      * Battlegb.{enc,DAT} :    66 x  94 B -> name @ +0x018 (32 B)
  - Non-user-facing tables (verified for round-trip, excluded from translation corpus):
      * Enemy_ai.{enc,DAT} :   283 x  56 B -> name @ +0x004 (20 B)
      * Layoutgr.{enc,DAT} :   257 x 508 B -> name @ +0x044 (40 B)
      * Layoutg.{enc,DAT}  :    41 x 508 B -> name @ +0x044 (40 B)
  - Numeric-only tables (no text fields):
      LayoutTeam, Levelup, Magictb, Miscinfo, Refinek, Refinet, Shopitem, Layout.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple


@dataclass(frozen=True)
class EncFieldSpec:
    name: str
    offset: int
    slot_bytes: int
    max_bytes: int
    max_width_px: int
    max_lines: int


@dataclass(frozen=True)
class EncSchema:
    schema_id: str
    filename: str
    dat_filename: str
    stride: int
    expected_records: Optional[int]
    user_facing: bool
    fields: Tuple[EncFieldSpec, ...]


ENC_SCHEMAS: Dict[str, EncSchema] = {
    "ail2": EncSchema(
        schema_id="ail2",
        filename="Ail2.ENC",
        dat_filename="Ail2.DAT",
        stride=926,
        expected_records=1120,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x000, 20, 19, 200, 1),
            EncFieldSpec("desc", 0x188, 300, 299, 0, 0),
        ),
    ),
    "api": EncSchema(
        schema_id="api",
        filename="Api.enc",
        dat_filename="Api.DAT",
        stride=848,
        expected_records=1502,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x00C, 20, 19, 200, 1),
        ),
    ),
    "firttech": EncSchema(
        schema_id="firttech",
        filename="Firttech.enc",
        dat_filename="Firttech.DAT",
        stride=560,
        expected_records=1821,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x004, 20, 19, 200, 1),
            EncFieldSpec("desc", 0x17C, 108, 107, 0, 0),
        ),
    ),
    "magiccon": EncSchema(
        schema_id="magiccon",
        filename="Magiccon.enc",
        dat_filename="Magiccon.DAT",
        stride=64,
        expected_records=500,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x004, 20, 19, 200, 1),
        ),
    ),
    "battlegb": EncSchema(
        schema_id="battlegb",
        filename="Battlegb.enc",
        dat_filename="Battlegb.DAT",
        stride=94,
        expected_records=66,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x018, 32, 31, 320, 1),
        ),
    ),
    "enemy_ai": EncSchema(
        schema_id="enemy_ai",
        filename="Enemy_ai.enc",
        dat_filename="Enemy_ai.DAT",
        stride=56,
        expected_records=283,
        user_facing=False,
        fields=(
            EncFieldSpec("name", 0x004, 20, 19, 200, 1),
        ),
    ),
    "layoutgr": EncSchema(
        schema_id="layoutgr",
        filename="Layoutgr.enc",
        dat_filename="Layoutgr.DAT",
        stride=508,
        expected_records=257,
        user_facing=False,
        fields=(
            EncFieldSpec("name", 0x044, 40, 39, 400, 1),
        ),
    ),
    "layoutg": EncSchema(
        schema_id="layoutg",
        filename="Layoutg.enc",
        dat_filename="Layoutg.DAT",
        stride=508,
        expected_records=41,
        user_facing=False,
        fields=(
            EncFieldSpec("name", 0x044, 40, 39, 400, 1),
        ),
    ),
}

# Exact pairs in Multimedia/public/ verified to satisfy ENC[i] == DAT[i] ^ (i % 255)
SYNCED_PAIR_STEMS = {
    "ail2",
    "api",
    "battlegb",
    "enemy_ai",
    "firttech",
    "layoutg",
    "layoutgr",
    "layoutteam",
    "magiccon",
    "miscinfo",
    "refinek",
    "shopitem",
}


@dataclass
class EncTextEntry:
    record_index: int
    field_name: str
    text: str
    offset: int
    slot_bytes: int
    max_bytes: int
    max_width_px: int
    max_lines: int

    @property
    def key(self) -> str:
        return f"r{self.record_index:04d}_{self.field_name}"


def decode_enc_bytes(raw: bytes) -> bytes:
    """Decrypt an hsj .ENC byte stream using XOR (i % 255)."""
    return bytes(b ^ (i % 255) for i, b in enumerate(raw))


def encode_enc_bytes(plain: bytes) -> bytes:
    """Encrypt a plaintext .DAT byte stream into .ENC using XOR (i % 255)."""
    return bytes(b ^ (i % 255) for i, b in enumerate(plain))


def identify_enc_schema(rel_path: str) -> Optional[EncSchema]:
    """Identify the schema of a Multimedia/public .ENC (or .DAT) file."""
    norm = rel_path.replace("\\", "/")
    parts = [p.lower() for p in norm.split("/")]
    # Ignore dev backups in Multimedia/public/Animation, Source, special
    if any(sub in parts[:-1] for sub in ("animation", "source", "special")):
        return None
    base = parts[-1]
    for schema in ENC_SCHEMAS.values():
        if schema.filename.lower() == base or schema.dat_filename.lower() == base:
            return schema
    return None


def find_paired_dat_path(enc_path: Path) -> Optional[Path]:
    """Return the sibling plaintext .DAT path for a Multimedia/public/*.ENC file, if present."""
    stem_l = enc_path.stem.lower()
    if not enc_path.parent.exists():
        return None
    for cand in enc_path.parent.iterdir():
        if cand.is_file() and cand.suffix.lower() == ".dat" and cand.stem.lower() == stem_l:
            return cand
    return None


def extract_plain_table_bytes(plain: bytes, schema: EncSchema) -> List[EncTextEntry]:
    """Extract all text fields from a decrypted/plaintext table buffer."""
    if len(plain) % schema.stride != 0:
        raise ValueError(
            f"{schema.schema_id}: size {len(plain)} is not a multiple of stride {schema.stride}"
        )
    count = len(plain) // schema.stride
    if schema.expected_records is not None and count != schema.expected_records:
        raise ValueError(
            f"{schema.schema_id}: expected {schema.expected_records} records, got {count}"
        )

    entries: List[EncTextEntry] = []
    for rec_idx in range(count):
        base = rec_idx * schema.stride
        for f in schema.fields:
            raw = plain[base + f.offset : base + f.offset + f.slot_bytes]
            nul = raw.find(b"\x00")
            text_bytes = raw if nul == -1 else raw[:nul]
            try:
                text = text_bytes.decode("cp950")
            except UnicodeDecodeError:
                # Non-user-facing debug tables (e.g., Layoutgr record 0) may contain stray high bytes
                if schema.user_facing:
                    raise
                text = text_bytes.decode("cp950", errors="replace")
            entries.append(
                EncTextEntry(
                    record_index=rec_idx,
                    field_name=f.name,
                    text=text,
                    offset=base + f.offset,
                    slot_bytes=f.slot_bytes,
                    max_bytes=f.max_bytes,
                    max_width_px=f.max_width_px,
                    max_lines=f.max_lines,
                )
            )
    return entries


def extract_enc_bytes(raw_data: bytes, schema: EncSchema) -> List[EncTextEntry]:
    """Decrypt and extract all text fields from a structured .ENC binary buffer."""
    return extract_plain_table_bytes(decode_enc_bytes(raw_data), schema)


def repack_enc_and_dat_bytes(
    original_enc_raw: bytes,
    schema: EncSchema,
    replacements: Dict[str, str],
    truncate: bool = False,
) -> Tuple[bytes, bytes]:
    """Repack text replacements and return synchronized (new_enc_bytes, new_plain_dat_bytes)."""
    plain = bytearray(decode_enc_bytes(original_enc_raw))
    if len(plain) % schema.stride != 0:
        raise ValueError(
            f"{schema.schema_id}: size {len(plain)} is not a multiple of stride {schema.stride}"
        )
    count = len(plain) // schema.stride
    field_map = {f.name: f for f in schema.fields}

    for key, text in replacements.items():
        if not key.startswith("r") or "_" not in key:
            raise ValueError(f"Invalid ENC entry key {key!r}")
        rec_s, field_name = key[1:].split("_", 1)
        rec_idx = int(rec_s)
        if not (0 <= rec_idx < count):
            raise ValueError(f"{schema.schema_id}: record index {rec_idx} out of range 0..{count - 1}")
        if field_name not in field_map:
            raise ValueError(f"{schema.schema_id}: unknown field {field_name!r}")

        spec = field_map[field_name]
        try:
            enc = text.encode("cp950")
        except UnicodeEncodeError as exc:
            raise ValueError(f"{schema.schema_id}.{key}: non-CP950 text {text!r}") from exc
        if b"\x00" in enc:
            raise ValueError(f"{schema.schema_id}.{key}: embedded NUL byte in {text!r}")

        if len(enc) > spec.max_bytes:
            if not truncate:
                raise ValueError(
                    f"{schema.schema_id}.{key}: {len(enc)} B exceeds max_bytes={spec.max_bytes} B ({text!r})"
                )
            cut = 0
            while cut < len(enc):
                step = 2 if enc[cut] > 0x80 else 1
                if cut + step > spec.max_bytes:
                    break
                cut += step
            enc = enc[:cut]

        padded = enc + b"\x00" * (spec.slot_bytes - len(enc))
        start = rec_idx * schema.stride + spec.offset
        plain[start : start + spec.slot_bytes] = padded

    plain_bytes = bytes(plain)
    return encode_enc_bytes(plain_bytes), plain_bytes


def repack_enc_bytes(
    original_raw: bytes,
    schema: EncSchema,
    replacements: Dict[str, str],
    truncate: bool = False,
) -> bytes:
    """Repack text replacements into an .ENC binary buffer."""
    enc_bytes, _ = repack_enc_and_dat_bytes(original_raw, schema, replacements, truncate=truncate)
    return enc_bytes


def discover_enc_files(game_dir: Path, only_text_schemas: bool = False) -> List[Tuple[Path, Optional[EncSchema]]]:
    """Find all top-level Multimedia/public/*.ENC files in work/hsj/game/ (excluding overlays and backups)."""
    found: List[Tuple[Path, Optional[EncSchema]]] = []
    for p in sorted(game_dir.rglob("*.[eE][nN][cC]")):
        rel_parts = p.relative_to(game_dir).parts
        if rel_parts[0].lower() in {"en", "pt-br", "es"}:
            continue
        if any(seg.lower() in {"animation", "source", "special"} for seg in rel_parts[:-1]):
            continue
        rel = p.relative_to(game_dir).as_posix()
        schema = identify_enc_schema(rel)
        if only_text_schemas and schema is None:
            continue
        found.append((p, schema))
    return found
