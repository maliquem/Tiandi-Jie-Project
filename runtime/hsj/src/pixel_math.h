#pragma once

#include <windows.h>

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

} // namespace hsj
