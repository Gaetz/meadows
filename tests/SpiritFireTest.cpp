#include <doctest/doctest.h>

#include <cmath>
#include <fstream>
#include <string>

#include <glm/glm.hpp>

#include "world/spirit/SpiritFire.hpp"

// Chantier ESPRITS E3.b: the fire lane's headless half — window, fuel
// blend, the job body.

using namespace world;
using render::terrain::FireCellFuel;

namespace {

const render::terrain::FuelFn grass = [](f32, f32) {
    return FireCellFuel { 3.0f, 1.0f, 0.0f };
};

} // namespace

TEST_CASE("fire lane: the window centers on the focus and scrolls by whole cells") {
    const auto spec = FireWindow::specFor(100.0f, -50.0f);
    CHECK(spec.n == 257);
    CHECK(spec.texelSize == doctest::Approx(2.0f));
    CHECK(spec.originX == doctest::Approx(100.0f - 256.0f));
    CHECK(spec.originZ == doctest::Approx(-50.0f - 256.0f));
    i32 dCol = 99, dRow = 99;
    // Inside the recenter band: no scroll.
    FireWindow::scrollFor(spec, 100.0f + FireWindow::kRecenter * 0.9f, -50.0f,
                          &dCol, &dRow);
    CHECK(dCol == 0);
    CHECK(dRow == 0);
    // Beyond it: a whole-cell shift that recenters.
    FireWindow::scrollFor(spec, 100.0f + 100.0f, -50.0f - 70.0f, &dCol, &dRow);
    CHECK(dCol == 50);
    CHECK(dRow == -35);
}

TEST_CASE("fire lane: fuel blends the splat classes, marsh wetness damps") {
    // Two material classes in table order; grass and rock feed them, the
    // other families have no record.
    GroundProps props;
    props.classes.push_back({ 1.0f, 8.0f, 0.2f, 0.0f, 1.0f });
    props.classes.push_back({ 0.0f, 0.0f, 0.0f, 0.0f, 3.0f });
    props.classOf[static_cast<size_t>(SplatFamily::Grass)] = 0;
    props.classOf[static_cast<size_t>(SplatFamily::Rock)] = 1;
    const FireCellFuel pure = fuelFromWeights(props, { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f);
    CHECK(pure.fuel == doctest::Approx(8.0f));
    CHECK(pure.flammability == doctest::Approx(1.0f));
    CHECK(pure.moisture == doctest::Approx(0.2f));
    const FireCellFuel half = fuelFromWeights(props, { 2.0f, 2.0f, 0.0f, 0.0f, 0.0f }, 0.0f);
    CHECK(half.fuel == doctest::Approx(4.0f));
    CHECK(half.flammability == doctest::Approx(0.5f));
    const FireCellFuel marsh = fuelFromWeights(props, { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f }, 0.9f);
    CHECK(marsh.moisture == doctest::Approx(0.9f));
    const FireCellFuel none = fuelFromWeights(props, { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f);
    CHECK(none.fuel == doctest::Approx(0.0f));
}

TEST_CASE("fire lane: a tree heats, catches, burns its canopy, stands bare and regrows") {
    TreeFireParams p;
    p.ignitionSeconds = 4.0f;
    p.burnSeconds = 10.0f;
    p.regrowSeconds = 100.0f;
    TreeFire tree;
    // Half-surrounded: catches after 8 s, not 4.
    bool caught = false;
    f32 t = 0.0f;
    while (!caught && t < 20.0f) {
        caught = advanceTreeFire(tree, 0.5f, 0.1f, p);
        t += 0.1f;
    }
    CHECK(caught);
    CHECK(t == doctest::Approx(8.0f).epsilon(0.05));
    CHECK(tree.phase == TreeFirePhase::Burning);
    // Burning: the canopy goes progressively, whatever the ground does.
    for (int i = 0; i < 50; ++i) {
        advanceTreeFire(tree, 0.0f, 0.1f, p);
    }
    CHECK(tree.burn == doctest::Approx(0.5f).epsilon(0.05));
    for (int i = 0; i < 51; ++i) {
        advanceTreeFire(tree, 0.0f, 0.1f, p);
    }
    CHECK(tree.phase == TreeFirePhase::Burnt);
    CHECK(tree.burn == doctest::Approx(1.0f));
    // Bare for a quarter of the regrowth, then cold and regrowing; fire
    // around a bare tree does nothing.
    for (int i = 0; i < 260; ++i) {
        advanceTreeFire(tree, 1.0f, 0.1f, p);
    }
    CHECK(tree.phase == TreeFirePhase::Cold);
    CHECK(tree.burn < 1.0f);
    CHECK(tree.burn > 0.9f);
    for (int i = 0; i < 1000; ++i) {
        advanceTreeFire(tree, 0.0f, 0.1f, p);
    }
    CHECK(tree.burn == doctest::Approx(0.0f));
    CHECK(tree.idle());
    // Cooling: a tree half-heated and left alone cools down.
    TreeFire cool;
    for (int i = 0; i < 20; ++i) {
        advanceTreeFire(cool, 1.0f, 0.1f, p); // 2 s of 4: heat 0.5
    }
    CHECK(cool.heat == doctest::Approx(0.5f).epsilon(0.05));
    for (int i = 0; i < 100; ++i) {
        advanceTreeFire(cool, 0.0f, 0.1f, p);
    }
    CHECK(cool.heat == doctest::Approx(0.0f));
}

TEST_CASE("fire lane: the job initialises, ignites, steps, masks and scrolls") {
    FireJobInput in;
    in.spec = FireWindow::specFor(0.0f, 0.0f);
    in.params.spreadRate = 4.0f;
    in.params.spreadBudgetPerTick = 1000;
    in.ignitions.push_back({ 0.0f, 0.0f, 1.5f, 2.0f });
    in.steps = 20;
    in.fuel = grass;
    in.epoch = 7;
    FireJobOutput out = runFireJob(std::move(in));
    CHECK(out.epoch == 7);
    CHECK(out.active);
    CHECK(out.stats.burning > 4);
    CHECK(out.grid.valid());
    CHECK(out.scorch.size() == out.grid.cells());
    CHECK(out.glow.size() == out.grid.cells());
    CHECK(!out.burning.empty());
    // The center cell is burning: its scorch grew past zero.
    const u32 n = out.grid.spec.n;
    const size_t center = static_cast<size_t>(n / 2) * n + n / 2;
    CHECK(out.scorch[center] > 0);
    CHECK(out.glow[center] > 100); // burning: it glows
    // Next job: the focus moved east past the band -> scrolled window,
    // the fire still burns in it (world position kept).
    FireJobInput next;
    next.grid = std::move(out.grid);
    next.spec = FireWindow::specFor(100.0f, 0.0f);
    next.params = render::terrain::FireParams {};
    next.params.spreadRate = 4.0f;
    next.params.spreadBudgetPerTick = 1000;
    next.steps = 1;
    next.fuel = grass;
    FireJobOutput scrolled = runFireJob(std::move(next));
    CHECK(scrolled.grid.spec.originX == doctest::Approx(100.0f - 256.0f));
    CHECK(scrolled.stats.burning >= out.stats.burning);
    // The spark cell (world 0, 0) now sits at column 128 - 50 and still
    // burns (its 3 s of fuel are not spent after 2.1 s).
    const size_t moved = static_cast<size_t>(n / 2) * n + (n / 2 - 50);
    CHECK(scrolled.grid.state[moved] ==
          static_cast<u8>(render::terrain::FireState::Burning));
    CHECK(!scrolled.burning.empty());
    // Idle: a window with nothing burning reports inactive.
    FireJobInput idle;
    idle.spec = FireWindow::specFor(0.0f, 0.0f);
    idle.fuel = grass;
    const FireJobOutput quiet = runFireJob(std::move(idle));
    CHECK(!quiet.active);
}

TEST_CASE("fire lane: the save's cells pack, unpack and relight the next job") {
    using render::terrain::FireSavedCell;
    using render::terrain::FireState;
    vector<FireSavedCell> cells;
    cells.push_back({ 10.0f, -4.0f, FireState::Burnt, 0.0f, 0.25f, 0.5f });
    cells.push_back({ 0.0f, 0.0f, FireState::Burning, 0.6f, 0.0f, 0.9f });
    cells.push_back({ 2.0f, 0.0f, FireState::Burning, 1.0f, 0.0f, 1.0f });
    const str packed = packFireCells(cells);
    CHECK(packed.find(';') != str::npos);
    const vector<FireSavedCell> back = unpackFireCells(packed);
    REQUIRE(back.size() == 3);
    // Burning first (the cap keeps the flames over the ashes).
    CHECK(back[0].state == FireState::Burning);
    CHECK(back[0].x == doctest::Approx(0.0f));
    CHECK(back[0].fuelFraction == doctest::Approx(0.6f));
    CHECK(back[2].state == FireState::Burnt);
    CHECK(back[2].regrow == doctest::Approx(0.25f));
    CHECK(back[2].ember == doctest::Approx(0.5f));
    // Garbage is skipped, not fatal.
    CHECK(unpackFireCells("nonsense;1 2 3;").empty());
    CHECK(packFireCells(cells, 1).find(';') == packFireCells(cells, 1).size() - 1);

    FireJobInput in;
    in.spec = FireWindow::specFor(0.0f, 0.0f);
    in.params.spreadRate = 0.0f; // no spread: what burns is what was restored
    in.restores = back;
    in.steps = 1;
    in.fuel = grass;
    FireJobOutput out = runFireJob(std::move(in));
    CHECK(out.active);
    CHECK(out.stats.burning == 2);
    CHECK(out.stats.burnt == 1);
    CHECK(out.cells.size() == 3);
    CHECK(!out.burning.empty());
}

TEST_CASE("tree fire: a flame turned on the trunk or the crown reaches it, one beside does not") {
    TreeShape fir;
    fir.base = { 0.0f, 10.0f, -8.0f };
    fir.height = 20.0f;
    fir.radius = 4.0f;
    fir.crownStart = 3.0f;
    const Vec3 eye { 0.0f, 11.6f, 0.0f };
    const f32 half = 0.28f;
    CHECK(flameReachesTree(eye, { 0.0f, 0.0f, -1.0f }, 10.0f, half, fir)); // trunk
    CHECK(flameReachesTree(eye, glm::normalize(Vec3 { 0.0f, 0.8f, -1.0f }), 10.0f,
                           half, fir)); // crown
    CHECK_FALSE(flameReachesTree(eye, { 0.0f, 0.0f, 1.0f }, 10.0f, half, fir)); // behind
    CHECK_FALSE(flameReachesTree(eye, { 1.0f, 0.0f, 0.0f }, 10.0f, half, fir)); // beside
    CHECK_FALSE(flameReachesTree(eye, { 0.0f, 0.0f, -1.0f }, 4.0f, half, fir)); // short
    CHECK_FALSE(flameReachesTree(eye, { 0.0f, 1.0f, 0.0f }, 10.0f, half,
                                 TreeShape { .base = { 0.0f, 10.0f, -30.0f } }));
    // Aimed flames heat faster than a ring of burning grass.
    TreeFireParams p;
    TreeFire ring;
    TreeFire jet;
    advanceTreeFire(ring, 1.0f, 1.0f, p);
    advanceTreeFire(jet, 2.0f, 1.0f, p);
    CHECK(jet.heat == doctest::Approx(2.0f * ring.heat));
}

// A meadow's flames last as long as its fuel: a tree that needs more of them
// than that can never catch from a grass fire.
TEST_CASE("tree fire: the shipped grass burns long enough to light a tree") {
    std::ifstream file("game/data/base/spirits.toml");
    REQUIRE(file.good());
    const auto number = [&](const str& after, const str& key) {
        file.clear();
        file.seekg(0);
        bool in = after.empty();
        for (str line; std::getline(file, line);) {
            in = in || line.find(after) != str::npos;
            if (in && line.rfind(key + " = ", 0) == 0) {
                return std::stof(line.substr(key.size() + 3));
            }
        }
        return 0.0f;
    };
    const f32 fuel = number("editorId = \"MaterialGrass\"", "fuel");
    const f32 ignition = number("editorId = \"SpiritFire\"", "treeIgnitionSeconds");
    CHECK(fuel > 0.0f);
    CHECK(ignition > 0.0f);
    CHECK(ignition < 0.95f * fuel);
}
