#include <doctest/doctest.h>

#include <filesystem>
#include <memory>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/forms/GrassForms.hpp"
#include "data/forms/LandscapeForms.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/render/landscape/GrassSystem.hpp"
#include "world/terrain/GrassFloraBuilder.hpp"
#include "world/worldspace/WorldForms.hpp"

// The grass scatter's RNG draw order and placement math are a contract:
// revisited meadows must be identical, and a refactor of scatterGrass is
// provably output-preserving only if the raw instance bytes do not move.
// Same harness as the prop scatter golden (VegetationScatterTest).

namespace {

using render::GrassSystem;

u64 hashInstances(const vector<GrassSystem::Instance>& instances) {
    u64 h = 1469598103934665603ull; // FNV-1a offset basis
    const auto mix = [&](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            h ^= bytes[i];
            h *= 1099511628211ull;
        }
    };
    const u64 count = instances.size();
    mix(&count, sizeof(count));
    for (const GrassSystem::Instance& instance : instances) {
        mix(&instance.root, sizeof(Vec4));
        mix(&instance.packed, sizeof(Vec4));
    }
    return h;
}

// Two of each tier: enough to draw from, and nothing of the game's data.
render::GrassScatterTuning testTuning() {
    auto flora = std::make_shared<render::GrassFlora>();
    flora->species = {
        { .height = 0.5f },
        { .height = 0.8f,
          .head = render::GrassHead::Ear,
          .headShare = 0.4f,
          .abundance = 0.7f },
        { .tier = render::GrassTier::Turf, .height = 0.08f },
        { .tier = render::GrassTier::Turf,
          .height = 0.05f,
          .abundance = 0.5f,
          .temperature = { 0.5f, 2.0f } },
    };
    render::GrassScatterTuning tuning;
    tuning.flora = std::move(flora);
    return tuning;
}

u32 traitsOf(const GrassSystem::Instance& instance) {
    return static_cast<u32>(instance.packed.w);
}

} // namespace

TEST_CASE("grass scatter: deterministic and populated") {
    render::TerrainParams params; // seed 1337, pure procedural
    const render::GrassScatterTuning tuning = testTuning();
    u64 total = 0;
    for (i32 c = -4; c <= 4; c += 2) {
        const auto tufts = render::scatterGrass(params, tuning, c, -c + 1);
        const auto again = render::scatterGrass(params, tuning, c, -c + 1);
        CHECK(hashInstances(tufts) == hashInstances(again));
        total += tufts.size();
    }
    CHECK(total > 0);
}

TEST_CASE("grass scatter: instance buffers are frozen (golden)") {
    // Golden hash over the raw instance bytes of a chunk sample. An
    // INTENTIONAL tuning change re-captures it (print below); an
    // accidental one is what this test exists to catch. ONE value for
    // every platform (docs/DETERMINISM.md): a toolchain where it moves
    // has a construct to fix, not a golden of its own.
    render::TerrainParams params;
    const render::GrassScatterTuning tuning = testTuning();
    u64 h = 1469598103934665603ull;
    for (i32 c = -4; c <= 4; c += 2) {
        const u64 chunkHash =
            hashInstances(render::scatterGrass(params, tuning, c, -c + 1));
        h ^= chunkHash;
        h *= 1099511628211ull;
    }
    MESSAGE("grass scatter golden hash: " << h);
    CHECK(h == 25540959870634477ull);
}

TEST_CASE("grass scatter: a tuft's lanes hold what was put in them") {
    render::TerrainParams params;
    const render::GrassScatterTuning tuning = testTuning();
    u32 tall = 0;
    u32 turf = 0;
    u32 bearing = 0;
    for (i32 c = -4; c <= 4; c += 2) {
        for (const auto& tuft : render::scatterGrass(params, tuning, c, 0)) {
            for (i32 lane = 0; lane < 4; ++lane) {
                const f32 value = tuft.packed[lane];
                REQUIRE(value >= 0.0f);
                REQUIRE(value < 16777216.0f);
                REQUIRE(value == static_cast<f32>(static_cast<u32>(value)));
            }
            const u32 traits = traitsOf(tuft);
            const u32 kind = traits & 15u;
            const bool isTurf = (traits >> 6) & 1u;
            REQUIRE(kind < tuning.flora->species.size());
            const auto& species = tuning.flora->species[kind];
            REQUIRE((species.tier == render::GrassTier::Turf) == isTurf);
            // Species 3 wants a heat this world does not have.
            REQUIRE(kind != 3u);
            REQUIRE(tuft.root.w <= species.height);
            REQUIRE(tuft.root.w > 0.0f);
            const bool bears = (traits >> 4) & 1u;
            REQUIRE((!bears || species.headShare > 0.0f));
            (isTurf ? turf : tall)++;
            bearing += bears ? 1u : 0u;
        }
    }
    CHECK(tall > 0);
    CHECK(turf > 0);
    CHECK(bearing > 0);
    // Without a flora, nothing grows.
    CHECK(render::scatterGrass(params, {}, 0, 0).empty());
}

TEST_CASE("grass flora: something tall and something short lives in every "
          "biome") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    data::registerLandscapeFormTypes(types);
    data::registerGrassFormTypes(types);
    world::registerWorldFormTypes(types);
    const auto folder = std::filesystem::path(__FILE__).parent_path()
                            .parent_path() /
                        "game" / "data" / "base";
    if (!std::filesystem::exists(folder)) {
        MESSAGE("game data not beside the test: skipped");
        return;
    }
    const auto grass = data::loadPluginFile(folder / "grass.toml", types);
    const auto land = data::loadPluginFile(folder / "landscape.toml", types);
    REQUIRE(grass.has_value());
    REQUIRE(land.has_value());
    data::FormDatabase forms;
    data::resolve({ &*land, &*grass }, types, forms);
    const auto flora = world::buildGrassFlora(forms);
    CHECK(flora->species.size() > 8);
    CHECK(flora->species.size() <= render::kGrassSpeciesCount);

    vector<const world::BiomeForm*> biomes;
    data::forEach<world::BiomeForm>(
        forms, [&](const world::BiomeForm& form) { biomes.push_back(&form); });
    CHECK(biomes.size() > 5);
    const auto best = [&](render::GrassTier tier,
                          const render::GrassClimate& climate) {
        f32 most = 0.0f;
        for (const auto& species : flora->species) {
            if (species.tier == tier) {
                most = glm::max(most, render::grassHabitat(species, climate));
            }
        }
        return most;
    };
    for (const world::BiomeForm* biome : biomes) {
        for (const f32 forest : { 0.0f, 0.5f, 1.0f }) {
            // Low ground, and the slopes the alpine grounds begin at.
            for (const f32 altitude : { -600.0f, -250.0f, -150.0f }) {
                const render::GrassClimate climate {
                    .temperature = biome->temperature,
                    .wetness = biome->wetness,
                    .forest = forest,
                    .altitude = altitude
                };
                INFO(biome->displayName, " forest ", forest, " altitude ",
                     altitude);
                CHECK(best(render::GrassTier::Tall, climate) > 0.05f);
                CHECK(best(render::GrassTier::Turf, climate) > 0.05f);
            }
        }
    }
}
