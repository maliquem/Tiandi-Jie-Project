#include "ddraw_com.h"
#include "hooks.h"
#include "runtime_util.h"

#include <unknwn.h>
#include <windows.h>

#include <mutex>
#include <string>

namespace {

HMODULE g_realDdraw = nullptr;
std::once_flag g_loadOnce;

using FnDirectDrawCreate = HRESULT(WINAPI*)(GUID*, void**, IUnknown*);
using FnDirectDrawCreateEx = HRESULT(WINAPI*)(GUID*, void**, REFIID, IUnknown*);
using FnDirectDrawEnumerateA = HRESULT(WINAPI*)(void*, void*);
using FnDirectDrawEnumerateW = HRESULT(WINAPI*)(void*, void*);

FnDirectDrawCreate g_pDirectDrawCreate = nullptr;
FnDirectDrawCreateEx g_pDirectDrawCreateEx = nullptr;
FnDirectDrawEnumerateA g_pDirectDrawEnumerateA = nullptr;
FnDirectDrawEnumerateW g_pDirectDrawEnumerateW = nullptr;

void load_real_ddraw() {
    std::call_once(g_loadOnce, [] {
        wchar_t sysDir[MAX_PATH] = {};
        const UINT len = GetSystemDirectoryW(sysDir, static_cast<UINT>(std::size(sysDir)));
        if (len == 0 || len >= std::size(sysDir)) return;

        std::wstring path(sysDir, len);
        if (!path.empty() && path.back() != L'\\') path.push_back(L'\\');
        path.append(L"ddraw.dll");

        g_realDdraw = LoadLibraryW(path.c_str());
        if (!g_realDdraw) return;

        g_pDirectDrawCreate = reinterpret_cast<FnDirectDrawCreate>(GetProcAddress(g_realDdraw, "DirectDrawCreate"));
        g_pDirectDrawCreateEx = reinterpret_cast<FnDirectDrawCreateEx>(GetProcAddress(g_realDdraw, "DirectDrawCreateEx"));
        g_pDirectDrawEnumerateA = reinterpret_cast<FnDirectDrawEnumerateA>(GetProcAddress(g_realDdraw, "DirectDrawEnumerateA"));
        g_pDirectDrawEnumerateW = reinterpret_cast<FnDirectDrawEnumerateW>(GetProcAddress(g_realDdraw, "DirectDrawEnumerateW"));
    });
}

} // namespace

extern "C" HRESULT WINAPI Proxy_DirectDrawCreate(GUID* lpGUID, void** lplpDD, IUnknown* pUnkOuter) {
    (void)lpGUID;
    if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;
    if (ychjl::is_ychjl_host_process()) {
        ychjl::RuntimeLogger::instance().logf("DirectDrawCreate intercepted -> creating ychjl COM proxy");
        return ychjl::create_ddraw_proxy(ychjl::get_ddraw_callbacks(), lplpDD);
    }
    load_real_ddraw();
    return g_pDirectDrawCreate ? g_pDirectDrawCreate(lpGUID, lplpDD, pUnkOuter) : E_FAIL;
}

extern "C" HRESULT WINAPI Proxy_DirectDrawCreateEx(GUID* lpGuid, void** lplpDD, REFIID iid, IUnknown* pUnkOuter) {
    (void)lpGuid;
    if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;
    if (ychjl::is_ychjl_host_process()) {
        return ychjl::create_ddraw_proxy_ex(ychjl::get_ddraw_callbacks(), iid, lplpDD);
    }
    load_real_ddraw();
    return g_pDirectDrawCreateEx ? g_pDirectDrawCreateEx(lpGuid, lplpDD, iid, pUnkOuter) : E_FAIL;
}

extern "C" HRESULT WINAPI Proxy_DirectDrawEnumerateA(void* lpCallback, void* lpContext) {
    load_real_ddraw();
    return g_pDirectDrawEnumerateA ? g_pDirectDrawEnumerateA(lpCallback, lpContext) : E_FAIL;
}

extern "C" HRESULT WINAPI Proxy_DirectDrawEnumerateW(void* lpCallback, void* lpContext) {
    load_real_ddraw();
    return g_pDirectDrawEnumerateW ? g_pDirectDrawEnumerateW(lpCallback, lpContext) : E_FAIL;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved) {
    (void)lpReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        ychjl::install_runtime_hooks(hinstDLL);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        // Never join threads, release COM/D3D11, or call FreeLibrary under the OS Loader Lock.
        ychjl::notify_process_detach();
    }
    return TRUE;
}
