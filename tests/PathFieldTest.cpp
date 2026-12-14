#include <doctest/doctest.h>

#include "engine/terrain/PathField.hpp"
#include "engine/terrain/TerrainNoise.hpp"
#include "engine/terrain/generation/Settlements.hpp"

// The trodden paths' distance field: what the ground paints and the
// scatter keeps clear (docs/PAYSAGE.md §7.10).

namespace {

// A straight west-east run along z = 0, a point every 8 m.
render::PathRun straightRun(f32 fromX, f32 toX) {
    render::PathRun run;
    for (f32 x = fromX; x <= toX; x += 8.0f) {
        run.points.push_back({ x, 0.0f });
    }
    return run;
}

} // namespace

TEST_CASE("path field: distance and presence along a run") {
    const auto field = render::PathField::build({ straightRun(0.0f, 400.0f) });
    REQUIRE(field);

    // Mid-run: the distance is the offset from the line, full presence.
    const render::PathField::Sample mid = field->sample(200.0f, 3.0f);
    CHECK(mid.distance == doctest::Approx(3.0f));
    CHECK(mid.strength == doctest::Approx(1.0f));
    CHECK(field->sample(203.0f, -7.5f).distance == doctest::Approx(7.5f));

    // An end fades in over kEndLength; beyond the reach, nothing.
    CHECK(field->sample(0.0f, 0.0f).strength == doctest::Approx(0.0f));
    const f32 half = field->sample(render::PathField::kEndLength * 0.5f, 0.0f)
                         .strength;
    CHECK(half > 0.3f);
    CHECK(half < 0.7f);
    const render::PathField::Sample off = field->sample(200.0f, 40.0f);
    CHECK(off.distance == doctest::Approx(render::PathField::kReach));
    CHECK(off.strength == 0.0f);
    CHECK(field->sample(-5000.0f, 9000.0f).strength == 0.0f);

    CHECK_FALSE(render::PathField::build({}));
}

TEST_CASE("path field: a present path wins over another one's faded end") {
    // The second run ends where the first one is in full swing.
    const auto field = render::PathField::build(
        { straightRun(0.0f, 400.0f), straightRun(200.0f, 600.0f) });
    REQUIRE(field);
    CHECK(field->sample(201.0f, 0.5f).strength == doctest::Approx(1.0f));
}

TEST_CASE("path field: the scatter keeps clear of a path, not of its end") {
    render::TerrainParams params;
    CHECK_FALSE(render::terrain::onPath(params, 200.0f, 1.0f, 3.0f));
    params.paths = render::PathField::build({ straightRun(0.0f, 400.0f) });
    CHECK(render::terrain::onPath(params, 200.0f, 1.0f, 3.0f));
    CHECK_FALSE(render::terrain::onPath(params, 200.0f, 5.0f, 3.0f));
    CHECK_FALSE(render::terrain::onPath(params, 1.0f, 0.0f, 3.0f));
}

TEST_CASE("path field: a map path is cut at villages and bridge sites, "
          "walked through at fords") {
    using render::terraingen::MapPath;
    MapPath path;
    // 0..9 on a village, 10..29 dry, 30..31 a ford, 32..49 dry,
    // 50..54 a fleuve, 55..79 dry.
    for (u32 i = 0; i < 80; ++i) {
        path.points.push_back({ static_cast<f32>(i) * 8.0f, 10.0f, 0.0f });
        using enum render::terraingen::PathFooting;
        render::terraingen::PathFooting footing = Bench;
        if (i < 10) {
            footing = Terrace;
        } else if (i == 30 || i == 31 || (i >= 50 && i <= 54)) {
            footing = Water;
        }
        path.footing.push_back(footing);
    }
    path.crossings.push_back(
        { { 30.0f * 8.0f, 10.0f, 0.0f }, render::terraingen::CrossingKind::RiviereFord });
    path.crossings.push_back(
        { { 52.0f * 8.0f, 10.0f, 0.0f }, render::terraingen::CrossingKind::Bridge });

    const vector<render::PathRun> runs = render::terraingen::pathRunsOf({ path });
    REQUIRE(runs.size() == 2);
    CHECK(runs[0].points.front().x == doctest::Approx(80.0f));
    CHECK(runs[0].points.back().x == doctest::Approx(49.0f * 8.0f));
    CHECK(runs[1].points.front().x == doctest::Approx(55.0f * 8.0f));
    CHECK(runs[1].points.back().x == doctest::Approx(79.0f * 8.0f));
}
