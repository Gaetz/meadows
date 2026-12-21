#pragma once

#include "engine/dungeon/DungeonBake.hpp"

// Shared parameters of the dungeon tests: small enough to bake in a moment,
// large enough to hold a void.

namespace dungeon_test {

inline dungeon::SpaceParams spaceParams(u32 seed) {
    dungeon::SpaceParams p;
    p.seed = seed;
    p.gridX = 10;
    p.gridZ = 10;
    p.floors = 3;
    return p;
}

inline dungeon::MissionParams missionParams(u32 seed) {
    dungeon::MissionParams p;
    p.seed = seed;
    p.nestedCycles = 2;
    p.maxDepth = 2;
    return p;
}

inline dungeon::DungeonParams bakeParams(u32 seed) {
    dungeon::DungeonParams p;
    p.seed = seed;
    p.space = spaceParams(seed);
    p.voxelSize = 1.8f; // coarse: keeps the test fast, the contract identical
    return p;
}

} // namespace dungeon_test
