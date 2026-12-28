#include "NativeState.h"

#include <Globals.h>

#include <Glacier/ZModule.h>
#include <Glacier/ZScene.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

namespace {
    // HITMAN 3 3.300.1.0 (HITMAN3.exe, image base 0x140000000).
    constexpr uint32_t c_TrespassManagerGlobalRva = 0x30EB098; // qword: trespass manager pointer
    constexpr uint32_t c_TrespassQueryFnRva = 0x605C50;        // char f(ctx, float4 pos) -> 1 = not trespassing
    constexpr uint8_t c_TrespassQueryPrologue[8] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83 };

    constexpr uint32_t c_HudConverterVtableRva = 0x1D68E30;     // ZAIStateToHUDMessageConverter primary vtable
    constexpr uint32_t c_HudConverterVtable2Rva = 0x1DFF090;    // ZHM5IngameMessageBarManager subobject vtable
    constexpr size_t c_HudConverterStateOffset = 0x34;          // int status line state (1..22)
    constexpr uint32_t c_HudConverterValidateSize = 0x38;

    // ZHUDSilentAssassinOptionController (HUD Silent Assassin eligibility tracker).
    // Object layout on HITMAN 3 3.300.1.0: [0x00] = vtable 0x141ebef78, [0x38] = vtable
    // 0x141ebef40, [0x40..0x43] = component booleans, [0x58] = live eligible bool.
    constexpr uint32_t c_SaControllerVtableRva = 0x1EBEF78;
    constexpr uint32_t c_SaControllerVtable2Rva = 0x1EBEF40;
    constexpr size_t c_SaControllerEligibleOffset = 0x58;
    constexpr size_t c_SaControllerFlagsOffset = 0x40;
    constexpr uint32_t c_SaControllerValidateSize = 0x60;

    uintptr_t ModuleBase() {
        static const uintptr_t s_Base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        return s_Base;
    }

    bool IsReadable(const void* p_Address, const size_t p_Size) {
        if (p_Address == nullptr || p_Size == 0) {
            return false;
        }
        uintptr_t s_Current = reinterpret_cast<uintptr_t>(p_Address);
        const uintptr_t s_End = s_Current + p_Size;
        if (s_End < s_Current) {
            return false;
        }
        while (s_Current < s_End) {
            MEMORY_BASIC_INFORMATION s_Info{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(s_Current), &s_Info, sizeof(s_Info)) == 0) {
                return false;
            }
            if (s_Info.State != MEM_COMMIT || (s_Info.Protect & PAGE_GUARD) != 0 || (s_Info.Protect & PAGE_NOACCESS) != 0) {
                return false;
            }
            const DWORD s_Protect = s_Info.Protect & 0xFF;
            const bool s_Readable = s_Protect == PAGE_READONLY || s_Protect == PAGE_READWRITE || s_Protect == PAGE_WRITECOPY ||
                s_Protect == PAGE_EXECUTE_READ || s_Protect == PAGE_EXECUTE_READWRITE || s_Protect == PAGE_EXECUTE_WRITECOPY;
            if (!s_Readable) {
                return false;
            }
            const uintptr_t s_RegionBase = reinterpret_cast<uintptr_t>(s_Info.BaseAddress);
            const uintptr_t s_RegionEnd = s_RegionBase + s_Info.RegionSize;
            if (s_RegionEnd <= s_Current) {
                return false;
            }
            s_Current = s_RegionEnd;
        }
        return true;
    }

    // ---------------------------------------------------------------------
    // HUD status line native instance lookup (background scan)
    // ---------------------------------------------------------------------
    std::atomic<uintptr_t> g_HudConverter{ 0 };
    std::atomic<bool> g_HudScanRunning{ false };
    std::atomic<uint64_t> g_HudScanAttemptAt{ 0 };
    std::atomic<uint32_t> g_HudScanGeneration{ 0 };

    bool ValidateHudConverterRemote(const HANDLE p_Process, const uintptr_t p_Object) {
        uint8_t s_Bytes[c_HudConverterValidateSize]{};
        SIZE_T s_Got = 0;
        if (!ReadProcessMemory(p_Process, reinterpret_cast<LPCVOID>(p_Object), s_Bytes, sizeof(s_Bytes), &s_Got) || s_Got != sizeof(s_Bytes)) {
            return false;
        }
        uint64_t s_Vtable = 0;
        uint64_t s_Vtable2 = 0;
        int32_t s_State = 0;
        std::memcpy(&s_Vtable, s_Bytes + 0x00, sizeof(s_Vtable));
        std::memcpy(&s_Vtable2, s_Bytes + 0x18, sizeof(s_Vtable2));
        std::memcpy(&s_State, s_Bytes + c_HudConverterStateOffset, sizeof(s_State));
        const uintptr_t s_Base = ModuleBase();
        if (s_Vtable != s_Base + c_HudConverterVtableRva || s_Vtable2 != s_Base + c_HudConverterVtable2Rva) {
            return false;
        }
        return s_State >= 0 && s_State <= 22;
    }

    void StartHudConverterScan() {
        bool s_Expected = false;
        if (!g_HudScanRunning.compare_exchange_strong(s_Expected, true)) {
            return;
        }
        const uint64_t s_Now = GetTickCount64();
        g_HudScanAttemptAt.store(s_Now);
        const uintptr_t s_Target = ModuleBase() + c_HudConverterVtableRva;
        const uint32_t s_Generation = g_HudScanGeneration.fetch_add(1) + 1;

        std::thread([s_Target, s_Generation, s_Process = GetCurrentProcess()]() {
            constexpr SIZE_T c_ChunkBytes = 2 * 1024 * 1024;
            std::vector<uint8_t> s_Buffer(c_ChunkBytes);
            uintptr_t s_Found = 0;

            // Fast window first: native scene entities are allocated in the low
            // 0x2xxx-0x3xxx range on this build; scanning it takes a fraction of a
            // second. If nothing is found there, fall back to all private memory.
            const uintptr_t s_Windows[2][2] = {
                { 0x20000000ull, 0x40000000ull },
                { 0x10000ull, 0x7FFFFFFF0000ull }
            };
            for (int s_Window = 0; s_Window < 2 && s_Found == 0; ++s_Window) {
                if (g_HudScanGeneration.load() != s_Generation) {
                    break;
                }
                MEMORY_BASIC_INFORMATION s_Info{};
                uintptr_t s_Address = s_Windows[s_Window][0];
                const uintptr_t s_Limit = s_Windows[s_Window][1];
                while (s_Address < s_Limit && s_Found == 0) {
                    if (g_HudScanGeneration.load() != s_Generation) {
                        break;
                    }
                    if (VirtualQueryEx(s_Process, reinterpret_cast<LPCVOID>(s_Address), &s_Info, sizeof(s_Info)) == 0) {
                        break;
                    }
                    const uintptr_t s_RegionBase = reinterpret_cast<uintptr_t>(s_Info.BaseAddress);
                    const uintptr_t s_RegionEnd = s_RegionBase + s_Info.RegionSize;
                    const DWORD s_Protect = s_Info.Protect & 0xFF;
                    const bool s_Scanable = s_Info.State == MEM_COMMIT && s_Info.Type == MEM_PRIVATE &&
                        (s_Info.Protect & PAGE_GUARD) == 0 &&
                        (s_Protect == PAGE_READWRITE || s_Protect == PAGE_WRITECOPY ||
                         s_Protect == PAGE_EXECUTE_READWRITE || s_Protect == PAGE_EXECUTE_WRITECOPY);
                    // Skip the fast window in the second (full) pass.
                    if (s_Scanable && !(s_Window == 1 && s_RegionEnd > 0x20000000ull && s_RegionBase < 0x40000000ull) &&
                        s_Info.RegionSize <= 0x40000000ull) {
                        uintptr_t s_Offset = 0;
                        const uintptr_t s_Size = s_RegionEnd - s_RegionBase;
                        while (s_Offset < s_Size && s_Found == 0) {
                            const SIZE_T s_ToRead = static_cast<SIZE_T>((std::min)(static_cast<uintptr_t>(c_ChunkBytes), s_Size - s_Offset));
                            SIZE_T s_Read = 0;
                            if (!ReadProcessMemory(s_Process, reinterpret_cast<LPCVOID>(s_RegionBase + s_Offset), s_Buffer.data(), s_ToRead, &s_Read) || s_Read < 8) {
                                s_Offset += s_ToRead;
                                continue;
                            }
                            for (size_t s_I = 0; s_I + 8 <= s_Read; s_I += 8) {
                                uintptr_t s_Value = 0;
                                std::memcpy(&s_Value, s_Buffer.data() + s_I, sizeof(s_Value));
                                if (s_Value == s_Target) {
                                    const uintptr_t s_Candidate = s_RegionBase + s_Offset + s_I;
                                    if (ValidateHudConverterRemote(s_Process, s_Candidate)) {
                                        g_HudConverter.store(s_Candidate);
                                        s_Found = s_Candidate;
                                        break;
                                    }
                                }
                            }
                            s_Offset += s_Read;
                        }
                    }
                    if (s_RegionEnd <= s_Address) {
                        break;
                    }
                    s_Address = s_RegionEnd;
                }
            }
            g_HudScanRunning.store(false);
        }).detach();
    }

    bool ValidateHudConverterLocal(const uintptr_t p_Object) {
        if (p_Object == 0 || !IsReadable(reinterpret_cast<const void*>(p_Object), c_HudConverterValidateSize)) {
            return false;
        }
        const auto* s_Bytes = reinterpret_cast<const uint8_t*>(p_Object);
        uint64_t s_Vtable = 0;
        uint64_t s_Vtable2 = 0;
        int32_t s_State = 0;
        std::memcpy(&s_Vtable, s_Bytes + 0x00, sizeof(s_Vtable));
        std::memcpy(&s_Vtable2, s_Bytes + 0x18, sizeof(s_Vtable2));
        std::memcpy(&s_State, s_Bytes + c_HudConverterStateOffset, sizeof(s_State));
        const uintptr_t s_Base = ModuleBase();
        return s_Vtable == s_Base + c_HudConverterVtableRva &&
            s_Vtable2 == s_Base + c_HudConverterVtable2Rva &&
            s_State >= 0 && s_State <= 22;
    }

    // ---------------------------------------------------------------------
    // Silent Assassin HUD indicator (ZHUDSilentAssassinOptionController)
    // ---------------------------------------------------------------------
    std::atomic<uintptr_t> g_SaController{ 0 };
    std::atomic<bool> g_SaScanRunning{ false };
    std::atomic<uint64_t> g_SaScanAttemptAt{ 0 };
    std::atomic<uint32_t> g_SaScanGeneration{ 0 };

    bool ValidateSaControllerRemote(const HANDLE p_Process, const uintptr_t p_Object) {
        uint8_t s_Bytes[c_SaControllerValidateSize]{};
        SIZE_T s_Got = 0;
        if (!ReadProcessMemory(p_Process, reinterpret_cast<LPCVOID>(p_Object), s_Bytes, sizeof(s_Bytes), &s_Got) || s_Got != sizeof(s_Bytes)) {
            return false;
        }
        uint64_t s_Vtable = 0;
        uint64_t s_Vtable2 = 0;
        std::memcpy(&s_Vtable, s_Bytes + 0x00, sizeof(s_Vtable));
        std::memcpy(&s_Vtable2, s_Bytes + 0x38, sizeof(s_Vtable2));
        const uintptr_t s_Base = ModuleBase();
        if (s_Vtable != s_Base + c_SaControllerVtableRva || s_Vtable2 != s_Base + c_SaControllerVtable2Rva) {
            return false;
        }
        return s_Bytes[c_SaControllerEligibleOffset] <= 1 && s_Bytes[c_SaControllerFlagsOffset] <= 1;
    }

    void StartSaControllerScan() {
        bool s_Expected = false;
        if (!g_SaScanRunning.compare_exchange_strong(s_Expected, true)) {
            return;
        }
        const uint64_t s_Now = GetTickCount64();
        g_SaScanAttemptAt.store(s_Now);
        const uintptr_t s_Target = ModuleBase() + c_SaControllerVtableRva;
        const uint32_t s_Generation = g_SaScanGeneration.fetch_add(1) + 1;

        std::thread([s_Target, s_Generation, s_Process = GetCurrentProcess()]() {
            constexpr SIZE_T c_ChunkBytes = 2 * 1024 * 1024;
            std::vector<uint8_t> s_Buffer(c_ChunkBytes);
            uintptr_t s_Found = 0;
            const uintptr_t s_Windows[2][2] = {
                { 0x20000000ull, 0x40000000ull },
                { 0x10000ull, 0x7FFFFFFF0000ull }
            };
            for (int s_Window = 0; s_Window < 2 && s_Found == 0; ++s_Window) {
                if (g_SaScanGeneration.load() != s_Generation) {
                    break;
                }
                MEMORY_BASIC_INFORMATION s_Info{};
                uintptr_t s_Address = s_Windows[s_Window][0];
                const uintptr_t s_Limit = s_Windows[s_Window][1];
                while (s_Address < s_Limit && s_Found == 0) {
                    if (g_SaScanGeneration.load() != s_Generation) {
                        break;
                    }
                    if (VirtualQueryEx(s_Process, reinterpret_cast<LPCVOID>(s_Address), &s_Info, sizeof(s_Info)) == 0) {
                        break;
                    }
                    const uintptr_t s_RegionBase = reinterpret_cast<uintptr_t>(s_Info.BaseAddress);
                    const uintptr_t s_RegionEnd = s_RegionBase + s_Info.RegionSize;
                    const DWORD s_Protect = s_Info.Protect & 0xFF;
                    const bool s_Scanable = s_Info.State == MEM_COMMIT && s_Info.Type == MEM_PRIVATE &&
                        (s_Info.Protect & PAGE_GUARD) == 0 &&
                        (s_Protect == PAGE_READWRITE || s_Protect == PAGE_WRITECOPY ||
                         s_Protect == PAGE_EXECUTE_READWRITE || s_Protect == PAGE_EXECUTE_WRITECOPY);
                    if (s_Scanable && !(s_Window == 1 && s_RegionEnd > 0x20000000ull && s_RegionBase < 0x40000000ull) &&
                        s_Info.RegionSize <= 0x40000000ull) {
                        uintptr_t s_Offset = 0;
                        const uintptr_t s_Size = s_RegionEnd - s_RegionBase;
                        while (s_Offset < s_Size && s_Found == 0) {
                            const SIZE_T s_ToRead = static_cast<SIZE_T>((std::min)(static_cast<uintptr_t>(c_ChunkBytes), s_Size - s_Offset));
                            SIZE_T s_Read = 0;
                            if (!ReadProcessMemory(s_Process, reinterpret_cast<LPCVOID>(s_RegionBase + s_Offset), s_Buffer.data(), s_ToRead, &s_Read) || s_Read < 8) {
                                s_Offset += s_ToRead;
                                continue;
                            }
                            for (size_t s_I = 0; s_I + 8 <= s_Read; s_I += 8) {
                                uintptr_t s_Value = 0;
                                std::memcpy(&s_Value, s_Buffer.data() + s_I, sizeof(s_Value));
                                if (s_Value == s_Target) {
                                    const uintptr_t s_Candidate = s_RegionBase + s_Offset + s_I;
                                    if (ValidateSaControllerRemote(s_Process, s_Candidate)) {
                                        g_SaController.store(s_Candidate);
                                        s_Found = s_Candidate;
                                        break;
                                    }
                                }
                            }
                            s_Offset += s_Read;
                        }
                    }
                    if (s_RegionEnd <= s_Address) {
                        break;
                    }
                    s_Address = s_RegionEnd;
                }
            }
            g_SaScanRunning.store(false);
        }).detach();
    }

    bool ValidateSaControllerLocal(const uintptr_t p_Object) {
        if (p_Object == 0 || !IsReadable(reinterpret_cast<const void*>(p_Object), c_SaControllerValidateSize)) {
            return false;
        }
        const auto* s_Bytes = reinterpret_cast<const uint8_t*>(p_Object);
        uint64_t s_Vtable = 0;
        uint64_t s_Vtable2 = 0;
        std::memcpy(&s_Vtable, s_Bytes + 0x00, sizeof(s_Vtable));
        std::memcpy(&s_Vtable2, s_Bytes + 0x38, sizeof(s_Vtable2));
        const uintptr_t s_Base = ModuleBase();
        return s_Vtable == s_Base + c_SaControllerVtableRva &&
            s_Vtable2 == s_Base + c_SaControllerVtable2Rva &&
            s_Bytes[c_SaControllerEligibleOffset] <= 1 && s_Bytes[c_SaControllerFlagsOffset] <= 1;
    }

    struct HudTextEntry {
        const char* m_Key;
        const char* m_Text;
    };

    const HudTextEntry* HudTextForState(const int p_State) {
        static const HudTextEntry c_Table[23] = {
            { nullptr, "Clear" },                                   // 0 unused
            { "EGAME_TEXT_SL_SPOTTED", "Spotted" },                 // 1
            { "EGAME_TEXT_SL_FRISKING", "Frisking" },               // 2
            { "EGAME_TEXT_SL_HOSTILEAREA", "Hostile Area" },        // 3 (trespassing)
            { "EGAME_TEXT_SL_INVESTIGATINGAREA", "Investigating Area" }, // 4
            { "EGAME_TEXT_SL_CLEAR", "Clear" },                     // 5
            { "EGAME_TEXT_SL_SUSPICIOUS", "Suspicious" },           // 6
            { "EGAME_TEXT_SL_GUARDSALERTED", "Guards Alerted" },    // 7
            { "EGAME_TEXT_SL_HUNTING", "Hunting" },                 // 8
            { "EGAME_TEXT_SL_ARRESTING", "Arresting" },             // 9
            { "EGAME_TEXT_SL_ENGAGING", "Engaging" },               // 10
            { "EGAME_TEXT_SL_HOSTILE", "Hostile" },                 // 11
            { "EGAME_TEXT_SL_IDENTITYKNOWN", "Identity Known" },    // 12
            { "EGAME_TEXT_SL_SEARCHING", "Searching" },             // 13
            { "EGAME_TEXT_SL_VIPRUNSTOSAFEAREA", "VIP Runs To Safe Area" }, // 14
            { "EGAME_TEXT_SL_TARGET_ESCAPING", "Target Escaping" }, // 15
            { "EGAME_TEXT_SL_BODYFOUND", "Body Found" },            // 16
            { "EGAME_TEXT_SL_GUNSHOTHEARD", "Gunshot Heard" },      // 17
            { "EGAME_TEXT_SL_CLOSECOMBATHEARD", "Close Combat Heard" }, // 18
            { "EGAME_TEXT_SL_CRIMENOTICED", "Crime Noticed" },      // 19
            { "EGAME_TEXT_SL_BULLETIMPACTNOTICED", "Bullet Impact Noticed" }, // 20
            { "EGAME_TEXT_SL_SPOTTEDBYCAMERA", "Spotted By Camera" }, // 21
            { "EGAME_TEXT_SL_UNCONSCIOUSWITNESS", "Unconscious Witness" } // 22
        };
        if (p_State < 0 || p_State > 22) {
            return nullptr;
        }
        return &c_Table[p_State];
    }

    // ---------------------------------------------------------------------
    // Exact trespass query
    // ---------------------------------------------------------------------
    using TrespassQueryFn = char (*)(void*, const void*);

    bool CheckTrespassQuery(std::string* p_Reason = nullptr) {
        auto s_Fail = [&](const char* p_Why) {
            if (p_Reason != nullptr) {
                *p_Reason = p_Why;
            }
            return false;
        };
        const uintptr_t s_Base = ModuleBase();
        if (s_Base == 0) {
            return s_Fail("game module not loaded");
        }
        const uintptr_t s_Fn = s_Base + c_TrespassQueryFnRva;
        if (!IsReadable(reinterpret_cast<const void*>(s_Fn), sizeof(c_TrespassQueryPrologue))) {
            return s_Fail("trespass query function is not readable");
        }
        if (std::memcmp(reinterpret_cast<const void*>(s_Fn), c_TrespassQueryPrologue, sizeof(c_TrespassQueryPrologue)) != 0) {
            return s_Fail("trespass query function signature mismatch (different game build?)");
        }
        const uintptr_t s_Global = s_Base + c_TrespassManagerGlobalRva;
        if (!IsReadable(reinterpret_cast<const void*>(s_Global), sizeof(uintptr_t))) {
            return s_Fail("trespass manager global is not readable");
        }
        uintptr_t s_Manager = 0;
        std::memcpy(&s_Manager, reinterpret_cast<const void*>(s_Global), sizeof(s_Manager));
        if (s_Manager == 0 || !IsReadable(reinterpret_cast<const void*>(s_Manager), 0x140)) {
            return s_Fail("trespass manager is not available (scene not loaded?)");
        }
        if (Globals::Hitman5Module == nullptr || Globals::Hitman5Module->m_pEntitySceneContext == nullptr ||
            Globals::Hitman5Module->m_pEntitySceneContext->m_LoadingStage != ESceneLoadingStage::eLoading_ScenePlaying) {
            return s_Fail("gameplay scene is not playing");
        }
        return true;
    }
}

namespace NativeState {
    HudStatusInfo GetHudStatus() {
        HudStatusInfo s_Info;
        uintptr_t s_Object = g_HudConverter.load();
        if (s_Object != 0 && !ValidateHudConverterLocal(s_Object)) {
            g_HudConverter.store(0);
            s_Object = 0;
        }
        if (s_Object == 0) {
            const uint64_t s_Now = GetTickCount64();
            const uint64_t s_LastAttempt = g_HudScanAttemptAt.load();
            if (!g_HudScanRunning.load() && (s_LastAttempt == 0 || s_Now - s_LastAttempt >= 1500)) {
                StartHudConverterScan();
            }
            return s_Info;
        }
        int32_t s_State = 0;
        std::memcpy(&s_State, reinterpret_cast<const void*>(s_Object + c_HudConverterStateOffset), sizeof(s_State));
        const HudTextEntry* s_Entry = HudTextForState(s_State);
        if (s_Entry == nullptr) {
            return s_Info;
        }
        s_Info.m_Available = true;
        s_Info.m_State = s_State;
        s_Info.m_Key = s_Entry->m_Key != nullptr ? s_Entry->m_Key : "";
        s_Info.m_Text = s_Entry->m_Text;
        return s_Info;
    }

    SilentAssassinInfo GetSilentAssassinStatus() {
        SilentAssassinInfo s_Info;
        uintptr_t s_Object = g_SaController.load();
        if (s_Object != 0 && !ValidateSaControllerLocal(s_Object)) {
            g_SaController.store(0);
            s_Object = 0;
        }
        if (s_Object == 0) {
            const uint64_t s_Now = GetTickCount64();
            const uint64_t s_LastAttempt = g_SaScanAttemptAt.load();
            if (!g_SaScanRunning.load() && (s_LastAttempt == 0 || s_Now - s_LastAttempt >= 1500) &&
                Globals::Hitman5Module && Globals::Hitman5Module->m_pEntitySceneContext &&
                Globals::Hitman5Module->m_pEntitySceneContext->m_LoadingStage == ESceneLoadingStage::eLoading_ScenePlaying) {
                StartSaControllerScan();
            }
            return s_Info;
        }
        const auto* s_Bytes = reinterpret_cast<const uint8_t*>(s_Object);
        const int s_Flags = (s_Bytes[c_SaControllerFlagsOffset] != 0 ? 1 : 0) |
            (s_Bytes[c_SaControllerFlagsOffset + 1] != 0 ? 2 : 0) |
            (s_Bytes[c_SaControllerFlagsOffset + 2] != 0 ? 4 : 0) |
            (s_Bytes[c_SaControllerFlagsOffset + 3] != 0 ? 8 : 0);
        s_Info.m_Available = true;
        s_Info.m_Eligible = s_Bytes[c_SaControllerEligibleOffset] != 0;
        s_Info.m_RecordingDestroyed = (s_Flags & 1) != 0;
        s_Info.m_KilledTargetsSignal = (s_Flags & 2) != 0;
        s_Info.m_ViolationFlag = (s_Flags & 4) != 0;
        s_Info.m_ModeOk = (s_Flags & 8) != 0;
        s_Info.m_RawFlags = s_Flags;
        return s_Info;
    }

    nlohmann::json GetSilentAssassinJson() {
        const SilentAssassinInfo s_Info = GetSilentAssassinStatus();
        nlohmann::json s_Json = {
            { "available", s_Info.m_Available },
            { "source", s_Info.m_Available ? "hud_sa_indicator" : "scanning" }
        };
        if (s_Info.m_Available) {
            s_Json["eligible"] = s_Info.m_Eligible;
            s_Json["silent_assassin_eligible"] = s_Info.m_Eligible;
            s_Json["violation_flag"] = s_Info.m_ViolationFlag;
            s_Json["recording_destroyed"] = s_Info.m_RecordingDestroyed;
            s_Json["killed_targets_signal"] = s_Info.m_KilledTargetsSignal;
            s_Json["mode_ok"] = s_Info.m_ModeOk;
            s_Json["raw_flags"] = s_Info.m_RawFlags;
            s_Json["note"] = "Live game HUD indicator (ZHUDSilentAssassinOptionController.eligible): this is the game's own on/off state for Silent Assassin eligibility, not a heuristic.";
        }
        return s_Json;
    }

    nlohmann::json GetHudStatusJson() {
        const HudStatusInfo s_Info = GetHudStatus();
        nlohmann::json s_Json = {
            { "available", s_Info.m_Available },
            { "source", s_Info.m_Available ? "hud_status_line" : "scanning" }
        };
        if (s_Info.m_Available) {
            s_Json["state"] = s_Info.m_State;
            s_Json["text_key"] = s_Info.m_Key;
            s_Json["text"] = s_Info.m_Text;
        }
        return s_Json;
    }

    bool IsTrespassExactAvailable(TrespassSignatureInfo* p_Info) {
        std::string s_Reason;
        const bool s_Ok = CheckTrespassQuery(&s_Reason);
        if (p_Info != nullptr) {
            p_Info->m_Available = s_Ok;
            p_Info->m_Reason = s_Reason;
        }
        return s_Ok;
    }

    bool IsTrespassingAt(const SVector3& p_Position, bool* p_Queried) {
        if (p_Queried != nullptr) {
            *p_Queried = false;
        }
        if (!CheckTrespassQuery(nullptr)) {
            return false;
        }
        const uintptr_t s_Base = ModuleBase();
        uintptr_t s_Manager = 0;
        std::memcpy(&s_Manager, reinterpret_cast<const void*>(s_Base + c_TrespassManagerGlobalRva), sizeof(s_Manager));
        void* s_Context = reinterpret_cast<void*>(s_Manager + 0x40);
        const auto s_Fn = reinterpret_cast<TrespassQueryFn>(s_Base + c_TrespassQueryFnRva);
        struct alignas(16) SPos4 {
            float x;
            float y;
            float z;
            float w;
        } s_Pos{ p_Position.x, p_Position.y, p_Position.z, 0.0f };
        const char s_Result = s_Fn(s_Context, &s_Pos);
        if (p_Queried != nullptr) {
            *p_Queried = true;
        }
        // The game function returns non-zero when the position is NOT trespassing.
        return s_Result == 0;
    }

    void Shutdown() {
        g_HudScanGeneration.fetch_add(1);
        g_HudConverter.store(0);
        g_SaScanGeneration.fetch_add(1);
        g_SaController.store(0);
    }
}
