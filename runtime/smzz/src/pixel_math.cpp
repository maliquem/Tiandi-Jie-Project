#include "pixel_math.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace smzz {

void rgb555_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstRgba8) {
    if (!src || !dstRgba8 || width <= 0 || height <= 0) return;
    if (srcStrideBytes <= 0) {
        srcStrideBytes = ((width * 2 + 3) & ~3);
    }
    for (int y = 0; y < height; ++y) {
        const int srcRow = topDown ? y : (height - 1 - y);
        const uint16_t* rowIn = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(srcRow) * srcStrideBytes);
        uint8_t* rowOut = dstRgba8 + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; ++x) {
            const uint16_t px = rowIn[x];
            const uint8_t r5 = static_cast<uint8_t>((px >> 10) & 0x1Fu);
            const uint8_t g5 = static_cast<uint8_t>((px >> 5) & 0x1Fu);
            const uint8_t b5 = static_cast<uint8_t>(px & 0x1Fu);
            rowOut[x * 4 + 0] = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
            rowOut[x * 4 + 1] = static_cast<uint8_t>((g5 << 3) | (g5 >> 2));
            rowOut[x * 4 + 2] = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
            rowOut[x * 4 + 3] = 255u;
        }
    }
}

void rgb565_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstRgba8) {
    if (!src || !dstRgba8 || width <= 0 || height <= 0) return;
    if (srcStrideBytes <= 0) {
        srcStrideBytes = ((width * 2 + 3) & ~3);
    }
    for (int y = 0; y < height; ++y) {
        const int srcRow = topDown ? y : (height - 1 - y);
        const uint16_t* rowIn = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(srcRow) * srcStrideBytes);
        uint8_t* rowOut = dstRgba8 + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; ++x) {
            const uint16_t px = rowIn[x];
            const uint8_t r5 = static_cast<uint8_t>((px >> 11) & 0x1Fu);
            const uint8_t g6 = static_cast<uint8_t>((px >> 5) & 0x3Fu);
            const uint8_t b5 = static_cast<uint8_t>(px & 0x1Fu);
            rowOut[x * 4 + 0] = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
            rowOut[x * 4 + 1] = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
            rowOut[x * 4 + 2] = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
            rowOut[x * 4 + 3] = 255u;
        }
    }
}

void bgrx32_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstRgba8) {
    if (!src || !dstRgba8 || width <= 0 || height <= 0) return;
    if (srcStrideBytes <= 0) {
        srcStrideBytes = width * 4;
    }
    for (int y = 0; y < height; ++y) {
        const int srcRow = topDown ? y : (height - 1 - y);
        const uint8_t* rowIn = src + static_cast<size_t>(srcRow) * srcStrideBytes;
        uint8_t* rowOut = dstRgba8 + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; ++x) {
            rowOut[x * 4 + 0] = rowIn[x * 4 + 2];
            rowOut[x * 4 + 1] = rowIn[x * 4 + 1];
            rowOut[x * 4 + 2] = rowIn[x * 4 + 0];
            rowOut[x * 4 + 3] = 255u;
        }
    }
}

bool bink_buffer_to_rgba8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    BinkPixelFormat format,
    uint8_t* dstRgba8) {
    if (!src || !dstRgba8 || width <= 0 || height <= 0) return false;
    switch (format) {
        case BinkPixelFormat::Rgb555:
            rgb555_to_rgba8(src, srcStrideBytes, width, height, true, dstRgba8);
            return true;
        case BinkPixelFormat::Rgb565:
            rgb565_to_rgba8(src, srcStrideBytes, width, height, true, dstRgba8);
            return true;
        case BinkPixelFormat::Bgrx32:
            bgrx32_to_rgba8(src, srcStrideBytes, width, height, true, dstRgba8);
            return true;
    }
    return false;
}

ViewportRect compute_viewport(
    int srcW,
    int srcH,
    int outW,
    int outH,
    float pixelAspectY) {
    if (srcW <= 0 || srcH <= 0 || outW <= 0 || outH <= 0 || pixelAspectY <= 0.0f) {
        return {0, 0, std::max(0, outW), std::max(0, outH)};
    }

    const double effectiveAspect = static_cast<double>(srcW) / (static_cast<double>(srcH) * static_cast<double>(pixelAspectY));
    const double outAspect = static_cast<double>(outW) / static_cast<double>(outH);

    // Integer-pixel widescreen buffers (426..428x200 @ PAR 1:1.2 -> 1.775..1.783 vs 1.7778)
    // match 16:9 within 0.5%: snap to full output without creating a 2-3 px letterbox sliver.
    if (std::abs(effectiveAspect - outAspect) / outAspect <= 0.005) {
        return {0, 0, outW, outH};
    }

    ViewportRect vp{};
    if (outAspect > effectiveAspect) {
        vp.h = outH;
        vp.w = std::clamp(static_cast<int>(std::lround(static_cast<double>(outH) * effectiveAspect)), 1, outW);
        vp.x = (outW - vp.w) / 2;
        vp.y = 0;
    } else {
        vp.w = outW;
        vp.h = std::clamp(static_cast<int>(std::lround(static_cast<double>(outW) / effectiveAspect)), 1, outH);
        vp.x = 0;
        vp.y = (outH - vp.h) / 2;
    }
    return vp;
}

Point2i remap_mouse_to_engine(
    int winX,
    int winY,
    const ViewportRect& vp,
    int engineClientW,
    int engineClientH) {
    if (vp.w <= 0 || vp.h <= 0 || engineClientW <= 0 || engineClientH <= 0) {
        return {0, 0};
    }
    const double u = static_cast<double>(winX - vp.x) / static_cast<double>(vp.w);
    const double v = static_cast<double>(winY - vp.y) / static_cast<double>(vp.h);
    const int ex = std::clamp(static_cast<int>(std::floor(u * engineClientW)), 0, engineClientW - 1);
    const int ey = std::clamp(static_cast<int>(std::floor(v * engineClientH)), 0, engineClientH - 1);
    return {ex, ey};
}

std::wstring big5_to_utf16(const char* big5) {
    if (!big5 || big5[0] == '\0') return {};
    const int needed = MultiByteToWideChar(950, 0, big5, -1, nullptr, 0);
    if (needed <= 1) {
        // Fallback to system ACP if CP950 codepage is unavailable
        const int fallback = MultiByteToWideChar(CP_ACP, 0, big5, -1, nullptr, 0);
        if (fallback <= 1) return {};
        std::wstring out(static_cast<size_t>(fallback - 1), L'\0');
        MultiByteToWideChar(CP_ACP, 0, big5, -1, out.data(), fallback);
        return out;
    }
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(950, 0, big5, -1, out.data(), needed);
    return out;
}

bool rewrite_cd_path(
    const char* inPath,
    const std::string& localBaseDir,
    std::string& outPath) {
    if (!inPath) return false;
    const size_t len = std::strlen(inPath);
    // Minimum "<X>:\SWORDMAN\" = 12 chars
    if (len < 12) return false;
    if (!std::isalpha(static_cast<unsigned char>(inPath[0])) || inPath[1] != ':') return false;
    if (inPath[2] != '\\' && inPath[2] != '/') return false;

    const char* afterRoot = inPath + 3;
    const char* kMarker = "swordman";
    for (int i = 0; i < 8; ++i) {
        if (std::tolower(static_cast<unsigned char>(afterRoot[i])) != kMarker[i]) {
            return false;
        }
    }
    if (afterRoot[8] != '\\' && afterRoot[8] != '/') {
        return false;
    }

    const char* rel = afterRoot + 9;
    outPath = localBaseDir;
    if (!outPath.empty() && outPath.back() != '\\' && outPath.back() != '/') {
        outPath.push_back('\\');
    }
    outPath.append(rel);
    return true;
}

bool is_virtual_registry_path(HKEY hKey, const char* subKey) {
    if (hKey != HKEY_LOCAL_MACHINE || !subKey) return false;
    // Exact CP950 tail: "\漢堂資訊\天地劫\1.00.000"
    static constexpr const char kTail[] =
        "\\"
        "\xBA\x7E\xB0\xF3\xB8\xEA\xB0\x54"
        "\\"
        "\xA4\xD1\xA6\x61\xA7\x54"
        "\\1.00.000";
    // Case-insensitive match on ASCII "SOFTWARE" prefix (8 bytes)
    if (std::strlen(subKey) < 8 + sizeof(kTail) - 1) return false;
    if (_strnicmp(subKey, "SOFTWARE", 8) != 0) return false;
    return std::strcmp(subKey + 8, kTail) == 0;
}

bool is_nocd_prompt_message(const char* text) {
    if (!text) return false;
    // "請放入天地劫（貳）光碟片至光碟機" (0x00468380)
    static constexpr const char kInsertPrompt[] =
        "\xBD\xD0\xA9\xF1\xA4\x4A\xA4\xD1\xA6\x61\xA7\x54\xA1\x5D\xB6\x4C"
        "\xA1\x5E\xA5\xFA\xBA\xD0\xA4\xF9\xA6\xDC\xA5\xFA\xBA\xD0\xBE\xF7";
    // "在本遊戲進行中,請勿取出光碟片" (0x00468328)
    static constexpr const char kDoNotEjectPrompt[] =
        "\xA6\x62\xA5\xBB\xB9\x43\xC0\xB8\xB6\x69\xA6\xE6\xA4\xA4\x2C\xBD"
        "\xD0\xA4\xC5\xA8\xFA\xA5\x58\xA5\xFA\xBA\xD0\xA4\xF9";
    return std::strstr(text, kInsertPrompt) != nullptr ||
           std::strstr(text, kDoNotEjectPrompt) != nullptr;
}

RECT compute_window_mode_rect(
    const RECT& rcMonitor,
    const RECT& rcWork,
    bool borderless,
    bool borderlessFitMonitor,
    int clientW,
    int clientH,
    DWORD& outStyle) {
    const int reqW = std::max(640, clientW);
    const int reqH = std::max(400, clientH);
    if (borderless) {
        outStyle = WS_POPUP | WS_VISIBLE;
        const int monW = std::max(640, static_cast<int>(rcMonitor.right - rcMonitor.left));
        const int monH = std::max(400, static_cast<int>(rcMonitor.bottom - rcMonitor.top));
        if (borderlessFitMonitor) {
            return rcMonitor;
        }
        const int w = std::min(reqW, monW);
        const int h = std::min(reqH, monH);
        const int x = rcMonitor.left + std::max(0, (monW - w) / 2);
        const int y = rcMonitor.top + std::max(0, (monH - h) / 2);
        return RECT{x, y, x + w, y + h};
    }

    outStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    const int workW = std::max(640, static_cast<int>(rcWork.right - rcWork.left));
    const int workH = std::max(400, static_cast<int>(rcWork.bottom - rcWork.top));
    RECT adj{0, 0, std::min(reqW, workW), std::min(reqH, workH)};
    AdjustWindowRect(&adj, outStyle, FALSE);
    const int w = std::min(static_cast<int>(adj.right - adj.left), workW);
    const int h = std::min(static_cast<int>(adj.bottom - adj.top), workH);
    const int x = rcWork.left + std::max(0, (workW - w) / 2);
    const int y = rcWork.top + std::max(0, (workH - h) / 2);
    return RECT{x, y, x + w, y + h};
}

void apply_window_mode(
    HWND hwnd,
    const RuntimeConfig& cfg,
    WINDOWPLACEMENT& savedPlacement,
    bool& wasBorderless,
    bool forceResizeWindowed) {
    if (!hwnd || cfg.headless) return;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(MONITORINFO);
    if (!GetMonitorInfoW(mon, &mi)) return;

    const bool wantBorderless = cfg.borderlessWindow || cfg.fullscreen;
    if (wantBorderless) {
        if (!wasBorderless) {
            savedPlacement.length = sizeof(WINDOWPLACEMENT);
            GetWindowPlacement(hwnd, &savedPlacement);
        } else if (forceResizeWindowed) {
            DWORD dummyStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
            savedPlacement.length = sizeof(WINDOWPLACEMENT);
            savedPlacement.showCmd = SW_SHOWNORMAL;
            savedPlacement.rcNormalPosition = compute_window_mode_rect(
                mi.rcMonitor, mi.rcWork, false, false,
                cfg.windowWidth, cfg.windowHeight, dummyStyle);
        }
        DWORD style = WS_POPUP | WS_VISIBLE;
        const RECT rc = compute_window_mode_rect(
            mi.rcMonitor, mi.rcWork, true, cfg.borderlessFitMonitor,
            cfg.windowWidth, cfg.windowHeight, style);
        SetWindowLongW(hwnd, GWL_STYLE, static_cast<LONG>(style));
        SetWindowPos(
            hwnd, HWND_TOP,
            rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
            SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        wasBorderless = true;
    } else {
        DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        SetWindowLongW(hwnd, GWL_STYLE, static_cast<LONG>(style));
        if (wasBorderless && !forceResizeWindowed && savedPlacement.length == sizeof(WINDOWPLACEMENT)) {
            SetWindowPlacement(hwnd, &savedPlacement);
            SetWindowPos(
                hwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        } else {
            const RECT rc = compute_window_mode_rect(
                mi.rcMonitor, mi.rcWork, false, false,
                cfg.windowWidth, cfg.windowHeight, style);
            SetWindowPos(
                hwnd, nullptr,
                rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
        wasBorderless = false;
    }
}

} // namespace smzz
