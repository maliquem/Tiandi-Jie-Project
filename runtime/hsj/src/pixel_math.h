#pragma once

#include "config.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace hsj {

constexpr int kOriginalWidth = 640;
constexpr int kOriginalHeight = 480;
constexpr int kWidescreenWidth = 856;
constexpr int kWidescreenHeight = 480;
constexpr int kCreditsMovieWidth = 640;
constexpr int kCreditsMovieHeight = 400;
constexpr const char* kVirtualCdVolumeLabel = "PLAY_DISC";

struct ViewportRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct Point2i {
    int x = 0;
    int y = 0;
};

inline int32_t lerp_i32(int32_t a, int32_t b, float t) {
    const double clamped = std::clamp(static_cast<double>(t), 0.0, 1.0);
    return static_cast<int32_t>(std::lround(
        static_cast<double>(a) + (static_cast<double>(b) - static_cast<double>(a)) * clamped));
}

// Converts 16-bit RGB555 (0RRRRRGGGGGBBBBB) to RGB565 (RRRRRGGGGGGBBBBB).
inline uint16_t rgb555_to_rgb565(uint16_t px555) {
    const uint16_t r5 = static_cast<uint16_t>((px555 >> 10) & 0x1Fu);
    const uint16_t g5 = static_cast<uint16_t>((px555 >> 5) & 0x1Fu);
    const uint16_t b5 = static_cast<uint16_t>(px555 & 0x1Fu);
    const uint16_t g6 = static_cast<uint16_t>((g5 << 1) | (g5 >> 4));
    return static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
}

inline uint16_t pack_rgb16(uint8_t r, uint8_t g, uint8_t b, SurfacePixelFormat fmt) {
    if (fmt == SurfacePixelFormat::Rgb565) {
        return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }
    return static_cast<uint16_t>(((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
}

inline uint16_t scale_rgb16(uint16_t px, bool isRgb565, int fade32) {
    if (fade32 <= 0) return 0u;
    if (fade32 >= 32) return px;
    if (isRgb565) {
        const int r = (static_cast<int>((px >> 11) & 0x1Fu) * fade32 + 16) / 32;
        const int g = (static_cast<int>((px >> 5) & 0x3Fu) * fade32 + 16) / 32;
        const int b = (static_cast<int>(px & 0x1Fu) * fade32 + 16) / 32;
        return static_cast<uint16_t>((r << 11) | (g << 5) | b);
    }
    const int r = (static_cast<int>((px >> 10) & 0x1Fu) * fade32 + 16) / 32;
    const int g = (static_cast<int>((px >> 5) & 0x1Fu) * fade32 + 16) / 32;
    const int b = (static_cast<int>(px & 0x1Fu) * fade32 + 16) / 32;
    return static_cast<uint16_t>((r << 10) | (g << 5) | b);
}

// Converts 16-bit RGB555 (0RRRRRGGGGGBBBBB) pixels to top-down BGRA8 (B, G, R, A=255).
void rgb555_to_bgra8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstBgra8);

// Converts 16-bit RGB565 (RRRRRGGGGGGBBBBB) pixels to top-down BGRA8 (B, G, R, A=255).
void rgb565_to_bgra8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstBgra8);

// Converts BGRA8 buffer to RGBA8 in-place or into dstRgba8 (for PNG/RQABUF export).
void bgra8_to_rgba8(const uint8_t* srcBgra8, int pixelCount, uint8_t* dstRgba8);

// Computes a centered, non-stretched PAR 1:1 viewport inside (outW x outH):
//   - 640x480 -> 1440x1080 centered pillarbox (x=240, y=0) inside 1920x1080
//   - 856x480 -> 1920x1080 full 16:9 widescreen
//   - 640x400 (12.dat credits) -> 1440x900 centered (x=240, y=90) without stretch inside 1920x1080
ViewportRect compute_viewport(
    int srcW,
    int srcH,
    int outW,
    int outH,
    float pixelAspectY = 1.0f);

// Translates a window client coordinate inside `vp` into engine coordinates, clamped to bounds.
Point2i remap_mouse_to_engine(
    int winX,
    int winY,
    const ViewportRect& vp,
    int engineClientW,
    int engineClientH);

// Inverse of remap_mouse_to_engine: maps engine coordinates into window client coordinates inside `vp`.
Point2i remap_engine_to_mouse(
    int engX,
    int engY,
    const ViewportRect& vp,
    int engineClientW,
    int engineClientH);

// Decodes Big5 (CP950) byte string to UTF-16 without requiring a global system locale change.
std::wstring big5_to_utf16(const char* big5);

// Reads a NUL-terminated CP950 span (up to maxBytes) and decodes it to UTF-8.
std::string read_cstr_cp950_span(const uint8_t* ptr, size_t maxBytes);

// Rewrites "<Drive>:\Multimedia\..." (case-insensitive) into "<gameRootDir>\Multimedia\...".
bool rewrite_nocd_path(
    const char* inPath,
    const std::string& gameRootDir,
    std::string& outPath);

// Fills GetVolumeInformationA output buffers for the virtual CD-ROM ("PLAY_DISC").
bool fill_virtual_volume_info(
    LPSTR lpVolumeNameBuffer,
    DWORD nVolumeNameSize,
    LPDWORD lpVolumeSerialNumber,
    LPDWORD lpMaximumComponentLength,
    LPDWORD lpFileSystemFlags,
    LPSTR lpFileSystemNameBuffer,
    DWORD nFileSystemNameSize);

// Returns true iff `subKey` targets SOFTWARE\Dynasty (case-insensitive).
bool is_virtual_registry_key(const char* subKey);

// Resolves virtual HKLM\SOFTWARE\Dynasty values:
//   - product        -> "Nascence"
//   - SetupDirectory -> <gameRootDir>
//   - Version        -> "1060"
std::string resolve_hsj_registry_value(
    const char* valueName,
    const std::string& gameRootDir,
    const std::string& exeDir);

// Returns true for saves, logs, ini, binaries that must never be redirected to en\.
bool is_non_overlay_filename(const std::string& relPath);

// Resolves read-only non-destructive localization overlay `<gameRoot>\en\Multimedia\...` when language == "en".
bool resolve_hsj_overlay_path(
    const char* path,
    const std::string& exeDir,
    const std::string& gameRootDir,
    const std::string& language,
    bool isWriteOperation,
    std::string& outResolvedPath,
    bool (*fileExistsFn)(const char*) = nullptr);

// Computes outer Win32 window rectangle & style for Windowed vs Borderless (Full Monitor or Window Size).
RECT compute_window_mode_rect(
    const RECT& rcMonitor,
    const RECT& rcWork,
    bool borderless,
    bool borderlessFitMonitor,
    int clientW,
    int clientH,
    DWORD& outStyle);

// Applies Windowed / Borderless Window mode live on a Win32 window (no-op when headless).
void apply_window_mode(
    HWND hwnd,
    const RuntimeConfig& cfg,
    WINDOWPLACEMENT& savedPlacement,
    bool& wasBorderless,
    bool forceResizeWindowed = false);

// Toggles borderless monitor-filling fullscreen on a Win32 window (no-op when headless).
void toggle_borderless_fullscreen(
    HWND hwnd,
    bool headless,
    bool& isFullscreen,
    WINDOWPLACEMENT& savedPlacement);

} // namespace hsj
