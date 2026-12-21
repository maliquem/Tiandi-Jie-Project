"""Exhaustive pure-stdlib forensic L10N & asset audit for the Tiandi Jie Trilogy (smzz, ychjl, hsj).

Verifies 1:1 coverage, zero residual CJK codepoints, zero stray Big5 bytes (>= 0x80),
zero unexpected empty entries, field byte-budget compliance, VWF pixel widths,
EXE string override catalogs, FMV subtitle catalogs, TSF/MPMP save labels, Bucket-A
texture counts, HD 4x EN pack presence, and work/ <-> Release/ parity.

Pure Python 3 stdlib (zero third-party dependencies).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.build_release import FORBIDDEN_HSJ_FILES, GAME_SPECS
from tools.hsj import dat_codec as hsj_dat
from tools.hsj import enc_codec as hsj_enc
from tools.hsj import msg_codec as hsj_msg
from tools.smzz import dat_codec as smzz_dat
from tools.smzz import exe_strings as smzz_exe
from tools.smzz import msg_codec as smzz_msg
from tools.ychjl import dat_codec as ychjl_dat
from tools.ychjl import enc_codec as ychjl_enc
from tools.ychjl import exe_strings as ychjl_exe
from tools.ychjl import msg_codec as ychjl_msg

TAG_STRIP_RE = re.compile(
    r"(<COLOR:#[0-9A-Fa-f]{6},#[0-9A-Fa-f]{6}>|<VAR:\d+>|<RAW:[0-9A-Fa-f]{2}>|=[0br]|/[A-Za-z]|#c(?:%x|[0-9A-Fa-f]+))"
)

PHASE6_CALQUE_RE = re.compile(
    r"\b(?:(?:eldest|first|second|third|fourth|fifth|little|youngest|chief)\s+)?"
    r"(?:senior\s+brothers?|junior\s+sisters?|senior\s+sisters?|junior\s+brothers?|"
    r"martial\s+(?:uncles?|aunts?|brothers?|sisters?|nephews?|nieces?)|"
    r"big\s+brother|elder\s+sister|sect\s+(?:brothers?|sisters?|siblings?)|"
    r"brother\s+(?:yin|shangguan)|sister\s+(?:long|zifeng|feng|bing\s+li|sheng))\b",
    re.IGNORECASE,
)
PHASE6_WOODEN_RE = re.compile(
    r"\b(?:this\s+lowly\s+one|this\s+humble|please\s+guide\s+me(?:\s+well)?)\b",
    re.IGNORECASE,
)
PHASE6_ARCHAIC_RE = re.compile(
    r"\b(?:thee|thou|thy|thine|whither|o'er)\b",
    re.IGNORECASE,
)


def find_phase6_style_violations(text: str) -> List[Tuple[str, str]]:
    """Return Phase 6 (calque/wooden/archaic) violations, matching across line wraps."""
    flat = re.sub(r"\s+", " ", TAG_STRIP_RE.sub(" ", text))
    hits: List[Tuple[str, str]] = []
    for kind, rx in (
        ("calque", PHASE6_CALQUE_RE),
        ("wooden", PHASE6_WOODEN_RE),
        ("archaic", PHASE6_ARCHAIC_RE),
    ):
        for m in rx.finditer(flat):
            hits.append((kind, m.group(0)))
    return hits


def _record_phase6_hits(
    slug: str,
    location: str,
    text: str,
    counts: Dict[str, int],
    errors: List[str],
) -> int:
    hits = find_phase6_style_violations(text)
    for kind, phrase in hits:
        counts[kind] = counts.get(kind, 0) + 1
        counts["total"] = counts.get("total", 0) + 1
        errors.append(f"[{slug}] Phase 6 {kind} violation ({phrase!r}) in {location}: {text!r}")
    return len(hits)


def is_cjk_char(ch: str) -> bool:
    cp = ord(ch)
    return (
        (0x3000 <= cp <= 0x303F)  # CJK punctuation
        or (0x3400 <= cp <= 0x4DBF)  # CJK Ext A
        or (0x4E00 <= cp <= 0x9FFF)  # CJK Unified Ideographs
        or (0xF900 <= cp <= 0xFAFF)  # CJK Compatibility Ideographs
        or (0xFF00 <= cp <= 0xFFEF)  # Halfwidth/Fullwidth forms
    )


def find_cjk_chars(text: str) -> List[str]:
    return [ch for ch in text if is_cjk_char(ch)]


def has_cjk(text: str) -> bool:
    return any(is_cjk_char(ch) for ch in text)


def scan_raw_msg_stream_high_bytes(raw: bytes) -> List[int]:
    """Return all byte offsets with raw byte >= 0x80 outside .MSG/.LIS/.LST control codes."""
    bad: List[int] = []
    pos = 0
    n = len(raw)
    while pos < n:
        b = raw[pos]
        if b == 0x00 and pos + 1 < n:
            nxt = raw[pos + 1]
            if nxt == 0x00 and pos + 6 <= n:
                op = struct.unpack_from("<I", raw, pos + 2)[0]
                if op == 1 and pos + 12 <= n:
                    pos += 12
                    continue
                if op == 2 and pos + 8 <= n:
                    pos += 8
                    continue
            elif nxt == 0x01:
                pos += 2
                continue
            elif nxt == 0x02 and pos + 2 == n:
                pos += 2
                continue
        if b >= 0x80:
            bad.append(pos)
        pos += 1
    return bad


def scan_msg_binary_high_bytes(data: bytes) -> int:
    """Count stray >= 0x80 bytes across all line payloads in a .MSG binary, or -1 if malformed."""
    if len(data) < 8:
        return -1
    num_groups, first_off = struct.unpack_from("<II", data, 0)
    if first_off != 8 + num_groups * 16:
        return -1
    bad = 0
    for g_idx in range(num_groups):
        g_off, line_cnt, _, g_size = struct.unpack_from("<4I", data, 8 + g_idx * 16)
        g_end = g_off + g_size
        if g_end > len(data):
            return -1
        if line_cnt == 0:
            continue
        if g_off + 4 + 4 * line_cnt > g_end:
            return -1
        offsets = struct.unpack_from(f"<{line_cnt}I", data, g_off + 4)
        for l_idx in range(line_cnt):
            s = offsets[l_idx]
            e = offsets[l_idx + 1] if l_idx + 1 < line_cnt else g_end
            if s < g_off + 4 + 4 * line_cnt or e < s or e > g_end:
                return -1
            bad += len(scan_raw_msg_stream_high_bytes(data[s:e]))
    return bad


def scan_lis_binary_high_bytes(data: bytes) -> int:
    """Count stray >= 0x80 bytes across all entries in a .LIS/.LST binary, or -1 if malformed."""
    if len(data) < 28:
        return -1
    _, _, _, count, _, _, _ = struct.unpack_from("<7I", data, 0)
    table_end = 28 + count * 4
    if table_end > len(data):
        return -1
    offsets = struct.unpack_from(f"<{count}I", data, 28)
    bad = 0
    for i in range(count):
        s = offsets[i]
        e = offsets[i + 1] if i + 1 < count else len(data)
        if s < table_end or e < s or e > len(data):
            return -1
        bad += len(scan_raw_msg_stream_high_bytes(data[s:e]))
    return bad


def load_font_widths(path: Path) -> Tuple[Dict[str, int], int, int]:
    """Load glyph_widths map plus (default_ascii_px, default_var_px) from font_widths.json."""
    if not path.is_file():
        return {}, 10, 100
    doc = json.loads(path.read_text(encoding="utf-8"))
    gw = {str(k): int(v) for k, v in doc.get("glyph_widths", {}).items()}
    return gw, int(doc.get("default_ascii_px", doc.get("fixed_halfwidth_px", 10))), int(doc.get("default_var_px", 100))


def measure_vwf_line(line: str, widths: Dict[str, int], default_ascii: int, default_var: int) -> int:
    total = 0
    for idx, part in enumerate(TAG_STRIP_RE.split(line)):
        if not part:
            continue
        if idx % 2 == 1:
            if part.startswith("<VAR:"):
                total += default_var
            continue
        for ch in part:
            total += widths.get(ch, default_ascii if ord(ch) < 0x80 else default_ascii * 2)
    return total


def _ci_file_map(root: Path, suffix: str) -> Dict[str, Path]:
    if not root.is_dir():
        return {}
    out: Dict[str, Path] = {}
    suf_l = suffix.lower()
    for p in sorted(root.rglob("*")):
        if p.is_file() and p.name.lower().endswith(suf_l):
            out[p.relative_to(root).as_posix().lower()] = p
    return out


def _check_fmv_json(
    json_path: Path,
    actual_movies: Sequence[str],
    expected_cues: Optional[int] = None,
    expected_sub_movies: Optional[int] = None,
) -> Dict[str, Any]:
    res: Dict[str, Any] = {
        "path": str(json_path),
        "actual_movie_files": len(actual_movies),
        "subtitled_movies": 0,
        "unsubtitled_movies": [],
        "total_cues": 0,
        "cjk_in_en": 0,
        "empty_en": 0,
        "overlaps": 0,
        "phase6_violations": 0,
        "errors": [],
    }
    if not json_path.is_file():
        res["errors"].append(f"Missing FMV subtitle JSON: {json_path}")
        return res
    doc = json.loads(json_path.read_text(encoding="utf-8"))
    movies = doc.get("movies", {})
    sub_names_l = {k.lower() for k in movies}
    res["subtitled_movies"] = len(movies)
    res["unsubtitled_movies"] = sorted(m for m in actual_movies if m.lower() not in sub_names_l)
    for mov, cues in movies.items():
        prev_end = 0
        for idx, cue in enumerate(cues):
            res["total_cues"] += 1
            sf = int(cue.get("start_frame", 0))
            ef = int(cue.get("end_frame", 0))
            en = str(cue.get("en", "")).strip()
            if not en:
                res["empty_en"] += 1
                res["errors"].append(f"FMV {mov}[{idx}] empty EN")
            if has_cjk(en):
                res["cjk_in_en"] += 1
                res["errors"].append(f"FMV {mov}[{idx}] CJK in EN: {en!r}")
            for kind, phrase in find_phase6_style_violations(en):
                res["phase6_violations"] += 1
                res["errors"].append(f"FMV {mov}[{idx}] Phase 6 {kind} violation ({phrase!r}): {en!r}")
            if sf <= 0 or ef < sf or sf <= prev_end:
                res["overlaps"] += 1
                res["errors"].append(f"FMV {mov}[{idx}] invalid/overlapping frame range {sf}..{ef} (prev_end={prev_end})")
            prev_end = ef
    if expected_cues is not None and res["total_cues"] != expected_cues:
        res["errors"].append(f"FMV cue count {res['total_cues']} != expected {expected_cues}")
    if expected_sub_movies is not None and res["subtitled_movies"] != expected_sub_movies:
        res["errors"].append(f"FMV subtitled movie count {res['subtitled_movies']} != expected {expected_sub_movies}")
    return res


def _check_exe_json(
    json_path: Path,
    exe_path: Path,
    verifier_mod: Any,
    expected_entries: int,
) -> Dict[str, Any]:
    res: Dict[str, Any] = {
        "entries": 0,
        "cjk_in_target": 0,
        "empty_target": 0,
        "phase6_violations": 0,
        "verified_against_pe": False,
        "errors": [],
    }
    if not json_path.is_file():
        res["errors"].append(f"Missing EXE strings JSON: {json_path}")
        return res
    doc = json.loads(json_path.read_text(encoding="utf-8"))
    ovs = doc.get("overrides", [])
    res["entries"] = len(ovs)
    if len(ovs) != expected_entries:
        res["errors"].append(f"EXE overrides count {len(ovs)} != expected {expected_entries}")
    for ov in ovs:
        tgt = str(ov.get("target", ""))
        if not tgt.strip():
            res["empty_target"] += 1
            res["errors"].append(f"EXE {ov.get('entry_id')} empty target")
        if has_cjk(tgt):
            res["cjk_in_target"] += 1
            res["errors"].append(f"EXE {ov.get('entry_id')} CJK in target: {tgt!r}")
        for kind, phrase in find_phase6_style_violations(tgt):
            res["phase6_violations"] += 1
            res["errors"].append(f"EXE {ov.get('entry_id')} Phase 6 {kind} violation ({phrase!r}): {tgt!r}")
    if exe_path.is_file():
        pe_recs = verifier_mod.verify_and_extract_exe_strings(exe_path)
        pe_vas = {r["va_hex"].lower() for r in pe_recs}
        json_vas = {str(o.get("va_hex", "")).lower() for o in ovs}
        missing = sorted(pe_vas - json_vas)
        if missing:
            res["errors"].append(f"EXE catalog VAs missing in JSON: {missing}")
        res["verified_against_pe"] = not missing
    else:
        res["errors"].append(f"Missing EXE for PE verification: {exe_path}")
    return res


def _inspect_tsf_cjk(tsf_path: Path, party_offset: int = 0xBC00, stride: int = 848, slots: int = 9) -> Dict[str, Any]:
    if not tsf_path.is_file():
        return {"exists": False, "title_raw_cjk": False, "title_text": "", "party_cjk_slots": []}
    data = tsf_path.read_bytes()
    title_raw = data[:20].split(b"\x00", 1)[0]
    title_txt = title_raw.decode("cp950", errors="replace")
    cjk_slots: List[Dict[str, Any]] = []
    for idx in range(slots):
        base = party_offset + idx * stride
        if base + 0x20 > len(data):
            break
        af, ip, cid = struct.unpack_from("<iii", data, base)
        nm_raw = data[base + 0x0C : base + 0x20].split(b"\x00", 1)[0]
        nm_txt = nm_raw.decode("cp950", errors="replace")
        if nm_raw and (any(b >= 0x80 for b in nm_raw) or has_cjk(nm_txt)):
            cjk_slots.append({"slot": idx, "in_party": ip, "char_id": cid, "name": nm_txt})
    return {
        "exists": True,
        "size": len(data),
        "title_text": title_txt,
        "title_raw_cjk": has_cjk(title_txt) or any(b >= 0x80 for b in title_raw),
        "party_cjk_slots": cjk_slots,
    }


def _sha256_file(path: Path) -> bytes:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.digest()


def _files_identical(src: Path, dst: Path) -> bool:
    ss = src.stat()
    ds = dst.stat()
    if ss.st_size != ds.st_size:
        return False
    if ss.st_ino and ss.st_ino == ds.st_ino and ss.st_dev == ds.st_dev:
        return True
    return _sha256_file(src) == _sha256_file(dst)


def _check_release_parity(work_game: Path, rel_game: Path, slug: str) -> Dict[str, Any]:
    errors: List[str] = []
    checked = 0
    if not rel_game.is_dir():
        return {"checked_files": 0, "mismatches": 1, "errors": [f"Missing Release folder: {rel_game}"]}

    for sub in ("en", "hd"):
        src_sub = work_game / sub
        dst_sub = rel_game / sub
        expected_rels = set()
        if src_sub.is_dir():
            for p in sorted(src_sub.rglob("*")):
                if not p.is_file():
                    continue
                rel = p.relative_to(work_game).as_posix()
                expected_rels.add(rel.lower())
                dst = rel_game / rel
                checked += 1
                if not dst.is_file():
                    errors.append(f"Release missing {rel}")
                elif not _files_identical(p, dst):
                    errors.append(f"Release SHA-256 mismatch {rel}")
        if dst_sub.is_dir():
            for q in sorted(dst_sub.rglob("*")):
                if not q.is_file():
                    continue
                rel_q = q.relative_to(rel_game).as_posix()
                if rel_q.lower() not in expected_rels:
                    errors.append(f"Release extra stale file {rel_q}")

    for rel_bin in GAME_SPECS[slug].hash_rels:
        src_b = work_game / rel_bin
        dst_b = rel_game / rel_bin
        checked += 1
        if not src_b.is_file() or not dst_b.is_file():
            errors.append(f"Release/work missing runtime binary {rel_bin}")
        elif not _files_identical(src_b, dst_b):
            errors.append(f"Release runtime binary SHA-256 mismatch {rel_bin}")

    if slug == "hsj":
        for root_p in rel_game.rglob("*"):
            if root_p.is_file() and root_p.name.lower() in FORBIDDEN_HSJ_FILES:
                errors.append(f"Release HSJ forbidden file: {root_p.relative_to(rel_game).as_posix()}")

    return {"checked_files": checked, "mismatches": len(errors), "errors": errors}


def audit_smzz(work_game: Path, rel_game: Optional[Path] = None, fonts_root: Path = REPO_ROOT / "traducao") -> Dict[str, Any]:
    en_dir = work_game / "en"
    errors: List[str] = []
    phase6_counts: Dict[str, int] = {"calque": 0, "wooden": 0, "archaic": 0, "total": 0}
    widths, def_ascii, def_var = load_font_widths(fonts_root / "smzz" / "font_widths.json")
    if not widths:
        errors.append("[smzz] Missing or empty font_widths.json (VWF check skipped)")

    # 1. .MSG files (80)
    orig_msgs = {
        k: v
        for k, v in _ci_file_map(work_game, ".msg").items()
        if not k.startswith("en/")
    }
    en_msgs = _ci_file_map(en_dir, ".msg")
    msg_records = 0
    msg_cjk = 0
    msg_high = 0
    msg_empty = 0
    msg_vwf_over = 0
    for rel_l, orig_p in sorted(orig_msgs.items()):
        en_p = en_msgs.get(rel_l)
        if en_p is None:
            errors.append(f"[smzz] Missing EN .MSG: {rel_l}")
            continue
        o_arc = smzz_msg.parse_msg_bytes(orig_p.read_bytes())
        en_raw = en_p.read_bytes()
        e_arc = smzz_msg.parse_msg_bytes(en_raw)
        hi = scan_msg_binary_high_bytes(en_raw)
        if hi < 0:
            errors.append(f"[smzz] Malformed binary .MSG header/offsets in {rel_l}")
        elif hi:
            msg_high += hi
            errors.append(f"[smzz] High bytes ({hi}) in {rel_l}")
        if len(o_arc.groups) != len(e_arc.groups):
            errors.append(f"[smzz] Group count mismatch in {rel_l}: {len(e_arc.groups)} != {len(o_arc.groups)}")
            continue
        for og, eg in zip(o_arc.groups, e_arc.groups):
            if len(og.entries) != len(eg.entries):
                errors.append(f"[smzz] Line count mismatch in {rel_l} g{og.index}")
                continue
            for oe, ee in zip(og.entries, eg.entries):
                msg_records += 1
                if has_cjk(ee.text):
                    msg_cjk += 1
                    errors.append(f"[smzz] CJK in {rel_l}:{ee.key}: {ee.text!r}")
                if oe.text.strip() and not ee.text.strip():
                    msg_empty += 1
                    errors.append(f"[smzz] Empty EN in {rel_l}:{ee.key} (zh={oe.text!r})")
                _record_phase6_hits("smzz", f"{rel_l}:{ee.key}", ee.text, phase6_counts, errors)
                if widths:
                    for ln in ee.text.split("\n"):
                        if measure_vwf_line(ln, widths, def_ascii, def_var) > 297:
                            msg_vwf_over += 1
    if msg_vwf_over:
        errors.append(f"[smzz] VWF overflows (>297px): {msg_vwf_over}")

    # 2. .DAT textual files (40)
    dat_pairs = smzz_dat.discover_text_dat_files(work_game)
    dat_pairs = [(p, sc) for p, sc in dat_pairs if p.relative_to(work_game).parts[0].lower() != "en"]
    en_dats = _ci_file_map(en_dir, ".dat")
    dat_records = 0
    dat_cjk = 0
    dat_high = 0
    dat_empty = 0
    dat_over = 0
    for orig_p, schema in dat_pairs:
        rel_l = orig_p.relative_to(work_game).as_posix().lower()
        en_p = en_dats.get(rel_l)
        if en_p is None:
            errors.append(f"[smzz] Missing EN .DAT: {rel_l}")
            continue
        o_entries = smzz_dat.extract_dat_bytes(orig_p.read_bytes(), schema)
        en_buf = en_p.read_bytes()
        e_entries = smzz_dat.extract_dat_bytes(en_buf, schema)
        if len(o_entries) != len(e_entries):
            errors.append(f"[smzz] DAT record count mismatch in {rel_l}: {len(e_entries)} != {len(o_entries)}")
            continue
        for oe, ee in zip(o_entries, e_entries):
            dat_records += 1
            raw_field = en_buf[ee.offset : ee.offset + ee.slot_bytes].split(b"\x00", 1)[0]
            if any(b >= 0x80 for b in raw_field):
                dat_high += 1
                errors.append(f"[smzz] High byte in {rel_l}:{ee.key}: {raw_field!r}")
            if len(raw_field) > ee.max_bytes:
                dat_over += 1
                errors.append(f"[smzz] Overflow {len(raw_field)}>{ee.max_bytes} in {rel_l}:{ee.key}")
            if has_cjk(ee.text):
                dat_cjk += 1
                errors.append(f"[smzz] CJK in {rel_l}:{ee.key}: {ee.text!r}")
            if oe.text.strip() and not ee.text.strip():
                dat_empty += 1
                errors.append(f"[smzz] Empty EN in {rel_l}:{ee.key} (zh={oe.text!r})")
            _record_phase6_hits("smzz", f"{rel_l}:{ee.key}", ee.text, phase6_counts, errors)

    # 3. EXE strings (47)
    exe_res = _check_exe_json(
        en_dir / "smzz_exe_strings.json",
        work_game / "Sm_win2.exe",
        smzz_exe,
        expected_entries=len(smzz_exe.USER_FACING_EXE_STRINGS),
    )
    errors.extend(f"[smzz] {e}" for e in exe_res["errors"])

    # 4. FMVs (25 .MOV across Movie/ + Magic/, 10 subtitled, 118 cues)
    movs = [p.name for sub in ("Movie", "Magic") if (work_game / sub).is_dir() for p in sorted((work_game / sub).rglob("*.[mM][oO][vV]"))]
    fmv_res = _check_fmv_json(en_dir / "smzz_fmv_subtitles.json", movs, expected_cues=118, expected_sub_movies=10)
    errors.extend(f"[smzz] {e}" for e in fmv_res["errors"])

    # 5. Bucket-A SAF & HD 4x EN
    en_safs = list(en_dir.rglob("*.[sS][aA][fF]"))
    hd_en_dirs = sorted(p.name for p in (en_dir / "hd").iterdir() if p.is_dir()) if (en_dir / "hd").is_dir() else []
    if len(en_safs) < 51:
        errors.append(f"[smzz] EN .SAF count {len(en_safs)} < 51")

    parity = _check_release_parity(work_game, rel_game, "smzz") if rel_game else None
    if parity:
        errors.extend(f"[smzz] {e}" for e in parity["errors"])

    return {
        "slug": "smzz",
        "msg_files": len(orig_msgs),
        "msg_records": msg_records,
        "msg_cjk": msg_cjk,
        "msg_high_bytes": msg_high,
        "msg_empty": msg_empty,
        "msg_vwf_gt_297px": msg_vwf_over,
        "dat_files": len(dat_pairs),
        "dat_records": dat_records,
        "dat_cjk": dat_cjk,
        "dat_high_bytes": dat_high,
        "dat_empty": dat_empty,
        "dat_overflow": dat_over,
        "exe": exe_res,
        "fmv": fmv_res,
        "phase6_style_violations": {
            **phase6_counts,
            "exe": exe_res["phase6_violations"],
            "fmv": fmv_res["phase6_violations"],
            "all_total": phase6_counts["total"] + exe_res["phase6_violations"] + fmv_res["phase6_violations"],
        },
        "bucket_a_saf_en": len(en_safs),
        "hd_4x_en_assets": hd_en_dirs,
        "release_parity": parity,
        "errors": errors,
        "passed": len(errors) == 0,
    }


def audit_ychjl(work_game: Path, rel_game: Optional[Path] = None, fonts_root: Path = REPO_ROOT / "traducao") -> Dict[str, Any]:
    en_dir = work_game / "en"
    errors: List[str] = []
    phase6_counts: Dict[str, int] = {"calque": 0, "wooden": 0, "archaic": 0, "total": 0}
    widths, def_ascii, def_var = load_font_widths(fonts_root / "ychjl" / "font_widths.json")
    if not widths:
        errors.append("[ychjl] Missing or empty font_widths.json (VWF check skipped)")

    # 1. Live .MSG (317 loose + 3 DAT-only)
    sources = ychjl_msg.discover_live_msg_sources(work_game)
    en_msgs = _ci_file_map(en_dir, ".msg")
    en_dat_cache: Dict[str, ychjl_dat.DatVfsArchive] = {}
    msg_records = 0
    msg_cjk = 0
    msg_high = 0
    msg_empty = 0
    msg_vwf_over = 0
    loose_cnt = 0
    dat_only_cnt = 0
    for src in sources:
        o_arc = ychjl_msg.parse_msg_bytes(src.msg_bytes)
        if src.source_kind == "loose":
            loose_cnt += 1
            en_p = en_msgs.get(src.rel_id.lower())
            if en_p is None:
                errors.append(f"[ychjl] Missing EN loose .MSG: {src.rel_id}")
                continue
            en_raw = en_p.read_bytes()
        else:
            dat_only_cnt += 1
            dat_rel_l = (src.dat_rel_path or "").lower()
            if dat_rel_l not in en_dat_cache:
                en_dat_p = en_dir / (src.dat_rel_path or "")
                if not en_dat_p.is_file():
                    errors.append(f"[ychjl] Missing EN Map DAT for {src.rel_id}: {en_dat_p}")
                    continue
                en_dat_cache[dat_rel_l] = ychjl_dat.parse_dat_bytes(en_dat_p.read_bytes())
            mem = en_dat_cache[dat_rel_l].get_file(src.dat_member or "")
            if mem is None:
                errors.append(f"[ychjl] Missing EN DAT-only .MSG member: {src.rel_id}")
                continue
            en_raw = mem.payload
        hi = scan_msg_binary_high_bytes(en_raw)
        if hi < 0:
            errors.append(f"[ychjl] Malformed binary .MSG header/offsets in {src.rel_id}")
        elif hi:
            msg_high += hi
            errors.append(f"[ychjl] High bytes ({hi}) in {src.rel_id}")
        e_arc = ychjl_msg.parse_msg_bytes(en_raw)
        if len(o_arc.groups) != len(e_arc.groups):
            errors.append(f"[ychjl] Group mismatch in {src.rel_id}")
            continue
        for og, eg in zip(o_arc.groups, e_arc.groups):
            if len(og.entries) != len(eg.entries):
                errors.append(f"[ychjl] Line mismatch in {src.rel_id} g{og.index}")
                continue
            for oe, ee in zip(og.entries, eg.entries):
                msg_records += 1
                if has_cjk(ee.text):
                    msg_cjk += 1
                    errors.append(f"[ychjl] CJK in {src.rel_id}:{ee.key}: {ee.text!r}")
                if oe.text.strip() and not ee.text.strip():
                    msg_empty += 1
                    errors.append(f"[ychjl] Empty EN in {src.rel_id}:{ee.key}")
                _record_phase6_hits("ychjl", f"{src.rel_id}:{ee.key}", ee.text, phase6_counts, errors)
                if widths:
                    for ln in ee.text.split("\n"):
                        if measure_vwf_line(ln, widths, def_ascii, def_var) > 600:
                            msg_vwf_over += 1
    if msg_vwf_over:
        errors.append(f"[ychjl] VWF overflows (>600px): {msg_vwf_over}")

    # 2. Namelist.lis (loose + Sys.dat::NAMELIST.LIS)
    lis_cjk = 0
    lis_high = 0
    lis_counts: Dict[str, int] = {}
    orig_lis_p = work_game / "multimedia" / "Sys" / "Namelist.lis"
    en_lis_p = en_dir / "multimedia" / "Sys" / "Namelist.lis"
    orig_sys_dat = ychjl_dat.parse_dat_bytes((work_game / "multimedia" / "Sys" / "Sys.dat").read_bytes())
    en_sys_dat = ychjl_dat.parse_dat_bytes((en_dir / "multimedia" / "Sys" / "Sys.dat").read_bytes())
    for label, raw_b in [
        ("loose_namelist", en_lis_p.read_bytes() if en_lis_p.is_file() else None),
        ("sys_dat_namelist", (en_sys_dat.get_file("NAMELIST.LIS").payload if en_sys_dat.get_file("NAMELIST.LIS") else None)),
    ]:
        if raw_b is None:
            errors.append(f"[ychjl] Missing EN {label}")
            continue
        hi = scan_lis_binary_high_bytes(raw_b)
        if hi < 0:
            errors.append(f"[ychjl] Malformed binary .LIS header/offsets in {label}")
        else:
            lis_high += hi
            if hi:
                errors.append(f"[ychjl] High bytes ({hi}) in {label}")
        arc = ychjl_msg.parse_lis_bytes(raw_b)
        lis_counts[label] = sum(1 for e in arc.entries if e.text.strip())
        for e in arc.entries:
            if has_cjk(e.text):
                lis_cjk += 1
                errors.append(f"[ychjl] CJK in {label}:{e.key}: {e.text!r}")
            _record_phase6_hits("ychjl", f"{label}:{e.key}", e.text, phase6_counts, errors)

    # 3. public/*.ENC user-facing tables + shadow plaintext .DAT check
    pub_dir = work_game / "multimedia" / "public"
    shadow_dats = [
        p.name for p in sorted(pub_dir.iterdir())
        if p.is_file() and p.suffix.lower() == ".dat" and (ychjl_enc.identify_enc_schema(p.name) is not None)
    ] if pub_dir.is_dir() else []
    if shadow_dats:
        errors.append(f"[ychjl] Unexpected plaintext shadow .DAT in public/: {shadow_dats}")

    enc_records = 0
    enc_cjk = 0
    enc_high = 0
    enc_empty = 0
    enc_over = 0
    checked_encs = 0
    for sc in ychjl_enc.ENC_SCHEMAS.values():
        if not sc.user_facing:
            continue
        checked_encs += 1
        orig_p = pub_dir / sc.filename
        en_p = en_dir / "multimedia" / "public" / sc.filename
        if not en_p.is_file():
            errors.append(f"[ychjl] Missing EN public table: {sc.filename}")
            continue
        o_entries = ychjl_enc.extract_enc_bytes(orig_p.read_bytes(), sc)
        en_plain = ychjl_enc.decode_enc_bytes(en_p.read_bytes())
        e_entries = ychjl_enc.extract_enc_bytes(en_p.read_bytes(), sc)
        if len(o_entries) != len(e_entries):
            errors.append(f"[ychjl] ENC record count mismatch in {sc.filename}: {len(e_entries)} != {len(o_entries)}")
            continue
        for oe, ee in zip(o_entries, e_entries):
            enc_records += 1
            raw_field = en_plain[ee.offset : ee.offset + ee.slot_bytes].split(b"\x00", 1)[0]
            if any(b >= 0x80 for b in raw_field):
                enc_high += 1
                errors.append(f"[ychjl] High byte in {sc.filename}:{ee.key}")
            if len(raw_field) > ee.max_bytes:
                enc_over += 1
                errors.append(f"[ychjl] Overflow in {sc.filename}:{ee.key}")
            if has_cjk(ee.text):
                enc_cjk += 1
                errors.append(f"[ychjl] CJK in {sc.filename}:{ee.key}: {ee.text!r}")
            if oe.text.strip() and not ee.text.strip():
                enc_empty += 1
                errors.append(f"[ychjl] Empty EN in {sc.filename}:{ee.key}")
            _record_phase6_hits("ychjl", f"{sc.filename}:{ee.key}", ee.text, phase6_counts, errors)

    # 4. EXE strings (20)
    exe_res = _check_exe_json(
        en_dir / "ychjl_exe_strings.json",
        work_game / "exe" / "RPG.exe",
        ychjl_exe,
        expected_entries=len(ychjl_exe.USER_FACING_EXE_STRINGS),
    )
    errors.extend(f"[ychjl] {e}" for e in exe_res["errors"])

    # 5. FMVs (10 .Dat, 7 subtitled, 80 cues)
    movs = [p.name for p in sorted((work_game / "multimedia" / "Mov").glob("*.[dD][aA][tT]"))] if (work_game / "multimedia" / "Mov").is_dir() else []
    fmv_res = _check_fmv_json(en_dir / "ychjl_fmv_subtitles.json", movs, expected_cues=80, expected_sub_movies=7)
    errors.extend(f"[ychjl] {e}" for e in fmv_res["errors"])

    # 6. NewGame.TSF & MPMP*.SCI audit
    tsf_orig = _inspect_tsf_cjk(work_game / "multimedia" / "save" / "NewGame.TSF")
    tsf_en = _inspect_tsf_cjk(en_dir / "multimedia" / "save" / "NewGame.TSF")
    if not tsf_en["exists"]:
        errors.append("[ychjl] Missing EN overlay multimedia/save/NewGame.TSF")
    elif tsf_en["title_raw_cjk"] or tsf_en["party_cjk_slots"]:
        errors.append(
            f"[ychjl] CJK remaining in EN NewGame.TSF: title_cjk={tsf_en['title_raw_cjk']} slots={len(tsf_en['party_cjk_slots'])}"
        )
    mpmp_cjk_recs = 0
    mpmp_total_recs = 0
    map_dir = work_game / "multimedia" / "Map"
    if map_dir.is_dir():
        for dp in sorted(map_dir.iterdir()):
            if not (dp.is_file() and dp.suffix.lower() == ".dat"):
                continue
            raw_d = dp.read_bytes()
            if not ychjl_dat.is_vfs_dat_bytes(raw_d):
                continue
            arch = ychjl_dat.parse_dat_bytes(raw_d)
            for e in arch.iter_files():
                if e.name.lower().startswith("mpmp") and e.name.lower().endswith(".sci") and len(e.payload) % 1139 == 0:
                    for k in range(len(e.payload) // 1139):
                        mpmp_total_recs += 1
                        lbl = e.payload[k * 1139 + 1 : k * 1139 + 0x61].split(b"\x00", 1)[0].decode("cp950", errors="replace")
                        if has_cjk(lbl):
                            mpmp_cjk_recs += 1

    # 7. Bucket-A SF2 count & HD 4x EN
    orig_md = ychjl_dat.parse_dat_bytes((work_game / "multimedia" / "MenusDir.DAT").read_bytes())
    en_md = ychjl_dat.parse_dat_bytes((en_dir / "multimedia" / "MenusDir.DAT").read_bytes())
    md_mod = sum(1 for e in orig_md.iter_files() if (ee := en_md.get_file(e.rel_path)) and ee.payload != e.payload)
    orig_id = ychjl_dat.parse_dat_bytes((work_game / "multimedia" / "fight" / "ItfDir.DAT").read_bytes())
    en_id = ychjl_dat.parse_dat_bytes((en_dir / "multimedia" / "fight" / "ItfDir.DAT").read_bytes())
    id_mod = sum(1 for e in orig_id.iter_files() if (ee := en_id.get_file(e.rel_path)) and ee.payload != e.payload)
    loose_men4010 = (en_dir / "multimedia" / "menus" / "men4010.SF2").is_file()
    sys_fyesno = (
        orig_sys_dat.get_file("F-YESNO.SF2") is not None
        and en_sys_dat.get_file("F-YESNO.SF2") is not None
        and orig_sys_dat.get_file("F-YESNO.SF2").payload != en_sys_dat.get_file("F-YESNO.SF2").payload
    )
    bucket_a_total = md_mod + id_mod + int(loose_men4010) + int(sys_fyesno)
    if bucket_a_total < 81:
        errors.append(f"[ychjl] Bucket-A modified .SF2 count {bucket_a_total} < 81")
    hd_en_dirs = sorted(p.name for p in (work_game / "hd" / "sf2_en").iterdir() if p.is_dir()) if (work_game / "hd" / "sf2_en").is_dir() else []

    parity = _check_release_parity(work_game, rel_game, "ychjl") if rel_game else None
    if parity:
        errors.extend(f"[ychjl] {e}" for e in parity["errors"])

    return {
        "slug": "ychjl",
        "msg_loose": loose_cnt,
        "msg_dat_only": dat_only_cnt,
        "msg_records": msg_records,
        "msg_cjk": msg_cjk,
        "msg_high_bytes": msg_high,
        "msg_empty": msg_empty,
        "msg_vwf_gt_600px": msg_vwf_over,
        "namelist_counts": lis_counts,
        "namelist_cjk": lis_cjk,
        "namelist_high_bytes": lis_high,
        "public_shadow_dats": shadow_dats,
        "enc_tables": checked_encs,
        "enc_records": enc_records,
        "enc_cjk": enc_cjk,
        "enc_high_bytes": enc_high,
        "enc_empty": enc_empty,
        "enc_overflow": enc_over,
        "exe": exe_res,
        "fmv": fmv_res,
        "phase6_style_violations": {
            **phase6_counts,
            "exe": exe_res["phase6_violations"],
            "fmv": fmv_res["phase6_violations"],
            "all_total": phase6_counts["total"] + exe_res["phase6_violations"] + fmv_res["phase6_violations"],
        },
        "newgame_tsf_orig": tsf_orig,
        "newgame_tsf_en": tsf_en,
        "mpmp_sci_total_records": mpmp_total_recs,
        "mpmp_sci_cjk_labels": mpmp_cjk_recs,
        "bucket_a_sf2_en": {
            "menusdir_modified": md_mod,
            "men4010_loose": loose_men4010,
            "itfdir_modified": id_mod,
            "sys_fyesno_modified": sys_fyesno,
            "total": bucket_a_total,
        },
        "hd_4x_en_assets": hd_en_dirs,
        "release_parity": parity,
        "errors": errors,
        "passed": len(errors) == 0,
    }


def audit_hsj(work_game: Path, rel_game: Optional[Path] = None, fonts_root: Path = REPO_ROOT / "traducao") -> Dict[str, Any]:
    en_dir = work_game / "en"
    errors: List[str] = []
    phase6_counts: Dict[str, int] = {"calque": 0, "wooden": 0, "archaic": 0, "total": 0}
    widths, def_ascii, def_var = load_font_widths(fonts_root / "hsj" / "font_widths.json")
    if not widths:
        errors.append("[hsj] Missing or empty font_widths.json (VWF check skipped)")

    # 1. Loose 225 Mp*.msg + Dat.dat::MP*.MSG (excluding dev stubs TEST.MSG/TEST1.MSG, reported separately)
    loose_dir = work_game / "Multimedia" / "Map" / "Dat"
    en_loose_dir = en_dir / "Multimedia" / "Map" / "Dat"
    orig_loose = {p.name.lower(): p for p in sorted(loose_dir.glob("*.[mM][sS][gG]"))}
    en_loose = {p.name.lower(): p for p in sorted(en_loose_dir.glob("*.[mM][sS][gG]"))} if en_loose_dir.is_dir() else {}
    orig_dd = hsj_dat.parse_dat_bytes((loose_dir / "Dat.dat").read_bytes())
    en_dd = hsj_dat.parse_dat_bytes((en_loose_dir / "Dat.dat").read_bytes())

    msg_records = 0
    msg_cjk = 0
    msg_high = 0
    msg_empty = 0
    msg_vwf_over = 0
    dat_gameplay_checked = 0
    dev_stubs: List[str] = []
    for name_l, orig_p in sorted(orig_loose.items()):
        en_p = en_loose.get(name_l)
        if en_p is None:
            errors.append(f"[hsj] Missing EN loose .MSG: {orig_p.name}")
            continue
        o_arc = hsj_msg.parse_msg_bytes(orig_p.read_bytes())
        en_raw = en_p.read_bytes()
        e_arc = hsj_msg.parse_msg_bytes(en_raw)
        hi = scan_msg_binary_high_bytes(en_raw)
        if hi < 0:
            errors.append(f"[hsj] Malformed binary .MSG header/offsets in loose {orig_p.name}")
        elif hi:
            msg_high += hi
            errors.append(f"[hsj] High bytes ({hi}) in loose {orig_p.name}")
        if len(o_arc.groups) != len(e_arc.groups):
            errors.append(f"[hsj] Group count mismatch in {orig_p.name}: {len(e_arc.groups)} != {len(o_arc.groups)}")
            continue
        for og, eg in zip(o_arc.groups, e_arc.groups):
            if len(og.entries) != len(eg.entries):
                errors.append(f"[hsj] Line count mismatch in {orig_p.name} g{og.index}")
                continue
            for oe, ee in zip(og.entries, eg.entries):
                msg_records += 1
                if has_cjk(ee.text):
                    msg_cjk += 1
                    errors.append(f"[hsj] CJK in {orig_p.name}:{ee.key}: {ee.text!r}")
                if oe.text.strip() and not ee.text.strip():
                    msg_empty += 1
                    errors.append(f"[hsj] Empty EN in {orig_p.name}:{ee.key}")
                _record_phase6_hits("hsj", f"{orig_p.name}:{ee.key}", ee.text, phase6_counts, errors)
                if widths:
                    for ln in ee.text.split("\n"):
                        if measure_vwf_line(ln, widths, def_ascii, def_var) > 600:
                            msg_vwf_over += 1
    if msg_vwf_over:
        errors.append(f"[hsj] VWF overflows (>600px): {msg_vwf_over}")

    for e in orig_dd.iter_files():
        if not e.name.lower().endswith(".msg"):
            continue
        if e.name.lower() in hsj_msg.DEV_TEST_MSG_NAMES:
            dev_stubs.append(e.name)
            continue
        ee = en_dd.get_file(e.rel_path)
        if ee is None:
            errors.append(f"[hsj] Missing Dat.dat EN member: {e.name}")
            continue
        dat_gameplay_checked += 1
        hi = scan_msg_binary_high_bytes(ee.payload)
        if hi < 0:
            errors.append(f"[hsj] Malformed binary .MSG header/offsets in Dat.dat::{e.name}")
        elif hi:
            msg_high += hi
            errors.append(f"[hsj] High bytes ({hi}) in Dat.dat::{e.name}")
        en_loose_p = en_loose.get(e.name.lower())
        if en_loose_p is not None:
            if ee.payload != en_loose_p.read_bytes():
                errors.append(f"[hsj] Dat.dat::{e.name} differs from loose EN {en_loose_p.name}")
        else:
            d_arc = hsj_msg.parse_msg_bytes(ee.payload)
            o_d_arc = hsj_msg.parse_msg_bytes(e.payload)
            if len(d_arc.groups) != len(o_d_arc.groups):
                errors.append(f"[hsj] Group mismatch in Dat.dat::{e.name}")
                continue
            for og, dg in zip(o_d_arc.groups, d_arc.groups):
                if len(og.entries) != len(dg.entries):
                    errors.append(f"[hsj] Line mismatch in Dat.dat::{e.name} g{og.index}")
                    continue
                for oe, de in zip(og.entries, dg.entries):
                    if has_cjk(de.text):
                        msg_cjk += 1
                        errors.append(f"[hsj] CJK in Dat.dat::{e.name}:{de.key}: {de.text!r}")
                    if oe.text.strip() and not de.text.strip():
                        msg_empty += 1
                        errors.append(f"[hsj] Empty EN in Dat.dat::{e.name}:{de.key}")
                    _record_phase6_hits("hsj", f"Dat.dat::{e.name}:{de.key}", de.text, phase6_counts, errors)

    # 2. Sys.DAT::NAMELIST.LIS & PROMPT.LST
    orig_sys = hsj_dat.parse_dat_bytes((work_game / "Multimedia" / "Sys" / "Sys.DAT").read_bytes())
    en_sys = hsj_dat.parse_dat_bytes((en_dir / "Multimedia" / "Sys" / "Sys.DAT").read_bytes())
    sys_counts: Dict[str, int] = {}
    sys_cjk = 0
    sys_high = 0
    for mem_name in ("NAMELIST.LIS", "PROMPT.LST"):
        em = en_sys.get_file(mem_name)
        if em is None:
            errors.append(f"[hsj] Missing EN Sys.DAT::{mem_name}")
            continue
        hi = scan_lis_binary_high_bytes(em.payload)
        if hi < 0:
            errors.append(f"[hsj] Malformed binary .LIS/.LST header/offsets in Sys.DAT::{mem_name}")
        else:
            sys_high += hi
            if hi:
                errors.append(f"[hsj] High bytes ({hi}) in Sys.DAT::{mem_name}")
        arc = hsj_msg.parse_lis_bytes(em.payload)
        sys_counts[mem_name] = sum(1 for x in arc.entries if x.text.strip())
        for x in arc.entries:
            if has_cjk(x.text):
                sys_cjk += 1
                errors.append(f"[hsj] CJK in Sys.DAT::{mem_name}:{x.key}: {x.text!r}")
            _record_phase6_hits("hsj", f"Sys.DAT::{mem_name}:{x.key}", x.text, phase6_counts, errors)

    # 3. 5 Public/*.DAT/.ENC pairs
    enc_records = 0
    enc_cjk = 0
    enc_high = 0
    enc_empty = 0
    enc_desync = 0
    checked_pairs = 0
    for sc in hsj_enc.ENC_SCHEMAS.values():
        if not sc.user_facing:
            continue
        checked_pairs += 1
        orig_enc_p = work_game / "Multimedia" / "public" / sc.filename
        en_enc_p = en_dir / "Multimedia" / "public" / sc.filename
        en_dat_p = en_dir / "Multimedia" / "public" / sc.dat_filename
        if not en_enc_p.is_file() or not en_dat_p.is_file():
            errors.append(f"[hsj] Missing EN public pair: {sc.filename}/{sc.dat_filename}")
            continue
        en_enc_raw = en_enc_p.read_bytes()
        en_dat_raw = en_dat_p.read_bytes()
        if hsj_enc.decode_enc_bytes(en_enc_raw) != en_dat_raw:
            enc_desync += 1
            errors.append(f"[hsj] Desync between EN {sc.filename} and {sc.dat_filename}")
        o_entries = hsj_enc.extract_enc_bytes(orig_enc_p.read_bytes(), sc)
        e_entries = hsj_enc.extract_plain_table_bytes(en_dat_raw, sc)
        if len(o_entries) != len(e_entries):
            errors.append(f"[hsj] ENC/DAT record count mismatch in {sc.dat_filename}: {len(e_entries)} != {len(o_entries)}")
            continue
        for oe, ee in zip(o_entries, e_entries):
            enc_records += 1
            raw_field = en_dat_raw[ee.offset : ee.offset + ee.slot_bytes].split(b"\x00", 1)[0]
            if len(raw_field) > ee.max_bytes:
                errors.append(f"[hsj] Overflow {len(raw_field)}>{ee.max_bytes} in {sc.dat_filename}:{ee.key}")
            if any(b >= 0x80 for b in raw_field):
                enc_high += 1
                errors.append(f"[hsj] High byte in {sc.dat_filename}:{ee.key}")
            if has_cjk(ee.text):
                enc_cjk += 1
                errors.append(f"[hsj] CJK in {sc.dat_filename}:{ee.key}: {ee.text!r}")
            if oe.text.strip() and not ee.text.strip():
                enc_empty += 1
                errors.append(f"[hsj] Empty EN in {sc.dat_filename}:{ee.key}")
            _record_phase6_hits("hsj", f"{sc.dat_filename}:{ee.key}", ee.text, phase6_counts, errors)

    # 4. FMVs (12 .dat, 9 subtitled, 125 cues)
    movs = [p.name for p in sorted((work_game / "Multimedia" / "Mov").glob("*.[dD][aA][tT]"))] if (work_game / "Multimedia" / "Mov").is_dir() else []
    fmv_res = _check_fmv_json(en_dir / "hsj_fmv_subtitles.json", movs, expected_cues=125, expected_sub_movies=9)
    errors.extend(f"[hsj] {e}" for e in fmv_res["errors"])

    # 5. NewGame.TSF inspection
    tsf_orig = _inspect_tsf_cjk(work_game / "Multimedia" / "Save" / "NewGame.TSF")

    # 6. Bucket-A SF2 (68) & HD 4x EN (6)
    orig_md = hsj_dat.parse_dat_bytes((work_game / "Multimedia" / "menusdir.DAT").read_bytes())
    en_md = hsj_dat.parse_dat_bytes((en_dir / "Multimedia" / "menusdir.DAT").read_bytes())
    md_mod = sum(1 for e in orig_md.iter_files() if (ee := en_md.get_file(e.rel_path)) and ee.payload != e.payload)
    loose_menus = sorted((en_dir / "Multimedia" / "menus").glob("*.[sS][fF]2")) if (en_dir / "Multimedia" / "menus").is_dir() else []
    for lp in loose_menus:
        orig_lp = work_game / "Multimedia" / "menus" / lp.name
        l_raw = lp.read_bytes()
        if orig_lp.is_file() and l_raw == orig_lp.read_bytes():
            errors.append(f"[hsj] Loose menu .SF2 unchanged vs ZH: {lp.name}")
        md_ent = en_md.get_file(lp.name)
        if md_ent is None or md_ent.payload != l_raw:
            errors.append(f"[hsj] Loose menu .SF2 does not mirror menusdir.DAT: {lp.name}")
    loose_itf = sorted((en_dir / "Multimedia" / "Fight" / "Itf").glob("*.[sS][fF]2")) if (en_dir / "Multimedia" / "Fight" / "Itf").is_dir() else []
    for lp in loose_itf:
        orig_lp = work_game / "Multimedia" / "Fight" / "Itf" / lp.name
        if orig_lp.is_file() and lp.read_bytes() == orig_lp.read_bytes():
            errors.append(f"[hsj] Loose Fight/Itf .SF2 unchanged vs ZH: {lp.name}")
    loose_menus_cnt = len(loose_menus)
    itf_cnt = len(loose_itf)
    sys_fyesno = (
        orig_sys.get_file("F-YESNO.SF2") is not None
        and en_sys.get_file("F-YESNO.SF2") is not None
        and orig_sys.get_file("F-YESNO.SF2").payload != en_sys.get_file("F-YESNO.SF2").payload
    )
    bucket_a_total = md_mod + loose_menus_cnt + itf_cnt + int(sys_fyesno)
    if bucket_a_total < 68:
        errors.append(f"[hsj] Bucket-A modified .SF2 count {bucket_a_total} < 68")
    hd_en_dirs = sorted(p.name for p in (work_game / "hd" / "sf2_en").iterdir() if p.is_dir()) if (work_game / "hd" / "sf2_en").is_dir() else []

    parity = _check_release_parity(work_game, rel_game, "hsj") if rel_game else None
    if parity:
        errors.extend(f"[hsj] {e}" for e in parity["errors"])

    return {
        "slug": "hsj",
        "msg_loose_files": len(orig_loose),
        "msg_dat_gameplay_files": dat_gameplay_checked,
        "msg_dat_dev_stubs": sorted(dev_stubs),
        "msg_records": msg_records,
        "msg_cjk": msg_cjk,
        "msg_high_bytes": msg_high,
        "msg_empty": msg_empty,
        "msg_vwf_gt_600px": msg_vwf_over,
        "sys_tables": sys_counts,
        "sys_cjk": sys_cjk,
        "sys_high_bytes": sys_high,
        "public_pairs": checked_pairs,
        "enc_records": enc_records,
        "enc_cjk": enc_cjk,
        "enc_high_bytes": enc_high,
        "enc_empty": enc_empty,
        "enc_desync": enc_desync,
        "fmv": fmv_res,
        "phase6_style_violations": {
            **phase6_counts,
            "fmv": fmv_res["phase6_violations"],
            "all_total": phase6_counts["total"] + fmv_res["phase6_violations"],
        },
        "newgame_tsf_orig": tsf_orig,
        "bucket_a_sf2_en": {
            "menusdir_modified": md_mod,
            "menus_loose": loose_menus_cnt,
            "fight_itf": itf_cnt,
            "sys_fyesno_modified": sys_fyesno,
            "total": bucket_a_total,
        },
        "hd_4x_en_assets": hd_en_dirs,
        "release_parity": parity,
        "errors": errors,
        "passed": len(errors) == 0,
    }


def run_trilogy_audit(
    work_root: Path = REPO_ROOT / "work",
    release_root: Optional[Path] = REPO_ROOT / "Release",
    slugs: Sequence[str] = ("smzz", "ychjl", "hsj"),
) -> Dict[str, Any]:
    fns = {"smzz": audit_smzz, "ychjl": audit_ychjl, "hsj": audit_hsj}
    results: Dict[str, Any] = {}
    all_ok = True
    for slug in slugs:
        rel_dir = (release_root / GAME_SPECS[slug].folder_name) if release_root else None
        r = fns[slug](work_root / slug / "game", rel_dir)
        results[slug] = r
        all_ok = all_ok and r["passed"]
    return {"all_passed": all_ok, "games": results}


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Forensic L10N & asset audit for Tiandi Jie trilogy.")
    ap.add_argument("--work-root", type=Path, default=REPO_ROOT / "work")
    ap.add_argument("--release-root", type=Path, default=REPO_ROOT / "Release")
    ap.add_argument("--no-release", action="store_true")
    ap.add_argument("--games", nargs="+", choices=("smzz", "ychjl", "hsj"), default=("smzz", "ychjl", "hsj"))
    ap.add_argument("--out-json", type=Path, default=None)
    args = ap.parse_args(argv)

    rep = run_trilogy_audit(
        work_root=args.work_root,
        release_root=None if args.no_release else args.release_root,
        slugs=args.games,
    )
    if args.out_json is not None:
        args.out_json.parent.mkdir(parents=True, exist_ok=True)
        tmp = args.out_json.with_suffix(args.out_json.suffix + ".tmp")
        try:
            tmp.write_text(json.dumps(rep, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            os.replace(tmp, args.out_json)
        except BaseException:
            tmp.unlink(missing_ok=True)
            raise

    for slug, info in rep["games"].items():
        status = "PASS" if info["passed"] else f"FAIL ({len(info['errors'])} errors)"
        print(f"[{slug}] {status}")
        for err in info["errors"][:20]:
            print(f"  - {err}")
    return 0 if rep["all_passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
