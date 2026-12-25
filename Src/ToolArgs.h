#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace ToolArgs {
    class Error : public std::runtime_error {
    public:
        explicit Error(const std::string& p_Message, const char* p_Code = "tool_error") :
            std::runtime_error(p_Message),
            m_Code(p_Code) {
        }

        const char* m_Code;
    };

    inline nlohmann::json ErrorResult(const std::string& p_Message, const char* p_Code = "tool_error") {
        return nlohmann::json{
            { "error", { { "code", p_Code }, { "message", p_Message } } }
        };
    }

    inline bool Has(const nlohmann::json& p_Args, const char* p_Key) {
        return p_Args.is_object() && p_Args.contains(p_Key) && !p_Args[p_Key].is_null();
    }

    inline double Number(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required, const double p_Default = 0.0) {
        if (!Has(p_Args, p_Key)) {
            if (p_Required) {
                throw Error(std::string("Missing required number argument: '") + p_Key + "'.");
            }
            return p_Default;
        }
        if (!p_Args[p_Key].is_number()) {
            throw Error(std::string("Argument '") + p_Key + "' must be a number.");
        }
        const double s_Value = p_Args[p_Key].get<double>();
        if (!std::isfinite(s_Value)) {
            throw Error(std::string("Argument '") + p_Key + "' must be a finite number.");
        }
        return s_Value;
    }

    inline int64_t Int(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required, const int64_t p_Default = 0) {
        if (!Has(p_Args, p_Key)) {
            if (p_Required) {
                throw Error(std::string("Missing required integer argument: '") + p_Key + "'.");
            }
            return p_Default;
        }
        if (p_Args[p_Key].is_number_integer()) {
            return p_Args[p_Key].get<int64_t>();
        }
        if (p_Args[p_Key].is_number_float()) {
            const double s_Value = p_Args[p_Key].get<double>();
            if (std::isfinite(s_Value) && s_Value == std::floor(s_Value)) {
                return static_cast<int64_t>(s_Value);
            }
        }
        throw Error(std::string("Argument '") + p_Key + "' must be an integer.");
    }

    inline int64_t ClampedInt(const nlohmann::json& p_Args, const char* p_Key, const int64_t p_Default, const int64_t p_Min, const int64_t p_Max) {
        return (std::max)(p_Min, (std::min)(p_Max, Int(p_Args, p_Key, false, p_Default)));
    }

    inline bool Bool(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required, const bool p_Default = false) {
        if (!Has(p_Args, p_Key)) {
            if (p_Required) {
                throw Error(std::string("Missing required boolean argument: '") + p_Key + "'.");
            }
            return p_Default;
        }
        if (!p_Args[p_Key].is_boolean()) {
            throw Error(std::string("Argument '") + p_Key + "' must be a boolean.");
        }
        return p_Args[p_Key].get<bool>();
    }

    inline std::string String(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required, const std::string& p_Default = {}) {
        if (!Has(p_Args, p_Key)) {
            if (p_Required) {
                throw Error(std::string("Missing required string argument: '") + p_Key + "'.");
            }
            return p_Default;
        }
        if (!p_Args[p_Key].is_string()) {
            throw Error(std::string("Argument '") + p_Key + "' must be a string.");
        }
        return p_Args[p_Key].get<std::string>();
    }

    // Parses a 64-bit unsigned value that may arrive as a JSON integer or a decimal/hex string.
    inline uint64_t UInt64(const nlohmann::json& p_Args, const char* p_Key, const bool p_Required) {
        if (!Has(p_Args, p_Key)) {
            if (p_Required) {
                throw Error(std::string("Missing required id argument: '") + p_Key + "'.");
            }
            return 0;
        }
        const auto& s_Value = p_Args[p_Key];
        try {
            if (s_Value.is_number_unsigned()) {
                return s_Value.get<uint64_t>();
            }
            if (s_Value.is_number_integer()) {
                const int64_t s_Signed = s_Value.get<int64_t>();
                if (s_Signed >= 0) {
                    return static_cast<uint64_t>(s_Signed);
                }
            }
            if (s_Value.is_string()) {
                const std::string s_Text = s_Value.get<std::string>();
                if (s_Text.empty()) {
                    throw Error(std::string("Argument '") + p_Key + "' is an empty id.");
                }
                int s_Base = 10;
                std::string s_Digits = s_Text;
                if (s_Text.size() > 2 && s_Text[0] == '0' && (s_Text[1] == 'x' || s_Text[1] == 'X')) {
                    s_Base = 16;
                    s_Digits = s_Text.substr(2);
                }
                size_t s_Used = 0;
                const uint64_t s_Parsed = std::stoull(s_Digits, &s_Used, s_Base);
                if (s_Used != s_Digits.size()) {
                    throw Error(std::string("Argument '") + p_Key + "' is not a valid 64-bit id.");
                }
                return s_Parsed;
            }
        }
        catch (const Error&) {
            throw;
        }
        catch (...) {
        }
        throw Error(std::string("Argument '") + p_Key + "' must be a 64-bit integer or decimal/hex string.");
    }
}
