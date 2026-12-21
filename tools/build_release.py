"""Deterministic standalone Release/ packager and 1080p headless smoke verifier
for the Tiandi Jie Trilogy (smzz 1999, ychjl 2001, hsj 2002 v1.06E).

Pure Python 3 stdlib (no third-party dependencies).
Operates strictly within the repository root, excludes all StarForce binaries
from hsj, creates physical copies for mutable configs/saves/binaries and NTFS
hardlinks (with copy fallback) for large immutable archives, normalizes *_runtime.ini
for ready-to-play EN + 1080p Widescreen + HD 2D 4x + CRT, and optionally validates
each Release/<game> folder via silent headless --qa-dump 1920x1080 smoke tests.
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time
from typing import Any, Callable, Dict, Iterable, List, Optional, Sequence, Tuple
import zlib

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_WORK_ROOT = REPO_ROOT / "work"
DEFAULT_RELEASE_ROOT = REPO_ROOT / "Release"

HARDLINK_MIN_BYTES = 256 * 1024
IMMUTABLE_ARCHIVE_EXTS = frozenset({".dat", ".mov", ".saf", ".sf2", ".jpg", ".png", ".mp3", ".wav", ".fnt"})

EXCLUDED_DIR_NAMES = frozenset({"_diag", "__pycache__", ".git", ".gametrans"})
EXCLUDED_FILE_SUFFIXES = (".log", ".tmp", ".rqabuf", ".pdb", ".dmp", ".bak")

FORBIDDEN_HSJ_FILES = frozenset(
    {"rpg.exe", "rpg_sforce_orig.exe", "protect.dll", "rpg.mdb", "exerpg.mdb", "ddraw.dll", "debug_pro.txt"}
)
HSJ_EXE_ALLOWLIST = frozenset({"hsjnative.exe", "hsj_runtime.ini", "binkw32.dll", "bass.dll", "version.dat"})
SMZZ_EXCLUDED_ROOT_FILES = frozenset({"sm_win1.exe", "swordman.exe", "swordman.log"})

PNG_SIG = b"\x89PNG\r\n\x1a\n"
WM_CLOSE = 0x0010


@dataclass(frozen=True)
class GameReleaseSpec:
    slug: str
    folder_name: str
    title: str
    exe_rel: str
    ini_rel: str
    launcher_name: str
    launcher_cd_rel: str
    required_rels: Tuple[str, ...]
    hash_rels: Tuple[str, ...]
    ini_overrides: Dict[str, str]
    readme_notes: Tuple[str, ...]


GAME_SPECS: Dict[str, GameReleaseSpec] = {
    "smzz": GameReleaseSpec(
        slug="smzz",
        folder_name="1 - Tiandi Jie - Shenmo Zhizun Zhuan (1999)",
        title="Tiandi Jie: Shenmo Zhizun Zhuan (1999)",
        exe_rel="Sm_win2.exe",
        ini_rel="smzz_runtime.ini",
        launcher_name="Play Shenmo Zhizun Zhuan.bat",
        launcher_cd_rel=".",
        required_rels=(
            "Sm_win2.exe",
            "ddraw.dll",
            "smzz_runtime.ini",
            "binkw32.dll",
            "mss32.dll",
            "MP3DEC.ASI",
            "GAMEDATA.GCF",
            "en/smzz_exe_strings.json",
            "en/smzz_fmv_subtitles.json",
            "hd/bucket_b_manifest.json",
        ),
        hash_rels=("Sm_win2.exe", "ddraw.dll", "binkw32.dll", "mss32.dll"),
        ini_overrides={
            "window_width": "1920",
            "window_height": "1080",
            "fullscreen": "0",
            "borderless_window": "0",
            "start_borderless": "0",
            "borderless_fit": "monitor",
            "vsync": "1",
            "target_present_hz": "60",
            "motion_interp": "1",
            "vwf": "1",
            "widescreen": "1",
            "fmv_subtitles": "1",
            "hd_2d": "1",
            "crt_mode": "lottes",
            "crt_sharpness": "3.00",
            "crt_curvature": "0.000",
            "crt_brightness": "1.00",
            "lang": "en",
            "headless": "0",
            "qa_dump_dir": "",
        },
        readme_notes=(
            "Executable: Sm_win2.exe (with ddraw.dll D3D11 Win11 runtime)",
            "Config file: smzz_runtime.ini (EN translation, 1920x1080 widescreen 428x200 / 4:3 pillarbox, HD 2D 4x, CRT-Lottes, 60 Hz motion interp)",
            "Features: Full EN text/UI/SAF localization, English FMV subtitles, 60 Hz motion & animation interpolation (F8 live toggle), CRT-Lottes shader (F9 live cycle), No-CD standalone",
            "Hotkeys: F1 / Home = In-Game Settings, CRT & Controls Menu (Tab 3: Gamepad & Remapping) | Start+Back = Pad Menu | F8 = 60Hz Motion Interp | F9 = CRT Preset | F11 = Borderless Window",
        ),
    ),
    "ychjl": GameReleaseSpec(
        slug="ychjl",
        folder_name="2 - Tiandi Jie Prequel - Youcheng Huanjian Lu (2001)",
        title="Tiandi Jie Prequel: Youcheng Huanjian Lu (2001)",
        exe_rel="exe/RPG.exe",
        ini_rel="exe/ychjl_runtime.ini",
        launcher_name="Play Youcheng Huanjian Lu.bat",
        launcher_cd_rel="exe",
        required_rels=(
            "exe/RPG.exe",
            "exe/ddraw.dll",
            "exe/ychjl_runtime.ini",
            "exe/binkw32.dll",
            "exe/Bass.dll",
            "exe/ijl10.dll",
            "multimedia/save/NewGame.TSF",
            "en/ychjl_exe_strings.json",
            "en/ychjl_fmv_subtitles.json",
            "hd/bucket_b_manifest.json",
        ),
        hash_rels=("exe/RPG.exe", "exe/ddraw.dll", "exe/binkw32.dll", "exe/Bass.dll", "exe/ijl10.dll"),
        ini_overrides={
            "window_width": "1920",
            "window_height": "1080",
            "fullscreen": "0",
            "borderless_window": "0",
            "start_borderless": "0",
            "borderless_fit": "monitor",
            "vsync": "1",
            "target_present_hz": "60",
            "motion_interp": "1",
            "language": "en",
            "vwf": "1",
            "widescreen": "1",
            "fmv_subtitles": "1",
            "hd_2d": "1",
            "crt_mode": "lottes",
            "crt_sharpness": "3.00",
            "crt_curvature": "0.000",
            "crt_brightness": "1.00",
            "headless": "0",
            "qa_dump_dir": "",
            "qa_exit_after_dumps": "0",
        },
        readme_notes=(
            "Executable: exe\\RPG.exe (with exe\\ddraw.dll D3D11 Win11 runtime)",
            "Config file: exe\\ychjl_runtime.ini (EN + VWF, 1920x1080 widescreen 856x480 / 4:3 pillarbox, HD 2D 4x, CRT-Lottes, 60 Hz motion interp)",
            "Features: Full EN text/SF2/EXE localization, English FMV subtitles, 60 Hz motion & animation interpolation (F8 live toggle), CRT-Lottes shader (F9 live cycle), No-CD standalone",
            "Hotkeys: F1 / Home = In-Game Settings, CRT & Controls Menu (Tab 3: Gamepad & Remapping) | Start+Back = Pad Menu | F8 = 60Hz Motion Interp | F9 = CRT Preset | F11 = Borderless Window",
        ),
    ),
    "hsj": GameReleaseSpec(
        slug="hsj",
        folder_name="3 - Tiandi Jie Gaiden - Huan Shen Jie (2002)",
        title="Tiandi Jie Gaiden: Huan Shen Jie (2002 v1.06E)",
        exe_rel="Exe/HsjNative.exe",
        ini_rel="Exe/hsj_runtime.ini",
        launcher_name="Play Huan Shen Jie.bat",
        launcher_cd_rel="Exe",
        required_rels=(
            "Exe/HsjNative.exe",
            "Exe/hsj_runtime.ini",
            "Exe/binkw32.dll",
            "Exe/Bass.dll",
            "Exe/version.dat",
            "Multimedia/Save/NewGame.TSF",
            "en/font_widths.json",
            "en/hsj_fmv_subtitles.json",
            "hd/bucket_b_manifest.json",
        ),
        hash_rels=("Exe/HsjNative.exe", "Exe/binkw32.dll", "Exe/Bass.dll"),
        ini_overrides={
            "window_width": "1920",
            "window_height": "1080",
            "fullscreen": "0",
            "borderless_window": "0",
            "start_borderless": "0",
            "borderless_fit": "monitor",
            "vsync": "1",
            "target_present_hz": "60",
            "motion_interp": "1",
            "language": "en",
            "vwf": "1",
            "widescreen": "1",
            "fmv_subtitles": "1",
            "hd_2d": "1",
            "crt_mode": "lottes",
            "crt_sharpness": "3.00",
            "crt_curvature": "0.000",
            "crt_brightness": "1.00",
            "headless": "0",
            "qa_dump_dir": "",
            "qa_exit_after_dumps": "0",
        },
        readme_notes=(
            "Executable: Exe\\HsjNative.exe (clean native Win11 C++20/D3D11 engine; 0% StarForce Rpg.exe/protect.dll)",
            "Config file: Exe\\hsj_runtime.ini (EN + VWF, 1920x1080 widescreen 856x480 / 4:3 pillarbox, HD 2D 4x, CRT-Lottes, 60 Hz motion interp)",
            "Features: Full EN text/SF2 localization, English FMV subtitles, 60 Hz motion & animation interpolation (F8 live toggle), CRT-Lottes shader (F9 live cycle), No-CD standalone",
            "Hotkeys: F1 / Home = In-Game Settings, CRT & Controls Menu (Tab 3: Gamepad & Remapping) | Start+Back = Pad Menu | F8 = 60Hz Motion Interp | F9 = CRT Preset | F11 = Borderless Window",
        ),
    ),
}

GAME_ORDER: Tuple[str, ...] = ("smzz", "ychjl", "hsj")


def should_include_rel_path(slug: str, rel_posix: str) -> bool:
    """Return True if `rel_posix` (relative to work/<slug>/game) belongs in Release."""
    parts = [p for p in rel_posix.split("/") if p]
    if not parts:
        return False
    parts_low = [p.lower() for p in parts]
    name_low = parts_low[-1]

    if any(part in EXCLUDED_DIR_NAMES for part in parts_low[:-1]):
        return False
    if name_low in EXCLUDED_DIR_NAMES:
        return False
    if name_low.endswith(EXCLUDED_FILE_SUFFIXES):
        return False

    if slug == "smzz":
        if len(parts_low) == 1 and name_low in SMZZ_EXCLUDED_ROOT_FILES:
            return False
        if len(parts_low) == 1 and (
            name_low.endswith(".gsf")
            or name_low.endswith(".sav")
            or (name_low.startswith("save") and name_low.endswith(".tsf"))
        ):
            return False
        return True

    if slug == "ychjl":
        if len(parts_low) == 2 and parts_low[0] == "exe" and name_low == "fdebug.txt":
            return False
        if len(parts_low) >= 3 and parts_low[0] == "multimedia" and parts_low[1] == "save":
            return name_low == "newgame.tsf"
        return True

    if slug == "hsj":
        if parts_low[0] == "exe":
            return len(parts_low) == 2 and name_low in HSJ_EXE_ALLOWLIST
        if len(parts_low) >= 3 and parts_low[0] == "multimedia" and parts_low[1] == "save":
            return name_low == "newgame.tsf"
        return True

    raise ValueError(f"Unknown game slug: {slug!r}")


def is_hardlink_eligible(path: Path) -> bool:
    """Only large immutable media/archive files use NTFS hardlinks; mutable files get physical copies."""
    if path.suffix.lower() not in IMMUTABLE_ARCHIVE_EXTS:
        return False
    return path.stat().st_size >= HARDLINK_MIN_BYTES


def link_or_copy(src: Path, dst: Path) -> str:
    """Materialize `dst` from `src` using hardlink for large immutable assets or copy2 otherwise."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    if is_hardlink_eligible(src):
        try:
            os.link(src, dst)
            return "hardlink"
        except OSError:
            pass
    shutil.copy2(src, dst)
    return "copy"


def normalize_ini_text(text: str, overrides: Dict[str, str]) -> str:
    """Update INI keys in-place while preserving existing comments/sections; append missing overrides."""
    pending = {k.lower(): (k, v) for k, v in overrides.items()}
    seen: set[str] = set()
    out_lines: List[str] = []

    for raw_line in text.splitlines():
        stripped = raw_line.strip()
        if stripped and not stripped.startswith((";", "#", "[")) and "=" in raw_line:
            eq_idx = raw_line.index("=")
            key_raw = raw_line[:eq_idx].strip()
            key_low = key_raw.lower()
            if key_low in pending:
                _, new_val = pending[key_low]
                out_lines.append(f"{key_raw}={new_val}")
                seen.add(key_low)
                continue
        out_lines.append(raw_line)

    missing = [(orig_k, val) for k_low, (orig_k, val) in pending.items() if k_low not in seen]
    if missing:
        if out_lines and out_lines[-1].strip():
            out_lines.append("")
        for orig_k, val in missing:
            out_lines.append(f"{orig_k}={val}")

    return "\n".join(out_lines) + "\n"


def render_launcher_bat(spec: GameReleaseSpec) -> str:
    exe_win = spec.exe_rel.replace("/", "\\")
    cd_win = spec.launcher_cd_rel.replace("/", "\\")
    cd_line = 'cd /d "%~dp0"' if cd_win == "." else f'cd /d "%~dp0{cd_win}"'
    return (
        "@echo off\r\n"
        f"{cd_line}\r\n"
        f'start "" "%~dp0{exe_win}"\r\n'
    )


def render_readme_txt(spec: GameReleaseSpec) -> str:
    lines = [
        f"{spec.title}",
        "=" * len(spec.title),
        "",
        f"Quick Launch: double-click '{spec.launcher_name}'",
        "",
        "Controls & Runtime Hotkeys:",
        "  - F1 / Home : Open/close In-Game Settings, CRT Shader & Controls/Gamepad menu (Tab 3)",
        "  - Start+Back: Open/close menu with any XInput controller (R-Stick moves virtual cursor)",
        "  - F11 : Toggle Borderless Window (Full Monitor or centered Window Size)",
        "  - F9  : Cycle CRT shader preset (Off / Lottes Shadow Mask / Lottes Aperture Grille)",
        "  - F8  : Toggle 60 Hz motion & animation interpolation (On / Off)",
        "",
        "Package Details:",
        *[f"  - {note}" for note in spec.readme_notes],
        "",
        "Save games are stored inside this folder independently from any development workspace.",
        "",
    ]
    return "\r\n".join(lines)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def build_game_release(
    slug: str,
    *,
    work_root: Path = DEFAULT_WORK_ROOT,
    release_root: Path = DEFAULT_RELEASE_ROOT,
    clean: bool = True,
) -> Dict[str, Any]:
    """Assemble a single game's standalone Release folder from work/<slug>/game."""
    spec = GAME_SPECS[slug]
    src_game = work_root / slug / "game"
    if not src_game.is_dir():
        raise FileNotFoundError(f"Missing source game directory: {src_game}")

    for req in spec.required_rels:
        req_path = src_game / req
        if not req_path.is_file():
            raise FileNotFoundError(f"Missing required source file for {slug}: {req_path}")

    dst_game = release_root / spec.folder_name
    if clean and dst_game.exists():
        shutil.rmtree(dst_game)
    dst_game.mkdir(parents=True, exist_ok=True)

    file_count = 0
    total_bytes = 0
    hardlink_count = 0
    copy_count = 0

    for root, dirs, files in os.walk(src_game):
        dirs[:] = sorted(d for d in dirs if d.lower() not in EXCLUDED_DIR_NAMES)
        root_path = Path(root)
        for fname in sorted(files):
            src_file = root_path / fname
            rel_posix = src_file.relative_to(src_game).as_posix()
            if not should_include_rel_path(slug, rel_posix):
                continue
            dst_file = dst_game / rel_posix
            mode = link_or_copy(src_file, dst_file)
            if mode == "hardlink":
                hardlink_count += 1
            else:
                copy_count += 1
            file_count += 1
            total_bytes += dst_file.stat().st_size

    ini_path = dst_game / spec.ini_rel
    if not ini_path.is_file():
        raise FileNotFoundError(f"Missing copied INI in release: {ini_path}")
    ini_raw = ini_path.read_text(encoding="utf-8", errors="replace")
    ini_path.write_text(normalize_ini_text(ini_raw, spec.ini_overrides), encoding="utf-8")

    launcher_path = dst_game / spec.launcher_name
    launcher_path.write_text(render_launcher_bat(spec), encoding="ascii", newline="")

    readme_path = dst_game / "README.txt"
    readme_path.write_text(render_readme_txt(spec), encoding="utf-8", newline="")

    file_count += 2
    total_bytes += launcher_path.stat().st_size + readme_path.stat().st_size
    copy_count += 2

    hashes = {rel: sha256_file(dst_game / rel) for rel in spec.hash_rels}
    return {
        "slug": slug,
        "title": spec.title,
        "folder_name": spec.folder_name,
        "path": str(dst_game),
        "executable": spec.exe_rel,
        "config_ini": spec.ini_rel,
        "launcher": spec.launcher_name,
        "file_count": file_count,
        "total_bytes": total_bytes,
        "hardlink_count": hardlink_count,
        "physical_copy_count": copy_count,
        "sha256": hashes,
    }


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


def inspect_png_1080p(png_path: Path) -> Dict[str, Any]:
    """Decode an 8-bit RGB/RGBA PNG using pure stdlib and compute brightness/dimensions."""
    data = png_path.read_bytes()
    if len(data) < 45 or data[:8] != PNG_SIG:
        raise ValueError(f"Invalid PNG file: {png_path}")

    pos = 8
    width = height = bit_depth = color_type = interlace = 0
    idat_parts: List[bytes] = []
    saw_ihdr = saw_iend = False
    while pos + 12 <= len(data):
        length, ctype = struct.unpack_from(">I4s", data, pos)
        pos += 8
        if pos + length + 4 > len(data):
            raise ValueError(f"Truncated PNG chunk {ctype!r} in {png_path}")
        payload = data[pos : pos + length]
        pos += length + 4
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack_from(">IIBBBBB", payload, 0)
            saw_ihdr = True
        elif ctype == b"IDAT":
            idat_parts.append(payload)
        elif ctype == b"IEND":
            saw_iend = True
            break

    if not saw_ihdr or not saw_iend or not idat_parts:
        raise ValueError(f"Incomplete PNG chunks in {png_path}")
    if bit_depth != 8 or color_type not in (2, 6) or interlace != 0:
        raise ValueError(f"Unsupported PNG format ({bit_depth}, {color_type}, {interlace}) in {png_path}")

    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    row_stride = stride + 1
    if len(raw) < height * row_stride:
        raise ValueError(f"Decompressed PNG data too short in {png_path}")

    prev = bytearray(stride)
    luma_sum = 0.0
    nonblack_n = 0
    total_n = 0
    for y in range(0, height):
        off = y * row_stride
        ftype = raw[off]
        src = raw[off + 1 : off + 1 + stride]
        row = bytearray(src)
        if ftype == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth_predictor(left, up, up_left)) & 0xFF
        elif ftype != 0:
            raise ValueError(f"Unsupported PNG filter {ftype} in {png_path}")
        prev = row

        if y % 4 == 0:
            for x in range(0, width, 4):
                px = x * bpp
                luma = (row[px] + row[px + 1] + row[px + 2]) / 3.0
                luma_sum += luma
                total_n += 1
                if luma > 8.0:
                    nonblack_n += 1

    mean_luma = (luma_sum / total_n) if total_n else 0.0
    nonblack_ratio = (nonblack_n / total_n) if total_n else 0.0
    return {
        "width": int(width),
        "height": int(height),
        "is_1080p": bool(width == 1920 and height == 1080),
        "mean_luma": round(mean_luma, 2),
        "nonblack_ratio": round(nonblack_ratio, 4),
    }


def is_complete_png(path: Path) -> bool:
    try:
        sz = path.stat().st_size
        if sz < 45:
            return False
        with path.open("rb") as f:
            if f.read(8) != PNG_SIG:
                return False
            f.seek(sz - 12)
            tail = f.read(12)
        return tail[4:8] == b"IEND"
    except OSError:
        return False


def _find_hwnd_for_pid(pid: int, timeout_sec: float = 10.0) -> Optional[int]:
    user32 = ctypes.windll.user32
    enum_proc_t = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        found: List[int] = []

        def _cb(hwnd: int, _lp: int) -> bool:
            proc_id = wintypes.DWORD(0)
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(proc_id))
            if proc_id.value == pid:
                buf = ctypes.create_unicode_buffer(128)
                user32.GetClassNameW(hwnd, buf, 128)
                if buf.value not in ("IME", "MSCTFIME UI", "DDrawWnd"):
                    found.append(hwnd)
            return True

        user32.EnumWindows(enum_proc_t(_cb), 0)
        if found:
            return found[0]
        time.sleep(0.05)
    return None


def _is_bright_1080p(stats: Optional[Dict[str, Any]]) -> bool:
    return bool(
        stats
        and stats.get("is_1080p")
        and float(stats.get("mean_luma", 0.0)) > 2.0
        and float(stats.get("nonblack_ratio", 0.0)) > 0.01
    )


def cleanup_release_artifacts(game_dir: Path, slug: Optional[str] = None) -> List[str]:
    """Remove any runtime logs, debug outputs, or excluded files generated inside a Release game directory."""
    spec = GAME_SPECS[slug] if slug else None
    preserved = {spec.launcher_name.lower(), "readme.txt"} if spec else set()
    removed: List[str] = []
    for root, dirs, files in os.walk(game_dir, topdown=False):
        root_path = Path(root)
        for fname in files:
            p = root_path / fname
            rel = p.relative_to(game_dir).as_posix()
            is_excluded = (
                not should_include_rel_path(slug, rel)
                if slug is not None and rel.lower() not in preserved
                else p.name.lower().endswith(EXCLUDED_FILE_SUFFIXES)
            )
            if is_excluded:
                p.unlink(missing_ok=True)
                removed.append(rel)
        for dname in dirs:
            if dname.lower() in EXCLUDED_DIR_NAMES:
                dp = root_path / dname
                shutil.rmtree(dp, ignore_errors=True)
                removed.append(dp.relative_to(game_dir).as_posix())
    return sorted(removed)


def _terminate_pid_only(proc: subprocess.Popen[Any]) -> None:
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=4.0)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=4.0)


def run_smoke_1080p(slug: str, release_root: Path = DEFAULT_RELEASE_ROOT) -> Dict[str, Any]:
    """Launch the Release executable strictly headless & silent, verify a 1920x1080 frame, and clean up."""
    spec = GAME_SPECS[slug]
    game_dir = release_root / spec.folder_name
    exe_path = game_dir / spec.exe_rel
    if not exe_path.is_file():
        raise FileNotFoundError(f"Missing Release executable for {slug}: {exe_path}")

    with tempfile.TemporaryDirectory(prefix=f"tj_release_smoke_{slug}_") as tmp_dir_str:
        dump_dir = Path(tmp_dir_str)
        if slug == "smzz":
            cmd = [
                str(exe_path),
                "--headless",
                "--qa-dump",
                str(dump_dir),
                "--qa-dump-every=1",
                "--qa-dump-max=45",
            ]
            proc = subprocess.Popen(cmd, cwd=str(exe_path.parent))
            best_stats: Optional[Dict[str, Any]] = None
            chosen_name: Optional[str] = None
            try:
                hwnd = _find_hwnd_for_pid(proc.pid, timeout_sec=10.0)
                if hwnd is None:
                    raise RuntimeError(f"smzz PID {proc.pid} did not create HWND within timeout")
                deadline = time.monotonic() + 15.0
                checked_pngs: set[str] = set()
                while time.monotonic() < deadline:
                    for png in sorted(dump_dir.glob("frame_*.png")):
                        if png.name in checked_pngs or not is_complete_png(png):
                            continue
                        checked_pngs.add(png.name)
                        st = inspect_png_1080p(png)
                        best_stats = st
                        chosen_name = png.name
                        if _is_bright_1080p(st):
                            break
                    if _is_bright_1080p(best_stats):
                        break
                    time.sleep(0.1)
                ctypes.windll.user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
                try:
                    proc.wait(timeout=5.0)
                except subprocess.TimeoutExpired:
                    _terminate_pid_only(proc)
                    raise RuntimeError(f"smzz PID {proc.pid} did not exit cleanly after WM_CLOSE")
            finally:
                _terminate_pid_only(proc)
        else:
            if slug == "ychjl":
                extra = ["--qa-movie=1.DAT", "--qa-movie-frame=60", "--qa-dump-every=1", "--qa-dump-max=8", "--qa-exit-after-dumps=5"]
            else:
                extra = ["--qa-scene=title", "--qa-dump-every=1", "--qa-dump-max=4", "--qa-exit-after-dumps=1"]
            cmd = [
                str(exe_path),
                "--headless",
                *extra,
                "--qa-dump",
                str(dump_dir),
            ]
            proc = subprocess.Popen(cmd, cwd=str(exe_path.parent))
            try:
                proc.wait(timeout=25.0)
            except subprocess.TimeoutExpired:
                _terminate_pid_only(proc)
                raise RuntimeError(f"{slug} PID {proc.pid} timed out in headless smoke")
            finally:
                _terminate_pid_only(proc)

            best_stats = None
            chosen_name = None
            for png in sorted(dump_dir.glob("frame_*.png")):
                if is_complete_png(png):
                    st = inspect_png_1080p(png)
                    best_stats = st
                    chosen_name = png.name
                    if _is_bright_1080p(st):
                        break

        cleaned = cleanup_release_artifacts(game_dir, slug=slug)

        if proc.returncode != 0:
            raise RuntimeError(f"{slug} exited with non-zero code {proc.returncode}")
        if not best_stats or not best_stats["is_1080p"]:
            raise RuntimeError(f"{slug} failed to produce a valid 1920x1080 PNG frame: {best_stats}")
        if not _is_bright_1080p(best_stats):
            raise RuntimeError(f"{slug} produced a blank/dark frame ({chosen_name}): {best_stats}")

        return {
            "smoke_1080p_passed": True,
            "returncode": int(proc.returncode),
            "sample_frame": chosen_name,
            "frame_stats": best_stats,
            "cleaned_smoke_artifacts": cleaned,
        }


def _audit_game_release(slug: str, spec: GameReleaseSpec, gdir: Path) -> Tuple[List[str], Dict[str, Any]]:
    errors: List[str] = []
    for req in (*spec.required_rels, spec.launcher_name, "README.txt"):
        if not (gdir / req).is_file():
            errors.append(f"[{slug}] Missing required file: {req}")

    ini_file = gdir / spec.ini_rel
    if ini_file.is_file():
        kv: Dict[str, str] = {}
        for line in ini_file.read_text(encoding="utf-8", errors="replace").splitlines():
            s = line.strip()
            if s and not s.startswith((";", "#", "[")) and "=" in s:
                k, v = s.split("=", 1)
                kv[k.strip().lower()] = v.strip()
        for k, expected in spec.ini_overrides.items():
            if kv.get(k.lower()) != expected:
                errors.append(f"[{slug}] INI key {k}={kv.get(k.lower())!r} != {expected!r}")

    preserved_root = {spec.launcher_name.lower(), "readme.txt"}
    starforce_hits: List[str] = []
    stray_artifacts: List[str] = []
    stray_saves: List[str] = []
    for root, dirs, files in os.walk(gdir):
        for d in dirs:
            if d.lower() in EXCLUDED_DIR_NAMES:
                stray_artifacts.append(Path(root, d).relative_to(gdir).as_posix())
        for f in files:
            rel = Path(root, f).relative_to(gdir).as_posix()
            rel_low = rel.lower()
            name_low = f.lower()
            if slug == "hsj" and name_low in FORBIDDEN_HSJ_FILES:
                starforce_hits.append(rel)
            elif rel_low not in preserved_root and not should_include_rel_path(slug, rel):
                if name_low.endswith((".gsf", ".sav", ".tsf")):
                    stray_saves.append(rel)
                else:
                    stray_artifacts.append(rel)

    if starforce_hits:
        errors.append(f"[{slug}] Forbidden StarForce/legacy binaries present: {starforce_hits}")
    if stray_artifacts:
        errors.append(f"[{slug}] Stray log/temp/diag/excluded artifacts present: {stray_artifacts}")
    if stray_saves:
        errors.append(f"[{slug}] Stray/synthetic saves present: {stray_saves}")

    return errors, {
        "starforce_files_present": bool(starforce_hits),
        "stray_artifacts": stray_artifacts,
        "stray_saves": stray_saves,
    }


def verify_release_structure(release_root: Path = DEFAULT_RELEASE_ROOT) -> Dict[str, Any]:
    """Audit all 3 Release directories for required files, clean saves, zero temp files, and zero StarForce."""
    errors: List[str] = []
    per_game: Dict[str, Any] = {}
    any_starforce = False

    for slug in GAME_ORDER:
        spec = GAME_SPECS[slug]
        gdir = release_root / spec.folder_name
        if not gdir.is_dir():
            errors.append(f"Missing release folder: {gdir}")
            continue
        g_errors, g_info = _audit_game_release(slug, spec, gdir)
        errors.extend(g_errors)
        any_starforce = any_starforce or g_info["starforce_files_present"]
        per_game[slug] = g_info

    return {
        "valid": len(errors) == 0,
        "starforce_files_present": any_starforce,
        "errors": errors,
        "games": per_game,
    }


def build_all_releases(
    *,
    work_root: Path = DEFAULT_WORK_ROOT,
    release_root: Path = DEFAULT_RELEASE_ROOT,
    verify_smoke: bool = False,
    clean: bool = True,
    smoke_runner: Optional[Callable[[str, Path], Dict[str, Any]]] = None,
) -> Dict[str, Any]:
    """Build all 3 Release directories, verify structure, optionally run 1080p smokes, and write manifest."""
    release_root.mkdir(parents=True, exist_ok=True)
    games_manifest: Dict[str, Any] = {}
    runner = smoke_runner or run_smoke_1080p

    for slug in GAME_ORDER:
        info = build_game_release(slug, work_root=work_root, release_root=release_root, clean=clean)
        if verify_smoke:
            smoke_res = runner(slug, release_root)
            info.update(smoke_res)
        else:
            info["smoke_1080p_passed"] = False
        games_manifest[slug] = info

    structure = verify_release_structure(release_root)
    if not structure["valid"]:
        raise RuntimeError("Release structure verification failed:\n" + "\n".join(structure["errors"]))

    for slug in GAME_ORDER:
        games_manifest[slug]["starforce_files_present"] = structure["games"][slug]["starforce_files_present"]

    manifest = {
        "schema_version": 1,
        "project": "Tiandi Jie Project",
        "release_root": str(release_root),
        "starforce_files_present": structure["starforce_files_present"],
        "all_smoke_1080p_passed": all(games_manifest[s].get("smoke_1080p_passed", False) for s in GAME_ORDER),
        "games": games_manifest,
    }
    manifest_path = release_root / "release_manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return manifest


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Build standalone Release/ packages for the Tiandi Jie Trilogy.")
    parser.add_argument("--work-root", type=Path, default=DEFAULT_WORK_ROOT, help="Path to work/ root.")
    parser.add_argument("--release-root", type=Path, default=DEFAULT_RELEASE_ROOT, help="Path to Release/ root.")
    parser.add_argument("--verify-smoke", action="store_true", help="Run silent 1080p headless smoke on all 3 games.")
    parser.add_argument("--no-clean", action="store_true", help="Reuse existing Release subfolders instead of clean rebuild.")
    args = parser.parse_args(argv)

    manifest = build_all_releases(
        work_root=args.work_root,
        release_root=args.release_root,
        verify_smoke=args.verify_smoke,
        clean=not args.no_clean,
    )
    for slug in GAME_ORDER:
        g = manifest["games"][slug]
        mb = g["total_bytes"] / (1024.0 * 1024.0)
        print(
            f"[{slug}] {g['folder_name']}: {g['file_count']} files ({mb:.1f} MB), "
            f"hardlinks={g['hardlink_count']}, copies={g['physical_copy_count']}, "
            f"starforce={g['starforce_files_present']}, smoke_1080p={g['smoke_1080p_passed']}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
