#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace GameplayTools {
    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result);
    void Tick(uint64_t p_NowMs);
    void Shutdown();

    // Current mission attempt identity (increments on mission start / save load / restart).
    struct MissionAttemptInfo {
        uint64_t m_AttemptId = 0;
        std::string m_ResetReason;
    };
    MissionAttemptInfo GetMissionAttemptInfo();

    // ini [general] auto_holster_illegal (opt-in, default false): automatically tap H to
    // holster an illegal item that is in hand while idle/walking (never while aiming/shooting).
    void SetAutoHolsterIllegal(bool p_Enable);
    bool IsAutoHolsterIllegal();

    // Hands state helpers (used by the automation module to auto-draw a firearm before
    // shooting). IsHoldingFirearm() is true while a ZHM5ItemWeapon/IFirearm is in hand.
    bool IsHoldingFirearm();
    bool HasItemInHand();

    // Detailed read-only snapshots for the automation module (shoot/equip_item) and docs.
    struct HeldItemInfo {
        bool m_HasItem = false;
        bool m_IsFirearm = false;
        bool m_Illegal = false;
        bool m_Holdable = false;
        uint64_t m_EntityId = 0;
        std::string m_Title;
        std::string m_ItemId;
    };

    struct HeldFirearmInfo {
        bool m_Valid = false;
        int m_BulletsInMagazine = 0;
        int m_MagazineCapacity = 0;
        int m_AmmoInPocket = 0;
        int m_AmmoType = -1;
        bool m_InfiniteAmmo = false;
    };

    HeldItemInfo GetHeldItemInfo();
    HeldFirearmInfo GetHeldFirearmInfo();
    nlohmann::json GetHeldItemJson();
    nlohmann::json GetHeldFirearmAmmoJson();

    // Current outfit kit id (used as the key for learned per-outfit trespass nav nodes)
    // and the player's live trespassing flag.
    std::string GetPlayerOutfitKey();
    bool IsPlayerTrespassingNow();
    nlohmann::json GetPlayerOutfitJson();

    // World item lookup for pick_up_item: by entity id (decimal string) or by title/item-id
    // substring among unowned world items (nearest to the player first).
    struct ItemTargetInfo {
        bool m_Found = false;
        bool m_Owned = false;
        bool m_HasPosition = false;
        bool m_Firearm = false;
        bool m_Illegal = false;
        uint64_t m_EntityId = 0;
        std::string m_Title;
        std::string m_ItemId;
        float m_X = 0.0f;
        float m_Y = 0.0f;
        float m_Z = 0.0f;
        std::string m_Error;
    };
    ItemTargetInfo FindItemTarget(const std::string& p_ItemId, const std::string& p_Query, bool p_IncludeOwned = false);

    // Nearest world ZHM5Item (held, dropped or lying around) whose item GUID equals p_ItemId,
    // nearest to the player first. Used by throw_item to report where the thrown item landed.
    // Returns null when no matching item exists.
    nlohmann::json FindNearestItemWithItemIdJson(const std::string& p_ItemId);

    // Interaction data from the scene's ZHM5ActionManager.
    struct DoorActionInfo {
        float m_X = 0.0f;
        float m_Y = 0.0f;
        float m_Z = 0.0f;
        bool m_HasUnlockPrompt = false;
    };
    std::vector<DoorActionInfo> GetDoorActions();

    struct DumpSpotInfo {
        float m_X = 0.0f;
        float m_Y = 0.0f;
        float m_Z = 0.0f;
    };
    std::vector<DumpSpotInfo> GetDumpBodySpots();

    // Nearby interaction candidates ("prompt reader"): visible action-manager subaction
    // prompts (doors/use/containers/dump/closet), unowned items (pick up) and bodies
    // (take disguise/drag body) around the player, with a suggested key for each.
    nlohmann::json GetInteractionPromptJson(double p_MaxDistance = 3.0, int p_Limit = 8, bool p_IncludeItems = true);
}
