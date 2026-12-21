#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smzz {

constexpr uint8_t kVwfAsciiFirst = 0x20u;
constexpr uint8_t kVwfAsciiLast = 0x7Eu;
constexpr size_t kVwfAsciiCount = 95u;
constexpr uint8_t kFixedAsciiAdvancePx = 6u;
constexpr uint8_t kFixedCjkAdvancePx = 12u;

// Locked 1:1 with vwf_recommended_widths / widths in traducao/smzz/font_widths.json
// derived from Misc/Tfont.dat (12x12 1bpp BE glyphs; space=4px, ink_max_x + 2 clamped to [3..11]).
inline constexpr std::array<uint8_t, kVwfAsciiCount> kSmzzVwfAsciiWidths = {
    // 0x20..0x2F: ' ' ! " # $ % & ' ( ) * + , - . /
    4, 3, 5, 6, 6, 9, 10, 3, 4, 4, 6, 6, 3, 4, 3, 4,
    // 0x30..0x3F: 0 1 2 3 4 5 6 7 8 9 : ; < = > ?
    6, 5, 6, 6, 6, 6, 6, 6, 6, 6, 3, 3, 6, 7, 6, 6,
    // 0x40..0x4F: @ A B C D E F G H I J K L M N O
    10, 8, 8, 8, 8, 7, 7, 8, 8, 4, 5, 8, 7, 10, 8, 8,
    // 0x50..0x5F: P Q R S T U V W X Y Z [ \ ] ^ _
    6, 9, 8, 6, 7, 8, 8, 11, 8, 8, 8, 4, 4, 4, 6, 7,
    // 0x60..0x6F: ` a b c d e f g h i j k l m n o
    4, 6, 6, 5, 6, 5, 5, 7, 7, 4, 3, 7, 4, 10, 7, 6,
    // 0x70..0x7E: p q r s t u v w x y z { | } ~
    6, 6, 5, 5, 4, 7, 6, 8, 7, 7, 5, 5, 3, 5, 7,
};

struct VwfPatchSite {
    uint32_t rva;
    uint8_t size;
    uint8_t original[24];
    const char* name;
};

struct ExeStringSite {
    const char* entryId;
    uint32_t va;
    uint8_t textXrefCount;
    uint32_t textXrefs[4];
    uint8_t dataPtrSlotCount;
    uint32_t dataPtrSlots[4];
};

struct ExeStringOverride {
    std::string entryId;
    uint32_t va = 0;
    std::vector<uint32_t> textXrefs;
    std::vector<uint32_t> dataPtrSlots;
    std::string target;
};

// Returns the active 256-byte ASCII width lookup table used by CFont/CMessageBox/CMisBri.
const uint8_t* active_vwf_width_table();

// Configures the runtime ASCII advance table (true = VWF proportional, false = original 6 px fixed).
void set_active_vwf_enabled(bool enabled);

// Measures rendered pixel width of a CP950/ASCII string using the active VWF table (12 px for Big5).
uint32_t measure_smzz_string_px(const char* text);

// Formats a battle turn number (1..999) into base-10 digit slots for en/Misc/Cha_tur.saf
// (slot 0..8 -> '1'..'9' frames 1..9; slot 9 -> '0' frame 10; -1 -> unused).
void __fastcall format_cha_tur_decimal_digits(int32_t turn, int32_t* outSlots3);

// Returns the verified VWF patch sites in Sm_win2.exe (.text).
const VwfPatchSite* smzz_win2_vwf_sites(size_t* outCount);

// Returns the verified catalog of all 47 user-facing Sm_win2.exe .data string sites.
const ExeStringSite* smzz_win2_exe_string_sites(size_t* outCount);

// Verifies 100% of VWF patch sites against raw on-disk PE (isDiskLayout=true) or mapped image.
bool verify_smzz_win2_vwf_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Verifies all 47 Sm_win2.exe string VAs, .data pointer slots, and .text imm32 xrefs.
bool verify_smzz_win2_exe_string_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Transactionally verifies and patches CFont::DrawText, CMessageBox::TickTypewriter, and CMisBri::Draw.
bool apply_smzz_win2_vwf_patches(
    HMODULE mainExe,
    bool enableVwf,
    std::string* outReason = nullptr,
    bool patchChaTurDecimal = true);

// Parses smzz_exe_strings.json produced by `tools/smzz/cli.py repack`.
bool parse_exe_strings_json(
    const std::string& jsonText,
    std::vector<ExeStringOverride>& outOverrides,
    std::string* outError = nullptr);

// Transactionally verifies 100% of VAs, .data pointer slots, and .text imm32 operands in RAM before patching.
// Rolls back on any mid-patch failure; never touches Sm_win2.exe on disk.
bool apply_smzz_win2_exe_strings(
    HMODULE mainExe,
    const std::vector<ExeStringOverride>& overrides,
    std::string* outReason = nullptr);

// Convenience loader: reads jsonPath and calls apply_smzz_win2_exe_strings.
bool apply_smzz_win2_exe_strings_from_file(
    HMODULE mainExe,
    const std::string& jsonPath,
    std::string* outReason = nullptr);

// Switches previously applied RAM .EXE string pointers between localized EN and original ZH.
bool set_smzz_win2_exe_strings_enabled(bool enableEn);

// Toggles CChaTur::DrawTurnNumber Sites 4..5 between base-10 EN decimal digits and original ZH '十' formatting.
bool set_smzz_chatur_decimal_enabled(HMODULE mainExe, bool enableEn);

// Returns the localized UTF-16 window title loaded from exe_win_title (empty if not overridden).
const std::wstring& localized_window_title_utf16();

// Returns true for save/config/log/binary filenames that must NEVER be redirected into the en/ overlay.
bool is_non_overlay_filename(const std::string& relPath);

// Resolves a game read path to `<exeDir>\<lang>\<relPath>` when `lang == "en"` and the overlay exists.
// Save files, writes, absolute external paths, and `lang == "zh"` always pass through untouched.
bool resolve_localized_overlay_path(
    const char* path,
    const std::string& exeDir,
    const std::string& lang,
    bool isWriteOperation,
    std::string& outResolvedPath,
    bool (*fileExistsFn)(const char*) = nullptr);

} // namespace smzz
