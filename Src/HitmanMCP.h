#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <IPluginInterface.h>
#include <nlohmann/json.hpp>

#include "McpServer.h"
#include "RequestLog.h"

struct SGameUpdateEvent;

class HitmanMCP : public IPluginInterface {
public:
    HitmanMCP();
    ~HitmanMCP() override;

    void Init() override;
    void OnEngineInitialized() override;
    void OnDrawMenu() override;
    void OnDrawUI(bool p_HasFocus) override;

private:
    struct PendingCall {
        std::function<McpToolResult()> Function;
        std::promise<McpToolResult> Promise;
        std::atomic<bool> Cancelled{ false };
        bool m_HideOverlay = false;      // screenshot with hide_overlay=true: defer 2 frames
        uint64_t m_QueuedAt = 0;
    };

    McpToolResult CallTool(const std::string& p_Name, const nlohmann::json& p_Arguments);
    void OnFrameUpdate(const SGameUpdateEvent& p_Event);

    void RegisterFrameUpdate();
    void UnregisterFrameUpdate();
    void CancelPendingCalls(const char* p_Reason);

    void SetStatus(const std::string& p_Status);
    std::string GetStatus() const;

    // Optional separate overlay window: live feed of MCP requests/responses for demos.
    void DrawRequestWindow();

    std::mutex m_QueueMutex;
    std::deque<std::shared_ptr<PendingCall>> m_PendingCalls;
    std::deque<std::shared_ptr<PendingCall>> m_DeferredCalls; // overlay-free screenshots waiting for a clean frame
    std::atomic<uint64_t> m_SuppressOverlayUntilMs{ 0 };      // skip drawing the MCP Requests overlay until this tick
    bool m_ShuttingDown = false;

    std::unique_ptr<McpServer> m_Server;
    std::string m_Host = "127.0.0.1";
    uint16_t m_Port = 8765;
    bool m_Enabled = true;
    bool m_StealFocus = false; // ini [general] steal_focus: allow tools to focus the game automatically
    bool m_AutoHolsterIllegal = false; // ini [general] auto_holster_illegal (opt-in, default false): tap H to holster illegal items in hand

    std::atomic<bool> m_ServerRunning{ false };
    std::atomic<bool> m_ServerFailed{ false };
    std::atomic<bool> m_FrameUpdateRegistered{ false };

    mutable std::mutex m_StatusMutex;
    std::string m_Status;

    bool m_ShowMcpWindow = false;

    // "MCP Requests" overlay window state (optional; controlled by ini + menu buttons).
    bool m_ShowRequestWindow = true;
    bool m_RequestWindowOverlay = true; // keep drawing the window when the SDK overlay is closed (FreeCam-style)
    bool m_RequestWindowAutoScroll = true;
    bool m_RequestWindowPause = false;
    bool m_RequestWindowHideNoise = true;
    bool m_SelectedRequestValid = false;
    uint64_t m_SelectedRequestId = 0;
    char m_RequestFilter[128]{};
    std::vector<McpActivityEntry> m_FrozenActivities;
};

DECLARE_ZHM_PLUGIN(HitmanMCP)
