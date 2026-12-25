#include "ScreenTools.h"

#include "InputTools.h"
#include "Log.h"
#include "ToolArgs.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace {
    using Microsoft::WRL::ComPtr;

    struct ScopedHandle {
        HDC m_Dc = nullptr;
        HBITMAP m_Bitmap = nullptr;
        HGDIOBJ m_Old = nullptr;
        HDC m_Screen = nullptr;

        ~ScopedHandle() {
            if (m_Dc && m_Old) {
                SelectObject(m_Dc, m_Old);
            }
            if (m_Bitmap) {
                DeleteObject(m_Bitmap);
            }
            if (m_Dc) {
                DeleteDC(m_Dc);
            }
            if (m_Screen) {
                ReleaseDC(nullptr, m_Screen);
            }
        }
    };

    std::string Base64Encode(const uint8_t* p_Data, const size_t p_Size) {
        static constexpr char c_Table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string s_Output;
        s_Output.reserve(((p_Size + 2) / 3) * 4);
        size_t s_Index = 0;
        while (s_Index + 3 <= p_Size) {
            const uint32_t s_Value =
                (static_cast<uint32_t>(p_Data[s_Index]) << 16) |
                (static_cast<uint32_t>(p_Data[s_Index + 1]) << 8) |
                static_cast<uint32_t>(p_Data[s_Index + 2]);
            s_Output.push_back(c_Table[(s_Value >> 18) & 0x3F]);
            s_Output.push_back(c_Table[(s_Value >> 12) & 0x3F]);
            s_Output.push_back(c_Table[(s_Value >> 6) & 0x3F]);
            s_Output.push_back(c_Table[s_Value & 0x3F]);
            s_Index += 3;
        }
        if (s_Index < p_Size) {
            const uint32_t s_Remaining = static_cast<uint32_t>(p_Size - s_Index);
            uint32_t s_Value = static_cast<uint32_t>(p_Data[s_Index]) << 16;
            if (s_Remaining == 2) {
                s_Value |= static_cast<uint32_t>(p_Data[s_Index + 1]) << 8;
            }
            s_Output.push_back(c_Table[(s_Value >> 18) & 0x3F]);
            s_Output.push_back(c_Table[(s_Value >> 12) & 0x3F]);
            s_Output.push_back(s_Remaining == 2 ? c_Table[(s_Value >> 6) & 0x3F] : '=');
            s_Output.push_back('=');
        }
        return s_Output;
    }

    std::string Timestamp() {
        const auto s_Now = std::chrono::system_clock::now();
        const auto s_Time = std::chrono::system_clock::to_time_t(s_Now);
        const auto s_Ms = std::chrono::duration_cast<std::chrono::milliseconds>(s_Now.time_since_epoch()) % 1000;
        std::tm s_Local{};
        localtime_s(&s_Local, &s_Time);
        std::ostringstream s_Stream;
        s_Stream << std::put_time(&s_Local, "%Y%m%d_%H%M%S") << '_' << std::setw(3) << std::setfill('0') << s_Ms.count();
        return s_Stream.str();
    }

    std::filesystem::path GetExeDirectory() {
        wchar_t s_Path[MAX_PATH]{};
        const DWORD s_Length = GetModuleFileNameW(nullptr, s_Path, MAX_PATH);
        if (s_Length == 0) {
            return {};
        }
        return std::filesystem::path(std::wstring(s_Path, s_Length)).parent_path();
    }

    std::filesystem::path GetGameRoot() {
        const auto s_ExeDir = GetExeDirectory();
        if (s_ExeDir.empty()) {
            return {};
        }
        if (_wcsicmp(s_ExeDir.filename().c_str(), L"Retail") == 0) {
            return s_ExeDir.parent_path();
        }
        return s_ExeDir;
    }

    std::vector<uint8_t> EncodeImage(
        const std::vector<uint8_t>& p_BgrPixels,
        const uint32_t p_Width,
        const uint32_t p_Height,
        const uint32_t p_Stride,
        const bool p_Jpeg,
        const uint32_t p_Quality,
        std::string& p_Error
    ) {
        const HRESULT s_InitHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool s_ShouldUninit = SUCCEEDED(s_InitHr);

        ComPtr<IWICImagingFactory> s_Factory;
        HRESULT s_Hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s_Factory));
        if (FAILED(s_Hr)) {
            p_Error = "Cannot create WIC imaging factory.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        ComPtr<IStream> s_Stream;
        s_Hr = CreateStreamOnHGlobal(nullptr, TRUE, &s_Stream);
        if (FAILED(s_Hr) || !s_Stream) {
            p_Error = "Cannot create output stream.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        ComPtr<IWICBitmapEncoder> s_Encoder;
        s_Hr = s_Factory->CreateEncoder(p_Jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &s_Encoder);
        if (FAILED(s_Hr) || !s_Encoder) {
            p_Error = "Cannot create WIC encoder.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }
        s_Hr = s_Encoder->Initialize(s_Stream.Get(), WICBitmapEncoderNoCache);
        if (FAILED(s_Hr)) {
            p_Error = "Cannot initialize WIC encoder.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        ComPtr<IWICBitmapFrameEncode> s_Frame;
        ComPtr<IPropertyBag2> s_Props;
        s_Hr = s_Encoder->CreateNewFrame(&s_Frame, &s_Props);
        if (FAILED(s_Hr) || !s_Frame) {
            p_Error = "Cannot create WIC frame.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        if (p_Jpeg && s_Props) {
            PROPBAG2 s_Option{};
            s_Option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT s_Value{};
            VariantInit(&s_Value);
            s_Value.vt = VT_R4;
            s_Value.fltVal = static_cast<float>((std::max)(1u, (std::min)(100u, p_Quality))) / 100.0f;
            s_Props->Write(1, &s_Option, &s_Value);
        }

        s_Hr = s_Frame->Initialize(s_Props.Get());
        if (FAILED(s_Hr)) {
            p_Error = "Cannot initialize WIC frame.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        s_Frame->SetSize(p_Width, p_Height);
        WICPixelFormatGUID s_Format = GUID_WICPixelFormat24bppBGR;
        s_Hr = s_Frame->SetPixelFormat(&s_Format);
        if (FAILED(s_Hr) || s_Format != GUID_WICPixelFormat24bppBGR) {
            p_Error = "WIC encoder did not accept 24bpp BGR pixels.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        s_Hr = s_Frame->WritePixels(p_Height, p_Stride, static_cast<UINT>(p_BgrPixels.size()), const_cast<BYTE*>(p_BgrPixels.data()));
        if (FAILED(s_Hr)) {
            p_Error = "WIC WritePixels failed.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }
        s_Hr = s_Frame->Commit();
        if (FAILED(s_Hr)) {
            p_Error = "WIC frame commit failed.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }
        s_Hr = s_Encoder->Commit();
        if (FAILED(s_Hr)) {
            p_Error = "WIC encoder commit failed.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        STATSTG s_Stat{};
        s_Hr = s_Stream->Stat(&s_Stat, STATFLAG_NONAME);
        if (FAILED(s_Hr) || s_Stat.cbSize.QuadPart == 0 || s_Stat.cbSize.QuadPart > 64ull * 1024ull * 1024ull) {
            p_Error = "Encoded image stream has an unexpected size.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }

        LARGE_INTEGER s_Zero{};
        s_Stream->Seek(s_Zero, STREAM_SEEK_SET, nullptr);
        std::vector<uint8_t> s_Output(static_cast<size_t>(s_Stat.cbSize.QuadPart));
        ULONG s_Read = 0;
        s_Hr = s_Stream->Read(s_Output.data(), static_cast<ULONG>(s_Output.size()), &s_Read);
        if (FAILED(s_Hr) || s_Read != s_Output.size()) {
            p_Error = "Cannot read back encoded image.";
            if (s_ShouldUninit) CoUninitialize();
            return {};
        }
        if (s_ShouldUninit) CoUninitialize();
        return s_Output;
    }
}

namespace ScreenTools {
    McpToolResult TakeScreenshot(const nlohmann::json& p_Arguments) {
        const std::string s_FormatRaw = ToolArgs::String(p_Arguments, "format", false, "png");
        std::string s_Format = s_FormatRaw;
        std::transform(s_Format.begin(), s_Format.end(), s_Format.begin(), [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); });
        if (s_Format == "jpg") s_Format = "jpeg";
        if (s_Format != "png" && s_Format != "jpeg") {
            throw ToolArgs::Error("Argument 'format' must be 'png' or 'jpeg'.");
        }
        const bool s_Jpeg = s_Format == "jpeg";
        const uint32_t s_Quality = static_cast<uint32_t>(ToolArgs::ClampedInt(p_Arguments, "quality", 85, 1, 100));
        const bool s_Inline = ToolArgs::Bool(p_Arguments, "inline", false, true);
        const bool s_Save = ToolArgs::Bool(p_Arguments, "save", false, true);
        const bool s_IncludeCursor = ToolArgs::Bool(p_Arguments, "cursor", false, false);
        // Focus stealing is opt-in: by default capture whatever is on screen in the game's
        // client rectangle without changing focus. activate=true explicitly focuses the game first.
        const bool s_Activate = ToolArgs::Bool(p_Arguments, "activate", false, false);
        if (s_Activate && !InputTools::ForceForeground()) {
            throw ToolArgs::Error("The game window could not be brought to the foreground for the capture. Click the game window once and retry.");
        }
        const bool s_GameForeground = InputTools::IsGameForeground();

        int s_X = 0, s_Y = 0, s_Width = 0, s_Height = 0;
        if (!InputTools::GetClientRectPx(s_X, s_Y, s_Width, s_Height)) {
            throw ToolArgs::Error("Cannot determine the game client rectangle (window minimized or not created yet).");
        }

        ScopedHandle s_Gdi;
        s_Gdi.m_Screen = GetDC(nullptr);
        s_Gdi.m_Dc = CreateCompatibleDC(s_Gdi.m_Screen);
        if (!s_Gdi.m_Screen || !s_Gdi.m_Dc) {
            throw ToolArgs::Error("Cannot create GDI capture resources.");
        }

        BITMAPINFO s_Bmi{};
        s_Bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        s_Bmi.bmiHeader.biWidth = s_Width;
        s_Bmi.bmiHeader.biHeight = -s_Height;
        s_Bmi.bmiHeader.biPlanes = 1;
        s_Bmi.bmiHeader.biBitCount = 32;
        s_Bmi.bmiHeader.biCompression = BI_RGB;

        void* s_Bits = nullptr;
        s_Gdi.m_Bitmap = CreateDIBSection(s_Gdi.m_Dc, &s_Bmi, DIB_RGB_COLORS, &s_Bits, nullptr, 0);
        if (!s_Gdi.m_Bitmap || !s_Bits) {
            throw ToolArgs::Error("Cannot create capture bitmap.");
        }
        s_Gdi.m_Old = SelectObject(s_Gdi.m_Dc, s_Gdi.m_Bitmap);

        std::string s_CaptureMode = "desktop (client area)";
        BOOL s_Copied = FALSE;
        if (s_GameForeground) {
            s_Copied = BitBlt(s_Gdi.m_Dc, 0, 0, s_Width, s_Height, s_Gdi.m_Screen, s_X, s_Y, SRCCOPY | CAPTUREBLT);
            if (!s_Copied) {
                s_Copied = BitBlt(s_Gdi.m_Dc, 0, 0, s_Width, s_Height, s_Gdi.m_Screen, s_X, s_Y, SRCCOPY);
            }
        }
        if (!s_Copied) {
            // Background capture: let DWM render the game window into our bitmap even while
            // it is unfocused or covered by other windows.
            HWND s_GameWindow = InputTools::GetGameWindow();
            if (s_GameWindow != nullptr) {
#ifndef PW_RENDERFULLCONTENT
                constexpr UINT PW_RENDERFULLCONTENT = 0x00000002;
#endif
                s_Copied = PrintWindow(s_GameWindow, s_Gdi.m_Dc, PW_CLIENTONLY | PW_RENDERFULLCONTENT);
                if (s_Copied) {
                    s_CaptureMode = "background PrintWindow (client area)";
                }
            }
        }
        if (!s_Copied) {
            throw ToolArgs::Error("Capture failed: the HITMAN window is not in the foreground and background capture (PrintWindow) did not work. Call focus_game or pass activate=true, then retry.");
        }

        if (s_IncludeCursor) {
            CURSORINFO s_CursorInfo{};
            s_CursorInfo.cbSize = sizeof(CURSORINFO);
            if (GetCursorInfo(&s_CursorInfo) && (s_CursorInfo.flags & CURSOR_SHOWING) && s_CursorInfo.hCursor) {
                DrawIconEx(s_Gdi.m_Dc, s_CursorInfo.ptScreenPos.x - s_X, s_CursorInfo.ptScreenPos.y - s_Y, s_CursorInfo.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
            }
        }
        GdiFlush();

        // Convert the 32bpp BGRA DIB (alpha is usually 0 from BitBlt) to packed
        // 24bpp BGR so PNG alpha does not make the image transparent.
        const uint32_t s_Stride = ((static_cast<uint32_t>(s_Width) * 3u) + 3u) & ~3u;
        std::vector<uint8_t> s_Pixels(static_cast<size_t>(s_Stride) * static_cast<size_t>(s_Height), 0);
        const auto* s_Source = static_cast<const uint8_t*>(s_Bits);
        for (int s_Row = 0; s_Row < s_Height; ++s_Row) {
            const uint8_t* s_SrcRow = s_Source + static_cast<size_t>(s_Row) * static_cast<size_t>(s_Width) * 4;
            uint8_t* s_DstRow = s_Pixels.data() + static_cast<size_t>(s_Row) * s_Stride;
            for (int s_Col = 0; s_Col < s_Width; ++s_Col) {
                s_DstRow[s_Col * 3 + 0] = s_SrcRow[s_Col * 4 + 0];
                s_DstRow[s_Col * 3 + 1] = s_SrcRow[s_Col * 4 + 1];
                s_DstRow[s_Col * 3 + 2] = s_SrcRow[s_Col * 4 + 2];
            }
        }

        std::string s_EncodeError;
        const std::vector<uint8_t> s_Encoded = EncodeImage(
            s_Pixels, static_cast<uint32_t>(s_Width), static_cast<uint32_t>(s_Height), s_Stride, s_Jpeg, s_Quality, s_EncodeError
        );
        if (s_Encoded.empty()) {
            throw ToolArgs::Error("Image encoding failed: " + s_EncodeError, "capture_error");
        }

        std::string s_SavedPath;
        if (s_Save) {
            const std::string s_UserPath = ToolArgs::String(p_Arguments, "path", false);
            std::filesystem::path s_Path;
            if (!s_UserPath.empty()) {
                s_Path = std::filesystem::path(std::u8string(s_UserPath.begin(), s_UserPath.end()));
                if (s_Path.is_relative()) {
                    s_Path = GetGameRoot() / s_Path;
                }
            }
            else {
                const auto s_ExeDir = GetExeDirectory();
                s_Path = s_ExeDir / "mods" / "screenshots" / ("hitman_" + Timestamp() + (s_Jpeg ? ".jpg" : ".png"));
            }
            if (!s_Path.has_extension()) {
                s_Path += s_Jpeg ? ".jpg" : ".png";
            }
            std::error_code s_Error;
            if (s_Path.has_parent_path()) {
                std::filesystem::create_directories(s_Path.parent_path(), s_Error);
            }
            HANDLE s_File = CreateFileW(
                s_Path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
            );
            if (s_File == INVALID_HANDLE_VALUE) {
                throw ToolArgs::Error("Cannot open screenshot output file (Win32 error " + std::to_string(GetLastError()) + ").", "io_error");
            }
            DWORD s_Written = 0;
            const BOOL s_WriteOk = WriteFile(s_File, s_Encoded.data(), static_cast<DWORD>(s_Encoded.size()), &s_Written, nullptr) &&
                s_Written == static_cast<DWORD>(s_Encoded.size());
            CloseHandle(s_File);
            if (!s_WriteOk) {
                throw ToolArgs::Error("Failed to write screenshot output file.", "io_error");
            }
            s_SavedPath = std::filesystem::exists(s_Path) ? s_Path.string() : std::string();
        }

        nlohmann::json s_Payload = {
            { "ok", true },
            { "content_type", s_Jpeg ? "image/jpeg" : "image/png" },
            { "width", s_Width },
            { "height", s_Height },
            { "size_bytes", s_Encoded.size() },
            { "inline", s_Inline },
            { "saved", !s_SavedPath.empty() },
            { "path", s_SavedPath },
            { "capture", s_CaptureMode },
            { "game_foreground", s_GameForeground },
            { "includes_cursor", s_IncludeCursor }
        };
        if (!s_GameForeground) {
            s_Payload["note"] = "HITMAN was not the foreground window; the image was captured in the background (PrintWindow). If it is black or stale, pass activate=true or call focus_game and retry.";
        }

        McpToolResult s_Result;
        s_Result.IsError = false;
        s_Result.Payload = std::move(s_Payload);
        if (s_Inline) {
            s_Result.ExtraContent.push_back(nlohmann::json{
                { "type", "image" },
                { "data", Base64Encode(s_Encoded.data(), s_Encoded.size()) },
                { "mimeType", s_Jpeg ? "image/jpeg" : "image/png" }
            });
        }
        return s_Result;
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json& p_Arguments, McpToolResult& p_Result) {
        if (p_Name == "screenshot") {
            p_Result = TakeScreenshot(p_Arguments);
            return true;
        }
        return false;
    }

    nlohmann::json ListTools() {
        return nlohmann::json::parse(R"JSON([
            {
                "name": "screenshot",
                "description": "Capture the game's client area and return it as an inline image (MCP image content block, visible to vision-capable clients) plus a saved file. Use this to see menus, the HUD, surroundings, interaction prompts and whether input injection worked. By default saves PNG under Retail\\mods\\screenshots\\ and embeds the image. Relative 'path' values resolve against the HITMAN 3 folder. If HITMAN is not the foreground window it does not steal focus: it falls back to a background window capture (PrintWindow) of the game client area. If that image is black or stale, pass activate=true (or call focus_game) and retry. The result includes game_foreground and the capture mode so you can tell.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "format": { "type": "string", "enum": [ "png", "jpeg" ], "description": "Image format. Default png (lossless, larger); jpeg for smaller inline images." },
                        "quality": { "type": "integer", "minimum": 1, "maximum": 100, "description": "JPEG quality. Default 85." },
                        "inline": { "type": "boolean", "description": "Include the image in the MCP response. Default true." },
                        "save": { "type": "boolean", "description": "Save the image to disk. Default true." },
                        "path": { "type": "string", "description": "Optional output path (absolute, or relative to the HITMAN 3 folder). Extension is appended if missing." },
                        "cursor": { "type": "boolean", "description": "Draw the mouse cursor into the capture. Default false." },
                        "activate": { "type": "boolean", "description": "Bring the game to the foreground before capturing (switches focus to the game). Default false." }
                    },
                    "additionalProperties": false
                }
            }
        ])JSON");
    }
}
