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
        EquipItem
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
            case StepType::EquipItem: return "equip_item";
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
            s_Step.m_TeleportIfStuck = s_Pathfind ? false : ToolArgs::Bool(p_Obj, "teleport_if_stuck", false, false);
            s_Step.m_TimeoutMs = ToolArgs::ClampedInt(p_Obj, "timeout_ms", s_Pathfind ? 60000 : 30000, 100, 600000);
            if (s_Pathfind) {
                s_Step.m_Stealth = ToolArgs::Bool(p_Obj, "stealth", false, true);
                s_Step.m_AvoidTrespass = ToolArgs::Bool(p_Obj, "avoid_trespass", false, true);
                if (ToolArgs::Has(p_Obj, "allow_trespass")) {
                    s_Step.m_AvoidTrespass = !ToolArgs::Bool(p_Obj, "allow_trespass", true, false);
                }
                s_Step.m_WaitIfExposed = ToolArgs::Bool(p_Obj, "wait_if_exposed", false, true);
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
        throw ToolArgs::Error("Unknown sequence step type: '" + s_Type + "'. Supported: key, mousemove, mousebutton, mousewheel, wait, walk_to, walk_xyz, aim_at, shoot, equip_item.");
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
        s_Options.m_OutfitKey = p_OutfitKey;
        s_Options.m_ExposureScale = 1.0f;
        return s_Options;
    }

    nlohmann::json StealthReportJson(const StepState& p_State, const bool p_Enabled, const bool p_AvoidTrespass) {
        const Pathfinding::StealthReport& s_Report = p_State.m_StealthReport;
        nlohmann::json s_Json = {
            { "enabled", p_Enabled },
            { "avoid_trespass", p_AvoidTrespass },
            { "risk_level", s_Report.m_RiskLevel },
            { "exposed_waypoints", s_Report.m_ExposedWaypoints },
            { "exposure_score", s_Report.m_ExposureScore },
            { "max_node_risk", s_Report.m_MaxNodeRisk },
            { "observers_considered", s_Report.m_ObserversConsidered },
            { "path_length", s_Report.m_PathLength },
            { "added_cost", s_Report.m_AddedCost },
            { "known_legal_nodes", s_Report.m_KnownLegalNodes },
            { "known_restricted_nodes", s_Report.m_KnownRestrictedNodes },
            { "waited_for_clear_ms", p_State.m_TotalWaitedMs },
            { "wait_events", p_State.m_WaitEvents },
            { "replans", p_State.m_StealthReplans }
        };
        if (!s_Report.m_TopObserver.empty()) {
            s_Json["top_observer"] = s_Report.m_TopObserver;
            s_Json["top_observer_risk"] = s_Report.m_TopObserverRisk;
        }
        if (!s_Report.m_Warnings.empty()) {
            s_Json["warnings"] = s_Report.m_Warnings;
        }
        return s_Json;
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
            return Fail("The game is paused; unpause it with set_paused(false) before walking.");
        }

        ZSpatialEntity* s_Spatial = nullptr;
        SVector3 s_Position{};
        if (!GetPlayerSpatial(s_Spatial, s_Position)) {
            return Fail("No local player is available right now.");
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
                    return Fail("Pathfinding failed: " + s_PathError);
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
                        return Fail(
                            "Stuck at " + s_At + " while pathfinding near waypoint " + std::to_string(p_State.m_PathIndex + 1) + "/" +
                            std::to_string(p_State.m_PathPoints.size()) + " at (" + std::to_string(s_Waypoint.x) + ", " +
                            std::to_string(s_Waypoint.y) + ", " + std::to_string(s_Waypoint.z) + ") toward (" + std::to_string(p_Step.m_Tx) + ", " +
                            std::to_string(p_Step.m_Ty) + ", " + std::to_string(p_Step.m_Tz) + "). Backing up and sidestepping was tried " +
                            std::to_string(p_State.m_StuckTries) + " times. A dynamic obstacle (NPC, closed door, car) or an unreachable spot is blocking the way. "
                            "Take a screenshot/get_player, wait or move aside, and pick a target on the open floor near the destination (elevated items on counters/tables are reached from the nearest walkable node)."
                        );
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
            return Fail("The game is paused; unpause it with set_paused(false) before aiming.");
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
                return Fail("The game is paused; unpause it with set_paused(false) before calling equip_item.");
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
            return Fail("The game is paused; unpause it with set_paused(false) before shooting.");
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
                        return Fail("The game is paused; unpause it with set_paused(false) before shooting.");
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
        return s_Status;
    }
}

namespace Automation {
    void Tick(const uint64_t p_NowMs) {
        if (g_Job.m_State != "running" || g_Job.m_Index >= g_Job.m_Steps.size()) {
            return;
        }
        Step& s_Step = g_Job.m_Steps[g_Job.m_Index];
        StepState& s_State = g_Job.m_StateData;
        if (!s_State.m_Initialized) {
            s_State.m_Initialized = true;
            s_State.m_PhaseAt = p_NowMs;
        }
        if (s_State.m_DeadlineAt != 0 && p_NowMs >= s_State.m_DeadlineAt) {
            FailJob(
                g_Job, p_NowMs,
                "Step '" + std::string(StepTypeName(s_Step.m_Type)) + "' timed out after " + std::to_string(s_Step.m_TimeoutMs) + " ms."
            );
            return;
        }

        TickResult s_Result;
        switch (s_Step.m_Type) {
            case StepType::WalkTo:
            case StepType::WalkXyz: s_Result = TickWalk(s_Step, s_State, p_NowMs); break;
            case StepType::AimAt: s_Result = TickAim(s_Step, s_State, p_NowMs); break;
            case StepType::Shoot: s_Result = TickShoot(s_Step, s_State, p_NowMs); break;
            case StepType::EquipItem: s_Result = TickEquipItem(s_Step, s_State, p_NowMs); break;
            default: s_Result = TickSimpleStep(s_Step, s_State, p_NowMs); break;
        }

        if (s_Result.m_Failed) {
            FailJob(g_Job, p_NowMs, s_Result.m_Error);
            return;
        }
        if (s_Result.m_Done) {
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
            s_Options.m_OutfitKey = GameplayTools::GetPlayerOutfitKey();
            s_Options.m_ExposureScale = 1.0f;
            Pathfinding::StealthReport s_Report;
            const uint64_t s_T0 = GetTickCount64();
            const bool s_Ok = Pathfinding::FindPath(s_From, s_To, s_Points, &s_Error, &s_Options, &s_Report);
            nlohmann::json s_StealthJson = {
                { "enabled", s_Stealth },
                { "avoid_trespass", s_AvoidTrespass },
                { "risk_level", s_Report.m_RiskLevel },
                { "exposed_waypoints", s_Report.m_ExposedWaypoints },
                { "exposure_score", s_Report.m_ExposureScore },
                { "max_node_risk", s_Report.m_MaxNodeRisk },
                { "observers_considered", s_Report.m_ObserversConsidered },
                { "path_length", s_Report.m_PathLength },
                { "added_cost", s_Report.m_AddedCost },
                { "known_legal_nodes", s_Report.m_KnownLegalNodes },
                { "known_restricted_nodes", s_Report.m_KnownRestrictedNodes },
                { "blocked_by_trespass", s_Report.m_BlockedByTrespass }
            };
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
            }
            p_Result = McpToolResult{ false, std::move(s_Out) };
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
                "description": "PREFERRED walking tool. Starts an asynchronous pathfinding walk to a 3D coordinate (x, y, z) WITHOUT teleporting: A* over the game's reasoning-grid waypoint graph (z selects the floor), routing around walls/cars/barriers and across stairs/floors. STEALTH-AWARE BY DEFAULT (stealth=true): risk-weighted A* prefers routes outside nearby living actors' vision cones (active enforcers who see through your disguise weighted 12, guards 6, civilians 2.5; seen range 18/16/9 m), refuses to enter nav nodes learned as restricted for your current outfit (avoid_trespass=true; areas are learned from the live trespassing flag in get_situation and while walking), replans every ~0.8 s as actors move, and pauses up to 5 s when the next stretch is watched while your current spot is safe (wait_if_exposed=true). If it crosses into a restricted area it stops with a trespassing error and marks the nearby nav nodes as restricted for that outfit. Set stealth=false for plain shortest-distance routing, avoid_trespass=false (or allow_trespass=true) to allow restricted areas, wait_if_exposed=false to never pause. Targets that are NOT on the walkable floor (items on counters/tables/planks) snap to the nearest reachable grid node (snapped_to_node:true, snap_reason, hint). Stuck detection: no movement / no progress for a few seconds -> backs up + sidesteps, re-plans, up to 4 retries. Result includes a 'stealth' report (risk_level, exposed_waypoints, exposure_score, known_legal_nodes, known_restricted_nodes, waited_for_clear_ms, replans, top_observer, warnings). Returns a task status immediately; poll get_action_status until done/failed. Use plan_path to preview the route and its stealth report.",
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
                        "avoid_trespass": { "type": "boolean", "description": "Refuse to enter nav nodes learned as restricted for your current outfit. Default true." },
                        "allow_trespass": { "type": "boolean", "description": "When true, overrides avoid_trespass to false (go through restricted areas). Default false." },
                        "wait_if_exposed": { "type": "boolean", "description": "Pause up to 5 s when the next stretch is watched while your current spot is safe. Default true." }
                    },
                    "required": [ "x", "y", "z" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "plan_path",
                "description": "Synchronously compute (but do not walk) a STEALTH-AWARE reasoning-grid route from the player's current position to (x, y, z). Returns waypoint_count, path_length_m, plan time, waypoints, and a 'stealth' report: risk_level (none/low/medium/high), exposed_waypoints, exposure_score, max_node_risk, top_observer, known_legal_nodes/known_restricted_nodes, blocked_by_trespass and warnings. By default stealth=true (risk-weighted A* around actor vision cones; enforcers see through your disguise, guards are high risk, civilians minor) and avoid_trespass=true (refuses to enter nav nodes learned as restricted for your current outfit; if no legal route exists it fails with blocked_by_trespass=true and explains why). Use it before walking to check whether a route crosses an enforcer/guard cone or a restricted area; then call walk_to_xyz with the same flags.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number" },
                        "y": { "type": "number" },
                        "z": { "type": "number", "description": "Z selects the destination floor." },
                        "stealth": { "type": "boolean", "description": "Risk-weighted routing around actor vision cones. Default true." },
                        "avoid_trespass": { "type": "boolean", "description": "Block nav nodes learned as restricted for your current outfit. Default true." },
                        "allow_trespass": { "type": "boolean", "description": "When true, overrides avoid_trespass to false. Default false." }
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
                "name": "run_sequence",
                "description": "Start an asynchronous sequence of input/automation steps executed in order on the game thread. Step types: key {key, action?=press|down|up, hold_ms?}, mousemove {dx,dy} or {x,y absolute client}, mousebutton {button?, action?=click|down|up, hold_ms?, x?,y?}, mousewheel {delta}, wait {ms}, walk_xyz {x,y,z,tolerance?,run?,timeout_ms?} (reasoning-grid pathfinding, preferred), walk_to {x,y,z?,tolerance?,run?,timeout_ms?,teleport_if_stuck?} (straight line), aim_at {target...,tolerance_deg?,timeout_ms?}, shoot {target?,use_aim?,rounds?,hold_ms?,gap_ms?,aim_ms?,timeout_ms?} (auto-draws a holstered firearm and auto-reloads; same as the shoot tool), equip_item {query?, firearm?, max_cycles?} (equip an inventory item by name, same as the equip_item tool). This is the best way to combine movement, interaction keys, disguise, subdue and shooting into one macro. Poll get_action_status for progress/results.",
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
                "description": "Get the status of the current/last automated action: id, state (idle, running, done, failed, cancelled), current step, message, elapsed time, per-step results and error if failed. Poll this after walk_to/walk_path/aim_at/shoot/run_sequence.",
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
        return s_Tools;
    }
}
