#pragma once

#include <windows.h>

#include <cstdint>

namespace ychjl {

constexpr uint32_t kYchjlExpectedImageBase = 0x00400000u;
constexpr uint32_t kYchjlRpgExeCrc32 = 0x96F835A0u;

// Replaces a named import in a loaded PE32 module's Import Address Table (IAT).
// Stores the previous function pointer in *outOriginal (if non-null).
bool patch_module_iat(
    HMODULE module,
    const char* dllName,
    const char* funcName,
    void* replacement,
    void** outOriginal);

// Verifies whether the loaded PE32 module matches RPG.exe (ychjl V2.0).
bool verify_ychjl_binary(HMODULE module);

} // namespace ychjl
