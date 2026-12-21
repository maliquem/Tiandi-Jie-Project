#pragma once

#include "config.h"

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ychjl {

constexpr uint32_t kSf2HeaderSize = 0x42BCu;
constexpr int kMaxD3D11TextureDim = 16384;
constexpr int kMaxHdTileDim4x = 4096;
constexpr int kDefaultBackdropTile1x = 512; // 512x512 @ 1x -> 2048x2048 @ 4x (well below 16384 px D3D11 limit)

// Canonical SF2\x05 fingerprint invariant to zlib compression (0x6F vs 0x00) and RGB555->RGB565 in-place conversion.
struct Sf2Fingerprint {
    uint32_t spanSize = 0;
    uint32_t hdrCrc32 = 0;
    uint32_t structCrc32 = 0;
    uint32_t tileCrc32 = 0;

    bool operator==(const Sf2Fingerprint& o) const {
        return spanSize == o.spanSize &&
               hdrCrc32 == o.hdrCrc32 &&
               structCrc32 == o.structCrc32 &&
               tileCrc32 == o.tileCrc32;
    }
};

struct Sf2FpHash {
    size_t operator()(const Sf2Fingerprint& fp) const noexcept {
        size_t h = static_cast<size_t>(fp.tileCrc32);
        h ^= static_cast<size_t>(fp.structCrc32) * 0x9E3779B9u + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(fp.hdrCrc32) * 0x85EBCA6Bu + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(fp.spanSize) * 0xC2B2AE35u + (h << 6) + (h >> 2);
        return h;
    }
};

struct JpgBackdropKey {
    std::string basenameLower;
    int width = 0;
    int height = 0;

    bool operator==(const JpgBackdropKey& o) const {
        return width == o.width && height == o.height && basenameLower == o.basenameLower;
    }
};

struct JpgBackdropKeyHash {
    size_t operator()(const JpgBackdropKey& k) const noexcept {
        size_t h = std::hash<std::string>{}(k.basenameLower);
        h ^= static_cast<size_t>(k.width) * 0x9E3779B9u + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.height) * 0x85EBCA6Bu + (h << 6) + (h >> 2);
        return h;
    }
};

struct BucketBSf2Entry {
    uint32_t assetId = 0;
    std::string container;
    std::string entryPath;
    std::string lang;
    std::string hdDir;
    std::string fallbackHdDir;
    Sf2Fingerprint fp{};
    uint32_t frameCount = 0;
    int width = 0;
    int height = 0;
};

struct BucketBJpgEntry {
    uint32_t assetId = 0;
    std::string container;
    std::string containerStemLower;
    std::string entryPath;
    std::string basenameLower;
    std::string hdDir;
    uint32_t jpgCrc32 = 0;
    std::array<uint8_t, 48> thumbRgb{};
    bool hasThumbRgb = false;
    int width = 0;
    int height = 0;
    int tileW1x = kDefaultBackdropTile1x;
    int tileH1x = kDefaultBackdropTile1x;
    int tileCols = 1;
    int tileRows = 1;
    bool generated = false;
};

struct BucketBManifest {
    std::vector<BucketBSf2Entry> sf2Entries;
    std::vector<BucketBJpgEntry> jpgEntries;
    std::unordered_map<Sf2Fingerprint, uint32_t, Sf2FpHash> sf2ByFp;
    std::unordered_map<JpgBackdropKey, std::vector<uint32_t>, JpgBackdropKeyHash> jpgByKey;
};

struct HdPictureData {
    uint64_t cacheKey = 0;
    int width1x = 0;
    int height1x = 0;
    int width4x = 0;
    int height4x = 0;
    std::vector<uint8_t> rgba4x;    // width4x * height4x * 4
    std::vector<uint8_t> refRgba1x; // width1x * height1x * 4 (expanded from active RGB565/RGB555 + 0/255 alpha)
    std::vector<uint16_t> refRgb16; // width1x * height1x (exact RGB565 or RGB555 matching framebuffer)
    std::vector<uint8_t> refOpaque; // width1x * height1x (0 or 1)
    SurfacePixelFormat pixelFormat = SurfacePixelFormat::Rgb565;
};

struct HdQuadDraw {
    std::shared_ptr<const HdPictureData> pic;
    int dstX = 0;
    int dstY = 0;
    int srcX = 0;
    int srcY = 0;
    int clipW = 0; // 0 => full pic->width1x - srcX
    int clipH = 0; // 0 => full pic->height1x - srcY
    float fadeScale = 1.0f;
    bool exactOnly = true;
    bool flipX = false;
    bool isBackdrop = false;
};

// One visible tile slice of a large painted map backdrop (guarantees every uploaded texture <= 4096 px << 16384 px).
struct BackdropTileSlice {
    int tx = 0;
    int ty = 0;
    int tileX1x = 0; // top-left X of this tile inside the full 1x backdrop
    int tileY1x = 0; // top-left Y of this tile inside the full 1x backdrop
    int tileW1x = 0; // clamped width of this tile (<= tileW1xCfg)
    int tileH1x = 0; // clamped height of this tile (<= tileH1xCfg)
    int srcX = 0;    // sub-rect X inside this tile
    int srcY = 0;    // sub-rect Y inside this tile
    int clipW = 0;   // visible width in logical screen px
    int clipH = 0;   // visible height in logical screen px
    int dstX = 0;    // destination X on logical screen (0..viewW-1)
    int dstY = 0;    // destination Y on logical screen (0..viewH-1)
};

struct HdHookSite {
    uint32_t rva;
    uint8_t size;
    uint8_t original[8];
    const char* name;
};

// Defense-in-depth Bucket-C guard: returns true iff container/entryPath belongs to any forbidden Bucket-C group
// (all 16 combat/FX/floor DATs including BakDir.DAT and FlrDir.DAT, loose fight/, or any Map/*.SF2 sprite).
bool is_forbidden_bucket_c_asset(const std::string& container, const std::string& entryPath);

// Computes canonical SF2\x05 fingerprint matching tools/ychjl/build_hd_pack.py bit-for-bit.
bool compute_sf2_fingerprint(
    const uint8_t* sf2Buf,
    size_t maxBytes,
    bool isRgb565Tiles,
    Sf2Fingerprint& outFp);

// Decodes one SF2\x05 frame from an uncompressed in-memory buffer into exact 1x RGB565/RGB555 + opaque + RGBA8.
bool decode_sf2_frame_1x(
    const uint8_t* sf2Buf,
    size_t maxBytes,
    uint32_t frameIdx,
    bool isRgb565Tiles,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outRgb16,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8);

// Plans visible 1x tile slices of an arbitrary-size backdrop (including 4480px -> 17920px@4x) for the active viewport.
// Every emitted slice satisfies tileW1x*4 <= kMaxHdTileDim4x and tileH1x*4 <= kMaxHdTileDim4x (<< 16384 D3D11 limit).
void plan_backdrop_visible_tiles(
    int imgW1x,
    int imgH1x,
    int tileW1xCfg,
    int tileH1xCfg,
    int camX,
    int camY,
    int viewW,
    int viewH,
    std::vector<BackdropTileSlice>& outSlices);

// Extracts an exact 1x RGB565/RGB555 + RGBA8 reference tile directly from CMapBg's decoded 16-bit buffer.
bool build_backdrop_tile_1x_ref(
    const uint16_t* fullPixels16,
    int fullW,
    int fullH,
    int tileX1x,
    int tileY1x,
    int tileW1x,
    int tileH1x,
    SurfacePixelFormat fmt,
    int32_t colorKey, // -1 => fully opaque; >=0 => matching 16-bit pixels are transparent
    std::vector<uint16_t>& outRgb16,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8);

// Parses `hd\bucket_b_manifest.json` while rejecting any Bucket-C asset via is_forbidden_bucket_c_asset.
bool parse_bucket_b_manifest_json(
    const std::string& jsonText,
    BucketBManifest& outManifest,
    std::string* outReason = nullptr);

bool load_bucket_b_manifest_file(
    const std::string& manifestPath,
    BucketBManifest& outManifest,
    std::string* outReason = nullptr);

// Decodes a PNG file into top-down RGBA8 via WIC, enforcing w,h <= kMaxHdTileDim4x (4096 <= 16384).
bool load_png_rgba8_wic(const std::wstring& path, int& outW, int& outH, std::vector<uint8_t>& outRgba8);

// Evaluates whether an HdQuadDraw is un-faded, uniformly faded (w/32), or occluded against the 16-bit framebuffer.
bool evaluate_quad_visibility_and_fade(
    HdQuadDraw& quad,
    const uint8_t* fb16Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    bool topDown = true);

// All 11 verified CMapBg / CSF2_1 / CSF2_2 inline detour hook sites in RPG.exe (CRC32 0x96F835A0).
const HdHookSite* ychjl_hd2d_hook_sites(size_t* outCount);

// Transactionally verifies all 11 prologues against raw on-disk PE or mapped HMODULE.
bool verify_ychjl_hd2d_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Loads `<gameRoot>\hd\bucket_b_manifest.json` and installs all 11 inline detours transactionally in RPG.exe.
bool install_ychjl_hd2d_hooks(
    HMODULE mainExe,
    const std::string& gameRootDir,
    std::string* outReason = nullptr);

// Consumes Bucket-B SF2 & CMapBg draws recorded since the previous frame and resolves fade/visibility.
void consume_active_hd_quads(
    const uint8_t* fb16Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    std::vector<HdQuadDraw>& outQuads,
    int cropX = 0);

// Resolves a CMapBg JPG load against manifest candidates (disambiguates colliding basename+dimensions via
// container stem / active Map .DAT / 4x4 decoded RGB signature).
bool resolve_jpg_backdrop_asset(
    const BucketBManifest& manifest,
    const std::string& filename,
    const std::string& activeMapDatStem,
    const uint16_t* pixels,
    int width,
    int height,
    SurfacePixelFormat fmt,
    uint32_t& outAssetId);

// Records the currently opened Map .DAT container stem (from Hook_CreateFileA) to disambiguate colliding map JPGs.
void notify_ychjl_map_dat_opened(const char* path);

// Clears any pending/cached HD quad state (e.g., when entering Bink FMV playback).
void clear_active_hd_quads();

// Diagnostic counters for QA / logging.
struct Hd2dStats {
    uint64_t sf2MatchedLoads = 0;
    uint64_t jpgMatchedLoads = 0;
    uint64_t quadsEmitted = 0;
};
Hd2dStats get_hd2d_stats();

} // namespace ychjl
