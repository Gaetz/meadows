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
            CHECK(triangles < (wings == 0 ? 1200u : 2200u));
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
        hut.wallHeightMin = 1.9f, hut.wallHeightMax = 2.1f;
        hut.wallThickness = 0.2f;
        hut.plinthHeight = 0.2f;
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
        cottage.wallHeightMin = 2.2f, cottage.wallHeightMax = 2.5f;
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
        farm.wallHeightMin = 2.7f, farm.wallHeightMax = 3.0f;
        farm.barnShareMin = 0.4f, farm.barnShareMax = 0.55f;
        farm.cartDoorWidth = 2.4f, farm.cartDoorHeight = 2.6f;
        farm.yardChance = 1.0f;
    }
    {
        building::BuildingType& barn = add("barn");
        barn.lengthMin = 8.0f, barn.lengthMax = 11.0f;
        barn.depthMin = 6.0f, barn.depthMax = 7.0f;
        barn.wallHeightMin = 3.2f, barn.wallHeightMax = 3.8f;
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
        t.wallHeightMin = 1.7f;
        t.wallHeightMax = 1.9f;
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
        t.wallHeightMin = 1.7f;
        t.wallHeightMax = 2.0f;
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
        t.wallHeightMin = 1.7f;
        t.wallHeightMax = 1.9f;
        t.wallThickness = 0.35f;
        t.roofPitchMin = 43.0f;
        t.roofPitchMax = 47.0f;
        t.roofOverhang = 0.6f;
        t.plinthHeight = 0.15f;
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
        t.wallHeightMin = 1.4f;
        t.wallHeightMax = 1.6f;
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
        t.wallHeightMin = 1.9f;
        t.wallHeightMax = 2.2f;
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
        t.wallHeightMin = 1.9f;
        t.wallHeightMax = 2.2f;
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
        t.wallHeightMin = 1.8f;
        t.wallHeightMax = 2.0f;
        t.wallThickness = 0.5f;
        t.roofPitchMin = 44.0f;
        t.roofPitchMax = 48.0f;
        t.roofOverhang = 0.3f;
        t.plinthHeight = 0.1f;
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
        t.wallHeightMin = 2.0f;
        t.wallHeightMax = 2.3f;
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
        t.wallHeightMin = 2.6f;
        t.wallHeightMax = 2.9f;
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
        t.wallHeightMin = 3.0f;
        t.wallHeightMax = 3.3f;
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
        t.wallHeightMin = 1.7f;
        t.wallHeightMax = 2.0f;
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
// gives. Run it by name with --no-skip.
TEST_CASE("building: dump the types" * doctest::skip()) {
    const char* directory = std::getenv("MEADOWS_BUILDING_DUMP");
    if (directory == nullptr) {
        return;
    }
    const char* ruinText = std::getenv("MEADOWS_BUILDING_RUIN");
    const f32 ruin =
        ruinText != nullptr ? static_cast<f32>(std::atof(ruinText)) : 0.0f;
    for (const auto& [name, type] : baseTypes()) {
        for (const u32 seed : { 3u, 17u }) {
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
