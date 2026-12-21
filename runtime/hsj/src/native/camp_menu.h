#pragma once

#include "../config.h"
#include "../hd_texture_pack.h"
#include "campaign_state.h"
#include "game_tables.h"
#include "sf2_sprite.h"
#include "title_scene.h"
#include "vfs.h"
#include "vwf_font.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hsj {

enum class CampTab : int {
    Status = 0,
    Items = 1,
    Souls = 2,
    Alchemy = 3,
    Journal = 4,
    SaveLoad = 5,
    Shop = 6,
};

// In-game 4:3 (640x480) menu controller covering Status/Party, Items/Equipment,
// Five Souls & Skills, Alchemy (Refinet/Refinek), Shop (Shopitem), Journal (PROMPT.LST),
// and Save/Load (.TSF). Enforces Bucket-B 4x only on manifested 2D art and 1x on Bucket C.
class CampMenu {
public:
    bool init(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt);
    void reload_localized_assets(const Vfs& vfs, const BucketBManifest* hdManifest);
    void shutdown();

    void open(CampTab initialTab, CampaignState& campaign, const GameTables& tables);
    void open_alchemy(CampaignState& campaign, const GameTables& tables);
    void open_shop(uint32_t shopId, CampaignState& campaign, const GameTables& tables);
    void close();

    bool is_open() const { return m_open; }
    bool is_standalone_shop() const { return m_standaloneShop; }
    CampTab active_tab() const { return m_tab; }
    uint32_t active_shop_id() const { return m_shopId; }
    bool return_to_title_requested() const { return m_returnToTitle; }
    std::string consume_load_save_request();
    void refresh_save_slots_from_disk(const std::string& gameRoot, const GameTables& tables);
    const std::vector<SaveSlotPreview>& save_slots() const { return m_saveSlots; }

    void step_tick_25hz();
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
        std::vector<HdQuadDraw>* outHdQuads);

    void on_key_down(int vKey, CampaignState& campaign, const GameTables& tables);
    void on_mouse_move(int engX, int engY, const CampaignState& campaign, const GameTables& tables);
    void on_mouse_click(int engX, int engY, bool rightClick, CampaignState& campaign, const GameTables& tables);

    // Public helpers for testing and deterministic text layout
    static std::vector<std::string> wrap_text_vwf(
        const VwfFont& font,
        const std::string& text,
        int maxWidthPx,
        bool vwfEnabled);

private:
    struct ListRow {
        uint32_t id = 0;
        int32_t qty = 0;
        uint32_t price = 0;
        std::string tag;
        std::string title;
        std::string rightText;
        std::string desc;
        bool enabled = true;
    };

    void refresh_save_slots(const Vfs& vfs, const GameTables& tables);
    bool load_sprites(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt);
    std::vector<ListRow> build_item_rows(const CampaignState& campaign, const GameTables& tables) const;
    std::vector<ListRow> build_skill_rows(const TsfPartySlot& slot, const GameTables& tables) const;
    std::vector<ListRow> build_shop_rows(const CampaignState& campaign, const GameTables& tables) const;
    int selected_party_slot_index(const CampaignState& campaign) const;
    void clamp_selection_for_tab(const CampaignState& campaign, const GameTables& tables);
    void set_feedback(const std::string& msg);
    void execute_confirm(CampaignState& campaign, const GameTables& tables);
    void switch_tab(CampTab tab, CampaignState& campaign, const GameTables& tables);

    bool m_initialized = false;
    bool m_open = false;
    bool m_standaloneShop = false;
    bool m_standaloneAlchemy = false;
    bool m_returnToTitle = false;
    std::string m_pendingLoadRelPath;
    std::string m_gameRoot;
    SurfacePixelFormat m_fmt = SurfacePixelFormat::Rgb555;

    CampTab m_tab = CampTab::Status;
    uint32_t m_shopId = 0;
    int m_partyCursor = 0;
    int m_listCursor = 0;
    int m_listScroll = 0;
    int m_soulCursor = 0;      // 0..4 orbs
    int m_soulsFocus = 0;      // 0=orbs, 1=skills list
    bool m_shopSellMode = false;
    bool m_saveWriteMode = true; // true=Save, false=Load
    int m_saveCursor = 0;
    int m_journalCursor = 0;   // 0=Save/Load, 1=Return to Title, 2=Resume
    uint32_t m_alchemySlotA = 0;
    uint32_t m_alchemySlotB = 0;
    bool m_confirmPromptOpen = false;
    int m_confirmChoice = 0;   // 0=Yes, 1=No
    int m_confirmAction = 0;   // 1=SaveOverwrite, 2=LoadSlot, 3=ReturnToTitle

    uint32_t m_animTick = 0;
    std::string m_feedbackMsg;
    int m_feedbackTimer = 0;

    // Bucket-B 4x HD eligible sprites (loaded with hdManifest)
    Sf2Sprite m_men0001; // 640x480 Camp backdrop
    Sf2Sprite m_men9003; // 640x480 Shop/Alchemy backdrop
    Sf2Sprite m_men9304; // 640x480 Save/Load backdrop
    std::array<Sf2Sprite, 6> m_portraitsBust; // Sys.DAT::1-2..6-2.SF2 character busts (4x Bucket B)

    // Bucket-C 1x sharp-pixel UI sprites (NEVER upscaled: hdManifest = nullptr)
    std::array<Sf2Sprite, 5> m_soulOrbs; // MEN_6B01..6B05 (44x44)
    Sf2Sprite m_men9305; // Back button
    Sf2Sprite m_fyesno;  // Sys.DAT::F-YESNO.SF2

    std::vector<SaveSlotPreview> m_saveSlots;
};

} // namespace hsj
