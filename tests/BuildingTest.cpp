#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <map>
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

} // namespace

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
