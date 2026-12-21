#include "engine/dungeon/DensityField.hpp"

#include <algorithm>
#include <cmath>

#include "engine/terrain/Noise.hpp"

namespace dungeon {

namespace {

// How far a shape's noise can really move its surface, either way.
f32 noiseReach(const Shape& shape) {
    return std::min(shape.noise, std::max(shape.expand, shape.intrude));
}

} // namespace

DensityField::DensityField(CarvePlan plan) : carvePlan(std::move(plan)) {
    const vector<Shape>& shapes = carvePlan.shapes;
    minBounds = Vec3 { 1e9f };
    maxBounds = Vec3 { -1e9f };
    for (const Shape& shape : shapes) {
        maxNoise = std::max(maxNoise, noiseReach(shape));
    }
    for (const Shape& shape : shapes) {
        if (shape.solid) {
            continue; // solids live inside what the carves opened
        }
        Vec3 lo;
        Vec3 hi;
        shapeBounds(shape, lo, hi);
        minBounds = glm::min(minBounds, lo);
        maxBounds = glm::max(maxBounds, hi);
    }
    if (minBounds.x > maxBounds.x) {
        minBounds = maxBounds = Vec3 { 0.0f };
        return;
    }
    const Vec3 pad { maxNoise + 2.0f };
    minBounds -= pad;
    maxBounds += pad;

    // The grid covers the bounds and kReach of rock round them, so a point
    // outside it is at least kReach from every surface; a cell lists every
    // shape whose surface can come within kReach of any of its points.
    // Carves first, then solids, each in plan order: the evaluation order
    // is the plan's.
    grid.origin = minBounds - Vec3 { kReach };
    const Vec3 extent = maxBounds - minBounds + Vec3 { 2.0f * kReach };
    grid.nx = std::max(1, static_cast<i32>(std::ceil(extent.x / grid.cell)));
    grid.ny = std::max(1, static_cast<i32>(std::ceil(extent.y / grid.cell)));
    grid.nz = std::max(1, static_cast<i32>(std::ceil(extent.z / grid.cell)));
    const size_t cells = static_cast<size_t>(grid.nx) * grid.ny * grid.nz;

    struct Span {
        i32 x0, x1, y0, y1, z0, z1;
    };
    vector<Span> spans(shapes.size());
    vector<u32> counts(cells, 0);
    const auto cellOf = [&](f32 v, f32 origin, i32 n) {
        return std::clamp(static_cast<i32>(std::floor((v - origin) / grid.cell)),
                          0, n - 1);
    };
    for (size_t s = 0; s < shapes.size(); ++s) {
        Vec3 lo;
        Vec3 hi;
        shapeBounds(shapes[s], lo, hi);
        // A sloped floor's under-cut reaches one radius below the shape.
        const f32 reach = kReach + noiseReach(shapes[s]) +
                          (shapes[s].cutsBelow ? shapes[s].radii.x : 0.0f);
        lo -= Vec3 { reach };
        hi += Vec3 { reach };
        Span& span = spans[s];
        span = { cellOf(lo.x, grid.origin.x, grid.nx),
                 cellOf(hi.x, grid.origin.x, grid.nx),
                 cellOf(lo.y, grid.origin.y, grid.ny),
                 cellOf(hi.y, grid.origin.y, grid.ny),
                 cellOf(lo.z, grid.origin.z, grid.nz),
                 cellOf(hi.z, grid.origin.z, grid.nz) };
        for (i32 z = span.z0; z <= span.z1; ++z) {
            for (i32 y = span.y0; y <= span.y1; ++y) {
                for (i32 x = span.x0; x <= span.x1; ++x) {
                    ++counts[(static_cast<size_t>(z) * grid.ny + y) * grid.nx +
                             x];
                }
            }
        }
    }
    grid.first.resize(cells + 1);
    grid.first[0] = 0;
    for (size_t c = 0; c < cells; ++c) {
        grid.first[c + 1] = grid.first[c] + counts[c];
    }
    grid.shapes.resize(grid.first[cells]);
    vector<u32> cursor(grid.first.begin(), grid.first.end() - 1);
    for (const bool solids : { false, true }) {
        for (size_t s = 0; s < shapes.size(); ++s) {
            if (shapes[s].solid != solids) {
                continue;
            }
            const Span& span = spans[s];
            for (i32 z = span.z0; z <= span.z1; ++z) {
                for (i32 y = span.y0; y <= span.y1; ++y) {
                    for (i32 x = span.x0; x <= span.x1; ++x) {
                        const size_t c =
                            (static_cast<size_t>(z) * grid.ny + y) * grid.nx +
                            x;
                        grid.shapes[cursor[c]++] = static_cast<u32>(s);
                    }
                }
            }
        }
    }
}

f32 DensityField::sample(const Vec3& p) const {
    if (grid.first.empty()) {
        return kReach;
    }
    const Vec3 local = (p - grid.origin) * (1.0f / grid.cell);
    if (local.x < 0.0f || local.y < 0.0f || local.z < 0.0f) {
        return kReach;
    }
    const i32 cx = static_cast<i32>(local.x);
    const i32 cy = static_cast<i32>(local.y);
    const i32 cz = static_cast<i32>(local.z);
    if (cx >= grid.nx || cy >= grid.ny || cz >= grid.nz) {
        return kReach;
    }
    const size_t c = (static_cast<size_t>(cz) * grid.ny + cy) * grid.nx + cx;
    const u32 begin = grid.first[c];
    const u32 end = grid.first[c + 1];
    if (begin == end) {
        return kReach;
    }
    const vector<Shape>& shapes = carvePlan.shapes;

    // Bare distances first: deep rock needs neither noise nor planes.
    f32 raw = kReach;
    for (u32 i = begin; i < end; ++i) {
        const Shape& shape = shapes[grid.shapes[i]];
        if (!shape.solid) {
            raw = std::min(raw, shapeDistance(shape, p));
        }
    }
    if (raw > maxNoise + 1.0f) {
        return raw; // sound: bare carves lower-bound the final value
    }

    const f32 n = (render::noise::fbm3(carvePlan.seed,
                                       p * (1.0f / carvePlan.noiseWavelength),
                                       1.0f, 3, 2.0f, 0.5f) -
                   0.5f) *
                  2.0f;
    const auto noised = [n](const Shape& shape) {
        return std::clamp(n * shape.noise, -shape.expand, shape.intrude);
    };

    f32 d = kReach;
    for (u32 i = begin; i < end; ++i) {
        const Shape& shape = shapes[grid.shapes[i]];
        if (shape.solid) {
            continue;
        }
        f32 carve = shapeDistance(shape, p) + noised(shape);
        if (shape.hasPlane) {
            carve = std::max(carve, shapePlane(shape, p) - p.y);
        }
        d = std::min(d, carve);
    }
    // Sloped-floor under-cut, after the union so a neighbour cannot reopen
    // air under the rising floor. A SLAB one reach deep, strictly within
    // the segment's XZ span: a half-space would slice flat shelves into
    // the ceiling of any deeper space the strip crosses, and clamping the
    // progress would extend the floor sideways past its ends.
    for (u32 i = begin; i < end; ++i) {
        const Shape& shape = shapes[grid.shapes[i]];
        if (!shape.cutsBelow || shape.solid) {
            continue;
        }
        const Vec3 ba = shape.b - shape.a;
        const f32 flatLen2 = ba.x * ba.x + ba.z * ba.z;
        if (flatLen2 < 0.001f) {
            continue;
        }
        const f32 t =
            ((p.x - shape.a.x) * ba.x + (p.z - shape.a.z) * ba.z) / flatLen2;
        if (t < 0.0f || t > 1.0f) {
            continue;
        }
        const f32 dx = p.x - (shape.a.x + ba.x * t);
        const f32 dz = p.z - (shape.a.z + ba.z * t);
        const f32 reach = shape.radii.x + shape.noise;
        if (dx * dx + dz * dz > reach * reach) {
            continue;
        }
        const f32 floorAt = shape.planeA + (shape.planeB - shape.planeA) * t;
        d = std::max(d, std::min(floorAt - p.y, p.y - (floorAt - reach)));
    }
    for (u32 i = begin; i < end; ++i) {
        const Shape& shape = shapes[grid.shapes[i]];
        if (!shape.solid) {
            continue;
        }
        f32 rock = shapeDistance(shape, p) + noised(shape);
        if (shape.hasPlane) {
            rock = std::max(rock, p.y - shapePlane(shape, p));
        }
        if (shape.clipped) {
            rock = std::max(rock,
                            glm::dot(p - shape.clipPoint, shape.clipNormal));
        }
        d = std::max(d, -rock);
    }
    return d;
}

} // namespace dungeon
