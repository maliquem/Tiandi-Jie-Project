#pragma once

#include <windows.h>

namespace smzz {

// Replaces a named import in a loaded PE module's Import Address Table (IAT).
// Stores the previous function pointer in *outOriginal (if non-null).
bool patch_module_iat(
    HMODULE module,
    const char* dllName,
    const char* funcName,
    void* replacement,
    void** outOriginal);

// Verifies whether the given PE module matches an expected 32-bit x86 smzz executable
// (checks PE32 0x014C machine and presence of smzz's "SWORDMAN_2" / registry signature).
bool verify_smzz_binary(HMODULE module);

} // namespace smzz
