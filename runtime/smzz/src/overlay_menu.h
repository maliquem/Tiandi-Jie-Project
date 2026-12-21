#pragma once

#include "config.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace smzz {

struct OverlayChangeFlags {
    bool anyChanged = false;
    bool windowLayoutChanged = false;
    bool windowSizeChanged = false;
    bool displayChanged = false;
    bool crtChanged = false;
    bool sceneCfgChanged = false;
    bool languageChanged = false;
    bool controlsChanged = false;
};

// Reusable D3D11-uploadable dark-glass Wuxia settings, CRT tuning, and dual-slot controls overlay menu.
class OverlayMenu {
public:
    OverlayMenu() = default;

    void sync_from_config(const RuntimeConfig& cfg);
    void apply_to_config(RuntimeConfig& cfg) const;

    const RuntimeConfig& settings() const { return m_cfg; }

    void set_open(bool open, int tab = -1);
    void toggle_open();
    bool is_open() const { return m_open; }
    bool is_dragging_slider() const { return m_draggingSliderRow >= 0; }
    bool is_capturing() const { return m_captureRow >= 0 && m_captureCol >= 0; }
    bool is_capturing_key() const { return is_capturing() && m_captureCol < 2; }
    bool is_capturing_pad() const { return is_capturing() && m_captureCol >= 2; }
    int active_tab() const { return m_activeTab; }
    int selected_row() const { return m_selectedRow; }
    int selected_col() const { return m_selectedCol; }
    int capture_row() const { return m_captureRow; }
    int capture_col() const { return m_captureCol; }
    int scroll_offset() const { return m_scrollOffset; }
    int visible_control_rows() const { return m_visibleControlRows; }
    int max_scroll_offset() const;
    void set_viewport_size(int outW, int outH);
    bool set_gamepad_status(bool connected, int slot);

    // Input handlers (return true when the menu is open and consumes the input event).
    bool on_key_down(WPARAM vk, bool shiftHeld, OverlayChangeFlags& outChanges);
    bool on_mouse_move(int clientX, int clientY, OverlayChangeFlags& outChanges);
    bool on_mouse_down(int clientX, int clientY, bool rightButton, OverlayChangeFlags& outChanges);
    bool on_mouse_button_bind(WPARAM mouseVk, int clientX, int clientY, OverlayChangeFlags& outChanges);
    bool on_mouse_up(int clientX, int clientY);
    bool on_mouse_wheel(int wheelDelta);
    bool on_pad_nav(PadNavEvent ev, OverlayChangeFlags& outChanges);
    bool on_pad_button_pressed(PadButton btn, OverlayChangeFlags& outChanges);

    // Rasterizes only when dirty / resized. Output is tight card BGRA8 at (dstX, dstY, texW, texH).
    bool ensure_rendered(int outW, int outH);
    const std::vector<uint8_t>& bgra8() const { return m_bgra; }
    int tex_width() const { return m_texW; }
    int tex_height() const { return m_texH; }
    int dst_x() const { return m_cardRect.left; }
    int dst_y() const { return m_cardRect.top; }
    uint64_t generation() const { return m_generation; }

    // Hit geometry in client output coordinates (for deterministic tests).
    const RECT& card_rect() const { return m_cardRect; }
    const RECT& close_button_rect() const { return m_closeBtnRect; }
    const RECT& tab_rect(int idx) const { return m_tabRects[std::clamp(idx, 0, kTabCount - 1)]; }
    const RECT& row_rect(int idx) const { return m_rowRects[std::clamp(idx, 0, kMaxRows - 1)]; }
    const RECT& slider_track_rect(int idx) const { return m_sliderTrackRects[std::clamp(idx, 0, kMaxRows - 1)]; }
    const RECT& control_pill_rect(int actionIdx, int col) const;
    const RECT& reset_controls_button_rect() const { return m_resetControlsRect; }

    static constexpr int kTabCount = 3;
    static constexpr int kMaxRows = 16;

private:
    enum class WidgetKind : int {
        Toggle = 0,
        Choice = 1,
        Slider = 2,
        Button = 3,
    };

    struct RowMeta {
        WidgetKind kind = WidgetKind::Toggle;
        std::string label;
        std::string valueText;
        float sliderNorm = 0.0f;
        bool toggleOn = false;
    };

    int row_count_for_tab(int tab) const;
    int control_action_count() const;
    RowMeta describe_row(int tab, int row) const;
    void switch_tab(int tab);
    void cancel_capture();
    void ensure_control_row_visible();
    void update_layout(int outW, int outH);
    void ensure_layout();
    void adjust_row(int row, int dir, bool fine, OverlayChangeFlags& outChanges);
    void activate_row(int row, OverlayChangeFlags& outChanges);
    void set_slider_from_x(int row, int clientX, OverlayChangeFlags& outChanges);
    void reset_crt_defaults(OverlayChangeFlags& outChanges);
    void reset_controls_defaults(OverlayChangeFlags& outChanges);
    void rasterize_card();

    RuntimeConfig m_cfg{};
    std::string m_gameTitle = "Tiandi Jie: Shenmo Zhizun Zhuan (1999)";
    bool m_open = false;
    int m_activeTab = 0; // 0 = General & Display, 1 = CRT Shader, 2 = Controls & Gamepad
    int m_selectedRow = 0;
    int m_selectedCol = 0; // 0..1 = Key 1..2, 2..3 = Pad 1..2
    int m_captureRow = -1;
    int m_captureCol = -1;
    int m_scrollOffset = 0;
    int m_visibleControlRows = 8;
    std::string m_captureNotice;

    bool m_gamepadConnected = false;
    int m_gamepadSlot = -1;

    int m_outW = 1920;
    int m_outH = 1080;
    int m_layoutW = 0;
    int m_layoutH = 0;
    int m_layoutTab = -1;
    int m_layoutScroll = -1;
    float m_scale = 1.0f;

    int m_hoverTab = -1;
    bool m_hoverClose = false;
    int m_hoverRow = -1;
    int m_hoverCol = -1;
    bool m_hoverResetControls = false;
    int m_hoverDec = -1;
    int m_hoverInc = -1;
    int m_draggingSliderRow = -1;

    RECT m_cardRect{};
    RECT m_closeBtnRect{};
    RECT m_tabRects[kTabCount]{};
    RECT m_rowRects[kMaxRows]{};
    RECT m_controlRects[kMaxRows]{};
    RECT m_decRects[kMaxRows]{};
    RECT m_incRects[kMaxRows]{};
    RECT m_sliderTrackRects[kMaxRows]{};

    RECT m_statusBarRect{};
    RECT m_ctrlHeaderRect{};
    RECT m_ctrlListRect{};
    RECT m_scrollTrackRect{};
    RECT m_pillRects[kMaxControlActions][4]{};
    RECT m_resetControlsRect{};
    RECT m_emptyRect{};

    bool m_dirty = true;
    uint64_t m_generation = 0;
    int m_texW = 0;
    int m_texH = 0;
    std::vector<uint8_t> m_bgra;
};

} // namespace smzz
