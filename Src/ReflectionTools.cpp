#include "ReflectionTools.h"

#include "InputTools.h"
#include "Log.h"
#include "ToolArgs.h"

#include <IModSDK.h>
#include <Globals.h>
#include <Functions.h>

#include <Glacier/EntityFactory.h>
#include <Glacier/ZEntity.h>
#include <Glacier/ZEntityManager.h>
#include <Glacier/ZMath.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZOutfit.h>
#include <Glacier/ZPrimitives.h>
#include <Glacier/ZRepository.h>
#include <Glacier/ZResourceID.h>
#include <Glacier/ZSpatialEntity.h>
#include <Glacier/ZString.h>
#include <Glacier/ZTypeRegistry.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {
    std::string ToLower(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    std::string ToStd(const ZString& p_String) {
        return std::string(p_String.c_str(), p_String.size());
    }

    uint64_t GetEntityId(const ZEntityRef& p_Entity) {
        if (!p_Entity || !p_Entity->GetType()) {
            return 0;
        }
        return p_Entity->GetType()->m_nEntityID;
    }

    std::string HexId(const uint64_t p_Id) {
        char s_Buffer[32]{};
        std::snprintf(s_Buffer, sizeof(s_Buffer), "%016llx", static_cast<unsigned long long>(p_Id));
        return s_Buffer;
    }

    std::string GetEntityTypeName(const ZEntityRef& p_Entity) {
        if (!p_Entity || !p_Entity->GetType()) {
            return {};
        }
        ZEntityType* s_Type = p_Entity->GetType();
        if (!s_Type->m_pInterfaceData || s_Type->m_pInterfaceData->size() == 0) {
            return "unknown";
        }
        // Interface list starts with the base ZEntity and ends with a sentinel "void".
        // Prefer the first concrete game-engine class (Z*, excluding the generic base
        // interfaces) so entities report something more useful than "ZEntity".
        static const char* const c_BaseInterfaces[] = {
            "ZEntity", "ZSpatialEntity", "ZGeomEntity", "ZEntityImpl", "void"
        };
        std::string s_Fallback;
        const auto& s_Interfaces = *s_Type->m_pInterfaceData;
        for (size_t s_Index = 0; s_Index < static_cast<size_t>(s_Interfaces.size()); ++s_Index) {
            const STypeID* s_Interface = s_Interfaces[s_Index].m_Type;
            if (!s_Interface || !s_Interface->GetTypeInfo() || !s_Interface->GetTypeInfo()->pszTypeName) {
                continue;
            }
            const char* s_Name = s_Interface->GetTypeInfo()->pszTypeName;
            if (s_Index == 0) {
                s_Fallback = s_Name;
            }
            if (s_Name[0] != 'Z' || s_Name[1] == '\0') {
                continue;
            }
            bool s_IsBase = false;
            for (const char* s_Base : c_BaseInterfaces) {
                if (std::strcmp(s_Name, s_Base) == 0) {
                    s_IsBase = true;
                    break;
                }
            }
            if (!s_IsBase) {
                return s_Name;
            }
        }
        return s_Fallback.empty() ? "unknown" : s_Fallback;
    }

    std::string GetEntityName(const ZEntityRef& p_Entity) {
        if (!p_Entity) {
            return {};
        }
        try {
            ZEntityBlueprintFactoryBase* s_Base = p_Entity.GetBlueprintFactory();
            ZEntityRef s_Owner = p_Entity.GetOwningEntity();
            if (s_Owner) {
                if (auto* s_OwnerFactory = s_Owner.GetBlueprintFactory()) {
                    s_Base = s_OwnerFactory;
                }
            }
            auto* s_Factory = static_cast<ZTemplateEntityBlueprintFactory*>(s_Base);
            if (s_Factory && s_Factory->IsTemplateEntityBlueprintFactory() && s_Factory->m_pTemplateEntityBlueprint) {
                const int s_Index = s_Factory->GetSubEntityIndex(GetEntityId(p_Entity));
                if (s_Index >= 0 && static_cast<size_t>(s_Index) < s_Factory->m_pTemplateEntityBlueprint->subEntities.size()) {
                    return ToStd(s_Factory->m_pTemplateEntityBlueprint->subEntities[s_Index].entityName);
                }
            }
        }
        catch (...) {
        }
        return {};
    }

    bool GetEntityPosition(const ZEntityRef& p_Entity, SVector3& p_Position) {
        if (!p_Entity) {
            return false;
        }
        ZSpatialEntity* s_Spatial = p_Entity.QueryInterface<ZSpatialEntity>();
        if (!s_Spatial) {
            return false;
        }
        const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
        p_Position = SVector3(s_Matrix.Trans.x, s_Matrix.Trans.y, s_Matrix.Trans.z);
        return true;
    }

    bool GetPlayerPosition(SVector3& p_Position) {
        auto s_Local = SDK()->GetLocalPlayer();
        if (!s_Local || !s_Local.m_entityRef) {
            return false;
        }
        return GetEntityPosition(s_Local.m_entityRef, p_Position);
    }

    nlohmann::json Vec3Json(const SVector3& p_Value) {
        return { { "x", p_Value.x }, { "y", p_Value.y }, { "z", p_Value.z } };
    }

    nlohmann::json PropertyValueToJsonImpl(const STypeID* p_Type, const void* p_Data) {
        if (!p_Type || !p_Data) {
            return nullptr;
        }
        const IType* s_TypeInfo = p_Type->GetTypeInfo();
        if (!s_TypeInfo || !s_TypeInfo->pszTypeName) {
            return nullptr;
        }
        const std::string s_TypeName = s_TypeInfo->pszTypeName;
        const uint16_t s_Size = s_TypeInfo->m_nTypeSize;

        if (s_TypeInfo->IsEntity()) {
            ZEntityRef s_Ref;
            std::memcpy(&s_Ref.m_pObj, p_Data, sizeof(void*));
            if (!s_Ref) {
                return nullptr;
            }
            const uint64_t s_Id = GetEntityId(s_Ref);
            return nlohmann::json{
                { "entity_id", std::to_string(s_Id) },
                { "hex_id", HexId(s_Id) },
                { "type", GetEntityTypeName(s_Ref) },
                { "name", GetEntityName(s_Ref) }
            };
        }
        if (s_TypeInfo->IsEnum()) {
            int32_t s_Value = 0;
            std::memcpy(&s_Value, p_Data, (std::min)(sizeof(s_Value), static_cast<size_t>(s_Size)));
            return s_Value;
        }
        if (s_TypeInfo->IsArray()) {
            const auto* s_Bytes = static_cast<const uint8_t*>(p_Data);
            uint64_t s_Flags = 0;
            const void* s_Begin = nullptr;
            const void* s_End = nullptr;
            std::memcpy(&s_Begin, s_Bytes, sizeof(void*));
            std::memcpy(&s_End, s_Bytes + 8, sizeof(void*));
            std::memcpy(&s_Flags, s_Bytes + 16, sizeof(uint64_t));
            const bool s_Inline = ((s_Flags >> 62) & 1) != 0;
            size_t s_Count = 0;
            if (s_Inline) {
                s_Count = static_cast<size_t>(s_Flags & 0xFF);
            }
            else if (s_Begin && s_End && reinterpret_cast<uintptr_t>(s_End) >= reinterpret_cast<uintptr_t>(s_Begin)) {
                const auto* s_ArrayType = reinterpret_cast<const IArrayType*>(s_TypeInfo);
                const STypeID* s_ElementType = s_ArrayType->containerType.elementType;
                const size_t s_ElementSize = s_ElementType && s_ElementType->GetTypeInfo()
                    ? (std::max)(size_t{ 1 }, static_cast<size_t>(s_ElementType->GetTypeInfo()->m_nTypeSize))
                    : 1;
                s_Count = (reinterpret_cast<uintptr_t>(s_End) - reinterpret_cast<uintptr_t>(s_Begin)) / s_ElementSize;
            }
            return nlohmann::json{ { "array_type", s_TypeName }, { "count", s_Count } };
        }
        if (s_TypeInfo->IsMap() || s_TypeInfo->IsFixedArray()) {
            return nlohmann::json{ { "container_type", s_TypeName }, { "size", s_Size } };
        }

        const auto* s_Bytes = static_cast<const uint8_t*>(p_Data);
        if (s_TypeName == "bool") {
            return *reinterpret_cast<const bool*>(s_Bytes);
        }
        if (s_TypeName == "int8" || s_TypeName == "int8_t" || s_TypeName == "char") {
            return static_cast<int32_t>(*reinterpret_cast<const int8_t*>(s_Bytes));
        }
        if (s_TypeName == "uint8" || s_TypeName == "uint8_t" || s_TypeName == "unsigned char") {
            return static_cast<uint32_t>(*reinterpret_cast<const uint8_t*>(s_Bytes));
        }
        if (s_TypeName == "int16" || s_TypeName == "int16_t" || s_TypeName == "short") {
            int16_t s_Value = 0;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return static_cast<int32_t>(s_Value);
        }
        if (s_TypeName == "uint16" || s_TypeName == "uint16_t" || s_TypeName == "unsigned short") {
            uint16_t s_Value = 0;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return static_cast<uint32_t>(s_Value);
        }
        if (s_TypeName == "int32" || s_TypeName == "int32_t" || s_TypeName == "int") {
            int32_t s_Value = 0;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return s_Value;
        }
        if (s_TypeName == "uint32" || s_TypeName == "uint32_t" || s_TypeName == "unsigned int") {
            uint32_t s_Value = 0;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return s_Value;
        }
        if (s_TypeName == "int64" || s_TypeName == "int64_t") {
            int64_t s_Value = 0;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return s_Value;
        }
        if (s_TypeName == "uint64" || s_TypeName == "uint64_t") {
            uint64_t s_Value = 0;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return s_Value;
        }
        if (s_TypeName == "float" || s_TypeName == "float32") {
            float s_Value = 0.0f;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return s_Value;
        }
        if (s_TypeName == "double" || s_TypeName == "float64") {
            double s_Value = 0.0;
            std::memcpy(&s_Value, s_Bytes, sizeof(s_Value));
            return s_Value;
        }
        if (s_TypeName == "ZString") {
            const auto* s_String = reinterpret_cast<const ZString*>(s_Bytes);
            if (s_String->size() > (1u << 20)) {
                return "<invalid ZString>";
            }
            return ToStd(*s_String);
        }
        if (s_TypeName == "ZGuid" || s_TypeName == "ZRepositoryID") {
            const auto* s_Guid = reinterpret_cast<const ZGuid*>(s_Bytes);
            if (s_Guid->IsEmpty()) {
                return "00000000-0000-0000-0000-000000000000";
            }
            return ReflectionTools::GuidToString(*s_Guid);
        }
        if (s_TypeName == "ZRuntimeResourceID") {
            uint32_t s_High = 0, s_Low = 0;
            std::memcpy(&s_High, s_Bytes, sizeof(s_High));
            std::memcpy(&s_Low, s_Bytes + 4, sizeof(s_Low));
            char s_Buffer[32]{};
            std::snprintf(s_Buffer, sizeof(s_Buffer), "%08X%08X", s_High, s_Low);
            return s_Buffer;
        }
        if (s_TypeName == "SVector2") {
            const auto* s_Vec = reinterpret_cast<const SVector2*>(s_Bytes);
            return nlohmann::json{ { "x", s_Vec->x }, { "y", s_Vec->y } };
        }
        if (s_TypeName == "SVector3") {
            const auto* s_Vec = reinterpret_cast<const SVector3*>(s_Bytes);
            return Vec3Json(*s_Vec);
        }
        if (s_TypeName == "float4" || s_TypeName == "SVector4") {
            const auto* s_Vec = reinterpret_cast<const float4*>(s_Bytes);
            return nlohmann::json{ { "x", s_Vec->x }, { "y", s_Vec->y }, { "z", s_Vec->z }, { "w", s_Vec->w } };
        }
        if (s_TypeName == "SMatrix") {
            const auto* s_Matrix = reinterpret_cast<const SMatrix*>(s_Bytes);
            return nlohmann::json::array({
                nlohmann::json::array({ s_Matrix->XAxis.x, s_Matrix->XAxis.y, s_Matrix->XAxis.z, s_Matrix->XAxis.w }),
                nlohmann::json::array({ s_Matrix->YAxis.x, s_Matrix->YAxis.y, s_Matrix->YAxis.z, s_Matrix->YAxis.w }),
                nlohmann::json::array({ s_Matrix->ZAxis.x, s_Matrix->ZAxis.y, s_Matrix->ZAxis.z, s_Matrix->ZAxis.w }),
                nlohmann::json::array({ s_Matrix->Trans.x, s_Matrix->Trans.y, s_Matrix->Trans.z, s_Matrix->Trans.w })
            });
        }
        if (s_TypeName == "SMatrix43") {
            const auto* s_Matrix = reinterpret_cast<const SMatrix43*>(s_Bytes);
            SMatrix s_Full;
            s_Full.XAxis = float4(s_Matrix->XAxis, 0.0f);
            s_Full.YAxis = float4(s_Matrix->YAxis, 0.0f);
            s_Full.ZAxis = float4(s_Matrix->ZAxis, 0.0f);
            s_Full.Trans = float4(s_Matrix->Trans, 1.0f);
            return nlohmann::json::array({
                nlohmann::json::array({ s_Full.XAxis.x, s_Full.XAxis.y, s_Full.XAxis.z, s_Full.XAxis.w }),
                nlohmann::json::array({ s_Full.YAxis.x, s_Full.YAxis.y, s_Full.YAxis.z, s_Full.YAxis.w }),
                nlohmann::json::array({ s_Full.ZAxis.x, s_Full.ZAxis.y, s_Full.ZAxis.z, s_Full.ZAxis.w }),
                nlohmann::json::array({ s_Full.Trans.x, s_Full.Trans.y, s_Full.Trans.z, s_Full.Trans.w })
            });
        }
        if (s_TypeInfo->IsPrimitive()) {
            // Unknown primitive width: expose the raw bytes so callers can still identify it.
            std::ostringstream s_Hex;
            for (size_t i = 0; i < (std::min)(static_cast<size_t>(s_Size), size_t{ 16 }); ++i) {
                char s_Byte[4]{};
                std::snprintf(s_Byte, sizeof(s_Byte), "%02x", s_Bytes[i]);
                s_Hex << s_Byte;
            }
            return nlohmann::json{ { "type", s_TypeName }, { "size", s_Size }, { "raw_hex", s_Hex.str() } };
        }
        return nlohmann::json{ { "type", s_TypeName }, { "size", s_Size } };
    }

    std::vector<nlohmann::json> GetEntityInterfaces(const ZEntityRef& p_Entity) {
        std::vector<nlohmann::json> s_Result;
        if (!p_Entity || !p_Entity->GetType() || !p_Entity->GetType()->m_pInterfaceData) {
            return s_Result;
        }
        for (const auto& s_Interface : *p_Entity->GetType()->m_pInterfaceData) {
            if (!s_Interface.m_Type || !s_Interface.m_Type->GetTypeInfo() || !s_Interface.m_Type->GetTypeInfo()->pszTypeName) {
                continue;
            }
            s_Result.push_back(s_Interface.m_Type->GetTypeInfo()->pszTypeName);
        }
        return s_Result;
    }

    ZEntityRef FindEntityById(const uint64_t p_Id) {
        if (!Globals::EntityManager) {
            throw ToolArgs::Error("Entity manager is not available yet.");
        }
        // The hash map key is not the entity's runtime id; match on the reflected id.
        for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
            const ZEntityRef& s_Ref = s_Pair.second;
            if (s_Ref && GetEntityId(s_Ref) == p_Id) {
                return s_Ref;
            }
        }
        return {};
    }

    struct NamedEntity {
        uint64_t m_Id = 0;
        std::string m_Name;
        std::string m_Type;
        ZEntityRef m_Ref;
        SVector3 m_Position{};
        bool m_HasPosition = false;
        float m_Distance = 0.0f;
        bool m_HasDistance = false;
    };

    ZEntityRef ResolveEntityArgument(const nlohmann::json& p_Args, std::string* p_Error = nullptr) {
        if (ToolArgs::Has(p_Args, "id")) {
            const uint64_t s_Id = ToolArgs::UInt64(p_Args, "id", true);
            ZEntityRef s_Entity = FindEntityById(s_Id);
            if (!s_Entity && p_Error) {
                *p_Error = "No entity found with id " + std::to_string(s_Id) + " (hex " + HexId(s_Id) + ").";
            }
            return s_Entity;
        }
        if (ToolArgs::Has(p_Args, "name")) {
            const std::string s_Wanted = ToLower(ToolArgs::String(p_Args, "name", true));
            if (!Globals::EntityManager) {
                throw ToolArgs::Error("Entity manager is not available yet.");
            }
            ZEntityRef s_Exact;
            std::vector<std::pair<uint64_t, std::string>> s_Partial;
            for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
                const ZEntityRef& s_Ref = s_Pair.second;
                if (!s_Ref) {
                    continue;
                }
                const std::string s_Name = GetEntityName(s_Ref);
                if (s_Name.empty()) {
                    continue;
                }
                const std::string s_LowerName = ToLower(s_Name);
                if (s_LowerName == s_Wanted) {
                    s_Exact = s_Ref;
                    break;
                }
                if (s_LowerName.find(s_Wanted) != std::string::npos && s_Partial.size() < 20) {
                    s_Partial.emplace_back(GetEntityId(s_Ref), s_Name);
                }
            }
            if (s_Exact) {
                return s_Exact;
            }
            if (s_Partial.size() == 1) {
                return FindEntityById(s_Partial[0].first);
            }
            if (p_Error) {
                if (s_Partial.empty()) {
                    *p_Error = "No entity name contains '" + ToLower(ToolArgs::String(p_Args, "name", true)) + "'. Use list_entities to search by type instead.";
                }
                else {
                    std::string s_Message = "Entity name '" + ToolArgs::String(p_Args, "name", true) + "' is ambiguous. Matches: ";
                    for (size_t i = 0; i < s_Partial.size(); ++i) {
                        if (i) s_Message += ", ";
                        s_Message += "'" + s_Partial[i].second + "' (" + std::to_string(s_Partial[i].first) + ")";
                    }
                    *p_Error = s_Message;
                }
            }
        }
        return {};
    }

    nlohmann::json EntitySummaryJson(const NamedEntity& p_Entry) {
        nlohmann::json s_Json = {
            { "id", std::to_string(p_Entry.m_Id) },
            { "hex_id", HexId(p_Entry.m_Id) },
            { "name", p_Entry.m_Name },
            { "type", p_Entry.m_Type }
        };
        if (p_Entry.m_HasPosition) {
            s_Json["position"] = Vec3Json(p_Entry.m_Position);
        }
        if (p_Entry.m_HasDistance) {
            s_Json["distance"] = p_Entry.m_Distance;
        }
        return s_Json;
    }

    nlohmann::json ToolListEntities(const nlohmann::json& p_Args) {
        if (!Globals::EntityManager) {
            throw ToolArgs::Error("Entity manager is not available yet.");
        }
        const std::string s_TypeFilter = ToLower(ToolArgs::String(p_Args, "type_contains", false));
        const std::string s_NameFilter = ToLower(ToolArgs::String(p_Args, "name_contains", false));
        const std::string s_InterfaceFilter = ToLower(ToolArgs::String(p_Args, "interface_contains", false));
        const int64_t s_Limit = ToolArgs::ClampedInt(p_Args, "limit", 100, 1, 2000);
        const int64_t s_Offset = ToolArgs::ClampedInt(p_Args, "offset", 0, 0, 1000000);

        SVector3 s_PlayerPos{};
        const bool s_HasPlayer = GetPlayerPosition(s_PlayerPos);

        std::vector<NamedEntity> s_Matches;
        for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
            const ZEntityRef& s_Ref = s_Pair.second;
            if (!s_Ref || !s_Ref->GetType()) {
                continue;
            }
            const std::string s_TypeName = GetEntityTypeName(s_Ref);
            if (!s_TypeFilter.empty() && ToLower(s_TypeName).find(s_TypeFilter) == std::string::npos) {
                continue;
            }
            if (!s_InterfaceFilter.empty()) {
                bool s_Found = false;
                for (const auto& s_Interface : GetEntityInterfaces(s_Ref)) {
                    if (s_Interface.is_string() && ToLower(s_Interface.get<std::string>()).find(s_InterfaceFilter) != std::string::npos) {
                        s_Found = true;
                        break;
                    }
                }
                if (!s_Found) continue;
            }
            std::string s_Name;
            if (!s_NameFilter.empty() || true) {
                s_Name = GetEntityName(s_Ref);
            }
            if (!s_NameFilter.empty() && ToLower(s_Name).find(s_NameFilter) == std::string::npos) {
                continue;
            }
            NamedEntity s_Entry;
            s_Entry.m_Id = GetEntityId(s_Ref);
            s_Entry.m_Name = std::move(s_Name);
            s_Entry.m_Type = s_TypeName;
            s_Entry.m_Ref = s_Ref;
            s_Entry.m_HasPosition = GetEntityPosition(s_Ref, s_Entry.m_Position);
            if (s_Entry.m_HasPosition && s_HasPlayer) {
                s_Entry.m_Distance = (s_Entry.m_Position - s_PlayerPos).Length();
                s_Entry.m_HasDistance = true;
            }
            s_Matches.push_back(std::move(s_Entry));
        }

        if (s_HasPlayer) {
            std::sort(s_Matches.begin(), s_Matches.end(), [](const NamedEntity& a, const NamedEntity& b) {
                const float da = a.m_HasDistance ? a.m_Distance : 1e30f;
                const float db = b.m_HasDistance ? b.m_Distance : 1e30f;
                if (da != db) return da < db;
                return a.m_Id < b.m_Id;
            });
        }
        else {
            std::sort(s_Matches.begin(), s_Matches.end(), [](const NamedEntity& a, const NamedEntity& b) { return a.m_Id < b.m_Id; });
        }

        nlohmann::json s_Entities = nlohmann::json::array();
        for (size_t i = static_cast<size_t>(s_Offset); i < s_Matches.size() && static_cast<int64_t>(s_Entities.size()) < s_Limit; ++i) {
            s_Entities.push_back(EntitySummaryJson(s_Matches[i]));
        }
        return {
            { "ok", true },
            { "total_matching", s_Matches.size() },
            { "total_entities", Globals::EntityManager->m_Entities.size() },
            { "offset", s_Offset },
            { "count", s_Entities.size() },
            { "sorted_by", s_HasPlayer ? "distance_to_player" : "id" },
            { "entities", std::move(s_Entities) }
        };
    }

    nlohmann::json ToolGetEntity(const nlohmann::json& p_Args) {
        std::string s_Error;
        const ZEntityRef s_Entity = ResolveEntityArgument(p_Args, &s_Error);
        if (!s_Entity) {
            throw ToolArgs::Error(s_Error.empty() ? "Provide an entity 'id' or 'name'." : s_Error);
        }
        const int64_t s_MaxProps = ToolArgs::ClampedInt(p_Args, "max_properties", 256, 1, 2000);
        const uint64_t s_Id = GetEntityId(s_Entity);
        nlohmann::json s_Json = {
            { "id", std::to_string(s_Id) },
            { "hex_id", HexId(s_Id) },
            { "name", GetEntityName(s_Entity) },
            { "type", GetEntityTypeName(s_Entity) },
            { "interfaces", GetEntityInterfaces(s_Entity) }
        };

        SVector3 s_Position{};
        if (GetEntityPosition(s_Entity, s_Position)) {
            s_Json["position"] = Vec3Json(s_Position);
            SVector3 s_PlayerPos{};
            if (GetPlayerPosition(s_PlayerPos)) {
                s_Json["distance_to_player"] = (s_Position - s_PlayerPos).Length();
            }
        }

        nlohmann::json s_Properties = nlohmann::json::object();
        ZEntityType* s_Type = s_Entity->GetType();
        if (s_Type && s_Type->m_pPropertyData) {
            size_t s_Count = 0;
            for (const SPropertyData& s_Prop : *s_Type->m_pPropertyData) {
                if (static_cast<int64_t>(s_Count) >= s_MaxProps) {
                    break;
                }
                std::string s_Name;
                nlohmann::json s_Value;
                if (!ReflectionTools::ReadEntityProperty(s_Entity, s_Prop, s_Name, s_Value)) {
                    continue;
                }
                if (s_Properties.contains(s_Name)) {
                    s_Name += "#" + std::to_string(s_Prop.m_nPropertyID);
                }
                const SNamedPropertyInfo* s_Info = s_Prop.GetPropertyInfo();
                const std::string s_TypeName = (s_Info && s_Info->m_propertyInfo.m_Type && s_Info->m_propertyInfo.m_Type->GetTypeInfo() &&
                    s_Info->m_propertyInfo.m_Type->GetTypeInfo()->pszTypeName) ? s_Info->m_propertyInfo.m_Type->GetTypeInfo()->pszTypeName : "unknown";
                s_Properties[s_Name] = {
                    { "id", s_Prop.m_nPropertyID },
                    { "type", s_TypeName },
                    { "value", std::move(s_Value) }
                };
                ++s_Count;
            }
        }
        s_Json["properties"] = std::move(s_Properties);
        return s_Json;
    }

    nlohmann::json ToolSetEntityProperty(const nlohmann::json& p_Args) {
        std::string s_Error;
        ZEntityRef s_Entity = ResolveEntityArgument(p_Args, &s_Error);
        if (!s_Entity) {
            throw ToolArgs::Error(s_Error.empty() ? "Provide an entity 'id' or 'name'." : s_Error);
        }
        if (!ToolArgs::Has(p_Args, "property")) {
            throw ToolArgs::Error("Missing required 'property' (name or numeric property id).");
        }
        if (!ToolArgs::Has(p_Args, "value")) {
            throw ToolArgs::Error("Missing required 'value'.");
        }

        ZEntityType* s_EntityType = s_Entity->GetType();
        if (!s_EntityType || !s_EntityType->m_pPropertyData) {
            throw ToolArgs::Error("The entity has no reflected properties.");
        }

        SPropertyData* s_Found = nullptr;
        std::string s_RequestedName;
        if (p_Args["property"].is_number_integer()) {
            const uint32_t s_PropId = p_Args["property"].get<uint32_t>();
            s_Found = s_EntityType->FindProperty(s_PropId);
            s_RequestedName = "#" + std::to_string(s_PropId);
        }
        else if (p_Args["property"].is_string()) {
            s_RequestedName = p_Args["property"].get<std::string>();
            const std::string s_LowerWanted = ToLower(s_RequestedName);
            for (SPropertyData& s_Prop : *s_EntityType->m_pPropertyData) {
                const SNamedPropertyInfo* s_Info = s_Prop.GetPropertyInfo();
                if (s_Info && s_Info->m_pszPropertyName && ToLower(s_Info->m_pszPropertyName) == s_LowerWanted) {
                    s_Found = &s_Prop;
                    break;
                }
            }
            if (!s_Found) {
                try {
                    size_t s_Used = 0;
                    const uint32_t s_PropId = static_cast<uint32_t>(std::stoul(s_RequestedName, &s_Used, 0));
                    if (s_Used == s_RequestedName.size()) {
                        s_Found = s_EntityType->FindProperty(s_PropId);
                    }
                }
                catch (...) {
                }
            }
        }
        else {
            throw ToolArgs::Error("Argument 'property' must be a string or integer.");
        }
        if (!s_Found) {
            throw ToolArgs::Error("Property '" + s_RequestedName + "' was not found on this entity.");
        }

        const SNamedPropertyInfo* s_Info = s_Found->GetPropertyInfo();
        if (!s_Info || !s_Info->m_propertyInfo.m_Type || !s_Info->m_propertyInfo.m_Type->GetTypeInfo()) {
            throw ToolArgs::Error("Property has no usable type information.");
        }
        const IType* s_TypeInfo = s_Info->m_propertyInfo.m_Type->GetTypeInfo();
        const std::string s_TypeName = s_TypeInfo->pszTypeName ? s_TypeInfo->pszTypeName : "";
        const uint32_t s_PropId = s_Found->m_nPropertyID;
        const nlohmann::json& s_Value = p_Args["value"];
        bool s_Set = false;
        std::string s_Mode = "SetProperty";

        if (s_TypeName == "bool") {
            if (!s_Value.is_boolean()) throw ToolArgs::Error("Value for bool property must be true or false.");
            s_Set = s_Entity.SetProperty<bool>(s_PropId, s_Value.get<bool>());
        }
        else if (s_TypeName == "int8" || s_TypeName == "int8_t" || s_TypeName == "char") {
            s_Set = s_Entity.SetProperty<int8_t>(s_PropId, static_cast<int8_t>(ToolArgs::Int(p_Args, "value", true)));
        }
        else if (s_TypeName == "uint8" || s_TypeName == "uint8_t" || s_TypeName == "unsigned char") {
            s_Set = s_Entity.SetProperty<uint8_t>(s_PropId, static_cast<uint8_t>(ToolArgs::Int(p_Args, "value", true)));
        }
        else if (s_TypeName == "int16" || s_TypeName == "int16_t" || s_TypeName == "short") {
            s_Set = s_Entity.SetProperty<int16_t>(s_PropId, static_cast<int16_t>(ToolArgs::Int(p_Args, "value", true)));
        }
        else if (s_TypeName == "uint16" || s_TypeName == "uint16_t" || s_TypeName == "unsigned short") {
            s_Set = s_Entity.SetProperty<uint16_t>(s_PropId, static_cast<uint16_t>(ToolArgs::Int(p_Args, "value", true)));
        }
        else if (s_TypeName == "int32" || s_TypeName == "int32_t" || s_TypeName == "int") {
            s_Set = s_Entity.SetProperty<int32_t>(s_PropId, static_cast<int32_t>(ToolArgs::Int(p_Args, "value", true)));
        }
        else if (s_TypeName == "uint32" || s_TypeName == "uint32_t" || s_TypeName == "unsigned int") {
            s_Set = s_Entity.SetProperty<uint32_t>(s_PropId, static_cast<uint32_t>(ToolArgs::Int(p_Args, "value", true)));
        }
        else if (s_TypeName == "int64" || s_TypeName == "int64_t") {
            s_Set = s_Entity.SetProperty<int64_t>(s_PropId, ToolArgs::Int(p_Args, "value", true));
        }
        else if (s_TypeName == "uint64" || s_TypeName == "uint64_t") {
            s_Set = s_Entity.SetProperty<uint64_t>(s_PropId, ToolArgs::UInt64(p_Args, "value", true));
        }
        else if (s_TypeName == "float" || s_TypeName == "float32") {
            s_Set = s_Entity.SetProperty<float>(s_PropId, static_cast<float>(ToolArgs::Number(p_Args, "value", true)));
        }
        else if (s_TypeName == "double" || s_TypeName == "float64") {
            s_Set = s_Entity.SetProperty<double>(s_PropId, ToolArgs::Number(p_Args, "value", true));
        }
        else if (s_TypeName == "ZString") {
            if (!s_Value.is_string()) throw ToolArgs::Error("Value for ZString property must be a string.");
            const ZString s_String(s_Value.get<std::string>());
            s_Set = s_Entity.SetProperty<ZString>(s_PropId, s_String);
        }
        else if (s_TypeName == "ZRepositoryID" || s_TypeName == "ZGuid") {
            if (!s_Value.is_string()) throw ToolArgs::Error("Value for " + s_TypeName + " property must be a GUID string.");
            const ZRepositoryID s_Guid(ZString(s_Value.get<std::string>()));
            if (s_TypeName == "ZRepositoryID") {
                s_Set = s_Entity.SetProperty<ZRepositoryID>(s_PropId, s_Guid);
            }
            else {
                const ZGuid s_BaseGuid = s_Guid;
                s_Set = s_Entity.SetProperty<ZGuid>(s_PropId, s_BaseGuid);
            }
        }
        else if (s_TypeName == "SVector2") {
            SVector2 s_Vec(
                static_cast<float>(ToolArgs::Number(s_Value, "x", false, 0.0)),
                static_cast<float>(ToolArgs::Number(s_Value, "y", false, 0.0))
            );
            s_Set = s_Entity.SetProperty<SVector2>(s_PropId, s_Vec);
        }
        else if (s_TypeName == "SVector3") {
            SVector3 s_Vec(
                static_cast<float>(ToolArgs::Number(s_Value, "x", false, 0.0)),
                static_cast<float>(ToolArgs::Number(s_Value, "y", false, 0.0)),
                static_cast<float>(ToolArgs::Number(s_Value, "z", false, 0.0))
            );
            s_Set = s_Entity.SetProperty<SVector3>(s_PropId, s_Vec);
        }
        else if (s_TypeName == "float4" || s_TypeName == "SVector4") {
            float4 s_Vec(
                static_cast<float>(ToolArgs::Number(s_Value, "x", false, 0.0)),
                static_cast<float>(ToolArgs::Number(s_Value, "y", false, 0.0)),
                static_cast<float>(ToolArgs::Number(s_Value, "z", false, 0.0)),
                static_cast<float>(ToolArgs::Number(s_Value, "w", false, 1.0))
            );
            if (s_TypeName == "float4") {
                s_Set = s_Entity.SetProperty<float4>(s_PropId, s_Vec);
            }
            else {
                const SVector4 s_SVec(s_Vec.x, s_Vec.y, s_Vec.z, s_Vec.w);
                s_Set = s_Entity.SetProperty<SVector4>(s_PropId, s_SVec);
            }
        }
        else if (s_TypeInfo->IsEnum() && !(s_Info->m_propertyInfo.m_Flags & E_HAS_GETTER_SETTER)) {
            const int32_t s_Int = static_cast<int32_t>(ToolArgs::Int(p_Args, "value", true));
            void* s_Address = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(s_Entity.m_pObj) + s_Found->m_nPropertyOffset);
            std::memcpy(s_Address, &s_Int, (std::min)(sizeof(s_Int), static_cast<size_t>(s_TypeInfo->m_nTypeSize)));
            s_Set = true;
            s_Mode = "direct enum write";
        }
        else {
            throw ToolArgs::Error("set_entity_property does not support type '" + s_TypeName + "' (property is readable via get_entity).");
        }

        if (!s_Set) {
            throw ToolArgs::Error("The game rejected the new value for property '" + s_RequestedName + "'.");
        }

        std::string s_ReadName;
        nlohmann::json s_NewValue;
        ReflectionTools::ReadEntityProperty(s_Entity, *s_Found, s_ReadName, s_NewValue);
        return {
            { "ok", true },
            { "id", std::to_string(GetEntityId(s_Entity)) },
            { "property", s_ReadName },
            { "property_id", s_PropId },
            { "type", s_TypeName },
            { "mode", s_Mode },
            { "value", s_NewValue }
        };
    }

    nlohmann::json ToolListTypes(const nlohmann::json& p_Args) {
        if (!Globals::TypeRegistry || !*Globals::TypeRegistry) {
            throw ToolArgs::Error("Type registry is not available yet.");
        }
        const std::string s_Query = ToLower(ToolArgs::String(p_Args, "query", false));
        const int64_t s_Limit = ToolArgs::ClampedInt(p_Args, "limit", 200, 1, 5000);
        std::vector<std::string> s_Names;
        for (const auto& s_Pair : (*Globals::TypeRegistry)->m_types) {
            std::string s_Name(s_Pair.first.c_str(), s_Pair.first.size());
            if (s_Query.empty() || ToLower(s_Name).find(s_Query) != std::string::npos) {
                s_Names.push_back(std::move(s_Name));
            }
        }
        std::sort(s_Names.begin(), s_Names.end());
        nlohmann::json s_Result = nlohmann::json::array();
        for (size_t i = 0; i < s_Names.size() && static_cast<int64_t>(i) < s_Limit; ++i) {
            s_Result.push_back(s_Names[i]);
        }
        return {
            { "ok", true },
            { "total_matching", s_Names.size() },
            { "total_types", (*Globals::TypeRegistry)->m_types.size() },
            { "count", s_Result.size() },
            { "types", std::move(s_Result) }
        };
    }
}

namespace ReflectionTools {
    std::string GuidToString(const ZGuid& p_Guid) {
        if (p_Guid.IsEmpty()) {
            return "00000000-0000-0000-0000-000000000000";
        }
        return ToStd(p_Guid.ToString());
    }

    nlohmann::json PropertyValueToJson(const STypeID* p_Type, const void* p_Data) {
        try {
            return PropertyValueToJsonImpl(p_Type, p_Data);
        }
        catch (...) {
            return "<unreadable>";
        }
    }

    bool TryReadBoolProperty(const ZEntityRef& p_Entity, const char* p_PropertyName, bool& p_Out) {
        if (!p_Entity || !p_PropertyName) {
            return false;
        }
        ZEntityType* s_Type = p_Entity->GetType();
        if (!s_Type || !s_Type->m_pPropertyData) {
            return false;
        }
        for (const SPropertyData& s_Prop : *s_Type->m_pPropertyData) {
            const SNamedPropertyInfo* s_Info = s_Prop.GetPropertyInfo();
            if (!s_Info || !s_Info->m_pszPropertyName || std::strcmp(s_Info->m_pszPropertyName, p_PropertyName) != 0) {
                continue;
            }
            std::string s_Name;
            nlohmann::json s_Value;
            if (!ReadEntityProperty(p_Entity, s_Prop, s_Name, s_Value) || !s_Value.is_boolean()) {
                return false;
            }
            p_Out = s_Value.get<bool>();
            return true;
        }
        return false;
    }

    nlohmann::json DescribeEntityRef(const ZEntityRef& p_Entity, const int p_MaxProps) {
        if (!p_Entity) {
            return nullptr;
        }
        nlohmann::json s_Json = {
            { "id", std::to_string(GetEntityId(p_Entity)) },
            { "type", GetEntityTypeName(p_Entity) },
            { "interfaces", GetEntityInterfaces(p_Entity) }
        };
        SVector3 s_Position{};
        if (GetEntityPosition(p_Entity, s_Position)) {
            s_Json["position"] = Vec3Json(s_Position);
        }
        nlohmann::json s_Properties = nlohmann::json::object();
        if (ZEntityType* s_Type = p_Entity->GetType()) {
            if (s_Type->m_pPropertyData) {
                int s_Count = 0;
                for (const SPropertyData& s_Prop : *s_Type->m_pPropertyData) {
                    if (s_Count >= p_MaxProps) {
                        break;
                    }
                    std::string s_Name;
                    nlohmann::json s_Value;
                    if (!ReadEntityProperty(p_Entity, s_Prop, s_Name, s_Value)) {
                        continue;
                    }
                    if (s_Properties.contains(s_Name)) {
                        s_Name += "#" + std::to_string(s_Prop.m_nPropertyID);
                    }
                    const SNamedPropertyInfo* s_Info = s_Prop.GetPropertyInfo();
                    const std::string s_TypeName = (s_Info && s_Info->m_propertyInfo.m_Type && s_Info->m_propertyInfo.m_Type->GetTypeInfo() &&
                        s_Info->m_propertyInfo.m_Type->GetTypeInfo()->pszTypeName) ? s_Info->m_propertyInfo.m_Type->GetTypeInfo()->pszTypeName : "unknown";
                    s_Properties[s_Name] = {
                        { "type", s_TypeName },
                        { "value", std::move(s_Value) }
                    };
                    ++s_Count;
                }
            }
        }
        s_Json["properties"] = std::move(s_Properties);
        return s_Json;
    }

    bool ReadEntityProperty(const ZEntityRef& p_Entity, const SPropertyData& p_Property, std::string& p_Name, nlohmann::json& p_Value) {
        if (!p_Entity || !Globals::MemoryManager || !*Globals::MemoryManager) {
            return false;
        }
        const SNamedPropertyInfo* s_Info = p_Property.GetPropertyInfo();
        if (!s_Info) {
            return false;
        }
        if (s_Info->m_pszPropertyName && s_Info->m_pszPropertyName[0] != '\0') {
            p_Name = s_Info->m_pszPropertyName;
        }
        else {
            p_Name = "property_" + std::to_string(p_Property.m_nPropertyID);
        }

        STypeID* s_TypeId = s_Info->m_propertyInfo.m_Type;
        if (!s_TypeId || !s_TypeId->GetTypeInfo()) {
            p_Value = nullptr;
            return true;
        }
        const IType* s_TypeInfo = s_TypeId->GetTypeInfo();
        const uint16_t s_Size = s_TypeInfo->m_nTypeSize;
        const uint16_t s_Alignment = s_TypeInfo->m_nTypeAlignment;
        if (s_Size == 0 || s_Size > 0x10000) {
            p_Value = nullptr;
            return true;
        }

        void* s_Data = (*Globals::MemoryManager)->m_pNormalAllocator->AllocateAligned(s_Size, (std::max)(uint16_t{ 1 }, s_Alignment));
        if (!s_Data) {
            return false;
        }
        std::memset(s_Data, 0, s_Size);

        try {
            const uintptr_t s_Address = reinterpret_cast<uintptr_t>(p_Entity.m_pObj) + p_Property.m_nPropertyOffset;
            if (s_Info->m_propertyInfo.m_Flags & E_HAS_GETTER_SETTER) {
                if (!s_Info->m_propertyInfo.m_PropertyGetter) {
                    (*Globals::MemoryManager)->m_pNormalAllocator->Free(s_Data);
                    return false;
                }
                s_Info->m_propertyInfo.m_PropertyGetter(reinterpret_cast<void*>(s_Address), s_Data, s_Info->m_propertyInfo.m_nExtraData);
            }
            else {
                if (!s_TypeInfo->m_pTypeFunctions || !s_TypeInfo->m_pTypeFunctions->placementCopyConstruct) {
                    (*Globals::MemoryManager)->m_pNormalAllocator->Free(s_Data);
                    return false;
                }
                s_TypeInfo->m_pTypeFunctions->placementCopyConstruct(s_Data, reinterpret_cast<void*>(s_Address));
            }

            p_Value = PropertyValueToJsonImpl(s_TypeId, s_Data);
            if (s_TypeInfo->m_pTypeFunctions && s_TypeInfo->m_pTypeFunctions->destruct) {
                s_TypeInfo->m_pTypeFunctions->destruct(s_Data);
            }
            (*Globals::MemoryManager)->m_pNormalAllocator->Free(s_Data);
            return true;
        }
        catch (...) {
            (*Globals::MemoryManager)->m_pNormalAllocator->Free(s_Data);
            return false;
        }
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result) {
        if (p_Name == "list_entities") {
            p_Result = ToolListEntities(p_Arguments);
            return true;
        }
        if (p_Name == "get_entity") {
            p_Result = ToolGetEntity(p_Arguments);
            return true;
        }
        if (p_Name == "set_entity_property") {
            p_Result = ToolSetEntityProperty(p_Arguments);
            return true;
        }
        if (p_Name == "list_types") {
            p_Result = ToolListTypes(p_Arguments);
            return true;
        }
        if (p_Name == "signal_entity_pin") {
            std::string s_Error;
            const ZEntityRef s_Entity = ResolveEntityArgument(p_Arguments, &s_Error);
            if (!s_Entity) {
                throw ToolArgs::Error(s_Error.empty() ? "Provide an entity 'id' or 'name'." : s_Error);
            }
            const std::string s_Pin = ToolArgs::String(p_Arguments, "pin", true);
            const bool s_Output = ToolArgs::Bool(p_Arguments, "output", false, false);
            const ZString s_PinName(s_Pin);
            ZObjectRef s_Data;
            if (s_Output) {
                s_Entity.SignalOutputPin(s_PinName, s_Data);
            }
            else {
                s_Entity.SignalInputPin(s_PinName, s_Data);
            }
            p_Result = {
                { "ok", true },
                { "id", std::to_string(GetEntityId(s_Entity)) },
                { "pin", s_Pin },
                { "kind", s_Output ? "output" : "input" }
            };
            return true;
        }
        return false;
    }

    nlohmann::json ListTools() {
        return nlohmann::json::parse(R"JSON([
            {
                "name": "list_entities",
                "description": "List reflected entities in the current scene/world (from the engine's entity manager), sorted by distance to the player when a player exists (otherwise by id). Filter by type substring ('type_contains'), entity name substring ('name_contains'), or interface substring ('interface_contains'). Returns decimal/hex ids, names, types, positions and distances. Useful for finding doors, objectives, items, spawn points, triggers, and scene logic; follow with get_entity for reflected properties.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "type_contains": { "type": "string", "description": "Case-insensitive substring of the entity type name, e.g. 'Door', 'Objective', 'Item'." },
                        "name_contains": { "type": "string", "description": "Case-insensitive substring of the template entity name." },
                        "interface_contains": { "type": "string", "description": "Case-insensitive substring of any implemented interface name." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 2000, "description": "Default 100." },
                        "offset": { "type": "integer", "minimum": 0, "description": "Pagination offset. Default 0." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "get_entity",
                "description": "Get one entity's reflected type, interfaces, position, distance to player, and properties (name, hash id, type, value). Look it up by decimal/hex entity 'id' or exact/unique 'name'. Values are converted for booleans, numbers, strings, GUIDs, resource ids, vectors, matrices, enum values, and entity references; arrays report their element type and count.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "id": { "type": [ "integer", "string" ], "description": "Entity id (decimal or 0x hex)." },
                        "name": { "type": "string", "description": "Entity template name (case-insensitive exact, or unique substring)." },
                        "max_properties": { "type": "integer", "minimum": 1, "maximum": 2000, "description": "Maximum properties to include. Default 256." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "set_entity_property",
                "description": "Set a reflected entity property (by property name or numeric id) and return the new value. Supports bool, integer and float types, ZString, ZGuid/ZRepositoryID, SVector2, SVector3, float4/SVector4, and direct writes to enum properties that have no getter/setter. Calls the game's property setter/change handlers when available. Useful for toggling doors, triggers, markers, and other scene logic.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "id": { "type": [ "integer", "string" ], "description": "Entity id." },
                        "name": { "type": "string", "description": "Entity template name (alternative to id)." },
                        "property": { "type": [ "string", "integer" ], "description": "Property name (case-insensitive), numeric property id, or string id." },
                        "value": { "description": "New value (type depends on the property)." }
                    },
                    "required": [ "property", "value" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "signal_entity_pin",
                "description": "Send an empty (void) signal to an entity's named input pin (or output pin with output=true). Many interaction/trigger entities respond to pins like 'Activate', 'OnEnter', 'SetValue', etc. Property names and pin names are game-defined.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "id": { "type": [ "integer", "string" ] },
                        "name": { "type": "string" },
                        "pin": { "type": "string", "description": "Pin name." },
                        "output": { "type": "boolean", "description": "Signal an output pin instead of an input pin. Default false." }
                    },
                    "required": [ "pin" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "list_types",
                "description": "Search the game's runtime reflection type registry (class, enum, container and property type names). Useful for discovering available entity/interface types. Filter with 'query'.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "query": { "type": "string", "description": "Case-insensitive substring, e.g. 'Objective', 'Challenge', 'Door', 'Contract'." },
                        "limit": { "type": "integer", "minimum": 1, "maximum": 5000, "description": "Default 200." }
                    },
                    "additionalProperties": false
                }
            }
        ])JSON");
    }
}
