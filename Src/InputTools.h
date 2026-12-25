#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

struct HWND__;
using HWND = HWND__*;

namespace InputTools {
    // Releases any auto-held keys/mouse buttons whose hold time elapsed, and (if the
    // game is no longer in the foreground) releases every key/button we are holding.
    void Tick(uint64_t p_NowMs);

    // Releases every keyboard key and mouse button tracked by this module.
    void ReleaseAll();

    // True if any keyboard key or mouse button injected by this module is currently held down.
    bool AnyInputHeld();

    // True if the mod is allowed to bring the game window to the foreground automatically
    // when injecting input. Disabled by default (ini: [general] steal_focus = true enables).
    void SetStealFocus(bool p_Enable);
    bool StealFocusEnabled();

    // Brings the HITMAN window to the foreground (explicit user/agent request via focus_game).
    bool ForceForeground();

    // Ensures the game is in front before injecting input. When p_Activate is true it only
    // activates the window if StealFocusEnabled(); otherwise it just reports whether the
    // game is in the foreground. Returns true if the game is in the foreground.
    bool EnsureForeground(bool p_Activate = true);

    // Structured result used by input tools when the game is not in the foreground and
    // focus stealing is disabled.
    nlohmann::json NotForegroundResult(const nlohmann::json& p_Extra = nlohmann::json::object());

    HWND GetGameWindow();
    bool IsGameForeground();
    bool GetClientRectPx(int& p_X, int& p_Y, int& p_Width, int& p_Height);

    bool InjectKey(const std::string& p_Key, bool p_Down);
    bool InjectKeyTap(const std::string& p_Key, uint64_t p_HoldMs, bool p_WaitForRelease = true);
    void InjectMouseMoveRelative(int p_Dx, int p_Dy);
    bool InjectMouseAbsolute(int p_ClientX, int p_ClientY);
    bool InjectMouseButton(const std::string& p_Button, bool p_Down);
    bool InjectMouseWheel(int p_Delta);
    bool InjectText(const std::string& p_Text);

    nlohmann::json ListTools();
    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, nlohmann::json& p_Result);
}
