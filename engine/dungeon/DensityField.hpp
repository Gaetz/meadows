#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"
#include "engine/dungeon/CarvePlan.hpp"

// Stage D3 of the dungeon pipeline (docs/DUNGEON-GEN.md) — the carve field:
// an ANALYTIC signed density over world space, negative inside carved air,
// positive inside rock, evaluated from a CarvePlan. Being a pure function
// of position (no stored voxel grid), two neighbouring chunks sample
// identical values at identical coordinates — mesh extraction (D4) and nav
// baking (D5) cannot disagree at seams by construction.
//
// The value is a LOWER BOUND of the distance to the nearest surface, less
// margin(): sphere tracers (the nav bake, the sight probes) may leap by
// |value| - margin() and never cross a surface. Rock farther than kReach
// from every shape reads exactly kReach.

namespace dungeon {

class DensityField {
public:
    // Distance at which the field stops telling rock apart: the reach of
    // the acceleration grid.
    static constexpr f32 kReach = 6.0f;

    explicit DensityField(CarvePlan plan);

    // Signed density in meters: < 0 is air, >= 0 is rock.
    f32 sample(const Vec3& p) const;

    // Carved volume bounds (noise margin included) — the chunking domain.
    const Vec3& boundsMin() const { return minBounds; }
    const Vec3& boundsMax() const { return maxBounds; }

    // The largest surface displacement the noise can cause, plus slack.
    f32 margin() const { return maxNoise + 0.1f; }

    const CarvePlan& plan() const { return carvePlan; }

private:
    // Shapes near a point, through a uniform grid over the bounds: a
    // sample visits the handful of shapes within kReach instead of the
    // whole plan.
    struct Grid {
        Vec3 origin { 0.0f };
        f32 cell { 8.0f };
        i32 nx { 0 }, ny { 0 }, nz { 0 };
        vector<u32> first;  // nx*ny*nz + 1 row starts
        vector<u32> shapes; // shape indices, carves before solids
    };

    CarvePlan carvePlan;
    Grid grid;
    Vec3 minBounds { 0.0f };
    Vec3 maxBounds { 0.0f };
    f32 maxNoise { 0.0f };
};

} // namespace dungeon
