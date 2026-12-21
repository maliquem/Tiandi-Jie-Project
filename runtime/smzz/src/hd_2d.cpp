#include "hd_2d.h"

#include "runtime_util.h"
#include "widescreen_patch.h"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

namespace smzz {
namespace {

constexpr uint32_t kSafHeaderSize = 116u;
constexpr uint32_t kSafTileW = 30u;
constexpr uint32_t kSafTileH = 24u;
constexpr uint32_t kGuardBandX = 30u;
constexpr uint32_t kGuardBandY = 24u;

const HdHookSite kSmzzWin2Hd2dSites[] = {
    {0x03C310u, 5u, {0x8Bu, 0x44u, 0x24u, 0x04u, 0x56u}, "CSaf::Init"},
    {0x03C2F0u, 6u, {0x8Bu, 0x01u, 0x85u, 0xC0u, 0x74u, 0x14u}, "CSaf::Dtor"},
    {0x03D0B0u, 6u, {0x83u, 0xECu, 0x1Cu, 0x53u, 0x8Bu, 0xD9u}, "CSaf::DrawPicture"},
    {0x03CB50u, 5u, {0x83u, 0xECu, 0x34u, 0x53u, 0x55u}, "CSaf::RenderFullToBuf"},
    {0x001BE6u, 6u, {0x55u, 0x8Bu, 0xECu, 0x83u, 0xECu, 0x08u}, "Blit_401BE6"},
    {0x001C7Bu, 6u, {0x55u, 0x8Bu, 0xECu, 0x83u, 0xECu, 0x0Cu}, "Blit_401C7B"},
};

struct SafFpHash {
    size_t operator()(const SafFingerprint& fp) const noexcept {
        size_t h = static_cast<size_t>(fp.fullCrc32);
        h ^= static_cast<size_t>(fp.hdrCrc32) * 0x9E3779B9u + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(fp.spanSize) * 0x85EBCA6Bu + (h << 6) + (h >> 2);
        return h;
    }
};

struct BucketBAssetEntry {
    uint32_t assetId = 0;
    std::string relPath;
    std::string hdDir;
    std::string fallbackHdDir;
    uint32_t pictureCount = 0;
};

struct ActiveSafBinding {
    uint32_t assetId = 0;
    const uint8_t* safBuf = nullptr;
    size_t safSpan = 0;
};

struct RenderedBufBinding {
    uint32_t assetId = 0;
    uint32_t picIdx = 0;
    int width = 0;
    int height = 0;
    const uint8_t* safBuf = nullptr;
    size_t safSpan = 0;
};

struct PendingQuadItem {
    uint32_t assetId = 0;
    uint32_t picIdx = 0;
    const uint8_t* safBuf = nullptr;
    size_t safSpan = 0;
    int dstX = 0;
    int dstY = 0;
    int srcX = 0;
    int srcY = 0;
    int clipW = 0;
    int clipH = 0;
};

// Runtime global registry for Bucket-B HD hooks (protected by g_hdMutex)
std::mutex g_hdMutex;
HMODULE g_hdMainExe = nullptr;
std::string g_hdGameDir;
std::unordered_map<SafFingerprint, BucketBAssetEntry, SafFpHash> g_fpToAsset;
std::vector<BucketBAssetEntry> g_assetsById;
std::unordered_map<void*, ActiveSafBinding> g_safToAsset;
std::unordered_map<const void*, RenderedBufBinding> g_bufToAsset;
std::unordered_map<uint64_t, std::shared_ptr<HdPictureData>> g_picCache;
std::vector<PendingQuadItem> g_pendingQuads;
std::vector<HdQuadDraw> g_lastCommittedQuads;
uint32_t g_lastFbChecksum = 0u;
bool g_hdHooksInstalled = false;

// Trampoline function pointers
using FnCSafInit = void(__thiscall*)(void*, const uint8_t*);
using FnCSafDtor = void(__thiscall*)(void*);
using FnCSafDrawPicture = uint8_t(__thiscall*)(void*, void*, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t);
using FnCSafRenderFull = uint8_t(__thiscall*)(void*, int32_t*, int32_t*, int32_t*, int32_t*, uint16_t**);
using FnBlit401BE6 = void(__cdecl*)(int, int, const uint16_t*, int, int, int, int, uint16_t*, int, int, int, int, int);
using FnBlit401C7B = void(__cdecl*)(int, int, const uint16_t*, int, int, int, int, uint16_t*, int, int, int, int, int, int, int);

FnCSafInit g_origCSafInit = nullptr;
FnCSafDtor g_origCSafDtor = nullptr;
FnCSafDrawPicture g_origCSafDrawPicture = nullptr;
FnCSafRenderFull g_origCSafRenderFull = nullptr;
FnBlit401BE6 g_origBlit401BE6 = nullptr;
FnBlit401C7B g_origBlit401C7B = nullptr;

inline uint8_t expand5_to_8(uint16_t c5) {
    return static_cast<uint8_t>((c5 << 3) | (c5 >> 2));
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

bool safe_read_main_canvas_ptrs(void*& outCanvasObj, void*& outMainPixels) {
    outCanvasObj = nullptr;
    outMainPixels = nullptr;
    if (!g_hdMainExe) return false;
    bool ok = run_seh([&] {
        const auto* base = reinterpret_cast<const uint8_t*>(g_hdMainExe);
        void* app = *reinterpret_cast<void* const*>(base + 0x0018F38Cu);
        if (!app) return;
        void* canvas = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(app) + 0x280u);
        if (!canvas) return;
        outCanvasObj = canvas;
        outMainPixels = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(canvas) + 0x28u);
    });
    if (!ok) {
        outCanvasObj = nullptr;
        outMainPixels = nullptr;
        return false;
    }
    return outCanvasObj != nullptr;
}

bool safe_decode_saf_picture_1x(
    const uint8_t* safBuf,
    size_t safSpan,
    uint32_t picIdx,
    HdPictureData* data) {
    bool decoded = false;
    const bool ok = run_seh([&] {
        decoded = decode_saf_picture_1x(
            safBuf, safSpan, picIdx,
            data->width1x, data->height1x,
            data->refRgb555, data->refOpaque, data->refRgba1x);
    });
    return ok && decoded;
}

bool safe_read_csaf_pic_idx(const void* self, int32_t& outPicIdx) {
    return run_seh([&] {
        outPicIdx = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(self) + 0x2Cu);
    });
}

bool safe_read_render_full_result(
    const void* self,
    const int32_t* outW,
    const int32_t* outH,
    uint16_t* const* outBuf,
    uint16_t*& bufPtr,
    int32_t& w,
    int32_t& h,
    int32_t& picIdx,
    uint16_t& layerCount) {
    return run_seh([&] {
        bufPtr = *outBuf;
        w = *outW;
        h = *outH;
        const auto* raw = static_cast<const uint8_t*>(self);
        picIdx = *reinterpret_cast<const int32_t*>(raw + 0x2Cu);
        const auto* framePtr = *reinterpret_cast<const uint8_t* const*>(raw + 0x18u);
        layerCount = framePtr ? *reinterpret_cast<const uint16_t*>(framePtr + 8u) : 0u;
    });
}

bool safe_compute_saf_fp(const uint8_t* safBuf, SafFingerprint& outFp) {
    if (!safBuf) return false;
    bool valid = false;
    const bool ok = run_seh([&] {
        valid = compute_saf_fingerprint(safBuf, 64u * 1024u * 1024u, outFp);
    });
    return ok && valid;
}

std::shared_ptr<const HdPictureData> get_or_load_hd_picture(
    uint32_t assetId,
    uint32_t picIdx,
    const uint8_t* safBuf,
    size_t safSpan) {
    const uint64_t key = (static_cast<uint64_t>(assetId) << 16) | static_cast<uint64_t>(picIdx & 0xFFFFu);
    {
        auto it = g_picCache.find(key);
        if (it != g_picCache.end()) {
            return it->second;
        }
    }
    if (assetId >= g_assetsById.size() || !safBuf || safSpan < kSafHeaderSize) {
        return nullptr;
    }
    const BucketBAssetEntry& asset = g_assetsById[assetId];
    if (picIdx >= asset.pictureCount) {
        return nullptr;
    }

    char pngName[32];
    std::snprintf(pngName, sizeof(pngName), "p%03u.png", picIdx);
    std::string pngPath = join_windows_path(join_windows_path(g_hdGameDir, asset.hdDir), pngName);
    int w4 = 0, h4 = 0;
    std::vector<uint8_t> rgba4;
    if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) {
        if (asset.fallbackHdDir.empty()) {
            g_picCache[key] = nullptr;
            return nullptr;
        }
        pngPath = join_windows_path(join_windows_path(g_hdGameDir, asset.fallbackHdDir), pngName);
        if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) {
            g_picCache[key] = nullptr;
            return nullptr;
        }
    }

    auto data = std::make_shared<HdPictureData>();
    data->cacheKey = key;
    data->width4x = w4;
    data->height4x = h4;
    data->rgba4x = std::move(rgba4);

    const bool decodedOk = safe_decode_saf_picture_1x(safBuf, safSpan, picIdx, data.get());
    if (!decodedOk || data->width1x * 4 != data->width4x || data->height1x * 4 != data->height4x) {
        // Do not poison g_picCache[key] with nullptr on transient in-memory SAF decode failure.
        return nullptr;
    }

    // Bound memory cache to 160 pictures (~160 MB worst case, typically ~30 MB)
    if (g_picCache.size() >= 160u) {
        g_picCache.clear();
    }
    g_picCache[key] = data;
    return data;
}

// ---------------------------------------------------------------------------
// Detour Hooks for CSaf & Blitters
// ---------------------------------------------------------------------------

void __fastcall Hook_CSaf_Init(void* self, void* /*edx*/, const uint8_t* safBuf) {
    if (g_origCSafInit) {
        g_origCSafInit(self, safBuf);
    }
    if (!self || !safBuf) return;
    SafFingerprint fp{};
    if (!safe_compute_saf_fp(safBuf, fp)) return;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_fpToAsset.find(fp);
    if (it != g_fpToAsset.end()) {
        g_safToAsset[self] = ActiveSafBinding{it->second.assetId, safBuf, fp.spanSize};
    } else {
        g_safToAsset.erase(self);
    }
}

void __fastcall Hook_CSaf_Dtor(void* self, void* /*edx*/) {
    if (self) {
        std::lock_guard<std::mutex> lk(g_hdMutex);
        auto it = g_safToAsset.find(self);
        if (it != g_safToAsset.end()) {
            const uint8_t* dyingBuf = it->second.safBuf;
            g_safToAsset.erase(it);
            std::erase_if(g_pendingQuads, [dyingBuf](const PendingQuadItem& q) {
                return q.safBuf == dyingBuf;
            });
            std::erase_if(g_bufToAsset, [dyingBuf](const auto& kv) {
                return kv.second.safBuf == dyingBuf;
            });
        }
    }
    if (g_origCSafDtor) {
        g_origCSafDtor(self);
    }
}

uint8_t __fastcall Hook_CSaf_DrawPicture(
    void* self,
    void* /*edx*/,
    void* canvas,
    int32_t x,
    int32_t y,
    int32_t blendMode,
    int32_t p1,
    int32_t p2,
    int32_t p3) {
    const uint8_t ret = g_origCSafDrawPicture
                            ? g_origCSafDrawPicture(self, canvas, x, y, blendMode, p1, p2, p3)
                            : 0u;
    if (!ret || !self || !canvas) return ret;

    // Only record opaque/keyed or uniform-blend draws onto the primary screen canvas.
    if (blendMode != 0 && blendMode != 1 && blendMode != 2) return ret;

    void* mainCanvas = nullptr;
    void* mainPixels = nullptr;
    if (!safe_read_main_canvas_ptrs(mainCanvas, mainPixels) || canvas != mainCanvas) {
        return ret;
    }

    int32_t picIdx = -1;
    if (!safe_read_csaf_pic_idx(self, picIdx) || picIdx < 0) return ret;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_safToAsset.find(self);
    if (it != g_safToAsset.end() && g_pendingQuads.size() < 32u) {
        PendingQuadItem item{};
        item.assetId = it->second.assetId;
        item.picIdx = static_cast<uint32_t>(picIdx);
        item.safBuf = it->second.safBuf;
        item.safSpan = it->second.safSpan;
        item.dstX = x;
        item.dstY = y;
        g_pendingQuads.push_back(item);
    }
    return ret;
}

uint8_t __fastcall Hook_CSaf_RenderFullToBuf(
    void* self,
    void* /*edx*/,
    int32_t* outMinX,
    int32_t* outMinY,
    int32_t* outW,
    int32_t* outH,
    uint16_t** outBuf) {
    const uint8_t ret = g_origCSafRenderFull
                            ? g_origCSafRenderFull(self, outMinX, outMinY, outW, outH, outBuf)
                            : 0u;
    if (!ret || !self || !outBuf || !outW || !outH) return ret;

    uint16_t* bufPtr = nullptr;
    int32_t w = 0, h = 0;
    int32_t picIdx = -1;
    uint16_t layerCount = 0;
    if (!safe_read_render_full_result(self, outW, outH, outBuf, bufPtr, w, h, picIdx, layerCount)) {
        return ret;
    }

    if (!bufPtr || w <= 0 || h <= 0 || picIdx < 0) return ret;

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_safToAsset.find(self);
    if (it != g_safToAsset.end() && layerCount == 1u) {
        if (g_bufToAsset.size() > 256u) {
            g_bufToAsset.clear();
        }
        g_bufToAsset[bufPtr] = RenderedBufBinding{
            it->second.assetId,
            static_cast<uint32_t>(picIdx),
            w,
            h,
            it->second.safBuf,
            it->second.safSpan,
        };
    } else {
        // Address may have been reused by a non-Bucket-B allocation; drop stale tag.
        g_bufToAsset.erase(bufPtr);
    }
    return ret;
}

void record_rendered_buf_blit_if_bucket_b(
    int srcW,
    int srcH,
    const uint16_t* srcBuf,
    int srcX,
    int srcY,
    int dstW,
    uint16_t* dstBuf,
    int dstX,
    int dstY,
    int dstRight,
    int dstBottom) {
    if (!srcBuf || !dstBuf || dstW < 320) return;

    void* mainCanvas = nullptr;
    void* mainPixels = nullptr;
    if (!safe_read_main_canvas_ptrs(mainCanvas, mainPixels) || dstBuf != mainPixels) {
        return;
    }

    std::lock_guard<std::mutex> lk(g_hdMutex);
    auto it = g_bufToAsset.find(srcBuf);
    if (it == g_bufToAsset.end()) return;
    if (it->second.width != srcW || it->second.height != srcH) {
        // Buffer address was freed and reused for a different image.
        g_bufToAsset.erase(it);
        return;
    }
    if (g_pendingQuads.size() >= 32u) return;

    const int clipW = std::max(0, dstRight - dstX + 1);
    const int clipH = std::max(0, dstBottom - dstY + 1);
    if (clipW <= 0 || clipH <= 0) return;

    PendingQuadItem item{};
    item.assetId = it->second.assetId;
    item.picIdx = it->second.picIdx;
    item.safBuf = it->second.safBuf;
    item.safSpan = it->second.safSpan;
    item.dstX = dstX - static_cast<int>(kGuardBandX);
    item.dstY = dstY - static_cast<int>(kGuardBandY);
    item.srcX = srcX;
    item.srcY = srcY;
    item.clipW = clipW;
    item.clipH = clipH;
    g_pendingQuads.push_back(item);
}

void __cdecl Hook_Blit_401BE6(
    int srcW, int srcH, const uint16_t* srcBuf, int srcX, int srcY,
    int dstW, int dstH, uint16_t* dstBuf, int dstX, int dstY,
    int dstRight, int dstBottom, int useColorKey) {
    if (g_origBlit401BE6) {
        g_origBlit401BE6(srcW, srcH, srcBuf, srcX, srcY, dstW, dstH, dstBuf, dstX, dstY, dstRight, dstBottom, useColorKey);
    }
    record_rendered_buf_blit_if_bucket_b(srcW, srcH, srcBuf, srcX, srcY, dstW, dstBuf, dstX, dstY, dstRight, dstBottom);
}

void __cdecl Hook_Blit_401C7B(
    int srcW, int srcH, const uint16_t* srcBuf, int srcX, int srcY,
    int dstW, int dstH, uint16_t* dstBuf, int dstX, int dstY,
    int dstRight, int dstBottom, int srcWeight, int dstWeight, int useColorKey) {
    if (g_origBlit401C7B) {
        g_origBlit401C7B(
            srcW, srcH, srcBuf, srcX, srcY, dstW, dstH, dstBuf,
            dstX, dstY, dstRight, dstBottom, srcWeight, dstWeight, useColorKey);
    }
    record_rendered_buf_blit_if_bucket_b(srcW, srcH, srcBuf, srcX, srcY, dstW, dstBuf, dstX, dstY, dstRight, dstBottom);
}

bool load_bucket_b_manifest_file(const std::string& gameDir, std::string* outReason) {
    const std::string manifestPath = join_windows_path(gameDir, "hd\\bucket_b_manifest.json");
    std::ifstream ifs(manifestPath, std::ios::binary);
    if (!ifs) {
        if (outReason) *outReason = "Bucket-B manifest not found: " + manifestPath;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    std::string body = oss.str();
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEFu &&
        static_cast<unsigned char>(body[1]) == 0xBBu &&
        static_cast<unsigned char>(body[2]) == 0xBFu) {
        body.erase(0, 3);
    }

    JsonCursor cur{body, 0};
    if (!cur.consume('{')) {
        if (outReason) *outReason = "Invalid bucket_b_manifest.json root";
        return false;
    }

    std::unordered_map<SafFingerprint, BucketBAssetEntry, SafFpHash> fpMap;
    std::vector<BucketBAssetEntry> assetVec;

    if (!cur.consume('}')) {
        while (true) {
            std::string key;
            if (!cur.parse_string(key) || !cur.consume(':')) return false;
            if (key == "entries") {
                if (!cur.consume('[')) return false;
                if (!cur.consume(']')) {
                    while (true) {
                        if (!cur.consume('{')) return false;
                        BucketBAssetEntry entry{};
                        SafFingerprint fp{};
                        if (!cur.consume('}')) {
                            while (true) {
                                std::string fk;
                                if (!cur.parse_string(fk) || !cur.consume(':')) return false;
                                if (fk == "rel_path") {
                                    if (!cur.parse_string(entry.relPath)) return false;
                                } else if (fk == "hd_dir") {
                                    if (!cur.parse_string(entry.hdDir)) return false;
                                } else if (fk == "fallback_hd_dir") {
                                    if (!cur.parse_string(entry.fallbackHdDir)) return false;
                                } else if (fk == "span_size") {
                                    if (!cur.parse_uint32(fp.spanSize)) return false;
                                } else if (fk == "picture_count") {
                                    if (!cur.parse_uint32(entry.pictureCount)) return false;
                                } else if (fk == "hdr_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, fp.hdrCrc32)) return false;
                                } else if (fk == "full_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, fp.fullCrc32)) return false;
                                } else {
                                    if (!cur.skip_value()) return false;
                                }
                                if (cur.consume('}')) break;
                                if (!cur.consume(',')) return false;
                            }
                        }
                        if (fp.spanSize >= kSafHeaderSize && !entry.hdDir.empty()) {
                            entry.assetId = static_cast<uint32_t>(assetVec.size());
                            assetVec.push_back(entry);
                            fpMap[fp] = entry;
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

    if (assetVec.empty()) {
        if (outReason) *outReason = "No entries parsed from bucket_b_manifest.json";
        return false;
    }

    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_hdGameDir = gameDir;
    g_fpToAsset = std::move(fpMap);
    g_assetsById = std::move(assetVec);
    g_picCache.clear();
    return true;
}

uint8_t* build_trampoline_stub(
    uint8_t* stubCursor,
    uint8_t* origFunc,
    uint8_t stolenLen,
    bool isCSafDtor) {
    uint8_t* p = stubCursor;
    if (isCSafDtor) {
        // Original @ 0x0043C2F0: 8B 01 (mov eax,[ecx]); 85 C0 (test eax,eax); 74 14 (je +0x14 -> 0x0043C30A)
        p[0] = 0x8Bu;
        p[1] = 0x01u;
        p[2] = 0x85u;
        p[3] = 0xC0u;
        p += 4;
        // Emit jz rel32 -> origFunc + 0x1A (0x0043C30A)
        p[0] = 0x0Fu;
        p[1] = 0x84u;
        const int32_t relJz = static_cast<int32_t>((origFunc + 0x1Au) - (p + 6));
        std::memcpy(p + 2, &relJz, 4u);
        p += 6;
        // Emit jmp rel32 -> origFunc + 6 (0x0043C2F6)
        p[0] = 0xE9u;
        const int32_t relJmp = static_cast<int32_t>((origFunc + 6u) - (p + 5));
        std::memcpy(p + 1, &relJmp, 4u);
        p += 5;
        return p;
    }

    std::memcpy(p, origFunc, stolenLen);
    p += stolenLen;
    p[0] = 0xE9u;
    const int32_t relBack = static_cast<int32_t>((origFunc + stolenLen) - (p + 5));
    std::memcpy(p + 1, &relBack, 4u);
    p += 5;
    return p;
}

} // namespace

uint32_t crc32_bytes(const uint8_t* data, size_t len) {
    static std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256u; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

bool compute_saf_fingerprint(const uint8_t* safBuf, size_t maxBytes, SafFingerprint& outFp) {
    if (!safBuf || maxBytes < kSafHeaderSize) return false;
    if (safBuf[0] != 'S' || safBuf[1] != 'A' || safBuf[2] != 'F' || safBuf[3] != 0x05u) {
        return false;
    }
    uint16_t hdrSz = 0;
    std::memcpy(&hdrSz, safBuf + 5, 2u);
    if (hdrSz < 0x34u || hdrSz > maxBytes) return false;

    uint32_t span = hdrSz;
    constexpr size_t chunkOffs[4] = {0x0Cu, 0x16u, 0x20u, 0x2Au};
    for (size_t offPos : chunkOffs) {
        uint16_t cnt = 0;
        uint32_t off = 0, sz = 0;
        std::memcpy(&cnt, safBuf + offPos, 2u);
        std::memcpy(&off, safBuf + offPos + 2u, 4u);
        std::memcpy(&sz, safBuf + offPos + 6u, 4u);
        if (cnt > 0u && sz > 0u) {
            const uint64_t end = static_cast<uint64_t>(off) + static_cast<uint64_t>(sz);
            if (end > maxBytes || end > 32ull * 1024ull * 1024ull) return false;
            if (static_cast<uint32_t>(end) > span) {
                span = static_cast<uint32_t>(end);
            }
        }
    }
    if (span < kSafHeaderSize || span > maxBytes) return false;
    outFp.spanSize = span;
    outFp.hdrCrc32 = crc32_bytes(safBuf, kSafHeaderSize);
    outFp.fullCrc32 = crc32_bytes(safBuf, span);
    return true;
}

bool decode_saf_picture_1x(
    const uint8_t* safBuf,
    size_t maxBytes,
    uint32_t picIdx,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outRgb555,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8) {
    if (!safBuf || maxBytes < kSafHeaderSize) return false;
    if (safBuf[0] != 'S' || safBuf[1] != 'A' || safBuf[2] != 'F' || safBuf[3] != 0x05u) return false;

    uint16_t tileW = 0, tileH = 0;
    std::memcpy(&tileW, safBuf + 7, 2u);
    std::memcpy(&tileH, safBuf + 9, 2u);
    if (tileW == 0u || tileH == 0u) return false;

    uint16_t picCnt = 0, tileCnt = 0;
    uint32_t picTblOff = 0, tileTblOff = 0;
    std::memcpy(&picCnt, safBuf + 0x16u, 2u);
    std::memcpy(&picTblOff, safBuf + 0x18u, 4u);
    std::memcpy(&tileCnt, safBuf + 0x20u, 2u);
    std::memcpy(&tileTblOff, safBuf + 0x22u, 4u);

    if (picIdx >= picCnt) return false;
    if (!range_within(picTblOff, static_cast<uint64_t>(picCnt) * 4ull, maxBytes)) return false;
    if (!range_within(tileTblOff, static_cast<uint64_t>(tileCnt) * 4ull, maxBytes)) return false;

    uint32_t picOff = 0;
    std::memcpy(&picOff, safBuf + picTblOff + picIdx * 4u, 4u);
    if (!range_within(picOff, 4ull, maxBytes)) return false;

    uint16_t cols = 0, rows = 0;
    std::memcpy(&cols, safBuf + picOff, 2u);
    std::memcpy(&rows, safBuf + picOff + 2u, 2u);
    const uint64_t nCells = static_cast<uint64_t>(cols) * static_cast<uint64_t>(rows);
    if (cols == 0u || rows == 0u || !range_within(static_cast<uint64_t>(picOff) + 4ull, nCells * 2ull, maxBytes)) return false;

    const uint64_t w64 = static_cast<uint64_t>(cols) * static_cast<uint64_t>(tileW);
    const uint64_t h64 = static_cast<uint64_t>(rows) * static_cast<uint64_t>(tileH);
    if (w64 == 0ull || h64 == 0ull || w64 > 8192ull || h64 > 8192ull) return false;

    outW = static_cast<int>(w64);
    outH = static_cast<int>(h64);
    const size_t totalPx = static_cast<size_t>(outW) * static_cast<size_t>(outH);
    outRgb555.assign(totalPx, 0u);
    outOpaque.assign(totalPx, 0u);
    outRgba8.assign(totalPx * 4u, 0u);

    for (uint16_t r = 0; r < rows; ++r) {
        for (uint16_t c = 0; c < cols; ++c) {
            int16_t tidx = -1;
            std::memcpy(&tidx, safBuf + picOff + 4u + (static_cast<size_t>(r) * cols + c) * 2u, 2u);
            if (tidx < 0 || static_cast<uint16_t>(tidx) >= tileCnt) return false;
            uint32_t tileOff = 0;
            std::memcpy(&tileOff, safBuf + tileTblOff + static_cast<uint32_t>(tidx) * 4u, 4u);
            size_t pos = tileOff;
            if (pos >= maxBytes) return false;

            for (uint16_t ty = 0; ty < tileH; ++ty) {
                const int dy = static_cast<int>(r) * static_cast<int>(tileH) + static_cast<int>(ty);
                uint16_t tx = 0;
                while (tx < tileW) {
                    if (pos >= maxBytes) return false;
                    const uint8_t ctrl = safBuf[pos++];
                    const uint16_t cnt = static_cast<uint16_t>((ctrl & 0x3Fu) + 1u);
                    if (tx + cnt > tileW) return false;

                    if ((ctrl & 0x40u) == 0u) {
                        if (!range_within(pos, static_cast<uint64_t>(cnt) * 2ull, maxBytes)) return false;
                        for (uint16_t k = 0; k < cnt; ++k) {
                            uint16_t px = 0;
                            std::memcpy(&px, safBuf + pos, 2u);
                            pos += 2u;
                            const int dx = static_cast<int>(c) * static_cast<int>(tileW) + static_cast<int>(tx + k);
                            const size_t idx = static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx);
                            outRgb555[idx] = static_cast<uint16_t>(px & 0x7FFFu);
                            outOpaque[idx] = 1u;
                            outRgba8[idx * 4u + 0u] = expand5_to_8((px >> 10) & 0x1Fu);
                            outRgba8[idx * 4u + 1u] = expand5_to_8((px >> 5) & 0x1Fu);
                            outRgba8[idx * 4u + 2u] = expand5_to_8(px & 0x1Fu);
                            outRgba8[idx * 4u + 3u] = 255u;
                        }
                    } else if ((ctrl & 0x80u) == 0u) {
                        // Transparent skip
                    } else {
                        if (!range_within(pos, 2ull, maxBytes)) return false;
                        uint16_t px = 0;
                        std::memcpy(&px, safBuf + pos, 2u);
                        pos += 2u;
                        const uint16_t px15 = static_cast<uint16_t>(px & 0x7FFFu);
                        const uint8_t r8 = expand5_to_8((px15 >> 10) & 0x1Fu);
                        const uint8_t g8 = expand5_to_8((px15 >> 5) & 0x1Fu);
                        const uint8_t b8 = expand5_to_8(px15 & 0x1Fu);
                        for (uint16_t k = 0; k < cnt; ++k) {
                            const int dx = static_cast<int>(c) * static_cast<int>(tileW) + static_cast<int>(tx + k);
                            const size_t idx = static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx);
                            outRgb555[idx] = px15;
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
            if (SUCCEEDED(converter->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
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
    const uint8_t* fbRgb555Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    bool topDown) {
    if (!quad.pic || !fbRgb555Bytes || fbW <= 0 || fbH <= 0 || fbStrideBytes < fbW * 2) return false;
    if (quad.srcX < 0 || quad.srcY < 0) return false;
    const auto& p = *quad.pic;
    if (p.width1x <= 0 || p.height1x <= 0) return false;
    const size_t expectedRefPx = static_cast<size_t>(p.width1x) * static_cast<size_t>(p.height1x);
    if (p.refOpaque.size() < expectedRefPx || p.refRgb555.size() < expectedRefPx) return false;
    const int effW = (quad.clipW > 0) ? std::min(quad.clipW, p.width1x - quad.srcX) : (p.width1x - quad.srcX);
    const int effH = (quad.clipH > 0) ? std::min(quad.clipH, p.height1x - quad.srcY) : (p.height1x - quad.srcY);
    if (effW <= 0 || effH <= 0) return false;

    const int x0 = std::max(0, quad.dstX);
    const int y0 = std::max(0, quad.dstY);
    const int x1 = std::min(fbW, quad.dstX + effW);
    const int y1 = std::min(fbH, quad.dstY + effH);
    if (x0 >= x1 || y0 >= y1) return false;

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
        const uint8_t* fbRow = fbRgb555Bytes + static_cast<size_t>(srcRow) * static_cast<size_t>(fbStrideBytes);
        const int sy = quad.srcY + (ly - quad.dstY);
        for (int lx = x0; lx < x1; lx += stepX) {
            const int sx = quad.srcX + (lx - quad.dstX);
            const size_t ridx = static_cast<size_t>(sy) * static_cast<size_t>(p.width1x) + static_cast<size_t>(sx);
            if (!p.refOpaque[ridx]) continue;

            uint16_t fbPx = 0;
            std::memcpy(&fbPx, fbRow + static_cast<size_t>(lx) * 2u, 2u);
            fbPx &= 0x7FFFu;
            const uint16_t refPx = p.refRgb555[ridx] & 0x7FFFu;

            const uint8_t rr = static_cast<uint8_t>((refPx >> 10) & 0x1Fu);
            const uint8_t rg = static_cast<uint8_t>((refPx >> 5) & 0x1Fu);
            const uint8_t rb = static_cast<uint8_t>(refPx & 0x1Fu);
            const bool isExact = (fbPx == refPx);
            if (isExact) ++exactCount;

            if (std::max({rr, rg, rb}) >= 6u) {
                ++brightSamples;
                samples.push_back({
                    static_cast<uint8_t>((fbPx >> 10) & 0x1Fu),
                    static_cast<uint8_t>((fbPx >> 5) & 0x1Fu),
                    static_cast<uint8_t>(fbPx & 0x1Fu),
                    rr, rg, rb, isExact,
                });
            }
        }
    }

    if (samples.empty()) {
        // Dark-only quad: allow exact matches only
        if (exactCount > 0) {
            quad.fadeScale = 1.0f;
            quad.exactOnly = true;
            return true;
        }
        return false;
    }

    int brightExact = 0;
    for (const auto& s : samples) {
        if (s.exact) ++brightExact;
    }
    if (brightExact * 100 >= brightSamples * 12) {
        quad.fadeScale = 1.0f;
        quad.exactOnly = true;
        return true;
    }

    // Check uniform fade factor w / 32 (matches Sm_win2.exe 0x00401183 / 0x00401C7B RGB555 LUT fade)
    int bestW = 0;
    int bestMatches = 0;
    for (int w = 1; w <= 31; ++w) {
        int matches = 0;
        for (const auto& s : samples) {
            const int er = (static_cast<int>(s.refR) * w + 16) / 32;
            const int eg = (static_cast<int>(s.refG) * w + 16) / 32;
            const int eb = (static_cast<int>(s.refB) * w + 16) / 32;
            if (std::abs(static_cast<int>(s.fbR) - er) <= 1 &&
                std::abs(static_cast<int>(s.fbG) - eg) <= 1 &&
                std::abs(static_cast<int>(s.fbB) - eb) <= 1) {
                ++matches;
            }
        }
        if (matches > bestMatches) {
            bestMatches = matches;
            bestW = w;
        }
    }

    if (bestW > 0 && bestMatches * 100 >= brightSamples * 35) {
        quad.fadeScale = static_cast<float>(bestW) / 32.0f;
        quad.exactOnly = false;
        return true;
    }

    return false;
}

const HdHookSite* smzz_win2_hd2d_sites(size_t* outCount) {
    if (outCount) *outCount = std::size(kSmzzWin2Hd2dSites);
    return kSmzzWin2Hd2dSites;
}

bool verify_smzz_win2_hd2d_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(imageBase, imageSize, nt, outReason)) {
        return false;
    }
    for (const auto& site : kSmzzWin2Hd2dSites) {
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

bool install_smzz_win2_hd2d_hooks(
    HMODULE mainExe,
    const std::string& gameDir,
    std::string* outReason) {
    if (g_hdHooksInstalled) return true;
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }
    if (!load_bucket_b_manifest_file(gameDir, outReason)) {
        return false;
    }

    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(base, sizeof(IMAGE_DOS_HEADER) + 0x1000u, nt, outReason)) {
        return false;
    }
    const size_t imageSize = nt->OptionalHeader.SizeOfImage;
    if (!verify_smzz_win2_hd2d_sites(base, imageSize, false, outReason)) {
        return false;
    }

    // Allocate immortal executable trampoline page (6 stubs * <=32 B = <=192 B)
    auto* stubPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stubPage) {
        if (outReason) *outReason = "VirtualAlloc failed for HD2D trampolines";
        return false;
    }

    void* detours[6] = {
        reinterpret_cast<void*>(&Hook_CSaf_Init),
        reinterpret_cast<void*>(&Hook_CSaf_Dtor),
        reinterpret_cast<void*>(&Hook_CSaf_DrawPicture),
        reinterpret_cast<void*>(&Hook_CSaf_RenderFullToBuf),
        reinterpret_cast<void*>(&Hook_Blit_401BE6),
        reinterpret_cast<void*>(&Hook_Blit_401C7B),
    };
    void** origPtrs[6] = {
        reinterpret_cast<void**>(&g_origCSafInit),
        reinterpret_cast<void**>(&g_origCSafDtor),
        reinterpret_cast<void**>(&g_origCSafDrawPicture),
        reinterpret_cast<void**>(&g_origCSafRenderFull),
        reinterpret_cast<void**>(&g_origBlit401BE6),
        reinterpret_cast<void**>(&g_origBlit401C7B),
    };

    g_hdMainExe = mainExe;

    // Build all 6 trampolines before patching any entry point
    uint8_t* cursor = stubPage;
    for (size_t i = 0; i < std::size(kSmzzWin2Hd2dSites); ++i) {
        *origPtrs[i] = cursor;
        uint8_t* target = base + kSmzzWin2Hd2dSites[i].rva;
        cursor = build_trampoline_stub(cursor, target, kSmzzWin2Hd2dSites[i].size, i == 1u);
    }
    FlushInstructionCache(GetCurrentProcess(), stubPage, static_cast<size_t>(cursor - stubPage));

    // Patch all 6 entries transactionally with rollback on VirtualProtect failure
    size_t applied = 0;
    for (size_t i = 0; i < std::size(kSmzzWin2Hd2dSites); ++i) {
        const auto& site = kSmzzWin2Hd2dSites[i];
        uint8_t* target = base + site.rva;
        DWORD oldProt = 0;
        if (!VirtualProtect(target, site.size, PAGE_EXECUTE_READWRITE, &oldProt)) {
            for (size_t r = 0; r < applied; ++r) {
                uint8_t* prev = base + kSmzzWin2Hd2dSites[r].rva;
                DWORD rbProt = 0;
                if (VirtualProtect(prev, kSmzzWin2Hd2dSites[r].size, PAGE_EXECUTE_READWRITE, &rbProt)) {
                    std::memcpy(prev, kSmzzWin2Hd2dSites[r].original, kSmzzWin2Hd2dSites[r].size);
                    DWORD dummy = 0;
                    VirtualProtect(prev, kSmzzWin2Hd2dSites[r].size, rbProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), prev, kSmzzWin2Hd2dSites[r].size);
                }
            }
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

    g_hdHooksInstalled = true;
    return true;
}

void consume_active_hd_quads(
    const uint8_t* fbRgb555Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    bool topDown,
    std::vector<HdQuadDraw>& outQuads,
    int cropX) {
    outQuads.clear();
    if (!g_hdHooksInstalled || !fbRgb555Bytes || fbW <= 0 || fbH <= 0) return;

    // Fast sampled framebuffer checksum so redundant WM_PAINT repaints retain active HD quads without flicker.
    uint32_t fbSum = 0x811C9DC5u ^ static_cast<uint32_t>(cropX);
    const int rowStep = std::max(1, fbH / 25);
    const size_t rowBytes = static_cast<size_t>(fbW) * 2u;
    for (int y = 0; y < fbH; y += rowStep) {
        const uint8_t* row = fbRgb555Bytes + static_cast<size_t>(y) * static_cast<size_t>(fbStrideBytes);
        for (size_t x = 0; x + 4u <= rowBytes; x += 16u) {
            uint32_t v = 0;
            std::memcpy(&v, row + x, 4u);
            fbSum = (fbSum ^ v) * 0x01000193u;
        }
    }

    auto emitCropped = [&](const std::vector<HdQuadDraw>& uncropped) {
        for (HdQuadDraw q : uncropped) {
            q.dstX -= cropX;
            if (!evaluate_quad_visibility_and_fade(q, fbRgb555Bytes, fbStrideBytes, fbW, fbH, topDown)) {
                continue;
            }
            outQuads.push_back(std::move(q));
        }
    };

    std::lock_guard<std::mutex> lk(g_hdMutex);
    if (g_pendingQuads.empty()) {
        if (fbSum == g_lastFbChecksum && !g_lastCommittedQuads.empty()) {
            emitCropped(g_lastCommittedQuads);
        } else {
            g_lastCommittedQuads.clear();
            g_lastFbChecksum = fbSum;
        }
        return;
    }

    std::vector<PendingQuadItem> pending;
    pending.swap(g_pendingQuads);

    std::vector<HdQuadDraw> rawCommitted;
    rawCommitted.reserve(pending.size());
    for (const auto& item : pending) {
        auto pic = get_or_load_hd_picture(item.assetId, item.picIdx, item.safBuf, item.safSpan);
        if (!pic) continue;
        HdQuadDraw q{};
        q.pic = std::move(pic);
        q.dstX = item.dstX;
        q.dstY = item.dstY;
        q.srcX = item.srcX;
        q.srcY = item.srcY;
        q.clipW = item.clipW;
        q.clipH = item.clipH;
        rawCommitted.push_back(std::move(q));
    }

    g_lastCommittedQuads = std::move(rawCommitted);
    g_lastFbChecksum = fbSum;
    emitCropped(g_lastCommittedQuads);
}

void clear_active_hd_quads() {
    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_pendingQuads.clear();
    g_lastCommittedQuads.clear();
    g_lastFbChecksum = 0u;
}

// ---------------------------------------------------------------------------
// FMV Subtitles JSON Loader & Frame Lookup
// ---------------------------------------------------------------------------

bool parse_fmv_subtitles_json(
    const std::string& jsonText,
    FmvSubtitleCatalog& outCatalog,
    std::string* outError) {
    outCatalog.movies.clear();
    std::string body = jsonText;
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEFu &&
        static_cast<unsigned char>(body[1]) == 0xBBu &&
        static_cast<unsigned char>(body[2]) == 0xBFu) {
        body.erase(0, 3);
    }

    JsonCursor cur{body, 0};
    if (!cur.consume('{')) {
        if (outError) *outError = "Expected root object in smzz_fmv_subtitles.json";
        return false;
    }

    bool foundMovies = false;
    if (!cur.consume('}')) {
        while (true) {
            std::string rootKey;
            if (!cur.parse_string(rootKey) || !cur.consume(':')) {
                if (outError) *outError = "Invalid root key in smzz_fmv_subtitles.json";
                return false;
            }
            if (rootKey == "movies") {
                foundMovies = true;
                if (!cur.consume('{')) {
                    if (outError) *outError = "'movies' must be a JSON object";
                    return false;
                }
                if (!cur.consume('}')) {
                    while (true) {
                        std::string movName;
                        if (!cur.parse_string(movName) || !cur.consume(':') || !cur.consume('[')) {
                            if (outError) *outError = "Expected movie array in 'movies'";
                            return false;
                        }
                        std::vector<FmvSubtitleCue> cues;
                        if (!cur.consume(']')) {
                            while (true) {
                                if (!cur.consume('{')) return false;
                                FmvSubtitleCue cue{};
                                if (!cur.consume('}')) {
                                    while (true) {
                                        std::string fk;
                                        if (!cur.parse_string(fk) || !cur.consume(':')) return false;
                                        if (fk == "start_frame") {
                                            if (!cur.parse_int(cue.startFrame)) return false;
                                        } else if (fk == "end_frame") {
                                            if (!cur.parse_int(cue.endFrame)) return false;
                                        } else if (fk == "en" || fk == "text") {
                                            if (!cur.parse_string(cue.text)) return false;
                                        } else if (fk == "mask_bottom_bar") {
                                            if (!cur.parse_bool(cue.maskBottomBar)) return false;
                                        } else {
                                            if (!cur.skip_value()) return false;
                                        }
                                        if (cur.consume('}')) break;
                                        if (!cur.consume(',')) return false;
                                    }
                                }
                                if (!cue.text.empty() && cue.endFrame >= cue.startFrame) {
                                    cues.push_back(std::move(cue));
                                }
                                if (cur.consume(']')) break;
                                if (!cur.consume(',')) return false;
                            }
                        }
                        outCatalog.movies[lower_ascii(movName)] = std::move(cues);
                        if (cur.consume('}')) break;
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

    if (!foundMovies) {
        if (outError) *outError = "Missing 'movies' object in smzz_fmv_subtitles.json";
        return false;
    }
    return true;
}

bool load_fmv_subtitles_from_file(
    const std::string& jsonPath,
    FmvSubtitleCatalog& outCatalog,
    std::string* outError) {
    std::ifstream ifs(jsonPath, std::ios::binary);
    if (!ifs) {
        if (outError) *outError = "FMV subtitles file not found: " + jsonPath;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parse_fmv_subtitles_json(oss.str(), outCatalog, outError);
}

bool lookup_fmv_subtitle(
    const FmvSubtitleCatalog& catalog,
    const std::string& moviePathOrName,
    int frameNum,
    std::string& outText,
    bool& outMaskBottomBar) {
    outText.clear();
    outMaskBottomBar = false;
    if (moviePathOrName.empty() || frameNum <= 0) return false;

    std::string base = moviePathOrName;
    const size_t slash = base.find_last_of("\\/");
    if (slash != std::string::npos) {
        base = base.substr(slash + 1u);
    }
    base = lower_ascii(base);

    auto it = catalog.movies.find(base);
    if (it == catalog.movies.end()) return false;
    for (const auto& cue : it->second) {
        if (frameNum >= cue.startFrame && frameNum <= cue.endFrame) {
            outText = cue.text;
            outMaskBottomBar = cue.maskBottomBar;
            return true;
        }
    }
    return false;
}

} // namespace smzz
