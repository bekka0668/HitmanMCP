#pragma once

#include <cstdint>

#include <nlohmann/json.hpp>

#include "McpServer.h"

namespace Automation {
    // Called every frame on the game thread. Advances the active automated task.
    void Tick(uint64_t p_NowMs);

    // Cancels any active task and releases injected input.
    void Shutdown();

    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result);
}
