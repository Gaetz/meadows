#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

// The carve plan (docs/DUNGEON-GEN.md §8): the ONE geometric truth of a
// dungeon, between the space graph that decides what goes where and the
// two things that consume it — the density field (mesh, nav, shading) and
// the built backend that dresses the same volumes with masonry pieces.
// A plan is an ordered list of shapes:
//   - CARVE shapes open air in the rock. Each may carry a floor plane: the
//     shape only opens air ABOVE it, so the floor is exact and flat however
//     the walls are noised. Two shapes sharing a floor height meet without
//     a lip — the property the nav step limit rests on.
//   - SOLID shapes put rock back (a pillar, a bridge deck, a ledge). Each
//     may carry a top plane: the solid only exists BELOW it, which makes
//     its top an exact walkable surface.
// Solids are applied after every carve, so a deck always spans its void
// and no carve can reopen air inside one.

namespace dungeon {

enum class ShapeKind : u8 {
    Ellipsoid, // centre `a`, radii `radii`
    Capsule,   // segment `a` -> `b`, radius `radii.x`
    Box,       // centre `a`, half extents `radii`, corner radius `round`
};

struct Shape {
    ShapeKind kind { ShapeKind::Ellipsoid };
    bool solid { false };
    bool hasPlane { false };
    // Carve capsules only: the shape also closes any air under its floor
    // plane across its own XZ strip. A sloped floor needs it — a flat
    // neighbour's end cap otherwise burrows a pocket under the rising
    // floor, leaving a knee-high step at its foot.
    bool cutsBelow { false };
    Vec3 a { 0.0f };
    Vec3 b { 0.0f };
    Vec3 radii { 1.0f };
    f32 round { 0.0f };
    // The plane's height at `a` and at `b`; in between it follows the
    // horizontal projection on the segment (a capsule), elsewhere planeA.
    f32 planeA { 0.0f };
    f32 planeB { 0.0f };
    // Surface noise, in meters either way, and its two caps: `expand` is
    // how far the noise may push the surface OUT of the shape, `intrude`
    // how far in. A void next to a tunnel caps its expansion; a room that
    // must stay passable caps the intrusion.
    f32 noise { 0.0f };
    f32 expand { 1e9f };
    f32 intrude { 1e9f };
    // Solids only: the shape stops at the vertical plane through
    // `clipPoint`, on the side `clipNormal` (horizontal, unit) points to.
    // A flat landing clipped where a sloped span takes over hands the deck
    // on without the landing's end overhanging the slope.
    bool clipped { false };
    Vec3 clipPoint { 0.0f };
    Vec3 clipNormal { 0.0f };
};

struct CarvePlan {
    u32 seed { 1337 };
    f32 noiseWavelength { 7.0f }; // meters per noise cell
    vector<Shape> shapes;
};

// Builders. Floors and tops are optional: the *Open variants carry no plane.
Shape carveEllipsoid(const Vec3& centre, const Vec3& radii, f32 floorY,
                     f32 noise);
Shape carveCapsule(const Vec3& a, const Vec3& b, f32 radius, f32 floorA,
                   f32 floorB, f32 noise);
Shape carveCapsuleOpen(const Vec3& a, const Vec3& b, f32 radius, f32 noise);
Shape carveBox(const Vec3& centre, const Vec3& halfExtents, f32 round,
               f32 floorY, f32 noise);
// A beam whose top runs from topA at `a` to topB at `b`: a bridge deck, a
// ledge, a ramp across a void.
Shape solidBeam(const Vec3& a, const Vec3& b, f32 radius, f32 topA, f32 topB,
                f32 noise);
Shape solidCapsule(const Vec3& a, const Vec3& b, f32 radius, f32 noise);
Shape solidEllipsoid(const Vec3& centre, const Vec3& radii, f32 noise);
// A block whose top is the exact plane y = centre.y + halfExtents.y.
Shape solidBox(const Vec3& centre, const Vec3& halfExtents, f32 round,
               f32 noise);

// Signed distance to the bare shape (no noise, no plane): negative inside.
// A lower bound of the true distance everywhere — the field's sphere
// tracers rely on it.
f32 shapeDistance(const Shape& shape, const Vec3& p);

// The plane's height above/below point p.
f32 shapePlane(const Shape& shape, const Vec3& p);

// Axis-aligned bounds of the bare shape.
void shapeBounds(const Shape& shape, Vec3& min, Vec3& max);

} // namespace dungeon
