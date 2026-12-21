#include "widescreen_patch.h"
#include "runtime_util.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

namespace smzz {
namespace {

// All 41 patch sites audited byte-by-byte in work/smzz/game/Sm_win2.exe (ImageBase = 0x00400000).
// RVA = VA - 0x00400000. All sites reside in .text (VA 0x00401000..0x0045A4C5).
static constexpr PatchSite kSmzzWin2Patches[] = {
    // --- 1. Core Canvas / DIB / Blit / Fade (8 sites) ---
    {0x002FBFu, 5, {0x68, 0x40, 0x01, 0x00, 0x00}, {0x68, 0xAC, 0x01, 0x00, 0x00},
     "CApp::Init CCanvas::Init width 320->428"},
    {0x00300Au, 5, {0x68, 0x40, 0x01, 0x00, 0x00}, {0x68, 0xAC, 0x01, 0x00, 0x00},
     "CApp::Init DirectDrawInit width 320->428"},
    {0x0033DEu, 5, {0x68, 0x40, 0x01, 0x00, 0x00}, {0x68, 0xAC, 0x01, 0x00, 0x00},
     "CApp::OnPaint CDib16::Create width 320->428"},
    {0x003425u, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CApp::OnPaint BlitFromCanvas right 349->457"},
    {0x003466u, 8, {0xC7, 0x44, 0x24, 0x18, 0x3F, 0x01, 0x00, 0x00},
     {0xC7, 0x44, 0x24, 0x18, 0xAB, 0x01, 0x00, 0x00},
     "CApp::OnPaint srcRect.right 319->427"},
    {0x00359Eu, 5, {0x68, 0x3F, 0x01, 0x00, 0x00}, {0x68, 0xAB, 0x01, 0x00, 0x00},
     "CApp::OnPresentDD right 319->427"},
    {0x0035B2u, 5, {0x68, 0x40, 0x01, 0x00, 0x00}, {0x68, 0xAC, 0x01, 0x00, 0x00},
     "CApp::OnPresentDD width 320->428"},
    {0x00542Fu, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CCanvas::ApplyFade right 349->457"},

    // --- 2. Camera Edge Clamps & Map Scroll (16 sites) ---
    {0x007AB1u, 3, {0x83, 0xF9, 0x09}, {0x83, 0xF9, 0x0D},
     "CEvtPro cam tile clamp 1 cmp ecx,9->13"},
    {0x007AB6u, 5, {0xB9, 0x08, 0x00, 0x00, 0x00}, {0xB9, 0x0C, 0x00, 0x00, 0x00},
     "CEvtPro cam tile clamp 1 mov ecx,8->12"},
    {0x007BF1u, 3, {0x83, 0xF9, 0x09}, {0x83, 0xF9, 0x0D},
     "CEvtPro cam tile clamp 2 cmp ecx,9->13"},
    {0x007BF6u, 5, {0xB9, 0x08, 0x00, 0x00, 0x00}, {0xB9, 0x0C, 0x00, 0x00, 0x00},
     "CEvtPro cam tile clamp 2 mov ecx,8->12"},
    {0x02AB76u, 3, {0x83, 0xFE, 0x0A}, {0x83, 0xFE, 0x0E},
     "CManMan::CheckTileScreenEdge right 10->14"},
    {0x02AB84u, 3, {0x83, 0xFE, 0x09}, {0x83, 0xFE, 0x0D},
     "CManMan::CheckTileScreenEdge edge 9->13"},
    {0x02B196u, 3, {0x83, 0xFE, 0x0A}, {0x83, 0xFE, 0x0E},
     "CManNav::CheckTileScreenEdge right 10->14"},
    {0x02B1A4u, 3, {0x83, 0xFE, 0x09}, {0x83, 0xFE, 0x0D},
     "CManNav::CheckTileScreenEdge edge 9->13"},
    {0x045236u, 3, {0x83, 0xFE, 0x0A}, {0x83, 0xFE, 0x0E},
     "CSsCon::CheckTileScreenEdge right 10->14"},
    {0x045244u, 3, {0x83, 0xFE, 0x09}, {0x83, 0xFE, 0x0D},
     "CSsCon::CheckTileScreenEdge edge 9->13"},
    {0x037304u, 3, {0x83, 0xFF, 0x04}, {0x83, 0xFF, 0x06},
     "CMtraSys::MoveLeft scroll trigger 4->6"},
    {0x037397u, 3, {0x83, 0xFF, 0x09}, {0x83, 0xFF, 0x0D},
     "CMtraSys::MoveRight right edge 9->13"},
    {0x0373B2u, 3, {0x83, 0xFF, 0x05}, {0x83, 0xFF, 0x07},
     "CMtraSys::MoveRight scroll trigger 5->7"},
    {0x0373E7u, 3, {0x83, 0xEA, 0x0A}, {0x83, 0xEA, 0x0E},
     "CMtraSys::MoveRight mapCols-10->mapCols-14"},
    {0x0227EAu, 7, {0x8D, 0x84, 0x12, 0x6F, 0xFF, 0xFF, 0xFF},
     {0x8D, 0x84, 0x12, 0x39, 0xFF, 0xFF, 0xFF},
     "CMagThe camera center X1 -145->-199"},
    {0x0229EDu, 7, {0x8D, 0x84, 0x12, 0x6F, 0xFF, 0xFF, 0xFF},
     {0x8D, 0x84, 0x12, 0x39, 0xFF, 0xFF, 0xFF},
     "CMagThe camera center X2 -145->-199"},

    // --- 3. Map-Only HUD / Dialogs / Minimap / Screen-Shake / Fades (17 sites) ---
    {0x0076C2u, 5, {0xB9, 0x5E, 0x01, 0x00, 0x00}, {0xB9, 0xCA, 0x01, 0x00, 0x00},
     "CEqPro screen shake right edge 350->458"},
    {0x0076CCu, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CEqPro screen shake right fill 349->457"},
    {0x007720u, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CEqPro screen shake bottom fill 349->457"},
    {0x007735u, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CEqPro screen shake top fill 349->457"},
    {0x00AE6Au, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CEvtPro map fade right 349->457"},
    {0x014F98u, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CFiPro map fade right 349->457"},
    {0x022643u, 5, {0xB8, 0x40, 0x01, 0x00, 0x00}, {0xB8, 0xAC, 0x01, 0x00, 0x00},
     "CMagThe popup center 320->428"},
    {0x027CCFu, 5, {0xB8, 0x40, 0x01, 0x00, 0x00}, {0xB8, 0xAC, 0x01, 0x00, 0x00},
     "CManInt panel center 1 320->428"},
    {0x027D10u, 5, {0x05, 0x3F, 0x01, 0x00, 0x00}, {0x05, 0xAB, 0x01, 0x00, 0x00},
     "CManInt panel center 2 319->427"},
    {0x028247u, 5, {0xB8, 0x40, 0x01, 0x00, 0x00}, {0xB8, 0xAC, 0x01, 0x00, 0x00},
     "CManInt panel center 3 320->428"},
    {0x028288u, 5, {0x05, 0x3F, 0x01, 0x00, 0x00}, {0x05, 0xAB, 0x01, 0x00, 0x00},
     "CManInt panel center 4 319->427"},
    {0x02E9F7u, 7, {0xC7, 0x41, 0x68, 0x6C, 0x00, 0x00, 0x00},
     {0xC7, 0x41, 0x68, 0xA2, 0x00, 0x00, 0x00},
     "CMapView minimap X 108->162"},
    {0x02FF30u, 5, {0xB8, 0x40, 0x01, 0x00, 0x00}, {0xB8, 0xAC, 0x01, 0x00, 0x00},
     "CMisBri briefing center 320->428"},
    {0x031247u, 5, {0xB8, 0x40, 0x01, 0x00, 0x00}, {0xB8, 0xAC, 0x01, 0x00, 0x00},
     "CMlevPro levelup center 320->428"},
    {0x034A6Bu, 5, {0xB8, 0x5E, 0x01, 0x00, 0x00}, {0xB8, 0xCA, 0x01, 0x00, 0x00},
     "CMessageBox right portrait 350->458"},
    {0x035A44u, 5, {0xB8, 0x40, 0x01, 0x00, 0x00}, {0xB8, 0xAC, 0x01, 0x00, 0x00},
     "CMessageBox dialog center 320->428"},
    {0x037C02u, 5, {0x68, 0x5D, 0x01, 0x00, 0x00}, {0x68, 0xC9, 0x01, 0x00, 0x00},
     "CMtraSys map fade right 349->457"},
};

// Verified vtable[1] (__thiscall Draw(const DrawTask*)) slots in Sm_win2.exe .rdata.
static constexpr VtableHookSite kSmzzWin2VtableHooks[] = {
    {0x0005B3D0u, 0x004214D0u, "CLayerManager::Draw vtable[1]"},
    {0x0005B4B0u, 0x00435470u, "CMessageBox::Draw vtable[1]"},
    {0x0005B490u, 0x00431890u, "CMlevPro::Draw vtable[1]"},
    {0x0005B480u, 0x00430120u, "CMisBri::Draw vtable[1]"},
    {0x0005B460u, 0x0042ECD0u, "CMapView::Draw vtable[1]"},
};

// Runtime global RVAs & vtable VAs verified in Sm_win2.exe (ImageBase = 0x00400000).
constexpr uint32_t kRvaProcTable = 0x0018B490u;   // VA 0x0058B490 (128 slots, stride 0x0C)
constexpr uint32_t kRvaAppPtr = 0x0018F38Cu;      // VA 0x0058F38C (CApp* g_pApp)
constexpr uint32_t kRvaBinkHandle = 0x0018F394u;  // VA 0x0058F394 (HBINK)
constexpr uint32_t kRvaBinkBuf = 0x0018F398u;     // VA 0x0058F398 (HBINKBUFFER)
constexpr int kProcTableSlots = 128;
constexpr int32_t kProcSlotUnused = 0x7FFFFFFF;
constexpr int kCanvasGuardBandX = 30;
constexpr int kMinimapXOriginal = 108;
constexpr int kMinimapXWidescreen = 162;

constexpr uint32_t kVtblCBinkPlayer = 0x0045B258u;
constexpr uint32_t kVtblCCampProcessor = 0x0045B278u;
constexpr uint32_t kVtblCFightTheater = 0x0045B2FCu;
constexpr uint32_t kVtblCGoPro = 0x0045B37Cu;
constexpr uint32_t kVtblCLayerManager = 0x0045B3CCu;
constexpr uint32_t kVtblCMapView = 0x0045B45Cu;
constexpr uint32_t kVtblCMisBri = 0x0045B47Cu;
constexpr uint32_t kVtblCMlevPro = 0x0045B48Cu;
constexpr uint32_t kVtblCMessageBox = 0x0045B4ACu;
constexpr uint32_t kVtblCSfMan = 0x0045B50Cu;
constexpr uint32_t kVtblCShoPro = 0x0045B51Cu;
constexpr uint32_t kVtblCStaTit = 0x0045B598u;
constexpr uint32_t kVtblCTitleSystem = 0x0045B5C8u;

using FnProcDraw = void(__fastcall*)(void* self, void* edxUnused, const void* drawTask);

HMODULE g_hookedMainExe = nullptr;
bool g_drawHooksInstalled = false;
std::atomic<bool> g_frameUiDrawSeen{false};
FnProcDraw g_origCLayerManagerDraw = nullptr;
FnProcDraw g_origCMessageBoxDraw = nullptr;
FnProcDraw g_origCMlevProDraw = nullptr;
FnProcDraw g_origCMisBriDraw = nullptr;
FnProcDraw g_origCMapViewDraw = nullptr;

struct ProcSlot {
    int32_t order;
    int32_t flags;
    uint32_t procPtr;
};
static_assert(sizeof(ProcSlot) == 0x0C, "ProcSlot must match 12-byte Sm_win2 table stride");

bool resolve_pe_offset(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    uint32_t rva,
    size_t len,
    size_t* outOffset) {
    if (!imageBase || !outOffset || len == 0) return false;
    if (imageSize < sizeof(IMAGE_DOS_HEADER)) return false;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imageBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    if (dos->e_lfanew < 0 || static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS32) > imageSize) {
        return false;
    }

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(imageBase + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        return false;
    }

    if (!isDiskLayout) {
        const size_t mappedLimit = std::min<size_t>(imageSize, nt->OptionalHeader.SizeOfImage);
        if (static_cast<size_t>(rva) > mappedLimit || len > mappedLimit - static_cast<size_t>(rva)) {
            return false;
        }
        *outOffset = static_cast<size_t>(rva);
        return true;
    }

    const size_t secTableOffset =
        static_cast<size_t>(dos->e_lfanew) + offsetof(IMAGE_NT_HEADERS32, OptionalHeader) +
        nt->FileHeader.SizeOfOptionalHeader;
    const size_t numSec = nt->FileHeader.NumberOfSections;
    if (secTableOffset + numSec * sizeof(IMAGE_SECTION_HEADER) > imageSize) {
        return false;
    }

    const auto* secs = reinterpret_cast<const IMAGE_SECTION_HEADER*>(imageBase + secTableOffset);
    for (size_t i = 0; i < numSec; ++i) {
        const uint32_t vaStart = secs[i].VirtualAddress;
        const uint32_t rawSize = secs[i].SizeOfRawData;
        if (rva >= vaStart && (rva - vaStart) + len <= rawSize) {
            const size_t fileOff = static_cast<size_t>(secs[i].PointerToRawData) + (rva - vaStart);
            if (fileOff <= imageSize && len <= imageSize - fileOff) {
                *outOffset = fileOff;
                return true;
            }
        }
    }
    return false;
}

bool query_module_image_size(HMODULE mod, size_t* outSize) {
    if (!mod || !outSize) return false;
    const auto* base = reinterpret_cast<const uint8_t*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x10000) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        return false;
    }
    *outSize = nt->OptionalHeader.SizeOfImage;
    return true;
}

// Exact visibility check matching CLayerManager::Draw (0x004214E9..0x00421520):
// visible iff hidden[+0x44] != 1 AND (flagIdx[+0x1C] == -1 || g_App->gameState->flags[flagIdx] != 0).
// Must only be called inside an SEH __try block.
bool is_layer_visible_unchecked(const uint8_t* exeBase, const uint8_t* layer) {
    if (!layer) {
        return false;
    }
    const uint16_t hidden = *reinterpret_cast<const uint16_t*>(layer + 0x44);
    if (hidden == 1u) {
        return false;
    }
    const int16_t flagIdx = *reinterpret_cast<const int16_t*>(layer + 0x1C);
    if (flagIdx == -1) {
        return true;
    }
    if (!exeBase || flagIdx < 0) {
        return false;
    }
    const uint32_t appPtr = *reinterpret_cast<const uint32_t*>(exeBase + kRvaAppPtr);
    if (appPtr < 0x00010000u) {
        return false;
    }
    const auto* app = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(appPtr));
    const uint32_t gameStatePtr = *reinterpret_cast<const uint32_t*>(app + 0x288);
    if (gameStatePtr < 0x00010000u) {
        return false;
    }
    const auto* gameState = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(gameStatePtr));
    const uint32_t flagsObjPtr = *reinterpret_cast<const uint32_t*>(gameState + 0x18);
    if (flagsObjPtr < 0x00010000u) {
        return false;
    }
    const auto* flagsObj = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(flagsObjPtr));
    const int32_t flagVal = *reinterpret_cast<const int32_t*>(
        flagsObj + 0x1C + static_cast<ptrdiff_t>(flagIdx) * 4);
    return flagVal != 0;
}

// Finds the active primary visible map layer (kind==0, visible via +0x44 and +0x1C, prefers id==1;
// falls back to first visible kind==0 map layer when id==1 is hidden, e.g. Stage00 cutscenes).
// Must only be called inside an SEH __try block.
uint8_t* find_primary_visible_map_layer_unchecked(
    const uint8_t* exeBase,
    uint8_t* layerMgr,
    int32_t* outLayerIdx) {
    if (!layerMgr || *(layerMgr + 0x10) == 0u) {
        return nullptr;
    }
    const int32_t layerCount = *reinterpret_cast<const int32_t*>(layerMgr + 0x14);
    const uint32_t layersPtr = *reinterpret_cast<const uint32_t*>(layerMgr + 0x18);
    if (layerCount <= 0 || layerCount > 64 || layersPtr < 0x00010000u) {
        return nullptr;
    }

    auto* layers = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(layersPtr));
    uint8_t* fallback = nullptr;
    int32_t fallbackIdx = -1;

    for (int32_t l = 0; l < layerCount; ++l) {
        uint8_t* layer = layers + static_cast<size_t>(l) * 0x250u;
        const uint16_t layerId = *reinterpret_cast<const uint16_t*>(layer + 0x00);
        const uint16_t layerKind = *reinterpret_cast<const uint16_t*>(layer + 0x08);
        const uint32_t mapPtr = *reinterpret_cast<const uint32_t*>(layer + 0x2C);
        if (layerKind != 0u || mapPtr < 0x00010000u || !is_layer_visible_unchecked(exeBase, layer)) {
            continue;
        }
        if (layerId == 1u) {
            if (outLayerIdx) *outLayerIdx = l;
            return layer;
        }
        if (!fallback) {
            fallback = layer;
            fallbackIdx = l;
        }
    }

    if (fallback && outLayerIdx) {
        *outLayerIdx = fallbackIdx;
    }
    return fallback;
}

std::atomic<bool> g_widescreenEnabled{true};

// Pure SEH helper (zero C++ destructors inside protected block) for live memory inspection.
ActiveSceneMode detect_scene_seh(const uint8_t* base, int* outActiveMapPixelW) {
    int foundMapPixelW = 0;
    ActiveSceneMode result = ActiveSceneMode::Fixed43_320;
    const bool ok = run_seh([&] {
        const auto* slots = reinterpret_cast<const ProcSlot*>(base + kRvaProcTable);
        bool hasVisibleMap = false;

        for (int i = 0; i < kProcTableSlots; ++i) {
            if (slots[i].order == kProcSlotUnused || slots[i].procPtr < 0x00010000u) {
                continue;
            }
            auto* proc = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(slots[i].procPtr));
            const uint32_t vtbl = *reinterpret_cast<const uint32_t*>(proc);

            // CBinkPlayer leaves itself registered (and global Bink handles non-null) after a skipped/finished
            // intro FMV, setting state [+0x10] = -1 (0x0040386A). Only treat it as active while state >= 0.
            if (vtbl == kVtblCBinkPlayer) {
                const int32_t binkState = *reinterpret_cast<const int32_t*>(proc + 0x10);
                if (binkState >= 0) {
                    foundMapPixelW = 0;
                    result = ActiveSceneMode::Fixed43_320;
                    return;
                }
                continue;
            }

            if (vtbl == kVtblCTitleSystem ||
                vtbl == kVtblCCampProcessor ||
                vtbl == kVtblCGoPro ||
                vtbl == kVtblCShoPro ||
                vtbl == kVtblCSfMan) {
                foundMapPixelW = 0;
                result = ActiveSceneMode::Fixed43_320;
                return;
            }

            if (vtbl == kVtblCStaTit) {
                const int32_t titleState = *reinterpret_cast<const int32_t*>(proc + 0x0C);
                if (titleState >= 1 && titleState <= 3) {
                    foundMapPixelW = 0;
                    result = ActiveSceneMode::Fixed43_320;
                    return;
                }
            }

            if (vtbl == kVtblCFightTheater) {
                const uint8_t active = *(proc + 0x08);
                if (active == 1u) {
                    foundMapPixelW = 0;
                    result = ActiveSceneMode::Fixed43_320;
                    return;
                }
            }

            if (vtbl == kVtblCLayerManager && *(proc + 0x10) != 0u) {
                hasVisibleMap = true;
                uint8_t* layer = find_primary_visible_map_layer_unchecked(base, proc, nullptr);
                if (layer) {
                    const uint32_t mapPtr = *reinterpret_cast<const uint32_t*>(layer + 0x2C);
                    const auto* mapObj = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(mapPtr));
                    const uint32_t hdrPtr = *reinterpret_cast<const uint32_t*>(mapObj + 0x04);
                    if (hdrPtr >= 0x00010000u) {
                        const auto* hdr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(hdrPtr));
                        const int16_t colsW = *reinterpret_cast<const int16_t*>(hdr + 7);
                        if (colsW > 0 && colsW <= 2048) {
                            foundMapPixelW = static_cast<int>(colsW) * 30;
                        }
                    }
                }
            }
        }

        if (hasVisibleMap && (foundMapPixelW == 0 || foundMapPixelW > kOriginalWidth)) {
            result = ActiveSceneMode::Widescreen428;
        }
    });
    if (!ok) {
        foundMapPixelW = 0;
        result = ActiveSceneMode::Fixed43_320;
    }

    if (outActiveMapPixelW) {
        *outActiveMapPixelW = foundMapPixelW;
    }
    return result;
}

// Must only be called inside an SEH __try block.
void clamp_single_map_layer_unchecked(uint8_t* layerMgr, uint8_t* layer, int32_t layerIdx, int visW) {
    const uint32_t mapPtr = *reinterpret_cast<const uint32_t*>(layer + 0x2C);
    if (mapPtr < 0x00010000u) {
        return;
    }
    auto* mapObj = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(mapPtr));
    const int16_t wrapMode = *reinterpret_cast<const int16_t*>(mapObj + 0x10);
    if (wrapMode != 0) {
        return;
    }
    const uint32_t hdrPtr = *reinterpret_cast<const uint32_t*>(mapObj + 0x04);
    if (hdrPtr < 0x00010000u) {
        return;
    }
    const auto* hdr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(hdrPtr));
    const int16_t colsW = *reinterpret_cast<const int16_t*>(hdr + 7);
    if (colsW <= 0 || colsW > 2048) {
        return;
    }
    const int mapPixelW = static_cast<int>(colsW) * 30;
    auto* layerCamXPtr = reinterpret_cast<int32_t*>(layer + 0x0C);
    auto* mapCamXPtr = reinterpret_cast<int32_t*>(mapObj + 0x14);
    const int clamped = clamp_camera_x(*layerCamXPtr, mapPixelW, visW);
    // Sync both layer->camX (sprites @ 0x4212E1) and map->camX (CMap::DrawFlat @ 0x42DF78).
    *layerCamXPtr = clamped;
    *mapCamXPtr = clamped;

    // Also clamp CLayerManager's active ScrollTo target X (+0x40) so UpdateScroll (0x421FF0)
    // never stalls waiting for an out-of-bounds target coordinate.
    const int32_t scrollLayerIdx = *reinterpret_cast<const int32_t*>(layerMgr + 0x38);
    if (scrollLayerIdx == layerIdx) {
        auto* targetCamXPtr = reinterpret_cast<int32_t*>(layerMgr + 0x40);
        *targetCamXPtr = clamp_camera_x(*targetCamXPtr, mapPixelW, visW);
    }
}

void clamp_layer_manager_camera_seh(
    uint8_t* layerMgr,
    int visW,
    const void* drawTask,
    const uint8_t* exeBase) {
    run_seh([&] {
        if (drawTask) {
            const int32_t layerCount = *reinterpret_cast<const int32_t*>(layerMgr + 0x14);
            const uint32_t layersPtr = *reinterpret_cast<const uint32_t*>(layerMgr + 0x18);
            if (layerCount <= 0 || layerCount > 64 || layersPtr < 0x00010000u) {
                return;
            }
            const int32_t layerIdx =
                *reinterpret_cast<const int32_t*>(reinterpret_cast<const uint8_t*>(drawTask) + 0x04);
            if (layerIdx < 0 || layerIdx >= layerCount) {
                return;
            }
            auto* layers = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(layersPtr));
            uint8_t* layer = layers + static_cast<size_t>(layerIdx) * 0x250u;
            const uint16_t layerKind = *reinterpret_cast<const uint16_t*>(layer + 0x08);
            if (layerKind != 0u || !is_layer_visible_unchecked(exeBase, layer)) {
                return;
            }
            clamp_single_map_layer_unchecked(layerMgr, layer, layerIdx, visW);
            return;
        }

        int32_t activeLayerIdx = -1;
        uint8_t* layer = find_primary_visible_map_layer_unchecked(exeBase, layerMgr, &activeLayerIdx);
        if (!layer) {
            return;
        }
        clamp_single_map_layer_unchecked(layerMgr, layer, activeLayerIdx, visW);
    });
}

void clamp_map_camera_seh(const uint8_t* base, int visW) {
    run_seh([&] {
        const auto* slots = reinterpret_cast<const ProcSlot*>(base + kRvaProcTable);
        for (int i = 0; i < kProcTableSlots; ++i) {
            if (slots[i].order == kProcSlotUnused || slots[i].procPtr < 0x00010000u) {
                continue;
            }
            auto* proc = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(slots[i].procPtr));
            if (*reinterpret_cast<const uint32_t*>(proc) != kVtblCLayerManager) {
                continue;
            }
            if (*(proc + 0x10) == 0u) {
                continue;
            }
            clamp_layer_manager_camera_seh(proc, visW, nullptr, base);
            return;
        }
    });
}

void sync_message_box_layout_seh(uint8_t* msgBox, int visW, int cropX) {
    run_seh([&] {
        const int32_t boxW = *reinterpret_cast<const int32_t*>(msgBox + 0x2D4);
        if (boxW > 0 && boxW <= kWidescreenWidth) {
            *reinterpret_cast<int32_t*>(msgBox + 0x304) = compute_centered_panel_x(boxW, visW) + cropX;
        }
        const int32_t portraitSide = *reinterpret_cast<const int32_t*>(msgBox + 0x324);
        if (portraitSide != 0) {
            const int32_t portraitW = *reinterpret_cast<const int32_t*>(msgBox + 0x30C);
            if (portraitW > 0 && portraitW <= kWidescreenWidth) {
                *reinterpret_cast<int32_t*>(msgBox + 0x340) = compute_right_portrait_x(portraitW, visW) + cropX;
            }
        }
    });
}

void sync_levelup_box_layout_seh(uint8_t* mlevPro, int visW, int cropX) {
    run_seh([&] {
        const int32_t boxW = *reinterpret_cast<const int32_t*>(mlevPro + 0x9C);
        if (boxW > 0 && boxW <= kWidescreenWidth) {
            *reinterpret_cast<int32_t*>(mlevPro + 0x8C) = compute_centered_panel_x(boxW, visW) + cropX;
        }
    });
}

void sync_mission_briefing_layout_seh(uint8_t* misBri, int visW, int cropX) {
    run_seh([&] {
        const int32_t boxW = *reinterpret_cast<const int32_t*>(misBri + 0x44);
        if (boxW > 0 && boxW <= kWidescreenWidth) {
            *reinterpret_cast<int32_t*>(misBri + 0x34) = compute_centered_panel_x(boxW, visW) + cropX;
        }
    });
}

void sync_map_view_layout_seh(uint8_t* mapView, int visW, int cropX) {
    run_seh([&] {
        *reinterpret_cast<int32_t*>(mapView + 0x68) = compute_minimap_x(visW) + cropX;
    });
}

struct ActiveUiLayoutParams {
    int visW;
    int cropX;
};

ActiveUiLayoutParams active_ui_layout_params() {
    if (!g_hookedMainExe) {
        return g_widescreenEnabled.load(std::memory_order_acquire)
                   ? ActiveUiLayoutParams{kWidescreenWidth, 0}
                   : ActiveUiLayoutParams{kOriginalWidth, (kWidescreenWidth - kOriginalWidth) / 2};
    }
    const ActiveSceneMode mode = detect_active_scene_mode(g_hookedMainExe, nullptr);
    if (mode == ActiveSceneMode::Fixed43_320) {
        return {kOriginalWidth, 0};
    }
    if (g_widescreenEnabled.load(std::memory_order_acquire)) {
        return {kWidescreenWidth, 0};
    }
    return {kOriginalWidth, (kWidescreenWidth - kOriginalWidth) / 2};
}

int active_draw_vis_width() {
    if (!g_hookedMainExe) {
        return kWidescreenWidth;
    }
    const ActiveSceneMode mode = detect_active_scene_mode(g_hookedMainExe, nullptr);
    return (mode == ActiveSceneMode::Fixed43_320) ? kOriginalWidth : kWidescreenWidth;
}

void __fastcall Hook_CLayerManager_Draw(void* self, void* edxUnused, const void* drawTask) {
    if (self) {
        clamp_layer_manager_camera(self, active_draw_vis_width(), drawTask, g_hookedMainExe);
    }
    if (g_origCLayerManagerDraw) {
        g_origCLayerManagerDraw(self, edxUnused, drawTask);
    }
}

void __fastcall Hook_CMessageBox_Draw(void* self, void* edxUnused, const void* drawTask) {
    g_frameUiDrawSeen.store(true, std::memory_order_release);
    if (self) {
        const auto p = active_ui_layout_params();
        sync_message_box_layout(self, p.visW, p.cropX);
    }
    if (g_origCMessageBoxDraw) {
        g_origCMessageBoxDraw(self, edxUnused, drawTask);
    }
}

void __fastcall Hook_CMlevPro_Draw(void* self, void* edxUnused, const void* drawTask) {
    g_frameUiDrawSeen.store(true, std::memory_order_release);
    if (self) {
        const auto p = active_ui_layout_params();
        sync_levelup_box_layout(self, p.visW, p.cropX);
    }
    if (g_origCMlevProDraw) {
        g_origCMlevProDraw(self, edxUnused, drawTask);
    }
}

void __fastcall Hook_CMisBri_Draw(void* self, void* edxUnused, const void* drawTask) {
    g_frameUiDrawSeen.store(true, std::memory_order_release);
    if (self) {
        const auto p = active_ui_layout_params();
        sync_mission_briefing_layout(self, p.visW, p.cropX);
    }
    if (g_origCMisBriDraw) {
        g_origCMisBriDraw(self, edxUnused, drawTask);
    }
}

void __fastcall Hook_CMapView_Draw(void* self, void* edxUnused, const void* drawTask) {
    g_frameUiDrawSeen.store(true, std::memory_order_release);
    if (self) {
        const auto p = active_ui_layout_params();
        sync_map_view_layout(self, p.visW, p.cropX);
    }
    if (g_origCMapViewDraw) {
        g_origCMapViewDraw(self, edxUnused, drawTask);
    }
}

struct HookBinding {
    uint32_t slotRva;
    uint32_t expectedVa;
    FnProcDraw hookFn;
    FnProcDraw* origStorage;
};

const HookBinding kDrawHookBindings[] = {
    {kSmzzWin2VtableHooks[0].slotRva, kSmzzWin2VtableHooks[0].expectedTargetVa, Hook_CLayerManager_Draw, &g_origCLayerManagerDraw},
    {kSmzzWin2VtableHooks[1].slotRva, kSmzzWin2VtableHooks[1].expectedTargetVa, Hook_CMessageBox_Draw, &g_origCMessageBoxDraw},
    {kSmzzWin2VtableHooks[2].slotRva, kSmzzWin2VtableHooks[2].expectedTargetVa, Hook_CMlevPro_Draw, &g_origCMlevProDraw},
    {kSmzzWin2VtableHooks[3].slotRva, kSmzzWin2VtableHooks[3].expectedTargetVa, Hook_CMisBri_Draw, &g_origCMisBriDraw},
    {kSmzzWin2VtableHooks[4].slotRva, kSmzzWin2VtableHooks[4].expectedTargetVa, Hook_CMapView_Draw, &g_origCMapViewDraw},
};

} // namespace

const PatchSite* smzz_win2_patch_sites(size_t* outCount) {
    if (outCount) {
        *outCount = sizeof(kSmzzWin2Patches) / sizeof(kSmzzWin2Patches[0]);
    }
    return kSmzzWin2Patches;
}

const VtableHookSite* smzz_win2_vtable_hook_sites(size_t* outCount) {
    if (outCount) {
        *outCount = sizeof(kSmzzWin2VtableHooks) / sizeof(kSmzzWin2VtableHooks[0]);
    }
    return kSmzzWin2VtableHooks;
}

bool verify_smzz_win2_vtable_hooks(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    if (!imageBase || imageSize < sizeof(IMAGE_DOS_HEADER)) {
        if (outReason) *outReason = "invalid or truncated PE image buffer";
        return false;
    }

    size_t count = 0;
    const VtableHookSite* sites = smzz_win2_vtable_hook_sites(&count);
    for (size_t i = 0; i < count; ++i) {
        const VtableHookSite& s = sites[i];
        size_t offset = 0;
        if (!resolve_pe_offset(imageBase, imageSize, isDiskLayout, s.slotRva, sizeof(uint32_t), &offset)) {
            if (outReason) {
                char buf[192];
                std::snprintf(buf, sizeof(buf), "vtable site %zu (%s) RVA 0x%06X out of PE bounds", i, s.name, s.slotRva);
                *outReason = buf;
            }
            return false;
        }
        uint32_t gotTarget = 0;
        std::memcpy(&gotTarget, imageBase + offset, sizeof(uint32_t));
        if (gotTarget != s.expectedTargetVa) {
            if (outReason) {
                char buf[192];
                std::snprintf(buf, sizeof(buf),
                              "vtable site %zu (%s) RVA 0x%06X expected 0x%08X got 0x%08X",
                              i, s.name, s.slotRva, s.expectedTargetVa, gotTarget);
                *outReason = buf;
            }
            return false;
        }
    }

    if (outReason) outReason->clear();
    return true;
}

bool patch_vtable_slot(
    void* slotAddr,
    void* expectedOrig,
    void* newTarget,
    void** outOrig) {
    if (!slotAddr || !newTarget) {
        return false;
    }
    auto* slot = reinterpret_cast<uint32_t*>(slotAddr);
    const uint32_t currentVal = *slot;
    if (expectedOrig && currentVal != static_cast<uint32_t>(reinterpret_cast<uintptr_t>(expectedOrig))) {
        return false;
    }

    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(uint32_t), PAGE_READWRITE, &oldProt)) {
        return false;
    }
    if (outOrig) {
        *outOrig = reinterpret_cast<void*>(static_cast<uintptr_t>(currentVal));
    }
    *slot = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(newTarget));
    DWORD restoreProt = 0;
    VirtualProtect(slot, sizeof(uint32_t), oldProt, &restoreProt);
    return true;
}

bool install_smzz_win2_draw_hooks(HMODULE mainExe, std::string* outReason) {
    if (g_drawHooksInstalled) {
        if (outReason) outReason->clear();
        return true;
    }

    size_t imageSize = 0;
    if (!query_module_image_size(mainExe, &imageSize)) {
        if (outReason) *outReason = "host module is not a valid PE32 x86 image";
        return false;
    }

    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    if (!verify_smzz_win2_vtable_hooks(base, imageSize, false, outReason)) {
        return false;
    }

    g_hookedMainExe = mainExe;
    std::vector<size_t> applied;
    applied.reserve(std::size(kDrawHookBindings));

    for (size_t i = 0; i < std::size(kDrawHookBindings); ++i) {
        const auto& b = kDrawHookBindings[i];
        void* origPtr = nullptr;
        if (!patch_vtable_slot(
                base + b.slotRva,
                reinterpret_cast<void*>(static_cast<uintptr_t>(b.expectedVa)),
                reinterpret_cast<void*>(b.hookFn),
                &origPtr)) {
            for (size_t idx : applied) {
                const auto& prev = kDrawHookBindings[idx];
                patch_vtable_slot(
                    base + prev.slotRva,
                    reinterpret_cast<void*>(prev.hookFn),
                    reinterpret_cast<void*>(*prev.origStorage),
                    nullptr);
                *prev.origStorage = nullptr;
            }
            g_hookedMainExe = nullptr;
            if (outReason) {
                char buf[192];
                std::snprintf(buf, sizeof(buf), "vtable hook %zu (RVA 0x%06X) failed", i, b.slotRva);
                *outReason = buf;
            }
            return false;
        }
        *b.origStorage = reinterpret_cast<FnProcDraw>(origPtr);
        applied.push_back(i);
    }

    g_drawHooksInstalled = true;
    if (outReason) outReason->clear();
    return true;
}

void uninstall_smzz_win2_draw_hooks(HMODULE mainExe) {
    if (!g_drawHooksInstalled || !mainExe) {
        return;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    for (const auto& b : kDrawHookBindings) {
        if (*b.origStorage) {
            patch_vtable_slot(
                base + b.slotRva,
                reinterpret_cast<void*>(b.hookFn),
                reinterpret_cast<void*>(*b.origStorage),
                nullptr);
            *b.origStorage = nullptr;
        }
    }
    g_drawHooksInstalled = false;
    g_hookedMainExe = nullptr;
}

bool verify_smzz_win2_patches(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    if (!imageBase || imageSize < sizeof(IMAGE_DOS_HEADER)) {
        if (outReason) *outReason = "invalid or truncated PE image buffer";
        return false;
    }

    size_t count = 0;
    const PatchSite* sites = smzz_win2_patch_sites(&count);
    for (size_t i = 0; i < count; ++i) {
        const PatchSite& s = sites[i];
        size_t offset = 0;
        if (!resolve_pe_offset(imageBase, imageSize, isDiskLayout, s.rva, s.size, &offset)) {
            if (outReason) {
                char buf[192];
                std::snprintf(buf, sizeof(buf), "site %zu (%s) RVA 0x%06X out of PE bounds", i, s.name, s.rva);
                *outReason = buf;
            }
            return false;
        }
        if (std::memcmp(imageBase + offset, s.original, s.size) != 0) {
            if (outReason) {
                char buf[192];
                std::snprintf(buf, sizeof(buf), "site %zu (%s) RVA 0x%06X byte mismatch", i, s.name, s.rva);
                *outReason = buf;
            }
            return false;
        }
    }

    if (outReason) outReason->clear();
    return true;
}

bool apply_smzz_win2_widescreen_patches(HMODULE mainExe, std::string* outReason) {
    size_t imageSize = 0;
    if (!query_module_image_size(mainExe, &imageSize)) {
        if (outReason) *outReason = "host module is not a valid PE32 x86 image";
        return false;
    }

    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    if (!verify_smzz_win2_patches(base, imageSize, false, outReason)) {
        return false;
    }

    size_t count = 0;
    const PatchSite* sites = smzz_win2_patch_sites(&count);

    // Apply all sites transactionally: if VirtualProtect fails mid-way, roll back written sites.
    std::vector<size_t> applied;
    applied.reserve(count);

    for (size_t i = 0; i < count; ++i) {
        const PatchSite& s = sites[i];
        uint8_t* dst = base + s.rva;
        DWORD oldProt = 0;
        if (!VirtualProtect(dst, s.size, PAGE_EXECUTE_READWRITE, &oldProt)) {
            for (size_t idx : applied) {
                const PatchSite& prev = sites[idx];
                DWORD undoProt = 0;
                if (VirtualProtect(base + prev.rva, prev.size, PAGE_EXECUTE_READWRITE, &undoProt)) {
                    std::memcpy(base + prev.rva, prev.original, prev.size);
                    VirtualProtect(base + prev.rva, prev.size, undoProt, &undoProt);
                }
            }
            FlushInstructionCache(GetCurrentProcess(), base, imageSize);
            if (outReason) {
                char buf[192];
                std::snprintf(buf, sizeof(buf), "VirtualProtect failed at site %zu (RVA 0x%06X)", i, s.rva);
                *outReason = buf;
            }
            return false;
        }
        std::memcpy(dst, s.patched, s.size);
        DWORD restoreProt = 0;
        VirtualProtect(dst, s.size, oldProt, &restoreProt);
        applied.push_back(i);
    }

    FlushInstructionCache(GetCurrentProcess(), base, imageSize);
    if (outReason) outReason->clear();
    return true;
}

int clamp_camera_x(int desiredCamX, int mapPixelW, int visW) {
    if (mapPixelW <= 0 || visW <= 0) {
        return 0;
    }
    if (mapPixelW <= visW) {
        // Center narrow maps cleanly inside the viewport (negative camX draws black margins via CMap::DrawFlat).
        return -((visW - mapPixelW) / 2);
    }
    const int maxCamX = mapPixelW - visW;
    return std::clamp(desiredCamX, 0, maxCamX);
}

int compute_centered_panel_x(int panelWidth, int visW) {
    return ((visW - panelWidth) / 2) + kCanvasGuardBandX;
}

int compute_right_portrait_x(int portraitWidth, int visW) {
    return (visW + kCanvasGuardBandX) - portraitWidth;
}

int compute_minimap_x(int visW) {
    return (visW <= kOriginalWidth) ? kMinimapXOriginal : kMinimapXWidescreen;
}

ActiveSceneMode detect_active_scene_mode(HMODULE mainExe, int* outActiveMapPixelW) {
    if (!mainExe) {
        if (outActiveMapPixelW) *outActiveMapPixelW = 0;
        return ActiveSceneMode::Fixed43_320;
    }
    return detect_scene_seh(reinterpret_cast<const uint8_t*>(mainExe), outActiveMapPixelW);
}

FrameMotionMeta query_active_motion_meta(HMODULE mainExe) {
    FrameMotionMeta meta{};
    const bool uiDrawn = g_frameUiDrawSeen.exchange(false, std::memory_order_acq_rel);
    if (!mainExe) {
        meta.uiOverlayActive = uiDrawn;
        return meta;
    }

    const auto* base = reinterpret_cast<const uint8_t*>(mainExe);
    const bool ok = run_seh([&] {
        const auto* slots = reinterpret_cast<const ProcSlot*>(base + kRvaProcTable);
        for (int i = 0; i < kProcTableSlots; ++i) {
            if (slots[i].order == kProcSlotUnused || slots[i].procPtr < 0x00010000u) {
                continue;
            }
            auto* proc = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(slots[i].procPtr));
            const uint32_t vtbl = *reinterpret_cast<const uint32_t*>(proc);

            if (vtbl == kVtblCBinkPlayer) {
                const int32_t binkState = *reinterpret_cast<const int32_t*>(proc + 0x10);
                if (binkState >= 0) {
                    meta.isFmv = true;
                }
                continue;
            }

            if (vtbl == kVtblCTitleSystem ||
                vtbl == kVtblCCampProcessor ||
                vtbl == kVtblCGoPro ||
                vtbl == kVtblCShoPro ||
                vtbl == kVtblCSfMan ||
                vtbl == kVtblCMessageBox ||
                vtbl == kVtblCMlevPro ||
                vtbl == kVtblCMisBri ||
                vtbl == kVtblCMapView) {
                meta.uiOverlayActive = true;
                continue;
            }

            if (vtbl == kVtblCStaTit) {
                const int32_t titleState = *reinterpret_cast<const int32_t*>(proc + 0x0C);
                if (titleState >= 1 && titleState <= 3) {
                    meta.uiOverlayActive = true;
                }
                continue;
            }

            if (vtbl == kVtblCFightTheater) {
                if (*(proc + 0x08) == 1u) {
                    meta.uiOverlayActive = true;
                }
                continue;
            }

            if (vtbl == kVtblCLayerManager && *(proc + 0x10) != 0u) {
                uint8_t* layer = find_primary_visible_map_layer_unchecked(base, proc, nullptr);
                if (layer) {
                    meta.camX = *reinterpret_cast<const int32_t*>(layer + 0x0C);
                    meta.camY = *reinterpret_cast<const int32_t*>(layer + 0x10);
                    meta.hasCamera = true;
                }
            }
        }
    });

    if (!ok) {
        meta = FrameMotionMeta{};
    }
    if (uiDrawn) {
        meta.uiOverlayActive = true;
    }
    if (meta.isFmv) {
        meta.uiOverlayActive = true;
        meta.hasCamera = false;
        meta.camX = 0;
        meta.camY = 0;
    }
    return meta;
}

void clamp_layer_manager_camera(void* layerMgr, int visW, const void* drawTask, HMODULE mainExe) {
    if (!layerMgr || visW <= 0) return;
    clamp_layer_manager_camera_seh(
        reinterpret_cast<uint8_t*>(layerMgr),
        visW,
        drawTask,
        reinterpret_cast<const uint8_t*>(mainExe));
}

void clamp_active_narrow_map_camera(HMODULE mainExe, int visW) {
    if (!mainExe || visW <= 0) return;
    clamp_map_camera_seh(reinterpret_cast<const uint8_t*>(mainExe), visW);
}

void set_widescreen_enabled(bool enabled) {
    g_widescreenEnabled.store(enabled, std::memory_order_release);
}

bool is_widescreen_enabled() {
    return g_widescreenEnabled.load(std::memory_order_acquire);
}

void sync_message_box_layout(void* msgBox, int visW, int cropX) {
    if (!msgBox || visW <= 0) return;
    sync_message_box_layout_seh(reinterpret_cast<uint8_t*>(msgBox), visW, cropX);
}

void sync_levelup_box_layout(void* mlevPro, int visW, int cropX) {
    if (!mlevPro || visW <= 0) return;
    sync_levelup_box_layout_seh(reinterpret_cast<uint8_t*>(mlevPro), visW, cropX);
}

void sync_mission_briefing_layout(void* misBri, int visW, int cropX) {
    if (!misBri || visW <= 0) return;
    sync_mission_briefing_layout_seh(reinterpret_cast<uint8_t*>(misBri), visW, cropX);
}

void sync_map_view_layout(void* mapView, int visW, int cropX) {
    if (!mapView || visW <= 0) return;
    sync_map_view_layout_seh(reinterpret_cast<uint8_t*>(mapView), visW, cropX);
}

} // namespace smzz
