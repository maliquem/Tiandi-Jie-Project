#include "config.h"
#include "d3d11_presenter.h"
#include "iat_hook.h"
#include "pixel_math.h"
#include "png_writer.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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
    EXPECT(cfg.crtMode == smzz::CrtMode::SlotMask && std::abs(cfg.scanlineStrength - 0.40f) < 1e-4f, "CRT INI parsed");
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

    std::vector<uint8_t> outOff, outGrille, outSlot;
    EXPECT(presenter.render_offscreen(srcRgba.data(), W, H, smzz::CrtMode::Off, outOff), "render_offscreen Off");
    EXPECT(presenter.render_offscreen(srcRgba.data(), W, H, smzz::CrtMode::ApertureGrille, outGrille), "render_offscreen ApertureGrille");
    EXPECT(presenter.render_offscreen(srcRgba.data(), W, H, smzz::CrtMode::SlotMask, outSlot), "render_offscreen SlotMask");

    auto pixel_at = [](const std::vector<uint8_t>& buf, int x, int y) -> const uint8_t* {
        return buf.data() + (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
    };

    // Assert pure black pillarbox [0..239] and [1680..1919] across multiple scanlines
    bool pillarboxClean = true;
    for (int y : {0, 270, 540, 810, 1079}) {
        for (int x = 0; x < 240; ++x) {
            const uint8_t* p = pixel_at(outGrille, x, y);
            if (p[0] != 0 || p[1] != 0 || p[2] != 0) pillarboxClean = false;
        }
        for (int x = 1680; x < 1920; ++x) {
            const uint8_t* p = pixel_at(outGrille, x, y);
            if (p[0] != 0 || p[1] != 0 || p[2] != 0) pillarboxClean = false;
        }
    }
    EXPECT(pillarboxClean, "1080p pillarbox [0..239] & [1680..1919] strictly pure black");

    // Assert active 4:3 region [240..1679] has non-black rendered content
    uint64_t activeSumOff = 0, activeSumGrille = 0, diffGrilleVsOff = 0, diffSlotVsGrille = 0;
    for (int y = 100; y < 980; y += 5) {
        for (int x = 260; x < 1660; x += 5) {
            const uint8_t* pOff = pixel_at(outOff, x, y);
            const uint8_t* pGr = pixel_at(outGrille, x, y);
            const uint8_t* pSl = pixel_at(outSlot, x, y);
            activeSumOff += pOff[0] + pOff[1] + pOff[2];
            activeSumGrille += pGr[0] + pGr[1] + pGr[2];
            diffGrilleVsOff += std::abs(int(pGr[0]) - int(pOff[0])) + std::abs(int(pGr[1]) - int(pOff[1]));
            diffSlotVsGrille += std::abs(int(pSl[0]) - int(pGr[0])) + std::abs(int(pSl[1]) - int(pGr[1]));
        }
    }
    EXPECT(activeSumOff > 1000000u, "Active 4:3 region rendered brightly (Off)");
    EXPECT(activeSumGrille > 500000u, "Active 4:3 region rendered brightly (ApertureGrille)");
    EXPECT(diffGrilleVsOff > 50000u, "ApertureGrille shader visually modulates sharp output");
    EXPECT(diffSlotVsGrille > 10000u, "SlotMask shader differs from ApertureGrille");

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
        EXPECT(smzz::write_rgba8_png(previewPngPath, 1920, 1080, outGrille.data()), "write_rgba8_png preview");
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
    cfg.crtMode = smzz::CrtMode::ApertureGrille;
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

    if (g_failures > 0) {
        std::fprintf(stderr, "TOTAL FAILURES: %d\n", g_failures);
        return 1;
    }
    std::printf("ALL SMZZ RUNTIME TESTS PASSED (0 failures)\n");
    return 0;
}
