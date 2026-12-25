#pragma once

#include <cstdint>

#include <nlohmann/json.hpp>

#include "McpServer.h"

namespace ExtraTools {
    // Appends all non-core tool definitions to the base array.
    nlohmann::json ListTools();

    // Dispatches tool calls not handled by GameTools. Returns false if the name is unknown.
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result);

    // Per-frame game-thread update: input auto-release and automation controllers.
    void Tick(uint64_t p_NowMs);

    // Cancels controllers and releases injected input when the mod unloads.
    void RestoreOnUnload();
}
