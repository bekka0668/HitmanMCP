#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace MissionTools {
    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result);
}
