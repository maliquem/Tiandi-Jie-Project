"""Verified RPG.exe .data/.rdata Big5 string catalog for zero-disk-edit runtime injection.

Every virtual address and .text `push imm32` / `mov edi, imm32` xref below was verified
against work/ychjl/game/exe/RPG.exe (PE32 x86, ImageBase=0x00400000, CRC32=0x96F835A0).
"""

from __future__ import annotations

import struct
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple

IMAGE_BASE = 0x00400000


@dataclass(frozen=True)
class ExeStringEntry:
    entry_id: str
    va: int
    category: str
    original_zh: str
    text_xrefs: Tuple[int, ...]
    data_ptr_slots: Tuple[int, ...]
    max_width_px: int
    notes: str = ""


USER_FACING_EXE_STRINGS: Tuple[ExeStringEntry, ...] = (
    # Window title & fatal prompt
    ExeStringEntry(
        "exe_win_title",
        0x00468118,
        "window_title",
        " 幽  城  幻  劍   錄 ",
        (0x0040183F,),
        (),
        480,
        "Win32 window caption via UTF-16 hook",
    ),
    ExeStringEntry(
        "exe_winmain_caption",
        0x004680D0,
        "error_prompt",
        "由WinMain攔截",
        (0x00401768,),
        (),
        320,
        "WinMain fatal error dialog title",
    ),
    ExeStringEntry(
        "exe_winmain_body",
        0x004680E0,
        "error_prompt",
        "發生問題 \n%s\n\n請按..\nYES 繼續。\nNO 結束程式。",
        (0x00401750,),
        (),
        480,
        "WinMain fatal error prompt (%s = message)",
    ),
    # Level-up stat gains
    ExeStringEntry(
        "exe_lvl_str",
        0x00469458,
        "levelup_ui",
        "膂力 %d > %d",
        (0x004131AE,),
        (),
        220,
        "Level-up stat gain: Strength (%d > %d)",
    ),
    ExeStringEntry(
        "exe_lvl_spr",
        0x00469448,
        "levelup_ui",
        "靈力 %d > %d",
        (0x004131EF,),
        (),
        220,
        "Level-up stat gain: Spirit (%d > %d)",
    ),
    ExeStringEntry(
        "exe_lvl_con",
        0x00469438,
        "levelup_ui",
        "體魄 %d > %d",
        (0x00413231,),
        (),
        220,
        "Level-up stat gain: Physique (%d > %d)",
    ),
    ExeStringEntry(
        "exe_lvl_agi",
        0x00469428,
        "levelup_ui",
        "迅捷 %d > %d",
        (0x00413273,),
        (),
        220,
        "Level-up stat gain: Agility (%d > %d)",
    ),
    ExeStringEntry(
        "exe_lvl_luc",
        0x00469418,
        "levelup_ui",
        "機運 %d > %d",
        (0x004132BE,),
        (),
        220,
        "Level-up stat gain: Luck (%d > %d)",
    ),
    ExeStringEntry(
        "exe_lvl_learn",
        0x0046940C,
        "levelup_ui",
        "習得 %s ",
        (0x0041332A,),
        (),
        240,
        "Level-up learned skill format (%s = skill name)",
    ),
    # Inn / location label
    ExeStringEntry(
        "exe_inn_room",
        0x0046B368,
        "location_ui",
        "客棧房間",
        (0x00439A91,),
        (),
        180,
        "Inn room prompt/location label",
    ),
    # Battle result banner & rewards
    ExeStringEntry(
        "exe_battle_victory",
        0x0046C56C,
        "battle_result",
        "      交  戰  全  勝       ",
        (0x004437ED,),
        (),
        360,
        "Battle result banner: Total Victory",
    ),
    ExeStringEntry(
        "exe_battle_exp",
        0x0046C558,
        "battle_result",
        "獲得經驗值#c%x %d",
        (0x00443809,),
        (),
        300,
        "Battle reward: EXP (#c%x %d)",
    ),
    ExeStringEntry(
        "exe_battle_silver",
        0x0046C540,
        "battle_result",
        "獲得金錢#c%x %d#c%x 兩",
        (0x004439BE,),
        (),
        320,
        "Battle reward: Silver (#c%x %d#c%x)",
    ),
    ExeStringEntry(
        "exe_battle_item",
        0x0046C530,
        "battle_result",
        "獲得物品  %s",
        (0x00443A6F,),
        (),
        300,
        "Battle reward: Item obtained (%s)",
    ),
    ExeStringEntry(
        "exe_battle_defeat",
        0x0046C514,
        "battle_result",
        "      敗  陣  之  戰      ",
        (0x00443ADB,),
        (),
        360,
        "Battle result banner: Defeat",
    ),
    ExeStringEntry(
        "exe_battle_escape",
        0x0046C4F8,
        "battle_result",
        "      全  隊  脫  逃      ",
        (0x00443AF2,),
        (),
        360,
        "Battle result banner: Party Escaped",
    ),
    ExeStringEntry(
        "exe_battle_ceasefire",
        0x0046C4DC,
        "battle_result",
        "      因  事  停  戰      ",
        (0x00443B09,),
        (),
        360,
        "Battle result banner: Battle Suspended",
    ),
    # Save / Load / OOM alerts
    ExeStringEntry(
        "exe_save_err",
        0x0046CCE4,
        "system_alert",
        "SAVE檔  儲存錯誤",
        (0x0044A840,),
        (),
        280,
        "Save file write error",
    ),
    ExeStringEntry(
        "exe_load_err",
        0x0046CCF8,
        "system_alert",
        "SAVE檔  載入錯誤",
        (0x0044A80D,),
        (),
        280,
        "Save file read error",
    ),
    ExeStringEntry(
        "exe_oom_alert",
        0x0046CE34,
        "system_alert",
        "記憶體配置錯誤,建議您立即存檔,並結束本程式",
        (0x0044AE62,),
        (),
        520,
        "Memory allocation warning",
    ),
)

EXCLUDED_EXE_STRINGS: Tuple[Tuple[int, str, str], ...] = (
    (0x00468264, "internal_log", "Music.DAT 不存在 !!"),
    (0x00468298, "internal_log", "SYS.Dat 不存在 !!"),
    (0x0046839C, "nocd_bypassed", " 找不到光碟機 !!"),
    (0x00468704, "internal_log", "主顯示驅動程式-NULL(DEFAULT)"),
    (0x00468724, "internal_log", "尚未支援65536以外色彩模式。\n請修改函式 void C_DDW_PRO::DDWdraw()。"),
    (0x004697A8, "debug_token", "三商巧福"),
    (0x0046BC90, "editor_table", "人物"),
    (0x0046BCA4, "editor_table", "物品"),
    (0x0046BCB8, "editor_table", "特技"),
    (0x0046BCCC, "editor_table", "群組"),
    (0x0046BCE0, "editor_table", "未用"),
    (0x0046CD6C, "debug_hud", "戰鬥關閉  F9"),
    (0x0046CE10, "internal_log", "無法寫入影像檔"),
    (0x0046CE20, "internal_log", "無法建立影像檔"),
)


def _va_to_file_offset(data: bytes, va: int) -> Optional[int]:
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 24 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return None
    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    image_base = struct.unpack_from("<I", data, pe_off + 24 + 28)[0]
    rva = va - image_base
    sec_off = pe_off + 24 + opt_size
    for i in range(num_sec):
        so = sec_off + i * 40
        vsize, s_rva, rsize, roff = struct.unpack_from("<IIII", data, so + 8)
        span = max(vsize, rsize)
        if s_rva <= rva < s_rva + span:
            off = rva - s_rva + roff
            return off if off < len(data) else None
    return None


def verify_and_extract_exe_strings(exe_path: Path) -> List[Dict]:
    """Verify every cataloged VA, data pointer slot, and text imm32 xref in RPG.exe."""
    data = Path(exe_path).read_bytes()
    if data[:2] != b"MZ":
        raise ValueError(f"{exe_path}: not a PE executable")

    records: List[Dict] = []
    for entry in USER_FACING_EXE_STRINGS:
        raw_off = _va_to_file_offset(data, entry.va)
        if raw_off is None:
            raise ValueError(f"{entry.entry_id}: VA 0x{entry.va:08X} out of PE section bounds")
        end = data.find(b"\x00", raw_off)
        if end == -1:
            raise ValueError(f"{entry.entry_id}: missing NUL terminator at 0x{entry.va:08X}")
        actual = data[raw_off:end].decode("cp950")
        if actual != entry.original_zh:
            raise ValueError(
                f"{entry.entry_id} @ 0x{entry.va:08X}: mismatch {actual!r} != {entry.original_zh!r}"
            )

        for slot_va in entry.data_ptr_slots:
            slot_off = _va_to_file_offset(data, slot_va)
            if slot_off is None or slot_off > len(data) - 4:
                raise ValueError(f"{entry.entry_id}: .data slot 0x{slot_va:08X} out of bounds")
            slot_val = struct.unpack_from("<I", data, slot_off)[0]
            if slot_val != entry.va:
                raise ValueError(
                    f"{entry.entry_id}: .data slot 0x{slot_va:08X} holds 0x{slot_val:08X}, expected 0x{entry.va:08X}"
                )

        va_le = struct.pack("<I", entry.va)
        for insn_va in entry.text_xrefs:
            insn_off = _va_to_file_offset(data, insn_va)
            if insn_off is None or insn_off > len(data) - 8:
                raise ValueError(f"{entry.entry_id}: .text xref 0x{insn_va:08X} out of bounds")
            window = data[insn_off : insn_off + 8]
            op = window[0]
            is_push_mov = op in (0x68, 0xBF, 0xBE) and window[1:5] == va_le
            is_mov_esp = op == 0xC7 and window[1] == 0x44 and window[2] == 0x24 and window[4:8] == va_le
            if not (is_push_mov or is_mov_esp):
                raise ValueError(
                    f"{entry.entry_id}: .text xref 0x{insn_va:08X} is not a safe string load of 0x{entry.va:08X}"
                )

        rec = asdict(entry)
        rec["va_hex"] = f"0x{entry.va:08X}"
        rec["byte_len_zh"] = len(data[raw_off:end])
        rec["text_xrefs_hex"] = [f"0x{x:08X}" for x in entry.text_xrefs]
        rec["data_ptr_slots_hex"] = [f"0x{x:08X}" for x in entry.data_ptr_slots]
        records.append(rec)

    return records
