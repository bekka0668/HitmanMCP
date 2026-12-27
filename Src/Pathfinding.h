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
        int m_KnownRestrictedNodes = 0;   // restricted nodes for this outfit (exact zones when available)
        int m_KnownLegalNodes = 0;
        bool m_TrespassExact = false;     // labels come from the game's ZTrespassingRuleEntity zones
        std::string m_TrespassSource = "learned"; // exact_zones / learned
        bool m_BlockedByTrespass = false; // no route without crossing a known restricted node
        std::string m_TopObserver;        // highest-risk observer on the chosen route
        float m_TopObserverRisk = 0.0f;
        std::vector<std::string> m_Warnings;
    };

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
}
