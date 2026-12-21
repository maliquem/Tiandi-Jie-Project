#include "l10n_hook.h"

#include "iat_hook.h"
#include "runtime_util.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>

namespace ychjl {
namespace {

alignas(16) uint8_t g_activeVwfWidths[256] = {};
bool g_vwfTableInitialized = false;

// Immortal heap allocations so redirected string pointers remain valid for process lifetime without atexit races.
struct ExePtrToggleSlot {
    uint8_t* addr;
    uint32_t origVal;
    uint32_t enVal;
    bool isCode;
};
std::vector<std::unique_ptr<std::string>>* g_immortalExeStrings = nullptr;
std::vector<ExePtrToggleSlot>* g_exePtrSlots = nullptr;
std::wstring g_localizedWindowTitleW;

void ensure_vwf_table_initialized() {
    if (g_vwfTableInitialized) return;
    std::fill(std::begin(g_activeVwfWidths), std::end(g_activeVwfWidths), kFixedAsciiAdvancePx);
    g_vwfTableInitialized = true;
}

// Verified Font24.Fnt VWF patch sites in RPG.exe (CRC32 0x96F835A0, ImageBase 0x00400000).
const VwfPatchSite kYchjlVwfSites[] = {
    {
        // .MSG dialogue renderer @ 0x00402EE0: ASCII glyph lookup + fixed 12 px advance (`0x00402FF8: sar ebx, 1`).
        // 0x00402FE1..0x00402FFA (26 bytes):
        //   mov edi,[esi+8]; and eax,0FFh; imul edi,eax; mov eax,[esi+18h]; add edi,eax;
        //   mov eax,[esi]; cdq; sub eax,edx; mov ebx,eax; sar ebx,1; inc ebp
        0x002FE1u,
        26u,
        {
            0x8Bu, 0x7Eu, 0x08u,
            0x25u, 0xFFu, 0x00u, 0x00u, 0x00u,
            0x0Fu, 0xAFu, 0xF8u,
            0x8Bu, 0x46u, 0x18u,
            0x03u, 0xF8u,
            0x8Bu, 0x06u,
            0x99u,
            0x2Bu, 0xC2u,
            0x8Bu, 0xD8u,
            0xD1u, 0xFBu,
            0x45u,
        },
        "Font24 .MSG ASCII VWF advance (0x00402FF8)",
    },
    {
        // UI / Name / Item / Battle C-string renderer @ 0x00402C80: fixed 12 px advance (`0x00402D55: sar eax, 1`).
        // 0x00402D4E..0x00402D5A (13 bytes):
        //   mov eax,[esi]; add ebp,edx; cdq; sub eax,edx; sar eax,1; mov [esp+14h],eax
        0x002D4Eu,
        13u,
        {
            0x8Bu, 0x06u,
            0x03u, 0xEAu,
            0x99u,
            0x2Bu, 0xC2u,
            0xD1u, 0xF8u,
            0x89u, 0x44u, 0x24u, 0x14u,
        },
        "Font24 UI C-string ASCII VWF advance (0x00402D55)",
    },
};

bool default_file_exists(const char* path) {
    if (!path || path[0] == '\0') return false;
    const DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool parse_hex_u32_array(JsonCursor& cur, std::vector<uint32_t>& out) {
    out.clear();
    if (!cur.consume('[')) return false;
    if (cur.consume(']')) return true;
    while (true) {
        std::string s;
        uint32_t v = 0;
        if (!cur.parse_string(s) || !parse_hex_u32(s, v)) return false;
        out.push_back(v);
        if (cur.consume(']')) return true;
        if (!cur.consume(',')) return false;
    }
}

std::string strip_trailing_slashes(std::string s) {
    while (!s.empty() && (s.back() == '\\' || s.back() == '/')) {
        s.pop_back();
    }
    return s;
}

// Normalizes a Windows path by collapsing `.` and `..` segments cleanly.
std::string collapse_dot_segments(const std::string& raw) {
    const std::string norm = normalize_slashes(raw);
    std::string prefix;
    size_t idx = 0;
    if (norm.size() >= 2 && std::isalpha(static_cast<unsigned char>(norm[0])) && norm[1] == ':') {
        prefix = norm.substr(0, 2);
        idx = 2;
        if (idx < norm.size() && norm[idx] == '\\') {
            prefix.push_back('\\');
            ++idx;
        }
    }

    std::vector<std::string> parts;
    while (idx < norm.size()) {
        while (idx < norm.size() && norm[idx] == '\\') ++idx;
        if (idx >= norm.size()) break;
        const size_t next = norm.find('\\', idx);
        const std::string seg = (next == std::string::npos) ? norm.substr(idx) : norm.substr(idx, next - idx);
        idx = (next == std::string::npos) ? norm.size() : (next + 1);
        if (seg == ".") continue;
        if (seg == "..") {
            if (!parts.empty() && parts.back() != "..") {
                parts.pop_back();
            } else if (prefix.empty()) {
                parts.push_back(seg);
            }
        } else {
            parts.push_back(seg);
        }
    }

    std::string out = prefix;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out.push_back('\\');
        out.append(parts[i]);
    }
    return out;
}

bool validate_loaded_pe32(
    HMODULE mainExe,
    const IMAGE_NT_HEADERS32*& outNt,
    size_t& outImageSize,
    std::string* outReason) {
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }
    const auto* base = reinterpret_cast<const uint8_t*>(mainExe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) {
        if (outReason) *outReason = "Invalid DOS header";
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) {
        if (outReason) *outReason = "Invalid PE32 header";
        return false;
    }
    const size_t imageSize = nt->OptionalHeader.SizeOfImage;
    if (!validate_pe32_header(base, imageSize, outNt, outReason)) {
        return false;
    }
    outImageSize = imageSize;
    return true;
}

} // namespace

const uint8_t* active_vwf_width_table() {
    ensure_vwf_table_initialized();
    return g_activeVwfWidths;
}

void set_active_vwf_enabled(bool enabled) {
    ensure_vwf_table_initialized();
    std::fill(std::begin(g_activeVwfWidths), std::end(g_activeVwfWidths), kFixedAsciiAdvancePx);
    if (enabled) {
        for (size_t i = 0; i < kVwfAsciiCount; ++i) {
            g_activeVwfWidths[kVwfAsciiFirst + i] = kYchjlVwfAsciiWidths[i];
        }
    }
}

uint32_t measure_ychjl_string_px(const char* text) {
    if (!text) return 0u;
    ensure_vwf_table_initialized();
    uint32_t total = 0u;
    for (size_t i = 0; text[i] != '\0';) {
        const uint8_t b = static_cast<uint8_t>(text[i]);
        if (b <= 0x80u) {
            total += g_activeVwfWidths[b];
            ++i;
        } else {
            total += kFixedCjkAdvancePx;
            i += (text[i + 1] != '\0') ? 2u : 1u;
        }
    }
    return total;
}

const VwfPatchSite* ychjl_vwf_sites(size_t* outCount) {
    if (outCount) *outCount = std::size(kYchjlVwfSites);
    return kYchjlVwfSites;
}

bool verify_ychjl_vwf_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(imageBase, imageSize, nt, outReason)) {
        return false;
    }
    for (const auto& site : kYchjlVwfSites) {
        size_t off = 0;
        if (!map_rva_to_offset(nt, imageSize, site.rva, site.size, isDiskLayout, off)) {
            if (outReason) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "VWF site '%s' RVA 0x%06X out of bounds", site.name, site.rva);
                *outReason = buf;
            }
            return false;
        }
        if (std::memcmp(imageBase + off, site.original, site.size) != 0) {
            if (outReason) {
                char buf[192];
                std::snprintf(buf, sizeof(buf), "VWF site '%s' @ RVA 0x%06X byte mismatch", site.name, site.rva);
                *outReason = buf;
            }
            return false;
        }
    }
    return true;
}

bool apply_ychjl_vwf_patches(HMODULE mainExe, bool enableVwf, std::string* outReason) {
    set_active_vwf_enabled(enableVwf);
    if (!enableVwf) return true;

    const IMAGE_NT_HEADERS32* nt = nullptr;
    size_t imageSize = 0;
    if (!validate_loaded_pe32(mainExe, nt, imageSize, outReason)) {
        return false;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);

    // Transactional Phase 1: verify 100% of VWF sites before writing a single byte.
    if (!verify_ychjl_vwf_sites(base, imageSize, false, outReason)) {
        return false;
    }

    const uint32_t tableAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(active_vwf_width_table()));

    // Site 0 (0x00402FE1, 26 B):
    //   movzx eax, al                         ; 0F B6 C0
    //   mov edi, [esi+8]                      ; 8B 7E 08
    //   imul edi, eax                         ; 0F AF F8
    //   add edi, [esi+18h]                    ; 03 7E 18
    //   movzx ebx, byte ptr [eax + tableAddr] ; 0F B6 98 <imm32>
    //   inc ebp                               ; 45
    //   nop x6                                ; 90 * 6
    uint8_t patch0[26] = {
        0x0Fu, 0xB6u, 0xC0u,
        0x8Bu, 0x7Eu, 0x08u,
        0x0Fu, 0xAFu, 0xF8u,
        0x03u, 0x7Eu, 0x18u,
        0x0Fu, 0xB6u, 0x98u, 0, 0, 0, 0,
        0x45u,
        0x90u, 0x90u, 0x90u, 0x90u, 0x90u, 0x90u,
    };
    std::memcpy(patch0 + 15, &tableAddr, 4u);

    // Site 1 (0x00402D4E, 13 B):
    //   add ebp, edx                          ; 03 EA
    //   movzx eax, byte ptr [ecx + tableAddr] ; 0F B6 81 <imm32>
    //   mov [esp+14h], eax                    ; 89 44 24 14
    uint8_t patch1[13] = {
        0x03u, 0xEAu,
        0x0Fu, 0xB6u, 0x81u, 0, 0, 0, 0,
        0x89u, 0x44u, 0x24u, 0x14u,
    };
    std::memcpy(patch1 + 5, &tableAddr, 4u);

    const uint8_t* payloads[2] = {patch0, patch1};

    // Transactional Phase 2: apply with rollback on failure.
    size_t applied = 0;
    for (size_t i = 0; i < std::size(kYchjlVwfSites); ++i) {
        uint8_t* target = base + kYchjlVwfSites[i].rva;
        DWORD oldProt = 0;
        if (!VirtualProtect(target, kYchjlVwfSites[i].size, PAGE_EXECUTE_READWRITE, &oldProt)) {
            for (size_t r = 0; r < applied; ++r) {
                uint8_t* prev = base + kYchjlVwfSites[r].rva;
                DWORD rbProt = 0;
                if (VirtualProtect(prev, kYchjlVwfSites[r].size, PAGE_EXECUTE_READWRITE, &rbProt)) {
                    std::memcpy(prev, kYchjlVwfSites[r].original, kYchjlVwfSites[r].size);
                    DWORD dummy = 0;
                    VirtualProtect(prev, kYchjlVwfSites[r].size, rbProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), prev, kYchjlVwfSites[r].size);
                }
            }
            if (outReason) *outReason = std::string("VirtualProtect failed on ") + kYchjlVwfSites[i].name;
            return false;
        }
        std::memcpy(target, payloads[i], kYchjlVwfSites[i].size);
        DWORD dummy = 0;
        VirtualProtect(target, kYchjlVwfSites[i].size, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), target, kYchjlVwfSites[i].size);
        ++applied;
    }

    return true;
}

bool parse_exe_strings_json(
    const std::string& jsonText,
    std::vector<ExeStringOverride>& outOverrides,
    std::string* outError) {
    outOverrides.clear();
    size_t startOff = 0;
    if (jsonText.size() >= 3 &&
        static_cast<unsigned char>(jsonText[0]) == 0xEFu &&
        static_cast<unsigned char>(jsonText[1]) == 0xBBu &&
        static_cast<unsigned char>(jsonText[2]) == 0xBFu) {
        startOff = 3;
    }
    const std::string body = startOff ? jsonText.substr(startOff) : jsonText;
    JsonCursor cur{body, 0};

    if (!cur.consume('{')) {
        if (outError) *outError = "Expected root JSON object";
        return false;
    }

    bool foundOverrides = false;
    if (!cur.consume('}')) {
        while (true) {
            std::string key;
            if (!cur.parse_string(key) || !cur.consume(':')) {
                if (outError) *outError = "Invalid root key in ychjl_exe_strings.json";
                return false;
            }
            if (key == "overrides") {
                foundOverrides = true;
                if (!cur.consume('[')) {
                    if (outError) *outError = "'overrides' must be a JSON array";
                    return false;
                }
                if (!cur.consume(']')) {
                    while (true) {
                        if (!cur.consume('{')) {
                            if (outError) *outError = "Expected override object";
                            return false;
                        }
                        ExeStringOverride ov;
                        bool hasVa = false;
                        bool hasTarget = false;
                        if (!cur.consume('}')) {
                            while (true) {
                                std::string fkey;
                                if (!cur.parse_string(fkey) || !cur.consume(':')) {
                                    if (outError) *outError = "Invalid override field key";
                                    return false;
                                }
                                if (fkey == "entry_id") {
                                    if (!cur.parse_string(ov.entryId)) return false;
                                } else if (fkey == "va_hex") {
                                    std::string vaStr;
                                    if (!cur.parse_string(vaStr) || !parse_hex_u32(vaStr, ov.va)) return false;
                                    hasVa = true;
                                } else if (fkey == "text_xrefs_hex") {
                                    if (!parse_hex_u32_array(cur, ov.textXrefs)) return false;
                                } else if (fkey == "data_ptr_slots_hex") {
                                    if (!parse_hex_u32_array(cur, ov.dataPtrSlots)) return false;
                                } else if (fkey == "target") {
                                    if (!cur.parse_string(ov.target)) return false;
                                    hasTarget = true;
                                } else {
                                    if (!cur.skip_value()) return false;
                                }
                                if (cur.consume('}')) break;
                                if (!cur.consume(',')) {
                                    if (outError) *outError = "Expected ',' or '}' in override object";
                                    return false;
                                }
                            }
                        }
                        if (!hasVa || !hasTarget || ov.entryId.empty()) {
                            if (outError) *outError = "Override missing entry_id, va_hex, or target";
                            return false;
                        }
                        outOverrides.push_back(std::move(ov));
                        if (cur.consume(']')) break;
                        if (!cur.consume(',')) {
                            if (outError) *outError = "Expected ',' or ']' in overrides array";
                            return false;
                        }
                    }
                }
            } else {
                if (!cur.skip_value()) {
                    if (outError) *outError = "Failed skipping unknown root key";
                    return false;
                }
            }
            if (cur.consume('}')) break;
            if (!cur.consume(',')) {
                if (outError) *outError = "Expected ',' or '}' in root object";
                return false;
            }
        }
    }

    if (!foundOverrides) {
        if (outError) *outError = "Missing 'overrides' array in ychjl_exe_strings.json";
        return false;
    }
    return true;
}

bool apply_ychjl_exe_strings(
    HMODULE mainExe,
    const std::vector<ExeStringOverride>& overrides,
    std::string* outReason) {
    if (overrides.empty()) return true;

    const IMAGE_NT_HEADERS32* nt = nullptr;
    size_t imageSize = 0;
    if (!validate_loaded_pe32(mainExe, nt, imageSize, outReason)) {
        return false;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const uintptr_t actualBase = reinterpret_cast<uintptr_t>(base);

    struct ResolvedWrite {
        uint8_t* addr;
        uint32_t expectedOld;
        size_t overrideIdx;
        bool isCode;
    };
    std::vector<ResolvedWrite> writes;

    // Transactional Phase 1: verify 100% of VAs, .data slots, and .text imm32 operands before writing.
    for (size_t idx = 0; idx < overrides.size(); ++idx) {
        const auto& ov = overrides[idx];
        if (ov.va < kYchjlExpectedImageBase) {
            if (outReason) *outReason = "Override VA below ImageBase: " + ov.entryId;
            return false;
        }
        const uint32_t strRva = ov.va - kYchjlExpectedImageBase;
        if (static_cast<size_t>(strRva) + 1u >= imageSize || base[strRva] == 0u) {
            if (outReason) *outReason = "Original string missing/empty: " + ov.entryId;
            return false;
        }
        const uint32_t expectedVa = static_cast<uint32_t>(actualBase + strRva);

        for (uint32_t slotVa : ov.dataPtrSlots) {
            if (slotVa < kYchjlExpectedImageBase) return false;
            const uint32_t slotRva = slotVa - kYchjlExpectedImageBase;
            if (static_cast<size_t>(slotRva) + 4u > imageSize) {
                if (outReason) *outReason = ".data slot out of bounds: " + ov.entryId;
                return false;
            }
            uint32_t curVal = 0;
            std::memcpy(&curVal, base + slotRva, 4u);
            if (curVal != expectedVa) {
                if (outReason) {
                    char buf[192];
                    std::snprintf(
                        buf, sizeof(buf),
                        "%s: .data slot 0x%08X holds 0x%08X, expected 0x%08X",
                        ov.entryId.c_str(), slotVa, curVal, expectedVa);
                    *outReason = buf;
                }
                return false;
            }
            writes.push_back({base + slotRva, expectedVa, idx, false});
        }

        uint8_t vaLe[4];
        std::memcpy(vaLe, &expectedVa, 4u);
        for (uint32_t xrefVa : ov.textXrefs) {
            if (xrefVa < kYchjlExpectedImageBase) return false;
            const uint32_t xrefRva = xrefVa - kYchjlExpectedImageBase;
            if (static_cast<size_t>(xrefRva) + 8u > imageSize) {
                if (outReason) *outReason = ".text xref out of bounds: " + ov.entryId;
                return false;
            }
            const uint8_t op = base[xrefRva];
            const bool isPushMov =
                (op == 0x68u || op == 0xBFu || op == 0xBEu) &&
                std::memcmp(base + xrefRva + 1u, vaLe, 4u) == 0;
            const bool isMovEsp =
                op == 0xC7u && base[xrefRva + 1u] == 0x44u && base[xrefRva + 2u] == 0x24u &&
                std::memcmp(base + xrefRva + 4u, vaLe, 4u) == 0;
            if (!isPushMov && !isMovEsp) {
                if (outReason) {
                    char buf[192];
                    std::snprintf(
                        buf, sizeof(buf),
                        "%s: .text xref 0x%08X is not a safe string load of 0x%08X",
                        ov.entryId.c_str(), xrefVa, expectedVa);
                    *outReason = buf;
                }
                return false;
            }
            const size_t immOff = isMovEsp ? 4u : 1u;
            writes.push_back({base + xrefRva + immOff, expectedVa, idx, true});
        }
    }

    // Transactional Phase 2: allocate immortal strings and apply writes with rollback on failure.
    if (!g_immortalExeStrings) {
        g_immortalExeStrings = new std::vector<std::unique_ptr<std::string>>();
    }
    const size_t baseStrCount = g_immortalExeStrings->size();
    std::vector<uint32_t> newPtrs(overrides.size(), 0u);
    std::wstring pendingTitleW;

    for (size_t idx = 0; idx < overrides.size(); ++idx) {
        auto strObj = std::make_unique<std::string>(overrides[idx].target);
        newPtrs[idx] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strObj->c_str()));
        if (overrides[idx].entryId == "exe_win_title" || overrides[idx].va == 0x00468118u) {
            pendingTitleW = utf8_to_wstring(overrides[idx].target);
        }
        g_immortalExeStrings->push_back(std::move(strObj));
    }

    size_t applied = 0;
    for (const auto& w : writes) {
        DWORD oldProt = 0;
        const DWORD newProt = w.isCode ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
        if (!VirtualProtect(w.addr, 4u, newProt, &oldProt)) {
            for (size_t r = 0; r < applied; ++r) {
                DWORD rbProt = 0;
                const DWORD rbNew = writes[r].isCode ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
                if (VirtualProtect(writes[r].addr, 4u, rbNew, &rbProt)) {
                    std::memcpy(writes[r].addr, &writes[r].expectedOld, 4u);
                    DWORD dummy = 0;
                    VirtualProtect(writes[r].addr, 4u, rbProt, &dummy);
                    if (writes[r].isCode) {
                        FlushInstructionCache(GetCurrentProcess(), writes[r].addr, 4u);
                    }
                }
            }
            g_immortalExeStrings->resize(baseStrCount);
            if (outReason) *outReason = "VirtualProtect failed during .EXE string injection";
            return false;
        }
        std::memcpy(w.addr, &newPtrs[w.overrideIdx], 4u);
        DWORD dummy = 0;
        VirtualProtect(w.addr, 4u, oldProt, &dummy);
        if (w.isCode) {
            FlushInstructionCache(GetCurrentProcess(), w.addr, 4u);
        }
        ++applied;
    }

    if (!pendingTitleW.empty()) {
        g_localizedWindowTitleW = std::move(pendingTitleW);
    }
    if (!g_exePtrSlots) {
        g_exePtrSlots = new std::vector<ExePtrToggleSlot>();
    }
    for (const auto& w : writes) {
        g_exePtrSlots->push_back({w.addr, w.expectedOld, newPtrs[w.overrideIdx], w.isCode});
    }
    return true;
}

bool set_ychjl_exe_strings_enabled(bool enableEn) {
    if (!g_exePtrSlots || g_exePtrSlots->empty()) return false;
    for (const auto& s : *g_exePtrSlots) {
        DWORD oldProt = 0;
        const DWORD newProt = s.isCode ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
        if (!VirtualProtect(s.addr, 4u, newProt, &oldProt)) return false;
        const uint32_t val = enableEn ? s.enVal : s.origVal;
        std::memcpy(s.addr, &val, 4u);
        DWORD dummy = 0;
        VirtualProtect(s.addr, 4u, oldProt, &dummy);
        if (s.isCode) {
            FlushInstructionCache(GetCurrentProcess(), s.addr, 4u);
        }
    }
    return true;
}

bool set_ychjl_char_spacing_enabled(HMODULE mainExe, bool compactAscii, std::string* outReason) {
    // Verified `push 0x05` (6A 05) DrawMsg letter-spacing arguments in RPG.exe (CRC32 0x96F835A0).
    // English .MSG lines are wrapped to <=575 px with extra=0; original +5 px per char overflows
    // bufW=984 (e.g. Mp0000.msg "It's no use..." -> 124+569+59*5=988) and triggers ECX=0 underflow in 0x0044E93D.
    static constexpr uint32_t kSpacingPushRvas[3] = {0x0020CBu, 0x0048B0u, 0x0049CEu};
    const IMAGE_NT_HEADERS32* nt = nullptr;
    size_t imageSize = 0;
    if (!validate_loaded_pe32(mainExe, nt, imageSize, outReason)) {
        return false;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    for (uint32_t rva : kSpacingPushRvas) {
        if (!range_within(rva, 2u, imageSize) ||
            base[rva] != 0x6Au ||
            (base[rva + 1u] != 0x05u && base[rva + 1u] != 0x00u)) {
            if (outReason) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "Char-spacing push site RVA 0x%06X mismatch", rva);
                *outReason = buf;
            }
            return false;
        }
    }
    const uint8_t targetImm = compactAscii ? 0x00u : 0x05u;
    uint8_t prevImm[3] = {};
    for (size_t i = 0; i < 3u; ++i) {
        prevImm[i] = base[kSpacingPushRvas[i] + 1u];
    }
    for (size_t i = 0; i < 3u; ++i) {
        uint8_t* immPtr = base + kSpacingPushRvas[i] + 1u;
        DWORD oldProt = 0;
        if (!VirtualProtect(immPtr, 1u, PAGE_EXECUTE_READWRITE, &oldProt)) {
            for (size_t r = 0; r < i; ++r) {
                uint8_t* rbPtr = base + kSpacingPushRvas[r] + 1u;
                DWORD rbProt = 0;
                if (VirtualProtect(rbPtr, 1u, PAGE_EXECUTE_READWRITE, &rbProt)) {
                    *rbPtr = prevImm[r];
                    DWORD dummy = 0;
                    VirtualProtect(rbPtr, 1u, rbProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), rbPtr, 1u);
                }
            }
            if (outReason) *outReason = "VirtualProtect failed on char-spacing push site";
            return false;
        }
        *immPtr = targetImm;
        DWORD dummy = 0;
        VirtualProtect(immPtr, 1u, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), immPtr, 1u);
    }
    return true;
}

bool apply_ychjl_exe_strings_from_file(
    HMODULE mainExe,
    const std::string& jsonPath,
    std::string* outReason) {
    const std::wstring jsonPathW = utf8_to_wstring(jsonPath);
    std::ifstream ifs(jsonPathW.c_str(), std::ios::binary);
    if (!ifs) {
        if (outReason) *outReason = "Localized EXE string table not found: " + jsonPath;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    std::vector<ExeStringOverride> overrides;
    if (!parse_exe_strings_json(oss.str(), overrides, outReason)) {
        return false;
    }
    return apply_ychjl_exe_strings(mainExe, overrides, outReason);
}

const std::wstring& localized_window_title_utf16() {
    return g_localizedWindowTitleW;
}

bool is_non_overlay_filename(const std::string& relPath) {
    const std::string norm = lower_ascii(normalize_slashes(relPath));
    const size_t slash = norm.find_last_of('\\');
    const std::string base = (slash == std::string::npos) ? norm : norm.substr(slash + 1);
    if (base.empty()) return true;

    if (base.rfind("save", 0) == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".sav") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".log") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".ini") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".dll") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".exe") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".dyn") == 0) return true;
    return false;
}

bool resolve_ychjl_overlay_path(
    const char* path,
    const std::string& exeDir,
    const std::string& gameRootDir,
    const std::string& language,
    bool isWriteOperation,
    std::string& outResolvedPath,
    bool (*fileExistsFn)(const char*)) {
    if (!path || path[0] == '\0' || exeDir.empty() || gameRootDir.empty() || isWriteOperation) {
        return false;
    }
    if (lower_ascii(language) != "en") {
        return false;
    }

    const std::string normIn = normalize_slashes(path);
    const std::string cleanExe = strip_trailing_slashes(collapse_dot_segments(exeDir));
    const std::string cleanRoot = strip_trailing_slashes(collapse_dot_segments(gameRootDir));
    if (cleanRoot.empty()) return false;

    const bool isAbsolute =
        (normIn.size() >= 2 && std::isalpha(static_cast<unsigned char>(normIn[0])) && normIn[1] == ':') ||
        (normIn.size() >= 2 && normIn[0] == '\\' && normIn[1] == '\\');

    std::string fullPath = isAbsolute ? collapse_dot_segments(normIn)
                                      : collapse_dot_segments(cleanExe + "\\" + normIn);

    const std::string lowerFull = lower_ascii(fullPath);
    const std::string lowerRootPrefix = lower_ascii(cleanRoot) + "\\";
    if (lowerFull.size() <= lowerRootPrefix.size() ||
        lowerFull.compare(0, lowerRootPrefix.size(), lowerRootPrefix) != 0) {
        return false;
    }

    const std::string relFromRoot = fullPath.substr(lowerRootPrefix.size());
    const std::string lowerRel = lower_ascii(relFromRoot);

    // Avoid double-prefixing if path is already under en\ .
    if (lowerRel == "en" || lowerRel.rfind("en\\", 0) == 0) {
        return false;
    }

    // Only overlay assets under MultiMedia\ or exe\ (never saves/logs/binaries).
    const bool inOverlayTree =
        lowerRel.rfind("multimedia\\", 0) == 0 ||
        lowerRel.rfind("exe\\", 0) == 0;
    if (!inOverlayTree || is_non_overlay_filename(relFromRoot)) {
        return false;
    }

    std::string candidate = cleanRoot + "\\en\\" + relFromRoot;
    auto existsCheck = fileExistsFn ? fileExistsFn : default_file_exists;
    if (!existsCheck(candidate.c_str())) {
        return false;
    }
    outResolvedPath = std::move(candidate);
    return true;
}

} // namespace ychjl
