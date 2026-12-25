#include "InputTools.h"

#include "Log.h"
#include "ToolArgs.h"

#include <Globals.h>
#include <Glacier/ZApplicationEngineWin32.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>

namespace {
    using Clock = uint64_t;

    std::array<bool, 256> g_KeyDown{};
    std::array<Clock, 256> g_KeyReleaseAt{};
    std::array<bool, 5> g_MouseDown{};
    std::array<Clock, 5> g_MouseReleaseAt{};
    bool g_StealFocus = false;

    Clock NowMs() {
        return GetTickCount64();
    }

    bool IsExtendedKey(const int p_Vk) {
        switch (p_Vk) {
            case VK_INSERT:
            case VK_DELETE:
            case VK_HOME:
            case VK_END:
            case VK_PRIOR:
            case VK_NEXT:
            case VK_LEFT:
            case VK_RIGHT:
            case VK_UP:
            case VK_DOWN:
            case VK_RCONTROL:
            case VK_RMENU:
            case VK_NUMLOCK:
            case VK_SNAPSHOT:
            case VK_DIVIDE:
            case VK_APPS:
                return true;
            default:
                return false;
        }
    }

    std::string Lower(std::string p_Value) {
        std::transform(
            p_Value.begin(), p_Value.end(), p_Value.begin(),
            [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); }
        );
        return p_Value;
    }

    std::string Trim(std::string p_Value) {
        const auto s_NotSpace = [](const unsigned char p_Char) { return !std::isspace(p_Char); };
        p_Value.erase(p_Value.begin(), std::find_if(p_Value.begin(), p_Value.end(), s_NotSpace));
        p_Value.erase(std::find_if(p_Value.rbegin(), p_Value.rend(), s_NotSpace).base(), p_Value.end());
        return p_Value;
    }

    std::optional<int> ParseKey(const std::string& p_Key) {
        const std::string s_Key = Lower(Trim(p_Key));
        if (s_Key.empty()) {
            return std::nullopt;
        }

        static const std::pair<const char*, int> s_Names[] = {
            { "space", VK_SPACE }, { "spacebar", VK_SPACE }, { "enter", VK_RETURN }, { "return", VK_RETURN },
            { "esc", VK_ESCAPE }, { "escape", VK_ESCAPE }, { "tab", VK_TAB }, { "backspace", VK_BACK },
            { "delete", VK_DELETE }, { "del", VK_DELETE }, { "insert", VK_INSERT }, { "ins", VK_INSERT },
            { "home", VK_HOME }, { "end", VK_END }, { "pageup", VK_PRIOR }, { "pgup", VK_PRIOR },
            { "pagedown", VK_NEXT }, { "pgdn", VK_NEXT }, { "up", VK_UP }, { "arrowup", VK_UP },
            { "down", VK_DOWN }, { "arrowdown", VK_DOWN }, { "left", VK_LEFT }, { "arrowleft", VK_LEFT },
            { "right", VK_RIGHT }, { "arrowright", VK_RIGHT }, { "shift", VK_LSHIFT }, { "lshift", VK_LSHIFT },
            { "rshift", VK_RSHIFT }, { "ctrl", VK_LCONTROL }, { "control", VK_LCONTROL },
            { "lctrl", VK_LCONTROL }, { "rctrl", VK_RCONTROL }, { "alt", VK_LMENU }, { "lalt", VK_LMENU },
            { "ralt", VK_RMENU }, { "capslock", VK_CAPITAL }, { "numlock", VK_NUMLOCK },
            { "scrolllock", VK_SCROLL }, { "printscreen", VK_SNAPSHOT }, { "prtsc", VK_SNAPSHOT },
            { "pause", VK_PAUSE }, { "minus", VK_OEM_MINUS }, { "-", VK_OEM_MINUS },
            { "equals", VK_OEM_PLUS }, { "=", VK_OEM_PLUS }, { "plus", VK_OEM_PLUS },
            { "comma", VK_OEM_COMMA }, { ",", VK_OEM_COMMA }, { "period", VK_OEM_PERIOD },
            { ".", VK_OEM_PERIOD }, { "slash", VK_OEM_2 }, { "/", VK_OEM_2 }, { "backslash", VK_OEM_5 },
            { "\\", VK_OEM_5 }, { "semicolon", VK_OEM_1 }, { ";", VK_OEM_1 }, { "apostrophe", VK_OEM_7 },
            { "'", VK_OEM_7 }, { "grave", VK_OEM_3 }, { "`", VK_OEM_3 }, { "leftbracket", VK_OEM_4 },
            { "[", VK_OEM_4 }, { "rightbracket", VK_OEM_6 }, { "]", VK_OEM_6 },
            { "numpad0", VK_NUMPAD0 }, { "numpad1", VK_NUMPAD1 }, { "numpad2", VK_NUMPAD2 },
            { "numpad3", VK_NUMPAD3 }, { "numpad4", VK_NUMPAD4 }, { "numpad5", VK_NUMPAD5 },
            { "numpad6", VK_NUMPAD6 }, { "numpad7", VK_NUMPAD7 }, { "numpad8", VK_NUMPAD8 },
            { "numpad9", VK_NUMPAD9 }, { "numpadmultiply", VK_MULTIPLY }, { "numpadadd", VK_ADD },
            { "numpadsubtract", VK_SUBTRACT }, { "numpaddecimal", VK_DECIMAL }, { "numpaddivide", VK_DIVIDE },
            { "apps", VK_APPS },
        };
        for (const auto& [s_Name, s_Vk] : s_Names) {
            if (s_Key == s_Name) {
                return s_Vk;
            }
        }

        if (s_Key.size() >= 2 && s_Key[0] == 'f' && std::isdigit(static_cast<unsigned char>(s_Key[1]))) {
            const int s_Number = std::atoi(s_Key.c_str() + 1);
            if (s_Number >= 1 && s_Number <= 24) {
                return VK_F1 + (s_Number - 1);
            }
        }

        if (s_Key.size() == 1) {
            const unsigned char s_Char = static_cast<unsigned char>(s_Key[0]);
            if (s_Char >= 'a' && s_Char <= 'z') {
                return std::toupper(s_Char);
            }
            if (s_Char >= '0' && s_Char <= '9') {
                return s_Char;
            }
            const SHORT s_Scan = VkKeyScanW(static_cast<wchar_t>(s_Char));
            if (s_Scan != -1) {
                return s_Scan & 0xFF;
            }
        }

        return std::nullopt;
    }

    struct MouseButtonInfo {
        const char* m_Name;
        int m_Index;
        DWORD m_DownFlag;
        DWORD m_UpFlag;
        DWORD m_Data;
    };

    std::optional<MouseButtonInfo> ParseButton(const std::string& p_Button) {
        const std::string s_Button = Lower(Trim(p_Button));
        if (s_Button == "left" || s_Button == "lmb") {
            return MouseButtonInfo{ "left", 0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0 };
        }
        if (s_Button == "right" || s_Button == "rmb") {
            return MouseButtonInfo{ "right", 1, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0 };
        }
        if (s_Button == "middle" || s_Button == "mmb") {
            return MouseButtonInfo{ "middle", 2, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0 };
        }
        if (s_Button == "x1" || s_Button == "back" || s_Button == "mouse4") {
            return MouseButtonInfo{ "x1", 3, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON1 };
        }
        if (s_Button == "x2" || s_Button == "forward" || s_Button == "mouse5") {
            return MouseButtonInfo{ "x2", 4, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON2 };
        }
        return std::nullopt;
    }

    void SendKeyboardInput(const int p_Vk, const bool p_Down) {
        // Never send keyboard input to whatever other app has focus. Input injection only
        // works while HITMAN is the foreground window.
        if (!InputTools::IsGameForeground()) {
            return;
        }
        const WORD s_Scan = static_cast<WORD>(MapVirtualKeyW(static_cast<UINT>(p_Vk), MAPVK_VK_TO_VSC));
        INPUT s_Input{};
        s_Input.type = INPUT_KEYBOARD;
        s_Input.ki.wVk = static_cast<WORD>(p_Vk);
        s_Input.ki.wScan = s_Scan;
        s_Input.ki.dwFlags = (IsExtendedKey(p_Vk) ? KEYEVENTF_EXTENDEDKEY : 0) | (p_Down ? 0 : KEYEVENTF_KEYUP);
        if (SendInput(1, &s_Input, sizeof(INPUT)) == 0) {
            keybd_event(static_cast<BYTE>(p_Vk), static_cast<BYTE>(s_Scan), s_Input.ki.dwFlags, 0);
        }
    }

    void SendMouseInput(const DWORD p_Flags, const int p_Dx, const int p_Dy, const DWORD p_Data) {
        if (!InputTools::IsGameForeground()) {
            return;
        }
        INPUT s_Input{};
        s_Input.type = INPUT_MOUSE;
        s_Input.mi.dx = p_Dx;
        s_Input.mi.dy = p_Dy;
        s_Input.mi.mouseData = p_Data;
        s_Input.mi.dwFlags = p_Flags;
        if (SendInput(1, &s_Input, sizeof(INPUT)) == 0) {
            mouse_event(p_Flags, static_cast<DWORD>(p_Dx), static_cast<DWORD>(p_Dy), static_cast<DWORD>(p_Data), 0);
        }
    }

    struct FindWindowData {
        DWORD m_ProcessId = 0;
        HWND m_Result = nullptr;
    };

    BOOL CALLBACK FindGameWindowProc(HWND p_Hwnd, LPARAM p_LParam) {
        auto* s_Data = reinterpret_cast<FindWindowData*>(p_LParam);
        DWORD s_ProcessId = 0;
        GetWindowThreadProcessId(p_Hwnd, &s_ProcessId);
        if (s_ProcessId != s_Data->m_ProcessId || !IsWindowVisible(p_Hwnd)) {
            return TRUE;
        }
        wchar_t s_Title[256]{};
        GetWindowTextW(p_Hwnd, s_Title, static_cast<int>(std::size(s_Title)));
        if (std::wcsstr(s_Title, L"HITMAN") == nullptr) {
            return TRUE;
        }
        s_Data->m_Result = p_Hwnd;
        return FALSE;
    }

    HWND ResolveGameWindow() {
        HWND s_Result = nullptr;
        if (Globals::ApplicationEngineWin32 != nullptr) {
            ZApplicationEngineWin32* s_App = *Globals::ApplicationEngineWin32;
            if (s_App != nullptr && s_App->m_Hwnd != nullptr && IsWindow(s_App->m_Hwnd)) {
                s_Result = s_App->m_Hwnd;
            }
        }
        if (s_Result == nullptr) {
            FindWindowData s_Data;
            s_Data.m_ProcessId = GetCurrentProcessId();
            EnumWindows(FindGameWindowProc, reinterpret_cast<LPARAM>(&s_Data));
            s_Result = s_Data.m_Result;
        }
        if (s_Result == nullptr) {
            s_Result = GetActiveWindow();
        }
        if (s_Result == nullptr) {
            s_Result = GetForegroundWindow();
        }
        return s_Result;
    }

    bool AnyInputTracked() {
        for (const bool s_Down : g_KeyDown) {
            if (s_Down) {
                return true;
            }
        }
        for (const bool s_Down : g_MouseDown) {
            if (s_Down) {
                return true;
            }
        }
        return false;
    }

    nlohmann::json InputStateJson() {
        nlohmann::json s_Held = nlohmann::json::array();
        for (int s_Vk = 1; s_Vk < 255; ++s_Vk) {
            if (g_KeyDown[s_Vk]) {
                s_Held.push_back(s_Vk);
            }
        }
        nlohmann::json s_MouseHeld = nlohmann::json::array();
        static const char* s_ButtonNames[] = { "left", "right", "middle", "x1", "x2" };
        for (int s_Index = 0; s_Index < 5; ++s_Index) {
            if (g_MouseDown[s_Index]) {
                s_MouseHeld.push_back(s_ButtonNames[s_Index]);
            }
        }

        int s_X = 0, s_Y = 0, s_Width = 0, s_Height = 0;
        const bool s_HasRect = InputTools::GetClientRectPx(s_X, s_Y, s_Width, s_Height);
        POINT s_Cursor{};
        GetCursorPos(&s_Cursor);

        return nlohmann::json{
            { "ok", true },
            { "game_foreground", InputTools::IsGameForeground() },
            { "foreground_window", reinterpret_cast<uintptr_t>(GetForegroundWindow()) },
            { "game_window", reinterpret_cast<uintptr_t>(InputTools::GetGameWindow()) },
            { "client_rect", { { "x", s_X }, { "y", s_Y }, { "w", s_Width }, { "h", s_Height } } },
            { "client_rect_valid", s_HasRect },
            { "cursor_screen", { { "x", s_Cursor.x }, { "y", s_Cursor.y } } },
            { "cursor_client", { { "x", s_Cursor.x - s_X }, { "y", s_Cursor.y - s_Y } } },
            { "held_keys_vk", s_Held },
            { "held_mouse_buttons", s_MouseHeld },
            { "steal_focus", g_StealFocus }
        };
    }
}

namespace InputTools {
    HWND GetGameWindow() {
        return ResolveGameWindow();
    }

    bool IsGameForeground() {
        HWND s_Game = ResolveGameWindow();
        if (s_Game == nullptr) {
            return false;
        }
        HWND s_Foreground = GetForegroundWindow();
        if (s_Foreground == nullptr) {
            return false;
        }
        return GetAncestor(s_Foreground, GA_ROOT) == GetAncestor(s_Game, GA_ROOT);
    }

    bool GetClientRectPx(int& p_X, int& p_Y, int& p_Width, int& p_Height) {
        HWND s_Game = ResolveGameWindow();
        if (s_Game == nullptr) {
            return false;
        }
        RECT s_Rect{};
        if (!GetClientRect(s_Game, &s_Rect)) {
            return false;
        }
        POINT s_Origin{ 0, 0 };
        if (!ClientToScreen(s_Game, &s_Origin)) {
            return false;
        }
        p_X = s_Origin.x;
        p_Y = s_Origin.y;
        p_Width = s_Rect.right - s_Rect.left;
        p_Height = s_Rect.bottom - s_Rect.top;
        return p_Width > 0 && p_Height > 0;
    }

    namespace {
        bool ActivateGameWindow() {
            HWND s_Game = ResolveGameWindow();
            if (s_Game == nullptr) {
                return false;
            }
            if (IsGameForeground()) {
                return true;
            }

            if (IsIconic(s_Game)) {
                ShowWindow(s_Game, SW_RESTORE);
            }
            const HWND s_Foreground = GetForegroundWindow();
            const DWORD s_ForegroundThread = s_Foreground ? GetWindowThreadProcessId(s_Foreground, nullptr) : 0;
            const DWORD s_GameThread = GetWindowThreadProcessId(s_Game, nullptr);
            const DWORD s_CurrentThread = GetCurrentThreadId();

            const bool s_AttachForeground = s_ForegroundThread != 0 && s_ForegroundThread != s_CurrentThread &&
                AttachThreadInput(s_CurrentThread, s_ForegroundThread, TRUE) != FALSE;
            const bool s_AttachGame = s_GameThread != 0 && s_GameThread != s_CurrentThread &&
                AttachThreadInput(s_CurrentThread, s_GameThread, TRUE) != FALSE;

            SetWindowPos(s_Game, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetWindowPos(s_Game, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            BringWindowToTop(s_Game);
            SetForegroundWindow(s_Game);
            SetActiveWindow(s_Game);
            SetFocus(s_Game);
            SwitchToThisWindow(s_Game, TRUE);

            if (s_AttachGame) {
                AttachThreadInput(s_CurrentThread, s_GameThread, FALSE);
            }
            if (s_AttachForeground) {
                AttachThreadInput(s_CurrentThread, s_ForegroundThread, FALSE);
            }
            return IsGameForeground();
        }
    }

    void SetStealFocus(const bool p_Enable) {
        g_StealFocus = p_Enable;
    }

    bool StealFocusEnabled() {
        return g_StealFocus;
    }

    bool ForceForeground() {
        return ActivateGameWindow();
    }

    nlohmann::json NotForegroundResult(const nlohmann::json& p_Extra) {
        nlohmann::json s_Result = p_Extra.is_object() ? p_Extra : nlohmann::json::object();
        s_Result["ok"] = false;
        s_Result["error"] = "not_foreground";
        s_Result["game_foreground"] = false;
        s_Result["hint"] = "The HITMAN window is not in the foreground, so the input was not sent (to avoid typing into another app). "
            "Call focus_game to bring the game to the front if that is okay for the user, focus the game window yourself, "
            "or set steal_focus = true in hitmanmcp.ini to let tools focus the game automatically.";
        return s_Result;
    }

    bool EnsureForeground(const bool p_Activate) {
        if (IsGameForeground()) {
            return true;
        }
        // Focus stealing is opt-in (ini: steal_focus). By default the mod never yanks the
        // game to the foreground; callers get a not_foreground error / focus_game tool instead.
        if (!p_Activate || !g_StealFocus) {
            return false;
        }
        return ActivateGameWindow();
    }

    bool InjectKey(const std::string& p_Key, const bool p_Down) {
        const auto s_Vk = ParseKey(p_Key);
        if (!s_Vk) {
            return false;
        }
        const int s_Code = *s_Vk;
        if (p_Down) {
            if (!IsGameForeground()) {
                return false;
            }
            if (g_KeyDown[s_Code]) {
                return true;
            }
            g_KeyDown[s_Code] = true;
            g_KeyReleaseAt[s_Code] = 0;
            SendKeyboardInput(s_Code, true);
        }
        else {
            g_KeyReleaseAt[s_Code] = 0;
            if (g_KeyDown[s_Code]) {
                g_KeyDown[s_Code] = false;
                SendKeyboardInput(s_Code, false);
            }
        }
        return true;
    }

    bool InjectKeyTap(const std::string& p_Key, const uint64_t p_HoldMs, const bool p_WaitForRelease) {
        const auto s_Vk = ParseKey(p_Key);
        if (!s_Vk) {
            return false;
        }
        const int s_Code = *s_Vk;
        if (!IsGameForeground()) {
            return false;
        }
        if (!g_KeyDown[s_Code]) {
            g_KeyDown[s_Code] = true;
            SendKeyboardInput(s_Code, true);
        }
        if (!p_WaitForRelease) {
            g_KeyDown[s_Code] = false;
            g_KeyReleaseAt[s_Code] = 0;
            SendKeyboardInput(s_Code, false);
            return true;
        }
        g_KeyReleaseAt[s_Code] = NowMs() + (std::max)(uint64_t{ 1 }, p_HoldMs);
        return true;
    }

    void InjectMouseMoveRelative(const int p_Dx, const int p_Dy) {
        if (p_Dx == 0 && p_Dy == 0) {
            return;
        }
        SendMouseInput(MOUSEEVENTF_MOVE, p_Dx, p_Dy, 0);
    }

    bool InjectMouseAbsolute(const int p_ClientX, const int p_ClientY) {
        if (!IsGameForeground()) {
            return false;
        }
        int s_Left = 0, s_Top = 0, s_Width = 0, s_Height = 0;
        if (!GetClientRectPx(s_Left, s_Top, s_Width, s_Height)) {
            return false;
        }
        const int s_X = s_Left + (std::max)(0, (std::min)(s_Width - 1, p_ClientX));
        const int s_Y = s_Top + (std::max)(0, (std::min)(s_Height - 1, p_ClientY));
        const int s_VirtualX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int s_VirtualY = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int s_VirtualW = (std::max)(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int s_VirtualH = (std::max)(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
        const int s_NormX = static_cast<int>(std::lround((static_cast<double>(s_X - s_VirtualX) * 65535.0) / (s_VirtualW - 1)));
        const int s_NormY = static_cast<int>(std::lround((static_cast<double>(s_Y - s_VirtualY) * 65535.0) / (s_VirtualH - 1)));
        SetCursorPos(s_X, s_Y);
        SendMouseInput(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, s_NormX, s_NormY, 0);
        return true;
    }

    bool InjectMouseButton(const std::string& p_Button, const bool p_Down) {
        const auto s_Info = ParseButton(p_Button);
        if (!s_Info) {
            return false;
        }
        if (p_Down) {
            if (!IsGameForeground()) {
                return false;
            }
            if (g_MouseDown[s_Info->m_Index]) {
                return true;
            }
            g_MouseDown[s_Info->m_Index] = true;
            g_MouseReleaseAt[s_Info->m_Index] = 0;
            SendMouseInput(s_Info->m_DownFlag, 0, 0, s_Info->m_Data);
        }
        else {
            g_MouseReleaseAt[s_Info->m_Index] = 0;
            if (g_MouseDown[s_Info->m_Index]) {
                g_MouseDown[s_Info->m_Index] = false;
                SendMouseInput(s_Info->m_UpFlag, 0, 0, s_Info->m_Data);
            }
        }
        return true;
    }

    bool InjectMouseWheel(const int p_Delta) {
        if (!IsGameForeground()) {
            return false;
        }
        SendMouseInput(MOUSEEVENTF_WHEEL, 0, 0, static_cast<DWORD>(static_cast<LONG>(p_Delta)));
        return true;
    }

    bool InjectText(const std::string& p_Text) {
        if (!IsGameForeground()) {
            return false;
        }
        const int s_Count = MultiByteToWideChar(CP_UTF8, 0, p_Text.c_str(), static_cast<int>(p_Text.size()), nullptr, 0);
        if (s_Count <= 0) {
            return false;
        }
        std::wstring s_Wide(static_cast<size_t>(s_Count), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, p_Text.c_str(), static_cast<int>(p_Text.size()), s_Wide.data(), s_Count);
        for (const wchar_t s_Char : s_Wide) {
            INPUT s_Inputs[2]{};
            s_Inputs[0].type = INPUT_KEYBOARD;
            s_Inputs[0].ki.wScan = s_Char;
            s_Inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
            s_Inputs[1] = s_Inputs[0];
            s_Inputs[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            SendInput(2, s_Inputs, sizeof(INPUT));
        }
        return true;
    }

    void ReleaseAll() {
        for (int s_Vk = 1; s_Vk < 255; ++s_Vk) {
            g_KeyReleaseAt[s_Vk] = 0;
            if (g_KeyDown[s_Vk]) {
                g_KeyDown[s_Vk] = false;
                SendKeyboardInput(s_Vk, false);
            }
        }
        static const MouseButtonInfo s_Buttons[] = {
            { "left", 0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0 },
            { "right", 1, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0 },
            { "middle", 2, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0 },
            { "x1", 3, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON1 },
            { "x2", 4, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON2 },
        };
        for (const auto& s_Button : s_Buttons) {
            g_MouseReleaseAt[s_Button.m_Index] = 0;
            if (g_MouseDown[s_Button.m_Index]) {
                g_MouseDown[s_Button.m_Index] = false;
                SendMouseInput(s_Button.m_UpFlag, 0, 0, s_Button.m_Data);
            }
        }
    }

    bool AnyInputHeld() {
        return AnyInputTracked();
    }

    void Tick(const uint64_t p_NowMs) {
        if (AnyInputTracked() && !IsGameForeground()) {
            ReleaseAll();
            return;
        }
        for (int s_Vk = 1; s_Vk < 255; ++s_Vk) {
            if (g_KeyDown[s_Vk] && g_KeyReleaseAt[s_Vk] != 0 && p_NowMs >= g_KeyReleaseAt[s_Vk]) {
                g_KeyReleaseAt[s_Vk] = 0;
                g_KeyDown[s_Vk] = false;
                SendKeyboardInput(s_Vk, false);
            }
        }
        for (int s_Index = 0; s_Index < 5; ++s_Index) {
            if (g_MouseDown[s_Index] && g_MouseReleaseAt[s_Index] != 0 && p_NowMs >= g_MouseReleaseAt[s_Index]) {
                g_MouseReleaseAt[s_Index] = 0;
                g_MouseDown[s_Index] = false;
                switch (s_Index) {
                    case 0: SendMouseInput(MOUSEEVENTF_LEFTUP, 0, 0, 0); break;
                    case 1: SendMouseInput(MOUSEEVENTF_RIGHTUP, 0, 0, 0); break;
                    case 2: SendMouseInput(MOUSEEVENTF_MIDDLEUP, 0, 0, 0); break;
                    case 3: SendMouseInput(MOUSEEVENTF_XUP, 0, 0, XBUTTON1); break;
                    case 4: SendMouseInput(MOUSEEVENTF_XUP, 0, 0, XBUTTON2); break;
                    default: break;
                }
            }
        }
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Args, nlohmann::json& p_Result) {
        if (p_Name == "press_key") {
            const std::string s_Key = ToolArgs::String(p_Args, "key", true);
            const int64_t s_Hold = ToolArgs::ClampedInt(p_Args, "hold_ms", 80, 0, 10000);
            if (!ParseKey(s_Key)) {
                throw ToolArgs::Error("Unknown key name: '" + s_Key + "'.");
            }
            const bool s_Foreground = EnsureForeground();
            if (!s_Foreground) {
                p_Result = NotForegroundResult({ { "key", s_Key }, { "action", "press" }, { "hold_ms", s_Hold } });
                return true;
            }
            const bool s_Sent = InjectKeyTap(s_Key, static_cast<uint64_t>(s_Hold), true);
            p_Result = {
                { "ok", s_Sent }, { "key", s_Key }, { "action", "press" }, { "hold_ms", s_Hold },
                { "game_foreground", s_Foreground }
            };
            return true;
        }
        if (p_Name == "key_down") {
            const std::string s_Key = ToolArgs::String(p_Args, "key", true);
            if (!ParseKey(s_Key)) {
                throw ToolArgs::Error("Unknown key name: '" + s_Key + "'.");
            }
            const bool s_Foreground = EnsureForeground();
            if (!s_Foreground) {
                p_Result = NotForegroundResult({ { "key", s_Key }, { "action", "down" } });
                return true;
            }
            const bool s_Sent = InjectKey(s_Key, true);
            p_Result = {
                { "ok", s_Sent }, { "key", s_Key }, { "action", "down" },
                { "game_foreground", s_Foreground }
            };
            return true;
        }
        if (p_Name == "key_up") {
            const std::string s_Key = ToolArgs::String(p_Args, "key", true);
            if (!ParseKey(s_Key)) {
                throw ToolArgs::Error("Unknown key name: '" + s_Key + "'.");
            }
            // key_up always clears our internal held state; the Windows key-up event is only
            // sent while the game is in the foreground.
            const bool s_Sent = InjectKey(s_Key, false);
            p_Result = { { "ok", s_Sent }, { "key", s_Key }, { "action", "up" }, { "game_foreground", IsGameForeground() } };
            return true;
        }
        if (p_Name == "move_mouse") {
            const bool s_Foreground = EnsureForeground();
            if (!s_Foreground) {
                nlohmann::json s_Extra;
                if (ToolArgs::Has(p_Args, "x") || ToolArgs::Has(p_Args, "y")) {
                    s_Extra = { { "mode", "absolute_client" }, { "x", ToolArgs::Number(p_Args, "x", false, 0.0) }, { "y", ToolArgs::Number(p_Args, "y", false, 0.0) } };
                }
                else {
                    s_Extra = { { "mode", "relative" }, { "dx", ToolArgs::Number(p_Args, "dx", false, 0.0) }, { "dy", ToolArgs::Number(p_Args, "dy", false, 0.0) } };
                }
                p_Result = NotForegroundResult(s_Extra);
                return true;
            }
            if (ToolArgs::Has(p_Args, "x") || ToolArgs::Has(p_Args, "y")) {
                const double s_X = ToolArgs::Number(p_Args, "x", false, 0.0);
                const double s_Y = ToolArgs::Number(p_Args, "y", false, 0.0);
                const bool s_Sent = InjectMouseAbsolute(static_cast<int>(std::lround(s_X)), static_cast<int>(std::lround(s_Y)));
                p_Result = {
                    { "ok", s_Sent }, { "mode", "absolute_client" }, { "x", s_X }, { "y", s_Y },
                    { "game_foreground", s_Foreground }
                };
            }
            else {
                const double s_Dx = ToolArgs::Number(p_Args, "dx", false, 0.0);
                const double s_Dy = ToolArgs::Number(p_Args, "dy", false, 0.0);
                InjectMouseMoveRelative(static_cast<int>(std::lround(s_Dx)), static_cast<int>(std::lround(s_Dy)));
                p_Result = {
                    { "ok", true }, { "mode", "relative" }, { "dx", s_Dx }, { "dy", s_Dy },
                    { "game_foreground", s_Foreground }
                };
            }
            return true;
        }
        if (p_Name == "mouse_button") {
            const std::string s_Button = ToolArgs::String(p_Args, "button", false, "left");
            const std::string s_Action = ToolArgs::String(p_Args, "action", false, "click");
            if (!ParseButton(s_Button)) {
                throw ToolArgs::Error("Unknown mouse button: '" + s_Button + "'. Use left, right, middle, x1, or x2.");
            }
            const bool s_Foreground = EnsureForeground();
            if (s_Action != "up" && !s_Foreground) {
                nlohmann::json s_Extra = { { "button", s_Button }, { "action", s_Action } };
                if (ToolArgs::Has(p_Args, "x") && ToolArgs::Has(p_Args, "y")) {
                    s_Extra["x"] = ToolArgs::Number(p_Args, "x", true);
                    s_Extra["y"] = ToolArgs::Number(p_Args, "y", true);
                }
                p_Result = NotForegroundResult(s_Extra);
                return true;
            }
            if (ToolArgs::Has(p_Args, "x") && ToolArgs::Has(p_Args, "y")) {
                InjectMouseAbsolute(
                    static_cast<int>(std::lround(ToolArgs::Number(p_Args, "x", true))),
                    static_cast<int>(std::lround(ToolArgs::Number(p_Args, "y", true)))
                );
            }
            if (s_Action == "down") {
                p_Result = { { "ok", InjectMouseButton(s_Button, true) }, { "button", s_Button }, { "action", "down" }, { "game_foreground", s_Foreground } };
            }
            else if (s_Action == "up") {
                p_Result = { { "ok", InjectMouseButton(s_Button, false) }, { "button", s_Button }, { "action", "up" } };
            }
            else if (s_Action == "click") {
                const int64_t s_Hold = ToolArgs::ClampedInt(p_Args, "hold_ms", 80, 0, 10000);
                InjectMouseButton(s_Button, true);
                p_Result = { { "ok", true }, { "button", s_Button }, { "action", "click" }, { "hold_ms", s_Hold }, { "game_foreground", s_Foreground } };
                if (s_Hold <= 0) {
                    InjectMouseButton(s_Button, false);
                }
                else {
                    const auto s_Info = ParseButton(s_Button);
                    g_MouseReleaseAt[s_Info->m_Index] = NowMs() + static_cast<uint64_t>(s_Hold);
                }
            }
            else {
                throw ToolArgs::Error("Argument 'action' must be one of: click, down, up.");
            }
            return true;
        }
        if (p_Name == "mouse_wheel") {
            const int s_Delta = static_cast<int>(ToolArgs::ClampedInt(p_Args, "delta", 120, -12000, 12000));
            const bool s_Foreground = EnsureForeground();
            if (!s_Foreground) {
                p_Result = NotForegroundResult({ { "delta", s_Delta } });
                return true;
            }
            p_Result = { { "ok", InjectMouseWheel(s_Delta) }, { "delta", s_Delta }, { "game_foreground", s_Foreground } };
            return true;
        }
        if (p_Name == "type_text") {
            const std::string s_Text = ToolArgs::String(p_Args, "text", true);
            const bool s_Foreground = EnsureForeground();
            if (!s_Foreground) {
                p_Result = NotForegroundResult({ { "length", s_Text.size() } });
                return true;
            }
            p_Result = { { "ok", InjectText(s_Text) }, { "length", s_Text.size() }, { "game_foreground", s_Foreground } };
            return true;
        }
        if (p_Name == "release_input") {
            ReleaseAll();
            p_Result = { { "ok", true }, { "released", "all tracked keys and mouse buttons" } };
            return true;
        }
        if (p_Name == "focus_game") {
            // Explicit focus request always attempts activation (regardless of steal_focus).
            const bool s_Foreground = ForceForeground();
            p_Result = { { "ok", s_Foreground }, { "game_foreground", s_Foreground } };
            if (!s_Foreground) {
                p_Result["hint"] = "Windows refused to bring the game to the foreground. Click the game window once and retry.";
            }
            return true;
        }
        if (p_Name == "get_input_state") {
            p_Result = InputStateJson();
            return true;
        }
        return false;
    }

    nlohmann::json ListTools() {
        return nlohmann::json::parse(R"JSON([
            {
                "name": "press_key",
                "description": "Inject a keyboard tap into the game (Windows SendInput). Default hold is 80 ms; longer holds are released automatically by the per-frame tick. Key names: single characters (W, A, S, D, E, F, G, R, 1-9, etc.), shift/lshift/rshift, ctrl/lctrl/rctrl, alt/lalt/ralt, space, enter, esc, tab, backspace, delete, up/down/left/right, pageup, pagedown, home, end, insert, f1-f24, mouse names are separate. Input is only sent while the HITMAN window is in the foreground; focus stealing is disabled by default, so if the game is not focused the result is {ok:false, error:'not_foreground'} - call focus_game (if allowed) or set steal_focus=true in hitmanmcp.ini. Default HITMAN controls: WASD move, Shift run, Ctrl instinct, C crouch, E interact/use, F melee/subdue, G take disguise (hold), R reload, Tab inventory, RMB aim, LMB shoot/fire.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "key": { "type": "string", "description": "Key name, e.g. 'E', 'space', 'enter', 'shift', 'f5'." },
                        "hold_ms": { "type": "integer", "minimum": 0, "maximum": 10000, "description": "How long to hold the key in milliseconds. Default 80." }
                    },
                    "required": [ "key" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "key_down",
                "description": "Hold a keyboard key down until key_up or release_input. Only works while the HITMAN window is in the foreground (otherwise {ok:false, error:'not_foreground'}). The key is auto-released if the game loses foreground focus.",
                "inputSchema": {
                    "type": "object",
                    "properties": { "key": { "type": "string" } },
                    "required": [ "key" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "key_up",
                "description": "Release a keyboard key previously held with key_down.",
                "inputSchema": {
                    "type": "object",
                    "properties": { "key": { "type": "string" } },
                    "required": [ "key" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "move_mouse",
                "description": "Inject mouse movement. With dx/dy, sends relative movement (used for camera/look); with x/y, moves the cursor to an absolute client-area pixel (top-left origin). Only works while the HITMAN window is in the foreground (otherwise {ok:false, error:'not_foreground'}).",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "dx": { "type": "number", "description": "Relative horizontal movement in mouse counts (positive = right)." },
                        "dy": { "type": "number", "description": "Relative vertical movement in mouse counts (positive = down)." },
                        "x": { "type": "number", "description": "Absolute client X pixel." },
                        "y": { "type": "number", "description": "Absolute client Y pixel." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "mouse_button",
                "description": "Inject a mouse button click/down/up. Optional x/y first moves the cursor to a client-area pixel. Default left button and click action. Click holds last hold_ms (default 80 ms) and release automatically.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "button": { "type": "string", "enum": [ "left", "right", "middle", "x1", "x2" ], "description": "Default left." },
                        "action": { "type": "string", "enum": [ "click", "down", "up" ], "description": "Default click." },
                        "hold_ms": { "type": "integer", "minimum": 0, "maximum": 10000, "description": "Hold duration for click. Default 80." },
                        "x": { "type": "number", "description": "Optional client X pixel to move to first." },
                        "y": { "type": "number", "description": "Optional client Y pixel to move to first." }
                    },
                    "additionalProperties": false
                }
            },
            {
                "name": "mouse_wheel",
                "description": "Inject a mouse wheel scroll (positive = up/away, one notch = 120).",
                "inputSchema": {
                    "type": "object",
                    "properties": { "delta": { "type": "integer", "minimum": -12000, "maximum": 12000 } },
                    "required": [ "delta" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "type_text",
                "description": "Inject arbitrary Unicode text as keyboard input (for text fields, console, etc.).",
                "inputSchema": {
                    "type": "object",
                    "properties": { "text": { "type": "string" } },
                    "required": [ "text" ],
                    "additionalProperties": false
                }
            },
            {
                "name": "release_input",
                "description": "Release all keyboard keys and mouse buttons currently held by this mod. Use this as an emergency stop for movement or input.",
                "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
            },
            {
                "name": "focus_game",
                "description": "Bring the HITMAN 3 window to the foreground so injected input reaches it. This switches focus away from whatever app the user is using - only call it when the user is okay with that. (Tools do not steal focus automatically unless steal_focus = true in hitmanmcp.ini.)",
                "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
            },
            {
                "name": "get_input_state",
                "description": "Report whether the game window is in the foreground, the client rect, cursor position, and which keys/buttons this mod is holding.",
                "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
            }
        ])JSON");
    }
}
