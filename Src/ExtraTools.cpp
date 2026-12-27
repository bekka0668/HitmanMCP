#include "ExtraTools.h"

#include "AgentGuide.h"
#include "Automation.h"
#include "GameplayTools.h"
#include "InputTools.h"
#include "MissionTools.h"
#include "NativeState.h"
#include "ReflectionTools.h"
#include "ScreenTools.h"
#include "ToolArgs.h"

#include <Windows.h>

namespace ExtraTools {
    nlohmann::json ListTools() {
        nlohmann::json s_Tools = nlohmann::json::array();
        for (const auto& s_List : { AgentGuide::ListTools(), InputTools::ListTools(), ScreenTools::ListTools(), Automation::ListTools(), ReflectionTools::ListTools(), GameplayTools::ListTools(), MissionTools::ListTools() }) {
            if (s_List.is_array()) {
                for (const auto& s_Tool : s_List) {
                    s_Tools.push_back(s_Tool);
                }
            }
        }
        return s_Tools;
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result) {
        try {
            if (InputTools::TryCall(p_Name, p_Arguments, p_Result.Payload)) {
                p_Result.IsError = false;
                return true;
            }
            if (ScreenTools::TryCall(p_Name, p_Arguments, p_Result)) {
                return true;
            }
            if (Automation::TryCall(p_Name, p_Arguments, p_Result)) {
                return true;
            }
            if (ReflectionTools::TryCall(p_Name, p_Arguments, p_Result.Payload)) {
                p_Result.IsError = false;
                return true;
            }
            if (GameplayTools::TryCall(p_Name, p_Arguments, p_Result.Payload)) {
                p_Result.IsError = false;
                return true;
            }
            if (AgentGuide::TryCall(p_Name, p_Arguments, p_Result.Payload)) {
                p_Result.IsError = false;
                return true;
            }
            if (MissionTools::TryCall(p_Name, p_Arguments, p_Result.Payload)) {
                p_Result.IsError = false;
                return true;
            }
        }
        catch (const ToolArgs::Error& s_Error) {
            p_Result.IsError = true;
            p_Result.Payload = ToolArgs::ErrorResult(s_Error.what(), s_Error.m_Code);
            return true;
        }
        catch (const std::exception& s_Exception) {
            p_Result.IsError = true;
            p_Result.Payload = ToolArgs::ErrorResult(s_Exception.what(), "exception");
            return true;
        }
        catch (...) {
            p_Result.IsError = true;
            p_Result.Payload = ToolArgs::ErrorResult("Unknown error while executing tool.", "exception");
            return true;
        }
        return false;
    }

    void Tick(const uint64_t p_NowMs) {
        InputTools::Tick(p_NowMs);
        Automation::Tick(p_NowMs);
        GameplayTools::Tick(p_NowMs);
    }

    void RestoreOnUnload() {
        NativeState::Shutdown();
        Automation::Shutdown();
        GameplayTools::Shutdown();
        InputTools::ReleaseAll();
    }
}
