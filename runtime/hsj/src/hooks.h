#pragma once

#include "binary_verify.h"
#include "ddraw_com.h"

#include <cstdint>
#include <string>
#include <windows.h>

namespace hsj {

// Validates --qa-movie basename (alphanumeric + ._- only, no path separators or traversal).
bool is_safe_qa_movie_basename(const std::string& name);

// Clamps a 1-based --qa-movie-frame target safely to [1, totalFrames] (or [1, 100000] if totalFrames == 0).
uint32_t clamp_bink_seek_frame(int requestedFrame, uint32_t totalFrames);

// Runs PE32/StarForce preflight and installs Win11 IAT shims (No-CD PLAY_DISC, Virtual Registry Dynasty,
// Big5->UTF-16, en/ Overlay, Bink FMV subtitles, Headless mute) ONLY on CleanUnpacked hsj binaries.
// On StarForceEncrypted Rpg.exe, logs a clear warning and installs ZERO patches.
void install_runtime_hooks(HMODULE selfDll);

// Returns DirectDraw COM proxy callbacks wired to the D3D11Presenter and active config.
DirectDrawCallbacks get_ddraw_callbacks();

// Tears down the D3D11 presenter outside DllMain (e.g. WM_DESTROY).
void shutdown_runtime_hooks();

// Loader-lock-safe detach signal for DllMain(DLL_PROCESS_DETACH): never joins threads or releases COM.
void notify_process_detach();

// Returns true iff the current process is an unpacked hsj Rpg.exe / Rpg_clean.exe.
bool is_hsj_host_process();

// Returns the last PE32/StarForce preflight status determined during install_runtime_hooks.
HsjBinaryStatus host_binary_status();

} // namespace hsj
