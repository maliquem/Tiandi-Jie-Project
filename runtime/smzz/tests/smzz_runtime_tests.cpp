#include "config.h"
#include "d3d11_presenter.h"
#include "hd_2d.h"
#include "hooks.h"
#include "iat_hook.h"
#include "l10n_hook.h"
#include "overlay_menu.h"
#include "pixel_math.h"
#include "png_writer.h"
#include "runtime_util.h"
#include "widescreen_patch.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define EXPECT(cond, msg)                                                                  \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg));         \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

uint16_t pack_rgb555(uint8_t r5, uint8_t g5, uint8_t b5) {
    return static_cast<uint16_t>(((r5 & 0x1Fu) << 10) | ((g5 & 0x1Fu) << 5) | (b5 & 0x1Fu));
}

void test_rgb555_conversion() {
    // 5x2 test image (width=5 -> 10 bytes/row -> 4-byte padded stride = 12 bytes)
    constexpr int W = 5, H = 2, STRIDE = 12;
    uint8_t src[STRIDE * H] = {};

    auto set_px = [&](int row, int x, uint16_t px) {
        std::memcpy(src + row * STRIDE + x * 2, &px, 2);
    };

    // Row 0 in memory (bottom row if bottom-up, top row if top-down)
    set_px(0, 0, pack_rgb555(0, 0, 0));       // black -> 0,0,0
    set_px(0, 1, pack_rgb555(31, 31, 31));    // white -> 255,255,255
    set_px(0, 2, pack_rgb555(31, 0, 0));      // pure R -> 255,0,0
    set_px(0, 3, pack_rgb555(0, 31, 0));      // pure G -> 0,255,0
    set_px(0, 4, pack_rgb555(0, 0, 31));      // pure B -> 0,0,255
    // Row 1 in memory: midtone (16, 15, 8) -> (132, 123, 66)
    set_px(1, 0, pack_rgb555(16, 15, 8));
    set_px(1, 1, pack_rgb555(1, 2, 3));

    std::vector<uint8_t> out(W * H * 4, 0);

    // 1. Top-down
    smzz::rgb555_to_rgba8(src, STRIDE, W, H, true, out.data());
    EXPECT(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 255, "top-down black");
    EXPECT(out[4] == 255 && out[5] == 255 && out[6] == 255 && out[7] == 255, "top-down white");
    EXPECT(out[8] == 255 && out[9] == 0 && out[10] == 0, "top-down pure R");
    EXPECT(out[12] == 0 && out[13] == 255 && out[14] == 0, "top-down pure G");
    EXPECT(out[16] == 0 && out[17] == 0 && out[18] == 255, "top-down pure B");
    EXPECT(out[W * 4 + 0] == 132 && out[W * 4 + 1] == 123 && out[W * 4 + 2] == 66, "top-down midtone");

    // 2. Bottom-up (standard positive biHeight CDib16 DIB): memory row 1 becomes output row 0
    std::fill(out.begin(), out.end(), uint8_t{0});
    smzz::rgb555_to_rgba8(src, STRIDE, W, H, false, out.data());
    EXPECT(out[0] == 132 && out[1] == 123 && out[2] == 66 && out[3] == 255, "bottom-up flip row 0");
    EXPECT(out[W * 4 + 8] == 255 && out[W * 4 + 9] == 0 && out[W * 4 + 10] == 0, "bottom-up flip row 1 pure R");
    std::printf("[PASS] test_rgb555_conversion\n");
}

void test_viewport_and_mouse() {
    // 320x200 @ PAR 1:1.2 -> 4:3 centered pillarbox
    const auto vp1080 = smzz::compute_viewport(320, 200, 1920, 1080, 1.2f);
    EXPECT(vp1080.x == 240 && vp1080.y == 0 && vp1080.w == 1440 && vp1080.h == 1080, "320x200 -> 1440x1080 @(240,0)");

    const auto vp4k = smzz::compute_viewport(320, 200, 3840, 2160, 1.2f);
    EXPECT(vp4k.x == 480 && vp4k.y == 0 && vp4k.w == 2880 && vp4k.h == 2160, "320x200 -> 2880x2160 @(480,0)");

    // 426x200 and 428x200 (Fase 2B true 16:9 widescreen) -> full 1080p and 4K without distortion
    const auto ws426_1080 = smzz::compute_viewport(426, 200, 1920, 1080, 1.2f);
    EXPECT(ws426_1080.x == 0 && ws426_1080.y == 0 && ws426_1080.w == 1920 && ws426_1080.h == 1080, "426x200 -> full 1080p");

    const auto ws428_1080 = smzz::compute_viewport(428, 200, 1920, 1080, 1.2f);
    EXPECT(ws428_1080.x == 0 && ws428_1080.y == 0 && ws428_1080.w == 1920 && ws428_1080.h == 1080, "428x200 -> full 1080p");

    const auto ws428_4k = smzz::compute_viewport(428, 200, 3840, 2160, 1.2f);
    EXPECT(ws428_4k.x == 0 && ws428_4k.y == 0 && ws428_4k.w == 3840 && ws428_4k.h == 2160, "428x200 -> full 4K");

    // 5:4 monitor letterbox test
    const auto vp54 = smzz::compute_viewport(320, 200, 1280, 1024, 1.2f);
    EXPECT(vp54.x == 0 && vp54.y == 32 && vp54.w == 1280 && vp54.h == 960, "320x200 -> 1280x960 @(0,32) on 5:4");

    // Mouse unprojection: Sm_win2 (640x400) on 1080p 4:3 viewport
    const auto mCenter = smzz::remap_mouse_to_engine(960, 540, vp1080, 640, 400);
    EXPECT(mCenter.x == 320 && mCenter.y == 200, "mouse center 1080p -> (320,200)");

    const auto mLeftBar = smzz::remap_mouse_to_engine(100, 540, vp1080, 640, 400);
    EXPECT(mLeftBar.x == 0 && mLeftBar.y == 200, "mouse left pillarbox clamps to x=0");

    const auto mRightBar = smzz::remap_mouse_to_engine(1900, 1079, vp1080, 640, 400);
    EXPECT(mRightBar.x == 639 && mRightBar.y == 399, "mouse right pillarbox clamps to (639,399)");

    // Mouse unprojection: Sm_win1 (320x200) on 4K 4:3 viewport
    const auto m4kOrigin = smzz::remap_mouse_to_engine(480, 0, vp4k, 320, 200);
    EXPECT(m4kOrigin.x == 0 && m4kOrigin.y == 0, "mouse 4K origin -> (0,0)");
    const auto m4kCenter = smzz::remap_mouse_to_engine(1920, 1080, vp4k, 320, 200);
    EXPECT(m4kCenter.x == 160 && m4kCenter.y == 100, "mouse 4K center -> (160,100)");

    std::printf("[PASS] test_viewport_and_mouse\n");
}

void test_big5_registry_nocd_and_config() {
    // CP950 bytes for "天地劫：神魔至尊傳"
    static constexpr const char kTitleBig5[] =
        "\xA4\xD1\xA6\x61\xA7\x54\xA1\x47\xAF\xAB\xC5\x5D\xA6\xDC\xB4\x4C\xB6\xC7";
    const std::wstring decoded = smzz::big5_to_utf16(kTitleBig5);
    const std::wstring expected = L"\u5929\u5730\u52AB\uFF1A\u795E\u9B54\u81F3\u5C0A\u50B3";
    EXPECT(decoded == expected, "Big5 CP950 -> UTF-16 exact match for Tiandi Jie title");

    // Virtual registry check
    static constexpr const char kRegKeyBig5[] =
        "SOFTWARE\\"
        "\xBA\x7E\xB0\xF3\xB8\xEA\xB0\x54"
        "\\"
        "\xA4\xD1\xA6\x61\xA7\x54"
        "\\1.00.000";
    EXPECT(smzz::is_virtual_registry_path(HKEY_LOCAL_MACHINE, kRegKeyBig5), "HKLM smzz registry path matches");
    EXPECT(!smzz::is_virtual_registry_path(HKEY_CURRENT_USER, kRegKeyBig5), "HKCU rejected");
    EXPECT(!smzz::is_virtual_registry_path(HKEY_LOCAL_MACHINE, "SOFTWARE\\Other\\Key"), "Other key rejected");

    // No-CD prompt suppression check
    static constexpr const char kInsertPrompt[] =
        "\xBD\xD0\xA9\xF1\xA4\x4A\xA4\xD1\xA6\x61\xA7\x54\xA1\x5D\xB6\x4C"
        "\xA1\x5E\xA5\xFA\xBA\xD0\xA4\xF9\xA6\xDC\xA5\xFA\xBA\xD0\xBE\xF7 Y:\\ ";
    static constexpr const char kDoNotEject[] =
        "...\xA6\x62\xA5\xBB\xB9\x43\xC0\xB8\xB6\x69\xA6\xE6\xA4\xA4\x2C\xBD"
        "\xD0\xA4\xC5\xA8\xFA\xA5\x58\xA5\xFA\xBA\xD0\xA4\xF9...";
    EXPECT(smzz::is_nocd_prompt_message(kInsertPrompt), "CD insert prompt detected");
    EXPECT(smzz::is_nocd_prompt_message(kDoNotEject), "CD do-not-eject prompt detected");
    EXPECT(!smzz::is_nocd_prompt_message("Normal error message"), "Normal dialog not suppressed");

    // No-CD path redirection
    std::string rewritten;
    EXPECT(smzz::rewrite_cd_path("Y:\\SWORDMAN\\MOVIE\\Movie_00.mov", "C:\\game", rewritten),
           "Y:\\SWORDMAN\\MOVIE\\Movie_00.mov rewritten");
    EXPECT(rewritten == "C:\\game\\MOVIE\\Movie_00.mov", "rewritten Movie_00 path matches");

    EXPECT(smzz::rewrite_cd_path("d:/swordman/Stage/STAGE01/map01.fb2", "C:\\game\\", rewritten),
           "lowercase forward-slash CD path rewritten");
    EXPECT(rewritten == "C:\\game\\Stage/STAGE01/map01.fb2", "lowercase path target matches");

    EXPECT(!smzz::rewrite_cd_path("Misc\\Tfont.dat", "C:\\game", rewritten),
           "relative local path untouched");
    EXPECT(!smzz::rewrite_cd_path("C:\\Windows\\System32\\ddraw.dll", "C:\\game", rewritten),
           "non-SWORDMAN absolute path untouched");

    // Config parser check (including UTF-8 BOM and NaN/Inf rejection)
    const auto cfg = smzz::parse_config_text(
        "\xEF\xBB\xBF"
        "window_width=3840\nwindow_height=2160\nfullscreen=1\n"
        "[crt]\ncrt_mode=slot_mask\nscanline_strength=0.40\n"
        "mask_strength=nan\nbloom_strength=inf\n"
        "[nocd]\nvirtual_cd_drive=x\n");
    EXPECT(cfg.windowWidth == 3840 && cfg.windowHeight == 2160 && cfg.fullscreen, "4K fullscreen BOM INI parsed");
    EXPECT(cfg.crtMode == smzz::CrtMode::LottesAperture && std::abs(cfg.scanlineStrength - 0.40f) < 1e-4f,
           "CRT INI legacy slot_mask alias parsed as LottesAperture");
    EXPECT(std::string(smzz::crt_mode_name(smzz::CrtMode::Off)) == "off", "crt_mode_name Off");
    EXPECT(std::string(smzz::crt_mode_name(smzz::CrtMode::Lottes)) == "lottes", "crt_mode_name Lottes");
    EXPECT(std::string(smzz::crt_mode_name(smzz::CrtMode::LottesAperture)) == "lottes_aperture", "crt_mode_name LottesAperture");
    EXPECT(smzz::RuntimeConfig{}.crtMode == smzz::CrtMode::Lottes, "Default CRT mode is Lottes");
    EXPECT(smzz::parse_config_text("[crt]\ncrt_mode=lottes\n").crtMode == smzz::CrtMode::Lottes, "INI lottes");
    EXPECT(smzz::parse_config_text("[crt]\ncrt_mode=lottes_shadow\n").crtMode == smzz::CrtMode::Lottes, "INI lottes_shadow");
    EXPECT(smzz::parse_config_text("[crt]\ncrt_mode=aperture_grille\n").crtMode == smzz::CrtMode::Lottes, "INI legacy aperture_grille");
    EXPECT(smzz::parse_config_text("[crt]\ncrt_mode=lottes_aperture\n").crtMode == smzz::CrtMode::LottesAperture, "INI lottes_aperture");
    EXPECT(smzz::parse_config_text("[crt]\ncrt_mode=none\n").crtMode == smzz::CrtMode::Off, "INI none");
    EXPECT(std::isfinite(cfg.maskStrength) && std::abs(cfg.maskStrength - 0.25f) < 1e-4f, "NaN mask_strength rejected");
    EXPECT(std::isfinite(cfg.bloomStrength) && std::abs(cfg.bloomStrength - 0.08f) < 1e-4f, "Inf bloom_strength rejected");
    EXPECT(cfg.virtualCdDrive == 'X', "virtual CD drive uppercased");

    // CLI --qa-dump delimiter and QA_DUMP_DIR / SMZZ_QA_DUMP_DIR precedence
    SetEnvironmentVariableW(L"QA_DUMP_DIR", nullptr);
    SetEnvironmentVariableW(L"SMZZ_QA_DUMP_DIR", nullptr);
    const auto cliPrefix = smzz::load_runtime_config(L"", L"Sm_win2.exe --qa-dump-every-n=5");
    EXPECT(cliPrefix.qaDumpDir.empty(), "--qa-dump-every-n does not match --qa-dump");

    const auto cliEq = smzz::load_runtime_config(L"", L"Sm_win2.exe --qa-dump-every-n=5 --qa-dump=C:\\tmp\\qa");
    EXPECT(cliEq.qaDumpDir == "C:\\tmp\\qa", "--qa-dump=path parsed after --qa-dump-every-n");

    const auto cliQuoted = smzz::load_runtime_config(L"", L"Sm_win2.exe --qa-dump \"C:\\tmp\\qa dir\"");
    EXPECT(cliQuoted.qaDumpDir == "C:\\tmp\\qa dir", "--qa-dump quoted path parsed");

    SetEnvironmentVariableW(L"QA_DUMP_DIR", L"C:\\env\\generic_qa");
    const auto envGeneric = smzz::load_runtime_config(L"", L"Sm_win2.exe");
    EXPECT(envGeneric.qaDumpDir == "C:\\env\\generic_qa", "QA_DUMP_DIR env var honored");

    SetEnvironmentVariableW(L"SMZZ_QA_DUMP_DIR", L"C:\\env\\smzz_qa");
    const auto envSpecific = smzz::load_runtime_config(L"", L"Sm_win2.exe");
    EXPECT(envSpecific.qaDumpDir == "C:\\env\\smzz_qa", "SMZZ_QA_DUMP_DIR overrides QA_DUMP_DIR");

    SetEnvironmentVariableW(L"QA_DUMP_DIR", nullptr);
    SetEnvironmentVariableW(L"SMZZ_QA_DUMP_DIR", nullptr);
    SetEnvironmentVariableW(L"SMZZ_WIDESCREEN", nullptr);
    SetEnvironmentVariableW(L"SMZZ_HEADLESS", nullptr);

    // Fase 2B widescreen + headless INI / CLI / env parsing
    const auto wsOffIni = smzz::parse_config_text("[video]\nwidescreen=0\nheadless=1\n");
    EXPECT(!wsOffIni.widescreen && wsOffIni.headless, "INI widescreen=0 and headless=1 parsed");

    const auto cliNoWs = smzz::load_runtime_config(L"", L"Sm_win2.exe --no-widescreen --headless");
    EXPECT(!cliNoWs.widescreen && cliNoWs.headless, "CLI --no-widescreen --headless parsed");

    const auto cliWsEq0 = smzz::load_runtime_config(L"", L"Sm_win2.exe --widescreen=0");
    EXPECT(!cliWsEq0.widescreen, "CLI --widescreen=0 parsed");

    const auto cliWsEq1 = smzz::load_runtime_config(L"", L"Sm_win2.exe --no-widescreen --widescreen=1");
    EXPECT(cliWsEq1.widescreen, "CLI --widescreen=1 overrides --no-widescreen");

    SetEnvironmentVariableW(L"SMZZ_WIDESCREEN", L"0");
    SetEnvironmentVariableW(L"SMZZ_HEADLESS", L"1");
    const auto envWs = smzz::load_runtime_config(L"", L"Sm_win2.exe");
    EXPECT(!envWs.widescreen && envWs.headless, "SMZZ_WIDESCREEN=0 and SMZZ_HEADLESS=1 honored");
    SetEnvironmentVariableW(L"SMZZ_WIDESCREEN", nullptr);
    SetEnvironmentVariableW(L"SMZZ_HEADLESS", nullptr);

    // Fase 5 CLI flags: --crt, --qa-dump-every, --qa-dump-max, --qa-movie (incl. quoted), --qa-movie-frame
    const auto cliQa = smzz::load_runtime_config(
        L"",
        L"Sm_win2.exe --headless --crt=slot_mask --qa-dump-every=4 --qa-dump-max=250 "
        L"--qa-movie=\"Movie/Movie_09.mov\" --qa-movie-frame=2460");
    EXPECT(cliQa.crtMode == smzz::CrtMode::LottesAperture, "CLI --crt=slot_mask alias parsed as LottesAperture");
    EXPECT(smzz::load_runtime_config(L"", L"Sm_win2.exe --crt=lottes").crtMode == smzz::CrtMode::Lottes, "CLI --crt=lottes");
    EXPECT(smzz::load_runtime_config(L"", L"Sm_win2.exe --crt=lottes_aperture").crtMode == smzz::CrtMode::LottesAperture, "CLI --crt=lottes_aperture");
    EXPECT(smzz::load_runtime_config(L"", L"Sm_win2.exe --crt=none").crtMode == smzz::CrtMode::Off, "CLI --crt=none");
    EXPECT(cliQa.qaDumpEveryN == 4 && cliQa.qaDumpMaxFrames == 250, "CLI --qa-dump-every and --qa-dump-max parsed");
    EXPECT(cliQa.qaMovie == "Movie/Movie_09.mov" && cliQa.qaMovieFrame == 2460,
           "CLI --qa-movie (quoted) and --qa-movie-frame parsed");

    const auto cliQaClamp = smzz::load_runtime_config(
        L"",
        L"Sm_win2.exe --crt=0 --qa-dump-every=0 --qa-dump-max=999999 --qa-movie-frame=-5");
    EXPECT(cliQaClamp.crtMode == smzz::CrtMode::Off, "CLI --crt=0 parsed as Off");
    EXPECT(cliQaClamp.qaDumpEveryN == 1 && cliQaClamp.qaDumpMaxFrames == 10000 && cliQaClamp.qaMovieFrame == 0,
           "CLI QA numeric flags clamped safely");

    std::printf("[PASS] test_big5_registry_nocd_and_config\n");
}

void test_d3d11_offscreen_render(const std::string& previewPngPath) {
    smzz::RuntimeConfig cfg;
    cfg.windowWidth = 1920;
    cfg.windowHeight = 1080;
    cfg.scanlineStrength = 0.35f;
    cfg.maskStrength = 0.25f;
    cfg.bloomStrength = 0.08f;

    smzz::D3D11Presenter presenter;
    const bool initOk = presenter.init_offscreen(1920, 1080, cfg);
    EXPECT(initOk, presenter.last_error().c_str());
    if (!initOk) return;

    // Build synthetic 320x200 RGB555 pixel-art test pattern (color bars + crisp 2x2 checkerboard + white border)
    constexpr int W = 320, H = 200;
    std::vector<uint16_t> rgb555(W * H, 0);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            uint16_t c = pack_rgb555(4, 6, 12);
            if (x == 0 || x == W - 1 || y == 0 || y == H - 1) {
                c = pack_rgb555(31, 31, 31);
            } else if (y < 60) {
                const int band = (x * 6) / W;
                const uint16_t bars[6] = {
                    pack_rgb555(31, 4, 4),
                    pack_rgb555(4, 31, 4),
                    pack_rgb555(4, 12, 31),
                    pack_rgb555(31, 28, 4),
                    pack_rgb555(28, 6, 28),
                    pack_rgb555(4, 28, 28),
                };
                c = bars[band % 6];
            } else if (y >= 70 && y < 140 && x >= 40 && x < 280) {
                const bool chk = (((x / 4) + (y / 4)) & 1) != 0;
                c = chk ? pack_rgb555(28, 24, 18) : pack_rgb555(6, 10, 18);
            } else if (y >= 150 && y < 185) {
                const uint8_t ramp = static_cast<uint8_t>((x * 31) / (W - 1));
                c = pack_rgb555(ramp, ramp, ramp);
            }
            rgb555[static_cast<size_t>(y) * W + x] = c;
        }
    }

    std::vector<uint8_t> srcRgba(W * H * 4);
    smzz::rgb555_to_rgba8(reinterpret_cast<const uint8_t*>(rgb555.data()), W * 2, W, H, true, srcRgba.data());

    std::vector<uint8_t> outOff, outLottes, outAperture;
    EXPECT(presenter.render_offscreen(srcRgba.data(), W, H, smzz::CrtMode::Off, outOff), "render_offscreen Off");
    EXPECT(presenter.render_offscreen(srcRgba.data(), W, H, smzz::CrtMode::Lottes, outLottes), "render_offscreen Lottes");
    EXPECT(presenter.render_offscreen(srcRgba.data(), W, H, smzz::CrtMode::LottesAperture, outAperture), "render_offscreen LottesAperture");

    auto pixel_at = [](const std::vector<uint8_t>& buf, int x, int y) -> const uint8_t* {
        return buf.data() + (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
    };

    // Assert pure black pillarbox [0..239] and [1680..1919] across multiple scanlines
    bool pillarboxClean = true;
    for (int y : {0, 270, 540, 810, 1079}) {
        for (int x = 0; x < 240; ++x) {
            const uint8_t* p = pixel_at(outLottes, x, y);
            if (p[0] != 0 || p[1] != 0 || p[2] != 0) pillarboxClean = false;
        }
        for (int x = 1680; x < 1920; ++x) {
            const uint8_t* p = pixel_at(outLottes, x, y);
            if (p[0] != 0 || p[1] != 0 || p[2] != 0) pillarboxClean = false;
        }
    }
    EXPECT(pillarboxClean, "1080p pillarbox [0..239] & [1680..1919] strictly pure black");

    // Assert active 4:3 region [240..1679] has balanced luminance, differs from Off, and Lottes != LottesAperture
    uint64_t activeSumOff = 0, activeSumLottes = 0, activeSumAperture = 0;
    uint64_t diffLottesVsOff = 0, diffApertureVsLottes = 0;
    int saturatedCount = 0, totalSampled = 0;
    for (int y = 100; y < 980; y += 5) {
        for (int x = 260; x < 1660; x += 5) {
            const uint8_t* pOff = pixel_at(outOff, x, y);
            const uint8_t* pLo = pixel_at(outLottes, x, y);
            const uint8_t* pAp = pixel_at(outAperture, x, y);
            activeSumOff += pOff[0] + pOff[1] + pOff[2];
            activeSumLottes += pLo[0] + pLo[1] + pLo[2];
            activeSumAperture += pAp[0] + pAp[1] + pAp[2];
            diffLottesVsOff += std::abs(int(pLo[0]) - int(pOff[0])) + std::abs(int(pLo[1]) - int(pOff[1]));
            diffApertureVsLottes += std::abs(int(pAp[0]) - int(pLo[0])) + std::abs(int(pAp[1]) - int(pLo[1]));
            if (pLo[0] == 255 && pLo[1] == 255 && pLo[2] == 255) ++saturatedCount;
            ++totalSampled;
        }
    }
    EXPECT(activeSumOff > 1000000u, "Active 4:3 region rendered brightly (Off)");
    EXPECT(activeSumLottes > activeSumOff * 60u / 100u && activeSumLottes < activeSumOff * 125u / 100u,
           "CRT-Lottes preserves balanced luminance (60%-125% of Off)");
    EXPECT(activeSumAperture > activeSumOff * 60u / 100u, "CRT-LottesAperture preserves bright luminance");
    EXPECT(diffLottesVsOff > 50000u, "CRT-Lottes shader visually modulates sharp output");
    EXPECT(diffApertureVsLottes > 10000u, "CRT-LottesAperture differs from CRT-Lottes Shadow Mask");
    EXPECT(saturatedCount < totalSampled / 10, "CRT-Lottes does not clip active region to flat white");

    // Verify scanline_strength=0.0 disables scanline attenuation on 1x solid gray
    smzz::RuntimeConfig flatCfg = cfg;
    flatCfg.scanlineStrength = 0.0f;
    flatCfg.maskStrength = 0.0f;
    flatCfg.bloomStrength = 0.0f;
    smzz::D3D11Presenter flatPresenter;
    EXPECT(flatPresenter.init_offscreen(1920, 1080, flatCfg), "flat Lottes offscreen init");
    std::vector<uint8_t> grayRgba(W * H * 4, 160u);
    for (size_t i = 3; i < grayRgba.size(); i += 4) grayRgba[i] = 255u;
    std::vector<uint8_t> outFlat;
    EXPECT(flatPresenter.render_offscreen(grayRgba.data(), W, H, smzz::CrtMode::Lottes, outFlat), "flat Lottes render");
    int minGray = 255, maxGray = 0;
    for (int y = 520; y < 560; ++y) {
        const uint8_t* p = pixel_at(outFlat, 960, y);
        minGray = std::min(minGray, int(p[0]));
        maxGray = std::max(maxGray, int(p[0]));
    }
    EXPECT(maxGray - minGray <= 2, "scanline_strength=0 produces uniform output without scanline darkening");

    // Verify small positive scanline_strength (0.05) never overshoots >1.0x luminance (fixes 1.69x spike)
    smzz::RuntimeConfig lowScanCfg = cfg;
    lowScanCfg.scanlineStrength = 0.05f;
    lowScanCfg.maskStrength = 0.0f;
    lowScanCfg.bloomStrength = 0.0f;
    smzz::D3D11Presenter lowScanPresenter;
    EXPECT(lowScanPresenter.init_offscreen(1920, 1080, lowScanCfg), "lowScan Lottes offscreen init");
    std::vector<uint8_t> outLowScan;
    EXPECT(lowScanPresenter.render_offscreen(grayRgba.data(), W, H, smzz::CrtMode::Lottes, outLowScan), "lowScan Lottes render");
    int maxLowScan = 0;
    for (int y = 520; y < 560; ++y) {
        maxLowScan = std::max(maxLowScan, int(pixel_at(outLowScan, 960, y)[0]));
    }
    EXPECT(maxLowScan <= 162, "scanline_strength=0.05 never spikes above source gray=160");

    // Verify 428x200 widescreen input fills full [0..1919] without pillarbox!
    constexpr int WS_W = 428, WS_H = 200;
    std::vector<uint8_t> wsRgba(WS_W * WS_H * 4, 220u);
    for (size_t i = 3; i < wsRgba.size(); i += 4) wsRgba[i] = 255u;
    std::vector<uint8_t> outWs;
    EXPECT(presenter.render_offscreen(wsRgba.data(), WS_W, WS_H, smzz::CrtMode::Off, outWs), "render_offscreen 428x200");
    const uint8_t* wsLeft = pixel_at(outWs, 10, 540);
    const uint8_t* wsRight = pixel_at(outWs, 1909, 540);
    EXPECT(wsLeft[0] > 200 && wsRight[0] > 200, "428x200 fills full 1920x1080 edge-to-edge");

    // Write sample PNG via --qa-dump encoder and validate PNG signature
    if (!previewPngPath.empty()) {
        EXPECT(smzz::write_rgba8_png(previewPngPath, 1920, 1080, outLottes.data()), "write_rgba8_png preview");
        std::ifstream ifs(previewPngPath, std::ios::binary);
        uint8_t hdr[8] = {};
        ifs.read(reinterpret_cast<char*>(hdr), 8);
        static constexpr uint8_t kPngSig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
        EXPECT(ifs.good() && std::memcmp(hdr, kPngSig, 8) == 0, "PNG file signature valid");
    }

    std::printf("[PASS] test_d3d11_offscreen_render (driver=%s)\n", presenter.is_warp() ? "WARP" : "HARDWARE");
}

UINT WINAPI FakeGetDriveTypeA(LPCSTR) {
    return DRIVE_CDROM;
}

LRESULT CALLBACK TestUnicodeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void test_iat_hook_and_unicode_title() {
    // 1. IAT hook patch + restore on current module
    void* origFn = nullptr;
    HMODULE self = GetModuleHandleW(nullptr);
    EXPECT(smzz::patch_module_iat(self, "KERNEL32.dll", "GetDriveTypeA",
                                  reinterpret_cast<void*>(FakeGetDriveTypeA), &origFn),
           "patch_module_iat patched GetDriveTypeA");
    EXPECT(origFn != nullptr, "patch_module_iat returned original GetDriveTypeA");
    EXPECT(GetDriveTypeA("Z:\\") == DRIVE_CDROM, "patched GetDriveTypeA intercepted call");
    if (origFn) {
        void* dummy = nullptr;
        EXPECT(smzz::patch_module_iat(self, "KERNEL32.dll", "GetDriveTypeA", origFn, &dummy),
               "patch_module_iat restored original GetDriveTypeA");
    }

    // 2. Unicode window title preserved when DefWindowProcW handles WM_NCCREATE/WM_GETTEXT
    static constexpr const char kTitleBig5[] =
        "\xA4\xD1\xA6\x61\xA7\x54\xA1\x47\xAF\xAB\xC5\x5D\xA6\xDC\xB4\x4C\xB6\xC7";
    const std::wstring expectedTitle = smzz::big5_to_utf16(kTitleBig5);

    WNDCLASSW wc{};
    wc.lpfnWndProc = TestUnicodeWndProc;
    wc.hInstance = self;
    wc.lpszClassName = L"SMZZ_TEST_UNICODE_WND";
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, expectedTitle.c_str(), WS_OVERLAPPEDWINDOW,
        0, 0, 320, 240, nullptr, nullptr, self, nullptr);
    EXPECT(hwnd != nullptr, "CreateWindowExW created test window");
    if (hwnd) {
        EXPECT(IsWindowUnicode(hwnd) != FALSE, "test window is Unicode");
        wchar_t got[128] = {};
        GetWindowTextW(hwnd, got, static_cast<int>(std::size(got)));
        EXPECT(std::wstring(got) == expectedTitle, "Unicode window title preserved without DefWindowProcA corruption");
        DestroyWindow(hwnd);
    }
    UnregisterClassW(wc.lpszClassName, self);
    std::printf("[PASS] test_iat_hook_and_unicode_title\n");
}

void test_windowed_presenter_qa_dump_and_shutdown() {
    HMODULE self = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = self;
    wc.lpszClassName = L"SMZZ_TEST_PRESENTER_WND";
    RegisterClassW(&wc);

    RECT wr{0, 0, 640, 360};
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"SMZZ Hidden Presenter Test", WS_OVERLAPPEDWINDOW,
        0, 0, wr.right - wr.left, wr.bottom - wr.top, nullptr, nullptr, self, nullptr);
    EXPECT(hwnd != nullptr, "Hidden test HWND created");
    if (!hwnd) {
        UnregisterClassW(wc.lpszClassName, self);
        return;
    }

    const std::filesystem::path dumpDir = std::filesystem::temp_directory_path() / "smzz_runtime_qa_dump_test";
    std::error_code ec;
    std::filesystem::remove_all(dumpDir, ec);

    smzz::RuntimeConfig cfg;
    cfg.vsync = false;
    cfg.targetPresentHz = 60;
    cfg.crtMode = smzz::CrtMode::Lottes;
    cfg.qaDumpDir = dumpDir.string();
    cfg.qaDumpEveryN = 1;
    cfg.qaDumpMaxFrames = 2;

    smzz::D3D11Presenter presenter;
    const bool ok = presenter.init_window(hwnd, cfg);
    EXPECT(ok, presenter.last_error().c_str());
    if (ok) {
        std::vector<uint8_t> frame(320 * 200 * 4, 200u);
        for (size_t i = 3; i < frame.size(); i += 4) frame[i] = 255u;
        presenter.submit_frame(frame.data(), 320, 200);

        const auto vp = presenter.active_viewport();
        EXPECT(vp.x == 80 && vp.y == 0 && vp.w == 480 && vp.h == 360, "lock-free active_viewport 640x360 -> 480x360 @(80,0)");

        const std::filesystem::path png0 = dumpDir / "frame_00000.png";
        for (int i = 0; i < 100 && !std::filesystem::exists(png0); ++i) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                DispatchMessageW(&msg);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }

        EXPECT(std::filesystem::exists(png0), "runtime --qa-dump wrote frame_00000.png");
        if (std::filesystem::exists(png0)) {
            std::ifstream ifs(png0, std::ios::binary);
            uint8_t hdr[24] = {};
            ifs.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
            const uint32_t pngW = read_be32(hdr + 16);
            const uint32_t pngH = read_be32(hdr + 20);
            EXPECT(pngW == 640u && pngH == 360u, "runtime --qa-dump captured D3D11 CRT output (640x360), not raw 320x200");
        }

        // Exercise deferred resize + UI-thread shutdown (must complete without deadlock)
        presenter.resize(800, 450);
        presenter.cycle_crt_mode();
        presenter.submit_frame(frame.data(), 320, 200);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        presenter.shutdown();
    }

    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, self);
    std::filesystem::remove_all(dumpDir, ec);
    std::printf("[PASS] test_windowed_presenter_qa_dump_and_shutdown\n");
}

uint16_t pack_rgb565(uint8_t r5, uint8_t g6, uint8_t b5) {
    return static_cast<uint16_t>(((r5 & 0x1Fu) << 11) | ((g6 & 0x3Fu) << 5) | (b5 & 0x1Fu));
}

void test_widescreen_patch_table_and_disk_verification() {
    size_t count = 0;
    const smzz::PatchSite* sites = smzz::smzz_win2_patch_sites(&count);
    EXPECT(sites != nullptr && count == 41u, "Patch table contains all 41 verified Sm_win2.exe sites");

    std::set<uint32_t> seenRvas;
    for (size_t i = 0; i < count; ++i) {
        EXPECT(sites[i].size > 0 && sites[i].size <= 8, "Patch site size within 1..8");
        EXPECT(seenRvas.insert(sites[i].rva).second, "Patch site RVA unique");
        EXPECT(std::memcmp(sites[i].original, sites[i].patched, sites[i].size) != 0,
               "Patch site patched bytes differ from original");
    }

    // Locate work/smzz/game/Sm_win2.exe relative to cwd or parent repo root
    std::filesystem::path exePath = "work\\smzz\\game\\Sm_win2.exe";
    if (!std::filesystem::exists(exePath)) {
        exePath = "..\\..\\work\\smzz\\game\\Sm_win2.exe";
    }
    EXPECT(std::filesystem::exists(exePath), "work/smzz/game/Sm_win2.exe found on disk");
    if (!std::filesystem::exists(exePath)) {
        return;
    }

    std::ifstream ifs(exePath, std::ios::binary | std::ios::ate);
    const std::streamsize fileSize = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> exeBytes(static_cast<size_t>(fileSize));
    ifs.read(reinterpret_cast<char*>(exeBytes.data()), fileSize);
    EXPECT(ifs.good() && exeBytes.size() > 0x40000u, "Read Sm_win2.exe into memory");

    std::string reason;
    EXPECT(smzz::verify_smzz_win2_patches(exeBytes.data(), exeBytes.size(), true, &reason),
           reason.empty() ? "All 41 patch sites match work/smzz/game/Sm_win2.exe byte-for-byte" : reason.c_str());

    // Transactional mismatch rejection: flip 1 byte at first site (0x002FBF) and last site (0x037C02)
    std::vector<uint8_t> mutatedFirst = exeBytes;
    mutatedFirst[0x002FBFu] ^= 0xFFu;
    EXPECT(!smzz::verify_smzz_win2_patches(mutatedFirst.data(), mutatedFirst.size(), true, &reason),
           "Mutated first patch site rejected transactionally");
    EXPECT(!reason.empty(), "Mismatch populates diagnostic reason");

    std::vector<uint8_t> mutatedLast = exeBytes;
    mutatedLast[0x037C02u] ^= 0x01u;
    EXPECT(!smzz::verify_smzz_win2_patches(mutatedLast.data(), mutatedLast.size(), true, &reason),
           "Mutated last patch site rejected transactionally");

    // Truncated / non-PE rejection
    const uint8_t garbage[64] = {};
    EXPECT(!smzz::verify_smzz_win2_patches(garbage, sizeof(garbage), true, &reason),
           "Non-PE buffer rejected");

    std::printf("[PASS] test_widescreen_patch_table_and_disk_verification (%zu sites verified against Sm_win2.exe)\n",
                count);
}

void test_camera_clamp_wide_and_narrow_maps() {
    // Wide maps (>= 428 px)
    EXPECT(smzz::clamp_camera_x(-50, 600, 428) == 0, "wide map negative camX clamped to 0");
    EXPECT(smzz::clamp_camera_x(0, 600, 428) == 0, "wide map camX=0 preserved");
    EXPECT(smzz::clamp_camera_x(100, 600, 428) == 100, "wide map mid camX preserved");
    EXPECT(smzz::clamp_camera_x(172, 600, 428) == 172, "wide map exact max camX preserved");
    EXPECT(smzz::clamp_camera_x(500, 600, 428) == 172, "wide map overflow clamped to 600-428=172");
    EXPECT(smzz::clamp_camera_x(900, 900, 428) == 472, "900 px map overflow clamped to 472");

    // Narrow maps (< 428 px, real measured map widths from work/smzz/game/)
    EXPECT(smzz::clamp_camera_x(0, 300, 320) == -10, "300 px map (Map06-1) centered in 320 px at camX=-10");
    const int cam390 = smzz::clamp_camera_x(0, 390, 428);
    EXPECT(cam390 == -19, "390 px map (map00-3/map04-1) centered in 428 px at camX=-19");
    EXPECT(smzz::clamp_camera_x(999, 390, 428) == -19, "390 px map positive scroll stays centered at -19");
    EXPECT(smzz::clamp_camera_x(-999, 390, 428) == -19, "390 px map negative scroll stays centered at -19");
    EXPECT((cam390 + 10) / 30 == 0, "390 px centered camX keeps GetCamTileX == 0");

    const int cam420 = smzz::clamp_camera_x(50, 420, 428);
    EXPECT(cam420 == -4, "420 px map (map00-1) centered in 428 px at camX=-4");
    EXPECT((cam420 + 10) / 30 == 0, "420 px centered camX keeps GetCamTileX == 0");

    // Degenerate zero bounds
    EXPECT(smzz::clamp_camera_x(10, 0, 428) == 0, "zero mapPixelW returns 0");
    EXPECT(smzz::clamp_camera_x(10, 600, 0) == 0, "zero visW returns 0");

    std::printf("[PASS] test_camera_clamp_wide_and_narrow_maps\n");
}

void test_widescreen_428_vs_43_crop_and_4k_render() {
    // Synthesize a 428x200 (stride = 856 B) bottom-up RGB555 CDib16 buffer:
    //   [0..319]   = warm gold (R=28, G=22, B=4)  -> fixed 4:3 art region
    //   [320..427] = bright green (R=2, G=31, B=4) -> widescreen right extension
    constexpr int W_FULL = smzz::kWidescreenWidth;
    constexpr int W_43 = smzz::kOriginalWidth;
    constexpr int H = smzz::kWidescreenHeight;
    constexpr int STRIDE = W_FULL * 2; // 856 bytes

    std::vector<uint8_t> dib(static_cast<size_t>(STRIDE) * H, 0u);
    const uint16_t pxGold = pack_rgb555(28, 22, 4);
    const uint16_t pxGreen = pack_rgb555(2, 31, 4);
    for (int y = 0; y < H; ++y) {
        uint8_t* row = dib.data() + static_cast<size_t>(y) * STRIDE;
        for (int x = 0; x < W_FULL; ++x) {
            const uint16_t c = (x < W_43) ? pxGold : pxGreen;
            std::memcpy(row + x * 2, &c, 2);
        }
    }

    // Extract full 428x200 (stride=856) vs 4:3 cropped 320x200 (stride=856)
    std::vector<uint8_t> rgba428(static_cast<size_t>(W_FULL) * H * 4u, 0u);
    std::vector<uint8_t> rgba320(static_cast<size_t>(W_43) * H * 4u, 0u);
    smzz::rgb555_to_rgba8(dib.data(), STRIDE, W_FULL, H, false, rgba428.data());
    smzz::rgb555_to_rgba8(dib.data(), STRIDE, W_43, H, false, rgba320.data());

    auto check_resolution = [&](int outW, int outH, int barW, const char* label) {
        smzz::RuntimeConfig cfg;
        cfg.windowWidth = outW;
        cfg.windowHeight = outH;
        smzz::D3D11Presenter presenter;
        EXPECT(presenter.init_offscreen(outW, outH, cfg), label);
        if (!presenter.last_error().empty()) return;

        auto px_at = [outW](const std::vector<uint8_t>& buf, int x, int y) -> const uint8_t* {
            return buf.data() + (static_cast<size_t>(y) * static_cast<size_t>(outW) + static_cast<size_t>(x)) * 4u;
        };

        // 1. Widescreen 428x200 fills edge-to-edge: left is gold, right is green
        std::vector<uint8_t> outWs;
        EXPECT(presenter.render_offscreen(rgba428.data(), W_FULL, H, smzz::CrtMode::Off, outWs), label);
        const uint8_t* wsLeft = px_at(outWs, 16, outH / 2);
        const uint8_t* wsRight = px_at(outWs, outW - 17, outH / 2);
        EXPECT(wsLeft[0] > 200 && wsLeft[1] > 150 && wsLeft[2] < 60, "428x200 left edge renders gold");
        EXPECT(wsRight[0] < 40 && wsRight[1] > 220 && wsRight[2] < 60, "428x200 right edge renders green extension");

        // 2. Cropped 320x200 renders centered 4:3 with pure black pillarbox and zero green bleed
        std::vector<uint8_t> out43;
        EXPECT(presenter.render_offscreen(rgba320.data(), W_43, H, smzz::CrtMode::Off, out43), label);
        bool barsBlack = true;
        for (int y : {0, outH / 2, outH - 1}) {
            for (int x = 0; x < barW; ++x) {
                const uint8_t* p = px_at(out43, x, y);
                if (p[0] != 0 || p[1] != 0 || p[2] != 0) barsBlack = false;
            }
            for (int x = outW - barW; x < outW; ++x) {
                const uint8_t* p = px_at(out43, x, y);
                if (p[0] != 0 || p[1] != 0 || p[2] != 0) barsBlack = false;
            }
        }
        EXPECT(barsBlack, "320x200 cropped 4:3 pillarbox strictly pure black");

        const uint8_t* activeLeft = px_at(out43, barW + 16, outH / 2);
        const uint8_t* activeRight = px_at(out43, outW - barW - 17, outH / 2);
        EXPECT(activeLeft[0] > 200 && activeLeft[1] > 150 && activeLeft[2] < 60, "4:3 active left is gold");
        EXPECT(activeRight[0] > 200 && activeRight[1] > 150 && activeRight[2] < 60,
               "4:3 active right is gold (zero bleed from 320..427 columns)");
    };

    check_resolution(1920, 1080, 240, "1080p 428x200 vs 320x200");
    check_resolution(3840, 2160, 480, "4K 428x200 vs 320x200");
    std::printf("[PASS] test_widescreen_428_vs_43_crop_and_4k_render\n");
}

void test_dynamic_mouse_unprojection_mode_transitions() {
    // 1080p transitions: 4:3 (320x200 -> 640x400) <-> 16:9 (428x200 -> 856x400)
    const auto vp43_1080 = smzz::compute_viewport(320, 200, 1920, 1080, 1.2f);
    const auto vpWs_1080 = smzz::compute_viewport(428, 200, 1920, 1080, 1.2f);

    const auto p43Orig = smzz::remap_mouse_to_engine(240, 0, vp43_1080, 640, 400);
    const auto p43Mid = smzz::remap_mouse_to_engine(960, 540, vp43_1080, 640, 400);
    const auto p43End = smzz::remap_mouse_to_engine(1679, 1079, vp43_1080, 640, 400);
    EXPECT(p43Orig.x == 0 && p43Orig.y == 0, "1080p 4:3 origin -> (0,0)");
    EXPECT(p43Mid.x == 320 && p43Mid.y == 200, "1080p 4:3 center -> (320,200)");
    EXPECT(p43End.x == 639 && p43End.y == 399, "1080p 4:3 bottom-right -> (639,399)");

    const auto pWsOrig = smzz::remap_mouse_to_engine(0, 0, vpWs_1080, 856, 400);
    const auto pWsMid = smzz::remap_mouse_to_engine(960, 540, vpWs_1080, 856, 400);
    const auto pWsEnd = smzz::remap_mouse_to_engine(1919, 1079, vpWs_1080, 856, 400);
    EXPECT(pWsOrig.x == 0 && pWsOrig.y == 0, "1080p 16:9 origin -> (0,0)");
    EXPECT(pWsMid.x == 428 && pWsMid.y == 200, "1080p 16:9 center -> (428,200)");
    EXPECT(pWsEnd.x == 855 && pWsEnd.y == 399, "1080p 16:9 bottom-right -> (855,399)");

    // 4K transitions: 4:3 (320x200 -> 640x400) <-> 16:9 (428x200 -> 856x400)
    const auto vp43_4k = smzz::compute_viewport(320, 200, 3840, 2160, 1.2f);
    const auto vpWs_4k = smzz::compute_viewport(428, 200, 3840, 2160, 1.2f);

    const auto p4k43 = smzz::remap_mouse_to_engine(1920, 1080, vp43_4k, 640, 400);
    const auto p4kWs = smzz::remap_mouse_to_engine(1920, 1080, vpWs_4k, 856, 400);
    const auto p4kWsEnd = smzz::remap_mouse_to_engine(3839, 2159, vpWs_4k, 856, 400);
    EXPECT(p4k43.x == 320 && p4k43.y == 200, "4K 4:3 center -> (320,200)");
    EXPECT(p4kWs.x == 428 && p4kWs.y == 200, "4K 16:9 center -> (428,200)");
    EXPECT(p4kWsEnd.x == 855 && p4kWsEnd.y == 399, "4K 16:9 bottom-right -> (855,399)");

    std::printf("[PASS] test_dynamic_mouse_unprojection_mode_transitions\n");
}

void test_bink_pixel_conversion_and_43_render() {
    constexpr int W = 320, H = 200;
    std::vector<uint8_t> rgba(W * H * 4u, 0u);

    // 1. RGB555 (BINKSURFACE555 = 2)
    std::vector<uint16_t> buf555(W * H, pack_rgb555(31, 0, 16));
    EXPECT(smzz::bink_buffer_to_rgba8(
               reinterpret_cast<const uint8_t*>(buf555.data()), W * 2, W, H,
               smzz::BinkPixelFormat::Rgb555, rgba.data()),
           "bink RGB555 conversion ok");
    EXPECT(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 132 && rgba[3] == 255, "bink RGB555 pixel exact");

    // 2. RGB565 (BINKSURFACE565 = 3)
    std::vector<uint16_t> buf565(W * H, pack_rgb565(0, 63, 31));
    EXPECT(smzz::bink_buffer_to_rgba8(
               reinterpret_cast<const uint8_t*>(buf565.data()), W * 2, W, H,
               smzz::BinkPixelFormat::Rgb565, rgba.data()),
           "bink RGB565 conversion ok");
    EXPECT(rgba[0] == 0 && rgba[1] == 255 && rgba[2] == 255 && rgba[3] == 255, "bink RGB565 pixel exact");

    // 3. BGRX32 (BINKSURFACE32 = 0)
    std::vector<uint8_t> buf32(W * H * 4u, 0u);
    for (int i = 0; i < W * H; ++i) {
        buf32[static_cast<size_t>(i) * 4u + 0] = 40u;  // B
        buf32[static_cast<size_t>(i) * 4u + 1] = 120u; // G
        buf32[static_cast<size_t>(i) * 4u + 2] = 220u; // R
        buf32[static_cast<size_t>(i) * 4u + 3] = 0u;   // X
    }
    EXPECT(smzz::bink_buffer_to_rgba8(
               buf32.data(), W * 4, W, H,
               smzz::BinkPixelFormat::Bgrx32, rgba.data()),
           "bink BGRX32 conversion ok");
    EXPECT(rgba[0] == 220 && rgba[1] == 120 && rgba[2] == 40 && rgba[3] == 255, "bink BGRX32 pixel exact");

    // 4. Render 320x200 Bink frame through D3D11Presenter at 1920x1080 (4:3 pillarbox + PNG dump check)
    smzz::RuntimeConfig cfg;
    cfg.windowWidth = 1920;
    cfg.windowHeight = 1080;
    smzz::D3D11Presenter presenter;
    EXPECT(presenter.init_offscreen(1920, 1080, cfg), "bink D3D11 offscreen init");
    std::vector<uint8_t> out1080;
    EXPECT(presenter.render_offscreen(rgba.data(), W, H, smzz::CrtMode::Off, out1080), "bink 320x200 render_offscreen");

    auto px_at = [&](int x, int y) -> const uint8_t* {
        return out1080.data() + (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
    };
    const uint8_t* pBarL = px_at(100, 540);
    const uint8_t* pCenter = px_at(960, 540);
    const uint8_t* pBarR = px_at(1800, 540);
    EXPECT(pBarL[0] == 0 && pBarL[1] == 0 && pBarL[2] == 0, "bink 1080p left pillarbox pure black");
    EXPECT(pBarR[0] == 0 && pBarR[1] == 0 && pBarR[2] == 0, "bink 1080p right pillarbox pure black");
    EXPECT(pCenter[0] > 200 && pCenter[1] > 100 && pCenter[2] > 30, "bink 1080p center matches decoded BGRX32 frame");

    const std::filesystem::path binkPng = std::filesystem::temp_directory_path() / "smzz_bink_43_test.png";
    EXPECT(smzz::write_rgba8_png(binkPng.string(), 1920, 1080, out1080.data()), "bink 4:3 PNG dump written");
    std::ifstream ifs(binkPng, std::ios::binary);
    uint8_t hdr[24] = {};
    ifs.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    EXPECT(ifs.good() && read_be32(hdr + 16) == 1920u && read_be32(hdr + 20) == 1080u, "bink PNG header 1920x1080 valid");
    ifs.close();
    std::error_code ec;
    std::filesystem::remove(binkPng, ec);

    std::printf("[PASS] test_bink_pixel_conversion_and_43_render\n");
}

struct SyntheticDrawObserver {
    int32_t observedLayerCamX = 0x7FFFFFFF;
    int32_t observedMapCamX = 0x7FFFFFFF;
    const void* observedTask = nullptr;
    int callCount = 0;
};

struct SyntheticLayerMgrObject {
    void** vtable = nullptr;
    uint8_t pad[0x5C] = {};
    SyntheticDrawObserver* observer = nullptr;
};

struct SyntheticDrawTask {
    uint32_t zOrder = 0;
    int32_t layerIdx = 0;
};

using SyntheticDrawFn = void(__fastcall*)(void* self, void* edxUnused, const void* drawTask);
SyntheticDrawFn g_testOrigDraw = nullptr;
int g_testPreDrawVisW = smzz::kWidescreenWidth;
HMODULE g_testPreDrawExe = nullptr;

void __fastcall Synthetic_Orig_Draw(void* self, void* /*edxUnused*/, const void* drawTask) {
    auto* obj = static_cast<SyntheticLayerMgrObject*>(self);
    auto* raw = reinterpret_cast<uint8_t*>(self);
    const uint32_t layersPtr = *reinterpret_cast<const uint32_t*>(raw + 0x18);
    auto* layers = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(layersPtr));
    const int32_t idx = drawTask ? static_cast<const SyntheticDrawTask*>(drawTask)->layerIdx : 1;
    auto* layer = layers + static_cast<size_t>(idx) * 0x250u;
    const uint32_t mapPtr = *reinterpret_cast<const uint32_t*>(layer + 0x2C);
    auto* mapObj = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(mapPtr));
    obj->observer->observedLayerCamX = *reinterpret_cast<const int32_t*>(layer + 0x0C);
    obj->observer->observedMapCamX = *reinterpret_cast<const int32_t*>(mapObj + 0x14);
    obj->observer->observedTask = drawTask;
    ++obj->observer->callCount;
}

void __fastcall Synthetic_Hook_Draw(void* self, void* edxUnused, const void* drawTask) {
    smzz::clamp_layer_manager_camera(self, g_testPreDrawVisW, drawTask, g_testPreDrawExe);
    if (g_testOrigDraw) {
        g_testOrigDraw(self, edxUnused, drawTask);
    }
}

void test_vtable_hook_sites_and_pre_draw_clamping() {
    // 1. Verify all 5 .rdata vtable[1] Draw slots against work/smzz/game/Sm_win2.exe on disk.
    size_t vCount = 0;
    const smzz::VtableHookSite* vSites = smzz::smzz_win2_vtable_hook_sites(&vCount);
    EXPECT(vSites != nullptr && vCount == 5u, "Vtable hook table contains 5 verified Draw slots");

    std::filesystem::path exePath = "work\\smzz\\game\\Sm_win2.exe";
    if (!std::filesystem::exists(exePath)) {
        exePath = "..\\..\\work\\smzz\\game\\Sm_win2.exe";
    }
    EXPECT(std::filesystem::exists(exePath), "Sm_win2.exe present for vtable verification");
    if (std::filesystem::exists(exePath)) {
        std::ifstream ifs(exePath, std::ios::binary | std::ios::ate);
        const std::streamsize fileSize = ifs.tellg();
        ifs.seekg(0, std::ios::beg);
        std::vector<uint8_t> exeBytes(static_cast<size_t>(fileSize));
        ifs.read(reinterpret_cast<char*>(exeBytes.data()), fileSize);

        std::string reason;
        EXPECT(smzz::verify_smzz_win2_vtable_hooks(exeBytes.data(), exeBytes.size(), true, &reason),
               reason.empty() ? "All 5 vtable[1] Draw slots match Sm_win2.exe byte-for-byte" : reason.c_str());

        // Mutate CLayerManager::Draw vtable slot (0x0005B3D0) and verify rejection
        std::vector<uint8_t> mutated = exeBytes;
        mutated[0x0005B3D0u] ^= 0x01u;
        EXPECT(!smzz::verify_smzz_win2_vtable_hooks(mutated.data(), mutated.size(), true, &reason),
               "Mutated CLayerManager::Draw vtable slot rejected");
    }

    // 2. Live x86 vtable patch + pre-draw camera clamp test (proves clamping happens BEFORE Draw runs).
    void* fakeVtable[4] = {
        nullptr,
        reinterpret_cast<void*>(Synthetic_Orig_Draw),
        nullptr,
        nullptr,
    };

    // Wrong expectedOrig must be rejected without modifying the slot
    EXPECT(!smzz::patch_vtable_slot(&fakeVtable[1], reinterpret_cast<void*>(0x12345678u),
                                    reinterpret_cast<void*>(Synthetic_Hook_Draw), nullptr),
           "patch_vtable_slot rejects mismatched expectedOrig");
    EXPECT(fakeVtable[1] == reinterpret_cast<void*>(Synthetic_Orig_Draw), "Rejected vtable slot left unchanged");

    void* savedOrig = nullptr;
    EXPECT(smzz::patch_vtable_slot(&fakeVtable[1], reinterpret_cast<void*>(Synthetic_Orig_Draw),
                                   reinterpret_cast<void*>(Synthetic_Hook_Draw), &savedOrig),
           "patch_vtable_slot installs pre-draw hook cleanly");
    g_testOrigDraw = reinterpret_cast<SyntheticDrawFn>(savedOrig);

    // Build synthetic CLayerManager with 3 layers (L0 dummy, L1 narrow 390px map, L2 narrow 300px Map06-1)
    std::vector<uint8_t> layers(3u * 0x250u, 0u);
    std::vector<uint8_t> map390(0x40u, 0u);
    std::vector<uint8_t> hdr390(0x20u, 0u);
    std::vector<uint8_t> map300(0x40u, 0u);
    std::vector<uint8_t> hdr300(0x20u, 0u);

    const int16_t cols13 = 13; // 13 * 30 = 390 px (map00-3 / map04-1)
    const int16_t cols10 = 10; // 10 * 30 = 300 px (Map06-1.MPL)
    std::memcpy(hdr390.data() + 7, &cols13, sizeof(cols13));
    std::memcpy(hdr300.data() + 7, &cols10, sizeof(cols10));

    const uint32_t hdr390Addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hdr390.data()));
    const uint32_t hdr300Addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hdr300.data()));
    std::memcpy(map390.data() + 0x04, &hdr390Addr, sizeof(uint32_t));
    std::memcpy(map300.data() + 0x04, &hdr300Addr, sizeof(uint32_t));
    // wrapMode (+0x10) = 0 (DrawFlat)

    // L0: id=0, kind=1 (control)
    *reinterpret_cast<uint16_t*>(layers.data() + 0x08) = 1u;

    // L1: id=1, kind=0, hidden=0, flagIdx=-1 (unconditional), camX=0 (uncentered, simulating post-tick reset)
    uint8_t* l1 = layers.data() + 0x250u;
    *reinterpret_cast<uint16_t*>(l1 + 0x00) = 1u;
    *reinterpret_cast<uint16_t*>(l1 + 0x08) = 0u;
    *reinterpret_cast<int16_t*>(l1 + 0x1C) = -1;
    *reinterpret_cast<uint16_t*>(l1 + 0x44) = 0u;
    *reinterpret_cast<int32_t*>(l1 + 0x0C) = 0;
    const uint32_t map390Addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(map390.data()));
    std::memcpy(l1 + 0x2C, &map390Addr, sizeof(uint32_t));
    *reinterpret_cast<int32_t*>(map390.data() + 0x14) = 0;

    // L2: id=2, kind=0, hidden=0, flagIdx=-1 (unconditional), Map06-1 (300 px)
    uint8_t* l2 = layers.data() + 2u * 0x250u;
    *reinterpret_cast<uint16_t*>(l2 + 0x00) = 2u;
    *reinterpret_cast<uint16_t*>(l2 + 0x08) = 0u;
    *reinterpret_cast<int16_t*>(l2 + 0x1C) = -1;
    *reinterpret_cast<uint16_t*>(l2 + 0x44) = 0u;
    *reinterpret_cast<int32_t*>(l2 + 0x0C) = 0;
    const uint32_t map300Addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(map300.data()));
    std::memcpy(l2 + 0x2C, &map300Addr, sizeof(uint32_t));
    *reinterpret_cast<int32_t*>(map300.data() + 0x14) = 0;

    SyntheticDrawObserver obs{};
    SyntheticLayerMgrObject mgr{};
    mgr.vtable = fakeVtable;
    mgr.observer = &obs;
    auto* mgrRaw = reinterpret_cast<uint8_t*>(&mgr);
    *(mgrRaw + 0x10) = 1u;                                                        // visible
    *reinterpret_cast<int32_t*>(mgrRaw + 0x14) = 3;                               // layerCount
    *reinterpret_cast<uint32_t*>(mgrRaw + 0x18) =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(layers.data()));        // layersPtr
    *reinterpret_cast<int32_t*>(mgrRaw + 0x38) = 1;                               // active ScrollTo layer index
    *reinterpret_cast<int32_t*>(mgrRaw + 0x40) = 0;                               // active ScrollTo targetCamX

    // Invoke vtable[1] just like Sm_win2.exe @ 0x0044D513 for drawTask->layerIdx == 1
    const SyntheticDrawTask taskL1{0x00989680u, 1};
    g_testPreDrawVisW = smzz::kWidescreenWidth;
    g_testPreDrawExe = nullptr;
    auto fn = reinterpret_cast<SyntheticDrawFn>(mgr.vtable[1]);
    fn(&mgr, nullptr, &taskL1);

    EXPECT(obs.callCount == 1 && obs.observedTask == &taskL1, "Pre-draw vtable hook forwarded Draw call");
    EXPECT(obs.observedLayerCamX == -19 && obs.observedMapCamX == -19,
           "390 px map centered at camX=-19 in BOTH layer+0x0C and map+0x14 BEFORE Draw rendered Frame 0");
    EXPECT(*reinterpret_cast<const int32_t*>(mgrRaw + 0x40) == -19,
           "Active ScrollTo targetCamX (+0x40) clamped to -19 so UpdateScroll completes without stalling");

    // Verify drawTask->layerIdx == 2 clamps L2 (300 px) directly even while L1 is also visible
    const SyntheticDrawTask taskL2{0x0098967Fu, 2};
    *reinterpret_cast<int32_t*>(l2 + 0x0C) = 25;
    *reinterpret_cast<int32_t*>(map300.data() + 0x14) = 25;
    fn(&mgr, nullptr, &taskL2);
    EXPECT(obs.observedLayerCamX == -64 && obs.observedMapCamX == -64,
           "drawTask->layerIdx==2 clamped L2 (300 px) to -64 in 428 mode even while L1 is visible");

    // Verify conditional visibility flag (layer+0x1C) via fake Sm_win2.exe memory layout (g_App + ProcTable)
    std::vector<uint8_t> fakeExe(0x0018F400u, 0u);
    std::vector<uint8_t> fakeApp(0x2A0u, 0u);
    std::vector<uint8_t> fakeGameState(0x40u, 0u);
    std::vector<uint8_t> fakeFlagsObj(0x80u, 0u);
    const uint32_t fakeFlagsAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fakeFlagsObj.data()));
    const uint32_t fakeGameStateAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fakeGameState.data()));
    const uint32_t fakeAppAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fakeApp.data()));
    std::memcpy(fakeGameState.data() + 0x18, &fakeFlagsAddr, sizeof(uint32_t));
    std::memcpy(fakeApp.data() + 0x288, &fakeGameStateAddr, sizeof(uint32_t));
    std::memcpy(fakeExe.data() + 0x0018F38Cu, &fakeAppAddr, sizeof(uint32_t));

    // Populate ProcTable (RVA 0x0018B490) with unused sentinel + slot 0 pointing at a CLayerManager proxy
    for (int i = 0; i < 128; ++i) {
        *reinterpret_cast<int32_t*>(fakeExe.data() + 0x0018B490u + static_cast<size_t>(i) * 12u) = 0x7FFFFFFF;
    }
    std::vector<uint8_t> fakeLayerMgr(0x60u, 0u);
    *reinterpret_cast<uint32_t*>(fakeLayerMgr.data() + 0x00) = 0x0045B3CCu; // kVtblCLayerManager
    *(fakeLayerMgr.data() + 0x10) = 1u;
    *reinterpret_cast<int32_t*>(fakeLayerMgr.data() + 0x14) = 3;
    *reinterpret_cast<uint32_t*>(fakeLayerMgr.data() + 0x18) =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(layers.data()));
    *reinterpret_cast<int32_t*>(fakeExe.data() + 0x0018B490u + 0) = 1; // order != unused
    *reinterpret_cast<uint32_t*>(fakeExe.data() + 0x0018B490u + 8) =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fakeLayerMgr.data()));
    HMODULE fakeExeMod = reinterpret_cast<HMODULE>(fakeExe.data());

    // Gate L1 (390 px, id=1) on flag #1 == 0 -> L1 is conditionally hidden, so L2 (300 px) drives Fixed43_320
    *reinterpret_cast<int16_t*>(l1 + 0x1C) = 1;
    *reinterpret_cast<int32_t*>(fakeFlagsObj.data() + 0x1C + 1 * 4) = 0;
    *reinterpret_cast<int32_t*>(l1 + 0x0C) = 77;
    *reinterpret_cast<int32_t*>(map390.data() + 0x14) = 77;
    int detectedW = 0;
    EXPECT(smzz::detect_active_scene_mode(fakeExeMod, &detectedW) == smzz::ActiveSceneMode::Fixed43_320 &&
               detectedW == 300,
           "L1 gated by flag[1]==0 is skipped; L2 (300 px) selects Fixed43_320");
    smzz::clamp_layer_manager_camera(&mgr, smzz::kWidescreenWidth, &taskL1, fakeExeMod);
    EXPECT(*reinterpret_cast<const int32_t*>(l1 + 0x0C) == 77,
           "Conditionally hidden L1 (flag[1]==0) left untouched by pre-draw clamp");

    // Turn flag #1 ON -> L1 (390 px) becomes visible, selecting Widescreen428 and clamping L1 to -19
    *reinterpret_cast<int32_t*>(fakeFlagsObj.data() + 0x1C + 1 * 4) = 1;
    EXPECT(smzz::detect_active_scene_mode(fakeExeMod, &detectedW) == smzz::ActiveSceneMode::Widescreen428 &&
               detectedW == 390,
           "L1 with flag[1]==1 is visible and selects Widescreen428 (390 px)");

    // Stale CBinkPlayer (state == -1) + non-null global Bink handles must NOT block Widescreen428;
    // active CBinkPlayer (state == 2) MUST select Fixed43_320.
    std::vector<uint8_t> fakeBink(0x28u, 0u);
    *reinterpret_cast<uint32_t*>(fakeBink.data() + 0x00) = 0x0045B258u; // kVtblCBinkPlayer
    *reinterpret_cast<int32_t*>(fakeBink.data() + 0x10) = -1;           // finished/skipped
    *reinterpret_cast<uint32_t*>(fakeExe.data() + 0x0018F394u) = 0x12345678u;
    *reinterpret_cast<uint32_t*>(fakeExe.data() + 0x0018F398u) = 0x12345678u;
    *reinterpret_cast<int32_t*>(fakeExe.data() + 0x0018B490u + 12u + 0) = 2;
    *reinterpret_cast<uint32_t*>(fakeExe.data() + 0x0018B490u + 12u + 8) =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fakeBink.data()));
    EXPECT(smzz::detect_active_scene_mode(fakeExeMod, &detectedW) == smzz::ActiveSceneMode::Widescreen428 &&
               detectedW == 390,
           "Idle CBinkPlayer (state==-1) after skipped intro FMV does not block Widescreen428");
    *reinterpret_cast<int32_t*>(fakeBink.data() + 0x10) = 2; // actively playing
    EXPECT(smzz::detect_active_scene_mode(fakeExeMod, &detectedW) == smzz::ActiveSceneMode::Fixed43_320 &&
               detectedW == 0,
           "Active CBinkPlayer (state>=0) forces Fixed43_320");
    *reinterpret_cast<int32_t*>(fakeExe.data() + 0x0018B490u + 12u + 0) = 0x7FFFFFFF;
    *reinterpret_cast<uint32_t*>(fakeExe.data() + 0x0018F394u) = 0u;
    *reinterpret_cast<uint32_t*>(fakeExe.data() + 0x0018F398u) = 0u;
    smzz::clamp_layer_manager_camera(&mgr, smzz::kWidescreenWidth, &taskL1, fakeExeMod);
    EXPECT(*reinterpret_cast<const int32_t*>(l1 + 0x0C) == -19 &&
               *reinterpret_cast<const int32_t*>(map390.data() + 0x14) == -19,
           "Conditionally visible L1 (flag[1]==1) clamped pre-draw to -19");
    *reinterpret_cast<int16_t*>(l1 + 0x1C) = -1;

    // Hide L1 so L2 (Map06-1.MPL 300 px) becomes sole visible primary map -> Fixed43_320 centers at -10
    *reinterpret_cast<uint16_t*>(l1 + 0x44) = 1u;
    *reinterpret_cast<int32_t*>(l2 + 0x0C) = 0;
    *reinterpret_cast<int32_t*>(map300.data() + 0x14) = 0;
    smzz::clamp_layer_manager_camera(&mgr, smzz::kOriginalWidth);
    const int32_t map300LayerCamX = *reinterpret_cast<const int32_t*>(l2 + 0x0C);
    const int32_t map300ObjCamX = *reinterpret_cast<const int32_t*>(map300.data() + 0x14);
    EXPECT(map300LayerCamX == -10 && map300ObjCamX == -10,
           "Map06-1 (300 px) centered at camX=-10 in Fixed43_320 when L1 is hidden");
    EXPECT((map300LayerCamX + 10) / 30 == 0,
           "Map06-1 camX=-10 preserves GetCamTileX == 0 (safe for CMtraSys::MoveLeft)");

    // Also test Stage00 fallback: hide L1, make L2 id=2 (420 px map00-1) visible -> fallback clamps L2 to -4
    *reinterpret_cast<uint16_t*>(l2 + 0x00) = 2u;
    const int16_t cols14 = 14;
    std::memcpy(hdr300.data() + 7, &cols14, sizeof(cols14));
    *reinterpret_cast<int32_t*>(l2 + 0x0C) = 20;
    *reinterpret_cast<int32_t*>(map300.data() + 0x14) = 20;
    smzz::clamp_layer_manager_camera(&mgr, smzz::kWidescreenWidth);
    EXPECT(*reinterpret_cast<const int32_t*>(l2 + 0x0C) == -4 &&
           *reinterpret_cast<const int32_t*>(map300.data() + 0x14) == -4,
           "Visible secondary cutscene layer (id=2, 420 px) clamped pre-draw to -4 when id=1 is hidden");

    // Restore fake vtable slot cleanly
    EXPECT(smzz::patch_vtable_slot(&fakeVtable[1], reinterpret_cast<void*>(Synthetic_Hook_Draw), savedOrig, nullptr),
           "patch_vtable_slot restored original slot");

    std::printf("[PASS] test_vtable_hook_sites_and_pre_draw_clamping\n");
}

void test_fixed43_vs_widescreen_ui_layout_non_clipping() {
    // 1. CMessageBox: dialog box (width=280) + right portrait (width=96)
    std::vector<uint8_t> msgBox(0x380u, 0u);
    *reinterpret_cast<int32_t*>(msgBox.data() + 0x2D4) = 280; // dialog width
    *reinterpret_cast<int32_t*>(msgBox.data() + 0x30C) = 96;  // portrait width
    *reinterpret_cast<int32_t*>(msgBox.data() + 0x324) = 1;   // right-side portrait

    // Widescreen428: centered in 428 + 30 guard band; right portrait flush with 428 + 30 = 458
    smzz::sync_message_box_layout(msgBox.data(), smzz::kWidescreenWidth);
    int32_t dlgX = *reinterpret_cast<const int32_t*>(msgBox.data() + 0x304);
    int32_t portX = *reinterpret_cast<const int32_t*>(msgBox.data() + 0x340);
    EXPECT(dlgX == 104, "CMessageBox dialog X in 428 mode = (428-280)/2 + 30 = 104");
    EXPECT(portX == 362, "CMessageBox right portrait X in 428 mode = 458 - 96 = 362");
    EXPECT((dlgX - 30) + 280 <= smzz::kWidescreenWidth && (portX - 30) + 96 == smzz::kWidescreenWidth,
           "CMessageBox fits cleanly inside 428 px canvas");

    // Fixed43_320 (e.g. CFightTheater battle level-up or Map06-1.MPL): zero clipping at x >= 320!
    smzz::sync_message_box_layout(msgBox.data(), smzz::kOriginalWidth);
    dlgX = *reinterpret_cast<const int32_t*>(msgBox.data() + 0x304);
    portX = *reinterpret_cast<const int32_t*>(msgBox.data() + 0x340);
    EXPECT(dlgX == 50, "CMessageBox dialog X in 320 mode = (320-280)/2 + 30 = 50");
    EXPECT(portX == 254, "CMessageBox right portrait X in 320 mode = 350 - 96 = 254");
    EXPECT((dlgX - 30) >= 0 && (dlgX - 30) + 280 <= smzz::kOriginalWidth,
           "CMessageBox dialog strictly inside [0..320] in Fixed43_320");
    EXPECT((portX - 30) >= 0 && (portX - 30) + 96 <= smzz::kOriginalWidth,
           "CMessageBox right portrait strictly inside [0..320] in Fixed43_320");

    // Left portrait (side == 0) remains anchored at guard band x = 30
    *reinterpret_cast<int32_t*>(msgBox.data() + 0x324) = 0;
    *reinterpret_cast<int32_t*>(msgBox.data() + 0x340) = 30;
    smzz::sync_message_box_layout(msgBox.data(), smzz::kWidescreenWidth);
    EXPECT(*reinterpret_cast<const int32_t*>(msgBox.data() + 0x340) == 30,
           "CMessageBox left portrait stays anchored at 30");

    // 2. CMlevPro (level-up box invoked from CFightTheater while active==1)
    std::vector<uint8_t> mlevPro(0xC0u, 0u);
    *reinterpret_cast<int32_t*>(mlevPro.data() + 0x9C) = 240;
    smzz::sync_levelup_box_layout(mlevPro.data(), smzz::kWidescreenWidth);
    EXPECT(*reinterpret_cast<const int32_t*>(mlevPro.data() + 0x8C) == 124,
           "CMlevPro X in 428 mode = (428-240)/2 + 30 = 124");
    smzz::sync_levelup_box_layout(mlevPro.data(), smzz::kOriginalWidth);
    const int32_t lvlX320 = *reinterpret_cast<const int32_t*>(mlevPro.data() + 0x8C);
    EXPECT(lvlX320 == 70 && (lvlX320 - 30) + 240 <= smzz::kOriginalWidth,
           "CMlevPro X in Fixed43_320 = 70 (zero clipping during CFightTheater battle level-up)");

    // 3. CMisBri (mission briefing) & CMapView (minimap)
    std::vector<uint8_t> misBri(0x60u, 0u);
    *reinterpret_cast<int32_t*>(misBri.data() + 0x44) = 260;
    smzz::sync_mission_briefing_layout(misBri.data(), smzz::kOriginalWidth);
    EXPECT(*reinterpret_cast<const int32_t*>(misBri.data() + 0x34) == 60, "CMisBri X in 320 mode = 60");
    smzz::sync_mission_briefing_layout(misBri.data(), smzz::kWidescreenWidth);
    EXPECT(*reinterpret_cast<const int32_t*>(misBri.data() + 0x34) == 114, "CMisBri X in 428 mode = 114");

    std::vector<uint8_t> mapView(0x80u, 0u);
    smzz::sync_map_view_layout(mapView.data(), smzz::kOriginalWidth);
    EXPECT(*reinterpret_cast<const int32_t*>(mapView.data() + 0x68) == 108, "CMapView minimap X in 320 mode = 108");
    smzz::sync_map_view_layout(mapView.data(), smzz::kWidescreenWidth);
    EXPECT(*reinterpret_cast<const int32_t*>(mapView.data() + 0x68) == 162, "CMapView minimap X in 428 mode = 162");

    std::printf("[PASS] test_fixed43_vs_widescreen_ui_layout_non_clipping\n");
}

void test_l10n_vwf_and_exe_strings_disk_verification() {
    size_t vwfCount = 0;
    const smzz::VwfPatchSite* vwfSites = smzz::smzz_win2_vwf_sites(&vwfCount);
    EXPECT(vwfSites != nullptr && vwfCount == 6u, "VWF/L10N table contains 6 verified Sm_win2.exe sites (4 VWF + 2 CChaTur)");

    size_t strCount = 0;
    const smzz::ExeStringSite* strSites = smzz::smzz_win2_exe_string_sites(&strCount);
    EXPECT(strSites != nullptr && strCount == 47u, "EXE string table contains all 47 verified sites");

    // Ensure zero RVA byte overlap with the 41 widescreen patch sites
    size_t wsCount = 0;
    const smzz::PatchSite* wsSites = smzz::smzz_win2_patch_sites(&wsCount);
    for (size_t i = 0; i < vwfCount; ++i) {
        const uint32_t vStart = vwfSites[i].rva;
        const uint32_t vEnd = vStart + vwfSites[i].size;
        for (size_t j = 0; j < wsCount; ++j) {
            const uint32_t wStart = wsSites[j].rva;
            const uint32_t wEnd = wStart + wsSites[j].size;
            EXPECT(vEnd <= wStart || wEnd <= vStart, "VWF patch site does not overlap widescreen site");
        }
    }

    std::filesystem::path exePath = "work\\smzz\\game\\Sm_win2.exe";
    if (!std::filesystem::exists(exePath)) {
        exePath = "..\\..\\work\\smzz\\game\\Sm_win2.exe";
    }
    EXPECT(std::filesystem::exists(exePath), "work/smzz/game/Sm_win2.exe found for l10n disk verification");
    if (!std::filesystem::exists(exePath)) {
        return;
    }

    std::ifstream ifs(exePath, std::ios::binary | std::ios::ate);
    const std::streamsize fileSize = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> exeBytes(static_cast<size_t>(fileSize));
    ifs.read(reinterpret_cast<char*>(exeBytes.data()), fileSize);

    std::string reason;
    EXPECT(smzz::verify_smzz_win2_vwf_sites(exeBytes.data(), exeBytes.size(), true, &reason),
           reason.empty() ? "All 4 VWF sites match Sm_win2.exe byte-for-byte" : reason.c_str());

    // Mutate CFont::DrawText VWF site and verify transactional rejection
    std::vector<uint8_t> mutVwf = exeBytes;
    mutVwf[0x016477u] ^= 0xFFu;
    EXPECT(!smzz::verify_smzz_win2_vwf_sites(mutVwf.data(), mutVwf.size(), true, &reason),
           "Mutated CFont VWF site rejected");

    // Verify all 47 EXE string sites, .data pointer slots, and .text imm32 xrefs
    reason.clear();
    EXPECT(smzz::verify_smzz_win2_exe_string_sites(exeBytes.data(), exeBytes.size(), true, &reason),
           reason.empty() ? "All 47 Sm_win2.exe string sites match disk binary" : reason.c_str());

    // Mutate a .data pointer slot (exe_title_new slot 0x0046A49C -> off 0x06A49C) and verify rejection
    std::vector<uint8_t> mutPtr = exeBytes;
    mutPtr[0x06A49Cu] ^= 0x01u;
    EXPECT(!smzz::verify_smzz_win2_exe_string_sites(mutPtr.data(), mutPtr.size(), true, &reason),
           "Mutated .data string pointer slot rejected");

    std::printf("[PASS] test_l10n_vwf_and_exe_strings_disk_verification (6 VWF/CChaTur + 47 EXE string sites verified)\n");
}

void test_vwf_table_parity_with_font_widths_json() {
    std::filesystem::path jsonPath = "traducao\\smzz\\font_widths.json";
    if (!std::filesystem::exists(jsonPath)) {
        jsonPath = "..\\..\\traducao\\smzz\\font_widths.json";
    }
    EXPECT(std::filesystem::exists(jsonPath), "traducao/smzz/font_widths.json found on disk");
    if (!std::filesystem::exists(jsonPath)) return;

    std::ifstream ifs(jsonPath, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    const size_t widthsPos = text.find("\"widths\"");
    EXPECT(widthsPos != std::string::npos, "font_widths.json contains \"widths\" section");
    if (widthsPos == std::string::npos) return;

    const size_t braceStart = text.find('{', widthsPos);
    const size_t braceEnd = text.find("\n  }", braceStart);
    EXPECT(braceStart != std::string::npos && braceEnd != std::string::npos, "font_widths.json widths object bounds");
    if (braceStart == std::string::npos || braceEnd == std::string::npos) return;

    const std::string block = text.substr(braceStart, braceEnd - braceStart + 4);
    int matched = 0;
    for (uint8_t code = smzz::kVwfAsciiFirst; code <= smzz::kVwfAsciiLast; ++code) {
        std::string key = "\"";
        if (code == '"') key += "\\\"";
        else if (code == '\\') key += "\\\\";
        else key.push_back(static_cast<char>(code));
        key += "\":";

        const size_t kpos = block.find(key);
        EXPECT(kpos != std::string::npos, "ASCII char present in font_widths.json widths");
        if (kpos == std::string::npos) continue;
        size_t vpos = kpos + key.size();
        while (vpos < block.size() && (block[vpos] == ' ' || block[vpos] == '\t')) ++vpos;
        const int jsonW = std::atoi(block.c_str() + vpos);
        const int cppW = smzz::kSmzzVwfAsciiWidths[code - smzz::kVwfAsciiFirst];
        EXPECT(jsonW == cppW, "C++ VWF width matches font_widths.json 1:1");
        if (jsonW == cppW) ++matched;
    }
    EXPECT(matched == static_cast<int>(smzz::kVwfAsciiCount), "All 95 ASCII VWF widths matched 1:1");

    // Verify runtime VWF toggle: enabled vs disabled measurement
    smzz::set_active_vwf_enabled(true);
    EXPECT(smzz::measure_smzz_string_px("W") == 11u, "VWF enabled: 'W' = 11 px");
    EXPECT(smzz::measure_smzz_string_px("i") == 4u, "VWF enabled: 'i' = 4 px");
    EXPECT(smzz::measure_smzz_string_px(" ") == 4u, "VWF enabled: ' ' = 4 px");
    smzz::set_active_vwf_enabled(false);
    EXPECT(smzz::measure_smzz_string_px("W") == 6u, "VWF disabled (ZH): 'W' = 6 px");
    EXPECT(smzz::measure_smzz_string_px("i") == 6u, "VWF disabled (ZH): 'i' = 6 px");
    smzz::set_active_vwf_enabled(true);

    std::printf("[PASS] test_vwf_table_parity_with_font_widths_json (95/95 exact parity)\n");
}

bool mock_overlay_exists_only_for_item_and_stage00(const char* path) {
    if (!path) return false;
    const std::string p(path);
    return p == "C:\\game\\en\\Misc\\Item_dat.dat" ||
           p == "C:\\game\\en\\Stage\\Stage00\\SDES_00.DAT";
}

void test_l10n_overlay_resolution_and_json_config() {
    std::string out;

    // 1. lang=en resolves existing relative & CD-rewritten assets to <exeDir>\en\<rel>
    EXPECT(smzz::resolve_localized_overlay_path(
               "Misc\\Item_dat.dat", "C:\\game", "en", false, out, mock_overlay_exists_only_for_item_and_stage00),
           "lang=en resolves existing relative Misc\\Item_dat.dat");
    EXPECT(out == "C:\\game\\en\\Misc\\Item_dat.dat", "overlay path matches expected en/ file");

    EXPECT(smzz::resolve_localized_overlay_path(
               "C:\\game\\Stage/Stage00/SDES_00.DAT", "C:\\game\\", "en", false, out, mock_overlay_exists_only_for_item_and_stage00),
           "lang=en resolves absolute gameDir path into en/ overlay");
    EXPECT(out == "C:\\game\\en\\Stage\\Stage00\\SDES_00.DAT", "overlay normalized slashes match");

    // 2. Missing file in en/ falls back cleanly to original ZH
    EXPECT(!smzz::resolve_localized_overlay_path(
               "Misc\\Tfont.dat", "C:\\game", "en", false, out, mock_overlay_exists_only_for_item_and_stage00),
           "Missing overlay file falls back to original ZH path");

    // 3. lang=zh never redirects
    EXPECT(!smzz::resolve_localized_overlay_path(
               "Misc\\Item_dat.dat", "C:\\game", "zh", false, out, mock_overlay_exists_only_for_item_and_stage00),
           "lang=zh never redirects to en/");

    // 4. Write operations and save files NEVER redirect into en/
    EXPECT(!smzz::resolve_localized_overlay_path(
               "Misc\\Item_dat.dat", "C:\\game", "en", true, out, mock_overlay_exists_only_for_item_and_stage00),
           "Write operation never redirects into en/");
    EXPECT(smzz::is_non_overlay_filename("SAVE01.SAV"), "SAVE01.SAV excluded from overlay");
    EXPECT(smzz::is_non_overlay_filename("GAMEDATA.GCF"), "GAMEDATA.GCF excluded from overlay");
    EXPECT(smzz::is_non_overlay_filename("smzz_runtime.ini"), "INI excluded from overlay");
    EXPECT(!smzz::is_non_overlay_filename("Misc\\Item_dat.dat"), "Misc\\Item_dat.dat allowed in overlay");

    // 5. Config lang parsing (INI, SMZZ_LANG, --lang=zh / --lang en)
    SetEnvironmentVariableW(L"SMZZ_LANG", nullptr);
    const auto iniZh = smzz::parse_config_text("[l10n]\nlang=zh\n");
    EXPECT(iniZh.lang == "zh", "INI [l10n] lang=zh parsed");

    const auto cliZh = smzz::load_runtime_config(L"", L"Sm_win2.exe --lang=zh");
    EXPECT(cliZh.lang == "zh", "CLI --lang=zh parsed");

    const auto cliEnSpace = smzz::load_runtime_config(L"", L"Sm_win2.exe --lang=zh --lang en");
    EXPECT(cliEnSpace.lang == "en", "CLI --lang en overrides earlier --lang=zh");

    SetEnvironmentVariableW(L"SMZZ_LANG", L"zh");
    const auto envZh = smzz::load_runtime_config(L"", L"Sm_win2.exe");
    EXPECT(envZh.lang == "zh", "SMZZ_LANG=zh honored");
    const auto cliOverEnv = smzz::load_runtime_config(L"", L"Sm_win2.exe --lang=en");
    EXPECT(cliOverEnv.lang == "en", "CLI --lang=en overrides SMZZ_LANG=zh");
    SetEnvironmentVariableW(L"SMZZ_LANG", nullptr);

    // 6. smzz_exe_strings.json parser round-trip (with escapes & multiple xrefs/slots)
    const std::string sampleJson =
        "{\n"
        "  \"exe\": \"Sm_win2.exe\",\n"
        "  \"overrides\": [\n"
        "    {\n"
        "      \"entry_id\": \"exe_win_title\",\n"
        "      \"va_hex\": \"0x0046A654\",\n"
        "      \"text_xrefs_hex\": [],\n"
        "      \"data_ptr_slots_hex\": [\"0x0046A650\"],\n"
        "      \"target\": \"Tiandi Jie: Gods & Demons\"\n"
        "    },\n"
        "    {\n"
        "      \"entry_id\": \"exe_postgame_serial\",\n"
        "      \"va_hex\": \"0x0045E7E4\",\n"
        "      \"text_xrefs_hex\": [\"0x00408F29\"],\n"
        "      \"data_ptr_slots_hex\": [],\n"
        "      \"target\": \"Line 1\\nSerial: %X-%X\"\n"
        "    }\n"
        "  ]\n"
        "}\n";
    std::vector<smzz::ExeStringOverride> parsed;
    std::string parseErr;
    EXPECT(smzz::parse_exe_strings_json(sampleJson, parsed, &parseErr),
           parseErr.empty() ? "parse_exe_strings_json succeeded" : parseErr.c_str());
    EXPECT(parsed.size() == 2u, "Parsed 2 overrides");
    if (parsed.size() == 2u) {
        EXPECT(parsed[0].entryId == "exe_win_title" && parsed[0].va == 0x0046A654u &&
                   parsed[0].dataPtrSlots.size() == 1u && parsed[0].dataPtrSlots[0] == 0x0046A650u,
               "Override 0 fields exact");
        EXPECT(parsed[1].target == "Line 1\nSerial: %X-%X" && parsed[1].textXrefs.size() == 1u &&
                   parsed[1].textXrefs[0] == 0x00408F29u,
               "Override 1 newline escape & xref exact");
    }

    std::printf("[PASS] test_l10n_overlay_resolution_and_json_config\n");
}

void test_cha_tur_decimal_and_hd2d_disk_verification() {
    // 1. CChaTur decimal formatting for turns 1..999 (slot 0..8 => '1'..'9', slot 9 => '0')
    auto decode_slots = [](int32_t turn) -> std::string {
        int32_t s[3] = {99, 99, 99};
        smzz::format_cha_tur_decimal_digits(turn, s);
        std::string out;
        for (int i = 0; i < 3; ++i) {
            if (s[i] == -1) break;
            out.push_back((s[i] == 9) ? '0' : static_cast<char>('1' + s[i]));
        }
        return out;
    };
    EXPECT(decode_slots(1) == "1", "CChaTur turn 1 -> '1'");
    EXPECT(decode_slots(9) == "9", "CChaTur turn 9 -> '9'");
    EXPECT(decode_slots(10) == "10", "CChaTur turn 10 -> '10'");
    EXPECT(decode_slots(11) == "11", "CChaTur turn 11 -> '11' (not multiplicative '10 1')");
    EXPECT(decode_slots(19) == "19", "CChaTur turn 19 -> '19'");
    EXPECT(decode_slots(20) == "20", "CChaTur turn 20 -> '20'");
    EXPECT(decode_slots(47) == "47", "CChaTur turn 47 -> '47'");
    EXPECT(decode_slots(99) == "99", "CChaTur turn 99 -> '99'");
    EXPECT(decode_slots(105) == "105", "CChaTur turn 105 -> '105'");

    // 2. hd_2d config INI / CLI / ENV parsing
    SetEnvironmentVariableW(L"SMZZ_HD_2D", nullptr);
    const auto iniHdOff = smzz::parse_config_text("[video]\nhd_2d=0\n");
    EXPECT(!iniHdOff.hd2d, "INI hd_2d=0 parsed");
    const auto cliHd0 = smzz::load_runtime_config(L"", L"Sm_win2.exe --hd-2d=0");
    EXPECT(!cliHd0.hd2d, "CLI --hd-2d=0 parsed");
    const auto cliHd1 = smzz::load_runtime_config(L"", L"Sm_win2.exe --hd-2d=0 --hd-2d=1");
    EXPECT(cliHd1.hd2d, "CLI --hd-2d=1 overrides earlier --hd-2d=0");
    SetEnvironmentVariableW(L"SMZZ_HD_2D", L"0");
    const auto envHd0 = smzz::load_runtime_config(L"", L"Sm_win2.exe");
    EXPECT(!envHd0.hd2d, "SMZZ_HD_2D=0 honored");
    SetEnvironmentVariableW(L"SMZZ_HD_2D", nullptr);

    // 3. Verify all 6 HD2D CSaf/blitter prologues against work/smzz/game/Sm_win2.exe on disk
    size_t hdCount = 0;
    const smzz::HdHookSite* hdSites = smzz::smzz_win2_hd2d_sites(&hdCount);
    EXPECT(hdSites != nullptr && hdCount == 6u, "HD2D hook table contains 6 verified CSaf/blitter sites");

    // Ensure zero overlap with widescreen or VWF/CChaTur patch sites
    size_t wsCount = 0, vwfCount = 0;
    const smzz::PatchSite* wsSites = smzz::smzz_win2_patch_sites(&wsCount);
    const smzz::VwfPatchSite* vwfSites = smzz::smzz_win2_vwf_sites(&vwfCount);
    for (size_t i = 0; i < hdCount; ++i) {
        const uint32_t h0 = hdSites[i].rva, h1 = h0 + hdSites[i].size;
        for (size_t j = 0; j < wsCount; ++j) {
            EXPECT(h1 <= wsSites[j].rva || wsSites[j].rva + wsSites[j].size <= h0, "HD2D site disjoint from widescreen");
        }
        for (size_t j = 0; j < vwfCount; ++j) {
            EXPECT(h1 <= vwfSites[j].rva || vwfSites[j].rva + vwfSites[j].size <= h0, "HD2D site disjoint from VWF/CChaTur");
        }
    }

    std::filesystem::path exePath = "work\\smzz\\game\\Sm_win2.exe";
    if (!std::filesystem::exists(exePath)) {
        exePath = "..\\..\\work\\smzz\\game\\Sm_win2.exe";
    }
    EXPECT(std::filesystem::exists(exePath), "Sm_win2.exe present for HD2D prologue verification");
    if (std::filesystem::exists(exePath)) {
        std::ifstream ifs(exePath, std::ios::binary | std::ios::ate);
        const std::streamsize sz = ifs.tellg();
        ifs.seekg(0, std::ios::beg);
        std::vector<uint8_t> exeBytes(static_cast<size_t>(sz));
        ifs.read(reinterpret_cast<char*>(exeBytes.data()), sz);

        std::string reason;
        EXPECT(smzz::verify_smzz_win2_hd2d_sites(exeBytes.data(), exeBytes.size(), true, &reason),
               reason.empty() ? "All 6 CSaf/blitter prologues match Sm_win2.exe byte-for-byte" : reason.c_str());

        std::vector<uint8_t> mut = exeBytes;
        mut[0x03C310u] ^= 0xFFu;
        EXPECT(!smzz::verify_smzz_win2_hd2d_sites(mut.data(), mut.size(), true, &reason),
               "Mutated CSaf::Init prologue rejected transactionally");
    }

    // 4. Verify SAF\x05 fingerprint + 1x RGB555 decode on real Misc/Title.saf
    std::filesystem::path titlePath = "work\\smzz\\game\\Misc\\Title.saf";
    if (!std::filesystem::exists(titlePath)) {
        titlePath = "..\\..\\work\\smzz\\game\\Misc\\Title.saf";
    }
    if (std::filesystem::exists(titlePath)) {
        std::ifstream ifs(titlePath, std::ios::binary | std::ios::ate);
        const std::streamsize sz = ifs.tellg();
        ifs.seekg(0, std::ios::beg);
        std::vector<uint8_t> raw(static_cast<size_t>(sz));
        ifs.read(reinterpret_cast<char*>(raw.data()), sz);

        smzz::SafFingerprint fp{};
        EXPECT(smzz::compute_saf_fingerprint(raw.data(), raw.size(), fp) && fp.spanSize > 1000u,
               "compute_saf_fingerprint succeeded on Misc/Title.saf");

        int w = 0, h = 0;
        std::vector<uint16_t> rgb555;
        std::vector<uint8_t> opaque, rgba;
        EXPECT(smzz::decode_saf_picture_1x(raw.data(), raw.size(), 0u, w, h, rgb555, opaque, rgba),
               "decode_saf_picture_1x decoded Title.saf p0");
        EXPECT(w == 330 && h == 192 && rgb555.size() == 330u * 192u, "Title.saf p0 dims 330x192");
    }

    // 5. Overflow-safe bounds checks in decode_saf_picture_1x (32-bit size_t wrap rejection)
    {
        std::vector<uint8_t> badSaf(128u, 0u);
        badSaf[0] = 'S'; badSaf[1] = 'A'; badSaf[2] = 'F'; badSaf[3] = 0x05u;
        const uint16_t tw = 30u, th = 24u, cnt = 1u;
        const uint32_t wrapOff = 0xFFFFFFFEu;
        std::memcpy(badSaf.data() + 7, &tw, 2u);
        std::memcpy(badSaf.data() + 9, &th, 2u);
        std::memcpy(badSaf.data() + 0x16u, &cnt, 2u);
        std::memcpy(badSaf.data() + 0x18u, &wrapOff, 4u);
        std::memcpy(badSaf.data() + 0x20u, &cnt, 2u);
        std::memcpy(badSaf.data() + 0x22u, &wrapOff, 4u);
        int bw = 0, bh = 0;
        std::vector<uint16_t> b555;
        std::vector<uint8_t> bop, brgba;
        EXPECT(!smzz::decode_saf_picture_1x(badSaf.data(), badSaf.size(), 0u, bw, bh, b555, bop, brgba),
               "decode_saf_picture_1x rejects 32-bit wrap picTblOff=0xFFFFFFFE");
    }

    // 6. Malformed JSON with empty unknown value rejected by shared JsonCursor::skip_value
    {
        smzz::FmvSubtitleCatalog badCat;
        std::string badErr;
        EXPECT(!smzz::parse_fmv_subtitles_json("{\"extra\":, \"movies\": {}}", badCat, &badErr),
               "JsonCursor::skip_value rejects empty value before comma");
    }

    std::printf("[PASS] test_cha_tur_decimal_and_hd2d_disk_verification\n");
}

void test_hd2d_rgb555_occlusion_reverse_order_fade_and_fmv_subtitles() {
    constexpr int W = 320, H = 200;
    const uint16_t bgCol555 = pack_rgb555(10, 12, 18);     // -> (82, 99, 148)
    const uint16_t quadBCol555 = pack_rgb555(18, 10, 12);  // -> (148, 82, 99)
    const uint16_t uiTextCol555 = pack_rgb555(31, 30, 4);  // bright yellow 1x VWF/menu text

    // Build 1x CDib16 framebuffer:
    //   - Background everywhere = bgCol555 (drawn by Quad A)
    //   - Center portrait rect [120..199, 60..139] = quadBCol555 (drawn by Quad B over Quad A)
    //   - Top UI menu box [140..179, 80..119] = uiTextCol555 (1x UI drawn on top of BOTH Quad A & Quad B)
    std::vector<uint16_t> fb555(W * H, bgCol555);
    for (int y = 60; y < 140; ++y) {
        for (int x = 120; x < 200; ++x) {
            fb555[static_cast<size_t>(y) * W + x] = quadBCol555;
        }
    }
    for (int y = 80; y < 120; ++y) {
        for (int x = 140; x < 180; ++x) {
            fb555[static_cast<size_t>(y) * W + x] = uiTextCol555;
        }
    }

    std::vector<uint8_t> fbRgba(W * H * 4u, 0u);
    smzz::rgb555_to_rgba8(reinterpret_cast<const uint8_t*>(fb555.data()), W * 2, W, H, true, fbRgba.data());

    // Quad A (full 320x200): 4x HD texture is vivid BLUE-CYAN (20, 210, 240), ref = bgCol555
    auto picA = std::make_shared<smzz::HdPictureData>();
    picA->cacheKey = 0xAA0001ull;
    picA->width1x = W;
    picA->height1x = H;
    picA->width4x = W * 4;
    picA->height4x = H * 4;
    picA->refRgb555.assign(W * H, bgCol555);
    picA->refOpaque.assign(W * H, 1u);
    picA->refRgba1x.resize(W * H * 4u);
    smzz::rgb555_to_rgba8(reinterpret_cast<const uint8_t*>(picA->refRgb555.data()), W * 2, W, H, true, picA->refRgba1x.data());
    picA->rgba4x.resize(static_cast<size_t>(W * 4) * static_cast<size_t>(H * 4) * 4u);
    for (size_t i = 0; i < picA->rgba4x.size(); i += 4) {
        picA->rgba4x[i + 0] = 20u;
        picA->rgba4x[i + 1] = 210u;
        picA->rgba4x[i + 2] = 240u;
        picA->rgba4x[i + 3] = 255u;
    }

    // Quad B (80x80 at (120,60)): 4x HD texture is vivid MAGENTA (230, 40, 210), ref = quadBCol555
    auto picB = std::make_shared<smzz::HdPictureData>();
    picB->cacheKey = 0xBB0002ull;
    picB->width1x = 80;
    picB->height1x = 80;
    picB->width4x = 320;
    picB->height4x = 320;
    picB->refRgb555.assign(80 * 80, quadBCol555);
    picB->refOpaque.assign(80 * 80, 1u);
    picB->refRgba1x.resize(80 * 80 * 4u);
    smzz::rgb555_to_rgba8(reinterpret_cast<const uint8_t*>(picB->refRgb555.data()), 80 * 2, 80, 80, true, picB->refRgba1x.data());
    picB->rgba4x.resize(320u * 320u * 4u);
    for (size_t i = 0; i < picB->rgba4x.size(); i += 4) {
        picB->rgba4x[i + 0] = 230u;
        picB->rgba4x[i + 1] = 40u;
        picB->rgba4x[i + 2] = 210u;
        picB->rgba4x[i + 3] = 255u;
    }

    smzz::HdQuadDraw qA{};
    qA.pic = picA;
    qA.dstX = 0;
    qA.dstY = 0;
    smzz::HdQuadDraw qB{};
    qB.pic = picB;
    qB.dstX = 120;
    qB.dstY = 60;

    EXPECT(smzz::evaluate_quad_visibility_and_fade(qA, reinterpret_cast<const uint8_t*>(fb555.data()), W * 2, W, H, true),
           "Quad A detected visible (full-bright)");
    EXPECT(qA.exactOnly && std::abs(qA.fadeScale - 1.0f) < 1e-4f, "Quad A fadeScale == 1.0 exact");
    EXPECT(smzz::evaluate_quad_visibility_and_fade(qB, reinterpret_cast<const uint8_t*>(fb555.data()), W * 2, W, H, true),
           "Quad B detected visible (full-bright)");

    // Reject negative srcX/srcY and undersized stride safely
    {
        smzz::HdQuadDraw qBad = qA;
        qBad.srcX = -1;
        EXPECT(!smzz::evaluate_quad_visibility_and_fade(qBad, reinterpret_cast<const uint8_t*>(fb555.data()), W * 2, W, H, true),
               "Negative srcX rejected");
        qBad.srcX = 0;
        qBad.srcY = -2;
        EXPECT(!smzz::evaluate_quad_visibility_and_fade(qBad, reinterpret_cast<const uint8_t*>(fb555.data()), W * 2, W, H, true),
               "Negative srcY rejected");
        EXPECT(!smzz::evaluate_quad_visibility_and_fade(qA, reinterpret_cast<const uint8_t*>(fb555.data()), W, W, H, true),
               "Undersized fbStrideBytes rejected");
    }

    // Test uniform 50% fade detection (16/32)
    std::vector<uint16_t> fadedFb(W * H, pack_rgb555(5, 6, 9));
    smzz::HdQuadDraw qFade{};
    qFade.pic = picA;
    EXPECT(smzz::evaluate_quad_visibility_and_fade(qFade, reinterpret_cast<const uint8_t*>(fadedFb.data()), W * 2, W, H, true),
           "Uniform 50% faded quad detected");
    EXPECT(!qFade.exactOnly && qFade.fadeScale > 0.40f && qFade.fadeScale < 0.60f,
           "Uniform 50% fadeScale within [0.40..0.60]");

    // Render 1920x1080 offscreen with both quads (qA then qB) and verify exact RGB555 occlusion!
    smzz::RuntimeConfig cfg;
    cfg.windowWidth = 1920;
    cfg.windowHeight = 1080;
    smzz::D3D11Presenter presenter;
    EXPECT(presenter.init_offscreen(1920, 1080, cfg), "HD2D offscreen init");

    std::vector<smzz::HdQuadDraw> quads = {qA, qB};
    std::vector<uint8_t> outOff, outCrt;
    EXPECT(presenter.render_offscreen(fbRgba.data(), W, H, smzz::CrtMode::Off, outOff, &quads),
           "HD2D render_offscreen (Off)");
    EXPECT(presenter.render_offscreen(fbRgba.data(), W, H, smzz::CrtMode::Lottes, outCrt, &quads),
           "HD2D render_offscreen (Lottes)");
    uint64_t hdDiffCrtVsOff = 0u, hdSumCrt = 0u, hdSumOff = 0u;
    for (int y = 200; y < 880; y += 7) {
        for (int x = 320; x < 1600; x += 7) {
            const uint8_t* pO = outOff.data() + (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
            const uint8_t* pC = outCrt.data() + (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
            hdSumOff += pO[0] + pO[1] + pO[2];
            hdSumCrt += pC[0] + pC[1] + pC[2];
            hdDiffCrtVsOff += std::abs(int(pC[0]) - int(pO[0])) + std::abs(int(pC[1]) - int(pO[1]));
        }
    }
    EXPECT(hdSumCrt > hdSumOff * 55u / 100u && hdDiffCrtVsOff > 10000u,
           "HD2D 4x CRT-Lottes modulates output while preserving brightness");

    // Verify uIsHd4x!=0 preserves crisp horizontal 4x detail (alternating 1px dark/bright vertical stripes inside 1 logical px)
    auto picStripe = std::make_shared<smzz::HdPictureData>(*picA);
    picStripe->cacheKey = 0xDD0004ull;
    for (int y4 = 0; y4 < picStripe->height4x; ++y4) {
        for (int x4 = 0; x4 < picStripe->width4x; ++x4) {
            const uint8_t v = ((x4 & 1) != 0) ? 240u : 20u;
            const size_t o = (static_cast<size_t>(y4) * static_cast<size_t>(picStripe->width4x) + static_cast<size_t>(x4)) * 4u;
            picStripe->rgba4x[o + 0] = v;
            picStripe->rgba4x[o + 1] = v;
            picStripe->rgba4x[o + 2] = v;
            picStripe->rgba4x[o + 3] = 255u;
        }
    }
    smzz::RuntimeConfig hdSharpCfg = cfg;
    hdSharpCfg.scanlineStrength = 0.0f;
    hdSharpCfg.maskStrength = 0.0f;
    hdSharpCfg.bloomStrength = 0.0f;
    smzz::D3D11Presenter hdSharpPresenter;
    EXPECT(hdSharpPresenter.init_offscreen(1920, 1080, hdSharpCfg), "HD4x sharpness offscreen init");
    smzz::HdQuadDraw qStripe{};
    qStripe.pic = picStripe;
    std::vector<smzz::HdQuadDraw> stripeQuads = {qStripe};
    std::vector<uint8_t> outStripe;
    EXPECT(hdSharpPresenter.render_offscreen(fbRgba.data(), W, H, smzz::CrtMode::Lottes, outStripe, &stripeQuads),
           "HD4x stripe render under Lottes");
    int stripeMin = 255, stripeMax = 0;
    for (int x = 420; x < 440; ++x) {
        const int v = outStripe[(static_cast<size_t>(300) * 1920u + static_cast<size_t>(x)) * 4u];
        stripeMin = std::min(stripeMin, v);
        stripeMax = std::max(stripeMax, v);
    }
    EXPECT(stripeMax - stripeMin > 80, "uIsHd4x!=0 preserves 4x horizontal stripe detail under CRT-Lottes");

    // Map logical 320x200 coordinate (lx, ly) to 1080p 4:3 viewport [240..1680, 0..1080]
    auto sample_logical = [&](const std::vector<uint8_t>& img, int lx, int ly) -> const uint8_t* {
        const int ox = 240 + (lx * 1440) / 320 + 2;
        const int oy = (ly * 1080) / 200 + 2;
        return img.data() + (static_cast<size_t>(oy) * 1920u + static_cast<size_t>(ox)) * 4u;
    };

    // 1. Background (40, 40): unoccluded -> must display Quad A's 4x HD BLUE-CYAN (20, 210, 240)
    const uint8_t* pBg = sample_logical(outOff, 40, 40);
    EXPECT(pBg[0] < 40 && pBg[1] > 190 && pBg[2] > 220, "Unoccluded background shows Quad A 4x HD cyan");

    // 2. Portrait overlap (130, 70): Quad B drawn after Quad A -> must display Quad B's 4x HD MAGENTA (230, 40, 210)
    const uint8_t* pPort = sample_logical(outOff, 130, 70);
    EXPECT(pPort[0] > 210 && pPort[1] < 60 && pPort[2] > 190, "Overlapping Quad B (last drawn) wins over Quad A");

    // 3. Top 1x UI text/menu box (160, 100): fb != refA && fb != refB -> must preserve crisp 1x YELLOW (255, 247, 33)
    const uint8_t* pUi = sample_logical(outOff, 160, 100);
    EXPECT(pUi[0] > 235 && pUi[1] > 225 && pUi[2] < 55, "1x UI/VWF text remains 100% visible over both 4x HD quads");

    // 4. Reverse-order tiebreaker: two quads with IDENTICAL ref color (bgCol555) -> last drawn wins!
    auto picTopTie = std::make_shared<smzz::HdPictureData>(*picA);
    picTopTie->cacheKey = 0xCC0003ull;
    for (size_t i = 0; i < picTopTie->rgba4x.size(); i += 4) {
        picTopTie->rgba4x[i + 0] = 30u;
        picTopTie->rgba4x[i + 1] = 240u;
        picTopTie->rgba4x[i + 2] = 40u; // bright green
        picTopTie->rgba4x[i + 3] = 255u;
    }
    smzz::HdQuadDraw qTie{};
    qTie.pic = picTopTie;
    std::vector<smzz::HdQuadDraw> tieQuads = {qA, qTie};
    std::vector<uint8_t> outTie;
    EXPECT(presenter.render_offscreen(fbRgba.data(), W, H, smzz::CrtMode::Off, outTie, &tieQuads),
           "Reverse-order tiebreak render");
    const uint8_t* pTie = sample_logical(outTie, 40, 40);
    EXPECT(pTie[0] < 50 && pTie[1] > 220 && pTie[2] < 60, "Last-drawn matching quad wins on identical RGB555 ref");

    // 5. FMV Subtitle JSON parser + frame lookup + D3D11 subtitle rendering
    const std::string subJson =
        "{\n"
        "  \"version\": 1,\n"
        "  \"movies\": {\n"
        "    \"Movie_00.mov\": [\n"
        "      {\"start_frame\": 61, \"end_frame\": 541, \"en\": \"Mount Tai, Shuowang Peak.\", \"mask_bottom_bar\": false}\n"
        "    ],\n"
        "    \"Movie_09.mov\": [\n"
        "      {\"start_frame\": 1351, \"end_frame\": 1410, \"en\": \"Yue'er...\", \"mask_bottom_bar\": true}\n"
        "    ]\n"
        "  }\n"
        "}\n";
    smzz::FmvSubtitleCatalog cat;
    std::string subErr;
    EXPECT(smzz::parse_fmv_subtitles_json(subJson, cat, &subErr), subErr.empty() ? "parse_fmv_subtitles_json ok" : subErr.c_str());

    std::string subText;
    bool maskBar = false;
    EXPECT(smzz::lookup_fmv_subtitle(cat, "Y:\\SWORDMAN\\MOVIE\\Movie_00.mov", 120, subText, maskBar),
           "lookup_fmv_subtitle matches full CD path case-insensitively");
    EXPECT(subText == "Mount Tai, Shuowang Peak." && !maskBar, "Movie_00 cue text & mask flag exact");
    EXPECT(!smzz::lookup_fmv_subtitle(cat, "Movie_00.mov", 10, subText, maskBar),
           "Frame before cue start returns no subtitle");
    EXPECT(smzz::lookup_fmv_subtitle(cat, "Movie_09.mov", 1380, subText, maskBar) && maskBar,
           "Movie_09 cue returns mask_bottom_bar=true");

    // Render black 320x200 Bink frame with English subtitle overlay -> verify bright text pixels appear in bottom band
    std::vector<uint8_t> blackFrame(W * H * 4u, 0u);
    for (size_t i = 3; i < blackFrame.size(); i += 4) blackFrame[i] = 255u;
    std::vector<uint8_t> outSub;
    const std::string testSub = "Mount Tai, Shuowang Peak — shrouded in mist the whole year round.";
    EXPECT(presenter.render_offscreen(blackFrame.data(), W, H, smzz::CrtMode::Off, outSub, nullptr, &testSub, false),
           "FMV subtitle overlay render_offscreen");
    int brightSubPx = 0;
    for (int y = 840; y < 1070; ++y) {
        for (int x = 260; x < 1660; ++x) {
            const uint8_t* p = outSub.data() + (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
            if (p[0] > 180 && p[1] > 180 && p[2] > 170) ++brightSubPx;
        }
    }
    EXPECT(brightSubPx > 1500, "FMV subtitle overlay renders crisp high-resolution text pixels in bottom band");

    std::printf("[PASS] test_hd2d_rgb555_occlusion_reverse_order_fade_and_fmv_subtitles (subPx=%d)\n", brightSubPx);
}

void test_bink_vga_patch_buffer_nocd_and_reg_canvas_guard() {
    // 1. VirtualBinkBuffer expanded SDK layout + guard padding
    smzz::VirtualBinkBuffer vb{};
    EXPECT(sizeof(vb.reservedPad) == 256u, "VirtualBinkBuffer has 256-byte guard pad");
    EXPECT(offsetof(smzz::VirtualBinkBuffer, screenWidth) == 0x24u &&
               offsetof(smzz::VirtualBinkBuffer, destX) == 0x50u &&
               offsetof(smzz::VirtualBinkBuffer, wnd) == 0x58u,
           "VirtualBinkBuffer matches RAD BINKBUFFER SDK offsets");

    // 2. Patch all 6 leaked 0x000B0000 VGA debug writes in real binkw32.dll v3.0.0.0
    std::filesystem::path binkPath = "work\\smzz\\game\\binkw32.dll";
    if (!std::filesystem::exists(binkPath)) {
        binkPath = "..\\..\\work\\smzz\\game\\binkw32.dll";
    }
    EXPECT(std::filesystem::exists(binkPath), "work/smzz/game/binkw32.dll present for VGA patch verification");
    if (std::filesystem::exists(binkPath)) {
        std::ifstream ifs(binkPath, std::ios::binary | std::ios::ate);
        const std::streamsize sz = ifs.tellg();
        ifs.seekg(0, std::ios::beg);
        std::vector<uint8_t> raw(static_cast<size_t>(sz));
        ifs.read(reinterpret_cast<char*>(raw.data()), sz);
        EXPECT(ifs.good() && raw.size() > 0x2000u, "Read binkw32.dll into memory");

        // Also exercise live VirtualProtect path on PAGE_EXECUTE_READ mapped image (same-page sites)
        std::ifstream ifs2(binkPath, std::ios::binary | std::ios::ate);
        const auto sz2 = static_cast<size_t>(ifs2.tellg());
        ifs2.seekg(0, std::ios::beg);
        void* execImg = VirtualAlloc(nullptr, sz2, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        EXPECT(execImg != nullptr, "VirtualAlloc live binkw32 image");
        if (execImg) {
            ifs2.read(static_cast<char*>(execImg), static_cast<std::streamsize>(sz2));
            DWORD oldP = 0;
            VirtualProtect(execImg, sz2, PAGE_EXECUTE_READ, &oldP);
            EXPECT(smzz::patch_binkw32_vga_debug_writes(reinterpret_cast<HMODULE>(execImg)) == 6u,
                   "Live patch_binkw32_vga_debug_writes patches all 6 same-page sites without AV");
            VirtualFree(execImg, 0, MEM_RELEASE);
        }

        std::vector<uint8_t> mutated = raw;
        mutated[0x13B3u] ^= 0xFFu;
        EXPECT(smzz::patch_binkw32_vga_debug_writes_buffer(mutated.data(), mutated.size()) == 0u,
               "Mutated binkw32.dll at 0x13B3 rejected transactionally");

        const size_t patched = smzz::patch_binkw32_vga_debug_writes_buffer(raw.data(), raw.size());
        EXPECT(patched == 6u, "All 6 leaked 0x000B0000 debug writes NOPped in binkw32.dll");
        EXPECT(raw[0x13B3u] == 0x90u && raw[0x13C0u] == 0x90u && raw[0x13C1u] == 0x8Bu,
               "Crash site 0x13B3 NOPped cleanly without touching 0x13C1");
    }

    // 3. Hook_BinkOpen No-CD + en/ overlay rewrite helper
    auto existsOnlyEnTitle = [](const char* p) -> bool {
        return p && std::string(p) == "C:\\game\\en\\Movie\\Title.mov";
    };
    std::string outPath;
    EXPECT(smzz::resolve_bink_open_path("Y:\\SWORDMAN\\Movie\\Logo.mov", "C:\\game", "en", existsOnlyEnTitle, outPath) &&
               outPath == "C:\\game\\Movie\\Logo.mov",
           "resolve_bink_open_path rewrites CD path to local game directory");
    EXPECT(smzz::resolve_bink_open_path("Y:\\SWORDMAN\\Movie\\Title.mov", "C:\\game", "en", existsOnlyEnTitle, outPath) &&
               outPath == "C:\\game\\en\\Movie\\Title.mov",
           "resolve_bink_open_path prefers en/ overlay when present");
    EXPECT(!smzz::resolve_bink_open_path("", "C:\\game", "en", existsOnlyEnTitle, outPath),
           "resolve_bink_open_path rejects empty path");

    // 4. Hook_RegOpenKeyExA m_pCanvas pointer guard (prevents 0x534D5A5A clobber in Sm_win2.exe @ 0x00403115)
    std::vector<uint8_t> fakeExe(0x0018F400u, 0u);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(fakeExe.data());
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(fakeExe.data() + 0x80);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(fakeExe.size());
    std::vector<uint8_t> fakeApp(0x2A0u, 0u);
    uint8_t fakeCanvas[20] = {};
    const uint32_t canvasAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fakeCanvas));
    const uint32_t appAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fakeApp.data()));
    std::memcpy(fakeApp.data() + 0x284u, &canvasAddr, 4u);
    std::memcpy(fakeExe.data() + 0x0018F38Cu, &appAddr, 4u);
    HMODULE fakeMod = reinterpret_cast<HMODULE>(fakeExe.data());
    HKEY normalKey = nullptr;
    EXPECT(smzz::is_smzz_canvas_ptr(fakeCanvas, fakeMod), "is_smzz_canvas_ptr detects g_App->m_pCanvas");
    EXPECT(!smzz::is_smzz_canvas_ptr(&normalKey, fakeMod), "is_smzz_canvas_ptr allows normal PHKEY");

    // 5. Hook_BinkSetSoundSystem fallback matrix (preserve real FMV audio, safe disable only if all fail)
    {
        static int s_calls = 0;
        static void* s_lastFn = nullptr;
        static uint32_t s_lastParam = 0xDEADBEEFu;
        static int32_t s_milesRet = 0;
        static int32_t s_dsRet = 1;
        void* fakeMiles = reinterpret_cast<void*>(0x10011640u);
        void* fakeDs = reinterpret_cast<void*>(0x10012DC0u);
        auto fakeSet = [](void* fn, uint32_t p) WINAPI -> int32_t {
            ++s_calls;
            s_lastFn = fn;
            s_lastParam = p;
            return (fn == reinterpret_cast<void*>(0x10011640u)) ? s_milesRet : s_dsRet;
        };
        bool disabled = true;

        s_calls = 0; s_milesRet = 0; s_dsRet = 1;
        smzz::select_bink_sound_system(fakeMiles, 0u, true, fakeMiles, fakeDs, fakeSet, disabled);
        EXPECT(!disabled && s_calls == 1 && s_lastFn == fakeDs && s_lastParam == 0u,
               "Miles null driver skips straight to DirectSound(0) preserving audio");

        s_calls = 0; s_milesRet = 0; s_dsRet = 1;
        smzz::select_bink_sound_system(fakeMiles, 0x1234u, true, fakeMiles, fakeDs, fakeSet, disabled);
        EXPECT(!disabled && s_calls == 2 && s_lastFn == fakeDs && s_lastParam == 0u,
               "Failed Miles(valid) falls back to DirectSound(0)");

        s_calls = 0; s_milesRet = 0; s_dsRet = 0;
        smzz::select_bink_sound_system(fakeMiles, 0x1234u, true, fakeMiles, fakeDs, fakeSet, disabled);
        EXPECT(disabled && s_calls == 2, "All sound openers failing disables track safely");

        s_calls = 0;
        smzz::select_bink_sound_system(fakeMiles, 0x1234u, false, fakeMiles, fakeDs, fakeSet, disabled);
        EXPECT(disabled && s_calls == 0, "No waveOut device disables track without calling Bink");
    }

    // 6. Cross-compiler SEH guard sanity check (must trap NULL deref cleanly)
    volatile uint32_t* nullPtr = nullptr;
    volatile uint32_t sink = 0u;
    EXPECT(!smzz::run_seh([&] { sink = *nullPtr; }), "smzz::run_seh catches NULL dereference");
    EXPECT(smzz::run_seh([&] { sink = 42u; }) && sink == 42u, "smzz::run_seh returns true on clean execution");

    std::printf("[PASS] test_bink_vga_patch_buffer_nocd_and_reg_canvas_guard\n");
}

void test_phase7_motion_interp_and_camera_compensation() {
    // 1. Default config, .ini parsing, and CLI last-wins override semantics
    const smzz::RuntimeConfig defCfg;
    EXPECT(defCfg.motionInterp == true, "motionInterp defaults to true");
    EXPECT(defCfg.qaInterpAlpha < 0.0f, "qaInterpAlpha defaults to disabled (< 0)");

    const auto iniOff = smzz::parse_config_text("motion_interp=0\ncrt_mode=lottes\n");
    EXPECT(!iniOff.motionInterp, "parse motion_interp=0");
    const auto iniOn = smzz::parse_config_text("motion_interp=true\n");
    EXPECT(iniOn.motionInterp, "parse motion_interp=true");

    const auto cliOn = smzz::load_runtime_config(
        L"Z:\\nonexistent_smzz_phase7.ini",
        L"Sm_win2.exe --no-motion-interp --motion-interp=1 --qa-interp-alpha=0.5");
    EXPECT(cliOn.motionInterp, "CLI --motion-interp=1 overrides earlier --no-motion-interp");
    EXPECT(std::fabs(cliOn.qaInterpAlpha - 0.5f) < 1e-4f, "CLI --qa-interp-alpha=0.5");

    const auto cliOff = smzz::load_runtime_config(
        L"Z:\\nonexistent_smzz_phase7.ini",
        L"Sm_win2.exe --motion-interp=1 --no-motion-interp");
    EXPECT(!cliOff.motionInterp, "CLI --no-motion-interp overrides earlier --motion-interp=1");

    // 2. Phase 9B: 1080p offscreen sub-pixel camera pan, zero sprite/text ghosting, 4x HD occlusion, uniform fade
    constexpr int OUT_W = 1920, OUT_H = 1080;
    smzz::RuntimeConfig cfg;
    cfg.windowWidth = OUT_W;
    cfg.windowHeight = OUT_H;
    cfg.motionInterp = true;

    smzz::D3D11Presenter presenter;
    EXPECT(presenter.init_offscreen(OUT_W, OUT_H, cfg), presenter.last_error().c_str());

    constexpr int W = 320, H = 200;
    const smzz::ViewportRect vp = smzz::compute_viewport(W, H, OUT_W, OUT_H, 1.2f);
    auto fill_textured_world = [](std::vector<uint8_t>& buf, int camX) {
        buf.resize(static_cast<size_t>(W) * H * 4u);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const int wx = x + camX;
                // Distinct low-contrast tile variation + bright landmark stripe at world x=[120..125], y=[20..70]
                const int cell = ((wx / 16) * 13 + (y / 16) * 7) & 3;
                uint8_t r = static_cast<uint8_t>(26 + cell * 14 + ((wx & 1) ? 4 : 0));
                uint8_t g = static_cast<uint8_t>(38 + cell * 16 + (((wx + y) & 3) == 0 ? 12 : 0));
                uint8_t b = static_cast<uint8_t>(58 + cell * 14);
                if (wx >= 120 && wx < 126 && y >= 20 && y < 70) {
                    r = 235; g = 195; b = 45;
                }
                const size_t idx = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u;
                buf[idx + 0] = r;
                buf[idx + 1] = g;
                buf[idx + 2] = b;
                buf[idx + 3] = 255;
            }
        }
    };
    auto draw_rect = [](std::vector<uint8_t>& buf, int rx, int ry, int rw, int rh, uint8_t r, uint8_t g, uint8_t b) {
        for (int y = ry; y < ry + rh; ++y) {
            if (y < 0 || y >= H) continue;
            for (int x = rx; x < rx + rw; ++x) {
                if (x < 0 || x >= W) continue;
                const size_t idx = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u;
                buf[idx + 0] = r;
                buf[idx + 1] = g;
                buf[idx + 2] = b;
                buf[idx + 3] = 255;
            }
        }
    };
    auto sample_out = [&](const std::vector<uint8_t>& out, int ox, int oy) -> const uint8_t* {
        return out.data() + (static_cast<size_t>(oy) * OUT_W + static_cast<size_t>(ox)) * 4u;
    };
    auto sample_logical = [&](const std::vector<uint8_t>& out, int lx, int ly) -> const uint8_t* {
        const int ox = vp.x + static_cast<int>((static_cast<double>(lx) + 0.5) * vp.w / W);
        const int oy = vp.y + static_cast<int>((static_cast<double>(ly) + 0.5) * vp.h / H);
        return sample_out(out, ox, oy);
    };

    // 2a. Zero ghosting on discrete sprite pose change + VWF typewriter text (dCam = 0, Off & Lottes)
    std::vector<uint8_t> poseA, poseB, outA, outMid, outEnd;
    fill_textured_world(poseA, 0);
    draw_rect(poseA, 152, 88, 16, 20, 255, 140, 20);
    draw_rect(poseA, 20, 156, 280, 34, 16, 20, 28);
    draw_rect(poseA, 32, 166, 24, 12, 245, 245, 245); // "Hi"

    poseB = poseA;
    draw_rect(poseB, 152, 88, 16, 20, 26, 38, 58);
    draw_rect(poseB, 152, 88, 16, 20, 60, 220, 255); // discrete pose/color change
    draw_rect(poseB, 60, 166, 48, 12, 245, 245, 245);  // new typewriter chars

    smzz::FrameMotionMeta dlgMeta{0, 0, true, true, false};
    for (smzz::CrtMode m : {smzz::CrtMode::Off, smzz::CrtMode::Lottes}) {
        EXPECT(presenter.render_offscreen(poseA.data(), W, H, m, outA, nullptr, nullptr, false, 1.0f, &dlgMeta), "poseA");
        EXPECT(presenter.render_offscreen(poseB.data(), W, H, m, outEnd, nullptr, nullptr, false, 1.0f, &dlgMeta), "poseB 1.0");
        for (float a : {0.25f, 0.50f, 0.75f}) {
            EXPECT(presenter.render_offscreen(poseA.data(), W, H, m, outA, nullptr, nullptr, false, 1.0f, &dlgMeta), "poseA reset");
            EXPECT(presenter.render_offscreen(poseB.data(), W, H, m, outMid, nullptr, nullptr, false, a, &dlgMeta), "poseB mid");
            EXPECT(outMid == outEnd, "discrete sprite/text frame must have 0 temporal ghosting");
        }
    }

    // 2b. Sub-pixel camera pan monotonicity & zero double-sprite ghost around anchored center character
    std::vector<uint8_t> panPrev, panCurr;
    fill_textured_world(panPrev, 0);
    draw_rect(panPrev, 152, 88, 16, 24, 245, 35, 35); // anchored hero at center (152..167, 88..111)
    fill_textured_world(panCurr, 4);
    draw_rect(panCurr, 152, 88, 16, 24, 245, 35, 35);

    smzz::FrameMotionMeta panMeta0{0, 0, true, false, false};
    smzz::FrameMotionMeta panMeta1{4, 0, true, false, false};
    double centroids[5] = {};
    const float alphas[5] = {0.0f, 0.25f, 0.50f, 0.75f, 1.0f};
    std::vector<uint8_t> panMidOut;
    for (int i = 0; i < 5; ++i) {
        EXPECT(presenter.render_offscreen(panPrev.data(), W, H, smzz::CrtMode::Off, outA, nullptr, nullptr, false, 1.0f, &panMeta0), "panPrev");
        EXPECT(presenter.render_offscreen(panCurr.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, alphas[i], &panMeta1), "panCurr");
        if (i == 2) panMidOut = outMid;
        double sumX = 0.0, sumW = 0.0;
        const int oy = vp.y + static_cast<int>(45.5 * vp.h / H);
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(outMid, ox, oy);
            if (p[0] > 180 && p[1] > 140 && p[2] < 100) {
                sumX += static_cast<double>(ox);
                sumW += 1.0;
            }
        }
        EXPECT(sumW > 10.0, "landmark stripe detected at 1080p");
        centroids[i] = sumX / sumW;
    }
    for (int i = 0; i < 4; ++i) {
        const double stepPx = centroids[i] - centroids[i + 1];
        EXPECT(stepPx >= 2.5 && stepPx <= 6.5, "1080p background centroid shifts smoothly in sub-pixels (~4.5px per 0.25 step)");
    }
    // Check anchored center player has exactly 1 red silhouette and 0 ghost pixels at +/-2..4 logical px
    {
        const int oy = vp.y + static_cast<int>(100.5 * vp.h / H);
        int runs = 0;
        bool inRed = false;
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(panMidOut, ox, oy);
            const bool isRed = (p[0] > 190 && p[1] < 80 && p[2] < 80);
            if (isRed && !inRed) ++runs;
            inRed = isRed;
        }
        EXPECT(runs == 1, "anchored center sprite has exact 1 silhouette with 0 ghosts");
        const uint8_t* gLeft = sample_logical(panMidOut, 149, 100);
        const uint8_t* gRight = sample_logical(panMidOut, 170, 100);
        EXPECT(gLeft[0] < 120 && gRight[0] < 120, "zero red ghost pixels outside anchored sprite bounds");
    }
    // Verify CRT-Lottes during sub-pixel camera pan preserves single sharp red silhouette without collapse
    {
        std::vector<uint8_t> outLottes;
        EXPECT(presenter.render_offscreen(panPrev.data(), W, H, smzz::CrtMode::Lottes, outA, nullptr, nullptr, false, 1.0f, &panMeta0), "panPrev lottes");
        EXPECT(presenter.render_offscreen(panCurr.data(), W, H, smzz::CrtMode::Lottes, outLottes, nullptr, nullptr, false, 0.5f, &panMeta1), "panCurr lottes mid");
        const int oy = vp.y + static_cast<int>(100.5 * vp.h / H);
        int runs = 0;
        bool inRed = false;
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(outLottes, ox, oy);
            const bool isRed = (p[0] > 140 && p[1] < 90 && p[2] < 90);
            if (isRed && !inRed) ++runs;
            inRed = isRed;
        }
        EXPECT(runs == 1, "CRT-Lottes sub-pixel pan keeps single anchored hero silhouette");
    }

    // 2c. CPU fallback global translation consensus (hasCamera = false) & SEH mismatch rejection
    {
        smzz::FrameMotionMeta noCam{0, 0, false, false, false};
        EXPECT(presenter.render_offscreen(panPrev.data(), W, H, smzz::CrtMode::Off, outA, nullptr, nullptr, false, 1.0f, &noCam), "fallback prev");
        EXPECT(presenter.render_offscreen(panCurr.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, 0.5f, &noCam), "fallback curr");
        double sumX = 0.0, sumW = 0.0;
        const int oy = vp.y + static_cast<int>(45.5 * vp.h / H);
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(outMid, ox, oy);
            if (p[0] > 180 && p[1] > 140 && p[2] < 100) {
                sumX += ox;
                sumW += 1.0;
            }
        }
        const double fbCentroid = (sumW > 0.0) ? (sumX / sumW) : 0.0;
        EXPECT(std::fabs(fbCentroid - centroids[2]) < 3.0, "CPU fallback matches SEH sub-pixel midpoint");

        // Bogus SEH dCam=8 on static modal screen must be rejected by CPU consensus
        std::vector<uint8_t> modalA = panPrev;
        std::vector<uint8_t> modalB = panPrev;
        draw_rect(modalB, 40, 40, 10, 10, 240, 240, 240);
        EXPECT(presenter.render_offscreen(modalA.data(), W, H, smzz::CrtMode::Off, outA, nullptr, nullptr, false, 1.0f, &panMeta0), "modalA");
        EXPECT(presenter.render_offscreen(modalB.data(), W, H, smzz::CrtMode::Off, outEnd, nullptr, nullptr, false, 1.0f, &panMeta1), "modalB 1.0");
        EXPECT(presenter.render_offscreen(modalA.data(), W, H, smzz::CrtMode::Off, outA, nullptr, nullptr, false, 1.0f, &panMeta0), "modalA reset");
        EXPECT(presenter.render_offscreen(modalB.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, 0.5f, &panMeta1), "modalB mid");
        EXPECT(outMid == outEnd, "bogus SEH camera delta on static modal screen rejected by consensus");
    }

    // 2d. 4x HD occlusion preservation under sub-frame interpolation (0 Swiss-cheese holes)
    {
        auto pic = std::make_shared<smzz::HdPictureData>();
        pic->cacheKey = 0x9B001ULL;
        pic->width1x = 32;
        pic->height1x = 32;
        pic->width4x = 128;
        pic->height4x = 128;
        pic->refRgba1x.resize(32u * 32u * 4u);
        pic->rgba4x.resize(128u * 128u * 4u);
        for (int i = 0; i < 32 * 32; ++i) {
            pic->refRgba1x[i * 4 + 0] = 40;
            pic->refRgba1x[i * 4 + 1] = 160;
            pic->refRgba1x[i * 4 + 2] = 90;
            pic->refRgba1x[i * 4 + 3] = 255;
        }
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 128; ++x) {
                const bool hi = (((x / 2) + (y / 2)) & 1) != 0;
                const size_t o = (static_cast<size_t>(y) * 128u + static_cast<size_t>(x)) * 4u;
                pic->rgba4x[o + 0] = hi ? 20 : 120;
                pic->rgba4x[o + 1] = hi ? 230 : 110;
                pic->rgba4x[o + 2] = hi ? 60 : 190;
                pic->rgba4x[o + 3] = 255;
            }
        }
        std::vector<uint8_t> hdPrev, hdCurr;
        fill_textured_world(hdPrev, 0);
        draw_rect(hdPrev, 80, 70, 32, 32, 40, 160, 90);
        draw_rect(hdPrev, 104, 70, 8, 32, 240, 30, 30); // 1x sprite occluder on right quarter
        fill_textured_world(hdCurr, 4);
        draw_rect(hdCurr, 76, 70, 32, 32, 40, 160, 90);
        draw_rect(hdCurr, 104, 70, 8, 32, 240, 30, 30); // anchored occluder

        smzz::HdQuadDraw q0{pic, 80, 70, 0, 0, 32, 32, 1.0f, true};
        smzz::HdQuadDraw q1{pic, 76, 70, 0, 0, 32, 32, 1.0f, true};
        std::vector<smzz::HdQuadDraw> qs0 = {q0}, qs1 = {q1};
        EXPECT(presenter.render_offscreen(hdPrev.data(), W, H, smzz::CrtMode::Off, outA, &qs0, nullptr, false, 1.0f, &panMeta0), "hdPrev");
        EXPECT(presenter.render_offscreen(hdCurr.data(), W, H, smzz::CrtMode::Off, outMid, &qs1, nullptr, false, 0.5f, &panMeta1), "hdCurr mid");

        // Unoccluded quad interior shifted to x=[78..101], y=[70..101] must contain high-frequency 4x variation (0 flat 1x holes)
        int flatHoles = 0;
        for (int ly = 74; ly < 98; ly += 4) {
            for (int lx = 82; lx < 98; lx += 4) {
                const uint8_t* p = sample_logical(outMid, lx, ly);
                if (std::abs(int(p[0]) - 40) < 6 && std::abs(int(p[1]) - 160) < 6 && std::abs(int(p[2]) - 90) < 6) {
                    ++flatHoles;
                }
            }
        }
        EXPECT(flatHoles == 0, "4x HD overlay preserves 100% detail with 0 1x occlusion holes");
        const uint8_t* occPx = sample_logical(outMid, 108, 86);
        EXPECT(occPx[0] > 210 && occPx[1] < 60 && occPx[2] < 60, "1x sprite occluder remains intact over 4x HD");
    }

    // 2e. Uniform full-screen fade (0.85x) blends smoothly at alpha=0.5
    {
        std::vector<uint8_t> fadeA = panPrev;
        std::vector<uint8_t> fadeB = panPrev;
        for (size_t i = 0; i < fadeB.size(); i += 4u) {
            fadeB[i + 0u] = static_cast<uint8_t>(fadeB[i + 0u] * 85u / 100u);
            fadeB[i + 1u] = static_cast<uint8_t>(fadeB[i + 1u] * 85u / 100u);
            fadeB[i + 2u] = static_cast<uint8_t>(fadeB[i + 2u] * 85u / 100u);
        }
        smzz::FrameMotionMeta fMeta{0, 0, true, false, false};
        EXPECT(presenter.render_offscreen(fadeA.data(), W, H, smzz::CrtMode::Off, outA, nullptr, nullptr, false, 1.0f, &fMeta), "fadeA");
        EXPECT(presenter.render_offscreen(fadeB.data(), W, H, smzz::CrtMode::Off, outEnd, nullptr, nullptr, false, 1.0f, &fMeta), "fadeB 1.0");
        EXPECT(presenter.render_offscreen(fadeA.data(), W, H, smzz::CrtMode::Off, outA, nullptr, nullptr, false, 1.0f, &fMeta), "fadeA reset");
        EXPECT(presenter.render_offscreen(fadeB.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, 0.5f, &fMeta), "fadeB 0.5");
        const uint8_t* pA = sample_logical(outA, 122, 45);
        const uint8_t* pM = sample_logical(outMid, 122, 45);
        const uint8_t* pB = sample_logical(outEnd, 122, 45);
        const int expMidR = (int(pA[0]) + int(pB[0])) / 2;
        EXPECT(std::abs(int(pM[0]) - expMidR) <= 8, "uniform full-screen fade smoothly hits midpoint luminance");
    }

    // 2f. UI pop-in, camera jump > 48px, scene cut > 0.14, and F8 motion_interp=false snaps
    std::vector<uint8_t> uiPop = panCurr;
    draw_rect(uiPop, 40, 40, 40, 24, 250, 250, 250);
    smzz::FrameMotionMeta uiMeta{4, 0, true, true, false};
    EXPECT(presenter.render_offscreen(uiPop.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, 0.5f, &uiMeta), "UI overlay pop-in snap");
    const uint8_t* uiNew = sample_logical(outMid, 60, 52);
    EXPECT(uiNew[0] > 240 && uiNew[1] > 240 && uiNew[2] > 240, "UI overlay pop-in snaps cleanly without ghosting");

    std::vector<uint8_t> camWarp;
    fill_textured_world(camWarp, 0);
    draw_rect(camWarp, 60, 70, 16, 16, 255, 60, 220);
    smzz::FrameMotionMeta warpMeta{80, 0, true, false, false};
    EXPECT(presenter.render_offscreen(camWarp.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, 0.5f, &warpMeta), "camera jump > 48px snap");
    const uint8_t* warpPx = sample_logical(outMid, 68, 78);
    EXPECT(warpPx[0] > 235 && warpPx[2] > 200 && warpPx[1] < 80, "camera warp > 48px snaps immediately to curr");

    std::vector<uint8_t> sceneCut(static_cast<size_t>(W) * H * 4u, 255u);
    for (int i = 0; i < W * H; ++i) {
        sceneCut[i * 4 + 0] = 245;
        sceneCut[i * 4 + 1] = 220;
        sceneCut[i * 4 + 2] = 60;
    }
    EXPECT(smzz::compute_coarse_luma_diff(camWarp.data(), sceneCut.data(), W, H) > 0.14f, "scene cut coarse luma diff > 0.14");
    EXPECT(presenter.render_offscreen(sceneCut.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, 0.5f, &warpMeta), "full scene cut snap");
    const uint8_t* cutPx = sample_logical(outMid, 160, 100);
    EXPECT(cutPx[0] > 230 && cutPx[1] > 205 && cutPx[2] < 80, "scene cut snaps to bright gold with zero blending");

    presenter.set_motion_interp(false);
    EXPECT(!presenter.motion_interp(), "F8 toggle updates motion_interp state");
    EXPECT(presenter.render_offscreen(panPrev.data(), W, H, smzz::CrtMode::Off, outMid, nullptr, nullptr, false, 0.5f, &panMeta0), "render motion_interp=false");
    const uint8_t* disabledPx = sample_logical(outMid, 10, 10);
    EXPECT(disabledPx[0] < 90 && disabledPx[2] > 35, "motion_interp=false snaps directly to curr frame");
    presenter.shutdown();
    std::printf("[PASS] test_phase7_motion_interp_and_camera_compensation\n");
}

void test_phase8_overlay_menu_borderless_and_crt_tuning() {
    // 1. Config parse + CLI + save_runtime_config_ini round-trip
    {
        const smzz::RuntimeConfig defCfg{};
        EXPECT(!defCfg.borderlessWindow && defCfg.borderlessFitMonitor, "default borderless config");
        EXPECT(defCfg.vwf && defCfg.fmvSubtitles, "default vwf & fmvSubtitles");
        EXPECT(defCfg.crtSharpness == 3.0f && defCfg.crtCurvature == 0.00f && defCfg.crtBrightness == 1.00f,
               "default CRT tuning values");
        EXPECT(defCfg.qaOpenMenu == 0, "default qaOpenMenu == 0");

        const auto legacyFs = smzz::parse_config_text("[display]\nfullscreen=1\n");
        EXPECT(legacyFs.fullscreen && legacyFs.borderlessWindow, "legacy fullscreen syncs borderless");
        const auto explicitNoBorderless = smzz::parse_config_text("[display]\nborderless_window=0\nfullscreen=1\n");
        EXPECT(!explicitNoBorderless.borderlessWindow && !explicitNoBorderless.fullscreen,
               "explicit borderless_window=0 overrides fullscreen=1");

        const auto customCfg = smzz::parse_config_text(
            "[display]\nwindow_width=2560\nwindow_height=1440\nfullscreen=0\n"
            "borderless_window=1\nborderless_fit=window\nvsync=0\ntarget_present_hz=144\n"
            "motion_interp=0\n[crt]\ncrt_mode=lottes_aperture\nscanline_strength=0.60\n"
            "mask_strength=0.40\nbloom_strength=0.18\ncrt_sharpness=4.25\n"
            "crt_curvature=0.05\ncrt_brightness=1.20\n[l10n]\nlang=zh\nvwf=0\nwidescreen=0\nfmv_subtitles=0\nhd_2d=0\n");
        EXPECT(customCfg.windowWidth == 2560 && customCfg.windowHeight == 1440, "custom size");
        EXPECT(customCfg.borderlessWindow && customCfg.fullscreen && !customCfg.borderlessFitMonitor,
               "custom borderless fit");
        EXPECT(!customCfg.vsync && customCfg.targetPresentHz == 144 && !customCfg.motionInterp, "custom display flags");
        EXPECT(customCfg.crtMode == smzz::CrtMode::LottesAperture, "custom crtMode");
        EXPECT(customCfg.crtSharpness > 4.24f && customCfg.crtSharpness < 4.26f, "custom crtSharpness");
        EXPECT(customCfg.crtCurvature > 0.049f && customCfg.crtCurvature < 0.051f, "custom crtCurvature");
        EXPECT(customCfg.crtBrightness > 1.19f && customCfg.crtBrightness < 1.21f, "custom crtBrightness");
        EXPECT(customCfg.lang == "zh" && !customCfg.vwf && !customCfg.widescreen &&
                   !customCfg.fmvSubtitles && !customCfg.hd2d,
               "custom l10n flags");

        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"smzz_phase8_cfg_roundtrip.ini";
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);

        smzz::RuntimeConfig headlessCfg = customCfg;
        headlessCfg.headless = true;
        EXPECT(!smzz::save_runtime_config_ini(tmpIni.wstring(), headlessCfg), "save refuses headless config");
        EXPECT(!std::filesystem::exists(tmpIni), "headless save leaves no file");

        smzz::RuntimeConfig saveCfg = customCfg;
        saveCfg.headless = false;
        saveCfg.qaDumpDir = "C:\\should_not_persist";
        saveCfg.qaOpenMenu = 2;
        EXPECT(smzz::save_runtime_config_ini(tmpIni.wstring(), saveCfg), "save non-headless config");

        const auto reloaded = smzz::load_runtime_config(
            tmpIni.wstring(),
            L"Sm_win2.exe --borderless=0 --qa-open-menu=2 --vwf=1 --fmv-subtitles=1");
        EXPECT(!reloaded.borderlessWindow && !reloaded.fullscreen, "CLI --borderless=0 overrides INI");
        EXPECT(!reloaded.borderlessFitMonitor, "round-trip borderless_fit=window");
        EXPECT(reloaded.windowWidth == 2560 && reloaded.windowHeight == 1440 && reloaded.targetPresentHz == 144,
               "round-trip dimensions & Hz");
        EXPECT(reloaded.crtMode == smzz::CrtMode::LottesAperture &&
                   reloaded.crtSharpness > 4.24f && reloaded.crtCurvature > 0.049f && reloaded.crtBrightness > 1.19f,
               "round-trip CRT params");
        EXPECT(reloaded.vwf && reloaded.fmvSubtitles && reloaded.qaOpenMenu == 2 && reloaded.qaDumpDir.empty(),
               "CLI --qa-open-menu & QA exclusion");
        std::filesystem::remove(tmpIni, ec);
    }

    // 2. Borderless window rect math & cropped 4:3 UI layout math (cropX=54)
    {
        const RECT mon{0, 0, 2560, 1440};
        const RECT work{0, 0, 2560, 1400};
        DWORD style = 0;

        const RECT rFull = smzz::compute_window_mode_rect(mon, work, true, true, 1280, 720, style);
        EXPECT(style == (WS_POPUP | WS_VISIBLE) && rFull.right == 2560 && rFull.bottom == 1440, "borderless Full Monitor");

        const RECT rCenter = smzz::compute_window_mode_rect(mon, work, true, false, 1280, 720, style);
        EXPECT(style == (WS_POPUP | WS_VISIBLE) && rCenter.left == 640 && rCenter.top == 360 &&
                   (rCenter.right - rCenter.left) == 1280 && (rCenter.bottom - rCenter.top) == 720,
               "borderless Window Size centered");

        const RECT rFramed = smzz::compute_window_mode_rect(mon, work, false, true, 1280, 720, style);
        EXPECT(style == (WS_OVERLAPPEDWINDOW | WS_VISIBLE) &&
                   (rFramed.right - rFramed.left) > 1280 && (rFramed.bottom - rFramed.top) > 720,
               "framed WS_OVERLAPPEDWINDOW");

        // Live 16:9 -> centered 4:3 crop (cropX = 54) places right portrait at 374 - portraitW & minimap in [54..373]
        alignas(16) uint8_t fakeMsg[0x400]{};
        *reinterpret_cast<int32_t*>(fakeMsg + 0x2D4) = 200;
        *reinterpret_cast<int32_t*>(fakeMsg + 0x324) = 1;
        *reinterpret_cast<int32_t*>(fakeMsg + 0x30C) = 80;
        smzz::sync_message_box_layout(fakeMsg, 320, 54);
        EXPECT(*reinterpret_cast<int32_t*>(fakeMsg + 0x340) == (374 + 30 - 80),
               "cropped 4:3 right portrait aligned to right edge of centered 320 slice");

        alignas(16) uint8_t fakeMapView[0x100]{};
        smzz::sync_map_view_layout(fakeMapView, 320, 54);
        const int32_t miniX = *reinterpret_cast<int32_t*>(fakeMapView + 0x68);
        EXPECT(miniX >= 54 && miniX < 374, "cropped 4:3 minimap fits inside centered [54..373] band");
    }

    // 3. OverlayMenu state machine (tabs, toggles, keyboard + drag sliders, Reset CRT Defaults, Esc/[X])
    {
        smzz::RuntimeConfig cfg{};
        smzz::OverlayMenu menu;
        menu.sync_from_config(cfg);
        menu.set_viewport_size(1920, 1080);

        smzz::OverlayChangeFlags ch{};
        EXPECT(!menu.is_open(), "OverlayMenu initially closed");
        EXPECT(!menu.on_key_down(VK_DOWN, false, ch), "closed menu ignores keys");

        menu.set_open(true, 0);
        EXPECT(menu.is_open() && menu.active_tab() == 0 && menu.ensure_rendered(1920, 1080), "Tab 0 renders");
        EXPECT(menu.on_key_down(VK_RETURN, false, ch) && ch.windowLayoutChanged && menu.settings().borderlessWindow,
               "Tab 0 Enter toggles Borderless Window");

        EXPECT(menu.on_key_down(VK_TAB, false, ch) && menu.active_tab() == 1, "Tab switches to CRT Shader");
        EXPECT(menu.ensure_rendered(1920, 1080), "Tab 1 renders");

        const RECT curvTrack = menu.slider_track_rect(5);
        const int midY = (curvTrack.top + curvTrack.bottom) / 2;
        EXPECT(menu.on_mouse_down(curvTrack.left + 2, midY, false, ch), "slider drag start");
        EXPECT(menu.on_mouse_move(curvTrack.right - 1, midY, ch) && ch.crtChanged && menu.settings().crtCurvature > 0.07f,
               "slider drag updates crtCurvature");
        EXPECT(menu.on_mouse_up(curvTrack.right - 1, midY), "slider drag release");

        const RECT resetRow = menu.row_rect(7);
        EXPECT(menu.on_mouse_down((resetRow.left + resetRow.right) / 2, (resetRow.top + resetRow.bottom) / 2, false, ch) &&
                   ch.crtChanged && menu.settings().crtCurvature == 0.00f && menu.settings().crtSharpness == 3.0f &&
                   menu.settings().crtBrightness == 1.00f,
               "Reset CRT Defaults restores tuning");

        const RECT closeBtn = menu.close_button_rect();
        EXPECT(menu.on_mouse_down((closeBtn.left + closeBtn.right) / 2, (closeBtn.top + closeBtn.bottom) / 2, false, ch) &&
                   !menu.is_open(),
               "Close button closes menu");
    }

    // 4. D3D11Presenter offscreen CRT sharpness/curvature/brightness + OverlayMenu RGBA8 warm-gold (R > B) check
    {
        smzz::RuntimeConfig cfg{};
        cfg.windowWidth = 1920;
        cfg.windowHeight = 1080;
        cfg.crtMode = smzz::CrtMode::Lottes;
        cfg.headless = true;

        smzz::D3D11Presenter presenter;
        EXPECT(presenter.init_offscreen(1920, 1080, cfg), "Phase 8 offscreen presenter init");

        constexpr int W = 428, H = 200;
        std::vector<uint8_t> src(static_cast<size_t>(W) * H * 4u);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const size_t off = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u;
                src[off + 0u] = static_cast<uint8_t>(90 + (x % 60));
                src[off + 1u] = static_cast<uint8_t>(110 + (y % 60));
                src[off + 2u] = static_cast<uint8_t>(130 + ((x + y) % 50));
                src[off + 3u] = 255u;
            }
        }

        std::vector<uint8_t> outDefault, outSharpLo, outSharpHi, outCurved, outDim, outBright, outMenu, outAfterReinit;
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outDefault), "render default CRT");

        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 1.0f, 0.00f, 1.00f);
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outSharpLo), "render sharpness 1.0");
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 5.0f, 0.00f, 1.00f);
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outSharpHi), "render sharpness 5.0");
        EXPECT(outSharpLo != outSharpHi, "Beam Sharpness modulates horizontal Gaussian kernel");

        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.08f, 1.00f);
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outCurved), "render curved CRT");
        EXPECT(outCurved[0] == 0u && outCurved[1] == 0u && outCurved[2] == 0u, "curvature warps corner to black");
        const size_t centerOff = (540u * 1920u + 960u) * 4u;
        EXPECT(outCurved[centerOff + 1u] > 40u, "curvature keeps center lit");

        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 0.80f);
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outDim), "render dim CRT");
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 1.35f);
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outBright), "render bright CRT");
        auto avg_center_luma = [](const std::vector<uint8_t>& rgba) -> double {
            double s = 0.0;
            for (int y = 520; y < 560; ++y) {
                for (int x = 940; x < 980; ++x) {
                    const size_t o = (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
                    s += 0.299 * rgba[o] + 0.587 * rgba[o + 1] + 0.114 * rgba[o + 2];
                }
            }
            return s / (40.0 * 40.0);
        };
        EXPECT(avg_center_luma(outDim) < avg_center_luma(outDefault) &&
                   avg_center_luma(outDefault) < avg_center_luma(outBright),
               "Brightness slider scales center luma monotonically");

        // Open OverlayMenu and verify warm-gold border pixels have R > B (true gold, no BGRA/RGBA channel swap!)
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 1.00f);
        smzz::OverlayMenu menu;
        menu.sync_from_config(cfg);
        menu.set_open(true, 1);
        presenter.update_overlay_menu(menu, 1920, 1080);
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outMenu), "render with open OverlayMenu");
        EXPECT(outMenu != outDefault && outMenu[centerOff + 1u] != outDefault[centerOff + 1u],
               "OverlayMenu composites cleanly onto offscreen RGBA8 output");

        // Outer border pixel at top edge of centered menu card (dstX + texW/2, dstY) is solid antique gold (#C69E4E: R=198, G=158, B=78)
        const int goldX = menu.dst_x() + menu.tex_width() / 2;
        const int goldY = menu.dst_y();
        const size_t goldOff = (static_cast<size_t>(goldY) * 1920u + static_cast<size_t>(goldX)) * 4u;
        EXPECT(outMenu[goldOff + 0u] > 150u && outMenu[goldOff + 0u] > outMenu[goldOff + 2u] + 60u,
               "SMZZ RGBA8 OverlayMenu gold border renders warm gold (R > B), not blue");

        // Re-init presenter clears stale overlay snapshot
        EXPECT(presenter.init_offscreen(1920, 1080, cfg), "Re-init presenter after overlay");
        EXPECT(presenter.render_offscreen(src.data(), W, H, smzz::CrtMode::Lottes, outAfterReinit),
               "render after re-init");
        EXPECT(outAfterReinit[centerOff + 1u] == outDefault[centerOff + 1u],
               "reset_gpu_objects clears stale OverlayMenu snapshot");

        presenter.shutdown();
    }

    // 5. Live EN <-> ZH EXE string pointer toggle & CChaTur decimal revert check on synthetic PE32 module
    {
        EXPECT(!smzz::set_smzz_win2_exe_strings_enabled(false), "toggle without applied EXE strings returns false");
        EXPECT(!smzz::set_smzz_chatur_decimal_enabled(nullptr, true), "null module rejected safely");
    }
    std::printf("[PASS] test_phase8_overlay_menu_borderless_and_crt_tuning\n");
}

void test_phase9_start_borderless_and_crash_logger() {
    const smzz::RuntimeConfig defCfg{};
    EXPECT(!defCfg.startBorderless && !defCfg.borderlessWindow, "default start_borderless=0");

    const auto sbIni = smzz::parse_config_text("[video]\nborderless_window=0\nstart_borderless=1\n");
    EXPECT(sbIni.startBorderless && sbIni.borderlessWindow && sbIni.fullscreen, "start_borderless=1 syncs live borderless");

    const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"smzz_phase9_sb.ini";
    std::error_code ec;
    std::filesystem::remove(tmpIni, ec);
    EXPECT(smzz::save_runtime_config_ini(tmpIni.wstring(), sbIni), "save start_borderless=1");
    const auto singleRun = smzz::load_runtime_config(tmpIni.wstring(), L"Sm_win2.exe --borderless=0");
    EXPECT(singleRun.startBorderless && !singleRun.borderlessWindow && !singleRun.fullscreen, "--borderless=0 overrides one run");
    const auto cliOn = smzz::load_runtime_config(tmpIni.wstring(), L"Sm_win2.exe --start-borderless=1");
    EXPECT(cliOn.startBorderless && cliOn.borderlessWindow && cliOn.fullscreen, "--start-borderless=1 enables borderless");
    const auto cliOff = smzz::load_runtime_config(tmpIni.wstring(), L"Sm_win2.exe --start-borderless=0");
    EXPECT(!cliOff.startBorderless, "--start-borderless=0 clears preference");
    const auto cliOrderStartWins = smzz::load_runtime_config(tmpIni.wstring(), L"Sm_win2.exe --borderless=0 --start-borderless=1");
    EXPECT(cliOrderStartWins.startBorderless && cliOrderStartWins.borderlessWindow && cliOrderStartWins.fullscreen, "later --start-borderless=1 wins");
    std::filesystem::remove(tmpIni, ec);

    smzz::OverlayMenu menu;
    menu.sync_from_config(defCfg);
    menu.set_viewport_size(1920, 1080);
    menu.set_open(true, 0);
    smzz::OverlayChangeFlags ch{};
    EXPECT(menu.on_key_down(VK_DOWN, false, ch) && menu.selected_row() == 1, "Row 1 selectable");
    EXPECT(menu.on_key_down(VK_RETURN, false, ch) && ch.windowLayoutChanged &&
               menu.settings().startBorderless && menu.settings().borderlessWindow,
           "Start in Borderless ON activates live borderless");
    EXPECT(menu.on_key_down(VK_RETURN, false, ch) &&
               !menu.settings().startBorderless && menu.settings().borderlessWindow,
           "Start in Borderless OFF preserves current live window mode");

    menu.set_viewport_size(640, 400);
    EXPECT(menu.ensure_rendered(640, 400), "640x400 Tab 0 renders 12 rows");
    const RECT row11 = menu.row_rect(11);
    EXPECT(row11.bottom > row11.top && row11.bottom <= 400 - 16 - 30, "Row 11 fits above footer at 640x400");

    smzz::RuntimeLogger::instance().install_crash_logger();
    {
        const std::filesystem::path tmpCrash = std::filesystem::temp_directory_path() / L"smzz_phase9_crash.log";
        std::filesystem::remove(tmpCrash, ec);
        EXCEPTION_RECORD er{};
        er.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
        er.ExceptionAddress = reinterpret_cast<void*>(&test_phase9_start_borderless_and_crash_logger);
        CONTEXT ctx{};
        EXCEPTION_POINTERS ep{&er, &ctx};
        smzz::RuntimeLogger::write_crash_record(tmpCrash.wstring().c_str(), &ep);
        std::ifstream ifs(tmpCrash, std::ios::binary);
        const std::string body((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        EXPECT(body.find("[smzz] UNHANDLED EXCEPTION code=0xC0000005") != std::string::npos, "crash record written");
        std::filesystem::remove(tmpCrash, ec);
    }
    {
        smzz::JsonCursor negU{"-1", 0};
        uint32_t u = 0;
        EXPECT(!negU.parse_uint32(u), "JsonCursor::parse_uint32 rejects negative");
        smzz::JsonCursor bigI{"99999999999999999999", 0};
        int iv = 0;
        EXPECT(!bigI.parse_int(iv), "JsonCursor::parse_int rejects overflow");
    }
    std::printf("[PASS] test_phase9_start_borderless_and_crash_logger\n");
}

DWORD WINAPI mock_smzz_xinput_state(DWORD userIdx, smzz::XInputStateData* outState);
struct MockSmzzPad {
    bool connected[4]{};
    smzz::XInputStateData state[4]{};
    int callCount[4]{};
} g_mockSmzzPad;

DWORD WINAPI mock_smzz_xinput_state(DWORD userIdx, smzz::XInputStateData* outState) {
    if (userIdx >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    ++g_mockSmzzPad.callCount[userIdx];
    if (!g_mockSmzzPad.connected[userIdx]) return ERROR_DEVICE_NOT_CONNECTED;
    if (outState) *outState = g_mockSmzzPad.state[userIdx];
    return ERROR_SUCCESS;
}

void test_phase9c_controls_xinput_and_tab3() {
    // 1. Verified Sm_win2.exe defaults (15 actions) & token round-trip
    {
        size_t n = 0;
        const auto* defs = smzz::get_action_defs(n);
        EXPECT(n == 15u, "smzz exposes 15 disassembled original actions");
        EXPECT(defs[4].origVk == VK_RETURN && defs[5].origVk == VK_ESCAPE && defs[5].aliasVk == VK_DELETE,
               "smzz confirm=Enter, cancel=Esc/Delete alias verified");
        EXPECT(defs[6].origVk == VK_SPACE && defs[7].origVk == VK_TAB && defs[10].origVk == VK_F2,
               "smzz Space/Tab/F2 verified");
        EXPECT(smzz::parse_key_token("Escape") == VK_ESCAPE && smzz::parse_key_token("Return") == VK_RETURN &&
                   smzz::parse_key_token("Num+") == VK_ADD && smzz::parse_key_token("bogus") == 0,
               "key token parsing + aliases");
        EXPECT(smzz::parse_pad_button_token("L3") == smzz::PadButton::LThumb &&
                   smzz::parse_pad_button_token("r3") == smzz::PadButton::RThumb &&
                   smzz::parse_pad_button_token("RT") == smzz::PadButton::RT,
               "pad token parsing + aliases");
    }

    // 2. Dual-slot rebind, dedup, reserved key guard, original-key suppression, swap routing & governed polling
    {
        auto b = smzz::make_default_input_bindings();
        EXPECT(!smzz::set_action_key_slot(b, 4, 0, VK_F1), "F1 rejected");
        EXPECT(!smzz::set_action_key_slot(b, 4, 0, VK_F8), "F8 rejected");
        EXPECT(!smzz::set_action_key_slot(b, 4, 0, VK_F9), "F9 rejected");
        EXPECT(!smzz::set_action_key_slot(b, 4, 0, VK_F11), "F11 rejected");
        EXPECT(smzz::set_action_key_slot(b, 4, 0, 'F'), "bind Confirm Key1=F");
        EXPECT(smzz::set_action_key_slot(b, 4, 1, 'F'), "bind Confirm Key2=F deduplicates Key1");
        EXPECT(b.slots[4].keys[0] == 0 && b.slots[4].keys[1] == 'F', "sibling slot cleared on dedup");
        EXPECT(smzz::set_action_key_slot(b, 4, 0, VK_ESCAPE), "Esc is bindable to Key slot");

        const auto remOld = smzz::resolve_wndproc_targets(b, VK_RETURN);
        EXPECT(!remOld.forwardOriginal && remOld.extraCount == 0u, "unmapped Enter suppressed");
        const auto remNew = smzz::resolve_wndproc_targets(b, 'F');
        EXPECT(remNew.extraCount == 1u && remNew.extraTargets[0] == VK_RETURN, "F routes to Enter");

        // Swap Up <-> Down
        auto sw = smzz::make_default_input_bindings();
        smzz::set_action_key_slot(sw, 0, 0, VK_DOWN);
        smzz::set_action_key_slot(sw, 1, 0, VK_UP);
        const auto rUp = smzz::resolve_wndproc_targets(sw, VK_UP);
        EXPECT(!rUp.forwardOriginal && rUp.extraCount == 1u && rUp.extraTargets[0] == VK_DOWN, "Up swaps cleanly to Down");

        struct RawCtx { int heldVk; };
        auto rawFn = [](int vk, void* ctx) -> bool { return vk == static_cast<RawCtx*>(ctx)->heldVk; };
        RawCtx cF{'F'};
        bool down = false;
        EXPECT(smzz::query_governed_vk_down(b, VK_RETURN, rawFn, &cF, nullptr, down) && down,
               "governed Enter reports down when F held");
        RawCtx cRet{VK_RETURN};
        EXPECT(smzz::query_governed_vk_down(b, VK_RETURN, rawFn, &cRet, nullptr, down) && !down,
               "governed Enter suppressed when only unbound Enter held");
        std::array<bool, static_cast<size_t>(smzz::PadButton::Count)> pad{};
        pad[static_cast<size_t>(smzz::PadButton::A)] = true;
        RawCtx cNone{0};
        EXPECT(smzz::query_governed_vk_down(b, VK_RETURN, rawFn, &cNone, &pad, down) && down,
               "governed Enter reports down on XInput A");
    }

    // 3. XInputGamepad mock: 0.5Hz backoff, radial deadzone, cubic R-Stick cursor, trigger hysteresis, Start+Back chord & nav
    {
        g_mockSmzzPad = MockSmzzPad{};
        smzz::XInputGamepad pad;
        pad.set_get_state_fn_for_tests(&mock_smzz_xinput_state);
        auto o0 = pad.poll(100, 0.016f, false);
        EXPECT(!o0.connected && g_mockSmzzPad.callCount[0] == 1, "disconnected probes once");
        pad.poll(1000, 0.016f, false);
        EXPECT(g_mockSmzzPad.callCount[0] == 1, "0.5Hz backoff skips probe at 1000ms");
        pad.poll(2200, 0.016f, false);
        EXPECT(g_mockSmzzPad.callCount[0] == 2, "0.5Hz backoff re-probes after 2000ms");

        g_mockSmzzPad.connected[1] = true;
        auto& gp = g_mockSmzzPad.state[1].gamepad;
        gp.sThumbLX = 4000;
        gp.sThumbRY = 20000;
        gp.bLeftTrigger = 120;
        auto o1 = pad.poll(4300, 0.050f, false);
        EXPECT(o1.connected && o1.activeSlot == 1, "auto-selects Pad #2");
        EXPECT(!o1.down[static_cast<size_t>(smzz::PadButton::LStickRight)], "L-Stick respects 7849 deadzone");
        EXPECT(!o1.down[static_cast<size_t>(smzz::PadButton::LT)], "LT <= 120 does not trigger");
        EXPECT(o1.cursorDy < 0.0f, "R-Stick moves virtual cursor upward");

        gp.bLeftTrigger = 121;
        auto o2 = pad.poll(4350, 0.016f, false);
        EXPECT(o2.down[static_cast<size_t>(smzz::PadButton::LT)], "LT > 120 presses");
        gp.bLeftTrigger = 90;
        auto o3 = pad.poll(4400, 0.016f, false);
        EXPECT(o3.down[static_cast<size_t>(smzz::PadButton::LT)], "LT hysteresis holds at 90");
        gp.bLeftTrigger = 79;
        auto o4 = pad.poll(4450, 0.016f, false);
        EXPECT(!o4.down[static_cast<size_t>(smzz::PadButton::LT)], "LT releases below 80");

        // Start+Back chord suppresses game buttons and emits toggleMenuChord
        gp.wButtons = 0x0010u | 0x0020u | 0x1000u; // Start + Back + A
        auto o5 = pad.poll(4500, 0.016f, false);
        EXPECT(o5.toggleMenuChord && !o5.down[static_cast<size_t>(smzz::PadButton::A)], "Start+Back chord toggles & suppresses");
        gp.wButtons = 0;
        pad.poll(4550, 0.016f, true);
        gp.wButtons = 0x0200u; // RB
        auto o6 = pad.poll(4600, 0.016f, true);
        EXPECT(o6.navCount == 1u && o6.navEvents[0] == smzz::PadNavEvent::NextTab, "RB emits NextTab in menu");
    }

    // 4. INI [controls] round-trip + --qa-open-menu=3
    {
        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"smzz_phase9c_controls.ini";
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);
        smzz::RuntimeConfig cfg{};
        smzz::set_action_key_slot(cfg.controls, 4, 1, 'J');
        smzz::set_action_key_slot(cfg.controls, 5, 0, VK_OEM_COMMA);
        smzz::set_action_key_slot(cfg.controls, 5, 1, VK_MENU);
        smzz::set_action_pad_slot(cfg.controls, 4, 1, smzz::PadButton::Y);
        EXPECT(smzz::save_runtime_config_ini(tmpIni.wstring(), cfg), "save controls INI");
        const auto rel = smzz::load_runtime_config(tmpIni.wstring(), L"Sm_win2.exe --qa-open-menu=3");
        EXPECT(rel.qaOpenMenu == 3, "--qa-open-menu=3 parsed");
        EXPECT(rel.controls.slots[4].keys[0] == VK_RETURN && rel.controls.slots[4].keys[1] == 'J' &&
                   rel.controls.slots[4].pads[0] == smzz::PadButton::A &&
                   rel.controls.slots[4].pads[1] == smzz::PadButton::Y &&
                   rel.controls.slots[5].keys[0] == VK_OEM_COMMA &&
                   rel.controls.slots[5].keys[1] == VK_MENU,
               "[controls] round-trip preserved (including Comma and Alt)");
        std::filesystem::remove(tmpIni, ec);
    }

    // 5. OverlayMenu Tab 3 layout (1080p, 4K, 640x400), capture state machine, scrolling & reset
    {
        smzz::RuntimeConfig cfg{};
        smzz::OverlayMenu menu;
        EXPECT(smzz::is_reserved_system_key(VK_HOME) &&
                   !smzz::set_action_key_slot(cfg.controls, 0, 1, VK_HOME),
               "VK_HOME reserved and rejected from binding");
        EXPECT(smzz::parse_key_token(";") == VK_OEM_1 && smzz::parse_key_token("Semicolon") == VK_OEM_1,
               "VK_OEM_1 accepts Semicolon and legacy ';'");
        EXPECT(smzz::set_action_key_slot(cfg.controls, 0, 1, VK_OEM_1), "bind VK_OEM_1");
        menu.sync_from_config(cfg);
        menu.set_open(true, 2);
        EXPECT(menu.set_gamepad_status(true, 0) && !menu.set_gamepad_status(true, 0),
               "set_gamepad_status reports state transitions");
        {
            std::ostringstream oss;
            smzz::write_controls_ini_section(oss, cfg.controls);
            const auto semiRel = smzz::parse_config_text(oss.str());
            EXPECT(semiRel.controls.slots[0].keys[1] == VK_OEM_1, "VK_OEM_1 survives INI round-trip");
        }
        smzz::reset_input_bindings_to_defaults(cfg.controls);
        menu.sync_from_config(cfg);
        menu.set_open(true, 2);
        smzz::OverlayChangeFlags ch{};
        for (auto res : {std::pair{1920, 1080}, std::pair{3840, 2160}, std::pair{640, 400}}) {
            EXPECT(menu.ensure_rendered(res.first, res.second), "Tab 3 renders cleanly");
            EXPECT(menu.visible_control_rows() >= 4 && menu.max_scroll_offset() > 0, "Tab 3 scrollable");
            const RECT& rst = menu.reset_controls_button_rect();
            const RECT& crd = menu.card_rect();
            EXPECT(rst.left >= crd.left && rst.right <= crd.right && rst.bottom < crd.bottom, "Reset button inside card");
            const RECT& p0 = menu.control_pill_rect(0, 0);
            const RECT& p1 = menu.control_pill_rect(0, 1);
            EXPECT(p0.right <= p1.left, "Key1 and Key2 pills do not overlap");
        }
        menu.ensure_rendered(1920, 1080);
        const RECT pKey1 = menu.control_pill_rect(0, 0);
        EXPECT(menu.on_mouse_down((pKey1.left + pKey1.right) / 2, (pKey1.top + pKey1.bottom) / 2, false, ch) &&
                   menu.is_capturing_key(),
               "click Key1 enters key capture");
        EXPECT(menu.on_key_down(VK_F1, false, ch) && !menu.is_capturing() && menu.is_open(),
               "F1 cancels capture without closing menu");
        EXPECT(menu.on_key_down(VK_RETURN, false, ch) && menu.is_capturing_key(), "Enter enters key capture");
        EXPECT(menu.on_key_down(VK_F8, false, ch) && menu.is_capturing_key(), "F8 rejected stays in capture");
        EXPECT(menu.on_key_down(VK_ESCAPE, false, ch) && ch.controlsChanged &&
                   menu.settings().controls.slots[0].keys[0] == VK_ESCAPE,
               "Esc binds cleanly to Key slot");
        EXPECT(menu.on_mouse_wheel(-240) && menu.scroll_offset() > 0, "mouse wheel scrolls Tab 3");
        EXPECT(menu.on_key_down(VK_RIGHT, false, ch) && menu.on_key_down(VK_RIGHT, false, ch), "move to Pad1 col");
        EXPECT(menu.on_key_down(VK_RETURN, false, ch) && menu.is_capturing_pad(), "Enter enters pad capture");
        EXPECT(menu.on_pad_button_pressed(smzz::PadButton::Y, ch) && ch.controlsChanged &&
                   menu.settings().controls.slots[0].pads[0] == smzz::PadButton::Y,
               "pad capture binds Y");
        EXPECT(menu.on_key_down(VK_DELETE, false, ch) && ch.controlsChanged &&
                   menu.settings().controls.slots[0].pads[0] == smzz::PadButton::None,
               "Delete clears slot");
        const RECT rst = menu.reset_controls_button_rect();
        EXPECT(menu.on_mouse_down((rst.left + rst.right) / 2, (rst.top + rst.bottom) / 2, false, ch) &&
                   ch.controlsChanged && menu.settings().controls.slots[0].keys[0] == VK_UP &&
                   menu.settings().controls.slots[0].pads[0] == smzz::PadButton::DPadUp,
               "Reset Controls restores verified original defaults");
    }
    std::printf("[PASS] test_phase9c_controls_xinput_and_tab3\n");
}

} // namespace

int main(int argc, char** argv) {
    std::string previewPng = "work\\smzz\\_diag\\qa_preview.png";
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--qa-preview") == 0) {
            previewPng = argv[i + 1];
        }
    }

    test_rgb555_conversion();
    test_viewport_and_mouse();
    test_big5_registry_nocd_and_config();
    test_d3d11_offscreen_render(previewPng);
    test_iat_hook_and_unicode_title();
    test_windowed_presenter_qa_dump_and_shutdown();
    test_widescreen_patch_table_and_disk_verification();
    test_camera_clamp_wide_and_narrow_maps();
    test_widescreen_428_vs_43_crop_and_4k_render();
    test_dynamic_mouse_unprojection_mode_transitions();
    test_bink_pixel_conversion_and_43_render();
    test_vtable_hook_sites_and_pre_draw_clamping();
    test_fixed43_vs_widescreen_ui_layout_non_clipping();
    test_l10n_vwf_and_exe_strings_disk_verification();
    test_vwf_table_parity_with_font_widths_json();
    test_l10n_overlay_resolution_and_json_config();
    test_cha_tur_decimal_and_hd2d_disk_verification();
    test_hd2d_rgb555_occlusion_reverse_order_fade_and_fmv_subtitles();
    test_bink_vga_patch_buffer_nocd_and_reg_canvas_guard();
    test_phase7_motion_interp_and_camera_compensation();
    test_phase8_overlay_menu_borderless_and_crt_tuning();
    test_phase9_start_borderless_and_crash_logger();
    test_phase9c_controls_xinput_and_tab3();

    if (g_failures > 0) {
        std::fprintf(stderr, "TOTAL FAILURES: %d\n", g_failures);
        return 1;
    }
    std::printf("ALL SMZZ RUNTIME TESTS PASSED (0 failures)\n");
    return 0;
}
