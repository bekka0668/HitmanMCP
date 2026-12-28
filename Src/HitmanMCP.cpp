#include "HitmanMCP.h"

#include "ExtraTools.h"
#include "GameTools.h"
#include "GameplayTools.h"
#include "InputTools.h"
#include "Log.h"

#include <Windows.h>

#include <IModSDK.h>
#include <Globals.h>

#include <Glacier/SGameUpdateEvent.h>
#include <Glacier/ZDelegate.h>
#include <Glacier/ZGameLoopManager.h>
#include <Glacier/ZGameTime.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZScene.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>

namespace {
    constexpr const char* c_ModVersion = "0.11.1.1";
    constexpr int64_t c_DefaultPort = 8765;
    constexpr auto c_ToolCallTimeout = std::chrono::milliseconds(10000);

    std::string ToStd(const ZString& p_String) {
        return std::string(p_String.c_str(), p_String.size());
    }

    std::string LowerCopy(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    std::string FormatLocalTime(const uint64_t p_WallMs, const bool p_WithDate) {
        const std::time_t s_Seconds = static_cast<std::time_t>(p_WallMs / 1000);
        std::tm s_Tm{};
        localtime_s(&s_Tm, &s_Seconds);
        char s_Buf[64]{};
        if (p_WithDate) {
            std::snprintf(
                s_Buf, sizeof(s_Buf), "%04d-%02d-%02d %02d:%02d:%02d.%03llu",
                s_Tm.tm_year + 1900, s_Tm.tm_mon + 1, s_Tm.tm_mday,
                s_Tm.tm_hour, s_Tm.tm_min, s_Tm.tm_sec,
                static_cast<unsigned long long>(p_WallMs % 1000)
            );
        }
        else {
            std::snprintf(
                s_Buf, sizeof(s_Buf), "%02d:%02d:%02d.%03llu",
                s_Tm.tm_hour, s_Tm.tm_min, s_Tm.tm_sec,
                static_cast<unsigned long long>(p_WallMs % 1000)
            );
        }
        return s_Buf;
    }
}

HitmanMCP::HitmanMCP() {
    McpLog::Reset();
    McpLog::Info(McpLog::Concat("HitmanMCP ", c_ModVersion, " constructed."));
}

HitmanMCP::~HitmanMCP() {
    McpLog::Info("HitmanMCP shutting down.");

    // Wake up any HTTP request that is still waiting on the game thread before
    // joining the server thread. This destructor itself runs on the game thread,
    // so no frame update can drain the queue while we wait here.
    CancelPendingCalls("The mod is shutting down.");

    m_ServerRunning.store(false, std::memory_order_release);
    if (m_Server) {
        m_Server->Stop();
        m_Server.reset();
    }

    UnregisterFrameUpdate();

    try {
        GameTools::RestoreOnUnload();
    }
    catch (...) {
        // Never let cleanup exceptions escape the plugin destructor.
    }

    try {
        ExtraTools::RestoreOnUnload();
    }
    catch (...) {
        // Never let cleanup exceptions escape the plugin destructor.
    }

    McpLog::Info("HitmanMCP stopped.");
}

void HitmanMCP::SetStatus(const std::string& p_Status) {
    std::lock_guard s_Lock(m_StatusMutex);
    m_Status = p_Status;
}

std::string HitmanMCP::GetStatus() const {
    std::lock_guard s_Lock(m_StatusMutex);
    return m_Status;
}

void HitmanMCP::Init() {
    McpLog::Info(McpLog::Concat("Init: HitmanMCP ", c_ModVersion, " starting up."));

    // Settings are read from Retail/mods/HitmanMCP.ini, section [general].
    m_Enabled = GetSettingBool("general", "enabled", true);
    // Focus policy: by default tools never bring the game window to the foreground on their
    // own (so an alt-tabbed game stays in the background). focus_game still focuses on request.
    m_StealFocus = GetSettingBool("general", "steal_focus", false);
    InputTools::SetStealFocus(m_StealFocus);

    // Auto-holster illegal items (red "Illegal Item" HUD badge) when they are just being
    // carried around (idle/walking); never while aiming, shooting or running a custom sequence.
    // Opt-in only: OFF by default so a gun/item in hand is never put away behind your back.
    m_AutoHolsterIllegal = GetSettingBool("general", "auto_holster_illegal", false);
    GameplayTools::SetAutoHolsterIllegal(m_AutoHolsterIllegal);

    // Optional separate "MCP Requests" overlay window (live request feed for demos).
    m_ShowRequestWindow = GetSettingBool("general", "request_window", true);
    // When true (default) the window stays on screen (dimmed, game input unaffected) after
    // the SDK overlay/top bar is closed, like the FreeCam mod's controls window.
    m_RequestWindowOverlay = GetSettingBool("general", "request_window_overlay", true);

    const ZString s_HostSetting = GetSetting("general", "host", "127.0.0.1");
    m_Host = ToStd(s_HostSetting);
    if (m_Host.empty()) {
        m_Host = "127.0.0.1";
    }

    const int64_t s_PortSetting = GetSettingInt("general", "port", c_DefaultPort);
    if (s_PortSetting < 1 || s_PortSetting > 65535) {
        McpLog::Warn(McpLog::Concat("Invalid port setting '", s_PortSetting, "', using default ", c_DefaultPort, "."));
        m_Port = static_cast<uint16_t>(c_DefaultPort);
    }
    else {
        m_Port = static_cast<uint16_t>(s_PortSetting);
    }

    McpLog::Info(McpLog::Concat(
        "Settings: enabled=", m_Enabled ? "true" : "false",
        ", host=", m_Host,
        ", port=", static_cast<unsigned>(m_Port),
        ", request_window=", m_ShowRequestWindow ? "true" : "false",
        ", request_window_overlay=", m_RequestWindowOverlay ? "true" : "false",
        ", steal_focus=", m_StealFocus ? "true" : "false",
        ", auto_holster_illegal=", m_AutoHolsterIllegal ? "true" : "false"
    ));

    if (!m_Enabled) {
        SetStatus("Disabled in HitmanMCP.ini ([general] enabled=false).");
        McpLog::Info("MCP server disabled by settings.");
        return;
    }

    if (m_Host != "127.0.0.1" && m_Host != "localhost" && m_Host != "::1") {
        McpLog::Warn(McpLog::Concat("MCP server is binding to non-loopback host '", m_Host, "'. Use only on trusted local networks."));
    }

    try {
        m_Server = std::make_unique<McpServer>(
            m_Host,
            m_Port,
            []() {
                return GameTools::ListTools();
            },
            [this](const std::string& p_Name, const nlohmann::json& p_Arguments) {
                return CallTool(p_Name, p_Arguments);
            }
        );

        const std::string s_Endpoint =
            "http://" + m_Host + ":" + std::to_string(static_cast<unsigned>(m_Port)) + "/mcp";

        if (m_Server->Start()) {
            // The server thread binds asynchronously. OnFrameUpdate() picks up the
            // final running/failed state; Init() must return immediately so the game
            // can finish loading.
            SetStatus("Starting MCP server on " + s_Endpoint);
            McpLog::Info(McpLog::Concat("Starting MCP server on ", s_Endpoint));
        }
        else {
            m_ServerRunning.store(false, std::memory_order_release);
            m_ServerFailed.store(true, std::memory_order_release);
            const std::string s_Error = m_Server->LastError();
            SetStatus("Failed to start MCP server: " + s_Error);
            McpLog::Error(McpLog::Concat("MCP server failed to start: ", s_Error));
        }
    }
    catch (const std::exception& s_Exception) {
        m_ServerRunning.store(false, std::memory_order_release);
        m_ServerFailed.store(true, std::memory_order_release);
        const std::string s_Error = s_Exception.what();
        SetStatus("Failed to start MCP server: " + s_Error);
        McpLog::Error(McpLog::Concat("Exception while starting MCP server: ", s_Error));
    }
    catch (...) {
        m_ServerRunning.store(false, std::memory_order_release);
        m_ServerFailed.store(true, std::memory_order_release);
        SetStatus("Failed to start MCP server: unknown error");
        McpLog::Error("Unknown exception while starting MCP server.");
    }
}

void HitmanMCP::RegisterFrameUpdate() {
    if (m_FrameUpdateRegistered.load(std::memory_order_acquire)) {
        return;
    }

    if (!Globals::GameLoopManager) {
        McpLog::Error("Cannot register frame update: Globals::GameLoopManager is null.");
        return;
    }

    const ZMemberDelegate<HitmanMCP, void(const SGameUpdateEvent&)> s_Delegate(this, &HitmanMCP::OnFrameUpdate);
    Globals::GameLoopManager->RegisterFrameUpdate(s_Delegate, 1, EUpdateMode::eUpdateAlways);
    m_FrameUpdateRegistered.store(true, std::memory_order_release);
    McpLog::Info("Frame update registered (eUpdateAlways).");
}

void HitmanMCP::UnregisterFrameUpdate() {
    if (!m_FrameUpdateRegistered.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    if (!Globals::GameLoopManager) {
        McpLog::Warn("Cannot unregister frame update: Globals::GameLoopManager is null.");
        return;
    }

    const ZMemberDelegate<HitmanMCP, void(const SGameUpdateEvent&)> s_Delegate(this, &HitmanMCP::OnFrameUpdate);
    Globals::GameLoopManager->UnregisterFrameUpdate(s_Delegate, 1, EUpdateMode::eUpdateAlways);
    McpLog::Info("Frame update unregistered.");
}

void HitmanMCP::OnEngineInitialized() {
    McpLog::Info("OnEngineInitialized called.");
    RegisterFrameUpdate();
}

void HitmanMCP::CancelPendingCalls(const char* p_Reason) {
    std::deque<std::shared_ptr<PendingCall>> s_Calls;
    {
        std::lock_guard s_Lock(m_QueueMutex);
        m_ShuttingDown = true;
        s_Calls.swap(m_PendingCalls);
        for (auto& s_Deferred : m_DeferredCalls) {
            s_Calls.push_back(std::move(s_Deferred));
        }
        m_DeferredCalls.clear();
    }

    for (const auto& s_Call : s_Calls) {
        if (!s_Call) {
            continue;
        }
        s_Call->Cancelled.store(true, std::memory_order_release);
        try {
            s_Call->Promise.set_value(McpToolResult{
                true,
                nlohmann::json{
                    { "error", { { "code", "shutting_down" }, { "message", p_Reason ? p_Reason : "Shutting down." } } }
                }
            });
        }
        catch (...) {
            // The promise may already be satisfied or abandoned; nothing to do.
        }
    }
}

McpToolResult HitmanMCP::CallTool(const std::string& p_Name, const nlohmann::json& p_Arguments) {
    auto s_Call = std::make_shared<PendingCall>();
    s_Call->Function = [s_Name = p_Name, s_Arguments = p_Arguments]() {
        return GameTools::Call(s_Name, s_Arguments);
    };
    // Screenshot with hide_overlay=true is deferred by two frames so OnDrawUI can skip the
    // in-game "MCP Requests" overlay and the capture sees the clean frame underneath.
    s_Call->m_HideOverlay = p_Name == "screenshot" && p_Arguments.is_object() &&
        p_Arguments.contains("hide_overlay") && p_Arguments["hide_overlay"].is_boolean() && p_Arguments["hide_overlay"].get<bool>();

    std::future<McpToolResult> s_Future = s_Call->Promise.get_future();

    {
        std::lock_guard s_Lock(m_QueueMutex);
        if (m_ShuttingDown) {
            return McpToolResult{
                true,
                nlohmann::json{
                    { "error", { { "code", "shutting_down" }, { "message", "The mod is shutting down." } } }
                }
            };
        }
        m_PendingCalls.push_back(s_Call);
    }

    const auto s_Status = s_Future.wait_for(c_ToolCallTimeout);
    if (s_Status == std::future_status::timeout) {
        // Make sure the queued action is skipped if the game thread wakes up later.
        s_Call->Cancelled.store(true, std::memory_order_release);
        McpLog::Warn(McpLog::Concat("Tool call '", p_Name, "' timed out waiting for the game thread."));
        return McpToolResult{
            true,
            nlohmann::json{
                { "error", {
                    { "code", "timeout" },
                    { "message",
                        "The game thread did not execute the tool call within 10 seconds. "
                        "The game may still be loading or stalled. Call get_state to check." }
                } }
            }
        };
    }

    try {
        return s_Future.get();
    }
    catch (const std::exception& s_Exception) {
        return McpToolResult{
            true,
            nlohmann::json{
                { "error", { { "code", "exception" }, { "message", s_Exception.what() } } }
            }
        };
    }
    catch (...) {
        return McpToolResult{
            true,
            nlohmann::json{
                { "error", { { "code", "exception" }, { "message", "Unknown error while waiting for the game thread." } } }
            }
        };
    }
}

void HitmanMCP::OnFrameUpdate(const SGameUpdateEvent& p_Event) {
    (void)p_Event;

    // Keep the UI/status in sync with the asynchronous MCP server thread.
    if (m_Server) {
        if (m_Server->IsRunning()) {
            if (!m_ServerRunning.exchange(true, std::memory_order_acq_rel)) {
                const std::string s_Endpoint =
                    "http://" + m_Host + ":" + std::to_string(static_cast<unsigned>(m_Port)) + "/mcp";
                SetStatus("Listening on " + s_Endpoint);
            }
        }
        else {
            m_ServerRunning.store(false, std::memory_order_release);
            const std::string s_Error = m_Server->LastError();
            if (!s_Error.empty() && !m_ServerFailed.exchange(true, std::memory_order_acq_rel)) {
                SetStatus("Failed to start MCP server: " + s_Error);
                McpLog::Error(McpLog::Concat("MCP server failed to start: ", s_Error));
            }
        }
    }

    // Advance input auto-release timers and long-running automation controllers
    // (walk_to / aim_at / shoot / run_sequence) before executing new tool calls.
    try {
        ExtraTools::Tick(GetTickCount64());
    }
    catch (...) {
        // Automation errors must never break the frame update / tool queue.
    }

    const auto s_ExecuteCall = [](const std::shared_ptr<PendingCall>& s_Call) {
        if (!s_Call || s_Call->Cancelled.load(std::memory_order_acquire)) {
            return;
        }
        McpToolResult s_Result;
        try {
            if (s_Call->Function) {
                s_Result = s_Call->Function();
            }
            else {
                s_Result.IsError = true;
                s_Result.Payload = nlohmann::json{
                    { "error", { { "code", "internal_error" }, { "message", "Empty tool call." } } }
                };
            }
        }
        catch (const std::exception& s_Exception) {
            s_Result.IsError = true;
            s_Result.Payload = nlohmann::json{
                { "error", { { "code", "exception" }, { "message", s_Exception.what() } } }
            };
            McpLog::Error(McpLog::Concat("Exception while executing queued tool call: ", s_Exception.what()));
        }
        catch (...) {
            s_Result.IsError = true;
            s_Result.Payload = nlohmann::json{
                { "error", { { "code", "exception" }, { "message", "Unknown error while executing tool call." } } }
            };
            McpLog::Error("Unknown exception while executing queued tool call.");
        }
        try {
            s_Call->Promise.set_value(std::move(s_Result));
        }
        catch (...) {
            // Future may have been abandoned after a timeout; ignore.
        }
    };

    // Deferred overlay-free screenshots: the overlay is suppressed for ~400 ms; after
    // ~140 ms (several rendered frames without the overlay) capture the clean frame.
    {
        const uint64_t s_Now = GetTickCount64();
        for (auto s_It = m_DeferredCalls.begin(); s_It != m_DeferredCalls.end();) {
            const std::shared_ptr<PendingCall>& s_Call = *s_It;
            if (!s_Call || s_Call->Cancelled.load(std::memory_order_acquire)) {
                s_It = m_DeferredCalls.erase(s_It);
                continue;
            }
            const uint64_t s_Elapsed = s_Call->m_QueuedAt != 0 && s_Now >= s_Call->m_QueuedAt ? s_Now - s_Call->m_QueuedAt : 0;
            const bool s_Ready = s_Elapsed >= 140;
            const bool s_TimedOut = s_Elapsed >= 1200;
            if (s_Ready || s_TimedOut) {
                s_ExecuteCall(s_Call);
                s_It = m_DeferredCalls.erase(s_It);
                continue;
            }
            ++s_It;
        }
    }

    std::deque<std::shared_ptr<PendingCall>> s_Calls;
    {
        std::lock_guard s_Lock(m_QueueMutex);
        s_Calls.swap(m_PendingCalls);
    }

    for (const auto& s_Call : s_Calls) {
        if (!s_Call || s_Call->Cancelled.load(std::memory_order_acquire)) {
            continue;
        }
        if (s_Call->m_HideOverlay) {
            const uint64_t s_Now = GetTickCount64();
            s_Call->m_QueuedAt = s_Now;
            m_SuppressOverlayUntilMs.store(s_Now + 450, std::memory_order_release);
            m_DeferredCalls.push_back(s_Call);
            continue;
        }
        s_ExecuteCall(s_Call);
    }
}

void HitmanMCP::OnDrawMenu() {
    if (ImGui::Button("MCP SERVER")) {
        m_ShowMcpWindow = !m_ShowMcpWindow;
    }
}

void HitmanMCP::DrawRequestWindow() {
    // Refresh the displayed feed unless paused (the feed itself keeps recording in the background).
    if (!m_RequestWindowPause) {
        m_FrozenActivities = RequestLog::Snapshot();
    }
    if (!m_RequestWindowPause && m_SelectedRequestValid) {
        // Keep the selection only while the entry is still in the ring buffer.
        bool s_Found = false;
        for (const auto& s_Entry : m_FrozenActivities) {
            if (s_Entry.Id == m_SelectedRequestId) {
                s_Found = true;
                break;
            }
        }
        if (!s_Found) {
            m_SelectedRequestValid = false;
        }
    }

    const ImVec4 s_ColGreen(0.45f, 0.95f, 0.55f, 1.0f);
    const ImVec4 s_ColRed(1.0f, 0.42f, 0.38f, 1.0f);
    const ImVec4 s_ColGold(1.0f, 0.82f, 0.35f, 1.0f);
    const ImVec4 s_ColCyan(0.45f, 0.85f, 1.0f, 1.0f);
    const ImVec4 s_ColBlue(0.62f, 0.75f, 1.0f, 1.0f);
    const ImVec4 s_ColGray(0.62f, 0.62f, 0.62f, 1.0f);

    ImGui::SetNextWindowSize(ImVec2(920.0f, 600.0f), ImGuiCond_FirstUseEver);
    ImGui::PushFont(SDK()->GetImGuiBlackFont());
    const bool s_Expanded = ImGui::Begin("MCP Requests", &m_ShowRequestWindow);
    ImGui::PushFont(SDK()->GetImGuiRegularFont());

    if (s_Expanded) {
        // ---- Header / counters / controls ------------------------------------
        const bool s_Live = m_ServerRunning.load(std::memory_order_acquire);
        ImGui::TextColored(s_Live ? s_ColGreen : s_ColRed, s_Live ? "LIVE" : "OFFLINE");
        ImGui::SameLine();
        ImGui::TextColored(s_ColGold, "http://%s:%u/mcp", m_Host.c_str(), static_cast<unsigned>(m_Port));
        ImGui::SameLine();
        ImGui::TextDisabled(
            "| %llu requests | %llu tool calls | %llu errors",
            static_cast<unsigned long long>(RequestLog::TotalRequests()),
            static_cast<unsigned long long>(RequestLog::TotalToolCalls()),
            static_cast<unsigned long long>(RequestLog::TotalErrors())
        );

        if (ImGui::SmallButton("Clear")) {
            RequestLog::Clear();
            m_FrozenActivities.clear();
            m_SelectedRequestValid = false;
        }
        ImGui::SameLine();
        ImGui::Checkbox("Pause", &m_RequestWindowPause);
        ImGui::SameLine();
        ImGui::Checkbox("Auto-scroll", &m_RequestWindowAutoScroll);
        ImGui::SameLine();
        ImGui::Checkbox("Hide health/CORS", &m_RequestWindowHideNoise);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        ImGui::InputTextWithHint("##mcp_request_filter", "Filter (tool, method, text)...", m_RequestFilter, sizeof(m_RequestFilter));

        // ---- Build filtered row list -----------------------------------------
        const std::string s_Filter = LowerCopy(m_RequestFilter);
        std::vector<const McpActivityEntry*> s_Rows;
        s_Rows.reserve(m_FrozenActivities.size());
        for (const auto& s_Entry : m_FrozenActivities) {
            const bool s_Noise = s_Entry.RpcMethod.empty() && (s_Entry.Path == "/health" || s_Entry.HttpMethod == "OPTIONS");
            if (m_RequestWindowHideNoise && s_Noise) {
                continue;
            }
            if (!s_Filter.empty()) {
                const std::string s_Haystack = LowerCopy(
                    s_Entry.ToolName + " " + s_Entry.RpcMethod + " " + s_Entry.HttpMethod + " " + s_Entry.Path + " " +
                    s_Entry.Arguments + " " + s_Entry.Result + " " + s_Entry.ClientName
                );
                if (s_Haystack.find(s_Filter) == std::string::npos) {
                    continue;
                }
            }
            s_Rows.push_back(&s_Entry);
        }

        ImGui::Separator();

        // ---- Request list (fills the whole window) -----------------------------
        // Clicking a row toggles an inline detail block under that row (arguments, result,
        // client, content blocks) so no space is reserved when nothing is selected.
        ImGui::BeginChild("##mcp_request_list", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        if (s_Rows.empty()) {
            ImGui::TextDisabled(
                m_FrozenActivities.empty()
                    ? "Waiting for requests... point an MCP client at http://%s:%u/mcp"
                    : "No requests match the current filter.",
                m_Host.c_str(), static_cast<unsigned>(m_Port)
            );
        }
        for (const McpActivityEntry* s_Entry : s_Rows) {
            const std::string s_Time = FormatLocalTime(s_Entry->WallTimeMs, false);
            std::string s_Label;
            if (!s_Entry->ToolName.empty()) {
                s_Label = s_Entry->ToolName;
            }
            else if (!s_Entry->RpcMethod.empty()) {
                s_Label = s_Entry->RpcMethod;
            }
            else {
                s_Label = s_Entry->HttpMethod + " " + s_Entry->Path;
            }

            const bool s_IsSelected = m_SelectedRequestValid && m_SelectedRequestId == s_Entry->Id;
            const char* s_Chevron = s_IsSelected ? "v " : "> ";
            char s_Row[1024]{};
            std::snprintf(
                s_Row, sizeof(s_Row), "%s%-3s %-4s %-18s %7.1f ms [%d]  %s%s",
                s_Chevron,
                s_Entry->IsError ? "ERR" : "OK",
                s_Entry->HttpMethod.c_str(),
                s_Label.c_str(),
                s_Entry->DurationMs,
                s_Entry->HttpStatus,
                s_Entry->Arguments.empty() ? "" : s_Entry->Arguments.c_str(),
                s_Entry->Result.empty() ? "" : ("  =>  " + s_Entry->Result).c_str()
            );

            const ImVec4 s_Color = s_Entry->IsError
                ? s_ColRed
                : (!s_Entry->ToolName.empty() ? s_ColCyan : (!s_Entry->RpcMethod.empty() ? s_ColBlue : s_ColGray));
            ImGui::PushStyleColor(ImGuiCol_Text, s_Color);
            if (ImGui::Selectable(s_Row, s_IsSelected, ImGuiSelectableFlags_AllowDoubleClick)) {
                if (m_SelectedRequestValid && m_SelectedRequestId == s_Entry->Id) {
                    m_SelectedRequestValid = false; // click again to collapse
                    m_SelectedRequestId = 0;
                }
                else {
                    m_SelectedRequestValid = true;
                    m_SelectedRequestId = s_Entry->Id;
                }
            }
            ImGui::PopStyleColor();

            if (s_IsSelected) {
                // Inline detail block (only takes space while this row is expanded).
                ImGui::Indent(24.0f);
                ImGui::TextDisabled("#%llu  |  %s  |  %.2f ms  |  HTTP %s %s -> %d",
                    static_cast<unsigned long long>(s_Entry->Id),
                    FormatLocalTime(s_Entry->WallTimeMs, true).c_str(),
                    s_Entry->DurationMs,
                    s_Entry->HttpMethod.c_str(), s_Entry->Path.c_str(), s_Entry->HttpStatus);
                if (!s_Entry->RpcMethod.empty() || !s_Entry->ClientName.empty() || !s_Entry->ToolName.empty()) {
                    std::string s_Meta;
                    if (!s_Entry->RpcMethod.empty()) s_Meta += "RPC: " + s_Entry->RpcMethod;
                    if (!s_Entry->ClientName.empty()) s_Meta += (s_Meta.empty() ? "" : "  |  ") + std::string("Client: ") + s_Entry->ClientName;
                    if (!s_Entry->ToolName.empty()) s_Meta += (s_Meta.empty() ? "" : "  |  ") + std::string("Tool: ") + s_Entry->ToolName;
                    if (s_Entry->ContentBlocks > 0) s_Meta += "  |  content blocks: " + std::to_string(s_Entry->ContentBlocks);
                    ImGui::TextDisabled("%s", s_Meta.c_str());
                }
                ImGui::TextDisabled("Arguments:");
                ImGui::TextWrapped("%s", s_Entry->Arguments.empty() ? "(none)" : s_Entry->Arguments.c_str());
                ImGui::TextDisabled("Result:");
                ImGui::PushStyleColor(ImGuiCol_Text, s_Entry->IsError ? s_ColRed : s_ColGreen);
                ImGui::TextWrapped("%s", s_Entry->Result.empty() ? "(empty)" : s_Entry->Result.c_str());
                ImGui::PopStyleColor();
                ImGui::Unindent(24.0f);
                ImGui::Separator();
            }
        }
        if (m_RequestWindowAutoScroll && !m_RequestWindowPause) {
            ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndChild();
    }

    ImGui::PopFont();
    ImGui::End();
    ImGui::PopFont();
}

void HitmanMCP::OnDrawUI(const bool p_HasFocus) {
    const bool s_SuppressRequestOverlay = GetTickCount64() < m_SuppressOverlayUntilMs.load(std::memory_order_acquire);
    if (!p_HasFocus) {
        // SDK overlay is closed/unfocused (top bar hidden; game keeps input and the SDK
        // draws ImGui dimmed at 30% alpha). Like the FreeCam mod's controls window, the
        // MCP Requests feed stays on screen as a non-interactive transparent overlay so it
        // can be shown on stream without the SDK menu. Disable with request_window_overlay=false.
        if (m_ShowRequestWindow && m_RequestWindowOverlay && !s_SuppressRequestOverlay) {
            DrawRequestWindow();
        }
        return;
    }

    if (m_ShowMcpWindow) {
        ImGui::PushFont(SDK()->GetImGuiBlackFont());
        const bool s_IsExpanded = ImGui::Begin("Hitman MCP", &m_ShowMcpWindow);
        ImGui::PushFont(SDK()->GetImGuiRegularFont());

        if (s_IsExpanded) {
            ImGui::Text("MCP endpoint: http://%s:%u/mcp", m_Host.c_str(), static_cast<unsigned>(m_Port));
            ImGui::Text("Server: %s", m_ServerRunning.load(std::memory_order_acquire) ? "listening" : "stopped");

            const std::string s_Status = GetStatus();
            if (!s_Status.empty()) {
                ImGui::TextWrapped("Status: %s", s_Status.c_str());
            }

            ImGui::Separator();
            ImGui::Checkbox("Show MCP Requests overlay", &m_ShowRequestWindow);
            ImGui::TextDisabled("%llu requests, %llu tool calls, %llu errors recorded",
                static_cast<unsigned long long>(RequestLog::TotalRequests()),
                static_cast<unsigned long long>(RequestLog::TotalToolCalls()),
                static_cast<unsigned long long>(RequestLog::TotalErrors()));
            ImGui::Separator();
            ImGui::TextUnformatted("52 tools: core state/camera/actors, input injection (press_key,");
            ImGui::TextUnformatted("key_down/up, move_mouse, mouse_button, mouse_wheel, type_text), screenshot,");
            ImGui::TextUnformatted("automation (walk_to_xyz pathfinding, walk_to, walk_path, aim_at, shoot,");
            ImGui::TextUnformatted("run_sequence, get_action_status, cancel_action, plan_path, nav_grid_info),");
            ImGui::TextUnformatted("reflection (list_entities/get_entity/set_entity_property/signal_entity_pin/");
            ImGui::TextUnformatted("list_types), gameplay (list_outfits, set_disguise, find_subdue_targets,");
            ImGui::TextUnformatted("get_area_intel, kill_actor, subdue_actor, revive_actor, list_items, list_actions,");
            ImGui::TextUnformatted("get_player_inventory), mission (get_contract_info, list_entrances, list_stashpoints).");
            ImGui::Separator();
            ImGui::TextUnformatted("Health check: GET http://<host>:<port>/health");
            ImGui::TextUnformatted("Log file: Retail\\mods\\HitmanMCP.log");
            ImGui::Text("Frame update active: %s", m_FrameUpdateRegistered.load(std::memory_order_acquire) ? "yes" : "no");
            ImGui::Text("Request overlay: %s (stays visible when SDK overlay closes: %s)",
                m_ShowRequestWindow ? "shown" : "hidden (ini: request_window)",
                m_RequestWindowOverlay ? "yes" : "no (request_window_overlay)");
        }

        ImGui::PopFont();
        ImGui::End();
        ImGui::PopFont();
    }

    if (m_ShowRequestWindow && !s_SuppressRequestOverlay) {
        DrawRequestWindow();
    }
}

DEFINE_ZHM_PLUGIN(HitmanMCP);
