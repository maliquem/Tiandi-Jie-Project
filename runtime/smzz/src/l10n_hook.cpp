#include "l10n_hook.h"

#include "runtime_util.h"
#include "widescreen_patch.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>

namespace smzz {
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
bool g_chaTurSitesStateKnown = false;
bool g_chaTurSitesEnabled = false;
std::wstring g_localizedWindowTitleW;
uintptr_t g_cfontDrawTextAddr = 0u;

void ensure_vwf_table_initialized() {
    if (g_vwfTableInitialized) return;
    std::fill(std::begin(g_activeVwfWidths), std::end(g_activeVwfWidths), kFixedAsciiAdvancePx);
    g_vwfTableInitialized = true;
}

uint32_t __fastcall measure_cmisbri_title_px(const char* text) {
    const uint32_t width = measure_smzz_string_px(text);
    // CMisBri computes (144 - ecx) >> 1 unsigned; clamp at 144 to prevent underflow.
    return std::min<uint32_t>(width, 144u);
}

void __fastcall title_menu_draw_text_hook(
    void* fontThis,
    void* /*unusedEdx*/,
    int32_t boxW,
    int32_t boxH,
    void* dst,
    int32_t origX,
    int32_t y,
    int32_t arg0,
    const char* text,
    int32_t flags) {
    // The Title menu SAF sprite canvas is wider (~116 px), while the visible menu box spans [0..62 px]
    // (origX=7 + 4*12 px CJK + 7 px right margin). Center inside the 62 px visual frame.
    constexpr int32_t kTitleMenuVisualWidthPx = 62;
    int32_t x = origX;
    if (text && boxW > 0) {
        const int32_t textW = static_cast<int32_t>(measure_smzz_string_px(text));
        const int32_t frameW = std::min<int32_t>(boxW, kTitleMenuVisualWidthPx);
        if (textW > 0) {
            x = std::max<int32_t>(3, (frameW - textW) / 2);
        }
    }
    using DrawTextFn = void(__thiscall*)(void*, int32_t, int32_t, void*, int32_t, int32_t, int32_t, const char*, int32_t);
    if (g_cfontDrawTextAddr) {
        reinterpret_cast<DrawTextFn>(g_cfontDrawTextAddr)(fontThis, boxW, boxH, dst, x, y, arg0, text, flags);
    }
}

// Verified VWF patch sites in Sm_win2.exe (.text, ImageBase=0x00400000).
// All 3 RVAs are strictly disjoint from the 41 widescreen patch sites in widescreen_patch.cpp.
const VwfPatchSite kSmzzWin2VwfSites[] = {
    {
        // CFont::DrawText (0x00416430): ASCII branch advance (replaces `mov eax,[esi]; add edi,edx; cdq; sub eax,edx; sar eax,1`).
        // Blitters 0x004021FD & 0x0040229B already blit all 12 horizontal glyph columns ([esi+0x00]=12).
        0x016477u,
        9u,
        {0x8Bu, 0x06u, 0x03u, 0xFAu, 0x99u, 0x2Bu, 0xC2u, 0xD1u, 0xF8u},
        "CFont::DrawText ASCII VWF advance",
    },
    {
        // CMessageBox::TickTypewriter (0x00434C30): ASCII line-wrap right-margin check (replaces `fontW/2` with g_activeVwfWidths[al]).
        0x034C89u,
        23u,
        {
            0x8Bu, 0x86u, 0x94u, 0x02u, 0x00u, 0x00u,
            0x8Bu, 0xBEu, 0x7Cu, 0x02u, 0x00u, 0x00u,
            0x99u, 0x2Bu, 0xC2u,
            0x8Bu, 0x96u, 0x60u, 0x02u, 0x00u, 0x00u,
            0xD1u, 0xF8u,
        },
        "CMessageBox::TickTypewriter ASCII VWF wrap check",
    },
    {
        // CMisBri::Draw (0x0042FA30): stage title banner centering (replaces `strlen * 6` with measure_cmisbri_title_px).
        0x02FB23u,
        23u,
        {
            0xF2u, 0xAEu,
            0x8Bu, 0xC2u,
            0xC7u, 0x44u, 0x24u, 0x28u, 0x05u, 0x00u, 0x00u, 0x00u,
            0x99u, 0xF7u, 0xD1u, 0x2Bu, 0xC2u, 0x49u, 0xD1u, 0xF8u,
            0x0Fu, 0xAFu, 0xC8u,
        },
        "CMisBri::Draw stage title VWF width",
    },
    {
        // CTitle::DrawMenuLoop (0x0044DC7F): replaces hardcoded x=7 CFont::DrawText call with VWF centering hook.
        0x04DC7Fu,
        5u,
        {0xE8u, 0xACu, 0x87u, 0xFCu, 0xFFu},
        "CTitle::DrawMenuLoop VWF horizontal centering",
    },
    {
        // CChaTur::DrawTurnNumber (0x004054B8): replaces multiplicative Chinese '十' decomposition with base-10 decimal.
        0x0054B8u,
        16u,
        {
            0x83u, 0xF9u, 0x0Au, 0x89u, 0x44u, 0x24u, 0x18u, 0x7Fu,
            0x07u, 0x49u, 0x89u, 0x4Cu, 0x24u, 0x10u, 0xEBu, 0x48u,
        },
        "CChaTur::DrawTurnNumber decimal base-10 decomposition",
    },
    {
        // CChaTur::DrawTurnNumber (0x004055B1): tightens digit-to-digit advance from 22 px (0x16) to 14 px (0x0E).
        0x0055B1u,
        3u,
        {0x83u, 0xC6u, 0x16u},
        "CChaTur::DrawTurnNumber decimal digit spacing",
    },
};

// Complete verified catalog of all 47 user-facing Big5 strings in Sm_win2.exe (mirrors tools/smzz/exe_strings.py).
const ExeStringSite kSmzzWin2ExeStringSites[] = {
    {"exe_win_title", 0x0046A654u, 0, {}, 1, {0x0046A650u}},
    {"exe_title_new", 0x0046A4F4u, 0, {}, 1, {0x0046A49Cu}},
    {"exe_title_load", 0x0045E318u, 0, {}, 3, {0x0045E304u, 0x00469D28u, 0x0046A4A0u}},
    {"exe_title_replay", 0x0046A4E8u, 0, {}, 1, {0x0046A4A4u}},
    {"exe_title_exit", 0x0046A4DCu, 0, {}, 1, {0x0046A4A8u}},
    {"exe_camp_bag", 0x0045E354u, 0, {}, 1, {0x0045E2F0u}},
    {"exe_camp_forge", 0x0045E348u, 0, {}, 1, {0x0045E2F4u}},
    {"exe_camp_status", 0x0045E33Cu, 0, {}, 1, {0x0045E2F8u}},
    {"exe_camp_souls", 0x0045E330u, 0, {}, 1, {0x0045E2FCu}},
    {"exe_camp_save", 0x0045E324u, 0, {}, 2, {0x0045E300u, 0x00469D2Cu}},
    {"exe_camp_depart", 0x0045E30Cu, 0, {}, 1, {0x0045E308u}},
    {"exe_prompt_depart", 0x0045E460u, 1, {0x00404A43u}, 0, {}},
    {"exe_prompt_title", 0x0045E478u, 1, {0x00404A23u}, 0, {}},
    {"exe_prompt_forge", 0x00468484u, 1, {0x00414669u}, 0, {}},
    {"exe_prompt_sell", 0x00468A20u, 1, {0x0041F8A4u}, 0, {}},
    {"exe_prompt_drop", 0x00468A34u, 1, {0x0041F84Du}, 0, {}},
    {"exe_prompt_buy", 0x00468A48u, 1, {0x0041FC29u}, 0, {}},
    {"exe_prompt_souls", 0x00469EC8u, 1, {0x00441131u}, 0, {}},
    {"exe_ui_pack", 0x00468458u, 3, {0x00413B0Cu, 0x004140F4u, 0x0041D17Du}, 0, {}},
    {"exe_ui_select_item", 0x00468460u, 1, {0x0041381Eu}, 0, {}},
    {"exe_ui_preview", 0x0046846Cu, 1, {0x00413E02u}, 0, {}},
    {"exe_ui_forge_into", 0x00468478u, 1, {0x00414772u}, 0, {}},
    {"exe_act_give", 0x00468924u, 0, {}, 2, {0x004688D4u, 0x004688E0u}},
    {"exe_act_equip", 0x0046891Cu, 0, {}, 2, {0x004688D8u, 0x004688F0u}},
    {"exe_act_unequip", 0x0046890Cu, 0, {}, 2, {0x004688E4u, 0x004688FCu}},
    {"exe_act_drop", 0x00468914u, 0, {}, 4, {0x004688DCu, 0x004688E8u, 0x004688F4u, 0x00468900u}},
    {"exe_act_sell", 0x00468904u, 0, {}, 2, {0x004688ECu, 0x004688F8u}},
    {"exe_shop_weapon", 0x004689A8u, 0, {}, 1, {0x0046898Cu}},
    {"exe_shop_sundry", 0x004689A0u, 0, {}, 1, {0x00468990u}},
    {"exe_shop_herb", 0x00468998u, 0, {}, 1, {0x00468994u}},
    {"exe_brief_win", 0x0046977Cu, 1, {0x0042FB75u}, 0, {}},
    {"exe_brief_lose", 0x00469770u, 1, {0x0042FCBDu}, 0, {}},
    {"exe_stat_atk_up_end", 0x00469AE4u, 0, {}, 1, {0x004699ACu}},
    {"exe_stat_def_up_end", 0x00469ACCu, 0, {}, 1, {0x004699B0u}},
    {"exe_stat_skl_up_end", 0x00469AB4u, 0, {}, 1, {0x004699B4u}},
    {"exe_stat_agi_up_end", 0x00469A9Cu, 0, {}, 1, {0x004699B8u}},
    {"exe_stat_phys_ward_end", 0x00469A84u, 0, {}, 1, {0x004699BCu}},
    {"exe_stat_mag_ward_end", 0x00469A6Cu, 0, {}, 1, {0x004699C0u}},
    {"exe_stat_berserk_end", 0x00469A58u, 0, {}, 1, {0x004699C4u}},
    {"exe_stat_paralyze_end", 0x00469A44u, 0, {}, 1, {0x004699C8u}},
    {"exe_stat_bind_end", 0x00469A30u, 0, {}, 1, {0x004699CCu}},
    {"exe_stat_seal_end", 0x00469A1Cu, 0, {}, 1, {0x004699D0u}},
    {"exe_stat_illusion_end", 0x00469A08u, 0, {}, 1, {0x004699D4u}},
    {"exe_stat_poison_end", 0x004699F4u, 0, {}, 1, {0x004699D8u}},
    {"exe_stat_freeze_end", 0x004699E0u, 0, {}, 1, {0x004699DCu}},
    {"exe_postgame_congrats", 0x0045E878u, 1, {0x00408EE8u}, 0, {}},
    {"exe_postgame_serial", 0x0045E7E4u, 1, {0x00408F29u}, 0, {}},
};

std::string normalize_slashes(std::string s) {
    for (char& c : s) {
        if (c == '/') c = '\\';
    }
    return s;
}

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
            g_activeVwfWidths[kVwfAsciiFirst + i] = kSmzzVwfAsciiWidths[i];
        }
    }
}

uint32_t measure_smzz_string_px(const char* text) {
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

void __fastcall format_cha_tur_decimal_digits(int32_t turn, int32_t* outSlots3) {
    if (!outSlots3) return;
    outSlots3[0] = -1;
    outSlots3[1] = -1;
    outSlots3[2] = -1;
    if (turn <= 0) return;
    if (turn > 999) turn = 999;
    auto digit_slot = [](int32_t d) -> int32_t { return (d == 0) ? 9 : (d - 1); };
    if (turn < 10) {
        outSlots3[0] = digit_slot(turn);
    } else if (turn < 100) {
        outSlots3[0] = digit_slot(turn / 10);
        outSlots3[1] = digit_slot(turn % 10);
    } else {
        outSlots3[0] = digit_slot(turn / 100);
        outSlots3[1] = digit_slot((turn / 10) % 10);
        outSlots3[2] = digit_slot(turn % 10);
    }
}

const VwfPatchSite* smzz_win2_vwf_sites(size_t* outCount) {
    if (outCount) *outCount = std::size(kSmzzWin2VwfSites);
    return kSmzzWin2VwfSites;
}

const ExeStringSite* smzz_win2_exe_string_sites(size_t* outCount) {
    if (outCount) *outCount = std::size(kSmzzWin2ExeStringSites);
    return kSmzzWin2ExeStringSites;
}

bool verify_smzz_win2_vwf_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(imageBase, imageSize, nt, outReason)) {
        return false;
    }
    for (const auto& site : kSmzzWin2VwfSites) {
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

bool verify_smzz_win2_exe_string_sites(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(imageBase, imageSize, nt, outReason)) {
        return false;
    }

    for (const auto& site : kSmzzWin2ExeStringSites) {
        if (site.va < kSmzzExpectedImageBase) {
            if (outReason) *outReason = std::string("Invalid VA for ") + site.entryId;
            return false;
        }
        const uint32_t strRva = site.va - kSmzzExpectedImageBase;
        size_t strOff = 0;
        if (!map_rva_to_offset(nt, imageSize, strRva, 2u, isDiskLayout, strOff) || imageBase[strOff] == 0u) {
            if (outReason) *outReason = std::string("String VA invalid/empty for ") + site.entryId;
            return false;
        }

        for (uint8_t i = 0; i < site.dataPtrSlotCount; ++i) {
            const uint32_t slotVa = site.dataPtrSlots[i];
            if (slotVa < kSmzzExpectedImageBase) return false;
            size_t slotOff = 0;
            if (!map_rva_to_offset(nt, imageSize, slotVa - kSmzzExpectedImageBase, 4u, isDiskLayout, slotOff)) {
                if (outReason) *outReason = std::string(".data slot out of bounds for ") + site.entryId;
                return false;
            }
            uint32_t actual = 0;
            std::memcpy(&actual, imageBase + slotOff, 4u);
            if (actual != site.va) {
                if (outReason) {
                    char buf[192];
                    std::snprintf(
                        buf, sizeof(buf),
                        "%s: .data slot 0x%08X holds 0x%08X, expected 0x%08X",
                        site.entryId, slotVa, actual, site.va);
                    *outReason = buf;
                }
                return false;
            }
        }

        uint8_t vaLe[4];
        std::memcpy(vaLe, &site.va, 4u);
        for (uint8_t i = 0; i < site.textXrefCount; ++i) {
            const uint32_t xrefVa = site.textXrefs[i];
            if (xrefVa < kSmzzExpectedImageBase) return false;
            size_t xrefOff = 0;
            if (!map_rva_to_offset(nt, imageSize, xrefVa - kSmzzExpectedImageBase, 6u, isDiskLayout, xrefOff)) {
                if (outReason) *outReason = std::string(".text xref out of bounds for ") + site.entryId;
                return false;
            }
            // Reject non-string operands (e.g. cmp eax, imm32 or backward table end-ptr `mov reg, imm32; sub reg, ...`).
            const uint8_t op = imageBase[xrefOff];
            const bool isSafeLoad =
                (op == 0x68u || (op == 0xBFu && imageBase[xrefOff + 5u] != 0x2Bu)) &&
                std::memcmp(imageBase + xrefOff + 1u, vaLe, 4u) == 0;
            if (!isSafeLoad) {
                if (outReason) {
                    char buf[192];
                    std::snprintf(
                        buf, sizeof(buf),
                        "%s: .text xref 0x%08X is not a safe string load of 0x%08X",
                        site.entryId, xrefVa, site.va);
                    *outReason = buf;
                }
                return false;
            }
        }
    }
    return true;
}

bool apply_smzz_win2_vwf_patches(
    HMODULE mainExe,
    bool enableVwf,
    std::string* outReason,
    bool patchChaTurDecimal) {
    set_active_vwf_enabled(enableVwf);
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }

    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        if (outReason) *outReason = "Invalid DOS signature";
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) {
        if (outReason) *outReason = "Invalid PE32 header";
        return false;
    }
    const size_t imageSize = nt->OptionalHeader.SizeOfImage;

    // Transactional Phase 1: verify 100% of VWF sites before patching a single byte.
    if (!verify_smzz_win2_vwf_sites(base, imageSize, false, outReason)) {
        return false;
    }

    const uint32_t tableAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(active_vwf_width_table()));
    const uintptr_t measureAddr = reinterpret_cast<uintptr_t>(&measure_cmisbri_title_px);
    g_cfontDrawTextAddr = reinterpret_cast<uintptr_t>(base + 0x016430u);

    // Prepare exact machine-code payloads for all 4 sites.
    uint8_t patch0[9] = {0x03u, 0xFAu, 0x0Fu, 0xB6u, 0x80u, 0, 0, 0, 0};
    std::memcpy(patch0 + 5, &tableAddr, 4u);

    uint8_t patch1[23] = {
        0x0Fu, 0xB6u, 0xC0u,
        0x0Fu, 0xB6u, 0x80u, 0, 0, 0, 0,
        0x8Bu, 0xBEu, 0x7Cu, 0x02u, 0x00u, 0x00u,
        0x8Bu, 0x96u, 0x60u, 0x02u, 0x00u, 0x00u,
        0x90u,
    };
    std::memcpy(patch1 + 6, &tableAddr, 4u);

    const uintptr_t site2Addr = reinterpret_cast<uintptr_t>(base + kSmzzWin2VwfSites[2].rva);
    const int32_t relCall = static_cast<int32_t>(measureAddr - (site2Addr + 12u + 5u));
    uint8_t patch2[23] = {
        0xC7u, 0x44u, 0x24u, 0x28u, 0x05u, 0x00u, 0x00u, 0x00u,
        0x8Du, 0x4Cu, 0x24u, 0x40u,
        0xE8u, 0, 0, 0, 0,
        0x89u, 0xC1u,
        0x90u, 0x90u, 0x90u, 0x90u,
    };
    std::memcpy(patch2 + 13, &relCall, 4u);

    const uintptr_t site3Addr = reinterpret_cast<uintptr_t>(base + kSmzzWin2VwfSites[3].rva);
    const int32_t relTitleCall = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&title_menu_draw_text_hook) - (site3Addr + 5u));
    uint8_t patch3[5] = {0xE8u, 0, 0, 0, 0};
    std::memcpy(patch3 + 1, &relTitleCall, 4u);

    // Site 4: CChaTur::DrawTurnNumber @ 0x004054B8 (16 B):
    //   lea edx, [esp+10h]                      ; 8D 54 24 10
    //   call format_cha_tur_decimal_digits      ; E8 rel32 (ecx=turnNum, edx=&slots[0])
    //   jmp short 0x00405510 (+0x4D)            ; EB 4D
    //   nop x5                                  ; 90 90 90 90 90
    const uintptr_t site4Addr = reinterpret_cast<uintptr_t>(base + kSmzzWin2VwfSites[4].rva);
    const int32_t relChaTurCall = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&format_cha_tur_decimal_digits) - (site4Addr + 4u + 5u));
    uint8_t patch4[16] = {
        0x8Du, 0x54u, 0x24u, 0x10u,
        0xE8u, 0, 0, 0, 0,
        0xEBu, 0x4Du,
        0x90u, 0x90u, 0x90u, 0x90u, 0x90u,
    };
    std::memcpy(patch4 + 5, &relChaTurCall, 4u);

    // Site 5: CChaTur::DrawTurnNumber @ 0x004055B1 (3 B): add esi, 0Eh (14 px digit spacing).
    uint8_t patch5[3] = {0x83u, 0xC6u, 0x0Eu};

    const uint8_t* payloads[6] = {patch0, patch1, patch2, patch3, patch4, patch5};

    // Transactional Phase 2: patch with rollback on failure.
    const size_t patchCount = patchChaTurDecimal ? std::size(kSmzzWin2VwfSites) : 4u;
    size_t applied = 0;
    for (size_t i = 0; i < patchCount; ++i) {
        uint8_t* target = base + kSmzzWin2VwfSites[i].rva;
        DWORD oldProt = 0;
        if (!VirtualProtect(target, kSmzzWin2VwfSites[i].size, PAGE_EXECUTE_READWRITE, &oldProt)) {
            for (size_t r = 0; r < applied; ++r) {
                uint8_t* prev = base + kSmzzWin2VwfSites[r].rva;
                DWORD rbProt = 0;
                if (VirtualProtect(prev, kSmzzWin2VwfSites[r].size, PAGE_EXECUTE_READWRITE, &rbProt)) {
                    std::memcpy(prev, kSmzzWin2VwfSites[r].original, kSmzzWin2VwfSites[r].size);
                    DWORD dummy = 0;
                    VirtualProtect(prev, kSmzzWin2VwfSites[r].size, rbProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), prev, kSmzzWin2VwfSites[r].size);
                }
            }
            if (outReason) *outReason = std::string("VirtualProtect failed on ") + kSmzzWin2VwfSites[i].name;
            return false;
        }
        std::memcpy(target, payloads[i], kSmzzWin2VwfSites[i].size);
        DWORD dummy = 0;
        VirtualProtect(target, kSmzzWin2VwfSites[i].size, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), target, kSmzzWin2VwfSites[i].size);
        ++applied;
    }

    return true;
}

bool set_smzz_chatur_decimal_enabled(HMODULE mainExe, bool enableEn) {
    if (!mainExe) return false;
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage <= kSmzzWin2VwfSites[5].rva + kSmzzWin2VwfSites[5].size) {
        return false;
    }

    const uintptr_t site4Addr = reinterpret_cast<uintptr_t>(base + kSmzzWin2VwfSites[4].rva);
    const int32_t relChaTurCall = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&format_cha_tur_decimal_digits) - (site4Addr + 4u + 5u));
    uint8_t patch4[16] = {
        0x8Du, 0x54u, 0x24u, 0x10u,
        0xE8u, 0, 0, 0, 0,
        0xEBu, 0x4Du,
        0x90u, 0x90u, 0x90u, 0x90u, 0x90u,
    };
    std::memcpy(patch4 + 5, &relChaTurCall, 4u);
    uint8_t patch5[3] = {0x83u, 0xC6u, 0x0Eu};

    if (!g_chaTurSitesStateKnown) {
        const bool isOrig4 = std::memcmp(base + kSmzzWin2VwfSites[4].rva, kSmzzWin2VwfSites[4].original, 16u) == 0;
        const bool isEn4 = std::memcmp(base + kSmzzWin2VwfSites[4].rva, patch4, 16u) == 0;
        const bool isOrig5 = std::memcmp(base + kSmzzWin2VwfSites[5].rva, kSmzzWin2VwfSites[5].original, 3u) == 0;
        const bool isEn5 = std::memcmp(base + kSmzzWin2VwfSites[5].rva, patch5, 3u) == 0;
        if (!((isOrig4 || isEn4) && (isOrig5 || isEn5))) return false;
        g_chaTurSitesStateKnown = true;
        g_chaTurSitesEnabled = isEn4 && isEn5;
    }
    if (g_chaTurSitesEnabled == enableEn) return true;

    const uint8_t* pay4 = enableEn ? patch4 : kSmzzWin2VwfSites[4].original;
    const uint8_t* pay5 = enableEn ? patch5 : kSmzzWin2VwfSites[5].original;
    for (int idx = 0; idx < 2; ++idx) {
        const auto& site = kSmzzWin2VwfSites[4 + idx];
        uint8_t* target = base + site.rva;
        DWORD oldProt = 0;
        if (!VirtualProtect(target, site.size, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
        std::memcpy(target, (idx == 0) ? pay4 : pay5, site.size);
        DWORD dummy = 0;
        VirtualProtect(target, site.size, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), target, site.size);
    }
    g_chaTurSitesEnabled = enableEn;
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
                if (outError) *outError = "Invalid root key in smzz_exe_strings.json";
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
        if (outError) *outError = "Missing 'overrides' array in smzz_exe_strings.json";
        return false;
    }
    return true;
}

bool apply_smzz_win2_exe_strings(
    HMODULE mainExe,
    const std::vector<ExeStringOverride>& overrides,
    std::string* outReason) {
    if (overrides.empty()) return true;
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }

    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        if (outReason) *outReason = "Invalid DOS header";
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) {
        if (outReason) *outReason = "Invalid PE32 header";
        return false;
    }
    const size_t imageSize = nt->OptionalHeader.SizeOfImage;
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
        if (ov.va < kSmzzExpectedImageBase) {
            if (outReason) *outReason = "Override VA below ImageBase: " + ov.entryId;
            return false;
        }
        const uint32_t strRva = ov.va - kSmzzExpectedImageBase;
        if (static_cast<size_t>(strRva) + 1u >= imageSize || base[strRva] == 0u) {
            if (outReason) *outReason = "Original string missing/empty: " + ov.entryId;
            return false;
        }
        const uint32_t expectedVa = static_cast<uint32_t>(actualBase + strRva);

        for (uint32_t slotVa : ov.dataPtrSlots) {
            if (slotVa < kSmzzExpectedImageBase) return false;
            const uint32_t slotRva = slotVa - kSmzzExpectedImageBase;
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
            if (xrefVa < kSmzzExpectedImageBase) return false;
            const uint32_t xrefRva = xrefVa - kSmzzExpectedImageBase;
            if (static_cast<size_t>(xrefRva) + 6u > imageSize) {
                if (outReason) *outReason = ".text xref out of bounds: " + ov.entryId;
                return false;
            }
            const uint8_t op = base[xrefRva];
            const bool isSafeLoad =
                (op == 0x68u || (op == 0xBFu && base[xrefRva + 5u] != 0x2Bu)) &&
                std::memcmp(base + xrefRva + 1u, vaLe, 4u) == 0;
            if (!isSafeLoad) {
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
            writes.push_back({base + xrefRva + 1u, expectedVa, idx, true});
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
        if (overrides[idx].entryId == "exe_win_title" || overrides[idx].va == 0x0046A654u) {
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

bool set_smzz_win2_exe_strings_enabled(bool enableEn) {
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

bool apply_smzz_win2_exe_strings_from_file(
    HMODULE mainExe,
    const std::string& jsonPath,
    std::string* outReason) {
    std::ifstream ifs(jsonPath, std::ios::binary);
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
    return apply_smzz_win2_exe_strings(mainExe, overrides, outReason);
}

const std::wstring& localized_window_title_utf16() {
    return g_localizedWindowTitleW;
}

bool is_non_overlay_filename(const std::string& relPath) {
    const std::string norm = lower_ascii(normalize_slashes(relPath));
    const size_t slash = norm.find_last_of('\\');
    const std::string base = (slash == std::string::npos) ? norm : norm.substr(slash + 1);
    if (base.empty()) return true;

    // Never redirect saves, state, logs, config, or executables into en/ overlay.
    if (base == "gamedata.gcf") return true;
    if (base.rfind("save", 0) == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".sav") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".log") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".ini") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".dll") == 0) return true;
    if (base.size() >= 4 && base.compare(base.size() - 4, 4, ".exe") == 0) return true;
    return false;
}

bool resolve_localized_overlay_path(
    const char* path,
    const std::string& exeDir,
    const std::string& lang,
    bool isWriteOperation,
    std::string& outResolvedPath,
    bool (*fileExistsFn)(const char*)) {
    if (!path || path[0] == '\0' || exeDir.empty() || isWriteOperation) {
        return false;
    }
    const std::string langLower = lower_ascii(lang);
    if (langLower != "en") {
        return false;
    }

    std::string normExeDir = normalize_slashes(exeDir);
    while (!normExeDir.empty() && normExeDir.back() == '\\') {
        normExeDir.pop_back();
    }
    if (normExeDir.empty()) return false;

    std::string normPath = normalize_slashes(path);
    std::string relPath;

    // Case 1: Absolute path inside exeDir -> extract relative tail.
    if (normPath.size() >= 2 && normPath[1] == ':') {
        const std::string prefix = lower_ascii(normExeDir) + "\\";
        const std::string lowerPath = lower_ascii(normPath);
        if (lowerPath.rfind(prefix, 0) != 0) {
            return false;
        }
        relPath = normPath.substr(prefix.size());
    } else if (normPath.rfind("\\\\", 0) == 0 || normPath[0] == '\\') {
        return false;
    } else {
        // Case 2: Relative path (strip leading ".\").
        relPath = normPath;
        while (relPath.rfind(".\\", 0) == 0) {
            relPath.erase(0, 2);
        }
    }

    if (relPath.empty() || relPath.find("..") != std::string::npos) {
        return false;
    }

    // Avoid recursive redirection if already targeting en\.
    const std::string lowerRel = lower_ascii(relPath);
    if (lowerRel == "en" || lowerRel.rfind("en\\", 0) == 0) {
        return false;
    }
    if (is_non_overlay_filename(relPath)) {
        return false;
    }

    std::string candidate = normExeDir + "\\en\\" + relPath;
    auto existsCheck = fileExistsFn ? fileExistsFn : default_file_exists;
    if (!existsCheck(candidate.c_str())) {
        return false;
    }

    outResolvedPath = std::move(candidate);
    return true;
}

} // namespace smzz
