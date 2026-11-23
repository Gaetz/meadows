#include <doctest/doctest.h>

#include <cmath>
#include <cstring>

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
        const building::BuildingBake bake = building::bakeBuilding(params);
        checkSound(bake.walls);
        checkSound(bake.roof);
        checkSound(bake.timber);
        // On the ground, taller than its walls, wider than its footprint
        // by the roof's overhang.
        CHECK(std::abs(bake.boundsMin.y) < 0.15f);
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
    for (const render::MeshVertex& v : square.walls.vertices) {
        frontMin = glm::min(frontMin, v.position.z);
    }
    CHECK(frontMin == doctest::Approx(-(params.depth + params.wallThickness) *
                                      0.5f));
}
