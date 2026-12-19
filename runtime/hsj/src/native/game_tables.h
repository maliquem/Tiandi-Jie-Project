#pragma once

#include "vfs.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hsj {

constexpr size_t kAil2RecordSize = 926u;
constexpr size_t kApiRecordSize = 848u;
constexpr size_t kFirttechRecordSize = 560u;
constexpr size_t kMagicconRecordSize = 64u;
constexpr size_t kBattlegbRecordSize = 94u;
constexpr size_t kEnemyAiRecordSize = 56u;
constexpr size_t kLayoutGroupRecordSize = 508u;
constexpr size_t kMagictbRecordSize = 36u;
constexpr size_t kMiscinfoRecordSize = 1054u;
constexpr size_t kRefinekDim = 17u;
constexpr size_t kRefinetRecordSize = 12u;
constexpr size_t kShopitemRecordSize = 648u;
constexpr size_t kShopMaxSlots = 50u;

struct Ail2Item {
    uint32_t id = 0;
    std::string name;
    std::string desc;
    int32_t price = 0;
    int32_t category = 0; // 0=consumable/mat, 1=weapon, 2=armor, 3=accessory, 4=key
    int32_t rank = 0;
    int32_t equipSubtype = 0;
    int32_t atk = 0;
    int32_t def = 0;
    int32_t mag = 0;
    int32_t spd = 0;
    int32_t luk = 0;
    int32_t crit = 0;
    int32_t effectKind = 0;
    int32_t allTargetFlag = 0; // 3 = all allies
    int32_t healPct = 0;
    int32_t healFlat = 0;
    int32_t healHpFlag = 0;
    int32_t healMpFlag = 0;
    int16_t equipClass = 0;
    std::array<uint32_t, 9> equipClasses{}; // allowed class IDs (+0x34E, 0-terminated)
    int16_t alchemyCat = 0;  // 0..17 (1..16 index Refinek; 17=alchemy stones)
    int16_t alchemyElem = 0; // 0..8
    int16_t alchemyFlag = 0;

    bool is_equipment() const { return category >= 1 && category <= 3; }
    bool is_consumable_heal() const {
        return category == 0 && (healPct > 0 || healFlat > 0) && (healHpFlag == 100 || healMpFlag == 100);
    }
    int equip_slot() const { return is_equipment() ? (category - 1) : -1; }
    bool can_equip_class(int actorEquipClass) const {
        if (!is_equipment()) return false;
        if (equipClasses[0] == 0u) return true;
        if (actorEquipClass <= 0) return false;
        for (uint32_t c : equipClasses) {
            if (c == 0u) break;
            if (c == static_cast<uint32_t>(actorEquipClass)) return true;
        }
        return false;
    }
};

struct ApiActor {
    uint32_t id = 0;
    int32_t slotFlag = 0;
    int32_t inParty = 0;
    int32_t charId = -1;
    std::string name;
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
    std::array<int32_t, 5> souls{};
    std::array<int32_t, 10> resistances{};
    std::array<int32_t, 3> equippedItems{};
    int32_t faction = 0;
    int32_t soulPoints = 0;
    std::vector<uint32_t> learnedTechs;

    // Combat sprite stems from +0x288..+0x308 ("NULL" or empty when absent).
    std::string spriteStand;
    std::string spriteUse;
    std::string spriteHit;
    std::string spriteDefend;
    std::string spriteMove;
    std::string spriteBack;
    std::string spriteReady;
    std::string spriteMagic;
};

struct FirttechSkill {
    uint32_t id = 0;
    std::string name;
    int32_t category = 0;    // 1=martial, 2=magic
    int32_t targetScope = 0; // 1=enemy, 2=ally
    int32_t areaType = 0;
    int32_t mpCost = 0;
    int32_t element = 0;     // +0x3C (1..9 elemental index into resistances[0..8], 0 or >=10 neutral)
    int32_t power = 0;
    std::string desc;
};

struct MagictbEntry {
    uint32_t apiActorId = 0;
    uint32_t minLevel = 0;
    uint32_t maxLevel = 0;
    std::array<uint32_t, 5> reqSouls{};
    uint32_t techId = 0;
};

struct RefinetRecipe {
    uint32_t inA = 0;
    uint32_t inB = 0;
    uint32_t outId = 0;
};

struct ShopitemEntry {
    uint32_t shopId = 0;
    uint32_t type = 0;
    uint32_t count = 0;
    std::vector<uint32_t> itemIds;
    std::vector<uint32_t> prices;
};

struct BattleGbEntry {
    uint32_t id = 0;
    uint32_t bgId = 0;
    std::string floorSf2;
    std::string name;
};

struct LayoutGroupEntry {
    uint32_t id = 0;
    int32_t teamCount = 0;
    std::array<int32_t, 10> teamIds{};
    std::string name;
    int32_t modeFlag = 0;
    int32_t battleGbId = 0;
    int32_t encounterRate = 0; // >0 for repeatable random encounters, 0 for story/boss
};

struct LayoutTeamEntry {
    uint32_t id = 0;
    int32_t enemyCount = 0;
    std::array<int32_t, 8> enemyApiIds{};
    std::array<int32_t, 8> positions{};
    int32_t moneyReward = 0;
    int32_t soulPointsReward = 0;
    int32_t bossOrEscapeFlag = 0;
    std::array<int32_t, 4> dropItemIds{};
    std::array<int32_t, 4> dropRates{};
};

struct EnemyAiEntry {
    uint32_t id = 0;
    std::string name;
    int32_t attackWeight = 0;
    int32_t skillWeight = 0;
    int32_t specialWeight = 0;
};

struct MagicconEntry {
    uint32_t id = 0;
    std::string name;
    std::array<int32_t, 10> params{};
};

struct MiscinfoData {
    std::array<std::string, 5> stoneSf2s;
    int32_t battleBgmCount = 0;
    std::vector<std::string> battleBgmPaths;
};

struct ResolvedEncounter {
    bool valid = false;
    uint32_t encounterId = 0;
    uint32_t teamId = 0;
    uint32_t battleGbId = 0;
    std::string arenaName;
    std::string floorSf2;
    std::string bgmPath;
    bool canEscape = true;
    int32_t moneyReward = 0;
    int32_t soulPointsReward = 0;
    std::vector<int32_t> enemyApiIds;
    std::vector<int32_t> enemyPositions;
    std::array<int32_t, 4> dropItemIds{};
    std::array<int32_t, 4> dropRates{};
};

// Loads and queries all Multimedia/public/* game tables (Ail2, Api, Firttech,
// Magictb, Levelup, Refinek, Refinet, Shopitem, BattleGB, Layoutgr, Layoutg,
// LayoutTeam, Enemy_ai, Magiccon, Miscinfo) via Vfs with .DAT -> .ENC fallback.
class GameTables {
public:
    bool load_from_vfs(const Vfs& vfs);
    bool is_loaded() const { return !m_items.empty() && !m_actors.empty() && !m_skills.empty(); }

    static void decrypt_enc_inplace(std::vector<uint8_t>& buf);
    static std::string decode_table_cstr(const uint8_t* ptr, size_t maxBytes);
    static int actor_equip_class(int32_t charId, int32_t faction);

    const std::vector<Ail2Item>& items() const { return m_items; }
    const std::vector<ApiActor>& actors() const { return m_actors; }
    const std::vector<FirttechSkill>& skills() const { return m_skills; }
    const std::vector<MagictbEntry>& magic_table() const { return m_magicTable; }
    const std::vector<uint32_t>& levelup_xp() const { return m_levelupXp; }
    const std::array<std::array<uint32_t, kRefinekDim>, kRefinekDim>& refine_matrix() const { return m_refinek; }
    const std::vector<RefinetRecipe>& refine_recipes() const { return m_refinet; }
    const std::vector<ShopitemEntry>& shops() const { return m_shops; }
    const std::vector<BattleGbEntry>& battle_bgs() const { return m_battleBgs; }
    const std::vector<LayoutGroupEntry>& layout_groups() const { return m_layoutGr; }
    const std::vector<LayoutGroupEntry>& layout_groups_alt() const { return m_layoutG; }
    const std::vector<LayoutTeamEntry>& layout_teams() const { return m_layoutTeams; }
    const std::vector<EnemyAiEntry>& enemy_ais() const { return m_enemyAis; }
    const std::vector<MagicconEntry>& magiccons() const { return m_magiccons; }
    const MiscinfoData& miscinfo() const { return m_miscinfo; }

    const Ail2Item* find_item(uint32_t itemId) const;
    const ApiActor* find_actor(uint32_t actorId) const;
    std::string actor_display_name(int32_t charId, const std::string& fallbackUtf8) const;
    const FirttechSkill* find_skill(uint32_t techId) const;
    const ShopitemEntry* find_shop(uint32_t shopId) const;
    const BattleGbEntry* find_battle_bg(uint32_t bgId) const;
    const LayoutGroupEntry* find_layout_group(uint32_t encounterId) const;
    const LayoutTeamEntry* find_layout_team(uint32_t teamId) const;
    const EnemyAiEntry* find_enemy_ai(uint32_t aiId) const;
    const MagicconEntry* find_magiccon(uint32_t id) const;
    bool can_actor_equip(int32_t charId, int32_t faction, const Ail2Item& item) const;
    ResolvedEncounter resolve_encounter(uint32_t encounterId, uint32_t teamVariantSeed = 0u) const;

    uint32_t xp_for_level(int level) const;
    uint32_t resolve_alchemy(uint32_t itemA, uint32_t itemB) const;
    std::vector<uint32_t> check_new_magictb_unlocks(
        int32_t charId,
        int32_t level,
        const std::array<int32_t, 5>& souls,
        const std::vector<uint32_t>& alreadyLearned) const;

private:
    bool read_public_table(const Vfs& vfs, const std::string& datRel, const std::string& encRel, std::vector<uint8_t>& out) const;
    bool parse_ail2(const std::vector<uint8_t>& raw);
    bool parse_api(const std::vector<uint8_t>& raw);
    bool parse_firttech(const std::vector<uint8_t>& raw);
    bool parse_magictb(const std::vector<uint8_t>& raw);
    bool parse_levelup(const std::vector<uint8_t>& raw);
    bool parse_refinek(const std::vector<uint8_t>& raw);
    bool parse_refinet(const std::vector<uint8_t>& raw);
    bool parse_shopitem(const std::vector<uint8_t>& raw);
    bool parse_battlegb(const std::vector<uint8_t>& raw);
    bool parse_layout_groups(const std::vector<uint8_t>& raw, std::vector<LayoutGroupEntry>& out);
    bool parse_layout_team(const std::vector<uint8_t>& raw);
    bool parse_enemy_ai(const std::vector<uint8_t>& raw);
    bool parse_magiccon(const std::vector<uint8_t>& raw);
    bool parse_miscinfo(const std::vector<uint8_t>& raw);

    std::vector<Ail2Item> m_items;
    std::vector<ApiActor> m_actors;
    std::vector<FirttechSkill> m_skills;
    std::vector<MagictbEntry> m_magicTable;
    std::vector<uint32_t> m_levelupXp;
    std::array<std::array<uint32_t, kRefinekDim>, kRefinekDim> m_refinek{};
    std::vector<RefinetRecipe> m_refinet;
    std::vector<ShopitemEntry> m_shops;
    std::vector<BattleGbEntry> m_battleBgs;
    std::vector<LayoutGroupEntry> m_layoutGr;
    std::vector<LayoutGroupEntry> m_layoutG;
    std::vector<LayoutTeamEntry> m_layoutTeams;
    std::vector<EnemyAiEntry> m_enemyAis;
    std::vector<MagicconEntry> m_magiccons;
    MiscinfoData m_miscinfo;
};

} // namespace hsj
