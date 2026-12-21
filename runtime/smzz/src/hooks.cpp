#include "hooks.h"

#include "config.h"
#include "d3d11_presenter.h"
#include "hd_2d.h"
#include "iat_hook.h"
#include "input_mapper.h"
#include "l10n_hook.h"
#include "overlay_menu.h"
#include "pixel_math.h"
#include "runtime_util.h"
#include "widescreen_patch.h"

#include <mmsystem.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace smzz {
namespace {

struct BinkVgaWriteSite {
    uint32_t rva;
    uint8_t size;
    uint8_t expected[14];
};

// RAD binkw32.dll v3.0.0.0 (timestamp 0x3706cca4) leaked 6 Hercules/MDA monochrome debug spinner writes
// to hard-coded address 0x000B0000 inside async I/O spin-wait loops (0x13B3 crashes Win11 with 0xC0000005).
const BinkVgaWriteSite kBinkVgaDebugSites[] = {
    {0x114Du, 12u, {0xA0u, 0x00u, 0x00u, 0x0Bu, 0x00u, 0xFEu, 0xC0u, 0xA2u, 0x00u, 0x00u, 0x0Bu, 0x00u}},
    {0x1242u, 14u, {0x8Au, 0x0Du, 0x00u, 0x00u, 0x0Bu, 0x00u, 0xFEu, 0xC1u, 0x88u, 0x0Du, 0x00u, 0x00u, 0x0Bu, 0x00u}},
    {0x13B3u, 14u, {0x8Au, 0x0Du, 0x00u, 0x00u, 0x0Bu, 0x00u, 0xFEu, 0xC1u, 0x88u, 0x0Du, 0x00u, 0x00u, 0x0Bu, 0x00u}},
    {0x14CBu, 12u, {0xA0u, 0x00u, 0x00u, 0x0Bu, 0x00u, 0xFEu, 0xC0u, 0xA2u, 0x00u, 0x00u, 0x0Bu, 0x00u}},
    {0x153Bu, 12u, {0xA0u, 0x00u, 0x00u, 0x0Bu, 0x00u, 0xFEu, 0xC0u, 0xA2u, 0x00u, 0x00u, 0x0Bu, 0x00u}},
    {0x15CBu, 12u, {0xA0u, 0x00u, 0x00u, 0x0Bu, 0x00u, 0xFEu, 0xC0u, 0xA2u, 0x00u, 0x00u, 0x0Bu, 0x00u}},
};

constexpr uintptr_t kVirtualRegHandleVal = 0x534D5A5Au; // 'SMZZ'
HKEY virtual_reg_handle() {
    return reinterpret_cast<HKEY>(kVirtualRegHandleVal);
}

RuntimeConfig g_cfg{};
HMODULE g_mainExe = nullptr;
std::string g_exeDirA;
std::wstring g_iniPathW;
std::once_flag g_configOnce;

// Immortal heap-allocated presenter so CRT atexit never joins threads or releases D3D11 COM under Loader Lock.
std::atomic<D3D11Presenter*> g_presenter{nullptr};
std::atomic<bool> g_presenterActive{false};
std::atomic<bool> g_widescreenApplied{false};
std::atomic<bool> g_l10nApplied{false};
std::atomic<bool> g_hd2dApplied{false};
bool g_exeStringsApplied = false;
FmvSubtitleCatalog g_fmvSubtitles;
OverlayMenu g_overlayMenu;
HWND g_gameHwnd = nullptr;
WNDPROC g_origWndProc = nullptr;
std::atomic<int> g_baseEngineScaleX{2};
std::atomic<int> g_baseEngineScaleY{2};
std::atomic<int> g_activeEngineClientW{640};
std::atomic<int> g_activeEngineClientH{400};
std::atomic<int> g_activeCropX{0};
bool g_isBorderless = false;
bool g_iniSavePending = false;
WPARAM g_swallowNextKeyUpVk = 0;
bool g_swallowNextLButtonUp = false;
bool g_swallowNextRButtonUp = false;
constexpr UINT_PTR kGamepadTimerId = 0x544A01u;
XInputGamepad g_gamepad;
std::mutex g_gamepadMutex;
uint64_t g_lastPadPollMs = 0u;
std::atomic<int> g_virtualCursorClientX{960};
std::atomic<int> g_virtualCursorClientY{540};
std::atomic<int> g_virtualCursorEngX{320};
std::atomic<int> g_virtualCursorEngY{200};
std::array<bool, kMaxControlActions> g_prevPadActionDown{};
thread_local bool g_inInputSynth = false;
WINDOWPLACEMENT g_savedPlacement{sizeof(WINDOWPLACEMENT)};
std::vector<uint8_t> g_rgbaScratch;

std::mutex g_binkMutex;
std::vector<VirtualBinkBuffer*> g_virtualBinkBuffers;
std::vector<uint8_t> g_qaSeekSeedPixels;
uint32_t g_qaSeekSeedWidth = 0u;
uint32_t g_qaSeekSeedHeight = 0u;
uint32_t g_qaSeekSeedPitch = 0u;
std::atomic<uint64_t> g_lastBinkBlitTickMs{0};
std::atomic<bool> g_qaMovieRedirected{false};
std::atomic<bool> g_binkSoundDisabled{false};
void* g_activeBinkHandle = nullptr;
std::string g_activeBinkMovie;
int g_binkFallbackFrame = 0;

bool verify_bink_pe_sites(const uint8_t* image, size_t imageSize) {
    if (!image || imageSize < sizeof(IMAGE_DOS_HEADER)) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) return false;
    const size_t ntOff = static_cast<size_t>(dos->e_lfanew);
    if (ntOff + sizeof(IMAGE_NT_HEADERS32) > imageSize) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(image + ntOff);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) return false;
    for (const auto& site : kBinkVgaDebugSites) {
        if (static_cast<size_t>(site.rva) + site.size > imageSize) return false;
        if (std::memcmp(image + site.rva, site.expected, site.size) != 0) return false;
    }
    return true;
}

bool read_smzz_canvas_ptr_seh(HMODULE mainExe, const void*& outCanvas) {
    outCanvas = nullptr;
    if (!mainExe) return false;
    const bool ok = run_seh([&] {
        const auto* base = reinterpret_cast<const uint8_t*>(mainExe);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) return;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage <= 0x0018F390u) return;
        const uint32_t appPtr = *reinterpret_cast<const uint32_t*>(base + 0x0018F38Cu);
        if (!appPtr) return;
        const uint32_t canvasPtr = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(appPtr) + 0x284u);
        if (!canvasPtr) return;
        outCanvas = reinterpret_cast<const void*>(static_cast<uintptr_t>(canvasPtr));
    });
    if (!ok) {
        outCanvas = nullptr;
        return false;
    }
    return outCanvas != nullptr;
}

int read_active_bink_frame_locked() {
    ++g_binkFallbackFrame;
    if (!g_activeBinkHandle) return g_binkFallbackFrame;
    int frameOut = g_binkFallbackFrame;
    run_seh([&] {
        // Verified from CBinkPlayer @ 0x00403925..0x0040392E: +0x10 = Frames, +0x14 = FrameNum (1-based)
        const auto* raw = static_cast<const uint8_t*>(g_activeBinkHandle);
        const uint32_t totalFrames = *reinterpret_cast<const uint32_t*>(raw + 0x10u);
        const uint32_t frameNum = *reinterpret_cast<const uint32_t*>(raw + 0x14u);
        if (frameNum > 0u && totalFrames > 0u && frameNum <= totalFrames + 4u) {
            frameOut = static_cast<int>(frameNum);
        }
    });
    return frameOut;
}

bool is_bink_actively_blitting() {
    const uint64_t lastMs = g_lastBinkBlitTickMs.load(std::memory_order_acquire);
    if (lastMs == 0u) return false;
    const uint64_t nowMs = GetTickCount64();
    return nowMs >= lastMs && (nowMs - lastMs) < 150u;
}

bool is_virtual_bink_buffer(void* ptr) {
    if (!ptr) return false;
    std::lock_guard<std::mutex> lk(g_binkMutex);
    return std::find(g_virtualBinkBuffers.begin(), g_virtualBinkBuffers.end(), ptr) != g_virtualBinkBuffers.end();
}

D3D11Presenter& get_presenter() {
    D3D11Presenter* p = g_presenter.load(std::memory_order_acquire);
    if (!p) {
        auto* created = new D3D11Presenter();
        if (g_presenter.compare_exchange_strong(p, created, std::memory_order_acq_rel)) {
            p = created;
        } else {
            delete created;
        }
    }
    return *p;
}

// Original Win32 API pointers
using FnGetDriveTypeA = UINT(WINAPI*)(LPCSTR);
using FnGetVolumeInformationA = BOOL(WINAPI*)(LPCSTR, LPSTR, DWORD, LPDWORD, LPDWORD, LPDWORD, LPSTR, DWORD);
using FnCreateFileA = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using FnGetFileAttributesA = DWORD(WINAPI*)(LPCSTR);
using FnOpenFile = HFILE(WINAPI*)(LPCSTR, LPOFSTRUCT, UINT);
using FnRegOpenKeyExA = LSTATUS(WINAPI*)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
using FnRegQueryValueExA = LSTATUS(WINAPI*)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
using FnRegCloseKey = LSTATUS(WINAPI*)(HKEY);
using FnRegisterClassA = ATOM(WINAPI*)(const WNDCLASSA*);
using FnDefWindowProcA = LRESULT(WINAPI*)(HWND, UINT, WPARAM, LPARAM);
using FnAdjustWindowRect = BOOL(WINAPI*)(LPRECT, DWORD, BOOL);
using FnCreateWindowExA = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using FnShowWindow = BOOL(WINAPI*)(HWND, int);
using FnSetFocus = HWND(WINAPI*)(HWND);
using FnMessageBoxA = int(WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);
using FnGetClientRect = BOOL(WINAPI*)(HWND, LPRECT);
using FnInvalidateRect = BOOL(WINAPI*)(HWND, const RECT*, BOOL);
using FnGetAsyncKeyState = SHORT(WINAPI*)(int);
using FnGetKeyState = SHORT(WINAPI*)(int);
using FnStretchDIBits = int(WINAPI*)(HDC, int, int, int, int, int, int, int, int, const void*, const BITMAPINFO*, UINT, DWORD);

// Original Bink / Audio API pointers (exact x86 __stdcall stack cleanup matching @N imports)
using FnBinkBufferOpen = void*(WINAPI*)(HWND, uint32_t, uint32_t, uint32_t);
using FnBinkBufferClose = void(WINAPI*)(void*);
using FnBinkBufferLock = int32_t(WINAPI*)(void*);
using FnBinkBufferUnlock = int32_t(WINAPI*)(void*);
using FnBinkBufferBlit = void(WINAPI*)(void*, const void*, uint32_t);
using FnBinkBufferSetOffset = int32_t(WINAPI*)(void*, int32_t, int32_t);
using FnBinkBufferCheckWinPos = int32_t(WINAPI*)(void*, int32_t*, int32_t*);
using FnBinkSetSoundSystem = int32_t(WINAPI*)(void*, uint32_t);
using FnBinkOpen = void*(WINAPI*)(const char*, uint32_t);
using FnBinkClose = void(WINAPI*)(void*);
using FnBinkWait = int32_t(WINAPI*)(void*);
using FnAilStartStream = void(WINAPI*)(void*);
using FnAilStartSample = void(WINAPI*)(void*);

FnGetDriveTypeA g_origGetDriveTypeA = nullptr;
FnGetVolumeInformationA g_origGetVolumeInformationA = nullptr;
FnCreateFileA g_origCreateFileA = nullptr;
FnGetFileAttributesA g_origGetFileAttributesA = nullptr;
FnOpenFile g_origOpenFile = nullptr;
FnRegOpenKeyExA g_origRegOpenKeyExA = nullptr;
FnRegQueryValueExA g_origRegQueryValueExA = nullptr;
FnRegCloseKey g_origRegCloseKey = nullptr;
FnRegisterClassA g_origRegisterClassA = nullptr;
FnDefWindowProcA g_origDefWindowProcA = nullptr;
FnAdjustWindowRect g_origAdjustWindowRect = nullptr;
FnCreateWindowExA g_origCreateWindowExA = nullptr;
FnShowWindow g_origShowWindow = nullptr;
FnSetFocus g_origSetFocus = nullptr;
FnMessageBoxA g_origMessageBoxA = nullptr;
FnGetClientRect g_origGetClientRect = nullptr;
FnInvalidateRect g_origInvalidateRect = nullptr;
FnGetAsyncKeyState g_origGetAsyncKeyState = nullptr;
FnGetKeyState g_origGetKeyState = nullptr;
FnStretchDIBits g_origStretchDIBits = nullptr;

FnBinkBufferOpen g_origBinkBufferOpen = nullptr;
FnBinkBufferClose g_origBinkBufferClose = nullptr;
FnBinkBufferLock g_origBinkBufferLock = nullptr;
FnBinkBufferUnlock g_origBinkBufferUnlock = nullptr;
FnBinkBufferBlit g_origBinkBufferBlit = nullptr;
FnBinkBufferSetOffset g_origBinkBufferSetOffset = nullptr;
FnBinkBufferCheckWinPos g_origBinkBufferCheckWinPos = nullptr;
FnBinkSetSoundSystem g_origBinkSetSoundSystem = nullptr;
FnBinkOpen g_origBinkOpen = nullptr;
FnBinkClose g_origBinkClose = nullptr;
FnBinkWait g_origBinkWait = nullptr;
std::atomic<bool> g_qaMovieReachedTarget{false};
FnAilStartStream g_origAilStartStream = nullptr;
FnAilStartSample g_origAilStartSample = nullptr;

void ensure_config_loaded() {
    std::call_once(g_configOnce, [] {
        const wchar_t* cmdLine = GetCommandLineW();
        g_cfg = load_runtime_config(g_iniPathW, cmdLine ? std::wstring(cmdLine) : std::wstring{});
        if (!g_exeDirA.empty()) {
            RuntimeLogger::instance().set_log_path(utf8_to_wstring(g_exeDirA + "\\smzz_runtime.log"));
            RuntimeLogger::instance().install_crash_logger();
        }
        RuntimeLogger::instance().logf(
            "Config loaded: %dx%d crt=%s motion_interp=%d hz=%d start_borderless=%d borderless=%d widescreen=%d hd_2d=%d lang=%s headless=%d",
            g_cfg.windowWidth, g_cfg.windowHeight, crt_mode_name(g_cfg.crtMode),
            g_cfg.motionInterp ? 1 : 0, g_cfg.targetPresentHz,
            g_cfg.startBorderless ? 1 : 0, (g_cfg.borderlessWindow || g_cfg.fullscreen) ? 1 : 0,
            g_cfg.widescreen ? 1 : 0, g_cfg.hd2d ? 1 : 0, g_cfg.lang.c_str(), g_cfg.headless ? 1 : 0);
    });
}

bool matches_virtual_cd_root(LPCSTR rootPath) {
    if (!rootPath || rootPath[0] == '\0' || rootPath[1] != ':') return false;
    const char drv = static_cast<char>(std::toupper(static_cast<unsigned char>(rootPath[0])));
    return drv == g_cfg.virtualCdDrive;
}

void get_output_size(HWND hwnd, int& outW, int& outH) {
    if (!g_cfg.headless && hwnd) {
        RECT rc{};
        if (GetClientRect(hwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
            outW = rc.right - rc.left;
            outH = rc.bottom - rc.top;
            return;
        }
    }
    outW = std::max(640, g_cfg.windowWidth);
    outH = std::max(400, g_cfg.windowHeight);
}

void refresh_overlay_presenter(HWND hwnd) {
    if (!g_presenterActive.load(std::memory_order_acquire)) return;
    int outW = 1920, outH = 1080;
    get_output_size(hwnd, outW, outH);
    get_presenter().update_overlay_menu(g_overlayMenu, outW, outH);
}

void update_smzz_window_title(HWND hwnd) {
    if (g_cfg.headless || !hwnd) return;
    const wchar_t* titleW = L"\u5929\u5730\u52AB\uFF1A\u795E\u9B54\u81F3\u5C0A\u50B3";
    if (g_cfg.lang == "en") {
        titleW = !localized_window_title_utf16().empty()
                     ? localized_window_title_utf16().c_str()
                     : L"Tiandi Jie: Shenmo Zhizun Zhuan";
    }
    SetWindowTextW(hwnd, titleW);
}

void flush_ini_save() {
    if (g_iniSavePending && !g_cfg.headless) {
        save_runtime_config_ini(g_iniPathW, g_cfg);
        g_iniSavePending = false;
    }
}

void on_overlay_closed(HWND hwnd) {
    if (hwnd && GetCapture() == hwnd) {
        ReleaseCapture();
    }
    flush_ini_save();
    refresh_overlay_presenter(hwnd);
    if (!g_cfg.headless) {
        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
    }
}

void sync_after_hotkey(HWND hwnd, bool persistIni = true) {
    g_overlayMenu.sync_from_config(g_cfg);
    refresh_overlay_presenter(hwnd);
    if (persistIni && !g_cfg.headless) {
        save_runtime_config_ini(g_iniPathW, g_cfg);
        g_iniSavePending = false;
    }
}

void sync_from_overlay(HWND hwnd, const OverlayChangeFlags& ch, bool deferDiskSave = false) {
    if (!ch.anyChanged) return;
    g_overlayMenu.apply_to_config(g_cfg);
    if (ch.windowLayoutChanged && !g_cfg.headless && hwnd) {
        apply_window_mode(hwnd, g_cfg, g_savedPlacement, g_isBorderless, ch.windowSizeChanged);
    }
    if (ch.displayChanged && g_presenterActive.load(std::memory_order_acquire)) {
        auto& pres = get_presenter();
        pres.set_vsync(g_cfg.vsync);
        pres.set_target_present_hz(g_cfg.targetPresentHz);
        pres.set_motion_interp(g_cfg.motionInterp);
        pres.set_hd2d_enabled(g_cfg.hd2d);
        pres.set_fmv_subtitles_enabled(g_cfg.fmvSubtitles);
    }
    if (ch.crtChanged && g_presenterActive.load(std::memory_order_acquire)) {
        auto& pres = get_presenter();
        pres.set_crt_mode(g_cfg.crtMode);
        pres.set_crt_params(
            g_cfg.scanlineStrength, g_cfg.maskStrength, g_cfg.bloomStrength,
            g_cfg.crtSharpness, g_cfg.crtCurvature, g_cfg.crtBrightness);
    }
    if (ch.sceneCfgChanged) {
        set_widescreen_enabled(g_cfg.widescreen);
        set_active_vwf_enabled(g_cfg.vwf && g_cfg.lang == "en");
    }
    if (ch.languageChanged) {
        const bool enableEn = (g_cfg.lang == "en");
        if (enableEn && !g_exeStringsApplied && g_mainExe && !g_exeDirA.empty()) {
            std::string l10nErr;
            if (apply_smzz_win2_exe_strings_from_file(g_mainExe, g_exeDirA + "\\en\\smzz_exe_strings.json", &l10nErr)) {
                g_exeStringsApplied = true;
            }
        }
        if (g_exeStringsApplied) {
            set_smzz_win2_exe_strings_enabled(enableEn);
        }
        set_smzz_chatur_decimal_enabled(g_mainExe, enableEn);
        set_active_vwf_enabled(g_cfg.vwf && enableEn);
        update_smzz_window_title(hwnd);
    }
    refresh_overlay_presenter(hwnd);
    if (!g_cfg.headless) {
        if (deferDiskSave) {
            g_iniSavePending = true;
        } else {
            save_runtime_config_ini(g_iniPathW, g_cfg);
            g_iniSavePending = false;
        }
    }
}

void toggle_borderless_window(HWND hwnd) {
    if (!hwnd || g_cfg.headless) return;
    g_cfg.borderlessWindow = !g_cfg.borderlessWindow;
    g_cfg.fullscreen = g_cfg.borderlessWindow;
    apply_window_mode(hwnd, g_cfg, g_savedPlacement, g_isBorderless, false);
    sync_after_hotkey(hwnd);
    RuntimeLogger::instance().logf(
        "Hotkey F11: borderless_window=%d fit=%s",
        g_cfg.borderlessWindow ? 1 : 0,
        g_cfg.borderlessFitMonitor ? "monitor" : "window");
}

void emit_synth_engine_input(HWND hwnd, UINT keyMsg, uint16_t targetVk, LPARAM origLParam) {
    if (!hwnd || !g_origWndProc || targetVk == 0) return;
    const bool prev = g_inInputSynth;
    g_inInputSynth = true;
    const bool isDown = (keyMsg == WM_KEYDOWN || keyMsg == WM_SYSKEYDOWN);
    if (targetVk == VK_LBUTTON || targetVk == VK_RBUTTON || targetVk == VK_MBUTTON) {
        const LPARAM engLp = MAKELPARAM(
            g_virtualCursorEngX.load(std::memory_order_relaxed),
            g_virtualCursorEngY.load(std::memory_order_relaxed));
        UINT mMsg = WM_LBUTTONDOWN;
        WPARAM mWp = isDown ? MK_LBUTTON : 0;
        if (targetVk == VK_LBUTTON) mMsg = isDown ? WM_LBUTTONDOWN : WM_LBUTTONUP;
        else if (targetVk == VK_RBUTTON) { mMsg = isDown ? WM_RBUTTONDOWN : WM_RBUTTONUP; mWp = isDown ? MK_RBUTTON : 0; }
        else { mMsg = isDown ? WM_MBUTTONDOWN : WM_MBUTTONUP; mWp = isDown ? MK_MBUTTON : 0; }
        CallWindowProcW(g_origWndProc, hwnd, mMsg, mWp, engLp);
    } else {
        CallWindowProcW(g_origWndProc, hwnd, keyMsg, targetVk, origLParam);
    }
    g_inInputSynth = prev;
}

bool raw_smzz_key_down_with(int vk, SHORT(WINAPI* fn)(int), SHORT(WINAPI* fallback)(int)) {
    if (vk <= 0 || vk >= 256 || g_cfg.headless) return false;
    auto call = fn ? fn : fallback;
    const SHORT st = call(vk);
    if ((st & static_cast<SHORT>(0x8000)) != 0) return true;
    if (vk == VK_CONTROL) {
        return (call(VK_LCONTROL) & static_cast<SHORT>(0x8000)) != 0 ||
               (call(VK_RCONTROL) & static_cast<SHORT>(0x8000)) != 0;
    }
    if (vk == VK_SHIFT) {
        return (call(VK_LSHIFT) & static_cast<SHORT>(0x8000)) != 0 ||
               (call(VK_RSHIFT) & static_cast<SHORT>(0x8000)) != 0;
    }
    if (vk == VK_MENU) {
        return (call(VK_LMENU) & static_cast<SHORT>(0x8000)) != 0 ||
               (call(VK_RMENU) & static_cast<SHORT>(0x8000)) != 0;
    }
    return false;
}

bool raw_smzz_async_key_down(int vk, void*) {
    return raw_smzz_key_down_with(vk, g_origGetAsyncKeyState, GetAsyncKeyState);
}

bool raw_smzz_sync_key_down(int vk, void*) {
    return raw_smzz_key_down_with(vk, g_origGetKeyState, GetKeyState);
}

void release_active_pad_actions(HWND hwnd) {
    size_t actCnt = 0;
    const ActionDef* defs = get_action_defs(actCnt);
    const size_t limit = std::min(actCnt, kMaxControlActions);
    for (size_t i = 0; i < limit; ++i) {
        if (g_prevPadActionDown[i]) {
            g_prevPadActionDown[i] = false;
            emit_synth_engine_input(hwnd, WM_KEYUP, defs[i].origVk, 0);
        }
    }
}

std::array<bool, static_cast<size_t>(PadButton::Count)> copy_gamepad_down_state() {
    std::lock_guard<std::mutex> lk(g_gamepadMutex);
    return g_gamepad.down_state();
}

void poll_gamepad_pump(HWND hwnd, bool forcePoll) {
    if (g_cfg.headless || !g_presenterActive.load(std::memory_order_acquire)) return;
    XInputPollOutput out{};
    {
        std::lock_guard<std::mutex> lk(g_gamepadMutex);
        const uint64_t nowMs = GetTickCount64();
        if (!forcePoll && g_lastPadPollMs != 0u && (nowMs - g_lastPadPollMs) < 4u) {
            return;
        }
        const float dtSec = (g_lastPadPollMs == 0u || nowMs <= g_lastPadPollMs)
                                ? 0.016f
                                : static_cast<float>(nowMs - g_lastPadPollMs) / 1000.0f;
        g_lastPadPollMs = nowMs;
        out = g_gamepad.poll(nowMs, dtSec, g_overlayMenu.is_open());
    }

    const uint64_t prevGen = g_overlayMenu.generation();
    const bool statusChanged = g_overlayMenu.set_gamepad_status(out.connected, out.activeSlot);

    if (out.toggleMenuChord) {
        const bool wasOpen = g_overlayMenu.is_open();
        if (!wasOpen) g_overlayMenu.sync_from_config(g_cfg);
        g_overlayMenu.toggle_open();
        if (g_overlayMenu.is_open()) {
            release_active_pad_actions(hwnd);
            refresh_overlay_presenter(hwnd);
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
        } else {
            on_overlay_closed(hwnd);
        }
        return;
    }

    if (g_overlayMenu.is_open()) {
        OverlayChangeFlags ch{};
        bool dirtyUi = statusChanged || (g_overlayMenu.generation() != prevGen);
        if (out.cursorDx != 0.0f || out.cursorDy != 0.0f) {
            int outW = 1920, outH = 1080;
            if (hwnd) {
                RECT rc{};
                if (GetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
                    outW = rc.right - rc.left;
                    outH = rc.bottom - rc.top;
                }
            }
            const int nx = std::clamp(g_virtualCursorClientX.load(std::memory_order_relaxed) + static_cast<int>(out.cursorDx), 0, std::max(0, outW - 1));
            const int ny = std::clamp(g_virtualCursorClientY.load(std::memory_order_relaxed) + static_cast<int>(out.cursorDy), 0, std::max(0, outH - 1));
            g_virtualCursorClientX.store(nx, std::memory_order_relaxed);
            g_virtualCursorClientY.store(ny, std::memory_order_relaxed);
            g_overlayMenu.on_mouse_move(nx, ny, ch);
            dirtyUi = true;
        }
        if (g_overlayMenu.is_capturing_pad() && out.firstCaptureButton != PadButton::None) {
            g_overlayMenu.on_pad_button_pressed(out.firstCaptureButton, ch);
            dirtyUi = true;
        } else {
            for (size_t i = 0; i < out.navCount; ++i) {
                g_overlayMenu.on_pad_nav(out.navEvents[i], ch);
                dirtyUi = true;
            }
        }
        if (ch.anyChanged) {
            sync_from_overlay(hwnd, ch, false);
        } else if (!g_overlayMenu.is_open()) {
            on_overlay_closed(hwnd);
        } else if (dirtyUi) {
            refresh_overlay_presenter(hwnd);
        }
        release_active_pad_actions(hwnd);
        return;
    }

    if (out.cursorDx != 0.0f || out.cursorDy != 0.0f) {
        int outW = 1920, outH = 1080;
        if (hwnd) {
            RECT rc{};
            if (GetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
                outW = rc.right - rc.left;
                outH = rc.bottom - rc.top;
            }
        }
        const int nx = std::clamp(g_virtualCursorClientX.load(std::memory_order_relaxed) + static_cast<int>(out.cursorDx), 0, std::max(0, outW - 1));
        const int ny = std::clamp(g_virtualCursorClientY.load(std::memory_order_relaxed) + static_cast<int>(out.cursorDy), 0, std::max(0, outH - 1));
        g_virtualCursorClientX.store(nx, std::memory_order_relaxed);
        g_virtualCursorClientY.store(ny, std::memory_order_relaxed);
        Point2i pt = remap_mouse_to_engine(
            nx, ny, get_presenter().active_viewport(),
            g_activeEngineClientW.load(std::memory_order_acquire),
            g_activeEngineClientH.load(std::memory_order_acquire));
        const int cropX = g_activeCropX.load(std::memory_order_acquire);
        const int scaleX = g_baseEngineScaleX.load(std::memory_order_relaxed);
        pt.x += cropX * scaleX;
        g_virtualCursorEngX.store(pt.x, std::memory_order_relaxed);
        g_virtualCursorEngY.store(pt.y, std::memory_order_relaxed);
        if (hwnd && g_origWndProc) {
            const bool prev = g_inInputSynth;
            g_inInputSynth = true;
            CallWindowProcW(g_origWndProc, hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(pt.x, pt.y));
            g_inInputSynth = prev;
        }
    }

    size_t actCnt = 0;
    const ActionDef* defs = get_action_defs(actCnt);
    const size_t limit = std::min(actCnt, g_cfg.controls.count);
    for (size_t i = 0; i < limit; ++i) {
        const auto& ab = g_cfg.controls.slots[i];
        const bool nowDown =
            (ab.pads[0] != PadButton::None && out.down[static_cast<size_t>(ab.pads[0])]) ||
            (ab.pads[1] != PadButton::None && out.down[static_cast<size_t>(ab.pads[1])]);
        const bool wasDown = g_prevPadActionDown[i];
        g_prevPadActionDown[i] = nowDown;
        if (nowDown != wasDown) {
            emit_synth_engine_input(hwnd, nowDown ? WM_KEYDOWN : WM_KEYUP, defs[i].origVk, 0);
        }
    }
}

LRESULT CALLBACK Hook_WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_inInputSynth) {
        return g_origWndProc ? CallWindowProcW(g_origWndProc, hwnd, msg, wParam, lParam)
                             : DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    switch (msg) {
        case WM_TIMER:
            if (wParam == kGamepadTimerId) {
                poll_gamepad_pump(hwnd, true);
                return 0;
            }
            break;

        case WM_ERASEBKGND:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                return 1;
            }
            break;

        case WM_SETCURSOR:
            if (g_presenterActive.load(std::memory_order_acquire) &&
                g_overlayMenu.is_open() &&
                LOWORD(lParam) == HTCLIENT &&
                !g_cfg.headless) {
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
                return TRUE;
            }
            break;

        case WM_KILLFOCUS:
            release_active_pad_actions(hwnd);
            if (g_overlayMenu.is_open()) {
                g_overlayMenu.set_open(false);
                on_overlay_closed(hwnd);
            }
            break;

        case WM_SIZE:
            if (g_presenterActive.load(std::memory_order_acquire) && wParam != SIZE_MINIMIZED) {
                const int w = LOWORD(lParam);
                const int h = HIWORD(lParam);
                if (w > 0 && h > 0) {
                    get_presenter().resize(w, h);
                    if (g_overlayMenu.is_open()) {
                        get_presenter().update_overlay_menu(g_overlayMenu, w, h);
                    }
                }
            }
            break;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                const bool isSys = (msg == WM_SYSKEYDOWN);
                if (isSys && wParam == VK_F4 && !(g_overlayMenu.is_open() && g_overlayMenu.is_capturing())) {
                    break;
                }
                const bool nonRepeat = (lParam & (1 << 30)) == 0;
                const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (g_overlayMenu.is_open() && g_overlayMenu.is_capturing()) {
                    if (nonRepeat) {
                        OverlayChangeFlags ch{};
                        g_overlayMenu.on_key_down(wParam, shiftHeld, ch);
                        if (ch.anyChanged) {
                            sync_from_overlay(hwnd, ch, false);
                        } else {
                            refresh_overlay_presenter(hwnd);
                        }
                    }
                    return 0;
                }
                if (!isSys && (wParam == VK_F1 || wParam == VK_HOME) && nonRepeat) {
                    const bool wasOpen = g_overlayMenu.is_open();
                    if (!wasOpen) {
                        g_overlayMenu.sync_from_config(g_cfg);
                    }
                    g_overlayMenu.toggle_open();
                    if (g_overlayMenu.is_open()) {
                        release_active_pad_actions(hwnd);
                        refresh_overlay_presenter(hwnd);
                        if (!g_cfg.headless) {
                            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
                        }
                    } else {
                        g_swallowNextKeyUpVk = wParam;
                        on_overlay_closed(hwnd);
                    }
                    return 0;
                }
                if (!isSys && wParam == VK_F11 && nonRepeat) {
                    toggle_borderless_window(hwnd);
                    return 0;
                }
                if (!isSys && wParam == VK_F9 && nonRepeat) {
                    const CrtMode m = get_presenter().cycle_crt_mode();
                    g_cfg.crtMode = m;
                    sync_after_hotkey(hwnd);
                    RuntimeLogger::instance().logf("Hotkey F9: crt_mode=%s", crt_mode_name(m));
                    return 0;
                }
                if (!isSys && wParam == VK_F8 && nonRepeat) {
                    g_cfg.motionInterp = !g_cfg.motionInterp;
                    get_presenter().set_motion_interp(g_cfg.motionInterp);
                    sync_after_hotkey(hwnd);
                    RuntimeLogger::instance().logf("Hotkey F8: motion_interp=%d", g_cfg.motionInterp ? 1 : 0);
                    return 0;
                }
                if (g_overlayMenu.is_open()) {
                    OverlayChangeFlags ch{};
                    g_overlayMenu.on_key_down(wParam, shiftHeld, ch);
                    if (ch.anyChanged) {
                        sync_from_overlay(hwnd, ch, false);
                    }
                    if (!g_overlayMenu.is_open()) {
                        g_swallowNextKeyUpVk = wParam;
                        on_overlay_closed(hwnd);
                    } else {
                        refresh_overlay_presenter(hwnd);
                    }
                    return 0;
                }
                const WndProcRemapResult remap = resolve_wndproc_targets(g_cfg.controls, static_cast<uint16_t>(wParam));
                for (size_t i = 0; i < remap.extraCount; ++i) {
                    if (!nonRepeat && is_mouse_button_vk(remap.extraTargets[i])) continue;
                    emit_synth_engine_input(hwnd, msg, remap.extraTargets[i], lParam);
                }
                if (!remap.forwardOriginal) {
                    return 0;
                }
            }
            break;

        case WM_KEYUP:
        case WM_SYSKEYUP:
        case WM_CHAR:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                if (g_overlayMenu.is_open()) {
                    return 0;
                }
                const bool isKeyUp = (msg == WM_KEYUP || msg == WM_SYSKEYUP);
                if (isKeyUp && g_swallowNextKeyUpVk != 0 && wParam == g_swallowNextKeyUpVk) {
                    g_swallowNextKeyUpVk = 0;
                    return 0;
                }
                if (isKeyUp) {
                    const WndProcRemapResult remap = resolve_wndproc_targets(g_cfg.controls, static_cast<uint16_t>(wParam));
                    for (size_t i = 0; i < remap.extraCount; ++i) {
                        emit_synth_engine_input(hwnd, msg, remap.extraTargets[i], lParam);
                    }
                    if (!remap.forwardOriginal) {
                        return 0;
                    }
                }
            }
            break;

        case WM_MOUSEWHEEL:
            if (g_presenterActive.load(std::memory_order_acquire) && g_overlayMenu.is_open()) {
                if (g_overlayMenu.on_mouse_wheel(GET_WHEEL_DELTA_WPARAM(wParam))) {
                    refresh_overlay_presenter(hwnd);
                }
                return 0;
            }
            break;

        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDBLCLK:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                if (g_overlayMenu.is_open()) {
                    const int mx = GET_X_LPARAM(lParam);
                    const int my = GET_Y_LPARAM(lParam);
                    OverlayChangeFlags ch{};
                    if (msg == WM_MOUSEMOVE) {
                        g_virtualCursorClientX.store(mx, std::memory_order_relaxed);
                        g_virtualCursorClientY.store(my, std::memory_order_relaxed);
                        g_overlayMenu.on_mouse_move(mx, my, ch);
                    } else if (msg == WM_LBUTTONDOWN) {
                        if (!g_cfg.headless && !g_overlayMenu.is_capturing()) SetCapture(hwnd);
                        g_overlayMenu.on_mouse_down(mx, my, false, ch);
                    } else if (msg == WM_RBUTTONDOWN) {
                        g_overlayMenu.on_mouse_down(mx, my, true, ch);
                    } else if (msg == WM_MBUTTONDOWN) {
                        g_overlayMenu.on_mouse_button_bind(VK_MBUTTON, mx, my, ch);
                    } else if (msg == WM_XBUTTONDOWN) {
                        const WPARAM xvk = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2;
                        g_overlayMenu.on_mouse_button_bind(xvk, mx, my, ch);
                    } else if (msg == WM_LBUTTONUP) {
                        if (GetCapture() == hwnd) ReleaseCapture();
                        g_overlayMenu.on_mouse_up(mx, my);
                        flush_ini_save();
                    }
                    if (!g_overlayMenu.is_open()) {
                        if (msg == WM_LBUTTONDOWN) g_swallowNextLButtonUp = true;
                        else if (msg == WM_RBUTTONDOWN) g_swallowNextRButtonUp = true;
                        on_overlay_closed(hwnd);
                    } else if (ch.anyChanged) {
                        sync_from_overlay(hwnd, ch, msg == WM_MOUSEMOVE && g_overlayMenu.is_dragging_slider());
                    } else {
                        refresh_overlay_presenter(hwnd);
                    }
                    return 0;
                }
                if (msg == WM_LBUTTONUP && g_swallowNextLButtonUp) {
                    g_swallowNextLButtonUp = false;
                    if (GetCapture() == hwnd) ReleaseCapture();
                    return 0;
                }
                if (msg == WM_RBUTTONUP && g_swallowNextRButtonUp) {
                    g_swallowNextRButtonUp = false;
                    return 0;
                }
                const int wx = GET_X_LPARAM(lParam);
                const int wy = GET_Y_LPARAM(lParam);
                g_virtualCursorClientX.store(wx, std::memory_order_relaxed);
                g_virtualCursorClientY.store(wy, std::memory_order_relaxed);
                Point2i pt = remap_mouse_to_engine(
                    wx, wy,
                    get_presenter().active_viewport(),
                    g_activeEngineClientW.load(std::memory_order_acquire),
                    g_activeEngineClientH.load(std::memory_order_acquire));
                const int cropX = g_activeCropX.load(std::memory_order_acquire);
                const int scaleX = g_baseEngineScaleX.load(std::memory_order_relaxed);
                pt.x += cropX * scaleX;
                g_virtualCursorEngX.store(pt.x, std::memory_order_relaxed);
                g_virtualCursorEngY.store(pt.y, std::memory_order_relaxed);
                lParam = MAKELPARAM(pt.x, pt.y);

                uint16_t mouseVk = 0;
                bool mouseDown = false;
                if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) { mouseVk = VK_LBUTTON; mouseDown = true; }
                else if (msg == WM_LBUTTONUP) { mouseVk = VK_LBUTTON; mouseDown = false; }
                else if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) { mouseVk = VK_RBUTTON; mouseDown = true; }
                else if (msg == WM_RBUTTONUP) { mouseVk = VK_RBUTTON; mouseDown = false; }
                else if (msg == WM_MBUTTONDOWN) { mouseVk = VK_MBUTTON; mouseDown = true; }
                else if (msg == WM_MBUTTONUP) { mouseVk = VK_MBUTTON; mouseDown = false; }
                else if (msg == WM_XBUTTONDOWN) { mouseVk = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2; mouseDown = true; }
                else if (msg == WM_XBUTTONUP) { mouseVk = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2; mouseDown = false; }
                if (mouseVk != 0) {
                    const WndProcRemapResult remap = resolve_wndproc_targets(g_cfg.controls, mouseVk);
                    for (size_t i = 0; i < remap.extraCount; ++i) {
                        emit_synth_engine_input(hwnd, mouseDown ? WM_KEYDOWN : WM_KEYUP, remap.extraTargets[i], 0);
                    }
                    if (!remap.forwardOriginal) {
                        return 0;
                    }
                }
            }
            break;

        case WM_DESTROY:
            if (!g_cfg.headless) {
                KillTimer(hwnd, kGamepadTimerId);
            }
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            flush_ini_save();
            if (g_presenterActive.exchange(false, std::memory_order_acq_rel)) {
                if (D3D11Presenter* p = g_presenter.load(std::memory_order_acquire)) {
                    p->shutdown();
                }
            }
            if (hwnd == g_gameHwnd) {
                g_gameHwnd = nullptr;
            }
            break;

        default:
            break;
    }

    if (g_origWndProc) {
        return CallWindowProcW(g_origWndProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

UINT WINAPI Hook_GetDriveTypeA(LPCSTR lpRootPathName) {
    ensure_config_loaded();
    if (matches_virtual_cd_root(lpRootPathName)) {
        return DRIVE_CDROM;
    }
    const UINT realType = g_origGetDriveTypeA ? g_origGetDriveTypeA(lpRootPathName) : DRIVE_NO_ROOT_DIR;
    // Skip physical optical drives so smzz always selects our virtual CD letter cleanly.
    return (realType == DRIVE_CDROM) ? DRIVE_FIXED : realType;
}

BOOL WINAPI Hook_GetVolumeInformationA(
    LPCSTR lpRootPathName,
    LPSTR lpVolumeNameBuffer,
    DWORD nVolumeNameSize,
    LPDWORD lpVolumeSerialNumber,
    LPDWORD lpMaximumComponentLength,
    LPDWORD lpFileSystemFlags,
    LPSTR lpFileSystemNameBuffer,
    DWORD nFileSystemNameSize) {
    ensure_config_loaded();
    if (matches_virtual_cd_root(lpRootPathName)) {
        if (lpVolumeNameBuffer && nVolumeNameSize > 0) {
            std::strncpy(lpVolumeNameBuffer, "SWORDMAN_2", nVolumeNameSize - 1);
            lpVolumeNameBuffer[nVolumeNameSize - 1] = '\0';
        }
        if (lpVolumeSerialNumber) *lpVolumeSerialNumber = 0x19990721u;
        if (lpMaximumComponentLength) *lpMaximumComponentLength = 255u;
        if (lpFileSystemFlags) *lpFileSystemFlags = 0u;
        if (lpFileSystemNameBuffer && nFileSystemNameSize > 0) {
            std::strncpy(lpFileSystemNameBuffer, "CDFS", nFileSystemNameSize - 1);
            lpFileSystemNameBuffer[nFileSystemNameSize - 1] = '\0';
        }
        return TRUE;
    }
    return g_origGetVolumeInformationA
               ? g_origGetVolumeInformationA(
                     lpRootPathName, lpVolumeNameBuffer, nVolumeNameSize,
                     lpVolumeSerialNumber, lpMaximumComponentLength, lpFileSystemFlags,
                     lpFileSystemNameBuffer, nFileSystemNameSize)
               : FALSE;
}

bool raw_file_exists_no_hook(const char* path) {
    if (!path || path[0] == '\0') return false;
    const DWORD attrs = g_origGetFileAttributesA ? g_origGetFileAttributesA(path) : GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool apply_nocd_and_l10n_path(LPCSTR lpFileName, bool isWriteOperation, std::string& outPath) {
    return resolve_nocd_and_l10n_path_with(
        lpFileName, g_exeDirA, g_cfg.lang, isWriteOperation, raw_file_exists_no_hook, outPath);
}

HANDLE WINAPI Hook_CreateFileA(
    LPCSTR lpFileName,
    DWORD dwDesiredAccess,
    DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes,
    DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes,
    HANDLE hTemplateFile) {
    ensure_config_loaded();
    const bool isWriteOp =
        ((dwDesiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) != 0u) ||
        (dwCreationDisposition != OPEN_EXISTING);
    std::string rewritten;
    if (apply_nocd_and_l10n_path(lpFileName, isWriteOp, rewritten)) {
        lpFileName = rewritten.c_str();
    }
    return g_origCreateFileA
               ? g_origCreateFileA(
                     lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                     dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile)
               : INVALID_HANDLE_VALUE;
}

DWORD WINAPI Hook_GetFileAttributesA(LPCSTR lpFileName) {
    ensure_config_loaded();
    std::string rewritten;
    if (apply_nocd_and_l10n_path(lpFileName, false, rewritten)) {
        lpFileName = rewritten.c_str();
    }
    return g_origGetFileAttributesA ? g_origGetFileAttributesA(lpFileName) : INVALID_FILE_ATTRIBUTES;
}

HFILE WINAPI Hook_OpenFile(LPCSTR lpFileName, LPOFSTRUCT lpReOpenBuff, UINT uStyle) {
    ensure_config_loaded();
    const bool isWriteOp = (uStyle & (OF_WRITE | OF_READWRITE | OF_CREATE | OF_DELETE)) != 0u;
    std::string rewritten;
    if (apply_nocd_and_l10n_path(lpFileName, isWriteOp, rewritten)) {
        lpFileName = rewritten.c_str();
    }
    return g_origOpenFile ? g_origOpenFile(lpFileName, lpReOpenBuff, uStyle) : HFILE_ERROR;
}

LSTATUS WINAPI Hook_RegOpenKeyExA(
    HKEY hKey,
    LPCSTR lpSubKey,
    DWORD ulOptions,
    REGSAM samDesired,
    PHKEY phkResult) {
    if (is_virtual_registry_path(hKey, lpSubKey)) {
        // Sm_win2.exe @ 0x00403115 mistakenly passes g_App->m_pCanvas as phkResult;
        // writing 'SMZZ' there corrupts CCanvas+0 and triggers RtlFreeHeap AV in CCanvas::Destroy.
        if (phkResult && !is_smzz_canvas_ptr(phkResult, g_mainExe)) {
            *phkResult = virtual_reg_handle();
        }
        return ERROR_SUCCESS;
    }
    return g_origRegOpenKeyExA
               ? g_origRegOpenKeyExA(hKey, lpSubKey, ulOptions, samDesired, phkResult)
               : ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI Hook_RegQueryValueExA(
    HKEY hKey,
    LPCSTR lpValueName,
    LPDWORD lpReserved,
    LPDWORD lpType,
    LPBYTE lpData,
    LPDWORD lpcbData) {
    if (hKey == virtual_reg_handle()) {
        return ERROR_FILE_NOT_FOUND;
    }
    return g_origRegQueryValueExA
               ? g_origRegQueryValueExA(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData)
               : ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI Hook_RegCloseKey(HKEY hKey) {
    if (hKey == virtual_reg_handle()) {
        return ERROR_SUCCESS;
    }
    return g_origRegCloseKey ? g_origRegCloseKey(hKey) : ERROR_SUCCESS;
}

ATOM WINAPI Hook_RegisterClassA(const WNDCLASSA* lpWndClass) {
    if (!lpWndClass) return 0;
    WNDCLASSW wcw{};
    wcw.style = lpWndClass->style;
    wcw.lpfnWndProc = lpWndClass->lpfnWndProc;
    wcw.cbClsExtra = lpWndClass->cbClsExtra;
    wcw.cbWndExtra = lpWndClass->cbWndExtra;
    wcw.hInstance = lpWndClass->hInstance;
    wcw.hIcon = lpWndClass->hIcon;
    wcw.hCursor = lpWndClass->hCursor;
    wcw.hbrBackground = lpWndClass->hbrBackground;

    std::wstring menuNameW;
    if (lpWndClass->lpszMenuName) {
        if (IS_INTRESOURCE(lpWndClass->lpszMenuName)) {
            wcw.lpszMenuName = reinterpret_cast<LPCWSTR>(lpWndClass->lpszMenuName);
        } else {
            menuNameW = big5_to_utf16(lpWndClass->lpszMenuName);
            wcw.lpszMenuName = menuNameW.c_str();
        }
    }

    std::wstring classNameW;
    if (lpWndClass->lpszClassName) {
        if (IS_INTRESOURCE(lpWndClass->lpszClassName)) {
            wcw.lpszClassName = reinterpret_cast<LPCWSTR>(lpWndClass->lpszClassName);
        } else {
            classNameW = big5_to_utf16(lpWndClass->lpszClassName);
            wcw.lpszClassName = classNameW.c_str();
        }
    }

    return RegisterClassW(&wcw);
}

LRESULT WINAPI Hook_DefWindowProcA(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (IsWindowUnicode(hWnd)) {
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
    return g_origDefWindowProcA
               ? g_origDefWindowProcA(hWnd, msg, wParam, lParam)
               : DefWindowProcA(hWnd, msg, wParam, lParam);
}

BOOL WINAPI Hook_AdjustWindowRect(LPRECT lpRect, DWORD dwStyle, BOOL bMenu) {
    if (lpRect) {
        const int w = lpRect->right - lpRect->left;
        const int h = lpRect->bottom - lpRect->top;
        if (w >= kOriginalWidth && h >= kOriginalHeight) {
            g_baseEngineScaleX.store(std::max(1, w / kOriginalWidth), std::memory_order_release);
            g_baseEngineScaleY.store(std::max(1, h / kOriginalHeight), std::memory_order_release);
            g_activeEngineClientW.store(w, std::memory_order_release);
            g_activeEngineClientH.store(h, std::memory_order_release);
        }
    }
    return g_origAdjustWindowRect ? g_origAdjustWindowRect(lpRect, dwStyle, bMenu) : FALSE;
}

HWND WINAPI Hook_CreateWindowExA(
    DWORD dwExStyle,
    LPCSTR lpClassName,
    LPCSTR lpWindowName,
    DWORD dwStyle,
    int X,
    int Y,
    int nWidth,
    int nHeight,
    HWND hWndParent,
    HMENU hMenu,
    HINSTANCE hInstance,
    LPVOID lpParam) {
    ensure_config_loaded();

    std::wstring classNameW;
    LPCWSTR classParam = nullptr;
    if (lpClassName) {
        if (IS_INTRESOURCE(lpClassName)) {
            classParam = reinterpret_cast<LPCWSTR>(lpClassName);
        } else {
            classNameW = big5_to_utf16(lpClassName);
            classParam = classNameW.c_str();
        }
    }
    std::wstring titleW = lpWindowName ? big5_to_utf16(lpWindowName) : std::wstring{};

    // Only hijack windowed GDI builds (Sm_win1/Sm_win2 pass WS_VISIBLE|WS_CAPTION).
    // Leave Swordman.exe's WS_POPUP DirectDraw exclusive fullscreen window untouched.
    const bool isWindowedBuild = (dwStyle & WS_CAPTION) == WS_CAPTION;
    const bool isMainTopWindow = (g_gameHwnd == nullptr && hWndParent == nullptr && isWindowedBuild);
    DWORD finalStyle = dwStyle;
    int finalX = X;
    int finalY = Y;
    int finalW = nWidth;
    int finalH = nHeight;
    DWORD finalExStyle = dwExStyle;

    if (isMainTopWindow) {
        // Apply Sm_win2.exe widescreen patches outside DllMain and strictly before CApp::Init allocates CCanvas.
        // Transactional across both .rdata vtable hooks and .text sites: rollback hooks if .text patching fails.
        set_widescreen_enabled(g_cfg.widescreen);
        if (!g_widescreenApplied.load(std::memory_order_acquire)) {
            std::string patchErr;
            if (install_smzz_win2_draw_hooks(g_mainExe, &patchErr)) {
                if (apply_smzz_win2_widescreen_patches(g_mainExe, &patchErr)) {
                    g_widescreenApplied.store(true, std::memory_order_release);
                } else {
                    uninstall_smzz_win2_draw_hooks(g_mainExe);
                }
            }
        }

        // Always install CFont VWF sites + load subtitle/HD2D tables when files exist on disk so menu toggles work live.
        if (!g_l10nApplied.exchange(true, std::memory_order_acq_rel)) {
            const bool enableEn = (g_cfg.lang == "en");
            std::string l10nErr;
            apply_smzz_win2_vwf_patches(g_mainExe, enableEn && g_cfg.vwf, &l10nErr, enableEn);
            if (!g_exeDirA.empty()) {
                if (enableEn) {
                    g_exeStringsApplied = apply_smzz_win2_exe_strings_from_file(
                        g_mainExe, g_exeDirA + "\\en\\smzz_exe_strings.json", &l10nErr);
                }
                std::string subErr;
                load_fmv_subtitles_from_file(g_exeDirA + "\\en\\smzz_fmv_subtitles.json", g_fmvSubtitles, &subErr);
            }
        }
        // Install 4x HD Bucket-B CSaf/blitter hooks whenever bucket_b_manifest.json is present.
        if (!g_hd2dApplied.exchange(true, std::memory_order_acq_rel) && !g_exeDirA.empty()) {
            std::string hdErr;
            install_smzz_win2_hd2d_hooks(g_mainExe, g_exeDirA, &hdErr);
        }
        if (g_cfg.lang == "en" && !localized_window_title_utf16().empty()) {
            titleW = localized_window_title_utf16();
        }

        RECT r{};
        if (g_cfg.headless) {
            finalStyle = WS_POPUP;
            finalExStyle = (finalExStyle & ~WS_EX_TOPMOST) | WS_EX_NOACTIVATE;
            finalX = 0;
            finalY = 0;
            finalW = std::max(320, g_cfg.windowWidth);
            finalH = std::max(200, g_cfg.windowHeight);
            g_isBorderless = false;
        } else {
            POINT curPt{};
            GetCursorPos(&curPt);
            HMONITOR mon = MonitorFromPoint(curPt, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof(MONITORINFO)};
            if (!GetMonitorInfoW(mon, &mi)) {
                mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
                mi.cbSize = sizeof(MONITORINFO);
                GetMonitorInfoW(mon, &mi);
            }
            DWORD dummyWinStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
            const RECT winRect = compute_window_mode_rect(
                mi.rcMonitor, mi.rcWork, false, false, g_cfg.windowWidth, g_cfg.windowHeight, dummyWinStyle);
            const bool wantBorderless = g_cfg.borderlessWindow || g_cfg.fullscreen;
            if (wantBorderless) {
                g_cfg.borderlessWindow = true;
                g_cfg.fullscreen = true;
                finalStyle = WS_POPUP | WS_VISIBLE;
                finalExStyle &= ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_TOPMOST);
                r = compute_window_mode_rect(
                    mi.rcMonitor, mi.rcWork, true, g_cfg.borderlessFitMonitor,
                    g_cfg.windowWidth, g_cfg.windowHeight, finalStyle);
                g_savedPlacement.length = sizeof(WINDOWPLACEMENT);
                g_savedPlacement.showCmd = SW_SHOWNORMAL;
                g_savedPlacement.rcNormalPosition = winRect;
                g_isBorderless = true;
            } else {
                finalStyle = dummyWinStyle;
                r = winRect;
                g_isBorderless = false;
                finalExStyle &= ~WS_EX_TOPMOST;
            }
            finalX = r.left;
            finalY = r.top;
            finalW = r.right - r.left;
            finalH = r.bottom - r.top;
        }
    }

    HWND hwnd = CreateWindowExW(
        finalExStyle, classParam, titleW.c_str(), finalStyle,
        finalX, finalY, finalW, finalH, hWndParent, hMenu, hInstance, lpParam);

    if (hwnd && isMainTopWindow) {
        if (g_isBorderless && !g_cfg.headless) {
            SetWindowPos(hwnd, HWND_TOP, finalX, finalY, finalW, finalH, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
        g_gameHwnd = hwnd;
        g_origWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Hook_WndProc)));
        if (get_presenter().init_window(hwnd, g_cfg)) {
            g_presenterActive.store(true, std::memory_order_release);
            g_overlayMenu.sync_from_config(g_cfg);
            if (g_cfg.qaOpenMenu >= 1 && g_cfg.qaOpenMenu <= 3) {
                g_overlayMenu.set_open(true, g_cfg.qaOpenMenu - 1);
            }
            if (!g_cfg.headless) {
                SetTimer(hwnd, kGamepadTimerId, 16u, nullptr);
            }
            refresh_overlay_presenter(hwnd);
        }
    }
    return hwnd;
}

BOOL WINAPI Hook_ShowWindow(HWND hWnd, int nCmdShow) {
    ensure_config_loaded();
    if (g_cfg.headless && hWnd && hWnd == g_gameHwnd) {
        nCmdShow = SW_HIDE;
    }
    return g_origShowWindow ? g_origShowWindow(hWnd, nCmdShow) : ShowWindow(hWnd, nCmdShow);
}

HWND WINAPI Hook_SetFocus(HWND hWnd) {
    ensure_config_loaded();
    if (g_cfg.headless && hWnd && hWnd == g_gameHwnd) {
        return nullptr;
    }
    return g_origSetFocus ? g_origSetFocus(hWnd) : SetFocus(hWnd);
}

int WINAPI Hook_MessageBoxA(HWND hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType) {
    ensure_config_loaded();
    if (g_cfg.headless || is_nocd_prompt_message(lpText)) {
        return IDOK;
    }
    const std::wstring textW = lpText ? big5_to_utf16(lpText) : std::wstring{};
    const std::wstring capW = lpCaption ? big5_to_utf16(lpCaption) : std::wstring{};
    return MessageBoxW(hWnd, textW.c_str(), capW.c_str(), uType);
}

BOOL WINAPI Hook_GetClientRect(HWND hWnd, LPRECT lpRect) {
    if (hWnd && hWnd == g_gameHwnd && lpRect && g_presenterActive.load(std::memory_order_acquire)) {
        lpRect->left = 0;
        lpRect->top = 0;
        lpRect->right = g_activeEngineClientW.load(std::memory_order_acquire);
        lpRect->bottom = g_activeEngineClientH.load(std::memory_order_acquire);
        return TRUE;
    }
    return g_origGetClientRect ? g_origGetClientRect(hWnd, lpRect) : FALSE;
}

BOOL WINAPI Hook_InvalidateRect(HWND hWnd, const RECT* lpRect, BOOL bErase) {
    const BOOL ok = g_origInvalidateRect ? g_origInvalidateRect(hWnd, lpRect, bErase) : InvalidateRect(hWnd, lpRect, bErase);
    // Win32 never synthesizes WM_PAINT for hidden (!WS_VISIBLE) headless HWNDs, starving Sm_win2's
    // InvalidateRect (0x4035DD) -> WM_PAINT -> BeginPaint -> StretchDIBits pipeline. Dispatch WM_PAINT directly.
    if (g_cfg.headless && hWnd && hWnd == g_gameHwnd && g_presenterActive.load(std::memory_order_acquire) &&
        !is_bink_actively_blitting()) {
        thread_local bool s_inHeadlessPaint = false;
        if (!s_inHeadlessPaint) {
            s_inHeadlessPaint = true;
            SendMessageW(hWnd, WM_PAINT, 0, 0);
            s_inHeadlessPaint = false;
        }
    }
    return ok;
}

SHORT WINAPI Hook_GetAsyncKeyState(int vKey) {
    ensure_config_loaded();
    if (g_presenterActive.load(std::memory_order_acquire) && g_overlayMenu.is_open()) {
        return 0;
    }
    if (g_cfg.headless) return 0;
    bool down = false;
    const auto padDown = copy_gamepad_down_state();
    if (query_governed_vk_down(g_cfg.controls, vKey, raw_smzz_async_key_down, nullptr, &padDown, down)) {
        return down ? static_cast<SHORT>(0x8001) : static_cast<SHORT>(0);
    }
    return g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vKey) : GetAsyncKeyState(vKey);
}

SHORT WINAPI Hook_GetKeyState(int vKey) {
    ensure_config_loaded();
    if (g_presenterActive.load(std::memory_order_acquire) && g_overlayMenu.is_open()) {
        return 0;
    }
    if (g_cfg.headless) return 0;
    bool down = false;
    const auto padDown = copy_gamepad_down_state();
    if (query_governed_vk_down(g_cfg.controls, vKey, raw_smzz_sync_key_down, nullptr, &padDown, down)) {
        return down ? static_cast<SHORT>(0x8000) : static_cast<SHORT>(0);
    }
    return g_origGetKeyState ? g_origGetKeyState(vKey) : GetKeyState(vKey);
}

int WINAPI Hook_StretchDIBits(
    HDC hdc,
    int xDest,
    int yDest,
    int DestWidth,
    int DestHeight,
    int xSrc,
    int ySrc,
    int SrcWidth,
    int SrcHeight,
    const void* lpBits,
    const BITMAPINFO* lpbmi,
    UINT iUsage,
    DWORD rop) {
    if (g_presenterActive.load(std::memory_order_acquire) &&
        (!g_gameHwnd || WindowFromDC(hdc) == g_gameHwnd) &&
        lpBits && lpbmi && lpbmi->bmiHeader.biBitCount == 16 &&
        lpbmi->bmiHeader.biWidth > 0 && lpbmi->bmiHeader.biHeight != 0 &&
        lpbmi->bmiHeader.biHeight != INT_MIN) {
        // Prevent WM_PAINT -> CApp::OnPaint from overwriting active Bink FMV frames with stale canvas pixels.
        // Uses recent BinkBufferBlit timestamp (Sm_win2 can leave Bink/BinkBuffer open after skipping an intro FMV).
        if (is_bink_actively_blitting()) {
            return SrcHeight;
        }
        const int w = lpbmi->bmiHeader.biWidth;
        const bool topDown = (lpbmi->bmiHeader.biHeight < 0);
        const int h = topDown ? -lpbmi->bmiHeader.biHeight : lpbmi->bmiHeader.biHeight;
        const int stride = ((w * 2 + 3) & ~3);

        int submitW = w;
        int cropX = 0;
        if (g_widescreenApplied.load(std::memory_order_acquire) &&
            w == kWidescreenWidth && h == kWidescreenHeight) {
            int activeMapPixelW = 0;
            const ActiveSceneMode sceneMode = detect_active_scene_mode(g_mainExe, &activeMapPixelW);
            if (sceneMode == ActiveSceneMode::Fixed43_320) {
                // Fixed 4:3 scenes (Title, Camp, Battle, Shop, Save/Load, Game Over, Stage Title, <=320 px maps)
                // render into the left 320x200 slice of the 428x200 CDib16; crop cleanly to 4:3 pillarbox.
                submitW = kOriginalWidth;
                if (activeMapPixelW > 0 && activeMapPixelW <= kOriginalWidth) {
                    clamp_active_narrow_map_camera(g_mainExe, kOriginalWidth);
                }
            } else if (!g_cfg.widescreen) {
                // Live 16:9 -> centered 4:3 crop while keeping 428 buffer intact so switching back is instant.
                submitW = kOriginalWidth;
                cropX = (kWidescreenWidth - kOriginalWidth) / 2;
                if (activeMapPixelW > 0) {
                    clamp_active_narrow_map_camera(g_mainExe, kWidescreenWidth);
                }
            } else if (activeMapPixelW > kOriginalWidth) {
                // Defensive fallback; primary clamping runs synchronously pre-draw in Hook_CLayerManager_Draw.
                clamp_active_narrow_map_camera(g_mainExe, kWidescreenWidth);
            }
        }

        const int scaleX = g_baseEngineScaleX.load(std::memory_order_relaxed);
        const int scaleY = g_baseEngineScaleY.load(std::memory_order_relaxed);
        g_activeCropX.store(cropX, std::memory_order_release);
        g_activeEngineClientW.store(submitW * scaleX, std::memory_order_release);
        g_activeEngineClientH.store(h * scaleY, std::memory_order_release);

        const uint8_t* rgbSrc = static_cast<const uint8_t*>(lpBits) + static_cast<size_t>(cropX) * 2u;
        g_rgbaScratch.resize(static_cast<size_t>(submitW) * static_cast<size_t>(h) * 4u);
        rgb555_to_rgba8(rgbSrc, stride, submitW, h, topDown, g_rgbaScratch.data());
        std::vector<HdQuadDraw> hdQuads;
        if (g_cfg.hd2d) {
            consume_active_hd_quads(rgbSrc, stride, submitW, h, topDown, hdQuads, cropX);
        }
        const FrameMotionMeta motionMeta = query_active_motion_meta(g_mainExe);
        get_presenter().submit_frame(
            g_rgbaScratch.data(), submitW, h,
            hdQuads.empty() ? nullptr : &hdQuads, nullptr, false, &motionMeta);
        return SrcHeight;
    }

    return g_origStretchDIBits
               ? g_origStretchDIBits(
                     hdc, xDest, yDest, DestWidth, DestHeight,
                     xSrc, ySrc, SrcWidth, SrcHeight, lpBits, lpbmi, iUsage, rop)
               : 0;
}

void* WINAPI Hook_BinkBufferOpen(HWND wnd, uint32_t width, uint32_t height, uint32_t bufferFlags) {
    if (g_presenterActive.load(std::memory_order_acquire) &&
        width > 0 && height > 0 && width <= 4096 && height <= 4096) {
        auto* vb = new VirtualBinkBuffer();
        vb->width = width;
        vb->height = height;
        vb->windowWidth = width;
        vb->windowHeight = height;
        // 3 = BINKSURFACE565 (16-bit RGB565, directly verified in Sm_win2.exe @ 0x0040389D).
        vb->surfaceType = static_cast<uint32_t>(BinkPixelFormat::Rgb565);
        vb->bufferPitch = ((width * 2u + 3u) & ~3u);
        vb->screenWidth = width;
        vb->screenHeight = height;
        vb->screenDepth = 16u;
        vb->stretchWidth = width;
        vb->stretchHeight = height;
        vb->wnd = wnd;
        vb->pixelsSize = static_cast<size_t>(vb->bufferPitch) * static_cast<size_t>(height);
        vb->pixelsData = new uint8_t[vb->pixelsSize]();
        {
            std::lock_guard<std::mutex> lk(g_binkMutex);
            if (!g_qaSeekSeedPixels.empty() && g_qaSeekSeedWidth == width && g_qaSeekSeedHeight == height &&
                g_qaSeekSeedPitch == vb->bufferPitch && g_qaSeekSeedPixels.size() == vb->pixelsSize) {
                // Seed buffer with decoded frame target-1 so static blocks untouched by frame target aren't black.
                std::memcpy(vb->pixelsData, g_qaSeekSeedPixels.data(), vb->pixelsSize);
                g_qaSeekSeedPixels.clear();
            }
            vb->buffer = vb->pixelsData;
            vb->submittedOnce = false;
            g_virtualBinkBuffers.push_back(vb);
        }
        return vb;
    }
    return g_origBinkBufferOpen ? g_origBinkBufferOpen(wnd, width, height, bufferFlags) : nullptr;
}

void WINAPI Hook_BinkBufferClose(void* buf) {
    if (buf) {
        VirtualBinkBuffer* toDelete = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_binkMutex);
            auto it = std::find(g_virtualBinkBuffers.begin(), g_virtualBinkBuffers.end(), buf);
            if (it != g_virtualBinkBuffers.end()) {
                toDelete = *it;
                g_virtualBinkBuffers.erase(it);
            }
        }
        if (toDelete) {
            delete[] toDelete->pixelsData;
            delete toDelete;
            return;
        }
    }
    if (g_origBinkBufferClose) {
        g_origBinkBufferClose(buf);
    }
}

int32_t WINAPI Hook_BinkBufferLock(void* buf) {
    if (is_virtual_bink_buffer(buf)) {
        return 1;
    }
    return g_origBinkBufferLock ? g_origBinkBufferLock(buf) : 0;
}

int32_t WINAPI Hook_BinkBufferUnlock(void* buf) {
    if (is_virtual_bink_buffer(buf)) {
        return 1;
    }
    return g_origBinkBufferUnlock ? g_origBinkBufferUnlock(buf) : 0;
}

void WINAPI Hook_BinkBufferBlit(void* buf, const void* rects, uint32_t numRects) {
    bool isVirtual = false;
    bool shouldSubmit = false;
    int submitW = 0;
    int submitH = 0;
    int curFrame = 0;
    std::string movieName;
    thread_local std::vector<uint8_t> submitRgba;

    if (buf) {
        std::lock_guard<std::mutex> lk(g_binkMutex);
        auto it = std::find(g_virtualBinkBuffers.begin(), g_virtualBinkBuffers.end(), buf);
        if (it != g_virtualBinkBuffers.end()) {
            isVirtual = true;
            VirtualBinkBuffer* vb = *it;
            if (g_presenterActive.load(std::memory_order_acquire) && (numRects > 0 || !vb->submittedOnce)) {
                curFrame = read_active_bink_frame_locked();
                const int w = static_cast<int>(vb->width);
                const int h = static_cast<int>(vb->height);
                submitRgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
                if (vb->pixelsData && bink_buffer_to_rgba8(
                        vb->pixelsData,
                        static_cast<int>(vb->bufferPitch),
                        w, h,
                        static_cast<BinkPixelFormat>(vb->surfaceType),
                        submitRgba.data())) {
                    vb->submittedOnce = true;
                    submitW = w;
                    submitH = h;
                    movieName = g_activeBinkMovie;
                    shouldSubmit = true;
                }
            }
        }
    }

    if (isVirtual) {
        if (shouldSubmit) {
            const int scaleX = g_baseEngineScaleX.load(std::memory_order_relaxed);
            const int scaleY = g_baseEngineScaleY.load(std::memory_order_relaxed);
            g_activeCropX.store(0, std::memory_order_release);
            g_activeEngineClientW.store(submitW * scaleX, std::memory_order_release);
            g_activeEngineClientH.store(submitH * scaleY, std::memory_order_release);
            // Lock-order safe: g_binkMutex is released before acquiring D3D11Presenter::m_frameMutex.
            g_lastBinkBlitTickMs.store(GetTickCount64(), std::memory_order_release);
            std::string subText;
            bool maskBottomBar = false;
            if (g_cfg.fmvSubtitles && g_cfg.lang == "en" && !movieName.empty()) {
                lookup_fmv_subtitle(g_fmvSubtitles, movieName, curFrame, subText, maskBottomBar);
            }
            FrameMotionMeta fmvMeta{};
            fmvMeta.isFmv = true;
            get_presenter().submit_frame(
                submitRgba.data(), submitW, submitH, nullptr,
                subText.empty() ? nullptr : &subText, maskBottomBar, &fmvMeta);
        }
        return;
    }
    if (g_origBinkBufferBlit) {
        g_origBinkBufferBlit(buf, rects, numRects);
    }
}

int32_t WINAPI Hook_BinkBufferSetOffset(void* buf, int32_t destX, int32_t destY) {
    if (buf) {
        std::lock_guard<std::mutex> lk(g_binkMutex);
        auto it = std::find(g_virtualBinkBuffers.begin(), g_virtualBinkBuffers.end(), buf);
        if (it != g_virtualBinkBuffers.end()) {
            (*it)->clientOffsetX = destX;
            (*it)->clientOffsetY = destY;
            (*it)->destX = destX;
            (*it)->destY = destY;
            return 1;
        }
    }
    return g_origBinkBufferSetOffset ? g_origBinkBufferSetOffset(buf, destX, destY) : 0;
}

int32_t WINAPI Hook_BinkBufferCheckWinPos(void* buf, int32_t* newX, int32_t* newY) {
    if (is_virtual_bink_buffer(buf)) {
        return 0;
    }
    return g_origBinkBufferCheckWinPos ? g_origBinkBufferCheckWinPos(buf, newX, newY) : 0;
}

int32_t WINAPI Hook_BinkSetSoundSystem(void* openFn, uint32_t param) {
    ensure_config_loaded();
    if (g_cfg.headless) {
        g_binkSoundDisabled.store(true, std::memory_order_release);
        return 1;
    }
    HMODULE binkMod = GetModuleHandleW(L"binkw32.dll");
    void* fnMiles = binkMod ? reinterpret_cast<void*>(GetProcAddress(binkMod, "_BinkOpenMiles@4")) : nullptr;
    void* fnDirectSound = binkMod ? reinterpret_cast<void*>(GetProcAddress(binkMod, "_BinkOpenDirectSound@4")) : nullptr;
    bool soundDisabled = false;
    const int32_t ret = select_bink_sound_system(
        openFn, param, waveOutGetNumDevs() != 0, fnMiles, fnDirectSound, g_origBinkSetSoundSystem, soundDisabled);
    g_binkSoundDisabled.store(soundDisabled, std::memory_order_release);
    return ret;
}

bool is_safe_relative_qa_movie(const std::string& raw, std::string& outRel) {
    if (raw.empty()) return false;
    std::string rel = raw;
    for (char& c : rel) {
        if (static_cast<unsigned char>(c) < 0x20u || c == ':' || c == '*' || c == '?') return false;
        if (c == '/') c = '\\';
    }
    if (rel.front() == '\\') return false;
    size_t pos = 0;
    while (pos <= rel.size()) {
        const size_t next = rel.find('\\', pos);
        const std::string seg = (next == std::string::npos) ? rel.substr(pos) : rel.substr(pos, next - pos);
        if (seg == "..") return false;
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    outRel = std::move(rel);
    return true;
}

bool read_bink_header_seh(void* handle, uint32_t& outW, uint32_t& outH, uint32_t& outFrames) {
    return run_seh([&] {
        const auto* raw = static_cast<const uint8_t*>(handle);
        outW = *reinterpret_cast<const uint32_t*>(raw + 0x00u);
        outH = *reinterpret_cast<const uint32_t*>(raw + 0x04u);
        outFrames = *reinterpret_cast<const uint32_t*>(raw + 0x10u);
    });
}

bool seek_bink_seed_loop_seh(
    void* handle,
    uint32_t target,
    void* seedPtr,
    int32_t pitch,
    uint32_t height,
    int32_t(WINAPI* fnDo)(void*),
    void(WINAPI* fnNext)(void*),
    int32_t(WINAPI* fnCopy)(void*, void*, int32_t, uint32_t, uint32_t, uint32_t, uint32_t)) {
    return run_seh([&] {
        for (uint32_t f = 1u; f < target; ++f) {
            fnDo(handle);
            fnCopy(handle, seedPtr, pitch, height, 0u, 0u,
                   static_cast<uint32_t>(BinkPixelFormat::Rgb565));
            fnNext(handle);
        }
    });
}

bool seek_bink_and_seed_buffer(void* handle, int targetFrame) {
    if (!handle || targetFrame <= 1) return false;
    HMODULE binkMod = GetModuleHandleW(L"binkw32.dll");
    if (!binkMod) return false;
    using FnBinkDoFrame = int32_t(WINAPI*)(void*);
    using FnBinkNextFrame = void(WINAPI*)(void*);
    using FnBinkCopyToBuffer = int32_t(WINAPI*)(void*, void*, int32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    auto fnDo = reinterpret_cast<FnBinkDoFrame>(GetProcAddress(binkMod, "_BinkDoFrame@4"));
    auto fnNext = reinterpret_cast<FnBinkNextFrame>(GetProcAddress(binkMod, "_BinkNextFrame@4"));
    auto fnCopy = reinterpret_cast<FnBinkCopyToBuffer>(GetProcAddress(binkMod, "_BinkCopyToBuffer@28"));
    if (!fnDo || !fnNext || !fnCopy) return false;

    uint32_t width = 0u, height = 0u, totalFrames = 0u;
    if (!read_bink_header_seh(handle, width, height, totalFrames)) return false;
    if (width == 0u || width > 2048u || height == 0u || height > 2048u || totalFrames < 2u || totalFrames > 200000u) {
        return false;
    }
    const uint32_t target = std::min<uint32_t>(static_cast<uint32_t>(targetFrame), totalFrames);
    const uint32_t pitch = ((width * 2u + 3u) & ~3u);
    std::vector<uint8_t> seed(static_cast<size_t>(pitch) * static_cast<size_t>(height), 0u);
    if (!seek_bink_seed_loop_seh(handle, target, seed.data(), static_cast<int32_t>(pitch), height, fnDo, fnNext, fnCopy)) {
        return false;
    }
    std::lock_guard<std::mutex> lk(g_binkMutex);
    g_qaSeekSeedPixels = std::move(seed);
    g_qaSeekSeedWidth = width;
    g_qaSeekSeedHeight = height;
    g_qaSeekSeedPitch = pitch;
    return true;
}

void* WINAPI Hook_BinkOpen(const char* name, uint32_t flags) {
    ensure_config_loaded();
    if (!name || name[0] == '\0') {
        return nullptr;
    }
    std::string overridePath;
    std::string effectiveLabel(name);
    bool didQaRedirect = false;
    std::string safeRel;
    if (g_cfg.headless && !g_exeDirA.empty() && is_safe_relative_qa_movie(g_cfg.qaMovie, safeRel) &&
        !g_qaMovieRedirected.exchange(true, std::memory_order_acq_rel)) {
        overridePath = g_exeDirA + "\\" + safeRel;
        name = overridePath.c_str();
        effectiveLabel = safeRel;
        didQaRedirect = true;
    } else if (resolve_bink_open_path(name, g_exeDirA, g_cfg.lang, raw_file_exists_no_hook, overridePath)) {
        name = overridePath.c_str();
        effectiveLabel = overridePath;
    }
    if (g_cfg.headless || g_binkSoundDisabled.load(std::memory_order_acquire)) {
        if (HMODULE binkMod = GetModuleHandleW(L"binkw32.dll")) {
            using FnBinkSetSoundTrack = void(WINAPI*)(uint32_t);
            if (auto fnTrack = reinterpret_cast<FnBinkSetSoundTrack>(GetProcAddress(binkMod, "_BinkSetSoundTrack@4"))) {
                fnTrack(0xFFFFFFFFu);
                flags |= 0x00004000u;
            }
        }
    }
    void* handle = g_origBinkOpen ? g_origBinkOpen(name, flags) : nullptr;
    if (handle) {
        if (didQaRedirect && g_cfg.qaMovieFrame > 1) {
            seek_bink_and_seed_buffer(handle, g_cfg.qaMovieFrame);
        }
        g_qaMovieReachedTarget.store(true, std::memory_order_release);
        clear_active_hd_quads();
        std::lock_guard<std::mutex> lk(g_binkMutex);
        g_activeBinkHandle = handle;
        g_activeBinkMovie = effectiveLabel;
        g_binkFallbackFrame = (didQaRedirect && g_cfg.qaMovieFrame > 1) ? (g_cfg.qaMovieFrame - 1) : 0;
    }
    return handle;
}

void WINAPI Hook_BinkClose(void* handle) {
    if (handle) {
        g_lastBinkBlitTickMs.store(0u, std::memory_order_release);
        std::lock_guard<std::mutex> lk(g_binkMutex);
        if (g_activeBinkHandle == handle) {
            g_activeBinkHandle = nullptr;
            g_activeBinkMovie.clear();
            g_binkFallbackFrame = 0;
        }
    }
    if (g_origBinkClose) {
        g_origBinkClose(handle);
    }
}

int32_t WINAPI Hook_BinkWait(void* handle) {
    if (g_cfg.headless && g_cfg.qaMovieFrame > 1 && g_qaMovieRedirected.load(std::memory_order_acquire)) {
        // Turbo fast-forward frames 1..qaMovieFrame-1 so Bink decodes every delta into VirtualBinkBuffer,
        // then pace at ~33ms once target frame is reached for clean deterministic QA capture.
        if (!g_qaMovieReachedTarget.load(std::memory_order_acquire)) {
            return 0;
        }
        static std::atomic<uint64_t> s_lastStepMs{0};
        const uint64_t now = GetTickCount64();
        const uint64_t prev = s_lastStepMs.load(std::memory_order_relaxed);
        if (prev != 0u && now >= prev && (now - prev) < 33u) {
            return 1;
        }
        s_lastStepMs.store(now, std::memory_order_relaxed);
        return 0;
    }
    return g_origBinkWait ? g_origBinkWait(handle) : 0;
}

void WINAPI Hook_AilStartStream(void* stream) {
    ensure_config_loaded();
    if (g_cfg.headless) {
        return;
    }
    if (g_origAilStartStream) {
        g_origAilStartStream(stream);
    }
}

void WINAPI Hook_AilStartSample(void* sample) {
    ensure_config_loaded();
    if (g_cfg.headless) {
        return;
    }
    if (g_origAilStartSample) {
        g_origAilStartSample(sample);
    }
}

void patch_cd_file_hooks_in_module(HMODULE mod) {
    if (!mod) return;
    patch_module_iat(mod, "KERNEL32.dll", "CreateFileA", reinterpret_cast<void*>(Hook_CreateFileA),
                     reinterpret_cast<void**>(&g_origCreateFileA));
    patch_module_iat(mod, "KERNEL32.dll", "GetFileAttributesA", reinterpret_cast<void*>(Hook_GetFileAttributesA),
                     reinterpret_cast<void**>(&g_origGetFileAttributesA));
    patch_module_iat(mod, "KERNEL32.dll", "OpenFile", reinterpret_cast<void*>(Hook_OpenFile),
                     reinterpret_cast<void**>(&g_origOpenFile));
}

} // namespace

void install_runtime_hooks(HMODULE selfDll) {
    HMODULE mainExe = GetModuleHandleW(nullptr);
    if (!verify_smzz_binary(mainExe)) {
        return;
    }
    g_mainExe = mainExe;

    char exePathA[MAX_PATH] = {};
    const DWORD exeLen = GetModuleFileNameA(mainExe, exePathA, static_cast<DWORD>(std::size(exePathA)));
    if (exeLen > 0 && exeLen < static_cast<DWORD>(std::size(exePathA))) {
        g_exeDirA.assign(exePathA, exeLen);
        const size_t slash = g_exeDirA.find_last_of("\\/");
        if (slash != std::string::npos) g_exeDirA.resize(slash);
    }

    wchar_t dllPathW[MAX_PATH] = {};
    const DWORD dllLen = GetModuleFileNameW(selfDll ? selfDll : mainExe, dllPathW, static_cast<DWORD>(std::size(dllPathW)));
    if (dllLen > 0 && dllLen < static_cast<DWORD>(std::size(dllPathW))) {
        g_iniPathW.assign(dllPathW, dllLen);
        const size_t slash = g_iniPathW.find_last_of(L"\\/");
        if (slash != std::wstring::npos) g_iniPathW.resize(slash + 1);
        g_iniPathW.append(L"smzz_runtime.ini");
    }

    // Main executable hooks (No-CD, Virtual Registry, Big5 UTF-16, D3D11 Presenter, Headless Guard)
    patch_module_iat(mainExe, "KERNEL32.dll", "GetDriveTypeA", reinterpret_cast<void*>(Hook_GetDriveTypeA),
                     reinterpret_cast<void**>(&g_origGetDriveTypeA));
    patch_module_iat(mainExe, "KERNEL32.dll", "GetVolumeInformationA", reinterpret_cast<void*>(Hook_GetVolumeInformationA),
                     reinterpret_cast<void**>(&g_origGetVolumeInformationA));
    patch_cd_file_hooks_in_module(mainExe);

    // Also redirect CD2 movie/audio paths opened directly by statically imported RAD Bink / Miles DLLs,
    // and NOP binkw32.dll v3.0.0.0's leaked 0x000B0000 VGA debug writes that crash Win11 during FMVs.
    HMODULE binkMod = GetModuleHandleW(L"binkw32.dll");
    patch_cd_file_hooks_in_module(binkMod);
    patch_binkw32_vga_debug_writes(binkMod);
    patch_cd_file_hooks_in_module(GetModuleHandleW(L"mss32.dll"));

    patch_module_iat(mainExe, "ADVAPI32.dll", "RegOpenKeyExA", reinterpret_cast<void*>(Hook_RegOpenKeyExA),
                     reinterpret_cast<void**>(&g_origRegOpenKeyExA));
    patch_module_iat(mainExe, "ADVAPI32.dll", "RegQueryValueExA", reinterpret_cast<void*>(Hook_RegQueryValueExA),
                     reinterpret_cast<void**>(&g_origRegQueryValueExA));
    patch_module_iat(mainExe, "ADVAPI32.dll", "RegCloseKey", reinterpret_cast<void*>(Hook_RegCloseKey),
                     reinterpret_cast<void**>(&g_origRegCloseKey));

    patch_module_iat(mainExe, "USER32.dll", "RegisterClassA", reinterpret_cast<void*>(Hook_RegisterClassA),
                     reinterpret_cast<void**>(&g_origRegisterClassA));
    patch_module_iat(mainExe, "USER32.dll", "DefWindowProcA", reinterpret_cast<void*>(Hook_DefWindowProcA),
                     reinterpret_cast<void**>(&g_origDefWindowProcA));
    patch_module_iat(mainExe, "USER32.dll", "AdjustWindowRect", reinterpret_cast<void*>(Hook_AdjustWindowRect),
                     reinterpret_cast<void**>(&g_origAdjustWindowRect));
    patch_module_iat(mainExe, "USER32.dll", "CreateWindowExA", reinterpret_cast<void*>(Hook_CreateWindowExA),
                     reinterpret_cast<void**>(&g_origCreateWindowExA));
    patch_module_iat(mainExe, "USER32.dll", "ShowWindow", reinterpret_cast<void*>(Hook_ShowWindow),
                     reinterpret_cast<void**>(&g_origShowWindow));
    patch_module_iat(mainExe, "USER32.dll", "SetFocus", reinterpret_cast<void*>(Hook_SetFocus),
                     reinterpret_cast<void**>(&g_origSetFocus));
    patch_module_iat(mainExe, "USER32.dll", "MessageBoxA", reinterpret_cast<void*>(Hook_MessageBoxA),
                     reinterpret_cast<void**>(&g_origMessageBoxA));
    patch_module_iat(mainExe, "USER32.dll", "GetClientRect", reinterpret_cast<void*>(Hook_GetClientRect),
                     reinterpret_cast<void**>(&g_origGetClientRect));
    patch_module_iat(mainExe, "USER32.dll", "InvalidateRect", reinterpret_cast<void*>(Hook_InvalidateRect),
                     reinterpret_cast<void**>(&g_origInvalidateRect));
    patch_module_iat(mainExe, "USER32.dll", "GetAsyncKeyState", reinterpret_cast<void*>(Hook_GetAsyncKeyState),
                     reinterpret_cast<void**>(&g_origGetAsyncKeyState));
    patch_module_iat(mainExe, "USER32.dll", "GetKeyState", reinterpret_cast<void*>(Hook_GetKeyState),
                     reinterpret_cast<void**>(&g_origGetKeyState));

    patch_module_iat(mainExe, "GDI32.dll", "StretchDIBits", reinterpret_cast<void*>(Hook_StretchDIBits),
                     reinterpret_cast<void**>(&g_origStretchDIBits));

    // Route RAD Bink FMVs (320x200) directly into D3D11Presenter (4:3 PAR 1:1.2, zero GDI flicker).
    patch_module_iat(mainExe, "binkw32.dll", "_BinkBufferOpen@16", reinterpret_cast<void*>(Hook_BinkBufferOpen),
                     reinterpret_cast<void**>(&g_origBinkBufferOpen));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkBufferClose@4", reinterpret_cast<void*>(Hook_BinkBufferClose),
                     reinterpret_cast<void**>(&g_origBinkBufferClose));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkBufferLock@4", reinterpret_cast<void*>(Hook_BinkBufferLock),
                     reinterpret_cast<void**>(&g_origBinkBufferLock));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkBufferUnlock@4", reinterpret_cast<void*>(Hook_BinkBufferUnlock),
                     reinterpret_cast<void**>(&g_origBinkBufferUnlock));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkBufferBlit@12", reinterpret_cast<void*>(Hook_BinkBufferBlit),
                     reinterpret_cast<void**>(&g_origBinkBufferBlit));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkBufferSetOffset@12", reinterpret_cast<void*>(Hook_BinkBufferSetOffset),
                     reinterpret_cast<void**>(&g_origBinkBufferSetOffset));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkBufferCheckWinPos@12", reinterpret_cast<void*>(Hook_BinkBufferCheckWinPos),
                     reinterpret_cast<void**>(&g_origBinkBufferCheckWinPos));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkSetSoundSystem@8", reinterpret_cast<void*>(Hook_BinkSetSoundSystem),
                     reinterpret_cast<void**>(&g_origBinkSetSoundSystem));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkOpen@8", reinterpret_cast<void*>(Hook_BinkOpen),
                     reinterpret_cast<void**>(&g_origBinkOpen));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkClose@4", reinterpret_cast<void*>(Hook_BinkClose),
                     reinterpret_cast<void**>(&g_origBinkClose));
    patch_module_iat(mainExe, "binkw32.dll", "_BinkWait@4", reinterpret_cast<void*>(Hook_BinkWait),
                     reinterpret_cast<void**>(&g_origBinkWait));

    // Silent audio playback hooks (active only when --headless / headless=1 is requested).
    patch_module_iat(mainExe, "mss32.dll", "_AIL_start_stream@4", reinterpret_cast<void*>(Hook_AilStartStream),
                     reinterpret_cast<void**>(&g_origAilStartStream));
    patch_module_iat(mainExe, "mss32.dll", "_AIL_start_sample@4", reinterpret_cast<void*>(Hook_AilStartSample),
                     reinterpret_cast<void**>(&g_origAilStartSample));
}

size_t patch_binkw32_vga_debug_writes_buffer(uint8_t* image, size_t imageSize) {
    if (!verify_bink_pe_sites(image, imageSize)) {
        return 0u;
    }
    size_t patched = 0u;
    for (const auto& site : kBinkVgaDebugSites) {
        std::memset(image + site.rva, 0x90, site.size);
        ++patched;
    }
    return patched;
}

size_t patch_binkw32_vga_debug_writes(HMODULE binkMod) {
    if (!binkMod) return 0u;
    auto* base = reinterpret_cast<uint8_t*>(binkMod);
    bool headerAndSitesOk = false;
    run_seh([&] {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) return;
        const size_t ntOff = static_cast<size_t>(dos->e_lfanew);
        if (ntOff > 0x1000u) return;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + ntOff);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) return;
        headerAndSitesOk = verify_bink_pe_sites(base, nt->OptionalHeader.SizeOfImage);
    });
    if (!headerAndSitesOk) {
        return 0u;
    }

    const size_t siteCount = std::size(kBinkVgaDebugSites);
    const uint32_t minRva = kBinkVgaDebugSites[0].rva;
    const uint32_t maxEnd = kBinkVgaDebugSites[siteCount - 1u].rva + kBinkVgaDebugSites[siteCount - 1u].size;
    DWORD oldProt = 0;
    // All 6 sites reside in one contiguous span (~1.1 KB): protect/restore once so earlier restores never lock later sites.
    if (!VirtualProtect(base + minRva, maxEnd - minRva, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return 0u;
    }
    for (const auto& site : kBinkVgaDebugSites) {
        std::memset(base + site.rva, 0x90, site.size);
    }
    DWORD dummy = 0;
    VirtualProtect(base + minRva, maxEnd - minRva, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), base + minRva, maxEnd - minRva);
    return siteCount;
}

int32_t select_bink_sound_system(
    void* openFn,
    uint32_t param,
    bool hasAudioOutput,
    void* fnMiles,
    void* fnDirectSound,
    int32_t(WINAPI* origSetSound)(void*, uint32_t),
    bool& outSoundDisabled) {
    if (!hasAudioOutput || !origSetSound) {
        outSoundDisabled = true;
        return 1;
    }
    // Preserve real FMV audio: skip null-driver Miles open directly into DirectSound fallback.
    const bool skipMilesNullDriver = (fnMiles != nullptr && openFn == fnMiles && param == 0u);
    if (!skipMilesNullDriver && openFn != nullptr && origSetSound(openFn, param) != 0) {
        outSoundDisabled = false;
        return 1;
    }
    if (fnDirectSound != nullptr && !(openFn == fnDirectSound && param == 0u) &&
        origSetSound(fnDirectSound, 0u) != 0) {
        outSoundDisabled = false;
        return 1;
    }
    outSoundDisabled = true;
    return 1;
}

bool is_smzz_canvas_ptr(const void* ptr, HMODULE mainExe) {
    if (!ptr || !mainExe) return false;
    const void* canvasPtr = nullptr;
    return read_smzz_canvas_ptr_seh(mainExe, canvasPtr) && canvasPtr == ptr;
}

bool resolve_nocd_and_l10n_path_with(
    const char* rawName,
    const std::string& exeDir,
    const std::string& lang,
    bool isWriteOperation,
    bool (*fileExists)(const char*),
    std::string& outPath) {
    if (!rawName || rawName[0] == '\0') return false;
    std::string rewritten;
    const bool didCdRewrite = !exeDir.empty() && rewrite_cd_path(rawName, exeDir, rewritten);
    const char* effective = didCdRewrite ? rewritten.c_str() : rawName;

    std::string localized;
    if (!exeDir.empty() &&
        resolve_localized_overlay_path(effective, exeDir, lang, isWriteOperation, localized, fileExists)) {
        outPath = std::move(localized);
        return true;
    }
    if (didCdRewrite) {
        outPath = std::move(rewritten);
        return true;
    }
    return false;
}

bool resolve_bink_open_path(
    const char* rawName,
    const std::string& exeDir,
    const std::string& lang,
    bool (*fileExists)(const char*),
    std::string& outPath) {
    return resolve_nocd_and_l10n_path_with(rawName, exeDir, lang, false, fileExists, outPath);
}

void shutdown_runtime_hooks() {
    if (g_presenterActive.exchange(false, std::memory_order_acq_rel)) {
        if (D3D11Presenter* p = g_presenter.load(std::memory_order_acquire)) {
            p->shutdown();
        }
    }
}

void notify_process_detach() {
    g_presenterActive.store(false, std::memory_order_release);
    if (D3D11Presenter* p = g_presenter.load(std::memory_order_acquire)) {
        p->request_stop();
    }
}

} // namespace smzz
