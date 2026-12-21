#pragma once

#include "pixel_math.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace smzz {

constexpr int kOriginalWidth = 320;
constexpr int kOriginalHeight = 200;
constexpr int kWidescreenWidth = 428;
constexpr int kWidescreenHeight = 200;
constexpr uint32_t kSmzzExpectedImageBase = 0x00400000u;

enum class ActiveSceneMode : uint8_t {
    Fixed43_320 = 0,
    Widescreen428 = 1,
};

struct PatchSite {
    uint32_t rva;
    uint8_t size;
    uint8_t original[8];
    uint8_t patched[8];
    const char* name;
};

struct VtableHookSite {
    uint32_t slotRva;
    uint32_t expectedTargetVa;
    const char* name;
};

// Returns the complete verified Fase 2B patch table for Sm_win2.exe (1999).
const PatchSite* smzz_win2_patch_sites(size_t* outCount);

// Returns the verified Fase 2B pre-draw vtable hook sites in Sm_win2.exe (.rdata).
const VtableHookSite* smzz_win2_vtable_hook_sites(size_t* outCount);

// Verifies that 100% of patch sites match the exact expected original opcodes in Sm_win2.exe.
// Supports both raw on-disk PE files (isDiskLayout=true) and mapped HMODULE images (isDiskLayout=false).
bool verify_smzz_win2_patches(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Verifies that all pre-draw vtable hook slots in .rdata match their expected Sm_win2.exe target VAs.
bool verify_smzz_win2_vtable_hooks(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    std::string* outReason = nullptr);

// Transactionally verifies every patch site before modifying any byte under VirtualProtect + FlushInstructionCache.
// Returns false with zero partial writes if the host binary does not match Sm_win2.exe byte-for-byte.
bool apply_smzz_win2_widescreen_patches(
    HMODULE mainExe,
    std::string* outReason = nullptr);

// Atomically verifies and replaces a single 32-bit vtable slot under VirtualProtect.
bool patch_vtable_slot(
    void* slotAddr,
    void* expectedOrig,
    void* newTarget,
    void** outOrig = nullptr);

// Transactionally installs pre-draw vtable[1] (__thiscall Draw) hooks on CLayerManager,
// CMessageBox, CMlevPro, CMisBri, and CMapView so camera clamping and 320-vs-428 UI layout
// execute synchronously BEFORE each frame renders.
bool install_smzz_win2_draw_hooks(
    HMODULE mainExe,
    std::string* outReason = nullptr);

// Restores all installed pre-draw vtable[1] hooks (used for transactional rollback if .text patching fails).
void uninstall_smzz_win2_draw_hooks(HMODULE mainExe);

// Safe signed camera X clamp for both wide maps (>= visW) and narrow indoor maps (< visW).
// Wide maps clamp to [0, mapPixelW - visW]. Narrow maps center cleanly at -((visW - mapPixelW) / 2).
int clamp_camera_x(int desiredCamX, int mapPixelW, int visW);

// Exact UI coordinate math matching Sm_win2.exe (CMessageBox, CMlevPro, CMisBri, CMapView).
int compute_centered_panel_x(int panelWidth, int visW);
int compute_right_portrait_x(int portraitWidth, int visW);
int compute_minimap_x(int visW);

// Inspects Sm_win2.exe's global processor table (0x0058B490) and Bink handles (0x0058F394/0x0058F398)
// under SEH protection to determine whether the active frame is a 16:9 map scene or a fixed 4:3 scene.
ActiveSceneMode detect_active_scene_mode(HMODULE mainExe, int* outActiveMapPixelW = nullptr);

// Inspects Sm_win2.exe's ProcTable + per-frame UI draw hook flags under SEH to extract
// live camera scroll coordinates, modal UI overlay state, and active Bink FMV state.
FrameMotionMeta query_active_motion_meta(HMODULE mainExe);

// Clamps a specific layer (when drawTask != nullptr, using drawTask->layerIdx at +0x04)
// or the active primary visible non-wrapping CMap layer (when drawTask == nullptr),
// checking both hidden (+0x44) and conditional flag (+0x1C) visibility against mainExe.
void clamp_layer_manager_camera(
    void* layerMgr,
    int visW,
    const void* drawTask = nullptr,
    HMODULE mainExe = nullptr);

// Defensive fallback: locates CLayerManager in ProcTable and calls clamp_layer_manager_camera.
void clamp_active_narrow_map_camera(HMODULE mainExe, int visW);

// Dynamic toggle synced with OverlayMenu / config (keeps active 428-capable hooks & switches cleanly between 428 and centered 320 crop).
void set_widescreen_enabled(bool enabled);
bool is_widescreen_enabled();

// Dynamic pre-draw layout sync so dialogs, right portraits, level-up boxes, briefings, and minimaps
// never clip at x >= 320 when rendered over Fixed43_320 scenes (e.g. CFightTheater or Map06-1.MPL)
// or when centered inside the 320x200 crop slice (cropX=54) while runtime widescreen is toggled OFF.
void sync_message_box_layout(void* msgBox, int visW, int cropX = 0);
void sync_levelup_box_layout(void* mlevPro, int visW, int cropX = 0);
void sync_mission_briefing_layout(void* misBri, int visW, int cropX = 0);
void sync_map_view_layout(void* mapView, int visW, int cropX = 0);

} // namespace smzz
