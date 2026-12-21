#include "input_mapper.h"

#include "runtime_util.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace smzz {
namespace {

constexpr uint16_t kXBtnDPadUp = 0x0001u;
constexpr uint16_t kXBtnDPadDown = 0x0002u;
constexpr uint16_t kXBtnDPadLeft = 0x0004u;
constexpr uint16_t kXBtnDPadRight = 0x0008u;
constexpr uint16_t kXBtnStart = 0x0010u;
constexpr uint16_t kXBtnBack = 0x0020u;
constexpr uint16_t kXBtnLThumb = 0x0040u;
constexpr uint16_t kXBtnRThumb = 0x0080u;
constexpr uint16_t kXBtnLB = 0x0100u;
constexpr uint16_t kXBtnRB = 0x0200u;
constexpr uint16_t kXBtnA = 0x1000u;
constexpr uint16_t kXBtnB = 0x2000u;
constexpr uint16_t kXBtnX = 0x4000u;
constexpr uint16_t kXBtnY = 0x8000u;

constexpr DWORD kErrSuccess = 0u;

// Verified from Sm_win2.exe disassembly (table 0x46a40c..0x46a447, 0x4071df, 0x41fc4f, 0x44803e..0x448099, 0x44d45f).
// Note: F1 (0x70) is reserved by the modern overlay menu; F2 (0x71) remains directly bound.
constexpr ActionDef kActionDefs[] = {
    {"move_up", "Move / Cursor Up", "Orig: Up", VK_UP, 0, {{VK_UP, 0}, {PadButton::DPadUp, PadButton::LStickUp}}},
    {"move_down", "Move / Cursor Down", "Orig: Down", VK_DOWN, 0, {{VK_DOWN, 0}, {PadButton::DPadDown, PadButton::LStickDown}}},
    {"move_left", "Move / Cursor Left", "Orig: Left", VK_LEFT, 0, {{VK_LEFT, 0}, {PadButton::DPadLeft, PadButton::LStickLeft}}},
    {"move_right", "Move / Cursor Right", "Orig: Right", VK_RIGHT, 0, {{VK_RIGHT, 0}, {PadButton::DPadRight, PadButton::LStickRight}}},
    {"confirm", "Confirm / Attack / Talk", "Orig: Enter", VK_RETURN, 0, {{VK_RETURN, 0}, {PadButton::A, PadButton::None}}},
    {"cancel", "Cancel / System Menu", "Orig: Esc / Delete", VK_ESCAPE, VK_DELETE, {{VK_ESCAPE, VK_DELETE}, {PadButton::B, PadButton::None}}},
    {"skip_action", "Skip / Wait / Action", "Orig: Space", VK_SPACE, 0, {{VK_SPACE, 0}, {PadButton::X, PadButton::None}}},
    {"cycle_unit", "Cycle Unit / Tab", "Orig: Tab", VK_TAB, 0, {{VK_TAB, 0}, {PadButton::RB, PadButton::None}}},
    {"page_up", "Page Up / Prev", "Orig: PageUp", VK_PRIOR, 0, {{VK_PRIOR, 0}, {PadButton::LB, PadButton::None}}},
    {"page_down", "Page Down / Next", "Orig: PageDown", VK_NEXT, 0, {{VK_NEXT, 0}, {PadButton::RT, PadButton::None}}},
    {"sub_menu", "Sub-Menu / Info", "Orig: F2", VK_F2, 0, {{VK_F2, 0}, {PadButton::Y, PadButton::None}}},
    {"num_add", "Adjust Up (+)", "Orig: Num+", VK_ADD, 0, {{VK_ADD, 0}, {PadButton::None, PadButton::None}}},
    {"num_sub", "Adjust Down (-)", "Orig: Num-", VK_SUBTRACT, 0, {{VK_SUBTRACT, 0}, {PadButton::None, PadButton::None}}},
    {"lclick", "Cursor Left Click", "Orig: LClick", VK_LBUTTON, 0, {{VK_LBUTTON, 0}, {PadButton::LT, PadButton::RThumb}}},
    {"rclick", "Cursor Right Click", "Orig: RClick", VK_RBUTTON, 0, {{VK_RBUTTON, 0}, {PadButton::None, PadButton::None}}},
};

std::string trim_tok(std::string s) {
    auto is_sp = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), is_sp));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), is_sp).base(), s.end());
    return s;
}

void push_nav(XInputPollOutput& out, PadNavEvent ev) {
    if (ev != PadNavEvent::None && out.navCount < out.navEvents.size()) {
        out.navEvents[out.navCount++] = ev;
    }
}

void split_pair(const std::string& val, std::string& a, std::string& b) {
    const size_t comma = val.find(',');
    if (comma == std::string::npos) {
        a = trim_tok(val);
        b.clear();
    } else {
        a = trim_tok(val.substr(0, comma));
        b = trim_tok(val.substr(comma + 1));
    }
}

} // namespace

const ActionDef* get_action_defs(size_t& outCount) {
    outCount = std::size(kActionDefs);
    return kActionDefs;
}

InputBindings make_default_input_bindings() {
    InputBindings b{};
    size_t n = 0;
    const ActionDef* defs = get_action_defs(n);
    b.count = std::min(n, kMaxControlActions);
    for (size_t i = 0; i < b.count; ++i) {
        b.slots[i] = defs[i].defaults;
    }
    return b;
}

void reset_input_bindings_to_defaults(InputBindings& bindings) {
    bindings = make_default_input_bindings();
}

uint16_t normalize_bind_vk(uint16_t vk) {
    switch (vk) {
        case VK_LCONTROL:
        case VK_RCONTROL:
            return VK_CONTROL;
        case VK_LSHIFT:
        case VK_RSHIFT:
            return VK_SHIFT;
        case VK_LMENU:
        case VK_RMENU:
            return VK_MENU;
        default:
            return vk;
    }
}

bool is_reserved_system_key(uint16_t vk) {
    return vk == VK_F1 || vk == VK_HOME || vk == VK_F8 || vk == VK_F9 || vk == VK_F11;
}

bool is_mouse_button_vk(uint16_t vk) {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON ||
           vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
}

const char* key_token_name(uint16_t vk, char* scratchBuf, size_t scratchLen) {
    const uint16_t n = normalize_bind_vk(vk);
    switch (n) {
        case 0: return "None";
        case VK_LBUTTON: return "LClick";
        case VK_RBUTTON: return "RClick";
        case VK_MBUTTON: return "MClick";
        case VK_XBUTTON1: return "Mouse4";
        case VK_XBUTTON2: return "Mouse5";
        case VK_BACK: return "Backspace";
        case VK_TAB: return "Tab";
        case VK_RETURN: return "Enter";
        case VK_SHIFT: return "Shift";
        case VK_CONTROL: return "Ctrl";
        case VK_MENU: return "Alt";
        case VK_PAUSE: return "Pause";
        case VK_CAPITAL: return "CapsLock";
        case VK_ESCAPE: return "Esc";
        case VK_SPACE: return "Space";
        case VK_PRIOR: return "PageUp";
        case VK_NEXT: return "PageDown";
        case VK_END: return "End";
        case VK_HOME: return "Home";
        case VK_LEFT: return "Left";
        case VK_UP: return "Up";
        case VK_RIGHT: return "Right";
        case VK_DOWN: return "Down";
        case VK_INSERT: return "Insert";
        case VK_DELETE: return "Delete";
        case VK_ADD: return "Num+";
        case VK_SUBTRACT: return "Num-";
        case VK_MULTIPLY: return "Num*";
        case VK_DIVIDE: return "Num/";
        case VK_DECIMAL: return "Num.";
        case VK_OEM_PLUS: return "=";
        case VK_OEM_MINUS: return "-";
        case VK_OEM_COMMA: return "Comma";
        case VK_OEM_PERIOD: return ".";
        case VK_OEM_1: return "Semicolon";
        case VK_OEM_2: return "/";
        case VK_OEM_3: return "`";
        case VK_OEM_4: return "[";
        case VK_OEM_5: return "\\";
        case VK_OEM_6: return "]";
        case VK_OEM_7: return "'";
        default: break;
    }
    if (!scratchBuf || scratchLen < 8) return "Key";
    if (n >= 'A' && n <= 'Z') {
        std::snprintf(scratchBuf, scratchLen, "%c", static_cast<char>(n));
    } else if (n >= '0' && n <= '9') {
        std::snprintf(scratchBuf, scratchLen, "%c", static_cast<char>(n));
    } else if (n >= VK_F1 && n <= VK_F12) {
        std::snprintf(scratchBuf, scratchLen, "F%u", static_cast<unsigned>(n - VK_F1 + 1u));
    } else if (n >= VK_NUMPAD0 && n <= VK_NUMPAD9) {
        std::snprintf(scratchBuf, scratchLen, "Num%u", static_cast<unsigned>(n - VK_NUMPAD0));
    } else {
        std::snprintf(scratchBuf, scratchLen, "0x%02X", static_cast<unsigned>(n));
    }
    return scratchBuf;
}

std::string format_key_name(uint16_t vk) {
    char buf[16] = {};
    return key_token_name(vk, buf, sizeof(buf));
}

uint16_t parse_key_token(const std::string& token) {
    const std::string s = lower_ascii(trim_tok(token));
    if (s.empty() || s == "none" || s == "---" || s == "unbound" || s == "0") return 0;
    if (s.size() == 1) {
        const unsigned char ch = static_cast<unsigned char>(s[0]);
        if (ch >= 'a' && ch <= 'z') return static_cast<uint16_t>(std::toupper(ch));
        if (ch >= '0' && ch <= '9') return static_cast<uint16_t>(ch);
    }
    if (s == "up") return VK_UP;
    if (s == "down") return VK_DOWN;
    if (s == "left") return VK_LEFT;
    if (s == "right") return VK_RIGHT;
    if (s == "enter" || s == "return") return VK_RETURN;
    if (s == "space" || s == "spacebar") return VK_SPACE;
    if (s == "esc" || s == "escape") return VK_ESCAPE;
    if (s == "tab") return VK_TAB;
    if (s == "backspace" || s == "back") return VK_BACK;
    if (s == "delete" || s == "del") return VK_DELETE;
    if (s == "insert" || s == "ins") return VK_INSERT;
    if (s == "home") return VK_HOME;
    if (s == "end") return VK_END;
    if (s == "pageup" || s == "pgup" || s == "prior") return VK_PRIOR;
    if (s == "pagedown" || s == "pgdn" || s == "next") return VK_NEXT;
    if (s == "shift" || s == "lshift" || s == "rshift") return VK_SHIFT;
    if (s == "ctrl" || s == "control" || s == "lctrl" || s == "rctrl") return VK_CONTROL;
    if (s == "alt" || s == "menu" || s == "lalt" || s == "ralt") return VK_MENU;
    if (s == "pause") return VK_PAUSE;
    if (s == "capslock" || s == "caps") return VK_CAPITAL;
    if (s == "lclick" || s == "lbutton" || s == "mouse1") return VK_LBUTTON;
    if (s == "rclick" || s == "rbutton" || s == "mouse2") return VK_RBUTTON;
    if (s == "mclick" || s == "mbutton" || s == "mouse3") return VK_MBUTTON;
    if (s == "mouse4" || s == "xbutton1") return VK_XBUTTON1;
    if (s == "mouse5" || s == "xbutton2") return VK_XBUTTON2;
    if (s == "num+" || s == "add" || s == "numadd") return VK_ADD;
    if (s == "num-" || s == "sub" || s == "subtract" || s == "numsub") return VK_SUBTRACT;
    if (s == "num*" || s == "multiply") return VK_MULTIPLY;
    if (s == "num/" || s == "divide") return VK_DIVIDE;
    if (s == "num." || s == "decimal") return VK_DECIMAL;
    if (s == "=") return VK_OEM_PLUS;
    if (s == "-") return VK_OEM_MINUS;
    if (s == "comma") return VK_OEM_COMMA;
    if (s == ".") return VK_OEM_PERIOD;
    if (s == "semicolon" || s == ";") return VK_OEM_1;
    if (s == "/") return VK_OEM_2;
    if (s == "`") return VK_OEM_3;
    if (s == "[") return VK_OEM_4;
    if (s == "\\") return VK_OEM_5;
    if (s == "]") return VK_OEM_6;
    if (s == "'") return VK_OEM_7;
    if (s.size() >= 2 && s[0] == 'f') {
        char* end = nullptr;
        const long fnum = std::strtol(s.c_str() + 1, &end, 10);
        if (end && *end == '\0' && fnum >= 1 && fnum <= 12) {
            return static_cast<uint16_t>(VK_F1 + (fnum - 1));
        }
    }
    if (s.size() == 4 && s.rfind("num", 0) == 0 && s[3] >= '0' && s[3] <= '9') {
        return static_cast<uint16_t>(VK_NUMPAD0 + (s[3] - '0'));
    }
    if (s.size() >= 3 && s.rfind("0x", 0) == 0) {
        char* end = nullptr;
        const unsigned long hex = std::strtoul(s.c_str() + 2, &end, 16);
        if (end && *end == '\0' && hex > 0 && hex < 256) {
            return normalize_bind_vk(static_cast<uint16_t>(hex));
        }
    }
    return 0;
}

const char* pad_button_name(PadButton btn) {
    switch (btn) {
        case PadButton::DPadUp: return "DPadUp";
        case PadButton::DPadDown: return "DPadDown";
        case PadButton::DPadLeft: return "DPadLeft";
        case PadButton::DPadRight: return "DPadRight";
        case PadButton::LStickUp: return "LStickUp";
        case PadButton::LStickDown: return "LStickDown";
        case PadButton::LStickLeft: return "LStickLeft";
        case PadButton::LStickRight: return "LStickRight";
        case PadButton::A: return "A";
        case PadButton::B: return "B";
        case PadButton::X: return "X";
        case PadButton::Y: return "Y";
        case PadButton::LB: return "LB";
        case PadButton::RB: return "RB";
        case PadButton::LT: return "LT";
        case PadButton::RT: return "RT";
        case PadButton::Back: return "Back";
        case PadButton::Start: return "Start";
        case PadButton::LThumb: return "LThumb";
        case PadButton::RThumb: return "RThumb";
        case PadButton::None:
        case PadButton::Count:
        default:
            return "None";
    }
}

PadButton parse_pad_button_token(const std::string& token) {
    const std::string s = lower_ascii(trim_tok(token));
    if (s.empty() || s == "none" || s == "---" || s == "unbound") return PadButton::None;
    if (s == "dpadup") return PadButton::DPadUp;
    if (s == "dpaddown") return PadButton::DPadDown;
    if (s == "dpadleft") return PadButton::DPadLeft;
    if (s == "dpadright") return PadButton::DPadRight;
    if (s == "lstickup") return PadButton::LStickUp;
    if (s == "lstickdown") return PadButton::LStickDown;
    if (s == "lstickleft") return PadButton::LStickLeft;
    if (s == "lstickright") return PadButton::LStickRight;
    if (s == "a") return PadButton::A;
    if (s == "b") return PadButton::B;
    if (s == "x") return PadButton::X;
    if (s == "y") return PadButton::Y;
    if (s == "lb" || s == "l1") return PadButton::LB;
    if (s == "rb" || s == "r1") return PadButton::RB;
    if (s == "lt" || s == "l2") return PadButton::LT;
    if (s == "rt" || s == "r2") return PadButton::RT;
    if (s == "back" || s == "select" || s == "view") return PadButton::Back;
    if (s == "start" || s == "menu") return PadButton::Start;
    if (s == "lthumb" || s == "l3" || s == "ls") return PadButton::LThumb;
    if (s == "rthumb" || s == "r3" || s == "rs") return PadButton::RThumb;
    return PadButton::None;
}

bool set_action_key_slot(InputBindings& bindings, size_t actionIdx, int slot, uint16_t vk) {
    if (actionIdx >= bindings.count || slot < 0 || slot > 1) return false;
    const uint16_t n = normalize_bind_vk(vk);
    if (n != 0 && is_reserved_system_key(n)) return false;
    ActionBinding& ab = bindings.slots[actionIdx];
    const int other = 1 - slot;
    if (n != 0 && ab.keys[other] == n) {
        ab.keys[other] = 0;
    }
    ab.keys[slot] = n;
    return true;
}

bool set_action_pad_slot(InputBindings& bindings, size_t actionIdx, int slot, PadButton btn) {
    if (actionIdx >= bindings.count || slot < 0 || slot > 1) return false;
    ActionBinding& ab = bindings.slots[actionIdx];
    const int other = 1 - slot;
    if (btn != PadButton::None && ab.pads[other] == btn) {
        ab.pads[other] = PadButton::None;
    }
    ab.pads[slot] = btn;
    return true;
}

bool clear_action_slot(InputBindings& bindings, size_t actionIdx, int col) {
    if (actionIdx >= bindings.count || col < 0 || col > 3) return false;
    if (col < 2) {
        bindings.slots[actionIdx].keys[col] = 0;
    } else {
        bindings.slots[actionIdx].pads[col - 2] = PadButton::None;
    }
    return true;
}

bool parse_controls_ini_kv(InputBindings& bindings, const std::string& keyLower, const std::string& value) {
    if (keyLower.rfind("act_", 0) != 0) return false;
    size_t n = 0;
    const ActionDef* defs = get_action_defs(n);
    const size_t limit = std::min(n, bindings.count);
    for (size_t i = 0; i < limit; ++i) {
        const std::string base = std::string("act_") + defs[i].id;
        if (keyLower == base + "_keys") {
            std::string t0, t1;
            split_pair(value, t0, t1);
            const uint16_t k0 = parse_key_token(t0);
            const uint16_t k1 = parse_key_token(t1);
            bindings.slots[i].keys[0] = (k0 != 0 && !is_reserved_system_key(k0)) ? k0 : 0;
            bindings.slots[i].keys[1] = (k1 != 0 && !is_reserved_system_key(k1) && k1 != bindings.slots[i].keys[0]) ? k1 : 0;
            return true;
        }
        if (keyLower == base + "_pads") {
            std::string t0, t1;
            split_pair(value, t0, t1);
            const PadButton p0 = parse_pad_button_token(t0);
            const PadButton p1 = parse_pad_button_token(t1);
            bindings.slots[i].pads[0] = p0;
            bindings.slots[i].pads[1] = (p1 != p0) ? p1 : PadButton::None;
            return true;
        }
    }
    return false;
}

void write_controls_ini_section(std::ostream& os, const InputBindings& bindings) {
    size_t n = 0;
    const ActionDef* defs = get_action_defs(n);
    const size_t limit = std::min(n, bindings.count);
    os << "\n[controls]\n"
       << "; Dual keyboard/mouse (Key 1, Key 2) and XInput gamepad (Pad 1, Pad 2) bindings\n"
       << "; Reserved runtime hotkeys: F1/Home (Menu), F8 (Motion Interp), F9 (CRT Mode), F11 (Borderless)\n";
    char b0[16] = {};
    char b1[16] = {};
    for (size_t i = 0; i < limit; ++i) {
        const auto& s = bindings.slots[i];
        os << "act_" << defs[i].id << "_keys="
           << key_token_name(s.keys[0], b0, sizeof(b0)) << ","
           << key_token_name(s.keys[1], b1, sizeof(b1)) << "\n";
        os << "act_" << defs[i].id << "_pads="
           << pad_button_name(s.pads[0]) << ","
           << pad_button_name(s.pads[1]) << "\n";
    }
}

WndProcRemapResult resolve_wndproc_targets(const InputBindings& bindings, uint16_t incomingVk) {
    WndProcRemapResult res{};
    const uint16_t norm = normalize_bind_vk(incomingVk);
    if (norm == 0) return res;

    size_t n = 0;
    const ActionDef* defs = get_action_defs(n);
    const size_t limit = std::min(n, bindings.count);

    bool isGovernedOrigin = false;
    bool mapsToSelf = false;
    for (size_t i = 0; i < limit; ++i) {
        const uint16_t orig = defs[i].origVk;
        const uint16_t alias = defs[i].aliasVk;
        const bool isThisOrigin = (orig == norm) || (alias != 0 && alias == norm);
        if (isThisOrigin) isGovernedOrigin = true;

        const auto& s = bindings.slots[i];
        if (normalize_bind_vk(s.keys[0]) == norm || normalize_bind_vk(s.keys[1]) == norm) {
            if (isThisOrigin) {
                mapsToSelf = true;
            } else if (orig != 0) {
                bool dup = false;
                for (size_t k = 0; k < res.extraCount; ++k) {
                    if (res.extraTargets[k] == orig) {
                        dup = true;
                        break;
                    }
                }
                if (!dup && res.extraCount < res.extraTargets.size()) {
                    res.extraTargets[res.extraCount++] = orig;
                }
            }
        }
    }

    res.forwardOriginal = !isGovernedOrigin || mapsToSelf;
    return res;
}

bool query_governed_vk_down(
    const InputBindings& bindings,
    int vKey,
    RawKeyDownFn rawKeyDown,
    void* rawCtx,
    const std::array<bool, static_cast<size_t>(PadButton::Count)>* padDown,
    bool& outDown) {
    outDown = false;
    if (vKey <= 0 || vKey >= 256) return false;
    const uint16_t norm = normalize_bind_vk(static_cast<uint16_t>(vKey));

    size_t n = 0;
    const ActionDef* defs = get_action_defs(n);
    const size_t limit = std::min(n, bindings.count);

    bool governed = false;
    for (size_t i = 0; i < limit; ++i) {
        if (defs[i].origVk != norm && !(defs[i].aliasVk != 0 && defs[i].aliasVk == norm)) {
            continue;
        }
        governed = true;
        const auto& s = bindings.slots[i];
        if (rawKeyDown) {
            if (s.keys[0] != 0 && rawKeyDown(s.keys[0], rawCtx)) {
                outDown = true;
                return true;
            }
            if (s.keys[1] != 0 && rawKeyDown(s.keys[1], rawCtx)) {
                outDown = true;
                return true;
            }
        }
        if (padDown) {
            if (s.pads[0] != PadButton::None && (*padDown)[static_cast<size_t>(s.pads[0])]) {
                outDown = true;
                return true;
            }
            if (s.pads[1] != PadButton::None && (*padDown)[static_cast<size_t>(s.pads[1])]) {
                outDown = true;
                return true;
            }
        }
    }
    return governed;
}

void apply_radial_deadzone(int16_t rawX, int16_t rawY, int16_t deadzone, float& outX, float& outY) {
    const float fx = static_cast<float>(rawX);
    const float fy = static_cast<float>(rawY);
    const float mag = std::sqrt(fx * fx + fy * fy);
    const float dz = static_cast<float>(deadzone);
    if (mag <= dz || mag <= 0.0001f) {
        outX = 0.0f;
        outY = 0.0f;
        return;
    }
    const float norm = std::clamp((mag - dz) / (32767.0f - dz), 0.0f, 1.0f);
    outX = (fx / mag) * norm;
    outY = (fy / mag) * norm;
}

XInputGamepad::~XInputGamepad() {
    if (m_xinputDll) {
        FreeLibrary(m_xinputDll);
        m_xinputDll = nullptr;
        m_getState = nullptr;
    }
}

void XInputGamepad::set_get_state_fn_for_tests(FnXInputGetState fn) {
    m_testGetState = fn;
    reset_state();
}

void XInputGamepad::reset_state() {
    m_connected = false;
    m_activeSlot = -1;
    m_nextProbeMs.fill(0u);
    m_prevDown.fill(false);
    m_prevLt = false;
    m_prevRt = false;
    m_prevChord = false;
    m_chordSuppressActive = false;
    m_cursorAccumX = 0.0f;
    m_cursorAccumY = 0.0f;
    m_navRepeatMs = 0u;
    m_navRepeatDir = PadNavEvent::None;
}

bool XInputGamepad::ensure_loaded() {
    if (m_testGetState) return true;
    if (m_loadAttempted) return m_getState != nullptr;
    m_loadAttempted = true;
    static constexpr const wchar_t* kDlls[] = {
        L"xinput1_4.dll",
        L"xinput9_1_0.dll",
        L"xinput1_3.dll",
    };
    for (const wchar_t* dllName : kDlls) {
        HMODULE mod = LoadLibraryW(dllName);
        if (!mod) continue;
        auto fn = reinterpret_cast<FnXInputGetState>(GetProcAddress(mod, "XInputGetState"));
        if (fn) {
            m_xinputDll = mod;
            m_getState = fn;
            return true;
        }
        FreeLibrary(mod);
    }
    return false;
}

XInputPollOutput XInputGamepad::poll(uint64_t nowMs, float dtSec, bool menuOpen) {
    XInputPollOutput out{};
    if (!ensure_loaded()) return out;
    FnXInputGetState getState = m_testGetState ? m_testGetState : m_getState;
    if (!getState) return out;

    XInputStateData st{};
    int foundSlot = -1;
    if (m_activeSlot >= 0 && m_activeSlot < 4) {
        if (getState(static_cast<DWORD>(m_activeSlot), &st) == kErrSuccess) {
            foundSlot = m_activeSlot;
        } else {
            m_nextProbeMs[static_cast<size_t>(m_activeSlot)] = nowMs + kDisconnectBackoffMs;
            m_activeSlot = -1;
        }
    }
    if (foundSlot < 0) {
        for (int i = 0; i < 4; ++i) {
            if (nowMs < m_nextProbeMs[static_cast<size_t>(i)]) continue;
            XInputStateData probe{};
            if (getState(static_cast<DWORD>(i), &probe) == kErrSuccess) {
                foundSlot = i;
                st = probe;
                break;
            }
            m_nextProbeMs[static_cast<size_t>(i)] = nowMs + kDisconnectBackoffMs;
        }
    }

    if (foundSlot < 0) {
        if (m_connected) {
            for (size_t b = 1; b < static_cast<size_t>(PadButton::Count); ++b) {
                out.released[b] = m_prevDown[b];
            }
            m_prevDown.fill(false);
            m_prevLt = m_prevRt = m_prevChord = m_chordSuppressActive = false;
            m_navRepeatDir = PadNavEvent::None;
            m_connected = false;
        }
        return out;
    }

    m_connected = true;
    m_activeSlot = foundSlot;
    out.connected = true;
    out.activeSlot = foundSlot;

    const auto& g = st.gamepad;
    float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
    apply_radial_deadzone(g.sThumbLX, g.sThumbLY, kLeftThumbDeadzone, lx, ly);
    apply_radial_deadzone(g.sThumbRX, g.sThumbRY, kRightThumbDeadzone, rx, ry);

    const bool ltNow = m_prevLt ? (g.bLeftTrigger >= kTriggerReleaseThreshold) : (g.bLeftTrigger > kTriggerPressThreshold);
    const bool rtNow = m_prevRt ? (g.bRightTrigger >= kTriggerReleaseThreshold) : (g.bRightTrigger > kTriggerPressThreshold);
    m_prevLt = ltNow;
    m_prevRt = rtNow;

    auto set_btn = [&](PadButton b, bool down) {
        out.down[static_cast<size_t>(b)] = down;
    };
    set_btn(PadButton::DPadUp, (g.wButtons & kXBtnDPadUp) != 0);
    set_btn(PadButton::DPadDown, (g.wButtons & kXBtnDPadDown) != 0);
    set_btn(PadButton::DPadLeft, (g.wButtons & kXBtnDPadLeft) != 0);
    set_btn(PadButton::DPadRight, (g.wButtons & kXBtnDPadRight) != 0);
    set_btn(PadButton::LStickUp, ly > 0.45f);
    set_btn(PadButton::LStickDown, ly < -0.45f);
    set_btn(PadButton::LStickLeft, lx < -0.45f);
    set_btn(PadButton::LStickRight, lx > 0.45f);
    set_btn(PadButton::A, (g.wButtons & kXBtnA) != 0);
    set_btn(PadButton::B, (g.wButtons & kXBtnB) != 0);
    set_btn(PadButton::X, (g.wButtons & kXBtnX) != 0);
    set_btn(PadButton::Y, (g.wButtons & kXBtnY) != 0);
    set_btn(PadButton::LB, (g.wButtons & kXBtnLB) != 0);
    set_btn(PadButton::RB, (g.wButtons & kXBtnRB) != 0);
    set_btn(PadButton::LT, ltNow);
    set_btn(PadButton::RT, rtNow);
    set_btn(PadButton::Back, (g.wButtons & kXBtnBack) != 0);
    set_btn(PadButton::Start, (g.wButtons & kXBtnStart) != 0);
    set_btn(PadButton::LThumb, (g.wButtons & kXBtnLThumb) != 0);
    set_btn(PadButton::RThumb, (g.wButtons & kXBtnRThumb) != 0);

    const bool startDown = out.down[static_cast<size_t>(PadButton::Start)];
    const bool backDown = out.down[static_cast<size_t>(PadButton::Back)];
    const bool chordNow = startDown && backDown;
    if (chordNow && !m_prevChord) {
        out.toggleMenuChord = true;
        push_nav(out, PadNavEvent::ToggleMenu);
        m_chordSuppressActive = true;
    } else if (!startDown && !backDown) {
        m_chordSuppressActive = false;
    }
    m_prevChord = chordNow;

    for (size_t b = 1; b < static_cast<size_t>(PadButton::Count); ++b) {
        out.pressed[b] = out.down[b] && !m_prevDown[b];
        out.released[b] = !out.down[b] && m_prevDown[b];
        if (!m_chordSuppressActive && out.pressed[b] && out.firstCaptureButton == PadButton::None) {
            out.firstCaptureButton = static_cast<PadButton>(b);
        }
        m_prevDown[b] = out.down[b];
    }

    if (m_chordSuppressActive) {
        // Prevent Start+Back from leaking button presses into gameplay or capture slots.
        out.down.fill(false);
        out.pressed.fill(false);
        out.firstCaptureButton = PadButton::None;
    }

    // Smooth cubic Right-Stick virtual cursor curve.
    const float clampedDt = std::clamp(dtSec, 0.0f, 0.1f);
    const float rMag = std::clamp(std::sqrt(rx * rx + ry * ry), 0.0f, 1.0f);
    if (rMag > 0.0f && clampedDt > 0.0f) {
        const float speed = kCursorMaxSpeedPxPerSec * rMag * rMag * rMag;
        m_cursorAccumX += (rx / rMag) * speed * clampedDt;
        m_cursorAccumY += (-ry / rMag) * speed * clampedDt;
        const float stepX = std::trunc(m_cursorAccumX);
        const float stepY = std::trunc(m_cursorAccumY);
        m_cursorAccumX -= stepX;
        m_cursorAccumY -= stepY;
        out.cursorDx = stepX;
        out.cursorDy = stepY;
    } else {
        m_cursorAccumX = 0.0f;
        m_cursorAccumY = 0.0f;
    }

    // Menu navigation events with repeat on held D-Pad / L-Stick.
    if (menuOpen && !m_chordSuppressActive) {
        const bool upDown = out.down[static_cast<size_t>(PadButton::DPadUp)] || out.down[static_cast<size_t>(PadButton::LStickUp)];
        const bool downDown = out.down[static_cast<size_t>(PadButton::DPadDown)] || out.down[static_cast<size_t>(PadButton::LStickDown)];
        const bool leftDown = out.down[static_cast<size_t>(PadButton::DPadLeft)] || out.down[static_cast<size_t>(PadButton::LStickLeft)];
        const bool rightDown = out.down[static_cast<size_t>(PadButton::DPadRight)] || out.down[static_cast<size_t>(PadButton::LStickRight)];
        PadNavEvent curDir = PadNavEvent::None;
        if (upDown) curDir = PadNavEvent::Up;
        else if (downDown) curDir = PadNavEvent::Down;
        else if (leftDown) curDir = PadNavEvent::Left;
        else if (rightDown) curDir = PadNavEvent::Right;

        if (curDir != PadNavEvent::None) {
            if (curDir != m_navRepeatDir) {
                push_nav(out, curDir);
                m_navRepeatDir = curDir;
                m_navRepeatMs = nowMs + 380u;
            } else if (nowMs >= m_navRepeatMs) {
                push_nav(out, curDir);
                m_navRepeatMs = nowMs + 95u;
            }
        } else {
            m_navRepeatDir = PadNavEvent::None;
        }

        if (out.pressed[static_cast<size_t>(PadButton::LB)]) push_nav(out, PadNavEvent::PrevTab);
        if (out.pressed[static_cast<size_t>(PadButton::RB)]) push_nav(out, PadNavEvent::NextTab);
        if (out.pressed[static_cast<size_t>(PadButton::A)]) push_nav(out, PadNavEvent::Confirm);
        if (out.pressed[static_cast<size_t>(PadButton::X)]) push_nav(out, PadNavEvent::Clear);
        if (out.pressed[static_cast<size_t>(PadButton::B)]) push_nav(out, PadNavEvent::Cancel);
    } else {
        m_navRepeatDir = PadNavEvent::None;
    }

    return out;
}

} // namespace smzz
