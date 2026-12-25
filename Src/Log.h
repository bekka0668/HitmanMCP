#pragma once

#include <filesystem>
#include <sstream>
#include <string>

namespace McpLog {
    // Truncates and opens a fresh log file in <Game>/Retail/mods/HitmanMCP.log.
    void Reset();

    void Info(const std::string& p_Message);
    void Warn(const std::string& p_Message);
    void Error(const std::string& p_Message);

    const std::filesystem::path& Path();

    template <typename... Args>
    std::string Concat(const Args&... p_Args) {
        std::ostringstream s_Stream;
        (s_Stream << ... << p_Args);
        return s_Stream.str();
    }
}
