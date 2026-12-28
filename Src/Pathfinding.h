#pragma once

#include <nlohmann/json.hpp>

#include <Glacier/ZMath.h>

#include <string>
#include <vector>

// In-process A* pathfinding over the game's own reasoning grid (SReasoningGrid), the
// same waypoint graph HITMAN's AI uses for walking. Lets tools route around walls,
// cars, barriers and across floors/stairs instead of walking blindly in straight lines.
namespace Pathfinding {
    struct StealthOptions {
        bool m_Enabled = false;          // risk-weighted A* around actor vision cones
        bool m_AvoidTrespass = false;    // block nav nodes learned as restricted for OutfitKey
        bool m_LineOfSight = true;       // occlusion raycasts: walls/cover block vision cones
        float m_ExposureScale = 1.0f;    // node cost = distance * (1 + risk * scale)
        std::string m_OutfitKey;         // current outfit kit id (for learned trespass nodes)
        // Nav nodes near these points are avoided (except goal nodes) - used to route around
        // waypoints where the walk controller recently got stuck (crates, stair corners...).
        std::vector<SVector3> m_AvoidPoints;
        float m_AvoidRadius = 1.0f;
    };

    struct StealthReport {
        bool m_Enabled = false;
        bool m_LineOfSight = true;        // occlusion raycasts were enabled
        int m_LosRaycasts = 0;            // observer->node line-of-sight raycasts fired
        int m_LosBlocked = 0;             // of those, blocked by static world geometry
        std::string m_RiskLevel = "none"; // none / low / medium / high
        int m_ObserversConsidered = 0;    // living real actors near the route
        int m_ExposedWaypoints = 0;       // path nodes inside someone's vision cone
        float m_ExposureScore = 0.0f;     // sum(risk * edge length) over exposed path nodes
        float m_MaxNodeRisk = 0.0f;
        float m_PathLength = 0.0f;
        float m_AddedCost = 0.0f;         // weighted cost - path length
        float m_PlainPathLength = 0.0f;   // shortest path length ignoring stealth/trespass cost
        float m_DetourDistance = 0.0f;    // m_PathLength - m_PlainPathLength
        float m_DetourRatio = 1.0f;       // m_PathLength / m_PlainPathLength
        int m_AvoidedTrespassEdges = 0;   // edges skipped because they enter restricted nodes
        int m_AvoidedStuckNodes = 0;      // nav nodes skipped due to m_AvoidPoints
        int m_KnownRestrictedNodes = 0;   // restricted nodes for this outfit (exact zones when available)
        int m_KnownLegalNodes = 0;
        bool m_TrespassExact = false;     // labels come from the game's ZTrespassingRuleEntity zones
        bool m_TrespassExactBuilding = false; // exact zone map is being built (learned fallback used now)
        std::string m_TrespassSource = "learned"; // exact_zones / learned
        bool m_BlockedByTrespass = false; // no route without crossing a known restricted node
        SVector3 m_BlockedNodePos{};
        bool m_HasBlockedNodePos = false;
        std::string m_TopObserver;        // highest-risk observer on the chosen route
        float m_TopObserverRisk = 0.0f;
        std::vector<std::string> m_Warnings;
    };

    // Per-actor observer exposure for get_area_intel / live state (C-25/C-26).
    struct ObserverExposure {
        std::string m_Name;
        SVector3 m_Position{};
        SVector3 m_Forward{};
        float m_Range = 0.0f;
        float m_HalfFovDeg = 0.0f;
        bool m_Guard = false;
        bool m_Enforcer = false;
        bool m_InCone = false;      // inside cone and (if line-of-sight enabled) not occluded
        bool m_BeenOccluded = false; // inside cone but blocked by geometry
        float m_Distance = 0.0f;
        float m_Risk = 0.0f;
    };
    std::vector<ObserverExposure> EvaluateObservers(const SVector3& p_Position, bool p_LineOfSight = true);

    struct ExposureInfo {
        float m_Risk = 0.0f;
        bool m_InAnyCone = false;
        bool m_InGuardCone = false;
        bool m_InEnforcerCone = false;
        bool m_InCivilianCone = false;
        float m_NearestObserverDistance = -1.0f;
        std::string m_TopObserver;
        float m_TopObserverRisk = 0.0f;
    };

    struct TrespassSummary {
        std::string m_OutfitKey;
        int m_KnownLegalNodes = 0;
        int m_KnownRestrictedNodes = 0;
        int m_TotalNodes = 0;
        bool m_ExactAvailable = false;   // game's ZTrespassingRuleEntity zone evaluation is available
        bool m_ExactUsed = false;        // counts below came from the exact zone evaluation
        bool m_ExactBuilding = false;    // exact map is currently being prefetched
        int m_ExactLegalNodes = 0;
        int m_ExactRestrictedNodes = 0;
    };

    // True when the active scene's reasoning grid is loaded and usable.
    bool IsAvailable();

    // Identity (address) of the currently resolved reasoning grid; changes when the scene
    // is reloaded/restarted. 0 when no grid is available. Used to detect mission restarts.
    uint64_t GridIdentity();

    // Debug/introspection summary: node count, valid nodes, grid spacing, bounds, layers.
    nlohmann::json GridSummary();

    // Computes a walkable waypoint path from p_From to p_To (world coordinates, metres).
    // p_To's Z selects the floor. The returned points exclude the starting node; if the
    // target point is within reach of its nearest grid node the exact target is appended
    // as the final waypoint. Returns false and fills p_Error on failure.
    //
    // When p_Options->m_Enabled is set, A* adds a cost multiplier on nodes inside the
    // vision cones of nearby living actors (enforcers/guards weighted heavily, civilians
    // lightly) and, when m_AvoidTrespass is set, refuses to enter nav nodes that were
    // learned as restricted for the current outfit. p_Report (optional) receives details.
    bool FindPath(
        const SVector3& p_From,
        const SVector3& p_To,
        std::vector<SVector3>& p_Points,
        std::string* p_Error = nullptr,
        const StealthOptions* p_Options = nullptr,
        StealthReport* p_Report = nullptr
    );

    // Nearest valid reasoning-grid node to p_Point. When p_MaxDz > 0 only nodes within
    // that vertical distance are considered (so the right floor is chosen).
    int FindNearestNode(const SVector3& p_Point, float p_MaxDz, SVector3* p_NodePos = nullptr);

    // Live exposure of a world position to nearby actors' vision cones. Uses the same
    // observer model as stealth pathfinding, so the walk controller can decide to wait
    // when the next stretch is watched.
    ExposureInfo EvaluateExposure(const SVector3& p_Position, const std::string& p_OutfitKey = {});

    // Records that the nav nodes around p_Position are restricted (p_Restricted=true) or
    // legal for p_OutfitKey. Called from get_situation and the walk controller while the
    // player's live trespassing flag is known. Memory is per scene/grid and resets when
    // the grid changes.
    void LearnTrespassAt(const SVector3& p_Position, bool p_Restricted, const std::string& p_OutfitKey, float p_Radius = 2.5f);
    TrespassSummary GetTrespassSummary(const std::string& p_OutfitKey);
    void ClearTrespassMemory();
    // Force-build the exact zone map for the current grid + outfit now (parallelized, with
    // an on-disk cache per scene/outfit). Called after outfit changes to move the cost out
    // of the next get_situation; returns true when the exact map is ready.
    bool PrefetchExactTrespassMap(const std::string& p_OutfitKey);
}
