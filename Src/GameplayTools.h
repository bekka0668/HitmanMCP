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
}
