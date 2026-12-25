#include "engine/rock/CliffFracture.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"

namespace rock {

namespace {

using core::hashU32;
using core::roll01;
using namespace solid;

// The core that closes the block behind its stones lies this much deeper
// than the deepest of them, and as much under the top.
constexpr f32 kCoreGap = 0.04f;
// Two stones overlap by this much: no crack of light between them.
constexpr f32 kBite = 0.01f;
constexpr f32 kLeastStone = 0.25f; // m: a thinner one is not made
constexpr u32 kMostCuts = 64;      // along one axis of a block

// The planes that part a row of stones: about `spacing` apart, never less
// than about half of it, each a pure function of its number.
f32 cutAt(i32 index, f32 spacing, u32 hash) {
    const f32 off =
        roll01(hashU32(hash ^ (static_cast<u32>(index) * 0x9e3779b9u)), 0);
    return (static_cast<f32>(index) + 0.55f * off) * spacing;
}

struct Span {
    f32 lo { 1.0e30f };
    f32 hi { -1.0e30f };
};

Span spanOf(const Solid& solid, const Vec3& axis) {
    Span span;
    for (const Face& face : solid.faces) {
        for (const Vec3& p : face.ring) {
            const f32 at = glm::dot(axis, p);
            span.lo = glm::min(span.lo, at);
            span.hi = glm::max(span.hi, at);
        }
    }
    return span;
}

bool inside(const Solid& solid, const Vec3& p) {
    return std::all_of(solid.faces.begin(), solid.faces.end(),
                       [&](const Face& face) {
                           return face.ring.empty() ||
                                  glm::dot(face.normal,
                                           p - face.ring.front()) <= 1.0e-3f;
                       });
}

// How a run of parallel cuts parts a solid.
struct Cuts {
    Vec3 axis;  // across the cuts
    Vec3 along; // the way they lean, by up to `tilt` rise over run
    f32 tilt { 0.0f };
    f32 spacing { 1.0f };
    f32 origin { 0.0f };
    u32 hash { 0 };    // where they are
    f32 absent { 0.0f }; // the share of them that is healed
    u32 healed { 0 };  // ...and which: a hash of its own
};

// Calls visit(piece, index) for each piece of `whole` between two cuts.
template <class Visit>
void slice(const Solid& whole, const Cuts& cuts, Visit&& visit) {
    const Span span = spanOf(whole, cuts.axis);
    if (span.hi <= span.lo) {
        return;
    }
    const i32 first = static_cast<i32>(std::floor((span.lo + cuts.origin) /
                                                  cuts.spacing)) -
                      1;
    const i32 last =
        glm::min(static_cast<i32>(std::ceil((span.hi + cuts.origin) /
                                            cuts.spacing)) +
                     1,
                 first + static_cast<i32>(kMostCuts));
    const Span lean = spanOf(whole, cuts.along);
    const auto plane = [&](i32 index) {
        const f32 turn =
            cuts.tilt *
            (2.0f * roll01(hashU32(cuts.hash ^ static_cast<u32>(index)), 7) -
             1.0f);
        const Vec3 n = glm::normalize(cuts.axis + cuts.along * turn);
        // Through the cut, half way along the solid.
        const Vec3 on =
            cuts.axis * (cutAt(index, cuts.spacing, cuts.hash) - cuts.origin) +
            cuts.along * (0.5f * (lean.lo + lean.hi));
        return Plane { n, glm::dot(n, on) };
    };
    // The outermost two are always there: the pieces cover the solid.
    vector<i32> there { first };
    for (i32 k = first + 1; k < last; ++k) {
        if (roll01(hashU32(cuts.healed ^ (static_cast<u32>(k) * 0x51ed270bu)),
                   5) >= cuts.absent) {
            there.push_back(k);
        }
    }
    there.push_back(last);
    for (size_t k = 0; k + 1 < there.size(); ++k) {
        const Plane under = plane(there[k]);
        const Plane over = plane(there[k + 1]);
        Solid piece = whole;
        clip(piece, { -under.n, -(under.d - kBite) }, FaceKind::Side, true);
        clip(piece, { over.n, over.d + kBite }, FaceKind::Side, true);
        if (piece.faces.size() >= 4) {
            visit(std::move(piece), there[k]);
        }
    }
}

// Strikes a corner or two off a stone's front, each its own way.
void breakCorners(Solid& stone, const Vec3& toward, const Vec3& side,
                  const Vec3& up, f32 most, u32 hash) {
    const u32 count = static_cast<u32>(roll01(hash, 10) * 3.0f);
    for (u32 k = 0; k < count; ++k) {
        const u32 h = hashU32(hash ^ (0x632be5abu * (k + 1u)));
        const Vec3 n = glm::normalize(
            toward * (0.5f + 0.7f * roll01(h, 0)) +
            side * (roll01(h, 1) < 0.5f ? -1.0f : 1.0f) *
                (0.3f + 0.9f * roll01(h, 2)) +
            up * (roll01(h, 3) < 0.55f ? 1.0f : -1.0f) *
                (0.2f + 0.8f * roll01(h, 4)));
        const Span span = spanOf(stone, n);
        clip(stone,
             { n, span.hi - glm::min(most, 0.22f * (span.hi - span.lo)) *
                                (0.35f + 0.65f * roll01(h, 5)) },
             FaceKind::Cut, true);
    }
}

} // namespace

vector<Solid> fractureBlock(const Solid& block, const CliffFracture& params,
                            u32 seed, u32 hash, const Vec3& toward,
                            f32 bedOrigin, bool scalesOnly) {
    const Vec3 up { 0.0f, 1.0f, 0.0f };
    const Vec3 across = glm::cross(up, toward);
    const f32 depth = glm::clamp(params.depth, 0.0f, 3.0f);
    if (depth <= 0.0f || glm::length(across) < 0.2f) {
        return { block };
    }
    const Vec3 side = glm::normalize(across);
    const Vec3 face = glm::normalize(glm::cross(side, up));
    const f32 bed = glm::max(params.bed, 0.4f);
    const f32 width = glm::max(params.width, 0.5f);

    // The faces that go back: every one but the top, the underside and what
    // was cut off inside the hill.
    vector<Plane> shown;
    vector<Plane> tops;
    vector<Plane> joints; // these stay where they are
    for (const Face& f : block.faces) {
        if (f.kind == FaceKind::Bottom || f.kind == FaceKind::Bevel ||
            f.ring.size() < 3) {
            continue;
        }
        const Plane plane { f.normal, glm::dot(f.normal, f.ring.front()) };
        if (f.kind == FaceKind::Joint) {
            joints.push_back(plane);
            continue;
        }
        // Any face a foot can rest on is a top: what stands on the block
        // stands on its unbroken form.
        (f.kind == FaceKind::Top || f.normal.y > 0.7f ? tops : shown)
            .push_back(plane);
    }
    vector<Solid> stones;
    const u32 bedSeed = hashU32(seed ^ 0x3b8e4d1fu);
    const auto carveStone = [&](Solid&& stone, u32 h, f32 back) {
        const Solid before = stone;
        const Span wide = spanOf(before, side);
        bool any = false;
        bool front = true; // it shows on no side of the block
        const f32 turn = params.turn * (2.0f * roll01(h, 2) - 1.0f);
        const f32 nod = params.turn * (2.0f * roll01(h, 3) - 1.0f);
        for (const Plane& plane : shown) {
            const Span flat = spanOf(before, plane.n);
            if (flat.hi < plane.d - 1.0e-3f) {
                continue;
            }
            any = true;
            front = front && glm::dot(plane.n, toward) > 0.6f;
            clip(stone, { plane.n, plane.d - back }, FaceKind::Cut, true);
            // Turned a little: no two stones share a face. Never out of the
            // block, and no deeper than its core.
            const Vec3 n = glm::normalize(plane.n + side * turn + up * nod);
            const f32 lost =
                glm::min(0.5f * std::abs(turn) * (wide.hi - wide.lo),
                         glm::max(depth - back, 0.0f));
            clip(stone,
                 { n, spanOf(before, n).hi - (flat.hi - plane.d) - back - lost },
                 FaceKind::Cut, true);
        }
        if (!any || stone.faces.size() < 4) {
            return;
        }
        if (front) {
            // Behind its face it runs to the core and no further: the rest
            // would be shaded for nothing.
            f32 nearest = 1.0e30f;
            for (const Face& f : stone.faces) {
                if (glm::dot(f.normal, toward) < 0.5f) {
                    continue;
                }
                for (const Vec3& p : f.ring) {
                    nearest = glm::min(nearest, glm::dot(toward, p));
                }
            }
            if (nearest < 1.0e29f) {
                clip(stone,
                     { -toward, -(nearest - (depth - back) - 4.0f * kCoreGap) },
                     FaceKind::Bottom, true);
            }
        }
        breakCorners(stone, toward, side, up, 0.8f * depth,
                     hashU32(h ^ 0x9d2c5681u));
        // A stone of the crest is chipped along it as well.
        const bool crest =
            std::any_of(tops.begin(), tops.end(), [&](const Plane& top) {
                return spanOf(before, top.n).hi > top.d - 0.05f;
            });
        if (crest) {
            const u32 chip = hashU32(h ^ 0x5be0cd19u);
            const Vec3 n = glm::normalize(
                up * (0.5f + 0.5f * roll01(chip, 0)) +
                toward * (0.3f + 0.7f * roll01(chip, 1)) +
                side * (1.6f * (roll01(chip, 2) - 0.5f)));
            const Span span = spanOf(stone, n);
            clip(stone,
                 { n, span.hi - glm::min(0.7f * depth,
                                         0.2f * (span.hi - span.lo)) *
                                    roll01(chip, 3) },
                 FaceKind::Cut, true);
        }
        f32 least = 1.0e30f;
        for (const Vec3& axis : { side, up }) {
            const Span span = spanOf(stone, axis);
            least = glm::min(least, span.hi - span.lo);
        }
        if (least < kLeastStone) {
            return;
        }
        const f32 bevel = glm::min(params.bevel, 0.12f * least);
        bevelEdges(stone, toward, up, bevel, 1.3f * bevel);
        weldSolid(stone);
        if (!isClosedEnough(stone)) {
            return;
        }
        stone.tint = block.tint * (0.93f + 0.10f * roll01(h, 4));
        // Soil lies on the block's own top, not on the steps between stones.
        stone.bare = !crest;
        stones.push_back(std::move(stone));
    };
    // First the SCALES: tall, narrow, parted by joints that run up the face
    // and lean a little one way or the other; now and then a break crosses
    // one. Each has its own way to be: whole, split up its length, bedded,
    // or shattered.
    slice(block,
          { .axis = side, .along = up, .tilt = 0.16f, .spacing = width,
            .origin = width * roll01(hash, 40), .hash = hashU32(hash ^ 0x1f3du),
            .absent = 0.3f, .healed = hash },
          [&](Solid&& column, i32 columnIndex) {
        const u32 columnHash =
            hashU32(hash ^ (static_cast<u32>(columnIndex) * 0x2c1b3c6du));
        // A scale stands off its neighbours over all its height.
        const f32 stand = 0.45f * depth * roll01(columnHash, 1);
        const f32 length = width * (2.6f + 2.4f * roll01(columnHash, 2));
        slice(column,
              { .axis = up, .along = side, .tilt = 0.5f, .spacing = length,
                .origin = bedOrigin + length * roll01(columnHash, 41),
                .hash = columnHash, .absent = 0.25f, .healed = columnHash },
              [&](Solid&& piece, i32 pieceIndex) {
            const u32 own = hashU32(
                columnHash ^ (static_cast<u32>(pieceIndex) * 0x297a2d39u));
            const f32 rest = 1.0f - params.massive;
            const f32 kind = roll01(own, 0);
            const bool massive = kind < params.massive;
            const bool shattered = kind > 1.0f - 0.15f * rest;
            const bool bedded = !shattered && kind > 1.0f - 0.4f * rest;
            const f32 step = stand + 0.2f * depth * roll01(own, 1);
            if (scalesOnly) {
                carveStone(std::move(piece), own,
                           glm::min(step + 0.1f * depth, depth));
                return;
            }
            slice(piece,
                  { .axis = up, .along = side, .tilt = 0.06f, .spacing = bed,
                    .origin = bedOrigin, .hash = bedSeed,
                    .absent = shattered ? 0.25f : bedded ? 0.45f : 0.97f,
                    .healed = own },
                  [&](Solid&& slab, i32 bedIndex) {
                const u32 bedHash = hashU32(
                    bedSeed ^ (static_cast<u32>(bedIndex) * 0x85ebca6bu));
                // One bed in a few is soft, and lies in a hollow.
                const f32 soft = roll01(bedHash, 1);
                const f32 bedBack =
                    step + (bedded || shattered
                                ? depth * (soft > 0.75f ? 0.3f : 0.12f * soft)
                                : 0.0f);
                const u32 rowHash = hashU32(own ^ bedHash);
                const f32 joint = width * (shattered ? 0.3f : 0.45f);
                slice(slab,
                      { .axis = side, .along = up,
                        .tilt = shattered ? 0.4f : 0.1f, .spacing = joint,
                        .origin = joint * roll01(rowHash, 3), .hash = rowHash,
                        .absent = massive ? 0.9f : shattered ? 0.2f : 0.5f,
                        .healed = rowHash },
                      [&](Solid&& row, i32 rowIndex) {
                    const u32 jointHash = hashU32(
                        rowHash ^ (static_cast<u32>(rowIndex) * 0xc2b2ae35u));
                    const f32 thick = glm::max(1.3f * width, 2.0f * depth);
                    slice(row,
                          { .axis = face, .along = side, .tilt = 0.1f,
                            .spacing = thick, .origin = -spanOf(row, face).hi,
                            .hash = jointHash, .healed = jointHash },
                          [&](Solid&& stone, i32 layer) {
                        const u32 h = hashU32(
                            jointHash ^ (static_cast<u32>(layer) * 0x27d4eb2fu));
                        // Most stones lie close to their scale's face; a few
                        // have fallen out.
                        const f32 fall = roll01(h, 1);
                        carveStone(std::move(stone), h,
                                   glm::min(bedBack +
                                                depth * (fall > 0.95f
                                                             ? 0.4f
                                                             : 0.2f * fall),
                                            depth));
                    });
                });
            });
        });
    });
    // The core comes last: drawn after the stones that hide it, it costs
    // nothing but where it shows.
    {
        Solid core = block;
        for (const Plane& plane : shown) {
            clip(core, { plane.n, plane.d - depth - kCoreGap }, FaceKind::Side,
                 true);
        }
        for (const Plane& plane : joints) {
            clip(core, { plane.n, plane.d - kCoreGap }, FaceKind::Side, true);
        }
        for (const Plane& plane : tops) {
            clip(core, { plane.n, plane.d - kCoreGap }, FaceKind::Top, true);
        }
        weldSolid(core);
        if (isClosedEnough(core)) {
            core.tint = 0.85f * block.tint;
            stones.push_back(std::move(core));
        }
    }
    // What a neighbour hides is not kept, nor a stone's back.
    vector<array<Vec3, 2>> boxes;
    boxes.reserve(stones.size());
    for (const Solid& stone : stones) {
        array<Vec3, 2> box { Vec3 { 1.0e30f }, Vec3 { -1.0e30f } };
        for (const Face& f : stone.faces) {
            for (const Vec3& p : f.ring) {
                box[0] = glm::min(box[0], p);
                box[1] = glm::max(box[1], p);
            }
        }
        boxes.push_back(box);
    }
    vector<vector<u8>> hidden(stones.size());
    for (size_t i = 0; i < stones.size(); ++i) {
        hidden[i].assign(stones[i].faces.size(), 0);
        for (size_t f = 0; f < stones[i].faces.size(); ++f) {
            const Face& one = stones[i].faces[f];
            if (one.kind == FaceKind::Bottom && i + 1 < stones.size()) {
                hidden[i][f] = 1;
                continue;
            }
            Vec3 lo { 1.0e30f };
            Vec3 hi { -1.0e30f };
            for (const Vec3& p : one.ring) {
                lo = glm::min(lo, p);
                hi = glm::max(hi, p);
            }
            for (size_t j = 0; j < stones.size() && hidden[i][f] == 0; ++j) {
                if (j == i ||
                    glm::any(glm::lessThan(lo, boxes[j][0] - 1.0e-3f)) ||
                    glm::any(glm::greaterThan(hi, boxes[j][1] + 1.0e-3f))) {
                    continue;
                }
                hidden[i][f] = std::all_of(one.ring.begin(), one.ring.end(),
                                           [&](const Vec3& p) {
                                               return inside(stones[j], p);
                                           })
                                   ? 1
                                   : 0;
            }
        }
    }
    for (size_t i = 0; i < stones.size(); ++i) {
        size_t kept = 0;
        for (size_t f = 0; f < stones[i].faces.size(); ++f) {
            if (hidden[i][f] == 0) {
                if (kept != f) {
                    stones[i].faces[kept] = std::move(stones[i].faces[f]);
                }
                ++kept;
            }
        }
        stones[i].faces.resize(kept);
    }
    return stones;
}

} // namespace rock
