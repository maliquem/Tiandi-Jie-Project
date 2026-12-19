#pragma once

#include "../config.h"
#include "../fmv_subtitles.h"
#include "../hd_texture_pack.h"
#include "bass_audio.h"
#include "bink_player.h"
#include "sf2_sprite.h"
#include "vfs.h"
#include "vwf_font.h"

#include <cstdint>
#include <string>
#include <vector>

namespace hsj {

enum class TitleScreenMode : int {
    IntroFmv1 = 0,
    IntroFmv2 = 1,
    QaMovie = 2,
    Title = 3,
    LoadMenu = 4,
};

struct TitleFrameOutput {
    const uint8_t* bgra8 = nullptr;
    int width = 640;
    int height = 480;
    const std::string* subtitleUtf8 = nullptr;
    bool maskSubtitleBar = false;
    const std::vector<HdQuadDraw>* hdQuads = nullptr;
};

struct SaveSlotPreview {
    int slot = 0;
    bool exists = false;
    std::string relPath;
    std::string label;
};

// Drives Boot -> Intro FMVs (1.dat -> 2.dat) -> Animated Title Screen (MEN_9300 74 frames +
// MEN_9301..9303) -> Load Screen (MEN_9304 + MEN_9305 + Save/*.TSF slots) at 25 Hz logic.
class TitleScene {
public:
    bool init(const RuntimeConfig& cfg, const std::string& gameRootDir, const std::string& exeDir, HWND hwnd);
    void shutdown();

    void step_tick_25hz();
    void render(TitleFrameOutput& out);

    // Input handlers in logical 640x480 space
    void on_mouse_move(int engX, int engY);
    void on_mouse_click(int engX, int engY, bool rightClick);
    void on_key_down(int vKey);

    TitleScreenMode mode() const { return m_mode; }
    int title_frame() const { return m_titleFrame; }
    int selected_button() const { return m_selectedBtn; }
    bool quit_requested() const { return m_quitRequested; }
    bool new_game_started() const { return m_newGameStarted; }
    const std::string& selected_save_rel_path() const { return m_selectedSaveRelPath; }
    void clear_transition_requests() { m_newGameStarted = false; m_selectedSaveRelPath.clear(); }
    const std::string& last_error() const { return m_lastError; }

    const Vfs& vfs() const { return m_vfs; }
    const VwfFont& font20() const { return m_font20; }
    const BucketBManifest& hd_manifest() const { return m_hdManifest; }

private:
    void enter_title(int startFrame);
    void enter_load_menu();
    void scan_save_slots();
    bool open_fmv_movie(const std::string& movName, int seekFrame);
    void draw_rect_blend_555(int x, int y, int w, int h, uint16_t fill555);
    void draw_rect_border_555(int x, int y, int w, int h, uint16_t col555);

    RuntimeConfig m_cfg{};
    std::string m_gameRoot;
    std::string m_exeDir;
    std::string m_lastError;

    Vfs m_vfs;
    VwfFont m_font20;
    BucketBManifest m_hdManifest;
    bool m_hdReady = false;
    FmvSubtitleCatalog m_subCatalog;
    BinkPlayer m_bink;
    BassAudio m_audio;

    Sf2Sprite m_men9300;
    Sf2Sprite m_men9301;
    Sf2Sprite m_men9302;
    Sf2Sprite m_men9303;
    Sf2Sprite m_men9304;
    Sf2Sprite m_men9305;

    TitleScreenMode m_mode = TitleScreenMode::IntroFmv1;
    int m_titleFrame = 0;
    int m_selectedBtn = 0; // 0=New Game, 1=Load Game, 2=Quit Game
    int m_selectedSaveSlot = 0;
    bool m_loadBackHover = false;
    bool m_quitRequested = false;
    bool m_newGameStarted = false;
    std::string m_selectedSaveRelPath;
    bool m_qaMovieSeekApplied = false;
    bool m_binkAdvancedThisFrame = false;

    std::vector<SaveSlotPreview> m_saveSlots;

    std::vector<uint16_t> m_fb555;
    std::vector<uint8_t> m_outBgra8;
    std::vector<HdQuadDraw> m_hdQuads;
    std::string m_activeSubText;
    bool m_activeSubMask = false;
};

} // namespace hsj
