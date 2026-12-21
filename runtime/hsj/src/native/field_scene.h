#pragma once

#include "../config.h"
#include "../fmv_subtitles.h"
#include "../hd_texture_pack.h"
#include "../pixel_math.h"
#include "bass_audio.h"
#include "battle_scene.h"
#include "bink_player.h"
#include "camp_menu.h"
#include "campaign_state.h"
#include "dialogue_box.h"
#include "eve_vm.h"
#include "field_map.h"
#include "game_tables.h"
#include "title_scene.h"
#include "vfs.h"
#include "vwf_font.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hsj {

// Coordinates CampaignState (.TSF), FieldMap (856x480 widescreen / 4:3 centered fallback),
// EveVm (.EVE), DialogueBox (.MSG + 4x Sys.DAT busts), BinkPlayer (0x98 4:3), and BassAudio (0x8E).
class FieldScene {
public:
    bool init(
        const RuntimeConfig& cfg,
        const std::string& gameRootDir,
        const std::string& exeDir,
        HWND hwnd,
        const std::string& tsfRelPath = "Save/NewGame.TSF");

    void shutdown();

    bool load_map_and_scripts(
        const std::string& mapStem,
        int32_t playerX = -50,
        int32_t playerY = -50,
        int32_t dir = 2,
        bool resetVm = true);

    void step_tick_25hz();
    void render(TitleFrameOutput& out, float alpha = 1.0f);

    void on_key_down(int vKey);
    void on_key_up(int vKey);
    void clear_input_state();
    void set_input_paused(bool paused);
    void set_external_input_poll(bool enabled) { m_externalInputPoll = enabled; }
    void on_mouse_move(int engX, int engY);
    void on_mouse_click(int engX, int engY, bool rightClick);
    bool has_cursor_sprite() const { return m_cursorSprite.frame_count() > 0u; }

    void set_widescreen(bool enabled);
    void set_hd2d(bool enabled) { m_cfg.hd2d = enabled; }
    void set_vwf(bool enabled) { m_cfg.vwf = enabled; }
    void set_fmv_subtitles(bool enabled) { m_cfg.fmvSubtitles = enabled; }
    void set_language(const std::string& lang);
    const std::string& language() const { return m_cfg.language; }

    bool is_initialized() const { return m_initialized; }
    bool is_fmv_active() const { return m_fmvActive; }
    bool is_camp_open() const { return m_campMenu.is_open(); }
    bool is_battle_active() const { return m_battle.is_active(); }
    bool return_to_title_requested() const { return m_returnToTitle; }
    int active_view_width() const {
        if (m_fmvActive) return m_bink.width();
        if (m_campMenu.is_open() || m_battle.is_active()) return kOriginalWidth;
        return m_cfg.widescreen ? kWidescreenWidth : kOriginalWidth;
    }
    int active_view_height() const { return m_fmvActive ? m_bink.height() : kOriginalHeight; }
    uint32_t pending_battle_id() const { return m_pendingBattleId; }
    const std::string& last_error() const { return m_lastError; }

    CampaignState& campaign() { return m_campaign; }
    const CampaignState& campaign() const { return m_campaign; }
    const GameTables& tables() const { return m_tables; }
    CampMenu& camp_menu() { return m_campMenu; }
    const CampMenu& camp_menu() const { return m_campMenu; }
    BattleScene& battle() { return m_battle; }
    const BattleScene& battle() const { return m_battle; }
    FieldMap& map() { return m_map; }
    const FieldMap& map() const { return m_map; }
    DialogueBox& dialogue() { return m_dialogue; }
    const DialogueBox& dialogue() const { return m_dialogue; }
    EveVm& vm() { return m_vm; }
    const EveVm& vm() const { return m_vm; }
    const EveScript& eve_script() const { return m_eve; }
    const MsgArchive& msg_archive() const { return m_msg; }

private:
    void sync_campaign_location();
    int find_first_dialogue_group_with_bust() const;
    uint32_t find_default_battle_encounter_id() const;
    bool open_fmv_movie_id(uint32_t movieId);
    void poll_battle_completion();

    RuntimeConfig m_cfg{};
    HWND m_hwnd = nullptr;
    std::string m_gameRoot;
    std::string m_exeDir;
    std::string m_lastError;
    bool m_initialized = false;
    bool m_returnToTitle = false;
    bool m_inputPaused = false;
    bool m_externalInputPoll = false;
    bool m_fmvActive = false;
    bool m_gameOverFmvActive = false;
    bool m_binkAdvancedThisFrame = false;
    uint32_t m_decodedBinkFrame = 0;

    std::array<bool, 256> m_heldKeys{};
    std::array<bool, 256> m_pulseKeys{};
    Sf2Sprite m_cursorSprite;
    int m_mouseX = 428;
    int m_mouseY = 240;
    bool m_showCursor = false;

    Vfs m_vfs;
    VwfFont m_font20;
    BucketBManifest m_hdManifest;
    bool m_hdReady = false;
    FmvSubtitleCatalog m_subCatalog;
    BinkPlayer m_bink;
    BassAudio m_audio;

    CampaignState m_campaign;
    GameTables m_tables;
    CampMenu m_campMenu;
    BattleScene m_battle;
    FieldMap m_map;
    EveScript m_eve;
    MsgArchive m_msg;
    DialogueBox m_dialogue;
    EveVm m_vm;
    uint32_t m_pendingBattleId = 0;
    int m_lastTouchedPortalGroup = -1;

    std::vector<uint16_t> m_fb16;
    std::vector<uint8_t> m_outBgra8;
    std::vector<uint8_t> m_fgBgra8;
    std::vector<HdQuadDraw> m_hdQuads;
    std::string m_activeSubText;
    bool m_activeSubMask = false;
};

} // namespace hsj
