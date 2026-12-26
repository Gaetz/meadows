#include <doctest/doctest.h>

#include "data/forms/CoreForms.hpp"
#include "game/WeaponMeshes.hpp"

// The procedural sword: grip at the origin, blade along
// +Y up to bladeLength. Headless geometry sanity (the visual look is the
// dev's pass).

TEST_CASE("the procedural sword spans grip to bladeLength along +Y") {
    const render::MeshData sword = game::makeSwordMesh(0.9f);
    REQUIRE(!sword.vertices.empty());
    REQUIRE(!sword.indices.empty());
    CHECK(sword.indices.size() % 3 == 0);

    Vec3 lo { 1e9f };
    Vec3 hi { -1e9f };
    for (const render::MeshVertex& v : sword.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    // The tip reaches bladeLength; the pommel hangs below the grip.
    CHECK(hi.y == doctest::Approx(0.9f));
    CHECK(lo.y < -0.1f);
    // Slim profile: the guard is the widest part.
    CHECK(hi.z == doctest::Approx(0.135f));
    CHECK(lo.z == doctest::Approx(-0.135f));
    CHECK(hi.x < 0.03f);

    // The blade is steel, thinner than wide, its edges sharp: the vertices
    // farthest out along z stand in the blade's own plane.
    f32 wide = 0.0f;
    f32 thick = 0.0f;
    f32 edgeX = 1.0f;
    for (const render::MeshVertex& v : sword.vertices) {
        if (v.position.y < 0.2f) {
            continue;
        }
        CHECK(v.uv.x == doctest::Approx(1.0f)); // metalness
        CHECK(v.uv.y < 0.5f);                   // polished
        thick = std::max(thick, std::abs(v.position.x));
        if (std::abs(v.position.z) > wide) {
            wide = std::abs(v.position.z);
            edgeX = std::abs(v.position.x);
        }
    }
    CHECK(wide > thick * 4.0f);
    CHECK(edgeX == doctest::Approx(0.0f));

    // Every face looks the way its normals do (culling keeps it), and the
    // normals are whole, the point included.
    for (size_t i = 0; i + 2 < sword.indices.size(); i += 3) {
        const auto& a = sword.vertices[sword.indices[i]];
        const auto& b = sword.vertices[sword.indices[i + 1]];
        const auto& c = sword.vertices[sword.indices[i + 2]];
        CHECK(glm::length(a.normal) == doctest::Approx(1.0f));
        const Vec3 face =
            glm::cross(b.position - a.position, c.position - a.position);
        if (glm::length(face) > 1.0e-7f) {
            CHECK(glm::dot(face, a.normal + b.normal + c.normal) > 0.0f);
        }
    }

    // Every index points at a vertex.
    for (const u32 index : sword.indices) {
        CHECK(index < sword.vertices.size());
    }

    // Longer blade -> taller mesh; degenerate lengths clamp sanely.
    Vec3 hi2 { -1e9f };
    for (const render::MeshVertex& v :
         game::makeSwordMesh(1.4f).vertices) {
        hi2 = glm::max(hi2, v.position);
    }
    CHECK(hi2.y == doctest::Approx(1.4f));
    CHECK(!game::makeSwordMesh(0.0f).vertices.empty());

    CHECK(game::swordMeshGuid().isValid());
}

TEST_CASE("a weapon that names no model shows the sword it hits with") {
    const data::WeaponForm plain;
    CHECK(plain.bladeLength == doctest::Approx(game::kSwordBladeLength));
    const game::WeaponVisual sword = game::weaponVisual(plain);
    CHECK(sword.model == game::swordMeshGuid());
    CHECK(sword.material == game::weaponSteelGuid());

    data::WeaponForm club;
    club.model = game::clubMeshGuid();
    CHECK(game::weaponVisual(club).model == game::clubMeshGuid());
    CHECK(!game::weaponVisual(club).material.isValid());
}

TEST_CASE("the procedural club is a shaft with a fatter metal head") {
    const render::MeshData club = game::makeClubMesh(0.8f);
    REQUIRE(!club.vertices.empty());
    CHECK(club.indices.size() % 3 == 0);

    Vec3 lo { 1e9f };
    Vec3 hi { -1e9f };
    for (const render::MeshVertex& v : club.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    // Grip at the origin, head at the tip; the head is the widest part
    // and sits in the top third.
    CHECK(hi.y == doctest::Approx(0.8f));
    CHECK(lo.y < -0.1f);
    CHECK(hi.x == doctest::Approx(0.062f));
    f32 widestY = 0.0f;
    f32 widest = 0.0f;
    for (const render::MeshVertex& v : club.vertices) {
        if (std::abs(v.position.x) > widest) {
            widest = std::abs(v.position.x);
            widestY = v.position.y;
        }
    }
    CHECK(widestY > 0.8f * 0.6f);
    for (const u32 index : club.indices) {
        CHECK(index < club.vertices.size());
    }
    CHECK(game::clubMeshGuid().isValid());
    CHECK(game::clubMeshGuid() != game::swordMeshGuid());
}

TEST_CASE("the bow and arrow meshes follow the +Y weapon convention") {
    const render::MeshData bow = game::makeBowMesh(1.3f);
    REQUIRE(!bow.vertices.empty());
    Vec3 lo { 1e9f };
    Vec3 hi { -1e9f };
    for (const render::MeshVertex& v : bow.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    // Limbs sweep BOTH ways from the grip; the target is ahead (+Z), the
    // string a hand and more behind.
    CHECK(hi.y > 0.5f);
    CHECK(lo.y < -0.5f);
    CHECK(lo.z == doctest::Approx(-game::kBowBrace).epsilon(0.05));
    for (const u32 index : bow.indices) {
        CHECK(index < bow.vertices.size());
    }

    const render::MeshData arrow = game::makeArrowMesh(0.6f);
    REQUIRE(!arrow.vertices.empty());
    Vec3 ahi { -1e9f };
    for (const render::MeshVertex& v : arrow.vertices) {
        ahi = glm::max(ahi, v.position);
    }
    CHECK(ahi.y == doctest::Approx(0.6f)); // tip at +Y length
    CHECK(game::bowMeshGuid() != game::arrowMeshGuid());
}

TEST_CASE("a drawn bow bends to a string that does not stretch") {
    const f32 rest = game::bowStringLength(game::kBowLength, 0.0f);
    f32 lastTip = 1.0e9f;
    for (u32 step = 0; step <= game::kBowSteps; ++step) {
        const f32 pull =
            static_cast<f32>(step) / static_cast<f32>(game::kBowSteps);
        CHECK(game::bowStep(pull) == step);
        CHECK(game::bowStringLength(game::kBowLength, pull) ==
              doctest::Approx(rest).epsilon(0.004));
        const render::MeshData bow = game::makeBowMesh(game::kBowLength, pull);
        f32 tip = -1.0e9f;
        f32 string = 1.0e9f;
        for (const render::MeshVertex& v : bow.vertices) {
            CHECK(std::isfinite(v.normal.x));
            tip = glm::max(tip, v.position.y);
            string = glm::min(string, v.position.z);
        }
        // The tips come down and in as the hand goes back.
        CHECK(tip < lastTip + 1.0e-4f);
        lastTip = tip;
        CHECK(string == doctest::Approx(-glm::mix(game::kBowBrace,
                                                  game::kBowDraw, pull))
                            .epsilon(0.05));
    }
    CHECK(game::bowMeshGuid(1) != game::bowMeshGuid(2));
    CHECK(game::bowMeshGuid(0) == game::bowMeshGuid());
}
