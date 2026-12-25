#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "McpServer.h"

namespace GameTools {
    // Returns the MCP tool definitions (JSON array of {name, description, inputSchema}).
    nlohmann::json ListTools();

    // Executes a tool call. MUST be called on the game thread.
    McpToolResult Call(const std::string& p_Name, const nlohmann::json& p_Arguments);

    // Restores time scale / pause state if it is still exactly what our tools set.
    // Called from the plugin destructor (game thread).
    void RestoreOnUnload();
}
