#include "overlay_menu.h"

#include "runtime_util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ychjl {
namespace {

struct WindowPreset {
    int w;
    int h;
};

constexpr WindowPreset kWindowPresets[] = {
    {1280, 720},
    {1600, 900},
    {1920, 1080},
    {2560, 1440},
    {3840, 2160},
};

constexpr int kRefreshPresets[] = {60, 75, 120, 144, 165, 240};

bool pt_in_rect(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

void set_rect(RECT& r, int x, int y, int w, int h) {
    r.left = x;
    r.top = y;
    r.right = x + std::max(0, w);
    r.bottom = y + std::max(0, h);
}

template <typename T, size_t N, typename EqFn, typename LtFn>
int step_preset_index(const T (&arr)[N], int dir, EqFn matches, LtFn lessThanCur) {
    constexpr int n = static_cast<int>(N);
    for (int i = 0; i < n; ++i) {
        if (matches(arr[i])) {
            return (i + n + (dir >= 0 ? 1 : -1)) % n;
        }
    }
    if (dir >= 0) {
        for (int i = 0; i < n; ++i) {
            if (!lessThanCur(arr[i]) && !matches(arr[i])) return i;
        }
        return 0;
    }
    for (int i = n - 1; i >= 0; --i) {
        if (lessThanCur(arr[i])) return i;
    }
    return n - 1;
}

void copy_menu_fields(const RuntimeConfig& src, RuntimeConfig& dst) {
    dst.borderlessWindow = src.borderlessWindow || src.fullscreen;
    dst.fullscreen = dst.borderlessWindow;
    dst.startBorderless = src.startBorderless;
    dst.borderlessFitMonitor = src.borderlessFitMonitor;
    dst.windowWidth = src.windowWidth;
    dst.windowHeight = src.windowHeight;
    dst.vsync = src.vsync;
    dst.targetPresentHz = src.targetPresentHz;
    dst.motionInterp = src.motionInterp;
    dst.widescreen = src.widescreen;
    dst.hd2d = src.hd2d;
    dst.fmvSubtitles = src.fmvSubtitles;
    dst.vwf = src.vwf;
    dst.language = (lower_ascii(src.language) == "zh") ? "zh" : "en";

    dst.crtMode = src.crtMode;
    dst.scanlineStrength = std::clamp(src.scanlineStrength, 0.0f, 1.0f);
    dst.maskStrength = std::clamp(src.maskStrength, 0.0f, 1.0f);
    dst.bloomStrength = std::clamp(src.bloomStrength, 0.0f, 0.5f);
    dst.crtSharpness = std::clamp(src.crtSharpness, 1.0f, 5.0f);
    dst.crtCurvature = std::clamp(src.crtCurvature, 0.00f, 0.08f);
    dst.crtBrightness = std::clamp(src.crtBrightness, 0.80f, 1.40f);

    dst.controls = src.controls;
}

inline void blend_px_bgra(uint8_t* dst, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (a == 0u) return;
    if (a == 255u) {
        dst[0] = b;
        dst[1] = g;
        dst[2] = r;
        dst[3] = 255u;
        return;
    }
    const float fa = static_cast<float>(a) / 255.0f;
    const float inv = 1.0f - fa;
    dst[0] = static_cast<uint8_t>(std::clamp(dst[0] * inv + b * fa, 0.0f, 255.0f));
    dst[1] = static_cast<uint8_t>(std::clamp(dst[1] * inv + g * fa, 0.0f, 255.0f));
    dst[2] = static_cast<uint8_t>(std::clamp(dst[2] * inv + r * fa, 0.0f, 255.0f));
    const int outA = static_cast<int>(std::max<uint8_t>(dst[3], a));
    dst[3] = static_cast<uint8_t>(std::clamp(outA, 0, 255));
}

void fill_rect_bgra(
    std::vector<uint8_t>& buf,
    int bufW,
    int bufH,
    int x,
    int y,
    int w,
    int h,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    uint8_t a,
    bool overwrite = false) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(bufW, x + w);
    const int y1 = std::min(bufH, y + h);
    for (int py = y0; py < y1; ++py) {
        uint8_t* row = buf.data() + static_cast<size_t>(py) * static_cast<size_t>(bufW) * 4u;
        for (int px = x0; px < x1; ++px) {
            uint8_t* p = row + static_cast<size_t>(px) * 4u;
            if (overwrite) {
                p[0] = b;
                p[1] = g;
                p[2] = r;
                p[3] = a;
            } else {
                blend_px_bgra(p, r, g, b, a);
            }
        }
    }
}

void draw_border_bgra(
    std::vector<uint8_t>& buf,
    int bufW,
    int bufH,
    int x,
    int y,
    int w,
    int h,
    int thickness,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    uint8_t a) {
    if (w <= 0 || h <= 0 || thickness <= 0) return;
    fill_rect_bgra(buf, bufW, bufH, x, y, w, thickness, r, g, b, a);
    fill_rect_bgra(buf, bufW, bufH, x, y + h - thickness, w, thickness, r, g, b, a);
    fill_rect_bgra(buf, bufW, bufH, x, y + thickness, thickness, std::max(0, h - 2 * thickness), r, g, b, a);
    fill_rect_bgra(buf, bufW, bufH, x + w - thickness, y + thickness, thickness, std::max(0, h - 2 * thickness), r, g, b, a);
}

struct TextDrawOp {
    RECT rc{};
    uint8_t r = 244;
    uint8_t g = 238;
    uint8_t b = 224;
};

} // namespace

void OverlayMenu::sync_from_config(const RuntimeConfig& cfg) {
    copy_menu_fields(cfg, m_cfg);
    if (m_cfg.controls.count == 0) {
        m_cfg.controls = make_default_input_bindings();
    }
    m_dirty = true;
}

void OverlayMenu::apply_to_config(RuntimeConfig& cfg) const {
    copy_menu_fields(m_cfg, cfg);
}

int OverlayMenu::control_action_count() const {
    size_t n = 0;
    get_action_defs(n);
    return static_cast<int>(std::min(n, kMaxControlActions));
}

int OverlayMenu::max_scroll_offset() const {
    return std::max(0, control_action_count() - std::max(1, m_visibleControlRows));
}

const RECT& OverlayMenu::control_pill_rect(int actionIdx, int col) const {
    if (actionIdx < 0 || actionIdx >= static_cast<int>(kMaxControlActions) || col < 0 || col > 3) {
        return m_emptyRect;
    }
    return m_pillRects[actionIdx][col];
}

void OverlayMenu::cancel_capture() {
    if (m_captureRow >= 0 || m_captureCol >= 0 || !m_captureNotice.empty()) {
        m_captureRow = -1;
        m_captureCol = -1;
        m_captureNotice.clear();
        m_dirty = true;
    }
}

void OverlayMenu::ensure_control_row_visible() {
    const int actCnt = control_action_count();
    if (m_selectedRow < 0) m_selectedRow = 0;
    if (m_selectedRow >= actCnt) {
        // Button row sits pinned outside the scroll viewport.
        return;
    }
    if (m_selectedRow < m_scrollOffset) {
        m_scrollOffset = m_selectedRow;
    } else if (m_selectedRow >= m_scrollOffset + m_visibleControlRows) {
        m_scrollOffset = m_selectedRow - m_visibleControlRows + 1;
    }
    m_scrollOffset = std::clamp(m_scrollOffset, 0, max_scroll_offset());
}

void OverlayMenu::switch_tab(int tab) {
    const int target = std::clamp(tab, 0, kTabCount - 1);
    if (m_activeTab == target) return;
    cancel_capture();
    m_activeTab = target;
    m_selectedRow = 0;
    m_selectedCol = 0;
    m_draggingSliderRow = -1;
    update_layout(m_outW, m_outH);
    m_dirty = true;
}

void OverlayMenu::set_open(bool open, int tab) {
    if (tab >= 0 && tab < kTabCount) {
        switch_tab(tab);
    }
    if (m_open != open) {
        cancel_capture();
        m_open = open;
        m_draggingSliderRow = -1;
        if (m_open) {
            ensure_layout();
        }
        m_dirty = true;
    }
}

void OverlayMenu::toggle_open() {
    set_open(!m_open);
}

void OverlayMenu::set_viewport_size(int outW, int outH) {
    if (outW > 0 && outH > 0 && (outW != m_outW || outH != m_outH)) {
        m_outW = outW;
        m_outH = outH;
        m_dirty = true;
    }
}

bool OverlayMenu::set_gamepad_status(bool connected, int slot) {
    if (m_gamepadConnected != connected || m_gamepadSlot != slot) {
        m_gamepadConnected = connected;
        m_gamepadSlot = slot;
        m_dirty = true;
        return true;
    }
    return false;
}

int OverlayMenu::row_count_for_tab(int tab) const {
    if (tab == 0) return 12;
    if (tab == 1) return 8;
    return control_action_count() + 1; // +1 for Reset Controls to Original Defaults button
}

OverlayMenu::RowMeta OverlayMenu::describe_row(int tab, int row) const {
    RowMeta rm{};
    char buf[64] = {};
    if (tab == 0) {
        switch (row) {
            case 0:
                rm.kind = WidgetKind::Toggle;
                rm.label = "Borderless Window (F11)";
                rm.toggleOn = m_cfg.borderlessWindow;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 1:
                rm.kind = WidgetKind::Toggle;
                rm.label = "Start in Borderless";
                rm.toggleOn = m_cfg.startBorderless;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 2:
                rm.kind = WidgetKind::Choice;
                rm.label = "Borderless Fit";
                rm.valueText = m_cfg.borderlessFitMonitor ? "Full Monitor" : "Window Size";
                break;
            case 3:
                rm.kind = WidgetKind::Choice;
                rm.label = "Window Size";
                std::snprintf(buf, sizeof(buf), "%dx%d", m_cfg.windowWidth, m_cfg.windowHeight);
                rm.valueText = buf;
                break;
            case 4:
                rm.kind = WidgetKind::Toggle;
                rm.label = "VSync";
                rm.toggleOn = m_cfg.vsync;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 5:
                rm.kind = WidgetKind::Choice;
                rm.label = "Target Refresh Rate";
                std::snprintf(buf, sizeof(buf), "%d Hz", m_cfg.targetPresentHz);
                rm.valueText = buf;
                break;
            case 6:
                rm.kind = WidgetKind::Toggle;
                rm.label = "60Hz Motion Interpolation (F8)";
                rm.toggleOn = m_cfg.motionInterp;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 7:
                rm.kind = WidgetKind::Toggle;
                rm.label = "True 16:9 Widescreen";
                rm.toggleOn = m_cfg.widescreen;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 8:
                rm.kind = WidgetKind::Toggle;
                rm.label = "HD 2D Illustrations (4x)";
                rm.toggleOn = m_cfg.hd2d;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 9:
                rm.kind = WidgetKind::Toggle;
                rm.label = "English FMV Subtitles";
                rm.toggleOn = m_cfg.fmvSubtitles;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 10:
                rm.kind = WidgetKind::Toggle;
                rm.label = "Proportional Font (VWF)";
                rm.toggleOn = m_cfg.vwf;
                rm.valueText = rm.toggleOn ? "ON" : "OFF";
                break;
            case 11:
            default:
                rm.kind = WidgetKind::Choice;
                rm.label = "Language";
                rm.valueText = (lower_ascii(m_cfg.language) == "zh") ? "ZH" : "EN";
                break;
        }
        return rm;
    }

    switch (row) {
        case 0:
            rm.kind = WidgetKind::Choice;
            rm.label = "CRT Mode (F9)";
            if (m_cfg.crtMode == CrtMode::Off) rm.valueText = "Off";
            else if (m_cfg.crtMode == CrtMode::Lottes) rm.valueText = "CRT-Lottes Shadow Mask";
            else rm.valueText = "CRT-Lottes Aperture Grille";
            break;
        case 1:
            rm.kind = WidgetKind::Slider;
            rm.label = "Scanline Strength";
            rm.sliderNorm = std::clamp(m_cfg.scanlineStrength, 0.0f, 1.0f);
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(rm.sliderNorm * 100.0f)));
            rm.valueText = buf;
            break;
        case 2:
            rm.kind = WidgetKind::Slider;
            rm.label = "Phosphor Mask Strength";
            rm.sliderNorm = std::clamp(m_cfg.maskStrength, 0.0f, 1.0f);
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(rm.sliderNorm * 100.0f)));
            rm.valueText = buf;
            break;
        case 3:
            rm.kind = WidgetKind::Slider;
            rm.label = "Halation / Bloom";
            rm.sliderNorm = std::clamp(m_cfg.bloomStrength / 0.50f, 0.0f, 1.0f);
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(m_cfg.bloomStrength * 100.0f)));
            rm.valueText = buf;
            break;
        case 4:
            rm.kind = WidgetKind::Slider;
            rm.label = "Beam Sharpness";
            rm.sliderNorm = std::clamp((m_cfg.crtSharpness - 1.0f) / 4.0f, 0.0f, 1.0f);
            std::snprintf(buf, sizeof(buf), "%.2f", m_cfg.crtSharpness);
            rm.valueText = buf;
            break;
        case 5:
            rm.kind = WidgetKind::Slider;
            rm.label = "Screen Curvature";
            rm.sliderNorm = std::clamp(m_cfg.crtCurvature / 0.08f, 0.0f, 1.0f);
            std::snprintf(buf, sizeof(buf), "%.1f%%", m_cfg.crtCurvature * 100.0f);
            rm.valueText = buf;
            break;
        case 6:
            rm.kind = WidgetKind::Slider;
            rm.label = "CRT Brightness";
            rm.sliderNorm = std::clamp((m_cfg.crtBrightness - 0.80f) / 0.60f, 0.0f, 1.0f);
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(m_cfg.crtBrightness * 100.0f)));
            rm.valueText = buf;
            break;
        case 7:
        default:
            rm.kind = WidgetKind::Button;
            rm.label = "Reset CRT Defaults";
            rm.valueText = "Reset CRT Defaults";
            break;
    }
    return rm;
}

void OverlayMenu::update_layout(int outW, int outH) {
    m_outW = std::max(640, outW);
    m_outH = std::max(400, outH);
    m_scale = std::clamp(static_cast<float>(m_outH) / 1080.0f, 0.65f, 2.5f);

    const float baseCardW = (m_activeTab == 2) ? 1060.0f : 820.0f;
    const float baseCardH = (m_activeTab == 2) ? 740.0f : 720.0f;
    const int cardW = std::min(m_outW - 32, static_cast<int>(std::lround(baseCardW * m_scale)));
    const int cardH = std::min(m_outH - 32, static_cast<int>(std::lround(baseCardH * m_scale)));
    const int cardX = (m_outW - cardW) / 2;
    const int cardY = (m_outH - cardH) / 2;
    set_rect(m_cardRect, cardX, cardY, cardW, cardH);

    auto sc = [&](float px) -> int {
        return static_cast<int>(std::lround(px * m_scale));
    };

    const int padX = sc(28.0f);
    const int closeW = sc(34.0f);
    const int closeH = sc(28.0f);
    set_rect(m_closeBtnRect, cardX + cardW - padX - closeW, cardY + sc(18.0f), closeW, closeH);

    const int tabY = cardY + sc(74.0f);
    const int tabH = sc(38.0f);
    const int tabGap = sc(10.0f);
    const int tabW = (cardW - padX * 2 - tabGap * (kTabCount - 1)) / kTabCount;
    for (int t = 0; t < kTabCount; ++t) {
        const int tx = cardX + padX + t * (tabW + tabGap);
        const int tw = (t == kTabCount - 1) ? (cardX + cardW - padX - tx) : tabW;
        set_rect(m_tabRects[t], tx, tabY, tw, tabH);
    }

    for (int i = 0; i < kMaxRows; ++i) {
        m_rowRects[i] = RECT{};
        m_controlRects[i] = RECT{};
        m_decRects[i] = RECT{};
        m_incRects[i] = RECT{};
        m_sliderTrackRects[i] = RECT{};
    }
    for (auto& row : m_pillRects) {
        for (auto& rc : row) rc = RECT{};
    }
    m_statusBarRect = RECT{};
    m_ctrlHeaderRect = RECT{};
    m_ctrlListRect = RECT{};
    m_scrollTrackRect = RECT{};
    m_resetControlsRect = RECT{};

    const int innerW = cardW - padX * 2;
    if (m_activeTab == 2) {
        const int statusY = cardY + sc(126.0f);
        const int statusH = std::max(20, sc(32.0f));
        set_rect(m_statusBarRect, cardX + padX, statusY, innerW, statusH);

        const int hdrY = statusY + statusH + sc(6.0f);
        const int hdrH = std::max(18, sc(26.0f));
        set_rect(m_ctrlHeaderRect, cardX + padX, hdrY, innerW, hdrH);

        const int footerReserve = std::max(28, sc(48.0f));
        const int resetH = std::max(22, sc(36.0f));
        const int resetY = cardY + cardH - footerReserve - sc(8.0f) - resetH;
        const int resetW = std::min(innerW, sc(380.0f));
        set_rect(m_resetControlsRect, cardX + (cardW - resetW) / 2, resetY, resetW, resetH);

        const int listTop = hdrY + hdrH + sc(4.0f);
        const int listBottom = resetY - sc(10.0f);
        const int listH = std::max(40, listBottom - listTop);
        set_rect(m_ctrlListRect, cardX + padX, listTop, innerW, listH);

        const int actCnt = control_action_count();
        const int gap = std::max(2, sc(4.0f));
        const int desiredRowH = std::max(20, sc(38.0f));
        const int fitRows = std::max(4, (listH + gap) / (desiredRowH + gap));
        m_visibleControlRows = std::clamp(fitRows, 4, std::min(10, std::max(4, actCnt)));
        m_scrollOffset = std::clamp(m_scrollOffset, 0, max_scroll_offset());

        const int rowH = std::max(16, (listH - gap * std::max(0, m_visibleControlRows - 1)) / m_visibleControlRows);
        const bool needScroll = actCnt > m_visibleControlRows;
        const int scrollW = needScroll ? sc(14.0f) : 0;
        const int contentW = innerW - (needScroll ? (scrollW + sc(8.0f)) : 0);
        if (needScroll) {
            set_rect(m_scrollTrackRect, cardX + padX + innerW - scrollW, listTop, scrollW, listH);
        }

        const int pillGap = std::max(4, sc(8.0f));
        const int pillGroupW = std::max(sc(280.0f), (contentW * 54) / 100);
        const int pillW = std::max(36, (pillGroupW - pillGap * 3) / 4);
        const int pillStartX = cardX + padX + contentW - (pillW * 4 + pillGap * 3) - sc(6.0f);
        const int pillH = std::max(14, rowH - sc(8.0f));

        for (int vis = 0; vis < m_visibleControlRows; ++vis) {
            const int actIdx = m_scrollOffset + vis;
            if (actIdx >= actCnt) break;
            const int ry = listTop + vis * (rowH + gap);
            if (vis < kMaxRows) {
                set_rect(m_rowRects[vis], cardX + padX, ry, contentW, rowH);
            }
            const int py = ry + (rowH - pillH) / 2;
            for (int c = 0; c < 4; ++c) {
                const int px = pillStartX + c * (pillW + pillGap);
                set_rect(m_pillRects[actIdx][c], px, py, pillW, pillH);
            }
        }

        m_layoutW = m_outW;
        m_layoutH = m_outH;
        m_layoutTab = m_activeTab;
        m_layoutScroll = m_scrollOffset;
        return;
    }

    const int rowsTop = cardY + sc(128.0f);
    const int footerReserve = sc(54.0f);
    const int availRowsH = std::max(200, cardH - sc(128.0f) - footerReserve);
    const int count = row_count_for_tab(m_activeTab);
    int rowGap = sc(m_activeTab == 0 ? 5.0f : 9.0f);
    if (count > 1 && (availRowsH - rowGap * (count - 1)) / count < 20) {
        rowGap = std::max(1, sc(2.0f));
    }
    const int rowH = std::max(16, (availRowsH - rowGap * std::max(0, count - 1)) / std::max(1, count));
    const int rowW = innerW;
    const int arrowW = sc(28.0f);

    for (int i = 0; i < count; ++i) {
        const int ry = rowsTop + i * (rowH + rowGap);
        set_rect(m_rowRects[i], cardX + padX, ry, rowW, rowH);
        const RowMeta rm = describe_row(m_activeTab, i);
        const int ctrlW = std::min(rowW / 2, sc(rm.kind == WidgetKind::Slider ? 370.0f : 310.0f));
        const int ctrlX = cardX + padX + rowW - sc(10.0f) - ctrlW;
        const int ctrlH = std::max(18, rowH - sc(8.0f));
        const int ctrlY = ry + (rowH - ctrlH) / 2;

        if (rm.kind == WidgetKind::Toggle) {
            const int pillW = sc(96.0f);
            set_rect(m_controlRects[i], cardX + padX + rowW - sc(12.0f) - pillW, ctrlY, pillW, ctrlH);
        } else if (rm.kind == WidgetKind::Choice) {
            set_rect(m_controlRects[i], ctrlX, ctrlY, ctrlW, ctrlH);
            set_rect(m_decRects[i], ctrlX, ctrlY, arrowW, ctrlH);
            set_rect(m_incRects[i], ctrlX + ctrlW - arrowW, ctrlY, arrowW, ctrlH);
        } else if (rm.kind == WidgetKind::Slider) {
            set_rect(m_controlRects[i], ctrlX, ctrlY, ctrlW, ctrlH);
            const int valW = sc(68.0f);
            const int trackAreaW = std::max(60, ctrlW - valW - sc(8.0f));
            set_rect(m_decRects[i], ctrlX, ctrlY, arrowW, ctrlH);
            set_rect(m_incRects[i], ctrlX + trackAreaW - arrowW, ctrlY, arrowW, ctrlH);
            const int trackPad = sc(6.0f);
            const int trackX = static_cast<int>(m_decRects[i].right) + trackPad;
            const int trackW = std::max(24, static_cast<int>(m_incRects[i].left) - trackPad - trackX);
            set_rect(m_sliderTrackRects[i], trackX, ctrlY, trackW, ctrlH);
        } else {
            const int btnW = sc(240.0f);
            set_rect(m_controlRects[i], cardX + (cardW - btnW) / 2, ctrlY, btnW, ctrlH);
        }
    }

    m_layoutW = m_outW;
    m_layoutH = m_outH;
    m_layoutTab = m_activeTab;
    m_layoutScroll = m_scrollOffset;
}

void OverlayMenu::ensure_layout() {
    if (m_layoutW != m_outW || m_layoutH != m_outH ||
        m_layoutTab != m_activeTab || m_layoutScroll != m_scrollOffset) {
        update_layout(m_outW, m_outH);
    }
}

void OverlayMenu::adjust_row(int row, int dir, bool fine, OverlayChangeFlags& outChanges) {
    const int d = (dir >= 0) ? 1 : -1;
    if (m_activeTab == 0) {
        switch (row) {
            case 0:
                m_cfg.borderlessWindow = !m_cfg.borderlessWindow;
                m_cfg.fullscreen = m_cfg.borderlessWindow;
                outChanges.windowLayoutChanged = true;
                break;
            case 1:
                m_cfg.startBorderless = !m_cfg.startBorderless;
                if (m_cfg.startBorderless) {
                    m_cfg.borderlessWindow = true;
                    m_cfg.fullscreen = true;
                    outChanges.windowLayoutChanged = true;
                }
                break;
            case 2:
                m_cfg.borderlessFitMonitor = !m_cfg.borderlessFitMonitor;
                if (m_cfg.borderlessWindow) {
                    outChanges.windowLayoutChanged = true;
                }
                break;
            case 3: {
                const int curW = m_cfg.windowWidth;
                const int curH = m_cfg.windowHeight;
                const int idx = step_preset_index(
                    kWindowPresets, d,
                    [&](const WindowPreset& p) { return p.w == curW && p.h == curH; },
                    [&](const WindowPreset& p) { return p.w < curW; });
                m_cfg.windowWidth = kWindowPresets[idx].w;
                m_cfg.windowHeight = kWindowPresets[idx].h;
                outChanges.windowLayoutChanged = true;
                outChanges.windowSizeChanged = true;
                break;
            }
            case 4:
                m_cfg.vsync = !m_cfg.vsync;
                outChanges.displayChanged = true;
                break;
            case 5: {
                const int curHz = m_cfg.targetPresentHz;
                const int idx = step_preset_index(
                    kRefreshPresets, d,
                    [&](int hz) { return hz == curHz; },
                    [&](int hz) { return hz < curHz; });
                m_cfg.targetPresentHz = kRefreshPresets[idx];
                outChanges.displayChanged = true;
                break;
            }
            case 6:
                m_cfg.motionInterp = !m_cfg.motionInterp;
                outChanges.displayChanged = true;
                break;
            case 7:
                m_cfg.widescreen = !m_cfg.widescreen;
                outChanges.sceneCfgChanged = true;
                break;
            case 8:
                m_cfg.hd2d = !m_cfg.hd2d;
                outChanges.displayChanged = true;
                outChanges.sceneCfgChanged = true;
                break;
            case 9:
                m_cfg.fmvSubtitles = !m_cfg.fmvSubtitles;
                outChanges.displayChanged = true;
                outChanges.sceneCfgChanged = true;
                break;
            case 10:
                m_cfg.vwf = !m_cfg.vwf;
                outChanges.sceneCfgChanged = true;
                break;
            case 11:
                m_cfg.language = (lower_ascii(m_cfg.language) == "zh") ? "en" : "zh";
                outChanges.languageChanged = true;
                outChanges.sceneCfgChanged = true;
                break;
            default:
                return;
        }
        outChanges.anyChanged = true;
        m_dirty = true;
        return;
    }

    if (m_activeTab == 1) {
        switch (row) {
            case 0: {
                const int cur = static_cast<int>(m_cfg.crtMode);
                m_cfg.crtMode = static_cast<CrtMode>((cur + 3 + d) % 3);
                outChanges.crtChanged = true;
                break;
            }
            case 1: {
                const float step = fine ? 0.01f : 0.05f;
                m_cfg.scanlineStrength = std::clamp(m_cfg.scanlineStrength + d * step, 0.0f, 1.0f);
                outChanges.crtChanged = true;
                break;
            }
            case 2: {
                const float step = fine ? 0.01f : 0.05f;
                m_cfg.maskStrength = std::clamp(m_cfg.maskStrength + d * step, 0.0f, 1.0f);
                outChanges.crtChanged = true;
                break;
            }
            case 3: {
                const float step = fine ? 0.01f : 0.02f;
                m_cfg.bloomStrength = std::clamp(m_cfg.bloomStrength + d * step, 0.0f, 0.50f);
                outChanges.crtChanged = true;
                break;
            }
            case 4: {
                const float step = fine ? 0.05f : 0.25f;
                m_cfg.crtSharpness = std::clamp(m_cfg.crtSharpness + d * step, 1.0f, 5.0f);
                outChanges.crtChanged = true;
                break;
            }
            case 5: {
                const float step = fine ? 0.002f : 0.010f;
                m_cfg.crtCurvature = std::clamp(m_cfg.crtCurvature + d * step, 0.00f, 0.08f);
                outChanges.crtChanged = true;
                break;
            }
            case 6: {
                const float step = fine ? 0.01f : 0.05f;
                m_cfg.crtBrightness = std::clamp(m_cfg.crtBrightness + d * step, 0.80f, 1.40f);
                outChanges.crtChanged = true;
                break;
            }
            case 7:
                reset_crt_defaults(outChanges);
                return;
            default:
                return;
        }
        outChanges.anyChanged = true;
        m_dirty = true;
    }
}

void OverlayMenu::activate_row(int row, OverlayChangeFlags& outChanges) {
    if (m_activeTab == 1 && row == 7) {
        reset_crt_defaults(outChanges);
        return;
    }
    if (m_activeTab == 2) {
        const int actCnt = control_action_count();
        if (row >= actCnt) {
            reset_controls_defaults(outChanges);
            return;
        }
        m_captureRow = row;
        m_captureCol = std::clamp(m_selectedCol, 0, 3);
        m_captureNotice.clear();
        m_dirty = true;
        return;
    }
    const RowMeta rm = describe_row(m_activeTab, row);
    if (rm.kind == WidgetKind::Toggle || rm.kind == WidgetKind::Choice) {
        adjust_row(row, +1, false, outChanges);
    }
}

void OverlayMenu::set_slider_from_x(int row, int clientX, OverlayChangeFlags& outChanges) {
    if (m_activeTab != 1 || row < 1 || row > 6) return;
    ensure_layout();
    const RECT& tr = m_sliderTrackRects[row];
    const int w = std::max(1, static_cast<int>(tr.right - tr.left));
    const float t = std::clamp(static_cast<float>(clientX - tr.left) / static_cast<float>(w), 0.0f, 1.0f);
    switch (row) {
        case 1: m_cfg.scanlineStrength = t; break;
        case 2: m_cfg.maskStrength = t; break;
        case 3: m_cfg.bloomStrength = t * 0.50f; break;
        case 4: m_cfg.crtSharpness = 1.0f + t * 4.0f; break;
        case 5: m_cfg.crtCurvature = t * 0.08f; break;
        case 6: m_cfg.crtBrightness = 0.80f + t * 0.60f; break;
        default: break;
    }
    outChanges.crtChanged = true;
    outChanges.anyChanged = true;
    m_dirty = true;
}

void OverlayMenu::reset_crt_defaults(OverlayChangeFlags& outChanges) {
    m_cfg.crtMode = CrtMode::Lottes;
    m_cfg.scanlineStrength = 0.35f;
    m_cfg.maskStrength = 0.25f;
    m_cfg.bloomStrength = 0.08f;
    m_cfg.crtSharpness = 3.0f;
    m_cfg.crtCurvature = 0.00f;
    m_cfg.crtBrightness = 1.00f;
    outChanges.crtChanged = true;
    outChanges.anyChanged = true;
    m_dirty = true;
}

void OverlayMenu::reset_controls_defaults(OverlayChangeFlags& outChanges) {
    cancel_capture();
    reset_input_bindings_to_defaults(m_cfg.controls);
    outChanges.controlsChanged = true;
    outChanges.anyChanged = true;
    m_dirty = true;
}

bool OverlayMenu::on_key_down(WPARAM vk, bool shiftHeld, OverlayChangeFlags& outChanges) {
    outChanges = OverlayChangeFlags{};
    if (!m_open) return false;

    if (is_capturing()) {
        if (vk == VK_F1) {
            cancel_capture();
            return true;
        }
        if (vk == VK_DELETE || vk == VK_BACK) {
            if (clear_action_slot(m_cfg.controls, static_cast<size_t>(m_captureRow), m_captureCol)) {
                outChanges.controlsChanged = true;
                outChanges.anyChanged = true;
            }
            cancel_capture();
            return true;
        }
        if (is_capturing_pad()) {
            if (vk == VK_ESCAPE) {
                cancel_capture();
            }
            return true;
        }
        const uint16_t norm = normalize_bind_vk(static_cast<uint16_t>(vk));
        if (is_reserved_system_key(norm)) {
            m_captureNotice = "F1, Home, F8, F9, F11 are reserved hotkeys — press another key (F1 cancels)";
            m_dirty = true;
            return true;
        }
        if (set_action_key_slot(m_cfg.controls, static_cast<size_t>(m_captureRow), m_captureCol, norm)) {
            outChanges.controlsChanged = true;
            outChanges.anyChanged = true;
        }
        cancel_capture();
        return true;
    }

    if (vk == VK_F1 || vk == VK_HOME || vk == VK_ESCAPE) {
        set_open(false);
        return true;
    }

    if (vk == VK_TAB || vk == 'E' || vk == VK_NEXT) {
        switch_tab((m_activeTab + (shiftHeld && vk == VK_TAB ? (kTabCount - 1) : 1)) % kTabCount);
        return true;
    }
    if (vk == 'Q' || vk == VK_PRIOR) {
        switch_tab((m_activeTab + kTabCount - 1) % kTabCount);
        return true;
    }

    const int count = row_count_for_tab(m_activeTab);
    if (m_activeTab == 2) {
        const int actCnt = control_action_count();
        if (vk == VK_UP || vk == 'W') {
            m_selectedRow = (m_selectedRow + count - 1) % count;
            ensure_control_row_visible();
            m_dirty = true;
            return true;
        }
        if (vk == VK_DOWN || vk == 'S') {
            m_selectedRow = (m_selectedRow + 1) % count;
            ensure_control_row_visible();
            m_dirty = true;
            return true;
        }
        if (vk == VK_LEFT || vk == 'A') {
            if (m_selectedRow < actCnt) {
                m_selectedCol = (m_selectedCol + 3) % 4;
                m_dirty = true;
            }
            return true;
        }
        if (vk == VK_RIGHT || vk == 'D') {
            if (m_selectedRow < actCnt) {
                m_selectedCol = (m_selectedCol + 1) % 4;
                m_dirty = true;
            }
            return true;
        }
        if (vk == VK_DELETE || vk == VK_BACK) {
            if (m_selectedRow < actCnt &&
                clear_action_slot(m_cfg.controls, static_cast<size_t>(m_selectedRow), m_selectedCol)) {
                outChanges.controlsChanged = true;
                outChanges.anyChanged = true;
                m_dirty = true;
            }
            return true;
        }
        if (vk == VK_RETURN || vk == VK_SPACE) {
            activate_row(m_selectedRow, outChanges);
            return true;
        }
        return true;
    }

    if (vk == VK_UP || vk == 'W') {
        m_selectedRow = (m_selectedRow + count - 1) % count;
        m_dirty = true;
        return true;
    }
    if (vk == VK_DOWN || vk == 'S') {
        m_selectedRow = (m_selectedRow + 1) % count;
        m_dirty = true;
        return true;
    }
    if (vk == VK_LEFT || vk == 'A') {
        adjust_row(m_selectedRow, -1, shiftHeld, outChanges);
        return true;
    }
    if (vk == VK_RIGHT || vk == 'D') {
        adjust_row(m_selectedRow, +1, shiftHeld, outChanges);
        return true;
    }
    if (vk == VK_RETURN || vk == VK_SPACE) {
        activate_row(m_selectedRow, outChanges);
        return true;
    }

    return true;
}

bool OverlayMenu::on_mouse_move(int clientX, int clientY, OverlayChangeFlags& outChanges) {
    outChanges = OverlayChangeFlags{};
    if (!m_open) return false;
    ensure_layout();

    if (m_draggingSliderRow >= 1 && m_draggingSliderRow <= 6 && m_activeTab == 1) {
        set_slider_from_x(m_draggingSliderRow, clientX, outChanges);
        return true;
    }

    const int prevHoverTab = m_hoverTab;
    const bool prevHoverClose = m_hoverClose;
    const int prevHoverRow = m_hoverRow;
    const int prevHoverCol = m_hoverCol;
    const bool prevHoverReset = m_hoverResetControls;
    const int prevHoverDec = m_hoverDec;
    const int prevHoverInc = m_hoverInc;

    m_hoverClose = pt_in_rect(m_closeBtnRect, clientX, clientY);
    m_hoverTab = -1;
    for (int t = 0; t < kTabCount; ++t) {
        if (pt_in_rect(m_tabRects[t], clientX, clientY)) {
            m_hoverTab = t;
            break;
        }
    }

    m_hoverRow = -1;
    m_hoverCol = -1;
    m_hoverResetControls = false;
    m_hoverDec = -1;
    m_hoverInc = -1;

    if (m_activeTab == 2) {
        if (pt_in_rect(m_resetControlsRect, clientX, clientY)) {
            m_hoverResetControls = true;
            m_hoverRow = control_action_count();
        } else {
            const int actCnt = control_action_count();
            for (int vis = 0; vis < m_visibleControlRows; ++vis) {
                const int actIdx = m_scrollOffset + vis;
                if (actIdx >= actCnt) break;
                if (vis < kMaxRows && pt_in_rect(m_rowRects[vis], clientX, clientY)) {
                    m_hoverRow = actIdx;
                    for (int c = 0; c < 4; ++c) {
                        if (pt_in_rect(m_pillRects[actIdx][c], clientX, clientY)) {
                            m_hoverCol = c;
                            break;
                        }
                    }
                    break;
                }
            }
        }
    } else {
        const int count = row_count_for_tab(m_activeTab);
        for (int i = 0; i < count; ++i) {
            if (pt_in_rect(m_rowRects[i], clientX, clientY)) {
                m_hoverRow = i;
                if (pt_in_rect(m_decRects[i], clientX, clientY)) m_hoverDec = i;
                if (pt_in_rect(m_incRects[i], clientX, clientY)) m_hoverInc = i;
                break;
            }
        }
    }

    if (prevHoverTab != m_hoverTab || prevHoverClose != m_hoverClose ||
        prevHoverRow != m_hoverRow || prevHoverCol != m_hoverCol ||
        prevHoverReset != m_hoverResetControls || prevHoverDec != m_hoverDec || prevHoverInc != m_hoverInc) {
        m_dirty = true;
    }
    return true;
}

bool OverlayMenu::on_mouse_button_bind(WPARAM mouseVk, int clientX, int clientY, OverlayChangeFlags& outChanges) {
    outChanges = OverlayChangeFlags{};
    if (!m_open) return false;
    ensure_layout();
    if (!is_capturing()) return true;
    if (mouseVk == VK_RBUTTON && !pt_in_rect(m_cardRect, clientX, clientY)) {
        cancel_capture();
        return true;
    }
    if (is_capturing_pad()) {
        if (mouseVk == VK_RBUTTON) cancel_capture();
        return true;
    }
    if (is_mouse_button_vk(static_cast<uint16_t>(mouseVk)) &&
        set_action_key_slot(m_cfg.controls, static_cast<size_t>(m_captureRow), m_captureCol, static_cast<uint16_t>(mouseVk))) {
        outChanges.controlsChanged = true;
        outChanges.anyChanged = true;
    }
    cancel_capture();
    return true;
}

bool OverlayMenu::on_mouse_down(int clientX, int clientY, bool rightButton, OverlayChangeFlags& outChanges) {
    outChanges = OverlayChangeFlags{};
    if (!m_open) return false;
    ensure_layout();

    if (is_capturing()) {
        return on_mouse_button_bind(rightButton ? VK_RBUTTON : VK_LBUTTON, clientX, clientY, outChanges);
    }

    if (rightButton) {
        set_open(false);
        return true;
    }

    if (pt_in_rect(m_closeBtnRect, clientX, clientY)) {
        set_open(false);
        return true;
    }

    for (int t = 0; t < kTabCount; ++t) {
        if (pt_in_rect(m_tabRects[t], clientX, clientY)) {
            switch_tab(t);
            return true;
        }
    }

    if (m_activeTab == 2) {
        if (pt_in_rect(m_resetControlsRect, clientX, clientY)) {
            m_selectedRow = control_action_count();
            reset_controls_defaults(outChanges);
            return true;
        }
        const int actCnt = control_action_count();
        for (int vis = 0; vis < m_visibleControlRows; ++vis) {
            const int actIdx = m_scrollOffset + vis;
            if (actIdx >= actCnt) break;
            for (int c = 0; c < 4; ++c) {
                if (pt_in_rect(m_pillRects[actIdx][c], clientX, clientY)) {
                    m_selectedRow = actIdx;
                    m_selectedCol = c;
                    m_captureRow = actIdx;
                    m_captureCol = c;
                    m_captureNotice.clear();
                    m_dirty = true;
                    return true;
                }
            }
            if (vis < kMaxRows && pt_in_rect(m_rowRects[vis], clientX, clientY)) {
                m_selectedRow = actIdx;
                m_dirty = true;
                return true;
            }
        }
        return true;
    }

    const int count = row_count_for_tab(m_activeTab);
    for (int i = 0; i < count; ++i) {
        if (!pt_in_rect(m_rowRects[i], clientX, clientY)) continue;
        m_selectedRow = i;
        m_dirty = true;
        if (pt_in_rect(m_decRects[i], clientX, clientY)) {
            adjust_row(i, -1, false, outChanges);
            return true;
        }
        if (pt_in_rect(m_incRects[i], clientX, clientY)) {
            adjust_row(i, +1, false, outChanges);
            return true;
        }
        if (m_activeTab == 1 && i >= 1 && i <= 6 && pt_in_rect(m_sliderTrackRects[i], clientX, clientY)) {
            m_draggingSliderRow = i;
            set_slider_from_x(i, clientX, outChanges);
            return true;
        }
        activate_row(i, outChanges);
        return true;
    }

    return true;
}

bool OverlayMenu::on_mouse_up(int /*clientX*/, int /*clientY*/) {
    if (m_draggingSliderRow >= 0) {
        m_draggingSliderRow = -1;
        m_dirty = true;
    }
    return m_open;
}

bool OverlayMenu::on_mouse_wheel(int wheelDelta) {
    if (!m_open || m_activeTab != 2) return false;
    const int steps = wheelDelta / 120;
    if (steps == 0) return true;
    const int next = std::clamp(m_scrollOffset - steps, 0, max_scroll_offset());
    if (next != m_scrollOffset) {
        m_scrollOffset = next;
        update_layout(m_outW, m_outH);
        m_dirty = true;
    }
    return true;
}

bool OverlayMenu::on_pad_nav(PadNavEvent ev, OverlayChangeFlags& outChanges) {
    outChanges = OverlayChangeFlags{};
    if (!m_open) return false;
    if (ev == PadNavEvent::ToggleMenu) {
        cancel_capture();
        set_open(false);
        return true;
    }
    if (is_capturing()) {
        if (ev == PadNavEvent::Cancel) {
            cancel_capture();
        }
        return true;
    }
    switch (ev) {
        case PadNavEvent::Up: return on_key_down(VK_UP, false, outChanges);
        case PadNavEvent::Down: return on_key_down(VK_DOWN, false, outChanges);
        case PadNavEvent::Left: return on_key_down(VK_LEFT, false, outChanges);
        case PadNavEvent::Right: return on_key_down(VK_RIGHT, false, outChanges);
        case PadNavEvent::Confirm: return on_key_down(VK_RETURN, false, outChanges);
        case PadNavEvent::Cancel:
            set_open(false);
            return true;
        case PadNavEvent::PrevTab:
            switch_tab((m_activeTab + kTabCount - 1) % kTabCount);
            return true;
        case PadNavEvent::NextTab:
            switch_tab((m_activeTab + 1) % kTabCount);
            return true;
        case PadNavEvent::Clear:
            if (m_activeTab == 2) {
                return on_key_down(VK_DELETE, false, outChanges);
            }
            return true;
        case PadNavEvent::None:
        default:
            return false;
    }
}

bool OverlayMenu::on_pad_button_pressed(PadButton btn, OverlayChangeFlags& outChanges) {
    outChanges = OverlayChangeFlags{};
    if (!m_open || !is_capturing_pad() || btn == PadButton::None) return false;
    if (set_action_pad_slot(m_cfg.controls, static_cast<size_t>(m_captureRow), m_captureCol - 2, btn)) {
        outChanges.controlsChanged = true;
        outChanges.anyChanged = true;
    }
    cancel_capture();
    return true;
}

bool OverlayMenu::ensure_rendered(int outW, int outH) {
    if (!m_open) return false;
    if (outW > 0 && outH > 0 && (outW != m_outW || outH != m_outH)) {
        m_outW = outW;
        m_outH = outH;
        m_dirty = true;
    }
    if (!m_dirty && m_layoutW == m_outW && m_layoutH == m_outH &&
        m_layoutTab == m_activeTab && m_layoutScroll == m_scrollOffset && !m_bgra.empty()) {
        return true;
    }
    update_layout(m_outW, m_outH);
    rasterize_card();
    m_dirty = false;
    ++m_generation;
    return !m_bgra.empty();
}

void OverlayMenu::rasterize_card() {
    const int w = static_cast<int>(m_cardRect.right - m_cardRect.left);
    const int h = static_cast<int>(m_cardRect.bottom - m_cardRect.top);
    if (w <= 0 || h <= 0) {
        m_bgra.clear();
        m_texW = m_texH = 0;
        return;
    }

    m_texW = w;
    m_texH = h;
    m_bgra.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);

    auto lx = [&](int cx) -> int { return cx - m_cardRect.left; };
    auto ly = [&](int cy) -> int { return cy - m_cardRect.top; };
    auto sc = [&](float px) -> int { return std::max(1, static_cast<int>(std::lround(px * m_scale))); };

    // 1. Translucent dark-obsidian Wuxia card + antique-gold double border
    fill_rect_bgra(m_bgra, w, h, 0, 0, w, h, 14, 16, 24, 228, true);
    draw_border_bgra(m_bgra, w, h, 0, 0, w, h, sc(2.0f), 214, 174, 96, 255);
    draw_border_bgra(m_bgra, w, h, sc(5.0f), sc(5.0f), w - sc(10.0f), h - sc(10.0f), 1, 132, 102, 54, 220);

    fill_rect_bgra(m_bgra, w, h, sc(6.0f), sc(6.0f), w - sc(12.0f), sc(58.0f), 22, 26, 38, 220);
    fill_rect_bgra(m_bgra, w, h, sc(26.0f), sc(118.0f), w - sc(52.0f), 1, 160, 128, 72, 180);
    fill_rect_bgra(m_bgra, w, h, sc(26.0f), h - sc(46.0f), w - sc(52.0f), 1, 160, 128, 72, 180);

    // Close button [X]
    {
        const int bx = lx(m_closeBtnRect.left);
        const int by = ly(m_closeBtnRect.top);
        const int bw = static_cast<int>(m_closeBtnRect.right - m_closeBtnRect.left);
        const int bh = static_cast<int>(m_closeBtnRect.bottom - m_closeBtnRect.top);
        fill_rect_bgra(m_bgra, w, h, bx, by, bw, bh, m_hoverClose ? 128 : 34, m_hoverClose ? 42 : 36, m_hoverClose ? 42 : 50, m_hoverClose ? 245 : 230);
        draw_border_bgra(m_bgra, w, h, bx, by, bw, bh, 1, 200, 162, 92, 240);
    }

    // Tab pills
    for (int t = 0; t < kTabCount; ++t) {
        const int tx = lx(m_tabRects[t].left);
        const int ty = ly(m_tabRects[t].top);
        const int tw = static_cast<int>(m_tabRects[t].right - m_tabRects[t].left);
        const int th = static_cast<int>(m_tabRects[t].bottom - m_tabRects[t].top);
        const bool active = (m_activeTab == t);
        const bool hovered = (m_hoverTab == t);
        if (active) {
            fill_rect_bgra(m_bgra, w, h, tx, ty, tw, th, 88, 66, 30, 242);
            draw_border_bgra(m_bgra, w, h, tx, ty, tw, th, sc(2.0f), 228, 188, 108, 255);
        } else if (hovered) {
            fill_rect_bgra(m_bgra, w, h, tx, ty, tw, th, 44, 48, 64, 230);
            draw_border_bgra(m_bgra, w, h, tx, ty, tw, th, 1, 152, 124, 72, 220);
        } else {
            fill_rect_bgra(m_bgra, w, h, tx, ty, tw, th, 24, 28, 40, 215);
            draw_border_bgra(m_bgra, w, h, tx, ty, tw, th, 1, 96, 82, 56, 190);
        }
    }

    HDC memDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP dibBmp = memDc ? CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0) : nullptr;
    HGDIOBJ oldBmp = (memDc && dibBmp) ? SelectObject(memDc, dibBmp) : nullptr;
    if (dibBits) {
        std::memset(dibBits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    }

    const int fTitlePx = std::clamp(sc(22.0f), 13, 52);
    const int fSubPx = std::clamp(sc(16.0f), 10, 38);
    const int fRowPx = std::clamp(sc(17.0f), 11, 40);
    const int fSmallPx = std::clamp(sc(13.0f), 9, 30);

    auto make_font = [](int px, int weight) -> HFONT {
        return CreateFontW(
            -px, 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    };
    HFONT fontTitle = make_font(fTitlePx, FW_BOLD);
    HFONT fontSub = make_font(fSubPx, FW_SEMIBOLD);
    HFONT fontRow = make_font(fRowPx, FW_SEMIBOLD);
    HFONT fontSmall = make_font(fSmallPx, FW_NORMAL);

    std::vector<TextDrawOp> textOps;
    auto queue_text = [&](int x, int y, int rw, int rh, const std::string& utf8, HFONT font, UINT fmt, uint8_t r, uint8_t g, uint8_t b) {
        if (!memDc || !dibBits || rw <= 0 || rh <= 0 || utf8.empty()) return;
        RECT rc{
            std::clamp(x, 0, w),
            std::clamp(y, 0, h),
            std::clamp(x + rw, 0, w),
            std::clamp(y + rh, 0, h),
        };
        if (rc.right <= rc.left || rc.bottom <= rc.top) return;
        HGDIOBJ oldF = font ? SelectObject(memDc, font) : nullptr;
        SetBkMode(memDc, TRANSPARENT);
        SetTextColor(memDc, RGB(255, 255, 255));
        const std::wstring txtW = utf8_to_wstring(utf8);
        DrawTextW(memDc, txtW.c_str(), static_cast<int>(txtW.size()), &rc, fmt | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (oldF) SelectObject(memDc, oldF);
        textOps.push_back(TextDrawOp{rc, r, g, b});
    };

    // Header text
    queue_text(sc(28.0f), sc(14.0f), w - sc(90.0f), sc(28.0f), m_gameTitle, fontTitle, DT_LEFT, 232, 198, 120);
    queue_text(sc(28.0f), sc(42.0f), w - sc(90.0f), sc(20.0f), "Runtime, CRT & Controls Settings", fontSmall, DT_LEFT, 182, 188, 204);
    queue_text(
        lx(m_closeBtnRect.left), ly(m_closeBtnRect.top),
        static_cast<int>(m_closeBtnRect.right - m_closeBtnRect.left),
        static_cast<int>(m_closeBtnRect.bottom - m_closeBtnRect.top),
        "X", fontSub, DT_CENTER, 240, 224, 196);

    static constexpr const char* kTabLabels[kTabCount] = {
        "[1] General & Display",
        "[2] CRT Shader",
        "[3] Controls & Gamepad",
    };
    for (int t = 0; t < kTabCount; ++t) {
        queue_text(
            lx(m_tabRects[t].left), ly(m_tabRects[t].top),
            static_cast<int>(m_tabRects[t].right - m_tabRects[t].left),
            static_cast<int>(m_tabRects[t].bottom - m_tabRects[t].top),
            kTabLabels[t], fontSub, DT_CENTER,
            m_activeTab == t ? 250 : 190, m_activeTab == t ? 228 : 196, m_activeTab == t ? 172 : 210);
    }

    std::string footerText = "F1 / Home: Menu   \xE2\x80\xA2   Tab / Q / E: Switch Tab   \xE2\x80\xA2   Arrows / Pad: Adjust   \xE2\x80\xA2   Esc / B: Close   \xE2\x80\xA2   Auto-saved";

    if (m_activeTab == 2) {
        // Live XInput Status Badge bar
        const int sbx = lx(m_statusBarRect.left);
        const int sby = ly(m_statusBarRect.top);
        const int sbw = static_cast<int>(m_statusBarRect.right - m_statusBarRect.left);
        const int sbh = static_cast<int>(m_statusBarRect.bottom - m_statusBarRect.top);
        fill_rect_bgra(m_bgra, w, h, sbx, sby, sbw, sbh, 22, 27, 40, 225);
        draw_border_bgra(m_bgra, w, h, sbx, sby, sbw, sbh, 1, m_gamepadConnected ? 94 : 96, m_gamepadConnected ? 186 : 86, m_gamepadConnected ? 142 : 66, 220);

        const int dotSz = std::max(6, sc(10.0f));
        fill_rect_bgra(
            m_bgra, w, h, sbx + sc(12.0f), sby + (sbh - dotSz) / 2, dotSz, dotSz,
            m_gamepadConnected ? 74 : 122, m_gamepadConnected ? 212 : 128, m_gamepadConnected ? 148 : 146, 255);

        char padStatus[96] = {};
        if (m_gamepadConnected) {
            std::snprintf(padStatus, sizeof(padStatus), "Gamepad: Connected (Pad #%d)", std::max(0, m_gamepadSlot) + 1);
        } else {
            std::snprintf(padStatus, sizeof(padStatus), "Gamepad: Not Connected \xE2\x80\x94 Plug & Play Ready");
        }
        queue_text(
            sbx + sc(28.0f), sby, sbw / 2, sbh, padStatus, fontSmall, DT_LEFT,
            m_gamepadConnected ? 182 : 196, m_gamepadConnected ? 242 : 202, m_gamepadConnected ? 210 : 216);

        queue_text(
            sbx + sbw / 2, sby, sbw / 2 - sc(12.0f), sbh,
            "Start+Back: Menu   \xE2\x80\xA2   R-Stick: Cursor   \xE2\x80\xA2   F1 Reserved",
            fontSmall, DT_RIGHT, 198, 178, 130);

        // Column headers
        const int hx = lx(m_ctrlHeaderRect.left);
        const int hy = ly(m_ctrlHeaderRect.top);
        const int hw = static_cast<int>(m_ctrlHeaderRect.right - m_ctrlHeaderRect.left);
        const int hh = static_cast<int>(m_ctrlHeaderRect.bottom - m_ctrlHeaderRect.top);
        fill_rect_bgra(m_bgra, w, h, hx, hy, hw, hh, 30, 34, 48, 215);
        queue_text(hx + sc(12.0f), hy, hw / 3, hh, "Action (Original)", fontSmall, DT_LEFT, 224, 192, 120);
        static constexpr const char* kColHdrs[4] = {"Key 1", "Key 2", "Pad 1", "Pad 2"};
        for (int c = 0; c < 4; ++c) {
            const RECT& pr = m_pillRects[m_scrollOffset][c];
            queue_text(
                lx(pr.left), hy, static_cast<int>(pr.right - pr.left), hh,
                kColHdrs[c], fontSmall, DT_CENTER, 224, 192, 120);
        }

        // Scrollable action rows
        size_t defCnt = 0;
        const ActionDef* defs = get_action_defs(defCnt);
        const int actCnt = static_cast<int>(std::min(defCnt, kMaxControlActions));
        for (int vis = 0; vis < m_visibleControlRows; ++vis) {
            const int actIdx = m_scrollOffset + vis;
            if (actIdx >= actCnt || vis >= kMaxRows) break;
            const int rx = lx(m_rowRects[vis].left);
            const int ry = ly(m_rowRects[vis].top);
            const int rw = static_cast<int>(m_rowRects[vis].right - m_rowRects[vis].left);
            const int rh = static_cast<int>(m_rowRects[vis].bottom - m_rowRects[vis].top);
            const bool selected = (m_selectedRow == actIdx);
            const bool hovered = (m_hoverRow == actIdx);
            if (selected) {
                fill_rect_bgra(m_bgra, w, h, rx, ry, rw, rh, 42, 46, 66, 225);
                fill_rect_bgra(m_bgra, w, h, rx, ry + sc(3.0f), sc(3.0f), rh - sc(6.0f), 226, 184, 102, 255);
                draw_border_bgra(m_bgra, w, h, rx, ry, rw, rh, 1, 168, 136, 78, 220);
            } else if (hovered) {
                fill_rect_bgra(m_bgra, w, h, rx, ry, rw, rh, 30, 34, 48, 200);
                draw_border_bgra(m_bgra, w, h, rx, ry, rw, rh, 1, 96, 86, 64, 180);
            } else {
                fill_rect_bgra(m_bgra, w, h, rx, ry, rw, rh, 20, 23, 34, 178);
            }

            const int firstPillX = lx(m_pillRects[actIdx][0].left);
            const int lblW = std::max(80, firstPillX - rx - sc(18.0f));
            const std::string actionLine = std::string(defs[actIdx].label) + "  (" + defs[actIdx].origHint + ")";
            queue_text(
                rx + sc(12.0f), ry, lblW, rh, actionLine, fontRow, DT_LEFT,
                selected ? 250 : 226, selected ? 242 : 224, selected ? 214 : 212);

            const ActionBinding& ab = m_cfg.controls.slots[static_cast<size_t>(actIdx)];
            for (int c = 0; c < 4; ++c) {
                const RECT& pr = m_pillRects[actIdx][c];
                const int px = lx(pr.left);
                const int py = ly(pr.top);
                const int pw = static_cast<int>(pr.right - pr.left);
                const int ph = static_cast<int>(pr.bottom - pr.top);
                const bool capturingThis = (m_captureRow == actIdx && m_captureCol == c);
                const bool focused = (selected && m_selectedCol == c);
                const bool pillHover = (hovered && m_hoverCol == c);

                std::string txt;
                bool isEmpty = false;
                if (capturingThis) {
                    txt = (c < 2) ? "[ Press Key... ]" : "[ Press Pad... ]";
                } else if (c < 2) {
                    isEmpty = (ab.keys[c] == 0);
                    txt = isEmpty ? "---" : format_key_name(ab.keys[c]);
                } else {
                    const PadButton pb = ab.pads[c - 2];
                    isEmpty = (pb == PadButton::None);
                    txt = isEmpty ? "---" : pad_button_name(pb);
                }

                if (capturingThis) {
                    fill_rect_bgra(m_bgra, w, h, px, py, pw, ph, 128, 90, 26, 250);
                    draw_border_bgra(m_bgra, w, h, px, py, pw, ph, sc(2.0f), 255, 218, 122, 255);
                    queue_text(px + sc(3.0f), py, pw - sc(6.0f), ph, txt, fontSmall, DT_CENTER, 255, 246, 212);
                } else if (focused) {
                    fill_rect_bgra(m_bgra, w, h, px, py, pw, ph, 62, 54, 40, 242);
                    draw_border_bgra(m_bgra, w, h, px, py, pw, ph, sc(2.0f), 236, 194, 108, 255);
                    queue_text(px + sc(3.0f), py, pw - sc(6.0f), ph, txt, fontSmall, DT_CENTER, isEmpty ? 186 : 250, isEmpty ? 178 : 238, isEmpty ? 158 : 196);
                } else if (pillHover) {
                    fill_rect_bgra(m_bgra, w, h, px, py, pw, ph, 46, 52, 70, 235);
                    draw_border_bgra(m_bgra, w, h, px, py, pw, ph, 1, 178, 146, 86, 235);
                    queue_text(px + sc(3.0f), py, pw - sc(6.0f), ph, txt, fontSmall, DT_CENTER, isEmpty ? 168 : 238, isEmpty ? 174 : 232, isEmpty ? 188 : 214);
                } else {
                    fill_rect_bgra(m_bgra, w, h, px, py, pw, ph, 26, 30, 44, 224);
                    draw_border_bgra(m_bgra, w, h, px, py, pw, ph, 1, 88, 82, 66, 190);
                    queue_text(px + sc(3.0f), py, pw - sc(6.0f), ph, txt, fontSmall, DT_CENTER, isEmpty ? 116 : 226, isEmpty ? 122 : 224, isEmpty ? 138 : 212);
                }
            }
        }

        // Scrollbar & range indicator when rows exceed viewport
        if (actCnt > m_visibleControlRows) {
            const int sx = lx(m_scrollTrackRect.left);
            const int sy = ly(m_scrollTrackRect.top);
            const int sw = static_cast<int>(m_scrollTrackRect.right - m_scrollTrackRect.left);
            const int sh = static_cast<int>(m_scrollTrackRect.bottom - m_scrollTrackRect.top);
            fill_rect_bgra(m_bgra, w, h, sx, sy, sw, sh, 22, 26, 38, 220);
            draw_border_bgra(m_bgra, w, h, sx, sy, sw, sh, 1, 108, 92, 62, 200);
            const int thumbH = std::max(sc(28.0f), (sh * m_visibleControlRows) / actCnt);
            const int maxOff = std::max(1, actCnt - m_visibleControlRows);
            const int thumbY = sy + ((sh - thumbH) * m_scrollOffset) / maxOff;
            fill_rect_bgra(m_bgra, w, h, sx + 2, thumbY + 2, std::max(2, sw - 4), std::max(4, thumbH - 4), 210, 170, 92, 240);

            char rangeBuf[40] = {};
            std::snprintf(
                rangeBuf, sizeof(rangeBuf), "%d-%d / %d",
                m_scrollOffset + 1, std::min(actCnt, m_scrollOffset + m_visibleControlRows), actCnt);
            queue_text(
                lx(m_resetControlsRect.right) + sc(16.0f), ly(m_resetControlsRect.top),
                std::max(60, (w - sc(28.0f)) - (lx(m_resetControlsRect.right) + sc(16.0f))),
                static_cast<int>(m_resetControlsRect.bottom - m_resetControlsRect.top),
                rangeBuf, fontSmall, DT_RIGHT, 198, 184, 152);
        }

        // Bottom Reset Controls to Original Defaults button
        {
            const int bx = lx(m_resetControlsRect.left);
            const int by = ly(m_resetControlsRect.top);
            const int bw = static_cast<int>(m_resetControlsRect.right - m_resetControlsRect.left);
            const int bh = static_cast<int>(m_resetControlsRect.bottom - m_resetControlsRect.top);
            const bool active = (m_selectedRow == actCnt) || m_hoverResetControls;
            fill_rect_bgra(m_bgra, w, h, bx, by, bw, bh, active ? 104 : 48, active ? 74 : 38, active ? 30 : 24, active ? 245 : 235);
            draw_border_bgra(m_bgra, w, h, bx, by, bw, bh, active ? sc(2.0f) : 1, active ? 238 : 184, active ? 198 : 148, active ? 114 : 82, 255);
            queue_text(bx, by, bw, bh, "Reset Controls to Original Defaults", fontSub, DT_CENTER, 248, 230, 180);
        }

        if (!m_captureNotice.empty()) {
            footerText = m_captureNotice;
        } else if (is_capturing_key()) {
            footerText = "Press any key or mouse button (Esc binds Esc)   \xE2\x80\xA2   Del / Backspace: Clear   \xE2\x80\xA2   F1 / Right-Click outside: Cancel";
        } else if (is_capturing_pad()) {
            footerText = "Press any gamepad button / trigger / stick direction   \xE2\x80\xA2   Del / Backspace: Clear   \xE2\x80\xA2   Esc / F1: Cancel";
        } else {
            footerText = "Enter / A: Bind   \xE2\x80\xA2   Del / Backspace / X: Clear   \xE2\x80\xA2   Wheel / Up-Down: Scroll   \xE2\x80\xA2   F1: Close   \xE2\x80\xA2   Auto-saved";
        }
    } else {
        // Tabs 0 & 1 (General & Display / CRT Shader)
        const int count = row_count_for_tab(m_activeTab);
        for (int i = 0; i < count; ++i) {
            const RowMeta rm = describe_row(m_activeTab, i);
            const int rx = lx(m_rowRects[i].left);
            const int ry = ly(m_rowRects[i].top);
            const int rw = static_cast<int>(m_rowRects[i].right - m_rowRects[i].left);
            const int rh = static_cast<int>(m_rowRects[i].bottom - m_rowRects[i].top);
            const bool selected = (m_selectedRow == i);
            const bool hovered = (m_hoverRow == i);

            if (rm.kind != WidgetKind::Button) {
                if (selected) {
                    fill_rect_bgra(m_bgra, w, h, rx, ry, rw, rh, 42, 46, 66, 220);
                    fill_rect_bgra(m_bgra, w, h, rx, ry + sc(3.0f), sc(3.0f), rh - sc(6.0f), 226, 184, 102, 255);
                    draw_border_bgra(m_bgra, w, h, rx, ry, rw, rh, 1, 168, 136, 78, 220);
                } else if (hovered) {
                    fill_rect_bgra(m_bgra, w, h, rx, ry, rw, rh, 30, 34, 48, 200);
                    draw_border_bgra(m_bgra, w, h, rx, ry, rw, rh, 1, 96, 86, 64, 180);
                } else {
                    fill_rect_bgra(m_bgra, w, h, rx, ry, rw, rh, 20, 23, 34, 175);
                }
                const int labelW = std::max(80, lx(m_controlRects[i].left) - rx - sc(18.0f));
                queue_text(
                    rx + sc(14.0f), ry, labelW, rh, rm.label, fontRow, DT_LEFT,
                    selected ? 250 : 226, selected ? 242 : 224, selected ? 214 : 212);
            }

            const int cx = lx(m_controlRects[i].left);
            const int cy = ly(m_controlRects[i].top);
            const int cw = static_cast<int>(m_controlRects[i].right - m_controlRects[i].left);
            const int ch = static_cast<int>(m_controlRects[i].bottom - m_controlRects[i].top);

            if (rm.kind == WidgetKind::Toggle) {
                if (rm.toggleOn) {
                    fill_rect_bgra(m_bgra, w, h, cx, cy, cw, ch, 46, 128, 96, 240);
                    draw_border_bgra(m_bgra, w, h, cx, cy, cw, ch, 1, 118, 214, 168, 255);
                    queue_text(cx, cy, cw, ch, "ON", fontSub, DT_CENTER, 236, 252, 240);
                } else {
                    fill_rect_bgra(m_bgra, w, h, cx, cy, cw, ch, 40, 44, 58, 230);
                    draw_border_bgra(m_bgra, w, h, cx, cy, cw, ch, 1, 108, 114, 134, 220);
                    queue_text(cx, cy, cw, ch, "OFF", fontSub, DT_CENTER, 176, 182, 198);
                }
            } else if (rm.kind == WidgetKind::Choice || rm.kind == WidgetKind::Slider) {
                const int dx = lx(m_decRects[i].left);
                const int dy = ly(m_decRects[i].top);
                const int dw = static_cast<int>(m_decRects[i].right - m_decRects[i].left);
                const int dh = static_cast<int>(m_decRects[i].bottom - m_decRects[i].top);
                const int ix = lx(m_incRects[i].left);
                const int iy = ly(m_incRects[i].top);
                const int iw = static_cast<int>(m_incRects[i].right - m_incRects[i].left);
                const int ih = static_cast<int>(m_incRects[i].bottom - m_incRects[i].top);

                fill_rect_bgra(m_bgra, w, h, dx, dy, dw, dh, (m_hoverDec == i) ? 84 : 34, (m_hoverDec == i) ? 68 : 38, (m_hoverDec == i) ? 38 : 54, 235);
                draw_border_bgra(m_bgra, w, h, dx, dy, dw, dh, 1, 170, 140, 82, 220);
                queue_text(dx, dy, dw, dh, "<", fontSub, DT_CENTER, 236, 212, 152);

                fill_rect_bgra(m_bgra, w, h, ix, iy, iw, ih, (m_hoverInc == i) ? 84 : 34, (m_hoverInc == i) ? 68 : 38, (m_hoverInc == i) ? 38 : 54, 235);
                draw_border_bgra(m_bgra, w, h, ix, iy, iw, ih, 1, 170, 140, 82, 220);
                queue_text(ix, iy, iw, ih, ">", fontSub, DT_CENTER, 236, 212, 152);

                if (rm.kind == WidgetKind::Choice) {
                    const int midX = dx + dw + sc(4.0f);
                    const int midW = std::max(10, ix - midX - sc(4.0f));
                    fill_rect_bgra(m_bgra, w, h, midX, cy, midW, ch, 26, 30, 44, 220);
                    draw_border_bgra(m_bgra, w, h, midX, cy, midW, ch, 1, 96, 86, 62, 190);
                    queue_text(midX + sc(4.0f), cy, midW - sc(8.0f), ch, rm.valueText, fontSub, DT_CENTER, 240, 228, 196);
                } else {
                    const int tx = lx(m_sliderTrackRects[i].left);
                    const int tw = static_cast<int>(m_sliderTrackRects[i].right - m_sliderTrackRects[i].left);
                    const int barH = std::max(6, sc(10.0f));
                    const int barY = cy + (ch - barH) / 2;
                    fill_rect_bgra(m_bgra, w, h, tx, barY, tw, barH, 28, 32, 46, 245);
                    draw_border_bgra(m_bgra, w, h, tx, barY, tw, barH, 1, 108, 96, 70, 220);
                    const int fillW = std::clamp(static_cast<int>(std::lround(rm.sliderNorm * static_cast<float>(tw - 2))), 0, std::max(0, tw - 2));
                    if (fillW > 0) {
                        fill_rect_bgra(m_bgra, w, h, tx + 1, barY + 1, fillW, barH - 2, 208, 166, 84, 255);
                    }
                    const int knobW = sc(8.0f);
                    const int knobH = std::max(barH + sc(6.0f), sc(16.0f));
                    const int knobX = std::clamp(tx + fillW - knobW / 2, tx, tx + std::max(0, tw - knobW));
                    const int knobY = cy + (ch - knobH) / 2;
                    fill_rect_bgra(m_bgra, w, h, knobX, knobY, knobW, knobH, 248, 226, 168, 255);
                    draw_border_bgra(m_bgra, w, h, knobX, knobY, knobW, knobH, 1, 120, 92, 44, 255);

                    const int valX = ix + iw + sc(8.0f);
                    const int valW = std::max(20, (cx + cw) - valX);
                    queue_text(valX, cy, valW, ch, rm.valueText, fontSub, DT_RIGHT, 240, 228, 196);
                }
            } else {
                fill_rect_bgra(m_bgra, w, h, cx, cy, cw, ch, (selected || hovered) ? 104 : 48, (selected || hovered) ? 74 : 38, (selected || hovered) ? 30 : 24, (selected || hovered) ? 245 : 235);
                draw_border_bgra(m_bgra, w, h, cx, cy, cw, ch, (selected || hovered) ? sc(2.0f) : 1, (selected || hovered) ? 238 : 184, (selected || hovered) ? 198 : 148, (selected || hovered) ? 114 : 82, 255);
                queue_text(cx, cy, cw, ch, rm.valueText, fontSub, DT_CENTER, 248, 230, 180);
            }
        }
    }

    queue_text(
        sc(24.0f), h - sc(40.0f), w - sc(48.0f), sc(26.0f),
        footerText, fontSmall, DT_CENTER,
        !m_captureNotice.empty() ? 255 : 178,
        !m_captureNotice.empty() ? 192 : 184,
        !m_captureNotice.empty() ? 120 : 200);

    if (memDc && dibBits && !textOps.empty()) {
        GdiFlush();
        const auto* src = static_cast<const uint8_t*>(dibBits);
        for (const auto& op : textOps) {
            for (int py = op.rc.top; py < op.rc.bottom; ++py) {
                const uint8_t* srcRow = src + static_cast<size_t>(py) * static_cast<size_t>(w) * 4u;
                uint8_t* dstRow = m_bgra.data() + static_cast<size_t>(py) * static_cast<size_t>(w) * 4u;
                for (int px = op.rc.left; px < op.rc.right; ++px) {
                    const uint8_t cov = srcRow[static_cast<size_t>(px) * 4u + 1u];
                    if (cov > 0u) {
                        blend_px_bgra(dstRow + static_cast<size_t>(px) * 4u, op.r, op.g, op.b, cov);
                    }
                }
            }
        }
    }

    if (fontTitle) DeleteObject(fontTitle);
    if (fontSub) DeleteObject(fontSub);
    if (fontRow) DeleteObject(fontRow);
    if (fontSmall) DeleteObject(fontSmall);
    if (memDc) {
        if (oldBmp) SelectObject(memDc, oldBmp);
        if (dibBmp) DeleteObject(dibBmp);
        DeleteDC(memDc);
    }
}

} // namespace ychjl
