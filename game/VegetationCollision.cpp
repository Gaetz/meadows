#include "game/VegetationCollision.hpp"

#include <cmath>

#include "engine/core/ChunkStreamer.hpp"
#include "engine/render/landscape/CliffDressing.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"

namespace game {

namespace {

// Collider proportions. A trunk's girth comes from its species
// (TreeFlora); kTrunkHalfXZ stands in where there is no flora. Rocks: the
// generated mesh's own bounds, or a ~unit boulder x scale). Slightly generous radii so the capsule never clips
// visible bark; a box is plenty — nobody circles a trunk with a caliper.
constexpr f32 kTrunkHalfXZ = 0.28f;
constexpr f32 kTrunkHalfY = 2.5f;
constexpr f32 kRockHalfXZ = 0.75f;
constexpr f32 kRockHalfY = 0.6f;
// A boulder's hull is rounded: the box takes this share of its widest
// plan radius, so the player is not stopped by empty corners.
constexpr f32 kRockBoxShare = 0.75f;
// Debris scans (the LandscapeScene mesh overrides): a squat stump and a
// fallen trunk lying along local X — the trunk needs a yaw-oriented
// elongated box or the player walks through its ends.
constexpr f32 kStumpHalfXZ = 0.35f;
constexpr f32 kStumpHalfY = 0.45f;
constexpr Vec3 kLogHalf { 1.1f, 0.3f, 0.3f };

} // namespace

VegetationCollision::VegetationCollision(phys::PhysicsWorld& physics,
                                         const render::TerrainParams& params,
                                         core::JobSystem* jobs)
    : physics { physics }, params { params }, jobs { jobs },
      built { std::make_shared<core::ConcurrentQueue<CookedChunk>>() } {}

VegetationCollision::~VegetationCollision() {
    for (const auto& [key, chunkBodies] : chunks) {
        for (const phys::BodyId body : chunkBodies) {
            physics.removeBody(body);
        }
    }
}

VegetationCollision::CookedChunk VegetationCollision::cookColliders(
    const render::TerrainParams& params,
    const vector<rock::RockBounds>& rockBounds,
    const rock::CliffParams* cliffs,
    const std::optional<render::VegetationSystem::CliffShare>& share, i32 cx,
    i32 cz) {
    // The SAME deterministic scatter the renderer draws — collision and
    // visuals can never disagree.
    const render::VegetationSystem::VariantBuckets buckets =
        !share          ? render::standingProps(params, cliffs, cx, cz)
        : share->props ? *share->props
                       : render::scatterProps(params, cx, cz);
    CookedChunk cooked;
    cooked.key = core::chunkKey(cx, cz);
    const auto add = [&](const render::VegetationSystem::Instance& prop,
                         f32 halfXZ, f32 halfY) {
        const f32 s = prop.positionScale.w;
        const Vec3 base { prop.positionScale.x, prop.positionScale.y,
                          prop.positionScale.z };
        cooked.colliders.push_back(
            { { halfXZ * s, halfY * s, halfXZ * s },
              base + Vec3 { 0.0f, halfY * s, 0.0f } });
    };
    using PropFamily = render::VegetationSystem::PropFamily;
    const auto family = [](PropFamily f)
        -> const render::VegetationSystem::PropFamilyTraits& {
        return render::VegetationSystem::familyTraits(f);
    };
    const auto& trees = family(PropFamily::Tree);
    for (u32 v = trees.first; v < trees.end(); ++v) {
        // A little more than the bark: a capsule never clips it.
        const render::TreeFlora* flora = params.treeFlora.get();
        const f32 half = flora != nullptr && v < flora->variants.size()
                             ? flora->variants[v].trunk * 1.15f
                             : kTrunkHalfXZ;
        for (const auto& prop : buckets[v]) {
            add(prop, half, kTrunkHalfY);
        }
    }
    // Pebbles are their own family (never iterated here): thousands of
    // centimeter bodies per ring would be pure waste and blow the
    // destroy path.
    const auto& rocks = family(PropFamily::Rock);
    for (u32 v = rocks.first; v < rocks.end(); ++v) {
        const u32 slot = v - rocks.first;
        const bool fitted =
            slot < rockBounds.size() && rockBounds[slot].radius > 0.0f;
        const f32 halfXZ =
            fitted ? rockBounds[slot].radius * kRockBoxShare : kRockHalfXZ;
        const f32 halfY =
            fitted ? rockBounds[slot].height * 0.5f : kRockHalfY;
        for (const auto& prop : buckets[v]) {
            add(prop, halfXZ, halfY);
        }
    }
    // Forest-floor debris: variant-fitted boxes. The fallen trunk
    // rotates with the instance yaw — tree.vert applies R_y(-yaw)
    // (x*c - z*s / x*s + z*c), the body must match or the box lies
    // across the visual.
    const auto& debris = family(PropFamily::Debris);
    for (u32 v = debris.first; v < debris.end(); ++v) {
        const bool log = v == debris.first + 1;
        for (const auto& prop : buckets[v]) {
            const f32 s = prop.positionScale.w;
            const Vec3 base { prop.positionScale.x, prop.positionScale.y,
                              prop.positionScale.z };
            const Vec3 half =
                log ? kLogHalf * s
                    : Vec3 { kStumpHalfXZ * s, kStumpHalfY * s,
                             kStumpHalfXZ * s };
            cooked.colliders.push_back(
                { half, base + Vec3 { 0.0f, half.y, 0.0f },
                  prop.params.x, true });
        }
    }
    // Bushes, plants, mass and pebbles are deliberately walk-through.
    if (cliffs != nullptr) {
        // The stones, as they are seen from here: the whole blocks stand up
        // to a stride proud of them.
        using Vegetation = render::VegetationSystem;
        Vegetation::CliffSolid solid;
        if (!share) {
            solid = Vegetation::chunkCliffSolid(params, *cliffs, cx, cz,
                                                /*stones=*/true);
        } else if (share->masonry) {
            solid = Vegetation::solidOf(
                Vegetation::cliffForm(params, *share->masonry, share->frame,
                                      { .fractured = true }),
                share->frame);
        }
        cooked.cliff = phys::PhysicsWorld::cookStaticMesh(
            solid.vertices.data(), static_cast<u32>(solid.vertices.size()),
            solid.indices.data(), static_cast<u32>(solid.indices.size()));
    }
    return cooked;
}

void VegetationCollision::landChunk(CookedChunk&& cooked) {
    if (!pending.erase(cooked.key) || chunks.contains(cooked.key)) {
        return; // evicted while in flight, or a duplicate — benign
    }
    vector<phys::BodyId>& out = chunks[cooked.key];
    out.reserve(cooked.colliders.size());
    for (const Collider& c : cooked.colliders) {
        const phys::BodyId body =
            c.oriented
                ? physics.addStaticBox(
                      c.half, c.center,
                      glm::angleAxis(-c.yaw, Vec3 { 0.0f, 1.0f, 0.0f }))
                : physics.addStaticBox(c.half, c.center);
        if (body != 0) {
            out.push_back(body);
            ++bodies;
        }
    }
    if (cooked.cliff) {
        const phys::BodyId body =
            physics.addStaticMesh(*cooked.cliff, Vec3 { 0.0f });
        if (body != 0) {
            out.push_back(body);
            ++bodies;
        }
    }
}

void VegetationCollision::update(const Vec3& focus) {
    const f32 chunkSize = render::TerrainSystem::kChunkSize;
    const i32 centerX = static_cast<i32>(std::floor(focus.x / chunkSize));
    const i32 centerZ = static_cast<i32>(std::floor(focus.z / chunkSize));

    // Land finished worker scatters (a Jolt body add is cheap).
    CookedChunk done;
    while (built->tryPop(done)) {
        landChunk(std::move(done));
    }

    // Request the nearest missing chunk (the TerrainCollision
    // anti-stutter contract: the chunk underfoot converges first, the
    // ring over the next frames).
    i32 bestX = 0;
    i32 bestZ = 0;
    i32 bestDist = INT32_MAX;
    for (i32 tz = centerZ - 1; tz <= centerZ + 1; ++tz) {
        for (i32 tx = centerX - 1; tx <= centerX + 1; ++tx) {
            const u64 key = core::chunkKey(tx, tz);
            if (chunks.contains(key) || pending.contains(key)) {
                continue;
            }
            const i32 dist = (tx - centerX) * (tx - centerX) +
                             (tz - centerZ) * (tz - centerZ);
            if (dist < bestDist) {
                bestDist = dist;
                bestX = tx;
                bestZ = tz;
            }
        }
    }
    if (bestDist != INT32_MAX) {
        const u64 key = core::chunkKey(bestX, bestZ);
        pending.insert(key);
        const std::optional<render::VegetationSystem::CliffShare> share =
            cliffsOn && cliffsAt ? cliffsAt(bestX, bestZ) : std::nullopt;
        if (jobs) {
            jobs->enqueue([queue = built, scatterParams = params,
                           rocks = rockBounds, cliffs = cliffBlocks,
                           cliffsOn = cliffsOn, share, cx = bestX, cz = bestZ,
                           jobsRef = jobs] {
                if (jobsRef->isStopping()) {
                    return; // abandonable at shutdown
                }
                core::JobProbe::Scope probe { &jobsRef->probe(),
                                              "vegCollision" };
                queue->push(cookColliders(scatterParams, rocks,
                                          cliffsOn ? &cliffs : nullptr, share,
                                          cx, cz));
            });
        } else {
            // Headless fallback: one synchronous cook per update.
            landChunk(cookColliders(params, rockBounds,
                                    cliffsOn ? &cliffBlocks : nullptr, share,
                                    bestX, bestZ));
        }
    }

    // Evict beyond ring 2 (hysteresis).
    for (auto it = chunks.begin(); it != chunks.end();) {
        const i32 dx = core::chunkKeyCx(it->first) - centerX;
        const i32 dz = core::chunkKeyCz(it->first) - centerZ;
        if (dx < -2 || dx > 2 || dz < -2 || dz > 2) {
            for (const phys::BodyId body : it->second) {
                physics.removeBody(body);
            }
            bodies -= static_cast<u32>(it->second.size());
            it = chunks.erase(it);
        } else {
            ++it;
        }
    }
    // A pending chunk that left the ring is dropped on arrival
    // (landChunk's pending/chunks guards).
    for (auto it = pending.begin(); it != pending.end();) {
        const i32 dx = core::chunkKeyCx(*it) - centerX;
        const i32 dz = core::chunkKeyCz(*it) - centerZ;
        if (dx < -2 || dx > 2 || dz < -2 || dz > 2) {
            it = pending.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace game
