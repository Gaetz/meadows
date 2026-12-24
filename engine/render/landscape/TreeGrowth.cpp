#include "engine/render/landscape/TreeSpecies.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"
#include "engine/render/MeshBuilder.hpp"
#include "engine/render/landscape/PropEncoding.hpp"

// A broadleaf tree, in three moves.
//
// 1. The trunk is grown first, on its own, up into the crown: how far it
//    stays one is what tells an oak from a birch.
// 2. The limbs colonize the crown (Runions et al. 2007): points scattered in
//    its volume pull the nearest wood until they are reached. A branch keeps
//    some of its own heading, so it bends instead of zigzagging. The radius
//    is read from how many twigs a piece of wood bears, so the trunk of any
//    plant, at any size, comes out at its species' girth.
// 3. The thin wood bears sprigs, set round it like leaves round a stem. Each
//    is a card fixed in space, with the picture of a leafy twig, and knows how
//    much of the crown lies between it and the sky.

namespace render {

namespace {

using core::hashU32;
using core::HashRng;

constexpr f32 kGoldenAngle = 2.3999632f;

Vec3 unitOr(const Vec3& v, const Vec3& otherwise) {
    const f32 length = glm::length(v);
    return length > 1e-5f ? v / length : otherwise;
}

Vec3 anyPerpendicular(const Vec3& v) {
    return glm::normalize(glm::cross(
        v, std::abs(v.y) < 0.9f ? Vec3 { 0.0f, 1.0f, 0.0f }
                                : Vec3 { 1.0f, 0.0f, 0.0f }));
}

// The crown's outline: how far from the axis it reaches at a height (0 its
// base, 1 its top) and in a direction, metres.
struct Crown {
    f32 base { 0.0f };
    f32 height { 1.0f };
    f32 radius { 1.0f };
    f32 peak { 0.5f }; // where it is widest
    f32 full { 0.5f };
    f32 lumps { 0.0f };
    f32 phase[4] {};

    f32 profile(f32 up) const {
        const f32 y = glm::clamp(up, 0.0f, 1.0f);
        const f32 at = y < peak ? 0.5f * y / peak
                                : 0.5f + 0.5f * (y - peak) / (1.0f - peak);
        return dmath::pow(glm::max(dmath::sin(core::kPi * at), 0.0f), full);
    }
    f32 reach(f32 up, f32 azimuth) const {
        const f32 lump =
            0.45f * dmath::sin(2.0f * azimuth + phase[0] + 3.0f * up) +
            0.35f * dmath::sin(3.0f * azimuth + phase[1] - 5.0f * up) +
            0.20f * dmath::sin(5.0f * azimuth + phase[2] + 9.0f * up);
        return radius * profile(up) * (1.0f + lumps * lump);
    }
};

Crown crownOf(const TreeSpeciesParams& s, f32 height, HashRng& rng) {
    Crown crown;
    crown.base = height * s.crownBase * (0.85f + 0.3f * rng.next());
    crown.height = height - crown.base;
    crown.radius = 0.5f * height * s.crownWidth * (0.9f + 0.2f * rng.next());
    crown.peak = glm::clamp(s.crownPeak, 0.05f, 0.95f);
    crown.full = glm::clamp(s.crownFull, 0.05f, 2.0f);
    crown.lumps = s.crownLumps;
    for (f32& phase : crown.phase) {
        phase = rng.next() * core::kTau;
    }
    return crown;
}

void addNode(vector<WoodNode>& wood, u32 parent, const Vec3& position,
             const Vec3& direction, u8 order) {
    wood[parent].childCount += 1;
    wood.push_back({ .position = position,
                     .parent = static_cast<i32>(parent),
                     .direction = direction,
                     .order = order });
}

// The trunk, from the ground to where the crown takes it apart. Returns how
// many nodes it has.
u32 growTrunk(vector<WoodNode>& wood, const Crown& crown,
              const TreeSpeciesParams& s, f32 step, HashRng& rng) {
    wood.push_back({});
    const f32 top = crown.base + crown.height * glm::clamp(s.leader, 0.0f, 0.97f);
    Vec3 heading = unitOr(Vec3 { rng.spread() * s.lean, 1.0f,
                                 rng.spread() * s.lean },
                          Vec3 { 0.0f, 1.0f, 0.0f });
    Vec3 drift { 0.0f };
    while (wood.back().position.y < top && wood.size() < 200) {
        // A slow drift, called back to the vertical: a trunk sways, it does
        // not shake.
        drift = drift * 0.8f + Vec3 { rng.spread(), 0.0f, rng.spread() } *
                                   (0.16f * s.wander);
        const Vec3 lean { heading.x, 0.0f, heading.z };
        heading = unitOr(heading + drift - lean * 0.12f +
                             Vec3 { 0.0f, 0.15f, 0.0f },
                         Vec3 { 0.0f, 1.0f, 0.0f });
        addNode(wood, static_cast<u32>(wood.size()) - 1,
                wood.back().position + heading * step, heading, 0);
    }
    return static_cast<u32>(wood.size());
}

// Space colonization from the wood that stands. Each point remembers its
// nearest wood and only looks at what grew since.
void colonize(vector<WoodNode>& wood, vector<Vec3>& points, u32 trunkNodes,
              const TreeSpeciesParams& s, f32 crownBase, f32 step,
              HashRng& rng) {
    struct Nearest {
        u32 node { 0 };
        f32 distance2 { 1e18f };
    };
    vector<Nearest> nearest(points.size());
    const f32 kill = step * 1.7f;
    u32 seen = 0;
    vector<Vec3> pull;
    vector<u32> pulls;
    // A trunk lets out a limb here and there, not at each step.
    vector<u8> bud(wood.size(), 0);
    f32 since = 0.0f;
    for (u32 n = 1; n < trunkNodes; ++n) {
        since += rng.next() * 0.8f + 0.3f;
        const bool top = n + 1 == trunkNodes;
        if (top || (since > 1.4f && wood[n].position.y > crownBase * 0.92f)) {
            bud[n] = 1;
            since = 0.0f;
        }
    }
    for (u32 round = 0; round < 90 && !points.empty(); ++round) {
        const u32 count = static_cast<u32>(wood.size());
        bud.resize(count, 1);
        for (size_t i = 0; i < points.size(); ++i) {
            for (u32 n = seen; n < count; ++n) {
                if (bud[n] == 0) {
                    continue;
                }
                const Vec3 to = points[i] - wood[n].position;
                const f32 d2 = glm::dot(to, to);
                if (d2 < nearest[i].distance2) {
                    nearest[i] = { n, d2 };
                }
            }
        }
        seen = count;
        // What the wood has reached pulls no more.
        size_t kept = 0;
        for (size_t i = 0; i < points.size(); ++i) {
            if (nearest[i].distance2 >= kill * kill) {
                points[kept] = points[i];
                nearest[kept] = nearest[i];
                ++kept;
            }
        }
        points.resize(kept);
        nearest.resize(kept);
        pull.assign(count, Vec3 { 0.0f });
        pulls.assign(count, 0u);
        for (size_t i = 0; i < points.size(); ++i) {
            const u32 n = nearest[i].node;
            pull[n] += (points[i] - wood[n].position) /
                       std::sqrt(nearest[i].distance2);
            pulls[n] += 1;
        }
        for (u32 n = 0; n < count; ++n) {
            const u32 most = n < trunkNodes ? 2u : 3u;
            if (pulls[n] == 0 || wood[n].childCount >= most) {
                continue;
            }
            const Vec3 aim = unitOr(pull[n], wood[n].direction);
            // A continuation keeps its heading, a side branch takes off.
            const bool side = wood[n].childCount > 0 || n < trunkNodes;
            // No wood grows back on its steps: what is behind is another
            // branch's to reach, or nobody's.
            if (glm::dot(aim, wood[n].direction) < (side ? -0.35f : 0.25f)) {
                continue;
            }
            const f32 inertia = side ? 0.25f : 0.95f;
            const Vec3 jitter { rng.spread(), rng.spread(), rng.spread() };
            const Vec3 heading =
                unitOr(aim + wood[n].direction * inertia +
                           Vec3 { 0.0f, s.rise, 0.0f } +
                           jitter * (0.6f * s.wander),
                       aim);
            addNode(wood, n, wood[n].position + heading * step, heading,
                    static_cast<u8>(
                        glm::min<u32>(wood[n].order + (side ? 1u : 0u), 250u)));
        }
        if (wood.size() == count) {
            break; // every point left hangs on wood that is full
        }
    }
}

// How many twigs each piece of wood bears, itself included when it is one.
vector<u32> twigsBorne(const vector<WoodNode>& wood) {
    vector<u32> borne(wood.size(), 0);
    for (size_t n = wood.size(); n-- > 0;) {
        borne[n] = glm::max(borne[n], 1u);
        if (wood[n].parent >= 0) {
            borne[static_cast<size_t>(wood[n].parent)] +=
                wood[n].childCount == 0 ? 1u : borne[n];
        }
    }
    return borne;
}

// Leonardo's rule, near enough: the section of a branch is that of the twigs
// it bears. Read from the top down, the foot has the species' girth.
void setRadii(vector<WoodNode>& wood, const vector<u32>& borne,
              f32 trunkRadius, f32 height, f32 thinning) {
    const f32 pipe = 1.0f / glm::clamp(thinning, 1.0f, 4.0f);
    const f32 all = static_cast<f32>(borne[0]);
    for (size_t n = 0; n < wood.size(); ++n) {
        const f32 share = static_cast<f32>(borne[n]) / all;
        const f32 taper =
            1.0f - 0.35f * glm::clamp(wood[n].position.y / height, 0.0f, 1.0f);
        wood[n].radius = trunkRadius * dmath::pow(share, pipe) * taper *
                         (wood[n].childCount == 0 ? 0.5f : 1.0f);
        if (wood[n].parent > 0) { // a limb that hangs does not swell again
            wood[n].radius = glm::min(
                wood[n].radius,
                wood[static_cast<size_t>(wood[n].parent)].radius);
        }
    }
}

// How open to the sky each sprig is, and which way its part of the crown
// faces. A coarse grid counts the sprigs; what lies upward and outward of one
// shades it.
void lightSprigs(vector<Sprig>& sprigs, const Vec3& heart, f32 cell) {
    if (sprigs.empty()) {
        return;
    }
    Vec3 lo { 1e9f };
    Vec3 hi { -1e9f };
    const auto middle = [](const Sprig& s) {
        return s.foot + s.along * (0.5f * s.length);
    };
    for (const Sprig& s : sprigs) {
        lo = glm::min(lo, middle(s));
        hi = glm::max(hi, middle(s));
    }
    lo -= Vec3 { cell };
    const glm::ivec3 size =
        glm::ivec3(glm::floor((hi - lo) / cell)) + glm::ivec3 { 2 };
    vector<f32> grid(static_cast<size_t>(size.x) *
                         static_cast<size_t>(size.y) *
                         static_cast<size_t>(size.z),
                     0.0f);
    const auto at = [&](const Vec3& p) -> f32* {
        const glm::ivec3 c = glm::ivec3(glm::floor((p - lo) / cell));
        if (glm::any(glm::lessThan(c, glm::ivec3 { 0 })) ||
            glm::any(glm::greaterThanEqual(c, size))) {
            return nullptr;
        }
        return &grid[(static_cast<size_t>(c.y) * static_cast<size_t>(size.z) +
                      static_cast<size_t>(c.z)) *
                         static_cast<size_t>(size.x) +
                     static_cast<size_t>(c.x)];
    };
    for (const Sprig& s : sprigs) {
        if (f32* here = at(middle(s))) {
            *here += s.length * s.length;
        }
    }
    const f32 perCell = 1.0f / (cell * cell);
    for (Sprig& s : sprigs) {
        const Vec3 p = middle(s);
        const Vec3 out = unitOr(Vec3 { p.x - heart.x, 0.0f, p.z - heart.z },
                                Vec3 { 1.0f, 0.0f, 0.0f });
        const Vec3 up { 0.0f, 1.0f, 0.0f };
        f32 open = 0.0f;
        const Vec3 rays[3] { up, glm::normalize(up + out), out };
        const f32 weights[3] { 0.4f, 0.35f, 0.25f };
        for (u32 r = 0; r < 3; ++r) {
            f32 through = 0.0f;
            for (u32 k = 1; k <= 6; ++k) {
                const f32* there =
                    at(p + rays[r] * (cell * static_cast<f32>(k)));
                if (there == nullptr) {
                    break;
                }
                through += *there * perCell;
            }
            open += weights[r] * dmath::exp(-0.55f * through);
        }
        s.open = open;
        // The way out of the crowd: away from the sprigs round about.
        Vec3 crowd { 0.0f };
        f32 mass = 0.0f;
        for (const Sprig& other : sprigs) {
            const Vec3 to = middle(other) - p;
            const f32 near = 1.0f - glm::dot(to, to) / (9.0f * cell * cell);
            if (near > 0.0f) {
                crowd += to * near;
                mass += near;
            }
        }
        const Vec3 away = mass > 0.0f ? -crowd / (mass * cell) : Vec3 { 0.0f };
        s.normal = unitOr(away + unitOr(p - heart, up) * 0.6f + up * 0.25f, up);
    }
}

// The sprigs on the thin wood.
void leaf(GrownPlant& plant, const vector<u32>& borne,
          const TreeSpeciesParams& s, const Crown& crown, HashRng& rng) {
    const vector<WoodNode>& wood = plant.wood;
    const f32 size = s.sprigLength;
    for (size_t n = 1; n < wood.size(); ++n) {
        const WoodNode& node = wood[n];
        const bool tip = node.childCount == 0;
        if (borne[n] > 4 || node.position.y < crown.base * 0.7f) {
            continue;
        }
        const Vec3& from = wood[static_cast<size_t>(node.parent)].position;
        // Per metre of thin wood, so a longer branch bears more of them.
        const f32 run = glm::distance(from, node.position);
        const f32 wanted = s.foliage * (run * 3.0f / size + (tip ? 2.6f : 0.0f));
        const u32 count =
            static_cast<u32>(wanted) +
            (rng.next() < wanted - std::floor(wanted) ? 1u : 0u);
        const Vec3 sideways = anyPerpendicular(node.direction);
        const Vec3 other = glm::cross(node.direction, sideways);
        f32 turn = rng.next() * core::kTau;
        for (u32 i = 0; i < count; ++i) {
            turn += kGoldenAngle;
            const Vec3 round =
                sideways * dmath::cos(turn) + other * dmath::sin(turn);
            const bool end = tip && i == 0;
            Vec3 along = end ? node.direction + round * 0.25f
                             : node.direction * (tip ? 0.75f : 0.45f) + round;
            along.y += 0.18f - s.droop * (0.7f + 0.6f * rng.next());
            Sprig sprig;
            sprig.along = unitOr(along, node.direction);
            sprig.foot = glm::mix(from, node.position,
                                  end ? 1.0f : 0.25f + 0.75f * rng.next());
            sprig.length =
                size * (1.0f + s.sprigVariety * (rng.next() - 0.55f));
            // Flat to the sky more often than not, as a twig lays its leaves.
            const Vec3 level =
                unitOr(glm::cross(sprig.along, Vec3 { 0.0f, 1.0f, 0.0f }),
                       anyPerpendicular(sprig.along));
            const f32 roll = rng.spread() * 1.0f;
            sprig.across = level * dmath::cos(roll) +
                           glm::cross(level, sprig.along) * dmath::sin(roll);
            sprig.tint = rng.next();
            sprig.key = hashU32(static_cast<u32>(plant.sprigs.size()) ^
                                0x3f84d5b5u);
            plant.sprigs.push_back(sprig);
        }
    }
    lightSprigs(plant.sprigs,
                Vec3 { 0.0f, crown.base + crown.height * 0.4f, 0.0f },
                size * 0.8f);
}

// A sprig's card: two quads that bend under their weight near the eye, one
// further off. The corner of the picture and a number that tells the card
// from its neighbours ride the uv (PropEncoding.hpp).
void appendSprig(MeshData& mesh, const Sprig& s, f32 width, f32 grown,
                 u32 bends, i32 slot, u32 number) {
    const f32 length = s.length * grown;
    const f32 half = 0.5f * width * length;
    const Vec3 face = glm::cross(s.across, s.along);
    // Lit mostly as its part of the crown, a little as the card it is.
    const Vec3 normal =
        unitOr(s.normal + face * (glm::dot(face, s.normal) < 0.0f ? -0.45f
                                                                  : 0.45f),
               s.normal);
    // The leaf's own colour comes from its species at draw time: the vertex
    // carries the shade of the crown and a slight turn of hue.
    const f32 shade = glm::mix(0.34f, 1.12f, s.open);
    const Vec3 colour =
        shade * glm::mix(Vec3 { 0.90f, 0.97f, 0.88f },
                         Vec3 { 1.12f, 1.05f, 1.02f }, s.tint);
    const u32 first = static_cast<u32>(mesh.vertices.size());
    for (u32 row = 0; row <= bends; ++row) {
        const f32 v = static_cast<f32>(row) / static_cast<f32>(bends);
        const Vec3 sag { 0.0f, -0.16f * length * v * v, 0.0f };
        const Vec3 at = s.foot + s.along * (length * v) + sag;
        for (const f32 side : { 0.0f, 1.0f }) {
            mesh.vertices.push_back(
                { at + s.across * (half * (side * 2.0f - 1.0f)), normal,
                  propenc::sprigUv(slot, number, side, v), colour });
        }
    }
    for (u32 row = 0; row < bends; ++row) {
        const u32 at = first + row * 2;
        for (const u32 i : { at, at + 1, at + 3, at, at + 3, at + 2 }) {
            mesh.indices.push_back(i);
        }
    }
}

// A conifer: one trunk to the very top, and round it storeys of limbs, each
// shorter than the one below. A limb is a gentle arc, down then up again, and
// its sprays lie on both sides of it, flat, like the barbs of a feather.
void growConifer(GrownPlant& plant, const TreeSpeciesParams& s,
                 const Crown& crown, HashRng& rng) {
    vector<WoodNode>& wood = plant.wood;
    const f32 step = plant.step;
    wood.push_back({});
    Vec3 heading = unitOr(Vec3 { rng.spread() * 0.3f * s.lean, 1.0f,
                                 rng.spread() * 0.3f * s.lean },
                          Vec3 { 0.0f, 1.0f, 0.0f });
    while (wood.back().position.y < plant.height && wood.size() < 120) {
        heading = unitOr(heading +
                             Vec3 { rng.spread(), 0.0f, rng.spread() } *
                                 (0.05f * s.wander) -
                             Vec3 { heading.x, 0.0f, heading.z } * 0.2f,
                         heading);
        addNode(wood, static_cast<u32>(wood.size()) - 1,
                wood.back().position + heading * step, heading, 0);
    }
    const u32 trunk = static_cast<u32>(wood.size());
    const auto bearer = [&](f32 y) {
        u32 n = 1;
        while (n + 1 < trunk && wood[n].position.y < y) {
            ++n;
        }
        return n;
    };
    f32 turn = rng.next() * core::kTau;
    f32 y = crown.base;
    while (y < plant.height - 0.35f * s.storey) {
        const f32 up = (y - crown.base) / crown.height;
        // Storeys draw closer toward the top, where the tree is young.
        const f32 rise = s.storey * glm::mix(1.15f, 0.5f, up) *
                         (0.8f + 0.4f * rng.next());
        const u32 limbs = glm::max(
            3u, static_cast<u32>(s.storeyLimbs * glm::mix(1.0f, 0.75f, up) +
                                 rng.next()));
        turn += kGoldenAngle;
        for (u32 i = 0; i < limbs; ++i) {
            const f32 azimuth =
                turn + core::kTau * (static_cast<f32>(i) + 0.35f * rng.spread()) /
                           static_cast<f32>(limbs);
            const f32 length =
                glm::max(crown.reach(up, azimuth) * (0.78f + 0.3f * rng.next()),
                         0.3f * s.sprigLength);
            const u32 from = bearer(y + 0.5f * rise * rng.spread());
            const f32 angle =
                glm::radians(glm::mix(s.limbAngle, s.limbAngleTop,
                                      dmath::pow(up, 1.4f)) +
                             6.0f * rng.spread());
            const Vec3 outward { dmath::cos(azimuth), 0.0f,
                                 dmath::sin(azimuth) };
            const u32 steps =
                glm::clamp(static_cast<u32>(length / (1.4f * step)), 1u, 6u);
            const f32 stride = length / static_cast<f32>(steps);
            u32 at = from;
            for (u32 k = 0; k < steps; ++k) {
                const f32 t = (static_cast<f32>(k) + 0.5f) /
                              static_cast<f32>(steps);
                // It sags under its weight, then its young end seeks light.
                const f32 pitch = angle - 0.30f * dmath::sin(core::kPi * t) *
                                              (1.0f - up) +
                                  s.limbCurl * t * t;
                const Vec3 way = unitOr(
                    outward * dmath::cos(pitch) +
                        Vec3 { 0.0f, dmath::sin(pitch), 0.0f } +
                        Vec3 { rng.spread(), rng.spread(), rng.spread() } *
                            (0.12f * s.wander),
                    outward);
                addNode(wood, at, wood[at].position + way * stride, way, 1);
                at = static_cast<u32>(wood.size()) - 1;
            }
            // The sprays: in pairs along the limb, longest at its middle,
            // and one that ends it.
            const f32 gap = 0.34f * s.sprigLength / glm::max(s.foliage, 0.1f);
            const f32 first = glm::clamp(s.bare, 0.0f, 0.9f) * length;
            f32 side = rng.next() < 0.5f ? -1.0f : 1.0f;
            for (f32 along = first + gap * rng.next(); along < length;
                 along += gap * (0.75f + 0.5f * rng.next())) {
                const f32 t = along / length;
                const u32 k = glm::min(static_cast<u32>(t * steps), steps - 1);
                const u32 node = static_cast<u32>(wood.size()) - steps + k;
                const WoodNode& tip = wood[node];
                const Vec3& foot =
                    wood[static_cast<size_t>(tip.parent)].position;
                Sprig sprig;
                sprig.foot = glm::mix(foot, tip.position,
                                      t * static_cast<f32>(steps) -
                                          static_cast<f32>(k));
                side = -side;
                const Vec3 flat =
                    unitOr(glm::cross(tip.direction,
                                      Vec3 { 0.0f, 1.0f, 0.0f }),
                           Vec3 { 1.0f, 0.0f, 0.0f });
                const bool end = along + gap * 0.8f >= length;
                Vec3 way = end ? tip.direction
                               : flat * side + tip.direction * 0.9f;
                way.y -= s.droop * (0.6f + 0.8f * rng.next());
                sprig.along = unitOr(way, tip.direction);
                const Vec3 level =
                    unitOr(glm::cross(sprig.along, Vec3 { 0.0f, 1.0f, 0.0f }),
                           flat);
                const f32 roll = (0.55f + 0.5f * s.droop) * rng.spread();
                sprig.across =
                    level * dmath::cos(roll) +
                    glm::cross(level, sprig.along) * dmath::sin(roll);
                sprig.length =
                    s.sprigLength * (0.8f + 0.35f * rng.next()) *
                    glm::mix(1.0f, 0.55f, up) *
                    glm::clamp(length / s.sprigLength, 0.55f, 1.0f);
                sprig.tint = rng.next();
                sprig.key =
                    hashU32(static_cast<u32>(plant.sprigs.size()) ^ 0x3f84d5b5u);
                plant.sprigs.push_back(sprig);
            }
        }
        y += rise;
    }
    // The shoot at the top, dressed like the rest: a few sprays round it.
    for (u32 i = 0; i < 5; ++i) {
        const f32 azimuth = turn + kGoldenAngle * static_cast<f32>(i);
        const Vec3 out { dmath::cos(azimuth), 0.0f, dmath::sin(azimuth) };
        Sprig sprig;
        sprig.along = unitOr(out * (i == 0 ? 0.05f : 0.6f) +
                                 Vec3 { 0.0f, 1.0f, 0.0f }, out);
        sprig.across = unitOr(glm::cross(sprig.along, out),
                              anyPerpendicular(sprig.along));
        if (i == 0) {
            sprig.across = anyPerpendicular(sprig.along);
        }
        sprig.foot = wood[trunk - 1].position -
                     Vec3 { 0.0f, 0.18f * s.sprigLength *
                                      static_cast<f32>(i), 0.0f };
        sprig.length = 0.5f * s.sprigLength;
        sprig.tint = rng.next();
        sprig.key =
            hashU32(static_cast<u32>(plant.sprigs.size()) ^ 0x3f84d5b5u);
        plant.sprigs.push_back(sprig);
    }
    // A trunk that thins evenly to nothing, limbs by their length.
    const f32 top = wood[trunk - 1].position.y;
    for (u32 n = 0; n < trunk; ++n) {
        wood[n].radius = glm::max(
            plant.trunkRadius *
                dmath::pow(1.0f - 0.97f * wood[n].position.y / top, 0.9f),
            0.012f);
    }
    for (u32 n = trunk; n < wood.size(); ++n) {
        const WoodNode& from = wood[static_cast<size_t>(wood[n].parent)];
        wood[n].radius =
            static_cast<u32>(wood[n].parent) < trunk
                ? glm::min(0.22f * from.radius, 0.12f * plant.trunkRadius)
                : 0.68f * from.radius;
    }
    // Each storey stands under the ones above: lit from its own axis.
    lightSprigs(plant.sprigs, Vec3 { 0.0f, 0.5f * plant.height, 0.0f },
                0.8f * s.sprigLength);
    for (Sprig& sprig : plant.sprigs) {
        const Vec3 out { sprig.foot.x, 0.0f, sprig.foot.z };
        sprig.normal = unitOr(unitOr(out, Vec3 { 0.0f, 1.0f, 0.0f }) * 0.75f +
                                  Vec3 { 0.0f, 0.75f, 0.0f } +
                                  sprig.normal * 0.4f,
                              Vec3 { 0.0f, 1.0f, 0.0f });
    }
}

// A shrub: no trunk, a sheaf of stems out of one foot, each arching outward
// and forking on its way. The leaves reach nearly to the ground.
void growShrub(GrownPlant& plant, const TreeSpeciesParams& s,
               const Crown& crown, HashRng& rng) {
    vector<WoodNode>& wood = plant.wood;
    wood.push_back({});
    const u32 stems = glm::max(3u, static_cast<u32>(9.0f * s.branching *
                                                    (0.8f + 0.4f * rng.next())));
    const f32 turn = rng.next() * core::kTau;
    struct Shoot {
        u32 from;
        Vec3 way;
        f32 length;
        u8 order;
    };
    vector<Shoot> shoots;
    for (u32 i = 0; i < stems; ++i) {
        const f32 azimuth = turn + kGoldenAngle * static_cast<f32>(i);
        // The first stand upright, the last lie almost flat.
        const f32 out = std::sqrt((static_cast<f32>(i) + 0.4f) /
                                  static_cast<f32>(stems));
        const f32 reach = crown.reach(0.5f, azimuth);
        const Vec3 aim { dmath::cos(azimuth) * out * reach,
                         plant.height * (1.0f - 0.55f * out * out) *
                             (0.85f + 0.25f * rng.next()),
                         dmath::sin(azimuth) * out * reach };
        shoots.push_back({ 0, unitOr(aim, Vec3 { 0.0f, 1.0f, 0.0f }),
                           glm::length(aim), 1 });
    }
    for (size_t i = 0; i < shoots.size() && wood.size() < 400; ++i) {
        const Shoot shoot = shoots[i];
        const u32 steps = glm::clamp(
            static_cast<u32>(shoot.length / (1.6f * plant.step)), 2u, 7u);
        const f32 stride = shoot.length / static_cast<f32>(steps);
        Vec3 heading = shoot.way;
        u32 at = shoot.from;
        for (u32 k = 0; k < steps; ++k) {
            heading = unitOr(heading +
                                 Vec3 { rng.spread(), rng.spread(),
                                        rng.spread() } * (0.45f * s.wander) +
                                 Vec3 { 0.0f, s.rise, 0.0f } * 0.25f,
                             heading);
            addNode(wood, at, wood[at].position + heading * stride, heading,
                    shoot.order);
            at = static_cast<u32>(wood.size()) - 1;
            wood[at].position.y = glm::max(wood[at].position.y, 0.02f);
            if (shoot.order < 3 && k > 0 && k + 1 < steps &&
                rng.next() < 0.75f) {
                const Vec3 side = anyPerpendicular(heading);
                const f32 round = rng.next() * core::kTau;
                const Vec3 off = side * dmath::cos(round) +
                                 glm::cross(heading, side) * dmath::sin(round);
                const f32 left = static_cast<f32>(steps - k) /
                                 static_cast<f32>(steps);
                shoots.push_back(
                    { at,
                      unitOr(heading + off * 0.85f +
                                 Vec3 { 0.0f, s.rise, 0.0f },
                             heading),
                      shoot.length * left * (0.55f + 0.35f * rng.next()),
                      static_cast<u8>(shoot.order + 1) });
            }
        }
    }
    const vector<u32> borne = twigsBorne(wood);
    setRadii(wood, borne, plant.trunkRadius, plant.height, s.thinning);
    // The foot is where the stems part, not a trunk.
    wood[0].radius = 0.6f * plant.trunkRadius;
    Crown whole = crown;
    whole.base = 0.12f * plant.height;
    whole.height = plant.height;
    leaf(plant, borne, s, whole, rng);
}

} // namespace

f32 treeSuits(const TreeHabitat& habitat, f32 temperature, f32 wetness,
              f32 altitude) {
    // Full inside its bounds, gone a margin past them.
    const auto fit = [](const Vec2& bounds, f32 value, f32 margin) {
        const f32 past = glm::max(bounds.x - value, value - bounds.y);
        return glm::clamp(1.0f - past / margin, 0.0f, 1.0f);
    };
    return habitat.abundance * fit(habitat.temperature, temperature, 0.15f) *
           fit(habitat.wetness, wetness, 0.15f) *
           fit(habitat.altitude, altitude, 0.06f);
}

namespace {

GrownPlant grow(u32 seed, const TreeSpeciesParams& s) {
    HashRng rng { hashU32(seed ^ 0x7c3a19e5u) };
    GrownPlant plant;
    const f32 size = 1.0f - glm::clamp(s.heightVariety, 0.0f, 0.8f) * rng.next();
    plant.height = s.height * size;
    // A smaller tree is more slender than its size alone would make it.
    plant.trunkRadius = s.trunkRadius * dmath::pow(size, 1.3f);
    const Crown crown = crownOf(s, plant.height, rng);
    plant.crownBase = crown.base;
    plant.step = glm::clamp(
        plant.height / (26.0f * glm::clamp(s.fineness, 0.4f, 2.5f)), 0.03f,
        1.2f);
    if (s.habit == TreeHabit::Conifer) {
        growConifer(plant, s, crown, rng);
        return plant;
    }
    if (s.habit == TreeHabit::Shrub) {
        growShrub(plant, s, crown, rng);
        return plant;
    }
    const u32 trunkNodes = growTrunk(plant.wood, crown, s, plant.step, rng);

    // The points to reach, as many as the crown has room for, more of them
    // near its outline: that is where a tree puts its leaves.
    const f32 cells = crown.radius * crown.radius * crown.height /
                      (plant.step * plant.step * plant.step);
    const u32 wanted = static_cast<u32>(
        glm::clamp(5.2f * s.branching * dmath::pow(cells, 0.55f), 40.0f, 1600.0f));
    vector<Vec3> points;
    points.reserve(wanted);
    const Vec3 axis = plant.wood.back().position;
    for (u32 tries = 0; points.size() < wanted && tries < wanted * 20u; ++tries) {
        const f32 up = rng.next();
        const f32 azimuth = rng.next() * core::kTau;
        const f32 out = dmath::pow(rng.next(), 0.38f);
        const f32 profile = crown.profile(up);
        if (rng.next() > profile) {
            continue;
        }
        const f32 reach = crown.reach(up, azimuth) * out;
        const f32 y = crown.base + up * crown.height;
        const f32 lean = glm::clamp(y / glm::max(axis.y, 0.1f), 0.0f, 1.0f);
        points.push_back({ axis.x * lean + dmath::cos(azimuth) * reach, y,
                           axis.z * lean + dmath::sin(azimuth) * reach });
    }
    colonize(plant.wood, points, trunkNodes, s, crown.base, plant.step, rng);

    const vector<u32> borne = twigsBorne(plant.wood);
    setRadii(plant.wood, borne, plant.trunkRadius, plant.height, s.thinning);
    leaf(plant, borne, s, crown, rng);
    return plant;
}

} // namespace

GrownPlant growPlant(u32 seed, const TreeSpeciesParams& s) {
    GrownPlant plant = grow(seed, s);
    if (s.lightSeeking > 0.0f) {
        // Where little light comes a sprig may not be; the crown is judged
        // as it grew, so what is taken away lights nothing.
        std::erase_if(plant.sprigs, [&](const Sprig& sprig) {
            HashRng rng { hashU32(sprig.key ^ 0x51ab3e77u) };
            const f32 shade = 1.0f - sprig.open * (0.6f + 0.4f * sprig.normal.y);
            return rng.next() < glm::clamp(s.lightSeeking, 0.0f, 1.0f) *
                                    glm::smoothstep(0.25f, 0.95f, shade);
        });
    }
    std::stable_sort(
        plant.sprigs.begin(), plant.sprigs.end(),
        [](const Sprig& a, const Sprig& b) { return a.key < b.key; });
    return plant;
}

namespace {

// The crown as a few balls.
struct Lump {
    Vec3 centre { 0.0f };
    f32 radius { 0.0f };
};
vector<Lump> crownLumps(const GrownPlant& plant, const TreeSpeciesParams& s,
                        u32 balls) {
    // Balls set as far from one another as they go, each as large as the
    // sprigs nearest to it are spread.
    const auto middle = [](const Sprig& sprig) {
        return sprig.foot + sprig.along * (0.5f * sprig.length);
    };
    vector<Vec3> centres;
    vector<f32> away(plant.sprigs.size(), 1e18f);
    for (u32 b = 0; b < balls && b < plant.sprigs.size(); ++b) {
        size_t next = 0;
        for (size_t i = 1; b > 0 && i < away.size(); ++i) {
            next = away[i] > away[next] ? i : next;
        }
        centres.push_back(middle(plant.sprigs[next]));
        for (size_t i = 0; i < away.size(); ++i) {
            const Vec3 to = middle(plant.sprigs[i]) - centres.back();
            away[i] = glm::min(away[i], glm::dot(to, to));
        }
    }
    vector<Vec3> sum(centres.size(), Vec3 { 0.0f });
    vector<f32> spread(centres.size(), 0.0f);
    vector<u32> count(centres.size(), 0);
    vector<u32> own(plant.sprigs.size(), 0);
    for (size_t i = 0; i < own.size(); ++i) {
        const Vec3 p = middle(plant.sprigs[i]);
        f32 best = 1e18f;
        for (u32 c = 0; c < centres.size(); ++c) {
            const f32 d2 = glm::dot(p - centres[c], p - centres[c]);
            if (d2 < best) {
                best = d2;
                own[i] = c;
            }
        }
        sum[own[i]] += p;
        count[own[i]] += 1;
    }
    for (size_t c = 0; c < centres.size(); ++c) {
        centres[c] = sum[c] / static_cast<f32>(glm::max(count[c], 1u));
    }
    for (size_t i = 0; i < own.size(); ++i) {
        const Vec3 to = middle(plant.sprigs[i]) - centres[own[i]];
        spread[own[i]] += glm::dot(to, to);
    }
    vector<Lump> out;
    for (u32 c = 0; c < centres.size(); ++c) {
        out.push_back(
            { centres[c],
              1.15f * std::sqrt(spread[c] /
                                static_cast<f32>(glm::max(count[c], 1u))) +
                  0.25f * s.sprigLength });
    }
    return out;
}

// The stylized crown: solid lumps, lit as one mass that swells here and there.
void appendSolidCrown(MeshData& mesh, const GrownPlant& plant,
                      const TreeSpeciesParams& s, u32 seed, u32 detail) {
    const vector<Lump> lumps = crownLumps(
        plant, s, static_cast<u32>(glm::clamp(s.solidLumps, 1, 40)));
    Vec3 heart { 0.0f };
    for (const Lump& lump : lumps) {
        heart += lump.centre / static_cast<f32>(lumps.size());
    }
    for (u32 c = 0; c < lumps.size(); ++c) {
        const Lump& lump = lumps[c];
        HashRng rng { hashU32(seed ^ (0x51bd1e95u + c)) };
        const Vec3 colour =
            s.leafColour * glm::mix(Vec3 { 0.9f, 0.95f, 0.88f },
                                    Vec3 { 1.12f, 1.05f, 1.02f }, rng.next());
        const size_t first = mesh.vertices.size();
        appendBlob(mesh, hashU32(seed ^ (0xb10bca57u + c)), lump.centre,
                   1.25f * s.solidSize * lump.radius, 0.10f, colour,
                   glm::min(detail, 2u));
        for (size_t i = first; i < mesh.vertices.size(); ++i) {
            MeshVertex& v = mesh.vertices[i];
            v.position.y = lump.centre.y +
                           (v.position.y - lump.centre.y) * s.solidFlatten;
            const Vec3 up { 0.0f, 1.0f, 0.0f };
            v.normal = unitOr(unitOr(v.position - lump.centre, up) +
                                  0.65f * unitOr(v.position - heart, up),
                              up);
            const f32 high =
                glm::clamp(v.position.y / plant.height, 0.0f, 1.0f);
            v.color *= 0.8f + 0.45f * high;
            v.uv = { 0.5f + 0.4f * high, high };
        }
    }
}

} // namespace

MeshData plantMesh(const GrownPlant& plant, const TreeSpeciesParams& s,
                   u32 seed, u32 detail, i32 leafSlot) {
    MeshData mesh;
    const WoodStyle style { .segment = plant.step,
                            .tubeSides = s.woodSides,
                            .curvePreserve = s.woodBends,
                            .curveSubdiv = s.woodCurves,
                            .pathJitter = s.woodKinks,
                            .ringIrregularity = s.woodUneven,
                            .sideMinFraction = 0.4f,
                            .flareAmount = s.flare,
                            .flareHeight = s.flareHeight * plant.trunkRadius,
                            .flareLobes = s.flareLobes,
                            .thinnest = { 0.16f * plant.trunkRadius + 0.02f,
                                          0.07f * plant.trunkRadius + 0.01f,
                                          0.03f * plant.trunkRadius + 0.004f },
                            .knotsAbove = 0.3f * plant.trunkRadius,
                            .runScale = 1.5f,
                            .colour = Vec3 { 0.085f, 0.060f, 0.040f } };
    appendWood(mesh, plant.wood, detail, style, seed);
    // Wind and height for the wood; in the shade of the crown it darkens.
    for (MeshVertex& v : mesh.vertices) {
        const f32 up = glm::clamp(v.position.y / plant.height, 0.0f, 1.0f);
        const f32 inside = glm::smoothstep(plant.crownBase * 0.9f,
                                           plant.crownBase * 1.25f,
                                           v.position.y);
        v.uv = { up * 0.30f, propenc::kBarkUvY };
        v.color *= 1.0f - 0.45f * inside;
    }
    if (s.solid) {
        appendSolidCrown(mesh, plant, s, seed, detail);
        for (MeshVertex& v : mesh.vertices) {
            v.position /= metresPerUnit(s.habit);
        }
        return mesh;
    }
    // Fewer sprigs further off, each larger by as much: the crown keeps its
    // mass.
    constexpr f32 kKept[4] { 0.16f, 0.42f, 1.0f, 1.0f };
    constexpr f32 kGrown[4] { 2.0f, 1.42f, 1.0f, 1.0f };
    const u32 level = glm::min(detail, 3u);
    const u32 count = glm::max(
        static_cast<u32>(static_cast<f32>(plant.sprigs.size()) * kKept[level]),
        glm::min<u32>(static_cast<u32>(plant.sprigs.size()), 12u));
    for (u32 i = 0; i < count; ++i) {
        Sprig sprig = plant.sprigs[i];
        // A larger card stays centred where the sprigs it stands for were.
        sprig.foot -= sprig.along *
                      (0.35f * sprig.length * (kGrown[level] - 1.0f));
        appendSprig(mesh, sprig, s.sprigWidth, kGrown[level],
                    level >= 2 ? 2u : 1u, leafSlot, i);
    }
    for (MeshVertex& v : mesh.vertices) {
        v.position /= metresPerUnit(s.habit);
    }
    return mesh;
}

MeshData plantShadowProxy(const GrownPlant& plant, const TreeSpeciesParams& s,
                          u32 seed, u32 balls) {
    MeshData mesh;
    if (s.habit == TreeHabit::Shrub) {
        balls = glm::min(balls, 7u);
    } else {
        appendWood(mesh, plant.wood, 0,
               { .segment = plant.step,
                 .tubeSides = 5,
                 .flareAmount = 0.0f,
                 .thinnest = { 0.2f * plant.trunkRadius + 0.02f, 0.0f, 0.0f },
                 .runScale = 2.5f },
               seed);
    }
    const vector<Lump> lumps = crownLumps(plant, s, balls);
    for (u32 c = 0; c < lumps.size(); ++c) {
        appendBlob(mesh, hashU32(seed ^ (0xb10bca57u + c)), lumps[c].centre,
                   lumps[c].radius, 0.12f, s.leafColour, 0);
    }
    for (MeshVertex& v : mesh.vertices) {
        v.position /= metresPerUnit(s.habit);
    }
    return mesh;
}

// --- The picture of a sprig ------------------------------------------------

namespace {

struct Canvas {
    u32 size;
    vector<u8> pixels;

    void blend(i32 x, i32 y, f32 cover, f32 shade, f32 twig) {
        if (x < 0 || y < 0 || x >= static_cast<i32>(size) ||
            y >= static_cast<i32>(size) || cover <= 0.0f) {
            return;
        }
        u8* texel = &pixels[(static_cast<size_t>(y) * size +
                             static_cast<size_t>(x)) * 4];
        const f32 c = glm::min(cover, 1.0f);
        const auto over = [&](u8& under, f32 value) {
            under = static_cast<u8>(glm::clamp(
                glm::mix(static_cast<f32>(under), value * 255.0f, c), 0.0f,
                255.0f));
        };
        if (texel[3] == 0) { // no dark fringe from the empty picture
            texel[0] = static_cast<u8>(glm::clamp(shade, 0.0f, 1.0f) * 255.0f);
            texel[1] = static_cast<u8>(twig * 255.0f);
        } else {
            over(texel[0], glm::clamp(shade, 0.0f, 1.0f));
            over(texel[1], twig);
        }
        texel[3] = glm::max(texel[3], static_cast<u8>(c * 255.0f));
    }

    void twig(const Vec2& a, const Vec2& b, f32 half) {
        const f32 px = static_cast<f32>(size);
        const Vec2 lo = glm::min(a, b) - Vec2 { half + 2.0f / px };
        const Vec2 hi = glm::max(a, b) + Vec2 { half + 2.0f / px };
        const Vec2 ab = b - a;
        for (i32 y = static_cast<i32>(lo.y * px); y <= static_cast<i32>(hi.y * px); ++y) {
            for (i32 x = static_cast<i32>(lo.x * px); x <= static_cast<i32>(hi.x * px); ++x) {
                const Vec2 p { (static_cast<f32>(x) + 0.5f) / px,
                               (static_cast<f32>(y) + 0.5f) / px };
                const f32 t = glm::clamp(
                    glm::dot(p - a, ab) / glm::max(glm::dot(ab, ab), 1e-8f),
                    0.0f, 1.0f);
                const f32 d = glm::distance(p, a + ab * t);
                blend(x, y, (half - d) * px + 0.5f, 0.45f, 1.0f);
            }
        }
    }

    // A needle, a little lighter toward its point.
    void needle(const Vec2& a, const Vec2& b, f32 half, f32 shade) {
        const f32 px = static_cast<f32>(size);
        const Vec2 lo = glm::min(a, b) - Vec2 { half + 1.5f / px };
        const Vec2 hi = glm::max(a, b) + Vec2 { half + 1.5f / px };
        const Vec2 ab = b - a;
        for (i32 y = static_cast<i32>(lo.y * px); y <= static_cast<i32>(hi.y * px); ++y) {
            for (i32 x = static_cast<i32>(lo.x * px); x <= static_cast<i32>(hi.x * px); ++x) {
                const Vec2 p { (static_cast<f32>(x) + 0.5f) / px,
                               (static_cast<f32>(y) + 0.5f) / px };
                const f32 t = glm::clamp(
                    glm::dot(p - a, ab) / glm::max(glm::dot(ab, ab), 1e-8f),
                    0.0f, 1.0f);
                const f32 d = glm::distance(p, a + ab * t);
                blend(x, y, (half * (1.0f - 0.5f * t) - d) * px + 0.5f,
                      shade + 0.15f * t, 0.0f);
            }
        }
    }

    // A leaf from its stalk's end, along `heading` (radians, 0 = up the rows).
    void leaf(const Vec2& foot, f32 heading, f32 length, f32 width,
              LeafShape shape, f32 shade) {
        const f32 px = static_cast<f32>(size);
        const Vec2 along { dmath::sin(heading), dmath::cos(heading) };
        const Vec2 across { along.y, -along.x };
        const Vec2 middle = foot + along * (0.5f * length);
        const f32 reach = 0.5f * length + width + 1.5f / px;
        for (i32 y = static_cast<i32>((middle.y - reach) * px);
             y <= static_cast<i32>((middle.y + reach) * px); ++y) {
            for (i32 x = static_cast<i32>((middle.x - reach) * px);
                 x <= static_cast<i32>((middle.x + reach) * px); ++x) {
                const Vec2 p { (static_cast<f32>(x) + 0.5f) / px - foot.x,
                               (static_cast<f32>(y) + 0.5f) / px - foot.y };
                const f32 t = glm::dot(p, along) / length;
                const f32 side = glm::dot(p, across);
                if (t <= 0.0f || t >= 1.0f) {
                    continue;
                }
                const f32 half = 0.5f * width * outline(shape, t);
                const f32 cover = (half - std::abs(side)) * px + 0.5f;
                if (cover <= 0.0f) {
                    continue;
                }
                // The vein down the middle, the two halves turned a little
                // apart, a darker rim that parts a leaf from the next.
                const f32 vein =
                    1.0f - glm::smoothstep(0.0f, 0.10f * width,
                                           std::abs(side));
                const f32 rim = glm::smoothstep(
                    0.55f, 1.0f, std::abs(side) / glm::max(half, 1e-5f));
                blend(x, y, cover,
                      shade + 0.12f * vein + (side > 0.0f ? 0.05f : -0.05f) -
                          0.22f * rim - 0.18f * (1.0f - t),
                      0.0f);
            }
        }
    }

    // Half the width at a share of the length, 1 at the widest.
    static f32 outline(LeafShape shape, f32 t) {
        const f32 arc = dmath::sin(core::kPi * t);
        switch (shape) {
        case LeafShape::Lobed:
            return dmath::pow(dmath::sin(core::kPi * dmath::pow(t, 1.35f)),
                              0.6f) *
                   (0.72f + 0.28f * dmath::cos(t * 7.0f * core::kPi));
        case LeafShape::Toothed:
            return dmath::pow(dmath::sin(core::kPi * dmath::pow(t, 0.55f)),
                              0.9f) *
                   (0.93f + 0.07f * dmath::cos(t * 22.0f * core::kPi));
        case LeafShape::Rounded: return dmath::pow(arc, 0.45f);
        case LeafShape::Narrow: return dmath::pow(arc, 0.8f);
        case LeafShape::Ovate:
        case LeafShape::Needles:
        case LeafShape::Tufts: break;
        }
        return dmath::pow(dmath::sin(core::kPi * dmath::pow(t, 0.85f)), 0.75f);
    }
};

void evenGaps(Canvas& canvas) {
    // The mips mix the gaps in with the leaves: they are given the leaves'
    // mean shade, or the crown would darken as it goes.
    u64 shade = 0;
    u64 covered = 0;
    for (size_t i = 0; i < canvas.pixels.size(); i += 4) {
        if (canvas.pixels[i + 3] > 127) {
            shade += canvas.pixels[i];
            ++covered;
        }
    }
    const u8 mean =
        covered > 0 ? static_cast<u8>(shade / covered) : static_cast<u8>(128);
    for (size_t i = 0; i < canvas.pixels.size(); i += 4) {
        if (canvas.pixels[i + 3] == 0) {
            canvas.pixels[i] = mean;
        }
    }
}

// A spray of needles: a stem and its barbs, each bristling; or the bunches of
// long needles a pine carries at the ends of its twigs.
void needles(Canvas& canvas, const TreeSpeciesParams& s, HashRng& rng) {
    // Pictured longer and thicker than they are, or a few steps away
    // nothing would be left of them.
    const f32 needle =
        glm::clamp(1.3f * s.leafLength / s.sprigLength, 0.05f, 0.4f);
    const f32 half = glm::max(0.5f * needle * s.leafWidth, 0.0036f);
    const auto way = [](f32 heading) {
        return Vec2 { dmath::sin(heading), dmath::cos(heading) };
    };
    // Each barb has a tone of its own: from a few steps away the needles run
    // together, and only the barbs still tell a spray from a sheet.
    const auto bristle = [&](const Vec2& from, f32 heading, f32 length,
                             f32 tone) {
        const u32 count = glm::max(
            3u, static_cast<u32>(length / (needle * 0.15f) * s.leafDensity));
        for (u32 i = 0; i < count; ++i) {
            const f32 t = (static_cast<f32>(i) + rng.next()) /
                          static_cast<f32>(count);
            const Vec2 foot = from + way(heading) * (length * t);
            for (const f32 side : { -1.0f, 1.0f }) {
                const f32 lean = heading + side * (0.95f - 0.35f * t +
                                                   0.25f * rng.spread());
                const f32 reach = needle * (0.75f + 0.45f * rng.next()) *
                                  (1.0f - 0.35f * t);
                canvas.needle(foot, foot + way(lean) * reach, half,
                              tone + 0.22f * rng.spread() + 0.2f * t);
            }
        }
        canvas.needle(from + way(heading) * length,
                      from + way(heading) * (length + 0.6f * needle), half,
                      tone + 0.25f);
    };
    const f32 room = 0.97f - 0.7f * needle;
    const Vec2 foot { 0.5f, 0.01f };
    canvas.twig(foot, foot + Vec2 { 0.0f, room }, 0.006f);
    if (s.leafShape == LeafShape::Tufts) {
        const auto bunch = [&](const Vec2& at, f32 heading) {
            const u32 count = static_cast<u32>(34.0f * s.leafDensity);
            const f32 tone = 0.15f + 0.5f * rng.next();
            for (u32 i = 0; i < count; ++i) {
                const f32 lean = heading + 1.9f * rng.spread();
                canvas.needle(at, at + way(lean) * (needle * (0.7f + 0.4f * rng.next())),
                              half, tone + 0.25f * rng.spread());
            }
        };
        for (u32 i = 0; i < 11; ++i) {
            const f32 t = 0.14f + 0.8f * static_cast<f32>(i) / 11.0f;
            const f32 side = (i & 1u) != 0 ? 1.0f : -1.0f;
            const f32 heading = side * (0.95f - 0.4f * t);
            const Vec2 from { 0.5f, t * room };
            const f32 length =
                glm::max(0.44f - needle, 0.05f) * (1.1f - 0.7f * t) *
                (0.55f + 0.45f * rng.next()) /
                glm::max(std::abs(dmath::sin(heading)), 0.4f);
            const Vec2 to = from + way(heading) * length;
            canvas.twig(from, to, 0.004f);
            bunch(to, heading);
        }
        bunch(Vec2 { 0.5f, room - 0.4f * needle }, 0.0f);
        return;
    }
    // Barbs on both sides, shorter toward the tip, far enough apart for the
    // sky to show between their needles.
    const u32 barbs =
        glm::clamp(static_cast<u32>(0.82f / needle), 5u, 14u);
    for (u32 i = 0; i < barbs; ++i) {
        const f32 t = (static_cast<f32>(i) + 0.5f * rng.next()) /
                      static_cast<f32>(barbs);
        const f32 side = (i & 1u) != 0 ? 1.0f : -1.0f;
        const f32 heading = side * (1.0f - 0.25f * t + 0.1f * rng.spread());
        const f32 across = std::abs(dmath::sin(heading));
        const f32 length =
            glm::max((0.47f - 0.8f * needle) / across, 0.03f) *
            glm::min(1.0f, 1.18f * (1.0f - t) + 0.12f) *
            glm::min(1.0f, 0.55f + 2.2f * t) * (0.8f + 0.2f * rng.next());
        const Vec2 from { 0.5f, 0.05f + t * room * 0.9f };
        canvas.twig(from, from + way(heading) * length, 0.0032f);
        bristle(from, heading, length, 0.12f + 0.55f * rng.next());
    }
    bristle(foot + Vec2 { 0.0f, 0.03f }, 0.0f, room - 0.03f, 0.55f);
}

} // namespace

vector<u8> sprigPixels(u32 size, u32 seed, const TreeSpeciesParams& s) {
    Canvas canvas { size, vector<u8>(static_cast<size_t>(size) * size * 4, 0) };
    HashRng rng { hashU32(seed ^ 0x1eafca9du) };
    // The card is `sprigLength` long and `sprigWidth` of it wide: across the
    // rows a leaf is stretched by as much, and comes out right on the card.
    // Leaves are pictured a little large: fewer of them, and they stay
    // leaves a few steps away.
    const f32 leafLength = glm::clamp(1.55f * s.leafLength / s.sprigLength, 0.11f, 0.24f);
    const f32 leafWidth = leafLength * s.leafWidth;
    const f32 twig = 0.006f;
    struct Leaf {
        Vec2 foot;
        f32 heading;
        f32 size;
        f32 shade;
    };
    vector<Leaf> leaves;
    const auto shoot = [&](Vec2 from, f32 heading, f32 length, f32 half) {
        const f32 gap =
            leafLength * 0.62f / glm::max(s.leafDensity, 0.1f);
        const u32 steps = glm::max(2u, static_cast<u32>(length / gap));
        f32 side = rng.next() < 0.5f ? -1.0f : 1.0f;
        const f32 bow = rng.spread() * 0.35f;
        for (u32 i = 1; i <= steps; ++i) {
            const f32 t = static_cast<f32>(i) / static_cast<f32>(steps);
            const f32 way = heading + bow * t;
            const Vec2 to = from + Vec2 { dmath::sin(way), dmath::cos(way) } *
                                       (length / static_cast<f32>(steps));
            canvas.twig(from, to, half * (1.0f - 0.6f * t));
            from = to;
            side = -side;
            const f32 grown = 1.1f - s.leafVariety * rng.next();
            leaves.push_back({ to, way + side * (0.75f + 0.6f * rng.next()),
                               grown, 0.12f + 0.75f * rng.next() });
            if (i == steps) {
                leaves.push_back({ to, way + rng.spread() * 0.2f, 1.0f,
                                   0.3f + 0.6f * rng.next() });
            }
        }
    };
    if (s.leafShape == LeafShape::Needles || s.leafShape == LeafShape::Tufts) {
        needles(canvas, s, rng);
        evenGaps(canvas);
        return std::move(canvas.pixels);
    }
    const f32 room = 0.97f - leafLength;
    shoot({ 0.5f, 0.01f }, rng.spread() * 0.06f, room, twig);
    // Side shoots, longest a third of the way up, never quite in step; the
    // long ones fork again.
    constexpr u32 kShoots = 7;
    for (u32 i = 0; i < kShoots; ++i) {
        const f32 t = (static_cast<f32>(i) + 0.4f + 0.7f * rng.next()) /
                      (kShoots + 0.8f);
        const f32 side = (i & 1u) != 0 ? 1.0f : -1.0f;
        const f32 heading = side * (1.05f - 0.5f * t + rng.spread() * 0.28f);
        const f32 across = glm::max(std::abs(dmath::sin(heading)), 0.2f);
        const f32 most = (0.47f - 0.85f * leafLength) / across;
        const f32 length = glm::max(
            glm::min(most, 0.98f * (1.0f - t) + 0.05f) *
                (0.45f + 0.35f * dmath::sin(core::kPi * dmath::pow(t, 0.7f)) +
                 0.2f * rng.next()),
            leafLength);
        const Vec2 from { 0.5f, 0.02f + t * room * 0.92f };
        shoot(from, heading, length, twig * 0.65f);
        if (length > 2.5f * leafLength) {
            const f32 at = 0.35f + 0.25f * rng.next();
            const Vec2 fork = from + Vec2 { dmath::sin(heading),
                                            dmath::cos(heading) } *
                                         (length * at);
            shoot(fork, heading - side * (0.6f + 0.3f * rng.next()),
                  0.5f * length, twig * 0.45f);
        }
    }
    // The lower leaves first, the darker with them: the picture has depth.
    std::stable_sort(leaves.begin(), leaves.end(),
                     [](const Leaf& a, const Leaf& b) {
                         return a.shade < b.shade;
                     });
    for (const Leaf& l : leaves) {
        canvas.leaf(l.foot, l.heading, leafLength * l.size, leafWidth * l.size,
                    s.leafShape, l.shade);
    }
    evenGaps(canvas);
    return std::move(canvas.pixels);
}

} // namespace render
