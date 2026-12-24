#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/forms/LandscapeForms.hpp"
#include "data/forms/TreeForms.hpp"
#include "data/plugins/EditSession.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "world/terrain/TreeFloraBuilder.hpp"
#include "world/worldspace/WorldForms.hpp"

// The generated trees (docs/PAYSAGE.md §1.7), on many seeds: the hard rules
// every species obeys, whatever its record says.

namespace {

using render::GrownPlant;
using render::LeafShape;
using render::MeshData;
using render::MeshVertex;
using render::TreeHabit;
using render::TreeSpeciesParams;

struct Named {
    str name;
    TreeSpeciesParams species;
};

// One of each habit, plain and pushed to its bounds.
vector<Named> kinds() {
    TreeSpeciesParams broad;
    TreeSpeciesParams slender;
    slender.crownWidth = 0.3f;
    slender.leader = 0.95f;
    slender.droop = 1.2f;
    slender.leafShape = LeafShape::Toothed;
    TreeSpeciesParams conifer;
    conifer.habit = TreeHabit::Conifer;
    conifer.crownBase = 0.08f;
    conifer.crownPeak = 0.06f;
    conifer.crownWidth = 0.4f;
    conifer.leafShape = LeafShape::Needles;
    TreeSpeciesParams pine = conifer;
    pine.crownBase = 0.5f;
    pine.crownLumps = 0.5f;
    pine.bare = 0.4f;
    pine.leafShape = LeafShape::Tufts;
    TreeSpeciesParams shrub;
    shrub.habit = TreeHabit::Shrub;
    shrub.height = 1.6f;
    shrub.heightVariety = 0.6f;
    shrub.trunkRadius = 0.05f;
    shrub.crownBase = 0.03f;
    shrub.crownWidth = 1.4f;
    shrub.sprigLength = 0.4f;
    shrub.leafLength = 0.06f;
    shrub.leafShape = LeafShape::Rounded;
    // Every knob of the wood and the crown away from its default.
    TreeSpeciesParams odd;
    odd.lean = 1.0f;
    odd.fineness = 1.8f;
    odd.thinning = 3.0f;
    odd.woodSides = 12;
    odd.woodCurves = 2;
    odd.woodBends = 1.0f;
    odd.woodKinks = 1.0f;
    odd.woodUneven = 1.0f;
    odd.flare = 2.0f;
    odd.flareHeight = 12.0f;
    odd.flareLobes = 8;
    odd.lightSeeking = 0.7f;
    odd.sprigVariety = 1.0f;
    odd.leafVariety = 0.8f;
    TreeSpeciesParams solid;
    solid.solid = true;
    solid.solidLumps = 14;
    return { { "broad", broad },     { "slender", slender },
             { "conifer", conifer }, { "pine", pine },
             { "shrub", shrub },     { "odd", odd },
             { "solid", solid } };
}

constexpr u32 kSeeds = 60;

bool finite(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool isSprig(const MeshVertex& v) {
    return v.uv.x < render::propenc::kSprigThreshold;
}

} // namespace

TEST_CASE("grown trees: the same seed gives the same mesh, bit for bit") {
    for (const Named& kind : kinds()) {
        CAPTURE(kind.name);
        const auto mesh = [&](u32 seed) {
            return render::plantMesh(render::growPlant(seed, kind.species),
                                     kind.species, seed, 2, 3);
        };
        const MeshData a = mesh(11);
        const MeshData b = mesh(11);
        const MeshData c = mesh(12);
        REQUIRE(a.vertices.size() == b.vertices.size());
        CHECK(std::memcmp(a.vertices.data(), b.vertices.data(),
                          a.vertices.size() * sizeof(MeshVertex)) == 0);
        CHECK(a.indices == b.indices);
        CHECK((a.vertices.size() != c.vertices.size() ||
               std::memcmp(a.vertices.data(), c.vertices.data(),
                           a.vertices.size() * sizeof(MeshVertex)) != 0));
    }
}

TEST_CASE("grown trees: every vertex is sound, at every level") {
    for (const Named& kind : kinds()) {
        CAPTURE(kind.name);
        for (u32 seed = 0; seed < kSeeds; ++seed) {
            CAPTURE(seed);
            const GrownPlant plant = render::growPlant(seed, kind.species);
            for (u32 level = 0; level < 5; ++level) {
                CAPTURE(level);
                const MeshData mesh =
                    level == 4 ? render::plantShadowProxy(plant, kind.species,
                                                          seed)
                               : render::plantMesh(plant, kind.species, seed,
                                                   level, 3);
                REQUIRE(!mesh.vertices.empty());
                REQUIRE(mesh.indices.size() % 3 == 0);
                bool sound = true;
                bool unit = true;
                for (const MeshVertex& v : mesh.vertices) {
                    sound = sound && finite(v.position) && finite(v.normal) &&
                            finite(v.color) && std::isfinite(v.uv.x) &&
                            std::isfinite(v.uv.y);
                    unit = unit &&
                           std::abs(glm::length(v.normal) - 1.0f) < 0.02f;
                }
                CHECK(sound);
                CHECK(unit);
                CHECK(*std::max_element(mesh.indices.begin(),
                                        mesh.indices.end()) <
                      mesh.vertices.size());
            }
        }
    }
}

TEST_CASE("grown trees: the wood holds together and thins outward") {
    for (const Named& kind : kinds()) {
        CAPTURE(kind.name);
        for (u32 seed = 0; seed < kSeeds; ++seed) {
            CAPTURE(seed);
            const GrownPlant plant = render::growPlant(seed, kind.species);
            REQUIRE(plant.wood.size() > 10);
            bool ordered = true;
            bool thins = true;
            bool above = true;
            f32 top = 0.0f;
            for (size_t n = 1; n < plant.wood.size(); ++n) {
                const auto& node = plant.wood[n];
                ordered = ordered && node.parent >= 0 &&
                          static_cast<size_t>(node.parent) < n;
                if (node.parent > 0) {
                    thins = thins &&
                            node.radius <=
                                plant.wood[static_cast<size_t>(node.parent)]
                                        .radius +
                                    1e-4f;
                }
                above = above && node.radius > 0.0f &&
                        node.position.y > -0.1f * plant.height;
                top = glm::max(top, node.position.y);
            }
            CHECK(ordered);
            CHECK(thins);
            CHECK(above);
            // As tall as its species says, and its trunk no thicker.
            CHECK(top > 0.6f * plant.height);
            CHECK(top < 1.35f * plant.height);
            CHECK(plant.wood[0].radius <= kind.species.trunkRadius * 1.01f);
        }
    }
}

TEST_CASE("grown trees: leaves hang on wood, and the levels lighten") {
    for (const Named& kind : kinds()) {
        CAPTURE(kind.name);
        for (u32 seed = 0; seed < kSeeds; ++seed) {
            CAPTURE(seed);
            const GrownPlant plant = render::growPlant(seed, kind.species);
            REQUIRE(plant.sprigs.size() > 20);
            const f32 reach = 0.6f * plant.step + 0.75f * kind.species.sprigLength;
            f32 farthest = 0.0f;
            for (const auto& sprig : plant.sprigs) {
                f32 nearest = 1e9f;
                for (const auto& node : plant.wood) {
                    nearest = glm::min(
                        nearest, glm::distance(node.position, sprig.foot));
                }
                farthest = glm::max(farthest, nearest);
            }
            CHECK(farthest < reach + 1.4f * plant.step);
            size_t last = 0;
            for (u32 level = 0; level < 4; ++level) {
                const size_t now =
                    render::plantMesh(plant, kind.species, seed, level, 0)
                        .indices.size();
                CHECK(now >= last);
                last = now;
            }
            if (kind.name == "odd") {
                continue; // an author may pay what he likes; he is told
            }
            // Budgets: near, then what a whole forest is drawn with.
            CHECK(render::plantMesh(plant, kind.species, seed, 2, 0)
                          .indices.size() / 3 < 14000);
            CHECK(render::plantMesh(plant, kind.species, seed, 0, 0)
                          .indices.size() / 3 < 1100);
        }
    }
}

TEST_CASE("a sprig's card: its slot, number and corners come back") {
    using namespace render::propenc;
    for (i32 slot = 0; slot < kLeafTileCount; ++slot) {
        for (const u32 number : { 0u, 7u, 255u, 256u }) {
            for (const f32 u : { 0.0f, 1.0f }) {
                for (const f32 v : { 0.0f, 0.5f, 1.0f }) {
                    // As prop_encoding.glsl's sprigCorner reads it.
                    const Vec2 uv = sprigUv(slot, number, u, v);
                    const f32 past = kSprigBias - uv.x;
                    const f32 s = std::floor(past * 0.5f);
                    CHECK(uv.x < kSprigThreshold);
                    CHECK(s == static_cast<f32>(slot));
                    CHECK(past - 2.0f * s == u);
                    CHECK(std::floor(uv.y) == static_cast<f32>(number & 255u));
                    CHECK(2.0f * (uv.y - std::floor(uv.y)) == v);
                }
            }
        }
    }
}

TEST_CASE("a sprig's picture: leaves, gaps, and nothing cut at the sides") {
    constexpr u32 kSize = 128;
    for (const Named& kind : kinds()) {
        CAPTURE(kind.name);
        const vector<u8> pixels = render::sprigPixels(kSize, 5, kind.species);
        REQUIRE(pixels.size() == kSize * kSize * 4);
        size_t covered = 0;
        size_t atSides = 0;
        for (u32 y = 0; y < kSize; ++y) {
            for (u32 x = 0; x < kSize; ++x) {
                const bool leaf = pixels[(y * kSize + x) * 4 + 3] >= 128;
                covered += leaf ? 1 : 0;
                atSides += leaf && (x == 0 || x == kSize - 1) ? 1 : 0;
            }
        }
        const f32 share =
            static_cast<f32>(covered) / static_cast<f32>(kSize * kSize);
        CHECK(share > 0.15f);
        CHECK(share < 0.75f);
        CHECK(atSides < kSize / 8);
    }
}

TEST_CASE("tree flora: a tree and a shrub live in every biome, up to the tree "
          "line, and each has its tile and its girth") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    data::registerLandscapeFormTypes(types);
    data::registerTreeFormTypes(types);
    world::registerWorldFormTypes(types);
    const auto folder = std::filesystem::path(__FILE__).parent_path()
                            .parent_path() /
                        "game" / "data" / "base";
    if (!std::filesystem::exists(folder)) {
        MESSAGE("game data not beside the test: skipped");
        return;
    }
    const auto trees = data::loadPluginFile(folder / "trees.toml", types);
    const auto land = data::loadPluginFile(folder / "landscape.toml", types);
    REQUIRE(trees.has_value());
    REQUIRE(land.has_value());
    data::FormDatabase forms;
    data::resolve({ &*land, &*trees }, types, forms);
    using Veg = render::VegetationSystem;
    const world::TreeCast cast = world::buildTreeCast(
        forms, Veg::kBroadleafVariants,
        Veg::kTreeVariants - Veg::kBroadleafVariants, Veg::kBushVariants);
    REQUIRE(cast.trees.size() == Veg::kTreeVariants);
    REQUIRE(cast.shrubs.size() == Veg::kBushVariants);
    REQUIRE(cast.flora->variants.size() == Veg::kTreeVariants);
    for (const auto* slots : { &cast.trees, &cast.shrubs }) {
        for (const world::TreeSlot& slot : *slots) {
            REQUIRE(slot.species != nullptr);
            CHECK(slot.leafSlot < render::propenc::kLeafTileCount);
            // The records too, whatever is in them, grow sound trees.
            const GrownPlant plant = render::growPlant(3, *slot.species);
            CHECK(plant.sprigs.size() > 40);
            CHECK(plant.wood[0].radius > 0.0f);
        }
    }
    u32 biomes = 0;
    data::forEach<world::BiomeForm>(forms, [&](const world::BiomeForm& biome) {
        ++biomes;
        const auto best = [&](const vector<render::TreeHabitat>& habitats,
                              f32 altitude) {
            f32 most = 0.0f;
            for (const auto& habitat : habitats) {
                most = glm::max(most,
                                render::treeSuits(habitat, biome.temperature,
                                                  biome.wetness, altitude));
            }
            return most;
        };
        for (const f32 altitude : { 0.1f, 0.4f, 0.65f, 0.9f }) {
            INFO(biome.displayName, " at ", altitude, " of the tree line");
            CHECK(best(cast.flora->variants, altitude) > 0.05f);
            CHECK(best(cast.flora->shrubs, altitude) > 0.05f);
        }
    });
    CHECK(biomes > 5);
}

TEST_CASE("a species made in the tree creator survives its file and takes a "
          "place in the game") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    data::registerTreeFormTypes(types);
    const auto folder = std::filesystem::path(__FILE__).parent_path()
                            .parent_path() /
                        "game" / "data" / "base";
    if (!std::filesystem::exists(folder)) {
        MESSAGE("game data not beside the test: skipped");
        return;
    }
    const auto trees = data::loadPluginFile(folder / "trees.toml", types);
    REQUIRE(trees.has_value());
    data::FormDatabase shipped;
    data::resolve({ &*trees }, types, shipped);
    const auto oak = shipped.find(
        *core::Guid::fromString("9a550000-0000-4000-8000-00000000e001"));
    REQUIRE(oak != nullptr);

    // As the scene does it: a copy with a colour of its own, first in its
    // habit, and one knob turned on a tree of the game.
    const auto& type = data::TreeSpeciesForm::staticTypeInfo();
    data::EditSession session { shipped, types };
    const core::Guid mine = session.duplicateForm(oak->id, "RedOak");
    const Vec3 red { 0.4f, 0.05f, 0.03f };
    CHECK(session.setField(mine, type.findField("leafColour")->id,
                           reflect::Value { red }));
    CHECK(session.setField(mine, type.findField("order")->id,
                           reflect::Value { i32 { -1 } }));
    CHECK(session.setField(oak->id, type.findField("droop")->id,
                           reflect::Value { 1.5f }));
    const data::Plugin layer = session.exportPlugin(
        *core::Guid::fromString("aaaaaaaa-0000-4000-8000-0000000000f5"),
        "tree-species");
    REQUIRE(layer.records.size() == 2);
    for (const data::Record& record : layer.records) {
        // The change alone: another mod may patch the oak's other fields.
        CHECK((record.formId == mine || record.fields.size() == 1));
    }

    const auto file = std::filesystem::temp_directory_path() /
                      "meadows-tree-species-test.toml";
    std::ofstream { file } << data::writePluginToml(layer, types);
    const auto reread = data::loadPluginFile(file, types);
    std::filesystem::remove(file);
    REQUIRE(reread.has_value());
    data::FormDatabase modded;
    data::resolve({ &*trees, &*reread }, types, modded);
    const auto species =
        world::treeSpeciesOf(modded, render::TreeHabit::Broadleaf);
    REQUIRE(species.size() == 4);
    CHECK(species[0]->editorId == "RedOak");
    CHECK(species[0]->leafColour == red);
    CHECK(species[0]->height ==
          static_cast<const data::TreeSpeciesForm*>(oak)->height);
    CHECK(static_cast<const data::TreeSpeciesForm*>(modded.find(oak->id))
              ->droop == 1.5f);
    const world::TreeCast cast = world::buildTreeCast(modded, 7, 5, 4);
    CHECK(cast.trees[0].species->leafColour == red);
}
