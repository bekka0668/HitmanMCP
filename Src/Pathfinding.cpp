#include "Pathfinding.h"

#include "NativeState.h"

#include <Globals.h>

#include <Glacier/TArray.h>
#include <Glacier/ZActor.h>
#include <Glacier/ZCollision.h>
#include <Glacier/ZGrid.h>
#include <Glacier/ZMath.h>
#include <Glacier/ZOutfit.h>
#include <Glacier/ZSpatialEntity.h>
#include <Glacier/ZString.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
    constexpr float c_Inf = (std::numeric_limits<float>::max)();

    std::atomic<const SReasoningGrid*> g_GridCache{ nullptr };
    std::atomic<const SGWaypoint*> g_ScanNode{ nullptr };
    std::atomic<int> g_ScanNodeIndex{ -1 };
    std::atomic<bool> g_ScanRunning{ false };
    std::atomic<int> g_ScanResult{ 0 }; // 0 = none, 1 = found, -1 = finished not found
    std::atomic<uint64_t> g_ScanBytes{ 0 };
    std::atomic<uint64_t> g_ScanStartedAt{ 0 };
    std::atomic<uint64_t> g_ScanFinishedAt{ 0 };

    bool IsReadableMemory(const void* p_Address, const size_t p_Size) {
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

    // Structural validation of a suspected SReasoningGrid object. When p_Node is given,
    // the waypoint array start must equal p_Node - p_NodeIndex.
    bool IsSaneGrid(const SReasoningGrid* p_Grid, const SGWaypoint* p_Node, const int p_NodeIndex) {
        if (p_Grid == nullptr || !IsReadableMemory(p_Grid, sizeof(SReasoningGrid))) {
            return false;
        }
        const SGWaypoint* s_Begin = p_Grid->m_WaypointList.m_pBegin;
        const SGWaypoint* s_End = p_Grid->m_WaypointList.m_pEnd;
        if (s_Begin == nullptr || s_End == nullptr || s_End <= s_Begin) {
            return false;
        }
        const size_t s_Count = static_cast<size_t>(s_End - s_Begin);
        if (s_Count == 0 || s_Count > 500000) {
            return false;
        }
        if (p_Node != nullptr && s_Begin != p_Node - p_NodeIndex) {
            return false;
        }
        if (!IsReadableMemory(s_Begin, s_Count * sizeof(SGWaypoint))) {
            return false;
        }
        const float s_Spacing = p_Grid->m_Properties.fGridSpacing;
        const int32_t s_Width = p_Grid->m_Properties.nGridWidth;
        const int32_t s_VisibilityRange = p_Grid->m_Properties.nVisibilityRange;
        if (!(s_Spacing > 0.05f && s_Spacing < 20.0f)) {
            return false;
        }
        if (!(s_Width > 0 && s_Width < 500000)) {
            return false;
        }
        if (!(s_VisibilityRange > 0 && s_VisibilityRange < 500)) {
            return false;
        }
        return true;
    }

    // Sanity-check the local player's grid node pointer before trusting it to derive the
    // waypoint array address (it may be uninitialised right after a scene starts).
    bool IsSaneNodePointer(const SGWaypoint* p_Node, const int p_NodeIndex) {
        if (p_Node == nullptr || p_NodeIndex < 0 || p_NodeIndex > 65534 || !IsReadableMemory(p_Node, sizeof(SGWaypoint))) {
            return false;
        }
        const float4 s_Pos = p_Node->vPos;
        if (!std::isfinite(s_Pos.x) || !std::isfinite(s_Pos.y) || !std::isfinite(s_Pos.z)) {
            return false;
        }
        if (std::fabs(s_Pos.x) > 100000.0f || std::fabs(s_Pos.y) > 100000.0f || std::fabs(s_Pos.z) > 10000.0f) {
            return false;
        }
        if (std::fabs(s_Pos.x) < 1e-4f && std::fabs(s_Pos.y) < 1e-4f && std::fabs(s_Pos.z) < 1e-4f) {
            return false;
        }
        return true;
    }

    const SReasoningGrid* ScanRangeForGrid(const uintptr_t p_Start, const uintptr_t p_End, const uintptr_t p_Needle, const SGWaypoint* p_Node, const int p_NodeIndex) {
        if (p_End <= p_Start || p_End - p_Start > 0x80000000ull) {
            return nullptr;
        }
        uintptr_t s_Pos = (p_Start + 7) & ~static_cast<uintptr_t>(7);
        for (; s_Pos + sizeof(uintptr_t) <= p_End; s_Pos += sizeof(uintptr_t)) {
            if (*reinterpret_cast<const uintptr_t*>(s_Pos) != p_Needle) {
                continue;
            }
            const auto* s_Candidate = reinterpret_cast<const SReasoningGrid*>(s_Pos);
            if (IsSaneGrid(s_Candidate, p_Node, p_NodeIndex)) {
                return s_Candidate;
            }
        }
        return nullptr;
    }

    // Bounded scan of private committed read/write regions in [p_WindowBegin, p_WindowEnd)
    // (game-thread safe, no more than c_MaxBytes are inspected).
    const SReasoningGrid* ScanPrivateMemoryForGrid(const uintptr_t p_WindowBegin, const uintptr_t p_WindowEnd, const uintptr_t p_Needle, const SGWaypoint* p_Node, const int p_NodeIndex, const uint64_t p_MaxBytes) {
        MEMORY_BASIC_INFORMATION s_Info{};
        uintptr_t s_Address = (p_WindowBegin & ~static_cast<uintptr_t>(0xFFFF));
        const uintptr_t s_Limit = p_WindowEnd;
        uint64_t s_Scanned = 0;
        while (s_Address < s_Limit && VirtualQuery(reinterpret_cast<LPCVOID>(s_Address), &s_Info, sizeof(s_Info)) != 0) {
            const uintptr_t s_RegionBase = reinterpret_cast<uintptr_t>(s_Info.BaseAddress);
            const uintptr_t s_RegionEnd = s_RegionBase + s_Info.RegionSize;
            const DWORD s_Protect = s_Info.Protect & 0xFF;
            const bool s_Scanable = s_Info.State == MEM_COMMIT && s_Info.Type == MEM_PRIVATE &&
                (s_Info.Protect & PAGE_GUARD) == 0 &&
                (s_Protect == PAGE_READWRITE || s_Protect == PAGE_WRITECOPY || s_Protect == PAGE_EXECUTE_READWRITE || s_Protect == PAGE_EXECUTE_WRITECOPY) &&
                s_Info.RegionSize <= 0x40000000ull;
            if (s_Scanable) {
                const uintptr_t s_From = (std::max)(s_RegionBase, s_Address);
                const uintptr_t s_To = (std::min)(s_RegionEnd, s_Limit);
                if (s_To > s_From) {
                    if (const SReasoningGrid* s_Found = ScanRangeForGrid(s_From, s_To, p_Needle, p_Node, p_NodeIndex)) {
                        return s_Found;
                    }
                    s_Scanned += (s_To - s_From);
                    if (s_Scanned >= p_MaxBytes) {
                        break;
                    }
                }
            }
            if (s_RegionEnd <= s_Address) {
                break;
            }
            s_Address = s_RegionEnd;
        }
        return nullptr;
    }

    // ReadProcessMemory-based validation for the background scanner (never faults).
    bool ValidateCandidateRemote(const HANDLE p_Process, const uintptr_t p_Address, const uintptr_t p_Needle, const SGWaypoint* p_Node, const int p_NodeIndex) {
        SReasoningGrid s_Copy{};
        SIZE_T s_Got = 0;
        if (!ReadProcessMemory(p_Process, reinterpret_cast<LPCVOID>(p_Address), &s_Copy, sizeof(s_Copy), &s_Got) || s_Got != sizeof(s_Copy)) {
            return false;
        }
        const uintptr_t s_Begin = reinterpret_cast<uintptr_t>(s_Copy.m_WaypointList.m_pBegin);
        const uintptr_t s_End = reinterpret_cast<uintptr_t>(s_Copy.m_WaypointList.m_pEnd);
        if (s_Begin != p_Needle || s_Begin == 0 || s_End <= s_Begin) {
            return false;
        }
        const size_t s_Count = (s_End - s_Begin) / sizeof(SGWaypoint);
        if (s_Count < 8 || s_Count > 500000) {
            return false;
        }
        const uintptr_t s_ExpectedEnd = s_Begin + s_Count * sizeof(SGWaypoint);
        if (s_ExpectedEnd != s_End) {
            return false;
        }
        if (p_Node != nullptr && s_Begin != reinterpret_cast<uintptr_t>(p_Node) - static_cast<uintptr_t>(p_NodeIndex) * sizeof(SGWaypoint)) {
            return false;
        }
        const float s_Spacing = s_Copy.m_Properties.fGridSpacing;
        const int32_t s_Width = s_Copy.m_Properties.nGridWidth;
        const int32_t s_Visibility = s_Copy.m_Properties.nVisibilityRange;
        if (!(s_Spacing > 0.05f && s_Spacing < 20.0f) || !(s_Width > 0 && s_Width < 500000) || !(s_Visibility > 0 && s_Visibility < 500)) {
            return false;
        }
        // Make sure the waypoint array itself is readable.
        SGWaypoint s_First{};
        if (!ReadProcessMemory(p_Process, s_Copy.m_WaypointList.m_pBegin, &s_First, sizeof(s_First), &s_Got) || s_Got != sizeof(s_First)) {
            return false;
        }
        return true;
    }

    // Background full-memory scan: runs on a worker thread, reads memory via
    // ReadProcessMemory, never touches game thread state and never stalls rendering/logic.
    void StartBackgroundGridScan(const uintptr_t p_Needle, const SGWaypoint* p_Node, const int p_NodeIndex) {
        bool s_Expected = false;
        if (!g_ScanRunning.compare_exchange_strong(s_Expected, true)) {
            return;
        }
        g_ScanNode.store(p_Node);
        g_ScanNodeIndex.store(p_NodeIndex);
        g_ScanResult.store(0);
        g_ScanBytes.store(0);
        g_ScanStartedAt.store(GetTickCount64());
        g_ScanFinishedAt.store(0);

        std::thread([p_Needle, p_Node, p_NodeIndex, s_Process = GetCurrentProcess()]() {
            constexpr SIZE_T c_ChunkBytes = 2 * 1024 * 1024;
            std::vector<uint8_t> s_Buffer(c_ChunkBytes + 16);
            uint64_t s_Total = 0;
            bool s_Found = false;

            MEMORY_BASIC_INFORMATION s_Info{};
            uintptr_t s_Address = 0x10000;
            while (s_Address < 0x7FFFFFFF0000ull && VirtualQuery(reinterpret_cast<LPCVOID>(s_Address), &s_Info, sizeof(s_Info)) != 0) {
                const uintptr_t s_RegionBase = reinterpret_cast<uintptr_t>(s_Info.BaseAddress);
                const uintptr_t s_RegionEnd = s_RegionBase + s_Info.RegionSize;
                const DWORD s_Protect = s_Info.Protect & 0xFF;
                const bool s_Scanable = s_Info.State == MEM_COMMIT && s_Info.Type == MEM_PRIVATE &&
                    (s_Info.Protect & PAGE_GUARD) == 0 &&
                    (s_Protect == PAGE_READWRITE || s_Protect == PAGE_WRITECOPY || s_Protect == PAGE_EXECUTE_READWRITE || s_Protect == PAGE_EXECUTE_WRITECOPY);
                if (s_Scanable) {
                    uintptr_t s_Offset = 0;
                    const uintptr_t s_Size = s_RegionEnd - s_RegionBase;
                    while (s_Offset < s_Size && !s_Found) {
                        const SIZE_T s_ToRead = static_cast<SIZE_T>((std::min)(static_cast<uintptr_t>(c_ChunkBytes), s_Size - s_Offset));
                        SIZE_T s_Read = 0;
                        if (!ReadProcessMemory(s_Process, reinterpret_cast<LPCVOID>(s_RegionBase + s_Offset), s_Buffer.data(), s_ToRead, &s_Read) || s_Read < sizeof(uintptr_t)) {
                            // If a page turned unreadable mid-chunk, retry in 64 KB steps.
                            bool s_StepFailed = false;
                            for (SIZE_T s_Sub = 0; s_Sub < s_ToRead && !s_Found && !s_StepFailed; s_Sub += 0x10000) {
                                const SIZE_T s_Step = (std::min)(static_cast<SIZE_T>(0x10000), s_ToRead - s_Sub);
                                SIZE_T s_Got = 0;
                                if (!ReadProcessMemory(s_Process, reinterpret_cast<LPCVOID>(s_RegionBase + s_Offset + s_Sub), s_Buffer.data(), s_Step, &s_Got)) {
                                    s_StepFailed = true;
                                    break;
                                }
                                const uintptr_t s_Aligned = (reinterpret_cast<uintptr_t>(s_Buffer.data()) + 7) & ~static_cast<uintptr_t>(7);
                                const size_t s_Skip = s_Aligned - reinterpret_cast<uintptr_t>(s_Buffer.data());
                                for (size_t s_I = s_Skip; s_I + sizeof(uintptr_t) <= s_Got; s_I += sizeof(uintptr_t)) {
                                    uintptr_t s_Value = 0;
                                    std::memcpy(&s_Value, s_Buffer.data() + s_I, sizeof(s_Value));
                                    if (s_Value == p_Needle) {
                                        // Candidate address in the target process.
                                        const uintptr_t s_Candidate = s_RegionBase + s_Offset + s_Sub + s_I;
                                        if (ValidateCandidateRemote(s_Process, s_Candidate, p_Needle, p_Node, p_NodeIndex)) {
                                            g_GridCache.store(reinterpret_cast<const SReasoningGrid*>(s_Candidate));
                                            s_Found = true;
                                            break;
                                        }
                                    }
                                }
                                s_Total += s_Got;
                                g_ScanBytes.store(s_Total);
                            }
                            s_Offset += s_ToRead;
                            continue;
                        }
                        const uintptr_t s_Aligned = (reinterpret_cast<uintptr_t>(s_Buffer.data()) + 7) & ~static_cast<uintptr_t>(7);
                        const size_t s_Skip = s_Aligned - reinterpret_cast<uintptr_t>(s_Buffer.data());
                        for (size_t s_I = s_Skip; s_I + sizeof(uintptr_t) <= s_Read && !s_Found; s_I += sizeof(uintptr_t)) {
                            uintptr_t s_Value = 0;
                            std::memcpy(&s_Value, s_Buffer.data() + s_I, sizeof(s_Value));
                            if (s_Value == p_Needle) {
                                const uintptr_t s_Candidate = s_RegionBase + s_Offset + s_I;
                                if (ValidateCandidateRemote(s_Process, s_Candidate, p_Needle, p_Node, p_NodeIndex)) {
                                    g_GridCache.store(reinterpret_cast<const SReasoningGrid*>(s_Candidate));
                                    s_Found = true;
                                    break;
                                }
                            }
                        }
                        s_Total += s_Read;
                        g_ScanBytes.store(s_Total);
                        s_Offset += s_Read;
                    }
                }
                if (s_RegionEnd <= s_Address) {
                    break;
                }
                s_Address = s_RegionEnd;
            }
            g_ScanResult.store(s_Found ? 1 : -1);
            g_ScanFinishedAt.store(GetTickCount64());
            g_ScanRunning.store(false);
        }).detach();
    }

    // Returns the active reasoning grid. The SDK's Globals::ActiveGrid slot is null in some
    // scenes/builds even though the grid is loaded, so fall back to recovering the grid from
    // the local player's grid node (Globals::HM5GridManager->m_HitmanNode): a bounded quick
    // scan around the waypoint array first, then an asynchronous background full-memory scan
    // (which never blocks the game thread).
    const SReasoningGrid* GetGrid() {
        // 1) Fast path: the SDK's active grid global, when valid.
        const SReasoningGrid* s_Active = Globals::ActiveGrid != nullptr ? *Globals::ActiveGrid : nullptr;
        if (s_Active != nullptr && IsSaneGrid(s_Active, nullptr, 0)) {
            g_GridCache.store(s_Active);
            return s_Active;
        }

        // 2) Cached/recovered grid from the local player's grid node.
        if (Globals::HM5GridManager != nullptr) {
            const ZGridNodeRef& s_NodeRef = Globals::HM5GridManager->m_HitmanNode;
            const SGWaypoint* s_Node = s_NodeRef.GetNode();
            const int s_NodeIndex = static_cast<int>(s_NodeRef.m_nNodeIndex);
            if (IsSaneNodePointer(s_Node, s_NodeIndex)) {
                const SReasoningGrid* s_Cached = g_GridCache.load();
                if (s_Cached != nullptr && IsSaneGrid(s_Cached, s_Node, s_NodeIndex)) {
                    return s_Cached;
                }
                if (s_Cached != nullptr) {
                    g_GridCache.store(nullptr);
                }
                const uintptr_t s_WaypointBegin = reinterpret_cast<uintptr_t>(s_Node) - static_cast<uintptr_t>(s_NodeIndex) * sizeof(SGWaypoint);

                // 2a) Quick bounded scan in a window around the waypoint array (usually the
                // grid header lives in the same heap area) - capped at ~192 MB per call.
                constexpr uintptr_t c_Window = 0x4000000; // 64 MB
                const uintptr_t s_WinBegin = s_WaypointBegin > c_Window ? s_WaypointBegin - c_Window : 0x10000;
                const uintptr_t s_WinEnd = s_WaypointBegin + c_Window;
                if (const SReasoningGrid* s_Found = ScanPrivateMemoryForGrid(s_WinBegin, s_WinEnd, s_WaypointBegin, s_Node, s_NodeIndex, uint64_t{ 192 } * 1024 * 1024)) {
                    g_GridCache.store(s_Found);
                    return s_Found;
                }

                // 2b) Otherwise launch the background scan once for this node pointer.
                const bool s_SameScanTarget = (g_ScanNode.load() == s_Node && g_ScanNodeIndex.load() == s_NodeIndex);
                if (!g_ScanRunning.load() && (!s_SameScanTarget || g_ScanResult.load() == 0)) {
                    StartBackgroundGridScan(s_WaypointBegin, s_Node, s_NodeIndex);
                }
            }
        }
        return nullptr;
    }

    int GetNodeCount(const SReasoningGrid* p_Grid) {
        if (!p_Grid) {
            return 0;
        }
        const int s_ArrayCount = static_cast<int>(p_Grid->m_WaypointList.size());
        const int s_DeclaredCount = static_cast<int>(p_Grid->m_nNodeCount);
        if (s_DeclaredCount > 0 && s_DeclaredCount <= s_ArrayCount) {
            return s_DeclaredCount;
        }
        return s_ArrayCount;
    }

    bool IsValidNodePos(const float4& p_Pos) {
        if (!std::isfinite(p_Pos.x) || !std::isfinite(p_Pos.y) || !std::isfinite(p_Pos.z)) {
            return false;
        }
        // Unused/placeholder nodes sit exactly at the origin.
        if (std::fabs(p_Pos.x) < 1e-4f && std::fabs(p_Pos.y) < 1e-4f && std::fabs(p_Pos.z) < 1e-4f) {
            return false;
        }
        return true;
    }

    SVector3 ToVec(const float4& p_Value) {
        return SVector3(p_Value.x, p_Value.y, p_Value.z);
    }

    float HorizontalDistance(const SVector3& p_A, const SVector3& p_B) {
        return std::hypot(p_A.x - p_B.x, p_A.y - p_B.y);
    }

    int FindNearestNodeImpl(const SReasoningGrid* p_Grid, const SVector3& p_Point, const float p_MaxDz, SVector3* p_NodePos) {
        const int s_Count = GetNodeCount(p_Grid);
        int s_Best = -1;
        float s_BestScore = c_Inf;
        for (int i = 0; i < s_Count; ++i) {
            const SGWaypoint* s_Node = p_Grid->GetNode(static_cast<unsigned short>(i));
            if (!s_Node || !IsValidNodePos(s_Node->vPos)) {
                continue;
            }
            const float s_Dz = std::fabs(s_Node->vPos.z - p_Point.z);
            if (p_MaxDz > 0.0f && s_Dz > p_MaxDz) {
                continue;
            }
            const float s_D2 = std::hypot(s_Node->vPos.x - p_Point.x, s_Node->vPos.y - p_Point.y);
            // Prefer same-floor nodes: a 1 m vertical mismatch counts like 1.5 m horizontally.
            const float s_Score = s_D2 + s_Dz * 1.5f;
            if (s_Score < s_BestScore) {
                s_BestScore = s_Score;
                s_Best = i;
            }
        }
        if (s_Best >= 0 && p_NodePos != nullptr) {
            *p_NodePos = ToVec(p_Grid->GetNode(static_cast<unsigned short>(s_Best))->vPos);
        }
        return s_Best;
    }

    // Edge validation: the neighbor must be in range, valid, and plausibly on the same
    // floor/stairs link (reject teleport-like vertical jumps).
    bool ValidEdge(const SReasoningGrid* p_Grid, const std::vector<uint8_t>& p_Valid, const int p_From, const int p_To, const int p_Count) {
        if (p_To < 0 || p_To >= p_Count || p_To == p_From || !p_Valid[static_cast<size_t>(p_To)]) {
            return false;
        }
        const float s_ZFrom = p_Grid->GetNode(static_cast<unsigned short>(p_From))->vPos.z;
        const float s_ZTo = p_Grid->GetNode(static_cast<unsigned short>(p_To))->vPos.z;
        return std::fabs(s_ZFrom - s_ZTo) <= 4.0f;
    }

    // -------------------------------------------------------------------------
    // Stealth model: live actor observers + learned trespass nodes
    // -------------------------------------------------------------------------
    // Detection is approximated with horizontal vision cones:
    //   enforcer (sees through current disguise): 18 m, 120 deg total, weight 12
    //   guard / security                         : 16 m, 110 deg total, weight 6
    //   civilian                                 :  9 m,  90 deg total, weight 2.5
    // Nodes inside a cone cost distance * (1 + risk); a small proximity bubble (1.5 m)
    // also costs something even behind an actor. This is deliberately conservative; the
    // game also uses line-of-sight raycasts, crouch, cover and noise which this does not
    // model yet, so the route is "low exposure", not a guarantee of never being spotted.

    std::string ToStdPath(const ZString& p_String) {
        return std::string(p_String.c_str(), p_String.size());
    }

    struct Observer {
        SVector3 m_Position{};
        SVector3 m_Forward{};
        float m_Range = 0.0f;
        float m_HalfFovCos = 1.0f;
        float m_Weight = 0.0f;
        bool m_Guard = false;
        bool m_Enforcer = false;
        std::string m_Name;
    };

    // Line-of-sight occlusion: a static-world raycast from the observer's eye to the
    // target point. If static geometry (walls, crates, closed doors, cars, floors) is hit
    // before the target, the actor cannot see that spot even if it is inside the cone.
    // Uses ZCollisionManager::RayCastClosestHit with the COLLIDE_WITH_STATIC ray layer.
    // Verified field offsets in ZRayQueryOutput: m_bHasHit at +46, m_nT at +32 (0..1 along
    // the ray).
    int g_LosRaycasts = 0;
    int g_LosBlocked = 0;

    bool HasLineOfSight(const SVector3& p_From, const SVector3& p_To) {
        ZCollisionManager* s_Collision = Globals::CollisionManager ? *Globals::CollisionManager : nullptr;
        if (!s_Collision) {
            return true;
        }
        ZRayQueryInput s_Input{};
        s_Input.m_vFrom = float4(p_From.x, p_From.y, p_From.z, 1.0f);
        s_Input.m_vTo = float4(p_To.x, p_To.y, p_To.z, 1.0f);
        s_Input.m_nRayFilter = 9; // eRayLayer_COLLIDE_WITH_STATIC
        s_Input.m_eType = ECollidablesType::ECST_STATIC_ONLY;
        s_Input.m_eRayDetailLevel = ERayDetailLevel::RAYDETAILS_NONE;
        ZRayQueryOutput s_Output{};
        const bool s_Returned = s_Collision->RayCastClosestHit(s_Input, &s_Output);
        const auto* s_Bytes = reinterpret_cast<const uint8_t*>(&s_Output);
        const bool s_HasHit = s_Bytes[46] != 0;
        float s_T = 1.0f;
        std::memcpy(&s_T, s_Bytes + 32, sizeof(s_T));
        ++g_LosRaycasts;
        // Ignore hits right at the ray origin (observer standing against geometry) and at
        // the very end (the target itself); anything in between blocks sight.
        if (s_Returned && s_HasHit && s_T > 0.04f && s_T < 0.94f) {
            ++g_LosBlocked;
            return false;
        }
        return true;
    }

    std::vector<Observer> CollectObservers() {
        std::vector<Observer> s_Observers;
        if (!Globals::ActorManager) {
            return s_Observers;
        }
        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
            ZActor* s_Actor = s_Entry.m_pInterfaceRef;
            if (!s_Actor || !s_Actor->IsAlive() || s_Actor->IsPacified()) {
                continue;
            }
            const bool s_Enforcer = static_cast<bool>(s_Actor->m_bIsActiveEnforcer);
            const bool s_Crowd = static_cast<bool>(s_Actor->m_bCrowdCharacter);
            if (s_Crowd && !s_Enforcer) {
                continue;
            }
            ZEntityRef s_Ref;
            s_Actor->GetID(s_Ref);
            ZSpatialEntity* s_Spatial = s_Ref ? s_Ref.QueryInterface<ZSpatialEntity>() : nullptr;
            if (!s_Spatial) {
                continue;
            }
            const SMatrix s_Matrix = s_Spatial->GetObjectToWorldMatrix();
            Observer s_Observer;
            s_Observer.m_Position = SVector3(s_Matrix.Trans.x, s_Matrix.Trans.y, s_Matrix.Trans.z);
            // Characters face local -YAxis; keep the horizontal heading for the vision cone.
            s_Observer.m_Forward = SVector3(-s_Matrix.YAxis.x, -s_Matrix.YAxis.y, 0.0f);
            const float s_FwdLength = s_Observer.m_Forward.Length();
            if (!(s_FwdLength > 0.01f)) {
                continue;
            }
            s_Observer.m_Forward.x /= s_FwdLength;
            s_Observer.m_Forward.y /= s_FwdLength;
            s_Observer.m_Forward.z = 0.0f;

            bool s_Guard = false;
            if (const ZGlobalOutfitKit* s_Kit = s_Actor->m_rOutfit.m_pInterfaceRef) {
                const int s_Category = static_cast<int>(s_Kit->m_eOutfitAICategory);
                const std::string s_Title = ToStdPath(s_Kit->m_sTitle);
                std::string s_Lower = s_Title;
                std::transform(s_Lower.begin(), s_Lower.end(), s_Lower.begin(), [](const unsigned char p_Char) { return static_cast<char>(std::tolower(p_Char)); });
                s_Guard = s_Kit->m_bAuthorityFigure || s_Kit->m_eOutfitType == EOutfitType::eOT_Guard ||
                    s_Category == 17 || s_Category == 21 || s_Category == 28 || s_Category == 32 || s_Category == 44 || s_Category == 53 || s_Category == 63 ||
                    s_Lower.find("guard") != std::string::npos || s_Lower.find("security") != std::string::npos || s_Lower.find("bodyguard") != std::string::npos;
            }
            s_Observer.m_Guard = s_Guard;
            s_Observer.m_Enforcer = s_Enforcer;
            constexpr float c_DegToRad = 0.017453292519943295f;
            if (s_Enforcer) {
                s_Observer.m_Range = 18.0f;
                s_Observer.m_HalfFovCos = std::cos(60.0f * c_DegToRad);
                s_Observer.m_Weight = 12.0f;
            }
            else if (s_Guard) {
                s_Observer.m_Range = 16.0f;
                s_Observer.m_HalfFovCos = std::cos(55.0f * c_DegToRad);
                s_Observer.m_Weight = 6.0f;
            }
            else {
                s_Observer.m_Range = 9.0f;
                s_Observer.m_HalfFovCos = std::cos(45.0f * c_DegToRad);
                s_Observer.m_Weight = 2.5f;
            }
            s_Observer.m_Name = ToStdPath(s_Actor->GetActorName());
            if (s_Observer.m_Name.empty()) {
                s_Observer.m_Name = ToStdPath(s_Actor->m_sActorName);
            }
            if (s_Observer.m_Name.empty()) {
                s_Observer.m_Name = "Unknown actor";
            }
            s_Observers.push_back(std::move(s_Observer));
        }
        return s_Observers;
    }

    // Risk at a world position. Detailed flags are optional so the A* loop only pays for
    // the number it needs.
    float ComputeRisk(
        const std::vector<Observer>& p_Observers,
        const SVector3& p_Position,
        Pathfinding::ExposureInfo* p_Info = nullptr,
        const bool p_LineOfSight = true
    ) {
        Pathfinding::ExposureInfo s_Info;
        s_Info.m_NearestObserverDistance = -1.0f;
        for (const Observer& s_Observer : p_Observers) {
            const float s_Dx = p_Position.x - s_Observer.m_Position.x;
            const float s_Dy = p_Position.y - s_Observer.m_Position.y;
            const float s_Dist = std::hypot(s_Dx, s_Dy);
            if (s_Info.m_NearestObserverDistance < 0.0f || s_Dist < s_Info.m_NearestObserverDistance) {
                s_Info.m_NearestObserverDistance = s_Dist;
            }
            if (s_Dist > s_Observer.m_Range || std::fabs(p_Position.z - s_Observer.m_Position.z) > 3.0f) {
                continue;
            }
            const float s_Cos = s_Dist > 0.35f ? (s_Dx * s_Observer.m_Forward.x + s_Dy * s_Observer.m_Forward.y) / s_Dist : 1.0f;
            bool s_InCone = s_Cos >= s_Observer.m_HalfFovCos;
            if (s_InCone && p_LineOfSight) {
                // Occlusion: raycast from the observer's eye to the target's torso height.
                const SVector3 s_Eye(s_Observer.m_Position.x, s_Observer.m_Position.y, s_Observer.m_Position.z + 1.55f);
                const SVector3 s_Target(p_Position.x, p_Position.y, p_Position.z + 1.25f);
                if (!HasLineOfSight(s_Eye, s_Target)) {
                    s_InCone = false;
                }
            }
            float s_Risk = 0.0f;
            if (s_InCone) {
                const float s_Closeness = 1.0f - s_Dist / s_Observer.m_Range;
                s_Risk = s_Observer.m_Weight * (0.35f + 0.65f * s_Closeness);
                if (s_Dist < 1.8f) {
                    s_Risk += s_Observer.m_Weight * 0.5f;
                }
                s_Info.m_InAnyCone = true;
                if (s_Observer.m_Enforcer) s_Info.m_InEnforcerCone = true;
                if (s_Observer.m_Guard) s_Info.m_InGuardCone = true;
                if (!s_Observer.m_Guard && !s_Observer.m_Enforcer) s_Info.m_InCivilianCone = true;
            }
            else if (s_Dist < 1.5f) {
                // Nearby actors can hear/brush past you even outside their cone.
                s_Risk = s_Observer.m_Weight * 0.25f;
            }
            if (s_Risk > 0.0f) {
                s_Info.m_Risk += s_Risk;
                if (s_Risk > s_Info.m_TopObserverRisk) {
                    s_Info.m_TopObserverRisk = s_Risk;
                    s_Info.m_TopObserver = s_Observer.m_Name;
                }
            }
        }
        if (p_Info != nullptr) {
            *p_Info = s_Info;
        }
        return s_Info.m_Risk;
    }

    // Learned trespass memory: node code 0 = unknown, 1 = legal, 2 = restricted.
    std::unordered_map<std::string, std::vector<uint8_t>> g_TrespassByOutfit;
    const SReasoningGrid* g_TrespassGrid = nullptr;

    std::string NormalizeOutfitKey(const std::string& p_Key) {
        return p_Key.empty() ? std::string("default") : p_Key;
    }

    std::vector<uint8_t>* GetTrespassMapForWrite(const SReasoningGrid* p_Grid, const std::string& p_OutfitKey, const int p_Count) {
        if (p_Grid == nullptr || p_Count <= 0) {
            return nullptr;
        }
        if (g_TrespassGrid != p_Grid) {
            g_TrespassByOutfit.clear();
            g_TrespassGrid = p_Grid;
        }
        if (g_TrespassByOutfit.size() > 12) {
            g_TrespassByOutfit.clear();
        }
        std::vector<uint8_t>& s_Map = g_TrespassByOutfit[NormalizeOutfitKey(p_OutfitKey)];
        if (static_cast<int>(s_Map.size()) != p_Count) {
            s_Map.assign(static_cast<size_t>(p_Count), 0);
        }
        return &s_Map;
    }

    const std::vector<uint8_t>* FindTrespassMap(const SReasoningGrid* p_Grid, const std::string& p_OutfitKey) {
        if (p_Grid == nullptr || g_TrespassGrid != p_Grid) {
            return nullptr;
        }
        const auto s_It = g_TrespassByOutfit.find(NormalizeOutfitKey(p_OutfitKey));
        return s_It == g_TrespassByOutfit.end() ? nullptr : &s_It->second;
    }

    // Exact trespass map: labels every nav node with the game's own disguise-zone /
    // ZTrespassingRuleEntity evaluation for the current outfit. Cached per grid + outfit
    // in memory and on disk (keyed by a hash of the nav node geometry), and built with a
    // small worker pool because the native zone query costs ~6 ms per node (~8 s for the
    // 1219 Freeform nodes on one thread, ~1 s with 8 threads).
    struct ExactMapEntry {
        std::vector<uint8_t> m_Map;
    };
    std::unordered_map<std::string, std::shared_ptr<ExactMapEntry>> g_ExactMapCache;
    std::atomic<bool> g_ExactBuilding{ false };

    uint64_t HashGridGeometry(const SReasoningGrid* p_Grid, const int p_Count) {
        uint64_t s_Hash = 1469598103934665603ull;
        auto s_Mix = [&s_Hash](const void* p_Data, const size_t p_Size) {
            const auto* s_Bytes = static_cast<const uint8_t*>(p_Data);
            for (size_t i = 0; i < p_Size; ++i) {
                s_Hash ^= s_Bytes[i];
                s_Hash *= 1099511628211ull;
            }
        };
        s_Mix(&p_Count, sizeof(p_Count));
        for (int i = 0; i < p_Count; ++i) {
            const SGWaypoint* s_Node = p_Grid->GetNode(static_cast<unsigned short>(i));
            const float s_Zero[3] = { 0.0f, 0.0f, 0.0f };
            if (s_Node && IsValidNodePos(s_Node->vPos)) {
                const float s_Pos[3] = { s_Node->vPos.x, s_Node->vPos.y, s_Node->vPos.z };
                s_Mix(s_Pos, sizeof(s_Pos));
            }
            else {
                s_Mix(s_Zero, sizeof(s_Zero));
            }
        }
        return s_Hash;
    }

    std::filesystem::path GetExactCacheDirectory() {
        wchar_t s_ExePath[MAX_PATH]{};
        const DWORD s_Len = GetModuleFileNameW(nullptr, s_ExePath, MAX_PATH);
        if (s_Len == 0) {
            return {};
        }
        std::filesystem::path s_Dir = std::filesystem::path(std::wstring(s_ExePath, s_Len)).parent_path() / "mods" / "HitmanMCP_cache";
        std::error_code s_Error;
        std::filesystem::create_directories(s_Dir, s_Error);
        return s_Dir;
    }

    std::string SanitizeCacheName(const std::string& p_Value) {
        std::string s_Out;
        s_Out.reserve(p_Value.size());
        for (const char s_Char : p_Value) {
            const bool s_Ok = (s_Char >= 'a' && s_Char <= 'z') || (s_Char >= 'A' && s_Char <= 'Z') ||
                (s_Char >= '0' && s_Char <= '9') || s_Char == '-' || s_Char == '_';
            s_Out.push_back(s_Ok ? s_Char : '_');
        }
        return s_Out;
    }

    bool LoadExactMapFromDisk(const uint64_t p_GeometryHash, const std::string& p_Outfit, const int p_Count, std::vector<uint8_t>& p_Map) {
        const std::filesystem::path s_Dir = GetExactCacheDirectory();
        if (s_Dir.empty()) {
            return false;
        }
        const std::string s_Name = "trespass_v1_" + std::to_string(p_GeometryHash) + "_" + SanitizeCacheName(p_Outfit) + ".bin";
        const std::filesystem::path s_Path = s_Dir / s_Name;
        std::ifstream s_File(s_Path, std::ios::binary);
        if (!s_File) {
            return false;
        }
        char s_Magic[8]{};
        uint32_t s_Count = 0;
        s_File.read(s_Magic, 8);
        s_File.read(reinterpret_cast<char*>(&s_Count), sizeof(s_Count));
        if (!s_File || std::memcmp(s_Magic, "HMCPTSP1", 8) != 0 || s_Count != static_cast<uint32_t>(p_Count)) {
            return false;
        }
        std::vector<uint8_t> s_Map(static_cast<size_t>(p_Count));
        s_File.read(reinterpret_cast<char*>(s_Map.data()), static_cast<std::streamsize>(s_Map.size()));
        if (!s_File || s_File.gcount() != static_cast<std::streamsize>(s_Map.size())) {
            return false;
        }
        p_Map = std::move(s_Map);
        return true;
    }

    void SaveExactMapToDisk(const uint64_t p_GeometryHash, const std::string& p_Outfit, const std::vector<uint8_t>& p_Map) {
        const std::filesystem::path s_Dir = GetExactCacheDirectory();
        if (s_Dir.empty()) {
            return;
        }
        const std::string s_Name = "trespass_v1_" + std::to_string(p_GeometryHash) + "_" + SanitizeCacheName(p_Outfit) + ".bin";
        const std::filesystem::path s_Path = s_Dir / s_Name;
        const std::filesystem::path s_Tmp = s_Dir / (s_Name + ".tmp");
        std::ofstream s_File(s_Tmp, std::ios::binary | std::ios::trunc);
        if (!s_File) {
            return;
        }
        const uint32_t s_Count = static_cast<uint32_t>(p_Map.size());
        s_File.write("HMCPTSP1", 8);
        s_File.write(reinterpret_cast<const char*>(&s_Count), sizeof(s_Count));
        s_File.write(reinterpret_cast<const char*>(p_Map.data()), static_cast<std::streamsize>(p_Map.size()));
        s_File.close();
        std::error_code s_Error;
        std::filesystem::rename(s_Tmp, s_Path, s_Error);
        if (s_Error) {
            std::filesystem::remove(s_Tmp, s_Error);
        }
    }

    std::vector<uint8_t> ComputeExactMap(const SReasoningGrid* p_Grid, const int p_Count) {
        struct NodeQuery { int m_Index; SVector3 m_Pos; };
        std::vector<NodeQuery> s_Nodes;
        s_Nodes.reserve(static_cast<size_t>(p_Count));
        for (int i = 0; i < p_Count; ++i) {
            const SGWaypoint* s_Node = p_Grid->GetNode(static_cast<unsigned short>(i));
            if (s_Node && IsValidNodePos(s_Node->vPos)) {
                s_Nodes.push_back({ i, ToVec(s_Node->vPos) });
            }
        }
        if (s_Nodes.empty()) {
            return {};
        }
        // Warm up the game's zone tree on the calling (game) thread so the worker threads
        // only read the already-initialized structure.
        {
            bool s_Queried = false;
            NativeState::IsTrespassingAt(s_Nodes[0].m_Pos, &s_Queried);
        }
        std::vector<uint8_t> s_Map(static_cast<size_t>(p_Count), 0);
        std::atomic<size_t> s_Next{ 0 };
        std::atomic<bool> s_AnyQueried{ false };
        const auto s_Worker = [&]() {
            for (;;) {
                const size_t s_I = s_Next.fetch_add(1, std::memory_order_relaxed);
                if (s_I >= s_Nodes.size()) {
                    return;
                }
                bool s_Queried = false;
                const bool s_Trespassing = NativeState::IsTrespassingAt(s_Nodes[s_I].m_Pos, &s_Queried);
                if (s_Queried) {
                    s_Map[static_cast<size_t>(s_Nodes[s_I].m_Index)] = s_Trespassing ? 2 : 1;
                    s_AnyQueried.store(true, std::memory_order_relaxed);
                }
            }
        };
        const unsigned s_Hardware = std::thread::hardware_concurrency();
        const int s_Threads = (std::max)(1, (std::min)(8, static_cast<int>(s_Hardware > 2 ? s_Hardware - 2 : 1)));
        if (s_Threads <= 1 || s_Nodes.size() < 32) {
            s_Worker();
        }
        else {
            std::vector<std::thread> s_Pool;
            s_Pool.reserve(static_cast<size_t>(s_Threads));
            for (int t = 0; t < s_Threads; ++t) {
                s_Pool.emplace_back(s_Worker);
            }
            for (std::thread& s_Thread : s_Pool) {
                if (s_Thread.joinable()) {
                    s_Thread.join();
                }
            }
        }
        if (!s_AnyQueried.load(std::memory_order_relaxed)) {
            return {};
        }
        return s_Map;
    }

    const std::vector<uint8_t>* GetExactTrespassMap(const SReasoningGrid* p_Grid, const std::string& p_OutfitKey, const int p_Count) {
        if (p_Grid == nullptr || p_Count <= 0 || !NativeState::IsTrespassExactAvailable()) {
            return nullptr;
        }
        const std::string s_Outfit = NormalizeOutfitKey(p_OutfitKey);
        const uint64_t s_GeometryHash = HashGridGeometry(p_Grid, p_Count);
        const std::string s_Key = std::to_string(reinterpret_cast<uintptr_t>(p_Grid)) + "|" + s_Outfit + "|" + std::to_string(s_GeometryHash);
        const auto s_Found = g_ExactMapCache.find(s_Key);
        if (s_Found != g_ExactMapCache.end() && s_Found->second && static_cast<int>(s_Found->second->m_Map.size()) == p_Count) {
            return &s_Found->second->m_Map;
        }
        std::vector<uint8_t> s_Map;
        bool s_Ok = LoadExactMapFromDisk(s_GeometryHash, s_Outfit, p_Count, s_Map);
        if (!s_Ok) {
            g_ExactBuilding.store(true, std::memory_order_relaxed);
            s_Map = ComputeExactMap(p_Grid, p_Count);
            g_ExactBuilding.store(false, std::memory_order_relaxed);
            s_Ok = !s_Map.empty();
            if (s_Ok) {
                SaveExactMapToDisk(s_GeometryHash, s_Outfit, s_Map);
            }
        }
        if (!s_Ok) {
            return nullptr;
        }
        auto s_Entry = std::make_shared<ExactMapEntry>();
        s_Entry->m_Map = std::move(s_Map);
        const auto s_Inserted = g_ExactMapCache.emplace(s_Key, std::move(s_Entry));
        return &s_Inserted.first->second->m_Map;
    }

    void ClearExactTrespassMap() {
        g_ExactMapCache.clear();
    }
}

namespace Pathfinding {
    bool IsAvailable() {
        const SReasoningGrid* s_Grid = GetGrid();
        return s_Grid != nullptr && GetNodeCount(s_Grid) > 0;
    }

    uint64_t GridIdentity() {
        return reinterpret_cast<uint64_t>(GetGrid());
    }

    nlohmann::json GridSummary() {
        const SReasoningGrid* s_Grid = GetGrid();
        auto s_Ptr = [](const void* p_P) -> std::string {
            char s_Buf[32]{};
            std::snprintf(s_Buf, sizeof(s_Buf), "0x%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p_P)));
            return s_Buf;
        };
        nlohmann::json s_Diag = {
            { "grid_source", s_Grid != nullptr ? (Globals::ActiveGrid != nullptr && *Globals::ActiveGrid == s_Grid ? "sdk_global" : "recovered_from_hitman_node") : "none" },
            { "globals_active_grid_slot", s_Ptr(Globals::ActiveGrid) },
            { "active_grid_value", s_Ptr(Globals::ActiveGrid != nullptr ? *Globals::ActiveGrid : nullptr) },
            { "grid_cache", s_Ptr(s_Grid) },
            { "background_scan_running", g_ScanRunning.load() },
            { "background_scan_result", g_ScanResult.load() },
            { "background_scan_bytes", static_cast<uint64_t>(g_ScanBytes.load()) },
            { "background_scan_started_at_ms", static_cast<uint64_t>(g_ScanStartedAt.load()) },
            { "background_scan_finished_at_ms", static_cast<uint64_t>(g_ScanFinishedAt.load()) }
        };
        if (Globals::HM5GridManager) {
            const ZGridNodeRef& s_Node = Globals::HM5GridManager->m_HitmanNode;
            s_Diag["hitman_node_ptr"] = s_Ptr(s_Node.GetNode());
            s_Diag["hitman_node_index"] = static_cast<int>(s_Node.m_nNodeIndex);
            s_Diag["hitman_node_sane"] = IsSaneNodePointer(s_Node.GetNode(), static_cast<int>(s_Node.m_nNodeIndex));
        }
        if (!s_Grid) {
            nlohmann::json s_Result = { { "available", false }, { "diagnostics", std::move(s_Diag) } };
            if (g_ScanRunning.load()) {
                s_Result["reason"] = "reasoning grid is loaded but its header is still being located in the background; retry shortly";
            }
            else if (g_ScanResult.load() != 0) {
                s_Result["reason"] = "reasoning grid header could not be located in memory (player node pointer may be stale); retrying when the player's grid node changes";
            }
            else {
                s_Result["reason"] = "reasoning grid is not available yet";
            }
            return s_Result;
        }

        const int s_Count = GetNodeCount(s_Grid);
        int s_ValidCount = 0;
        int s_WithEdges = 0;
        int s_EdgeCount = 0;
        float s_MinX = c_Inf, s_MinY = c_Inf, s_MinZ = c_Inf;
        float s_MaxX = -c_Inf, s_MaxY = -c_Inf, s_MaxZ = -c_Inf;
        std::vector<int> s_Layers;
        for (int i = 0; i < s_Count; ++i) {
            const SGWaypoint* s_Node = s_Grid->GetNode(static_cast<unsigned short>(i));
            if (!s_Node || !IsValidNodePos(s_Node->vPos)) {
                continue;
            }
            ++s_ValidCount;
            s_MinX = (std::min)(s_MinX, s_Node->vPos.x);
            s_MinY = (std::min)(s_MinY, s_Node->vPos.y);
            s_MinZ = (std::min)(s_MinZ, s_Node->vPos.z);
            s_MaxX = (std::max)(s_MaxX, s_Node->vPos.x);
            s_MaxY = (std::max)(s_MaxY, s_Node->vPos.y);
            s_MaxZ = (std::max)(s_MaxZ, s_Node->vPos.z);
            int s_Degree = 0;
            for (int k = 0; k < 8; ++k) {
                const int s_N = s_Node->Neighbors[k];
                if (s_N >= 0 && s_N < s_Count) {
                    ++s_Degree;
                }
            }
            if (s_Degree > 0) {
                ++s_WithEdges;
            }
            s_EdgeCount += s_Degree;
            if (std::find(s_Layers.begin(), s_Layers.end(), static_cast<int>(s_Node->nLayerIndex)) == s_Layers.end()) {
                s_Layers.push_back(static_cast<int>(s_Node->nLayerIndex));
            }
        }
        std::sort(s_Layers.begin(), s_Layers.end());
        return {
            { "available", s_Count > 0 },
            { "diagnostics", std::move(s_Diag) },
            { "node_count", s_Count },
            { "valid_nodes", s_ValidCount },
            { "nodes_with_edges", s_WithEdges },
            { "directed_edge_count", s_EdgeCount },
            { "layer_indices", s_Layers },
            { "grid_spacing", s_Grid->m_Properties.fGridSpacing },
            { "bounds_min", { { "x", s_MinX }, { "y", s_MinY }, { "z", s_MinZ } } },
            { "bounds_max", { { "x", s_MaxX }, { "y", s_MaxY }, { "z", s_MaxZ } } }
        };
    }

    int FindNearestNode(const SVector3& p_Point, const float p_MaxDz, SVector3* p_NodePos) {
        const SReasoningGrid* s_Grid = GetGrid();
        if (!s_Grid) {
            return -1;
        }
        return FindNearestNodeImpl(s_Grid, p_Point, p_MaxDz, p_NodePos);
    }

    bool FindPath(
        const SVector3& p_From,
        const SVector3& p_To,
        std::vector<SVector3>& p_Points,
        std::string* p_Error,
        const StealthOptions* p_Options,
        StealthReport* p_Report
    ) {
        const bool s_Stealth = p_Options != nullptr && p_Options->m_Enabled;
        const bool s_AvoidTrespass = p_Options != nullptr && p_Options->m_AvoidTrespass;
        const bool s_LineOfSight = p_Options == nullptr || p_Options->m_LineOfSight;
        const std::vector<SVector3> s_AvoidPoints = p_Options != nullptr ? p_Options->m_AvoidPoints : std::vector<SVector3>{};
        const float s_AvoidRadius = p_Options != nullptr ? p_Options->m_AvoidRadius : 1.0f;
        g_LosRaycasts = 0;
        g_LosBlocked = 0;
        StealthReport s_Report;
        s_Report.m_Enabled = s_Stealth;
        s_Report.m_LineOfSight = s_LineOfSight;
        auto s_Fail = [p_Error, p_Report, &s_Report](const std::string& p_Message) {
            if (p_Error != nullptr) {
                *p_Error = p_Message;
            }
            if (p_Report != nullptr) {
                *p_Report = s_Report;
            }
            return false;
        };
        p_Points.clear();
        const SReasoningGrid* s_Grid = GetGrid();
        if (!s_Grid) {
            return s_Fail("The reasoning grid (nav waypoint graph) is not available yet (still locating it after scene load, or this scene has no grid). Call nav_grid_info to check diagnostics.");
        }
        const int s_Count = GetNodeCount(s_Grid);
        if (s_Count <= 0) {
            return s_Fail("The reasoning grid has no nodes.");
        }

        const std::vector<uint8_t>* s_ExactMap = s_AvoidTrespass ? GetExactTrespassMap(s_Grid, p_Options->m_OutfitKey, s_Count) : nullptr;
        const std::vector<uint8_t>* s_TrespassMap = s_ExactMap;
        if (s_ExactMap != nullptr) {
            s_Report.m_TrespassExact = true;
            s_Report.m_TrespassSource = "exact_zones";
        }
        else if (s_AvoidTrespass) {
            s_TrespassMap = FindTrespassMap(s_Grid, p_Options->m_OutfitKey);
            s_Report.m_TrespassSource = "learned";
        }
        if (s_TrespassMap != nullptr && static_cast<int>(s_TrespassMap->size()) != s_Count) {
            s_TrespassMap = nullptr;
        }
        auto s_TrespassCode = [&](const int p_Node) -> uint8_t {
            if (s_TrespassMap == nullptr || p_Node < 0 || p_Node >= s_Count) {
                return 0;
            }
            return (*s_TrespassMap)[static_cast<size_t>(p_Node)];
        };
        if (s_TrespassMap != nullptr) {
            for (const uint8_t s_Code : *s_TrespassMap) {
                if (s_Code == 1) ++s_Report.m_KnownLegalNodes;
                else if (s_Code == 2) ++s_Report.m_KnownRestrictedNodes;
            }
        }

        const std::vector<Observer> s_Observers = s_Stealth ? CollectObservers() : std::vector<Observer>{};
        s_Report.m_ObserversConsidered = static_cast<int>(s_Observers.size());
        std::vector<float> s_RiskCache(static_cast<size_t>(s_Count), -1.0f);
        auto s_RiskOfNode = [&](const int p_Node) -> float {
            if (!s_Stealth) {
                return 0.0f;
            }
            float& s_Cached = s_RiskCache[static_cast<size_t>(p_Node)];
            if (s_Cached < 0.0f) {
                const SGWaypoint* s_Node = s_Grid->GetNode(static_cast<unsigned short>(p_Node));
                s_Cached = ComputeRisk(s_Observers, ToVec(s_Node->vPos), nullptr, s_LineOfSight);
            }
            return s_Cached;
        };

        std::vector<uint8_t> s_Valid(static_cast<size_t>(s_Count), 0);
        for (int i = 0; i < s_Count; ++i) {
            const SGWaypoint* s_Node = s_Grid->GetNode(static_cast<unsigned short>(i));
            s_Valid[static_cast<size_t>(i)] = (s_Node && IsValidNodePos(s_Node->vPos)) ? 1 : 0;
        }

        SVector3 s_StartNodePos{};
        int s_Start = FindNearestNodeImpl(s_Grid, p_From, 2.5f, &s_StartNodePos);
        if (s_Start < 0) {
            s_Start = FindNearestNodeImpl(s_Grid, p_From, 0.0f, &s_StartNodePos);
        }
        if (s_Start < 0) {
            return s_Fail("Could not find a reasoning-grid node near the start position.");
        }

        // Goal = ANY walkable node within c_GoalRadius of the target on a compatible floor,
        // whichever has the shortest walkable path from the player. This makes elevated /
        // off-grid targets (items on a counter, plank or table) snap to the nearest REACHABLE
        // node on the player's side instead of a node behind the counter or inside geometry.
        constexpr float c_GoalRadius = 2.0f;
        constexpr float c_GoalMaxDz = 1.6f;
        auto s_IsGoalNode = [&](const int p_Node) -> bool {
            if (p_Node < 0 || p_Node >= s_Count || !s_Valid[static_cast<size_t>(p_Node)]) {
                return false;
            }
            const float4& s_Pos = s_Grid->GetNode(static_cast<unsigned short>(p_Node))->vPos;
            if (std::fabs(s_Pos.z - p_To.z) > c_GoalMaxDz) {
                return false;
            }
            return std::hypot(s_Pos.x - p_To.x, s_Pos.y - p_To.y) <= c_GoalRadius;
        };

        std::vector<float> s_G(static_cast<size_t>(s_Count), c_Inf);
        std::vector<int> s_Came(static_cast<size_t>(s_Count), -1);
        std::vector<uint8_t> s_Closed(static_cast<size_t>(s_Count), 0);

        auto s_Heuristic = [&](const int p_Node) -> float {
            const float4& s_Pos = s_Grid->GetNode(static_cast<unsigned short>(p_Node))->vPos;
            const float s_Dx = s_Pos.x - p_To.x;
            const float s_Dy = s_Pos.y - p_To.y;
            // Full horizontal distance to the target: A* then prefers the reachable goal
            // candidate that minimizes walk cost + remaining distance, so it picks the node
            // nearest the target on the player's side (slightly overestimates by at most
            // c_GoalRadius, which is negligible on this small grid and gives better spots).
            return std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy);
        };

        using QueueEntry = std::pair<float, int>;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> s_Open;
        s_G[static_cast<size_t>(s_Start)] = 0.0f;
        s_Open.push({ s_Heuristic(s_Start), s_Start });

        bool s_Found = false;
        int s_Goal = -1;
        int s_Expanded = 0;
        int s_BlockedEdgesSkipped = 0;
        int s_AvoidedStuckNodes = 0;
        int s_FirstBlockedNode = -1;
        const float s_ExposureScale = p_Options != nullptr ? (std::max)(0.0f, p_Options->m_ExposureScale) : 1.0f;
        while (!s_Open.empty()) {
            const auto [s_F, s_Current] = s_Open.top();
            s_Open.pop();
            if (s_Closed[static_cast<size_t>(s_Current)]) {
                continue;
            }
            s_Closed[static_cast<size_t>(s_Current)] = 1;
            if (s_IsGoalNode(s_Current)) {
                s_Goal = s_Current;
                s_Found = true;
                break;
            }
            if (++s_Expanded > 200000) {
                break;
            }
            const SGWaypoint* s_Node = s_Grid->GetNode(static_cast<unsigned short>(s_Current));
            const float4 s_CurrentPos = s_Node->vPos;
            for (int k = 0; k < 8; ++k) {
                const int s_Neighbor = s_Node->Neighbors[k];
                if (!ValidEdge(s_Grid, s_Valid, s_Current, s_Neighbor, s_Count) || s_Closed[static_cast<size_t>(s_Neighbor)]) {
                    continue;
                }
                if (s_AvoidTrespass && s_TrespassCode(s_Neighbor) == 2 && s_TrespassCode(s_Current) != 2) {
                    ++s_BlockedEdgesSkipped;
                    if (s_FirstBlockedNode < 0) {
                        s_FirstBlockedNode = s_Neighbor;
                    }
                    continue;
                }
                const float4& s_NPos = s_Grid->GetNode(static_cast<unsigned short>(s_Neighbor))->vPos;
                if (!s_AvoidPoints.empty() && !s_IsGoalNode(s_Neighbor)) {
                    bool s_Avoided = false;
                    for (const SVector3& s_Avoid : s_AvoidPoints) {
                        if (std::fabs(s_NPos.z - s_Avoid.z) <= 1.5f &&
                            std::hypot(s_NPos.x - s_Avoid.x, s_NPos.y - s_Avoid.y) <= s_AvoidRadius) {
                            s_Avoided = true;
                            break;
                        }
                    }
                    if (s_Avoided) {
                        ++s_AvoidedStuckNodes;
                        continue;
                    }
                }
                const float s_Dx = s_NPos.x - s_CurrentPos.x;
                const float s_Dy = s_NPos.y - s_CurrentPos.y;
                const float s_Dz = s_NPos.z - s_CurrentPos.z;
                float s_Cost = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy + s_Dz * s_Dz);
                if (s_Stealth) {
                    const float s_Risk = s_RiskOfNode(s_Neighbor);
                    s_Cost *= 1.0f + (std::min)(s_Risk * s_ExposureScale, 49.0f);
                }
                const float s_Tentative = s_G[static_cast<size_t>(s_Current)] + s_Cost;
                if (s_Tentative < s_G[static_cast<size_t>(s_Neighbor)]) {
                    s_G[static_cast<size_t>(s_Neighbor)] = s_Tentative;
                    s_Came[static_cast<size_t>(s_Neighbor)] = s_Current;
                    s_Open.push({ s_Tentative + s_Heuristic(s_Neighbor), s_Neighbor });
                }
            }
        }

        s_Report.m_LosRaycasts = g_LosRaycasts;
        s_Report.m_LosBlocked = g_LosBlocked;

        if (!s_Found) {
            SVector3 s_NearestNodePos{};
            const int s_Nearest = FindNearestNodeImpl(s_Grid, p_To, 0.0f, &s_NearestNodePos);
            std::string s_NearestText = "none";
            if (s_Nearest >= 0) {
                s_NearestText = "(" + std::to_string(s_NearestNodePos.x) + ", " + std::to_string(s_NearestNodePos.y) + ", " +
                    std::to_string(s_NearestNodePos.z) + ")";
            }
            if (s_AvoidTrespass && s_BlockedEdgesSkipped > 0) {
                s_Report.m_BlockedByTrespass = true;
                std::string s_BlockedText = "unknown";
                if (s_FirstBlockedNode >= 0 && s_FirstBlockedNode < s_Count) {
                    const SVector3 s_BlockedPos = ToVec(s_Grid->GetNode(static_cast<unsigned short>(s_FirstBlockedNode))->vPos);
                    s_BlockedText = "(" + std::to_string(s_BlockedPos.x) + ", " + std::to_string(s_BlockedPos.y) + ", " + std::to_string(s_BlockedPos.z) + ")";
                    s_Report.m_BlockedNodePos = s_BlockedPos;
                    s_Report.m_HasBlockedNodePos = true;
                }
                s_Report.m_AvoidedTrespassEdges = s_BlockedEdgesSkipped;
                s_Report.m_Warnings.push_back("Avoided " + std::to_string(s_BlockedEdgesSkipped) + " edges into " +
                    (s_Report.m_TrespassExact ? std::string("trespass-zone nav nodes") : std::string("learned restricted nav nodes")));
                return s_Fail(
                    std::string("No route avoiding") + (s_Report.m_TrespassExact ? " trespass-zone (ZTrespassingRuleEntity) nav nodes" : " known restricted (trespassing) areas") +
                    " for your current outfit: the search skipped " +
                    std::to_string(s_BlockedEdgesSkipped) + " edge(s) into " + std::to_string(s_Report.m_KnownRestrictedNodes) +
                    (s_Report.m_TrespassExact ? " restricted nav node(s)" : " known restricted nav node(s)") +
                    "; the first blocked node is at " + s_BlockedText + ". The target (or the only route to it) is inside " +
                    (s_Report.m_TrespassExact ? "a disguise zone that is trespassing for this outfit." : "an area learned as trespassing for this outfit.") +
                    " Change into a suitable disguise, set avoid_trespass=false (or allow_trespass=true) to go anyway, or move the target to a legal spot."
                );
            }
            return s_Fail(
                "No reachable walkable grid node within " + std::to_string(static_cast<int>(c_GoalRadius)) + " m of (" +
                std::to_string(p_To.x) + ", " + std::to_string(p_To.y) + ", " + std::to_string(p_To.z) +
                "). The nearest grid node is at " + s_NearestText +
                " (different floor, non-walkable surface such as a counter/table, inside geometry, or a disconnected area). "
                "Pass a reachable floor position near the target."
            );
        }

        const SVector3 s_GoalNodePos = ToVec(s_Grid->GetNode(static_cast<unsigned short>(s_Goal))->vPos);

        std::vector<int> s_NodePath;
        for (int s_At = s_Goal; s_At >= 0; s_At = s_Came[static_cast<size_t>(s_At)]) {
            s_NodePath.push_back(s_At);
            if (s_At == s_Start) {
                break;
            }
        }
        std::reverse(s_NodePath.begin(), s_NodePath.end());

        // Stealth/exposure report for the chosen route.
        {
            SVector3 s_PrevPos = ToVec(s_Grid->GetNode(static_cast<unsigned short>(s_NodePath.front()))->vPos);
            for (size_t i = 0; i < s_NodePath.size(); ++i) {
                const SVector3 s_CurPos = ToVec(s_Grid->GetNode(static_cast<unsigned short>(s_NodePath[i]))->vPos);
                if (i > 0) {
                    const float s_EdgeX = s_CurPos.x - s_PrevPos.x;
                    const float s_EdgeY = s_CurPos.y - s_PrevPos.y;
                    const float s_EdgeZ = s_CurPos.z - s_PrevPos.z;
                    const float s_EdgeLen = std::sqrt(s_EdgeX * s_EdgeX + s_EdgeY * s_EdgeY + s_EdgeZ * s_EdgeZ);
                    s_Report.m_PathLength += s_EdgeLen;
                    if (s_Stealth) {
                        ExposureInfo s_Info;
                        ComputeRisk(s_Observers, s_CurPos, &s_Info, s_LineOfSight);
                        if (s_Info.m_Risk > 0.25f) {
                            ++s_Report.m_ExposedWaypoints;
                            s_Report.m_ExposureScore += s_Info.m_Risk * s_EdgeLen;
                            s_Report.m_MaxNodeRisk = (std::max)(s_Report.m_MaxNodeRisk, s_Info.m_Risk);
                        }
                        if (s_Info.m_TopObserverRisk > s_Report.m_TopObserverRisk) {
                            s_Report.m_TopObserverRisk = s_Info.m_TopObserverRisk;
                            s_Report.m_TopObserver = s_Info.m_TopObserver;
                        }
                    }
                }
                s_PrevPos = s_CurPos;
            }
            s_Report.m_AddedCost = (std::max)(0.0f, s_G[static_cast<size_t>(s_Goal)] - s_Report.m_PathLength);
            if (s_Report.m_ExposedWaypoints == 0) {
                s_Report.m_RiskLevel = "none";
            }
            else if (s_Report.m_ExposureScore >= 15.0f) {
                s_Report.m_RiskLevel = "high";
            }
            else if (s_Report.m_ExposureScore >= 5.0f) {
                s_Report.m_RiskLevel = "medium";
            }
            else {
                s_Report.m_RiskLevel = "low";
            }
            if (s_Stealth && s_Report.m_ExposedWaypoints > 0 && !s_Report.m_TopObserver.empty()) {
                s_Report.m_Warnings.push_back("Route passes through " + std::to_string(s_Report.m_ExposedWaypoints) +
                    " exposed nav node(s); highest risk observer: " + s_Report.m_TopObserver);
            }
            s_Report.m_AvoidedTrespassEdges = s_BlockedEdgesSkipped;
            s_Report.m_AvoidedStuckNodes = s_AvoidedStuckNodes;
            s_Report.m_TrespassExactBuilding = g_ExactBuilding.load(std::memory_order_relaxed);
            // Detour breakdown (C-19): shortest grid path ignoring stealth/trespass cost.
            {
                std::vector<float> s_PlainG(static_cast<size_t>(s_Count), c_Inf);
                std::vector<int> s_PlainCame(static_cast<size_t>(s_Count), -1);
                std::vector<uint8_t> s_PlainClosed(static_cast<size_t>(s_Count), 0);
                std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> s_PlainOpen;
                s_PlainG[static_cast<size_t>(s_Start)] = 0.0f;
                s_PlainOpen.push({ s_Heuristic(s_Start), s_Start });
                int s_PlainGoal = -1;
                int s_PlainExpanded = 0;
                while (!s_PlainOpen.empty()) {
                    const auto [s_PF, s_PCurrent] = s_PlainOpen.top();
                    (void)s_PF;
                    s_PlainOpen.pop();
                    if (s_PlainClosed[static_cast<size_t>(s_PCurrent)]) {
                        continue;
                    }
                    s_PlainClosed[static_cast<size_t>(s_PCurrent)] = 1;
                    if (s_IsGoalNode(s_PCurrent)) {
                        s_PlainGoal = s_PCurrent;
                        break;
                    }
                    if (++s_PlainExpanded > 200000) {
                        break;
                    }
                    const SGWaypoint* s_PNode = s_Grid->GetNode(static_cast<unsigned short>(s_PCurrent));
                    const float4 s_PCurrentPos = s_PNode->vPos;
                    for (int k = 0; k < 8; ++k) {
                        const int s_PNeighbor = s_PNode->Neighbors[k];
                        if (!ValidEdge(s_Grid, s_Valid, s_PCurrent, s_PNeighbor, s_Count) || s_PlainClosed[static_cast<size_t>(s_PNeighbor)]) {
                            continue;
                        }
                        const float4& s_PNPos = s_Grid->GetNode(static_cast<unsigned short>(s_PNeighbor))->vPos;
                        const float s_PDx = s_PNPos.x - s_PCurrentPos.x;
                        const float s_PDy = s_PNPos.y - s_PCurrentPos.y;
                        const float s_PDz = s_PNPos.z - s_PCurrentPos.z;
                        const float s_PCost = std::sqrt(s_PDx * s_PDx + s_PDy * s_PDy + s_PDz * s_PDz);
                        const float s_PTentative = s_PlainG[static_cast<size_t>(s_PCurrent)] + s_PCost;
                        if (s_PTentative < s_PlainG[static_cast<size_t>(s_PNeighbor)]) {
                            s_PlainG[static_cast<size_t>(s_PNeighbor)] = s_PTentative;
                            s_PlainCame[static_cast<size_t>(s_PNeighbor)] = s_PCurrent;
                            s_PlainOpen.push({ s_PTentative + s_Heuristic(s_PNeighbor), s_PNeighbor });
                        }
                    }
                }
                if (s_PlainGoal >= 0) {
                    float s_PlainLen = 0.0f;
                    for (int s_At = s_PlainGoal; s_At >= 0 && s_At != s_Start; s_At = s_PlainCame[static_cast<size_t>(s_At)]) {
                        const int s_Prev = s_PlainCame[static_cast<size_t>(s_At)];
                        if (s_Prev < 0) {
                            break;
                        }
                        const SVector3 s_A = ToVec(s_Grid->GetNode(static_cast<unsigned short>(s_Prev))->vPos);
                        const SVector3 s_B = ToVec(s_Grid->GetNode(static_cast<unsigned short>(s_At))->vPos);
                        s_PlainLen += std::sqrt((s_B.x - s_A.x) * (s_B.x - s_A.x) + (s_B.y - s_A.y) * (s_B.y - s_A.y) + (s_B.z - s_A.z) * (s_B.z - s_A.z));
                    }
                    s_Report.m_PlainPathLength = s_PlainLen;
                    s_Report.m_DetourDistance = (std::max)(0.0f, s_Report.m_PathLength - s_PlainLen);
                    s_Report.m_DetourRatio = s_PlainLen > 0.05f ? s_Report.m_PathLength / s_PlainLen : 1.0f;
                    if (s_Report.m_DetourRatio > 1.25f && s_Report.m_DetourDistance > 2.0f) {
                        std::string s_Why;
                        if (s_Stealth && s_Report.m_ExposedWaypoints > 0) {
                            s_Why += "stealth (avoiding " + std::to_string(s_Report.m_ExposedWaypoints) + " exposed nav node(s))";
                        }
                        if (s_BlockedEdgesSkipped > 0) {
                            if (!s_Why.empty()) s_Why += ", ";
                            s_Why += "trespass (" + std::to_string(s_BlockedEdgesSkipped) + " restricted edge(s) skipped)";
                        }
                        if (s_AvoidedStuckNodes > 0) {
                            if (!s_Why.empty()) s_Why += ", ";
                            s_Why += "avoiding " + std::to_string(s_AvoidedStuckNodes) + " node(s) near recent stuck spots";
                        }
                        if (s_Why.empty()) {
                            s_Why = "weighted A* costs";
                        }
                        char s_Ratio[32]{};
                        std::snprintf(s_Ratio, sizeof(s_Ratio), "%.2f", s_Report.m_DetourRatio);
                        s_Report.m_Warnings.push_back(
                            "Detour: route is " + std::to_string(s_Report.m_PathLength) + " m vs shortest " + std::to_string(s_PlainLen) +
                            " m (+" + std::to_string(s_Report.m_DetourDistance) + " m, x" + s_Ratio + ") because of " + s_Why +
                            "; exposure_score=" + std::to_string(s_Report.m_ExposureScore) + ", max_node_risk=" + std::to_string(s_Report.m_MaxNodeRisk));
                    }
                }
            }
        }

        // Emit nodes after the start node (the player is already near the start node).
        for (size_t i = 1; i < s_NodePath.size(); ++i) {
            p_Points.push_back(ToVec(s_Grid->GetNode(static_cast<unsigned short>(s_NodePath[i]))->vPos));
        }

        const SVector3 s_LastNode = p_Points.empty() ? s_StartNodePos : p_Points.back();
        const float s_FinalHorizontal = HorizontalDistance(s_LastNode, p_To);
        const float s_FinalDz = std::fabs(s_LastNode.z - p_To.z);
        // Only walk the exact last stretch when the requested point is actually ON the walkable
        // floor level near the grid (open floor). Elevated targets (items on counters/tables/
        // planks) or points deep inside obstacles are NOT appended: the path ends at the
        // reachable grid node and the walk reports snapped_to_node with the stand position.
        const bool s_WalkExactTarget = s_FinalDz <= 0.4f && s_FinalHorizontal <= 2.0f;
        if (s_WalkExactTarget) {
            if (s_FinalHorizontal > 0.05f) {
                p_Points.push_back(p_To);
            }
        }
        if (p_Points.empty()) {
            if (s_WalkExactTarget) {
                p_Points.push_back(p_To);
            }
            else {
                p_Points.push_back(s_GoalNodePos);
            }
        }
        if (p_Report != nullptr) {
            *p_Report = s_Report;
        }
        return true;
    }

    ExposureInfo EvaluateExposure(const SVector3& p_Position, const std::string& p_OutfitKey) {
        (void)p_OutfitKey;
        ExposureInfo s_Info;
        const std::vector<Observer> s_Observers = CollectObservers();
        ComputeRisk(s_Observers, p_Position, &s_Info, true);
        return s_Info;
    }

    std::vector<ObserverExposure> EvaluateObservers(const SVector3& p_Position, const bool p_LineOfSight) {
        std::vector<ObserverExposure> s_Result;
        const std::vector<Observer> s_Observers = CollectObservers();
        for (const Observer& s_Observer : s_Observers) {
            ObserverExposure s_Out;
            s_Out.m_Name = s_Observer.m_Name;
            s_Out.m_Position = s_Observer.m_Position;
            s_Out.m_Forward = s_Observer.m_Forward;
            s_Out.m_Range = s_Observer.m_Range;
            s_Out.m_HalfFovDeg = std::acos((std::max)(-1.0f, (std::min)(1.0f, s_Observer.m_HalfFovCos))) * 57.2957795f;
            s_Out.m_Guard = s_Observer.m_Guard;
            s_Out.m_Enforcer = s_Observer.m_Enforcer;
            const float s_Dx = p_Position.x - s_Observer.m_Position.x;
            const float s_Dy = p_Position.y - s_Observer.m_Position.y;
            s_Out.m_Distance = std::hypot(s_Dx, s_Dy);
            const bool s_SameFloor = std::fabs(p_Position.z - s_Observer.m_Position.z) <= 3.0f;
            if (s_Out.m_Distance <= s_Observer.m_Range && s_SameFloor) {
                const float s_Cos = s_Out.m_Distance > 0.35f ? (s_Dx * s_Observer.m_Forward.x + s_Dy * s_Observer.m_Forward.y) / s_Out.m_Distance : 1.0f;
                if (s_Cos >= s_Observer.m_HalfFovCos) {
                    bool s_InCone = true;
                    if (p_LineOfSight) {
                        const SVector3 s_Eye(s_Observer.m_Position.x, s_Observer.m_Position.y, s_Observer.m_Position.z + 1.55f);
                        const SVector3 s_Target(p_Position.x, p_Position.y, p_Position.z + 1.25f);
                        if (!HasLineOfSight(s_Eye, s_Target)) {
                            s_InCone = false;
                            s_Out.m_BeenOccluded = true;
                        }
                    }
                    s_Out.m_InCone = s_InCone;
                }
            }
            if (s_Out.m_InCone) {
                const float s_Closeness = 1.0f - s_Out.m_Distance / s_Observer.m_Range;
                s_Out.m_Risk = s_Observer.m_Weight * (0.35f + 0.65f * s_Closeness);
                if (s_Out.m_Distance < 1.8f) {
                    s_Out.m_Risk += s_Observer.m_Weight * 0.5f;
                }
            }
            else if (s_Out.m_Distance < 1.5f) {
                s_Out.m_Risk = s_Observer.m_Weight * 0.25f;
            }
            s_Result.push_back(std::move(s_Out));
        }
        std::sort(s_Result.begin(), s_Result.end(), [](const ObserverExposure& p_A, const ObserverExposure& p_B) {
            return p_A.m_Risk > p_B.m_Risk;
        });
        return s_Result;
    }

    void LearnTrespassAt(const SVector3& p_Position, const bool p_Restricted, const std::string& p_OutfitKey, const float p_Radius) {
        const SReasoningGrid* s_Grid = GetGrid();
        if (!s_Grid) {
            return;
        }
        const int s_Count = GetNodeCount(s_Grid);
        std::vector<uint8_t>* s_Map = GetTrespassMapForWrite(s_Grid, p_OutfitKey, s_Count);
        if (!s_Map) {
            return;
        }
        const float s_Radius = (std::max)(0.5f, p_Radius);
        const uint8_t s_Code = p_Restricted ? 2 : 1;
        for (int i = 0; i < s_Count; ++i) {
            const SGWaypoint* s_Node = s_Grid->GetNode(static_cast<unsigned short>(i));
            if (!s_Node || !IsValidNodePos(s_Node->vPos)) {
                continue;
            }
            if (std::fabs(s_Node->vPos.z - p_Position.z) > 2.5f) {
                continue;
            }
            if (std::hypot(s_Node->vPos.x - p_Position.x, s_Node->vPos.y - p_Position.y) <= s_Radius) {
                (*s_Map)[static_cast<size_t>(i)] = s_Code;
            }
        }
    }

    TrespassSummary GetTrespassSummary(const std::string& p_OutfitKey) {
        TrespassSummary s_Summary;
        s_Summary.m_OutfitKey = NormalizeOutfitKey(p_OutfitKey);
        s_Summary.m_ExactAvailable = NativeState::IsTrespassExactAvailable();
        const SReasoningGrid* s_Grid = GetGrid();
        if (!s_Grid) {
            return s_Summary;
        }
        const int s_Count = GetNodeCount(s_Grid);
        s_Summary.m_TotalNodes = s_Count;
        const std::vector<uint8_t>* s_Exact = GetExactTrespassMap(s_Grid, p_OutfitKey, s_Count);
        s_Summary.m_ExactBuilding = g_ExactBuilding.load(std::memory_order_relaxed);
        if (s_Exact != nullptr) {
            s_Summary.m_ExactUsed = true;
            for (const uint8_t s_Code : *s_Exact) {
                if (s_Code == 1) ++s_Summary.m_ExactLegalNodes;
                else if (s_Code == 2) ++s_Summary.m_ExactRestrictedNodes;
            }
        }
        const std::vector<uint8_t>* s_Map = FindTrespassMap(s_Grid, p_OutfitKey);
        if (!s_Map || static_cast<int>(s_Map->size()) != s_Count) {
            if (s_Summary.m_ExactUsed) {
                s_Summary.m_KnownLegalNodes = s_Summary.m_ExactLegalNodes;
                s_Summary.m_KnownRestrictedNodes = s_Summary.m_ExactRestrictedNodes;
            }
            return s_Summary;
        }
        for (const uint8_t s_Code : *s_Map) {
            if (s_Code == 1) ++s_Summary.m_KnownLegalNodes;
            else if (s_Code == 2) ++s_Summary.m_KnownRestrictedNodes;
        }
        if (s_Summary.m_ExactUsed) {
            s_Summary.m_KnownLegalNodes = s_Summary.m_ExactLegalNodes;
            s_Summary.m_KnownRestrictedNodes = s_Summary.m_ExactRestrictedNodes;
        }
        return s_Summary;
    }

    void ClearTrespassMemory() {
        g_TrespassByOutfit.clear();
        g_TrespassGrid = nullptr;
        ClearExactTrespassMap();
    }

    bool PrefetchExactTrespassMap(const std::string& p_OutfitKey) {
        const SReasoningGrid* s_Grid = GetGrid();
        if (!s_Grid) {
            return false;
        }
        const int s_Count = GetNodeCount(s_Grid);
        if (s_Count <= 0) {
            return false;
        }
        return GetExactTrespassMap(s_Grid, p_OutfitKey, s_Count) != nullptr;
    }
}
