#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

#include "McpServer.h"

namespace Automation {
    // Called every frame on the game thread. Advances the active automated task.
    void Tick(uint64_t p_NowMs);

    // Cancels any active task and releases injected input.
    void Shutdown();

    // Name of the currently running async job ("walk_xyz", "walk_to", "walk_path", "aim_at",
    // "shoot", "run_sequence"), or an empty string when no job is running.
    std::string ActiveJobName();

    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result);
}
