#include <doctest/doctest.h>

#include <cmath>

#include "engine/terrain/generation/MapLine.hpp"

// The map-line contract (docs/BATI.md, seam journal): what crosses a
// line is read on the continent ground alone, so the two maps a line
// separates get the same gates by construction.
TEST_SUITE_BEGIN("slow");

using namespace render::terraingen;

namespace {

// A continent tilted towards +x with one valley running along x: its
// talweg wanders around z = 400, so a course crosses the line x = 1024.
ContinentGround valleyContinent() {
    ContinentGround c;
    c.grid.texelSize = 16.0f;
    c.grid.originX = -1024.0f;
    c.grid.originZ = -1024.0f;
    c.grid.n = 257; // 4096 m
    c.height.resize(c.grid.cells());
    for (u32 row = 0; row < c.grid.n; ++row) {
        for (u32 col = 0; col < c.grid.n; ++col) {
            const f32 x = c.grid.x(col);
            const f32 z = c.grid.z(row);
            const f32 talweg = 400.0f + 60.0f * std::sin(x * 0.004f);
            c.height[static_cast<size_t>(row) * c.grid.n + col] =
                900.0f - 0.05f * x + 0.25f * std::abs(z - talweg);
        }
    }
    return c;
}

} // namespace

TEST_CASE("map line: a course crossing the line is a gate") {
    TileBakeParams params;
    params.worldSeed = 20261129;
    const f32 mapSize = 1024.0f;
    const ContinentGround continent = valleyContinent();

    const MapLine line =
        computeMapLine(params, continent, mapSize, 1, 0, true);
    CHECK(line.vertical);
    CHECK(line.lineAt == doctest::Approx(1024.0f));
    CHECK(line.offContinent == 0);
    REQUIRE(!line.gates.empty());
    // The widest gate is the valley's course, on the line, in the valley.
    const LineGate* main = &line.gates.front();
    for (const LineGate& gate : line.gates) {
        CHECK(gate.x == doctest::Approx(1024.0f));
        CHECK(gate.along >= 0.0f);
        CHECK(gate.along < mapSize);
        if (gate.area > main->area) {
            main = &gate;
        }
    }
    const f32 talweg = 400.0f + 60.0f * std::sin(1024.0f * 0.004f);
    CHECK(std::abs(main->along - talweg) < 48.0f);
    CHECK(main->surface > 800.0f);
    CHECK(main->surface < 900.0f);

    // Pure: the same line again is the same line, gate for gate.
    const MapLine again =
        computeMapLine(params, continent, mapSize, 1, 0, true);
    REQUIRE(again.gates.size() == line.gates.size());
    for (size_t i = 0; i < line.gates.size(); ++i) {
        CHECK(again.gates[i].along == line.gates[i].along);
        CHECK(again.gates[i].surface == line.gates[i].surface);
        CHECK(again.gates[i].halfWidth == line.gates[i].halfWidth);
    }

    // The line parallel to the valley sees no crossing of that course.
    const MapLine parallel =
        computeMapLine(params, continent, mapSize, 1, 0, false);
    for (const LineGate& gate : parallel.gates) {
        CHECK(gate.area < main->area);
    }
    MESSAGE("gates ", line.gates.size(), ", main at ", main->along,
            " surface ", main->surface, " half ", main->halfWidth,
            " | parallel line gates ", parallel.gates.size());
}

TEST_SUITE_END();
