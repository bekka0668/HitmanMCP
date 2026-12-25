#pragma once

#include <nlohmann/json.hpp>

#include <string>

// Built-in operating rules for AI agents driving HitmanMCP.
// - Instructions(): short text returned in the MCP `initialize` handshake, which clients
//   such as Claude Code / Codex / OpenCode inject into the model's system prompt.
// - FullGuide(): detailed playbook returned by the `get_agent_guide` tool (and mirrored in
//   Skills/hitman/SKILL.md in the repository for clients that support skills).
namespace AgentGuide {
    const char* Instructions();
    const char* FullGuide();

    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result);
}
