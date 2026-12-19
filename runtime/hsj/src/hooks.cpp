#include "hooks.h"

#include "binary_verify.h"
#include "config.h"
#include "d3d11_presenter.h"
#include "fmv_subtitles.h"
#include "hd_texture_pack.h"
#include "iat_hook.h"
#include "pixel_math.h"
#include "runtime_util.h"

#include <windowsx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <string>

namespace hsj {
namespace {

constexpr uintptr_t kVirtualRegHandleVal = 0x48534A52u; // 'HSJR'
HKEY virtual_reg_handle() {
    return reinterpret_cast<HKEY>(kVirtualRegHandleVal);
}

RuntimeConfig g_cfg{};
HMODULE g_mainExe = nullptr;
bool g_isHsjHost = false;
HsjBinaryStatus g_binaryStatus = HsjBinaryStatus::NotHsjProcess;
std::string g_exeDirA;
std::string g_gameRootA;
std::wstring g_iniPathW;
std::once_flag g_configOnce;
std::once_flag g_assetsOnce;

// Immortal heap-allocated presenter so CRT atexit never joins threads or releases D3D11 COM under Loader Lock.
std::atomic<D3D11Presenter*> g_presenter{nullptr};
std::atomic<bool> g_presenterActive{false};
std::atomic<HWND> g_gameHwnd{nullptr};
std::mutex g_presenterInitMutex;
WNDPROC g_origWndProc = nullptr;
bool g_isFullscreen = false;
WINDOWPLACEMENT g_savedPlacement{};
thread_local HHOOK g_cbtCreateHook = nullptr;
thread_local bool g_capturingMainWindow = false;

// Bink FMV playback state & English subtitle catalog (125 cues across 9/12 movies)
std::mutex g_binkMutex;
FmvSubtitleCatalog g_fmvSubtitles;
void* g_activeBinkHandle = nullptr;
std::string g_activeBinkMovie;
std::atomic<bool> g_binkActive{false};
std::atomic<int> g_binkFrameNum{0};
std::atomic<bool> g_qaMovieRedirected{false};
void* g_pendingQaSeekHandle = nullptr;
int g_pendingQaSeekFrame = 0;

// Virtual headless input state (never reads physical keyboard/mouse or steals focus)
std::atomic<int> g_headlessCursorX{320};
std::atomic<int> g_headlessCursorY{240};
std::array<std::atomic<uint8_t>, 256> g_headlessKeyDown{};

uint32_t read_bink_total_frames_seh(void* hBink) {
    if (!hBink) return 0u;
#if defined(_MSC_VER)
    __try {
        const auto* raw = static_cast<const uint8_t*>(hBink);
        const uint32_t totalFrames = *reinterpret_cast<const uint32_t*>(raw + 0x08);
        if (totalFrames > 0u && totalFrames <= 1000000u) {
            return totalFrames;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
#else
    if (is_readable_memory_range(static_cast<const uint8_t*>(hBink) + 0x08, sizeof(uint32_t))) {
        uint32_t totalFrames = 0;
        std::memcpy(&totalFrames, static_cast<const uint8_t*>(hBink) + 0x08, sizeof(uint32_t));
        if (totalFrames > 0u && totalFrames <= 1000000u) {
            return totalFrames;
        }
    }
#endif
    return 0u;
}

int read_bink_frame_num_seh(void* hBink, int fallbackFrame) {
    if (!hBink) return fallbackFrame;
#if defined(_MSC_VER)
    __try {
        // RAD Bink 1.x struct layout: HBINK+0x08 = Frames, HBINK+0x0C = FrameNum (1-based).
        const auto* raw = static_cast<const uint8_t*>(hBink);
        const uint32_t totalFrames = *reinterpret_cast<const uint32_t*>(raw + 0x08);
        const uint32_t frameNum = *reinterpret_cast<const uint32_t*>(raw + 0x0C);
        if (frameNum > 0u && (totalFrames == 0u || frameNum <= totalFrames + 4u)) {
            return static_cast<int>(frameNum);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
#else
    if (is_readable_memory_range(static_cast<const uint8_t*>(hBink) + 0x08, sizeof(uint32_t) * 2u)) {
        uint32_t totalFrames = 0, frameNum = 0;
        std::memcpy(&totalFrames, static_cast<const uint8_t*>(hBink) + 0x08, sizeof(uint32_t));
        std::memcpy(&frameNum, static_cast<const uint8_t*>(hBink) + 0x0C, sizeof(uint32_t));
        if (frameNum > 0u && (totalFrames == 0u || frameNum <= totalFrames + 4u)) {
            return static_cast<int>(frameNum);
        }
    }
#endif
    return fallbackFrame;
}

LRESULT CALLBACK Hook_WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

LRESULT CALLBACK CbtCreateMainWindowProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HCBT_CREATEWND && g_capturingMainWindow) {
        HWND hwnd = reinterpret_cast<HWND>(wParam);
        if (hwnd) {
            g_capturingMainWindow = false;
            g_gameHwnd.store(hwnd, std::memory_order_release);
            WNDPROC prevProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Hook_WndProc)));
            if (prevProc && prevProc != &Hook_WndProc) {
                g_origWndProc = prevProc;
            }
        }
    }
    return CallNextHookEx(g_cbtCreateHook, nCode, wParam, lParam);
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

// Original Win32 / BASS / Bink function pointers (exact x86 __stdcall signatures).
using FnGetDriveTypeA = UINT(WINAPI*)(LPCSTR);
using FnGetVolumeInformationA = BOOL(WINAPI*)(LPCSTR, LPSTR, DWORD, LPDWORD, LPDWORD, LPDWORD, LPSTR, DWORD);
using FnCreateFileA = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using FnGetFileAttributesA = DWORD(WINAPI*)(LPCSTR);
using FnFindFirstFileA = HANDLE(WINAPI*)(LPCSTR, LPWIN32_FIND_DATAA);
using FnSHGetValueA = DWORD(WINAPI*)(HKEY, LPCSTR, LPCSTR, DWORD*, void*, DWORD*);
using FnRegOpenKeyExA = LSTATUS(WINAPI*)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
using FnRegQueryValueExA = LSTATUS(WINAPI*)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
using FnRegCloseKey = LSTATUS(WINAPI*)(HKEY);
using FnRegisterClassExA = ATOM(WINAPI*)(const WNDCLASSEXA*);
using FnDefWindowProcA = LRESULT(WINAPI*)(HWND, UINT, WPARAM, LPARAM);
using FnCreateWindowExA = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using FnSetWindowTextA = BOOL(WINAPI*)(HWND, LPCSTR);
using FnShowWindow = BOOL(WINAPI*)(HWND, int);
using FnSetFocus = HWND(WINAPI*)(HWND);
using FnSetForegroundWindow = BOOL(WINAPI*)(HWND);
using FnUpdateWindow = BOOL(WINAPI*)(HWND);
using FnMoveWindow = BOOL(WINAPI*)(HWND, int, int, int, int, BOOL);
using FnGetClientRect = BOOL(WINAPI*)(HWND, LPRECT);
using FnClientToScreen = BOOL(WINAPI*)(HWND, LPPOINT);
using FnGetCursorPos = BOOL(WINAPI*)(LPPOINT);
using FnSetCursorPos = BOOL(WINAPI*)(int, int);
using FnShowCursor = int(WINAPI*)(BOOL);
using FnGetAsyncKeyState = SHORT(WINAPI*)(int);
using FnGetKeyState = SHORT(WINAPI*)(int);
using FnMessageBoxA = int(WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);

using FnBassInit = BOOL(WINAPI*)(int, DWORD, DWORD, HWND);
using FnBassSetVolume = BOOL(WINAPI*)(DWORD);
using FnBassSetGlobalVolumes = BOOL(WINAPI*)(int, int, int);
using FnBassSlideVolume = BOOL(WINAPI*)(int, int, int);

using FnBinkSetSoundSystem = int32_t(WINAPI*)(void*, uint32_t);
using FnBinkOpen = void*(WINAPI*)(const char*, uint32_t);
using FnBinkClose = void(WINAPI*)(void*);
using FnBinkDoFrame = int32_t(WINAPI*)(void*);
using FnBinkCopyToBuffer = int32_t(WINAPI*)(void*, void*, int32_t, uint32_t, uint32_t, uint32_t, uint32_t);
using FnBinkSetSoundOnOff = int32_t(WINAPI*)(void*, int32_t);
using FnBinkGoto = void(WINAPI*)(void*, uint32_t, int32_t);
using FnBinkGetKeyFrame = uint32_t(WINAPI*)(void*, uint32_t, int32_t);
using FnBinkNextFrame = void(WINAPI*)(void*);

FnGetDriveTypeA g_origGetDriveTypeA = nullptr;
FnGetVolumeInformationA g_origGetVolumeInformationA = nullptr;
FnCreateFileA g_origCreateFileA = nullptr;
FnGetFileAttributesA g_origGetFileAttributesA = nullptr;
FnFindFirstFileA g_origFindFirstFileA = nullptr;
FnSHGetValueA g_origSHGetValueA = nullptr;
FnRegOpenKeyExA g_origRegOpenKeyExA = nullptr;
FnRegQueryValueExA g_origRegQueryValueExA = nullptr;
FnRegCloseKey g_origRegCloseKey = nullptr;
FnRegisterClassExA g_origRegisterClassExA = nullptr;
FnDefWindowProcA g_origDefWindowProcA = nullptr;
FnCreateWindowExA g_origCreateWindowExA = nullptr;
FnSetWindowTextA g_origSetWindowTextA = nullptr;
FnShowWindow g_origShowWindow = nullptr;
FnSetFocus g_origSetFocus = nullptr;
FnSetForegroundWindow g_origSetForegroundWindow = nullptr;
FnUpdateWindow g_origUpdateWindow = nullptr;
FnMoveWindow g_origMoveWindow = nullptr;
FnGetClientRect g_origGetClientRect = nullptr;
FnClientToScreen g_origClientToScreen = nullptr;
FnGetCursorPos g_origGetCursorPos = nullptr;
FnSetCursorPos g_origSetCursorPos = nullptr;
FnShowCursor g_origShowCursor = nullptr;
FnGetAsyncKeyState g_origGetAsyncKeyState = nullptr;
FnGetKeyState g_origGetKeyState = nullptr;
FnMessageBoxA g_origMessageBoxA = nullptr;

FnBassInit g_origBassInit = nullptr;
FnBassSetVolume g_origBassSetVolume = nullptr;
FnBassSetGlobalVolumes g_origBassSetGlobalVolumes = nullptr;
FnBassSlideVolume g_origBassSlideVolume = nullptr;

FnBinkSetSoundSystem g_origBinkSetSoundSystem = nullptr;
FnBinkOpen g_origBinkOpen = nullptr;
FnBinkClose g_origBinkClose = nullptr;
FnBinkDoFrame g_origBinkDoFrame = nullptr;
FnBinkCopyToBuffer g_origBinkCopyToBuffer = nullptr;

bool raw_file_exists_no_hook(const char* path) {
    if (!path || path[0] == '\0') return false;
    const DWORD attrs = g_origGetFileAttributesA ? g_origGetFileAttributesA(path) : GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

void ensure_config_loaded() {
    std::call_once(g_configOnce, [] {
        const wchar_t* cmdLine = GetCommandLineW();
        g_cfg = load_runtime_config(g_iniPathW, cmdLine ? std::wstring(cmdLine) : std::wstring{});

        if (!g_cfg.logFile.empty()) {
            std::wstring logPath = utf8_to_wstring(g_cfg.logFile);
            const bool isAbs = (logPath.size() >= 2 && logPath[1] == L':') ||
                               (logPath.size() >= 2 && logPath[0] == L'\\' && logPath[1] == L'\\');
            if (!isAbs && !g_exeDirA.empty()) {
                logPath = utf8_to_wstring(g_exeDirA) + L"\\" + logPath;
            }
            RuntimeLogger::instance().set_log_path(logPath);
        }
        RuntimeLogger::instance().logf(
            "Config loaded: %dx%d %s crt=%s lang=%s vwf=%d widescreen=%d fmv_subs=%d hd_2d=%d headless=%d cd=%c qa_dump='%s'",
            g_cfg.windowWidth, g_cfg.windowHeight, pixel_format_name(g_cfg.pixelFormat),
            crt_mode_name(g_cfg.crtMode), g_cfg.language.c_str(), g_cfg.vwf ? 1 : 0,
            g_cfg.widescreen ? 1 : 0, g_cfg.fmvSubtitles ? 1 : 0, g_cfg.hd2d ? 1 : 0,
            g_cfg.headless ? 1 : 0, g_cfg.virtualCdDrive, g_cfg.qaDumpDir.c_str());
    });
}

void ensure_runtime_assets_loaded() {
    ensure_config_loaded();
    std::call_once(g_assetsOnce, [] {
        if (!g_isHsjHost || g_gameRootA.empty()) return;

        if (g_cfg.hd2d) {
            std::string hdReason;
            if (init_hsj_hd2d_pack(g_gameRootA, &hdReason)) {
                const Hd2dStats st = get_hd2d_stats();
                RuntimeLogger::instance().logf(
                    "Loaded Bucket-B 4x HD manifest (%llu SF2, %llu JPG) from %s\\hd\\bucket_b_manifest.json",
                    static_cast<unsigned long long>(st.sf2EntriesLoaded),
                    static_cast<unsigned long long>(st.jpgEntriesLoaded),
                    g_gameRootA.c_str());
            } else {
                RuntimeLogger::instance().logf("Bucket-B 4x HD manifest skipped: %s", hdReason.c_str());
            }
        }

        if (lower_ascii(g_cfg.language) == "en" && g_cfg.fmvSubtitles) {
            const std::string sub1 = g_gameRootA + "\\en\\hsj_fmv_subtitles.json";
            const std::string sub2 = g_gameRootA + "\\en\\Multimedia\\Mov\\hsj_fmv_subtitles.json";
            const std::string& subChosen = raw_file_exists_no_hook(sub1.c_str()) ? sub1 : sub2;
            if (raw_file_exists_no_hook(subChosen.c_str())) {
                std::string subErr;
                FmvSubtitleCatalog loaded;
                if (load_fmv_subtitles_from_file(subChosen, loaded, &subErr)) {
                    std::lock_guard<std::mutex> blk(g_binkMutex);
                    g_fmvSubtitles = std::move(loaded);
                    RuntimeLogger::instance().logf(
                        "Loaded FMV subtitles from %s (%u movies)",
                        subChosen.c_str(),
                        static_cast<unsigned>(g_fmvSubtitles.movies.size()));
                } else {
                    RuntimeLogger::instance().logf("FMV subtitles load failed (%s): %s", subChosen.c_str(), subErr.c_str());
                }
            }
        }
    });
}

bool apply_nocd_and_l10n_path(LPCSTR lpFileName, bool isWriteOperation, std::string& outPath) {
    ensure_config_loaded();
    if (!lpFileName || lpFileName[0] == '\0') return false;

    std::string rewritten;
    const bool didCdRewrite = rewrite_nocd_path(lpFileName, g_gameRootA, rewritten);
    const char* effective = didCdRewrite ? rewritten.c_str() : lpFileName;

    std::string localized;
    if (resolve_hsj_overlay_path(
            effective, g_exeDirA, g_gameRootA, g_cfg.language, isWriteOperation, localized, raw_file_exists_no_hook)) {
        outPath = std::move(localized);
        return true;
    }
    if (didCdRewrite) {
        outPath = std::move(rewritten);
        return true;
    }
    return false;
}

bool matches_virtual_cd_root(LPCSTR rootPath) {
    if (!rootPath || rootPath[0] == '\0' || rootPath[1] != ':') return false;
    const char drv = static_cast<char>(std::toupper(static_cast<unsigned char>(rootPath[0])));
    return drv == g_cfg.virtualCdDrive;
}

void compute_window_rect(int clientW, int clientH, bool fullscreen, bool headless, DWORD& outStyle, RECT& outRect) {
    if (headless) {
        outStyle = WS_POPUP;
        outRect = RECT{0, 0, std::max(640, clientW), std::max(480, clientH)};
        return;
    }

    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(MONITORINFO);
    GetMonitorInfoW(mon, &mi);

    if (fullscreen) {
        outStyle = WS_POPUP | WS_VISIBLE;
        outRect = mi.rcMonitor;
        return;
    }

    outStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    const int w = std::min(clientW, workW);
    const int h = std::min(clientH, workH);
    RECT adj{0, 0, w, h};
    AdjustWindowRect(&adj, outStyle, FALSE);
    const int fullW = std::min(static_cast<int>(adj.right - adj.left), workW);
    const int fullH = std::min(static_cast<int>(adj.bottom - adj.top), workH);
    const int x = mi.rcWork.left + std::max(0, (workW - fullW) / 2);
    const int y = mi.rcWork.top + std::max(0, (workH - fullH) / 2);
    outRect = RECT{x, y, x + fullW, y + fullH};
}

void ensure_presenter_initialized(HWND hwnd) {
    ensure_config_loaded();
    if (g_presenterActive.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> initLock(g_presenterInitMutex);
    if (g_presenterActive.load(std::memory_order_acquire)) return;

    HWND curMain = g_gameHwnd.load(std::memory_order_acquire);
    HWND target = hwnd ? hwnd : curMain;
    if (!target && !g_cfg.headless) return;
    if (target && !curMain) {
        g_gameHwnd.store(target, std::memory_order_release);
    }

    auto onExit = [target]() {
        HWND h = g_gameHwnd.load(std::memory_order_acquire);
        if (!h) h = target;
        if (h) {
            PostMessageW(h, WM_CLOSE, 0, 0);
        }
    };

    if (get_presenter().init_window(target, g_cfg, onExit)) {
        g_presenterActive.store(true, std::memory_order_release);
        RuntimeLogger::instance().logf(
            "D3D11Presenter initialized (hwnd=%p headless=%d warp=%d)",
            target, g_cfg.headless ? 1 : 0, get_presenter().is_warp() ? 1 : 0);
    } else {
        RuntimeLogger::instance().logf("D3D11Presenter init failed: %s", get_presenter().last_error().c_str());
    }
}

LRESULT CALLBACK Hook_WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            if (g_presenterActive.load(std::memory_order_acquire)) return 1;
            break;

        case WM_SIZE:
            if (!g_cfg.headless && g_presenterActive.load(std::memory_order_acquire) && wParam != SIZE_MINIMIZED) {
                const int w = LOWORD(lParam);
                const int h = HIWORD(lParam);
                if (w > 0 && h > 0) get_presenter().resize(w, h);
            }
            break;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (g_cfg.headless && wParam < 256u) {
                g_headlessKeyDown[static_cast<size_t>(wParam)].store(1u, std::memory_order_relaxed);
            }
            if (msg == WM_KEYDOWN && g_presenterActive.load(std::memory_order_acquire)) {
                if (wParam == VK_F11) {
                    toggle_borderless_fullscreen(hwnd, g_cfg.headless, g_isFullscreen, g_savedPlacement);
                    return 0;
                }
                if (wParam == VK_F9) {
                    const CrtMode m = get_presenter().cycle_crt_mode();
                    RuntimeLogger::instance().logf("CRT mode switched to %s", crt_mode_name(m));
                    return 0;
                }
            }
            break;

        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (g_cfg.headless && wParam < 256u) {
                g_headlessKeyDown[static_cast<size_t>(wParam)].store(0u, std::memory_order_relaxed);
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
                ViewportRect vp{};
                int logW = kOriginalWidth, logH = kOriginalHeight;
                get_presenter().active_geometry(vp, logW, logH);
                const Point2i pt = remap_mouse_to_engine(wx, wy, vp, logW, logH);
                if (g_cfg.headless) {
                    g_headlessCursorX.store(pt.x, std::memory_order_relaxed);
                    g_headlessCursorY.store(pt.y, std::memory_order_relaxed);
                    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
                        g_headlessKeyDown[VK_LBUTTON].store(1u, std::memory_order_relaxed);
                    } else if (msg == WM_LBUTTONUP) {
                        g_headlessKeyDown[VK_LBUTTON].store(0u, std::memory_order_relaxed);
                    } else if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) {
                        g_headlessKeyDown[VK_RBUTTON].store(1u, std::memory_order_relaxed);
                    } else if (msg == WM_RBUTTONUP) {
                        g_headlessKeyDown[VK_RBUTTON].store(0u, std::memory_order_relaxed);
                    }
                }
                lParam = MAKELPARAM(pt.x, pt.y);
            }
            break;

        case WM_CLOSE:
            if (g_origWndProc) {
                CallWindowProcW(g_origWndProc, hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
            }
            break;

        case WM_DESTROY:
            if (g_presenterActive.exchange(false, std::memory_order_acq_rel)) {
                if (D3D11Presenter* p = g_presenter.load(std::memory_order_acquire)) {
                    p->shutdown();
                }
            }
            if (hwnd == g_gameHwnd.load(std::memory_order_acquire)) {
                g_gameHwnd.store(nullptr, std::memory_order_release);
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

// --- KERNEL32 No-CD ("PLAY_DISC") & en/ Overlay hooks ---

UINT WINAPI Hook_GetDriveTypeA(LPCSTR lpRootPathName) {
    ensure_config_loaded();
    if (matches_virtual_cd_root(lpRootPathName)) {
        return DRIVE_CDROM;
    }
    const UINT realType = g_origGetDriveTypeA ? g_origGetDriveTypeA(lpRootPathName) : DRIVE_NO_ROOT_DIR;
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
        fill_virtual_volume_info(
            lpVolumeNameBuffer, nVolumeNameSize,
            lpVolumeSerialNumber, lpMaximumComponentLength, lpFileSystemFlags,
            lpFileSystemNameBuffer, nFileSystemNameSize);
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
    const bool isWrite =
        (dwDesiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) != 0 ||
        (dwCreationDisposition == CREATE_ALWAYS || dwCreationDisposition == CREATE_NEW || dwCreationDisposition == TRUNCATE_EXISTING);
    std::string rewritten;
    const LPCSTR effective = apply_nocd_and_l10n_path(lpFileName, isWrite, rewritten) ? rewritten.c_str() : lpFileName;
    HANDLE h = g_origCreateFileA
                   ? g_origCreateFileA(effective, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile)
                   : INVALID_HANDLE_VALUE;
    if (!isWrite && h != INVALID_HANDLE_VALUE && effective && g_cfg.hd2d) {
        notify_hsj_map_dat_opened(effective);
    }
    return h;
}

DWORD WINAPI Hook_GetFileAttributesA(LPCSTR lpFileName) {
    std::string rewritten;
    const LPCSTR effective = apply_nocd_and_l10n_path(lpFileName, false, rewritten) ? rewritten.c_str() : lpFileName;
    return g_origGetFileAttributesA ? g_origGetFileAttributesA(effective) : INVALID_FILE_ATTRIBUTES;
}

HANDLE WINAPI Hook_FindFirstFileA(LPCSTR lpFileName, LPWIN32_FIND_DATAA lpFindFileData) {
    std::string rewritten;
    const LPCSTR effective = apply_nocd_and_l10n_path(lpFileName, false, rewritten) ? rewritten.c_str() : lpFileName;
    return g_origFindFirstFileA ? g_origFindFirstFileA(effective, lpFindFileData) : INVALID_HANDLE_VALUE;
}

// --- Virtual Registry hooks (HKLM\SOFTWARE\Dynasty) ---

DWORD WINAPI Hook_SHGetValueA(
    HKEY hkey,
    LPCSTR pszSubKey,
    LPCSTR pszValue,
    DWORD* pdwType,
    void* pvData,
    DWORD* pcbData) {
    ensure_config_loaded();
    if (!is_virtual_registry_key(pszSubKey)) {
        return g_origSHGetValueA ? g_origSHGetValueA(hkey, pszSubKey, pszValue, pdwType, pvData, pcbData) : ERROR_FILE_NOT_FOUND;
    }
    const std::string val = resolve_hsj_registry_value(pszValue, g_gameRootA, g_exeDirA);
    if (pdwType) *pdwType = REG_SZ;
    const DWORD needed = static_cast<DWORD>(val.size() + 1u);
    if (!pvData || !pcbData) {
        if (pcbData) *pcbData = needed;
        return ERROR_SUCCESS;
    }
    if (*pcbData < needed) {
        *pcbData = needed;
        return ERROR_MORE_DATA;
    }
    std::memcpy(pvData, val.c_str(), needed);
    *pcbData = needed;
    return ERROR_SUCCESS;
}

LSTATUS WINAPI Hook_RegOpenKeyExA(HKEY hKey, LPCSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult) {
    ensure_config_loaded();
    if (is_virtual_registry_key(lpSubKey)) {
        if (phkResult) *phkResult = virtual_reg_handle();
        return ERROR_SUCCESS;
    }
    return g_origRegOpenKeyExA ? g_origRegOpenKeyExA(hKey, lpSubKey, ulOptions, samDesired, phkResult) : ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI Hook_RegQueryValueExA(
    HKEY hKey,
    LPCSTR lpValueName,
    LPDWORD lpReserved,
    LPDWORD lpType,
    LPBYTE lpData,
    LPDWORD lpcbData) {
    if (hKey == virtual_reg_handle()) {
        const std::string val = resolve_hsj_registry_value(lpValueName, g_gameRootA, g_exeDirA);
        if (lpType) *lpType = REG_SZ;
        const DWORD needed = static_cast<DWORD>(val.size() + 1u);
        if (!lpData || !lpcbData) {
            if (lpcbData) *lpcbData = needed;
            return ERROR_SUCCESS;
        }
        if (*lpcbData < needed) {
            *lpcbData = needed;
            return ERROR_MORE_DATA;
        }
        std::memcpy(lpData, val.c_str(), needed);
        *lpcbData = needed;
        return ERROR_SUCCESS;
    }
    return g_origRegQueryValueExA
               ? g_origRegQueryValueExA(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData)
               : ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI Hook_RegCloseKey(HKEY hKey) {
    if (hKey == virtual_reg_handle()) return ERROR_SUCCESS;
    return g_origRegCloseKey ? g_origRegCloseKey(hKey) : ERROR_SUCCESS;
}

// --- USER32 Big5->UTF-16 & Headless hooks ---

ATOM WINAPI Hook_RegisterClassExA(const WNDCLASSEXA* wc) {
    ensure_runtime_assets_loaded();
    if (!wc) return 0;
    WNDCLASSEXW wcw{};
    wcw.cbSize = sizeof(WNDCLASSEXW);
    wcw.style = wc->style;
    wcw.lpfnWndProc = wc->lpfnWndProc;
    wcw.cbClsExtra = wc->cbClsExtra;
    wcw.cbWndExtra = wc->cbWndExtra;
    wcw.hInstance = wc->hInstance;
    wcw.hIcon = wc->hIcon;
    wcw.hCursor = wc->hCursor;
    wcw.hbrBackground = wc->hbrBackground;
    wcw.hIconSm = wc->hIconSm;

    std::wstring menuW;
    if (wc->lpszMenuName && !IS_INTRESOURCE(wc->lpszMenuName)) {
        menuW = big5_to_utf16(wc->lpszMenuName);
        wcw.lpszMenuName = menuW.c_str();
    } else {
        wcw.lpszMenuName = reinterpret_cast<LPCWSTR>(wc->lpszMenuName);
    }

    std::wstring clsW;
    if (wc->lpszClassName && !IS_INTRESOURCE(wc->lpszClassName)) {
        clsW = big5_to_utf16(wc->lpszClassName);
        wcw.lpszClassName = clsW.c_str();
    } else {
        wcw.lpszClassName = reinterpret_cast<LPCWSTR>(wc->lpszClassName);
    }
    return RegisterClassExW(&wcw);
}

LRESULT WINAPI Hook_DefWindowProcA(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    return DefWindowProcW(hwnd, msg, wParam, lParam);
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
    ensure_runtime_assets_loaded();

    std::wstring clsW;
    LPCWSTR clsPtr = nullptr;
    if (lpClassName && !IS_INTRESOURCE(lpClassName)) {
        clsW = big5_to_utf16(lpClassName);
        clsPtr = clsW.c_str();
    } else {
        clsPtr = reinterpret_cast<LPCWSTR>(lpClassName);
    }

    std::wstring titleW = (lower_ascii(g_cfg.language) == "en")
                              ? std::wstring(L"Tiandi Jie Gaiden: Huan Shen Jie")
                              : big5_to_utf16(lpWindowName);
    if (titleW.empty()) {
        titleW = L"Tiandi Jie Gaiden: Huan Shen Jie";
    }

    DWORD finalExStyle = dwExStyle;
    DWORD finalStyle = dwStyle;
    int finalX = X, finalY = Y, finalW = nWidth, finalH = nHeight;
    const bool isTopLevel = (hWndParent == nullptr);

    if (isTopLevel) {
        RECT winRect{};
        compute_window_rect(g_cfg.windowWidth, g_cfg.windowHeight, g_cfg.fullscreen, g_cfg.headless, finalStyle, winRect);
        finalX = winRect.left;
        finalY = winRect.top;
        finalW = winRect.right - winRect.left;
        finalH = winRect.bottom - winRect.top;
        if (g_cfg.headless) {
            finalExStyle &= ~WS_EX_TOPMOST;
            finalExStyle |= WS_EX_NOACTIVATE;
            finalStyle &= ~WS_VISIBLE;
        }
        g_isFullscreen = g_cfg.fullscreen && !g_cfg.headless;
        if (g_isFullscreen) {
            RECT restRect{};
            DWORD restStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
            compute_window_rect(g_cfg.windowWidth, g_cfg.windowHeight, false, false, restStyle, restRect);
            g_savedPlacement.length = sizeof(WINDOWPLACEMENT);
            g_savedPlacement.showCmd = SW_SHOWNORMAL;
            g_savedPlacement.rcNormalPosition = restRect;
        }
    }

    const bool shouldCaptureMain = isTopLevel && (g_gameHwnd.load(std::memory_order_acquire) == nullptr);
    if (shouldCaptureMain) {
        g_capturingMainWindow = true;
        g_cbtCreateHook = SetWindowsHookExW(WH_CBT, &CbtCreateMainWindowProc, nullptr, GetCurrentThreadId());
    }

    HWND hwnd = CreateWindowExW(
        finalExStyle, clsPtr, titleW.c_str(), finalStyle,
        finalX, finalY, finalW, finalH, hWndParent, hMenu, hInstance, lpParam);

    if (shouldCaptureMain) {
        if (g_cbtCreateHook) {
            UnhookWindowsHookEx(g_cbtCreateHook);
            g_cbtCreateHook = nullptr;
        }
        g_capturingMainWindow = false;
    }

    if (hwnd && shouldCaptureMain) {
        if (g_gameHwnd.load(std::memory_order_acquire) == nullptr) {
            g_gameHwnd.store(hwnd, std::memory_order_release);
            WNDPROC prevProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Hook_WndProc)));
            if (prevProc && prevProc != &Hook_WndProc) {
                g_origWndProc = prevProc;
            }
        }
        RuntimeLogger::instance().logf(
            "Main window created hwnd=%p %dx%d headless=%d",
            hwnd, finalW, finalH, g_cfg.headless ? 1 : 0);
        ensure_presenter_initialized(hwnd);
    } else if (!hwnd && shouldCaptureMain) {
        shutdown_runtime_hooks();
        g_gameHwnd.store(nullptr, std::memory_order_release);
        g_origWndProc = nullptr;
    }
    return hwnd;
}

BOOL WINAPI Hook_SetWindowTextA(HWND hWnd, LPCSTR lpString) {
    const std::wstring w = big5_to_utf16(lpString);
    return SetWindowTextW(hWnd, w.c_str());
}

BOOL WINAPI Hook_ShowWindow(HWND hWnd, int nCmdShow) {
    ensure_config_loaded();
    if (g_cfg.headless && hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        return TRUE;
    }
    return g_origShowWindow ? g_origShowWindow(hWnd, nCmdShow) : ShowWindow(hWnd, nCmdShow);
}

HWND WINAPI Hook_SetFocus(HWND hWnd) {
    ensure_config_loaded();
    if (g_cfg.headless && hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        return hWnd;
    }
    return g_origSetFocus ? g_origSetFocus(hWnd) : SetFocus(hWnd);
}

BOOL WINAPI Hook_SetForegroundWindow(HWND hWnd) {
    ensure_config_loaded();
    if (g_cfg.headless && hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        return TRUE;
    }
    return g_origSetForegroundWindow ? g_origSetForegroundWindow(hWnd) : SetForegroundWindow(hWnd);
}

BOOL WINAPI Hook_UpdateWindow(HWND hWnd) {
    ensure_config_loaded();
    if (g_cfg.headless && hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        return TRUE;
    }
    return g_origUpdateWindow ? g_origUpdateWindow(hWnd) : UpdateWindow(hWnd);
}

BOOL WINAPI Hook_MoveWindow(HWND hWnd, int X, int Y, int nWidth, int nHeight, BOOL bRepaint) {
    ensure_config_loaded();
    if (hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        return TRUE;
    }
    return g_origMoveWindow ? g_origMoveWindow(hWnd, X, Y, nWidth, nHeight, bRepaint) : MoveWindow(hWnd, X, Y, nWidth, nHeight, bRepaint);
}

BOOL WINAPI Hook_GetClientRect(HWND hWnd, LPRECT lpRect) {
    if (lpRect && hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        const bool active = g_presenterActive.load(std::memory_order_acquire);
        const int logW = active ? get_presenter().active_logical_width() : kOriginalWidth;
        const int logH = active ? get_presenter().active_logical_height() : kOriginalHeight;
        lpRect->left = 0;
        lpRect->top = 0;
        lpRect->right = (logW > 0) ? logW : kOriginalWidth;
        lpRect->bottom = (logH > 0) ? logH : kOriginalHeight;
        return TRUE;
    }
    return g_origGetClientRect ? g_origGetClientRect(hWnd, lpRect) : GetClientRect(hWnd, lpRect);
}

BOOL WINAPI Hook_ClientToScreen(HWND hWnd, LPPOINT lpPoint) {
    if (lpPoint && hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        return TRUE;
    }
    return g_origClientToScreen ? g_origClientToScreen(hWnd, lpPoint) : ClientToScreen(hWnd, lpPoint);
}

BOOL WINAPI Hook_GetCursorPos(LPPOINT lpPoint) {
    ensure_config_loaded();
    if (!lpPoint) return FALSE;
    if (g_cfg.headless) {
        lpPoint->x = g_headlessCursorX.load(std::memory_order_relaxed);
        lpPoint->y = g_headlessCursorY.load(std::memory_order_relaxed);
        return TRUE;
    }
    const BOOL ok = g_origGetCursorPos ? g_origGetCursorPos(lpPoint) : GetCursorPos(lpPoint);
    HWND hwnd = g_gameHwnd.load(std::memory_order_acquire);
    if (ok && hwnd && g_presenterActive.load(std::memory_order_acquire)) {
        POINT clientPt = *lpPoint;
        if (ScreenToClient(hwnd, &clientPt)) {
            ViewportRect vp{};
            int logW = kOriginalWidth, logH = kOriginalHeight;
            get_presenter().active_geometry(vp, logW, logH);
            const Point2i eng = remap_mouse_to_engine(clientPt.x, clientPt.y, vp, logW, logH);
            lpPoint->x = eng.x;
            lpPoint->y = eng.y;
        }
    }
    return ok;
}

BOOL WINAPI Hook_SetCursorPos(int X, int Y) {
    ensure_config_loaded();
    if (g_cfg.headless) return TRUE;
    int screenX = X;
    int screenY = Y;
    HWND hwnd = g_gameHwnd.load(std::memory_order_acquire);
    if (hwnd && g_presenterActive.load(std::memory_order_acquire)) {
        ViewportRect vp{};
        int logW = kOriginalWidth, logH = kOriginalHeight;
        get_presenter().active_geometry(vp, logW, logH);
        const Point2i clientPt = remap_engine_to_mouse(X, Y, vp, logW, logH);
        POINT pt{clientPt.x, clientPt.y};
        const BOOL mapped = g_origClientToScreen ? g_origClientToScreen(hwnd, &pt) : ClientToScreen(hwnd, &pt);
        if (mapped) {
            screenX = pt.x;
            screenY = pt.y;
        }
    }
    return g_origSetCursorPos ? g_origSetCursorPos(screenX, screenY) : SetCursorPos(screenX, screenY);
}

int WINAPI Hook_ShowCursor(BOOL bShow) {
    ensure_config_loaded();
    if (g_cfg.headless) return bShow ? 0 : -1;
    return g_origShowCursor ? g_origShowCursor(bShow) : ShowCursor(bShow);
}

bool is_headless_vkey_down(int vKey) {
    if (vKey < 0 || vKey >= 256) return false;
    if (g_headlessKeyDown[static_cast<size_t>(vKey)].load(std::memory_order_relaxed) != 0u) return true;
    if (vKey == VK_LCONTROL || vKey == VK_RCONTROL) {
        return g_headlessKeyDown[VK_CONTROL].load(std::memory_order_relaxed) != 0u;
    }
    if (vKey == VK_CONTROL) {
        return g_headlessKeyDown[VK_LCONTROL].load(std::memory_order_relaxed) != 0u ||
               g_headlessKeyDown[VK_RCONTROL].load(std::memory_order_relaxed) != 0u;
    }
    return false;
}

SHORT WINAPI Hook_GetAsyncKeyState(int vKey) {
    ensure_config_loaded();
    if (g_cfg.headless) {
        return is_headless_vkey_down(vKey) ? static_cast<SHORT>(0x8001) : static_cast<SHORT>(0);
    }
    return g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vKey) : GetAsyncKeyState(vKey);
}

SHORT WINAPI Hook_GetKeyState(int vKey) {
    ensure_config_loaded();
    if (g_cfg.headless) {
        return is_headless_vkey_down(vKey) ? static_cast<SHORT>(0x8000) : static_cast<SHORT>(0);
    }
    return g_origGetKeyState ? g_origGetKeyState(vKey) : GetKeyState(vKey);
}

int WINAPI Hook_MessageBoxA(HWND hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType) {
    ensure_config_loaded();
    const std::wstring textW = big5_to_utf16(lpText);
    const std::wstring capW = big5_to_utf16(lpCaption);
    RuntimeLogger::instance().logf("MessageBoxA intercepted: caption='%s' text='%s'", wide_to_utf8(capW).c_str(), wide_to_utf8(textW).c_str());
    if (g_cfg.headless) {
        if ((uType & MB_YESNO) != 0 || (uType & MB_YESNOCANCEL) != 0) return IDNO;
        return IDOK;
    }
    return MessageBoxW(hWnd, textW.c_str(), capW.c_str(), uType);
}

// --- Bass.dll & binkw32.dll Silent Headless + FMV Subtitle hooks ---

BOOL WINAPI Hook_BassInit(int device, DWORD freq, DWORD flags, HWND win) {
    ensure_config_loaded();
    if (!g_origBassInit) return FALSE;
    if (g_cfg.headless) {
        BOOL ok = g_origBassInit(-2, freq, flags, win);
        if (!ok) {
            ok = g_origBassInit(0, freq, flags, win);
        }
        if (g_origBassSetVolume) g_origBassSetVolume(0u);
        if (g_origBassSetGlobalVolumes) g_origBassSetGlobalVolumes(0, 0, 0);
        RuntimeLogger::instance().logf("BASS_Init muted for headless mode (ok=%d)", ok ? 1 : 0);
        return ok;
    }
    return g_origBassInit(device, freq, flags, win);
}

BOOL WINAPI Hook_BassSetVolume(DWORD volume) {
    ensure_config_loaded();
    if (!g_origBassSetVolume) return TRUE;
    return g_origBassSetVolume(g_cfg.headless ? 0u : volume);
}

BOOL WINAPI Hook_BassSetGlobalVolumes(int musvol, int samvol, int strvol) {
    ensure_config_loaded();
    if (!g_origBassSetGlobalVolumes) return TRUE;
    if (g_cfg.headless) return g_origBassSetGlobalVolumes(0, 0, 0);
    return g_origBassSetGlobalVolumes(musvol, samvol, strvol);
}

BOOL WINAPI Hook_BassSlideVolume(int musvol, int samvol, int strvol) {
    ensure_config_loaded();
    if (!g_origBassSlideVolume) return TRUE;
    if (g_cfg.headless) return g_origBassSlideVolume(0, 0, 0);
    return g_origBassSlideVolume(musvol, samvol, strvol);
}

int32_t WINAPI Hook_BinkSetSoundSystem(void* openFn, uint32_t param) {
    ensure_config_loaded();
    if (g_cfg.headless) {
        RuntimeLogger::instance().logf("_BinkSetSoundSystem@8 suppressed for silent headless mode");
        return 1;
    }
    return g_origBinkSetSoundSystem ? g_origBinkSetSoundSystem(openFn, param) : 1;
}

void* WINAPI Hook_BinkOpen(const char* name, uint32_t flags) {
    ensure_runtime_assets_loaded();
    std::string qaOverridePath;
    bool didQaMovieOverride = false;
    if (g_cfg.headless && !g_cfg.qaMovie.empty()) {
        if (!g_qaMovieRedirected.exchange(true, std::memory_order_acq_rel)) {
            if (is_safe_qa_movie_basename(g_cfg.qaMovie)) {
                qaOverridePath = (!g_gameRootA.empty() ? (g_gameRootA + "\\Multimedia\\Mov\\") : std::string("..\\Multimedia\\Mov\\")) + g_cfg.qaMovie;
                didQaMovieOverride = true;
                RuntimeLogger::instance().logf(
                    "_BinkOpen@8 '%s' redirected via --qa-movie -> '%s' (frame=%d)",
                    name ? name : "", qaOverridePath.c_str(), g_cfg.qaMovieFrame);
            } else {
                RuntimeLogger::instance().logf("_BinkOpen@8 ignored unsafe --qa-movie='%s'", g_cfg.qaMovie.c_str());
            }
        }
    }
    if (!didQaMovieOverride && g_cfg.headless && g_cfg.qaSkipIntro) {
        RuntimeLogger::instance().logf("_BinkOpen@8 '%s' skipped via --qa-skip-intro", name ? name : "");
        return nullptr;
    }
    const char* reqName = didQaMovieOverride ? qaOverridePath.c_str() : name;
    std::string rewritten;
    const char* effective = apply_nocd_and_l10n_path(reqName, false, rewritten) ? rewritten.c_str() : reqName;
    void* hBink = g_origBinkOpen ? g_origBinkOpen(effective, flags) : nullptr;
    if (hBink) {
        clear_active_hd_quads();
        RuntimeLogger::instance().logf("_BinkOpen@8 '%s' -> %p", effective ? effective : "", hBink);
        {
            std::lock_guard<std::mutex> blk(g_binkMutex);
            g_activeBinkHandle = hBink;
            g_activeBinkMovie = effective ? std::string(effective) : std::string{};
            g_binkFrameNum.store(0, std::memory_order_relaxed);
            g_binkActive.store(true, std::memory_order_release);
            if (didQaMovieOverride && g_cfg.qaMovieFrame > 1) {
                g_pendingQaSeekHandle = hBink;
                g_pendingQaSeekFrame = g_cfg.qaMovieFrame;
            } else {
                g_pendingQaSeekHandle = nullptr;
                g_pendingQaSeekFrame = 0;
            }
        }
        if (g_cfg.headless) {
            if (HMODULE binkMod = GetModuleHandleA("binkw32.dll")) {
                auto pSetSound = reinterpret_cast<FnBinkSetSoundOnOff>(GetProcAddress(binkMod, "_BinkSetSoundOnOff@8"));
                if (pSetSound) {
                    pSetSound(hBink, 0);
                }
            }
        }
    }
    return hBink;
}

void WINAPI Hook_BinkClose(void* hBink) {
    if (hBink) {
        std::lock_guard<std::mutex> blk(g_binkMutex);
        if (hBink == g_pendingQaSeekHandle) {
            g_pendingQaSeekHandle = nullptr;
            g_pendingQaSeekFrame = 0;
        }
        if (hBink == g_activeBinkHandle) {
            g_activeBinkHandle = nullptr;
            g_activeBinkMovie.clear();
            g_binkActive.store(false, std::memory_order_release);
            g_binkFrameNum.store(0, std::memory_order_relaxed);
        }
    }
    if (g_origBinkClose) g_origBinkClose(hBink);
}

int32_t WINAPI Hook_BinkDoFrame(void* hBink) {
    const int32_t res = g_origBinkDoFrame ? g_origBinkDoFrame(hBink) : 0;
    if (hBink) {
        std::lock_guard<std::mutex> blk(g_binkMutex);
        if (hBink == g_activeBinkHandle) {
            const int nextFallback = g_binkFrameNum.load(std::memory_order_relaxed) + 1;
            const int fn = read_bink_frame_num_seh(hBink, nextFallback);
            g_binkFrameNum.store(fn, std::memory_order_relaxed);
            g_binkActive.store(true, std::memory_order_release);
        }
    }
    return res;
}

int32_t WINAPI Hook_BinkCopyToBuffer(
    void* hBink,
    void* dest,
    int32_t destPitch,
    uint32_t destHeight,
    uint32_t destX,
    uint32_t destY,
    uint32_t flags) {
    int seekTarget = 0;
    if (hBink) {
        std::lock_guard<std::mutex> blk(g_binkMutex);
        if (hBink == g_pendingQaSeekHandle && g_pendingQaSeekFrame > 1) {
            seekTarget = g_pendingQaSeekFrame;
            g_pendingQaSeekHandle = nullptr;
            g_pendingQaSeekFrame = 0;
        }
    }
    if (seekTarget > 1 && g_origBinkDoFrame && g_origBinkCopyToBuffer) {
        const uint32_t totalFrames = read_bink_total_frames_seh(hBink);
        const uint32_t clampedTarget = clamp_bink_seek_frame(seekTarget, totalFrames);
        if (clampedTarget > 1u) {
            if (HMODULE binkMod = GetModuleHandleA("binkw32.dll")) {
                auto pGoto = reinterpret_cast<FnBinkGoto>(GetProcAddress(binkMod, "_BinkGoto@12"));
                auto pKeyFrame = reinterpret_cast<FnBinkGetKeyFrame>(GetProcAddress(binkMod, "_BinkGetKeyFrame@12"));
                auto pNextFrame = reinterpret_cast<FnBinkNextFrame>(GetProcAddress(binkMod, "_BinkNextFrame@4"));
                if (pGoto && pNextFrame) {
                    uint32_t kf = pKeyFrame ? pKeyFrame(hBink, clampedTarget, 0) : 1u;
                    if (kf < 1u || kf > clampedTarget) kf = 1u;
                    pGoto(hBink, kf, 1);
                    for (uint32_t f = kf; f < clampedTarget; ++f) {
                        g_origBinkDoFrame(hBink);
                        g_origBinkCopyToBuffer(hBink, dest, destPitch, destHeight, destX, destY, flags);
                        pNextFrame(hBink);
                    }
                    g_origBinkDoFrame(hBink);
                }
            }
        }
    }
    if (hBink) {
        std::lock_guard<std::mutex> blk(g_binkMutex);
        if (hBink == g_activeBinkHandle) {
            const int cur = g_binkFrameNum.load(std::memory_order_relaxed);
            const int fn = read_bink_frame_num_seh(hBink, std::max(1, cur));
            g_binkFrameNum.store(fn, std::memory_order_relaxed);
            g_binkActive.store(true, std::memory_order_release);
        }
    }
    return g_origBinkCopyToBuffer
               ? g_origBinkCopyToBuffer(hBink, dest, destPitch, destHeight, destX, destY, flags)
               : 0;
}

} // namespace

void install_runtime_hooks(HMODULE selfDll) {
    (void)selfDll;
    g_mainExe = GetModuleHandleA(nullptr);
    const HsjBinaryReport report = inspect_current_hsj_module(g_mainExe);
    g_binaryStatus = report.status;

    char exePathA[MAX_PATH] = {};
    const DWORD lenA = GetModuleFileNameA(g_mainExe, exePathA, static_cast<DWORD>(std::size(exePathA)));
    if (lenA > 0 && lenA < std::size(exePathA)) {
        std::string full(exePathA, lenA);
        const size_t slash = full.find_last_of("\\/");
        g_exeDirA = (slash == std::string::npos) ? std::string{} : full.substr(0, slash);
        const size_t parentSlash = g_exeDirA.find_last_of("\\/");
        g_gameRootA = (parentSlash == std::string::npos) ? g_exeDirA : g_exeDirA.substr(0, parentSlash);
    }

    wchar_t exePathW[MAX_PATH] = {};
    const DWORD lenW = GetModuleFileNameW(g_mainExe, exePathW, static_cast<DWORD>(std::size(exePathW)));
    if (lenW > 0 && lenW < std::size(exePathW)) {
        std::wstring fullW(exePathW, lenW);
        const size_t slash = fullW.find_last_of(L"\\/");
        const std::wstring dirW = (slash == std::wstring::npos) ? std::wstring{} : fullW.substr(0, slash);
        g_iniPathW = dirW + L"\\hsj_runtime.ini";
    }

    if (report.status == HsjBinaryStatus::NotHsjProcess) {
        g_isHsjHost = false;
        return;
    }

    if (report.status == HsjBinaryStatus::StarForceEncrypted) {
        g_isHsjHost = false;
        ensure_config_loaded();
        RuntimeLogger::instance().logf("PREFLIGHT BLOCKED: %s", report.summary.c_str());
        return;
    }

    g_isHsjHost = true;

    // Install IAT hooks cleanly on unpacked hsj PE32 (zero LoadLibrary, zero thread creation inside DllMain).
    patch_module_iat(g_mainExe, "KERNEL32.dll", "GetDriveTypeA", reinterpret_cast<void*>(&Hook_GetDriveTypeA), reinterpret_cast<void**>(&g_origGetDriveTypeA));
    patch_module_iat(g_mainExe, "KERNEL32.dll", "GetVolumeInformationA", reinterpret_cast<void*>(&Hook_GetVolumeInformationA), reinterpret_cast<void**>(&g_origGetVolumeInformationA));
    patch_module_iat(g_mainExe, "KERNEL32.dll", "CreateFileA", reinterpret_cast<void*>(&Hook_CreateFileA), reinterpret_cast<void**>(&g_origCreateFileA));
    patch_module_iat(g_mainExe, "KERNEL32.dll", "GetFileAttributesA", reinterpret_cast<void*>(&Hook_GetFileAttributesA), reinterpret_cast<void**>(&g_origGetFileAttributesA));
    patch_module_iat(g_mainExe, "KERNEL32.dll", "FindFirstFileA", reinterpret_cast<void*>(&Hook_FindFirstFileA), reinterpret_cast<void**>(&g_origFindFirstFileA));

    patch_module_iat(g_mainExe, "SHLWAPI.dll", "SHGetValueA", reinterpret_cast<void*>(&Hook_SHGetValueA), reinterpret_cast<void**>(&g_origSHGetValueA));
    patch_module_iat(g_mainExe, "ADVAPI32.dll", "RegOpenKeyExA", reinterpret_cast<void*>(&Hook_RegOpenKeyExA), reinterpret_cast<void**>(&g_origRegOpenKeyExA));
    patch_module_iat(g_mainExe, "ADVAPI32.dll", "RegQueryValueExA", reinterpret_cast<void*>(&Hook_RegQueryValueExA), reinterpret_cast<void**>(&g_origRegQueryValueExA));
    patch_module_iat(g_mainExe, "ADVAPI32.dll", "RegCloseKey", reinterpret_cast<void*>(&Hook_RegCloseKey), reinterpret_cast<void**>(&g_origRegCloseKey));

    patch_module_iat(g_mainExe, "USER32.dll", "RegisterClassExA", reinterpret_cast<void*>(&Hook_RegisterClassExA), reinterpret_cast<void**>(&g_origRegisterClassExA));
    patch_module_iat(g_mainExe, "USER32.dll", "DefWindowProcA", reinterpret_cast<void*>(&Hook_DefWindowProcA), reinterpret_cast<void**>(&g_origDefWindowProcA));
    patch_module_iat(g_mainExe, "USER32.dll", "CreateWindowExA", reinterpret_cast<void*>(&Hook_CreateWindowExA), reinterpret_cast<void**>(&g_origCreateWindowExA));
    patch_module_iat(g_mainExe, "USER32.dll", "SetWindowTextA", reinterpret_cast<void*>(&Hook_SetWindowTextA), reinterpret_cast<void**>(&g_origSetWindowTextA));
    patch_module_iat(g_mainExe, "USER32.dll", "ShowWindow", reinterpret_cast<void*>(&Hook_ShowWindow), reinterpret_cast<void**>(&g_origShowWindow));
    patch_module_iat(g_mainExe, "USER32.dll", "SetFocus", reinterpret_cast<void*>(&Hook_SetFocus), reinterpret_cast<void**>(&g_origSetFocus));
    patch_module_iat(g_mainExe, "USER32.dll", "SetForegroundWindow", reinterpret_cast<void*>(&Hook_SetForegroundWindow), reinterpret_cast<void**>(&g_origSetForegroundWindow));
    patch_module_iat(g_mainExe, "USER32.dll", "UpdateWindow", reinterpret_cast<void*>(&Hook_UpdateWindow), reinterpret_cast<void**>(&g_origUpdateWindow));
    patch_module_iat(g_mainExe, "USER32.dll", "MoveWindow", reinterpret_cast<void*>(&Hook_MoveWindow), reinterpret_cast<void**>(&g_origMoveWindow));
    patch_module_iat(g_mainExe, "USER32.dll", "GetClientRect", reinterpret_cast<void*>(&Hook_GetClientRect), reinterpret_cast<void**>(&g_origGetClientRect));
    patch_module_iat(g_mainExe, "USER32.dll", "ClientToScreen", reinterpret_cast<void*>(&Hook_ClientToScreen), reinterpret_cast<void**>(&g_origClientToScreen));
    patch_module_iat(g_mainExe, "USER32.dll", "GetCursorPos", reinterpret_cast<void*>(&Hook_GetCursorPos), reinterpret_cast<void**>(&g_origGetCursorPos));
    patch_module_iat(g_mainExe, "USER32.dll", "SetCursorPos", reinterpret_cast<void*>(&Hook_SetCursorPos), reinterpret_cast<void**>(&g_origSetCursorPos));
    patch_module_iat(g_mainExe, "USER32.dll", "ShowCursor", reinterpret_cast<void*>(&Hook_ShowCursor), reinterpret_cast<void**>(&g_origShowCursor));
    patch_module_iat(g_mainExe, "USER32.dll", "GetAsyncKeyState", reinterpret_cast<void*>(&Hook_GetAsyncKeyState), reinterpret_cast<void**>(&g_origGetAsyncKeyState));
    patch_module_iat(g_mainExe, "USER32.dll", "GetKeyState", reinterpret_cast<void*>(&Hook_GetKeyState), reinterpret_cast<void**>(&g_origGetKeyState));
    patch_module_iat(g_mainExe, "USER32.dll", "MessageBoxA", reinterpret_cast<void*>(&Hook_MessageBoxA), reinterpret_cast<void**>(&g_origMessageBoxA));

    patch_module_iat(g_mainExe, "Bass.dll", "BASS_Init", reinterpret_cast<void*>(&Hook_BassInit), reinterpret_cast<void**>(&g_origBassInit));
    patch_module_iat(g_mainExe, "Bass.dll", "BASS_SetVolume", reinterpret_cast<void*>(&Hook_BassSetVolume), reinterpret_cast<void**>(&g_origBassSetVolume));
    patch_module_iat(g_mainExe, "Bass.dll", "BASS_SetGlobalVolumes", reinterpret_cast<void*>(&Hook_BassSetGlobalVolumes), reinterpret_cast<void**>(&g_origBassSetGlobalVolumes));
    patch_module_iat(g_mainExe, "Bass.dll", "BASS_SlideVolume", reinterpret_cast<void*>(&Hook_BassSlideVolume), reinterpret_cast<void**>(&g_origBassSlideVolume));

    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkSetSoundSystem@8", reinterpret_cast<void*>(&Hook_BinkSetSoundSystem), reinterpret_cast<void**>(&g_origBinkSetSoundSystem));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkOpen@8", reinterpret_cast<void*>(&Hook_BinkOpen), reinterpret_cast<void**>(&g_origBinkOpen));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkClose@4", reinterpret_cast<void*>(&Hook_BinkClose), reinterpret_cast<void**>(&g_origBinkClose));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkDoFrame@4", reinterpret_cast<void*>(&Hook_BinkDoFrame), reinterpret_cast<void**>(&g_origBinkDoFrame));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkCopyToBuffer@28", reinterpret_cast<void*>(&Hook_BinkCopyToBuffer), reinterpret_cast<void**>(&g_origBinkCopyToBuffer));
}

DirectDrawCallbacks get_ddraw_callbacks() {
    ensure_runtime_assets_loaded();
    DirectDrawCallbacks cb;
    cb.pixelFormat = g_cfg.pixelFormat;
    cb.onCooperativeHwnd = [](HWND hwnd) {
        ensure_presenter_initialized(hwnd);
    };
    cb.onPresentFrame = [](const uint8_t* bgra8, const uint8_t* raw16, int raw16PitchBytes, int width, int height) {
        ensure_presenter_initialized(g_gameHwnd.load(std::memory_order_acquire));
        if (!g_presenterActive.load(std::memory_order_acquire) || !bgra8 || width <= 0 || height <= 0) {
            return;
        }

        const bool binkActive = g_binkActive.load(std::memory_order_acquire);
        std::string subText;
        bool subMask = false;
        if (binkActive && g_cfg.fmvSubtitles && lower_ascii(g_cfg.language) == "en") {
            std::lock_guard<std::mutex> blk(g_binkMutex);
            const int frameNum = g_binkFrameNum.load(std::memory_order_relaxed);
            if (!g_activeBinkMovie.empty() && frameNum > 0) {
                lookup_fmv_subtitle(g_fmvSubtitles, g_activeBinkMovie, frameNum, subText, subMask);
            }
        }

        std::vector<HdQuadDraw> hdQuads;
        if (binkActive) {
            clear_active_hd_quads();
        } else if (g_cfg.hd2d && raw16 && raw16PitchBytes >= width * 2) {
            consume_active_hd_quads(raw16, raw16PitchBytes, width, height, g_cfg.pixelFormat, hdQuads);
        }

        get_presenter().submit_frame_bgra8(
            bgra8, width, height,
            subText.empty() ? nullptr : &subText,
            subMask,
            hdQuads.empty() ? nullptr : &hdQuads);
    };
    return cb;
}

void shutdown_runtime_hooks() {
    if (g_presenterActive.exchange(false, std::memory_order_acq_rel)) {
        if (D3D11Presenter* p = g_presenter.load(std::memory_order_acquire)) {
            p->shutdown();
        }
    }
}

void notify_process_detach() {
    if (g_presenterActive.exchange(false, std::memory_order_acq_rel)) {
        if (D3D11Presenter* p = g_presenter.load(std::memory_order_acquire)) {
            p->request_stop();
        }
    }
}

bool is_safe_qa_movie_basename(const std::string& name) {
    if (name.empty() || name.size() > 64u) return false;
    if (name.find("..") != std::string::npos) return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

uint32_t clamp_bink_seek_frame(int requestedFrame, uint32_t totalFrames) {
    if (requestedFrame <= 1) return 1u;
    const uint32_t req = static_cast<uint32_t>(std::min(requestedFrame, 100000));
    if (totalFrames == 0u) return req;
    return std::min(req, totalFrames);
}

bool is_hsj_host_process() {
    return g_isHsjHost;
}

HsjBinaryStatus host_binary_status() {
    return g_binaryStatus;
}

} // namespace hsj
