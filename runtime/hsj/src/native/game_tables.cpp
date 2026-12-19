#include "game_tables.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace hsj {
namespace {

int32_t read_i32_le(const uint8_t* p) {
    int32_t v = 0;
    std::memcpy(&v, p, 4u);
    return v;
}

uint32_t read_u32_le(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, 4u);
    return v;
}

int16_t read_i16_le(const uint8_t* p) {
    int16_t v = 0;
    std::memcpy(&v, p, 2u);
    return v;
}

bool is_valid_utf8_bytes(const uint8_t* data, size_t len) {
    size_t i = 0;
    while (i < len) {
        const uint8_t b = data[i];
        if (b < 0x80u) {
            ++i;
            continue;
        }
        size_t need = 0;
        if ((b & 0xE0u) == 0xC0u) need = 2u;
        else if ((b & 0xF0u) == 0xE0u) need = 3u;
        else if ((b & 0xF8u) == 0xF0u) need = 4u;
        else return false;
        if (i + need > len) return false;
        for (size_t k = 1u; k < need; ++k) {
            if ((data[i + k] & 0xC0u) != 0x80u) return false;
        }
        i += need;
    }
    return true;
}

} // namespace

void GameTables::decrypt_enc_inplace(std::vector<uint8_t>& buf) {
    for (size_t i = 0; i < buf.size(); ++i) {
        buf[i] ^= static_cast<uint8_t>(i % 255u);
    }
}

std::string GameTables::decode_table_cstr(const uint8_t* ptr, size_t maxBytes) {
    if (!ptr || maxBytes == 0u) return {};
    size_t len = 0;
    while (len < maxBytes && ptr[len] != 0u) ++len;
    if (len == 0u) return {};
    bool asciiOnly = true;
    for (size_t i = 0; i < len; ++i) {
        if (ptr[i] >= 0x80u) {
            asciiOnly = false;
            break;
        }
    }
    if (asciiOnly) {
        return std::string(reinterpret_cast<const char*>(ptr), len);
    }
    const std::string cp950 = read_cstr_cp950_span(ptr, len);
    if (!cp950.empty()) {
        return cp950;
    }
    if (is_valid_utf8_bytes(ptr, len)) {
        return std::string(reinterpret_cast<const char*>(ptr), len);
    }
    return {};
}

bool GameTables::read_public_table(
    const Vfs& vfs,
    const std::string& datRel,
    const std::string& encRel,
    std::vector<uint8_t>& out) const {
    if (vfs.read_file(datRel, out) && !out.empty()) {
        return true;
    }
    if (vfs.read_file(encRel, out) && !out.empty()) {
        decrypt_enc_inplace(out);
        return true;
    }
    return false;
}

bool GameTables::load_from_vfs(const Vfs& vfs) {
    m_items.clear();
    m_actors.clear();
    m_skills.clear();
    m_magicTable.clear();
    m_levelupXp.clear();
    m_refinek = {};
    m_refinet.clear();
    m_shops.clear();
    m_battleBgs.clear();
    m_layoutGr.clear();
    m_layoutG.clear();
    m_layoutTeams.clear();
    m_enemyAis.clear();
    m_magiccons.clear();
    m_miscinfo = MiscinfoData{};

    std::vector<uint8_t> buf;
    if (!read_public_table(vfs, "public/Ail2.DAT", "public/Ail2.ENC", buf) || !parse_ail2(buf)) return false;
    if (!read_public_table(vfs, "public/Api.dat", "public/Api.enc", buf) || !parse_api(buf)) return false;
    if (!read_public_table(vfs, "public/Firttech.dat", "public/Firttech.enc", buf) || !parse_firttech(buf)) return false;
    if (!read_public_table(vfs, "public/Magictb.dat", "public/Magictb.enc", buf) || !parse_magictb(buf)) return false;
    if (!read_public_table(vfs, "public/Levelup.dat", "public/Levelup.enc", buf) || !parse_levelup(buf)) return false;
    if (!read_public_table(vfs, "public/Refinek.dat", "public/Refinek.enc", buf) || !parse_refinek(buf)) return false;
    if (!read_public_table(vfs, "public/Refinet.dat", "public/Refinet.enc", buf) || !parse_refinet(buf)) return false;
    if (!read_public_table(vfs, "public/Shopitem.dat", "public/Shopitem.ENC", buf) || !parse_shopitem(buf)) return false;
    if (!read_public_table(vfs, "public/BattleGB.dat", "public/Battlegb.enc", buf) || !parse_battlegb(buf)) return false;
    if (!read_public_table(vfs, "public/Layoutgr.dat", "public/Layoutgr.ENC", buf) || !parse_layout_groups(buf, m_layoutGr)) return false;
    if (!read_public_table(vfs, "public/Layoutg.dat", "public/Layoutg.ENC", buf) || !parse_layout_groups(buf, m_layoutG)) return false;
    if (!read_public_table(vfs, "public/LayoutTeam.dat", "public/LayoutTeam.ENC", buf) || !parse_layout_team(buf)) return false;
    if (!read_public_table(vfs, "public/Enemy_ai.dat", "public/Enemy_ai.ENC", buf) || !parse_enemy_ai(buf)) return false;
    if (!read_public_table(vfs, "public/Magiccon.dat", "public/Magiccon.enc", buf) || !parse_magiccon(buf)) return false;
    if (!read_public_table(vfs, "public/Miscinfo.dat", "public/Miscinfo.ENC", buf) || !parse_miscinfo(buf)) return false;
    return true;
}

bool GameTables::parse_ail2(const std::vector<uint8_t>& raw) {
    if (raw.size() < kAil2RecordSize || (raw.size() % kAil2RecordSize) != 0u) return false;
    const size_t n = raw.size() / kAil2RecordSize;
    m_items.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kAil2RecordSize;
        Ail2Item item{};
        item.id = static_cast<uint32_t>(i);
        item.name = decode_table_cstr(r + 0x000u, 20u);
        item.price = read_i32_le(r + 0x014u);
        item.category = read_i32_le(r + 0x018u);
        item.rank = read_i32_le(r + 0x024u);
        item.equipSubtype = read_i32_le(r + 0x034u);
        item.atk = read_i32_le(r + 0x038u);
        item.def = read_i32_le(r + 0x03Cu);
        item.mag = read_i32_le(r + 0x040u);
        item.spd = read_i32_le(r + 0x044u);
        item.luk = read_i32_le(r + 0x048u);
        item.crit = read_i32_le(r + 0x04Cu);
        item.effectKind = read_i32_le(r + 0x0ACu);
        item.allTargetFlag = read_i32_le(r + 0x0BCu);
        item.healPct = read_i32_le(r + 0x0C4u);
        item.healFlat = read_i32_le(r + 0x0D0u);
        item.healHpFlag = read_i32_le(r + 0x0D8u);
        item.healMpFlag = read_i32_le(r + 0x0DCu);
        item.desc = decode_table_cstr(r + 0x188u, 300u);
        for (size_t k = 0; k < 9u; ++k) {
            item.equipClasses[k] = read_u32_le(r + 0x34Eu + k * 4u);
        }
        item.equipClass = static_cast<int16_t>(item.equipClasses[0]);
        item.alchemyCat = read_i16_le(r + 0x372u);
        item.alchemyElem = read_i16_le(r + 0x376u);
        item.alchemyFlag = read_i16_le(r + 0x37Au);
        m_items[i] = std::move(item);
    }
    return true;
}

bool GameTables::parse_api(const std::vector<uint8_t>& raw) {
    if (raw.size() < kApiRecordSize || (raw.size() % kApiRecordSize) != 0u) return false;
    const size_t n = raw.size() / kApiRecordSize;
    m_actors.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kApiRecordSize;
        ApiActor a{};
        a.id = static_cast<uint32_t>(i);
        a.slotFlag = read_i32_le(r + 0x000u);
        a.inParty = read_i32_le(r + 0x004u);
        a.charId = read_i32_le(r + 0x008u);
        a.name = decode_table_cstr(r + 0x00Cu, 20u);
        a.level = read_i32_le(r + 0x020u);
        a.xp = read_i32_le(r + 0x024u);
        a.hp = read_i32_le(r + 0x02Cu);
        a.maxHp = read_i32_le(r + 0x030u);
        a.mp = read_i32_le(r + 0x034u);
        a.maxMp = read_i32_le(r + 0x038u);
        a.atk = read_i32_le(r + 0x03Cu);
        a.def = read_i32_le(r + 0x040u);
        a.mag = read_i32_le(r + 0x044u);
        a.spd = read_i32_le(r + 0x048u);
        a.luk = read_i32_le(r + 0x04Cu);
        for (size_t s = 0; s < 5u; ++s) {
            a.souls[s] = read_i32_le(r + 0x054u + s * 4u);
        }
        for (size_t rs = 0; rs < 10u; ++rs) {
            a.resistances[rs] = read_i32_le(r + 0x068u + rs * 4u);
        }
        for (size_t e = 0; e < 3u; ++e) {
            a.equippedItems[e] = read_i32_le(r + 0x090u + e * 4u);
        }
        a.faction = read_i32_le(r + 0x0A0u);
        a.soulPoints = read_i32_le(r + 0x0A8u);
        for (size_t off = 0x0ACu; off < 0x194u; off += 4u) {
            const int32_t tid = read_i32_le(r + off);
            if (tid > 0) {
                a.learnedTechs.push_back(static_cast<uint32_t>(tid));
            }
        }
        auto read_stem = [&](size_t off) {
            std::string s = decode_table_cstr(r + off, 10u);
            return (s == "NULL") ? std::string{} : s;
        };
        a.spriteStand = read_stem(0x288u);
        a.spriteUse = read_stem(0x292u);
        a.spriteHit = read_stem(0x2A6u);
        a.spriteDefend = read_stem(0x2BAu);
        a.spriteMove = read_stem(0x2CEu);
        a.spriteBack = read_stem(0x2D8u);
        a.spriteReady = read_stem(0x2E2u);
        a.spriteMagic = read_stem(0x2F6u);
        m_actors[i] = std::move(a);
    }
    return true;
}

bool GameTables::parse_firttech(const std::vector<uint8_t>& raw) {
    if (raw.size() < kFirttechRecordSize || (raw.size() % kFirttechRecordSize) != 0u) return false;
    const size_t n = raw.size() / kFirttechRecordSize;
    m_skills.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kFirttechRecordSize;
        FirttechSkill sk{};
        sk.id = static_cast<uint32_t>(i);
        sk.name = decode_table_cstr(r + 0x004u, 20u);
        sk.category = read_i32_le(r + 0x018u);
        sk.targetScope = read_i32_le(r + 0x01Cu);
        sk.areaType = read_i32_le(r + 0x024u);
        sk.mpCost = read_i32_le(r + 0x038u);
        sk.element = read_i32_le(r + 0x03Cu);
        sk.power = read_i32_le(r + 0x048u);
        sk.desc = decode_table_cstr(r + 0x17Cu, 108u);
        m_skills[i] = std::move(sk);
    }
    return true;
}

bool GameTables::parse_magictb(const std::vector<uint8_t>& raw) {
    if (raw.size() < kMagictbRecordSize) return false;
    const size_t n = raw.size() / kMagictbRecordSize;
    m_magicTable.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kMagictbRecordSize;
        MagictbEntry m{};
        m.apiActorId = read_u32_le(r + 0u);
        m.minLevel = read_u32_le(r + 4u);
        m.maxLevel = read_u32_le(r + 8u);
        for (size_t s = 0; s < 5u; ++s) {
            m.reqSouls[s] = read_u32_le(r + 12u + s * 4u);
        }
        m.techId = read_u32_le(r + 32u);
        m_magicTable[i] = m;
    }
    return true;
}

bool GameTables::parse_levelup(const std::vector<uint8_t>& raw) {
    if (raw.size() < 400u) return false;
    const size_t n = std::min<size_t>(100u, raw.size() / 4u);
    m_levelupXp.resize(n);
    for (size_t i = 0; i < n; ++i) {
        m_levelupXp[i] = read_u32_le(raw.data() + i * 4u);
    }
    return true;
}

bool GameTables::parse_refinek(const std::vector<uint8_t>& raw) {
    if (raw.size() < kRefinekDim * kRefinekDim * 4u) return false;
    for (size_t r = 0; r < kRefinekDim; ++r) {
        for (size_t c = 0; c < kRefinekDim; ++c) {
            m_refinek[r][c] = read_u32_le(raw.data() + (r * kRefinekDim + c) * 4u);
        }
    }
    return true;
}

bool GameTables::parse_refinet(const std::vector<uint8_t>& raw) {
    if (raw.size() < kRefinetRecordSize) return false;
    const size_t n = raw.size() / kRefinetRecordSize;
    m_refinet.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kRefinetRecordSize;
        m_refinet[i] = RefinetRecipe{read_u32_le(r + 0u), read_u32_le(r + 4u), read_u32_le(r + 8u)};
    }
    return true;
}

bool GameTables::parse_shopitem(const std::vector<uint8_t>& raw) {
    if (raw.size() < kShopitemRecordSize || (raw.size() % kShopitemRecordSize) != 0u) return false;
    const size_t n = raw.size() / kShopitemRecordSize;
    m_shops.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kShopitemRecordSize;
        ShopitemEntry s{};
        s.shopId = static_cast<uint32_t>(i);
        s.type = read_u32_le(r + 0x000u);
        const uint32_t cnt = std::min<uint32_t>(read_u32_le(r + 0x004u), static_cast<uint32_t>(kShopMaxSlots));
        s.count = cnt;
        s.itemIds.reserve(cnt);
        s.prices.reserve(cnt);
        for (uint32_t k = 0; k < cnt; ++k) {
            const uint32_t itemId = read_u32_le(r + 0x01Cu + static_cast<size_t>(k) * 4u);
            const uint32_t price = read_u32_le(r + 0x0E4u + static_cast<size_t>(k) * 4u);
            if (itemId > 0u) {
                s.itemIds.push_back(itemId);
                s.prices.push_back(price);
            }
        }
        s.count = static_cast<uint32_t>(s.itemIds.size());
        m_shops[i] = std::move(s);
    }
    return true;
}

const Ail2Item* GameTables::find_item(uint32_t itemId) const {
    if (itemId < m_items.size()) {
        return &m_items[itemId];
    }
    return nullptr;
}

const ApiActor* GameTables::find_actor(uint32_t actorId) const {
    if (actorId < m_actors.size()) {
        return &m_actors[actorId];
    }
    return nullptr;
}

std::string GameTables::actor_display_name(int32_t charId, const std::string& fallbackUtf8) const {
    if (charId >= 0) {
        for (size_t i = 1u; i < std::min<size_t>(m_actors.size(), 32u); ++i) {
            if (m_actors[i].charId == charId && !m_actors[i].name.empty()) {
                return m_actors[i].name;
            }
        }
    }
    const bool hasHighBytes = std::any_of(fallbackUtf8.begin(), fallbackUtf8.end(), [](unsigned char c) {
        return c >= 0x80u;
    });
    if (hasHighBytes) {
        return (charId >= 0) ? ("Hero #" + std::to_string(charId + 1)) : std::string("Companion");
    }
    return fallbackUtf8;
}

const FirttechSkill* GameTables::find_skill(uint32_t techId) const {
    if (techId < m_skills.size()) {
        return &m_skills[techId];
    }
    return nullptr;
}

const ShopitemEntry* GameTables::find_shop(uint32_t shopId) const {
    if (shopId < m_shops.size()) {
        return &m_shops[shopId];
    }
    return nullptr;
}

bool GameTables::parse_battlegb(const std::vector<uint8_t>& raw) {
    if (raw.size() < kBattlegbRecordSize || (raw.size() % kBattlegbRecordSize) != 0u) return false;
    const size_t n = raw.size() / kBattlegbRecordSize;
    m_battleBgs.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kBattlegbRecordSize;
        BattleGbEntry bg{};
        bg.id = static_cast<uint32_t>(i);
        bg.bgId = read_u32_le(r + 0x000u);
        bg.floorSf2 = decode_table_cstr(r + 0x004u, 20u);
        bg.name = decode_table_cstr(r + 0x018u, 32u);
        m_battleBgs[i] = std::move(bg);
    }
    return true;
}

bool GameTables::parse_layout_groups(const std::vector<uint8_t>& raw, std::vector<LayoutGroupEntry>& out) {
    if (raw.size() < kLayoutGroupRecordSize || (raw.size() % kLayoutGroupRecordSize) != 0u) return false;
    const size_t n = raw.size() / kLayoutGroupRecordSize;
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kLayoutGroupRecordSize;
        LayoutGroupEntry g{};
        g.id = static_cast<uint32_t>(i);
        g.teamCount = std::clamp(read_i32_le(r + 0x018u), 0, 10);
        for (size_t k = 0; k < 10u; ++k) {
            g.teamIds[k] = read_i32_le(r + 0x01Cu + k * 4u);
        }
        g.name = decode_table_cstr(r + 0x044u, 40u);
        g.modeFlag = read_i32_le(r + 0x06Cu);
        g.battleGbId = read_i32_le(r + 0x070u);
        g.encounterRate = read_i32_le(r + 0x09Cu);
        out[i] = std::move(g);
    }
    return true;
}

bool GameTables::parse_layout_team(const std::vector<uint8_t>& raw) {
    if (raw.size() < kLayoutGroupRecordSize || (raw.size() % kLayoutGroupRecordSize) != 0u) return false;
    const size_t n = raw.size() / kLayoutGroupRecordSize;
    m_layoutTeams.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kLayoutGroupRecordSize;
        LayoutTeamEntry t{};
        t.id = static_cast<uint32_t>(i);
        t.enemyCount = std::clamp(read_i32_le(r + 0x000u), 0, 8);
        for (size_t k = 0; k < 8u; ++k) {
            t.enemyApiIds[k] = read_i32_le(r + 0x004u + k * 4u);
            t.positions[k] = read_i32_le(r + 0x024u + k * 4u);
        }
        t.moneyReward = std::max(0, read_i32_le(r + 0x074u));
        t.soulPointsReward = std::max(0, read_i32_le(r + 0x078u));
        t.bossOrEscapeFlag = read_i32_le(r + 0x07Cu);
        for (size_t k = 0; k < 4u; ++k) {
            t.dropItemIds[k] = read_i32_le(r + 0x080u + k * 4u);
            t.dropRates[k] = read_i32_le(r + 0x090u + k * 4u);
        }
        m_layoutTeams[i] = t;
    }
    return true;
}

bool GameTables::parse_enemy_ai(const std::vector<uint8_t>& raw) {
    if (raw.size() < kEnemyAiRecordSize || (raw.size() % kEnemyAiRecordSize) != 0u) return false;
    const size_t n = raw.size() / kEnemyAiRecordSize;
    m_enemyAis.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kEnemyAiRecordSize;
        EnemyAiEntry e{};
        e.id = read_u32_le(r + 0x000u);
        e.name = decode_table_cstr(r + 0x004u, 20u);
        e.attackWeight = read_i32_le(r + 0x018u);
        e.skillWeight = read_i32_le(r + 0x01Cu);
        e.specialWeight = read_i32_le(r + 0x020u);
        m_enemyAis[i] = std::move(e);
    }
    return true;
}

bool GameTables::parse_magiccon(const std::vector<uint8_t>& raw) {
    if (raw.size() < kMagicconRecordSize || (raw.size() % kMagicconRecordSize) != 0u) return false;
    const size_t n = raw.size() / kMagicconRecordSize;
    m_magiccons.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* r = raw.data() + i * kMagicconRecordSize;
        MagicconEntry m{};
        m.id = read_u32_le(r + 0x000u);
        m.name = decode_table_cstr(r + 0x004u, 20u);
        for (size_t k = 0; k < 10u; ++k) {
            m.params[k] = read_i32_le(r + 0x018u + k * 4u);
        }
        m_magiccons[i] = std::move(m);
    }
    return true;
}

bool GameTables::parse_miscinfo(const std::vector<uint8_t>& raw) {
    if (raw.size() < kMiscinfoRecordSize) return false;
    m_miscinfo = MiscinfoData{};
    for (size_t i = 0; i < 5u; ++i) {
        m_miscinfo.stoneSf2s[i] = decode_table_cstr(raw.data() + 0x036u + i * 50u, 50u);
    }
    m_miscinfo.battleBgmCount = std::clamp(read_i32_le(raw.data() + 0x1F8u), 0, 8);
    for (int i = 0; i < m_miscinfo.battleBgmCount; ++i) {
        const size_t off = 0x1FCu + static_cast<size_t>(i) * 50u;
        if (off + 50u > raw.size()) break;
        std::string p = decode_table_cstr(raw.data() + off, 50u);
        if (!p.empty()) {
            m_miscinfo.battleBgmPaths.push_back(std::move(p));
        }
    }
    return true;
}

int GameTables::actor_equip_class(int32_t charId, int32_t faction) {
    if (charId >= 0 && charId <= 5) {
        return charId + 1;
    }
    if (charId == 6 || faction == 7) {
        return 1; // Awakened Yin Qianyang uses Sword class 1
    }
    if (faction >= 1 && faction <= 6) {
        return faction;
    }
    return 0;
}

bool GameTables::can_actor_equip(int32_t charId, int32_t faction, const Ail2Item& item) const {
    if (!item.is_equipment()) return false;
    return item.can_equip_class(actor_equip_class(charId, faction));
}

const BattleGbEntry* GameTables::find_battle_bg(uint32_t bgId) const {
    if (bgId < m_battleBgs.size()) return &m_battleBgs[bgId];
    return nullptr;
}

const LayoutGroupEntry* GameTables::find_layout_group(uint32_t encounterId) const {
    if (encounterId < m_layoutGr.size()) return &m_layoutGr[encounterId];
    return nullptr;
}

const LayoutTeamEntry* GameTables::find_layout_team(uint32_t teamId) const {
    if (teamId < m_layoutTeams.size()) return &m_layoutTeams[teamId];
    return nullptr;
}

const EnemyAiEntry* GameTables::find_enemy_ai(uint32_t aiId) const {
    if (aiId < m_enemyAis.size()) return &m_enemyAis[aiId];
    return nullptr;
}

const MagicconEntry* GameTables::find_magiccon(uint32_t id) const {
    if (id < m_magiccons.size()) return &m_magiccons[id];
    return nullptr;
}

ResolvedEncounter GameTables::resolve_encounter(uint32_t encounterId, uint32_t teamVariantSeed) const {
    ResolvedEncounter out{};
    out.encounterId = encounterId;

    const LayoutGroupEntry* grp = find_layout_group(encounterId);
    if ((!grp || grp->teamCount <= 0) && encounterId < m_layoutG.size() && m_layoutG[encounterId].teamCount > 0) {
        grp = &m_layoutG[encounterId];
    }
    if (!grp || grp->teamCount <= 0) return out;

    std::vector<uint32_t> validTeams;
    for (int i = 0; i < grp->teamCount && i < 10; ++i) {
        if (grp->teamIds[static_cast<size_t>(i)] > 0) {
            validTeams.push_back(static_cast<uint32_t>(grp->teamIds[static_cast<size_t>(i)]));
        }
    }
    if (validTeams.empty()) return out;

    const uint32_t teamId = validTeams[teamVariantSeed % static_cast<uint32_t>(validTeams.size())];
    const LayoutTeamEntry* team = find_layout_team(teamId);
    if (!team || team->enemyCount <= 0) return out;

    out.valid = true;
    out.teamId = teamId;
    out.battleGbId = static_cast<uint32_t>(std::max(0, grp->battleGbId));
    if (const BattleGbEntry* bg = find_battle_bg(out.battleGbId)) {
        out.arenaName = bg->name.empty() ? ("Arena #" + std::to_string(out.battleGbId)) : bg->name;
        out.floorSf2 = bg->floorSf2;
    }
    if (out.floorSf2.empty()) out.floorSf2 = "flr6001.sf2";
    if (out.arenaName.empty()) out.arenaName = "Battlefield";

    if (!m_miscinfo.battleBgmPaths.empty()) {
        out.bgmPath = m_miscinfo.battleBgmPaths[teamVariantSeed % m_miscinfo.battleBgmPaths.size()];
    } else {
        out.bgmPath = "Fight/Audio/Mp3/Music030.mp3";
    }

    // Story encounters (encounterId >= 100 or encounterRate == 0 && encounterId >= 50) disallow fleeing.
    out.canEscape = (grp->encounterRate > 0) || (encounterId < 50u);
    out.moneyReward = team->moneyReward;
    out.soulPointsReward = team->soulPointsReward;
    out.dropItemIds = team->dropItemIds;
    out.dropRates = team->dropRates;

    for (int i = 0; i < team->enemyCount && i < 8; ++i) {
        const int32_t eid = team->enemyApiIds[static_cast<size_t>(i)];
        if (eid > 0 && find_actor(static_cast<uint32_t>(eid)) != nullptr) {
            out.enemyApiIds.push_back(eid);
            out.enemyPositions.push_back(team->positions[static_cast<size_t>(i)]);
        }
    }
    if (out.enemyApiIds.empty()) {
        out.valid = false;
    }
    return out;
}

uint32_t GameTables::xp_for_level(int level) const {
    if (m_levelupXp.empty()) return 0u;
    if (level <= 1) return m_levelupXp[0];
    const size_t idx = std::min<size_t>(static_cast<size_t>(level - 1), m_levelupXp.size() - 1u);
    return m_levelupXp[idx];
}

uint32_t GameTables::resolve_alchemy(uint32_t itemA, uint32_t itemB) const {
    if (itemA == 0u || itemB == 0u) return 0u;

    // 1. Symmetric explicit recipe lookup in Refinet.dat
    for (const auto& r : m_refinet) {
        if (r.outId == 0u) continue;
        if ((r.inA == itemA && r.inB == itemB) || (r.inA == itemB && r.inB == itemA)) {
            if (const Ail2Item* outItem = find_item(r.outId); outItem && !outItem->name.empty()) {
                return r.outId;
            }
        }
    }

    // 2. Fallback 17x17 category matrix in Refinek.dat
    const Ail2Item* a = find_item(itemA);
    const Ail2Item* b = find_item(itemB);
    if (!a || !b) return 0u;
    if (a->alchemyCat <= 0 || a->alchemyCat >= static_cast<int16_t>(kRefinekDim) ||
        b->alchemyCat <= 0 || b->alchemyCat >= static_cast<int16_t>(kRefinekDim)) {
        return 0u;
    }

    const uint32_t outCat = m_refinek[static_cast<size_t>(a->alchemyCat)][static_cast<size_t>(b->alchemyCat)];
    if (outCat == 0u) return 0u;

    const int targetRank = std::max(1, (std::max(1, a->rank) + std::max(1, b->rank) + 1) / 2);
    const int targetElem = ((a->alchemyElem > 0 ? a->alchemyElem : 1) + (b->alchemyElem > 0 ? b->alchemyElem : 1)) % 8 + 1;

    uint32_t bestId = 0u;
    int bestScore = INT32_MAX;
    const size_t limit = std::min<size_t>(m_items.size(), 500u);
    for (size_t i = 1u; i < limit; ++i) {
        const Ail2Item& cand = m_items[i];
        if (cand.name.empty() || static_cast<uint32_t>(cand.alchemyCat) != outCat) continue;
        if (i == itemA || i == itemB) continue;
        const int candRank = (cand.rank > 0) ? cand.rank : targetRank;
        int score = std::abs(candRank - targetRank) * 100;
        if (outCat == 17u && cand.alchemyElem != targetElem) {
            score += 20;
        }
        if (cand.price <= 0) {
            score += 50;
        }
        if (score < bestScore) {
            bestScore = score;
            bestId = static_cast<uint32_t>(i);
        }
    }
    return bestId;
}

std::vector<uint32_t> GameTables::check_new_magictb_unlocks(
    int32_t charId,
    int32_t level,
    const std::array<int32_t, 5>& souls,
    const std::vector<uint32_t>& alreadyLearned) const {
    std::vector<uint32_t> unlocked;
    if (charId < 0) return unlocked;
    const uint32_t targetApiId = static_cast<uint32_t>(charId + 1);
    for (const auto& entry : m_magicTable) {
        if (entry.apiActorId != targetApiId || entry.techId == 0u) continue;
        if (level < static_cast<int32_t>(entry.minLevel)) continue;
        bool soulsOk = true;
        for (size_t s = 0; s < 5u; ++s) {
            if (souls[s] < static_cast<int32_t>(entry.reqSouls[s])) {
                soulsOk = false;
                break;
            }
        }
        if (!soulsOk) continue;
        if (std::find(alreadyLearned.begin(), alreadyLearned.end(), entry.techId) == alreadyLearned.end() &&
            std::find(unlocked.begin(), unlocked.end(), entry.techId) == unlocked.end()) {
            unlocked.push_back(entry.techId);
        }
    }
    return unlocked;
}

} // namespace hsj
