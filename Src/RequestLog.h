#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// One handled HTTP / MCP request, captured for the optional in-game "MCP Requests"
// overlay window (live demo feed of everything the agent sends and what came back).
struct McpActivityEntry {
    uint64_t Id = 0;
    uint64_t WallTimeMs = 0; // system time in ms since epoch (for HH:MM:SS.mmm display)
    std::string HttpMethod;  // GET / POST / OPTIONS ...
    std::string Path;        // /mcp, /health ...
    int HttpStatus = 0;

    std::string RpcMethod;   // initialize, tools/list, tools/call, ping, ...
    std::string ToolName;    // tools/call tool name
    std::string ClientName;  // clientInfo.name from initialize (optional)
    std::string Arguments;   // compact JSON preview of tool arguments
    std::string Result;      // compact preview of the tool result / error message
    bool IsError = false;
    int ContentBlocks = 0;   // number of MCP content blocks returned (text + images)
    double DurationMs = 0.0; // time spent handling the request
};

namespace RequestLog {
    // Thread-safe append (keeps the newest c_DefaultCapacity entries).
    void Record(McpActivityEntry p_Entry);

    // Copy of the current entries (oldest first) for rendering.
    std::vector<McpActivityEntry> Snapshot();

    void Clear();

    uint64_t TotalRequests();
    uint64_t TotalToolCalls();
    uint64_t TotalErrors();
    uint64_t Dropped();

    size_t Capacity();
}
