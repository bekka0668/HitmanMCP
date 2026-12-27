#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace GameplayTools {
    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result);
    void Tick(uint64_t p_NowMs);
    void Shutdown();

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
}
