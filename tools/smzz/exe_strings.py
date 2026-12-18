"""Verified Sm_win2.exe .data string catalog for zero-disk-edit runtime injection.

Every virtual address, xref type, and pointer-table slot below was verified
against work/smzz/game/Sm_win2.exe (PE32 x86, ImageBase=0x00400000,
.data VA 0x0045E000..0x0046C000 -> file offset = VA - 0x00400000).

Design for Fase 3B:
  ddraw.dll patches .data pointer-table slots and .text `push imm32` operands in RAM
  at startup (transactional verify-before-patch), keeping Sm_win2.exe on disk 100%
  unmodified so Phase 2B's verify_smzz_win2_patches never breaks.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, asdict
from pathlib import Path
from typing import Dict, List, Tuple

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


# Complete catalog of user-facing Big5 strings in Sm_win2.exe (47 unique entries)
USER_FACING_EXE_STRINGS: Tuple[ExeStringEntry, ...] = (
    # Window title
    ExeStringEntry("exe_win_title", 0x0046A654, "window_title", "神魔至尊傳 V1.0", (), (0x0046A650,), 240, "Win32 window caption via UTF-16 hook"),
    # Title screen menu (4 slots @ 0x0046A49C..0x0046A4A8; shares 前歷再續 with camp/pause)
    ExeStringEntry("exe_title_new", 0x0046A4F4, "title_menu", "新章初始", (), (0x0046A49C,), 72, "Title menu: New Game"),
    ExeStringEntry("exe_title_load", 0x0045E318, "title_menu", "前歷再續", (), (0x0045E304, 0x00469D28, 0x0046A4A0), 72, "Shared Title/Camp/Pause: Load Game"),
    ExeStringEntry("exe_title_replay", 0x0046A4E8, "title_menu", "戰陣重現", (), (0x0046A4A4,), 72, "Title menu: Battle Replay / Continue"),
    ExeStringEntry("exe_title_exit", 0x0046A4DC, "title_menu", "回返太虛", (), (0x0046A4A8,), 72, "Title menu: Quit to Desktop"),
    # Camp menu (7 slots @ 0x0045E2F0..0x0045E308)
    ExeStringEntry("exe_camp_bag", 0x0045E354, "camp_menu", "囊內乾坤", (), (0x0045E2F0,), 72, "Camp menu: Inventory / Pack"),
    ExeStringEntry("exe_camp_forge", 0x0045E348, "camp_menu", "諸物煉化", (), (0x0045E2F4,), 72, "Camp menu: Alchemy / Forging"),
    ExeStringEntry("exe_camp_status", 0x0045E33C, "camp_menu", "體態觀覽", (), (0x0045E2F8,), 72, "Camp menu: Party Status"),
    ExeStringEntry("exe_camp_souls", 0x0045E330, "camp_menu", "五魂化蘊", (), (0x0045E2FC,), 72, "Camp menu: Five Souls Allocation"),
    ExeStringEntry("exe_camp_save", 0x0045E324, "camp_menu", "今況記入", (), (0x0045E300, 0x00469D2C), 72, "Shared Camp/Pause: Save Game"),
    ExeStringEntry("exe_camp_depart", 0x0045E30C, "camp_menu", "空明流轉", (), (0x0045E308,), 72, "Camp menu: Depart / Advance"),
    # Confirmation prompts
    ExeStringEntry("exe_prompt_depart", 0x0045E460, "dialog_prompt", "確定要準備出發了嗎？", (0x00404A43,), (), 184, "Camp departure confirm"),
    ExeStringEntry("exe_prompt_title", 0x0045E478, "dialog_prompt", "是否返回到標頭畫面？", (0x00404A23,), (), 184, "Return to title screen confirm"),
    ExeStringEntry("exe_prompt_forge", 0x00468484, "dialog_prompt", "是否要煉化成此物品？", (0x00414669,), (), 184, "Alchemy forge confirm"),
    ExeStringEntry("exe_prompt_sell", 0x00468A20, "dialog_prompt", "是否要賣出此物品？", (0x0041F8A4,), (), 184, "Shop sell confirm"),
    ExeStringEntry("exe_prompt_drop", 0x00468A34, "dialog_prompt", "是否要丟棄此物品？", (0x0041F84D,), (), 184, "Drop item confirm"),
    ExeStringEntry("exe_prompt_buy", 0x00468A48, "dialog_prompt", "是否要買入此物品？", (0x0041FC29,), (), 184, "Shop buy confirm"),
    ExeStringEntry("exe_prompt_souls", 0x00469EC8, "dialog_prompt", "要結束魂力調整嗎？", (0x00441131,), (), 184, "Finish Five Souls allocation confirm"),
    # Alchemy / Inventory UI labels
    ExeStringEntry("exe_ui_pack", 0x00468458, "forge_ui", "行囊", (0x00413B0C, 0x004140F4, 0x0041D17D), (), 48, "Bag / Pack header"),
    ExeStringEntry("exe_ui_select_item", 0x00468460, "forge_ui", "選擇物品", (0x0041381E,), (), 48, "Forge: Select Item (0x00413897 uses unsigned shr on 48 - strlen*6 -> <= 8 ASCII chars)"),
    ExeStringEntry("exe_ui_preview", 0x0046846C, "forge_ui", "結果預測", (0x00413E02,), (), 48, "Forge: Result Preview (0x00413E6A uses unsigned shr on 48 - strlen*6 -> <= 8 ASCII chars)"),
    ExeStringEntry("exe_ui_forge_into", 0x00468478, "forge_ui", "煉化成%s", (0x00414772,), (), 120, "Forge result format (%s = item name)"),
    # Item action sub-menus (12 ptr slots @ 0x004688D4..0x00468900)
    ExeStringEntry("exe_act_give", 0x00468924, "item_action", "給予", (), (0x004688D4, 0x004688E0), 36, "Item menu: Give"),
    ExeStringEntry("exe_act_equip", 0x0046891C, "item_action", "裝備", (), (0x004688D8, 0x004688F0), 36, "Item menu: Equip"),
    ExeStringEntry("exe_act_unequip", 0x0046890C, "item_action", "卸下", (), (0x004688E4, 0x004688FC), 36, "Item menu: Unequip"),
    ExeStringEntry("exe_act_drop", 0x00468914, "item_action", "丟棄", (), (0x004688DC, 0x004688E8, 0x004688F4, 0x00468900), 36, "Item menu: Drop"),
    ExeStringEntry("exe_act_sell", 0x00468904, "item_action", "賣出", (), (0x004688EC, 0x004688F8), 36, "Item menu: Sell"),
    # Shop titles (3 ptr slots @ 0x0046898C..0x00468994)
    ExeStringEntry("exe_shop_weapon", 0x004689A8, "shop_menu", "武器店", (), (0x0046898C,), 60, "Weapon Shop"),
    ExeStringEntry("exe_shop_sundry", 0x004689A0, "shop_menu", "雜物店", (), (0x00468990,), 60, "General Store"),
    ExeStringEntry("exe_shop_herb", 0x00468998, "shop_menu", "藥店", (), (0x00468994,), 60, "Apothecary / Herb Shop"),
    # Mission briefing headers (CMisBri)
    ExeStringEntry("exe_brief_win", 0x0046977C, "briefing_ui", "勝利條件", (0x0042FB75,), (), 144, "CMisBri Victory Conditions header"),
    ExeStringEntry("exe_brief_lose", 0x00469770, "briefing_ui", "失敗條件", (0x0042FCBD,), (), 144, "CMisBri Defeat Conditions header"),
    # Battle status-cured announcements (13 ptr slots @ 0x004699AC..0x004699DC)
    ExeStringEntry("exe_stat_atk_up_end", 0x00469AE4, "battle_status", "攻擊提昇的狀態解除了.", (), (0x004699AC,), 184, "ATK Up wore off"),
    ExeStringEntry("exe_stat_def_up_end", 0x00469ACC, "battle_status", "護禦提昇的狀態解除了.", (), (0x004699B0,), 184, "DEF Up wore off"),
    ExeStringEntry("exe_stat_skl_up_end", 0x00469AB4, "battle_status", "技法提昇的狀態解除了.", (), (0x004699B4,), 184, "Skill Up wore off"),
    ExeStringEntry("exe_stat_agi_up_end", 0x00469A9C, "battle_status", "速敏提昇的狀態解除了.", (), (0x004699B8,), 184, "Agility Up wore off"),
    ExeStringEntry("exe_stat_phys_ward_end", 0x00469A84, "battle_status", "對技全禦的狀態解除了.", (), (0x004699BC,), 184, "Physical Immunity wore off"),
    ExeStringEntry("exe_stat_mag_ward_end", 0x00469A6C, "battle_status", "對術全禦的狀態解除了.", (), (0x004699C0,), 184, "Spell Immunity wore off"),
    ExeStringEntry("exe_stat_berserk_end", 0x00469A58, "battle_status", "狂暴的狀態解除了.", (), (0x004699C4,), 184, "Berserk wore off"),
    ExeStringEntry("exe_stat_paralyze_end", 0x00469A44, "battle_status", "麻痺的狀態解除了.", (), (0x004699C8,), 184, "Paralysis wore off"),
    ExeStringEntry("exe_stat_bind_end", 0x00469A30, "battle_status", "地縛的狀態解除了.", (), (0x004699CC,), 184, "Bind / Root wore off"),
    ExeStringEntry("exe_stat_seal_end", 0x00469A1C, "battle_status", "封咒的狀態解除了.", (), (0x004699D0,), 184, "Spell Seal wore off"),
    ExeStringEntry("exe_stat_illusion_end", 0x00469A08, "battle_status", "幻影的狀態解除了.", (), (0x004699D4,), 184, "Illusion wore off"),
    ExeStringEntry("exe_stat_poison_end", 0x004699F4, "battle_status", "中毒的狀態解除了.", (), (0x004699D8,), 184, "Poison wore off"),
    ExeStringEntry("exe_stat_freeze_end", 0x004699E0, "battle_status", "冰結的狀態解除了.", (), (0x004699DC,), 184, "Freeze wore off"),
    # Post-game completion serial / 1999 Taiwan prize notice (shown on clear)
    ExeStringEntry(
        "exe_postgame_congrats",
        0x0045E878,
        "postgame_contest",
        "恭喜您！您已通過了「天地劫」中最\n艱難的考驗，請立刻將下面序號抄下\n，連同回函卡上的截角印花，和五百\n字的過關心得，一起寄到本公司參加\n贈獎活動，前五十名將獲贈絕對限量\n的「天地劫」特殊贈品！",
        (0x00408EE8,),
        (),
        297,
        "1999 clear-game mail-in contest congratulations message",
    ),
    ExeStringEntry(
        "exe_postgame_serial",
        0x0045E7E4,
        "postgame_contest",
        "為了本活動的公正性，若發現有兩封\n，應募來函中的序號相同，這兩封應\n募來函都將失去資格，因此請不要把\n您辛苦得到的序號告訴別人！\n序號：\n%X-%X-%X-%X-%X",
        (0x00408F29,),
        (),
        297,
        "1999 clear-game contest serial format (%X-%X-%X-%X-%X)",
    ),
)

# Excluded non-user-facing / No-CD-bypassed / internal-log Big5 strings (for audit completeness)
EXCLUDED_EXE_STRINGS: Tuple[Tuple[int, str, str], ...] = (
    (0x0045E0A0, "registry", r"SOFTWARE\漢堂資訊\天地劫\1.00.000"),
    (0x004682EC, "nocd_bypassed", "程式無法順利存取－天地劫（貳）光碟片"),
    (0x00468328, "nocd_bypassed", "請特別注意!!!\n在本遊戲進行中,請勿取出光碟片,\n以免導致本程式,不正常運作發生."),
    (0x00468380, "nocd_bypassed", "請放入天地劫（貳）光碟片至光碟機 %s 中"),
    (0x004683A8, "nocd_bypassed", "程式無法找到任何光碟機"),
    (0x0045E1D8, "debug_hud", "平均更新率 : %d"),
    (0x0045E040, "internal_log", "無法註冊物件( %s )"),
    (0x0045E0C4, "internal_log", "無法起始Miles Sound System"),
    (0x0045E0E0, "internal_log", "無法起始DirectSound"),
    (0x0045E0FC, "internal_log", "無法起始DirectDraw"),
    (0x0045E120, "internal_log", "無法起始化物件( %s )"),
    (0x0045E138, "internal_log", "無法建立新物件( %s )"),
    (0x0045E1A4, "internal_log", "無法建立執行日誌"),
    (0x0045E250, "internal_log", "無法建立Bink buffer"),
    (0x0045E264, "internal_log", "無法開啟Bink檔案( %s )"),
    (0x0045E2B4, "internal_log", "無法註冊輸入處理器( %s )"),
    (0x0045E37C, "internal_log", "無法讀取檔案( %s )"),
    (0x0045E390, "internal_log", "無法開啟檔案( %s )"),
    (0x0045E77C, "internal_log", "無法配置記憶體"),
    (0x00468588, "internal_log", "重點人物初始檔中的人物數目，超出系統的上限值了"),
    (0x00468610, "internal_log", "無法寫入檔案( %s )"),
    (0x004686A0, "internal_log", "無法建立檔案( %s )"),
    (0x00469DE0, "internal_log", "雜類錯誤( %s )"),
    (0x0046A15C, "internal_log", "無法建立與地圖間的連結關係( %s )"),
    (0x0046A220, "internal_log", "本關卡的主地圖層與主資料層的大小不符合( %s )"),
    (0x0046A294, "internal_log", "本關卡的主資料層不存在( %s )"),
    (0x0046A2B4, "internal_log", "本關卡的主地圖層不存在( %s )"),
    (0x0046A670, "internal_log", "程式安裝不完全，請將程式移除後，再重新安裝一次"),
    (0x0046A6A0, "internal_log", "無法啟動遊戲系統"),
)


def verify_and_extract_exe_strings(exe_path: Path) -> List[Dict]:
    """Verify every cataloged VA, data pointer slot, and text imm32 xref in Sm_win2.exe."""
    data = Path(exe_path).read_bytes()
    if data[:2] != b"MZ":
        raise ValueError(f"{exe_path}: not a PE executable")

    records: List[Dict] = []
    for entry in USER_FACING_EXE_STRINGS:
        raw_off = entry.va - IMAGE_BASE
        if not (0 <= raw_off < len(data)):
            raise ValueError(f"{entry.entry_id}: VA 0x{entry.va:08X} out of file bounds")
        end = data.find(b"\x00", raw_off)
        if end == -1:
            raise ValueError(f"{entry.entry_id}: missing NUL terminator at 0x{entry.va:08X}")
        actual = data[raw_off:end].decode("cp950")
        if actual != entry.original_zh:
            raise ValueError(
                f"{entry.entry_id} @ 0x{entry.va:08X}: mismatch {actual!r} != {entry.original_zh!r}"
            )
        # Verify every .data pointer slot holds entry.va
        for slot_va in entry.data_ptr_slots:
            slot_off = slot_va - IMAGE_BASE
            if not (0 <= slot_off <= len(data) - 4):
                raise ValueError(f"{entry.entry_id}: .data slot 0x{slot_va:08X} out of file bounds")
            slot_val = struct.unpack_from("<I", data, slot_off)[0]
            if slot_val != entry.va:
                raise ValueError(
                    f"{entry.entry_id}: .data slot 0x{slot_va:08X} holds 0x{slot_val:08X}, expected 0x{entry.va:08X}"
                )
        # Verify every .text xref instruction is a real string load (push imm32 or strcpy mov edi, imm32)
        va_le = struct.pack("<I", entry.va)
        for insn_va in entry.text_xrefs:
            insn_off = insn_va - IMAGE_BASE
            if not (0 <= insn_off <= len(data) - 6):
                raise ValueError(f"{entry.entry_id}: .text xref 0x{insn_va:08X} out of file bounds")
            window = data[insn_off : insn_off + 10]
            op = window[0]
            if op not in (0x68, 0xBF) or window[1:5] != va_le or (op == 0xBF and window[5] == 0x2B):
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
