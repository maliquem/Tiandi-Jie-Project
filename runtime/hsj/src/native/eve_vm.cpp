#include "eve_vm.h"

#include "../runtime_util.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace hsj {
namespace {

uint32_t read_u32(const std::vector<uint8_t>& b, size_t off) {
    uint32_t v = 0;
    if (off + 4u <= b.size()) std::memcpy(&v, b.data() + off, 4u);
    return v;
}

int32_t read_i32(const std::vector<uint8_t>& b, size_t off) {
    int32_t v = 0;
    if (off + 4u <= b.size()) std::memcpy(&v, b.data() + off, 4u);
    return v;
}

uint16_t read_u16(const std::vector<uint8_t>& b, size_t off) {
    uint16_t v = 0;
    if (off + 2u <= b.size()) std::memcpy(&v, b.data() + off, 2u);
    return v;
}

std::string read_cstr20(const std::vector<uint8_t>& b, size_t off) {
    if (off + 20u > b.size()) return {};
    size_t len = 0;
    while (len < 20u && b[off + len] != 0u) ++len;
    return std::string(reinterpret_cast<const char*>(b.data() + off), len);
}

} // namespace

bool EveScript::parse_bytes(const std::vector<uint8_t>& raw) {
    groups.clear();
    numGroups = 0;
    if (raw.size() < 8u) return false;

    uint32_t nGrp = 0, firstOff = 0;
    std::memcpy(&nGrp, raw.data() + 0u, 4u);
    std::memcpy(&firstOff, raw.data() + 4u, 4u);
    const uint64_t expectedFirst = 8ull + static_cast<uint64_t>(nGrp) * 16ull;
    if (nGrp == 0u || nGrp > 4096u || firstOff != expectedFirst || expectedFirst > raw.size()) {
        return false;
    }

    numGroups = nGrp;
    groups.resize(nGrp);

    for (uint32_t g = 0; g < nGrp; ++g) {
        const size_t dirOff = 8u + static_cast<size_t>(g) * 16u;
        uint32_t gOff = 0, insnCnt = 0, res = 0, gSize = 0;
        std::memcpy(&gOff, raw.data() + dirOff + 0u, 4u);
        std::memcpy(&insnCnt, raw.data() + dirOff + 4u, 4u);
        std::memcpy(&res, raw.data() + dirOff + 8u, 4u);
        std::memcpy(&gSize, raw.data() + dirOff + 12u, 4u);
        (void)res;
        if (insnCnt == 0u) continue;

        // Critical hsj .EVE format rule: gOff begins directly at uint32 insn_offsets[insnCnt] (NO 4-byte flags prefix).
        const uint64_t tableBytes = static_cast<uint64_t>(insnCnt) * 4ull;
        if (!range_within(gOff, gSize, raw.size()) || gOff < firstOff || gSize < tableBytes) {
            groups.clear();
            return false;
        }
        const uint32_t gEnd = gOff + gSize;
        const uint32_t tableEnd = gOff + static_cast<uint32_t>(tableBytes);

        uint32_t firstInsnOff = 0;
        std::memcpy(&firstInsnOff, raw.data() + gOff, 4u);
        if (firstInsnOff != tableEnd) {
            groups.clear();
            return false;
        }

        groups[g].resize(insnCnt);
        for (uint32_t i = 0; i < insnCnt; ++i) {
            uint32_t s = 0;
            std::memcpy(&s, raw.data() + gOff + static_cast<size_t>(i) * 4u, 4u);
            uint32_t e = gEnd;
            if (i + 1u < insnCnt) {
                std::memcpy(&e, raw.data() + gOff + static_cast<size_t>(i + 1u) * 4u, 4u);
            }
            if (s < tableEnd || e < s || e > gEnd || (e - s) < 4u) {
                groups.clear();
                return false;
            }
            EveInstruction ins{};
            std::memcpy(&ins.opcode, raw.data() + s, 4u);
            ins.payload.assign(raw.data() + s, raw.data() + e);
            groups[g][i] = std::move(ins);
        }
    }
    return true;
}

bool EveScript::load_from_vfs(const Vfs& vfs, const std::string& mapStem) {
    const std::string stem = normalize_map_stem(mapStem);
    if (stem.empty()) return false;
    std::vector<uint8_t> raw;
    // Precedence via Vfs: loose Multimedia/Map/Dat/Mp*.eve (Patch 1.06E) -> Dat.dat::MP*.EVE.
    if (!vfs.read_file("Map/Dat/" + stem + ".eve", raw, "Map/Dat/Dat.dat")) {
        return false;
    }
    return parse_bytes(raw);
}

void EveVm::reset() {
    m_state = EveVmState::Idle;
    m_groupIdx = -1;
    m_pc = 0;
    m_waitTicks = 0;
    m_fade32 = 32;
    m_inputLocked = false;
    m_choiceRegister = 0;
    m_pendingMap = EvePendingMapChange{};
    m_pendingFmv = EvePendingFmv{};
    m_pendingBattle = EvePendingBattle{};
    m_pendingBattleLosePc = -1;
    m_hookEvents.clear();
    m_callerScript.reset();
    m_callerMsg.reset();
}

bool EveVm::start_group(const EveScript& script, int groupIdx) {
    if (groupIdx < 0 || static_cast<size_t>(groupIdx) >= script.groups.size()) return false;
    if (script.groups[static_cast<size_t>(groupIdx)].empty()) return false;
    m_callerScript.reset();
    m_callerMsg.reset();
    m_groupIdx = groupIdx;
    m_pc = 0;
    m_waitTicks = 0;
    m_state = EveVmState::Running;
    return true;
}

void EveVm::stop() {
    m_state = EveVmState::Idle;
    m_inputLocked = false;
    m_callerScript.reset();
    m_callerMsg.reset();
}

void EveVm::retain_caller_context(const EveScript& script, const MsgArchive& msg) {
    if (!m_callerScript) {
        m_callerScript = std::make_shared<EveScript>(script);
    }
    if (!m_callerMsg) {
        m_callerMsg = std::make_shared<MsgArchive>(msg);
    }
}

EvePendingMapChange EveVm::consume_pending_map_change() {
    EvePendingMapChange out = m_pendingMap;
    m_pendingMap = EvePendingMapChange{};
    return out;
}

EvePendingFmv EveVm::consume_pending_fmv() {
    EvePendingFmv out = m_pendingFmv;
    m_pendingFmv = EvePendingFmv{};
    return out;
}

void EveVm::notify_fmv_finished() {
    if (m_state == EveVmState::WaitFmv) {
        m_state = EveVmState::Running;
    }
}

EvePendingBattle EveVm::consume_pending_battle() {
    EvePendingBattle out = m_pendingBattle;
    m_pendingBattle = EvePendingBattle{};
    return out;
}

void EveVm::notify_battle_finished(bool defeated) {
    if (m_state == EveVmState::WaitBattle) {
        if (defeated && m_pendingBattleLosePc >= 0) {
            m_pc = m_pendingBattleLosePc;
        }
        m_pendingBattleLosePc = -1;
        m_state = EveVmState::Running;
    }
}

std::vector<EveHookEvent> EveVm::consume_hook_events() {
    std::vector<EveHookEvent> out;
    out.swap(m_hookEvents);
    return out;
}

void EveVm::step_tick_25hz(
    const EveScript& script,
    const MsgArchive& msg,
    const Vfs& vfs,
    const BucketBManifest* hdManifest,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    CampaignState& campaign,
    FieldMap& map,
    DialogueBox& dialogue,
    BassAudio& audio,
    int viewW,
    int viewH,
    bool vwfEnabled,
    bool instantDialogueReveal) {
    if (m_state == EveVmState::Idle) return;

    if (m_state == EveVmState::WaitDialogue) {
        if (dialogue.is_active()) return;
        const int32_t res = dialogue.last_result();
        m_choiceRegister = res;
        campaign.set_var(kEveChoiceResultVarId, res);
        m_state = EveVmState::Running;
    } else if (m_state == EveVmState::WaitTicks) {
        if (m_waitTicks > 1) {
            --m_waitTicks;
            return;
        }
        m_waitTicks = 0;
        m_state = EveVmState::Running;
    } else if (m_state == EveVmState::WaitFmv || m_state == EveVmState::WaitBattle) {
        return;
    }

    int safetyBudget = 256;
    while (m_state == EveVmState::Running && safetyBudget-- > 0) {
        if (m_groupIdx < 0 || static_cast<size_t>(m_groupIdx) >= script.groups.size()) {
            stop();
            return;
        }
        const auto& grp = script.groups[static_cast<size_t>(m_groupIdx)];
        if (m_pc < 0 || static_cast<size_t>(m_pc) >= grp.size()) {
            stop();
            return;
        }

        const EveInstruction& ins = grp[static_cast<size_t>(m_pc)];
        const auto& p = ins.payload;
        ++m_pc;

        switch (ins.opcode) {
            case 0x00u:
            case 0x3Eu:
                stop();
                return;

            case 0x01u:
                m_waitTicks = static_cast<int>(std::min<uint32_t>(read_u32(p, 4u), 600u));
                if (m_waitTicks > 0) {
                    m_state = EveVmState::WaitTicks;
                    return;
                }
                break;

            case 0x55u:
                m_waitTicks = (p.size() >= 5u) ? static_cast<int>(p[4]) : 0;
                if (m_waitTicks > 0) {
                    m_state = EveVmState::WaitTicks;
                    return;
                }
                break;

            case 0x02u:
                campaign.set_var(read_u32(p, 4u), read_i32(p, 8u));
                break;

            case 0x03u:
                campaign.add_var(read_u32(p, 4u), read_i32(p, 8u));
                break;

            case 0x04u: {
                const uint32_t tgtGrp = read_u32(p, 4u);
                const uint32_t tgtIdx = read_u32(p, 8u);
                if (tgtGrp < script.groups.size() && tgtIdx < script.groups[tgtGrp].size()) {
                    m_groupIdx = static_cast<int>(tgtGrp);
                    m_pc = static_cast<int>(tgtIdx);
                } else {
                    stop();
                    return;
                }
                break;
            }

            case 0x05u: {
                if (p.size() < 12u) break;
                const uint8_t speakerId = p[4];
                const uint8_t exprId = p[5];
                const uint8_t side = p[6];
                const uint16_t lineIdx = read_u16(p, 7u);
                const std::string lineText = msg.get_line(static_cast<size_t>(m_groupIdx), lineIdx);
                if (!lineText.empty()) {
                    dialogue.open(
                        vfs, hdManifest, fmt, font, campaign,
                        speakerId, exprId, side, lineText, vwfEnabled, instantDialogueReveal);
                    m_state = EveVmState::WaitDialogue;
                    return;
                }
                break;
            }

            case 0x0Bu: {
                const std::string name = read_cstr20(p, 4u);
                const int32_t x = read_i32(p, 24u);
                const int32_t y = read_i32(p, 28u);
                const int dir = (p.size() >= 33u) ? static_cast<int>(p[32]) : 2;
                map.ensure_npc(vfs, name, x, y, dir, true);
                break;
            }

            case 0x13u: {
                const std::string name = read_cstr20(p, 4u);
                const int32_t x = read_i32(p, 24u);
                const int32_t y = read_i32(p, 28u);
                const int dir = (p.size() >= 33u) ? static_cast<int>(p[32]) : 2;
                // (0, 0) preserves existing NP*.SCI coordinates and turns in place.
                map.set_npc_pos_dir(name, (x > 0 || y > 0) ? x : -1, (x > 0 || y > 0) ? y : -1, dir);
                break;
            }

            case 0x16u:
            case 0x17u: {
                const std::string name = read_cstr20(p, 4u);
                const int32_t x = read_i32(p, 24u);
                const int32_t y = read_i32(p, 28u);
                const int dir = static_cast<int>(read_u32(p, 32u));
                map.ensure_npc(vfs, name, x, y, dir, true);
                break;
            }

            case 0x1Au: {
                const std::string name = read_cstr20(p, 4u);
                const int grp = static_cast<int>(read_u32(p, 24u));
                if (FieldActor* a = map.find_npc(name)) {
                    a->triggerGroup = grp;
                }
                break;
            }

            case 0x1Bu:
                map.remove_npc(read_cstr20(p, 4u));
                break;

            case 0x1Eu:
                map.set_npc_visible(read_cstr20(p, 4u), false);
                break;

            case 0x1Fu: {
                const std::string name = read_cstr20(p, 4u);
                const bool vis = (p.size() >= 33u) ? (p[32] != 0u) : true;
                map.set_npc_visible(name, vis);
                break;
            }

            case 0x0Cu:
            case 0x0Du:
            case 0x11u:
            case 0x12u:
            case 0x14u:
            case 0x15u:
            case 0x19u:
            case 0x1Cu:
            case 0x1Du:
            case 0x35u:
            case 0x39u:
            case 0x3Du:
            case 0x4Du:
            case 0x56u:
            case 0x57u:
            case 0x58u:
            case 0x5Du:
            case 0x5Eu:
            case 0x8Fu:
                break;

            case 0x36u:
            case 0x9Au:
                m_hookEvents.push_back(EveHookEvent{"shop", read_u32(p, 4u)});
                break;
            case 0x37u: {
                const uint32_t encId = read_u32(p, 4u);
                const uint32_t modeFlag = read_u32(p, 8u);
                const uint32_t losePc = read_u32(p, 12u);
                m_pendingBattle.pending = true;
                m_pendingBattle.encounterId = encId;
                m_pendingBattle.modeFlag = modeFlag;
                m_pendingBattle.loseJumpPc = losePc;
                m_pendingBattleLosePc = (losePc > 0u) ? static_cast<int>(losePc) : -1;
                m_hookEvents.push_back(EveHookEvent{"battle", encId});
                m_state = EveVmState::WaitBattle;
                return;
            }
            case 0x97u:
                m_hookEvents.push_back(EveHookEvent{"alchemy", read_u32(p, 4u)});
                break;

            case 0x3Au: {
                if (p.size() < 34u) break;
                m_pendingMap.pending = true;
                m_pendingMap.mapStem = normalize_map_stem(read_cstr20(p, 4u));
                m_pendingMap.x = read_i32(p, 25u);
                m_pendingMap.y = read_i32(p, 29u);
                m_pendingMap.dir = static_cast<int32_t>(p[33]);
                // Keep VM Running so caller's trailing post-0x3A instructions (0x54 fade-in, 0x0B NPCs, 0x05) execute on the new map.
                return;
            }

            case 0x47u:
            case 0x48u:
            case 0x49u:
            case 0x4Au:
            case 0x4Bu:
            case 0x4Cu: {
                const uint32_t varId = read_u32(p, 4u);
                const int32_t val = read_i32(p, 8u);
                const uint32_t target = read_u32(p, 12u);
                const int32_t cur = campaign.get_var(varId);
                bool take = false;
                if (ins.opcode == 0x47u) take = (cur == val);
                else if (ins.opcode == 0x48u) take = (cur != val);
                else if (ins.opcode == 0x49u) take = (cur > val);
                else if (ins.opcode == 0x4Au) take = (cur >= val);
                else if (ins.opcode == 0x4Bu) take = (cur < val);
                else if (ins.opcode == 0x4Cu) take = (cur <= val);
                if (take && target < grp.size()) {
                    m_pc = static_cast<int>(target);
                }
                break;
            }

            case 0x51u:
                m_inputLocked = (p.size() >= 5u && p[4] == 0u);
                break;

            case 0x53u:
            case 0x5Au:
                m_fade32 = 0;
                break;

            case 0x54u:
            case 0x5Bu:
                m_fade32 = 32;
                break;

            case 0x65u:
                map.set_camera_pos(read_i32(p, 4u), read_i32(p, 8u), viewW, viewH);
                break;

            case 0x66u:
                map.set_camera_follow_player(true);
                map.update_camera(viewW, viewH);
                break;

            case 0x67u:
                map.set_camera_follow_player(p.size() >= 5u && p[4] != 0u);
                break;

            case 0x68u:
                map.set_camera_follow_player(true);
                break;

            case 0x90u:
                map.pan_camera_delta(0, -16, viewW, viewH);
                break;
            case 0x91u:
                map.pan_camera_delta(0, 16, viewW, viewH);
                break;
            case 0x92u:
                map.pan_camera_delta(-16, 0, viewW, viewH);
                break;
            case 0x93u:
                map.pan_camera_delta(16, 0, viewW, viewH);
                break;

            case 0x79u:
                if (p.size() >= 5u) campaign.add_party_member(static_cast<int32_t>(p[4]));
                break;
            case 0x7Au:
                if (p.size() >= 5u) campaign.remove_party_member(static_cast<int32_t>(p[4]));
                break;
            case 0x7Eu:
            case 0x87u:
                campaign.add_item(read_u32(p, 4u), std::max(1, read_i32(p, 8u)));
                break;
            case 0x7Fu:
                campaign.add_item(read_u32(p, 4u), -std::max(1, read_i32(p, 8u)));
                break;
            case 0x80u:
                campaign.learn_magic(read_u32(p, 4u));
                break;
            case 0x81u: {
                const uint32_t costVarId = read_u32(p, 4u);
                const int32_t cost = std::max(0, campaign.get_var(costVarId));
                if (campaign.money() >= cost) {
                    campaign.add_money(-cost);
                    campaign.set_var(kEveChoiceResultVarId, 1);
                } else {
                    campaign.set_var(kEveChoiceResultVarId, 0);
                }
                break;
            }
            case 0x85u:
                campaign.heal_full_party();
                break;

            case 0x8Eu: {
                const uint32_t isSfx = read_u32(p, 4u);
                const uint32_t trackId = read_u32(p, 8u);
                const bool loop = (read_u32(p, 12u) != 0u);
                char trackEntry[32];
                if (isSfx == 0u) {
                    std::snprintf(trackEntry, sizeof(trackEntry), "%u.MP3", trackId);
                    audio.play_bgm_from_vfs(vfs, trackEntry, loop);
                } else {
                    std::snprintf(trackEntry, sizeof(trackEntry), "%u.WAV", trackId);
                    audio.play_sfx_from_vfs(vfs, trackEntry);
                }
                break;
            }

            case 0x94u: {
                const uint32_t itemId = read_u32(p, 4u);
                const uint32_t target = read_u32(p, 8u);
                if (campaign.item_count(itemId) > 0 && target < grp.size()) {
                    m_pc = static_cast<int>(target);
                }
                break;
            }

            case 0x95u:
                campaign.set_active_prompt_id(read_u32(p, 4u));
                break;

            case 0x96u: {
                const int32_t amount = read_i32(p, 8u);
                campaign.add_money(amount);
                break;
            }

            case 0x98u:
                m_pendingFmv.pending = true;
                m_pendingFmv.movieId = read_u32(p, 4u);
                m_state = EveVmState::WaitFmv;
                return;

            case 0x99u:
                campaign.set_chapter_id(read_u32(p, 4u));
                break;

            case 0xA0u: {
                const uint32_t dstVar = read_u32(p, 4u);
                const uint32_t srcVar = read_u32(p, 8u);
                campaign.set_var(dstVar, campaign.get_var(srcVar));
                break;
            }

            case 0xA2u:
            case 0xA3u:
            case 0xA4u:
            case 0xA6u: {
                const uint32_t vA = read_u32(p, 4u);
                const uint32_t vB = read_u32(p, 8u);
                const uint32_t target = read_u32(p, 12u);
                const int32_t a = campaign.get_var(vA);
                const int32_t b = campaign.get_var(vB);
                bool take = false;
                if (ins.opcode == 0xA2u) take = (a == b);
                else if (ins.opcode == 0xA3u) take = (a != b);
                else if (ins.opcode == 0xA4u) take = (a > b); // Verified via MP0108 grp[20] High-Low minigame
                else if (ins.opcode == 0xA6u) take = (a < b);
                if (take && target < grp.size()) {
                    m_pc = static_cast<int>(target);
                }
                break;
            }

            default:
                break;
        }
    }
}

} // namespace hsj
