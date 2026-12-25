#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "McpServer.h"

namespace ScreenTools {
    // Captures the game's client area and returns an MCP result. The image is
    // added as an MCP image content block when inline=true.
    McpToolResult TakeScreenshot(const nlohmann::json& p_Arguments);

    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result);
}
