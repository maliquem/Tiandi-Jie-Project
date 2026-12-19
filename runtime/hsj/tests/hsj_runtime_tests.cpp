#include "binary_verify.h"
#include "config.h"
#include "d3d11_presenter.h"
#include "ddraw_com.h"
#include "fmv_subtitles.h"
#include "hd_texture_pack.h"
#include "hooks.h"
#include "pixel_math.h"
#include "png_writer.h"
#include "runtime_util.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

    // 4. Config parser
    const auto cfg = hsj::parse_config_text(
        "[display]\nwindow_width=1920\nwindow_height=1080\ncrt_mode=slot_mask\n"
        "[nocd]\nvirtual_cd_drive=H\n[l10n]\nlanguage=en\nfmv_subtitles=1\nhd_2d=1\n");
    CHECK(cfg.windowWidth == 1920 && cfg.windowHeight == 1080);
    CHECK(cfg.crtMode == hsj::CrtMode::SlotMask);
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

    // Also render ApertureGrille CRT mode to confirm CRT shader compiles & runs cleanly
    std::vector<uint8_t> outCrt;
    CHECK(presenter.render_offscreen_bgra8(
        fbBgra.data(), kFbW, kFbH, hsj::CrtMode::ApertureGrille, outCrt, &subText, subMask, &quads));
    CHECK(outCrt.size() == 1920u * 1080u * 4u);
    presenter.shutdown();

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

} // namespace

int main() {
    std::printf("Running hsj_runtime_tests...\n");
    test_binary_preflight_starforce_and_clean();
    test_pixel_math_viewports_and_mouse();
    test_nocd_registry_and_real_en_overlay();
    test_real_fmv_subtitles_catalog();
    test_real_hd_manifest_fingerprints_and_tiles();
    test_ddraw_com_and_d3d11_e2e_qa_dump();

    if (g_failed == 0) {
        std::printf("ALL hsj_runtime_tests PASSED (0 failures).\n");
        return 0;
    }
    std::fprintf(stderr, "hsj_runtime_tests FAILED (%d failures).\n", g_failed);
    return 1;
}
