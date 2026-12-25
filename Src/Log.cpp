#include "Log.h"

#include <Windows.h>

#include <chrono>
#include <fstream>
#include <mutex>

namespace {
    std::mutex s_LogMutex;
    std::filesystem::path s_LogPath;
    bool s_LogPathInitialized = false;
    bool s_TruncateNextWrite = false;

    std::filesystem::path ResolveLogPath() {
        wchar_t s_Buffer[MAX_PATH] = {};
        const DWORD s_Length = GetModuleFileNameW(nullptr, s_Buffer, MAX_PATH);

        if (s_Length > 0) {
            // The game executable lives in <Game>/Retail/HITMAN3.exe, so the mods
            // directory is next to it.
            std::filesystem::path s_ExePath(std::wstring(s_Buffer, s_Length));
            return s_ExePath.parent_path() / L"mods" / L"HitmanMCP.log";
        }

        return std::filesystem::path(L"mods") / L"HitmanMCP.log";
    }

    std::string Timestamp() {
        const auto s_Now = std::chrono::system_clock::now();
        const auto s_Ms = std::chrono::duration_cast<std::chrono::milliseconds>(s_Now.time_since_epoch()) % 1000;
        const std::time_t s_Time = std::chrono::system_clock::to_time_t(s_Now);

        std::tm s_Local{};
        localtime_s(&s_Local, &s_Time);

        char s_Buffer[64] = {};
        std::snprintf(
            s_Buffer, sizeof(s_Buffer), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
            s_Local.tm_year + 1900, s_Local.tm_mon + 1, s_Local.tm_mday,
            s_Local.tm_hour, s_Local.tm_min, s_Local.tm_sec,
            static_cast<int>(s_Ms.count())
        );
        return s_Buffer;
    }

    void Write(const char* p_Level, const std::string& p_Message) {
        std::lock_guard s_Lock(s_LogMutex);

        if (!s_LogPathInitialized) {
            s_LogPath = ResolveLogPath();
            s_LogPathInitialized = true;
        }

        std::ios::openmode s_Mode = std::ios::out | std::ios::binary | std::ios::app;
        if (s_TruncateNextWrite) {
            s_Mode = std::ios::out | std::ios::binary | std::ios::trunc;
            s_TruncateNextWrite = false;
        }

        std::ofstream s_File(s_LogPath, s_Mode);
        if (!s_File) {
            return;
        }

        s_File << Timestamp() << " [" << p_Level << "] " << p_Message << "\r\n";
        s_File.flush();
    }
}

namespace McpLog {
    void Reset() {
        std::lock_guard s_Lock(s_LogMutex);
        if (!s_LogPathInitialized) {
            s_LogPath = ResolveLogPath();
            s_LogPathInitialized = true;
        }
        s_TruncateNextWrite = true;
    }

    void Info(const std::string& p_Message) {
        Write("INFO", p_Message);
    }

    void Warn(const std::string& p_Message) {
        Write("WARN", p_Message);
    }

    void Error(const std::string& p_Message) {
        Write("ERROR", p_Message);
    }

    const std::filesystem::path& Path() {
        std::lock_guard s_Lock(s_LogMutex);
        if (!s_LogPathInitialized) {
            s_LogPath = ResolveLogPath();
            s_LogPathInitialized = true;
        }
        return s_LogPath;
    }
}
