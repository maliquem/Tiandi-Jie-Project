"""Bink FMV audit catalog and timed ZH -> EN subtitle exporter for ychjl (`multimedia/Mov/1.Dat..10.Dat`).

All 10 videos in `work/ychjl/game/multimedia/Mov/` were inspected directly from BIKi binary headers,
`ffprobe`, and headless `ffmpeg` keyframe contact sheets:
  - 1.Dat  (5731 frames @ 30.00 fps, 191.0s, 44.1kHz stereo) : Opening CG + Dynasty splash logo (text: YES)
  - 2.Dat  ( 361 frames @ 30.00 fps,  12.0s, 44.1kHz stereo) : Twin-serpent medallion + title screen (text: YES)
  - 3.Dat  (1650 frames @ 30.00 fps,  55.0s, 22.05kHz stereo): Opening dream walk (`「....我為何來到這裡？」`) (text: YES)
  - 4.Dat  ( 245 frames @ 30.00 fps,   8.2s, 44.1kHz stereo) : Floating citadel dark sky vortex (text: NO)
  - 5.Dat  (1690 frames @ 30.00 fps,  56.3s, 44.1kHz stereo) : Sandstorm / vortex swallowing desert ruins (text: NO)
  - 6.Dat  ( 320 frames @ 30.00 fps,  10.7s, 22.05kHz stereo): Vertical light beam from storm clouds (text: NO)
  - 7.Dat  (3600 frames @ 30.00 fps, 120.0s, 44.1kHz stereo) : Climax confrontation Xiahou Yi vs Bingli (burned-in ZH subs -> mask_bottom_bar=True)
  - 8.Dat  (3600 frames @ 30.00 fps, 120.0s, 44.1kHz stereo) : Alternate ending climax confrontation (burned-in ZH subs -> mask_bottom_bar=True)
  - 9.Dat  (3024 frames @ 30.00 fps, 100.8s, 44.1kHz stereo) : Staff credits + desert walker (burned-in ZH credits)
  - 10.Dat ( 102 frames @ 23.98 fps,   4.3s, 44.1kHz stereo) : Game Over brush splash (`敗陣`) (text: YES)
"""

from __future__ import annotations

import json
import os
from pathlib import Path
from typing import Dict, List

YCHJL_FMV_AUDIT: List[Dict] = [
    {"file": "1.Dat",  "width": 640, "height": 480, "frames": 5731, "fps": 30.00, "duration_s": 191.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Dynasty publisher splash + desert ruins & Xiahou Yi opening CG"},
    {"file": "2.Dat",  "width": 640, "height": 480, "frames":  361, "fps": 30.00, "duration_s":  12.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Twin-serpent medallion + title calligraphy (幽城幻劍錄)"},
    {"file": "3.Dat",  "width": 640, "height": 480, "frames": 1650, "fps": 30.00, "duration_s":  55.0, "audio_hz": 22050, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Prologue dream sequence with burned-in opening quote"},
    {"file": "4.Dat",  "width": 640, "height": 480, "frames":  245, "fps": 30.00, "duration_s":   8.2, "audio_hz": 44100, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "Dark sky vortex revealing the floating citadel (music/SFX only)"},
    {"file": "5.Dat",  "width": 640, "height": 480, "frames": 1690, "fps": 30.00, "duration_s":  56.3, "audio_hz": 44100, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "Sandstorm, vortex swallowing ruins, sea and cliff rider (music/SFX only)"},
    {"file": "6.Dat",  "width": 640, "height": 480, "frames":  320, "fps": 30.00, "duration_s":  10.7, "audio_hz": 22050, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "Vertical pillar of light piercing storm clouds (music/SFX only)"},
    {"file": "7.Dat",  "width": 640, "height": 480, "frames": 3600, "fps": 30.00, "duration_s": 120.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Climax confrontation (Xiahou Yi & Bingli) — burned-in ZH letterbox subtitles"},
    {"file": "8.Dat",  "width": 640, "height": 480, "frames": 3600, "fps": 30.00, "duration_s": 120.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Alternate ending confrontation — burned-in ZH letterbox subtitles"},
    {"file": "9.Dat",  "width": 640, "height": 480, "frames": 3024, "fps": 30.00, "duration_s": 100.8, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Ending staff credits & desert walker epilogue"},
    {"file": "10.Dat", "width": 640, "height": 480, "frames":  102, "fps": 23.98, "duration_s":   4.3, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Game Over red brush calligraphy (敗陣)"},
]

# Initial frame-verified EN cues for Phase 2B/4A runtime verification (Phase 4B expands 7.Dat/8.Dat/9.Dat full dialogue & credits).
YCHJL_FMV_SUBTITLES_CATALOG: Dict[str, List[Dict]] = {
    "1.Dat": [
        {
            "start_frame": 1,
            "end_frame": 150,
            "zh": "漢堂國際資訊",
            "en": "Dynasty International Information Co., Ltd.",
            "mask_bottom_bar": False,
        },
    ],
    "2.Dat": [
        {
            "start_frame": 180,
            "end_frame": 361,
            "zh": "天地劫序傳　幽城幻劍錄",
            "en": "TIANDI JIE PREQUEL\nChronicle of the Phantom Sword of the Nether City",
            "mask_bottom_bar": False,
        },
    ],
    "3.Dat": [
        {
            "start_frame": 1,
            "end_frame": 150,
            "zh": "「……我為何來到這裡？」",
            "en": "\"...Why have I come to this place?\"",
            "mask_bottom_bar": False,
        },
    ],
    "9.Dat": [
        {
            "start_frame": 1,
            "end_frame": 180,
            "zh": "天地劫序傳：幽城幻劍錄　製作團隊",
            "en": "Tiandi Jie Prequel: Chronicle of the Phantom Sword of the Nether City — Staff Credits",
            "mask_bottom_bar": False,
        },
    ],
    "10.Dat": [
        {
            "start_frame": 15,
            "end_frame": 102,
            "zh": "敗陣",
            "en": "DEFEATED",
            "mask_bottom_bar": False,
        },
    ],
}


def validate_fmv_subtitles_catalog(catalog: Dict[str, List[Dict]] = YCHJL_FMV_SUBTITLES_CATALOG) -> List[str]:
    """Validate frame ordering, non-overlap, non-empty EN text, and zero CJK leakage in EN."""
    audit_frames = {m["file"].lower(): m["frames"] for m in YCHJL_FMV_AUDIT}
    issues: List[str] = []
    for mov, cues in catalog.items():
        max_f = audit_frames.get(mov.lower())
        if max_f is None:
            issues.append(f"{mov}: unknown movie not in YCHJL_FMV_AUDIT")
            continue
        if not cues:
            issues.append(f"{mov}: empty cue list")
            continue
        prev_end = 0
        for i, cue in enumerate(cues):
            sf = int(cue["start_frame"])
            ef = int(cue["end_frame"])
            en = str(cue.get("en", "")).strip()
            if sf <= 0 or ef < sf or ef > max_f:
                issues.append(f"{mov}[{i}]: invalid frame range {sf}..{ef} (max {max_f})")
            if sf <= prev_end:
                issues.append(f"{mov}[{i}]: overlaps previous cue (start {sf} <= prev_end {prev_end})")
            if not en:
                issues.append(f"{mov}[{i}]: empty English subtitle")
            if any(
                (0x3000 <= ord(ch) <= 0x303F)
                or (0x3400 <= ord(ch) <= 0x4DBF)
                or (0x4E00 <= ord(ch) <= 0x9FFF)
                or (0xFF00 <= ord(ch) <= 0xFFEF)
                for ch in en
            ):
                issues.append(f"{mov}[{i}]: CJK leaked into English subtitle: {en!r}")
            prev_end = ef
    return issues


def export_fmv_subtitles_json(out_path: Path, catalog: Dict[str, List[Dict]] = YCHJL_FMV_SUBTITLES_CATALOG) -> Dict:
    """Validate and write `ychjl_fmv_subtitles.json` for runtime D3D11Presenter overlay."""
    issues = validate_fmv_subtitles_catalog(catalog)
    if issues:
        raise ValueError("ychjl FMV subtitle catalog validation failed:\n" + "\n".join(issues))

    payload = {
        "version": 1,
        "fps": 30,
        "audited_movie_count": len(YCHJL_FMV_AUDIT),
        "movie_count": len(catalog),
        "total_cues": sum(len(v) for v in catalog.values()),
        "movies": {
            mov: [
                {
                    "start_frame": int(c["start_frame"]),
                    "end_frame": int(c["end_frame"]),
                    "zh": c.get("zh", ""),
                    "en": c["en"],
                    "mask_bottom_bar": bool(c.get("mask_bottom_bar", False)),
                }
                for c in cues
            ]
            for mov, cues in catalog.items()
        },
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_suffix(out_path.suffix + ".tmp")
    tmp_path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    os.replace(tmp_path, out_path)
    return {
        "out_path": str(out_path),
        "movie_count": payload["movie_count"],
        "total_cues": payload["total_cues"],
    }
