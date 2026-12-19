#pragma once

#include "../config.h"
#include "vfs.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hsj {

enum class HsjFontKind : int {
    Font20 = 0,
    SFont20 = 1,
    Font24 = 2,
};

struct FontSpec {
    HsjFontKind kind = HsjFontKind::Font20;
    int glyphW = 20;
    int glyphH = 20;
    int glyphBytes = 60;
    int asciiAdvancePx = 10;
    int cjkAdvancePx = 20;
    int lineStepPx = 22;
};

struct TextTagSpan {
    std::string text;      // raw bytes (ASCII or CP950)
    uint8_t r = 240;
    uint8_t g = 232;
    uint8_t b = 208;
    bool slowSpeed = false;
    bool isChoiceItem = false;
    bool isChoiceEnd = false;
    bool isYesNo = false;
};

// Loads Han-Tang 1bpp MSB-first bitmap fonts (font20.fnt, sfont20.fnt, Font24.fnt; 13,791 glyphs),
// computes/loads VWF metrics (font_widths.json), parses inline tags (/s,/n,=0,=b,=r,/t,/q,/z,<COLOR>,<VAR>),
// and renders text onto 16-bit RGB555/RGB565 framebuffers.
class VwfFont {
public:
    bool load_from_vfs(const Vfs& vfs, HsjFontKind kind, const std::string& widthsJsonPath = "");
    bool load_from_memory(const std::vector<uint8_t>& fontBytes, HsjFontKind kind, const std::string& widthsJsonText = "");

    bool is_loaded() const { return !m_fontData.empty(); }
    const FontSpec& spec() const { return m_spec; }
    size_t glyph_count() const { return m_glyphCount; }

    int ascii_width_px(uint8_t ch, bool vwfEnabled = true) const;
    int measure_text_px(const std::string& textUtf8OrCp950, bool vwfEnabled = true, bool isUtf8 = true) const;

    // Maps an ASCII byte or 2-byte Big5 character to slot 0..13790 (-1 if out of range).
    static int big5_pair_to_slot(uint8_t b0, uint8_t b1);

    // Decodes a binary .MSG/.LIS/.LST line byte stream (0x00 0x01 newline, 0x00 0x02 terminator,
    // 0x00 0x00 <COLOR>/<VAR>, CP950/ASCII) into UTF-8 tagged text.
    static std::string decode_binary_line_stream(const uint8_t* data, size_t len, bool* outHasTerminator = nullptr);

    // Parses hsj inline tags (/s, /n, =0, =b, =r, /t, /q, /z, <COLOR:#RRGGBB,#RRGGBB>, <VAR:N>).
    static std::vector<TextTagSpan> parse_tagged_text(
        const std::string& input,
        uint8_t defaultR = 244,
        uint8_t defaultG = 234,
        uint8_t defaultB = 204);

    void draw_text(
        uint16_t* fb16,
        int fbW,
        int fbH,
        SurfacePixelFormat fmt,
        int x,
        int y,
        const std::string& text,
        bool vwfEnabled = true,
        bool isUtf8 = true,
        uint8_t r = 244,
        uint8_t g = 234,
        uint8_t b = 204,
        bool dropShadow = true) const;

private:
    void compute_default_vwf_widths();
    bool apply_widths_json(const std::string& jsonText);
    void blit_glyph(
        uint16_t* fb16,
        int fbW,
        int fbH,
        SurfacePixelFormat fmt,
        int x,
        int y,
        int slot,
        uint16_t fgColor,
        uint16_t shadowColor,
        bool dropShadow) const;

    FontSpec m_spec{};
    std::vector<uint8_t> m_fontData;
    size_t m_glyphCount = 0;
    std::array<uint8_t, 256> m_vwfAsciiWidths{};
};

} // namespace hsj
