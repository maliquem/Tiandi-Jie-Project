#include "dialogue_box.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace hsj {
namespace {

constexpr int kLinesPerPage = 4;
constexpr int kMaxDialogueTextWidthPx = 432;
constexpr int kHudWidth = 640;
constexpr size_t kBustCacheCapacity = 4u;

void draw_solid_rect_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, uint16_t col) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(fbW, x + w);
    const int y1 = std::min(fbH, y + h);
    for (int py = y0; py < y1; ++py) {
        uint16_t* row = fb + static_cast<size_t>(py) * static_cast<size_t>(fbW);
        for (int px = x0; px < x1; ++px) {
            row[px] = col;
        }
    }
}

void draw_blend_box_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, SurfacePixelFormat fmt) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(fbW, x + w);
    const int y1 = std::min(fbH, y + h);
    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);
    for (int py = y0; py < y1; ++py) {
        uint16_t* row = fb + static_cast<size_t>(py) * static_cast<size_t>(fbW);
        for (int px = x0; px < x1; ++px) {
            const uint16_t bg = row[px];
            if (is565) {
                const int r = (((bg >> 11) & 0x1F) + 6) / 4;
                const int g = (((bg >> 5) & 0x3F) + 8) / 4;
                const int b = ((bg & 0x1F) + 4) / 4;
                row[px] = static_cast<uint16_t>((r << 11) | (g << 5) | b);
            } else {
                const int r = (((bg >> 10) & 0x1F) + 6) / 4;
                const int g = (((bg >> 5) & 0x1F) + 4) / 4;
                const int b = ((bg & 0x1F) + 4) / 4;
                row[px] = static_cast<uint16_t>((r << 10) | (g << 5) | b);
            }
        }
    }
}

std::string substitute_var_tags(const std::string& input, const CampaignState& campaign) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size();) {
        if (input.compare(i, 5u, "<VAR:") == 0) {
            const size_t close = input.find('>', i + 5u);
            if (close != std::string::npos && close - (i + 5u) <= 6u) {
                uint32_t varId = 0;
                bool ok = true;
                for (size_t k = i + 5u; k < close; ++k) {
                    const char ch = input[k];
                    if (ch < '0' || ch > '9') {
                        ok = false;
                        break;
                    }
                    varId = varId * 10u + static_cast<uint32_t>(ch - '0');
                }
                if (ok) {
                    out.append(std::to_string(campaign.get_var(varId)));
                    i = close + 1u;
                    continue;
                }
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

size_t utf8_char_bytes(const std::string& s, size_t i) {
    if (i >= s.size()) return 0u;
    const uint8_t b = static_cast<uint8_t>(s[i]);
    if (b < 0x80u) return 1u;
    if ((b & 0xE0u) == 0xC0u && i + 1u < s.size()) return 2u;
    if ((b & 0xF0u) == 0xE0u && i + 2u < s.size()) return 3u;
    if ((b & 0xF8u) == 0xF0u && i + 3u < s.size()) return 4u;
    return 1u;
}

std::string prefix_utf8_chars(const std::string& s, size_t maxChars, size_t& consumedOut) {
    size_t pos = 0;
    size_t chars = 0;
    while (pos < s.size() && chars < maxChars) {
        pos += utf8_char_bytes(s, pos);
        ++chars;
    }
    consumedOut = chars;
    return s.substr(0u, pos);
}

size_t count_utf8_chars(const std::string& s) {
    size_t pos = 0;
    size_t chars = 0;
    while (pos < s.size()) {
        pos += utf8_char_bytes(s, pos);
        ++chars;
    }
    return chars;
}

} // namespace

bool MsgArchive::parse_bytes(const std::vector<uint8_t>& raw) {
    m_groups.clear();
    if (raw.size() < 8u) return false;

    uint32_t numGroups = 0, firstOff = 0;
    std::memcpy(&numGroups, raw.data() + 0u, 4u);
    std::memcpy(&firstOff, raw.data() + 4u, 4u);
    const uint64_t expectedFirst = 8ull + static_cast<uint64_t>(numGroups) * 16ull;
    if (numGroups == 0u || numGroups > 4096u || firstOff != expectedFirst || expectedFirst > raw.size()) {
        return false;
    }

    m_groups.resize(numGroups);
    for (uint32_t g = 0; g < numGroups; ++g) {
        const size_t dirOff = 8u + static_cast<size_t>(g) * 16u;
        uint32_t gOff = 0, lineCnt = 0, res = 0, gSize = 0;
        std::memcpy(&gOff, raw.data() + dirOff + 0u, 4u);
        std::memcpy(&lineCnt, raw.data() + dirOff + 4u, 4u);
        std::memcpy(&res, raw.data() + dirOff + 8u, 4u);
        std::memcpy(&gSize, raw.data() + dirOff + 12u, 4u);
        (void)res;
        if (!range_within(gOff, gSize, raw.size()) || gOff < firstOff ||
            gSize < 4u + static_cast<uint64_t>(lineCnt) * 4ull) {
            m_groups.clear();
            return false;
        }
        const uint32_t gEnd = gOff + gSize;
        const uint32_t tableEnd = gOff + 4u + lineCnt * 4u;
        std::memcpy(&m_groups[g].flags, raw.data() + gOff, 4u);
        m_groups[g].lines.resize(lineCnt);

        for (uint32_t l = 0; l < lineCnt; ++l) {
            uint32_t s = 0;
            std::memcpy(&s, raw.data() + gOff + 4u + static_cast<size_t>(l) * 4u, 4u);
            uint32_t e = gEnd;
            if (l + 1u < lineCnt) {
                std::memcpy(&e, raw.data() + gOff + 4u + static_cast<size_t>(l + 1u) * 4u, 4u);
            }
            if (s < tableEnd || e < s || e > gEnd) {
                m_groups.clear();
                return false;
            }
            m_groups[g].lines[l] = VwfFont::decode_binary_line_stream(raw.data() + s, static_cast<size_t>(e - s));
        }
    }
    return true;
}

bool MsgArchive::load_from_vfs(const Vfs& vfs, const std::string& mapStem) {
    const std::string stem = normalize_map_stem(mapStem);
    if (stem.empty()) return false;
    std::vector<uint8_t> raw;
    if (!vfs.read_file("Map/Dat/" + stem + ".msg", raw, "Map/Dat/Dat.dat")) {
        return false;
    }
    return parse_bytes(raw);
}

std::string MsgArchive::get_line(size_t groupIdx, size_t lineIdx) const {
    if (groupIdx < m_groups.size() && lineIdx < m_groups[groupIdx].lines.size()) {
        return m_groups[groupIdx].lines[lineIdx];
    }
    return {};
}

bool DialogueBox::reload_chrome(const Vfs& vfs, SurfacePixelFormat fmt) {
    // F-TALK, F-NAME, F-YESNO are Bucket-A/C UI chrome -> strictly 1x (hdManifest = nullptr).
    const bool okTalk = m_ftalk.load_from_vfs(vfs, "Sys.DAT::F-TALK.SF2", "Sys/Sys.DAT", fmt, nullptr);
    const bool okName = m_fname.load_from_vfs(vfs, "Sys.DAT::F-NAME.SF2", "Sys/Sys.DAT", fmt, nullptr);
    const bool okYn = m_fyesno.load_from_vfs(vfs, "Sys.DAT::F-YESNO.SF2", "Sys/Sys.DAT", fmt, nullptr);
    m_chromeLoaded = okTalk && okName && okYn;
    m_bustCache.clear();
    return okTalk;
}

bool DialogueBox::init(const Vfs& vfs, SurfacePixelFormat fmt) {
    clear();
    return reload_chrome(vfs, fmt);
}

void DialogueBox::clear() {
    m_active = false;
    m_completed = false;
    m_resultValue = 0;
    m_bust.reset();
    m_bustCache.clear();
    m_bustUseCounter = 0;
    m_hasBust = false;
    m_wrappedLines.clear();
    m_choices.clear();
    m_hasChoices = false;
    m_isYesNo = false;
    m_selectedChoice = 0;
    m_yesNoChoice = 0;
    m_pageIndex = 0;
    m_revealChars = 0;
}

bool DialogueBox::open(
    const Vfs& vfs,
    const BucketBManifest* hdManifest,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    const CampaignState& campaign,
    uint8_t speakerId,
    uint8_t exprId,
    uint8_t boxSide,
    const std::string& rawTaggedText,
    bool vwfEnabled,
    bool instantReveal) {
    m_active = true;
    m_completed = false;
    m_resultValue = 0;
    m_speakerId = speakerId;
    m_exprId = exprId;
    m_boxSide = boxSide;
    m_speakerName = campaign.speaker_name(speakerId);
    m_bust.reset();
    m_hasBust = false;
    m_bustFrameIdx = 0;
    m_wrappedLines.clear();
    m_choices.clear();
    m_hasChoices = false;
    m_isYesNo = false;
    m_selectedChoice = 0;
    m_yesNoChoice = 0;
    m_slowSpeed = false;
    m_pageIndex = 0;
    m_revealChars = 0;
    m_tickCounter = 0;

    // Resolve Bucket-B 4x Sys.DAT character portrait (`<speakerId>-2.SF2`, fallback `<speakerId>-1.SF2`) via small LRU cache.
    if (speakerId > 0u && speakerId < 100u) {
        for (auto& entry : m_bustCache) {
            if (entry.speakerId == speakerId && entry.sprite) {
                if (hdManifest == nullptr || entry.sprite->is_bucket_b_hd_eligible()) {
                    entry.stamp = ++m_bustUseCounter;
                    m_bust = entry.sprite;
                    break;
                }
            }
        }
        if (!m_bust) {
            auto sp = std::make_shared<Sf2Sprite>();
            char entryBuf[32];
            std::snprintf(entryBuf, sizeof(entryBuf), "Sys.DAT::%u-2.SF2", static_cast<unsigned>(speakerId));
            bool loadedBust = sp->load_from_vfs(vfs, entryBuf, "Sys/Sys.DAT", fmt, hdManifest);
            if (!loadedBust) {
                std::snprintf(entryBuf, sizeof(entryBuf), "Sys.DAT::%u-1.SF2", static_cast<unsigned>(speakerId));
                loadedBust = sp->load_from_vfs(vfs, entryBuf, "Sys/Sys.DAT", fmt, hdManifest);
            }
            if (loadedBust && sp->frame_count() > 0u) {
                if (m_bustCache.size() >= kBustCacheCapacity) {
                    auto oldest = std::min_element(
                        m_bustCache.begin(), m_bustCache.end(),
                        [](const CachedBust& a, const CachedBust& b) { return a.stamp < b.stamp; });
                    if (oldest != m_bustCache.end()) {
                        m_bustCache.erase(oldest);
                    }
                }
                m_bustCache.push_back(CachedBust{speakerId, sp, ++m_bustUseCounter});
                m_bust = std::move(sp);
            }
        }
        if (m_bust && m_bust->frame_count() > 0u) {
            m_hasBust = true;
            if (const Sf2AnimRecord* ar = m_bust->get_anim(exprId); ar && !ar->subframes.empty()) {
                m_bustFrameIdx = std::min<uint32_t>(ar->subframes[0].frameIdx, m_bust->frame_count() - 1u);
            } else {
                m_bustFrameIdx = std::min<uint32_t>(exprId, m_bust->frame_count() - 1u);
            }
        }
    }

    const std::string resolved = substitute_var_tags(rawTaggedText, campaign);
    build_wrapped_lines(resolved, font, vwfEnabled);
    if (instantReveal) {
        reveal_all();
    }
    return true;
}

void DialogueBox::build_wrapped_lines(const std::string& resolvedText, const VwfFont& font, bool vwfEnabled) {
    m_wrappedLines.clear();
    m_choices.clear();
    m_hasChoices = false;
    m_isYesNo = false;
    m_slowSpeed = false;

    // Split into logical newline-delimited lines to track 1-based line numbers for /t choices.
    std::vector<std::string> logicalLines;
    {
        size_t start = 0;
        while (start <= resolvedText.size()) {
            const size_t nl = resolvedText.find('\n', start);
            if (nl == std::string::npos) {
                logicalLines.push_back(resolvedText.substr(start));
                break;
            }
            logicalLines.push_back(resolvedText.substr(start, nl - start));
            start = nl + 1u;
        }
    }

    const int wrapWidthPx = m_hasBust ? kMaxDialogueTextWidthPx : 548;
    // Default dark-ink text on bright parchment F-TALK.SF2 (248, 224, 184).
    for (size_t li = 0; li < logicalLines.size(); ++li) {
        const auto spans = VwfFont::parse_tagged_text(logicalLines[li], 36, 22, 12);
        bool lineIsChoice = false;
        std::vector<WrappedColorRun> lineRuns;
        std::string plainLine;
        for (const auto& sp : spans) {
            uint8_t sr = sp.r, sg = sp.g, sb = sp.b;
            if (sr == 120 && sg == 200 && sb == 255) {
                sr = 22; sg = 68; sb = 164; // high-contrast royal blue for =b on parchment
            } else if (sr == 255 && sg == 110 && sb == 100) {
                sr = 168; sg = 28; sb = 20; // high-contrast crimson for =r on parchment
            }
            if (sp.slowSpeed) m_slowSpeed = true;
            if (sp.isYesNo) m_isYesNo = true;
            if (sp.isChoiceItem) lineIsChoice = true;
            if (!sp.text.empty()) {
                lineRuns.push_back(WrappedColorRun{sp.text, sr, sg, sb});
                plainLine.append(sp.text);
            }
        }

        int choiceIdx = -1;
        if (lineIsChoice) {
            m_hasChoices = true;
            choiceIdx = static_cast<int>(m_choices.size());
            m_choices.push_back(DialogueChoice{plainLine, static_cast<int>(li) + 1});
        }

        // Word-wrap lineRuns to fit wrapWidthPx while preserving color spans.
        WrappedDialogueLine curLine{};
        curLine.choiceIndex = choiceIdx;
        int curWidthPx = 0;

        auto flush_line = [&]() {
            m_wrappedLines.push_back(std::move(curLine));
            curLine = WrappedDialogueLine{};
            curLine.choiceIndex = choiceIdx;
            curWidthPx = 0;
        };

        auto append_run = [&](const std::string& txt, uint8_t r, uint8_t g, uint8_t b) {
            if (txt.empty()) return;
            if (!curLine.runs.empty() &&
                curLine.runs.back().r == r && curLine.runs.back().g == g && curLine.runs.back().b == b) {
                curLine.runs.back().text.append(txt);
            } else {
                curLine.runs.push_back(WrappedColorRun{txt, r, g, b});
            }
        };

        for (const auto& run : lineRuns) {
            size_t pos = 0;
            while (pos < run.text.size()) {
                // Consume a word or leading spaces as one token
                size_t tokEnd = pos;
                if (run.text[tokEnd] == ' ') {
                    while (tokEnd < run.text.size() && run.text[tokEnd] == ' ') ++tokEnd;
                } else {
                    while (tokEnd < run.text.size() && run.text[tokEnd] != ' ') ++tokEnd;
                }
                std::string tok = run.text.substr(pos, tokEnd - pos);
                pos = tokEnd;

                const int tokW = font.is_loaded()
                                     ? font.measure_text_px(tok, vwfEnabled, true)
                                     : static_cast<int>(tok.size()) * 9;
                if (curWidthPx > 0 && curWidthPx + tokW > wrapWidthPx) {
                    flush_line();
                    if (tok.find_first_not_of(' ') == std::string::npos) {
                        continue; // Drop leading wrap spaces
                    }
                }
                append_run(tok, run.r, run.g, run.b);
                curWidthPx += tokW;
            }
        }
        flush_line();
    }
}

size_t DialogueBox::current_page_char_count() const {
    const size_t startLine = m_pageIndex * static_cast<size_t>(kLinesPerPage);
    const size_t endLine = std::min(m_wrappedLines.size(), startLine + static_cast<size_t>(kLinesPerPage));
    size_t total = 0;
    for (size_t i = startLine; i < endLine; ++i) {
        for (const auto& r : m_wrappedLines[i].runs) {
            total += count_utf8_chars(r.text);
        }
    }
    return total;
}

void DialogueBox::reveal_all() {
    m_revealChars = current_page_char_count();
}

void DialogueBox::step_tick_25hz() {
    if (!m_active) return;
    ++m_tickCounter;
    const size_t pageChars = current_page_char_count();
    if (m_revealChars < pageChars) {
        if (!m_slowSpeed || (m_tickCounter & 1u) == 0u) {
            m_revealChars = std::min(pageChars, m_revealChars + (m_slowSpeed ? 1u : 2u));
        }
    }
}

bool DialogueBox::on_confirm() {
    if (!m_active) return false;
    const size_t pageChars = current_page_char_count();
    if (m_revealChars < pageChars) {
        m_revealChars = pageChars;
        return false;
    }

    const size_t nextStart = (m_pageIndex + 1u) * static_cast<size_t>(kLinesPerPage);
    if (nextStart < m_wrappedLines.size()) {
        ++m_pageIndex;
        m_revealChars = 0;
        return false;
    }

    if (m_isYesNo) {
        m_resultValue = (m_yesNoChoice == 0) ? 1 : 0;
    } else if (m_hasChoices && !m_choices.empty()) {
        const size_t ci = static_cast<size_t>(std::clamp(m_selectedChoice, 0, static_cast<int>(m_choices.size()) - 1));
        m_resultValue = m_choices[ci].lineNum1Based;
    } else {
        m_resultValue = 0;
    }
    m_active = false;
    m_completed = true;
    return true;
}

void DialogueBox::on_key_down(int vKey) {
    if (!m_active) return;
    const bool onLastPage = ((m_pageIndex + 1u) * static_cast<size_t>(kLinesPerPage)) >= m_wrappedLines.size();
    if (onLastPage && m_isYesNo) {
        if (vKey == VK_UP || vKey == VK_DOWN || vKey == VK_LEFT || vKey == VK_RIGHT) {
            m_yesNoChoice = 1 - m_yesNoChoice;
            return;
        }
    } else if (onLastPage && m_hasChoices && !m_choices.empty()) {
        const int cnt = static_cast<int>(m_choices.size());
        if (vKey == VK_UP) {
            m_selectedChoice = (m_selectedChoice + cnt - 1) % cnt;
            return;
        }
        if (vKey == VK_DOWN) {
            m_selectedChoice = (m_selectedChoice + 1) % cnt;
            return;
        }
    }
    if (vKey == VK_RETURN || vKey == VK_SPACE) {
        on_confirm();
    }
}

void DialogueBox::on_mouse_move(int engX, int engY, int fbW) {
    if (!m_active) return;
    const int hudX = std::max(0, (fbW - kHudWidth) / 2);
    const bool onLastPage = ((m_pageIndex + 1u) * static_cast<size_t>(kLinesPerPage)) >= m_wrappedLines.size();
    if (!onLastPage) return;

    if (m_isYesNo) {
        const int ynX = hudX + 525;
        const int ynY = 234;
        if (engX >= ynX && engX < ynX + 87 && engY >= ynY && engY < ynY + 103) {
            m_yesNoChoice = (engY < ynY + 51) ? 0 : 1;
        }
    } else if (m_hasChoices && !m_choices.empty()) {
        const size_t startLine = m_pageIndex * static_cast<size_t>(kLinesPerPage);
        const size_t endLine = std::min(m_wrappedLines.size(), startLine + static_cast<size_t>(kLinesPerPage));
        for (size_t i = startLine; i < endLine; ++i) {
            if (m_wrappedLines[i].choiceIndex >= 0) {
                const int ly = 374 + static_cast<int>(i - startLine) * 22;
                if (engX >= hudX + 24 && engX < hudX + 600 && engY >= ly && engY < ly + 22) {
                    m_selectedChoice = m_wrappedLines[i].choiceIndex;
                    break;
                }
            }
        }
    }
}

bool DialogueBox::on_mouse_click(int engX, int engY, int fbW, bool rightClick) {
    if (!m_active || rightClick) return false;
    on_mouse_move(engX, engY, fbW);
    return on_confirm();
}

void DialogueBox::render(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    bool vwfEnabled,
    bool hdEnabled,
    std::vector<HdQuadDraw>* outHdQuads) {
    if (!m_active || !fb16 || fbW <= 0 || fbH <= 0) return;

    const int hudX = std::max(0, (fbW - kHudWidth) / 2);
    m_lastHudX = hudX;

    // 1. Bucket-B 4x character bust (drawn BEFORE 1x F-TALK/F-NAME so dialogue chrome occludes cleanly).
    if (m_hasBust && m_bust) {
        if (const Sf2DecodedFrame* bf = m_bust->get_frame(m_bustFrameIdx)) {
            const bool rightSide = (m_boxSide != 0u);
            const int bustX = rightSide ? (hudX + kHudWidth - bf->pixelW - 4) : (hudX + 4);
            const int bustY = std::max(0, fbH - bf->pixelH);
            m_bust->blit_to_fb(
                m_bustFrameIdx, bustX, bustY, fb16, fbW, fbH, fmt, 32, hdEnabled, outHdQuads, rightSide);
        }
    }

    // 2. Dialogue frame F-TALK.SF2 (strictly 1x, centered in 856x480 widescreen).
    if (m_ftalk.frame_count() > 0u) {
        const uint32_t talkFrame = (m_boxSide != 0u && m_ftalk.frame_count() > 1u) ? 1u : 0u;
        m_ftalk.blit_to_fb(talkFrame, hudX + 4, 355, fb16, fbW, fbH, fmt, 32, false, nullptr);
    } else {
        draw_blend_box_16(fb16, fbW, fbH, hudX + 4, 355, 631, 122, fmt);
    }

    // 3. Nameplate F-NAME.SF2 (strictly 1x) + translated speaker name centered in bottom tab (y=447..476).
    const bool rightSide = (m_boxSide != 0u);
    if (!m_speakerName.empty()) {
        if (m_fname.frame_count() >= 4u) {
            if (rightSide) {
                m_fname.blit_to_fb(3u, hudX + 4, 342, fb16, fbW, fbH, fmt, 32, false, nullptr);
                m_fname.blit_to_fb(2u, hudX + 447, 347, fb16, fbW, fbH, fmt, 32, false, nullptr);
            } else {
                m_fname.blit_to_fb(0u, hudX + 4, 347, fb16, fbW, fbH, fmt, 32, false, nullptr);
                m_fname.blit_to_fb(1u, hudX + 521, 342, fb16, fbW, fbH, fmt, 32, false, nullptr);
            }
        }
        if (font.is_loaded()) {
            // F-NAME frame 0 (left) & frame 2 (right) parchment interior spans 100x23 px at y=444..466.
            const int tabX = rightSide ? (hudX + 499) : (hudX + 42);
            constexpr int kTabW = 100;
            const int textW = font.measure_text_px(m_speakerName, vwfEnabled, true);
            const int nx = tabX + std::max(0, (kTabW - textW) / 2);
            font.draw_text(fb16, fbW, fbH, fmt, nx, 445, m_speakerName, vwfEnabled, true, 32, 18, 10, false);
        }
    }

    // 4. VWF wrapped text & color tags inside F-TALK box (1x crisp dark ink over parchment).
    const size_t startLine = m_pageIndex * static_cast<size_t>(kLinesPerPage);
    const size_t endLine = std::min(m_wrappedLines.size(), startLine + static_cast<size_t>(kLinesPerPage));
    const int textLeftX = (!m_hasBust || rightSide) ? (hudX + 36) : (hudX + 186);
    const int textTopY = 374;
    const int lineStep = 22;
    const int boxWidthPx = m_hasBust ? kMaxDialogueTextWidthPx : 548;

    size_t charsRemaining = m_revealChars;
    const bool onLastPage = (endLine >= m_wrappedLines.size());

    for (size_t i = startLine; i < endLine && charsRemaining > 0u; ++i) {
        const auto& wl = m_wrappedLines[i];
        const int ly = textTopY + static_cast<int>(i - startLine) * lineStep;

        if (onLastPage && wl.choiceIndex >= 0 && wl.choiceIndex == m_selectedChoice) {
            draw_solid_rect_16(fb16, fbW, fbH, textLeftX - 8, ly - 1, boxWidthPx + 12, lineStep, pack_rgb16(188, 152, 92, fmt));
        }

        int penX = textLeftX;
        for (const auto& run : wl.runs) {
            if (charsRemaining == 0u) break;
            size_t taken = 0;
            const std::string slice = prefix_utf8_chars(run.text, charsRemaining, taken);
            charsRemaining -= taken;
            if (slice.empty()) continue;

            uint8_t r = run.r, g = run.g, b = run.b;
            if (onLastPage && wl.choiceIndex >= 0 && wl.choiceIndex == m_selectedChoice) {
                r = 24;
                g = 12;
                b = 4;
            }
            if (font.is_loaded()) {
                font.draw_text(fb16, fbW, fbH, fmt, penX, ly, slice, vwfEnabled, true, r, g, b, false);
                penX += font.measure_text_px(slice, vwfEnabled, true);
            }
        }
    }

    // 5. F-YESNO.SF2 (1x) for /z binary choice.
    if (onLastPage && m_isYesNo && m_fyesno.frame_count() >= 2u) {
        const uint32_t ynFrame = (m_yesNoChoice == 0) ? 1u : (m_fyesno.frame_count() > 2u ? 2u : 0u);
        m_fyesno.blit_to_fb(ynFrame, hudX + 525, 234, fb16, fbW, fbH, fmt, 32, false, nullptr);
    }
}

} // namespace hsj
