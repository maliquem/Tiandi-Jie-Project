#include "vwf_font.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace hsj {
namespace {

FontSpec spec_for_kind(HsjFontKind kind) {
    switch (kind) {
        case HsjFontKind::Font20: return {kind, 20, 20, 60, 10, 20, 22};
        case HsjFontKind::SFont20: return {kind, 20, 20, 60, 10, 20, 22};
        case HsjFontKind::Font24: return {kind, 24, 17, 51, 12, 24, 19};
    }
    return {HsjFontKind::Font20, 20, 20, 60, 10, 20, 22};
}

const char* font_rel_path(HsjFontKind kind) {
    switch (kind) {
        case HsjFontKind::Font20: return "Font/font20.fnt";
        case HsjFontKind::SFont20: return "Font/sfont20.fnt";
        case HsjFontKind::Font24: return "Font/Font24.fnt";
    }
    return "Font/font20.fnt";
}

const char* font_json_key(HsjFontKind kind) {
    switch (kind) {
        case HsjFontKind::Font20: return "font20";
        case HsjFontKind::SFont20: return "sfont20";
        case HsjFontKind::Font24: return "Font24";
    }
    return "font20";
}

std::string utf8_to_cp950(const std::string& utf8) {
    if (utf8.empty()) return {};
    const std::wstring ws = utf8_to_wstring(utf8);
    if (ws.empty()) return utf8;
    const int needed = WideCharToMultiByte(950, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return utf8;
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(950, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

bool read_width_map_object(JsonCursor& cur, std::array<uint8_t, 256>& dst) {
    if (!cur.consume('{')) return false;
    if (cur.consume('}')) return true;
    while (true) {
        std::string k;
        int w = 0;
        if (!cur.parse_string(k) || !cur.consume(':') || !cur.parse_int(w)) return false;
        if (k.size() == 1u) {
            dst[static_cast<unsigned char>(k[0])] = static_cast<uint8_t>(std::clamp(w, 1, 32));
        }
        if (cur.consume('}')) return true;
        if (!cur.consume(',')) return false;
    }
}

bool read_font_entry_widths(JsonCursor& cur, std::array<uint8_t, 256>& dst, bool& outFound) {
    outFound = false;
    if (!cur.consume('{')) return false;
    if (cur.consume('}')) return true;
    while (true) {
        std::string sfk;
        if (!cur.parse_string(sfk) || !cur.consume(':')) return false;
        if (sfk == "vwf_recommended_widths" || sfk == "glyph_widths") {
            if (!read_width_map_object(cur, dst)) return false;
            outFound = true;
        } else if (!cur.skip_value()) {
            return false;
        }
        if (cur.consume('}')) return true;
        if (!cur.consume(',')) return false;
    }
}

bool apply_preset_color_tag(
    char tag,
    uint8_t defaultR,
    uint8_t defaultG,
    uint8_t defaultB,
    TextTagSpan& cur) {
    if (tag == '0') {
        cur.r = defaultR;
        cur.g = defaultG;
        cur.b = defaultB;
        return true;
    }
    if (tag == 'b') {
        cur.r = 120;
        cur.g = 200;
        cur.b = 255;
        return true;
    }
    if (tag == 'r') {
        cur.r = 255;
        cur.g = 110;
        cur.b = 100;
        return true;
    }
    return false;
}

bool read_fonts_section_widths(
    JsonCursor& cur,
    const std::string& targetFontKey,
    std::array<uint8_t, 256>& dst,
    bool& outApplied) {
    outApplied = false;
    if (!cur.consume('{')) return false;
    if (cur.consume('}')) return true;
    while (true) {
        std::string fk;
        if (!cur.parse_string(fk) || !cur.consume(':')) return false;
        if (fk == targetFontKey) {
            if (!read_font_entry_widths(cur, dst, outApplied)) return false;
        } else if (!cur.skip_value()) {
            return false;
        }
        if (cur.consume('}')) return true;
        if (!cur.consume(',')) return false;
    }
}

} // namespace

int VwfFont::big5_pair_to_slot(uint8_t b0, uint8_t b1) {
    int col = -1;
    if (b1 >= 0x40u && b1 <= 0x7Eu) {
        col = static_cast<int>(b1 - 0x40u);
    } else if (b1 >= 0xA1u && b1 <= 0xFEu) {
        col = static_cast<int>(b1 - 0xA1u) + 63;
    } else {
        return -1;
    }
    if (b0 >= 0xA4u && b0 <= 0xC6u) {
        const int idx = 256 + static_cast<int>(b0 - 0xA4u) * 157 + col;
        return (idx < 5657) ? idx : -1;
    }
    if (b0 >= 0xC9u && b0 <= 0xF9u) {
        const int idx = 5657 + static_cast<int>(b0 - 0xC9u) * 157 + col;
        return (idx < 13350) ? idx : -1;
    }
    if (b0 >= 0xA1u && b0 <= 0xA3u) {
        const int idx = 13350 + static_cast<int>(b0 - 0xA1u) * 157 + col;
        return (idx < 13791) ? idx : -1;
    }
    return -1;
}

std::string VwfFont::decode_binary_line_stream(const uint8_t* data, size_t len, bool* outHasTerminator) {
    if (outHasTerminator) *outHasTerminator = false;
    if (!data || len == 0u) return {};

    std::string out;
    out.reserve(len);
    for (size_t pos = 0; pos < len;) {
        const uint8_t b = data[pos];
        if (b == 0x00u) {
            if (pos + 1u >= len) {
                ++pos;
                continue;
            }
            const uint8_t nxt = data[pos + 1u];
            if (nxt == 0x00u && pos + 6u <= len) {
                uint32_t op = 0;
                std::memcpy(&op, data + pos + 2u, 4u);
                if (op == 1u && pos + 12u <= len) {
                    char tag[32];
                    std::snprintf(
                        tag, sizeof(tag), "<COLOR:#%02X%02X%02X,#%02X%02X%02X>",
                        data[pos + 6u], data[pos + 7u], data[pos + 8u],
                        data[pos + 9u], data[pos + 10u], data[pos + 11u]);
                    out.append(tag);
                    pos += 12u;
                    continue;
                }
                if (op == 2u && pos + 8u <= len) {
                    uint16_t slot = 0;
                    std::memcpy(&slot, data + pos + 6u, 2u);
                    char tag[24];
                    std::snprintf(tag, sizeof(tag), "<VAR:%u>", static_cast<unsigned>(slot));
                    out.append(tag);
                    pos += 8u;
                    continue;
                }
            } else if (nxt == 0x01u) {
                out.push_back('\n');
                pos += 2u;
                continue;
            } else if (nxt == 0x02u && pos + 2u == len) {
                if (outHasTerminator) *outHasTerminator = true;
                pos += 2u;
                continue;
            }
            ++pos;
        } else if (b > 0x80u && pos + 1u < len && data[pos + 1u] != 0x00u) {
            char pair[3] = {static_cast<char>(b), static_cast<char>(data[pos + 1u]), '\0'};
            const std::wstring ws = big5_to_utf16(pair);
            if (!ws.empty()) {
                out.append(wide_to_utf8(ws));
            }
            pos += 2u;
        } else {
            if (b >= 0x20u && b < 0x7Fu) {
                out.push_back(static_cast<char>(b));
            }
            ++pos;
        }
    }
    return out;
}

void VwfFont::compute_default_vwf_widths() {
    const int spacePx = std::max(4, m_spec.asciiAdvancePx / 2);
    const int minW = std::max(4, m_spec.asciiAdvancePx / 2);
    const int maxW = m_spec.asciiAdvancePx + 2;
    m_vwfAsciiWidths.fill(static_cast<uint8_t>(m_spec.asciiAdvancePx));
    m_vwfAsciiWidths[0x20] = static_cast<uint8_t>(spacePx);

    for (int code = 0x21; code <= 0x7E; ++code) {
        if (static_cast<size_t>(code) >= m_glyphCount) break;
        const size_t base = static_cast<size_t>(code) * static_cast<size_t>(m_spec.glyphBytes);
        int maxX = -1;
        for (int r = 0; r < m_spec.glyphH; ++r) {
            const uint32_t rowBits =
                (static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 0u]) << 16) |
                (static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 1u]) << 8) |
                static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 2u]);
            for (int x = 0; x < m_spec.glyphW; ++x) {
                if ((rowBits & (0x800000u >> x)) != 0u) {
                    maxX = std::max(maxX, x);
                }
            }
        }
        const int w = (maxX >= 0) ? std::clamp(maxX + 2, minW, maxW) : spacePx;
        m_vwfAsciiWidths[static_cast<size_t>(code)] = static_cast<uint8_t>(w);
    }
}

bool VwfFont::apply_widths_json(const std::string& jsonText) {
    if (jsonText.empty()) return false;
    JsonCursor cur{jsonText, 0};
    if (!cur.consume('{')) return false;
    if (cur.consume('}')) return false;

    const std::string targetFontKey = font_json_key(m_spec.kind);
    bool appliedSpecific = false;
    std::array<uint8_t, 256> topWidths = m_vwfAsciiWidths;
    bool sawTopWidths = false;

    while (true) {
        std::string key;
        if (!cur.parse_string(key) || !cur.consume(':')) return false;
        if (key == "glyph_widths") {
            if (!read_width_map_object(cur, topWidths)) return false;
            sawTopWidths = true;
        } else if (key == "fonts") {
            bool hit = false;
            if (!read_fonts_section_widths(cur, targetFontKey, m_vwfAsciiWidths, hit)) return false;
            appliedSpecific = appliedSpecific || hit;
        } else if (!cur.skip_value()) {
            return false;
        }
        if (cur.consume('}')) break;
        if (!cur.consume(',')) return false;
    }

    if (!appliedSpecific && sawTopWidths && m_spec.kind == HsjFontKind::Font20) {
        m_vwfAsciiWidths = topWidths;
        return true;
    }
    return appliedSpecific;
}

bool VwfFont::load_from_memory(
    const std::vector<uint8_t>& fontBytes,
    HsjFontKind kind,
    const std::string& widthsJsonText) {
    m_spec = spec_for_kind(kind);
    if (fontBytes.empty() || (fontBytes.size() % static_cast<size_t>(m_spec.glyphBytes)) != 0u) {
        return false;
    }
    const size_t cnt = fontBytes.size() / static_cast<size_t>(m_spec.glyphBytes);
    if (cnt < 256u) return false;

    m_fontData = fontBytes;
    m_glyphCount = cnt;
    compute_default_vwf_widths();
    if (!widthsJsonText.empty()) {
        apply_widths_json(widthsJsonText);
    }
    return true;
}

bool VwfFont::load_from_vfs(const Vfs& vfs, HsjFontKind kind, const std::string& widthsJsonPath) {
    std::vector<uint8_t> raw;
    if (!vfs.read_file(font_rel_path(kind), raw)) {
        return false;
    }
    std::string jsonText;
    if (!widthsJsonPath.empty()) {
        std::ifstream ifs(utf8_to_wstring(widthsJsonPath).c_str(), std::ios::binary);
        if (ifs) {
            std::ostringstream oss;
            oss << ifs.rdbuf();
            jsonText = oss.str();
        }
    } else {
        std::vector<uint8_t> jbytes;
        if (vfs.read_root_file("en/font_widths.json", jbytes) || vfs.read_root_file("font_widths.json", jbytes)) {
            jsonText.assign(reinterpret_cast<const char*>(jbytes.data()), jbytes.size());
        }
    }
    return load_from_memory(raw, kind, jsonText);
}

int VwfFont::ascii_width_px(uint8_t ch, bool vwfEnabled) const {
    if (!vwfEnabled) return m_spec.asciiAdvancePx;
    return static_cast<int>(m_vwfAsciiWidths[ch]);
}

std::vector<TextTagSpan> VwfFont::parse_tagged_text(
    const std::string& input,
    uint8_t defaultR,
    uint8_t defaultG,
    uint8_t defaultB) {
    std::vector<TextTagSpan> spans;
    TextTagSpan cur{};
    cur.r = defaultR;
    cur.g = defaultG;
    cur.b = defaultB;

    auto flush_cur = [&]() {
        if (!cur.text.empty()) {
            spans.push_back(cur);
            cur.text.clear();
        }
    };

    const size_t n = input.size();
    for (size_t i = 0; i < n;) {
        const char c = input[i];
        if (c == '/' && i + 1 < n) {
            const char t = input[i + 1];
            if (t == 's' || t == 'n') {
                flush_cur();
                cur.slowSpeed = (t == 's');
                i += 2;
                continue;
            }
            if (t == 't' || t == 'q' || t == 'z') {
                flush_cur();
                TextTagSpan marker = cur;
                marker.isChoiceItem = (t == 't');
                marker.isChoiceEnd = (t == 'q');
                marker.isYesNo = (t == 'z');
                spans.push_back(std::move(marker));
                i += 2;
                continue;
            }
        }
        if (c == '=' && i + 1 < n) {
            const char t = input[i + 1];
            if (t == '0' || t == 'b' || t == 'r') {
                flush_cur();
                apply_preset_color_tag(t, defaultR, defaultG, defaultB, cur);
                i += 2;
                continue;
            }
        }
        if (c == '<') {
            if (i + 23 <= n && input.compare(i, 8, "<COLOR:#") == 0 &&
                input[i + 14] == ',' && input[i + 15] == '#' && input[i + 22] == '>') {
                uint8_t fgR = 0, fgG = 0, fgB = 0;
                if (parse_hex_byte_pair(&input[i + 16], fgR) &&
                    parse_hex_byte_pair(&input[i + 18], fgG) &&
                    parse_hex_byte_pair(&input[i + 20], fgB)) {
                    flush_cur();
                    cur.r = fgR;
                    cur.g = fgG;
                    cur.b = fgB;
                    i += 23;
                    continue;
                }
            }
            if (input.compare(i, 5, "<VAR:") == 0) {
                const size_t close = input.find('>', i + 5);
                if (close != std::string::npos && close - (i + 5) <= 6u) {
                    cur.text.append("0");
                    i = close + 1;
                    continue;
                }
            }
        }
        cur.text.push_back(c);
        ++i;
    }
    flush_cur();
    return spans;
}

int VwfFont::measure_text_px(const std::string& text, bool vwfEnabled, bool isUtf8) const {
    if (!is_loaded() || text.empty()) return 0;
    const auto spans = parse_tagged_text(text);
    int maxLineW = 0;
    int curW = 0;
    for (const auto& sp : spans) {
        const std::string raw = isUtf8 ? utf8_to_cp950(sp.text) : sp.text;
        for (size_t i = 0; i < raw.size();) {
            const uint8_t b0 = static_cast<uint8_t>(raw[i]);
            if (b0 == '\n') {
                maxLineW = std::max(maxLineW, curW);
                curW = 0;
                ++i;
                continue;
            }
            if (b0 == '\r') {
                ++i;
                continue;
            }
            if (b0 > 0x80u && i + 1u < raw.size() && big5_pair_to_slot(b0, static_cast<uint8_t>(raw[i + 1u])) >= 0) {
                curW += m_spec.cjkAdvancePx;
                i += 2u;
                continue;
            }
            curW += ascii_width_px(b0, vwfEnabled);
            ++i;
        }
    }
    return std::max(maxLineW, curW);
}

void VwfFont::blit_glyph(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    int x,
    int y,
    int slot,
    uint16_t fgColor,
    uint16_t shadowColor,
    bool dropShadow) const {
    (void)fmt;
    if (!fb16 || slot < 0 || static_cast<size_t>(slot) >= m_glyphCount) return;
    const size_t base = static_cast<size_t>(slot) * static_cast<size_t>(m_spec.glyphBytes);

    auto plot = [&](int px, int py, uint16_t col) {
        if (px < 0 || px >= fbW || py < 0 || py >= fbH) return;
        fb16[static_cast<size_t>(py) * static_cast<size_t>(fbW) + static_cast<size_t>(px)] = col;
    };

    if (dropShadow) {
        for (int r = 0; r < m_spec.glyphH; ++r) {
            const uint32_t rowBits =
                (static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 0u]) << 16) |
                (static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 1u]) << 8) |
                static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 2u]);
            for (int c = 0; c < m_spec.glyphW; ++c) {
                if ((rowBits & (0x800000u >> c)) != 0u) {
                    plot(x + c + 1, y + r + 1, shadowColor);
                }
            }
        }
    }

    for (int r = 0; r < m_spec.glyphH; ++r) {
        const uint32_t rowBits =
            (static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 0u]) << 16) |
            (static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 1u]) << 8) |
            static_cast<uint32_t>(m_fontData[base + static_cast<size_t>(r) * 3u + 2u]);
        for (int c = 0; c < m_spec.glyphW; ++c) {
            if ((rowBits & (0x800000u >> c)) != 0u) {
                plot(x + c, y + r, fgColor);
            }
        }
    }
}

void VwfFont::draw_text(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    int x,
    int y,
    const std::string& text,
    bool vwfEnabled,
    bool isUtf8,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    bool dropShadow) const {
    if (!is_loaded() || !fb16 || text.empty()) return;
    const auto spans = parse_tagged_text(text, r, g, b);
    const uint16_t shadowCol = pack_rgb16(8, 6, 6, fmt);

    int penX = x;
    int penY = y;
    for (const auto& sp : spans) {
        const uint16_t fgCol = pack_rgb16(sp.r, sp.g, sp.b, fmt);
        const std::string raw = isUtf8 ? utf8_to_cp950(sp.text) : sp.text;
        for (size_t i = 0; i < raw.size();) {
            const uint8_t b0 = static_cast<uint8_t>(raw[i]);
            if (b0 == '\n') {
                penX = x;
                penY += m_spec.lineStepPx;
                ++i;
                continue;
            }
            if (b0 == '\r') {
                ++i;
                continue;
            }
            if (b0 > 0x80u && i + 1u < raw.size()) {
                const int slot = big5_pair_to_slot(b0, static_cast<uint8_t>(raw[i + 1u]));
                if (slot >= 0) {
                    blit_glyph(fb16, fbW, fbH, fmt, penX, penY, slot, fgCol, shadowCol, dropShadow);
                    penX += m_spec.cjkAdvancePx;
                    i += 2u;
                    continue;
                }
            }
            blit_glyph(fb16, fbW, fbH, fmt, penX, penY, static_cast<int>(b0), fgCol, shadowCol, dropShadow);
            penX += ascii_width_px(b0, vwfEnabled);
            ++i;
        }
    }
}

} // namespace hsj
