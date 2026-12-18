"""Lossless codec for Han Tang SAF\\x05 (Tiandi Jie: Shenmo Zhizun Zhuan) sprite/UI archives.

Binary format verified by disassembly of Sm_win2.exe (CSaf @ 0x0043C280..0x0043D400,
RLE RGB555 tile decoder @ 0x004015CF):
  - Header (116 B):
      0x00..0x03: magic "SAF\\x05"
      0x04      : u8 version (2)
      0x05..0x06: u16 header_size (116)
      0x07..0x08: u16 tile_w (30)
      0x09..0x0A: u16 tile_h (24)
      0x0B      : u8 reserved0
      0x0C..0x15: Chunk 1 (Frames):   u16 count, u32 table_off, u32 chunk_size
      0x16..0x1F: Chunk 2 (Pictures): u16 count, u32 table_off, u32 chunk_size
      0x20..0x29: Chunk 3 (Tiles):    u16 count, u32 table_off, u32 chunk_size
      0x2A..0x33: Chunk 4 (Sounds):   u16 count, u32 table_off, u32 chunk_size
      0x34..0x73: 64 B reserved header tail (preserved verbatim)
  - Chunk 1 (Frames): u32[count] absolute file offsets; each record:
      8 B frame header + u16 layer_count + layer_count * 13 B (<HhhBhhh):
      (pic_idx [bit 15 = external CSaf ref], offset_x, offset_y, blend_mode, p1, p2, p3)
  - Chunk 2 (Pictures): u32[count] absolute file offsets; each record:
      u16 cols, u16 rows, i16[cols * rows] tile indices into Chunk 3
  - Chunk 3 (Tiles): u32[count] absolute file offsets; each tile is 30x24 RGB555 RLE:
      ctrl byte per run, count = (ctrl & 0x3F) + 1:
        (ctrl & 0x40) == 0    -> literal run of `count` u16 RGB555 pixels (0x80..0xBF)
        (ctrl & 0xC0) == 0x40 -> transparent skip of `count` pixels (0x40..0x7F)
        (ctrl & 0xC0) == 0xC0 -> repeat single u16 RGB555 pixel `count` times (0xC0..0xFF)
  - Chunk 4 (Sounds): u32[count] absolute file offsets; each record:
      u8 ch, u8 bits, u16 rate, u32 size, raw PCM payload[size].
"""

from __future__ import annotations

import json
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image

SAF_MAGIC = b"SAF\x05"
SAF_HEADER_SIZE = 116
SAF_TILE_W = 30
SAF_TILE_H = 24

# Exact lookup tables for lossless 5-bit <-> 8-bit conversion:
#   c5 -> c8 = (c5 << 3) | (c5 >> 2)
#   c8 -> c5 = (c8 * 31 + 127) // 255   (exact inverse for all 32 values 0..31)
_LUT_5_TO_8 = np.array([(i << 3) | (i >> 2) for i in range(32)], dtype=np.uint8)
_LUT_8_TO_5 = np.array([(i * 31 + 127) // 255 for i in range(256)], dtype=np.uint16)


class SafFormatError(ValueError):
    """Raised when a file is not a valid SAF\\x05 archive."""


@dataclass
class SafLayer:
    pic_idx: int
    offset_x: int
    offset_y: int
    blend_mode: int
    param1: int
    param2: int
    param3: int

    @property
    def is_external(self) -> bool:
        return bool(self.pic_idx & 0x8000)

    def to_dict(self) -> Dict:
        return {
            "pic_idx": self.pic_idx,
            "offset_x": self.offset_x,
            "offset_y": self.offset_y,
            "blend_mode": self.blend_mode,
            "param1": self.param1,
            "param2": self.param2,
            "param3": self.param3,
        }

    @classmethod
    def from_dict(cls, d: Dict) -> "SafLayer":
        return cls(
            pic_idx=int(d["pic_idx"]),
            offset_x=int(d["offset_x"]),
            offset_y=int(d["offset_y"]),
            blend_mode=int(d["blend_mode"]),
            param1=int(d["param1"]),
            param2=int(d["param2"]),
            param3=int(d["param3"]),
        )


@dataclass
class SafFrame:
    header_raw: bytes  # 8 bytes
    layers: List[SafLayer] = field(default_factory=list)


@dataclass
class SafPicture:
    cols: int
    rows: int
    tile_indices: List[int]  # len == cols * rows


@dataclass
class SafSound:
    header_raw: bytes  # 8 bytes (u8, u8, u16, u32 size)
    payload: bytes


@dataclass
class SafArchive:
    version: int
    header_size: int
    tile_w: int
    tile_h: int
    reserved0: int
    reserved_tail: bytes  # 64 bytes (0x34..0x73)
    frames: List[SafFrame]
    pictures: List[SafPicture]
    tiles_rle: List[bytes]
    sounds: List[SafSound]

    def summary(self) -> Dict:
        pic_dims = [(p.cols * self.tile_w, p.rows * self.tile_h) for p in self.pictures]
        max_w = max((w for w, _ in pic_dims), default=0)
        max_h = max((h for _, h in pic_dims), default=0)
        return {
            "version": self.version,
            "header_size": self.header_size,
            "tile_w": self.tile_w,
            "tile_h": self.tile_h,
            "frame_count": len(self.frames),
            "picture_count": len(self.pictures),
            "tile_count": len(self.tiles_rle),
            "sound_count": len(self.sounds),
            "max_picture_w": max_w,
            "max_picture_h": max_h,
            "pictures": [
                {
                    "index": i,
                    "cols": p.cols,
                    "rows": p.rows,
                    "width": p.cols * self.tile_w,
                    "height": p.rows * self.tile_h,
                }
                for i, p in enumerate(self.pictures)
            ],
        }


def decode_tile_rle(
    data: bytes | memoryview,
    offset: int,
    tile_w: int = SAF_TILE_W,
    tile_h: int = SAF_TILE_H,
) -> Tuple[np.ndarray, int]:
    """Decode one RLE RGB555 tile at `offset` into an (H, W, 4) uint8 RGBA array.

    Returns (rgba_array, next_offset).
    """
    mv = memoryview(data)
    n_bytes = len(mv)
    rgba = np.zeros((tile_h, tile_w, 4), dtype=np.uint8)
    pos = offset

    for y in range(tile_h):
        x = 0
        while x < tile_w:
            if pos >= n_bytes:
                raise SafFormatError(f"Unexpected EOF in tile RLE at byte 0x{pos:X} (row {y}, x {x})")
            ctrl = mv[pos]
            pos += 1
            cnt = (ctrl & 0x3F) + 1
            if x + cnt > tile_w:
                raise SafFormatError(
                    f"Tile RLE scanline overflow at byte 0x{pos - 1:X}: row={y}, x={x}, cnt={cnt}, tile_w={tile_w}"
                )
            if (ctrl & 0x40) == 0:
                end = pos + cnt * 2
                if end > n_bytes:
                    raise SafFormatError(f"Unexpected EOF in literal run at 0x{pos:X}")
                pxs = np.frombuffer(mv[pos:end], dtype="<u2")
                rgba[y, x : x + cnt, 0] = _LUT_5_TO_8[(pxs >> 10) & 0x1F]
                rgba[y, x : x + cnt, 1] = _LUT_5_TO_8[(pxs >> 5) & 0x1F]
                rgba[y, x : x + cnt, 2] = _LUT_5_TO_8[pxs & 0x1F]
                rgba[y, x : x + cnt, 3] = 255
                pos = end
            elif (ctrl & 0x80) == 0:
                # Transparent skip: rgba already zero-initialized
                pass
            else:
                if pos + 2 > n_bytes:
                    raise SafFormatError(f"Unexpected EOF in repeat run at 0x{pos:X}")
                px = mv[pos] | (mv[pos + 1] << 8)
                pos += 2
                rgba[y, x : x + cnt, 0] = _LUT_5_TO_8[(px >> 10) & 0x1F]
                rgba[y, x : x + cnt, 1] = _LUT_5_TO_8[(px >> 5) & 0x1F]
                rgba[y, x : x + cnt, 2] = _LUT_5_TO_8[px & 0x1F]
                rgba[y, x : x + cnt, 3] = 255
            x += cnt

    return rgba, pos


def rgba_to_rgb555_grid(rgba: np.ndarray) -> Tuple[np.ndarray, np.ndarray]:
    """Convert an (H, W, 4) uint8 RGBA array into (rgb555_u16, opaque_bool) arrays."""
    if rgba.ndim != 3 or rgba.shape[2] != 4:
        raise ValueError(f"Expected (H, W, 4) RGBA array, got {rgba.shape}")
    r5 = _LUT_8_TO_5[rgba[:, :, 0]]
    g5 = _LUT_8_TO_5[rgba[:, :, 1]]
    b5 = _LUT_8_TO_5[rgba[:, :, 2]]
    rgb555 = (r5 << 10) | (g5 << 5) | b5
    opaque = rgba[:, :, 3] >= 128
    return rgb555.astype("<u2", copy=False), opaque


def encode_tile_rle(rgba: np.ndarray) -> bytes:
    """Encode a single (H, W, 4) uint8 RGBA tile into SAF\\x05 RLE RGB555 bytes."""
    tile_h, tile_w, _ = rgba.shape
    rgb555, opaque = rgba_to_rgb555_grid(rgba)

    # Fast path: fully transparent tile (very common in sprite/UI borders)
    if not opaque.any():
        row_runs = bytearray()
        rem = tile_w
        while rem > 0:
            step = min(rem, 64)
            row_runs.append(0x40 | (step - 1))
            rem -= step
        return bytes(row_runs) * tile_h

    # Fast path: fully opaque uniform-color tile
    if opaque.all():
        first_val = int(rgb555[0, 0])
        if bool(np.all(rgb555 == first_val)):
            lo, hi = first_val & 0xFF, (first_val >> 8) & 0xFF
            row_runs = bytearray()
            rem = tile_w
            while rem > 0:
                step = min(rem, 64)
                if step >= 2:
                    row_runs.extend((0xC0 | (step - 1), lo, hi))
                else:
                    row_runs.extend((0x80, lo, hi))
                rem -= step
            return bytes(row_runs) * tile_h

    out = bytearray()

    for y in range(tile_h):
        row_px = rgb555[y].tolist()
        row_op = opaque[y].tolist()
        x = 0
        while x < tile_w:
            if not row_op[x]:
                # Transparent skip run (0x40..0x7F)
                start = x
                while x < tile_w and not row_op[x] and (x - start) < 64:
                    x += 1
                out.append(0x40 | ((x - start) - 1))
                continue

            # Check repeat run length of identical opaque pixel
            val = row_px[x]
            rep_end = x + 1
            while rep_end < tile_w and row_op[rep_end] and row_px[rep_end] == val and (rep_end - x) < 64:
                rep_end += 1
            if rep_end - x >= 2:
                out.append(0xC0 | ((rep_end - x) - 1))
                out.append(val & 0xFF)
                out.append((val >> 8) & 0xFF)
                x = rep_end
                continue

            # Literal run (0x80..0xBF), stopping before transparent or >=3 repeat
            start = x
            x += 1
            while x < tile_w and row_op[x] and (x - start) < 64:
                if x + 2 < tile_w and row_op[x + 1] and row_op[x + 2] and row_px[x] == row_px[x + 1] == row_px[x + 2]:
                    break
                x += 1
            cnt = x - start
            out.append(0x80 | (cnt - 1))
            for i in range(start, x):
                px = row_px[i]
                out.append(px & 0xFF)
                out.append((px >> 8) & 0xFF)

    return bytes(out)


def parse_saf_bytes(data: bytes) -> SafArchive:
    """Parse a complete SAF\\x05 binary buffer into a SafArchive."""
    n = len(data)
    if n < SAF_HEADER_SIZE or data[:4] != SAF_MAGIC:
        magic = data[:4]
        raise SafFormatError(f"Not a SAF\\x05 archive (magic={magic!r}, size={n})")

    ver, hdr_sz, tile_w, tile_h, reserved0 = struct.unpack_from("<BHHHB", data, 4)
    if hdr_sz < 0x34 or hdr_sz > n:
        raise SafFormatError(f"Invalid SAF header_size={hdr_sz} for buffer size={n}")
    if tile_w == 0 or tile_h == 0:
        raise SafFormatError(f"Invalid SAF tile dims: {tile_w}x{tile_h}")

    c1, o1, s1 = struct.unpack_from("<HII", data, 0x0C)
    c2, o2, s2 = struct.unpack_from("<HII", data, 0x16)
    c3, o3, s3 = struct.unpack_from("<HII", data, 0x20)
    c4, o4, s4 = struct.unpack_from("<HII", data, 0x2A)
    reserved_tail = data[0x34:hdr_sz]

    # Chunk 1: Frames
    frames: List[SafFrame] = []
    if c1 > 0:
        if o1 + c1 * 4 > n:
            raise SafFormatError(f"Chunk 1 offset table out of bounds (o1=0x{o1:X}, c1={c1}, size={n})")
        offs1 = struct.unpack_from(f"<{c1}I", data, o1)
        for fi, off in enumerate(offs1):
            if off + 10 > n:
                raise SafFormatError(f"Frame {fi} header out of bounds (off=0x{off:X}, size={n})")
            hdr_raw = data[off : off + 8]
            n_layers = struct.unpack_from("<H", data, off + 8)[0]
            lpos = off + 10
            if lpos + n_layers * 13 > n:
                raise SafFormatError(f"Frame {fi} layers out of bounds (n_layers={n_layers}, off=0x{off:X}, size={n})")
            layers: List[SafLayer] = []
            for _ in range(n_layers):
                pic_idx, ox, oy, bmode, p1, p2, p3 = struct.unpack_from("<HhhBhhh", data, lpos)
                layers.append(SafLayer(pic_idx, ox, oy, bmode, p1, p2, p3))
                lpos += 13
            frames.append(SafFrame(header_raw=hdr_raw, layers=layers))

    # Chunk 2: Pictures
    pictures: List[SafPicture] = []
    if c2 > 0:
        if o2 + c2 * 4 > n:
            raise SafFormatError(f"Chunk 2 offset table out of bounds (o2=0x{o2:X}, c2={c2}, size={n})")
        offs2 = struct.unpack_from(f"<{c2}I", data, o2)
        for pi, off in enumerate(offs2):
            if off + 4 > n:
                raise SafFormatError(f"Picture {pi} header out of bounds (off=0x{off:X}, size={n})")
            cols, rows = struct.unpack_from("<HH", data, off)
            n_cells = cols * rows
            if off + 4 + n_cells * 2 > n:
                raise SafFormatError(f"Picture {pi} tile grid out of bounds ({cols}x{rows}, off=0x{off:X}, size={n})")
            idxs = list(struct.unpack_from(f"<{n_cells}h", data, off + 4))
            for tidx in idxs:
                if tidx < 0 or tidx >= c3:
                    raise SafFormatError(f"Picture {pi} has out-of-range tile index {tidx} (tile_count={c3})")
            pictures.append(SafPicture(cols=cols, rows=rows, tile_indices=idxs))

    # Chunk 3: Tiles (slice exact RLE payload per tile)
    tiles_rle: List[bytes] = []
    if c3 > 0:
        if o3 + c3 * 4 > n:
            raise SafFormatError(f"Chunk 3 offset table out of bounds (o3=0x{o3:X}, c3={c3}, size={n})")
        offs3 = struct.unpack_from(f"<{c3}I", data, o3)
        mv = memoryview(data)
        # Fast contiguous slicing is only safe when offsets are strictly monotonic and in-bounds
        is_monotonic = all(offs3[i] < offs3[i + 1] for i in range(c3 - 1)) and offs3[-1] < n
        for idx, off in enumerate(offs3):
            if off >= n:
                raise SafFormatError(f"Tile {idx} offset out of bounds (off=0x{off:X}, size={n})")
            if is_monotonic and idx + 1 < c3:
                end = offs3[idx + 1]
            else:
                _, end = decode_tile_rle(mv, off, tile_w=tile_w, tile_h=tile_h)
            tiles_rle.append(data[off:end])

    # Chunk 4: Sounds
    sounds: List[SafSound] = []
    if c4 > 0:
        if o4 + c4 * 4 > n:
            raise SafFormatError(f"Chunk 4 offset table out of bounds (o4=0x{o4:X}, c4={c4}, size={n})")
        offs4 = struct.unpack_from(f"<{c4}I", data, o4)
        for si, off in enumerate(offs4):
            if off + 8 > n:
                raise SafFormatError(f"Sound {si} header out of bounds (off=0x{off:X}, size={n})")
            shdr = data[off : off + 8]
            pcm_size = struct.unpack_from("<I", data, off + 4)[0]
            if off + 8 + pcm_size > n:
                raise SafFormatError(f"Sound {si} PCM payload out of bounds (pcm_size={pcm_size}, off=0x{off:X}, size={n})")
            sounds.append(SafSound(header_raw=shdr, payload=data[off + 8 : off + 8 + pcm_size]))

    return SafArchive(
        version=ver,
        header_size=hdr_sz,
        tile_w=tile_w,
        tile_h=tile_h,
        reserved0=reserved0,
        reserved_tail=reserved_tail,
        frames=frames,
        pictures=pictures,
        tiles_rle=tiles_rle,
        sounds=sounds,
    )


def pack_saf_bytes(arch: SafArchive) -> bytes:
    """Serialize a SafArchive back into a valid SAF\\x05 binary buffer."""
    hdr_sz = arch.header_size
    if len(arch.reserved_tail) != hdr_sz - 0x34:
        raise ValueError(f"reserved_tail len {len(arch.reserved_tail)} != header_size - 0x34 ({hdr_sz - 0x34})")
    if len(arch.frames) > 0xFFFF or len(arch.pictures) > 0xFFFF or len(arch.sounds) > 0xFFFF:
        raise ValueError("SAF\\x05 frame/picture/sound counts must fit in u16 (<= 65535)")
    # CSaf::DrawPicture uses movsx edx, word ptr [eax] (signed i16 tile index)
    if len(arch.tiles_rle) > 0x7FFF:
        raise ValueError(f"SAF\\x05 tile count {len(arch.tiles_rle)} exceeds signed i16 limit (32767)")

    # Chunk 1: Frames
    o1 = hdr_sz
    c1 = len(arch.frames)
    c1_data = bytearray()
    c1_offs: List[int] = []
    c1_payload_base = o1 + c1 * 4
    for fi, f in enumerate(arch.frames):
        if len(f.header_raw) != 8:
            raise ValueError(f"Frame {fi} header_raw must be 8 bytes, got {len(f.header_raw)}")
        c1_offs.append(c1_payload_base + len(c1_data))
        c1_data.extend(f.header_raw)
        c1_data.extend(struct.pack("<H", len(f.layers)))
        for lyr in f.layers:
            c1_data.extend(
                struct.pack(
                    "<HhhBhhh",
                    lyr.pic_idx,
                    lyr.offset_x,
                    lyr.offset_y,
                    lyr.blend_mode,
                    lyr.param1,
                    lyr.param2,
                    lyr.param3,
                )
            )
    c1_bytes = (struct.pack(f"<{c1}I", *c1_offs) if c1 else b"") + bytes(c1_data)
    s1 = len(c1_bytes)

    # Chunk 2: Pictures
    o2 = o1 + s1
    c2 = len(arch.pictures)
    c2_data = bytearray()
    c2_offs: List[int] = []
    c2_payload_base = o2 + c2 * 4
    for pi, pic in enumerate(arch.pictures):
        if len(pic.tile_indices) != pic.cols * pic.rows:
            raise ValueError(f"Picture {pi} tile_indices len {len(pic.tile_indices)} != {pic.cols}*{pic.rows}")
        for tidx in pic.tile_indices:
            if tidx < 0 or tidx >= len(arch.tiles_rle):
                raise ValueError(f"Picture {pi} tile index {tidx} out of range 0..{len(arch.tiles_rle) - 1}")
        c2_offs.append(c2_payload_base + len(c2_data))
        c2_data.extend(struct.pack("<HH", pic.cols, pic.rows))
        if pic.tile_indices:
            c2_data.extend(struct.pack(f"<{len(pic.tile_indices)}h", *pic.tile_indices))
    c2_bytes = (struct.pack(f"<{c2}I", *c2_offs) if c2 else b"") + bytes(c2_data)
    s2 = len(c2_bytes)

    # Chunk 3: Tiles
    o3 = o2 + s2
    c3 = len(arch.tiles_rle)
    c3_data = bytearray()
    c3_offs: List[int] = []
    c3_payload_base = o3 + c3 * 4
    for tile_rle in arch.tiles_rle:
        c3_offs.append(c3_payload_base + len(c3_data))
        c3_data.extend(tile_rle)
    c3_bytes = (struct.pack(f"<{c3}I", *c3_offs) if c3 else b"") + bytes(c3_data)
    s3 = len(c3_bytes)

    # Chunk 4: Sounds
    o4 = o3 + s3
    c4 = len(arch.sounds)
    c4_data = bytearray()
    c4_offs: List[int] = []
    c4_payload_base = o4 + c4 * 4
    for si, snd in enumerate(arch.sounds):
        if len(snd.header_raw) != 8:
            raise ValueError(f"Sound {si} header_raw must be 8 bytes, got {len(snd.header_raw)}")
        declared_sz = struct.unpack_from("<I", snd.header_raw, 4)[0]
        if declared_sz != len(snd.payload):
            raise ValueError(f"Sound {si} header size {declared_sz} != payload len {len(snd.payload)}")
        c4_offs.append(c4_payload_base + len(c4_data))
        c4_data.extend(snd.header_raw)
        c4_data.extend(snd.payload)
    c4_bytes = (struct.pack(f"<{c4}I", *c4_offs) if c4 else b"") + bytes(c4_data)
    s4 = len(c4_bytes)

    header = bytearray()
    header.extend(SAF_MAGIC)
    header.extend(struct.pack("<BHHHB", arch.version, hdr_sz, arch.tile_w, arch.tile_h, arch.reserved0))
    header.extend(struct.pack("<HII", c1, o1, s1))
    header.extend(struct.pack("<HII", c2, o2, s2))
    header.extend(struct.pack("<HII", c3, o3, s3))
    header.extend(struct.pack("<HII", c4, o4, s4))
    header.extend(arch.reserved_tail)
    assert len(header) == hdr_sz

    return bytes(header) + c1_bytes + c2_bytes + c3_bytes + c4_bytes


def decode_picture_rgba(arch: SafArchive, pic_idx: int, tile_cache: Optional[Dict[int, np.ndarray]] = None) -> np.ndarray:
    """Decode picture `pic_idx` to an (rows*tile_h, cols*tile_w, 4) uint8 RGBA array."""
    pic = arch.pictures[pic_idx]
    tw, th = arch.tile_w, arch.tile_h
    canvas = np.zeros((pic.rows * th, pic.cols * tw, 4), dtype=np.uint8)
    cache = tile_cache if tile_cache is not None else {}

    for r in range(pic.rows):
        y0 = r * th
        for c in range(pic.cols):
            tidx = pic.tile_indices[r * pic.cols + c]
            tile = cache.get(tidx)
            if tile is None:
                tile, _ = decode_tile_rle(arch.tiles_rle[tidx], 0, tile_w=tw, tile_h=th)
                cache[tidx] = tile
            canvas[y0 : y0 + th, c * tw : (c + 1) * tw] = tile
    return canvas


def decode_picture_image(arch: SafArchive, pic_idx: int, tile_cache: Optional[Dict[int, np.ndarray]] = None) -> Image.Image:
    """Decode picture `pic_idx` to a PIL RGBA Image."""
    return Image.fromarray(decode_picture_rgba(arch, pic_idx, tile_cache=tile_cache), mode="RGBA")


def composite_frame_rgba(
    arch: SafArchive,
    frame_idx: int,
    pic_cache: Optional[Dict[int, np.ndarray]] = None,
    tile_cache: Optional[Dict[int, np.ndarray]] = None,
) -> Optional[Tuple[np.ndarray, Tuple[int, int]]]:
    """Composite all internal layers of a frame onto its tight bounding box.

    Returns (rgba_array, (min_x, min_y)) or None if the frame has no local layers.
    """
    frame = arch.frames[frame_idx]
    local_layers = [lyr for lyr in frame.layers if not lyr.is_external and 0 <= lyr.pic_idx < len(arch.pictures)]
    if not local_layers:
        return None

    pcache = pic_cache if pic_cache is not None else {}
    tcache = tile_cache if tile_cache is not None else {}

    min_x = min(lyr.offset_x for lyr in local_layers)
    min_y = min(lyr.offset_y for lyr in local_layers)
    max_x = max(lyr.offset_x + arch.pictures[lyr.pic_idx].cols * arch.tile_w for lyr in local_layers)
    max_y = max(lyr.offset_y + arch.pictures[lyr.pic_idx].rows * arch.tile_h for lyr in local_layers)
    w = max_x - min_x
    h = max_y - min_y
    if w <= 0 or h <= 0:
        return None

    canvas = np.zeros((h, w, 4), dtype=np.uint8)
    for lyr in local_layers:
        arr = pcache.get(lyr.pic_idx)
        if arr is None:
            arr = decode_picture_rgba(arch, lyr.pic_idx, tile_cache=tcache)
            pcache[lyr.pic_idx] = arr
        dx = lyr.offset_x - min_x
        dy = lyr.offset_y - min_y
        ph, pw = arr.shape[:2]
        mask = arr[:, :, 3] >= 128
        sub = canvas[dy : dy + ph, dx : dx + pw]
        sub[mask] = arr[mask]

    return canvas, (min_x, min_y)


def rebuild_pictures_from_rgba(
    arch: SafArchive,
    picture_arrays: Sequence[np.ndarray],
    deduplicate_tiles: bool = True,
) -> SafArchive:
    """Replace all pictures in `arch` from RGBA arrays, encoding lossless RGB555 RLE tiles."""
    if len(picture_arrays) != len(arch.pictures):
        raise ValueError(f"Expected {len(arch.pictures)} pictures, got {len(picture_arrays)}")

    tw, th = arch.tile_w, arch.tile_h
    new_tiles: List[bytes] = []
    tile_dedup: Dict[bytes, int] = {}
    new_pictures: List[SafPicture] = []

    for idx, arr in enumerate(picture_arrays):
        if arr.ndim != 3 or arr.shape[2] != 4:
            raise ValueError(f"Picture {idx} must be (H, W, 4) RGBA, got {arr.shape}")
        h, w = arr.shape[:2]
        if w % tw != 0 or h % th != 0:
            raise ValueError(f"Picture {idx} size {w}x{h} is not a multiple of tile size {tw}x{th}")
        cols = w // tw
        rows = h // th
        tile_indices: List[int] = []
        for r in range(rows):
            y0 = r * th
            for c in range(cols):
                tile_rgba = arr[y0 : y0 + th, c * tw : (c + 1) * tw]
                rle = encode_tile_rle(tile_rgba)
                if deduplicate_tiles:
                    tidx = tile_dedup.get(rle)
                    if tidx is None:
                        tidx = len(new_tiles)
                        tile_dedup[rle] = tidx
                        new_tiles.append(rle)
                else:
                    tidx = len(new_tiles)
                    new_tiles.append(rle)
                tile_indices.append(tidx)
        new_pictures.append(SafPicture(cols=cols, rows=rows, tile_indices=tile_indices))

    return SafArchive(
        version=arch.version,
        header_size=arch.header_size,
        tile_w=arch.tile_w,
        tile_h=arch.tile_h,
        reserved0=arch.reserved0,
        reserved_tail=arch.reserved_tail,
        frames=list(arch.frames),
        pictures=new_pictures,
        tiles_rle=new_tiles,
        sounds=list(arch.sounds),
    )


def unpack_saf_to_dir(saf_path: Path, out_dir: Path, include_frames: bool = False) -> Dict:
    """Unpack a .SAF archive into RGBA8 PNGs + manifest.json (+ raw sounds if any)."""
    arch = parse_saf_bytes(saf_path.read_bytes())
    out_dir.mkdir(parents=True, exist_ok=True)
    tcache: Dict[int, np.ndarray] = {}
    pcache: Dict[int, np.ndarray] = {}

    pic_entries: List[Dict] = []
    for idx, pic in enumerate(arch.pictures):
        arr = decode_picture_rgba(arch, idx, tile_cache=tcache)
        pcache[idx] = arr
        fname = f"pic_{idx:03d}.png"
        Image.fromarray(arr, mode="RGBA").save(out_dir / fname)
        pic_entries.append(
            {
                "index": idx,
                "file": fname,
                "cols": pic.cols,
                "rows": pic.rows,
                "width": pic.cols * arch.tile_w,
                "height": pic.rows * arch.tile_h,
            }
        )

    if include_frames and arch.frames:
        frames_dir = out_dir / "frames"
        frames_dir.mkdir(parents=True, exist_ok=True)
        for fidx in range(len(arch.frames)):
            comp = composite_frame_rgba(arch, fidx, pic_cache=pcache, tile_cache=tcache)
            if comp is not None:
                arr, _ = comp
                Image.fromarray(arr, mode="RGBA").save(frames_dir / f"frame_{fidx:03d}.png")

    sound_entries: List[Dict] = []
    if arch.sounds:
        snd_dir = out_dir / "sounds"
        snd_dir.mkdir(parents=True, exist_ok=True)
        for sidx, snd in enumerate(arch.sounds):
            sfname = f"sounds/snd_{sidx:03d}.bin"
            (out_dir / sfname).write_bytes(snd.payload)
            sound_entries.append(
                {
                    "index": sidx,
                    "header_hex": snd.header_raw.hex(),
                    "file": sfname,
                    "size": len(snd.payload),
                }
            )

    manifest = {
        "format": "SAF\\x05",
        "source_file": saf_path.name,
        "version": arch.version,
        "header_size": arch.header_size,
        "tile_w": arch.tile_w,
        "tile_h": arch.tile_h,
        "reserved0": arch.reserved0,
        "reserved_tail_hex": arch.reserved_tail.hex(),
        "frames": [
            {
                "index": i,
                "header_hex": f.header_raw.hex(),
                "layers": [lyr.to_dict() for lyr in f.layers],
            }
            for i, f in enumerate(arch.frames)
        ],
        "pictures": pic_entries,
        "sounds": sound_entries,
    }
    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def pack_saf_from_dir(in_dir: Path, out_saf_path: Path, deduplicate_tiles: bool = True) -> Dict:
    """Pack an unpacked .SAF directory (manifest.json + pic_*.png) back into a .SAF file."""
    in_root = in_dir.resolve()

    def _safe_in_path(rel_name: str) -> Path:
        target = (in_root / rel_name).resolve()
        if not target.is_relative_to(in_root):
            raise ValueError(f"Unsafe manifest path escaping input directory: {rel_name!r}")
        return target

    manifest = json.loads((in_root / "manifest.json").read_text(encoding="utf-8"))
    frames = [
        SafFrame(
            header_raw=bytes.fromhex(f["header_hex"]),
            layers=[SafLayer.from_dict(lyr) for lyr in f["layers"]],
        )
        for f in manifest["frames"]
    ]
    sounds = [
        SafSound(
            header_raw=bytes.fromhex(s["header_hex"]),
            payload=_safe_in_path(s["file"]).read_bytes(),
        )
        for s in manifest.get("sounds", [])
    ]
    tw = int(manifest["tile_w"])
    th = int(manifest["tile_h"])
    dummy_pics = [SafPicture(cols=p["cols"], rows=p["rows"], tile_indices=[]) for p in manifest["pictures"]]
    base_arch = SafArchive(
        version=int(manifest["version"]),
        header_size=int(manifest["header_size"]),
        tile_w=tw,
        tile_h=th,
        reserved0=int(manifest["reserved0"]),
        reserved_tail=bytes.fromhex(manifest["reserved_tail_hex"]),
        frames=frames,
        pictures=dummy_pics,
        tiles_rle=[],
        sounds=sounds,
    )

    pic_arrays: List[np.ndarray] = []
    for i, p in enumerate(manifest["pictures"]):
        with Image.open(_safe_in_path(p["file"])) as raw_im:
            arr = np.array(raw_im.convert("RGBA"), dtype=np.uint8)
        exp_w, exp_h = int(p["cols"]) * tw, int(p["rows"]) * th
        if arr.shape[1] != exp_w or arr.shape[0] != exp_h:
            raise ValueError(f"Picture {i} ({p['file']}) size {arr.shape[1]}x{arr.shape[0]} != manifest {exp_w}x{exp_h}")
        pic_arrays.append(arr)

    rebuilt = rebuild_pictures_from_rgba(base_arch, pic_arrays, deduplicate_tiles=deduplicate_tiles)
    raw = pack_saf_bytes(rebuilt)
    out_saf_path.parent.mkdir(parents=True, exist_ok=True)
    out_saf_path.write_bytes(raw)
    return {
        "out_path": str(out_saf_path),
        "bytes": len(raw),
        "frame_count": len(rebuilt.frames),
        "picture_count": len(rebuilt.pictures),
        "tile_count": len(rebuilt.tiles_rle),
        "sound_count": len(rebuilt.sounds),
    }


def verify_saf_roundtrip_bytes(raw: bytes) -> Tuple[bool, str]:
    """Verify 100% lossless pixel, offset, metadata, and audio round-trip on a SAF\\x05 buffer."""
    arch1 = parse_saf_bytes(raw)
    tcache1: Dict[int, np.ndarray] = {}
    pics1 = [decode_picture_rgba(arch1, i, tile_cache=tcache1) for i in range(len(arch1.pictures))]

    rebuilt = rebuild_pictures_from_rgba(arch1, pics1, deduplicate_tiles=True)
    packed = pack_saf_bytes(rebuilt)
    arch2 = parse_saf_bytes(packed)

    if (arch1.version, arch1.header_size, arch1.tile_w, arch1.tile_h, arch1.reserved0, arch1.reserved_tail) != (
        arch2.version,
        arch2.header_size,
        arch2.tile_w,
        arch2.tile_h,
        arch2.reserved0,
        arch2.reserved_tail,
    ):
        return False, "Header metadata mismatch"

    if len(arch1.frames) != len(arch2.frames):
        return False, f"Frame count mismatch: {len(arch1.frames)} vs {len(arch2.frames)}"
    for i, (f1, f2) in enumerate(zip(arch1.frames, arch2.frames)):
        if f1.header_raw != f2.header_raw or f1.layers != f2.layers:
            return False, f"Frame {i} metadata/layer offset mismatch"

    if len(arch1.sounds) != len(arch2.sounds):
        return False, f"Sound count mismatch: {len(arch1.sounds)} vs {len(arch2.sounds)}"
    for i, (s1, s2) in enumerate(zip(arch1.sounds, arch2.sounds)):
        if s1.header_raw != s2.header_raw or s1.payload != s2.payload:
            return False, f"Sound {i} payload mismatch"

    if len(arch1.pictures) != len(arch2.pictures):
        return False, f"Picture count mismatch: {len(arch1.pictures)} vs {len(arch2.pictures)}"
    tcache2: Dict[int, np.ndarray] = {}
    for i, p1 in enumerate(pics1):
        if (arch1.pictures[i].cols, arch1.pictures[i].rows) != (arch2.pictures[i].cols, arch2.pictures[i].rows):
            return False, f"Picture {i} grid dim mismatch"
        p2 = decode_picture_rgba(arch2, i, tile_cache=tcache2)
        if not np.array_equal(p1, p2):
            diff = int(np.count_nonzero(np.any(p1 != p2, axis=-1)))
            return False, f"Picture {i} pixel mismatch ({diff} pixels differ)"

    return True, f"OK ({len(arch1.frames)}f/{len(arch1.pictures)}p/{len(arch1.tiles_rle)}->{len(arch2.tiles_rle)}t/{len(arch1.sounds)}s)"


def discover_saf_files(game_dir: Path, subdirs: Optional[Sequence[str]] = None) -> List[Path]:
    """Discover all original .SAF files in `game_dir`, excluding runtime overlay folders (en/, pt-br/, es/)."""
    allowed = {s.lower() for s in subdirs} if subdirs else None
    found: List[Path] = []
    for p in sorted(game_dir.rglob("*.[sS][aA][fF]")):
        top = p.relative_to(game_dir).parts[0].lower()
        if top in {"en", "pt-br", "es"}:
            continue
        if allowed is not None and top not in allowed:
            continue
        found.append(p)
    return found
