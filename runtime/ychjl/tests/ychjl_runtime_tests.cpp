#include "config.h"
#include "d3d11_presenter.h"
#include "ddraw_com.h"
#include "fmv_subtitles.h"
#include "hd_texture_pack.h"
#include "hooks.h"
#include "iat_hook.h"
#include "l10n_hook.h"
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
    CHECK(cfg.crtMode == ychjl::CrtMode::SlotMask);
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

    // Lock backbuffer, fill with RGB565 green (0x07E0), Unlock, then Flip -> must present green!
    DDSURFACEDESC2 lockDesc{};
    lockDesc.dwSize = sizeof(lockDesc);
    CHECK(SUCCEEDED(backBuf->Lock(nullptr, &lockDesc, 0, nullptr)));
    CHECK(lockDesc.lpSurface != nullptr && lockDesc.lPitch == 1280);
    auto* px = static_cast<uint16_t*>(lockDesc.lpSurface);
    for (int i = 0; i < 640 * 480; ++i) px[i] = 0x07E0u;
    CHECK(SUCCEEDED(backBuf->Unlock(nullptr)));
    CHECK(presentedCount == 0); // Backbuffer unlock should not present until Flip/Blt

    CHECK(SUCCEEDED(primary->Flip(nullptr, DDFLIP_WAIT)));
    CHECK(presentedCount == 1 && lastW == 640 && lastH == 480);
    CHECK(firstPixelR == 0 && firstPixelG == 255 && firstPixelB == 0);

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
            CHECK(realMan.sf2Entries.size() == 78u || realMan.sf2Entries.size() == 85u || realMan.sf2Entries.size() == 86u);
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

    if (g_failed != 0) {
        std::fprintf(stderr, "ychjl_runtime_tests: %d assertion(s) FAILED\n", g_failed);
        return 1;
    }
    std::printf("ychjl_runtime_tests: ALL PASSED\n");
    return 0;
}
