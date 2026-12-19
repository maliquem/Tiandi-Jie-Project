#include "field_map.h"

#include "../pixel_math.h"
#include "../runtime_util.h"
#include "campaign_state.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hsj {
namespace {

constexpr size_t kMpmpSciRecordSize = 1139u;
constexpr size_t kNpSciRecordSize = 551u;
constexpr int kSf2PivotX = 320;
constexpr int kSf2PivotY = 260;

std::string read_cstr_raw_span(const uint8_t* ptr, size_t maxBytes) {
    size_t len = 0;
    while (len < maxBytes && ptr[len] != 0u) ++len;
    return std::string(reinterpret_cast<const char*>(ptr), len);
}

std::string base_name_only(const std::string& p) {
    const size_t slash = p.find_last_of("\\/");
    return (slash == std::string::npos) ? p : p.substr(slash + 1u);
}

std::string upper_ascii_str(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

bool is_mask_only_sf2(Sf2Sprite& sp, SurfacePixelFormat fmt) {
    const uint32_t cnt = std::min<uint32_t>(sp.frame_count(), 2u);
    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);
    const uint16_t greenKey = is565 ? 0x07E0u : 0x03E0u;
    for (uint32_t fi = 0; fi < cnt; ++fi) {
        const Sf2DecodedFrame* fr = sp.get_frame(fi);
        if (!fr || fr->rgb16.empty()) continue;
        size_t opaqueCnt = 0, maskCnt = 0;
        for (size_t i = 0; i < fr->opaque.size(); ++i) {
            if (!fr->opaque[i]) continue;
            ++opaqueCnt;
            const uint16_t px = fr->rgb16[i];
            if (px == 0x001Fu || px == greenKey) ++maskCnt;
        }
        if (opaqueCnt > 0u) {
            return (maskCnt * 100u >= opaqueCnt * 95u);
        }
    }
    return false;
}

} // namespace

bool FieldMap::parse_mpmp_sci(const std::vector<uint8_t>& raw, std::vector<MpmpSciRecord>& outRecords) {
    outRecords.clear();
    if (raw.empty() || (raw.size() % kMpmpSciRecordSize) != 0u) return false;
    const size_t count = raw.size() / kMpmpSciRecordSize;
    outRecords.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* rec = raw.data() + i * kMpmpSciRecordSize;
        MpmpSciRecord r{};
        r.index = static_cast<int>(i);
        r.activeFlag = rec[0];
        r.label = read_cstr_cp950_span(rec + 1u, 0x60u);
        r.backdropJpg = read_cstr_raw_span(rec + 0x74u, 0x60u);
        r.maskSf2 = read_cstr_raw_span(rec + 0xD9u, 0x60u);
        r.bgSf2 = read_cstr_raw_span(rec + 0x13Du, 0x60u);
        r.npcSci = read_cstr_raw_span(rec + 0x205u, 0x60u);
        r.evePath = read_cstr_raw_span(rec + 0x2CDu, 0x60u);
        outRecords.push_back(std::move(r));
    }
    return true;
}

void FieldMap::clear() {
    m_sciRecords.clear();
    m_mapW = 0;
    m_mapH = 0;
    m_backdrop16.clear();
    m_jpgAssetId = UINT32_MAX;
    m_jpgTileCache.clear();
    m_bgSf2.reset();
    m_maskSf2.reset();
    m_spriteCache.clear();
    m_player = FieldActor{};
    m_npcs.clear();
    m_camX = 0;
    m_camY = 0;
    m_cameraFollowPlayer = true;
    m_animCounter = 0;
}

std::shared_ptr<Sf2Sprite> FieldMap::load_cached_map_sf2(const Vfs& vfs, const std::string& entryPath) {
    if (entryPath.empty()) return nullptr;
    const std::string baseLow = lower_ascii(base_name_only(entryPath));
    auto it = m_spriteCache.find(baseLow);
    if (it != m_spriteCache.end()) return it->second;

    std::vector<uint8_t> raw;
    if (!vfs.read_archive_entry(m_mapDatRel, base_name_only(entryPath), raw)) {
        return nullptr;
    }
    auto sp = std::make_shared<Sf2Sprite>();
    // Map/*.SF2 sprites and masks are strictly Bucket C (hdManifest == nullptr => 0% upscale).
    if (!sp->load_from_bytes(raw, "Multimedia/" + m_mapDatRel, base_name_only(entryPath), m_fmt, nullptr, "")) {
        return nullptr;
    }
    m_spriteCache.emplace(baseLow, sp);
    return sp;
}

bool FieldMap::load_map(
    const Vfs& vfs,
    const std::string& mapStemOrSci,
    SurfacePixelFormat fmt,
    const BucketBManifest* hdManifest,
    int leaderCharId) {
    clear();
    m_fmt = fmt;
    m_hdManifest = hdManifest;
    m_gameRoot = vfs.game_root();
    m_mapStem = normalize_map_stem(mapStemOrSci);
    if (m_mapStem.empty()) return false;

    const std::string upperStem = upper_ascii_str(m_mapStem);
    m_mapDatRel = "Map/" + upperStem + ".DAT";

    std::vector<uint8_t> sciBytes;
    const std::string mpmpName = "MPMP" + upperStem.substr(std::min<size_t>(2u, upperStem.size())) + ".SCI";
    if (!vfs.read_archive_entry(m_mapDatRel, mpmpName, sciBytes) &&
        !vfs.read_archive_entry(m_mapDatRel, "MP" + upperStem + ".SCI", sciBytes)) {
        return false;
    }
    if (!parse_mpmp_sci(sciBytes, m_sciRecords) || m_sciRecords.empty()) {
        return false;
    }

    const MpmpSciRecord* chosen = nullptr;
    for (const auto& rec : m_sciRecords) {
        if (rec.activeFlag != 0u && lower_ascii(rec.backdropJpg).find(".jpg") != std::string::npos) {
            chosen = &rec;
            break;
        }
    }
    if (!chosen) {
        for (const auto& rec : m_sciRecords) {
            if (lower_ascii(rec.backdropJpg).find(".jpg") != std::string::npos) {
                chosen = &rec;
                break;
            }
        }
    }
    if (!chosen) chosen = &m_sciRecords[0];

    std::string jpgEntry = base_name_only(chosen->backdropJpg);
    if (jpgEntry.empty()) jpgEntry = upperStem + ".JPG";

    std::vector<uint8_t> jpgBytes;
    if (!vfs.read_archive_entry(m_mapDatRel, jpgEntry, jpgBytes)) {
        return false;
    }
    if (!decode_jpg_memory_1x_wic(jpgBytes.data(), jpgBytes.size(), m_fmt, m_mapW, m_mapH, m_backdrop16)) {
        return false;
    }

    if (m_hdManifest) {
        uint32_t assetId = 0;
        if (resolve_jpg_backdrop_asset(
                *m_hdManifest, chosen->backdropJpg.empty() ? jpgEntry : chosen->backdropJpg,
                m_mapStem, m_backdrop16.data(), m_mapW, m_mapH, m_fmt, assetId)) {
            m_jpgAssetId = assetId;
        }
    }

    if (!chosen->bgSf2.empty()) {
        m_bgSf2 = load_cached_map_sf2(vfs, chosen->bgSf2);
    }
    if (!chosen->maskSf2.empty()) {
        m_maskSf2 = load_cached_map_sf2(vfs, chosen->maskSf2);
    }

    m_eveEntryName = base_name_only(chosen->evePath);
    if (m_eveEntryName.empty()) m_eveEntryName = upperStem + ".EVE";

    // Optional NPVFL.PAT initial visibility flags
    std::vector<uint32_t> npvfl;
    std::vector<uint8_t> patBytes;
    if (vfs.read_archive_entry(m_mapDatRel, "NPVFL.PAT", patBytes) && (patBytes.size() % 4u) == 0u) {
        npvfl.resize(patBytes.size() / 4u);
        if (!npvfl.empty()) {
            std::memcpy(npvfl.data(), patBytes.data(), patBytes.size());
        }
    }

    // Load NP*.SCI actors
    std::vector<uint8_t> npSciBytes;
    const std::string npEntry = chosen->npcSci.empty() ? std::string("NP0.SCI") : base_name_only(chosen->npcSci);
    if (vfs.read_archive_entry(m_mapDatRel, npEntry, npSciBytes) && (npSciBytes.size() % kNpSciRecordSize) == 0u) {
        const size_t nCount = npSciBytes.size() / kNpSciRecordSize;
        for (size_t i = 0; i < nCount; ++i) {
            const uint8_t* rec = npSciBytes.data() + i * kNpSciRecordSize;
            FieldActor a{};
            a.nameUtf8 = read_cstr_cp950_span(rec + 0x00u, 0x40u);
            a.nameBig5Lower = lower_ascii(read_cstr_raw_span(rec + 0x00u, 0x40u));
            std::memcpy(&a.x, rec + 0x64u, 4u);
            std::memcpy(&a.y, rec + 0x68u, 4u);
            const uint8_t initVis = rec[0x70u];
            a.triggerKind = rec[0x73u];
            a.dir = static_cast<int>(rec[0x74u]) & 7;
            a.sf2Entry = base_name_only(read_cstr_raw_span(rec + 0x7Bu, 0x60u));
            a.visible = (initVis != 0u) && (i >= npvfl.size() || npvfl[i] != 0u);
            a.isPlayer = false;
            // NP*.SCI trigger group ID is 1-based: touch portals (kind==4) use +0xEA, talk NPCs (kind==3) use +0xEB.
            if (a.triggerKind == 4u) {
                const uint8_t rawGroup = (rec[0xEAu] != 0u) ? rec[0xEAu] : rec[0xEBu];
                a.triggerGroup = (rawGroup > 0u) ? (static_cast<int>(rawGroup) - 1) : -1;
            } else if (a.triggerKind == 3u) {
                const uint8_t rawGroup = (rec[0xEBu] != 0u) ? rec[0xEBu] : rec[0xEAu];
                a.triggerGroup = (rawGroup > 0u) ? (static_cast<int>(rawGroup) - 1) : -1;
            }
            if (!a.sf2Entry.empty()) {
                a.sprite = load_cached_map_sf2(vfs, a.sf2Entry);
            }
            if (a.triggerKind == 4u || (a.sprite && is_mask_only_sf2(*a.sprite, m_fmt))) {
                a.isInvisibleMask = true;
            }
            m_npcs.push_back(std::move(a));
        }
    }

    // Load leader sprite from Sys.DAT::MAINNPC.SCI (strictly 1x Bucket C)
    m_player.isPlayer = true;
    m_player.visible = true;
    m_player.x = std::clamp(m_mapW / 2, 48, std::max(48, m_mapW - 48));
    m_player.y = std::clamp(m_mapH / 2, 64, std::max(64, m_mapH - 32));
    m_player.dir = 2;

    std::vector<uint8_t> mainNpcBytes;
    if (vfs.read_archive_entry("Sys/Sys.DAT", "MAINNPC.SCI", mainNpcBytes) &&
        mainNpcBytes.size() >= kNpSciRecordSize) {
        const size_t cnt = mainNpcBytes.size() / kNpSciRecordSize;
        size_t pick = (cnt > 1u) ? 1u : 0u; // slot 1 = young Yin Qianyang (s1.SF2)
        if (leaderCharId > 0 && static_cast<size_t>(leaderCharId + 1) < cnt) {
            pick = static_cast<size_t>(leaderCharId + 1);
        }
        const std::string sf2Rel = base_name_only(read_cstr_raw_span(mainNpcBytes.data() + pick * kNpSciRecordSize + 0x7Bu, 0x60u));
        std::vector<uint8_t> pSf2Bytes;
        if (!sf2Rel.empty() && vfs.read_archive_entry("Sys/Sys.DAT", sf2Rel, pSf2Bytes)) {
            auto sp = std::make_shared<Sf2Sprite>();
            // Leader field sprite is strictly 1x (0% Bucket C upscale).
            if (sp->load_from_bytes(pSf2Bytes, "Multimedia/Sys/Sys.DAT", sf2Rel, m_fmt, nullptr, "")) {
                m_player.sprite = std::move(sp);
                m_player.sf2Entry = sf2Rel;
            }
        }
    }

    return true;
}

bool FieldMap::is_walkable(int mapX, int mapY) const {
    if (mapX < 24 || mapX >= std::max(24, m_mapW - 24) ||
        mapY < 48 || mapY >= std::max(48, m_mapH - 16)) {
        return false;
    }
    if (!m_bgSf2 || m_bgSf2->frame_count() == 0u) return true;
    int ox = 0, oy = 0;
    uint32_t fi = 0u;
    if (const Sf2AnimRecord* ar = m_bgSf2->get_anim(0u); ar && !ar->subframes.empty()) {
        fi = ar->subframes[0].frameIdx;
        ox = ar->subframes[0].dx;
        oy = ar->subframes[0].dy;
    }
    const Sf2DecodedFrame* fr = const_cast<Sf2Sprite*>(m_bgSf2.get())->get_frame(fi);
    if (!fr) return true;
    const int lx = mapX - ox;
    const int ly = mapY - oy;
    if (lx < 0 || lx >= fr->pixelW || ly < 0 || ly >= fr->pixelH) return true;
    // MB*.SF2 opaque pixels (0x001F blue) mark non-walkable collision walls/obstacles.
    return fr->opaque[static_cast<size_t>(ly) * static_cast<size_t>(fr->gridW) + static_cast<size_t>(lx)] == 0u;
}

void FieldMap::set_player_position(int x, int y, int dir) {
    if (m_mapW <= 0 || m_mapH <= 0) return;
    if (x >= 0 && x < m_mapW) m_player.x = std::clamp(x, 24, std::max(24, m_mapW - 24));
    if (y >= 0 && y < m_mapH) m_player.y = std::clamp(y, 48, std::max(48, m_mapH - 16));
    if (dir >= 0) m_player.dir = dir & 7;
    m_player.moving = false;
}

void FieldMap::move_player_delta(int dx, int dy) {
    if (m_mapW <= 0 || m_mapH <= 0 || (dx == 0 && dy == 0)) return;
    m_player.moving = false;
    const int nx = std::clamp(m_player.x + dx, 24, std::max(24, m_mapW - 24));
    const int ny = std::clamp(m_player.y + dy, 48, std::max(48, m_mapH - 16));
    if (is_walkable(nx, ny)) {
        m_player.x = nx;
        m_player.y = ny;
    } else {
        if (dx != 0 && is_walkable(nx, m_player.y)) m_player.x = nx;
        if (dy != 0 && is_walkable(m_player.x, ny)) m_player.y = ny;
    }
    if (dx > 0 && dy == 0) m_player.dir = 2;
    else if (dx < 0 && dy == 0) m_player.dir = 6;
    else if (dx == 0 && dy > 0) m_player.dir = 0;
    else if (dx == 0 && dy < 0) m_player.dir = 4;
    else if (dx > 0 && dy > 0) m_player.dir = 1;
    else if (dx < 0 && dy > 0) m_player.dir = 7;
    else if (dx > 0 && dy < 0) m_player.dir = 3;
    else if (dx < 0 && dy < 0) m_player.dir = 5;
    ++m_player.walkAnimTick;
}

void FieldMap::set_player_click_target(int screenX, int screenY) {
    if (m_mapW <= 0 || m_mapH <= 0) return;
    m_player.targetX = std::clamp(m_camX + screenX, 24, std::max(24, m_mapW - 24));
    m_player.targetY = std::clamp(m_camY + screenY, 48, std::max(48, m_mapH - 16));
    m_player.moving = true;
}

void FieldMap::step_actors_25hz() {
    ++m_animCounter;
    if (m_player.moving) {
        const int prevX = m_player.x;
        const int prevY = m_player.y;
        const int dx = m_player.targetX - m_player.x;
        const int dy = m_player.targetY - m_player.y;
        constexpr int kSpeed = 6;
        if (std::abs(dx) <= kSpeed && std::abs(dy) <= kSpeed) {
            if (dx != 0 || dy != 0) {
                move_player_delta(dx, dy);
            }
            m_player.moving = false;
        } else {
            const int sx = std::clamp(dx, -kSpeed, kSpeed);
            const int sy = std::clamp(dy, -kSpeed, kSpeed);
            move_player_delta(sx, sy);
            m_player.moving = (m_player.x != prevX || m_player.y != prevY);
        }
    }
}

void FieldMap::update_camera(int viewW, int viewH) {
    if (m_mapW <= 0 || m_mapH <= 0 || viewW <= 0 || viewH <= 0) return;

    if (m_mapW < viewW) {
        // Map narrower than viewport: center horizontally with clean black borders (`offset = (viewW - mapW)/2`).
        m_camX = -((viewW - m_mapW) / 2);
    } else if (m_cameraFollowPlayer) {
        // Widescreen 856x480 deadzone [364..492] (centered 128 px band around 428)
        const int dzLeft = (viewW == kWidescreenWidth) ? 364 : (viewW / 2 - 64);
        const int dzRight = (viewW == kWidescreenWidth) ? 492 : (viewW / 2 + 64);
        const int screenX = m_player.x - m_camX;
        if (screenX < dzLeft) m_camX = m_player.x - dzLeft;
        else if (screenX > dzRight) m_camX = m_player.x - dzRight;
        m_camX = std::clamp(m_camX, 0, m_mapW - viewW);
    } else {
        m_camX = std::clamp(m_camX, 0, m_mapW - viewW);
    }

    if (m_mapH < viewH) {
        m_camY = -((viewH - m_mapH) / 2);
    } else if (m_cameraFollowPlayer) {
        const int dzTop = viewH / 2 - 56;
        const int dzBot = viewH / 2 + 56;
        const int screenY = m_player.y - m_camY;
        if (screenY < dzTop) m_camY = m_player.y - dzTop;
        else if (screenY > dzBot) m_camY = m_player.y - dzBot;
        m_camY = std::clamp(m_camY, 0, m_mapH - viewH);
    } else {
        m_camY = std::clamp(m_camY, 0, m_mapH - viewH);
    }
}

void FieldMap::set_camera_pos(int x, int y, int viewW, int viewH) {
    m_cameraFollowPlayer = false;
    if (m_mapW < viewW) m_camX = -((viewW - m_mapW) / 2);
    else m_camX = std::clamp(x, 0, m_mapW - viewW);

    if (m_mapH < viewH) m_camY = -((viewH - m_mapH) / 2);
    else m_camY = std::clamp(y, 0, m_mapH - viewH);
}

void FieldMap::pan_camera_delta(int dx, int dy, int viewW, int viewH) {
    set_camera_pos(m_camX + dx, m_camY + dy, viewW, viewH);
}

FieldActor* FieldMap::find_npc(const std::string& nameOrSf2) {
    if (nameOrSf2.empty()) return nullptr;
    const std::string qLow = lower_ascii(base_name_only(nameOrSf2));
    for (auto& a : m_npcs) {
        if (a.nameBig5Lower == qLow || lower_ascii(a.nameUtf8) == qLow || lower_ascii(a.sf2Entry) == qLow) {
            return &a;
        }
    }
    return nullptr;
}

void FieldMap::ensure_npc(const Vfs& vfs, const std::string& nameOrSf2, int x, int y, int dir, bool visible) {
    if (FieldActor* existing = find_npc(nameOrSf2)) {
        if (x >= 0) existing->x = x;
        if (y >= 0) existing->y = y;
        if (dir >= 0) existing->dir = dir & 7;
        existing->visible = visible;
        return;
    }
    FieldActor a{};
    a.nameBig5Lower = lower_ascii(nameOrSf2);
    a.nameUtf8 = wide_to_utf8(big5_to_utf16(nameOrSf2.c_str()));
    a.x = (x >= 0) ? x : m_player.x;
    a.y = (y >= 0) ? y : m_player.y;
    a.dir = (dir >= 0) ? (dir & 7) : 2;
    a.visible = visible;
    const std::string base = base_name_only(nameOrSf2);
    if (lower_ascii(base).find(".sf2") != std::string::npos) {
        a.sf2Entry = base;
        a.sprite = load_cached_map_sf2(vfs, base);
        if (a.sprite && is_mask_only_sf2(*a.sprite, m_fmt)) {
            a.isInvisibleMask = true;
        }
    }
    m_npcs.push_back(std::move(a));
}

void FieldMap::set_npc_pos_dir(const std::string& nameOrSf2, int x, int y, int dir) {
    if (FieldActor* a = find_npc(nameOrSf2)) {
        if (x >= 0) a->x = x;
        if (y >= 0) a->y = y;
        if (dir >= 0) a->dir = dir & 7;
    }
}

void FieldMap::set_npc_visible(const std::string& nameOrSf2, bool visible) {
    if (FieldActor* a = find_npc(nameOrSf2)) {
        a->visible = visible;
    }
}

void FieldMap::remove_npc(const std::string& nameOrSf2) {
    if (FieldActor* a = find_npc(nameOrSf2)) {
        a->visible = false;
    }
}

int FieldMap::find_interact_trigger_group(int maxDistPx) const {
    int bestDist2 = maxDistPx * maxDistPx;
    int bestGroup = -1;
    for (const auto& a : m_npcs) {
        if (!a.visible || a.triggerGroup < 0) continue;
        const int dx = a.x - m_player.x;
        const int dy = a.y - m_player.y;
        const int d2 = dx * dx + dy * dy;
        if (d2 <= bestDist2) {
            bestDist2 = d2;
            bestGroup = a.triggerGroup;
        }
    }
    return bestGroup;
}

int FieldMap::find_touch_portal_group(int maxDistPx) const {
    int bestDist2 = maxDistPx * maxDistPx;
    int bestGroup = -1;
    for (const auto& a : m_npcs) {
        if (!a.visible || a.triggerKind != 4u || a.triggerGroup < 0) continue;
        const int dx = a.x - m_player.x;
        const int dy = a.y - m_player.y;
        const int d2 = dx * dx + dy * dy;
        if (d2 <= bestDist2) {
            bestDist2 = d2;
            bestGroup = a.triggerGroup;
        }
    }
    return bestGroup;
}

int FieldMap::find_npc_trigger_at_screen(int screenX, int screenY) const {
    const int mapX = m_camX + screenX;
    const int mapY = m_camY + screenY;
    int bestDist2 = 48 * 48;
    int bestGroup = -1;
    for (const auto& a : m_npcs) {
        if (!a.visible || a.triggerGroup < 0) continue;
        const int dx = mapX - a.x;
        const int dy = mapY - (a.y - 32);
        const int d2 = dx * dx + dy * dy;
        if (d2 <= bestDist2) {
            bestDist2 = d2;
            bestGroup = a.triggerGroup;
        }
    }
    return bestGroup;
}

std::shared_ptr<const HdPictureData> FieldMap::get_or_load_jpg_tile(
    int tx,
    int ty,
    int tileX1x,
    int tileY1x,
    int tileW1x,
    int tileH1x) {
    if (!m_hdManifest || m_jpgAssetId == UINT32_MAX || m_gameRoot.empty()) return nullptr;
    const uint64_t key = (static_cast<uint64_t>(ty) << 16) | static_cast<uint64_t>(tx);
    auto it = m_jpgTileCache.find(key);
    if (it != m_jpgTileCache.end()) return it->second;

    auto pic = load_jpg_hd_tile(
        *m_hdManifest, m_gameRoot, m_jpgAssetId,
        tx, ty, tileX1x, tileY1x, tileW1x, tileH1x,
        m_backdrop16.data(), m_mapW, m_mapH, m_fmt);
    m_jpgTileCache.emplace(key, pic);
    return pic;
}

void FieldMap::blit_actor_1x(
    const FieldActor& a,
    uint16_t* fb16,
    int viewW,
    int viewH,
    SurfacePixelFormat fmt,
    int fade32) const {
    if (!a.visible || !a.sprite) return;
    const int baseX = a.x - m_camX - kSf2PivotX;
    const int baseY = a.y - m_camY - kSf2PivotY;

    // Frame/anim 0 is the ground shadow when anims >= 9.
    const uint32_t animCnt = a.sprite->anim_count();
    if (animCnt > 0u) {
        if (animCnt >= 9u) {
            a.sprite->blit_anim(0u, baseX, baseY, fb16, viewW, viewH, fmt, fade32, false, nullptr);
        }
        const uint32_t dirAnim = std::min<uint32_t>(1u + static_cast<uint32_t>(a.dir & 7), animCnt - 1u);
        if (a.sprite->blit_anim(dirAnim, baseX, baseY, fb16, viewW, viewH, fmt, fade32, false, nullptr)) {
            return;
        }
    }

    const uint32_t frmCnt = a.sprite->frame_count();
    if (frmCnt > 0u) {
        const uint32_t fi = (frmCnt >= 9u) ? std::min<uint32_t>(1u + static_cast<uint32_t>(a.dir & 7), frmCnt - 1u) : 0u;
        const auto* fr = a.sprite->get_frame(fi);
        if (fr) {
            a.sprite->blit_to_fb(
                fi,
                a.x - m_camX - fr->pixelW / 2,
                a.y - m_camY - fr->pixelH,
                fb16, viewW, viewH, fmt, fade32, false, nullptr);
        }
    }
}

void FieldMap::apply_foreground_occlusion_mask(
    uint16_t* fb16,
    int viewW,
    int viewH,
    SurfacePixelFormat fmt,
    int fade32) {
    if (!m_maskSf2 || m_maskSf2->frame_count() == 0u || !fb16 || fade32 <= 0) return;
    int ox = 0, oy = 0;
    uint32_t fi = 0u;
    if (const Sf2AnimRecord* ar = m_maskSf2->get_anim(0u); ar && !ar->subframes.empty()) {
        fi = ar->subframes[0].frameIdx;
        ox = ar->subframes[0].dx;
        oy = ar->subframes[0].dy;
    }
    const Sf2DecodedFrame* fr = m_maskSf2->get_frame(fi);
    if (!fr) return;

    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);
    const int sx0 = std::max({0, m_camX, ox});
    const int sy0 = std::max({0, m_camY, oy});
    const int sx1 = std::min({m_mapW, m_camX + viewW, ox + fr->pixelW});
    const int sy1 = std::min({m_mapH, m_camY + viewH, oy + fr->pixelH});
    if (sx0 >= sx1 || sy0 >= sy1) return;

    // MK*.SF2 opaque pixels (0x03E0 green) mark foreground pillars/trees/roofs in the painted backdrop
    // that sit in front of actors. Restoring m_backdrop16 lets both 1x actors occlude cleanly AND
    // D3D11 PSHdOverlayMain paint those foreground pillars in 4x HD!
    for (int my = sy0; my < sy1; ++my) {
        const size_t maskRow = static_cast<size_t>(my - oy) * static_cast<size_t>(fr->gridW);
        const uint16_t* bgRow = m_backdrop16.data() + static_cast<size_t>(my) * static_cast<size_t>(m_mapW);
        uint16_t* dstRow = fb16 + static_cast<size_t>(my - m_camY) * static_cast<size_t>(viewW);
        for (int mx = sx0; mx < sx1; ++mx) {
            if (fr->opaque[maskRow + static_cast<size_t>(mx - ox)] != 0u) {
                const uint16_t px = bgRow[mx];
                dstRow[mx - m_camX] = (fade32 >= 32) ? px : scale_rgb16(px, is565, fade32);
            }
        }
    }
}

void FieldMap::render(
    uint16_t* fb16,
    int viewW,
    int viewH,
    SurfacePixelFormat fmt,
    int fade32,
    bool hdEnabled,
    std::vector<HdQuadDraw>* outHdQuads) {
    if (!fb16 || viewW <= 0 || viewH <= 0) return;
    std::fill(fb16, fb16 + static_cast<size_t>(viewW) * static_cast<size_t>(viewH), 0u);
    if (!is_loaded() || fade32 <= 0) return;

    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);

    // 1. Blit visible 1x JPG backdrop slice (centering cleanly when mapW < viewW).
    const int srcX0 = std::max(0, m_camX);
    const int srcY0 = std::max(0, m_camY);
    const int srcX1 = std::min(m_mapW, m_camX + viewW);
    const int srcY1 = std::min(m_mapH, m_camY + viewH);
    const int copyW = srcX1 - srcX0;
    const int copyH = srcY1 - srcY0;
    const int dstX0 = srcX0 - m_camX;
    const int dstY0 = srcY0 - m_camY;

    if (copyW > 0 && copyH > 0) {
        for (int y = 0; y < copyH; ++y) {
            const uint16_t* sRow = m_backdrop16.data() + static_cast<size_t>(srcY0 + y) * static_cast<size_t>(m_mapW) + srcX0;
            uint16_t* dRow = fb16 + static_cast<size_t>(dstY0 + y) * static_cast<size_t>(viewW) + dstX0;
            if (fade32 >= 32) {
                std::memcpy(dRow, sRow, static_cast<size_t>(copyW) * 2u);
            } else {
                for (int x = 0; x < copyW; ++x) {
                    dRow[x] = scale_rgb16(sRow[x], is565, fade32);
                }
            }
        }
    }

    // 2. Emit visible 4x Bucket-B JPG tiles (<= 2048 px) for D3D11 overlay with 1x occlusion.
    if (hdEnabled && outHdQuads && m_hdManifest && m_jpgAssetId != UINT32_MAX &&
        m_jpgAssetId < m_hdManifest->jpgEntries.size()) {
        const auto& je = m_hdManifest->jpgEntries[m_jpgAssetId];
        if (je.generated) {
            std::vector<BackdropTileSlice> slices;
            plan_backdrop_visible_tiles(
                m_mapW, m_mapH, je.tileW1x, je.tileH1x,
                m_camX, m_camY, viewW, viewH, slices);
            for (const auto& sl : slices) {
                auto tilePic = get_or_load_jpg_tile(sl.tx, sl.ty, sl.tileX1x, sl.tileY1x, sl.tileW1x, sl.tileH1x);
                if (!tilePic) continue;
                HdQuadDraw q{};
                q.pic = std::move(tilePic);
                q.dstX = sl.dstX;
                q.dstY = sl.dstY;
                q.srcX = sl.srcX;
                q.srcY = sl.srcY;
                q.clipW = sl.clipW;
                q.clipH = sl.clipH;
                q.fadeScale = static_cast<float>(std::clamp(fade32, 0, 32)) / 32.0f;
                q.exactOnly = (fade32 >= 32);
                outHdQuads->push_back(std::move(q));
            }
        }
    }

    // 3. Y-sorted actors (player + visible NPCs, strictly 1x Bucket C).
    // Note: MB*.SF2 is the walkmesh collision mask (checked in is_walkable), never drawn visibly.
    std::vector<const FieldActor*> drawList;
    drawList.reserve(m_npcs.size() + 1u);
    if (m_player.visible) drawList.push_back(&m_player);
    for (const auto& npc : m_npcs) {
        if (!npc.visible || npc.isInvisibleMask || !npc.sprite) continue;
        if (npc.x + 128 < m_camX || npc.x - 128 > m_camX + viewW ||
            npc.y + 128 < m_camY || npc.y - 160 > m_camY + viewH) {
            continue;
        }
        drawList.push_back(&npc);
    }
    std::stable_sort(drawList.begin(), drawList.end(), [](const FieldActor* a, const FieldActor* b) {
        return a->y < b->y;
    });
    for (const FieldActor* a : drawList) {
        blit_actor_1x(*a, fb16, viewW, viewH, fmt, fade32);
    }

    // 4. Foreground Z-occlusion mask MK*.SF2: restores backdrop pixels over actors behind pillars/bushes.
    apply_foreground_occlusion_mask(fb16, viewW, viewH, fmt, fade32);
}

} // namespace hsj
