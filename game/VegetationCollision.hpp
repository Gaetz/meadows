#pragma once

#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>

#include "engine/core/ConcurrentQueue.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/physics/Physics.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "engine/rock/Cliff.hpp"
#include "engine/rock/Rock.hpp"

namespace game {

// Scattered-prop collision for rocks and tree trunks. The scatter is a pure
// deterministic function (render::scatterProps), so collision re-runs it
// near the player and drops ONE static box per trunk / rock (only a cliff,
// dear to carve, is taken from the renderer when it holds it), same TerrainCollision streaming
// pattern: the scatter runs on a WORKER (it is the expensive half), the
// main thread only creates the Jolt bodies from the returned collider
// list (3x3 chunk ring, hysteresis eviction). Purity makes a stale
// in-flight result byte-identical to a fresh one — drops are benign.
// Bushes stay walk-through on purpose.
class VegetationCollision {
public:
    // `jobs` null = synchronous cook (headless tests), one chunk per
    // update.
    VegetationCollision(phys::PhysicsWorld& physics,
                        const render::TerrainParams& params,
                        core::JobSystem* jobs = nullptr);
    ~VegetationCollision();

    VegetationCollision(const VegetationCollision&) = delete;
    VegetationCollision& operator=(const VegetationCollision&) = delete;

    // Converges the 3x3 chunk ring around `focus` (worker scatters, main
    // lands the bodies); evicts chunks more than one ring beyond it.
    void update(const Vec3& focus);

    // What each boulder slot's generated mesh occupies (mesh units), in
    // slot order — the rocks' boxes follow the meshes the renderer
    // draws. Unset or zero = the unit-boulder default. Chunks already
    // cooked keep their boxes.
    void setRockBounds(std::span<const rock::RockBounds> bounds) {
        rockBounds.assign(bounds.begin(), bounds.end());
    }

    // The masoned cliffs the renderer draws (VegetationSystem::cliffs):
    // each chunk's blocks land as one static mesh. Chunks already
    // cooked keep theirs.
    void setCliffs(bool enabled, const rock::CliffParams& blocks) {
        cliffsOn = enabled;
        cliffBlocks = blocks;
    }

    // The same cliffs as the renderer already holds them: a chunk's blocks
    // and props are taken from there when they are, and only made here when
    // they are not yet.
    using CliffsAt =
        std::function<std::optional<render::VegetationSystem::CliffShare>(
            i32 cx, i32 cz)>;
    void setCliffShare(CliffsAt at) { cliffsAt = std::move(at); }

    u32 chunkCount() const { return static_cast<u32>(chunks.size()); }
    u32 bodyCount() const { return bodies; }

private:
    // One prop's body, precomputed on the worker: the main thread only
    // hands it to Jolt.
    struct Collider {
        Vec3 half {};
        Vec3 center {};
        f32 yaw { 0.0f }; // 0 = axis-aligned box
        bool oriented { false };
    };
    struct CookedChunk {
        u64 key { 0 };
        vector<Collider> colliders;
        sptr<const phys::PhysicsWorld::CookedMesh> cliff; // world space
    };

    static CookedChunk cookColliders(const render::TerrainParams& params,
                                     const vector<rock::RockBounds>& rocks,
                                     const rock::CliffParams* cliffs,
                                     const std::optional<render::VegetationSystem::CliffShare>&
                                         share,
                                     i32 cx, i32 cz);
    void landChunk(CookedChunk&& cooked);

    phys::PhysicsWorld& physics;
    render::TerrainParams params;
    vector<rock::RockBounds> rockBounds;
    rock::CliffParams cliffBlocks;
    bool cliffsOn { false };
    CliffsAt cliffsAt;
    core::JobSystem* jobs { nullptr };
    sptr<core::ConcurrentQueue<CookedChunk>> built;
    std::unordered_set<u64> pending;
    std::unordered_map<u64, vector<phys::BodyId>> chunks; // packed coord
    u32 bodies { 0 };
};

} // namespace game
