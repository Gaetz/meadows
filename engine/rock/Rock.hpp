#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"

// The ROCK generator (docs/PAYSAGE.md): every rock, from a pebble to a
// cliff outcrop, is a stack of BEDS — convex slabs between two bedding
// planes, bounded sideways by two families of joints — worn down to a
// HULL, the faceted mass the weather left. The beds dip, so one side of
// the stack rises as a gentle back and the other falls as a stepped
// scarp; where a bed stops short of the hull it leaves a ledge, where it
// reaches it the hull's facet cuts it flush. Pure and deterministic: the
// same parameters give the same bytes. Headless — it knows meshes as
// plain CPU data.
//
// Local frame: x runs along the STRIKE (the horizontal line of a bed),
// the beds dip down toward +z, y is up. The origin sits on the ground;
// the mesh goes on below it (its root) and is open underneath, so a rock
// set on a slope never shows a gap.

namespace rock {

struct RockParams {
    u32 seed { 1 };
    // Half the plan extent along the strike, m. Across it the rock is
    // `elongation` times shorter.
    f32 radius { 5.0f };
    f32 elongation { 1.25f };
    f32 height { 5.5f };    // m above the origin, at the scarp's crest
    f32 rootDepth { 5.0f }; // m below the origin
    f32 dipDeg { 22.0f };
    i32 beds { 4 };
    // 0 = beds of one thickness, 1 = from half to one and a half times
    // the mean.
    f32 bedVariation { 0.5f };
    // The share of its extent each bed loses on the one below.
    f32 setback { 0.16f };
    // Where the lost ground goes: 0 = shared round the bed, 1 = all on
    // the back, the scarp's faces staying flush.
    f32 scarpBias { 0.7f };
    // How far a bed may jut over the scarp, as a share of its thickness.
    f32 overhang { 0.2f };
    // The chance a bed is split in two along a joint, one half dropped.
    f32 splitChance { 0.35f };
    f32 jointJitterDeg { 9.0f }; // each joint's turn off its family
    f32 jointLeanDeg { 7.0f };   // and its lean off the bed's normal
    i32 corners { 2 };           // oblique joints across a bed's corners
    // Weathering: this many corners struck off each block, each to this
    // share of the block's size. Few and shallow keeps the arrises of an
    // outcrop; many and deep rounds a boulder.
    i32 wearCuts { 4 };
    f32 wear { 0.22f };
    // The hull: this many facets round the rock, leaning in toward its
    // top, tangent to a dome of the rock's radius and height scaled by
    // `hullTightness` (below 1 the hull bites deeper and the beds show
    // less; 0 facets = the bare stack).
    i32 hullFacets { 7 };
    f32 hullTightness { 1.0f };
};

// The four shapes the base game draws from. A shape is only a set of
// ranges (baseType) — the generator has one code path.
enum class RockShape : u8 { Outcrop, Slab, Boulder, Pebble, Count };

// A TYPE of rock: the ranges a seed draws one rock's parameters from.
struct RockType {
    f32 radiusMin { 4.5f }, radiusMax { 5.5f };
    f32 elongationMin { 1.1f }, elongationMax { 1.5f };
    f32 heightMin { 4.5f }, heightMax { 7.5f };
    f32 rootDepth { 5.0f };
    f32 dipMin { 14.0f }, dipMax { 30.0f };
    i32 bedsMin { 3 }, bedsMax { 5 };
    f32 bedVariation { 0.65f };
    f32 setbackMin { 0.03f }, setbackMax { 0.12f };
    f32 scarpBias { 0.7f };
    f32 overhang { 0.25f };
    f32 splitChance { 0.4f };
    f32 jointJitterDeg { 9.0f };
    f32 jointLeanDeg { 7.0f };
    i32 corners { 2 };
    i32 wearCutsMin { 3 }, wearCutsMax { 5 };
    f32 wearMin { 0.15f }, wearMax { 0.25f };
    i32 hullFacetsMin { 6 }, hullFacetsMax { 9 };
    f32 hullTightnessMin { 0.9f }, hullTightnessMax { 1.05f };
};

RockType baseType(RockShape shape);
const char* shapeName(RockShape shape);

// One rock of a type: every draw comes from the seed.
RockParams paramsFor(const RockType& type, u32 seed);

// The mesh at one level of detail: 2 = near, 1 = mid, 0 = far. The beds
// are the same at every level; the splits, the weathering and the oblique
// joints go as the level drops. Vertex colour is a near-white tint per
// block and the uv is zero: the caller stamps its own material flags.
render::MeshData bakeRock(const RockParams& params, u32 detail = 2);

// What a mesh occupies around its origin: the widest plan radius, the
// height above the ground and the depth below it.
struct RockBounds {
    f32 radius { 0.0f };
    f32 height { 0.0f };
    f32 depth { 0.0f };
};
RockBounds boundsOf(const render::MeshData& mesh);

} // namespace rock
