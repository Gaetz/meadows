#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/PoiPlan.hpp"
#include "engine/terrain/generation/Settlements.hpp"

// Where a map's dungeons are (docs/DUNGEON-GEN.md §8): a pure function of
// what the map already holds — its landforms, its villages and how far
// gone they are, its heights. Each kind of dungeon has the place that
// explains it: a cave where water or rock opened the ground, a mine within
// a walk of the village that dug it, an ice cave above the snow line, a
// crypt under a village left to ruin, a barrow on a rise apart from the
// living. Same map, same sites, on every platform.

namespace render::terraingen {

// In the order of the dungeon themes a map draws from.
enum class DungeonKind : u8 { Cave, Mine, IceCave, Crypt, Barrow, Count };

struct DungeonSite {
    DungeonKind kind { DungeonKind::Cave };
    f32 x { 0.0f };
    f32 z { 0.0f };
    // The way the entrance faces: out along (sin theta, cos theta).
    f32 theta { 0.0f };
    u32 seed { 0 };     // the dungeon's own seed
    i32 village { -1 }; // Crypt, Mine: the village it belongs to
};

struct DungeonSiteParams {
    // How many of each kind a map may hold, in DungeonKind order.
    i32 perMap[static_cast<size_t>(DungeonKind::Count)] { 3, 2, 2, 3, 2 };
    f32 snowLine { 1250.0f }; // m: ice caves above, the others below
    f32 minSpacing { 500.0f }; // m between any two entrances
    // A mine lies this far from its village: a walk, not a yard.
    f32 mineMinDistance { 300.0f };
    f32 mineMaxDistance { 1200.0f };
    f32 cryptMinDecay { 0.3f }; // a village this far gone has a crypt
    f32 barrowClearance { 400.0f }; // m between a barrow and any village
};

// `villageDecay` holds one value per village (VillageState::decay);
// `heightAt` is the map's ground. Sites outside the map rect
// (minX, minZ, size) are never returned.
vector<DungeonSite> planDungeonSites(
    u32 mapSeed, const vector<PoiSite>& pois, const vector<Village>& villages,
    const vector<f32>& villageDecay,
    const std::function<f32(f32 x, f32 z)>& heightAt, f32 minX, f32 minZ,
    f32 size, const DungeonSiteParams& params);

// Moves a planned site onto the gentle ground nearest to it, on the fine
// terrain: steep ground is clad in cliff stone, and a doorway needs a few
// steps of floor before it. `heightAt` is the BAKED ground (the same every
// session); `wetAt` says where water stands — a lake bed is the flattest
// ground there is and must never win. The site then faces down whatever
// slope it stands on. False when nothing dry within `reach` is gentle
// enough: the least steep dry spot is taken (the site itself when all of
// it is wet).
bool settleDungeonSite(DungeonSite& site,
                       const std::function<f32(f32 x, f32 z)>& heightAt,
                       const std::function<bool(f32 x, f32 z)>& wetAt,
                       f32 reach = 120.0f, f32 clear = 9.0f);

} // namespace render::terraingen
