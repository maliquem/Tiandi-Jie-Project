#include "field_scene.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <algorithm>
#include <cstdio>

namespace hsj {

bool FieldScene::init(
    const RuntimeConfig& cfg,
    const std::string& gameRootDir,
    const std::string& exeDir,
    HWND hwnd,
    const std::string& tsfRelPath) {
    shutdown();
    m_cfg = cfg;
    m_hwnd = hwnd;
    m_gameRoot = gameRootDir;
    m_exeDir = exeDir;
    m_returnToTitle = false;
    m_fmvActive = false;
    m_gameOverFmvActive = false;
    m_heldKeys.fill(false);
    m_pulseKeys.fill(false);
    m_mouseX = active_view_width() / 2;
    m_mouseY = active_view_height() / 2;
    m_showCursor = !m_cfg.headless;

    if (!m_vfs.mount(m_gameRoot, m_cfg.language)) {
        m_lastError = "FieldScene: failed to mount VFS at " + m_gameRoot;
        return false;
    }

    m_font20.load_from_vfs(m_vfs, HsjFontKind::Font20);
    if (!m_cursorSprite.load_from_vfs(m_vfs, "Fight/mouse/mousedefault.sf2", "", m_cfg.pixelFormat, nullptr)) {
        m_cursorSprite.load_from_vfs(m_vfs, "Sys.DAT::CURSOR.SF2", "Sys/Sys.DAT", m_cfg.pixelFormat, nullptr);
    }

    m_hdReady = false;
    {
        std::string hdReason;
        m_hdReady = load_bucket_b_manifest_file(m_gameRoot + "\\hd\\bucket_b_manifest.json", m_hdManifest, &hdReason);
    }

    {
        std::vector<uint8_t> subBytes;
        if (m_vfs.read_root_file("en/hsj_fmv_subtitles.json", subBytes) ||
            m_vfs.read_root_file("en/Multimedia/Mov/hsj_fmv_subtitles.json", subBytes)) {
            const std::string jsonStr(reinterpret_cast<const char*>(subBytes.data()), subBytes.size());
            parse_fmv_subtitles_json(jsonStr, m_subCatalog);
        }
    }

    m_bink.init(m_exeDir, m_cfg.headless);
    m_audio.init(m_exeDir, hwnd, m_cfg.headless);
    m_dialogue.init(m_vfs, m_cfg.pixelFormat);

    const std::string saveRel = tsfRelPath.empty() ? std::string("Save/NewGame.TSF") : tsfRelPath;
    if (!m_campaign.load_from_vfs(m_vfs, saveRel)) {
        m_lastError = "FieldScene: failed to load TSF save state: " + saveRel;
        return false;
    }

    if (!m_tables.load_from_vfs(m_vfs)) {
        m_lastError = "FieldScene: failed to load public game tables";
        return false;
    }
    const BucketBManifest* hdPtr = m_hdReady ? &m_hdManifest : nullptr;
    m_campMenu.init(m_vfs, hdPtr, m_cfg.pixelFormat);
    m_battle.init(m_vfs, hdPtr, m_cfg.pixelFormat, m_cfg.headless);
    m_pendingBattleId = 0;

    std::string initStem = normalize_map_stem(m_cfg.qaMap);
    if (initStem.empty()) {
        initStem = m_campaign.initial_map_stem();
    }
    if (initStem.empty()) {
        initStem = "mp0309";
    }

    const int32_t sx = m_cfg.qaMap.empty() ? m_campaign.start_x() : -50;
    const int32_t sy = m_cfg.qaMap.empty() ? m_campaign.start_y() : -50;
    const int32_t sd = m_cfg.qaMap.empty() ? m_campaign.start_dir() : 2;
    const std::string sceneLowPre = lower_ascii(m_cfg.qaScene);
    const bool isIsolatedQa = (sceneLowPre == "camp_status" || sceneLowPre == "camp_items" ||
                               sceneLowPre == "camp_souls" || sceneLowPre == "camp_alchemy" ||
                               sceneLowPre == "camp_save" || sceneLowPre == "shop" ||
                               sceneLowPre == "battle" || sceneLowPre == "battle_skill" ||
                               sceneLowPre == "battle_victory" || sceneLowPre == "dialogue" ||
                               m_cfg.qaEveGroup >= 0);
    if (!load_map_and_scripts(initStem, sx, sy, sd, !isIsolatedQa)) {
        return false;
    }

    m_initialized = true;

    const std::string sceneLow = lower_ascii(m_cfg.qaScene);
    const bool isCampQa = (sceneLow == "camp_status" || sceneLow == "camp_items" ||
                           sceneLow == "camp_souls" || sceneLow == "camp_alchemy" ||
                           sceneLow == "camp_save" || sceneLow == "shop");
    if (isCampQa) {
        if ((sceneLow == "camp_items" || sceneLow == "camp_alchemy") && m_campaign.owned_items().empty()) {
            m_campaign.add_item(251u, 3);
            m_campaign.add_item(261u, 2);
            m_campaign.add_item(46u, 1);
            m_campaign.add_item(219u, 1);
            m_campaign.add_item(29u, 1);
            m_campaign.add_item(225u, 1);
        }
        if (sceneLow == "shop") {
            m_campMenu.open_shop(static_cast<uint32_t>(std::max(0, m_cfg.qaShopId)), m_campaign, m_tables);
        } else if (sceneLow == "camp_items") {
            m_campMenu.open(CampTab::Items, m_campaign, m_tables);
        } else if (sceneLow == "camp_souls") {
            m_campMenu.open(CampTab::Souls, m_campaign, m_tables);
        } else if (sceneLow == "camp_alchemy") {
            m_campMenu.open(CampTab::Alchemy, m_campaign, m_tables);
        } else if (sceneLow == "camp_save") {
            m_campMenu.open(CampTab::SaveLoad, m_campaign, m_tables);
        } else {
            m_campMenu.open(CampTab::Status, m_campaign, m_tables);
        }
        return true;
    }

    const bool isBattleQa = (sceneLow == "battle" || sceneLow == "battle_skill" || sceneLow == "battle_victory");
    if (isBattleQa) {
        const uint32_t encId = (m_cfg.qaBattleId >= 0)
            ? static_cast<uint32_t>(m_cfg.qaBattleId)
            : find_default_battle_encounter_id();
        if (m_battle.start_encounter(encId, m_vfs, m_campaign, m_tables, m_audio, true)) {
            if (sceneLow == "battle_victory") {
                m_battle.trigger_qa_victory(m_campaign, m_tables);
            } else {
                m_battle.advance_until_command_menu(m_campaign, m_tables, m_audio, m_vfs);
                if (sceneLow == "battle_skill") {
                    m_battle.on_key_down(VK_DOWN, m_campaign, m_tables, m_audio, m_vfs);
                    m_battle.on_key_down(VK_DOWN, m_campaign, m_tables, m_audio, m_vfs);
                    m_battle.on_key_down(VK_RETURN, m_campaign, m_tables, m_audio, m_vfs);
                    m_battle.on_key_down(VK_RETURN, m_campaign, m_tables, m_audio, m_vfs);
                    if (m_battle.phase() == BattlePhase::CommandMenu &&
                        (m_battle.sub_menu() == BattleSubMenu::TargetEnemy ||
                         m_battle.sub_menu() == BattleSubMenu::TargetAlly)) {
                        m_battle.on_key_down(VK_RETURN, m_campaign, m_tables, m_audio, m_vfs);
                    }
                    // Step 2 frames so floating damage and action animation are cleanly visible
                    m_battle.step_tick_25hz(m_campaign, m_tables, m_audio, m_vfs);
                    m_battle.step_tick_25hz(m_campaign, m_tables, m_audio, m_vfs);
                }
            }
        }
        return true;
    }

    const bool instantReveal = (sceneLow == "dialogue" || m_cfg.qaEveGroup >= 0);
    int startGroup = m_cfg.qaEveGroup;
    if (startGroup < 0 && sceneLow == "dialogue") {
        startGroup = find_first_dialogue_group_with_bust();
    }
    if (startGroup >= 0) {
        if (m_vm.start_group(m_eve, startGroup)) {
            const int maxWarmTicks = (sceneLow == "dialogue") ? 120 : 1;
            for (int t = 0; t < maxWarmTicks; ++t) {
                m_vm.step_tick_25hz(
                    m_eve, m_msg, m_vfs, m_hdReady ? &m_hdManifest : nullptr,
                    m_cfg.pixelFormat, m_font20, m_campaign, m_map, m_dialogue, m_audio,
                    active_view_width(), active_view_height(), m_cfg.vwf, instantReveal);
                if (m_dialogue.is_active() || !m_vm.is_busy()) break;
            }
        }
    } else if (m_vm.is_busy()) {
        // Non-trivial group[0] started by load_map_and_scripts runs through the normal mapChain loop.
        step_tick_25hz();
    }

    return true;
}

void FieldScene::shutdown() {
    m_battle.shutdown();
    m_campMenu.shutdown();
    m_bink.shutdown();
    m_audio.shutdown();
    m_dialogue.clear();
    m_map.clear();
    m_vm.reset();
    m_fb16.clear();
    m_outBgra8.clear();
    m_hdQuads.clear();
    m_initialized = false;
    m_inputPaused = false;
    m_fmvActive = false;
    m_gameOverFmvActive = false;
    m_binkAdvancedThisFrame = false;
    m_decodedBinkFrame = 0;
    m_heldKeys.fill(false);
    m_pulseKeys.fill(false);
    m_showCursor = false;
    m_hwnd = nullptr;
}

bool FieldScene::load_map_and_scripts(
    const std::string& mapStem,
    int32_t playerX,
    int32_t playerY,
    int32_t dir,
    bool resetVm) {
    const BucketBManifest* hdPtr = m_hdReady ? &m_hdManifest : nullptr;
    if (!m_map.load_map(m_vfs, mapStem, m_cfg.pixelFormat, hdPtr, m_campaign.active_leader_char_id())) {
        m_lastError = "FieldScene: failed to load map '" + mapStem + "'";
        return false;
    }

    m_eve.load_from_vfs(m_vfs, m_map.map_stem());
    m_msg.load_from_vfs(m_vfs, m_map.map_stem());
    if (resetVm) {
        m_vm.reset();
        if (!m_eve.groups.empty()) {
            // Skip pure [0x35, 0x00] no-op stubs so input stays unlocked on frame 0 after map load.
            bool hasWork = false;
            for (const auto& ins : m_eve.groups[0]) {
                if (ins.opcode != 0x00u && ins.opcode != 0x35u) {
                    hasWork = true;
                    break;
                }
            }
            if (hasWork) {
                m_vm.start_group(m_eve, 0);
            }
        }
    }
    m_dialogue.clear();

    if (playerX >= 0 && playerY >= 0) {
        m_map.set_player_position(playerX, playerY, dir);
    } else if (!m_map.npcs().empty()) {
        // Place leader near a safe walkable area on initial map load when TSF coords are (-50, -50).
        m_map.set_player_position(m_map.map_width() / 2, (m_map.map_height() * 2) / 3, dir);
    }
    m_map.update_camera(active_view_width(), active_view_height());
    m_map.snap_interpolation();
    // Disarm any portal overlapping spawn until the player leaves its hysteresis radius.
    m_lastTouchedPortalGroup = m_map.find_touch_portal_group(56);
    sync_campaign_location();
    return true;
}

void FieldScene::sync_campaign_location() {
    if (!m_campaign.is_loaded() || m_map.map_stem().empty()) return;
    std::string stemLower = lower_ascii(m_map.map_stem());
    std::string stemUpper = stemLower;
    for (char& c : stemUpper) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    const std::string sciPath = stemLower + "\\MP" + stemUpper + ".SCI";
    m_campaign.set_current_location(sciPath, m_map.player().x, m_map.player().y, m_map.player().dir);
}

int FieldScene::find_first_dialogue_group_with_bust() const {
    int fallbackGroup = -1;
    for (size_t gi = 0; gi < m_eve.groups.size(); ++gi) {
        bool sawMapChange = false;
        for (const auto& ins : m_eve.groups[gi]) {
            if (ins.opcode == 0x3Au) sawMapChange = true;
            if (ins.opcode != 0x05u || ins.payload.size() < 12u) continue;
            const uint8_t spk = ins.payload[4];
            uint16_t lineIdx = 0;
            std::memcpy(&lineIdx, ins.payload.data() + 7u, 2u);
            if (m_msg.get_line(gi, lineIdx).empty()) continue;
            if (fallbackGroup < 0 && !sawMapChange) fallbackGroup = static_cast<int>(gi);
            if (!sawMapChange && spk > 0u && spk < 100u) {
                char bustEntry[32];
                std::snprintf(bustEntry, sizeof(bustEntry), "Sys.DAT::%u-2.SF2", static_cast<unsigned>(spk));
                std::vector<uint8_t> tmp;
                if (m_vfs.read_file(bustEntry, tmp, "Sys/Sys.DAT")) {
                    return static_cast<int>(gi);
                }
            }
        }
    }
    return fallbackGroup;
}

bool FieldScene::open_fmv_movie_id(uint32_t movieId) {
    if (!m_bink.is_loaded() || movieId == 0u) return false;
    char movName[32];
    std::snprintf(movName, sizeof(movName), "%u.dat", static_cast<unsigned>(movieId));
    const std::string movPath = m_vfs.resolve_disk_path(std::string("Mov/") + movName);
    if (movPath.empty()) return false;
    if (!m_bink.open(movPath, movName)) return false;
    m_fmvActive = true;
    m_decodedBinkFrame = 0;
    m_binkAdvancedThisFrame = false;
    return true;
}

uint32_t FieldScene::find_default_battle_encounter_id() const {
    for (const auto& grp : m_eve.groups) {
        for (const auto& ins : grp) {
            if (ins.opcode == 0x37u && ins.payload.size() >= 8u) {
                uint32_t encId = 0u;
                std::memcpy(&encId, ins.payload.data() + 4u, 4u);
                if (m_tables.resolve_encounter(encId).valid) {
                    return encId;
                }
            }
        }
    }
    return 1u; // Layoutgr[1]: Wuxin Cave (first real 0x37 story battle in mp0302.eve)
}

void FieldScene::poll_battle_completion() {
    if (m_battle.phase() == BattlePhase::Defeat) {
        m_battle.close();
        m_pendingBattleId = 0;
        if (m_vm.can_handle_battle_defeat()) {
            m_vm.notify_battle_finished(true);
        } else {
            m_audio.stop_bgm();
            m_gameOverFmvActive = open_fmv_movie_id(10u);
            if (!m_gameOverFmvActive) {
                m_returnToTitle = true;
            }
        }
        return;
    }

    if (m_battle.phase() == BattlePhase::Escaped ||
        (!m_battle.is_active() &&
         (m_battle.result() == BattleResult::Victory || m_battle.result() == BattleResult::Escaped))) {
        m_battle.close();
        m_pendingBattleId = 0;
        m_vm.notify_battle_finished(false);
    }
}

void FieldScene::step_tick_25hz() {
    if (!m_initialized) return;

    if (m_fmvActive) {
        if (m_bink.is_finished()) {
            m_bink.close();
            m_fmvActive = false;
            m_binkAdvancedThisFrame = false;
            m_decodedBinkFrame = 0;
            if (m_gameOverFmvActive) {
                m_gameOverFmvActive = false;
                m_returnToTitle = true;
            } else {
                m_vm.notify_fmv_finished();
            }
        } else if (!m_bink.bink_wait() && !m_binkAdvancedThisFrame) {
            m_bink.advance_frame();
            m_binkAdvancedThisFrame = true;
        }
        return;
    }

    if (m_battle.is_active()) {
        m_battle.step_tick_25hz(m_campaign, m_tables, m_audio, m_vfs);
        poll_battle_completion();
        return;
    }

    if (m_campMenu.is_open()) {
        m_campMenu.step_tick_25hz();
        if (m_campMenu.return_to_title_requested()) {
            m_returnToTitle = true;
            return;
        }
        const std::string loadRel = m_campMenu.consume_load_save_request();
        if (!loadRel.empty() && m_campaign.load_from_vfs(m_vfs, loadRel)) {
            std::string stem = m_campaign.initial_map_stem();
            if (stem.empty()) stem = "mp0309";
            load_map_and_scripts(stem, m_campaign.start_x(), m_campaign.start_y(), m_campaign.start_dir());
        }
        return;
    }

    if (m_dialogue.is_active()) {
        m_dialogue.step_tick_25hz();
    }

    const int viewW = active_view_width();
    const int viewH = active_view_height();
    m_map.begin_tick_25hz();
    const BucketBManifest* hdPtr = m_hdReady ? &m_hdManifest : nullptr;
    for (int mapChain = 0; mapChain < 8; ++mapChain) {
        m_vm.step_tick_25hz(
            m_vm.active_script(m_eve), m_vm.active_msg(m_msg), m_vfs, hdPtr, m_cfg.pixelFormat, m_font20,
            m_campaign, m_map, m_dialogue, m_audio, viewW, viewH, m_cfg.vwf, false);

        for (const auto& ev : m_vm.consume_hook_events()) {
            if (ev.kind == "shop") {
                sync_campaign_location();
                m_campMenu.open_shop(ev.id, m_campaign, m_tables);
                return;
            }
            if (ev.kind == "alchemy") {
                sync_campaign_location();
                m_campMenu.open_alchemy(m_campaign, m_tables);
                return;
            }
            if (ev.kind == "battle") {
                m_pendingBattleId = ev.id;
            }
        }

        const EvePendingBattle bat = m_vm.consume_pending_battle();
        if (bat.pending) {
            m_pendingBattleId = bat.encounterId;
            sync_campaign_location();
            if (!m_battle.start_encounter(bat.encounterId, m_vfs, m_campaign, m_tables, m_audio, bat.modeFlag != 0u)) {
                m_pendingBattleId = 0;
                m_vm.notify_battle_finished(false);
            }
            return;
        }

        const EvePendingFmv fmv = m_vm.consume_pending_fmv();
        if (fmv.pending) {
            if (!open_fmv_movie_id(fmv.movieId)) {
                m_vm.notify_fmv_finished();
            }
            break;
        }

        const EvePendingMapChange mc = m_vm.consume_pending_map_change();
        if (mc.pending && !mc.mapStem.empty()) {
            // Preserve caller .EVE/.MSG across 0x3A so trailing fade-in/NPC/dialogue instructions run on the new map.
            m_vm.retain_caller_context(m_eve, m_msg);
            if (!load_map_and_scripts(mc.mapStem, mc.x, mc.y, mc.dir, false)) {
                m_vm.stop();
                break;
            }
            if (m_vm.state() == EveVmState::Running) {
                continue;
            }
        }
        break;
    }

    if (!m_dialogue.is_active() && !m_vm.is_input_locked() && !m_inputPaused) {
        const bool pollAsync = !m_externalInputPoll && !m_cfg.headless && m_hwnd != nullptr && (GetForegroundWindow() == m_hwnd);
        auto is_down = [&](int vk) -> bool {
            const size_t idx = static_cast<size_t>(vk & 0xFF);
            if (m_heldKeys[idx] || m_pulseKeys[idx]) return true;
            return pollAsync && (GetAsyncKeyState(vk) < 0);
        };
        const bool goLeft = is_down(VK_LEFT) || is_down('A');
        const bool goRight = is_down(VK_RIGHT) || is_down('D');
        const bool goUp = is_down(VK_UP) || is_down('W');
        const bool goDown = is_down(VK_DOWN) || is_down('S');
        const bool diag = ((goLeft || goRight) && (goUp || goDown));
        const int speed = diag ? 4 : 6;
        int dx = 0, dy = 0;
        if (goLeft) dx -= speed;
        if (goRight) dx += speed;
        if (goUp) dy -= speed;
        if (goDown) dy += speed;
        if (dx != 0 || dy != 0) {
            m_map.cancel_click_move();
            m_map.move_player_delta(dx, dy);
        }
    }
    m_pulseKeys.fill(false);

    m_map.step_actors_25hz();
    m_map.update_camera(viewW, viewH);

    // Edge-triggered touch portal (NP*.SCI triggerKind == 4) after movement.
    if (!m_dialogue.is_active() && !m_vm.is_busy() && !m_vm.is_input_locked()) {
        const int touchGrp = m_map.find_touch_portal_group(40);
        if (touchGrp >= 0 && touchGrp != m_lastTouchedPortalGroup) {
            m_lastTouchedPortalGroup = touchGrp;
            m_vm.start_group(m_eve, touchGrp);
        } else if (touchGrp < 0 && m_map.find_touch_portal_group(56) < 0) {
            m_lastTouchedPortalGroup = -1;
        }
    }
}

void FieldScene::render(TitleFrameOutput& out, float alpha) {
    m_binkAdvancedThisFrame = false;
    m_hdQuads.clear();
    m_activeSubText.clear();
    m_activeSubMask = false;
    out.subPixelOffsetX = 0.0f;
    out.subPixelOffsetY = 0.0f;
    out.fgBgra8 = nullptr;

    if (m_fmvActive) {
        const uint32_t curBinkFrame = m_bink.current_frame();
        const bool needDecode = (curBinkFrame == 0u || curBinkFrame != m_decodedBinkFrame || m_outBgra8.empty());
        if (!needDecode || m_bink.decode_current_frame(m_outBgra8)) {
            m_decodedBinkFrame = m_bink.current_frame();
            if (m_cfg.fmvSubtitles && lower_ascii(m_cfg.language) == "en") {
                m_bink.active_subtitle(&m_subCatalog, m_activeSubText, m_activeSubMask);
            }
            out.bgra8 = m_outBgra8.data();
            out.width = m_bink.width();
            out.height = m_bink.height();
            out.subtitleUtf8 = m_activeSubText.empty() ? nullptr : &m_activeSubText;
            out.maskSubtitleBar = m_activeSubMask;
            out.hdQuads = nullptr;
            return;
        }
    }

    const int viewW = active_view_width();
    const int viewH = active_view_height();
    m_fb16.resize(static_cast<size_t>(viewW) * static_cast<size_t>(viewH));
    m_outBgra8.resize(static_cast<size_t>(viewW) * static_cast<size_t>(viewH) * 4u);

    const bool hd = m_cfg.hd2d && m_hdReady;
    bool hasFgShift = false;
    if (m_battle.is_active()) {
        m_battle.render(
            m_fb16.data(), viewW, viewH, m_cfg.pixelFormat,
            m_font20, m_campaign, m_tables, m_cfg.vwf, hd, &m_hdQuads, alpha);
    } else if (m_campMenu.is_open()) {
        m_campMenu.render(
            m_fb16.data(), viewW, viewH, m_cfg.pixelFormat,
            m_font20, m_campaign, m_tables, m_cfg.vwf, hd, &m_hdQuads);
    } else {
        uint8_t* fgPtr = nullptr;
        if (!m_dialogue.is_active()) {
            m_fgBgra8.resize(static_cast<size_t>(viewW) * static_cast<size_t>(viewH) * 4u);
            fgPtr = m_fgBgra8.data();
        }
        m_map.render(m_fb16.data(), viewW, viewH, m_cfg.pixelFormat, m_vm.fade_32(), hd, &m_hdQuads, alpha, fgPtr);
        hasFgShift = (fgPtr != nullptr) && (m_map.sub_pixel_cam_x() != 0.0f || m_map.sub_pixel_cam_y() != 0.0f);

        if (m_dialogue.is_active()) {
            m_dialogue.render(
                m_fb16.data(), viewW, viewH, m_cfg.pixelFormat,
                m_font20, m_cfg.vwf, hd, &m_hdQuads);
        }
    }

    if (m_showCursor && m_cursorSprite.frame_count() > 0u) {
        if (hasFgShift) {
            const size_t pxCount = static_cast<size_t>(viewW) * static_cast<size_t>(viewH);
            std::vector<uint16_t> curA(pxCount, 0x0000u), curB(pxCount, 0xFFFFu);
            if (!m_cursorSprite.blit_anim(0u, m_mouseX - 320, m_mouseY - 260, curA.data(), viewW, viewH, m_cfg.pixelFormat, 32, false, nullptr)) {
                m_cursorSprite.blit_to_fb(0u, m_mouseX, m_mouseY, curA.data(), viewW, viewH, m_cfg.pixelFormat, 32, false, nullptr);
                m_cursorSprite.blit_to_fb(0u, m_mouseX, m_mouseY, curB.data(), viewW, viewH, m_cfg.pixelFormat, 32, false, nullptr);
            } else {
                m_cursorSprite.blit_anim(0u, m_mouseX - 320, m_mouseY - 260, curB.data(), viewW, viewH, m_cfg.pixelFormat, 32, false, nullptr);
            }
            const bool is565 = (m_cfg.pixelFormat == SurfacePixelFormat::Rgb565);
            for (size_t i = 0; i < pxCount; ++i) {
                if (curA[i] != 0x0000u || curB[i] != 0xFFFFu) {
                    const uint16_t c = curA[i];
                    const uint8_t r5 = static_cast<uint8_t>((c >> (is565 ? 11 : 10)) & 31u);
                    const uint8_t b5 = static_cast<uint8_t>(c & 31u);
                    uint8_t* dst = m_fgBgra8.data() + i * 4u;
                    dst[0] = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
                    if (is565) {
                        const uint8_t g6 = static_cast<uint8_t>((c >> 5) & 63u);
                        dst[1] = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
                    } else {
                        const uint8_t g5 = static_cast<uint8_t>((c >> 5) & 31u);
                        dst[1] = static_cast<uint8_t>((g5 << 3) | (g5 >> 2));
                    }
                    dst[2] = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
                    dst[3] = 255u;
                }
            }
        } else if (!m_cursorSprite.blit_anim(
                0u, m_mouseX - 320, m_mouseY - 260, m_fb16.data(), viewW, viewH, m_cfg.pixelFormat, 32, false, nullptr)) {
            m_cursorSprite.blit_to_fb(
                0u, m_mouseX, m_mouseY, m_fb16.data(), viewW, viewH, m_cfg.pixelFormat, 32, false, nullptr);
        }
    }

    if (m_cfg.pixelFormat == SurfacePixelFormat::Rgb565) {
        rgb565_to_bgra8(
            reinterpret_cast<const uint8_t*>(m_fb16.data()),
            viewW * 2, viewW, viewH, true, m_outBgra8.data());
    } else {
        rgb555_to_bgra8(
            reinterpret_cast<const uint8_t*>(m_fb16.data()),
            viewW * 2, viewW, viewH, true, m_outBgra8.data());
    }

    // Evaluate 1x occlusion (1x NPCs, player, MB/MK layers, F-TALK/F-NAME/F-YESNO, VWF text)
    // against all Bucket-B 4x backdrop tiles & 4x character bust.
    for (auto it = m_hdQuads.begin(); it != m_hdQuads.end();) {
        if (!evaluate_quad_visibility_and_fade(
                *it,
                reinterpret_cast<const uint8_t*>(m_fb16.data()),
                viewW * 2, viewW, viewH, m_cfg.pixelFormat, true)) {
            it = m_hdQuads.erase(it);
        } else {
            ++it;
        }
    }

    out.bgra8 = m_outBgra8.data();
    out.width = viewW;
    out.height = viewH;
    out.subtitleUtf8 = nullptr;
    out.maskSubtitleBar = false;
    out.hdQuads = m_hdQuads.empty() ? nullptr : &m_hdQuads;
    const bool uiBlocksSubPixel = m_battle.is_active() || m_campMenu.is_open() || m_dialogue.is_active();
    out.subPixelOffsetX = uiBlocksSubPixel ? 0.0f : m_map.sub_pixel_cam_x();
    out.subPixelOffsetY = uiBlocksSubPixel ? 0.0f : m_map.sub_pixel_cam_y();
    out.fgBgra8 = hasFgShift ? m_fgBgra8.data() : nullptr;
}

void FieldScene::on_key_down(int vKey) {
    if (!m_initialized) return;

    if (m_fmvActive) {
        if (vKey == VK_ESCAPE || vKey == VK_SPACE || vKey == VK_RETURN) {
            m_bink.close();
            m_fmvActive = false;
            if (m_gameOverFmvActive) {
                m_gameOverFmvActive = false;
                m_returnToTitle = true;
            } else {
                m_vm.notify_fmv_finished();
            }
        }
        return;
    }

    if (m_battle.is_active()) {
        m_battle.on_key_down(vKey, m_campaign, m_tables, m_audio, m_vfs);
        poll_battle_completion();
        return;
    }

    if (m_campMenu.is_open()) {
        m_campMenu.on_key_down(vKey, m_campaign, m_tables);
        if (m_campMenu.return_to_title_requested()) {
            m_returnToTitle = true;
        }
        return;
    }

    if (m_dialogue.is_active()) {
        m_dialogue.on_key_down(vKey);
        return;
    }

    if (vKey == VK_ESCAPE) {
        if (!m_vm.is_input_locked()) {
            sync_campaign_location();
            m_campMenu.open(CampTab::Status, m_campaign, m_tables);
        }
        return;
    }

    if (m_vm.is_input_locked()) return;

    if (vKey == 'B' && !m_vm.is_input_locked()) {
        sync_campaign_location();
        const uint32_t encId = (m_cfg.qaBattleId >= 0)
            ? static_cast<uint32_t>(m_cfg.qaBattleId)
            : find_default_battle_encounter_id();
        m_battle.start_encounter(encId, m_vfs, m_campaign, m_tables, m_audio, true);
        return;
    }

    if (vKey == VK_RETURN || vKey == VK_SPACE) {
        const int grp = m_map.find_interact_trigger_group(80);
        if (grp >= 0) {
            m_vm.start_group(m_eve, grp);
        }
        return;
    }

    if (vKey == VK_LEFT || vKey == VK_RIGHT || vKey == VK_UP || vKey == VK_DOWN ||
        vKey == 'A' || vKey == 'D' || vKey == 'W' || vKey == 'S') {
        const size_t idx = static_cast<size_t>(vKey & 0xFF);
        m_heldKeys[idx] = true;
        m_pulseKeys[idx] = true;
    }
}

void FieldScene::on_key_up(int vKey) {
    m_heldKeys[static_cast<size_t>(vKey & 0xFF)] = false;
}

void FieldScene::clear_input_state() {
    m_heldKeys.fill(false);
    m_pulseKeys.fill(false);
}

void FieldScene::set_input_paused(bool paused) {
    m_inputPaused = paused;
    if (paused) {
        clear_input_state();
    }
}

void FieldScene::set_widescreen(bool enabled) {
    if (m_cfg.widescreen == enabled) return;
    m_cfg.widescreen = enabled;
    if (m_initialized && m_map.is_loaded()) {
        m_map.update_camera(active_view_width(), active_view_height());
        m_map.snap_interpolation();
    }
}

void FieldScene::set_language(const std::string& lang) {
    const std::string norm = (lower_ascii(lang) == "zh") ? "zh" : "en";
    if (norm == lower_ascii(m_cfg.language)) return;
    m_cfg.language = norm;
    if (!m_initialized) return;
    if (!m_vfs.mount(m_gameRoot, m_cfg.language)) return;
    m_font20.load_from_vfs(m_vfs, HsjFontKind::Font20);
    if (!m_cursorSprite.load_from_vfs(m_vfs, "Fight/mouse/mousedefault.sf2", "", m_cfg.pixelFormat, nullptr)) {
        m_cursorSprite.load_from_vfs(m_vfs, "Sys.DAT::CURSOR.SF2", "Sys/Sys.DAT", m_cfg.pixelFormat, nullptr);
    }
    m_tables.load_from_vfs(m_vfs);
    m_campaign.load_sys_tables(m_vfs);
    const BucketBManifest* hdPtr = m_hdReady ? &m_hdManifest : nullptr;
    m_campMenu.reload_localized_assets(m_vfs, hdPtr);
    m_battle.reload_localized_assets(m_vfs, hdPtr);
    m_dialogue.reload_chrome(m_vfs, m_cfg.pixelFormat);
    if (!m_map.map_stem().empty()) {
        m_msg.load_from_vfs(m_vfs, m_map.map_stem());
        if (!m_vm.is_busy()) {
            m_eve.load_from_vfs(m_vfs, m_map.map_stem());
        }
    }
}

void FieldScene::on_mouse_move(int engX, int engY) {
    if (!m_initialized || m_fmvActive) return;
    m_mouseX = std::clamp(engX, 0, std::max(0, active_view_width() - 1));
    m_mouseY = std::clamp(engY, 0, std::max(0, active_view_height() - 1));
    m_showCursor = true;
    if (m_battle.is_active()) {
        m_battle.on_mouse_move(engX, engY, m_campaign, m_tables);
        return;
    }
    if (m_campMenu.is_open()) {
        m_campMenu.on_mouse_move(engX, engY, m_campaign, m_tables);
        return;
    }
    if (m_dialogue.is_active()) {
        m_dialogue.on_mouse_move(engX, engY, active_view_width());
    }
}

void FieldScene::on_mouse_click(int engX, int engY, bool rightClick) {
    if (!m_initialized) return;

    if (m_fmvActive) {
        m_bink.close();
        m_fmvActive = false;
        if (m_gameOverFmvActive) {
            m_gameOverFmvActive = false;
            m_returnToTitle = true;
        } else {
            m_vm.notify_fmv_finished();
        }
        return;
    }

    if (m_battle.is_active()) {
        m_battle.on_mouse_click(engX, engY, rightClick, m_campaign, m_tables, m_audio, m_vfs);
        poll_battle_completion();
        return;
    }

    if (m_campMenu.is_open()) {
        m_campMenu.on_mouse_click(engX, engY, rightClick, m_campaign, m_tables);
        if (m_campMenu.return_to_title_requested()) {
            m_returnToTitle = true;
        }
        return;
    }

    if (m_dialogue.is_active()) {
        m_dialogue.on_mouse_click(engX, engY, active_view_width(), rightClick);
        return;
    }

    if (rightClick) {
        if (!m_vm.is_input_locked()) {
            sync_campaign_location();
            m_campMenu.open(CampTab::Status, m_campaign, m_tables);
        }
        return;
    }
    if (m_vm.is_input_locked()) return;

    const int hitGrp = m_map.find_npc_trigger_at_screen(engX, engY);
    if (hitGrp >= 0) {
        m_vm.start_group(m_eve, hitGrp);
        return;
    }
    m_map.set_player_click_target(engX, engY);
}

} // namespace hsj
