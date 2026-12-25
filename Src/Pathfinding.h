#pragma once

#include <nlohmann/json.hpp>

#include <Glacier/ZMath.h>

#include <string>
#include <vector>

// In-process A* pathfinding over the game's own reasoning grid (SReasoningGrid), the
// same waypoint graph HITMAN's AI uses for walking. Lets tools route around walls,
// cars, barriers and across floors/stairs instead of walking blindly in straight lines.
namespace Pathfinding {
    // True when the active scene's reasoning grid is loaded and usable.
    bool IsAvailable();

    // Debug/introspection summary: node count, valid nodes, grid spacing, bounds, layers.
    nlohmann::json GridSummary();

    // Computes a walkable waypoint path from p_From to p_To (world coordinates, metres).
    // p_To's Z selects the floor. The returned points exclude the starting node; if the
    // target point is within reach of its nearest grid node the exact target is appended
    // as the final waypoint. Returns false and fills p_Error on failure.
    bool FindPath(
        const SVector3& p_From,
        const SVector3& p_To,
        std::vector<SVector3>& p_Points,
        std::string* p_Error = nullptr
    );

    // Nearest valid reasoning-grid node to p_Point. When p_MaxDz > 0 only nodes within
    // that vertical distance are considered (so the right floor is chosen).
    int FindNearestNode(const SVector3& p_Point, float p_MaxDz, SVector3* p_NodePos = nullptr);
}
