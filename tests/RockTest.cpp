#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <tuple>

#include <glm/glm.hpp>

#include "engine/core/Math.hpp"
#include "engine/rock/Cliff.hpp"
#include "engine/rock/Rock.hpp"

// The rock generator (docs/PAYSAGE.md): pure, deterministic, headless.

namespace {

bool sameBytes(const render::MeshData& a, const render::MeshData& b) {
    return a.vertices.size() == b.vertices.size() &&
           a.indices == b.indices &&
           std::memcmp(a.vertices.data(), b.vertices.data(),
                       a.vertices.size() * sizeof(render::MeshVertex)) == 0;
}

u32 trianglesOf(const render::MeshData& mesh) {
    return static_cast<u32>(mesh.indices.size() / 3);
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

// The edges only one triangle uses, once vertices at the same place are
// taken as one, that lie above `floor`: a rock is open at its root and
// nowhere else.
size_t openEdgesAbove(const render::MeshData& mesh, f32 floor) {
    using Key = std::tuple<i64, i64, i64>;
    std::map<Key, u32> ids;
    vector<u32> welded(mesh.vertices.size());
    vector<f32> heights;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3& p = mesh.vertices[i].position;
        const Key key { std::llround(p.x * 500.0f), std::llround(p.y * 500.0f),
                        std::llround(p.z * 500.0f) };
        const auto [it, added] =
            ids.try_emplace(key, static_cast<u32>(ids.size()));
        if (added) {
            heights.push_back(p.y);
        }
        welded[i] = it->second;
    }
    std::map<std::pair<u32, u32>, u32> uses;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        for (u32 k = 0; k < 3; ++k) {
            u32 a = welded[mesh.indices[i + k]];
            u32 b = welded[mesh.indices[i + (k + 1) % 3]];
            if (a == b) {
                continue;
            }
            if (a > b) {
                std::swap(a, b);
            }
            ++uses[{ a, b }];
        }
    }
    size_t open = 0;
    for (const auto& [edge, count] : uses) {
        if (count == 1 && (heights[edge.first] > floor ||
                           heights[edge.second] > floor)) {
            ++open;
        }
    }
    return open;
}

// Whether the ray from `origin` along `dir` meets the triangle within
// `reach`.
bool rayMeets(const Vec3& origin, const Vec3& dir, f32 reach, const Vec3& a,
              const Vec3& b, const Vec3& c) {
    const Vec3 e1 = b - a;
    const Vec3 e2 = c - a;
    const Vec3 p = glm::cross(dir, e2);
    const f32 det = glm::dot(e1, p);
    if (std::abs(det) < 1.0e-9f) {
        return false;
    }
    const Vec3 s = origin - a;
    const f32 u = glm::dot(s, p) / det;
    const Vec3 q = glm::cross(s, e1);
    const f32 v = glm::dot(dir, q) / det;
    const f32 along = glm::dot(e2, q) / det;
    return u >= -1.0e-4f && v >= -1.0e-4f && u + v <= 1.0001f &&
           along >= 0.0f && along <= reach;
}

// The share of a rock's surface above the ground that HANGS: the
// underside of a bed (facing down the bedding normal) with nothing under
// it. A bed bites a little into the one that carries it, so a carried
// underside lies just below a top face; a hanging one does not.
f32 hangingShare(const render::MeshData& mesh, const rock::RockParams& params) {
    const f32 dip = glm::radians(params.dipDeg);
    const Vec3 bedding { 0.0f, std::cos(dip), std::sin(dip) };
    const f32 reach = 0.02f * params.height / std::cos(dip);
    const auto corner = [&](size_t i) -> const Vec3& {
        return mesh.vertices[mesh.indices[i]].position;
    };
    f32 all = 0.0f;
    f32 hanging = 0.0f;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3 cross =
            glm::cross(corner(i + 1) - corner(i), corner(i + 2) - corner(i));
        const f32 area = 0.5f * glm::length(cross);
        if (area < 1.0e-8f || corner(i).y + corner(i + 1).y + corner(i + 2).y <= 0.0f) {
            continue;
        }
        all += area;
        if (glm::dot(cross, bedding) > -0.7f * 2.0f * area) {
            continue;
        }
        for (u32 k = 0; k < 3; ++k) {
            const Vec3 point = 0.6f * corner(i + k) +
                               0.2f * corner(i + (k + 1) % 3) +
                               0.2f * corner(i + (k + 2) % 3);
            bool carried = point.y <= 0.0f; // in the ground
            for (size_t j = 0; j + 2 < mesh.indices.size() && !carried; j += 3) {
                carried = j != i && rayMeets(point, bedding, reach, corner(j),
                                             corner(j + 1), corner(j + 2));
            }
            if (!carried) {
                hanging += area / 3.0f;
            }
        }
    }
    return all > 0.0f ? hanging / all : 0.0f;
}

// The triangles a shape may cost, near / mid / far.
struct Budget {
    u32 near;
    u32 mid;
    u32 far;
};

Budget budgetOf(rock::RockShape shape) {
    switch (shape) {
    case rock::RockShape::Outcrop:
        return { 310, 260, 40 };
    case rock::RockShape::Slab:
        return { 170, 125, 36 };
    case rock::RockShape::Boulder:
        return { 130, 112, 36 };
    case rock::RockShape::Pebble:
    case rock::RockShape::Count:
        break;
    }
    // One level: a pebble is the same mesh at every distance.
    return { 26, 26, 26 };
}

void writeObj(const std::string& path, const render::MeshData& mesh) {
    std::ofstream out(path);
    // The fourth number is the preview's colour layer: the tops of the
    // beds in one tone, their sides in another.
    for (const render::MeshVertex& v : mesh.vertices) {
        out << "v " << v.position.x << ' ' << v.position.y << ' '
            << v.position.z << ' ' << (v.normal.y > 0.75f ? 3 : 0) << "\n";
    }
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        out << "f " << 1 + mesh.indices[i] << ' ' << 1 + mesh.indices[i + 1]
            << ' ' << 1 + mesh.indices[i + 2] << "\n";
    }
}

} // namespace

TEST_CASE("rock: the same parameters give the same bytes") {
    for (u32 s = 0; s < static_cast<u32>(rock::RockShape::Count); ++s) {
        const rock::RockParams params = rock::paramsFor(
            rock::baseType(static_cast<rock::RockShape>(s)), 11u);
        for (u32 detail = 0; detail < 3; ++detail) {
            CHECK(sameBytes(rock::bakeRock(params, detail),
                            rock::bakeRock(params, detail)));
        }
    }
    const rock::RockType type = rock::baseType(rock::RockShape::Outcrop);
    CHECK(!sameBytes(rock::bakeRock(rock::paramsFor(type, 1u)),
                     rock::bakeRock(rock::paramsFor(type, 2u))));
}

TEST_CASE("rock: every shape is sound, closed above its root, in budget") {
    for (u32 s = 0; s < static_cast<u32>(rock::RockShape::Count); ++s) {
        const rock::RockShape shape = static_cast<rock::RockShape>(s);
        const rock::RockType type = rock::baseType(shape);
        const Budget budget = budgetOf(shape);
        const u32 limits[3] = { budget.far, budget.mid, budget.near };
        u32 most[3] = { 0, 0, 0 };
        u32 sum[3] = { 0, 0, 0 };
        f32 worstUnder = 0.0f;
        f32 sumUnder = 0.0f;
        for (u32 seed = 1; seed <= 40; ++seed) {
            const rock::RockParams params = rock::paramsFor(type, seed);
            CAPTURE(s);
            CAPTURE(seed);
            for (u32 detail = 0; detail < 3; ++detail) {
                CAPTURE(detail);
                const render::MeshData mesh = rock::bakeRock(params, detail);
                checkSound(mesh);
                CHECK(trianglesOf(mesh) <= limits[detail]);
                most[detail] = std::max(most[detail], trianglesOf(mesh));
                if (detail == 2) {
                    const f32 under = hangingShare(mesh, params);
                    worstUnder = std::max(worstUnder, under);
                    // The rule of support: no more hangs than the
                    // slight overhang of a bed over the one below.
                    CHECK(under < 0.05f);
                    sumUnder += under;
                }
                sum[detail] += trianglesOf(mesh);
                // Open at the root only: nothing gapes above it.
                CHECK(openEdgesAbove(mesh, -params.rootDepth + 0.01f) == 0);
            }
        }
        const std::string report =
            std::string(rock::shapeName(shape)) +
            " triangles, far/mid/near: mean " + std::to_string(sum[0] / 40) +
            "/" + std::to_string(sum[1] / 40) + "/" +
            std::to_string(sum[2] / 40) + ", most " + std::to_string(most[0]) +
            "/" + std::to_string(most[1]) + "/" + std::to_string(most[2]);
        MESSAGE(report);
        const std::string hang =
            std::string(rock::shapeName(shape)) + " hanging undersides, per mille " +
            "of the surface: mean " +
            std::to_string(static_cast<int>(sumUnder / 40.0f * 1000.0f)) +
            ", worst " + std::to_string(static_cast<int>(worstUnder * 1000.0f));
        MESSAGE(hang);
    }
}

TEST_CASE("rock: it stands as tall as asked and roots below the ground") {
    for (u32 s = 0; s < static_cast<u32>(rock::RockShape::Count); ++s) {
        const rock::RockType type =
            rock::baseType(static_cast<rock::RockShape>(s));
        for (u32 seed = 1; seed <= 20; ++seed) {
            const rock::RockParams params = rock::paramsFor(type, seed);
            const rock::RockBounds bounds =
                rock::boundsOf(rock::bakeRock(params, 0));
            CAPTURE(s);
            CAPTURE(seed);
            // The far level has no weathering: the crest is exact but
            // for the joints' lean.
            CHECK(bounds.height ==
                  doctest::Approx(params.height).epsilon(0.2));
            CHECK(bounds.depth ==
                  doctest::Approx(params.rootDepth).epsilon(0.02));
            // Dipping beds lean: the rock reaches past its plan
            // radius by what its height and root run down the dip.
            const f32 run = (params.height + params.rootDepth) *
                            (std::tan(glm::radians(params.dipDeg)) + 0.5f);
            CHECK(bounds.radius < 1.6f * params.radius + run);
        }
    }
}

// A bench, not a test: writes every base shape as .obj files into the
// directory MEADOWS_ROCK_DUMP names, three seeds each (or the one
// MEADOWS_ROCK_SEED names) at the detail MEADOWS_ROCK_DETAIL gives. Run
// it by name with --no-skip; tools/scripts/building_preview.py draws them.
namespace {

// A straight escarpment: 40 m of rise over 12 m of run, facing -z.
f32 escarpment(f32, f32 z) {
    const f32 t = glm::clamp(z / 12.0f + 0.5f, 0.0f, 1.0f);
    return 40.0f * t * t * (3.0f - 2.0f * t);
}

} // namespace

TEST_CASE("rock: a cliff is masoned where the ground is steep, and only there") {
    rock::CliffParams params;
    params.halfAlong = 40.0f;
    params.halfAcross = 24.0f;
    // Blocks small against the wall, so there are many to judge.
    params.bedThickness = 10.0f;
    params.wallThickness = 10.0f;
    params.blockLength = 22.0f;
    params.splitChance = 0.6f;
    const rock::CliffGround ground { .height = escarpment };
    const rock::CliffMesh wall = rock::bakeCliff(params, ground);
    CHECK(sameBytes(wall.mesh, rock::bakeCliff(params, ground).mesh));
    CHECK(wall.blocks > 20);
    // A low budget: a wall of 80 by 40 m stays under 6000 triangles.
    CHECK(wall.mesh.indices.size() / 3 < 6000);
    // Seen from afar the same blocks are carved with fewer cuts: under
    // half the triangles, and none of them further out than the least cut
    // left, whichever way one looks (the bevels, 0.6 m, are left too).
    constexpr f32 kLeastCut = 1.0f;
    const rock::CliffMesh formed = rock::bakeCliff(
        params, ground, { {}, { .leastCut = kLeastCut } });
    CHECK(sameBytes(formed.mesh, wall.mesh));
    REQUIRE(formed.forms.size() == 2);
    CHECK(formed.forms[1].indices.size() * 2 < wall.mesh.indices.size());
    for (const Vec3 way : { Vec3 { 0.0f, 0.0f, -1.0f }, Vec3 { 0.0f, 1.0f, 0.0f },
                            Vec3 { 1.0f, 0.0f, 0.0f },
                            Vec3 { -1.0f, 0.0f, 0.0f } }) {
        const auto reach = [&](const render::MeshData& mesh) {
            f32 most = -1.0e30f;
            for (const render::MeshVertex& v : mesh.vertices) {
                most = glm::max(most, glm::dot(way, v.position));
            }
            return most;
        };
        const f32 off = reach(formed.forms[1]) - reach(wall.mesh);
        CHECK(off > -0.01f);
        CHECK(off < kLeastCut + 1.0f);
    }
    MESSAGE("masoned wall: " << wall.blocks << " blocks, "
                             << wall.mesh.indices.size() / 3
                             << " triangles; sharp "
                             << formed.forms[0].indices.size() / 3 << ", far "
                             << formed.forms[1].indices.size() / 3);
    // Every block stands on the face: none strays over the flat ground
    // at its foot or on its top.
    for (const render::MeshVertex& v : wall.mesh.vertices) {
        CHECK(std::abs(v.position.z) < 24.0f);
        CHECK(v.position.y < 40.0f + 6.0f);
    }
    // A walkable slope gets no block at all.
    const rock::CliffMesh ramp = rock::bakeCliff(
        params, { .height = [](f32, f32 z) { return 0.5f * z; } });
    CHECK(ramp.blocks == 0);
    CHECK(ramp.mesh.indices.empty());
}

TEST_CASE("rock: a cliff broken into stones stands where its blocks do") {
    rock::CliffParams params;
    params.halfAlong = 40.0f;
    params.halfAcross = 24.0f;
    const rock::CliffGround ground { .height = escarpment };
    const vector<rock::CliffForm> forms { { .fractured = true } };
    const rock::CliffMesh wall = rock::bakeCliff(params, ground, forms);
    REQUIRE(wall.forms.size() == 1);
    const render::MeshData& stones = wall.forms.front();
    CHECK(sameBytes(stones, rock::bakeCliff(params, ground, forms).forms[0]));
    CHECK(stones.indices.size() > 4 * wall.mesh.indices.size());
    // Made later from the blocks kept, without reading the ground again,
    // they are the same.
    REQUIRE(wall.masonry != nullptr);
    for (const rock::CliffForm& form :
         { rock::CliffForm { .fractured = true },
           rock::CliffForm { .bevels = true, .fractured = true },
           rock::CliffForm { .leastCut = 1.0f, .buried = 3.0f } }) {
        CHECK(sameBytes(rock::cliffForm(*wall.masonry, form, ground.height),
                        rock::bakeCliff(params, ground, { form }).forms[0]));
    }
    // Whichever way one looks they end short of the blocks, by the setback
    // at most, never past them.
    for (u32 k = 0; k < 16; ++k) {
        const f32 a = static_cast<f32>(k) * core::kTau / 16.0f;
        for (const f32 lift : { 0.0f, 0.6f }) {
            const Vec3 way =
                glm::normalize(Vec3 { std::cos(a), lift, std::sin(a) });
            const auto reach = [&](const render::MeshData& mesh) {
                f32 most = -1.0e30f;
                for (const render::MeshVertex& v : mesh.vertices) {
                    most = glm::max(most, glm::dot(way, v.position));
                }
                return most;
            };
            const f32 short_ = reach(wall.mesh) - reach(stones);
            // The blocks' own edges are rounded, the stones' form starts
            // from the sharp one.
            CHECK(short_ > -params.crownBevel);
            // The wall runs from edge to edge of the patch: only the way it
            // faces tells its setback.
            if (way.z < -0.8f) {
                CHECK(short_ < params.fracture.depth + 0.3f);
            }
        }
    }
    for (const render::MeshVertex& v : stones.vertices) {
        REQUIRE(std::isfinite(v.position.x + v.position.y + v.position.z));
        REQUIRE(glm::length(v.normal) == doctest::Approx(1.0f).epsilon(0.01));
    }
    params.fracture.depth = 0.0f; // whole blocks
    CHECK(rock::bakeCliff(params, ground, forms).forms[0].indices.size() <
          wall.mesh.indices.size() * 2);
    MESSAGE("broken into stones: " << stones.indices.size() / 3
                                   << " triangles, whole "
                                   << wall.mesh.indices.size() / 3);
}

TEST_CASE("rock: no block hangs over the ground at its foot") {
    rock::CliffParams params;
    params.halfAlong = 40.0f;
    params.halfAcross = 24.0f;
    const rock::CliffMesh wall =
        rock::bakeCliff(params, { .height = escarpment });
    // The lowest of the wall, column by column over its faces, is in the
    // ground.
    constexpr i32 kColumns = 24;
    vector<f32> clear(kColumns, 1.0e30f);
    const render::MeshData& mesh = wall.mesh;
    constexpr i32 kSteps = 24;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3 a = mesh.vertices[mesh.indices[i]].position;
        const Vec3 b = mesh.vertices[mesh.indices[i + 1]].position;
        const Vec3 c = mesh.vertices[mesh.indices[i + 2]].position;
        for (i32 u = 0; u <= kSteps; ++u) {
            for (i32 v = 0; u + v <= kSteps; ++v) {
                const Vec3 p = a + (b - a) * (static_cast<f32>(u) / kSteps) +
                               (c - a) * (static_cast<f32>(v) / kSteps);
                const i32 column =
                    static_cast<i32>(std::floor((p.x + 36.0f) / 3.0f));
                if (column >= 0 && column < kColumns) {
                    f32& lowest = clear[static_cast<size_t>(column)];
                    lowest = glm::min(lowest, p.y - escarpment(p.x, p.z));
                }
            }
        }
    }
    for (const f32 lowest : clear) {
        CHECK(lowest < 0.0f);
    }
}

TEST_CASE("rock: a path through a cliff stays open") {
    rock::CliffParams params;
    params.halfAlong = 40.0f;
    params.halfAcross = 24.0f;
    // A way 10 m wide climbs straight through the wall.
    const rock::CliffGround ground {
        .height = escarpment,
        .bare = [](f32 x, f32) { return std::abs(x - 7.0f) < 5.0f; },
        .core = [](f32 x, f32) { return std::abs(x - 7.0f) < 2.5f; }
    };
    const rock::CliffMesh wall = rock::bakeCliff(params, ground);
    CHECK(wall.blocks > 1);
    const auto side = [](const render::MeshVertex& v) {
        return v.position.x < 7.0f;
    };
    for (const render::MeshVertex& v : wall.mesh.vertices) {
        CHECK(std::abs(v.position.x - 7.0f) > 2.5f);
    }
    // No block bridges it either.
    const auto& mesh = wall.mesh;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const bool a = side(mesh.vertices[mesh.indices[i]]);
        CHECK(a == side(mesh.vertices[mesh.indices[i + 1]]));
        CHECK(a == side(mesh.vertices[mesh.indices[i + 2]]));
    }
    MESSAGE("wall with a path through: " << wall.blocks << " blocks, "
                                         << mesh.indices.size() / 3
                                         << " triangles");
}

namespace {

// The share of the wall's face, seen from the front, that is in blocks at
// least this tall.
f32 shareTaller(const rock::CliffMesh& wall, f32 tall) {
    f32 all = 0.0f;
    f32 over = 0.0f;
    for (const Vec3& size : wall.sizes) {
        all += size.x * size.y;
        over += size.y >= tall ? size.x * size.y : 0.0f;
    }
    return all > 0.0f ? over / all : 0.0f;
}

// The share of the patch, from above, that blocks stand on.
f32 shareCovered(const render::MeshData& mesh, f32 halfAlong, f32 halfAcross) {
    u32 all = 0;
    u32 covered = 0;
    for (f32 z = -halfAcross + 1.0f; z < halfAcross; z += 2.0f) {
        for (f32 x = -halfAlong + 1.0f; x < halfAlong; x += 2.0f) {
            ++all;
            for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                const Vec3 a = mesh.vertices[mesh.indices[i]].position;
                const Vec3 b = mesh.vertices[mesh.indices[i + 1]].position;
                const Vec3 c = mesh.vertices[mesh.indices[i + 2]].position;
                const f32 area =
                    (b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z);
                if (area < 1.0e-3f) {
                    continue;
                }
                const f32 u =
                    ((z - a.z) * (c.x - a.x) - (x - a.x) * (c.z - a.z)) / area;
                const f32 v =
                    ((b.z - a.z) * (x - a.x) - (b.x - a.x) * (z - a.z)) / area;
                if (u >= 0.0f && v >= 0.0f && u + v <= 1.0f) {
                    ++covered;
                    break;
                }
            }
        }
    }
    return static_cast<f32>(covered) / static_cast<f32>(all);
}

} // namespace

TEST_CASE("rock: a worn crest is rounded, and wear only takes rock away") {
    rock::CliffParams params;
    params.halfAlong = 80.0f;
    params.halfAcross = 24.0f;
    const rock::CliffGround ground { .height = escarpment };
    struct Crest {
        // m2 leaning 18 to 44 degrees back: past any front, and short of the
        // crown's bevel, which the wear takes the place of.
        f32 shoulder { 0.0f };
        f32 highest { -1.0e30f };
    };
    const auto crestOf = [&](f32 wear) {
        params.crownWear = wear;
        const rock::CliffMesh wall = rock::bakeCliff(params, ground);
        const render::MeshData& mesh = wall.mesh;
        REQUIRE(!mesh.indices.empty());
        Crest crest;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const Vec3 a = mesh.vertices[mesh.indices[i]].position;
            const Vec3 b = mesh.vertices[mesh.indices[i + 1]].position;
            const Vec3 c = mesh.vertices[mesh.indices[i + 2]].position;
            const Vec3 twice = glm::cross(b - a, c - a);
            const f32 size = glm::length(twice);
            crest.highest =
                glm::max(crest.highest, glm::max(a.y, glm::max(b.y, c.y)));
            if (size < 1.0e-6f) {
                continue;
            }
            const f32 rise = twice.y / size;
            if (rise > 0.3f && rise < 0.7f) {
                crest.shoulder += 0.5f * size;
            }
        }
        return crest;
    };
    const Crest cut = crestOf(0.0f);
    const Crest worn = crestOf(0.6f);
    MESSAGE("shoulders: " << cut.shoulder << " m2 as cut, " << worn.shoulder
                          << " m2 worn");
    CHECK(worn.shoulder > 1.5f * cut.shoulder);
    CHECK(crestOf(1.0f).shoulder > worn.shoulder);
    // The bevel it replaces took a little off too.
    CHECK(worn.highest <= cut.highest + 0.05f);
}

TEST_CASE("rock: a hillside carries crags with bare slope between them") {
    rock::CliffParams params;
    params.halfAlong = 90.0f;
    params.halfAcross = 90.0f;
    params.cragSize = 60.0f;
    params.cragShare = 0.28f; // its own: the default is a matter of taste
    // A mountainside made of steps: 28 m of slope, then a sharp rise of 12.
    const rock::CliffGround ground { .height = [](f32, f32 z) {
        const f32 turns = std::floor(z / 36.0f);
        const f32 in = z - turns * 36.0f;
        return turns * 33.0f + (in < 28.0f ? 0.75f * in
                                           : 21.0f + 1.5f * (in - 28.0f));
    } };
    const f32 crags = shareCovered(rock::bakeCliff(params, ground).mesh,
                                   params.halfAlong, params.halfAcross);
    params.cragShare = 1.0f;
    const f32 all = shareCovered(rock::bakeCliff(params, ground).mesh,
                                 params.halfAlong, params.halfAcross);
    MESSAGE("a stepped hillside: " << 100.0f * crags << " % under crags, "
                                   << 100.0f * all << " % where all may be");
    CHECK(crags > 0.05f);
    CHECK(crags < 0.6f);
    CHECK(all > crags + 0.15f);
}

TEST_CASE("rock: a tall wall goes up in one piece") {
    rock::CliffParams params;
    params.halfAlong = 80.0f;
    params.halfAcross = 50.0f;
    // 100 m of rise over 45 m, hollowed a little on the way.
    const rock::CliffGround ground { .height = [](f32 x, f32 z) {
        const f32 t = glm::clamp((z + 22.0f) / 45.0f, 0.0f, 1.0f);
        return 100.0f * t + 3.0f * std::sin(9.0f * t) +
               2.0f * std::sin(x * 0.05f);
    } };
    const f32 one = shareTaller(rock::bakeCliff(params, ground), 40.0f);
    params.wallThickness = 20.0f;
    params.bedThickness = 20.0f;
    const f32 stacked = shareTaller(rock::bakeCliff(params, ground), 40.0f);
    MESSAGE("a wall of 100 m: " << 100.0f * one
                                << " % of it in blocks over 40 m");
    CHECK(one > 0.6f);
    CHECK(stacked < 0.1f);
}

TEST_CASE("rock: dump the types" * doctest::skip()) {
    const char* directory = std::getenv("MEADOWS_ROCK_DUMP");
    if (directory == nullptr) {
        return;
    }
    const char* detailText = std::getenv("MEADOWS_ROCK_DETAIL");
    const u32 detail =
        detailText != nullptr ? static_cast<u32>(std::atoi(detailText)) : 2u;
    const char* seedText = std::getenv("MEADOWS_ROCK_SEED");
    const vector<u32> seeds =
        seedText != nullptr
            ? vector<u32> { static_cast<u32>(std::atoi(seedText)) }
            : vector<u32> { 3u, 17u, 42u };
    for (u32 s = 0; s < static_cast<u32>(rock::RockShape::Count); ++s) {
        const rock::RockShape shape = static_cast<rock::RockShape>(s);
        for (const u32 seed : seeds) {
            writeObj(std::string(directory) + "/" + rock::shapeName(shape) +
                         "_" + std::to_string(seed) + ".obj",
                     rock::bakeRock(rock::paramsFor(rock::baseType(shape),
                                                    seed),
                                    detail));
        }
    }
}
