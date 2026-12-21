#include "hooks.h"

#include "config.h"
#include "d3d11_presenter.h"
#include "fmv_subtitles.h"
#include "hd_texture_pack.h"
#include "iat_hook.h"
#include "input_mapper.h"
#include "l10n_hook.h"
#include "overlay_menu.h"
#include "pixel_math.h"
#include "runtime_util.h"
#include "widescreen_patch.h"

#include <windowsx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

namespace ychjl {
namespace {

constexpr uintptr_t kVirtualRegHandleVal = 0x5943484Au; // 'YCHJ'
HKEY virtual_reg_handle() {
    return reinterpret_cast<HKEY>(kVirtualRegHandleVal);
}

RuntimeConfig g_cfg{};
HMODULE g_mainExe = nullptr;
bool g_isYchjlHost = false;
std::string g_exeDirA;
std::string g_gameRootA;
std::wstring g_iniPathW;
std::once_flag g_configOnce;
std::once_flag g_l10nOnce;

// Immortal heap-allocated presenter so CRT atexit never joins threads or releases D3D11 COM under Loader Lock.
std::atomic<D3D11Presenter*> g_presenter{nullptr};
std::atomic<bool> g_presenterActive{false};
std::atomic<bool> g_exitRequested{false};
std::atomic<HWND> g_gameHwnd{nullptr};
std::mutex g_presenterInitMutex;
WNDPROC g_origWndProc = nullptr;
bool g_isBorderless = false;
bool g_iniSavePending = false;
bool g_exeStringsApplied = false;
WPARAM g_swallowNextKeyUpVk = 0;
bool g_swallowNextLButtonUp = false;
bool g_swallowNextRButtonUp = false;
constexpr UINT_PTR kGamepadTimerId = 0x544A02u;
XInputGamepad g_gamepad;
std::mutex g_gamepadMutex;
uint64_t g_lastPadPollMs = 0u;
std::atomic<bool> g_hasVirtualCursor{false};
std::atomic<int> g_virtualCursorClientX{960};
std::atomic<int> g_virtualCursorClientY{540};
std::atomic<int> g_virtualCursorEngX{320};
std::atomic<int> g_virtualCursorEngY{240};
std::array<bool, kMaxControlActions> g_prevPadActionDown{};
thread_local bool g_inInputSynth = false;
OverlayMenu g_overlayMenu;
std::atomic<bool> g_widescreenApplied{false};
std::atomic<int> g_activeCropX{0};
WINDOWPLACEMENT g_savedPlacement{sizeof(WINDOWPLACEMENT)};
thread_local HHOOK g_cbtCreateHook = nullptr;
thread_local bool g_capturingMainWindow = false;

// Bink FMV playback state & English subtitle catalog
std::mutex g_binkMutex;
FmvSubtitleCatalog g_fmvSubtitles;
void* g_activeBinkHandle = nullptr;
std::string g_activeBinkMovie;
std::atomic<bool> g_binkActive{false};
std::atomic<int> g_binkFrameNum{0};
std::atomic<bool> g_qaMovieRedirected{false};
void* g_pendingQaSeekHandle = nullptr;
int g_pendingQaSeekFrame = 0;
std::vector<uint8_t> g_cropScratchBgra;

// Virtual headless input state (never reads physical keyboard/mouse or steals focus)
std::atomic<int> g_headlessCursorX{320};
std::atomic<int> g_headlessCursorY{240};
std::array<std::atomic<uint8_t>, 256> g_headlessKeyDown{};
std::atomic<bool> g_qaWarpTriggered{false};
std::atomic<bool> g_qaBattleTriggered{false};
std::atomic<int> g_qaFieldSteadyFrames{0};
std::atomic<int> g_cursorDisplayCount{0};

using FnVfsFindDat = int32_t(__thiscall*)(void*, const char*);
using FnVfsFindInDat = int32_t(__thiscall*)(void*, const char*);
FnVfsFindInDat g_origVfsFindInDat = nullptr;
std::atomic<bool> g_vfsHooksInstalled{false};
std::atomic<bool> g_fileLocatorHookInstalled{false};
std::atomic<bool> g_blitHooksInstalled{false};

// Verified RPG.exe (CRC32 0x96F835A0) 1bpp glyph blitter prologues (both 9-arg __cdecl, 9B stolen).
// Original code uses unsigned (bufW - dstX) <= glyphW and x86 `loop` -> ECX=0 wraps to 0xFFFFFFFF (AV @ 0x0044E9CE).
constexpr uint32_t kRvaBlit1bppColor = 0x0004E93Du;
constexpr uint8_t kSigBlit1bppColor[9] = {0x55u, 0x8Bu, 0xECu, 0x83u, 0xECu, 0x10u, 0x53u, 0x56u, 0x57u};
constexpr uint32_t kRvaBlit1bppPixels = 0x0004E9F7u;
constexpr uint8_t kSigBlit1bppPixels[9] = {0x55u, 0x8Bu, 0xECu, 0x83u, 0xECu, 0x14u, 0x53u, 0x56u, 0x57u};

// Verified RPG.exe (CRC32 0x96F835A0) CFileLocator::Resolve(const char* relPath, char* outBuf) @ 0x00441BF0:
// Callers (e.g. 0x004478CD Music000.mp3, 0x00443780 Music020.mp3) pass 160B stack buffers, so formatting
// "<longRoot>\MultiMedia\Fight\Audio\MP3\Music000.mp3" (>159B) smashes saved EBP/ret with "usic"/"000.mp3".
constexpr uint32_t kRvaFileLocatorResolve = 0x00041BF0u;
constexpr uint8_t kSigFileLocatorResolve[6] = {0x51u, 0x8Bu, 0x54u, 0x24u, 0x08u, 0x53u};

bool is_cwd_equal_to_dir(const std::string& expectedDir) {
    if (expectedDir.empty()) return false;
    std::wstring cwdBuf(512, L'\0');
    const DWORD n = GetCurrentDirectoryW(static_cast<DWORD>(cwdBuf.size()), cwdBuf.data());
    if (n == 0 || n >= cwdBuf.size()) return false;
    cwdBuf.resize(n);
    auto norm = [](std::string s) {
        s = lower_ascii(normalize_slashes(std::move(s)));
        while (s.size() > 3u && s.back() == '\\') s.pop_back();
        return s;
    };
    return norm(wide_to_utf8(cwdBuf)) == norm(expectedDir);
}

bool raw_file_exists_no_hook(const char* path);

uint8_t __fastcall Hook_FileLocatorResolve(void* self, void* /*edx*/, const char* relPath, char* outBuf) {
    if (!self || !relPath || !outBuf) return 0u;
    bool enabled = true;
    int32_t count = 0;
    char pfxBuf[300] = {};
    char relBuf[261] = {};
    size_t pfxLen = 0;
    size_t relLen = 0;
    const bool readOk = run_seh([&] {
        const auto* bytes = static_cast<const uint8_t*>(self);
        enabled = (bytes[0] != 0u);
        count = *reinterpret_cast<const int32_t*>(bytes + 4);
        const char* pfxPtr = reinterpret_cast<const char*>(bytes + 8);
        pfxLen = strnlen(pfxPtr, 299u);
        if (pfxLen > 0u) std::memcpy(pfxBuf, pfxPtr, pfxLen);
        relLen = strnlen(relPath, 260u);
        if (relLen > 0u) std::memcpy(relBuf, relPath, relLen);
    });
    if (!readOk || relLen == 0u) return 0u;
    if (!enabled || count <= 0) {
        if (relLen >= 159u) {
            outBuf[0] = '\0';
            return 0u;
        }
        std::memcpy(outBuf, relBuf, relLen);
        outBuf[relLen] = '\0';
        return 1u;
    }

    const std::string prefix(pfxBuf, pfxLen);
    std::string rel = normalize_slashes(std::string(relBuf, relLen));
    while (!rel.empty() && rel.front() == '\\') rel.erase(rel.begin());
    const std::string baseDir = !prefix.empty() ? prefix : (g_gameRootA + "\\MultiMedia");
    const std::string absOrig = baseDir + "\\" + rel;
    const std::string absEn = (!g_gameRootA.empty()) ? (g_gameRootA + "\\en\\MultiMedia\\" + rel) : std::string{};
    const bool isEn = (lower_ascii(g_cfg.language) == "en");
    const bool existsOrig = raw_file_exists_no_hook(absOrig.c_str());
    const bool existsEn = !existsOrig && isEn && !absEn.empty() && raw_file_exists_no_hook(absEn.c_str());
    const bool exists = existsOrig || existsEn;

    const bool cwdIsExe = is_cwd_equal_to_dir(g_exeDirA);
    std::string shortFallback;
    if (!cwdIsExe) {
        const std::string& shortTarget = existsEn ? absEn : absOrig;
        char shortBuf[MAX_PATH] = {};
        const DWORD sn = GetShortPathNameA(shortTarget.c_str(), shortBuf, static_cast<DWORD>(std::size(shortBuf)));
        if (sn > 0 && sn < std::size(shortBuf)) {
            shortFallback.assign(shortBuf, sn);
        }
    }

    std::string chosen;
    if (!format_safe_file_locator_path(rel.c_str(), baseDir, cwdIsExe, shortFallback, chosen, 159u)) {
        outBuf[0] = '\0';
        static std::atomic<bool> s_warned{false};
        if (!s_warned.exchange(true, std::memory_order_relaxed)) {
            RuntimeLogger::instance().logf(
                "CFileLocator::Resolve skipped path >158B to prevent stack overflow: '%s'", absOrig.c_str());
        }
        return 0u;
    }
    std::memcpy(outBuf, chosen.c_str(), chosen.size() + 1u);
    return exists ? 1u : 0u;
}

// Verified RPG.exe (CRC32 0x96F835A0) VFS path lookup prologues (both 6B position-independent sub esp, imm32):
//   0x00449F50 (find_dat):    100B path buffer immediately before dir -> corrupts dir/path when root >= ~74 chars.
//   0x00449980 (find_in_dat): 68B dir buffer before saved regs/ret    -> smashes stack when dir >= 68 chars.
constexpr uint32_t kRvaVfsFindDat = 0x00049F50u;
constexpr uint8_t kSigVfsFindDat[6] = {0x81u, 0xECu, 0x58u, 0x01u, 0x00u, 0x00u};
constexpr uint32_t kRvaVfsFindInDat = 0x00049980u;
constexpr uint8_t kSigVfsFindInDat[6] = {0x81u, 0xECu, 0xA4u, 0x00u, 0x00u, 0x00u};

int32_t __fastcall Hook_VfsFindDat(void* self, void* /*edx*/, const char* fullPath) {
    if (!self || !fullPath) return -1;
    const std::string lowerDir = extract_lower_dir_for_vfs(fullPath);
    if (lowerDir.empty()) return -1;
    const size_t mmPos = lowerDir.find("multimedia\\");
    const std::string searchDir = (mmPos != std::string::npos) ? lowerDir.substr(mmPos) : lowerDir;
    int32_t found = -1;
    char pfxBuf[30][260] = {};
    size_t pfxLens[30] = {};
    run_seh([&] {
        const auto* base = static_cast<const uint8_t*>(self);
        for (int32_t i = 0; i < 30; ++i) {
            if (base[4 + i] == 0u) continue;
            const char* prefix = *reinterpret_cast<const char* const*>(base + 0x24 + i * 4);
            if (!prefix || prefix[0] == '\0') continue;
            const size_t n = strnlen(prefix, 259u);
            pfxLens[i] = n;
            std::memcpy(pfxBuf[i], prefix, n);
        }
    });
    for (int32_t i = 0; i < 30; ++i) {
        if (pfxLens[i] == 0u) continue;
        const std::string lowerPrefix = lower_ascii(normalize_slashes(std::string(pfxBuf[i], pfxLens[i])));
        if (!lowerPrefix.empty() && searchDir.find(lowerPrefix) != std::string::npos) {
            found = i;
            break;
        }
    }
    return found;
}

int32_t __fastcall Hook_VfsFindInDat(void* self, void* /*edx*/, const char* fullPath) {
    if (!self || !fullPath || !g_origVfsFindInDat) return -1;
    const std::string baseName = extract_basename_for_vfs(fullPath);
    // Original 0x00449980 uses fixed fname(28B)/ext(12B) stack slots; real DAT entries are <=24 chars.
    if (baseName.empty() || baseName.size() >= 28u) return -1;
    const size_t dot = baseName.rfind('.');
    if (dot != std::string::npos && (baseName.size() - dot) >= 12u) return -1;
    return g_origVfsFindInDat(self, baseName.c_str());
}

bool try_trigger_qa_warp_seh(HMODULE mainExe, const std::string& warpSci) {
    if (!mainExe || warpSci.empty() || warpSci.size() > 19u) return false;
    bool ok = false;
    const bool noFault = run_seh([&] {
        auto* base = reinterpret_cast<uint8_t*>(mainExe);
        const uint8_t uiFlag = *reinterpret_cast<const uint8_t*>(base + 0x0049F81Eu);
        const void* menuPtr = *reinterpret_cast<void* const*>(base + 0x004B01F0u);
        auto* gameState = *reinterpret_cast<uint8_t**>(base + 0x004E1C48u);
        const int32_t blockFlag = *reinterpret_cast<const int32_t*>(base + 0x0049F808u);
        if (uiFlag != 0u || menuPtr != nullptr || !gameState || blockFlag != 0) return;
        // Overwrite .data string at VA 0x00468484 ("MP0000\\MPMP0000.SCI", 20 B slot) and request action=2 (map warp).
        char* warpSlot = reinterpret_cast<char*>(base + 0x00068484u);
        std::memset(warpSlot, 0, 20u);
        std::memcpy(warpSlot, warpSci.c_str(), warpSci.size());
        *reinterpret_cast<int32_t*>(gameState + 0x118u) = 2;
        ok = true;
    });
    return noFault && ok;
}

bool try_trigger_qa_battle_seh(HMODULE mainExe, int battleGroupId) {
    if (!mainExe || battleGroupId <= 0) return false;
    bool ok = false;
    const bool noFault = run_seh([&] {
        auto* base = reinterpret_cast<uint8_t*>(mainExe);
        const uint8_t uiFlag = *reinterpret_cast<const uint8_t*>(base + 0x0049F81Eu);
        const void* menuPtr = *reinterpret_cast<void* const*>(base + 0x004B01F0u);
        const auto* gameState = *reinterpret_cast<const uint8_t* const*>(base + 0x004E1C48u);
        const int32_t pendingAct = gameState ? *reinterpret_cast<const int32_t*>(gameState + 0x118u) : -1;
        const int32_t blockFlag = *reinterpret_cast<const int32_t*>(base + 0x0049F808u);
        if (uiFlag != 0u || menuPtr != nullptr || !gameState || pendingAct != 0 || blockFlag != 0) return;
        // Verified at RPG.exe 0x004036DE..0x0040388C: encounter step threshold/range + mapHasBattles + battleGroupId -> CFightSystem.
        *reinterpret_cast<int32_t*>(base + 0x0006F610u) = 10; // non-zero divisor for `idiv ([0x46F610]*3)` @ 0x00403728
        *reinterpret_cast<int32_t*>(base + 0x0006F614u) = 1;
        *reinterpret_cast<int32_t*>(base + 0x0006F618u) = 100;
        *reinterpret_cast<uint8_t*>(base + 0x0006846Cu) = 1u;
        *reinterpret_cast<uint8_t*>(base + 0x0006F624u) = 0u;
        *reinterpret_cast<int32_t*>(base + 0x0006F608u) = battleGroupId;
        *reinterpret_cast<int32_t*>(base + 0x00068BF0u) = 1;
        ok = true;
    });
    return noFault && ok;
}

uint32_t read_bink_total_frames_seh(void* hBink) {
    if (!hBink) return 0u;
    uint32_t outFrames = 0u;
    run_seh([&] {
        const auto* raw = static_cast<const uint8_t*>(hBink);
        const uint32_t totalFrames = *reinterpret_cast<const uint32_t*>(raw + 0x08);
        if (totalFrames > 0u && totalFrames <= 1000000u) {
            outFrames = totalFrames;
        }
    });
    return outFrames;
}

int read_bink_frame_num_seh(void* hBink, int fallbackFrame) {
    if (!hBink) return fallbackFrame;
    int outFrame = fallbackFrame;
    run_seh([&] {
        // Verified in RPG.exe @ 0x00401C28..0x00401C2E: HBINK+0x08 = Frames, HBINK+0x0C = FrameNum (1-based).
        const auto* raw = static_cast<const uint8_t*>(hBink);
        const uint32_t totalFrames = *reinterpret_cast<const uint32_t*>(raw + 0x08);
        const uint32_t frameNum = *reinterpret_cast<const uint32_t*>(raw + 0x0C);
        if (frameNum > 0u && (totalFrames == 0u || frameNum <= totalFrames + 4u)) {
            outFrame = static_cast<int>(frameNum);
        }
    });
    return outFrame;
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

// BASS 1.x exact x86 __stdcall signatures verified in RPG.exe (0x00404EA2, 0x0040505B, 0x00404FEF, 0x00404FAF).
using FnBassInit = BOOL(WINAPI*)(int, DWORD, DWORD, HWND);
using FnBassSetVolume = BOOL(WINAPI*)(DWORD);
using FnBassSetGlobalVolumes = BOOL(WINAPI*)(int, int, int);
using FnBassSlideVolume = BOOL(WINAPI*)(int, int, int);

// Bink 1.x exact x86 __stdcall signatures verified in RPG.exe (0x00401BC7, 0x00401C11, 0x00401C7A, 0x00401CAB, 0x00401D1B).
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
            RuntimeLogger::instance().install_crash_logger();
        }
        RuntimeLogger::instance().logf(
            "Config loaded: %dx%d %s crt=%s motion_interp=%d start_borderless=%d borderless=%d lang=%s vwf=%d widescreen=%d fmv_subs=%d hd_2d=%d headless=%d qa_dump='%s' exit_after=%d",
            g_cfg.windowWidth, g_cfg.windowHeight, pixel_format_name(g_cfg.pixelFormat),
            crt_mode_name(g_cfg.crtMode), g_cfg.motionInterp ? 1 : 0,
            g_cfg.startBorderless ? 1 : 0, (g_cfg.borderlessWindow || g_cfg.fullscreen) ? 1 : 0,
            g_cfg.language.c_str(), g_cfg.vwf ? 1 : 0,
            g_cfg.widescreen ? 1 : 0, g_cfg.fmvSubtitles ? 1 : 0, g_cfg.hd2d ? 1 : 0,
            g_cfg.headless ? 1 : 0, g_cfg.qaDumpDir.c_str(), g_cfg.qaExitAfterDumps);
    });
}

void ensure_l10n_and_vwf_applied() {
    ensure_config_loaded();
    std::call_once(g_l10nOnce, [] {
        if (!g_isYchjlHost || !g_mainExe) return;
        const bool isEn = (lower_ascii(g_cfg.language) == "en");

        std::string vfsReason;
        if (install_vfs_long_path_hooks(g_mainExe, &vfsReason)) {
            RuntimeLogger::instance().logf("VFS long-path hooks applied cleanly (0x00449F50 / 0x00449980)");
        } else {
            RuntimeLogger::instance().logf("VFS long-path hooks skipped: %s", vfsReason.c_str());
        }

        std::string locReason;
        if (install_file_locator_hook(g_mainExe, &locReason)) {
            RuntimeLogger::instance().logf("CFileLocator long-path hook applied cleanly (0x00441BF0)");
        } else {
            RuntimeLogger::instance().logf("CFileLocator long-path hook skipped: %s", locReason.c_str());
        }

        std::string reason;
        if (apply_ychjl_vwf_patches(g_mainExe, true, &reason)) {
            RuntimeLogger::instance().logf("Font24 VWF hooks applied (enabled=%d)", (isEn && g_cfg.vwf) ? 1 : 0);
        } else {
            RuntimeLogger::instance().logf("Font24 VWF hooks skipped: %s", reason.c_str());
        }
        set_active_vwf_enabled(isEn && g_cfg.vwf);

        std::string blitReason;
        if (install_safe_blit_hooks(g_mainExe, &blitReason)) {
            RuntimeLogger::instance().logf("Safe 1bpp glyph blitter guards applied (0x0044E93D / 0x0044E9F7)");
        } else {
            RuntimeLogger::instance().logf("Safe 1bpp glyph blitter guards skipped: %s", blitReason.c_str());
        }

        std::string spReason;
        if (set_ychjl_char_spacing_enabled(g_mainExe, isEn && g_cfg.vwf, &spReason)) {
            RuntimeLogger::instance().logf("DrawMsg char spacing set to %d px", (isEn && g_cfg.vwf) ? 0 : 5);
        } else {
            RuntimeLogger::instance().logf("DrawMsg char spacing skipped: %s", spReason.c_str());
        }

        {
            std::string wsReason;
            if (apply_ychjl_widescreen_patches(g_mainExe, &wsReason)) {
                g_widescreenApplied.store(true, std::memory_order_release);
                RuntimeLogger::instance().logf("Widescreen 16:9 (%dx%d) surface hooks applied (active=%d)",
                    kWidescreenWidth, kWidescreenHeight, g_cfg.widescreen ? 1 : 0);
            } else {
                RuntimeLogger::instance().logf("Widescreen patches skipped: %s", wsReason.c_str());
            }
        }

        if (!g_gameRootA.empty()) {
            std::string hdReason;
            if (install_ychjl_hd2d_hooks(g_mainExe, g_gameRootA, &hdReason)) {
                RuntimeLogger::instance().logf("Bucket-B 4x HD 2D hooks installed cleanly from %s\\hd\\bucket_b_manifest.json", g_gameRootA.c_str());
            } else {
                RuntimeLogger::instance().logf("Bucket-B 4x HD 2D hooks skipped: %s", hdReason.c_str());
            }
        }

        if (!g_gameRootA.empty()) {
            if (isEn) {
                const std::string cand1 = g_gameRootA + "\\en\\ychjl_exe_strings.json";
                const std::string cand2 = g_gameRootA + "\\en\\exe\\ychjl_exe_strings.json";
                const std::string& chosen = raw_file_exists_no_hook(cand1.c_str()) ? cand1 : cand2;
                std::string strReason;
                if (raw_file_exists_no_hook(chosen.c_str())) {
                    if (apply_ychjl_exe_strings_from_file(g_mainExe, chosen, &strReason)) {
                        g_exeStringsApplied = true;
                        RuntimeLogger::instance().logf("Applied RAM EXE string overrides from %s", chosen.c_str());
                    } else {
                        RuntimeLogger::instance().logf("RAM EXE string override failed (%s): %s", chosen.c_str(), strReason.c_str());
                    }
                } else {
                    RuntimeLogger::instance().logf("No ychjl_exe_strings.json found under %s\\en\\", g_gameRootA.c_str());
                }
            }

            const std::string sub1 = g_gameRootA + "\\en\\ychjl_fmv_subtitles.json";
            const std::string sub2 = g_gameRootA + "\\en\\mov\\ychjl_fmv_subtitles.json";
            const std::string& subChosen = raw_file_exists_no_hook(sub1.c_str()) ? sub1 : sub2;
            if (raw_file_exists_no_hook(subChosen.c_str())) {
                std::string subErr;
                FmvSubtitleCatalog loaded;
                if (load_fmv_subtitles_from_file(subChosen, loaded, &subErr)) {
                    std::lock_guard<std::mutex> blk(g_binkMutex);
                    g_fmvSubtitles = std::move(loaded);
                    RuntimeLogger::instance().logf("Loaded FMV subtitles from %s (%u movies)",
                        subChosen.c_str(), static_cast<unsigned>(g_fmvSubtitles.movies.size()));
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
    if (resolve_ychjl_overlay_path(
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
    outH = std::max(480, g_cfg.windowHeight);
}

void refresh_overlay_presenter(HWND hwnd) {
    if (!g_presenterActive.load(std::memory_order_acquire)) return;
    int outW = 1920, outH = 1080;
    get_output_size(hwnd, outW, outH);
    get_presenter().update_overlay_menu(g_overlayMenu, outW, outH);
}

void update_ychjl_window_title(HWND hwnd) {
    if (g_cfg.headless || !hwnd) return;
    const std::string lang = lower_ascii(g_cfg.language);
    const wchar_t* titleW = L"\u5929\u5730\u52AB\u5E8F\u50B3\uFF1A\u5E7D\u57CE\u5E7B\u528D\u9304";
    if (lang == "en") {
        titleW = !localized_window_title_utf16().empty()
                     ? localized_window_title_utf16().c_str()
                     : L"Tiandi Jie Prequel: Youcheng Huanjian Lu";
    }
    SetWindowTextW(hwnd, titleW);
}

void flush_ini_save() {
    if (g_iniSavePending && !g_cfg.headless) {
        save_runtime_config_ini(g_iniPathW, g_cfg);
        g_iniSavePending = false;
    }
}

void sync_cursor_display_count(int targetMinOrExact, bool minOnly) {
    if (g_cfg.headless) return;
    // Query current Win32 cursor display count without permanent drift (TRUE then FALSE cancels if no clamp needed)
    auto rawShow = [](BOOL b) -> int {
        return g_origShowCursor ? g_origShowCursor(b) : ShowCursor(b);
    };
    int cur = rawShow(TRUE) - 1;
    rawShow(FALSE);
    for (int step = 0; step < 16; ++step) {
        if (minOnly ? (cur >= targetMinOrExact) : (cur == targetMinOrExact)) break;
        if (cur < targetMinOrExact) {
            cur = rawShow(TRUE);
        } else {
            cur = rawShow(FALSE);
        }
    }
}

void ensure_menu_cursor_visible() {
    if (g_cfg.headless) return;
    sync_cursor_display_count(0, true);
    SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
}

void on_overlay_closed(HWND hwnd) {
    if (hwnd && GetCapture() == hwnd) {
        ReleaseCapture();
    }
    flush_ini_save();
    refresh_overlay_presenter(hwnd);
    if (!g_cfg.headless) {
        const int target = g_cursorDisplayCount.load(std::memory_order_relaxed);
        sync_cursor_display_count(target, false);
        if (target < 0) {
            SetCursor(nullptr);
        } else {
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
        }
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
    if (ch.sceneCfgChanged || ch.languageChanged) {
        const bool isEn = (lower_ascii(g_cfg.language) == "en");
        if (g_mainExe) {
            set_active_vwf_enabled(isEn && g_cfg.vwf);
            set_ychjl_char_spacing_enabled(g_mainExe, isEn && g_cfg.vwf);
        }
        if (ch.languageChanged) {
            if (isEn && !g_exeStringsApplied && g_mainExe && !g_gameRootA.empty()) {
                const std::string cand1 = g_gameRootA + "\\en\\ychjl_exe_strings.json";
                const std::string cand2 = g_gameRootA + "\\en\\exe\\ychjl_exe_strings.json";
                const std::string& chosen = raw_file_exists_no_hook(cand1.c_str()) ? cand1 : cand2;
                std::string strReason;
                if (raw_file_exists_no_hook(chosen.c_str()) &&
                    apply_ychjl_exe_strings_from_file(g_mainExe, chosen, &strReason)) {
                    g_exeStringsApplied = true;
                }
            }
            if (g_exeStringsApplied) {
                set_ychjl_exe_strings_enabled(isEn);
            }
            update_ychjl_window_title(hwnd);
        }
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
        g_exitRequested.store(true, std::memory_order_release);
        HWND h = g_gameHwnd.load(std::memory_order_acquire);
        if (!h) h = target;
        if (h) {
            PostMessageW(h, WM_CLOSE, 0, 0);
        }
    };

    if (get_presenter().init_window(target, g_cfg, onExit)) {
        g_presenterActive.store(true, std::memory_order_release);
        g_overlayMenu.sync_from_config(g_cfg);
        if (g_cfg.qaOpenMenu >= 1 && g_cfg.qaOpenMenu <= 3) {
            g_overlayMenu.set_open(true, g_cfg.qaOpenMenu - 1);
            ensure_menu_cursor_visible();
        }
        if (!g_cfg.headless && target) {
            SetTimer(target, kGamepadTimerId, 16u, nullptr);
        }
        refresh_overlay_presenter(target);
        RuntimeLogger::instance().logf(
            "D3D11Presenter initialized (hwnd=%p headless=%d warp=%d qa_open_menu=%d)",
            target, g_cfg.headless ? 1 : 0, get_presenter().is_warp() ? 1 : 0, g_cfg.qaOpenMenu);
    } else {
        RuntimeLogger::instance().logf("D3D11Presenter init failed: %s", get_presenter().last_error().c_str());
    }
}

bool is_headless_vkey_down(int vKey);

bool raw_ychjl_key_down_with(int vk, SHORT(WINAPI* fn)(int), SHORT(WINAPI* fallback)(int)) {
    if (vk <= 0 || vk >= 256) return false;
    if (g_cfg.headless) {
        return is_headless_vkey_down(vk);
    }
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

bool raw_ychjl_async_key_down(int vk, void*) {
    return raw_ychjl_key_down_with(vk, g_origGetAsyncKeyState, GetAsyncKeyState);
}

bool raw_ychjl_sync_key_down(int vk, void*) {
    return raw_ychjl_key_down_with(vk, g_origGetKeyState, GetKeyState);
}

void emit_ychjl_synth_input(HWND hwnd, UINT keyMsg, uint16_t targetVk, LPARAM origLParam) {
    if (!hwnd || !g_origWndProc || targetVk == 0) return;
    const bool prev = g_inInputSynth;
    g_inInputSynth = true;
    const bool isDown = (keyMsg == WM_KEYDOWN || keyMsg == WM_SYSKEYDOWN);
    if (targetVk == VK_LBUTTON || targetVk == VK_RBUTTON || targetVk == VK_MBUTTON) {
        const int ex = g_virtualCursorEngX.load(std::memory_order_relaxed);
        const int ey = g_virtualCursorEngY.load(std::memory_order_relaxed);
        g_headlessCursorX.store(ex, std::memory_order_relaxed);
        g_headlessCursorY.store(ey, std::memory_order_relaxed);
        if (g_cfg.headless && (targetVk == VK_LBUTTON || targetVk == VK_RBUTTON)) {
            g_headlessKeyDown[targetVk].store(isDown ? 1u : 0u, std::memory_order_relaxed);
        }
        UINT mMsg = WM_LBUTTONDOWN;
        WPARAM mWp = isDown ? MK_LBUTTON : 0;
        if (targetVk == VK_LBUTTON) mMsg = isDown ? WM_LBUTTONDOWN : WM_LBUTTONUP;
        else if (targetVk == VK_RBUTTON) { mMsg = isDown ? WM_RBUTTONDOWN : WM_RBUTTONUP; mWp = isDown ? MK_RBUTTON : 0; }
        else { mMsg = isDown ? WM_MBUTTONDOWN : WM_MBUTTONUP; mWp = isDown ? MK_MBUTTON : 0; }
        CallWindowProcW(g_origWndProc, hwnd, mMsg, mWp, MAKELPARAM(ex, ey));
    } else {
        if (g_cfg.headless && targetVk < 256u) {
            g_headlessKeyDown[targetVk].store(isDown ? 1u : 0u, std::memory_order_relaxed);
        }
        CallWindowProcW(g_origWndProc, hwnd, keyMsg, targetVk, origLParam);
        // RPG.exe checks WM_CHAR '\r' (0x401ab0) for Enter confirm.
        if (isDown && targetVk == VK_RETURN) {
            CallWindowProcW(g_origWndProc, hwnd, WM_CHAR, '\r', 1);
        }
    }
    g_inInputSynth = prev;
}

void release_active_pad_actions(HWND hwnd) {
    size_t actCnt = 0;
    const ActionDef* defs = get_action_defs(actCnt);
    const size_t limit = std::min(actCnt, kMaxControlActions);
    for (size_t i = 0; i < limit; ++i) {
        if (g_prevPadActionDown[i]) {
            g_prevPadActionDown[i] = false;
            emit_ychjl_synth_input(hwnd, WM_KEYUP, defs[i].origVk, 0);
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
        if (!g_overlayMenu.is_open()) g_overlayMenu.sync_from_config(g_cfg);
        g_overlayMenu.toggle_open();
        if (g_overlayMenu.is_open()) {
            release_active_pad_actions(hwnd);
            refresh_overlay_presenter(hwnd);
            ensure_menu_cursor_visible();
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
                if (g_origGetClientRect && g_origGetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
                    outW = rc.right - rc.left;
                    outH = rc.bottom - rc.top;
                } else {
                    outW = std::max(640, g_cfg.windowWidth);
                    outH = std::max(480, g_cfg.windowHeight);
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
        ViewportRect vp{};
        int logW = kOriginalWidth, logH = kOriginalHeight;
        get_presenter().active_geometry(vp, logW, logH);
        const int outW = std::max(640, vp.w > 0 ? (vp.x * 2 + vp.w) : g_cfg.windowWidth);
        const int outH = std::max(480, vp.h > 0 ? (vp.y * 2 + vp.h) : g_cfg.windowHeight);
        const int nx = std::clamp(g_virtualCursorClientX.load(std::memory_order_relaxed) + static_cast<int>(out.cursorDx), 0, std::max(0, outW - 1));
        const int ny = std::clamp(g_virtualCursorClientY.load(std::memory_order_relaxed) + static_cast<int>(out.cursorDy), 0, std::max(0, outH - 1));
        g_virtualCursorClientX.store(nx, std::memory_order_relaxed);
        g_virtualCursorClientY.store(ny, std::memory_order_relaxed);
        const Point2i eng = remap_mouse_to_engine(nx, ny, vp, logW, logH);
        const int engX = eng.x + g_activeCropX.load(std::memory_order_acquire);
        g_virtualCursorEngX.store(engX, std::memory_order_relaxed);
        g_virtualCursorEngY.store(eng.y, std::memory_order_relaxed);
        g_hasVirtualCursor.store(true, std::memory_order_release);
        if (hwnd && g_origWndProc) {
            const bool prev = g_inInputSynth;
            g_inInputSynth = true;
            CallWindowProcW(g_origWndProc, hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(engX, eng.y));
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
            emit_ychjl_synth_input(hwnd, nowDown ? WM_KEYDOWN : WM_KEYUP, defs[i].origVk, 0);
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
            if (g_presenterActive.load(std::memory_order_acquire)) return 1;
            break;

        case WM_PAINT:
            if (g_presenterActive.load(std::memory_order_acquire)) {
                // Keep GDI from painting over DXGI_SWAP_EFFECT_FLIP_DISCARD swapchain frames.
                ValidateRect(hwnd, nullptr);
                return 0;
            }
            break;

        case WM_SETCURSOR:
            if (!g_cfg.headless && g_presenterActive.load(std::memory_order_acquire) &&
                LOWORD(lParam) == HTCLIENT) {
                if (g_overlayMenu.is_open()) {
                    SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
                    return TRUE;
                }
                if (g_cursorDisplayCount.load(std::memory_order_relaxed) < 0) {
                    SetCursor(nullptr);
                    return TRUE;
                }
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
            if (!g_cfg.headless && g_presenterActive.load(std::memory_order_acquire) && wParam != SIZE_MINIMIZED) {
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
                    if (!g_overlayMenu.is_open()) {
                        g_overlayMenu.sync_from_config(g_cfg);
                    }
                    g_overlayMenu.toggle_open();
                    if (g_overlayMenu.is_open()) {
                        release_active_pad_actions(hwnd);
                        refresh_overlay_presenter(hwnd);
                        ensure_menu_cursor_visible();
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
                    RuntimeLogger::instance().logf("CRT mode switched to %s", crt_mode_name(m));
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
                    emit_ychjl_synth_input(hwnd, msg, remap.extraTargets[i], lParam);
                }
                if (!remap.forwardOriginal) {
                    if (g_cfg.headless && wParam < 256u) {
                        g_headlessKeyDown[static_cast<size_t>(wParam)].store(1u, std::memory_order_relaxed);
                    }
                    return 0;
                }
            }
            if (g_cfg.headless && wParam < 256u) {
                g_headlessKeyDown[static_cast<size_t>(wParam)].store(1u, std::memory_order_relaxed);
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
                if (msg == WM_CHAR && wParam == '\r') {
                    if (!resolve_wndproc_targets(g_cfg.controls, VK_RETURN).forwardOriginal) {
                        return 0;
                    }
                }
                if (isKeyUp) {
                    const WndProcRemapResult remap = resolve_wndproc_targets(g_cfg.controls, static_cast<uint16_t>(wParam));
                    for (size_t i = 0; i < remap.extraCount; ++i) {
                        emit_ychjl_synth_input(hwnd, msg, remap.extraTargets[i], lParam);
                    }
                    if (!remap.forwardOriginal) {
                        if (g_cfg.headless && wParam < 256u) {
                            g_headlessKeyDown[static_cast<size_t>(wParam)].store(0u, std::memory_order_relaxed);
                        }
                        return 0;
                    }
                }
            }
            if (msg != WM_CHAR && g_cfg.headless && wParam < 256u) {
                g_headlessKeyDown[static_cast<size_t>(wParam)].store(0u, std::memory_order_relaxed);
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
                const int wx = GET_X_LPARAM(lParam);
                const int wy = GET_Y_LPARAM(lParam);
                if (g_overlayMenu.is_open()) {
                    OverlayChangeFlags ch{};
                    if (msg == WM_MOUSEMOVE) {
                        g_virtualCursorClientX.store(wx, std::memory_order_relaxed);
                        g_virtualCursorClientY.store(wy, std::memory_order_relaxed);
                        g_overlayMenu.on_mouse_move(wx, wy, ch);
                    } else if (msg == WM_LBUTTONDOWN) {
                        if (!g_cfg.headless && !g_overlayMenu.is_capturing()) SetCapture(hwnd);
                        g_overlayMenu.on_mouse_down(wx, wy, false, ch);
                    } else if (msg == WM_RBUTTONDOWN) {
                        g_overlayMenu.on_mouse_down(wx, wy, true, ch);
                    } else if (msg == WM_MBUTTONDOWN) {
                        g_overlayMenu.on_mouse_button_bind(VK_MBUTTON, wx, wy, ch);
                    } else if (msg == WM_XBUTTONDOWN) {
                        const WPARAM xvk = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2;
                        g_overlayMenu.on_mouse_button_bind(xvk, wx, wy, ch);
                    } else if (msg == WM_LBUTTONUP) {
                        if (GetCapture() == hwnd) ReleaseCapture();
                        g_overlayMenu.on_mouse_up(wx, wy);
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
                g_hasVirtualCursor.store(false, std::memory_order_release);
                g_virtualCursorClientX.store(wx, std::memory_order_relaxed);
                g_virtualCursorClientY.store(wy, std::memory_order_relaxed);
                ViewportRect vp{};
                int logW = kOriginalWidth, logH = kOriginalHeight;
                get_presenter().active_geometry(vp, logW, logH);
                Point2i pt = remap_mouse_to_engine(wx, wy, vp, logW, logH);
                pt.x += g_activeCropX.load(std::memory_order_acquire);
                g_virtualCursorEngX.store(pt.x, std::memory_order_relaxed);
                g_virtualCursorEngY.store(pt.y, std::memory_order_relaxed);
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
                        emit_ychjl_synth_input(hwnd, mouseDown ? WM_KEYDOWN : WM_KEYUP, remap.extraTargets[i], 0);
                    }
                    if (!remap.forwardOriginal) {
                        return 0;
                    }
                }
            }
            break;

        case WM_CLOSE:
            // RPG.exe processes active Bink playback at the top of WndProc before WM_DESTROY;
            // sending VK_ESCAPE first cleanly closes any active Bink stream so WM_NCDESTROY never dereferences freed C_DDW_PRO.
            if (g_origWndProc) {
                CallWindowProcW(g_origWndProc, hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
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

// --- KERNEL32 No-CD & en/ Overlay hooks ---

UINT WINAPI Hook_GetDriveTypeA(LPCSTR lpRootPathName) {
    ensure_config_loaded();
    if (matches_virtual_cd_root(lpRootPathName)) {
        return DRIVE_CDROM;
    }
    const UINT realType = g_origGetDriveTypeA ? g_origGetDriveTypeA(lpRootPathName) : DRIVE_NO_ROOT_DIR;
    return (realType == DRIVE_CDROM) ? DRIVE_FIXED : realType;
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
    if (!isWrite && h != INVALID_HANDLE_VALUE && effective) {
        notify_ychjl_map_dat_opened(effective);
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

// --- Virtual Registry hooks (Software\game\kalpa2) ---

std::string resolve_virtual_reg_value(LPCSTR valueName) {
    const std::string vn = valueName ? lower_ascii(valueName) : std::string{};
    if (vn.find("media") != std::string::npos || vn.find("data") != std::string::npos) {
        if (is_cwd_equal_to_dir(g_exeDirA)) {
            return "..\\MultiMedia";
        }
        return g_gameRootA + "\\MultiMedia";
    }
    if (vn.find("exe") != std::string::npos) {
        return g_exeDirA;
    }
    return g_gameRootA;
}

DWORD WINAPI Hook_SHGetValueA(
    HKEY hkey,
    LPCSTR pszSubKey,
    LPCSTR pszValue,
    DWORD* pdwType,
    void* pvData,
    DWORD* pcbData) {
    ensure_config_loaded();
    const DWORD res = g_origSHGetValueA ? g_origSHGetValueA(hkey, pszSubKey, pszValue, pdwType, pvData, pcbData) : ERROR_FILE_NOT_FOUND;
    if (res == ERROR_SUCCESS || !is_virtual_registry_key(pszSubKey)) {
        return res;
    }
    const std::string val = resolve_virtual_reg_value(pszValue);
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
    const LSTATUS res = g_origRegOpenKeyExA ? g_origRegOpenKeyExA(hKey, lpSubKey, ulOptions, samDesired, phkResult) : ERROR_FILE_NOT_FOUND;
    if (res == ERROR_SUCCESS || !is_virtual_registry_key(lpSubKey)) {
        return res;
    }
    if (phkResult) *phkResult = virtual_reg_handle();
    return ERROR_SUCCESS;
}

LSTATUS WINAPI Hook_RegQueryValueExA(
    HKEY hKey,
    LPCSTR lpValueName,
    LPDWORD lpReserved,
    LPDWORD lpType,
    LPBYTE lpData,
    LPDWORD lpcbData) {
    if (hKey == virtual_reg_handle()) {
        const std::string val = resolve_virtual_reg_value(lpValueName);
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
    ensure_l10n_and_vwf_applied();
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
    ensure_l10n_and_vwf_applied();

    std::wstring clsW;
    LPCWSTR clsPtr = nullptr;
    if (lpClassName && !IS_INTRESOURCE(lpClassName)) {
        clsW = big5_to_utf16(lpClassName);
        clsPtr = clsW.c_str();
    } else {
        clsPtr = reinterpret_cast<LPCWSTR>(lpClassName);
    }

    std::wstring titleW = !localized_window_title_utf16().empty()
                              ? localized_window_title_utf16()
                              : big5_to_utf16(lpWindowName);
    if (titleW.empty()) {
        titleW = L"Tiandi Jie Prequel: Youcheng Huanjian Lu";
    }

    DWORD finalExStyle = dwExStyle;
    DWORD finalStyle = dwStyle;
    int finalX = X, finalY = Y, finalW = nWidth, finalH = nHeight;
    const bool isTopLevel = (hWndParent == nullptr) && (g_gameHwnd.load(std::memory_order_acquire) == nullptr);

    if (isTopLevel) {
        if (g_cfg.headless) {
            finalStyle = WS_POPUP;
            finalExStyle = (finalExStyle & ~WS_EX_TOPMOST) | WS_EX_NOACTIVATE;
            finalX = 0;
            finalY = 0;
            finalW = std::max(640, g_cfg.windowWidth);
            finalH = std::max(480, g_cfg.windowHeight);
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
            RECT r{};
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
            }
            finalX = r.left;
            finalY = r.top;
            finalW = r.right - r.left;
            finalH = r.bottom - r.top;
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
        if (g_isBorderless && !g_cfg.headless) {
            SetWindowPos(hwnd, HWND_TOP, finalX, finalY, finalW, finalH, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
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
        // Keep modern configured window size rather than shrinking back to 640x480.
        return TRUE;
    }
    return g_origMoveWindow ? g_origMoveWindow(hWnd, X, Y, nWidth, nHeight, bRepaint) : MoveWindow(hWnd, X, Y, nWidth, nHeight, bRepaint);
}

BOOL WINAPI Hook_GetClientRect(HWND hWnd, LPRECT lpRect) {
    if (lpRect && hWnd && hWnd == g_gameHwnd.load(std::memory_order_acquire)) {
        // C_DDW_PRO::Present (0x00406525) uses GetClientRect as Primary->Blt dstRect in windowed mode;
        // must always match the DirectDraw surface dimensions (856x480 when widescreen, else 640x480),
        // never the dynamically cropped presenter viewport width, to prevent horizontal squashing.
        lpRect->left = 0;
        lpRect->top = 0;
        lpRect->right = g_widescreenApplied.load(std::memory_order_acquire) ? kWidescreenWidth : kOriginalWidth;
        lpRect->bottom = kOriginalHeight;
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
    if (g_hasVirtualCursor.load(std::memory_order_acquire) && !g_overlayMenu.is_open()) {
        lpPoint->x = g_virtualCursorEngX.load(std::memory_order_relaxed);
        lpPoint->y = g_virtualCursorEngY.load(std::memory_order_relaxed);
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
            lpPoint->x = eng.x + g_activeCropX.load(std::memory_order_acquire);
            lpPoint->y = eng.y;
        }
    }
    return ok;
}

BOOL WINAPI Hook_SetCursorPos(int X, int Y) {
    ensure_config_loaded();
    if (g_cfg.headless) return TRUE;
    if (g_presenterActive.load(std::memory_order_acquire) && g_overlayMenu.is_open()) {
        return TRUE;
    }
    int screenX = X;
    int screenY = Y;
    HWND hwnd = g_gameHwnd.load(std::memory_order_acquire);
    if (hwnd && g_presenterActive.load(std::memory_order_acquire)) {
        ViewportRect vp{};
        int logW = kOriginalWidth, logH = kOriginalHeight;
        get_presenter().active_geometry(vp, logW, logH);
        const Point2i clientPt = remap_engine_to_mouse(X - g_activeCropX.load(std::memory_order_acquire), Y, vp, logW, logH);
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
    if (g_cfg.headless || (g_presenterActive.load(std::memory_order_acquire) && g_overlayMenu.is_open())) {
        const int prev = g_cursorDisplayCount.load(std::memory_order_relaxed);
        const int next = bShow ? std::max(0, prev + 1) : std::min(-1, prev - 1);
        g_cursorDisplayCount.store(next, std::memory_order_relaxed);
        return next;
    }
    const int count = g_origShowCursor ? g_origShowCursor(bShow) : ShowCursor(bShow);
    g_cursorDisplayCount.store(count, std::memory_order_relaxed);
    return count;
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
    if (g_presenterActive.load(std::memory_order_acquire) && g_overlayMenu.is_open()) {
        return 0;
    }
    bool down = false;
    const auto padDown = g_cfg.headless ? std::array<bool, static_cast<size_t>(PadButton::Count)>{} : copy_gamepad_down_state();
    if (query_governed_vk_down(
            g_cfg.controls, vKey, raw_ychjl_async_key_down, nullptr,
            g_cfg.headless ? nullptr : &padDown, down)) {
        return down ? static_cast<SHORT>(0x8001) : static_cast<SHORT>(0);
    }
    if (g_cfg.headless) {
        return is_headless_vkey_down(vKey) ? static_cast<SHORT>(0x8001) : static_cast<SHORT>(0);
    }
    return g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vKey) : GetAsyncKeyState(vKey);
}

SHORT WINAPI Hook_GetKeyState(int vKey) {
    ensure_config_loaded();
    if (g_presenterActive.load(std::memory_order_acquire) && g_overlayMenu.is_open()) {
        return 0;
    }
    bool down = false;
    const auto padDown = g_cfg.headless ? std::array<bool, static_cast<size_t>(PadButton::Count)>{} : copy_gamepad_down_state();
    if (query_governed_vk_down(
            g_cfg.controls, vKey, raw_ychjl_sync_key_down, nullptr,
            g_cfg.headless ? nullptr : &padDown, down)) {
        return down ? static_cast<SHORT>(0x8000) : static_cast<SHORT>(0);
    }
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

// --- BASS.dll & binkw32.dll Silent Headless hooks ---

BOOL WINAPI Hook_BassInit(int device, DWORD freq, DWORD flags, HWND win) {
    ensure_config_loaded();
    if (!g_origBassInit) return FALSE;
    if (g_cfg.headless) {
        // BASS 1.x NoSound device is -2 (fallback to 0 + zero volume if a newer BASS build is present).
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
    ensure_config_loaded();
    std::string qaOverridePath;
    bool didQaMovieOverride = false;
    if (g_cfg.headless && !g_cfg.qaMovie.empty()) {
        if (!g_qaMovieRedirected.exchange(true, std::memory_order_acq_rel)) {
            if (is_safe_qa_movie_basename(g_cfg.qaMovie)) {
                qaOverridePath = (!g_gameRootA.empty() ? (g_gameRootA + "\\MultiMedia\\Mov\\") : std::string("..\\MultiMedia\\Mov\\")) + g_cfg.qaMovie;
                didQaMovieOverride = true;
                RuntimeLogger::instance().logf(
                    "_BinkOpen@8 '%s' redirected via --qa-movie -> '%s' (frame=%d)",
                    name ? name : "", qaOverridePath.c_str(), g_cfg.qaMovieFrame);
            } else {
                RuntimeLogger::instance().logf(
                    "_BinkOpen@8 ignored unsafe --qa-movie='%s'", g_cfg.qaMovie.c_str());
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
            RuntimeLogger::instance().logf("_BinkClose@4 '%s' (%p)", g_activeBinkMovie.c_str(), hBink);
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
        // Seed `dest` directly from the preceding Bink keyframe up to `clampedTarget` so delta macroblocks are 100% clean.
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
                    pGoto(hBink, kf, 1); // BINKGOTOQUICK to keyframe
                    for (uint32_t f = kf; f < clampedTarget; ++f) {
                        g_origBinkDoFrame(hBink);
                        g_origBinkCopyToBuffer(hBink, dest, destPitch, destHeight, destX, destY, flags);
                        pNextFrame(hBink);
                    }
                    g_origBinkDoFrame(hBink);
                    RuntimeLogger::instance().logf(
                        "Bink keyframe-seeded seek: kf=%u -> target=%u (req=%d, total=%u, actual=%d)",
                        kf, clampedTarget, seekTarget, totalFrames, read_bink_frame_num_seh(hBink, static_cast<int>(clampedTarget)));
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
    g_isYchjlHost = verify_ychjl_binary(g_mainExe);
    if (!g_isYchjlHost) {
        return;
    }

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
        g_iniPathW = dirW + L"\\ychjl_runtime.ini";
    }

    // Install IAT hooks (zero LoadLibrary, zero thread creation inside DllMain).
    patch_module_iat(g_mainExe, "KERNEL32.dll", "GetDriveTypeA", reinterpret_cast<void*>(&Hook_GetDriveTypeA), reinterpret_cast<void**>(&g_origGetDriveTypeA));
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

    patch_module_iat(g_mainExe, "BASS.dll", "BASS_Init", reinterpret_cast<void*>(&Hook_BassInit), reinterpret_cast<void**>(&g_origBassInit));
    patch_module_iat(g_mainExe, "BASS.dll", "BASS_SetVolume", reinterpret_cast<void*>(&Hook_BassSetVolume), reinterpret_cast<void**>(&g_origBassSetVolume));
    patch_module_iat(g_mainExe, "BASS.dll", "BASS_SetGlobalVolumes", reinterpret_cast<void*>(&Hook_BassSetGlobalVolumes), reinterpret_cast<void**>(&g_origBassSetGlobalVolumes));
    patch_module_iat(g_mainExe, "BASS.dll", "BASS_SlideVolume", reinterpret_cast<void*>(&Hook_BassSlideVolume), reinterpret_cast<void**>(&g_origBassSlideVolume));

    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkSetSoundSystem@8", reinterpret_cast<void*>(&Hook_BinkSetSoundSystem), reinterpret_cast<void**>(&g_origBinkSetSoundSystem));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkOpen@8", reinterpret_cast<void*>(&Hook_BinkOpen), reinterpret_cast<void**>(&g_origBinkOpen));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkClose@4", reinterpret_cast<void*>(&Hook_BinkClose), reinterpret_cast<void**>(&g_origBinkClose));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkDoFrame@4", reinterpret_cast<void*>(&Hook_BinkDoFrame), reinterpret_cast<void**>(&g_origBinkDoFrame));
    patch_module_iat(g_mainExe, "binkw32.dll", "_BinkCopyToBuffer@28", reinterpret_cast<void*>(&Hook_BinkCopyToBuffer), reinterpret_cast<void**>(&g_origBinkCopyToBuffer));
}

DirectDrawCallbacks get_ddraw_callbacks() {
    ensure_l10n_and_vwf_applied();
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
        const SceneGeometry rawGeo = detect_active_scene_geometry(
            g_mainExe, g_widescreenApplied.load(std::memory_order_acquire), width, height, binkActive);

        // Headless-only deterministic QA warp / battle triggers (never active in normal gameplay)
        if (g_cfg.headless && !binkActive && (!g_cfg.qaWarpMap.empty() || g_cfg.qaTriggerBattle > 0)) {
            if (rawGeo.mapWidth > 0 && rawGeo.mode != ActiveSceneMode::Fixed43_640) {
                const int steady = g_qaFieldSteadyFrames.fetch_add(1, std::memory_order_relaxed) + 1;
                if (steady >= 25) {
                    if (!g_cfg.qaWarpMap.empty() && !g_qaWarpTriggered.load(std::memory_order_acquire)) {
                        if (try_trigger_qa_warp_seh(g_mainExe, g_cfg.qaWarpMap)) {
                            g_qaWarpTriggered.store(true, std::memory_order_release);
                            g_qaFieldSteadyFrames.store(0, std::memory_order_relaxed);
                            RuntimeLogger::instance().logf("QA warp triggered -> '%s'", g_cfg.qaWarpMap.c_str());
                        }
                    } else if (g_cfg.qaTriggerBattle > 0 && !g_qaBattleTriggered.load(std::memory_order_acquire)) {
                        if (try_trigger_qa_battle_seh(g_mainExe, g_cfg.qaTriggerBattle)) {
                            g_qaBattleTriggered.store(true, std::memory_order_release);
                            RuntimeLogger::instance().logf("QA battle triggered -> group=%d", g_cfg.qaTriggerBattle);
                        }
                    }
                }
            } else {
                g_qaFieldSteadyFrames.store(0, std::memory_order_relaxed);
            }
        }

        const uint8_t* submitPtr = bgra8;
        int submitW = width;
        int submitH = height;
        int cropX = 0;
        if (g_widescreenApplied.load(std::memory_order_acquire) && width == kWidescreenWidth) {
            if (rawGeo.mode == ActiveSceneMode::Fixed43_640) {
                submitW = kOriginalWidth;
                cropX = 0;
            } else if (!g_cfg.widescreen) {
                submitW = kOriginalWidth;
                if (rawGeo.mode == ActiveSceneMode::NarrowMap && rawGeo.cropW > 0 && rawGeo.cropW < kWidescreenWidth) {
                    cropX = std::max(0, (rawGeo.cropW - kOriginalWidth) / 2);
                } else {
                    cropX = (kWidescreenWidth - kOriginalWidth) / 2;
                }
            } else if (rawGeo.cropW > 0 && rawGeo.cropW < width) {
                submitW = rawGeo.cropW;
                cropX = 0;
            }
        } else if (rawGeo.cropW > 0 && rawGeo.cropW < width) {
            submitW = rawGeo.cropW;
        }
        g_activeCropX.store(cropX, std::memory_order_release);

        static int s_lastLoggedCropW = -1;
        static int s_lastLoggedCropX = -1;
        static int s_lastLoggedMode = -1;
        if (submitW != s_lastLoggedCropW || cropX != s_lastLoggedCropX || static_cast<int>(rawGeo.mode) != s_lastLoggedMode) {
            s_lastLoggedCropW = submitW;
            s_lastLoggedCropX = cropX;
            s_lastLoggedMode = static_cast<int>(rawGeo.mode);
            RuntimeLogger::instance().logf(
                "Scene geometry: mode=%d crop=%dx%d@%d surf=%dx%d bink=%d mapW=%d",
                s_lastLoggedMode, submitW, rawGeo.cropH, cropX, width, height, binkActive ? 1 : 0, rawGeo.mapWidth);
        }

        if (submitW < width || cropX > 0) {
            const size_t srcStride = static_cast<size_t>(width) * 4u;
            const size_t dstStride = static_cast<size_t>(submitW) * 4u;
            g_cropScratchBgra.resize(dstStride * static_cast<size_t>(submitH));
            for (int y = 0; y < submitH; ++y) {
                std::memcpy(
                    g_cropScratchBgra.data() + static_cast<size_t>(y) * dstStride,
                    bgra8 + static_cast<size_t>(y) * srcStride + static_cast<size_t>(cropX) * 4u,
                    dstStride);
            }
            submitPtr = g_cropScratchBgra.data();
        }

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
        } else if (g_cfg.hd2d && raw16 && raw16PitchBytes >= (cropX + submitW) * 2) {
            consume_active_hd_quads(
                raw16 + static_cast<size_t>(cropX) * 2u, raw16PitchBytes, submitW, submitH, g_cfg.pixelFormat, hdQuads, cropX);
            static bool s_loggedFirstHd = false;
            if (!s_loggedFirstHd && !hdQuads.empty()) {
                s_loggedFirstHd = true;
                const Hd2dStats st = get_hd2d_stats();
                RuntimeLogger::instance().logf(
                    "HD 2D compositor active: %u quads this frame (sf2_matched=%llu jpg_matched=%llu)",
                    static_cast<unsigned>(hdQuads.size()),
                    static_cast<unsigned long long>(st.sf2MatchedLoads),
                    static_cast<unsigned long long>(st.jpgMatchedLoads));
            }
        }

        const FrameMotionMeta motionMeta = query_ychjl_motion_meta(g_mainExe, binkActive);
        get_presenter().submit_frame_bgra8(
            submitPtr, submitW, submitH,
            subText.empty() ? nullptr : &subText,
            subMask,
            hdQuads.empty() ? nullptr : &hdQuads,
            &motionMeta);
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

std::string extract_lower_dir_for_vfs(const char* fullPath) {
    if (!fullPath || fullPath[0] == '\0') return {};
    std::string s = lower_ascii(fullPath);
    size_t start = 0u;
    if (s.size() >= 2u && s[1] == ':' && std::isalpha(static_cast<unsigned char>(s[0])) != 0) {
        start = 2u;
    }
    const size_t slash = s.find_last_of("\\/");
    if (slash == std::string::npos || slash < start) return {};
    return s.substr(start, slash - start + 1u);
}

std::string extract_basename_for_vfs(const char* fullPath) {
    if (!fullPath || fullPath[0] == '\0') return {};
    std::string s(fullPath);
    size_t start = 0u;
    if (s.size() >= 2u && s[1] == ':' && std::isalpha(static_cast<unsigned char>(s[0])) != 0) {
        start = 2u;
    }
    const size_t slash = s.find_last_of("\\/");
    if (slash != std::string::npos && slash >= start) {
        start = slash + 1u;
    }
    return s.substr(start);
}

bool format_safe_file_locator_path(
    const char* relPath,
    const std::string& prefixDir,
    bool cwdIsExeDir,
    const std::string& shortAbsFallback,
    std::string& outCandidate,
    size_t maxOutBytes) {
    outCandidate.clear();
    if (!relPath || relPath[0] == '\0' || maxOutBytes < 2u) return false;
    std::string rel = normalize_slashes(relPath);
    while (!rel.empty() && rel.front() == '\\') rel.erase(rel.begin());
    if (rel.empty()) return false;
    if (cwdIsExeDir) {
        std::string cand = "..\\MultiMedia\\" + rel;
        if (cand.size() < maxOutBytes) {
            outCandidate = std::move(cand);
            return true;
        }
    }
    if (!shortAbsFallback.empty() && shortAbsFallback.size() < maxOutBytes) {
        outCandidate = shortAbsFallback;
        return true;
    }
    if (!prefixDir.empty()) {
        std::string pfx = normalize_slashes(prefixDir);
        while (!pfx.empty() && pfx.back() == '\\') pfx.pop_back();
        std::string cand = pfx + "\\" + rel;
        if (cand.size() < maxOutBytes) {
            outCandidate = std::move(cand);
            return true;
        }
    }
    return false;
}

bool install_file_locator_hook(HMODULE mainExe, std::string* outReason) {
    if (g_fileLocatorHookInstalled.load(std::memory_order_acquire)) return true;
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(base, 0x1000u, nt, outReason)) return false;
    const size_t imgSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    if (!range_within(kRvaFileLocatorResolve, sizeof(kSigFileLocatorResolve), imgSize)) {
        if (outReason) *outReason = "CFileLocator hook RVA out of bounds";
        return false;
    }
    uint8_t* pResolve = base + kRvaFileLocatorResolve;
    if (std::memcmp(pResolve, kSigFileLocatorResolve, sizeof(kSigFileLocatorResolve)) != 0) {
        if (outReason) *outReason = "CFileLocator prologue mismatch";
        return false;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(pResolve, 6u, PAGE_EXECUTE_READWRITE, &oldProt)) {
        if (outReason) *outReason = "VirtualProtect failed for CFileLocator::Resolve";
        return false;
    }
    uint8_t patch[6] = {0xE9u, 0, 0, 0, 0, 0x90u};
    const int32_t rel = static_cast<int32_t>(
        reinterpret_cast<uint8_t*>(&Hook_FileLocatorResolve) - (pResolve + 5));
    std::memcpy(patch + 1, &rel, 4u);
    std::memcpy(pResolve, patch, 6u);
    DWORD dummy = 0;
    VirtualProtect(pResolve, 6u, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), pResolve, 6u);
    g_fileLocatorHookInstalled.store(true, std::memory_order_release);
    return true;
}

bool install_vfs_long_path_hooks(HMODULE mainExe, std::string* outReason) {
    if (g_vfsHooksInstalled.load(std::memory_order_acquire)) return true;
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(base, 0x1000u, nt, outReason)) return false;
    const size_t imgSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    if (!range_within(kRvaVfsFindDat, sizeof(kSigVfsFindDat), imgSize) ||
        !range_within(kRvaVfsFindInDat, sizeof(kSigVfsFindInDat), imgSize)) {
        if (outReason) *outReason = "VFS hook RVA out of bounds";
        return false;
    }
    uint8_t* pFindDat = base + kRvaVfsFindDat;
    uint8_t* pFindInDat = base + kRvaVfsFindInDat;
    if (std::memcmp(pFindDat, kSigVfsFindDat, sizeof(kSigVfsFindDat)) != 0 ||
        std::memcmp(pFindInDat, kSigVfsFindInDat, sizeof(kSigVfsFindInDat)) != 0) {
        if (outReason) *outReason = "VFS hook prologue mismatch";
        return false;
    }

    auto* stubPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stubPage) {
        if (outReason) *outReason = "VirtualAlloc failed for VFS trampoline";
        return false;
    }
    // Trampoline for 0x00449980 (6B stolen + E9 rel32 back to +6).
    std::memcpy(stubPage, pFindInDat, sizeof(kSigVfsFindInDat));
    stubPage[6] = 0xE9u;
    const int32_t relBack = static_cast<int32_t>((pFindInDat + 6) - (stubPage + 11));
    std::memcpy(stubPage + 7, &relBack, 4u);
    FlushInstructionCache(GetCurrentProcess(), stubPage, 16u);
    DWORD stubOld = 0;
    VirtualProtect(stubPage, 4096u, PAGE_EXECUTE_READ, &stubOld);
    g_origVfsFindInDat = reinterpret_cast<FnVfsFindInDat>(stubPage);

    auto write_jmp6 = [](uint8_t* target, void* detour) -> bool {
        DWORD oldProt = 0;
        if (!VirtualProtect(target, 6u, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
        uint8_t patch[6] = {0xE9u, 0, 0, 0, 0, 0x90u};
        const int32_t rel = static_cast<int32_t>(reinterpret_cast<uint8_t*>(detour) - (target + 5));
        std::memcpy(patch + 1, &rel, 4u);
        std::memcpy(target, patch, 6u);
        DWORD dummy = 0;
        VirtualProtect(target, 6u, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), target, 6u);
        return true;
    };

    if (!write_jmp6(pFindDat, reinterpret_cast<void*>(&Hook_VfsFindDat))) {
        g_origVfsFindInDat = nullptr;
        VirtualFree(stubPage, 0, MEM_RELEASE);
        if (outReason) *outReason = "VirtualProtect failed for VfsFindDat";
        return false;
    }
    if (!write_jmp6(pFindInDat, reinterpret_cast<void*>(&Hook_VfsFindInDat))) {
        DWORD oldProt = 0;
        if (VirtualProtect(pFindDat, 6u, PAGE_EXECUTE_READWRITE, &oldProt)) {
            std::memcpy(pFindDat, kSigVfsFindDat, 6u);
            DWORD dummy = 0;
            VirtualProtect(pFindDat, 6u, oldProt, &dummy);
            FlushInstructionCache(GetCurrentProcess(), pFindDat, 6u);
        }
        g_origVfsFindInDat = nullptr;
        VirtualFree(stubPage, 0, MEM_RELEASE);
        if (outReason) *outReason = "VirtualProtect failed for VfsFindInDat";
        return false;
    }
    g_vfsHooksInstalled.store(true, std::memory_order_release);
    return true;
}

void __cdecl safe_blit_1bpp_color(
    int32_t glyphW, int32_t glyphH, const uint8_t* srcBits,
    int32_t bufW, int32_t bufH, uint16_t* dstBuf,
    int32_t dstX, int32_t dstY, uint32_t color) {
    if (!srcBits || !dstBuf || glyphW <= 0 || glyphH <= 0 || bufW <= 0 || bufH <= 0) return;
    if (dstX >= bufW || dstY >= bufH || dstX <= -glyphW || dstY <= -glyphH) return;
    const int32_t sx0 = (dstX < 0) ? -dstX : 0;
    const int32_t sy0 = (dstY < 0) ? -dstY : 0;
    if (sx0 >= glyphW || sy0 >= glyphH) return;
    const int32_t drawX = dstX + sx0;
    const int32_t drawY = dstY + sy0;
    const int32_t drawW = std::min(glyphW - sx0, bufW - drawX);
    const int32_t drawH = std::min(glyphH - sy0, bufH - drawY);
    if (drawW <= 0 || drawH <= 0) return;

    const int32_t srcStride = (glyphW + 7) >> 3;
    const uint16_t col16 = static_cast<uint16_t>(color & 0xFFFFu);
    for (int32_t row = 0; row < drawH; ++row) {
        const uint8_t* sRow = srcBits + static_cast<size_t>(sy0 + row) * static_cast<size_t>(srcStride);
        uint16_t* dRow = dstBuf + static_cast<size_t>(drawY + row) * static_cast<size_t>(bufW) + static_cast<size_t>(drawX);
        for (int32_t col = 0; col < drawW; ++col) {
            const int32_t sx = sx0 + col;
            if ((sRow[sx >> 3] & (0x80u >> (sx & 7))) != 0u) {
                dRow[col] = col16;
            }
        }
    }
}

void __cdecl safe_blit_1bpp_pixels(
    int32_t glyphW, int32_t glyphH, const uint8_t* maskBits,
    int32_t bufW, int32_t bufH, uint16_t* dstBuf,
    int32_t dstX, int32_t dstY, const uint16_t* srcPixels) {
    if (!maskBits || !dstBuf || !srcPixels || glyphW <= 0 || glyphH <= 0 || bufW <= 0 || bufH <= 0) return;
    if (dstX >= bufW || dstY >= bufH || dstX <= -glyphW || dstY <= -glyphH) return;
    const int32_t sx0 = (dstX < 0) ? -dstX : 0;
    const int32_t sy0 = (dstY < 0) ? -dstY : 0;
    if (sx0 >= glyphW || sy0 >= glyphH) return;
    const int32_t drawX = dstX + sx0;
    const int32_t drawY = dstY + sy0;
    const int32_t drawW = std::min(glyphW - sx0, bufW - drawX);
    const int32_t drawH = std::min(glyphH - sy0, bufH - drawY);
    if (drawW <= 0 || drawH <= 0) return;

    const int32_t maskStride = (glyphW + 7) >> 3;
    for (int32_t row = 0; row < drawH; ++row) {
        const uint8_t* mRow = maskBits + static_cast<size_t>(sy0 + row) * static_cast<size_t>(maskStride);
        const uint16_t* pRow = srcPixels + static_cast<size_t>(sy0 + row) * static_cast<size_t>(glyphW) + static_cast<size_t>(sx0);
        uint16_t* dRow = dstBuf + static_cast<size_t>(drawY + row) * static_cast<size_t>(bufW) + static_cast<size_t>(drawX);
        for (int32_t col = 0; col < drawW; ++col) {
            const int32_t sx = sx0 + col;
            if ((mRow[sx >> 3] & (0x80u >> (sx & 7))) != 0u) {
                dRow[col] = pRow[col];
            }
        }
    }
}

bool install_safe_blit_hooks(HMODULE mainExe, std::string* outReason) {
    if (g_blitHooksInstalled.load(std::memory_order_acquire)) return true;
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(base, 0x1000u, nt, outReason)) return false;
    const size_t imgSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    if (!range_within(kRvaBlit1bppColor, sizeof(kSigBlit1bppColor), imgSize) ||
        !range_within(kRvaBlit1bppPixels, sizeof(kSigBlit1bppPixels), imgSize)) {
        if (outReason) *outReason = "Safe blit hook RVA out of bounds";
        return false;
    }
    uint8_t* pColor = base + kRvaBlit1bppColor;
    uint8_t* pPixels = base + kRvaBlit1bppPixels;
    if (std::memcmp(pColor, kSigBlit1bppColor, sizeof(kSigBlit1bppColor)) != 0 ||
        std::memcmp(pPixels, kSigBlit1bppPixels, sizeof(kSigBlit1bppPixels)) != 0) {
        if (outReason) *outReason = "Safe blit hook prologue mismatch";
        return false;
    }

    auto write_jmp5 = [](uint8_t* target, void* detour) -> bool {
        DWORD oldProt = 0;
        if (!VirtualProtect(target, 5u, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
        uint8_t patch[5] = {0xE9u, 0, 0, 0, 0};
        const int32_t rel = static_cast<int32_t>(reinterpret_cast<uint8_t*>(detour) - (target + 5));
        std::memcpy(patch + 1, &rel, 4u);
        std::memcpy(target, patch, 5u);
        DWORD dummy = 0;
        VirtualProtect(target, 5u, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), target, 5u);
        return true;
    };

    if (!write_jmp5(pColor, reinterpret_cast<void*>(&safe_blit_1bpp_color))) {
        if (outReason) *outReason = "VirtualProtect failed for Blit1bppColor";
        return false;
    }
    if (!write_jmp5(pPixels, reinterpret_cast<void*>(&safe_blit_1bpp_pixels))) {
        DWORD oldProt = 0;
        if (VirtualProtect(pColor, 5u, PAGE_EXECUTE_READWRITE, &oldProt)) {
            std::memcpy(pColor, kSigBlit1bppColor, 5u);
            DWORD dummy = 0;
            VirtualProtect(pColor, 5u, oldProt, &dummy);
            FlushInstructionCache(GetCurrentProcess(), pColor, 5u);
        }
        if (outReason) *outReason = "VirtualProtect failed for Blit1bppPixels";
        return false;
    }
    g_blitHooksInstalled.store(true, std::memory_order_release);
    return true;
}

bool is_ychjl_host_process() {
    return g_isYchjlHost;
}

} // namespace ychjl
