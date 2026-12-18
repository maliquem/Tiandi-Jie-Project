#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ychjl {

struct FmvSubtitleCue {
    int startFrame = 0;
    int endFrame = 0;
    std::string text;
    bool maskBottomBar = false;
};

struct FmvSubtitleCatalog {
    std::unordered_map<std::string, std::vector<FmvSubtitleCue>> movies;

    bool empty() const { return movies.empty(); }
};

// Parses ychjl_fmv_subtitles.json (same strict schema as smzz_fmv_subtitles.json).
bool parse_fmv_subtitles_json(
    const std::string& jsonText,
    FmvSubtitleCatalog& outCatalog,
    std::string* outError = nullptr);

// Loads ychjl_fmv_subtitles.json from disk.
bool load_fmv_subtitles_from_file(
    const std::string& jsonPath,
    FmvSubtitleCatalog& outCatalog,
    std::string* outError = nullptr);

// Looks up the active English subtitle cue for a movie path (full CD path or basename like "1.Dat")
// and 1-based Bink FrameNum. Returns true if an active cue matches.
bool lookup_fmv_subtitle(
    const FmvSubtitleCatalog& catalog,
    const std::string& moviePathOrName,
    int frameNum,
    std::string& outText,
    bool& outMaskBottomBar);

// Rasterizes high-resolution antialiased English FMV subtitles using Win32 GDI into RGBA8 (top-down).
bool rasterize_subtitle_rgba8(
    const std::string& textUtf8,
    bool maskBottomBar,
    int width,
    int height,
    std::vector<uint8_t>& outRgba8);

} // namespace ychjl
