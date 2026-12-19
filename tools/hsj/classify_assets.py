"""Deterministic Bucket A / B / C asset classifier for hsj (`work/hsj/game/`).

Strict art & localization policy (zero exceptions):
  - Bucket A (`UI_TEXT_ZH`): UI graphics `.SF2` containing baked-in Traditional Chinese text
    verified by `agy-vision` PaddleOCR v4 ONNX + full visual contact-sheet audit
    (eligible for ZH -> EN redraw/repack).
  - Bucket B (`ART_2D_4X_ELIGIBLE`): 2D illustrated art ONLY — painted character dialogue busts
    (`Sys.DAT` `*-2.SF2` non-empty, 37 portraits), illustrated 2D menu/combat portraits & painted
    item/backdrop art (`menusdir.DAT` / `menus/` `MEN_0002`, `MEN9001`, `MEN_9003`, `MEN4010..4015`;
    `Fight/Itf/` `ITF_0012`, `ITF_0210`), and pre-rendered/painted field map `.JPG` backdrops
    (`Map/MP*.DAT` `*.JPG`, 231 files).
  - Bucket C (`PIXEL_ART_1X_UNTOUCHABLE`): STRICT `0%` upscale — ALL 16 combat sprite/animation/
    effect `.DAT` containers (`attdir`, `bakdir` [combat retreat animations, NOT backgrounds!],
    `defdir`, `effdir`, `enddir`, `hitdir`, `lupdir`, `magdir`, `misdir`, `movdir`, `recdir`,
    `reddir`, `shodir`, `stndir`, `usedir`, `wekdir`), ALL loose combat sprites/floors/audio/
    effects/cursors (`Fight/{Att,Audio,Bak,Def,Eff,Hit,Mag,Mis,Mouse,Mov,Other,Red,Stn,flr}/`),
    ALL map `.SF2` sprites (`Map/MP*.DAT`), field character walk sprites & VFX in `Sys.DAT`,
    UI chrome/gauges/bars/digits/empty `0x0` placeholders, and English-only copyright cards.
"""

from __future__ import annotations

import io
import json
import os
import re
import struct
from collections import Counter
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

from PIL import Image

from tools.hsj import dat_codec, sf2_codec

# PaddleOCR v4 ONNX + visually audited Bucket A `.SF2` stems containing baked-in Traditional Chinese text.
BUCKET_A_MENUS_STEMS = frozenset({
    "MEN9002", "MEN_9002",
    "MEN_0001", "MEN_0003", "MEN_0004", "MEN_0005", "MEN_0027",
    "MEN_3001", "MEN_3002", "MEN_4001", "MEN_5005", "MEN_6006",
    "MEN_6B01", "MEN_6B02", "MEN_6B03", "MEN_6B04", "MEN_6B05",
    "MEN_8001", "MEN_8002", "MEN_8003", "MEN_8004", "MEN_8008",
    "MEN_9101", "MEN_9200", "MEN_9203",
    "MEN_9300", "MEN_9301", "MEN_9302", "MEN_9303", "MEN_9304", "MEN_9305",
})

BUCKET_A_ITF_STEMS = frozenset({
    "ITF_0020", "ITF_0025", "ITF_0030", "ITF_0053", "ITF_0400",
})

BUCKET_A_SYS_STEMS = frozenset({
    "F-YESNO",
})

# Bucket A items that ALSO contain 2D illustrated backdrops alongside baked-in Chinese calligraphy.
BUCKET_A_WITH_2D_ART_STEMS = frozenset({
    "MEN_0001", "MEN_9300", "MEN_9304",
})

# Exclusively 2D illustrated art in menusdir.DAT / menus/ and Fight/Itf/ (NO Chinese text).
BUCKET_B_MENUS_STEMS = frozenset({
    "MEN_0002", "MEN9001", "MEN_9003",
    "MEN4010", "MEN4011", "MEN4012", "MEN4013", "MEN4014", "MEN4015",
})

BUCKET_B_ITF_STEMS = frozenset({
    "ITF_0012", "ITF_0210",
})

# STRICT Bucket C combat/effect/sprite containers — NEVER eligible for 4x HD upscale.
FORBIDDEN_BUCKET_C_DATS = frozenset({
    "attdir.dat", "bakdir.dat", "defdir.dat", "effdir.dat", "enddir.dat",
    "flrdir.dat", "hitdir.dat", "lupdir.dat", "magdir.dat", "misdir.dat",
    "movdir.dat", "recdir.dat", "reddir.dat", "shodir.dat", "stndir.dat",
    "usedir.dat", "wekdir.dat",
})

_PORTRAIT_STEM_RE = re.compile(r"^\d+-2$")


@dataclass
class AssetClassification:
    container: str       # relative DAT path or "<loose>"
    entry_path: str      # relative entry path inside DAT or game dir
    ext: str
    magic: str
    bucket: str          # "A", "B", "C"
    upscale_4x: bool
    localize_zh_en: bool
    width: int
    height: int
    frames: int
    reason: str


def _sf2_quick_meta(payload: bytes) -> Tuple[str, int, int, int]:
    if sf2_codec.is_sf2_bytes(payload):
        cw, ch = struct.unpack_from("<II", payload, 0x0C)
        nf = struct.unpack_from("<H", payload, 0x1E)[0]
        return "SF2\\x05", int(cw), int(ch), int(nf)
    if payload[:4] == b"SAF\x05":
        return "SAF\\x05", 0, 0, 0
    return repr(payload[:4]), 0, 0, 0


def classify_single_asset(
    container: str,
    entry_path: str,
    payload: Optional[bytes] = None,
    width: int = 0,
    height: int = 0,
    frames: int = 0,
    magic: str = "",
) -> AssetClassification:
    """Deterministically classify one hsj visual asset into Bucket A, B, or C."""
    c_norm = container.replace("\\", "/")
    c_lower = c_norm.lower()
    c_name = Path(c_norm).name.lower() if c_norm != "<loose>" else ""
    e_norm = entry_path.replace("\\", "/")
    e_lower = e_norm.lower()
    ext = Path(e_norm).suffix.lower()
    stem_up = Path(e_norm).stem.upper()

    jpg_valid = True
    if payload is not None and ext == ".sf2":
        magic, width, height, frames = _sf2_quick_meta(payload)
    elif ext == ".jpg":
        if payload is not None:
            try:
                with Image.open(io.BytesIO(payload)) as im:
                    if im.format != "JPEG":
                        raise ValueError(f"Expected JPEG, got {im.format!r}")
                    w, h = int(im.width), int(im.height)
                    im.verify()
                if w <= 0 or h <= 0:
                    raise ValueError(f"Non-positive JPEG dimensions: {w}x{h}")
                magic = "JPEG"
                width, height, frames = w, h, 1
            except Exception:
                jpg_valid = False
                magic = "CORRUPT_JPG"
                width, height, frames = 0, 0, 0
        else:
            magic = magic or "JPEG"
            frames = frames or 1
            if width <= 0 or height <= 0:
                jpg_valid = False

    # Empty 0x0 SF2 placeholders or legacy SAF\x05 stubs -> always Bucket C
    if ext == ".sf2" and (magic == "SAF\\x05" or width <= 0 or height <= 0 or frames <= 0):
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
            bucket="C", upscale_4x=False, localize_zh_en=False,
            width=width, height=height, frames=frames,
            reason="empty_or_legacy_saf_stub",
        )

    # Corrupted/empty JPG -> always Bucket C
    if ext == ".jpg" and not jpg_valid:
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
            bucket="C", upscale_4x=False, localize_zh_en=False,
            width=0, height=0, frames=0,
            reason="corrupt_or_empty_jpg",
        )

    # 1. Strict Bucket C combat/effect/sprite DATs (checked before any Bucket A/B rule)
    if c_name in FORBIDDEN_BUCKET_C_DATS:
        reason = (
            "combat_retreat_sprites_not_bg" if c_name == "bakdir.dat" else
            "battle_floor_locked_1x" if c_name == "flrdir.dat" else
            "combat_pixel_sprite_or_fx"
        )
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
            bucket="C", upscale_4x=False, localize_zh_en=False,
            width=width, height=height, frames=frames,
            reason=reason,
        )

    # 2. Loose Fight/* assets: Fight/Itf/ handled below; all other Fight/ subdirs are STRICT Bucket C
    if c_norm == "<loose>" and "/fight/" in f"/{e_lower}":
        if "/fight/itf/" in f"/{e_lower}":
            if ext == ".sf2" and stem_up in BUCKET_A_ITF_STEMS:
                return AssetClassification(
                    container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
                    bucket="A", upscale_4x=False, localize_zh_en=True,
                    width=width, height=height, frames=frames,
                    reason="battle_ui_baked_zh_text",
                )
            if ext == ".sf2" and stem_up in BUCKET_B_ITF_STEMS:
                return AssetClassification(
                    container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
                    bucket="B", upscale_4x=True, localize_zh_en=False,
                    width=width, height=height, frames=frames,
                    reason="battle_ui_2d_portrait_or_ornate_art",
                )
            return AssetClassification(
                container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
                bucket="C", upscale_4x=False, localize_zh_en=False,
                width=width, height=height, frames=frames,
                reason="battle_ui_chrome_gauge_or_pixel_fx",
            )
        reason = "battle_floor_locked_1x" if "/fight/flr/" in f"/{e_lower}" else (
            "combat_retreat_sprites_not_bg" if "/fight/bak/" in f"/{e_lower}" else
            "loose_combat_pixel_sprite_or_fx"
        )
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
            bucket="C", upscale_4x=False, localize_zh_en=False,
            width=width, height=height, frames=frames,
            reason=reason,
        )

    # 3. Pre-rendered/painted Map JPG backdrops -> Bucket B (2D illustrated 4x eligible)
    if ext == ".jpg" and ("/map/" in f"/{c_lower}" or "/map/" in f"/{e_lower}"):
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic or "JPEG",
            bucket="B", upscale_4x=True, localize_zh_en=False,
            width=width, height=height, frames=1,
            reason="map_2d_illustrated_backdrop_jpg",
        )

    # 4. Map .SF2 sprites (both inside Map/MP*.DAT and loose) -> STRICT Bucket C
    if ext == ".sf2" and ("/map/" in f"/{c_lower}" or "/map/" in f"/{e_lower}"):
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
            bucket="C", upscale_4x=False, localize_zh_en=False,
            width=width, height=height, frames=frames,
            reason="map_pixel_sprite_or_prop",
        )

    # 5. menusdir.DAT + loose Multimedia/menus/*.sf2
    if ext == ".sf2" and (c_name == "menusdir.dat" or (c_norm == "<loose>" and e_lower.startswith("multimedia/menus/"))):
        if stem_up in BUCKET_A_MENUS_STEMS:
            return AssetClassification(
                container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
                bucket="A", upscale_4x=(stem_up in BUCKET_A_WITH_2D_ART_STEMS), localize_zh_en=True,
                width=width, height=height, frames=frames,
                reason="menu_ui_baked_zh_text",
            )
        if stem_up in BUCKET_B_MENUS_STEMS:
            return AssetClassification(
                container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
                bucket="B", upscale_4x=True, localize_zh_en=False,
                width=width, height=height, frames=frames,
                reason="menu_2d_illustrated_art_or_portrait",
            )
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
            bucket="C", upscale_4x=False, localize_zh_en=False,
            width=width, height=height, frames=frames,
            reason="menu_ui_chrome_or_pixel_icon",
        )

    # 6. Sys.DAT (character portraits vs walk sprites vs UI chrome)
    if ext == ".sf2" and c_name == "sys.dat":
        if stem_up in BUCKET_A_SYS_STEMS:
            return AssetClassification(
                container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
                bucket="A", upscale_4x=False, localize_zh_en=True,
                width=width, height=height, frames=frames,
                reason="sys_ui_baked_zh_text",
            )
        if _PORTRAIT_STEM_RE.match(stem_up):
            return AssetClassification(
                container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
                bucket="B", upscale_4x=True, localize_zh_en=False,
                width=width, height=height, frames=frames,
                reason="sys_dialogue_portrait_2d_bust",
            )
        return AssetClassification(
            container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
            bucket="C", upscale_4x=False, localize_zh_en=False,
            width=width, height=height, frames=frames,
            reason="sys_walk_sprite_cursor_fx_or_chrome",
        )

    # Fallback: anything unclassified stays strictly 1x untouchable (Bucket C).
    return AssetClassification(
        container=c_norm, entry_path=e_norm, ext=ext, magic=magic,
        bucket="C", upscale_4x=False, localize_zh_en=False,
        width=width, height=height, frames=frames,
        reason="default_safe_1x",
    )


def assert_bucket_c_exclusions(items: Sequence[AssetClassification]) -> None:
    """Enforce the absolute art invariant: 0% of Bucket C pixel art / sprites / tiles can ever be upscaled.

    Uses explicit ValueError (never bare `assert`) so `python -O` cannot strip the guard.
    """
    for it in items:
        c_norm = it.container.replace("\\", "/")
        c_lower = c_norm.lower()
        c_name = Path(c_norm).name.lower() if c_norm != "<loose>" else ""
        e_norm = it.entry_path.replace("\\", "/")
        e_lower = e_norm.lower()
        stem_up = Path(e_norm).stem.upper()

        if c_name in FORBIDDEN_BUCKET_C_DATS and (it.bucket != "C" or it.upscale_4x):
            raise ValueError(f"Bucket C violation in {it.container}:{it.entry_path}")
        if c_norm == "<loose>" and "/fight/" in f"/{e_lower}" and "/fight/itf/" not in f"/{e_lower}":
            if it.bucket != "C" or it.upscale_4x:
                raise ValueError(f"Loose combat sprite/floor leaked out of Bucket C: {it.container}:{it.entry_path}")
        if it.ext.lower() == ".sf2" and ("/map/" in f"/{c_lower}" or "/map/" in f"/{e_lower}"):
            if it.bucket != "C" or it.upscale_4x:
                raise ValueError(f"Map SF2 sprite leaked out of Bucket C: {it.container}:{it.entry_path}")
        if c_name == "sys.dat" and stem_up not in BUCKET_A_SYS_STEMS and not _PORTRAIT_STEM_RE.match(stem_up):
            if it.bucket != "C" or it.upscale_4x:
                raise ValueError(f"Sys.DAT non-portrait sprite leaked out of Bucket C: {it.container}:{it.entry_path}")
        if it.bucket == "C" and it.upscale_4x:
            raise ValueError(f"Bucket C item marked upscale_4x=True: {it.container}:{it.entry_path}")
        if it.magic in {"SAF\\x05", "CORRUPT_JPG"} and (it.bucket != "C" or it.upscale_4x):
            raise ValueError(f"Invalid/legacy asset ({it.magic}) leaked out of Bucket C: {it.container}:{it.entry_path}")
        if it.upscale_4x and (it.width <= 0 or it.height <= 0):
            raise ValueError(f"Zero-dimension asset marked upscale_4x=True: {it.container}:{it.entry_path}")


def scan_game_assets(game_dir: Path) -> Dict:
    """Scan every visual asset (.SF2 / .JPG / .PCX) across all 243 VFS .DAT archives + loose files."""
    items: List[AssetClassification] = []
    dats = dat_codec.discover_vfs_dat_files(game_dir)

    for dp in dats:
        rel_dat = str(dp.relative_to(game_dir)).replace("\\", "/")
        arc = dat_codec.parse_dat_bytes(dp.read_bytes())
        for e in arc.iter_files():
            ext = Path(e.name).suffix.lower()
            if ext not in {".sf2", ".jpg", ".pcx"}:
                continue
            items.append(classify_single_asset(rel_dat, e.rel_path, payload=e.payload))

    for p in sorted(game_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(game_dir)
        if rel.parts[0].lower() in {"en", "pt-br", "es"}:
            continue
        ext = p.suffix.lower()
        if ext not in {".sf2", ".jpg", ".pcx"}:
            continue
        payload = p.read_bytes() if ext in {".sf2", ".jpg"} else None
        items.append(classify_single_asset("<loose>", str(rel).replace("\\", "/"), payload=payload))

    assert_bucket_c_exclusions(items)

    bucket_counts = Counter(it.bucket for it in items)
    by_reason = Counter((it.bucket, it.reason) for it in items)
    return {
        "game_dir": str(game_dir),
        "vfs_dat_count": len(dats),
        "total_visual_assets": len(items),
        "bucket_counts": {
            "A": bucket_counts.get("A", 0),
            "B": bucket_counts.get("B", 0),
            "C": bucket_counts.get("C", 0),
        },
        "upscale_4x_count": sum(1 for it in items if it.upscale_4x),
        "localize_zh_en_count": sum(1 for it in items if it.localize_zh_en),
        "breakdown": [
            {"bucket": b, "reason": r, "count": cnt}
            for (b, r), cnt in sorted(by_reason.items())
        ],
        "bucket_a_entries": [asdict(it) for it in items if it.bucket == "A"],
        "bucket_b_entries": [asdict(it) for it in items if it.bucket == "B"],
        "bucket_c_sample": [asdict(it) for it in items if it.bucket == "C"][:25],
    }


def write_bytes_atomic(dst: Path, data: bytes) -> None:
    """Atomically write bytes to `dst` via sibling `.tmp` + `os.replace`, cleaning up on error."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.with_suffix(dst.suffix + ".tmp")
    try:
        tmp.write_bytes(data)
        os.replace(tmp, dst)
    except BaseException:
        tmp.unlink(missing_ok=True)
        raise


def write_classification_manifest(game_dir: Path, out_json: Path) -> Dict:
    report = scan_game_assets(game_dir)
    write_bytes_atomic(out_json, (json.dumps(report, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))
    return report


def main() -> None:
    import argparse

    ap = argparse.ArgumentParser(description="Classify hsj visual assets into strict Buckets A/B/C.")
    ap.add_argument("game_dir", type=Path, help="Path to extracted work/hsj/game directory")
    ap.add_argument("--out", type=Path, required=True, help="Output JSON manifest path")
    args = ap.parse_args()
    rep = write_classification_manifest(args.game_dir, args.out)
    print(
        f"Scanned {rep['vfs_dat_count']} VFS .DATs | {rep['total_visual_assets']} visual assets | "
        f"A={rep['bucket_counts']['A']} B={rep['bucket_counts']['B']} C={rep['bucket_counts']['C']} | "
        f"upscale_4x={rep['upscale_4x_count']} localize_zh_en={rep['localize_zh_en_count']}"
    )
    for row in rep["breakdown"]:
        print(f"  [{row['bucket']}] {row['reason']}: {row['count']}")


if __name__ == "__main__":
    main()
