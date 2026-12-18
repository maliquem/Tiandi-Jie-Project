#include "hooks.h"

#include "config.h"
#include "d3d11_presenter.h"
#include "iat_hook.h"
#include "pixel_math.h"

#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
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

RuntimeConfig g_cfg{};
std::string g_exeDirA;
std::wstring g_iniPathW;
std::once_flag g_configOnce;

// Immortal heap-allocated presenter so CRT atexit never joins threads or releases D3D11 COM under Loader Lock.
std::atomic<D3D11Presenter*> g_presenter{nullptr};
std::atomic<bool> g_presenterActive{false};
HWND g_gameHwnd = nullptr;
WNDPROC g_origWndProc = nullptr;
int g_engineClientW = 640;
int g_engineClientH = 400;
bool g_isFullscreen = false;
WINDOWPLACEMENT g_savedPlacement{sizeof(WINDOWPLACEMENT)};
std::vector<uint8_t> g_rgbaScratch;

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

// Original API pointers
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
using FnMessageBoxA = int(WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);
using FnGetClientRect = BOOL(WINAPI*)(HWND, LPRECT);
using FnStretchDIBits = int(WINAPI*)(HDC, int, int, int, int, int, int, int, int, const void*, const BITMAPINFO*, UINT, DWORD);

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
FnMessageBoxA g_origMessageBoxA = nullptr;
FnGetClientRect g_origGetClientRect = nullptr;
FnStretchDIBits g_origStretchDIBits = nullptr;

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

void compute_window_rect(int clientW, int clientH, bool fullscreen, DWORD& outStyle, RECT& outRect) {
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
    if (!hwnd) return;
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
                    wx, wy, get_presenter().active_viewport(), g_engineClientW, g_engineClientH);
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

HANDLE WINAPI Hook_CreateFileA(
    LPCSTR lpFileName,
    DWORD dwDesiredAccess,
    DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes,
    DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes,
    HANDLE hTemplateFile) {
    ensure_config_loaded();
    std::string rewritten;
    if (rewrite_cd_path(lpFileName, g_exeDirA, rewritten)) {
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
    if (rewrite_cd_path(lpFileName, g_exeDirA, rewritten)) {
        lpFileName = rewritten.c_str();
    }
    return g_origGetFileAttributesA ? g_origGetFileAttributesA(lpFileName) : INVALID_FILE_ATTRIBUTES;
}

HFILE WINAPI Hook_OpenFile(LPCSTR lpFileName, LPOFSTRUCT lpReOpenBuff, UINT uStyle) {
    ensure_config_loaded();
    std::string rewritten;
    if (rewrite_cd_path(lpFileName, g_exeDirA, rewritten)) {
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
        if (w >= 320 && h >= 200) {
            g_engineClientW = w;
            g_engineClientH = h;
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
    const std::wstring titleW = lpWindowName ? big5_to_utf16(lpWindowName) : std::wstring{};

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
        RECT r{};
        compute_window_rect(g_cfg.windowWidth, g_cfg.windowHeight, g_cfg.fullscreen, finalStyle, r);
        finalX = r.left;
        finalY = r.top;
        finalW = r.right - r.left;
        finalH = r.bottom - r.top;
        finalExStyle &= ~WS_EX_TOPMOST;
        g_isFullscreen = g_cfg.fullscreen;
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

int WINAPI Hook_MessageBoxA(HWND hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType) {
    if (is_nocd_prompt_message(lpText)) {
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
        lpRect->right = g_engineClientW;
        lpRect->bottom = g_engineClientH;
        return TRUE;
    }
    return g_origGetClientRect ? g_origGetClientRect(hWnd, lpRect) : FALSE;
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
        const int w = lpbmi->bmiHeader.biWidth;
        const bool topDown = (lpbmi->bmiHeader.biHeight < 0);
        const int h = topDown ? -lpbmi->bmiHeader.biHeight : lpbmi->bmiHeader.biHeight;
        const int stride = ((w * 2 + 3) & ~3);

        g_rgbaScratch.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        rgb555_to_rgba8(static_cast<const uint8_t*>(lpBits), stride, w, h, topDown, g_rgbaScratch.data());
        get_presenter().submit_frame(g_rgbaScratch.data(), w, h);
        return SrcHeight;
    }

    return g_origStretchDIBits
               ? g_origStretchDIBits(
                     hdc, xDest, yDest, DestWidth, DestHeight,
                     xSrc, ySrc, SrcWidth, SrcHeight, lpBits, lpbmi, iUsage, rop)
               : 0;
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

    // Main executable hooks (No-CD, Virtual Registry, Big5 UTF-16, D3D11 Presenter)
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
    patch_module_iat(mainExe, "USER32.dll", "MessageBoxA", reinterpret_cast<void*>(Hook_MessageBoxA),
                     reinterpret_cast<void**>(&g_origMessageBoxA));
    patch_module_iat(mainExe, "USER32.dll", "GetClientRect", reinterpret_cast<void*>(Hook_GetClientRect),
                     reinterpret_cast<void**>(&g_origGetClientRect));

    patch_module_iat(mainExe, "GDI32.dll", "StretchDIBits", reinterpret_cast<void*>(Hook_StretchDIBits),
                     reinterpret_cast<void**>(&g_origStretchDIBits));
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
