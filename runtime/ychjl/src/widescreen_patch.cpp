#include "widescreen_patch.h"

#include "runtime_util.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ychjl {
namespace {

// Verified RPG.exe (CRC32 0x96F835A0, ImageBase 0x00400000) global RVAs:
constexpr uint32_t kRvaBinkPlayerPtr = 0x0006F390u; // VA 0x0046F390 -> CBinkPlayer* (+0x0A = isPlaying)
constexpr uint32_t kRvaMenuMgrPtr = 0x004B01F0u;    // VA 0x008B01F0 -> CMenu* (non-null in menus/battle)
constexpr uint32_t kRvaUiOverlayFlag = 0x0049F81Eu; // VA 0x0089F81E -> uint8 modal UI/menu/FMV overlay flag
constexpr uint32_t kRvaActiveMapPtr = 0x0049F804u;  // VA 0x0089F804 -> CMap* (+0x219 = m_suspended)
constexpr uint32_t kCMapSuspendedOffset = 0x219u;   // Checked at 0x0040B053 in CMap::Render; set at 0x0040B0A1
constexpr uint32_t kRvaCamX = 0x00578514u;          // VA 0x00978514 -> int32 camX
constexpr uint32_t kRvaCamY = 0x00578518u;          // VA 0x00978518 -> int32 camY
constexpr uint32_t kRvaMapMinX = 0x00578524u;       // VA 0x00978524 -> int32 mapMinX
constexpr uint32_t kRvaMapMaxX = 0x0057852Cu;       // VA 0x0097852C -> int32 mapMaxX

// Every site below was verified by disassembly of RPG.exe (0x96F835A0):
//   - kWidescreenWidth    = 856 = 0x00000358 (LE: 58 03 00 00)
//   - kWidescreenBufWidth = 984 = 0x000003D8 (LE: D8 03 00 00)  [856 + 2*64]
//   - kWidescreenX2       = 920 = 0x00000398 (LE: 98 03 00 00)  [64 + 856]
//   - Camera horizontal deadzone centered at 856/2 = 428 +/- 64 -> [364 (0x16C) .. 492 (0x1EC)]
static const WidescreenPatchSite kPatchSites[] = {
    // 1. DDDes.Sci mode->width override (0x0040155D..0x00401568, 11 B):
    //    Orig: mov edx,[edi]; mov ecx,[eax+0x28]; mov edx,[edx+9]; mov [ecx+4],edx
    //    New : mov ecx,[eax+0x28]; mov dword ptr [ecx+4], 856 (0x358); nop
    {
        0x0000155Du, 11,
        {0x8B, 0x17, 0x8B, 0x48, 0x28, 0x8B, 0x52, 0x09, 0x89, 0x51, 0x04},
        {0x8B, 0x48, 0x28, 0xC7, 0x41, 0x04, 0x58, 0x03, 0x00, 0x00, 0x90},
        "DDDes_screenW_856",
    },

    // 2. Menu/battle/screenshot snapshot source stride (bufW 0x300 -> 0x3D8);
    //    destination copy width remains 640x480 so fixed 640x480 snapshot buffers never overflow.
    {
        0x00003843u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "menu_snap1_src_bufW_984",
    },
    {
        0x0000D49Bu, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "menu_snap2_src_bufW_984",
    },
    {
        0x0004AA4Fu, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "screenshot_src_bufW_984",
    },

    // 3. Parallax layer destination stride (bufW 0x300 -> 0x3D8); src wrap stays 640 for 640px cloud textures.
    {
        0x000068E3u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "parallax1_dst_bufW_984",
    },
    {
        0x00006922u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "parallax2_dst_bufW_984",
    },
    {
        0x00006983u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "parallax3_dst_bufW_984",
    },
    {
        0x000069C5u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "parallax4_dst_bufW_984",
    },

    // 4. Full-screen fade, tint, and white-flash passes over [g_ddwPro+0x68] (x2 0x2C0->0x398, bufW 0x300->0x3D8).
    {
        0x00006E02u, 5,
        {0x68, 0xC0, 0x02, 0x00, 0x00},
        {0x68, 0x98, 0x03, 0x00, 0x00},
        "fade565_x2_920",
    },
    {
        0x00006E11u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "fade565_bufW_984",
    },
    {
        0x00006E40u, 5,
        {0x68, 0xC0, 0x02, 0x00, 0x00},
        {0x68, 0x98, 0x03, 0x00, 0x00},
        "fade555_x2_920",
    },
    {
        0x00006E4Fu, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "fade555_bufW_984",
    },
    {
        0x00006E68u, 5,
        {0x68, 0xC0, 0x02, 0x00, 0x00},
        {0x68, 0x98, 0x03, 0x00, 0x00},
        "flash_cls_x2_920",
    },
    {
        0x00006E82u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "flash565_bufW_984",
    },
    {
        0x00006E9Au, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "flash555_bufW_984",
    },
    {
        0x00007038u, 5,
        {0x68, 0xC0, 0x02, 0x00, 0x00},
        {0x68, 0x98, 0x03, 0x00, 0x00},
        "white565_x2_920",
    },
    {
        0x00007047u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "white565_bufW_984",
    },
    {
        0x00007062u, 5,
        {0x68, 0xC0, 0x02, 0x00, 0x00},
        {0x68, 0x98, 0x03, 0x00, 0x00},
        "white555_x2_920",
    },
    {
        0x00007071u, 5,
        {0x68, 0x00, 0x03, 0x00, 0x00},
        {0x68, 0xD8, 0x03, 0x00, 0x00},
        "white555_bufW_984",
    },

    // 5. Field NPC horizontal visibility culling (add ecx, 0x280 -> 0x358).
    {
        0x0000A802u, 6,
        {0x81, 0xC1, 0x80, 0x02, 0x00, 0x00},
        {0x81, 0xC1, 0x58, 0x03, 0x00, 0x00},
        "npc_cull_width_856",
    },

    // 6. Camera follow deadzone centered for 856px viewport (428 +/- 64 -> 0x16C .. 0x1EC).
    {
        0x0004B381u, 6,
        {0x8D, 0x90, 0x00, 0x01, 0x00, 0x00},
        {0x8D, 0x90, 0x6C, 0x01, 0x00, 0x00},
        "cam_deadzone_left_cmp_364",
    },
    {
        0x0004B38Du, 6,
        {0x8D, 0x81, 0x00, 0xFF, 0xFF, 0xFF},
        {0x8D, 0x81, 0x94, 0xFE, 0xFF, 0xFF},
        "cam_deadzone_left_sub_364",
    },
    {
        0x0004B3B2u, 6,
        {0x8D, 0x90, 0x80, 0x01, 0x00, 0x00},
        {0x8D, 0x90, 0xEC, 0x01, 0x00, 0x00},
        "cam_deadzone_right_cmp_492",
    },
    {
        0x0004B3BEu, 6,
        {0x8D, 0x81, 0x80, 0xFE, 0xFF, 0xFF},
        {0x8D, 0x81, 0x14, 0xFE, 0xFF, 0xFF},
        "cam_deadzone_right_sub_492",
    },

    // 7. Narrow-map-safe camera X clamp (0x0044B415..0x0044B442, 45 B):
    //    Clamps cam_x <= mapMaxX - view_w FIRST, then clamps cam_x >= mapMinX SECOND so narrow maps
    //    (mapMaxX - mapMinX < 856) always stay at mapMinX and never underflow into negative coords.
    {
        0x0004B415u, 45,
        {
            0x8B, 0x15, 0x24, 0x85, 0x97, 0x00, 0x3B, 0xC2, 0x7F, 0x07, 0x8B, 0xC2, 0xA3, 0x14, 0x85,
            0x97, 0x00, 0x8B, 0x15, 0x1C, 0x85, 0x97, 0x00, 0x5F, 0x8D, 0x34, 0x02, 0xA1, 0x2C, 0x85,
            0x97, 0x00, 0x3B, 0xF0, 0x5E, 0x5B, 0x7C, 0x07, 0x2B, 0xC2, 0xA3, 0x14, 0x85, 0x97, 0x00,
        },
        {
            0x8B, 0x15, 0x1C, 0x85, 0x97, 0x00, // mov edx, [0x97851c] (view_w)
            0x8B, 0x35, 0x2C, 0x85, 0x97, 0x00, // mov esi, [0x97852c] (mapMaxX)
            0x2B, 0xF2,                         // sub esi, edx        (mapMaxX - view_w)
            0x3B, 0xC6,                         // cmp eax, esi
            0x7E, 0x02,                         // jle +2
            0x8B, 0xC6,                         // mov eax, esi
            0x8B, 0x15, 0x24, 0x85, 0x97, 0x00, // mov edx, [0x978524] (mapMinX)
            0x3B, 0xC2,                         // cmp eax, edx
            0x7D, 0x02,                         // jge +2
            0x8B, 0xC2,                         // mov eax, edx
            0xA3, 0x14, 0x85, 0x97, 0x00,       // mov [0x978514], eax
            0x5F, 0x5E, 0x5B,                   // pop edi; pop esi; pop ebx
            0x90, 0x90, 0x90, 0x90, 0x90,
        },
        "cam_clamp_narrow_safe",
    },
};

bool read_u32_seh(const uint8_t* base, uint32_t rva, uint32_t& outVal) {
    return run_seh([&] {
        outVal = *reinterpret_cast<const uint32_t*>(base + rva);
    });
}

bool read_u8_ptr_seh(uintptr_t addr, uint8_t& outVal) {
    if (addr < 0x10000u) return false;
    return run_seh([&] {
        outVal = *reinterpret_cast<const uint8_t*>(addr);
    });
}

} // namespace

const WidescreenPatchSite* ychjl_widescreen_patch_sites(size_t* outCount) {
    if (outCount) *outCount = std::size(kPatchSites);
    return kPatchSites;
}

bool verify_ychjl_widescreen_patches(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason) {
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(imageBase, imageSize, nt, outReason)) {
        return false;
    }

    for (const auto& site : kPatchSites) {
        size_t off = 0;
        if (!map_rva_to_offset(nt, imageSize, site.rva, site.size, isDiskLayout, off)) {
            if (outReason) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "Patch site '%s' (RVA 0x%06X) out of bounds", site.name, site.rva);
                *outReason = buf;
            }
            return false;
        }
        const uint8_t* p = imageBase + off;
        const bool isOrig = (std::memcmp(p, site.original, site.size) == 0);
        const bool isPatched = (std::memcmp(p, site.patched, site.size) == 0);
        if (!isOrig && !isPatched) {
            if (outReason) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "Opcode mismatch at '%s' (RVA 0x%06X)", site.name, site.rva);
                *outReason = buf;
            }
            return false;
        }
    }
    return true;
}

bool apply_ychjl_widescreen_patches(HMODULE mainExe, std::string* outReason) {
    if (!mainExe) {
        if (outReason) *outReason = "Null HMODULE";
        return false;
    }
    auto* base = reinterpret_cast<uint8_t*>(mainExe);
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(base, 0x1000u, nt, outReason)) {
        return false;
    }
    if (reinterpret_cast<uintptr_t>(mainExe) != 0x00400000u ||
        nt->OptionalHeader.ImageBase != 0x00400000u) {
        if (outReason) *outReason = "Unexpected RPG.exe ImageBase (expected 0x00400000)";
        return false;
    }
    const size_t imgSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    if (!verify_ychjl_widescreen_patches(base, imgSize, false, outReason)) {
        return false;
    }

    struct Applied {
        uint8_t* addr;
        uint8_t size;
        const uint8_t* orig;
    };
    std::vector<Applied> applied;
    applied.reserve(std::size(kPatchSites));

    for (const auto& site : kPatchSites) {
        uint8_t* dst = base + site.rva;
        DWORD oldProt = 0;
        if (!VirtualProtect(dst, site.size, PAGE_EXECUTE_READWRITE, &oldProt)) {
            for (const auto& a : applied) {
                DWORD rp = 0;
                if (VirtualProtect(a.addr, a.size, PAGE_EXECUTE_READWRITE, &rp)) {
                    std::memcpy(a.addr, a.orig, a.size);
                    VirtualProtect(a.addr, a.size, rp, &rp);
                }
            }
            FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
            if (outReason) *outReason = std::string("VirtualProtect failed at ") + site.name;
            return false;
        }
        std::memcpy(dst, site.patched, site.size);
        VirtualProtect(dst, site.size, oldProt, &oldProt);
        applied.push_back(Applied{dst, site.size, site.original});
    }

    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    return true;
}

int clamp_ychjl_camera_x(int desiredCamX, int mapMinX, int mapMaxX, int visW) {
    int x = desiredCamX;
    const int maxCam = mapMaxX - visW;
    if (x > maxCam) x = maxCam;
    if (x < mapMinX) x = mapMinX;
    return x;
}

SceneGeometry compute_scene_geometry(
    bool widescreenEnabled,
    int surfaceW,
    int surfaceH,
    bool binkActive,
    bool menuOrFightActive,
    bool mapActive,
    int mapWidthPx) {
    SceneGeometry g{};
    g.cropH = (surfaceH > 0) ? surfaceH : kOriginalHeight;
    g.mapWidth = mapWidthPx;

    const int safeSurfW = (surfaceW > 0) ? surfaceW : kOriginalWidth;
    if (!widescreenEnabled || safeSurfW <= kOriginalWidth || binkActive || menuOrFightActive || !mapActive) {
        g.mode = ActiveSceneMode::Fixed43_640;
        g.cropW = std::min(kOriginalWidth, safeSurfW);
        return g;
    }

    if (mapWidthPx >= safeSurfW) {
        g.mode = ActiveSceneMode::Widescreen_856;
        g.cropW = safeSurfW;
        return g;
    }

    if (mapWidthPx > kOriginalWidth) {
        g.mode = ActiveSceneMode::NarrowMap;
        const int clamped = std::min(mapWidthPx, safeSurfW);
        g.cropW = clamped & ~1; // keep even pixel width
        return g;
    }

    g.mode = ActiveSceneMode::Fixed43_640;
    g.cropW = std::min(kOriginalWidth, safeSurfW);
    return g;
}

SceneGeometry detect_active_scene_geometry(
    HMODULE mainExe,
    bool widescreenEnabled,
    int surfaceW,
    int surfaceH,
    bool binkHookActive) {
    if (!mainExe || !widescreenEnabled || surfaceW <= kOriginalWidth) {
        return compute_scene_geometry(false, surfaceW, surfaceH, binkHookActive, false, false, 0);
    }

    const auto* base = reinterpret_cast<const uint8_t*>(mainExe);
    bool binkActive = binkHookActive;
    uint32_t binkPlayerAddr = 0;
    if (!binkActive && read_u32_seh(base, kRvaBinkPlayerPtr, binkPlayerAddr) && binkPlayerAddr >= 0x10000u) {
        uint8_t isPlaying = 0;
        if (read_u8_ptr_seh(static_cast<uintptr_t>(binkPlayerAddr) + 0x0Au, isPlaying) && isPlaying != 0) {
            binkActive = true;
        }
    }

    uint32_t menuPtr = 0;
    uint8_t uiOverlay = 0;
    const bool hasUiOverlay = read_u8_ptr_seh(reinterpret_cast<uintptr_t>(base + kRvaUiOverlayFlag), uiOverlay) && (uiOverlay != 0);
    const bool menuOrFightActive = (read_u32_seh(base, kRvaMenuMgrPtr, menuPtr) && (menuPtr != 0)) || hasUiOverlay;

    uint32_t mapPtr = 0;
    bool mapActive = read_u32_seh(base, kRvaActiveMapPtr, mapPtr) && (mapPtr >= 0x10000u);
    if (mapActive) {
        uint8_t mapSuspended = 0;
        if (read_u8_ptr_seh(static_cast<uintptr_t>(mapPtr) + kCMapSuspendedOffset, mapSuspended) && mapSuspended != 0) {
            mapActive = false;
        }
    }

    int mapWidth = 0;
    if (mapActive) {
        uint32_t minX = 0, maxX = 0;
        if (read_u32_seh(base, kRvaMapMinX, minX) && read_u32_seh(base, kRvaMapMaxX, maxX)) {
            const int64_t mapSpan = static_cast<int64_t>(static_cast<int32_t>(maxX)) -
                                    static_cast<int64_t>(static_cast<int32_t>(minX));
            if (mapSpan > 0 && mapSpan <= 16384) {
                mapWidth = static_cast<int>(mapSpan);
            }
        }
    }

    return compute_scene_geometry(
        widescreenEnabled, surfaceW, surfaceH, binkActive, menuOrFightActive, mapActive, mapWidth);
}

FrameMotionMeta query_ychjl_motion_meta(HMODULE mainExe, bool binkHookActive) {
    FrameMotionMeta meta{};
    if (!mainExe) {
        meta.isFmv = binkHookActive;
        return meta;
    }

    const auto* base = reinterpret_cast<const uint8_t*>(mainExe);
    bool binkActive = binkHookActive;
    uint32_t binkPlayerAddr = 0;
    if (!binkActive && read_u32_seh(base, kRvaBinkPlayerPtr, binkPlayerAddr) && binkPlayerAddr >= 0x10000u) {
        uint8_t isPlaying = 0;
        if (read_u8_ptr_seh(static_cast<uintptr_t>(binkPlayerAddr) + 0x0Au, isPlaying) && isPlaying != 0) {
            binkActive = true;
        }
    }
    meta.isFmv = binkActive;

    uint32_t menuPtr = 0;
    uint8_t uiOverlay = 0;
    const bool hasUiOverlay =
        read_u8_ptr_seh(reinterpret_cast<uintptr_t>(base + kRvaUiOverlayFlag), uiOverlay) && (uiOverlay != 0);
    const bool menuActive = (read_u32_seh(base, kRvaMenuMgrPtr, menuPtr) && (menuPtr != 0)) || hasUiOverlay;
    uint32_t mapPtr = 0;
    bool mapActive = read_u32_seh(base, kRvaActiveMapPtr, mapPtr) && (mapPtr >= 0x10000u);
    if (mapActive) {
        uint8_t mapSuspended = 0;
        if (read_u8_ptr_seh(static_cast<uintptr_t>(mapPtr) + kCMapSuspendedOffset, mapSuspended) && mapSuspended != 0) {
            mapActive = false;
        }
    }
    meta.uiOverlayActive = menuActive || !mapActive || binkActive;

    if (mapActive && !binkActive && !menuActive) {
        uint32_t rawX = 0;
        uint32_t rawY = 0;
        if (read_u32_seh(base, kRvaCamX, rawX) && read_u32_seh(base, kRvaCamY, rawY)) {
            meta.camX = static_cast<int32_t>(rawX);
            meta.camY = static_cast<int32_t>(rawY);
            meta.hasCamera = true;
        }
    }
    return meta;
}

} // namespace ychjl
