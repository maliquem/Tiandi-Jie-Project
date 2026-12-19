#include "fmv_subtitles.h"

#include "runtime_util.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>

namespace hsj {
namespace {

std::string basename_lower(const std::string& pathOrName) {
    const size_t slash = pathOrName.find_last_of("\\/");
    const std::string base = (slash == std::string::npos) ? pathOrName : pathOrName.substr(slash + 1);
    return lower_ascii(base);
}

} // namespace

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
        if (outError) *outError = "Expected root object in hsj_fmv_subtitles.json";
        return false;
    }

    bool foundMovies = false;
    if (!cur.consume('}')) {
        while (true) {
            std::string rootKey;
            if (!cur.parse_string(rootKey) || !cur.consume(':')) {
                if (outError) *outError = "Invalid root key in hsj_fmv_subtitles.json";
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
                                if (!cur.consume('{')) {
                                    if (outError) *outError = "Expected cue object";
                                    return false;
                                }
                                FmvSubtitleCue cue{};
                                if (!cur.consume('}')) {
                                    while (true) {
                                        std::string fk;
                                        if (!cur.parse_string(fk) || !cur.consume(':')) {
                                            if (outError) *outError = "Invalid cue key";
                                            return false;
                                        }
                                        if (fk == "start_frame") {
                                            if (!cur.parse_int(cue.startFrame)) {
                                                if (outError) *outError = "Invalid 'start_frame' integer in cue";
                                                return false;
                                            }
                                        } else if (fk == "end_frame") {
                                            if (!cur.parse_int(cue.endFrame)) {
                                                if (outError) *outError = "Invalid 'end_frame' integer in cue";
                                                return false;
                                            }
                                        } else if (fk == "en" || fk == "text") {
                                            if (!cur.parse_string(cue.text)) {
                                                if (outError) *outError = "Invalid 'en'/'text' string in cue";
                                                return false;
                                            }
                                        } else if (fk == "mask_bottom_bar") {
                                            if (!cur.parse_bool(cue.maskBottomBar)) {
                                                if (outError) *outError = "Invalid 'mask_bottom_bar' boolean in cue";
                                                return false;
                                            }
                                        } else {
                                            if (!cur.skip_value()) {
                                                if (outError) *outError = "Malformed value for cue field '" + fk + "'";
                                                return false;
                                            }
                                        }
                                        if (cur.consume('}')) break;
                                        if (!cur.consume(',')) {
                                            if (outError) *outError = "Expected ',' or '}' in cue object";
                                            return false;
                                        }
                                    }
                                }
                                if (cue.text.empty() || cue.startFrame <= 0 || cue.endFrame < cue.startFrame) {
                                    if (outError) *outError = "Malformed subtitle cue (empty text or invalid frame range) in '" + movName + "'";
                                    return false;
                                }
                                cues.push_back(std::move(cue));
                                if (cur.consume(']')) break;
                                if (!cur.consume(',')) {
                                    if (outError) *outError = "Expected ',' or ']' in movie cue array";
                                    return false;
                                }
                            }
                        }
                        outCatalog.movies[basename_lower(movName)] = std::move(cues);
                        if (cur.consume('}')) break;
                        if (!cur.consume(',')) {
                            if (outError) *outError = "Expected ',' or '}' in 'movies' object";
                            return false;
                        }
                    }
                }
            } else {
                if (!cur.skip_value()) {
                    if (outError) *outError = "Malformed top-level value for key '" + rootKey + "'";
                    return false;
                }
            }
            if (cur.consume('}')) break;
            if (!cur.consume(',')) {
                if (outError) *outError = "Expected ',' or '}' in root JSON object";
                return false;
            }
        }
    }

    if (!foundMovies) {
        if (outError) *outError = "Missing 'movies' object in hsj_fmv_subtitles.json";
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
    if (catalog.movies.empty() || moviePathOrName.empty() || frameNum <= 0) return false;

    const auto it = catalog.movies.find(basename_lower(moviePathOrName));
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

bool rasterize_subtitle_rgba8(
    const std::string& textUtf8,
    bool maskBottomBar,
    int width,
    int height,
    std::vector<uint8_t>& outRgba8) {
    if (textUtf8.empty() || width <= 0 || height <= 0) {
        outRgba8.clear();
        return false;
    }
    outRgba8.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0u);

    const std::wstring textW = utf8_to_wstring(textUtf8);
    HDC memDc = CreateCompatibleDC(nullptr);
    if (!memDc) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(memDc);
        return false;
    }

    HGDIOBJ oldBmp = SelectObject(memDc, bmp);
    std::memset(bits, 0, static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);

    const bool multiLine = (textW.find(L'\n') != std::wstring::npos) || (textW.size() > 52u);
    const int baseFontPx = multiLine ? 36 : 44;
    const int fontPx = std::clamp((baseFontPx * std::min(height, 240)) / 240, 14, 44);
    HFONT font = CreateFontW(
        -fontPx, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_ROMAN, L"Georgia");
    if (!font) {
        font = CreateFontW(
            -fontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }
    HGDIOBJ oldFont = font ? SelectObject(memDc, font) : nullptr;

    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(255, 255, 255));

    const int marginX = std::min(40, width / 6);
    const int marginY = std::min(8, height / 8);
    RECT calcRc{marginX, 0, std::max(marginX + 1, width - marginX), height};
    const int textH = DrawTextW(
        memDc, textW.c_str(), static_cast<int>(textW.size()),
        &calcRc, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
    const int topY = std::max(marginY * 2, (height - textH) / 2);
    RECT drawRc{marginX, topY, std::max(marginX + 1, width - marginX), std::min(height - marginY, topY + textH + marginY)};
    DrawTextW(
        memDc, textW.c_str(), static_cast<int>(textW.size()),
        &drawRc, DT_CENTER | DT_WORDBREAK);
    GdiFlush();

    const auto* src = static_cast<const uint8_t*>(bits);
    std::vector<uint8_t> cov(static_cast<size_t>(width) * static_cast<size_t>(height), 0u);
    int minX = width, minY = height, maxX = -1, maxY = -1;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
            const uint8_t c = src[idx * 4u + 1u];
            cov[idx] = c;
            if (c > 8u) {
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }

    if (oldFont) SelectObject(memDc, oldFont);
    if (font) DeleteObject(font);
    SelectObject(memDc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memDc);

    const bool hasGlyphPixels = (maxX >= minX && maxY >= minY);
    if (maskBottomBar || hasGlyphPixels) {
        const int bgX0 = maskBottomBar ? 0 : std::max(16, minX - 36);
        const int bgX1 = maskBottomBar ? width : std::min(width - 16, maxX + 36);
        const int bgY0 = maskBottomBar ? 0 : std::max(4, minY - 18);
        const int bgY1 = maskBottomBar ? height : std::min(height - 4, maxY + 18);
        const uint8_t bgAlpha = maskBottomBar ? 255u : 196u;

        for (int y = bgY0; y < bgY1; ++y) {
            for (int x = bgX0; x < bgX1; ++x) {
                const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                outRgba8[o + 0u] = 8u;
                outRgba8[o + 1u] = 9u;
                outRgba8[o + 2u] = 14u;
                outRgba8[o + 3u] = bgAlpha;
            }
        }
    }

    if (hasGlyphPixels) {
        const int ry0 = std::max(0, minY - 3);
        const int ry1 = std::min(height, maxY + 4);
        const int rx0 = std::max(0, minX - 3);
        const int rx1 = std::min(width, maxX + 4);
        for (int y = ry0; y < ry1; ++y) {
            for (int x = rx0; x < rx1; ++x) {
                uint8_t outline = 0u;
                for (int dy = -2; dy <= 2; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= height) continue;
                    for (int dx = -2; dx <= 2; ++dx) {
                        const int nx = x + dx;
                        if (nx < 0 || nx >= width) continue;
                        outline = std::max(outline, cov[static_cast<size_t>(ny) * static_cast<size_t>(width) + static_cast<size_t>(nx)]);
                    }
                }
                const uint8_t fg = cov[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
                if (outline == 0u && fg == 0u) continue;

                const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                const float fa = static_cast<float>(fg) / 255.0f;
                const float oa = static_cast<float>(outline) / 255.0f;
                const float ba = static_cast<float>(outRgba8[o + 3u]) / 255.0f;
                const float outA = std::min(1.0f, std::max({ba, oa * 0.95f, fa}));
                const float baseR = outRgba8[o + 0u] * (1.0f - oa * 0.9f) + 4.0f * (oa * 0.9f);
                const float baseG = outRgba8[o + 1u] * (1.0f - oa * 0.9f) + 4.0f * (oa * 0.9f);
                const float baseB = outRgba8[o + 2u] * (1.0f - oa * 0.9f) + 6.0f * (oa * 0.9f);
                outRgba8[o + 0u] = static_cast<uint8_t>(std::clamp(baseR * (1.0f - fa) + 252.0f * fa, 0.0f, 255.0f));
                outRgba8[o + 1u] = static_cast<uint8_t>(std::clamp(baseG * (1.0f - fa) + 247.0f * fa, 0.0f, 255.0f));
                outRgba8[o + 2u] = static_cast<uint8_t>(std::clamp(baseB * (1.0f - fa) + 234.0f * fa, 0.0f, 255.0f));
                outRgba8[o + 3u] = static_cast<uint8_t>(std::clamp(outA * 255.0f, 0.0f, 255.0f));
            }
        }
    }
    return true;
}

} // namespace hsj
