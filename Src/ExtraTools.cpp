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

#include <atomic>
#include <cctype>
#include <string>

namespace ExtraTools {
    namespace {
        std::atomic<int> g_Playstyle{ 0 }; // 0 = standard, 1 = legit, 2 = cheats

        const char* PlaystyleName(const int p_Mode) {
            switch (p_Mode) {
                case 1: return "legit";
                case 2: return "cheats";
                default: return "standard";
            }
        }
    }

    std::string GetPlaystyle() {
        return PlaystyleName(g_Playstyle.load(std::memory_order_relaxed));
    }

    nlohmann::json ListTools() {
        nlohmann::json s_Tools = nlohmann::json::array();
        for (const auto& s_List : { AgentGuide::ListTools(), InputTools::ListTools(), ScreenTools::ListTools(), Automation::ListTools(), ReflectionTools::ListTools(), GameplayTools::ListTools(), MissionTools::ListTools() }) {
            if (s_List.is_array()) {
                for (const auto& s_Tool : s_List) {
                    s_Tools.push_back(s_Tool);
                }
            }
        }
        s_Tools.push_back({
            { "name", "set_playstyle" },
            { "description", "Set the session-wide playstyle profile. 'legit' blocks cheat tools for the rest of the session (teleport_player, teleport_actor, kill_actor, revive_actor, set_disguise, set_player_invincible, subdue_actor with teleport=true, and walk teleport_if_stuck) so a no-cheat run is enforced by the server; 'standard' (default) allows cheats but subdue_actor does not teleport unless asked; 'cheats' allows everything and documents that cheats are expected. Check get_state.playstyle." },
            { "inputSchema", {
                { "type", "object" },
                { "properties", {
                    { "mode", { "type", "string", "enum", { "legit", "standard", "cheats" }, "description", "Playstyle profile to enforce." } }
                } },
                { "required", { "mode" } },
                { "additionalProperties", false }
            } }
        });
        return s_Tools;
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result) {
        try {
            if (p_Name == "set_playstyle") {
                std::string s_Mode = ToolArgs::String(p_Arguments, "mode", true);
                for (char& s_Char : s_Mode) {
                    s_Char = static_cast<char>(std::tolower(static_cast<unsigned char>(s_Char)));
                }
                int s_Next = -1;
                if (s_Mode == "legit") s_Next = 1;
                else if (s_Mode == "standard") s_Next = 0;
                else if (s_Mode == "cheats") s_Next = 2;
                else {
                    throw ToolArgs::Error("Argument 'mode' must be 'legit', 'standard' or 'cheats'.", "invalid_argument");
                }
                const int s_Prev = g_Playstyle.exchange(s_Next, std::memory_order_relaxed);
                p_Result.IsError = false;
                p_Result.Payload = {
                    { "ok", true },
                    { "previous", PlaystyleName(s_Prev) },
                    { "playstyle", PlaystyleName(s_Next) },
                    { "legit_blocked_tools", s_Next == 1 ? nlohmann::json::array({ "teleport_player", "teleport_actor", "kill_actor", "revive_actor", "set_disguise", "set_player_invincible", "subdue_actor{teleport:true}", "walk_to_xyz{teleport_if_stuck:true}" }) : nlohmann::json::array() }
                };
                return true;
            }
            if (g_Playstyle.load(std::memory_order_relaxed) == 1) {
                const char* s_CheatTools[] = { "teleport_player", "teleport_actor", "kill_actor", "revive_actor", "set_disguise", "set_player_invincible" };
                for (const char* s_Blocked : s_CheatTools) {
                    if (p_Name == s_Blocked) {
                        throw ToolArgs::Error(std::string("Tool '") + s_Blocked + "' is disabled in legit playstyle (set_playstyle mode='standard' or 'cheats' to allow it).", "blocked_by_playstyle");
                    }
                }
                if (p_Name == "subdue_actor" && ToolArgs::Bool(p_Arguments, "teleport", false, false)) {
                    throw ToolArgs::Error("subdue_actor teleport=true is disabled in legit playstyle. Walk behind the NPC and subdue without teleport.", "blocked_by_playstyle");
                }
                if ((p_Name == "walk_to_xyz" || p_Name == "walk_xyz" || p_Name == "walk_to_pathfind" || p_Name == "walk_to") &&
                    ToolArgs::Bool(p_Arguments, "teleport_if_stuck", false, false)) {
                    throw ToolArgs::Error("teleport_if_stuck is disabled in legit playstyle.", "blocked_by_playstyle");
                }
            }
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
