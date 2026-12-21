#pragma once

#include "../config.h"
#include "../hd_texture_pack.h"
#include "bass_audio.h"
#include "campaign_state.h"
#include "game_tables.h"
#include "sf2_sprite.h"
#include "vfs.h"
#include "vwf_font.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hsj {

enum class BattlePhase : int {
    Inactive = 0,
    ActiveTick = 1,
    CommandMenu = 2,
    AnimAction = 3,
    VictoryPanel = 4,
    Defeat = 5,
    Escaped = 6,
};

enum class BattleSubMenu : int {
    Main = 0,       // Attack / Items / Skills / Defend / Flee (itf_0025)
    TargetEnemy = 1,
    TargetAlly = 2,
    SkillList = 3,
    ItemList = 4,
};

enum class BattleResult : int {
    None = 0,
    Victory = 1,
    Defeat = 2,
    Escaped = 3,
};

enum class BattleAnimKind : int {
    Idle = 0,
    Attack = 1,
    Hit = 2,
    Defend = 3,
    Victory = 4,
};

struct BattleActorSprites {
    std::shared_ptr<Sf2Sprite> idle;
    std::shared_ptr<Sf2Sprite> attack;
    std::shared_ptr<Sf2Sprite> hit;
    std::shared_ptr<Sf2Sprite> defend;
    std::shared_ptr<Sf2Sprite> victory;
};

struct BattleUnit {
    bool isAlly = true;
    int campaignSlotIdx = -1; // 1..8 for allies
    uint32_t apiId = 0;
    int32_t charId = -1;
    std::string name;
    int32_t level = 1;
    int32_t hp = 1;
    int32_t maxHp = 1;
    int32_t mp = 0;
    int32_t maxMp = 0;
    int32_t atk = 10;
    int32_t def = 10;
    int32_t mag = 10;
    int32_t spd = 10;
    int32_t luk = 10;
    int32_t critBonus = 0;
    int32_t xpValue = 0;
    std::array<int32_t, 10> resistances{};
    std::vector<uint32_t> learnedTechs;

    int footX = 0;
    int footY = 0;
    int atbGauge = 0; // 0..1000
    int prevAtbGauge = 0;
    bool defending = false;
    std::string statusName;
    int statusTurns = 0;

    BattleAnimKind animKind = BattleAnimKind::Idle;
    int animTimer = 0;
    int prevOffsetX = 0;
    int prevOffsetY = 0;
    int currOffsetX = 0;
    int currOffsetY = 0;
    BattleActorSprites sprites;

    bool is_alive() const { return hp > 0; }
};

struct BattleFloatingNumber {
    int x = 0;
    int y = 0;
    int prevY = 0;
    std::string text;
    uint8_t r = 255;
    uint8_t g = 240;
    uint8_t b = 120;
    int ticksLeft = 24;
};

struct BattleVictorySummary {
    int32_t totalXp = 0;
    int32_t moneyGained = 0;
    int32_t soulPointsGained = 0;
    std::vector<std::string> dropNames;
    std::vector<std::string> levelUpLines;
    bool committed = false;
};

// Semi-real-time ATB combat scene rendered strictly in 4:3 (640x480 -> 1440x1080 pillarboxed).
// Enforces 0% Bucket C upscale (floors, sprites, and chrome at 1x) while allowing
// Bucket-B 4x HD only on audited 2D arts (ITF_0012 portrait and ITF_0210 ring dial).
class BattleScene {
public:
    bool init(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt, bool headless);
    void reload_localized_assets(const Vfs& vfs, const BucketBManifest* hdManifest);
    void shutdown();

    bool start_encounter(
        uint32_t encounterId,
        const Vfs& vfs,
        CampaignState& campaign,
        const GameTables& tables,
        BassAudio& audio,
        bool allowEscapeOverride = true);

    void close();

    bool is_active() const { return m_phase != BattlePhase::Inactive; }
    BattlePhase phase() const { return m_phase; }
    BattleSubMenu sub_menu() const { return m_subMenu; }
    BattleResult result() const { return m_result; }
    uint32_t encounter_id() const { return m_encounter.encounterId; }
    const ResolvedEncounter& encounter() const { return m_encounter; }
    const std::vector<BattleUnit>& allies() const { return m_allies; }
    const std::vector<BattleUnit>& enemies() const { return m_enemies; }
    const std::vector<BattleFloatingNumber>& floating_numbers() const { return m_floatNums; }
    const BattleVictorySummary& victory_summary() const { return m_victory; }
    bool has_valid_floor() const { return m_floorSprite && m_floorSprite->frame_count() > 0u; }

    void step_tick_25hz(CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs);
    void render(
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
        float alpha = 1.0f);

    void on_key_down(int vKey, CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs);
    void on_mouse_move(int engX, int engY, const CampaignState& campaign, const GameTables& tables);
    void on_mouse_click(int engX, int engY, bool rightClick, CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs);

    // Deterministic helpers for unit tests and QA scenes (--qa-scene=battle|battle_skill|battle_victory).
    void advance_until_command_menu(CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs, int maxTicks = 240);
    void trigger_qa_victory(CampaignState& campaign, const GameTables& tables);

private:
    enum class PendingActionKind : int {
        Attack = 0,
        Skill = 1,
        Item = 2,
    };

    struct SkillEntry {
        uint32_t id = 0;
        std::string name;
        int32_t mpCost = 0;
        int32_t targetScope = 1;
        int32_t areaType = 0;
        bool usable = true;
    };

    struct ItemEntry {
        uint32_t id = 0;
        std::string name;
        int32_t qty = 0;
        bool allTargets = false;
    };

    void load_ui_sprites(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt);
    std::shared_ptr<Sf2Sprite> load_combat_sf2_1x(const Vfs& vfs, const std::string& relPath, const std::string& datRel);
    BattleActorSprites load_actor_sprites(const Vfs& vfs, const ApiActor* api, int32_t fallbackCharId);
    void render_actor_sprite(
        const BattleUnit& u,
        uint16_t* fb16,
        int fbW,
        int fbH,
        SurfacePixelFormat fmt,
        bool flipX,
        float alpha = 1.0f);

    std::vector<SkillEntry> build_active_ally_skills(const GameTables& tables) const;
    std::vector<ItemEntry> build_usable_items(const CampaignState& campaign, const GameTables& tables) const;
    static int first_living_unit(const std::vector<BattleUnit>& units);
    int next_living_unit(const std::vector<BattleUnit>& units, int cur, int delta) const;

    void handle_main_menu_key(int vKey);
    void handle_list_menu_key(int vKey, CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs);
    void render_party_hud(uint16_t* fb16, int fbW, int fbH, SurfacePixelFormat fmt, const VwfFont& font, bool vwfEnabled, bool hdEnabled, std::vector<HdQuadDraw>* outHdQuads, float alpha = 1.0f);
    void render_command_ui(uint16_t* fb16, int fbW, int fbH, SurfacePixelFormat fmt, const VwfFont& font, const CampaignState& campaign, const GameTables& tables, bool vwfEnabled);
    void render_victory_panel(uint16_t* fb16, int fbW, int fbH, SurfacePixelFormat fmt, const VwfFont& font, bool vwfEnabled);
    void spawn_float_number(int x, int y, std::string text, uint8_t r, uint8_t g, uint8_t b, int ticksLeft = 22);

    void execute_ally_command(CampaignState& campaign, const GameTables& tables, BassAudio& audio, const Vfs& vfs);
    void execute_enemy_turn(size_t enemyIdx, const GameTables& tables, BassAudio& audio, const Vfs& vfs);
    void apply_attack(BattleUnit& attacker, BattleUnit& target, bool isSkill, const FirttechSkill* skill, const GameTables& tables);
    void apply_heal_skill(BattleUnit& caster, const FirttechSkill& skill);
    void finalize_victory(CampaignState& campaign, const GameTables& tables);
    void check_battle_end(CampaignState& campaign, const GameTables& tables);
    uint32_t next_rand();

    bool m_initialized = false;
    bool m_headless = false;
    SurfacePixelFormat m_fmt = SurfacePixelFormat::Rgb555;
    const BucketBManifest* m_hdManifest = nullptr;

    BattlePhase m_phase = BattlePhase::Inactive;
    BattleSubMenu m_subMenu = BattleSubMenu::Main;
    BattleResult m_result = BattleResult::None;
    ResolvedEncounter m_encounter{};

    std::vector<BattleUnit> m_allies;
    std::vector<BattleUnit> m_enemies;
    std::vector<BattleFloatingNumber> m_floatNums;
    BattleVictorySummary m_victory{};

    int m_activeAllyIdx = 0;
    int m_cmdCursor = 0;       // 0=Attack, 1=Items, 2=Skills, 3=Defend, 4=Flee
    int m_subCursor = 0;
    int m_subScroll = 0;
    int m_targetCursor = 0;
    PendingActionKind m_pendingKind = PendingActionKind::Attack;
    uint32_t m_pendingActionId = 0;

    int m_actionPauseTicks = 0;
    uint32_t m_animTick = 0;
    uint32_t m_rngState = 0x5A17C0DEu;
    std::string m_bannerText;

    // Bucket-B 4x eligible 2D arts (ONLY these two in Fight/Itf)
    Sf2Sprite m_itf0012; // 100x110 character portraits (6 frames)
    Sf2Sprite m_itf0210; // 131x128 rotating bronze/jade dial (60 frames)

    // Bucket-C 1x chrome & floor (NEVER upscaled: hdManifest = nullptr)
    Sf2Sprite m_itf0020; // 211x103 elemental/ATB card (EN)
    Sf2Sprite m_itf0025; // 94x146 5-button command menu (EN)
    Sf2Sprite m_itf0053; // 59x19 party nameplates (EN, 6 frames)
    Sf2Sprite m_itf0400; // 166x263 victory card (EN)
    std::shared_ptr<Sf2Sprite> m_floorSprite;
};

} // namespace hsj
