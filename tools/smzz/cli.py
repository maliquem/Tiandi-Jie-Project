"""CLI for the deterministic smzz text/font extraction, verification, validation, and repacking pipeline.

Usage:
  python -m tools.smzz.cli extract          --game-dir work/smzz/game --out-dir traducao/smzz/extracted
  python -m tools.smzz.cli verify-roundtrip --game-dir work/smzz/game
  python -m tools.smzz.cli export-font      --game-dir work/smzz/game --out-dir traducao/smzz
  python -m tools.smzz.cli validate         --corpus traducao/smzz/extracted/corpus.jsonl [--widths traducao/smzz/font_widths.json]
  python -m tools.smzz.cli repack           --game-dir work/smzz/game --translations <json_or_jsonl> --out-dir <staging_dir>
  python -m tools.smzz.cli inspect-saf      --saf work/smzz/game/Misc/Title.saf
  python -m tools.smzz.cli unpack-saf       --saf work/smzz/game/Misc/Title.saf --out-dir <dir> [--include-frames]
  python -m tools.smzz.cli pack-saf         --in-dir <dir> --out-saf <path.saf>
  python -m tools.smzz.cli verify-saf-roundtrip --game-dir work/smzz/game [--subdirs Misc,Camp,Shop,Face]
  python -m tools.smzz.cli localize-saf     --game-dir work/smzz/game --out-dir work/smzz/game/en [--qa-dir <dir>]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from .dat_codec import (
    discover_text_dat_files,
    extract_dat_bytes,
    identify_dat_schema,
    repack_dat_bytes,
)
from .exe_strings import EXCLUDED_EXE_STRINGS, USER_FACING_EXE_STRINGS, verify_and_extract_exe_strings
from .font_tool import export_font_assets
from .msg_codec import pack_msg_bytes, parse_msg_bytes
from .saf_codec import (
    SafFormatError,
    discover_saf_files,
    pack_saf_from_dir,
    parse_saf_bytes,
    unpack_saf_to_dir,
    verify_saf_roundtrip_bytes,
)
from .localize_saf import localize_all_bucket_a
from .upscale_bucket_b import upscale_all_bucket_b
from .fmv_subtitles import export_fmv_subtitles_json
from .wordwrap import validate_entry_budget, wrap_english_msg, wrap_fixed_column_dat


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def count_cjk_chars(text: str) -> int:
    return sum(1 for ch in text if 0x4E00 <= ord(ch) <= 0x9FFF or 0x3400 <= ord(ch) <= 0x4DBF)


def discover_msg_files(game_dir: Path) -> List[Path]:
    found: List[Path] = []
    for p in sorted(game_dir.rglob("*.[mM][sS][gG]")):
        top = p.relative_to(game_dir).parts[0].lower()
        # Exclude non-destructive runtime localization overlay folders (e.g. work/smzz/game/en/)
        if top in {"en", "pt-br", "es"}:
            continue
        found.append(p)
    return found


def cmd_extract(game_dir: Path, out_dir: Path) -> Dict:
    """Extract full smzz text corpus (.MSG, text-bearing .DAT, Sm_win2.exe .data) into out_dir."""
    out_dir.mkdir(parents=True, exist_ok=True)
    msg_dir = out_dir / "msg"
    dat_dir = out_dir / "dat"
    exe_dir = out_dir / "exe"
    scenes_dir = out_dir / "scenes"
    msg_dir.mkdir(parents=True, exist_ok=True)
    dat_dir.mkdir(parents=True, exist_ok=True)
    exe_dir.mkdir(parents=True, exist_ok=True)
    (scenes_dir / "msg").mkdir(parents=True, exist_ok=True)
    (scenes_dir / "dat").mkdir(parents=True, exist_ok=True)
    (scenes_dir / "exe").mkdir(parents=True, exist_ok=True)

    def _to_gametrans_rows(rows: List[Dict]) -> List[Dict]:
        out = []
        for r in rows:
            note_parts = [f"file={r['file']}", f"cat={r['category']}"]
            if r.get("max_bytes", 0) > 0:
                note_parts.append(f"max_bytes={r['max_bytes']}")
            if r.get("max_line_bytes", 0) > 0:
                note_parts.append(f"wrap_col={r['max_line_bytes']}B")
            if r.get("va_hex"):
                note_parts.append(f"va={r['va_hex']}")
            if r.get("notes"):
                note_parts.append(r["notes"])
            item: Dict = {
                "id": r["id"],
                "source": r["source"],
                "notes": " | ".join(note_parts),
            }
            if r.get("max_width_px", 0) > 0:
                if r.get("max_line_bytes", 0) > 0 and r.get("max_lines", 0) > 1:
                    # Fixed-column .DAT descriptions have no '\n'; Sm_win2.exe splits at col 42/26 across 2 lines.
                    # Give gametrans the total multi-line budget while tools/smzz/wordwrap.py enforces per-line px.
                    item["max_px"] = r["max_width_px"] * r["max_lines"]
                else:
                    item["max_px"] = r["max_width_px"]
            if r.get("max_lines", 0) > 0:
                item["max_lines"] = r["max_lines"]
            elif r.get("lines_per_page", 0) > 0:
                # CMessageBox auto-paginates every 4 lines using '\n' (0x00 0x01), up to 8 pages (32 lines).
                item["max_lines"] = r["lines_per_page"] * 8
            elif "\n" in r.get("source", ""):
                item["max_lines"] = max(8, r["source"].count("\n") + 2)
            out.append(item)
        return out

    corpus_rows: List[Dict] = []
    file_hashes: Dict[str, str] = {}

    # 1. Extract all .MSG files
    msg_files = discover_msg_files(game_dir)
    msg_entries_count = 0
    msg_empty_slots = 0
    msg_cjk_chars = 0

    for p in msg_files:
        rel = p.relative_to(game_dir).as_posix()
        raw = p.read_bytes()
        h = sha256_bytes(raw)
        file_hashes[rel] = h
        arch = parse_msg_bytes(raw)

        # Conservative default budget: portrait box (184 px = 30 ASCII cols, 4 lines/page);
        # Misc/*.MSG system dialogs have no portrait (297 px = 49 ASCII cols).
        is_misc = rel.upper().startswith("MISC/")
        max_w_px = 297 if is_misc else 184

        entries_json = []
        for g in arch.groups:
            for e in g.entries:
                if not e.has_terminator:
                    msg_empty_slots += 1
                    continue
                uid = f"msg::{rel}::{e.key}"
                cjk = count_cjk_chars(e.text)
                msg_entries_count += 1
                msg_cjk_chars += cjk
                row = {
                    "id": uid,
                    "category": "msg_system" if is_misc else "msg_dialogue",
                    "file": rel,
                    "key": e.key,
                    "group": e.group_index,
                    "line": e.line_index,
                    "source": e.text,
                    "target": "",
                    "cjk_chars": cjk,
                    "max_width_px": max_w_px,
                    "max_lines": 0,
                    "lines_per_page": 4,
                    "max_bytes": 0,
                    "has_terminator": e.has_terminator,
                }
                entries_json.append(row)
                corpus_rows.append(row)

        safe_name = rel.replace("/", "__") + ".json"
        (msg_dir / safe_name).write_text(
            json.dumps(
                {
                    "file": rel,
                    "sha256": h,
                    "num_groups": len(arch.groups),
                    "entries": entries_json,
                },
                ensure_ascii=False,
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )
        (scenes_dir / "msg" / safe_name).write_text(
            json.dumps(_to_gametrans_rows(entries_json), ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    # 2. Extract all text-bearing .DAT files
    dat_files = discover_text_dat_files(game_dir)
    dat_entries_count = 0
    dat_cjk_chars = 0
    dat_by_schema: Dict[str, List[Dict]] = {}
    sdes_entries: List[Dict] = []

    for p, schema in dat_files:
        rel = p.relative_to(game_dir).as_posix()
        raw = p.read_bytes()
        h = sha256_bytes(raw)
        file_hashes[rel] = h
        entries = extract_dat_bytes(raw, schema)

        file_rows = []
        for e in entries:
            if not e.text:
                continue
            uid = f"dat::{rel}::{e.key}"
            cjk = count_cjk_chars(e.text)
            dat_entries_count += 1
            dat_cjk_chars += cjk
            row = {
                "id": uid,
                "category": f"dat_{schema.schema_id}",
                "file": rel,
                "schema": schema.schema_id,
                "key": e.key,
                "record_index": e.record_index,
                "field": e.field_name,
                "source": e.text,
                "target": "",
                "cjk_chars": cjk,
                "max_bytes": e.max_bytes,
                "slot_bytes": e.slot_bytes,
                "max_line_bytes": e.max_line_bytes,
                "max_lines": e.max_lines,
                "max_width_px": e.max_width_px,
            }
            file_rows.append(row)
            corpus_rows.append(row)

        dat_by_schema.setdefault(schema.schema_id, []).extend(file_rows)
        if schema.schema_id == "sdes":
            sdes_entries.extend(file_rows)
        else:
            (dat_dir / f"{schema.schema_id}.json").write_text(
                json.dumps(
                    {
                        "file": rel,
                        "schema": schema.schema_id,
                        "sha256": h,
                        "stride": schema.stride,
                        "entries": file_rows,
                    },
                    ensure_ascii=False,
                    indent=2,
                )
                + "\n",
                encoding="utf-8",
            )
            (scenes_dir / "dat" / f"{schema.schema_id}.json").write_text(
                json.dumps(_to_gametrans_rows(file_rows), ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )

    if sdes_entries:
        (dat_dir / "sdes_stages.json").write_text(
            json.dumps(
                {
                    "schema": "sdes",
                    "files_count": sum(1 for _, s in dat_files if s.schema_id == "sdes"),
                    "stride": 128,
                    "entries": sdes_entries,
                },
                ensure_ascii=False,
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )
        (scenes_dir / "dat" / "sdes_stages.json").write_text(
            json.dumps(_to_gametrans_rows(sdes_entries), ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    # 3. Extract verified user-facing Sm_win2.exe strings
    exe_path = game_dir / "Sm_win2.exe"
    exe_records = verify_and_extract_exe_strings(exe_path)
    exe_sha = sha256_bytes(exe_path.read_bytes())
    file_hashes["Sm_win2.exe"] = exe_sha
    exe_cjk_chars = 0
    exe_rows = []

    for rec in exe_records:
        cjk = count_cjk_chars(rec["original_zh"])
        exe_cjk_chars += cjk
        row = {
            "id": f"exe::Sm_win2.exe::{rec['entry_id']}",
            "category": f"exe_{rec['category']}",
            "file": "Sm_win2.exe",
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

    (exe_dir / "Sm_win2_strings.json").write_text(
        json.dumps(
            {
                "file": "Sm_win2.exe",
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
    (scenes_dir / "exe" / "Sm_win2_strings.json").write_text(
        json.dumps(_to_gametrans_rows(exe_rows), ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    # 4. Write flat corpus.jsonl + manifest.json
    with (out_dir / "corpus.jsonl").open("w", encoding="utf-8") as fp:
        for row in corpus_rows:
            fp.write(json.dumps(row, ensure_ascii=False) + "\n")

    manifest = {
        "game": "smzz",
        "title_zh": "天地劫：神魔至尊傳",
        "encoding": "cp950",
        "totals": {
            "source_files": len(msg_files) + len(dat_files) + 1,
            "msg_files": len(msg_files),
            "dat_files": len(dat_files),
            "exe_files": 1,
            "translatable_entries": len(corpus_rows),
            "msg_entries": msg_entries_count,
            "msg_empty_slots_preserved": msg_empty_slots,
            "dat_entries": dat_entries_count,
            "exe_entries": len(exe_rows),
            "total_cjk_chars": msg_cjk_chars + dat_cjk_chars + exe_cjk_chars,
            "msg_cjk_chars": msg_cjk_chars,
            "dat_cjk_chars": dat_cjk_chars,
            "exe_cjk_chars": exe_cjk_chars,
        },
        "dat_breakdown": {k: len(v) for k, v in sorted(dat_by_schema.items())},
        "sha256": file_hashes,
    }
    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def cmd_verify_roundtrip(game_dir: Path) -> Tuple[int, int, List[str]]:
    """Verify 100% SHA-256 byte-identical round-trip across ALL .MSG and text-bearing .DAT files."""
    failures: List[str] = []

    msg_files = discover_msg_files(game_dir)
    for p in msg_files:
        raw = p.read_bytes()
        arch = parse_msg_bytes(raw)
        repacked = pack_msg_bytes(arch)
        if sha256_bytes(repacked) != sha256_bytes(raw):
            failures.append(f"MSG mismatch: {p.relative_to(game_dir).as_posix()}")

    dat_files = discover_text_dat_files(game_dir)
    for p, schema in dat_files:
        raw = p.read_bytes()
        entries = extract_dat_bytes(raw, schema)
        replacements = {e.key: e.text for e in entries}
        repacked = repack_dat_bytes(raw, schema, replacements)
        if sha256_bytes(repacked) != sha256_bytes(raw):
            failures.append(f"DAT mismatch: {p.relative_to(game_dir).as_posix()}")

    return len(msg_files), len(dat_files), failures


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
    if (not rel or not key) and isinstance(row.get("id"), str) and row["id"].count("::") == 2:
        _, id_file, id_key = row["id"].split("::", 2)
        rel = rel or id_file
        key = key or id_key
    if not rel or not key:
        raise ValueError(f"Translation row missing 'file'/'key' (or 'kind::file::key' id): {row!r}")
    return str(rel).replace("\\", "/"), str(key)


def cmd_validate(corpus_path: Path, widths_path: Optional[Path] = None, field: str = "target") -> List[Dict]:
    """Validate translated (or source) corpus entries against physical pixel/line/byte budgets."""
    widths = _load_widths(widths_path)
    issues_out: List[Dict] = []

    for row in _load_rows(corpus_path):
        txt = row.get(field, "")
        if not txt:
            continue
        is_msg = row["id"].startswith("msg::")
        issues = validate_entry_budget(
            row["id"],
            txt,
            max_width_px=row.get("max_width_px", 0),
            max_lines=row.get("max_lines", 0),
            max_bytes=row.get("max_bytes", 0),
            max_line_bytes=row.get("max_line_bytes", 0),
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
    """Repack localized .MSG/.DAT assets and runtime .EXE string table into out_dir (non-destructive)."""
    game_root = game_dir.resolve()
    out_root = out_dir.resolve()
    if out_root == game_root:
        raise ValueError("out_dir must differ from game_dir (repack is strictly non-destructive)")
    if out_root.is_relative_to(game_root):
        top_part = out_root.relative_to(game_root).parts[0].upper()
        if top_part in {"MISC", "STAGE", "RPG", "SPRITE", "MAGIC", "FACE", "MOVIE", "SOUND", "MUSIC"}:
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
    written_dat = 0
    exe_runtime_overrides: List[Dict] = []

    for rel, file_rows in sorted(by_file.items()):
        if rel.lower() == "sm_win2.exe":
            seen_exe: set[str] = set()
            for key, r in file_rows:
                if key in seen_exe:
                    raise ValueError(f"Duplicate Sm_win2.exe override key: {key!r}")
                seen_exe.add(key)
                cat = exe_catalog.get(key)
                if cat is None and "va_hex" not in r:
                    raise ValueError(f"Unknown Sm_win2.exe entry key: {key!r}")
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

        src_path = (game_root / rel).resolve()
        dst_path = (out_root / rel).resolve()
        if not src_path.is_relative_to(game_root) or not dst_path.is_relative_to(out_root):
            raise ValueError(f"Unsafe relative path in translations: {rel!r}")
        if dst_path == src_path:
            raise ValueError(f"Refusing to overwrite original game asset: {dst_path}")

        upper = rel.upper()
        if upper.endswith(".MSG"):
            raw = src_path.read_bytes()
            arch = parse_msg_bytes(raw)
            overrides: Dict[str, str] = {}
            default_w = 297 if upper.startswith("MISC/") else 184
            for key, r in file_rows:
                if key in overrides:
                    raise ValueError(f"Duplicate .MSG override key {key!r} in {rel}")
                txt = r["target"]
                max_w = r.get("max_width_px", default_w)
                if auto_wrap and max_w > 0:
                    txt = wrap_english_msg(txt, max_width_px=max_w, widths=widths)
                overrides[key] = txt
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_bytes(pack_msg_bytes(arch, overrides=overrides))
            written_msg += 1
        elif upper.endswith(".DAT"):
            schema = identify_dat_schema(rel)
            if schema is None:
                raise ValueError(f"Unsupported .DAT schema for {rel}")
            field_specs = {f.name: f for f in schema.fields}
            raw = src_path.read_bytes()
            replacements: Dict[str, str] = {}
            for key, r in file_rows:
                if key in replacements:
                    raise ValueError(f"Duplicate .DAT override key {key!r} in {rel}")
                txt = r["target"]
                field_name = key.split("_", 1)[1] if "_" in key else ""
                spec = field_specs.get(field_name)
                col_b = r.get("max_line_bytes", spec.max_line_bytes if spec else 0)
                max_b = r.get("max_bytes", spec.max_bytes if spec else 0)
                max_w = r.get("max_width_px", spec.max_width_px if spec else 0)
                max_l = r.get("max_lines", spec.max_lines if spec else 0)
                if auto_wrap and col_b > 0 and max_b > 0:
                    txt = wrap_fixed_column_dat(txt, col_b, max_b, max_width_px=max_w, widths=widths)
                entry_id = r.get("id") or f"dat::{rel}::{key}"
                budget_issues = validate_entry_budget(
                    entry_id,
                    txt,
                    max_width_px=max_w,
                    max_lines=max_l,
                    max_bytes=max_b,
                    max_line_bytes=col_b,
                    is_msg=False,
                    widths=widths,
                )
                if budget_issues:
                    detail = "; ".join(f"[{iss.kind}] {iss.message}" for iss in budget_issues)
                    raise ValueError(f"Budget overflow in {entry_id}: {detail}")
                replacements[key] = txt
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_bytes(repack_dat_bytes(raw, schema, replacements))
            written_dat += 1
        else:
            raise ValueError(f"Unsupported repack target file: {rel}")

    if exe_runtime_overrides:
        rt_path = out_root / "smzz_exe_strings.json"
        rt_path.parent.mkdir(parents=True, exist_ok=True)
        rt_path.write_text(
            json.dumps({"exe": "Sm_win2.exe", "overrides": exe_runtime_overrides}, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    return {
        "written_msg": written_msg,
        "written_dat": written_dat,
        "exe_runtime_overrides": len(exe_runtime_overrides),
    }


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(prog="smzz-text", description="smzz deterministic text & font pipeline")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ext = sub.add_parser("extract", help="Extract full smzz text corpus to JSON/JSONL")
    p_ext.add_argument("--game-dir", type=Path, required=True)
    p_ext.add_argument("--out-dir", type=Path, required=True)

    p_rt = sub.add_parser("verify-roundtrip", help="Verify 100% SHA-256 round-trip across all .MSG and .DAT files")
    p_rt.add_argument("--game-dir", type=Path, required=True)

    p_font = sub.add_parser("export-font", help="Inspect Misc/Tfont.dat and export font_atlas.png + font_widths.json")
    p_font.add_argument("--game-dir", type=Path, required=True)
    p_font.add_argument("--out-dir", type=Path, required=True)

    p_val = sub.add_parser("validate", help="Validate corpus line widths, line counts, and byte budgets")
    p_val.add_argument("--corpus", type=Path, required=True)
    p_val.add_argument("--widths", type=Path, default=None)
    p_val.add_argument("--field", default="target", choices=["source", "target"])

    p_rep = sub.add_parser("repack", help="Repack localized .MSG/.DAT + runtime .EXE string table into staging dir")
    p_rep.add_argument("--game-dir", type=Path, required=True)
    p_rep.add_argument("--translations", type=Path, required=True)
    p_rep.add_argument("--out-dir", type=Path, required=True)
    p_rep.add_argument("--widths", type=Path, default=None)
    p_rep.add_argument("--no-wrap", action="store_true")

    p_isaf = sub.add_parser("inspect-saf", help="Inspect SAF\\x05 header, frame count, and picture dimensions")
    p_isaf.add_argument("--saf", type=Path, required=True)

    p_usaf = sub.add_parser("unpack-saf", help="Unpack SAF\\x05 pictures to lossless RGBA8 PNGs + manifest.json")
    p_usaf.add_argument("--saf", type=Path, required=True)
    p_usaf.add_argument("--out-dir", type=Path, required=True)
    p_usaf.add_argument("--include-frames", action="store_true")

    p_psaf = sub.add_parser("pack-saf", help="Pack unpacked RGBA8 PNGs + manifest.json back into a SAF\\x05 binary")
    p_psaf.add_argument("--in-dir", type=Path, required=True)
    p_psaf.add_argument("--out-saf", type=Path, required=True)
    p_psaf.add_argument("--no-dedup", action="store_true")

    p_vsaf = sub.add_parser("verify-saf-roundtrip", help="Verify 100% lossless RGB555 pixel+offset round-trip on .SAF files")
    p_vsaf.add_argument("--game-dir", type=Path, required=True)
    p_vsaf.add_argument("--subdirs", type=str, default=None, help="Comma-separated subdir filter (e.g. Misc,Camp,Shop,Face)")
    p_vsaf.add_argument("--limit", type=int, default=0, help="Optional max files to check (0 = all)")

    p_lsaf = sub.add_parser("localize-saf", help="Build all 51 Bucket-A ZH->EN localized .SAF archives into out-dir")
    p_lsaf.add_argument("--game-dir", type=Path, required=True)
    p_lsaf.add_argument("--out-dir", type=Path, required=True)
    p_lsaf.add_argument("--qa-dir", type=Path, default=None)

    p_uhd = sub.add_parser("upscale-hd", help="Generate deterministic 4x HD textures exclusively for the 92 Bucket-B .SAF files")
    p_uhd.add_argument("--game-dir", type=Path, required=True)
    p_uhd.add_argument("--qa-dir", type=Path, default=None)

    p_fmv = sub.add_parser("export-fmv-subtitles", help="Export timed ZH->EN FMV subtitle JSON for runtime Bink playback")
    p_fmv.add_argument("--out", type=Path, required=True)

    args = parser.parse_args(argv)

    if args.cmd == "extract":
        manifest = cmd_extract(args.game_dir, args.out_dir)
        print(json.dumps(manifest["totals"], indent=2))
        return 0

    if args.cmd == "verify-roundtrip":
        n_msg, n_dat, failures = cmd_verify_roundtrip(args.game_dir)
        print(f"Verified {n_msg} .MSG + {n_dat} .DAT files -> {len(failures)} mismatches")
        for f in failures:
            print(f"  FAIL: {f}", file=sys.stderr)
        return 1 if failures else 0

    if args.cmd == "export-font":
        tfont = args.game_dir / "Misc" / "Tfont.dat"
        payload = export_font_assets(
            tfont,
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

    if args.cmd == "inspect-saf":
        arch = parse_saf_bytes(args.saf.read_bytes())
        print(json.dumps(arch.summary(), ensure_ascii=False, indent=2))
        return 0

    if args.cmd == "unpack-saf":
        manifest = unpack_saf_to_dir(args.saf, args.out_dir, include_frames=args.include_frames)
        print(
            json.dumps(
                {
                    "source_file": manifest["source_file"],
                    "frames": len(manifest["frames"]),
                    "pictures": len(manifest["pictures"]),
                    "sounds": len(manifest["sounds"]),
                    "out_dir": str(args.out_dir),
                },
                indent=2,
            )
        )
        return 0

    if args.cmd == "pack-saf":
        summary = pack_saf_from_dir(args.in_dir, args.out_saf, deduplicate_tiles=not args.no_dedup)
        print(json.dumps(summary, indent=2))
        return 0

    if args.cmd == "verify-saf-roundtrip":
        subdirs = [s.strip() for s in args.subdirs.split(",") if s.strip()] if args.subdirs else None
        saf_files = discover_saf_files(args.game_dir, subdirs=subdirs)
        if args.limit and args.limit > 0:
            saf_files = saf_files[: args.limit]
        checked = 0
        skipped_non_saf5 = 0
        failures: List[str] = []
        for p in saf_files:
            rel = p.relative_to(args.game_dir).as_posix()
            raw = p.read_bytes()
            if raw[:4] != b"SAF\x05":
                skipped_non_saf5 += 1
                continue
            checked += 1
            try:
                ok, detail = verify_saf_roundtrip_bytes(raw)
                if not ok:
                    failures.append(f"{rel}: {detail}")
            except SafFormatError as exc:
                failures.append(f"{rel}: {exc}")
        print(
            f"Verified {checked} SAF\\x05 files (skipped {skipped_non_saf5} non-SAF\\x05) -> {len(failures)} failures"
        )
        for f in failures[:25]:
            print(f"  FAIL: {f}", file=sys.stderr)
        return 1 if failures else 0

    if args.cmd == "localize-saf":
        summary = localize_all_bucket_a(args.game_dir, args.out_dir, qa_dir=args.qa_dir)
        print(
            json.dumps(
                {
                    "total_saf_written": summary["total_saf_written"],
                    "misc_count": summary["misc_count"],
                    "tanm_count": summary["tanm_count"],
                    "out_dir": summary["out_dir"],
                },
                indent=2,
            )
        )
        return 0

    if args.cmd == "upscale-hd":
        summary = upscale_all_bucket_b(args.game_dir, qa_dir=args.qa_dir)
        print(json.dumps(summary, indent=2))
        return 0

    if args.cmd == "export-fmv-subtitles":
        summary = export_fmv_subtitles_json(args.out)
        print(json.dumps(summary, indent=2))
        return 0

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
