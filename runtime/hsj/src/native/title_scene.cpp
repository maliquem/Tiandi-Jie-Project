#include "title_scene.h"

#include "../hooks.h"
#include "../pixel_math.h"
#include "../runtime_util.h"
#include "campaign_state.h"
#include "game_tables.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace hsj {
namespace {

constexpr int kBtnPosX[3] = {351, 385, 416};
constexpr int kBtnPosY[3] = {309, 310, 325};
constexpr int kBtnW = 21;
constexpr int kBtnH = 109;

constexpr int kBackBtnX = 538;
constexpr int kBackBtnY = 432;
constexpr int kBackBtnW = 73;
constexpr int kBackBtnH = 27;

bool hit_rect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

} // namespace

bool TitleScene::init(const RuntimeConfig& cfg, const std::string& gameRootDir, const std::string& exeDir, HWND hwnd) {
    shutdown();
    m_cfg = cfg;
    m_gameRoot = gameRootDir;
    m_exeDir = exeDir;
    m_quitRequested = false;
    m_newGameStarted = false;
    m_selectedSaveRelPath.clear();
    m_selectedSaveSlot = 0;
    m_qaMovieSeekApplied = false;
    m_binkAdvancedThisFrame = false;
    m_decodedBinkFrame = 0;
    m_mouseX = kOriginalWidth / 2;
    m_mouseY = kOriginalHeight / 2;
    m_showCursor = !m_cfg.headless;

    if (!m_vfs.mount(m_gameRoot, m_cfg.language)) {
        m_lastError = "Failed to mount VFS at " + m_gameRoot;
        return false;
    }

    // Load font20.fnt + font_widths.json (optional widths fallback computed from ink_x)
    m_font20.load_from_vfs(m_vfs, HsjFontKind::Font20);

    // Load Bucket-B 4x HD manifest unconditionally when present on disk (per-frame emission gated by m_cfg.hd2d).
    m_hdReady = false;
    {
        std::string hdReason;
        const std::string manPath = m_gameRoot + "\\hd\\bucket_b_manifest.json";
        m_hdReady = load_bucket_b_manifest_file(manPath, m_hdManifest, &hdReason);
    }

    // Load English FMV subtitles unconditionally when present on disk (per-frame emission gated by m_cfg.fmvSubtitles + language).
    {
        std::vector<uint8_t> subBytes;
        if (m_vfs.read_root_file("en/hsj_fmv_subtitles.json", subBytes) ||
            m_vfs.read_root_file("en/Multimedia/Mov/hsj_fmv_subtitles.json", subBytes)) {
            const std::string jsonStr(reinterpret_cast<const char*>(subBytes.data()), subBytes.size());
            parse_fmv_subtitles_json(jsonStr, m_subCatalog);
        }
    }

    if (!load_menu_sprites()) {
        m_lastError = "Failed to load MEN_9300..9305.SF2 from VFS";
        return false;
    }

    // Initialize optional Bink and Bass (strictly muted in --headless)
    m_bink.init(m_exeDir, m_cfg.headless);
    m_audio.init(m_exeDir, hwnd, m_cfg.headless);

    m_fb555.assign(static_cast<size_t>(kOriginalWidth) * static_cast<size_t>(kOriginalHeight), 0u);
    m_outBgra8.assign(static_cast<size_t>(kOriginalWidth) * static_cast<size_t>(kOriginalHeight) * 4u, 0u);

    const std::string sceneLow = lower_ascii(m_cfg.qaScene);
    if (!m_cfg.qaMovie.empty() || sceneLow == "fmv") {
        const std::string mov = !m_cfg.qaMovie.empty() ? m_cfg.qaMovie : std::string("1.dat");
        if (is_safe_qa_movie_basename(mov) && open_fmv_movie(mov, m_cfg.qaMovieFrame)) {
            m_mode = TitleScreenMode::QaMovie;
            return true;
        }
    }

    if (sceneLow == "load") {
        enter_load_menu();
        return true;
    }
    if (sceneLow == "title" || m_cfg.qaSkipIntro) {
        const int settled = std::max(0, static_cast<int>(m_men9300.frame_count()) - 1);
        enter_title(sceneLow == "title" ? settled : 0);
        return true;
    }

    // Standard boot: 1.dat -> 2.dat -> Animated Title
    if (m_bink.is_loaded() && open_fmv_movie("1.dat", 1)) {
        m_mode = TitleScreenMode::IntroFmv1;
    } else {
        enter_title(0);
    }
    return true;
}

void TitleScene::shutdown() {
    m_bink.shutdown();
    m_audio.shutdown();
    m_decodedBinkFrame = 0;
    m_binkAdvancedThisFrame = false;
    m_fb555.clear();
    m_outBgra8.clear();
    m_hdQuads.clear();
}

bool TitleScene::load_menu_sprites() {
    const BucketBManifest* hdPtr = m_hdReady ? &m_hdManifest : nullptr;
    constexpr SurfacePixelFormat kNativeFmt = SurfacePixelFormat::Rgb555;
    if (!m_men9300.load_from_vfs(m_vfs, "menus/men_9300.SF2", "menusdir.DAT", kNativeFmt, hdPtr) ||
        !m_men9301.load_from_vfs(m_vfs, "menus/men_9301.SF2", "menusdir.DAT", kNativeFmt, hdPtr) ||
        !m_men9302.load_from_vfs(m_vfs, "menus/men_9302.SF2", "menusdir.DAT", kNativeFmt, hdPtr) ||
        !m_men9303.load_from_vfs(m_vfs, "menus/men_9303.SF2", "menusdir.DAT", kNativeFmt, hdPtr) ||
        !m_men9304.load_from_vfs(m_vfs, "menus/men_9304.SF2", "menusdir.DAT", kNativeFmt, hdPtr) ||
        !m_men9305.load_from_vfs(m_vfs, "menus/men_9305.SF2", "menusdir.DAT", kNativeFmt, hdPtr)) {
        return false;
    }
    if (!m_cursorSprite.load_from_vfs(m_vfs, "Fight/mouse/mousedefault.sf2", "", kNativeFmt, nullptr)) {
        m_cursorSprite.load_from_vfs(m_vfs, "Sys.DAT::CURSOR.SF2", "Sys/Sys.DAT", kNativeFmt, nullptr);
    }
    return true;
}

void TitleScene::set_language(const std::string& lang) {
    const std::string norm = (lower_ascii(lang) == "zh") ? "zh" : "en";
    if (norm == lower_ascii(m_cfg.language)) return;
    m_cfg.language = norm;
    if (!m_vfs.mount(m_gameRoot, m_cfg.language)) return;
    m_font20.load_from_vfs(m_vfs, HsjFontKind::Font20);
    load_menu_sprites();
    if (m_mode == TitleScreenMode::LoadMenu) {
        scan_save_slots();
    }
}

bool TitleScene::open_fmv_movie(const std::string& movName, int seekFrame) {
    if (!m_bink.is_loaded()) return false;
    const std::string movPath = m_vfs.resolve_disk_path("Mov/" + movName);
    if (movPath.empty()) return false;
    if (!m_bink.open(movPath, movName)) return false;
    m_qaMovieSeekApplied = false;
    m_decodedBinkFrame = 0;
    m_binkAdvancedThisFrame = false;
    if (seekFrame > 1) {
        m_bink.seek_to_frame(seekFrame);
        m_qaMovieSeekApplied = true;
    }
    return true;
}

void TitleScene::enter_title(int startFrame) {
    m_bink.close();
    m_decodedBinkFrame = 0;
    m_mode = TitleScreenMode::Title;
    const int maxF = std::max(0, static_cast<int>(m_men9300.frame_count()) - 1);
    m_titleFrame = std::clamp(startFrame, 0, maxF);
    m_selectedBtn = 0;
    if (!m_cfg.headless) {
        m_audio.play_bgm_from_vfs(m_vfs, "1.MP3", true);
    }
}

void TitleScene::enter_load_menu() {
    m_bink.close();
    m_decodedBinkFrame = 0;
    m_mode = TitleScreenMode::LoadMenu;
    m_loadBackHover = false;
    m_selectedSaveSlot = 0;
    m_selectedSaveRelPath.clear();
    scan_save_slots();
}

void TitleScene::scan_save_slots() {
    m_saveSlots.clear();
    for (int i = 1; i <= 10; ++i) {
        char fname[64];
        std::snprintf(fname, sizeof(fname), "Save/Save%02d.TSF", i);
        std::vector<uint8_t> tsfBytes;
        SaveSlotPreview sp{};
        sp.slot = i;
        sp.relPath = fname;
        if (m_vfs.read_file(fname, tsfBytes) && tsfBytes.size() >= kTsfMinSize) {
            sp.exists = true;
            const std::string title = GameTables::decode_table_cstr(tsfBytes.data(), 20u);
            std::snprintf(fname, sizeof(fname), "Slot %02d - %s", i, title.empty() ? "Saved Game" : title.c_str());
            sp.label = fname;
        } else {
            sp.exists = false;
            std::snprintf(fname, sizeof(fname), "Slot %02d - Empty", i);
            sp.label = fname;
        }
        m_saveSlots.push_back(std::move(sp));
    }
}

void TitleScene::step_tick_25hz() {
    if (m_mode == TitleScreenMode::IntroFmv1) {
        if (m_bink.is_finished()) {
            if (open_fmv_movie("2.dat", 1)) {
                m_mode = TitleScreenMode::IntroFmv2;
            } else {
                enter_title(0);
            }
        } else if (!m_bink.bink_wait() && !m_binkAdvancedThisFrame) {
            m_bink.advance_frame();
            m_binkAdvancedThisFrame = true;
        }
        return;
    }

    if (m_mode == TitleScreenMode::IntroFmv2) {
        if (m_bink.is_finished()) {
            enter_title(0);
        } else if (!m_bink.bink_wait() && !m_binkAdvancedThisFrame) {
            m_bink.advance_frame();
            m_binkAdvancedThisFrame = true;
        }
        return;
    }

    if (m_mode == TitleScreenMode::QaMovie) {
        if (m_cfg.qaMovieFrame <= 0 && !m_bink.is_finished() && !m_bink.bink_wait() && !m_binkAdvancedThisFrame) {
            m_bink.advance_frame();
            m_binkAdvancedThisFrame = true;
        }
        return;
    }

    if (m_mode == TitleScreenMode::Title) {
        const int maxF = std::max(0, static_cast<int>(m_men9300.frame_count()) - 1);
        if (m_titleFrame < maxF) {
            ++m_titleFrame;
        }
    }
}

void TitleScene::draw_rect_blend_555(int x, int y, int w, int h, uint16_t fill555) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(kOriginalWidth, x + w);
    const int y1 = std::min(kOriginalHeight, y + h);
    const int fr = (fill555 >> 10) & 0x1F;
    const int fg = (fill555 >> 5) & 0x1F;
    const int fb = fill555 & 0x1F;
    for (int py = y0; py < y1; ++py) {
        uint16_t* row = m_fb555.data() + static_cast<size_t>(py) * kOriginalWidth;
        for (int px = x0; px < x1; ++px) {
            const uint16_t bg = row[px];
            const int br = (bg >> 10) & 0x1F;
            const int bgc = (bg >> 5) & 0x1F;
            const int bb = bg & 0x1F;
            const int nr = (br + fr * 3) / 4;
            const int ng = (bgc + fg * 3) / 4;
            const int nb = (bb + fb * 3) / 4;
            row[px] = static_cast<uint16_t>((nr << 10) | (ng << 5) | nb);
        }
    }
}

void TitleScene::draw_rect_border_555(int x, int y, int w, int h, uint16_t col555) {
    if (w <= 0 || h <= 0) return;
    auto put = [&](int px, int py) {
        if (px >= 0 && px < kOriginalWidth && py >= 0 && py < kOriginalHeight) {
            m_fb555[static_cast<size_t>(py) * kOriginalWidth + static_cast<size_t>(px)] = col555;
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

void TitleScene::render(TitleFrameOutput& out, float /*alpha*/) {
    m_binkAdvancedThisFrame = false;
    m_hdQuads.clear();
    m_activeSubText.clear();
    m_activeSubMask = false;

    if (m_mode == TitleScreenMode::IntroFmv1 ||
        m_mode == TitleScreenMode::IntroFmv2 ||
        m_mode == TitleScreenMode::QaMovie) {
        const uint32_t curBinkFrame = m_bink.current_frame();
        const bool needDecode = (curBinkFrame == 0u || curBinkFrame != m_decodedBinkFrame || m_outBgra8.empty());
        if (!needDecode || m_bink.decode_current_frame(m_outBgra8)) {
            m_decodedBinkFrame = m_bink.current_frame();
            if (m_cfg.fmvSubtitles && lower_ascii(m_cfg.language) == "en") {
                m_bink.active_subtitle(&m_subCatalog, m_activeSubText, m_activeSubMask);
            }
            out.bgra8 = m_outBgra8.data();
            out.width = m_bink.width();
            out.height = m_bink.height();
            out.subtitleUtf8 = m_activeSubText.empty() ? nullptr : &m_activeSubText;
            out.maskSubtitleBar = m_activeSubMask;
            out.hdQuads = nullptr;
            return;
        }
    }

    std::fill(m_fb555.begin(), m_fb555.end(), 0u);
    const bool hd = m_cfg.hd2d && m_hdReady;

    if (m_mode == TitleScreenMode::LoadMenu) {
        m_men9304.blit_to_fb(
            0u, 0, 0, m_fb555.data(), kOriginalWidth, kOriginalHeight,
            SurfacePixelFormat::Rgb555, 32, hd, &m_hdQuads);

        // Draw 1x Load Game panel & VWF slots cleanly over MEN_9304 (automatically occludes 4x backdrop)
        draw_rect_blend_555(184, 52, 424, 344, pack_rgb16(28, 14, 8, SurfacePixelFormat::Rgb555));
        draw_rect_border_555(184, 52, 424, 344, pack_rgb16(198, 154, 88, SurfacePixelFormat::Rgb555));
        draw_rect_border_555(186, 54, 420, 340, pack_rgb16(112, 74, 36, SurfacePixelFormat::Rgb555));

        if (m_font20.is_loaded()) {
            m_font20.draw_text(
                m_fb555.data(), kOriginalWidth, kOriginalHeight, SurfacePixelFormat::Rgb555,
                206, 60, "LOAD SAVED GAME", m_cfg.vwf, true, 248, 224, 160, true);
            for (size_t i = 0; i < m_saveSlots.size(); ++i) {
                const int sy = 92 + static_cast<int>(i) * 29;
                const bool sel = (static_cast<int>(i) == m_selectedSaveSlot);
                draw_rect_blend_555(204, sy, 384, 26, sel ? pack_rgb16(74, 42, 20, SurfacePixelFormat::Rgb555) : pack_rgb16(44, 24, 14, SurfacePixelFormat::Rgb555));
                draw_rect_border_555(204, sy, 384, 26, sel ? pack_rgb16(240, 198, 110, SurfacePixelFormat::Rgb555) : pack_rgb16(146, 108, 62, SurfacePixelFormat::Rgb555));
                const uint8_t cr = m_saveSlots[i].exists ? 244 : 176;
                const uint8_t cg = m_saveSlots[i].exists ? 236 : 162;
                const uint8_t cb = m_saveSlots[i].exists ? 212 : 140;
                m_font20.draw_text(
                    m_fb555.data(), kOriginalWidth, kOriginalHeight, SurfacePixelFormat::Rgb555,
                    218, sy + 3, m_saveSlots[i].label, m_cfg.vwf, true, cr, cg, cb, true);
            }
        }

        m_men9305.blit_to_fb(
            m_loadBackHover ? 1u : 0u,
            kBackBtnX, kBackBtnY,
            m_fb555.data(), kOriginalWidth, kOriginalHeight,
            SurfacePixelFormat::Rgb555, 32, false, nullptr);
    } else {
        const uint32_t fi = static_cast<uint32_t>(std::clamp(
            m_titleFrame, 0, std::max(0, static_cast<int>(m_men9300.frame_count()) - 1)));
        m_men9300.blit_to_fb(
            fi, 0, 0, m_fb555.data(), kOriginalWidth, kOriginalHeight,
            SurfacePixelFormat::Rgb555, 32, hd, &m_hdQuads);

        // Once the intro sweep settles (frame >= 73), overlay interactive MEN_9301..9303 strips.
        if (fi + 1u >= m_men9300.frame_count()) {
            Sf2Sprite* btns[3] = {&m_men9301, &m_men9302, &m_men9303};
            for (int i = 0; i < 3; ++i) {
                const uint32_t bFrame = (m_selectedBtn == i && btns[i]->frame_count() > 1u) ? 1u : 0u;
                btns[i]->blit_to_fb(
                    bFrame, kBtnPosX[i], kBtnPosY[i],
                    m_fb555.data(), kOriginalWidth, kOriginalHeight,
                    SurfacePixelFormat::Rgb555, 32, false, nullptr);
            }
        }
    }

    if (m_showCursor && m_cursorSprite.frame_count() > 0u) {
        if (!m_cursorSprite.blit_anim(
                0u, m_mouseX - 320, m_mouseY - 260, m_fb555.data(), kOriginalWidth, kOriginalHeight,
                SurfacePixelFormat::Rgb555, 32, false, nullptr)) {
            m_cursorSprite.blit_to_fb(
                0u, m_mouseX, m_mouseY, m_fb555.data(), kOriginalWidth, kOriginalHeight,
                SurfacePixelFormat::Rgb555, 32, false, nullptr);
        }
    }

    m_outBgra8.resize(static_cast<size_t>(kOriginalWidth) * static_cast<size_t>(kOriginalHeight) * 4u);
    rgb555_to_bgra8(
        reinterpret_cast<const uint8_t*>(m_fb555.data()),
        kOriginalWidth * 2,
        kOriginalWidth,
        kOriginalHeight,
        true,
        m_outBgra8.data());

    // Evaluate 1x occlusion (e.g. MEN_9301..9303 buttons / Load slots) against the 4x Bucket-B quads
    for (auto it = m_hdQuads.begin(); it != m_hdQuads.end();) {
        if (!evaluate_quad_visibility_and_fade(
                *it,
                reinterpret_cast<const uint8_t*>(m_fb555.data()),
                kOriginalWidth * 2,
                kOriginalWidth,
                kOriginalHeight,
                SurfacePixelFormat::Rgb555,
                true)) {
            it = m_hdQuads.erase(it);
        } else {
            ++it;
        }
    }

    out.bgra8 = m_outBgra8.data();
    out.width = kOriginalWidth;
    out.height = kOriginalHeight;
    out.subtitleUtf8 = nullptr;
    out.maskSubtitleBar = false;
    out.hdQuads = m_hdQuads.empty() ? nullptr : &m_hdQuads;
}

void TitleScene::on_mouse_move(int engX, int engY) {
    m_mouseX = std::clamp(engX, 0, kOriginalWidth - 1);
    m_mouseY = std::clamp(engY, 0, kOriginalHeight - 1);
    m_showCursor = true;
    if (m_mode == TitleScreenMode::Title) {
        for (int i = 0; i < 3; ++i) {
            if (hit_rect(engX, engY, kBtnPosX[i], kBtnPosY[i], kBtnW, kBtnH)) {
                m_selectedBtn = i;
                break;
            }
        }
    } else if (m_mode == TitleScreenMode::LoadMenu) {
        m_loadBackHover = hit_rect(engX, engY, kBackBtnX, kBackBtnY, kBackBtnW, kBackBtnH);
        for (size_t i = 0; i < m_saveSlots.size(); ++i) {
            const int sy = 92 + static_cast<int>(i) * 29;
            if (hit_rect(engX, engY, 204, sy, 384, 26)) {
                m_selectedSaveSlot = static_cast<int>(i);
                break;
            }
        }
    }
}

void TitleScene::on_mouse_click(int engX, int engY, bool rightClick) {
    if (m_mode == TitleScreenMode::IntroFmv1 || m_mode == TitleScreenMode::IntroFmv2) {
        enter_title(0);
        return;
    }
    if (m_mode == TitleScreenMode::LoadMenu) {
        if (rightClick || hit_rect(engX, engY, kBackBtnX, kBackBtnY, kBackBtnW, kBackBtnH)) {
            enter_title(std::max(0, static_cast<int>(m_men9300.frame_count()) - 1));
            return;
        }
        for (size_t i = 0; i < m_saveSlots.size(); ++i) {
            const int sy = 92 + static_cast<int>(i) * 29;
            if (hit_rect(engX, engY, 204, sy, 384, 26)) {
                m_selectedSaveSlot = static_cast<int>(i);
                if (m_saveSlots[i].exists) {
                    m_selectedSaveRelPath = m_saveSlots[i].relPath;
                }
                break;
            }
        }
        return;
    }
    if (m_mode == TitleScreenMode::Title && !rightClick) {
        const int settled = std::max(0, static_cast<int>(m_men9300.frame_count()) - 1);
        if (m_titleFrame < settled) {
            m_titleFrame = settled;
            return;
        }
        for (int i = 0; i < 3; ++i) {
            if (hit_rect(engX, engY, kBtnPosX[i], kBtnPosY[i], kBtnW, kBtnH)) {
                m_selectedBtn = i;
                if (i == 0) {
                    m_newGameStarted = true;
                } else if (i == 1) {
                    enter_load_menu();
                } else if (i == 2) {
                    m_quitRequested = true;
                }
                break;
            }
        }
    }
}

void TitleScene::on_key_down(int vKey) {
    if (m_mode == TitleScreenMode::IntroFmv1 || m_mode == TitleScreenMode::IntroFmv2) {
        if (vKey == VK_ESCAPE || vKey == VK_SPACE || vKey == VK_RETURN) {
            enter_title(0);
        }
        return;
    }
    if (m_mode == TitleScreenMode::LoadMenu) {
        if (vKey == VK_ESCAPE) {
            enter_title(std::max(0, static_cast<int>(m_men9300.frame_count()) - 1));
        } else if (vKey == VK_UP && !m_saveSlots.empty()) {
            const int n = static_cast<int>(m_saveSlots.size());
            m_selectedSaveSlot = (m_selectedSaveSlot + n - 1) % n;
        } else if (vKey == VK_DOWN && !m_saveSlots.empty()) {
            const int n = static_cast<int>(m_saveSlots.size());
            m_selectedSaveSlot = (m_selectedSaveSlot + 1) % n;
        } else if ((vKey == VK_RETURN || vKey == VK_SPACE) &&
                   m_selectedSaveSlot >= 0 &&
                   static_cast<size_t>(m_selectedSaveSlot) < m_saveSlots.size() &&
                   m_saveSlots[static_cast<size_t>(m_selectedSaveSlot)].exists) {
            m_selectedSaveRelPath = m_saveSlots[static_cast<size_t>(m_selectedSaveSlot)].relPath;
        }
        return;
    }
    if (m_mode == TitleScreenMode::Title) {
        const int settled = std::max(0, static_cast<int>(m_men9300.frame_count()) - 1);
        if (m_titleFrame < settled) {
            if (vKey == VK_ESCAPE || vKey == VK_SPACE || vKey == VK_RETURN) {
                m_titleFrame = settled;
            }
            return;
        }
        if (vKey == VK_LEFT || vKey == VK_UP) {
            m_selectedBtn = (m_selectedBtn + 2) % 3;
        } else if (vKey == VK_RIGHT || vKey == VK_DOWN) {
            m_selectedBtn = (m_selectedBtn + 1) % 3;
        } else if (vKey == VK_RETURN || vKey == VK_SPACE) {
            if (m_selectedBtn == 0) {
                m_newGameStarted = true;
            } else if (m_selectedBtn == 1) {
                enter_load_menu();
            } else {
                m_quitRequested = true;
            }
        } else if (vKey == VK_ESCAPE) {
            m_quitRequested = true;
        }
    }
}

} // namespace hsj
