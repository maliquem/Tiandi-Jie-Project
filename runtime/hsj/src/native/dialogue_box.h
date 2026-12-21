#pragma once

#include "../config.h"
#include "../hd_texture_pack.h"
#include "campaign_state.h"
#include "sf2_sprite.h"
#include "vfs.h"
#include "vwf_font.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hsj {

struct MsgGroup {
    uint32_t flags = 0;
    std::vector<std::string> lines;
};

// Decodes hsj .MSG dialogue tables (130 groups, uint32 flags + uint32 line_offsets[N]).
class MsgArchive {
public:
    bool parse_bytes(const std::vector<uint8_t>& raw);
    bool load_from_vfs(const Vfs& vfs, const std::string& mapStem);

    bool is_loaded() const { return !m_groups.empty(); }
    size_t group_count() const { return m_groups.size(); }
    std::string get_line(size_t groupIdx, size_t lineIdx) const;

private:
    std::vector<MsgGroup> m_groups;
};

struct DialogueChoice {
    std::string label;
    int lineNum1Based = 1; // 1-based line number written to var[999] when chosen
};

struct WrappedColorRun {
    std::string text;
    uint8_t r = 244;
    uint8_t g = 234;
    uint8_t b = 204;
};

struct WrappedDialogueLine {
    std::vector<WrappedColorRun> runs;
    int choiceIndex = -1; // >= 0 if this line is a /t choice option
};

// Renders interactive .MSG dialogue boxes with Bucket-B 4x Sys.DAT character busts,
// 1x F-TALK/F-NAME/F-YESNO chrome (automatically occluding 4x bust/backdrop),
// VWF word-wrapping, color tags (=0/=b/=r/<COLOR>), typewriter /s, and /t /z choices.
class DialogueBox {
public:
    bool init(const Vfs& vfs, SurfacePixelFormat fmt);
    bool reload_chrome(const Vfs& vfs, SurfacePixelFormat fmt);
    void clear();

    bool is_active() const { return m_active; }
    bool has_completed_choice() const { return m_completed; }
    int32_t last_result() const { return m_resultValue; }
    bool has_bust_hd_quad() const { return m_bust && m_bust->is_bucket_b_hd_eligible(); }
    const std::string& speaker_name() const { return m_speakerName; }
    const std::vector<WrappedDialogueLine>& wrapped_lines() const { return m_wrappedLines; }

    bool open(
        const Vfs& vfs,
        const BucketBManifest* hdManifest,
        SurfacePixelFormat fmt,
        const VwfFont& font,
        const CampaignState& campaign,
        uint8_t speakerId,
        uint8_t exprId,
        uint8_t boxSide,
        const std::string& rawTaggedText,
        bool vwfEnabled = true,
        bool instantReveal = false);

    void reveal_all();
    void step_tick_25hz();

    // Returns true if the dialogue closed on this confirm action.
    bool on_confirm();
    void on_key_down(int vKey);
    void on_mouse_move(int engX, int engY, int fbW);
    bool on_mouse_click(int engX, int engY, int fbW, bool rightClick);

    void render(
        uint16_t* fb16,
        int fbW,
        int fbH,
        SurfacePixelFormat fmt,
        const VwfFont& font,
        bool vwfEnabled,
        bool hdEnabled,
        std::vector<HdQuadDraw>* outHdQuads);

private:
    void build_wrapped_lines(const std::string& resolvedText, const VwfFont& font, bool vwfEnabled);
    size_t current_page_char_count() const;

    Sf2Sprite m_ftalk;
    Sf2Sprite m_fname;
    Sf2Sprite m_fyesno;
    bool m_chromeLoaded = false;

    bool m_active = false;
    bool m_completed = false;
    int32_t m_resultValue = 0;

    uint8_t m_speakerId = 0;
    uint8_t m_exprId = 0;
    uint8_t m_boxSide = 0; // 0 = left, 1 = right
    std::string m_speakerName;

    struct CachedBust {
        uint8_t speakerId = 0;
        std::shared_ptr<Sf2Sprite> sprite;
        uint64_t stamp = 0;
    };

    std::shared_ptr<Sf2Sprite> m_bust;
    std::vector<CachedBust> m_bustCache;
    uint64_t m_bustUseCounter = 0;
    bool m_hasBust = false;
    uint32_t m_bustFrameIdx = 0;

    std::vector<WrappedDialogueLine> m_wrappedLines;
    std::vector<DialogueChoice> m_choices;
    bool m_hasChoices = false;
    bool m_isYesNo = false;
    int m_selectedChoice = 0;
    int m_yesNoChoice = 0; // 0 = Yes (var[999]=1), 1 = No (var[999]=0)

    bool m_slowSpeed = false;
    size_t m_pageIndex = 0;
    size_t m_revealChars = 0;
    uint32_t m_tickCounter = 0;
    int m_lastHudX = 0;
};

} // namespace hsj
