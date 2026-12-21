#include "config.h"
#include "d3d11_presenter.h"
#include "ddraw_com.h"
#include "fmv_subtitles.h"
#include "hd_texture_pack.h"
#include "hooks.h"
#include "iat_hook.h"
#include "l10n_hook.h"
#include "overlay_menu.h"
#include "pixel_math.h"
#include "png_writer.h"
#include "runtime_util.h"
#include "widescreen_patch.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failed = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failed;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_pixel_conversion() {
    // RGB555: pure red (31,0,0) = 0x7C00, pure green (0,31,0) = 0x03E0, pure blue (0,0,31) = 0x001F, white = 0x7FFF
    const uint16_t src555[4] = {0x7C00u, 0x03E0u, 0x001Fu, 0x7FFFu};
    uint8_t bgra[16] = {};
    ychjl::rgb555_to_bgra8(reinterpret_cast<const uint8_t*>(src555), 8, 4, 1, true, bgra);
    // BGRA layout: [0]=B, [1]=G, [2]=R, [3]=A
    CHECK(bgra[0] == 0 && bgra[1] == 0 && bgra[2] == 255 && bgra[3] == 255);
    CHECK(bgra[4] == 0 && bgra[5] == 255 && bgra[6] == 0 && bgra[7] == 255);
    CHECK(bgra[8] == 255 && bgra[9] == 0 && bgra[10] == 0 && bgra[11] == 255);
    CHECK(bgra[12] == 255 && bgra[13] == 255 && bgra[14] == 255 && bgra[15] == 255);

    // RGB565: pure red = 0xF800, pure green = 0x07E0, pure blue = 0x001F, mid green (32/63) = 0x0400 -> (32<<2)|(32>>4) = 130
    const uint16_t src565[4] = {0xF800u, 0x07E0u, 0x001Fu, 0x0400u};
    std::memset(bgra, 0, sizeof(bgra));
    ychjl::rgb565_to_bgra8(reinterpret_cast<const uint8_t*>(src565), 8, 4, 1, true, bgra);
    CHECK(bgra[0] == 0 && bgra[1] == 0 && bgra[2] == 255 && bgra[3] == 255);
    CHECK(bgra[4] == 0 && bgra[5] == 255 && bgra[6] == 0 && bgra[7] == 255);
    CHECK(bgra[8] == 255 && bgra[9] == 0 && bgra[10] == 0 && bgra[11] == 255);
    CHECK(bgra[12] == 0 && bgra[13] == 130 && bgra[14] == 0 && bgra[15] == 255);

    // Bottom-up flip verification (2x2)
    const uint16_t src2x2[4] = {0xF800u, 0xF800u, 0x001Fu, 0x001Fu}; // row 0 red, row 1 blue
    ychjl::rgb565_to_bgra8(reinterpret_cast<const uint8_t*>(src2x2), 4, 2, 2, false, bgra);
    CHECK(bgra[0] == 255 && bgra[2] == 0);   // top row becomes blue
    CHECK(bgra[8] == 0 && bgra[10] == 255);  // bottom row becomes red
}

void test_par_1_1_viewport_and_mouse() {
    // 640x480 PAR 1:1 inside 1920x1080 -> exact 1440x1080 centered with 240px side pillarboxes
    const auto vp1080 = ychjl::compute_viewport(640, 480, 1920, 1080, 1.0f);
    CHECK(vp1080.x == 240 && vp1080.y == 0 && vp1080.w == 1440 && vp1080.h == 1080);

    // 640x480 PAR 1:1 inside 3840x2160 (4K) -> exact 2880x2160 centered at x=480
    const auto vp4k = ychjl::compute_viewport(640, 480, 3840, 2160, 1.0f);
    CHECK(vp4k.x == 480 && vp4k.y == 0 && vp4k.w == 2880 && vp4k.h == 2160);

    // Native 4:3 window -> full viewport
    const auto vp43 = ychjl::compute_viewport(640, 480, 640, 480, 1.0f);
    CHECK(vp43.x == 0 && vp43.y == 0 && vp43.w == 640 && vp43.h == 480);

    // Mouse coordinate remapping
    const auto ptCenter = ychjl::remap_mouse_to_engine(960, 540, vp1080, 640, 480);
    CHECK(ptCenter.x == 320 && ptCenter.y == 240);
    const auto ptLeftClamp = ychjl::remap_mouse_to_engine(10, 540, vp1080, 640, 480);
    CHECK(ptLeftClamp.x == 0 && ptLeftClamp.y == 240);
    const auto ptRightClamp = ychjl::remap_mouse_to_engine(1900, 1079, vp1080, 640, 480);
    CHECK(ptRightClamp.x == 639 && ptRightClamp.y == 479);

    // Inverse mapping (SetCursorPos) + roundtrip check at 1080p and 4K
    for (const auto& vp : {vp1080, vp4k}) {
        for (const auto eng : {ychjl::Point2i{0, 0}, ychjl::Point2i{320, 240}, ychjl::Point2i{639, 479}}) {
            const auto winPt = ychjl::remap_engine_to_mouse(eng.x, eng.y, vp, 640, 480);
            CHECK(winPt.x >= vp.x && winPt.x < vp.x + vp.w);
            CHECK(winPt.y >= vp.y && winPt.y < vp.y + vp.h);
            const auto back = ychjl::remap_mouse_to_engine(winPt.x, winPt.y, vp, 640, 480);
            CHECK(back.x == eng.x && back.y == eng.y);
        }
    }

    // Constexpr CRC32 check vector
    const char crcVec[] = "123456789";
    CHECK(ychjl::crc32_bytes(reinterpret_cast<const uint8_t*>(crcVec), 9u) == 0xCBF43926u);
}

void test_nocd_registry_and_overlay() {
    std::string out;
    CHECK(ychjl::rewrite_nocd_path("Y:\\MultiMedia\\Mov\\1.Dat", "C:\\game", out));
    CHECK(out == "C:\\game\\MultiMedia\\Mov\\1.Dat");

    CHECK(ychjl::rewrite_nocd_path("d:/multimedia/Map/MP0101.DAT", "C:\\game\\", out));
    CHECK(out == "C:\\game\\MultiMedia\\Map\\MP0101.DAT");

    CHECK(ychjl::rewrite_nocd_path("Z:\\MultiMedia", "C:\\game", out));
    CHECK(out == "C:\\game\\MultiMedia");

    CHECK(!ychjl::rewrite_nocd_path("..\\MultiMedia\\Mov\\1.Dat", "C:\\game", out));
    CHECK(!ychjl::rewrite_nocd_path("C:\\Windows\\System32\\ddraw.dll", "C:\\game", out));

    // Virtual registry key detection
    CHECK(ychjl::is_virtual_registry_key("Software\\game\\kalpa2"));
    CHECK(ychjl::is_virtual_registry_key("SOFTWARE\\GAME\\KALPA2\\Paths"));
    CHECK(!ychjl::is_virtual_registry_key("Software\\Microsoft\\DirectDraw"));

    // Big5 -> UTF-16 conversion ("幽城幻劍錄" = AB D5 AB B0 A4 DB BC 43 BF FD)
    const std::wstring wTitle = ychjl::big5_to_utf16("\xAB\xD5\xAB\xB0\xA4\xDB\xBC\x43\xBF\xFD");
    CHECK(wTitle.size() == 5u);
    CHECK(wTitle[0] == 0x5E7Du && wTitle[1] == 0x57CEu && wTitle[2] == 0x5E7Bu && wTitle[3] == 0x528Du && wTitle[4] == 0x9304u);

    // Transparent en/ overlay resolution
    auto mockExists = [](const char* p) -> bool {
        return std::string(p) == "C:\\game\\en\\MultiMedia\\Sys\\Namelist.lis" ||
               std::string(p) == "C:\\game\\en\\MultiMedia\\public\\Ail2.ENC";
    };
    std::string resolved;
    CHECK(ychjl::resolve_ychjl_overlay_path("..\\MultiMedia\\Sys\\Namelist.lis", "C:\\game\\exe", "C:\\game", "en", false, resolved, mockExists));
    CHECK(resolved == "C:\\game\\en\\MultiMedia\\Sys\\Namelist.lis");

    CHECK(ychjl::resolve_ychjl_overlay_path("C:\\game\\MultiMedia\\public\\Ail2.ENC", "C:\\game\\exe", "C:\\game", "en", false, resolved, mockExists));
    CHECK(resolved == "C:\\game\\en\\MultiMedia\\public\\Ail2.ENC");

    // Never redirect on write operations, zh mode, or saves
    CHECK(!ychjl::resolve_ychjl_overlay_path("..\\MultiMedia\\Sys\\Namelist.lis", "C:\\game\\exe", "C:\\game", "en", true, resolved, mockExists));
    CHECK(!ychjl::resolve_ychjl_overlay_path("..\\MultiMedia\\Sys\\Namelist.lis", "C:\\game\\exe", "C:\\game", "zh", false, resolved, mockExists));
    CHECK(!ychjl::resolve_ychjl_overlay_path("save01.sav", "C:\\game\\exe", "C:\\game", "en", false, resolved, mockExists));
}

void test_config_and_vwf() {
    const std::string ini =
        "[display]\nwindow_width=2560\nwindow_height=1440\npixel_format=rgb555\ncrt_mode=slot_mask\n"
        "[l10n]\nlanguage=en\nvwf=1\n"
        "[qa]\nheadless=1\nqa_exit_after_dumps=5\n";
    const auto cfg = ychjl::parse_config_text(ini);
    CHECK(cfg.windowWidth == 2560 && cfg.windowHeight == 1440);
    CHECK(cfg.pixelFormat == ychjl::SurfacePixelFormat::Rgb555);
    CHECK(cfg.crtMode == ychjl::CrtMode::LottesAperture);
    CHECK(ychjl::parse_config_text("").crtMode == ychjl::CrtMode::Lottes);
    CHECK(ychjl::parse_config_text("crt_mode=none\n").crtMode == ychjl::CrtMode::Off);
    CHECK(ychjl::parse_config_text("crt_mode=0\n").crtMode == ychjl::CrtMode::Off);
    CHECK(ychjl::parse_config_text("crt_mode=lottes\n").crtMode == ychjl::CrtMode::Lottes);
    CHECK(ychjl::parse_config_text("crt_mode=lottes_shadow\n").crtMode == ychjl::CrtMode::Lottes);
    CHECK(ychjl::parse_config_text("crt_mode=aperture_grille\n").crtMode == ychjl::CrtMode::Lottes);
    CHECK(ychjl::parse_config_text("crt_mode=1\n").crtMode == ychjl::CrtMode::Lottes);
    CHECK(ychjl::parse_config_text("crt_mode=lottes_aperture\n").crtMode == ychjl::CrtMode::LottesAperture);
    CHECK(ychjl::parse_config_text("crt_mode=slot_mask\n").crtMode == ychjl::CrtMode::LottesAperture);
    CHECK(ychjl::parse_config_text("crt_mode=2\n").crtMode == ychjl::CrtMode::LottesAperture);
    CHECK(std::string(ychjl::crt_mode_name(ychjl::CrtMode::Off)) == "off");
    CHECK(std::string(ychjl::crt_mode_name(ychjl::CrtMode::Lottes)) == "lottes");
    CHECK(std::string(ychjl::crt_mode_name(ychjl::CrtMode::LottesAperture)) == "lottes_aperture");
    CHECK(cfg.language == "en" && cfg.vwf);
    CHECK(cfg.headless && cfg.qaExitAfterDumps == 5);

    const auto cliCfg = ychjl::load_runtime_config(
        L"", L"RPG.exe --headless --qa-dump \"C:\\tmp\\qa\" --crt=off --pixel-format=rgb565 --qa-exit-after-dumps=3");
    CHECK(cliCfg.headless);
    CHECK(cliCfg.qaDumpDir == "C:\\tmp\\qa");
    CHECK(cliCfg.crtMode == ychjl::CrtMode::Off);
    CHECK(cliCfg.pixelFormat == ychjl::SurfacePixelFormat::Rgb565);
    CHECK(cliCfg.qaExitAfterDumps == 3);

    // VWF table checks (Font24.Fnt locked metrics)
    ychjl::set_active_vwf_enabled(true);
    const uint8_t* tbl = ychjl::active_vwf_width_table();
    CHECK(tbl[' '] == 6u);
    CHECK(tbl['i'] == 8u);
    CHECK(tbl['l'] == 8u);
    CHECK(tbl['M'] == 13u);
    CHECK(tbl['W'] == 13u);
    CHECK(ychjl::measure_ychjl_string_px("Hi!") == 13u + 8u + 8u);

    ychjl::set_active_vwf_enabled(false);
    CHECK(ychjl::measure_ychjl_string_px("Hi!") == 36u);
    ychjl::set_active_vwf_enabled(true);

    // EXE strings JSON parser test
    const std::string sampleJson = R"JSON({
      "exe": "RPG.exe",
      "overrides": [
        {
          "entry_id": "exe_win_title",
          "va_hex": "0x00468118",
          "text_xrefs_hex": ["0x0040183F"],
          "data_ptr_slots_hex": [],
          "target": "Tiandi Jie Prequel: Youcheng Huanjian Lu"
        }
      ]
    })JSON";
    std::vector<ychjl::ExeStringOverride> overrides;
    std::string err;
    CHECK(ychjl::parse_exe_strings_json(sampleJson, overrides, &err));
    CHECK(overrides.size() == 1u);
    CHECK(overrides[0].va == 0x00468118u);
    CHECK(overrides[0].textXrefs.size() == 1u && overrides[0].textXrefs[0] == 0x0040183Fu);

    // Optional on-disk RPG.exe VWF byte verification (when worktree binary is available locally)
    const char* exeCandidates[] = {
        "work\\ychjl\\game\\exe\\RPG.exe",
        "C:\\src\\Tiandi Jie Project-ychjl\\work\\ychjl\\game\\exe\\RPG.exe",
    };
    for (const char* cand : exeCandidates) {
        std::ifstream exeIfs(cand, std::ios::binary);
        if (!exeIfs) continue;
        std::vector<uint8_t> exeBytes((std::istreambuf_iterator<char>(exeIfs)), std::istreambuf_iterator<char>());
        CHECK(ychjl::crc32_bytes(exeBytes.data(), exeBytes.size()) == ychjl::kYchjlRpgExeCrc32);
        std::string vwfErr;
        CHECK(ychjl::verify_ychjl_vwf_sites(exeBytes.data(), exeBytes.size(), true, &vwfErr));
        break;
    }

    // Optional real ychjl_exe_strings.json verification (20 entries)
    const char* jsonCandidates[] = {
        "work\\ychjl\\game\\en\\ychjl_exe_strings.json",
        "C:\\src\\Tiandi Jie Project-ychjl\\work\\ychjl\\game\\en\\ychjl_exe_strings.json",
    };
    for (const char* cand : jsonCandidates) {
        std::ifstream jifs(cand, std::ios::binary);
        if (!jifs) continue;
        std::string jtxt((std::istreambuf_iterator<char>(jifs)), std::istreambuf_iterator<char>());
        std::vector<ychjl::ExeStringOverride> realOv;
        std::string jerr;
        CHECK(ychjl::parse_exe_strings_json(jtxt, realOv, &jerr));
        CHECK(realOv.size() == 20u);
        break;
    }
}

void test_ddraw4_com_proxy() {
    int presentedCount = 0;
    int lastW = 0, lastH = 0;
    uint8_t firstPixelR = 0, firstPixelG = 0, firstPixelB = 0;

    ychjl::DirectDrawCallbacks cb;
    cb.pixelFormat = ychjl::SurfacePixelFormat::Rgb565;
    cb.onPresentFrame = [&](const uint8_t* bgra8, const uint8_t* /*raw16*/, int /*raw16Pitch*/, int w, int h) {
        ++presentedCount;
        lastW = w;
        lastH = h;
        firstPixelB = bgra8[0];
        firstPixelG = bgra8[1];
        firstPixelR = bgra8[2];
    };

    void* rawDD = nullptr;
    CHECK(SUCCEEDED(ychjl::create_ddraw_proxy(cb, &rawDD)) && rawDD != nullptr);
    auto* dd1 = static_cast<IDirectDraw*>(rawDD);

    static constexpr GUID kIID_DD4 =
        {0x9C59509Au, 0x39BDu, 0x11D1u, {0x8Cu, 0x4Au, 0x00u, 0xC0u, 0x4Fu, 0xD9u, 0x30u, 0xC5u}};
    IDirectDraw4* dd4 = nullptr;
    CHECK(SUCCEEDED(dd1->QueryInterface(kIID_DD4, reinterpret_cast<void**>(&dd4))) && dd4 != nullptr);
    dd1->Release();

    CHECK(SUCCEEDED(dd4->SetCooperativeLevel(nullptr, DDSCL_NORMAL)));
    CHECK(SUCCEEDED(dd4->SetDisplayMode(640, 480, 16, 0, 0)));

    DDSURFACEDESC2 ddsd{};
    ddsd.dwSize = sizeof(DDSURFACEDESC2);
    ddsd.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
    ddsd.dwBackBufferCount = 1;
    ddsd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX;

    LPDIRECTDRAWSURFACE4 primary = nullptr;
    CHECK(SUCCEEDED(dd4->CreateSurface(&ddsd, &primary, nullptr)) && primary != nullptr);

    DDSCAPS2 backCaps{};
    backCaps.dwCaps = DDSCAPS_BACKBUFFER;
    LPDIRECTDRAWSURFACE4 backBuf = nullptr;
    CHECK(SUCCEEDED(primary->GetAttachedSurface(&backCaps, &backBuf)) && backBuf != nullptr);

    // Verify GetPixelFormat and GetSurfaceDesc report consistent RGB565 0x07E0 mask
    DDPIXELFORMAT pf{};
    pf.dwSize = sizeof(pf);
    CHECK(SUCCEEDED(primary->GetPixelFormat(&pf)));
    CHECK(pf.dwRGBBitCount == 16 && pf.dwRBitMask == 0xF800u && pf.dwGBitMask == 0x07E0u && pf.dwBBitMask == 0x001Fu);

    DDSURFACEDESC2 desc{};
    desc.dwSize = sizeof(desc);
    CHECK(SUCCEEDED(backBuf->GetSurfaceDesc(&desc)));
    CHECK(desc.dwWidth == 640 && desc.dwHeight == 480 && desc.lPitch == 1280);
    CHECK(desc.ddpfPixelFormat.dwGBitMask == 0x07E0u);

    // Lock backbuffer, capture lpSurface, fill with RGB565 green (0x07E0), Unlock, then Flip -> must present green
    // AND keep lpSurface heap pointers invariant across Flip()!
    DDSURFACEDESC2 lockDesc{};
    lockDesc.dwSize = sizeof(lockDesc);
    CHECK(SUCCEEDED(backBuf->Lock(nullptr, &lockDesc, 0, nullptr)));
    CHECK(lockDesc.lpSurface != nullptr && lockDesc.lPitch == 1280);
    void* const backPtrBeforeFlip = lockDesc.lpSurface;
    auto* px = static_cast<uint16_t*>(lockDesc.lpSurface);
    for (int i = 0; i < 640 * 480; ++i) px[i] = 0x07E0u;
    CHECK(SUCCEEDED(backBuf->Unlock(nullptr)));
    CHECK(presentedCount == 0); // Backbuffer unlock should not present until Flip/Blt

    CHECK(SUCCEEDED(primary->Flip(nullptr, DDFLIP_WAIT)));
    CHECK(presentedCount == 1 && lastW == 640 && lastH == 480);
    CHECK(firstPixelR == 0 && firstPixelG == 255 && firstPixelB == 0);
    CHECK(SUCCEEDED(backBuf->Lock(nullptr, &lockDesc, 0, nullptr)));
    CHECK(lockDesc.lpSurface == backPtrBeforeFlip);
    CHECK(SUCCEEDED(backBuf->Unlock(nullptr)));

    // BltFast with source color key test
    DDSURFACEDESC2 offDesc{};
    offDesc.dwSize = sizeof(offDesc);
    offDesc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    offDesc.dwWidth = 8;
    offDesc.dwHeight = 8;
    offDesc.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN;
    LPDIRECTDRAWSURFACE4 sprite = nullptr;
    CHECK(SUCCEEDED(dd4->CreateSurface(&offDesc, &sprite, nullptr)) && sprite != nullptr);
    DDCOLORKEY ck{0x0000u, 0x0000u};
    CHECK(SUCCEEDED(sprite->SetColorKey(DDCKEY_SRCBLT, &ck)));
    CHECK(SUCCEEDED(sprite->Lock(nullptr, &lockDesc, 0, nullptr)));
    auto* spx = static_cast<uint16_t*>(lockDesc.lpSurface);
    spx[0] = 0x0000u; // transparent key
    spx[1] = 0xF800u; // opaque red
    CHECK(SUCCEEDED(sprite->Unlock(nullptr)));

    RECT srcRc{0, 0, 2, 1};
    CHECK(SUCCEEDED(primary->BltFast(0, 0, sprite, &srcRc, DDBLTFAST_SRCCOLORKEY)));
    CHECK(presentedCount == 2);
    CHECK(firstPixelG == 255 && firstPixelR == 0); // pixel 0 stayed green due to source color key!

    // Clipping test: BltFast and Primary->Blt partially off right/left edge must clip, NEVER stretch full-screen!
    CHECK(SUCCEEDED(sprite->Lock(nullptr, &lockDesc, 0, nullptr)));
    spx = static_cast<uint16_t*>(lockDesc.lpSurface);
    for (int i = 0; i < 8; ++i) spx[i] = static_cast<uint16_t>(i < 4 ? 0x001Fu : 0xF800u); // 0..3 blue, 4..7 red
    CHECK(SUCCEEDED(sprite->Unlock(nullptr)));

    // Blit 8x1 sprite to Primary at x=636, y=0 (clips off right edge: only pixels 0..3 = blue fit at x=636..639; pixel 0 must stay green)
    RECT spriteRow{0, 0, 8, 1};
    CHECK(SUCCEEDED(primary->BltFast(636, 0, sprite, &spriteRow, 0)));
    CHECK(firstPixelG == 255 && firstPixelR == 0 && firstPixelB == 0);
    CHECK(SUCCEEDED(primary->Lock(nullptr, &lockDesc, 0, nullptr)));
    auto* ppx = static_cast<uint16_t*>(lockDesc.lpSurface);
    CHECK(ppx[0] == 0x07E0u);   // untouched green (not overwritten by full-screen stretch!)
    CHECK(ppx[635] == 0x07E0u); // untouched green
    CHECK(ppx[636] == 0x001Fu && ppx[639] == 0x001Fu); // clipped blue pixels 0..3
    CHECK(SUCCEEDED(primary->Unlock(nullptr)));

    // Primary->Blt clipped off left edge: dst {-4, 1, 4, 2} must copy sprite pixels 4..7 (red) to x=0..3, row 1
    RECT leftClipDst{-4, 1, 4, 2};
    CHECK(SUCCEEDED(primary->Blt(&leftClipDst, sprite, &spriteRow, 0, nullptr)));
    CHECK(SUCCEEDED(primary->Lock(nullptr, &lockDesc, 0, nullptr)));
    ppx = static_cast<uint16_t*>(lockDesc.lpSurface);
    auto* row1 = reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(lockDesc.lpSurface) + lockDesc.lPitch);
    CHECK(ppx[0] == 0x07E0u); // row 0 untouched
    CHECK(row1[0] == 0xF800u && row1[3] == 0xF800u); // sprite pixels 4..7 = red
    CHECK(row1[4] == 0x07E0u); // untouched green
    CHECK(SUCCEEDED(primary->Unlock(nullptr)));

    // GetDC / ReleaseDC test
    const int beforeDcPresents = presentedCount;
    HDC hdc = nullptr;
    CHECK(SUCCEEDED(primary->GetDC(&hdc)) && hdc != nullptr);
    SetPixel(hdc, 0, 0, RGB(255, 0, 0));
    CHECK(SUCCEEDED(primary->ReleaseDC(hdc)));
    CHECK(presentedCount == beforeDcPresents + 1);
    CHECK(firstPixelR >= 248 && firstPixelG == 0 && firstPixelB == 0);

    // Clipper, Palette, IsLost, Restore
    LPDIRECTDRAWCLIPPER clipper = nullptr;
    CHECK(SUCCEEDED(dd4->CreateClipper(0, &clipper, nullptr)) && clipper != nullptr);
    CHECK(SUCCEEDED(primary->SetClipper(clipper)));
    CHECK(SUCCEEDED(primary->IsLost()));
    CHECK(SUCCEEDED(primary->Restore()));

    clipper->Release();
    sprite->Release();
    backBuf->Release();
    primary->Release();
    dd4->Release();
}

void test_d3d11_offscreen_and_rqabuf() {
    ychjl::RuntimeConfig cfg;
    cfg.windowWidth = 640;
    cfg.windowHeight = 360;
    cfg.crtMode = ychjl::CrtMode::Off;

    ychjl::D3D11Presenter presenter;
    CHECK(presenter.init_offscreen(640, 360, cfg));

    std::vector<uint8_t> srcBgra(640u * 480u * 4u, 0u);
    for (size_t i = 0; i < 640u * 480u; ++i) {
        srcBgra[i * 4 + 0] = 32u;  // B
        srcBgra[i * 4 + 1] = 180u; // G
        srcBgra[i * 4 + 2] = 240u; // R
        srcBgra[i * 4 + 3] = 255u; // A
    }

    std::vector<uint8_t> outBgra;
    CHECK(presenter.render_offscreen_bgra8(srcBgra.data(), 640, 480, ychjl::CrtMode::Off, outBgra));
    CHECK(outBgra.size() == 640u * 360u * 4u);

    // Verify pillarbox border at x=0 is black, center at x=320 is lit (640x480 PAR 1:1 in 640x360 -> 480x360, x=80..560)
    const size_t leftIdx = (180u * 640u + 10u) * 4u;
    const size_t midIdx = (180u * 640u + 320u) * 4u;
    CHECK(outBgra[leftIdx + 0] == 0 && outBgra[leftIdx + 1] == 0 && outBgra[leftIdx + 2] == 0);
    CHECK(outBgra[midIdx + 2] >= 230 && outBgra[midIdx + 1] >= 170);

    // Verify RQABUF01 binary file header + payload length + PNG export
    const auto tmpDir = std::filesystem::temp_directory_path() / "ychjl_unit_test_qa";
    std::error_code ec;
    std::filesystem::create_directories(tmpDir, ec);
    const std::string rqaPath = (tmpDir / "test_final.rqabuf").string();
    const std::string pngPath = (tmpDir / "test_final.png").string();
    const std::string manPath = (tmpDir / "manifest.json").string();

    CHECK(ychjl::write_rqabuf(
        rqaPath, 640u, 360u, 640u * 4u,
        ychjl::RqaPixelFormat::Bgra8Unorm, ychjl::RqaSemantic::Final,
        0u, 0.75f, ychjl::kRqaFlagTopLeftOrigin | ychjl::kRqaFlagSrgb,
        outBgra.data(), outBgra.size()));
    CHECK(ychjl::write_bgra8_png(pngPath, 640, 360, outBgra.data()));
    CHECK(ychjl::write_qa_manifest_json(manPath, "unit_test", "RPG.exe", {{0, "test_final.rqabuf", ""}}));

    std::ifstream rqaIfs(rqaPath, std::ios::binary);
    std::vector<uint8_t> rqaBytes((std::istreambuf_iterator<char>(rqaIfs)), std::istreambuf_iterator<char>());
    CHECK(rqaBytes.size() == 64u + outBgra.size());
    CHECK(std::memcmp(rqaBytes.data(), "RQABUF01", 8u) == 0);
    uint32_t hdrW = 0, hdrH = 0;
    uint16_t hdrFmt = 0, hdrSem = 0;
    uint64_t hdrPayload = 0;
    std::memcpy(&hdrW, rqaBytes.data() + 8, 4);
    std::memcpy(&hdrH, rqaBytes.data() + 12, 4);
    std::memcpy(&hdrFmt, rqaBytes.data() + 20, 2);
    std::memcpy(&hdrSem, rqaBytes.data() + 22, 2);
    std::memcpy(&hdrPayload, rqaBytes.data() + 48, 8);
    CHECK(hdrW == 640u && hdrH == 360u && hdrFmt == 2u && hdrSem == 7u && hdrPayload == outBgra.size());
    CHECK(!std::filesystem::exists(tmpDir / "manifest.json.tmp"));

    // Verify burst submission under headless --qa-dump never skips indices or hangs qa_exit_after_dumps
    const auto burstDir = tmpDir / "burst";
    ychjl::RuntimeConfig burstCfg;
    burstCfg.windowWidth = 640;
    burstCfg.windowHeight = 360;
    burstCfg.headless = true;
    burstCfg.crtMode = ychjl::CrtMode::Off;
    burstCfg.qaDumpDir = burstDir.string();
    burstCfg.qaDumpEveryN = 1;
    burstCfg.qaDumpMaxFrames = 3;
    burstCfg.qaExitAfterDumps = 3;

    std::atomic<bool> exitFired{false};
    ychjl::D3D11Presenter burstPresenter;
    CHECK(burstPresenter.init_window(nullptr, burstCfg, [&]() { exitFired.store(true, std::memory_order_release); }));
    // Submit 3 frames back-to-back faster than PNG/RQABUF disk I/O
    burstPresenter.submit_frame_bgra8(srcBgra.data(), 640, 480);
    burstPresenter.submit_frame_bgra8(srcBgra.data(), 640, 480);
    burstPresenter.submit_frame_bgra8(srcBgra.data(), 640, 480);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!exitFired.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    burstPresenter.shutdown();
    CHECK(exitFired.load(std::memory_order_acquire));
    CHECK(burstPresenter.dumped_frame_count() == 3);
    CHECK(std::filesystem::exists(burstDir / "frame_00000.png"));
    CHECK(std::filesystem::exists(burstDir / "frame_00001.png"));
    CHECK(std::filesystem::exists(burstDir / "frame_00002.png"));
    CHECK(std::filesystem::exists(burstDir / "manifest.json"));
    CHECK(!std::filesystem::exists(burstDir / "manifest.json.tmp"));

    // VFS long-path regression test (exact Release/2 path > 100B that overflowed 0x00449F50 / 0x00449980).
    const char* rel2TitlePath =
        "C:\\src\\Tiandi Jie Project\\Release\\2 - Tiandi Jie Prequel - Youcheng Huanjian Lu (2001)\\MultiMedia\\Menus\\MEN9300.SF2";
    const std::string lowerDir = ychjl::extract_lower_dir_for_vfs(rel2TitlePath);
    CHECK(lowerDir == "\\src\\tiandi jie project\\release\\2 - tiandi jie prequel - youcheng huanjian lu (2001)\\multimedia\\menus\\");
    CHECK(lowerDir.find("menus") != std::string::npos);
    CHECK(ychjl::extract_basename_for_vfs(rel2TitlePath) == "MEN9300.SF2");
    CHECK(ychjl::extract_lower_dir_for_vfs("..\\MultiMedia\\Menus\\MEN9300.SF2") == "..\\multimedia\\menus\\");
    CHECK(ychjl::extract_basename_for_vfs("MEN9300.SF2") == "MEN9300.SF2");
    CHECK(ychjl::extract_lower_dir_for_vfs("C:MEN9300.SF2").empty());
    CHECK(ychjl::extract_basename_for_vfs("C:MEN9300.SF2") == "MEN9300.SF2");

    // Verify CRT-Lottes offscreen shader modes (1x Shadow/Aperture, 0.05f no-overshoot, and 4x HD crispness).
    {
        std::vector<uint8_t> grayBgra(640u * 480u * 4u, 0u);
        for (size_t i = 0; i < 640u * 480u; ++i) {
            grayBgra[i * 4 + 0] = 180u;
            grayBgra[i * 4 + 1] = 180u;
            grayBgra[i * 4 + 2] = 180u;
            grayBgra[i * 4 + 3] = 255u;
        }
        ychjl::RuntimeConfig crtCfg;
        crtCfg.windowWidth = 640;
        crtCfg.windowHeight = 480;
        crtCfg.scanlineStrength = 0.35f;
        crtCfg.maskStrength = 0.25f;
        crtCfg.bloomStrength = 0.08f;
        ychjl::D3D11Presenter crtPres;
        CHECK(crtPres.init_offscreen(640, 480, crtCfg));
        std::vector<uint8_t> offOut, shadowOut, apertureOut;
        CHECK(crtPres.render_offscreen_bgra8(grayBgra.data(), 640, 480, ychjl::CrtMode::Off, offOut));
        CHECK(crtPres.render_offscreen_bgra8(grayBgra.data(), 640, 480, ychjl::CrtMode::Lottes, shadowOut));
        CHECK(crtPres.render_offscreen_bgra8(grayBgra.data(), 640, 480, ychjl::CrtMode::LottesAperture, apertureOut));
        CHECK(shadowOut != offOut && apertureOut != offOut && shadowOut != apertureOut);
        crtPres.shutdown();

        // Low scanline_strength=0.05f with mask=0/bloom=0 must NOT overshoot above input brightness (180).
        crtCfg.scanlineStrength = 0.05f;
        crtCfg.maskStrength = 0.0f;
        crtCfg.bloomStrength = 0.0f;
        CHECK(crtPres.init_offscreen(640, 480, crtCfg));
        std::vector<uint8_t> lowScanOut;
        CHECK(crtPres.render_offscreen_bgra8(grayBgra.data(), 640, 480, ychjl::CrtMode::Lottes, lowScanOut));
        uint8_t maxChan = 0u;
        for (size_t i = 0; i < lowScanOut.size(); i += 4u) {
            maxChan = std::max(maxChan, std::max(lowScanOut[i], std::max(lowScanOut[i + 1], lowScanOut[i + 2])));
        }
        CHECK(maxChan <= 181u);
        crtPres.shutdown();
    }

    std::filesystem::remove_all(tmpDir, ec);
}

void test_widescreen_patch_and_geometry() {
    // Verify config parsing for widescreen & fmv_subtitles
    const auto cfg = ychjl::parse_config_text("[l10n]\nwidescreen=0\nfmv_subtitles=0\n");
    CHECK(!cfg.widescreen);
    CHECK(!cfg.fmvSubtitles);
    const auto cfgCli = ychjl::load_runtime_config(L"nonexistent.ini", L"RPG.exe --widescreen=1 --fmv-subtitles=1");
    CHECK(cfgCli.widescreen);
    CHECK(cfgCli.fmvSubtitles);

    // Verify camera X clamp on wide maps (>= 856) and narrow maps (< 856)
    CHECK(ychjl::clamp_ychjl_camera_x(-50, 0, 1920, 856) == 0);
    CHECK(ychjl::clamp_ychjl_camera_x(500, 0, 1920, 856) == 500);
    CHECK(ychjl::clamp_ychjl_camera_x(1500, 0, 1920, 856) == 1064);
    // Narrow 640px map must clamp to mapMinX (0), never underflow to -216!
    CHECK(ychjl::clamp_ychjl_camera_x(0, 0, 640, 856) == 0);
    CHECK(ychjl::clamp_ychjl_camera_x(100, 0, 640, 856) == 0);
    CHECK(ychjl::clamp_ychjl_camera_x(-20, 32, 640, 856) == 32);

    // Verify scene geometry transitions (16:9 wide map vs mid map vs 4:3 pillarbox FMV/menu/narrow map)
    const auto gWide = ychjl::compute_scene_geometry(true, 856, 480, false, false, true, 1920);
    CHECK(gWide.mode == ychjl::ActiveSceneMode::Widescreen_856 && gWide.cropW == 856 && gWide.cropH == 480);
    const auto gMid = ychjl::compute_scene_geometry(true, 856, 480, false, false, true, 768);
    CHECK(gMid.mode == ychjl::ActiveSceneMode::NarrowMap && gMid.cropW == 768 && gMid.cropH == 480);
    const auto gNarrow = ychjl::compute_scene_geometry(true, 856, 480, false, false, true, 640);
    CHECK(gNarrow.mode == ychjl::ActiveSceneMode::Fixed43_640 && gNarrow.cropW == 640 && gNarrow.cropH == 480);
    const auto gFmv = ychjl::compute_scene_geometry(true, 856, 480, true, false, true, 1920);
    CHECK(gFmv.mode == ychjl::ActiveSceneMode::Fixed43_640 && gFmv.cropW == 640 && gFmv.cropH == 480);
    const auto gMenu = ychjl::compute_scene_geometry(true, 856, 480, false, true, true, 1920);
    CHECK(gMenu.mode == ychjl::ActiveSceneMode::Fixed43_640 && gMenu.cropW == 640 && gMenu.cropH == 480);

    // Verify 16:9 viewport PAR 1:1 (856x480 -> ~1920x1080, never stretched vertically)
    const auto vpWide = ychjl::compute_viewport(856, 480, 1920, 1080, 1.0f);
    CHECK(vpWide.w == 1920 && vpWide.h <= 1080 && vpWide.h >= 1074);
    // Verify mouse remapping in 856x480 widescreen (x=1800 -> ~802, never clamped to 600)
    const auto ptWide = ychjl::remap_mouse_to_engine(1800, 540, vpWide, 856, 480);
    CHECK(ptWide.x >= 800 && ptWide.x <= 804 && ptWide.y >= 238 && ptWide.y <= 242);
    // Verify 4:3 pillarbox viewport PAR 1:1 (640x480 -> exact 1440x1080 centered at x=240)
    const auto vp43 = ychjl::compute_viewport(640, 480, 1920, 1080, 1.0f);
    CHECK(vp43.x == 240 && vp43.y == 0 && vp43.w == 1440 && vp43.h == 1080);

    // Verify patch site count & real on-disk RPG.exe byte-for-byte validation (when present in workspace)
    size_t siteCount = 0;
    const auto* sites = ychjl::ychjl_widescreen_patch_sites(&siteCount);
    CHECK(sites != nullptr && siteCount == 25u);

    const std::filesystem::path candidates[] = {
        L"C:\\src\\Tiandi Jie Project-ychjl\\work\\ychjl\\game\\exe\\RPG.exe",
        L"C:\\src\\Tiandi Jie Project\\work\\ychjl\\game\\exe\\RPG.exe",
    };
    bool verifiedOnDiskExe = false;
    for (const auto& exePath : candidates) {
        if (std::filesystem::exists(exePath)) {
            std::ifstream ifs(exePath, std::ios::binary);
            std::vector<uint8_t> exeBytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            std::string reason;
            CHECK(ychjl::verify_ychjl_widescreen_patches(exeBytes.data(), exeBytes.size(), true, &reason));
            verifiedOnDiskExe = true;
            break;
        }
    }
    if (!verifiedOnDiskExe) {
        std::fprintf(stderr, "NOTE: SKIPPED on-disk RPG.exe widescreen opcode check (binary not present)\n");
    }
}

void test_fmv_subtitles_and_overlay() {
    const std::string sampleJson = R"JSON({
        "version": 1,
        "fps": 30,
        "movies": {
            "3.Dat": [
                {"start_frame": 1, "end_frame": 120, "zh": "我為何來到這裡？", "en": "...Why have I come to this place?", "mask_bottom_bar": false}
            ],
            "7.Dat": [
                {"start_frame": 100, "end_frame": 250, "zh": "冰璃……", "en": "Bingli...", "mask_bottom_bar": true}
            ]
        }
    })JSON";

    ychjl::FmvSubtitleCatalog cat;
    std::string err;
    CHECK(ychjl::parse_fmv_subtitles_json(sampleJson, cat, &err));
    CHECK(cat.movies.size() == 2u);

    std::string text;
    bool mask = false;
    CHECK(ychjl::lookup_fmv_subtitle(cat, "..\\MultiMedia\\Mov\\3.DAT", 60, text, mask));
    CHECK(text == "...Why have I come to this place?" && !mask);
    CHECK(!ychjl::lookup_fmv_subtitle(cat, "3.Dat", 121, text, mask));
    CHECK(ychjl::lookup_fmv_subtitle(cat, "Y:\\MultiMedia\\Mov\\7.dat", 150, text, mask));
    CHECK(text == "Bingli..." && mask);

    // Verify malformed cue / invalid dimension regression guards
    ychjl::FmvSubtitleCatalog badCat;
    std::string badErr;
    CHECK(!ychjl::parse_fmv_subtitles_json(R"({"movies":{"1.Dat":[{"start_frame":0,"end_frame":10,"en":"x"}]}})", badCat, &badErr));
    CHECK(!badErr.empty());
    std::vector<uint8_t> badRgba;
    CHECK(!ychjl::rasterize_subtitle_rgba8("Hi", false, -16, 120, badRgba) && badRgba.empty());
    CHECK(!ychjl::rasterize_subtitle_rgba8("Hi", false, 0, 0, badRgba) && badRgba.empty());

    // Verify GDI subtitle rasterizer produces visible ivory text + opaque dark mask when requested
    std::vector<uint8_t> subRgba;
    CHECK(ychjl::rasterize_subtitle_rgba8("Bingli...", true, 640, 120, subRgba));
    CHECK(subRgba.size() == 640u * 120u * 4u);
    CHECK(subRgba[3] == 255u); // mask_bottom_bar fills full rect opaque

    int brightPixels = 0;
    for (size_t i = 0; i < subRgba.size(); i += 4u) {
        if (subRgba[i] > 200u && subRgba[i + 1u] > 200u && subRgba[i + 2u] > 180u) {
            ++brightPixels;
        }
    }
    CHECK(brightPixels > 80);

    // Verify windowed-mode 856x480 Primary->Blt 1:1 copy preserves un-squashed pixels across full 856px width
    {
        int wsPresents = 0;
        int wsLastW = 0, wsLastH = 0;
        uint8_t wsPix639R = 0, wsPix640R = 0;
        ychjl::DirectDrawCallbacks wsCb;
        wsCb.pixelFormat = ychjl::SurfacePixelFormat::Rgb565;
        wsCb.onPresentFrame = [&](const uint8_t* bgra8, const uint8_t* /*raw16*/, int /*raw16Pitch*/, int w, int h) {
            ++wsPresents;
            wsLastW = w;
            wsLastH = h;
            wsPix639R = bgra8[639 * 4 + 2];
            wsPix640R = bgra8[640 * 4 + 2];
        };
        void* wsRawDD = nullptr;
        CHECK(SUCCEEDED(ychjl::create_ddraw_proxy(wsCb, &wsRawDD)) && wsRawDD != nullptr);
        auto* wsDd1 = static_cast<IDirectDraw*>(wsRawDD);
        static constexpr GUID kIID_DD4_WS =
            {0x9C59509Au, 0x39BDu, 0x11D1u, {0x8Cu, 0x4Au, 0x00u, 0xC0u, 0x4Fu, 0xD9u, 0x30u, 0xC5u}};
        IDirectDraw4* wsDd4 = nullptr;
        CHECK(SUCCEEDED(wsDd1->QueryInterface(kIID_DD4_WS, reinterpret_cast<void**>(&wsDd4))) && wsDd4 != nullptr);
        wsDd1->Release();
        CHECK(SUCCEEDED(wsDd4->SetCooperativeLevel(nullptr, DDSCL_NORMAL)));
        CHECK(SUCCEEDED(wsDd4->SetDisplayMode(ychjl::kWidescreenWidth, ychjl::kWidescreenHeight, 16, 0, 0)));

        DDSURFACEDESC2 wsDesc{};
        wsDesc.dwSize = sizeof(DDSURFACEDESC2);
        wsDesc.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
        wsDesc.dwBackBufferCount = 1;
        wsDesc.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX;
        LPDIRECTDRAWSURFACE4 wsPri = nullptr;
        CHECK(SUCCEEDED(wsDd4->CreateSurface(&wsDesc, &wsPri, nullptr)) && wsPri != nullptr);
        DDSCAPS2 wsBc{};
        wsBc.dwCaps = DDSCAPS_BACKBUFFER;
        LPDIRECTDRAWSURFACE4 wsBack = nullptr;
        CHECK(SUCCEEDED(wsPri->GetAttachedSurface(&wsBc, &wsBack)) && wsBack != nullptr);

        DDSURFACEDESC2 wsLock{};
        wsLock.dwSize = sizeof(DDSURFACEDESC2);
        CHECK(SUCCEEDED(wsBack->Lock(nullptr, &wsLock, 0, nullptr)));
        auto* row0 = static_cast<uint16_t*>(wsLock.lpSurface);
        row0[639] = 0xF800u; // red at column 639
        row0[640] = 0x0000u; // black at column 640
        CHECK(SUCCEEDED(wsBack->Unlock(nullptr)));

        RECT fullWs{0, 0, ychjl::kWidescreenWidth, ychjl::kWidescreenHeight};
        CHECK(SUCCEEDED(wsPri->Blt(&fullWs, wsBack, &fullWs, 0, nullptr)));
        CHECK(wsPresents == 1 && wsLastW == ychjl::kWidescreenWidth && wsLastH == ychjl::kWidescreenHeight);
        CHECK(wsPix639R == 255u && wsPix640R == 0u);

        wsBack->Release();
        wsPri->Release();
        wsDd4->Release();
    }

    // Verify offscreen D3D11Presenter renders subtitle overlay cleanly without crashing
    ychjl::RuntimeConfig cfg;
    cfg.crtMode = ychjl::CrtMode::Off;
    ychjl::D3D11Presenter presenter;
    CHECK(presenter.init_offscreen(640, 360, cfg));
    std::vector<uint8_t> blueFrame(640u * 480u * 4u, 0u);
    for (size_t i = 0; i < blueFrame.size(); i += 4u) {
        blueFrame[i + 0u] = 200u; // B
        blueFrame[i + 3u] = 255u;
    }
    std::vector<uint8_t> outNoSub, outWithSub;
    const std::string sub = "Bingli...";
    CHECK(presenter.render_offscreen_bgra8(blueFrame.data(), 640, 480, ychjl::CrtMode::Off, outNoSub));
    CHECK(presenter.render_offscreen_bgra8(blueFrame.data(), 640, 480, ychjl::CrtMode::Off, outWithSub, &sub, true));
    CHECK(outNoSub != outWithSub);
    // Left pillarbox remains pure black even with subtitle overlay active
    CHECK(outWithSub[0] == 0u && outWithSub[1] == 0u && outWithSub[2] == 0u);
    presenter.shutdown();
}

void test_hd2d_compositor_occlusion_and_tiling() {
    // 1. Config parsing for hd_2d / --hd-2d
    {
        const auto cfgOff = ychjl::parse_config_text("[l10n]\nhd_2d=0\n");
        CHECK(!cfgOff.hd2d);
        const auto cfgOn = ychjl::parse_config_text("[l10n]\nhd_2d=1\n");
        CHECK(cfgOn.hd2d);
        const auto cfgCli = ychjl::load_runtime_config(L"nonexistent_ychjl_test.ini", L"RPG.exe --hd-2d=0");
        CHECK(!cfgCli.hd2d);
        const auto cfgCliOn = ychjl::load_runtime_config(
            L"nonexistent_ychjl_test.ini",
            L"RPG.exe --hd-2d=1 --qa-movie=7.Dat --qa-movie-frame=45 --qa-warp-map=MP0101\\MPMP0101.SCI --qa-trigger-battle=1");
        CHECK(cfgCliOn.hd2d);
        CHECK(cfgCliOn.qaMovie == "7.Dat");
        CHECK(cfgCliOn.qaMovieFrame == 45);
        CHECK(cfgCliOn.qaWarpMap == "MP0101\\MPMP0101.SCI");
        CHECK(cfgCliOn.qaTriggerBattle == 1);

        const auto cfgCliBounds = ychjl::load_runtime_config(L"nonexistent_ychjl_test.ini", L"RPG.exe --qa-movie-frame=999999");
        CHECK(cfgCliBounds.qaMovieFrame == 100000);
        const auto cfgCliNeg = ychjl::load_runtime_config(L"nonexistent_ychjl_test.ini", L"RPG.exe --qa-movie-frame=-12");
        CHECK(cfgCliNeg.qaMovieFrame == 0);

        CHECK(ychjl::is_safe_qa_movie_basename("7.Dat"));
        CHECK(ychjl::is_safe_qa_movie_basename("10.Dat"));
        CHECK(!ychjl::is_safe_qa_movie_basename(""));
        CHECK(!ychjl::is_safe_qa_movie_basename("../1.Dat"));
        CHECK(!ychjl::is_safe_qa_movie_basename("sub\\7.Dat"));
        CHECK(!ychjl::is_safe_qa_movie_basename("sub/7.Dat"));

        CHECK(ychjl::clamp_bink_seek_frame(0, 102u) == 1u);
        CHECK(ychjl::clamp_bink_seek_frame(-5, 102u) == 1u);
        CHECK(ychjl::clamp_bink_seek_frame(45, 3600u) == 45u);
        CHECK(ychjl::clamp_bink_seek_frame(99999, 102u) == 102u);
        CHECK(ychjl::clamp_bink_seek_frame(500000, 0u) == 100000u);
    }

    // 2. Verify all 11 HD2D hook prologues against real on-disk RPG.exe (CRC32 0x96F835A0)
    {
        size_t hookCount = 0;
        const auto* sites = ychjl::ychjl_hd2d_hook_sites(&hookCount);
        CHECK(sites != nullptr && hookCount == 11u);

        const std::filesystem::path candidates[] = {
            L"C:\\src\\Tiandi Jie Project-ychjl\\work\\ychjl\\game\\exe\\RPG.exe",
            L"C:\\src\\Tiandi Jie Project\\work\\ychjl\\game\\exe\\RPG.exe",
        };
        for (const auto& exePath : candidates) {
            if (std::filesystem::exists(exePath)) {
                std::ifstream ifs(exePath, std::ios::binary);
                std::vector<uint8_t> exeBytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                std::string reason;
                CHECK(ychjl::verify_ychjl_hd2d_sites(exeBytes.data(), exeBytes.size(), true, &reason));
                break;
            }
        }
    }

    // 3. Defense-in-depth Bucket-C guard + manifest parser
    {
        CHECK(ychjl::is_forbidden_bucket_c_asset("multimedia/fight/BakDir.DAT", "BAK0001.SF2"));
        CHECK(ychjl::is_forbidden_bucket_c_asset("multimedia/fight/FlrDir.DAT", "FLR0001.SF2"));
        CHECK(ychjl::is_forbidden_bucket_c_asset("multimedia/fight/AttDir.DAT", "ATT0001.SF2"));
        CHECK(ychjl::is_forbidden_bucket_c_asset("multimedia/Map/mp0101.DAT", "NPC01.SF2"));
        CHECK(ychjl::is_forbidden_bucket_c_asset("<loose>", "multimedia/fight/x.sf2"));
        CHECK(!ychjl::is_forbidden_bucket_c_asset("multimedia/Sys/Sys.dat", "1-2.SF2"));
        CHECK(!ychjl::is_forbidden_bucket_c_asset("multimedia/MenusDir.DAT", "MEN9001.SF2"));
        CHECK(!ychjl::is_forbidden_bucket_c_asset("multimedia/Map/mp1406.DAT", "MP1406.JPG"));

        ychjl::BucketBManifest badMan;
        std::string badReason;
        const std::string poisoned = R"JSON({
            "version": 1,
            "sf2_entries": [{
                "container": "multimedia/fight/BakDir.DAT",
                "entry_path": "BAK0001.SF2",
                "bucket": "B",
                "upscale_4x": true,
                "hd_dir": "hd/bak",
                "span_size": 20000,
                "hdr_crc32": "0x12345678",
                "struct_crc32": "0x11111111",
                "tile_crc32": "0x22222222",
                "frame_count": 1
            }]
        })JSON";
        CHECK(!ychjl::parse_bucket_b_manifest_json(poisoned, badMan, &badReason));
        CHECK(!badReason.empty());

        // Fail-closed: missing upscale_4x must be rejected
        const std::string missingFlag = R"JSON({
            "version": 1,
            "jpg_entries": [{
                "container": "multimedia/Map/mp0101.DAT",
                "entry_path": "MP0101.JPG",
                "basename_lower": "mp0101.jpg",
                "bucket": "B",
                "hd_dir": "hd/jpg/mp0101",
                "width": 640,
                "height": 480
            }]
        })JSON";
        CHECK(!ychjl::parse_bucket_b_manifest_json(missingFlag, badMan, &badReason));

        ychjl::BucketBManifest goodMan;
        std::string goodReason;
        const std::string redHex =
            "c81414c81414c81414c81414c81414c81414c81414c81414"
            "c81414c81414c81414c81414c81414c81414c81414c81414";
        const std::string blueHex =
            "1428c81428c81428c81428c81428c81428c81428c81428c8"
            "1428c81428c81428c81428c81428c81428c81428c81428c8";
        const std::string validJson = R"JSON({
            "version": 1,
            "sf2_entries": [{
                "container": "multimedia/Sys/Sys.dat",
                "entry_path": "1-2.SF2",
                "bucket": "B",
                "upscale_4x": true,
                "lang": "zh",
                "hd_dir": "hd/sf2/sys/1-2",
                "span_size": 24000,
                "hdr_crc32": "0xAABBCCDD",
                "struct_crc32": "0x11223344",
                "tile_crc32": "0x55667788",
                "frame_count": 1,
                "width": 128,
                "height": 144
            }],
            "jpg_entries": [{
                "container": "multimedia/Map/mp1406.DAT",
                "entry_path": "MP1406.JPG",
                "basename_lower": "mp1406.jpg",
                "bucket": "B",
                "upscale_4x": true,
                "hd_dir": "hd/jpg/mp1406",
                "jpg_crc32": "0xCAFEBABE",
                "width": 4480,
                "height": 1968,
                "tile_w_1x": 512,
                "tile_h_1x": 512,
                "tile_cols": 9,
                "tile_rows": 4,
                "generated": true
            }, {
                "container": "multimedia/Map/mp0204.DAT",
                "entry_path": "MP0204.JPG",
                "basename_lower": "mp0204.jpg",
                "bucket": "B",
                "upscale_4x": true,
                "hd_dir": "hd/jpg/mp0204",
                "jpg_crc32": "0xD32440CF",
                "thumb_rgb": ")JSON" + redHex + R"JSON(",
                "width": 640,
                "height": 480,
                "generated": true
            }, {
                "container": "multimedia/Map/mp0209.DAT",
                "entry_path": "MP0204.JPG",
                "basename_lower": "mp0204.jpg",
                "bucket": "B",
                "upscale_4x": true,
                "hd_dir": "hd/jpg/mp0209__mp0204",
                "jpg_crc32": "0xA7857E72",
                "thumb_rgb": ")JSON" + blueHex + R"JSON(",
                "width": 640,
                "height": 480,
                "generated": true
            }]
        })JSON";
        CHECK(ychjl::parse_bucket_b_manifest_json(validJson, goodMan, &goodReason));
        CHECK(goodMan.sf2Entries.size() == 1u && goodMan.jpgEntries.size() == 3u);

        // Colliding (mp0204.jpg, 640, 480): verify disambiguation by active Map .DAT stem, parent dir, and thumb_rgb
        uint32_t resolvedId = 999u;
        CHECK(ychjl::resolve_jpg_backdrop_asset(
            goodMan, "MP0204.JPG", "mp0209", nullptr, 640, 480, ychjl::SurfacePixelFormat::Rgb565, resolvedId));
        CHECK(goodMan.jpgEntries[resolvedId].hdDir == "hd/jpg/mp0209__mp0204");

        CHECK(ychjl::resolve_jpg_backdrop_asset(
            goodMan, "mp0204\\MP0204.JPG", "", nullptr, 640, 480, ychjl::SurfacePixelFormat::Rgb565, resolvedId));
        CHECK(goodMan.jpgEntries[resolvedId].hdDir == "hd/jpg/mp0204");

        const uint16_t bluePx565 = static_cast<uint16_t>((2u << 11) | (10u << 5) | 25u); // ~R=16,G=40,B=200
        std::vector<uint16_t> blueBuf(640u * 480u, bluePx565);
        CHECK(ychjl::resolve_jpg_backdrop_asset(
            goodMan, "MP0204.JPG", "", blueBuf.data(), 640, 480, ychjl::SurfacePixelFormat::Rgb565, resolvedId));
        CHECK(goodMan.jpgEntries[resolvedId].hdDir == "hd/jpg/mp0209__mp0204");
    }

    // 4. Synthetic SF2 fingerprint invariance across RGB555 vs RPG.exe RGB565 in-place conversion + frame decode
    {
        // Minimal valid 1-frame, 1-tile (64x48) uncompressed SF2\x05 buffer
        const uint16_t tw = 64u, th = 48u;
        const uint32_t animOff = ychjl::kSf2HeaderSize;
        const uint32_t animSz = 0u;
        const uint32_t frmOff = animOff;
        const uint32_t frmSz = 4u + 24u + 2u; // 1 offset + 24B frame header + 1 int16 tile idx
        const uint32_t tileOff = frmOff + frmSz;

        // Build one 64x48 tile: top 24 rows solid RGB555 bright gold (R=30,G=24,B=6), bottom 24 rows transparent skip
        const uint16_t gold555 = static_cast<uint16_t>((30u << 10) | (24u << 5) | 6u);
        std::vector<uint8_t> tileRle;
        for (int y = 0; y < 24; ++y) {
            tileRle.push_back(static_cast<uint8_t>(0xC0u | 63u)); // solid run 64 px
            tileRle.push_back(static_cast<uint8_t>(gold555 & 0xFFu));
            tileRle.push_back(static_cast<uint8_t>(gold555 >> 8));
        }
        for (int y = 24; y < 48; ++y) {
            tileRle.push_back(static_cast<uint8_t>(0x40u | 63u)); // transparent skip 64 px
        }
        const uint32_t tileSz = 4u + static_cast<uint32_t>(tileRle.size());
        const uint32_t totalSz = tileOff + tileSz;

        std::vector<uint8_t> sf555(totalSz, 0u);
        sf555[0] = 'S'; sf555[1] = 'F'; sf555[2] = '2'; sf555[3] = 0x05u;
        const uint16_t hdrSz = static_cast<uint16_t>(ychjl::kSf2HeaderSize);
        std::memcpy(sf555.data() + 0x05u, &hdrSz, 2u);
        std::memcpy(sf555.data() + 0x07u, &tw, 2u);
        std::memcpy(sf555.data() + 0x09u, &th, 2u);
        sf555[0x0Bu] = 0x00u;
        const uint16_t frmCnt = 1u, tileCnt = 1u;
        std::memcpy(sf555.data() + 0x16u, &animOff, 4u);
        std::memcpy(sf555.data() + 0x1Au, &animSz, 4u);
        std::memcpy(sf555.data() + 0x1Eu, &frmCnt, 2u);
        std::memcpy(sf555.data() + 0x20u, &frmOff, 4u);
        std::memcpy(sf555.data() + 0x24u, &frmSz, 4u);
        std::memcpy(sf555.data() + 0x28u, &tileCnt, 2u);
        std::memcpy(sf555.data() + 0x2Au, &tileOff, 4u);
        std::memcpy(sf555.data() + 0x2Eu, &tileSz, 4u);

        const uint32_t frmRecOff = frmOff + 4u;
        std::memcpy(sf555.data() + frmOff, &frmRecOff, 4u);
        const uint16_t one = 1u;
        const int16_t tileZero = 0;
        std::memcpy(sf555.data() + frmRecOff + 0u, &one, 2u);
        std::memcpy(sf555.data() + frmRecOff + 2u, &one, 2u);
        std::memcpy(sf555.data() + frmRecOff + 24u, &tileZero, 2u);

        const uint32_t tileDataOff = tileOff + 4u;
        std::memcpy(sf555.data() + tileOff, &tileDataOff, 4u);
        std::memcpy(sf555.data() + tileDataOff, tileRle.data(), tileRle.size());

        // Clone and apply RPG.exe's exact in-place RGB555 -> RGB565 conversion + 0x427C marker
        std::vector<uint8_t> sf565 = sf555;
        const uint32_t marker565 = 0x41u;
        std::memcpy(sf565.data() + 0x427Cu, &marker565, 4u);
        const uint16_t gold565 = static_cast<uint16_t>(((gold555 & 0x7FE0u) << 1) | (gold555 & 0x001Fu));
        for (int y = 0; y < 24; ++y) {
            const size_t pxOff = tileDataOff + static_cast<size_t>(y) * 3u + 1u;
            std::memcpy(sf565.data() + pxOff, &gold565, 2u);
        }

        ychjl::Sf2Fingerprint fp555{}, fp565{};
        CHECK(ychjl::compute_sf2_fingerprint(sf555.data(), sf555.size(), false, fp555));
        CHECK(ychjl::compute_sf2_fingerprint(sf565.data(), sf565.size(), true, fp565));
        CHECK(fp555 == fp565);

        int dw = 0, dh = 0;
        std::vector<uint16_t> rgb16;
        std::vector<uint8_t> opq, rgba;
        CHECK(ychjl::decode_sf2_frame_1x(sf565.data(), sf565.size(), 0u, true, dw, dh, rgb16, opq, rgba));
        CHECK(dw == 64 && dh == 48);
        CHECK(opq[0] == 1u && rgb16[0] == gold565);
        CHECK(opq[24u * 64u] == 0u && rgba[24u * 64u * 4u + 3u] == 0u);
    }

    // 5. Large backdrop (>16384 px at 4x: 4480x1968 -> 17920x7872 @ 4x) viewport sub-rect tiling
    {
        const int mapW = 4480, mapH = 1968;
        const int camPositions[] = {0, 500, 2100, 3624}; // right edge 3624 + 856 == 4480
        for (int camX : camPositions) {
            std::vector<ychjl::BackdropTileSlice> slices;
            ychjl::plan_backdrop_visible_tiles(mapW, mapH, 512, 512, camX, 400, 856, 480, slices);
            CHECK(!slices.empty() && slices.size() <= 6u);
            int totalCoveredArea = 0;
            for (const auto& sl : slices) {
                CHECK(sl.tileW1x * 4 <= ychjl::kMaxHdTileDim4x);
                CHECK(sl.tileH1x * 4 <= ychjl::kMaxHdTileDim4x);
                CHECK(sl.tileW1x * 4 <= ychjl::kMaxD3D11TextureDim);
                CHECK(sl.tileH1x * 4 <= ychjl::kMaxD3D11TextureDim);
                CHECK(sl.dstX >= 0 && sl.dstY >= 0 && sl.dstX + sl.clipW <= 856 && sl.dstY + sl.clipH <= 480);
                totalCoveredArea += sl.clipW * sl.clipH;
            }
            CHECK(totalCoveredArea == 856 * 480);
        }
    }

    // 6. Live D3D11 4x HD compositor with 1x RGB565 occlusion mask + uniform fade + large-map tiled viewport
    {
        constexpr int W = 856, H = 480;
        const uint16_t bgPx565 = static_cast<uint16_t>((4u << 11) | (16u << 5) | 24u);   // steel blue 1x
        const uint16_t artPx565 = static_cast<uint16_t>((28u << 11) | (40u << 5) | 10u); // warm amber 1x
        const uint16_t spritePx565 = static_cast<uint16_t>((31u << 11) | (0u << 5) | 31u); // bright magenta 1x Bucket-C sprite

        std::vector<uint16_t> fb16(static_cast<size_t>(W) * static_cast<size_t>(H), bgPx565);

        // Draw Bucket-B 64x64 illustrated portrait at (100, 100) in 1x framebuffer
        constexpr int QW = 64, QH = 64, QX = 100, QY = 100;
        for (int y = 0; y < QH; ++y) {
            for (int x = 0; x < QW; ++x) {
                fb16[static_cast<size_t>(QY + y) * W + static_cast<size_t>(QX + x)] = artPx565;
            }
        }
        // Draw a 1x Bucket-C pixel-art sprite (16x16 magenta) OVER the center of the Bucket-B portrait!
        for (int y = 24; y < 40; ++y) {
            for (int x = 24; x < 40; ++x) {
                fb16[static_cast<size_t>(QY + y) * W + static_cast<size_t>(QX + x)] = spritePx565;
            }
        }

        // Build HdPictureData: 1x ref = artPx565; 4x HD texture = distinctive bright emerald (R=20, G=240, B=60)
        auto pic = std::make_shared<ychjl::HdPictureData>();
        pic->cacheKey = 0x10001ull;
        pic->width1x = QW;
        pic->height1x = QH;
        pic->width4x = QW * 4;
        pic->height4x = QH * 4;
        pic->pixelFormat = ychjl::SurfacePixelFormat::Rgb565;
        pic->refRgb16.assign(static_cast<size_t>(QW) * static_cast<size_t>(QH), artPx565);
        pic->refOpaque.assign(static_cast<size_t>(QW) * static_cast<size_t>(QH), 1u);
        pic->refRgba1x.resize(static_cast<size_t>(QW) * static_cast<size_t>(QH) * 4u);
        const uint8_t ar = static_cast<uint8_t>(((artPx565 >> 11) & 0x1Fu) << 3 | (((artPx565 >> 11) & 0x1Fu) >> 2));
        const uint8_t ag = static_cast<uint8_t>(((artPx565 >> 5) & 0x3Fu) << 2 | (((artPx565 >> 5) & 0x3Fu) >> 4));
        const uint8_t ab = static_cast<uint8_t>((artPx565 & 0x1Fu) << 3 | ((artPx565 & 0x1Fu) >> 2));
        for (size_t i = 0; i < static_cast<size_t>(QW) * static_cast<size_t>(QH); ++i) {
            pic->refRgba1x[i * 4u + 0u] = ar;
            pic->refRgba1x[i * 4u + 1u] = ag;
            pic->refRgba1x[i * 4u + 2u] = ab;
            pic->refRgba1x[i * 4u + 3u] = 255u;
        }
        pic->rgba4x.resize(static_cast<size_t>(pic->width4x) * static_cast<size_t>(pic->height4x) * 4u);
        for (size_t i = 0; i < static_cast<size_t>(pic->width4x) * static_cast<size_t>(pic->height4x); ++i) {
            pic->rgba4x[i * 4u + 0u] = 20u;
            pic->rgba4x[i * 4u + 1u] = 240u;
            pic->rgba4x[i * 4u + 2u] = 60u;
            pic->rgba4x[i * 4u + 3u] = 255u;
        }

        ychjl::HdQuadDraw quad{};
        quad.pic = pic;
        quad.dstX = QX;
        quad.dstY = QY;
        CHECK(ychjl::evaluate_quad_visibility_and_fade(
            quad, reinterpret_cast<const uint8_t*>(fb16.data()), W * 2, W, H, ychjl::SurfacePixelFormat::Rgb565, true));
        CHECK(quad.exactOnly && quad.fadeScale == 1.0f);

        std::vector<uint8_t> fbBgra(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u);
        ychjl::rgb565_to_bgra8(reinterpret_cast<const uint8_t*>(fb16.data()), W * 2, W, H, true, fbBgra.data());

        ychjl::RuntimeConfig cfg;
        cfg.crtMode = ychjl::CrtMode::Off;
        ychjl::D3D11Presenter presenter;
        CHECK(presenter.init_offscreen(W, H, cfg)); // 1:1 output to inspect exact logical pixels
        std::vector<ychjl::HdQuadDraw> quads = {quad};
        std::vector<uint8_t> outBgra;
        CHECK(presenter.render_offscreen_bgra8(
            fbBgra.data(), W, H, ychjl::CrtMode::Off, outBgra, nullptr, false, &quads));

        // Unoccluded Bucket-B pixel at (108, 108) must show 4x HD emerald (B~60, G~240, R~20)
        const size_t offHd = (static_cast<size_t>(108) * W + 108u) * 4u;
        CHECK(outBgra[offHd + 1u] > 210u && outBgra[offHd + 2u] < 50u);

        // Occluded Bucket-C sprite pixel at (132, 132) must remain pure 1x magenta (B>220, G<20, R>220)!
        const size_t offSpr = (static_cast<size_t>(132) * W + 132u) * 4u;
        CHECK(outBgra[offSpr + 0u] > 220u && outBgra[offSpr + 1u] < 20u && outBgra[offSpr + 2u] > 220u);

        // Background outside quad at (10, 10) must remain untouched 1x steel blue
        const size_t offBg = (static_cast<size_t>(10) * W + 10u) * 4u;
        CHECK(outBgra[offBg + 0u] > 160u && outBgra[offBg + 2u] < 50u);

        // Uniform 50% fade detection check (16/32)
        const uint16_t faded565 = static_cast<uint16_t>((14u << 11) | (20u << 5) | 5u);
        std::vector<uint16_t> fadedFb(static_cast<size_t>(W) * static_cast<size_t>(H), faded565);
        ychjl::HdQuadDraw fadeQuad{};
        fadeQuad.pic = pic;
        fadeQuad.dstX = QX;
        fadeQuad.dstY = QY;
        CHECK(ychjl::evaluate_quad_visibility_and_fade(
            fadeQuad, reinterpret_cast<const uint8_t*>(fadedFb.data()), W * 2, W, H, ychjl::SurfacePixelFormat::Rgb565, true));
        CHECK(!fadeQuad.exactOnly && fadeQuad.fadeScale > 0.45f && fadeQuad.fadeScale < 0.55f);

        // Pure-black framebuffer must NOT false-match a 1/32 ghost fade
        std::vector<uint16_t> blackFb(static_cast<size_t>(W) * static_cast<size_t>(H), 0u);
        ychjl::HdQuadDraw blackQuad{};
        blackQuad.pic = pic;
        blackQuad.dstX = QX;
        blackQuad.dstY = QY;
        CHECK(!ychjl::evaluate_quad_visibility_and_fade(
            blackQuad, reinterpret_cast<const uint8_t*>(blackFb.data()), W * 2, W, H, ychjl::SurfacePixelFormat::Rgb565, true));

        // 4x HD composite under CRT-Lottes (uIsHd4x != 0) must keep unoccluded emerald bright and occluded magenta crisp.
        {
            ychjl::RuntimeConfig lottesCfg;
            lottesCfg.crtMode = ychjl::CrtMode::Lottes;
            lottesCfg.scanlineStrength = 0.35f;
            lottesCfg.maskStrength = 0.25f;
            lottesCfg.bloomStrength = 0.08f;
            ychjl::D3D11Presenter lottesPres;
            CHECK(lottesPres.init_offscreen(W, H, lottesCfg));
            std::vector<uint8_t> hdLottesOut;
            CHECK(lottesPres.render_offscreen_bgra8(
                fbBgra.data(), W, H, ychjl::CrtMode::Lottes, hdLottesOut, nullptr, false, &quads));
            CHECK(hdLottesOut[offHd + 1u] > 180u && hdLottesOut[offHd + 2u] < 90u);
            CHECK(hdLottesOut[offSpr + 0u] > 180u && hdLottesOut[offSpr + 1u] < 60u && hdLottesOut[offSpr + 2u] > 180u);
            lottesPres.shutdown();
        }

        presenter.shutdown();
    }

    // 7. Cross-language parity check against real generated hd/bucket_b_manifest.json + real SF2 + mp1406 >16K tiles
    {
        const std::filesystem::path gameRoots[] = {
            L"C:\\src\\Tiandi Jie Project-ychjl\\work\\ychjl\\game",
            L"C:\\src\\Tiandi Jie Project\\work\\ychjl\\game",
        };
        for (const auto& root : gameRoots) {
            const auto manPath = root / L"hd" / L"bucket_b_manifest.json";
            if (!std::filesystem::exists(manPath)) continue;

            ychjl::BucketBManifest realMan;
            std::string err;
            CHECK(ychjl::load_bucket_b_manifest_file(ychjl::wide_to_utf8(manPath.wstring()), realMan, &err));
            CHECK(realMan.sf2Entries.size() == 78u || realMan.sf2Entries.size() == 85u ||
                  realMan.sf2Entries.size() == 86u || realMan.sf2Entries.size() == 87u);
            CHECK(realMan.jpgEntries.size() == 355u);
            if (realMan.sf2Entries.size() >= 85u) {
                int enCount = 0;
                for (const auto& e : realMan.sf2Entries) {
                    if (e.lang == "en") ++enCount;
                }
                CHECK(enCount == static_cast<int>(realMan.sf2Entries.size() - 78u));
            }

            // Real loose Hybrid A+B SF2: multimedia/menus/men4010.SF2 -> C++ fingerprint must match Python manifest bit-for-bit!
            const auto looseSf2 = root / L"multimedia" / L"menus" / L"men4010.SF2";
            if (std::filesystem::exists(looseSf2)) {
                std::ifstream ifs(looseSf2, std::ios::binary);
                std::vector<uint8_t> sfBytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                ychjl::Sf2Fingerprint fp{};
                CHECK(ychjl::compute_sf2_fingerprint(sfBytes.data(), sfBytes.size(), false, fp));
                const auto it = realMan.sf2ByFp.find(fp);
                CHECK(it != realMan.sf2ByFp.end());
                if (it != realMan.sf2ByFp.end()) {
                    int w1 = 0, h1 = 0, w4 = 0, h4 = 0;
                    std::vector<uint16_t> rgb16;
                    std::vector<uint8_t> opq, rgba1, rgba4;
                    CHECK(ychjl::decode_sf2_frame_1x(sfBytes.data(), sfBytes.size(), 0u, false, w1, h1, rgb16, opq, rgba1));
                    const auto pngPath = root / ychjl::utf8_to_wstring(realMan.sf2Entries[it->second].hdDir) / L"f000.png";
                    CHECK(ychjl::load_png_rgba8_wic(pngPath.wstring(), w4, h4, rgba4));
                    CHECK(w1 * 4 == w4 && h1 * 4 == h4);
                }
            }

            // Real widest map mp1406 (4480x1968 -> 17920x7872 @ 4x): verify WIC tile load <= 2048 px
            const auto mp1406Tile0 = root / L"hd" / L"jpg" / L"mp1406" / L"t_0_0.png";
            const auto mp1406TileLast = root / L"hd" / L"jpg" / L"mp1406" / L"t_8_3.png";
            if (std::filesystem::exists(mp1406Tile0) && std::filesystem::exists(mp1406TileLast)) {
                int tw0 = 0, th0 = 0, twL = 0, thL = 0;
                std::vector<uint8_t> buf0, bufL;
                CHECK(ychjl::load_png_rgba8_wic(mp1406Tile0.wstring(), tw0, th0, buf0));
                CHECK(ychjl::load_png_rgba8_wic(mp1406TileLast.wstring(), twL, thL, bufL));
                CHECK(tw0 == 2048 && th0 == 2048);
                CHECK(twL == (4480 - 8 * 512) * 4 && thL == (1968 - 3 * 512) * 4);
            }
            break;
        }
    }
}

void test_phase7_motion_interp_and_camera_compensation() {
    // 1. Default config, .ini parsing, and CLI last-wins override semantics
    const ychjl::RuntimeConfig defCfg;
    CHECK(defCfg.motionInterp == true);
    CHECK(defCfg.qaInterpAlpha < 0.0f);

    const auto iniOff = ychjl::parse_config_text("motion_interp=0\ncrt_mode=lottes\n");
    CHECK(!iniOff.motionInterp);
    const auto iniOn = ychjl::parse_config_text("motion_interp=true\n");
    CHECK(iniOn.motionInterp);

    const auto cliOn = ychjl::load_runtime_config(
        L"Z:\\nonexistent_ychjl_phase7.ini",
        L"RPG.exe --no-motion-interp --motion-interp=1 --qa-interp-alpha=0.5");
    CHECK(cliOn.motionInterp);
    CHECK(cliOn.qaInterpAlpha > 0.49f && cliOn.qaInterpAlpha < 0.51f);

    const auto cliOff = ychjl::load_runtime_config(
        L"Z:\\nonexistent_ychjl_phase7.ini",
        L"RPG.exe --motion-interp=1 --no-motion-interp");
    CHECK(!cliOff.motionInterp);

    // 2. Phase 9B: 1080p offscreen sub-pixel camera pan, zero sprite/text ghosting, 4x HD occlusion, uniform fade
    constexpr int OUT_W = 1920, OUT_H = 1080;
    ychjl::RuntimeConfig cfg;
    cfg.windowWidth = OUT_W;
    cfg.windowHeight = OUT_H;
    cfg.motionInterp = true;

    ychjl::D3D11Presenter presenter;
    CHECK(presenter.init_offscreen(OUT_W, OUT_H, cfg));

    constexpr int W = 640, H = 480;
    const ychjl::ViewportRect vp = ychjl::compute_viewport(W, H, OUT_W, OUT_H, 1.0f);
    auto fill_textured_world_bgra = [](std::vector<uint8_t>& buf, int camX) {
        buf.resize(static_cast<size_t>(W) * H * 4u);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const int wx = x + camX;
                const int cell = ((wx / 24) * 13 + (y / 24) * 7) & 3;
                uint8_t r = static_cast<uint8_t>(26 + cell * 14 + ((wx & 1) ? 4 : 0));
                uint8_t g = static_cast<uint8_t>(38 + cell * 16 + (((wx + y) & 3) == 0 ? 12 : 0));
                uint8_t b = static_cast<uint8_t>(58 + cell * 14);
                if (wx >= 240 && wx < 252 && y >= 40 && y < 140) {
                    r = 235; g = 195; b = 45;
                }
                const size_t idx = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u;
                buf[idx + 0] = b;
                buf[idx + 1] = g;
                buf[idx + 2] = r;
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
                buf[idx + 0] = b;
                buf[idx + 1] = g;
                buf[idx + 2] = r;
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
    fill_textured_world_bgra(poseA, 0);
    draw_rect(poseA, 304, 216, 32, 40, 255, 135, 20);
    draw_rect(poseA, 40, 380, 560, 72, 16, 20, 28);
    draw_rect(poseA, 64, 400, 48, 24, 245, 245, 245);

    poseB = poseA;
    draw_rect(poseB, 304, 216, 32, 40, 60, 220, 255);
    draw_rect(poseB, 120, 400, 96, 24, 245, 245, 245);

    ychjl::FrameMotionMeta dlgMeta{0, 0, true, true, false};
    for (ychjl::CrtMode m : {ychjl::CrtMode::Off, ychjl::CrtMode::Lottes}) {
        CHECK(presenter.render_offscreen_bgra8(poseA.data(), W, H, m, outA, nullptr, false, nullptr, 1.0f, &dlgMeta));
        CHECK(presenter.render_offscreen_bgra8(poseB.data(), W, H, m, outEnd, nullptr, false, nullptr, 1.0f, &dlgMeta));
        for (float a : {0.25f, 0.50f, 0.75f}) {
            CHECK(presenter.render_offscreen_bgra8(poseA.data(), W, H, m, outA, nullptr, false, nullptr, 1.0f, &dlgMeta));
            CHECK(presenter.render_offscreen_bgra8(poseB.data(), W, H, m, outMid, nullptr, false, nullptr, a, &dlgMeta));
            CHECK(outMid == outEnd);
        }
    }

    // 2b. Sub-pixel camera pan monotonicity & zero double-sprite ghost around anchored center character
    std::vector<uint8_t> panPrev, panCurr;
    fill_textured_world_bgra(panPrev, 0);
    draw_rect(panPrev, 304, 216, 32, 48, 245, 35, 35); // BGRA: B=35, G=35, R=245
    fill_textured_world_bgra(panCurr, 4);
    draw_rect(panCurr, 304, 216, 32, 48, 245, 35, 35);

    ychjl::FrameMotionMeta panMeta0{0, 0, true, false, false};
    ychjl::FrameMotionMeta panMeta1{4, 0, true, false, false};
    double centroids[5] = {};
    const float alphas[5] = {0.0f, 0.25f, 0.50f, 0.75f, 1.0f};
    std::vector<uint8_t> panMidOut;
    for (int i = 0; i < 5; ++i) {
        CHECK(presenter.render_offscreen_bgra8(panPrev.data(), W, H, ychjl::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f, &panMeta0));
        CHECK(presenter.render_offscreen_bgra8(panCurr.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, alphas[i], &panMeta1));
        if (i == 2) panMidOut = outMid;
        double sumX = 0.0, sumW = 0.0;
        const int oy = vp.y + static_cast<int>(90.5 * vp.h / H);
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(outMid, ox, oy);
            if (p[2] > 180 && p[1] > 140 && p[0] < 100) {
                sumX += static_cast<double>(ox);
                sumW += 1.0;
            }
        }
        CHECK(sumW > 10.0);
        centroids[i] = sumX / sumW;
    }
    for (int i = 0; i < 4; ++i) {
        const double stepPx = centroids[i] - centroids[i + 1];
        CHECK(stepPx >= 1.2 && stepPx <= 3.4); // ~2.25 screen px per 0.25 step at 1080p
    }
    {
        const int oy = vp.y + static_cast<int>(240.5 * vp.h / H);
        int runs = 0;
        bool inRed = false;
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(panMidOut, ox, oy);
            const bool isRed = (p[2] > 190 && p[1] < 80 && p[0] < 80);
            if (isRed && !inRed) ++runs;
            inRed = isRed;
        }
        CHECK(runs == 1);
        const uint8_t* gLeft = sample_logical(panMidOut, 300, 240);
        const uint8_t* gRight = sample_logical(panMidOut, 340, 240);
        CHECK(gLeft[2] < 120 && gRight[2] < 120);
    }
    // Verify CRT-Lottes during sub-pixel camera pan preserves single sharp red silhouette
    {
        std::vector<uint8_t> outLottes;
        CHECK(presenter.render_offscreen_bgra8(panPrev.data(), W, H, ychjl::CrtMode::Lottes, outA, nullptr, false, nullptr, 1.0f, &panMeta0));
        CHECK(presenter.render_offscreen_bgra8(panCurr.data(), W, H, ychjl::CrtMode::Lottes, outLottes, nullptr, false, nullptr, 0.5f, &panMeta1));
        const int oy = vp.y + static_cast<int>(240.5 * vp.h / H);
        int runs = 0;
        bool inRed = false;
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(outLottes, ox, oy);
            const bool isRed = (p[2] > 140 && p[1] < 90 && p[0] < 90);
            if (isRed && !inRed) ++runs;
            inRed = isRed;
        }
        CHECK(runs == 1);
    }

    // 2c. CPU fallback consensus (hasCamera = false) & SEH mismatch rejection
    {
        ychjl::FrameMotionMeta noCam{0, 0, false, false, false};
        CHECK(presenter.render_offscreen_bgra8(panPrev.data(), W, H, ychjl::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f, &noCam));
        CHECK(presenter.render_offscreen_bgra8(panCurr.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f, &noCam));
        double sumX = 0.0, sumW = 0.0;
        const int oy = vp.y + static_cast<int>(90.5 * vp.h / H);
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* p = sample_out(outMid, ox, oy);
            if (p[2] > 180 && p[1] > 140 && p[0] < 100) {
                sumX += ox;
                sumW += 1.0;
            }
        }
        CHECK(sumW > 10.0 && std::fabs((sumX / sumW) - centroids[2]) < 2.0);

        std::vector<uint8_t> modalA = panPrev;
        std::vector<uint8_t> modalB = panPrev;
        draw_rect(modalB, 80, 80, 16, 16, 240, 240, 240);
        CHECK(presenter.render_offscreen_bgra8(modalA.data(), W, H, ychjl::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f, &panMeta0));
        CHECK(presenter.render_offscreen_bgra8(modalB.data(), W, H, ychjl::CrtMode::Off, outEnd, nullptr, false, nullptr, 1.0f, &panMeta1));
        CHECK(presenter.render_offscreen_bgra8(modalA.data(), W, H, ychjl::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f, &panMeta0));
        CHECK(presenter.render_offscreen_bgra8(modalB.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f, &panMeta1));
        CHECK(outMid == outEnd);
    }

    // 2d. 4x HD backdrop occlusion preservation under sub-frame interpolation (0 Swiss-cheese holes)
    auto pic = std::make_shared<ychjl::HdPictureData>();
    pic->cacheKey = 0x7B001ULL;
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
    ychjl::HdQuadDraw bdQuad0{};
    bdQuad0.pic = pic;
    bdQuad0.dstX = 160;
    bdQuad0.dstY = 140;
    bdQuad0.exactOnly = true;
    bdQuad0.isBackdrop = true;
    ychjl::HdQuadDraw bdQuad1 = bdQuad0;
    bdQuad1.dstX = 156;
    std::vector<ychjl::HdQuadDraw> quads0 = {bdQuad0}, quads1 = {bdQuad1};

    std::vector<uint8_t> hdPrev, hdCurr;
    fill_textured_world_bgra(hdPrev, 0);
    draw_rect(hdPrev, 160, 140, 32, 32, 40, 160, 90);
    draw_rect(hdPrev, 184, 140, 8, 32, 240, 30, 30);
    fill_textured_world_bgra(hdCurr, 4);
    draw_rect(hdCurr, 156, 140, 32, 32, 40, 160, 90);
    draw_rect(hdCurr, 184, 140, 8, 32, 240, 30, 30);
    CHECK(presenter.render_offscreen_bgra8(hdPrev.data(), W, H, ychjl::CrtMode::Off, outA, nullptr, false, &quads0, 1.0f, &panMeta0));
    CHECK(presenter.render_offscreen_bgra8(hdCurr.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, &quads1, 0.5f, &panMeta1));
    int flatHoles = 0;
    for (int ly = 144; ly < 168; ly += 4) {
        for (int lx = 162; lx < 178; lx += 4) {
            const uint8_t* p = sample_logical(outMid, lx, ly); // BGRA: [2]=R, [1]=G, [0]=B
            if (std::abs(int(p[2]) - 40) < 6 && std::abs(int(p[1]) - 160) < 6 && std::abs(int(p[0]) - 90) < 6) {
                ++flatHoles;
            }
        }
    }
    CHECK(flatHoles == 0);
    const uint8_t* occPx = sample_logical(outMid, 188, 156);
    CHECK(occPx[2] > 210 && occPx[1] < 60 && occPx[0] < 60);

    // 2e. Uniform full-screen fade (0.85x) blends smoothly at alpha=0.5
    {
        std::vector<uint8_t> fadeA = panPrev;
        std::vector<uint8_t> fadeB = panPrev;
        for (size_t i = 0; i < fadeB.size(); i += 4u) {
            fadeB[i + 0u] = static_cast<uint8_t>(fadeB[i + 0u] * 85u / 100u);
            fadeB[i + 1u] = static_cast<uint8_t>(fadeB[i + 1u] * 85u / 100u);
            fadeB[i + 2u] = static_cast<uint8_t>(fadeB[i + 2u] * 85u / 100u);
        }
        ychjl::FrameMotionMeta fMeta{0, 0, true, false, false};
        CHECK(presenter.render_offscreen_bgra8(fadeA.data(), W, H, ychjl::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f, &fMeta));
        CHECK(presenter.render_offscreen_bgra8(fadeB.data(), W, H, ychjl::CrtMode::Off, outEnd, nullptr, false, nullptr, 1.0f, &fMeta));
        CHECK(presenter.render_offscreen_bgra8(fadeA.data(), W, H, ychjl::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f, &fMeta));
        CHECK(presenter.render_offscreen_bgra8(fadeB.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f, &fMeta));
        const uint8_t* pA = sample_logical(outA, 246, 90);
        const uint8_t* pM = sample_logical(outMid, 246, 90);
        const uint8_t* pB = sample_logical(outEnd, 246, 90);
        const int expMidR = (int(pA[2]) + int(pB[2])) / 2;
        CHECK(std::abs(int(pM[2]) - expMidR) <= 8);
    }

    // 2f. UI pop-in, camera jump > 64px, scene cut > 0.14, and F8 motion_interp=false snaps
    std::vector<uint8_t> uiPop = panCurr;
    draw_rect(uiPop, 120, 120, 64, 32, 250, 250, 250);
    ychjl::FrameMotionMeta uiMeta{4, 0, true, true, false};
    CHECK(presenter.render_offscreen_bgra8(uiPop.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f, &uiMeta));
    const uint8_t* uiSnap = sample_logical(outMid, 150, 136);
    CHECK(uiSnap[2] > 240 && uiSnap[1] > 240 && uiSnap[0] > 240);

    std::vector<uint8_t> camWarp;
    fill_textured_world_bgra(camWarp, 0);
    draw_rect(camWarp, 80, 180, 16, 16, 255, 60, 220);
    ychjl::FrameMotionMeta warpMeta{88, 0, true, false, false};
    CHECK(presenter.render_offscreen_bgra8(camWarp.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f, &warpMeta));
    const uint8_t* warpPx = sample_logical(outMid, 88, 188);
    CHECK(warpPx[2] > 235 && warpPx[0] > 200 && warpPx[1] < 80);

    std::vector<uint8_t> sceneCut(static_cast<size_t>(W) * H * 4u, 255u);
    for (int i = 0; i < W * H; ++i) {
        sceneCut[i * 4 + 0] = 60;
        sceneCut[i * 4 + 1] = 220;
        sceneCut[i * 4 + 2] = 245;
    }
    CHECK(ychjl::compute_coarse_luma_diff(camWarp.data(), sceneCut.data(), W, H) > 0.14f);
    CHECK(presenter.render_offscreen_bgra8(sceneCut.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f, &warpMeta));
    const uint8_t* cutPx = sample_logical(outMid, 320, 240);
    CHECK(cutPx[2] > 230 && cutPx[1] > 205 && cutPx[0] < 80);

    presenter.set_motion_interp(false);
    CHECK(!presenter.motion_interp());
    CHECK(presenter.render_offscreen_bgra8(panPrev.data(), W, H, ychjl::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f, &panMeta0));
    const uint8_t* offPx = sample_logical(outMid, 10, 10);
    CHECK(offPx[2] < 90 && offPx[0] > 35);
    presenter.shutdown();
    std::printf("[PASS] test_phase7_motion_interp_and_camera_compensation\n");
}

void test_phase8_overlay_menu_borderless_and_crt_tuning() {
    // 1. Config parse + CLI + save_runtime_config_ini round-trip
    {
        const ychjl::RuntimeConfig defCfg{};
        CHECK(!defCfg.borderlessWindow && defCfg.borderlessFitMonitor);
        CHECK(defCfg.crtSharpness == 3.0f && defCfg.crtCurvature == 0.00f && defCfg.crtBrightness == 1.00f);
        CHECK(defCfg.qaOpenMenu == 0);

        const auto legacyFs = ychjl::parse_config_text("[display]\nfullscreen=1\n");
        CHECK(legacyFs.fullscreen && legacyFs.borderlessWindow);
        const auto explicitNoBorderless = ychjl::parse_config_text("[display]\nborderless_window=0\nfullscreen=1\n");
        CHECK(!explicitNoBorderless.borderlessWindow && !explicitNoBorderless.fullscreen);

        const auto boolStringsCfg = ychjl::parse_config_text(
            "[display]\nvsync=false\n[l10n]\nvwf=off\nwidescreen=no\nfmv_subtitles=false\nhd_2d=off\n");
        CHECK(!boolStringsCfg.vsync && !boolStringsCfg.vwf && !boolStringsCfg.widescreen &&
              !boolStringsCfg.fmvSubtitles && !boolStringsCfg.hd2d);

        const auto customCfg = ychjl::parse_config_text(
            "[display]\nwindow_width=2560\nwindow_height=1440\nfullscreen=0\n"
            "borderless_window=1\nborderless_fit=window\nvsync=0\ntarget_present_hz=144\n"
            "motion_interp=0\n[crt]\ncrt_mode=lottes_aperture\nscanline_strength=0.60\n"
            "mask_strength=0.40\nbloom_strength=0.18\ncrt_sharpness=4.25\n"
            "crt_curvature=0.05\ncrt_brightness=1.20\n[l10n]\nlanguage=zh\nvwf=0\nwidescreen=0\nfmv_subtitles=0\nhd_2d=0\n");
        CHECK(customCfg.windowWidth == 2560 && customCfg.windowHeight == 1440);
        CHECK(customCfg.borderlessWindow && customCfg.fullscreen && !customCfg.borderlessFitMonitor);
        CHECK(!customCfg.vsync && customCfg.targetPresentHz == 144 && !customCfg.motionInterp);
        CHECK(customCfg.crtMode == ychjl::CrtMode::LottesAperture);
        CHECK(customCfg.crtSharpness > 4.24f && customCfg.crtSharpness < 4.26f);
        CHECK(customCfg.crtCurvature > 0.049f && customCfg.crtCurvature < 0.051f);
        CHECK(customCfg.crtBrightness > 1.19f && customCfg.crtBrightness < 1.21f);
        CHECK(customCfg.language == "zh" && !customCfg.vwf && !customCfg.widescreen &&
              !customCfg.fmvSubtitles && !customCfg.hd2d);

        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"ychjl_phase8_cfg_roundtrip.ini";
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);

        ychjl::RuntimeConfig headlessCfg = customCfg;
        headlessCfg.headless = true;
        CHECK(!ychjl::save_runtime_config_ini(tmpIni.wstring(), headlessCfg));
        CHECK(!std::filesystem::exists(tmpIni));

        ychjl::RuntimeConfig saveCfg = customCfg;
        saveCfg.headless = false;
        saveCfg.qaDumpDir = "C:\\should_not_persist";
        saveCfg.qaOpenMenu = 2;
        CHECK(ychjl::save_runtime_config_ini(tmpIni.wstring(), saveCfg));

        const auto reloaded = ychjl::load_runtime_config(
            tmpIni.wstring(),
            L"RPG.exe --borderless=0 --qa-open-menu=2");
        CHECK(!reloaded.borderlessWindow && !reloaded.fullscreen);
        CHECK(!reloaded.borderlessFitMonitor);
        CHECK(reloaded.windowWidth == 2560 && reloaded.windowHeight == 1440 && reloaded.targetPresentHz == 144);
        CHECK(reloaded.crtMode == ychjl::CrtMode::LottesAperture);
        CHECK(reloaded.crtSharpness > 4.24f && reloaded.crtCurvature > 0.049f && reloaded.crtBrightness > 1.19f);
        CHECK(!reloaded.headless && reloaded.qaDumpDir.empty() && reloaded.qaOpenMenu == 2);
        std::filesystem::remove(tmpIni, ec);
    }

    // 2. Borderless window rect math (Full Monitor vs Window Size vs Framed Windowed)
    {
        const RECT mon{0, 0, 2560, 1440};
        const RECT work{0, 0, 2560, 1400};
        DWORD style = 0;

        const RECT rFull = ychjl::compute_window_mode_rect(mon, work, true, true, 1280, 720, style);
        CHECK(style == (WS_POPUP | WS_VISIBLE) && rFull.right == 2560 && rFull.bottom == 1440);

        const RECT rCenter = ychjl::compute_window_mode_rect(mon, work, true, false, 1280, 720, style);
        CHECK(style == (WS_POPUP | WS_VISIBLE) && rCenter.left == 640 && rCenter.top == 360);
        CHECK((rCenter.right - rCenter.left) == 1280 && (rCenter.bottom - rCenter.top) == 720);

        const RECT rFramed = ychjl::compute_window_mode_rect(mon, work, false, true, 1280, 720, style);
        CHECK(style == (WS_OVERLAPPEDWINDOW | WS_VISIBLE) &&
              (rFramed.right - rFramed.left) > 1280 && (rFramed.bottom - rFramed.top) > 720);
    }

    // 3. OverlayMenu state machine (tabs, toggles, keyboard & slider drag, Reset CRT Defaults, Esc/[X])
    {
        ychjl::RuntimeConfig cfg{};
        ychjl::OverlayMenu menu;
        menu.sync_from_config(cfg);
        menu.set_viewport_size(1920, 1080);

        ychjl::OverlayChangeFlags ch{};
        CHECK(!menu.is_open());
        CHECK(!menu.on_key_down(VK_DOWN, false, ch));

        menu.set_open(true, 0);
        CHECK(menu.is_open() && menu.active_tab() == 0 && menu.ensure_rendered(1920, 1080));
        CHECK(menu.on_key_down(VK_RETURN, false, ch) && ch.windowLayoutChanged && menu.settings().borderlessWindow);

        CHECK(menu.on_key_down(VK_TAB, false, ch) && menu.active_tab() == 1);
        CHECK(menu.ensure_rendered(1920, 1080));

        const RECT curvTrack = menu.slider_track_rect(5);
        const int midY = (curvTrack.top + curvTrack.bottom) / 2;
        CHECK(menu.on_mouse_down(curvTrack.left + 2, midY, false, ch));
        CHECK(menu.on_mouse_move(curvTrack.right - 1, midY, ch) && ch.crtChanged && menu.settings().crtCurvature > 0.07f);
        CHECK(menu.on_mouse_up(curvTrack.right - 1, midY));

        const RECT resetRow = menu.row_rect(7);
        CHECK(menu.on_mouse_down((resetRow.left + resetRow.right) / 2, (resetRow.top + resetRow.bottom) / 2, false, ch));
        CHECK(ch.crtChanged && menu.settings().crtCurvature == 0.00f &&
              menu.settings().crtSharpness == 3.0f && menu.settings().crtBrightness == 1.00f);

        const RECT closeBtn = menu.close_button_rect();
        CHECK(menu.on_mouse_down((closeBtn.left + closeBtn.right) / 2, (closeBtn.top + closeBtn.bottom) / 2, false, ch));
        CHECK(!menu.is_open());
    }

    // 4. D3D11Presenter offscreen CRT sharpness/curvature/brightness + OverlayMenu BGRA8 warm-gold (R > B) check
    {
        ychjl::RuntimeConfig cfg{};
        cfg.windowWidth = 1920;
        cfg.windowHeight = 1080;
        cfg.crtMode = ychjl::CrtMode::Lottes;
        cfg.headless = true;

        ychjl::D3D11Presenter presenter;
        CHECK(presenter.init_offscreen(1920, 1080, cfg));

        constexpr int kW = 856, kH = 480;
        std::vector<uint8_t> src(static_cast<size_t>(kW) * kH * 4u);
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                const size_t off = (static_cast<size_t>(y) * kW + static_cast<size_t>(x)) * 4u;
                src[off + 0u] = static_cast<uint8_t>(90 + (x % 60));
                src[off + 1u] = static_cast<uint8_t>(110 + (y % 60));
                src[off + 2u] = static_cast<uint8_t>(130 + ((x + y) % 50));
                src[off + 3u] = 255u;
            }
        }

        std::vector<uint8_t> outDefault, outSharpLo, outSharpHi, outCurved, outDim, outBright, outMenu, outAfterReinit;
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outDefault));

        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 1.0f, 0.00f, 1.00f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outSharpLo));
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 5.0f, 0.00f, 1.00f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outSharpHi));
        CHECK(outSharpLo != outSharpHi);

        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.08f, 1.00f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outCurved));
        CHECK(outCurved[0] == 0u && outCurved[1] == 0u && outCurved[2] == 0u);
        const size_t centerOff = (540u * 1920u + 960u) * 4u;
        CHECK(outCurved[centerOff + 1u] > 40u);

        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 0.80f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outDim));
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 1.35f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outBright));
        auto avg_luma_center = [](const std::vector<uint8_t>& buf) -> double {
            double s = 0.0;
            for (int y = 520; y < 560; ++y) {
                for (int x = 940; x < 980; ++x) {
                    const size_t o = (static_cast<size_t>(y) * 1920u + static_cast<size_t>(x)) * 4u;
                    s += 0.114 * buf[o] + 0.587 * buf[o + 1] + 0.299 * buf[o + 2];
                }
            }
            return s / (40.0 * 40.0);
        };
        CHECK(avg_luma_center(outDim) < avg_luma_center(outDefault));
        CHECK(avg_luma_center(outDefault) < avg_luma_center(outBright));

        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 1.00f);
        ychjl::OverlayMenu menu;
        menu.sync_from_config(cfg);
        menu.set_open(true, 1);
        presenter.update_overlay_menu(menu, 1920, 1080);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outMenu));
        CHECK(outMenu != outDefault && outMenu[centerOff + 1u] != outDefault[centerOff + 1u]);

        // Verify warm-gold outer border pixel in BGRA8 (R=ch[2], B=ch[0]): R > B
        const int goldX = menu.dst_x() + menu.tex_width() / 2;
        const int goldY = menu.dst_y();
        const size_t goldOff = (static_cast<size_t>(goldY) * 1920u + static_cast<size_t>(goldX)) * 4u;
        CHECK(outMenu[goldOff + 2u] > 150u && outMenu[goldOff + 2u] > outMenu[goldOff + 0u] + 60u);

        // Re-initializing presenter clears stale overlay menu snapshot
        CHECK(presenter.init_offscreen(1920, 1080, cfg));
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, ychjl::CrtMode::Lottes, outAfterReinit));
        CHECK(outAfterReinit[centerOff + 1u] == outDefault[centerOff + 1u]);
        presenter.shutdown();
    }
    std::printf("[PASS] test_phase8_overlay_menu_borderless_and_crt_tuning\n");
}

void test_phase9_blit_guards_spacing_and_start_borderless() {
    // 1. Signed bounds-checked 1bpp blitter regression tests (eliminates RPG.exe+0x04E9CE ECX=0 wraparound crash)
    {
        constexpr int W = 16, H = 8;
        std::vector<uint16_t> dst(static_cast<size_t>(W) * H, 0x1111u);
        // 8x2 glyph: row 0 = 1010_0001 (0xA1), row 1 = 0100_0010 (0x42)
        const uint8_t bits[2] = {0xA1u, 0x42u};
        uint16_t srcPx[16];
        for (int i = 0; i < 16; ++i) srcPx[i] = static_cast<uint16_t>(0x2000u + i);

        // Exact crash condition from RPG.exe.23612.dmp: dstX == bufW (984 == 984)
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), W, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), W + 1, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), -8, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), INT32_MIN, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), 0, INT32_MIN, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), 0, H, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), 0, -2, 0xABCDu);
        ychjl::safe_blit_1bpp_color(0, 2, bits, W, H, dst.data(), 0, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 0, bits, W, H, dst.data(), 0, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, nullptr, W, H, dst.data(), 0, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, nullptr, 0, 0, 0xABCDu);
        ychjl::safe_blit_1bpp_pixels(8, 2, bits, W, H, dst.data(), W, 0, srcPx);
        ychjl::safe_blit_1bpp_pixels(8, 2, bits, W, H, dst.data(), -8, 0, srcPx);
        ychjl::safe_blit_1bpp_pixels(8, 2, bits, W, H, dst.data(), INT32_MIN, INT32_MIN, srcPx);
        ychjl::safe_blit_1bpp_pixels(8, 2, bits, W, H, dst.data(), 0, H, nullptr);
        for (uint16_t px : dst) CHECK(px == 0x1111u);

        // Partial right-edge clip at dstX = W - 2: only glyph cols 0..1 fit (row0: bit7=1, bit6=0; row1: bit7=0, bit6=1)
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), W - 2, 0, 0xABCDu);
        CHECK(dst[W - 2] == 0xABCDu && dst[W - 1] == 0x1111u);
        CHECK(dst[W + W - 2] == 0x1111u && dst[W + W - 1] == 0xABCDu);

        // Partial left/top clip at dstX = -7, dstY = -1: only glyph col 7, row 1 (0x42 bit0 = 0; row0 clipped)
        const uint8_t bits2[2] = {0xFFu, 0x81u};
        ychjl::safe_blit_1bpp_pixels(8, 2, bits2, W, H, dst.data(), -7, -1, srcPx);
        CHECK(dst[0] == static_cast<uint16_t>(0x2000u + 15));
        CHECK(dst[1] == 0x1111u);

        // Normal full blit MSB-first color check
        ychjl::safe_blit_1bpp_color(8, 2, bits, W, H, dst.data(), 2, 4, 0xF800u);
        CHECK(dst[4 * W + 2] == 0xF800u && dst[4 * W + 3] == 0x1111u && dst[4 * W + 4] == 0xF800u && dst[4 * W + 9] == 0xF800u);
        CHECK(dst[5 * W + 3] == 0xF800u && dst[5 * W + 8] == 0xF800u);
    }

    // 2. Real RPG.exe DrawMsg spacing push bytes (0x0020CB / 0x0048B0 / 0x0049CE) & blitter prologues
    {
        std::string reason;
        CHECK(!ychjl::set_ychjl_char_spacing_enabled(nullptr, true, &reason));
        CHECK(!ychjl::install_safe_blit_hooks(nullptr, &reason));
        const std::filesystem::path exePath = L"work\\ychjl\\game\\exe\\RPG.exe";
        if (std::filesystem::exists(exePath)) {
            std::ifstream ifs(exePath, std::ios::binary);
            std::vector<uint8_t> disk((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            CHECK(disk.size() > 0x050000u);
            CHECK(disk[0x0020CBu] == 0x6Au && disk[0x0020CCu] == 0x05u);
            CHECK(disk[0x0048B0u] == 0x6Au && disk[0x0048B1u] == 0x05u);
            CHECK(disk[0x0049CEu] == 0x6Au && disk[0x0049CFu] == 0x05u);
            const uint8_t sigColor[9] = {0x55u, 0x8Bu, 0xECu, 0x83u, 0xECu, 0x10u, 0x53u, 0x56u, 0x57u};
            const uint8_t sigPix[9] = {0x55u, 0x8Bu, 0xECu, 0x83u, 0xECu, 0x14u, 0x53u, 0x56u, 0x57u};
            CHECK(std::memcmp(disk.data() + 0x04E93Du, sigColor, 9) == 0);
            CHECK(std::memcmp(disk.data() + 0x04E9F7u, sigPix, 9) == 0);
        }
    }

    // 3. start_borderless INI/CLI precedence + OverlayMenu Row 1 ("Start in Borderless") + 640x400 Row 11 fit
    {
        const ychjl::RuntimeConfig defCfg{};
        CHECK(!defCfg.startBorderless && !defCfg.borderlessWindow);

        const auto sbIni = ychjl::parse_config_text("[display]\nborderless_window=0\nstart_borderless=1\n");
        CHECK(sbIni.startBorderless && sbIni.borderlessWindow && sbIni.fullscreen);

        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"ychjl_phase9_sb.ini";
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);
        CHECK(ychjl::save_runtime_config_ini(tmpIni.wstring(), sbIni));
        const auto singleRunOverride = ychjl::load_runtime_config(tmpIni.wstring(), L"RPG.exe --borderless=0");
        CHECK(singleRunOverride.startBorderless && !singleRunOverride.borderlessWindow && !singleRunOverride.fullscreen);
        const auto cliStartOn = ychjl::load_runtime_config(tmpIni.wstring(), L"RPG.exe --start-borderless=1");
        CHECK(cliStartOn.startBorderless && cliStartOn.borderlessWindow && cliStartOn.fullscreen);
        const auto cliStartOff = ychjl::load_runtime_config(tmpIni.wstring(), L"RPG.exe --start-borderless=0");
        CHECK(!cliStartOff.startBorderless && !cliStartOff.borderlessWindow && !cliStartOff.fullscreen);
        const auto cliStartOffWinOn = ychjl::load_runtime_config(tmpIni.wstring(), L"RPG.exe --start-borderless=0 --borderless=1");
        CHECK(!cliStartOffWinOn.startBorderless && cliStartOffWinOn.borderlessWindow && cliStartOffWinOn.fullscreen);
        const auto cliOrderStartWins = ychjl::load_runtime_config(tmpIni.wstring(), L"RPG.exe --borderless=0 --start-borderless=1");
        CHECK(cliOrderStartWins.startBorderless && cliOrderStartWins.borderlessWindow && cliOrderStartWins.fullscreen);
        std::filesystem::remove(tmpIni, ec);

        ychjl::OverlayMenu menu;
        menu.sync_from_config(defCfg);
        menu.set_viewport_size(1920, 1080);
        menu.set_open(true, 0);
        ychjl::OverlayChangeFlags ch{};
        CHECK(menu.on_key_down(VK_DOWN, false, ch) && menu.selected_row() == 1);
        CHECK(menu.on_key_down(VK_RETURN, false, ch) && ch.windowLayoutChanged);
        CHECK(menu.settings().startBorderless && menu.settings().borderlessWindow && menu.settings().fullscreen);
        CHECK(menu.on_key_down(VK_RETURN, false, ch));
        CHECK(!menu.settings().startBorderless && menu.settings().borderlessWindow);

        menu.set_viewport_size(640, 400);
        CHECK(menu.ensure_rendered(640, 400));
        const RECT row11 = menu.row_rect(11);
        CHECK(row11.bottom > row11.top && row11.bottom <= 400 - 16 - 30);
    }

    // 4. Crash logger registration & record writer verification
    ychjl::RuntimeLogger::instance().install_crash_logger();
    {
        const std::filesystem::path tmpCrash = std::filesystem::temp_directory_path() / L"ychjl_phase9_crash.log";
        std::error_code ec;
        std::filesystem::remove(tmpCrash, ec);
        EXCEPTION_RECORD er{};
        er.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
        er.ExceptionAddress = reinterpret_cast<void*>(&test_phase9_blit_guards_spacing_and_start_borderless);
        CONTEXT ctx{};
        EXCEPTION_POINTERS ep{&er, &ctx};
        ychjl::RuntimeLogger::write_crash_record(tmpCrash.wstring().c_str(), &ep);
        std::ifstream ifs(tmpCrash, std::ios::binary);
        const std::string body((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        CHECK(body.find("[ychjl] UNHANDLED EXCEPTION code=0xC0000005") != std::string::npos);
        std::filesystem::remove(tmpCrash, ec);
    }

    // 5. CFileLocator::Resolve (0x00441BF0) long-path guard tests (prevents 160B stack smash on Music000.mp3)
    {
        const std::string deepRoot = "C:\\Users\\Test\\" + std::string(140, 'd') + "\\MultiMedia";
        std::string out;
        CHECK(ychjl::format_safe_file_locator_path("Fight/Audio/MP3/Music000.mp3", deepRoot, true, "", out, 159u));
        CHECK(out == "..\\MultiMedia\\Fight\\Audio\\MP3\\Music000.mp3");
        CHECK(out.size() < 159u);

        CHECK(ychjl::format_safe_file_locator_path("\\Fight/Audio/WAV0000.WAV", deepRoot, true, "", out, 159u));
        CHECK(out == "..\\MultiMedia\\Fight\\Audio\\WAV0000.WAV");

        // When CWD != exeDir and no short fallback fits, fail closed instead of overflowing caller's 160B stack buffer.
        CHECK(!ychjl::format_safe_file_locator_path("Fight\\Audio\\MP3\\Music000.mp3", deepRoot, false, "", out, 159u));
        CHECK(out.empty());
        CHECK(ychjl::format_safe_file_locator_path("Fight\\Audio\\MP3\\Music000.mp3", deepRoot, false, "C:\\PROGRA~1\\G\\M\\Music000.mp3", out, 159u));
        CHECK(out == "C:\\PROGRA~1\\G\\M\\Music000.mp3");
        CHECK(!ychjl::format_safe_file_locator_path("", deepRoot, true, "", out, 159u));
        CHECK(!ychjl::format_safe_file_locator_path(nullptr, deepRoot, true, "", out, 159u));

        std::string locReason;
        CHECK(!ychjl::install_file_locator_hook(nullptr, &locReason));
        const std::filesystem::path exePath = L"work\\ychjl\\game\\exe\\RPG.exe";
        if (std::filesystem::exists(exePath)) {
            std::ifstream ifs(exePath, std::ios::binary);
            std::vector<uint8_t> disk((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            const uint8_t sigLoc[6] = {0x51u, 0x8Bu, 0x54u, 0x24u, 0x08u, 0x53u};
            CHECK(disk.size() > 0x041BF6u);
            CHECK(std::memcmp(disk.data() + 0x041BF0u, sigLoc, 6) == 0);
        }
    }
    std::printf("[PASS] test_phase9_blit_guards_spacing_and_start_borderless\n");
}

struct MockYchjlPad {
    bool connected[4]{};
    ychjl::XInputStateData state[4]{};
    int callCount[4]{};
} g_mockYchjlPad;

DWORD WINAPI mock_ychjl_xinput_state(DWORD userIdx, ychjl::XInputStateData* outState) {
    if (userIdx >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    ++g_mockYchjlPad.callCount[userIdx];
    if (!g_mockYchjlPad.connected[userIdx]) return ERROR_DEVICE_NOT_CONNECTED;
    if (outState) *outState = g_mockYchjlPad.state[userIdx];
    return ERROR_SUCCESS;
}

void test_phase9c_controls_xinput_and_tab3() {
    size_t n = 0;
    const auto* defs = ychjl::get_action_defs(n);
    CHECK(n == 13u);
    CHECK(defs[6].origVk == VK_CONTROL && defs[11].origVk == VK_LBUTTON && defs[12].origVk == VK_RBUTTON);

    auto b = ychjl::make_default_input_bindings();
    CHECK(!ychjl::set_action_key_slot(b, 4, 0, VK_F1));
    CHECK(ychjl::set_action_key_slot(b, 4, 0, 'Z'));
    const auto rOld = ychjl::resolve_wndproc_targets(b, VK_RETURN);
    CHECK(!rOld.forwardOriginal && rOld.extraCount == 0u);
    const auto rNew = ychjl::resolve_wndproc_targets(b, 'Z');
    CHECK(rNew.extraCount == 1u && rNew.extraTargets[0] == VK_RETURN);

    g_mockYchjlPad = MockYchjlPad{};
    ychjl::XInputGamepad pad;
    pad.set_get_state_fn_for_tests(&mock_ychjl_xinput_state);
    pad.poll(100, 0.016f, false);
    pad.poll(1000, 0.016f, false);
    CHECK(g_mockYchjlPad.callCount[0] == 1);
    g_mockYchjlPad.connected[0] = true;
    g_mockYchjlPad.state[0].gamepad.bRightTrigger = 140;
    g_mockYchjlPad.state[0].gamepad.sThumbRX = 25000;
    const auto po = pad.poll(2500, 0.050f, false);
    CHECK(po.connected && po.down[static_cast<size_t>(ychjl::PadButton::RT)] && po.cursorDx > 0.0f);

    const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"ychjl_phase9c_controls.ini";
    std::error_code ec;
    std::filesystem::remove(tmpIni, ec);
    ychjl::RuntimeConfig cfg{};
    ychjl::set_action_key_slot(cfg.controls, 6, 1, 'K');
    ychjl::set_action_key_slot(cfg.controls, 7, 0, VK_OEM_COMMA);
    ychjl::set_action_key_slot(cfg.controls, 7, 1, VK_MENU);
    CHECK(ychjl::save_runtime_config_ini(tmpIni.wstring(), cfg));
    const auto rel = ychjl::load_runtime_config(tmpIni.wstring(), L"RPG.exe --qa-open-menu=3");
    CHECK(rel.qaOpenMenu == 3 && rel.controls.slots[6].keys[0] == VK_CONTROL && rel.controls.slots[6].keys[1] == 'K' &&
          rel.controls.slots[7].keys[0] == VK_OEM_COMMA && rel.controls.slots[7].keys[1] == VK_MENU);
    std::filesystem::remove(tmpIni, ec);

    CHECK(ychjl::is_reserved_system_key(VK_HOME) && !ychjl::set_action_key_slot(cfg.controls, 0, 1, VK_HOME));
    CHECK(ychjl::parse_key_token(";") == VK_OEM_1 && ychjl::parse_key_token("Semicolon") == VK_OEM_1);
    CHECK(ychjl::set_action_key_slot(cfg.controls, 0, 1, VK_OEM_1));
    {
        std::ostringstream oss;
        ychjl::write_controls_ini_section(oss, cfg.controls);
        CHECK(ychjl::parse_config_text(oss.str()).controls.slots[0].keys[1] == VK_OEM_1);
    }
    ychjl::reset_input_bindings_to_defaults(cfg.controls);

    ychjl::OverlayMenu menu;
    menu.sync_from_config(cfg);
    menu.set_open(true, 2);
    CHECK(menu.set_gamepad_status(true, 0) && !menu.set_gamepad_status(true, 0));
    ychjl::OverlayChangeFlags ch{};
    CHECK(menu.ensure_rendered(1920, 1080) && menu.max_scroll_offset() > 0);
    CHECK(menu.ensure_rendered(640, 400) && menu.visible_control_rows() >= 4);
    menu.ensure_rendered(1920, 1080);
    const RECT pill = menu.control_pill_rect(0, 0);
    CHECK(menu.on_mouse_down((pill.left + pill.right) / 2, (pill.top + pill.bottom) / 2, false, ch) && menu.is_capturing_key());
    CHECK(menu.on_mouse_button_bind(VK_MBUTTON, pill.left, pill.top, ch) && ch.controlsChanged &&
          menu.settings().controls.slots[0].keys[0] == VK_MBUTTON);
    const RECT rst = menu.reset_controls_button_rect();
    CHECK(menu.on_mouse_down((rst.left + rst.right) / 2, (rst.top + rst.bottom) / 2, false, ch) &&
          menu.settings().controls.slots[0].keys[0] == VK_UP);
    std::printf("[PASS] test_phase9c_controls_xinput_and_tab3\n");
}

} // namespace

int main() {
    test_pixel_conversion();
    test_par_1_1_viewport_and_mouse();
    test_nocd_registry_and_overlay();
    test_config_and_vwf();
    test_ddraw4_com_proxy();
    test_d3d11_offscreen_and_rqabuf();
    test_widescreen_patch_and_geometry();
    test_fmv_subtitles_and_overlay();
    test_hd2d_compositor_occlusion_and_tiling();
    test_phase7_motion_interp_and_camera_compensation();
    test_phase8_overlay_menu_borderless_and_crt_tuning();
    test_phase9_blit_guards_spacing_and_start_borderless();
    test_phase9c_controls_xinput_and_tab3();

    if (g_failed != 0) {
        std::fprintf(stderr, "ychjl_runtime_tests: %d assertion(s) FAILED\n", g_failed);
        return 1;
    }
    std::printf("ychjl_runtime_tests: ALL PASSED\n");
    return 0;
}
