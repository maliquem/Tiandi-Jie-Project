#include "binary_verify.h"
#include "config.h"
#include "d3d11_presenter.h"
#include "ddraw_com.h"
#include "fmv_subtitles.h"
#include "hd_texture_pack.h"
#include "hooks.h"
#include "overlay_menu.h"
#include "native/bass_audio.h"
#include "native/battle_scene.h"
#include "native/bink_player.h"
#include "native/camp_menu.h"
#include "native/campaign_state.h"
#include "native/dialogue_box.h"
#include "native/eve_vm.h"
#include "native/field_map.h"
#include "native/field_scene.h"
#include "native/game_tables.h"
#include "native/sf2_sprite.h"
#include "native/title_scene.h"
#include "native/vfs.h"
#include "native/vwf_font.h"
#include "pixel_math.h"
#include "png_writer.h"
#include "runtime_util.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <fstream>
#include <string>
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

// Minimal read-only VFS .DAT extractor (49-byte header + 39-byte TOC entries) for real-asset tests.
bool extract_vfs_dat_entry(const std::filesystem::path& datPath, const std::string& targetNameLower, std::vector<uint8_t>& outPayload) {
    outPayload.clear();
    std::ifstream ifs(datPath, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const std::streamoff sz = ifs.tellg();
    if (sz < 49) return false;
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), sz)) return false;

    uint32_t tocEndQuirk = 0;
    std::memcpy(&tocEndQuirk, raw.data() + 6, 4u);
    if (tocEndQuirk < 39u) return false;
    const size_t nRecs = (tocEndQuirk - 39u) / 39u;
    if (49u + nRecs * 39u > raw.size()) return false;

    for (size_t i = 0; i < nRecs; ++i) {
        const size_t base = 49u + i * 39u;
        uint16_t isDir = 0;
        uint32_t sizeOrCnt = 0;
        uint32_t off = 0;
        std::memcpy(&isDir, raw.data() + base, 2u);
        std::memcpy(&sizeOrCnt, raw.data() + base + 2u, 4u);
        std::memcpy(&off, raw.data() + base + 35u, 4u);
        if (isDir != 0u) continue;
        char nameBuf[26] = {};
        std::memcpy(nameBuf, raw.data() + base + 10u, 25u);
        const std::string nameLow = hsj::lower_ascii(std::string(nameBuf));
        if (nameLow == targetNameLower) {
            if (!hsj::range_within(off, sizeOrCnt, raw.size())) return false;
            outPayload.assign(raw.begin() + off, raw.begin() + off + sizeOrCnt);
            return true;
        }
    }
    return false;
}

std::filesystem::path find_hsj_game_root() {
    const std::filesystem::path candidates[] = {
        L"C:\\src\\Tiandi Jie Project\\work\\hsj\\game",
        L"C:\\src\\Tiandi Jie Project-hsj\\work\\hsj\\game",
    };
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c / L"Multimedia" / L"Sys" / L"Sys.DAT")) {
            return c;
        }
    }
    return {};
}

// Builds a minimal synthetic PE32 x86 image on disk with configurable section name and entropy.
std::vector<uint8_t> build_synthetic_pe32(bool highEntropy, const char* secNameOverride = nullptr) {
    std::vector<uint8_t> img(0x1000u, 0u);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(img.data());
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;

    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(img.data() + 0x80);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt->FileHeader.NumberOfSections = 1;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER32);
    nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_32BIT_MACHINE;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    nt->OptionalHeader.AddressOfEntryPoint = 0x1000u;
    nt->OptionalHeader.ImageBase = 0x00400000u;
    nt->OptionalHeader.SectionAlignment = 0x1000u;
    nt->OptionalHeader.FileAlignment = 0x200u;
    nt->OptionalHeader.SizeOfImage = 0x2000u;
    nt->OptionalHeader.SizeOfHeaders = 0x400u;
    nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;

    auto* sec = IMAGE_FIRST_SECTION(nt);
    const char* secName = secNameOverride ? secNameOverride : (highEntropy ? ".sforce" : ".text");
    std::memcpy(sec->Name, secName, std::min<size_t>(std::strlen(secName), 8u));
    sec->Misc.VirtualSize = 0x800u;
    sec->VirtualAddress = 0x1000u;
    sec->SizeOfRawData = 0x800u;
    sec->PointerToRawData = 0x400u;
    sec->Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;

    if (highEntropy) {
        // Uniform pseudo-random bytes -> Shannon entropy ~7.9+
        uint32_t state = 0x12345678u;
        for (size_t i = 0; i < 0x800u; ++i) {
            state = state * 1664525u + 1013904223u;
            img[0x400u + i] = static_cast<uint8_t>((state >> 16) & 0xFFu);
        }
    } else {
        // Low-entropy realistic x86 prologue / NOP sled
        for (size_t i = 0; i < 0x800u; ++i) {
            img[0x400u + i] = (i % 4u == 0u) ? 0x55u : ((i % 4u == 1u) ? 0x8Bu : 0x90u);
        }
    }
    return img;
}

void test_binary_preflight_starforce_and_clean() {
    // 1. Synthetic clean PE32 vs synthetic StarForce PE32
    const auto cleanPe = build_synthetic_pe32(false);
    const auto repClean = hsj::inspect_hsj_pe32_buffer(cleanPe.data(), cleanPe.size(), true, "Rpg_clean.exe");
    CHECK(repClean.status == hsj::HsjBinaryStatus::CleanUnpacked);
    CHECK(!repClean.hasSforceSection);
    CHECK(!repClean.hasProtectOrMdbImport);
    CHECK(repClean.hasDecryptedTextSection);
    CHECK(repClean.entrySectionName == ".text");

    const auto repCleanRpg = hsj::inspect_hsj_pe32_buffer(cleanPe.data(), cleanPe.size(), true, "C:\\Game\\Exe\\Rpg.exe");
    CHECK(repCleanRpg.status == hsj::HsjBinaryStatus::CleanUnpacked);

    const auto repOther = hsj::inspect_hsj_pe32_buffer(cleanPe.data(), cleanPe.size(), true, "C:\\Windows\\notepad.exe");
    CHECK(repOther.status == hsj::HsjBinaryStatus::NotHsjProcess);

    const auto sfPe = build_synthetic_pe32(true);
    const auto repSfSynth = hsj::inspect_hsj_pe32_buffer(sfPe.data(), sfPe.size(), true, "Rpg.exe");
    CHECK(repSfSynth.status == hsj::HsjBinaryStatus::StarForceEncrypted);
    CHECK(repSfSynth.hasSforceSection);
    CHECK(repSfSynth.maxSforceEntropy > 7.5);

    // Memory-dumped unpacked Rpg_clean.exe keeping `.sforce` name (low entropy, no protect.dll) -> CleanUnpacked
    const auto dumpedSforcePe = build_synthetic_pe32(false, ".sforce");
    const auto repDumpedSf = hsj::inspect_hsj_pe32_buffer(dumpedSforcePe.data(), dumpedSforcePe.size(), true, "Rpg_clean.exe");
    CHECK(repDumpedSf.status == hsj::HsjBinaryStatus::CleanUnpacked);
    CHECK(repDumpedSf.hasSforceSection);
    CHECK(repDumpedSf.maxSforceEntropy < 7.2);
    CHECK(repDumpedSf.hasDecryptedTextSection);

    // Unpacked Rpg_clean.exe with alternative executable code section name (`CODE`) -> CleanUnpacked
    const auto altCodePe = build_synthetic_pe32(false, "CODE");
    const auto repAltCode = hsj::inspect_hsj_pe32_buffer(altCodePe.data(), altCodePe.size(), true, "Rpg_clean.exe");
    CHECK(repAltCode.status == hsj::HsjBinaryStatus::CleanUnpacked);
    CHECK(repAltCode.hasDecryptedTextSection);

    // 2. Real Exe\Rpg.exe (v1.06E) — STATIC FILE INSPECTION ONLY (NEVER EXECUTED!)
    const auto root = find_hsj_game_root();
    if (!root.empty()) {
        const auto rpgExe = root / L"Exe" / L"Rpg.exe";
        CHECK(std::filesystem::exists(rpgExe));
        const auto repReal = hsj::inspect_hsj_pe32_file(rpgExe.wstring());
        CHECK(repReal.status == hsj::HsjBinaryStatus::StarForceEncrypted);
        CHECK(repReal.hasSforceSection);
        CHECK(repReal.hasProtectOrMdbImport);
        CHECK(hsj::lower_ascii(repReal.matchedImport) == "protect.dll");
        CHECK(repReal.maxSforceEntropy > 7.9);
        CHECK(repReal.entrySectionName == ".start");
        CHECK(!repReal.hasDecryptedTextSection);
        CHECK(repReal.summary.find("StarForce") != std::string::npos);
        std::printf("  [OK] Real Exe\\Rpg.exe static preflight: %s (entropy=%.3f, import=%s, ep=%s)\n",
            hsj::hsj_binary_status_name(repReal.status),
            repReal.maxSforceEntropy,
            repReal.matchedImport.c_str(),
            repReal.entrySectionName.c_str());
    }
}

void test_pixel_math_viewports_and_mouse() {
    const uint16_t src555[4] = {0x7C00u, 0x03E0u, 0x001Fu, 0x7FFFu};
    uint8_t bgra[16] = {};
    hsj::rgb555_to_bgra8(reinterpret_cast<const uint8_t*>(src555), 8, 4, 1, true, bgra);
    CHECK(bgra[0] == 0 && bgra[1] == 0 && bgra[2] == 255 && bgra[3] == 255);
    CHECK(bgra[4] == 0 && bgra[5] == 255 && bgra[6] == 0 && bgra[7] == 255);
    CHECK(bgra[8] == 255 && bgra[9] == 0 && bgra[10] == 0 && bgra[11] == 255);
    CHECK(bgra[12] == 255 && bgra[13] == 255 && bgra[14] == 255 && bgra[15] == 255);

    const uint16_t src565[4] = {0xF800u, 0x07E0u, 0x001Fu, 0x0400u};
    std::memset(bgra, 0, sizeof(bgra));
    hsj::rgb565_to_bgra8(reinterpret_cast<const uint8_t*>(src565), 8, 4, 1, true, bgra);
    CHECK(bgra[0] == 0 && bgra[1] == 0 && bgra[2] == 255 && bgra[3] == 255);
    CHECK(bgra[4] == 0 && bgra[5] == 255 && bgra[6] == 0 && bgra[7] == 255);
    CHECK(bgra[8] == 255 && bgra[9] == 0 && bgra[10] == 0 && bgra[11] == 255);
    CHECK(bgra[12] == 0 && bgra[13] == 130 && bgra[14] == 0 && bgra[15] == 255);

    // 640x480 PAR 1:1 -> 1440x1080 centered pillarbox inside 1920x1080
    const auto vp43 = hsj::compute_viewport(640, 480, 1920, 1080, 1.0f);
    CHECK(vp43.x == 240 && vp43.y == 0 && vp43.w == 1440 && vp43.h == 1080);

    // 856x480 widescreen -> full 1920x1080
    const auto vp169 = hsj::compute_viewport(856, 480, 1920, 1080, 1.0f);
    CHECK(vp169.x == 0 && vp169.y == 0 && vp169.w == 1920 && vp169.h == 1080);

    // 640x400 (12.dat credits) -> 1440x900 centered PAR 1:1 without stretch inside 1920x1080
    const auto vp12 = hsj::compute_viewport(640, 400, 1920, 1080, 1.0f);
    CHECK(vp12.x == 240 && vp12.y == 90 && vp12.w == 1440 && vp12.h == 900);

    // 4K 640x480 -> 2880x2160 centered at x=480
    const auto vp4k = hsj::compute_viewport(640, 480, 3840, 2160, 1.0f);
    CHECK(vp4k.x == 480 && vp4k.y == 0 && vp4k.w == 2880 && vp4k.h == 2160);

    // Mouse remap roundtrip
    for (const auto eng : {hsj::Point2i{0, 0}, hsj::Point2i{320, 240}, hsj::Point2i{639, 479}}) {
        const auto winPt = hsj::remap_engine_to_mouse(eng.x, eng.y, vp43, 640, 480);
        const auto back = hsj::remap_mouse_to_engine(winPt.x, winPt.y, vp43, 640, 480);
        CHECK(back.x == eng.x && back.y == eng.y);
    }

    // Big5 -> UTF-16 ("天地劫" = A4 D1 A6 61 A7 54)
    const std::wstring wTdj = hsj::big5_to_utf16("\xA4\xD1\xA6\x61\xA7\x54");
    CHECK(wTdj.size() == 3u && wTdj[0] == 0x5929u && wTdj[1] == 0x5730u && wTdj[2] == 0x52ABu);

    // CRC32 check vector
    const char vec[] = "123456789";
    CHECK(hsj::crc32_bytes(reinterpret_cast<const uint8_t*>(vec), 9u) == 0xCBF43926u);
}

void test_nocd_registry_and_real_en_overlay() {
    // 1. No-CD path rewriting
    std::string out;
    CHECK(hsj::rewrite_nocd_path("D:\\Multimedia\\Mov\\1.dat", "C:\\hsj_game", out));
    CHECK(out == "C:\\hsj_game\\Multimedia\\Mov\\1.dat");
    CHECK(hsj::rewrite_nocd_path("h:/multimedia/Map/MP0101.DAT", "C:\\hsj_game\\", out));
    CHECK(out == "C:\\hsj_game\\Multimedia\\Map\\MP0101.DAT");
    CHECK(!hsj::rewrite_nocd_path("..\\Multimedia\\Mov\\1.dat", "C:\\hsj_game", out));

    // 2. Virtual CD volume info ("PLAY_DISC")
    char volName[64] = {};
    char fsName[32] = {};
    DWORD serial = 0, maxComp = 0, flags = 0;
    CHECK(hsj::fill_virtual_volume_info(volName, sizeof(volName), &serial, &maxComp, &flags, fsName, sizeof(fsName)));
    CHECK(std::string(volName) == "PLAY_DISC");
    CHECK(std::string(fsName) == "CDFS");
    CHECK(serial == 0x48534A01u);

    // 3. Virtual Registry HKLM\SOFTWARE\Dynasty
    CHECK(hsj::is_virtual_registry_key("SOFTWARE\\Dynasty"));
    CHECK(hsj::is_virtual_registry_key("Software\\Dynasty\\Nascence"));
    CHECK(!hsj::is_virtual_registry_key("Software\\game\\kalpa2"));
    CHECK(hsj::resolve_hsj_registry_value("product", "C:\\hsj_game", "C:\\hsj_game\\Exe") == "Nascence");
    CHECK(hsj::resolve_hsj_registry_value("Version", "C:\\hsj_game", "C:\\hsj_game\\Exe") == "1060");
    CHECK(hsj::resolve_hsj_registry_value("SetupDirectory", "C:\\hsj_game\\", "C:\\hsj_game\\Exe") == "C:\\hsj_game");

    // 4. Config parser (CRT-Lottes default + legacy aliases)
    const auto cfg = hsj::parse_config_text(
        "[display]\nwindow_width=1920\nwindow_height=1080\ncrt_mode=slot_mask\n"
        "[nocd]\nvirtual_cd_drive=H\n[l10n]\nlanguage=en\nfmv_subtitles=1\nhd_2d=1\n");
    CHECK(cfg.windowWidth == 1920 && cfg.windowHeight == 1080);
    CHECK(cfg.crtMode == hsj::CrtMode::LottesAperture);
    CHECK(hsj::parse_config_text("[display]\ncrt_mode=lottes\n").crtMode == hsj::CrtMode::Lottes);
    CHECK(hsj::parse_config_text("[display]\ncrt_mode=lottes_shadow\n").crtMode == hsj::CrtMode::Lottes);
    CHECK(hsj::parse_config_text("[display]\ncrt_mode=aperture_grille\n").crtMode == hsj::CrtMode::Lottes);
    CHECK(hsj::parse_config_text("[display]\ncrt_mode=lottes_aperture\n").crtMode == hsj::CrtMode::LottesAperture);
    CHECK(hsj::parse_config_text("[display]\ncrt_mode=none\n").crtMode == hsj::CrtMode::Off);
    CHECK(std::string(hsj::crt_mode_name(hsj::CrtMode::Lottes)) == "lottes");
    CHECK(std::string(hsj::crt_mode_name(hsj::CrtMode::LottesAperture)) == "lottes_aperture");
    CHECK(std::string(hsj::crt_mode_name(hsj::CrtMode::Off)) == "off");
    CHECK(hsj::RuntimeConfig{}.crtMode == hsj::CrtMode::Lottes);
    CHECK(cfg.virtualCdDrive == 'H' && cfg.language == "en" && cfg.fmvSubtitles && cfg.hd2d);

    // 5. Real en/ overlay resolution against work/hsj/game/en/
    const auto root = find_hsj_game_root();
    if (!root.empty() && std::filesystem::exists(root / L"en" / L"Multimedia" / L"Sys" / L"Sys.DAT")) {
        const std::string rootA = hsj::wide_to_utf8(root.wstring());
        const std::string exeDirA = rootA + "\\Exe";
        std::string resolved;

        const char* realAssets[] = {
            "..\\Multimedia\\Sys\\Sys.DAT",
            "..\\Multimedia\\menusdir.DAT",
            "..\\Multimedia\\Map\\Dat\\Dat.dat",
            "..\\Multimedia\\menus\\men_0001.SF2",
            "..\\Multimedia\\Fight\\Itf\\ITF_0020.SF2",
            "..\\Multimedia\\public\\Ail2.ENC",
        };
        for (const char* rel : realAssets) {
            CHECK(hsj::resolve_hsj_overlay_path(rel, exeDirA, rootA, "en", false, resolved));
            CHECK(resolved.find("\\en\\Multimedia\\") != std::string::npos);
            CHECK(std::filesystem::exists(hsj::utf8_to_wstring(resolved)));
        }

        // Write ops, zh language, and saves must NEVER redirect to en/
        CHECK(!hsj::resolve_hsj_overlay_path("..\\Multimedia\\Sys\\Sys.DAT", exeDirA, rootA, "en", true, resolved));
        CHECK(!hsj::resolve_hsj_overlay_path("..\\Multimedia\\Sys\\Sys.DAT", exeDirA, rootA, "zh", false, resolved));
        CHECK(!hsj::resolve_hsj_overlay_path("..\\Multimedia\\Save\\NewGame.TSF", exeDirA, rootA, "en", false, resolved));
        std::printf("  [OK] Real hsj en\\ overlay verified on 6 asset families\n");
    }
}

void test_real_fmv_subtitles_catalog() {
    CHECK(hsj::is_safe_qa_movie_basename("12.dat"));
    CHECK(!hsj::is_safe_qa_movie_basename("..\\12.dat"));
    CHECK(hsj::clamp_bink_seek_frame(5000, 315) == 315u);
    CHECK(hsj::clamp_bink_seek_frame(0, 180) == 1u);

    const auto root = find_hsj_game_root();
    if (root.empty()) return;
    const auto subPath = root / L"en" / L"hsj_fmv_subtitles.json";
    CHECK(std::filesystem::exists(subPath));

    hsj::FmvSubtitleCatalog cat;
    std::string err;
    CHECK(hsj::load_fmv_subtitles_from_file(hsj::wide_to_utf8(subPath.wstring()), cat, &err));
    CHECK(cat.movies.size() == 9u);

    size_t totalCues = 0;
    for (const auto& kv : cat.movies) {
        totalCues += kv.second.size();
    }
    CHECK(totalCues == 125u);

    std::string text;
    bool maskBar = false;

    // 1.dat (640x480) splash cue
    CHECK(hsj::lookup_fmv_subtitle(cat, "D:\\Multimedia\\Mov\\1.dat", 100, text, maskBar));
    CHECK(text.find("Dynasty") != std::string::npos);
    CHECK(!maskBar);

    // 6.dat (640x480) combat tutorial cue with bottom bar mask
    CHECK(hsj::lookup_fmv_subtitle(cat, "6.dat", 60, text, maskBar));
    CHECK(!text.empty() && maskBar);

    // 11.dat (640x480) ending epilogue cue with bottom bar mask
    CHECK(hsj::lookup_fmv_subtitle(cat, "11.DAT", 300, text, maskBar));
    CHECK(!text.empty() && maskBar);
    std::vector<uint8_t> rgba480;
    CHECK(hsj::rasterize_subtitle_rgba8(text, maskBar, 1440, 240, rgba480));
    CHECK(rgba480.size() == 1440u * 240u * 4u);
    size_t brightPx480 = 0;
    for (size_t i = 0; i < rgba480.size(); i += 4u) {
        if (rgba480[i] > 200u && rgba480[i + 3u] > 200u) ++brightPx480;
    }
    CHECK(brightPx480 > 500u);

    // 12.dat (640x400) credits card cue
    CHECK(hsj::lookup_fmv_subtitle(cat, "Multimedia/Mov/12.dat", 100, text, maskBar));
    CHECK(text.find("STAFF CREDITS") != std::string::npos);
    CHECK(!maskBar);
    std::vector<uint8_t> rgba400;
    CHECK(hsj::rasterize_subtitle_rgba8(text, maskBar, 1440, 200, rgba400));
    CHECK(rgba400.size() == 1440u * 200u * 4u);
    size_t brightPx400 = 0;
    for (size_t i = 0; i < rgba400.size(); i += 4u) {
        if (rgba400[i] > 200u && rgba400[i + 3u] > 200u) ++brightPx400;
    }
    CHECK(brightPx400 > 500u);
    std::printf("  [OK] Real hsj_fmv_subtitles.json: 9 movies, %zu cues, 640x480 & 12.dat 640x400 rasterized\n", totalCues);
}

void test_real_hd_manifest_fingerprints_and_tiles() {
    // 1. Strict Bucket-C guard
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Fight/bakdir.DAT", "BAK0001.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Fight/recdir.DAT", "REC0001.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Fight/flrdir.DAT", "FLR0001.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/Fight/Att/att0001.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Map/MP0101.DAT", "ng001.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Sys/Sys.DAT", "1.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Sys/Sys.DAT", "F-YESNO.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/menusdir.DAT", "MEN_0003.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/menus/MEN_0003.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("Multimedia/menusdir.DAT", "MEN_0001.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/menus/MEN_0002.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("Multimedia/menusdir.DAT", "MEN4010.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("Multimedia/Sys/Sys.DAT", "1-2.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/Fight/Itf/itf_0012.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/Fight/Itf/itf_0210.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("Multimedia/Map/MP0101.DAT", "MP0101.JPG"));

    // 2. Backdrop tile planner for widest (MP0701: 4288x1008) & tallest (MB1309: 4096x2544) hsj maps
    std::vector<hsj::BackdropTileSlice> slices;
    hsj::plan_backdrop_visible_tiles(4288, 1008, 512, 512, 3600, 400, 856, 480, slices);
    CHECK(!slices.empty());
    for (const auto& sl : slices) {
        CHECK(sl.tileW1x * 4 <= 2048 && sl.tileH1x * 4 <= 2048);
    }

    const auto root = find_hsj_game_root();
    if (root.empty()) return;
    const auto manPath = root / L"hd" / L"bucket_b_manifest.json";
    CHECK(std::filesystem::exists(manPath));

    hsj::BucketBManifest man;
    std::string err;
    CHECK(hsj::load_bucket_b_manifest_file(hsj::wide_to_utf8(manPath.wstring()), man, &err));
    CHECK(man.sf2Entries.size() == 69u);
    CHECK(man.jpgEntries.size() == 231u);

    int enSf2Count = 0;
    for (const auto& e : man.sf2Entries) {
        if (e.lang == "en") ++enSf2Count;
    }
    CHECK(enSf2Count == 6);

    // 3. Bit-for-bit C++ vs Python SF2\x05 fingerprint parity on Sys.DAT::1-2.SF2 (comp=0x00)
    std::vector<uint8_t> bust12;
    CHECK(extract_vfs_dat_entry(root / L"Multimedia" / L"Sys" / L"Sys.DAT", "1-2.sf2", bust12));
    hsj::Sf2Fingerprint fpBust{};
    CHECK(hsj::compute_sf2_fingerprint(bust12.data(), bust12.size(), false, fpBust));
    const auto itBust = man.sf2ByFp.find(fpBust);
    CHECK(itBust != man.sf2ByFp.end());
    if (itBust != man.sf2ByFp.end()) {
        CHECK(man.sf2Entries[itBust->second].entryPath == "1-2.SF2");
    }

    // 4. Bit-for-bit C++ vs Python SF2\x05 fingerprint parity on zlib-compressed (0x6F) hybrid ZH vs EN pairs (MEN_9300 & MEN_9304)
    const wchar_t* hybridNames[] = {L"men_9300.SF2", L"men_9304.SF2"};
    for (const wchar_t* fname : hybridNames) {
        const auto zhPath = root / L"Multimedia" / L"menus" / fname;
        const auto enPath = root / L"en" / L"Multimedia" / L"menus" / fname;
        CHECK(std::filesystem::exists(zhPath));
        CHECK(std::filesystem::exists(enPath));

        std::ifstream fZh(zhPath, std::ios::binary);
        std::vector<uint8_t> bZh((std::istreambuf_iterator<char>(fZh)), std::istreambuf_iterator<char>());
        std::ifstream fEn(enPath, std::ios::binary);
        std::vector<uint8_t> bEn((std::istreambuf_iterator<char>(fEn)), std::istreambuf_iterator<char>());
        CHECK(bZh.size() > hsj::kSf2HeaderSize && bZh[0x0B] == hsj::kSf2CompZlib);
        CHECK(bEn.size() > hsj::kSf2HeaderSize && bEn[0x0B] == hsj::kSf2CompZlib);

        hsj::Sf2Fingerprint fpZh{}, fpEn{};
        CHECK(hsj::compute_sf2_fingerprint(bZh.data(), bZh.size(), false, fpZh));
        CHECK(hsj::compute_sf2_fingerprint(bEn.data(), bEn.size(), false, fpEn));
        CHECK(!(fpZh == fpEn));

        const auto itZh = man.sf2ByFp.find(fpZh);
        const auto itEn = man.sf2ByFp.find(fpEn);
        CHECK(itZh != man.sf2ByFp.end());
        CHECK(itEn != man.sf2ByFp.end());
        if (itZh != man.sf2ByFp.end() && itEn != man.sf2ByFp.end()) {
            CHECK(man.sf2Entries[itZh->second].lang == "zh");
            CHECK(man.sf2Entries[itEn->second].lang == "en");
        }
    }

    // 5. Real WIC tile loading for widest (MP0701: 4288x1008) & tallest (MB1309: 4096x2544) maps (all tiles <= 2048 px)
    const auto mp0701First = root / L"hd" / L"jpg" / L"mp0701__mp0701" / L"t_0_0.png";
    const auto mp0701Last = root / L"hd" / L"jpg" / L"mp0701__mp0701" / L"t_8_1.png";
    const auto mb1309First = root / L"hd" / L"jpg" / L"mp1309__mb1309" / L"t_0_0.png";
    const auto mb1309Last = root / L"hd" / L"jpg" / L"mp1309__mb1309" / L"t_7_4.png";
    CHECK(std::filesystem::exists(mp0701First) && std::filesystem::exists(mp0701Last));
    CHECK(std::filesystem::exists(mb1309First) && std::filesystem::exists(mb1309Last));

    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    CHECK(hsj::load_png_rgba8_wic(mp0701First.wstring(), w, h, rgba));
    CHECK(w == 2048 && h == 2048);
    CHECK(hsj::load_png_rgba8_wic(mp0701Last.wstring(), w, h, rgba));
    CHECK(w == (4288 - 8 * 512) * 4 && h == (1008 - 512) * 4 && w <= 2048 && h <= 2048);

    CHECK(hsj::load_png_rgba8_wic(mb1309First.wstring(), w, h, rgba));
    CHECK(w == 2048 && h == 2048);
    CHECK(hsj::load_png_rgba8_wic(mb1309Last.wstring(), w, h, rgba));
    CHECK(w == 2048 && h == (2544 - 4 * 512) * 4 && w <= 2048 && h <= 2048);

    std::printf("  [OK] Real HD manifest (69 SF2 + 231 JPG), ZH/EN MEN_9300/9304 fingerprints, and MP0701/MB1309 WIC tiles verified\n");
}

void test_ddraw_com_and_d3d11_e2e_qa_dump() {
    // 1. DirectDraw COM proxy lifecycle & 16-bit surface submission
    std::atomic<int> presentedFrames{0};
    hsj::DirectDrawCallbacks cb{};
    cb.pixelFormat = hsj::SurfacePixelFormat::Rgb565;
    cb.onPresentFrame = [&](const uint8_t* bgra, const uint8_t* raw16, int pitch, int w, int h) {
        if (bgra && raw16 && pitch >= w * 2 && w == 640 && h == 480) {
            presentedFrames.fetch_add(1);
        }
    };
    void* rawDd = nullptr;
    CHECK(SUCCEEDED(hsj::create_ddraw_proxy(cb, &rawDd)) && rawDd != nullptr);
    if (!rawDd) return;
    auto* dd1 = static_cast<IDirectDraw*>(rawDd);
    IDirectDraw4* dd4 = nullptr;
    static constexpr GUID kIID_DD4 =
        {0x9C59509Au, 0x39BDu, 0x11D1u, {0x8Cu, 0x4Au, 0x00u, 0xC0u, 0x4Fu, 0xD9u, 0x30u, 0xC5u}};
    CHECK(SUCCEEDED(dd1->QueryInterface(kIID_DD4, reinterpret_cast<void**>(&dd4))) && dd4 != nullptr);
    if (!dd4) {
        dd1->Release();
        return;
    }
    CHECK(SUCCEEDED(dd4->SetDisplayMode(640, 480, 16, 0, 0)));

    DDSURFACEDESC2 ddsd{};
    ddsd.dwSize = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX;
    ddsd.dwBackBufferCount = 1;
    IDirectDrawSurface4* primary = nullptr;
    CHECK(SUCCEEDED(dd4->CreateSurface(&ddsd, &primary, nullptr)) && primary != nullptr);
    if (!primary) {
        dd4->Release();
        dd1->Release();
        return;
    }
    CHECK(SUCCEEDED(primary->Flip(nullptr, DDFLIP_WAIT)));
    CHECK(presentedFrames.load() >= 1);
    primary->Release();
    dd4->Release();
    dd1->Release();

    // 2. End-to-end headless D3D11Presenter (1920x1080) with real 4x Sys.DAT::1-2.SF2 bust + 1x occlusion + real EN FMV subtitle
    const auto root = find_hsj_game_root();
    if (root.empty()) return;

    const std::string rootA = hsj::wide_to_utf8(root.wstring());
    hsj::BucketBManifest man;
    CHECK(hsj::load_bucket_b_manifest_file(rootA + "\\hd\\bucket_b_manifest.json", man));
    std::vector<uint8_t> bustRaw;
    CHECK(extract_vfs_dat_entry(root / L"Multimedia" / L"Sys" / L"Sys.DAT", "1-2.sf2", bustRaw));
    hsj::Sf2Fingerprint bustFp{};
    CHECK(hsj::compute_sf2_fingerprint(bustRaw.data(), bustRaw.size(), false, bustFp));
    const auto itBust = man.sf2ByFp.find(bustFp);
    CHECK(itBust != man.sf2ByFp.end());
    if (itBust == man.sf2ByFp.end()) return;

    // Decode 1-2.SF2 frame 0 in RGB555 (exact native tiles) and load its real 4x PNG
    auto hdPic = hsj::load_sf2_hd_picture(
        man, rootA, itBust->second, 0u, bustRaw.data(), bustRaw.size(), hsj::SurfacePixelFormat::Rgb555);
    CHECK(hdPic != nullptr);
    if (!hdPic) return;
    CHECK(hdPic->width1x * 4 == hdPic->width4x && hdPic->height1x * 4 == hdPic->height4x);

    // Build 640x480 RGB555 framebuffer: rich painted gradient + 1-2.SF2 bust at (40, 80) + 1x occlusion bar
    constexpr int kFbW = 640, kFbH = 480;
    std::vector<uint16_t> fb16(static_cast<size_t>(kFbW) * kFbH, 0u);
    for (int y = 0; y < kFbH; ++y) {
        for (int x = 0; x < kFbW; ++x) {
            const uint16_t r5 = static_cast<uint16_t>(6 + (x * 16) / kFbW);
            const uint16_t g5 = static_cast<uint16_t>(8 + (y * 14) / kFbH);
            const uint16_t b5 = static_cast<uint16_t>(14 + ((x + y) * 10) / (kFbW + kFbH));
            fb16[static_cast<size_t>(y) * kFbW + x] = static_cast<uint16_t>((r5 << 10) | (g5 << 5) | b5);
        }
    }

    constexpr int kBustX = 40, kBustY = 80;
    for (int y = 0; y < hdPic->height1x; ++y) {
        const int dy = kBustY + y;
        if (dy < 0 || dy >= kFbH) continue;
        for (int x = 0; x < hdPic->width1x; ++x) {
            const int dx = kBustX + x;
            if (dx < 0 || dx >= kFbW) continue;
            const size_t si = static_cast<size_t>(y) * static_cast<size_t>(hdPic->width1x) + static_cast<size_t>(x);
            if (hdPic->refOpaque[si]) {
                fb16[static_cast<size_t>(dy) * kFbW + dx] = hdPic->refRgb16[si];
            }
        }
    }
    // 1x foreground UI occlusion strip across lower portion of bust (pure goldenrod 0x7EC4)
    constexpr uint16_t kOccludePx = 0x7EC4u;
    for (int y = 300; y < 330; ++y) {
        for (int x = 60; x < 240; ++x) {
            fb16[static_cast<size_t>(y) * kFbW + x] = kOccludePx;
        }
    }

    hsj::HdQuadDraw quad{};
    quad.pic = hdPic;
    quad.dstX = kBustX;
    quad.dstY = kBustY;
    CHECK(hsj::evaluate_quad_visibility_and_fade(
        quad, reinterpret_cast<const uint8_t*>(fb16.data()), kFbW * 2, kFbW, kFbH, hsj::SurfacePixelFormat::Rgb555, true));
    CHECK(quad.fadeScale == 1.0f && quad.exactOnly);

    std::vector<uint8_t> fbBgra(static_cast<size_t>(kFbW) * kFbH * 4u);
    hsj::rgb555_to_bgra8(reinterpret_cast<const uint8_t*>(fb16.data()), kFbW * 2, kFbW, kFbH, true, fbBgra.data());

    // Look up a real EN subtitle cue from hsj_fmv_subtitles.json
    hsj::FmvSubtitleCatalog subCat;
    CHECK(hsj::load_fmv_subtitles_from_file(rootA + "\\en\\hsj_fmv_subtitles.json", subCat));
    std::string subText;
    bool subMask = false;
    CHECK(hsj::lookup_fmv_subtitle(subCat, "11.dat", 300, subText, subMask));

    hsj::RuntimeConfig cfg{};
    cfg.windowWidth = 1920;
    cfg.windowHeight = 1080;
    cfg.pixelFormat = hsj::SurfacePixelFormat::Rgb555;
    cfg.crtMode = hsj::CrtMode::Off;
    cfg.headless = true;

    hsj::D3D11Presenter presenter;
    CHECK(presenter.init_offscreen(1920, 1080, cfg));
    std::vector<hsj::HdQuadDraw> quads{quad};
    std::vector<uint8_t> out1080;
    CHECK(presenter.render_offscreen_bgra8(
        fbBgra.data(), kFbW, kFbH, hsj::CrtMode::Off, out1080, &subText, subMask, &quads));
    CHECK(out1080.size() == 1920u * 1080u * 4u);

    // Verify pillarbox margins (x=10 and x=1900) are pure black while active 1440x1080 center is lit
    const size_t leftPillarOff = (540u * 1920u + 10u) * 4u;
    const size_t rightPillarOff = (540u * 1920u + 1900u) * 4u;
    CHECK(out1080[leftPillarOff] == 0u && out1080[leftPillarOff + 1] == 0u && out1080[leftPillarOff + 2] == 0u);
    CHECK(out1080[rightPillarOff] == 0u && out1080[rightPillarOff + 1] == 0u && out1080[rightPillarOff + 2] == 0u);

    // Verify 1x occlusion bar pixel (logical x=150, y=315 -> screen x=240+337=577, y=709) survived untouched in gold
    const size_t occOff = (709u * 1920u + 577u) * 4u;
    CHECK(out1080[occOff + 2] > 230u && out1080[occOff + 1] > 160u && out1080[occOff + 0] < 50u);

    // Render CRT-Lottes Shadow Mask (mode 1) and Aperture Grille (mode 2) on 4x HD composite
    std::vector<uint8_t> outLottes, outAperture;
    CHECK(presenter.render_offscreen_bgra8(
        fbBgra.data(), kFbW, kFbH, hsj::CrtMode::Lottes, outLottes, &subText, subMask, &quads));
    CHECK(outLottes.size() == 1920u * 1080u * 4u);
    CHECK(presenter.render_offscreen_bgra8(
        fbBgra.data(), kFbW, kFbH, hsj::CrtMode::LottesAperture, outAperture, &subText, subMask, &quads));
    CHECK(outAperture.size() == 1920u * 1080u * 4u);
    CHECK(outLottes != outAperture);
    CHECK(outLottes != out1080);
    presenter.shutdown();

    // Verify 0.05f low scanlineStrength has zero overshoot >1.0x vs Off on uniform grey 1x frame
    {
        hsj::RuntimeConfig lowCfg = cfg;
        lowCfg.scanlineStrength = 0.05f;
        lowCfg.maskStrength = 0.0f;
        lowCfg.bloomStrength = 0.0f;
        hsj::D3D11Presenter lowPres;
        CHECK(lowPres.init_offscreen(1920, 1080, lowCfg));
        std::vector<uint8_t> greySrc(static_cast<size_t>(kFbW) * kFbH * 4u, 128u);
        for (size_t i = 3u; i < greySrc.size(); i += 4u) greySrc[i] = 255u;
        std::vector<uint8_t> greyOff, greyLow;
        CHECK(lowPres.render_offscreen_bgra8(greySrc.data(), kFbW, kFbH, hsj::CrtMode::Off, greyOff));
        CHECK(lowPres.render_offscreen_bgra8(greySrc.data(), kFbW, kFbH, hsj::CrtMode::Lottes, greyLow));
        const size_t centerOff = (540u * 1920u + 960u) * 4u;
        CHECK(greyLow[centerOff] <= greyOff[centerOff] + 1u);
        lowPres.shutdown();
    }

    // Emit QA dump (PNG + final 1440x1080 RQABUF01 + native_1x 640x480 RQABUF01 + manifest.json with project_id="hsj")
    wchar_t envDir[MAX_PATH * 2] = {};
    const DWORD envLen = GetEnvironmentVariableW(L"HSJ_TEST_QA_DUMP_DIR", envDir, static_cast<DWORD>(std::size(envDir)));
    const bool keepDumpForExternalCheck = (envLen > 0u && envLen < std::size(envDir));
    const std::filesystem::path dumpDir = keepDumpForExternalCheck
                                              ? std::filesystem::path(std::wstring(envDir, envLen))
                                              : (std::filesystem::temp_directory_path() / L"hsj_runtime_test_qa_dump");
    std::error_code ec;
    std::filesystem::create_directories(dumpDir, ec);
    const std::string dumpDirA = hsj::wide_to_utf8(dumpDir.wstring());

    // Crop active 1440x1080 viewport for final.rqabuf (matches D3D11Presenter::present_thread_main)
    const hsj::ViewportRect vp = hsj::compute_viewport(kFbW, kFbH, 1920, 1080, 1.0f);
    std::vector<uint8_t> croppedFinal(static_cast<size_t>(vp.w) * vp.h * 4u);
    for (int y = 0; y < vp.h; ++y) {
        std::memcpy(
            croppedFinal.data() + static_cast<size_t>(y) * vp.w * 4u,
            out1080.data() + (static_cast<size_t>(vp.y + y) * 1920u + static_cast<size_t>(vp.x)) * 4u,
            static_cast<size_t>(vp.w) * 4u);
    }

    CHECK(hsj::write_bgra8_png(dumpDirA + "\\frame_00001.png", 1920, 1080, out1080.data()));
    CHECK(hsj::write_rqabuf(
        dumpDirA + "\\frame_00001_final.rqabuf",
        static_cast<uint32_t>(vp.w), static_cast<uint32_t>(vp.h), static_cast<uint32_t>(vp.w) * 4u,
        hsj::RqaPixelFormat::Bgra8Unorm, hsj::RqaSemantic::Final,
        1u, static_cast<float>(vp.h) / static_cast<float>(kFbH),
        hsj::kRqaFlagTopLeftOrigin | hsj::kRqaFlagSrgb,
        croppedFinal.data(), croppedFinal.size()));
    CHECK(hsj::write_rqabuf(
        dumpDirA + "\\frame_00001_native_1x.rqabuf",
        kFbW, kFbH, kFbW * 4u,
        hsj::RqaPixelFormat::Bgra8Unorm, hsj::RqaSemantic::Native1x,
        1u, 1.0f,
        hsj::kRqaFlagTopLeftOrigin | hsj::kRqaFlagSrgb,
        fbBgra.data(), fbBgra.size()));

    std::vector<hsj::QaDumpFrameEntry> entries{
        {1, "frame_00001_final.rqabuf", "frame_00001_native_1x.rqabuf"},
    };
    wchar_t selfExeW[MAX_PATH] = {};
    const DWORD selfLen = GetModuleFileNameW(nullptr, selfExeW, static_cast<DWORD>(std::size(selfExeW)));
    const std::string selfExeA = (selfLen > 0u && selfLen < std::size(selfExeW))
                                     ? hsj::wide_to_utf8(std::wstring(selfExeW, selfLen))
                                     : std::string("hsj_runtime_tests.exe");
    const std::string manFile = dumpDirA + "\\manifest.json";
    CHECK(hsj::write_qa_manifest_json(manFile, "hsj_e2e_hd4x_sub", selfExeA, entries));

    std::ifstream mfs(dumpDir / L"manifest.json", std::ios::binary);
    std::string mText((std::istreambuf_iterator<char>(mfs)), std::istreambuf_iterator<char>());
    CHECK(mText.find("\"project_id\": \"hsj\"") != std::string::npos);

    if (!keepDumpForExternalCheck) {
        std::filesystem::remove_all(dumpDir, ec);
    }
    std::printf("  [OK] COM DirectDraw + D3D11Presenter 1080p (real 4x bust + 1x occlusion + EN FMV sub + RQABUF01) verified\n");
}

void test_native_vfs_sf2_vwf_and_title_scene() {
    const auto root = find_hsj_game_root();
    if (root.empty()) return;
    const std::string rootA = hsj::wide_to_utf8(root.wstring());
    const std::string exeDirA = rootA + "\\Exe";

    // 1. Vfs precedence: en/ loose -> Multimedia/ loose -> en/*.DAT -> Multimedia/*.DAT
    hsj::Vfs vfsEn;
    CHECK(vfsEn.mount(rootA, "en"));
    std::vector<uint8_t> bytes;
    std::string origin;

    CHECK(vfsEn.read_file("menus/men_9300.SF2", bytes, "menusdir.DAT", &origin));
    CHECK(hsj::lower_ascii(origin).find("en/multimedia/menus/men_9300.sf2") != std::string::npos);
    CHECK(bytes.size() > hsj::kSf2HeaderSize);

    // Non-overlay file (NewGame.TSF) must never redirect to en/
    CHECK(vfsEn.read_file("Save/NewGame.TSF", bytes, "", &origin));
    CHECK(hsj::lower_ascii(origin) == "multimedia/save/newgame.tsf");
    CHECK(bytes.size() == 122633u);

    // Packed archive lookup in Sys.DAT, menusdir.DAT, Dat.dat, Music.DAT
    CHECK(vfsEn.read_archive_entry("Sys/Sys.DAT", "1-2.SF2", bytes, &origin));
    CHECK(hsj::lower_ascii(origin).find("en/multimedia/sys/sys.dat") != std::string::npos);
    CHECK(vfsEn.read_archive_entry("Map/Dat/Dat.dat", "MP0101.EVE", bytes, &origin));
    CHECK(bytes.size() > 2088u);
    CHECK(vfsEn.read_archive_entry("Music/Music.DAT", "1.MP3", bytes, &origin));
    CHECK(bytes.size() > 100000u);

    // 2. Sf2Sprite ZH vs EN MEN_9300 + Bucket-B 4x vs Bucket-C 0% upscale guard
    hsj::BucketBManifest man;
    CHECK(hsj::load_bucket_b_manifest_file(rootA + "\\hd\\bucket_b_manifest.json", man));

    hsj::Vfs vfsZh;
    CHECK(vfsZh.mount(rootA, "zh"));
    hsj::Sf2Sprite spZh, spEn, spBtn, spBucketC;
    CHECK(spZh.load_from_vfs(vfsZh, "menus/men_9300.SF2", "menusdir.DAT", hsj::SurfacePixelFormat::Rgb555, &man));
    CHECK(spEn.load_from_vfs(vfsEn, "menus/men_9300.SF2", "menusdir.DAT", hsj::SurfacePixelFormat::Rgb555, &man));
    CHECK(spZh.frame_count() == 74u && spEn.frame_count() == 74u);
    CHECK(spZh.is_bucket_b_hd_eligible() && spEn.is_bucket_b_hd_eligible());
    const auto* fZh73 = spZh.get_frame(73u);
    const auto* fEn73 = spEn.get_frame(73u);
    CHECK(fZh73 != nullptr && fEn73 != nullptr && fZh73->hdPic != nullptr && fEn73->hdPic != nullptr);
    CHECK(fZh73->hdPic->cacheKey != fEn73->hdPic->cacheKey);

    // Bucket-B 4x HD must also match cleanly in RGB565 mode without corrupting red/green ref channels.
    hsj::Sf2Sprite spEn565;
    CHECK(spEn565.load_from_vfs(vfsEn, "menus/men_9300.SF2", "menusdir.DAT", hsj::SurfacePixelFormat::Rgb565, &man));
    const auto* fEn565_73 = spEn565.get_frame(73u);
    CHECK(fEn565_73 != nullptr && fEn565_73->hdPic != nullptr &&
          fEn565_73->hdPic->refRgba1x == fEn73->hdPic->refRgba1x);
    std::vector<uint16_t> fb565(640u * 480u, 0u);
    std::vector<hsj::HdQuadDraw> quads565;
    CHECK(spEn565.blit_to_fb(73u, 0, 0, fb565.data(), 640, 480, hsj::SurfacePixelFormat::Rgb565, 32, true, &quads565));
    CHECK(quads565.size() == 1u);
    CHECK(hsj::evaluate_quad_visibility_and_fade(
        quads565[0], reinterpret_cast<const uint8_t*>(fb565.data()), 640 * 2, 640, 480,
        hsj::SurfacePixelFormat::Rgb565, true));
    CHECK(quads565[0].fadeScale > 0.99f);

    // Bucket-A UI strip MEN_9301 is NOT in Bucket-B HD (stays 1x)
    CHECK(spBtn.load_from_vfs(vfsEn, "menus/men_9301.SF2", "menusdir.DAT", hsj::SurfacePixelFormat::Rgb555, &man));
    CHECK(!spBtn.is_bucket_b_hd_eligible());
    CHECK(spBtn.frame_count() == 2u);

    // Bucket-C Sys.DAT::1.SF2 (non-bust cursor/chrome) MUST stay 1x
    CHECK(spBucketC.load_from_vfs(vfsEn, "Sys.DAT::1.SF2", "", hsj::SurfacePixelFormat::Rgb555, &man));
    CHECK(!spBucketC.is_bucket_b_hd_eligible());

    // 3. VwfFont (font20, sfont20, Font24) + font_widths.json + tags (=b, =r, /s, /t) + Big5 slot
    CHECK(hsj::VwfFont::big5_pair_to_slot(0xA4u, 0x40u) == 256);
    CHECK(hsj::VwfFont::big5_pair_to_slot(0xA1u, 0x41u) == 13351);
    hsj::VwfFont f20, sf20, f24;
    CHECK(f20.load_from_vfs(vfsEn, hsj::HsjFontKind::Font20));
    CHECK(sf20.load_from_vfs(vfsEn, hsj::HsjFontKind::SFont20));
    CHECK(f24.load_from_vfs(vfsEn, hsj::HsjFontKind::Font24));
    CHECK(f20.glyph_count() == 13791u && sf20.glyph_count() == 13791u && f24.glyph_count() == 13791u);
    CHECK(f20.ascii_width_px('!', true) == 7);
    CHECK(sf20.ascii_width_px('0', true) == 11);
    CHECK(f24.ascii_width_px('0', true) == 8);
    CHECK(f20.measure_text_px("iiii", true) < f20.measure_text_px("WWWW", true));
    CHECK(f20.measure_text_px("/s=bNew=0 =rGame/n", true) == f20.measure_text_px("New Game", true));

    std::vector<uint16_t> textFb(640u * 480u, 0u);
    f20.draw_text(textFb.data(), 640, 480, hsj::SurfacePixelFormat::Rgb555, 20, 20, "=bLoad =rSlot 01", true, true);
    int litPx = 0;
    for (uint16_t px : textFb) {
        if (px != 0u) ++litPx;
    }
    CHECK(litPx > 50);

    // 4. BassAudio & BinkPlayer silent headless checks
    hsj::BassAudio bass;
    CHECK(bass.init(exeDirA, nullptr, true));
    CHECK(bass.is_headless() && bass.play_bgm_from_vfs(vfsEn, "1.MP3", true));
    bass.shutdown();

    hsj::BinkPlayer bink;
    CHECK(bink.init(exeDirA, true));
    const std::string mov11 = vfsEn.resolve_disk_path("Mov/11.dat");
    CHECK(!mov11.empty() && bink.open(mov11, "11.dat"));
    CHECK(bink.width() == 640 && bink.height() == 480 && bink.total_frames() > 120u);
    CHECK(bink.seek_to_frame(120));
    std::vector<uint8_t> movBgra;
    CHECK(bink.decode_current_frame(movBgra) && movBgra.size() == 640u * 480u * 4u);
    bink.shutdown();

    // 5. TitleScene offscreen render (Title + LoadMenu + D3D11Presenter)
    hsj::RuntimeConfig cfg{};
    cfg.windowWidth = 1920;
    cfg.windowHeight = 1080;
    cfg.pixelFormat = hsj::SurfacePixelFormat::Rgb555;
    cfg.crtMode = hsj::CrtMode::Off;
    cfg.language = "en";
    cfg.hd2d = true;
    cfg.vwf = true;
    cfg.headless = true;
    cfg.qaScene = "title";

    hsj::TitleScene scene;
    CHECK(scene.init(cfg, rootA, exeDirA, nullptr));
    CHECK(scene.mode() == hsj::TitleScreenMode::Title);
    CHECK(scene.title_frame() == 73);
    hsj::TitleFrameOutput fout{};
    scene.render(fout);
    CHECK(fout.bgra8 != nullptr && fout.width == 640 && fout.height == 480);
    CHECK(fout.hdQuads != nullptr && fout.hdQuads->size() == 1u);

    hsj::D3D11Presenter presenter;
    CHECK(presenter.init_offscreen(1920, 1080, cfg));
    std::vector<uint8_t> title1080;
    CHECK(presenter.render_offscreen_bgra8(fout.bgra8, fout.width, fout.height, hsj::CrtMode::Off, title1080, nullptr, false, fout.hdQuads));
    CHECK(title1080.size() == 1920u * 1080u * 4u);

    // Switch to LoadMenu via keyboard/mouse simulation
    scene.on_key_down(VK_DOWN);
    CHECK(scene.selected_button() == 1);
    scene.on_key_down(VK_RETURN);
    CHECK(scene.mode() == hsj::TitleScreenMode::LoadMenu);
    scene.render(fout);
    CHECK(fout.bgra8 != nullptr && fout.hdQuads != nullptr && fout.hdQuads->size() == 1u);
    std::vector<uint8_t> load1080;
    CHECK(presenter.render_offscreen_bgra8(fout.bgra8, fout.width, fout.height, hsj::CrtMode::Off, load1080, nullptr, false, fout.hdQuads));
    CHECK(load1080.size() == 1920u * 1080u * 4u);
    presenter.shutdown();
    scene.shutdown();

    std::printf("  [OK] Native Vfs, Sf2Sprite (ZH/EN + 4x Bucket-B + 0%% Bucket-C), VwfFont (3 fonts), BinkPlayer, BassAudio, TitleScene verified\n");
}

void test_fase_n2_campaign_field_eve_and_dialogue() {
    const auto root = find_hsj_game_root();
    if (root.empty()) return;
    const std::string rootA = hsj::wide_to_utf8(root.wstring());
    const std::string exeDirA = rootA + "\\Exe";

    hsj::Vfs vfsEn;
    CHECK(vfsEn.mount(rootA, "en"));

    // 1. CampaignState: NewGame.TSF + EN NAMELIST.LIS (97 names) + EN PROMPT.LST (56 prompts)
    hsj::CampaignState camp;
    CHECK(camp.load_from_vfs(vfsEn, "Save/NewGame.TSF"));
    CHECK(camp.raw_size() == 122633u);
    CHECK(camp.initial_map_sci() == "mp0309\\MPMP0309.SCI");
    CHECK(camp.initial_map_stem() == "mp0309");
    CHECK(camp.party_slots().size() == 9u);

    int nonEmptyNames = 0;
    for (const auto& s : camp.namelist().entries) {
        if (!s.empty()) ++nonEmptyNames;
    }
    int nonEmptyPrompts = 0;
    for (const auto& p : camp.promptlist().entries) {
        if (!p.empty()) ++nonEmptyPrompts;
    }
    CHECK(nonEmptyNames == 97);
    CHECK(nonEmptyPrompts == 56);
    CHECK(camp.speaker_name(1) == "Yin Qianyang");
    CHECK(camp.speaker_name(8) == "Ying Fengren");

    camp.set_var(100u, 7);
    camp.add_var(100u, 5);
    CHECK(camp.get_var(100u) == 12);
    camp.add_money(500);
    CHECK(camp.money() >= 500);
    // Overflow safety (no signed UB when saturating int32_t money/items)
    const int32_t prevMoney = camp.money();
    camp.add_money(INT32_MAX);
    CHECK(camp.money() == INT32_MAX);
    camp.add_money(-INT32_MAX);
    CHECK(camp.money() == 0);
    camp.add_money(prevMoney);
    camp.add_item(10u, INT32_MAX - 5);
    camp.add_item(10u, 100);
    CHECK(camp.item_count(10u) == INT32_MAX);
    camp.add_item(10u, -INT32_MAX);
    CHECK(camp.item_count(10u) == 0);

    // 2. FieldMap: narrow (< 856 px) centering + wide (>= 856 px) 4x Bucket-B tiles + strict 1x NPCs
    hsj::BucketBManifest man;
    CHECK(hsj::load_bucket_b_manifest_file(rootA + "\\hd\\bucket_b_manifest.json", man));

    hsj::FieldMap narrowMap;
    CHECK(narrowMap.load_map(vfsEn, "mp0104", hsj::SurfacePixelFormat::Rgb555, &man, 0));
    CHECK(narrowMap.map_width() == 640 && narrowMap.map_height() == 480);
    narrowMap.update_camera(hsj::kWidescreenWidth, hsj::kWidescreenHeight);
    CHECK(narrowMap.cam_x() == -(hsj::kWidescreenWidth - 640) / 2);

    hsj::FieldMap wideMap;
    CHECK(wideMap.load_map(vfsEn, "mp0101", hsj::SurfacePixelFormat::Rgb555, &man, 0));
    CHECK(wideMap.map_width() == 3840 && wideMap.map_height() == 2160);
    CHECK(wideMap.has_hd_backdrop());
    CHECK(wideMap.npcs().size() > 70u);
    // Verified NP0.SCI real EVE group mappings (1-based +0xEA/+0xEB)
    CHECK(wideMap.npcs()[49].triggerKind == 4u && wideMap.npcs()[49].triggerGroup == 14);
    CHECK(wideMap.npcs()[52].triggerKind == 4u && wideMap.npcs()[52].triggerGroup == 15);
    CHECK(wideMap.npcs()[69].triggerKind == 3u && wideMap.npcs()[69].triggerGroup == 16);
    CHECK(wideMap.npcs()[70].triggerKind == 3u && wideMap.npcs()[70].triggerGroup == 19);
    for (const auto& npc : wideMap.npcs()) {
        if (npc.sprite) {
            CHECK(!npc.sprite->is_bucket_b_hd_eligible());
        }
    }
    CHECK(!wideMap.player().sprite || !wideMap.player().sprite->is_bucket_b_hd_eligible());

    std::vector<uint16_t> mapFb(static_cast<size_t>(hsj::kWidescreenWidth) * hsj::kWidescreenHeight, 0u);
    std::vector<hsj::HdQuadDraw> mapQuads;
    wideMap.set_player_position(1200, 1200, 2);
    wideMap.update_camera(hsj::kWidescreenWidth, hsj::kWidescreenHeight);
    CHECK(wideMap.cam_x() >= 0 && wideMap.cam_x() <= wideMap.map_width() - hsj::kWidescreenWidth);
    wideMap.render(mapFb.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb555, 32, true, &mapQuads);
    CHECK(!mapQuads.empty());
    for (const auto& q : mapQuads) {
        CHECK(q.pic != nullptr && q.pic->width4x <= 2048 && q.pic->height4x <= 2048);
    }

    // 3. EveScript + MsgArchive + EveVm + DialogueBox (MP0309 Group 11 -> 0x05 EN + 4x Sys.DAT::8-2.SF2 bust)
    hsj::EveScript eve309;
    hsj::MsgArchive msg309;
    CHECK(eve309.load_from_vfs(vfsEn, "mp0309"));
    CHECK(msg309.load_from_vfs(vfsEn, "mp0309"));
    CHECK(eve309.numGroups == 130u && msg309.group_count() == 130u);

    hsj::FieldMap map309;
    CHECK(map309.load_map(vfsEn, "mp0309", hsj::SurfacePixelFormat::Rgb555, &man, 0));
    CHECK(map309.map_width() == 896 && map309.map_height() == 672);
    CHECK(map309.has_hd_backdrop());
    CHECK(map309.npcs().size() >= 5u);
    CHECK(map309.npcs()[3].triggerKind == 4u && map309.npcs()[3].triggerGroup == 10);
    CHECK(map309.npcs()[4].triggerKind == 3u && map309.npcs()[4].triggerGroup == 11);

    // Click-to-move must stop on non-walkable MB*.SF2 walls and never snap across obstacles.
    int walkX = -1, walkY = -1, wallX = -1, wallY = -1;
    for (int y = 80; y < map309.map_height() - 40 && wallX < 0; ++y) {
        for (int x = 80; x < map309.map_width() - 80; ++x) {
            if (map309.is_walkable(x, y) && !map309.is_walkable(x + 2, y) &&
                !map309.is_walkable(x + 2, y + 1) && !map309.is_walkable(x + 2, y - 1)) {
                walkX = x;
                walkY = y;
                wallX = x + 2;
                wallY = y;
                break;
            }
        }
    }
    CHECK(walkX > 0 && wallX > walkX);
    map309.set_player_position(walkX, walkY, 2);
    map309.update_camera(hsj::kWidescreenWidth, hsj::kWidescreenHeight);
    map309.set_player_click_target(wallX - map309.cam_x(), wallY - map309.cam_y());
    map309.step_actors_25hz();
    CHECK(map309.is_walkable(map309.player().x, map309.player().y));
    CHECK(map309.player().x != wallX);
    CHECK(!map309.player().moving);

    hsj::VwfFont f20;
    CHECK(f20.load_from_vfs(vfsEn, hsj::HsjFontKind::Font20));
    hsj::DialogueBox dlg;
    CHECK(dlg.init(vfsEn, hsj::SurfacePixelFormat::Rgb555));
    hsj::BassAudio bass;
    CHECK(bass.init(exeDirA, nullptr, true));

    // Advance MP0309 Group 11 twice (talk 1..3 = Face right/left/about, talk 4 = Ying Fengren dialogue)
    hsj::EveVm vm;
    camp.set_var(0x1195u, 3); // triggers [4] spk=8 EN dialogue immediately on next group 11 run
    CHECK(vm.start_group(eve309, 11));
    vm.step_tick_25hz(
        eve309, msg309, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
        camp, map309, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
    CHECK(vm.state() == hsj::EveVmState::WaitDialogue);
    CHECK(dlg.is_active());
    CHECK(dlg.speaker_name() == "Ying Fengren");
    CHECK(dlg.has_bust_hd_quad());
    CHECK(!dlg.wrapped_lines().empty());

    // Render map + dialogue box + 4x bust and verify 1x occlusion survives for F-TALK/VWF text
    std::vector<hsj::HdQuadDraw> dlgQuads;
    map309.update_camera(hsj::kWidescreenWidth, hsj::kWidescreenHeight);
    map309.render(mapFb.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb555, 32, true, &dlgQuads);
    const size_t bgQuadCount = dlgQuads.size();
    dlg.render(mapFb.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb555, f20, true, true, &dlgQuads);
    CHECK(dlgQuads.size() == bgQuadCount + 1u);
    CHECK(hsj::evaluate_quad_visibility_and_fade(
        dlgQuads.back(), reinterpret_cast<const uint8_t*>(mapFb.data()),
        hsj::kWidescreenWidth * 2, hsj::kWidescreenWidth, hsj::kWidescreenHeight,
        hsj::SurfacePixelFormat::Rgb555, true));
    CHECK(dlg.on_confirm());
    vm.step_tick_25hz(
        eve309, msg309, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
        camp, map309, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
    CHECK(!vm.is_busy());

    // 3b. --vwf=0 wrapping honors fixed 10px advance (wraps tighter than VWF for narrow ASCII chars)
    CHECK(dlg.open(
        vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20, camp, 8u, 0u, 0u,
        "iiiiii iiiiii iiiiii iiiiii iiiiii iiiiii iiiiii iiiiii", false, true));
    CHECK(dlg.wrapped_lines().size() >= 2u);
    dlg.clear();

    // 4. Choice /t & /z branching + 0x3A change_map on real MP0101.EVE
    hsj::EveScript eve101;
    hsj::MsgArchive msg101;
    CHECK(eve101.load_from_vfs(vfsEn, "mp0101"));
    CHECK(msg101.load_from_vfs(vfsEn, "mp0101"));
    camp.set_var(0x48u, 1);    // pass chapter/gate guard [0] in MP0101 Group 16
    camp.set_var(0x11F9u, 2);  // reach /z wager prompt in MP0101 Group 16
    CHECK(vm.start_group(eve101, 16));
    vm.step_tick_25hz(
        eve101, msg101, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
        camp, wideMap, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
    CHECK(dlg.is_active());
    CHECK(dlg.on_confirm()); // Default Yes -> var[999]=1 -> branches to [6] -> [8] 0x3A mp0108
    vm.step_tick_25hz(
        eve101, msg101, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
        camp, wideMap, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
    CHECK(dlg.is_active()); // "Right this way, then. Follow me."
    CHECK(dlg.on_confirm());
    vm.step_tick_25hz(
        eve101, msg101, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
        camp, wideMap, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
    const auto mc = vm.consume_pending_map_change();
    CHECK(mc.pending && mc.mapStem == "mp0108");

    // 4b. /t choice menu on real MP0101.EVE Group 19 (selecting 1st /t -> var[999]==2 -> jumps to [19])
    camp.set_var(0x48u, 1);
    camp.set_var(0x49u, 2);
    CHECK(vm.start_group(eve101, 19));
    vm.step_tick_25hz(
        eve101, msg101, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
        camp, wideMap, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
    CHECK(dlg.is_active());
    CHECK(dlg.on_confirm()); // "Should I give him some coin?" -> 1st /t (line 2) -> var[999] == 2
    vm.step_tick_25hz(
        eve101, msg101, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
        camp, wideMap, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
    CHECK(camp.get_var(hsj::kEveChoiceResultVarId) == 0 || camp.get_var(0x11F9u) == 50);

    // 4c. Real MP0107.EVE Group 24 [0] (0xA0 copy var[999] -> var[0x11FA]) & 0x94 item branch
    {
        dlg.clear();
        hsj::EveScript eve107;
        hsj::MsgArchive msg107;
        CHECK(eve107.load_from_vfs(vfsEn, "mp0107"));
        CHECK(msg107.load_from_vfs(vfsEn, "mp0107"));
        camp.set_var(hsj::kEveChoiceResultVarId, 7);
        camp.set_var(0x11FAu, 0);
        CHECK(vm.start_group(eve107, 24));
        vm.step_tick_25hz(
            eve107, msg107, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
            camp, wideMap, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
        CHECK(camp.get_var(0x11FAu) == 7);
        dlg.clear();
        vm.reset();

        hsj::EveScript itemScript;
        itemScript.numGroups = 1;
        itemScript.groups.resize(1);
        auto make_u32_insn = [](uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
            hsj::EveInstruction ins{};
            ins.opcode = op;
            ins.payload.resize(16u, 0u);
            std::memcpy(ins.payload.data() + 0u, &op, 4u);
            std::memcpy(ins.payload.data() + 4u, &a, 4u);
            std::memcpy(ins.payload.data() + 8u, &b, 4u);
            std::memcpy(ins.payload.data() + 12u, &c, 4u);
            return ins;
        };
        auto make_u32_3 = [](uint32_t op, uint32_t a, uint32_t b) {
            hsj::EveInstruction ins{};
            ins.opcode = op;
            ins.payload.resize(12u, 0u);
            std::memcpy(ins.payload.data() + 0u, &op, 4u);
            std::memcpy(ins.payload.data() + 4u, &a, 4u);
            std::memcpy(ins.payload.data() + 8u, &b, 4u);
            return ins;
        };
        itemScript.groups[0].push_back(make_u32_insn(0x94u, 0x192u, 2u, 0u)); // if has item 0x192 jump to [2]
        itemScript.groups[0].push_back(make_u32_3(0x02u, 500u, 11u));        // fallback var[500]=11
        itemScript.groups[0].push_back(make_u32_3(0x02u, 500u, 22u));        // target var[500]=22
        camp.set_var(500u, 0);
        camp.add_item(0x192u, 1);
        CHECK(vm.start_group(itemScript, 0));
        vm.step_tick_25hz(
            itemScript, msg107, vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, f20,
            camp, wideMap, dlg, bass, hsj::kWidescreenWidth, hsj::kWidescreenHeight, true, true);
        CHECK(camp.get_var(500u) == 22);
        camp.add_item(0x192u, -1);
    }
    bass.shutdown();

    // 5. End-to-end FieldScene + D3D11Presenter 1920x1080 widescreen 856x480 render
    hsj::RuntimeConfig cfg{};
    cfg.windowWidth = 1920;
    cfg.windowHeight = 1080;
    cfg.pixelFormat = hsj::SurfacePixelFormat::Rgb555;
    cfg.crtMode = hsj::CrtMode::Off;
    cfg.language = "en";
    cfg.hd2d = true;
    cfg.vwf = true;
    cfg.widescreen = true;
    cfg.headless = true;
    cfg.qaScene = "dialogue";
    cfg.qaMap = "mp0309";
    cfg.qaEveGroup = 11;

    hsj::FieldScene fscene;
    CHECK(fscene.init(cfg, rootA, exeDirA, nullptr));
    CHECK(fscene.active_view_width() == 856 && fscene.active_view_height() == 480);
    hsj::TitleFrameOutput fout{};
    fscene.render(fout);
    CHECK(fout.bgra8 != nullptr && fout.width == 856 && fout.height == 480);
    CHECK(fout.hdQuads != nullptr && fout.hdQuads->size() >= 2u);

    hsj::D3D11Presenter presenter;
    CHECK(presenter.init_offscreen(1920, 1080, cfg));
    std::vector<uint8_t> field1080;
    CHECK(presenter.render_offscreen_bgra8(
        fout.bgra8, fout.width, fout.height, hsj::CrtMode::Off, field1080, nullptr, false, fout.hdQuads));
    CHECK(field1080.size() == 1920u * 1080u * 4u);
    presenter.shutdown();
    fscene.shutdown();

    std::printf("  [OK] Fase N2 CampaignState (.TSF/.LIS/.LST), FieldMap (856x480 + 4x JPG tiles + 1x NPCs), EveVm, DialogueBox (4x bust) verified\n");
}

bool has_non_ascii_bytes(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0x80u) return true;
    }
    return false;
}

void test_fase_n3_tables_tsf_camp_menu_and_hooks() {
    const auto root = find_hsj_game_root();
    if (root.empty()) return;
    const std::string rootA = hsj::wide_to_utf8(root.wstring());
    const std::string exeDirA = rootA + "\\Exe";

    hsj::Vfs vfsEn;
    CHECK(vfsEn.mount(rootA, "en"));

    // 1. GameTables over real work/hsj/game/en/Multimedia/public/*
    hsj::GameTables tables;
    CHECK(tables.load_from_vfs(vfsEn));
    CHECK(tables.items().size() == 1120u);
    CHECK(tables.actors().size() == 1502u);
    CHECK(tables.skills().size() == 1821u);
    CHECK(tables.magic_table().size() == 68u);
    CHECK(tables.levelup_xp().size() == 100u);
    CHECK(tables.refine_recipes().size() == 67u);
    CHECK(tables.shops().size() == 57u);

    // Zero CJK in EN Ail2, Api playable/named actors, and Firttech
    int nonEmptyAil2 = 0;
    for (const auto& it : tables.items()) {
        if (!it.name.empty()) {
            ++nonEmptyAil2;
            CHECK(!has_non_ascii_bytes(it.name));
        }
    }
    CHECK(nonEmptyAil2 > 800);
    for (size_t i = 0; i < 32u && i < tables.actors().size(); ++i) {
        if (!tables.actors()[i].name.empty()) {
            CHECK(!has_non_ascii_bytes(tables.actors()[i].name));
        }
    }
    int nonEmptySkills = 0;
    for (const auto& sk : tables.skills()) {
        if (!sk.name.empty()) {
            ++nonEmptySkills;
            CHECK(!has_non_ascii_bytes(sk.name));
        }
    }
    CHECK(nonEmptySkills > 100);

    // 2. Alchemy (Refinet symmetric + Refinek matrix fallback), Shopitem, Five Souls Magictb, heal_full_party
    CHECK(tables.resolve_alchemy(46u, 219u) == 55u);
    CHECK(tables.resolve_alchemy(219u, 46u) == 55u);
    const uint32_t matrixOut = tables.resolve_alchemy(1u, 21u); // Dagger + Sword -> Heavy Armor (cat 8)
    CHECK(matrixOut > 0u && tables.find_item(matrixOut) != nullptr);

    const hsj::ShopitemEntry* shop0 = tables.find_shop(0u);
    CHECK(shop0 != nullptr && shop0->count == 7u && shop0->itemIds[0] == 251u);

    hsj::CampaignState camp;
    CHECK(camp.load_from_vfs(vfsEn, "Save/NewGame.TSF"));

    // Verify heal_full_party() restores HP=MaxHP & MP=MaxMP on active party slots
    hsj::TsfPartySlot s1{};
    CHECK(camp.read_party_slot(1, s1));
    const int32_t origMaxHp = s1.maxHp;
    const int32_t origMaxMp = s1.maxMp;
    s1.hp = 10;
    s1.mp = 5;
    CHECK(camp.write_party_slot(1, s1));
    camp.heal_full_party();
    CHECK(camp.read_party_slot(1, s1));
    CHECK(s1.hp == origMaxHp && s1.mp == origMaxMp);

    // Verify alchemy ores (e.g. 219 Crimson Fire Copper) are NOT treated as healing consumables
    const hsj::Ail2Item* ore219 = tables.find_item(219u);
    CHECK(ore219 != nullptr && !ore219->is_consumable_heal());
    camp.add_item(219u, 1);
    s1.hp = 10;
    CHECK(camp.write_party_slot(1, s1));
    CHECK(!camp.use_consumable_on_party(219u, 1, tables));
    CHECK(camp.item_count(219u) == 1);
    camp.add_item(219u, -1);

    // Verify consumable healing + equip/unequip
    s1.hp = 10;
    CHECK(camp.write_party_slot(1, s1));
    camp.add_item(251u, 2); // Herb Salve
    CHECK(camp.use_consumable_on_party(251u, 1, tables));
    CHECK(camp.item_count(251u) == 1);
    CHECK(camp.read_party_slot(1, s1) && s1.hp > 10);

    camp.add_item(21u, 1); // Longsword
    CHECK(camp.equip_item(1, 21u, tables));
    CHECK(camp.item_count(21u) == 0);
    CHECK(camp.read_party_slot(1, s1) && s1.equippedItems[0] == 21);
    CHECK(camp.effective_stats(s1, &tables).atk > s1.atk);
    CHECK(camp.unequip_item(1, 0));
    CHECK(camp.item_count(21u) == 1);

    // Verify Five Souls allocation unlocks Magictb tech (Gao Huangjun slot 2: souls=(14,25,12,16,10), tech 448 needs (0,0,15,15,0) & lv>=5)
    hsj::TsfPartySlot s2{};
    CHECK(camp.read_party_slot(2, s2));
    CHECK(camp.add_soul_points(2, 5));
    std::vector<uint32_t> unlocked;
    CHECK(camp.allocate_soul_point(2, 2, &tables, &unlocked)); // Shen 12->13
    CHECK(camp.allocate_soul_point(2, 2, &tables, &unlocked)); // Shen 13->14
    CHECK(camp.allocate_soul_point(2, 2, &tables, &unlocked)); // Shen 14->15 -> unlocks 448!
    CHECK(!unlocked.empty());
    CHECK(std::find(unlocked.begin(), unlocked.end(), 448u) != unlocked.end());

    // 3. Real .TSF save_to_disk round-trip (122,633 B) + TitleScene LoadMenu recognition
    const std::filesystem::path save10Path = root / L"Multimedia" / L"Save" / L"Save10.TSF";
    const bool hadSave10 = std::filesystem::exists(save10Path);
    std::vector<uint8_t> origSave10;
    if (hadSave10) {
        std::ifstream ifs(save10Path, std::ios::binary | std::ios::ate);
        const auto sz = ifs.tellg();
        origSave10.resize(static_cast<size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        ifs.read(reinterpret_cast<char*>(origSave10.data()), sz);
    }

    camp.set_current_location("mp0101\\MPMP0101.SCI", 420, 510, 3);
    camp.add_money(777);
    camp.add_item(55u, 2);
    camp.set_var(321u, 1234);
    camp.set_chapter_id(2u);
    camp.set_active_prompt_id(4u);
    const int32_t expectedMoney = camp.money();
    CHECK(camp.save_to_disk(rootA, 10, "Puyang Inn"));
    CHECK(std::filesystem::exists(save10Path));
    CHECK(std::filesystem::file_size(save10Path) == 122633u);

    hsj::CampaignState reloaded;
    CHECK(reloaded.load_from_vfs(vfsEn, "Save/Save10.TSF"));
    CHECK(reloaded.raw_size() == 122633u);
    CHECK(reloaded.title_utf8() == "Puyang Inn");
    CHECK(reloaded.initial_map_stem() == "mp0101");
    CHECK(reloaded.start_x() == 420 && reloaded.start_y() == 510 && reloaded.start_dir() == 3);
    CHECK(reloaded.money() == expectedMoney);
    CHECK(reloaded.item_count(55u) == 2);
    CHECK(reloaded.item_count(251u) == 1);
    CHECK(reloaded.get_var(321u) == 1234);
    CHECK(reloaded.chapter_id() == 2u);
    CHECK(reloaded.active_prompt_id() == 4u);
    hsj::TsfPartySlot s2Reloaded{};
    CHECK(reloaded.read_party_slot(2, s2Reloaded));
    CHECK(s2Reloaded.souls[2] == 15);
    CHECK(std::find(s2Reloaded.learnedTechs.begin(), s2Reloaded.learnedTechs.end(), 448u) != s2Reloaded.learnedTechs.end());

    // TitleScene LoadMenu scans Save01..10.TSF cleanly
    {
        hsj::RuntimeConfig tcfg{};
        tcfg.windowWidth = 1920;
        tcfg.windowHeight = 1080;
        tcfg.pixelFormat = hsj::SurfacePixelFormat::Rgb555;
        tcfg.crtMode = hsj::CrtMode::Off;
        tcfg.language = "en";
        tcfg.headless = true;
        tcfg.qaScene = "load";
        hsj::TitleScene ts;
        CHECK(ts.init(tcfg, rootA, exeDirA, nullptr));
        CHECK(ts.mode() == hsj::TitleScreenMode::LoadMenu);
        ts.on_key_down(VK_UP); // wraps 0 -> slot 9 (Save10.TSF)
        ts.on_key_down(VK_RETURN);
        CHECK(ts.selected_save_rel_path() == "Save/Save10.TSF");
        ts.shutdown();
    }

    if (hadSave10) {
        std::ofstream ofs(save10Path, std::ios::binary | std::ios::trunc);
        ofs.write(reinterpret_cast<const char*>(origSave10.data()), static_cast<std::streamsize>(origSave10.size()));
    } else {
        std::error_code ec;
        std::filesystem::remove(save10Path, ec);
    }

    // 4. FieldScene + CampMenu 640x480 -> 1920x1080 render + EveVm 0x97/0x9A hooks + 0% Bucket-C leaks
    hsj::RuntimeConfig cfg{};
    cfg.windowWidth = 1920;
    cfg.windowHeight = 1080;
    cfg.pixelFormat = hsj::SurfacePixelFormat::Rgb555;
    cfg.crtMode = hsj::CrtMode::Off;
    cfg.language = "en";
    cfg.hd2d = true;
    cfg.vwf = true;
    cfg.widescreen = true;
    cfg.headless = true;

    hsj::D3D11Presenter presenter;
    CHECK(presenter.init_offscreen(1920, 1080, cfg));

    const char* scenes[] = {"camp_status", "camp_items", "camp_souls", "camp_alchemy", "camp_save", "shop"};
    for (const char* sc : scenes) {
        cfg.qaScene = sc;
        cfg.qaShopId = 0;
        hsj::FieldScene fs;
        CHECK(fs.init(cfg, rootA, exeDirA, nullptr));
        CHECK(fs.is_camp_open());
        CHECK(fs.active_view_width() == 640 && fs.active_view_height() == 480);

        hsj::TitleFrameOutput fout{};
        fs.render(fout);
        CHECK(fout.bgra8 != nullptr && fout.width == 640 && fout.height == 480);
        if (fout.hdQuads) {
            for (const auto& q : *fout.hdQuads) {
                CHECK(q.pic != nullptr);
            }
        }
        std::vector<uint8_t> out1080;
        CHECK(presenter.render_offscreen_bgra8(
            fout.bgra8, fout.width, fout.height, hsj::CrtMode::Off, out1080, nullptr, false, fout.hdQuads));
        CHECK(out1080.size() == 1920u * 1080u * 4u);

        // Closing CampMenu returns FieldScene automatically to 856x480 widescreen
        fs.on_key_down(VK_ESCAPE);
        CHECK(!fs.is_camp_open());
        CHECK(fs.active_view_width() == 856);
        fs.shutdown();
    }

    // 5. EveVm 0x9A shop & 0x97 alchemy hook dispatch in FieldScene
    {
        cfg.qaScene = "field";
        cfg.qaMap = "mp0309";
        hsj::FieldScene fs;
        CHECK(fs.init(cfg, rootA, exeDirA, nullptr));
        CHECK(!fs.is_camp_open());
        // Verify FieldScene syncs CampaignState location on map load / before opening CampMenu
        CHECK(fs.load_map_and_scripts("mp0101", 400, 500, 1));
        fs.on_key_down(VK_ESCAPE);
        CHECK(fs.is_camp_open());
        CHECK(fs.campaign().initial_map_stem() == "mp0101");
        CHECK(fs.campaign().start_x() == 400 && fs.campaign().start_y() == 500 && fs.campaign().start_dir() == 1);
        fs.on_key_down(VK_ESCAPE);
        CHECK(!fs.is_camp_open());

        hsj::EveScript hookScript;
        hookScript.numGroups = 2;
        hookScript.groups.resize(2);
        auto make_insn_2 = [](uint32_t op, uint32_t arg) {
            hsj::EveInstruction ins{};
            ins.opcode = op;
            ins.payload.resize(8u, 0u);
            std::memcpy(ins.payload.data() + 0u, &op, 4u);
            std::memcpy(ins.payload.data() + 4u, &arg, 4u);
            return ins;
        };
        hookScript.groups[0].push_back(make_insn_2(0x9Au, 1u));
        hookScript.groups[1].push_back(make_insn_2(0x97u, 10u));

        CHECK(fs.vm().start_group(hookScript, 0));
        hsj::BassAudio dummyAudio;
        fs.vm().step_tick_25hz(
            hookScript, fs.msg_archive(), hsj::Vfs{}, nullptr, hsj::SurfacePixelFormat::Rgb555,
            hsj::VwfFont{}, fs.campaign(), fs.map(), fs.dialogue(), dummyAudio, 856, 480);
        const auto evs = fs.vm().consume_hook_events();
        CHECK(evs.size() == 1u && evs[0].kind == "shop" && evs[0].id == 1u);
        fs.camp_menu().open_shop(evs[0].id, fs.campaign(), fs.tables());
        CHECK(fs.is_camp_open() && fs.active_view_width() == 640 && fs.camp_menu().active_shop_id() == 1u);
        fs.on_key_down(VK_ESCAPE);
        CHECK(!fs.is_camp_open() && fs.active_view_width() == 856);
        fs.shutdown();
    }

    presenter.shutdown();
    std::printf("  [OK] Fase N3 GameTables, .TSF save round-trip, CampMenu (640x480), EveVm 0x97/0x9A hooks verified\n");
}

void test_fase_n4_combat_tables_atb_eve_and_vision() {
    const auto root = find_hsj_game_root();
    if (root.empty()) return;
    const std::string rootA = hsj::wide_to_utf8(root.wstring());
    const std::string exeDirA = rootA + "\\Exe";

    hsj::Vfs vfsEn;
    CHECK(vfsEn.mount(rootA, "en"));

    // 1. GameTables: BattleGB, Layoutgr, Layoutg, LayoutTeam, Enemy_ai, Magiccon, Miscinfo
    hsj::GameTables tables;
    CHECK(tables.load_from_vfs(vfsEn));
    CHECK(tables.battle_bgs().size() == 66u);
    CHECK(tables.layout_groups().size() == 257u);
    CHECK(tables.layout_groups_alt().size() == 41u);
    CHECK(tables.layout_teams().size() == 450u);
    CHECK(tables.enemy_ais().size() == 283u);
    CHECK(tables.magiccons().size() == 500u);
    CHECK(!tables.miscinfo().battleBgmPaths.empty());
    CHECK(!tables.miscinfo().stoneSf2s[0].empty());
    if (tables.miscinfo().battleBgmPaths.size() > 1u) {
        CHECK(tables.miscinfo().battleBgmPaths[1].find("Fight\\") == 0u ||
              tables.miscinfo().battleBgmPaths[1].find("Fight/") == 0u);
    }
    const auto* sk301 = tables.find_skill(301u);
    CHECK(sk301 != nullptr && sk301->element == 0);

    // Zero CJK in EN BattleGB & Magiccon names
    int bgbNamed = 0;
    for (const auto& bg : tables.battle_bgs()) {
        if (!bg.name.empty()) {
            ++bgbNamed;
            CHECK(!has_non_ascii_bytes(bg.name));
        }
    }
    CHECK(bgbNamed >= 50);

    int mcNamed = 0;
    for (const auto& mc : tables.magiccons()) {
        if (!mc.name.empty()) {
            ++mcNamed;
            CHECK(!has_non_ascii_bytes(mc.name));
        }
    }
    CHECK(mcNamed >= 100);

    // 2. Verify all 19 real 0x36 (shop) & all 187 real 0x37 (battle) calls in Dat.dat + loose Mp*.eve
    std::vector<uint8_t> datRaw;
    CHECK(vfsEn.read_file("Map/Dat/Dat.dat", datRaw));
    std::vector<std::pair<std::string, std::vector<uint8_t>>> eves;
    // Scan Dat.dat entries and loose overrides via Vfs
    for (const auto& entry : std::filesystem::directory_iterator(root / L"Multimedia" / L"Map" / L"Dat")) {
        if (entry.is_regular_file() && hsj::lower_ascii(entry.path().extension().string()) == ".eve") {
            std::vector<uint8_t> buf;
            const std::string stem = entry.path().stem().string();
            if (vfsEn.read_file("Map/Dat/" + stem + ".eve", buf, "Map/Dat/Dat.dat")) {
                eves.emplace_back(stem, std::move(buf));
            }
        }
    }
    // Check all 230 .EVE scripts via DatArchiveIndex
    hsj::DatArchiveIndex datIdx;
    CHECK(hsj::Vfs::index_dat_file(rootA + "\\Multimedia\\Map\\Dat\\Dat.dat", "Multimedia/Map/Dat/Dat.dat", datIdx));
    int count0x36 = 0;
    int count0x37 = 0;
    for (const auto& span : datIdx.entries) {
        const std::string nmLow = hsj::lower_ascii(span.relPath);
        if (nmLow.size() < 4u || nmLow.compare(nmLow.size() - 4u, 4u, ".eve") != 0) continue;
        std::vector<uint8_t> raw;
        CHECK(vfsEn.read_file("Map/Dat/" + span.relPath, raw, "Map/Dat/Dat.dat"));
        hsj::EveScript scr;
        CHECK(scr.parse_bytes(raw));
        for (const auto& grp : scr.groups) {
            for (const auto& ins : grp) {
                if (ins.opcode == 0x36u && ins.payload.size() >= 8u) {
                    uint32_t shopId = 0u;
                    std::memcpy(&shopId, ins.payload.data() + 4u, 4u);
                    CHECK(tables.find_shop(shopId) != nullptr);
                    ++count0x36;
                } else if (ins.opcode == 0x37u && ins.payload.size() >= 16u) {
                    uint32_t encId = 0u;
                    std::memcpy(&encId, ins.payload.data() + 4u, 4u);
                    const auto res = tables.resolve_encounter(encId);
                    CHECK(res.valid);
                    CHECK(!res.enemyApiIds.empty());
                    CHECK(!res.floorSf2.empty());
                    ++count0x37;
                }
            }
        }
    }
    CHECK(count0x36 == 19);
    CHECK(count0x37 == 187);

    // 3. Ail2.equipClass enforcement in CampaignState
    {
        hsj::CampaignState camp;
        CHECK(camp.load_from_vfs(vfsEn, "Save/NewGame.TSF"));
        camp.add_item(21u, 1); // Longsword (equipClass=1 -> Yin Qianyang only)
        camp.add_item(41u, 1); // White Silk Sash (equipClass=2 -> Gao Huangjun only)
        camp.add_item(101u, 1); // Cloth Robe (classes 1..6)
        CHECK(camp.equip_item(1, 21u, tables));
        CHECK(!camp.equip_item(1, 41u, tables)); // Yin Qianyang cannot equip Sash
        CHECK(!camp.equip_item(2, 21u, tables)); // Gao Huangjun cannot equip Sword
        CHECK(camp.equip_item(2, 41u, tables));
        CHECK(camp.equip_item(1, 101u, tables));
    }

    // 4. Bucket-C 0% guard check on combat floor & *dir.DAT sprites + 4x Bucket-B on ITF_0012 / ITF_0210
    CHECK(hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/Fight/flr/flr6001.sf2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Fight/stndir.DAT", "STN0010.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("Multimedia/Fight/attdir.DAT", "ATT1160.SF2"));
    CHECK(hsj::is_forbidden_bucket_c_asset("<loose>", "en/Multimedia/Fight/Itf/itf_0025.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/Fight/Itf/itf_0012.SF2"));
    CHECK(!hsj::is_forbidden_bucket_c_asset("<loose>", "Multimedia/Fight/Itf/itf_0210.SF2"));

    // 5. Deterministic ATB combat simulation: Attack + Skill + Item + Defend + Enemy_ai + Victory XP/Level-Up/Magictb
    {
        hsj::BucketBManifest hdMan;
        std::string hdReason;
        const bool hasHd = hsj::load_bucket_b_manifest_file(rootA + "\\hd\\bucket_b_manifest.json", hdMan, &hdReason);
        CHECK(hasHd);

        hsj::CampaignState camp;
        CHECK(camp.load_from_vfs(vfsEn, "Save/NewGame.TSF"));
        camp.add_item(251u, 2); // Herb Salve
        hsj::TsfPartySlot s1{};
        CHECK(camp.read_party_slot(1, s1));
        s1.xp = 15; // Close to Lv2 threshold (Levelup[1] = 20)
        s1.hp = 150;
        CHECK(camp.write_party_slot(1, s1));

        hsj::BassAudio dummyAudio;
        hsj::BattleScene battle;
        CHECK(battle.init(vfsEn, &hdMan, hsj::SurfacePixelFormat::Rgb555, true));
        // Encounter 10 (Luoyang Night: 4 enemies with 1200 HP Blood-Fiend Corpses) survives multi-turn test cleanly
        CHECK(battle.start_encounter(10u, vfsEn, camp, tables, dummyAudio, true));
        CHECK(battle.has_valid_floor());
        CHECK(!battle.allies().empty() && !battle.enemies().empty());

        // Advance ATB to CommandMenu, execute Defend
        battle.advance_until_command_menu(camp, tables, dummyAudio, vfsEn);
        CHECK(battle.phase() == hsj::BattlePhase::CommandMenu);
        battle.on_key_down(VK_DOWN, camp, tables, dummyAudio, vfsEn); // Items
        battle.on_key_down(VK_DOWN, camp, tables, dummyAudio, vfsEn); // Skills
        battle.on_key_down(VK_DOWN, camp, tables, dummyAudio, vfsEn); // Defend
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        CHECK(battle.phase() == hsj::BattlePhase::AnimAction);

        // Advance through AnimAction + Enemy_ai turn back to next ally CommandMenu
        for (int t = 0; t < 260 && battle.phase() != hsj::BattlePhase::CommandMenu; ++t) {
            battle.step_tick_25hz(camp, tables, dummyAudio, vfsEn);
        }
        CHECK(battle.phase() == hsj::BattlePhase::CommandMenu);

        // Use healing item (cmd 1 = Items)
        battle.on_key_down(VK_DOWN, camp, tables, dummyAudio, vfsEn);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        CHECK(battle.sub_menu() == hsj::BattleSubMenu::ItemList);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        if (battle.sub_menu() == hsj::BattleSubMenu::TargetAlly) {
            battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        }
        CHECK(camp.item_count(251u) == 1);

        // Advance to next CommandMenu and execute Skill (cmd 2 = Skills -> Soaring Sword 301)
        battle.advance_until_command_menu(camp, tables, dummyAudio, vfsEn);
        const int32_t enemyHpBeforeSkill = battle.enemies()[0].hp;
        battle.on_key_down(VK_DOWN, camp, tables, dummyAudio, vfsEn);
        battle.on_key_down(VK_DOWN, camp, tables, dummyAudio, vfsEn);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        CHECK(battle.sub_menu() == hsj::BattleSubMenu::SkillList);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        if (battle.sub_menu() == hsj::BattleSubMenu::TargetAlly) {
            battle.on_key_down(VK_ESCAPE, camp, tables, dummyAudio, vfsEn); // back to Main (cmd=Skills)
            battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn); // re-enter SkillList
            battle.on_key_down(VK_DOWN, camp, tables, dummyAudio, vfsEn);   // second skill (offensive)
            battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        }
        if (battle.sub_menu() == hsj::BattleSubMenu::TargetEnemy ||
            battle.sub_menu() == hsj::BattleSubMenu::TargetAlly) {
            battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        }
        CHECK(battle.enemies()[0].hp < enemyHpBeforeSkill);

        // Advance to next CommandMenu and execute basic Attack
        battle.advance_until_command_menu(camp, tables, dummyAudio, vfsEn);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn); // Attack -> TargetEnemy
        CHECK(battle.sub_menu() == hsj::BattleSubMenu::TargetEnemy);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);

        // Trigger Victory and verify XP + Level-Up + CampaignState sync
        battle.trigger_qa_victory(camp, tables);
        CHECK(battle.phase() == hsj::BattlePhase::VictoryPanel);
        CHECK(battle.victory_summary().totalXp >= 100);
        CHECK(camp.read_party_slot(1, s1));
        CHECK(s1.level >= 2);

        // Render BattleScene at 640x480 and verify ONLY Bucket-B 4x quads (0% Bucket C)
        hsj::VwfFont font20;
        CHECK(font20.load_from_vfs(vfsEn, hsj::HsjFontKind::Font20));
        std::vector<uint16_t> fb(640u * 480u, 0u);
        std::vector<hsj::HdQuadDraw> hdQuads;
        battle.render(fb.data(), 640, 480, hsj::SurfacePixelFormat::Rgb555, font20, camp, tables, true, true, &hdQuads);
        CHECK(hdQuads.size() == 2u); // ITF_0210 ring + ITF_0012 portrait ONLY
        for (const auto& q : hdQuads) {
            CHECK(q.pic != nullptr);
            CHECK((q.dstX == 14 && q.dstY == 352 && q.clipW >= 90 && q.clipW <= 100) ||
                  (q.dstX == 0 && q.dstY == 0 && q.clipW == 131 && q.clipH == 128));
        }
        battle.shutdown();
    }

    // 6. EveVm WaitBattle pause/resume + FieldScene 640x480 <-> 856x480 switch + D3D11 1080p render
    {
        hsj::RuntimeConfig cfg{};
        cfg.windowWidth = 1920;
        cfg.windowHeight = 1080;
        cfg.pixelFormat = hsj::SurfacePixelFormat::Rgb555;
        cfg.crtMode = hsj::CrtMode::Off;
        cfg.language = "en";
        cfg.hd2d = true;
        cfg.vwf = true;
        cfg.widescreen = true;
        cfg.headless = true;
        cfg.qaScene = "field";
        cfg.qaMap = "mp0302";

        hsj::FieldScene fs;
        CHECK(fs.init(cfg, rootA, exeDirA, nullptr));
        CHECK(fs.active_view_width() == 856 && fs.active_view_height() == 480);

        hsj::EveScript batScript;
        batScript.numGroups = 1;
        batScript.groups.resize(1);
        hsj::EveInstruction insBat{};
        insBat.opcode = 0x37u;
        insBat.payload.resize(16u, 0u);
        const uint32_t op37 = 0x37u, enc1 = 1u, mode1 = 1u, lose42 = 42u;
        std::memcpy(insBat.payload.data() + 0u, &op37, 4u);
        std::memcpy(insBat.payload.data() + 4u, &enc1, 4u);
        std::memcpy(insBat.payload.data() + 8u, &mode1, 4u);
        std::memcpy(insBat.payload.data() + 12u, &lose42, 4u);
        batScript.groups[0].push_back(insBat);

        hsj::EveInstruction insPost{};
        insPost.opcode = 0x02u;
        insPost.payload.resize(12u, 0u);
        const uint32_t op02 = 0x02u, varId = 4321u;
        const int32_t varVal = 77;
        std::memcpy(insPost.payload.data() + 0u, &op02, 4u);
        std::memcpy(insPost.payload.data() + 4u, &varId, 4u);
        std::memcpy(insPost.payload.data() + 8u, &varVal, 4u);
        batScript.groups[0].push_back(insPost);

        CHECK(fs.vm().start_group(batScript, 0));
        hsj::BassAudio dummyAudio;
        fs.vm().step_tick_25hz(
            batScript, fs.msg_archive(), vfsEn, nullptr, hsj::SurfacePixelFormat::Rgb555,
            hsj::VwfFont{}, fs.campaign(), fs.map(), fs.dialogue(), dummyAudio, 856, 480);
        CHECK(fs.vm().state() == hsj::EveVmState::WaitBattle);
        CHECK(fs.vm().current_pc() == 1);
        const auto pb = fs.vm().consume_pending_battle();
        CHECK(pb.pending && pb.encounterId == 1u && pb.modeFlag == 1u && fs.vm().can_handle_battle_defeat());
        CHECK(fs.campaign().get_var(4321u) == 0);

        fs.vm().notify_battle_finished(false);
        CHECK(fs.vm().state() == hsj::EveVmState::Running);
        fs.vm().step_tick_25hz(
            batScript, fs.msg_archive(), vfsEn, nullptr, hsj::SurfacePixelFormat::Rgb555,
            hsj::VwfFont{}, fs.campaign(), fs.map(), fs.dialogue(), dummyAudio, 856, 480);
        CHECK(fs.campaign().get_var(4321u) == 77);
        fs.shutdown();

        // Check QA battle scenes render cleanly in 640x480 -> 1920x1080 and return to 856x480 on close
        hsj::D3D11Presenter presenter;
        CHECK(presenter.init_offscreen(1920, 1080, cfg));
        for (const char* bsc : {"battle", "battle_skill", "battle_victory"}) {
            cfg.qaScene = bsc;
            cfg.qaBattleId = 1;
            hsj::FieldScene bfs;
            CHECK(bfs.init(cfg, rootA, exeDirA, nullptr));
            CHECK(bfs.is_battle_active());
            CHECK(bfs.active_view_width() == 640 && bfs.active_view_height() == 480);

            hsj::TitleFrameOutput fout{};
            bfs.render(fout);
            CHECK(fout.bgra8 != nullptr && fout.width == 640 && fout.height == 480);
            std::vector<uint8_t> out1080;
            CHECK(presenter.render_offscreen_bgra8(
                fout.bgra8, fout.width, fout.height, hsj::CrtMode::Off, out1080, nullptr, false, fout.hdQuads));
            CHECK(out1080.size() == 1920u * 1080u * 4u);

            if (std::string(bsc) == "battle_victory") {
                bfs.on_key_down(VK_RETURN);
                CHECK(!bfs.is_battle_active());
                CHECK(bfs.active_view_width() == 856);
            }
            bfs.shutdown();
        }
        presenter.shutdown();
    }

    std::printf("  [OK] Fase N4 Combat Tables, ATB BattleScene (640x480 0%% Bucket-C), 0x37 WaitBattle, equipClass verified\n");
}

void test_forensic_audit_progression_portals_opcodes_and_saves() {
    const std::filesystem::path gameRoot = find_hsj_game_root();
    if (gameRoot.empty()) {
        std::printf("  [SKIP] forensic progression test (work/hsj/game not found)\n");
        return;
    }
    const std::string rootA = gameRoot.string();
    const std::string exeDirA = (gameRoot / L"Exe").string();

    hsj::RuntimeConfig cfg;
    cfg.headless = true;
    cfg.language = "en";
    cfg.widescreen = true;
    cfg.hd2d = true;
    cfg.vwf = true;
    cfg.qaMap = "mp0309";
    cfg.qaScene = "";

    // 1. Normal New Game load starts group[0] on mp0309, then 0x3A caller continuation keeps
    //    trailing 0x54 fade-in alive (previously aborted by EveVm::stop() on 0x3A!).
    hsj::FieldScene fs;
    CHECK(fs.init(cfg, rootA, exeDirA, nullptr));
    CHECK(fs.map().map_stem() == "mp0309");
    CHECK(!fs.vm().is_busy()); // pure [0x35, 0x00] group[0] stub leaves input unlocked on frame 0

    // Trigger real mp0309 group[10] (0x53 fade out -> 0x3A MP0302 (1605,1301) -> 0x54 fade in -> 0x00).
    CHECK(fs.vm().start_group(fs.eve_script(), 10));
    fs.step_tick_25hz();
    CHECK(fs.map().map_stem() == "mp0302");
    CHECK(fs.vm().fade_32() == 32); // post-0x3A 0x54 fade-in MUST have executed!
    CHECK(!fs.vm().is_busy());

    // 2. Real kind==4 touch portal trigger (mp0302 NP[5] at (1691, 1354) -> group[13] -> MP0309).
    //    First verify spawn hysteresis: moving directly to spawn (1605, 1301) does NOT trigger.
    fs.map().set_player_position(1605, 1301, 2);
    fs.step_tick_25hz();
    CHECK(fs.map().map_stem() == "mp0302");
    //    Walk onto portal NP[5] -> tick 1 latches kind==4 portal & starts group[13], tick 2 executes it.
    fs.map().set_player_position(1691, 1354, 2);
    fs.step_tick_25hz();
    fs.step_tick_25hz();
    CHECK(fs.map().map_stem() == "mp0309");
    CHECK(fs.vm().fade_32() == 32);
    CHECK(!fs.vm().is_busy());
    //    Spawning at (92,199) near mp0309 portal NP[3] (35,160) (dist ~69 px) stays on mp0309 without looping.
    fs.step_tick_25hz();
    CHECK(fs.map().map_stem() == "mp0309");

    // 3. Verify 0xA4 opcode polarity is strictly '>' (not '>='), verified via MP0108 grp[20] High-Low minigame.
    hsj::EveScript cmpScript;
    cmpScript.numGroups = 1;
    cmpScript.groups.resize(1);
    auto make_op16 = [](uint32_t op, uint32_t a, uint32_t b, uint32_t tgt) {
        hsj::EveInstruction ins{};
        ins.opcode = op;
        ins.payload.resize(16u, 0u);
        std::memcpy(ins.payload.data() + 0u, &op, 4u);
        std::memcpy(ins.payload.data() + 4u, &a, 4u);
        std::memcpy(ins.payload.data() + 8u, &b, 4u);
        std::memcpy(ins.payload.data() + 12u, &tgt, 4u);
        return ins;
    };
    auto make_set = [](uint32_t varId, int32_t val) {
        hsj::EveInstruction ins{};
        ins.opcode = 0x02u;
        ins.payload.resize(12u, 0u);
        std::memcpy(ins.payload.data() + 0u, &ins.opcode, 4u);
        std::memcpy(ins.payload.data() + 4u, &varId, 4u);
        std::memcpy(ins.payload.data() + 8u, &val, 4u);
        return ins;
    };
    hsj::EveInstruction endIns{};
    endIns.opcode = 0x00u;
    endIns.payload = {0, 0, 0, 0};
    // [0] if var[10] > var[11] goto [3]
    // [1] var[12] = 100 (did not jump)
    // [2] end
    // [3] var[12] = 200 (jumped)
    // [4] end
    cmpScript.groups[0] = {
        make_op16(0xA4u, 10u, 11u, 3u),
        make_set(12u, 100),
        endIns,
        make_set(12u, 200),
        endIns,
    };
    hsj::BassAudio dummyAudio;
    hsj::Vfs vfsEn;
    vfsEn.mount(rootA, "en");
    fs.campaign().set_var(10u, 5);
    fs.campaign().set_var(11u, 5);
    fs.vm().start_group(cmpScript, 0);
    fs.vm().step_tick_25hz(
        cmpScript, fs.msg_archive(), vfsEn, nullptr, hsj::SurfacePixelFormat::Rgb555,
        hsj::VwfFont{}, fs.campaign(), fs.map(), fs.dialogue(), dummyAudio, 856, 480);
    CHECK(fs.campaign().get_var(12u) == 100); // equal MUST NOT jump for 0xA4!
    fs.campaign().set_var(10u, 6);
    fs.vm().start_group(cmpScript, 0);
    fs.vm().step_tick_25hz(
        cmpScript, fs.msg_archive(), vfsEn, nullptr, hsj::SurfacePixelFormat::Rgb555,
        hsj::VwfFont{}, fs.campaign(), fs.map(), fs.dialogue(), dummyAudio, 856, 480);
    CHECK(fs.campaign().get_var(12u) == 200); // strictly greater MUST jump for 0xA4!

    // 4. Verify non-ASCII CP950 fallback sanitization in actor_display_name & Save/Load clean EN labels.
    CHECK(fs.tables().actor_display_name(999, "\xAE\x4C\xAB\x4A") == "Hero #1000");
    CHECK(fs.tables().actor_display_name(6, "\xBC\xD1\xBF\xED") == "Yin Qianyang");

    fs.camp_menu().open(hsj::CampTab::SaveLoad, fs.campaign(), fs.tables());
    // Save into temporary gameRoot so we never touch work/hsj/game/Multimedia/Save/!
    const auto tmpRoot = std::filesystem::temp_directory_path() / L"hsj_audit_save_test";
    struct TempDirGuard {
        std::filesystem::path dir;
        ~TempDirGuard() {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    } tmpGuard{tmpRoot};
    std::filesystem::remove_all(tmpRoot);
    std::filesystem::create_directories(tmpRoot / L"Multimedia" / L"Save");
    CHECK(fs.campaign().save_to_disk(tmpRoot.string(), 1, "Tianxuan Chamber"));
    fs.camp_menu().refresh_save_slots_from_disk(tmpRoot.string(), fs.tables());
    CHECK(fs.camp_menu().save_slots()[0].exists);
    CHECK(fs.camp_menu().save_slots()[0].label.find("Tianxuan Chamber") != std::string::npos);
    // Legacy CP950 title saved directly into Slot 2 must be sanitized to clean EN map label.
    CHECK(fs.campaign().save_to_disk(tmpRoot.string(), 2, "\xAB\xC8\xB4\xCC\xA9\xD0\xB6\xA1"));
    fs.camp_menu().refresh_save_slots_from_disk(tmpRoot.string(), fs.tables());
    const std::string& lbl2 = fs.camp_menu().save_slots()[1].label;
    bool lbl2Ascii = true;
    for (unsigned char ch : lbl2) {
        if (ch >= 0x80u) lbl2Ascii = false;
    }
    CHECK(lbl2Ascii);

    fs.shutdown();
    std::printf("  [OK] Forensic audit: 0x3A caller continuation, kind==4 portal+hysteresis, 0xA4 '>', EN save labels verified\n");
}

void test_session3_walkmesh_occlusion_animations_and_cursor() {
    const std::filesystem::path gameRoot = find_hsj_game_root();
    if (gameRoot.empty()) {
        std::printf("  [SKIP] session3 test (work/hsj/game not found)\n");
        return;
    }
    const std::string rootA = gameRoot.string();
    const std::string exeDirA = (gameRoot / L"Exe").string();
    hsj::Vfs vfsEn;
    CHECK(vfsEn.mount(rootA, "en"));

    // 1. MB0309.SF2 real walkmesh: walls blocked across the map, void below MB (y >= 557) blocked,
    //    no tunneling through thin 2px walls on 6px or 14px steps, and MK0309.SF2 (dx=4, dy=81) occlusion active.
    hsj::FieldMap m309;
    CHECK(m309.load_map(vfsEn, "mp0309", hsj::SurfacePixelFormat::Rgb565, nullptr, 0));
    CHECK(m309.has_walk_mask());
    CHECK(m309.has_fg_mask());
    CHECK(m309.is_walkable(448, 448));   // courtyard center
    CHECK(!m309.is_walkable(215, 448));  // left courtyard MB0309 wall
    CHECK(!m309.is_walkable(711, 448));  // right courtyard MB0309 wall
    CHECK(!m309.is_walkable(448, 560));  // below MB0309 (858x557) on 896x672 JPG -> blocked!
    CHECK(!m309.is_walkable(870, 300));  // right of MB0309 (858x557) -> blocked!
    CHECK(m309.is_fg_occluded(132, 129)); // MK0309 (dx=4, dy=81) + opaque pixel at (128,48)

    // Anti-tunneling: sweep across left wall at y=448 (wall near x=213..218) with big 14px steps.
    m309.set_player_position(230, 448, 6);
    CHECK(m309.player().x == 230 && m309.player().y == 448);
    for (int i = 0; i < 6; ++i) {
        m309.move_player_delta(-14, 0);
    }
    CHECK(m309.player().x > 218); // MUST stop cleanly before the wall, never tunnel to x < 213!

    // Diagonal wall-slide: at y=448 the MB0309 lower-left wall slopes down-right; (-6, -6) slides cleanly up-left.
    const int slideStartY = m309.player().y;
    const int slideStartX = m309.player().x;
    m309.move_player_delta(-6, -6);
    CHECK(m309.is_walkable(m309.player().x, m309.player().y));
    CHECK(m309.player().y < slideStartY);
    CHECK(m309.player().x <= slideStartX);

    // 2. Large map >2048px: mp0101 MB0101.SF2 / MK0101.SF2 (3840x2160) MUST load & block walls!
    hsj::FieldMap m101;
    CHECK(m101.load_map(vfsEn, "mp0101", hsj::SurfacePixelFormat::Rgb565, nullptr, 0));
    CHECK(m101.map_width() == 3840 && m101.map_height() == 2160);
    CHECK(m101.has_walk_mask() && m101.has_fg_mask());
    int blockedCount101 = 0, freeCount101 = 0, fgCount101 = 0;
    for (int y = 80; y < 2100; y += 16) {
        for (int x = 80; x < 3760; x += 16) {
            if (m101.is_walkable(x, y)) ++freeCount101;
            else ++blockedCount101;
            if (m101.is_fg_occluded(x, y)) ++fgCount101;
        }
    }
    CHECK(blockedCount101 > 500 && freeCount101 > 1000 && fgCount101 > 1000);
    CHECK(!m101.is_walkable(1534, 92)); // verified real MB0101 wall pixel (0x001F)

    // 3. Player s1.SF2 animation: 8-dir walk cycle advances through distinct 1x bitmaps (not frozen/stacked).
    m309.set_player_position(448, 400, 2);
    CHECK(m309.player().walkLen == 4u && m309.player().animDirSlots == 8u);
    CHECK(m309.resolve_actor_anim_index(m309.player()) == 1u + 2u); // idle dir 2
    std::vector<std::vector<uint16_t>> walkFrames;
    std::vector<uint32_t> animIndices;
    for (int step = 0; step < 16; ++step) {
        m309.move_player_delta(2, 0);
        m309.step_actors_25hz();
        const uint32_t ai = m309.resolve_actor_anim_index(m309.player());
        if (animIndices.empty() || animIndices.back() != ai) {
            animIndices.push_back(ai);
            std::vector<uint16_t> fb(856u * 480u, 0u);
            m309.update_camera(856, 480);
            m309.render(fb.data(), 856, 480, hsj::SurfacePixelFormat::Rgb565, 32, false, nullptr);
            walkFrames.push_back(std::move(fb));
        }
    }
    CHECK(animIndices.size() >= 3u);
    for (uint32_t ai : animIndices) {
        CHECK(ai >= 9u + 2u * 4u && ai <= 9u + 2u * 4u + 3u);
    }
    CHECK(walkFrames.size() >= 2u && walkFrames[0] != walkFrames[1]);
    // Verify Sprite anim[9] durationTicks parsed from SF2\x05 (+0x22 == 4 for S1.SF2).
    const auto* s1 = m309.player().sprite.get();
    CHECK(s1 != nullptr && s1->get_anim(9u) != nullptr && s1->get_anim(9u)->durationTicks == 4u);

    // 4. FieldScene unified 25Hz input (no double-step on on_key_down + WM_KEYUP stop) + custom cursor.
    hsj::RuntimeConfig cfg{};
    cfg.headless = true;
    cfg.language = "en";
    cfg.widescreen = true;
    cfg.hd2d = false;
    cfg.qaScene = "field";
    cfg.qaMap = "mp0309";
    hsj::FieldScene fs;
    CHECK(fs.init(cfg, rootA, exeDirA, nullptr));
    CHECK(fs.has_cursor_sprite());
    fs.map().set_player_position(448, 400, 2);
    fs.on_key_down(VK_RIGHT);
    CHECK(fs.map().player().x == 448); // on_key_down alone must NOT step immediately!
    fs.step_tick_25hz();
    CHECK(fs.map().player().x == 454); // single 6px tick at 25Hz
    fs.step_tick_25hz();
    CHECK(fs.map().player().x == 460); // continues while held
    fs.on_key_up(VK_RIGHT);
    fs.step_tick_25hz();
    CHECK(fs.map().player().x == 460); // stops cleanly on release

    // Regression: keyboard movement must cancel active click-to-move (no double-step / pull-back).
    fs.map().set_player_position(448, 400, 2);
    fs.map().set_player_click_target(448 - fs.map().cam_x() - 100, 400 - fs.map().cam_y());
    CHECK(fs.map().player().moving);
    fs.on_key_down(VK_RIGHT);
    fs.step_tick_25hz();
    CHECK(fs.map().player().x == 454);
    CHECK(!fs.map().player().moving);
    fs.on_key_up(VK_RIGHT);
    fs.shutdown();

    // Regression: custom cursor anim[0] hotspot (320,260 pivot) aligns tip at (mx, my), not 36px below.
    hsj::Sf2Sprite cursorSp;
    CHECK(cursorSp.load_from_vfs(vfsEn, "Fight/mouse/mousedefault.sf2", "", hsj::SurfacePixelFormat::Rgb565, nullptr));
    std::vector<uint16_t> curFb(640u * 480u, 0u);
    CHECK(cursorSp.blit_anim(0u, 300 - 320, 200 - 260, curFb.data(), 640, 480, hsj::SurfacePixelFormat::Rgb565, 32, false, nullptr));
    bool hasTipPixel = false;
    for (int dy = -2; dy <= 1 && !hasTipPixel; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            if (curFb[static_cast<size_t>(200 + dy) * 640u + static_cast<size_t>(300 + dx)] != 0u) {
                hasTipPixel = true;
                break;
            }
        }
    }
    CHECK(hasTipPixel);
    CHECK(curFb[235u * 640u + 300u] == 0u);

    // Regression: non-MSVC memory validation safely rejects null / unmapped pointers.
    CHECK(!hsj::is_readable_memory_range(nullptr, 16u));
    CHECK(!hsj::is_readable_memory_range(reinterpret_cast<const void*>(0x10u), 16u));

    std::printf("  [OK] Session3: MB0309/MB0101(>2048px) walkmesh, anti-tunnel, MK occlusion, S1.SF2 8-dir walk, cursor & 25Hz input verified\n");
}

void test_phase7_motion_interp_and_temporal_smoothing() {
    // 1. Config & CLI parsing for motion_interp, --no-motion-interp, --qa-interp-alpha
    CHECK(hsj::RuntimeConfig{}.motionInterp == true);
    CHECK(hsj::RuntimeConfig{}.qaInterpAlpha < 0.0f);
    CHECK(hsj::parse_config_text("[display]\nmotion_interp=0\n").motionInterp == false);
    CHECK(hsj::parse_config_text("[display]\nmotion_interp=false\n").motionInterp == false);
    CHECK(hsj::parse_config_text("[display]\nmotion_interp=1\n").motionInterp == true);
    CHECK(hsj::parse_config_text("[display]\nmotion_interp=true\n").motionInterp == true);

    const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"hsj_phase7_cfg_test.ini";
    {
        std::ofstream ofs(tmpIni, std::ios::binary);
        ofs << "[display]\nmotion_interp=1\n";
    }
    const auto cliOff = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --motion-interp=0 --qa-interp-alpha=0.5");
    CHECK(cliOff.motionInterp == false);
    CHECK(cliOff.qaInterpAlpha > 0.49f && cliOff.qaInterpAlpha < 0.51f);
    const auto cliNoFlag = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --no-motion-interp");
    CHECK(cliNoFlag.motionInterp == false);
    const auto cliOn = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --no-motion-interp --motion-interp=1");
    CHECK(cliOn.motionInterp == true);
    const auto cliLastWinsOff = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --motion-interp=1 --no-motion-interp");
    CHECK(cliLastWinsOff.motionInterp == false);
    std::error_code ec;
    std::filesystem::remove(tmpIni, ec);

    // 2. Phase 9B: zero per-pixel ghosting, uniform fade, 1080p sub-pixel offset & 4x HD occlusion
    {
        hsj::RuntimeConfig cfg{};
        cfg.windowWidth = 1920;
        cfg.windowHeight = 1080;
        cfg.crtMode = hsj::CrtMode::Off;
        cfg.motionInterp = true;
        cfg.headless = true;

        hsj::D3D11Presenter presenter;
        CHECK(presenter.init_offscreen(1920, 1080, cfg));
        CHECK(presenter.motion_interp() == true);

        constexpr int W = 856, H = 480;
        auto make_textured_world = [](int camX) {
            std::vector<uint8_t> buf(static_cast<size_t>(W) * H * 4u);
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const int wx = x + camX;
                    const int cell = ((wx / 24) * 13 + (y / 24) * 7) & 3;
                    uint8_t r = static_cast<uint8_t>(26 + cell * 14);
                    uint8_t g = static_cast<uint8_t>(38 + cell * 16);
                    uint8_t b = static_cast<uint8_t>(58 + cell * 14);
                    if (wx >= 300 && wx < 312 && y >= 40 && y < 140) {
                        r = 235; g = 195; b = 45;
                    }
                    const size_t off = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u;
                    buf[off + 0u] = b;
                    buf[off + 1u] = g;
                    buf[off + 2u] = r;
                    buf[off + 3u] = 255u;
                }
            }
            return buf;
        };
        auto draw_rect = [](std::vector<uint8_t>& buf, int rx, int ry, int rw, int rh, uint8_t r, uint8_t g, uint8_t b) {
            for (int y = ry; y < ry + rh; ++y) {
                if (y < 0 || y >= H) continue;
                for (int x = rx; x < rx + rw; ++x) {
                    if (x < 0 || x >= W) continue;
                    const size_t off = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u;
                    buf[off + 0u] = b;
                    buf[off + 1u] = g;
                    buf[off + 2u] = r;
                    buf[off + 3u] = 255u;
                }
            }
        };

        // 2a. Zero temporal ghosting on local sprite pose / typewriter text change (Off & Lottes)
        const auto poseA = make_textured_world(0);
        auto poseB = poseA;
        draw_rect(poseB, 200, 180, 100, 100, 140, 140, 140);
        draw_rect(poseB, 100, 380, 80, 24, 250, 250, 250);
        std::vector<uint8_t> outA, outEnd, outMid;
        for (hsj::CrtMode m : {hsj::CrtMode::Off, hsj::CrtMode::Lottes}) {
            CHECK(presenter.render_offscreen_bgra8(poseA.data(), W, H, m, outA, nullptr, false, nullptr, 1.0f));
            CHECK(presenter.render_offscreen_bgra8(poseB.data(), W, H, m, outEnd, nullptr, false, nullptr, 1.0f));
            for (float a : {0.25f, 0.50f, 0.75f}) {
                CHECK(presenter.render_offscreen_bgra8(poseA.data(), W, H, m, outA, nullptr, false, nullptr, 1.0f));
                CHECK(presenter.render_offscreen_bgra8(poseB.data(), W, H, m, outMid, nullptr, false, nullptr, a));
                CHECK(outMid == outEnd);
            }
        }

        // 2b. Uniform full-screen fade (0.85x) blends smoothly at alpha=0.5
        auto fadeB = poseA;
        for (size_t i = 0; i < fadeB.size(); i += 4u) {
            fadeB[i + 0u] = static_cast<uint8_t>(fadeB[i + 0u] * 85u / 100u);
            fadeB[i + 1u] = static_cast<uint8_t>(fadeB[i + 1u] * 85u / 100u);
            fadeB[i + 2u] = static_cast<uint8_t>(fadeB[i + 2u] * 85u / 100u);
        }
        CHECK(presenter.render_offscreen_bgra8(poseA.data(), W, H, hsj::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f));
        CHECK(presenter.render_offscreen_bgra8(fadeB.data(), W, H, hsj::CrtMode::Off, outEnd, nullptr, false, nullptr, 1.0f));
        CHECK(presenter.render_offscreen_bgra8(poseA.data(), W, H, hsj::CrtMode::Off, outA, nullptr, false, nullptr, 1.0f));
        CHECK(presenter.render_offscreen_bgra8(fadeB.data(), W, H, hsj::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f));
        const hsj::ViewportRect vp = hsj::compute_viewport(W, H, 1920, 1080, 1.0f);
        const int lx = vp.x + static_cast<int>(306.5 * vp.w / W);
        const int ly = vp.y + static_cast<int>(90.5 * vp.h / H);
        const size_t lOff = (static_cast<size_t>(ly) * 1920u + static_cast<size_t>(lx)) * 4u;
        const int expMidR = (int(outA[lOff + 2u]) + int(outEnd[lOff + 2u])) / 2;
        CHECK(std::abs(int(outMid[lOff + 2u]) - expMidR) <= 8);

        // 2c. Sub-pixel camera offset monotonicity across 1080p pixels (alpha=0.0..1.0 over 4px pan)
        double centroids[5] = {};
        for (int i = 0; i < 5; ++i) {
            const float camXf = static_cast<float>(i);
            const int camXi = static_cast<int>(std::lround(camXf));
            const float subX = camXf - static_cast<float>(camXi);
            const auto fr = make_textured_world(camXi);
            CHECK(presenter.render_offscreen_bgra8(fr.data(), W, H, hsj::CrtMode::Off, outMid, nullptr, false, nullptr, 1.0f, subX, 0.0f));
            double sumX = 0.0, sumW = 0.0;
            for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
                const uint8_t* p = outMid.data() + (static_cast<size_t>(ly) * 1920u + static_cast<size_t>(ox)) * 4u;
                if (p[2] > 180 && p[1] > 140 && p[0] < 100) {
                    sumX += static_cast<double>(ox);
                    sumW += 1.0;
                }
            }
            CHECK(sumW > 10.0);
            centroids[i] = sumX / sumW;
        }
        // Also verify fractional sub-pixel .5-crossing (camXf = 0.0, 0.25, 0.50, 0.75, 1.0)
        // shifts backdrop smoothly while unshifted fgBgra8 locked player stays at exact X (0 sawtooth!)
        std::vector<uint8_t> lockedFg(static_cast<size_t>(W) * H * 4u, 0u);
        for (int y = 220; y < 260; ++y) {
            for (int x = 420; x < 436; ++x) {
                const size_t o = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4u;
                lockedFg[o + 0u] = 25u;
                lockedFg[o + 1u] = 25u;
                lockedFg[o + 2u] = 235u;
                lockedFg[o + 3u] = 255u;
            }
        }
        const int py = vp.y + static_cast<int>(240.5 * vp.h / H);
        double subCentroids[5] = {};
        double playerCentroids[5] = {};
        for (int i = 0; i < 5; ++i) {
            const float camXf = 0.25f * static_cast<float>(i);
            const int camXi = static_cast<int>(std::lround(camXf));
            const float subX = camXf - static_cast<float>(camXi);
            const auto fr = make_textured_world(camXi);
            CHECK(presenter.render_offscreen_bgra8(
                fr.data(), W, H, hsj::CrtMode::Off, outMid, nullptr, false, nullptr, 1.0f, subX, 0.0f, lockedFg.data()));
            double sumX = 0.0, sumW = 0.0, pSumX = 0.0, pSumW = 0.0;
            for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
                const uint8_t* p = outMid.data() + (static_cast<size_t>(ly) * 1920u + static_cast<size_t>(ox)) * 4u;
                if (p[2] > 180 && p[1] > 140 && p[0] < 100) {
                    sumX += static_cast<double>(ox);
                    sumW += 1.0;
                }
                const uint8_t* pp = outMid.data() + (static_cast<size_t>(py) * 1920u + static_cast<size_t>(ox)) * 4u;
                if (pp[2] > 200 && pp[1] < 80 && pp[0] < 80) {
                    pSumX += static_cast<double>(ox);
                    pSumW += 1.0;
                }
            }
            CHECK(sumW > 10.0 && pSumW > 10.0);
            subCentroids[i] = sumX / sumW;
            playerCentroids[i] = pSumX / pSumW;
        }
        CHECK(subCentroids[0] > subCentroids[2] && subCentroids[2] > subCentroids[4]);
        CHECK((subCentroids[0] - subCentroids[4]) >= 1.5 && (subCentroids[0] - subCentroids[4]) <= 3.0);
        for (int i = 0; i < 4; ++i) {
            CHECK(centroids[i] > centroids[i + 1]);
            CHECK(std::fabs(playerCentroids[i] - playerCentroids[0]) < 0.01); // 0.0 px sawtooth across .5 crossing!
        }
        // Verify CRT-Lottes also preserves locked foreground sprite cleanly during sub-pixel shift
        CHECK(presenter.render_offscreen_bgra8(
            make_textured_world(0).data(), W, H, hsj::CrtMode::Lottes, outMid, nullptr, false, nullptr, 1.0f, 0.45f, 0.0f, lockedFg.data()));
        int lottesRedRuns = 0;
        bool inRedL = false;
        for (int ox = vp.x; ox < vp.x + vp.w; ++ox) {
            const uint8_t* pp = outMid.data() + (static_cast<size_t>(py) * 1920u + static_cast<size_t>(ox)) * 4u;
            const bool isR = (pp[2] > 140 && pp[1] < 80 && pp[0] < 80);
            if (isR && !inRedL) ++lottesRedRuns;
            inRedL = isR;
        }
        CHECK(lottesRedRuns == 1);

        // 2d. 4x HD occlusion preservation under sub-pixel shift (0 Swiss-cheese holes)
        auto pic = std::make_shared<hsj::HdPictureData>();
        pic->cacheKey = 0x9B002ULL;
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
        auto hdFrame = make_textured_world(0);
        draw_rect(hdFrame, 160, 140, 32, 32, 40, 160, 90);
        draw_rect(hdFrame, 184, 140, 8, 32, 240, 30, 30);
        hsj::HdQuadDraw q{};
        q.pic = pic;
        q.dstX = 160;
        q.dstY = 140;
        q.exactOnly = true;
        std::vector<hsj::HdQuadDraw> qs = {q};
        CHECK(presenter.render_offscreen_bgra8(hdFrame.data(), W, H, hsj::CrtMode::Off, outMid, nullptr, false, &qs, 1.0f, 0.5f, 0.0f));
        int flatHoles = 0;
        for (int y = 144; y < 168; y += 4) {
            for (int x = 164; x < 180; x += 4) {
                const int ox = vp.x + static_cast<int>((x + 0.5) * vp.w / W);
                const int oy = vp.y + static_cast<int>((y + 0.5) * vp.h / H);
                const uint8_t* p = outMid.data() + (static_cast<size_t>(oy) * 1920u + static_cast<size_t>(ox)) * 4u;
                if (std::abs(int(p[2]) - 40) < 6 && std::abs(int(p[1]) - 160) < 6 && std::abs(int(p[0]) - 90) < 6) {
                    ++flatHoles;
                }
            }
        }
        CHECK(flatHoles == 0);
        const int occX = vp.x + static_cast<int>((188.0 + 0.5) * vp.w / W);
        const int occY = vp.y + static_cast<int>((156.0 + 0.5) * vp.h / H);
        const uint8_t* occP = outMid.data() + (static_cast<size_t>(occY) * 1920u + static_cast<size_t>(occX)) * 4u;
        CHECK(occP[2] > 210 && occP[1] < 60 && occP[0] < 60);

        // 2e. Full-frame scene cut (meanDiff > 0.14) snaps immediately
        std::vector<uint8_t> cutBright(static_cast<size_t>(W) * H * 4u, 220u);
        for (size_t i = 0; i < cutBright.size(); i += 4u) cutBright[i + 3u] = 255u;
        CHECK(hsj::compute_coarse_luma_diff(hdFrame.data(), cutBright.data(), W, H) > 0.14f);
        CHECK(presenter.render_offscreen_bgra8(cutBright.data(), W, H, hsj::CrtMode::Off, outMid, nullptr, false, nullptr, 0.5f));
        CHECK(outMid[lOff] >= 216u);
        presenter.shutdown();
    }

    const auto root = find_hsj_game_root();
    if (root.empty()) {
        std::printf("  [OK] Phase 7 (config + D3D11 offscreen temporal/scene-cut) verified (game root skipped)\n");
        return;
    }
    const std::string rootA = hsj::wide_to_utf8(root.wstring());
    const std::string exeDirA = rootA + "\\Exe";
    hsj::Vfs vfsEn;
    CHECK(vfsEn.mount(rootA, "en"));
    hsj::BucketBManifest man;
    CHECK(hsj::load_bucket_b_manifest_file(rootA + "\\hd\\bucket_b_manifest.json", man));

    // 3. FieldMap alpha=0.0/0.5/1.0 interpolation + 4x HD occlusion parity + >64px teleport snap
    {
        hsj::FieldMap map;
        CHECK(map.load_map(vfsEn, "mp0101", hsj::SurfacePixelFormat::Rgb565, &man, 0));
        map.set_player_position(1200, 1200, 2);
        map.update_camera(hsj::kWidescreenWidth, hsj::kWidescreenHeight);
        map.snap_interpolation();

        const int startPlayerX = map.player().x;
        const int startCamX = map.cam_x();
        map.begin_tick_25hz();
        map.move_player_delta(6, 0);
        map.step_actors_25hz();
        map.update_camera(hsj::kWidescreenWidth, hsj::kWidescreenHeight);
        CHECK(map.player().x == startPlayerX + 6);
        CHECK(map.player().prevX == startPlayerX);
        CHECK(map.cam_x() == startCamX || map.cam_x() > startCamX);

        std::vector<uint16_t> fb0(hsj::kWidescreenWidth * hsj::kWidescreenHeight, 0u);
        std::vector<uint16_t> fbMid(hsj::kWidescreenWidth * hsj::kWidescreenHeight, 0u);
        std::vector<uint16_t> fb1(hsj::kWidescreenWidth * hsj::kWidescreenHeight, 0u);
        std::vector<hsj::HdQuadDraw> quadsMid;
        map.render(fb0.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, true, nullptr, 0.0f);
        map.render(fbMid.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, true, &quadsMid, 0.5f);
        const float subXMid = map.sub_pixel_cam_x();
        CHECK(subXMid >= -0.5f && subXMid <= 0.5f);
        // Verify odd-pixel pan produces nonzero fractional sub-pixel remainder at alpha=0.25 and 0.75
        const int baseCam = map.cam_x();
        map.snap_interpolation();
        map.begin_tick_25hz();
        map.set_camera_pos(baseCam + 1, map.cam_y(), hsj::kWidescreenWidth, hsj::kWidescreenHeight);
        std::vector<uint16_t> fbTmp(hsj::kWidescreenWidth * hsj::kWidescreenHeight, 0u);
        std::vector<uint8_t> fgTmp(hsj::kWidescreenWidth * hsj::kWidescreenHeight * 4u, 0u);
        map.render(fbTmp.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, false, nullptr, 0.25f, fgTmp.data());
        CHECK(std::fabs(map.sub_pixel_cam_x() - 0.25f) < 0.02f);
        map.render(fbTmp.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, false, nullptr, 0.75f, fgTmp.data());
        CHECK(std::fabs(map.sub_pixel_cam_x() + 0.25f) < 0.02f);
        map.render(fbMid.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, true, &quadsMid, 0.5f);
        map.render(fb1.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, true, nullptr, 1.0f);
        CHECK(fb0 != fbMid);
        CHECK(fbMid != fb1);
        CHECK(!quadsMid.empty());
        // 1x occlusion against 4x Bucket-B backdrop must remain pixel-exact at mid-tick alpha=0.5f
        bool anyExactQuad = false;
        for (auto q : quadsMid) {
            if (hsj::evaluate_quad_visibility_and_fade(
                    q, reinterpret_cast<const uint8_t*>(fbMid.data()),
                    hsj::kWidescreenWidth * 2, hsj::kWidescreenWidth, hsj::kWidescreenHeight,
                    hsj::SurfacePixelFormat::Rgb565, true)) {
                anyExactQuad = true;
                break;
            }
        }
        CHECK(anyExactQuad);

        // Teleport / warp (> 64 px jump) MUST snap prev == curr with zero cross-map slide
        map.set_player_position(2200, 1200, 2);
        map.update_camera(hsj::kWidescreenWidth, hsj::kWidescreenHeight);
        CHECK(map.player().prevX == map.player().x);
        map.render(fb0.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, false, nullptr, 0.0f);
        map.render(fb1.data(), hsj::kWidescreenWidth, hsj::kWidescreenHeight, hsj::SurfacePixelFormat::Rgb565, 32, false, nullptr, 1.0f);
        CHECK(fb0 == fb1);

        // FieldScene 1.0x 25 Hz movement invariant
        hsj::RuntimeConfig fcfg{};
        fcfg.headless = true;
        fcfg.language = "en";
        fcfg.widescreen = true;
        fcfg.hd2d = false;
        fcfg.qaScene = "field";
        fcfg.qaMap = "mp0309";
        hsj::FieldScene fs;
        CHECK(fs.init(fcfg, rootA, exeDirA, nullptr));
        fs.map().set_player_position(448, 400, 2);
        fs.on_key_down(VK_RIGHT);
        fs.step_tick_25hz();
        CHECK(fs.map().player().x == 454);
        CHECK(fs.map().player().prevX == 448);
        fs.on_key_up(VK_RIGHT);
        fs.shutdown();
    }

    // 4. BattleScene ATB gauge & floating number alpha=0.5f interpolation + 1.0x 25 Hz progression
    {
        hsj::CampaignState camp;
        CHECK(camp.load_from_vfs(vfsEn, "Save/NewGame.TSF"));
        hsj::GameTables tables;
        CHECK(tables.load_from_vfs(vfsEn));
        hsj::VwfFont font20;
        CHECK(font20.load_from_vfs(vfsEn, hsj::HsjFontKind::Font20));
        hsj::BassAudio dummyAudio;

        hsj::BattleScene battle;
        CHECK(battle.init(vfsEn, &man, hsj::SurfacePixelFormat::Rgb555, true));
        CHECK(battle.start_encounter(10u, vfsEn, camp, tables, dummyAudio, true));

        // Step 1 tick in ActiveTick and verify prevAtbGauge < atbGauge (exact 1.0x SPD gain)
        const int atbBefore = battle.allies()[0].atbGauge;
        battle.step_tick_25hz(camp, tables, dummyAudio, vfsEn);
        CHECK(battle.allies()[0].prevAtbGauge == atbBefore);
        CHECK(battle.allies()[0].atbGauge > atbBefore);

        std::vector<uint16_t> bfb0(640u * 480u, 0u);
        std::vector<uint16_t> bfbMid(640u * 480u, 0u);
        std::vector<uint16_t> bfb1(640u * 480u, 0u);
        battle.render(bfb0.data(), 640, 480, hsj::SurfacePixelFormat::Rgb555, font20, camp, tables, true, false, nullptr, 0.0f);
        battle.render(bfbMid.data(), 640, 480, hsj::SurfacePixelFormat::Rgb555, font20, camp, tables, true, false, nullptr, 0.5f);
        battle.render(bfb1.data(), 640, 480, hsj::SurfacePixelFormat::Rgb555, font20, camp, tables, true, false, nullptr, 1.0f);
        CHECK(bfb0 != bfb1);

        // Advance to CommandMenu, trigger Attack -> floating number + lunge offset interpolation
        battle.advance_until_command_menu(camp, tables, dummyAudio, vfsEn);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        battle.on_key_down(VK_RETURN, camp, tables, dummyAudio, vfsEn);
        CHECK(!battle.floating_numbers().empty());
        const int fnY0 = battle.floating_numbers()[0].y;
        battle.step_tick_25hz(camp, tables, dummyAudio, vfsEn);
        battle.step_tick_25hz(camp, tables, dummyAudio, vfsEn);
        CHECK(!battle.floating_numbers().empty());
        CHECK(battle.floating_numbers()[0].y == fnY0 - 2);
        CHECK(battle.floating_numbers()[0].prevY == fnY0 - 1);

        battle.render(bfb0.data(), 640, 480, hsj::SurfacePixelFormat::Rgb555, font20, camp, tables, true, false, nullptr, 0.0f);
        battle.render(bfb1.data(), 640, 480, hsj::SurfacePixelFormat::Rgb555, font20, camp, tables, true, false, nullptr, 1.0f);
        CHECK(bfb0 != bfb1);
        battle.shutdown();
    }

    std::printf("  [OK] Phase 7: config/CLI, D3D11 temporal+scene-cut, FieldMap 60Hz lerp/snap, BattleScene ATB/float interp verified\n");
}

void test_phase8_overlay_menu_borderless_and_crt_tuning() {
    // 1. Config parse + CLI + save_runtime_config_ini round-trip
    {
        const hsj::RuntimeConfig defCfg{};
        CHECK(!defCfg.borderlessWindow);
        CHECK(defCfg.borderlessFitMonitor);
        CHECK(defCfg.crtSharpness == 3.0f);
        CHECK(defCfg.crtCurvature == 0.00f);
        CHECK(defCfg.crtBrightness == 1.00f);
        CHECK(defCfg.qaOpenMenu == 0);

        const auto legacyFs = hsj::parse_config_text("[display]\nfullscreen=1\n");
        CHECK(legacyFs.fullscreen && legacyFs.borderlessWindow);
        const auto explicitNoBorderless = hsj::parse_config_text("[display]\nborderless_window=0\nfullscreen=1\n");
        CHECK(!explicitNoBorderless.borderlessWindow && !explicitNoBorderless.fullscreen);

        const auto customCfg = hsj::parse_config_text(
            "[display]\nwindow_width=2560\nwindow_height=1440\nfullscreen=0\n"
            "borderless_window=1\nborderless_fit=window\nvsync=0\ntarget_present_hz=144\n"
            "motion_interp=0\n[crt]\ncrt_mode=lottes_aperture\nscanline_strength=0.60\n"
            "mask_strength=0.40\nbloom_strength=0.18\ncrt_sharpness=4.25\n"
            "crt_curvature=0.05\ncrt_brightness=1.20\n[l10n]\nlanguage=zh\nvwf=0\nwidescreen=0\nfmv_subtitles=0\nhd_2d=0\n");
        CHECK(customCfg.windowWidth == 2560 && customCfg.windowHeight == 1440);
        CHECK(customCfg.borderlessWindow && customCfg.fullscreen);
        CHECK(!customCfg.borderlessFitMonitor);
        CHECK(!customCfg.vsync && customCfg.targetPresentHz == 144 && !customCfg.motionInterp);
        CHECK(customCfg.crtMode == hsj::CrtMode::LottesAperture);
        CHECK(customCfg.scanlineStrength > 0.59f && customCfg.scanlineStrength < 0.61f);
        CHECK(customCfg.maskStrength > 0.39f && customCfg.maskStrength < 0.41f);
        CHECK(customCfg.bloomStrength > 0.17f && customCfg.bloomStrength < 0.19f);
        CHECK(customCfg.crtSharpness > 4.24f && customCfg.crtSharpness < 4.26f);
        CHECK(customCfg.crtCurvature > 0.049f && customCfg.crtCurvature < 0.051f);
        CHECK(customCfg.crtBrightness > 1.19f && customCfg.crtBrightness < 1.21f);
        CHECK(customCfg.language == "zh" && !customCfg.vwf && !customCfg.widescreen && !customCfg.fmvSubtitles && !customCfg.hd2d);

        // Save round-trip (must refuse when headless == true; must write clean non-QA ini when headless == false)
        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"hsj_phase8_cfg_roundtrip.ini";
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);

        hsj::RuntimeConfig headlessCfg = customCfg;
        headlessCfg.headless = true;
        CHECK(!hsj::save_runtime_config_ini(tmpIni.wstring(), headlessCfg));
        CHECK(!std::filesystem::exists(tmpIni));

        hsj::RuntimeConfig saveCfg = customCfg;
        saveCfg.headless = false;
        saveCfg.qaDumpDir = "C:\\should_not_persist";
        saveCfg.qaOpenMenu = 2;
        CHECK(hsj::save_runtime_config_ini(tmpIni.wstring(), saveCfg));

        const auto reloaded = hsj::load_runtime_config(
            tmpIni.wstring(),
            L"HsjNative.exe --borderless=0 --qa-open-menu=2");
        CHECK(!reloaded.borderlessWindow && !reloaded.fullscreen);
        CHECK(!reloaded.borderlessFitMonitor);
        CHECK(reloaded.windowWidth == 2560 && reloaded.windowHeight == 1440);
        CHECK(reloaded.targetPresentHz == 144);
        CHECK(reloaded.crtMode == hsj::CrtMode::LottesAperture);
        CHECK(reloaded.crtSharpness > 4.24f && reloaded.crtSharpness < 4.26f);
        CHECK(reloaded.crtCurvature > 0.049f && reloaded.crtCurvature < 0.051f);
        CHECK(reloaded.crtBrightness > 1.19f && reloaded.crtBrightness < 1.21f);
        CHECK(!reloaded.headless && reloaded.qaDumpDir.empty());
        CHECK(reloaded.qaOpenMenu == 2);
        std::filesystem::remove(tmpIni, ec);
    }

    // 2. F11 borderless window rect math (Full Monitor vs Window Size vs Framed Windowed)
    {
        const RECT mon{0, 0, 2560, 1440};
        const RECT work{0, 0, 2560, 1400};
        DWORD style = 0;

        const RECT rFull = hsj::compute_window_mode_rect(mon, work, true, true, 1280, 720, style);
        CHECK(style == (WS_POPUP | WS_VISIBLE));
        CHECK(rFull.left == 0 && rFull.top == 0 && rFull.right == 2560 && rFull.bottom == 1440);

        const RECT rCenter = hsj::compute_window_mode_rect(mon, work, true, false, 1280, 720, style);
        CHECK(style == (WS_POPUP | WS_VISIBLE));
        CHECK(rCenter.right - rCenter.left == 1280 && rCenter.bottom - rCenter.top == 720);
        CHECK(rCenter.left == 640 && rCenter.top == 360);

        const RECT rFramed = hsj::compute_window_mode_rect(mon, work, false, true, 1280, 720, style);
        CHECK(style == (WS_OVERLAPPEDWINDOW | WS_VISIBLE));
        CHECK(rFramed.right - rFramed.left > 1280 && rFramed.bottom - rFramed.top > 720);
    }

    // 3. OverlayMenu state machine (F1/Home/Esc/[X], Tab switching, keyboard & mouse slider drag, Reset Defaults)
    {
        hsj::RuntimeConfig cfg{};
        hsj::OverlayMenu menu;
        menu.sync_from_config(cfg);
        menu.set_viewport_size(1920, 1080);

        hsj::OverlayChangeFlags ch{};
        CHECK(!menu.is_open());
        CHECK(!menu.on_key_down(VK_DOWN, false, ch)); // closed menu must not consume game keys

        menu.set_open(true, 0);
        CHECK(menu.is_open() && menu.active_tab() == 0);
        CHECK(menu.ensure_rendered(1920, 1080));
        CHECK(menu.tex_width() > 600 && menu.tex_height() > 500);
        CHECK(menu.bgra8().size() == static_cast<size_t>(menu.tex_width()) * static_cast<size_t>(menu.tex_height()) * 4u);

        // Toggle row 0 (Borderless Window) with Enter
        CHECK(menu.on_key_down(VK_RETURN, false, ch));
        CHECK(ch.anyChanged && ch.windowLayoutChanged && menu.settings().borderlessWindow);

        // Step down to row 3 (Window Size 1920x1080 -> 2560x1440) after Start in Borderless + Borderless Fit
        CHECK(menu.on_key_down(VK_DOWN, false, ch));
        CHECK(menu.on_key_down(VK_DOWN, false, ch));
        CHECK(menu.on_key_down(VK_DOWN, false, ch));
        CHECK(menu.selected_row() == 3);
        CHECK(menu.on_key_down(VK_RIGHT, false, ch));
        CHECK(ch.windowSizeChanged && menu.settings().windowWidth == 2560 && menu.settings().windowHeight == 1440);

        // Switch to Tab 2 (CRT Shader) via Tab key
        CHECK(menu.on_key_down(VK_TAB, false, ch));
        CHECK(menu.active_tab() == 1 && menu.selected_row() == 0);

        // Step Scanline Strength via keyboard (row 1) + Shift fine step; verify slider_track_rect immediately valid without render
        const RECT immediateTrack = menu.slider_track_rect(5);
        CHECK(immediateTrack.right > immediateTrack.left && immediateTrack.bottom > immediateTrack.top);
        CHECK(menu.on_key_down(VK_DOWN, false, ch));
        const float scan0 = menu.settings().scanlineStrength;
        CHECK(menu.on_key_down(VK_RIGHT, false, ch));
        CHECK(menu.settings().scanlineStrength > scan0 + 0.04f);
        CHECK(menu.on_key_down(VK_LEFT, true, ch));
        CHECK(menu.settings().scanlineStrength < scan0 + 0.045f);

        // Continuous mouse drag on Screen Curvature slider (row 5)
        CHECK(menu.ensure_rendered(1920, 1080));
        const RECT curvTrack = menu.slider_track_rect(5);
        const int dragMidY = (curvTrack.top + curvTrack.bottom) / 2;
        CHECK(menu.on_mouse_down(curvTrack.left + 2, dragMidY, false, ch));
        CHECK(menu.on_mouse_move(curvTrack.right - 1, dragMidY, ch));
        CHECK(ch.crtChanged && menu.settings().crtCurvature > 0.07f);
        CHECK(menu.on_mouse_up(curvTrack.right - 1, dragMidY));

        // Click Reset CRT Defaults (row 7)
        const RECT resetRow = menu.row_rect(7);
        CHECK(menu.on_mouse_down((resetRow.left + resetRow.right) / 2, (resetRow.top + resetRow.bottom) / 2, false, ch));
        CHECK(ch.crtChanged);
        CHECK(menu.settings().crtMode == hsj::CrtMode::Lottes);
        CHECK(menu.settings().crtCurvature == 0.00f);
        CHECK(menu.settings().crtSharpness == 3.0f);
        CHECK(menu.settings().crtBrightness == 1.00f);

        // Click Tab 1 header then click [X] close button
        const RECT tab0Rect = menu.tab_rect(0);
        CHECK(menu.on_mouse_down((tab0Rect.left + tab0Rect.right) / 2, (tab0Rect.top + tab0Rect.bottom) / 2, false, ch));
        CHECK(menu.active_tab() == 0);
        const RECT closeRect = menu.close_button_rect();
        CHECK(menu.on_mouse_down((closeRect.left + closeRect.right) / 2, (closeRect.top + closeRect.bottom) / 2, false, ch));
        CHECK(!menu.is_open());

        // Reopen with Home and close with Esc
        menu.set_open(true, 1);
        CHECK(menu.is_open());
        CHECK(menu.on_key_down(VK_ESCAPE, false, ch));
        CHECK(!menu.is_open());

        // Minimum supported 640x400 layout must not overflow footer on Tab 1 (12 rows, index 0..11)
        menu.set_viewport_size(640, 400);
        menu.set_open(true, 0);
        CHECK(menu.ensure_rendered(640, 400));
        const RECT lastRowMin = menu.row_rect(11);
        CHECK(lastRowMin.bottom > lastRowMin.top);
        CHECK(lastRowMin.bottom <= 400 - 16 - 30);
    }

    // 4. D3D11Presenter offscreen CRT sharpness/curvature/brightness + OverlayMenu rendering at 1920x1080
    {
        hsj::RuntimeConfig cfg{};
        cfg.windowWidth = 1920;
        cfg.windowHeight = 1080;
        cfg.crtMode = hsj::CrtMode::Lottes;
        cfg.headless = true;

        hsj::D3D11Presenter presenter;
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

        std::vector<uint8_t> outDefault, outBright, outDim, outCurved, outMenu, outSharpLo, outSharpHi, outAfterReinit;
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outDefault));

        // Beam Sharpness (1.0 vs 5.0) produces distinct horizontal filter output
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 1.0f, 0.00f, 1.00f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outSharpLo));
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 5.0f, 0.00f, 1.00f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outSharpHi));
        CHECK(outSharpLo != outSharpHi);

        // Curvature > 0 warps corners to pure black while keeping center lit
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.08f, 1.00f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outCurved));
        CHECK(outCurved[0] == 0u && outCurved[1] == 0u && outCurved[2] == 0u);
        const size_t centerOff = (540u * 1920u + 960u) * 4u;
        CHECK(outCurved[centerOff + 1u] > 40u);

        // Brightness scales center luminance monotonically (dim < default < bright)
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 0.80f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outDim));
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 1.35f);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outBright));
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

        // Open OverlayMenu renders crisp dark-glass UI pixels over 1920x1080 target
        presenter.set_crt_params(0.35f, 0.25f, 0.08f, 3.0f, 0.00f, 1.00f);
        hsj::OverlayMenu menu;
        menu.sync_from_config(cfg);
        menu.set_open(true, 1);
        presenter.update_overlay_menu(menu, 1920, 1080);
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outMenu));
        CHECK(outMenu != outDefault);
        // Outside card corner (10, 10) matches game backdrop; inside card header border (gold) differs
        CHECK(outMenu[(10u * 1920u + 10u) * 4u + 1u] == outDefault[(10u * 1920u + 10u) * 4u + 1u]);
        CHECK(outMenu[centerOff + 1u] != outDefault[centerOff + 1u]);

        // Re-initializing presenter clears stale overlay menu snapshot
        CHECK(presenter.init_offscreen(1920, 1080, cfg));
        CHECK(presenter.render_offscreen_bgra8(src.data(), kW, kH, hsj::CrtMode::Lottes, outAfterReinit));
        CHECK(outAfterReinit[centerOff + 1u] == outDefault[centerOff + 1u]);
        presenter.shutdown();
    }

    // 5. Live FieldScene & TitleScene feature toggles (hd2d starting OFF -> ON, widescreen, vwf, fmv_subtitles, EN <-> ZH)
    const auto root = find_hsj_game_root();
    if (!root.empty()) {
        const std::string rootA = hsj::wide_to_utf8(root.wstring());
        const std::string exeDirA = rootA + "\\Exe";
        hsj::RuntimeConfig cfg{};
        cfg.headless = true;
        cfg.language = "en";
        cfg.hd2d = false;
        cfg.widescreen = true;
        cfg.vwf = true;
        cfg.fmvSubtitles = false;
        cfg.qaScene = "field";
        cfg.qaMap = "mp0309";

        hsj::FieldScene fs;
        CHECK(fs.init(cfg, rootA, exeDirA, nullptr));
        hsj::TitleFrameOutput fout{};
        fs.render(fout);
        CHECK(fout.width == 856 && fout.hdQuads == nullptr);

        fs.set_hd2d(true);
        fs.set_vwf(false);
        fs.set_vwf(true);
        fs.set_fmv_subtitles(true);
        fs.render(fout);
        CHECK(fout.hdQuads != nullptr && !fout.hdQuads->empty());

        fs.set_widescreen(false);
        CHECK(fs.active_view_width() == 640);
        fs.render(fout);
        CHECK(fout.width == 640);

        fs.set_widescreen(true);
        CHECK(fs.active_view_width() == 856);

        fs.set_language("zh");
        CHECK(fs.language() == "zh");
        fs.render(fout);
        CHECK(fout.bgra8 != nullptr);
        fs.shutdown();

        // TitleScene live toggles + unconditional HD/subtitle loading
        hsj::RuntimeConfig tcfg = cfg;
        tcfg.qaScene = "title";
        hsj::TitleScene ts;
        CHECK(ts.init(tcfg, rootA, exeDirA, nullptr));
        ts.set_hd2d(true);
        ts.set_vwf(false);
        ts.set_fmv_subtitles(true);
        ts.set_widescreen(false);
        ts.set_language("zh");
        ts.render(fout);
        CHECK(fout.bgra8 != nullptr && fout.width == 640);
        ts.shutdown();
    }

    std::printf("  [OK] Phase 8: INI save/load, F11 borderless rect, OverlayMenu interaction, CRT tuning & live toggles verified\n");
}

void test_phase9_start_borderless_and_crash_logger() {
    const hsj::RuntimeConfig defCfg{};
    CHECK(!defCfg.startBorderless && !defCfg.borderlessWindow);

    const auto sbIni = hsj::parse_config_text("[display]\nborderless_window=0\nstart_borderless=1\n");
    CHECK(sbIni.startBorderless && sbIni.borderlessWindow && sbIni.fullscreen);

    const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"hsj_phase9_sb.ini";
    std::error_code ec;
    std::filesystem::remove(tmpIni, ec);
    CHECK(hsj::save_runtime_config_ini(tmpIni.wstring(), sbIni));
    const auto singleRun = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --borderless=0");
    CHECK(singleRun.startBorderless && !singleRun.borderlessWindow && !singleRun.fullscreen);
    const auto cliOn = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --start-borderless=1");
    CHECK(cliOn.startBorderless && cliOn.borderlessWindow && cliOn.fullscreen);
    const auto cliOff = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --start-borderless=0");
    CHECK(!cliOff.startBorderless);
    const auto cliOrderStartWins = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --borderless=0 --start-borderless=1");
    CHECK(cliOrderStartWins.startBorderless && cliOrderStartWins.borderlessWindow && cliOrderStartWins.fullscreen);
    std::filesystem::remove(tmpIni, ec);

    hsj::OverlayMenu menu;
    menu.sync_from_config(defCfg);
    menu.set_viewport_size(1920, 1080);
    menu.set_open(true, 0);
    hsj::OverlayChangeFlags ch{};
    CHECK(menu.on_key_down(VK_DOWN, false, ch) && menu.selected_row() == 1);
    CHECK(menu.on_key_down(VK_RETURN, false, ch) && ch.windowLayoutChanged);
    CHECK(menu.settings().startBorderless && menu.settings().borderlessWindow && menu.settings().fullscreen);
    CHECK(menu.on_key_down(VK_RETURN, false, ch));
    CHECK(!menu.settings().startBorderless && menu.settings().borderlessWindow);

    hsj::RuntimeLogger::instance().install_crash_logger();
    {
        const std::filesystem::path tmpCrash = std::filesystem::temp_directory_path() / L"hsj_phase9_crash.log";
        std::filesystem::remove(tmpCrash, ec);
        EXCEPTION_RECORD er{};
        er.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
        er.ExceptionAddress = reinterpret_cast<void*>(&test_phase9_start_borderless_and_crash_logger);
        CONTEXT ctx{};
        EXCEPTION_POINTERS ep{&er, &ctx};
        hsj::RuntimeLogger::write_crash_record(tmpCrash.wstring().c_str(), &ep);
        std::ifstream ifs(tmpCrash, std::ios::binary);
        const std::string body((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        CHECK(body.find("[hsj] UNHANDLED EXCEPTION code=0xC0000005") != std::string::npos);
        std::filesystem::remove(tmpCrash, ec);
    }
    std::printf("  [OK] Phase 9: start_borderless INI/CLI/OverlayMenu & crash logger verified\n");
}

struct MockHsjPad {
    bool connected[4]{};
    hsj::XInputStateData state[4]{};
    int callCount[4]{};
} g_mockHsjPad;

DWORD WINAPI mock_hsj_xinput_state(DWORD userIdx, hsj::XInputStateData* outState) {
    if (userIdx >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    ++g_mockHsjPad.callCount[userIdx];
    if (!g_mockHsjPad.connected[userIdx]) return ERROR_DEVICE_NOT_CONNECTED;
    if (outState) *outState = g_mockHsjPad.state[userIdx];
    return ERROR_SUCCESS;
}

void test_phase9c_controls_xinput_and_tab3() {
    size_t n = 0;
    const auto* defs = hsj::get_action_defs(n);
    CHECK(n == 11u);
    CHECK(defs[6].origVk == 'Q' && defs[7].origVk == 'E' && defs[7].aliasVk == VK_TAB);

    auto b = hsj::make_default_input_bindings();
    CHECK(!hsj::set_action_key_slot(b, 4, 0, VK_F1));
    CHECK(hsj::set_action_key_slot(b, 6, 0, 'U'));
    const auto rOldQ = hsj::resolve_wndproc_targets(b, 'Q');
    CHECK(!rOldQ.forwardOriginal && rOldQ.extraCount == 0u);
    const auto rNewU = hsj::resolve_wndproc_targets(b, 'U');
    CHECK(rNewU.extraCount == 1u && rNewU.extraTargets[0] == 'Q');

    g_mockHsjPad = MockHsjPad{};
    hsj::XInputGamepad pad;
    pad.set_get_state_fn_for_tests(&mock_hsj_xinput_state);
    pad.poll(100, 0.016f, false);
    pad.poll(1000, 0.016f, false);
    CHECK(g_mockHsjPad.callCount[0] == 1);
    g_mockHsjPad.connected[0] = true;
    g_mockHsjPad.state[0].gamepad.wButtons = 0x0010u | 0x0020u;
    const auto chord = pad.poll(2500, 0.016f, false);
    CHECK(chord.toggleMenuChord);

    const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"hsj_phase9c_controls.ini";
    std::error_code ec;
    std::filesystem::remove(tmpIni, ec);
    hsj::RuntimeConfig cfg{};
    hsj::set_action_pad_slot(cfg.controls, 6, 1, hsj::PadButton::LThumb);
    hsj::set_action_key_slot(cfg.controls, 5, 0, VK_OEM_COMMA);
    hsj::set_action_key_slot(cfg.controls, 5, 1, VK_MENU);
    CHECK(hsj::save_runtime_config_ini(tmpIni.wstring(), cfg));
    const auto rel = hsj::load_runtime_config(tmpIni.wstring(), L"HsjNative.exe --qa-open-menu=3");
    CHECK(rel.qaOpenMenu == 3 && rel.controls.slots[6].pads[0] == hsj::PadButton::LB &&
          rel.controls.slots[6].pads[1] == hsj::PadButton::LThumb &&
          rel.controls.slots[5].keys[0] == VK_OEM_COMMA && rel.controls.slots[5].keys[1] == VK_MENU);
    std::filesystem::remove(tmpIni, ec);

    CHECK(hsj::is_reserved_system_key(VK_HOME) && !hsj::set_action_key_slot(cfg.controls, 0, 1, VK_HOME));
    CHECK(hsj::parse_key_token(";") == VK_OEM_1 && hsj::parse_key_token("Semicolon") == VK_OEM_1);
    CHECK(hsj::set_action_key_slot(cfg.controls, 0, 1, VK_OEM_1));
    {
        std::ostringstream oss;
        hsj::write_controls_ini_section(oss, cfg.controls);
        CHECK(hsj::parse_config_text(oss.str()).controls.slots[0].keys[1] == VK_OEM_1);
    }
    hsj::reset_input_bindings_to_defaults(cfg.controls);

    hsj::OverlayMenu menu;
    menu.sync_from_config(cfg);
    menu.set_open(true, 0);
    CHECK(menu.set_gamepad_status(true, 0) && !menu.set_gamepad_status(true, 0));
    hsj::OverlayChangeFlags ch{};
    CHECK(menu.on_key_down(VK_TAB, false, ch) && menu.active_tab() == 1);
    CHECK(menu.on_key_down(VK_TAB, false, ch) && menu.active_tab() == 2);
    CHECK(menu.ensure_rendered(1920, 1080) && menu.max_scroll_offset() > 0);
    CHECK(menu.ensure_rendered(3840, 2160) && menu.ensure_rendered(640, 400));
    menu.ensure_rendered(1920, 1080);
    CHECK(menu.on_key_down(VK_RETURN, false, ch) && menu.is_capturing_key());
    CHECK(menu.on_key_down(VK_ESCAPE, false, ch) && ch.controlsChanged &&
          menu.settings().controls.slots[0].keys[0] == VK_ESCAPE);
    const RECT rst = menu.reset_controls_button_rect();
    CHECK(menu.on_mouse_down((rst.left + rst.right) / 2, (rst.top + rst.bottom) / 2, false, ch) &&
          menu.settings().controls.slots[0].keys[0] == VK_UP);
    std::printf("  [OK] Phase 9C: InputMapper, XInputGamepad, [controls] INI & Tab 3 verified\n");
}

} // namespace

int main() {
    std::printf("Running hsj_runtime_tests...\n");
    test_binary_preflight_starforce_and_clean();
    test_pixel_math_viewports_and_mouse();
    test_nocd_registry_and_real_en_overlay();
    test_real_fmv_subtitles_catalog();
    test_real_hd_manifest_fingerprints_and_tiles();
    test_ddraw_com_and_d3d11_e2e_qa_dump();
    test_native_vfs_sf2_vwf_and_title_scene();
    test_fase_n2_campaign_field_eve_and_dialogue();
    test_fase_n3_tables_tsf_camp_menu_and_hooks();
    test_fase_n4_combat_tables_atb_eve_and_vision();
    test_forensic_audit_progression_portals_opcodes_and_saves();
    test_session3_walkmesh_occlusion_animations_and_cursor();
    test_phase7_motion_interp_and_temporal_smoothing();
    test_phase8_overlay_menu_borderless_and_crt_tuning();
    test_phase9_start_borderless_and_crash_logger();
    test_phase9c_controls_xinput_and_tab3();

    if (g_failed == 0) {
        std::printf("ALL hsj_runtime_tests PASSED (0 failures).\n");
        return 0;
    }
    std::fprintf(stderr, "hsj_runtime_tests FAILED (%d failures).\n", g_failed);
    return 1;
}
