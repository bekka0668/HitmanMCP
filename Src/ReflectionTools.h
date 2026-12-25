#pragma once

#include <string>

#include <nlohmann/json.hpp>

class ZGuid;
class ZEntityRef;
struct STypeID;
struct SPropertyData;

namespace ReflectionTools {
    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result);

    // Helpers shared with the mission / gameplay modules.
    std::string GuidToString(const ZGuid& p_Guid);
    nlohmann::json PropertyValueToJson(const STypeID* p_Type, const void* p_Data);
    bool ReadEntityProperty(const ZEntityRef& p_Entity, const SPropertyData& p_Property, std::string& p_Name, nlohmann::json& p_Value);
}
