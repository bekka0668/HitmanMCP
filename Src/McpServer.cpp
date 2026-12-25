#include "McpServer.h"

#include "Log.h"
#include "RequestLog.h"

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>
#include <string_view>
#include <vector>

namespace {
    constexpr const char* c_ServerName = "hitman-mcp";
    constexpr const char* c_ServerTitle = "Hitman MCP";
    constexpr const char* c_ServerVersion = "0.3.1";
    constexpr const char* c_DefaultProtocolVersion = "2025-03-26";
    constexpr size_t c_MaxHeaderBytes = 64 * 1024;
    constexpr size_t c_MaxBodyBytes = 16 * 1024 * 1024;

    std::string ToLower(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    std::string Trim(std::string p_Value) {
        const auto s_IsSpace = [](const unsigned char p_Char) {
            return p_Char == ' ' || p_Char == '\t' || p_Char == '\r' || p_Char == '\n';
        };

        p_Value.erase(
            p_Value.begin(),
            std::find_if(p_Value.begin(), p_Value.end(), [&](const char p_Char) { return !s_IsSpace(static_cast<unsigned char>(p_Char)); })
        );
        p_Value.erase(
            std::find_if(p_Value.rbegin(), p_Value.rend(), [&](const char p_Char) { return !s_IsSpace(static_cast<unsigned char>(p_Char)); }).base(),
            p_Value.end()
        );
        return p_Value;
    }

    const char* HttpReason(const int p_Status) {
        switch (p_Status) {
            case 200: return "OK";
            case 202: return "Accepted";
            case 204: return "No Content";
            case 400: return "Bad Request";
            case 404: return "Not Found";
            case 405: return "Method Not Allowed";
            case 413: return "Payload Too Large";
            case 500: return "Internal Server Error";
            case 501: return "Not Implemented";
            default: return "Unknown";
        }
    }

    bool SendAll(SOCKET p_Socket, const char* p_Data, const size_t p_Length) {
        size_t s_Sent = 0;
        while (s_Sent < p_Length) {
            const int s_Chunk = static_cast<int>((std::min)(p_Length - s_Sent, static_cast<size_t>(64 * 1024)));
            const int s_Result = send(p_Socket, p_Data + s_Sent, s_Chunk, 0);
            if (s_Result <= 0) {
                return false;
            }
            s_Sent += static_cast<size_t>(s_Result);
        }
        return true;
    }

    std::string DumpJson(const nlohmann::json& p_Json) {
        return p_Json.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }

    nlohmann::json MakeErrorResponse(const nlohmann::json& p_Id, const int p_Code, const std::string& p_Message) {
        return {
            { "jsonrpc", "2.0" },
            { "id", p_Id },
            { "error", { { "code", p_Code }, { "message", p_Message } } }
        };
    }

    nlohmann::json MakeResultResponse(const nlohmann::json& p_Id, nlohmann::json p_Result) {
        return {
            { "jsonrpc", "2.0" },
            { "id", p_Id },
            { "result", std::move(p_Result) }
        };
    }

    // Compact single-line preview of a string/JSON value for the request overlay.
    std::string PreviewText(std::string p_Text, const size_t p_MaxLength) {
        for (char& s_Char : p_Text) {
            if (s_Char == '\n' || s_Char == '\r' || s_Char == '\t') {
                s_Char = ' ';
            }
        }
        if (p_Text.size() > p_MaxLength) {
            p_Text.resize(p_MaxLength > 3 ? p_MaxLength - 3 : p_MaxLength);
            if (p_MaxLength > 3) {
                p_Text += "...";
            }
        }
        return p_Text;
    }

    std::string PreviewJson(const nlohmann::json& p_Json, const size_t p_MaxLength) {
        return PreviewText(DumpJson(p_Json), p_MaxLength);
    }

    // Summarises a tool result payload into a short human-readable preview.
    std::string SummarizeToolPayload(const nlohmann::json& p_Payload, const size_t p_MaxLength) {
        if (p_Payload.is_object() && p_Payload.contains("error")) {
            const auto& s_Error = p_Payload["error"];
            if (s_Error.is_object() && s_Error.contains("message") && s_Error["message"].is_string()) {
                std::string s_Text = s_Error["message"].get<std::string>();
                if (s_Error.contains("code") && s_Error["code"].is_string()) {
                    s_Text = "[" + s_Error["code"].get<std::string>() + "] " + s_Text;
                }
                return PreviewText(s_Text, p_MaxLength);
            }
        }
        if (p_Payload.is_string()) {
            return PreviewText(p_Payload.get<std::string>(), p_MaxLength);
        }
        return PreviewJson(p_Payload, p_MaxLength);
    }
}

McpServer::McpServer(std::string p_Host, const uint16_t p_Port, ListToolsFn p_ListTools, CallToolFn p_CallTool) :
    m_Host(std::move(p_Host)),
    m_Port(p_Port),
    m_ListTools(std::move(p_ListTools)),
    m_CallTool(std::move(p_CallTool)) {
}

McpServer::~McpServer() {
    Stop();
}

void McpServer::SetError(const std::string& p_Error) {
    std::lock_guard s_Lock(m_ErrorMutex);
    m_LastError = p_Error;
}

std::string McpServer::LastError() const {
    std::lock_guard s_Lock(m_ErrorMutex);
    return m_LastError;
}

bool McpServer::Start() {
    if (m_Thread.joinable()) {
        return m_Running.load(std::memory_order_acquire);
    }

    m_Running.store(false, std::memory_order_release);
    SetError("");

    try {
        m_Thread = std::thread(&McpServer::Run, this);
    }
    catch (const std::exception& s_Exception) {
        SetError(std::string("Failed to create server thread: ") + s_Exception.what());
        return false;
    }

    // Never wait for the socket here. Start() is called while the game is loading
    // mods; blocking that path (or doing Winsock work on the game thread) can
    // stall or deadlock game startup. Run() reports success/failure asynchronously
    // through IsRunning() / LastError().
    return true;
}

void McpServer::Stop() {
    m_Running.store(false, std::memory_order_release);

    if (m_Thread.joinable()) {
        m_Thread.join();
    }
}

void McpServer::Run() {
    WSADATA s_WsaData{};
    const int s_WsaResult = WSAStartup(MAKEWORD(2, 2), &s_WsaData);
    if (s_WsaResult != 0) {
        SetError("WSAStartup failed with error " + std::to_string(s_WsaResult));
        m_Running.store(false, std::memory_order_release);
        return;
    }

    addrinfo s_Hints{};
    s_Hints.ai_family = AF_INET;
    s_Hints.ai_socktype = SOCK_STREAM;
    s_Hints.ai_protocol = IPPROTO_TCP;

    addrinfo* s_AddrResult = nullptr;
    const std::string s_PortString = std::to_string(m_Port);
    const int s_GetAddrResult = getaddrinfo(m_Host.c_str(), s_PortString.c_str(), &s_Hints, &s_AddrResult);
    if (s_GetAddrResult != 0) {
        SetError("getaddrinfo(" + m_Host + ") failed with error " + std::to_string(s_GetAddrResult));
        WSACleanup();
        m_Running.store(false, std::memory_order_release);
        return;
    }

    SOCKET s_ListenSocket = INVALID_SOCKET;
    int s_LastSocketError = 0;

    for (addrinfo* s_Addr = s_AddrResult; s_Addr != nullptr; s_Addr = s_Addr->ai_next) {
        const SOCKET s_Socket = socket(s_Addr->ai_family, s_Addr->ai_socktype, s_Addr->ai_protocol);
        if (s_Socket == INVALID_SOCKET) {
            s_LastSocketError = WSAGetLastError();
            continue;
        }

        const BOOL s_Exclusive = TRUE;
        setsockopt(
            s_Socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char*>(&s_Exclusive), sizeof(s_Exclusive)
        );

        if (bind(s_Socket, s_Addr->ai_addr, static_cast<int>(s_Addr->ai_addrlen)) == SOCKET_ERROR) {
            s_LastSocketError = WSAGetLastError();
            closesocket(s_Socket);
            continue;
        }

        if (listen(s_Socket, SOMAXCONN) == SOCKET_ERROR) {
            s_LastSocketError = WSAGetLastError();
            closesocket(s_Socket);
            continue;
        }

        s_ListenSocket = s_Socket;
        break;
    }

    freeaddrinfo(s_AddrResult);

    if (s_ListenSocket == INVALID_SOCKET) {
        SetError(
            "Unable to listen on " + m_Host + ":" + s_PortString +
            " (WSA error " + std::to_string(s_LastSocketError) + ")"
        );
        WSACleanup();
        m_Running.store(false, std::memory_order_release);
        return;
    }

    m_Running.store(true, std::memory_order_release);
    McpLog::Info(McpLog::Concat("MCP server listening on http://", m_Host, ":", m_Port, "/mcp"));

    while (m_Running.load(std::memory_order_acquire)) {
        fd_set s_ReadSet;
        FD_ZERO(&s_ReadSet);
        FD_SET(s_ListenSocket, &s_ReadSet);

        timeval s_Timeout{};
        s_Timeout.tv_sec = 0;
        s_Timeout.tv_usec = 200 * 1000;

        const int s_SelectResult = select(0, &s_ReadSet, nullptr, nullptr, &s_Timeout);
        if (s_SelectResult == SOCKET_ERROR) {
            const int s_Error = WSAGetLastError();
            if (s_Error == WSAEINTR) {
                continue;
            }
            SetError("select() failed with WSA error " + std::to_string(s_Error));
            break;
        }

        if (s_SelectResult == 0) {
            continue;
        }

        if (FD_ISSET(s_ListenSocket, &s_ReadSet)) {
            const SOCKET s_Client = accept(s_ListenSocket, nullptr, nullptr);
            if (s_Client == INVALID_SOCKET) {
                continue;
            }

            const DWORD s_TimeoutMs = 5000;
            setsockopt(
                s_Client, SOL_SOCKET, SO_RCVTIMEO,
                reinterpret_cast<const char*>(&s_TimeoutMs), sizeof(s_TimeoutMs)
            );
            setsockopt(
                s_Client, SOL_SOCKET, SO_SNDTIMEO,
                reinterpret_cast<const char*>(&s_TimeoutMs), sizeof(s_TimeoutMs)
            );

            try {
                HandleClient(static_cast<uintptr_t>(s_Client));
            }
            catch (const std::exception& s_Exception) {
                McpLog::Error(McpLog::Concat("Unhandled error while handling client: ", s_Exception.what()));
            }
            catch (...) {
                McpLog::Error("Unhandled non-standard error while handling client.");
            }

            closesocket(s_Client);
        }
    }

    closesocket(s_ListenSocket);
    WSACleanup();
    m_Running.store(false, std::memory_order_release);
    McpLog::Info("MCP server stopped.");
}

void McpServer::HandleClient(const uintptr_t p_ClientSocket) {
    const SOCKET s_Client = static_cast<SOCKET>(p_ClientSocket);

    std::string s_Method = "?";
    std::string s_Path = "?";
    const auto s_RequestStart = std::chrono::steady_clock::now();

    // Context for the optional in-game request overlay (RequestLog).
    struct RequestContext {
        std::string RpcMethod;
        std::string ToolName;
        std::string ClientName;
        std::string Arguments;
        std::string Result;
        bool IsError = false;
        int ContentBlocks = 0;
    } s_Ctx;

    const auto s_SendResponse = [&](
        const int p_Status,
        const char* p_ContentType,
        const std::string& p_Body,
        const std::string& p_ExtraHeaders = {}
    ) {
        std::ostringstream s_Head;
        s_Head << "HTTP/1.1 " << p_Status << " " << HttpReason(p_Status) << "\r\n";
        s_Head << "Access-Control-Allow-Origin: *\r\n";
        if (p_ContentType != nullptr && p_ContentType[0] != '\0') {
            s_Head << "Content-Type: " << p_ContentType << "\r\n";
        }
        s_Head << "Content-Length: " << p_Body.size() << "\r\n";
        s_Head << "Connection: close\r\n";
        s_Head << "Cache-Control: no-store\r\n";
        if (!p_ExtraHeaders.empty()) {
            s_Head << p_ExtraHeaders;
        }
        s_Head << "\r\n";

        const std::string s_Header = s_Head.str();
        SendAll(s_Client, s_Header.data(), s_Header.size());
        if (!p_Body.empty()) {
            SendAll(s_Client, p_Body.data(), p_Body.size());
        }

        McpLog::Info(McpLog::Concat("HTTP ", s_Method, " ", s_Path, " -> ", p_Status));

        // Record this request in the in-game activity feed (overlay window).
        McpActivityEntry s_Entry;
        s_Entry.WallTimeMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        s_Entry.HttpMethod = s_Method;
        s_Entry.Path = s_Path;
        s_Entry.HttpStatus = p_Status;
        s_Entry.RpcMethod = s_Ctx.RpcMethod;
        s_Entry.ToolName = s_Ctx.ToolName;
        s_Entry.ClientName = s_Ctx.ClientName;
        s_Entry.Arguments = s_Ctx.Arguments;
        s_Entry.Result = s_Ctx.Result;
        s_Entry.IsError = s_Ctx.IsError || p_Status >= 400;
        s_Entry.ContentBlocks = s_Ctx.ContentBlocks;
        s_Entry.DurationMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s_RequestStart).count();
        if (s_Entry.Result.empty() && p_Status == 200 && !p_Body.empty()) {
            try {
                const nlohmann::json s_Parsed = nlohmann::json::parse(p_Body);
                if (s_Parsed.is_object() && s_Parsed.contains("error")) {
                    s_Entry.IsError = true;
                    s_Entry.Result = SummarizeToolPayload(s_Parsed, 280);
                }
            }
            catch (...) {
            }
        }
        if (s_Entry.IsError && s_Entry.Result.empty()) {
            s_Entry.Result = "HTTP " + std::to_string(p_Status);
        }
        RequestLog::Record(std::move(s_Entry));
    };

    // ---- Read request headers -------------------------------------------------
    std::string s_Buffer;
    s_Buffer.reserve(8192);

    size_t s_HeaderEnd = std::string::npos;
    size_t s_DelimiterLength = 0;
    char s_Chunk[4096];

    while (s_HeaderEnd == std::string::npos && s_Buffer.size() < c_MaxHeaderBytes) {
        const int s_Received = recv(s_Client, s_Chunk, sizeof(s_Chunk), 0);
        if (s_Received <= 0) {
            break;
        }
        s_Buffer.append(s_Chunk, static_cast<size_t>(s_Received));

        s_HeaderEnd = s_Buffer.find("\r\n\r\n");
        if (s_HeaderEnd != std::string::npos) {
            s_DelimiterLength = 4;
        }
        else {
            s_HeaderEnd = s_Buffer.find("\n\n");
            if (s_HeaderEnd != std::string::npos) {
                s_DelimiterLength = 2;
            }
        }
    }

    if (s_HeaderEnd == std::string::npos) {
        s_SendResponse(400, "application/json", DumpJson(MakeErrorResponse(nullptr, -32700, "Malformed or incomplete HTTP request.")));
        return;
    }

    const std::string s_HeaderBlock = s_Buffer.substr(0, s_HeaderEnd);
    const size_t s_BodyStart = s_HeaderEnd + s_DelimiterLength;

    // ---- Parse request line ---------------------------------------------------
    const size_t s_FirstLineEnd = s_HeaderBlock.find('\n');
    std::string s_RequestLine = s_FirstLineEnd == std::string::npos
        ? s_HeaderBlock
        : s_HeaderBlock.substr(0, s_FirstLineEnd);
    if (!s_RequestLine.empty() && s_RequestLine.back() == '\r') {
        s_RequestLine.pop_back();
    }

    std::istringstream s_RequestLineStream(s_RequestLine);
    std::string s_Target;
    std::string s_Version;
    if (!(s_RequestLineStream >> s_Method >> s_Target >> s_Version)) {
        s_SendResponse(400, "application/json", DumpJson(MakeErrorResponse(nullptr, -32700, "Malformed HTTP request line.")));
        return;
    }

    {
        std::string s_UpperMethod = s_Method;
        std::transform(
            s_UpperMethod.begin(), s_UpperMethod.end(), s_UpperMethod.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::toupper(p_Char)); }
        );
        s_Method = std::move(s_UpperMethod);
    }

    s_Path = s_Target;
    if (const size_t s_Query = s_Path.find('?'); s_Query != std::string::npos) {
        s_Path.resize(s_Query);
    }
    if (s_Path.empty()) {
        s_Path = "/";
    }

    // ---- Parse headers --------------------------------------------------------
    std::map<std::string, std::string> s_Headers;
    size_t s_LineStart = (s_FirstLineEnd == std::string::npos) ? s_HeaderBlock.size() : s_FirstLineEnd + 1;
    while (s_LineStart < s_HeaderBlock.size()) {
        const size_t s_LineEnd = s_HeaderBlock.find('\n', s_LineStart);
        std::string s_Line = s_LineEnd == std::string::npos
            ? s_HeaderBlock.substr(s_LineStart)
            : s_HeaderBlock.substr(s_LineStart, s_LineEnd - s_LineStart);
        if (!s_Line.empty() && s_Line.back() == '\r') {
            s_Line.pop_back();
        }
        s_LineStart = (s_LineEnd == std::string::npos) ? s_HeaderBlock.size() : s_LineEnd + 1;

        const size_t s_Colon = s_Line.find(':');
        if (s_Colon == std::string::npos) {
            continue;
        }

        std::string s_Name = ToLower(Trim(s_Line.substr(0, s_Colon)));
        std::string s_Value = Trim(s_Line.substr(s_Colon + 1));
        if (s_Name.empty()) {
            continue;
        }

        if (const auto s_It = s_Headers.find(s_Name); s_It == s_Headers.end()) {
            s_Headers.emplace(std::move(s_Name), std::move(s_Value));
        }
        else {
            s_It->second += ", ";
            s_It->second += s_Value;
        }
    }

    // ---- Read request body ----------------------------------------------------
    if (const auto s_ExpectIt = s_Headers.find("expect");
        s_ExpectIt != s_Headers.end() && ToLower(s_ExpectIt->second).find("100-continue") != std::string::npos) {
        constexpr const char* s_Continue = "HTTP/1.1 100 Continue\r\n\r\n";
        SendAll(s_Client, s_Continue, std::strlen(s_Continue));
    }

    if (const auto s_TransferIt = s_Headers.find("transfer-encoding");
        s_TransferIt != s_Headers.end() && ToLower(s_TransferIt->second).find("chunked") != std::string::npos) {
        s_SendResponse(501, "application/json", DumpJson(MakeErrorResponse(nullptr, -32600, "Chunked transfer encoding is not supported.")));
        return;
    }

    size_t s_ContentLength = 0;
    if (const auto s_LengthIt = s_Headers.find("content-length"); s_LengthIt != s_Headers.end()) {
        try {
            size_t s_ParsedChars = 0;
            const unsigned long long s_Parsed = std::stoull(s_LengthIt->second, &s_ParsedChars, 10);
            if (s_ParsedChars != s_LengthIt->second.size()) {
                throw std::invalid_argument("trailing characters");
            }
            if (s_Parsed > c_MaxBodyBytes) {
                s_SendResponse(413, "application/json", DumpJson(MakeErrorResponse(nullptr, -32600, "Request body is too large.")));
                return;
            }
            s_ContentLength = static_cast<size_t>(s_Parsed);
        }
        catch (...) {
            s_SendResponse(400, "application/json", DumpJson(MakeErrorResponse(nullptr, -32700, "Invalid Content-Length header.")));
            return;
        }
    }

    std::string s_Body = s_BodyStart <= s_Buffer.size() ? s_Buffer.substr(s_BodyStart) : std::string();
    while (s_Body.size() < s_ContentLength) {
        const size_t s_Remaining = s_ContentLength - s_Body.size();
        const int s_Requested = static_cast<int>((std::min)(s_Remaining, sizeof(s_Chunk)));
        const int s_Received = recv(s_Client, s_Chunk, s_Requested, 0);
        if (s_Received <= 0) {
            break;
        }
        s_Body.append(s_Chunk, static_cast<size_t>(s_Received));
    }

    if (s_Body.size() < s_ContentLength) {
        s_SendResponse(400, "application/json", DumpJson(MakeErrorResponse(nullptr, -32700, "Incomplete HTTP request body.")));
        return;
    }
    s_Body.resize(s_ContentLength);

    // ---- CORS preflight -------------------------------------------------------
    if (s_Method == "OPTIONS") {
        s_SendResponse(
            204, nullptr, {},
            "Access-Control-Allow-Methods: POST, GET, OPTIONS\r\n"
            "Access-Control-Allow-Headers: Content-Type, Accept, Mcp-Session-Id, Mcp-Protocol-Version, Authorization\r\n"
            "Access-Control-Max-Age: 600\r\n"
        );
        return;
    }

    // ---- Health endpoint ------------------------------------------------------
    if (s_Method == "GET" && s_Path == "/health") {
        const nlohmann::json s_Health = {
            { "status", "ok" },
            { "service", "HitmanMCP" },
            { "version", c_ServerVersion },
            { "mcp_endpoint", "/mcp" },
            { "transport", "streamable-http (application/json)" }
        };
        s_Ctx.Result = "status ok";
        s_SendResponse(200, "application/json", DumpJson(s_Health));
        return;
    }

    // ---- MCP endpoint ---------------------------------------------------------
    if (s_Path == "/mcp") {
        if (s_Method == "GET") {
            s_SendResponse(
                405, "application/json",
                DumpJson(nlohmann::json{ { "error", "This server does not offer an SSE stream. Use POST /mcp." } }),
                "Allow: POST, OPTIONS\r\n"
            );
            return;
        }

        if (s_Method != "POST") {
            s_SendResponse(
                405, "application/json",
                DumpJson(nlohmann::json{ { "error", "Method not allowed. Use POST /mcp." } }),
                "Allow: POST, OPTIONS\r\n"
            );
            return;
        }

        nlohmann::json s_Request;
        try {
            s_Request = nlohmann::json::parse(s_Body);
        }
        catch (const std::exception& s_Exception) {
            s_SendResponse(
                400, "application/json",
                DumpJson(MakeErrorResponse(nullptr, -32700, std::string("Parse error: ") + s_Exception.what()))
            );
            return;
        }

        if (!s_Request.is_object()) {
            s_SendResponse(
                400, "application/json",
                DumpJson(MakeErrorResponse(nullptr, -32600, "Invalid Request: expected a JSON object."))
            );
            return;
        }

        if (!s_Request.contains("jsonrpc") || !s_Request["jsonrpc"].is_string() ||
            s_Request["jsonrpc"].get<std::string>() != "2.0") {
            s_SendResponse(
                400, "application/json",
                DumpJson(MakeErrorResponse(nullptr, -32600, "Invalid Request: jsonrpc must be \"2.0\"."))
            );
            return;
        }

        // JSON-RPC notifications (no "id") get an empty 202 Accepted response.
        if (!s_Request.contains("id")) {
            s_SendResponse(202, nullptr, {});
            return;
        }

        const nlohmann::json s_Id = s_Request["id"];
        if (!s_Id.is_string() && !s_Id.is_number() && !s_Id.is_null()) {
            s_SendResponse(
                400, "application/json",
                DumpJson(MakeErrorResponse(nullptr, -32600, "Invalid Request: id must be a string, number, or null."))
            );
            return;
        }

        if (!s_Request.contains("method") || !s_Request["method"].is_string()) {
            s_SendResponse(
                400, "application/json",
                DumpJson(MakeErrorResponse(s_Id, -32600, "Invalid Request: method must be a string."))
            );
            return;
        }

        const std::string s_RpcMethod = s_Request["method"].get<std::string>();
        const nlohmann::json s_Params = s_Request.contains("params") ? s_Request["params"] : nlohmann::json::object();
        s_Ctx.RpcMethod = s_RpcMethod;

        try {
            if (s_RpcMethod == "initialize") {
                std::string s_ProtocolVersion = c_DefaultProtocolVersion;
                if (s_Params.is_object() && s_Params.contains("protocolVersion") && s_Params["protocolVersion"].is_string()) {
                    const std::string s_Requested = s_Params["protocolVersion"].get<std::string>();
                    if (!s_Requested.empty()) {
                        s_ProtocolVersion = s_Requested;
                    }
                }
                if (s_Params.is_object() && s_Params.contains("clientInfo") && s_Params["clientInfo"].is_object()) {
                    const auto& s_ClientInfo = s_Params["clientInfo"];
                    std::string s_ClientName;
                    if (s_ClientInfo.contains("name") && s_ClientInfo["name"].is_string()) {
                        s_ClientName = s_ClientInfo["name"].get<std::string>();
                    }
                    if (s_ClientInfo.contains("version") && s_ClientInfo["version"].is_string()) {
                        if (!s_ClientName.empty()) {
                            s_ClientName += " ";
                        }
                        s_ClientName += s_ClientInfo["version"].get<std::string>();
                    }
                    s_Ctx.ClientName = PreviewText(s_ClientName, 80);
                }
                s_Ctx.Result = "protocol " + s_ProtocolVersion;

                const nlohmann::json s_Result = {
                    { "protocolVersion", s_ProtocolVersion },
                    { "capabilities", { { "tools", { { "listChanged", false } } } } },
                    { "serverInfo", {
                        { "name", c_ServerName },
                        { "title", c_ServerTitle },
                        { "version", c_ServerVersion }
                    } },
                    { "instructions",
                        "Local MCP server running inside HITMAN 3 (offline single-player only). "
                        "It observes and controls the game through ZHMModSDK. "
                        "Start with get_state and get_player to see whether a mission is loaded, "
                        "use get_camera / get_actors to inspect the surroundings, and teleport_player "
                        "or set_time_scale to move around. All tool calls execute on the game thread." }
                };

                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, s_Result)));
                return;
            }

            if (s_RpcMethod == "ping") {
                s_Ctx.Result = "pong";
                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, nlohmann::json::object())));
                return;
            }

            if (s_RpcMethod == "tools/list") {
                nlohmann::json s_Tools = m_ListTools ? m_ListTools() : nlohmann::json::array();
                s_Ctx.Result = std::to_string(s_Tools.is_array() ? s_Tools.size() : 0) + " tools";
                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, nlohmann::json{ { "tools", std::move(s_Tools) } })));
                return;
            }

            if (s_RpcMethod == "tools/call") {
                if (!s_Params.is_object() || !s_Params.contains("name") || !s_Params["name"].is_string()) {
                    s_Ctx.IsError = true;
                    s_Ctx.Result = "Invalid params: tools/call requires a string 'name'.";
                    s_SendResponse(
                        200, "application/json",
                        DumpJson(MakeErrorResponse(s_Id, -32602, "Invalid params: tools/call requires a string 'name'."))
                    );
                    return;
                }

                const std::string s_ToolName = s_Params["name"].get<std::string>();
                s_Ctx.ToolName = s_ToolName;
                nlohmann::json s_Arguments = s_Params.contains("arguments") ? s_Params["arguments"] : nlohmann::json::object();
                if (s_Arguments.is_null()) {
                    s_Arguments = nlohmann::json::object();
                }
                s_Ctx.Arguments = PreviewJson(s_Arguments, 320);
                if (!s_Arguments.is_object()) {
                    s_Ctx.IsError = true;
                    s_Ctx.Result = "Invalid params: 'arguments' must be an object.";
                    s_SendResponse(
                        200, "application/json",
                        DumpJson(MakeErrorResponse(s_Id, -32602, "Invalid params: 'arguments' must be an object."))
                    );
                    return;
                }

                if (!m_CallTool) {
                    s_Ctx.IsError = true;
                    s_Ctx.Result = "Tool dispatcher is not available.";
                    s_SendResponse(
                        200, "application/json",
                        DumpJson(MakeErrorResponse(s_Id, -32603, "Tool dispatcher is not available."))
                    );
                    return;
                }

                McpToolResult s_ToolResult;
                try {
                    s_ToolResult = m_CallTool(s_ToolName, s_Arguments);
                }
                catch (const std::exception& s_Exception) {
                    s_ToolResult.IsError = true;
                    s_ToolResult.Payload = nlohmann::json{
                        { "error", { { "code", "tool_exception" }, { "message", s_Exception.what() } } }
                    };
                }
                catch (...) {
                    s_ToolResult.IsError = true;
                    s_ToolResult.Payload = nlohmann::json{
                        { "error", { { "code", "tool_exception" }, { "message", "Unknown error while executing tool." } } }
                    };
                }

                const std::string s_Text = s_ToolResult.Payload.is_string()
                    ? s_ToolResult.Payload.get<std::string>()
                    : DumpJson(s_ToolResult.Payload);

                nlohmann::json s_Content = nlohmann::json::array({
                    { { "type", "text" }, { "text", s_Text } }
                });
                for (const auto& s_Extra : s_ToolResult.ExtraContent) {
                    if (s_Extra.is_object()) {
                        s_Content.push_back(s_Extra);
                    }
                }

                // Activity feed summary for this tool call.
                s_Ctx.Result = SummarizeToolPayload(s_ToolResult.Payload, 320);
                s_Ctx.IsError = s_ToolResult.IsError ||
                    (s_ToolResult.Payload.is_object() && s_ToolResult.Payload.contains("error"));
                s_Ctx.ContentBlocks = static_cast<int>(s_Content.size());

                const nlohmann::json s_CallResult = {
                    { "content", std::move(s_Content) },
                    { "isError", s_ToolResult.IsError }
                };

                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, s_CallResult)));
                return;
            }

            // Advertised-capability probes from some clients: return empty lists.
            if (s_RpcMethod == "resources/list") {
                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, nlohmann::json{ { "resources", nlohmann::json::array() } })));
                return;
            }
            if (s_RpcMethod == "resources/templates/list") {
                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, nlohmann::json{ { "resourceTemplates", nlohmann::json::array() } })));
                return;
            }
            if (s_RpcMethod == "prompts/list") {
                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, nlohmann::json{ { "prompts", nlohmann::json::array() } })));
                return;
            }
            if (s_RpcMethod == "logging/setLevel") {
                s_SendResponse(200, "application/json", DumpJson(MakeResultResponse(s_Id, nlohmann::json::object())));
                return;
            }

            s_SendResponse(
                200, "application/json",
                DumpJson(MakeErrorResponse(s_Id, -32601, "Method not found: " + s_RpcMethod))
            );
        }
        catch (const std::exception& s_Exception) {
            s_SendResponse(
                200, "application/json",
                DumpJson(MakeErrorResponse(s_Id, -32603, std::string("Internal error: ") + s_Exception.what()))
            );
        }
        return;
    }

    s_SendResponse(
        404, "application/json",
        DumpJson(nlohmann::json{ { "error", "Not found" }, { "path", s_Path } })
    );
}
