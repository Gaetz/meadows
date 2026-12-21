#include "engine/dungeon/CarvePlan.hpp"

#include <algorithm>

namespace dungeon {

namespace {

// Approximate ellipsoid signed distance: exact along the axes, slightly
// conservative elsewhere — a lower bound, which is what carving needs.
f32 sdEllipsoid(const Vec3& p, const Vec3& centre, const Vec3& radii) {
    const Vec3 q = (p - centre) / radii;
    const f32 k0 = glm::length(q);
    if (k0 <= 0.0001f) {
        return -glm::min(radii.x, glm::min(radii.y, radii.z));
    }
    const f32 k1 = glm::length(q / radii);
    return k0 * (k0 - 1.0f) / k1;
}

f32 sdCapsule(const Vec3& p, const Vec3& a, const Vec3& b, f32 radius) {
    const Vec3 pa = p - a;
    const Vec3 ba = b - a;
    const f32 len2 = glm::dot(ba, ba);
    const f32 h =
        len2 > 1e-8f ? glm::clamp(glm::dot(pa, ba) / len2, 0.0f, 1.0f) : 0.0f;
    return glm::length(pa - ba * h) - radius;
}

f32 sdRoundBox(const Vec3& p, const Vec3& centre, const Vec3& half,
               f32 round) {
    const Vec3 q = glm::abs(p - centre) - (half - Vec3 { round });
    return glm::length(glm::max(q, Vec3 { 0.0f })) +
           glm::min(glm::max(q.x, glm::max(q.y, q.z)), 0.0f) - round;
}

Shape make(ShapeKind kind, bool solid) {
    Shape s;
    s.kind = kind;
    s.solid = solid;
    return s;
}

} // namespace

Shape carveEllipsoid(const Vec3& centre, const Vec3& radii, f32 floorY,
                     f32 noise) {
    Shape s = make(ShapeKind::Ellipsoid, false);
    s.a = centre;
    s.radii = radii;
    s.hasPlane = true;
    s.planeA = s.planeB = floorY;
    s.noise = noise;
    return s;
}

Shape carveCapsule(const Vec3& a, const Vec3& b, f32 radius, f32 floorA,
                   f32 floorB, f32 noise) {
    Shape s = carveCapsuleOpen(a, b, radius, noise);
    s.hasPlane = true;
    s.planeA = floorA;
    s.planeB = floorB;
    return s;
}

Shape carveCapsuleOpen(const Vec3& a, const Vec3& b, f32 radius, f32 noise) {
    Shape s = make(ShapeKind::Capsule, false);
    s.a = a;
    s.b = b;
    s.radii = Vec3 { radius };
    s.noise = noise;
    return s;
}

Shape carveBox(const Vec3& centre, const Vec3& halfExtents, f32 round,
               f32 floorY, f32 noise) {
    Shape s = make(ShapeKind::Box, false);
    s.a = centre;
    s.radii = halfExtents;
    s.round = std::min(
        round, std::min(halfExtents.x, std::min(halfExtents.y, halfExtents.z)));
    s.hasPlane = true;
    s.planeA = s.planeB = floorY;
    s.noise = noise;
    return s;
}

Shape solidBeam(const Vec3& a, const Vec3& b, f32 radius, f32 topA, f32 topB,
                f32 noise) {
    Shape s = solidCapsule(a, b, radius, noise);
    s.hasPlane = true;
    s.planeA = topA;
    s.planeB = topB;
    return s;
}

Shape solidCapsule(const Vec3& a, const Vec3& b, f32 radius, f32 noise) {
    Shape s = make(ShapeKind::Capsule, true);
    s.a = a;
    s.b = b;
    s.radii = Vec3 { radius };
    s.noise = noise;
    return s;
}

Shape solidEllipsoid(const Vec3& centre, const Vec3& radii, f32 noise) {
    Shape s = make(ShapeKind::Ellipsoid, true);
    s.a = centre;
    s.radii = radii;
    s.noise = noise;
    return s;
}

Shape solidBox(const Vec3& centre, const Vec3& halfExtents, f32 round,
               f32 noise) {
    Shape s = make(ShapeKind::Box, true);
    s.a = centre;
    s.radii = halfExtents;
    s.round = std::min(
        round, std::min(halfExtents.x, std::min(halfExtents.y, halfExtents.z)));
    s.hasPlane = true;
    s.planeA = s.planeB = centre.y + halfExtents.y;
    s.noise = noise;
    return s;
}

f32 shapeDistance(const Shape& shape, const Vec3& p) {
    switch (shape.kind) {
    case ShapeKind::Ellipsoid:
        return sdEllipsoid(p, shape.a, shape.radii);
    case ShapeKind::Capsule:
        return sdCapsule(p, shape.a, shape.b, shape.radii.x);
    case ShapeKind::Box:
        return sdRoundBox(p, shape.a, shape.radii, shape.round);
    }
    return 1e9f;
}

f32 shapePlane(const Shape& shape, const Vec3& p) {
    if (shape.kind != ShapeKind::Capsule || shape.planeA == shape.planeB) {
        return shape.planeA;
    }
    // Progress from the HORIZONTAL projection: projecting on an inclined
    // axis skews a sloped plane near its ends.
    const Vec3 ba = shape.b - shape.a;
    const f32 flatLen2 = ba.x * ba.x + ba.z * ba.z;
    const f32 t =
        flatLen2 > 0.001f
            ? glm::clamp(((p.x - shape.a.x) * ba.x + (p.z - shape.a.z) * ba.z) /
                             flatLen2,
                         0.0f, 1.0f)
            : glm::clamp(glm::dot(p - shape.a, ba) / glm::dot(ba, ba), 0.0f,
                         1.0f);
    return shape.planeA + (shape.planeB - shape.planeA) * t;
}

void shapeBounds(const Shape& shape, Vec3& min, Vec3& max) {
    if (shape.kind == ShapeKind::Capsule) {
        const Vec3 r { shape.radii.x };
        min = glm::min(shape.a, shape.b) - r;
        max = glm::max(shape.a, shape.b) + r;
        return;
    }
    min = shape.a - shape.radii;
    max = shape.a + shape.radii;
}

} // namespace dungeon
