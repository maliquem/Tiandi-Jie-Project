#pragma once

#include "pixel_math.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace ychjl {

constexpr int kOriginalWidth = 640;
constexpr int kOriginalHeight = 480;
constexpr int kMarginX = 64;
constexpr int kMarginY = 48;
constexpr int kWidescreenWidth = 856;        // 856/480 = 1.7833 (~16:9), multiple of 8 px (16 B pitch align)
constexpr int kWidescreenHeight = 480;
constexpr int kWidescreenBufWidth = kWidescreenWidth + 2 * kMarginX; // 984 (0x3D8)
constexpr int kWidescreenX2 = kMarginX + kWidescreenWidth;           // 920 (0x398)

enum class ActiveSceneMode : uint8_t {
    Fixed43_640 = 0,     // Bink FMV, Title screen, Menus, Combat, or narrow maps <= 640 px -> exact 4:3 pillarbox
    Widescreen_856 = 1,  // Field exploration on wide maps >= 856 px -> full 16:9 (856x480)
    NarrowMap = 2,       // Field exploration on mid-width maps (641..855 px) -> cropped to map width, PAR 1:1
};

struct WidescreenPatchSite {
    uint32_t rva;
    uint8_t size;
    uint8_t original[48];
    uint8_t patched[48];
    const char* name;
};

struct SceneGeometry {
    ActiveSceneMode mode = ActiveSceneMode::Fixed43_640;
    int cropW = kOriginalWidth;
    int cropH = kOriginalHeight;
    int mapWidth = 0;
};

// Returns the verified Fase 2B widescreen patch table for RPG.exe (CRC32 0x96F835A0).
const WidescreenPatchSite* ychjl_widescreen_patch_sites(size_t* outCount);

// Verifies 100% of patch sites match expected original opcodes in RPG.exe.
// Supports both raw on-disk PE files (isDiskLayout=true) and mapped HMODULE images (isDiskLayout=false).
bool verify_ychjl_widescreen_patches(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Transactionally verifies every patch site before writing any byte under VirtualProtect + FlushInstructionCache.
bool apply_ychjl_widescreen_patches(
    HMODULE mainExe,
    std::string* outReason = nullptr);

// Pure helper: clamps desired camera X for both wide maps (>= visW) and narrow maps (< visW).
// Wide maps clamp to [mapMinX, mapMaxX - visW]. Narrow maps always clamp cleanly to mapMinX.
int clamp_ychjl_camera_x(int desiredCamX, int mapMinX, int mapMaxX, int visW);

// Pure helper: computes active scene mode and cropped logical width (never stretches, never exceeds surfaceW).
SceneGeometry compute_scene_geometry(
    bool widescreenEnabled,
    int surfaceW,
    int surfaceH,
    bool binkActive,
    bool menuOrFightActive,
    bool mapActive,
    int mapWidthPx);

// Inspects RPG.exe globals (0x0046F390 CBinkPlayer, 0x008B01F0 CMenu, 0x0089F804 CMap,
// 0x00978524..0x0097852C mapMinX/mapMaxX) under SEH protection to determine the active frame geometry.
SceneGeometry detect_active_scene_geometry(
    HMODULE mainExe,
    bool widescreenEnabled,
    int surfaceW,
    int surfaceH,
    bool binkHookActive);

// Extracts live RPG.exe camera coordinates (0x00978514 / 0x00978518), modal UI/menu state,
// and active Bink FMV state under SEH protection for 25 Hz -> 60 Hz+ motion-compensated presentation.
FrameMotionMeta query_ychjl_motion_meta(HMODULE mainExe, bool binkHookActive);

} // namespace ychjl
