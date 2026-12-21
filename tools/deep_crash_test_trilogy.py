"""Deep trilogy anti-crash verification suite (smzz 1999, ychjl 2001, hsj 2002 v1.06E).

Pure Python 3 stdlib + Win32 ctypes.
1. Static binary & localized corpus buffer audit across work/<slug>/game and Release/1..3.
2. Live Frame-0 borderless style verification (--start-borderless=1 -> WS_POPUP, no WS_CAPTION).
3. Deep-path execution (>= 130 chars via NTFS junction removed with os.rmdir only) and
   Release/1..3 live runs WITHOUT VK_CONTROL fast-forward (normal typewriter progression,
   F1/F8/F9/EN-ZH toggles, map/camp/shop/battle checks, zero UNHANDLED EXCEPTION).
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any, Callable, Dict, List, Optional, Tuple

REPO_ROOT = Path(__file__).resolve().parents[1]
RELEASE_ROOT = REPO_ROOT / "Release"

RELEASE_DIRS = {
    "smzz": RELEASE_ROOT / "1 - Tiandi Jie - Shenmo Zhizun Zhuan (1999)",
    "ychjl": RELEASE_ROOT / "2 - Tiandi Jie Prequel - Youcheng Huanjian Lu (2001)",
    "hsj": RELEASE_ROOT / "3 - Tiandi Jie Gaiden - Huan Shen Jie (2002)",
}

YCHJL_VWF_WIDTHS: List[int] = [12] * 256
_YCHJL_ASCII_VALS = [
    6, 8, 10, 13, 12, 13, 13, 8, 10, 10, 10, 13, 8, 11, 9, 11,
    12, 9, 12, 11, 12, 11, 12, 11, 12, 11, 8, 8, 13, 11, 13, 10,
    13, 12, 13, 12, 13, 12, 12, 12, 13, 9, 11, 12, 11, 13, 12, 12,
    12, 12, 13, 12, 13, 12, 12, 13, 12, 12, 12, 9, 10, 9, 11, 13,
    8, 11, 11, 11, 11, 11, 10, 11, 12, 8, 9, 11, 8, 13, 11, 11,
    11, 11, 10, 11, 10, 11, 11, 13, 11, 11, 11, 10, 8, 10, 12,
]
for _i, _v in enumerate(_YCHJL_ASCII_VALS):
    YCHJL_VWF_WIDTHS[0x20 + _i] = _v

WM_CLOSE = 0x0010
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
VK_RETURN = 0x0D
VK_SPACE = 0x20
VK_ESCAPE = 0x1B
VK_TAB = 0x09
VK_LEFT = 0x25
VK_UP = 0x26
VK_RIGHT = 0x27
VK_DOWN = 0x28
VK_F1 = 0x70
VK_F8 = 0x77
VK_F9 = 0x78
VK_F11 = 0x7A
GWL_STYLE = -16
WS_CAPTION = 0x00C00000
WS_POPUP = 0x80000000

user32 = ctypes.WinDLL("user32", use_last_error=True)
EnumWindowsProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
user32.EnumWindows.argtypes = [EnumWindowsProc, wintypes.LPARAM]
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetWindowLongW.restype = wintypes.LONG
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.GetSystemMetrics.argtypes = [ctypes.c_int]
user32.GetSystemMetrics.restype = ctypes.c_int
SM_CYSCREEN = 1


def measure_ychjl_ascii_run_px(data: bytes, extra_spacing: int = 0) -> int:
    px = 0
    i = 0
    n = len(data)
    while i < n:
        c = data[i]
        if c in (0x3D, 0x2F) and i + 1 < n:
            i += 2
            continue
        if c <= 0x80:
            px += YCHJL_VWF_WIDTHS[c] + extra_spacing
            i += 1
        else:
            px += 24 + extra_spacing
            i += 2
    return px


def audit_ychjl_static(game_dir: Path) -> Dict[str, Any]:
    exe_path = game_dir / "exe" / "RPG.exe"
    en_dir = game_dir / "en"
    report: Dict[str, Any] = {"ok": True, "errors": [], "warnings": []}

    raw_exe = exe_path.read_bytes()
    spacing_sites = {
        "0x0020CB": raw_exe[0x0020CB:0x0020CD].hex(),
        "0x0048B0": raw_exe[0x0048B0:0x0048B2].hex(),
        "0x0049CE": raw_exe[0x0049CE:0x0049D0].hex(),
    }
    report["spacing_push_sites"] = spacing_sites
    for addr, hx in spacing_sites.items():
        if hx != "6a05":
            report["errors"].append(f"RPG.exe spacing push {addr} expected 6a05, got {hx}")

    if raw_exe[0x04E93D:0x04E946].hex() != "558bec83ec10535657":
        report["errors"].append("RPG.exe Blit1bppColor @ 0x04E93D prologue mismatch")
    if raw_exe[0x04E9F7:0x04EA00].hex() != "558bec83ec14535657":
        report["errors"].append("RPG.exe Blit1bppPixels @ 0x04E9F7 prologue mismatch")

    msg_files = list(en_dir.rglob("*.msg"))
    max_e0 = 0
    max_e0_sample = ""
    legacy_e5_crash_lines = 0
    over_580_e0 = 0
    for fp in msg_files:
        d = fp.read_bytes()
        for m in re.finditer(rb"[\x20-\x7e]{10,}", d):
            s = m.group(0)
            if b" " not in s:
                continue
            w0 = measure_ychjl_ascii_run_px(s, 0)
            w5 = measure_ychjl_ascii_run_px(s, 5)
            if w0 > max_e0:
                max_e0 = w0
                max_e0_sample = f"{fp.name}: {s[:80]!r}"
            if w0 > 580:
                over_580_e0 += 1
            if 124 + w5 >= 984:
                legacy_e5_crash_lines += 1

    exe_strs = json.loads((en_dir / "ychjl_exe_strings.json").read_text(encoding="utf-8"))
    overrides = exe_strs.get("overrides", [])
    report.update(
        {
            "msg_count": len(msg_files),
            "max_line_px_compact": max_e0,
            "max_line_sample": max_e0_sample,
            "over_580_compact": over_580_e0,
            "legacy_extra5_crash_lines": legacy_e5_crash_lines,
            "exe_string_count": len(overrides),
        }
    )
    if over_580_e0 > 0:
        report["errors"].append(f"{over_580_e0} ychjl .msg lines exceed 580 px even at compact spacing=0")
    if not overrides:
        report["errors"].append("ychjl_exe_strings.json has 0 overrides")
    report["ok"] = len(report["errors"]) == 0
    return report


def audit_smzz_static(game_dir: Path) -> Dict[str, Any]:
    exe_path = game_dir / "Sm_win2.exe"
    en_dir = game_dir / "en"
    report: Dict[str, Any] = {"ok": True, "errors": [], "warnings": []}
    raw = exe_path.read_bytes()
    if raw[0x16477:0x16480].hex() != "8b0603fa992bc2d1f8":
        report["errors"].append("Sm_win2.exe CFont::DrawText VWF site mismatch")
    exe_strs = json.loads((en_dir / "smzz_exe_strings.json").read_text(encoding="utf-8"))
    overrides = exe_strs.get("overrides", [])
    max_run = 0
    for fp in en_dir.rglob("*"):
        if fp.is_file() and fp.suffix.lower() in (".msg", ".dat"):
            d = fp.read_bytes()
            for m in re.finditer(rb"[\x20-\x7e]{15,}", d):
                s = m.group(0)
                if b" " in s and len(s) > max_run:
                    max_run = len(s)
    report["exe_string_count"] = len(overrides)
    report["max_ascii_run_bytes"] = max_run
    report["ok"] = len(report["errors"]) == 0
    return report


def audit_hsj_static(game_dir: Path) -> Dict[str, Any]:
    exe_dir = game_dir / "Exe"
    en_dir = game_dir / "en"
    report: Dict[str, Any] = {"ok": True, "errors": [], "warnings": []}
    forbidden = {"rpg.exe", "rpg_sforce_orig.exe", "protect.dll", "rpg.mdb", "exerpg.mdb", "ddraw.dll"}
    found_bad = sorted(p.name for p in exe_dir.iterdir() if p.name.lower() in forbidden)
    if found_bad:
        report["errors"].append(f"Forbidden StarForce/legacy binaries in Exe/: {found_bad}")
    msg_files = list((en_dir / "Multimedia" / "Map" / "Dat").glob("*.msg"))
    subs = json.loads((en_dir / "hsj_fmv_subtitles.json").read_text(encoding="utf-8"))
    report["msg_count"] = len(msg_files)
    report["subtitle_movies"] = len(subs.get("movies", [])) if isinstance(subs, dict) else len(subs)
    if not msg_files:
        report["errors"].append("No localized hsj .msg files found")
    report["ok"] = len(report["errors"]) == 0
    return report


def find_hwnd_for_pid(pid: int) -> Optional[int]:
    found: List[int] = []

    def cb(hwnd: int, _lp: int) -> bool:
        wpid = wintypes.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(wpid))
        if wpid.value == pid:
            cls = ctypes.create_unicode_buffer(128)
            user32.GetClassNameW(hwnd, cls, 128)
            if cls.value not in ("IME", "MSCTFIME UI", "DDrawWnd"):
                found.append(int(hwnd))
                return False
        return True

    user32.EnumWindows(EnumWindowsProc(cb), 0)
    return found[0] if found else None


def post_key_tap(hwnd: int, vk: int, hold_s: float = 0.08) -> None:
    user32.PostMessageW(hwnd, WM_KEYDOWN, vk, 0x00000001)
    time.sleep(hold_s)
    user32.PostMessageW(hwnd, WM_KEYUP, vk, 0xC0000001)


def post_left_click(hwnd: int, x: int, y: int) -> None:
    lp = ((y & 0xFFFF) << 16) | (x & 0xFFFF)
    user32.PostMessageW(hwnd, WM_MOUSEMOVE, 0, lp)
    time.sleep(0.08)
    user32.PostMessageW(hwnd, WM_LBUTTONDOWN, 1, lp)
    time.sleep(0.15)
    user32.PostMessageW(hwnd, WM_LBUTTONUP, 0, lp)


def verify_frame0_borderless(exe_path: Path, cwd: Path, extra_args: List[str], timeout_s: float = 12.0) -> Dict[str, Any]:
    cmd = [str(exe_path), "--headless=0", "--start-borderless=1", *extra_args]
    proc = subprocess.Popen(cmd, cwd=str(cwd), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    res: Dict[str, Any] = {"ok": False, "path": str(exe_path), "root_len": len(str(cwd.parent if cwd.name.lower() == "exe" else cwd))}
    try:
        hwnd: Optional[int] = None
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline and proc.poll() is None:
            hwnd = find_hwnd_for_pid(proc.pid)
            if hwnd:
                style = user32.GetWindowLongW(hwnd, GWL_STYLE) & 0xFFFFFFFF
                rc = wintypes.RECT()
                user32.GetClientRect(hwnd, ctypes.byref(rc))
                cw = rc.right - rc.left
                ch = rc.bottom - rc.top
                if cw >= 640 and ch >= 400:
                    res["style_hex"] = f"0x{style:08X}"
                    res["client_w"] = cw
                    res["client_h"] = ch
                    res["has_ws_popup"] = bool(style & WS_POPUP)
                    res["has_ws_caption"] = bool(style & WS_CAPTION)
                    res["ok"] = (
                        bool(style & WS_POPUP)
                        and not bool(style & WS_CAPTION)
                        and ch >= max(480, user32.GetSystemMetrics(SM_CYSCREEN) - 16)
                    )
                    break
            time.sleep(0.2)
        if hwnd:
            user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        try:
            proc.wait(timeout=5.0)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5.0)
        if not res["ok"]:
            res["returncode"] = proc.returncode
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5.0)
    return res


def make_deep_junction(target_dir: Path, tag: str) -> Tuple[Path, Path]:
    import _winapi
    base = Path(tempfile.gettempdir()) / f"tj_deep_{tag}_{'d' * 64}"
    if base.exists():
        raise RuntimeError(f"Unexpected pre-existing temp dir: {base}")
    base.mkdir(parents=True, exist_ok=True)
    junc = base / ("p" * 24)
    try:
        _winapi.CreateJunction(str(target_dir), str(junc))
    except OSError as exc:
        shutil.rmtree(base, ignore_errors=True)
        raise RuntimeError(f"CreateJunction failed: {exc}") from exc
    if not os.path.lexists(junc):
        shutil.rmtree(base, ignore_errors=True)
        raise RuntimeError(f"CreateJunction produced no junction at {junc}")
    return base, junc


def remove_deep_junction(base: Path, junc: Path) -> None:
    if os.path.lexists(junc):
        os.rmdir(junc)
    if base.exists():
        shutil.rmtree(base, ignore_errors=True)


def reset_log_file(log_path: Path) -> int:
    try:
        if log_path.exists():
            log_path.unlink()
    except OSError:
        pass
    return 0


def cleanup_release_logs(game_dir: Path) -> None:
    for rel in ("smzz_runtime.log", "exe/ychjl_runtime.log", "Exe/hsj_runtime.log"):
        lp = game_dir / rel
        try:
            if lp.is_file():
                lp.unlink()
        except OSError:
            pass


def read_log_since(log_path: Path, start_size: int) -> str:
    if not log_path.exists():
        return ""
    raw = log_path.read_bytes()
    if len(raw) >= start_size:
        raw = raw[start_size:]
    return raw.decode("utf-8", errors="replace")


class IniBackupGuard:
    """Restore runtime INI files on exit so automated hotkey/lang tests leave Release/ clean."""

    def __init__(self, ini_paths: List[Path]) -> None:
        self._paths = ini_paths
        self._backups: Dict[Path, Optional[bytes]] = {}

    def __enter__(self) -> "IniBackupGuard":
        for p in self._paths:
            self._backups[p] = p.read_bytes() if p.is_file() else None
        return self

    def __exit__(self, _et, _ev, _tb) -> None:
        for p, orig in self._backups.items():
            if orig is not None:
                p.write_bytes(orig)
            elif p.is_file():
                p.unlink()


def wait_for_log_token(proc: subprocess.Popen, log_path: Path, start_size: int, token: str, timeout_s: float, hwnd: Optional[int] = None, tap_keys: bool = False) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline and proc.poll() is None:
        if token in read_log_since(log_path, start_size):
            return True
        if tap_keys and hwnd:
            # Left-click (960, 540) advances ychjl dialogue cleanly without opening Camp Menu
            post_left_click(hwnd, 960, 540)
        time.sleep(0.35)
    return token in read_log_since(log_path, start_size)


def run_ychjl_wakeup_stress(
    game_dir: Path,
    dump_dir: Optional[Path],
    extra_args: Optional[List[str]] = None,
    *,
    expect_log_token: Optional[str] = None,
) -> Dict[str, Any]:
    exe = game_dir / "exe" / "RPG.exe"
    log_path = game_dir / "exe" / "ychjl_runtime.log"
    start_size = reset_log_file(log_path)
    args = [
        str(exe),
        "--headless=1",
        "--widescreen=1",
        "--hd-2d=1",
        "--vwf=1",
        "--lang=en",
        "--motion-interp=1",
    ]
    if dump_dir:
        if dump_dir.exists():
            shutil.rmtree(dump_dir)
        dump_dir.mkdir(parents=True, exist_ok=True)
        args += ["--qa-dump", str(dump_dir), "--qa-dump-every", "15", "--qa-dump-max", "120"]
    if extra_args:
        args += extra_args

    proc = subprocess.Popen(args, cwd=str(exe.parent), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    res: Dict[str, Any] = {"ok": False, "root_len": len(str(game_dir)), "exited_early": False}
    try:
        hwnd = None
        deadline = time.monotonic() + 12.0
        while time.monotonic() < deadline and proc.poll() is None:
            hwnd = find_hwnd_for_pid(proc.pid)
            if hwnd:
                break
            time.sleep(0.15)
        if not hwnd or proc.poll() is not None:
            res["error"] = "window not created or exited early"
            res["returncode"] = proc.poll()
            return res

        # Dismiss 1.DAT & 2.DAT via Escape (matches qa_harness.py; never use --qa-skip-intro here)
        if wait_for_log_token(proc, log_path, start_size, "1.DAT", timeout_s=10.0):
            time.sleep(0.5)
        post_key_tap(hwnd, VK_ESCAPE, 0.15)
        if wait_for_log_token(proc, log_path, start_size, "2.DAT", timeout_s=10.0):
            time.sleep(0.5)
        post_key_tap(hwnd, VK_ESCAPE, 0.15)
        wait_for_log_token(proc, log_path, start_size, "HD 2D compositor active", timeout_s=10.0)
        time.sleep(0.8)

        # Click New Game center (960, 715) and dismiss 3.DAT prologue FMV into MP0102B bedroom
        for _ in range(3):
            post_left_click(hwnd, 960, 715)
            if wait_for_log_token(proc, log_path, start_size, "3.DAT", timeout_s=3.5):
                break
            if "mapW=832" in read_log_since(log_path, start_size):
                break
        if "mapW=832" not in read_log_since(log_path, start_size):
            time.sleep(1.0)
            post_key_tap(hwnd, VK_ESCAPE, 0.15)

        entered_bedroom = wait_for_log_token(proc, log_path, start_size, "mapW=832", timeout_s=12.0)
        expected_ok = True
        if expect_log_token:
            expected_ok = wait_for_log_token(
                proc, log_path, start_size, expect_log_token, timeout_s=75.0, hwnd=hwnd, tap_keys=True
            )
            for step in range(8):
                if proc.poll() is not None:
                    res["exited_early"] = True
                    res["crash_step"] = step
                    res["returncode"] = proc.returncode
                    break
                time.sleep(0.55)
                post_left_click(hwnd, 960, 540)
        else:
            # Let Xiahou Yi's mother wake-up & dream monologue typewrite naturally via left-click (NO VK_CONTROL!)
            for step in range(42):
                if proc.poll() is not None:
                    res["exited_early"] = True
                    res["crash_step"] = step
                    res["returncode"] = proc.returncode
                    break
                time.sleep(0.75)
                post_left_click(hwnd, 960, 540)

            # Open Camp Menu & click tabs, then exercise F8/F9/F1/EN<->ZH/F11
            if proc.poll() is None:
                post_key_tap(hwnd, VK_SPACE, 0.18)
                time.sleep(0.9)
                for cx, cy in ((660, 255), (1095, 255), (1530, 255)):
                    post_left_click(hwnd, cx, cy)
                    time.sleep(0.55)
                post_key_tap(hwnd, VK_ESCAPE, 0.12)
                time.sleep(0.35)

        if proc.poll() is None:
            post_key_tap(hwnd, VK_F8)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_F9)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_F11)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_F1)
            time.sleep(0.25)
            # Row 0 wraps via Up to Row 11 (Language): EN -> ZH -> EN
            post_key_tap(hwnd, VK_UP)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_RETURN)
            time.sleep(0.3)
            post_key_tap(hwnd, VK_RETURN)
            time.sleep(0.25)
            post_key_tap(hwnd, VK_TAB)
            time.sleep(0.25)
            post_key_tap(hwnd, VK_ESCAPE)
            time.sleep(0.2)
            user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
            try:
                proc.wait(timeout=6.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5.0)

        log_txt = read_log_since(log_path, start_size)
        has_exc = "UNHANDLED EXCEPTION" in log_txt
        has_blit = "Safe 1bpp glyph blitter guards applied" in log_txt
        has_spacing = "DrawMsg char spacing set to 0 px" in log_txt
        has_loc = "CFileLocator long-path hook applied cleanly" in log_txt
        has_f8 = "Hotkey F8: motion_interp=0" in log_txt
        has_f9 = "CRT mode switched" in log_txt
        entered_bedroom = entered_bedroom or ("mapW=832" in log_txt)
        res.update(
            {
                "has_unhandled_exception": has_exc,
                "has_safe_blit_log": has_blit,
                "has_spacing_0_log": has_spacing,
                "has_file_locator_log": has_loc,
                "entered_bedroom_mapW832": entered_bedroom,
                "has_f8_log": has_f8,
                "has_f9_log": has_f9,
                "expect_log_token": expect_log_token,
                "expect_log_token_ok": expected_ok,
                "log_lines": len(log_txt.splitlines()),
                "ok": (
                    (not res["exited_early"])
                    and (not has_exc)
                    and has_blit
                    and has_spacing
                    and has_loc
                    and entered_bedroom
                    and expected_ok
                    and has_f8
                    and has_f9
                ),
            }
        )
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5.0)
    return res


def run_smzz_stress(game_dir: Path) -> Dict[str, Any]:
    exe = game_dir / "Sm_win2.exe"
    log_path = game_dir / "smzz_runtime.log"
    start_size = reset_log_file(log_path)
    args = [
        str(exe), "--headless=1", "--widescreen=1", "--hd-2d=1",
        "--vwf=1", "--lang=en", "--motion-interp=1",
    ]
    proc = subprocess.Popen(args, cwd=str(exe.parent), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    res: Dict[str, Any] = {"ok": False, "root_len": len(str(game_dir)), "exited_early": False}
    try:
        hwnd = None
        deadline = time.monotonic() + 12.0
        while time.monotonic() < deadline and proc.poll() is None:
            hwnd = find_hwnd_for_pid(proc.pid)
            if hwnd:
                break
            time.sleep(0.15)
        if not hwnd or proc.poll() is not None:
            res["error"] = "window not created or exited early"
            res["returncode"] = proc.poll()
            return res

        # Match smzz/qa_harness.py: skip Logo.mov + Title.mov, start New Game, skip Movie_00.mov
        time.sleep(1.5)
        post_key_tap(hwnd, VK_ESCAPE)
        time.sleep(0.8)
        post_key_tap(hwnd, VK_ESCAPE)
        time.sleep(1.8)
        post_key_tap(hwnd, VK_RETURN)
        time.sleep(2.2)
        post_key_tap(hwnd, VK_RETURN)
        time.sleep(1.2)
        post_key_tap(hwnd, VK_ESCAPE)
        time.sleep(1.5)
        # Advance Stage 00 cave intro dialogue unskipped + exercise movement keys
        for step in range(24):
            if proc.poll() is not None:
                res["exited_early"] = True
                res["crash_step"] = step
                res["returncode"] = proc.returncode
                break
            time.sleep(0.45)
            post_key_tap(hwnd, VK_RETURN if step % 2 == 0 else VK_SPACE)
        if proc.poll() is None:
            for vk in (VK_RIGHT, VK_DOWN, VK_LEFT, VK_UP):
                post_key_tap(hwnd, vk)
                time.sleep(0.15)

        if proc.poll() is None:
            post_key_tap(hwnd, VK_F8)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_F9)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_F11)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_F1)
            time.sleep(0.25)
            post_key_tap(hwnd, VK_UP)
            time.sleep(0.15)
            post_key_tap(hwnd, VK_RETURN)
            time.sleep(0.3)
            post_key_tap(hwnd, VK_RETURN)
            time.sleep(0.25)
            post_key_tap(hwnd, VK_TAB)
            time.sleep(0.25)
            post_key_tap(hwnd, VK_ESCAPE)
            time.sleep(0.2)
            user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
            try:
                proc.wait(timeout=6.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5.0)

        log_txt = read_log_since(log_path, start_size)
        has_exc = "UNHANDLED EXCEPTION" in log_txt
        has_f8 = "Hotkey F8: motion_interp=0" in log_txt
        has_f9 = "Hotkey F9: crt_mode=" in log_txt
        res.update({
            "has_unhandled_exception": has_exc,
            "has_f8_log": has_f8,
            "has_f9_log": has_f9,
            "log_lines": len(log_txt.splitlines()),
        })
        res["ok"] = (not res["exited_early"]) and (not has_exc) and has_f8 and has_f9
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5.0)
    return res


def run_hsj_stress(game_dir: Path) -> Dict[str, Any]:
    exe = game_dir / "Exe" / "HsjNative.exe"
    log_path = game_dir / "Exe" / "hsj_runtime.log"
    scenes = [
        "title", "dialogue", "field", "camp_status", "camp_items",
        "camp_souls", "camp_alchemy", "camp_save", "shop", "battle",
    ]
    failed: List[Dict[str, Any]] = []
    field_f8_ok = False
    for sc in scenes:
        start_size = reset_log_file(log_path)
        args = [
            str(exe), "--headless=1", "--widescreen=1", "--hd-2d=1",
            "--vwf=1", "--lang=en", "--motion-interp=1",
            "--qa-scene", sc,
        ]
        if sc == "battle":
            args += ["--qa-battle", "1"]
        elif sc == "shop":
            args += ["--qa-shop", "1"]
        proc = subprocess.Popen(args, cwd=str(exe.parent), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            hwnd = None
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline and proc.poll() is None:
                hwnd = find_hwnd_for_pid(proc.pid)
                if hwnd:
                    break
                time.sleep(0.1)
            if not hwnd or proc.poll() is not None:
                failed.append({"scene": sc, "error": "exited early", "rc": proc.poll()})
                continue
            for step in range(4):
                if proc.poll() is not None:
                    break
                time.sleep(0.32)
                if sc in ("dialogue", "battle"):
                    post_key_tap(hwnd, VK_RETURN)
                elif sc.startswith("camp_") or sc == "shop":
                    post_key_tap(hwnd, VK_DOWN if step % 2 == 0 else VK_TAB)
            if sc == "field" and proc.poll() is None:
                post_key_tap(hwnd, VK_F8)
                time.sleep(0.15)
                post_key_tap(hwnd, VK_F9)
                time.sleep(0.15)
                post_key_tap(hwnd, VK_F11)
                time.sleep(0.15)
                post_key_tap(hwnd, VK_F1)
                time.sleep(0.15)
                post_key_tap(hwnd, VK_UP)
                time.sleep(0.15)
                post_key_tap(hwnd, VK_RETURN)
                time.sleep(0.2)
                post_key_tap(hwnd, VK_RETURN)
                time.sleep(0.15)
                post_key_tap(hwnd, VK_TAB)
                time.sleep(0.15)
                post_key_tap(hwnd, VK_ESCAPE)
            if proc.poll() is not None:
                failed.append({"scene": sc, "error": "crashed", "rc": proc.poll()})
            else:
                user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
                try:
                    proc.wait(timeout=5.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=5.0)
            log_txt = read_log_since(log_path, start_size)
            if sc == "field" and "Hotkey F8: motion_interp=0" in log_txt:
                field_f8_ok = True
            if "UNHANDLED EXCEPTION" in log_txt:
                failed.append({"scene": sc, "error": "UNHANDLED EXCEPTION in log"})
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5.0)
    return {
        "ok": len(failed) == 0 and field_f8_ok,
        "scenes_tested": len(scenes),
        "field_f8_ok": field_f8_ok,
        "failed": failed,
        "root_len": len(str(game_dir)),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Deep anti-crash stress suite for Tiandi Jie Trilogy.")
    parser.add_argument("--static-only", action="store_true")
    parser.add_argument("--skip-borderless-live", action="store_true")
    parser.add_argument("--games", nargs="*", choices=("smzz", "ychjl", "hsj"), default=["smzz", "ychjl", "hsj"])
    parser.add_argument("--ychjl-dump-dir", type=Path, default=None)
    parser.add_argument("--json-out", type=Path, default=None)
    args = parser.parse_args()

    results: Dict[str, Any] = {"ok": True, "games": {}}
    for slug in args.games:
        gdir = RELEASE_DIRS[slug]
        g_res: Dict[str, Any] = {"release_dir": str(gdir), "root_len": len(str(gdir))}
        if slug == "ychjl":
            g_res["static"] = audit_ychjl_static(gdir)
        elif slug == "smzz":
            g_res["static"] = audit_smzz_static(gdir)
        elif slug == "hsj":
            g_res["static"] = audit_hsj_static(gdir)
        if not g_res["static"]["ok"]:
            results["ok"] = False

        if not args.static_only:
            ini_rel = {"smzz": "smzz_runtime.ini", "ychjl": "exe/ychjl_runtime.ini", "hsj": "Exe/hsj_runtime.ini"}[slug]
            try:
                with IniBackupGuard([gdir / ini_rel]):
                    if not args.skip_borderless_live:
                        exe_rel = {"smzz": "Sm_win2.exe", "ychjl": "exe/RPG.exe", "hsj": "Exe/HsjNative.exe"}[slug]
                        exe_p = gdir / exe_rel
                        b_extra = ["--qa-skip-intro=1"] if slug == "hsj" else []
                        g_res["borderless_frame0"] = verify_frame0_borderless(exe_p, exe_p.parent, b_extra)
                        if not g_res["borderless_frame0"]["ok"]:
                            results["ok"] = False

                    if slug == "ychjl":
                        g_res["live_release"] = run_ychjl_wakeup_stress(gdir, args.ychjl_dump_dir)
                        base, junc = make_deep_junction(gdir, "ychjl")
                        try:
                            warp_res = run_ychjl_wakeup_stress(
                                junc, None, [r"--qa-warp-map=MP0101\MPMP0101.SCI"],
                                expect_log_token="QA warp triggered",
                            )
                            battle_res = run_ychjl_wakeup_stress(
                                junc, None, ["--qa-trigger-battle=1"],
                                expect_log_token="QA battle triggered",
                            )
                            g_res["live_deep_path"] = {
                                "ok": warp_res["ok"] and battle_res["ok"],
                                "root_len": warp_res["root_len"],
                                "warp_mp0101": warp_res,
                                "battle_group1": battle_res,
                            }
                        finally:
                            remove_deep_junction(base, junc)
                    elif slug == "smzz":
                        g_res["live_release"] = run_smzz_stress(gdir)
                        base, junc = make_deep_junction(gdir, "smzz")
                        try:
                            g_res["live_deep_path"] = run_smzz_stress(junc)
                        finally:
                            remove_deep_junction(base, junc)
                    elif slug == "hsj":
                        g_res["live_release"] = run_hsj_stress(gdir)
                        base, junc = make_deep_junction(gdir, "hsj")
                        try:
                            g_res["live_deep_path"] = run_hsj_stress(junc)
                        finally:
                            remove_deep_junction(base, junc)
            finally:
                cleanup_release_logs(gdir)

            if not g_res["live_release"]["ok"] or not g_res["live_deep_path"]["ok"]:
                results["ok"] = False

        results["games"][slug] = g_res

    txt = json.dumps(results, indent=2)
    print(txt)
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(txt, encoding="utf-8")
    return 0 if results["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
