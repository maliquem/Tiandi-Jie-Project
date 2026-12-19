"""Deterministic headless multi-screen QA capture harness for ychjl (2001).

Launches RPG.exe strictly with `--headless --qa-dump` (zero visible window, zero audio
on BASS/Bink), drives scenes via PostMessageW to the exact child PID's HWND +
headless-only CLI hooks (`--qa-movie`, `--qa-movie-frame`, `--qa-warp-map`,
`--qa-trigger-battle`) + temporary synthetic `Save001.TSF` (with guaranteed
backup/restore), and collects >=15 representative 1920x1080 PNG + RQABUF captures
across all 6 visual families into `work/ychjl/_diag/qa_phase5_full/`.
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
import os
import shutil
import subprocess
import time
from pathlib import Path
from typing import Callable, Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_GAME_DIR_CANDIDATES = (
    Path(r"C:\src\Tiandi Jie Project-ychjl\work\ychjl\game"),
    REPO_ROOT / "work" / "ychjl" / "game",
)
DEFAULT_OUT_DIR = REPO_ROOT / "work" / "ychjl" / "_diag" / "qa_phase5_full"

# Win32 message & virtual-key constants
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_RBUTTONDOWN = 0x0204
WM_RBUTTONUP = 0x0205

VK_RETURN = 0x0D
VK_CONTROL = 0x11
VK_ESCAPE = 0x1B
VK_SPACE = 0x20

TSF_MAP_OFFSET = 0xE0B1
TSF_MAP_SLOT_LEN = 22
TSF_MIN_SIZE = 67721

user32 = ctypes.windll.user32
EnumWindowsProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


def resolve_default_game_dir() -> Path:
    for cand in DEFAULT_GAME_DIR_CANDIDATES:
        if (cand / "exe" / "RPG.exe").is_file():
            return cand
    return DEFAULT_GAME_DIR_CANDIDATES[0]


def find_hwnd_for_pid(pid: int, timeout_sec: float = 12.0) -> Optional[int]:
    """Locate the main top-level HWND belonging exclusively to `pid`."""
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        found: List[int] = []

        def _cb(hwnd: int, _lparam: int) -> bool:
            proc_id = wintypes.DWORD(0)
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(proc_id))
            if proc_id.value == pid:
                cls_buf = ctypes.create_unicode_buffer(128)
                user32.GetClassNameW(hwnd, cls_buf, 128)
                if cls_buf.value not in ("IME", "MSCTFIME UI", "DDrawWnd"):
                    found.append(hwnd)
            return True

        user32.EnumWindows(EnumWindowsProc(_cb), 0)
        if found:
            return found[0]
        time.sleep(0.05)
    return None


def post_key(hwnd: int, vk: int, hold_sec: float = 0.12) -> None:
    """Post a virtual key press directly to a hidden HWND without taking focus."""
    user32.PostMessageW(hwnd, WM_KEYDOWN, vk, 0x00000001)
    time.sleep(hold_sec)
    user32.PostMessageW(hwnd, WM_KEYUP, vk, 0xC0000001)


def post_click(hwnd: int, cx: int, cy: int, *, right: bool = False, hold_sec: float = 0.18) -> None:
    """Post a mouse move + click directly to a hidden HWND (1920x1080 client coords)."""
    lp = ((int(cy) & 0xFFFF) << 16) | (int(cx) & 0xFFFF)
    user32.PostMessageW(hwnd, WM_MOUSEMOVE, 0, lp)
    time.sleep(0.08)
    dn, up, btn = (WM_RBUTTONDOWN, WM_RBUTTONUP, 2) if right else (WM_LBUTTONDOWN, WM_LBUTTONUP, 1)
    user32.PostMessageW(hwnd, dn, btn, lp)
    time.sleep(hold_sec)
    user32.PostMessageW(hwnd, up, 0, lp)


def write_bytes_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def write_json_atomic(path: Path, obj: object) -> None:
    write_bytes_atomic(path, (json.dumps(obj, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))


def build_synthetic_tsf(base_tsf_bytes: bytes, *, place_label: str = "Lan Zhou", map_sci: Optional[str] = None) -> bytes:
    """Clone `NewGame.TSF` with a clean ASCII location label (and optional map `.SCI` override)."""
    if len(base_tsf_bytes) < TSF_MIN_SIZE:
        raise ValueError(f"base_tsf_bytes too short ({len(base_tsf_bytes)} < {TSF_MIN_SIZE})")
    buf = bytearray(base_tsf_bytes)
    enc_place = place_label.encode("ascii", errors="ignore")[:19] + b"\x00"
    buf[0:20] = enc_place.ljust(20, b"\x00")
    if map_sci is not None:
        enc_map = map_sci.encode("ascii") + b"\x00"
        if len(enc_map) > TSF_MAP_SLOT_LEN:
            raise ValueError(f"map_sci too long ({len(enc_map)} > {TSF_MAP_SLOT_LEN}): {map_sci!r}")
        buf[TSF_MAP_OFFSET : TSF_MAP_OFFSET + TSF_MAP_SLOT_LEN] = enc_map.ljust(TSF_MAP_SLOT_LEN, b"\x00")
    return bytes(buf)


class SaveBackupGuard:
    """Context manager guaranteeing backup & atomic restoration of temporary save slots."""

    def __init__(self, game_dir: Path, slots: Sequence[str] = ("Save001.TSF",)) -> None:
        self.save_dir = game_dir / "multimedia" / "save"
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


def frame_stats(png_path: Path) -> Dict[str, float]:
    """Compute brightness, non-black ratio, and 4:3 pillarbox vs 16:9 widescreen metrics."""
    with Image.open(png_path) as im:
        arr = np.asarray(im.convert("RGB"), dtype=np.uint8)
    h, w, _ = arr.shape
    luma = arr.mean(axis=2)
    mean_luma = float(luma.mean())
    nonblack_ratio = float((luma > 8.0).mean())
    bar_w = max(1, w // 10)
    ctr_pad = max(1, w // 8)
    left_bar = float(luma[:, :bar_w].mean())
    right_bar = float(luma[:, -bar_w:].mean())
    left_bar_max = int(arr[:, :240].max()) if w == 1920 else int(arr[:, :bar_w].max())
    right_bar_max = int(arr[:, -240:].max()) if w == 1920 else int(arr[:, -bar_w:].max())
    center_luma = float(luma[:, ctr_pad:-ctr_pad].mean()) if w > ctr_pad * 2 else mean_luma
    return {
        "width": w,
        "height": h,
        "is_1080p": bool(w == 1920 and h == 1080),
        "mean_luma": round(mean_luma, 2),
        "nonblack_ratio": round(nonblack_ratio, 4),
        "left_bar_luma": round(left_bar, 2),
        "right_bar_luma": round(right_bar, 2),
        "left_bar_max": left_bar_max,
        "right_bar_max": right_bar_max,
        "center_luma": round(center_luma, 2),
        "is_widescreen_16_9": bool(left_bar > 6.0 and right_bar > 6.0),
        "is_exact_4_3_pillarbox": bool(w == 1920 and h == 1080 and left_bar_max == 0 and right_bar_max == 0),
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


def wait_for_frames(dump_dir: Path, min_count: int, timeout_sec: float = 15.0) -> List[Path]:
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        frames = list_dumped_frames(dump_dir)
        if len(frames) >= min_count:
            return frames
        time.sleep(0.1)
    return list_dumped_frames(dump_dir)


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
    driver: Optional[Callable[[int, Path], None]] = None,
    *,
    hd_2d: int = 1,
    crt_mode: str = "off",
    dump_every: int = 4,
    dump_max: int = 160,
    exit_after_dumps: int = 0,
    timeout_sec: float = 45.0,
) -> List[Path]:
    """Launch RPG.exe strictly headless (silent, hidden) and kill ONLY its exact child PID."""
    if dump_dir.exists():
        shutil.rmtree(dump_dir)
    dump_dir.mkdir(parents=True, exist_ok=True)

    exe_dir = game_dir / "exe"
    exe = exe_dir / "RPG.exe"
    cmd = [
        str(exe),
        "--headless",
        "--lang=en",
        f"--hd-2d={hd_2d}",
        f"--crt={crt_mode}",
        "--qa-dump",
        str(dump_dir),
        f"--qa-dump-every={dump_every}",
        f"--qa-dump-max={dump_max}",
    ]
    if exit_after_dumps > 0:
        cmd.append(f"--qa-exit-after-dumps={exit_after_dumps}")
    cmd.extend(extra_args)

    proc = subprocess.Popen(cmd, cwd=str(exe_dir))
    try:
        if driver is not None:
            hwnd = find_hwnd_for_pid(proc.pid, timeout_sec=min(12.0, timeout_sec))
            if hwnd is None:
                raise RuntimeError(f"RPG.exe (PID {proc.pid}) did not create HWND within timeout")
            driver(hwnd, dump_dir)
            time.sleep(0.35)
        else:
            proc.wait(timeout=timeout_sec)
    except subprocess.TimeoutExpired:
        pass
    finally:
        # Strictly terminate ONLY the exact child PID created here (never Stop-Process -Name / taskkill /IM)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=4.0)
    return list_dumped_frames(dump_dir)


def skip_intros_to_title(hwnd: int) -> None:
    """Skip 1.DAT and 2.DAT opening FMVs to arrive at MEN9300 4x HD English Title screen."""
    time.sleep(1.5)
    post_key(hwnd, VK_ESCAPE)
    time.sleep(1.5)
    post_key(hwnd, VK_ESCAPE)
    time.sleep(1.8)


def enter_new_game_bedroom(hwnd: int) -> None:
    """From Title screen, click New Game (960, 690) and skip 3.DAT prologue FMV into MP0102B."""
    post_click(hwnd, 960, 690)
    time.sleep(2.0)
    post_key(hwnd, VK_ESCAPE)
    time.sleep(2.5)


def hold_ctrl_through_intro(hwnd: int, duration_sec: float = 22.0) -> None:
    """Hold VK_CONTROL to advance through the opening bedroom cutscene into free roam."""
    user32.PostMessageW(hwnd, WM_KEYDOWN, VK_CONTROL, 0x00000001)
    try:
        time.sleep(duration_sec)
    finally:
        user32.PostMessageW(hwnd, WM_KEYUP, VK_CONTROL, 0xC0000001)
    time.sleep(1.2)


def pick_best_nonblack_frame(frames: Sequence[Path], min_luma: float = 6.0, prefer_last: bool = True) -> Optional[Path]:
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
    scene_name: str,
    movie_file: str,
    start_frame: int,
    *,
    mask_expected: bool = False,
) -> Dict:
    dump_dir = (raw_root / scene_name).resolve()
    frames = run_headless_session(
        game_dir,
        dump_dir,
        [f"--qa-movie={movie_file}", f"--qa-movie-frame={start_frame}"],
        driver=None,
        dump_every=1,
        dump_max=8,
        exit_after_dumps=4,
        timeout_sec=22.0,
    )
    chosen = pick_best_nonblack_frame(frames[-2:] if len(frames) >= 2 else frames, min_luma=4.0, prefer_last=True)
    if chosen is None:
        raise RuntimeError(f"No frames captured for {scene_name} ({movie_file}@{start_frame})")
    paths = copy_frame_with_rqabuf(chosen, out_dir, scene_name)
    return {
        "scene": scene_name,
        "family": "1_fmv_subtitles",
        "movie": movie_file,
        "frame": start_frame,
        "mask_bottom_bar": mask_expected,
        "total_dumped": len(frames),
        "raw_manifest": str(dump_dir / "manifest.json"),
        **paths,
        **frame_stats(Path(paths["image"])),
    }


def capture_title_and_load_screen(game_dir: Path, raw_root: Path, out_dir: Path) -> List[Dict]:
    """Capture MEN9300 4x EN Title screen + MEN9304 Load Game screen (with synthetic Save001.TSF)."""
    ng_bytes = (game_dir / "multimedia" / "save" / "NewGame.TSF").read_bytes()
    dump_dir = (raw_root / "06_title_and_load").resolve()
    marks: Dict[str, int] = {}

    with SaveBackupGuard(game_dir, ("Save001.TSF",)) as guard:
        write_bytes_atomic(guard.save_dir / "Save001.TSF", build_synthetic_tsf(ng_bytes, place_label="Lan Zhou"))

        def _drive(hwnd: int, d: Path) -> None:
            skip_intros_to_title(hwnd)
            marks["title"] = len(list_dumped_frames(d))
            # Click "Load Game" at (960, 785) -> MEN9304
            post_click(hwnd, 960, 785)
            time.sleep(1.8)
            marks["load_men9304"] = len(list_dumped_frames(d))

        frames = run_headless_session(
            game_dir, dump_dir, [], driver=_drive, dump_every=5, dump_max=120, timeout_sec=30.0
        )

    if not frames:
        raise RuntimeError("No frames captured for title/load screen")
    results: List[Dict] = []
    t_idx = max(0, min(len(frames) - 1, marks.get("title", 1) - 1))
    l_idx = max(0, min(len(frames) - 1, marks.get("load_men9304", len(frames)) - 1))
    for scene, fam, idx in (
        ("06_title_4x_en", "2_title_4x_en", t_idx),
        ("07_title_load_men9304", "5_menus_camp", l_idx),
    ):
        paths = copy_frame_with_rqabuf(frames[idx], out_dir, scene)
        results.append({
            "scene": scene,
            "family": fam,
            "total_dumped": len(frames),
            "raw_manifest": str(dump_dir / "manifest.json"),
            **paths,
            **frame_stats(Path(paths["image"])),
        })
    return results


def capture_widescreen_field_mp0101(game_dir: Path, raw_root: Path, out_dir: Path) -> Dict:
    """Capture Lan Zhou Town (MP0101, 1920x1440) in real 16:9 widescreen (856x480 -> 1920x1080) with 4x HD JPG."""
    dump_dir = (raw_root / "08_field_ws_mp0101").resolve()

    def _drive(hwnd: int, _d: Path) -> None:
        skip_intros_to_title(hwnd)
        enter_new_game_bedroom(hwnd)
        hold_ctrl_through_intro(hwnd, duration_sec=22.0)
        time.sleep(4.5)

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [r"--qa-warp-map=MP0101\MPMP0101.SCI"],
        driver=_drive,
        dump_every=8,
        dump_max=220,
        timeout_sec=55.0,
    )
    # Pick last genuine edge-to-edge 16:9 frame (left_bar > 20, right_bar > 20)
    chosen: Optional[Path] = None
    for p in reversed(frames):
        st = frame_stats(p)
        if st["is_widescreen_16_9"] and st["left_bar_luma"] > 20.0 and st["right_bar_luma"] > 20.0:
            chosen = p
            break
    chosen = chosen or pick_best_nonblack_frame(frames)
    if chosen is None:
        raise RuntimeError("No frames captured for MP0101 widescreen field")
    paths = copy_frame_with_rqabuf(chosen, out_dir, "08_field_ws_mp0101_4x")
    return {
        "scene": "08_field_ws_mp0101_4x",
        "family": "3_field_widescreen_16_9",
        "map": "MP0101 (1920x1440)",
        "total_dumped": len(frames),
        "raw_manifest": str(dump_dir / "manifest.json"),
        **paths,
        **frame_stats(Path(paths["image"])),
    }


def wait_for_free_roam_bedroom(hwnd: int, dump_dir: Path, min_hold_sec: float = 21.5, max_wait_sec: float = 32.0) -> None:
    """Hold VK_CONTROL past the MP0102B opening cutscene until free roam (L>2.0) holds steady."""
    user32.PostMessageW(hwnd, WM_KEYDOWN, VK_CONTROL, 0x00000001)
    try:
        t_start = time.monotonic()
        deadline = t_start + max_wait_sec
        steady = 0
        while time.monotonic() < deadline:
            time.sleep(0.5)
            if (time.monotonic() - t_start) < min_hold_sec:
                continue
            cur = list_dumped_frames(dump_dir)
            if not cur:
                continue
            st = frame_stats(cur[-1])
            if st["left_bar_luma"] > 2.0 and st["mean_luma"] > 25.0:
                steady += 1
                if steady >= 4:
                    break
            else:
                steady = 0
    finally:
        user32.PostMessageW(hwnd, WM_KEYUP, VK_CONTROL, 0xC0000001)
    time.sleep(1.5)


def capture_dialogue_and_camp_menus(game_dir: Path, raw_root: Path, out_dir: Path) -> List[Dict]:
    """Capture 2 distinct VWF+4x portrait dialogues + Camp Status, Items (MEN4010 4x EN), Five Souls (MEN6001) & Save (MEN8001)."""
    # Phase A: Dedicated dialogue session (dump_every=3, pauses on natural lines without continuous CTRL lag)
    dlg_dump_dir = (raw_root / "09_dialogue_only").resolve()

    def _drive_dlg(hwnd: int, d: Path) -> None:
        skip_intros_to_title(hwnd)
        enter_new_game_bedroom(hwnd)
        hold_ctrl_through_intro(hwnd, duration_sec=16.5)
        time.sleep(2.5)
        for _ in range(3):
            post_click(hwnd, 960, 540)
            time.sleep(2.5)

    dlg_frames = run_headless_session(
        game_dir, dlg_dump_dir, [], driver=_drive_dlg, dump_every=4, dump_max=1600, timeout_sec=55.0
    )
    if not dlg_frames:
        raise RuntimeError("No frames captured for dialogue session")

    results: List[Dict] = []
    dlg_candidates: List[Tuple[float, Path, np.ndarray]] = []
    for p in dlg_frames:
        st = frame_stats(p)
        if st["is_exact_4_3_pillarbox"] and st["center_luma"] > 45.0:
            with Image.open(p) as im:
                arr = np.asarray(im.convert("RGB"), dtype=np.float32)
            bot = arr[770:1040, 280:1640, :]
            parch = float(((bot[:, :, 0] > 160.0) & (bot[:, :, 1] > 130.0) & (bot[:, :, 0] - bot[:, :, 2] > 20.0)).mean())
            inner = arr[845:985, 360:1530, :].mean(axis=2)
            txt_ink = float((inner < 75.0).mean())
            if parch > 0.20 and txt_ink > 0.012:
                dlg_candidates.append((txt_ink, p, arr))

    if len(dlg_candidates) >= 2:
        first_p, first_arr = dlg_candidates[0][1], dlg_candidates[0][2]
        second_p = dlg_candidates[-1][1]
        best_diff = -1.0
        for _, cp, carr in dlg_candidates[1:]:
            diff = float(np.abs(carr[350:1040, 260:1660] - first_arr[350:1040, 260:1660]).mean())
            if diff > best_diff:
                best_diff = diff
                second_p = cp
        dlg_picks = [first_p, second_p]
    elif dlg_candidates:
        dlg_picks = [dlg_candidates[0][1], dlg_candidates[-1][1]]
    else:
        dlg_picks = [dlg_frames[len(dlg_frames) // 2], dlg_frames[-1]]

    for scene, p in zip(("09_dialogue_portrait_4x_1", "10_dialogue_portrait_4x_2"), dlg_picks):
        paths = copy_frame_with_rqabuf(p, out_dir, scene)
        results.append({
            "scene": scene,
            "family": "4_dialogue_vwf_portrait_4x",
            "total_dumped": len(dlg_frames),
            "raw_manifest": str(dlg_dump_dir / "manifest.json"),
            **paths,
            **frame_stats(Path(paths["image"])),
        })

    # Phase B: Fast Camp Menu session (dump_every=8 keeps game at full speed into free roam + 4 tabs)
    dump_dir = (raw_root / "09_dialogue_and_camp").resolve()
    marks: Dict[str, int] = {}

    def _drive_camp(hwnd: int, d: Path) -> None:
        skip_intros_to_title(hwnd)
        enter_new_game_bedroom(hwnd)
        wait_for_free_roam_bedroom(hwnd, d, min_hold_sec=21.5, max_wait_sec=42.0)
        marks["freeroam_reached"] = len(list_dumped_frames(d))
        for _attempt in range(2):
            post_key(hwnd, VK_SPACE, hold_sec=0.22)
            time.sleep(2.6)
            cur = list_dumped_frames(d)
            if cur and frame_stats(cur[-1])["is_exact_4_3_pillarbox"]:
                break
        marks["camp_status"] = len(list_dumped_frames(d))
        post_click(hwnd, 660, 255)
        time.sleep(2.6)
        marks["camp_items"] = len(list_dumped_frames(d))
        post_click(hwnd, 1095, 255)
        time.sleep(2.6)
        marks["camp_five_souls"] = len(list_dumped_frames(d))
        post_click(hwnd, 1530, 255)
        time.sleep(2.6)
        marks["camp_system"] = len(list_dumped_frames(d))

    frames = run_headless_session(
        game_dir, dump_dir, [], driver=_drive_camp, dump_every=8, dump_max=1600, timeout_sec=80.0
    )
    if not frames:
        raise RuntimeError("No frames captured for camp menu session")

    for scene, key in (
        ("11_camp_status_en", "camp_status"),
        ("12_camp_items_4x_en", "camp_items"),
        ("13_camp_five_souls_men6001", "camp_five_souls"),
        ("14_camp_system_save_men8001", "camp_system"),
    ):
        end_idx = max(1, min(len(frames), marks.get(key, len(frames))))
        # Pick the last settled 4:3 frame before leaving the tab (avoids mid-slide frames and brighter prior tabs)
        win = frames[max(0, end_idx - 3) : end_idx] or [frames[end_idx - 1]]
        chosen_camp = next(
            (p for p in reversed(win) if frame_stats(p)["is_exact_4_3_pillarbox"] and frame_stats(p)["center_luma"] > 45.0),
            win[-1],
        )
        paths = copy_frame_with_rqabuf(chosen_camp, out_dir, scene)
        results.append({
            "scene": scene,
            "family": "5_menus_camp",
            "total_dumped": len(frames),
            "raw_manifest": str(dump_dir / "manifest.json"),
            **paths,
            **frame_stats(Path(paths["image"])),
        })
    return results


def capture_combat_live(game_dir: Path, raw_root: Path, out_dir: Path, battle_group: int = 1) -> Dict:
    """Capture live Combat (FlrDir + AttDir/BakDir 1x untouchable sprites + ItfDir.DAT EN UI in 4:3 pillarbox)."""
    dump_dir = (raw_root / "15_combat_itf_en_1x").resolve()

    def _drive(hwnd: int, d: Path) -> None:
        skip_intros_to_title(hwnd)
        enter_new_game_bedroom(hwnd)
        # Wait deterministically until free roam (L>2.0) holds steady so --qa-trigger-battle fires cleanly
        wait_for_free_roam_bedroom(hwnd, d, min_hold_sec=20.0, max_wait_sec=40.0)
        # Wait 8.5s so battle fade-in & command menu finish without advancing into scripted defeat
        time.sleep(8.5)

    frames = run_headless_session(
        game_dir,
        dump_dir,
        [f"--qa-trigger-battle={battle_group}"],
        driver=_drive,
        dump_every=8,
        dump_max=1600,
        timeout_sec=75.0,
    )
    def _is_active_combat_menu(p: Path) -> bool:
        st = frame_stats(p)
        if not st["is_exact_4_3_pillarbox"] or st["center_luma"] <= 25.0:
            return False
        with Image.open(p) as im:
            arr = np.asarray(im.convert("RGB"), dtype=np.float32)
        cmd = arr[300:850, 1400:1650, :]
        cmd_p = float(((cmd[:, :, 0] > 160.0) & (cmd[:, :, 1] > 130.0) & (cmd[:, :, 0] - cmd[:, :, 2] > 20.0)).mean())
        defeat = arr[180:380, 380:1150, :]
        def_p = float(((defeat[:, :, 0] > 160.0) & (defeat[:, :, 1] > 130.0) & (defeat[:, :, 0] - defeat[:, :, 2] > 20.0)).mean())
        return cmd_p > 0.35 and def_p < 0.15

    tail = frames[-14:] if len(frames) >= 14 else frames
    chosen = next((p for p in reversed(frames) if _is_active_combat_menu(p)), None)
    if chosen is None:
        chosen = next(
            (p for p in reversed(tail) if frame_stats(p)["is_exact_4_3_pillarbox"] and frame_stats(p)["center_luma"] > 25.0),
            pick_best_nonblack_frame(tail, min_luma=15.0, prefer_last=True),
        )
    if chosen is None:
        raise RuntimeError("No frames captured for live Combat")
    paths = copy_frame_with_rqabuf(chosen, out_dir, "15_combat_itf_en_1x")
    return {
        "scene": "15_combat_itf_en_1x",
        "family": "6_combat_itf_en_1x",
        "battle_group": battle_group,
        "total_dumped": len(frames),
        "raw_manifest": str(dump_dir / "manifest.json"),
        **paths,
        **frame_stats(Path(paths["image"])),
    }


def run_all_captures(game_dir: Path, out_dir: Path) -> Dict:
    """Run all 6 visual families and emit `captures_manifest.json`."""
    t0 = time.perf_counter()
    out_dir.mkdir(parents=True, exist_ok=True)
    raw_root = out_dir / f"_raw_{os.getpid()}"
    captures: List[Dict] = []

    # Family 1: Bink FMVs + EN Subtitles (incl. mask_bottom_bar=True on 7.Dat & 8.Dat)
    fmv_plan = [
        ("01_fmv_1dat", "1.Dat", 60, False),
        ("02_fmv_2dat", "2.Dat", 150, False),
        ("03_fmv_3dat", "3.Dat", 60, False),
        ("04_fmv_7dat_mask", "7.Dat", 45, True),
        ("05_fmv_8dat_mask", "8.Dat", 470, True),
    ]
    for scene_name, mov, fr, mask in fmv_plan:
        captures.append(capture_fmv(game_dir, raw_root, out_dir, scene_name, mov, fr, mask_expected=mask))

    # Family 2 & 5a: Title 4x HD EN + Load Game (MEN9304)
    captures.extend(capture_title_and_load_screen(game_dir, raw_root, out_dir))

    # Family 3: Wide Field Map 16:9 Widescreen (MP0101 1920x1440 -> 856x480 -> 1920x1080) + 4x HD JPG + 1x sprites
    captures.append(capture_widescreen_field_mp0101(game_dir, raw_root, out_dir))

    # Family 4 & 5b: VWF Dialogue + 4x Portraits + Camp Menus (Status, Items 4x EN, Five Souls MEN6001, System MEN8001)
    captures.extend(capture_dialogue_and_camp_menus(game_dir, raw_root, out_dir))

    # Family 6: Live Combat (ItfDir EN + FlrDir/AttDir/BakDir 1x untouchable in 4:3 pillarbox)
    captures.append(capture_combat_live(game_dir, raw_root, out_dir, battle_group=1))

    manifest = {
        "version": 1,
        "game": "ychjl",
        "game_dir": str(game_dir),
        "out_dir": str(out_dir),
        "capture_count": len(captures),
        "families_covered": sorted({c["family"] for c in captures}),
        "all_1080p": all(c["is_1080p"] for c in captures),
        "elapsed_sec": round(time.perf_counter() - t0, 2),
        "captures": captures,
    }
    write_json_atomic(out_dir / "captures_manifest.json", manifest)
    return manifest


def main() -> None:
    ap = argparse.ArgumentParser(description="Run deterministic headless 1920x1080 multi-screen QA for ychjl.")
    ap.add_argument("--game-dir", type=Path, default=resolve_default_game_dir())
    ap.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR)
    args = ap.parse_args()
    res = run_all_captures(args.game_dir, args.out_dir)
    print(json.dumps({k: v for k, v in res.items() if k != "captures"}, indent=2))
    for c in res["captures"]:
        print(
            f"  {c['scene']:28s} {c['width']}x{c['height']} mean={c['mean_luma']:5.1f} "
            f"L={c['left_bar_luma']:4.1f} R={c['right_bar_luma']:4.1f} ws={c['is_widescreen_16_9']}"
        )


if __name__ == "__main__":
    main()
