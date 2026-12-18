"""Loss-less parser, repacker, and RGBA frame codec for ychjl `.SF2` sprites (`SF2\\x05`).

Binary specification verified directly against `RPG.exe` (CRC32 `0x96F835A0`):
  Loader / decompression: `0x004070D0..0x00407360`, `0x00428CB0..0x00428E6B`
  RGB555 -> RGB565 in-place converter: `0x0044CD7B`
  RGB555/RGB565 RLE tile blitters: `0x0044BAA4..0x0044DAA0`

File layout:
  Fixed header (`0x0000..0x42BC`, 17,084 bytes = 0x10AF dwords):
    +0x00 char[4]  magic               (`b"SF2\\x05"`; loader checks `strncmp == "SF2"`)
    +0x04 uint8    version_flag        (`0x02`)
    +0x05 uint16   header_size         (`0x42BC` = 17,084)
    +0x07 uint16   tile_w              (block width in px; 64, 48, or 256)
    +0x09 uint16   tile_h              (block height in px; 48)
    +0x0B uint8    compression_flag    (`0x6F` = 'o' zlib-compressed body; `0x00` = raw body)
    +0x0C uint32   canvas_w            (logical canvas width)
    +0x10 uint32   canvas_h            (logical canvas height)
    +0x14 uint16   anim_count
    +0x16 uint32   anim_table_off      (file offset to `uint32[anim_count]`)
    +0x1A uint32   anim_section_size
    +0x1E uint16   frame_count
    +0x20 uint32   frame_table_off     (file offset to `uint32[frame_count]`)
    +0x24 uint32   frame_section_size
    +0x28 uint16   tile_count
    +0x2A uint32   tile_table_off      (file offset to `uint32[tile_count]`)
    +0x2E uint32   tile_section_size
    +0x32 uint16   sound_count
    +0x34 uint32   sound_table_off     (file offset to `uint32[sound_count]`)
    +0x38..0x42BB  auxiliary header table (preserved verbatim; `+0x427C` = runtime 565 marker `0x41`)

  Compressed body (`compression_flag == 0x6F`):
    +0x42BC uint32 uncompressed_total_size
    +0x42C0 uint32 uncompressed_total_size_copy (must equal `+0x42BC`)
    +0x42C4 bytes  standard zlib stream inflating to `uncompressed_total_size - 0x42BC` bytes.

  Uncompressed body (starting at `0x42BC`):
    1. Animation section (`anim_table_off`): `uint32 offsets[anim_count]` + animation records.
       Each record has `layer_count` at `+0x54` (`uint16`) and `layer_count * 29 B` entries at `+0x5E`
       (`uint16 frame_idx`, `int16 offset_x`, `int16 offset_y`, ..., `uint8 blend_mode` at `+0x0A`).
    2. Frame section (`frame_table_off`): `uint32 offsets[frame_count]` + frame records.
       Each frame record: `uint16 grid_cols`, `uint16 grid_rows`, `int32 pixel_w`, `int32 pixel_h`,
       `int32 ref_id`, `uint32 meta1`, `uint32 meta2`, `int16 tile_grid[grid_rows * grid_cols]`.
    3. Tile section (`tile_table_off`): `uint32 offsets[tile_count]` + RLE-encoded RGB555 tiles.
       Each tile encodes `tile_h` scanlines of `tile_w` pixels using 1-byte control tokens:
         `count = (b & 0x3F) + 1` (1..64 pixels), `tag = b >> 6`:
           - `tag in (0, 2)` (`0x80..0xBF` on disk): literal run of `count` LE `uint16` RGB555 pixels
           - `tag == 1` (`0x40..0x7F`): transparent skip of `count` pixels (0 payload bytes)
           - `tag == 3` (`0xC0..0xFF`): solid RLE run of 1 LE `uint16` RGB555 pixel repeated `count` times
    4. Sound section (`sound_table_off`): `uint32 offsets[sound_count]` + 16 B PCM header + samples.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image

SF2_MAGIC = b"SF2\x05"
SF2_HEADER_SIZE = 0x42BC  # 17,084 bytes
SF2_COMP_NONE = 0x00
SF2_COMP_ZLIB = 0x6F  # 'o'


@dataclass
class Sf2Frame:
    grid_cols: int
    grid_rows: int
    pixel_w: int
    pixel_h: int
    ref_id: int
    meta1: int
    meta2: int
    tile_grid: List[int]
    trailing: bytes = b""


@dataclass
class Sf2File:
    header_raw: bytes  # exact 0x42BC bytes
    tile_w: int
    tile_h: int
    compression_flag: int
    canvas_w: int
    canvas_h: int
    anim_section_raw: bytes
    frames: List[Sf2Frame]
    tiles_raw: List[bytes]
    sound_section_raw: bytes
    sound_count: int
    # Exact raw compressed stream preserved for bit-identical round-trip when unmodified.
    raw_zlib_stream: Optional[bytes] = None
    uncompressed_total_size: int = 0
    modified: bool = False
    # Exact frame section trailer / alignment bytes if any exist in original file.
    frame_table_trailing: bytes = b""
    tile_table_trailing: bytes = b""

    @property
    def anim_count(self) -> int:
        return struct.unpack_from("<H", self.header_raw, 0x14)[0]

    @property
    def frame_count(self) -> int:
        return len(self.frames)

    @property
    def tile_count(self) -> int:
        return len(self.tiles_raw)


def is_sf2_bytes(data: bytes) -> bool:
    """Return True if data begins with a valid ychjl `SF2\\x05` header."""
    if len(data) < SF2_HEADER_SIZE:
        return False
    if data[:4] != SF2_MAGIC:
        return False
    hdr_sz = struct.unpack_from("<H", data, 5)[0]
    comp = data[0x0B]
    return hdr_sz == SF2_HEADER_SIZE and comp in (SF2_COMP_NONE, SF2_COMP_ZLIB)


def rgb555_to_rgba8(val: int) -> Tuple[int, int, int, int]:
    r5 = (val >> 10) & 0x1F
    g5 = (val >> 5) & 0x1F
    b5 = val & 0x1F
    return (
        (r5 << 3) | (r5 >> 2),
        (g5 << 3) | (g5 >> 2),
        (b5 << 3) | (b5 >> 2),
        255,
    )


def parse_sf2_bytes(data: bytes) -> Sf2File:
    """Parse an `SF2\\x05` binary buffer into a structured, loss-less `Sf2File`."""
    if not is_sf2_bytes(data):
        raise ValueError(f"Not a valid SF2\\x05 file (magic={data[:4]!r}, len={len(data)})")

    header_raw = bytes(data[:SF2_HEADER_SIZE])
    _, tw, th, comp = struct.unpack_from("<HHHB", header_raw, 5)
    cw, ch = struct.unpack_from("<II", header_raw, 0x0C)
    n_anim, off_anim, sz_anim = struct.unpack_from("<HII", header_raw, 0x14)
    n_frm, off_frm, sz_frm = struct.unpack_from("<HII", header_raw, 0x1E)
    n_tile, off_tile, sz_tile = struct.unpack_from("<HII", header_raw, 0x28)
    n_snd, off_snd = struct.unpack_from("<HI", header_raw, 0x32)

    raw_zlib: Optional[bytes] = None
    if comp == SF2_COMP_ZLIB:
        if len(data) < SF2_HEADER_SIZE + 8:
            raise ValueError("Compressed SF2 truncated before zlib size header")
        u1, u2 = struct.unpack_from("<II", data, SF2_HEADER_SIZE)
        if u1 != u2 or u1 < SF2_HEADER_SIZE:
            raise ValueError(f"Invalid compressed SF2 size header: u1={u1}, u2={u2}")
        raw_zlib = bytes(data[SF2_HEADER_SIZE + 8 :])
        body = zlib.decompress(raw_zlib)
        if len(body) != u1 - SF2_HEADER_SIZE:
            raise ValueError(f"Inflated SF2 body size {len(body)} != expected {u1 - SF2_HEADER_SIZE}")
        full = header_raw + body
        uncomp_total = u1
    else:
        full = data
        uncomp_total = len(full)

    # Validate section boundaries
    if off_anim != SF2_HEADER_SIZE:
        raise ValueError(f"Unexpected anim_table_off {off_anim:#x} != {SF2_HEADER_SIZE:#x}")
    if off_anim + sz_anim != off_frm:
        raise ValueError(f"Gap between anim ({off_anim+sz_anim:#x}) and frame ({off_frm:#x}) sections")
    if off_frm + sz_frm != off_tile:
        raise ValueError(f"Gap between frame ({off_frm+sz_frm:#x}) and tile ({off_tile:#x}) sections")
    if off_tile + sz_tile != off_snd:
        raise ValueError(f"Gap between tile ({off_tile+sz_tile:#x}) and sound ({off_snd:#x}) sections")
    if off_snd > len(full):
        raise ValueError(f"SF2 truncated before sound section ({off_snd:#x} > {len(full):#x})")

    anim_section_raw = bytes(full[off_anim : off_anim + sz_anim])

    # Parse frames
    frames: List[Sf2Frame] = []
    frame_trailing = b""
    if n_frm > 0:
        if off_frm + n_frm * 4 > off_frm + sz_frm:
            raise ValueError("Frame offset table exceeds frame section")
        f_offs = list(struct.unpack_from(f"<{n_frm}I", full, off_frm))
        frm_end = off_frm + sz_frm
        for i, fo in enumerate(f_offs):
            next_fo = f_offs[i + 1] if i + 1 < n_frm else frm_end
            if fo < off_frm + n_frm * 4 or fo + 0x18 > next_fo or next_fo > frm_end:
                raise ValueError(f"Frame {i} offset range invalid: {fo:#x}..{next_fo:#x}")
            cols, rows, pw, ph, ref_id, m1, m2 = struct.unpack_from("<HHiiiII", full, fo)
            grid_count = cols * rows
            grid_bytes = grid_count * 2
            rec_end = fo + 0x18 + grid_bytes
            if rec_end > next_fo:
                raise ValueError(f"Frame {i} overruns next frame boundary ({rec_end:#x} > {next_fo:#x})")
            grid = list(struct.unpack_from(f"<{grid_count}h", full, fo + 0x18)) if grid_count else []
            frames.append(
                Sf2Frame(
                    grid_cols=cols,
                    grid_rows=rows,
                    pixel_w=pw,
                    pixel_h=ph,
                    ref_id=ref_id,
                    meta1=m1,
                    meta2=m2,
                    tile_grid=grid,
                    trailing=bytes(full[rec_end:next_fo]),
                )
            )
    else:
        frame_trailing = bytes(full[off_frm : off_frm + sz_frm])

    # Parse tiles (preserve exact slice between consecutive offsets)
    tiles_raw: List[bytes] = []
    tile_trailing = b""
    if n_tile > 0:
        if off_tile + n_tile * 4 > off_tile + sz_tile:
            raise ValueError("Tile offset table exceeds tile section")
        t_offs = list(struct.unpack_from(f"<{n_tile}I", full, off_tile))
        tile_end = off_tile + sz_tile
        for i, to in enumerate(t_offs):
            next_to = t_offs[i + 1] if i + 1 < n_tile else tile_end
            if to < off_tile + n_tile * 4 or next_to < to or next_to > tile_end:
                raise ValueError(f"Tile {i} offset range invalid: {to:#x}..{next_to:#x}")
            tiles_raw.append(bytes(full[to:next_to]))
    else:
        tile_trailing = bytes(full[off_tile : off_tile + sz_tile])

    sound_section_raw = bytes(full[off_snd:])

    return Sf2File(
        header_raw=header_raw,
        tile_w=tw,
        tile_h=th,
        compression_flag=comp,
        canvas_w=cw,
        canvas_h=ch,
        anim_section_raw=anim_section_raw,
        frames=frames,
        tiles_raw=tiles_raw,
        sound_section_raw=sound_section_raw,
        sound_count=n_snd,
        raw_zlib_stream=raw_zlib,
        uncompressed_total_size=uncomp_total,
        modified=False,
        frame_table_trailing=frame_trailing,
        tile_table_trailing=tile_trailing,
    )


def _rebuild_sound_section(sound_section_raw: bytes, sound_count: int, old_off_snd: int, new_off_snd: int) -> bytes:
    if sound_count == 0 or old_off_snd == new_off_snd:
        return sound_section_raw
    if len(sound_section_raw) < sound_count * 4:
        raise ValueError(f"SF2 sound section ({len(sound_section_raw)} B) truncated for {sound_count} entries")
    delta = new_off_snd - old_off_snd
    out = bytearray(sound_section_raw)
    for i in range(sound_count):
        off = struct.unpack_from("<I", out, i * 4)[0]
        shifted = off + delta
        if shifted < 0 or shifted > 0xFFFFFFFF:
            raise ValueError(f"SF2 sound offset {i} out of uint32 range after shift: {shifted}")
        struct.pack_into("<I", out, i * 4, shifted)
    return bytes(out)


def pack_sf2_bytes(sf2: Sf2File, force_rebuild: bool = False, zlib_level: int = 6) -> bytes:
    """Serialize an `Sf2File` back to `SF2\\x05` bytes.

    When `sf2.modified` is False and `force_rebuild` is False:
      - Uncompressed (`0x00`) files rebuild the exact sections byte-for-byte.
      - Compressed (`0x6F`) files preserve the exact original zlib stream for 100% SHA-256 identity.
    When modified (e.g., after `replace_sf2_frame_rgba`), all section offsets/sizes and sound table
    pointers are recalculated and recompressed (if `compression_flag == 0x6F`).
    """
    hdr = bytearray(sf2.header_raw)
    old_off_snd = struct.unpack_from("<I", hdr, 0x34)[0]

    # Rebuild uncompressed body sections
    off_anim = SF2_HEADER_SIZE
    anim_bytes = sf2.anim_section_raw
    sz_anim = len(anim_bytes)

    off_frm = off_anim + sz_anim
    if sf2.frames:
        f_payload = bytearray()
        f_offs: List[int] = []
        f_data_start = off_frm + len(sf2.frames) * 4
        for frm in sf2.frames:
            f_offs.append(f_data_start + len(f_payload))
            f_payload.extend(
                struct.pack(
                    "<HHiiiII",
                    frm.grid_cols,
                    frm.grid_rows,
                    frm.pixel_w,
                    frm.pixel_h,
                    frm.ref_id,
                    frm.meta1,
                    frm.meta2,
                )
            )
            if frm.tile_grid:
                f_payload.extend(struct.pack(f"<{len(frm.tile_grid)}h", *frm.tile_grid))
            if frm.trailing:
                f_payload.extend(frm.trailing)
        frm_bytes = struct.pack(f"<{len(f_offs)}I", *f_offs) + bytes(f_payload)
    else:
        frm_bytes = sf2.frame_table_trailing
    sz_frm = len(frm_bytes)

    off_tile = off_frm + sz_frm
    if sf2.tiles_raw:
        t_payload = bytearray()
        t_offs: List[int] = []
        t_data_start = off_tile + len(sf2.tiles_raw) * 4
        for tb in sf2.tiles_raw:
            t_offs.append(t_data_start + len(t_payload))
            t_payload.extend(tb)
        tile_bytes = struct.pack(f"<{len(t_offs)}I", *t_offs) + bytes(t_payload)
    else:
        tile_bytes = sf2.tile_table_trailing
    sz_tile = len(tile_bytes)

    off_snd = off_tile + sz_tile
    snd_bytes = _rebuild_sound_section(sf2.sound_section_raw, sf2.sound_count, old_off_snd, off_snd)

    # Update header fields
    struct.pack_into("<HHHB", hdr, 5, SF2_HEADER_SIZE, sf2.tile_w, sf2.tile_h, sf2.compression_flag)
    struct.pack_into("<II", hdr, 0x0C, sf2.canvas_w, sf2.canvas_h)
    struct.pack_into("<II", hdr, 0x16, off_anim, sz_anim)
    struct.pack_into("<HII", hdr, 0x1E, len(sf2.frames), off_frm, sz_frm)
    struct.pack_into("<HII", hdr, 0x28, len(sf2.tiles_raw), off_tile, sz_tile)
    struct.pack_into("<HI", hdr, 0x32, sf2.sound_count, off_snd)

    body = anim_bytes + frm_bytes + tile_bytes + snd_bytes
    uncomp_total = SF2_HEADER_SIZE + len(body)

    if sf2.compression_flag == SF2_COMP_ZLIB:
        if (not sf2.modified) and (not force_rebuild) and (sf2.raw_zlib_stream is not None):
            zstream = sf2.raw_zlib_stream
        else:
            zstream = zlib.compress(body, level=zlib_level)
        return bytes(hdr) + struct.pack("<II", uncomp_total, uncomp_total) + zstream
    return bytes(hdr) + body


def decode_sf2_tile_rgba(tile_rle: bytes, tile_w: int, tile_h: int) -> np.ndarray:
    """Decode one RLE-compressed RGB555 tile into an `(tile_h, tile_w, 4)` uint8 RGBA array."""
    out = np.zeros((tile_h, tile_w, 4), dtype=np.uint8)
    pos = 0
    n = len(tile_rle)
    for y in range(tile_h):
        x = 0
        while x < tile_w:
            if pos >= n:
                raise ValueError(f"Truncated SF2 tile RLE at y={y}, x={x}")
            ctrl = tile_rle[pos]
            pos += 1
            cnt = (ctrl & 0x3F) + 1
            if x + cnt > tile_w:
                raise ValueError(f"SF2 tile RLE row {y} overflow: {x}+{cnt} > {tile_w}")
            tag = ctrl >> 6
            if tag == 1:
                # Transparent skip (already RGBA 0,0,0,0)
                x += cnt
            elif tag == 3:
                if pos + 2 > n:
                    raise ValueError(f"Truncated SF2 solid run at y={y}, x={x}")
                val = struct.unpack_from("<H", tile_rle, pos)[0]
                pos += 2
                out[y, x : x + cnt] = rgb555_to_rgba8(val)
                x += cnt
            else:
                # Literal run (tag == 2 on disk; tag == 0 also handled identically by RPG.exe)
                if pos + cnt * 2 > n:
                    raise ValueError(f"Truncated SF2 literal run at y={y}, x={x} (need {cnt * 2} B)")
                vals = np.frombuffer(tile_rle, dtype="<u2", count=cnt, offset=pos)
                pos += cnt * 2
                r5 = (vals >> 10) & 0x1F
                g5 = (vals >> 5) & 0x1F
                b5 = vals & 0x1F
                out[y, x : x + cnt, 0] = (r5 << 3) | (r5 >> 2)
                out[y, x : x + cnt, 1] = (g5 << 3) | (g5 >> 2)
                out[y, x : x + cnt, 2] = (b5 << 3) | (b5 >> 2)
                out[y, x : x + cnt, 3] = 255
                x += cnt
    return out


def encode_sf2_tile_rgba(tile_rgba: np.ndarray, alpha_threshold: int = 128) -> bytes:
    """Encode an `(tile_h, tile_w, 4)` uint8 RGBA tile into `SF2\\x05` RGB555 RLE bytes.

    Uses the exact on-disk control byte convention verified in `RPG.exe`:
      - `0x40 | (cnt - 1)` for transparent runs (`alpha < alpha_threshold`)
      - `0xC0 | (cnt - 1)` for solid opaque runs (`cnt >= 2` identical RGB555 values)
      - `0x80 | (cnt - 1)` for literal opaque runs (`1..64` pixels)
    """
    if tile_rgba.ndim != 3 or tile_rgba.shape[2] != 4:
        raise ValueError(f"Expected (H, W, 4) RGBA tile, got {tile_rgba.shape}")
    th, tw, _ = tile_rgba.shape
    alpha = tile_rgba[:, :, 3] >= alpha_threshold
    r5 = (tile_rgba[:, :, 0].astype(np.uint16) >> 3) << 10
    g5 = (tile_rgba[:, :, 1].astype(np.uint16) >> 3) << 5
    b5 = tile_rgba[:, :, 2].astype(np.uint16) >> 3
    pix555 = (r5 | g5 | b5).tolist()
    opaque = alpha.tolist()

    out = bytearray()
    for y in range(th):
        row_p = pix555[y]
        row_a = opaque[y]
        x = 0
        while x < tw:
            if not row_a[x]:
                run = 1
                while x + run < tw and run < 64 and not row_a[x + run]:
                    run += 1
                out.append(0x40 | (run - 1))
                x += run
            else:
                val = row_p[x]
                run = 1
                while x + run < tw and run < 64 and row_a[x + run] and row_p[x + run] == val:
                    run += 1
                if run >= 2:
                    out.append(0xC0 | (run - 1))
                    out.extend(struct.pack("<H", val))
                    x += run
                else:
                    # Collect literal opaque pixels until transparent or a >=3 repeat starts
                    lit_start = x
                    lit_len = 1
                    while x + lit_len < tw and lit_len < 64 and row_a[x + lit_len]:
                        # Stop literal run if a solid repeat of >=3 starts here
                        if (
                            x + lit_len + 2 < tw
                            and row_a[x + lit_len + 1]
                            and row_a[x + lit_len + 2]
                            and row_p[x + lit_len] == row_p[x + lit_len + 1] == row_p[x + lit_len + 2]
                        ):
                            break
                        lit_len += 1
                    out.append(0x80 | (lit_len - 1))
                    out.extend(struct.pack(f"<{lit_len}H", *row_p[lit_start : lit_start + lit_len]))
                    x += lit_len
    return bytes(out)


def decode_sf2_frame_rgba(sf2: Sf2File, frame_idx: int = 0, crop_to_pixel_dims: bool = True) -> Image.Image:
    """Decode frame `frame_idx` of an `Sf2File` into an RGBA `PIL.Image`."""
    if frame_idx < 0 or frame_idx >= len(sf2.frames):
        raise IndexError(f"Frame index {frame_idx} out of range (0..{len(sf2.frames) - 1})")
    frm = sf2.frames[frame_idx]
    tw, th = sf2.tile_w, sf2.tile_h
    full_w = frm.grid_cols * tw
    full_h = frm.grid_rows * th
    if full_w == 0 or full_h == 0:
        return Image.new("RGBA", (max(1, frm.pixel_w), max(1, frm.pixel_h)), (0, 0, 0, 0))

    canvas = np.zeros((full_h, full_w, 4), dtype=np.uint8)
    tile_cache: Dict[int, np.ndarray] = {}
    for row in range(frm.grid_rows):
        for col in range(frm.grid_cols):
            t_idx = frm.tile_grid[row * frm.grid_cols + col]
            if t_idx < 0 or t_idx >= len(sf2.tiles_raw):
                continue
            tile_arr = tile_cache.get(t_idx)
            if tile_arr is None:
                tile_arr = decode_sf2_tile_rgba(sf2.tiles_raw[t_idx], tw, th)
                tile_cache[t_idx] = tile_arr
            y0 = row * th
            x0 = col * tw
            canvas[y0 : y0 + th, x0 : x0 + tw] = tile_arr

    if crop_to_pixel_dims and frm.pixel_w > 0 and frm.pixel_h > 0:
        cw = min(full_w, frm.pixel_w)
        ch = min(full_h, frm.pixel_h)
        canvas = canvas[:ch, :cw]
    return Image.fromarray(canvas, mode="RGBA")


def encode_sf2_frame_rgba(
    img: Image.Image,
    tile_w: int = 64,
    tile_h: int = 48,
    alpha_threshold: int = 128,
) -> Tuple[int, int, List[bytes], List[int]]:
    """Slice an RGBA image into deduplicated `SF2\\x05` RLE tiles + tile grid.

    Returns `(grid_cols, grid_rows, unique_tiles_raw, tile_grid_indices)`.
    """
    if tile_w <= 0 or tile_h <= 0:
        raise ValueError(f"Invalid SF2 tile dimensions: {tile_w}x{tile_h}")
    rgba = np.asarray(img.convert("RGBA"), dtype=np.uint8)
    h, w, _ = rgba.shape
    if w <= 0 or h <= 0:
        raise ValueError(f"Cannot encode empty image ({w}x{h}) into SF2 frame")
    grid_cols = (w + tile_w - 1) // tile_w
    grid_rows = (h + tile_h - 1) // tile_h
    padded = np.zeros((grid_rows * tile_h, grid_cols * tile_w, 4), dtype=np.uint8)
    padded[:h, :w] = rgba

    unique_tiles: List[bytes] = []
    tile_map: Dict[bytes, int] = {}
    grid: List[int] = []
    for row in range(grid_rows):
        for col in range(grid_cols):
            patch = padded[row * tile_h : (row + 1) * tile_h, col * tile_w : (col + 1) * tile_w]
            rle = encode_sf2_tile_rgba(patch, alpha_threshold=alpha_threshold)
            idx = tile_map.get(rle)
            if idx is None:
                idx = len(unique_tiles)
                tile_map[rle] = idx
                unique_tiles.append(rle)
            grid.append(idx)
    return grid_cols, grid_rows, unique_tiles, grid


def replace_sf2_frame_rgba(
    sf2: Sf2File,
    frame_idx: int,
    img: Image.Image,
    alpha_threshold: int = 128,
) -> None:
    """Replace a single frame in `sf2` with a localized RGBA image (e.g. Bucket A UI graphic).

    Deduplicates new tiles, prunes tiles orphaned by the replaced frame across all frames,
    expands logical canvas dimensions if needed, and enforces the signed int16 tile index limit.
    """
    if frame_idx < 0 or frame_idx >= len(sf2.frames):
        raise IndexError(f"Frame index {frame_idx} out of range (0..{len(sf2.frames) - 1})")
    if sf2.tile_w <= 0 or sf2.tile_h <= 0:
        raise ValueError(f"Cannot repack frame into SF2 with invalid tile dims {sf2.tile_w}x{sf2.tile_h}")
    if img.width <= 0 or img.height <= 0:
        raise ValueError(f"Replacement frame image must have positive dimensions, got {img.width}x{img.height}")

    cols, rows, new_tiles, local_grid = encode_sf2_frame_rgba(
        img, tile_w=sf2.tile_w, tile_h=sf2.tile_h, alpha_threshold=alpha_threshold
    )
    candidate_tiles = list(sf2.tiles_raw)
    existing_map: Dict[bytes, int] = {tb: i for i, tb in enumerate(candidate_tiles)}
    global_grid: List[int] = []
    for local_idx in local_grid:
        tb = new_tiles[local_idx]
        g_idx = existing_map.get(tb)
        if g_idx is None:
            g_idx = len(candidate_tiles)
            existing_map[tb] = g_idx
            candidate_tiles.append(tb)
        global_grid.append(g_idx)

    # Compute compacted tiles & remapped grids locally before mutating `sf2` so any ValueError leaves `sf2` intact.
    candidate_grids = [
        global_grid if i == frame_idx else f.tile_grid
        for i, f in enumerate(sf2.frames)
    ]
    used_indices = {t for g in candidate_grids for t in g if 0 <= t < len(candidate_tiles)}
    if len(used_indices) < len(candidate_tiles):
        remap: Dict[int, int] = {}
        final_tiles: List[bytes] = []
        for old_i, tb in enumerate(candidate_tiles):
            if old_i in used_indices:
                remap[old_i] = len(final_tiles)
                final_tiles.append(tb)
        final_grids = [[remap[t] if t in remap else t for t in g] for g in candidate_grids]
    else:
        final_tiles = candidate_tiles
        final_grids = candidate_grids

    if len(final_tiles) > 32767:
        raise ValueError(f"SF2 tile count {len(final_tiles)} exceeds signed int16 grid limit (32767)")

    frm = sf2.frames[frame_idx]
    frm.grid_cols = cols
    frm.grid_rows = rows
    frm.pixel_w = img.width
    frm.pixel_h = img.height
    for f, new_grid in zip(sf2.frames, final_grids):
        f.tile_grid = new_grid
    sf2.tiles_raw = final_tiles
    sf2.canvas_w = max(sf2.canvas_w, img.width)
    sf2.canvas_h = max(sf2.canvas_h, img.height)
    sf2.modified = True


def parse_sf2_file(path: Path) -> Sf2File:
    return parse_sf2_bytes(path.read_bytes())
