#include "hooks.h"

#include "config.h"
#include "d3d11_presenter.h"
#include "hd_2d.h"
#include "iat_hook.h"
#include "l10n_hook.h"
#include "pixel_math.h"
#include "widescreen_patch.h"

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

constexpr uintptr_t kVirtualRegHandleVal = 0x534D5A5Au; // 'SMZZ'
HKEY virtual_reg_handle() {
    return reinterpret_cast<HKEY>(kVirtualRegHandleVal);
}

// Virtual BINKBUFFER layout matching offsets read by CBinkPlayer in Sm_win2.exe (0x004038D7..0x0040391F).
struct VirtualBinkBuffer {
    uint32_t width = 0;        // +0x00
    uint32_t height = 0;       // +0x04
    uint32_t windowWidth = 0;  // +0x08
    uint32_t windowHeight = 0; // +0x0C
    uint32_t surfaceType = 0;  // +0x10 (3 = BINKSURFACE565)
    void* buffer = nullptr;    // +0x14
    uint32_t bufferPitch = 0;  // +0x18
    int32_t windowX = 0;       // +0x1C
    int32_t windowY = 0;       // +0x20
    bool submittedOnce = false;
    std::vector<uint8_t> pixels;
};

static_assert(offsetof(VirtualBinkBuffer, width) == 0x00, "BINKBUFFER.Width offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, height) == 0x04, "BINKBUFFER.Height offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, surfaceType) == 0x10, "BINKBUFFER.SurfaceType offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, buffer) == 0x14, "BINKBUFFER.Buffer offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, bufferPitch) == 0x18, "BINKBUFFER.BufferPitch offset mismatch");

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
FmvSubtitleCatalog g_fmvSubtitles;
HWND g_gameHwnd = nullptr;
WNDPROC g_origWndProc = nullptr;
std::atomic<int> g_baseEngineScaleX{2};
std::atomic<int> g_baseEngineScaleY{2};
std::atomic<int> g_activeEngineClientW{640};
std::atomic<int> g_activeEngineClientH{400};
bool g_isFullscreen = false;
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
void* g_activeBinkHandle = nullptr;
std::string g_activeBinkMovie;
int g_binkFallbackFrame = 0;

int read_active_bink_frame_locked() {
    ++g_binkFallbackFrame;
    if (!g_activeBinkHandle) return g_binkFallbackFrame;
    __try {
        // Verified from CBinkPlayer @ 0x00403925..0x0040392E: +0x10 = Frames, +0x14 = FrameNum (1-based)
        const auto* raw = static_cast<const uint8_t*>(g_activeBinkHandle);
        const uint32_t totalFrames = *reinterpret_cast<const uint32_t*>(raw + 0x10u);
        const uint32_t frameNum = *reinterpret_cast<const uint32_t*>(raw + 0x14u);
        if (frameNum > 0u && totalFrames > 0u && frameNum <= totalFrames + 4u) {
            return static_cast<int>(frameNum);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return g_binkFallbackFrame;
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
    });
}

bool matches_virtual_cd_root(LPCSTR rootPath) {
    if (!rootPath || rootPath[0] == '\0' || rootPath[1] != ':') return false;
    const char drv = static_cast<char>(std::toupper(static_cast<unsigned char>(rootPath[0])));
    return drv == g_cfg.virtualCdDrive;
}

void compute_window_rect(int clientW, int clientH, bool fullscreen, bool headless, DWORD& outStyle, RECT& outRect) {
    if (headless) {
        // Borderless invisible popup guarantees exact configured client dimensions (e.g. 1920x1080)
        // independent of desktop taskbar work-area clamping.
        outStyle = WS_POPUP;
        outRect = RECT{0, 0, std::max(320, clientW), std::max(200, clientH)};
        return;
    }

    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(MONITORINFO)};
    GetMonitorInfoW(mon, &mi);

    if (fullscreen) {
        outStyle = WS_POPUP | WS_VISIBLE;
        outRect = mi.rcMonitor;
        return;
    }

    outStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    int w = std::min(clientW, workW);
    int h = std::min(clientH, workH);
    RECT adj{0, 0, w, h};
    AdjustWindowRect(&adj, outStyle, FALSE);
    const int fullW = std::min(static_cast<int>(adj.right - adj.left), workW);
    const int fullH = std::min(static_cast<int>(adj.bottom - adj.top), workH);
    const int x = mi.rcWork.left + std::max(0, (workW - fullW) / 2);
    const int y = mi.rcWork.top + std::max(0, (workH - fullH) / 2);
    outRect = RECT{x, y, x + fullW, y + fullH};
}

void toggle_borderless_fullscreen(HWND hwnd) {
    if (!hwnd || g_cfg.headless) return;
    if (!g_isFullscreen) {
        g_savedPlacement.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(hwnd, &g_savedPlacement);
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(MONITORINFO)};
        if (GetMonitorInfoW(mon, &mi)) {
            SetWindowLongW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            SetWindowPos(
                hwnd, HWND_TOP,
                mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_isFullscreen = true;
        }
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPlacement(hwnd, &g_savedPlacement);
        SetWindowPos(
            hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_isFullscreen = false;
    }
}

LRESULT CALLBACK Hook_WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                return 1;
            }
            break;

        case WM_SIZE:
            if (g_presenterActive.load(std::memory_order_acquire) && wParam != SIZE_MINIMIZED) {
                const int w = LOWORD(lParam);
                const int h = HIWORD(lParam);
                if (w > 0 && h > 0) {
                    get_presenter().resize(w, h);
                }
            }
            break;

        case WM_KEYDOWN:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                if (wParam == VK_F11) {
                    toggle_borderless_fullscreen(hwnd);
                    return 0;
                }
                if (wParam == VK_F9) {
                    get_presenter().cycle_crt_mode();
                    return 0;
                }
            }
            break;

        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDBLCLK:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                const int wx = GET_X_LPARAM(lParam);
                const int wy = GET_Y_LPARAM(lParam);
                const Point2i pt = remap_mouse_to_engine(
                    wx, wy,
                    get_presenter().active_viewport(),
                    g_activeEngineClientW.load(std::memory_order_acquire),
                    g_activeEngineClientH.load(std::memory_order_acquire));
                lParam = MAKELPARAM(pt.x, pt.y);
            }
            break;

        case WM_DESTROY:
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
    if (!lpFileName) return false;
    std::string rewritten;
    const bool didCdRewrite = rewrite_cd_path(lpFileName, g_exeDirA, rewritten);
    const char* effective = didCdRewrite ? rewritten.c_str() : lpFileName;

    std::string localized;
    if (resolve_localized_overlay_path(
            effective, g_exeDirA, g_cfg.lang, isWriteOperation, localized, raw_file_exists_no_hook)) {
        outPath = std::move(localized);
        return true;
    }
    if (didCdRewrite) {
        outPath = std::move(rewritten);
        return true;
    }
    return false;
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
        if (phkResult) *phkResult = virtual_reg_handle();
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
        if (g_cfg.widescreen && !g_widescreenApplied.load(std::memory_order_acquire)) {
            std::string patchErr;
            if (install_smzz_win2_draw_hooks(g_mainExe, &patchErr)) {
                if (apply_smzz_win2_widescreen_patches(g_mainExe, &patchErr)) {
                    g_widescreenApplied.store(true, std::memory_order_release);
                } else {
                    uninstall_smzz_win2_draw_hooks(g_mainExe);
                }
            }
        }

        // Apply Sm_win2.exe VWF font hook and transactional RAM .EXE string injection when lang=en.
        if (!g_l10nApplied.exchange(true, std::memory_order_acq_rel)) {
            const bool enableEn = (g_cfg.lang == "en");
            std::string l10nErr;
            apply_smzz_win2_vwf_patches(g_mainExe, enableEn, &l10nErr);
            if (enableEn && !g_exeDirA.empty()) {
                apply_smzz_win2_exe_strings_from_file(g_mainExe, g_exeDirA + "\\en\\smzz_exe_strings.json", &l10nErr);
                std::string subErr;
                load_fmv_subtitles_from_file(g_exeDirA + "\\en\\smzz_fmv_subtitles.json", g_fmvSubtitles, &subErr);
            }
        }
        // Install 4x HD Bucket-B CSaf/blitter hooks when hd_2d=1.
        if (g_cfg.hd2d && !g_hd2dApplied.exchange(true, std::memory_order_acq_rel) && !g_exeDirA.empty()) {
            std::string hdErr;
            install_smzz_win2_hd2d_hooks(g_mainExe, g_exeDirA, &hdErr);
        }
        if (g_cfg.lang == "en" && !localized_window_title_utf16().empty()) {
            titleW = localized_window_title_utf16();
        }

        RECT r{};
        compute_window_rect(g_cfg.windowWidth, g_cfg.windowHeight, g_cfg.fullscreen, g_cfg.headless, finalStyle, r);
        finalX = r.left;
        finalY = r.top;
        finalW = r.right - r.left;
        finalH = r.bottom - r.top;
        finalExStyle &= ~WS_EX_TOPMOST;
        if (g_cfg.headless) {
            finalStyle &= ~WS_VISIBLE;
            finalExStyle |= WS_EX_NOACTIVATE;
            g_isFullscreen = false;
        } else {
            g_isFullscreen = g_cfg.fullscreen;
        }
    }

    HWND hwnd = CreateWindowExW(
        finalExStyle, classParam, titleW.c_str(), finalStyle,
        finalX, finalY, finalW, finalH, hWndParent, hMenu, hInstance, lpParam);

    if (hwnd && isMainTopWindow) {
        g_gameHwnd = hwnd;
        g_origWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Hook_WndProc)));
        if (get_presenter().init_window(hwnd, g_cfg)) {
            g_presenterActive.store(true, std::memory_order_release);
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
            } else if (activeMapPixelW > kOriginalWidth) {
                // Defensive fallback; primary clamping runs synchronously pre-draw in Hook_CLayerManager_Draw.
                clamp_active_narrow_map_camera(g_mainExe, kWidescreenWidth);
            }
        }

        const int scaleX = g_baseEngineScaleX.load(std::memory_order_relaxed);
        const int scaleY = g_baseEngineScaleY.load(std::memory_order_relaxed);
        g_activeEngineClientW.store(submitW * scaleX, std::memory_order_release);
        g_activeEngineClientH.store(h * scaleY, std::memory_order_release);

        g_rgbaScratch.resize(static_cast<size_t>(submitW) * static_cast<size_t>(h) * 4u);
        rgb555_to_rgba8(static_cast<const uint8_t*>(lpBits), stride, submitW, h, topDown, g_rgbaScratch.data());
        std::vector<HdQuadDraw> hdQuads;
        if (g_cfg.hd2d) {
            consume_active_hd_quads(static_cast<const uint8_t*>(lpBits), stride, submitW, h, topDown, hdQuads);
        }
        get_presenter().submit_frame(g_rgbaScratch.data(), submitW, h, hdQuads.empty() ? nullptr : &hdQuads);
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
        vb->pixels.assign(static_cast<size_t>(vb->bufferPitch) * static_cast<size_t>(height), 0u);
        {
            std::lock_guard<std::mutex> lk(g_binkMutex);
            if (!g_qaSeekSeedPixels.empty() && g_qaSeekSeedWidth == width && g_qaSeekSeedHeight == height &&
                g_qaSeekSeedPitch == vb->bufferPitch && g_qaSeekSeedPixels.size() == vb->pixels.size()) {
                // Seed buffer with decoded frame target-1 so static blocks untouched by frame target aren't black.
                vb->pixels = g_qaSeekSeedPixels;
                g_qaSeekSeedPixels.clear();
            }
            vb->buffer = vb->pixels.data();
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
                if (bink_buffer_to_rgba8(
                        vb->pixels.data(),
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
            g_activeEngineClientW.store(submitW * scaleX, std::memory_order_release);
            g_activeEngineClientH.store(submitH * scaleY, std::memory_order_release);
            // Lock-order safe: g_binkMutex is released before acquiring D3D11Presenter::m_frameMutex.
            g_lastBinkBlitTickMs.store(GetTickCount64(), std::memory_order_release);
            std::string subText;
            bool maskBottomBar = false;
            if (g_cfg.lang == "en" && !movieName.empty()) {
                lookup_fmv_subtitle(g_fmvSubtitles, movieName, curFrame, subText, maskBottomBar);
            }
            get_presenter().submit_frame(
                submitRgba.data(), submitW, submitH, nullptr,
                subText.empty() ? nullptr : &subText, maskBottomBar);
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
            (*it)->windowX = destX;
            (*it)->windowY = destY;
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
        return 1;
    }
    return g_origBinkSetSoundSystem ? g_origBinkSetSoundSystem(openFn, param) : 0;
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
    __try {
        const auto* raw = static_cast<const uint8_t*>(handle);
        outW = *reinterpret_cast<const uint32_t*>(raw + 0x00u);
        outH = *reinterpret_cast<const uint32_t*>(raw + 0x04u);
        outFrames = *reinterpret_cast<const uint32_t*>(raw + 0x10u);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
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
    __try {
        for (uint32_t f = 1u; f < target; ++f) {
            fnDo(handle);
            fnCopy(handle, seedPtr, pitch, height, 0u, 0u,
                   static_cast<uint32_t>(BinkPixelFormat::Rgb565));
            fnNext(handle);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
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
    std::string overridePath;
    std::string effectiveLabel = name ? std::string(name) : std::string{};
    bool didQaRedirect = false;
    std::string safeRel;
    if (g_cfg.headless && !g_exeDirA.empty() && is_safe_relative_qa_movie(g_cfg.qaMovie, safeRel) &&
        !g_qaMovieRedirected.exchange(true, std::memory_order_acq_rel)) {
        overridePath = g_exeDirA + "\\" + safeRel;
        name = overridePath.c_str();
        effectiveLabel = safeRel;
        didQaRedirect = true;
    }
    if (g_cfg.headless) {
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
    if (exeLen > 0) {
        g_exeDirA.assign(exePathA, exeLen);
        const size_t slash = g_exeDirA.find_last_of("\\/");
        if (slash != std::string::npos) g_exeDirA.resize(slash);
    }

    wchar_t dllPathW[MAX_PATH] = {};
    const DWORD dllLen = GetModuleFileNameW(selfDll ? selfDll : mainExe, dllPathW, static_cast<DWORD>(std::size(dllPathW)));
    if (dllLen > 0) {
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

    // Also redirect CD2 movie/audio paths opened directly by statically imported RAD Bink / Miles DLLs.
    patch_cd_file_hooks_in_module(GetModuleHandleW(L"binkw32.dll"));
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
