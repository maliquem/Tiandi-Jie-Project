"""Deterministic headless multi-screen QA capture harness for hsj (2002 v1.06E).

Pure Python stdlib (no numpy / PIL): launches strictly `work/hsj/game/Exe/HsjNative.exe`
with `--headless --lang=en --hd-2d=1 --widescreen=1 --qa-dump --qa-exit-after-dumps=1`
(zero visible window, zero audio, NEVER executes Rpg.exe or protect.dll), terminates
only its exact child PID on timeout/error, guards `Multimedia/Save/Save01.TSF` with
atomic backup/restore, validates PNG IHDR + decoded pixels + `RQABUF01` + `manifest.json`,
and captures 16 representative 1920x1080 scenes across all 6 visual families plus CRT smokes.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import struct
import subprocess
import time
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_GAME_DIR_CANDIDATES = (
    REPO_ROOT / "work" / "hsj" / "game",
    Path(r"C:\src\Tiandi Jie Project-hsj\work\hsj\game"),
)
DEFAULT_OUT_DIR = REPO_ROOT / "work" / "hsj" / "_diag" / "qa_phase5_full"

# Exact hsj NewGame.TSF offsets (verified in runtime/hsj/src/native/campaign_state.h)
TSF_MIN_SIZE = 0xE200
TSF_TITLE_OFFSET = 0x0000
TSF_TITLE_LEN = 20
TSF_MAP_OFFSET = 0xE0B1
TSF_MAP_SLOT_LEN = 0xE0E3 - 0xE0B1  # 50 bytes before pos/dir at 0xE0E3

PNG_SIG = b"\x89PNG\r\n\x1a\n"
RQABUF_MAGIC = b"RQABUF01"
RQABUF_HEADER_BYTES = 64

FORBIDDEN_EXECUTABLES = frozenset({"rpg.exe", "rpg_sforce_orig.exe", "protect.dll"})


def resolve_default_game_dir() -> Path:
    for cand in DEFAULT_GAME_DIR_CANDIDATES:
        if (cand / "Exe" / "HsjNative.exe").is_file():
            return cand
    return DEFAULT_GAME_DIR_CANDIDATES[0]


def write_bytes_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def write_json_atomic(path: Path, obj: object) -> None:
    write_bytes_atomic(path, (json.dumps(obj, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))


def build_synthetic_tsf(
    base_tsf_bytes: bytes,
    *,
    place_label: str = "Wuxin Inn",
    map_sci: Optional[str] = None,
) -> bytes:
    """Clone `NewGame.TSF` with a clean ASCII location label (and optional map `.SCI` override)."""
    if len(base_tsf_bytes) < TSF_MIN_SIZE:
        raise ValueError(f"base_tsf_bytes too short ({len(base_tsf_bytes)} < {TSF_MIN_SIZE})")
    buf = bytearray(base_tsf_bytes)
    enc_place = place_label.encode("ascii", errors="ignore")[: TSF_TITLE_LEN - 1] + b"\x00"
    buf[TSF_TITLE_OFFSET : TSF_TITLE_OFFSET + TSF_TITLE_LEN] = enc_place.ljust(TSF_TITLE_LEN, b"\x00")
    if map_sci is not None:
        enc_map = map_sci.encode("ascii") + b"\x00"
        if len(enc_map) > TSF_MAP_SLOT_LEN:
            raise ValueError(f"map_sci too long ({len(enc_map)} > {TSF_MAP_SLOT_LEN}): {map_sci!r}")
        buf[TSF_MAP_OFFSET : TSF_MAP_OFFSET + TSF_MAP_SLOT_LEN] = enc_map.ljust(TSF_MAP_SLOT_LEN, b"\x00")
    return bytes(buf)


class SaveBackupGuard:
    """Context manager guaranteeing atomic backup & restoration of temporary save slots."""

    def __init__(self, game_dir: Path, slots: Sequence[str] = ("Save01.TSF",)) -> None:
        self.save_dir = game_dir / "Multimedia" / "Save"
        self._targets = [self.save_dir / s for s in slots]
        self._backups: Dict[Path, Optional[bytes]] = {}

    def __enter__(self) -> "SaveBackupGuard":
        for p in self._targets:
            self._backups[p] = p.read_bytes() if p.is_file() else None
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        for p, orig in self._backups.items():
            if orig is None:
                p.unlink(missing_ok=True)
            else:
                write_bytes_atomic(p, orig)


def read_png_ihdr(png_path: Path) -> Dict[str, int]:
    """Parse PNG signature and IHDR chunk using pure Python stdlib."""
    data = png_path.read_bytes()
    if len(data) < 33 or data[:8] != PNG_SIG:
        raise ValueError(f"Invalid PNG signature: {png_path}")
    length, ctype = struct.unpack_from(">I4s", data, 8)
    if ctype != b"IHDR" or length != 13:
        raise ValueError(f"Invalid PNG IHDR chunk in {png_path}")
    width, height, bit_depth, color_type, compression, filter_method, interlace = struct.unpack_from(
        ">IIBBBBB", data, 16
    )
    return {
        "width": int(width),
        "height": int(height),
        "bit_depth": int(bit_depth),
        "color_type": int(color_type),
        "compression": int(compression),
        "filter_method": int(filter_method),
        "interlace": int(interlace),
    }


def is_complete_png(p: Path) -> bool:
    try:
        sz = p.stat().st_size
        if sz < 45:
            return False
        with p.open("rb") as f:
            sig = f.read(8)
            if sig != PNG_SIG:
                return False
            f.seek(sz - 12)
            tail = f.read(12)
        return tail[4:8] == b"IEND"
    except OSError:
        return False


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _decode_png_pixels(png_path: Path) -> Tuple[int, int, int, bytes]:
    """Decode non-interlaced 8-bit RGB/RGBA PNG into raw top-down scanline bytes (pure stdlib)."""
    data = png_path.read_bytes()
    if len(data) < 33 or data[:8] != PNG_SIG:
        raise ValueError(f"Invalid PNG signature: {png_path}")

    pos = 8
    width = height = bit_depth = color_type = interlace = 0
    idat_parts: List[bytes] = []
    saw_ihdr = False
    saw_iend = False

    while pos + 12 <= len(data):
        length, ctype = struct.unpack_from(">I4s", data, pos)
        pos += 8
        if pos + length + 4 > len(data):
            raise ValueError(f"Truncated PNG chunk {ctype!r} in {png_path}")
        payload = data[pos : pos + length]
        pos += length + 4  # skip CRC
        if ctype == b"IHDR":
            if length != 13:
                raise ValueError(f"Malformed IHDR in {png_path}")
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack_from(">IIBBBBB", payload, 0)
            saw_ihdr = True
        elif ctype == b"IDAT":
            idat_parts.append(payload)
        elif ctype == b"IEND":
            saw_iend = True
            break

    if not saw_ihdr or not saw_iend or not idat_parts:
        raise ValueError(f"Missing PNG chunks in {png_path}")
    if bit_depth != 8 or color_type not in (2, 6) or interlace != 0:
        raise ValueError(f"Unsupported PNG format (bit={bit_depth}, type={color_type}, interlace={interlace})")

    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    expected_len = height * (stride + 1)
    if len(raw) < expected_len:
        raise ValueError(f"Decompressed IDAT too short ({len(raw)} < {expected_len})")

    out = bytearray(height * stride)
    row_stride = stride + 1
    prev_row = bytes(stride)
    for y in range(height):
        row_off = y * row_stride
        ftype = raw[row_off]
        src = raw[row_off + 1 : row_off + 1 + stride]
        dst_off = y * stride
        if ftype == 0:
            out[dst_off : dst_off + stride] = src
        elif ftype == 1:
            row = bytearray(src)
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
            out[dst_off : dst_off + stride] = row
        elif ftype == 2:
            row = bytearray(src)
            for i in range(stride):
                row[i] = (row[i] + prev_row[i]) & 0xFF
            out[dst_off : dst_off + stride] = row
        elif ftype == 3:
            row = bytearray(src)
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev_row[i]) >> 1)) & 0xFF
            out[dst_off : dst_off + stride] = row
        elif ftype == 4:
            row = bytearray(src)
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev_row[i]
                up_left = prev_row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth_predictor(left, up, up_left)) & 0xFF
            out[dst_off : dst_off + stride] = row
        else:
            raise ValueError(f"Unsupported PNG filter {ftype} in {png_path}")
        prev_row = out[dst_off : dst_off + stride]
    return width, height, bpp, bytes(out)


def _compute_pixel_metrics(
    raw_bytes: bytes,
    width: int,
    height: int,
    row_pitch: int,
    bpp: int,
    *,
    is_bgra: bool,
) -> Dict[str, Any]:
    """Sample pixel buffer to compute brightness, variance, and pillarbox vs 16:9 side-bar luma."""
    step_y = 1 if height <= 256 else 4
    step_x = 1 if width <= 256 else 2
    bar_w = 200 if width >= 1920 else max(1, width // 10)
    ctr_pad = 240 if width >= 1920 else max(1, width // 8)
    right_start = max(0, width - bar_w)
    ctr_right = max(ctr_pad + 1, width - ctr_pad)

    total_n = 0
    luma_sum = 0.0
    luma_sq_sum = 0.0
    nonblack_n = 0

    left_sum = 0.0
    left_n = 0
    left_max = 0

    right_sum = 0.0
    right_n = 0
    right_max = 0

    center_sum = 0.0
    center_n = 0

    r_idx, g_idx, b_idx = (2, 1, 0) if is_bgra else (0, 1, 2)

    for y in range(0, height, step_y):
        row_off = y * row_pitch
        for x in range(0, width, step_x):
            px_off = row_off + x * bpp
            c0 = raw_bytes[px_off + r_idx]
            c1 = raw_bytes[px_off + g_idx]
            c2 = raw_bytes[px_off + b_idx]
            luma = (c0 + c1 + c2) / 3.0
            cmax = c0 if c0 >= c1 and c0 >= c2 else (c1 if c1 >= c2 else c2)

            total_n += 1
            luma_sum += luma
            luma_sq_sum += luma * luma
            if luma > 8.0:
                nonblack_n += 1

            if x < bar_w:
                left_sum += luma
                left_n += 1
                if cmax > left_max:
                    left_max = cmax
            elif x >= right_start:
                right_sum += luma
                right_n += 1
                if cmax > right_max:
                    right_max = cmax

            if ctr_pad <= x < ctr_right:
                center_sum += luma
                center_n += 1

    mean_luma = (luma_sum / total_n) if total_n else 0.0
    var = max(0.0, (luma_sq_sum / total_n) - (mean_luma * mean_luma)) if total_n else 0.0
    stddev = math.sqrt(var)
    left_luma = (left_sum / left_n) if left_n else 0.0
    right_luma = (right_sum / right_n) if right_n else 0.0
    center_luma = (center_sum / center_n) if center_n else mean_luma
    nonblack_ratio = (nonblack_n / total_n) if total_n else 0.0

    is_1080p = bool(width == 1920 and height == 1080)
    return {
        "width": width,
        "height": height,
        "is_1080p": is_1080p,
        "mean_luma": round(mean_luma, 2),
        "luma_variance": round(var, 2),
        "luma_stddev": round(stddev, 2),
        "has_nonblack_variance": bool(stddev > 1.0 and nonblack_ratio > 0.01),
        "nonblack_ratio": round(nonblack_ratio, 4),
        "left_bar_luma": round(left_luma, 2),
        "right_bar_luma": round(right_luma, 2),
        "left_bar_max": int(left_max),
        "right_bar_max": int(right_max),
        "center_luma": round(center_luma, 2),
        "is_widescreen_16_9": bool(is_1080p and left_luma > 5.0 and right_luma > 5.0),
        "is_exact_4_3_pillarbox": bool(is_1080p and left_max == 0 and right_max == 0),
    }


def frame_stats(png_path: Path) -> Dict[str, Any]:
    """Decode PNG via pure Python stdlib and compute pillarbox / widescreen / variance metrics."""
    ihdr = read_png_ihdr(png_path)
    width, height, bpp, pixels = _decode_png_pixels(png_path)
    if width != ihdr["width"] or height != ihdr["height"]:
        raise ValueError(f"IHDR mismatch in {png_path}")
    return _compute_pixel_metrics(pixels, width, height, width * bpp, bpp, is_bgra=False)


def inspect_rqabuf(rqabuf_path: Path) -> Dict[str, Any]:
    """Validate RQABUF01 header + raw pixel payload and compute pixel/bar luminance stats."""
    data = rqabuf_path.read_bytes()
    if len(data) < RQABUF_HEADER_BYTES:
        raise ValueError(f"RQABUF01 file too short ({len(data)} B): {rqabuf_path}")
    magic, width, height, row_pitch, fmt, semantic, frame_index, scale_factor = struct.unpack_from(
        "<8sIIIHHIf", data, 0
    )
    if magic != RQABUF_MAGIC:
        raise ValueError(f"Invalid RQABUF01 magic {magic!r} in {rqabuf_path}")
    flags, _reserved, payload_bytes = struct.unpack_from("<IIQ", data, 40)
    if width == 0 or height == 0:
        raise ValueError(f"Invalid RQABUF01 dimensions {width}x{height} in {rqabuf_path}")
    if fmt not in (1, 2):
        raise ValueError(f"Unsupported RQABUF01 pixel format {fmt} in {rqabuf_path}")
    if row_pitch < width * 4:
        raise ValueError(f"Invalid RQABUF01 row_pitch {row_pitch} < {width * 4} in {rqabuf_path}")
    expected_min = row_pitch * height
    if payload_bytes < expected_min or len(data) < RQABUF_HEADER_BYTES + payload_bytes:
        raise ValueError(f"Truncated RQABUF01 payload in {rqabuf_path}")

    metrics = _compute_pixel_metrics(
        data[RQABUF_HEADER_BYTES : RQABUF_HEADER_BYTES + payload_bytes],
        int(width),
        int(height),
        int(row_pitch),
        4,
        is_bgra=(fmt == 2),
    )
    metrics.update(
        {
            "magic": magic.decode("ascii"),
            "pixel_format": "rgba8" if fmt == 1 else "bgra8",
            "semantic": "final" if semantic == 7 else ("native_1x" if semantic == 8 else str(semantic)),
            "frame_index": int(frame_index),
            "scale_factor": round(float(scale_factor), 3),
            "flags": int(flags),
            "payload_bytes": int(payload_bytes),
        }
    )
    return metrics


def validate_dump_manifest(manifest_path: Path) -> Dict[str, Any]:
    """Validate an agy-vision schema_version=1 manifest.json and its companion RQABUF01 buffers."""
    obj = json.loads(manifest_path.read_text(encoding="utf-8"))
    if obj.get("schema_version") != 1:
        raise ValueError(f"Unexpected manifest schema_version in {manifest_path}: {obj.get('schema_version')!r}")
    if obj.get("project_id") != "hsj":
        raise ValueError(f"Unexpected manifest project_id in {manifest_path}: {obj.get('project_id')!r}")
    frames = obj.get("frames") or []
    if not frames:
        raise ValueError(f"Manifest has zero frames: {manifest_path}")
    last = frames[-1]
    buffers = last.get("buffers") or {}
    final_rel = buffers.get("final")
    if not final_rel:
        raise ValueError(f"Manifest missing final buffer in {manifest_path}")
    final_info = inspect_rqabuf(manifest_path.parent / final_rel)
    native_rel = buffers.get("native_1x")
    native_info = inspect_rqabuf(manifest_path.parent / native_rel) if native_rel else None
    return {
        "manifest": str(manifest_path),
        "frame_count": len(frames),
        "final": final_info,
        "native_1x": native_info,
    }


def list_dumped_frames(dump_dir: Path) -> List[Path]:
    if not dump_dir.exists():
        return []
    return [p for p in sorted(dump_dir.glob("frame_*.png")) if is_complete_png(p)]


def copy_frame_with_rqabuf(src_png: Path, out_dir: Path, scene_name: str) -> Dict[str, str]:
    """Copy a captured PNG and its companion `_final.rqabuf` / `_native_1x.rqabuf` files."""
    out_dir.mkdir(parents=True, exist_ok=True)
    dst_png = out_dir / f"{scene_name}.png"
    shutil.copy2(src_png, dst_png)
    out: Dict[str, str] = {"image": str(dst_png)}
    stem = src_png.stem
    for suffix, key in (("_final.rqabuf", "final_rqabuf"), ("_native_1x.rqabuf", "native_rqabuf")):
        src_rqa = src_png.parent / f"{stem}{suffix}"
        if src_rqa.is_file():
            dst_rqa = out_dir / f"{scene_name}{suffix}"
            shutil.copy2(src_rqa, dst_rqa)
            out[key] = str(dst_rqa)
    return out


def run_headless_session(
    game_dir: Path,
    dump_dir: Path,
    extra_args: Sequence[str],
    *,
    hd_2d: int = 1,
    widescreen: int = 1,
    crt_mode: str = "off",
    dump_every: int = 1,
    dump_max: int = 8,
    exit_after_dumps: int = 1,
    timeout_sec: float = 25.0,
) -> List[Path]:
    """Launch HsjNative.exe strictly headless (silent, hidden) and kill ONLY its exact child PID."""
    exe_dir = game_dir / "Exe"
    exe = exe_dir / "HsjNative.exe"
    if exe.name.lower() in FORBIDDEN_EXECUTABLES:
        raise RuntimeError(f"Refusing forbidden executable: {exe}")
    if not exe.is_file():
        raise FileNotFoundError(f"Missing HsjNative.exe at {exe}")

    if dump_dir.exists():
        shutil.rmtree(dump_dir)
    dump_dir.mkdir(parents=True, exist_ok=True)

    cmd = [
        str(exe),
        "--headless",
        "--lang=en",
        f"--hd-2d={hd_2d}",
        f"--widescreen={widescreen}",
        f"--crt={crt_mode}",
        "--qa-dump",
        str(dump_dir),
        f"--qa-dump-every={dump_every}",
        f"--qa-dump-max={dump_max}",
        f"--qa-exit-after-dumps={exit_after_dumps}",
    ]
    cmd.extend(extra_args)

    proc = subprocess.Popen(cmd, cwd=str(exe_dir))
    timed_out = False
    try:
        proc.wait(timeout=timeout_sec)
    except subprocess.TimeoutExpired:
        timed_out = True
    finally:
        # Strictly terminate ONLY the exact child PID created here (never Stop-Process -Name / taskkill /IM)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=4.0)
    if timed_out:
        raise RuntimeError(f"HsjNative.exe (PID {proc.pid}) timed out after {timeout_sec}s")
    if proc.returncode != 0:
        raise RuntimeError(f"HsjNative.exe (PID {proc.pid}) exited with code {proc.returncode}")
    return list_dumped_frames(dump_dir)


def capture_scene(
    game_dir: Path,
    scenes_root: Path,
    out_dir: Path,
    *,
    scene_name: str,
    family: str,
    extra_args: Sequence[str],
    expected_geometry: str,
    crt_mode: str = "off",
    copy_to_root: bool = True,
    notes: str = "",
) -> Dict[str, Any]:
    """Capture a single deterministic headless 1920x1080 scene and validate PNG + RQABUF01."""
    dump_dir = (scenes_root / scene_name).resolve()
    frames = run_headless_session(game_dir, dump_dir, extra_args, crt_mode=crt_mode)
    if not frames:
        raise RuntimeError(f"No frames dumped for {scene_name} (args={list(extra_args)})")

    chosen = frames[-1]
    manifest_info = validate_dump_manifest(dump_dir / "manifest.json")
    png_stats = frame_stats(chosen)
    if not png_stats["is_1080p"]:
        raise RuntimeError(f"{scene_name} is not 1920x1080: {png_stats['width']}x{png_stats['height']}")
    if not png_stats["has_nonblack_variance"]:
        raise RuntimeError(f"{scene_name} appears blank/black: {png_stats}")

    paths: Dict[str, str] = {"raw_png": str(chosen)}
    if copy_to_root:
        paths = copy_frame_with_rqabuf(chosen, out_dir, scene_name)

    final_rqa = manifest_info["final"]
    native_rqa = manifest_info["native_1x"]

    entry: Dict[str, Any] = {
        "scene": scene_name,
        "family": family,
        "expected_geometry": expected_geometry,
        "crt_mode": crt_mode,
        "args": list(extra_args),
        "raw_manifest": str(dump_dir / "manifest.json"),
        "native_dims": [native_rqa["width"], native_rqa["height"]] if native_rqa else None,
        "final_rqabuf_dims": [final_rqa["width"], final_rqa["height"]],
        "final_rqabuf_scale": final_rqa["scale_factor"],
        "notes": notes,
        **paths,
        **png_stats,
    }
    return entry


def check_geometry_expectations(entry: Dict[str, Any]) -> None:
    """Assert exact 4:3 pillarbox vs 16:9 widescreen vs 640x400 centered invariants."""
    exp = entry["expected_geometry"]
    if exp == "16_9_widescreen":
        if not entry["is_widescreen_16_9"]:
            raise RuntimeError(f"{entry['scene']} failed 16:9 widescreen edge check: {entry}")
        if entry["native_dims"] != [856, 480]:
            raise RuntimeError(f"{entry['scene']} expected native 856x480, got {entry['native_dims']}")
    elif exp == "4_3_pillarbox":
        if not entry["is_exact_4_3_pillarbox"]:
            raise RuntimeError(f"{entry['scene']} failed 4:3 pillarbox check: {entry}")
        if entry["final_rqabuf_dims"] != [1440, 1080]:
            raise RuntimeError(f"{entry['scene']} expected final 1440x1080, got {entry['final_rqabuf_dims']}")
    elif exp == "640x400_centered":
        if not entry["is_exact_4_3_pillarbox"]:
            raise RuntimeError(f"{entry['scene']} failed 640x400 horizontal pillarbox check: {entry}")
        if entry["native_dims"] != [640, 400] or entry["final_rqabuf_dims"] != [1440, 900]:
            raise RuntimeError(
                f"{entry['scene']} expected native 640x400 -> final 1440x900, got {entry['native_dims']} -> {entry['final_rqabuf_dims']}"
            )
    elif exp == "narrow_centered_in_856":
        if not entry["is_exact_4_3_pillarbox"]:
            raise RuntimeError(f"{entry['scene']} failed narrow (<856px) clean centering check: {entry}")
        if entry["native_dims"] != [856, 480]:
            raise RuntimeError(f"{entry['scene']} expected native 856x480 viewport, got {entry['native_dims']}")
    else:
        raise ValueError(f"Unknown expected_geometry: {exp!r}")


def build_scene_plan() -> List[Dict[str, Any]]:
    """Canonical 16-scene QA matrix across all 6 visual families."""
    return [
        # Family 1: FMVs Bink + EN Subtitles (125 cues in 9/12 movies)
        {
            "scene_name": "01_fmv_1dat",
            "family": "1_fmv_subtitles",
            "args": ["--qa-movie=1.dat", "--qa-movie-frame=100"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "1.dat frame 100 (640x480 -> 1440x1080) with EN cue",
        },
        {
            "scene_name": "02_fmv_6dat",
            "family": "1_fmv_subtitles",
            "args": ["--qa-movie=6.dat", "--qa-movie-frame=90"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "6.dat frame 90 (640x480 -> 1440x1080) with mask_bottom_bar=true + EN cue",
        },
        {
            "scene_name": "03_fmv_11dat",
            "family": "1_fmv_subtitles",
            "args": ["--qa-movie=11.dat", "--qa-movie-frame=310"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "11.dat frame 310 (640x480 -> 1440x1080) with mask_bottom_bar=true + EN cue",
        },
        {
            "scene_name": "04_fmv_12dat_credits",
            "family": "1_fmv_subtitles",
            "args": ["--qa-movie=12.dat", "--qa-movie-frame=150"],
            "expected_geometry": "640x400_centered",
            "notes": "12.dat credits frame 150 (640x400 -> 1440x900 centered without stretch)",
        },
        # Family 2: Title & Load (4:3 1440x1080, Bucket-B 4x EN)
        {
            "scene_name": "05_title_4x_en",
            "family": "2_title_load_4x_en",
            "args": ["--qa-scene=title"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "MEN_9300 4x EN + MEN_9301..9303",
        },
        {
            "scene_name": "06_load_men9304_4x_en",
            "family": "2_title_load_4x_en",
            "args": ["--qa-scene=load"],
            "expected_geometry": "4_3_pillarbox",
            "use_synthetic_save": True,
            "notes": "MEN_9304 4x EN with temporary synthetic Save01.TSF",
        },
        # Family 3: Field Widescreen 16:9 (856x480 -> 1920x1080) + Narrow Room (< 856 px)
        {
            "scene_name": "07_field_ws_856_4x",
            "family": "3_field_widescreen_16_9",
            "args": ["--qa-scene=field", "--qa-map=mp0101"],
            "expected_geometry": "16_9_widescreen",
            "notes": "mp0101 (3840x2160) with 4x JPG tiles + 1x sprites in real 16:9 856x480 -> 1920x1080",
        },
        {
            "scene_name": "08_field_narrow_mp0104",
            "family": "3_field_widescreen_16_9",
            "args": ["--qa-scene=field", "--qa-map=mp0104"],
            "expected_geometry": "narrow_centered_in_856",
            "notes": "mp0104 (640x480 < 856 px) clean centering without stretch (mp0309 is 896x672)",
        },
        # Family 4: Dialogue VWF + Bust 4x (Sys.DAT::*-2.SF2 4x + F-TALK 1x + font20.fnt VWF EN)
        {
            "scene_name": "09_dialogue_bust_4x_en",
            "family": "4_dialogue_vwf_bust_4x",
            "args": ["--qa-scene=dialogue"],
            "expected_geometry": "16_9_widescreen",
            "notes": "mp0309 (896x672) widescreen field + F-TALK 1x + Sys.DAT::*-2.SF2 4x bust + VWF EN",
        },
        # Family 5: Camp Menus, Five Souls, Alchemy & Shop (4:3 1440x1080, public/* EN)
        {
            "scene_name": "10_camp_status_4x_en",
            "family": "5_camp_menus_shop",
            "args": ["--qa-scene=camp_status"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "Camp Status tab 4:3 pillarbox + MEN_0001 4x EN",
        },
        {
            "scene_name": "11_camp_items_4x_en",
            "family": "5_camp_menus_shop",
            "args": ["--qa-scene=camp_items"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "Camp Items tab 4:3 pillarbox + EN Ail2 names/descriptions",
        },
        {
            "scene_name": "12_camp_souls_en",
            "family": "5_camp_menus_shop",
            "args": ["--qa-scene=camp_souls"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "Camp Five Souls tab 4:3 pillarbox + 1x soul orbs",
        },
        {
            "scene_name": "13_camp_alchemy_en",
            "family": "5_camp_menus_shop",
            "args": ["--qa-scene=camp_alchemy"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "Camp Alchemy tab 4:3 pillarbox + Refinet/Refinek",
        },
        {
            "scene_name": "14_shop_en",
            "family": "5_camp_menus_shop",
            "args": ["--qa-scene=shop", "--qa-shop=1"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "Merchant Shop #1 4:3 pillarbox + EN Shopitem",
        },
        # Family 6: Semi-Real-Time ATB Combat (4:3 1440x1080, 0% Bucket-C upscale)
        {
            "scene_name": "15_battle_cmd_en",
            "family": "6_combat_atb_en",
            "args": ["--qa-scene=battle", "--qa-battle=1"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "ATB Combat command menu 4:3 (1x floor/sprites/HUD + 4x itf_0012)",
        },
        {
            "scene_name": "16_battle_victory_4x_en",
            "family": "6_combat_atb_en",
            "args": ["--qa-scene=battle_victory", "--qa-battle=1"],
            "expected_geometry": "4_3_pillarbox",
            "notes": "Victory panel 4:3 (4x itf_0210 + XP/rewards EN)",
        },
    ]


def run_all_captures(game_dir: Path, out_dir: Path) -> Dict[str, Any]:
    """Execute all 16 captures + CRT preset smokes and emit manifests."""
    t0 = time.perf_counter()
    out_dir.mkdir(parents=True, exist_ok=True)
    scenes_root = out_dir / "scenes"
    scenes_root.mkdir(parents=True, exist_ok=True)

    ng_path = game_dir / "Multimedia" / "Save" / "NewGame.TSF"
    if not ng_path.is_file():
        raise FileNotFoundError(f"Missing NewGame.TSF at {ng_path}")
    ng_bytes = ng_path.read_bytes()

    captures: List[Dict[str, Any]] = []
    for item in build_scene_plan():
        if item.get("use_synthetic_save"):
            with SaveBackupGuard(game_dir, ("Save01.TSF",)) as guard:
                write_bytes_atomic(
                    guard.save_dir / "Save01.TSF",
                    build_synthetic_tsf(ng_bytes, place_label="Wuxin Inn"),
                )
                entry = capture_scene(
                    game_dir,
                    scenes_root,
                    out_dir,
                    scene_name=item["scene_name"],
                    family=item["family"],
                    extra_args=item["args"],
                    expected_geometry=item["expected_geometry"],
                    notes=item["notes"],
                )
        else:
            entry = capture_scene(
                game_dir,
                scenes_root,
                out_dir,
                scene_name=item["scene_name"],
                family=item["family"],
                extra_args=item["args"],
                expected_geometry=item["expected_geometry"],
                notes=item["notes"],
            )
        check_geometry_expectations(entry)
        captures.append(entry)

    # Headless CRT preset smokes (aperture_grille & slot_mask)
    crt_smokes: List[Dict[str, Any]] = []
    for preset in ("aperture_grille", "slot_mask"):
        crt_entry = capture_scene(
            game_dir,
            scenes_root,
            out_dir,
            scene_name=f"_crt_{preset}",
            family="crt_preset_smoke",
            extra_args=["--qa-scene=title"],
            expected_geometry="4_3_pillarbox",
            crt_mode=preset,
            copy_to_root=False,
            notes=f"Headless CRT preset {preset} smoke over title scene",
        )
        check_geometry_expectations(crt_entry)
        crt_smokes.append(crt_entry)

    elapsed = round(time.perf_counter() - t0, 2)
    families = sorted({c["family"] for c in captures})

    manifest = {
        "version": 1,
        "game": "hsj",
        "executable": "HsjNative.exe",
        "game_dir": str(game_dir),
        "out_dir": str(out_dir),
        "capture_count": len(captures),
        "families_covered": families,
        "all_1080p": all(c["is_1080p"] for c in captures),
        "elapsed_sec": elapsed,
        "captures": captures,
        "crt_smokes": crt_smokes,
    }
    write_json_atomic(out_dir / "captures_manifest.json", manifest)

    summary = {
        "version": 1,
        "game": "hsj",
        "executable": "HsjNative.exe",
        "capture_count": len(captures),
        "families_count": len(families),
        "families_covered": families,
        "all_1080p": manifest["all_1080p"],
        "widescreen_16_9_scenes": [c["scene"] for c in captures if c["is_widescreen_16_9"]],
        "pillarbox_4_3_scenes": [c["scene"] for c in captures if c["is_exact_4_3_pillarbox"]],
        "crt_presets_verified": [
            {
                "crt_mode": s["crt_mode"],
                "is_1080p": s["is_1080p"],
                "mean_luma": s["mean_luma"],
                "raw_manifest": s["raw_manifest"],
            }
            for s in crt_smokes
        ],
        "elapsed_sec": elapsed,
    }
    write_json_atomic(out_dir / "qa_audit_summary.json", summary)
    return manifest


def main() -> None:
    ap = argparse.ArgumentParser(description="Run deterministic headless 1920x1080 multi-screen QA for hsj.")
    ap.add_argument("--game-dir", type=Path, default=resolve_default_game_dir())
    ap.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR)
    args = ap.parse_args()
    res = run_all_captures(args.game_dir, args.out_dir)
    print(json.dumps({k: v for k, v in res.items() if k not in ("captures", "crt_smokes")}, indent=2))
    for c in res["captures"]:
        print(
            f"  {c['scene']:24s} nat={c['native_dims']} final={c['final_rqabuf_dims']} "
            f"mean={c['mean_luma']:5.1f} L={c['left_bar_luma']:5.1f} R={c['right_bar_luma']:5.1f} "
            f"ws={c['is_widescreen_16_9']}"
        )
    for s in res["crt_smokes"]:
        print(f"  [CRT {s['crt_mode']:15s}] {s['width']}x{s['height']} mean={s['mean_luma']:5.1f}")


if __name__ == "__main__":
    main()
