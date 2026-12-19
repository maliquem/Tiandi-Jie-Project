"""Loss-less XOR cipher and schema-driven codec for ychjl public/*.ENC tables.

Verified empirically across all 13 public/*.ENC files and RPG.exe loaders:
  - Encryption: byte[i] ^= (i % 255)   (period 255, NOT 256!)
  - Text-bearing schemas:
      * Ail2.ENC     : 700 x 926 B (RPG.exe @ 0x00439EDA) -> name @ +0x000 (20 B), desc @ +0x188 (300 B)
      * Api.enc      : 255 x 848 B (RPG.exe @ 0x0041F5B2) -> name @ +0x00C (20 B)
      * Firttech.enc : 500 x 560 B (RPG.exe @ 0x00439F5B) -> name @ +0x004 (20 B), desc @ +0x17C (108 B)
      * Magiccon.enc : 500 x  64 B (RPG.exe @ 0x00444189) -> name @ +0x004 (20 B)
      * Battlegb.enc :  66 x  94 B (RPG.exe @ 0x00433E03) -> name @ +0x018 (32 B)
      * Enemy_ai.enc : 283 x  56 B (RPG.exe @ 0x004440EC) -> name @ +0x004 (20 B)
      * Layoutgr.enc : 250 x 508 B (RPG.exe @ 0x00424371) -> name @ +0x044 (40 B)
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
    stride: int
    expected_records: Optional[int]
    user_facing: bool
    fields: Tuple[EncFieldSpec, ...]


ENC_SCHEMAS: Dict[str, EncSchema] = {
    "ail2": EncSchema(
        schema_id="ail2",
        filename="Ail2.ENC",
        stride=926,
        expected_records=700,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x000, 20, 19, 228, 1),
            EncFieldSpec("desc", 0x188, 300, 299, 0, 0),
        ),
    ),
    "api": EncSchema(
        schema_id="api",
        filename="Api.enc",
        stride=848,
        expected_records=255,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x00C, 20, 19, 228, 1),
        ),
    ),
    "firttech": EncSchema(
        schema_id="firttech",
        filename="Firttech.enc",
        stride=560,
        expected_records=500,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x004, 20, 19, 228, 1),
            EncFieldSpec("desc", 0x17C, 108, 107, 0, 0),
        ),
    ),
    "magiccon": EncSchema(
        schema_id="magiccon",
        filename="Magiccon.enc",
        stride=64,
        expected_records=500,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x004, 20, 19, 228, 1),
        ),
    ),
    "battlegb": EncSchema(
        schema_id="battlegb",
        filename="Battlegb.enc",
        stride=94,
        expected_records=66,
        user_facing=True,
        fields=(
            EncFieldSpec("name", 0x018, 32, 31, 360, 0),
        ),
    ),
    "enemy_ai": EncSchema(
        schema_id="enemy_ai",
        filename="Enemy_ai.enc",
        stride=56,
        expected_records=283,
        user_facing=False,
        fields=(
            EncFieldSpec("name", 0x004, 20, 19, 228, 1),
        ),
    ),
    "layoutgr": EncSchema(
        schema_id="layoutgr",
        filename="Layoutgr.enc",
        stride=508,
        expected_records=250,
        user_facing=False,
        fields=(
            EncFieldSpec("name", 0x044, 40, 39, 440, 1),
        ),
    ),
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
        return f"r{self.record_index:03d}_{self.field_name}"


def decode_enc_bytes(raw: bytes) -> bytes:
    """Decrypt a ychjl .ENC byte stream using XOR (i % 255)."""
    return bytes(b ^ (i % 255) for i, b in enumerate(raw))


def encode_enc_bytes(plain: bytes) -> bytes:
    """Encrypt a plaintext .ENC byte stream using XOR (i % 255)."""
    return bytes(b ^ (i % 255) for i, b in enumerate(plain))


def identify_enc_schema(rel_path: str) -> Optional[EncSchema]:
    """Identify the schema of a .ENC file by its game-relative path or filename."""
    base = rel_path.replace("\\", "/").rsplit("/", 1)[-1].lower()
    for schema in ENC_SCHEMAS.values():
        if schema.filename.lower() == base:
            return schema
    return None


def extract_enc_bytes(raw_data: bytes, schema: EncSchema) -> List[EncTextEntry]:
    """Decrypt and extract all text fields from a structured .ENC binary buffer."""
    plain = decode_enc_bytes(raw_data)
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
            text = text_bytes.decode("cp950")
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


def repack_enc_bytes(
    original_raw: bytes,
    schema: EncSchema,
    replacements: Dict[str, str],
    truncate: bool = False,
) -> bytes:
    """Repack text replacements into a copy of original_raw (.ENC), enforcing field bounds."""
    plain = bytearray(decode_enc_bytes(original_raw))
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

    return encode_enc_bytes(bytes(plain))


def discover_enc_files(game_dir: Path, only_text_schemas: bool = False) -> List[Tuple[Path, Optional[EncSchema]]]:
    """Find all .ENC files in work/ychjl/game/ (excluding localization overlays)."""
    found: List[Tuple[Path, Optional[EncSchema]]] = []
    for p in sorted(game_dir.rglob("*.[eE][nN][cC]")):
        top = p.relative_to(game_dir).parts[0].lower()
        if top in {"en", "pt-br", "es"}:
            continue
        rel = p.relative_to(game_dir).as_posix()
        schema = identify_enc_schema(rel)
        if only_text_schemas and schema is None:
            continue
        found.append((p, schema))
    return found
