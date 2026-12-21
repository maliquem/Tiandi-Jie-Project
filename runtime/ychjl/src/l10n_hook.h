#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ychjl {

constexpr uint8_t kVwfAsciiFirst = 0x20u;
constexpr uint8_t kVwfAsciiLast = 0x7Eu;
constexpr size_t kVwfAsciiCount = 95u;
constexpr uint8_t kFixedAsciiAdvancePx = 12u;
constexpr uint8_t kFixedCjkAdvancePx = 24u;

// Locked 1:1 with vwf_recommended_widths in traducao/ychjl/font_widths.json
// derived from multimedia/Font/font24.fnt (24x24 1bpp BE glyphs; space=6px, [6..13 px]).
inline constexpr std::array<uint8_t, kVwfAsciiCount> kYchjlVwfAsciiWidths = {
    // 0x20..0x2F: ' ' ! " # $ % & ' ( ) * + , - . /
    6, 8, 10, 13, 12, 13, 13, 8, 10, 10, 10, 13, 8, 11, 9, 11,
    // 0x30..0x3F: 0 1 2 3 4 5 6 7 8 9 : ; < = > ?
    12, 9, 12, 11, 12, 11, 12, 11, 12, 11, 8, 8, 13, 11, 13, 10,
    // 0x40..0x4F: @ A B C D E F G H I J K L M N O
    13, 12, 13, 12, 13, 12, 12, 12, 13, 9, 11, 12, 11, 13, 12, 12,
    // 0x50..0x5F: P Q R S T U V W X Y Z [ \ ] ^ _
    12, 12, 13, 12, 13, 12, 12, 13, 12, 12, 12, 9, 10, 9, 11, 13,
    // 0x60..0x6F: ` a b c d e f g h i j k l m n o
    8, 11, 11, 11, 11, 11, 10, 11, 12, 8, 9, 11, 8, 13, 11, 11,
    // 0x70..0x7E: p q r s t u v w x y z { | } ~
    11, 11, 10, 11, 10, 11, 11, 13, 11, 11, 11, 10, 8, 10, 12,
};

struct VwfPatchSite {
    uint32_t rva;
    uint8_t size;
    uint8_t original[28];
    const char* name;
};

struct ExeStringOverride {
    std::string entryId;
    uint32_t va = 0;
    std::vector<uint32_t> textXrefs;
    std::vector<uint32_t> dataPtrSlots;
    std::string target;
};

// Returns the active 256-byte ASCII advance table used by Font24.Fnt VWF hooks.
const uint8_t* active_vwf_width_table();

// Configures the runtime ASCII advance table (true = VWF proportional, false = original 12 px fixed).
void set_active_vwf_enabled(bool enabled);

// Measures rendered pixel width of a CP950/ASCII string using the active VWF table (24 px for Big5).
uint32_t measure_ychjl_string_px(const char* text);

// Returns the verified Font24.Fnt VWF patch sites in RPG.exe (.text).
const VwfPatchSite* ychjl_vwf_sites(size_t* outCount);

// Verifies 100% of VWF patch sites against raw on-disk PE (isDiskLayout=true) or mapped image.
bool verify_ychjl_vwf_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Transactionally verifies and patches Font24.Fnt ASCII advance sites in RPG.exe
// (0x00402FE1..0x00402FFA incl. 0x00402FF8 .MSG draw, and 0x00402D4E..0x00402D5A UI C-string draw).
bool apply_ychjl_vwf_patches(
    HMODULE mainExe,
    bool enableVwf,
    std::string* outReason = nullptr);

// Parses ychjl_exe_strings.json produced by `tools/ychjl/cli.py repack`.
bool parse_exe_strings_json(
    const std::string& jsonText,
    std::vector<ExeStringOverride>& outOverrides,
    std::string* outError = nullptr);

// Transactionally verifies 100% of VAs, .data pointer slots, and .text imm32 operands in RAM before patching.
// Rolls back on any mid-patch failure; never touches RPG.exe on disk.
bool apply_ychjl_exe_strings(
    HMODULE mainExe,
    const std::vector<ExeStringOverride>& overrides,
    std::string* outReason = nullptr);

// Convenience loader: reads jsonPath and calls apply_ychjl_exe_strings.
bool apply_ychjl_exe_strings_from_file(
    HMODULE mainExe,
    const std::string& jsonPath,
    std::string* outReason = nullptr);

// Switches previously applied RAM .EXE string pointers between localized EN and original ZH.
bool set_ychjl_exe_strings_enabled(bool enableEn);

// Toggles RPG.exe DrawMsg inter-character spacing (0x004020CB / 0x004048B0 / 0x004049CE) between
// 0 px (compact English VWF matching wordwrap budget) and 5 px (original Chinese spacing).
bool set_ychjl_char_spacing_enabled(HMODULE mainExe, bool compactAscii, std::string* outReason = nullptr);

// Returns the localized UTF-16 window title loaded from exe_win_title (empty if not overridden).
const std::wstring& localized_window_title_utf16();

// Returns true for save/config/log/binary filenames that must NEVER be redirected into the en/ overlay.
bool is_non_overlay_filename(const std::string& relPath);

// Resolves a game read path (relative to exeDir such as `..\MultiMedia\...` or absolute under gameRootDir)
// to `<gameRootDir>\en\<relPath>` when `language == "en"` and the overlay file exists.
bool resolve_ychjl_overlay_path(
    const char* path,
    const std::string& exeDir,
    const std::string& gameRootDir,
    const std::string& language,
    bool isWriteOperation,
    std::string& outResolvedPath,
    bool (*fileExistsFn)(const char*) = nullptr);

} // namespace ychjl
