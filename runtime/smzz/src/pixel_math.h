#pragma once

#include "config.h"

#include <windows.h>

#include <cstdint>
#include <string>

namespace smzz {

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

struct FrameMotionMeta {
    int camX = 0;
    int camY = 0;
    bool hasCamera = false;
    bool uiOverlayActive = false;
    bool isFmv = false;

    bool operator==(const FrameMotionMeta& o) const {
        return camX == o.camX &&
               camY == o.camY &&
               hasCamera == o.hasCamera &&
               uiOverlayActive == o.uiOverlayActive &&
               isFmv == o.isFmv;
    }
    bool operator!=(const FrameMotionMeta& o) const { return !(*this == o); }
};

// Converts 16-bit RGB555 (0RRRRRGGGGGBBBBB) DIB pixels to top-down RGBA8.
// When topDown is false (standard positive biHeight DIB), rows are flipped vertically.
void rgb555_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstRgba8);

// Converts 16-bit RGB565 (RRRRRGGGGGGBBBBB) pixels to top-down RGBA8.
void rgb565_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstRgba8);

// Converts 32-bit BGRX8 (B, G, R, X in memory) pixels to top-down RGBA8.
void bgrx32_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstRgba8);

// Bink 1999 surface formats verified from Sm_win2.exe (0x00403897..0x0040389D).
enum class BinkPixelFormat : uint32_t {
    Bgrx32 = 0,
    Rgb555 = 2,
    Rgb565 = 3,
};

// Converts a decoded Bink pixel buffer to top-down RGBA8 for D3D11Presenter.
bool bink_buffer_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    BinkPixelFormat format,
    uint8_t* dstRgba8);

// Computes a centered, non-stretched viewport inside (outW x outH) preserving
// pixel aspect ratio (default 1 : 1.2 for 320x200 / 428x200 CRT geometry).
ViewportRect compute_viewport(
    int srcW,
    int srcH,
    int outW,
    int outH,
    float pixelAspectY = 1.2f);

// Translates a window client coordinate inside `vp` into engine client coordinates, clamped to bounds.
Point2i remap_mouse_to_engine(
    int winX,
    int winY,
    const ViewportRect& vp,
    int engineClientW,
    int engineClientH);

// Decodes Big5 (CP950) byte string to UTF-16.
std::wstring big5_to_utf16(const char* big5);

// Rewrites "<Drive>:\SWORDMAN\<rest>" into "<localBaseDir>\<rest>".
// Returns true iff the path was rewritten.
bool rewrite_cd_path(
    const char* inPath,
    const std::string& localBaseDir,
    std::string& outPath);

// Returns true iff (hKey, subKey) targets smzz's HKLM\SOFTWARE\漢堂資訊\天地劫\1.00.000 key.
bool is_virtual_registry_path(HKEY hKey, const char* subKey);

// Returns true iff a MessageBoxA CP950 string is one of smzz's CD2 insert/do-not-eject prompts.
bool is_nocd_prompt_message(const char* text);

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

} // namespace smzz
