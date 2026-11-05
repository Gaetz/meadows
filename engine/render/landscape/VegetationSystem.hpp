#pragma once

#include <functional>

#include <atomic>
#include <filesystem>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "engine/core/Defines.hpp"
#include "engine/render/Frustum.hpp"
#include "engine/assets/MeshData.hpp"
#include "engine/core/ChunkStreamer.hpp"
#include "engine/render/landscape/GpuOcclusion.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/TreeGenerator.hpp" // *TreeParams (builder)
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"
#include "engine/render/ShaderLibrary.hpp"
#include "engine/render/WatchedPipeline.hpp"

namespace core {
class JobSystem;
}
namespace rhi {
class CommandBuffer;
class Device;
}

namespace render {

class ShaderLibrary;

// Procedural props: trees, rocks and bushes. A handful of
// generated mesh variants are built once; worker threads scatter instances
// per chunk — trees into FOREST BELTS (low-frequency mask over grassy,
// gently sloped, mid-altitude ground), rocks sparsely everywhere including
// the alpine zone, bushes on grass with a bias toward forest edges — all
// deterministic per seed. Streaming skeleton identical to GrassSystem, with
// a wider ring since props carry to the fog line. Draws are grouped
// variant-major: one instanced draw per (variant, chunk) pair, using
// firstInstance offsets into the chunk's variant-sorted instance buffer.
class VegetationSystem {
public:
    static constexpr u32 kTreeVariants = 5;
    // The forest scatter's uniform-scale range (hand-tuned).
    static constexpr f32 kTreeScaleMin = 4.8f;
    static constexpr f32 kTreeScaleMax = 8.4f;

    // Measured from the GENERATED tree variant meshes at the mean
    // scatter scale — the far-tree impostors size and shape themselves
    // from it, so retuned trees (and, later, per-type forests) reshape
    // their own distant silhouettes automatically.
    struct TreeSilhouette {
        f32 height { 14.0f };       // mean world height (m)
        f32 widthRatio { 0.9f };    // crown width / height
        f32 trunkFraction { 0.4f }; // bare-trunk share of the height
        // Per variant, for the baked impostor atlas (TreeImpostorAtlas):
        // x = fit / height (fit = max(height, 2 x radial extent), the
        // tile's unit), y = crown start / height, z = 1 conifer,
        // w = 1 once the variant landed.
        array<Vec4, kTreeVariants> variants {};
        // Per variant mesh height (m at unit scale; the mean until the
        // variant lands): a replayed impostor is sized as its tree.
        array<f32, kTreeVariants> heights {};
    };
    TreeSilhouette treeSilhouette() const;
    // Per tree variant, mesh units (x = height, y = max radial extent,
    // z = crown start height; zero until the variant lands).
    const array<Vec3, kTreeVariants>& treeBoundsAll() const {
        return treeBounds;
    }
    // Bumps whenever a tree variant's full-detail mesh lands (generate,
    // reseed, authored override): the impostor atlas re-bakes on it.
    u64 treeMeshGeneration() const { return meshGeneration; }
    bool treeVariantReady(u32 variant) const {
        return variant < kTreeVariants &&
               variantMeshes[variant].indexCount != 0;
    }
    static constexpr u32 kRockVariants = 4;
    static constexpr u32 kBushVariants = 3;
    // Forest-floor debris (stumps, fallen trunks — scanned-prop
    // overrides, docs/PAYSAGE.md §1.7): rigid like rocks, scattered on the
    // forest floor only.
    static constexpr u32 kDebrisVariants = 2;
    // Photoreal plant accents over the blade meadow (docs/PAYSAGE.md §1.7
    // palier 2): textured (per-variant albedo bind group, alpha cutout),
    // no shadow casting, no collision, no GI — fill-rate stays owned by
    // the opaque world. Slot order: tall grass, fern, dandelion, shrub.
    static constexpr u32 kPlantVariants = 4;
    // Mass tier under the hero plants (docs/PAYSAGE.md §1.7): the SAME
    // four species as cheap clones (~200 tris) at high density and short
    // reach — the carpet the heroes sit on. Same habitat + colony noise.
    static constexpr u32 kMassVariants = 4;
    // Pebble clutter: the SAME rock scans, but the slots carry only the
    // ~40-tri decimation as their MAIN mesh — LOD is per chunk, so
    // centimeter clutter in the camera chunk would otherwise draw the
    // 700-tri hero scans by the hundreds.
    static constexpr u32 kPebbleVariants = 4;
    static constexpr u32 kVariantCount =
        kTreeVariants + kRockVariants + kBushVariants + kDebrisVariants +
        kPlantVariants + kMassVariants + kPebbleVariants;
    static constexpr u32 kFirstRock = kTreeVariants;
    static constexpr u32 kFirstBush = kTreeVariants + kRockVariants;
    static constexpr u32 kFirstDebris = kFirstBush + kBushVariants;
    static constexpr u32 kFirstPlant = kFirstDebris + kDebrisVariants;
    static constexpr u32 kFirstMass = kFirstPlant + kPlantVariants;
    static constexpr u32 kFirstPebble = kFirstMass + kMassVariants;

    // Prop FAMILIES: the variant slots are partitioned into contiguous
    // families (enum order = slot order). Every per-family rule — shadow
    // casting, GI injection, hero-LOD radius, collision ranges, the
    // procedural placeholder, the scatter rules — reads this table
    // through familyOf()/traitsOf(); the kFirst* constants above are its
    // `first` column, kept for the callers that address slots directly.
    enum class PropFamily : u8 {
        Tree,
        Rock,
        Bush,
        Debris,
        Plant,
        Mass,
        Pebble,
        Count
    };
    static constexpr u8 kNoGiKind = 0xff;
    struct PropFamilyTraits {
        u32 first;
        u32 count;
        // drawDepth draws the family into the shadow cascades.
        bool castsShadow;
        // GiProp::kind the family injects into the GI volume as
        // (kNoGiKind = not injected: small cutouts).
        u8 giKind;
        // Hero mesh within highDetailRadius; false = camera chunk only
        // (short-reach props would otherwise stay full-detail wherever
        // they are visible).
        bool hasHighDetailRadius;
        constexpr u32 end() const { return first + count; }
        constexpr bool contains(u32 variant) const {
            return variant >= first && variant < end();
        }
    };
    static constexpr PropFamilyTraits kFamilies[] = {
        //  first          count            shadow  giKind     heroRadius
        { 0, kTreeVariants, true, 0, true },                   // Tree
        { kFirstRock, kRockVariants, true, 1, true },          // Rock
        { kFirstBush, kBushVariants, true, 2, true },          // Bush
        { kFirstDebris, kDebrisVariants, true, 1, true },      // Debris: rock-like solid
        { kFirstPlant, kPlantVariants, false, kNoGiKind, false },   // Plant
        { kFirstMass, kMassVariants, false, kNoGiKind, false },     // Mass
        { kFirstPebble, kPebbleVariants, false, kNoGiKind, false }, // Pebble
    };
    static constexpr const PropFamilyTraits& familyTraits(PropFamily family) {
        return kFamilies[static_cast<u32>(family)];
    }
    // The family owning a variant slot (PropFamily::Count past the end).
    static constexpr PropFamily familyOf(u32 variant) {
        for (u32 f = 0; f < static_cast<u32>(PropFamily::Count); ++f) {
            if (kFamilies[f].contains(variant)) {
                return static_cast<PropFamily>(f);
            }
        }
        return PropFamily::Count;
    }
    // Precondition: variant < kVariantCount.
    static constexpr const PropFamilyTraits& traitsOf(u32 variant) {
        return familyTraits(familyOf(variant));
    }
    // Shader names, shared by create() (loads), the pipeline builds and
    // nothing else — the split TUs all see them here.
    static constexpr const char* kTreeShader = "tree";
    static constexpr const char* kPropCasterShader = "shadow_prop";
    // Runtime knobs — live-safe: the ring streamer adapts on its own
    // (requestMissing reads the new radius, evictFar drains the excess).
    // NB: the tree FADE tops out at 880 m — radii under ~14 pop at the
    // ring edge instead of fading (a budget-hunting knob, not a look).
    i32 viewRadius { 12 };        // chunks
    // The trees' per-instance fade-out follows the resident ring (baked
    // into instances at scatter time; the far impostors fade IN against
    // the same value through the frame UBO). 64 = the terrain chunk.
    f32 treeFadeEnd() const {
        return glm::max(880.0f,
                        static_cast<f32>(viewRadius) * 64.0f - 16.0f);
    }
    i32 highDetailRadius { 2 };   // full-detail canopies within (x 64 m)
    // Third mesh level beyond lowDetailRadius — bare-icosahedron lobes
    // (20 faces, generateTree(seed, 0)): ~150 tris/tree vs ~600 on the
    // low twin. The far ring is where the instances are, so this is
    // where the triangle budget goes (docs/RENDERING.md, V8f).
    i32 lowDetailRadius { 4 };    // 80-face twins within; ultra beyond
    // Hero-near reach: world XZ distance from the camera to the chunk
    // square below which tree draws use the near twin.
    static constexpr f32 kNearDetailDistance = 25.0f;
    // A/B — tree variants regenerate through generateColonizedTree (Runions
    // skeleton + SDF-normal billboard-card foliage; the default). Flip via
    // reseedVariantMeshes; the lobe trees stay one checkbox away in the
    // Vegetation / Tree builder panels. docs/RENDERING.md brique 27b.
    bool colonizationTrees { true };
    // Tree builder: the generators' knobs, mapped from the
    // *TreeTuningForm records by the scene and edited live by the panel
    // (apply through reseedVariantMeshes). Defaults = shipped look.
    LobeTreeParams lobeTreeParams {};
    ColonizedTreeParams colonizedTreeParams {};
    // Per-slot tree SPECIES: generator pick + params, wired by the
    // scene from named tree-type records. A slot without an override
    // follows the live panel-edited params above (the shipped default —
    // and the Trees panel keeps its A/B). Slot partition contract:
    // 0..kBroadleafVariants-1 = broadleaf, the rest = conifer; the
    // altitude bands pick among them.
    struct TreeSpecies {
        bool colonized { true };
        LobeTreeParams lobes {};
        ColonizedTreeParams params {};
    };
    static constexpr u32 kBroadleafVariants = 3;
    // Leaf-mask atlas slots (ColonizedTreeParams::leafStyle range).
    static constexpr i32 kLeafStyleCount = 8;
    array<std::optional<TreeSpecies>, kTreeVariants> treeSpecies {};
    // The params whose bark material a variant draw pushes: tree slots
    // -> their wired species, bushes -> the bush species, everything
    // else (and unwired slots) -> the live default params.
    const ColonizedTreeParams& barkParamsFor(u32 variant) const;
    // Per-slot season data (rgb = autumn tint, a = seasonality), filled
    // by rebuildLeafMask from the claiming species — the frame UBO
    // ships it to tree.vert/frag.
    const array<Vec4, kLeafStyleCount>& leafSeason() const {
        return leafSeasonTable;
    }
    // Bush species (slots kFirstBush..): a small colonized canopy; unset
    // = the legacy blob generator. One species, three seeds.
    std::optional<TreeSpecies> bushSpecies {};
    // Chunk-AABB pads for the culling tests (draw/drawDepth): chunk
    // min/maxY track prop BASES, so Y must absorb the tallest scaled
    // tree (~7.5 m mesh x 11.2 scale) and XZ the widest canopy overhang.
    static constexpr f32 kPropPadXz = 26.0f;
    static constexpr f32 kPropPadY = 86.0f;
    static constexpr u32 kMaxUploadsPerFrame = 2;
    // Scatter jobs budgeted like uploads (see TerrainSystem — the
    // unbudgeted ring edge was part of the fast-travel stutter).
    static constexpr u32 kMaxRequestsPerFrame = 4;

    void create(rhi::Device& device, ShaderLibrary& shaders,
                core::JobSystem& jobSystem, u32 terrainSeed);
    void destroy(rhi::Device& device);

    // Streaming pump — main thread, once per frame (top of render).
    // `holdRequests`: keep the ring from scattering (sandbox boot, before
    // the base regions are published — see TerrainSystem::update).
    void update(rhi::Device& device, const TerrainParams& params,
                const Vec3& cameraPos, bool holdRequests = false);

    // Drops every chunk (terrain seed changed). Variant meshes are reseeded
    // on the next update.
    void regenerate(rhi::Device& device, u32 terrainSeed);

    // Drops only these chunks (cx,cz keys) so update() re-scatters props onto
    // the current terrain — the sculpt path. Non-resident chunks are left to
    // finish streaming. Keys share the terrain chunk grid (keyOf).
    void invalidateChunks(rhi::Device& device, const vector<u64>& keys);

    // Mesh-only swap (the colonizationTrees A/B): variant meshes rebuild
    // with the current seed, chunks and instance buffers stay resident
    // (instances reference variants by index — nothing to re-scatter).
    // The leaf mask rebuilds too — its knobs ride the same panel.
    void reseedVariantMeshes(rhi::Device& device) {
        destroyVariantMeshes(device);
        createVariantMeshes(device, meshSeed);
        rebuildLeafMask(device);
    }

    // Replaces one variant's mesh with an authored one (glTF
    // rock/scan). The CPU copies are kept so regenerate() re-uploads them
    // after a seed change. uv.x drives canopy sway in tree.vert — zero the
    // uvs for rigid props. Optional decimated twins feed the far draws and
    // the shadow casters (empty = every path uses the main mesh — a 700+
    // tri scan then casts full-detail into every cascade). Scatter and
    // instancing are untouched.
    void overrideVariantMesh(rhi::Device& device, u32 variant,
                             MeshData mesh, MeshData low = {},
                             MeshData ultra = {});

    // Per-variant albedo texture (sRGB, RGBA8): the variant draws
    // textured — its mesh uv is REAL texture coordinates, flagged to the
    // shaders by the instance's textured lane (PropEncoding.hpp; the
    // scatter emits it for the textured families). Alpha < 0.5 discards
    // (cutout). Call AFTER overrideVariantMesh (which resets the
    // variant's GPU state).
    void setVariantAlbedo(rhi::Device& device, u32 variant, u32 width,
                          u32 height, vector<u8> rgba,
                          u32 normalWidth = 0, u32 normalHeight = 0,
                          vector<u8> normalRgba = {});

    // Bark textures for the procedural trees (docs/PAYSAGE.md §1.7): wood
    // vertices carry the bark flag (PropEncoding.hpp) and tree.frag
    // samples the slot's bark TRIPLANARLY — no mesh uvs needed. Two textures (0 =
    // oak/broadleaf default, 1 = spruce/conifer default); the tree
    // builder picks per slot via variantBark + barkGroupsDirty.
    struct BarkImage {
        u32 width { 0 };
        u32 height { 0 };
        vector<u8> rgba;
    };
    // Albedo + packed normal-height (RGB = nor_gl, A = displacement) per
    // bark: the LOW-POLY trunk carries its relief in the material —
    // triplanar normal mapping + parallax offset in tree.frag.
    void setBarkTextures(rhi::Device& device, BarkImage oakAlbedo,
                         BarkImage oakNrmHeight, BarkImage pineAlbedo,
                         BarkImage pineNrmHeight);
    bool barkLoaded() const { return barkTextures[0].get().id != 0; }
    array<u8, kTreeVariants> variantBark { { 0, 0, 0, 1, 1 } };
    bool barkGroupsDirty { false }; // panel edits; applied in update()
    // Fade the resident chunks scattered with (per-instance, frozen):
    // a live radius change re-scatters the ring against it. -1 = none.
    f32 scatteredFadeEnd { -1.0f };

    void refreshPipeline(rhi::Device& device, ShaderLibrary& shaders);

    // Canopy LOD, three mesh levels from the SAME seed (composition and
    // colors match; only lobe tessellation changes): 320-face lobes within
    // `highDetailRadius`, 80-face twins to `lowDetailRadius`, 20-face
    // ultra beyond. Reflections force ultra (half-res mirror);
    // shadow casters use low near, ultra for the far cascades.

    // `variantLimit` restricts which variants draw (e.g. kTreeVariants for
    // the reflection pass: trees only). Trees are single opaque
    // meshes — no leaf-card overlay pass. `cameraPos` drives the
    // per-chunk LOD pick; `forceLowDetail` = mirrored/downsampled passes
    // (resolves to the ultra level when the variant has one).
    void draw(rhi::CommandBuffer& cmd, rhi::BindGroupHandle frameBindGroup,
              rhi::BindGroupHandle shadowBindGroup,
              u32 variantLimit = kVariantCount, const Vec3& cameraPos = {},
              bool forceLowDetail = false, const Frustum* frustum = nullptr,
              const std::unordered_set<u64>* occluded = nullptr);

    // GPU-driven main-pass path (docs/RENDERING.md §6.0, brick I5).
    // Candidate groups: kGroupBase + variant*3 + level — the LOD level is
    // picked HERE (CPU, candidate time) exactly as draw() picks it, and
    // consumed one frame later like everything else on this path.
    static constexpr u32 kGroupBase = 5; // groups 0-4 belong to the terrain
    void collectDrawCandidates(vector<GpuOcclusion::Candidate>& out,
                               const Vec3& cameraPos) const;
    // One drawIndexedIndirect per non-empty (variant, level) batch over
    // the command ranges the cull wrote last frame.
    void drawIndirect(rhi::CommandBuffer& cmd,
                      rhi::BindGroupHandle frameBindGroup,
                      rhi::BindGroupHandle shadowBindGroup,
                      rhi::BufferHandle commands, const u32* groupFirst,
                      const u32* groupCount);

    // Chunks the last culled draw() recorded (for the debug panel).
    u32 drawnLastFrame() const { return lastDrawn; }
    // CPU-side geometry counters, summed across every pass this frame
    // (mid-pass GPU timestamps are meaningless on Metal).
    u32 indicesThisFrame() const { return frameIndices; }
    u32 highDetailInstancesThisFrame() const { return frameHighInstances; }
    u32 lowDetailInstancesThisFrame() const { return frameLowInstances; }
    u32 ultraDetailInstancesThisFrame() const { return frameUltraInstances; }

    // Depth-only caster pass into one shadow cascade (frameBindGroup feeds
    // the sway/fade math, casterBindGroup the cascade's light matrix).
    // Chunks beyond `maxChunkDistance` (Chebyshev) are skipped — cascades
    // only reach so far. `frustum` = the cascade's ortho volume:
    // trees outside it cannot shadow anything in the cascade, and the
    // near cascades cover a fraction of the ring (same rationale as
    // TerrainSystem::drawDepth).
    // `ultraDetail` = far cascades: the 20-face level throws the same
    // soft shadow — cascade 0 keeps the 80-face twin (close-ups).
    void drawDepth(rhi::CommandBuffer& cmd,
                   rhi::BindGroupHandle frameBindGroup,
                   rhi::BindGroupHandle casterBindGroup, const Vec3& cameraPos,
                   i32 maxChunkDistance, const Frustum* frustum = nullptr,
                   bool ultraDetail = false);

    u32 propTotal() const { return instances; }

    // One placed prop. Layout mirrors tree.vert's instance attributes.
    struct Instance {
        Vec4 positionScale; // xyz = terrain point, w = uniform scale
        // x = yaw, y = tint jitter (also the thinning key), z = sway
        // phase, w = fade end in meters. The z/w lanes carry the rigid
        // and textured flags as negative values — PropEncoding.hpp.
        Vec4 params;
    };

    // Tool scenes (tree builder): when set, draw()/drawDepth() render
    // ONLY these explicit instances with variant 0's full-detail mesh,
    // and update() skips the scatter streaming — the showcase replaces
    // the streamed world, it does not overlay it. Empty list = off.
    void setShowcase(rhi::Device& device, const vector<Instance>& list);
    bool showcaseActive() const { return showcaseCount != 0; }

    // The impostor atlas bake (TreeImpostorAtlas): ONE instance of
    // `variant`'s full-detail mesh with the tree pipeline, its bark
    // push and material groups, from `instanceBuffer` at
    // `instanceOffset`. `frameBindGroup` is the bake's own camera.
    void drawTreeVariantBake(rhi::CommandBuffer& cmd,
                             rhi::BindGroupHandle frameBindGroup,
                             rhi::BindGroupHandle shadowBindGroup,
                             u32 variant, rhi::BufferHandle instanceBuffer,
                             u64 instanceOffset);

    // Async variant reseed: the tree meshes + AO bake run on a worker
    // from a parameter SNAPSHOT (the worker never touches `this` —
    // teardown-safe); the GPU upload lands in update() on the main
    // thread, and the previous meshes keep drawing until the swap.
    // `seed` becomes the mesh seed. A request while one is in flight
    // coalesces into a relaunch with the latest params on landing.
    // reseedProgress() feeds a loading bar (completed generation steps).
    void reseedVariantMeshesAsync(core::JobSystem& jobs, u32 seed);
    bool reseedPending() const { return reseedJob != nullptr; }
    f32 reseedProgress() const;
    // Worker output: instances bucketed per mesh variant.
    using VariantBuckets = array<vector<Instance>, kVariantCount>;

    // GI injection: the vegetation must enter the GI volume (forests
    // bounce green), so a compact CPU copy of each
    // chunk's props survives the GPU upload for the injection to box them.
    struct GiProp {
        Vec3 position; // terrain point (prop base)
        f32 scale;     // uniform scale
        u8 kind;       // kFamilies giKind: 0 = tree, 1 = rock-like, 2 = bush
    };
    // Appends props within `halfSpan` (Chebyshev) of `center`, nearest
    // chunks first, until `out` reaches `maxProps`.
    void collectGiProps(const Vec3& center, f32 halfSpan,
                        vector<GiProp>& out, size_t maxProps) const;

private:
    static constexpr u32 kNoOffset = 0xffffffffu;

    struct Chunk {
        bool resident { false };
        // Invalidated while its build was still IN FLIGHT (a tile
        // published new terrain/water meanwhile): the landing payload
        // is stale — discard it and let the ring re-request with fresh
        // params instead of publishing trees on ground that no longer
        // exists (or under a lake that now does).
        bool stale { false };
        // Slice of the pooled instance buffer (in instances): the
        // chunk's variant-sorted block starts here — firstInstance[v] is
        // relative to it, the indirect command adds the two.
        u32 poolOffset { kNoOffset };
        array<u32, kVariantCount> counts {};
        array<u32, kVariantCount> firstInstance {};
        u32 total { 0 };
        // Prop-base height range, for the frustum AABB.
        f32 minY { 0.0f };
        f32 maxY { 0.0f };
        vector<GiProp> giProps; // CPU copy for the GI injection
    };

    // One pooled instance buffer for every chunk (variable-size blocks —
    // first-fit free list with coalescing; freed blocks cool two frames
    // like the terrain pool's slots, for the same stale-command reason).
    struct InstancePool {
        // Sized for the max vegetation ring (24 chunks): ~2600
        // resident chunks x ~500 instances. 32 B each.
        static constexpr u32 kCapacity = 1280 * 1024; // instances (~40 MB)
        rhi::UniqueBuffer buffer;
        struct Block {
            u32 offset { 0 };
            u32 size { 0 };
        };
        vector<Block> freeBlocks; // sorted by offset, coalesced
        array<vector<Block>, 2> cooling;
        u32 alloc(u32 size);
        void free(u32 offset, u32 size) { cooling[0].push_back({ offset, size }); }
        void tick(); // cooling drain + sorted insert + coalesce
    };
    struct VariantMesh {
        rhi::UniqueBuffer vertexBuffer;
        rhi::UniqueBuffer indexBuffer;
        u32 indexCount { 0 };
        // Textured plants: per-variant albedo (+ normal map, binding 3),
        // bound as group 1 in place of the leaf-mask atlas.
        rhi::UniqueTexture albedo;
        rhi::UniqueTexture normalMap;
        rhi::UniqueBindGroup albedoGroup;
        // Low-detail twin (tree variants only; empty = use the main mesh).
        rhi::UniqueBuffer lowVertexBuffer;
        rhi::UniqueBuffer lowIndexBuffer;
        u32 lowIndexCount { 0 };
        // Ultra twin (bare-icosahedron lobes; empty = stop at low).
        rhi::UniqueBuffer ultraVertexBuffer;
        rhi::UniqueBuffer ultraIndexBuffer;
        u32 ultraIndexCount { 0 };
        // Hero-near twin (colonized tree variants only; empty = stop at
        // hero): double ring sides + one more curve subdivision, drawn
        // within kNearDetailDistance of the camera.
        rhi::UniqueBuffer nearVertexBuffer;
        rhi::UniqueBuffer nearIndexBuffer;
        u32 nearIndexCount { 0 };
        // Shadow proxy for the far cascades (colonized trees: solid
        // metaball blobs instead of the card cloud — see
        // generateColonizedTreeShadowProxy). Empty = cast with the LODs.
        rhi::UniqueBuffer casterVertexBuffer;
        rhi::UniqueBuffer casterIndexBuffer;
        u32 casterIndexCount { 0 };
    };

    // The canonical canopy LOD pick — ONE rule for the CPU draw() and
    // the GPU-driven collectDrawCandidates, so the two paths cannot
    // drift: 0 = hero, 1 = low twin, 2 = ultra, 3 = hero-near
    // (`nearChunk` already folds the cheb<=1 + world-distance test).
    u32 canopyLevel(const VariantMesh& mesh, u32 variant, i32 cheb,
                    bool nearChunk, bool forceLowDetail) const;
    // The (vertex buffer, index buffer, index count) of one canopy level.
    struct LevelMesh {
        rhi::BufferHandle vertices {};
        rhi::BufferHandle indices {};
        u32 indexCount { 0 };
    };
    static LevelMesh levelMesh(const VariantMesh& mesh, u32 level);

    void createVariantMeshes(rhi::Device& device, u32 terrainSeed);
    void destroyVariantMeshes(rhi::Device& device);
    void uploadVariantMesh(rhi::Device& device, u32 variant,
                           const MeshData& mesh);
    void uploadLowDetailMesh(rhi::Device& device, u32 variant,
                             const MeshData& mesh);
    void uploadUltraDetailMesh(rhi::Device& device, u32 variant,
                               const MeshData& mesh);
    void uploadNearDetailMesh(rhi::Device& device, u32 variant,
                              const MeshData& mesh);
    void uploadShadowProxyMesh(rhi::Device& device, u32 variant,
                               const MeshData& mesh);
    void buildPipeline(rhi::Device& device, ShaderLibrary& shaders);
    void buildCasterPipeline(rhi::Device& device, ShaderLibrary& shaders);
    // (Re)generates the shared leaf-cluster cutout mask the foliage cards
    // sample (generateLeafMaskPixels) and its bind group.
    void rebuildLeafMask(rhi::Device& device);
    // The slot's species: its override, else the live global params.
    TreeSpecies speciesFor(u32 slot) const;

    // The shared ring mechanics live in core::ChunkStreamer.
    core::ChunkStreamer<Chunk, VariantBuckets> streamer;
    InstancePool instancePool;
    u32 meshSeed { 0 }; // last create/regenerate seed (reseedVariantMeshes)
    u32 instances { 0 };
    u32 lastDrawn { 0 };
    // draw()'s per-frame chunk collection (visibility verdict + LOD
    // inputs), reused so the (variant × level) loops walk a compact
    // vector instead of re-traversing the chunk map ~100× per frame.
    struct DrawChunkRef {
        const Chunk* chunk { nullptr };
        i32 cheb { 0 };
        bool nearChunk { false };
    };
    vector<DrawChunkRef> drawScratch;
    u32 frameIndices { 0 };       // reset in update(), summed by draw*()
    u32 frameHighInstances { 0 };  // 320-face canopies drawn this frame
    u32 frameLowInstances { 0 };   // low-twin instances drawn this frame
    u32 frameUltraInstances { 0 }; // ultra-twin instances drawn this frame

    array<VariantMesh, kVariantCount> variantMeshes {};
    // Per tree variant, mesh units: x = height, y = max radial extent,
    // z = crown start height. Zero until the variant lands.
    array<Vec3, kTreeVariants> treeBounds {};
    u64 meshGeneration { 0 }; // treeMeshGeneration()
    struct OverrideMesh {
        MeshData high;
        MeshData low;   // empty = far draws/casters use `high`
        MeshData ultra; // empty = stop at `low`
    };
    std::unordered_map<u32, OverrideMesh> meshOverrides;
    // Per-variant albedo + optional normal map (textured props): CPU
    // copies kept so createVariantMeshes re-uploads after a regenerate.
    struct AlbedoOverride {
        u32 width { 0 };
        u32 height { 0 };
        vector<u8> rgba;
        u32 normalWidth { 0 };
        u32 normalHeight { 0 };
        vector<u8> normalRgba; // empty = flat fallback (1x1 up)
    };
    std::unordered_map<u32, AlbedoOverride> albedoOverrides;
    void uploadVariantAlbedo(rhi::Device& device, u32 variant);
    // 1x1 (128,128,255) bound at the normal slot when a variant has no
    // map (and in the leaf-mask group — cards don't normal-map).
    rhi::UniqueTexture flatNormal;
    rhi::TextureHandle flatNormalHandle(rhi::Device& device);
    // Tree bark: textures + CPU copies (regenerate re-uploads), a WRAP
    // sampler (triplanar tiles past [0,1]), per-tree-slot bind groups
    // (leaf atlas @0 + flat normal @3 + bark albedo @7 + bark
    // normal-height @8 — the shared pipeline layout).
    array<BarkImage, 2> barkImages;
    array<BarkImage, 2> barkNrmImages;
    array<rhi::UniqueTexture, 2> barkTextures;
    array<rhi::UniqueTexture, 2> barkNrmTextures;
    rhi::UniqueSampler barkSampler;
    // Textured props sample with REPEAT: scan uvs can exceed [0,1]
    // (rock_boulder_dry reaches u = 2.25) — the atlas' clamp sampler
    // smeared the last texel column into stripes across one face.
    rhi::UniqueSampler propAlbedoSampler;
    void rebuildTreeBarkGroups(rhi::Device& device);
    // Shared leaf-cluster cutout mask (all tree variants; cards only).
    array<Vec4, kLeafStyleCount> leafSeasonTable {};
    rhi::UniqueTexture leafMask;
    rhi::UniqueSampler leafMaskSampler;
    rhi::UniqueBindGroup leafMaskGroup;
    WatchedPipeline pipeline;
    WatchedPipeline casterPipeline;
    // Showcase mode (tool scenes): explicit instances of variant 0.
    rhi::UniqueBuffer showcaseInstances;
    u32 showcaseCount { 0 };

    // Async reseed state (reseedVariantMeshesAsync): inputs snapshotted
    // by value, outputs filled by the worker, swapped in pumpReseed().
    struct ReseedJob {
        u32 seed { 0 };
        array<TreeSpecies, kTreeVariants> species {}; // resolved per slot
        std::filesystem::path aoCacheDir;
        // [variant][lod] — 3 = the hero-near twin (colonized only).
        array<array<MeshData, 4>, kTreeVariants> lods;
        array<MeshData, kTreeVariants> casters;        // colonization only
        std::atomic<u32> completed { 0 };
        u32 total { 1 };
        std::atomic<bool> done { false };
    };
    void pumpReseed(rhi::Device& device); // main thread, from update()
    sptr<ReseedJob> reseedJob;
    core::JobSystem* reseedJobs { nullptr };
    bool reseedQueued { false };
    u32 reseedQueuedSeed { 0 };
};

// The family table is THE partition of the variant slots: one row per
// enum value, contiguous from slot 0, covering every slot, with the
// kFirst*/k*Variants constants as its first/count columns.
static_assert(std::size(VegetationSystem::kFamilies) ==
              static_cast<size_t>(VegetationSystem::PropFamily::Count));
static_assert(VegetationSystem::kFamilies[0].first == 0);
static_assert([] {
    for (size_t f = 1; f < std::size(VegetationSystem::kFamilies); ++f) {
        if (VegetationSystem::kFamilies[f].first !=
            VegetationSystem::kFamilies[f - 1].end()) {
            return false;
        }
    }
    return true;
}());
static_assert(VegetationSystem::kFamilies[std::size(VegetationSystem::kFamilies) - 1].end() ==
              VegetationSystem::kVariantCount);
static_assert(VegetationSystem::familyTraits(VegetationSystem::PropFamily::Tree).count ==
                  VegetationSystem::kTreeVariants &&
              VegetationSystem::familyTraits(VegetationSystem::PropFamily::Rock).first ==
                  VegetationSystem::kFirstRock &&
              VegetationSystem::familyTraits(VegetationSystem::PropFamily::Bush).first ==
                  VegetationSystem::kFirstBush &&
              VegetationSystem::familyTraits(VegetationSystem::PropFamily::Debris).first ==
                  VegetationSystem::kFirstDebris &&
              VegetationSystem::familyTraits(VegetationSystem::PropFamily::Plant).first ==
                  VegetationSystem::kFirstPlant &&
              VegetationSystem::familyTraits(VegetationSystem::PropFamily::Mass).first ==
                  VegetationSystem::kFirstMass &&
              VegetationSystem::familyTraits(VegetationSystem::PropFamily::Pebble).first ==
                  VegetationSystem::kFirstPebble);
static_assert(VegetationSystem::familyOf(VegetationSystem::kFirstPebble) ==
                  VegetationSystem::PropFamily::Pebble &&
              VegetationSystem::familyOf(VegetationSystem::kFirstRock - 1) ==
                  VegetationSystem::PropFamily::Tree &&
              VegetationSystem::familyOf(VegetationSystem::kVariantCount) ==
                  VegetationSystem::PropFamily::Count);

// Pure CPU scatter for one chunk, runs on worker threads. Deterministic.
// The forest-belt mask (broad noise thresholded) — FarTerrain raises and
// darkens its coarse mesh with the SAME mask, so the distant forest
// fringe continues the real scatter past the vegetation ring.
f32 forestMask(u32 seed, f32 x, f32 z);
// The forest belt AS THE BIOME WANTS IT: the mask scaled by the blended
// forestDensity (dense woods saturate, a clearing or a marsh keeps a
// few trees). Every consumer of the belt reads this one — trees,
// litter, ferns, bushes, the far canopy, the grass habitat — so they
// agree where the woods are.
f32 forestAt(const TerrainParams& params, f32 x, f32 z);

// Per-rule cost census of one chunk's scatter (the bench's instrument,
// `cooker scatter-bench`): candidates drawn, past the cheap gates, and
// accepted, with the wall time of the three per-candidate phases —
// ground (height + normal), the local-water test, and the rule's
// accept/preAccept (the terrain queries). Null = no timing, no cost.
struct ScatterTiming {
    struct Row {
        u64 candidates { 0 };
        u64 gated { 0 }; // past sea / slope / tree line / water
        u64 accepted { 0 };
        u64 skipped { 0 }; // chunks the grass-presence ceiling skipped
        f64 groundMs { 0.0 };
        f64 waterMs { 0.0 };
        f64 acceptMs { 0.0 };
    };
    Row rows[static_cast<size_t>(VegetationSystem::PropFamily::Count)];
};

VegetationSystem::VariantBuckets scatterProps(const TerrainParams& params,
                                              i32 cx, i32 cz,
                                              f32 treeFadeEnd = 880.0f,
                                              ScatterTiming* timing = nullptr);

// The TREE rule of scatterProps replayed for one chunk by another
// consumer (the far impostor bake): the same candidate grid, seed, draw
// order and gates, so every emitted instance IS the tree the vegetation
// ring will scatter there (position, variant, scale, yaw, tint). The
// caller supplies the ground (its own height grid instead of the exact
// terrain — a tree can only move across a gate at the margins) and the
// local-water test; `keep(index)` thins the candidates BEFORE any
// terrain work (a stable subset far out, the same trees whatever the
// bake origin). The tree rule's krummholz bushes come out with their
// bush variant — skip variants >= kTreeVariants.
struct TreeReplayGround {
    f32 h;
    f32 slope; // 1 - n.y
};
void replayTreeScatter(
    const TerrainParams& params, i32 cx, i32 cz,
    const std::function<bool(u32 index)>& keep,
    const std::function<TreeReplayGround(f32 x, f32 z)>& ground,
    const std::function<bool(f32 x, f32 z, f32 h, f32 margin)>& underWater,
    const std::function<void(const VegetationSystem::Instance&, u32 variant)>&
        emit);

} // namespace render
