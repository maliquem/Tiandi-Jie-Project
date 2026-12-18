#include "iat_hook.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace smzz {

bool patch_module_iat(
    HMODULE module,
    const char* dllName,
    const char* funcName,
    void* replacement,
    void** outOriginal) {
    if (!module || !dllName || !funcName || !replacement) return false;

    auto* base = reinterpret_cast<uint8_t*>(module);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) {
        return false;
    }

    const auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (impDir.VirtualAddress == 0 || impDir.Size == 0) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + impDir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* curDll = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(curDll, dllName) != 0) continue;
        if (desc->FirstThunk == 0) continue;

        auto* firstThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + desc->FirstThunk);

        auto overwrite_thunk = [&](IMAGE_THUNK_DATA32* thunk) -> bool {
            DWORD oldProt = 0;
            if (!VirtualProtect(&thunk->u1.Function, sizeof(DWORD), PAGE_READWRITE, &oldProt)) {
                return false;
            }
            if (outOriginal && *outOriginal == nullptr) {
                *outOriginal = reinterpret_cast<void*>(static_cast<uintptr_t>(thunk->u1.Function));
            }
            thunk->u1.Function = static_cast<DWORD>(reinterpret_cast<uintptr_t>(replacement));
            DWORD dummy = 0;
            VirtualProtect(&thunk->u1.Function, sizeof(DWORD), oldProt, &dummy);
            return true;
        };

        if (desc->OriginalFirstThunk != 0) {
            auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + desc->OriginalFirstThunk);
            for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++firstThunk) {
                if (IMAGE_SNAP_BY_ORDINAL32(origThunk->u1.Ordinal)) continue;
                auto* impByName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
                if (std::strcmp(reinterpret_cast<const char*>(impByName->Name), funcName) != 0) continue;
                return overwrite_thunk(firstThunk);
            }
        } else {
            // No INT: FirstThunk already contains resolved function pointers at runtime.
            HMODULE targetDll = GetModuleHandleA(curDll);
            FARPROC targetProc = targetDll ? GetProcAddress(targetDll, funcName) : nullptr;
            if (!targetProc) continue;
            const auto targetAddr = static_cast<DWORD>(reinterpret_cast<uintptr_t>(targetProc));
            for (; firstThunk->u1.Function != 0; ++firstThunk) {
                if (firstThunk->u1.Function == targetAddr) {
                    return overwrite_thunk(firstThunk);
                }
            }
        }
    }
    return false;
}

bool verify_smzz_binary(HMODULE module) {
    if (!module) return false;
    auto* base = reinterpret_cast<const uint8_t*>(module);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) {
        return false;
    }

    // Check .data section for "SWORDMAN_2" volume marker present in Swordman.exe, Sm_win1.exe, Sm_win2.exe
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    static constexpr const char kVolSig[] = "SWORDMAN_2";
    static constexpr size_t kVolSigLen = sizeof(kVolSig) - 1;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::strncmp(reinterpret_cast<const char*>(sec[i].Name), ".data", 8) != 0) continue;
        const uint8_t* ptr = base + sec[i].VirtualAddress;
        const size_t scanLen = sec[i].Misc.VirtualSize
                                   ? std::min<size_t>(sec[i].SizeOfRawData, sec[i].Misc.VirtualSize)
                                   : sec[i].SizeOfRawData;
        for (size_t off = 0; off + kVolSigLen <= scanLen; ++off) {
            if (std::memcmp(ptr + off, kVolSig, kVolSigLen) == 0) {
                return true;
            }
        }
    }
    return false;
}

} // namespace smzz
