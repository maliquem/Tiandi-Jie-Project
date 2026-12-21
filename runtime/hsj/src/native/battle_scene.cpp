#include "battle_scene.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace hsj {
namespace {

constexpr int kViewW = 640;
constexpr int kViewH = 480;
constexpr int kAtbMax = 1000;
constexpr int kCmdMenuX = 12;
constexpr int kCmdMenuY = 166;
constexpr int kCmdBtnW = 94;
constexpr int kCmdBtnH = 28;
constexpr int kSubListRows = 6;

bool hit_rect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

void fill_rect_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, uint16_t col) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(fbW, x + w);
    const int y1 = std::min(fbH, y + h);
    for (int py = y0; py < y1; ++py) {
        uint16_t* row = fb + static_cast<size_t>(py) * static_cast<size_t>(fbW);
        for (int px = x0; px < x1; ++px) {
            row[px] = col;
        }
    }
}

void blend_panel_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, SurfacePixelFormat fmt, int r8, int g8, int b8) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(fbW, x + w);
    const int y1 = std::min(fbH, y + h);
    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);
    const int fr = r8 >> 3;
    const int fg = is565 ? (g8 >> 2) : (g8 >> 3);
    const int fbCol = b8 >> 3;
    for (int py = y0; py < y1; ++py) {
        uint16_t* row = fb + static_cast<size_t>(py) * static_cast<size_t>(fbW);
        for (int px = x0; px < x1; ++px) {
            const uint16_t bg = row[px];
            if (is565) {
                const int nr = (((bg >> 11) & 0x1F) + fr * 3) / 4;
                const int ng = (((bg >> 5) & 0x3F) + fg * 3) / 4;
                const int nb = ((bg & 0x1F) + fbCol * 3) / 4;
                row[px] = static_cast<uint16_t>((nr << 11) | (ng << 5) | nb);
            } else {
                const int nr = (((bg >> 10) & 0x1F) + fr * 3) / 4;
                const int ng = (((bg >> 5) & 0x1F) + fg * 3) / 4;
                const int nb = ((bg & 0x1F) + fbCol * 3) / 4;
                row[px] = static_cast<uint16_t>((nr << 10) | (ng << 5) | nb);
            }
        }
    }
}

void draw_border_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, uint16_t col) {
    if (w <= 0 || h <= 0) return;
    auto put = [&](int px, int py) {
        if (px >= 0 && px < fbW && py >= 0 && py < fbH) {
            fb[static_cast<size_t>(py) * static_cast<size_t>(fbW) + static_cast<size_t>(px)] = col;
        }
    };
    for (int px = x; px < x + w; ++px) {
        put(px, y);
        put(px, y + h - 1);
    }
    for (int py = y; py < y + h; ++py) {
        put(x, py);
        put(x + w - 1, py);
    }
}

void draw_styled_box(
    uint16_t* fb, int fbW, int fbH, SurfacePixelFormat fmt,
    int x, int y, int w, int h, bool selected = false) {
    if (selected) {
        blend_panel_16(fb, fbW, fbH, x, y, w, h, fmt, 78, 44, 20);
        draw_border_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(246, 204, 114, fmt));
    } else {
        blend_panel_16(fb, fbW, fbH, x, y, w, h, fmt, 34, 20, 14);
        draw_border_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(156, 122, 72, fmt));
    }
}

void draw_bar_16(
    uint16_t* fb, int fbW, int fbH, SurfacePixelFormat fmt,
    int x, int y, int w, int h, int32_t cur, int32_t maxVal,
    uint8_t r8, uint8_t g8, uint8_t b8) {
    fill_rect_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(20, 16, 14, fmt));
    draw_border_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(122, 98, 66, fmt));
    if (maxVal > 0 && cur > 0 && w > 2 && h > 2) {
        const int innerW = w - 2;
        const int fillW = std::clamp(static_cast<int>((static_cast<int64_t>(cur) * innerW) / maxVal), 1, innerW);
        fill_rect_16(fb, fbW, fbH, x + 1, y + 1, fillW, h - 2, pack_rgb16(r8, g8, b8, fmt));
    }
}

std::string trim_to_width(const VwfFont& font, const std::string& text, int maxW, bool vwf) {
    if (!font.is_loaded() || font.measure_text_px(text, vwf, true) <= maxW) return text;
    std::string s = text;
    while (s.size() > 3u && font.measure_text_px(s + "...", vwf, true) > maxW) {
        s.pop_back();
    }
    return s + "...";
}

std::string extract_4digit_code(const std::string& stem) {
    std::string digits;
    for (char c : stem) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            digits.push_back(c);
        }
    }
    if (digits.size() >= 4u) return digits.substr(digits.size() - 4u);
    return {};
}

std::string normalize_bgm_entry(const std::string& miscPath) {
    if (miscPath.empty()) return "Fight/Audio/Mp3/Music030.mp3";
    std::string s = miscPath;
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    return s;
}

void compute_unit_visual_offset(const BattleUnit& u, int& outOx, int& outOy) {
    outOx = 0;
    outOy = 0;
    if (u.animTimer <= 0) return;
    if (u.animKind == BattleAnimKind::Attack) {
        const int dir = u.isAlly ? -1 : 1;
        const int mag = std::min(12, (u.animTimer > 7) ? ((16 - u.animTimer) * 3) : (u.animTimer * 2));
        outOx = dir * std::max(0, mag);
    } else if (u.animKind == BattleAnimKind::Hit) {
        const int dir = u.isAlly ? 1 : -1;
        outOx = dir * ((u.animTimer & 1) ? 4 : -3);
    }
}

} // namespace

void BattleScene::load_ui_sprites(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt) {
    // Bucket-B 4x eligible 2D art (ONLY ITF_0012 and ITF_0210 inside Fight/Itf)
    m_itf0012.load_from_vfs(vfs, "Fight/Itf/itf_0012.SF2", "", fmt, hdManifest);
    m_itf0210.load_from_vfs(vfs, "Fight/Itf/itf_0210.SF2", "", fmt, hdManifest);

    // Bucket-C 1x EN UI chrome (NEVER pass hdManifest)
    m_itf0020.load_from_vfs(vfs, "Fight/Itf/itf_0020.SF2", "", fmt, nullptr);
    m_itf0025.load_from_vfs(vfs, "Fight/Itf/itf_0025.SF2", "", fmt, nullptr);
    m_itf0053.load_from_vfs(vfs, "Fight/Itf/itf_0053.SF2", "", fmt, nullptr);
    m_itf0400.load_from_vfs(vfs, "Fight/Itf/itf_0400.SF2", "", fmt, nullptr);
}

bool BattleScene::init(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt, bool headless) {
    shutdown();
    m_fmt = fmt;
    m_hdManifest = hdManifest;
    m_headless = headless;
    load_ui_sprites(vfs, hdManifest, fmt);
    m_initialized = true;
    return true;
}

void BattleScene::reload_localized_assets(const Vfs& vfs, const BucketBManifest* hdManifest) {
    if (!m_initialized) return;
    m_hdManifest = hdManifest;
    load_ui_sprites(vfs, hdManifest, m_fmt);
}

void BattleScene::shutdown() {
    close();
    m_floorSprite.reset();
    m_initialized = false;
}

void BattleScene::close() {
    m_phase = BattlePhase::Inactive;
    m_subMenu = BattleSubMenu::Main;
    m_result = BattleResult::None;
    m_allies.clear();
    m_enemies.clear();
    m_floatNums.clear();
    m_victory = BattleVictorySummary{};
    m_bannerText.clear();
    m_actionPauseTicks = 0;
}

std::shared_ptr<Sf2Sprite> BattleScene::load_combat_sf2_1x(const Vfs& vfs, const std::string& relPath, const std::string& datRel) {
    if (relPath.empty()) return nullptr;
    auto sp = std::make_shared<Sf2Sprite>();
    // Strictly pass nullptr for hdManifest: 0% upscale on Bucket C combat assets.
    if (sp->load_from_vfs(vfs, relPath, datRel, m_fmt, nullptr) && sp->frame_count() > 0u) {
        return sp;
    }
    return nullptr;
}

BattleActorSprites BattleScene::load_actor_sprites(const Vfs& vfs, const ApiActor* api, int32_t fallbackCharId) {
    BattleActorSprites out{};
    std::string stnStem = api ? api->spriteStand : std::string{};
    if (stnStem.empty() && fallbackCharId >= 0) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "STN%04d", (fallbackCharId + 1) * 10);
        stnStem = buf;
    }
    std::string code = extract_4digit_code(stnStem);
    if (code.empty() && api && api->id > 0u) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%04u", static_cast<unsigned>(api->id * 10u));
        code = buf;
    }

    auto try_stem = [&](const std::string& stem, const std::string& folder, const std::string& dat) -> std::shared_ptr<Sf2Sprite> {
        if (stem.empty()) return nullptr;
        auto sp = load_combat_sf2_1x(vfs, stem + ".SF2", dat);
        if (!sp) {
            sp = load_combat_sf2_1x(vfs, "Fight/" + folder + "/" + stem + ".SF2", "");
        }
        return sp;
    };

    out.idle = try_stem(stnStem, "Stn", "Fight/stndir.DAT");
    if (!out.idle && !code.empty()) {
        out.idle = try_stem("STN" + code, "Stn", "Fight/stndir.DAT");
    }
    if (!out.idle && api && !api->spriteBack.empty()) {
        out.idle = try_stem(api->spriteBack, "Bak", "Fight/bakdir.DAT");
    }
    if (!out.idle) {
        out.idle = try_stem("STN0010", "Stn", "Fight/stndir.DAT");
    }

    if (!code.empty()) {
        out.attack = try_stem("ATT" + code, "Att", "Fight/attdir.DAT");
    }
    if (!out.attack && api && !api->spriteReady.empty()) {
        out.attack = try_stem(api->spriteReady, "Red", "Fight/reddir.DAT");
    }
    if (!out.attack && api && !api->spriteMagic.empty()) {
        out.attack = try_stem(api->spriteMagic, "Mag", "Fight/magdir.DAT");
    }

    out.hit = try_stem(api ? api->spriteHit : std::string{}, "Hit", "Fight/hitdir.DAT");
    out.defend = try_stem(api ? api->spriteDefend : std::string{}, "Def", "Fight/defdir.DAT");
    if (!code.empty()) {
        out.victory = try_stem("END" + code, "End", "Fight/enddir.DAT");
    }
    return out;
}

bool BattleScene::start_encounter(
    uint32_t encounterId,
    const Vfs& vfs,
    CampaignState& campaign,
    const GameTables& tables,
    BassAudio& audio,
    bool allowEscapeOverride) {
    close();
    m_rngState = 0x5A17C0DEu ^ (encounterId * 2654435761u);

    m_encounter = tables.resolve_encounter(encounterId, 0u);
    if (!m_encounter.valid) {
        // Safe fallback to Layoutgr[1] (Wuxin Cave) if an invalid encounterId is requested.
        m_encounter = tables.resolve_encounter(1u, 0u);
        if (!m_encounter.valid) return false;
    }
    if (!allowEscapeOverride) {
        m_encounter.canEscape = false;
    }

    // 1. Load 1x floor backdrop (Bucket C, never upscaled)
    m_floorSprite = load_combat_sf2_1x(vfs, "Fight/flr/" + m_encounter.floorSf2, "");
    if (!m_floorSprite) {
        m_floorSprite = load_combat_sf2_1x(vfs, "Fight/flr/flr6001.sf2", "");
    }

    // 2. Build active party units (right side of 640x480 stage)
    static constexpr int kAllyCoords[6][2] = {
        {472, 236}, {524, 274}, {430, 294}, {486, 320}, {546, 230}, {410, 250}
    };
    const auto activeSlots = campaign.active_party_slot_indices();
    for (size_t i = 0; i < activeSlots.size() && m_allies.size() < 4u; ++i) {
        TsfPartySlot slot{};
        if (!campaign.read_party_slot(activeSlots[i], slot)) continue;
        const EffectiveActorStats eff = campaign.effective_stats(slot, &tables);
        const ApiActor* api = tables.find_actor(static_cast<uint32_t>(std::max(1, slot.charId + 1)));

        BattleUnit u{};
        u.isAlly = true;
        u.campaignSlotIdx = activeSlots[i];
        u.apiId = api ? api->id : static_cast<uint32_t>(std::max(1, slot.charId + 1));
        u.charId = slot.charId;
        u.name = tables.actor_display_name(slot.charId, slot.nameUtf8);
        u.level = std::max(1, slot.level);
        u.maxHp = std::max(1, slot.maxHp);
        u.hp = std::clamp(slot.hp, 1, u.maxHp);
        u.maxMp = std::max(0, slot.maxMp);
        u.mp = std::clamp(slot.mp, 0, u.maxMp);
        u.atk = std::max(1, eff.atk);
        u.def = std::max(1, eff.def);
        u.mag = std::max(1, eff.mag);
        u.spd = std::max(1, eff.spd);
        u.luk = std::max(0, eff.luk);
        for (int32_t eqId : slot.equippedItems) {
            if (eqId > 0) {
                if (const Ail2Item* it = tables.find_item(static_cast<uint32_t>(eqId))) {
                    u.critBonus += std::max(0, it->crit);
                }
            }
        }
        u.resistances = slot.resistances;
        u.learnedTechs = slot.learnedTechs;
        u.footX = kAllyCoords[m_allies.size()][0];
        u.footY = kAllyCoords[m_allies.size()][1];
        u.atbGauge = 350 + static_cast<int>(m_allies.size()) * 90;
        u.prevAtbGauge = u.atbGauge;
        u.sprites = load_actor_sprites(vfs, api, slot.charId);
        m_allies.push_back(std::move(u));
    }
    if (m_allies.empty()) return false;

    // 3. Build enemy units (left side of 640x480 stage, clear of x=12..106 command menu)
    static constexpr int kEnemySlots[8][2] = {
        {222, 232}, {162, 252}, {252, 286}, {182, 306},
        {148, 206}, {206, 198}, {148, 276}, {238, 326}
    };
    std::array<bool, 8> slotUsed{};
    for (size_t i = 0; i < m_encounter.enemyApiIds.size() && i < 8u; ++i) {
        const uint32_t eid = static_cast<uint32_t>(m_encounter.enemyApiIds[i]);
        const ApiActor* api = tables.find_actor(eid);
        if (!api) continue;

        int posIdx = std::clamp(m_encounter.enemyPositions[i], 0, 7);
        while (slotUsed[static_cast<size_t>(posIdx)]) {
            posIdx = (posIdx + 1) % 8;
        }
        slotUsed[static_cast<size_t>(posIdx)] = true;

        BattleUnit u{};
        u.isAlly = false;
        u.apiId = eid;
        u.charId = api->charId;
        u.name = api->name.empty() ? ("Enemy #" + std::to_string(eid)) : api->name;
        u.level = std::max(1, api->level);
        u.maxHp = std::max(1, api->maxHp > 0 ? api->maxHp : api->hp);
        u.hp = std::max(1, api->hp > 0 ? api->hp : u.maxHp);
        u.maxMp = std::max(0, api->maxMp);
        u.mp = std::clamp(api->mp, 0, u.maxMp);
        u.atk = std::max(1, api->atk);
        u.def = std::max(1, api->def);
        u.mag = std::max(1, api->mag);
        u.spd = std::max(1, api->spd);
        u.luk = std::max(0, api->luk);
        u.xpValue = std::max(0, api->xp);
        u.resistances = api->resistances;
        u.learnedTechs = api->learnedTechs;
        u.footX = kEnemySlots[static_cast<size_t>(posIdx)][0];
        u.footY = kEnemySlots[static_cast<size_t>(posIdx)][1];
        u.atbGauge = 180 + static_cast<int>(i) * 75;
        u.prevAtbGauge = u.atbGauge;
        u.sprites = load_actor_sprites(vfs, api, -1);
        m_enemies.push_back(std::move(u));
    }
    if (m_enemies.empty()) return false;

    m_phase = BattlePhase::ActiveTick;
    m_subMenu = BattleSubMenu::Main;
    m_result = BattleResult::None;
    m_activeAllyIdx = 0;
    m_cmdCursor = 0;
    m_subCursor = 0;
    m_subScroll = 0;
    m_targetCursor = 0;
    m_animTick = 0;
    m_bannerText = "Battle Start: " + m_encounter.arenaName;

    if (!m_headless) {
        const std::string bgm = normalize_bgm_entry(m_encounter.bgmPath);
        if (!audio.play_bgm_from_vfs(vfs, bgm, true)) {
            audio.play_bgm_from_vfs(vfs, "30.MP3", true);
        }
    }
    return true;
}

uint32_t BattleScene::next_rand() {
    m_rngState = m_rngState * 1664525u + 1013904223u;
    return (m_rngState >> 16) & 0x7FFFu;
}

int BattleScene::first_living_unit(const std::vector<BattleUnit>& units) {
    for (size_t i = 0; i < units.size(); ++i) {
        if (units[i].is_alive()) return static_cast<int>(i);
    }
    return -1;
}

int BattleScene::next_living_unit(const std::vector<BattleUnit>& units, int cur, int delta) const {
    if (units.empty()) return 0;
    const int n = static_cast<int>(units.size());
    for (int step = 1; step <= n; ++step) {
        const int idx = ((cur + delta * step) % n + n) % n;
        if (units[static_cast<size_t>(idx)].is_alive()) return idx;
    }
    return std::clamp(cur, 0, n - 1);
}

std::vector<BattleScene::SkillEntry> BattleScene::build_active_ally_skills(const GameTables& tables) const {
    std::vector<SkillEntry> out;
    if (m_activeAllyIdx < 0 || static_cast<size_t>(m_activeAllyIdx) >= m_allies.size()) return out;
    const BattleUnit& actor = m_allies[static_cast<size_t>(m_activeAllyIdx)];
    for (uint32_t tid : actor.learnedTechs) {
        const FirttechSkill* sk = tables.find_skill(tid);
        if (!sk || sk->name.empty()) continue;
        SkillEntry se{};
        se.id = tid;
        se.name = sk->name;
        se.mpCost = std::max(0, sk->mpCost);
        se.targetScope = sk->targetScope;
        se.areaType = sk->areaType;
        se.usable = (actor.mp >= se.mpCost);
        out.push_back(std::move(se));
    }
    return out;
}

std::vector<BattleScene::ItemEntry> BattleScene::build_usable_items(const CampaignState& campaign, const GameTables& tables) const {
    std::vector<ItemEntry> out;
    for (const auto& kv : campaign.owned_items()) {
        const Ail2Item* it = tables.find_item(kv.first);
        if (!it || it->name.empty() || !it->is_consumable_heal()) continue;
        out.push_back(ItemEntry{kv.first, it->name, kv.second, it->allTargetFlag == 3});
    }
    return out;
}

void BattleScene::spawn_float_number(int x, int y, std::string text, uint8_t r, uint8_t g, uint8_t b, int ticksLeft) {
    BattleFloatingNumber fn{};
    fn.x = x;
    fn.y = y;
    fn.prevY = y;
    fn.text = std::move(text);
    fn.r = r;
    fn.g = g;
    fn.b = b;
    fn.ticksLeft = ticksLeft;
    m_floatNums.push_back(std::move(fn));
}

void BattleScene::apply_attack(
    BattleUnit& attacker,
    BattleUnit& target,
    bool isSkill,
    const FirttechSkill* skill,
    const GameTables& tables) {
    if (!target.is_alive()) return;

    int32_t baseAtk = attacker.atk * 2;
    int32_t baseDef = target.def;
    if (isSkill && skill) {
        const int32_t stat = (skill->category == 2) ? attacker.mag : attacker.atk;
        baseAtk = stat * 2 + std::max(20, skill->power);
        baseDef = (skill->category == 2) ? (target.def / 2) : target.def;
    }

    int32_t dmg = std::max(1, baseAtk - baseDef);
    const int32_t rollPct = 92 + static_cast<int32_t>(next_rand() % 17u); // 92..108%
    dmg = (dmg * rollPct) / 100;

    if (isSkill && skill) {
        if (skill->element >= 1 && skill->element <= 9) {
            const int32_t resist = std::clamp(target.resistances[static_cast<size_t>(skill->element - 1)], 0, 200);
            if (resist == 0) {
                dmg = 0;
            } else {
                dmg = std::max(1, (dmg * resist) / 100);
            }
        }
        if (const MagicconEntry* mc = tables.find_magiccon(skill->id)) {
            if (!mc->name.empty()) {
                target.statusName = mc->name;
                target.statusTurns = 3;
            }
        }
    }

    const bool isCrit = ((next_rand() % 100u) < static_cast<uint32_t>(std::clamp(attacker.luk + attacker.critBonus, 2, 45)));
    if (isCrit && dmg > 0) {
        dmg = (dmg * 3) / 2;
    }
    if (target.defending && dmg > 0) {
        dmg = std::max(1, dmg / 2);
    }

    target.hp = std::max(0, target.hp - dmg);
    target.animKind = BattleAnimKind::Hit;
    target.animTimer = 10;
    target.prevOffsetX = target.currOffsetX;
    target.prevOffsetY = target.currOffsetY;
    compute_unit_visual_offset(target, target.currOffsetX, target.currOffsetY);

    char numBuf[32];
    if (dmg == 0) {
        std::snprintf(numBuf, sizeof(numBuf), "GUARD");
    } else if (isCrit) {
        std::snprintf(numBuf, sizeof(numBuf), "-%d!", dmg);
    } else {
        std::snprintf(numBuf, sizeof(numBuf), "-%d", dmg);
    }
    spawn_float_number(
        target.footX - 14, target.footY - 76, numBuf,
        255u,
        isCrit ? static_cast<uint8_t>(220) : static_cast<uint8_t>(110),
        isCrit ? static_cast<uint8_t>(80) : static_cast<uint8_t>(96),
        22);
}

void BattleScene::apply_heal_skill(BattleUnit& caster, const FirttechSkill& skill) {
    const int32_t amount = std::max(25, caster.mag + skill.power);
    auto heal_one = [&](BattleUnit& ally) {
        if (!ally.is_alive()) return;
        const int32_t before = ally.hp;
        ally.hp = std::min(ally.maxHp, ally.hp + amount);
        const int32_t gained = std::max(1, ally.hp - before);
        spawn_float_number(ally.footX - 16, ally.footY - 76, "+" + std::to_string(gained), 120, 245, 140, 22);
    };
    if (skill.areaType >= 2) {
        for (auto& a : m_allies) heal_one(a);
    } else {
        const int tidx = std::clamp(m_targetCursor, 0, static_cast<int>(m_allies.size()) - 1);
        heal_one(m_allies[static_cast<size_t>(tidx)]);
    }
}

void BattleScene::finalize_victory(CampaignState& campaign, const GameTables& tables) {
    if (m_victory.committed) return;
    m_victory.committed = true;

    int32_t sumXp = 0;
    for (const auto& e : m_enemies) {
        sumXp += std::max(0, e.xpValue);
    }
    if (sumXp == 0) sumXp = 10 * static_cast<int32_t>(m_enemies.size());
    m_victory.totalXp = sumXp;
    m_victory.moneyGained = std::max(0, m_encounter.moneyReward);
    m_victory.soulPointsGained = std::max(0, m_encounter.soulPointsReward);

    campaign.add_money(m_victory.moneyGained);
    for (size_t d = 0; d < 4u; ++d) {
        const int32_t iid = m_encounter.dropItemIds[d];
        const int32_t rate = m_encounter.dropRates[d];
        if (iid <= 0 || rate <= 0) continue;
        if (static_cast<int32_t>(next_rand() % 100u) < rate) {
            campaign.add_item(static_cast<uint32_t>(iid), 1);
            if (const Ail2Item* it = tables.find_item(static_cast<uint32_t>(iid))) {
                if (!it->name.empty()) m_victory.dropNames.push_back(it->name);
            }
        }
    }

    for (auto& ally : m_allies) {
        ally.animKind = BattleAnimKind::Victory;
        ally.animTimer = 60;
        TsfPartySlot slot{};
        if (!campaign.read_party_slot(ally.campaignSlotIdx, slot)) continue;

        slot.hp = std::clamp(ally.hp > 0 ? ally.hp : 1, 1, std::max(1, slot.maxHp));
        slot.mp = std::clamp(ally.mp, 0, std::max(0, slot.maxMp));
        slot.xp += sumXp;
        slot.soulPoints += m_victory.soulPointsGained;

        int levelsGained = 0;
        std::vector<std::string> newSkillNames;
        while (slot.level < 99) {
            const uint32_t nextXp = tables.xp_for_level(slot.level + 1);
            if (nextXp == 0u || static_cast<uint32_t>(slot.xp) < nextXp) break;
            ++slot.level;
            ++levelsGained;
            slot.maxHp += 18 + slot.level * 2;
            slot.maxMp += 5 + (slot.level / 2);
            slot.atk += 3;
            slot.def += 2;
            slot.mag += 2;
            slot.spd += 1;
            slot.luk += 1;
            slot.soulPoints += 3;
            slot.hp = slot.maxHp;
            slot.mp = slot.maxMp;

            const auto unlocked = tables.check_new_magictb_unlocks(
                slot.charId, slot.level, slot.souls, slot.learnedTechs);
            for (uint32_t tid : unlocked) {
                if (slot.learnedTechs.size() < 58u) {
                    slot.learnedTechs.push_back(tid);
                    campaign.learn_magic(tid);
                    if (const FirttechSkill* sk = tables.find_skill(tid)) {
                        if (!sk->name.empty()) newSkillNames.push_back(sk->name);
                    }
                }
            }
        }
        campaign.write_party_slot(ally.campaignSlotIdx, slot);
        if (levelsGained > 0) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "%s -> Lv.%d", ally.name.c_str(), slot.level);
            m_victory.levelUpLines.push_back(buf);
            if (!newSkillNames.empty()) {
                m_victory.levelUpLines.push_back("  + Skill: " + newSkillNames[0]);
            }
        }
    }
}

void BattleScene::check_battle_end(CampaignState& campaign, const GameTables& tables) {
    if (first_living_unit(m_enemies) < 0) {
        finalize_victory(campaign, tables);
        m_phase = BattlePhase::VictoryPanel;
        m_result = BattleResult::Victory;
        m_bannerText = "Victory!";
        return;
    }
    if (first_living_unit(m_allies) < 0) {
        m_phase = BattlePhase::Defeat;
        m_result = BattleResult::Defeat;
        m_bannerText = "Party Defeated...";
    }
}

void BattleScene::execute_ally_command(
    CampaignState& campaign,
    const GameTables& tables,
    BassAudio& audio,
    const Vfs& vfs) {
    if (m_activeAllyIdx < 0 || static_cast<size_t>(m_activeAllyIdx) >= m_allies.size()) return;
    BattleUnit& actor = m_allies[static_cast<size_t>(m_activeAllyIdx)];
    actor.defending = false;
    actor.atbGauge = 0;
    actor.prevAtbGauge = 0;

    if (m_pendingKind == PendingActionKind::Attack) {
        const int tidx = std::clamp(m_targetCursor, 0, static_cast<int>(m_enemies.size()) - 1);
        BattleUnit& tgt = m_enemies[static_cast<size_t>(tidx)];
        actor.animKind = BattleAnimKind::Attack;
        actor.animTimer = 14;
        actor.prevOffsetX = actor.currOffsetX;
        actor.prevOffsetY = actor.currOffsetY;
        compute_unit_visual_offset(actor, actor.currOffsetX, actor.currOffsetY);
        apply_attack(actor, tgt, false, nullptr, tables);
        m_bannerText = actor.name + " attacks " + tgt.name + "!";
        if (!m_headless) audio.play_sfx_from_vfs(vfs, "Fight/Audio/wav0000.wav");
    } else if (m_pendingKind == PendingActionKind::Skill) {
        const FirttechSkill* sk = tables.find_skill(m_pendingActionId);
        if (sk && actor.mp >= std::max(0, sk->mpCost)) {
            actor.mp -= std::max(0, sk->mpCost);
            actor.animKind = BattleAnimKind::Attack;
            actor.animTimer = 16;
            actor.prevOffsetX = actor.currOffsetX;
            actor.prevOffsetY = actor.currOffsetY;
            compute_unit_visual_offset(actor, actor.currOffsetX, actor.currOffsetY);
            m_bannerText = actor.name + " uses " + sk->name + "!";
            if (sk->targetScope == 2) {
                apply_heal_skill(actor, *sk);
            } else if (sk->areaType >= 2) {
                for (auto& e : m_enemies) {
                    if (e.is_alive()) apply_attack(actor, e, true, sk, tables);
                }
            } else {
                const int tidx = std::clamp(m_targetCursor, 0, static_cast<int>(m_enemies.size()) - 1);
                apply_attack(actor, m_enemies[static_cast<size_t>(tidx)], true, sk, tables);
            }
            if (!m_headless) audio.play_sfx_from_vfs(vfs, "Fight/Audio/wav0001.wav");
        }
    } else if (m_pendingKind == PendingActionKind::Item) {
        const Ail2Item* it = tables.find_item(m_pendingActionId);
        if (it && campaign.item_count(m_pendingActionId) > 0) {
            campaign.add_item(m_pendingActionId, -1);
            auto heal_ally = [&](BattleUnit& ally) {
                if (!ally.is_alive()) return;
                const int32_t pct = std::max(0, it->healPct);
                const int32_t flat = std::max(0, it->healFlat);
                if (it->healHpFlag == 100) {
                    const int32_t delta = std::max(1, std::max(flat, (ally.maxHp * pct) / 100));
                    ally.hp = std::min(ally.maxHp, ally.hp + delta);
                    spawn_float_number(ally.footX - 16, ally.footY - 76, "+" + std::to_string(delta) + " HP", 120, 245, 140, 22);
                }
                if (it->healMpFlag == 100) {
                    const int32_t delta = std::max(1, std::max(flat, (ally.maxMp * pct) / 100));
                    ally.mp = std::min(ally.maxMp, ally.mp + delta);
                }
            };
            if (it->allTargetFlag == 3) {
                for (auto& a : m_allies) heal_ally(a);
            } else {
                const int tidx = std::clamp(m_targetCursor, 0, static_cast<int>(m_allies.size()) - 1);
                heal_ally(m_allies[static_cast<size_t>(tidx)]);
            }
            m_bannerText = actor.name + " uses " + it->name + "!";
        }
    }

    m_subMenu = BattleSubMenu::Main;
    m_phase = BattlePhase::AnimAction;
    m_actionPauseTicks = 14;
}

void BattleScene::execute_enemy_turn(size_t enemyIdx, const GameTables& tables, BassAudio& audio, const Vfs& vfs) {
    if (enemyIdx >= m_enemies.size()) return;
    BattleUnit& enemy = m_enemies[enemyIdx];
    if (!enemy.is_alive()) return;

    enemy.defending = false;
    if (enemy.statusTurns > 0 && --enemy.statusTurns == 0) enemy.statusName.clear();
    enemy.atbGauge = 0;

    std::vector<int> livingAllies;
    for (size_t i = 0; i < m_allies.size(); ++i) {
        if (m_allies[i].is_alive()) livingAllies.push_back(static_cast<int>(i));
    }
    if (livingAllies.empty()) return;

    const EnemyAiEntry* ai = tables.find_enemy_ai(enemy.apiId);
    const int atkW = ai ? std::max(0, ai->attackWeight) : 80;
    const int skillW = ai ? std::max(0, ai->skillWeight) : 20;
    const int totalW = std::max(1, atkW + skillW + (ai ? std::max(0, ai->specialWeight) : 0));
    const int roll = static_cast<int>(next_rand() % static_cast<uint32_t>(totalW));

    const FirttechSkill* chosenSkill = nullptr;
    if (roll >= atkW && roll < atkW + skillW && !enemy.learnedTechs.empty()) {
        for (uint32_t tid : enemy.learnedTechs) {
            const FirttechSkill* sk = tables.find_skill(tid);
            if (sk && !sk->name.empty() && enemy.mp >= std::max(0, sk->mpCost)) {
                chosenSkill = sk;
                break;
            }
        }
    }

    if (chosenSkill) {
        enemy.mp -= std::max(0, chosenSkill->mpCost);
        enemy.animKind = BattleAnimKind::Attack;
        enemy.animTimer = 14;
        compute_unit_visual_offset(enemy, enemy.currOffsetX, enemy.currOffsetY);
        m_bannerText = enemy.name + " casts " + chosenSkill->name + "!";
        if (chosenSkill->areaType >= 2) {
            for (int aIdx : livingAllies) {
                apply_attack(enemy, m_allies[static_cast<size_t>(aIdx)], true, chosenSkill, tables);
            }
        } else {
            const int tgtIdx = livingAllies[next_rand() % livingAllies.size()];
            apply_attack(enemy, m_allies[static_cast<size_t>(tgtIdx)], true, chosenSkill, tables);
        }
    } else if (ai && ai->specialWeight > 0 && roll >= atkW + skillW) {
        enemy.defending = true;
        enemy.animKind = BattleAnimKind::Defend;
        enemy.animTimer = 14;
        compute_unit_visual_offset(enemy, enemy.currOffsetX, enemy.currOffsetY);
        m_bannerText = enemy.name + " braces in defense.";
    } else {
        const int tgtIdx = livingAllies[next_rand() % livingAllies.size()];
        BattleUnit& tgt = m_allies[static_cast<size_t>(tgtIdx)];
        enemy.animKind = BattleAnimKind::Attack;
        enemy.animTimer = 14;
        compute_unit_visual_offset(enemy, enemy.currOffsetX, enemy.currOffsetY);
        apply_attack(enemy, tgt, false, nullptr, tables);
        m_bannerText = enemy.name + " attacks " + tgt.name + "!";
        if (!m_headless) audio.play_sfx_from_vfs(vfs, "Fight/Audio/wav0000.wav");
    }

    m_phase = BattlePhase::AnimAction;
    m_actionPauseTicks = 14;
}

void BattleScene::step_tick_25hz(CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs) {
    if (m_phase == BattlePhase::Inactive) return;
    ++m_animTick;

    auto tick_unit_anims = [](std::vector<BattleUnit>& list) {
        for (auto& u : list) {
            u.prevAtbGauge = u.atbGauge;
            u.prevOffsetX = u.currOffsetX;
            u.prevOffsetY = u.currOffsetY;
            if (u.animTimer > 0) {
                --u.animTimer;
                if (u.animTimer == 0 && u.animKind != BattleAnimKind::Victory) {
                    u.animKind = u.defending ? BattleAnimKind::Defend : BattleAnimKind::Idle;
                }
            }
            compute_unit_visual_offset(u, u.currOffsetX, u.currOffsetY);
        }
    };
    tick_unit_anims(m_allies);
    tick_unit_anims(m_enemies);

    for (auto it = m_floatNums.begin(); it != m_floatNums.end();) {
        it->prevY = it->y;
        --it->ticksLeft;
        it->y -= 1;
        if (it->ticksLeft <= 0) it = m_floatNums.erase(it);
        else ++it;
    }

    if (m_phase == BattlePhase::AnimAction) {
        if (m_actionPauseTicks > 0) {
            --m_actionPauseTicks;
            return;
        }
        check_battle_end(campaign, tables);
        if (m_phase == BattlePhase::AnimAction) {
            m_phase = BattlePhase::ActiveTick;
        }
        return;
    }

    if (m_phase != BattlePhase::ActiveTick) return;

    // Advance ATB gauges by SPD
    for (size_t i = 0; i < m_allies.size(); ++i) {
        auto& a = m_allies[i];
        if (!a.is_alive()) continue;
        a.atbGauge = std::min(kAtbMax, a.atbGauge + std::max(8, a.spd));
        if (a.atbGauge >= kAtbMax) {
            m_activeAllyIdx = static_cast<int>(i);
            m_phase = BattlePhase::CommandMenu;
            m_subMenu = BattleSubMenu::Main;
            m_cmdCursor = 0;
            m_subCursor = 0;
            m_subScroll = 0;
            a.defending = false;
            if (a.statusTurns > 0 && --a.statusTurns == 0) a.statusName.clear();
            m_bannerText = a.name + "'s turn!";
            return;
        }
    }

    for (size_t i = 0; i < m_enemies.size(); ++i) {
        auto& e = m_enemies[i];
        if (!e.is_alive()) continue;
        e.atbGauge = std::min(kAtbMax, e.atbGauge + std::max(6, e.spd));
        if (e.atbGauge >= kAtbMax) {
            execute_enemy_turn(i, tables, audio, vfs);
            return;
        }
    }
}

void BattleScene::render_actor_sprite(
    const BattleUnit& u,
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    bool flipX,
    float alpha) {
    if (!u.is_alive()) return;
    std::shared_ptr<Sf2Sprite> sp = u.sprites.idle;
    if (u.animKind == BattleAnimKind::Attack && u.sprites.attack) sp = u.sprites.attack;
    else if (u.animKind == BattleAnimKind::Hit && u.sprites.hit) sp = u.sprites.hit;
    else if (u.animKind == BattleAnimKind::Defend && u.sprites.defend) sp = u.sprites.defend;
    else if (u.animKind == BattleAnimKind::Victory && u.sprites.victory) sp = u.sprites.victory;
    if (!sp || sp->frame_count() == 0u) return;

    const int visOffX = lerp_i32(u.prevOffsetX, u.currOffsetX, alpha);
    const int visOffY = lerp_i32(u.prevOffsetY, u.currOffsetY, alpha);

    // SF2 anim[0] is empty sentinel; anim[1..N-1] carry real poses/keyframes with durationTicks.
    uint32_t totalDuration = 0u;
    for (uint32_t ai = 1u; ai < sp->anim_count(); ++ai) {
        const Sf2AnimRecord* ar = sp->get_anim(ai);
        if (ar && !ar->subframes.empty()) {
            totalDuration += std::max<uint32_t>(1u, ar->durationTicks);
        }
    }

    if (totalDuration > 0u) {
        const uint32_t targetTick = m_animTick % totalDuration;
        uint32_t animIdx = 1u;
        uint32_t accum = 0u;
        for (uint32_t ai = 1u; ai < sp->anim_count(); ++ai) {
            const Sf2AnimRecord* ar = sp->get_anim(ai);
            if (ar && !ar->subframes.empty()) {
                const uint32_t dur = std::max<uint32_t>(1u, ar->durationTicks);
                if (targetTick < accum + dur) {
                    animIdx = ai;
                    break;
                }
                accum += dur;
            }
        }
        const Sf2AnimRecord* ar = sp->get_anim(animIdx);
        const int anchorX = ar->bboxX + ar->bboxW / 2;
        const int anchorY = ar->bboxY + ar->bboxH;
        const int offX = u.footX - anchorX + visOffX;
        const int offY = u.footY - anchorY + visOffY;
        sp->blit_anim(animIdx, offX, offY, fb16, fbW, fbH, fmt, 32, false, nullptr, flipX);
    } else {
        const uint32_t fIdx = (m_animTick / 4u) % sp->frame_count();
        const Sf2DecodedFrame* fr = sp->get_frame(fIdx);
        const int pw = fr ? fr->pixelW : sp->canvas_width();
        const int ph = fr ? fr->pixelH : sp->canvas_height();
        sp->blit_to_fb(fIdx, u.footX - pw / 2 + visOffX, u.footY - ph + visOffY, fb16, fbW, fbH, fmt, 32, false, nullptr, flipX);
    }
}

void BattleScene::render_party_hud(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    bool vwfEnabled,
    bool hdEnabled,
    std::vector<HdQuadDraw>* outHdQuads,
    float alpha) {
    const auto colTitle = std::array<uint8_t, 3>{248, 224, 152};
    const auto colBody = std::array<uint8_t, 3>{240, 232, 212};
    const auto colMuted = std::array<uint8_t, 3>{170, 162, 144};

    draw_styled_box(fb16, fbW, fbH, fmt, 6, 342, 628, 132, false);

    int portAllyIdx = std::max(0, first_living_unit(m_allies));
    if (m_phase == BattlePhase::CommandMenu && m_activeAllyIdx >= 0 &&
        static_cast<size_t>(m_activeAllyIdx) < m_allies.size()) {
        portAllyIdx = m_activeAllyIdx;
    }
    const int rawPortraitId = (m_allies[static_cast<size_t>(portAllyIdx)].charId == 6)
        ? 0
        : m_allies[static_cast<size_t>(portAllyIdx)].charId;
    const int portraitFrame = std::clamp(rawPortraitId, 0, 5);
    draw_border_16(fb16, fbW, fbH, 12, 350, 104, 114, pack_rgb16(188, 150, 88, fmt));
    m_itf0012.blit_to_fb(static_cast<uint32_t>(portraitFrame), 14, 352, fb16, fbW, fbH, fmt, 32, hdEnabled, outHdQuads);

    const int cardsX = 124;
    const int cardCount = std::max(1, std::min(4, static_cast<int>(m_allies.size())));
    const int cardW = 124;
    for (int i = 0; i < cardCount; ++i) {
        const auto& a = m_allies[static_cast<size_t>(i)];
        const int cx = cardsX + i * (cardW + 4);
        const bool isTurn = (m_phase == BattlePhase::CommandMenu && m_activeAllyIdx == i);
        draw_styled_box(fb16, fbW, fbH, fmt, cx, 350, cardW, 116, isTurn);

        const int nameplateId = (a.charId == 6) ? 0 : a.charId;
        if (m_itf0053.frame_count() >= 6u && nameplateId >= 0 && nameplateId < 6) {
            m_itf0053.blit_to_fb(static_cast<uint32_t>(nameplateId), cx + 6, 354, fb16, fbW, fbH, fmt, 32, false, nullptr);
        } else if (font.is_loaded()) {
            font.draw_text(fb16, fbW, fbH, fmt, cx + 8, 354, trim_to_width(font, a.name, cardW - 14, vwfEnabled),
                           vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
        }
        if (!font.is_loaded()) continue;

        char hpBuf[32], mpBuf[32];
        std::snprintf(hpBuf, sizeof(hpBuf), "HP %d/%d", a.hp, a.maxHp);
        std::snprintf(mpBuf, sizeof(mpBuf), "MP %d/%d", a.mp, a.maxMp);
        const auto& hpCol = a.is_alive() ? colBody : colMuted;
        font.draw_text(fb16, fbW, fbH, fmt, cx + 8, 376, hpBuf, vwfEnabled, true, hpCol[0], hpCol[1], hpCol[2], true);
        draw_bar_16(fb16, fbW, fbH, fmt, cx + 8, 395, cardW - 16, 7, a.hp, a.maxHp, 76, 206, 108);
        font.draw_text(fb16, fbW, fbH, fmt, cx + 8, 405, mpBuf, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
        draw_bar_16(fb16, fbW, fbH, fmt, cx + 8, 424, cardW - 16, 7, a.mp, a.maxMp, 78, 152, 232);
        const std::string atbLabel = (a.statusTurns > 0 && !a.statusName.empty())
            ? ("ATB [" + a.statusName.substr(0, 6) + "]")
            : (a.defending ? "ATB [DEF]" : "ATB");
        font.draw_text(fb16, fbW, fbH, fmt, cx + 8, 434, atbLabel, vwfEnabled, true,
                       colMuted[0], colMuted[1], colMuted[2], true);
        const int interpAtb = lerp_i32(a.prevAtbGauge, a.atbGauge, alpha);
        draw_bar_16(fb16, fbW, fbH, fmt, cx + 8, 452, cardW - 16, 7, interpAtb, kAtbMax, 240, 198, 86);
    }
}

void BattleScene::render_command_ui(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    const CampaignState& campaign,
    const GameTables& tables,
    bool vwfEnabled) {
    const auto colTitle = std::array<uint8_t, 3>{248, 224, 152};
    const auto colBody = std::array<uint8_t, 3>{240, 232, 212};
    const auto colMuted = std::array<uint8_t, 3>{170, 162, 144};
    const auto colAccent = std::array<uint8_t, 3>{156, 232, 172};

    if (m_itf0025.frame_count() >= 6u) {
        const uint32_t cmdFrame = (m_subMenu == BattleSubMenu::Main) ? static_cast<uint32_t>(m_cmdCursor + 1) : 0u;
        m_itf0025.blit_to_fb(cmdFrame, kCmdMenuX, kCmdMenuY, fb16, fbW, fbH, fmt, 32, false, nullptr);
    } else {
        static constexpr const char* kCmdLabels[5] = {"Attack", "Items", "Skills", "Defend", "Flee"};
        draw_styled_box(fb16, fbW, fbH, fmt, kCmdMenuX, kCmdMenuY, 96, 146, false);
        for (int c = 0; c < 5; ++c) {
            draw_styled_box(fb16, fbW, fbH, fmt, kCmdMenuX + 6, kCmdMenuY + 6 + c * 27, 84, 24, m_cmdCursor == c);
            if (font.is_loaded()) {
                font.draw_text(fb16, fbW, fbH, fmt, kCmdMenuX + 14, kCmdMenuY + 9 + c * 27,
                               kCmdLabels[c], vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            }
        }
    }

    if (m_subMenu != BattleSubMenu::SkillList && m_subMenu != BattleSubMenu::ItemList) return;
    draw_styled_box(fb16, fbW, fbH, fmt, 128, 126, 290, 208, false);
    if (m_itf0020.frame_count() > 0u) {
        m_itf0020.blit_to_fb(0u, 424, 72, fb16, fbW, fbH, fmt, 32, false, nullptr);
    }
    if (!font.is_loaded()) return;

    const bool isSkills = (m_subMenu == BattleSubMenu::SkillList);
    font.draw_text(fb16, fbW, fbH, fmt, 138, 132,
                   isSkills ? "SELECT SKILL (Enter / Click)" : "SELECT ITEM (Enter / Click)",
                   vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);

    if (isSkills) {
        const auto skills = build_active_ally_skills(tables);
        if (skills.empty()) {
            font.draw_text(fb16, fbW, fbH, fmt, 142, 166, "No skills learned yet.",
                           vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
            return;
        }
        for (int r = 0; r < kSubListRows && m_subScroll + r < static_cast<int>(skills.size()); ++r) {
            const int idx = m_subScroll + r;
            const auto& sk = skills[static_cast<size_t>(idx)];
            const int ry = 158 + r * 28;
            draw_styled_box(fb16, fbW, fbH, fmt, 136, ry, 274, 25, idx == m_subCursor);
            const auto& c = sk.usable ? colBody : colMuted;
            font.draw_text(fb16, fbW, fbH, fmt, 142, ry + 3, trim_to_width(font, sk.name, 198, vwfEnabled),
                           vwfEnabled, true, c[0], c[1], c[2], true);
            char mpBuf[20];
            std::snprintf(mpBuf, sizeof(mpBuf), "%d MP", sk.mpCost);
            font.draw_text(fb16, fbW, fbH, fmt, 350, ry + 3, mpBuf,
                           vwfEnabled, true, colAccent[0], colAccent[1], colAccent[2], true);
        }
    } else {
        const auto items = build_usable_items(campaign, tables);
        if (items.empty()) {
            font.draw_text(fb16, fbW, fbH, fmt, 142, 166, "No healing items in inventory.",
                           vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
            return;
        }
        for (int r = 0; r < kSubListRows && m_subScroll + r < static_cast<int>(items.size()); ++r) {
            const int idx = m_subScroll + r;
            const auto& it = items[static_cast<size_t>(idx)];
            const int ry = 158 + r * 28;
            draw_styled_box(fb16, fbW, fbH, fmt, 136, ry, 274, 25, idx == m_subCursor);
            font.draw_text(fb16, fbW, fbH, fmt, 142, ry + 3, trim_to_width(font, it.name, 206, vwfEnabled),
                           vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            char qtyBuf[20];
            std::snprintf(qtyBuf, sizeof(qtyBuf), "x%d", it.qty);
            font.draw_text(fb16, fbW, fbH, fmt, 368, ry + 3, qtyBuf,
                           vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
        }
    }
}

void BattleScene::render_victory_panel(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    bool vwfEnabled) {
    const auto colTitle = std::array<uint8_t, 3>{248, 224, 152};
    const auto colBody = std::array<uint8_t, 3>{240, 232, 212};
    const auto colMuted = std::array<uint8_t, 3>{170, 162, 144};
    const auto colAccent = std::array<uint8_t, 3>{156, 232, 172};

    blend_panel_16(fb16, fbW, fbH, 76, 76, 488, 268, fmt, 20, 14, 12);
    draw_border_16(fb16, fbW, fbH, 76, 76, 488, 268, pack_rgb16(246, 204, 114, fmt));
    if (m_itf0400.frame_count() > 0u) {
        m_itf0400.blit_to_fb(0u, 88, 80, fb16, fbW, fbH, fmt, 32, false, nullptr);
    }
    draw_styled_box(fb16, fbW, fbH, fmt, 262, 86, 292, 248, false);
    if (!font.is_loaded()) return;

    font.draw_text(fb16, fbW, fbH, fmt, 274, 96, "BATTLE VICTORY!", vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "EXP Gained:   +%d", m_victory.totalXp);
    font.draw_text(fb16, fbW, fbH, fmt, 274, 124, buf, vwfEnabled, true, colAccent[0], colAccent[1], colAccent[2], true);
    std::snprintf(buf, sizeof(buf), "Gold Gained:  +%d G", m_victory.moneyGained);
    font.draw_text(fb16, fbW, fbH, fmt, 274, 146, buf, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
    std::snprintf(buf, sizeof(buf), "Soul Points:  +%d", m_victory.soulPointsGained);
    font.draw_text(fb16, fbW, fbH, fmt, 274, 168, buf, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);

    int yLine = 192;
    if (!m_victory.dropNames.empty()) {
        font.draw_text(fb16, fbW, fbH, fmt, 274, yLine,
                       trim_to_width(font, "Drops: " + m_victory.dropNames[0], 268, vwfEnabled),
                       vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
        yLine += 20;
    }
    for (size_t i = 0; i < m_victory.levelUpLines.size() && yLine < 292; ++i) {
        font.draw_text(fb16, fbW, fbH, fmt, 274, yLine,
                       trim_to_width(font, m_victory.levelUpLines[i], 268, vwfEnabled),
                       vwfEnabled, true, 148, 240, 255, true);
        yLine += 20;
    }
    font.draw_text(fb16, fbW, fbH, fmt, 274, 306, "Press Enter / Click to continue",
                   vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
}

void BattleScene::render(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    const CampaignState& campaign,
    const GameTables& tables,
    bool vwfEnabled,
    bool hdEnabled,
    std::vector<HdQuadDraw>* outHdQuads,
    float alpha) {
    if (m_phase == BattlePhase::Inactive || !fb16 || fbW < kViewW || fbH < kViewH) return;

    std::fill(fb16, fb16 + static_cast<size_t>(fbW) * static_cast<size_t>(fbH), 0u);

    if (m_floorSprite && m_floorSprite->frame_count() > 0u) {
        const Sf2DecodedFrame* ff = m_floorSprite->get_frame(0u);
        const int fw = ff ? ff->pixelW : m_floorSprite->canvas_width();
        const int fh = ff ? ff->pixelH : m_floorSprite->canvas_height();
        m_floorSprite->blit_to_fb(0u, (kViewW - fw) / 2, (kViewH - fh) / 2, fb16, fbW, fbH, fmt, 32, false, nullptr);
    }

    if (m_itf0210.frame_count() > 0u) {
        m_itf0210.blit_to_fb(m_animTick % m_itf0210.frame_count(), 0, 0, fb16, fbW, fbH, fmt, 32, hdEnabled, outHdQuads);
    }

    const auto colTitle = std::array<uint8_t, 3>{248, 224, 152};
    const auto colBody = std::array<uint8_t, 3>{240, 232, 212};
    draw_styled_box(fb16, fbW, fbH, fmt, 138, 8, 494, 28, false);
    if (font.is_loaded()) {
        char hdr[128];
        std::snprintf(hdr, sizeof(hdr), "BATTLE: %s [%s]",
                      m_encounter.arenaName.c_str(),
                      m_encounter.canEscape ? "Escapable" : "Story Fight");
        font.draw_text(fb16, fbW, fbH, fmt, 148, 12, trim_to_width(font, hdr, 474, vwfEnabled),
                       vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);

        if (!m_bannerText.empty()) {
            draw_styled_box(fb16, fbW, fbH, fmt, 138, 40, 494, 24, false);
            font.draw_text(fb16, fbW, fbH, fmt, 148, 43, trim_to_width(font, m_bannerText, 474, vwfEnabled),
                           vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
        }
    }

    for (size_t i = 0; i < m_enemies.size(); ++i) {
        const auto& e = m_enemies[i];
        if (!e.is_alive() && !(m_phase == BattlePhase::AnimAction && e.animTimer > 0)) continue;
        render_actor_sprite(e, fb16, fbW, fbH, fmt, false, alpha);

        const bool targeted = (m_phase == BattlePhase::CommandMenu &&
                               m_subMenu == BattleSubMenu::TargetEnemy &&
                               m_targetCursor == static_cast<int>(i));
        if (font.is_loaded()) {
            const int labelX = std::clamp(e.footX - 38, 6, 300);
            const int labelY = std::clamp(e.footY + 4, 72, 326);
            draw_bar_16(fb16, fbW, fbH, fmt, labelX, labelY, 76, 6, e.hp, e.maxHp, 224, 76, 64);
            if (targeted) {
                draw_border_16(fb16, fbW, fbH, labelX - 2, labelY - 18, 80, 26, pack_rgb16(250, 220, 100, fmt));
                font.draw_text(fb16, fbW, fbH, fmt, labelX, labelY - 17,
                               "> " + trim_to_width(font, e.name, 66, vwfEnabled),
                               vwfEnabled, true, 255, 228, 112, true);
            }
        }
    }

    for (size_t i = 0; i < m_allies.size(); ++i) {
        const auto& a = m_allies[i];
        if (!a.is_alive()) continue;
        render_actor_sprite(a, fb16, fbW, fbH, fmt, false, alpha);

        const bool isActive = (m_phase == BattlePhase::CommandMenu && m_activeAllyIdx == static_cast<int>(i));
        const bool targeted = (m_phase == BattlePhase::CommandMenu &&
                               m_subMenu == BattleSubMenu::TargetAlly &&
                               m_targetCursor == static_cast<int>(i));
        if (isActive || targeted) {
            draw_border_16(fb16, fbW, fbH, a.footX - 22, a.footY - 6, 44, 10,
                           pack_rgb16(targeted ? 140 : 248, targeted ? 245 : 216, 112, fmt));
        }
    }

    if (font.is_loaded()) {
        for (const auto& fn : m_floatNums) {
            const int drawY = lerp_i32(fn.prevY, fn.y, alpha);
            font.draw_text(fb16, fbW, fbH, fmt, std::clamp(fn.x + 28, 8, 590), std::clamp(drawY - 12, 68, 320),
                           fn.text, vwfEnabled, true, fn.r, fn.g, fn.b, true);
        }
    }

    render_party_hud(fb16, fbW, fbH, fmt, font, vwfEnabled, hdEnabled, outHdQuads, alpha);
    if (m_phase == BattlePhase::CommandMenu) {
        render_command_ui(fb16, fbW, fbH, fmt, font, campaign, tables, vwfEnabled);
    } else if (m_phase == BattlePhase::VictoryPanel) {
        render_victory_panel(fb16, fbW, fbH, fmt, font, vwfEnabled);
    }
}

void BattleScene::handle_main_menu_key(int vKey) {
    if (vKey == VK_UP || vKey == 'W') {
        m_cmdCursor = (m_cmdCursor + 4) % 5;
    } else if (vKey == VK_DOWN || vKey == 'S') {
        m_cmdCursor = (m_cmdCursor + 1) % 5;
    } else if (vKey == VK_RETURN || vKey == VK_SPACE) {
        if (m_cmdCursor == 0) {
            m_pendingKind = PendingActionKind::Attack;
            m_targetCursor = std::max(0, first_living_unit(m_enemies));
            m_subMenu = BattleSubMenu::TargetEnemy;
        } else if (m_cmdCursor == 1) {
            m_subCursor = 0;
            m_subScroll = 0;
            m_subMenu = BattleSubMenu::ItemList;
        } else if (m_cmdCursor == 2) {
            m_subCursor = 0;
            m_subScroll = 0;
            m_subMenu = BattleSubMenu::SkillList;
        } else if (m_cmdCursor == 3) {
            if (m_activeAllyIdx >= 0 && static_cast<size_t>(m_activeAllyIdx) < m_allies.size()) {
                BattleUnit& a = m_allies[static_cast<size_t>(m_activeAllyIdx)];
                a.defending = true;
                a.atbGauge = 0;
                a.prevAtbGauge = 0;
                a.animKind = BattleAnimKind::Defend;
                a.animTimer = 14;
                m_bannerText = a.name + " takes a defensive stance.";
            }
            m_phase = BattlePhase::AnimAction;
            m_actionPauseTicks = 10;
        } else if (m_cmdCursor == 4) {
            if (m_encounter.canEscape) {
                m_phase = BattlePhase::Escaped;
                m_result = BattleResult::Escaped;
                m_bannerText = "Escaped safely!";
            } else {
                m_bannerText = "Cannot escape from this battle!";
            }
        }
    }
}

void BattleScene::handle_list_menu_key(
    int vKey,
    CampaignState& campaign,
    const GameTables& tables,
    BassAudio& audio,
    const Vfs& vfs) {
    const bool isSkills = (m_subMenu == BattleSubMenu::SkillList);
    const auto skills = isSkills ? build_active_ally_skills(tables) : std::vector<SkillEntry>{};
    const auto items = isSkills ? std::vector<ItemEntry>{} : build_usable_items(campaign, tables);
    const int n = static_cast<int>(isSkills ? skills.size() : items.size());
    if (n <= 0) return;

    if (vKey == VK_UP || vKey == 'W') {
        m_subCursor = (m_subCursor + n - 1) % n;
    } else if (vKey == VK_DOWN || vKey == 'S') {
        m_subCursor = (m_subCursor + 1) % n;
    } else if (vKey == VK_RETURN || vKey == VK_SPACE) {
        const int idx = std::clamp(m_subCursor, 0, n - 1);
        if (isSkills) {
            const auto& sk = skills[static_cast<size_t>(idx)];
            if (!sk.usable) {
                m_bannerText = "Not enough MP for " + sk.name + ".";
                return;
            }
            m_pendingKind = PendingActionKind::Skill;
            m_pendingActionId = sk.id;
            if (sk.areaType >= 2) {
                execute_ally_command(campaign, tables, audio, vfs);
            } else if (sk.targetScope == 2) {
                m_targetCursor = std::max(0, first_living_unit(m_allies));
                m_subMenu = BattleSubMenu::TargetAlly;
            } else {
                m_targetCursor = std::max(0, first_living_unit(m_enemies));
                m_subMenu = BattleSubMenu::TargetEnemy;
            }
        } else {
            const auto& it = items[static_cast<size_t>(idx)];
            m_pendingKind = PendingActionKind::Item;
            m_pendingActionId = it.id;
            if (it.allTargets) {
                execute_ally_command(campaign, tables, audio, vfs);
            } else {
                m_targetCursor = std::max(0, first_living_unit(m_allies));
                m_subMenu = BattleSubMenu::TargetAlly;
            }
        }
    }
    if (m_subCursor < m_subScroll) m_subScroll = m_subCursor;
    if (m_subCursor >= m_subScroll + kSubListRows) m_subScroll = m_subCursor - kSubListRows + 1;
}

void BattleScene::on_key_down(int vKey, CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs) {
    const bool confirmKey = (vKey == VK_RETURN || vKey == VK_SPACE);
    if (m_phase == BattlePhase::VictoryPanel) {
        if (confirmKey || vKey == VK_ESCAPE) {
            close();
            m_result = BattleResult::Victory;
        }
        return;
    }
    if (m_phase != BattlePhase::CommandMenu) return;

    if (vKey == VK_ESCAPE) {
        if (m_subMenu != BattleSubMenu::Main) m_subMenu = BattleSubMenu::Main;
        return;
    }

    if (m_subMenu == BattleSubMenu::Main) {
        handle_main_menu_key(vKey);
    } else if (m_subMenu == BattleSubMenu::TargetEnemy || m_subMenu == BattleSubMenu::TargetAlly) {
        auto& units = (m_subMenu == BattleSubMenu::TargetEnemy) ? m_enemies : m_allies;
        if (vKey == VK_UP || vKey == 'W' || vKey == VK_LEFT || vKey == 'A') {
            m_targetCursor = next_living_unit(units, m_targetCursor, -1);
        } else if (vKey == VK_DOWN || vKey == 'S' || vKey == VK_RIGHT || vKey == 'D') {
            m_targetCursor = next_living_unit(units, m_targetCursor, 1);
        } else if (confirmKey) {
            execute_ally_command(campaign, tables, audio, vfs);
        }
    } else {
        handle_list_menu_key(vKey, campaign, tables, audio, vfs);
    }
}

void BattleScene::on_mouse_move(int engX, int engY, const CampaignState& campaign, const GameTables& tables) {
    if (m_phase != BattlePhase::CommandMenu) return;
    if (m_subMenu == BattleSubMenu::Main) {
        for (int c = 0; c < 5; ++c) {
            if (hit_rect(engX, engY, kCmdMenuX, kCmdMenuY + 6 + c * kCmdBtnH, kCmdBtnW, kCmdBtnH)) {
                m_cmdCursor = c;
                return;
            }
        }
        return;
    }
    if (m_subMenu == BattleSubMenu::SkillList || m_subMenu == BattleSubMenu::ItemList) {
        const int n = (m_subMenu == BattleSubMenu::SkillList)
            ? static_cast<int>(build_active_ally_skills(tables).size())
            : static_cast<int>(build_usable_items(campaign, tables).size());
        for (int r = 0; r < kSubListRows && m_subScroll + r < n; ++r) {
            if (hit_rect(engX, engY, 136, 158 + r * 28, 274, 25)) {
                m_subCursor = m_subScroll + r;
                return;
            }
        }
    }
}

void BattleScene::on_mouse_click(
    int engX,
    int engY,
    bool rightClick,
    CampaignState& campaign,
    const GameTables& tables,
    BassAudio& audio,
    const Vfs& vfs) {
    if (m_phase == BattlePhase::VictoryPanel) {
        on_key_down(VK_RETURN, campaign, tables, audio, vfs);
        return;
    }
    if (m_phase != BattlePhase::CommandMenu) return;
    if (rightClick) {
        on_key_down(VK_ESCAPE, campaign, tables, audio, vfs);
        return;
    }

    if (m_subMenu == BattleSubMenu::Main) {
        for (int c = 0; c < 5; ++c) {
            if (hit_rect(engX, engY, kCmdMenuX, kCmdMenuY + 6 + c * kCmdBtnH, kCmdBtnW, kCmdBtnH)) {
                m_cmdCursor = c;
                on_key_down(VK_RETURN, campaign, tables, audio, vfs);
                return;
            }
        }
    } else if (m_subMenu == BattleSubMenu::TargetEnemy) {
        for (size_t i = 0; i < m_enemies.size(); ++i) {
            const auto& e = m_enemies[i];
            if (!e.is_alive()) continue;
            if (hit_rect(engX, engY, e.footX - 48, e.footY - 110, 96, 125)) {
                m_targetCursor = static_cast<int>(i);
                execute_ally_command(campaign, tables, audio, vfs);
                return;
            }
        }
    } else if (m_subMenu == BattleSubMenu::TargetAlly) {
        for (size_t i = 0; i < m_allies.size(); ++i) {
            const auto& a = m_allies[i];
            if (!a.is_alive()) continue;
            if (hit_rect(engX, engY, a.footX - 44, a.footY - 125, 88, 135) ||
                hit_rect(engX, engY, 124 + static_cast<int>(i) * 128, 350, 124, 116)) {
                m_targetCursor = static_cast<int>(i);
                execute_ally_command(campaign, tables, audio, vfs);
                return;
            }
        }
    } else if (m_subMenu == BattleSubMenu::SkillList || m_subMenu == BattleSubMenu::ItemList) {
        const int n = (m_subMenu == BattleSubMenu::SkillList)
            ? static_cast<int>(build_active_ally_skills(tables).size())
            : static_cast<int>(build_usable_items(campaign, tables).size());
        for (int r = 0; r < kSubListRows && m_subScroll + r < n; ++r) {
            if (hit_rect(engX, engY, 136, 158 + r * 28, 274, 25)) {
                m_subCursor = m_subScroll + r;
                on_key_down(VK_RETURN, campaign, tables, audio, vfs);
                return;
            }
        }
    }
}

void BattleScene::advance_until_command_menu(
    CampaignState& campaign,
    const GameTables& tables,
    BassAudio& audio,
    const Vfs& vfs,
    int maxTicks) {
    for (int t = 0; t < maxTicks && m_phase != BattlePhase::CommandMenu; ++t) {
        if (m_phase == BattlePhase::VictoryPanel || m_phase == BattlePhase::Defeat || m_phase == BattlePhase::Inactive) {
            break;
        }
        step_tick_25hz(campaign, tables, audio, vfs);
    }
}

void BattleScene::trigger_qa_victory(CampaignState& campaign, const GameTables& tables) {
    if (m_phase == BattlePhase::Inactive) return;
    for (auto& e : m_enemies) {
        e.hp = 0;
    }
    check_battle_end(campaign, tables);
}

} // namespace hsj
