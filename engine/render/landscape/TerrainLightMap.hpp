#pragma once

#include "engine/core/Defines.hpp"
#include "engine/core/BakeMailbox.hpp"
#include "engine/render/landscape/HeightField.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace rhi {
class Device;
}

namespace render {

// Long-range terrain sun shadows + skylighting, ONE
// worker-baked map (the cloud-map pattern): a kSize² texture over kSpan
// around the focus, R = sun visibility (the height function marched
// toward the sun — mountains cast on valleys far beyond the CSM),
// G = sky openness (8 azimuth horizons — valley floors get less sky
// ambient), B = how sunlit the ground around is, A = the sunlight
// returned by the terrain rising above the horizon (the two inputs of
// the ambient's sun bounce, terrainlight.glsl). Re-baked on a worker when the QUANTIZED sun steps (the
// cascade hysteresis, ~8 real seconds) or the focus strays; sampled by
// terrain/mesh/skinned at texture unit 7 via uTerrainLightInfo.
class TerrainLightMap {
public:
    // 1024 -> ~3 m texels: at grazing sun the long-shadow fronts in R
    // band at texel scale (they ride into the GI through the inject and
    // the direct term alike) — ~6 m texels showed on sunset slopes. The
    // span must cover the max terrain ring (45 chunks = 2880 m).
    static constexpr u32 kSize = 1024;
    static constexpr f32 kSpan = 3072.0f; // meters covered

    void create(rhi::Device& device, core::JobSystem& jobs);
    void destroy(rhi::Device& device);

    // Pump finished bakes (upload) + kick a new one when sun/focus moved.
    // `field` (nullable): the shared height pyramid — the ~89 samples
    // per texel read it instead of the pointwise function (minutes ->
    // ~a second per bake); null = exact path.
    void update(rhi::Device& device, const TerrainParams& params,
                const Vec3& focus, const Vec3& sunDirection,
                sptr<const HeightField::Snapshot> field = nullptr);

    // {centerX, centerZ, 1/span, 0} — the scene owns .w (the strength).
    Vec4 info() const {
        return { center.x, center.y, 1.0f / kSpan, 0.0f };
    }
    rhi::BindGroupHandle bindGroup() const { return group; }
    bool ready() const { return mailbox.ready(); }

private:
    struct Baked {
        // RGBA8: R = sun visibility, G = sky openness, B = ground
        // return, A = slope return.
        vector<u8> pixels;
        Vec2 center {};
        Vec3 sun {};
        u64 gen { 0 };
        // What the sky channel was baked from — a sun-only rebake at
        // the same center over the same ground reuses it.
        const HeightField::Snapshot* fieldKey { nullptr };
        u64 contentStamp { 0 };
        u32 seed { 0 };
        bool skyReused { false };
        f64 bakeMs { 0.0 };
        f64 sunReturnMs { 0.0 }; // the B/A pass, part of bakeMs
    };

    core::BakeMailbox<Baked> mailbox;
    // Owning handles; the group is declared last so it releases before
    // the texture/sampler it references.
    rhi::UniqueTexture texture;
    rhi::UniqueSampler sampler;
    rhi::UniqueBindGroup group;
    Vec2 center {};
    Vec3 bakedSun { 0.0f, 1.0f, 0.0f };
    // The landed bake's pixels and ground identity: the sky openness
    // (G) depends on the ground alone, so a rebake for a sun step keeps
    // the center and copies G instead of marching 64 samples per texel
    // again (the sun march is ~24 of the ~89). Bit-identical: G is only
    // reused when the field snapshot, content stamp and seed match.
    sptr<const vector<u8>> lastPixels;
    const HeightField::Snapshot* lastFieldKey { nullptr };
    u64 lastContentStamp { 0 };
    u32 lastSeed { 0 };
};

} // namespace render
