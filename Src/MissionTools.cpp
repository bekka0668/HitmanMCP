#include "MissionTools.h"

#include "ToolArgs.h"

#include <IModSDK.h>
#include <Globals.h>
#include <Functions.h>

#include <Glacier/ZContract.h>
#include <Glacier/ZEntity.h>
#include <Glacier/ZMath.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZObject.h>
#include <Glacier/ZPrimitives.h>
#include <Glacier/ZScene.h>
#include <Glacier/ZSpatialEntity.h>
#include <Glacier/ZStash.h>
#include <Glacier/ZString.h>
#include <Glacier/ZUIMap.h>
#include <Glacier/ZUIMapTracker.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {
    std::string ToStd(const ZString& p_String) {
        return std::string(p_String.c_str(), p_String.size());
    }

    std::string ToLower(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    std::string GuidToString(const ZGuid& p_Guid) {
        if (p_Guid.IsEmpty()) {
            return {};
        }
        return ToStd(p_Guid.ToString());
    }

    nlohmann::json Vec3Json(const SVector3& p_Value) {
        return { { "x", p_Value.x }, { "y", p_Value.y }, { "z", p_Value.z } };
    }

    uint64_t GetEntityId(const ZEntityRef& p_Entity) {
        if (!p_Entity || !p_Entity->GetType()) {
            return 0;
        }
        return p_Entity->GetType()->m_nEntityID;
    }

    std::string GetCurrentSceneResource() {
        if (!Globals::Hitman5Module || !Globals::Hitman5Module->m_pEntitySceneContext) {
            return {};
        }
        return ToStd(Globals::Hitman5Module->m_pEntitySceneContext->m_SceneInitParameters.m_SceneResource);
    }

    nlohmann::json DynamicToJson(const ZDynamicObject& p_Object, const int p_Depth, int& p_Budget) {
        if (p_Budget <= 0) {
            return "<budget-exceeded>";
        }
        --p_Budget;
        if (p_Depth > 10) {
            return "<max-depth>";
        }
        if (const auto* s_Pairs = p_Object.As<TArray<SDynamicObjectKeyValuePair>>()) {
            nlohmann::json s_Result = nlohmann::json::object();
            for (const auto& s_Pair : *s_Pairs) {
                s_Result[ToStd(s_Pair.sKey)] = DynamicToJson(s_Pair.value, p_Depth + 1, p_Budget);
            }
            return s_Result;
        }
        if (const auto* s_Array = p_Object.As<TArray<ZDynamicObject>>()) {
            nlohmann::json s_Result = nlohmann::json::array();
            for (const auto& s_Item : *s_Array) {
                s_Result.push_back(DynamicToJson(s_Item, p_Depth + 1, p_Budget));
            }
            return s_Result;
        }
        if (const auto* s_String = p_Object.As<ZString>()) {
            return ToStd(*s_String);
        }
        if (const auto* s_Bool = p_Object.As<bool>()) {
            return *s_Bool;
        }
        if (const auto* s_Int32 = p_Object.As<int32_t>()) {
            return *s_Int32;
        }
        if (const auto* s_UInt32 = p_Object.As<uint32_t>()) {
            return *s_UInt32;
        }
        if (const auto* s_Int64 = p_Object.As<int64_t>()) {
            return *s_Int64;
        }
        if (const auto* s_UInt64 = p_Object.As<uint64_t>()) {
            return *s_UInt64;
        }
        if (const auto* s_Float = p_Object.As<float>()) {
            return *s_Float;
        }
        if (const auto* s_Double = p_Object.As<double>()) {
            return *s_Double;
        }
        return "<unprinted-value>";
    }

    const TArray<SDynamicObjectKeyValuePair>* GetPairArray(const ZDynamicObject& p_Object) {
        return p_Object.As<TArray<SDynamicObjectKeyValuePair>>();
    }

    // -------------------------------------------------------------------------
    // Tool implementations
    // -------------------------------------------------------------------------

    nlohmann::json ToolGetContractInfo(const nlohmann::json& p_Args) {
        if (!Globals::ContractsManager) {
            throw ToolArgs::Error("The contracts manager is not available yet.");
        }
        const bool s_IncludeData = ToolArgs::Bool(p_Args, "include_contract_data", false, true);
        const int s_MaxDepth = static_cast<int>(ToolArgs::ClampedInt(p_Args, "max_depth", 6, 1, 12));
        const auto& s_Context = Globals::ContractsManager->m_contractContext;

        nlohmann::json s_Result = {
            { "ok", true },
            { "scene_resource", GetCurrentSceneResource() },
            { "scene", ToStd(s_Context.m_sScene) },
            { "location_id", ToStd(s_Context.m_sLocationId) },
            { "contract_id", ToStd(s_Context.m_sContractId) },
            { "enabled_entrance_id", GuidToString(s_Context.m_EnabledEntranceId) },
            { "startup_disguise_id", GuidToString(s_Context.m_StartupDisguiseId) },
            { "outfit_token", ToStd(s_Context.m_OutfitToken) },
            { "objectives_count", static_cast<int>(s_Context.m_aObjectives.size()) },
            { "game_changers_count", static_cast<int>(s_Context.m_aGameChangers.size()) },
            { "modules_count", static_cast<int>(s_Context.m_aModules.size()) },
            { "contract_data_present", !s_Context.m_contractData.IsEmpty() }
        };

        // Agency pickup selection (smuggled items) stored alongside the contract context.
        const auto& s_Pickup = Globals::ContractsManager->m_sAgencyPickup;
        s_Result["agency_pickup"] = {
            { "stashpoint_id", GuidToString(s_Pickup.m_AgencyPickupId) },
            { "item_count", static_cast<int>(s_Pickup.m_aItemIds.size()) }
        };

        // Extracts a few useful display keys out of the contract data.
        if (const auto* s_Entries = GetPairArray(s_Context.m_contractData)) {
            for (const auto& s_Entry : *s_Entries) {
                if (s_Entry.sKey != "Metadata") {
                    continue;
                }
                if (const auto* s_Metadata = GetPairArray(s_Entry.value)) {
                    for (const auto& s_Meta : *s_Metadata) {
                        if (const auto* s_Value = s_Meta.value.As<ZString>()) {
                            s_Result["metadata_" + ToLower(ToStd(s_Meta.sKey))] = ToStd(*s_Value);
                        }
                    }
                }
                break;
            }
        }

        if (s_IncludeData) {
            if (Functions::ZDynamicObject_ToString) {
                ZString s_Text;
                Functions::ZDynamicObject_ToString->Call(const_cast<ZDynamicObject*>(&s_Context.m_contractData), s_Text);
                const std::string s_JsonText = ToStd(s_Text);
                s_Result["contract_data_json_present"] = !s_JsonText.empty();
                if (!s_JsonText.empty()) {
                    s_Result["contract_data_json"] = s_JsonText;
                }
            }
            int s_Budget = 8000;
            s_Result["contract_data"] = DynamicToJson(s_Context.m_contractData, (std::min)(s_MaxDepth, 8), s_Budget);
        }

        return s_Result;
    }

    nlohmann::json ToolListEntrances(const nlohmann::json& p_Args) {
        if (!Globals::UIMapManager) {
            throw ToolArgs::Error("The UI map manager is not available yet.");
        }
        const bool s_AllScenes = ToolArgs::Bool(p_Args, "all_scenes", false, false);
        const int s_Limit = static_cast<int>(ToolArgs::ClampedInt(p_Args, "limit", 100, 1, 1000));
        const std::string s_Scene = ToLower(GetCurrentSceneResource());

        nlohmann::json s_Maps = nlohmann::json::array();
        nlohmann::json s_Entrances = nlohmann::json::array();
        int s_TotalEntrances = 0;
        std::string s_MatchedScene;

        for (const auto& s_ConfigRef : Globals::UIMapManager->m_aMapConfigs) {
            ZUIMapConfig* s_Config = s_ConfigRef.m_pInterfaceRef;
            if (!s_Config) {
                continue;
            }
            const auto* s_Pairs = GetPairArray(s_Config->m_metaData.m_data);
            if (!s_Pairs) {
                continue;
            }
            std::string s_MapScene;
            const TArray<ZDynamicObject>* s_EntranceArray = nullptr;
            for (const auto& s_Pair : *s_Pairs) {
                if (s_Pair.sKey == "scene") {
                    if (const auto* s_Value = s_Pair.value.As<ZString>()) {
                        s_MapScene = ToLower(ToStd(*s_Value));
                    }
                }
                else if (s_Pair.sKey == "entrances") {
                    s_EntranceArray = s_Pair.value.As<TArray<ZDynamicObject>>();
                }
            }
            if (s_MapScene.empty() || !s_EntranceArray) {
                continue;
            }
            s_Maps.push_back({ { "scene", s_MapScene }, { "entrances", static_cast<int>(s_EntranceArray->size()) } });
            if (!s_AllScenes && s_MapScene != s_Scene) {
                continue;
            }
            s_MatchedScene = s_MapScene;
            for (const auto& s_Entrance : *s_EntranceArray) {
                ++s_TotalEntrances;
                if (static_cast<int>(s_Entrances.size()) >= s_Limit) {
                    continue;
                }
                int s_Budget = 64;
                s_Entrances.push_back(DynamicToJson(s_Entrance, 0, s_Budget));
            }
        }

        return {
            { "ok", true },
            { "current_scene", s_Scene },
            { "matched_scene", s_MatchedScene },
            { "maps_with_metadata", s_Maps },
            { "total_matching_entrances", s_TotalEntrances },
            { "count", static_cast<int>(s_Entrances.size()) },
            { "entrances", std::move(s_Entrances) }
        };
    }

    nlohmann::json ToolListStashpoints(const nlohmann::json& p_Args) {
        if (!Globals::UIMapTrackerManager) {
            throw ToolArgs::Error("The UI map tracker manager is not available yet.");
        }
        const bool s_Debug = ToolArgs::Bool(p_Args, "debug", false, false);
        nlohmann::json s_Stashpoints = nlohmann::json::array();
        nlohmann::json s_IconCounts = nlohmann::json::object();
        int s_TotalTrackers = 0;
        int s_WithInterface = 0;
        for (const auto& s_TrackerRef : Globals::UIMapTrackerManager->m_aUIMapTrackers) {
            ++s_TotalTrackers;
            // All map trackers are ZUIMapTrackerAspect subclasses; extended tracker aspects
            // (ZGenericUIMapTrackerAspect / ZStashPointTrackerAspect) layer extra fields on top.
            // This is the same cast pattern used by the SDK's Randomizer mod.
            ZUIMapTrackerAspect* s_Base = s_TrackerRef.m_pInterfaceRef;
            if (!s_Base) {
                continue;
            }
            ++s_WithInterface;
            ZGenericUIMapTrackerAspect* s_Generic = static_cast<ZGenericUIMapTrackerAspect*>(s_Base);
            const std::string s_IconId = ToStd(s_Generic->m_sIconId);
            if (s_Debug) {
                s_IconCounts[s_IconId] = s_IconCounts.value(s_IconId, 0) + 1;
            }
            if (s_IconId != "stashpoint") {
                continue;
            }
            ZStashPointTrackerAspect* s_Tracker = static_cast<ZStashPointTrackerAspect*>(s_Generic);
            ZStashPointEntity* s_Stash = s_Tracker->m_pStashPoint.m_pInterfaceRef;
            if (!s_Stash) {
                continue;
            }
            ZEntityRef s_StashRef;
            s_Stash->GetID(s_StashRef);
            const SMatrix s_Matrix = s_Stash->GetObjectToWorldMatrix();
            nlohmann::json s_Json = {
                { "id", std::to_string(GetEntityId(s_StashRef)) },
                { "stashpoint_id", GuidToString(s_Stash->m_sId) },
                { "position", Vec3Json(SVector3(s_Matrix.Trans.x, s_Matrix.Trans.y, s_Matrix.Trans.z)) },
                { "allow_item_pickup", static_cast<bool>(s_Stash->m_bAllowItemPickup) },
                { "main_item_visible_on_spawn", static_cast<bool>(s_Stash->m_bMainItemVisibleOnSpawn) },
                { "hidden", static_cast<bool>(s_Stash->m_bHide) },
                { "unlocked_by_default", static_cast<bool>(s_Stash->m_bUnlockedByDefault) },
                { "is_preparing", static_cast<bool>(s_Stash->m_bIsPreparing) },
                { "has_main_item", static_cast<bool>(s_Stash->m_rMainItem) },
                { "owned_items_count", static_cast<int>(s_Stash->m_aOwnedItems.size()) },
                { "contained_entity_type", static_cast<int32_t>(s_Stash->m_eContainedEntityType) }
            };
            s_Stashpoints.push_back(std::move(s_Json));
        }
        nlohmann::json s_Result = {
            { "ok", true },
            { "total_trackers", s_TotalTrackers },
            { "trackers_with_interface", s_WithInterface },
            { "count", static_cast<int>(s_Stashpoints.size()) },
            { "stashpoints", std::move(s_Stashpoints) }
        };
        if (s_Debug) {
            s_Result["tracker_icon_counts"] = std::move(s_IconCounts);
        }
        return s_Result;
    }

    using ToolFn = nlohmann::json(*)(const nlohmann::json&);
    struct ToolEntry {
        const char* m_Name;
        ToolFn m_Fn;
    };
    const ToolEntry c_Tools[] = {
        { "get_contract_info", &ToolGetContractInfo },
        { "list_entrances", &ToolListEntrances },
        { "list_stashpoints", &ToolListStashpoints }
    };
}

namespace MissionTools {
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result) {
        for (const ToolEntry& s_Tool : c_Tools) {
            if (p_Name == s_Tool.m_Name) {
                p_Result = s_Tool.m_Fn(p_Arguments.is_object() ? p_Arguments : nlohmann::json::object());
                return true;
            }
        }
        return false;
    }

    nlohmann::json ListTools() {
        return nlohmann::json::parse(R"JSON([
            {
                "name": "get_contract_info",
                "description": "Read the active mission's contract context (ZContractsManager::m_contractContext): scene resource, location id, contract id, enabled entrance id, startup disguise id, outfit token, objective/game-changer/module counts, agency pickup (smuggled item) info, metadata keys, and the contract data as structured JSON (plus the engine's JSON string when available). Works while a mission is loaded; the fixed context fields may be partially filled in the frontend.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "include_contract_data": { "type": "boolean", "description": "Include parsed contract data. Default true." },
                        "max_depth": { "type": "integer", "minimum": 1, "maximum": 12, "description": "Nesting limit for the structured contract data. Default 6." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "list_entrances",
                "description": "List mission entrance/start-location definitions for the current scene from the UI map metadata (ZUIMapManager map configs). Each entrance includes its repository id and any metadata fields present. Use all_scenes=true to list entrances for every map whose metadata is loaded.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "all_scenes": { "type": "boolean", "description": "Ignore the current scene filter and return entrances for every loaded map config. Default false." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 1000, "description": "Default 100." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "list_stashpoints",
                "description": "List stashpoint/hiding-spot map trackers (ZStashPointTrackerAspect with icon 'stashpoint') including their stashpoint repository id, entity id, world position and content state. Useful for finding smuggled-item pickup points and bins/lockers. Set debug=true to also get a histogram of all map-tracker icon ids in the scene.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "debug": { "type": "boolean", "description": "Include tracker icon id counts. Default false." }
                    },
                    "additionalProperties": false
                }
            }
        ])JSON");
    }
}
