#include <doctest/doctest.h>

#include <chrono>
#include <cmath>

#include "engine/terrain/GroundRelief.hpp"
#include "engine/terrain/WaterSim.hpp"

// Seconds-to-minutes cases (bakes, sims): the "slow" suite, skipped by
// the fast run (-tse=slow), kept by the full one (docs/TESTS.md).
TEST_SUITE_BEGIN("slow");

// The real-time windowed water sim (option C): kernel physics, scroll
// mechanics, determinism, and the perf premise — all headless on
// synthetic HeightFns. The offline solveSteadyWater is the equilibrium
// oracle (the kernel exists twice on purpose; the cross-check below is
// what allows that).

using namespace render::terrain;
using render::terraingen::GridSpec;
using render::terraingen::WaterSource;

namespace {

GridSpec makeSpec(u32 n, f32 texel, f32 originX = 0.0f,
                  f32 originZ = 0.0f) {
    GridSpec spec;
    spec.originX = originX;
    spec.originZ = originZ;
    spec.texelSize = texel;
    spec.n = n;
    return spec;
}

f64 totalVolume(const WaterSimState& state) {
    f64 sum = 0.0;
    for (const f32 d : state.depth) {
        sum += d;
    }
    return sum * state.spec.texelSize * state.spec.texelSize;
}

// A closed bowl well above sea level: nothing drains, nothing pins.
constexpr f32 kBowlFloor = 500.0f;
f32 bowlHeight(f32 x, f32 z) {
    const f32 dx = (x - 64.0f) / 64.0f;
    const f32 dz = (z - 64.0f) / 64.0f;
    return kBowlFloor + 30.0f * (dx * dx + dz * dz);
}

WaterSimParams closedParams() {
    WaterSimParams params;
    params.rainRate = 0.0f;
    params.evaporationRate = 0.0f;
    params.borderDrainPerSecond = 0.0f;
    params.seaLevel = -1000.0f; // no sea anywhere
    return params;
}

} // namespace

TEST_CASE("water sim: closed volume is conserved") {
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    // Drop a column in the bowl (the flood start is dry: bowl drains
    // nowhere but priority-flood epsilon keeps it empty of rain).
    const size_t center = 32u * spec.n + 32u;
    state.depth[center] = 4.0f;
    const WaterSimParams params = closedParams();
    const f64 before = totalVolume(state);
    stepWindow(state, params, {}, 5000);
    const f64 after = totalVolume(state);
    CHECK(std::abs(after - before) / before < 1.0e-4);
    for (const f32 d : state.depth) {
        CHECK(std::isfinite(d));
    }
}

TEST_CASE("water sim: sources add exactly their discharge") {
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    const WaterSimParams params = closedParams();
    const vector<WaterSource> sources { { 64.0f, 64.0f, 0.5f } };
    const f64 before = totalVolume(state);
    const u32 steps = 600;
    stepWindow(state, params, sources, steps);
    const f64 added = totalVolume(state) - before;
    const f64 expected =
        0.5 * static_cast<f64>(params.dt) * static_cast<f64>(steps);
    CHECK(added == doctest::Approx(expected).epsilon(0.001));
}

TEST_CASE("water sim: dam break spreads symmetrically") {
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(
        state, spec, [](f32, f32) { return kBowlFloor; }, -1000.0f);
    const size_t center = 32u * spec.n + 32u;
    state.depth[center] = 6.0f;
    stepWindow(state, closedParams(), {}, 200);
    // Mirror symmetry in x and z (a strong kernel-typo detector), and
    // the column actually spread.
    CHECK(state.depth[center] < 6.0f);
    u32 wet = 0;
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 0; col <= 32; ++col) {
            const size_t i = static_cast<size_t>(row) * spec.n + col;
            const size_t mx =
                static_cast<size_t>(row) * spec.n + (64 - col);
            CHECK(state.depth[i] == state.depth[mx]); // bit-exact
            if (state.depth[i] > 0.001f) {
                ++wet;
            }
        }
    }
    CHECK(wet > 20);
    // Z mirror is NOT bit-exact by construction: the divergence sum
    // (fE + fW + fS + fN) keeps its order under the mirror while fS/fN
    // swap values — float associativity leaves last-ulp residue. The
    // X mirror IS bit-exact (fE/fW swap commutes). Epsilon here.
    for (u32 col = 0; col < spec.n; ++col) {
        for (u32 row = 0; row <= 32; ++row) {
            const size_t i = static_cast<size_t>(row) * spec.n + col;
            const size_t mz =
                static_cast<size_t>(64 - row) * spec.n + col;
            CHECK(std::abs(state.depth[i] - state.depth[mz]) < 1.0e-5f);
        }
    }
}

TEST_CASE("water sim: a tilted channel carries its discharge") {
    // V-channel sloping +x; source upstream; after settling, the
    // eastward through-flux at several cross-sections matches the
    // injected discharge.
    const GridSpec spec = makeSpec(97, 2.0f);
    const auto channel = [](f32 x, f32 z) {
        const f32 lateral = std::abs(z - 96.0f) * 0.5f;
        return 300.0f - x * 0.02f + lateral;
    };
    WaterSimState state;
    initWindow(state, spec, channel, -1000.0f);
    WaterSimParams params = closedParams();
    params.borderDrainPerSecond = 0.9f; // outflow at the downhill edge
    const vector<WaterSource> sources { { 8.0f, 96.0f, 0.8f } };
    stepWindow(state, params, sources, 6000);
    for (const u32 col : { 24u, 48u, 72u }) {
        f64 flux = 0.0;
        for (u32 row = 0; row < spec.n; ++row) {
            const size_t i = static_cast<size_t>(row) * spec.n + col;
            flux += state.fE[i] - state.fW[i + 1];
        }
        CHECK(flux == doctest::Approx(0.8).epsilon(0.05));
    }
}

TEST_CASE("water sim: a waterfall column descends a cliff step") {
    // Upper flat -> 20 m cliff -> lower flat; source on the upper
    // flat. Water must reach the lower flat, stay finite, and respect
    // the velocity cap at extraction.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto cliff = [](f32 x, f32) {
        return x < 64.0f ? 320.0f : 300.0f;
    };
    WaterSimState state;
    initWindow(state, spec, cliff, -1000.0f);
    WaterSimParams params = closedParams();
    params.borderDrainPerSecond = 0.9f;
    const vector<WaterSource> sources { { 16.0f, 64.0f, 0.6f } };
    stepWindow(state, params, sources, 4000);
    f32 lowerWet = 0.0f;
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 40; col < spec.n; ++col) {
            lowerWet += state.depth[static_cast<size_t>(row) * spec.n +
                                    col];
        }
    }
    CHECK(lowerWet > 0.01f);
    WaterSimSnapshot snap;
    extractSnapshot(state, params, snap);
    for (size_t i = 0; i < snap.depth.size(); ++i) {
        CHECK(std::isfinite(snap.depth[i]));
        CHECK(std::hypot(snap.velX[i], snap.velZ[i]) <= 12.01f);
    }
}

TEST_CASE("water sim: scroll shifts the interior bit-exactly") {
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    const size_t center = 32u * spec.n + 32u;
    state.depth[center] = 3.0f;
    stepWindow(state, closedParams(), {}, 50);
    const WaterSimState before = state;
    scrollWindow(state, 5, -3, bowlHeight, -1000.0f);
    CHECK(state.spec.originX ==
          doctest::Approx(before.spec.originX + 10.0f));
    CHECK(state.spec.originZ ==
          doctest::Approx(before.spec.originZ - 6.0f));
    // Overlap: the origin moved +5 cols / -3 rows, so new (col,row)
    // shows old (col+5, row-3). Interior away from the entered strips
    // (high cols, low rows) AND the re-zeroed walls must match.
    for (u32 row = 4; row < 60; ++row) {
        for (u32 col = 1; col < 55; ++col) {
            const size_t i = static_cast<size_t>(row) * spec.n + col;
            const size_t j =
                static_cast<size_t>(row - 3) * spec.n + (col + 5);
            CHECK(state.depth[i] == before.depth[j]);
            CHECK(state.terrain[i] == before.terrain[j]);
            CHECK(state.fE[i] == before.fE[j]);
        }
    }
}

TEST_CASE("water sim: scroll strips enter dry — no invented water") {
    // The old strip init swept the surviving edge's surface across the
    // whole strip: flying past a lake painted its level over entered
    // valleys (replay-measured flood). Strips must enter DRY; lakes
    // re-arrive through pinLakes, rivers through the sources.
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    // Deep water column sitting right at the future survivor edge.
    for (u32 row = 20; row < 45; ++row) {
        state.depth[static_cast<size_t>(row) * spec.n + 58u] = 30.0f;
    }
    scrollWindow(state, 6, 0, bowlHeight, -1000.0f);
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 59; col < spec.n; ++col) {
            CHECK(state.depth[static_cast<size_t>(row) * spec.n + col] ==
                  0.0f);
        }
    }
}

TEST_CASE("water sim: command list is bit-deterministic") {
    const auto run = [] {
        const GridSpec spec = makeSpec(65, 2.0f);
        WaterSimState state;
        initWindow(state, spec, bowlHeight, -1000.0f);
        WaterSimParams params = closedParams();
        params.rainRate = 2.0e-5f;
        const vector<WaterSource> sources { { 40.0f, 40.0f, 0.2f } };
        stepWindow(state, params, sources, 120);
        scrollWindow(state, 4, 2, bowlHeight, -1000.0f);
        stepWindow(state, params, sources, 120);
        return state;
    };
    const WaterSimState a = run();
    const WaterSimState b = run();
    CHECK(a.depth == b.depth);
    CHECK(a.fE == b.fE);
    CHECK(a.fN == b.fN);
}

TEST_CASE("water sim: matches the offline equilibrium oracle") {
    // The kernel exists twice (offline solver + real-time stepper);
    // this cross-check is the guard against silent divergence. Tilted
    // valley with a sea edge, rain on — both must settle to the same
    // surface.
    const GridSpec spec = makeSpec(65, 4.0f);
    const auto valley = [](f32 x, f32 z) {
        const f32 lateral = std::abs(z - 128.0f) * 0.12f;
        f32 h = 18.0f + x * 0.05f + lateral; // west edge under sea 21
        // A basin mid-valley: both solvers must fill it to the same
        // spill level — the non-trivial part of the comparison.
        const f32 d2 = (x - 160.0f) * (x - 160.0f) +
                       (z - 128.0f) * (z - 128.0f);
        if (d2 < 1600.0f) {
            h -= 2.0f * (1.0f - d2 / 1600.0f);
        }
        return h;
    };
    vector<f32> terrain(spec.cells());
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 0; col < spec.n; ++col) {
            terrain[static_cast<size_t>(row) * spec.n + col] =
                valley(spec.x(col), spec.z(row));
        }
    }
    WaterSimParams params;
    params.dt = 0.05f * std::sqrt(4.0f / 2.0f);
    params.rainRate = 3.0e-4f;
    params.evaporationRate = 2.0e-5f;
    params.seaLevel = 21.0f;
    params.borderDrainPerSecond = 0.4f;

    render::terraingen::WaterSolveParams solve;
    solve.dt = params.dt;
    solve.rainRate = params.rainRate;
    solve.evaporationRate = params.evaporationRate;
    solve.seaLevel = params.seaLevel;
    solve.dryThreshold = 0.0f;
    solve.warmStart = false; // both sides from dry (no-phantom doctrine)
    solve.multigrid = false;
    solve.maxIterations = 12000;
    const auto oracle = render::terraingen::solveSteadyWater(
        spec, terrain, solve, nullptr);

    WaterSimState state;
    initWindow(state, spec, valley, params.seaLevel);
    stepWindow(state, params, {}, 12000);

    // Compare surfaces on cells wet in BOTH, inside the margin (the
    // border-drain formulations differ slightly by construction).
    u32 compared = 0;
    for (u32 row = 8; row < spec.n - 8; ++row) {
        for (u32 col = 8; col < spec.n - 8; ++col) {
            const size_t i = static_cast<size_t>(row) * spec.n + col;
            if (oracle.depth[i] < 0.02f || state.depth[i] < 0.02f) {
                continue;
            }
            ++compared;
            const f32 a = terrain[i] + oracle.depth[i];
            const f32 b = terrain[i] + state.depth[i];
            // The real-time drain cap (25%/substep, the anti-packet
            // stabilizer) shifts steep-cell equilibria by up to ~0.2 m
            // under this test's storm-grade rain — accepted drift
            // between the two kernels.
            CHECK(std::abs(a - b) < 0.25f);
        }
    }
    CHECK(compared > 50);
}

TEST_CASE("water sim: a pinned lake pours over its whole rim") {
    // A plateau lake (baked LakeSurface) pinned at level 310 next to a
    // 20 m drop: the reservoir never empties, so water pours over
    // every rim cell below the level — the wide waterfall — and keeps
    // pouring (infinite supply).
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto plateau = [](f32 x, f32) {
        return x < 48.0f ? 305.0f : 285.0f; // basin floor | lower land
    };
    WaterSimState state;
    initWindow(state, spec, plateau, -1000.0f);
    render::WaterBodies bodies;
    render::LakeSurface lake;
    lake.level = 310.0f;
    lake.minX = 0.0f;
    lake.minZ = 0.0f;
    lake.maxX = 44.0f;
    lake.maxZ = 128.0f;
    // Masked (generated) lake — maskless ponds are excluded from
    // pinning; the interior erosion trims one mask texel off the rim.
    lake.maskTexel = 4.0f;
    lake.maskWidth = 12;
    lake.maskHeight = 33;
    lake.mask.assign(static_cast<size_t>(lake.maskWidth) *
                         lake.maskHeight,
                     1);
    bodies.lakes.push_back(lake);
    pinLakes(state, bodies);
    // Seeding: the FULL baked footprint is wet immediately — even the
    // eroded rim ring outside the pins (the "flan" fix: the lake must
    // occupy its baked shape, not creep toward it at the weir rate).
    {
        // This synthetic lake stands 5 m above ALL surrounding
        // ground, so every covered cell near the mask edge counts as
        // past-crest for the overhang guard and the seed ring is
        // empty — the reservoir CORE must still be pinned (the
        // immediate-footprint seeding of a realistic shore is proven
        // in the crest-overhang case below).
        const size_t rimCell = 30u * spec.n + 16u;
        CHECK(state.pinned[rimCell] >
              render::terrain::kWaterInfoDry + 1.0f);
    }
    WaterSimParams params = closedParams();
    params.borderDrainPerSecond = 0.9f;
    stepWindow(state, params, {}, 1200);
    // The lake HOLDS its pinned level (the supply is bounded on the
    // way out — reservoirOutflow — not by starving the refill, which
    // collapsed the surface into a drawdown cone).
    const size_t inLake = 30u * spec.n + 10u;
    CHECK(state.terrain[inLake] + state.depth[inLake] ==
          doctest::Approx(310.0f).epsilon(0.001));
    // ...and the lower land is wet across a WIDE front (many rows).
    u32 wetRows = 0;
    for (u32 row = 2; row < spec.n - 2; ++row) {
        f32 rowWet = 0.0f;
        for (u32 col = 28; col < spec.n; ++col) {
            rowWet +=
                state.depth[static_cast<size_t>(row) * spec.n + col];
        }
        if (rowWet > 0.05f) {
            ++wetRows;
        }
    }
    CHECK(wetRows > 40);
    // The lake PUBLISHES (the sim mesh is the lake inside the rect —
    // a publish-dry variant floated the baked overhang over the fall
    // lip), and the pour over the rim is in the snapshot with it.
    WaterSimSnapshot snap;
    extractSnapshot(state, params, snap);
    CHECK(snap.depth[inLake] > 0.0f);
    u32 pourWet = 0;
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 26; col < spec.n; ++col) {
            if (snap.depth[static_cast<size_t>(row) * spec.n + col] >
                0.0f) {
                ++pourWet;
            }
        }
    }
    CHECK(pourWet > 100);
}

TEST_CASE("water sim: extraction builds one closed, column-capped mesh") {
    // A flat plateau with a 10x10-cell basin: the flood start fills it
    // to its spill, giving a wet block with a full shoreline.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto basin = [](f32 x, f32 z) {
        const bool in = x >= 40.0f && x <= 58.0f && z >= 40.0f &&
                        z <= 58.0f;
        return in ? 298.5f : 300.0f;
    };
    WaterSimState state;
    initWindow(state, spec, basin, -1000.0f);
    // Standing water comes from the bake (pins) or sources, never
    // from init — fill the basin explicitly for this geometry test.
    for (size_t i = 0; i < spec.cells(); ++i) {
        if (state.terrain[i] < 299.0f) {
            state.depth[i] = 299.9f - state.terrain[i];
        }
    }
    WaterSimParams params = closedParams();
    WaterSimSnapshot snap;
    extractSnapshot(state, params, snap);

    u32 wet = 0;
    f32 minColumnFloor = 1.0e9f;
    for (size_t i = 0; i < snap.depth.size(); ++i) {
        if (snap.depth[i] > 0.0f) {
            ++wet;
            minColumnFloor = glm::min(
                minColumnFloor, snap.surface[i] - snap.depth[i]);
        }
    }
    REQUIRE(wet > 50);
    REQUIRE(!snap.meshIndices.empty());
    // Watertight accounting, marching-squares dual grid: every 2x2
    // block of cells contributes tops(mask) triangles and one wall
    // quad per contour segment (basin drops are real, none skipped
    // as degenerate).
    const auto wetAt = [&](u32 c, u32 r) {
        return snap.depth[static_cast<size_t>(r) * spec.n + c] > 0.0f
                   ? 1u
                   : 0u;
    };
    static const u8 kTris[16] = { 0, 1, 1, 2, 1, 2, 2, 3,
                                  1, 2, 2, 3, 2, 3, 3, 2 };
    static const u8 kSegs[16] = { 0, 1, 1, 1, 1, 2, 1, 1,
                                  1, 1, 2, 1, 1, 1, 1, 0 };
    size_t topTris = 0;
    size_t walls = 0;
    for (u32 r = 0; r + 1 < spec.n; ++r) {
        for (u32 c = 0; c + 1 < spec.n; ++c) {
            const u32 mask = wetAt(c, r) | (wetAt(c + 1, r) << 1) |
                             (wetAt(c + 1, r + 1) << 2) |
                             (wetAt(c, r + 1) << 3);
            topTris += kTris[mask];
            walls += kSegs[mask];
        }
    }
    CHECK(snap.meshIndices.size() == topTris * 3 + walls * 6);
    CHECK(walls > 0);
    // Column cap: no vertex sinks below any wet column's floor.
    f32 minY = 1.0e9f;
    for (size_t v = 0; v + 4 < snap.meshVerts.size(); v += 5) {
        CHECK(std::isfinite(snap.meshVerts[v + 1]));
        minY = glm::min(minY, snap.meshVerts[v + 1]);
    }
    CHECK(minY >= minColumnFloor - 0.16f);
    // Determinism: a second extraction is bit-identical.
    WaterSimSnapshot again;
    extractSnapshot(state, params, again);
    CHECK(snap.meshVerts == again.meshVerts);
    CHECK(snap.meshIndices == again.meshIndices);
}

TEST_CASE("water sim: the sheet's closing faces never climb a cliff") {
    // A river along the foot of a stepped wall 40 m high, met at a slant: a
    // contour segment has one end on the wall and one on the bank.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto bank = [](f32 x, f32 z) {
        return x + 0.7f * z > 100.0f ? 340.0f : 298.0f + 0.01f * z;
    };
    WaterSimState state;
    initWindow(state, spec, bank, -1000.0f);
    for (size_t i = 0; i < state.depth.size(); ++i) {
        const f32 x = spec.x(static_cast<u32>(i % spec.n));
        state.depth[i] = state.terrain[i] < 320.0f && x > 20.0f
                             ? 300.0f - state.terrain[i]
                             : 0.0f;
    }
    WaterSimSnapshot snap;
    extractSnapshot(state, WaterSimParams {}, snap);
    REQUIRE(snap.meshVerts.size() > 5 * 100);
    f32 highest = -1.0e30f;
    for (size_t v = 1; v < snap.meshVerts.size(); v += 5) {
        highest = glm::max(highest, snap.meshVerts[v]);
    }
    CHECK(highest <= 300.0f + 1.0e-3f);
}

TEST_CASE("water sim: mask overhang past an eroded crest never seeds") {
    // A REALISTIC shelf pond (level ~1.5 m over its shore — a baked
    // level sits at its spill) whose mask overruns the crest of a
    // 30 m drop by two sim cells: seeding those cells planted a full
    // water column jutting over the falls (the "lake cube"). They
    // must stay dry after pinLakes; the basin still seeds/pins.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto shelf = [](f32 x, f32) {
        return x < 44.0f ? 300.0f : 270.0f;
    };
    WaterSimState state;
    initWindow(state, spec, shelf, -1000.0f);
    render::WaterBodies bodies;
    render::LakeSurface lake;
    lake.level = 301.5f;
    lake.minX = 0.0f;
    lake.minZ = 0.0f;
    lake.maxX = 48.0f; // overhangs the x=44 crest
    lake.maxZ = 128.0f;
    lake.maskTexel = 4.0f;
    lake.maskWidth = 12;
    lake.maskHeight = 32;
    lake.mask.assign(static_cast<size_t>(lake.maskWidth) *
                         lake.maskHeight,
                     1);
    bodies.lakes.push_back(lake);
    pinLakes(state, bodies);
    const size_t overhang = 30u * spec.n + 22u;  // x=44, terrain 270
    const size_t crestEdge = 30u * spec.n + 21u; // x=42, near crest
    const size_t interior = 30u * spec.n + 15u;  // x=30, mask core
    const size_t seedRim = 63u * spec.n + 15u;   // z=126: seeded, not
                                                 // pinned (erosion)
    // Past-crest cells carry the thin connective FILM (the lake-to-
    // fall interpolation), never the full column (the "cube" would be
    // 31.5 m at the overhang), and never a pin.
    CHECK(state.depth[overhang] ==
          doctest::Approx(0.08f).epsilon(0.01));
    CHECK(state.depth[crestEdge] ==
          doctest::Approx(0.08f).epsilon(0.01));
    CHECK(state.pinned[overhang] <
          render::terrain::kWaterInfoDry + 1.0f);
    CHECK(state.pinned[interior] ==
          doctest::Approx(301.5f).epsilon(0.001));
    CHECK(state.depth[seedRim] ==
          doctest::Approx(1.5f).epsilon(0.01));
}

TEST_CASE("water sim: the uncovered shore shelf seeds with the basin") {
    // A small deep lake whose 4 m mask covers only the core; around
    // it a shallow submerged shelf (1.4 m under the level) the mask
    // cannot represent. Left dry, the shelf filled at pin-outflow
    // speed — minutes of a waterline hanging short of the banks. The
    // seeding BFS now crosses the fringe, bounded: 12 cells of reach
    // from the covered mask, and never into ground more than 6 m
    // under the level (past a real crest the ground plunges deeper).
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto basin = [](f32 x, f32 z) {
        if (x >= 40.0f && x <= 56.0f && z >= 40.0f && z <= 56.0f) {
            return 288.0f; // deep core (12 m column)
        }
        if (x >= 72.0f && x <= 76.0f && z >= 44.0f && z <= 52.0f) {
            return 292.0f; // deep pocket in the shelf (8 m dip)
        }
        if (x >= 8.0f && x <= 84.0f && z >= 24.0f && z <= 84.0f) {
            return 298.6f; // shelf, 1.4 m under the level
        }
        return 312.0f; // rim
    };
    WaterSimState state;
    initWindow(state, spec, basin, -1000.0f);
    render::WaterBodies bodies;
    render::LakeSurface lake;
    lake.level = 300.0f;
    lake.minX = 40.0f;
    lake.minZ = 40.0f;
    lake.maxX = 56.0f;
    lake.maxZ = 56.0f;
    lake.maskTexel = 4.0f;
    lake.maskWidth = 4;
    lake.maskHeight = 4;
    lake.mask.assign(16, 1);
    bodies.lakes.push_back(lake);
    pinLakes(state, bodies);
    const auto idx = [&](f32 x, f32 z) {
        return static_cast<size_t>(z / 2.0f) * spec.n +
               static_cast<size_t>(x / 2.0f);
    };
    // The covered core pins as before (a pinned root's depth is
    // enforced by the tick, not by the seeding pass).
    CHECK(state.pinned[idx(48.0f, 48.0f)] ==
          doctest::Approx(300.0f).epsilon(0.001));
    // The shelf seeds to the level (never pinned): the lake meets its
    // banks immediately instead of at pin-outflow speed.
    CHECK(state.depth[idx(30.0f, 48.0f)] ==
          doctest::Approx(1.4f).epsilon(0.01));
    CHECK(state.pinned[idx(30.0f, 48.0f)] <
          render::terrain::kWaterInfoDry + 1.0f);
    // Beyond the 12-cell reach: dry (dynamics may still get there).
    CHECK(state.depth[idx(10.0f, 48.0f)] < 0.01f);
    // The deep pocket (8 m dip) is within reach but past the dip
    // guard: dry — a breach toward a fall never seeds a tower.
    CHECK(state.depth[idx(74.0f, 48.0f)] < 0.01f);
}

TEST_CASE("water sim: rain-puddle relief publishes still films only") {
    // E6: under a storm (mode 2) a STILL 5 mm film in a terrain dip
    // publishes (on 4 mm); the same film off-storm (mode 0) stays
    // hidden, and a MOVING film never uses the relief. Mode 1 (rain
    // over, flag on) keeps an already-published still film down to
    // 1.5 mm — puddles linger and evaporate instead of blinking out.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto flat = [](f32, f32) { return 300.0f; };
    WaterSimState state;
    initWindow(state, spec, flat, -1000.0f);
    const auto at = [&](u32 col, u32 row) {
        return static_cast<size_t>(row) * spec.n + col;
    };
    // Two still film cells (pass 2 drops isolated wet cells).
    state.depth[at(30, 30)] = 0.005f;
    state.depth[at(31, 30)] = 0.005f;
    // A moving film pair: same depth, fast pipes.
    state.depth[at(30, 50)] = 0.005f;
    state.depth[at(31, 50)] = 0.005f;
    state.fE[at(30, 50)] = 2.0f;
    state.fE[at(31, 50)] = 2.0f;
    WaterSimParams params;
    WaterSimSnapshot snap;
    // Mode 0: both hidden (the moving pair fails even the fast-film
    // clause at this speed/depth combination? it may publish — only
    // assert the STILL pair, the relief's subject).
    extractSnapshot(state, params, snap, 0);
    CHECK(snap.depth[at(30, 30)] == 0.0f);
    // Mode 2 (storm): the still film publishes...
    state.wetMask.assign(spec.cells(), 0);
    extractSnapshot(state, params, snap, 2);
    CHECK(snap.depth[at(30, 30)] ==
          doctest::Approx(0.005f).epsilon(0.01));
    // ...and mode 1 (rain over) HOLDS it while it evaporates.
    state.depth[at(30, 30)] = 0.002f;
    state.depth[at(31, 30)] = 0.002f;
    extractSnapshot(state, params, snap, 1);
    CHECK(snap.depth[at(30, 30)] ==
          doctest::Approx(0.002f).epsilon(0.01));
    // Below the 1.5 mm hold: gone.
    state.depth[at(30, 30)] = 0.001f;
    state.depth[at(31, 30)] = 0.001f;
    extractSnapshot(state, params, snap, 1);
    CHECK(snap.depth[at(30, 30)] == 0.0f);
}

TEST_CASE("water sim: scroll strips refill from breadcrumbs") {
    // Walking away scrolls (never evicts): breadcrumb states dropped
    // along the way let the ENTERING strips remember their water —
    // copied, not invented (the dry-strips doctrine bans invention).
    const GridSpec spec = makeSpec(65, 2.0f); // covers [0, 128]
    const auto flat = [](f32, f32) { return 300.0f; };
    WaterSimState state;
    initWindow(state, spec, flat, -1000.0f);
    auto crumb = std::make_shared<WaterSimState>();
    initWindow(*crumb, makeSpec(65, 2.0f, 64.0f, 0.0f), flat,
               -1000.0f); // covers [64, 192]
    // wetMask is lazily sized at the first extraction — size it like
    // a live (extracted-at-least-once) window would have it.
    crumb->wetMask.assign(crumb->spec.cells(), 0);
    for (u32 row = 0; row < crumb->spec.n; ++row) {
        for (u32 col = 0; col < crumb->spec.n; ++col) {
            const f32 x = crumb->spec.x(col);
            if (x >= 140.0f && x <= 150.0f) {
                const size_t j =
                    static_cast<size_t>(row) * crumb->spec.n + col;
                crumb->depth[j] = 2.0f;
                crumb->fE[j] = 0.5f;
                crumb->wetMask[j] = 1;
            }
        }
    }
    vector<sptr<const WaterSimState>> crumbs { crumb };
    scrollWindow(state, 16, 0, flat, -1000.0f, &crumbs); // -> [32,160]
    const auto idxAt = [&](f32 x) {
        return 30u * state.spec.n +
               static_cast<u32>((x - state.spec.originX) / 2.0f);
    };
    CHECK(state.depth[idxAt(144.0f)] == 2.0f); // remembered
    CHECK(state.fE[idxAt(144.0f)] == 0.5f);    // pipes too (moving)
    CHECK(state.wetMask[idxAt(144.0f)] == 1);
    CHECK(state.depth[idxAt(156.0f)] == 0.0f); // crumb dry there: dry
}

TEST_CASE("water sim: chooseCachedWindow picks the best resumable state") {
    // The session LRU lever (docs/PAYSAGE.md §1.5): a cached
    // window resumes via scrollWindow when it overlaps the target
    // enough; knob changes (n/texel) disqualify; best overlap wins.
    const auto specAt = [](f32 ox, f32 oz, u32 n = 65, f32 t = 2.0f) {
        GridSpec s;
        s.originX = ox;
        s.originZ = oz;
        s.texelSize = t;
        s.n = n;
        return s;
    };
    const GridSpec target = specAt(64.0f, -32.0f);
    // Empty cache: no pick.
    CHECK(chooseCachedWindow({}, target).index == -1);
    // Exact match: shift 0/0.
    {
        const auto pick =
            chooseCachedWindow({ specAt(64.0f, -32.0f) }, target);
        CHECK(pick.index == 0);
        CHECK(pick.dCol == 0);
        CHECK(pick.dRow == 0);
    }
    // Overlapping candidate: picked, with the scroll shift.
    {
        const auto pick =
            chooseCachedWindow({ specAt(0.0f, 0.0f) }, target);
        CHECK(pick.index == 0);
        CHECK(pick.dCol == 32);  // (64-0)/2
        CHECK(pick.dRow == -16); // (-32-0)/2
    }
    // Too little overlap (a 9-column sliver, ~14 %) or knob mismatch:
    // rejected.
    CHECK(chooseCachedWindow({ specAt(-48.0f, -32.0f) }, target)
              .index == -1);
    CHECK(chooseCachedWindow({ specAt(64.0f, -32.0f, 33) }, target)
              .index == -1);
    CHECK(chooseCachedWindow({ specAt(64.0f, -32.0f, 65, 4.0f) },
                             target)
              .index == -1);
    // Best of several: the closer window wins.
    {
        const auto pick = chooseCachedWindow(
            { specAt(0.0f, 0.0f), specAt(60.0f, -30.0f) }, target);
        CHECK(pick.index == 1);
        CHECK(pick.dCol == 2);
        CHECK(pick.dRow == -1);
    }
}

TEST_CASE("water sim: a tile seam between lake pieces never films") {
    // A big lake is baked as PER-TILE pieces: past one piece's bbox
    // lies the SAME lake, not the void. The crest guard must see the
    // sibling piece — without it, every interior seam grew a 16 m
    // band of 8 cm film ("the floor rising as if the lake ended",
    // measured dev, the chevron screenshot).
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto basin = [](f32, f32) { return 294.0f; };
    WaterSimState state;
    initWindow(state, spec, basin, -1000.0f);
    render::WaterBodies bodies;
    const auto piece = [](f32 minX, f32 maxX) {
        render::LakeSurface p;
        p.level = 300.0f;
        p.minX = minX;
        p.minZ = 0.0f;
        p.maxX = maxX;
        p.maxZ = 124.0f;
        p.maskTexel = 4.0f;
        p.maskWidth = static_cast<u32>((maxX - minX) / 4.0f);
        p.maskHeight = 31;
        p.mask.assign(static_cast<size_t>(p.maskWidth) * p.maskHeight,
                      1);
        return p;
    };
    bodies.lakes.push_back(piece(0.0f, 64.0f));
    bodies.lakes.push_back(piece(64.0f, 124.0f));
    pinLakes(state, bodies);
    // Cell near the seam, inside piece A, deep basin: FULL column
    // (not pinned: its pin-erosion probe crosses the seam).
    const size_t nearSeam = 30u * spec.n + 31u; // (62, 60)
    CHECK(state.terrain[nearSeam] + state.depth[nearSeam] ==
          doctest::Approx(300.0f).epsilon(0.001));
}

TEST_CASE("water sim: pinRivers pins the carved bed, never the banks") {
    // E1b: a wide ribbon (hw >= threshold) PLACES its water — bed
    // cells seeded and pinned at the ribbon surface; bank cells
    // (ground above the surface) never touched (artesian lesson); a
    // small ribbon stays 100% sim.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto channel = [](f32, f32 z) {
        return (z >= 38.0f && z <= 46.0f) ? 296.0f : 300.0f;
    };
    WaterSimState state;
    initWindow(state, spec, channel, -1000.0f);
    render::WaterBodies bodies;
    render::RiverSurface big;
    big.nodes.push_back({ 10.0f, 42.0f, 297.0f, 12.0f });
    big.nodes.push_back({ 120.0f, 42.0f, 296.5f, 12.0f });
    big.minX = 0.0f;
    big.minZ = 30.0f;
    big.maxX = 128.0f;
    big.maxZ = 54.0f;
    bodies.rivers.push_back(big);
    render::RiverSurface small;
    small.nodes.push_back({ 10.0f, 100.0f, 301.0f, 5.0f });
    small.nodes.push_back({ 120.0f, 100.0f, 300.8f, 5.0f });
    small.minX = 0.0f;
    small.minZ = 94.0f;
    small.maxX = 128.0f;
    small.maxZ = 106.0f;
    bodies.rivers.push_back(small);
    pinRivers(state, bodies, 10.0f);
    const auto at = [&](f32 x, f32 z) {
        return static_cast<size_t>(z / 2.0f) * spec.n +
               static_cast<size_t>(x / 2.0f);
    };
    // Mid-bed: pinned and seeded. The pin level is CAPPED at the
    // forward minimum of the baked surfaces (~45 m downstream): a
    // pinned cell never holds water above what the course publishes
    // just ahead — here the downstream node's 296.5.
    const size_t bed = at(60.0f, 42.0f);
    CHECK(state.pinned[bed] > render::terrain::kWaterInfoDry + 1.0f);
    CHECK(state.pinned[bed] ==
          doctest::Approx(296.5f).epsilon(0.01));
    CHECK(state.depth[bed] >= 0.45f);
    // Bank inside the ribbon reach but ABOVE the surface: untouched.
    const size_t bank = at(60.0f, 50.0f);
    CHECK(state.pinned[bank] < render::terrain::kWaterInfoDry + 1.0f);
    CHECK(state.depth[bank] == 0.0f);
    // Below-threshold ribbon: no pins anywhere on its course.
    const size_t smallBed = at(60.0f, 100.0f);
    CHECK(state.pinned[smallBed] <
          render::terrain::kWaterInfoDry + 1.0f);
    CHECK(state.depth[smallBed] == 0.0f);
    // E4b: the small ribbon leaves its FOOTPRINT — a publish-threshold
    // relief, no water placed.
    CHECK(state.brookMask[smallBed] == 1);
    CHECK(state.brookMask[bed] == 0); // pinned tier: no relief needed
}

TEST_CASE("water sim: pinRivers holds a pool at its spill level") {
    // The pin ceiling is what the course can reach ~45 m ahead. With
    // the forward minimum of the surfaces alone, a pool whose outlet
    // ground RISES (a sill) before the lower surface is held under
    // the sill and never spills: the course runs dry from there to
    // the next pinnable reach. The spill level holds it AT the sill
    // (+ 0.3 m) so the sim carries the overflow down the ramp.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto channel = [](f32 x, f32 z) {
        if (z < 38.0f || z > 46.0f) {
            return 300.0f;
        }
        if (x < 60.0f) {
            return 290.0f; // the pool's bed
        }
        if (x <= 66.0f) {
            return 296.0f; // the sill
        }
        return 280.0f; // the ramp past it
    };
    render::WaterBodies bodies;
    render::RiverSurface river;
    river.nodes.push_back({ 10.0f, 42.0f, 297.0f, 12.0f });
    river.nodes.push_back({ 30.0f, 42.0f, 297.0f, 12.0f });
    river.nodes.push_back({ 50.0f, 42.0f, 296.6f, 12.0f });
    river.nodes.push_back({ 70.0f, 42.0f, 290.0f, 12.0f });
    river.nodes.push_back({ 90.0f, 42.0f, 285.0f, 12.0f });
    river.nodes.push_back({ 110.0f, 42.0f, 283.0f, 12.0f });
    river.minX = 0.0f;
    river.minZ = 30.0f;
    river.maxX = 128.0f;
    river.maxZ = 54.0f;
    bodies.rivers.push_back(river);
    const auto at = [&](f32 x, f32 z) {
        return static_cast<size_t>(z / 2.0f) * spec.n +
               static_cast<size_t>(x / 2.0f);
    };
    const size_t pool = at(30.0f, 42.0f);
    const size_t ramp = at(90.0f, 42.0f);
    WaterSimState state;
    initWindow(state, spec, channel, -1000.0f);
    pinRivers(state, bodies, 4.0f);
    // Held at the sill + 0.3 m, 6.3 m over its bed (the forward
    // minimum alone, 283, is under the bed: no pin, the trap).
    CHECK(state.pinned[pool] == doctest::Approx(296.3f).epsilon(0.0001));
    CHECK(state.depth[pool] == doctest::Approx(6.3f).epsilon(0.01));
    // Past the sill the ground falls away: the forward minimum rules
    // as before.
    CHECK(state.pinned[ramp] == doctest::Approx(283.0f).epsilon(0.0001));
}

TEST_CASE("water sim: brook footprints publish the thin film") {
    // E4b: a tier-0 course runs a 1 cm film in its carved bed — the
    // anti-flicker thresholds (3 cm on) hid it, so brooks were
    // invisible. Under a brook footprint the cell publishes at
    // reduced thresholds; the same film elsewhere stays hidden.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto flat = [](f32, f32) { return 300.0f; };
    WaterSimState state;
    initWindow(state, spec, flat, -1000.0f);
    render::WaterBodies bodies;
    render::RiverSurface brook;
    brook.nodes.push_back({ 10.0f, 64.0f, 300.2f, 2.0f });
    brook.nodes.push_back({ 120.0f, 64.0f, 300.1f, 2.0f });
    brook.minX = 0.0f;
    brook.minZ = 60.0f;
    brook.maxX = 128.0f;
    brook.maxZ = 68.0f;
    bodies.rivers.push_back(brook);
    pinRivers(state, bodies, 4.0f);
    const auto at = [&](f32 x, f32 z) {
        return static_cast<size_t>(z / 2.0f) * spec.n +
               static_cast<size_t>(x / 2.0f);
    };
    // A 1 cm film along the brook (two neighbours: pass 2 drops
    // isolated wet cells as spray) and the same film off-course.
    state.depth[at(60.0f, 64.0f)] = 0.01f;
    state.depth[at(62.0f, 64.0f)] = 0.01f;
    state.depth[at(60.0f, 20.0f)] = 0.01f;
    state.depth[at(62.0f, 20.0f)] = 0.01f;
    WaterSimParams params;
    WaterSimSnapshot snap;
    extractSnapshot(state, params, snap);
    CHECK(snap.depth[at(60.0f, 64.0f)] ==
          doctest::Approx(0.01f).epsilon(0.01));
    CHECK(snap.depth[at(60.0f, 20.0f)] == 0.0f);
}

TEST_CASE("water sim: a mask hole mid-lake never craters the seed") {
    // The 8 m mask can carry uncovered texels OVER deep water
    // (rasterization holes, concave bays, island rings). The crest
    // guard must not fire there — keying it on mere coverage seeded a
    // 4-cell film crater around every such texel: circles showing the
    // floor at the freshly scrolled window margins (measured dev).
    // Only ground below the level AND outside the lake's bbox is the
    // void past a crest.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto basin = [](f32, f32) { return 294.0f; };
    WaterSimState state;
    initWindow(state, spec, basin, -1000.0f);
    render::WaterBodies bodies;
    render::LakeSurface lake;
    lake.level = 300.0f;
    lake.minX = 0.0f;
    lake.minZ = 0.0f;
    lake.maxX = 124.0f;
    lake.maxZ = 124.0f;
    lake.maskTexel = 4.0f;
    lake.maskWidth = 31;
    lake.maskHeight = 31;
    lake.mask.assign(static_cast<size_t>(lake.maskWidth) *
                         lake.maskHeight,
                     1);
    lake.mask[15u * lake.maskWidth + 15u] = 0; // hole near (60, 60)
    bodies.lakes.push_back(lake);
    pinLakes(state, bodies);
    // Covered cell right next to the hole — close enough that the pin
    // erosion rejects it (so the BFS seed sets its depth, pins carry
    // none before the first step): FULL column, not the film.
    const size_t nearHole = 29u * spec.n + 27u; // (54, 58)
    CHECK(state.pinned[nearHole] < render::terrain::kWaterInfoDry + 1.0f);
    CHECK(state.terrain[nearHole] + state.depth[nearHole] ==
          doctest::Approx(300.0f).epsilon(0.001));
}

TEST_CASE("water sim: a narrow lake still pins and seeds (fallback)") {
    // One mask texel wide: the interior erosion leaves NO pin — the
    // fallback pins the deepest covered cell so the BFS still seeds
    // the whole trench (the remaining-"flan" fix).
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto trench = [](f32 x, f32 z) {
        const bool in = x >= 60.0f && x <= 66.0f && z >= 20.0f &&
                        z <= 100.0f;
        return in ? 296.0f : 300.0f;
    };
    WaterSimState state;
    initWindow(state, spec, trench, -1000.0f);
    render::WaterBodies bodies;
    render::LakeSurface lake;
    lake.level = 299.5f;
    lake.minX = 58.0f;
    lake.minZ = 18.0f;
    lake.maxX = 68.0f;
    lake.maxZ = 102.0f;
    lake.maskTexel = 8.0f;
    lake.maskWidth = 3;
    lake.maskHeight = 12;
    lake.mask.assign(static_cast<size_t>(lake.maskWidth) *
                         lake.maskHeight,
                     1);
    bodies.lakes.push_back(lake);
    pinLakes(state, bodies);
    u32 pinnedCount = 0;
    f64 seeded = 0.0;
    for (size_t i = 0; i < spec.cells(); ++i) {
        if (state.pinned[i] > render::terrain::kWaterInfoDry + 1.0f) {
            ++pinnedCount;
        }
        seeded += state.depth[i];
    }
    CHECK(pinnedCount >= 1);
    CHECK(seeded > 10.0); // the trench holds water immediately
}

TEST_CASE("water sim: no phantom lakes — enclosed valleys start dry") {
    // A deep bowl whose only exit lies past the rim: without a baked
    // lake (pin) or a source, the window must NOT invent water — the
    // old priority-flood warm start filled such valleys to their pass
    // (a 138 m / 9.5M m³ phantom lake, replay-measured).
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    CHECK(totalVolume(state) == 0.0);
    WaterSimParams params = closedParams();
    params.rainRate = 1.0e-5f;
    stepWindow(state, params, {}, 300);
    // Only the rain that actually fell may stand (300 substeps at
    // 1/30 s = 10 s of 1e-5 m/s over the window).
    const f64 rained = 1.0e-5 * 10.0 *
                       static_cast<f64>(spec.cells()) * 4.0;
    CHECK(totalVolume(state) <= rained * 1.01);
}

TEST_CASE("water sim: wetness hysteresis is sticky") {
    const GridSpec spec = makeSpec(33, 2.0f);
    WaterSimState state;
    initWindow(
        state, spec, [](f32, f32) { return 300.0f; }, -1000.0f);
    const WaterSimParams params = closedParams();
    // A 2x2 block (connectivity) hovering around the thresholds.
    const size_t block[4] = { 16u * spec.n + 16u, 16u * spec.n + 17u,
                              17u * spec.n + 16u, 17u * spec.n + 17u };
    WaterSimSnapshot snap;
    const auto setBlock = [&](f32 d) {
        for (const size_t i : block) {
            state.depth[i] = d;
        }
    };
    setBlock(0.02f); // below the ENTRY threshold
    extractSnapshot(state, params, snap);
    CHECK(snap.depth[block[0]] == 0.0f);
    setBlock(0.035f); // above entry: turns wet
    extractSnapshot(state, params, snap);
    CHECK(snap.depth[block[0]] > 0.0f);
    setBlock(0.02f); // dips below entry but above EXIT: stays wet
    extractSnapshot(state, params, snap);
    CHECK(snap.depth[block[0]] > 0.0f);
    setBlock(0.005f); // below exit: dries
    extractSnapshot(state, params, snap);
    CHECK(snap.depth[block[0]] == 0.0f);
}

TEST_CASE("water sim: kernel perf gate") {
    // The CPU-realtime premise (plan option C): the kernel must stay
    // well under 100 ns/cell/substep on a 256-class window. Generous
    // bound so debug-adjacent machines pass; a de-optimization still
    // trips it.
    const GridSpec spec = makeSpec(257, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    WaterSimParams params = closedParams();
    params.rainRate = 1.0e-5f;
    stepWindow(state, params, {}, 10); // warm caches
    const auto start = std::chrono::steady_clock::now();
    const u32 iters = 200;
    stepWindow(state, params, {}, iters);
    const f64 seconds =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() -
                                   start)
            .count();
    const f64 nsPerCellIter =
        seconds * 1.0e9 /
        (static_cast<f64>(spec.cells()) * static_cast<f64>(iters));
    MESSAGE("water sim kernel: ", nsPerCellIter, " ns/cell/substep");
#ifdef NDEBUG
    CHECK(nsPerCellIter < 100.0);
#else
    // Debug-STL container checks blow the budget; the gate only binds
    // optimized builds.
    WARN(nsPerCellIter < 100.0);
#endif
}

// --- Runtime (gameplay) springs — chantier ESPRITS E1.a --------------------

TEST_CASE("water sim: a runtime spring pools above the publish threshold") {
    // A cast spring in a gentle bowl (real ground always has a dip —
    // on a mathematically flat plane the film spreads under the 0.03 m
    // publish threshold): the pool must cross the threshold within a
    // few seconds and extract as ONE connected wet patch with a mesh —
    // a pour the player can SEE.
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    const WaterSimParams params = closedParams();
    const vector<WaterSource> spring { { 64.0f, 64.0f, 3.0f } };
    stepWindow(state, params, spring, 120); // 4 s at dt 1/30
    WaterSimSnapshot snap;
    extractSnapshot(state, params, snap);
    const size_t center = 32u * spec.n + 32u;
    CHECK(snap.depth[center] >= 0.03f);
    u32 wet = 0;
    for (const f32 d : snap.depth) {
        wet += d > 0.0f ? 1u : 0u;
    }
    CHECK(wet >= 13);
    CHECK(!snap.meshIndices.empty());
}

TEST_CASE("water sim: a negative discharge never drives depth below zero") {
    // A sink (a future absorbing spirit) empties cells, never makes
    // negative water: dry stays dry, a column drains monotonically.
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto flat = [](f32, f32) { return 500.0f; };
    WaterSimState state;
    initWindow(state, spec, flat, -1000.0f);
    const WaterSimParams params = closedParams();
    const vector<WaterSource> sink { { 64.0f, 64.0f, -5.0f } };
    stepWindow(state, params, sink, 60);
    for (const f32 d : state.depth) {
        CHECK(std::isfinite(d));
        CHECK(d >= 0.0f);
    }
    state.depth[32u * spec.n + 32u] = 4.0f;
    f64 previous = totalVolume(state);
    for (u32 i = 0; i < 20; ++i) {
        stepWindow(state, params, sink, 10);
        const f64 now = totalVolume(state);
        CHECK(now <= previous + 1.0e-6);
        CHECK(now >= 0.0);
        previous = now;
    }
}

TEST_CASE("water sim: a source outside the window is ignored") {
    // The runtime-source lane hands the kernel WORLD-space springs
    // without filtering: a spring whose disc misses the window must
    // add nothing (the contract the gameplay lane relies on).
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto flat = [](f32, f32) { return 500.0f; };
    WaterSimState state;
    initWindow(state, spec, flat, -1000.0f);
    const WaterSimParams params = closedParams();
    const vector<WaterSource> far { { -50.0f, -50.0f, 3.0f },
                                    { 5000.0f, 5000.0f, 3.0f } };
    const f64 before = totalVolume(state);
    stepWindow(state, params, far, 100);
    CHECK(totalVolume(state) == doctest::Approx(before));
}

TEST_CASE("water sim: a spring on a slope publishes a connected rill") {
    // On tilted ground the spring runs off downhill; the published
    // footprint must reach BELOW the source (a rill, not a dot).
    const GridSpec spec = makeSpec(65, 2.0f);
    const auto slope = [](f32 x, f32) { return 500.0f - x * 0.05f; };
    WaterSimState state;
    initWindow(state, spec, slope, -1000.0f);
    WaterSimParams params = closedParams();
    params.borderDrainPerSecond = 0.9f;
    const vector<WaterSource> spring { { 40.0f, 64.0f, 3.0f } };
    stepWindow(state, params, spring, 300);
    WaterSimSnapshot snap;
    extractSnapshot(state, params, snap);
    u32 downhill = 0;
    for (u32 r = 0; r < spec.n; ++r) {
        for (u32 c = 24; c < spec.n; ++c) { // x > 48 m: below the spring
            downhill += snap.depth[static_cast<size_t>(r) * spec.n + c] > 0.0f ? 1u : 0u;
        }
    }
    CHECK(downhill > 0);
}

TEST_CASE("water sim: a draining source releases the pin on its disc, an inflow is swallowed") {
    const GridSpec spec = makeSpec(65, 2.0f);
    WaterSimState state;
    initWindow(state, spec, bowlHeight, -1000.0f);
    // Pin a lake over the bowl: every cell whose floor is under the level.
    const f32 level = kBowlFloor + 4.0f;
    state.pinned.assign(spec.cells(), kWaterInfoDry);
    for (size_t i = 0; i < spec.cells(); ++i) {
        if (state.terrain[i] < level) {
            state.pinned[i] = level;
        }
    }
    const WaterSimParams params = closedParams();
    stepWindow(state, params, {}, 10);
    const size_t center = 32 * spec.n + 32;
    const f32 full = level - state.terrain[center];
    CHECK(state.depth[center] == doctest::Approx(full));

    // A spring on the pinned surface: swallowed, the level holds (the
    // last substep's injection lands after the pin — a centimetre).
    stepWindow(state, params, { { 64.0f, 64.0f, 30.0f } }, 200);
    CHECK(state.depth[center] == doctest::Approx(full).epsilon(0.01));

    // A drain: the disc dips below the level (the pin let go there)...
    stepWindow(state, params, { { 64.0f, 64.0f, -30.0f } }, 200);
    CHECK(state.depth[center] < full - 0.05f);
    // ...while a lake cell outside the disc (8 cells east, still under
    // the level) holds.
    const size_t far = 32 * spec.n + 40;
    REQUIRE(state.pinned[far] > kWaterInfoDry + 1.0f);
    CHECK(state.depth[far] == doctest::Approx(level - state.terrain[far]));
    // Gone, the pin refills the hole.
    stepWindow(state, params, {}, 10);
    CHECK(state.depth[center] == doctest::Approx(full));
}

TEST_SUITE_END();

TEST_CASE("water sim: rock standing on the ground dams the water") {
    using render::terrain::GroundRelief;
    // A slope falling along +x, a spring up on it, and a wall of rock
    // 4 m thick right across it, read through a GroundRelief the way
    // the live window reads the masoned cliffs.
    const auto slope = [](f32 x, f32) { return 10.0f - 0.1f * x; };
    GroundRelief relief;
    relief.chunkSize = 64.0f;
    relief.cells = 64;
    vector<f32> tops(64 * 64, GroundRelief::kNone);
    for (u32 j = 0; j < 64; ++j) {
        for (u32 i = 40; i < 44; ++i) {
            tops[j * 64 + i] = 20.0f;
        }
    }
    relief.chunks.emplace(core::chunkKey(0, 0),
                          std::make_shared<const vector<f32>>(tops));
    CHECK(relief.topAt(41.5f, 10.0f) == 20.0f);
    CHECK(relief.topAt(10.0f, 10.0f) == GroundRelief::kNone);
    CHECK(relief.topAt(100.0f, 10.0f) == GroundRelief::kNone);

    render::terraingen::GridSpec spec;
    spec.texelSize = 2.0f;
    spec.n = 32;
    render::terrain::WaterSimParams params;
    params.rainRate = 0.0f;
    params.evaporationRate = 0.0f;
    params.seaLevel = -100.0f;
    const vector<render::terraingen::WaterSource> spring {
        { 20.0f, 32.0f, 0.5f }
    };
    const auto below = [&](const render::terrain::WaterSimState& state) {
        f32 sum = 0.0f;
        for (u32 row = 0; row < spec.n; ++row) {
            for (u32 col = 0; col < spec.n; ++col) {
                if (spec.x(col) > 46.0f) {
                    sum += state.depth[row * spec.n + col];
                }
            }
        }
        return sum;
    };
    render::terrain::WaterSimState open;
    render::terrain::initWindow(open, spec, slope, params.seaLevel);
    render::terrain::stepWindow(open, params, spring, 900);
    render::terrain::WaterSimState dammed;
    render::terrain::initWindow(
        dammed, spec,
        [&](f32 x, f32 z) { return glm::max(slope(x, z), relief.topAt(x, z)); },
        params.seaLevel);
    render::terrain::stepWindow(dammed, params, spring, 900);
    // The wall's cells are rock; the water that ran past on the open
    // slope stays behind it.
    CHECK(dammed.terrain[16 * spec.n + 21] == 20.0f);
    CHECK(below(open) > 0.05f);
    CHECK(below(dammed) < 0.02f * below(open));
    MESSAGE("water past the wall's line: open " << below(open)
                                                << " m, dammed "
                                                << below(dammed) << " m");
}
