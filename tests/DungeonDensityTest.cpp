#include <doctest/doctest.h>

#include "DungeonFixtures.hpp"
#include "engine/dungeon/DensityField.hpp"
#include "engine/dungeon/SpaceCarve.hpp"

using namespace dungeon;

namespace {

SpaceGraph makeSpace(u32 seed) {
    const MissionGraph mission =
        buildMissionGraph(dungeon_test::missionParams(seed));
    return buildSpaceGraph(mission, dungeon_test::spaceParams(seed));
}

DensityField makeField(const SpaceGraph& space, u32 seed) {
    CarveParams params;
    params.seed = seed;
    return DensityField(buildCarvePlan(space, params));
}

// A 30 x 12 x 12 m hall with a beam across it, deck at y = 6.
CarvePlan hallWithBeam() {
    CarvePlan plan;
    plan.shapes.push_back(
        carveBox({ 0.0f, 6.0f, 0.0f }, { 15.0f, 6.0f, 6.0f }, 1.0f, 0.5f,
                 0.0f));
    plan.shapes.push_back(solidBeam({ -16.0f, 5.5f, 0.0f },
                                    { 16.0f, 5.5f, 0.0f }, 2.0f, 6.0f, 6.0f,
                                    0.0f));
    return plan;
}

} // namespace

TEST_CASE("dungeon density: station floors are air, deep rock stays solid") {
    const SpaceGraph space = makeSpace(4);
    REQUIRE_FALSE(space.empty());
    const DensityField field = makeField(space, 4);

    for (u32 s = 0; s < space.stations.size(); ++s) {
        CAPTURE(s);
        // Inside the belly of the station's pocket.
        CHECK(field.sample(space.stations[s].floor +
                           Vec3 { 0.0f, 2.0f, 0.0f }) < 0.0f);
        // And rock right under its floor.
        CHECK(field.sample(space.stations[s].floor -
                           Vec3 { 0.0f, 0.3f, 0.0f }) >= 0.0f);
    }
    // Far outside the carved bounds: solid rock, at the field's reach.
    CHECK(field.sample(field.boundsMax() + Vec3 { 20.0f }) ==
          DensityField::kReach);
    CHECK(field.sample(field.boundsMin() - Vec3 { 20.0f }) ==
          DensityField::kReach);
}

TEST_CASE("dungeon density: tunnel waypoints are carved through") {
    const SpaceGraph space = makeSpace(12);
    REQUIRE_FALSE(space.empty());
    const DensityField field = makeField(space, 12);
    const CarveParams defaults;
    for (const Link& link : space.links) {
        if (link.via != LinkKind::Tunnel) {
            continue;
        }
        for (const Vec3& point : link.points) {
            const Vec3 p =
                point + Vec3 { 0.0f, defaults.tunnelRadius * 0.45f, 0.0f };
            CAPTURE(p.x);
            CAPTURE(p.y);
            CAPTURE(p.z);
            CHECK(field.sample(p) < 0.0f);
        }
    }
}

TEST_CASE("dungeon density: sampling is pure and deterministic") {
    const SpaceGraph space = makeSpace(7);
    const DensityField a = makeField(space, 7);
    const DensityField b = makeField(space, 7);
    const Vec3 probe =
        space.stations[space.goal].floor + Vec3 { 1.3f, 0.7f, -2.1f };
    CHECK(a.sample(probe) == b.sample(probe));
    CHECK(a.sample(probe) == a.sample(probe));

    const DensityField c = makeField(space, 8);
    // Same geometry, different seed: the noise (thus the surface) moves.
    // Probe at mid-height across the station: floor planes are seedless by
    // design, walls and ceilings carry the noise.
    bool differs = false;
    for (i32 i = 0; i < 20 && !differs; ++i) {
        const Vec3 p = space.stations[space.entrance].floor +
                       Vec3 { static_cast<f32>(i) * 0.9f, 2.5f, 0.53f };
        differs = a.sample(p) != c.sample(p);
    }
    CHECK(differs);
}

TEST_CASE("dungeon density: density rises from air into rock") {
    const SpaceGraph space = makeSpace(4);
    const DensityField field = makeField(space, 4);
    // March upward from just above a station floor (the floor plane itself
    // is the d = 0 isosurface): past the ceiling the density keeps rising.
    const Vec3 c = space.stations[space.entrance].floor + Vec3 { 0, 1, 0 };
    Vec3 p = c;
    while (field.sample(p) < 0.0f && p.y < c.y + 30.0f) {
        p.y += 0.5f;
    }
    CHECK(field.sample({ p.x, p.y + 0.25f, p.z }) >
          field.sample({ p.x, p.y - 0.25f, p.z }));
}

TEST_CASE("dungeon density: a solid beam spans its void with an exact deck") {
    const DensityField field(hallWithBeam());
    // On the deck: air right above the top plane, rock right below.
    for (f32 x = -12.0f; x <= 12.0f; x += 3.0f) {
        CAPTURE(x);
        CHECK(field.sample({ x, 6.05f, 0.0f }) < 0.0f);
        CHECK(field.sample({ x, 5.95f, 0.0f }) >= 0.0f);
        // Open air under the beam and beside it: the hall is one void.
        CHECK(field.sample({ x, 2.0f, 0.0f }) < 0.0f);
        CHECK(field.sample({ x, 6.05f, 4.0f }) < 0.0f);
    }
    // The hall's own floor stays where its plane put it.
    CHECK(field.sample({ 0.0f, 0.55f, 3.0f }) < 0.0f);
    CHECK(field.sample({ 0.0f, 0.45f, 3.0f }) >= 0.0f);
}

TEST_CASE("dungeon density: the value bounds the distance to the surface") {
    // What the sphere tracers rely on: from a point in air, a leap of
    // |value| - margin in any direction stays in air; same in rock.
    const SpaceGraph space = makeSpace(9);
    REQUIRE_FALSE(space.empty());
    const DensityField field = makeField(space, 9);
    const Vec3 axes[] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 },
                          { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    u32 leaps = 0;
    for (const Station& station : space.stations) {
        for (i32 i = -6; i <= 6; ++i) {
            for (i32 j = 0; j <= 8; ++j) {
                const Vec3 p = station.floor +
                               Vec3 { static_cast<f32>(i) * 1.7f,
                                      static_cast<f32>(j) * 1.3f - 2.0f,
                                      static_cast<f32>(i) * 0.9f };
                const f32 d = field.sample(p);
                const f32 leap = std::abs(d) - field.margin();
                if (leap <= 0.0f) {
                    continue;
                }
                for (const Vec3& axis : axes) {
                    const f32 there = field.sample(p + axis * leap);
                    CHECK((there < 0.0f) == (d < 0.0f));
                    ++leaps;
                }
            }
        }
    }
    CHECK(leaps > 100);
}
