#include "pixel_math.h"

#include "runtime_util.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace ychjl {

void rgb555_to_bgra8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstBgra8) {
    if (!src || !dstBgra8 || width <= 0 || height <= 0) return;
    if (srcStrideBytes <= 0) {
        srcStrideBytes = ((width * 2 + 3) & ~3);
    }
    for (int y = 0; y < height; ++y) {
        const int srcRow = topDown ? y : (height - 1 - y);
        const uint16_t* rowIn = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(srcRow) * srcStrideBytes);
        uint8_t* rowOut = dstBgra8 + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; ++x) {
            const uint16_t px = rowIn[x];
            const uint8_t r5 = static_cast<uint8_t>((px >> 10) & 0x1Fu);
            const uint8_t g5 = static_cast<uint8_t>((px >> 5) & 0x1Fu);
            const uint8_t b5 = static_cast<uint8_t>(px & 0x1Fu);
            rowOut[x * 4 + 0] = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
            rowOut[x * 4 + 1] = static_cast<uint8_t>((g5 << 3) | (g5 >> 2));
            rowOut[x * 4 + 2] = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
            rowOut[x * 4 + 3] = 255u;
        }
    }
}

void rgb565_to_bgra8(
    const uint8_t* src,
    int srcStrideBytes,
    int width,
    int height,
    bool topDown,
    uint8_t* dstBgra8) {
    if (!src || !dstBgra8 || width <= 0 || height <= 0) return;
    if (srcStrideBytes <= 0) {
        srcStrideBytes = ((width * 2 + 3) & ~3);
    }
    for (int y = 0; y < height; ++y) {
        const int srcRow = topDown ? y : (height - 1 - y);
        const uint16_t* rowIn = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(srcRow) * srcStrideBytes);
        uint8_t* rowOut = dstBgra8 + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; ++x) {
            const uint16_t px = rowIn[x];
            const uint8_t r5 = static_cast<uint8_t>((px >> 11) & 0x1Fu);
            const uint8_t g6 = static_cast<uint8_t>((px >> 5) & 0x3Fu);
            const uint8_t b5 = static_cast<uint8_t>(px & 0x1Fu);
            rowOut[x * 4 + 0] = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
            rowOut[x * 4 + 1] = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
            rowOut[x * 4 + 2] = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
            rowOut[x * 4 + 3] = 255u;
        }
    }
}

void bgra8_to_rgba8(const uint8_t* srcBgra8, int pixelCount, uint8_t* dstRgba8) {
    if (!srcBgra8 || !dstRgba8 || pixelCount <= 0) return;
    for (int i = 0; i < pixelCount; ++i) {
        const uint8_t b = srcBgra8[i * 4 + 0];
        const uint8_t g = srcBgra8[i * 4 + 1];
        const uint8_t r = srcBgra8[i * 4 + 2];
        const uint8_t a = srcBgra8[i * 4 + 3];
        dstRgba8[i * 4 + 0] = r;
        dstRgba8[i * 4 + 1] = g;
        dstRgba8[i * 4 + 2] = b;
        dstRgba8[i * 4 + 3] = a;
    }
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

    if (std::abs(effectiveAspect - outAspect) / outAspect <= 0.002) {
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

Point2i remap_engine_to_mouse(
    int engX,
    int engY,
    const ViewportRect& vp,
    int engineClientW,
    int engineClientH) {
    if (vp.w <= 0 || vp.h <= 0 || engineClientW <= 0 || engineClientH <= 0) {
        return {vp.x, vp.y};
    }
    const int clampedX = std::clamp(engX, 0, engineClientW - 1);
    const int clampedY = std::clamp(engY, 0, engineClientH - 1);
    const double u = (static_cast<double>(clampedX) + 0.5) / static_cast<double>(engineClientW);
    const double v = (static_cast<double>(clampedY) + 0.5) / static_cast<double>(engineClientH);
    const int wx = std::clamp(vp.x + static_cast<int>(std::floor(u * vp.w)), vp.x, vp.x + vp.w - 1);
    const int wy = std::clamp(vp.y + static_cast<int>(std::floor(v * vp.h)), vp.y, vp.y + vp.h - 1);
    return {wx, wy};
}

std::wstring big5_to_utf16(const char* big5) {
    if (!big5 || big5[0] == '\0') return {};
    const int needed = MultiByteToWideChar(950, 0, big5, -1, nullptr, 0);
    if (needed <= 1) {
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

bool rewrite_nocd_path(
    const char* inPath,
    const std::string& gameRootDir,
    std::string& outPath) {
    if (!inPath || gameRootDir.empty()) return false;
    const size_t len = std::strlen(inPath);
    // Minimum "<X>:\MultiMedia" = 13 chars
    if (len < 13) return false;
    if (!std::isalpha(static_cast<unsigned char>(inPath[0])) || inPath[1] != ':') return false;
    if (inPath[2] != '\\' && inPath[2] != '/') return false;

    const char* afterRoot = inPath + 3;
    static constexpr const char kMarker[] = "multimedia";
    for (int i = 0; i < 10; ++i) {
        if (std::tolower(static_cast<unsigned char>(afterRoot[i])) != kMarker[i]) {
            return false;
        }
    }
    const char sep = afterRoot[10];
    if (sep != '\0' && sep != '\\' && sep != '/') {
        return false;
    }

    outPath = gameRootDir;
    if (!outPath.empty() && outPath.back() != '\\' && outPath.back() != '/') {
        outPath.push_back('\\');
    }
    outPath.append("MultiMedia");
    if (sep != '\0') {
        outPath.push_back('\\');
        outPath.append(normalize_slashes(afterRoot + 11));
    }
    return true;
}

bool is_virtual_registry_key(const char* subKey) {
    if (!subKey || subKey[0] == '\0') return false;
    std::string norm = lower_ascii(normalize_slashes(subKey));
    while (!norm.empty() && norm.front() == '\\') norm.erase(norm.begin());
    while (!norm.empty() && norm.back() == '\\') norm.pop_back();
    static constexpr const char kTarget[] = "software\\game\\kalpa2";
    if (norm == kTarget) return true;
    return norm.size() > (sizeof(kTarget) - 1) &&
           norm.compare(0, sizeof(kTarget) - 1, kTarget) == 0 &&
           norm[sizeof(kTarget) - 1] == '\\';
}

} // namespace ychjl
