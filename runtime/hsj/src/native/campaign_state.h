#pragma once

#include "game_tables.h"
#include "vfs.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace hsj {

constexpr size_t kTsfMinSize = 0xE200u;
constexpr size_t kTsfTitleOffset = 0x0000u;
constexpr size_t kTsfHeaderIntsOffset = 0x0014u;
constexpr size_t kTsfInvBank0Offset = 0x002Cu;
constexpr size_t kTsfInvTabCount = 6u;
constexpr size_t kTsfInvTabMaxItems = 500u;
constexpr size_t kTsfInvTabStride = 0x0FA4u; // ids[500] (0x7D0) + counts[500] (0x7D0) + numItems (4 B)
constexpr size_t kTsfInventoryOffset = 0x3F00u;
constexpr size_t kTsfPartyOffset = 0xBC00u;
constexpr size_t kTsfPartySlots = 9u;
constexpr size_t kTsfPartyRecordSize = 848u;
constexpr size_t kTsfMoneyOffset = 0xE0A5u;
constexpr size_t kTsfPromptOffset = 0xE0A9u;
constexpr size_t kTsfMapSciOffset = 0xE0B1u;
constexpr size_t kTsfPosDirOffset = 0xE0E3u;
constexpr size_t kTsfVarsOffset = 0xE179u; // 0xE0B1 + 0xC8 (matches RPG.exe [eax + ecx*2 + 0xC8])
constexpr size_t kTsfVarsEnd = 0x1DF09u;
constexpr uint32_t kEveChoiceResultVarId = 999u; // 0x03E7

struct TsfPartySlot {
    int slotIndex = 0;
    int32_t activeFlag = 0;
    int32_t inParty = 0;
    int32_t charId = -1;
    std::string nameUtf8;
    int32_t level = 1;
    int32_t xp = 0;
    int32_t hp = 0;
    int32_t maxHp = 0;
    int32_t mp = 0;
    int32_t maxMp = 0;
    int32_t atk = 0;
    int32_t def = 0;
    int32_t mag = 0;
    int32_t spd = 0;
    int32_t luk = 0;
    std::array<int32_t, 5> souls{};       // Xun, Lie, Shen, Mo, Hun
    std::array<int32_t, 10> resistances{};
    std::array<int32_t, 3> equippedItems{}; // [0]=Weapon, [1]=Armor, [2]=Accessory
    int32_t faction = 0;
    int32_t soulPoints = 0;
    std::vector<uint32_t> learnedTechs;
};

struct EffectiveActorStats {
    int32_t atk = 0;
    int32_t def = 0;
    int32_t mag = 0;
    int32_t spd = 0;
    int32_t luk = 0;
};

struct LisTable {
    uint32_t version = 0;
    uint32_t glyphW = 0;
    uint32_t glyphH = 0;
    std::vector<std::string> entries;

    bool parse_bytes(const std::vector<uint8_t>& raw);
    bool load_from_vfs(const Vfs& vfs, const std::string& relPath);
    std::string get_or_default(size_t idx, const std::string& fallback = "") const;
};

// Holds the full in-memory .TSF campaign/save state (NewGame.TSF / Save01..10.TSF)
// plus localized Sys.DAT string tables (NAMELIST.LIS & PROMPT.LST).
class CampaignState {
public:
    bool load_from_bytes(const std::vector<uint8_t>& tsfBytes);
    bool load_from_vfs(const Vfs& vfs, const std::string& relPath = "Save/NewGame.TSF");
    bool load_sys_tables(const Vfs& vfs);
    bool save_to_disk(const std::string& gameRoot, int slotIdx, const std::string& titleLabelUtf8 = "");

    bool is_loaded() const { return m_raw.size() >= kTsfMinSize; }
    size_t raw_size() const { return m_raw.size(); }
    const std::vector<uint8_t>& raw_bytes() const { return m_raw; }

    std::string title_utf8() const;
    std::array<uint32_t, 6> header_ints() const;
    std::string initial_map_sci() const;
    std::string initial_map_stem() const;
    int32_t start_x() const { return m_startX; }
    int32_t start_y() const { return m_startY; }
    int32_t start_dir() const { return m_startDir; }

    void set_current_location(const std::string& mapSciPath, int32_t x, int32_t y, int32_t dir);

    std::vector<TsfPartySlot> party_slots() const;
    std::vector<int> active_party_slot_indices() const;
    bool read_party_slot(int slotIdx, TsfPartySlot& outSlot) const;
    bool write_party_slot(int slotIdx, const TsfPartySlot& slot);
    EffectiveActorStats effective_stats(const TsfPartySlot& slot, const GameTables* tables) const;

    int active_leader_char_id() const;
    bool has_party_member(int32_t charId) const;
    bool add_party_member(int32_t charId);
    bool remove_party_member(int32_t charId);
    void heal_full_party();

    bool add_soul_points(int slotIdx, int32_t delta);
    bool allocate_soul_point(
        int slotIdx,
        int soulIdx,
        const GameTables* tables,
        std::vector<uint32_t>* outUnlockedTechs = nullptr);
    bool use_consumable_on_party(uint32_t itemId, int targetSlotIdx, const GameTables& tables);
    bool equip_item(int slotIdx, uint32_t itemId, const GameTables& tables);
    bool unequip_item(int slotIdx, int equipSlot);

    // Reads/writes signed 16-bit engine variables/flags backed by 0xE179..0x1DF09.
    int32_t get_var(uint32_t varId) const;
    void set_var(uint32_t varId, int32_t val);
    void add_var(uint32_t varId, int32_t delta);

    // Inventory, spells, money, prompt, and chapter state.
    int32_t item_count(uint32_t itemId) const;
    void add_item(uint32_t itemId, int32_t delta);
    std::vector<std::pair<uint32_t, int32_t>> owned_items() const;
    void learn_magic(uint32_t techId);
    void forget_magic(uint32_t techId);
    bool has_magic(uint32_t techId) const;

    int32_t money() const { return m_money; }
    void add_money(int32_t delta);
    uint32_t active_prompt_id() const { return m_promptId; }
    void set_active_prompt_id(uint32_t promptId);
    uint32_t chapter_id() const { return m_chapterId; }
    void set_chapter_id(uint32_t chapterId);

    const LisTable& namelist() const { return m_namelist; }
    const LisTable& promptlist() const { return m_promptlist; }
    std::string speaker_name(uint32_t speakerId) const;
    std::string prompt_text(uint32_t promptId) const;

private:
    void load_inventory_from_raw();
    void sync_inventory_to_raw();
    void sync_learned_spells_from_raw();

    std::vector<uint8_t> m_raw;
    int32_t m_startX = -50;
    int32_t m_startY = -50;
    int32_t m_startDir = 2;
    int32_t m_money = 0;
    uint32_t m_promptId = 0;
    uint32_t m_chapterId = 1;

    std::map<uint32_t, int32_t> m_inventory;
    std::vector<uint32_t> m_learnedSpells;
    LisTable m_namelist;
    LisTable m_promptlist;
};

// Extracts lowercase map stem (e.g. "mp0309") from strings like "mp0309\\MPMP0309.SCI" or "MP0101".
std::string normalize_map_stem(const std::string& rawMapPathOrName);

} // namespace hsj
