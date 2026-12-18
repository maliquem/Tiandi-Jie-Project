#pragma once

#include "ddraw_com.h"

#include <windows.h>

namespace ychjl {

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
