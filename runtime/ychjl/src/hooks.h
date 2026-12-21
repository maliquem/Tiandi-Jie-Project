#pragma once

#include "ddraw_com.h"

#include <cstdint>
#include <string>
#include <windows.h>

namespace ychjl {

// Validates --qa-movie basename (alphanumeric + ._- only, no path separators or traversal).
bool is_safe_qa_movie_basename(const std::string& name);

// Clamps a 1-based --qa-movie-frame target safely to [1, totalFrames] (or [1, 100000] if totalFrames == 0).
uint32_t clamp_bink_seek_frame(int requestedFrame, uint32_t totalFrames);

// Pure helpers for RPG.exe's long-path-safe VFS .DAT lookup hooks (0x00449F50 / 0x00449980).
std::string extract_lower_dir_for_vfs(const char* fullPath);
std::string extract_basename_for_vfs(const char* fullPath);

// Installs safe trampolines fixing RPG.exe's 100B/68B _splitpath stack overflows for root paths >= ~74 chars.
bool install_vfs_long_path_hooks(HMODULE mainExe, std::string* outReason = nullptr);

// Pure helper & hook fixing RPG.exe's CFileLocator::Resolve (0x00441BF0) stack overflow on deep install paths
// (>= ~120 chars), where callers like 0x004478CD (Music000.mp3) and 0x00443780 (Music020.mp3) pass 160B buffers.
bool format_safe_file_locator_path(
    const char* relPath,
    const std::string& prefixDir,
    bool cwdIsExeDir,
    const std::string& shortAbsFallback,
    std::string& outCandidate,
    size_t maxOutBytes = 159u);
bool install_file_locator_hook(HMODULE mainExe, std::string* outReason = nullptr);

// Signed bounds-checked replacements for RPG.exe 1bpp glyph blitters (0x0044E93D / 0x0044E9F7),
// eliminating the ECX=0 -> 4.29B loop wraparound crash when dstX >= bufW (e.g. 984 == 984).
void __cdecl safe_blit_1bpp_color(
    int32_t glyphW, int32_t glyphH, const uint8_t* srcBits,
    int32_t bufW, int32_t bufH, uint16_t* dstBuf,
    int32_t dstX, int32_t dstY, uint32_t color);
void __cdecl safe_blit_1bpp_pixels(
    int32_t glyphW, int32_t glyphH, const uint8_t* maskBits,
    int32_t bufW, int32_t bufH, uint16_t* dstBuf,
    int32_t dstX, int32_t dstY, const uint16_t* srcPixels);
bool install_safe_blit_hooks(HMODULE mainExe, std::string* outReason = nullptr);

// Installs Win11 shims (No-CD, Virtual Registry, Big5 UTF-16, en/ Overlay, VWF, EXE strings, Headless mute).
// Safe to call from DllMain(DLL_PROCESS_ATTACH): performs no LoadLibrary or thread creation.
void install_runtime_hooks(HMODULE selfDll);

// Returns DirectDraw COM proxy callbacks wired to the D3D11Presenter and active config.
DirectDrawCallbacks get_ddraw_callbacks();

// Tears down the D3D11 presenter outside DllMain (e.g. WM_DESTROY).
void shutdown_runtime_hooks();

// Loader-lock-safe detach signal for DllMain(DLL_PROCESS_DETACH): never joins threads or releases COM.
void notify_process_detach();

// Returns true if the current process is RPG.exe (ychjl).
bool is_ychjl_host_process();

} // namespace ychjl
