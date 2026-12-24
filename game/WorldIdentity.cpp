#include "game/WorldIdentity.hpp"

#include <charconv>
#include <format>

#include "engine/core/Hash.hpp"
#include "engine/dungeon/DungeonBake.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"
#include "engine/terrain/generation/TileBake.hpp"
#include "game/MapBaker.hpp"
#include "gameplay/save/SaveForms.hpp"

namespace game {

WorldIdentity worldIdentityOf(
    const render::terraingen::TileBakeParams& params) {
    WorldIdentity world;
    world.seed = params.worldSeed;
    world.terrainVersion = render::terraingen::kTileBakeVersion;
    world.continentVersion = render::terraingen::kContinentFormatVersion;
    world.dungeonVersion = dungeon::kDungeonBakeVersion;
    world.planVersion = kWorldPlanVersion;
    world.key = std::format("{:016x}", mapBakeKey(params, kMapTilesPerSide));
    return world;
}

void recordWorld(const WorldIdentity& world, gameplay::WorldStateForm& state) {
    state.worldSeed = world.seed;
    state.terrainVersion = world.terrainVersion;
    state.continentVersion = world.continentVersion;
    state.dungeonVersion = world.dungeonVersion;
    state.planVersion = world.planVersion;
    state.worldKey = world.key;
}

std::optional<WorldIdentity> recordedWorld(
    const gameplay::WorldStateForm& state) {
    if (state.worldKey.empty()) {
        return std::nullopt;
    }
    return WorldIdentity { .seed = state.worldSeed,
                           .terrainVersion = state.terrainVersion,
                           .continentVersion = state.continentVersion,
                           .dungeonVersion = state.dungeonVersion,
                           .planVersion = state.planVersion,
                           .key = state.worldKey };
}

WorldMatch matchWorld(const gameplay::WorldStateForm& saved,
                      const WorldIdentity& now) {
    const std::optional<WorldIdentity> then = recordedWorld(saved);
    if (!then) {
        return WorldMatch::Unrecorded;
    }
    // The key covers the terrain, its parameters and the continent; the
    // dungeons and the plans have their own versions.
    const bool same = then->seed == now.seed && then->key == now.key &&
                      then->dungeonVersion == now.dungeonVersion &&
                      then->planVersion == now.planVersion;
    return same ? WorldMatch::Same : WorldMatch::Changed;
}

std::optional<u32> worldSeedFromText(std::string_view text) {
    constexpr std::string_view kBlank = " \t\r\n";
    const size_t first = text.find_first_not_of(kBlank);
    if (first == std::string_view::npos) {
        return std::nullopt;
    }
    text = text.substr(first, text.find_last_not_of(kBlank) - first + 1);
    u32 number = 0;
    const char* const end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, number);
    if (error == std::errc {} && stop == end) {
        return number;
    }
    return core::fnv1a(text);
}

} // namespace game
