#include "Automation.h"

#include "GameplayTools.h"
#include "InputTools.h"
#include "Log.h"
#include "Pathfinding.h"
#include "ToolArgs.h"

#include <IModSDK.h>
#include <Globals.h>
#include <Functions.h>

#include <Glacier/ZActor.h>
#include <Glacier/ZCameraEntity.h>
#include <Glacier/ZGameTime.h>
#include <Glacier/ZHitman5.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZScene.h>
#include <Glacier/ZSpatialEntity.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace {
    constexpr float c_Rad2Deg = 57.29577951308232f;
    constexpr float c_Deg2Rad = 0.017453292519943295f;

    float ClampF(const float p_Value, const float p_Min, const float p_Max) {
        return (std::max)(p_Min, (std::min)(p_Max, p_Value));
    }

    float WrapDeg(float p_Value) {
        while (p_Value > 180.0f) p_Value -= 360.0f;
        while (p_Value <= -180.0f) p_Value += 360.0f;
        return p_Value;
    }

    nlohmann::json VecJson(const SVector3& p_Value) {
        return { { "x", p_Value.x }, { "y", p_Value.y }, { "z", p_Value.z } };
    }

    struct CameraView {
        SVector3 Position;
        SVector3 Forward;
        float YawDeg = 0.0f;
        float PitchDeg = 0.0f;
    };

    bool GetCameraView(CameraView& p_Out) {
        if (!Functions::GetCurrentCamera) {
            return false;
        }
        ZCameraEntity* s_Camera = Functions::GetCurrentCamera->Call();
        if (!s_Camera) {
            return false;
        }
        const SMatrix s_Matrix = s_Camera->GetObjectToWorldMatrix();
        p_Out.Position = SVector3(s_Matrix.Trans);
        p_Out.Forward = SVector3(s_Matrix.ZAxis) * -1.0f;
        p_Out.Forward.Normalize();
        if (!(p_Out.Forward.Length() > 0.5f)) {
            return false;
        }
        p_Out.YawDeg = std::atan2f(p_Out.Forward.y, p_Out.Forward.x) * c_Rad2Deg;
        p_Out.PitchDeg = std::asinf(ClampF(p_Out.Forward.z, -1.0f, 1.0f)) * c_Rad2Deg;
        return true;
    }

    enum class StepType {
        Key,
        MouseMove,
        MouseButton,
        MouseWheel,
        Wait,
        WalkTo,
        WalkXyz,
        AimAt,
        Shoot,
        ThrowItem,
        EquipItem,
        PickUp,
        TakeDisguise,
        DragBody,
        DumpBody,
        FollowActor
    };

    const char* StepTypeName(const StepType p_Type) {
        switch (p_Type) {
            case StepType::Key: return "key";
            case StepType::MouseMove: return "mousemove";
            case StepType::MouseButton: return "mousebutton";
            case StepType::MouseWheel: return "mousewheel";
            case StepType::Wait: return "wait";
            case StepType::WalkTo: return "walk_to";
            case StepType::WalkXyz: return "walk_xyz";
            case StepType::AimAt: return "aim_at";
            case StepType::Shoot: return "shoot";
            case StepType::ThrowItem: return "throw_item";
            case StepType::EquipItem: return "equip_item";
            case StepType::PickUp: return "pickup";
            case StepType::TakeDisguise: return "take_disguise";
            case StepType::DragBody: return "drag_body";
            case StepType::DumpBody: return "dump_body";
            case StepType::FollowActor: return "follow_actor";
            default: return "unknown";
        }
    }

    struct TargetSpec {
        int m_Kind = 0; // 0 = none, 1 = fixed point, 2 = actor id, 3 = actor name
        SVector3 m_Point{};
        uint64_t m_ActorId = 0;
        std::string m_ActorName;
        float m_HeightOffset = 1.60f;
        std::string m_Part = "head";

        bool IsSet() const {
            return m_Kind != 0;
        }
    };

    struct Step {
        StepType m_Type = StepType::Wait;

        // Key / MouseButton / MouseMove / Wait
        std::string m_Key;
        std::string m_Action;
        std::string m_Button = "left";
        int64_t m_HoldMs = 80;
        bool m_HasAbsolute = false;
        double m_X = 0.0;
        double m_Y = 0.0;
        double m_Dx = 0.0;
        double m_Dy = 0.0;
        int m_WheelDelta = 120;
        int64_t m_WaitMs = 0;

        // WalkTo
        float m_Tx = 0.0f;
        float m_Ty = 0.0f;
        float m_Tz = 0.0f;
        bool m_HasZ = false;
        float m_Tolerance = 0.6f;
        bool m_Run = false;
        bool m_TeleportIfStuck = false;
        bool m_UsePathfinding = false;
        // Stealth-aware pathfinding (walk_xyz only): risk-weighted A* around actor vision
        // cones, avoid nav nodes learned as trespassing for the current outfit, and pause
        // briefly when the next stretch is watched.
        bool m_Stealth = false;
        bool m_AvoidTrespass = false;
        bool m_WaitIfExposed = false;
        bool m_LineOfSight = true;

        // AimAt / Shoot
        TargetSpec m_Target;
        float m_ToleranceDeg = 0.7f;
        int64_t m_TimeoutMs = 0;

        // Shoot
        bool m_UseAim = true;
        int m_Rounds = 1;
        int64_t m_GapMs = 160;
        int64_t m_AimSettleMs = 250;

        // EquipItem
        std::string m_ItemQuery;
        bool m_MatchFirearm = false;
        int m_MaxCycles = 12;

        // ThrowItem
        bool m_Detonate = false;          // after throwing, if a detonator is in hand, left-click to trigger it
        int64_t m_DetonateDelayMs = 1200; // wait after the throw before triggering the detonator

        // Walk extras
        bool m_Crouch = false;      // toggle crouch on at the start of the walk (C)
        bool m_OpenDoors = true;    // when blocked near a door, turn to it and press E, then re-plan
        std::string m_StopWhen;     // "" | "interaction_available" | "pickup_available"
        std::string m_StopTargetId; // optional item entity id for pickup_available
        std::vector<SVector3> m_BlockedPoints; // waypoints where this walk recently got stuck (avoided on re-plan)

        // Interaction steps (pickup / take_disguise / drag_body / dump_body)
        std::string m_InteractId;       // item entity id (decimal) or actor id (decimal)
        std::string m_InteractQuery;    // item title query or actor name
        float m_Reach = 3.0f;           // max distance to the target before giving up
        int m_MaxTries = 4;
        bool m_VerifyPrompt = true;     // pickup: check the focused prompt belongs to the target before pressing F
        float m_FollowDistance = 4.0f;  // follow_actor: stop once within this horizontal distance
    };

    struct StepState {
        bool m_Initialized = false;
        int m_Stage = 0;
        int m_Phase = 0; // 0 = decide/send, 1 = waiting for camera to settle
        int m_WaitFrames = 0;
        uint64_t m_PhaseAt = 0;
        uint64_t m_DeadlineAt = 0;
        uint64_t m_NextFireAt = 0;
        uint64_t m_AnchorAt = 0;
        uint64_t m_NextStuckCheck = 0;
        float m_PrevYaw = 0.0f;
        float m_PrevPitch = 0.0f;
        float m_GainX = 0.0688f;
        float m_GainY = 0.0688f;
        int m_LastDx = 0;
        int m_LastDy = 0;
        SVector3 m_AnchorPos{};
        int m_StuckTries = 0;
        int m_UnstickFrames = 0;
        int m_StrafeDir = 1;
        bool m_WDown = false;
        bool m_ShiftDown = false;
        bool m_StrafeDown = false;
        bool m_BackDown = false;
        // Best (smallest) distance reached toward the current steer waypoint and when it was
        // last improved; used for progress-based stuck detection.
        float m_BestDist = 1e9f;
        uint64_t m_BestAt = 0;
        int m_BestPathIndex = -1;
        // Final "walk up to the edge" approach for targets that are not on the walkable floor
        // (e.g. items on a counter/table/plank): stops when close enough, blocked, or on timeout.
        uint64_t m_ApproachAt = 0;
        float m_ApproachBestDist = 1e9f;
        uint64_t m_ApproachBestAt = 0;
        bool m_LmbDown = false;
        bool m_RmbDown = false;
        bool m_AutoEquipped = false;
        int m_RoundsDone = 0;
        int m_ForegroundFails = 0;
        // Shoot: auto-reload bookkeeping.
        int m_ReloadTries = 0;
        int m_Reloads = 0;
        bool m_AmmoEmpty = false;
        int m_MagBeforeShot = -1;
        int m_MissedShots = 0;
        // Total rounds (magazine + reserve) when the burst started; used for the ground-truth
        // rounds_fired count (total ammo consumed) and the requested-rounds limit.
        int m_TotalAmmoStart = -1;
        // EquipItem: inventory cycling bookkeeping.
        int m_EquipAttempts = 0;
        std::vector<std::string> m_SeenItemKeys;
        std::vector<std::string> m_SeenItemTitles;
        bool m_AlreadyEquipped = false;
        // ThrowItem: held item before the throw, retry/verify bookkeeping and the pending
        // result kept while waiting to detonate.
        uint64_t m_HeldBeforeEntity = 0;
        std::string m_HeldBeforeItemId;
        std::string m_HeldBeforeTitle;
        std::string m_DetonatorItemId;
        std::string m_DetonatorTitle;
        int m_ThrowTries = 0;
        int m_DetonateTries = 0;
        uint64_t m_ThrowVerifyAt = 0;
        uint64_t m_DetonateAt = 0;
        nlohmann::json m_ThrowResult;
        // Interaction steps (pickup / take_disguise / drag_body / dump_body).
        int m_InteractPhase = 0;
        int m_InteractTries = 0;
        int m_PromptChecks = 0;
        uint64_t m_PromptCheckAt = 0;
        uint64_t m_InteractAt = 0;
        bool m_DumpSeen = false; // m_bIsBeingDumped was observed during the G hold (dump animation started)
        uint64_t m_TargetEntity = 0;
        std::string m_OutfitBefore;
        SVector3 m_TargetPoint{};
        // Walk: crouch init + door assist.
        int m_CrouchInitDone = 0; // 0 = not started, 1 = done, 2 = waiting after first C tap, 3 = waiting after re-tap
        float m_CrouchHeightBefore = 0.0f;
        uint64_t m_CrouchAt = 0;
        bool m_CrouchActive = false;
        int m_DoorPhase = 0;
        int m_DoorTries = 0;
        bool m_DoorAttempted = false;
        uint64_t m_DoorAt = 0;
        SVector3 m_DoorPoint{};
        SVector3 m_LastDoorPoint{};
        bool m_HasLastDoor = false;
        uint64_t m_DoorCooldownUntil = 0; // do not press E again at the same door for a while (it may already be open)
        uint64_t m_NextStopCheck = 0;     // throttle for interaction-aware stop checks (stop_when)
        // Pathfinding waypoints for walk_xyz (computed on the game thread when the step starts).
        std::vector<SVector3> m_PathPoints;
        size_t m_PathIndex = 0;
        bool m_PathReady = false;
        int m_PathGenerationMs = 0;
        // Stealth walk bookkeeping (walk_xyz only).
        Pathfinding::StealthReport m_StealthReport;
        bool m_HasStealthReport = false;
        bool m_WasTrespassing = false;
        uint64_t m_NextStealthUpdate = 0;
        uint64_t m_WaitStartedAt = 0;
        uint64_t m_TotalWaitedMs = 0;
        uint64_t m_WaitCooldownUntil = 0;
        int m_StealthReplans = 0;
        int m_WaitEvents = 0;
        // Smooth turn controller state (per-frame).
        uint64_t m_LastTickAt = 0;
        float m_AccX = 0.0f;
        float m_AccY = 0.0f;
        float m_LastYaw = 0.0f;
        float m_LastPitch = 0.0f;
        bool m_HaveLastView = false;
        float m_CalibYawExpected = 0.0f;
        float m_CalibYawMeasured = 0.0f;
        float m_CalibPitchExpected = 0.0f;
        float m_CalibPitchMeasured = 0.0f;
        uint64_t m_CalibStartedAt = 0;
    };

    // -------------------------------------------------------------------------
    // Smooth camera turning
    // -------------------------------------------------------------------------
    // Instead of injecting one large mouse delta and waiting for the camera to settle,
    // the controllers below emit small mouse deltas every frame, proportional to the
    // remaining angular error (time-based exponential approach with a per-frame speed
    // cap). That produces a continuous, human-like camera turn and lets the player keep
    // walking while the view pans. Sensitivity (degrees per mouse count) is estimated
    // lazily every 250 ms from the rotation actually produced vs. the rotation expected
    // from the injected counts, so it self-calibrates for zoom/aim sensitivity.

    float FrameDeltaSeconds(StepState& p_State, const uint64_t p_Now) {
        float s_Dt = p_State.m_LastTickAt != 0 ? static_cast<float>(p_Now - p_State.m_LastTickAt) / 1000.0f : 0.011f;
        p_State.m_LastTickAt = p_Now;
        return ClampF(s_Dt, 0.001f, 0.08f);
    }

    void UpdateSmoothCalibration(StepState& p_State, const CameraView& p_Camera, const uint64_t p_Now) {
        if (!p_State.m_HaveLastView) {
            p_State.m_HaveLastView = true;
            p_State.m_LastYaw = p_Camera.YawDeg;
            p_State.m_LastPitch = p_Camera.PitchDeg;
            p_State.m_CalibStartedAt = p_Now;
            return;
        }
        p_State.m_CalibYawMeasured += WrapDeg(p_Camera.YawDeg - p_State.m_LastYaw);
        p_State.m_CalibPitchMeasured += p_Camera.PitchDeg - p_State.m_LastPitch;
        p_State.m_LastYaw = p_Camera.YawDeg;
        p_State.m_LastPitch = p_Camera.PitchDeg;

        if (p_Now - p_State.m_CalibStartedAt < 250) {
            return;
        }
        if (std::abs(p_State.m_CalibYawExpected) >= 2.5f) {
            const float s_Ratio = p_State.m_CalibYawMeasured / p_State.m_CalibYawExpected;
            if (s_Ratio > 0.35f && s_Ratio < 2.8f) {
                p_State.m_GainX = ClampF(p_State.m_GainX * (0.85f + 0.15f * s_Ratio), 0.02f, 0.25f);
            }
        }
        if (std::abs(p_State.m_CalibPitchExpected) >= 2.5f) {
            const float s_Ratio = p_State.m_CalibPitchMeasured / p_State.m_CalibPitchExpected;
            if (s_Ratio > 0.35f && s_Ratio < 2.8f) {
                p_State.m_GainY = ClampF(p_State.m_GainY * (0.85f + 0.15f * s_Ratio), 0.02f, 0.25f);
            }
        }
        p_State.m_CalibYawExpected = 0.0f;
        p_State.m_CalibYawMeasured = 0.0f;
        p_State.m_CalibPitchExpected = 0.0f;
        p_State.m_CalibPitchMeasured = 0.0f;
        p_State.m_CalibStartedAt = p_Now;
    }

    // Injects one smooth mouse step for the requested camera rotation (degrees, positive
    // = counter-clockwise yaw / upward pitch). Fractional mouse counts are accumulated so
    // slow pans still move in single-count increments instead of stalling.
    void InjectSmoothTurn(StepState& p_State, const float p_YawStepDeg, const float p_PitchStepDeg, const int p_MaxCounts) {
        const float s_InvGainX = 1.0f / (std::max)(p_State.m_GainX, 0.01f);
        const float s_InvGainY = 1.0f / (std::max)(p_State.m_GainY, 0.01f);
        // Positive mouse dx turns right (decreasing yaw); positive dy looks down (decreasing pitch).
        p_State.m_AccX += -p_YawStepDeg * s_InvGainX;
        p_State.m_AccY += -p_PitchStepDeg * s_InvGainY;
        int s_Dx = static_cast<int>(std::trunc(p_State.m_AccX));
        int s_Dy = static_cast<int>(std::trunc(p_State.m_AccY));
        p_State.m_AccX -= static_cast<float>(s_Dx);
        p_State.m_AccY -= static_cast<float>(s_Dy);
        s_Dx = (std::max)(-p_MaxCounts, (std::min)(p_MaxCounts, s_Dx));
        s_Dy = (std::max)(-p_MaxCounts, (std::min)(p_MaxCounts, s_Dy));
        if (s_Dx == 0 && std::abs(p_YawStepDeg) > 0.001f) {
            s_Dx = p_YawStepDeg > 0.0f ? -1 : 1;
            p_State.m_AccX = 0.0f;
        }
        if (s_Dy == 0 && std::abs(p_PitchStepDeg) > 0.001f) {
            s_Dy = p_PitchStepDeg > 0.0f ? -1 : 1;
            p_State.m_AccY = 0.0f;
        }
        if (s_Dx != 0 || s_Dy != 0) {
            InputTools::InjectMouseMoveRelative(s_Dx, s_Dy);
            p_State.m_CalibYawExpected += -static_cast<float>(s_Dx) * p_State.m_GainX;
            p_State.m_CalibPitchExpected += -static_cast<float>(s_Dy) * p_State.m_GainY;
        }
    }

    struct Job {
        uint64_t m_Id = 0;
        std::string m_Name;
        std::vector<Step> m_Steps;
        size_t m_Index = 0;
        std::string m_State = "idle";
        std::string m_Error;
        std::string m_Message;
        uint64_t m_StartedAt = 0;
        uint64_t m_FinishedAt = 0;
        std::vector<nlohmann::json> m_Results;
        StepState m_StateData;
        // hide_body drag watchdog: if the body is dropped while walking to the dump,
        // walk back to it, drag it again and continue (up to 3 recoveries).
        bool m_DragWatch = false;
        uint64_t m_DragActorId = 0;
        std::string m_DragActorName;
        int m_DragRecoveries = 0;
        int m_DragLostStreak = 0;
        uint64_t m_DragNextCheck = 0;
    };

    Job g_Job;
    uint64_t g_NextJobId = 1;

    float PartHeight(const std::string& p_Part) {
        if (p_Part == "feet" || p_Part == "foot") return 0.0f;
        if (p_Part == "center" || p_Part == "body") return 0.85f;
        if (p_Part == "torso" || p_Part == "chest") return 1.20f;
        if (p_Part == "head" || p_Part == "eyes" || p_Part == "face") return 1.62f;
        throw ToolArgs::Error("Unknown actor target 'part': '" + p_Part + "'. Use head, torso, center, or feet.");
    }

    TargetSpec ParseTarget(const nlohmann::json& p_Obj, const bool p_Required) {
        TargetSpec s_Target;
        const bool s_HasX = ToolArgs::Has(p_Obj, "x");
        const bool s_HasY = ToolArgs::Has(p_Obj, "y");
        const bool s_HasZ = ToolArgs::Has(p_Obj, "z");
        if (s_HasX || s_HasY || s_HasZ) {
            if (!(s_HasX && s_HasY && s_HasZ)) {
                throw ToolArgs::Error("Target coordinates require all of 'x', 'y', and 'z'.");
            }
            s_Target.m_Kind = 1;
            s_Target.m_Point = SVector3(
                static_cast<float>(ToolArgs::Number(p_Obj, "x", true)),
                static_cast<float>(ToolArgs::Number(p_Obj, "y", true)),
                static_cast<float>(ToolArgs::Number(p_Obj, "z", true))
            );
            return s_Target;
        }

        const bool s_HasId = ToolArgs::Has(p_Obj, "actor_id") || ToolArgs::Has(p_Obj, "id");
        const bool s_HasName = ToolArgs::Has(p_Obj, "actor_name") || ToolArgs::Has(p_Obj, "name");
        if (s_HasId && s_HasName) {
            throw ToolArgs::Error("Provide either an actor id or an actor name, not both.");
        }
        if (s_HasId) {
            s_Target.m_Kind = 2;
            s_Target.m_ActorId = ToolArgs::UInt64(p_Obj, ToolArgs::Has(p_Obj, "actor_id") ? "actor_id" : "id", true);
        }
        else if (s_HasName) {
            s_Target.m_Kind = 3;
            s_Target.m_ActorName = ToolArgs::String(p_Obj, ToolArgs::Has(p_Obj, "actor_name") ? "actor_name" : "name", true);
        }
        else {
            if (p_Required) {
                throw ToolArgs::Error("Missing aim target: provide x/y/z, actor_id, or actor_name.");
            }
            return s_Target;
        }
        s_Target.m_Part = ToolArgs::String(p_Obj, "part", false, "head");
        s_Target.m_HeightOffset = PartHeight(s_Target.m_Part);
        return s_Target;
    }

    Step ParseStep(const nlohmann::json& p_Obj, const char* p_DefaultType = nullptr) {
        if (!p_Obj.is_object()) {
            throw ToolArgs::Error("Each sequence step must be a JSON object.");
        }
        std::string s_Type = p_DefaultType != nullptr ? std::string(p_DefaultType) : ToolArgs::String(p_Obj, "type", true);
        std::transform(s_Type.begin(), s_Type.end(), s_Type.begin(), [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); });

        Step s_Step;
        if (s_Type == "key" || s_Type == "press_key") {
            s_Step.m_Type = StepType::Key;
            s_Step.m_Key = ToolArgs::String(p_Obj, "key", true);
            s_Step.m_Action = ToolArgs::String(p_Obj, "action", false, "press");
            s_Step.m_HoldMs = ToolArgs::ClampedInt(p_Obj, "hold_ms", 80, 0, 10000);
            if (s_Step.m_Action != "press" && s_Step.m_Action != "down" && s_Step.m_Action != "up") {
                throw ToolArgs::Error("Key step 'action' must be press, down, or up.");
            }
            return s_Step;
        }
        if (s_Type == "mousemove" || s_Type == "move_mouse") {
            s_Step.m_Type = StepType::MouseMove;
            if (ToolArgs::Has(p_Obj, "x") || ToolArgs::Has(p_Obj, "y")) {
                s_Step.m_HasAbsolute = true;
                s_Step.m_X = ToolArgs::Number(p_Obj, "x", false, 0.0);
                s_Step.m_Y = ToolArgs::Number(p_Obj, "y", false, 0.0);
            }
            else {
                s_Step.m_Dx = ToolArgs::Number(p_Obj, "dx", false, 0.0);
                s_Step.m_Dy = ToolArgs::Number(p_Obj, "dy", false, 0.0);
            }
            return s_Step;
        }
        if (s_Type == "mousebutton" || s_Type == "mouse_button") {
            s_Step.m_Type = StepType::MouseButton;
            s_Step.m_Button = ToolArgs::String(p_Obj, "button", false, "left");
            s_Step.m_Action = ToolArgs::String(p_Obj, "action", false, "click");
            s_Step.m_HoldMs = ToolArgs::ClampedInt(p_Obj, "hold_ms", 70, 0, 10000);
            s_Step.m_HasAbsolute = ToolArgs::Has(p_Obj, "x") && ToolArgs::Has(p_Obj, "y");
            if (s_Step.m_HasAbsolute) {
                s_Step.m_X = ToolArgs::Number(p_Obj, "x", true);
                s_Step.m_Y = ToolArgs::Number(p_Obj, "y", true);
            }
            if (s_Step.m_Action != "click" && s_Step.m_Action != "down" && s_Step.m_Action != "up") {
                throw ToolArgs::Error("Mouse button step 'action' must be click, down, or up.");
            }
            return s_Step;
        }
        if (s_Type == "mousewheel" || s_Type == "mouse_wheel") {
            s_Step.m_Type = StepType::MouseWheel;
            s_Step.m_WheelDelta = static_cast<int>(ToolArgs::ClampedInt(p_Obj, "delta", 120, -12000, 12000));
            return s_Step;
        }
        if (s_Type == "wait") {
            s_Step.m_Type = StepType::Wait;
            if (ToolArgs::Has(p_Obj, "ms")) {
                s_Step.m_WaitMs = ToolArgs::ClampedInt(p_Obj, "ms", 100, 0, 600000);
            }
            else {
                s_Step.m_WaitMs = ToolArgs::ClampedInt(p_Obj, "duration_ms", 100, 0, 600000);
            }
            return s_Step;
        }
        if (s_Type == "walk_to" || s_Type == "walk_xyz" || s_Type == "walk_to_xyz" || s_Type == "walk_to_pathfind") {
            const bool s_Pathfind = (s_Type != "walk_to");
            s_Step.m_Type = s_Pathfind ? StepType::WalkXyz : StepType::WalkTo;
            s_Step.m_UsePathfinding = s_Pathfind;
            s_Step.m_Tx = static_cast<float>(ToolArgs::Number(p_Obj, "x", true));
            s_Step.m_Ty = static_cast<float>(ToolArgs::Number(p_Obj, "y", true));
            s_Step.m_HasZ = s_Pathfind || ToolArgs::Has(p_Obj, "z");
            if (s_Step.m_HasZ) {
                s_Step.m_Tz = static_cast<float>(ToolArgs::Number(p_Obj, "z", true));
            }
            const double s_DefaultTolerance = s_Pathfind ? 0.55 : 0.6;
            s_Step.m_Tolerance = static_cast<float>(ClampF(static_cast<float>(ToolArgs::Number(p_Obj, "tolerance", false, s_DefaultTolerance)), 0.05f, 50.0f));
            s_Step.m_Run = ToolArgs::Bool(p_Obj, "run", false, false);
            s_Step.m_Crouch = ToolArgs::Bool(p_Obj, "crouch", false, false);
            s_Step.m_TeleportIfStuck = s_Pathfind ? false : ToolArgs::Bool(p_Obj, "teleport_if_stuck", false, false);
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", s_Pathfind ? 60000 : 30000, 100, 600000);
            if (ToolArgs::Has(p_Obj, "stop_when")) {
                std::string s_StopWhen = ToolArgs::String(p_Obj, "stop_when", false);
                std::transform(s_StopWhen.begin(), s_StopWhen.end(), s_StopWhen.begin(), [](const unsigned char p_C) { return static_cast<char>(std::tolower(p_C)); });
                if (s_StopWhen != "interaction_available" && s_StopWhen != "pickup_available") {
                    throw ToolArgs::Error("stop_when must be 'interaction_available' or 'pickup_available'.");
                }
                s_Step.m_StopWhen = s_StopWhen;
            }
            if (ToolArgs::Has(p_Obj, "stop_when_target_id")) {
                s_Step.m_StopTargetId = p_Obj["stop_when_target_id"].is_string()
                    ? p_Obj["stop_when_target_id"].get<std::string>()
                    : std::to_string(ToolArgs::UInt64(p_Obj, "stop_when_target_id", true));
            }
            if (s_Pathfind) {
                s_Step.m_Stealth = ToolArgs::Bool(p_Obj, "stealth", false, true);
                s_Step.m_AvoidTrespass = ToolArgs::Bool(p_Obj, "avoid_trespass", false, true);
                if (ToolArgs::Has(p_Obj, "allow_trespass")) {
                    s_Step.m_AvoidTrespass = !ToolArgs::Bool(p_Obj, "allow_trespass", true, false);
                }
                s_Step.m_WaitIfExposed = ToolArgs::Bool(p_Obj, "wait_if_exposed", false, true);
                s_Step.m_LineOfSight = ToolArgs::Bool(p_Obj, "line_of_sight", false, true);
                s_Step.m_OpenDoors = ToolArgs::Bool(p_Obj, "open_doors", false, true);
            }
            return s_Step;
        }
        if (s_Type == "pickup" || s_Type == "pick_up" || s_Type == "pick_up_item") {
            s_Step.m_Type = StepType::PickUp;
            if (ToolArgs::Has(p_Obj, "item_id")) {
                s_Step.m_InteractId = p_Obj["item_id"].is_string() ? p_Obj["item_id"].get<std::string>() : std::to_string(ToolArgs::UInt64(p_Obj, "item_id", true));
            }
            for (const char* s_Key : { "query", "item", "title", "name" }) {
                if (ToolArgs::Has(p_Obj, s_Key)) {
                    s_Step.m_InteractQuery = ToolArgs::String(p_Obj, s_Key, true);
                    break;
                }
            }
            if (s_Step.m_InteractId.empty() && s_Step.m_InteractQuery.empty()) {
                throw ToolArgs::Error("pickup requires 'item_id' (entity id from list_items) or 'query' (item title substring).");
            }
            s_Step.m_Reach = static_cast<float>(ClampF(static_cast<float>(ToolArgs::Number(p_Obj, "reach", false, 3.0)), 0.5f, 10.0f));
            s_Step.m_MaxTries = static_cast<int>(ToolArgs::ClampedInt(p_Obj, "max_tries", 4, 1, 12));
            s_Step.m_VerifyPrompt = ToolArgs::Bool(p_Obj, "verify_prompt", false, true);
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", 15000, 100, 120000);
            return s_Step;
        }
        if (s_Type == "take_disguise" || s_Type == "drag_body" || s_Type == "dump_body") {
            s_Step.m_Type = s_Type == "take_disguise" ? StepType::TakeDisguise : (s_Type == "drag_body" ? StepType::DragBody : StepType::DumpBody);
            const bool s_HasId = ToolArgs::Has(p_Obj, "actor_id") || ToolArgs::Has(p_Obj, "id");
            const bool s_HasName = ToolArgs::Has(p_Obj, "actor_name") || ToolArgs::Has(p_Obj, "name");
            if (s_HasId) {
                s_Step.m_InteractId = std::to_string(ToolArgs::UInt64(p_Obj, ToolArgs::Has(p_Obj, "actor_id") ? "actor_id" : "id", true));
            }
            else if (s_HasName) {
                s_Step.m_InteractQuery = ToolArgs::String(p_Obj, ToolArgs::Has(p_Obj, "actor_name") ? "actor_name" : "name", true);
            }
            else {
                throw ToolArgs::Error(std::string(s_Type) + " requires 'actor_id' or 'actor_name' of a subdued/dead actor.");
            }
            s_Step.m_Reach = static_cast<float>(ClampF(static_cast<float>(ToolArgs::Number(p_Obj, "reach", false, 3.0)), 0.5f, 10.0f));
            s_Step.m_MaxTries = static_cast<int>(ToolArgs::ClampedInt(p_Obj, "max_tries", 4, 1, 12));
            const int64_t s_DefaultTimeout = s_Step.m_Type == StepType::DragBody ? 16000 : (s_Step.m_Type == StepType::DumpBody ? 45000 : 18000);
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", s_DefaultTimeout, 100, 120000);
            if (s_Step.m_Type == StepType::DumpBody) {
                s_Step.m_Tx = static_cast<float>(ToolArgs::Number(p_Obj, "x", true));
                s_Step.m_Ty = static_cast<float>(ToolArgs::Number(p_Obj, "y", true));
                s_Step.m_Tz = static_cast<float>(ToolArgs::Number(p_Obj, "z", true));
            }
            return s_Step;
        }
        if (s_Type == "aim_at") {
            s_Step.m_Type = StepType::AimAt;
            s_Step.m_Target = ParseTarget(p_Obj, true);
            s_Step.m_ToleranceDeg = static_cast<float>(ClampF(static_cast<float>(ToolArgs::Number(p_Obj, "tolerance_deg", false, 0.7)), 0.05f, 15.0f));
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", 5000, 100, 120000);
            return s_Step;
        }
        if (s_Type == "follow_actor") {
            s_Step.m_Type = StepType::FollowActor;
            s_Step.m_Target = ParseTarget(p_Obj, true);
            s_Step.m_FollowDistance = static_cast<float>(ToolArgs::Number(p_Obj, "distance", false, 4.0));
            if (!(s_Step.m_FollowDistance >= 0.5f && s_Step.m_FollowDistance <= 40.0f)) {
                throw ToolArgs::Error("Argument 'distance' must be between 0.5 and 40 metres.");
            }
            s_Step.m_Run = ToolArgs::Bool(p_Obj, "run", false, false);
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", 20000, 100, 600000);
            return s_Step;
        }
        if (s_Type == "shoot") {
            s_Step.m_Type = StepType::Shoot;
            s_Step.m_Target = ParseTarget(p_Obj, false);
            s_Step.m_UseAim = ToolArgs::Bool(p_Obj, "use_aim", false, true);
            s_Step.m_Rounds = static_cast<int>(ToolArgs::ClampedInt(p_Obj, "rounds", 1, 1, 100));
            s_Step.m_HoldMs = ToolArgs::ClampedInt(p_Obj, "hold_ms", 70, 10, 5000);
            s_Step.m_GapMs = ToolArgs::ClampedInt(p_Obj, "gap_ms", 160, 0, 5000);
            s_Step.m_AimSettleMs = ToolArgs::ClampedInt(p_Obj, "aim_ms", 250, 0, 5000);
            s_Step.m_ToleranceDeg = static_cast<float>(ClampF(static_cast<float>(ToolArgs::Number(p_Obj, "tolerance_deg", false, 0.8)), 0.05f, 15.0f));
            // Per round: trigger hold + gap + shot verification window; plus generous time for
            // auto-reloads (one magazine per 7 rounds on a pistol) and initial auto-draw/aim.
            const int64_t s_DefaultTimeout =
                6000 + (s_Step.m_Target.IsSet() ? 5000 : 0) +
                s_Step.m_Rounds * (s_Step.m_HoldMs + s_Step.m_GapMs + 1000) +
                ((s_Step.m_Rounds + 6) / 7) * 3500;
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", s_DefaultTimeout, 100, 600000);
            return s_Step;
        }
        if (s_Type == "throw_item" || s_Type == "throw") {
            s_Step.m_Type = StepType::ThrowItem;
            for (const char* s_Key : { "query", "item", "title" }) {
                if (ToolArgs::Has(p_Obj, s_Key)) {
                    s_Step.m_ItemQuery = ToolArgs::String(p_Obj, s_Key, true);
                    break;
                }
            }
            s_Step.m_Target = ParseTarget(p_Obj, false);
            s_Step.m_ToleranceDeg = static_cast<float>(ClampF(static_cast<float>(ToolArgs::Number(p_Obj, "tolerance_deg", false, 1.5)), 0.05f, 15.0f));
            s_Step.m_AimSettleMs = ToolArgs::ClampedInt(p_Obj, "aim_ms", 500, 0, 5000);
            s_Step.m_HoldMs = ToolArgs::ClampedInt(p_Obj, "hold_ms", 120, 20, 3000);
            s_Step.m_MaxTries = static_cast<int>(ToolArgs::ClampedInt(p_Obj, "max_tries", 2, 1, 5));
            s_Step.m_Detonate = ToolArgs::Bool(p_Obj, "detonate", false, false);
            s_Step.m_DetonateDelayMs = ToolArgs::ClampedInt(p_Obj, "detonate_delay_ms", 1200, 0, 30000);
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", 15000, 100, 180000);
            return s_Step;
        }
        if (s_Type == "equip_item") {
            s_Step.m_Type = StepType::EquipItem;
            if (ToolArgs::Has(p_Obj, "query")) {
                s_Step.m_ItemQuery = ToolArgs::String(p_Obj, "query", true);
            }
            else if (ToolArgs::Has(p_Obj, "item")) {
                s_Step.m_ItemQuery = ToolArgs::String(p_Obj, "item", true);
            }
            else if (ToolArgs::Has(p_Obj, "title")) {
                s_Step.m_ItemQuery = ToolArgs::String(p_Obj, "title", true);
            }
            s_Step.m_MatchFirearm = ToolArgs::Bool(p_Obj, "firearm", false, false);
            if (s_Step.m_ItemQuery.empty() && !s_Step.m_MatchFirearm) {
                throw ToolArgs::Error("equip_item requires 'query' (item title/item id substring) or 'firearm': true to equip any firearm.");
            }
            s_Step.m_MaxCycles = static_cast<int>(ToolArgs::ClampedInt(p_Obj, "max_cycles", 12, 1, 24));
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", static_cast<int64_t>(s_Step.m_MaxCycles) * 3000 + 6000, 100, 180000);
            return s_Step;
        }
        throw ToolArgs::Error("Unknown sequence step type: '" + s_Type + "'. Supported: key, mousemove, mousebutton, mousewheel, wait, walk_to, walk_xyz, aim_at, shoot, throw_item, equip_item, pickup, take_disguise, drag_body, dump_body, follow_actor.");
    }

    ZActor* FindActorById(const uint64_t p_Id) {
        if (!Globals::ActorManager) {
            return nullptr;
        }
        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (!s_Actor) continue;
            ZEntityRef s_Ref;
            s_Actor->GetID(s_Ref);
            if (s_Ref && s_Ref->GetType() && s_Ref->GetType()->m_nEntityID == p_Id) {
                return s_Actor;
            }
        }
        return nullptr;
    }

    ZActor* FindActorByName(const std::string& p_Name) {
        if (!Globals::ActorManager) {
            return nullptr;
        }
        auto s_Lower = [](std::string p_Value) {
            std::transform(p_Value.begin(), p_Value.end(), p_Value.begin(), [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); });
            return p_Value;
        };
        const std::string s_Wanted = s_Lower(p_Name);
        ZActor* s_Partial = nullptr;
        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (!s_Actor) continue;
            const std::string s_ActorName = std::string(s_Actor->m_sActorName.c_str(), s_Actor->m_sActorName.size());
            const std::string s_LowerName = s_Lower(s_ActorName);
            if (s_LowerName == s_Wanted) {
                return s_Actor;
            }
            if (s_Partial == nullptr && s_LowerName.find(s_Wanted) != std::string::npos) {
                s_Partial = s_Actor;
            }
        }
        return s_Partial;
    }

    bool ResolveTarget(const TargetSpec& p_Target, SVector3& p_Point) {
        if (p_Target.m_Kind == 1) {
            p_Point = p_Target.m_Point;
            return true;
        }
        ZActor* s_Actor = p_Target.m_Kind == 2 ? FindActorById(p_Target.m_ActorId) : FindActorByName(p_Target.m_ActorName);
        if (!s_Actor) {
            return false;
        }
        ZEntityRef s_ActorRef;
        s_Actor->GetID(s_ActorRef);
        if (!s_ActorRef) {
            return false;
        }
        ZSpatialEntity* s_Spatial = s_ActorRef.QueryInterface<ZSpatialEntity>();
        if (!s_Spatial) {
            return false;
        }
        const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
        p_Point = SVector3(s_Matrix.Trans.x, s_Matrix.Trans.y, s_Matrix.Trans.z + p_Target.m_HeightOffset);
        return true;
    }

    bool GetPlayerSpatial(ZSpatialEntity*& p_Spatial, SVector3& p_Position) {
        auto s_Local = SDK()->GetLocalPlayer();
        if (!s_Local || !s_Local.m_pInterfaceRef) {
            return false;
        }
        p_Spatial = s_Local.m_entityRef.QueryInterface<ZSpatialEntity>();
        if (!p_Spatial) {
            return false;
        }
        const SMatrix s_Matrix = p_Spatial->GetObjectToWorldMatrix();
        p_Position = SVector3(s_Matrix.Trans.x, s_Matrix.Trans.y, s_Matrix.Trans.z);
        return true;
    }

    bool TeleportPlayerRaw(const SVector3& p_Target) {
        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_Pos{};
        if (!GetPlayerSpatial(s_Spatial, s_Pos)) {
            return false;
        }
        SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
        s_Matrix.Trans.x = p_Target.x;
        s_Matrix.Trans.y = p_Target.y;
        s_Matrix.Trans.z = p_Target.z;
        s_Spatial->SetObjectToWorldMatrixFromEditor(s_Matrix);
        return true;
    }

    bool IsPaused() {
        return Globals::GameTimeManager && Globals::GameTimeManager->m_bPaused;
    }

    std::string PausedMessage(const char* p_Blocked) {
        return std::string("The game is paused (usually a tutorial popup, pause menu or dialog is open), so ") + p_Blocked +
            ". Dismiss popups with Enter (or Esc for menus), or take a screenshot to see what is open, then retry. Only call set_paused(false) if you paused the game yourself with set_paused(true).";
    }

    void ReleaseMoveKeys(StepState& p_State) {
        if (p_State.m_WDown) {
            InputTools::InjectKey("w", false);
            p_State.m_WDown = false;
        }
        if (p_State.m_ShiftDown) {
            InputTools::InjectKey("shift", false);
            p_State.m_ShiftDown = false;
        }
        if (p_State.m_StrafeDown) {
            InputTools::InjectKey(p_State.m_StrafeDir > 0 ? "d" : "a", false);
            p_State.m_StrafeDown = false;
        }
        if (p_State.m_BackDown) {
            InputTools::InjectKey("s", false);
            p_State.m_BackDown = false;
        }
    }

    void ReleaseShootButtons(StepState& p_State) {
        if (p_State.m_LmbDown) {
            InputTools::InjectMouseButton("left", false);
            p_State.m_LmbDown = false;
        }
        if (p_State.m_RmbDown) {
            InputTools::InjectMouseButton("right", false);
            p_State.m_RmbDown = false;
        }
    }

    struct TickResult {
        bool m_Done = false;
        bool m_Failed = false;
        std::string m_Error;
        nlohmann::json m_Result;
    };

    TickResult Fail(const std::string& p_Error) {
        TickResult s_Result;
        s_Result.m_Failed = true;
        s_Result.m_Error = p_Error;
        return s_Result;
    }

    TickResult Done(const nlohmann::json& p_Result = nlohmann::json::object()) {
        TickResult s_Result;
        s_Result.m_Done = true;
        s_Result.m_Result = p_Result;
        return s_Result;
    }

    TickResult Running() {
        return {};
    }

    struct AimStepResult {
        bool m_Done = false;
        bool m_Failed = false;
        std::string m_Error;
        float m_YawError = 0.0f;
        float m_PitchError = 0.0f;
    };

    AimStepResult AimControllerTick(StepState& p_State, const SVector3& p_Target, const float p_ToleranceDeg, const uint64_t p_Now) {
        AimStepResult s_Result;
        CameraView s_Camera;
        if (!GetCameraView(s_Camera)) {
            s_Result.m_Failed = true;
            s_Result.m_Error = "No active camera is available.";
            return s_Result;
        }
        const float s_Dt = FrameDeltaSeconds(p_State, p_Now);
        UpdateSmoothCalibration(p_State, s_Camera, p_Now);

        SVector3 s_Direction = p_Target - s_Camera.Position;
        const float s_Distance = s_Direction.Length();
        if (!(s_Distance > 0.05f)) {
            s_Result.m_Failed = true;
            s_Result.m_Error = "Aim target is too close to the camera.";
            return s_Result;
        }
        s_Direction = s_Direction / s_Distance;

        const float s_DesiredYaw = std::atan2f(s_Direction.y, s_Direction.x) * c_Rad2Deg;
        const float s_DesiredPitch = std::asinf(ClampF(s_Direction.z, -1.0f, 1.0f)) * c_Rad2Deg;
        const float s_YawError = WrapDeg(s_DesiredYaw - s_Camera.YawDeg);
        const float s_PitchError = s_DesiredPitch - s_Camera.PitchDeg;
        s_Result.m_YawError = s_YawError;
        s_Result.m_PitchError = s_PitchError;

        if (std::abs(s_YawError) <= p_ToleranceDeg && std::abs(s_PitchError) <= p_ToleranceDeg) {
            p_State.m_AccX = 0.0f;
            p_State.m_AccY = 0.0f;
            s_Result.m_Done = true;
            return s_Result;
        }

        // Smooth per-frame exponential approach: each frame turn a fraction
        // (1 - e^(-dt/tau)) of the remaining error, capped at 400 deg/s. The camera
        // pans continuously instead of making one big jump and waiting to settle.
        constexpr float s_Tau = 0.055f;
        constexpr float s_MaxSpeedDegPerSec = 400.0f;
        const float s_Alpha = 1.0f - std::exp(-s_Dt / s_Tau);
        const float s_MaxStep = s_MaxSpeedDegPerSec * s_Dt;
        const float s_YawStep = ClampF(s_YawError * s_Alpha, -s_MaxStep, s_MaxStep);
        const float s_PitchStep = ClampF(s_PitchError * s_Alpha, -s_MaxStep, s_MaxStep);
        InjectSmoothTurn(p_State, s_YawStep, s_PitchStep, 48);
        return s_Result;
    }

    Pathfinding::StealthOptions MakeStealthOptions(const Step& p_Step, const std::string& p_OutfitKey) {
        Pathfinding::StealthOptions s_Options;
        s_Options.m_Enabled = p_Step.m_UsePathfinding && p_Step.m_Stealth;
        s_Options.m_AvoidTrespass = p_Step.m_UsePathfinding && p_Step.m_AvoidTrespass;
        s_Options.m_LineOfSight = p_Step.m_LineOfSight;
        s_Options.m_OutfitKey = p_OutfitKey;
        s_Options.m_ExposureScale = 1.0f;
        s_Options.m_AvoidPoints = p_Step.m_BlockedPoints;
        s_Options.m_AvoidRadius = 1.0f;
        return s_Options;
    }

    nlohmann::json StealthReportJson(const StepState& p_State, const bool p_Enabled, const bool p_AvoidTrespass) {
        const Pathfinding::StealthReport& s_Report = p_State.m_StealthReport;
        nlohmann::json s_Json = {
            { "enabled", p_Enabled },
            { "avoid_trespass", p_AvoidTrespass },
            { "line_of_sight", s_Report.m_LineOfSight },
            { "los_raycasts", s_Report.m_LosRaycasts },
            { "los_blocked", s_Report.m_LosBlocked },
            { "risk_level", s_Report.m_RiskLevel },
            { "exposed_waypoints", s_Report.m_ExposedWaypoints },
            { "exposure_score", s_Report.m_ExposureScore },
            { "max_node_risk", s_Report.m_MaxNodeRisk },
            { "observers_considered", s_Report.m_ObserversConsidered },
            { "path_length", s_Report.m_PathLength },
            { "added_cost", s_Report.m_AddedCost },
            { "plain_path_length", s_Report.m_PlainPathLength },
            { "detour_distance", s_Report.m_DetourDistance },
            { "detour_ratio", s_Report.m_DetourRatio },
            { "avoided_trespass_edges", s_Report.m_AvoidedTrespassEdges },
            { "avoided_stuck_nodes", s_Report.m_AvoidedStuckNodes },
            { "known_legal_nodes", s_Report.m_KnownLegalNodes },
            { "known_restricted_nodes", s_Report.m_KnownRestrictedNodes },
            { "trespass_source", s_Report.m_TrespassSource },
            { "trespass_exact", s_Report.m_TrespassExact },
            { "waited_for_clear_ms", p_State.m_TotalWaitedMs },
            { "wait_events", p_State.m_WaitEvents },
            { "replans", p_State.m_StealthReplans }
        };
        if (!s_Report.m_TopObserver.empty()) {
            s_Json["top_observer"] = s_Report.m_TopObserver;
            s_Json["top_observer_risk"] = s_Report.m_TopObserverRisk;
        }
        if (s_Report.m_HasBlockedNodePos) {
            s_Json["blocked_node_position"] = { { "x", s_Report.m_BlockedNodePos.x }, { "y", s_Report.m_BlockedNodePos.y }, { "z", s_Report.m_BlockedNodePos.z } };
        }
        if (!s_Report.m_Warnings.empty()) {
            s_Json["warnings"] = s_Report.m_Warnings;
        }
        return s_Json;
    }

    // Helpers defined with the interaction steps below; used by TickWalk as well.
    bool IsPlayerCrouched();
    float Distance3DF(const SVector3& p_A, const SVector3& p_B);

    // Interaction/aiming steps often leave the camera tilted steeply down at the floor
    // (items on counters, bodies, door handles). Before a step finishes, nudge the mouse
    // up once if the pitch is very low so the next screenshot / decision is usable.
    void NudgeCameraPitchUpIfNeeded(StepState& p_State, const float p_MinPitchDeg = -25.0f, const float p_TargetPitchDeg = -8.0f) {
        CameraView s_Camera;
        if (!GetCameraView(s_Camera)) {
            return;
        }
        if (s_Camera.PitchDeg >= p_MinPitchDeg) {
            return;
        }
        const float s_ErrorUp = p_TargetPitchDeg - s_Camera.PitchDeg; // positive = look up
        const float s_Gain = (std::max)(p_State.m_GainY, 0.01f);
        int s_Dy = static_cast<int>(-s_ErrorUp / s_Gain);
        s_Dy = (std::max)(-900, (std::min)(900, s_Dy));
        if (s_Dy != 0) {
            InputTools::InjectMouseMoveRelative(0, s_Dy);
        }
    }

    TickResult TickWalk(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 1;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            ZSpatialEntity* s_Spatial = nullptr;
            SVector3 s_Pos{};
            if (!GetPlayerSpatial(s_Spatial, s_Pos)) {
                return Fail("No local player is available right now.");
            }
            p_State.m_AnchorPos = s_Pos;
            p_State.m_AnchorAt = p_Now;
            p_State.m_NextStuckCheck = p_Now + 1200;
            p_State.m_BestDist = 1e9f;
            p_State.m_BestAt = p_Now;
            p_State.m_BestPathIndex = -1;
            p_State.m_ApproachAt = 0;
            p_State.m_ApproachBestDist = 1e9f;
            p_State.m_ApproachBestAt = p_Now;
        }

        if (IsPaused()) {
            return Fail(PausedMessage("walking cannot start right now"));
        }

        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_Position{};
        if (!GetPlayerSpatial(s_Spatial, s_Position)) {
            return Fail("No local player is available right now.");
        }

        // Interaction-aware stop: end the walk as soon as the desired prompt is available
        // in front of the player instead of walking to the exact coordinates and timing out
        // (e.g. F PICK UP shows up ~1.3 m before the item centre).
        if (!p_Step.m_StopWhen.empty() && p_Now >= p_State.m_NextStopCheck) {
            p_State.m_NextStopCheck = p_Now + 150;
            const double s_MaxPromptDist = p_Step.m_StopWhen == "pickup_available" ? 1.55 : 2.0;
            const nlohmann::json s_Prompts = GameplayTools::GetInteractionPromptJson(s_MaxPromptDist, 10, true);
            const nlohmann::json* s_FoundPrompt = nullptr;
            if (s_Prompts.contains("prompts") && s_Prompts["prompts"].is_array()) {
                for (const auto& s_P : s_Prompts["prompts"]) {
                    if (!s_P.value("in_front", false) || s_P.value("distance", 99.0) > s_MaxPromptDist) {
                        continue;
                    }
                    const std::string s_Kind = s_P.value("kind", std::string());
                    const std::string s_Prompt = s_P.value("prompt", std::string());
                    if (p_Step.m_StopWhen == "pickup_available") {
                        if (s_Kind != "item" || s_Prompt != "Pick up") {
                            continue;
                        }
                        if (!p_Step.m_StopTargetId.empty() && s_P.value("id", std::string()) != p_Step.m_StopTargetId) {
                            continue;
                        }
                        s_FoundPrompt = &s_P;
                        break;
                    }
                    if (p_Step.m_StopWhen == "interaction_available") {
                        if (s_Prompt.empty() || s_Prompt == "Subdue") {
                            continue;
                        }
                        s_FoundPrompt = &s_P;
                        break;
                    }
                }
            }
            if (s_FoundPrompt != nullptr) {
                const float s_DistXY = std::hypot(p_Step.m_Tx - s_Position.x, p_Step.m_Ty - s_Position.y);
                if (s_DistXY > p_Step.m_Tolerance) {
                    ReleaseMoveKeys(p_State);
                    return Done({
                        { "reached", false },
                        { "stopped_because", p_Step.m_StopWhen },
                        { "prompt", *s_FoundPrompt },
                        { "position", VecJson(s_Position) },
                        { "distance_to_target_xy", s_DistXY },
                        { "teleported", false },
                        { "stuck_attempts", p_State.m_StuckTries }
                    });
                }
            }
        }

        // ----- Pathfinding walk (walk_xyz): follow reasoning-grid waypoints -----
        SVector3 s_SteerTarget(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_Tz);
        bool s_IsFinalTarget = true;
        if (p_Step.m_UsePathfinding) {
            if (!p_State.m_PathReady) {
                std::vector<SVector3> s_Path;
                std::string s_PathError;
                Pathfinding::StealthReport s_Report;
                const uint64_t s_PathStart = GetTickCount64();
                const Pathfinding::StealthOptions s_Options = MakeStealthOptions(p_Step, GameplayTools::GetPlayerOutfitKey());
                if (!Pathfinding::FindPath(s_Position, SVector3(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_Tz), s_Path, &s_PathError, &s_Options, &s_Report)) {
                    if (!p_Step.m_BlockedPoints.empty()) {
                        // Blocked waypoint avoidance left no route -> retry without it.
                        p_Step.m_BlockedPoints.clear();
                        const Pathfinding::StealthOptions s_FallbackOptions = MakeStealthOptions(p_Step, GameplayTools::GetPlayerOutfitKey());
                        if (!Pathfinding::FindPath(s_Position, SVector3(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_Tz), s_Path, &s_PathError, &s_FallbackOptions, &s_Report)) {
                            return Fail("Pathfinding failed: " + s_PathError);
                        }
                    }
                    else {
                        return Fail("Pathfinding failed: " + s_PathError);
                    }
                }
                p_State.m_PathPoints = std::move(s_Path);
                p_State.m_PathIndex = 0;
                p_State.m_PathReady = true;
                p_State.m_PathGenerationMs = static_cast<int>(GetTickCount64() - s_PathStart);
                p_State.m_StealthReport = s_Report;
                p_State.m_HasStealthReport = true;
                p_State.m_WasTrespassing = GameplayTools::IsPlayerTrespassingNow();
                p_State.m_NextStealthUpdate = p_Now + 800;
                p_State.m_WaitStartedAt = 0;
                p_State.m_TotalWaitedMs = 0;
                p_State.m_WaitCooldownUntil = 0;
                p_State.m_StealthReplans = 0;
                p_State.m_WaitEvents = 0;
                // Restart the stuck timer from the moment the path is ready.
                p_State.m_AnchorPos = s_Position;
                p_State.m_AnchorAt = p_Now;
                p_State.m_NextStuckCheck = p_Now + 1200;
                p_State.m_BestDist = 1e9f;
                p_State.m_BestAt = p_Now;
                p_State.m_BestPathIndex = -1;
                p_State.m_ApproachAt = 0;
                p_State.m_ApproachBestDist = 1e9f;
                p_State.m_ApproachBestAt = p_Now;
            }

            // Periodic stealth update: learn trespass labels from the live flag, stop if we
            // just crossed into a restricted area, and re-plan when actor movement makes a
            // safer route available (or changes the first waypoint).
            if (p_State.m_NextStealthUpdate != 0 && p_Now >= p_State.m_NextStealthUpdate) {
                p_State.m_NextStealthUpdate = p_Now + 800;
                const std::string s_OutfitKey = GameplayTools::GetPlayerOutfitKey();
                const bool s_RestrictedNow = GameplayTools::IsPlayerTrespassingNow();
                Pathfinding::LearnTrespassAt(s_Position, s_RestrictedNow, s_OutfitKey, 2.5f);
                if (p_Step.m_AvoidTrespass) {
                    if (p_State.m_WasTrespassing && !s_RestrictedNow) {
                        p_State.m_WasTrespassing = false;
                    }
                    else if (!p_State.m_WasTrespassing && s_RestrictedNow) {
                        ReleaseMoveKeys(p_State);
                        const Pathfinding::TrespassSummary s_Trespass = Pathfinding::GetTrespassSummary(s_OutfitKey);
                        return Fail(
                            "Trespassing detected at (" + std::to_string(s_Position.x) + ", " + std::to_string(s_Position.y) + ", " + std::to_string(s_Position.z) +
                            ") while walking: your current outfit is not allowed here. The nearby nav nodes were just marked as restricted for this outfit (" +
                            std::to_string(s_Trespass.m_KnownRestrictedNodes) +
                            " known restricted node(s)); future plan_path/walk_to_xyz calls will route around them. Change into a suitable disguise (get_area_intel / list_outfits), " +
                            "retreat to a legal area, or pass allow_trespass=true (avoid_trespass=false) to go through anyway."
                        );
                    }
                }
                if (p_Step.m_Stealth || p_Step.m_AvoidTrespass) {
                    std::vector<SVector3> s_NewPath;
                    std::string s_NewError;
                    Pathfinding::StealthReport s_NewReport;
                    const Pathfinding::StealthOptions s_Options = MakeStealthOptions(p_Step, s_OutfitKey);
                    const uint64_t s_PlanStart = GetTickCount64();
                    if (Pathfinding::FindPath(s_Position, SVector3(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_Tz), s_NewPath, &s_NewError, &s_Options, &s_NewReport)) {
                        const SVector3 s_OldFirst = p_State.m_PathIndex < p_State.m_PathPoints.size()
                            ? p_State.m_PathPoints[p_State.m_PathIndex] : SVector3(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_Tz);
                        const SVector3 s_NewFirst = s_NewPath.empty()
                            ? SVector3(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_Tz) : s_NewPath.front();
                        const float s_FirstDelta = std::hypot(s_OldFirst.x - s_NewFirst.x, s_OldFirst.y - s_NewFirst.y);
                        const bool s_FirstChanged = s_FirstDelta > 0.75f || std::abs(s_OldFirst.z - s_NewFirst.z) > 1.0f;
                        // Hysteresis: only swap paths when the new one is clearly safer (so small
                        // actor movements / tie-breaking do not make the walk oscillate between
                        // two equally good routes), or when our next step is currently watched
                        // and the new route starts somewhere meaningfully less exposed.
                        const bool s_NewMeaningfullySafer =
                            s_NewReport.m_ExposedWaypoints + 1 < p_State.m_StealthReport.m_ExposedWaypoints ||
                            (s_NewReport.m_ExposedWaypoints <= p_State.m_StealthReport.m_ExposedWaypoints &&
                                s_NewReport.m_ExposureScore + 6.0f < p_State.m_StealthReport.m_ExposureScore);
                        const float s_OldNextRisk = Pathfinding::EvaluateExposure(s_OldFirst, s_OutfitKey).m_Risk;
                        const float s_NewNextRisk = Pathfinding::EvaluateExposure(s_NewFirst, s_OutfitKey).m_Risk;
                        const bool s_EscapeDanger = s_OldNextRisk >= 4.0f && s_NewNextRisk + 1.5f < s_OldNextRisk;
                        if (s_FirstChanged && (s_NewMeaningfullySafer || s_EscapeDanger)) {
                            p_State.m_PathPoints = std::move(s_NewPath);
                            p_State.m_PathIndex = 0;
                            p_State.m_PathReady = true;
                            p_State.m_PathGenerationMs = static_cast<int>(GetTickCount64() - s_PlanStart);
                            p_State.m_StealthReport = s_NewReport;
                            p_State.m_HasStealthReport = true;
                            ++p_State.m_StealthReplans;
                            p_State.m_WaitStartedAt = 0;
                            p_State.m_AnchorPos = s_Position;
                            p_State.m_AnchorAt = p_Now;
                            p_State.m_NextStuckCheck = p_Now + 1200;
                            p_State.m_BestDist = 1e9f;
                            p_State.m_BestAt = p_Now;
                            p_State.m_BestPathIndex = -1;
                            p_State.m_ApproachAt = 0;
                            p_State.m_ApproachBestDist = 1e9f;
                            p_State.m_ApproachBestAt = p_Now;
                        }
                    }
                }
            }

            // Advance past intermediate waypoints once we are close to them OR once they
            // are behind us relative to the direction of travel (so skipped/smoothed corners
            // never cause orbiting around an unticked waypoint).
            const float s_AdvanceRadius = (std::max)(0.55f, p_Step.m_Tolerance * 1.1f);
            while (p_State.m_PathIndex + 1 < p_State.m_PathPoints.size()) {
                const SVector3& s_Waypoint = p_State.m_PathPoints[p_State.m_PathIndex];
                const SVector3& s_Next = p_State.m_PathPoints[p_State.m_PathIndex + 1];
                const float s_Wx = s_Waypoint.x - s_Position.x;
                const float s_Wy = s_Waypoint.y - s_Position.y;
                const float s_WDist = std::sqrt(s_Wx * s_Wx + s_Wy * s_Wy);
                const bool s_SameFloor = std::abs(s_Waypoint.z - s_Position.z) <= 1.5f;
                bool s_Passed = s_SameFloor && s_WDist <= s_AdvanceRadius;
                if (!s_Passed && s_SameFloor && s_WDist > 0.01f) {
                    const float s_Nx = s_Next.x - s_Waypoint.x;
                    const float s_Ny = s_Next.y - s_Waypoint.y;
                    const float s_NLen = std::sqrt(s_Nx * s_Nx + s_Ny * s_Ny);
                    if (s_NLen > 0.01f) {
                        const float s_Dot = (s_Wx * s_Nx + s_Wy * s_Ny) / (s_WDist * s_NLen);
                        s_Passed = s_Dot < -0.25f;
                    }
                }
                if (s_Passed) {
                    ++p_State.m_PathIndex;
                }
                else {
                    break;
                }
            }
            // Finishing near the final path point counts as reached even if some intermediate
            // node was skipped without being touched.
            {
                const SVector3& s_Last = p_State.m_PathPoints.back();
                const float s_LastH = std::hypot(s_Last.x - s_Position.x, s_Last.y - s_Position.y);
                if (s_LastH <= p_Step.m_Tolerance && std::abs(s_Last.z - s_Position.z) <= 1.5f) {
                    p_State.m_PathIndex = p_State.m_PathPoints.size() - 1;
                }
            }
            // Look ahead along the path (up to ~2.5-3.2 m) so corners are rounded in a
            // single smooth arc instead of turning toward every grid node.
            const float s_Lookahead = p_Step.m_Run ? 3.2f : 2.4f;
            size_t s_SteerIndex = p_State.m_PathIndex;
            for (size_t s_I = p_State.m_PathIndex + 1; s_I < p_State.m_PathPoints.size(); ++s_I) {
                const SVector3& s_Point = p_State.m_PathPoints[s_I];
                if (std::hypot(s_Point.x - s_Position.x, s_Point.y - s_Position.y) <= s_Lookahead) {
                    s_SteerIndex = s_I;
                }
                else {
                    break;
                }
            }
            s_SteerTarget = p_State.m_PathPoints[s_SteerIndex];
            s_IsFinalTarget = (p_State.m_PathIndex + 1 >= p_State.m_PathPoints.size());
        }

        // Elevated/off-floor targets (e.g. an item on a counter/table/plank): after reaching the
        // nearest reachable nav node, walk straight toward the target's X/Y at floor level for
        // a short bounded approach so pickup/interact prompts show up - but stop as soon as we
        // are close enough, the obstacle blocks us, or a short timeout elapses (never stuck).
        bool s_Approaching = false;
        if (p_Step.m_UsePathfinding && !p_State.m_PathPoints.empty()) {
            const SVector3& s_Last = p_State.m_PathPoints.back();
            const bool s_ElevatedTarget = std::abs(s_Last.z - p_Step.m_Tz) > 0.4f &&
                std::hypot(s_Last.x - p_Step.m_Tx, s_Last.y - p_Step.m_Ty) <= 3.0f;
            if (s_ElevatedTarget) {
                const float s_ToNode = std::hypot(s_Last.x - s_Position.x, s_Last.y - s_Position.y);
                const bool s_AtNode = p_State.m_ApproachAt != 0 || (s_IsFinalTarget && s_ToNode <= p_Step.m_Tolerance + 0.05f);
                if (s_AtNode) {
                    if (p_State.m_ApproachAt == 0) {
                        p_State.m_ApproachAt = p_Now;
                        p_State.m_ApproachBestDist = 1e9f;
                        p_State.m_ApproachBestAt = p_Now;
                    }
                    s_Approaching = true;
                    s_SteerTarget = SVector3(p_Step.m_Tx, p_Step.m_Ty, s_Last.z);
                    s_IsFinalTarget = true;
                }
            }
        }

        const float s_DxT = s_SteerTarget.x - s_Position.x;
        const float s_DyT = s_SteerTarget.y - s_Position.y;
        const float s_Dist2D = std::sqrt(s_DxT * s_DxT + s_DyT * s_DyT);
        const float s_Dz = p_Step.m_Tz - s_Position.z;

        // Progress toward the final destination (last path point, or the target for walk_to).
        const SVector3 s_FinalDest = p_Step.m_UsePathfinding && !p_State.m_PathPoints.empty() && !s_Approaching ? p_State.m_PathPoints.back() : s_SteerTarget;
        const float s_DistFinal = std::hypot(s_FinalDest.x - s_Position.x, s_FinalDest.y - s_Position.y);
        if (s_DistFinal < p_State.m_BestDist - 0.15f) {
            p_State.m_BestDist = s_DistFinal;
            p_State.m_BestAt = p_Now;
        }

        bool s_ForceFinish = false;
        if (s_Approaching) {
            if (s_Dist2D < p_State.m_ApproachBestDist - 0.08f) {
                p_State.m_ApproachBestDist = s_Dist2D;
                p_State.m_ApproachBestAt = p_Now;
            }
            const bool s_ReachedClose = s_Dist2D <= 0.85f;
            const bool s_Blocked = (p_Now - p_State.m_ApproachBestAt) >= 650;
            const bool s_Tired = (p_Now - p_State.m_ApproachAt) >= 2000;
            s_ForceFinish = s_ReachedClose || s_Blocked || s_Tired;
        }

        if (s_IsFinalTarget && (s_Dist2D <= p_Step.m_Tolerance || s_ForceFinish)) {
            ReleaseMoveKeys(p_State);
            if (!p_Step.m_UsePathfinding && p_Step.m_HasZ && std::abs(s_Dz) > (std::max)(1.0f, p_Step.m_Tolerance * 2.0f)) {
                return Fail(
                    "Reached the target X/Y (" + std::to_string(s_Position.x) + ", " + std::to_string(s_Position.y) +
                    ") but Z differs by " + std::to_string(s_Dz) + " m from the requested " + std::to_string(p_Step.m_Tz) +
                    ". The target is probably on another floor; walk to stairs/waypoints or use a different target."
                );
            }
            nlohmann::json s_Done = {
                { "reached", true },
                { "position", VecJson(s_Position) },
                { "distance_2d", s_Dist2D },
                { "teleported", false },
                { "stuck_attempts", p_State.m_StuckTries }
            };
            if (p_Step.m_UsePathfinding) {
                const SVector3& s_LastPoint = p_State.m_PathPoints.back();
                const float s_FinalToRequested = std::hypot(s_LastPoint.x - p_Step.m_Tx, s_LastPoint.y - p_Step.m_Ty);
                const float s_FinalDzToRequested = std::abs(s_LastPoint.z - p_Step.m_Tz);
                const bool s_Snapped = s_FinalToRequested > (std::max)(0.25f, p_Step.m_Tolerance * 1.5f) || s_FinalDzToRequested > 0.4f;
                s_Done["pathfinding"] = true;
                s_Done["path_waypoints"] = static_cast<int>(p_State.m_PathPoints.size());
                s_Done["path_waypoint_index"] = static_cast<int>(p_State.m_PathIndex);
                s_Done["path_plan_ms"] = p_State.m_PathGenerationMs;
                s_Done["stealth"] = StealthReportJson(p_State, p_Step.m_Stealth, p_Step.m_AvoidTrespass);
                s_Done["door_attempts"] = p_State.m_DoorTries;
                if (p_Step.m_Crouch) {
                    s_Done["crouched"] = p_State.m_CrouchActive || IsPlayerCrouched();
                }
                // If the requested spot is not on the walkable floor (e.g. an item on a counter/
                // table/plank, or inside an obstacle), the path ends at the nearest reachable node.
                s_Done["snapped_to_node"] = s_Snapped;
                s_Done["distance_to_requested_xy"] = s_FinalToRequested;
                s_Done["path_last_point"] = VecJson(s_LastPoint);
                if (s_Approaching) {
                    s_Done["final_approach"] = true;
                    s_Done["standing_distance_xy"] = s_Dist2D;
                }
                if (s_Snapped) {
                    s_Done["floor_z"] = s_LastPoint.z;
                    s_Done["distance_to_requested_3d"] = std::sqrt(s_FinalToRequested * s_FinalToRequested + s_FinalDzToRequested * s_FinalDzToRequested);
                    s_Done["snap_reason"] = s_FinalDzToRequested > 0.4f ? "target_not_on_walkable_floor" : "target_off_grid_or_in_obstacle";
                    s_Done["hint"] = "The requested spot is not on the walkable nav floor (e.g. an item on a counter/table/plank, or inside an obstacle), so the walk stopped at the nearest reachable grid node ~" +
                        std::to_string(s_FinalToRequested) + " m (horizontal) away. Press F if the pickup/interact prompt is showing, or aim_at/list_items for the exact spot.";
                }
            }
            return Done(s_Done);
        }

        if (!InputTools::EnsureForeground(true)) {
            if (!InputTools::StealFocusEnabled()) {
                return Fail("The HITMAN window is not in the foreground, so movement input cannot be injected cleanly. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
            }
            if (++p_State.m_ForegroundFails > 60) {
                return Fail("The game window could not be brought to the foreground; cannot inject movement input. Click the game window once or call focus_game.");
            }
            return Running();
        }
        p_State.m_ForegroundFails = 0;

        // Crouch option: toggle crouch (C) at the start of the walk. Verified by a before/after
        // camera-height delta (the camera is collision-aware, so the absolute height is not a
        // reliable crouch indicator near walls/crates). If pressing C raised the camera, the
        // player was already crouched - press C again so the walk ends crouched.
        if (p_State.m_CrouchInitDone == 0) {
            p_State.m_CrouchInitDone = 1;
            if (p_Step.m_Crouch) {
                CameraView s_CamCrouch;
                p_State.m_CrouchHeightBefore = GetCameraView(s_CamCrouch) ? (s_CamCrouch.Position.z - s_Position.z) : 0.0f;
                InputTools::InjectKeyTap("c", 100, true);
                p_State.m_CrouchInitDone = 2;
                p_State.m_CrouchAt = p_Now;
                p_State.m_AnchorPos = s_Position;
                p_State.m_AnchorAt = p_Now;
                p_State.m_NextStuckCheck = p_Now + 900;
                return Running();
            }
        }
        else if (p_State.m_CrouchInitDone == 2) {
            if (p_Now - p_State.m_CrouchAt < 420) {
                return Running();
            }
            CameraView s_CamCrouch;
            const float s_Height = GetCameraView(s_CamCrouch) ? (s_CamCrouch.Position.z - s_Position.z) : 0.0f;
            if (s_Height - p_State.m_CrouchHeightBefore > 0.10f) {
                InputTools::InjectKeyTap("c", 100, true);
                p_State.m_CrouchInitDone = 3;
                p_State.m_CrouchAt = p_Now;
                return Running();
            }
            p_State.m_CrouchActive = true;
            p_State.m_CrouchInitDone = 1;
            p_State.m_AnchorPos = s_Position;
            p_State.m_AnchorAt = p_Now;
            p_State.m_NextStuckCheck = p_Now + 900;
            return Running();
        }
        else if (p_State.m_CrouchInitDone == 3) {
            if (p_Now - p_State.m_CrouchAt < 420) {
                return Running();
            }
            p_State.m_CrouchActive = true;
            p_State.m_CrouchInitDone = 1;
            p_State.m_AnchorPos = s_Position;
            p_State.m_AnchorAt = p_Now;
            p_State.m_NextStuckCheck = p_Now + 900;
            return Running();
        }

        if (p_State.m_UnstickFrames > 0) {
            --p_State.m_UnstickFrames;
            if (p_State.m_UnstickFrames == 0) {
                ReleaseMoveKeys(p_State);
                p_State.m_AnchorPos = s_Position;
                p_State.m_AnchorAt = p_Now;
                p_State.m_NextStuckCheck = p_Now + 900;
                p_State.m_BestDist = 1e9f;
                p_State.m_BestAt = p_Now;
                if (p_Step.m_UsePathfinding) {
                    p_State.m_PathReady = false; // re-plan from the new position after stepping away
                }
            }
            return Running();
        }

        // Stealth courtesy: if the next stretch is inside a guard/enforcer vision cone while
        // our current spot is safe, stand still for up to 5 seconds to let the patrol turn or
        // walk past; then continue (with a short cooldown so we never wait forever).
        if (p_Step.m_UsePathfinding && p_Step.m_Stealth && p_Step.m_WaitIfExposed && !s_Approaching) {
            const std::string s_OutfitKey = GameplayTools::GetPlayerOutfitKey();
            const Pathfinding::ExposureInfo s_Here = Pathfinding::EvaluateExposure(s_Position, s_OutfitKey);
            const Pathfinding::ExposureInfo s_Ahead = Pathfinding::EvaluateExposure(s_SteerTarget, s_OutfitKey);
            const bool s_AheadDanger = s_Ahead.m_InGuardCone || s_Ahead.m_InEnforcerCone || s_Ahead.m_Risk >= 4.0f;
            const bool s_HereSafe = !s_Here.m_InGuardCone && !s_Here.m_InEnforcerCone && s_Here.m_Risk < 2.0f;
            constexpr uint64_t c_MaxWaitMs = 5000;
            if (p_State.m_WaitStartedAt != 0) {
                if (!s_AheadDanger || s_Dist2D <= 0.9f || (p_Now - p_State.m_WaitStartedAt) >= c_MaxWaitMs) {
                    p_State.m_TotalWaitedMs += p_Now - p_State.m_WaitStartedAt;
                    p_State.m_WaitStartedAt = 0;
                    p_State.m_WaitCooldownUntil = p_Now + 2500;
                }
                else {
                    ReleaseMoveKeys(p_State);
                    p_State.m_AnchorPos = s_Position;
                    p_State.m_AnchorAt = p_Now;
                    p_State.m_NextStuckCheck = p_Now + 900;
                    p_State.m_BestDist = 1e9f;
                    p_State.m_BestAt = p_Now;
                    return Running();
                }
            }
            else if (s_HereSafe && s_AheadDanger && s_Dist2D > 1.0f && p_Now >= p_State.m_WaitCooldownUntil) {
                p_State.m_WaitStartedAt = p_Now;
                ++p_State.m_WaitEvents;
                ReleaseMoveKeys(p_State);
                p_State.m_AnchorPos = s_Position;
                p_State.m_AnchorAt = p_Now;
                p_State.m_NextStuckCheck = p_Now + 900;
                p_State.m_BestDist = 1e9f;
                p_State.m_BestAt = p_Now;
                return Running();
            }
        }

        // Door assist: when blocked near a door, turn toward it, press E (Open), then re-plan.
        if (p_Step.m_UsePathfinding && p_State.m_DoorPhase != 0) {
            ReleaseMoveKeys(p_State);
            if (p_State.m_DoorPhase == 1) {
                // Aim at the door action point until the camera is on it (or a generous cap).
                const AimStepResult s_DoorAim = AimControllerTick(p_State, p_State.m_DoorPoint, 3.0f, p_Now);
                if (s_DoorAim.m_Done || (p_Now - p_State.m_DoorAt) >= 2500) {
                    p_State.m_DoorPhase = 3;
                    p_State.m_DoorAt = p_Now;
                }
                return Running();
            }
            if (p_State.m_DoorPhase == 3) {
                // Let the HUD prompt focus settle on the door before pressing E, otherwise the
                // press can be swallowed (seen in-game: [E] OPEN appears a few frames later).
                if (p_Now - p_State.m_DoorAt < 320) {
                    return Running();
                }
                InputTools::InjectKeyTap("e", 160, true);
                p_State.m_DoorPhase = 2;
                p_State.m_DoorAt = p_Now + 1400; // let the door/gate animation finish before re-planning
                return Running();
            }
            if (p_State.m_DoorPhase == 2) {
                if (p_Now < p_State.m_DoorAt) {
                    return Running();
                }
                p_State.m_DoorPhase = 0;
                p_State.m_PathReady = false; // re-plan from the door
                p_State.m_AnchorPos = s_Position;
                p_State.m_AnchorAt = p_Now;
                p_State.m_NextStuckCheck = p_Now + 1200;
                p_State.m_BestDist = 1e9f;
                p_State.m_BestAt = p_Now;
                p_State.m_BestPathIndex = -1;
                p_State.m_ApproachAt = 0;
                return Running();
            }
        }

        CameraView s_Camera;
        if (!GetCameraView(s_Camera)) {
            return Fail("No active camera is available.");
        }
        const float s_Dt = FrameDeltaSeconds(p_State, p_Now);
        UpdateSmoothCalibration(p_State, s_Camera, p_Now);

        const float s_DesiredYaw = std::atan2f(s_DyT, s_DxT) * c_Rad2Deg;
        const float s_YawError = WrapDeg(s_DesiredYaw - s_Camera.YawDeg);

        // Smooth continuous steering: pan toward the steering point every frame (tau 55 ms,
        // capped at 420 deg/s) while still holding W, so the camera turns fluidly and corners
        // are rounded rather than the old turn-stop-walk stutter.
        constexpr float s_Tau = 0.055f;
        constexpr float s_MaxSpeedDegPerSec = 420.0f;
        const float s_Alpha = 1.0f - std::exp(-s_Dt / s_Tau);
        const float s_MaxStep = s_MaxSpeedDegPerSec * s_Dt;
        const float s_YawStep = ClampF(s_YawError * s_Alpha, -s_MaxStep, s_MaxStep);
        InjectSmoothTurn(p_State, s_YawStep, 0.0f, 64);

        // Keep walking while roughly facing the steering point; pause movement only for
        // sharp direction reversals (hysteresis avoids rapid start/stop toggling).
        if (!p_State.m_WDown) {
            if (std::abs(s_YawError) <= 35.0f) {
                InputTools::InjectKey("w", true);
                p_State.m_WDown = true;
            }
        }
        else if (std::abs(s_YawError) > 50.0f) {
            InputTools::InjectKey("w", false);
            p_State.m_WDown = false;
        }
        if (p_Step.m_Run && !p_State.m_ShiftDown) {
            InputTools::InjectKey("shift", true);
            p_State.m_ShiftDown = true;
        }
        else if (!p_Step.m_Run && p_State.m_ShiftDown) {
            InputTools::InjectKey("shift", false);
            p_State.m_ShiftDown = false;
        }

        // Progress-based stuck detection, checked every 0.9 s:
        //  - no actual displacement while W is held (pushing straight into an obstacle), or
        //  - no gain in distance-to-destination for 3.5 s while barely moving (sliding along a
        //    wall / oscillating around a corner).
        const bool s_WantsToMove = !s_Approaching && p_State.m_WDown && s_Dist2D > p_Step.m_Tolerance + 0.05f && s_DistFinal > p_Step.m_Tolerance + 0.05f;
        if (s_WantsToMove && p_Now >= p_State.m_NextStuckCheck) {
            const float s_Moved = std::hypot(s_Position.x - p_State.m_AnchorPos.x, s_Position.y - p_State.m_AnchorPos.y);
            bool s_Stuck = s_Moved < 0.15f;
            if (!s_Stuck && (p_Now - p_State.m_BestAt) >= 3500 && s_Moved < 0.60f) {
                s_Stuck = true;
            }
            if (s_Stuck) {
                // Doors in pathfinding: if we are blocked and an opendoor action is close by,
                // turn to it, press E once, then re-plan from the same spot.
                if (p_Step.m_OpenDoors && p_State.m_DoorTries < 5) {
                    const std::vector<GameplayTools::DoorActionInfo> s_Doors = GameplayTools::GetDoorActions();
                    const GameplayTools::DoorActionInfo* s_BestDoor = nullptr;
                    float s_BestDoorDist = 3.3f;
                    for (const auto& s_Door : s_Doors) {
                        const SVector3 s_DoorPos(s_Door.m_X, s_Door.m_Y, s_Door.m_Z);
                        // Skip a door we just tried: if we are still blocked there, the door is
                        // probably already OPEN and something else (the leaf, the body, an NPC)
                        // blocks us - pressing E again would close it. Let the unstick logic work.
                        if (p_State.m_HasLastDoor && p_Now < p_State.m_DoorCooldownUntil && Distance3DF(s_DoorPos, p_State.m_LastDoorPoint) < 0.9f) {
                            continue;
                        }
                        const float s_DoorDist = Distance3DF(s_DoorPos, s_Position);
                        if (s_DoorDist < s_BestDoorDist && std::fabs(s_Door.m_Z - s_Position.z) < 2.2f) {
                            s_BestDoorDist = s_DoorDist;
                            s_BestDoor = &s_Door;
                        }
                    }
                    if (s_BestDoor != nullptr) {
                        ++p_State.m_DoorTries;
                        p_State.m_DoorAttempted = true;
                        p_State.m_DoorPoint = SVector3(s_BestDoor->m_X, s_BestDoor->m_Y, s_BestDoor->m_Z);
                        p_State.m_LastDoorPoint = p_State.m_DoorPoint;
                        p_State.m_HasLastDoor = true;
                        p_State.m_DoorCooldownUntil = p_Now + 20000; // never toggle the same door closed again shortly after
                        p_State.m_DoorPhase = 1;
                        p_State.m_DoorAt = p_Now;
                        ReleaseMoveKeys(p_State);
                        p_State.m_AnchorPos = s_Position;
                        p_State.m_AnchorAt = p_Now;
                        p_State.m_NextStuckCheck = p_Now + 1200;
                        p_State.m_BestDist = 1e9f;
                        p_State.m_BestAt = p_Now;
                        return Running();
                    }
                }
                // Remember the waypoint we keep getting stuck on so the re-plan routes around
                // it (crates / narrow corners / stair edges) instead of picking it again.
                if (p_Step.m_UsePathfinding && !p_State.m_PathPoints.empty() && p_Step.m_BlockedPoints.size() < 8) {
                    const size_t s_BlockedIdx = (std::min)(p_State.m_PathIndex, p_State.m_PathPoints.size() - 1);
                    const SVector3 s_StuckWp = p_State.m_PathPoints[s_BlockedIdx];
                    bool s_Dup = false;
                    for (const SVector3& s_Old : p_Step.m_BlockedPoints) {
                        if (std::hypot(s_Old.x - s_StuckWp.x, s_Old.y - s_StuckWp.y) < 0.5f && std::fabs(s_Old.z - s_StuckWp.z) < 1.0f) {
                            s_Dup = true;
                            break;
                        }
                    }
                    if (!s_Dup) {
                        p_Step.m_BlockedPoints.push_back(s_StuckWp);
                    }
                }
                ++p_State.m_StuckTries;
                if (p_Step.m_TeleportIfStuck && p_State.m_StuckTries >= 3) {
                    ReleaseMoveKeys(p_State);
                    if (!TeleportPlayerRaw(SVector3(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_HasZ ? p_Step.m_Tz : s_Position.z))) {
                        return Fail("Stuck and teleport fallback failed (no local player spatial).");
                    }
                    return Done({
                        { "reached", true },
                        { "teleported", true },
                        { "stuck_attempts", p_State.m_StuckTries },
                        { "position", VecJson(SVector3(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_HasZ ? p_Step.m_Tz : s_Position.z)) }
                    });
                }
                if (p_State.m_StuckTries >= 4) {
                    ReleaseMoveKeys(p_State);
                    const std::string s_At = "(" + std::to_string(s_Position.x) + ", " + std::to_string(s_Position.y) + ", " + std::to_string(s_Position.z) + ")";
                    if (p_Step.m_UsePathfinding && !p_State.m_PathPoints.empty()) {
                        const SVector3& s_Waypoint = p_State.m_PathPoints[p_State.m_PathIndex];
                        std::string s_Message =
                            "Stuck at " + s_At + " while pathfinding near waypoint " + std::to_string(p_State.m_PathIndex + 1) + "/" +
                            std::to_string(p_State.m_PathPoints.size()) + " at (" + std::to_string(s_Waypoint.x) + ", " +
                            std::to_string(s_Waypoint.y) + ", " + std::to_string(s_Waypoint.z) + ") toward (" + std::to_string(p_Step.m_Tx) + ", " +
                            std::to_string(p_Step.m_Ty) + ", " + std::to_string(p_Step.m_Tz) + "). Backing up and sidestepping was tried " +
                            std::to_string(p_State.m_StuckTries) + " times. A dynamic obstacle (NPC, closed door, car) or an unreachable spot is blocking the way.";
                        if (p_State.m_DoorAttempted) {
                            // Check what the prompt reader sees near the door instead of blindly
                            // claiming the door is locked (a false LOCKED hint while the HUD shows
                            // E OPEN/E CLOSE was a common complaint).
                            bool s_SawUnlock = false;
                            bool s_SawOpenClose = false;
                            const nlohmann::json s_Prompts = GameplayTools::GetInteractionPromptJson(3.0, 12, false);
                            if (s_Prompts.contains("prompts") && s_Prompts["prompts"].is_array()) {
                                for (const auto& s_P : s_Prompts["prompts"]) {
                                    if (s_P.value("kind", std::string()) != "action") {
                                        continue;
                                    }
                                    std::string s_Prompt = s_P.value("prompt", std::string());
                                    std::string s_Action = s_P.value("action", std::string());
                                    std::transform(s_Prompt.begin(), s_Prompt.end(), s_Prompt.begin(), [](const unsigned char p_C) { return static_cast<char>(std::tolower(p_C)); });
                                    std::transform(s_Action.begin(), s_Action.end(), s_Action.begin(), [](const unsigned char p_C) { return static_cast<char>(std::tolower(p_C)); });
                                    if (s_Prompt.find("unlock") != std::string::npos) {
                                        s_SawUnlock = true;
                                    }
                                    if (s_Prompt == "open" || s_Prompt == "close" || s_Action.find("door") != std::string::npos) {
                                        s_SawOpenClose = true;
                                    }
                                }
                            }
                            s_Message += " A door was nearby and E was pressed " + std::to_string(p_State.m_DoorTries) +
                                " time(s) toward (" + std::to_string(p_State.m_DoorPoint.x) + ", " + std::to_string(p_State.m_DoorPoint.y) + ", " +
                                std::to_string(p_State.m_DoorPoint.z) + ") without getting through.";
                            if (s_SawUnlock) {
                                s_Message += " The prompt reader lists an 'Unlock' prompt: the door is locked - press G (item panel), select the lockpick and press Enter to use it (or find the key), or route around the door.";
                            }
                            else if (s_SawOpenClose) {
                                s_Message += " A door prompt (Open/Close) is still in range: the door may already be OPEN (pressing E again would CLOSE it), or you are at the wrong side / the leaf or an NPC blocks the doorway. Try sidestepping through the opening instead of pressing E again.";
                            }
                            else {
                                s_Message += " No door prompt is in range right now: you may be too far or on the wrong side of the door, or another obstacle blocks the way.";
                            }
                        }
                        s_Message += " Take a screenshot/get_player, wait or move aside, and pick a target on the open floor near the destination (elevated items on counters/tables are reached from the nearest walkable node).";
                        return Fail(s_Message);
                    }
                    return Fail(
                        "Stuck at " + s_At + " while walking straight toward (" + std::to_string(p_Step.m_Tx) + ", " +
                        std::to_string(p_Step.m_Ty) + ", " + std::to_string(p_Step.m_Tz) + "); the path is probably blocked. "
                        "Use walk_to_xyz (reasoning-grid pathfinding) or walk_path with intermediate waypoints."
                    );
                }
                ReleaseMoveKeys(p_State);
                p_State.m_StrafeDir = (p_State.m_StuckTries % 2 == 1) ? 1 : -1;
                // Back away and sidestep to slide off the obstacle/corner, then re-plan the path.
                InputTools::InjectKey("s", true);
                p_State.m_BackDown = true;
                InputTools::InjectKey(p_State.m_StrafeDir > 0 ? "d" : "a", true);
                p_State.m_StrafeDown = true;
                p_State.m_UnstickFrames = 34 + (std::min)(p_State.m_StuckTries, 2) * 10;
                p_State.m_BestDist = 1e9f;
                p_State.m_BestAt = p_Now;
            }
            p_State.m_AnchorPos = s_Position;
            p_State.m_AnchorAt = p_Now;
            p_State.m_NextStuckCheck = p_Now + 900;
        }

        return Running();
    }

    TickResult TickAim(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 1;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
        }
        if (IsPaused()) {
            return Fail(PausedMessage("aiming cannot start right now"));
        }
        if (!InputTools::EnsureForeground(true)) {
            if (!InputTools::StealFocusEnabled()) {
                return Fail("The HITMAN window is not in the foreground, so camera turning cannot be injected cleanly. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
            }
            if (++p_State.m_ForegroundFails > 60) {
                return Fail("The game window could not be brought to the foreground; cannot inject mouse look. Click the game window once or call focus_game.");
            }
            return Running();
        }
        p_State.m_ForegroundFails = 0;

        SVector3 s_Target{};
        if (!ResolveTarget(p_Step.m_Target, s_Target)) {
            return Fail("Aim target actor was not found (it may have despawned or died).");
        }

        AimStepResult s_Aim = AimControllerTick(p_State, s_Target, p_Step.m_ToleranceDeg, p_Now);
        if (s_Aim.m_Failed) {
            return Fail(s_Aim.m_Error);
        }
        if (!s_Aim.m_Done) {
            return Running();
        }

        CameraView s_Camera;
        GetCameraView(s_Camera);
        return Done({
            { "aligned", true },
            { "target", VecJson(s_Target) },
            { "camera_position", VecJson(s_Camera.Position) },
            { "camera_forward", VecJson(s_Camera.Forward) },
            { "yaw_error_deg", s_Aim.m_YawError },
            { "pitch_error_deg", s_Aim.m_PitchError },
            { "tolerance_deg", p_Step.m_ToleranceDeg }
        });
    }

    // -------------------------------------------------------------------------
    // Interaction steps: pickup / take_disguise / drag_body / dump_body
    // -------------------------------------------------------------------------
    // These steps aim the camera smoothly at the target (reusing the aim controller),
    // tap the context key (F pickup, T take disguise, B drag body, E dump), then verify
    // the result from live game state (item owner, player outfit key, actor flags).

    // Crouch detection: the third-person camera orbits the hero's head, so its height above
    // the player's feet is ~2.09 m when standing and looking horizontally, growing by
    // ~1.64 * sin(down-pitch). Crouching lowers it by ~0.30 m. (Measured in-game on 3.300.1.0:
    // standing 2.086 horizontal / 3.633 at -70 deg; crouched 1.781 / 3.328.)
    float ExpectedStandingCamHeight(const float p_PitchDeg) {
        const float s_Sin = std::sin(-p_PitchDeg * c_Deg2Rad);
        return 2.086f + 1.64f * ClampF(s_Sin, -0.2f, 1.0f);
    }

    bool IsPlayerCrouched() {
        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_Pos{};
        if (!GetPlayerSpatial(s_Spatial, s_Pos)) {
            return false;
        }
        CameraView s_Cam;
        if (!GetCameraView(s_Cam)) {
            return false;
        }
        const float s_Height = s_Cam.Position.z - s_Pos.z;
        const float s_StandingHeight = ExpectedStandingCamHeight(s_Cam.PitchDeg);
        return (s_StandingHeight - s_Height) > 0.15f;
    }

    bool CheckForegroundForStep(StepState& p_State, const std::string& p_What, TickResult& p_Out) {
        if (!InputTools::EnsureForeground(true)) {
            if (!InputTools::StealFocusEnabled()) {
                p_Out = Fail("The HITMAN window is not in the foreground, so " + p_What + " input cannot be injected. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
                return false;
            }
            if (++p_State.m_ForegroundFails > 60) {
                p_Out = Fail("The game window could not be brought to the foreground; cannot inject " + p_What + " input. Click the game window once or call focus_game.");
                return false;
            }
            p_Out = Running();
            return false;
        }
        p_State.m_ForegroundFails = 0;
        return true;
    }

    ZActor* ResolveActorSpec(const Step& p_Step) {
        if (!p_Step.m_InteractId.empty()) {
            return FindActorById(std::strtoull(p_Step.m_InteractId.c_str(), nullptr, 10));
        }
        return FindActorByName(p_Step.m_InteractQuery);
    }

    std::string ActorDisplayName(ZActor* p_Actor) {
        const ZString s_Primary = p_Actor->GetActorName();
        std::string s_Name(s_Primary.c_str(), s_Primary.size());
        if (s_Name.empty()) {
            s_Name = std::string(p_Actor->m_sActorName.c_str(), p_Actor->m_sActorName.size());
        }
        if (s_Name.empty()) {
            s_Name = "actor";
        }
        return s_Name;
    }

    bool GetActorWorldPoint(ZActor* p_Actor, SVector3& p_Point) {
        if (!p_Actor) {
            return false;
        }
        ZEntityRef s_Ref;
        p_Actor->GetID(s_Ref);
        ZSpatialEntity* s_Spatial = s_Ref ? s_Ref.QueryInterface<ZSpatialEntity>() : nullptr;
        if (!s_Spatial) {
            return false;
        }
        const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
        p_Point = SVector3(s_Matrix.Trans.x, s_Matrix.Trans.y, s_Matrix.Trans.z);
        return true;
    }

    float Distance3DF(const SVector3& p_A, const SVector3& p_B) {
        return std::sqrt((p_A.x - p_B.x) * (p_A.x - p_B.x) + (p_A.y - p_B.y) * (p_A.y - p_B.y) + (p_A.z - p_B.z) * (p_A.z - p_B.z));
    }

    std::string FormatVec(const SVector3& p_V) {
        return "(" + std::to_string(p_V.x) + ", " + std::to_string(p_V.y) + ", " + std::to_string(p_V.z) + ")";
    }

    TickResult TickPickUp(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 1;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_InteractPhase = 0;
            p_State.m_InteractTries = 0;
        }
        if (IsPaused()) {
            return Fail(PausedMessage("picking up items cannot start right now"));
        }
        const GameplayTools::ItemTargetInfo s_Target = GameplayTools::FindItemTarget(p_Step.m_InteractId, p_Step.m_InteractQuery, true);
        if (!s_Target.m_Found) {
            if (p_State.m_InteractTries > 0) {
                // We pressed F at least once and the item is no longer in the world: treat as picked up.
                nlohmann::json s_Done = {
                    { "picked", true },
                    { "verified", "item_no_longer_in_world" },
                    { "prompt_verified", p_Step.m_VerifyPrompt },
                    { "tries", p_State.m_InteractTries },
                    { "held_item", GameplayTools::GetHeldItemJson() }
                };
                return Done(s_Done);
            }
            return Fail(s_Target.m_Error);
        }
        nlohmann::json s_ItemJson = {
            { "id", std::to_string(s_Target.m_EntityId) },
            { "title", s_Target.m_Title },
            { "item_id", s_Target.m_ItemId },
            { "illegal", s_Target.m_Illegal },
            { "firearm", s_Target.m_Firearm }
        };
        if (s_Target.m_Owned) {
            return Done({
                { "picked", true },
                { "already_owned", p_State.m_InteractTries == 0 },
                { "prompt_verified", p_Step.m_VerifyPrompt && p_State.m_InteractTries > 0 },
                { "item", s_ItemJson },
                { "tries", p_State.m_InteractTries },
                { "held_item", GameplayTools::GetHeldItemJson() }
            });
        }
        if (!s_Target.m_HasPosition) {
            return Fail("Item '" + s_Target.m_Title + "' has no world position (is it inside a container or another inventory?).");
        }
        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_PlayerPos{};
        if (!GetPlayerSpatial(s_Spatial, s_PlayerPos)) {
            return Fail("No local player is available right now.");
        }
        const SVector3 s_ItemPos(s_Target.m_X, s_Target.m_Y, s_Target.m_Z);
        const float s_Dist = Distance3DF(s_ItemPos, s_PlayerPos);
        if (s_Dist > p_Step.m_Reach) {
            return Fail(
                "Item '" + s_Target.m_Title + "' is " + std::to_string(s_Dist) + " m away (reach " + std::to_string(p_Step.m_Reach) +
                " m). Walk closer with walk_to_xyz to the item's position " + FormatVec(s_ItemPos) + " and call pick_up_item again (or call pick_up_item with walk=true)."
            );
        }
        TickResult s_Fg;
        if (!CheckForegroundForStep(p_State, "pickup", s_Fg)) {
            return s_Fg;
        }
        if (p_State.m_InteractPhase == 0) {
            SVector3 s_Aim = s_ItemPos;
            if (p_State.m_InteractTries % 3 == 1) {
                s_Aim.z += 0.06f;
            }
            else if (p_State.m_InteractTries % 3 == 2) {
                s_Aim.z -= 0.06f;
            }
            const AimStepResult s_AimResult = AimControllerTick(p_State, s_Aim, 1.5f, p_Now);
            if (s_AimResult.m_Failed) {
                return Fail(s_AimResult.m_Error);
            }
            if (s_AimResult.m_Done) {
                if (p_Step.m_VerifyPrompt) {
                    // Do not press F on a clustered pile unless the focused pickup candidate is
                    // our target; otherwise F would grab a different item (wrong-item pickup).
                    const nlohmann::json s_Prompts = GameplayTools::GetInteractionPromptJson(static_cast<double>(p_Step.m_Reach) + 0.5, 12, true);
                    const std::string s_TargetId = std::to_string(s_Target.m_EntityId);
                    const nlohmann::json* s_Focused = nullptr;
                    if (s_Prompts.contains("prompts") && s_Prompts["prompts"].is_array()) {
                        for (const auto& s_P : s_Prompts["prompts"]) {
                            if (s_P.value("kind", std::string()) == "item" && s_P.value("prompt", std::string()) == "Pick up" &&
                                s_P.value("in_front", true)) {
                                s_Focused = &s_P;
                                break;
                            }
                        }
                    }
                    if (s_Focused != nullptr && s_Focused->value("id", std::string()) != s_TargetId) {
                        if (p_State.m_PromptChecks == 0) {
                            p_State.m_PromptChecks = 1;
                            p_State.m_PromptCheckAt = p_Now;
                            return Running();
                        }
                        if (p_Now - p_State.m_PromptCheckAt < 250) {
                            return Running();
                        }
                        const std::string s_FocusedTitle = s_Focused->value("description", s_Focused->value("title", std::string("another item")));
                        return Fail(
                            "Refusing to press F: the focused pickup prompt is for '" + s_FocusedTitle + "' (id " +
                            s_Focused->value("id", std::string("?")) + ", " +
                            std::to_string(s_Focused->value("distance", 0.0)) + " m) instead of the requested '" + s_Target.m_Title +
                            "' (id " + s_TargetId + ", " + std::to_string(s_Dist) + " m). Clustered items can steal the focus; move closer / aim at the exact item with aim_at, or pick up the focused item deliberately, or pass verify_prompt=false if you are sure."
                        );
                    }
                    p_State.m_PromptChecks = 0;
                }
                InputTools::InjectKeyTap("f", 90, true);
                p_State.m_InteractPhase = 1;
                p_State.m_InteractAt = p_Now;
            }
            return Running();
        }
        if (p_Now - p_State.m_InteractAt < 550) {
            return Running();
        }
        ++p_State.m_InteractTries;
        if (p_State.m_InteractTries >= p_Step.m_MaxTries) {
            return Fail(
                "Pressed F " + std::to_string(p_State.m_InteractTries) + " times while looking at '" + s_Target.m_Title + "' (" +
                std::to_string(s_Dist) + " m away) but the item was not picked up. The item may be out of reach or not pickable right now. "
                "Check get_interaction_prompt / screenshot, walk a little closer with walk_to_xyz, and try again."
            );
        }
        p_State.m_InteractPhase = 0;
        return Running();
    }

    TickResult TickTakeDisguise(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 1;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_InteractPhase = 0;
            p_State.m_InteractTries = 0;
            p_State.m_OutfitBefore = GameplayTools::GetPlayerOutfitKey();
        }
        if (IsPaused()) {
            return Fail(PausedMessage("taking a disguise cannot start right now"));
        }
        ZActor* s_Actor = ResolveActorSpec(p_Step);
        if (!s_Actor) {
            return Fail("Target actor was not found (it may have despawned). Re-query with get_actors / find_subdue_targets.");
        }
        const std::string s_NowOutfit = GameplayTools::GetPlayerOutfitKey();
        if (!s_NowOutfit.empty() && s_NowOutfit != p_State.m_OutfitBefore) {
            return Done({
                { "changed", true },
                { "verified", "outfit_key_changed" },
                { "input_accepted", true },
                { "from_outfit_key", p_State.m_OutfitBefore },
                { "outfit_key", s_NowOutfit },
                { "outfit", GameplayTools::GetPlayerOutfitJson() },
                { "actor_name", ActorDisplayName(s_Actor) },
                { "tries", p_State.m_InteractTries + 1 }
            });
        }
        if (s_Actor->IsAlive() && !s_Actor->IsPacified()) {
            return Fail(
                "Actor '" + ActorDisplayName(s_Actor) + "' is still conscious. Subdue or eliminate them first (subdue_actor / shoot), then call take_disguise; or use set_disguise (shortcut)."
            );
        }
        if (s_Actor->m_bBlockDisguisePickup || s_Actor->m_bNude) {
            return Fail("Actor '" + ActorDisplayName(s_Actor) + "' has no disguise left to take (already taken or blocked).");
        }
        SVector3 s_ActorPos{};
        if (!GetActorWorldPoint(s_Actor, s_ActorPos)) {
            return Fail("Target actor has no spatial position.");
        }
        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_PlayerPos{};
        if (!GetPlayerSpatial(s_Spatial, s_PlayerPos)) {
            return Fail("No local player is available right now.");
        }
        const float s_Dist = Distance3DF(s_ActorPos, s_PlayerPos);
        if (s_Dist < 0.45f) {
            return Fail(
                "You are standing on top of '" + ActorDisplayName(s_Actor) + "', so the camera cannot aim down at the body. Step back about 1.2 m (walk_to_xyz to a nearby open spot) and call take_disguise again."
            );
        }
        if (s_Dist > p_Step.m_Reach) {
            return Fail(
                "Actor '" + ActorDisplayName(s_Actor) + "' is " + std::to_string(s_Dist) + " m away (reach " + std::to_string(p_Step.m_Reach) +
                " m). Walk closer with walk_to_xyz to " + FormatVec(s_ActorPos) + " and call take_disguise again (or call take_disguise with walk=true)."
            );
        }
        TickResult s_Fg;
        if (!CheckForegroundForStep(p_State, "take_disguise", s_Fg)) {
            return s_Fg;
        }
        if (p_State.m_InteractPhase == 0) {
            const SVector3 s_Aim(s_ActorPos.x, s_ActorPos.y, s_ActorPos.z - 0.42f - 0.04f * static_cast<float>(p_State.m_InteractTries % 3));
            const AimStepResult s_AimResult = AimControllerTick(p_State, s_Aim, 3.0f, p_Now);
            if (s_AimResult.m_Failed) {
                return Fail(s_AimResult.m_Error);
            }
            if (s_AimResult.m_Done) {
                InputTools::InjectKeyTap("t", 120, true);
                p_State.m_InteractPhase = 1;
                p_State.m_InteractAt = p_Now;
            }
            return Running();
        }
        if (p_Now - p_State.m_InteractAt < 1100) {
            return Running();
        }
        ++p_State.m_InteractTries;
        if (p_State.m_InteractTries >= p_Step.m_MaxTries) {
            return Fail(
                "Pressed T " + std::to_string(p_State.m_InteractTries) + " times while looking at the body of '" + ActorDisplayName(s_Actor) +
                "' but the outfit did not change. Stand within ~2 m, aim at the body (the [T] DISGUISE prompt must show), make sure you are not being arrested/restrained, or the body may have no disguise left. Check get_interaction_prompt / screenshot."
            );
        }
        p_State.m_InteractPhase = 0;
        return Running();
    }

    TickResult TickDragBody(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 1;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_InteractPhase = 0;
            p_State.m_InteractTries = 0;
        }
        if (IsPaused()) {
            return Fail(PausedMessage("dragging a body cannot start right now"));
        }
        ZActor* s_Actor = ResolveActorSpec(p_Step);
        if (!s_Actor) {
            return Fail("Target actor was not found (it may have despawned). Re-query with get_actors.");
        }
        if (s_Actor->m_bBodyHidden) {
            return Fail("Actor '" + ActorDisplayName(s_Actor) + "' is already hidden; there is no body to drag.");
        }
        if (s_Actor->m_bIsBeingDragged) {
            nlohmann::json s_Done = { { "dragging", true }, { "verified", "is_being_dragged" }, { "actor_name", ActorDisplayName(s_Actor) } };
            if (p_State.m_InteractPhase == 0) {
                s_Done["already_dragging"] = true;
            }
            else {
                s_Done["tries"] = p_State.m_InteractTries + 1;
            }
            return Done(s_Done);
        }
        if (s_Actor->IsAlive() && !s_Actor->IsPacified()) {
            return Fail("Actor '" + ActorDisplayName(s_Actor) + "' is still conscious; subdue or eliminate them first.");
        }
        SVector3 s_ActorPos{};
        if (!GetActorWorldPoint(s_Actor, s_ActorPos)) {
            return Fail("Target actor has no spatial position.");
        }
        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_PlayerPos{};
        if (!GetPlayerSpatial(s_Spatial, s_PlayerPos)) {
            return Fail("No local player is available right now.");
        }
        const float s_Dist = Distance3DF(s_ActorPos, s_PlayerPos);
        if (s_Dist < 0.45f) {
            return Fail(
                "You are standing on top of the body of '" + ActorDisplayName(s_Actor) + "', so the camera cannot aim down at it. Step back about 1.2 m (walk_to_xyz to a nearby open spot) and call drag_body again."
            );
        }
        if (s_Dist > p_Step.m_Reach) {
            return Fail(
                "Body of '" + ActorDisplayName(s_Actor) + "' is " + std::to_string(s_Dist) + " m away (reach " + std::to_string(p_Step.m_Reach) +
                " m). Walk closer with walk_to_xyz to " + FormatVec(s_ActorPos) + " and call drag_body again."
            );
        }
        TickResult s_Fg;
        if (!CheckForegroundForStep(p_State, "drag_body", s_Fg)) {
            return s_Fg;
        }
        if (p_State.m_InteractPhase == 0) {
            const SVector3 s_Aim(s_ActorPos.x, s_ActorPos.y, s_ActorPos.z - 0.42f - 0.04f * static_cast<float>(p_State.m_InteractTries % 3));
            const AimStepResult s_AimResult = AimControllerTick(p_State, s_Aim, 3.0f, p_Now);
            if (s_AimResult.m_Failed) {
                return Fail(s_AimResult.m_Error);
            }
            if (s_AimResult.m_Done) {
                InputTools::InjectKeyTap("b", 120, true);
                p_State.m_InteractPhase = 1;
                p_State.m_InteractAt = p_Now;
            }
            return Running();
        }
        // The game needs a moment to attach the body (the [B] DRAG prompt turns into
        // [B] DROP). Wait long enough before deciding to retry: pressing B again while the
        // drag is already starting would DROP the body again.
        if (p_Now - p_State.m_InteractAt < 1500) {
            if (s_Actor->m_bIsBeingDragged) {
                return Done({ { "dragging", true }, { "verified", "is_being_dragged" }, { "actor_name", ActorDisplayName(s_Actor) }, { "tries", p_State.m_InteractTries + 1 } });
            }
            return Running();
        }
        if (s_Actor->m_bIsBeingDragged) {
            return Done({ { "dragging", true }, { "verified", "is_being_dragged" }, { "actor_name", ActorDisplayName(s_Actor) }, { "tries", p_State.m_InteractTries + 1 } });
        }
        ++p_State.m_InteractTries;
        if (p_State.m_InteractTries >= p_Step.m_MaxTries) {
            return Fail(
                "Pressed B " + std::to_string(p_State.m_InteractTries) + " times while looking at the body of '" + ActorDisplayName(s_Actor) +
                "' but the drag did not start. Stand within ~2 m, look at the body ([B] DRAG prompt), and make sure you are not already dragging another body (press B to drop it) or being arrested. Check get_interaction_prompt / screenshot."
            );
        }
        p_State.m_InteractPhase = 0;
        return Running();
    }

    TickResult TickDumpBody(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 1;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_InteractPhase = 0;
            p_State.m_InteractTries = 0;
            p_State.m_DumpSeen = false;
        }
        if (IsPaused()) {
            return Fail(PausedMessage("dumping a body cannot start right now"));
        }
        ZActor* s_Actor = ResolveActorSpec(p_Step);
        if (!s_Actor) {
            if (p_State.m_InteractPhase == 2 || p_State.m_InteractTries > 0) {
                return Done({ { "hidden", true }, { "verified", "actor_removed" }, { "tries", p_State.m_InteractTries } });
            }
            return Fail("Target actor was not found (it may have despawned).");
        }
        if (s_Actor->m_bBodyHidden) {
            return Done({ { "hidden", true }, { "already_hidden", p_State.m_InteractTries == 0 && p_State.m_InteractPhase == 0 }, { "actor_name", ActorDisplayName(s_Actor) } });
        }
        if (p_State.m_InteractPhase == 0 && !s_Actor->m_bIsBeingDragged && !s_Actor->m_bIsBeingDumped) {
            if (p_State.m_InteractTries == 0) {
                return Fail(
                    "Actor '" + ActorDisplayName(s_Actor) + "' is not being dragged, so there is nothing to dump at the container. Run drag_body (or hide_body, which walks to the body, drags it and dumps it) first."
                );
            }
            return Fail(
                "Lost the drag on '" + ActorDisplayName(s_Actor) + "' before the body was dumped (the dump animation was probably cancelled because G was not held long enough, or the body was dropped). Press B near the body to drag it again, then call dump_body again."
            );
        }
        const SVector3 s_DumpPos(p_Step.m_Tx, p_Step.m_Ty, p_Step.m_Tz);
        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_PlayerPos{};
        if (!GetPlayerSpatial(s_Spatial, s_PlayerPos)) {
            return Fail("No local player is available right now.");
        }
        const float s_Dist = Distance3DF(s_DumpPos, s_PlayerPos);
        if (s_Dist > p_Step.m_Reach) {
            return Fail(
                "Dump spot is " + std::to_string(s_Dist) + " m away (reach " + std::to_string(p_Step.m_Reach) +
                " m). Keep dragging the body closer with walk_to_xyz to " + FormatVec(s_DumpPos) + " and call dump_body again."
            );
        }
        TickResult s_Fg;
        if (!CheckForegroundForStep(p_State, "dump_body", s_Fg)) {
            return s_Fg;
        }
        if (p_State.m_InteractPhase == 0) {
            // Aim at the container / closet FACE (~0.9 m above the dump marker); aiming at the
            // marker itself points the camera at the floor and the game does not focus the dump.
            const SVector3 s_Aim(s_DumpPos.x, s_DumpPos.y, s_DumpPos.z + 0.90f + 0.12f * static_cast<float>(p_State.m_InteractTries % 3));
            const AimStepResult s_AimResult = AimControllerTick(p_State, s_Aim, 4.0f, p_Now);
            if (s_AimResult.m_Failed) {
                return Fail(s_AimResult.m_Error);
            }
            if (s_AimResult.m_Done) {
                // The in-game dump prompt is [G] DUMP and it is a HOLD: a quick tap does
                // nothing and releasing too early cancels the dump animation (losing the
                // drag). Hold G long enough for the whole dump (~1.8 s).
                InputTools::InjectKeyTap("g", 1800, true);
                p_State.m_InteractPhase = 2;
                p_State.m_InteractAt = p_Now;
            }
            return Running();
        }
        // The dump animation (pick the body up, put it into the container) plays for several
        // seconds after G is released. Poll m_bBodyHidden up to 5 s first.
        if (s_Actor->m_bIsBeingDumped) {
            p_State.m_DumpSeen = true; // the game's dump animation / being-dumped state was observed
        }
        if (p_Now - p_State.m_InteractAt < 5000) {
            if (s_Actor->m_bBodyHidden) {
                return Done({ { "hidden", true }, { "verified", "m_bBodyHidden" }, { "actor_name", ActorDisplayName(s_Actor) }, { "tries", p_State.m_InteractTries + 1 } });
            }
            return Running();
        }
        if (s_Actor->m_bBodyHidden) {
            return Done({ { "hidden", true }, { "verified", "m_bBodyHidden" }, { "actor_name", ActorDisplayName(s_Actor) }, { "tries", p_State.m_InteractTries + 1 } });
        }
        // Observed on 3.300.1.0: after a closet dump the body is gone from the world, but the
        // actor's m_bBodyHidden flag is not raised. If the drag ended while/after we held G,
        // the dump consumed the body -> treat it as hidden. Prefer the stronger evidence: the
        // game's own m_bIsBeingDumped flag was seen toggling during the hold.
        if (!s_Actor->m_bIsBeingDragged && !s_Actor->m_bIsBeingDumped) {
            return Done({
                { "hidden", true },
                { "verified", p_State.m_DumpSeen ? "dump_animation_seen" : "drag_ended_after_dump_hold" },
                { "dump_animation_seen", p_State.m_DumpSeen },
                { "m_bBodyHidden", false },
                { "actor_name", ActorDisplayName(s_Actor) },
                { "tries", p_State.m_InteractTries + 1 }
            });
        }
        // Still dragging the body: the G hold did not trigger the dump (focus was elsewhere).
        ++p_State.m_InteractTries;
        if (p_State.m_InteractTries >= p_Step.m_MaxTries) {
            return Fail(
                "Pressed G " + std::to_string(p_State.m_InteractTries) + " times at the dump spot " + FormatVec(s_DumpPos) +
                " while still dragging '" + ActorDisplayName(s_Actor) + "' - the dump did not start. Stand close, look at the container until the [G] DUMP prompt shows and HOLD G (~1.8 s) until the dump animation plays. Check get_interaction_prompt / screenshot."
            );
        }
        p_State.m_InteractPhase = 0;
        return Running();
    }

    std::string ToLowerCopyA(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    bool HeldItemMatchesSpec(const Step& p_Step, const GameplayTools::HeldItemInfo& p_Item) {
        if (!p_Item.m_HasItem) {
            return false;
        }
        if (p_Step.m_MatchFirearm && !p_Item.m_IsFirearm) {
            return false;
        }
        if (p_Step.m_ItemQuery.empty()) {
            return true;
        }
        const std::string s_Query = ToLowerCopyA(p_Step.m_ItemQuery);
        return ToLowerCopyA(p_Item.m_Title).find(s_Query) != std::string::npos ||
            ToLowerCopyA(p_Item.m_ItemId).find(s_Query) != std::string::npos;
    }

    std::string SeenItemsSummary(const StepState& p_State) {
        std::string s_Out;
        for (size_t i = 0; i < p_State.m_SeenItemTitles.size(); ++i) {
            if (i > 0) {
                s_Out += ", ";
            }
            s_Out += p_State.m_SeenItemTitles[i];
        }
        return s_Out.empty() ? "(none)" : s_Out;
    }

    TickResult TickEquipItem(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            const GameplayTools::HeldItemInfo s_Held = GameplayTools::GetHeldItemInfo();
            if (HeldItemMatchesSpec(p_Step, s_Held)) {
                return Done({
                    { "equipped", true },
                    { "already_equipped", true },
                    { "attempts", 0 },
                    { "item", GameplayTools::GetHeldItemJson() }
                });
            }
            if (IsPaused()) {
                return Fail(PausedMessage("equip_item cannot start right now"));
            }
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_ForegroundFails = 0;
            p_State.m_EquipAttempts = 0;
            p_State.m_SeenItemKeys.clear();
            p_State.m_SeenItemTitles.clear();
            if (!InputTools::InjectKeyTap("tab", 100, true)) {
                return Fail("Could not press Tab to open the inventory.");
            }
            p_State.m_PhaseAt = p_Now;
            p_State.m_Stage = 11;
            return Running();
        }

        if (!InputTools::EnsureForeground(true)) {
            if (!InputTools::StealFocusEnabled()) {
                return Fail("The HITMAN window is not in the foreground, so inventory input cannot be injected. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
            }
            if (++p_State.m_ForegroundFails > 60) {
                return Fail("The game window could not be brought to the foreground; cannot equip an item. Click the game window once or call focus_game.");
            }
            return Running();
        }
        p_State.m_ForegroundFails = 0;

        switch (p_State.m_Stage) {
            case 11: {
                if (p_Now - p_State.m_PhaseAt >= 750) {
                    InputTools::InjectKeyTap("enter", 100, true);
                    p_State.m_PhaseAt = p_Now;
                    p_State.m_Stage = 12;
                }
                return Running();
            }
            case 12: {
                if (p_Now - p_State.m_PhaseAt < 1050) {
                    return Running();
                }
                const GameplayTools::HeldItemInfo s_Held = GameplayTools::GetHeldItemInfo();
                if (HeldItemMatchesSpec(p_Step, s_Held)) {
                    return Done({
                        { "equipped", true },
                        { "already_equipped", false },
                        { "attempts", p_State.m_EquipAttempts + 1 },
                        { "item", GameplayTools::GetHeldItemJson() }
                    });
                }
                ++p_State.m_EquipAttempts;
                const std::string s_Title = s_Held.m_HasItem
                    ? (s_Held.m_Title.empty() ? std::string("(unnamed item)") : s_Held.m_Title)
                    : std::string("(empty hand)");
                const std::string s_Key = s_Held.m_HasItem
                    ? (!s_Held.m_ItemId.empty() ? s_Held.m_ItemId : ToLowerCopyA(s_Title))
                    : std::string("(empty)");
                if (std::find(p_State.m_SeenItemKeys.begin(), p_State.m_SeenItemKeys.end(), s_Key) != p_State.m_SeenItemKeys.end()) {
                    return Fail(
                        "Could not find an item matching " + (p_Step.m_ItemQuery.empty() ? std::string("any firearm") : "'" + p_Step.m_ItemQuery + "'") +
                        " in the inventory: wrapped around after " + std::to_string(p_State.m_EquipAttempts) +
                        " equip(s). Items seen: " + SeenItemsSummary(p_State) +
                        ". Check the exact item name with get_player_inventory/list_items; the item may not be in the player's inventory."
                    );
                }
                p_State.m_SeenItemKeys.push_back(s_Key);
                p_State.m_SeenItemTitles.push_back(s_Title);
                if (p_State.m_EquipAttempts >= p_Step.m_MaxCycles) {
                    return Fail(
                        "Could not find an item matching " + (p_Step.m_ItemQuery.empty() ? std::string("any firearm") : "'" + p_Step.m_ItemQuery + "'") +
                        " after equipping " + std::to_string(p_State.m_EquipAttempts) +
                        " inventory slot(s). Items seen: " + SeenItemsSummary(p_State) + "."
                    );
                }
                if (!InputTools::InjectKeyTap("tab", 100, true)) {
                    return Fail("Could not press Tab to open the inventory.");
                }
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 13;
                return Running();
            }
            case 13: {
                if (p_Now - p_State.m_PhaseAt >= 750) {
                    InputTools::InjectKeyTap("right", 100, true);
                    p_State.m_PhaseAt = p_Now;
                    p_State.m_Stage = 14;
                }
                return Running();
            }
            case 14: {
                if (p_Now - p_State.m_PhaseAt >= 350) {
                    InputTools::InjectKeyTap("enter", 100, true);
                    p_State.m_PhaseAt = p_Now;
                    p_State.m_Stage = 12;
                }
                return Running();
            }
            default:
                return Fail("Internal equip_item state error.");
        }
    }

    // Throw a held throwable (Remote Explosive, Flash Grenade, Coin, brick, ...).
    // HITMAN throwables do nothing on a plain left click: the throw-aim stance has to be
    // entered first by holding right mouse (the trajectory arc appears), then left click
    // releases the throw. Remote explosives put an "Explosive Detonator" in the hand after
    // the throw; a left click while holding the detonator triggers it (optional `detonate`).
    TickResult TickThrowItem(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 10;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_ForegroundFails = 0;
            p_State.m_ThrowTries = 0;
            p_State.m_DetonateTries = 0;
            p_State.m_ThrowVerifyAt = 0;
            p_State.m_DetonateAt = 0;
            p_State.m_HeldBeforeEntity = 0;
            p_State.m_HeldBeforeItemId.clear();
            p_State.m_HeldBeforeTitle.clear();
            p_State.m_DetonatorItemId.clear();
            p_State.m_DetonatorTitle.clear();
            p_State.m_ThrowResult = nullptr;
            p_State.m_LmbDown = false;
            p_State.m_RmbDown = false;
        }
        if (IsPaused()) {
            return Fail(PausedMessage("throwing cannot start right now"));
        }
        if (!InputTools::EnsureForeground(true)) {
            if (!InputTools::StealFocusEnabled()) {
                return Fail("The HITMAN window is not in the foreground, so mouse input cannot be injected cleanly. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
            }
            if (++p_State.m_ForegroundFails > 60) {
                return Fail("The game window could not be brought to the foreground; cannot inject mouse input. Click the game window once or call focus_game.");
            }
            return Running();
        }
        p_State.m_ForegroundFails = 0;

        SVector3 s_Target{};
        const bool s_HasTarget = p_Step.m_Target.IsSet();

        switch (p_State.m_Stage) {
            case 10: {
                const GameplayTools::HeldItemInfo s_Held = GameplayTools::GetHeldItemInfo();
                if (!p_Step.m_ItemQuery.empty() && !HeldItemMatchesSpec(p_Step, s_Held)) {
                    if (!s_Held.m_HasItem) {
                        return Fail("No item is in hand for throw_item (query '" + p_Step.m_ItemQuery +
                            "'). Pass 'query' to the throw_item tool so it equips the item first, or add an equip_item step before throw_item.");
                    }
                    return Fail("The item in hand is '" + s_Held.m_Title + "' but throw_item requested '" + p_Step.m_ItemQuery +
                        "'. Add an equip_item step before throw_item (the throw_item tool equips automatically when 'query' is passed).");
                }
                if (!s_Held.m_HasItem) {
                    return Fail("No item is in hand. Pass 'query' (e.g. 'Remote Explosive', 'Flash Grenade', 'Coin') so throw_item equips it first, or call equip_item first.");
                }
                if (s_Held.m_IsFirearm) {
                    return Fail("The item in hand ('" + s_Held.m_Title + "') is a firearm. throw_item is for throwables/explosives; use shoot to fire a gun, or pass query / equip a throwable first.");
                }
                if (!s_Held.m_Holdable) {
                    return Fail("The item in hand ('" + s_Held.m_Title + "') is not a throwable item (holdable=false). If it is a detonator, press left mouse button to trigger it (mouse_button {button:\"left\", action:\"click\"}); to blow up a Remote Explosive, throw the explosive first with throw_item {query:\"Remote Explosive\"}.");
                }
                p_State.m_HeldBeforeEntity = s_Held.m_EntityId;
                p_State.m_HeldBeforeItemId = s_Held.m_ItemId;
                p_State.m_HeldBeforeTitle = s_Held.m_Title;
                p_State.m_Stage = 1;
                p_State.m_Phase = 0;
                return Running();
            }
            case 1: {
                // Optional pre-alignment at the target before raising the throw stance.
                if (!s_HasTarget) {
                    p_State.m_Stage = 2;
                    return Running();
                }
                if (!ResolveTarget(p_Step.m_Target, s_Target)) {
                    return Fail("Throw target actor was not found (it may have despawned or died).");
                }
                AimStepResult s_Aim = AimControllerTick(p_State, s_Target, p_Step.m_ToleranceDeg, p_Now);
                if (s_Aim.m_Failed) {
                    return Fail(s_Aim.m_Error);
                }
                if (s_Aim.m_Done) {
                    p_State.m_Stage = 2;
                    p_State.m_Phase = 0;
                }
                return Running();
            }
            case 2: {
                // Enter the throw-aim stance: hold right mouse (trajectory arc appears).
                if (!p_State.m_RmbDown) {
                    InputTools::InjectMouseButton("right", true);
                    p_State.m_RmbDown = true;
                    // The stance changes the camera zoom/sensitivity; re-learn the calibration.
                    p_State.m_CalibYawExpected = 0.0f;
                    p_State.m_CalibYawMeasured = 0.0f;
                    p_State.m_CalibPitchExpected = 0.0f;
                    p_State.m_CalibPitchMeasured = 0.0f;
                    p_State.m_CalibStartedAt = p_Now;
                }
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 3;
                return Running();
            }
            case 3: {
                // Settle in the stance while fine-tuning the aim, then pull the trigger.
                const uint64_t s_Settle = static_cast<uint64_t>(p_Step.m_AimSettleMs);
                if (s_HasTarget) {
                    if (!ResolveTarget(p_Step.m_Target, s_Target)) {
                        ReleaseShootButtons(p_State);
                        return Fail("Throw target actor was not found while aiming.");
                    }
                    AimStepResult s_Aim = AimControllerTick(p_State, s_Target, p_Step.m_ToleranceDeg, p_Now);
                    if (s_Aim.m_Failed) {
                        ReleaseShootButtons(p_State);
                        return Fail(s_Aim.m_Error);
                    }
                    if (!s_Aim.m_Done || (p_Now - p_State.m_PhaseAt) < s_Settle) {
                        return Running();
                    }
                }
                else if ((p_Now - p_State.m_PhaseAt) < s_Settle) {
                    return Running();
                }
                InputTools::InjectMouseButton("left", true);
                p_State.m_LmbDown = true;
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 4;
                return Running();
            }
            case 4: {
                // Hold the trigger briefly (a longer hold helps if the first try was swallowed).
                const uint64_t s_Hold = static_cast<uint64_t>(p_Step.m_HoldMs + p_State.m_ThrowTries * 80);
                if ((p_Now - p_State.m_PhaseAt) < s_Hold) {
                    return Running();
                }
                if (p_State.m_LmbDown) {
                    InputTools::InjectMouseButton("left", false);
                    p_State.m_LmbDown = false;
                }
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 5;
                return Running();
            }
            case 5: {
                // Let the throw animation play, release the stance, then verify.
                if ((p_Now - p_State.m_PhaseAt) < 300) {
                    return Running();
                }
                if (p_State.m_RmbDown) {
                    InputTools::InjectMouseButton("right", false);
                    p_State.m_RmbDown = false;
                }
                p_State.m_ThrowVerifyAt = p_Now;
                p_State.m_Stage = 6;
                return Running();
            }
            case 6: {
                const uint64_t s_WindowMs = 2200;
                const GameplayTools::HeldItemInfo s_NowHeld = GameplayTools::GetHeldItemInfo();
                const bool s_LeftHand = !s_NowHeld.m_HasItem ||
                    s_NowHeld.m_ItemId != p_State.m_HeldBeforeItemId ||
                    s_NowHeld.m_Title != p_State.m_HeldBeforeTitle ||
                    (s_NowHeld.m_EntityId != 0 && p_State.m_HeldBeforeEntity != 0 && s_NowHeld.m_EntityId != p_State.m_HeldBeforeEntity);
                if (s_LeftHand) {
                    // The item left the hand. Give the throw a moment to fly/land and the
                    // game to put a detonator (remote explosives) in hand before reporting.
                    ++p_State.m_ThrowTries;
                    p_State.m_ThrowVerifyAt = p_Now;
                    p_State.m_Stage = 11;
                    return Running();
                }
                if ((p_Now - p_State.m_ThrowVerifyAt) < s_WindowMs) {
                    return Running();
                }
                // The item is still in hand: the click was swallowed or the stance did not register.
                ++p_State.m_ThrowTries;
                if (p_State.m_ThrowTries >= p_Step.m_MaxTries) {
                    ReleaseShootButtons(p_State);
                    return Fail("The item did not leave the hand after " + std::to_string(p_State.m_ThrowTries) +
                        " attempt(s); still holding '" + s_NowHeld.m_Title + "'. The game may be paused or in an animation, or the throw stance did not register. Wait a moment and retry, or call cancel_action / use mouse_button right down + left click manually.");
                }
                ReleaseShootButtons(p_State);
                p_State.m_Stage = 2;
                p_State.m_Phase = 0;
                p_State.m_PhaseAt = p_Now;
                return Running();
            }
            case 11: {
                // Short settle so the thrown item has flown / landed and the game has put a
                // detonator in hand (remote explosives) before sampling the final state.
                if ((p_Now - p_State.m_ThrowVerifyAt) < 1000) {
                    return Running();
                }
                const GameplayTools::HeldItemInfo s_AfterHeld = GameplayTools::GetHeldItemInfo();
                nlohmann::json s_Result;
                s_Result["thrown"] = true;
                s_Result["item"] = {
                    { "title", p_State.m_HeldBeforeTitle },
                    { "item_id", p_State.m_HeldBeforeItemId }
                };
                s_Result["attempts"] = p_State.m_ThrowTries;
                s_Result["verified"] = s_AfterHeld.m_HasItem ? "held_item_changed" : "hand_empty";
                s_Result["input_accepted"] = true;
                s_Result["held_item_after"] = s_AfterHeld.m_HasItem ? GameplayTools::GetHeldItemJson() : nlohmann::json(nullptr);
                s_Result["now_holding"] = s_AfterHeld.m_HasItem ? nlohmann::json(s_AfterHeld.m_Title) : nlohmann::json(nullptr);
                if (const nlohmann::json s_World = GameplayTools::FindNearestItemWithItemIdJson(p_State.m_HeldBeforeItemId); !s_World.is_null()) {
                    s_Result["thrown_item_world"] = s_World;
                }
                if (s_HasTarget) {
                    SVector3 s_AimPoint{};
                    if (ResolveTarget(p_Step.m_Target, s_AimPoint)) {
                        CameraView s_Camera;
                        if (GetCameraView(s_Camera)) {
                            s_Result["aim"] = {
                                { "aligned", true },
                                { "target", VecJson(s_AimPoint) },
                                { "camera_forward", VecJson(s_Camera.Forward) }
                            };
                        }
                    }
                }
                const std::string s_AfterLower = ToLowerCopyA(s_AfterHeld.m_Title);
                const bool s_IsDetonator = s_AfterHeld.m_HasItem && s_AfterLower.find("detonat") != std::string::npos;
                s_Result["detonator_ready"] = s_IsDetonator;
                if (s_IsDetonator) {
                    s_Result["detonator"] = {
                        { "title", s_AfterHeld.m_Title },
                        { "item_id", s_AfterHeld.m_ItemId }
                    };
                }
                if (!p_Step.m_Detonate) {
                    if (s_IsDetonator) {
                        s_Result["note"] = "You are now holding the detonator '" + s_AfterHeld.m_Title +
                            "'. Nothing is triggered automatically - left-click (mouse_button {button:\"left\", action:\"click\"}) whenever you want to detonate; move to a safe distance first.";
                    }
                    return Done(s_Result);
                }
                p_State.m_ThrowResult = s_Result;
                p_State.m_DetonatorItemId = s_AfterHeld.m_ItemId;
                p_State.m_DetonatorTitle = s_AfterHeld.m_Title;
                if (!s_IsDetonator) {
                    s_Result["detonate_requested"] = true;
                    s_Result["detonated"] = false;
                    s_Result["detonate_verified"] = nullptr;
                    s_Result["detonate_skipped"] = "no_detonator_in_hand";
                    s_Result["note"] = s_AfterHeld.m_HasItem
                        ? "Thrown '" + p_State.m_HeldBeforeTitle + "', but the item now in hand ('" + s_AfterHeld.m_Title + "') is not a detonator; nothing was detonated."
                        : "Thrown '" + p_State.m_HeldBeforeTitle + "', but no detonator is in hand; nothing was detonated.";
                    return Done(s_Result);
                }
                p_State.m_DetonateAt = p_Now + static_cast<uint64_t>(p_Step.m_DetonateDelayMs);
                p_State.m_DetonateTries = 0;
                p_State.m_Stage = 7;
                return Running();
            }
            case 7: {
                // Wait the detonate delay, make sure the detonator is still in hand, then click.
                if (p_Now < p_State.m_DetonateAt) {
                    return Running();
                }
                const GameplayTools::HeldItemInfo s_NowHeld = GameplayTools::GetHeldItemInfo();
                if (!s_NowHeld.m_HasItem || s_NowHeld.m_ItemId != p_State.m_DetonatorItemId) {
                    nlohmann::json s_Result = p_State.m_ThrowResult;
                    s_Result["detonate_requested"] = true;
                    s_Result["detonated"] = true;
                    s_Result["detonate_verified"] = "detonator_gone_before_trigger";
                    s_Result["held_item_after_detonation"] = GameplayTools::GetHeldItemJson();
                    s_Result["note"] = "Thrown '" + p_State.m_HeldBeforeTitle + "'. The detonator left the hand before the trigger click (it may already have been triggered).";
                    return Done(s_Result);
                }
                InputTools::InjectMouseButton("left", true);
                p_State.m_LmbDown = true;
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 8;
                return Running();
            }
            case 8: {
                if ((p_Now - p_State.m_PhaseAt) < static_cast<uint64_t>(p_Step.m_HoldMs)) {
                    return Running();
                }
                if (p_State.m_LmbDown) {
                    InputTools::InjectMouseButton("left", false);
                    p_State.m_LmbDown = false;
                }
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 9;
                return Running();
            }
            case 9: {
                // Verify the detonation: the detonator is consumed from the hand.
                const GameplayTools::HeldItemInfo s_NowHeld = GameplayTools::GetHeldItemInfo();
                const bool s_Consumed = !s_NowHeld.m_HasItem || s_NowHeld.m_ItemId != p_State.m_DetonatorItemId;
                if (s_Consumed) {
                    nlohmann::json s_Result = p_State.m_ThrowResult;
                    s_Result["detonate_requested"] = true;
                    s_Result["detonated"] = true;
                    s_Result["detonate_verified"] = "detonator_consumed";
                    s_Result["held_item_after_detonation"] = GameplayTools::GetHeldItemJson();
                    s_Result["note"] = "Thrown '" + p_State.m_HeldBeforeTitle + "' and detonated it.";
                    return Done(s_Result);
                }
                if ((p_Now - p_State.m_PhaseAt) < 1800) {
                    return Running();
                }
                ++p_State.m_DetonateTries;
                if (p_State.m_DetonateTries >= 3) {
                    nlohmann::json s_Result = p_State.m_ThrowResult;
                    s_Result["detonate_requested"] = true;
                    s_Result["detonated"] = false;
                    s_Result["detonate_verified"] = nullptr;
                    s_Result["detonate_attempts"] = p_State.m_DetonateTries;
                    s_Result["held_item_after"] = GameplayTools::GetHeldItemJson();
                    s_Result["note"] = "Thrown '" + p_State.m_HeldBeforeTitle + "', but the detonator is still in hand after " +
                        std::to_string(p_State.m_DetonateTries) +
                        " left click(s). The click may have been swallowed by an animation or the game is paused; click again with mouse_button {button:\"left\", action:\"click\"}.";
                    return Done(s_Result);
                }
                p_State.m_DetonateAt = p_Now + 400;
                p_State.m_Stage = 7;
                return Running();
            }
            default:
                return Fail("Internal throw_item state error.");
        }
    }

    TickResult TickShoot(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 10; // first make sure a firearm is actually in hand
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_AutoEquipped = false;
            p_State.m_StuckTries = 0;
        }
        // Stages 11-14 intentionally open the inventory UI (Tab), which pauses the game while it
        // is open; only treat a paused game as an error outside those auto-draw stages.
        if (IsPaused() && p_State.m_Stage < 10) {
            return Fail(PausedMessage("shooting cannot start right now"));
        }
        if (!InputTools::EnsureForeground(true)) {
            if (!InputTools::StealFocusEnabled()) {
                return Fail("The HITMAN window is not in the foreground, so mouse input cannot be injected cleanly. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
            }
            if (++p_State.m_ForegroundFails > 60) {
                return Fail("The game window could not be brought to the foreground; cannot inject mouse input. Click the game window once or call focus_game.");
            }
            return Running();
        }
        p_State.m_ForegroundFails = 0;

        SVector3 s_Target{};
        const bool s_HasTarget = p_Step.m_Target.IsSet();
        if (s_HasTarget && !p_Step.m_UseAim) {
            // A target without aiming still needs its coordinates for the aim stage.
            if (!ResolveTarget(p_Step.m_Target, s_Target)) {
                return Fail("Shoot target actor was not found (it may have despawned or died).");
            }
        }

        // Stages 10-14: get the gun out before aiming. A holstered pistol does NOT come out on
        // right-click - RMB only zooms. So open
        // the inventory (Tab), equip the selected slot (Enter) and, if that is not a firearm,
        // cycle through the slots (Tab -> Right -> Enter) until a gun is in hand.
        if (p_State.m_Stage >= 10) {
            switch (p_State.m_Stage) {
                case 10: {
                    if (GameplayTools::IsHoldingFirearm()) {
                        p_State.m_Stage = 1;
                        p_State.m_Phase = 0;
                        return Running();
                    }
                    if (IsPaused()) {
                        return Fail(PausedMessage("shooting cannot start right now"));
                    }
                    p_State.m_DeadlineAt += 25000; // inventory equipping/cycling needs a few seconds
                    p_State.m_AutoEquipped = true;
                    p_State.m_StuckTries = 0;
                    InputTools::InjectKeyTap("tab", 100, true);
                    p_State.m_PhaseAt = p_Now;
                    p_State.m_Stage = 11;
                    return Running();
                }
                case 11: {
                    if (p_Now - p_State.m_PhaseAt >= 750) {
                        InputTools::InjectKeyTap("enter", 100, true);
                        p_State.m_PhaseAt = p_Now;
                        p_State.m_Stage = 12;
                    }
                    return Running();
                }
                case 12: {
                    if (p_Now - p_State.m_PhaseAt >= 1050) {
                        if (GameplayTools::IsHoldingFirearm()) {
                            p_State.m_Stage = 1;
                            p_State.m_Phase = 0;
                            return Running();
                        }
                        if (p_State.m_StuckTries >= 12) {
                            return Fail("Could not draw a firearm: no gun was found in hand after equipping the selected inventory slot and cycling through the whole inventory. The player may have no firearm in inventory.");
                        }
                        ++p_State.m_StuckTries;
                        InputTools::InjectKeyTap("tab", 100, true);
                        p_State.m_PhaseAt = p_Now;
                        p_State.m_Stage = 13;
                    }
                    return Running();
                }
                case 13: {
                    if (p_Now - p_State.m_PhaseAt >= 750) {
                        InputTools::InjectKeyTap("right", 100, true);
                        p_State.m_PhaseAt = p_Now;
                        p_State.m_Stage = 14;
                    }
                    return Running();
                }
                case 14: {
                    if (p_Now - p_State.m_PhaseAt >= 350) {
                        InputTools::InjectKeyTap("enter", 100, true);
                        p_State.m_PhaseAt = p_Now;
                        p_State.m_Stage = 12;
                    }
                    return Running();
                }
                default: break;
            }
        }

        switch (p_State.m_Stage) {
            case 1: {
                // Initial alignment before raising the weapon.
                if (!s_HasTarget) {
                    p_State.m_Stage = 2;
                    return Running();
                }
                if (!ResolveTarget(p_Step.m_Target, s_Target)) {
                    return Fail("Shoot target actor was not found (it may have despawned or died).");
                }
                AimStepResult s_Aim = AimControllerTick(p_State, s_Target, p_Step.m_ToleranceDeg, p_Now);
                if (s_Aim.m_Failed) {
                    return Fail(s_Aim.m_Error);
                }
                if (s_Aim.m_Done) {
                    p_State.m_Stage = 2;
                    p_State.m_Phase = 0;
                }
                return Running();
            }
            case 2: {
                if (p_Step.m_UseAim && !p_State.m_RmbDown) {
                    InputTools::InjectMouseButton("right", true);
                    p_State.m_RmbDown = true;
                    // Aiming usually zooms the camera, which changes degrees per mouse count;
                    // reset the calibration window so the smooth controller re-learns it.
                    p_State.m_CalibYawExpected = 0.0f;
                    p_State.m_CalibYawMeasured = 0.0f;
                    p_State.m_CalibPitchExpected = 0.0f;
                    p_State.m_CalibPitchMeasured = 0.0f;
                    p_State.m_CalibStartedAt = p_Now;
                }
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 3;
                return Running();
            }
            case 3: {
                // Keep smoothly fine-tuning during the zoom/settle window instead of
                // freezing the aim; only proceed to fire when both settled and aligned.
                const bool s_Settled = p_Now - p_State.m_PhaseAt >= static_cast<uint64_t>(p_Step.m_AimSettleMs);
                if (s_HasTarget) {
                    if (!ResolveTarget(p_Step.m_Target, s_Target)) {
                        return Fail("Shoot target actor was not found while aiming.");
                    }
                    AimStepResult s_Aim = AimControllerTick(p_State, s_Target, p_Step.m_ToleranceDeg, p_Now);
                    if (s_Aim.m_Failed) {
                        return Fail(s_Aim.m_Error);
                    }
                    if (!s_Aim.m_Done || !s_Settled) {
                        return Running();
                    }
                }
                else if (!s_Settled) {
                    return Running();
                }
                p_State.m_Stage = 4;
                p_State.m_RoundsDone = 0;
                p_State.m_TotalAmmoStart = -1;
                p_State.m_NextFireAt = p_Now;
                return Running();
            }
            case 4: {
                const GameplayTools::HeldFirearmInfo s_Ammo = GameplayTools::GetHeldFirearmInfo();
                if (p_State.m_TotalAmmoStart < 0 && s_Ammo.m_Valid) {
                    p_State.m_TotalAmmoStart = s_Ammo.m_BulletsInMagazine + s_Ammo.m_AmmoInPocket;
                }
                const int s_Fired = !s_Ammo.m_Valid ? p_State.m_RoundsDone
                    : (s_Ammo.m_InfiniteAmmo ? p_State.m_RoundsDone
                        : (p_State.m_TotalAmmoStart >= 0 ? p_State.m_TotalAmmoStart - (s_Ammo.m_BulletsInMagazine + s_Ammo.m_AmmoInPocket) : p_State.m_RoundsDone));
                if (s_Fired >= p_Step.m_Rounds) {
                    ReleaseShootButtons(p_State);
                    p_State.m_AmmoEmpty = false;
                    p_State.m_PhaseAt = p_Now;
                    p_State.m_Stage = 6; // let the last shot settle before reading ammo_after
                    return Running();
                }
                if (!s_Ammo.m_Valid) {
                    return Fail("No firearm is in hand while shooting (it may have been dropped or holstered). Call shoot again or equip_item first.");
                }
                if (s_Ammo.m_BulletsInMagazine <= 0) {
                    const bool s_HasReserve = s_Ammo.m_InfiniteAmmo || s_Ammo.m_AmmoInPocket > 0;
                    if (!s_HasReserve || p_State.m_ReloadTries >= 3) {
                        if (s_Fired == 0) {
                            return Fail(
                                s_HasReserve
                                    ? "The firearm stayed empty after 3 reload attempts. Check that the game is unpaused and the weapon can reload, or equip another weapon with equip_item."
                                    : "The firearm is empty: 0 rounds in the magazine and 0 in reserve ammo. Equip another weapon with equip_item or use a different approach."
                            );
                        }
                        ReleaseShootButtons(p_State);
                        p_State.m_AmmoEmpty = true;
                        p_State.m_PhaseAt = p_Now;
                        p_State.m_Stage = 6;
                        return Running();
                    }
                    if (p_State.m_LmbDown) {
                        InputTools::InjectMouseButton("left", false);
                        p_State.m_LmbDown = false;
                    }
                    ++p_State.m_ReloadTries;
                    ++p_State.m_Reloads;
                    InputTools::InjectKeyTap("r", 100, true);
                    p_State.m_PhaseAt = p_Now;
                    p_State.m_Stage = 5;
                    return Running();
                }
                p_State.m_ReloadTries = 0;
                if (p_State.m_LmbDown) {
                    if (p_Now - p_State.m_PhaseAt >= static_cast<uint64_t>(p_Step.m_HoldMs)) {
                        InputTools::InjectMouseButton("left", false);
                        p_State.m_LmbDown = false;
                        p_State.m_PhaseAt = p_Now;
                        p_State.m_Stage = 7; // verify the shot actually consumed a round
                    }
                }
                else if (p_Now >= p_State.m_NextFireAt) {
                    // Capture the magazine count BEFORE pulling the trigger: the game may apply
                    // the decrement while the trigger is still held (before we release it).
                    p_State.m_MagBeforeShot = s_Ammo.m_BulletsInMagazine;
                    InputTools::InjectMouseButton("left", true);
                    p_State.m_LmbDown = true;
                    p_State.m_PhaseAt = p_Now;
                }
                return Running();
            }
            case 7: {
                // Verify the trigger pull actually fired a round (magazine count dropped) before
                // counting it. A click during a reload/animation can be swallowed by the game;
                // retry the same round a few times instead of over-reporting rounds_fired.
                // The game takes ~0.4 s after the click to apply the magazine decrement, so wait
                // long enough before deciding the shot did not happen.
                if (p_Now - p_State.m_PhaseAt < 420) {
                    return Running();
                }
                const GameplayTools::HeldFirearmInfo s_Ammo = GameplayTools::GetHeldFirearmInfo();
                if (!s_Ammo.m_Valid) {
                    return Fail("No firearm is in hand after firing (it may have been dropped or holstered).");
                }
                if (s_Ammo.m_BulletsInMagazine < p_State.m_MagBeforeShot) {
                    ++p_State.m_RoundsDone;
                    p_State.m_MissedShots = 0;
                    p_State.m_NextFireAt = p_Now + static_cast<uint64_t>(p_Step.m_GapMs);
                    p_State.m_Stage = 4;
                    return Running();
                }
                ++p_State.m_MissedShots;
                if (p_State.m_MissedShots >= 5) {
                    return Fail("The firearm did not fire after 5 trigger pulls (the magazine stayed at " + std::to_string(s_Ammo.m_BulletsInMagazine) + " rounds). The gun may be jammed/disabled by the current animation; call cancel_action and try again or use another weapon.");
                }
                p_State.m_NextFireAt = p_Now;
                p_State.m_PhaseAt = p_Now;
                p_State.m_Stage = 4;
                return Running();
            }
            case 5: {
                // An empty magazine triggered a reload (R) in stage 4; wait for the magazine to fill.
                const GameplayTools::HeldFirearmInfo s_Ammo = GameplayTools::GetHeldFirearmInfo();
                if (!s_Ammo.m_Valid) {
                    return Fail("No firearm is in hand while reloading (it may have been dropped or holstered).");
                }
                if (s_Ammo.m_BulletsInMagazine > 0) {
                    p_State.m_ReloadTries = 0;
                    p_State.m_NextFireAt = p_Now;
                    p_State.m_PhaseAt = p_Now;
                    p_State.m_Stage = 4;
                    return Running();
                }
                if (p_Now - p_State.m_PhaseAt >= 3200) {
                    return Fail(
                        "Reload did not add any rounds after 3.2 seconds (magazine " + std::to_string(s_Ammo.m_BulletsInMagazine) + "/" + std::to_string(s_Ammo.m_MagazineCapacity) +
                        ", in pocket " + std::to_string(s_Ammo.m_AmmoInPocket) + "). The reload may have been interrupted or blocked; call cancel_action, then reload manually or equip another weapon."
                    );
                }
                return Running();
            }
            case 6: {
                // Short settle window so the game has applied the last shot before we report ammo_after.
                if (p_Now - p_State.m_PhaseAt < 350) {
                    return Running();
                }
                const GameplayTools::HeldFirearmInfo s_Ammo = GameplayTools::GetHeldFirearmInfo();
                int s_RoundsFired = p_State.m_RoundsDone;
                if (s_Ammo.m_Valid && !s_Ammo.m_InfiniteAmmo && p_State.m_TotalAmmoStart >= 0) {
                    // Ground truth: every bullet fired reduces magazine + reserve by one.
                    s_RoundsFired = (std::max)(0, p_State.m_TotalAmmoStart - (s_Ammo.m_BulletsInMagazine + s_Ammo.m_AmmoInPocket));
                }
                nlohmann::json s_Result = {
                    { "rounds_fired", s_RoundsFired },
                    { "rounds_requested", p_Step.m_Rounds },
                    { "used_aim", p_Step.m_UseAim },
                    { "had_target", s_HasTarget },
                    { "auto_equipped_weapon", p_State.m_AutoEquipped },
                    { "reloads", p_State.m_Reloads },
                    { "ammo_after", GameplayTools::GetHeldFirearmAmmoJson() }
                };
                if (p_State.m_AmmoEmpty) {
                    s_Result["ammo_empty"] = true;
                    s_Result["note"] = "Stopped early: the firearm is empty (no usable reserve ammo). Equip another weapon with equip_item if you need more shots.";
                }
                return Done(std::move(s_Result));
            }
            default:
                return Fail("Internal shoot state error.");
        }
    }

    TickResult TickFollowActor(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        if (p_State.m_Stage == 0) {
            p_State.m_Stage = 1;
            p_State.m_DeadlineAt = p_Now + static_cast<uint64_t>(p_Step.m_TimeoutMs);
            p_State.m_AnchorPos = SVector3{};
            p_State.m_AnchorAt = p_Now;
            p_State.m_NextStuckCheck = p_Now + 900;
            p_State.m_StuckTries = 0;
            p_State.m_UnstickFrames = 0;
        }
        if (IsPaused()) {
            return Fail(PausedMessage("following an actor cannot run right now"));
        }
        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_Position{};
        if (!GetPlayerSpatial(s_Spatial, s_Position)) {
            return Fail("No local player is available right now.");
        }
        SVector3 s_TargetPoint{};
        if (!ResolveTarget(p_Step.m_Target, s_TargetPoint)) {
            ReleaseMoveKeys(p_State);
            return Fail("Follow target actor was not found (it may have despawned or died). Re-query with get_actors.");
        }
        const float s_Dx = s_TargetPoint.x - s_Position.x;
        const float s_Dy = s_TargetPoint.y - s_Position.y;
        const float s_Dist = std::hypot(s_Dx, s_Dy);
        if (s_Dist <= p_Step.m_FollowDistance) {
            ReleaseMoveKeys(p_State);
            return Done({
                { "reached", true },
                { "distance", s_Dist },
                { "follow_distance", p_Step.m_FollowDistance },
                { "target_position", VecJson(s_TargetPoint) },
                { "player_position", VecJson(s_Position) },
                { "stuck_attempts", p_State.m_StuckTries }
            });
        }
        if (!InputTools::EnsureForeground(true)) {
            if (!InputTools::StealFocusEnabled()) {
                return Fail("The HITMAN window is not in the foreground, so following cannot inject movement input. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
            }
            if (++p_State.m_ForegroundFails > 60) {
                return Fail("The game window could not be brought to the foreground; cannot inject movement input.");
            }
            return Running();
        }
        p_State.m_ForegroundFails = 0;
        if (p_State.m_UnstickFrames > 0) {
            --p_State.m_UnstickFrames;
            if (p_State.m_UnstickFrames == 0) {
                ReleaseMoveKeys(p_State);
                p_State.m_AnchorPos = s_Position;
                p_State.m_AnchorAt = p_Now;
                p_State.m_NextStuckCheck = p_Now + 900;
            }
            return Running();
        }
        if (p_Now >= p_State.m_NextStuckCheck) {
            const float s_Moved = std::hypot(s_Position.x - p_State.m_AnchorPos.x, s_Position.y - p_State.m_AnchorPos.y);
            if (p_State.m_WDown && s_Moved < 0.15f) {
                ReleaseMoveKeys(p_State);
                ++p_State.m_StuckTries;
                if (p_State.m_StuckTries >= 4) {
                    return Fail(
                        "Stuck while following (" + FormatVec(s_Position) + "); target is " + std::to_string(s_Dist) +
                        " m away. Something is blocking a straight-line follow (wall/crate/door/floor). Use walk_to_xyz to the target's position or cancel_action and route around manually."
                    );
                }
                p_State.m_StrafeDir = (p_State.m_StuckTries % 2 == 1) ? 1 : -1;
                InputTools::InjectKey("s", true);
                p_State.m_BackDown = true;
                InputTools::InjectKey(p_State.m_StrafeDir > 0 ? "d" : "a", true);
                p_State.m_StrafeDown = true;
                p_State.m_UnstickFrames = 26 + (std::min)(p_State.m_StuckTries, 2) * 10;
                p_State.m_AnchorPos = s_Position;
                p_State.m_AnchorAt = p_Now;
                p_State.m_NextStuckCheck = p_Now + 900;
                return Running();
            }
            p_State.m_AnchorPos = s_Position;
            p_State.m_AnchorAt = p_Now;
            p_State.m_NextStuckCheck = p_Now + 900;
        }
        CameraView s_Camera;
        if (!GetCameraView(s_Camera)) {
            return Fail("No active camera is available.");
        }
        const float s_Dt = FrameDeltaSeconds(p_State, p_Now);
        UpdateSmoothCalibration(p_State, s_Camera, p_Now);
        const float s_DesiredYaw = std::atan2f(s_Dy, s_Dx) * c_Rad2Deg;
        const float s_YawError = WrapDeg(s_DesiredYaw - s_Camera.YawDeg);
        constexpr float s_Tau = 0.055f;
        constexpr float s_MaxSpeedDegPerSec = 420.0f;
        const float s_Alpha = 1.0f - std::exp(-s_Dt / s_Tau);
        const float s_MaxStep = s_MaxSpeedDegPerSec * s_Dt;
        const float s_YawStep = ClampF(s_YawError * s_Alpha, -s_MaxStep, s_MaxStep);
        InjectSmoothTurn(p_State, s_YawStep, 0.0f, 64);
        if (!p_State.m_WDown) {
            if (std::abs(s_YawError) <= 35.0f) {
                InputTools::InjectKey("w", true);
                p_State.m_WDown = true;
            }
        }
        else if (std::abs(s_YawError) > 50.0f) {
            InputTools::InjectKey("w", false);
            p_State.m_WDown = false;
        }
        if (p_Step.m_Run && !p_State.m_ShiftDown) {
            InputTools::InjectKey("shift", true);
            p_State.m_ShiftDown = true;
        }
        return Running();
    }

    TickResult TickSimpleStep(Step& p_Step, StepState& p_State, const uint64_t p_Now) {
        switch (p_Step.m_Type) {
            case StepType::Key: {
                if (p_State.m_Stage == 0) {
                    if (p_Step.m_Action != "up" && !InputTools::EnsureForeground(true)) {
                        return Fail("The HITMAN window is not in the foreground, so key input cannot be injected. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
                    }
                    if (p_Step.m_Action == "down") {
                        if (!InputTools::InjectKey(p_Step.m_Key, true)) return Fail("Unknown key name: '" + p_Step.m_Key + "'.");
                        return Done({ { "key", p_Step.m_Key }, { "action", "down" } });
                    }
                    if (p_Step.m_Action == "up") {
                        if (!InputTools::InjectKey(p_Step.m_Key, false)) return Fail("Unknown key name: '" + p_Step.m_Key + "'.");
                        return Done({ { "key", p_Step.m_Key }, { "action", "up" } });
                    }
                    if (!InputTools::InjectKeyTap(p_Step.m_Key, static_cast<uint64_t>(p_Step.m_HoldMs), true)) {
                        return Fail("Unknown key name: '" + p_Step.m_Key + "'.");
                    }
                    p_State.m_Stage = 1;
                    p_State.m_PhaseAt = p_Now;
                }
                if (p_Now - p_State.m_PhaseAt >= static_cast<uint64_t>(p_Step.m_HoldMs)) {
                    return Done({ { "key", p_Step.m_Key }, { "action", "press" }, { "hold_ms", p_Step.m_HoldMs } });
                }
                return Running();
            }
            case StepType::MouseMove: {
                if (!InputTools::EnsureForeground(true)) {
                    return Fail("The HITMAN window is not in the foreground, so mouse movement cannot be injected. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
                }
                if (p_Step.m_HasAbsolute) {
                    InputTools::InjectMouseAbsolute(static_cast<int>(std::lround(p_Step.m_X)), static_cast<int>(std::lround(p_Step.m_Y)));
                    return Done({ { "mode", "absolute_client" }, { "x", p_Step.m_X }, { "y", p_Step.m_Y } });
                }
                InputTools::InjectMouseMoveRelative(static_cast<int>(std::lround(p_Step.m_Dx)), static_cast<int>(std::lround(p_Step.m_Dy)));
                return Done({ { "mode", "relative" }, { "dx", p_Step.m_Dx }, { "dy", p_Step.m_Dy } });
            }
            case StepType::MouseButton: {
                if (p_State.m_Stage == 0) {
                    if (p_Step.m_Action != "up" && !InputTools::EnsureForeground(true)) {
                        return Fail("The HITMAN window is not in the foreground, so mouse input cannot be injected. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
                    }
                    if (p_Step.m_HasAbsolute) {
                        InputTools::InjectMouseAbsolute(static_cast<int>(std::lround(p_Step.m_X)), static_cast<int>(std::lround(p_Step.m_Y)));
                    }
                    if (p_Step.m_Action == "down") {
                        if (!InputTools::InjectMouseButton(p_Step.m_Button, true)) return Fail("Unknown mouse button: '" + p_Step.m_Button + "'.");
                        return Done({ { "button", p_Step.m_Button }, { "action", "down" } });
                    }
                    if (p_Step.m_Action == "up") {
                        if (!InputTools::InjectMouseButton(p_Step.m_Button, false)) return Fail("Unknown mouse button: '" + p_Step.m_Button + "'.");
                        return Done({ { "button", p_Step.m_Button }, { "action", "up" } });
                    }
                    if (!InputTools::InjectMouseButton(p_Step.m_Button, true)) return Fail("Unknown mouse button: '" + p_Step.m_Button + "'.");
                    p_State.m_Stage = 1;
                    p_State.m_PhaseAt = p_Now;
                }
                if (p_Now - p_State.m_PhaseAt >= static_cast<uint64_t>(p_Step.m_HoldMs)) {
                    InputTools::InjectMouseButton(p_Step.m_Button, false);
                    return Done({ { "button", p_Step.m_Button }, { "action", "click" }, { "hold_ms", p_Step.m_HoldMs } });
                }
                return Running();
            }
            case StepType::MouseWheel: {
                if (!InputTools::EnsureForeground(true)) {
                    return Fail("The HITMAN window is not in the foreground, so mouse wheel input cannot be injected. Call focus_game to bring the game to the front (if that is okay for the user), focus the game window yourself, or set steal_focus = true in hitmanmcp.ini.");
                }
                InputTools::InjectMouseWheel(p_Step.m_WheelDelta);
                return Done({ { "delta", p_Step.m_WheelDelta } });
            }
            case StepType::Wait: {
                if (p_Now - p_State.m_PhaseAt >= static_cast<uint64_t>(p_Step.m_WaitMs)) {
                    return Done({ { "waited_ms", p_Step.m_WaitMs } });
                }
                return Running();
            }
            default:
                return Fail("Internal step dispatch error.");
        }
    }

    void BeginStep(Job& p_Job, const uint64_t p_Now) {
        p_Job.m_StateData = StepState{};
        p_Job.m_StateData.m_PhaseAt = p_Now;
        p_Job.m_StateData.m_Phase = 0;
        if (p_Job.m_Index < p_Job.m_Steps.size()) {
            p_Job.m_Message = "Running step " + std::to_string(p_Job.m_Index + 1) + "/" + std::to_string(p_Job.m_Steps.size()) +
                " (" + StepTypeName(p_Job.m_Steps[p_Job.m_Index].m_Type) + ")";
        }
    }

    void FailJob(Job& p_Job, const uint64_t p_Now, const std::string& p_Error) {
        p_Job.m_State = "failed";
        p_Job.m_Error = p_Error;
        p_Job.m_Message = "Step " + std::to_string(p_Job.m_Index + 1) + " failed: " + p_Error;
        p_Job.m_FinishedAt = p_Now;
        InputTools::ReleaseAll();
    }

    void FinishStep(Job& p_Job, const uint64_t p_Now, const nlohmann::json& p_Result) {
        nlohmann::json s_Result = p_Result.is_object() ? p_Result : nlohmann::json::object();
        if (p_Job.m_Index < p_Job.m_Steps.size()) {
            s_Result["step_index"] = p_Job.m_Index + 1;
            s_Result["step_type"] = StepTypeName(p_Job.m_Steps[p_Job.m_Index].m_Type);
        }
        if (p_Job.m_Index < p_Job.m_Steps.size() && p_Job.m_Name == "hide_body" &&
            p_Job.m_Steps[p_Job.m_Index].m_Type == StepType::DragBody &&
            s_Result.value("dragging", false)) {
            // Only start watching for a lost drag once the body is actually being dragged
            // (never during the initial walk to the body).
            p_Job.m_DragWatch = true;
            p_Job.m_DragLostStreak = 0;
            p_Job.m_DragNextCheck = p_Now + 350;
        }
        p_Job.m_Results.push_back(s_Result);
        ++p_Job.m_Index;
        if (p_Job.m_Index >= p_Job.m_Steps.size()) {
            p_Job.m_State = "done";
            p_Job.m_Message = "Completed " + std::to_string(p_Job.m_Steps.size()) + " step(s).";
            p_Job.m_FinishedAt = p_Now;
            return;
        }
        BeginStep(p_Job, p_Now);
    }

    void StartJob(const std::string& p_Name, std::vector<Step> p_Steps, const uint64_t p_Now) {
        if (p_Steps.empty()) {
            throw ToolArgs::Error("No steps to run.");
        }
        if (p_Steps.size() > 128) {
            throw ToolArgs::Error("A sequence may contain at most 128 steps.");
        }
        if (g_Job.m_State == "running") {
            InputTools::ReleaseAll();
        }
        g_Job = Job{};
        g_Job.m_Id = g_NextJobId++;
        g_Job.m_Name = p_Name;
        g_Job.m_Steps = std::move(p_Steps);
        g_Job.m_Index = 0;
        g_Job.m_State = "running";
        g_Job.m_StartedAt = p_Now;
        g_Job.m_Message = "Starting";
        BeginStep(g_Job, p_Now);
    }

    nlohmann::json JobStatusJson() {
        if (g_Job.m_Id == 0 || g_Job.m_State == "idle") {
            return { { "id", 0 }, { "state", "idle" }, { "message", "No action has been started." } };
        }
        const uint64_t s_Now = GetTickCount64();
        const uint64_t s_End = g_Job.m_FinishedAt != 0 ? g_Job.m_FinishedAt : s_Now;
        nlohmann::json s_Status = {
            { "id", g_Job.m_Id },
            { "name", g_Job.m_Name },
            { "state", g_Job.m_State },
            { "message", g_Job.m_Message },
            { "step_index", g_Job.m_Index < g_Job.m_Steps.size() ? g_Job.m_Index + 1 : g_Job.m_Steps.size() },
            { "step_count", g_Job.m_Steps.size() },
            { "elapsed_ms", s_End >= g_Job.m_StartedAt ? s_End - g_Job.m_StartedAt : 0 },
            { "results", g_Job.m_Results }
        };
        if (g_Job.m_Index < g_Job.m_Steps.size()) {
            s_Status["current_step_type"] = StepTypeName(g_Job.m_Steps[g_Job.m_Index].m_Type);
        }
        if (!g_Job.m_Error.empty()) {
            s_Status["error"] = g_Job.m_Error;
        }
        if (!g_Job.m_Results.empty()) {
            s_Status["result"] = g_Job.m_Results.back();
        }
        if (g_Job.m_Name == "hide_body") {
            s_Status["drag_recoveries"] = g_Job.m_DragRecoveries;
        }
        return s_Status;
    }

    // hide_body: while walking to the dump container (or while aiming at it), the body
    // can be dropped (a door swinging back, bumping into something, pressing B again).
    // When that happens, splice recovery steps in front of the current step: walk back
    // to the body (stealth pathfinding, doors opened), drag it again, and if we were
    // already at the dump step, walk back to the dump container too. Up to 3 recoveries.
    bool TryRecoverLostDrag(const uint64_t p_Now) {
        if (!g_Job.m_DragWatch || g_Job.m_State != "running" || p_Now < g_Job.m_DragNextCheck) {
            return false;
        }
        g_Job.m_DragNextCheck = p_Now + 220;
        if (g_Job.m_Index >= g_Job.m_Steps.size()) {
            return false;
        }
        ZActor* s_Actor = g_Job.m_DragActorId != 0
            ? FindActorById(g_Job.m_DragActorId)
            : FindActorByName(g_Job.m_DragActorName);
        if (!s_Actor) {
            return false; // actor removed/despawned: the dump step handles it
        }
        if (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped) {
            g_Job.m_DragLostStreak = 0;
            return false;
        }
        if (s_Actor->m_bBodyHidden) {
            return false;
        }
        const Step& s_Current = g_Job.m_Steps[g_Job.m_Index];
        if (s_Current.m_Type != StepType::WalkXyz && s_Current.m_Type != StepType::DumpBody) {
            g_Job.m_DragLostStreak = 0;
            return false;
        }
        // While the dump step is holding G / playing the dump animation the drag flag
        // naturally turns false (the body is being consumed by the container) - that is
        // success, not a lost drag. Only recover during the pre-dump (aiming) phase.
        if (s_Current.m_Type == StepType::DumpBody && g_Job.m_StateData.m_InteractPhase != 0) {
            g_Job.m_DragLostStreak = 0;
            return false;
        }
        if (++g_Job.m_DragLostStreak < 2) {
            return false;
        }
        if (g_Job.m_DragRecoveries >= 3) {
            FailJob(
                g_Job, p_Now,
                "Lost the drag on '" + ActorDisplayName(s_Actor) + "' again and could not keep hold of the body after " +
                std::to_string(g_Job.m_DragRecoveries) + " recovery attempt(s). The body may be stuck behind a door or on another floor. "
                "Check get_interaction_prompt / screenshot, drag it manually (press B near the body), or use dump_body near the container."
            );
            return true;
        }
        SVector3 s_ActorPos{};
        SVector3 s_PlayerPos{};
        ZSpatialEntity* s_PlayerSpatial = nullptr;
        if (!GetActorWorldPoint(s_Actor, s_ActorPos) || !GetPlayerSpatial(s_PlayerSpatial, s_PlayerPos)) {
            return false;
        }
        SVector3 s_StandPos = s_ActorPos;
        {
            float s_Dx = s_PlayerPos.x - s_ActorPos.x;
            float s_Dy = s_PlayerPos.y - s_ActorPos.y;
            const float s_Len = std::hypot(s_Dx, s_Dy);
            if (s_Len > 0.25f) {
                s_Dx /= s_Len;
                s_Dy /= s_Len;
            }
            else {
                s_Dx = 1.0f;
                s_Dy = 0.0f;
            }
            s_StandPos = SVector3(s_ActorPos.x + s_Dx * 0.85f, s_ActorPos.y + s_Dy * 0.85f, s_ActorPos.z);
        }
        nlohmann::json s_ActorBase = g_Job.m_DragActorId != 0
            ? nlohmann::json{ { "actor_id", std::to_string(g_Job.m_DragActorId) } }
            : nlohmann::json{ { "actor_name", g_Job.m_DragActorName } };
        std::vector<Step> s_Injected;
        {
            nlohmann::json s_W = s_ActorBase;
            s_W["type"] = "walk_xyz";
            s_W["x"] = s_StandPos.x;
            s_W["y"] = s_StandPos.y;
            s_W["z"] = s_StandPos.z;
            s_W["tolerance"] = 0.2;
            s_W["run"] = false;
            s_W["open_doors"] = true;
            s_W["avoid_trespass"] = false; // we are already standing where the body was dropped; never block going back
            s_W["stealth"] = false;
            s_W["timeout_ms"] = 60000;
            s_Injected.push_back(ParseStep(s_W, "walk_xyz"));
        }
        {
            nlohmann::json s_D = s_ActorBase;
            s_Injected.push_back(ParseStep(s_D, "drag_body"));
        }
        if (s_Current.m_Type == StepType::DumpBody) {
            nlohmann::json s_W = s_ActorBase;
            s_W["type"] = "walk_xyz";
            s_W["x"] = s_Current.m_Tx;
            s_W["y"] = s_Current.m_Ty;
            s_W["z"] = s_Current.m_Tz;
            s_W["tolerance"] = 1.2;
            s_W["run"] = false;
            s_W["open_doors"] = true;
            s_W["avoid_trespass"] = false;
            s_W["stealth"] = false;
            s_W["timeout_ms"] = 90000;
            s_Injected.push_back(ParseStep(s_W, "walk_xyz"));
        }
        InputTools::ReleaseAll();
        g_Job.m_Steps.insert(g_Job.m_Steps.begin() + static_cast<std::ptrdiff_t>(g_Job.m_Index), s_Injected.begin(), s_Injected.end());
        ++g_Job.m_DragRecoveries;
        g_Job.m_DragLostStreak = 0;
        g_Job.m_DragNextCheck = p_Now + 800;
        BeginStep(g_Job, p_Now);
        g_Job.m_Message = "Lost the drag on '" + ActorDisplayName(s_Actor) + "' - recovering (attempt " +
            std::to_string(g_Job.m_DragRecoveries) + "/3): walking back to the body";
        return true;
    }

    bool AnyActorBeingDragged() {
        if (!Globals::ActorManager) {
            return false;
        }
        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (s_Actor && (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped)) {
                return true;
            }
        }
        return false;
    }
}

namespace Automation {
    void Tick(const uint64_t p_NowMs) {
        if (g_Job.m_State != "running" || g_Job.m_Index >= g_Job.m_Steps.size()) {
            return;
        }
        if (TryRecoverLostDrag(p_NowMs)) {
            return;
        }
        Step& s_Step = g_Job.m_Steps[g_Job.m_Index];
        StepState& s_State = g_Job.m_StateData;
        if (!s_State.m_Initialized) {
            s_State.m_Initialized = true;
            s_State.m_PhaseAt = p_NowMs;
        }
        if (s_State.m_DeadlineAt != 0 && p_NowMs >= s_State.m_DeadlineAt) {
            std::string s_Message = "Step '" + std::string(StepTypeName(s_Step.m_Type)) + "' timed out after " + std::to_string(s_Step.m_TimeoutMs) + " ms";
            ZSpatialEntity* s_Spatial = nullptr;
            SVector3 s_Pos{};
            const bool s_HasPos = GetPlayerSpatial(s_Spatial, s_Pos);
            if (s_HasPos) {
                s_Message += " at player position (" + std::to_string(s_Pos.x) + ", " + std::to_string(s_Pos.y) + ", " + std::to_string(s_Pos.z) + ")";
            }
            if (s_Step.m_Type == StepType::WalkTo || s_Step.m_Type == StepType::WalkXyz) {
                if (s_HasPos) {
                    const float s_Dx = s_Step.m_Tx - s_Pos.x;
                    const float s_Dy = s_Step.m_Ty - s_Pos.y;
                    s_Message += ", distance_remaining_xy " + std::to_string(std::hypot(s_Dx, s_Dy)) + " m";
                }
                if (!s_State.m_PathPoints.empty()) {
                    const size_t s_Wp = (std::min)(s_State.m_PathIndex + 1, s_State.m_PathPoints.size());
                    s_Message += ", waypoint " + std::to_string(s_Wp) + "/" + std::to_string(s_State.m_PathPoints.size());
                }
                s_Message += ", stuck_attempts " + std::to_string(s_State.m_StuckTries) + ", door_attempts " + std::to_string(s_State.m_DoorTries);
                const uint64_t s_LastProgress = s_State.m_BestAt != 0 && p_NowMs >= s_State.m_BestAt ? p_NowMs - s_State.m_BestAt : 0;
                s_Message += ", last_progress_ms " + std::to_string(s_LastProgress);
            }
            else if (s_Step.m_Type == StepType::PickUp || s_Step.m_Type == StepType::TakeDisguise ||
                s_Step.m_Type == StepType::DragBody || s_Step.m_Type == StepType::DumpBody) {
                s_Message += ", interaction_tries " + std::to_string(s_State.m_InteractTries);
            }
            s_Message += ". Diagnostics: call get_situation or screenshot to see what blocked it (paused popup? door? obstacle? out of reach?), then move to a nearby intermediate point, cancel_action, or retry closer. If the game was paused, press Enter to dismiss the popup first.";
            FailJob(g_Job, p_NowMs, s_Message);
            return;
        }

        TickResult s_Result;
        switch (s_Step.m_Type) {
            case StepType::WalkTo:
            case StepType::WalkXyz: s_Result = TickWalk(s_Step, s_State, p_NowMs); break;
            case StepType::AimAt: s_Result = TickAim(s_Step, s_State, p_NowMs); break;
            case StepType::Shoot: s_Result = TickShoot(s_Step, s_State, p_NowMs); break;
            case StepType::ThrowItem: s_Result = TickThrowItem(s_Step, s_State, p_NowMs); break;
            case StepType::EquipItem: s_Result = TickEquipItem(s_Step, s_State, p_NowMs); break;
            case StepType::PickUp: s_Result = TickPickUp(s_Step, s_State, p_NowMs); break;
            case StepType::TakeDisguise: s_Result = TickTakeDisguise(s_Step, s_State, p_NowMs); break;
            case StepType::DragBody: s_Result = TickDragBody(s_Step, s_State, p_NowMs); break;
            case StepType::DumpBody: s_Result = TickDumpBody(s_Step, s_State, p_NowMs); break;
            case StepType::FollowActor: s_Result = TickFollowActor(s_Step, s_State, p_NowMs); break;
            default: s_Result = TickSimpleStep(s_Step, s_State, p_NowMs); break;
        }

        if (s_Result.m_Failed) {
            FailJob(g_Job, p_NowMs, s_Result.m_Error);
            return;
        }
        if (s_Result.m_Done) {
            if (s_Step.m_Type != StepType::AimAt && s_Step.m_Type != StepType::Shoot &&
                s_Step.m_Type != StepType::ThrowItem && s_Step.m_Type != StepType::EquipItem && !AnyActorBeingDragged()) {
                try {
                    NudgeCameraPitchUpIfNeeded(g_Job.m_StateData);
                }
                catch (...) {
                }
            }
            FinishStep(g_Job, p_NowMs, s_Result.m_Result);
        }
    }

    void Shutdown() {
        if (g_Job.m_State == "running") {
            g_Job.m_State = "cancelled";
            g_Job.m_Error = "The mod is shutting down.";
            g_Job.m_FinishedAt = GetTickCount64();
        }
        InputTools::ReleaseAll();
    }

    std::string ActiveJobName() {
        return g_Job.m_State == "running" ? g_Job.m_Name : std::string();
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result) {
        const uint64_t s_Now = GetTickCount64();
        if (p_Name == "walk_to") {
            std::vector<Step> s_Steps;
            s_Steps.push_back(ParseStep(p_Arguments, "walk_to"));
            StartJob("walk_to", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "walk_to_xyz" || p_Name == "walk_xyz" || p_Name == "walk_to_pathfind") {
            std::vector<Step> s_Steps;
            s_Steps.push_back(ParseStep(p_Arguments, "walk_xyz"));
            StartJob("walk_xyz", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "plan_path") {
            ZSpatialEntity* s_Spatial = nullptr;
            SVector3 s_From{};
            if (!GetPlayerSpatial(s_Spatial, s_From)) {
                p_Result = McpToolResult{ false, { { "ok", false }, { "error", "No local player is available right now." } } };
                return true;
            }
            const SVector3 s_To(
                static_cast<float>(ToolArgs::Number(p_Arguments, "x", true)),
                static_cast<float>(ToolArgs::Number(p_Arguments, "y", true)),
                static_cast<float>(ToolArgs::Number(p_Arguments, "z", true))
            );
            std::vector<SVector3> s_Points;
            std::string s_Error;
            const bool s_Stealth = ToolArgs::Bool(p_Arguments, "stealth", false, true);
            bool s_AvoidTrespass = ToolArgs::Bool(p_Arguments, "avoid_trespass", false, true);
            if (ToolArgs::Has(p_Arguments, "allow_trespass")) {
                s_AvoidTrespass = !ToolArgs::Bool(p_Arguments, "allow_trespass", true, false);
            }
            Pathfinding::StealthOptions s_Options;
            s_Options.m_Enabled = s_Stealth;
            s_Options.m_AvoidTrespass = s_AvoidTrespass;
            s_Options.m_LineOfSight = ToolArgs::Bool(p_Arguments, "line_of_sight", false, true);
            s_Options.m_OutfitKey = GameplayTools::GetPlayerOutfitKey();
            s_Options.m_ExposureScale = 1.0f;
            Pathfinding::StealthReport s_Report;
            const uint64_t s_T0 = GetTickCount64();
            const bool s_Ok = Pathfinding::FindPath(s_From, s_To, s_Points, &s_Error, &s_Options, &s_Report);
            nlohmann::json s_StealthJson = {
                { "enabled", s_Stealth },
                { "avoid_trespass", s_AvoidTrespass },
                { "line_of_sight", s_Report.m_LineOfSight },
                { "los_raycasts", s_Report.m_LosRaycasts },
                { "los_blocked", s_Report.m_LosBlocked },
                { "risk_level", s_Report.m_RiskLevel },
                { "exposed_waypoints", s_Report.m_ExposedWaypoints },
                { "exposure_score", s_Report.m_ExposureScore },
                { "max_node_risk", s_Report.m_MaxNodeRisk },
                { "observers_considered", s_Report.m_ObserversConsidered },
                { "path_length", s_Report.m_PathLength },
                { "added_cost", s_Report.m_AddedCost },
                { "plain_path_length", s_Report.m_PlainPathLength },
                { "detour_distance", s_Report.m_DetourDistance },
                { "detour_ratio", s_Report.m_DetourRatio },
                { "avoided_trespass_edges", s_Report.m_AvoidedTrespassEdges },
                { "avoided_stuck_nodes", s_Report.m_AvoidedStuckNodes },
                { "known_legal_nodes", s_Report.m_KnownLegalNodes },
                { "known_restricted_nodes", s_Report.m_KnownRestrictedNodes },
                { "trespass_source", s_Report.m_TrespassSource },
                { "trespass_exact", s_Report.m_TrespassExact },
                { "trespass_exact_building", s_Report.m_TrespassExactBuilding },
                { "blocked_by_trespass", s_Report.m_BlockedByTrespass }
            };
            if (s_Report.m_HasBlockedNodePos) {
                s_StealthJson["blocked_node_position"] = { { "x", s_Report.m_BlockedNodePos.x }, { "y", s_Report.m_BlockedNodePos.y }, { "z", s_Report.m_BlockedNodePos.z } };
            }
            if (!s_Report.m_TopObserver.empty()) {
                s_StealthJson["top_observer"] = s_Report.m_TopObserver;
                s_StealthJson["top_observer_risk"] = s_Report.m_TopObserverRisk;
            }
            if (!s_Report.m_Warnings.empty()) {
                s_StealthJson["warnings"] = s_Report.m_Warnings;
            }
            nlohmann::json s_Out = {
                { "ok", s_Ok },
                { "from", VecJson(s_From) },
                { "to", VecJson(s_To) },
                { "plan_ms", GetTickCount64() - s_T0 },
                { "stealth", std::move(s_StealthJson) }
            };
            if (!s_Ok) {
                s_Out["error"] = s_Error;
            }
            else {
                nlohmann::json s_Waypoints = nlohmann::json::array();
                double s_Length = 0.0;
                SVector3 s_Prev = s_From;
                for (const auto& s_Point : s_Points) {
                    s_Length += std::sqrt(
                        (s_Point.x - s_Prev.x) * (s_Point.x - s_Prev.x) +
                        (s_Point.y - s_Prev.y) * (s_Point.y - s_Prev.y) +
                        (s_Point.z - s_Prev.z) * (s_Point.z - s_Prev.z)
                    );
                    s_Prev = s_Point;
                    s_Waypoints.push_back(VecJson(s_Point));
                }
                const SVector3& s_Last = s_Points.back();
                const float s_ToLast = std::hypot(s_Last.x - s_To.x, s_Last.y - s_To.y);
                s_Out["waypoint_count"] = static_cast<int>(s_Points.size());
                s_Out["path_length_m"] = s_Length;
                s_Out["ends_at_requested_xy"] = s_ToLast <= 0.25f;
                s_Out["last_point_distance_to_target_xy"] = s_ToLast;
                s_Out["waypoints"] = std::move(s_Waypoints);

                // Doors near the route: opendoor actions within ~1.8 m of the polyline.
                nlohmann::json s_DoorsOnRoute = nlohmann::json::array();
                for (const auto& s_Door : GameplayTools::GetDoorActions()) {
                    const SVector3 s_DoorPos(s_Door.m_X, s_Door.m_Y, s_Door.m_Z);
                    float s_BestSegDist = 1e9f;
                    SVector3 s_PrevPt = s_From;
                    for (const auto& s_Point : s_Points) {
                        if (std::fabs(s_Point.z - s_DoorPos.z) <= 2.0f && std::fabs(s_PrevPt.z - s_DoorPos.z) <= 2.0f) {
                            const float s_Vx = s_Point.x - s_PrevPt.x;
                            const float s_Vy = s_Point.y - s_PrevPt.y;
                            const float s_Len2 = s_Vx * s_Vx + s_Vy * s_Vy;
                            float s_T = 0.0f;
                            if (s_Len2 > 1e-4f) {
                                s_T = ClampF(((s_DoorPos.x - s_PrevPt.x) * s_Vx + (s_DoorPos.y - s_PrevPt.y) * s_Vy) / s_Len2, 0.0f, 1.0f);
                            }
                            const float s_Px = s_PrevPt.x + s_Vx * s_T;
                            const float s_Py = s_PrevPt.y + s_Vy * s_T;
                            const float s_DistToSeg = std::hypot(s_DoorPos.x - s_Px, s_DoorPos.y - s_Py);
                            if (s_DistToSeg < s_BestSegDist) {
                                s_BestSegDist = s_DistToSeg;
                            }
                        }
                        s_PrevPt = s_Point;
                    }
                    if (s_BestSegDist <= 1.8f) {
                        s_DoorsOnRoute.push_back({
                            { "position", VecJson(s_DoorPos) },
                            { "distance_to_path_m", s_BestSegDist },
                            { "has_unlock_prompt", s_Door.m_HasUnlockPrompt }
                        });
                    }
                }
                s_Out["doors_on_route"] = s_DoorsOnRoute;
                s_Out["door_count"] = static_cast<int>(s_DoorsOnRoute.size());
            }
            p_Result = McpToolResult{ false, std::move(s_Out) };
            return true;
        }
        if (p_Name == "get_interaction_prompt") {
            const float s_MaxDist = ClampF(static_cast<float>(ToolArgs::Number(p_Arguments, "max_distance", false, 3.0)), 0.3f, 12.0f);
            const int s_Limit = static_cast<int>(ToolArgs::ClampedInt(p_Arguments, "limit", 8, 1, 30));
            const bool s_IncludeItems = ToolArgs::Bool(p_Arguments, "include_items", false, true);
            p_Result = McpToolResult{ false, GameplayTools::GetInteractionPromptJson(s_MaxDist, s_Limit, s_IncludeItems) };
            return true;
        }
        if (p_Name == "pick_up_item" || p_Name == "pickup_item") {
            std::string s_ItemId;
            if (ToolArgs::Has(p_Arguments, "item_id")) {
                s_ItemId = p_Arguments["item_id"].is_string() ? p_Arguments["item_id"].get<std::string>() : std::to_string(ToolArgs::UInt64(p_Arguments, "item_id", true));
            }
            std::string s_Query;
            for (const char* s_Key : { "query", "item", "title", "name" }) {
                if (ToolArgs::Has(p_Arguments, s_Key)) {
                    s_Query = ToolArgs::String(p_Arguments, s_Key, true);
                    break;
                }
            }
            if (s_ItemId.empty() && s_Query.empty()) {
                throw ToolArgs::Error("pick_up_item requires 'item_id' (entity id from list_items) or 'query' (item title substring, e.g. 'Coin').");
            }
            const GameplayTools::ItemTargetInfo s_Item = GameplayTools::FindItemTarget(s_ItemId, s_Query, false);
            if (!s_Item.m_Found) {
                p_Result = McpToolResult{ false, { { "ok", false }, { "error", s_Item.m_Error } } };
                return true;
            }
            if (!s_Item.m_HasPosition) {
                p_Result = McpToolResult{ false, { { "ok", false }, { "error", "Item '" + s_Item.m_Title + "' has no world position." } } };
                return true;
            }
            const SVector3 s_ItemPos(s_Item.m_X, s_Item.m_Y, s_Item.m_Z);
            bool s_NeedWalk = ToolArgs::Bool(p_Arguments, "walk", false, true);
            if (s_NeedWalk) {
                ZSpatialEntity* s_Spatial = nullptr;
                SVector3 s_PlayerPos{};
                if (GetPlayerSpatial(s_Spatial, s_PlayerPos) && Distance3DF(s_PlayerPos, s_ItemPos) <= 1.4f) {
                    s_NeedWalk = false;
                }
            }
            std::vector<Step> s_Steps;
            if (s_NeedWalk) {
                nlohmann::json s_WalkArgs = p_Arguments;
                s_WalkArgs["type"] = "walk_xyz";
                s_WalkArgs["x"] = s_Item.m_X;
                s_WalkArgs["y"] = s_Item.m_Y;
                s_WalkArgs["z"] = s_Item.m_Z;
                s_WalkArgs["tolerance"] = ToolArgs::Number(p_Arguments, "tolerance", false, 0.5);
                if (!s_WalkArgs.contains("stop_when")) {
                    s_WalkArgs["stop_when"] = "pickup_available";
                    s_WalkArgs["stop_when_target_id"] = std::to_string(s_Item.m_EntityId);
                }
                if (!s_WalkArgs.contains("timeout_ms")) {
                    s_WalkArgs["timeout_ms"] = 60000;
                }
                s_Steps.push_back(ParseStep(s_WalkArgs, "walk_xyz"));
            }
            nlohmann::json s_PickArgs = {
                { "item_id", std::to_string(s_Item.m_EntityId) },
                { "max_tries", ToolArgs::ClampedInt(p_Arguments, "max_tries", 4, 1, 12) },
                { "timeout_ms", ToolArgs::ClampedInt(p_Arguments, "pickup_timeout_ms", 15000, 100, 120000) }
            };
            if (ToolArgs::Has(p_Arguments, "reach")) {
                s_PickArgs["reach"] = p_Arguments["reach"];
            }
            s_Steps.push_back(ParseStep(s_PickArgs, "pickup"));
            StartJob("pick_up_item", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "take_disguise" || p_Name == "hide_body") {
            const bool s_Hide = p_Name == "hide_body";
            const bool s_HasId = ToolArgs::Has(p_Arguments, "actor_id") || ToolArgs::Has(p_Arguments, "id");
            const bool s_HasName = ToolArgs::Has(p_Arguments, "actor_name") || ToolArgs::Has(p_Arguments, "name");
            ZActor* s_Actor = nullptr;
            if (s_HasId) {
                s_Actor = FindActorById(ToolArgs::UInt64(p_Arguments, ToolArgs::Has(p_Arguments, "actor_id") ? "actor_id" : "id", true));
            }
            else if (s_HasName) {
                s_Actor = FindActorByName(ToolArgs::String(p_Arguments, ToolArgs::Has(p_Arguments, "actor_name") ? "actor_name" : "name", true));
            }
            else {
                throw ToolArgs::Error(std::string(p_Name) + " requires 'actor_id' or 'actor_name' of a subdued/dead NPC.");
            }
            if (!s_Actor) {
                p_Result = McpToolResult{ false, { { "ok", false }, { "error", "Actor not found. Use get_actors / find_subdue_targets to get the current id and name." } } };
                return true;
            }
            const std::string s_ActorName = ActorDisplayName(s_Actor);
            if (s_Actor->IsAlive() && !s_Actor->IsPacified()) {
                p_Result = McpToolResult{ false, { { "ok", false }, { "error", "Actor '" + s_ActorName + "' is still conscious. Subdue or eliminate them first (subdue_actor / shoot), or use set_disguise (shortcut)." } } };
                return true;
            }
            SVector3 s_ActorPos{};
            if (!GetActorWorldPoint(s_Actor, s_ActorPos)) {
                p_Result = McpToolResult{ false, { { "ok", false }, { "error", "Actor '" + s_ActorName + "' has no spatial position." } } };
                return true;
            }
            ZEntityRef s_ActorRef;
            s_Actor->GetID(s_ActorRef);
            const uint64_t s_ActorEntityId = s_ActorRef && s_ActorRef->GetType() ? s_ActorRef->GetType()->m_nEntityID : 0;
            // Stand about 0.85 m from the body (on the player's side) instead of walking onto
            // it: from directly above, the camera cannot tilt down far enough to see the body,
            // and the DISGUISE/DRAG prompts only show within ~1.3 m.
            SVector3 s_StandPos = s_ActorPos;
            {
                ZSpatialEntity* s_PlayerSpatial = nullptr;
                SVector3 s_PlayerNow{};
                if (GetPlayerSpatial(s_PlayerSpatial, s_PlayerNow)) {
                    float s_Dx = s_PlayerNow.x - s_ActorPos.x;
                    float s_Dy = s_PlayerNow.y - s_ActorPos.y;
                    const float s_Len = std::hypot(s_Dx, s_Dy);
                    if (s_Len > 0.25f) {
                        s_Dx /= s_Len;
                        s_Dy /= s_Len;
                    }
                    else {
                        s_Dx = 1.0f;
                        s_Dy = 0.0f;
                    }
                    s_StandPos = SVector3(s_ActorPos.x + s_Dx * 0.85f, s_ActorPos.y + s_Dy * 0.85f, s_ActorPos.z);
                }
            }
            const bool s_Walk = ToolArgs::Bool(p_Arguments, "walk", false, true);
            std::vector<Step> s_Steps;
            if (s_Walk) {
                nlohmann::json s_WalkArgs = p_Arguments;
                s_WalkArgs["type"] = "walk_xyz";
                s_WalkArgs["x"] = s_StandPos.x;
                s_WalkArgs["y"] = s_StandPos.y;
                s_WalkArgs["z"] = s_StandPos.z;
                s_WalkArgs["tolerance"] = ToolArgs::Number(p_Arguments, "tolerance", false, 0.2);
                if (!s_WalkArgs.contains("timeout_ms")) {
                    s_WalkArgs["timeout_ms"] = 60000;
                }
                s_Steps.push_back(ParseStep(s_WalkArgs, "walk_xyz"));
            }
            nlohmann::json s_ActorBase = s_ActorEntityId != 0
                ? nlohmann::json{ { "actor_id", std::to_string(s_ActorEntityId) } }
                : nlohmann::json{ { "actor_name", s_ActorName } };
            if (s_HasId && s_ActorEntityId == 0) {
                s_ActorBase = nlohmann::json{ { "id", ToolArgs::Has(p_Arguments, "actor_id") ? std::to_string(ToolArgs::UInt64(p_Arguments, "actor_id", true)) : std::to_string(ToolArgs::UInt64(p_Arguments, "id", true)) } };
            }
            if (!s_Hide) {
                nlohmann::json s_D = s_ActorBase;
                if (ToolArgs::Has(p_Arguments, "max_tries")) {
                    s_D["max_tries"] = p_Arguments["max_tries"];
                }
                s_Steps.push_back(ParseStep(s_D, "take_disguise"));
                StartJob("take_disguise", std::move(s_Steps), s_Now);
                p_Result = McpToolResult{ false, JobStatusJson() };
                return true;
            }
            // hide_body: nearest registered dump spot (dumpbody subaction object) unless explicit coordinates.
            bool s_HasDump = ToolArgs::Has(p_Arguments, "dump_x") && ToolArgs::Has(p_Arguments, "dump_y") && ToolArgs::Has(p_Arguments, "dump_z");
            SVector3 s_DumpPos{};
            if (s_HasDump) {
                s_DumpPos = SVector3(
                    static_cast<float>(ToolArgs::Number(p_Arguments, "dump_x", true)),
                    static_cast<float>(ToolArgs::Number(p_Arguments, "dump_y", true)),
                    static_cast<float>(ToolArgs::Number(p_Arguments, "dump_z", true))
                );
            }
            else {
                float s_Best = 1e9f;
                for (const auto& s_Spot : GameplayTools::GetDumpBodySpots()) {
                    const SVector3 s_SpotPos(s_Spot.m_X, s_Spot.m_Y, s_Spot.m_Z);
                    const float s_D = Distance3DF(s_SpotPos, s_ActorPos);
                    if (s_D < s_Best) {
                        s_Best = s_D;
                        s_DumpPos = s_SpotPos;
                        s_HasDump = true;
                    }
                }
            }
            if (!s_HasDump) {
                p_Result = McpToolResult{ false, { { "ok", false }, { "error", "No body dump spot (closet/dumpster) is registered in the current scene. Pass dump_x/dump_y/dump_z of a container, or drag the body manually (press B near the body, walk to the dump spot, press E)." } } };
                return true;
            }
            s_Steps.push_back(ParseStep(s_ActorBase, "drag_body"));
            {
                nlohmann::json s_W = p_Arguments;
                s_W["type"] = "walk_xyz";
                s_W["x"] = s_DumpPos.x;
                s_W["y"] = s_DumpPos.y;
                s_W["z"] = s_DumpPos.z;
                // The dump spot is usually inside/next to a container, so the walk only needs to
                // get within reach (~1.2 m). Never run while dragging a body: sprinting through a
                // door can leave the body behind.
                s_W["tolerance"] = ToolArgs::Number(p_Arguments, "dump_tolerance", false, 1.2);
                s_W["run"] = false;
                s_W["open_doors"] = ToolArgs::Bool(p_Arguments, "open_doors", false, true);
                if (!s_W.contains("timeout_ms")) {
                    s_W["timeout_ms"] = 90000;
                }
                s_Steps.push_back(ParseStep(s_W, "walk_xyz"));
            }
            {
                nlohmann::json s_D = s_ActorBase;
                s_D["x"] = s_DumpPos.x;
                s_D["y"] = s_DumpPos.y;
                s_D["z"] = s_DumpPos.z;
                s_D["reach"] = ToolArgs::Number(p_Arguments, "dump_reach", false, 4.5);
                s_Steps.push_back(ParseStep(s_D, "dump_body"));
            }
            StartJob("hide_body", std::move(s_Steps), s_Now);
            g_Job.m_DragWatch = false; // enabled by FinishStep once the first drag_body succeeds
            g_Job.m_DragActorId = s_ActorEntityId;
            g_Job.m_DragActorName = s_ActorName;
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "nav_grid_info" || p_Name == "get_nav_grid") {
            p_Result = McpToolResult{ false, Pathfinding::GridSummary() };
            return true;
        }
        if (p_Name == "aim_at") {
            std::vector<Step> s_Steps;
            s_Steps.push_back(ParseStep(p_Arguments, "aim_at"));
            StartJob("aim_at", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "follow_actor") {
            std::vector<Step> s_Steps;
            s_Steps.push_back(ParseStep(p_Arguments, "follow_actor"));
            StartJob("follow_actor", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "shoot") {
            std::vector<Step> s_Steps;
            s_Steps.push_back(ParseStep(p_Arguments, "shoot"));
            StartJob("shoot", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "equip_item") {
            std::vector<Step> s_Steps;
            s_Steps.push_back(ParseStep(p_Arguments, "equip_item"));
            StartJob("equip_item", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "throw_item" || p_Name == "throw") {
            std::vector<Step> s_Steps;
            Step s_Throw = ParseStep(p_Arguments, "throw_item");
            if (!s_Throw.m_ItemQuery.empty()) {
                // Equip the requested item first (skipped automatically when it is already
                // in hand, or when it is a firearm -> the throw step refuses firearms).
                nlohmann::json s_EquipArgs = {
                    { "query", s_Throw.m_ItemQuery },
                    { "max_cycles", 12 },
                    { "timeout_ms", 42000 }
                };
                s_Steps.push_back(ParseStep(s_EquipArgs, "equip_item"));
            }
            s_Steps.push_back(std::move(s_Throw));
            StartJob("throw_item", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "walk_path") {
            if (!p_Arguments.is_object() || !p_Arguments.contains("waypoints") || !p_Arguments["waypoints"].is_array()) {
                throw ToolArgs::Error("walk_path requires a 'waypoints' array of {x, y, z?} objects.");
            }
            const auto& s_Waypoints = p_Arguments["waypoints"];
            if (s_Waypoints.empty()) {
                throw ToolArgs::Error("'waypoints' must not be empty.");
            }
            std::vector<Step> s_Steps;
            s_Steps.reserve(s_Waypoints.size());
            for (const auto& s_Waypoint : s_Waypoints) {
                if (!s_Waypoint.is_object() || !ToolArgs::Has(s_Waypoint, "x") || !ToolArgs::Has(s_Waypoint, "y")) {
                    throw ToolArgs::Error("Each waypoint must be an object with 'x' and 'y' (and optional 'z').");
                }
                nlohmann::json s_StepJson = s_Waypoint;
                s_StepJson["type"] = "walk_to";
                for (const char* s_Key : { "run", "tolerance", "timeout_ms", "teleport_if_stuck" }) {
                    if (!s_StepJson.contains(s_Key) && p_Arguments.contains(s_Key)) {
                        s_StepJson[s_Key] = p_Arguments[s_Key];
                    }
                }
                s_Steps.push_back(ParseStep(s_StepJson, "walk_to"));
            }
            StartJob("walk_path", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "run_sequence") {
            if (!p_Arguments.is_object() || !p_Arguments.contains("steps") || !p_Arguments["steps"].is_array()) {
                throw ToolArgs::Error("run_sequence requires a 'steps' array.");
            }
            std::vector<Step> s_Steps;
            for (const auto& s_StepJson : p_Arguments["steps"]) {
                s_Steps.push_back(ParseStep(s_StepJson));
            }
            StartJob("run_sequence", std::move(s_Steps), s_Now);
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "get_action_status" || p_Name == "get_action") {
            p_Result = McpToolResult{ false, JobStatusJson() };
            return true;
        }
        if (p_Name == "cancel_action" || p_Name == "stop_action" || p_Name == "stop_moving") {
            nlohmann::json s_Previous = JobStatusJson();
            if (g_Job.m_State == "running") {
                g_Job.m_State = "cancelled";
                g_Job.m_Error = "Cancelled by tool call.";
                g_Job.m_Message = "Cancelled by user/agent.";
                g_Job.m_FinishedAt = s_Now;
            }
            InputTools::ReleaseAll();
            p_Result = McpToolResult{ false, {
                { "ok", true },
                { "cancelled_job_id", g_Job.m_State == "cancelled" ? g_Job.m_Id : 0 },
                { "state", g_Job.m_State },
                { "previous", s_Previous }
            } };
            return true;
        }
        return false;
    }

    nlohmann::json ListTools() {
        // Split into two parse calls: MSVC truncates a single string literal at 16380 chars.
        nlohmann::json s_Tools = nlohmann::json::parse(R"JSON([
            {
                "name": "walk_to",
                "description": "Start an automated STRAIGHT-LINE walking/running task that steers the camera with injected mouse movement and holds W (plus Shift when run=true) until the player reaches the X/Y target (no obstacle avoidance). For anything beyond a short clear hop use walk_to_xyz instead, which pathfinds over the game's nav grid around obstacles and stairs. Runs asynchronously on the game thread; returns a task status immediately. Poll get_action_status until state is done, failed, or cancelled. Uses closed-loop feedback from live player/camera state and adaptive mouse sensitivity. If Z is supplied, X/Y arrival with a very different Z is reported as failure (wrong floor). Requires gameplay to be unpaused and the game window to be foreground-capable.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number", "description": "Target world X (meters)." },
                        "y": { "type": "number", "description": "Target world Y (meters)." },
                        "z": { "type": "number", "description": "Optional target world Z (meters) for floor validation." },
                        "tolerance": { "type": "number", "minimum": 0.05, "maximum": 50, "description": "Stop within this horizontal distance (meters). Default 0.6." },
                        "run": { "type": "boolean", "description": "Hold Shift to run. Default false." },
                        "timeout_ms": { "type": "integer", "minimum": 100, "maximum": 600000, "description": "Maximum real time for this walk step. Default 30000." },
                        "teleport_if_stuck": { "type": "boolean", "description": "If blocked by geometry after retries, teleport to the target instead of failing. Default false." }
                    },
                    "required": [ "x", "y" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "walk_to_xyz",
                "description": "PREFERRED walking tool. Starts an asynchronous pathfinding walk to a 3D coordinate (x, y, z) WITHOUT teleporting: A* over the game's reasoning-grid waypoint graph (z selects the floor), routing around walls/cars/barriers and across stairs/floors. STEALTH-AWARE BY DEFAULT (stealth=true): risk-weighted A* prefers routes outside nearby living actors' vision cones (active enforcers who see through your disguise weighted 12, guards 6, civilians 2.5; seen range 18/16/9 m), refuses to enter nav nodes restricted for your current outfit (avoid_trespass=true; nodes are labelled with the game's own ZTrespassingRuleEntity/disguise-zone evaluation when available - trespass_source:'exact_zones' - with learned nodes from the live trespassing flag as fallback), replans every ~0.8 s as actors move, and pauses up to 5 s when the next stretch is watched while your current spot is safe (wait_if_exposed=true). If it crosses into a restricted area it stops with a trespassing error and remembers the nearby nav nodes for that outfit. Set stealth=false for plain shortest-distance routing, avoid_trespass=false (or allow_trespass=true) to allow restricted areas, wait_if_exposed=false to never pause. Targets that are NOT on the walkable floor (items on counters/tables/planks) snap to the nearest reachable grid node (snapped_to_node:true, snap_reason, hint). Stuck detection: no movement / no progress for a few seconds -> backs up + sidesteps, re-plans, up to 4 retries. Result includes a 'stealth' report (risk_level, exposed_waypoints, exposure_score, known_legal_nodes, known_restricted_nodes, trespass_source, trespass_exact, waited_for_clear_ms, replans, top_observer, warnings). Returns a task status immediately; poll get_action_status until done/failed. Use plan_path to preview the route and its stealth report.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number", "description": "Target world X (meters)." },
                        "y": { "type": "number", "description": "Target world Y (meters)." },
                        "z": { "type": "number", "description": "Target world Z (meters) - selects the floor to path to (required)." },
                        "tolerance": { "type": "number", "minimum": 0.05, "maximum": 50, "description": "Stop within this horizontal distance of the final point (meters). Default 0.55." },
                        "run": { "type": "boolean", "description": "Hold Shift to run along the path. Default false." },
                        "timeout_ms": { "type": "integer", "minimum": 100, "maximum": 600000, "description": "Maximum real time for the whole walk. Default 60000." },
                        "stealth": { "type": "boolean", "description": "Risk-weighted A* around actor vision cones + dynamic replanning + waiting. Default true." },
                        "avoid_trespass": { "type": "boolean", "description": "Refuse to enter nav nodes restricted for your current outfit (exact disguise-zone rule evaluation when available, else learned nodes). Default true." },
                        "allow_trespass": { "type": "boolean", "description": "When true, overrides avoid_trespass to false (go through restricted areas). Default false." },
                        "wait_if_exposed": { "type": "boolean", "description": "Pause up to 5 s when the next stretch is watched while your current spot is safe. Default true." },
                        "crouch": { "type": "boolean", "description": "Toggle crouch (C) at the start of the walk if standing (quieter/smaller profile). Stays crouched after the walk. Default false." },
                        "open_doors": { "type": "boolean", "description": "Doors in pathfinding: when blocked near a door action, turn to it, press E (Open) and re-plan. If E does not open it the failure explains the lockpick prompt. Default true." },
                        "stop_when": { "type": "string", "enum": [ "interaction_available", "pickup_available" ], "description": "Interaction-aware stop: end the walk early as soon as an interaction prompt is in front of you (interaction_available: any action/item/actor prompt within ~2 m; pickup_available: a Pick up prompt within ~1.55 m). Result reports stopped_because + prompt. Default: walk to the coordinates." },
                        "stop_when_target_id": { "type": [ "string", "integer" ], "description": "For stop_when=pickup_available: only stop for this item entity id." },
                        "line_of_sight": { "type": "boolean", "description": "Occlusion raycasts: walls/cover block actor vision cones (ZCollisionManager static raycasts). Default true." }
                    },
                    "required": [ "x", "y", "z" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "plan_path",
                "description": "Synchronously compute (but do not walk) a STEALTH-AWARE reasoning-grid route from the player's current position to (x, y, z). Returns waypoint_count, path_length_m, plan time, waypoints, and a 'stealth' report: risk_level (none/low/medium/high), exposed_waypoints, exposure_score, max_node_risk, top_observer, known_legal_nodes/known_restricted_nodes, trespass_source ('exact_zones' = the game's own ZTrespassingRuleEntity/disguise-zone rule evaluation for your current outfit, 'learned' = empirical fallback), trespass_exact, blocked_by_trespass and warnings. By default stealth=true (risk-weighted A* around actor vision cones; enforcers see through your disguise, guards are high risk, civilians minor) and avoid_trespass=true (refuses to enter nav nodes restricted for your current outfit; if no legal route exists it fails with blocked_by_trespass=true and explains why). The exact zone map is rebuilt automatically when your outfit changes. Use it before walking to check whether a route crosses an enforcer/guard cone or a restricted area; then call walk_to_xyz with the same flags.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number" },
                        "y": { "type": "number" },
                        "z": { "type": "number", "description": "Z selects the destination floor." },
                        "stealth": { "type": "boolean", "description": "Risk-weighted routing around actor vision cones. Default true." },
                        "avoid_trespass": { "type": "boolean", "description": "Block nav nodes restricted for your current outfit (exact zone rule evaluation when available, else learned nodes). Default true." },
                        "allow_trespass": { "type": "boolean", "description": "When true, overrides avoid_trespass to false. Default false." },
                        "line_of_sight": { "type": "boolean", "description": "Occlusion raycasts: walls/cover block actor vision cones. Default true." }
                    },
                    "required": [ "x", "y", "z" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "nav_grid_info",
                "description": "Report statistics about the active scene's reasoning grid (AI nav waypoint graph): node count, valid nodes, edge count, spacing, bounds and layer indices. available=false means the grid is not loaded in the current scene.",
                "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
            }
        ])JSON");

        const nlohmann::json s_MoreTools = nlohmann::json::parse(R"JSON([
            {
                "name": "walk_path",
                "description": "Start an automated task that walks through a list of waypoints in order using the straight-line walk_to controller. Useful for manual fine waypoints; for obstacle/floor routing prefer walk_to_xyz (automatic A* pathfinding). Same async/polling model as walk_to.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "waypoints": {
                            "type": "array",
                            "minItems": 1,
                            "items": {
                                "type": "object",
                                "properties": {
                                    "x": { "type": "number" }, "y": { "type": "number" }, "z": { "type": "number" },
                                    "tolerance": { "type": "number" }
                                },
                                "required": [ "x", "y" ]
                            }
                        },
                        "run": { "type": "boolean", "description": "Default Shift-run setting for waypoints that do not specify it." },
                        "tolerance": { "type": "number", "description": "Default waypoint tolerance." },
                        "timeout_ms": { "type": "integer", "description": "Default per-waypoint timeout." },
                        "teleport_if_stuck": { "type": "boolean", "description": "Default stuck fallback for waypoints." }
                    },
                    "required": [ "waypoints" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "aim_at",
                "description": "Start an automated camera-aim task using injected relative mouse movement (closed-loop on the live camera). Target can be a fixed world point (x,y,z) or an actor via actor_id / actor_name, with optional 'part' (head, torso, center, feet). Aligns the crosshair with the target from the active camera position. Returns a task id; poll get_action_status until done/failed.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number" }, "y": { "type": "number" }, "z": { "type": "number" },
                        "actor_id": { "type": [ "integer", "string" ], "description": "Target actor runtime entity id (from get_actors)." },
                        "actor_name": { "type": "string", "description": "Target actor name or unique substring." },
                        "part": { "type": "string", "enum": [ "head", "torso", "center", "feet" ], "description": "Actor body part to aim at. Default head." },
                        "tolerance_deg": { "type": "number", "minimum": 0.05, "maximum": 15, "description": "Angular tolerance. Default 0.7 degrees." },
                        "timeout_ms": { "type": "integer", "minimum": 100, "maximum": 120000, "description": "Default 5000." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "follow_actor",
                "description": "Start an async straight-line follow/approach task: steer the camera toward a living actor and hold W (plus Shift when run=true) until you are within 'distance' metres horizontally of them. Returns reached:true, distance, target_position, player_position, stuck_attempts. It is a simple follower (no pathfinding): for routes through doors/around obstacles use walk_to_xyz to a waypoint or follow in short hops; if stuck 4 times it fails with a hint.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "actor_id": { "type": [ "integer", "string" ], "description": "Actor runtime entity id (from get_actors)." },
                        "actor_name": { "type": "string", "description": "Actor name or unique substring." },
                        "distance": { "type": "number", "minimum": 0.5, "maximum": 40, "description": "Stop once within this horizontal distance (m). Default 4." },
                        "run": { "type": "boolean", "description": "Hold Shift while following. Default false." },
                        "timeout_ms": { "type": "integer", "minimum": 100, "maximum": 600000, "description": "Default 20000." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "shoot",
                "description": "Start an automated shooting task using injected mouse input. If the player is not holding a firearm, the task first gets the gun out automatically: it opens the inventory (Tab), equips the selected slot (Enter) and, if that is not a firearm, cycles through the inventory slots (Tab -> Right -> Enter) until a firearm is in hand (right-click alone only zooms while the gun is holstered). Before firing it checks live ammo from the weapon: if the magazine is empty and reserve ammo exists, it automatically reloads (R) and waits for rounds; if the gun is completely empty it fails (or stops early with ammo_empty:true after firing some). It then optionally aims at a target (x/y/z, actor_id, or actor_name), holds right mouse to aim (use_aim=true), settles, and clicks the left mouse button for the requested number of rounds. Without a target it fires at the current crosshair. The result reports rounds_fired, rounds_requested, auto_equipped_weapon, reloads, ammo_after {in_magazine, magazine_capacity, in_pocket, ...} and ammo_empty when it ran dry mid-burst. After the job ends the gun stays in hand by default; call holster_item or press H if you want it put away. Returns a task id; poll get_action_status.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number" }, "y": { "type": "number" }, "z": { "type": "number" },
                        "actor_id": { "type": [ "integer", "string" ], "description": "Target actor runtime entity id." },
                        "actor_name": { "type": "string", "description": "Target actor name or unique substring." },
                        "part": { "type": "string", "enum": [ "head", "torso", "center", "feet" ], "description": "Actor body part to aim at. Default head." },
                        "use_aim": { "type": "boolean", "description": "Hold right mouse to aim before firing. Default true." },
                        "rounds": { "type": "integer", "minimum": 1, "maximum": 100, "description": "Number of trigger pulls. Default 1." },
                        "hold_ms": { "type": "integer", "minimum": 10, "maximum": 5000, "description": "How long to hold the trigger per round. Default 70." },
                        "gap_ms": { "type": "integer", "minimum": 0, "maximum": 5000, "description": "Delay between shots. Default 160." },
                        "aim_ms": { "type": "integer", "minimum": 0, "maximum": 5000, "description": "Settle time after right mouse down. Default 250." },
                        "tolerance_deg": { "type": "number", "minimum": 0.05, "maximum": 15, "description": "Aim tolerance. Default 0.8 degrees." },
                        "timeout_ms": { "type": "integer", "minimum": 100, "maximum": 600000, "description": "Optional overall task timeout." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "equip_item",
                "description": "Equip an item from the player's inventory by matching its title or item id, instead of blind Tab/Right/Enter cycling. Opens the inventory (Tab), equips the selected slot (Enter), and if that is not the wanted item cycles through slots (Tab -> Right -> Enter) until the held item matches 'query' (case-insensitive substring of item title or item id) and/or 'firearm': true (any gun). Returns immediately as an async task; poll get_action_status until done/failed. Success result: {equipped:true, already_equipped, attempts, item:{title, item_id, illegal, firearm, ammo...}}. If the item is not in the inventory it fails with the list of items it saw. Requires HITMAN in the foreground and an unpaused game. If a matching item is already in hand it returns done immediately. Inventory cycling takes a few seconds (about 2-5 s).",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "query": { "type": "string", "description": "Case-insensitive substring of the item title or item id, e.g. 'Baller', 'ICA19', 'lockpick'. Optional if firearm=true." },
                        "item": { "type": "string", "description": "Alias for query." },
                        "firearm": { "type": "boolean", "description": "If true, the equipped item must be a firearm (can be combined with query). Default false." },
                        "max_cycles": { "type": "integer", "minimum": 1, "maximum": 24, "description": "Maximum inventory slots to try before failing. Default 12." },
                        "timeout_ms": { "type": "integer", "minimum": 100, "maximum": 180000, "description": "Overall task timeout. Default max_cycles*3000 + 6000 ms." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "throw_item",
                "description": "Throw a held throwable/explosive (Remote Explosive, Flash Grenade, Coin, ...) using injected mouse input (async job; poll get_action_status). HITMAN throwables need the throw-aim stance: hold right mouse (RMB; the trajectory arc appears), aim, then left click to throw - a plain left click alone does nothing. Pass 'query' (e.g. 'Remote Explosive', 'Coin') to equip the item from the inventory first (the job runs equip_item then throw); without 'query' the item already in hand is thrown. Optional target x/y/z or actor_id / actor_name (+ part) aims the camera / throw arc at the target (throw strength is fixed). Steps: aim -> hold RMB -> settle (aim_ms) -> left click hold_ms -> release RMB -> VERIFY the item left the hand (held_item changed or hand empty; remote explosives leave an 'Explosive Detonator' in hand). Retries up to max_tries if the throw did not register. Refuses firearms (use shoot) and non-holdable items. With detonate:true, if a detonator is in hand after the throw, waits detonate_delay_ms then left-clicks it and verifies it was consumed (e.g. throw_item {query:'Remote Explosive', x, y, z, detonate:true, detonate_delay_ms:1500}). Result: thrown:true, item, attempts, verified ('held_item_changed'|'hand_empty'), held_item_after, now_holding, detonator_ready, thrown_item_world {position,distance}, aim?, detonate_requested, detonated, detonate_verified ('detonator_consumed' or null), detonate_skipped, note.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "query": { "type": "string", "description": "Item title/item-id substring to equip first, e.g. 'Remote Explosive', 'Flash Grenade', 'Coin'. Optional if the throwable is already in hand." },
                        "item": { "type": "string", "description": "Alias for query." },
                        "x": { "type": "number" }, "y": { "type": "number" }, "z": { "type": "number" },
                        "actor_id": { "type": [ "integer", "string" ], "description": "Target actor runtime entity id." },
                        "actor_name": { "type": "string", "description": "Target actor name or unique substring." },
                        "part": { "type": "string", "enum": [ "head", "torso", "center", "feet" ], "description": "Actor body part to aim at. Default head." },
                        "tolerance_deg": { "type": "number", "minimum": 0.05, "maximum": 15, "description": "Aim tolerance. Default 1.5 degrees." },
                        "aim_ms": { "type": "integer", "minimum": 0, "maximum": 5000, "description": "Settle time in the throw stance before releasing the throw. Default 500." },
                        "hold_ms": { "type": "integer", "minimum": 20, "maximum": 3000, "description": "How long to hold the left mouse button for the throw. Default 120." },
                        "max_tries": { "type": "integer", "minimum": 1, "maximum": 5, "description": "How many throw attempts before failing if the item stays in hand. Default 2." },
                        "detonate": { "type": "boolean", "description": "After throwing, if a detonator is in hand (e.g. Explosive Detonator), left-click to trigger it. Default false." },
                        "detonate_delay_ms": { "type": "integer", "minimum": 0, "maximum": 30000, "description": "Wait after the throw before triggering the detonator. Default 1200." },
                        "timeout_ms": { "type": "integer", "minimum": 100, "maximum": 180000, "description": "Timeout for the throw/detonate step (after equipping). Default 15000." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "run_sequence",
                "description": "Start an asynchronous sequence of input/automation steps executed in order on the game thread. Step types: key {key, action?=press|down|up, hold_ms?}, mousemove {dx,dy} or {x,y absolute client}, mousebutton {button?, action?=click|down|up, hold_ms?, x?,y?}, mousewheel {delta}, wait {ms}, walk_xyz {x,y,z,tolerance?,run?,timeout_ms?} (reasoning-grid pathfinding, preferred), walk_to {x,y,z?,tolerance?,run?,timeout_ms?,teleport_if_stuck?} (straight line), aim_at {target...,tolerance_deg?,timeout_ms?}, shoot {target?,use_aim?,rounds?,hold_ms?,gap_ms?,aim_ms?,timeout_ms?} (auto-draws a holstered firearm and auto-reloads; same as the shoot tool), throw_item {query?, target?, detonate?, detonate_delay_ms?, hold_ms?, aim_ms?, max_tries?} (RMB throw stance + click, verifies the throw; put equip_item before it in a sequence), equip_item {query?, firearm?, max_cycles?} (equip an inventory item by name, same as the equip_item tool). This is the best way to combine movement, interaction keys, disguise, subdue and shooting into one macro. Poll get_action_status for progress/results.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "steps": {
                            "type": "array",
                            "minItems": 1,
                            "maxItems": 128,
                            "items": { "type": "object", "properties": { "type": { "type": "string" } }, "required": [ "type" ] }
                        }
                    },
                    "required": [ "steps" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "get_action_status",
                "description": "Get the status of the current/last automated action: id, name, state (idle, running, done, failed, cancelled), current step (step_index/step_count/current_step_type), message, elapsed time, drag_recoveries (hide_body: how many times a lost body drag was auto-recovered), per-step results and error if failed. Poll this after walk_to_xyz/walk_to/walk_path/aim_at/shoot/throw_item/follow_actor/run_sequence/equip_item/pick_up_item/take_disguise/hide_body.",
                "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
            },
            {
                "name": "cancel_action",
                "description": "Cancel the active automated action (also aliases stop_action / stop_moving) and release all held input, stopping movement or shooting immediately.",
                "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
            }
        ])JSON");

        for (const auto& s_Tool : s_MoreTools) {
            s_Tools.push_back(s_Tool);
        }

        // Interaction layer (v0.10): pickup / take disguise / hide body / prompt reader.
        const nlohmann::json s_InteractTools = nlohmann::json::parse(R"JSON([
            {
                "name": "pick_up_item",
                "description": "Pick up a world item (start async job; poll get_action_status). Choose the item with 'item_id' (entity id from list_items / get_situation) or 'query' (title/item-id substring, e.g. 'Coin'; nearest unowned match wins). With walk=true (default) it first pathfinds (stealth-aware) to the item's position if you are more than ~1.4 m away; the walk step stops early as soon as the target's Pick up prompt is in front of you (stop_when=pickup_available), then the pickup step aims the camera at the item, verifies the focused prompt belongs to the target before pressing F (verify_prompt, default true; refuses instead of grabbing a different clustered item), presses F, and VERIFIES the item is now owned (result: picked:true, item, held_item, tries, prompt_verified). If F does nothing it retries up to max_tries and then fails with the distance and a hint. Items on counters/tables snap to the nearest walkable node and are still in reach. Args also accept the walk_to_xyz options (stealth, avoid_trespass, allow_trespass, wait_if_exposed, run, crouch, tolerance, timeout_ms). Runs as one job with a walk step + pickup step.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "item_id": { "type": "string", "description": "Entity id of the item (decimal string from list_items) or a number." },
                        "query": { "type": "string", "description": "Item title/item-id substring (e.g. 'Coin', 'Lockpick', 'ICA19'). Nearest unowned match." },
                        "walk": { "type": "boolean", "description": "Walk to the item first when farther than ~1.4 m. Default true." },
                        "max_tries": { "type": "integer", "minimum": 1, "maximum": 12, "description": "Max F presses while aiming at the item. Default 4." },
                        "verify_prompt": { "type": "boolean", "description": "Before pressing F, verify that the focused pickup prompt belongs to the requested item; refuses instead of grabbing a different clustered item. Default true." },
                        "reach": { "type": "number", "description": "Max distance (m) you may be from the item to try pressing F. Default 3." },
                        "tolerance": { "type": "number", "description": "Walk arrival tolerance in metres for the walk step. Default 0.5." },
                        "stealth": { "type": "boolean", "description": "Stealth-aware walking for the walk step. Default true." },
                        "avoid_trespass": { "type": "boolean", "description": "Avoid restricted nav nodes on the walk (exact zone evaluation when available). Default true." },
                        "allow_trespass": { "type": "boolean", "description": "When true, allow walking through restricted areas." },
                        "wait_if_exposed": { "type": "boolean", "description": "Pause up to 5 s if the next stretch is watched. Default true." },
                        "run": { "type": "boolean", "description": "Hold Shift while walking. Default false." },
                        "crouch": { "type": "boolean", "description": "Crouch for the walk. Default false." },
                        "timeout_ms": { "type": "integer", "description": "Walk step timeout in ms. Default 60000." },
                        "pickup_timeout_ms": { "type": "integer", "description": "Pickup step timeout in ms. Default 15000." }
                    },
                    "additionalProperties": true
                }
            },
            {
                "name": "take_disguise",
                "description": "Take the disguise of a subdued/dead NPC (start async job; poll get_action_status). Provide 'actor_id' or 'actor_name' (from get_actors / find_subdue_targets / get_situation). With walk=true (default) it pathfinds (stealth-aware) to the body, aims at it, presses T, waits, and VERIFIES the player's outfit key changed (result: changed:true, from_outfit_key, outfit_key, outfit, actor_name). Fails early if the actor is still conscious (subdue/shoot first) or has no disguise left. This is the legit no-teleport alternative to set_disguise. Args also accept the walk_to_xyz options (stealth, avoid_trespass, allow_trespass, wait_if_exposed, run, crouch, tolerance, timeout_ms).",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "actor_id": { "type": "string", "description": "Actor entity id (from get_actors / find_subdue_targets)." },
                        "actor_name": { "type": "string", "description": "Actor name or unique substring (alternative to actor_id)." },
                        "walk": { "type": "boolean", "description": "Walk to the body first. Default true." },
                        "max_tries": { "type": "integer", "minimum": 1, "maximum": 12, "description": "Max T presses while looking at the body. Default 4." },
                        "reach": { "type": "number", "description": "Max distance (m) to the body before giving up. Default 3." },
                        "tolerance": { "type": "number", "description": "Walk arrival tolerance in metres. Default 0.7." },
                        "stealth": { "type": "boolean", "description": "Stealth-aware walking. Default true." },
                        "avoid_trespass": { "type": "boolean", "description": "Avoid restricted nav nodes (exact zone evaluation when available). Default true." },
                        "allow_trespass": { "type": "boolean", "description": "When true, allow walking through restricted areas." },
                        "wait_if_exposed": { "type": "boolean", "description": "Pause up to 5 s if the next stretch is watched. Default true." },
                        "run": { "type": "boolean", "description": "Hold Shift while walking. Default false." },
                        "crouch": { "type": "boolean", "description": "Crouch for the walk. Default false." },
                        "timeout_ms": { "type": "integer", "description": "Walk step timeout in ms. Default 60000." }
                    },
                    "additionalProperties": true
                }
            },
            {
                "name": "hide_body",
                "description": "Drag a subdued/dead NPC's body to the nearest registered body container (closet/dumpster) and dump it (start async job; poll get_action_status). Provide 'actor_id' or 'actor_name'. Steps: walk to the body (walk=true, default, stealth-aware) -> aim at it and press B to drag (verified via the actor's 'being dragged' flag) -> walk to the dump spot (nearest dumpbody action to the body, or explicit dump_x/dump_y/dump_z; the dump prompt is [G] DUMP; never runs while dragging so the body is not left behind) -> aim at the container, HOLD G (~1.8 s) to dump and VERIFY the body is hidden (result: hidden:true, verified:'dump_animation_seen' when the game's being-dumped flag was observed, 'm_bBodyHidden', or 'drag_ended_after_dump_hold'). AUTO-RECOVERY: if the drag is lost on the way (body dropped by a door, bump or a stray B press), the job notices within ~0.5 s (get_action_status.drag_recoveries) and splices walk-back-to-body + drag_body (+ walk-to-dump when it happened at the dump step) in front of the current step, up to 3 recoveries, then carries on. Fails with a clear hint if the actor is conscious, already hidden, the recovery budget is exhausted, or the dump did not register. Args also accept the walk_to_xyz options (stealth, avoid_trespass, allow_trespass, wait_if_exposed, run, crouch, timeout_ms).",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "actor_id": { "type": "string", "description": "Actor entity id (from get_actors / find_subdue_targets)." },
                        "actor_name": { "type": "string", "description": "Actor name or unique substring (alternative to actor_id)." },
                        "dump_x": { "type": "number", "description": "Optional dump spot X (from list_actions subaction object_position of a Dump action; default nearest)." },
                        "dump_y": { "type": "number", "description": "Optional dump spot Y." },
                        "dump_z": { "type": "number", "description": "Optional dump spot Z." },
                        "walk": { "type": "boolean", "description": "Walk to the body first. Default true." },
                        "dump_tolerance": { "type": "number", "description": "Arrival tolerance for the walk to the dump spot. Default 1.2." },
                        "dump_reach": { "type": "number", "description": "Max distance (m) from the dump spot to press E. Default 4.5." },
                        "stealth": { "type": "boolean", "description": "Stealth-aware walking. Default true." },
                        "avoid_trespass": { "type": "boolean", "description": "Avoid restricted nav nodes (exact zone evaluation when available). Default true." },
                        "allow_trespass": { "type": "boolean", "description": "When true, allow walking through restricted areas." },
                        "wait_if_exposed": { "type": "boolean", "description": "Pause up to 5 s if the next stretch is watched. Default true." },
                        "run": { "type": "boolean", "description": "Hold Shift while walking. Default false." },
                        "crouch": { "type": "boolean", "description": "Crouch for the walk. Default false." },
                        "timeout_ms": { "type": "integer", "description": "First walk step timeout in ms. Default 60000." }
                    },
                    "additionalProperties": true
                }
            },
            {
                "name": "get_interaction_prompt",
                "description": "Prompt reader: synchronously list the interactions available around the player right now and the key to press. Built from the scene's ZHM5ActionManager actions/subactions (Open/Close/Unlock doors, Use/Place/Poison/Turn On/Talk To/Trigger Fire Alarm/End Mission, Enter/Leave/Dump containers), unowned world items (Pick up) and nearby actors (Take disguise, Drag body for subdued/dead NPCs; Subdue for a very close living NPC). Each candidate has kind (action/item/actor), prompt, description, key (suggested: e=open/close/use/closet, f=pick up, t=take disguise, b=drag body, q=subdue, g=dump body, g then Enter=lockpick on Unlock), position, distance, angle_deg and in_front. Filtered to max_distance (default 3 m) and ranked by view angle + distance; 'primary' is the best in-view candidate. Heuristic (not the exact HUD focus): Vault/Climb and weapon-draw prompts are not listed; confirm with a screenshot when a key does nothing. get_situation also includes the single primary prompt.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "max_distance": { "type": "number", "minimum": 0.3, "maximum": 12, "description": "Radius in metres. Default 3." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 30, "description": "Max candidates. Default 8." },
                        "include_items": { "type": "boolean", "description": "Include nearby unowned items (Pick up, F). Default true." }
                    },
                    "additionalProperties": false
                }
            }
        ])JSON");
        for (const auto& s_Tool : s_InteractTools) {
            s_Tools.push_back(s_Tool);
        }
        return s_Tools;
    }
}
