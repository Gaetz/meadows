#include <doctest/doctest.h>

#include <cmath>

#include "DungeonFixtures.hpp"
#include "engine/dungeon/DungeonKit.hpp"

using namespace dungeon;

namespace {

struct Extent {
    Vec3 lo { 1e9f };
    Vec3 hi { -1e9f };
};

Extent extentOf(const render::MeshData& mesh) {
    Extent e;
    for (const render::MeshVertex& v : mesh.vertices) {
        e.lo = glm::min(e.lo, v.position);
        e.hi = glm::max(e.hi, v.position);
    }
    return e;
}

// Every triangle wound the way its vertices' normal says.
bool woundOutward(const render::MeshData& mesh) {
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const render::MeshVertex& a = mesh.vertices[mesh.indices[i]];
        const render::MeshVertex& b = mesh.vertices[mesh.indices[i + 1]];
        const render::MeshVertex& c = mesh.vertices[mesh.indices[i + 2]];
        if (glm::dot(glm::cross(b.position - a.position,
                                c.position - a.position),
                     a.normal) <= 0.0f) {
            return false;
        }
    }
    return !mesh.indices.empty();
}

} // namespace

TEST_CASE("dungeon kit: an arch leaves its opening clear") {
    const KitLook look { { 3.0f, 1.0f }, 5 };
    const render::MeshData arch = archMesh(3.0f, 3.0f, 0.7f, look);
    CHECK(woundOutward(arch));
    const Extent e = extentOf(arch);
    CHECK(e.lo.y == doctest::Approx(0.0f).epsilon(0.01));
    CHECK(e.hi.y > 3.0f);  // the ring stands over the crown
    CHECK(e.hi.y < 3.9f);
    CHECK(e.hi.x > 1.5f);  // jambs outside the opening
    CHECK(e.hi.z > 0.34f); // its depth, give or take the wear
    CHECK(e.hi.z < 0.4f);
    // Nothing of it stands in the way: no vertex inside the opening, well
    // clear of its edge.
    for (const render::MeshVertex& v : arch.vertices) {
        const bool inJambs = std::abs(v.position.x) < 1.35f &&
                             v.position.y < 1.4f;
        const bool underCrown = glm::length(Vec2 { v.position.x,
                                                   v.position.y - 1.5f }) <
                                    1.35f &&
                                v.position.y >= 1.5f;
        CHECK_FALSE(inJambs);
        CHECK_FALSE(underCrown);
        CHECK(v.uv == look.layers);
    }
    const render::MeshData lintel = lintelMesh(2.0f, 2.4f, 0.7f, look);
    CHECK(woundOutward(lintel));
    CHECK(extentOf(lintel).hi.y > 2.4f);
    for (const render::MeshVertex& v : lintel.vertices) {
        CHECK_FALSE((std::abs(v.position.x) < 0.9f && v.position.y < 2.35f));
    }
}

TEST_CASE("dungeon kit: every piece is a sound mesh standing on the floor") {
    const KitLook look { { 3.0f, 2.0f }, 9 };
    const render::MeshData column = columnMesh(5.0f, 0.36f, look);
    CHECK(woundOutward(column));
    CHECK(extentOf(column).hi.y == doctest::Approx(5.0f));
    CHECK(extentOf(column).hi.x < 0.7f);
    const render::MeshData pier = pierMesh(4.0f, 0.8f, look);
    CHECK(woundOutward(pier));
    CHECK(extentOf(pier).hi.y == doctest::Approx(4.0f).epsilon(0.02));
    const render::MeshData parapet = parapetMesh(2.0f, look);
    CHECK(woundOutward(parapet));
    CHECK(extentOf(parapet).hi.y < 1.0f); // low: a hand on it, not a wall
    CHECK(extentOf(parapet).hi.x <= 1.001f);
    const render::MeshData tomb = sarcophagusMesh(look);
    CHECK(woundOutward(tomb));
    CHECK(extentOf(tomb).hi.y > 1.0f);
    CHECK(woundOutward(altarMesh(look)));
    const render::MeshData rubble = rubbleMesh(look);
    CHECK_FALSE(rubble.vertices.empty());
    CHECK(extentOf(rubble).hi.y < 0.9f);
    const render::MeshData boulder = boulderMesh(0.8f, look);
    CHECK_FALSE(boulder.vertices.empty());
    CHECK(boulder.indices.size() % 3 == 0);
    CHECK(extentOf(boulder).hi.y > 0.3f);
    // Same look, same piece; another seed wears it otherwise.
    CHECK(sarcophagusMesh(look).vertices[40].position ==
          tomb.vertices[40].position);
}

TEST_SUITE_BEGIN("slow");

TEST_CASE("dungeon kit: a vault springs from the walls, clear of the way") {
    const KitLook look { { 16.0f, 18.0f }, 5 };
    const render::MeshData vault = vaultMesh(2.6f, 3.0f, 3.0f, look);
    CHECK(woundOutward(vault));
    const Extent e = extentOf(vault);
    CHECK(e.lo.z == doctest::Approx(-1.5f));
    CHECK(e.hi.z == doctest::Approx(1.5f));
    CHECK(e.hi.y > 3.0f); // into the roof it lines
    // Nothing under the round, nothing below where it springs.
    for (const render::MeshVertex& v : vault.vertices) {
        CHECK(glm::length(Vec2 { v.position.x, v.position.y - 1.7f }) > 1.29f);
        CHECK(v.position.y > 1.3f);
    }
}

TEST_CASE("dungeon kit: left and grown things are sound, and lie as they should") {
    const KitLook look { { 19.0f, 16.0f }, 11 };
    const render::MeshData rails = railsMesh(2.0f, look);
    CHECK(woundOutward(rails));
    CHECK(extentOf(rails).lo.z == doctest::Approx(-1.0f));
    CHECK(extentOf(rails).hi.z == doctest::Approx(1.0f));
    CHECK(extentOf(rails).hi.y < 0.2f); // nothing to trip the walker
    const render::MeshData cart = cartMesh(look);
    CHECK(woundOutward(cart));
    CHECK(extentOf(cart).lo.y == doctest::Approx(0.0f).epsilon(0.01));
    for (u32 seed = 1; seed <= 6; ++seed) {
        const KitLook drawn { { 12.0f, 8.0f }, seed };
        for (const render::MeshData& mesh :
             { urnMesh(drawn), bonesMesh(drawn), mushroomsMesh(drawn),
               drumsMesh(0.36f, drawn) }) {
            CHECK(woundOutward(mesh));
            const Extent e = extentOf(mesh);
            CHECK(e.lo.y > -0.12f); // on the floor, not under it
            CHECK(e.lo.y < 0.05f);
            CHECK(e.hi.y < 1.3f);
        }
        // Icicles hang: rooted a little into the roof, the rest below.
        const render::MeshData ice = iciclesMesh(drawn);
        CHECK(woundOutward(ice));
        CHECK(extentOf(ice).hi.y == doctest::Approx(0.3f));
        CHECK(extentOf(ice).lo.y < -0.3f);
        CHECK(extentOf(ice).lo.y > -1.6f);
    }
    // The same draw, the same piece.
    CHECK(urnMesh(look).vertices.size() == urnMesh(look).vertices.size());
    CHECK(bonesMesh(look).vertices[30].position ==
          bonesMesh(look).vertices[30].position);
}

TEST_CASE("dungeon kit: the way in stands proud of what it leads under") {
    for (const bool rock : { true, false }) {
        for (const bool arch : { true, false }) {
            EntranceParams params;
            params.rock = rock;
            params.arch = arch;
            params.mound = rock ? 3.6f : 7.5f;
            const render::MeshData mesh = entranceMesh(params, 11);
            CHECK(woundOutward(mesh));
            const Extent e = extentOf(mesh);
            CHECK(e.lo.y < -1.0f);              // sunk: meets sloping ground
            CHECK(e.hi.y > params.height);      // roofed over
            CHECK(e.lo.z < -params.mound);      // the heap, behind
            CHECK(e.hi.z < 1.2f);               // nothing far before the door
        }
    }
    // The doorway of a round heap is not inside it: no heap vertex before
    // the door plane above the sill.
    EntranceParams barrow;
    barrow.rock = false;
    barrow.mound = 7.5f;
    barrow.moundLayers = { 23.0f, 6.0f };
    for (const render::MeshVertex& v : entranceMesh(barrow, 3).vertices) {
        if (v.uv.x == 23.0f && v.position.y > 0.3f) {
            CHECK(v.position.z < 0.6f);
        }
    }
    // No mound at all: the doorway and its passage alone.
    EntranceParams bare;
    bare.mound = 0.0f;
    CHECK(extentOf(entranceMesh(bare, 3)).lo.z > -3.0f);
}

TEST_CASE("dungeon kit: a door leaf closes its doorway and no more") {
    for (const DoorStyle style :
         { DoorStyle::Planks, DoorStyle::Grille, DoorStyle::Slab }) {
        for (const bool arch : { false, true }) {
            DoorParams params;
            params.style = style;
            params.width = 1.7f;
            params.height = 2.4f;
            params.arch = arch && style != DoorStyle::Slab;
            const render::MeshData leaf = doorMesh(params, 5);
            CAPTURE(static_cast<int>(style));
            CAPTURE(arch);
            CHECK(woundOutward(leaf));
            const Extent e = extentOf(leaf);
            CHECK(e.lo.y < 0.1f);
            if (style == DoorStyle::Slab) {
                CHECK(e.hi.x > 0.85f); // wider than the way it bars
                CHECK(e.hi.y > 2.3f);
                CHECK(e.hi.z - e.lo.z < 1.0f); // with the stones at its foot
                continue;
            }
            CHECK(e.hi.z - e.lo.z < 0.2f); // a leaf, not a block
            // Inside the opening: its width, and its head — the round of
            // the arch where there is one.
            CHECK(e.hi.x <= 0.851f);
            CHECK(e.lo.x >= -0.851f);
            CHECK(e.hi.y <= 2.4f);
            CHECK(e.hi.y > 2.2f);
            if (params.arch) {
                for (const render::MeshVertex& v : leaf.vertices) {
                    if (v.position.y > 1.55f) {
                        CHECK(glm::length(Vec2 { v.position.x,
                                                 v.position.y - 1.55f }) <
                              0.86f);
                    }
                }
            }
        }
    }
    // The same doorway, the same leaf.
    DoorParams params;
    CHECK(doorMesh(params, 9).vertices[20].position ==
          doorMesh(params, 9).vertices[20].position);
}

TEST_CASE("dungeon kit: a theme's rules stand their pieces in the dungeon") {
    DungeonParams p = dungeon_test::bakeParams(4);
    p.kit = {
        { KitPiece::Lintel, KitSite::Mouth, SetpieceSite::Any, 1.0f },
        { KitPiece::Parapet, KitSite::Bridge, SetpieceSite::Any, 1.0f },
        { KitPiece::Pier, KitSite::Ring, SetpieceSite::Heart, 1.0f },
        { KitPiece::Sarcophagus, KitSite::Centre, SetpieceSite::Reward, 1.0f },
        { KitPiece::Boulder, KitSite::Wall, SetpieceSite::Any, 1.0f, 8.0f, 1,
          2, { 14.0f, 0.0f } },
    };
    const DungeonBakeResult r = bakeDungeon(p);
    REQUIRE_FALSE(r.empty());
    u32 counts[5] = {};
    for (const auto& anchor : r.anchorsOf(AnchorKind::Piece)) {
        REQUIRE(anchor.piece >= 0);
        REQUIRE(static_cast<size_t>(anchor.piece) < r.pieces.size());
        const auto& piece = r.pieces[static_cast<size_t>(anchor.piece)];
        CHECK_FALSE(piece.mesh.vertices.empty());
        const char* names[] = { "lintel", "parapet", "pier", "sarcophagus",
                                "boulder" };
        for (u32 n = 0; n < 5; ++n) {
            counts[n] += piece.name.rfind(names[n], 0) == 0 ? 1 : 0;
        }
        // Inside the carved bounds.
        CHECK(anchor.position.x > r.boundsMin.x);
        CHECK(anchor.position.x < r.boundsMax.x);
        CHECK(anchor.position.y > r.boundsMin.y);
        CHECK(anchor.position.y < r.boundsMax.y);
    }
    MESSAGE(counts[0], " lintels, ", counts[1], " parapets, ", counts[2],
            " piers, ", counts[3], " tombs, ", counts[4], " boulders; ",
            r.pieces.size(), " distinct pieces");
    CHECK(counts[0] >= 10); // two mouths per tunnel, most of them level
    CHECK(counts[1] >= 2);
    CHECK(counts[3] >= 1);
    CHECK(counts[4] >= 5);
    // Pieces of one size share one mesh: far fewer meshes than standings.
    CHECK(r.pieces.size() * 3 < r.countOf(AnchorKind::Piece));
    // And the same seed stands the same kit.
    const DungeonBakeResult again = bakeDungeon(p);
    REQUIRE(again.countOf(AnchorKind::Piece) == r.countOf(AnchorKind::Piece));
    CHECK(again.anchorsOf(AnchorKind::Piece)[3].position ==
          r.anchorsOf(AnchorKind::Piece)[3].position);
}

TEST_SUITE_END();
