"""CLI for the deterministic ychjl extraction, codec, font, and corpus pipeline.

Usage:
  python -m tools.ychjl.cli extract-discs    [--isos-dir ...] [--out-dir ...] [--manifest ...]
  python -m tools.ychjl.cli verify-roundtrip --game-dir work/ychjl/game
  python -m tools.ychjl.cli export-font      --game-dir work/ychjl/game --out-dir traducao/ychjl
  python -m tools.ychjl.cli extract          --game-dir work/ychjl/game --out-dir traducao/ychjl/extracted
  python -m tools.ychjl.cli validate         --corpus traducao/ychjl/extracted/corpus.jsonl [--widths traducao/ychjl/font_widths.json]
  python -m tools.ychjl.cli merge-export     --export <gametrans ychjl_en.json> --out work/ychjl/ychjl_en_corpus.jsonl
  python -m tools.ychjl.cli repack           --game-dir work/ychjl/game --translations <json_or_jsonl> --out-dir <staging_dir>
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from .dat_codec import discover_vfs_dat_files, pack_dat_bytes, parse_dat_bytes
from .enc_codec import (
    decode_enc_bytes,
    discover_enc_files,
    encode_enc_bytes,
    extract_enc_bytes,
    identify_enc_schema,
    repack_enc_bytes,
)
from .exe_strings import EXCLUDED_EXE_STRINGS, USER_FACING_EXE_STRINGS, verify_and_extract_exe_strings
from .extract_discs import extract_all_discs
from .font_tool import export_font_assets
from .msg_codec import (
    discover_live_msg_sources,
    discover_msg_files,
    pack_lis_bytes,
    pack_msg_bytes,
    parse_eve_speakers,
    parse_lis_bytes,
    parse_msg_bytes,
)
from .wordwrap import validate_entry_budget, wrap_english_msg

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_ISOS_DIR = (
    REPO_ROOT
    / "Jogos"
    / "Tiandi Jie Prequel Youcheng Huanjian Lu (天地劫序傳：幽城幻劍錄, 2001)"
)
DEFAULT_GAME_DIR = REPO_ROOT / "work" / "ychjl" / "game"
DEFAULT_MANIFEST = REPO_ROOT / "work" / "ychjl" / "extract_manifest.json"


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def count_cjk_chars(text: str) -> int:
    return sum(1 for ch in text if 0x4E00 <= ord(ch) <= 0x9FFF or 0x3400 <= ord(ch) <= 0x4DBF)


def _to_gametrans_rows(rows: List[Dict]) -> List[Dict]:
    out = []
    for r in rows:
        note_parts = [f"file={r['file']}", f"cat={r['category']}"]
        if r.get("max_bytes", 0) > 0:
            note_parts.append(f"max_bytes={r['max_bytes']}")
        if r.get("speaker"):
            note_parts.append(f"speaker={r['speaker']}")
        if r.get("va_hex"):
            note_parts.append(f"va={r['va_hex']}")
        if r.get("notes"):
            note_parts.append(r["notes"])
        item: Dict = {
            "id": r["id"],
            "source": r["source"],
            "notes": " | ".join(note_parts),
        }
        if r.get("speaker"):
            item["speaker"] = r["speaker"]
        if r.get("max_width_px", 0) > 0:
            item["max_px"] = r["max_width_px"]
        if r.get("max_lines", 0) > 0:
            item["max_lines"] = r["max_lines"]
        elif "\n" in r.get("source", ""):
            item["max_lines"] = max(6, r["source"].count("\n") + 2)
        out.append(item)
    return out


def cmd_extract(game_dir: Path, out_dir: Path) -> Dict:
    """Extract full ychjl text corpus (loose + packed .MSG, Namelist.lis, .ENC, RPG.exe) into out_dir."""
    out_dir.mkdir(parents=True, exist_ok=True)
    msg_dir = out_dir / "msg"
    dat_msg_dir = out_dir / "dat_msg"
    lis_dir = out_dir / "lis"
    enc_dir = out_dir / "enc"
    exe_dir = out_dir / "exe"
    scenes_dir = out_dir / "scenes"
    for d in (
        msg_dir,
        dat_msg_dir,
        lis_dir,
        enc_dir,
        exe_dir,
        scenes_dir / "msg",
        scenes_dir / "dat_msg",
        scenes_dir / "lis",
        scenes_dir / "enc",
        scenes_dir / "exe",
    ):
        d.mkdir(parents=True, exist_ok=True)

    corpus_rows: List[Dict] = []
    file_hashes: Dict[str, str] = {}

    # 1. Loose Namelist.lis (supersedes SYS.Dat::NAMELIST.LIS in V2.0)
    namelist_map: Dict[int, str] = {}
    lis_entries_count = 0
    lis_cjk_chars = 0
    loose_nl = game_dir / "multimedia" / "Sys" / "Namelist.lis"
    if loose_nl.exists():
        rel = loose_nl.relative_to(game_dir).as_posix()
        raw = loose_nl.read_bytes()
        h = sha256_bytes(raw)
        file_hashes[rel] = h
        lis = parse_lis_bytes(raw)
        lis_rows = []
        for e in lis.entries:
            stripped = e.text.strip()
            if not stripped:
                continue
            namelist_map[e.index] = stripped
            uid = f"lis::{rel}::{e.key}"
            cjk = count_cjk_chars(stripped)
            lis_entries_count += 1
            lis_cjk_chars += cjk
            row = {
                "id": uid,
                "category": "lis_speaker_names",
                "file": rel,
                "key": e.key,
                "index": e.index,
                "source": stripped,
                "target": "",
                "cjk_chars": cjk,
                "max_width_px": 144,
                "max_lines": 1,
                "max_bytes": 0,
            }
            lis_rows.append(row)
            corpus_rows.append(row)
        safe_name = rel.replace("/", "__") + ".json"
        (lis_dir / safe_name).write_text(
            json.dumps({"file": rel, "sha256": h, "entries": lis_rows}, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        (scenes_dir / "lis" / safe_name).write_text(
            json.dumps(_to_gametrans_rows(lis_rows), ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    # 2. Authoritative V2.0 .MSG sources (317 loose + 3 DAT-only; skips 123 shadowed DAT copies)
    live_msgs = discover_live_msg_sources(game_dir)
    loose_msg_files = 0
    dat_msg_files = 0
    msg_entries_count = 0
    dat_msg_entries = 0
    msg_empty_slots = 0
    msg_cjk_chars = 0
    dat_msg_cjk = 0
    msg_with_speaker = 0

    for src in live_msgs:
        raw = src.msg_bytes
        h = sha256_bytes(raw)
        file_hashes[src.rel_id] = h
        arch = parse_msg_bytes(raw)
        speakers = parse_eve_speakers(src.eve_bytes) if src.eve_bytes else {}
        is_dat = src.source_kind == "dat"
        if is_dat:
            dat_msg_files += 1
            cat = "dat_msg_dialogue"
            uid_prefix = "dat_msg"
            target_dir = dat_msg_dir
            scene_sub = scenes_dir / "dat_msg"
            safe_name = src.rel_id.replace("/", "__").replace("::", "___") + ".json"
        else:
            loose_msg_files += 1
            cat = "msg_dialogue"
            uid_prefix = "msg"
            target_dir = msg_dir
            scene_sub = scenes_dir / "msg"
            safe_name = src.rel_id.replace("/", "__") + ".json"

        entries_json = []
        for g in arch.groups:
            for e in g.entries:
                if not e.has_terminator:
                    msg_empty_slots += 1
                    continue
                if not e.text.strip():
                    continue
                uid = f"{uid_prefix}::{src.rel_id}::{e.key}"
                cjk = count_cjk_chars(e.text)
                spk_id = speakers.get((e.group_index, e.line_index))
                speaker = namelist_map.get(spk_id, "") if spk_id else ""
                if speaker:
                    msg_with_speaker += 1
                if is_dat:
                    dat_msg_entries += 1
                    dat_msg_cjk += cjk
                else:
                    msg_entries_count += 1
                    msg_cjk_chars += cjk
                row: Dict = {
                    "id": uid,
                    "category": cat,
                    "file": src.rel_id,
                    "key": e.key,
                    "group": e.group_index,
                    "line": e.line_index,
                    "source": e.text,
                    "target": "",
                    "cjk_chars": cjk,
                    "max_width_px": 576,
                    "max_lines": 0,
                    "max_bytes": 0,
                    "has_terminator": e.has_terminator,
                }
                if speaker:
                    row["speaker"] = speaker
                    row["speaker_id"] = spk_id
                entries_json.append(row)
                corpus_rows.append(row)

        (target_dir / safe_name).write_text(
            json.dumps(
                {"file": src.rel_id, "sha256": h, "num_groups": len(arch.groups), "entries": entries_json},
                ensure_ascii=False,
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )
        (scene_sub / safe_name).write_text(
            json.dumps(_to_gametrans_rows(entries_json), ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    dat_files = discover_vfs_dat_files(game_dir)

    # 3. Structured text-bearing .ENC files (only user_facing schemas enter corpus/scenes)
    enc_files = discover_enc_files(game_dir, only_text_schemas=True)
    enc_entries_count = 0
    enc_cjk_chars = 0
    enc_breakdown: Dict[str, int] = {}
    enc_non_user_facing: Dict[str, int] = {}

    for ep, schema in enc_files:
        if schema is None:
            continue
        rel = ep.relative_to(game_dir).as_posix()
        raw = ep.read_bytes()
        h = sha256_bytes(raw)
        file_hashes[rel] = h
        entries = extract_enc_bytes(raw, schema)
        file_rows = []
        for e in entries:
            if not e.text.strip():
                continue
            uid = f"enc::{rel}::{e.key}"
            cjk = count_cjk_chars(e.text)
            row = {
                "id": uid,
                "category": f"enc_{schema.schema_id}",
                "file": rel,
                "schema": schema.schema_id,
                "user_facing": schema.user_facing,
                "key": e.key,
                "record_index": e.record_index,
                "field": e.field_name,
                "source": e.text,
                "target": "",
                "cjk_chars": cjk,
                "max_bytes": e.max_bytes,
                "slot_bytes": e.slot_bytes,
                "max_lines": e.max_lines,
                "max_width_px": e.max_width_px,
            }
            file_rows.append(row)
            if schema.user_facing:
                enc_entries_count += 1
                enc_cjk_chars += cjk
                corpus_rows.append(row)

        if schema.user_facing:
            enc_breakdown[schema.schema_id] = len(file_rows)
            (scenes_dir / "enc" / f"{schema.schema_id}.json").write_text(
                json.dumps(_to_gametrans_rows(file_rows), ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
        else:
            enc_non_user_facing[schema.schema_id] = len(file_rows)
        (enc_dir / f"{schema.schema_id}.json").write_text(
            json.dumps(
                {
                    "file": rel,
                    "schema": schema.schema_id,
                    "sha256": h,
                    "stride": schema.stride,
                    "user_facing": schema.user_facing,
                    "entries": file_rows,
                },
                ensure_ascii=False,
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )

    # 5. Verified user-facing exe/RPG.exe strings
    exe_path = game_dir / "exe" / "RPG.exe"
    exe_records = verify_and_extract_exe_strings(exe_path)
    exe_sha = sha256_bytes(exe_path.read_bytes())
    file_hashes["exe/RPG.exe"] = exe_sha
    exe_cjk_chars = 0
    exe_rows = []

    for rec in exe_records:
        cjk = count_cjk_chars(rec["original_zh"])
        exe_cjk_chars += cjk
        row = {
            "id": f"exe::exe/RPG.exe::{rec['entry_id']}",
            "category": f"exe_{rec['category']}",
            "file": "exe/RPG.exe",
            "key": rec["entry_id"],
            "va_hex": rec["va_hex"],
            "text_xrefs_hex": rec["text_xrefs_hex"],
            "data_ptr_slots_hex": rec["data_ptr_slots_hex"],
            "source": rec["original_zh"],
            "target": "",
            "cjk_chars": cjk,
            "max_width_px": rec["max_width_px"],
            "max_lines": 0,
            "max_bytes": 0,
            "notes": rec["notes"],
        }
        exe_rows.append(row)
        corpus_rows.append(row)

    (exe_dir / "RPG_strings.json").write_text(
        json.dumps(
            {
                "file": "exe/RPG.exe",
                "sha256": exe_sha,
                "injection_mode": "runtime_ram_patch_via_ddraw_dll",
                "entries": exe_rows,
                "excluded_internal": [
                    {"va_hex": f"0x{va:08X}", "reason": reason, "original_zh": txt}
                    for va, reason, txt in EXCLUDED_EXE_STRINGS
                ],
            },
            ensure_ascii=False,
            indent=2,
        )
        + "\n",
        encoding="utf-8",
    )
    (scenes_dir / "exe" / "RPG_strings.json").write_text(
        json.dumps(_to_gametrans_rows(exe_rows), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    with (out_dir / "corpus.jsonl").open("w", encoding="utf-8") as fp:
        for row in corpus_rows:
            fp.write(json.dumps(row, ensure_ascii=False) + "\n")

    manifest = {
        "game": "ychjl",
        "title_zh": "天地劫序傳：幽城幻劍錄",
        "encoding": "cp950",
        "totals": {
            "loose_msg_files": loose_msg_files,
            "dat_msg_unique_files": dat_msg_files,
            "vfs_dat_files": len(dat_files),
            "enc_user_facing_files": len(enc_breakdown),
            "exe_files": 1,
            "translatable_entries": len(corpus_rows),
            "loose_msg_entries": msg_entries_count,
            "dat_msg_entries": dat_msg_entries,
            "msg_with_speaker": msg_with_speaker,
            "msg_empty_slots_preserved": msg_empty_slots,
            "lis_entries": lis_entries_count,
            "enc_entries": enc_entries_count,
            "exe_entries": len(exe_rows),
            "total_cjk_chars": msg_cjk_chars + dat_msg_cjk + lis_cjk_chars + enc_cjk_chars + exe_cjk_chars,
            "loose_msg_cjk_chars": msg_cjk_chars,
            "dat_msg_cjk_chars": dat_msg_cjk,
            "lis_cjk_chars": lis_cjk_chars,
            "enc_cjk_chars": enc_cjk_chars,
            "exe_cjk_chars": exe_cjk_chars,
        },
        "enc_breakdown": dict(sorted(enc_breakdown.items())),
        "enc_non_user_facing_skipped": dict(sorted(enc_non_user_facing.items())),
        "sha256": file_hashes,
    }
    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def cmd_verify_roundtrip(game_dir: Path) -> Tuple[Dict[str, int], List[str]]:
    """Verify 100% SHA-256 byte-identical round-trip across .MSG, .LIS, VFS .DAT, and .ENC files."""
    failures: List[str] = []

    loose_msgs = discover_msg_files(game_dir)
    for p in loose_msgs:
        raw = p.read_bytes()
        if sha256_bytes(pack_msg_bytes(parse_msg_bytes(raw))) != sha256_bytes(raw):
            failures.append(f"MSG mismatch: {p.relative_to(game_dir).as_posix()}")

    lis_checked = 0
    loose_nl = game_dir / "multimedia" / "Sys" / "Namelist.lis"
    if loose_nl.exists():
        lis_checked += 1
        raw = loose_nl.read_bytes()
        if sha256_bytes(pack_lis_bytes(parse_lis_bytes(raw))) != sha256_bytes(raw):
            failures.append("LIS mismatch: multimedia/Sys/Namelist.lis")

    vfs_dats = discover_vfs_dat_files(game_dir)
    packed_msgs = 0
    for dp in vfs_dats:
        rel_dat = dp.relative_to(game_dir).as_posix()
        raw = dp.read_bytes()
        arch_dat = parse_dat_bytes(raw)
        if sha256_bytes(pack_dat_bytes(arch_dat)) != sha256_bytes(raw):
            failures.append(f"DAT VFS mismatch: {rel_dat}")
            continue
        for item in arch_dat.iter_files():
            low = item.name.lower()
            if low.endswith(".msg"):
                packed_msgs += 1
                if sha256_bytes(pack_msg_bytes(parse_msg_bytes(item.payload))) != sha256_bytes(item.payload):
                    failures.append(f"Packed MSG mismatch: {rel_dat}::{item.rel_path}")
            elif low == "namelist.lis":
                lis_checked += 1
                if sha256_bytes(pack_lis_bytes(parse_lis_bytes(item.payload))) != sha256_bytes(item.payload):
                    failures.append(f"Packed LIS mismatch: {rel_dat}::{item.rel_path}")

    enc_files = discover_enc_files(game_dir)
    enc_schema_count = 0
    for ep, schema in enc_files:
        rel_enc = ep.relative_to(game_dir).as_posix()
        raw = ep.read_bytes()
        if sha256_bytes(encode_enc_bytes(decode_enc_bytes(raw))) != sha256_bytes(raw):
            failures.append(f"ENC XOR mismatch: {rel_enc}")
        if schema is not None:
            enc_schema_count += 1
            entries = extract_enc_bytes(raw, schema)
            replacements = {e.key: e.text for e in entries}
            if sha256_bytes(repack_enc_bytes(raw, schema, replacements)) != sha256_bytes(raw):
                failures.append(f"ENC schema mismatch: {rel_enc}")

    counts = {
        "loose_msg": len(loose_msgs),
        "packed_msg": packed_msgs,
        "lis": lis_checked,
        "vfs_dat": len(vfs_dats),
        "enc_raw": len(enc_files),
        "enc_schema": enc_schema_count,
    }
    return counts, failures


def _load_rows(path: Path) -> List[Dict]:
    text = path.read_text(encoding="utf-8")
    if path.suffix.lower() == ".jsonl":
        return [json.loads(line) for line in text.splitlines() if line.strip()]
    payload = json.loads(text)
    return payload["entries"] if isinstance(payload, dict) and "entries" in payload else payload


def _load_widths(widths_path: Optional[Path]) -> Optional[Dict[str, int]]:
    if widths_path is None:
        return None
    if not widths_path.exists():
        raise FileNotFoundError(f"Font widths file not found: {widths_path}")
    return json.loads(widths_path.read_text(encoding="utf-8")).get("widths")


def _resolve_row_target(row: Dict) -> Tuple[str, str]:
    rel = row.get("file")
    key = row.get("key")
    if (not rel or not key) and isinstance(row.get("id"), str) and row["id"].count("::") >= 2:
        _, rest = row["id"].split("::", 1)
        id_file, id_key = rest.rsplit("::", 1)
        rel = rel or id_file
        key = key or id_key
    if not rel or not key:
        raise ValueError(f"Translation row missing 'file'/'key' (or 'kind::file::key' id): {row!r}")
    return str(rel).replace("\\", "/"), str(key)


def cmd_merge_export(export_path: Path, corpus_path: Path, out_path: Path) -> Dict:
    """Join a gametrans export ({scene_id: {line_id: text}}) onto corpus rows as 'target' (JSONL for validate/repack)."""
    by_id = {r["id"]: r for r in _load_rows(corpus_path)}
    export = json.loads(export_path.read_text(encoding="utf-8"))
    merged: List[Dict] = []
    unknown: List[str] = []
    seen: set[str] = set()
    duplicates: List[str] = []
    for lines in export.values():
        for line_id, text in lines.items():
            if line_id in seen:
                duplicates.append(line_id)
                continue
            seen.add(line_id)
            row = by_id.get(line_id)
            if row is None:
                unknown.append(line_id)
                continue
            merged.append({**row, "target": text})
    if duplicates:
        raise ValueError(f"{len(duplicates)} duplicate exported line_ids across scenes, e.g. {duplicates[:3]}")
    if unknown:
        raise ValueError(f"{len(unknown)} exported line_ids missing from corpus, e.g. {unknown[:3]}")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path: Optional[Path] = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w",
            encoding="utf-8",
            dir=out_path.parent,
            prefix=f".{out_path.name}.",
            suffix=".tmp",
            delete=False,
        ) as fp:
            tmp_path = Path(fp.name)
            for row in merged:
                fp.write(json.dumps(row, ensure_ascii=False) + "\n")
        tmp_path.replace(out_path)
    except BaseException:
        if tmp_path is not None:
            tmp_path.unlink(missing_ok=True)
        raise
    return {"scenes": len(export), "rows": len(merged), "out": str(out_path)}


def cmd_validate(corpus_path: Path, widths_path: Optional[Path] = None, field: str = "target") -> List[Dict]:
    """Validate translated (or source) corpus entries against physical pixel/line/byte budgets."""
    widths = _load_widths(widths_path)
    issues_out: List[Dict] = []

    for row in _load_rows(corpus_path):
        txt = row.get(field, "")
        if not txt:
            continue
        is_msg = row["id"].startswith("msg::") or row["id"].startswith("dat_msg::") or row["id"].startswith("lis::")
        issues = validate_entry_budget(
            row["id"],
            txt,
            max_width_px=row.get("max_width_px", 0),
            max_lines=row.get("max_lines", 0),
            max_bytes=row.get("max_bytes", 0),
            is_msg=is_msg,
            widths=widths,
        )
        for iss in issues:
            issues_out.append({"id": iss.entry_id, "kind": iss.kind, "message": iss.message})
    return issues_out


def cmd_repack(
    game_dir: Path,
    translations_path: Path,
    out_dir: Path,
    auto_wrap: bool = True,
    widths_path: Optional[Path] = None,
) -> Dict:
    """Repack localized .MSG/.LIS/.ENC/.DAT assets and RPG.exe string table into out_dir (non-destructive)."""
    game_root = game_dir.resolve()
    out_root = out_dir.resolve()
    if out_root == game_root:
        raise ValueError("out_dir must differ from game_dir (repack is strictly non-destructive)")
    if out_root.is_relative_to(game_root):
        top_part = out_root.relative_to(game_root).parts[0].upper()
        if top_part in {"EXE", "MULTIMEDIA"}:
            raise ValueError(f"Refusing to write into original game asset folder: {out_root}")

    widths = _load_widths(widths_path)
    rows = _load_rows(translations_path)
    exe_catalog = {e.entry_id: e for e in USER_FACING_EXE_STRINGS}

    by_file: Dict[str, List[Tuple[str, Dict]]] = {}
    for row in rows:
        if row.get("target"):
            rel, key = _resolve_row_target(row)
            by_file.setdefault(rel, []).append((key, row))

    written_msg = 0
    written_lis = 0
    written_enc = 0
    written_dat = 0
    exe_runtime_overrides: List[Dict] = []

    dat_virtual_overrides: Dict[str, Dict[str, List[Tuple[str, Dict]]]] = {}

    for rel, file_rows in sorted(by_file.items()):
        if rel.lower() == "exe/rpg.exe":
            seen_exe: set[str] = set()
            for key, r in file_rows:
                if key in seen_exe:
                    raise ValueError(f"Duplicate RPG.exe override key: {key!r}")
                seen_exe.add(key)
                cat = exe_catalog.get(key)
                if cat is None and "va_hex" not in r:
                    raise ValueError(f"Unknown RPG.exe entry key: {key!r}")
                exe_runtime_overrides.append(
                    {
                        "entry_id": key,
                        "va_hex": r.get("va_hex") or f"0x{cat.va:08X}",
                        "text_xrefs_hex": r.get(
                            "text_xrefs_hex",
                            [f"0x{x:08X}" for x in cat.text_xrefs] if cat else [],
                        ),
                        "data_ptr_slots_hex": r.get(
                            "data_ptr_slots_hex",
                            [f"0x{x:08X}" for x in cat.data_ptr_slots] if cat else [],
                        ),
                        "target": r["target"],
                    }
                )
            continue

        if "::" in rel:
            dat_rel, inner_rel = rel.split("::", 1)
            dat_virtual_overrides.setdefault(dat_rel, {})[inner_rel] = file_rows
            continue

        src_path = (game_root / rel).resolve()
        dst_path = (out_root / rel).resolve()
        if not src_path.is_relative_to(game_root) or not dst_path.is_relative_to(out_root):
            raise ValueError(f"Unsafe relative path in translations: {rel!r}")
        if dst_path == src_path:
            raise ValueError(f"Refusing to overwrite original game asset: {dst_path}")

        upper = rel.upper()
        if upper.endswith(".MSG"):
            arch = parse_msg_bytes(src_path.read_bytes())
            overrides: Dict[str, str] = {}
            for key, r in file_rows:
                if key in overrides:
                    raise ValueError(f"Duplicate .MSG override key {key!r} in {rel}")
                txt = r["target"]
                max_w = r.get("max_width_px", 440)
                if auto_wrap and max_w > 0:
                    txt = wrap_english_msg(txt, max_width_px=max_w, widths=widths)
                overrides[key] = txt
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_bytes(pack_msg_bytes(arch, overrides=overrides))
            written_msg += 1
        elif upper.endswith(".LIS"):
            lis = parse_lis_bytes(src_path.read_bytes())
            overrides = {}
            for key, r in file_rows:
                if key in overrides:
                    raise ValueError(f"Duplicate .LIS override key {key!r} in {rel}")
                overrides[key] = r["target"]
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_bytes(pack_lis_bytes(lis, overrides=overrides))
            written_lis += 1
        elif upper.endswith(".ENC"):
            schema = identify_enc_schema(rel)
            if schema is None:
                raise ValueError(f"Unsupported .ENC schema for {rel}")
            field_specs = {f.name: f for f in schema.fields}
            replacements: Dict[str, str] = {}
            for key, r in file_rows:
                if key in replacements:
                    raise ValueError(f"Duplicate .ENC override key {key!r} in {rel}")
                txt = r["target"]
                field_name = key.split("_", 1)[1] if "_" in key else ""
                spec = field_specs.get(field_name)
                max_b = r.get("max_bytes", spec.max_bytes if spec else 0)
                max_w = r.get("max_width_px", spec.max_width_px if spec else 0)
                max_l = r.get("max_lines", spec.max_lines if spec else 0)
                entry_id = r.get("id") or f"enc::{rel}::{key}"
                budget_issues = validate_entry_budget(
                    entry_id,
                    txt,
                    max_width_px=max_w,
                    max_lines=max_l,
                    max_bytes=max_b,
                    is_msg=False,
                    widths=widths,
                )
                if budget_issues:
                    detail = "; ".join(f"[{iss.kind}] {iss.message}" for iss in budget_issues)
                    raise ValueError(f"Budget overflow in {entry_id}: {detail}")
                replacements[key] = txt
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_bytes(repack_enc_bytes(src_path.read_bytes(), schema, replacements))
            written_enc += 1
        else:
            raise ValueError(f"Unsupported repack target file: {rel}")

    for dat_rel, inner_map in sorted(dat_virtual_overrides.items()):
        src_dat = (game_root / dat_rel).resolve()
        dst_dat = (out_root / dat_rel).resolve()
        if not src_dat.is_relative_to(game_root) or not dst_dat.is_relative_to(out_root):
            raise ValueError(f"Unsafe relative .DAT path: {dat_rel!r}")
        arch_dat = parse_dat_bytes(src_dat.read_bytes())
        blob_overrides: Dict[str, bytes] = {}
        for inner_rel, file_rows in inner_map.items():
            entry = arch_dat.get_file(inner_rel)
            if entry is None:
                raise ValueError(f"Embedded entry {inner_rel!r} not found in {dat_rel}")
            if inner_rel.lower().endswith(".msg"):
                msg_arch = parse_msg_bytes(entry.payload)
                ov: Dict[str, str] = {}
                for key, r in file_rows:
                    txt = r["target"]
                    max_w = r.get("max_width_px", 440)
                    if auto_wrap and max_w > 0:
                        txt = wrap_english_msg(txt, max_width_px=max_w, widths=widths)
                    ov[key] = txt
                blob_overrides[entry.rel_path] = pack_msg_bytes(msg_arch, overrides=ov)
            elif inner_rel.lower().endswith(".lis"):
                lis_arch = parse_lis_bytes(entry.payload)
                ov = {key: r["target"] for key, r in file_rows}
                blob_overrides[entry.rel_path] = pack_lis_bytes(lis_arch, overrides=ov)
            else:
                raise ValueError(f"Unsupported embedded DAT entry type: {dat_rel}::{inner_rel}")
        dst_dat.parent.mkdir(parents=True, exist_ok=True)
        dst_dat.write_bytes(pack_dat_bytes(arch_dat, overrides=blob_overrides))
        written_dat += 1

    if exe_runtime_overrides:
        rt_path = out_root / "ychjl_exe_strings.json"
        rt_path.parent.mkdir(parents=True, exist_ok=True)
        rt_path.write_text(
            json.dumps({"exe": "RPG.exe", "overrides": exe_runtime_overrides}, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    return {
        "written_msg": written_msg,
        "written_lis": written_lis,
        "written_enc": written_enc,
        "written_dat": written_dat,
        "exe_runtime_overrides": len(exe_runtime_overrides),
    }


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(prog="ychjl-cli", description="ychjl deterministic extraction & l10n pipeline")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ed = sub.add_parser("extract-discs", help="Extract CD1..CD3 Wise installer + CD4 PlayDisk into work/ychjl/game")
    p_ed.add_argument("--isos-dir", type=Path, default=DEFAULT_ISOS_DIR)
    p_ed.add_argument("--out-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_ed.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    p_ed.add_argument("--force", action="store_true")

    p_rt = sub.add_parser("verify-roundtrip", help="Verify 100% SHA-256 round-trip across .MSG, .LIS, VFS .DAT, and .ENC")
    p_rt.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)

    p_font = sub.add_parser("export-font", help="Inspect multimedia/Font/font24.fnt and export font_atlas.png + font_widths.json")
    p_font.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_font.add_argument("--out-dir", type=Path, required=True)

    p_ext = sub.add_parser("extract", help="Extract full ychjl text corpus to JSON/JSONL")
    p_ext.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_ext.add_argument("--out-dir", type=Path, required=True)

    p_val = sub.add_parser("validate", help="Validate corpus line widths, line counts, and byte budgets")
    p_val.add_argument("--corpus", type=Path, required=True)
    p_val.add_argument("--widths", type=Path, default=None)
    p_val.add_argument("--field", default="target", choices=["source", "target"])

    p_me = sub.add_parser("merge-export", help="Join gametrans export_translation_pack JSON onto corpus rows (target)")
    p_me.add_argument("--export", type=Path, required=True)
    p_me.add_argument("--corpus", type=Path, default=REPO_ROOT / "traducao" / "ychjl" / "extracted" / "corpus.jsonl")
    p_me.add_argument("--out", type=Path, required=True)

    p_rep = sub.add_parser("repack", help="Repack localized .MSG/.LIS/.ENC/.DAT + runtime .EXE strings into staging dir")
    p_rep.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_rep.add_argument("--translations", type=Path, required=True)
    p_rep.add_argument("--out-dir", type=Path, required=True)
    p_rep.add_argument("--widths", type=Path, default=None)
    p_rep.add_argument("--no-wrap", action="store_true")

    args = parser.parse_args(argv)

    if args.cmd == "extract-discs":
        summary = extract_all_discs(
            args.isos_dir,
            args.out_dir,
            manifest_out=args.manifest,
            verify_existing=not args.force,
        )
        print(json.dumps(summary, ensure_ascii=False, indent=2))
        return 0

    if args.cmd == "verify-roundtrip":
        counts, failures = cmd_verify_roundtrip(args.game_dir)
        print(json.dumps({"counts": counts, "failures_count": len(failures)}, indent=2))
        for f in failures[:25]:
            print(f"  FAIL: {f}", file=sys.stderr)
        return 1 if failures else 0

    if args.cmd == "export-font":
        font_path = args.game_dir / "multimedia" / "Font" / "font24.fnt"
        payload = export_font_assets(
            font_path,
            args.out_dir / "font_atlas.png",
            args.out_dir / "font_widths.json",
        )
        print(
            json.dumps(
                {
                    "glyph_count": payload["glyph_count"],
                    "empty_printable_ascii": payload["empty_printable_ascii"],
                    "overflow_halfwidth_count": len(payload["overflow_halfwidth_chars"]),
                    "atlas": str(args.out_dir / "font_atlas.png"),
                    "widths": str(args.out_dir / "font_widths.json"),
                },
                indent=2,
            )
        )
        return 0

    if args.cmd == "extract":
        manifest = cmd_extract(args.game_dir, args.out_dir)
        print(json.dumps(manifest["totals"], ensure_ascii=False, indent=2))
        return 0

    if args.cmd == "validate":
        issues = cmd_validate(args.corpus, args.widths, field=args.field)
        print(f"Validation issues ({args.field}): {len(issues)}")
        for iss in issues[:25]:
            print(f"  [{iss['kind']}] {iss['id']}: {iss['message']}")
        return 1 if issues else 0

    if args.cmd == "merge-export":
        print(json.dumps(cmd_merge_export(args.export, args.corpus, args.out), indent=2))
        return 0

    if args.cmd == "repack":
        summary = cmd_repack(
            args.game_dir,
            args.translations,
            args.out_dir,
            auto_wrap=not args.no_wrap,
            widths_path=args.widths,
        )
        print(json.dumps(summary, indent=2))
        return 0

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
