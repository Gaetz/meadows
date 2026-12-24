#include <doctest/doctest.h>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/terrain/generation/TileBake.hpp"
#include "game/SaveGame.hpp"
#include "game/WorldIdentity.hpp"
#include "gameplay/save/SaveForms.hpp"
#include "gameplay/save/SaveState.hpp"

// A save pins the generated world it is played in (docs/ARCHITECTURE.md §6).

using game::WorldMatch;

namespace {

game::WorldIdentity worldOf(u32 seed) {
    render::terraingen::TileBakeParams params;
    params.worldSeed = seed;
    params.controls.seed = seed;
    return game::worldIdentityOf(params);
}

} // namespace

TEST_CASE("a world is its seed, its generators and their parameters") {
    render::terraingen::TileBakeParams params;
    params.worldSeed = 7;
    const game::WorldIdentity world = game::worldIdentityOf(params);
    CHECK(world.seed == 7);
    CHECK(world.key.size() == 16);
    CHECK(world.terrainVersion == render::terraingen::kTileBakeVersion);
    CHECK(game::worldIdentityOf(params).key == world.key);
    // A mod that moves the sea makes another world of the same seed.
    params.macro.seaLevel += 1.0f;
    CHECK(game::worldIdentityOf(params).key != world.key);
}

TEST_CASE("a save tells the world it was made in from the one of today") {
    const game::WorldIdentity world = worldOf(4242);
    gameplay::WorldStateForm saved;
    CHECK(game::matchWorld(saved, world) == WorldMatch::Unrecorded);
    CHECK_FALSE(game::recordedWorld(saved).has_value());

    game::recordWorld(world, saved);
    CHECK(game::matchWorld(saved, world) == WorldMatch::Same);
    CHECK(game::recordedWorld(saved)->seed == 4242);

    // Each generator is watched, the ones the map key does not cover too.
    for (int which = 0; which < 3; ++which) {
        game::WorldIdentity next = world;
        if (which == 0) {
            next.key = "0000000000000000";
        } else if (which == 1) {
            ++next.dungeonVersion;
        } else {
            ++next.planVersion;
        }
        CHECK(game::matchWorld(saved, next) == WorldMatch::Changed);
    }
}

TEST_CASE("the world record survives the save file, seed zero included") {
    data::FormTypeRegistry types;
    gameplay::registerSaveFormTypes(types);
    for (const u32 seed : { 0u, 1337u, 4294967295u }) {
        const game::WorldIdentity world = worldOf(seed);
        gameplay::WorldStateForm state;
        state.sandboxMap = true;
        game::recordWorld(world, state);
        data::Plugin plugin;
        plugin.id = *core::Guid::fromString(
            "77770000-0000-4000-8000-0000000000a1");
        plugin.name = "world-identity";
        plugin.records.push_back(gameplay::createRecord(
            state, *core::Guid::fromString(
                       "77770000-0000-4000-8000-0000000000a2")));
        const auto parsed = data::parsePluginToml(
            game::serializeSave(plugin, types), types, "world-identity");
        REQUIRE(parsed.has_value());
        data::FormDatabase forms;
        data::resolve({ &parsed.value() }, types, forms);
        u32 found = 0;
        data::forEach<gameplay::WorldStateForm>(
            forms, [&](const gameplay::WorldStateForm& form) {
                ++found;
                CHECK(form.worldSeed == seed);
                CHECK(game::matchWorld(form, world) == WorldMatch::Same);
            });
        CHECK(found == 1);
    }
}

TEST_CASE("a typed seed is a number, or a name") {
    CHECK(game::worldSeedFromText("1337") == 1337u);
    CHECK(game::worldSeedFromText("  1337 ") == 1337u);
    CHECK(game::worldSeedFromText("0") == 0u);
    CHECK(game::worldSeedFromText("4294967295") == 4294967295u);
    CHECK_FALSE(game::worldSeedFromText("").has_value());
    CHECK_FALSE(game::worldSeedFromText("  \t").has_value());
    // A name, a number too large, a number with a tail: hashed, stable.
    CHECK(game::worldSeedFromText("Brocéliande") ==
          game::worldSeedFromText(" Brocéliande "));
    CHECK(game::worldSeedFromText("Brocéliande") !=
          game::worldSeedFromText("broceliande"));
    CHECK(game::worldSeedFromText("4294967296").has_value());
    CHECK(game::worldSeedFromText("12abc") != 12u);
    CHECK(game::worldSeedFromText("-5").has_value());
}
