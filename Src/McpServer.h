#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

struct McpToolResult {
    bool IsError = false;
    nlohmann::json Payload;
    // Additional MCP content blocks (for example {"type":"image",...}) appended
    // after the main text block.
    std::vector<nlohmann::json> ExtraContent;
};

// A tiny, dependency-free HTTP server that speaks the MCP Streamable HTTP
// transport (JSON responses only, stateless, no SSE stream).
class McpServer {
public:
    using ListToolsFn = std::function<nlohmann::json()>;
    using CallToolFn = std::function<McpToolResult(const std::string&, const nlohmann::json&)>;

    McpServer(std::string p_Host, uint16_t p_Port, ListToolsFn p_ListTools, CallToolFn p_CallTool);
    ~McpServer();

    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    // Starts the server thread and waits briefly for the listen socket to come up.
    bool Start();

    // Stops the server thread and waits for it to finish.
    void Stop();

    bool IsRunning() const {
        return m_Running.load(std::memory_order_acquire);
    }

    const std::string& Host() const {
        return m_Host;
    }

    uint16_t Port() const {
        return m_Port;
    }

    std::string LastError() const;

private:
    void Run();
    void HandleClient(uintptr_t p_ClientSocket);
    void SetError(const std::string& p_Error);

    std::string m_Host;
    uint16_t m_Port;
    ListToolsFn m_ListTools;
    CallToolFn m_CallTool;

    std::thread m_Thread;
    std::atomic<bool> m_Running{ false };

    mutable std::mutex m_ErrorMutex;
    std::string m_LastError;
};
