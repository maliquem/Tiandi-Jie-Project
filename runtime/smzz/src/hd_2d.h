#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace smzz {

struct SafFingerprint {
    uint32_t spanSize = 0;
    uint32_t hdrCrc32 = 0;
    uint32_t fullCrc32 = 0;

    bool operator==(const SafFingerprint& o) const {
        return spanSize == o.spanSize && hdrCrc32 == o.hdrCrc32 && fullCrc32 == o.fullCrc32;
    }
};

struct HdPictureData {
    uint64_t cacheKey = 0;
    int width1x = 0;
    int height1x = 0;
    int width4x = 0;
    int height4x = 0;
    std::vector<uint8_t> rgba4x;    // width4x * height4x * 4
    std::vector<uint8_t> refRgba1x; // width1x * height1x * 4 (exact RGB555 expanded + 0/255 alpha)
    std::vector<uint16_t> refRgb555;
    std::vector<uint8_t> refOpaque;
};

struct HdQuadDraw {
    std::shared_ptr<const HdPictureData> pic;
    int dstX = 0;
    int dstY = 0;
    int srcX = 0;
    int srcY = 0;
    int clipW = 0; // 0 => full pic->width1x
    int clipH = 0; // 0 => full pic->height1x
    float fadeScale = 1.0f;
    bool exactOnly = true;
};

struct HdHookSite {
    uint32_t rva;
    uint8_t size;
    uint8_t original[8];
    const char* name;
};

struct FmvSubtitleCue {
    int startFrame = 0;
    int endFrame = 0;
    std::string text;
    bool maskBottomBar = false;
};

struct FmvSubtitleCatalog {
    // Lowercase movie basename (e.g. "movie_00.mov") -> sorted cues
    std::unordered_map<std::string, std::vector<FmvSubtitleCue>> movies;
};

// Standard IEEE 802.3 CRC32 (matches Python zlib.crc32).
uint32_t crc32_bytes(const uint8_t* data, size_t len);

// Computes deterministic SAF\x05 fingerprint matching tools/smzz/upscale_bucket_b.py.
bool compute_saf_fingerprint(const uint8_t* safBuf, size_t maxBytes, SafFingerprint& outFp);

// Decodes one SAF\x05 picture directly from an in-memory SAF buffer into exact 1x RGB555 + opaque + RGBA8.
bool decode_saf_picture_1x(
    const uint8_t* safBuf,
    size_t maxBytes,
    uint32_t picIdx,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outRgb555,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8);

// Decodes a PNG file into top-down RGBA8 via Windows Imaging Component (WIC).
bool load_png_rgba8_wic(const std::wstring& path, int& outW, int& outH, std::vector<uint8_t>& outRgba8);

// Detects whether an HdQuadDraw is un-faded (fadeScale=1.0, exactOnly=true), uniformly faded (0<fade<1),
// or completely occluded (returns false) against the current 16-bit RGB555 framebuffer.
bool evaluate_quad_visibility_and_fade(
    HdQuadDraw& quad,
    const uint8_t* fbRgb555Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    bool topDown);

// Verified CSaf + blitter inline hook sites in Sm_win2.exe (.text).
const HdHookSite* smzz_win2_hd2d_sites(size_t* outCount);

// Transactionally verifies all 6 CSaf / blitter prologues against raw on-disk PE or mapped HMODULE.
bool verify_smzz_win2_hd2d_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Loads `<gameDir>\hd\bucket_b_manifest.json` and installs the 6 CSaf / blitter hooks in Sm_win2.exe.
bool install_smzz_win2_hd2d_hooks(
    HMODULE mainExe,
    const std::string& gameDir,
    std::string* outReason = nullptr);

// Consumes Bucket-B HD quads recorded since the previous StretchDIBits and resolves fade/visibility.
void consume_active_hd_quads(
    const uint8_t* fbRgb555Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    bool topDown,
    std::vector<HdQuadDraw>& outQuads,
    int cropX = 0);

// Clears any cached/pending HD quad queue (e.g. when entering Bink FMV playback).
void clear_active_hd_quads();

// Parses smzz_fmv_subtitles.json produced by tools/smzz/fmv_subtitles.py.
bool parse_fmv_subtitles_json(
    const std::string& jsonText,
    FmvSubtitleCatalog& outCatalog,
    std::string* outError = nullptr);

bool load_fmv_subtitles_from_file(
    const std::string& jsonPath,
    FmvSubtitleCatalog& outCatalog,
    std::string* outError = nullptr);

// Looks up the active English subtitle cue for a movie path (full CD path or basename) and 1-based Bink frameNum.
bool lookup_fmv_subtitle(
    const FmvSubtitleCatalog& catalog,
    const std::string& moviePathOrName,
    int frameNum,
    std::string& outText,
    bool& outMaskBottomBar);

} // namespace smzz
