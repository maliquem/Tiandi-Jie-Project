#include "campaign_state.h"

#include "../pixel_math.h"
#include "../runtime_util.h"
#include "vwf_font.h"

#include <windows.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace hsj {
namespace {

constexpr size_t kLisHeaderSize = 28u;
constexpr size_t kPartyTechMaxSlots = (0x194u - 0x0ACu) / 4u; // 58 slots

std::string read_cstr_ascii(const uint8_t* ptr, size_t maxBytes) {
    size_t len = 0;
    while (len < maxBytes && ptr[len] != 0u) ++len;
    return std::string(reinterpret_cast<const char*>(ptr), len);
}

int32_t read_i32_ptr(const uint8_t* ptr) {
    int32_t v = 0;
    std::memcpy(&v, ptr, 4u);
    return v;
}

void write_i32_ptr(uint8_t* ptr, int32_t val) {
    std::memcpy(ptr, &val, 4u);
}

size_t inventory_tab_for_item_id(uint32_t itemId) {
    if (itemId < 100u) return 0u;      // Weapons
    if (itemId < 160u) return 1u;      // Armor
    if (itemId < 210u) return 2u;      // Accessories
    if (itemId >= 250u && itemId < 350u) return 3u; // Consumables/herbs
    if (itemId >= 400u && itemId < 500u) return 4u; // Key items
    return 5u;                         // Materials/stones/throwables/other
}

} // namespace

std::string normalize_map_stem(const std::string& rawMapPathOrName) {
    if (rawMapPathOrName.empty()) return {};
    std::string s = lower_ascii(rawMapPathOrName);
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (!s.empty() && s.back() == '/') s.pop_back();
    const size_t slash = s.find_last_of('/');
    std::string part = (slash == std::string::npos) ? s : s.substr(slash + 1u);
    const size_t dot = part.find_last_of('.');
    if (dot != std::string::npos) {
        part.resize(dot);
    }
    if (part.rfind("mpmp", 0) == 0 && part.size() > 4u) {
        part.erase(0, 2); // "mpmp0309" -> "mp0309"
    }
    return part;
}

bool LisTable::parse_bytes(const std::vector<uint8_t>& raw) {
    entries.clear();
    if (raw.size() < kLisHeaderSize) return false;

    uint32_t ver = 0, gw = 0, gh = 0, count = 0;
    std::memcpy(&ver, raw.data() + 0u, 4u);
    std::memcpy(&gw, raw.data() + 4u, 4u);
    std::memcpy(&gh, raw.data() + 8u, 4u);
    std::memcpy(&count, raw.data() + 12u, 4u);
    const uint64_t tableEnd = static_cast<uint64_t>(kLisHeaderSize) + static_cast<uint64_t>(count) * 4ull;
    if (count > 65536u || tableEnd > raw.size()) return false;

    version = ver;
    glyphW = gw;
    glyphH = gh;
    entries.resize(count);

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t start = 0;
        std::memcpy(&start, raw.data() + kLisHeaderSize + static_cast<size_t>(i) * 4u, 4u);
        uint32_t end = static_cast<uint32_t>(raw.size());
        if (i + 1u < count) {
            std::memcpy(&end, raw.data() + kLisHeaderSize + static_cast<size_t>(i + 1u) * 4u, 4u);
        }
        if (start < tableEnd || end < start || end > raw.size()) {
            entries.clear();
            return false;
        }
        entries[i] = VwfFont::decode_binary_line_stream(raw.data() + start, static_cast<size_t>(end - start));
    }
    return true;
}

bool LisTable::load_from_vfs(const Vfs& vfs, const std::string& relPath) {
    std::vector<uint8_t> raw;
    if (!vfs.read_file(relPath, raw, "Sys/Sys.DAT")) {
        return false;
    }
    return parse_bytes(raw);
}

std::string LisTable::get_or_default(size_t idx, const std::string& fallback) const {
    if (idx < entries.size() && !entries[idx].empty()) {
        return entries[idx];
    }
    return fallback;
}

void CampaignState::load_inventory_from_raw() {
    m_inventory.clear();
    if (!is_loaded()) return;
    for (size_t tab = 0u; tab < kTsfInvTabCount; ++tab) {
        const size_t base = kTsfInvBank0Offset + tab * kTsfInvTabStride;
        const size_t numOff = base + kTsfInvTabMaxItems * 8u;
        if (!range_within(base, kTsfInvTabStride, m_raw.size())) break;
        const int32_t num = read_i32_ptr(m_raw.data() + numOff);
        if (num <= 0) continue;
        const size_t clamped = std::min<size_t>(static_cast<size_t>(num), kTsfInvTabMaxItems);
        for (size_t idx = 0u; idx < clamped; ++idx) {
            const int32_t itemId = read_i32_ptr(m_raw.data() + base + idx * 4u);
            const int32_t count = read_i32_ptr(m_raw.data() + base + kTsfInvTabMaxItems * 4u + idx * 4u);
            if (itemId > 0 && count > 0) {
                auto& dst = m_inventory[static_cast<uint32_t>(itemId)];
                dst = static_cast<int32_t>(std::min<int64_t>(
                    static_cast<int64_t>(dst) + count, static_cast<int64_t>(INT32_MAX)));
            }
        }
    }
}

void CampaignState::sync_inventory_to_raw() {
    if (!is_loaded()) return;
    std::array<std::vector<std::pair<uint32_t, int32_t>>, kTsfInvTabCount> tabs{};
    for (const auto& kv : m_inventory) {
        if (kv.first == 0u || kv.second <= 0) continue;
        const size_t tab = inventory_tab_for_item_id(kv.first);
        if (tabs[tab].size() < kTsfInvTabMaxItems) {
            tabs[tab].push_back(kv);
        }
    }

    for (size_t tab = 0u; tab < kTsfInvTabCount; ++tab) {
        const size_t base = kTsfInvBank0Offset + tab * kTsfInvTabStride;
        if (!range_within(base, kTsfInvTabStride, m_raw.size())) break;
        std::memset(m_raw.data() + base, 0, kTsfInvTabStride);
        const int32_t cnt = static_cast<int32_t>(tabs[tab].size());
        for (size_t i = 0u; i < tabs[tab].size(); ++i) {
            write_i32_ptr(m_raw.data() + base + i * 4u, static_cast<int32_t>(tabs[tab][i].first));
            write_i32_ptr(m_raw.data() + base + kTsfInvTabMaxItems * 4u + i * 4u, tabs[tab][i].second);
        }
        write_i32_ptr(m_raw.data() + base + kTsfInvTabMaxItems * 8u, cnt);
    }
}

void CampaignState::sync_learned_spells_from_raw() {
    m_learnedSpells.clear();
    for (const auto& s : party_slots()) {
        if (s.slotIndex <= 0 || s.inParty == 0) continue;
        for (uint32_t tid : s.learnedTechs) {
            if (tid > 0u &&
                std::find(m_learnedSpells.begin(), m_learnedSpells.end(), tid) == m_learnedSpells.end()) {
                m_learnedSpells.push_back(tid);
            }
        }
    }
}

bool CampaignState::load_from_bytes(const std::vector<uint8_t>& tsfBytes) {
    if (tsfBytes.size() < kTsfMinSize) return false;
    m_raw = tsfBytes;

    std::memcpy(&m_startX, m_raw.data() + kTsfPosDirOffset + 0u, 4u);
    std::memcpy(&m_startY, m_raw.data() + kTsfPosDirOffset + 4u, 4u);
    std::memcpy(&m_startDir, m_raw.data() + kTsfPosDirOffset + 12u, 4u);

    uint32_t ch = 1u;
    std::memcpy(&ch, m_raw.data() + kTsfHeaderIntsOffset, 4u);
    m_chapterId = (ch > 0u) ? ch : 1u;

    int32_t rawMoney = 0;
    std::memcpy(&rawMoney, m_raw.data() + kTsfMoneyOffset, 4u);
    m_money = std::max(0, rawMoney);

    uint32_t rawPrompt = 0u;
    std::memcpy(&rawPrompt, m_raw.data() + kTsfPromptOffset, 4u);
    m_promptId = rawPrompt;

    load_inventory_from_raw();
    sync_learned_spells_from_raw();
    return true;
}

bool CampaignState::load_from_vfs(const Vfs& vfs, const std::string& relPath) {
    std::vector<uint8_t> bytes;
    if (!vfs.read_file(relPath, bytes)) {
        return false;
    }
    if (!load_from_bytes(bytes)) {
        return false;
    }
    load_sys_tables(vfs);
    return true;
}

bool CampaignState::load_sys_tables(const Vfs& vfs) {
    const bool okNames = m_namelist.load_from_vfs(vfs, "Sys.DAT::NAMELIST.LIS");
    const bool okPrompts = m_promptlist.load_from_vfs(vfs, "Sys.DAT::PROMPT.LST");
    return okNames && okPrompts;
}

bool CampaignState::save_to_disk(const std::string& gameRoot, int slotIdx, const std::string& titleLabelUtf8) {
    if (!is_loaded() || slotIdx < 1 || slotIdx > 10 || gameRoot.empty()) {
        return false;
    }

    // Sync scalar metadata and inventory into m_raw before serialization.
    const std::string label = titleLabelUtf8.empty() ? initial_map_stem() : titleLabelUtf8;
    if (!label.empty()) {
        std::memset(m_raw.data() + kTsfTitleOffset, 0, 20u);
        const size_t n = std::min<size_t>(label.size(), 19u);
        std::memcpy(m_raw.data() + kTsfTitleOffset, label.data(), n);
    }
    std::memcpy(m_raw.data() + kTsfHeaderIntsOffset, &m_chapterId, 4u);
    std::memcpy(m_raw.data() + kTsfMoneyOffset, &m_money, 4u);
    std::memcpy(m_raw.data() + kTsfPromptOffset, &m_promptId, 4u);
    sync_inventory_to_raw();

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path saveDir = fs::path(utf8_to_wstring(gameRoot)) / L"Multimedia" / L"Save";
    fs::create_directories(saveDir, ec);
    if (ec) return false;

    wchar_t fname[32] = {};
    std::swprintf(fname, std::size(fname), L"Save%02d.TSF", slotIdx);
    const fs::path finalPath = saveDir / fname;
    const fs::path tmpPath = saveDir / (std::wstring(fname) + L".tmp");

    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        ofs.write(reinterpret_cast<const char*>(m_raw.data()), static_cast<std::streamsize>(m_raw.size()));
        ofs.flush();
        if (!ofs) {
            ofs.close();
            fs::remove(tmpPath, ec);
            return false;
        }
    }

    if (!MoveFileExW(tmpPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(finalPath, ec);
        ec.clear();
        fs::rename(tmpPath, finalPath, ec);
        if (ec) {
            fs::remove(tmpPath, ec);
            return false;
        }
    }
    return true;
}

std::string CampaignState::title_utf8() const {
    if (!is_loaded()) return {};
    return GameTables::decode_table_cstr(m_raw.data() + kTsfTitleOffset, 20u);
}

std::array<uint32_t, 6> CampaignState::header_ints() const {
    std::array<uint32_t, 6> ints{};
    if (!is_loaded()) return ints;
    for (size_t i = 0; i < 6u; ++i) {
        std::memcpy(&ints[i], m_raw.data() + kTsfHeaderIntsOffset + i * 4u, 4u);
    }
    return ints;
}

std::string CampaignState::initial_map_sci() const {
    if (!is_loaded()) return {};
    return read_cstr_ascii(m_raw.data() + kTsfMapSciOffset, 48u);
}

std::string CampaignState::initial_map_stem() const {
    return normalize_map_stem(initial_map_sci());
}

void CampaignState::set_current_location(const std::string& mapSciPath, int32_t x, int32_t y, int32_t dir) {
    if (!is_loaded()) return;
    std::memset(m_raw.data() + kTsfMapSciOffset, 0, 48u);
    const size_t n = std::min<size_t>(mapSciPath.size(), 47u);
    if (n > 0u) {
        std::memcpy(m_raw.data() + kTsfMapSciOffset, mapSciPath.data(), n);
    }
    m_startX = x;
    m_startY = y;
    m_startDir = dir;
    std::memcpy(m_raw.data() + kTsfPosDirOffset + 0u, &m_startX, 4u);
    std::memcpy(m_raw.data() + kTsfPosDirOffset + 4u, &m_startY, 4u);
    std::memcpy(m_raw.data() + kTsfPosDirOffset + 12u, &m_startDir, 4u);
}

bool CampaignState::read_party_slot(int slotIdx, TsfPartySlot& outSlot) const {
    if (!is_loaded() || slotIdx < 0 || static_cast<size_t>(slotIdx) >= kTsfPartySlots) {
        return false;
    }
    const size_t off = kTsfPartyOffset + static_cast<size_t>(slotIdx) * kTsfPartyRecordSize;
    if (!range_within(off, kTsfPartyRecordSize, m_raw.size())) return false;
    const uint8_t* rec = m_raw.data() + off;

    outSlot = TsfPartySlot{};
    outSlot.slotIndex = slotIdx;
    outSlot.activeFlag = read_i32_ptr(rec + 0x00u);
    outSlot.inParty = read_i32_ptr(rec + 0x04u);
    outSlot.charId = read_i32_ptr(rec + 0x08u);
    outSlot.nameUtf8 = GameTables::decode_table_cstr(rec + 0x0Cu, 20u);
    outSlot.level = read_i32_ptr(rec + 0x20u);
    outSlot.xp = read_i32_ptr(rec + 0x24u);
    outSlot.hp = read_i32_ptr(rec + 0x2Cu);
    outSlot.maxHp = read_i32_ptr(rec + 0x30u);
    outSlot.mp = read_i32_ptr(rec + 0x34u);
    outSlot.maxMp = read_i32_ptr(rec + 0x38u);
    outSlot.atk = read_i32_ptr(rec + 0x3Cu);
    outSlot.def = read_i32_ptr(rec + 0x40u);
    outSlot.mag = read_i32_ptr(rec + 0x44u);
    outSlot.spd = read_i32_ptr(rec + 0x48u);
    outSlot.luk = read_i32_ptr(rec + 0x4Cu);
    for (size_t s = 0; s < 5u; ++s) {
        outSlot.souls[s] = read_i32_ptr(rec + 0x54u + s * 4u);
    }
    for (size_t rs = 0; rs < 10u; ++rs) {
        outSlot.resistances[rs] = read_i32_ptr(rec + 0x68u + rs * 4u);
    }
    for (size_t e = 0; e < 3u; ++e) {
        outSlot.equippedItems[e] = read_i32_ptr(rec + 0x90u + e * 4u);
    }
    outSlot.faction = read_i32_ptr(rec + 0xA0u);
    outSlot.soulPoints = read_i32_ptr(rec + 0xA8u);
    for (size_t t = 0; t < kPartyTechMaxSlots; ++t) {
        const int32_t tid = read_i32_ptr(rec + 0xACu + t * 4u);
        if (tid > 0) {
            outSlot.learnedTechs.push_back(static_cast<uint32_t>(tid));
        }
    }
    return true;
}

bool CampaignState::write_party_slot(int slotIdx, const TsfPartySlot& slot) {
    if (!is_loaded() || slotIdx < 0 || static_cast<size_t>(slotIdx) >= kTsfPartySlots) {
        return false;
    }
    const size_t off = kTsfPartyOffset + static_cast<size_t>(slotIdx) * kTsfPartyRecordSize;
    if (!range_within(off, kTsfPartyRecordSize, m_raw.size())) return false;
    uint8_t* rec = m_raw.data() + off;

    write_i32_ptr(rec + 0x00u, slot.activeFlag);
    write_i32_ptr(rec + 0x04u, slot.inParty);
    write_i32_ptr(rec + 0x08u, slot.charId);
    write_i32_ptr(rec + 0x20u, slot.level);
    write_i32_ptr(rec + 0x24u, slot.xp);
    write_i32_ptr(rec + 0x2Cu, slot.hp);
    write_i32_ptr(rec + 0x30u, slot.maxHp);
    write_i32_ptr(rec + 0x34u, slot.mp);
    write_i32_ptr(rec + 0x38u, slot.maxMp);
    write_i32_ptr(rec + 0x3Cu, slot.atk);
    write_i32_ptr(rec + 0x40u, slot.def);
    write_i32_ptr(rec + 0x44u, slot.mag);
    write_i32_ptr(rec + 0x48u, slot.spd);
    write_i32_ptr(rec + 0x4Cu, slot.luk);
    for (size_t s = 0; s < 5u; ++s) {
        write_i32_ptr(rec + 0x54u + s * 4u, slot.souls[s]);
    }
    for (size_t rs = 0; rs < 10u; ++rs) {
        write_i32_ptr(rec + 0x68u + rs * 4u, slot.resistances[rs]);
    }
    for (size_t e = 0; e < 3u; ++e) {
        write_i32_ptr(rec + 0x90u + e * 4u, slot.equippedItems[e]);
    }
    write_i32_ptr(rec + 0xA0u, slot.faction);
    write_i32_ptr(rec + 0xA8u, slot.soulPoints);
    std::memset(rec + 0xACu, 0, kPartyTechMaxSlots * 4u);
    const size_t nTech = std::min(slot.learnedTechs.size(), kPartyTechMaxSlots);
    for (size_t t = 0; t < nTech; ++t) {
        write_i32_ptr(rec + 0xACu + t * 4u, static_cast<int32_t>(slot.learnedTechs[t]));
    }
    return true;
}

std::vector<TsfPartySlot> CampaignState::party_slots() const {
    std::vector<TsfPartySlot> out;
    if (!is_loaded()) return out;
    out.reserve(kTsfPartySlots);
    for (size_t i = 0; i < kTsfPartySlots; ++i) {
        TsfPartySlot slot{};
        if (!read_party_slot(static_cast<int>(i), slot)) break;
        out.push_back(std::move(slot));
    }
    return out;
}

std::vector<int> CampaignState::active_party_slot_indices() const {
    std::vector<int> out;
    for (const auto& s : party_slots()) {
        if (s.slotIndex > 0 && s.inParty != 0 && s.charId >= 0) {
            out.push_back(s.slotIndex);
        }
    }
    return out;
}

EffectiveActorStats CampaignState::effective_stats(const TsfPartySlot& slot, const GameTables* tables) const {
    EffectiveActorStats eff{slot.atk, slot.def, slot.mag, slot.spd, slot.luk};
    if (!tables) return eff;
    for (int32_t itemId : slot.equippedItems) {
        if (itemId <= 0) continue;
        if (const Ail2Item* it = tables->find_item(static_cast<uint32_t>(itemId))) {
            eff.atk += it->atk;
            eff.def += it->def;
            eff.mag += it->mag;
            eff.spd += it->spd;
            eff.luk += it->luk;
        }
    }
    return eff;
}

int CampaignState::active_leader_char_id() const {
    for (const auto& s : party_slots()) {
        if (s.slotIndex > 0 && s.inParty != 0 && s.charId >= 0) {
            return s.charId;
        }
    }
    return 0;
}

bool CampaignState::has_party_member(int32_t charId) const {
    if (!is_loaded()) return false;
    for (const auto& s : party_slots()) {
        if (s.slotIndex > 0 && s.charId == charId && s.inParty != 0) {
            return true;
        }
    }
    return false;
}

bool CampaignState::add_party_member(int32_t charId) {
    if (!is_loaded()) return false;
    for (size_t i = 1u; i < kTsfPartySlots; ++i) {
        TsfPartySlot slot{};
        if (!read_party_slot(static_cast<int>(i), slot)) break;
        if (slot.charId == charId) {
            slot.inParty = 1;
            return write_party_slot(static_cast<int>(i), slot);
        }
    }
    return false;
}

bool CampaignState::remove_party_member(int32_t charId) {
    if (!is_loaded()) return false;
    for (size_t i = 1u; i < kTsfPartySlots; ++i) {
        TsfPartySlot slot{};
        if (!read_party_slot(static_cast<int>(i), slot)) break;
        if (slot.charId == charId) {
            slot.inParty = 0;
            return write_party_slot(static_cast<int>(i), slot);
        }
    }
    return false;
}

void CampaignState::heal_full_party() {
    if (!is_loaded()) return;
    for (size_t i = 1u; i < kTsfPartySlots; ++i) {
        TsfPartySlot slot{};
        if (!read_party_slot(static_cast<int>(i), slot)) break;
        if (slot.inParty != 0 && slot.charId >= 0) {
            slot.hp = slot.maxHp;
            slot.mp = slot.maxMp;
            write_party_slot(static_cast<int>(i), slot);
        }
    }
}

bool CampaignState::add_soul_points(int slotIdx, int32_t delta) {
    TsfPartySlot slot{};
    if (!read_party_slot(slotIdx, slot)) return false;
    slot.soulPoints = static_cast<int32_t>(std::max<int64_t>(0LL, static_cast<int64_t>(slot.soulPoints) + delta));
    return write_party_slot(slotIdx, slot);
}

bool CampaignState::allocate_soul_point(
    int slotIdx,
    int soulIdx,
    const GameTables* tables,
    std::vector<uint32_t>* outUnlockedTechs) {
    if (outUnlockedTechs) outUnlockedTechs->clear();
    if (soulIdx < 0 || soulIdx >= 5) return false;
    TsfPartySlot slot{};
    if (!read_party_slot(slotIdx, slot) || slot.soulPoints <= 0) return false;

    --slot.soulPoints;
    ++slot.souls[static_cast<size_t>(soulIdx)];
    if (tables) {
        const auto unlocked = tables->check_new_magictb_unlocks(
            slot.charId, slot.level, slot.souls, slot.learnedTechs);
        for (uint32_t tid : unlocked) {
            if (slot.learnedTechs.size() < kPartyTechMaxSlots) {
                slot.learnedTechs.push_back(tid);
                learn_magic(tid);
                if (outUnlockedTechs) outUnlockedTechs->push_back(tid);
            }
        }
    }
    return write_party_slot(slotIdx, slot);
}

bool CampaignState::use_consumable_on_party(uint32_t itemId, int targetSlotIdx, const GameTables& tables) {
    if (item_count(itemId) <= 0) return false;
    const Ail2Item* item = tables.find_item(itemId);
    if (!item || !item->is_consumable_heal()) return false;

    const auto apply_to_slot = [&](int sIdx) -> bool {
        TsfPartySlot s{};
        if (!read_party_slot(sIdx, s) || s.inParty == 0 || s.charId < 0) return false;
        const int32_t pct = std::max(0, item->healPct);
        const int32_t flat = std::max(0, item->healFlat);
        bool changed = false;
        if (item->healHpFlag == 100 && s.hp < s.maxHp) {
            const int32_t delta = std::max(flat, (s.maxHp * pct) / 100);
            s.hp = std::min(s.maxHp, s.hp + std::max(1, delta));
            changed = true;
        }
        if (item->healMpFlag == 100 && s.mp < s.maxMp) {
            const int32_t delta = std::max(flat, (s.maxMp * pct) / 100);
            s.mp = std::min(s.maxMp, s.mp + std::max(1, delta));
            changed = true;
        }
        if (changed) write_party_slot(sIdx, s);
        return changed;
    };

    bool anyApplied = false;
    if (item->allTargetFlag == 3) {
        for (int sIdx : active_party_slot_indices()) {
            anyApplied |= apply_to_slot(sIdx);
        }
    } else {
        anyApplied = apply_to_slot(targetSlotIdx);
    }

    if (anyApplied) {
        add_item(itemId, -1);
    }
    return anyApplied;
}

bool CampaignState::equip_item(int slotIdx, uint32_t itemId, const GameTables& tables) {
    if (itemId == 0u || item_count(itemId) <= 0) return false;
    const Ail2Item* item = tables.find_item(itemId);
    if (!item || !item->is_equipment()) return false;
    const int eqSlot = item->equip_slot();
    if (eqSlot < 0 || eqSlot >= 3) return false;

    TsfPartySlot s{};
    if (!read_party_slot(slotIdx, s) || s.charId < 0) return false;
    if (!tables.can_actor_equip(s.charId, s.faction, *item)) return false;

    const int32_t oldId = s.equippedItems[static_cast<size_t>(eqSlot)];
    if (oldId == static_cast<int32_t>(itemId)) return false;

    add_item(itemId, -1);
    if (oldId > 0) {
        add_item(static_cast<uint32_t>(oldId), 1);
    }
    s.equippedItems[static_cast<size_t>(eqSlot)] = static_cast<int32_t>(itemId);
    return write_party_slot(slotIdx, s);
}

bool CampaignState::unequip_item(int slotIdx, int equipSlot) {
    if (equipSlot < 0 || equipSlot >= 3) return false;
    TsfPartySlot s{};
    if (!read_party_slot(slotIdx, s)) return false;
    const int32_t oldId = s.equippedItems[static_cast<size_t>(equipSlot)];
    if (oldId <= 0) return false;

    s.equippedItems[static_cast<size_t>(equipSlot)] = 0;
    if (!write_party_slot(slotIdx, s)) return false;
    add_item(static_cast<uint32_t>(oldId), 1);
    return true;
}

int32_t CampaignState::get_var(uint32_t varId) const {
    if (!is_loaded() || varId == 0u) return 0;
    const size_t byteOff = kTsfVarsOffset + static_cast<size_t>(varId) * 2u;
    const size_t varsLimit = std::min(kTsfVarsEnd, m_raw.size());
    if (!range_within(byteOff, 2u, varsLimit)) return 0;
    int16_t val = 0;
    std::memcpy(&val, m_raw.data() + byteOff, 2u);
    return static_cast<int32_t>(val);
}

void CampaignState::set_var(uint32_t varId, int32_t val) {
    if (!is_loaded() || varId == 0u) return;
    const size_t byteOff = kTsfVarsOffset + static_cast<size_t>(varId) * 2u;
    const size_t varsLimit = std::min(kTsfVarsEnd, m_raw.size());
    if (!range_within(byteOff, 2u, varsLimit)) return;
    const int16_t clamped = static_cast<int16_t>(std::clamp<int32_t>(val, -32768, 32767));
    std::memcpy(m_raw.data() + byteOff, &clamped, 2u);
}

void CampaignState::add_var(uint32_t varId, int32_t delta) {
    set_var(varId, get_var(varId) + delta);
}

int32_t CampaignState::item_count(uint32_t itemId) const {
    if (!is_loaded() || itemId == 0u) return 0;
    const auto it = m_inventory.find(itemId);
    return (it != m_inventory.end()) ? it->second : 0;
}

void CampaignState::add_item(uint32_t itemId, int32_t delta) {
    if (!is_loaded() || itemId == 0u || delta == 0) return;
    const int32_t cur = item_count(itemId);
    const int32_t next = static_cast<int32_t>(std::clamp<int64_t>(
        static_cast<int64_t>(cur) + delta, 0LL, static_cast<int64_t>(INT32_MAX)));
    if (next > 0) {
        m_inventory[itemId] = next;
    } else {
        m_inventory.erase(itemId);
    }
    sync_inventory_to_raw();
}

std::vector<std::pair<uint32_t, int32_t>> CampaignState::owned_items() const {
    std::vector<std::pair<uint32_t, int32_t>> out;
    out.reserve(m_inventory.size());
    for (const auto& kv : m_inventory) {
        if (kv.first > 0u && kv.second > 0) {
            out.push_back(kv);
        }
    }
    return out;
}

void CampaignState::learn_magic(uint32_t techId) {
    if (techId == 0u) return;
    if (std::find(m_learnedSpells.begin(), m_learnedSpells.end(), techId) == m_learnedSpells.end()) {
        m_learnedSpells.push_back(techId);
    }
    TsfPartySlot leader{};
    if (read_party_slot(1, leader) &&
        std::find(leader.learnedTechs.begin(), leader.learnedTechs.end(), techId) == leader.learnedTechs.end() &&
        leader.learnedTechs.size() < kPartyTechMaxSlots) {
        leader.learnedTechs.push_back(techId);
        write_party_slot(1, leader);
    }
}

void CampaignState::forget_magic(uint32_t techId) {
    m_learnedSpells.erase(
        std::remove(m_learnedSpells.begin(), m_learnedSpells.end(), techId),
        m_learnedSpells.end());
    for (size_t i = 1u; i < kTsfPartySlots; ++i) {
        TsfPartySlot s{};
        if (!read_party_slot(static_cast<int>(i), s)) break;
        const size_t before = s.learnedTechs.size();
        s.learnedTechs.erase(
            std::remove(s.learnedTechs.begin(), s.learnedTechs.end(), techId),
            s.learnedTechs.end());
        if (s.learnedTechs.size() != before) {
            write_party_slot(static_cast<int>(i), s);
        }
    }
}

bool CampaignState::has_magic(uint32_t techId) const {
    return std::find(m_learnedSpells.begin(), m_learnedSpells.end(), techId) != m_learnedSpells.end();
}

void CampaignState::add_money(int32_t delta) {
    m_money = static_cast<int32_t>(std::clamp<int64_t>(
        static_cast<int64_t>(m_money) + delta, 0LL, static_cast<int64_t>(INT32_MAX)));
    if (is_loaded()) {
        std::memcpy(m_raw.data() + kTsfMoneyOffset, &m_money, 4u);
    }
}

void CampaignState::set_active_prompt_id(uint32_t promptId) {
    m_promptId = promptId;
    if (is_loaded()) {
        std::memcpy(m_raw.data() + kTsfPromptOffset, &m_promptId, 4u);
    }
}

void CampaignState::set_chapter_id(uint32_t chapterId) {
    m_chapterId = chapterId;
    if (is_loaded()) {
        std::memcpy(m_raw.data() + kTsfHeaderIntsOffset, &m_chapterId, 4u);
    }
}

std::string CampaignState::speaker_name(uint32_t speakerId) const {
    if (speakerId < m_namelist.entries.size()) {
        return m_namelist.entries[speakerId];
    }
    return {};
}

std::string CampaignState::prompt_text(uint32_t promptId) const {
    return m_promptlist.get_or_default(promptId);
}

} // namespace hsj
