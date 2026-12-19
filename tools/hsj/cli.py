"""CLI for the deterministic hsj extraction, codec, font, and corpus pipeline.

Usage:
  python -m tools.hsj.cli extract-discs    [--isos-dir ...] [--out-dir ...] [--manifest ...]
  python -m tools.hsj.cli verify-roundtrip --game-dir work/hsj/game
  python -m tools.hsj.cli export-font      --game-dir work/hsj/game --out-dir traducao/hsj
  python -m tools.hsj.cli extract          --game-dir work/hsj/game --out-dir traducao/hsj/extracted
  python -m tools.hsj.cli merge-export     [--export work/hsj/exports/hsj_en.json] [--corpus traducao/hsj/extracted/corpus.jsonl] [--out traducao/hsj/extracted/translations_en.jsonl]
  python -m tools.hsj.cli validate         [--corpus traducao/hsj/extracted/translations_en.jsonl] [--widths traducao/hsj/font_widths.json]
  python -m tools.hsj.cli repack           [--game-dir work/hsj/game] [--translations traducao/hsj/extracted/translations_en.jsonl] [--out-dir work/hsj/game/en]
  python -m tools.hsj.cli inspect-exe      --game-dir work/hsj/game
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from .dat_codec import discover_vfs_dat_files, pack_dat_bytes, parse_dat_bytes
from .enc_codec import (
    SYNCED_PAIR_STEMS,
    decode_enc_bytes,
    discover_enc_files,
    encode_enc_bytes,
    extract_enc_bytes,
    find_paired_dat_path,
    identify_enc_schema,
    repack_enc_and_dat_bytes,
)
from .exe_strings import (
    EXCLUDED_EXE_STRINGS,
    USER_FACING_EXE_STRINGS,
    ensure_sforce_backup,
    inspect_rpg_exe,
    verify_and_extract_exe_strings,
)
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
    / "Tiandi Jie Gaiden Huan Shen Jie (天地劫外傳：寰神結, 2002)"
)
DEFAULT_GAME_DIR = REPO_ROOT / "work" / "hsj" / "game"
DEFAULT_MANIFEST = REPO_ROOT / "work" / "hsj" / "extract_manifest.json"
DEFAULT_TRADUCAO_DIR = REPO_ROOT / "traducao" / "hsj"
DEFAULT_CORPUS = DEFAULT_TRADUCAO_DIR / "extracted" / "corpus.jsonl"
DEFAULT_EXPORT = REPO_ROOT / "work" / "hsj" / "exports" / "hsj_en.json"
DEFAULT_TRANSLATIONS = DEFAULT_TRADUCAO_DIR / "extracted" / "translations_en.jsonl"
DEFAULT_WIDTHS = DEFAULT_TRADUCAO_DIR / "font_widths.json"
DEFAULT_REPACK_OUT = DEFAULT_GAME_DIR / "en"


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
    """Extract full hsj v1.06E text corpus (.MSG, Sys.DAT::NAMELIST.LIS/PROMPT.LST, .ENC, Rpg.exe) into out_dir."""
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

    # 1. Sys.DAT::NAMELIST.LIS (speaker names) & Sys.DAT::PROMPT.LST (quest prompts)
    namelist_map: Dict[int, str] = {}
    lis_entries_count = 0
    lis_cjk_chars = 0
    prompt_entries_count = 0
    prompt_cjk_chars = 0

    sys_dat_path = game_dir / "Multimedia" / "Sys" / "Sys.DAT"
    if sys_dat_path.exists():
        sys_arch = parse_dat_bytes(sys_dat_path.read_bytes())
        sys_rel = sys_dat_path.relative_to(game_dir).as_posix()
        for member_name, cat, max_w, is_namelist in (
            ("NAMELIST.LIS", "lis_speaker_names", 140, True),
            ("PROMPT.LST", "lis_quest_prompts", 480, False),
        ):
            entry = sys_arch.get_file(member_name)
            if entry is None:
                continue
            rel_id = f"{sys_rel}::{entry.rel_path}"
            h = sha256_bytes(entry.payload)
            file_hashes[rel_id] = h
            lis = parse_lis_bytes(entry.payload)
            lis_rows = []
            for e in lis.entries:
                stripped = e.text.strip()
                if not stripped:
                    continue
                if is_namelist:
                    namelist_map[e.index] = stripped
                uid = f"lis::{rel_id}::{e.key}"
                cjk = count_cjk_chars(stripped)
                if is_namelist:
                    lis_entries_count += 1
                    lis_cjk_chars += cjk
                else:
                    prompt_entries_count += 1
                    prompt_cjk_chars += cjk
                row = {
                    "id": uid,
                    "category": cat,
                    "file": rel_id,
                    "key": e.key,
                    "index": e.index,
                    "source": stripped,
                    "target": "",
                    "cjk_chars": cjk,
                    "max_width_px": max_w,
                    "max_lines": 1,
                    "max_bytes": 0,
                }
                lis_rows.append(row)
                corpus_rows.append(row)
            safe_name = rel_id.replace("/", "__").replace("::", "___") + ".json"
            (lis_dir / safe_name).write_text(
                json.dumps({"file": rel_id, "sha256": h, "entries": lis_rows}, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            if lis_rows:
                (scenes_dir / "lis" / safe_name).write_text(
                    json.dumps(_to_gametrans_rows(lis_rows), ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8",
                )

    # 2. Authoritative v1.06E .MSG sources (225 loose Mp*.msg; excludes 225 shadowed Dat.dat copies + 2 dev tests)
    live_msgs = discover_live_msg_sources(game_dir, include_dev_tests=False)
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
                    "max_width_px": 500,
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
        if entries_json:
            (scene_sub / safe_name).write_text(
                json.dumps(_to_gametrans_rows(entries_json), ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )

    dat_files = discover_vfs_dat_files(game_dir)

    # 3. Structured text-bearing .ENC/.DAT tables (only user_facing schemas enter corpus/scenes)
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
            clean_src = e.text.rstrip("\r\n")
            if not clean_src.strip():
                continue
            uid = f"enc::{rel}::{e.key}"
            cjk = count_cjk_chars(clean_src)
            row = {
                "id": uid,
                "category": f"enc_{schema.schema_id}",
                "file": rel,
                "schema": schema.schema_id,
                "user_facing": schema.user_facing,
                "key": e.key,
                "record_index": e.record_index,
                "field": e.field_name,
                "source": clean_src,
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
            if file_rows:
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

    # 4. Exe/Rpg.exe static inspection (+ string extraction once unpacked in Phase 2)
    exe_path = game_dir / "Exe" / "Rpg.exe"
    exe_clean_path = game_dir / "Exe" / "Rpg_clean.exe"
    target_exe = exe_clean_path if exe_clean_path.exists() else exe_path
    exe_info = inspect_rpg_exe(target_exe)
    exe_records = verify_and_extract_exe_strings(target_exe)
    file_hashes[target_exe.relative_to(game_dir).as_posix()] = exe_info["sha256"]
    exe_cjk_chars = 0
    exe_rows = []

    for rec in exe_records:
        cjk = count_cjk_chars(rec["original_zh"])
        exe_cjk_chars += cjk
        row = {
            "id": f"exe::Exe/Rpg.exe::{rec['entry_id']}",
            "category": f"exe_{rec['category']}",
            "file": "Exe/Rpg.exe",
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

    (exe_dir / "Rpg_strings.json").write_text(
        json.dumps(
            {
                "file": target_exe.relative_to(game_dir).as_posix(),
                "sha256": exe_info["sha256"],
                "is_starforce_protected": exe_info["is_starforce_protected"],
                "starforce_version": exe_info["starforce_version"],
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
    if exe_rows:
        (scenes_dir / "exe" / "Rpg_strings.json").write_text(
            json.dumps(_to_gametrans_rows(exe_rows), ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    with (out_dir / "corpus.jsonl").open("w", encoding="utf-8") as fp:
        for row in corpus_rows:
            fp.write(json.dumps(row, ensure_ascii=False) + "\n")

    manifest = {
        "game": "hsj",
        "title_zh": "天地劫外傳：寰神結",
        "version": "1.06e",
        "encoding": "cp950",
        "exe_starforce_protected": exe_info["is_starforce_protected"],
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
            "lis_speaker_entries": lis_entries_count,
            "lis_prompt_entries": prompt_entries_count,
            "enc_entries": enc_entries_count,
            "exe_entries": len(exe_rows),
            "total_cjk_chars": (
                msg_cjk_chars + dat_msg_cjk + lis_cjk_chars + prompt_cjk_chars + enc_cjk_chars + exe_cjk_chars
            ),
            "loose_msg_cjk_chars": msg_cjk_chars,
            "dat_msg_cjk_chars": dat_msg_cjk,
            "lis_speaker_cjk_chars": lis_cjk_chars,
            "lis_prompt_cjk_chars": prompt_cjk_chars,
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
    """Verify 100% SHA-256 byte-identical round-trip across .MSG, .LIS/.LST, VFS .DAT, and .ENC/.DAT pairs."""
    failures: List[str] = []

    loose_msgs = discover_msg_files(game_dir)
    for p in loose_msgs:
        raw = p.read_bytes()
        if sha256_bytes(pack_msg_bytes(parse_msg_bytes(raw))) != sha256_bytes(raw):
            failures.append(f"MSG mismatch: {p.relative_to(game_dir).as_posix()}")

    vfs_dats = discover_vfs_dat_files(game_dir)
    packed_msgs = 0
    lis_checked = 0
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
            elif low in {"namelist.lis", "prompt.lst"}:
                lis_checked += 1
                if sha256_bytes(pack_lis_bytes(parse_lis_bytes(item.payload))) != sha256_bytes(item.payload):
                    failures.append(f"Packed LIS/LST mismatch: {rel_dat}::{item.rel_path}")

    enc_files = discover_enc_files(game_dir)
    enc_schema_count = 0
    enc_dat_pairs_synced = 0
    for ep, schema in enc_files:
        rel_enc = ep.relative_to(game_dir).as_posix()
        raw = ep.read_bytes()
        plain = decode_enc_bytes(raw)
        if sha256_bytes(encode_enc_bytes(plain)) != sha256_bytes(raw):
            failures.append(f"ENC XOR mismatch: {rel_enc}")
        dat_pair = find_paired_dat_path(ep)
        if dat_pair is not None and ep.stem.lower() in SYNCED_PAIR_STEMS:
            if sha256_bytes(dat_pair.read_bytes()) != sha256_bytes(plain):
                failures.append(f"ENC<->DAT pair sync mismatch: {rel_enc} vs {dat_pair.name}")
            else:
                enc_dat_pairs_synced += 1
        if schema is not None:
            enc_schema_count += 1
            entries = extract_enc_bytes(raw, schema)
            if schema.user_facing:
                replacements = {e.key: e.text for e in entries}
                re_enc, re_dat = repack_enc_and_dat_bytes(raw, schema, replacements)
                if sha256_bytes(re_enc) != sha256_bytes(raw):
                    failures.append(f"ENC schema mismatch: {rel_enc}")
                if dat_pair is not None and sha256_bytes(re_dat) != sha256_bytes(dat_pair.read_bytes()):
                    failures.append(f"DAT schema mismatch: {dat_pair.relative_to(game_dir).as_posix()}")

    counts = {
        "loose_msg": len(loose_msgs),
        "packed_msg": packed_msgs,
        "lis_and_lst": lis_checked,
        "vfs_dat": len(vfs_dats),
        "enc_raw": len(enc_files),
        "enc_schema": enc_schema_count,
        "enc_dat_pairs_synced": enc_dat_pairs_synced,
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


def _json_loads_strict_keys(raw: str, label: str):
    def _reject_dups(pairs: List[Tuple[str, object]]) -> Dict[str, object]:
        obj: Dict[str, object] = {}
        for k, v in pairs:
            if k in obj:
                raise ValueError(f"Duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    return json.loads(raw, object_pairs_hook=_reject_dups)


def _atomic_write_bytes(dst_path: Path, data: bytes) -> None:
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = dst_path.with_suffix(dst_path.suffix + ".tmp")
    try:
        tmp_path.write_bytes(data)
        tmp_path.replace(dst_path)
    except Exception:
        tmp_path.unlink(missing_ok=True)
        raise


def cmd_merge_export(export_path: Path, corpus_path: Path, out_path: Path) -> Dict:
    """Join a gametrans export ({scene_id: {line_id: text}}) onto corpus rows atomically, rejecting duplicates."""
    by_id: Dict[str, Dict] = {}
    for r in _load_rows(corpus_path):
        rid = r["id"]
        if rid in by_id:
            raise ValueError(f"Duplicate corpus id {rid!r} in {corpus_path}")
        by_id[rid] = r
    export = _json_loads_strict_keys(export_path.read_text(encoding="utf-8"), str(export_path))
    if not isinstance(export, dict):
        raise ValueError(f"Expected JSON object {{scene_id: {{line_id: text}}}} in {export_path}")
    merged: List[Dict] = []
    seen_ids: Dict[str, str] = {}
    duplicates: List[str] = []
    unknown: List[str] = []
    for scene_id, lines in export.items():
        if not isinstance(lines, dict):
            raise ValueError(f"Expected dict of lines for scene {scene_id!r}")
        for line_id, text in lines.items():
            if not isinstance(text, str) or not text.strip():
                raise ValueError(
                    f"Expected non-empty string translation for {line_id!r} in {scene_id!r}, got {text!r}"
                )
            if line_id in seen_ids:
                duplicates.append(f"{line_id} ({seen_ids[line_id]} vs {scene_id})")
                continue
            seen_ids[line_id] = str(scene_id)
            row = by_id.get(line_id)
            if row is None:
                unknown.append(line_id)
                continue
            merged.append({**row, "target": text})
    if duplicates:
        raise ValueError(f"{len(duplicates)} duplicate line_ids across exported scenes, e.g. {duplicates[:3]}")
    if unknown:
        raise ValueError(f"{len(unknown)} exported line_ids missing from corpus, e.g. {unknown[:3]}")
    payload = "".join(json.dumps(row, ensure_ascii=False) + "\n" for row in merged).encode("utf-8")
    _atomic_write_bytes(out_path, payload)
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
    """Repack localized .MSG/.LIS/.LST/.ENC+.DAT/VFS .DAT assets into out_dir (strictly non-destructive)."""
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
    canonical_rel: Dict[str, str] = {}
    for row in rows:
        if row.get("target"):
            rel, key = _resolve_row_target(row)
            rel_low = rel.lower()
            canon = canonical_rel.setdefault(rel_low, rel)
            by_file.setdefault(canon, []).append((key, row))

    written_msg = 0
    written_lis = 0
    written_enc_pairs = 0
    written_dat = 0
    mirrored_dat_msg = 0
    exe_runtime_overrides: List[Dict] = []
    dat_virtual_overrides: Dict[str, Dict[str, List[Tuple[str, Dict]]]] = {}
    dat_mirror_blobs: Dict[str, Dict[str, bytes]] = {}
    dat_canon_outer: Dict[str, str] = {}
    dat_canon_inner: Dict[str, Dict[str, str]] = {}
    sibling_dat_cache: Dict[Path, Optional[Path]] = {}
    pending_writes: List[Tuple[Path, bytes]] = []

    def _find_sibling_dat(parent_dir: Path) -> Optional[Path]:
        if parent_dir not in sibling_dat_cache:
            sibling_dat_cache[parent_dir] = next(
                (c for c in parent_dir.iterdir() if c.is_file() and c.name.lower() == "dat.dat"),
                None,
            )
        return sibling_dat_cache[parent_dir]

    for rel, file_rows in sorted(by_file.items()):
        if rel.lower() == "exe/rpg.exe":
            seen_exe: set[str] = set()
            for key, r in file_rows:
                if key in seen_exe:
                    raise ValueError(f"Duplicate Rpg.exe override key: {key!r}")
                seen_exe.add(key)
                cat = exe_catalog.get(key)
                if cat is None and "va_hex" not in r:
                    raise ValueError(f"Unknown Rpg.exe entry key: {key!r}")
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
            c_dat = dat_canon_outer.setdefault(dat_rel.lower(), dat_rel)
            inner_map_c = dat_canon_inner.setdefault(c_dat, {})
            c_inner = inner_map_c.setdefault(inner_rel.lower(), inner_rel)
            dat_virtual_overrides.setdefault(c_dat, {}).setdefault(c_inner, []).extend(file_rows)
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
                max_w = r.get("max_width_px", 500)
                max_l = r.get("max_lines", 0)
                if auto_wrap and max_w > 0:
                    txt = wrap_english_msg(txt, max_width_px=max_w, widths=widths)
                entry_id = r.get("id") or f"msg::{rel}::{key}"
                budget_issues = validate_entry_budget(
                    entry_id,
                    txt,
                    max_width_px=max_w,
                    max_lines=max_l,
                    max_bytes=r.get("max_bytes", 0),
                    is_msg=True,
                    widths=widths,
                )
                if budget_issues:
                    detail = "; ".join(f"[{iss.kind}] {iss.message}" for iss in budget_issues)
                    raise ValueError(f"Budget overflow in {entry_id}: {detail}")
                overrides[key] = txt
            packed_msg = pack_msg_bytes(arch, overrides=overrides)
            pending_writes.append((dst_path, packed_msg))
            written_msg += 1
            # Mirror loose v1.06E Multimedia/Map/Dat/*.msg into sibling Dat.dat VFS if present (case-insensitive)
            sibling_dat = _find_sibling_dat(src_path.parent)
            if sibling_dat is not None:
                dat_rel = sibling_dat.relative_to(game_root).as_posix()
                c_dat = dat_canon_outer.setdefault(dat_rel.lower(), dat_rel)
                dat_mirror_blobs.setdefault(c_dat, {})[src_path.name.lower()] = packed_msg
        elif upper.endswith((".LIS", ".LST")):
            lis = parse_lis_bytes(src_path.read_bytes())
            overrides = {}
            for key, r in file_rows:
                if key in overrides:
                    raise ValueError(f"Duplicate .LIS/.LST override key {key!r} in {rel}")
                txt = r["target"]
                entry_id = r.get("id") or f"lis::{rel}::{key}"
                budget_issues = validate_entry_budget(
                    entry_id,
                    txt,
                    max_width_px=r.get("max_width_px", 0),
                    max_lines=r.get("max_lines", 0),
                    max_bytes=r.get("max_bytes", 0),
                    is_msg=True,
                    widths=widths,
                )
                if budget_issues:
                    detail = "; ".join(f"[{iss.kind}] {iss.message}" for iss in budget_issues)
                    raise ValueError(f"Budget overflow in {entry_id}: {detail}")
                overrides[key] = txt
            pending_writes.append((dst_path, pack_lis_bytes(lis, overrides=overrides)))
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
            new_enc, new_dat = repack_enc_and_dat_bytes(src_path.read_bytes(), schema, replacements)
            pending_writes.append((dst_path, new_enc))
            # Keep sibling plaintext .DAT 100% synchronized with .ENC (XOR i % 255)
            src_dat_pair = find_paired_dat_path(src_path)
            dat_name = src_dat_pair.name if src_dat_pair is not None else schema.dat_filename
            pending_writes.append((dst_path.parent / dat_name, new_dat))
            written_enc_pairs += 1
        else:
            raise ValueError(f"Unsupported repack target file: {rel}")

    all_dat_rels = sorted(set(dat_virtual_overrides) | set(dat_mirror_blobs))
    for dat_rel in all_dat_rels:
        inner_map = dat_virtual_overrides.get(dat_rel, {})
        mirror_map = dat_mirror_blobs.get(dat_rel, {})
        src_dat = (game_root / dat_rel).resolve()
        dst_dat = (out_root / dat_rel).resolve()
        if not src_dat.is_relative_to(game_root) or not dst_dat.is_relative_to(out_root):
            raise ValueError(f"Unsafe relative .DAT path: {dat_rel!r}")
        if dst_dat == src_dat:
            raise ValueError(f"Refusing to overwrite original game asset: {dst_dat}")
        arch_dat = parse_dat_bytes(src_dat.read_bytes())
        blob_overrides: Dict[str, bytes] = {}
        for member_low, packed_blob in mirror_map.items():
            entry = arch_dat.get_file(member_low)
            if entry is not None:
                blob_overrides[entry.rel_path] = packed_blob
                mirrored_dat_msg += 1
        for inner_rel, file_rows in inner_map.items():
            entry = arch_dat.get_file(inner_rel)
            if entry is None:
                raise ValueError(f"Embedded entry {inner_rel!r} not found in {dat_rel}")
            if entry.rel_path in blob_overrides:
                raise ValueError(
                    f"Conflicting loose .MSG mirror and explicit embedded override for {dat_rel}::{entry.rel_path}"
                )
            low_in = inner_rel.lower()
            if low_in.endswith(".msg"):
                msg_arch = parse_msg_bytes(entry.payload)
                ov: Dict[str, str] = {}
                for key, r in file_rows:
                    if key in ov:
                        raise ValueError(f"Duplicate embedded .MSG override key {key!r} in {dat_rel}::{inner_rel}")
                    txt = r["target"]
                    max_w = r.get("max_width_px", 500)
                    max_l = r.get("max_lines", 0)
                    if auto_wrap and max_w > 0:
                        txt = wrap_english_msg(txt, max_width_px=max_w, widths=widths)
                    entry_id = r.get("id") or f"dat_msg::{dat_rel}::{inner_rel}::{key}"
                    budget_issues = validate_entry_budget(
                        entry_id,
                        txt,
                        max_width_px=max_w,
                        max_lines=max_l,
                        max_bytes=r.get("max_bytes", 0),
                        is_msg=True,
                        widths=widths,
                    )
                    if budget_issues:
                        detail = "; ".join(f"[{iss.kind}] {iss.message}" for iss in budget_issues)
                        raise ValueError(f"Budget overflow in {entry_id}: {detail}")
                    ov[key] = txt
                blob_overrides[entry.rel_path] = pack_msg_bytes(msg_arch, overrides=ov)
            elif low_in.endswith((".lis", ".lst")):
                lis_arch = parse_lis_bytes(entry.payload)
                ov = {}
                for key, r in file_rows:
                    if key in ov:
                        raise ValueError(f"Duplicate embedded .LIS/.LST override key {key!r} in {dat_rel}::{inner_rel}")
                    txt = r["target"]
                    entry_id = r.get("id") or f"lis::{dat_rel}::{inner_rel}::{key}"
                    budget_issues = validate_entry_budget(
                        entry_id,
                        txt,
                        max_width_px=r.get("max_width_px", 0),
                        max_lines=r.get("max_lines", 0),
                        max_bytes=r.get("max_bytes", 0),
                        is_msg=True,
                        widths=widths,
                    )
                    if budget_issues:
                        detail = "; ".join(f"[{iss.kind}] {iss.message}" for iss in budget_issues)
                        raise ValueError(f"Budget overflow in {entry_id}: {detail}")
                    ov[key] = txt
                blob_overrides[entry.rel_path] = pack_lis_bytes(lis_arch, overrides=ov)
            else:
                raise ValueError(f"Unsupported embedded DAT entry type: {dat_rel}::{inner_rel}")
        if blob_overrides:
            pending_writes.append((dst_dat, pack_dat_bytes(arch_dat, overrides=blob_overrides)))
            written_dat += 1

    if exe_runtime_overrides:
        rt_path = out_root / "hsj_exe_strings.json"
        rt_payload = (
            json.dumps({"exe": "Rpg.exe", "overrides": exe_runtime_overrides}, ensure_ascii=False, indent=2) + "\n"
        ).encode("utf-8")
        pending_writes.append((rt_path, rt_payload))

    for dst_file, payload in pending_writes:
        _atomic_write_bytes(dst_file, payload)

    return {
        "written_msg": written_msg,
        "written_lis": written_lis,
        "written_enc_pairs": written_enc_pairs,
        "written_dat": written_dat,
        "mirrored_dat_msg": mirrored_dat_msg,
        "exe_runtime_overrides": len(exe_runtime_overrides),
    }


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(prog="hsj-cli", description="hsj deterministic extraction & l10n pipeline")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ed = sub.add_parser("extract-discs", help="Extract CD1..CD3 Wise + CD4 PLAY_DISC + Patch106e into work/hsj/game")
    p_ed.add_argument("--isos-dir", type=Path, default=DEFAULT_ISOS_DIR)
    p_ed.add_argument("--out-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_ed.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    p_ed.add_argument("--force", action="store_true")

    p_rt = sub.add_parser("verify-roundtrip", help="Verify 100% SHA-256 round-trip across .MSG, .LIS/.LST, VFS .DAT, and .ENC+.DAT")
    p_rt.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)

    p_font = sub.add_parser("export-font", help="Inspect sfont20/font20/Font24 and export font_atlas.png + font_widths.json")
    p_font.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_font.add_argument("--out-dir", type=Path, required=True)
    p_font.add_argument("--primary-font", default="font20", choices=["font20", "sfont20", "Font24"])

    p_ext = sub.add_parser("extract", help="Extract full hsj v1.06E text corpus to JSON/JSONL")
    p_ext.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_ext.add_argument("--out-dir", type=Path, required=True)

    p_me = sub.add_parser("merge-export", help="Merge gametrans export JSON onto corpus.jsonl atomically")
    p_me.add_argument("--export", type=Path, default=DEFAULT_EXPORT)
    p_me.add_argument("--corpus", type=Path, default=DEFAULT_CORPUS)
    p_me.add_argument("--out", type=Path, default=DEFAULT_TRANSLATIONS)

    p_val = sub.add_parser("validate", help="Validate corpus line widths, line counts, and byte budgets")
    p_val.add_argument("--corpus", type=Path, default=DEFAULT_TRANSLATIONS)
    p_val.add_argument("--widths", type=Path, default=DEFAULT_WIDTHS)
    p_val.add_argument("--field", default="target", choices=["source", "target"])

    p_rep = sub.add_parser("repack", help="Repack localized .MSG/.LIS/.ENC+.DAT/VFS .DAT into staging dir")
    p_rep.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_rep.add_argument("--translations", type=Path, default=DEFAULT_TRANSLATIONS)
    p_rep.add_argument("--out-dir", type=Path, default=DEFAULT_REPACK_OUT)
    p_rep.add_argument("--widths", type=Path, default=DEFAULT_WIDTHS)
    p_rep.add_argument("--no-wrap", action="store_true")

    p_exe = sub.add_parser("inspect-exe", help="Statically audit Exe/Rpg.exe (StarForce v3.03.017) and preserve backup")
    p_exe.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    p_exe.add_argument("--backup", action="store_true")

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
        atlas_path = args.out_dir / "font_atlas.png"
        widths_path = args.out_dir / "font_widths.json"
        payload = export_font_assets(
            args.game_dir,
            atlas_path,
            widths_path,
            primary_font=args.primary_font,
        )
        gt_dir = args.out_dir / ".gametrans"
        synced_gt: List[str] = []
        if gt_dir.is_dir():
            for src_file in (widths_path, atlas_path):
                dst_file = gt_dir / src_file.name
                _atomic_write_bytes(dst_file, src_file.read_bytes())
                synced_gt.append(str(dst_file))
        print(
            json.dumps(
                {
                    "primary_font": payload["primary_font"],
                    "glyph_count": payload["glyph_count"],
                    "fonts_audited": list(payload["fonts"].keys()),
                    "empty_printable_ascii": payload["empty_printable_ascii"],
                    "overflow_halfwidth_count": len(payload["overflow_halfwidth_chars"]),
                    "atlas": str(atlas_path),
                    "widths": str(widths_path),
                    "gametrans_synced": synced_gt,
                },
                indent=2,
            )
        )
        return 0

    if args.cmd == "extract":
        manifest = cmd_extract(args.game_dir, args.out_dir)
        print(json.dumps(manifest["totals"], ensure_ascii=False, indent=2))
        return 0

    if args.cmd == "merge-export":
        print(json.dumps(cmd_merge_export(args.export, args.corpus, args.out), indent=2))
        return 0

    if args.cmd == "validate":
        issues = cmd_validate(args.corpus, args.widths, field=args.field)
        print(f"Validation issues ({args.field}): {len(issues)}")
        for iss in issues[:25]:
            print(f"  [{iss['kind']}] {iss['id']}: {iss['message']}")
        return 1 if issues else 0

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

    if args.cmd == "inspect-exe":
        backup = ensure_sforce_backup(args.game_dir) if args.backup else None
        info = inspect_rpg_exe(args.game_dir / "Exe" / "Rpg.exe")
        if backup is not None:
            info["backup_path"] = str(backup)
        print(json.dumps(info, ensure_ascii=False, indent=2))
        return 0

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
