"""Deterministic headless multi-screen QA capture harness for smzz (1999).

Launches Sm_win2.exe strictly with --headless (zero visible window, zero audio),
drives scenes via PostMessageW to the exact child PID's HWND + temporary synthetic
GAMEDATA.GCF / GD00.GSF saves (with guaranteed backup/restore), and collects
representative 1920x1080 PNG screenshots across all 7 visual families into
work/smzz/_diag/qa_phase5_full/.
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
import os
import shutil
import struct
import subprocess
import time
from pathlib import Path
from typing import Callable, Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_GAME_DIR = REPO_ROOT / "work" / "smzz" / "game"
DEFAULT_OUT_DIR = REPO_ROOT / "work" / "smzz" / "_diag" / "qa_phase5_full"

# Win32 message & virtual-key constants
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101

VK_RETURN = 0x0D
VK_ESCAPE = 0x1B
VK_LEFT = 0x25
VK_UP = 0x26
VK_RIGHT = 0x27
VK_DOWN = 0x28

MIN_GCF_SIZE = 8 + 0xF20

user32 = ctypes.windll.user32
EnumWindowsProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


def find_hwnd_for_pid(pid: int, timeout_sec: float = 10.0) -> Optional[int]:
    """Locate the main top-level HWND belonging exclusively to `pid`."""
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        found: List[int] = []

        def _cb(hwnd: int, _lparam: int) -> bool:
            proc_id = wintypes.DWORD(0)
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(proc_id))
            if proc_id.value == pid:
                # Prefer top-level window with a title or non-empty class
                cls_buf = ctypes.create_unicode_buffer(128)
                user32.GetClassNameW(hwnd, cls_buf, 128)
                cls = cls_buf.value
                if cls not in ("IME", "MSCTFIME UI", "DDrawWnd"):
                    found.append(hwnd)
            return True

        user32.EnumWindows(EnumWindowsProc(_cb), 0)
        if found:
            return found[0]
        time.sleep(0.05)
    return None


def post_key(hwnd: int, vk: int, hold_sec: float = 0.06) -> None:
    """Post a virtual key press directly to a hidden HWND without taking focus."""
    user32.PostMessageW(hwnd, WM_KEYDOWN, vk, 0x00000001)
    time.sleep(hold_sec)
    user32.PostMessageW(hwnd, WM_KEYUP, vk, 0xC0000001)


def write_bytes_atomic(path: Path, data: bytes) -> None:
    """Atomically write `data` to `path` via a sibling temp file + os.replace."""
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def write_json_atomic(path: Path, obj: object) -> None:
    write_bytes_atomic(path, json.dumps(obj, indent=2).encode("utf-8"))


def xor_a5(data: bytes) -> bytes:
    return bytes(b ^ 0xA5 for b in data)


def build_synthetic_gcf(base_gcf_bytes: bytes, turn: int) -> bytes:
    """Clone a valid GAMEDATA.GCF and override CGameController::turn (+0x04 inside GC)."""
    if len(base_gcf_bytes) < MIN_GCF_SIZE:
        raise ValueError(f"base_gcf_bytes too short ({len(base_gcf_bytes)} < {MIN_GCF_SIZE})")
    dec = bytearray(xor_a5(base_gcf_bytes))
    # GAMEDATA.GCF layout: [0..8] counts, [8..8+0xF20] CGameController
    # CGameController+0x04 = current turn number (read by CStageSystem @ 0x44A549 & 0x44A68D & 0x44A14E)
    struct.pack_into("<I", dec, 8 + 4, int(turn))
    return xor_a5(bytes(dec))


def build_synthetic_gsf(
    base_gcf_bytes: bytes,
    *,
    stage: int = 0,
    turn: int = 1,
    rpg_idx: int = 0,
    camp_idx: int = -1,
    leader_level: int = 1,
    gold: Optional[int] = None,
) -> bytes:
    """Construct a valid GD00.GSF save (26 B CSaveFileInfo header + 0xF20 B XOR-0xA5 CGameController)."""
    _ = gold  # CGameController+0x08 is initialized to 5 @ 0x00416930 (NOT gold); preserve verbatim from GCF.
    if len(base_gcf_bytes) < MIN_GCF_SIZE:
        raise ValueError(f"base_gcf_bytes too short ({len(base_gcf_bytes)} < {MIN_GCF_SIZE})")
    dec_gcf = xor_a5(base_gcf_bytes)
    gc = bytearray(dec_gcf[8 : 8 + 0xF20])
    struct.pack_into("<i", gc, 0x00, int(stage))
    struct.pack_into("<i", gc, 0x04, int(turn))
    struct.pack_into("<i", gc, 0x0C, int(rpg_idx))
    struct.pack_into("<i", gc, 0x10, int(camp_idx))

    # 26-byte unencrypted CSaveFileInfo header verified in CSfMan::DrawSlots (0x0043D8A5..0x0043D9B6):
    # +0x00 i32 stage (!= -1 valid), +0x04 i32 leader_level, +0x08..+0x19 18-byte ASCII date/time ("MM/DD/YY HH:MM")
    hdr = bytearray(0x1A)
    struct.pack_into("<ii", hdr, 0, int(stage), int(leader_level))
    stamp = b"12/18/26 14:30"
    hdr[8 : 8 + len(stamp)] = stamp
    return bytes(hdr) + xor_a5(bytes(gc))


class SaveBackupGuard:
    """Context manager guaranteeing backup & atomic restoration of GAMEDATA.GCF and GD00.GSF."""

    def __init__(self, game_dir: Path) -> None:
        self.game_dir = game_dir
        self._backups: Dict[Path, Optional[bytes]] = {}
        self._targets = [game_dir / "GAMEDATA.GCF", game_dir / "GD00.GSF"]

    def __enter__(self) -> "SaveBackupGuard":
        for p in self._targets:
            self._backups[p] = p.read_bytes() if p.exists() else None
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        for p, orig in self._backups.items():
            if orig is None:
                if p.exists():
                    p.unlink()
            else:
                write_bytes_atomic(p, orig)


def frame_stats(png_path: Path) -> Dict[str, float]:
    """Compute brightness/non-black/edge-pillarbox stats on a captured PNG."""
    im = Image.open(png_path).convert("RGB")
    arr = np.asarray(im, dtype=np.uint8)
    h, w, _ = arr.shape
    luma = arr.mean(axis=2)
    mean_luma = float(luma.mean())
    nonblack_ratio = float((luma > 8.0).mean())
    bar_w = max(1, w // 10)
    ctr_pad = max(1, w // 8)
    left_bar = float(luma[:, :bar_w].mean())
    right_bar = float(luma[:, -bar_w:].mean())
    center_luma = float(luma[:, ctr_pad:-ctr_pad].mean()) if w > ctr_pad * 2 else mean_luma
    return {
        "width": w,
        "height": h,
        "is_1080p": bool(w == 1920 and h == 1080),
        "mean_luma": round(mean_luma, 2),
        "nonblack_ratio": round(nonblack_ratio, 4),
        "left_bar_luma": round(left_bar, 2),
        "right_bar_luma": round(right_bar, 2),
        "center_luma": round(center_luma, 2),
        "is_widescreen_16_9": bool(left_bar > 6.0 and right_bar > 6.0),
    }


def is_complete_png(p: Path) -> bool:
    try:
        sz = p.stat().st_size
        if sz < 24:
            return False
        with p.open("rb") as f:
            f.seek(sz - 12)
            tail = f.read(12)
        return tail[4:8] == b"IEND"
    except OSError:
        return False


def list_dumped_frames(dump_dir: Path) -> List[Path]:
    if not dump_dir.exists():
        return []
    return [p for p in sorted(dump_dir.glob("frame_*.png")) if is_complete_png(p)]


def wait_for_frames(dump_dir: Path, min_count: int, timeout_sec: float = 12.0) -> List[Path]:
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        frames = list_dumped_frames(dump_dir)
        if len(frames) >= min_count:
            return frames
        time.sleep(0.1)
    return list_dumped_frames(dump_dir)


def run_headless_session(
    game_dir: Path,
    dump_dir: Path,
    extra_args: Sequence[str],
    driver: Callable[[int, Path], None],
    *,
    crt_mode: int = 0,
    dump_every: int = 2,
    dump_max: int = 120,
    timeout_sec: float = 30.0,
) -> List[Path]:
    """Launch Sm_win2.exe strictly headless, run `driver(hwnd, dump_dir)`, and kill ONLY its PID."""
    if dump_dir.exists():
        shutil.rmtree(dump_dir)
    dump_dir.mkdir(parents=True, exist_ok=True)

    exe = game_dir / "Sm_win2.exe"
    cmd = [
        str(exe),
        "--headless",
        "--lang=en",
        "--hd-2d=1",
        f"--crt={crt_mode}",
        "--qa-dump",
        str(dump_dir),
        f"--qa-dump-every={dump_every}",
        f"--qa-dump-max={dump_max}",
        *extra_args,
    ]
    proc = subprocess.Popen(cmd, cwd=str(game_dir))
    try:
        hwnd = find_hwnd_for_pid(proc.pid, timeout_sec=min(10.0, timeout_sec))
        if hwnd is None:
            raise RuntimeError(f"Sm_win2.exe (PID {proc.pid}) did not create HWND within timeout")
        driver(hwnd, dump_dir)
        time.sleep(0.35)
    finally:
        # Strictly terminate ONLY the exact child PID created here (never by image name)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=4.0)
    return list_dumped_frames(dump_dir)


def skip_intro_to_title_menu(hwnd: int, dump_dir: Path) -> None:
    """Skip Logo.mov + Title.mov and wait until Title.saf 4x + VWF menu are visible."""
    wait_for_frames(dump_dir, 2, timeout_sec=8.0)
    post_key(hwnd, VK_ESCAPE)
    time.sleep(0.6)
    post_key(hwnd, VK_ESCAPE)
    # Wait for Title.saf intro anim + menu box open (state 3->4->5->6->7)
    time.sleep(1.8)
    post_key(hwnd, VK_RETURN)  # Skip Title.saf entry animation if still in state 4
    time.sleep(2.2)


def pick_best_nonblack_frame(frames: Sequence[Path], min_luma: float = 8.0, prefer_last: bool = True) -> Optional[Path]:
    candidates = list(reversed(frames)) if prefer_last else list(frames)
    best: Optional[Tuple[float, Path]] = None
    for p in candidates:
        st = frame_stats(p)
        if st["center_luma"] >= min_luma:
            return p
        if best is None or st["center_luma"] > best[0]:
            best = (st["center_luma"], p)
    return best[1] if best else None


def capture_fmv(
    game_dir: Path,
    raw_root: Path,
    out_dir: Path,
    name: str,
    movie_rel: str,
    start_frame: int,
    wait_frames: int = 4,
    timeout_sec: float = 15.0,
) -> Dict:
    dump_dir = (raw_root / name).resolve()
    frames = run_headless_session(
        game_dir,
        dump_dir,
        [f"--qa-movie={movie_rel}", f"--qa-movie-frame={start_frame}"],
        lambda _hwnd, d: wait_for_frames(d, wait_frames, timeout_sec=timeout_sec),
        dump_every=1,
        dump_max=10,
        timeout_sec=timeout_sec,
    )
    chosen = pick_best_nonblack_frame(frames, min_luma=5.0, prefer_last=True)
    if not chosen:
        raise RuntimeError(f"No frames captured for {name} ({movie_rel} @ {start_frame})")
    dst = out_dir / f"{name}.png"
    shutil.copy2(chosen, dst)
    st = frame_stats(dst)
    return {"scene": name, "movie": movie_rel, "frame": start_frame, "image": str(dst), "total_dumped": len(frames), **st}


def capture_title_4x(game_dir: Path, raw_root: Path, out_dir: Path) -> Dict:
    dump_dir = raw_root / "04_title_4x"
    frames = run_headless_session(
        game_dir,
        dump_dir,
        [],
        skip_intro_to_title_menu,
        dump_every=3,
        dump_max=60,
    )
    chosen = pick_best_nonblack_frame(frames[-10:], min_luma=15.0, prefer_last=True) or frames[-1]
    dst = out_dir / "04_title_4x.png"
    shutil.copy2(chosen, dst)
    return {"scene": "04_title_4x", "image": str(dst), "total_dumped": len(frames), **frame_stats(dst)}


def capture_newgame_tanm_and_dialogue(game_dir: Path, raw_root: Path, out_dir: Path) -> List[Dict]:
    """Start New Game -> skip Movie_00 -> advance cave intro -> capture TANM_00.SAF (4:3 golden card) + CMessageBox Face 4x."""
    dump_dir = (raw_root / "05_newgame").resolve()
    marks: Dict[str, int] = {}

    def _drive(hwnd: int, d: Path) -> None:
        skip_intro_to_title_menu(hwnd, d)
        # Select Start (index 0)
        post_key(hwnd, VK_RETURN)
        time.sleep(1.2)
        # Skip Movie_00.mov opening FMV
        post_key(hwnd, VK_ESCAPE)
        marks["after_esc_movie00"] = len(list_dumped_frames(d))
        time.sleep(2.5)
        # Advance through Stage 00 cave intro dialogue until TANM_00.SAF (4:3 golden chapter card) appears!
        for step in range(135):
            post_key(hwnd, VK_RETURN)
            time.sleep(0.22)
            if step >= 20 and step % 4 == 0:
                cur = list_dumped_frames(d)
                if cur:
                    st = frame_stats(cur[-1])
                    if not st["is_widescreen_16_9"] and st["center_luma"] > 35.0:
                        marks["tanm_detected"] = len(cur)
                        time.sleep(0.9)
                        break
        time.sleep(1.5)

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [],
        _drive,
        dump_every=6,
        dump_max=450,
        timeout_sec=75.0,
    )
    results: List[Dict] = []
    a = marks.get("after_esc_movie00", 0)
    post_frames = frames[a:] if a < len(frames) else frames
    # TANM_00.SAF is 4:3 pillarboxed (left_bar < 4, right_bar < 4) with warm golden brocade (R > B + 20)
    best_tanm = (-1.0, post_frames[-1] if post_frames else frames[-1])
    for p in post_frames:
        st = frame_stats(p)
        if not st["is_widescreen_16_9"] and st["center_luma"] > 35.0:
            arr = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)
            ctr = arr[200:880, 420:1500, :]
            gold_score = float(((ctr[:, :, 0] - ctr[:, :, 2]) > 25.0).mean()) * st["center_luma"]
            if gold_score > best_tanm[0]:
                best_tanm = (gold_score, p)
    dst_tanm = out_dir / "05a_tanm_00.png"
    shutil.copy2(best_tanm[1], dst_tanm)
    results.append({"scene": "05a_tanm_00", "gold_score": round(best_tanm[0], 2), "image": str(dst_tanm), "total_dumped": len(frames), **frame_stats(dst_tanm)})

    # Pick two dialogue frames with CMessageBox + Face 4x (warm parchment box at bottom band y in [760..1040])
    dlg_scored: List[Tuple[float, Path]] = []
    for p in post_frames:
        arr = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)
        bot = arr[760:1040, 320:1600, :]
        # CMessageBox has warm beige/parchment pixels (R>170, G>140, B>90, R>B+25) + dark text inside
        parch = float(((bot[:, :, 0] > 165.0) & (bot[:, :, 1] > 135.0) & (bot[:, :, 0] - bot[:, :, 2] > 20.0)).mean())
        if parch > 0.18:
            dlg_scored.append((parch, p))
    if dlg_scored:
        picks = [dlg_scored[len(dlg_scored) // 4][1], dlg_scored[(len(dlg_scored) * 3) // 4][1]]
    else:
        picks = [post_frames[len(post_frames) // 3], post_frames[(len(post_frames) * 2) // 3]]
    for tag, p in zip(["05b_dialogue_face_4x", "05c_dialogue_face_4x_2"], picks):
        dst = out_dir / f"{tag}.png"
        shutil.copy2(p, dst)
        results.append({"scene": tag, "image": str(dst), **frame_stats(dst)})
    return results


def capture_battle_ws_and_turn11(game_dir: Path, raw_root: Path, out_dir: Path, base_gcf: bytes) -> List[Dict]:
    """Load synthetic GAMEDATA.GCF (turn=10) via Continue -> capture Widescreen 16:9, Man_pro 4x, Map_vie 4x, Menu."""
    (game_dir / "GAMEDATA.GCF").write_bytes(build_synthetic_gcf(base_gcf, turn=10))
    dump_dir = raw_root / "06_battle_turn11"
    marks: Dict[str, int] = {}

    def _drive(hwnd: int, d: Path) -> None:
        skip_intro_to_title_menu(hwnd, d)
        # Menu order: 0=Start, 1=Load, 2=Continue, 3=Quit
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_RETURN)
        time.sleep(2.2)
        marks["battle_loaded"] = len(list_dumped_frames(d))
        # Press ESC to deselect unit, then F1 on Yin Jianping for CManProfile (MAN_PRO + MAN_FACE 4x)
        post_key(hwnd, VK_ESCAPE)
        time.sleep(0.5)
        post_key(hwnd, 0x70)  # VK_F1 = CManProfile
        time.sleep(1.2)
        marks["man_pro"] = len(list_dumped_frames(d))
        post_key(hwnd, VK_ESCAPE)
        time.sleep(0.6)
        # Press F2 for CMapView (MAP_VIE 4x)
        post_key(hwnd, 0x71)  # VK_F2 = CMapView
        time.sleep(1.2)
        marks["map_view"] = len(list_dumped_frames(d))
        post_key(hwnd, VK_ESCAPE)
        time.sleep(0.6)
        # Move cursor to empty tile (LEFT x2) and press ENTER to open Battle System Menu
        post_key(hwnd, VK_LEFT)
        time.sleep(0.2)
        post_key(hwnd, VK_LEFT)
        time.sleep(0.2)
        post_key(hwnd, VK_RETURN)
        time.sleep(1.0)
        marks["battle_menu"] = len(list_dumped_frames(d))

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [],
        _drive,
        dump_every=4,
        dump_max=220,
        timeout_sec=40.0,
    )
    results: List[Dict] = []
    if frames:
        for tag, key in [
            ("06a_battle_widescreen", "battle_loaded"),
            ("06b_man_pro_4x", "man_pro"),
            ("06c_map_view_4x", "map_view"),
            ("06d_battle_menu", "battle_menu"),
        ]:
            idx = max(0, min(marks.get(key, len(frames) - 1) - 1, len(frames) - 1))
            dst = out_dir / f"{tag}.png"
            shutil.copy2(frames[idx], dst)
            results.append({"scene": tag, "image": str(dst), "marks": marks, "total_dumped": len(frames), **frame_stats(dst)})
    return results


def open_battle_system_menu(hwnd: int) -> None:
    """From Stage 00 battle start (Yin Jianping selected), deselect, step to empty tile, and open 4-icon menu."""
    post_key(hwnd, VK_ESCAPE)
    time.sleep(0.5)
    post_key(hwnd, VK_LEFT)
    time.sleep(0.25)
    post_key(hwnd, VK_LEFT)
    time.sleep(0.25)
    post_key(hwnd, VK_RETURN)
    # Wait full 1.4s for the 4-icon battle system bar to finish sliding in before sending arrows
    time.sleep(1.4)


def capture_battle_misbri_and_turn11(game_dir: Path, raw_root: Path, out_dir: Path, base_gcf: bytes) -> List[Dict]:
    """Load synthetic GAMEDATA.GCF (turn=10) -> capture CMisBri (icon 2) + End Turn (icon 3) -> ALLY PHASE T. 11."""
    (game_dir / "GAMEDATA.GCF").write_bytes(build_synthetic_gcf(base_gcf, turn=10))
    dump_dir = (raw_root / "06_misbri_turn11").resolve()
    marks: Dict[str, int] = {}

    def _drive(hwnd: int, d: Path) -> None:
        skip_intro_to_title_menu(hwnd, d)
        # Continue (index 2)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_RETURN)
        time.sleep(2.4)
        marks["battle_loaded"] = len(list_dumped_frames(d))
        open_battle_system_menu(hwnd)
        # Battle Menu Level 1 (0x44C30C): 0=System submenu, 1=Config, 2=MAP_VIE (0xC9), 3=End Turn (0xCA)
        # Press RETURN on icon 0 -> enters System Submenu Level 2: 0=Save(0xCB), 1=Load(0xCC), 2=CMisBri(0xCD), 3=Quit(0xCE)
        post_key(hwnd, VK_RETURN)
        time.sleep(1.2)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.3)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.3)
        post_key(hwnd, VK_RETURN)
        time.sleep(1.5)
        marks["mis_bri"] = len(list_dumped_frames(d))
        # Close CMisBri -> back to map, then re-open Level 1 menu and select Icon 3 (0xCA) = End Turn
        post_key(hwnd, VK_ESCAPE)
        time.sleep(0.8)
        post_key(hwnd, VK_ESCAPE)
        time.sleep(0.6)
        post_key(hwnd, VK_RETURN)
        time.sleep(1.4)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.25)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.25)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.25)
        post_key(hwnd, VK_RETURN)
        time.sleep(0.9)
        marks["end_turn_prompt"] = len(list_dumped_frames(d))
        # Confirm End Turn (Yes = LEFT + RETURN)
        post_key(hwnd, VK_LEFT)
        time.sleep(0.3)
        post_key(hwnd, VK_RETURN)
        marks["after_end_turn"] = len(list_dumped_frames(d))
        # Wait full 20s through Enemy Phase (T. 10) + AI actions -> Ally Phase (T. 11)
        time.sleep(20.0)
        marks["after_ally_phase"] = len(list_dumped_frames(d))

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [],
        _drive,
        dump_every=6,
        dump_max=500,
        timeout_sec=65.0,
    )
    results: List[Dict] = []
    if frames:
        b_idx = max(0, min(marks.get("battle_loaded", 1) - 1, len(frames) - 1))
        dst_b = out_dir / "06a_battle_widescreen.png"
        shutil.copy2(frames[b_idx], dst_b)
        results.append({"scene": "06a_battle_widescreen", "image": str(dst_b), **frame_stats(dst_b)})

        mb_idx = max(0, min(marks.get("mis_bri", 1) - 1, len(frames) - 1))
        dst_mb = out_dir / "06e_mis_bri.png"
        shutil.copy2(frames[mb_idx], dst_mb)
        results.append({"scene": "06e_mis_bri", "image": str(dst_mb), "marks": marks, "total_dumped": len(frames), **frame_stats(dst_mb)})

        # Search frames after end_turn for Cha_tur banners:
        # Compare each frame's center ribbon (y=410..670, x=300..1620) against the steady-state battle map (turn_frames[-1]).
        # ENEMY PHASE T. 10 occurs early (crimson banner), ALLY PHASE T. 11 occurs right before turn_frames settles (blue/gold banner).
        a = marks.get("after_end_turn", mb_idx)
        turn_frames = frames[a:]
        if turn_frames:
            ref_band = np.asarray(Image.open(turn_frames[-1]).convert("RGB"), dtype=np.float32)[410:670, 300:1620, :]
            best_enemy = (0.0, turn_frames[0])
            best_ally = (0.0, turn_frames[-1])
            n_t = len(turn_frames)
            for idx_t, p in enumerate(turn_frames):
                arr = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)
                band = arr[410:670, 300:1620, :]
                r, g, b = band[:, :, 0], band[:, :, 1], band[:, :, 2]
                # Crimson ENEMY PHASE banner + white/gold T. 1 0 digits
                red_score = float(((r - b > 55.0) & (r > 125.0) & (g < 95.0)).mean())
                # ALLY PHASE T. 1 1 banner: bright gold/cyan/white banner difference over dark cave floor
                diff_px = np.abs(band - ref_band).mean(axis=2)
                ally_score = float(((diff_px > 45.0) & ((r > 165.0) | (b > 145.0))).mean())
                if idx_t < int(n_t * 0.45) and red_score > best_enemy[0]:
                    best_enemy = (red_score, p)
                if idx_t >= int(n_t * 0.45) and idx_t < n_t - 2 and ally_score > best_ally[0]:
                    best_ally = (ally_score, p)
            dst_en = out_dir / "06f_enemy_phase_t10.png"
            shutil.copy2(best_enemy[1], dst_en)
            results.append({"scene": "06f_enemy_phase_t10", "score": round(best_enemy[0], 4), "image": str(dst_en), **frame_stats(dst_en)})
            dst_al = out_dir / "06g_ally_phase_t11.png"
            shutil.copy2(best_ally[1], dst_al)
            results.append({"scene": "06g_ally_phase_t11", "score": round(best_ally[0], 4), "image": str(dst_al), **frame_stats(dst_al)})
    return results


def capture_battle_turn11_banners(game_dir: Path, raw_root: Path, out_dir: Path, base_gcf: bytes) -> List[Dict]:
    """Standalone clean turn=10 -> End Turn session to capture ENEMY PHASE T. 10 and ALLY PHASE T. 11 banners."""
    (game_dir / "GAMEDATA.GCF").write_bytes(build_synthetic_gcf(base_gcf, turn=10))
    dump_dir = (raw_root / "06_turn11_clean").resolve()
    marks: Dict[str, int] = {}

    def _drive(hwnd: int, d: Path) -> None:
        skip_intro_to_title_menu(hwnd, d)
        # Continue (index 2)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_RETURN)
        time.sleep(2.4)
        open_battle_system_menu(hwnd)
        # Level 1 Icon 3 (0xCA) = End Turn
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.35)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.35)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.35)
        post_key(hwnd, VK_RETURN)
        time.sleep(1.0)
        # Confirm Yes (LEFT + RETURN)
        post_key(hwnd, VK_LEFT)
        time.sleep(0.35)
        post_key(hwnd, VK_RETURN)
        marks["after_end_turn"] = len(list_dumped_frames(d))
        # Wait full 19s through Enemy Phase (T. 10) + AI moves -> Ally Phase (T. 11)
        time.sleep(19.0)

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [],
        _drive,
        dump_every=8,
        dump_max=400,
        timeout_sec=55.0,
    )
    results: List[Dict] = []
    if frames:
        a = marks.get("after_end_turn", 0)
        turn_frames = [p for p in (frames[a:] if a < len(frames) else frames) if frame_stats(p)["is_widescreen_16_9"]]
        if turn_frames:
            ref_band = np.asarray(Image.open(turn_frames[-1]).convert("RGB"), dtype=np.float32)[410:670, 300:1620, :]
            best_enemy = (0.0, turn_frames[0])
            best_ally = (0.0, turn_frames[-1])
            n_t = len(turn_frames)
            for idx_t, p in enumerate(turn_frames):
                arr = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)
                band = arr[410:670, 300:1620, :]
                r, g, b = band[:, :, 0], band[:, :, 1], band[:, :, 2]
                # ENEMY PHASE T. 1 0: crimson ribbon + bright digits
                red_score = float(((r - b > 55.0) & (r > 125.0) & (g < 95.0)).mean())
                # ALLY PHASE T. 1 1: bright Cha_tur banner difference over dark cave map
                diff_px = np.abs(band - ref_band).mean(axis=2)
                ally_score = float((((b > 120.0) & (b - r > 22.0)) | ((diff_px > 50.0) & ((r > 165.0) | (g > 165.0)))).mean())
                if idx_t < int(n_t * 0.40) and red_score > best_enemy[0]:
                    best_enemy = (red_score, p)
                if idx_t >= int(n_t * 0.45) and idx_t < max(int(n_t * 0.45) + 1, n_t - 2) and ally_score > best_ally[0]:
                    best_ally = (ally_score, p)
            dst_en = out_dir / "06f_enemy_phase_t10.png"
            shutil.copy2(best_enemy[1], dst_en)
            results.append({"scene": "06f_enemy_phase_t10", "score": round(best_enemy[0], 4), "image": str(dst_en), **frame_stats(dst_en)})
            dst_al = out_dir / "06g_ally_phase_t11.png"
            shutil.copy2(best_ally[1], dst_al)
            results.append({"scene": "06g_ally_phase_t11", "score": round(best_ally[0], 4), "image": str(dst_al), **frame_stats(dst_al)})
    return results


def capture_gameover_4x(game_dir: Path, raw_root: Path, out_dir: Path, base_gcf: bytes) -> Dict:
    """Load synthetic GAMEDATA.GCF (turn=99) -> End Turn -> turn 100 >= 0x64 triggers 0x516 CGameOverProcessor (GAMEOVER.SAF 4x)."""
    (game_dir / "GAMEDATA.GCF").write_bytes(build_synthetic_gcf(base_gcf, turn=99))
    dump_dir = (raw_root / "09_gameover_4x").resolve()
    marks: Dict[str, int] = {}

    def _drive(hwnd: int, d: Path) -> None:
        skip_intro_to_title_menu(hwnd, d)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_RETURN)
        time.sleep(2.4)
        open_battle_system_menu(hwnd)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.25)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.25)
        post_key(hwnd, VK_RIGHT)
        time.sleep(0.25)
        post_key(hwnd, VK_RETURN)
        time.sleep(0.9)
        post_key(hwnd, VK_LEFT)
        time.sleep(0.3)
        post_key(hwnd, VK_RETURN)
        marks["after_end_turn"] = len(list_dumped_frames(d))
        # Wait full 22s so Enemy Phase finishes + GAMEOVER.SAF DEFEAT 4x + crimson petals fully fade in!
        time.sleep(22.0)
        marks["end"] = len(list_dumped_frames(d))

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [],
        _drive,
        dump_every=4,
        dump_max=450,
        timeout_sec=60.0,
    )
    a = marks.get("after_end_turn", 0)
    tail = frames[a:] if a < len(frames) else frames
    # Game Over is 4:3 pillarboxed (not is_widescreen_16_9) with crimson DEFEAT glow/petals
    go_cands = []
    for p in tail:
        st = frame_stats(p)
        if not st["is_widescreen_16_9"] and st["center_luma"] > 18.0:
            arr = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)
            ctr = arr[150:930, 420:1500, :]
            red_px = float(((ctr[:, :, 0] > 145.0) & (ctr[:, :, 1] < 65.0) & (ctr[:, :, 2] < 65.0)).mean())
            if red_px > 0.005:
                go_cands.append((st["center_luma"], red_px, p))
    chosen = max(go_cands[-15:], key=lambda t: t[0])[2] if go_cands else frames[-1]
    dst = out_dir / "09_gameover_4x.png"
    shutil.copy2(chosen, dst)
    return {"scene": "09_gameover_4x", "image": str(dst), "go_candidates": len(go_cands), "total_dumped": len(frames), **frame_stats(dst)}


def capture_camp_4x(game_dir: Path, raw_root: Path, out_dir: Path, base_gcf: bytes) -> List[Dict]:
    """Load synthetic GD00.GSF (camp_idx=1) via Load + YES confirm -> capture Camp 4x, Alchemy ('Select' fixed!), Status 4x."""
    (game_dir / "GD00.GSF").write_bytes(build_synthetic_gsf(base_gcf, stage=1, turn=1, rpg_idx=0, camp_idx=1))
    dump_dir = (raw_root / "07_camp_4x").resolve()
    marks: Dict[str, int] = {}

    def _drive(hwnd: int, d: Path) -> None:
        skip_intro_to_title_menu(hwnd, d)
        # Menu order: 0=Start, 1=Load
        post_key(hwnd, VK_DOWN)
        time.sleep(0.25)
        post_key(hwnd, VK_RETURN)
        # Wait full 3.2s for CSaveFileManager fade-in to finish completely!
        time.sleep(3.2)
        marks["load_screen"] = len(list_dumped_frames(d))
        # Select slot 0 (GD00.GSF) -> opens Yes/No prompt -> LEFT selects YES -> RETURN confirms!
        post_key(hwnd, VK_RETURN)
        time.sleep(1.0)
        post_key(hwnd, VK_LEFT)
        time.sleep(0.35)
        post_key(hwnd, VK_RETURN)
        # Wait for Camp fade-in + camp01.saf 4x backdrop + menu open
        time.sleep(3.5)
        marks["camp_loaded"] = len(list_dumped_frames(d))
        # Camp menu: 0=Items, 1=Alchemy, 2=Status
        post_key(hwnd, VK_DOWN)
        time.sleep(0.35)
        post_key(hwnd, VK_RETURN)
        time.sleep(1.8)
        marks["camp_alchemy"] = len(list_dumped_frames(d))
        # Exit Alchemy and wait full 1.8s for Camp menu to re-appear before selecting Status!
        post_key(hwnd, VK_ESCAPE)
        time.sleep(1.8)
        post_key(hwnd, VK_DOWN)
        time.sleep(0.35)
        post_key(hwnd, VK_RETURN)
        # Wait for Status screen / character list fade-in, then confirm character 0 -> MAN_PRO + MAN_FACE 4x!
        time.sleep(3.2)
        post_key(hwnd, VK_RETURN)
        time.sleep(3.5)
        marks["camp_status"] = len(list_dumped_frames(d))

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [],
        _drive,
        dump_every=6,
        dump_max=400,
        timeout_sec=55.0,
    )
    results: List[Dict] = []
    if frames:
        for tag, key in [
            ("07a_load_slots", "load_screen"),
            ("07b_camp_4x", "camp_loaded"),
            ("07c_camp_alchemy", "camp_alchemy"),
            ("07d_camp_status", "camp_status"),
        ]:
            idx = max(0, min(marks.get(key, len(frames) - 1) - 1, len(frames) - 1))
            dst = out_dir / f"{tag}.png"
            shutil.copy2(frames[idx], dst)
            results.append({"scene": tag, "image": str(dst), "marks": marks, "total_dumped": len(frames), **frame_stats(dst)})
    return results


def _walk_rpg_path(hwnd: int, path_dirs: str, step_hold_sec: float = 0.24, step_gap_sec: float = 0.06) -> None:
    """Walk an arrow-key path on a CRpgProcessor town map (U/D/L/R)."""
    dir_vk = {"U": VK_UP, "D": VK_DOWN, "L": VK_LEFT, "R": VK_RIGHT}
    for ch in path_dirs:
        vk = dir_vk[ch]
        post_key(hwnd, vk, hold_sec=step_hold_sec)
        time.sleep(step_gap_sec)


def capture_shop_scenes(game_dir: Path, raw_root: Path, out_dir: Path, base_gcf: bytes) -> List[Dict]:
    """Capture both a Bucket-B 4x Shop (Rpg05 -> Shop05.saf) and a Bucket-C 1x NPC Shop (Rpg00 -> Shop08.saf)."""
    results: List[Dict] = []
    # Verified BFS paths from .DTL spawn to opcode 0x27 shop-enter triggers:
    # - Rpg05 (camp_idx=-1, rpg_idx=5): spawn (5,8) -> e2=4 at (4,4) => "UUULU" (Shop05.saf 4x)
    # - Rpg00 (camp_idx=-1, rpg_idx=0): spawn (1,31) -> e2=3 at (16,30) => "RRRRRRRRRRRRRRRU" (Shop08.saf 1x NPC)
    specs = [
        ("08a_shop_4x", 5, "UUULU", "Shop05.saf 4x"),
        ("08b_shop_1x_npc", 0, "RRRRRRRRRRRRRRRU", "Shop08.saf 1x NPC"),
    ]
    for tag, rpg_idx, path_dirs, desc in specs:
        (game_dir / "GD00.GSF").write_bytes(
            build_synthetic_gsf(base_gcf, stage=1, turn=1, rpg_idx=rpg_idx, camp_idx=-1, gold=9999)
        )
        dump_dir = (raw_root / tag).resolve()
        marks: Dict[str, int] = {}

        def _drive(hwnd: int, d: Path, _path: str = path_dirs) -> None:
            skip_intro_to_title_menu(hwnd, d)
            # Load (index 1) -> wait fade-in -> slot 0 -> LEFT (YES) -> RETURN
            post_key(hwnd, VK_DOWN)
            time.sleep(0.25)
            post_key(hwnd, VK_RETURN)
            time.sleep(3.2)
            post_key(hwnd, VK_RETURN)
            time.sleep(1.0)
            post_key(hwnd, VK_LEFT)
            time.sleep(0.35)
            post_key(hwnd, VK_RETURN)
            # Wait for town map fade-in
            time.sleep(3.2)
            marks["town_loaded"] = len(list_dumped_frames(d))
            _walk_rpg_path(hwnd, _path)
            time.sleep(1.5)
            marks["after_walk"] = len(list_dumped_frames(d))
            # If stepping onto e2 opened a greeting dialogue or shop menu, advance once into Buy list
            post_key(hwnd, VK_RETURN)
            time.sleep(1.2)
            marks["shop_enter_1"] = len(list_dumped_frames(d))
            post_key(hwnd, VK_RETURN)
            time.sleep(1.2)
            marks["shop_enter_2"] = len(list_dumped_frames(d))

        frames = run_headless_session(
            game_dir,
            dump_dir,
            [],
            _drive,
            dump_every=4,
            dump_max=300,
            timeout_sec=50.0,
        )
        if frames:
            idx = max(0, min(marks.get("shop_enter_2", len(frames) - 1) - 1, len(frames) - 1))
            dst = out_dir / f"{tag}.png"
            shutil.copy2(frames[idx], dst)
            results.append(
                {
                    "scene": tag,
                    "desc": desc,
                    "rpg_idx": rpg_idx,
                    "marks": marks,
                    "image": str(dst),
                    "total_dumped": len(frames),
                    **frame_stats(dst),
                }
            )
    return results


def main() -> int:
    parser = argparse.ArgumentParser(description="smzz Phase 5 headless multi-screen QA capture harness")
    parser.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    parser.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR)
    parser.add_argument(
        "--only",
        type=str,
        default="",
        help="Comma-separated filter (fmv,movie09,title,newgame,battle,turn11,camp,shop,gameover)",
    )
    args = parser.parse_args()

    out_dir: Path = args.out_dir
    raw_root = out_dir / "_raw"
    out_dir.mkdir(parents=True, exist_ok=True)
    only = {x.strip().lower() for x in args.only.split(",") if x.strip()}

    def _want(key: str) -> bool:
        return not only or key in only

    manifest: List[Dict] = []
    with SaveBackupGuard(args.game_dir):
        base_gcf = (args.game_dir / "GAMEDATA.GCF").read_bytes()
        if _want("fmv"):
            manifest.append(capture_fmv(args.game_dir, raw_root, out_dir, "01_fmv_title", "Movie/Title.mov", 52))
            manifest.append(capture_fmv(args.game_dir, raw_root, out_dir, "02_fmv_movie00", "Movie/Movie_00.mov", 95))
            manifest.append(capture_fmv(args.game_dir, raw_root, out_dir, "03_fmv_movie09", "Movie/Movie_09.mov", 2460))
        if _want("movie09"):
            manifest.append(capture_fmv(args.game_dir, raw_root, out_dir, "03_fmv_movie09", "Movie/Movie_09.mov", 2460))
        if _want("title"):
            manifest.append(capture_title_4x(args.game_dir, raw_root, out_dir))
        if _want("newgame"):
            manifest.extend(capture_newgame_tanm_and_dialogue(args.game_dir, raw_root, out_dir))
        if _want("battle"):
            manifest.extend(capture_battle_ws_and_turn11(args.game_dir, raw_root, out_dir, base_gcf))
        if _want("turn11"):
            manifest.extend(capture_battle_misbri_and_turn11(args.game_dir, raw_root, out_dir, base_gcf))
        if _want("turn11clean"):
            manifest.extend(capture_battle_turn11_banners(args.game_dir, raw_root, out_dir, base_gcf))
        if _want("camp"):
            manifest.extend(capture_camp_4x(args.game_dir, raw_root, out_dir, base_gcf))
        if _want("shop"):
            manifest.extend(capture_shop_scenes(args.game_dir, raw_root, out_dir, base_gcf))
        if _want("gameover"):
            manifest.append(capture_gameover_4x(args.game_dir, raw_root, out_dir, base_gcf))

    write_json_atomic(out_dir / "captures_manifest.json", manifest)
    for item in manifest:
        print(
            f"[OK] {item['scene']:24} luma={item['center_luma']:6.2f} "
            f"ws16_9={str(item['is_widescreen_16_9']):5} -> {Path(item['image']).name}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
