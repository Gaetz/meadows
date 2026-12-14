#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <tuple>

#include <glm/glm.hpp>

#include "engine/building/Building.hpp"
#include "engine/building/Furniture.hpp"
#include "engine/terrain/PathField.hpp"
#include "data/forms/CoreForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/forms/VisualForms.hpp"
#include "data/plugins/EditSession.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "gameplay/interaction/FurnitureForms.hpp"
#include "engine/terrain/generation/VillageLots.hpp"
#include "world/building/BuildingRecords.hpp"
#include "world/worldspace/WorldForms.hpp"

// The building generator (docs/BATI.md): pure, deterministic, headless.

namespace {

bool sameBytes(const render::MeshData& a, const render::MeshData& b) {
    return a.vertices.size() == b.vertices.size() &&
           a.indices == b.indices &&
           std::memcmp(a.vertices.data(), b.vertices.data(),
                       a.vertices.size() * sizeof(render::MeshVertex)) == 0;
}

void checkSound(const render::MeshData& mesh) {
    REQUIRE(!mesh.vertices.empty());
    REQUIRE(mesh.indices.size() % 3 == 0);
    for (const u32 index : mesh.indices) {
        REQUIRE(index < mesh.vertices.size());
    }
    for (const render::MeshVertex& v : mesh.vertices) {
        REQUIRE(std::isfinite(v.position.x + v.position.y + v.position.z));
        REQUIRE(glm::length(v.normal) == doctest::Approx(1.0f).epsilon(0.01));
    }
}

// The edges of a mesh that only one triangle uses, once vertices at the
// same place are taken as one: the open rims of its surfaces.
size_t openEdges(const render::MeshData& mesh) {
    using Key = std::tuple<i64, i64, i64>;
    std::map<Key, u32> ids;
    vector<u32> welded(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3& p = mesh.vertices[i].position;
        const Key key { std::llround(p.x * 2000.0f), std::llround(p.y * 2000.0f),
                        std::llround(p.z * 2000.0f) };
        welded[i] = ids.try_emplace(key, static_cast<u32>(ids.size()))
                        .first->second;
    }
    std::map<std::pair<u32, u32>, u32> uses;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        for (u32 k = 0; k < 3; ++k) {
            u32 a = welded[mesh.indices[i + k]];
            u32 b = welded[mesh.indices[i + (k + 1) % 3]];
            if (a == b) {
                continue; // a collapsed edge
            }
            if (a > b) {
                std::swap(a, b);
            }
            ++uses[{ a, b }];
        }
    }
    size_t open = 0;
    for (const auto& [edge, count] : uses) {
        open += count == 1 ? 1 : 0;
    }
    return open;
}

TEST_CASE("building: the same parameters give the same bytes") {
    building::BuildingParams params;
    params.seed = 4242;
    const building::BuildingBake a = building::bakeBuilding(params);
    const building::BuildingBake b = building::bakeBuilding(params);
    CHECK(sameBytes(a.walls, b.walls));
    CHECK(sameBytes(a.roof, b.roof));
    CHECK(sameBytes(a.timber, b.timber));

    params.seed = 4243;
    const building::BuildingBake other = building::bakeBuilding(params);
    CHECK_FALSE(sameBytes(a.walls, other.walls));
}

TEST_CASE("building: a house is sound, stands on the ground, has its door") {
    for (const u32 seed : { 1u, 7u, 99u, 123456u }) {
        building::BuildingParams params;
        params.seed = seed;
        params.wings = 0;
        const building::BuildingBake bake = building::bakeBuilding(params);
        checkSound(bake.walls);
        checkSound(bake.roof);
        checkSound(bake.timber);
        // On the ground, taller than its walls, wider than its footprint
        // by the roof's overhang.
        // Its footing goes down into the ground.
        CHECK(bake.boundsMin.y < -params.foundationDepth + 0.2f);
        CHECK(bake.boundsMin.y > -params.foundationDepth - 0.2f);
        CHECK(bake.boundsMax.y > params.wallHeight + 1.5f);
        CHECK(bake.boundsMax.x - bake.boundsMin.x > params.length);
        // One door, outside the walls on the facade side, on the ground.
        u32 doors = 0;
        for (const building::Anchor& anchor : bake.anchors) {
            if (anchor.kind == building::Anchor::Kind::Door) {
                ++doors;
                CHECK(anchor.position.z < -params.depth * 0.5f);
                CHECK(anchor.position.y == doctest::Approx(0.0f));
            }
        }
        CHECK(doors == 1);
    }
}

TEST_CASE("building: ageing bends a house, it never takes it apart") {
    building::BuildingParams params;
    params.seed = 77;
    params.age = 0.0f;
    const building::BuildingBake square = building::bakeBuilding(params);
    params.age = 1.0f;
    const building::BuildingBake old = building::bakeBuilding(params);

    // The same mesh, vertex for vertex: only positions moved, and none by
    // more than a settling house allows.
    const auto worstMove = [](const render::MeshData& a,
                              const render::MeshData& b) {
        REQUIRE(a.vertices.size() == b.vertices.size());
        REQUIRE(a.indices == b.indices);
        f32 worst = 0.0f;
        for (size_t i = 0; i < a.vertices.size(); ++i) {
            worst = glm::max(worst, glm::distance(a.vertices[i].position,
                                                  b.vertices[i].position));
        }
        return worst;
    };
    const f32 walls = worstMove(square.walls, old.walls);
    const f32 roof = worstMove(square.roof, old.roof);
    const f32 timber = worstMove(square.timber, old.timber);
    CHECK(walls > 0.05f); // it did age
    CHECK(roof > 0.1f);
    CHECK(walls < 0.9f);
    CHECK(roof < 0.9f);
    CHECK(timber < 0.9f);

    // A square house is square: its facade's outer face is a plane.
    f32 frontMin = 1.0e9f;
    params.age = 0.0f;
    params.plinthHeight = 0.0f;
    params.wings = 0;
    params.dressings = false; // quoins and sills stand proud of the face
    for (const render::MeshVertex& v :
         building::bakeBuilding(params).walls.vertices) {
        frontMin = glm::min(frontMin, v.position.z);
    }
    CHECK(frontMin == doctest::Approx(-(params.depth + params.wallThickness) *
                                      0.5f));
}

TEST_CASE("building: a house is several rooms of different sizes") {
    u32 composed = 0;
    for (u32 seed = 1; seed <= 40; ++seed) {
        building::BuildingParams params;
        params.seed = seed;
        const building::BuildingBake bake = building::bakeBuilding(params);
        checkSound(bake.walls);
        checkSound(bake.roof);
        checkSound(bake.timber);
        REQUIRE(!bake.rooms.empty());
        composed += bake.rooms.size() > 1 ? 1 : 0;
        // What is built on is smaller than the body and stands outside
        // it, never on top of it.
        const building::Room& body = bake.rooms[0];
        for (size_t i = 1; i < bake.rooms.size(); ++i) {
            const building::Room& room = bake.rooms[i];
            if (room.storey > 0) {
                // A storey stands on the body, as wide as it or wider.
                CHECK(room.centre.y > body.height);
                continue;
            }
            CHECK(room.halfX * room.halfZ < body.halfX * body.halfZ);
            const bool outside =
                std::abs(room.centre.x - body.centre.x) > body.halfX ||
                std::abs(room.centre.z - body.centre.z) > body.halfZ;
            CHECK(outside);
            CHECK(room.height <= body.height + 1.0e-3f);
        }
    }
    CHECK(composed > 20); // most houses were added to

    // Asked for by number: as many rooms as volumes.
    building::BuildingParams params;
    params.seed = 9;
    params.wings = 3;
    params.storeys = 1;
    params.loftHeight = 0.0f;
    CHECK(building::bakeBuilding(params).rooms.size() == 4);
    params.wings = 0;
    CHECK(building::bakeBuilding(params).rooms.size() == 1);
}

TEST_CASE("building: ageing opens no seam in the masonry") {
    // A wall's faces, its reveals, its top and its ends are separate
    // surfaces that share their rims. Square or aged, the same rims must
    // stay shared: a face that moved without its twin would show a slit.
    for (const u32 seed : { 3u, 21u, 77u }) {
        building::BuildingParams params;
        params.seed = seed;
        params.age = 0.0f;
        const size_t square = openEdges(building::bakeBuilding(params).walls);
        params.age = 1.0f;
        const size_t old = openEdges(building::bakeBuilding(params).walls);
        CHECK(old == square);
    }
}

TEST_CASE("building: a house stays within its polygon budget") {
    // The fabric is cut where it bends and nowhere else; what triangles
    // there are go to the dressings.
    for (const i32 wings : { 0, 2 }) {
        for (const u32 seed : { 3u, 11u, 58u, 901u }) {
            building::BuildingParams params;
            params.seed = seed;
            params.wings = wings;
            params.storeys = 1;
            params.loftHeight = 0.0f;
            const building::BuildingBake bake = building::bakeBuilding(params);
            const size_t triangles = (bake.walls.indices.size() +
                                      bake.roof.indices.size() +
                                      bake.timber.indices.size()) / 3;
            MESSAGE("seed ", seed, ", ", wings, " added: ", triangles,
                    " triangles (walls ", bake.walls.indices.size() / 3,
                    ", roof ", bake.roof.indices.size() / 3, ", timber ",
                    bake.timber.indices.size() / 3, ")");
            CHECK(triangles < (wings == 0 ? 1200u : 2400u));
        }
    }
    // A storey of wood costs its frame.
    for (const u32 seed : { 3u, 11u, 58u, 901u }) {
        building::BuildingParams params;
        params.seed = seed;
        params.wings = 0;
        params.storeys = 2;
        params.loftHeight = 0.0f;
        const building::BuildingBake bake = building::bakeBuilding(params);
        const size_t triangles = (bake.walls.indices.size() +
                                  bake.roof.indices.size() +
                                  bake.timber.indices.size()) / 3;
        MESSAGE("seed ", seed, ", two storeys: ", triangles, " triangles");
        CHECK(triangles < 2100u);
        CHECK(bake.rooms.size() == 2);
        CHECK(bake.boundsMax.y > params.wallHeight + 3.5f);

        // Three: stone, a storey, a top storey of wood.
        params.storeys = 3;
        const building::BuildingBake tall = building::bakeBuilding(params);
        checkSound(tall.walls);
        checkSound(tall.timber);
        const size_t tallTriangles = (tall.walls.indices.size() +
                                      tall.roof.indices.size() +
                                      tall.timber.indices.size()) / 3;
        MESSAGE("seed ", seed, ", three storeys: ", tallTriangles, " triangles");
        CHECK(tallTriangles < 3000u);
        REQUIRE(tall.rooms.size() == 3);
        CHECK(tall.rooms[2].storey == 2);
        CHECK(tall.rooms[2].centre.y > tall.rooms[1].centre.y + 1.8f);
        CHECK(tall.boundsMax.y > bake.boundsMax.y + 1.5f);

        // A wooden part under the roof, on its own floor: the higher its
        // walls, the higher the roof — and a low one is one more room.
        params.storeys = 1;
        params.loftHeight = 0.8f;
        const building::BuildingBake low = building::bakeBuilding(params);
        params.loftHeight = 2.8f;
        const building::BuildingBake barn = building::bakeBuilding(params);
        checkSound(low.walls);
        checkSound(barn.walls);
        CHECK(low.rooms.size() == 2);
        CHECK(barn.boundsMax.y > low.boundsMax.y + 1.8f);
    }
}

TEST_CASE("building: more ruin never puts anything back") {
    // The ruin takes the roof, then the gables, then the walls by
    // courses: at every step the building is no higher, no wider, and its
    // roof covers no more than at the step before.
    const auto triangles = [](const render::MeshData& mesh) {
        return mesh.indices.size() / 3;
    };
    const auto area = [](const render::MeshData& mesh) {
        f32 sum = 0.0f;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const Vec3& a = mesh.vertices[mesh.indices[i]].position;
            sum += 0.5f * glm::length(glm::cross(
                              mesh.vertices[mesh.indices[i + 1]].position - a,
                              mesh.vertices[mesh.indices[i + 2]].position - a));
        }
        return sum;
    };
    for (const u32 seed : { 5u, 42u, 311u }) {
        for (const i32 storeys : { 1, 2 }) {
            building::BuildingParams params;
            params.seed = seed;
            params.storeys = storeys;
            params.loftHeight = 0.0f;
            const building::BuildingBake whole = building::bakeBuilding(params);
            params.ruin = 0.0f;
            CHECK(sameBytes(whole.walls, building::bakeBuilding(params).walls));

            f32 height = whole.boundsMax.y;
            f32 cover = area(whole.roof);
            size_t most = 0;
            for (u32 step = 1; step <= 20; ++step) {
                params.ruin = static_cast<f32>(step) / 20.0f;
                const building::BuildingBake bake = building::bakeBuilding(params);
                checkSound(bake.walls);
                if (!bake.roof.indices.empty()) {
                    checkSound(bake.roof);
                }
                // Settling moves a top by centimetres, never by a course.
                CHECK(bake.boundsMax.y <= height + 0.05f);
                height = bake.boundsMax.y;
                // (a holed roof is cut finer than a whole one: its sag
                // is not quite the same surface)
                CHECK(area(bake.roof) <= cover * 1.02f);
                cover = area(bake.roof);
                const size_t count = triangles(bake.walls) +
                                     triangles(bake.roof) +
                                     triangles(bake.timber);
                most = glm::max(most, count);
                // Its footing stays where it was.
                CHECK(bake.boundsMin.y < -params.foundationDepth + 0.2f);
            }
            MESSAGE("seed ", seed, ", ", storeys, " storeys: at most ", most,
                    " triangles in ruin");
            CHECK(most < 3600u);
            // At the end: no roof, a trace of footings under a man's height.
            const building::BuildingBake trace = building::bakeBuilding(params);
            CHECK(trace.roof.indices.empty());
            CHECK(trace.boundsMax.y < 1.6f);
        }
    }
}

// The base types (game/data/base/buildings.toml), as plain ranges.
vector<std::pair<std::string, building::BuildingType>> baseTypes() {
    vector<std::pair<std::string, building::BuildingType>> types;
    const auto add = [&](const char* name) -> building::BuildingType& {
        types.push_back({ name, {} });
        return types.back().second;
    };
    {
        building::BuildingType& hut = add("hut");
        hut.lengthMin = 3.6f, hut.lengthMax = 4.8f;
        hut.depthMin = 3.0f, hut.depthMax = 3.6f;
        hut.wallHeightMin = 2.3f, hut.wallHeightMax = 2.5f;
        hut.wallThickness = 0.2f;
        hut.plinthHeight = 0.4f;
        hut.wingsMax = 1;
        hut.groundWalls = 2;
        hut.roofCover = 2;
        hut.chimney = false;
        hut.dressings = false;
        hut.windows = 0.45f;
    }
    {
        building::BuildingType& cottage = add("cottage");
        cottage.lengthMin = 5.0f, cottage.lengthMax = 7.0f;
        cottage.depthMin = 4.0f, cottage.depthMax = 4.8f;
        cottage.wallHeightMin = 2.4f, cottage.wallHeightMax = 2.7f;
        cottage.wallThickness = 0.26f;
        cottage.storeysMax = 2, cottage.storeyChance = 0.25f;
        cottage.wingsMax = 1;
        cottage.groundWalls = 1;
        cottage.dressings = false;
    }
    {
        building::BuildingType& farm = add("farm");
        farm.lengthMin = 12.0f, farm.lengthMax = 15.5f;
        farm.depthMin = 5.2f, farm.depthMax = 6.0f;
        farm.wallHeightMin = 2.9f, farm.wallHeightMax = 3.2f;
        farm.barnShareMin = 0.4f, farm.barnShareMax = 0.55f;
        farm.cartDoorWidth = 2.4f, farm.cartDoorHeight = 2.6f;
        farm.yardChance = 1.0f;
    }
    {
        building::BuildingType& barn = add("barn");
        barn.lengthMin = 8.0f, barn.lengthMax = 11.0f;
        barn.depthMin = 6.0f, barn.depthMax = 7.0f;
        barn.wallHeightMin = 3.4f, barn.wallHeightMax = 4.0f;
        barn.wingsMax = 1;
        barn.woodenGables = 1;
        barn.chimney = false;
        barn.windows = 0.35f;
        barn.barnShareMin = barn.barnShareMax = 1.0f;
        barn.cartDoorWidth = 2.8f, barn.cartDoorHeight = 3.0f;
    }
    {
        building::BuildingType& t = add("blackhouse");
        t.lengthMin = 9.0f;
        t.lengthMax = 12.0f;
        t.depthMin = 4.6f;
        t.depthMax = 5.4f;
        t.wallHeightMin = 1.9f;
        t.wallHeightMax = 2.1f;
        t.wallThickness = 1.1f;
        t.roofPitchMin = 36.0f;
        t.roofPitchMax = 42.0f;
        t.roofOverhang = -0.55f;
        t.plinthHeight = 0.0f;
        t.wingsMax = 0;
        t.groundWalls = 3;
        t.roofCover = 2;
        t.chimney = false;
        t.dressings = false;
        t.windows = 0.25f;
        t.hipStart = 1.0f;
        t.hipEnd = 1.0f;
        t.cornerRadiusMin = 1.0f;
        t.cornerRadiusMax = 1.6f;
        t.roofBulgeMin = 0.1f;
        t.roofBulgeMax = 0.16f;
    }
    {
        building::BuildingType& t = add("oval-house");
        t.lengthMin = 8.0f;
        t.lengthMax = 10.5f;
        t.depthMin = 6.5f;
        t.depthMax = 7.5f;
        t.wallHeightMin = 1.9f;
        t.wallHeightMax = 2.2f;
        t.wallThickness = 0.7f;
        t.roofPitchMin = 48.0f;
        t.roofPitchMax = 54.0f;
        t.roofOverhang = 0.35f;
        t.plinthHeight = 0.0f;
        t.wingsMax = 0;
        t.groundWalls = 3;
        t.roofCover = 2;
        t.chimney = false;
        t.dressings = false;
        t.windows = 0.2f;
        t.hipStart = 1.0f;
        t.hipEnd = 1.0f;
        t.cornerRadiusMin = 5.0f;
        t.cornerRadiusMax = 5.0f;
        t.roofBulgeMin = 0.04f;
        t.roofBulgeMax = 0.08f;
    }
    {
        building::BuildingType& t = add("roundhouse");
        t.lengthMin = 6.0f;
        t.lengthMax = 7.2f;
        t.depthMin = 6.0f;
        t.depthMax = 7.2f;
        t.wallHeightMin = 2.1f;
        t.wallHeightMax = 2.3f;
        t.wallThickness = 0.35f;
        t.roofPitchMin = 43.0f;
        t.roofPitchMax = 47.0f;
        t.roofOverhang = 0.6f;
        t.plinthHeight = 0.35f;
        t.wingsMax = 0;
        t.groundWalls = 4;
        t.roofCover = 2;
        t.chimney = false;
        t.dressings = false;
        t.windows = 0.0f;
        t.hipStart = 1.0f;
        t.hipEnd = 1.0f;
        t.cornerRadiusMin = 5.0f;
        t.cornerRadiusMax = 5.0f;
    }
    {
        building::BuildingType& t = add("stone-hut");
        t.lengthMin = 4.2f;
        t.lengthMax = 6.0f;
        t.depthMin = 3.6f;
        t.depthMax = 4.4f;
        t.wallHeightMin = 1.6f;
        t.wallHeightMax = 1.8f;
        t.wallThickness = 0.8f;
        t.roofPitchMin = 56.0f;
        t.roofPitchMax = 62.0f;
        t.roofOverhang = 0.0f;
        t.plinthHeight = 0.0f;
        t.wingsMax = 0;
        t.groundWalls = 3;
        t.roofCover = 4;
        t.chimney = false;
        t.dressings = false;
        t.windows = 0.0f;
        t.hipStart = 1.0f;
        t.hipEnd = 1.0f;
        t.cornerRadiusMin = 5.0f;
        t.cornerRadiusMax = 5.0f;
        t.roofBulgeMin = 0.14f;
        t.roofBulgeMax = 0.2f;
    }
    {
        building::BuildingType& t = add("reed-house");
        t.lengthMin = 8.0f;
        t.lengthMax = 10.0f;
        t.depthMin = 6.0f;
        t.depthMax = 7.0f;
        t.wallHeightMin = 2.1f;
        t.wallHeightMax = 2.4f;
        t.wallThickness = 0.45f;
        t.roofPitchMin = 50.0f;
        t.roofPitchMax = 55.0f;
        t.wingsMax = 1;
        t.groundWalls = 4;
        t.roofCover = 2;
        t.dressings = false;
        t.hipStart = 1.0f;
        t.hipEnd = 1.0f;
    }
    {
        building::BuildingType& t = add("steep-thatch");
        t.lengthMin = 8.0f;
        t.lengthMax = 11.0f;
        t.depthMin = 6.5f;
        t.depthMax = 8.0f;
        t.wallHeightMin = 2.1f;
        t.wallHeightMax = 2.4f;
        t.wallThickness = 0.24f;
        t.roofPitchMin = 58.0f;
        t.roofPitchMax = 63.0f;
        t.roofOverhang = 0.6f;
        t.plinthHeight = 0.5f;
        t.wingsMax = 1;
        t.groundWalls = 2;
        t.woodenGables = 1;
        t.roofCover = 2;
        t.chimney = false;
        t.dressings = false;
        t.windows = 0.8f;
    }
    {
        building::BuildingType& t = add("marsh-cottage");
        t.lengthMin = 9.0f;
        t.lengthMax = 12.0f;
        t.depthMin = 4.6f;
        t.depthMax = 5.2f;
        t.wallHeightMin = 2.2f;
        t.wallHeightMax = 2.4f;
        t.wallThickness = 0.5f;
        t.roofPitchMin = 44.0f;
        t.roofPitchMax = 48.0f;
        t.roofOverhang = 0.3f;
        t.plinthHeight = 0.3f;
        t.wingsMax = 1;
        t.groundWalls = 4;
        t.roofCover = 2;
        t.dressings = false;
        t.windows = 0.8f;
        t.hipStart = 1.0f;
        t.hipEnd = 1.0f;
        t.cornerRadiusMin = 0.5f;
        t.cornerRadiusMax = 0.8f;
        t.roofBulgeMin = 0.03f;
        t.roofBulgeMax = 0.06f;
    }
    {
        building::BuildingType& t = add("thatched-cottage");
        t.lengthMin = 6.5f;
        t.lengthMax = 8.5f;
        t.depthMin = 4.6f;
        t.depthMax = 5.2f;
        t.wallHeightMin = 2.2f;
        t.wallHeightMax = 2.5f;
        t.wallThickness = 0.26f;
        t.roofPitchMin = 50.0f;
        t.roofPitchMax = 55.0f;
        t.plinthHeight = 0.5f;
        t.wingsMax = 1;
        t.groundWalls = 1;
        t.roofCover = 2;
        t.dressings = false;
        t.hipStart = 0.45f;
        t.eyebrows = true;
    }
    {
        building::BuildingType& t = add("great-farm");
        t.lengthMin = 13.0f;
        t.lengthMax = 16.0f;
        t.depthMin = 8.5f;
        t.depthMax = 10.0f;
        t.wallHeightMin = 2.8f;
        t.wallHeightMax = 3.1f;
        t.wallThickness = 0.28f;
        t.roofPitchMin = 34.0f;
        t.roofPitchMax = 38.0f;
        t.roofOverhang = 1.3f;
        t.plinthHeight = 0.7f;
        t.wingsMax = 1;
        t.groundWalls = 2;
        t.roofCover = 3;
        t.dressings = false;
        t.hipStart = 0.35f;
        t.hipEnd = 0.35f;
        t.barnShareMin = 0.45f;
        t.barnShareMax = 0.55f;
        t.cartDoorWidth = 2.6f;
        t.cartDoorHeight = 2.5f;
    }
    {
        building::BuildingType& t = add("catslide-house");
        t.lengthMin = 7.0f;
        t.lengthMax = 9.0f;
        t.depthMin = 4.8f;
        t.depthMax = 5.4f;
        t.wallHeightMin = 3.2f;
        t.wallHeightMax = 3.5f;
        t.roofPitchMin = 42.0f;
        t.roofPitchMax = 46.0f;
        t.wingsMax = 1;
        t.woodenGables = 0;
        t.catslideChance = 1.0f;
    }
    {
        building::BuildingType& t = add("turf-row");
        t.lengthMin = 9.0f;
        t.lengthMax = 12.0f;
        t.depthMin = 5.0f;
        t.depthMax = 6.5f;
        t.wallHeightMin = 1.9f;
        t.wallHeightMax = 2.2f;
        t.wallThickness = 0.7f;
        t.roofPitchMin = 46.0f;
        t.roofPitchMax = 52.0f;
        t.roofOverhang = 0.15f;
        t.plinthHeight = 0.1f;
        t.groundWalls = 3;
        t.roofCover = 2;
        t.chimney = false;
        t.dressings = false;
        t.windows = 0.6f;
        t.gableRowMin = 3;
        t.gableRowMax = 4;
    }
    // Each type's place in a village.
    const std::map<std::string, std::pair<i32, f32>> roles {
        { "stone-house", { 0, 1.5f } },
        { "hut", { 2, 1.0f } },
        { "timber-cottage", { 0, 1.5f } },
        { "farm", { 1, 1.0f } },
        { "barn", { 2, 1.0f } },
        { "blackhouse", { 0, 0.8f } },
        { "oval-house", { 0, 0.6f } },
        { "roundhouse", { 0, 0.6f } },
        { "stone-hut", { 2, 0.6f } },
        { "reed-house", { 0, 0.8f } },
        { "steep-thatch", { 0, 0.8f } },
        { "marsh-cottage", { 0, 0.8f } },
        { "thatched-cottage", { 0, 1.0f } },
        { "great-farm", { 1, 0.6f } },
        { "catslide-house", { 0, 0.8f } },
        { "turf-row", { 0, 0.5f } },
        { "cottage", { 0, 1.5f } },
    };
    for (auto& [name, type] : types) {
        const auto found = roles.find(name);
        if (found != roles.end()) {
            type.role = found->second.first;
            type.frequency = found->second.second;
        }
    }
    return types;
}

void writeObj(const std::string& path, const building::BuildingBake& bake) {
    std::ofstream out(path);
    u32 base = 1;
    const std::pair<const char*, const render::MeshData*> parts[] = {
        { "walls", &bake.walls }, { "roof", &bake.roof },
        { "timber", &bake.timber }
    };
    for (const auto& [name, mesh] : parts) {
        out << "g " << name << "\n";
        // The vertex's material layer rides along as a fourth number.
        for (const render::MeshVertex& v : mesh->vertices) {
            out << "v " << v.position.x << ' ' << v.position.y << ' '
                << v.position.z << ' ' << v.uv.x << "\n";
        }
        for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
            out << "f " << base + mesh->indices[i] << ' '
                << base + mesh->indices[i + 1] << ' '
                << base + mesh->indices[i + 2] << "\n";
        }
        base += static_cast<u32>(mesh->vertices.size());
    }
}

} // namespace

// A bench, not a test: writes every base type as .obj files into the
// directory MEADOWS_BUILDING_DUMP names, at the ruin MEADOWS_BUILDING_RUIN
// gives, for two seeds or the one MEADOWS_BUILDING_SEED names. Run it by
// name with --no-skip.
TEST_CASE("building: dump the types" * doctest::skip()) {
    const char* directory = std::getenv("MEADOWS_BUILDING_DUMP");
    if (directory == nullptr) {
        return;
    }
    const char* ruinText = std::getenv("MEADOWS_BUILDING_RUIN");
    const f32 ruin =
        ruinText != nullptr ? static_cast<f32>(std::atof(ruinText)) : 0.0f;
    const char* seedText = std::getenv("MEADOWS_BUILDING_SEED");
    const vector<u32> seeds =
        seedText != nullptr
            ? vector<u32> { static_cast<u32>(std::atoi(seedText)) }
            : vector<u32> { 3u, 17u };
    for (const auto& [name, type] : baseTypes()) {
        for (const u32 seed : seeds) {
            const building::BuildingBake bake = building::bakeBuilding(
                building::paramsFor(type, seed, 0.7f, ruin));
            writeObj(std::string(directory) + "/" + name + "_" +
                         std::to_string(seed) + ".obj",
                     bake);
        }
    }
}

TEST_CASE("building: every type draws sound buildings that ruin well") {
    const vector<std::pair<std::string, building::BuildingType>> types =
        baseTypes();
    const auto count = [](const building::BuildingBake& bake) {
        return (bake.walls.indices.size() + bake.roof.indices.size() +
                bake.timber.indices.size()) /
               3;
    };
    for (const auto& [name, held] : types) {
        const building::BuildingType* type = &held;
        size_t whole = 0, most = 0;
        for (const u32 seed : { 3u, 17u, 204u, 977u }) {
            building::BuildingParams params =
                building::paramsFor(*type, seed, 0.7f, 0.0f);
            const building::BuildingParams again =
                building::paramsFor(*type, seed, 0.7f, 0.0f);
            CHECK(params.length == again.length);
            CHECK(params.wings == again.wings);
            building::BuildingBake bake = building::bakeBuilding(params);
            checkSound(bake.walls);
            checkSound(bake.roof);
            checkSound(bake.timber);
            whole = glm::max(whole, count(bake));
            u32 doors = 0, hearths = 0;
            for (const building::Anchor& anchor : bake.anchors) {
                doors += anchor.kind == building::Anchor::Kind::Door ? 1 : 0;
                hearths += anchor.kind == building::Anchor::Kind::Hearth ? 1 : 0;
            }
            CHECK(doors >= 1);
            CHECK((hearths > 0) == type->chimney);
            f32 height = bake.boundsMax.y;
            for (u32 step = 1; step <= 10; ++step) {
                params.ruin = static_cast<f32>(step) / 10.0f;
                bake = building::bakeBuilding(params);
                checkSound(bake.walls);
                CHECK(bake.boundsMax.y <= height + 0.05f);
                height = bake.boundsMax.y;
                most = glm::max(most, count(bake));
            }
            CHECK(bake.roof.indices.empty());
            CHECK(bake.boundsMax.y < 1.6f);
        }
        MESSAGE(name, ": at most ", whole, " triangles whole, ", most,
                " in ruin");
        CHECK(most < 3600u);
    }
}

namespace {

// The lowest thing in a traveler's way to a door: a box as wide as they
// are walked along the door's axis from `reach` m out to the leaf, between
// what they step over and `ceiling`. Returns `ceiling` when nothing is in
// it, and where along the way the lowest thing is.
struct DoorWay {
    f32 headroom { 0.0f };
    f32 at { 0.0f }; // m out of the wall's face
};
DoorWay doorWay(const render::MeshData& mesh, const building::Anchor& door,
                f32 ceiling) {
    constexpr f32 kHalfWidth = 0.3f; // the traveler's capsule
    constexpr f32 kStep = 0.45f;     // what they step over
    constexpr f32 kAnchorOut = 0.6f; // the anchor stands this far out
    constexpr f32 kNear = 0.15f;     // m from the wall's face
    constexpr f32 kReach = 3.0f;
    const Vec3 out { std::sin(door.yaw), 0.0f, std::cos(door.yaw) };
    const Vec3 side { out.z, 0.0f, -out.x };
    DoorWay way { ceiling, 0.0f };
    vector<Vec3> polygon, clipped;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        polygon.clear();
        for (u32 k = 0; k < 3; ++k) {
            const Vec3 p = mesh.vertices[mesh.indices[i + k]].position -
                           door.position;
            // Along the way (from the face), across it, up.
            polygon.push_back(
                { glm::dot(p, out) + kAnchorOut, glm::dot(p, side), p.y });
        }
        const f32 lo[3] { kNear, -kHalfWidth, kStep };
        const f32 hi[3] { kReach, kHalfWidth, ceiling };
        for (u32 axis = 0; axis < 3 && !polygon.empty(); ++axis) {
            for (const f32 sign : { 1.0f, -1.0f }) {
                const f32 bound = sign > 0.0f ? lo[axis] : -hi[axis];
                clipped.clear();
                for (size_t k = 0; k < polygon.size(); ++k) {
                    const Vec3& a = polygon[k];
                    const Vec3& b = polygon[(k + 1) % polygon.size()];
                    const f32 da = sign * a[static_cast<i32>(axis)] - bound;
                    const f32 db = sign * b[static_cast<i32>(axis)] - bound;
                    if (da >= 0.0f) {
                        clipped.push_back(a);
                    }
                    if ((da >= 0.0f) != (db >= 0.0f)) {
                        clipped.push_back(a + (b - a) * (da / (da - db)));
                    }
                }
                polygon.swap(clipped);
            }
        }
        for (const Vec3& p : polygon) {
            if (p.z < way.headroom) {
                way = { p.z, p.x };
            }
        }
    }
    return way;
}

} // namespace

// A traveler 1.8 m tall walks up to every door of every building, whole
// or with its roof holed: no eave, beam or wall in the way, and a door as
// tall as they are.
TEST_CASE("building: a traveler reaches every door") {
    constexpr f32 kCeiling = 1.85f;
    for (const auto& [name, type] : baseTypes()) {
        u32 doors = 0, blocked = 0;
        // By what is in the way: masonry, roof, timber.
        u32 count[3] {};
        f32 lowest[3] { kCeiling, kCeiling, kCeiling };
        f32 lowestAt[3] {};
        u32 lowestSeed[3] {};
        for (u32 seed = 1; seed <= 60; ++seed) {
            const building::BuildingBake bake = building::bakeBuilding(
                building::paramsFor(type, seed * 37u, 0.7f, seed % 2 == 0 ? 0.0f : 0.3f));
            const render::MeshData* parts[3] { &bake.walls, &bake.roof,
                                               &bake.timber };
            for (const building::Anchor& anchor : bake.anchors) {
                if (anchor.kind != building::Anchor::Kind::Door) {
                    continue;
                }
                ++doors;
                // A door as tall as who walks through it.
                CHECK(anchor.height >= kCeiling);
                bool any = false;
                for (u32 k = 0; k < 3; ++k) {
                    const DoorWay way = doorWay(*parts[k], anchor, kCeiling);
                    if (way.headroom < kCeiling) {
                        any = true;
                        ++count[k];
                    }
                    if (way.headroom < lowest[k]) {
                        lowest[k] = way.headroom;
                        lowestAt[k] = way.at;
                        lowestSeed[k] = seed * 37u;
                    }
                }
                blocked += any ? 1 : 0;
            }
        }
        INFO(name, ": ", doors, " doors, ", blocked, " blocked — masonry ",
             count[0], " (lowest ", lowest[0], " m, ", lowestAt[0],
             " m out, seed ", lowestSeed[0], "), roof ", count[1], " (",
             lowest[1], " m, ", lowestAt[1], " m out, seed ", lowestSeed[1],
             "), timber ", count[2], " (", lowest[2], " m, ", lowestAt[2],
             " m out, seed ", lowestSeed[2], ")");
        CHECK(blocked == 0);
    }
}

namespace {

namespace tg = render::terraingen;

// The base library's kinds, as the game hands them to the placement.
struct TestKinds {
    vector<std::pair<std::string, building::BuildingType>> types = baseTypes();
    vector<tg::LotKind> kinds;
    tg::LotBoxFn boxOf;

    TestKinds() {
        for (const auto& [name, type] : types) {
            kinds.push_back({ static_cast<u32>(type.role), type.frequency });
        }
        boxOf = [this](u32 kind, u32 seed) {
            const building::LotExtent e =
                building::lotExtentOf(types[kind].second, seed);
            return tg::LotBox { e.minX, e.maxX, e.front, e.back };
        };
    }
};

tg::Village stairVillage() {
    tg::Village v;
    v.x = 400.0f;
    v.z = 300.0f;
    v.theta = 0.6f;
    v.radius = 62.0f;
    v.levels = 5;
    for (u32 k = 0; k < v.levels; ++k) {
        v.level[k] = 100.0f + 3.1f * static_cast<f32>(k);
    }
    v.hash = 0x1234abcdu;
    return v;
}

tg::Village moundVillage() {
    tg::Village v = stairVillage();
    v.x = 1400.0f;
    v.z = 500.0f;
    v.mound = true;
    v.levels = 3;
    v.level[1] = 102.0f;
    v.level[2] = 104.0f;
    v.hash = 0x0badf00du;
    return v;
}

tg::MapPath pathBetween(const tg::Village& a, const tg::Village& b) {
    tg::MapPath path;
    path.from = 0;
    path.to = 1;
    const Vec3 start { a.x, a.level[0], a.z };
    const Vec3 end { b.x, b.level[0], b.z };
    const i32 steps = static_cast<i32>(glm::distance(start, end) / 8.0f);
    for (i32 i = 0; i <= steps; ++i) {
        path.points.push_back(glm::mix(
            start, end, static_cast<f32>(i) / static_cast<f32>(steps)));
        path.footing.push_back(tg::PathFooting::Bench);
    }
    return path;
}

} // namespace

TEST_CASE("village: its buildings stand level, apart and off the path") {
    const TestKinds library;
    const vector<tg::Village> villages { stairVillage(), moundVillage() };
    const vector<tg::MapPath> paths { pathBetween(villages[0], villages[1]) };
    const f32 pathHalf = 3.0f;
    const tg::VillagePlan plan = tg::placeBuildings(
        villages, paths, library.kinds, library.boxOf, pathHalf);
    const tg::VillagePlan again = tg::placeBuildings(
        villages, paths, library.kinds, library.boxOf, pathHalf);
    REQUIRE(plan.lots.size() == again.lots.size());
    u32 perVillage[2] = {};
    for (size_t i = 0; i < plan.lots.size(); ++i) {
        const tg::BuildingLot& lot = plan.lots[i];
        CHECK(lot.position == again.lots[i].position);
        CHECK(lot.seed == again.lots[i].seed);
        REQUIRE(lot.village < 2);
        ++perVillage[lot.village];
        const tg::Village& v = villages[lot.village];
        const Vec2 ex { std::cos(lot.yaw), -std::sin(lot.yaw) };
        const Vec2 ez { std::sin(lot.yaw), std::cos(lot.yaw) };
        const Vec2 origin { lot.position.x, lot.position.z };
        // Level ground of one terrace under the four corners.
        for (const f32 x : { lot.box.minX, lot.box.maxX }) {
            for (const f32 z : { -lot.box.front, lot.box.back }) {
                const Vec2 p = origin + ex * x + ez * z;
                f32 weight = 0.0f;
                const f32 ground = tg::villageGroundAt(v, p.x, p.y, weight);
                CHECK(weight > 0.99f);
                CHECK(std::abs(ground - v.level[lot.terrace]) < 0.4f);
            }
        }
        CHECK(std::abs(lot.position.y - v.level[lot.terrace]) < 0.4f);
        // Off the path.
        for (const Vec3& q : paths[0].points) {
            const Vec2 d = Vec2 { q.x, q.z } - origin;
            const f32 lx = glm::dot(d, ex), lz = glm::dot(d, ez);
            const bool under = lx > lot.box.minX && lx < lot.box.maxX &&
                               lz > -lot.box.front && lz < lot.box.back;
            CHECK_FALSE(under);
        }
        // Apart: no other lot's corner or middle inside this one.
        for (size_t j = 0; j < plan.lots.size(); ++j) {
            if (j == i) {
                continue;
            }
            const tg::BuildingLot& other = plan.lots[j];
            const Vec2 ox { std::cos(other.yaw), -std::sin(other.yaw) };
            const Vec2 oz { std::sin(other.yaw), std::cos(other.yaw) };
            const Vec2 oo { other.position.x, other.position.z };
            for (const f32 x : { other.box.minX,
                                 0.5f * (other.box.minX + other.box.maxX),
                                 other.box.maxX }) {
                for (const f32 z : { -other.box.front,
                                     0.5f * (other.box.back - other.box.front),
                                     other.box.back }) {
                    const Vec2 d = oo + ox * x + oz * z - origin;
                    const f32 lx = glm::dot(d, ex), lz = glm::dot(d, ez);
                    const bool inside = lx > lot.box.minX && lx < lot.box.maxX &&
                                        lz > -lot.box.front && lz < lot.box.back;
                    CHECK_FALSE(inside);
                }
            }
        }
    }
    CHECK(perVillage[0] >= 6);
    CHECK(perVillage[1] >= 6);
    const vector<tg::VillageState> states = tg::villageStates(villages);
    CHECK((states[0].inhabited != states[1].inhabited));
}

TEST_CASE("hamlet: two to five buildings on its replat, its own fate") {
    const TestKinds library;
    vector<tg::Village> sites { stairVillage() };
    for (u32 n = 0; n < 24; ++n) {
        tg::Village h;
        h.hamlet = true;
        h.x = 1200.0f + 300.0f * static_cast<f32>(n);
        h.z = -400.0f;
        h.theta = 0.7f * static_cast<f32>(n);
        h.radius = 26.0f + 0.35f * static_cast<f32>(n);
        h.levels = 1 + n % 2;
        h.level[0] = 80.0f;
        h.level[1] = 82.5f;
        h.hash = 0x51ed270bu * (n + 1);
        sites.push_back(h);
    }
    const tg::VillagePlan plan =
        tg::placeBuildings(sites, {}, library.kinds, library.boxOf, 3.0f);
    const vector<tg::VillageState> states = tg::villageStates(sites);
    REQUIRE(states.size() == sites.size());
    CHECK(states[0].inhabited);
    vector<u32> count(sites.size(), 0);
    for (const tg::BuildingLot& lot : plan.lots) {
        REQUIRE(lot.village < sites.size());
        ++count[lot.village];
        const tg::Village& v = sites[lot.village];
        const Vec2 ex { std::cos(lot.yaw), -std::sin(lot.yaw) };
        const Vec2 ez { std::sin(lot.yaw), std::cos(lot.yaw) };
        for (const f32 x : { lot.box.minX, lot.box.maxX }) {
            for (const f32 z : { -lot.box.front, lot.box.back }) {
                const Vec2 p = Vec2 { lot.position.x, lot.position.z } + ex * x +
                               ez * z;
                f32 weight = 0.0f;
                const f32 ground = tg::villageGroundAt(v, p.x, p.y, weight);
                CHECK(weight > 0.99f);
                CHECK(std::abs(ground - v.level[lot.terrace]) < 0.4f);
            }
        }
        if (v.hamlet && states[lot.village].inhabited) {
            CHECK(lot.ruin <= 0.9f);
        } else if (v.hamlet) {
            CHECK(lot.ruin > 0.0f);
        }
    }
    u32 lived = 0;
    for (size_t i = 1; i < sites.size(); ++i) {
        CHECK(count[i] >= 2);
        CHECK(count[i] <= 5);
        CHECK((states[i].inhabited || states[i].decay >= 0.2f));
        lived += states[i].inhabited ? 1 : 0;
    }
    // Each on its own draw: some lived in beside the lived-in village,
    // most not.
    CHECK(lived >= 1);
    CHECK(lived < 16);
}

TEST_CASE("path gate: one per line, on open ground, clear of the courses") {
    // A line along z at x = 0, 4 km long: a wall of rock across its
    // first half, a river crossing in the open half, the sea past 3.4 km.
    tg::MapLine line;
    line.vertical = true;
    line.lineAt = 0.0f;
    line.alongMin = 0.0f;
    line.length = 4096.0f;
    tg::LineGate river;
    river.along = 2600.0f;
    river.halfWidth = 12.0f;
    line.gates.push_back(river);
    const f32 sea = 10.0f;
    const tg::GroundRead ground = [&](f32 x, f32 z) {
        if (z > 3400.0f) {
            return 0.0f;
        }
        // The wall: a 60 m cliff 300 m inside the map on the +x side.
        const f32 wall = z < 2000.0f && x > 300.0f ? 60.0f : 0.0f;
        return 100.0f + 0.02f * std::abs(z - 2600.0f) + wall;
    };
    const vector<tg::PathGate> gates = tg::pathGatesOf({ line }, ground, sea);
    REQUIRE(gates.size() == 1);
    const tg::PathGate& gate = gates[0];
    CHECK(gate.x == 0.0f);
    CHECK(gate.z >= 2000.0f); // past the wall
    CHECK(gate.z < 3400.0f); // on dry land
    CHECK(std::abs(gate.z - river.along) > river.halfWidth + 40.0f);
    CHECK(gate.level == doctest::Approx(ground(gate.x, gate.z)));
    // The same line read again is the same gate: both maps find it.
    const vector<tg::PathGate> again = tg::pathGatesOf({ line }, ground, sea);
    CHECK(again[0].z == gate.z);
    CHECK(again[0].level == gate.level);
    // A drowned line has none.
    CHECK(tg::pathGatesOf({ line }, [](f32, f32) { return 0.0f; }, sea).empty());
}

// Not a test: writes every village of a settlements sidecar (the file
// MEADOWS_SETTLEMENTS names) as <dir>/village_<n>.obj — its terraces,
// its paths and its buildings — for the offline preview.
TEST_CASE("village: dump the villages" * doctest::skip()) {
    const char* directory = std::getenv("MEADOWS_VILLAGE_DUMP");
    const char* sidecar = std::getenv("MEADOWS_SETTLEMENTS");
    if (directory == nullptr || sidecar == nullptr) {
        return;
    }
    vector<tg::Village> villages;
    vector<tg::MapPath> paths;
    std::ifstream file { sidecar };
    std::string kind;
    while (file >> kind) {
        if (kind == "village") {
            tg::Village v;
            int mound = 0;
            file >> v.x >> v.z >> v.theta >> v.radius >> mound >> v.levels;
            for (u32 k = 0; k < v.levels; ++k) {
                file >> v.level[k];
            }
            file >> v.hash;
            v.mound = mound != 0;
            villages.push_back(v);
        } else {
            tg::MapPath path;
            size_t count = 0, crossings = 0;
            u32 tier = 0;
            file >> path.from >> path.to >> tier >> path.length >> count >>
                crossings;
            path.tier = static_cast<tg::PathTier>(tier);
            path.points.resize(count);
            path.footing.resize(count);
            for (size_t i = 0; i < count; ++i) {
                int footing = 0;
                Vec3& p = path.points[i];
                file >> p.x >> p.y >> p.z >> footing;
                path.footing[i] = static_cast<tg::PathFooting>(footing);
            }
            f32 skip = 0.0f;
            for (size_t i = 0; i < crossings * 4; ++i) {
                file >> skip;
            }
            paths.push_back(std::move(path));
        }
    }
    const TestKinds library;
    const tg::VillagePlan plan = tg::placeBuildings(
        villages, paths, library.kinds, library.boxOf, 3.0f);
    const vector<tg::VillageState> states = tg::villageStates(villages);
    const sptr<const render::PathField> streets =
        render::PathField::build(plan.streets);
    const sptr<const render::PathField> trodden =
        render::PathField::build(tg::pathRunsOf(paths));
    for (size_t n = 0; n < villages.size(); ++n) {
        const tg::Village& v = villages[n];
        std::ofstream out(std::string(directory) + "/village_" +
                          std::to_string(n) + ".obj");
        u32 base = 1;
        u32 count = 0, triangles = 0;
        std::map<std::string, u32> census;
        for (const tg::BuildingLot& lot : plan.lots) {
            if (lot.village != n) {
                continue;
            }
            ++count;
            ++census[library.types[lot.kind].first];
            const building::BuildingBake bake = building::bakeBuilding(
                building::paramsFor(library.types[lot.kind].second, lot.seed,
                                    lot.age, lot.ruin));
            const f32 c = std::cos(lot.yaw), s = std::sin(lot.yaw);
            for (const render::MeshData* mesh :
                 { &bake.walls, &bake.roof, &bake.timber }) {
                for (const render::MeshVertex& vertex : mesh->vertices) {
                    const Vec3& p = vertex.position;
                    out << "v " << lot.position.x - v.x + p.x * c + p.z * s << ' '
                        << lot.position.y - v.level[0] + p.y << ' '
                        << lot.position.z - v.z - p.x * s + p.z * c << ' '
                        << vertex.uv.x << "\n";
                }
                for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
                    out << "f " << base + mesh->indices[i] << ' '
                        << base + mesh->indices[i + 1] << ' '
                        << base + mesh->indices[i + 2] << "\n";
                }
                base += static_cast<u32>(mesh->vertices.size());
                triangles += static_cast<u32>(mesh->indices.size() / 3);
            }
        }
        // The ground: the terraces, the paths and streets in another layer.
        const f32 reach = 1.35f * 1.2f * v.radius;
        const i32 cells = static_cast<i32>(2.0f * reach / 4.0f);
        for (i32 j = 0; j <= cells; ++j) {
            for (i32 i = 0; i <= cells; ++i) {
                const f32 x = v.x - reach + 4.0f * static_cast<f32>(i);
                const f32 z = v.z - reach + 4.0f * static_cast<f32>(j);
                f32 weight = 0.0f;
                const f32 ground = tg::villageGroundAt(v, x, z, weight);
                const bool path =
                    (trodden && trodden->sample(x, z).distance < 3.0f) ||
                    (streets && streets->sample(x, z).distance < 2.6f);
                out << "v " << x - v.x << ' '
                    << glm::mix(v.level[0], ground, weight) - v.level[0] << ' '
                    << z - v.z << ' ' << (path ? 12 : 15) << "\n";
            }
        }
        for (i32 j = 0; j < cells; ++j) {
            for (i32 i = 0; i < cells; ++i) {
                const u32 a = base + static_cast<u32>(j * (cells + 1) + i);
                const u32 b = a + static_cast<u32>(cells) + 1;
                out << "f " << a << ' ' << b + 1 << ' ' << a + 1 << "\n"
                    << "f " << a << ' ' << b << ' ' << b + 1 << "\n";
            }
        }
        std::string kinds;
        for (const auto& [name, number] : census) {
            kinds += " " + name + " x" + std::to_string(number);
        }
        std::printf("village %zu: %u buildings, %u triangles, %s, decay %.2f, "
                    "%u levels%s —%s\n",
                    n, count, triangles,
                    states[n].inhabited ? "lived in" : "abandoned",
                    states[n].decay, v.levels, v.mound ? ", a mound" : "",
                    kinds.c_str());
    }
}

TEST_CASE("village records: buildings are staged once, in the cells under them") {
    using namespace world;
    data::FormDatabase db;
    auto space = std::make_unique<WorldspaceForm>();
    space->id = *core::Guid::fromString("b5b50000-0000-4000-8000-000000000001");
    space->editorId = "Overworld";
    space->cellSize = 64.0f;
    const core::Guid spaceId = space->id;
    db.add(std::move(space), WorldspaceForm::staticTypeInfo());
    WorldModel model = WorldModel::build(db);
    const data::FormHandle ws = db.handleOf(spaceId);
    const core::Guid mapGuid =
        *core::Guid::fromString("b5b50000-0000-4000-8000-000000000002");

    VillageBuildingPlan plan;
    plan.typeNames = { "hut" };
    plan.types = { building::BuildingType {} };
    for (u32 i = 0; i < 3; ++i) {
        render::terraingen::BuildingLot lot;
        lot.position = { 100.0f + 40.0f * static_cast<f32>(i), 12.0f, 70.0f };
        lot.yaw = 0.5f;
        plan.plan.lots.push_back(lot);
    }

    const VillageBuildingStage first =
        stageVillageBuildings(nullptr, db, model, ws, mapGuid, "map", plan);
    CHECK(first.buildings == 3);
    CHECK(first.cells.size() == 2); // x 100 and 140 share cell 1, 180 is cell 2
    u32 placed = 0;
    for (const data::FormHandle cell : first.cells) {
        for (const data::FormHandle ref : model.referencesIn(cell)) {
            const auto* form = static_cast<const ReferenceForm*>(db.get(ref));
            const auto* base = db.find<data::StaticForm>(form->baseForm);
            REQUIRE(base != nullptr);
            CHECK(base->collides);
            CHECK_FALSE(base->snapToGround);
            CHECK(form->position.y == doctest::Approx(12.0f));
            const auto* material =
                db.find<data::MaterialForm>(base->material);
            REQUIRE(material != nullptr);
            CHECK(material->building);
            ++placed;
        }
    }
    CHECK(placed == 3);

    // Staged again with one building fewer: the same records, the third
    // reference disabled, nothing doubled.
    plan.plan.lots.pop_back();
    const VillageBuildingStage second =
        stageVillageBuildings(nullptr, db, model, ws, mapGuid, "map", plan);
    CHECK(second.buildings == 2);
    CHECK(second.leftovers == 1);
    u32 enabled = 0, total = 0;
    for (const data::FormHandle cell : first.cells) {
        for (const data::FormHandle ref : model.referencesIn(cell)) {
            ++total;
            enabled += static_cast<const ReferenceForm*>(db.get(ref))->enabled;
        }
    }
    CHECK(total == 3);
    CHECK(enabled == 2);
}

TEST_CASE("village records: a whole building is entered by its doors") {
    using namespace world;
    data::FormDatabase db;
    auto space = std::make_unique<WorldspaceForm>();
    space->id = *core::Guid::fromString("b5b50000-0000-4000-8000-000000000011");
    space->editorId = "Overworld";
    space->cellSize = 64.0f;
    const core::Guid spaceId = space->id;
    db.add(std::move(space), WorldspaceForm::staticTypeInfo());
    WorldModel model = WorldModel::build(db);
    const data::FormHandle ws = db.handleOf(spaceId);
    const core::Guid mapGuid =
        *core::Guid::fromString("b5b50000-0000-4000-8000-000000000012");

    VillageBuildingPlan plan;
    plan.typeNames = { "house" };
    plan.types = { building::BuildingType {} };
    vector<LotInterior> interiors;
    vector<building::BuildingBake> bakes;
    for (u32 i = 0; i < 2; ++i) {
        render::terraingen::BuildingLot lot;
        lot.position = { 100.0f + 40.0f * static_cast<f32>(i), 12.0f, 70.0f };
        lot.yaw = 0.9f;
        lot.seed = 41 + i;
        lot.ruin = i == 0 ? 0.0f : 0.6f; // the second one is a ruin
        plan.plan.lots.push_back(lot);
        bakes.push_back(building::bakeBuilding(lotBuildingParams(plan, lot)));
        interiors.push_back({ bakes.back().anchors,
                              building::furnish(bakes.back(), lot.seed, true) });
    }
    CHECK(lotHasInterior(plan.plan.lots[0]));
    CHECK_FALSE(lotHasInterior(plan.plan.lots[1]));

    // What the inside adds: the roof turned over and a floor per room.
    const render::MeshData fit = building::interiorFit(bakes[0]);
    CHECK(fit.indices.size() >= bakes[0].roof.indices.size() + 6);

    // A kit of one form: every piece is a reference of it.
    auto table = std::make_unique<data::StaticForm>();
    table->id = *core::Guid::fromString("b5b50000-0000-4000-8000-000000000013");
    table->editorId = "Piece";
    VillageKit kit;
    for (core::Guid& form : kit.forms) {
        form = table->id;
    }
    db.add(std::move(table), data::StaticForm::staticTypeInfo());

    const VillageBuildingStage staged = stageVillageBuildings(
        nullptr, db, model, ws, mapGuid, "map", plan, interiors, kit);
    CHECK(staged.buildings == 2);
    CHECK(staged.interiors == 1);
    REQUIRE(staged.doors >= 1);
    CHECK(staged.furniture == interiors[0].furniture.size());
    CHECK(staged.furniture >= 2); // a bed and a chest at the least

    const render::terraingen::BuildingLot& lot = plan.plan.lots[0];
    const Quat back = glm::angleAxis(-lot.yaw, Vec3 { 0.0f, 1.0f, 0.0f });
    u32 ways = 0;
    data::forEach<DoorForm>(db, [&](const DoorForm& door) {
        const auto* marker = db.find<ReferenceForm>(door.targetMarker);
        REQUIRE(marker != nullptr);
        const auto* cell = db.find<CellForm>(marker->cell);
        REQUIRE(cell != nullptr);
        CHECK(door.displayName.empty());
        CHECK_FALSE(door.collides);
        if (cell->interior) {
            // Set down inside a room of the building, on its floor.
            const Vec3 local =
                back * (marker->position - Vec3 { 32.0f, 0.0f, 32.0f });
            bool inRoom = false;
            for (const building::Room& room : bakes[0].rooms) {
                inRoom = inRoom ||
                         (room.storey == 0 &&
                          std::abs(local.x - room.centre.x) < room.halfX &&
                          std::abs(local.z - room.centre.z) < room.halfZ);
            }
            CHECK(inRoom);
            CHECK(marker->position.y < 0.5f);
        } else {
            // Set down outside, clear of the building's walls.
            CHECK(cell->worldspace == spaceId);
            const Vec3 local = back * (marker->position - lot.position);
            bool inRoom = false;
            for (const building::Room& room : bakes[0].rooms) {
                inRoom = inRoom ||
                         (std::abs(local.x - room.centre.x) < room.halfX &&
                          std::abs(local.z - room.centre.z) < room.halfZ);
            }
            CHECK_FALSE(inRoom);
        }
        ++ways;
    });
    CHECK(ways == 2 * staged.doors);

    // Staged again: the same records, nothing doubled.
    const VillageBuildingStage again = stageVillageBuildings(
        nullptr, db, model, ws, mapGuid, "map", plan, interiors, kit);
    CHECK(again.doors == staged.doors);
    u32 doorForms = 0;
    data::forEach<DoorForm>(db, [&](const DoorForm&) { ++doorForms; });
    CHECK(doorForms == ways);
}

TEST_CASE("village records: a map's buildings round-trip through its plugin") {
    using namespace world;
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    data::registerVisualFormTypes(types);
    registerWorldFormTypes(types);
    gameplay::registerFurnitureFormTypes(types);

    // The game data: the furniture kit only.
    data::FormDatabase game;
    const auto kitForm = [&](auto form, const char* editorId, u32 n) {
        char guid[40];
        std::snprintf(guid, sizeof(guid),
                      "b7b70000-0000-4000-8000-0000000001%02u", n);
        form->id = *core::Guid::fromString(guid);
        form->editorId = editorId;
        const reflect::TypeInfo& type = form->staticTypeInfo();
        game.add(std::move(form), type);
    };
    kitForm(std::make_unique<gameplay::FurnitureForm>(), "HouseBed", 1);
    kitForm(std::make_unique<gameplay::FurnitureForm>(), "HouseBench", 2);
    kitForm(std::make_unique<gameplay::FurnitureForm>(), "HouseStool", 3);
    kitForm(std::make_unique<gameplay::FurnitureForm>(), "HouseChest", 4);
    kitForm(std::make_unique<data::StaticForm>(), "HouseTable", 5);
    const u32 gameForms = game.count();

    const core::Guid mapGuid =
        *core::Guid::fromString("b7b70000-0000-4000-8000-000000000001");
    VillageBuildingPlan plan;
    plan.typeNames = { "house" };
    plan.types = { building::BuildingType {} };
    for (u32 i = 0; i < 2; ++i) {
        render::terraingen::BuildingLot lot;
        lot.position = { 100.0f + 40.0f * static_cast<f32>(i), 12.0f, 70.0f };
        lot.yaw = 0.9f;
        lot.seed = 41 + i;
        lot.ruin = i == 0 ? 0.0f : 0.6f; // the second one is a ruin
        plan.plan.lots.push_back(lot);
    }

    data::EditSession session { game, types };
    // What stageMapRecords does first: the map is its own worldspace.
    session.createForm(WorldspaceForm::staticTypeInfo().id, "TestMap",
                       mapGuid);
    std::map<core::Guid, str> written;
    const VillageExport exported = exportVillageBuildings(
        session, game, mapGuid, "TestMap", 16.0f, plan,
        [&](const core::Guid& asset, const str& fileName,
            const render::MeshData& mesh) {
            CHECK(!mesh.indices.empty());
            written[asset] = fileName;
            return true;
        });
    REQUIRE(exported.ok);
    CHECK(exported.meshes == 3); // two buildings, one of them entered
    CHECK(written.size() == 3);
    CHECK(exported.stage.buildings == 2);
    CHECK(exported.stage.interiors == 1);
    CHECK(exported.stage.furniture >= 2);
    // The game data did not move: the export is drafts only.
    CHECK(game.count() == gameForms);

    // Exported again: the same drafts, nothing doubled.
    const u32 dirty = session.dirtyCount();
    exportVillageBuildings(
        session, game, mapGuid, "TestMap", 16.0f, plan,
        [](const core::Guid&, const str&, const render::MeshData&) {
            return true;
        });
    CHECK(session.dirtyCount() == dirty);

    // Through the file format and back.
    const data::Plugin plugin = session.exportPlugin(
        *core::Guid::fromString("b7b70000-0000-4000-8000-000000000002"),
        "test-map");
    const str toml = data::writePluginToml(plugin, types);
    const auto reparsed = data::parsePluginToml(toml, types, "test-map");
    REQUIRE(reparsed.has_value());
    data::FormDatabase resolved;
    data::resolve({ &*reparsed }, types, resolved);
    WorldModel model = WorldModel::build(resolved);

    // Every building stands in a cell of the map, on its own mesh file.
    u32 shells = 0, fits = 0;
    data::forEach<data::StaticForm>(resolved, [&](const data::StaticForm& s) {
        REQUIRE(written.contains(s.model));
        CHECK(s.collides);
        const auto* material = resolved.find<data::MaterialForm>(s.material);
        REQUIRE(material != nullptr);
        CHECK(material->building);
        (written[s.model].find("_inside") == str::npos ? shells : fits) += 1;
    });
    CHECK(shells == 2);
    CHECK(fits == 1);
    u32 outside = 0, inside = 0, furniture = 0;
    data::forEach<ReferenceForm>(resolved, [&](const ReferenceForm& ref) {
        const auto* cell = resolved.find<CellForm>(ref.cell);
        REQUIRE(cell != nullptr);
        const auto* space = resolved.find<WorldspaceForm>(cell->worldspace);
        REQUIRE(space != nullptr);
        CHECK(space->interior == cell->interior);
        CHECK((cell->interior || space->id == mapGuid));
        const bool listed = [&] {
            for (const data::FormHandle h :
                 model.referencesIn(resolved.handleOf(cell->id))) {
                if (resolved.get(h) == &ref) {
                    return true;
                }
            }
            return false;
        }();
        CHECK(listed);
        (cell->interior ? inside : outside) += 1;
        // A piece of furniture names a form of the game data.
        furniture += game.find(ref.baseForm) != nullptr ? 1 : 0;
    });
    // Outside: the two buildings, then a door and an arrival per way in.
    CHECK(outside == 2 + 2 * exported.stage.doors);
    CHECK(inside > outside);
    CHECK(furniture == exported.stage.furniture);
    const auto* placed = data::findByEditorId<ReferenceForm>(
        resolved, "TestMap_building_ref_0");
    REQUIRE(placed != nullptr);
    CHECK(placed->position.x == doctest::Approx(100.0f));
    CHECK(placed->position.y == doctest::Approx(12.0f));

    // A door leads to a marker on the other side, and back.
    u32 ways = 0;
    data::forEach<DoorForm>(resolved, [&](const DoorForm& door) {
        const auto* marker = resolved.find<ReferenceForm>(door.targetMarker);
        REQUIRE(marker != nullptr);
        CHECK(resolved.find<MarkerForm>(marker->baseForm) != nullptr);
        ++ways;
    });
    CHECK(ways == 2 * exported.stage.doors);

    // A refused mesh stages nothing.
    data::EditSession other { game, types };
    const VillageExport refused = exportVillageBuildings(
        other, game, mapGuid, "TestMap", 16.0f, plan,
        [](const core::Guid&, const str&, const render::MeshData&) {
            return false;
        });
    CHECK_FALSE(refused.ok);
    CHECK(other.dirtyCount() == 0);
}

TEST_CASE("building: the furniture stands in its room, clear of the doors") {
    using namespace building;
    u32 houses = 0, beds = 0, chests = 0, pieces = 0, triangles = 0;
    for (u32 k = 0; k < static_cast<u32>(FurnitureKind::Count); ++k) {
        const render::MeshData mesh =
            furnitureMesh(static_cast<FurnitureKind>(k));
        CHECK(!mesh.indices.empty());
        CHECK(mesh.indices.size() / 3 <= 80);
        triangles += static_cast<u32>(mesh.indices.size() / 3);
    }
    BuildingType rounded;
    rounded.lengthMin = rounded.lengthMax = 6.0f;
    rounded.depthMin = rounded.depthMax = 6.0f;
    rounded.cornerRadiusMin = rounded.cornerRadiusMax = 3.0f;
    rounded.wingsMax = 0;
    for (const BuildingType& type : { BuildingType {}, rounded }) {
        for (u32 seed = 1; seed <= 60; ++seed) {
            const BuildingBake bake =
                bakeBuilding(paramsFor(type, seed * 53, 0.6f, 0.0f));
            const vector<Furnishing> set = furnish(bake, seed * 53, true);
            ++houses;
            pieces += static_cast<u32>(set.size());
            for (size_t i = 0; i < set.size(); ++i) {
                beds += set[i].kind == FurnitureKind::Bed;
                chests += set[i].kind == FurnitureKind::Chest;
                // On the floor of a ground room, inside its walls.
                bool inRoom = false;
                for (const Room& room : bake.rooms) {
                    inRoom = inRoom ||
                             (room.storey == 0 &&
                              std::abs(set[i].position.x - room.centre.x) <
                                  room.halfX - 0.2f &&
                              std::abs(set[i].position.z - room.centre.z) <
                                  room.halfZ - 0.2f);
                }
                CHECK(inRoom);
                // Not in the way of a door: 0.8 m clear at the least
                // from where one steps in.
                for (const Anchor& anchor : bake.anchors) {
                    if (anchor.kind != Anchor::Kind::Door) {
                        continue;
                    }
                    const Vec3 outward { std::sin(anchor.yaw), 0.0f,
                                         std::cos(anchor.yaw) };
                    const Vec3 step = anchor.position -
                                      outward * (0.6f + anchor.thickness + 1.0f);
                    CHECK(glm::distance(Vec2 { step.x, step.z },
                                        Vec2 { set[i].position.x,
                                               set[i].position.z }) > 0.8f);
                }
                // No two pieces on the same spot.
                for (size_t j = i + 1; j < set.size(); ++j) {
                    CHECK(glm::distance(set[i].position, set[j].position) >
                          0.3f);
                }
            }
        }
    }
    MESSAGE("furniture: ", houses, " houses, ", pieces, " pieces, ", beds,
            " beds, ", chests, " chests; the five meshes ", triangles,
            " triangles");
    CHECK(beds >= houses * 9 / 10);
    CHECK(chests >= houses * 9 / 10);
}
