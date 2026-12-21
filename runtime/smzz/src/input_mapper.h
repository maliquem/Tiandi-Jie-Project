#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

namespace smzz {

enum class PadButton : uint8_t {
    None = 0,
    DPadUp,
    DPadDown,
    DPadLeft,
    DPadRight,
    LStickUp,
    LStickDown,
    LStickLeft,
    LStickRight,
    A,
    B,
    X,
    Y,
    LB,
    RB,
    LT,
    RT,
    Back,
    Start,
    LThumb,
    RThumb,
    Count,
};

struct XInputGamepadData {
    uint16_t wButtons = 0;
    uint8_t bLeftTrigger = 0;
    uint8_t bRightTrigger = 0;
    int16_t sThumbLX = 0;
    int16_t sThumbLY = 0;
    int16_t sThumbRX = 0;
    int16_t sThumbRY = 0;
};

struct XInputStateData {
    uint32_t dwPacketNumber = 0;
    XInputGamepadData gamepad{};
};

static_assert(sizeof(XInputGamepadData) == 12, "XINPUT_GAMEPAD ABI mismatch");
static_assert(sizeof(XInputStateData) == 16, "XINPUT_STATE ABI mismatch");

using FnXInputGetState = DWORD(WINAPI*)(DWORD dwUserIndex, XInputStateData* pState);

struct ActionBinding {
    uint16_t keys[2] = {0, 0};
    PadButton pads[2] = {PadButton::None, PadButton::None};
};

struct ActionDef {
    const char* id = "";
    const char* label = "";
    const char* origHint = "";
    uint16_t origVk = 0;
    uint16_t aliasVk = 0;
    ActionBinding defaults{};
};

static constexpr size_t kMaxControlActions = 16;

struct InputBindings {
    std::array<ActionBinding, kMaxControlActions> slots{};
    size_t count = 0;
};

struct WndProcRemapResult {
    bool forwardOriginal = true;
    std::array<uint16_t, kMaxControlActions> extraTargets{};
    size_t extraCount = 0;
};

enum class PadNavEvent : uint8_t {
    None = 0,
    Up,
    Down,
    Left,
    Right,
    Confirm,
    Cancel,
    PrevTab,
    NextTab,
    Clear,
    ToggleMenu,
};

struct XInputPollOutput {
    bool connected = false;
    int activeSlot = -1;
    bool toggleMenuChord = false;
    std::array<bool, static_cast<size_t>(PadButton::Count)> down{};
    std::array<bool, static_cast<size_t>(PadButton::Count)> pressed{};
    std::array<bool, static_cast<size_t>(PadButton::Count)> released{};
    float cursorDx = 0.0f;
    float cursorDy = 0.0f;
    std::array<PadNavEvent, 8> navEvents{};
    size_t navCount = 0;
    PadButton firstCaptureButton = PadButton::None;
};

const ActionDef* get_action_defs(size_t& outCount);
InputBindings make_default_input_bindings();
void reset_input_bindings_to_defaults(InputBindings& bindings);

uint16_t normalize_bind_vk(uint16_t vk);
bool is_reserved_system_key(uint16_t vk);
bool is_mouse_button_vk(uint16_t vk);

const char* key_token_name(uint16_t vk, char* scratchBuf, size_t scratchLen);
std::string format_key_name(uint16_t vk);
uint16_t parse_key_token(const std::string& token);

const char* pad_button_name(PadButton btn);
PadButton parse_pad_button_token(const std::string& token);

bool set_action_key_slot(InputBindings& bindings, size_t actionIdx, int slot, uint16_t vk);
bool set_action_pad_slot(InputBindings& bindings, size_t actionIdx, int slot, PadButton btn);
bool clear_action_slot(InputBindings& bindings, size_t actionIdx, int col);

bool parse_controls_ini_kv(InputBindings& bindings, const std::string& keyLower, const std::string& value);
void write_controls_ini_section(std::ostream& os, const InputBindings& bindings);

WndProcRemapResult resolve_wndproc_targets(const InputBindings& bindings, uint16_t incomingVk);

using RawKeyDownFn = bool (*)(int vk, void* userCtx);

// Returns true when vKey is governed by at least one action's origVk/aliasVk.
// outDown reports whether at least one matching action is active via its bound keys or XInput pads.
bool query_governed_vk_down(
    const InputBindings& bindings,
    int vKey,
    RawKeyDownFn rawKeyDown,
    void* rawCtx,
    const std::array<bool, static_cast<size_t>(PadButton::Count)>* padDown,
    bool& outDown);

void apply_radial_deadzone(int16_t rawX, int16_t rawY, int16_t deadzone, float& outX, float& outY);

class XInputGamepad {
public:
    static constexpr int16_t kLeftThumbDeadzone = 7849;
    static constexpr int16_t kRightThumbDeadzone = 8689;
    static constexpr uint8_t kTriggerPressThreshold = 120u;
    static constexpr uint8_t kTriggerReleaseThreshold = 80u;
    static constexpr uint64_t kDisconnectBackoffMs = 2000u;
    static constexpr float kCursorMaxSpeedPxPerSec = 920.0f;

    XInputGamepad() = default;
    ~XInputGamepad();
    XInputGamepad(const XInputGamepad&) = delete;
    XInputGamepad& operator=(const XInputGamepad&) = delete;
    XInputGamepad(XInputGamepad&&) = delete;
    XInputGamepad& operator=(XInputGamepad&&) = delete;

    // Optional test injection bypassing LoadLibraryW. Passing nullptr restores lazy OS DLL loading.
    void set_get_state_fn_for_tests(FnXInputGetState fn);

    XInputPollOutput poll(uint64_t nowMs, float dtSec, bool menuOpen);

    bool is_connected() const { return m_connected; }
    int active_slot() const { return m_activeSlot; }
    const std::array<bool, static_cast<size_t>(PadButton::Count)>& down_state() const { return m_prevDown; }

    void reset_state();

private:
    bool ensure_loaded();

    bool m_loadAttempted = false;
    HMODULE m_xinputDll = nullptr;
    FnXInputGetState m_getState = nullptr;
    FnXInputGetState m_testGetState = nullptr;

    bool m_connected = false;
    int m_activeSlot = -1;
    std::array<uint64_t, 4> m_nextProbeMs{};
    std::array<bool, static_cast<size_t>(PadButton::Count)> m_prevDown{};
    bool m_prevLt = false;
    bool m_prevRt = false;
    bool m_prevChord = false;
    bool m_chordSuppressActive = false;

    float m_cursorAccumX = 0.0f;
    float m_cursorAccumY = 0.0f;

    uint64_t m_navRepeatMs = 0;
    PadNavEvent m_navRepeatDir = PadNavEvent::None;
};

} // namespace smzz
