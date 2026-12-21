#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace smzz {

// Official RAD BINKBUFFER SDK header layout (+0x00..+0x5B) + 256-byte safety guard pad.
struct VirtualBinkBuffer {
    uint32_t width = 0;             // +0x00
    uint32_t height = 0;            // +0x04
    uint32_t windowWidth = 0;       // +0x08
    uint32_t windowHeight = 0;      // +0x0C
    uint32_t surfaceType = 0;       // +0x10 (3 = BINKSURFACE565)
    void* buffer = nullptr;         // +0x14
    uint32_t bufferPitch = 0;       // +0x18
    int32_t clientOffsetX = 0;      // +0x1C
    int32_t clientOffsetY = 0;      // +0x20
    uint32_t screenWidth = 0;       // +0x24
    uint32_t screenHeight = 0;      // +0x28
    uint32_t screenDepth = 0;       // +0x2C
    uint32_t extraWindowWidth = 0;  // +0x30
    uint32_t extraWindowHeight = 0; // +0x34
    uint32_t scaleFlags = 0;        // +0x38
    uint32_t stretchWidth = 0;      // +0x3C
    uint32_t stretchHeight = 0;     // +0x40
    int32_t surface = 0;            // +0x44
    void* ddSurface = nullptr;      // +0x48
    void* ddClipper = nullptr;      // +0x4C
    int32_t destX = 0;              // +0x50
    int32_t destY = 0;              // +0x54
    HWND wnd = nullptr;             // +0x58
    uint8_t reservedPad[256] = {};
    bool submittedOnce = false;
    uint8_t* pixelsData = nullptr;
    size_t pixelsSize = 0;
};

static_assert(offsetof(VirtualBinkBuffer, width) == 0x00, "BINKBUFFER.Width offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, height) == 0x04, "BINKBUFFER.Height offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, surfaceType) == 0x10, "BINKBUFFER.SurfaceType offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, buffer) == 0x14, "BINKBUFFER.Buffer offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, bufferPitch) == 0x18, "BINKBUFFER.BufferPitch offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, clientOffsetX) == 0x1C, "BINKBUFFER.ClientOffsetX offset mismatch");
static_assert(offsetof(VirtualBinkBuffer, wnd) == 0x58, "BINKBUFFER.wnd offset mismatch");

// NOPs the 6 leaked MDA/VGA debug writes to hard-coded 0x000B0000 in binkw32.dll v3.0.0.0.
// Returns the number of verified sites patched (0 or 6).
size_t patch_binkw32_vga_debug_writes_buffer(uint8_t* image, size_t imageSize);
size_t patch_binkw32_vga_debug_writes(HMODULE binkMod);

// Returns true if ptr matches Sm_win2.exe's g_App->m_pCanvas (which CApp::Init mistakenly passes as phkResult).
bool is_smzz_canvas_ptr(const void* ptr, HMODULE mainExe);

// Selects the safest Bink sound system while preserving real FMV audio on Windows 11.
// Returns 1 to caller and sets outSoundDisabled=true only if no audio backend succeeds.
int32_t select_bink_sound_system(
    void* openFn,
    uint32_t param,
    bool hasAudioOutput,
    void* fnMiles,
    void* fnDirectSound,
    int32_t(WINAPI* origSetSound)(void*, uint32_t),
    bool& outSoundDisabled);

// Rewrites CD / en/ overlay paths (read-only overlay unless isWriteOperation is true).
bool resolve_nocd_and_l10n_path_with(
    const char* rawName,
    const std::string& exeDir,
    const std::string& lang,
    bool isWriteOperation,
    bool (*fileExists)(const char*),
    std::string& outPath);

// Rewrites CD / en/ overlay paths for _BinkOpen@8, returning true when rewritten.
bool resolve_bink_open_path(
    const char* rawName,
    const std::string& exeDir,
    const std::string& lang,
    bool (*fileExists)(const char*),
    std::string& outPath);

// Installs all No-CD, Virtual Registry, Big5 UTF-16, and D3D11 Presenter IAT hooks.
// Safe to call from DllMain(DLL_PROCESS_ATTACH): performs no LoadLibrary or thread creation.
void install_runtime_hooks(HMODULE selfDll);

// Tears down the D3D11 presenter outside DllMain (e.g. WM_DESTROY or DirectDraw fallback).
void shutdown_runtime_hooks();

// Loader-lock-safe detach signal for DllMain(DLL_PROCESS_DETACH): never joins threads or releases COM.
void notify_process_detach();

} // namespace smzz
