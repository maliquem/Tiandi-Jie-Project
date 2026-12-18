#include "hd_texture_pack.h"

#include "runtime_util.h"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

namespace ychjl {
namespace {

// Verified RPG.exe (CRC32 0x96F835A0, ImageBase 0x00400000) globals:
constexpr uint32_t kRvaDdwProPtr = 0x0049F6C0u; // VA 0x0089F6C0 -> C_DDW_PRO* (+0x28=mode, +0x3C=bpp 16/15, +0x68=offscreenBuf)
constexpr uint32_t kRvaCamX = 0x00578514u;      // VA 0x00978514 -> int32 camX
constexpr uint32_t kRvaCamY = 0x00578518u;      // VA 0x00978518 -> int32 camY

// All 11 verified position-independent function prologues in RPG.exe (.text).
const HdHookSite kYchjlHd2dSites[] = {
    {0x006640u, 6u, {0x56u, 0x8Bu, 0xF1u, 0x8Bu, 0x46u, 0x24u}, "CMapBg::Dtor"},
    {0x006660u, 5u, {0xB8u, 0x40u, 0x4Eu, 0x00u, 0x00u}, "CMapBg::Load"},
    {0x0068A0u, 5u, {0x53u, 0x55u, 0x56u, 0x8Bu, 0xF1u}, "CMapBg::Draw"},
    {0x0070A0u, 6u, {0x56u, 0x8Bu, 0xF1u, 0x8Bu, 0x46u, 0x30u}, "CSF2_1::Dtor"},
    {0x0070D0u, 7u, {0x8Bu, 0x44u, 0x24u, 0x10u, 0x56u, 0x8Bu, 0xF1u}, "CSF2_1::Load"},
    {0x0075E0u, 6u, {0x83u, 0xECu, 0x2Cu, 0x53u, 0x55u, 0x56u}, "CSF2_1::Draw555"},
    {0x007AC0u, 6u, {0x83u, 0xECu, 0x2Cu, 0x53u, 0x55u, 0x56u}, "CSF2_1::Draw565"},
    {0x028C80u, 6u, {0x56u, 0x8Bu, 0xF1u, 0x8Bu, 0x46u, 0x1Cu}, "CSF2_2::Dtor"},
    {0x028CB0u, 7u, {0x51u, 0x53u, 0x55u, 0x8Bu, 0x6Cu, 0x24u, 0x10u}, "CSF2_2::InitFromBuf"},
    {0x0294F0u, 6u, {0x83u, 0xECu, 0x24u, 0x53u, 0x55u, 0x56u}, "CSF2_2::DrawNormal"},
    {0x029AF0u, 6u, {0x83u, 0xECu, 0x44u, 0x57u, 0x8Bu, 0xF9u}, "CSF2_2::DrawMirror"},
};

// All 16 strictly forbidden Bucket-C combat/FX/floor DATs (0% upscale ever).
constexpr const char* kForbiddenBucketCDats[] = {
    "attdir.dat", "bakdir.dat", "defdir.dat", "effdir.dat", "enddir.dat",
    "flrdir.dat", "hitdir.dat", "lupdir.dat", "magdir.dat", "misdir.dat",
    "movdir.dat", "reddir.dat", "shodir.dat", "stndir.dat", "usedir.dat",
    "wekdir.dat",
};

// Bounded CPU cache budget safe for 32-bit x86 address space.
constexpr size_t kMaxCpuCacheBytes = 128u * 1024u * 1024u;

inline uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    static constexpr std::array<uint32_t, 256> kTable = make_crc32_table();
    for (size_t i = 0; i < len; ++i) {
        crc = kTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

inline uint8_t expand5_to_8(uint16_t c5) {
    return static_cast<uint8_t>((c5 << 3) | (c5 >> 2));
}

inline uint8_t expand6_to_8(uint16_t c6) {
    return static_cast<uint8_t>((c6 << 2) | (c6 >> 4));
}

inline uint16_t rgb565_to_canonical_rgb555(uint16_t px565) {
    return static_cast<uint16_t>(((px565 >> 1) & 0x7FE0u) | (px565 & 0x001Fu));
}

inline void expand_px16_to_rgba(uint16_t px, bool isRgb565, uint8_t& r, uint8_t& g, uint8_t& b) {
    if (isRgb565) {
        r = expand5_to_8(static_cast<uint16_t>((px >> 11) & 0x1Fu));
        g = expand6_to_8(static_cast<uint16_t>((px >> 5) & 0x3Fu));
        b = expand5_to_8(static_cast<uint16_t>(px & 0x1Fu));
    } else {
        r = expand5_to_8(static_cast<uint16_t>((px >> 10) & 0x1Fu));
        g = expand5_to_8(static_cast<uint16_t>((px >> 5) & 0x1Fu));
        b = expand5_to_8(static_cast<uint16_t>(px & 0x1Fu));
    }
}

std::string basename_lower(const std::string& path) {
    const size_t slash = path.find_last_of("\\/");
    return lower_ascii((slash == std::string::npos) ? path : path.substr(slash + 1u));
}

std::string stem_lower(const std::string& path) {
    std::string base = basename_lower(path);
    const size_t dot = base.find_last_of('.');
    return (dot == std::string::npos) ? base : base.substr(0u, dot);
}

std::string parent_dir_name_lower(const std::string& path) {
    const size_t slash = path.find_last_of("\\/");
    if (slash == std::string::npos || slash == 0u) return {};
    const size_t prev = path.find_last_of("\\/", slash - 1u);
    const size_t start = (prev == std::string::npos) ? 0u : (prev + 1u);
    return lower_ascii(path.substr(start, slash - start));
}

bool parse_hex_thumb_rgb(const std::string& hex, std::array<uint8_t, 48>& outRgb) {
    if (hex.size() != 96u) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < 48u; ++i) {
        const int hi = nibble(hex[i * 2u]);
        const int lo = nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return false;
        outRgb[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool safe_compute_pixels_thumb_rgb(
    const uint16_t* pixels,
    int width,
    int height,
    bool isRgb565,
    uint8_t outRgb[48]) {
    if (!pixels || width <= 0 || height <= 0 || !outRgb) return false;
    __try {
        int idx = 0;
        for (int gy = 0; gy < 4; ++gy) {
            const int y0 = (gy * height) / 4;
            const int y1 = std::max(y0 + 1, ((gy + 1) * height) / 4);
            for (int gx = 0; gx < 4; ++gx) {
                const int x0 = (gx * width) / 4;
                const int x1 = std::max(x0 + 1, ((gx + 1) * width) / 4);
                uint64_t sumR = 0, sumG = 0, sumB = 0;
                const uint64_t cnt = static_cast<uint64_t>(y1 - y0) * static_cast<uint64_t>(x1 - x0);
                for (int y = y0; y < y1; ++y) {
                    const uint16_t* row = pixels + static_cast<size_t>(y) * static_cast<size_t>(width);
                    for (int x = x0; x < x1; ++x) {
                        uint8_t r8 = 0, g8 = 0, b8 = 0;
                        expand_px16_to_rgba(isRgb565 ? row[x] : static_cast<uint16_t>(row[x] & 0x7FFFu), isRgb565, r8, g8, b8);
                        sumR += r8;
                        sumG += g8;
                        sumB += b8;
                    }
                }
                outRgb[idx++] = static_cast<uint8_t>(sumR / cnt);
                outRgb[idx++] = static_cast<uint8_t>(sumG / cnt);
                outRgb[idx++] = static_cast<uint8_t>(sumB / cnt);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string join_windows_path(const std::string& base, const std::string& rel) {
    std::string out = base;
    if (!out.empty() && out.back() != '\\' && out.back() != '/') {
        out.push_back('\\');
    }
    for (char c : rel) {
        out.push_back((c == '/') ? '\\' : c);
    }
    return out;
}

struct ActiveSf2Binding {
    uint32_t assetId = 0;
    const uint8_t* sf2Buf = nullptr;
    size_t sf2Span = 0;
    bool isRgb565Tiles = true;
};

struct ActiveMapBgBinding {
    uint32_t assetId = 0;
    const uint16_t* pixels = nullptr;
    int width = 0;
    int height = 0;
    uint32_t generation = 0;
};

struct PendingDrawItem {
    enum class Kind : uint8_t { Sf2, BackdropTile };
    Kind kind = Kind::Sf2;
    uint32_t assetId = 0;
    // SF2 fields
    const void* sf2Owner = nullptr;
    uint32_t frameIdx = 0;
    const uint8_t* sf2Buf = nullptr;
    size_t sf2Span = 0;
    bool isRgb565Tiles = true;
    bool flipX = false;
    // Backdrop tile fields
    const void* mapBgOwner = nullptr;
    const uint16_t* backdropPixels = nullptr;
    int backdropW = 0;
    int backdropH = 0;
    int32_t backdropColorKey = -1;
    uint32_t backdropGen = 0;
    BackdropTileSlice slice{};
    // Screen rect (used by SF2; backdrop uses slice)
    int dstX = 0;
    int dstY = 0;
};

// Runtime global state protected by g_hdMutex
std::mutex g_hdMutex;
HMODULE g_hdMainExe = nullptr;
std::string g_hdGameRoot;
BucketBManifest g_manifest;
std::unordered_map<void*, ActiveSf2Binding> g_sf2ToAsset;
std::unordered_map<void*, ActiveMapBgBinding> g_mapBgToAsset;
std::unordered_map<uint64_t, std::shared_ptr<HdPictureData>> g_picCache;
size_t g_picCacheBytes = 0;
std::vector<PendingDrawItem> g_pendingDraws;
std::vector<HdQuadDraw> g_lastCommittedQuads;
std::string g_activeMapDatStem;
uint32_t g_lastFbChecksum = 0;
uint32_t g_backdropGenCounter = 1;
std::atomic<bool> g_hdHooksInstalled{false};

std::atomic<uint64_t> g_statSf2Matched{0};
std::atomic<uint64_t> g_statJpgMatched{0};
std::atomic<uint64_t> g_statQuadsEmitted{0};

// Exact x86 __thiscall trampoline function pointer types
using FnCMapBgDtor = void(__thiscall*)(void*);
using FnCMapBgLoad = void(__thiscall*)(void*, const char*, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t);
using FnCMapBgDraw = void(__thiscall*)(void*);
using FnCSF2_1_Dtor = void(__thiscall*)(void*);
using FnCSF2_1_Load = void(__thiscall*)(void*, const char*, int32_t, int32_t, int32_t, int32_t, int32_t);
using FnCSF2_1_Draw = void(__thiscall*)(void*, int32_t, int32_t, int32_t, int32_t, void*);
using FnCSF2_2_Dtor = void(__thiscall*)(void*);
using FnCSF2_2_InitFromBuf = void(__thiscall*)(void*, const uint8_t*);
using FnCSF2_2_Draw = uint8_t(__thiscall*)(void*, const void*, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t);

FnCMapBgDtor g_origCMapBgDtor = nullptr;
FnCMapBgLoad g_origCMapBgLoad = nullptr;
FnCMapBgDraw g_origCMapBgDraw = nullptr;
FnCSF2_1_Dtor g_origCSF2_1_Dtor = nullptr;
FnCSF2_1_Load g_origCSF2_1_Load = nullptr;
FnCSF2_1_Draw g_origCSF2_1_Draw555 = nullptr;
FnCSF2_1_Draw g_origCSF2_1_Draw565 = nullptr;
FnCSF2_2_Dtor g_origCSF2_2_Dtor = nullptr;
FnCSF2_2_InitFromBuf g_origCSF2_2_InitFromBuf = nullptr;
FnCSF2_2_Draw g_origCSF2_2_DrawNormal = nullptr;
FnCSF2_2_Draw g_origCSF2_2_DrawMirror = nullptr;

// --- SEH readers for RPG.exe structs ---

bool safe_read_ddw_state(void*& outOffscreenBuf, int32_t& outBpp, int32_t& outViewW, int32_t& outViewH) {
    outOffscreenBuf = nullptr;
    outBpp = 16;
    outViewW = 640;
    outViewH = 480;
    if (!g_hdMainExe) return false;
    __try {
        const auto* base = reinterpret_cast<const uint8_t*>(g_hdMainExe);
        const auto* ddw = *reinterpret_cast<const uint8_t* const*>(base + kRvaDdwProPtr);
        if (!ddw) return false;
        outOffscreenBuf = *reinterpret_cast<void* const*>(ddw + 0x68u);
        outBpp = *reinterpret_cast<const int32_t*>(ddw + 0x3Cu);
        const auto* mode = *reinterpret_cast<const uint8_t* const*>(ddw + 0x28u);
        if (mode) {
            outViewW = *reinterpret_cast<const int32_t*>(mode + 0x04u);
            outViewH = *reinterpret_cast<const int32_t*>(mode + 0x08u);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_cam_pos(int32_t& outCamX, int32_t& outCamY) {
    outCamX = 0;
    outCamY = 0;
    if (!g_hdMainExe) return false;
    __try {
        const auto* base = reinterpret_cast<const uint8_t*>(g_hdMainExe);
        outCamX = *reinterpret_cast<const int32_t*>(base + kRvaCamX);
        outCamY = *reinterpret_cast<const int32_t*>(base + kRvaCamY);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_cstr(const char* ptr, std::string& out) {
    out.clear();
    if (!ptr) return false;
    __try {
        for (size_t i = 0; i < 260u; ++i) {
            const char c = ptr[i];
            if (c == '\0') return !out.empty();
            out.push_back(c);
        }
        return !out.empty();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.clear();
        return false;
    }
}

bool safe_compute_sf2_fp(const uint8_t* sf2Buf, bool isRgb565Tiles, Sf2Fingerprint& outFp) {
    if (!sf2Buf) return false;
    __try {
        return compute_sf2_fingerprint(sf2Buf, 64u * 1024u * 1024u, isRgb565Tiles, outFp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_decode_sf2_frame(
    const uint8_t* sf2Buf,
    size_t sf2Span,
    uint32_t frameIdx,
    bool isRgb565Tiles,
    HdPictureData* outData) {
    if (!sf2Buf || !outData) return false;
    __try {
        return decode_sf2_frame_1x(
            sf2Buf, sf2Span, frameIdx, isRgb565Tiles,
            outData->width1x, outData->height1x,
            outData->refRgb16, outData->refOpaque, outData->refRgba1x);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_build_backdrop_tile_ref(
    const uint16_t* fullPixels,
    int fullW,
    int fullH,
    const BackdropTileSlice& sl,
    SurfacePixelFormat fmt,
    int32_t colorKey,
    HdPictureData* outData) {
    if (!fullPixels || !outData) return false;
    __try {
        outData->width1x = sl.tileW1x;
        outData->height1x = sl.tileH1x;
        return build_backdrop_tile_1x_ref(
            fullPixels, fullW, fullH,
            sl.tileX1x, sl.tileY1x, sl.tileW1x, sl.tileH1x,
            fmt, colorKey,
            outData->refRgb16, outData->refOpaque, outData->refRgba1x);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_cmapbg_fields(
    const void* self,
    int32_t& offX,
    int32_t& offY,
    int32_t& scrollFlag,
    int32_t& layerFlag,
    int32_t& layerMode,
    const uint16_t*& pixels,
    int32_t& w,
    int32_t& h) {
    if (!self) return false;
    __try {
        const auto* raw = static_cast<const uint8_t*>(self);
        offX = *reinterpret_cast<const int32_t*>(raw + 0x00u);
        offY = *reinterpret_cast<const int32_t*>(raw + 0x04u);
        scrollFlag = *reinterpret_cast<const int32_t*>(raw + 0x10u);
        layerFlag = *reinterpret_cast<const int32_t*>(raw + 0x1Cu);
        layerMode = *reinterpret_cast<const int32_t*>(raw + 0x20u);
        pixels = *reinterpret_cast<const uint16_t* const*>(raw + 0x24u);
        w = *reinterpret_cast<const int32_t*>(raw + 0x28u);
        h = *reinterpret_cast<const int32_t*>(raw + 0x2Cu);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_csf2_1_load_buf(const void* self, const uint8_t*& outBuf) {
    outBuf = nullptr;
    if (!self) return false;
    __try {
        outBuf = *reinterpret_cast<const uint8_t* const*>(static_cast<const uint8_t*>(self) + 0x30u);
        return outBuf != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_csf2_1_draw_state(const void* self, int32_t& dstX, int32_t& dstY, int32_t& frameIdx) {
    if (!self) return false;
    __try {
        const auto* raw = static_cast<const uint8_t*>(self);
        const int32_t worldX = *reinterpret_cast<const int32_t*>(raw + 0x00u);
        const int32_t worldY = *reinterpret_cast<const int32_t*>(raw + 0x04u);
        const auto* layerPtr = *reinterpret_cast<const uint8_t* const*>(raw + 0x50u);
        frameIdx = *reinterpret_cast<const int32_t*>(raw + 0x5Cu);
        if (!layerPtr || frameIdx < 0) return false;
        const int16_t offX = *reinterpret_cast<const int16_t*>(layerPtr + 0x02u);
        const int16_t offY = *reinterpret_cast<const int16_t*>(layerPtr + 0x04u);
        int32_t camX = 0, camY = 0;
        safe_read_cam_pos(camX, camY);
        dstX = worldX + static_cast<int32_t>(offX) - camX;
        dstY = worldY + static_cast<int32_t>(offY) - camY;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_csf2_2_init_state(const void* self, const uint8_t*& outBuf, bool& outIsRgb565) {
    outBuf = nullptr;
    outIsRgb565 = true;
    if (!self) return false;
    __try {
        const auto* raw = static_cast<const uint8_t*>(self);
        outBuf = *reinterpret_cast<const uint8_t* const*>(raw + 0x1Cu);
        if (!outBuf) return false;
        const int32_t bpp = *reinterpret_cast<const int32_t*>(raw + 0x130u);
        const uint32_t marker = *reinterpret_cast<const uint32_t*>(outBuf + 0x427Cu);
        outIsRgb565 = (bpp == 16) || (marker == 0x41u);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_csf2_2_draw_state(const void* self, const void* canvas, void*& outCanvasPixels, int32_t& outFrameIdx) {
    outCanvasPixels = nullptr;
    outFrameIdx = -1;
    if (!self || !canvas) return false;
    __try {
        outCanvasPixels = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(canvas) + 0x10u);
        outFrameIdx = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(self) + 0x48u);
        return outCanvasPixels != nullptr && outFrameIdx >= 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

size_t estimate_pic_bytes(const HdPictureData& d) {
    return d.rgba4x.size() + d.refRgba1x.size() + d.refRgb16.size() * 2u + d.refOpaque.size();
}

void maybe_trim_cpu_cache_locked(size_t incomingBytes) {
    if (g_picCacheBytes + incomingBytes > kMaxCpuCacheBytes || g_picCache.size() >= 64u) {
        g_picCache.clear();
        g_picCacheBytes = 0;
    }
}

void cache_negative_pic_locked(uint64_t key) {
    maybe_trim_cpu_cache_locked(0u);
    g_picCache[key] = nullptr;
}

std::shared_ptr<const HdPictureData> get_or_load_sf2_hd_frame_locked(
    uint32_t assetId,
    uint32_t frameIdx,
    const uint8_t* sf2Buf,
    size_t sf2Span,
    bool isRgb565Tiles) {
    const uint64_t key =
        (static_cast<uint64_t>(isRgb565Tiles ? 1u : 0u) << 62) |
        (static_cast<uint64_t>(assetId) << 16) |
        static_cast<uint64_t>(frameIdx & 0xFFFFu);
    auto it = g_picCache.find(key);
    if (it != g_picCache.end()) {
        return it->second;
    }
    if (assetId >= g_manifest.sf2Entries.size() || !sf2Buf || sf2Span < kSf2HeaderSize) {
        return nullptr;
    }
    const BucketBSf2Entry& entry = g_manifest.sf2Entries[assetId];
    if (frameIdx >= entry.frameCount) {
        return nullptr;
    }

    char pngName[32];
    std::snprintf(pngName, sizeof(pngName), "f%03u.png", frameIdx);
    std::string pngPath = join_windows_path(join_windows_path(g_hdGameRoot, entry.hdDir), pngName);
    int w4 = 0, h4 = 0;
    std::vector<uint8_t> rgba4;
    if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) {
        if (entry.fallbackHdDir.empty()) {
            cache_negative_pic_locked(key);
            return nullptr;
        }
        pngPath = join_windows_path(join_windows_path(g_hdGameRoot, entry.fallbackHdDir), pngName);
        if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) {
            cache_negative_pic_locked(key);
            return nullptr;
        }
    }

    auto data = std::make_shared<HdPictureData>();
    data->cacheKey = key;
    data->width4x = w4;
    data->height4x = h4;
    data->rgba4x = std::move(rgba4);
    data->pixelFormat = isRgb565Tiles ? SurfacePixelFormat::Rgb565 : SurfacePixelFormat::Rgb555;

    if (!safe_decode_sf2_frame(sf2Buf, sf2Span, frameIdx, isRgb565Tiles, data.get()) ||
        data->width1x * 4 != data->width4x ||
        data->height1x * 4 != data->height4x) {
        cache_negative_pic_locked(key);
        return nullptr;
    }

    const size_t bytes = estimate_pic_bytes(*data);
    maybe_trim_cpu_cache_locked(bytes);
    g_picCache[key] = data;
    g_picCacheBytes += bytes;
    return data;
}

std::shared_ptr<const HdPictureData> get_or_load_backdrop_tile_locked(
    const PendingDrawItem& item,
    SurfacePixelFormat fmt) {
    if (item.assetId >= g_manifest.jpgEntries.size() || !item.backdropPixels) return nullptr;
    const BucketBJpgEntry& entry = g_manifest.jpgEntries[item.assetId];

    const uint64_t ckMode = (item.backdropColorKey == 0x07FF) ? 2ull : ((item.backdropColorKey == 0x0000) ? 1ull : 0ull);
    const uint64_t key =
        (1ull << 63) |
        (static_cast<uint64_t>(item.backdropGen & 0xFFFFu) << 44) |
        (ckMode << 40) |
        (static_cast<uint64_t>(item.assetId & 0xFFFFFu) << 20) |
        (static_cast<uint64_t>(item.slice.ty & 0x3FF) << 10) |
        static_cast<uint64_t>(item.slice.tx & 0x3FF);
    auto it = g_picCache.find(key);
    if (it != g_picCache.end()) {
        return it->second;
    }

    char tileName[48];
    std::snprintf(tileName, sizeof(tileName), "t_%d_%d.png", item.slice.tx, item.slice.ty);
    const std::string pngPath = join_windows_path(join_windows_path(g_hdGameRoot, entry.hdDir), tileName);
    int w4 = 0, h4 = 0;
    std::vector<uint8_t> rgba4;
    if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) {
        // Tile pack not generated on disk for this map; cache negative lookup with cache trim bound.
        cache_negative_pic_locked(key);
        return nullptr;
    }
    if (w4 != item.slice.tileW1x * 4 || h4 != item.slice.tileH1x * 4 ||
        w4 > kMaxHdTileDim4x || h4 > kMaxHdTileDim4x) {
        cache_negative_pic_locked(key);
        return nullptr;
    }

    auto data = std::make_shared<HdPictureData>();
    data->cacheKey = key;
    data->width4x = w4;
    data->height4x = h4;
    data->rgba4x = std::move(rgba4);
    data->pixelFormat = fmt;

    if (!safe_build_backdrop_tile_ref(
            item.backdropPixels, item.backdropW, item.backdropH,
            item.slice, fmt, item.backdropColorKey, data.get())) {
        return nullptr;
    }

    const size_t bytes = estimate_pic_bytes(*data);
    maybe_trim_cpu_cache_locked(bytes);
    g_picCache[key] = data;
    g_picCacheBytes += bytes;
    return data;
}

// ---------------------------------------------------------------------------
// Detour Hooks for CMapBg, CSF2_1, and CSF2_2
// ---------------------------------------------------------------------------

void unbind_mapbg(void* self) {
    if (!self) return;
    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_mapBgToAsset.erase(self);
    std::erase_if(g_pendingDraws, [self](const PendingDrawItem& d) {
        return d.kind == PendingDrawItem::Kind::BackdropTile && d.mapBgOwner == self;
    });
}

void unbind_sf2(void* self) {
    if (!self) return;
    std::lock_guard<std::mutex> lk(g_hdMutex);
    const uint8_t* dyingBuf = nullptr;
    auto it = g_sf2ToAsset.find(self);
    if (it != g_sf2ToAsset.end()) {
        dyingBuf = it->second.sf2Buf;
        g_sf2ToAsset.erase(it);
    }
    std::erase_if(g_pendingDraws, [self, dyingBuf](const PendingDrawItem& d) {
        return d.kind == PendingDrawItem::Kind::Sf2 &&
               (d.sf2Owner == self || (dyingBuf != nullptr && d.sf2Buf == dyingBuf));
    });
}

void __fastcall Hook_CMapBg_Dtor(void* self, void* /*edx*/) {
    unbind_mapbg(self);
    if (g_origCMapBgDtor) {
        g_origCMapBgDtor(self);
    }
}

void __fastcall Hook_CMapBg_Load(
    void* self,
    void* /*edx*/,
    const char* filename,
    int32_t offX,
    int32_t offY,
    int32_t scrollFlag,
    int32_t speedX,
    int32_t speedY,
    int32_t arg7,
    int32_t layerMode) {
    unbind_mapbg(self);
    std::string fname;
    safe_read_cstr(filename, fname);

    if (g_origCMapBgLoad) {
        g_origCMapBgLoad(self, filename, offX, offY, scrollFlag, speedX, speedY, arg7, layerMode);
    }
    if (!self || fname.empty()) return;

    int32_t oX = 0, oY = 0, sFlag = 0, lFlag = 0, lMode = 0, w = 0, h = 0;
    const uint16_t* pixels = nullptr;
    if (!safe_read_cmapbg_fields(self, oX, oY, sFlag, lFlag, lMode, pixels, w, h)) return;
    if (!pixels || w <= 0 || h <= 0) return;

    void* offscreenBuf = nullptr;
    int32_t bpp = 16, viewW = 640, viewH = 480;
    safe_read_ddw_state(offscreenBuf, bpp, viewW, viewH);
    const SurfacePixelFormat fmt = (bpp == 15) ? SurfacePixelFormat::Rgb555 : SurfacePixelFormat::Rgb565;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    uint32_t assetId = 0;
    if (resolve_jpg_backdrop_asset(g_manifest, fname, g_activeMapDatStem, pixels, w, h, fmt, assetId)) {
        const uint32_t gen = ++g_backdropGenCounter;
        g_mapBgToAsset[self] = ActiveMapBgBinding{assetId, pixels, w, h, gen};
        g_statJpgMatched.fetch_add(1u, std::memory_order_relaxed);
    }
}

void __fastcall Hook_CMapBg_Draw(void* self, void* /*edx*/) {
    if (g_origCMapBgDraw) {
        g_origCMapBgDraw(self);
    }
    if (!self) return;

    int32_t offX = 0, offY = 0, scrollFlag = 0, layerFlag = 0, layerMode = 0, w = 0, h = 0;
    const uint16_t* pixels = nullptr;
    if (!safe_read_cmapbg_fields(self, offX, offY, scrollFlag, layerFlag, layerMode, pixels, w, h)) return;
    if (!pixels || w <= 0 || h <= 0 || scrollFlag != 0) return;

    void* offscreenBuf = nullptr;
    int32_t bpp = 16, viewW = 640, viewH = 480;
    if (!safe_read_ddw_state(offscreenBuf, bpp, viewW, viewH)) return;
    int32_t camX = 0, camY = 0;
    safe_read_cam_pos(camX, camY);

    const int32_t colorKey = (layerMode == 2 || layerMode == 10) ? 0x07FF : ((layerFlag > 0) ? 0x0000 : -1);

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_mapBgToAsset.find(self);
    if (it == g_mapBgToAsset.end()) return;
    if (it->second.pixels != pixels || it->second.width != w || it->second.height != h) return;

    const BucketBJpgEntry& entry = g_manifest.jpgEntries[it->second.assetId];
    std::vector<BackdropTileSlice> slices;
    plan_backdrop_visible_tiles(
        w, h, entry.tileW1x, entry.tileH1x,
        offX + camX, offY + camY, viewW, viewH,
        slices);

    for (const auto& sl : slices) {
        if (g_pendingDraws.size() >= 64u) break;
        PendingDrawItem item{};
        item.kind = PendingDrawItem::Kind::BackdropTile;
        item.assetId = it->second.assetId;
        item.mapBgOwner = self;
        item.backdropPixels = pixels;
        item.backdropW = w;
        item.backdropH = h;
        item.backdropColorKey = colorKey;
        item.backdropGen = it->second.generation;
        item.slice = sl;
        g_pendingDraws.push_back(item);
    }
}

void __fastcall Hook_CSF2_1_Dtor(void* self, void* /*edx*/) {
    unbind_sf2(self);
    if (g_origCSF2_1_Dtor) {
        g_origCSF2_1_Dtor(self);
    }
}

void __fastcall Hook_CSF2_1_Load(
    void* self,
    void* /*edx*/,
    const char* filename,
    int32_t a2,
    int32_t a3,
    int32_t a4,
    int32_t a5,
    int32_t a6) {
    unbind_sf2(self);
    if (g_origCSF2_1_Load) {
        g_origCSF2_1_Load(self, filename, a2, a3, a4, a5, a6);
    }
    if (!self) return;

    const uint8_t* sf2Buf = nullptr;
    if (!safe_read_csf2_1_load_buf(self, sf2Buf)) return;

    void* offscreenBuf = nullptr;
    int32_t bpp = 16, viewW = 640, viewH = 480;
    safe_read_ddw_state(offscreenBuf, bpp, viewW, viewH);
    const bool isRgb565 = (bpp == 16);

    Sf2Fingerprint fp{};
    if (!safe_compute_sf2_fp(sf2Buf, isRgb565, fp)) return;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_manifest.sf2ByFp.find(fp);
    if (it != g_manifest.sf2ByFp.end()) {
        g_sf2ToAsset[self] = ActiveSf2Binding{it->second, sf2Buf, fp.spanSize, isRgb565};
        g_statSf2Matched.fetch_add(1u, std::memory_order_relaxed);
    }
}

void record_csf2_1_draw(void* self, int32_t blendMode) {
    if (!self || (blendMode != 0 && blendMode != 1 && blendMode != 2)) return;
    int32_t dstX = 0, dstY = 0, frameIdx = -1;
    if (!safe_read_csf2_1_draw_state(self, dstX, dstY, frameIdx)) return;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_sf2ToAsset.find(self);
    if (it != g_sf2ToAsset.end() && g_pendingDraws.size() < 64u) {
        PendingDrawItem item{};
        item.kind = PendingDrawItem::Kind::Sf2;
        item.assetId = it->second.assetId;
        item.sf2Owner = self;
        item.frameIdx = static_cast<uint32_t>(frameIdx);
        item.sf2Buf = it->second.sf2Buf;
        item.sf2Span = it->second.sf2Span;
        item.isRgb565Tiles = it->second.isRgb565Tiles;
        item.flipX = false;
        item.dstX = dstX;
        item.dstY = dstY;
        g_pendingDraws.push_back(item);
    }
}

void __fastcall Hook_CSF2_1_Draw555(
    void* self, void* /*edx*/,
    int32_t blendMode, int32_t p1, int32_t p2, int32_t p3, void* maskObj) {
    if (g_origCSF2_1_Draw555) {
        g_origCSF2_1_Draw555(self, blendMode, p1, p2, p3, maskObj);
    }
    record_csf2_1_draw(self, blendMode);
}

void __fastcall Hook_CSF2_1_Draw565(
    void* self, void* /*edx*/,
    int32_t blendMode, int32_t p1, int32_t p2, int32_t p3, void* maskObj) {
    if (g_origCSF2_1_Draw565) {
        g_origCSF2_1_Draw565(self, blendMode, p1, p2, p3, maskObj);
    }
    record_csf2_1_draw(self, blendMode);
}

void __fastcall Hook_CSF2_2_Dtor(void* self, void* /*edx*/) {
    unbind_sf2(self);
    if (g_origCSF2_2_Dtor) {
        g_origCSF2_2_Dtor(self);
    }
}

void __fastcall Hook_CSF2_2_InitFromBuf(void* self, void* /*edx*/, const uint8_t* rawBuf) {
    unbind_sf2(self);
    if (g_origCSF2_2_InitFromBuf) {
        g_origCSF2_2_InitFromBuf(self, rawBuf);
    }
    if (!self) return;

    const uint8_t* sf2Buf = nullptr;
    bool isRgb565 = true;
    if (!safe_read_csf2_2_init_state(self, sf2Buf, isRgb565)) return;

    Sf2Fingerprint fp{};
    if (!safe_compute_sf2_fp(sf2Buf, isRgb565, fp)) return;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_manifest.sf2ByFp.find(fp);
    if (it != g_manifest.sf2ByFp.end()) {
        g_sf2ToAsset[self] = ActiveSf2Binding{it->second, sf2Buf, fp.spanSize, isRgb565};
        g_statSf2Matched.fetch_add(1u, std::memory_order_relaxed);
    }
}

void record_csf2_2_draw(void* self, const void* canvas, int32_t x, int32_t y, int32_t blendMode, bool flipX) {
    if (!self || !canvas || (blendMode != 0 && blendMode != 1 && blendMode != 2)) return;

    void* offscreenBuf = nullptr;
    int32_t bpp = 16, viewW = 640, viewH = 480;
    if (!safe_read_ddw_state(offscreenBuf, bpp, viewW, viewH) || !offscreenBuf) return;

    void* canvasPixels = nullptr;
    int32_t frameIdx = -1;
    if (!safe_read_csf2_2_draw_state(self, canvas, canvasPixels, frameIdx)) return;
    if (canvasPixels != offscreenBuf) return;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_sf2ToAsset.find(self);
    if (it != g_sf2ToAsset.end() && g_pendingDraws.size() < 64u) {
        PendingDrawItem item{};
        item.kind = PendingDrawItem::Kind::Sf2;
        item.assetId = it->second.assetId;
        item.sf2Owner = self;
        item.frameIdx = static_cast<uint32_t>(frameIdx);
        item.sf2Buf = it->second.sf2Buf;
        item.sf2Span = it->second.sf2Span;
        item.isRgb565Tiles = it->second.isRgb565Tiles;
        item.flipX = flipX;
        item.dstX = x;
        item.dstY = y;
        g_pendingDraws.push_back(item);
    }
}

uint8_t __fastcall Hook_CSF2_2_DrawNormal(
    void* self, void* /*edx*/,
    const void* canvas, int32_t x, int32_t y, int32_t blendMode, int32_t p1, int32_t p2, int32_t p3) {
    const uint8_t ret = g_origCSF2_2_DrawNormal
                            ? g_origCSF2_2_DrawNormal(self, canvas, x, y, blendMode, p1, p2, p3)
                            : 0u;
    if (ret) {
        record_csf2_2_draw(self, canvas, x, y, blendMode, false);
    }
    return ret;
}

uint8_t __fastcall Hook_CSF2_2_DrawMirror(
    void* self, void* /*edx*/,
    const void* canvas, int32_t x, int32_t y, int32_t blendMode, int32_t p1, int32_t p2, int32_t p3) {
    const uint8_t ret = g_origCSF2_2_DrawMirror
                            ? g_origCSF2_2_DrawMirror(self, canvas, x, y, blendMode, p1, p2, p3)
                            : 0u;
    if (ret) {
        record_csf2_2_draw(self, canvas, x, y, blendMode, true);
    }
    return ret;
}

uint8_t* build_trampoline_stub(uint8_t* stubCursor, uint8_t* origFunc, uint8_t stolenLen) {
    uint8_t* p = stubCursor;
    std::memcpy(p, origFunc, stolenLen);
    p += stolenLen;
    p[0] = 0xE9u;
    const int32_t relBack = static_cast<int32_t>((origFunc + stolenLen) - (p + 5));
    std::memcpy(p + 1, &relBack, 4u);
    p += 5;
    return p;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool is_forbidden_bucket_c_asset(const std::string& container, const std::string& entryPath) {
    std::string cNorm = lower_ascii(container);
    for (char& c : cNorm) {
        if (c == '\\') c = '/';
    }
    std::string eNorm = lower_ascii(entryPath);
    for (char& c : eNorm) {
        if (c == '\\') c = '/';
    }

    const std::string cName = basename_lower(cNorm);
    for (const char* forbidden : kForbiddenBucketCDats) {
        if (cName == forbidden) return true;
    }

    const std::string cWrap = "/" + cNorm;
    const std::string eWrap = "/" + eNorm;
    if (cNorm == "<loose>" && eWrap.find("/fight/") != std::string::npos) {
        return true;
    }

    const bool isSf2 = eNorm.size() >= 4u && eNorm.compare(eNorm.size() - 4u, 4u, ".sf2") == 0;
    if (isSf2 && (cWrap.find("/map/") != std::string::npos || eWrap.find("/map/") != std::string::npos)) {
        return true;
    }

    return false;
}

bool compute_sf2_fingerprint(
    const uint8_t* sf2Buf,
    size_t maxBytes,
    bool isRgb565Tiles,
    Sf2Fingerprint& outFp) {
    if (!sf2Buf || maxBytes < kSf2HeaderSize) return false;
    if (sf2Buf[0] != 'S' || sf2Buf[1] != 'F' || sf2Buf[2] != '2' || sf2Buf[3] != 0x05u) return false;

    uint16_t hdrSz = 0, tileW = 0, tileH = 0;
    std::memcpy(&hdrSz, sf2Buf + 0x05u, 2u);
    std::memcpy(&tileW, sf2Buf + 0x07u, 2u);
    std::memcpy(&tileH, sf2Buf + 0x09u, 2u);
    const uint8_t comp = sf2Buf[0x0Bu];
    if (hdrSz != kSf2HeaderSize || comp != 0x00u || tileW == 0u || tileH == 0u) return false;

    uint16_t animCnt = 0, frmCnt = 0, tileCnt = 0;
    uint32_t animOff = 0, animSz = 0, frmOff = 0, frmSz = 0, tileOff = 0, tileSz = 0;
    std::memcpy(&animCnt, sf2Buf + 0x14u, 2u);
    std::memcpy(&animOff, sf2Buf + 0x16u, 4u);
    std::memcpy(&animSz, sf2Buf + 0x1Au, 4u);
    std::memcpy(&frmCnt, sf2Buf + 0x1Eu, 2u);
    std::memcpy(&frmOff, sf2Buf + 0x20u, 4u);
    std::memcpy(&frmSz, sf2Buf + 0x24u, 4u);
    std::memcpy(&tileCnt, sf2Buf + 0x28u, 2u);
    std::memcpy(&tileOff, sf2Buf + 0x2Au, 4u);
    std::memcpy(&tileSz, sf2Buf + 0x2Eu, 4u);

    uint32_t span = kSf2HeaderSize;
    auto check_sec = [&](uint16_t cnt, uint32_t off, uint32_t sz) -> bool {
        if (cnt == 0u && sz == 0u) return true;
        if (!range_within(off, sz, maxBytes)) return false;
        const uint64_t end = static_cast<uint64_t>(off) + static_cast<uint64_t>(sz);
        if (end > 64ull * 1024ull * 1024ull) return false;
        if (static_cast<uint32_t>(end) > span) span = static_cast<uint32_t>(end);
        return true;
    };
    if (!check_sec(animCnt, animOff, animSz) ||
        !check_sec(frmCnt, frmOff, frmSz) ||
        !check_sec(tileCnt, tileOff, tileSz)) {
        return false;
    }

    // Header CRC32 with compression byte (0x0B) and runtime RGB565 marker dword (0x427C) zeroed.
    const uint8_t zero1 = 0u;
    const uint8_t zero4[4] = {0u, 0u, 0u, 0u};
    uint32_t hCrc = 0xFFFFFFFFu;
    hCrc = crc32_update(hCrc, sf2Buf, 0x0Bu);
    hCrc = crc32_update(hCrc, &zero1, 1u);
    hCrc = crc32_update(hCrc, sf2Buf + 0x0Cu, 0x427Cu - 0x0Cu);
    hCrc = crc32_update(hCrc, zero4, 4u);
    hCrc = crc32_update(hCrc, sf2Buf + 0x4280u, kSf2HeaderSize - 0x4280u);
    hCrc ^= 0xFFFFFFFFu;

    // Anim + Frame structure CRC32 (never mutated by RPG.exe).
    uint32_t sCrc = 0xFFFFFFFFu;
    if (animSz > 0u) sCrc = crc32_update(sCrc, sf2Buf + animOff, animSz);
    if (frmSz > 0u) sCrc = crc32_update(sCrc, sf2Buf + frmOff, frmSz);
    sCrc ^= 0xFFFFFFFFu;

    // Canonical RGB555 tile RLE stream CRC32 (invariant to RGB555->RGB565 in-place conversion).
    uint32_t tCrc = 0xFFFFFFFFu;
    if (tileCnt > 0u) {
        if (!range_within(tileOff, static_cast<uint64_t>(tileCnt) * 4ull, maxBytes)) return false;
        for (uint16_t t = 0; t < tileCnt; ++t) {
            uint32_t tOff = 0;
            std::memcpy(&tOff, sf2Buf + tileOff + static_cast<size_t>(t) * 4u, 4u);
            size_t pos = tOff;
            if (pos >= maxBytes) return false;
            for (uint16_t ty = 0; ty < tileH; ++ty) {
                uint16_t tx = 0;
                while (tx < tileW) {
                    if (pos >= maxBytes) return false;
                    const uint8_t ctrl = sf2Buf[pos++];
                    tCrc = crc32_update(tCrc, &ctrl, 1u);
                    const uint16_t cnt = static_cast<uint16_t>((ctrl & 0x3Fu) + 1u);
                    if (tx + cnt > tileW) return false;
                    const uint8_t tag = static_cast<uint8_t>(ctrl >> 6);
                    if (tag == 1u) {
                        // Transparent skip
                    } else if (tag == 3u) {
                        if (!range_within(pos, 2ull, maxBytes)) return false;
                        uint16_t px = 0;
                        std::memcpy(&px, sf2Buf + pos, 2u);
                        pos += 2u;
                        const uint16_t canon = isRgb565Tiles ? rgb565_to_canonical_rgb555(px) : static_cast<uint16_t>(px & 0x7FFFu);
                        const uint8_t le[2] = {static_cast<uint8_t>(canon & 0xFFu), static_cast<uint8_t>(canon >> 8)};
                        tCrc = crc32_update(tCrc, le, 2u);
                    } else {
                        if (!range_within(pos, static_cast<uint64_t>(cnt) * 2ull, maxBytes)) return false;
                        for (uint16_t k = 0; k < cnt; ++k) {
                            uint16_t px = 0;
                            std::memcpy(&px, sf2Buf + pos, 2u);
                            pos += 2u;
                            const uint16_t canon = isRgb565Tiles ? rgb565_to_canonical_rgb555(px) : static_cast<uint16_t>(px & 0x7FFFu);
                            const uint8_t le[2] = {static_cast<uint8_t>(canon & 0xFFu), static_cast<uint8_t>(canon >> 8)};
                            tCrc = crc32_update(tCrc, le, 2u);
                        }
                    }
                    tx = static_cast<uint16_t>(tx + cnt);
                }
            }
        }
    }
    tCrc ^= 0xFFFFFFFFu;

    outFp.spanSize = span;
    outFp.hdrCrc32 = hCrc;
    outFp.structCrc32 = sCrc;
    outFp.tileCrc32 = tCrc;
    return true;
}

bool decode_sf2_frame_1x(
    const uint8_t* sf2Buf,
    size_t maxBytes,
    uint32_t frameIdx,
    bool isRgb565Tiles,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outRgb16,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8) {
    outW = 0;
    outH = 0;
    outRgb16.clear();
    outOpaque.clear();
    outRgba8.clear();
    if (!sf2Buf || maxBytes < kSf2HeaderSize) return false;
    if (sf2Buf[0] != 'S' || sf2Buf[1] != 'F' || sf2Buf[2] != '2' || sf2Buf[3] != 0x05u) return false;

    uint16_t tileW = 0, tileH = 0, frmCnt = 0, tileCnt = 0;
    uint32_t frmTblOff = 0, tileTblOff = 0;
    std::memcpy(&tileW, sf2Buf + 0x07u, 2u);
    std::memcpy(&tileH, sf2Buf + 0x09u, 2u);
    std::memcpy(&frmCnt, sf2Buf + 0x1Eu, 2u);
    std::memcpy(&frmTblOff, sf2Buf + 0x20u, 4u);
    std::memcpy(&tileCnt, sf2Buf + 0x28u, 2u);
    std::memcpy(&tileTblOff, sf2Buf + 0x2Au, 4u);
    if (tileW == 0u || tileH == 0u || frameIdx >= frmCnt) return false;
    if (!range_within(frmTblOff, static_cast<uint64_t>(frmCnt) * 4ull, maxBytes)) return false;
    if (!range_within(tileTblOff, static_cast<uint64_t>(tileCnt) * 4ull, maxBytes)) return false;

    uint32_t frmOff = 0;
    std::memcpy(&frmOff, sf2Buf + frmTblOff + static_cast<size_t>(frameIdx) * 4u, 4u);
    if (!range_within(frmOff, 24ull, maxBytes)) return false;

    uint16_t cols = 0, rows = 0;
    std::memcpy(&cols, sf2Buf + frmOff, 2u);
    std::memcpy(&rows, sf2Buf + frmOff + 2u, 2u);
    const uint64_t nCells = static_cast<uint64_t>(cols) * static_cast<uint64_t>(rows);
    if (cols == 0u || rows == 0u || !range_within(static_cast<uint64_t>(frmOff) + 24ull, nCells * 2ull, maxBytes)) {
        return false;
    }

    const uint64_t w64 = static_cast<uint64_t>(cols) * static_cast<uint64_t>(tileW);
    const uint64_t h64 = static_cast<uint64_t>(rows) * static_cast<uint64_t>(tileH);
    if (w64 == 0ull || h64 == 0ull || w64 > 2048ull || h64 > 2048ull) return false;

    outW = static_cast<int>(w64);
    outH = static_cast<int>(h64);
    const size_t totalPx = static_cast<size_t>(outW) * static_cast<size_t>(outH);
    outRgb16.assign(totalPx, 0u);
    outOpaque.assign(totalPx, 0u);
    outRgba8.assign(totalPx * 4u, 0u);

    for (uint16_t r = 0; r < rows; ++r) {
        for (uint16_t c = 0; c < cols; ++c) {
            int16_t tidx = -1;
            std::memcpy(&tidx, sf2Buf + frmOff + 24u + (static_cast<size_t>(r) * cols + c) * 2u, 2u);
            if (tidx < 0) continue; // empty tile
            if (static_cast<uint16_t>(tidx) >= tileCnt) return false;

            uint32_t tileOff = 0;
            std::memcpy(&tileOff, sf2Buf + tileTblOff + static_cast<size_t>(tidx) * 4u, 4u);
            size_t pos = tileOff;
            if (pos >= maxBytes) return false;

            for (uint16_t ty = 0; ty < tileH; ++ty) {
                const int dy = static_cast<int>(r) * static_cast<int>(tileH) + static_cast<int>(ty);
                uint16_t tx = 0;
                while (tx < tileW) {
                    if (pos >= maxBytes) return false;
                    const uint8_t ctrl = sf2Buf[pos++];
                    const uint16_t cnt = static_cast<uint16_t>((ctrl & 0x3Fu) + 1u);
                    if (tx + cnt > tileW) return false;
                    const uint8_t tag = static_cast<uint8_t>(ctrl >> 6);

                    if (tag == 1u) {
                        // Transparent skip
                    } else if (tag == 3u) {
                        if (!range_within(pos, 2ull, maxBytes)) return false;
                        uint16_t px = 0;
                        std::memcpy(&px, sf2Buf + pos, 2u);
                        pos += 2u;
                        const uint16_t masked = isRgb565Tiles ? px : static_cast<uint16_t>(px & 0x7FFFu);
                        uint8_t r8 = 0, g8 = 0, b8 = 0;
                        expand_px16_to_rgba(masked, isRgb565Tiles, r8, g8, b8);
                        for (uint16_t k = 0; k < cnt; ++k) {
                            const int dx = static_cast<int>(c) * static_cast<int>(tileW) + static_cast<int>(tx + k);
                            const size_t idx = static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx);
                            outRgb16[idx] = masked;
                            outOpaque[idx] = 1u;
                            outRgba8[idx * 4u + 0u] = r8;
                            outRgba8[idx * 4u + 1u] = g8;
                            outRgba8[idx * 4u + 2u] = b8;
                            outRgba8[idx * 4u + 3u] = 255u;
                        }
                    } else {
                        if (!range_within(pos, static_cast<uint64_t>(cnt) * 2ull, maxBytes)) return false;
                        for (uint16_t k = 0; k < cnt; ++k) {
                            uint16_t px = 0;
                            std::memcpy(&px, sf2Buf + pos, 2u);
                            pos += 2u;
                            const uint16_t masked = isRgb565Tiles ? px : static_cast<uint16_t>(px & 0x7FFFu);
                            uint8_t r8 = 0, g8 = 0, b8 = 0;
                            expand_px16_to_rgba(masked, isRgb565Tiles, r8, g8, b8);
                            const int dx = static_cast<int>(c) * static_cast<int>(tileW) + static_cast<int>(tx + k);
                            const size_t idx = static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx);
                            outRgb16[idx] = masked;
                            outOpaque[idx] = 1u;
                            outRgba8[idx * 4u + 0u] = r8;
                            outRgba8[idx * 4u + 1u] = g8;
                            outRgba8[idx * 4u + 2u] = b8;
                            outRgba8[idx * 4u + 3u] = 255u;
                        }
                    }
                    tx = static_cast<uint16_t>(tx + cnt);
                }
            }
        }
    }
    return true;
}

void plan_backdrop_visible_tiles(
    int imgW1x,
    int imgH1x,
    int tileW1xCfg,
    int tileH1xCfg,
    int camX,
    int camY,
    int viewW,
    int viewH,
    std::vector<BackdropTileSlice>& outSlices) {
    outSlices.clear();
    if (imgW1x <= 0 || imgH1x <= 0 || viewW <= 0 || viewH <= 0) return;

    const int maxTile1x = kMaxHdTileDim4x / 4; // 1024 px @ 1x => 4096 px @ 4x (<< 16384 D3D11 limit)
    const int tw = std::clamp((tileW1xCfg > 0) ? tileW1xCfg : kDefaultBackdropTile1x, 64, maxTile1x);
    const int th = std::clamp((tileH1xCfg > 0) ? tileH1xCfg : kDefaultBackdropTile1x, 64, maxTile1x);

    const int visX0 = std::max(0, camX);
    const int visY0 = std::max(0, camY);
    const int visX1 = std::min(imgW1x, camX + viewW);
    const int visY1 = std::min(imgH1x, camY + viewH);
    if (visX0 >= visX1 || visY0 >= visY1) return;

    const int tx0 = visX0 / tw;
    const int tx1 = (visX1 - 1) / tw;
    const int ty0 = visY0 / th;
    const int ty1 = (visY1 - 1) / th;

    for (int ty = ty0; ty <= ty1; ++ty) {
        const int tileY = ty * th;
        const int tileH = std::min(th, imgH1x - tileY);
        const int iy0 = std::max(visY0, tileY);
        const int iy1 = std::min(visY1, tileY + tileH);
        if (iy0 >= iy1) continue;

        for (int tx = tx0; tx <= tx1; ++tx) {
            const int tileX = tx * tw;
            const int tileW = std::min(tw, imgW1x - tileX);
            const int ix0 = std::max(visX0, tileX);
            const int ix1 = std::min(visX1, tileX + tileW);
            if (ix0 >= ix1) continue;

            BackdropTileSlice sl{};
            sl.tx = tx;
            sl.ty = ty;
            sl.tileX1x = tileX;
            sl.tileY1x = tileY;
            sl.tileW1x = tileW;
            sl.tileH1x = tileH;
            sl.srcX = ix0 - tileX;
            sl.srcY = iy0 - tileY;
            sl.clipW = ix1 - ix0;
            sl.clipH = iy1 - iy0;
            sl.dstX = ix0 - camX;
            sl.dstY = iy0 - camY;
            outSlices.push_back(sl);
        }
    }
}

bool build_backdrop_tile_1x_ref(
    const uint16_t* fullPixels16,
    int fullW,
    int fullH,
    int tileX1x,
    int tileY1x,
    int tileW1x,
    int tileH1x,
    SurfacePixelFormat fmt,
    int32_t colorKey,
    std::vector<uint16_t>& outRgb16,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8) {
    outRgb16.clear();
    outOpaque.clear();
    outRgba8.clear();
    if (!fullPixels16 || fullW <= 0 || fullH <= 0 || tileW1x <= 0 || tileH1x <= 0) return false;
    if (tileX1x < 0 || tileY1x < 0 || tileX1x + tileW1x > fullW || tileY1x + tileH1x > fullH) return false;

    const bool isRgb565 = (fmt == SurfacePixelFormat::Rgb565);
    const size_t nPx = static_cast<size_t>(tileW1x) * static_cast<size_t>(tileH1x);
    outRgb16.assign(nPx, 0u);
    outOpaque.assign(nPx, 0u);
    outRgba8.assign(nPx * 4u, 0u);

    for (int y = 0; y < tileH1x; ++y) {
        const uint16_t* srcRow = fullPixels16 + static_cast<size_t>(tileY1x + y) * static_cast<size_t>(fullW) + tileX1x;
        const size_t dstRowOff = static_cast<size_t>(y) * static_cast<size_t>(tileW1x);
        for (int x = 0; x < tileW1x; ++x) {
            const uint16_t raw = srcRow[x];
            const uint16_t masked = isRgb565 ? raw : static_cast<uint16_t>(raw & 0x7FFFu);
            const size_t idx = dstRowOff + static_cast<size_t>(x);
            if (colorKey >= 0 && static_cast<int32_t>(masked) == colorKey) {
                continue;
            }
            outRgb16[idx] = masked;
            outOpaque[idx] = 1u;
            uint8_t r8 = 0, g8 = 0, b8 = 0;
            expand_px16_to_rgba(masked, isRgb565, r8, g8, b8);
            outRgba8[idx * 4u + 0u] = r8;
            outRgba8[idx * 4u + 1u] = g8;
            outRgba8[idx * 4u + 2u] = b8;
            outRgba8[idx * 4u + 3u] = 255u;
        }
    }
    return true;
}

bool parse_bucket_b_manifest_json(
    const std::string& jsonText,
    BucketBManifest& outManifest,
    std::string* outReason) {
    outManifest = BucketBManifest{};
    std::string body = jsonText;
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEFu &&
        static_cast<unsigned char>(body[1]) == 0xBBu &&
        static_cast<unsigned char>(body[2]) == 0xBFu) {
        body.erase(0, 3);
    }

    JsonCursor cur{body, 0};
    if (!cur.consume('{')) {
        if (outReason) *outReason = "Invalid bucket_b_manifest.json root object";
        return false;
    }

    if (!cur.consume('}')) {
        while (true) {
            std::string rootKey;
            if (!cur.parse_string(rootKey) || !cur.consume(':')) {
                if (outReason) *outReason = "Malformed root key in bucket_b_manifest.json";
                return false;
            }

            if (rootKey == "sf2_entries") {
                if (!cur.consume('[')) return false;
                if (!cur.consume(']')) {
                    while (true) {
                        if (!cur.consume('{')) return false;
                        BucketBSf2Entry e{};
                        std::string bucket;
                        bool upscale4x = false;
                        if (!cur.consume('}')) {
                            while (true) {
                                std::string fk;
                                if (!cur.parse_string(fk) || !cur.consume(':')) return false;
                                if (fk == "container") {
                                    if (!cur.parse_string(e.container)) return false;
                                } else if (fk == "entry_path") {
                                    if (!cur.parse_string(e.entryPath)) return false;
                                } else if (fk == "bucket") {
                                    if (!cur.parse_string(bucket)) return false;
                                } else if (fk == "upscale_4x") {
                                    if (!cur.parse_bool(upscale4x)) return false;
                                } else if (fk == "lang") {
                                    if (!cur.parse_string(e.lang)) return false;
                                } else if (fk == "hd_dir") {
                                    if (!cur.parse_string(e.hdDir)) return false;
                                } else if (fk == "fallback_hd_dir") {
                                    if (!cur.parse_string(e.fallbackHdDir)) return false;
                                } else if (fk == "span_size") {
                                    if (!cur.parse_uint32(e.fp.spanSize)) return false;
                                } else if (fk == "hdr_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, e.fp.hdrCrc32)) return false;
                                } else if (fk == "struct_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, e.fp.structCrc32)) return false;
                                } else if (fk == "tile_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, e.fp.tileCrc32)) return false;
                                } else if (fk == "frame_count") {
                                    if (!cur.parse_uint32(e.frameCount)) return false;
                                } else if (fk == "width") {
                                    if (!cur.parse_int(e.width)) return false;
                                } else if (fk == "height") {
                                    if (!cur.parse_int(e.height)) return false;
                                } else {
                                    if (!cur.skip_value()) return false;
                                }
                                if (cur.consume('}')) break;
                                if (!cur.consume(',')) return false;
                            }
                        }

                        // Strict defense-in-depth Bucket-C guard (fail-closed)
                        if (is_forbidden_bucket_c_asset(e.container, e.entryPath) ||
                            (bucket != "B" && bucket != "A") || !upscale4x) {
                            if (outReason) {
                                *outReason = "Rejected forbidden Bucket-C SF2 entry: " + e.container + ":" + e.entryPath;
                            }
                            return false;
                        }
                        if (e.fp.spanSize >= kSf2HeaderSize && !e.hdDir.empty() && e.frameCount > 0u) {
                            e.assetId = static_cast<uint32_t>(outManifest.sf2Entries.size());
                            outManifest.sf2Entries.push_back(e);
                            outManifest.sf2ByFp[e.fp] = e.assetId;
                        }
                        if (cur.consume(']')) break;
                        if (!cur.consume(',')) return false;
                    }
                }
            } else if (rootKey == "jpg_entries") {
                if (!cur.consume('[')) return false;
                if (!cur.consume(']')) {
                    while (true) {
                        if (!cur.consume('{')) return false;
                        BucketBJpgEntry j{};
                        std::string bucket;
                        bool upscale4x = false;
                        if (!cur.consume('}')) {
                            while (true) {
                                std::string fk;
                                if (!cur.parse_string(fk) || !cur.consume(':')) return false;
                                if (fk == "container") {
                                    if (!cur.parse_string(j.container)) return false;
                                } else if (fk == "entry_path") {
                                    if (!cur.parse_string(j.entryPath)) return false;
                                } else if (fk == "basename_lower") {
                                    if (!cur.parse_string(j.basenameLower)) return false;
                                } else if (fk == "bucket") {
                                    if (!cur.parse_string(bucket)) return false;
                                } else if (fk == "upscale_4x") {
                                    if (!cur.parse_bool(upscale4x)) return false;
                                } else if (fk == "hd_dir") {
                                    if (!cur.parse_string(j.hdDir)) return false;
                                } else if (fk == "jpg_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, j.jpgCrc32)) return false;
                                } else if (fk == "thumb_rgb") {
                                    std::string s;
                                    if (!cur.parse_string(s)) return false;
                                    j.hasThumbRgb = parse_hex_thumb_rgb(s, j.thumbRgb);
                                } else if (fk == "width") {
                                    if (!cur.parse_int(j.width)) return false;
                                } else if (fk == "height") {
                                    if (!cur.parse_int(j.height)) return false;
                                } else if (fk == "tile_w_1x") {
                                    if (!cur.parse_int(j.tileW1x)) return false;
                                } else if (fk == "tile_h_1x") {
                                    if (!cur.parse_int(j.tileH1x)) return false;
                                } else if (fk == "tile_cols") {
                                    if (!cur.parse_int(j.tileCols)) return false;
                                } else if (fk == "tile_rows") {
                                    if (!cur.parse_int(j.tileRows)) return false;
                                } else if (fk == "generated") {
                                    if (!cur.parse_bool(j.generated)) return false;
                                } else {
                                    if (!cur.skip_value()) return false;
                                }
                                if (cur.consume('}')) break;
                                if (!cur.consume(',')) return false;
                            }
                        }

                        if (is_forbidden_bucket_c_asset(j.container, j.entryPath) || bucket != "B" || !upscale4x) {
                            if (outReason) {
                                *outReason = "Rejected forbidden Bucket-C JPG entry: " + j.container + ":" + j.entryPath;
                            }
                            return false;
                        }
                        if (j.basenameLower.empty() && !j.entryPath.empty()) {
                            j.basenameLower = basename_lower(j.entryPath);
                        }
                        j.containerStemLower =
                            (j.container == "<loose>") ? std::string("loose") : stem_lower(j.container);
                        if (!j.basenameLower.empty() && j.width > 0 && j.height > 0 && !j.hdDir.empty()) {
                            j.assetId = static_cast<uint32_t>(outManifest.jpgEntries.size());
                            outManifest.jpgEntries.push_back(j);
                            outManifest.jpgByKey[JpgBackdropKey{j.basenameLower, j.width, j.height}].push_back(j.assetId);
                        }
                        if (cur.consume(']')) break;
                        if (!cur.consume(',')) return false;
                    }
                }
            } else {
                if (!cur.skip_value()) return false;
            }

            if (cur.consume('}')) break;
            if (!cur.consume(',')) return false;
        }
    }

    if (outManifest.sf2Entries.empty() && outManifest.jpgEntries.empty()) {
        if (outReason) *outReason = "No Bucket-B entries parsed from bucket_b_manifest.json";
        return false;
    }
    return true;
}

bool load_bucket_b_manifest_file(
    const std::string& manifestPath,
    BucketBManifest& outManifest,
    std::string* outReason) {
    std::ifstream ifs(manifestPath, std::ios::binary);
    if (!ifs) {
        if (outReason) *outReason = "Bucket-B manifest not found: " + manifestPath;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parse_bucket_b_manifest_json(oss.str(), outManifest, outReason);
}

bool load_png_rgba8_wic(const std::wstring& path, int& outW, int& outH, std::vector<uint8_t>& outRgba8) {
    outW = 0;
    outH = 0;
    outRgba8.clear();
    if (path.empty()) return false;

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didInit = SUCCEEDED(hrCo);

    bool ok = false;
    {
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
        Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
        Microsoft::WRL::ComPtr<IWICFormatConverter> converter;

        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) &&
            SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(
                frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            UINT w = 0, h = 0;
            if (SUCCEEDED(converter->GetSize(&w, &h)) &&
                w > 0u && h > 0u &&
                w <= static_cast<UINT>(kMaxHdTileDim4x) &&
                h <= static_cast<UINT>(kMaxHdTileDim4x)) {
                const UINT stride = w * 4u;
                outRgba8.resize(static_cast<size_t>(stride) * static_cast<size_t>(h));
                if (SUCCEEDED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(outRgba8.size()), outRgba8.data()))) {
                    outW = static_cast<int>(w);
                    outH = static_cast<int>(h);
                    ok = true;
                }
            }
        }
    }

    if (didInit) {
        CoUninitialize();
    }
    if (!ok) {
        outRgba8.clear();
    }
    return ok;
}

bool evaluate_quad_visibility_and_fade(
    HdQuadDraw& quad,
    const uint8_t* fb16Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    bool topDown) {
    if (!quad.pic || !fb16Bytes || fbW <= 0 || fbH <= 0 || fbStrideBytes < fbW * 2) return false;
    if (quad.srcX < 0 || quad.srcY < 0) return false;
    const auto& p = *quad.pic;
    if (p.width1x <= 0 || p.height1x <= 0) return false;
    const size_t expectedRefPx = static_cast<size_t>(p.width1x) * static_cast<size_t>(p.height1x);
    if (p.refOpaque.size() < expectedRefPx || p.refRgb16.size() < expectedRefPx) return false;

    const int effW = (quad.clipW > 0) ? std::min(quad.clipW, p.width1x - quad.srcX) : (p.width1x - quad.srcX);
    const int effH = (quad.clipH > 0) ? std::min(quad.clipH, p.height1x - quad.srcY) : (p.height1x - quad.srcY);
    if (effW <= 0 || effH <= 0) return false;

    const int x0 = std::max(0, quad.dstX);
    const int y0 = std::max(0, quad.dstY);
    const int x1 = std::min(fbW, quad.dstX + effW);
    const int y1 = std::min(fbH, quad.dstY + effH);
    if (x0 >= x1 || y0 >= y1) return false;

    const bool isRgb565 = (fmt == SurfacePixelFormat::Rgb565);
    const int spanW = x1 - x0;
    const int spanH = y1 - y0;
    const int stepX = std::max(1, spanW / 18);
    const int stepY = std::max(1, spanH / 14);

    struct SamplePair {
        uint8_t fbR, fbG, fbB;
        uint8_t refR, refG, refB;
        bool exact;
    };
    std::vector<SamplePair> samples;
    samples.reserve(256);

    int exactCount = 0;
    int brightSamples = 0;
    for (int ly = y0; ly < y1; ly += stepY) {
        const int srcRow = topDown ? ly : (fbH - 1 - ly);
        const uint8_t* fbRow = fb16Bytes + static_cast<size_t>(srcRow) * static_cast<size_t>(fbStrideBytes);
        const int sy = quad.srcY + (ly - quad.dstY);
        for (int lx = x0; lx < x1; lx += stepX) {
            const int localX = quad.srcX + (lx - quad.dstX);
            const int sx = quad.flipX ? (p.width1x - 1 - localX) : localX;
            if (sx < 0 || sx >= p.width1x) continue;
            const size_t ridx = static_cast<size_t>(sy) * static_cast<size_t>(p.width1x) + static_cast<size_t>(sx);
            if (!p.refOpaque[ridx]) continue;

            uint16_t fbPx = 0;
            std::memcpy(&fbPx, fbRow + static_cast<size_t>(lx) * 2u, 2u);
            uint16_t refPx = p.refRgb16[ridx];
            if (!isRgb565) {
                fbPx &= 0x7FFFu;
                refPx &= 0x7FFFu;
            }

            const bool isExact = (fbPx == refPx);
            if (isExact) ++exactCount;

            uint8_t fr = 0, fg = 0, fb = 0, rr = 0, rg = 0, rb = 0;
            if (isRgb565) {
                fr = static_cast<uint8_t>((fbPx >> 11) & 0x1Fu);
                fg = static_cast<uint8_t>((fbPx >> 6) & 0x1Fu); // normalize 6-bit G to 5-bit for uniform fade math
                fb = static_cast<uint8_t>(fbPx & 0x1Fu);
                rr = static_cast<uint8_t>((refPx >> 11) & 0x1Fu);
                rg = static_cast<uint8_t>((refPx >> 6) & 0x1Fu);
                rb = static_cast<uint8_t>(refPx & 0x1Fu);
            } else {
                fr = static_cast<uint8_t>((fbPx >> 10) & 0x1Fu);
                fg = static_cast<uint8_t>((fbPx >> 5) & 0x1Fu);
                fb = static_cast<uint8_t>(fbPx & 0x1Fu);
                rr = static_cast<uint8_t>((refPx >> 10) & 0x1Fu);
                rg = static_cast<uint8_t>((refPx >> 5) & 0x1Fu);
                rb = static_cast<uint8_t>(refPx & 0x1Fu);
            }

            if (std::max({rr, rg, rb}) >= 6u) {
                ++brightSamples;
                samples.push_back({fr, fg, fb, rr, rg, rb, isExact});
            }
        }
    }

    if (samples.empty()) {
        if (exactCount > 0) {
            quad.fadeScale = 1.0f;
            quad.exactOnly = true;
            return true;
        }
        return false;
    }

    int brightExact = 0;
    int nonZeroFb = 0;
    for (const auto& s : samples) {
        if (s.exact) ++brightExact;
        if (s.fbR > 0u || s.fbG > 0u || s.fbB > 0u) ++nonZeroFb;
    }
    if (brightExact * 100 >= brightSamples * 12) {
        quad.fadeScale = 1.0f;
        quad.exactOnly = true;
        return true;
    }

    // Pure-black or near-black framebuffer must never false-match a 1/32 ghost fade.
    if (nonZeroFb * 100 < brightSamples * 20) {
        return false;
    }

    // Check uniform fade factor w / 32 (RPG.exe screen fade/tint pass @ 0x00406DF0..0x00407071).
    int bestW = 0;
    int bestMatches = 0;
    int bestNonZeroMatches = 0;
    for (int w = 2; w <= 31; ++w) {
        int matches = 0;
        int nonZeroMatches = 0;
        for (const auto& s : samples) {
            const int er = (static_cast<int>(s.refR) * w + 16) / 32;
            const int eg = (static_cast<int>(s.refG) * w + 16) / 32;
            const int eb = (static_cast<int>(s.refB) * w + 16) / 32;
            if (std::abs(static_cast<int>(s.fbR) - er) <= 1 &&
                std::abs(static_cast<int>(s.fbG) - eg) <= 1 &&
                std::abs(static_cast<int>(s.fbB) - eb) <= 1) {
                ++matches;
                if (s.fbR > 0u || s.fbG > 0u || s.fbB > 0u) {
                    ++nonZeroMatches;
                }
            }
        }
        if (matches > bestMatches) {
            bestMatches = matches;
            bestNonZeroMatches = nonZeroMatches;
            bestW = w;
        }
    }

    if (bestW > 0 &&
        bestMatches * 100 >= brightSamples * 35 &&
        bestNonZeroMatches * 100 >= brightSamples * 25) {
        quad.fadeScale = static_cast<float>(bestW) / 32.0f;
        quad.exactOnly = false;
        return true;
    }
    return false;
}

const HdHookSite* ychjl_hd2d_hook_sites(size_t* outCount) {
    if (outCount) *outCount = std::size(kYchjlHd2dSites);
    return kYchjlHd2dSites;
}

bool verify_ychjl_hd2d_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(imageBase, imageSize, nt, outReason)) {
        return false;
    }
    for (const auto& site : kYchjlHd2dSites) {
        size_t off = 0;
        if (!map_rva_to_offset(nt, imageSize, site.rva, site.size, isDiskLayout, off)) {
            if (outReason) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "HD2D site '%s' RVA 0x%06X out of bounds", site.name, site.rva);
                *outReason = buf;
            }
            return false;
        }
        if (std::memcmp(imageBase + off, site.original, site.size) != 0) {
            if (outReason) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "HD2D site '%s' RVA 0x%06X prologue mismatch", site.name, site.rva);
                *outReason = buf;
            }
            return false;
        }
    }
    return true;
}

bool install_ychjl_hd2d_hooks(
    HMODULE mainExe,
    const std::string& gameRootDir,
    std::string* outReason) {
    if (g_hdHooksInstalled.load(std::memory_order_acquire)) return true;
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }

    const std::string manifestPath = join_windows_path(gameRootDir, "hd\\bucket_b_manifest.json");
    BucketBManifest loaded;
    if (!load_bucket_b_manifest_file(manifestPath, loaded, outReason)) {
        return false;
    }

    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(base, 0x1000u, nt, outReason)) {
        return false;
    }
    const size_t imageSize = nt->OptionalHeader.SizeOfImage;
    if (!verify_ychjl_hd2d_sites(base, imageSize, false, outReason)) {
        return false;
    }

    auto* stubPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stubPage) {
        if (outReason) *outReason = "VirtualAlloc failed for ychjl HD2D trampolines";
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(g_hdMutex);
        g_hdMainExe = mainExe;
        g_hdGameRoot = gameRootDir;
        g_manifest = std::move(loaded);
        g_sf2ToAsset.clear();
        g_mapBgToAsset.clear();
        g_picCache.clear();
        g_picCacheBytes = 0;
        g_pendingDraws.clear();
        g_lastCommittedQuads.clear();
        g_activeMapDatStem.clear();
        g_lastFbChecksum = 0;
    }

    void* detours[11] = {
        reinterpret_cast<void*>(&Hook_CMapBg_Dtor),
        reinterpret_cast<void*>(&Hook_CMapBg_Load),
        reinterpret_cast<void*>(&Hook_CMapBg_Draw),
        reinterpret_cast<void*>(&Hook_CSF2_1_Dtor),
        reinterpret_cast<void*>(&Hook_CSF2_1_Load),
        reinterpret_cast<void*>(&Hook_CSF2_1_Draw555),
        reinterpret_cast<void*>(&Hook_CSF2_1_Draw565),
        reinterpret_cast<void*>(&Hook_CSF2_2_Dtor),
        reinterpret_cast<void*>(&Hook_CSF2_2_InitFromBuf),
        reinterpret_cast<void*>(&Hook_CSF2_2_DrawNormal),
        reinterpret_cast<void*>(&Hook_CSF2_2_DrawMirror),
    };
    void** origPtrs[11] = {
        reinterpret_cast<void**>(&g_origCMapBgDtor),
        reinterpret_cast<void**>(&g_origCMapBgLoad),
        reinterpret_cast<void**>(&g_origCMapBgDraw),
        reinterpret_cast<void**>(&g_origCSF2_1_Dtor),
        reinterpret_cast<void**>(&g_origCSF2_1_Load),
        reinterpret_cast<void**>(&g_origCSF2_1_Draw555),
        reinterpret_cast<void**>(&g_origCSF2_1_Draw565),
        reinterpret_cast<void**>(&g_origCSF2_2_Dtor),
        reinterpret_cast<void**>(&g_origCSF2_2_InitFromBuf),
        reinterpret_cast<void**>(&g_origCSF2_2_DrawNormal),
        reinterpret_cast<void**>(&g_origCSF2_2_DrawMirror),
    };

    uint8_t* cursor = stubPage;
    for (size_t i = 0; i < std::size(kYchjlHd2dSites); ++i) {
        *origPtrs[i] = cursor;
        uint8_t* target = base + kYchjlHd2dSites[i].rva;
        cursor = build_trampoline_stub(cursor, target, kYchjlHd2dSites[i].size);
    }
    FlushInstructionCache(GetCurrentProcess(), stubPage, static_cast<size_t>(cursor - stubPage));
    DWORD stubOldProt = 0;
    VirtualProtect(stubPage, 4096u, PAGE_EXECUTE_READ, &stubOldProt);

    size_t applied = 0;
    for (size_t i = 0; i < std::size(kYchjlHd2dSites); ++i) {
        const auto& site = kYchjlHd2dSites[i];
        uint8_t* target = base + site.rva;
        DWORD oldProt = 0;
        if (!VirtualProtect(target, site.size, PAGE_EXECUTE_READWRITE, &oldProt)) {
            for (size_t r = 0; r < applied; ++r) {
                uint8_t* prev = base + kYchjlHd2dSites[r].rva;
                DWORD rbProt = 0;
                if (VirtualProtect(prev, kYchjlHd2dSites[r].size, PAGE_EXECUTE_READWRITE, &rbProt)) {
                    std::memcpy(prev, kYchjlHd2dSites[r].original, kYchjlHd2dSites[r].size);
                    DWORD dummy = 0;
                    VirtualProtect(prev, kYchjlHd2dSites[r].size, rbProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), prev, kYchjlHd2dSites[r].size);
                }
            }
            VirtualFree(stubPage, 0, MEM_RELEASE);
            if (outReason) *outReason = std::string("VirtualProtect failed on ") + site.name;
            return false;
        }

        uint8_t jmpBuf[8] = {0x90u, 0x90u, 0x90u, 0x90u, 0x90u, 0x90u, 0x90u, 0x90u};
        jmpBuf[0] = 0xE9u;
        const int32_t relDetour = static_cast<int32_t>(
            reinterpret_cast<uintptr_t>(detours[i]) - (reinterpret_cast<uintptr_t>(target) + 5u));
        std::memcpy(jmpBuf + 1, &relDetour, 4u);
        std::memcpy(target, jmpBuf, site.size);
        DWORD dummy = 0;
        VirtualProtect(target, site.size, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), target, site.size);
        ++applied;
    }

    g_hdHooksInstalled.store(true, std::memory_order_release);
    return true;
}

bool resolve_jpg_backdrop_asset(
    const BucketBManifest& manifest,
    const std::string& filename,
    const std::string& activeMapDatStem,
    const uint16_t* pixels,
    int width,
    int height,
    SurfacePixelFormat fmt,
    uint32_t& outAssetId) {
    outAssetId = 0;
    if (filename.empty() || width <= 0 || height <= 0) return false;
    const auto it = manifest.jpgByKey.find(JpgBackdropKey{basename_lower(filename), width, height});
    if (it == manifest.jpgByKey.end() || it->second.empty()) return false;

    const auto& cands = it->second;
    if (cands.size() == 1u) {
        outAssetId = cands[0];
        return true;
    }

    // 1. If all candidates have identical raw JPG CRC32 (duplicate copy across DATs), pick generated or first.
    const uint32_t firstCrc = manifest.jpgEntries[cands[0]].jpgCrc32;
    bool allSameCrc = (firstCrc != 0u);
    uint32_t generatedPick = cands[0];
    for (uint32_t cid : cands) {
        const auto& e = manifest.jpgEntries[cid];
        if (e.jpgCrc32 != firstCrc) allSameCrc = false;
        if (e.generated && !manifest.jpgEntries[generatedPick].generated) generatedPick = cid;
    }
    if (allSameCrc) {
        outAssetId = generatedPick;
        return true;
    }

    // 2. Disambiguate by parent directory in filename (if any) or active Map .DAT stem.
    auto match_by_stem = [&](const std::string& stem) -> bool {
        if (stem.empty()) return false;
        int hits = 0;
        uint32_t matched = 0;
        for (uint32_t cid : cands) {
            if (manifest.jpgEntries[cid].containerStemLower == stem) {
                matched = cid;
                ++hits;
            }
        }
        if (hits == 1) {
            outAssetId = matched;
            return true;
        }
        return false;
    };

    const std::string parentDir = parent_dir_name_lower(filename);
    if (match_by_stem(parentDir) || match_by_stem(activeMapDatStem)) {
        return true;
    }

    // 3. Fallback: match 4x4 block-mean RGB signature computed from decoded 16-bit pixels.
    uint8_t sig[48] = {};
    if (pixels && safe_compute_pixels_thumb_rgb(pixels, width, height, fmt == SurfacePixelFormat::Rgb565, sig)) {
        uint64_t bestDist = UINT64_MAX;
        uint64_t secondDist = UINT64_MAX;
        uint32_t bestCid = 0;
        bool anyThumb = false;
        for (uint32_t cid : cands) {
            const auto& e = manifest.jpgEntries[cid];
            if (!e.hasThumbRgb) continue;
            anyThumb = true;
            uint64_t dist = 0;
            for (size_t i = 0; i < 48u; ++i) {
                dist += static_cast<uint64_t>(std::abs(static_cast<int>(sig[i]) - static_cast<int>(e.thumbRgb[i])));
            }
            if (dist < bestDist) {
                secondDist = bestDist;
                bestDist = dist;
                bestCid = cid;
            } else if (dist < secondDist) {
                secondDist = dist;
            }
        }
        if (anyThumb && bestDist <= 48u * 12u && bestDist < secondDist) {
            outAssetId = bestCid;
            return true;
        }
    }

    return false;
}

void notify_ychjl_map_dat_opened(const char* path) {
    if (!path || !*path) return;
    std::string norm;
    safe_read_cstr(path, norm);
    if (norm.size() < 9u) return;
    norm = lower_ascii(norm);
    for (char& c : norm) {
        if (c == '\\') c = '/';
    }
    if (norm.compare(norm.size() - 4u, 4u, ".dat") != 0) return;
    if (norm.find("/map/") == std::string::npos) return;
    const std::string stem = stem_lower(norm);
    if (stem.empty()) return;
    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_activeMapDatStem = stem;
}

void consume_active_hd_quads(
    const uint8_t* fb16Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    std::vector<HdQuadDraw>& outQuads) {
    outQuads.clear();
    if (!g_hdHooksInstalled.load(std::memory_order_acquire) || !fb16Bytes || fbW <= 0 || fbH <= 0) return;

    // Fast sampled framebuffer checksum so redundant repaints retain active HD quads without flicker.
    uint32_t fbSum = 0x811C9DC5u;
    fbSum = (fbSum ^ static_cast<uint32_t>(fbW)) * 0x01000193u;
    fbSum = (fbSum ^ static_cast<uint32_t>(fbH)) * 0x01000193u;
    fbSum = (fbSum ^ static_cast<uint32_t>(fmt)) * 0x01000193u;
    const int rowStep = std::max(1, fbH / 24);
    const size_t rowBytes = static_cast<size_t>(fbW) * 2u;
    for (int y = 0; y < fbH; y += rowStep) {
        const uint8_t* row = fb16Bytes + static_cast<size_t>(y) * static_cast<size_t>(fbStrideBytes);
        for (size_t x = 0; x + 4u <= rowBytes; x += 16u) {
            uint32_t v = 0;
            std::memcpy(&v, row + x, 4u);
            fbSum = (fbSum ^ v) * 0x01000193u;
        }
    }

    std::lock_guard<std::mutex> lk(g_hdMutex);
    if (g_pendingDraws.empty()) {
        if (!g_lastCommittedQuads.empty()) {
            if (fbSum == g_lastFbChecksum) {
                outQuads = g_lastCommittedQuads;
            } else {
                // Framebuffer changed without a new Draw (e.g. cursor move, text overlay, or screen fade w/32):
                // re-evaluate each active quad against the new framebuffer instead of dropping HD back to 1x.
                std::vector<HdQuadDraw> surviving;
                surviving.reserve(g_lastCommittedQuads.size());
                for (HdQuadDraw q : g_lastCommittedQuads) {
                    if (evaluate_quad_visibility_and_fade(q, fb16Bytes, fbStrideBytes, fbW, fbH, fmt, true)) {
                        surviving.push_back(std::move(q));
                    }
                }
                outQuads = surviving;
                g_lastCommittedQuads = std::move(surviving);
                g_lastFbChecksum = fbSum;
            }
        } else {
            g_lastFbChecksum = fbSum;
        }
        return;
    }

    std::vector<PendingDrawItem> pending;
    pending.swap(g_pendingDraws);

    for (const auto& item : pending) {
        HdQuadDraw q{};
        if (item.kind == PendingDrawItem::Kind::Sf2) {
            auto pic = get_or_load_sf2_hd_frame_locked(
                item.assetId, item.frameIdx, item.sf2Buf, item.sf2Span, item.isRgb565Tiles);
            if (!pic) continue;
            q.pic = std::move(pic);
            q.dstX = item.dstX;
            q.dstY = item.dstY;
            q.flipX = item.flipX;
        } else {
            auto pic = get_or_load_backdrop_tile_locked(item, fmt);
            if (!pic) continue;
            q.pic = std::move(pic);
            q.dstX = item.slice.dstX;
            q.dstY = item.slice.dstY;
            q.srcX = item.slice.srcX;
            q.srcY = item.slice.srcY;
            q.clipW = item.slice.clipW;
            q.clipH = item.slice.clipH;
            q.flipX = false;
        }

        if (evaluate_quad_visibility_and_fade(q, fb16Bytes, fbStrideBytes, fbW, fbH, fmt, true)) {
            outQuads.push_back(std::move(q));
        }
    }

    if (!outQuads.empty()) {
        g_statQuadsEmitted.fetch_add(static_cast<uint64_t>(outQuads.size()), std::memory_order_relaxed);
    }
    g_lastCommittedQuads = outQuads;
    g_lastFbChecksum = fbSum;
}

void clear_active_hd_quads() {
    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_pendingDraws.clear();
    g_lastCommittedQuads.clear();
    g_lastFbChecksum = 0u;
}

Hd2dStats get_hd2d_stats() {
    Hd2dStats s{};
    s.sf2MatchedLoads = g_statSf2Matched.load(std::memory_order_relaxed);
    s.jpgMatchedLoads = g_statJpgMatched.load(std::memory_order_relaxed);
    s.quadsEmitted = g_statQuadsEmitted.load(std::memory_order_relaxed);
    return s;
}

} // namespace ychjl
