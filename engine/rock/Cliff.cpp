#include "engine/rock/Cliff.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"
#include "engine/rock/CliffFracture.hpp"
#include "engine/rock/Solid.hpp"

namespace rock {

namespace {

using core::hashU32;
using core::roll01;
using namespace solid;

// Neighbouring blocks bite into one another by this much, so no two
// faces lie in one plane and no crack opens between them.
constexpr f32 kOverlap = 0.04f;
constexpr i32 kMaxLevels = 4;
constexpr u32 kMaxSubSamples = 6; // per side of a ground cell, on a wall
// A front never lies back further than this (its normal's upright share):
// on the gentler ground of a crag it would be a slab laid on the slope.
constexpr f32 kMostLean = 0.68f;
// How gradually ground passes from hillside to wall, and from gentle country
// to hillside (1 - normal.y, at large).
constexpr f32 kWallRamp = 0.05f;
constexpr f32 kHillRamp = 0.04f;
// A pillar is parted where its ground leaves one flat front by more than
// this: across the face by a share of its stand-off, up it by a share of its
// own height, for a wall that hollows a little is still one wall.
constexpr f32 kBendAcross = 0.6f;
constexpr f32 kBendUp = 0.16f;
// Steep ground this far apart up a pillar (m) makes two blocks; on a wall a
// bench has to be wider to part it.
constexpr f32 kBandGap = 3.0f;
constexpr f32 kWallBandGap = 10.0f;
// A block that ends under gentle ground rises this far above it, and
// that ground is read this far behind the crest of the block's rock.
constexpr f32 kRimRise = 0.15f;
constexpr f32 kRimProbeNear = 1.5f;
constexpr f32 kRimProbeFar = 4.0f;
// The ground behind counts as a plateau to follow when its normal
// stands this upright; steeper, the block only stops under its highest.
constexpr f32 kRimGentle = 0.8f;
// Ground that must stay open (a path, water): a front stops this far
// short of it, a block's underside this far above it, and a cell is
// split around it this many levels further, down to this width.
constexpr f32 kOpenGap = 0.5f;
constexpr f32 kOpenHeadroom = 3.0f;
constexpr i32 kOpenLevels = 3;
constexpr f32 kOpenSpan = 6.0f;
// A finished block may show this much above a reading of the open
// ground's heart (the lip of the rock a way runs over). One that stands
// higher over it is cut open there: the trench reads the way's run
// from its readings this far around the block, is this much wider than
// the readings it clears, and leaves no piece thinner than the least.
constexpr f32 kOpenLip = 0.8f;
constexpr f32 kTrenchReach = 6.0f;
constexpr f32 kTrenchMargin = 1.0f;
constexpr f32 kTrenchLeast = 1.0f;
// A block STANDS on something. A corner of its underside may jut this
// far past the BLOCK that holds it; one that hangs more than the
// tolerance above it sends the block down to stand there, when that lies
// within the limit. Over the ground no corner may jut: the block goes
// down until all of them are rooted this deep, or its foot would end in
// a straight edge with a shadow under it. Further down than the limit,
// it is an overhang.
constexpr f32 kHangJut = 1.5f;
constexpr f32 kRootDepth = 0.6f;
constexpr f32 kHolds = 1.5f; // m: a block goes this deep under what it holds
constexpr f32 kHangTolerance = 0.3f;
constexpr f32 kHangLimit = 40.0f;
// A block narrower across its face than this, or than this share of
// its height, is a blade: it is not built.
constexpr f32 kBlockMinWidth = 1.5f;
constexpr f32 kBlockSlender = 0.1f;

// One reading of the ground, in bed space.
struct Sample {
    Vec3 p;
    Vec3 n;
    f32 height; // above the local origin
    bool steep;
    bool open; // a path, water: no block may cover it
    bool rim; // gentle enough to be the plateau a face ends under
    f32 wall; // 0 on a hillside .. 1 on a wall
};

// A BUTTRESS: what one pillar of the plan holds, top to bottom. Its
// blocks share one stand-off, one turn, one section and one tint, so
// they read as a single mass with joints across it, not as steps.
struct Mass {
    u32 hash { 0 };
    f32 relief { 0.0f };
    Vec3 lo { 0.0f }; // the pillar's largest cell, in bed space
    Vec3 hi { 0.0f };
    bool crown { false }; // this cell holds the top of the buttress
};

f32 radians(f32 degrees) { return degrees * (core::kTau / 360.0f); }

struct Builder {
    const CliffParams& params;
    f32 cosDip;
    f32 sinDip;
    f32 tilt; // tangent of the fronts' turn
    CliffMesh& out;
    const CliffGround& ground;
    const vector<CliffForm>& forms;

    // The mean facing of the steep ground in a cell and how far that
    // ground spreads along it.
    struct Fit {
        Vec3 n { 0.0f };
        f32 nearest { 0.0f };
        f32 farthest { 0.0f };
        f32 meanHeight { 0.0f };
        f32 tall { 0.0f }; // the steep ground's extent across the beds
        u32 steep { 0 };
        f32 wall { 0.0f }; // the mean of its samples'
    };

    static void spreadAlong(const vector<Sample>& samples, Fit& fit) {
        fit.nearest = 1.0e30f;
        fit.farthest = -1.0e30f;
        for (const Sample& sample : samples) {
            if (!sample.steep) {
                continue;
            }
            const f32 d = glm::dot(fit.n, sample.p);
            fit.nearest = glm::min(fit.nearest, d);
            fit.farthest = glm::max(fit.farthest, d);
        }
    }

    static Fit fitOf(const vector<Sample>& samples) {
        Fit fit;
        Vec3 sum { 0.0f };
        f32 lowest = 1.0e30f;
        f32 highest = -1.0e30f;
        for (const Sample& sample : samples) {
            if (!sample.steep) {
                continue;
            }
            sum += sample.n;
            fit.meanHeight += sample.height;
            fit.wall += sample.wall;
            lowest = glm::min(lowest, sample.p.y);
            highest = glm::max(highest, sample.p.y);
            ++fit.steep;
        }
        if (fit.steep == 0) {
            return fit;
        }
        fit.tall = highest - lowest;
        fit.meanHeight /= static_cast<f32>(fit.steep);
        fit.wall /= static_cast<f32>(fit.steep);
        const f32 length = glm::length(sum);
        fit.n = length > 1.0e-4f ? sum / length : Vec3 { 0.0f, 0.0f, -1.0f };
        spreadAlong(samples, fit);
        return fit;
    }

    // How far the ground bends off one flat front, across the face and up
    // it: the spread of its mean stand-off from one quarter to the next.
    static Vec2 bendsOf(const vector<Sample>& samples, const Fit& fit,
                        const Vec3& lo, const Vec3& extent, i32 along) {
        constexpr i32 kParts = 4;
        const auto spread = [&](i32 axis) {
            f32 sum[kParts] {};
            u32 count[kParts] {};
            for (const Sample& sample : samples) {
                if (!sample.steep) {
                    continue;
                }
                const i32 part = glm::clamp(
                    static_cast<i32>((sample.p[axis] - lo[axis]) /
                                     glm::max(extent[axis], 1.0e-3f) * kParts),
                    0, kParts - 1);
                sum[part] += glm::dot(fit.n, sample.p);
                ++count[part];
            }
            f32 least = 1.0e30f;
            f32 most = -1.0e30f;
            for (i32 k = 0; k < kParts; ++k) {
                if (count[k] >= 2) {
                    const f32 mean = sum[k] / static_cast<f32>(count[k]);
                    least = glm::min(least, mean);
                    most = glm::max(most, mean);
                }
            }
            return most > least ? most - least : 0.0f;
        };
        return { spread(along), spread(1) };
    }

    // The open ground a block of this cell would cover: what lies
    // among its steep ground and nearer than `within` along `n`.
    struct Open {
        f32 nearest { 1.0e30f };
        Vec3 centre { 0.0f };
        bool any { false };
    };

    static Open openIn(const vector<Sample>& samples, const Vec3& n,
                       f32 within) {
        Vec3 lo { 1.0e30f };
        Vec3 hi { -1.0e30f };
        for (const Sample& sample : samples) {
            if (sample.steep) {
                lo = glm::min(lo, sample.p);
                hi = glm::max(hi, sample.p);
            }
        }
        lo.y -= kOpenHeadroom;
        Open open;
        u32 count = 0;
        for (const Sample& sample : samples) {
            const Vec3& p = sample.p;
            if (!sample.open || glm::any(glm::lessThan(p, lo)) ||
                glm::any(glm::greaterThan(p, hi))) {
                continue;
            }
            const f32 d = glm::dot(n, p);
            if (d < within) {
                open.nearest = glm::min(open.nearest, d);
                open.centre += p;
                ++count;
            }
        }
        if (count != 0) {
            open.centre /= static_cast<f32>(count);
            open.any = true;
        }
        return open;
    }

    void build(const Vec3& lo, const Vec3& hi, const vector<Sample>& samples,
               i32 depth, u32 hash, const Mass& mass) {
        const Fit fit = fitOf(samples);
        if (fit.steep < 3) {
            return;
        }
        const Vec3 extent = hi - lo;
        const f32 least = glm::min(extent.x, glm::min(extent.y, extent.z));
        const i32 levels = glm::clamp(params.levels, 0, kMaxLevels);
        // A ledge stays broad: rock lower than half its cell's width is
        // split only where the ground bends.
        const bool low = fit.tall < 0.5f * glm::max(extent.x, extent.z);
        const i32 along =
            std::abs(fit.n.x) < std::abs(fit.n.z) ? 0 : 2;
        // Bent: one flat front would stand much further off some of this
        // ground than off the rest.
        const Vec2 bend = bendsOf(samples, fit, lo, extent, along);
        const bool bentAcross =
            bend.x > glm::max(kBendAcross * mass.relief, 1.5f);
        const bool bentUp =
            bend.y > glm::max(kBendAcross * mass.relief, kBendUp * fit.tall);
        const bool bent = bentAcross || bentUp;
        // Open ground inside the rock itself (a path that crosses the
        // face): the cell is cut at it, so the blocks stand either side.
        // Open ground before the rock only holds the front back (emit).
        const Open open = openIn(samples, fit.n, fit.farthest);
        const bool around = open.any && depth < levels + kOpenLevels &&
                            glm::max(extent[along], extent.y) > kOpenSpan;
        if (!around &&
            (depth >= levels ||
             !(bent || (!low && roll01(hash, 0) < params.splitChance)))) {
            lots.push_back({ lo, hi, samples, fit, least, hash, mass });
            return;
        }
        // A split stands pillars side by side: it cuts along the face, and
        // through the height only where the ground bends that way, or for
        // the odd ledge.
        const bool parted = roll01(hash, 0) < params.splitChance;
        bool cut[3];
        f32 at[3];
        for (i32 a = 0; a < 3; ++a) {
            const u32 k = static_cast<u32>(a);
            if (around) {
                cut[a] = (a == along || a == 1) && extent[a] > kOpenSpan;
                at[a] = glm::clamp(open.centre[a], lo[a] + 0.2f * extent[a],
                                   hi[a] - 0.2f * extent[a]);
                continue;
            }
            cut[a] = a == along ? bentAcross || parted
                     : a == 1   ? bentUp ||
                                    (parted && roll01(hash, 1 + k) <
                                                   params.bedSplitChance)
                                : false;
            at[a] = lo[a] + extent[a] * (0.35f + 0.3f * roll01(hash, 4 + k));
        }
        vector<Sample> inside;
        for (u32 child = 0; child < 8; ++child) {
            bool real = true;
            Vec3 childLo = lo;
            Vec3 childHi = hi;
            for (i32 a = 0; a < 3; ++a) {
                const bool upper = (child >> a & 1u) != 0;
                if (!cut[a]) {
                    real = real && !upper;
                } else if (upper) {
                    childLo[a] = at[a];
                } else {
                    childHi[a] = at[a];
                }
            }
            if (!real) {
                continue;
            }
            inside.clear();
            for (const Sample& sample : samples) {
                bool in = true;
                for (i32 a = 0; a < 3 && in; ++a) {
                    in = !cut[a] ||
                         (sample.p[a] >= at[a]) == ((child >> a & 1u) != 0);
                }
                if (in) {
                    inside.push_back(sample);
                }
            }
            build(childLo, childHi, inside, depth + 1,
                  hashU32(hash ^ (0x9e3779b9u * (child + 1u))), mass);
        }
    }

    // A cell ready to be built: build() only lists them, settle() shapes
    // them once all are known.
    struct Lot {
        Vec3 lo;
        Vec3 hi;
        vector<Sample> samples;
        Fit fit;
        f32 least;
        u32 hash;
        Mass mass;
    };
    vector<Lot> lots;

    // A block as it was carved: its box and its cuts, in order. A form
    // (CliffForm) carves it again.
    struct Cut {
        Plane plane;
        FaceKind kind;
        // Never left out: it holds the block to its ground (the front,
        // the rim under a plateau, the back).
        bool holds { false };
    };
    struct Carved {
        Solid solid; // the block in full
        Solid box;
        vector<Cut> cuts;
        size_t bevelAt { 0 }; // the edges are rounded before this cut
        Vec3 toward { 0.0f };
        f32 arete { 0.0f };
        f32 crown { 0.0f };
        u32 hash { 0 };
        f32 ground { 1.0f }; // normal.y of the ground under it
        f32 front { 0.0f };  // along `toward`
        f32 relief { 0.0f }; // how far that stands off the ground
    };

    // Wears a rib's shoulder (CliffParams::crownWear): the edge between its
    // front and its top is rounded as if about a level axis, by facets that
    // each turn a little their own way.
    void wearCrown(Carved& rib) const {
        constexpr u32 kFacets = 3;
        constexpr f32 kShare = 0.6f; // of the rib's least size, the radius
        constexpr f32 kMost = 12.0f; // m
        const Vec3 up { 0.0f, 1.0f, 0.0f };
        const Vec3 across = glm::cross(up, rib.toward);
        const f32 wear = glm::clamp(params.crownWear, 0.0f, 1.0f);
        const std::optional<Solid> whole =
            wear > 0.0f && glm::length(across) > 0.2f
                ? recarve(rib, {})
                : std::nullopt;
        if (!whole) {
            return;
        }
        const Vec3 side = glm::normalize(across);
        const Vec3 face = glm::normalize(glm::cross(side, up));
        const auto spanOf = [&](const Vec3& axis) {
            Vec2 span { 1.0e30f, -1.0e30f };
            for (const Face& f : whole->faces) {
                for (const Vec3& p : f.ring) {
                    const f32 at = glm::dot(axis, p);
                    span = { glm::min(span.x, at), glm::max(span.y, at) };
                }
            }
            return span;
        };
        const auto sizeOf = [&](const Vec3& axis) {
            const Vec2 span = spanOf(axis);
            return span.y - span.x;
        };
        const u32 h = hashU32(rib.hash ^ 0x3c6ef35fu);
        const f32 radius =
            wear * (0.45f + 0.55f * roll01(h, 0)) *
            glm::min(kMost, kShare * glm::min(sizeOf(side),
                                              glm::min(sizeOf(face),
                                                       sizeOf(up))));
        const f32 heading = 0.9f * (roll01(h, 1) - 0.5f);
        for (u32 k = 0; k < kFacets; ++k) {
            const f32 rise = radians(18.0f + 24.0f * static_cast<f32>(k) +
                                     12.0f * (roll01(h, 2 + 3 * k) - 0.5f));
            const f32 turn = heading + 0.5f * (roll01(h, 3 + 3 * k) - 0.5f);
            const f32 c = dmath::cos(rise);
            const f32 s = dmath::sin(rise);
            const Vec3 n = glm::normalize(
                (face + side * turn) *
                    (c / std::sqrt(1.0f + turn * turn)) +
                up * s);
            // Tangent to the rounding: what it takes off a square corner.
            const f32 depth = radius * (c + s - 1.0f) *
                              (0.7f + 0.6f * roll01(h, 4 + 3 * k));
            rib.cuts.push_back(
                { { n, spanOf(n).y - depth }, FaceKind::Cut, false });
        }
        rib.bevelAt = rib.cuts.size();
        if (std::optional<Solid> worn = recarve(rib, { .bevels = true })) {
            rib.solid = std::move(*worn);
        }
    }

    // The ribs of a block (CliffParams::ribWidth): the same cuts, and each
    // rib's own.
    vector<Carved> ribsOf(Carved&& block) const {
        const Vec3 up { 0.0f, 1.0f, 0.0f };
        const Vec3 across = glm::cross(up, block.toward);
        vector<Carved> ribs;
        if (params.ribWidth <= 0.0f || params.ribDepth <= 0.0f ||
            glm::length(across) < 0.2f) {
            ribs.push_back(std::move(block));
            return ribs;
        }
        const Vec3 side = glm::normalize(across);
        f32 lo = 1.0e30f;
        f32 hi = -1.0e30f;
        f32 floor = 1.0e30f;
        f32 top = -1.0e30f;
        for (const Face& face : block.solid.faces) {
            for (const Vec3& p : face.ring) {
                const f32 at = glm::dot(side, p);
                lo = glm::min(lo, at);
                hi = glm::max(hi, at);
                floor = glm::min(floor, p.y);
                top = glm::max(top, p.y);
            }
        }
        const u32 count = glm::min(
            static_cast<u32>((hi - lo) / params.ribWidth + 0.5f), 8u);
        if (count < 2) {
            ribs.push_back(std::move(block));
            return ribs;
        }
        const f32 middle = 0.5f * (floor + top);
        // A front held back by a way or by water has no stand-off left to
        // share out: a large one gets some all the same, or it is a box.
        const f32 room = glm::max(block.relief,
                                  0.12f * glm::min(hi - lo, top - floor));
        // Where two ribs part: about evenly, never quite, and leaning.
        const auto part = [&](u32 k) {
            const u32 h = hashU32(block.hash ^ (0x6a09e667u * (k + 1u)));
            const f32 at =
                lo + (hi - lo) *
                         (static_cast<f32>(k) + 0.7f * (roll01(h, 0) - 0.5f)) /
                         static_cast<f32>(count);
            const Vec3 n = glm::normalize(
                side + up * (0.22f * (roll01(h, 1) - 0.5f)));
            return Plane { n, glm::dot(n, side * at + up * middle) };
        };
        for (u32 k = 0; k < count; ++k) {
            const u32 h = hashU32(block.hash ^ (0xbb67ae85u * (k + 1u)));
            Carved rib = block;
            rib.hash = h;
            if (k > 0) {
                const Plane under = part(k);
                rib.cuts.push_back(
                    { { -under.n, -(under.d - kOverlap) },
                      FaceKind::Joint, true });
            }
            if (k + 1 < count) {
                const Plane over = part(k + 1);
                rib.cuts.push_back(
                    { { over.n, over.d + kOverlap }, FaceKind::Joint, true });
            }
            // Turned about its own middle and stood back: its nearest edge
            // keeps the setback.
            const f32 back = params.ribDepth * room * roll01(h, 2);
            const f32 turn = 0.28f * (roll01(h, 3) - 0.5f);
            const Vec3 n = glm::normalize(block.toward + side * turn);
            const f32 width = (hi - lo) / static_cast<f32>(count);
            const f32 centre =
                lo + (static_cast<f32>(k) + 0.5f) * width;
            const Vec3 on = block.toward * block.front +
                            side * (centre - block.front *
                                                 glm::dot(block.toward, side)) +
                            up * 0.0f;
            // A point of the front at the rib's centre, whatever its height:
            // the front leans, and so does the rib.
            const Vec3 level = glm::normalize(glm::cross(side, block.toward));
            const f32 rise =
                glm::abs(level.y) > 0.2f ? (middle - on.y) / level.y : 0.0f;
            const Vec3 point = on + level * rise;
            const f32 spare = 0.5f * std::abs(turn) * width;
            rib.cuts.push_back(
                { { n, glm::dot(n, point) - back + glm::min(spare, back) },
                  FaceKind::Cut, true });
            // Its crown, lower than the block's by up to a quarter.
            const f32 lower =
                (top - floor) * 0.25f * roll01(h, 4) * roll01(h, 5);
            rib.cuts.push_back({ { glm::normalize(
                                       up + side * (0.3f * (roll01(h, 6) -
                                                            0.5f))),
                                   0.0f },
                                 FaceKind::Top, true });
            Cut& crown = rib.cuts.back();
            crown.plane.d = glm::dot(
                crown.plane.n, side * centre + up * (top - lower) +
                                   block.toward * block.front);
            rib.bevelAt = rib.cuts.size();
            std::optional<Solid> solid = recarve(rib, { .bevels = true });
            if (!solid) {
                continue;
            }
            rib.solid = std::move(*solid);
            ribs.push_back(std::move(rib));
        }
        if (ribs.empty()) {
            ribs.push_back(std::move(block));
        }
        return ribs;
    }

    static std::optional<Solid> recarve(const Carved& carved,
                                        const CliffForm& form) {
        Solid block = carved.box;
        for (size_t i = 0; i < carved.cuts.size(); ++i) {
            if (i == carved.bevelAt && form.bevels && !form.fractured) {
                bevelEdges(block, carved.toward, { 0.0f, 1.0f, 0.0f },
                           carved.arete, carved.crown);
            }
            const Cut& cut = carved.cuts[i];
            if (!cut.holds) {
                f32 depth = 0.0f;
                for (const Face& face : block.faces) {
                    for (const Vec3& p : face.ring) {
                        depth = glm::max(depth, glm::dot(cut.plane.n, p) -
                                                    cut.plane.d);
                    }
                }
                if (depth < form.leastCut) {
                    continue;
                }
            }
            clip(block, cut.plane, cut.kind, true);
        }
        if (carved.bevelAt >= carved.cuts.size() && form.bevels &&
            !form.fractured) {
            bevelEdges(block, carved.toward, { 0.0f, 1.0f, 0.0f },
                       carved.arete, carved.crown);
        }
        weldSolid(block);
        if (!isClosedEnough(block)) {
            return std::nullopt;
        }
        block.tint = carved.solid.tint;
        return block;
    }

    static bool holds(const Solid& solid, const Vec3& p) {
        return std::all_of(solid.faces.begin(), solid.faces.end(),
                           [&](const Face& face) {
                               return glm::dot(face.normal,
                                               p - face.ring.front()) <= 0.0f;
                           });
    }

    // Leaves out the faces nobody sees from afar (CliffForm::buried).
    // `others` are the blocks of the same form, with their boxes.
    void dropHidden(Solid& block, f32 depth, size_t self,
                    const vector<std::optional<Solid>>& others,
                    const vector<array<Vec3, 2>>& boxes) const {
        constexpr f32 kUnderside = -0.7f;
        const auto under = [&](const Vec3& p) {
            const Vec3 local = toLocal(p);
            return local.y < ground.height(local.x, local.z) - depth;
        };
        std::erase_if(block.faces, [&](const Face& face) {
            if (toLocal(face.normal).y < kUnderside) {
                return true;
            }
            Vec3 lo { 1.0e30f };
            Vec3 hi { -1.0e30f };
            for (const Vec3& p : face.ring) {
                lo = glm::min(lo, p);
                hi = glm::max(hi, p);
            }
            for (size_t j = 0; j < others.size(); ++j) {
                if (j != self && others[j] &&
                    glm::all(glm::greaterThanEqual(lo, boxes[j][0])) &&
                    glm::all(glm::lessThanEqual(hi, boxes[j][1])) &&
                    std::all_of(face.ring.begin(), face.ring.end(),
                                [&](const Vec3& p) {
                                    return holds(*others[j], p);
                                })) {
                    return true;
                }
            }
            Vec3 centre { 0.0f };
            for (size_t k = 0; k < face.ring.size(); ++k) {
                const Vec3& a = face.ring[k];
                const Vec3& b = face.ring[(k + 1) % face.ring.size()];
                if (!under(a) || !under(0.5f * (a + b))) {
                    return false;
                }
                centre += a;
            }
            return under(centre / static_cast<f32>(face.ring.size()));
        });
    }
    // Every reading of the open ground's heart (CliffGround::core), in
    // bed space, by x.
    vector<Vec3> opens;

    // The normal, turned up, of the plane that best fits the points
    // (least squares for y = a x + b z + c); straight up when they do
    // not span a plane.
    static Vec3 planeNormal(const vector<Vec3>& points) {
        Vec3 mean { 0.0f };
        for (const Vec3& q : points) {
            mean += q;
        }
        mean /= static_cast<f32>(glm::max<size_t>(points.size(), 1));
        f32 xx = 0.0f, xz = 0.0f, zz = 0.0f, xy = 0.0f, zy = 0.0f;
        for (const Vec3& q : points) {
            const Vec3 d = q - mean;
            xx += d.x * d.x;
            xz += d.x * d.z;
            zz += d.z * d.z;
            xy += d.x * d.y;
            zy += d.z * d.y;
        }
        const f32 det = xx * zz - xz * xz;
        f32 a = 0.0f;
        f32 b = 0.0f;
        if (det > 1.0e-3f * glm::max(xx * zz, 1.0e-6f)) {
            a = (xy * zz - zy * xz) / det;
            b = (zy * xx - xy * xz) / det;
        }
        return glm::normalize(Vec3 { -a, 1.0f, -b });
    }

    // A way through a block is a TRENCH: the block is cut open over the
    // readings of the way it stands on, along the way's run there, and
    // what is left is the rock either side of it and the rock under it.
    // A block that only lies under the way, or shows a lip of itself
    // over it, is left whole.
    vector<Solid> trench(Solid block) const {
        vector<Solid> pieces;
        Vec3 lo { 1.0e30f };
        Vec3 hi { -1.0e30f };
        for (const Face& face : block.faces) {
            for (const Vec3& p : face.ring) {
                lo = glm::min(lo, p);
                hi = glm::max(hi, p);
            }
        }
        const Vec3 up { 0.0f, cosDip, -sinDip };
        const auto first = std::lower_bound(
            opens.begin(), opens.end(), lo.x - kTrenchReach,
            [](const Vec3& open, f32 x) { return open.x < x; });
        vector<Vec3> covered; // in the local frame
        for (auto at = first; at != opens.end() && at->x <= hi.x; ++at) {
            f32 enter = 0.0f;
            f32 leave = 0.0f;
            if (at->x >= lo.x && crosses(block, *at, up, enter, leave) &&
                leave > kOpenLip) {
                covered.push_back(toLocal(*at));
            }
        }
        if (covered.empty()) {
            pieces.push_back(std::move(block));
            return pieces;
        }
        Vec3 centre { 0.0f };
        for (const Vec3& q : covered) {
            centre += q;
        }
        centre /= static_cast<f32>(covered.size());
        f32 radius = 0.0f;
        for (const Vec3& q : covered) {
            radius = glm::max(radius, glm::distance(Vec2 { q.x, q.z },
                                                    Vec2 { centre.x, centre.z }));
        }
        // The way's run: the long axis of its readings around the block.
        f32 xx = 0.0f, xz = 0.0f, zz = 0.0f;
        for (auto at = first;
             at != opens.end() && at->x <= hi.x + kTrenchReach; ++at) {
            const Vec3 q = toLocal(*at);
            const Vec2 d { q.x - centre.x, q.z - centre.z };
            if (glm::dot(d, d) < (radius + kTrenchReach) * (radius + kTrenchReach)) {
                xx += d.x * d.x;
                xz += d.x * d.y;
                zz += d.y * d.y;
            }
        }
        Vec2 run = xx >= zz ? Vec2 { 1.0f, 0.0f } : Vec2 { 0.0f, 1.0f };
        if (std::abs(xz) > 1.0e-4f) {
            const f32 longest =
                0.5f * (xx + zz + std::sqrt((xx - zz) * (xx - zz) +
                                            4.0f * xz * xz));
            run = glm::normalize(Vec2 { longest - zz, xz });
        }
        const Vec3 side { -run.y, 0.0f, run.x };
        const f32 middle = glm::dot(side, centre);
        f32 half = 0.0f;
        for (const Vec3& q : covered) {
            half = glm::max(half, std::abs(glm::dot(side, q) - middle));
        }
        half += kTrenchMargin;
        const Vec3 floorUp = planeNormal(covered);
        f32 floor = 1.0e30f;
        for (const Vec3& q : covered) {
            floor = glm::min(floor, glm::dot(floorUp, q));
        }
        // Local to bed space, as directions.
        const auto toBed = [&](const Vec3& v) {
            return Vec3 { v.x, v.y * cosDip + v.z * sinDip,
                          -v.y * sinDip + v.z * cosDip };
        };
        const Vec3 sideBed = toBed(side);
        const auto keep = [&](Solid&& piece) {
            if (piece.faces.size() < 4) {
                return;
            }
            weldSolid(piece);
            f32 least = 1.0e30f;
            f32 most = -1.0e30f;
            for (const Face& face : piece.faces) {
                for (const Vec3& p : face.ring) {
                    const f32 across = glm::dot(sideBed, p);
                    least = glm::min(least, across);
                    most = glm::max(most, across);
                }
            }
            if (most - least >= kTrenchLeast && isClosedEnough(piece)) {
                pieces.push_back(std::move(piece));
            }
        };
        Solid left = block;
        clip(left, { sideBed, middle - half }, FaceKind::Cut, true);
        keep(std::move(left));
        Solid right = block;
        clip(right, { -sideBed, -(middle + half) }, FaceKind::Cut, true);
        keep(std::move(right));
        clip(block, { -sideBed, -(middle - half - kOverlap) }, FaceKind::Cut,
             true);
        clip(block, { sideBed, middle + half + kOverlap }, FaceKind::Cut, true);
        clip(block, { toBed(floorUp), floor - kOverlap }, FaceKind::Top, true);
        keep(std::move(block));
        return pieces;
    }

    Vec3 toLocal(const Vec3& v) const {
        return { v.x, v.y * cosDip - v.z * sinDip,
                 v.y * sinDip + v.z * cosDip };
    }

    // Where the line from `from` along `along` enters and leaves the
    // solid; false when it misses it or the solid lies behind.
    static bool crosses(const Solid& solid, const Vec3& from,
                        const Vec3& along, f32& enter, f32& leave) {
        enter = -1.0e30f;
        leave = 1.0e30f;
        for (const Face& face : solid.faces) {
            if (face.ring.size() < 3) {
                continue;
            }
            // The face's plane from its ring (counter-clockwise seen
            // from outside): a bevel's stored normal is for shading.
            Vec3 normal { 0.0f };
            for (size_t k = 0; k < face.ring.size(); ++k) {
                normal += glm::cross(face.ring[k],
                                     face.ring[(k + 1) % face.ring.size()]);
            }
            if (glm::dot(normal, normal) < 1.0e-12f) {
                continue;
            }
            normal = glm::normalize(normal);
            const f32 inside = glm::dot(normal, face.ring.front()) -
                               glm::dot(normal, from);
            const f32 turn = glm::dot(normal, along);
            if (std::abs(turn) < 1.0e-6f) {
                if (inside < 0.0f) {
                    return false;
                }
                continue;
            }
            const f32 t = inside / turn;
            if (turn < 0.0f) {
                enter = glm::max(enter, t);
            } else {
                leave = glm::min(leave, t);
            }
        }
        return enter <= leave && leave >= 0.0f;
    }

    // How far straight down from `from` the first face of the solid lies; 0
    // inside it, huge when the line misses it or the solid ends just below:
    // two neighbours that bite into one another at a common foot do not hold
    // each other up.
    static f32 dropOnto(const Solid& solid, const Vec3& from,
                        const Vec3& down) {
        f32 enter = 0.0f;
        f32 leave = 0.0f;
        return crosses(solid, from, down, enter, leave) && leave > kHolds
                   ? glm::max(enter, 0.0f)
                   : 1.0e30f;
    }

    // The air under a point, down to the ground or to another block,
    // and which of the two it meets first.
    struct Air {
        f32 depth { 0.0f };
        bool onBlock { false };
    };

    Air airUnder(const Vec3& from, size_t self,
                 const vector<std::optional<Carved>>& blocks,
                 const vector<array<Vec3, 2>>& boxes) const {
        const Vec3 local = toLocal(from);
        f32 air = local.y - ground.height(local.x, local.z);
        if (air <= kHangTolerance) {
            return {};
        }
        bool onBlock = false;
        const Vec3 down { 0.0f, -cosDip, sinDip };
        const Vec3 end = from + down * kHangLimit;
        const Vec3 lo = glm::min(from, end);
        const Vec3 hi = glm::max(from, end);
        for (size_t j = 0; j < blocks.size(); ++j) {
            if (j == self || !blocks[j] ||
                glm::any(glm::lessThan(boxes[j][1], lo)) ||
                glm::any(glm::greaterThan(boxes[j][0], hi))) {
                continue;
            }
            const f32 onto = dropOnto(blocks[j]->solid, from, down);
            if (onto < air) {
                air = onto;
                onBlock = true;
            }
        }
        return { air, onBlock };
    }

    // How far the block must go down for its underside to stand.
    f32 hangOf(size_t self, const vector<std::optional<Carved>>& blocks,
               const vector<array<Vec3, 2>>& boxes) const {
        const Solid& block = blocks[self]->solid;
        const f32 floor = boxes[self][0].y;
        vector<Vec3> feet;
        Vec3 centre { 0.0f };
        const auto add = [&](const Vec3& p) {
            if (std::none_of(feet.begin(), feet.end(), [&](const Vec3& q) {
                    return samePoint(p, q);
                })) {
                feet.push_back(p);
                centre += p;
            }
        };
        const auto low = [&](const Vec3& p) { return p.y < floor + 0.05f; };
        // The corners of the underside, and the middles of its sides: the
        // ground sinks between two corners as well.
        for (const Face& face : block.faces) {
            for (size_t k = 0; k < face.ring.size(); ++k) {
                const Vec3& p = face.ring[k];
                const Vec3& q = face.ring[(k + 1) % face.ring.size()];
                if (low(p)) {
                    add(p);
                    if (low(q)) {
                        add(0.5f * (p + q));
                    }
                }
            }
        }
        if (feet.size() < 3) {
            return 0.0f;
        }
        centre /= static_cast<f32>(feet.size());
        const Vec3 up { 0.0f, cosDip, -sinDip };
        const Vec3& n = lots[self].fit.n;
        const Vec3 flat = n - up * glm::dot(n, up);
        const Vec3 back = glm::length(flat) > 0.05f ? -glm::normalize(flat)
                                                    : Vec3 { 0.0f };
        // Over another block it comes down just far enough to sit on
        // it — the nearest one, so the step that block makes stays. Over
        // the ground it goes down until every corner is rooted.
        f32 toGround = 0.0f;
        f32 toBlock = 1.0e30f;
        for (const Vec3& foot : feet) {
            const Air under = airUnder(foot, self, blocks, boxes);
            if (!under.onBlock && under.depth > kHangTolerance &&
                under.depth <= kHangLimit) {
                toGround = glm::max(toGround, under.depth + kRootDepth);
                continue;
            }
            const Vec3 inner = glm::mix(foot, centre, 0.15f);
            Air air = airUnder(inner, self, blocks, boxes);
            if (air.depth > kHangTolerance) {
                const Air held =
                    airUnder(inner + back * kHangJut, self, blocks, boxes);
                if (held.depth < air.depth) {
                    air = held;
                }
            }
            if (air.depth <= kHangTolerance || air.depth > kHangLimit) {
                continue;
            }
            if (air.onBlock) {
                toBlock = glm::min(toBlock, air.depth);
            } else {
                toGround = glm::max(toGround, air.depth + kRootDepth);
            }
        }
        return glm::max(toBlock < 1.0e29f ? toBlock : 0.0f, toGround);
    }

    static array<Vec3, 2> boxOf(const Solid& solid) {
        array<Vec3, 2> box { Vec3 { 1.0e30f }, Vec3 { -1.0e30f } };
        for (const Face& face : solid.faces) {
            for (const Vec3& p : face.ring) {
                box[0] = glm::min(box[0], p);
                box[1] = glm::max(box[1], p);
            }
        }
        return box;
    }

    // The stones of one block, less those in the ground or in another
    // block.
    void writeStones(const Carved& carved, const Solid& piece,
                     const CliffForm& form, size_t self,
                     const vector<std::optional<Solid>>& whole,
                     const vector<array<Vec3, 2>>& boxes,
                     render::MeshData& mesh) const {
        constexpr f32 kSunk = 0.3f;
        const auto gone = [&](const Solid& stone) {
            const auto every = [&](auto&& test) {
                return std::all_of(
                    stone.faces.begin(), stone.faces.end(),
                    [&](const Face& face) {
                        return std::all_of(face.ring.begin(), face.ring.end(),
                                           test);
                    });
            };
            if (every([&](const Vec3& p) {
                    const Vec3 local = toLocal(p);
                    return local.y < ground.height(local.x, local.z) - kSunk;
                })) {
                return true;
            }
            const array<Vec3, 2> box = boxOf(stone);
            for (size_t j = 0; j < whole.size(); ++j) {
                if (j != self && whole[j] &&
                    glm::all(glm::greaterThanEqual(box[0], boxes[j][0])) &&
                    glm::all(glm::lessThanEqual(box[1], boxes[j][1])) &&
                    every([&](const Vec3& p) { return holds(*whole[j], p); })) {
                    return true;
                }
            }
            return false;
        };
        CliffFracture fracture = params.fracture;
        fracture.bevel = form.bevels ? fracture.bevel : 0.0f;
        for (const Solid& stone :
             fractureBlock(piece, fracture, params.seed, carved.hash,
                           carved.toward, params.baseHeight * cosDip,
                           form.scalesOnly)) {
            if (!stone.faces.empty() && !gone(stone)) {
                appendSolid(mesh, stone, cosDip, sinDip);
            }
        }
    }

    void writeForm(const vector<Carved>& settled, const CliffForm& form,
                   render::MeshData& mesh) const {
        vector<vector<Solid>> pieces;
        // The blocks that hide others: those no way cuts open.
        vector<std::optional<Solid>> whole(settled.size());
        vector<array<Vec3, 2>> boxes(settled.size());
        pieces.reserve(settled.size());
        for (size_t i = 0; i < settled.size(); ++i) {
            std::optional<Solid> light = recarve(settled[i], form);
            pieces.push_back(light ? trench(std::move(*light))
                                   : vector<Solid> {});
            if ((form.buried > 0.0f || form.fractured) &&
                pieces.back().size() == 1) {
                whole[i] = pieces.back().front();
                boxes[i] = boxOf(*whole[i]);
            }
        }
        for (size_t i = 0; i < pieces.size(); ++i) {
            for (Solid& piece : pieces[i]) {
                if (form.buried > 0.0f) {
                    dropHidden(piece, form.buried, i, whole, boxes);
                }
                if (form.fractured) {
                    writeStones(settled[i], piece, form, i, whole, boxes,
                                mesh);
                    continue;
                }
                appendSolid(mesh, piece, cosDip, sinDip);
            }
        }
    }

    // Shapes every listed cell, sends down the blocks that hang, and
    // writes them out.
    void settle() {
        // det-ok: lexicographic over x, y, z — a total order
        std::sort(opens.begin(), opens.end(),
                  [](const Vec3& a, const Vec3& b) {
                      if (a.x != b.x) {
                          return a.x < b.x;
                      }
                      if (a.y != b.y) {
                          return a.y < b.y;
                      }
                      return a.z < b.z;
                  });
        vector<std::optional<Carved>> blocks;
        vector<array<Vec3, 2>> boxes;
        blocks.reserve(lots.size());
        boxes.reserve(lots.size());
        for (const Lot& cell : lots) {
            blocks.push_back(shape(cell, 0.0f));
            boxes.push_back(boxOf(blocks.back() ? blocks.back()->solid
                                                : Solid {}));
        }
        // Sent down, a front that leans out meets the ground further off,
        // and the block it stood on may have gone down too: again, all from
        // where the last turn left them. On a slope nearly as steep as the
        // front each turn makes up only part of what is left.
        constexpr i32 kTurns = 14;
        vector<u8> settling(lots.size(), 1);
        vector<f32> drops(lots.size(), 0.0f);
        vector<f32> hangs(lots.size());
        for (i32 turn = 0; turn < kTurns; ++turn) {
            bool moved = false;
            for (size_t i = 0; i < lots.size(); ++i) {
                hangs[i] = blocks[i] && settling[i] != 0
                               ? hangOf(i, blocks, boxes)
                               : 0.0f;
            }
            for (size_t i = 0; i < lots.size(); ++i) {
                if (hangs[i] <= kHangTolerance ||
                    drops[i] + hangs[i] > kHangLimit) {
                    settling[i] = turn < 2 ? 1 : 0;
                    continue;
                }
                const f32 drop = drops[i] + hangs[i] / glm::max(cosDip, 0.5f) +
                                 4.0f * kOverlap;
                std::optional<Carved> lower = shape(lots[i], drop);
                if (!lower) {
                    continue;
                }
                drops[i] = drop;
                blocks[i] = std::move(lower);
                boxes[i] = boxOf(blocks[i]->solid);
                moved = true;
            }
            if (!moved) {
                break;
            }
        }
        vector<Carved> settled;
        settled.reserve(lots.size());
        vector<Carved> ribs;
        for (std::optional<Carved>& block : blocks) {
            if (!block) {
                continue;
            }
            for (Carved& rib : ribsOf(std::move(*block))) {
                wearCrown(rib);
                ribs.push_back(std::move(rib));
            }
        }
        for (Carved& rib : ribs) {
            Carved* const chosen = &rib;
            for (const Solid& piece : trench(chosen->solid)) {
                appendSolid(out.mesh, piece, cosDip, sinDip);
            }
            {
                const Vec3 up { 0.0f, 1.0f, 0.0f };
                const Vec3 flat = glm::cross(up, chosen->toward);
                const Vec3 side = glm::length(flat) > 0.05f
                                      ? glm::normalize(flat)
                                      : Vec3 { 1.0f, 0.0f, 0.0f };
                Vec3 lo { 1.0e30f };
                Vec3 hi { -1.0e30f };
                for (const Face& face : chosen->solid.faces) {
                    for (const Vec3& p : face.ring) {
                        const Vec3 at { glm::dot(side, p), p.y, 0.0f };
                        lo = glm::min(lo, at);
                        hi = glm::max(hi, at);
                    }
                }
                out.sizes.push_back({ hi.x - lo.x, hi.y - lo.y,
                                      1.0f - chosen->ground });
            }
            settled.push_back(std::move(*chosen));
            ++out.blocks;
        }
        for (size_t f = 0; f < forms.size(); ++f) {
            writeForm(settled, forms[f], out.forms[f]);
        }
        kept = std::move(settled);
    }

    vector<Carved> kept; // what settle() carved

    // The block of one cell, its floor `drop` lower than the cell's.
    std::optional<Carved> shape(const Lot& cell, f32 drop) const {
        const Vec3& lo = cell.lo;
        const Vec3& hi = cell.hi;
        const vector<Sample>& samples = cell.samples;
        Fit fit = cell.fit;
        const f32 least = cell.least;
        const u32 hash = cell.hash;
        const Mass& mass = cell.mass;
        const u32 h = hashU32(hash ^ 0x51ed270bu);
        const u32 m = hashU32(mass.hash ^ 0x51ed270bu);
        // The front: the ground's facing here, turned a little, far
        // enough out that all the cell's ground lies behind it.
        // Stood upright: the vertical is (0, cos, -sin) in bed space.
        const Vec3 up { 0.0f, cosDip, -sinDip };
        const Vec3 flat = fit.n - up * glm::dot(fit.n, up);
        if (glm::length(flat) > 0.05f) {
            // A ledge stands upright on its slope. A wall leans as its
            // ground does: stood upright, every joint across a buttress
            // would be a step.
            const f32 wall = fit.wall;
            fit.n = glm::normalize(glm::mix(
                fit.n, glm::normalize(flat),
                glm::clamp(glm::mix(params.upright, params.wallUpright, wall),
                           0.0f, 1.0f)));
        }
        if (glm::length(flat) > 0.05f && glm::dot(fit.n, up) > kMostLean) {
            fit.n = glm::normalize(flat) *
                        std::sqrt(1.0f - kMostLean * kMostLean) +
                    up * kMostLean;
        }
        fit.n = glm::normalize(
            fit.n + tilt * Vec3 { roll01(m, 0) * 2.0f - 1.0f,
                                  roll01(m, 1) * 2.0f - 1.0f,
                                  roll01(m, 2) * 2.0f - 1.0f });
        spreadAlong(samples, fit);
        // The front stops short of any open ground before it, at the
        // cost of leaving some of the steep ground bare.
        const f32 front =
            glm::min(
            fit.farthest + mass.relief,
            openIn(samples, fit.n, fit.farthest + mass.relief + kOpenGap)
                    .nearest -
                kOpenGap);
        if (front < fit.nearest + kOpenGap) {
            return std::nullopt;
        }
        const f32 relief = glm::max(front - fit.farthest, 0.0f);
        // The cell, drawn in to where its steep ground is: at the end
        // of a cliff a block stops with the rock, it does not run on
        // over the gentle ground beside it.
        Vec3 steepLo { 1.0e30f };
        Vec3 steepHi { -1.0e30f };
        for (const Sample& sample : samples) {
            if (sample.steep) {
                steepLo = glm::min(steepLo, sample.p);
                steepHi = glm::max(steepHi, sample.p);
            }
        }
        const f32 margin = glm::clamp(params.sampleStep, 0.25f, 8.0f) + 0.5f;
        Vec3 boxLo = glm::max(lo, steepLo - Vec3 { margin });
        boxLo.y -= drop;
        Vec3 boxHi = glm::min(hi, steepHi + Vec3 { margin });
        // Buttresses of uneven height: the top of the topmost block
        // comes down a little, never by more than a fifth of it.
        if (mass.crown && hi.y > mass.hi.y - 0.01f) {
            boxHi.y -= glm::min(glm::max(params.topDrop, 0.0f) * roll01(m, 5),
                                0.2f * (boxHi.y - boxLo.y));
        }
        Solid block =
            makeBox(boxLo - Vec3 { kOverlap }, boxHi + Vec3 { kOverlap });
        Carved carved;
        carved.box = block;
        const auto carve = [&](const Plane& plane, FaceKind kind,
                               bool holds) {
            clip(block, plane, kind, true);
            carved.cuts.push_back({ plane, kind, holds });
        };
        carve({ fit.n, front }, FaceKind::Cut, true);

        // The pillar's section: each front edge may be cut off from top
        // to bottom by a joint square to the bedding.
        const Vec3 bedUp { 0.0f, 1.0f, 0.0f };
        const Vec3 across = glm::cross(bedUp, fit.n);
        if (glm::length(across) > 0.2f) {
            const Vec3 side = glm::normalize(across);
            const Vec3 face = glm::normalize(glm::cross(side, bedUp));

            // The front bows: folded about an upright line to one side,
            // then about a level line (the top leans back), then about
            // an upright line to the other side.
            const i32 facets = glm::clamp(params.frontFacets, 0, 3);
            const f32 bend =
                dmath::tan(glm::clamp(params.facetBendDeg, 0.0f, 30.0f) *
                           (core::kTau / 360.0f));
            const f32 firstSide = roll01(h, 30) < 0.5f ? -1.0f : 1.0f;
            for (i32 i = 0; i < facets; ++i) {
                const u32 k = 31u + 3u * static_cast<u32>(i);
                const bool level = i == 1;
                const Vec3 axis = level ? bedUp : side;
                const f32 sign = level ? 1.0f : i == 0 ? firstSide : -firstSide;
                f32 lowest = 1.0e30f;
                f32 highest = -1.0e30f;
                for (const Face& f : block.faces) {
                    for (const Vec3& p : f.ring) {
                        const f32 along = glm::dot(axis, p);
                        lowest = glm::min(lowest, along);
                        highest = glm::max(highest, along);
                    }
                }
                const f32 at =
                    lowest + (highest - lowest) *
                                 (level ? 0.45f + 0.35f * roll01(h, k)
                                        : 0.3f + 0.4f * roll01(h, k));
                const f32 span = sign > 0.0f ? highest - at : at - lowest;
                if (span < 1.0f) {
                    continue;
                }
                const f32 turn =
                    glm::min(bend * (0.5f + 0.5f * roll01(h, k + 1u)),
                             0.8f * relief / span);
                const Vec3 n = glm::normalize(fit.n + axis * (sign * turn));
                // A point of the fold line: on the front, `at` along the
                // axis.
                const f32 c = glm::dot(fit.n, axis);
                const f32 a = (front - at * c) / glm::max(1.0f - c * c, 0.05f);
                const Vec3 onFold = fit.n * a + axis * (at - a * c);
                carve({ n, glm::dot(n, onFold) }, FaceKind::Cut, false);
            }

            // Only the buttress's own two edges are cut, the same way
            // down its whole height: the cuts of two neighbours open the
            // gully between them.
            f32 massReach[2] { -1.0e30f, -1.0e30f };
            for (u32 c = 0; c < 4; ++c) {
                const Vec3 p { (c & 1u) != 0 ? mass.hi.x : mass.lo.x, 0.0f,
                               (c & 2u) != 0 ? mass.hi.z : mass.lo.z };
                const f32 along = glm::dot(side, p);
                massReach[0] = glm::max(massReach[0], -along);
                massReach[1] = glm::max(massReach[1], along);
            }
            const f32 massWidth = massReach[0] + massReach[1];
            for (u32 e = 0; e < 2; ++e) {
                if (!(roll01(m, 20 + 3 * e) < params.edgeCutChance)) {
                    continue;
                }
                const f32 sign = e == 0 ? -1.0f : 1.0f;
                f32 reach = -1.0e30f;
                f32 least2 = 1.0e30f;
                f32 forward = -1.0e30f;
                for (const Face& f : block.faces) {
                    for (const Vec3& p : f.ring) {
                        const f32 along = sign * glm::dot(side, p);
                        reach = glm::max(reach, along);
                        least2 = glm::min(least2, along);
                        forward = glm::max(forward, glm::dot(face, p));
                    }
                }
                // Never deeper than it is wide: a deep notch would open
                // on the ground behind the pillar.
                const f32 turn = (45.0f + 20.0f * roll01(m, 21 + 3 * e)) *
                                 (core::kTau / 360.0f);
                const f32 taken = massWidth *
                                  glm::clamp(params.edgeCutShare, 0.0f, 0.49f) *
                                  (0.35f + 0.65f * roll01(m, 22 + 3 * e));
                // A block that does not reach into the cut is left whole.
                if (reach < massReach[e] - taken) {
                    continue;
                }
                reach = massReach[e];
                const f32 c = dmath::cos(turn);
                const f32 s = dmath::sin(turn);
                carve({ face * c + side * (sign * s),
                        c * forward + s * (reach - taken) },
                      FaceKind::Side, false);
            }
        }

        // The rim: where gentle ground lies above the face inside this
        // cell (the plateau a cliff ends under), the block stops just
        // over it instead of standing up as a wall.
        Vec3 rimSum { 0.0f };
        u32 rimCount = 0;
        for (const Sample& sample : samples) {
            if (sample.rim && sample.height > fit.meanHeight) {
                rimSum += sample.n;
                ++rimCount;
            }
        }
        if (rimCount >= 2) {
            const Vec3 rim = glm::normalize(rimSum);
            f32 highest = -1.0e30f;
            for (const Sample& sample : samples) {
                if (sample.rim && sample.height > fit.meanHeight) {
                    highest = glm::max(highest, glm::dot(rim, sample.p));
                }
            }
            carve({ rim, highest + kRimRise }, FaceKind::Top, true);
        }
        // The same where that gentle ground lies in the next cell: the
        // ground is read a little behind the crest of this one's rock.
        // Gentle, the block stops just over the plane that ground lies
        // in, and follows its slope; behind a block in the middle of a
        // wall the ground climbs on, and nothing is cut.
        if (glm::length(flat) > 0.05f) {
            const Vec3 back = toLocal(-glm::normalize(flat));
            vector<Vec3> behind;
            for (const Sample& sample : samples) {
                if (!sample.steep || sample.p.y < steepHi.y - margin) {
                    continue;
                }
                const Vec3 crest = toLocal(sample.p);
                for (const f32 reach : { kRimProbeNear, kRimProbeFar }) {
                    const f32 x = crest.x + back.x * reach;
                    const f32 z = crest.z + back.z * reach;
                    behind.push_back({ x, ground.height(x, z), z });
                }
            }
            if (behind.size() >= 4) {
                Vec3 n = planeNormal(behind);
                if (n.y < kRimGentle) {
                    n = { 0.0f, 1.0f, 0.0f };
                }
                f32 highest = -1.0e30f;
                for (const Vec3& q : behind) {
                    highest = glm::max(highest, glm::dot(n, q));
                }
                // Local to bed space, as a direction.
                const Vec3 inBed { n.x, n.y * cosDip + n.z * sinDip,
                                   -n.y * sinDip + n.z * cosDip };
                carve({ inBed, highest + kRimRise }, FaceKind::Top, true);
            }
        }

        // Weathering: corners of the front struck off.
        const i32 cuts = glm::clamp(params.wearCuts, 0, 8);
        vector<Vec3> all;
        vector<Vec3> onFront;
        for (i32 i = 0; i < cuts; ++i) {
            all.clear();
            onFront.clear();
            for (const Face& face : block.faces) {
                for (const Vec3& p : face.ring) {
                    const bool known = std::any_of(
                        all.begin(), all.end(),
                        [&](const Vec3& q) { return samePoint(p, q); });
                    if (!known) {
                        all.push_back(p);
                    }
                }
            }
            Vec3 centre { 0.0f };
            for (const Vec3& p : all) {
                centre += p;
                if (glm::dot(fit.n, p) > front - 0.02f) {
                    onFront.push_back(p);
                }
            }
            if (onFront.empty()) {
                break;
            }
            centre /= static_cast<f32>(all.size());
            // det-ok: lexicographic over x, y, z — a total order
            std::sort(onFront.begin(), onFront.end(),
                      [](const Vec3& a, const Vec3& b) {
                          if (a.x != b.x) {
                              return a.x < b.x;
                          }
                          if (a.y != b.y) {
                              return a.y < b.y;
                          }
                          return a.z < b.z;
                      });
            const u32 k = 8u + 2u * static_cast<u32>(i);
            const Vec3 corner = onFront[glm::min(
                static_cast<size_t>(roll01(h, k) *
                                    static_cast<f32>(onFront.size())),
                onFront.size() - 1)];
            const Vec3 out = corner - centre;
            const f32 length = glm::length(out);
            if (length < kWeld) {
                continue;
            }
            const Vec3 n = out / length;
            const f32 depth =
                params.wear * least * (0.35f + 0.65f * roll01(h, k + 1u));
            carve({ n, glm::dot(n, corner) - depth }, FaceKind::Cut, false);
        }

        carved.bevelAt = carved.cuts.size();
        carved.toward = fit.n;
        carved.arete = glm::min(glm::max(params.bevel, 0.0f), 0.06f * least);
        carved.crown =
            glm::min(glm::max(params.crownBevel, 0.0f), 0.1f * least);
        bevelEdges(block, fit.n, bedUp, carved.arete, carved.crown);

        // What lies well inside the ground is dropped. The cut is
        // closed: at the crest of a cliff it shows from the ground
        // behind.
        const f32 buried = 1.0f + 0.1f * least;
        carve({ -fit.n, -(fit.nearest - buried) }, FaceKind::Bottom, true);
        weldSolid(block);
        if (!isClosedEnough(block)) {
            return std::nullopt;
        }
        if (glm::length(across) > 0.2f) {
            const Vec3 side = glm::normalize(across);
            f32 sideLo = 1.0e30f, sideHi = -1.0e30f;
            f32 bedLo = 1.0e30f, bedHi = -1.0e30f;
            for (const Face& f : block.faces) {
                for (const Vec3& p : f.ring) {
                    const f32 along = glm::dot(side, p);
                    sideLo = glm::min(sideLo, along);
                    sideHi = glm::max(sideHi, along);
                    bedLo = glm::min(bedLo, p.y);
                    bedHi = glm::max(bedHi, p.y);
                }
            }
            if (sideHi - sideLo <
                glm::max(kBlockMinWidth, kBlockSlender * (bedHi - bedLo))) {
                return std::nullopt;
            }
        }
        block.tint = 0.88f + 0.1f * roll01(m, 4) + 0.02f * roll01(h, 4);
        carved.hash = hash;
        carved.front = front;
        carved.relief = relief;
        carved.ground = glm::dot(cell.fit.n, up);
        carved.solid = std::move(block);
        return carved;
    }
};

f32 dipOf(const CliffParams& params) {
    return glm::clamp(params.dipDeg, 0.0f, 60.0f) * (core::kTau / 360.0f);
}

} // namespace

struct CliffMasonry {
    CliffParams params;
    vector<Builder::Carved> blocks;
    vector<Vec3> opens; // Builder::opens: a form is cut open there too
};

render::MeshData cliffForm(const CliffMasonry& masonry, const CliffForm& form,
                           const std::function<f32(f32 x, f32 z)>& height) {
    CliffMesh unused;
    const CliffGround ground { .height = height };
    const vector<CliffForm> none;
    const f32 dip = dipOf(masonry.params);
    Builder builder { masonry.params, dmath::cos(dip), dmath::sin(dip), 0.0f,
                      unused, ground, none };
    builder.opens = masonry.opens;
    render::MeshData mesh;
    builder.writeForm(masonry.blocks, form, mesh);
    return mesh;
}

CliffMesh bakeCliff(const CliffParams& params, const CliffGround& ground,
                    const vector<CliffForm>& forms) {
    CliffMesh out;
    out.forms.resize(forms.size());
    const f32 dip = dipOf(params);
    const f32 cosDip = dmath::cos(dip);
    const f32 sinDip = dmath::sin(dip);
    const f32 step = glm::clamp(params.sampleStep, 0.25f, 8.0f);
    const f32 bed = glm::max(params.bedThickness, 0.5f);
    const f32 length = glm::max(params.blockLength, 0.5f);
    const u32 seed = hashU32(params.seed ^ 0x3c6ef372u);

    // Local to bed space: the dip's turn about the strike, undone.
    const auto toBed = [&](const Vec3& v) {
        return Vec3 { v.x, v.y * cosDip + v.z * sinDip,
                      -v.y * sinDip + v.z * cosDip };
    };
    const auto normalAt = [&](f32 x, f32 z) {
        if (ground.normal) {
            return ground.normal(x, z);
        }
        constexpr f32 e = 0.5f;
        return glm::normalize(
            Vec3 { ground.height(x - e, z) - ground.height(x + e, z),
                   2.0f * e,
                   ground.height(x, z - e) - ground.height(x, z + e) });
    };

    // The largest cells: pillars in plan (x, z), each cut by its beds.
    struct Cell {
        vector<Sample> samples;
    };
    std::map<array<i32, 3>, Cell> cells;
    vector<Sample> readings;
    vector<Vec3> opens; // every reading of CliffGround::core, in bed space
    // Each row of pillars is shifted along the strike off the next,
    // and each pillar's beds are at its own heights.
    const auto rowShift = [&](i32 j) {
        return length *
               roll01(hashU32(seed ^ (static_cast<u32>(j) * 0x85ebca6bu)), 0);
    };
    // How much of a wall each pillar stands on: its blocks go up in one
    // piece there.
    std::map<array<i32, 2>, f32> pillars;
    const auto bedOf = [&](i32 i, i32 j) {
        return pillars.at({ i, j }) >= 0.5f
                   ? glm::max(params.wallThickness, bed)
                   : bed;
    };
    const auto bedShift = [&](i32 i, i32 j) {
        return bedOf(i, j) *
               roll01(hashU32(seed ^ hashU32(static_cast<u32>(i) *
                                                 0xc2b2ae35u ^
                                             static_cast<u32>(j))),
                      1);
    };
    // Where the crags are. Without a field of the world's, smooth noise over
    // the bake's own ground.
    const f32 cragSize = glm::max(params.cragSize, 4.0f);
    const f32 cragShare = glm::clamp(params.cragShare, 0.0f, 1.0f);
    const auto cragAt = [&](f32 x, f32 z) {
        if (ground.crag) {
            return ground.crag(x, z);
        }
        const f32 u = x / (0.5f * cragSize);
        const f32 v = z / (0.5f * cragSize);
        const f32 u0 = std::floor(u);
        const f32 v0 = std::floor(v);
        const auto corner = [&](f32 du, f32 dv) {
            return roll01(hashU32(seed ^
                                  hashU32(static_cast<u32>(
                                              static_cast<i32>(u0 + du)) *
                                              0x9e3779b9u ^
                                          static_cast<u32>(
                                              static_cast<i32>(v0 + dv)))),
                          9);
        };
        const f32 a = glm::smoothstep(0.0f, 1.0f, u - u0);
        const f32 b = glm::smoothstep(0.0f, 1.0f, v - v0);
        return glm::mix(glm::mix(corner(0, 0), corner(1, 0), a),
                        glm::mix(corner(0, 1), corner(1, 1), a), b);
    };
    const auto broadAt = [&](f32 x, f32 z) {
        if (ground.broad) {
            return ground.broad(x, z);
        }
        const auto over = [&](f32 e) {
            const Vec2 rise { ground.height(x + e, z) - ground.height(x - e, z),
                              ground.height(x, z + e) - ground.height(x, z - e) };
            return 1.0f - 1.0f / std::sqrt(1.0f + glm::dot(rise, rise) /
                                                      (4.0f * e * e));
        };
        return Vec2 { over(12.0f), over(44.0f) };
    };
    const auto read = [&](f32 x, f32 z, const Vec3& normal) {
        const f32 y = ground.height(x, z);
        const f32 slope = 1.0f - normal.y;
        Sample sample;
        sample.p = toBed({ x, y, z });
        sample.n = toBed(normal);
        sample.height = y;
        sample.open = ground.bare && ground.bare(x, z);
        if (ground.core && ground.core(x, z)) {
            opens.push_back(sample.p);
        }
        const Vec2 broad = broadAt(x, z);
        sample.wall = glm::smoothstep(params.wallSlope - kWallRamp,
                                      params.wallSlope + kWallRamp, broad.x);
        const f32 hill = glm::smoothstep(params.hillSlope - kHillRamp,
                                         params.hillSlope + kHillRamp, broad.y);
        const f32 massif = glm::max(hill, sample.wall);
        sample.steep =
            slope >= glm::mix(params.slopeMin, params.cragFloor, massif) &&
            !sample.open;
        sample.rim = !sample.steep && slope < 0.7f * params.slopeMin;
        if (sample.steep && cragShare < 1.0f) {
            // Between two crags the slope is left as it is: neither rock to
            // build nor a plateau to stop under.
            const f32 share =
                glm::mix(1.0f, cragShare, hill * (1.0f - sample.wall));
            if (cragAt(x, z) > share) {
                return;
            }
        }
        readings.push_back(sample);
    };
    const i32 countX =
        glm::max(static_cast<i32>(2.0f * params.halfAlong / step), 1);
    const i32 countZ =
        glm::max(static_cast<i32>(2.0f * params.halfAcross / step), 1);
    for (i32 iz = 0; iz < countZ; ++iz) {
        for (i32 ix = 0; ix < countX; ++ix) {
            const f32 x0 = -params.halfAlong + static_cast<f32>(ix) * step;
            const f32 z0 = -params.halfAcross + static_cast<f32>(iz) * step;
            if (ground.covers &&
                !ground.covers(x0 + 0.5f * step, z0 + 0.5f * step)) {
                // Not this bake's ground to build on, but a block at
                // the edge must not lean over what is open there.
                const f32 x = x0 + 0.5f * step;
                const f32 z = z0 + 0.5f * step;
                if (ground.core && ground.core(x, z)) {
                    opens.push_back(toBed({ x, ground.height(x, z), z }));
                }
                continue;
            }
            const Vec3 normal = normalAt(x0 + 0.5f * step, z0 + 0.5f * step);
            // A wall climbs many metres within one ground cell: read it
            // as often as it takes to keep the readings a step apart.
            const f32 run = std::sqrt(glm::max(1.0f - normal.y * normal.y, 0.0f)) /
                            glm::max(normal.y, 0.05f);
            const u32 sub = glm::clamp(static_cast<u32>(run) + 1u, 1u,
                                       kMaxSubSamples);
            for (u32 sz = 0; sz < sub; ++sz) {
                for (u32 sx = 0; sx < sub; ++sx) {
                    const f32 x = x0 + step * (static_cast<f32>(sx) + 0.5f) /
                                           static_cast<f32>(sub);
                    const f32 z = z0 + step * (static_cast<f32>(sz) + 0.5f) /
                                           static_cast<f32>(sub);
                    read(x, z, sub == 1 ? normal : normalAt(x, z));
                }
            }
        }
    }

    const auto pillarOf = [&](const Sample& sample) {
        const i32 j = static_cast<i32>(std::floor(sample.p.z / length));
        return array<i32, 2> {
            static_cast<i32>(std::floor((sample.p.x + rowShift(j)) / length)),
            j
        };
    };
    {
        // The mean of each pillar's rock.
        std::map<array<i32, 2>, Vec2> sums;
        for (const Sample& sample : readings) {
            Vec2& sum = sums[pillarOf(sample)];
            if (sample.steep) {
                sum += Vec2 { sample.wall, 1.0f };
            }
        }
        for (const auto& [key, sum] : sums) {
            pillars[key] = sum.y > 0.0f ? sum.x / sum.y : 0.0f;
        }
    }
    for (const Sample& sample : readings) {
        const auto [i, j] = pillarOf(sample);
        const array<i32, 3> key {
            static_cast<i32>(
                std::floor((sample.p.y + bedShift(i, j)) / bedOf(i, j))),
            i, j
        };
        cells[key].samples.push_back(sample);
    }

    Builder builder { params, cosDip, sinDip,
                      dmath::tan(glm::clamp(params.facetTiltDeg, 0.0f, 30.0f) *
                                 (core::kTau / 360.0f)),
                      out, ground, forms };
    builder.opens = std::move(opens);
    // The highest bed each pillar of the plan reaches.
    std::map<array<i32, 2>, i32> tops;
    for (const auto& [key, cell] : cells) {
        const auto [at, fresh] = tops.try_emplace({ key[1], key[2] }, key[0]);
        if (!fresh) {
            at->second = glm::max(at->second, key[0]);
        }
    }
    for (const auto& [key, cell] : cells) {
        const f32 height = bedOf(key[1], key[2]);
        const Vec3 lo { static_cast<f32>(key[1]) * length - rowShift(key[2]),
                        static_cast<f32>(key[0]) * height -
                            bedShift(key[1], key[2]),
                        static_cast<f32>(key[2]) * length };
        // One stand-off per pillar of the plan, a share of it in each
        // of its beds: where two beds meet, a ledge of `bedStep` of the
        // stand-off at most (none at 0, where the two meet in a joint).
        Mass mass;
        mass.hash = hashU32(seed ^ hashU32(static_cast<u32>(key[1]) *
                                               0x2c1b3c6du ^
                                           static_cast<u32>(key[2])));
        mass.relief =
            (params.reliefMin +
             glm::max(params.reliefMax - params.reliefMin, 0.0f) *
                 roll01(mass.hash, 3)) *
            (1.0f - glm::clamp(params.bedStep, 0.0f, 0.9f) *
                        roll01(hashU32(mass.hash ^ static_cast<u32>(key[0])),
                               0));
        mass.crown = key[0] == tops.at({ key[1], key[2] });
        mass.lo = lo;
        mass.hi = lo + Vec3 { length, height, length };
        const u32 hash = hashU32(
            seed ^ hashU32(static_cast<u32>(key[0]) * 0x27d4eb2fu ^
                           hashU32(static_cast<u32>(key[1]) * 0x165667b1u ^
                                   static_cast<u32>(key[2]))));
        // Rock that stands in separate bands up the cell makes one block
        // a band: the cell is cut wherever its steep ground leaves a gap.
        vector<f32> heights;
        for (const Sample& sample : cell.samples) {
            if (sample.steep) {
                heights.push_back(sample.p.y);
            }
        }
        std::sort(heights.begin(), heights.end()); // det-ok: plain floats
        vector<f32> cuts { lo.y };
        for (size_t k = 1; k < heights.size(); ++k) {
            if (heights[k] - heights[k - 1] >
                (height > bed ? kWallBandGap : kBandGap)) {
                cuts.push_back(0.5f * (heights[k] + heights[k - 1]));
            }
        }
        cuts.push_back(lo.y + height);
        vector<Sample> band;
        for (size_t k = 0; k + 1 < cuts.size(); ++k) {
            const bool last = k + 2 == cuts.size();
            band.clear();
            for (const Sample& sample : cell.samples) {
                if (sample.p.y >= cuts[k] &&
                    (last || sample.p.y < cuts[k + 1])) {
                    band.push_back(sample);
                }
            }
            builder.build({ lo.x, cuts[k], lo.z },
                          { lo.x + length, cuts[k + 1], lo.z + length }, band,
                          0,
                          k == 0 ? hash
                                 : hashU32(hash ^
                                           (0x632be5abu * static_cast<u32>(k))),
                          mass);
        }
    }
    builder.settle();
    if (!builder.kept.empty()) {
        auto masonry = std::make_shared<CliffMasonry>();
        masonry->params = params;
        masonry->blocks = std::move(builder.kept);
        masonry->opens = std::move(builder.opens);
        out.masonry = std::move(masonry);
    }
    return out;
}

} // namespace rock
