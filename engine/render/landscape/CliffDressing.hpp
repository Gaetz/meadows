#pragma once

#include "engine/core/Defines.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"

// What gathers round the masoned cliffs (docs/PAYSAGE.md §1.7). The scatter
// knows the terrain only, and the blocks stand metres proud of it: here a
// chunk's own blocks tell where their foot and their ledges are. Pure and
// deterministic, for whoever must agree on it (drawing, collision, water).

namespace render {

// Raises a grid of tops (row by row along z, `cells` a side of `cell`
// metres) to one triangle, where it faces up. `at` is in the grid's frame.
void raiseTops(vector<f32>& tops, u32 cells, f32 cell,
               const array<Vec3, 3>& at);

// The tops of one chunk's blocks, one reading a metre, over its square and
// `kPad` metres round it: the blocks overhang their chunk.
struct CliffTops {
    static constexpr i32 kPad = 16;
    static constexpr f32 kNone = -1.0e30f;

    f32 x0 { 0.0f }; // the grid's min corner, in the world
    f32 z0 { 0.0f };
    i32 cells { 0 };
    vector<f32> tops; // kNone where no block stands
    vector<i32> nearest; // for each cell the nearest one of a block, or -1

    // Null where the chunk holds no cliff.
    static sptr<const CliffTops> build(const TerrainParams& params,
                                       const rock::CliffParams& blocks,
                                       i32 cx, i32 cz);
    // The same off blocks already built (VegetationSystem::chunkCliffSolid).
    static sptr<const CliffTops> of(const VegetationSystem::CliffSolid& solid,
                                    i32 cx, i32 cz);
    f32 cellAt(i32 i, i32 j) const {
        return i < 0 || j < 0 || i >= cells || j >= cells
                   ? kNone
                   : tops[static_cast<size_t>(j) * static_cast<size_t>(cells) +
                          static_cast<size_t>(i)];
    }
    // The top over a point of the world, kNone where nothing stands.
    f32 topAt(f32 x, f32 z) const;
    // A ledge: its height and its normal, where the rock round the point is
    // one surface gentle enough to hold soil.
    struct Ledge {
        f32 y { 0.0f };
        Vec3 normal { 0.0f, 1.0f, 0.0f };
    };
    std::optional<Ledge> ledgeAt(f32 x, f32 z) const;
    // The talus: how thick what the rock has shed lies at a point of the
    // open ground, whose height is `h` — 1 against the face, 0 past the
    // reach. In cones: it runs far out in places, hardly at all between.
    static constexpr f32 kTalusReach = 12.0f;
    f32 talusAt(const TerrainParams& params, f32 x, f32 z, f32 h) const;
};

// Takes out the props that stand inside the blocks, then adds the talus at
// their foot — stones by size, the largest against the rock — and what
// grows on their ledges.
void dressCliffs(const TerrainParams& params, const CliffTops& tops, i32 cx,
                 i32 cz, f32 treeFadeEnd,
                 VegetationSystem::VariantBuckets& buckets);

// Everything that stands in a chunk: the scatter, and with `cliffs` what
// gathers round them.
VegetationSystem::VariantBuckets
standingProps(const TerrainParams& params, const rock::CliffParams* cliffs,
              i32 cx, i32 cz, f32 treeFadeEnd = 880.0f);
// The same round blocks already read (null = none).
VegetationSystem::VariantBuckets
standingProps(const TerrainParams& params, const sptr<const CliffTops>& tops,
              i32 cx, i32 cz, f32 treeFadeEnd = 880.0f);

} // namespace render
