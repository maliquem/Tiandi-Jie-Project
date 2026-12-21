#pragma once

#include "config.h"

#include <windows.h>

#include <cstdint>
#include <string>

namespace ychjl {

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

// Computes a centered, non-stretched viewport inside (outW x outH) preserving
// pixel aspect ratio (default 1:1 for ychjl's native 640x480 4:3 framebuffer).
ViewportRect compute_viewport(
    int srcW,
    int srcH,
    int outW,
    int outH,
    float pixelAspectY = 1.0f);

// Translates a window client coordinate inside `vp` into engine coordinates (640x480), clamped to bounds.
Point2i remap_mouse_to_engine(
    int winX,
    int winY,
    const ViewportRect& vp,
    int engineClientW,
    int engineClientH);

// Inverse of remap_mouse_to_engine: maps engine coordinates (640x480) into window client coordinates inside `vp`.
Point2i remap_engine_to_mouse(
    int engX,
    int engY,
    const ViewportRect& vp,
    int engineClientW,
    int engineClientH);

// Decodes Big5 (CP950) byte string to UTF-16 without requiring a global system locale change.
std::wstring big5_to_utf16(const char* big5);

// Rewrites "<Drive>:\MultiMedia\..." (or "<Drive>:\MultiMedia") into "<gameRootDir>\MultiMedia\...".
// Returns true iff the path was rewritten.
bool rewrite_nocd_path(
    const char* inPath,
    const std::string& gameRootDir,
    std::string& outPath);

// Returns true iff `subKey` targets Software\game\kalpa2 (case-insensitive).
bool is_virtual_registry_key(const char* subKey);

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

} // namespace ychjl
