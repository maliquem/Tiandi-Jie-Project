#pragma once

#include "../config.h"
#include "../hd_texture_pack.h"
#include "sf2_sprite.h"
#include "vfs.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace hsj {

struct MpmpSciRecord {
    int index = 0;
    uint8_t activeFlag = 0;
    std::string label;
    std::string backdropJpg;
    std::string maskSf2;
    std::string bgSf2;
    std::string npcSci;
    std::string evePath;
};

struct FieldActor {
    std::string nameUtf8;
    std::string nameBig5Lower;
    std::string sf2Entry;
    int x = 320;
    int y = 240;
    int32_t prevX = 320;
    int32_t prevY = 240;
    bool interpInit = false;
    int dir = 2; // 0..7
    bool visible = true;
    bool isPlayer = false;
    bool isInvisibleMask = false;
    uint8_t triggerKind = 0; // 3 = talkable NPC, 4 = exit/touch trigger
    int triggerGroup = -1;
    // Exact NP*.SCI / MAINNPC.SCI animation descriptor (RPG.exe 0x40A41D..0x40A4CD).
    int16_t drawOffX = -320;
    int16_t drawOffY = -260;
    uint8_t animDirSlots = 0; // +0xDF (8 for s1/1..6.SF2, 4 for 4-dir NPCs, 0 for static)
    uint8_t standBase = 1;    // +0xE2
    uint8_t standLen = 1;     // +0xE3
    uint8_t walkBase = 0;     // +0xE4
    uint8_t walkLen = 0;      // +0xE5
    uint8_t hasShadow = 0;    // +0xEE
    int walkAnimTick = 0;
    uint32_t animStepOffset = 0;
    uint32_t animTickAccum = 0;
    uint32_t lastAnimBase = UINT32_MAX;
    uint32_t lastAnimLen = 0;
    int walkHoldTicks = 0;
    int scriptMoveTicks = 0;
    bool isWalking = false;
    bool moving = false;
    int targetX = 0;
    int targetY = 0;
    std::shared_ptr<Sf2Sprite> sprite;
};

inline void snap_actor_interp(FieldActor& a) {
    a.prevX = a.x;
    a.prevY = a.y;
    a.interpInit = true;
}

// Loads and renders a hsj field map:
//   - MPMP*.SCI + NP*.SCI + NPVFL.PAT + FILENPC.PAT
//   - WIC-decoded .JPG backdrop (1x RGB555/RGB565) + tiled 4x Bucket-B HD quads (<= 2048 px)
//   - MB*.SF2 (animated bg 1x), Y-sorted actors/NPCs (strictly 1x, 0% Bucket C), MK*.SF2 (fg mask 1x)
//   - Real 856x480 widescreen camera with centered borders for maps < 856 px.
class FieldMap {
public:
    bool load_map(
        const Vfs& vfs,
        const std::string& mapStemOrSci,
        SurfacePixelFormat fmt,
        const BucketBManifest* hdManifest = nullptr,
        int leaderCharId = 0);

    void clear();

    bool is_loaded() const { return m_mapW > 0 && m_mapH > 0 && !m_backdrop16.empty(); }
    const std::string& map_stem() const { return m_mapStem; }
    const std::string& eve_entry_name() const { return m_eveEntryName; }
    int map_width() const { return m_mapW; }
    int map_height() const { return m_mapH; }
    int cam_x() const { return m_camX; }
    int cam_y() const { return m_camY; }
    float sub_pixel_cam_x() const { return m_subPixelCamX; }
    float sub_pixel_cam_y() const { return m_subPixelCamY; }

    bool has_hd_backdrop() const { return m_jpgAssetId != UINT32_MAX; }
    uint32_t hd_jpg_asset_id() const { return m_jpgAssetId; }
    const FieldActor& player() const { return m_player; }
    const std::vector<FieldActor>& npcs() const { return m_npcs; }
    const std::vector<MpmpSciRecord>& sci_records() const { return m_sciRecords; }

    void set_player_position(int x, int y, int dir);
    void move_player_delta(int dx, int dy);
    void set_player_click_target(int screenX, int screenY);
    void cancel_click_move() { m_player.moving = false; }
    void begin_tick_25hz();
    void snap_interpolation();
    void step_actors_25hz();
    bool is_walkable(int mapX, int mapY) const;
    bool can_stand_at(int mapX, int mapY, bool checkNpcs = true, int ignoreOverlapX = -1, int ignoreOverlapY = -1) const;
    bool has_walk_mask() const { return !m_walkCollisionMask.empty(); }
    bool has_fg_mask() const { return !m_foregroundMask.empty(); }
    bool is_fg_occluded(int mapX, int mapY) const;
    uint32_t resolve_actor_anim_index(const FieldActor& a) const;
    bool find_nearest_walkable(int startX, int startY, int& outX, int& outY, int maxRadius = 256) const;

    // Camera control (supports deadzone follow, centering for mapW < viewW, and EVE overrides).
    void update_camera(int viewW, int viewH);
    void set_camera_pos(int x, int y, int viewW, int viewH);
    void pan_camera_delta(int dx, int dy, int viewW, int viewH);
    void set_camera_follow_player(bool follow) { m_cameraFollowPlayer = follow; }

    // EVE NPC manipulation helpers.
    FieldActor* find_npc(const std::string& nameOrSf2);
    void ensure_npc(const Vfs& vfs, const std::string& nameOrSf2, int x, int y, int dir, bool visible);
    void set_npc_pos_dir(const std::string& nameOrSf2, int x, int y, int dir);
    void set_npc_visible(const std::string& nameOrSf2, bool visible);
    void remove_npc(const std::string& nameOrSf2);

    // Returns EVE trigger group for nearest interactable NPC/exit in front of player (-1 if none).
    int find_interact_trigger_group(int maxDistPx = 72) const;
    // Returns EVE trigger group for nearest visible kind==4 touch portal overlapping player (-1 if none).
    int find_touch_portal_group(int maxDistPx = 40) const;
    int find_npc_trigger_at_screen(int screenX, int screenY) const;

    // Renders backdrop (1x + 4x Bucket-B tiles), MB*.SF2 (1x), Y-sorted actors (1x), MK*.SF2 (1x).
    void render(
        uint16_t* fb16,
        int viewW,
        int viewH,
        SurfacePixelFormat fmt,
        int fade32,
        bool hdEnabled,
        std::vector<HdQuadDraw>* outHdQuads,
        float alpha = 1.0f,
        uint8_t* outFgBgra8 = nullptr);

    static bool parse_mpmp_sci(const std::vector<uint8_t>& raw, std::vector<MpmpSciRecord>& outRecords);

private:
    std::shared_ptr<Sf2Sprite> load_cached_map_sf2(const Vfs& vfs, const std::string& entryPath);
    std::shared_ptr<const HdPictureData> get_or_load_jpg_tile(int tx, int ty, int tileX1x, int tileY1x, int tileW1x, int tileH1x);
    void apply_foreground_occlusion_mask(uint16_t* fb16, int viewW, int viewH, SurfacePixelFormat fmt, int fade32, int camX, int camY);
    void blit_actor_1x(const FieldActor& a, int relX, int relY, uint16_t* fb16, int viewW, int viewH, SurfacePixelFormat fmt, int fade32) const;
    void resolve_actor_anim_range(const FieldActor& a, uint32_t& outBase, uint32_t& outLen) const;
    void advance_actor_anim_25hz(FieldActor& a);
    bool is_blocked_by_solid_npc(int mapX, int mapY, int ignoreX, int ignoreY) const;
    bool is_near_touch_portal(int mapX, int mapY, int radiusPx) const;

    SurfacePixelFormat m_fmt = SurfacePixelFormat::Rgb565;
    const BucketBManifest* m_hdManifest = nullptr;
    std::string m_gameRoot;
    std::string m_mapStem;
    std::string m_mapDatRel;
    std::string m_eveEntryName;

    std::vector<MpmpSciRecord> m_sciRecords;
    int m_mapW = 0;
    int m_mapH = 0;
    std::vector<uint16_t> m_backdrop16;
    std::vector<uint8_t> m_walkCollisionMask; // m_mapW * m_mapH (1 = blocked, 0 = walkable)
    std::vector<uint8_t> m_foregroundMask;    // m_mapW * m_mapH (1 = foreground backdrop occludes actors)
    uint32_t m_jpgAssetId = UINT32_MAX;
    std::unordered_map<uint64_t, std::shared_ptr<const HdPictureData>> m_jpgTileCache;

    std::unordered_map<std::string, std::shared_ptr<Sf2Sprite>> m_spriteCache;

    FieldActor m_player;
    std::vector<FieldActor> m_npcs;

    int m_camX = 0;
    int m_camY = 0;
    int m_prevCamX = 0;
    int m_prevCamY = 0;
    float m_subPixelCamX = 0.0f;
    float m_subPixelCamY = 0.0f;
    bool m_camInterpInit = false;
    bool m_interpSnapshotted = false;
    bool m_cameraFollowPlayer = true;
    uint32_t m_animCounter = 0;
};

} // namespace hsj
