#pragma once

#include <Glacier/ZMath.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>

// Reads live native (non-SDK) game state that is needed for the "stable ground"
// stealth work:
//  - exact trespass-zone evaluation through the game's own ZTrespassingRuleEntity
//    evaluation (the same ZTrespassingRuleEntity / ZDisguiseZoneEntity data the AI
//    uses), for the player's current outfit;
//  - the exact HUD status-line message (ZAIStateToHUDMessageConverter), i.e. the
//    text the game itself shows in the status line (Clear / Searching / Hunting /
//    Hostile Area / ...).
//
// Everything here is target-build specific (HITMAN 3 3.300.1.0). The lookup is
// validated before use (module bytes / object vtable) and returns "unavailable"
// instead of guessing when the build differs.
namespace NativeState {
    struct HudStatusInfo {
        bool m_Available = false;
        int m_State = 0;
        std::string m_Key;    // e.g. EGAME_TEXT_SL_SEARCHING
        std::string m_Text;   // human readable, e.g. "Searching"
    };

    struct TrespassSignatureInfo {
        bool m_Available = false;
        std::string m_Reason;
    };

    // The game's own Silent Assassin eligibility indicator (ZHUDSilentAssassinOptionController,
    // the HUD crossed-pistols tracker). `m_Eligible` is its live boolean that turns the HUD
    // indicator on/off; the raw component booleans are exposed for diagnostics.
    struct SilentAssassinInfo {
        bool m_Available = false;
        bool m_Eligible = false;          // object+0x58: the live SA indicator state
        bool m_RecordingDestroyed = false; // object+0x40
        bool m_KilledTargetsSignal = false; // object+0x41
        bool m_ViolationFlag = false;     // object+0x42 (set after a violation, e.g. non-target kill)
        bool m_ModeOk = false;            // object+0x43
        int m_RawFlags = 0;
    };

    SilentAssassinInfo GetSilentAssassinStatus();
    nlohmann::json GetSilentAssassinJson();

    // Exact HUD status line (background-scanned native object, cached; never blocks
    // the game thread while scanning). Returns m_Available=false while the scan is
    // still running or when the object is not present.
    HudStatusInfo GetHudStatus();
    nlohmann::json GetHudStatusJson();

    // Exact trespass query for an arbitrary world position with the player's current
    // outfit. `sub_140605C50(ctx, pos)` is the game's own "is this position
    // trespassing for this profession set" query: it looks up the disguise zones at
    // the position in the game's AABB tree and evaluates their ZTrespassingRuleEntity
    // rules against the live profession set (mgr+0x40).
    bool IsTrespassExactAvailable(TrespassSignatureInfo* p_Info = nullptr);
    bool IsTrespassingAt(const SVector3& p_Position, bool* p_Queried = nullptr);

    void Shutdown();
}
