#include "GameTools.h"

#include "ExtraTools.h"
#include "GameplayTools.h"
#include "Log.h"
#include "ReflectionTools.h"

#include <IModSDK.h>
#include <Globals.h>
#include <Functions.h>

#include <Glacier/ZHitman5.h>
#include <Glacier/ZActor.h>
#include <Glacier/ZSpatialEntity.h>
#include <Glacier/ZCameraEntity.h>
#include <Glacier/ZEntity.h>
#include <Glacier/ZScene.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZGameTime.h>
#include <Glacier/ZGameUIManager.h>
#include <Glacier/ZMath.h>
#include <Glacier/ZOutfit.h>
#include <Glacier/ZPrimitives.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
    constexpr const char* c_ModVersion = "0.11.1.1";
    constexpr float c_Rad2Deg = 57.29577951308232f;
    constexpr float c_Deg2Rad = 0.017453292519943295f;

    class ToolError : public std::runtime_error {
    public:
        explicit ToolError(const std::string& p_Message) :
            std::runtime_error(p_Message) {
        }
    };

    // Time / pause state we changed, so that unloading the mod does not leave the
    // game frozen or in slow motion.
    bool g_TimeScaleTouched = false;
    float g_OriginalTimeScale = 1.0f;
    float g_LastTimeScaleSet = 1.0f;

    bool g_PauseTouched = false;
    bool g_OriginalPaused = false;
    bool g_LastPausedSet = false;

    // -------------------------------------------------------------------------
    // Small conversion helpers
    // -------------------------------------------------------------------------

    std::string ToStd(const ZString& p_String) {
        return std::string(p_String.c_str(), p_String.size());
    }

    std::string GuidToString(const ZGuid& p_Guid) {
        if (p_Guid.IsEmpty()) {
            return {};
        }
        return ToStd(p_Guid.ToString());
    }

    std::string ToLower(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    float ClampFloat(const float p_Value, const float p_Min, const float p_Max) {
        return (std::max)(p_Min, (std::min)(p_Max, p_Value));
    }

    nlohmann::json Vec3Json(const SVector3& p_Value) {
        return {
            { "x", p_Value.x },
            { "y", p_Value.y },
            { "z", p_Value.z }
        };
    }

    nlohmann::json Vec3Json(const float4& p_Value) {
        return {
            { "x", p_Value.x },
            { "y", p_Value.y },
            { "z", p_Value.z }
        };
    }

    nlohmann::json MatrixJson(const SMatrix& p_Matrix) {
        return nlohmann::json::array({
            nlohmann::json::array({ p_Matrix.XAxis.x, p_Matrix.XAxis.y, p_Matrix.XAxis.z, p_Matrix.XAxis.w }),
            nlohmann::json::array({ p_Matrix.YAxis.x, p_Matrix.YAxis.y, p_Matrix.YAxis.z, p_Matrix.YAxis.w }),
            nlohmann::json::array({ p_Matrix.ZAxis.x, p_Matrix.ZAxis.y, p_Matrix.ZAxis.z, p_Matrix.ZAxis.w }),
            nlohmann::json::array({ p_Matrix.Trans.x, p_Matrix.Trans.y, p_Matrix.Trans.z, p_Matrix.Trans.w })
        });
    }

    // Extracts yaw/pitch/roll (degrees) from a Z-up entity matrix produced by
    // RotationZ(yaw + 90) * RotationY(-pitch) * RotationX(roll).
    // In HITMAN a character/NPC faces along its local -YAxis (so the canonical
    // matrix RotationZ(90) faces world +X). Yaw 0 faces world +X, positive pitch
    // looks up, positive roll tilts the top of the entity to its right.
    nlohmann::json RotationJson(const SMatrix& p_Matrix) {
        SVector3 s_XAxis(p_Matrix.XAxis);
        SVector3 s_YAxis(p_Matrix.YAxis);
        SVector3 s_ZAxis(p_Matrix.ZAxis);
        s_XAxis.Normalize();
        s_YAxis.Normalize();
        s_ZAxis.Normalize();

        const float s_Pitch = -std::asinf(ClampFloat(s_ZAxis.x, -1.0f, 1.0f)) * c_Rad2Deg;
        const float s_Roll = std::atan2f(-s_ZAxis.y, s_ZAxis.z) * c_Rad2Deg;
        float s_Yaw = std::atan2f(-s_YAxis.x, s_XAxis.x) * c_Rad2Deg - 90.0f;
        if (s_Yaw > 180.0f) {
            s_Yaw -= 360.0f;
        }
        else if (s_Yaw <= -180.0f) {
            s_Yaw += 360.0f;
        }

        return {
            { "yaw", s_Yaw },
            { "pitch", s_Pitch },
            { "roll", s_Roll }
        };
    }

    const char* LoadingStageName(const ESceneLoadingStage p_Stage) {
        switch (p_Stage) {
            case ESceneLoadingStage::eLoading_Start: return "start";
            case ESceneLoadingStage::eLoading_SceneStopped: return "scene_stopped";
            case ESceneLoadingStage::eLoading_SceneDeleted: return "scene_deleted";
            case ESceneLoadingStage::eLoading_AssetsLoaded: return "assets_loaded";
            case ESceneLoadingStage::eLoading_SceneAllocated: return "scene_allocated";
            case ESceneLoadingStage::eLoading_SceneStarted: return "scene_started";
            case ESceneLoadingStage::eLoading_ScenePrecaching: return "scene_precaching";
            case ESceneLoadingStage::eLoading_SceneActivated: return "scene_activated";
            case ESceneLoadingStage::eLoading_ScenePlaying: return "playing";
            default: return "unknown";
        }
    }

    struct CameraSnapshot {
        SMatrix Matrix;
        SVector3 Position;
        SVector3 Right;
        SVector3 Up;
        SVector3 Forward;
        SVector3 Backward;
        float FovY = 0.785398f;
        float Aspect = 16.0f / 9.0f;
        float NearZ = 0.1f;
        float FarZ = 1000.0f;
        SViewport Viewport{ 0, 0, 1920, 1080 };
    };

    CameraSnapshot GetCameraSnapshot() {
        if (!Functions::GetCurrentCamera) {
            throw ToolError("GetCurrentCamera is not available.");
        }

        ZCameraEntity* s_Camera = Functions::GetCurrentCamera->Call();
        if (!s_Camera) {
            throw ToolError("No active camera is available right now.");
        }

        CameraSnapshot s_Snapshot;
        s_Snapshot.Matrix = s_Camera->GetObjectToWorldMatrix();
        s_Snapshot.Position = SVector3(s_Snapshot.Matrix.Trans);

        s_Snapshot.Right = SVector3(s_Snapshot.Matrix.XAxis);
        s_Snapshot.Up = SVector3(s_Snapshot.Matrix.YAxis);
        s_Snapshot.Backward = SVector3(s_Snapshot.Matrix.ZAxis);
        s_Snapshot.Right.Normalize();
        s_Snapshot.Up.Normalize();
        s_Snapshot.Backward.Normalize();
        s_Snapshot.Forward = s_Snapshot.Backward * -1.0f;

        if (ICameraEntity* s_CameraInterface = static_cast<ICameraEntity*>(s_Camera)) {
            s_Snapshot.FovY = s_CameraInterface->GetFov();
            if (!(s_Snapshot.FovY > 0.01f && s_Snapshot.FovY < 3.0f)) {
                const float s_FovDeg = s_CameraInterface->GetFovYDeg();
                s_Snapshot.FovY = (s_FovDeg > 1.0f && s_FovDeg < 170.0f) ? s_FovDeg * c_Deg2Rad : 0.785398f;
            }

            s_Snapshot.NearZ = s_CameraInterface->GetNearZ();
            s_Snapshot.FarZ = s_CameraInterface->GetFarZ();

            if (const SViewport* s_Viewport = s_CameraInterface->GetViewport()) {
                if (s_Viewport->w > 0 && s_Viewport->h > 0) {
                    s_Snapshot.Viewport = *s_Viewport;
                }
            }
        }

        s_Snapshot.Aspect = static_cast<float>(s_Snapshot.Viewport.w) / static_cast<float>(s_Snapshot.Viewport.h);
        if (!(s_Snapshot.Aspect > 0.01f)) {
            s_Snapshot.Aspect = 16.0f / 9.0f;
        }

        return s_Snapshot;
    }

    // -------------------------------------------------------------------------
    // Argument helpers
    // -------------------------------------------------------------------------

    double GetNumber(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required, const double p_Default = 0.0) {
        if (!p_Args.contains(p_Key) || p_Args[p_Key].is_null()) {
            if (p_Required) {
                throw ToolError(std::string("Missing required number argument: '") + p_Key + "'.");
            }
            return p_Default;
        }

        const auto& s_Value = p_Args[p_Key];
        if (!s_Value.is_number()) {
            throw ToolError(std::string("Argument '") + p_Key + "' must be a number.");
        }

        const double s_Result = s_Value.get<double>();
        if (!std::isfinite(s_Result)) {
            throw ToolError(std::string("Argument '") + p_Key + "' must be a finite number.");
        }
        return s_Result;
    }

    bool GetBool(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required, const bool p_Default = false) {
        if (!p_Args.contains(p_Key) || p_Args[p_Key].is_null()) {
            if (p_Required) {
                throw ToolError(std::string("Missing required boolean argument: '") + p_Key + "'.");
            }
            return p_Default;
        }

        const auto& s_Value = p_Args[p_Key];
        if (!s_Value.is_boolean()) {
            throw ToolError(std::string("Argument '") + p_Key + "' must be a boolean.");
        }
        return s_Value.get<bool>();
    }

    int64_t GetInteger(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required, const int64_t p_Default = 0) {
        if (!p_Args.contains(p_Key) || p_Args[p_Key].is_null()) {
            if (p_Required) {
                throw ToolError(std::string("Missing required integer argument: '") + p_Key + "'.");
            }
            return p_Default;
        }

        const auto& s_Value = p_Args[p_Key];
        if (s_Value.is_number_unsigned()) {
            const uint64_t s_Unsigned = s_Value.get<uint64_t>();
            if (s_Unsigned > static_cast<uint64_t>((std::numeric_limits<int64_t>::max)())) {
                throw ToolError(std::string("Argument '") + p_Key + "' is too large.");
            }
            return static_cast<int64_t>(s_Unsigned);
        }
        if (s_Value.is_number_integer()) {
            return s_Value.get<int64_t>();
        }
        if (s_Value.is_number_float()) {
            const double s_Float = s_Value.get<double>();
            if (std::isfinite(s_Float) && std::floor(s_Float) == s_Float &&
                s_Float >= static_cast<double>((std::numeric_limits<int64_t>::min)()) &&
                s_Float <= static_cast<double>((std::numeric_limits<int64_t>::max)())) {
                return static_cast<int64_t>(s_Float);
            }
        }
        throw ToolError(std::string("Argument '") + p_Key + "' must be an integer.");
    }

    uint64_t ParseUInt64Value(const nlohmann::json& p_Value, const char* p_Key) {
        if (p_Value.is_number_unsigned()) {
            return p_Value.get<uint64_t>();
        }
        if (p_Value.is_number_integer()) {
            const int64_t s_Signed = p_Value.get<int64_t>();
            if (s_Signed < 0) {
                throw ToolError(std::string("Argument '") + p_Key + "' must not be negative.");
            }
            return static_cast<uint64_t>(s_Signed);
        }
        if (p_Value.is_number_float()) {
            const double s_Float = p_Value.get<double>();
            if (std::isfinite(s_Float) && s_Float >= 0.0 && std::floor(s_Float) == s_Float && s_Float <= 18446744073709551615.0) {
                return static_cast<uint64_t>(s_Float);
            }
        }
        if (p_Value.is_string()) {
            const std::string s_Text = p_Value.get<std::string>();
            try {
                size_t s_Parsed = 0;
                const uint64_t s_Result = std::stoull(s_Text, &s_Parsed, 0);
                if (s_Parsed != s_Text.size()) {
                    throw ToolError(std::string("Argument '") + p_Key + "' is not a valid integer.");
                }
                return s_Result;
            }
            catch (const ToolError&) {
                throw;
            }
            catch (...) {
                throw ToolError(std::string("Argument '") + p_Key + "' is not a valid integer.");
            }
        }
        throw ToolError(std::string("Argument '") + p_Key + "' must be an integer or a numeric string.");
    }

    std::optional<double> GetOptionalNumber(const nlohmann::json& p_Args, const char* p_Key) {
        if (!p_Args.contains(p_Key) || p_Args[p_Key].is_null()) {
            return std::nullopt;
        }
        return GetNumber(p_Args, p_Key, true);
    }

    // -------------------------------------------------------------------------
    // Engine / entity helpers
    // -------------------------------------------------------------------------

    ZGameTimeManager* RequireGameTimeManager() {
        if (!Globals::GameTimeManager) {
            throw ToolError("Game time manager is not available yet.");
        }
        return Globals::GameTimeManager;
    }

    ZEntitySceneContext* RequireGameplayContext() {
        if (!Globals::Hitman5Module) {
            throw ToolError("HITMAN engine module is not available yet (the game is probably still starting).");
        }

        ZHitman5Module* s_Module = Globals::Hitman5Module;
        if (!s_Module->IsEngineInitialized() || !s_Module->m_pEntitySceneContext) {
            throw ToolError("The engine is not initialized or no scene is loaded yet.");
        }

        ZEntitySceneContext* s_Context = s_Module->m_pEntitySceneContext;
        if (s_Context->m_LoadingStage != ESceneLoadingStage::eLoading_ScenePlaying) {
            throw ToolError(
                std::string("Gameplay is not active yet (loading stage: ") +
                LoadingStageName(s_Context->m_LoadingStage) + "). Wait for the mission to finish loading."
            );
        }

        return s_Context;
    }

    TEntityRef<ZHitman5> GetPlayerOrThrow() {
        IModSDK* s_Sdk = SDK();
        if (!s_Sdk) {
            throw ToolError("ZHMModSDK interface is not available.");
        }

        TEntityRef<ZHitman5> s_Player = s_Sdk->GetLocalPlayer();
        if (!s_Player || s_Player.m_pInterfaceRef == nullptr) {
            throw ToolError("No local player is available right now (the game is probably in a menu or still loading).");
        }
        return s_Player;
    }

    uint64_t GetEntityRuntimeId(ZHitman5* p_Entity) {
        if (!p_Entity) {
            return 0;
        }
        ZEntityRef s_Ref;
        p_Entity->GetID(s_Ref);
        if (s_Ref) {
            if (const auto* s_Type = s_Ref->GetType()) {
                return s_Type->m_nEntityID;
            }
        }
        return 0;
    }

    nlohmann::json TimeJson(ZGameTimeManager* p_Manager) {
        return {
            { "scale", p_Manager->m_fGameTimeMultiplier },
            { "debug_scale", p_Manager->m_fDebugTimeMultiplier },
            { "paused", p_Manager->m_bPaused },
            { "game_seconds", p_Manager->m_tGameTime.ToSeconds() },
            { "real_seconds", p_Manager->m_tRealTime.ToSeconds() },
            { "frames", p_Manager->m_nFrameCount }
        };
    }

    nlohmann::json PlayerJson(const TEntityRef<ZHitman5>& p_Player) {
        ZHitman5* s_Hitman = p_Player.m_pInterfaceRef;
        if (!s_Hitman) {
            throw ToolError("Local player interface is null.");
        }

        nlohmann::json s_Result = nlohmann::json::object();
        // Entity ids are 64-bit values; emit them as decimal strings so JSON
        // clients (e.g. JavaScript) do not round them beyond 2^53.
        s_Result["entity_id"] = std::to_string(GetEntityRuntimeId(s_Hitman));

        ZSpatialEntity* s_Spatial = p_Player.m_entityRef.QueryInterface<ZSpatialEntity>();
        if (s_Spatial) {
            const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
            s_Result["position"] = Vec3Json(s_Matrix.Trans);
            s_Result["rotation"] = RotationJson(s_Matrix);

            // HITMAN characters face along local -YAxis.
            SVector3 s_Forward(
                -s_Matrix.YAxis.x,
                -s_Matrix.YAxis.y,
                -s_Matrix.YAxis.z
            );
            s_Forward.Normalize();
            s_Result["forward"] = Vec3Json(s_Forward);
            s_Result["matrix"] = MatrixJson(s_Matrix);
        }
        else {
            s_Result["position"] = nullptr;
            s_Result["rotation"] = nullptr;
            s_Result["forward"] = nullptr;
            s_Result["matrix"] = nullptr;
            s_Result["warning"] = "Player has no ZSpatialEntity interface.";
        }

        if (s_Hitman->m_pHealth) {
            s_Result["health"] = {
                { "current", s_Hitman->m_pHealth->m_fHitPoints.Get() },
                { "max", s_Hitman->m_pHealth->m_fMaxHitPoints.Get() }
            };
        }
        else {
            s_Result["health"] = nullptr;
        }

        s_Result["invincible"] = s_Hitman->m_bIsInvincible;
        s_Result["velocity"] = s_Hitman->m_fVelocity;
        // 64-bit flag masks are strings for the same precision reason as ids.
        s_Result["movement_flags"] = std::to_string(s_Hitman->m_nMovementFlags);
        s_Result["locomotion_flags"] = s_Hitman->m_nLocomotionFlag;
        s_Result["custom_flags"] = std::to_string(s_Hitman->m_nCustomFlags);
        s_Result["infinite_ammo"] =
            (s_Hitman->m_nCustomFlags & static_cast<uint64_t>(ECustomFlags::eLIMITED_AMMO)) == 0;

        nlohmann::json s_Outfit = {
            { "initial_outfit_id", GuidToString(s_Hitman->m_InitialOutfitId) },
            { "charset", s_Hitman->m_nOutfitCharset },
            { "variation", s_Hitman->m_nOutfitVariation }
        };
        if (s_Hitman->m_rOutfitKit.m_pInterfaceRef) {
            const ZGlobalOutfitKit* s_Kit = s_Hitman->m_rOutfitKit.m_pInterfaceRef;
            s_Outfit["name"] = ToStd(s_Kit->m_sCommonName);
            s_Outfit["title"] = ToStd(s_Kit->m_sTitle);
            s_Outfit["id"] = GuidToString(s_Kit->m_sId);
        }
        s_Result["outfit"] = s_Outfit;

        return s_Result;
    }

    SMatrix BuildTeleportMatrix(
        const SMatrix& p_Current,
        const SVector3& p_Position,
        const std::optional<double>& p_Yaw,
        const std::optional<double>& p_Pitch,
        const std::optional<double>& p_Roll
    ) {
        SMatrix s_Result;

        if (p_Yaw.has_value() || p_Pitch.has_value() || p_Roll.has_value()) {
            // Characters face along local -YAxis; adding 90 degrees maps world
            // yaw (0 = +X) onto the engine's canonical entity orientation.
            const float s_Yaw = (static_cast<float>(p_Yaw.value_or(0.0)) + 90.0f) * c_Deg2Rad;
            const float s_Pitch = static_cast<float>(p_Pitch.value_or(0.0)) * c_Deg2Rad;
            const float s_Roll = static_cast<float>(p_Roll.value_or(0.0)) * c_Deg2Rad;

            const SMatrix s_Rotation = SMatrix(DirectX::XMMatrixRotationZ(s_Yaw)) *
                SMatrix(DirectX::XMMatrixRotationY(-s_Pitch)) *
                SMatrix(DirectX::XMMatrixRotationX(s_Roll));

            const SVector3 s_Scale = p_Current.GetScale();
            SMatrix s_RotationCopy = s_Rotation;
            s_Result = SMatrix::ScaleTransform(s_Scale, s_RotationCopy);
        }
        else {
            // Keep the current orientation and scale and only move the entity.
            s_Result = p_Current;
        }

        s_Result.Trans = float4(p_Position.x, p_Position.y, p_Position.z, 1.0f);
        return s_Result;
    }

    void ApplyTeleport(ZSpatialEntity* p_Spatial, const nlohmann::json& p_Args) {
        if (!p_Spatial) {
            throw ToolError("Entity has no spatial interface and cannot be teleported.");
        }

        const double s_X = GetNumber(p_Args, "x", true);
        const double s_Y = GetNumber(p_Args, "y", true);
        const double s_Z = GetNumber(p_Args, "z", true);

        constexpr double c_MaxCoordinate = 1000000.0;
        if (std::fabs(s_X) > c_MaxCoordinate || std::fabs(s_Y) > c_MaxCoordinate || std::fabs(s_Z) > c_MaxCoordinate) {
            throw ToolError("Coordinates are out of range (must be within +/- 1,000,000).");
        }

        const std::optional<double> s_Yaw = GetOptionalNumber(p_Args, "yaw");
        const std::optional<double> s_Pitch = GetOptionalNumber(p_Args, "pitch");
        const std::optional<double> s_Roll = GetOptionalNumber(p_Args, "roll");

        const SMatrix s_Current = p_Spatial->GetObjectToWorldMatrix();
        const SMatrix s_Next = BuildTeleportMatrix(
            s_Current,
            SVector3(static_cast<float>(s_X), static_cast<float>(s_Y), static_cast<float>(s_Z)),
            s_Yaw, s_Pitch, s_Roll
        );

        p_Spatial->SetObjectToWorldMatrixFromEditor(s_Next);
    }

    std::optional<SVector3> TryGetPlayerPosition() {
        try {
            const TEntityRef<ZHitman5> s_Player = GetPlayerOrThrow();
            ZSpatialEntity* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();
            if (!s_Spatial) {
                return std::nullopt;
            }
            const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
            return SVector3(s_Matrix.Trans);
        }
        catch (...) {
            return std::nullopt;
        }
    }

    std::string GetActorNameString(ZActor* p_Actor) {
        std::string s_Name = ToStd(p_Actor->GetActorName());
        if (s_Name.empty()) {
            s_Name = ToStd(p_Actor->m_sActorName);
        }
        return s_Name;
    }

    nlohmann::json ActorJson(ZActor* p_Actor, const std::optional<SVector3>& p_PlayerPosition, const bool p_Detailed) {
        nlohmann::json s_Result = nlohmann::json::object();

        ZEntityRef s_EntityRef;
        p_Actor->GetID(s_EntityRef);

        uint64_t s_EntityId = 0;
        if (s_EntityRef) {
            if (const auto* s_Type = s_EntityRef->GetType()) {
                s_EntityId = s_Type->m_nEntityID;
            }
        }

        s_Result["id"] = std::to_string(s_EntityId);
        s_Result["runtime_id"] = p_Actor->m_nActorRuntimeId;
        s_Result["name"] = GetActorNameString(p_Actor);

        ZSpatialEntity* s_Spatial = s_EntityRef ? s_EntityRef.QueryInterface<ZSpatialEntity>() : nullptr;
        if (s_Spatial) {
            const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
            s_Result["position"] = Vec3Json(s_Matrix.Trans);
            s_Result["rotation"] = RotationJson(s_Matrix);
            if (p_Detailed) {
                s_Result["matrix"] = MatrixJson(s_Matrix);
            }
            if (p_PlayerPosition.has_value()) {
                const double s_Dx = static_cast<double>(s_Matrix.Trans.x) - static_cast<double>(p_PlayerPosition->x);
                const double s_Dy = static_cast<double>(s_Matrix.Trans.y) - static_cast<double>(p_PlayerPosition->y);
                const double s_Dz = static_cast<double>(s_Matrix.Trans.z) - static_cast<double>(p_PlayerPosition->z);
                s_Result["distance"] = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz);
            }
        }
        else {
            s_Result["position"] = nullptr;
            s_Result["rotation"] = nullptr;
            if (p_PlayerPosition.has_value()) {
                s_Result["distance"] = nullptr;
            }
        }

        // IsAlive()/IsDead() are both "not alive" for pacified actors on 3.300.1.0: check
        // IsPacified() first so knockouts are not reported as deaths.
        const bool s_Pacified = p_Actor->IsPacified();
        const bool s_Alive = !s_Pacified && p_Actor->IsAlive();
        const bool s_Dead = !s_Pacified && !s_Alive;
        s_Result["hp"] = p_Actor->m_fCurrentHitPoints;
        s_Result["status"] = s_Pacified ? "unconscious" : (s_Dead ? "dead" : "alive");
        s_Result["alive"] = s_Alive;
        s_Result["dead"] = s_Dead;
        s_Result["pacified"] = s_Pacified;
        s_Result["enabled"] = static_cast<bool>(p_Actor->m_bEnabled);
        s_Result["activated"] = static_cast<bool>(p_Actor->m_bActorActivated);
        s_Result["is_target"] = static_cast<bool>(p_Actor->m_bContractTarget);
        s_Result["is_named"] = static_cast<bool>(p_Actor->m_bIsNamedNPC);
        s_Result["is_enforcer"] = static_cast<bool>(p_Actor->m_bIsActiveEnforcer);
        s_Result["sees_through_disguise"] = static_cast<bool>(p_Actor->m_bIsActiveEnforcer);
        s_Result["is_potential_enforcer"] = static_cast<bool>(p_Actor->m_bIsPotentialEnforcer);
        s_Result["is_dynamic_enforcer"] = static_cast<bool>(p_Actor->m_bIsDynamicEnforcer);
        s_Result["is_crowd"] = static_cast<bool>(p_Actor->m_bCrowdCharacter);

        nlohmann::json s_Outfit = {
            { "id", GuidToString(p_Actor->m_OutfitRepositoryID) },
            { "charset", p_Actor->m_nOutfitCharset },
            { "variation", p_Actor->m_nOutfitVariation }
        };
        if (p_Actor->m_rOutfit.m_pInterfaceRef) {
            const ZGlobalOutfitKit* s_Kit = p_Actor->m_rOutfit.m_pInterfaceRef;
            s_Outfit["name"] = ToStd(s_Kit->m_sCommonName);
            s_Outfit["title"] = ToStd(s_Kit->m_sTitle);
        }
        s_Result["outfit"] = s_Outfit;

        return s_Result;
    }

    ZActor* FindActorOrThrow(const nlohmann::json& p_Args) {
        const bool s_HasId = p_Args.contains("id") && !p_Args["id"].is_null();
        const bool s_HasName = p_Args.contains("name") && !p_Args["name"].is_null();

        if (s_HasId == s_HasName) {
            throw ToolError("Provide exactly one of 'id' or 'name'.");
        }

        if (!Globals::ActorManager) {
            throw ToolError("Actor manager is not available yet.");
        }

        ZActorManager* s_Manager = Globals::ActorManager;

        if (s_HasId) {
            const uint64_t s_Id = ParseUInt64Value(p_Args["id"], "id");
            for (const auto& s_Entry : s_Manager->m_activatedActors) {
                ZActor* s_Actor = s_Entry.m_pInterfaceRef;
                if (!s_Actor) {
                    continue;
                }
                ZEntityRef s_Ref;
                s_Actor->GetID(s_Ref);
                if (s_Ref && s_Ref->GetType() && s_Ref->GetType()->m_nEntityID == s_Id) {
                    return s_Actor;
                }
            }
            throw ToolError("No active actor found with id " + std::to_string(s_Id) + ".");
        }

        if (!p_Args["name"].is_string()) {
            throw ToolError("Argument 'name' must be a string.");
        }

        const std::string s_Target = ToLower(p_Args["name"].get<std::string>());
        if (s_Target.empty()) {
            throw ToolError("Argument 'name' must not be empty.");
        }

        ZActor* s_PartialMatch = nullptr;
        for (const auto& s_Entry : s_Manager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (!s_Actor) {
                continue;
            }
            const std::string s_Name = ToLower(GetActorNameString(s_Actor));
            if (s_Name == s_Target) {
                return s_Actor;
            }
            if (s_PartialMatch == nullptr && s_Name.find(s_Target) != std::string::npos) {
                s_PartialMatch = s_Actor;
            }
        }

        if (s_PartialMatch != nullptr) {
            return s_PartialMatch;
        }

        throw ToolError("No active actor found with name containing '" + p_Args["name"].get<std::string>() + "'.");
    }

    // -------------------------------------------------------------------------
    // Tool implementations
    // -------------------------------------------------------------------------

    uint64_t FileTimeToUnixMs(const FILETIME& p_Time) {
        ULARGE_INTEGER s_Value{};
        s_Value.LowPart = p_Time.dwLowDateTime;
        s_Value.HighPart = p_Time.dwHighDateTime;
        constexpr uint64_t c_EpochDiff100ns = 116444736000000000ull; // 1601 -> 1970
        if (s_Value.QuadPart <= c_EpochDiff100ns) {
            return 0;
        }
        return (s_Value.QuadPart - c_EpochDiff100ns) / 10000ull;
    }

    bool GetPathWriteInfo(const std::filesystem::path& p_Path, uint64_t& p_ModifiedUnixMs, uint64_t& p_SizeBytes) {
        WIN32_FILE_ATTRIBUTE_DATA s_Data{};
        if (!GetFileAttributesExW(p_Path.c_str(), GetFileExInfoStandard, &s_Data)) {
            return false;
        }
        p_ModifiedUnixMs = FileTimeToUnixMs(s_Data.ftLastWriteTime);
        ULARGE_INTEGER s_Size{};
        s_Size.LowPart = s_Data.nFileSizeLow;
        s_Size.HighPart = s_Data.nFileSizeHigh;
        p_SizeBytes = s_Size.QuadPart;
        return true;
    }

    std::string WideToUtf8(const std::wstring& p_Value) {
        if (p_Value.empty()) {
            return {};
        }
        const int s_Len = WideCharToMultiByte(CP_UTF8, 0, p_Value.c_str(), static_cast<int>(p_Value.size()), nullptr, 0, nullptr, nullptr);
        if (s_Len <= 0) {
            return {};
        }
        std::string s_Out(static_cast<size_t>(s_Len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, p_Value.c_str(), static_cast<int>(p_Value.size()), s_Out.data(), s_Len, nullptr, nullptr);
        return s_Out;
    }

    std::wstring AnsiToWide(const std::string& p_Value) {
        if (p_Value.empty()) {
            return {};
        }
        const int s_Len = MultiByteToWideChar(CP_ACP, 0, p_Value.c_str(), static_cast<int>(p_Value.size()), nullptr, 0);
        if (s_Len <= 0) {
            return {};
        }
        std::wstring s_Out(static_cast<size_t>(s_Len), L'\0');
        MultiByteToWideChar(CP_ACP, 0, p_Value.c_str(), static_cast<int>(p_Value.size()), s_Out.data(), s_Len);
        return s_Out;
    }

    bool IsDirectoryPathW(const std::wstring& p_Path) {
        if (p_Path.empty() || p_Path.size() >= MAX_PATH) {
            return false;
        }
        const DWORD s_Attr = GetFileAttributesW(p_Path.c_str());
        return s_Attr != INVALID_FILE_ATTRIBUTES && (s_Attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    nlohmann::json ListSaveSlotsJson() {
        std::string s_SteamPath;
        HKEY s_Key = nullptr;
        if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", 0, KEY_READ, &s_Key) == ERROR_SUCCESS) {
            char s_Buf[MAX_PATH]{};
            DWORD s_Size = sizeof(s_Buf);
            DWORD s_Type = 0;
            if (RegQueryValueExA(s_Key, "SteamPath", nullptr, &s_Type, reinterpret_cast<LPBYTE>(s_Buf), &s_Size) == ERROR_SUCCESS && s_Type == REG_SZ) {
                s_SteamPath = s_Buf;
            }
            RegCloseKey(s_Key);
        }
        if (s_SteamPath.empty()) {
            if (const char* s_Env = std::getenv("STEAM_PATH")) {
                s_SteamPath = s_Env;
            }
        }
        std::vector<std::wstring> s_UserdataRoots;
        if (!s_SteamPath.empty()) {
            std::wstring s_Root = AnsiToWide(s_SteamPath);
            for (wchar_t& s_Char : s_Root) {
                if (s_Char == L'/') {
                    s_Char = L'\\';
                }
            }
            if (!s_Root.empty() && s_Root.back() != L'\\') {
                s_Root += L'\\';
            }
            s_UserdataRoots.push_back(s_Root + L"userdata");
        }
        s_UserdataRoots.emplace_back(L"C:\\Program Files (x86)\\Steam\\userdata");
        s_UserdataRoots.emplace_back(L"C:\\Program Files\\Steam\\userdata");

        struct SaveEntry {
            uint64_t m_ModifiedMs = 0;
            uint64_t m_DataBytes = 0;
            uint64_t m_IndexBytes = 0;
            std::string m_Slot;
            std::string m_Kind;
            std::string m_Path;
            std::string m_SteamUser;
        };
        std::vector<SaveEntry> s_Saves;
        std::string s_UsedRoot;
        for (const std::wstring& s_Root : s_UserdataRoots) {
            if (!IsDirectoryPathW(s_Root)) {
                continue;
            }
            bool s_FoundHere = false;
            WIN32_FIND_DATAW s_UserData{};
            const std::wstring s_UserPattern = s_Root + L"\\*";
            HANDLE s_UserFind = FindFirstFileW(s_UserPattern.c_str(), &s_UserData);
            if (s_UserFind != INVALID_HANDLE_VALUE) {
                do {
                    if ((s_UserData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        continue;
                    }
                    const std::wstring s_User = s_UserData.cFileName;
                    if (s_User == L"." || s_User == L"..") {
                        continue;
                    }
                    const std::wstring s_Remote = s_Root + L"\\" + s_User + L"\\1659040\\remote";
                    if (!IsDirectoryPathW(s_Remote)) {
                        continue;
                    }
                    WIN32_FIND_DATAW s_SlotData{};
                    const std::wstring s_SlotPattern = s_Remote + L"\\*";
                    HANDLE s_SlotFind = FindFirstFileW(s_SlotPattern.c_str(), &s_SlotData);
                    if (s_SlotFind == INVALID_HANDLE_VALUE) {
                        continue;
                    }
                    do {
                        if ((s_SlotData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                            continue;
                        }
                        const std::wstring s_Slot = s_SlotData.cFileName;
                        std::string s_Kind;
                        if (s_Slot.rfind(L"AutoSave", 0) == 0) {
                            s_Kind = "autosave";
                        }
                        else if (s_Slot.rfind(L"QuickSave", 0) == 0) {
                            s_Kind = "quicksave";
                        }
                        else {
                            continue;
                        }
                        const std::wstring s_SlotDir = s_Remote + L"\\" + s_Slot;
                        const std::wstring s_DataPath = s_SlotDir + L"\\data.save";
                        WIN32_FILE_ATTRIBUTE_DATA s_DataInfo{};
                        if (!GetFileAttributesExW(s_DataPath.c_str(), GetFileExInfoStandard, &s_DataInfo)) {
                            continue;
                        }
                        WIN32_FILE_ATTRIBUTE_DATA s_IndexInfo{};
                        uint64_t s_IndexTime = 0;
                        uint64_t s_IndexSize = 0;
                        const std::wstring s_IndexPath = s_SlotDir + L"\\index.save";
                        if (GetFileAttributesExW(s_IndexPath.c_str(), GetFileExInfoStandard, &s_IndexInfo)) {
                            s_IndexTime = FileTimeToUnixMs(s_IndexInfo.ftLastWriteTime);
                            ULARGE_INTEGER s_ISize{};
                            s_ISize.LowPart = s_IndexInfo.nFileSizeLow;
                            s_ISize.HighPart = s_IndexInfo.nFileSizeHigh;
                            s_IndexSize = s_ISize.QuadPart;
                        }
                        ULARGE_INTEGER s_DSize{};
                        s_DSize.LowPart = s_DataInfo.nFileSizeLow;
                        s_DSize.HighPart = s_DataInfo.nFileSizeHigh;
                        SaveEntry s_Entry;
                        s_Entry.m_ModifiedMs = (std::max)(FileTimeToUnixMs(s_DataInfo.ftLastWriteTime), s_IndexTime);
                        s_Entry.m_DataBytes = s_DSize.QuadPart;
                        s_Entry.m_IndexBytes = s_IndexSize;
                        s_Entry.m_Slot = WideToUtf8(s_Slot);
                        s_Entry.m_Kind = s_Kind;
                        s_Entry.m_Path = WideToUtf8(s_SlotDir);
                        s_Entry.m_SteamUser = WideToUtf8(s_User);
                        s_Saves.push_back(std::move(s_Entry));
                        s_FoundHere = true;
                    } while (FindNextFileW(s_SlotFind, &s_SlotData));
                    FindClose(s_SlotFind);
                } while (FindNextFileW(s_UserFind, &s_UserData));
                FindClose(s_UserFind);
            }
            if (s_FoundHere) {
                s_UsedRoot = WideToUtf8(s_Root);
                break;
            }
        }
        std::sort(s_Saves.begin(), s_Saves.end(), [](const SaveEntry& p_A, const SaveEntry& p_B) {
            return p_A.m_ModifiedMs > p_B.m_ModifiedMs;
        });
        nlohmann::json s_List = nlohmann::json::array();
        for (size_t i = 0; i < s_Saves.size() && i < 40; ++i) {
            const SaveEntry& s_Entry = s_Saves[i];
            s_List.push_back({
                { "slot", s_Entry.m_Slot },
                { "kind", s_Entry.m_Kind },
                { "steam_user", s_Entry.m_SteamUser },
                { "modified_unix_ms", s_Entry.m_ModifiedMs },
                { "data_bytes", s_Entry.m_DataBytes },
                { "index_bytes", s_Entry.m_IndexBytes },
                { "path", s_Entry.m_Path },
                { "newest", i == 0 }
            });
        }
        return {
            { "found", !s_List.empty() },
            { "userdata_root", s_UsedRoot },
            { "slots", std::move(s_List) },
            { "note", "Save files are listed newest first from Steam userdata/1659040/remote (AutoSave*/QuickSave*). Metadata inside the save is engine-encrypted, so slot name + modification time + size are the reliable identity; the newest autosave may be from an older attempt/checkpoint." }
        };
    }

    nlohmann::json ToolGetState(const nlohmann::json& p_Args) {
        nlohmann::json s_Result = {
            { "mod", { { "name", "HitmanMCP" }, { "version", c_ModVersion } } }
        };

        bool s_EngineInitialized = false;
        ZEntitySceneContext* s_Context = nullptr;
        if (Globals::Hitman5Module) {
            s_EngineInitialized = Globals::Hitman5Module->IsEngineInitialized();
            s_Context = Globals::Hitman5Module->m_pEntitySceneContext;
        }
        s_Result["engine_initialized"] = s_EngineInitialized;

        nlohmann::json s_Scene = {
            { "context_present", s_Context != nullptr },
            { "loaded", false },
            { "in_gameplay", false }
        };

        if (s_Context) {
            const ESceneLoadingStage s_Stage = s_Context->m_LoadingStage;
            s_Scene["loaded"] = static_cast<bool>(s_Context->m_pScene);
            s_Scene["stage"] = static_cast<int>(s_Stage);
            s_Scene["stage_name"] = LoadingStageName(s_Stage);
            s_Scene["in_gameplay"] = s_Stage == ESceneLoadingStage::eLoading_ScenePlaying;
            s_Scene["progress"] = s_Context->GetLoadingProgress();
            s_Scene["resource"] = ToStd(s_Context->m_SceneInitParameters.m_SceneResource);
            s_Scene["type"] = ToStd(s_Context->m_SceneInitParameters.m_Type);
            s_Scene["code_name_hint"] = ToStd(s_Context->m_SceneInitParameters.m_CodeNameHint);
        }
        s_Result["scene"] = s_Scene;

        bool s_PlayerPresent = false;
        if (IModSDK* s_Sdk = SDK()) {
            const TEntityRef<ZHitman5> s_Player = s_Sdk->GetLocalPlayer();
            s_PlayerPresent = static_cast<bool>(s_Player) && s_Player.m_pInterfaceRef != nullptr;
        }
        s_Result["player_present"] = s_PlayerPresent;

        size_t s_ActorCount = 0;
        if (Globals::ActorManager) {
            s_ActorCount = Globals::ActorManager->m_activatedActors.size();
        }
        s_Result["actor_count"] = s_ActorCount;

        if (Globals::GameTimeManager) {
            s_Result["time"] = TimeJson(Globals::GameTimeManager);
        }
        else {
            s_Result["time"] = nullptr;
        }

        // Menu / pause context: the game's pause flag + scene/loading stage. While a pause
        // menu, tutorial popup or loading screen is open the game is paused/not in gameplay
        // and gameplay keys do nothing; dismiss popups with Enter and menus with Esc.
        nlohmann::json s_Menu = {
            { "paused", Globals::GameTimeManager ? Globals::GameTimeManager->m_bPaused : false },
            { "in_gameplay", s_Scene.value("in_gameplay", false) },
            { "stage_name", s_Scene.value("stage_name", "") },
            { "open_overlay_guess", !s_Scene.value("in_gameplay", false) && s_Scene.value("loaded", false) ? "loading/menu" :
                (Globals::GameTimeManager && Globals::GameTimeManager->m_bPaused ? "paused_popup_or_menu" : "none") },
            { "note", "open_overlay_guess is derived from the pause flag and loading stage (paused_popup_or_menu usually means a pause menu/tutorial popup is open: press Enter to dismiss popups, Esc for menus; a screenshot confirms)." }
        };
        s_Result["menu"] = std::move(s_Menu);
        s_Result["playstyle"] = ExtraTools::GetPlaystyle();
        {
            const GameplayTools::MissionAttemptInfo s_Attempt = GameplayTools::GetMissionAttemptInfo();
            s_Result["attempt"] = {
                { "attempt_id", s_Attempt.m_AttemptId },
                { "ledger_reset_reason", s_Attempt.m_ResetReason }
            };
        }

        if (GetBool(p_Args, "include_saves", false, false)) {
            s_Result["saves"] = ListSaveSlotsJson();
        }

        return s_Result;
    }

    nlohmann::json ToolGetPlayer(const nlohmann::json&) {
        const TEntityRef<ZHitman5> s_Player = GetPlayerOrThrow();
        return PlayerJson(s_Player);
    }

    nlohmann::json ToolTeleportPlayer(const nlohmann::json& p_Args) {
        RequireGameplayContext();

        const TEntityRef<ZHitman5> s_Player = GetPlayerOrThrow();
        ZSpatialEntity* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();
        if (!s_Spatial) {
            throw ToolError("The local player has no ZSpatialEntity interface.");
        }

        ApplyTeleport(s_Spatial, p_Args);

        nlohmann::json s_Result = PlayerJson(s_Player);
        s_Result["teleported"] = true;
        return s_Result;
    }

    nlohmann::json ToolGetCamera(const nlohmann::json&) {
        const CameraSnapshot s_Camera = GetCameraSnapshot();

        return nlohmann::json{
            { "position", Vec3Json(s_Camera.Position) },
            { "forward", Vec3Json(s_Camera.Forward) },
            { "right", Vec3Json(s_Camera.Right) },
            { "up", Vec3Json(s_Camera.Up) },
            { "matrix", MatrixJson(s_Camera.Matrix) },
            { "fov_y_degrees", s_Camera.FovY * c_Rad2Deg },
            { "fov", s_Camera.FovY },
            { "aspect", s_Camera.Aspect },
            { "near", s_Camera.NearZ },
            { "far", s_Camera.FarZ },
            { "viewport", {
                { "x", s_Camera.Viewport.x },
                { "y", s_Camera.Viewport.y },
                { "width", s_Camera.Viewport.w },
                { "height", s_Camera.Viewport.h }
            } }
        };
    }

    bool IsPlaceholderActor(ZActor* p_Actor) {
        if (!p_Actor) {
            return true;
        }
        const std::string s_Name = ToLower(GetActorNameString(p_Actor));
        if (s_Name == "john doe" || s_Name == "jane doe") {
            return true;
        }
        if (p_Actor->m_rOutfit.m_pInterfaceRef) {
            const std::string s_Common = ToLower(ToStd(p_Actor->m_rOutfit.m_pInterfaceRef->m_sCommonName));
            const std::string s_Title = ToLower(ToStd(p_Actor->m_rOutfit.m_pInterfaceRef->m_sTitle));
            const bool s_PlaceholderOutfit = s_Common.find("fix me") != std::string::npos || s_Common.find("noname") != std::string::npos ||
                s_Title.find("fix me") != std::string::npos || s_Title.find("noname") != std::string::npos;
            if (s_PlaceholderOutfit && (s_Name == "john doe" || s_Name == "jane doe" || s_Name.empty())) {
                return true;
            }
        }
        return false;
    }

    nlohmann::json ToolGetActors(const nlohmann::json& p_Args) {
        const bool s_IncludeDead = GetBool(p_Args, "include_dead", false, true);
        const bool s_IncludePlaceholders = GetBool(p_Args, "include_placeholders", false, false);
        int64_t s_Limit = GetInteger(p_Args, "limit", false, 100);
        if (s_Limit < 1 || s_Limit > 500) {
            throw ToolError("Argument 'limit' must be between 1 and 500.");
        }

        std::optional<double> s_MaxDistance;
        if (p_Args.contains("max_distance") && !p_Args["max_distance"].is_null()) {
            s_MaxDistance = GetNumber(p_Args, "max_distance", true);
            if (*s_MaxDistance < 0.0) {
                throw ToolError("Argument 'max_distance' must not be negative.");
            }
        }

        const std::optional<SVector3> s_PlayerPosition = TryGetPlayerPosition();

        std::vector<nlohmann::json> s_Actors;
        if (Globals::ActorManager) {
            for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
                ZActor* s_Actor = s_Entry.m_pInterfaceRef;
                if (!s_Actor) {
                    continue;
                }
                if (!s_IncludeDead && !static_cast<bool>(s_Actor->m_bAlive)) {
                    continue;
                }
                if (!s_IncludePlaceholders && IsPlaceholderActor(s_Actor)) {
                    continue;
                }

                nlohmann::json s_ActorJson = ActorJson(s_Actor, s_PlayerPosition, false);

                if (s_MaxDistance.has_value()) {
                    if (!s_ActorJson.contains("distance") || s_ActorJson["distance"].is_null()) {
                        continue;
                    }
                    if (s_ActorJson["distance"].get<double>() > *s_MaxDistance) {
                        continue;
                    }
                }

                s_Actors.push_back(std::move(s_ActorJson));
            }
        }

        if (s_PlayerPosition.has_value()) {
            std::sort(
                s_Actors.begin(), s_Actors.end(),
                [](const nlohmann::json& p_Left, const nlohmann::json& p_Right) {
                    const bool s_LeftHasDistance = p_Left.contains("distance") && p_Left["distance"].is_number();
                    const bool s_RightHasDistance = p_Right.contains("distance") && p_Right["distance"].is_number();
                    if (s_LeftHasDistance != s_RightHasDistance) {
                        return s_LeftHasDistance;
                    }
                    if (!s_LeftHasDistance) {
                        return false;
                    }
                    return p_Left["distance"].get<double>() < p_Right["distance"].get<double>();
                }
            );
        }

        const size_t s_TotalMatching = s_Actors.size();
        const size_t s_Count = (std::min)(s_Actors.size(), static_cast<size_t>(s_Limit));

        nlohmann::json s_Result = {
            { "total_matching", s_TotalMatching },
            { "count", s_Count }
        };
        if (s_PlayerPosition.has_value()) {
            s_Result["player_position"] = Vec3Json(*s_PlayerPosition);
        }

        nlohmann::json s_Array = nlohmann::json::array();
        for (size_t i = 0; i < s_Count; ++i) {
            s_Array.push_back(std::move(s_Actors[i]));
        }
        s_Result["actors"] = std::move(s_Array);

        return s_Result;
    }

    nlohmann::json ToolGetActor(const nlohmann::json& p_Args) {
        ZActor* s_Actor = FindActorOrThrow(p_Args);
        const std::optional<SVector3> s_PlayerPosition = TryGetPlayerPosition();
        return nlohmann::json{
            { "actor", ActorJson(s_Actor, s_PlayerPosition, true) }
        };
    }

    nlohmann::json ToolTeleportActor(const nlohmann::json& p_Args) {
        RequireGameplayContext();

        ZActor* s_Actor = FindActorOrThrow(p_Args);
        ZEntityRef s_EntityRef;
        s_Actor->GetID(s_EntityRef);
        ZSpatialEntity* s_Spatial = s_EntityRef ? s_EntityRef.QueryInterface<ZSpatialEntity>() : nullptr;
        if (!s_Spatial) {
            throw ToolError("The actor has no ZSpatialEntity interface and cannot be teleported.");
        }

        ApplyTeleport(s_Spatial, p_Args);

        const std::optional<SVector3> s_PlayerPosition = TryGetPlayerPosition();
        return nlohmann::json{
            { "teleported", true },
            { "actor", ActorJson(s_Actor, s_PlayerPosition, true) }
        };
    }

    nlohmann::json ToolGetTimeScale(const nlohmann::json&) {
        return TimeJson(RequireGameTimeManager());
    }

    nlohmann::json ToolSetTimeScale(const nlohmann::json& p_Args) {
        ZGameTimeManager* s_Manager = RequireGameTimeManager();

        const double s_Scale = GetNumber(p_Args, "scale", true);
        if (s_Scale < 0.001 || s_Scale > 20.0) {
            throw ToolError("Argument 'scale' must be between 0.001 and 20.0 (use set_paused to freeze the game).");
        }

        if (!g_TimeScaleTouched) {
            g_OriginalTimeScale = s_Manager->m_fGameTimeMultiplier;
            g_TimeScaleTouched = true;
        }

        const float s_NewScale = static_cast<float>(s_Scale);
        s_Manager->m_fGameTimeMultiplier = s_NewScale;
        g_LastTimeScaleSet = s_NewScale;

        return TimeJson(s_Manager);
    }

    nlohmann::json ToolSetPaused(const nlohmann::json& p_Args) {
        ZGameTimeManager* s_Manager = RequireGameTimeManager();

        const bool s_Paused = GetBool(p_Args, "paused", true);

        if (!g_PauseTouched) {
            g_OriginalPaused = s_Manager->m_bPaused;
            g_PauseTouched = true;
        }

        s_Manager->m_bPaused = s_Paused;
        g_LastPausedSet = s_Paused;

        return TimeJson(s_Manager);
    }

    nlohmann::json ToolSetPlayerInvincible(const nlohmann::json& p_Args) {
        const TEntityRef<ZHitman5> s_Player = GetPlayerOrThrow();
        const bool s_Enabled = GetBool(p_Args, "enabled", true);

        s_Player.m_pInterfaceRef->m_bIsInvincible = s_Enabled;

        return nlohmann::json{
            { "invincible", static_cast<bool>(s_Player.m_pInterfaceRef->m_bIsInvincible) },
            { "entity_id", std::to_string(GetEntityRuntimeId(s_Player.m_pInterfaceRef)) }
        };
    }

    nlohmann::json ToolWorldToScreen(const nlohmann::json& p_Args) {
        const double s_X = GetNumber(p_Args, "x", true);
        const double s_Y = GetNumber(p_Args, "y", true);
        const double s_Z = GetNumber(p_Args, "z", true);

        // Project using the live camera returned by Functions::GetCurrentCamera
        // (the SDK's cached renderer matrices can lag behind scene changes).
        const CameraSnapshot s_Camera = GetCameraSnapshot();

        const SVector3 s_Delta(
            static_cast<float>(s_X) - s_Camera.Position.x,
            static_cast<float>(s_Y) - s_Camera.Position.y,
            static_cast<float>(s_Z) - s_Camera.Position.z
        );

        const float s_Depth = s_Delta.Dot(s_Camera.Forward);
        if (!(s_Depth > 0.001f)) {
            return nlohmann::json{
                { "on_screen", false },
                { "in_front", false },
                { "x", nullptr },
                { "y", nullptr }
            };
        }

        const float s_TanHalfFov = std::tanf(s_Camera.FovY * 0.5f);
        const float s_CameraX = s_Delta.Dot(s_Camera.Right);
        const float s_CameraY = s_Delta.Dot(s_Camera.Up);
        const float s_NdcX = s_CameraX / (s_Depth * s_TanHalfFov * s_Camera.Aspect);
        const float s_NdcY = s_CameraY / (s_Depth * s_TanHalfFov);

        const float s_ViewportX = static_cast<float>(s_Camera.Viewport.x);
        const float s_ViewportY = static_cast<float>(s_Camera.Viewport.y);
        const float s_ViewportW = static_cast<float>(s_Camera.Viewport.w);
        const float s_ViewportH = static_cast<float>(s_Camera.Viewport.h);

        const float s_PixelX = s_ViewportX + (s_NdcX * 0.5f + 0.5f) * s_ViewportW;
        const float s_PixelY = s_ViewportY + (0.5f - s_NdcY * 0.5f) * s_ViewportH;

        const bool s_InViewport =
            s_NdcX >= -1.0f && s_NdcX <= 1.0f &&
            s_NdcY >= -1.0f && s_NdcY <= 1.0f;

        return nlohmann::json{
            { "on_screen", s_InViewport },
            { "in_front", true },
            { "x", s_PixelX },
            { "y", s_PixelY },
            { "ndc_x", s_NdcX },
            { "ndc_y", s_NdcY },
            { "depth", s_Depth }
        };
    }

    nlohmann::json ToolScreenToWorld(const nlohmann::json& p_Args) {
        const double s_X = GetNumber(p_Args, "x", true);
        const double s_Y = GetNumber(p_Args, "y", true);

        const CameraSnapshot s_Camera = GetCameraSnapshot();

        const float s_ViewportX = static_cast<float>(s_Camera.Viewport.x);
        const float s_ViewportY = static_cast<float>(s_Camera.Viewport.y);
        const float s_ViewportW = static_cast<float>(s_Camera.Viewport.w);
        const float s_ViewportH = static_cast<float>(s_Camera.Viewport.h);

        const float s_PixelX = static_cast<float>(s_X);
        const float s_PixelY = static_cast<float>(s_Y);

        const bool s_InViewport =
            s_PixelX >= s_ViewportX && s_PixelX <= s_ViewportX + s_ViewportW &&
            s_PixelY >= s_ViewportY && s_PixelY <= s_ViewportY + s_ViewportH;

        const float s_NdcX = ((s_PixelX - s_ViewportX) / s_ViewportW) * 2.0f - 1.0f;
        const float s_NdcY = 1.0f - ((s_PixelY - s_ViewportY) / s_ViewportH) * 2.0f;
        const float s_TanHalfFov = std::tanf(s_Camera.FovY * 0.5f);

        SVector3 s_Direction =
            s_Camera.Forward +
            s_Camera.Right * (s_NdcX * s_Camera.Aspect * s_TanHalfFov) +
            s_Camera.Up * (s_NdcY * s_TanHalfFov);
        s_Direction.Normalize();

        return nlohmann::json{
            { "ok", true },
            { "in_viewport", s_InViewport },
            { "origin", Vec3Json(s_Camera.Position) },
            { "direction", Vec3Json(s_Direction) }
        };
    }
}

namespace GameTools {
    nlohmann::json ListTools() {
        static const nlohmann::json s_Tools = nlohmann::json::parse(R"JSON([
            {
                "name": "get_state",
                "description": "Get a high-level snapshot of the game: whether the engine is initialized, which scene assembly is loaded, the loading stage, whether gameplay is active, whether a local player exists, actor count, time scale/pause state, and a menu object (paused/in_gameplay/stage_name + reflected ZGameUIManagerEntity properties when available - use it to tell whether a pause menu/popup is open). Pass include_saves=true to also list the local AutoSave*/QuickSave* slots newest-first with modification time and size (helps avoid loading an older autosave from a previous attempt).",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "include_saves": { "type": "boolean", "description": "Include the local save slot list (AutoSave*/QuickSave*, newest first with timestamps). Default false." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "get_player",
                "description": "Get the local player's (Agent 47's) state: world position in meters (Z is up), orientation (yaw/pitch/roll in degrees; yaw 0 faces world +X, positive pitch looks up), unit forward vector, raw 4x4 matrix, health, invincibility, velocity, movement/custom flags (64-bit masks as decimal strings), infinite ammo flag, outfit information, and 64-bit entity id (decimal string).",
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": false
                }
            },
            {
                "name": "teleport_player",
                "description": "Teleport the local player to an absolute world position (x, y, z in meters, Z is up). By default the current orientation is preserved. If any of yaw/pitch/roll is supplied, the orientation is replaced (omitted rotation components become 0): yaw rotates around the world Z axis (0 makes the player face world +X, 90 faces +Y), pitch is positive when looking up, roll tilts the top of the player toward its right. Only works while gameplay is active.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number", "description": "World X coordinate in meters." },
                        "y": { "type": "number", "description": "World Y coordinate in meters." },
                        "z": { "type": "number", "description": "World Z coordinate in meters (up)." },
                        "yaw": { "type": "number", "description": "Optional facing yaw in degrees around world Z. 0 faces +X." },
                        "pitch": { "type": "number", "description": "Optional pitch in degrees (positive looks up)." },
                        "roll": { "type": "number", "description": "Optional roll in degrees around the forward axis." }
                    },
                    "required": [ "x", "y", "z" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "get_camera",
                "description": "Get the active gameplay camera's world position, forward/right/up vectors, matrix, vertical field of view, aspect ratio, near/far planes and viewport size.",
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": false
                }
            },
            {
                "name": "get_actors",
                "description": "List active NPC actors in the current scene, sorted by distance to the player when a player exists. Returns runtime entity id, runtime actor id, name, status (alive/unconscious/dead), position/rotation, distance to the player, hit points, alive/enabled/target/named/crowd flags, is_enforcer / sees_through_disguise (true when the actor can see through your CURRENT disguise), is_potential_enforcer, is_dynamic_enforcer, and outfit. Placeholder editor actors (John Doe / Jane Doe, 'Fix me!' outfits) are excluded by default. Use 'limit', 'max_distance' (meters) and 'include_dead' to filter.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "include_dead": { "type": "boolean", "description": "Include dead/unconscious actors. Defaults to true." },
                        "include_placeholders": { "type": "boolean", "description": "Include placeholder editor actors (John Doe / Jane Doe). Default false." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 500, "description": "Maximum number of actors to return. Defaults to 100." },
                        "max_distance": { "type": "number", "minimum": 0, "description": "Only include actors within this distance (meters) of the player." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "get_actor",
                "description": "Get detailed information about one active actor, looked up by runtime entity 'id' or by 'name' (case-insensitive; exact match preferred, then substring match). Provide exactly one of id or name.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "id": { "type": [ "integer", "string" ], "description": "Runtime entity id as returned by get_actors (decimal string, e.g. \"13940014960612778000\")." },
                        "name": { "type": "string", "description": "Actor name (or a unique substring of it)." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "teleport_actor",
                "description": "Teleport one active NPC actor (looked up by 'id' or 'name') to an absolute world position. Orientation is preserved unless yaw/pitch/roll are provided. Only works while gameplay is active.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "id": { "type": [ "integer", "string" ], "description": "Runtime entity id of the actor (decimal string from get_actors/get_actor)." },
                        "name": { "type": "string", "description": "Actor name or unique substring." },
                        "x": { "type": "number", "description": "World X coordinate in meters." },
                        "y": { "type": "number", "description": "World Y coordinate in meters." },
                        "z": { "type": "number", "description": "World Z coordinate in meters (up)." },
                        "yaw": { "type": "number", "description": "Optional facing yaw in degrees around world Z." },
                        "pitch": { "type": "number", "description": "Optional pitch in degrees." },
                        "roll": { "type": "number", "description": "Optional roll in degrees." }
                    },
                    "required": [ "x", "y", "z" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "get_time_scale",
                "description": "Get the current game time multiplier, debug time multiplier, paused flag, elapsed game/real time and frame count.",
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": false
                }
            },
            {
                "name": "set_time_scale",
                "description": "Set the game time multiplier. 1.0 is normal speed, 0.5 is slow motion, values above 1 speed the game up (useful to wait for NPCs). Allowed range: 0.001 to 20.0. Use set_paused to freeze/unfreeze the game. The original value is restored when the mod is unloaded if it was not changed by something else.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "scale": { "type": "number", "minimum": 0.001, "maximum": 20, "description": "Game time multiplier." }
                    },
                    "required": [ "scale" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "set_paused",
                "description": "Pause or unpause the game by setting the game time manager's paused flag. Tool calls still execute while paused. The game is unpaused when the mod is unloaded if it was paused by this tool.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "paused": { "type": "boolean", "description": "True to pause, false to unpause." }
                    },
                    "required": [ "paused" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "set_player_invincible",
                "description": "Enable or disable the local player's invincibility flag. Only works while a local player exists.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "enabled": { "type": "boolean", "description": "True to make the player invincible, false for normal damage." }
                    },
                    "required": [ "enabled" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "world_to_screen",
                "description": "Project a 3D world position (x, y, z in meters) to screen pixel coordinates (top-left origin) using the live gameplay camera. Returns in_front=false when the point is behind the camera; on_screen is true only when the point is in front and inside the viewport. Also returns ndc_x/ndc_y (-1..1) and depth.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number", "description": "World X coordinate." },
                        "y": { "type": "number", "description": "World Y coordinate." },
                        "z": { "type": "number", "description": "World Z coordinate." }
                    },
                    "required": [ "x", "y", "z" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "screen_to_world",
                "description": "Cast a ray from a screen pixel coordinate (x, y; top-left origin, full window pixels) into the world using the live gameplay camera. Returns ok, in_viewport, the camera position as ray origin, and the normalized world-space ray direction.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "x": { "type": "number", "description": "Screen X in pixels from the left." },
                        "y": { "type": "number", "description": "Screen Y in pixels from the top." }
                    },
                    "required": [ "x", "y" ],
                    "additionalProperties": false
                }
            }
        ])JSON");

        // Append the extended tool modules on first use.
        static const nlohmann::json s_AllTools = [&]() {
            nlohmann::json s_Combined = nlohmann::json::array();
            for (const auto& s_Tool : s_Tools) {
                s_Combined.push_back(s_Tool);
            }
            const nlohmann::json s_Extra = ExtraTools::ListTools();
            if (s_Extra.is_array()) {
                for (const auto& s_Tool : s_Extra) {
                    s_Combined.push_back(s_Tool);
                }
            }
            return s_Combined;
        }();
        return s_AllTools;
    }

    McpToolResult Call(const std::string& p_Name, const nlohmann::json& p_Arguments) {
        try {
            nlohmann::json s_Result;

            if (p_Name == "get_state") {
                s_Result = ToolGetState(p_Arguments);
            }
            else if (p_Name == "get_player") {
                s_Result = ToolGetPlayer(p_Arguments);
            }
            else if (p_Name == "teleport_player") {
                s_Result = ToolTeleportPlayer(p_Arguments);
            }
            else if (p_Name == "get_camera") {
                s_Result = ToolGetCamera(p_Arguments);
            }
            else if (p_Name == "get_actors") {
                s_Result = ToolGetActors(p_Arguments);
            }
            else if (p_Name == "get_actor") {
                s_Result = ToolGetActor(p_Arguments);
            }
            else if (p_Name == "teleport_actor") {
                s_Result = ToolTeleportActor(p_Arguments);
            }
            else if (p_Name == "get_time_scale") {
                s_Result = ToolGetTimeScale(p_Arguments);
            }
            else if (p_Name == "set_time_scale") {
                s_Result = ToolSetTimeScale(p_Arguments);
            }
            else if (p_Name == "set_paused") {
                s_Result = ToolSetPaused(p_Arguments);
            }
            else if (p_Name == "set_player_invincible") {
                s_Result = ToolSetPlayerInvincible(p_Arguments);
            }
            else if (p_Name == "world_to_screen") {
                s_Result = ToolWorldToScreen(p_Arguments);
            }
            else if (p_Name == "screen_to_world") {
                s_Result = ToolScreenToWorld(p_Arguments);
            }
            else {
                McpToolResult s_ExtraResult;
                if (ExtraTools::TryCall(p_Name, p_Arguments, s_ExtraResult)) {
                    return s_ExtraResult;
                }
                return McpToolResult{
                    true,
                    nlohmann::json{
                        { "error", { { "code", "unknown_tool" }, { "message", "Unknown tool: " + p_Name } } }
                    }
                };
            }

            return McpToolResult{ false, std::move(s_Result) };
        }
        catch (const ToolError& s_Error) {
            return McpToolResult{
                true,
                nlohmann::json{
                    { "error", { { "code", "tool_error" }, { "message", s_Error.what() } } }
                }
            };
        }
        catch (const std::exception& s_Exception) {
            McpLog::Error(McpLog::Concat("Exception in tool '", p_Name, "': ", s_Exception.what()));
            return McpToolResult{
                true,
                nlohmann::json{
                    { "error", { { "code", "exception" }, { "message", s_Exception.what() } } }
                }
            };
        }
        catch (...) {
            McpLog::Error(McpLog::Concat("Unknown exception in tool '", p_Name, "'."));
            return McpToolResult{
                true,
                nlohmann::json{
                    { "error", { { "code", "exception" }, { "message", "Unknown error while executing tool." } } }
                }
            };
        }
    }

    void RestoreOnUnload() {
        if (Globals::GameTimeManager) {
            ZGameTimeManager* s_Manager = Globals::GameTimeManager;
            if (g_TimeScaleTouched && s_Manager->m_fGameTimeMultiplier == g_LastTimeScaleSet) {
                s_Manager->m_fGameTimeMultiplier = g_OriginalTimeScale;
            }
            if (g_PauseTouched && g_LastPausedSet && s_Manager->m_bPaused) {
                s_Manager->m_bPaused = g_OriginalPaused;
            }
        }

        g_TimeScaleTouched = false;
        g_PauseTouched = false;
    }
}
