"""Empirical reverse-engineering auditor for all hsj (v1.06E) runtime formats.

Audits extracted assets in `work/hsj/game/Multimedia/` and cross-references the
decrypted sister engine `work/ychjl/game/exe/RPG.exe` (462,848 B, ImageBase 0x00400000)
using pure Python stdlib (zero StarForce binary execution).
"""

from __future__ import annotations

import argparse
import json
import struct
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from tools.hsj.dat_codec import parse_dat_bytes
from tools.hsj.enc_codec import decode_enc_bytes

MPMP_SCI_RECORD_SIZE = 1139
NP_SCI_RECORD_SIZE = 551
DDDES_SCI_SIZE = 70
SOUND_LIST_SCI_RECORD_SIZE = 51
FILENPC_PAT_SIZE = 65536
FILENPC_PAT_STRIDE = 256
TSF_MIN_SIZE = 0xE200
TSF_PARTY_OFFSET = 0xBC00
TSF_PARTY_SLOTS = 9
TSF_PARTY_RECORD_SIZE = 848
TSF_MAP_PATH_OFFSET = 0xE0B1

# Semantic catalog cross-referenced against ychjl RPG.exe (.EVE AST factory @ 0x40b3ca,
# vtables @ 0x4602b0..0x4606c4, execute methods @ 0x40bfe0..0x40f680) + hsj empirical traces.
EVE_OPCODE_SEMANTICS: Dict[int, str] = {
    0x00: "nop_or_end_block",
    0x01: "wait_frames",
    0x02: "set_flag_or_var",
    0x03: "inc_dec_var",
    0x04: "branch_or_jump_group",
    0x05: "show_dialogue(speaker_id,expr,side,msg_line,mode)",
    0x0B: "load_npc(name_20B,...)",
    0x0C: "set_npc_target_or_anim(name_20B,...)",
    0x0D: "npc_sync_wait",
    0x11: "set_npc_speed(name_20B,...)",
    0x12: "set_npc_state(name_20B,...)",
    0x13: "set_npc_pos_dir(name_20B,x,y,dir)",
    0x14: "npc_move_step(name_20B,...)",
    0x15: "npc_face_target(name_20B,...)",
    0x16: "spawn_npc_at(name_20B,x,y,dir,anim,vis)",
    0x17: "hsj_spawn_npc_ex(name_20B,x,y,dir,mode)",
    0x19: "move_npc_path(name_20B,...)",
    0x1A: "set_npc_trigger(name_20B,...)",
    0x1B: "remove_npc(name_20B)",
    0x1C: "party_follow_or_camera_lock",
    0x1D: "wait_npc_move",
    0x1E: "set_npc_hidden(name_20B,...)",
    0x1F: "set_npc_visibility_ex(name_20B,...)",
    0x35: "scene_init_begin",
    0x36: "open_shop(shop_id)",
    0x37: "start_battle(encounter_id,mode,lose_pc)",
    0x39: "camera_shake_or_scroll",
    0x3A: "change_map(map_name_20B,x,y,dir)",
    0x3D: "screen_fade_mode(mode)",
    0x3E: "end_cutscene_or_return",
    0x47: "if_var_eq_jmp",
    0x48: "if_flag_eq_jmp",
    0x49: "if_item_eq_jmp",
    0x4A: "if_flag_range_jmp",
    0x4B: "if_item_ge_jmp",
    0x4C: "if_var_cmp_jmp",
    0x4D: "label_or_group_marker(id)",
    0x51: "input_lock(flag)",
    0x53: "fade_out(speed)",
    0x54: "fade_in(speed)",
    0x55: "sleep_ticks(ticks)",
    0x56: "screen_tint_or_flash",
    0x57: "clear_screen_effect",
    0x58: "camera_pan_to(x,y,speed,...)",
    0x5A: "fade_out_ex",
    0x5B: "fade_in_ex",
    0x5D: "set_weather_or_overlay",
    0x5E: "set_layer_mode",
    0x65: "camera_set_pos(x,y,mode)",
    0x66: "camera_focus_party",
    0x67: "camera_follow_mode",
    0x68: "camera_focus_npc(npc_idx)",
    0x79: "add_party_member(char_id)",
    0x7A: "remove_party_member(char_id)",
    0x7B: "party_member_check",
    0x7C: "modify_party_stat_a",
    0x7D: "modify_party_stat_b",
    0x7E: "add_item(item_id,count)",
    0x7F: "remove_item(item_id,count)",
    0x80: "learn_magic(tech_id)",
    0x81: "forget_or_equip_magic(tech_id)",
    0x85: "heal_full_party(mode)",
    0x87: "add_item_ex",
    0x89: "hsj_party_or_soul_op",
    0x8C: "battle_or_ending_hook",
    0x8D: "if_party_or_flag_jmp",
    0x8E: "play_bgm_or_sfx(track_id,loop,vol)",
    0x8F: "spawn_effect_at_npc(name_20B,...)",
    0x90: "camera_move_up",
    0x91: "camera_move_down",
    0x92: "camera_move_left",
    0x93: "camera_move_right",
    0x94: "show_choice_or_prompt",
    0x95: "set_quest_prompt(prompt_id)",
    0x96: "add_money(amount)",
    0x97: "open_alchemy_or_prompt",
    0x98: "play_bink_movie(mov_id,flag)",
    0x99: "set_story_chapter_or_title",
    0x9A: "open_shop(shop_id)",
    0xA0: "hsj_set_event_timer_or_flag",
    0xA2: "hsj_cond_flag_a2",
    0xA3: "hsj_cond_flag_a3",
    0xA4: "hsj_cond_flag_a4",
    0xA6: "hsj_cond_flag_a6",
}

PUBLIC_TABLE_SPECS: Dict[str, Dict[str, Any]] = {
    "ail2": {"stride": 926, "expected_records": 1120, "has_pair": True, "kind": "items"},
    "api": {"stride": 848, "expected_records": 1502, "has_pair": True, "kind": "characters"},
    "firttech": {"stride": 560, "expected_records": 1821, "has_pair": True, "kind": "skills"},
    "magiccon": {"stride": 64, "expected_records": 500, "has_pair": True, "kind": "skill_conditions"},
    "battlegb": {"stride": 94, "expected_records": 66, "has_pair": True, "kind": "battle_backdrops"},
    "enemy_ai": {"stride": 56, "expected_records": 283, "has_pair": True, "kind": "enemy_ai"},
    "layoutgr": {"stride": 508, "expected_records": 257, "has_pair": True, "kind": "enemy_groups"},
    "layoutg": {"stride": 508, "expected_records": 41, "has_pair": True, "kind": "enemy_groups_alt"},
    "layoutteam": {"stride": 508, "expected_records": 450, "has_pair": True, "kind": "enemy_teams"},
    "levelup": {"stride": 4, "expected_records": 100, "has_pair": False, "kind": "xp_curve_u32"},
    "magictb": {"stride": 36, "expected_records": 68, "has_pair": False, "kind": "spell_learning_table"},
    "miscinfo": {"stride": 1054, "expected_records": 1, "has_pair": True, "kind": "misc_engine_config"},
    "refinek": {"stride": 68, "expected_records": 17, "has_pair": True, "kind": "alchemy_matrix_17x17"},
    "refinet": {"stride": 12, "expected_records": 67, "has_pair": False, "kind": "alchemy_recipes"},
    "shopitem": {"stride": 648, "expected_records": 57, "has_pair": True, "kind": "shop_inventories"},
    "layout": {"stride": 64, "expected_records": 1, "has_pair": False, "kind": "enc_only_formation_matrix"},
    "layoutgr2": {"stride": 508, "expected_records": 250, "has_pair": False, "kind": "enc_only_enemy_groups_v2"},
    "test_g": {"stride": 508, "expected_records": 41, "has_pair": False, "kind": "enc_only_test_layout"},
    "備份layoutteam": {"stride": 508, "expected_records": 334, "has_pair": False, "kind": "enc_only_team_backup"},
}


@dataclass
class EveInstruction:
    group_index: int
    index: int
    offset: int
    size: int
    opcode: int
    payload: bytes


@dataclass
class EveScript:
    num_groups: int
    first_group_offset: int
    groups: List[List[EveInstruction]] = field(default_factory=list)


def parse_eve_bytes(data: bytes) -> EveScript:
    """Parse an hsj `.EVE` script using the true offset-table layout (no 4-byte flags prefix)."""
    if len(data) < 8:
        raise ValueError(f".EVE buffer too small ({len(data)} B)")
    num_groups, first_off = struct.unpack_from("<II", data, 0)
    expected_first = 8 + num_groups * 16
    if first_off != expected_first or first_off > len(data):
        raise ValueError(f".EVE header mismatch: first_off={first_off}, expected={expected_first}")

    groups: List[List[EveInstruction]] = []
    for g_idx in range(num_groups):
        g_off, insn_cnt, _res, g_size = struct.unpack_from("<4I", data, 8 + g_idx * 16)
        if insn_cnt == 0:
            groups.append([])
            continue
        g_end = g_off + g_size
        table_end = g_off + insn_cnt * 4
        if g_off < first_off or g_end > len(data) or table_end > g_end:
            raise ValueError(f".EVE group {g_idx} invalid bounds ({g_off}..{g_end})")
        offs = struct.unpack_from(f"<{insn_cnt}I", data, g_off)
        if offs[0] != table_end:
            raise ValueError(f".EVE group {g_idx} offs[0]={offs[0]} != table_end={table_end}")
        insns: List[EveInstruction] = []
        for i in range(insn_cnt):
            s = offs[i]
            e = offs[i + 1] if i + 1 < insn_cnt else g_end
            if s < table_end or e < s or e > g_end:
                raise ValueError(f".EVE group {g_idx} insn {i} invalid span {s}..{e}")
            raw = data[s:e]
            if len(raw) < 4:
                raise ValueError(f".EVE group {g_idx} insn {i} shorter than 4 B ({len(raw)})")
            opcode = struct.unpack_from("<I", raw, 0)[0]
            insns.append(EveInstruction(g_idx, i, s, len(raw), opcode, raw))
        groups.append(insns)

    return EveScript(num_groups=num_groups, first_group_offset=first_off, groups=groups)


def parse_mpmp_sci(data: bytes) -> List[Dict[str, Any]]:
    """Parse `MPMP*.SCI` (`N * 1139 B` map scene descriptors)."""
    if len(data) == 0 or len(data) % MPMP_SCI_RECORD_SIZE != 0:
        raise ValueError(f"MPMP*.SCI size {len(data)} not a positive multiple of {MPMP_SCI_RECORD_SIZE}")
    records: List[Dict[str, Any]] = []
    for idx in range(len(data) // MPMP_SCI_RECORD_SIZE):
        rec = data[idx * MPMP_SCI_RECORD_SIZE : (idx + 1) * MPMP_SCI_RECORD_SIZE]
        def _cstr(off: int, max_len: int) -> str:
            seg = rec[off : off + max_len]
            nul = seg.find(b"\x00")
            if nul >= 0:
                seg = seg[:nul]
            return seg.decode("cp950", errors="replace")
        records.append(
            {
                "index": idx,
                "active_flag": rec[0],
                "label": _cstr(1, 0x60),
                "backdrop_jpg": _cstr(0x74, 0x60),
                "mask_sf2": _cstr(0xD9, 0x60),
                "bg_sf2": _cstr(0x13D, 0x60),
                "npc_sci": _cstr(0x205, 0x60),
                "eve_path": _cstr(0x2CD, 0x60),
            }
        )
    return records


def parse_npc_sci(data: bytes) -> List[Dict[str, Any]]:
    """Parse `NP*.SCI`, `CURSOR.SCI`, `MAINNPC.SCI`, `SUBNPC.SCI` (`N * 551 B`)."""
    if len(data) % NP_SCI_RECORD_SIZE != 0:
        raise ValueError(f"NP*.SCI size {len(data)} not divisible by {NP_SCI_RECORD_SIZE}")
    records: List[Dict[str, Any]] = []
    for idx in range(len(data) // NP_SCI_RECORD_SIZE):
        rec = data[idx * NP_SCI_RECORD_SIZE : (idx + 1) * NP_SCI_RECORD_SIZE]
        sf2_name = rec[0:0x40].split(b"\x00", 1)[0].decode("cp950", errors="replace")
        rel_path = rec[0x7B:0xE0].split(b"\x00", 1)[0].decode("cp950", errors="replace")
        val0, val1 = struct.unpack_from("<ii", rec, 0x64)
        records.append(
            {
                "index": idx,
                "sf2_name": sf2_name,
                "rel_path": rel_path,
                "param_a": val0,
                "param_b": val1,
            }
        )
    return records


def parse_dddes_sci(data: bytes) -> Dict[str, Any]:
    """Parse `Sys.DAT::DDDES.SCI` (70 B display/font descriptor)."""
    if len(data) != DDDES_SCI_SIZE:
        raise ValueError(f"DDDES.SCI size {len(data)} != {DDDES_SCI_SIZE}")
    tile_w, tile_h, width, height = struct.unpack_from("<4I", data, 1)
    font_path = data[20:].split(b"\x00", 1)[0].decode("cp950", errors="replace")
    return {
        "flag": data[0],
        "tile_w": tile_w,
        "tile_h": tile_h,
        "width": width,
        "height": height,
        "font_path": font_path,
    }


def parse_sound_list_sci(data: bytes) -> List[str]:
    """Parse `Music.DAT::{MP3LIST.SCI,WAVLIST.SCI}` (`N * 51 B`)."""
    if len(data) == 0 or len(data) % SOUND_LIST_SCI_RECORD_SIZE != 0:
        raise ValueError(f"Sound list .SCI size {len(data)} not divisible by {SOUND_LIST_SCI_RECORD_SIZE}")
    entries: List[str] = []
    for idx in range(len(data) // SOUND_LIST_SCI_RECORD_SIZE):
        rec = data[idx * SOUND_LIST_SCI_RECORD_SIZE : (idx + 1) * SOUND_LIST_SCI_RECORD_SIZE]
        entries.append(rec[1:].split(b"\x00", 1)[0].decode("cp950", errors="replace"))
    return entries


def parse_filenpc_pat(data: bytes) -> List[str]:
    """Parse `FILENPC.PAT` (65,536 B = 256 x 256 B fixed CP950 path slots)."""
    if len(data) != FILENPC_PAT_SIZE:
        raise ValueError(f"FILENPC.PAT size {len(data)} != {FILENPC_PAT_SIZE}")
    out: List[str] = []
    for idx in range(FILENPC_PAT_SIZE // FILENPC_PAT_STRIDE):
        slot = data[idx * FILENPC_PAT_STRIDE : (idx + 1) * FILENPC_PAT_STRIDE]
        s = slot.split(b"\x00", 1)[0].decode("cp950", errors="replace")
        if s:
            out.append(s)
    return out


def parse_npvfl_pat(data: bytes) -> List[int]:
    """Parse `NPVFL.PAT` (`N * uint32` NPC visibility/state flags)."""
    if len(data) % 4 != 0:
        raise ValueError(f"NPVFL.PAT size {len(data)} not divisible by 4")
    if not data:
        return []
    return list(struct.unpack_from(f"<{len(data) // 4}I", data, 0))


def parse_mdt_bytes(data: bytes) -> Dict[str, Any]:
    """Parse `MP3001.MDT` (4 B header + grid payload)."""
    if len(data) < 4:
        raise ValueError(f".MDT size {len(data)} < 4")
    w, h = struct.unpack_from("<HH", data, 0)
    return {
        "size": len(data),
        "header_u16": (w, h),
        "payload_bytes": len(data) - 4,
    }


def parse_tsf_bytes(data: bytes) -> Dict[str, Any]:
    """Parse `Save/NewGame.TSF` (122,633 B save state snapshot)."""
    if len(data) < TSF_MIN_SIZE:
        raise ValueError(f".TSF size {len(data)} < {TSF_MIN_SIZE}")
    title = data[:20].split(b"\x00", 1)[0].decode("cp950", errors="replace")
    header_ints = struct.unpack_from("<6I", data, 0x14)
    map_sci = data[TSF_MAP_PATH_OFFSET : TSF_MAP_PATH_OFFSET + 64].split(b"\x00", 1)[0].decode("cp950", errors="replace")
    inv_u32 = list(struct.unpack_from("<13I", data, 0x3F00))

    party_slots: List[Dict[str, Any]] = []
    for i in range(TSF_PARTY_SLOTS):
        off = TSF_PARTY_OFFSET + i * TSF_PARTY_RECORD_SIZE
        rec = data[off : off + TSF_PARTY_RECORD_SIZE]
        name = rec[0x0C:0x20].split(b"\x00", 1)[0].decode("cp950", errors="replace")
        char_id = struct.unpack_from("<i", rec, 0x08)[0]
        party_slots.append({"slot": i, "char_id": char_id, "name": name})

    return {
        "size": len(data),
        "title": title,
        "header_ints": header_ints,
        "initial_map_sci": map_sci,
        "inventory_sample_ids": inv_u32,
        "party_slots": party_slots,
    }


def audit_public_tables(pub_dir: Path) -> Dict[str, Dict[str, Any]]:
    """Verify all 19 Multimedia/public/*.DAT/.ENC files and exact record strides."""
    files = {p.name.lower(): p for p in pub_dir.iterdir() if p.is_file()}
    results: Dict[str, Dict[str, Any]] = {}
    for stem, spec in sorted(PUBLIC_TABLE_SPECS.items()):
        dat_p = files.get(stem + ".dat")
        enc_p = files.get(stem + ".enc")
        if not dat_p and not enc_p:
            raise FileNotFoundError(f"Missing public table for {stem}")
        dat_b = dat_p.read_bytes() if dat_p else None
        enc_b = decode_enc_bytes(enc_p.read_bytes()) if enc_p else None
        exact_xor_pair = (dat_b == enc_b) if (dat_b is not None and enc_b is not None) else False
        ref_b = dat_b if dat_b is not None else enc_b
        assert ref_b is not None
        stride = int(spec["stride"])
        if len(ref_b) % stride != 0:
            raise ValueError(f"public/{stem}: size {len(ref_b)} not divisible by stride {stride}")
        rec_count = len(ref_b) // stride
        if rec_count != spec["expected_records"]:
            raise ValueError(f"public/{stem}: count {rec_count} != expected {spec['expected_records']}")
        results[stem] = {
            "kind": spec["kind"],
            "size_bytes": len(ref_b),
            "stride_bytes": stride,
            "records": rec_count,
            "has_dat": dat_p is not None,
            "has_enc": enc_p is not None,
            "exact_xor_pair": exact_xor_pair,
        }
    return results


def audit_all_eve_files(game_dir: Path) -> Dict[str, Any]:
    """Scan all loose + Dat.dat .EVE scripts in work/hsj/game/ and catalog opcodes."""
    mm = game_dir / "Multimedia"
    dat_dat = parse_dat_bytes((mm / "Map" / "Dat" / "Dat.dat").read_bytes())
    eves: Dict[str, Tuple[str, bytes, str]] = {}
    for e in dat_dat.iter_files():
        if e.name.lower().endswith(".eve"):
            eves[e.name.lower()] = (e.name, e.payload, "dat")
    loose_count = 0
    for p in sorted((mm / "Map" / "Dat").glob("*.eve")):
        eves[p.name.lower()] = (p.name, p.read_bytes(), "loose")
        loose_count += 1

    op_counts: Counter = Counter()
    op_sizes: Dict[int, set] = defaultdict(set)
    total_insns = 0
    for _k, (_name, payload, _src) in sorted(eves.items()):
        script = parse_eve_bytes(payload)
        for grp in script.groups:
            for insn in grp:
                op_counts[insn.opcode] += 1
                op_sizes[insn.opcode].add(insn.size)
                total_insns += 1

    catalog = []
    for op, cnt in sorted(op_counts.items()):
        sizes = sorted(op_sizes[op])
        if len(sizes) != 1:
            raise ValueError(f".EVE opcode {op:#x} had inconsistent sizes: {sizes}")
        catalog.append(
            {
                "opcode": f"0x{op:02X}",
                "opcode_int": op,
                "size_bytes": sizes[0],
                "count": cnt,
                "semantics": EVE_OPCODE_SEMANTICS.get(op, "unknown_engine_op"),
            }
        )
    return {
        "loose_106e_count": loose_count,
        "total_unique_eves": len(eves),
        "total_instructions": total_insns,
        "distinct_opcodes": len(catalog),
        "opcodes": catalog,
    }


def cross_check_ychjl_rpg_exe(rpg_exe_path: Path) -> Optional[Dict[str, Any]]:
    """Statically inspect decrypted sister engine work/ychjl/game/exe/RPG.exe."""
    if not rpg_exe_path.is_file():
        return None
    exe = rpg_exe_path.read_bytes()
    if len(exe) != 462848 or exe[:2] != b"MZ":
        raise ValueError(f"Unexpected ychjl RPG.exe header/size: {len(exe)}")
    # Verify .EVE switch dispatcher @ 0x40b3ca -> byte idx table 0x40bf2c -> jump table 0x40bdc8
    cmp_bytes = exe[0x00B3B0 : 0x00B3CA]
    if cmp_bytes[7:12] != b"\x3d\x9a\x00\x00\x00":
        raise ValueError("Unexpected ychjl RPG.exe EVE switch signature at 0x40b3bc")
    idx_tbl = exe[0x00BF2C : 0x00BF2C + 0x9B]
    jmp_tbl = struct.unpack_from("<89I", exe, 0x00BDC8)
    mapped_ops = [op for op in range(0x9B) if idx_tbl[op] < 88]
    return {
        "size_bytes": len(exe),
        "image_base": "0x00400000",
        "eve_switch_va": "0x0040B3CA",
        "eve_index_table_va": "0x0040BF2C",
        "eve_jump_table_va": "0x0040BDC8",
        "eve_unique_handlers": len(set(jmp_tbl) - {0x0040BDB0}),
        "eve_mapped_opcodes": len(mapped_ops),
    }


def run_full_audit(game_dir: Path, ychjl_rpg_exe: Optional[Path] = None) -> Dict[str, Any]:
    """Execute full deterministic format audit over work/hsj/game/."""
    mm = game_dir / "Multimedia"
    eve_report = audit_all_eve_files(game_dir)
    public_report = audit_public_tables(mm / "public")
    tsf_report = parse_tsf_bytes((mm / "Save" / "NewGame.TSF").read_bytes())

    # Validate .SCI / .BAK / .PAT / .MDT across Map/*.DAT, Sys.DAT, Music.DAT
    mpmp_files = 0
    np_files = 0
    bak_exact_matches = 0
    pat_filenpc_count = 0
    pat_npvfl_count = 0
    mdt_report: Optional[Dict[str, Any]] = None

    for dp in sorted((mm / "Map").glob("*.[dD][aA][tT]")):
        arc = parse_dat_bytes(dp.read_bytes())
        by_name = {e.name.lower(): e.payload for e in arc.iter_files()}
        for name_l, payload in by_name.items():
            if name_l.startswith("mpmp") and name_l.endswith(".sci"):
                parse_mpmp_sci(payload)
                mpmp_files += 1
                bak = by_name.get(name_l[:-4] + ".bak")
                if bak == payload:
                    bak_exact_matches += 1
            elif name_l.startswith("np") and name_l.endswith(".sci"):
                parse_npc_sci(payload)
                np_files += 1
                bak = by_name.get(name_l[:-4] + ".bak")
                if bak == payload:
                    bak_exact_matches += 1
            elif name_l == "filenpc.pat":
                parse_filenpc_pat(payload)
                pat_filenpc_count += 1
            elif name_l == "npvfl.pat":
                parse_npvfl_pat(payload)
                pat_npvfl_count += 1
            elif name_l.endswith(".mdt"):
                mdt_report = parse_mdt_bytes(payload)

    sys_arc = parse_dat_bytes((mm / "Sys" / "Sys.DAT").read_bytes())
    dddes = parse_dddes_sci(sys_arc.get_file("DDDES.SCI").payload)
    for sc in ("CURSOR.SCI", "MAINNPC.SCI", "SUBNPC.SCI", "XXXMAINNPC.SCI"):
        parse_npc_sci(sys_arc.get_file(sc).payload)

    mus_arc = parse_dat_bytes((mm / "Music" / "Music.DAT").read_bytes())
    mp3_list = parse_sound_list_sci(mus_arc.get_file("MP3LIST.SCI").payload)
    wav_list = parse_sound_list_sci(mus_arc.get_file("WAVLIST.SCI").payload)

    ychjl_info = cross_check_ychjl_rpg_exe(ychjl_rpg_exe) if ychjl_rpg_exe else None
    return {
        "eve": eve_report,
        "sci_pat_bak_mdt": {
            "mpmp_sci_count": mpmp_files,
            "np_sci_count": np_files,
            "bak_exact_sci_mirrors": bak_exact_matches,
            "filenpc_pat_count": pat_filenpc_count,
            "npvfl_pat_count": pat_npvfl_count,
            "mdt": mdt_report,
            "dddes_sci": dddes,
            "mp3_list_count": len(mp3_list),
            "wav_list_count": len(wav_list),
        },
        "newgame_tsf": tsf_report,
        "public_tables": public_report,
        "ychjl_rpg_cross_check": ychjl_info,
    }


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Audit hsj engine binary formats.")
    parser.add_argument("--game-dir", default="work/hsj/game", help="Path to extracted hsj game root")
    parser.add_argument("--ychjl-exe", default="work/ychjl/game/exe/RPG.exe", help="Path to decrypted ychjl RPG.exe")
    parser.add_argument("--json", action="store_true", help="Print full JSON report")
    args = parser.parse_args(argv)

    rep = run_full_audit(Path(args.game_dir), Path(args.ychjl_exe))
    if args.json:
        print(json.dumps(rep, ensure_ascii=True, indent=2))
    else:
        eve = rep["eve"]
        print(
            f"hsj Engine Format Audit OK: "
            f"{eve['total_unique_eves']} .EVE ({eve['total_instructions']} insns, {eve['distinct_opcodes']} opcodes), "
            f"{len(rep['public_tables'])} public tables, "
            f"NewGame.TSF ({rep['newgame_tsf']['size']} B, map={rep['newgame_tsf']['initial_map_sci']})"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
