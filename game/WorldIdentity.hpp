#pragma once

#include <optional>
#include <string_view>

#include "engine/core/Defines.hpp"

namespace render::terraingen {
struct TileBakeParams;
}
namespace gameplay {
struct WorldStateForm;
}

// What a generated world IS (docs/ARCHITECTURE.md §6): the seed, and the
// generators that turned it into ground, villages and dungeons. A save
// carries it, because the world itself is never saved: it is made again.
// Headless.

namespace game {

// What is laid on a baked map by code that has no version of its own: the
// buildings of a village, the dungeon sites and their loadouts. Bump it when
// the same seed gives another plan.
constexpr u32 kWorldPlanVersion = 1;

struct WorldIdentity {
    u32 seed { 0 };
    u32 terrainVersion { 0 };   // kTileBakeVersion
    u32 continentVersion { 0 }; // kContinentFormatVersion
    u32 dungeonVersion { 0 };   // kDungeonBakeVersion
    u32 planVersion { 0 };      // kWorldPlanVersion
    // The bake key of its maps (mapBakeKey), in hexadecimal: the versions
    // above AND every generation parameter, a mod's included.
    str key;
};

WorldIdentity worldIdentityOf(const render::terraingen::TileBakeParams& params);

// The save's copy, both ways. nullopt = a save older than the record: it
// belongs to the data's seed, and nothing can be said of its generators.
void recordWorld(const WorldIdentity& world, gameplay::WorldStateForm& state);
std::optional<WorldIdentity> recordedWorld(
    const gameplay::WorldStateForm& state);

// Is the world a save was made in the one the generators give today?
enum class WorldMatch : u8 {
    Unrecorded, // an old save: trust it as it is
    Same,
    Changed // the ground, the villages or the dungeons may have moved
};
WorldMatch matchWorld(const gameplay::WorldStateForm& saved,
                      const WorldIdentity& now);

// The seed a player typed. A number that fits is that seed; any other text is
// hashed, spaces around it ignored, so a world can be named. nullopt = blank.
std::optional<u32> worldSeedFromText(std::string_view text);

} // namespace game
