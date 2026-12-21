#include <doctest/doctest.h>

#include <cmath>

#include "DungeonFixtures.hpp"
#include "engine/dungeon/BlockMesh.hpp"
#include "engine/dungeon/DensityField.hpp"

using namespace dungeon;

namespace {

BlockParams trueBlocks() {
    BlockParams p;
    p.wear = 0.0f; // exact corners: the areas below are exact
    return p;
}

// A room 6 x 3 x 6 m with its floor at y = 0.
DensityFn roomField() {
    return [](const Vec3& p) {
        const bool in = std::abs(p.x) < 3.0f && p.y > 0.0f && p.y < 3.0f &&
                        std::abs(p.z) < 3.0f;
        return in ? -1.0f : 1.0f;
    };
}

f32 areaOf(const render::MeshData& mesh, const Vec3& normal) {
    f32 area = 0.0f;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const render::MeshVertex& a = mesh.vertices[mesh.indices[i]];
        const render::MeshVertex& b = mesh.vertices[mesh.indices[i + 1]];
        const render::MeshVertex& c = mesh.vertices[mesh.indices[i + 2]];
        if (glm::dot(a.normal, normal) > 0.9f) {
            area += 0.5f * glm::length(glm::cross(b.position - a.position,
                                                  c.position - a.position));
        }
    }
    return area;
}

} // namespace

TEST_CASE("dungeon block: a room comes out square, facing its air") {
    const render::MeshData mesh = extractBlockMesh(
        roomField(), { -8.0f, -4.0f, -8.0f }, { 8.0f, 8.0f, 8.0f },
        trueBlocks());
    REQUIRE_FALSE(mesh.vertices.empty());
    REQUIRE(mesh.indices.size() % 3 == 0);
    // Six faces, each the size of the room's.
    CHECK(areaOf(mesh, { 0, 1, 0 }) == doctest::Approx(36.0f));  // floor
    CHECK(areaOf(mesh, { 0, -1, 0 }) == doctest::Approx(36.0f)); // ceiling
    for (const Vec3& wall : { Vec3 { 1, 0, 0 }, Vec3 { -1, 0, 0 },
                              Vec3 { 0, 0, 1 }, Vec3 { 0, 0, -1 } }) {
        CHECK(areaOf(mesh, wall) == doctest::Approx(18.0f));
    }
    // Every face is wound the way its normal says, and looks at the air.
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const render::MeshVertex& a = mesh.vertices[mesh.indices[i]];
        const render::MeshVertex& b = mesh.vertices[mesh.indices[i + 1]];
        const render::MeshVertex& c = mesh.vertices[mesh.indices[i + 2]];
        const Vec3 geometric = glm::cross(b.position - a.position,
                                          c.position - a.position);
        CHECK(glm::dot(geometric, a.normal) > 0.0f);
        const Vec3 centre = (a.position + b.position + c.position) / 3.0f;
        CHECK(roomField()(centre + a.normal * 0.2f) < 0.0f);
    }
    // The floor wears the floor's layers, a wall's foot its own.
    for (const render::MeshVertex& v : mesh.vertices) {
        if (v.normal.y > 0.9f) {
            CHECK(v.uv == trueBlocks().floorLayers);
        } else if (v.normal.y < -0.9f) {
            CHECK(v.uv == trueBlocks().ceilingLayers);
        } else if (v.position.y > 1.5f) {
            CHECK(v.uv == trueBlocks().wallLayers);
        }
    }
}

TEST_CASE("dungeon block: chunks share no face and lose none") {
    const BlockParams p = trueBlocks();
    const render::MeshData whole = extractBlockMesh(
        roomField(), { -8.0f, -4.0f, -8.0f }, { 8.0f, 8.0f, 8.0f }, p);
    const render::MeshData west = extractBlockMesh(
        roomField(), { -8.0f, -4.0f, -8.0f }, { 0.0f, 8.0f, 8.0f }, p);
    const render::MeshData east = extractBlockMesh(
        roomField(), { 0.0f, -4.0f, -8.0f }, { 8.0f, 8.0f, 8.0f }, p);
    for (const Vec3& n : { Vec3 { 0, 1, 0 }, Vec3 { 0, -1, 0 },
                           Vec3 { 1, 0, 0 }, Vec3 { -1, 0, 0 },
                           Vec3 { 0, 0, 1 }, Vec3 { 0, 0, -1 } }) {
        CHECK(areaOf(west, n) + areaOf(east, n) ==
              doctest::Approx(areaOf(whole, n)));
    }
    // No air, no mesh.
    CHECK(extractBlockMesh(roomField(), { 20.0f, 0.0f, 20.0f },
                           { 30.0f, 8.0f, 30.0f }, p)
              .vertices.empty());
}

TEST_CASE("dungeon block: a sloped floor is a flight of low steps") {
    // A corridor 3 m wide rising 6 m over 12: the built stair.
    const DensityFn ramp = [](const Vec3& p) {
        const f32 floor = 0.5f * p.x;
        const bool in = p.x > 0.0f && p.x < 12.0f && std::abs(p.z) < 1.5f &&
                        p.y > floor && p.y < floor + 3.0f;
        return in ? -1.0f : 1.0f;
    };
    const BlockParams p = trueBlocks();
    const render::MeshData mesh = extractBlockMesh(
        ramp, { -2.0f, -2.0f, -4.0f }, { 14.0f, 12.0f, 4.0f }, p);
    REQUIRE_FALSE(mesh.vertices.empty());
    // Treads: the floor faces, by their run.
    vector<std::pair<f32, f32>> treads; // x of the tread, its height
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const render::MeshVertex& a = mesh.vertices[mesh.indices[i]];
        if (a.normal.y > 0.9f) {
            const render::MeshVertex& b = mesh.vertices[mesh.indices[i + 1]];
            const render::MeshVertex& c = mesh.vertices[mesh.indices[i + 2]];
            treads.push_back(
                { (a.position.x + b.position.x + c.position.x) / 3.0f,
                  a.position.y });
        }
    }
    REQUIRE(treads.size() > 20);
    // From one tread to any other within a cell's run, never more than a
    // step a walker takes.
    for (const auto& [x, y] : treads) {
        for (const auto& [x2, y2] : treads) {
            if (std::abs(x2 - x) <= p.cellXZ + 0.01f) {
                CHECK(std::abs(y2 - y) <= 0.26f);
            }
        }
    }
}

TEST_SUITE_BEGIN("slow");

TEST_CASE("dungeon block: a built dungeon bakes square and walkable") {
    for (u32 seed = 1; seed <= 3; ++seed) {
        DungeonParams p = dungeon_test::bakeParams(seed);
        p.carve.built = true;
        p.carve.noiseAmplitude = 0.0f;
        p.carve.voidNoise = 0.0f;
        p.carve.corridorWobble = 0.0f;
        p.carve.tunnelRadius = 1.6f;
        p.carve.roomHeight = 4.2f;
        p.space.cellSpacing = 12.0f;
        p.space.floorSpacing = 6.0f;
        p.space.slotHeightJitter = 0.0f;
        p.space.roomRadiusMin = 3.5f;
        p.space.roomRadiusMax = 5.0f;
        p.space.chamberShare = 1.0;
        p.space.spaces = 1;
        p.space.spaceHeadroom = 6.0f;
        p.mission.foreshadow = false;
        const DungeonBakeResult r = bakeDungeon(p);
        CAPTURE(seed);
        REQUIRE_FALSE(r.empty());
        CHECK(r.built);
        CHECK(r.metrics.layouts <= 4);
        CHECK(r.countOf(AnchorKind::Chest) == 1);
        u32 faces = 0;
        for (const auto& cell : r.cellMeshes) {
            for (const render::MeshVertex& v : cell.mesh.vertices) {
                // Plumb, level, nothing in between.
                const Vec3 n = glm::abs(v.normal);
                CHECK(std::max(n.x, std::max(n.y, n.z)) > 0.99f);
                CHECK(v.color.r >= 0.0f);
                CHECK(v.color.r <= 1.0f);
            }
            faces += static_cast<u32>(cell.mesh.indices.size()) / 6;
        }
        MESSAGE("seed ", seed, ": ", faces, " masonry faces, ",
                r.metrics.layouts, " layout(s), critical path ",
                r.metrics.criticalPath);
    }
}

TEST_SUITE_END();
