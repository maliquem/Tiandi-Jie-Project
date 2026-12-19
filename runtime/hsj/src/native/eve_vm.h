#pragma once

#include "bass_audio.h"
#include "campaign_state.h"
#include "dialogue_box.h"
#include "field_map.h"
#include "vfs.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hsj {

struct EveInstruction {
    uint32_t opcode = 0;
    std::vector<uint8_t> payload; // full instruction bytes including 4-byte opcode
};

struct EveScript {
    uint32_t numGroups = 0;
    std::vector<std::vector<EveInstruction>> groups;

    bool parse_bytes(const std::vector<uint8_t>& raw);
    bool load_from_vfs(const Vfs& vfs, const std::string& mapStem);
};

enum class EveVmState : int {
    Idle = 0,
    Running = 1,
    WaitTicks = 2,
    WaitDialogue = 3,
    WaitFmv = 4,
    WaitBattle = 5,
};

struct EvePendingMapChange {
    bool pending = false;
    std::string mapStem;
    int32_t x = -50;
    int32_t y = -50;
    int32_t dir = 2;
};

struct EvePendingFmv {
    bool pending = false;
    uint32_t movieId = 0;
};

struct EvePendingBattle {
    bool pending = false;
    uint32_t encounterId = 0;
    uint32_t modeFlag = 1;
    uint32_t loseJumpPc = 0;
};

struct EveHookEvent {
    std::string kind; // "battle" | "shop" | "alchemy"
    uint32_t id = 0;
};

// Executes hsj .EVE bytecode groups (130 groups, NO 4-byte flags prefix)
// against CampaignState, FieldMap, MsgArchive, DialogueBox, and BassAudio.
class EveVm {
public:
    void reset();
    bool start_group(const EveScript& script, int groupIdx);
    void stop();
    // Preserves the caller's .EVE/.MSG across a 0x3A map transition so post-0x3A instructions execute safely.
    void retain_caller_context(const EveScript& script, const MsgArchive& msg);
    bool has_caller_context() const { return m_callerScript != nullptr; }
    const EveScript& active_script(const EveScript& currentMapScript) const {
        return m_callerScript ? *m_callerScript : currentMapScript;
    }
    const MsgArchive& active_msg(const MsgArchive& currentMapMsg) const {
        return m_callerMsg ? *m_callerMsg : currentMapMsg;
    }

    EveVmState state() const { return m_state; }
    bool is_busy() const { return m_state != EveVmState::Idle; }
    bool is_input_locked() const { return m_inputLocked || is_busy(); }
    int fade_32() const { return m_fade32; }
    int current_group() const { return m_groupIdx; }
    int current_pc() const { return m_pc; }

    EvePendingMapChange consume_pending_map_change();
    EvePendingFmv consume_pending_fmv();
    void notify_fmv_finished();
    EvePendingBattle consume_pending_battle();
    bool can_handle_battle_defeat() const { return m_pendingBattleLosePc >= 0; }
    void notify_battle_finished(bool defeated = false);

    const std::vector<EveHookEvent>& hook_events() const { return m_hookEvents; }
    std::vector<EveHookEvent> consume_hook_events();

    void step_tick_25hz(
        const EveScript& script,
        const MsgArchive& msg,
        const Vfs& vfs,
        const BucketBManifest* hdManifest,
        SurfacePixelFormat fmt,
        const VwfFont& font,
        CampaignState& campaign,
        FieldMap& map,
        DialogueBox& dialogue,
        BassAudio& audio,
        int viewW,
        int viewH,
        bool vwfEnabled = true,
        bool instantDialogueReveal = false);

private:
    EveVmState m_state = EveVmState::Idle;
    int m_groupIdx = -1;
    int m_pc = 0;
    int m_waitTicks = 0;
    int m_fade32 = 32;
    bool m_inputLocked = false;
    int32_t m_choiceRegister = 0;
    EvePendingMapChange m_pendingMap;
    EvePendingFmv m_pendingFmv;
    EvePendingBattle m_pendingBattle;
    int m_pendingBattleLosePc = -1;
    std::vector<EveHookEvent> m_hookEvents;
    std::shared_ptr<EveScript> m_callerScript;
    std::shared_ptr<MsgArchive> m_callerMsg;
};

} // namespace hsj
