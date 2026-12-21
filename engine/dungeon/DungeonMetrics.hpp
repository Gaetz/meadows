#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"
#include "engine/dungeon/MeshExtract.hpp"
#include "engine/dungeon/MissionGraph.hpp"
#include "engine/dungeon/NavGrid.hpp"

// Objective readings of a baked dungeon (docs/DUNGEON-GEN.md §8): what the
// eye judges in a play session, as numbers a seed sweep can compare between
// two versions of the generator. Two families:
//   - structure, read from the mission graph (how much there is to decide);
//   - space, read from the nav grid and the density field (how OPEN the
//     dungeon is: how far the player sees, how tall the air is, how often a
//     walkway hangs over another floor).
// Pure and deterministic for its inputs; no clock in here (bake time is the
// caller's to measure, a baked result must replay bit for bit).

namespace dungeon {

struct DungeonMetrics {
    // Structure.
    u32 nodes { 0 };
    u32 edges { 0 };
    u32 cycles { 0 };       // independent loops: edges - nodes + 1
    u32 locks { 0 };        // locked edges
    u32 decisions { 0 };    // nodes with three exits or more
    u32 deadEnds { 0 };     // one-exit nodes other than entrance and goal
    u32 criticalPath { 0 }; // fewest edges entrance -> goal, keys honoured

    // Space.
    u32 walkableCells { 0 };  // nav levels
    f32 sightMean { 0.0f };   // meters of free view at eye height, 8 headings
    f32 sightP90 { 0.0f };
    f32 clearanceMax { 0.0f }; // tallest air above a walkable floor
    f32 tallShare { 0.0f };    // share of walkable cells under >= 6 m of air
    // Walkable cells standing on a thin deck with another walkable floor in
    // the air below (bridges, balconies) — as opposed to two galleries
    // stacked through solid rock.
    u32 overlookCells { 0 };

    u32 spaces { 0 };  // voids shared by several stations
    u32 bridges { 0 }; // mission edges carried across a void
    u32 sights { 0 };      // sight lines the layout built
    u32 sightsClear { 0 }; // of those, lines of unbroken air
    u32 triangles { 0 }; // filled by bakeDungeon from the cell meshes
    u32 layouts { 0 };   // layouts drawn before one passed every check
};

DungeonMetrics measureMission(const MissionGraph& mission);

// Adds the space readings to `metrics`. `density` is the field the grid was
// baked from, `margin` its distance-bound slack (DensityField::margin).
void measureSpace(DungeonMetrics& metrics, const NavGrid& grid,
                  const DensityFn& density, f32 margin = 1.0f);

// One line per reading, for logs and the editor panel.
str toText(const DungeonMetrics& metrics);

// Vertical cut of the field along the XZ segment a -> b, top row first:
// '#' rock, ' ' air. The per-floor ASCII map of SpaceGraph cannot show a
// void; this can.
str sectionAscii(const DensityFn& density, const Vec3& a, const Vec3& b,
                 f32 yMin, f32 yMax, f32 step);

} // namespace dungeon
