#pragma once

#include <windows.h>

namespace smzz {

// Installs all No-CD, Virtual Registry, Big5 UTF-16, and D3D11 Presenter IAT hooks.
// Safe to call from DllMain(DLL_PROCESS_ATTACH): performs no LoadLibrary or thread creation.
void install_runtime_hooks(HMODULE selfDll);

// Tears down the D3D11 presenter outside DllMain (e.g. WM_DESTROY or DirectDraw fallback).
void shutdown_runtime_hooks();

// Loader-lock-safe detach signal for DllMain(DLL_PROCESS_DETACH): never joins threads or releases COM.
void notify_process_detach();

} // namespace smzz
