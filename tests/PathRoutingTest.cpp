#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "engine/core/DetMath.hpp"
#include "engine/terrain/generation/PathRouting.hpp"
#include "game/MapBaker.hpp"

// The paths' routing and profile, piece by piece: the long profile's
// bounds and fixed points, the price of a move, how a route's wet runs
// cross, the route itself on a slope too steep to climb straight, the
// settlements sidecar (docs/PAYSAGE.md §7.10).

namespace {

namespace tg = render::terraingen;
namespace pathing = render::terraingen::pathing;
using pathing::Hold;
using pathing::WaterClass;

// A straight line along x, a point every 8 m.
vector<Vec2> straightLine(size_t count) {
    vector<Vec2> line;
    for (size_t i = 0; i < count; ++i) {
        line.push_back({ static_cast<f32>(i) * 8.0f, 0.0f });
    }
    return line;
}

// A dry, level field of n x n route cells, 8 m apart.
pathing::RouteField flatField(u32 n) {
    pathing::RouteField f;
    f.n = n;
    f.texelSize = 8.0f;
    const size_t cells = static_cast<size_t>(n) * n;
    f.h.assign(cells, 0.0f);
    f.smooth = f.h;
    f.cliff.assign(cells, 0);
    f.water.assign(cells, WaterClass::Dry);
    f.ford.assign(cells, 0);
    f.fleuveFord.assign(cells, 0);
    f.surface.assign(cells, pathing::kUnset);
    f.brook.assign(cells, 0);
    return f;
}

} // namespace

TEST_SUITE_BEGIN("paths");

// ---- The long profile (gradeProfile) ---------------------------------

TEST_CASE("path profile: a ground under the grade is a fixed point") {
    const vector<Vec2> line = straightLine(30);
    vector<f32> level(line.size());
    for (size_t i = 0; i < level.size(); ++i) {
        level[i] = 100.0f + 0.05f * line[i].x; // 5 %, under the grade
    }
    const vector<f32> ground = level;
    pathing::gradeProfile(line, vector<Hold>(line.size(), Hold::Free),
                          { .gradeMax = 0.1f, .cutMax = 3.0f }, level);
    for (size_t i = 0; i < level.size(); ++i) {
        CHECK(level[i] == doctest::Approx(ground[i]).epsilon(1.0e-5));
    }
}

TEST_CASE("path profile: the cut and fill stay within their bound, held points "
          "do not move") {
    const vector<Vec2> line = straightLine(41);
    vector<f32> level(line.size());
    vector<Hold> holds(line.size(), Hold::Free);
    for (size_t i = 0; i < level.size(); ++i) {
        level[i] = i < 20 ? 0.0f : 40.0f; // a 40 m step half-way
    }
    holds[5] = Hold::Water;
    holds[30] = Hold::Terrace;
    const vector<f32> ground = level;
    constexpr f32 kCut = 3.0f;
    pathing::gradeProfile(line, holds,
                          { .gradeMax = 0.1f, .cutMax = kCut, .pinFront = true,
                            .pinBack = true },
                          level);
    for (size_t i = 0; i < level.size(); ++i) {
        CHECK(std::abs(level[i] - ground[i]) <= kCut + 1.0e-4f);
    }
    CHECK(level[5] == ground[5]);
    CHECK(level[30] == ground[30]);
    CHECK(level.front() == ground.front());
    CHECK(level.back() == ground.back());
    // The step is eased: the bench cuts into its top and fills its foot.
    CHECK(level[19] > ground[19]);
    CHECK(level[20] < ground[20]);
}

TEST_CASE("path profile: past the cut bound no step climbs faster than the "
          "steep grade, and the profile is only ever lowered") {
    const vector<Vec2> line = straightLine(41);
    vector<f32> level(line.size());
    for (size_t i = 0; i < level.size(); ++i) {
        level[i] = i < 20 ? 0.0f : 30.0f; // a 30 m ledge
    }
    const vector<f32> ground = level;
    vector<f32> bounded = level;
    const pathing::ProfileSpec spec { .gradeMax = 0.1f, .cutMax = 2.0f };
    pathing::gradeProfile(line, vector<Hold>(line.size(), Hold::Free), spec, bounded);
    constexpr f32 kSteep = 0.5f, kDeepest = 100.0f;
    pathing::ProfileSpec steep = spec;
    steep.steepMax = kSteep;
    steep.steepCutMax = kDeepest;
    pathing::gradeProfile(line, vector<Hold>(line.size(), Hold::Free), steep, level);
    for (size_t i = 1; i < level.size(); ++i) {
        CHECK(std::abs(level[i] - level[i - 1]) <= kSteep * 8.0f + 1.0e-3f);
    }
    for (size_t i = 0; i < level.size(); ++i) {
        CHECK(level[i] <= bounded[i] + 1.0e-4f);
        CHECK(level[i] >= ground[i] - kDeepest - 1.0e-4f);
    }
}

TEST_CASE("path profile: a brook's ford holds the water's level and ramps the "
          "bench down to it") {
    const vector<Vec2> line = straightLine(41);
    vector<f32> level(line.size(), 10.0f);
    vector<Hold> holds(line.size(), Hold::Free);
    level[20] = 4.0f; // the brook's water, 6 m under the banks
    holds[20] = Hold::BrookFord;
    constexpr f32 kSteep = 0.4f;
    pathing::gradeProfile(line, holds,
                          { .gradeMax = 0.1f, .cutMax = 1.0f, .steepMax = kSteep,
                            .steepCutMax = 20.0f },
                          level);
    CHECK(level[20] == 4.0f);
    // Either side, the ramp climbs from the water no faster than the
    // steep grade, and only ever away from it.
    for (size_t i = 21; i < level.size(); ++i) {
        CHECK(level[i] >= level[i - 1] - 1.0e-4f);
        CHECK(level[i] - level[i - 1] <= kSteep * 8.0f + 1.0e-3f);
    }
    for (size_t i = 20; i-- > 0;) {
        CHECK(level[i] >= level[i + 1] - 1.0e-4f);
        CHECK(level[i] - level[i + 1] <= kSteep * 8.0f + 1.0e-3f);
    }
}

// ---- The price of a move (movePrice) ---------------------------------

TEST_CASE("path move price: the grade, the cliffs, the water by its class") {
    pathing::RouteField f = flatField(4);
    const tg::FinalizeParams params;
    const pathing::Walker walker = pathing::walkerOf(tg::PathTier::Chemin, params);
    constexpr u32 kFrom = 0, kTo = 1;
    constexpr f32 kRun = 8.0f;
    const auto price = [&](f32 grade) {
        return pathing::movePrice(f, walker, kFrom, kTo, kRun, grade);
    };
    // A level meter costs a meter; a meter at the grade, two.
    const f32 dry = price(0.0f);
    CHECK(dry == kRun);
    CHECK(price(walker.gradeMax) == doctest::Approx(2.0f * kRun));
    // Dearer with every bit of grade, and steeply so past the grade.
    f32 before = dry;
    for (f32 grade = 0.01f; grade < 3.0f * walker.gradeMax; grade += 0.01f) {
        CHECK(price(grade) > before);
        before = price(grade);
    }
    const f32 g = walker.gradeMax;
    CHECK(price(1.5f * g) - price(g) > 2.0f * (price(g) - price(0.5f * g)));

    // A cliff is dearer than the same move on gentle ground.
    f.cliff[kTo] = 1;
    CHECK(price(0.0f) > dry);
    f.cliff[kTo] = 0;

    // The water, entered from the dry.
    const auto entering = [&](WaterClass w, bool ford, bool fleuveFord) {
        f.water[kTo] = w;
        f.ford[kTo] = ford ? 1 : 0;
        f.fleuveFord[kTo] = fleuveFord ? 1 : 0;
        const f32 out = price(0.0f);
        f.water[kTo] = WaterClass::Dry;
        f.ford[kTo] = 0;
        f.fleuveFord[kTo] = 0;
        return out;
    };
    const f32 brook = entering(WaterClass::Brook, false, false);
    const f32 riviere = entering(WaterClass::Riviere, false, false);
    const f32 riviereFord = entering(WaterClass::Riviere, true, false);
    const f32 fleuve = entering(WaterClass::Fleuve, false, false);
    const f32 fleuveFord = entering(WaterClass::Fleuve, false, true);
    const f32 still = entering(WaterClass::Still, false, false);
    CHECK(dry < brook);
    CHECK(brook < riviere);
    CHECK(riviere < fleuve);
    CHECK(riviereFord < riviere);
    CHECK(fleuveFord < fleuve);
    CHECK(fleuveFord < riviere); // a path walks to a fleuve's ford
    CHECK(still > riviere);      // a lake is bridged, never swum across

    // Walked in, a water costs its drag alone: less than entering it,
    // more than the dry.
    f.water[kFrom] = WaterClass::Riviere;
    f.water[kTo] = WaterClass::Riviere;
    const f32 inRiviere = price(0.0f);
    CHECK(inRiviere > dry);
    CHECK(inRiviere < riviere);
    // A fleuve is entered at its price from a brook's band too.
    f.water[kFrom] = WaterClass::Brook;
    f.water[kTo] = WaterClass::Fleuve;
    CHECK(price(0.0f) == fleuve);
    f.water[kFrom] = WaterClass::Dry;
    f.water[kTo] = WaterClass::Dry;
}

TEST_CASE("path move price: a wall the bench cannot hold is a bridge to build") {
    pathing::RouteField f = flatField(4);
    const tg::FinalizeParams params;
    const pathing::Walker walker = pathing::walkerOf(tg::PathTier::Chemin, params);
    REQUIRE(walker.steepMax > 0.0f);
    f.steepCutMax = params.steepCutMax;
    f.low = f.h;
    f.high = f.h;
    const f32 even = pathing::movePrice(f, walker, 0, 1, 8.0f, 0.0f);
    f.high[1] = 200.0f; // a ledge between the two cells
    const f32 wall = pathing::movePrice(f, walker, 0, 1, 8.0f, 0.0f);
    f.water[1] = WaterClass::Riviere;
    f.high[1] = 0.0f;
    const f32 riviere = pathing::movePrice(f, walker, 0, 1, 8.0f, 0.0f);
    CHECK(wall > even);
    CHECK(wall > riviere);
}

// ---- The crossings of a route (crossingsOf) --------------------------

TEST_CASE("path crossings: one per wet run, by the water it meets") {
    pathing::RouteField f = flatField(24);
    f.fleuveFords.push_back({ 150.0f, 3.0f, 0.0f });
    using enum WaterClass;
    // Along row 0: a brook, a rivière, a lake, a fleuve on its ford, a
    // fleuve off it, a rivière flowing into a brook's band.
    const WaterClass along[] = { Dry,    Brook,  Dry,     Riviere, Riviere, Dry,
                                 Still,  Dry,    Fleuve,  Fleuve,  Fleuve,  Fleuve,
                                 Fleuve, Dry,    Fleuve,  Fleuve,  Dry,     Brook,
                                 Riviere, Brook, Dry };
    vector<u32> cells;
    for (u32 c = 0; c < std::size(along); ++c) {
        f.water[c] = along[c];
        cells.push_back(c);
    }
    for (u32 c = 8; c <= 12; ++c) {
        f.fleuveFord[c] = 1;
    }
    const vector<tg::MapPath::Crossing> crossed = pathing::crossingsOf(f, cells);
    using enum tg::CrossingKind;
    REQUIRE(crossed.size() == 6);
    CHECK(crossed[0].kind == Step);
    CHECK(crossed[0].at.x == f.x(1));
    CHECK(crossed[1].kind == RiviereFord);
    CHECK(crossed[1].at.x == f.x(3));
    CHECK(crossed[2].kind == Bridge);
    CHECK(crossed[3].kind == FleuveFord);
    CHECK(crossed[3].at == f.fleuveFords[0]); // the ford's site, not the entry
    CHECK(crossed[4].kind == Bridge);
    CHECK(crossed[5].kind == RiviereFord);
    CHECK(crossed[5].at.x == f.x(17)); // the run's entry, on the brook
}

TEST_CASE("path crossings: a fleuve is forded when its ford holds four fifths "
          "of the run, a run left in the water still crosses") {
    pathing::RouteField f = flatField(8);
    f.fleuveFords.push_back({ 0.0f, 0.0f, 0.0f });
    vector<u32> cells;
    for (u32 c = 0; c < 5; ++c) {
        f.water[c] = WaterClass::Fleuve;
        cells.push_back(c);
    }
    for (u32 c = 0; c < 3; ++c) {
        f.fleuveFord[c] = 1;
    }
    vector<tg::MapPath::Crossing> crossed = pathing::crossingsOf(f, cells);
    REQUIRE(crossed.size() == 1);
    CHECK(crossed[0].kind == tg::CrossingKind::Bridge); // 3 of 5
    f.fleuveFord[3] = 1;
    crossed = pathing::crossingsOf(f, cells);
    REQUIRE(crossed.size() == 1);
    CHECK(crossed[0].kind == tg::CrossingKind::FleuveFord); // 4 of 5
}

// ---- A route up a cone (routeCells) ----------------------------------

TEST_CASE("path route: up a cone too steep to climb straight, the route holds "
          "a gentle grade in a long way round") {
    tg::GridSpec window;
    window.n = 161; // 1280 m at the route texel
    window.texelSize = pathing::kRouteTexel;
    constexpr f32 kCenter = 640.0f, kSlope = 0.4f, kPeak = 200.0f;
    vector<f32> ground(window.cells());
    for (u32 r = 0; r < window.n; ++r) {
        for (u32 c = 0; c < window.n; ++c) {
            const f32 d = dmath::hypot(window.x(c) - kCenter, window.z(r) - kCenter);
            ground[static_cast<size_t>(r) * window.n + c] =
                glm::max(kPeak - kSlope * d, 0.0f);
        }
    }
    const tg::FinalizeParams params;
    const tg::HydrologyResult dry;
    const pathing::RouteField field = pathing::routeField(
        window, ground, dry, -1000.0f, 0.0f, 0.0f, 1280.0f, params);
    const pathing::Walker walker = pathing::walkerOf(tg::PathTier::Chemin, params);
    REQUIRE(walker.gradeMax < 0.5f * kSlope);
    constexpr f32 kStartZ = 80.0f, kGoalRadius = 24.0f;
    const auto route = [&] {
        return pathing::routeCells(field, walker, kCenter, kStartZ, 16.0f, 16.0f,
                                   1264.0f, 1264.0f,
                                   pathing::RouteGoal::disk({ kCenter, kCenter },
                                                            kGoalRadius));
    };
    const vector<u32> cells = route();
    REQUIRE(cells.size() > 2);
    const u32 last = cells.back();
    CHECK(dmath::hypot(field.x(last % field.n) - kCenter,
                       field.z(last / field.n) - kCenter) <= kGoalRadius + 1.0f);
    f32 length = 0.0f;
    for (size_t k = 1; k < cells.size(); ++k) {
        length += dmath::hypot(field.x(cells[k] % field.n) - field.x(cells[k - 1] % field.n),
                               field.z(cells[k] / field.n) - field.z(cells[k - 1] / field.n));
    }
    const f32 rise = field.h[last] - field.h[cells.front()];
    const f32 straight = kCenter - kStartZ;
    CHECK(rise > 0.75f * kPeak);
    CHECK(length > 2.0f * straight);
    // The grade held overall: well under the cone's, near the walker's.
    CHECK(rise / length < 0.5f * kSlope);
    // The same route again: a search with a total order.
    CHECK(route() == cells);
}

// ---- The settlements sidecar ------------------------------------------

TEST_CASE("map settlements: the sidecar round-trips every field of the "
          "villages, the hamlets and each kind of path") {
    const auto dir = std::filesystem::temp_directory_path() /
                     "meadows-settlements-roundtrip-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    tg::Village village;
    village.x = 1234.567f;
    village.z = -89.0123f;
    village.theta = 1.2345678f;
    village.radius = 61.25f;
    village.levels = 3;
    village.level[0] = 50.125f;
    village.level[1] = 53.3333f;
    village.level[2] = 56.7f;
    village.hash = 0xdeadbeefu;
    tg::Village mound = village;
    mound.x = -300.5f;
    mound.mound = true;
    mound.levels = 1;
    mound.hash = 12;
    tg::Village hamlet = village;
    hamlet.hamlet = true;
    hamlet.levels = 2;
    hamlet.radius = 22.0f;
    hamlet.hash = 7;

    using enum tg::PathFooting;
    using enum tg::CrossingKind;
    const auto pathOf = [](u32 from, u32 to, tg::PathTier tier, u32 salt) {
        tg::MapPath path;
        path.from = from;
        path.to = to;
        path.tier = tier;
        path.length = 123.456f + static_cast<f32>(salt);
        const tg::PathFooting footings[] = { Terrace, Bench, Water, Bench, Terrace };
        for (u32 i = 0; i < 5; ++i) {
            path.points.push_back({ 0.1f * static_cast<f32>(i + salt) + 1000.0f,
                                    40.0f + 0.37f * static_cast<f32>(i),
                                    -7.77f * static_cast<f32>(i) });
            path.footing.push_back(footings[i]);
            path.country.push_back(0.001f * static_cast<f32>(125 * i + salt));
        }
        return path;
    };
    tg::MapPath link = pathOf(0, 1, tg::PathTier::Chemin, 1);
    link.crossings = { { { 1.5f, 2.25f, -3.125f }, Step },
                       { { 4.0f, 5.0f, 6.0f }, RiviereFord },
                       { { 7.0f, 8.0f, 9.0f }, Bridge },
                       { { 10.0f, 11.0f, 12.0f }, FleuveFord } };
    link.end = tg::PathEnd::Settlement;
    tg::MapPath out = pathOf(1, 1, tg::PathTier::Chemin, 2);
    out.end = tg::PathEnd::MapLine;
    tg::MapPath sentier = pathOf(2, 2, tg::PathTier::Sentier, 3);
    sentier.end = tg::PathEnd::Path;
    const vector<tg::Village> villagesIn { village, mound, hamlet };
    const vector<tg::MapPath> pathsIn { link, out, sentier };
    REQUIRE(game::writeMapSettlements(dir, villagesIn, pathsIn));

    vector<tg::Village> villages;
    vector<tg::MapPath> paths;
    REQUIRE(game::readMapSettlements(dir, villages, paths));
    REQUIRE(villages.size() == villagesIn.size());
    for (size_t k = 0; k < villages.size(); ++k) {
        const tg::Village& a = villagesIn[k];
        const tg::Village& b = villages[k];
        CHECK(b.x == a.x);
        CHECK(b.z == a.z);
        CHECK(b.theta == a.theta);
        CHECK(b.radius == a.radius);
        CHECK(b.mound == a.mound);
        CHECK(b.hamlet == a.hamlet);
        CHECK(b.hash == a.hash);
        REQUIRE(b.levels == a.levels);
        for (u32 l = 0; l < a.levels; ++l) {
            CHECK(b.level[l] == a.level[l]);
        }
    }
    REQUIRE(paths.size() == pathsIn.size());
    for (size_t k = 0; k < paths.size(); ++k) {
        const tg::MapPath& a = pathsIn[k];
        const tg::MapPath& b = paths[k];
        CHECK(b.from == a.from);
        CHECK(b.to == a.to);
        CHECK(b.tier == a.tier);
        CHECK(b.end == a.end);
        CHECK(b.length == a.length);
        CHECK(b.points == a.points);
        CHECK(b.footing == a.footing);
        REQUIRE(b.crossings.size() == a.crossings.size());
        for (size_t c = 0; c < a.crossings.size(); ++c) {
            CHECK(b.crossings[c].at == a.crossings[c].at);
            CHECK(b.crossings[c].kind == a.crossings[c].kind);
        }
        // The slope is kept in thousandths.
        REQUIRE(b.country.size() == a.country.size());
        for (size_t i = 0; i < a.country.size(); ++i) {
            CHECK(b.country[i] == doctest::Approx(a.country[i]).epsilon(1.0e-3));
        }
    }
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("map settlements: a damaged sidecar reads as malformed, not as a map") {
    const auto dir = std::filesystem::temp_directory_path() /
                     "meadows-settlements-damaged-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    const auto readBack = [&](const char* text) {
        std::ofstream { dir / game::kMapSettlementsFile, std::ios::trunc } << text;
        vector<tg::Village> villages;
        vector<tg::MapPath> paths;
        return game::readMapSettlements(dir, villages, paths);
    };
    // A point count no map holds.
    CHECK_FALSE(readBack("path 0 1 1 10 99999999999 0\n"));
    // A slope line that does not match its path's points.
    CHECK_FALSE(readBack("path 0 1 1 10 1 0\n0 0 0 0\ncountry 3 1 2 3\n"));
    // No file at all.
    std::filesystem::remove_all(dir, ec);
    vector<tg::Village> villages;
    vector<tg::MapPath> paths;
    CHECK_FALSE(game::readMapSettlements(dir, villages, paths));
}

TEST_SUITE_END();
