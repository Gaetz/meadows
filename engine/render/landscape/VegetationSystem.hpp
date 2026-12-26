#pragma once

#include <functional>

#include <atomic>
#include <filesystem>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "engine/core/Hash.hpp"
#include "engine/core/Defines.hpp"
#include "engine/render/Frustum.hpp"
#include "engine/assets/MeshData.hpp"
#include "engine/core/ChunkStreamer.hpp"
#include "engine/render/landscape/StoneMesh.hpp"
#include "engine/render/landscape/GpuOcclusion.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rock/Cliff.hpp"
#include "engine/terrain/GroundRelief.hpp"
#include "engine/rock/Rock.hpp" // RockType (by-value species)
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
namespace terrain {
struct WaterSimSnapshot;
}

// Procedural props: trees, rocks and bushes. A handful of
// generated mesh variants are built once; worker threads scatter instances
// per chunk — trees into FOREST BELTS (low-frequency mask over grassy,
// gently sloped, mid-altitude ground), rocks sparsely everywhere including
// the alpine zone, bushes on grass with a bias toward forest edges — all
// deterministic per seed. Streaming skeleton identical to GrassSystem, with
// a wider ring since props carry to the fog line. Draws are grouped
// variant-major: one instanced draw per (variant, chunk) pair, using
// firstInstance offsets into the chunk's variant-sorted instance buffer.
struct CliffTops; // CliffDressing.hpp

class VegetationSystem {
public:
    static constexpr u32 kTreeVariants = 12;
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
    TreeSilhouette treeSilhouette(f32 meanScale) const;
    // Per tree variant, mesh units (x = height, y = max radial extent,
    // z = crown start height; zero until the variant lands).
    const array<Vec3, kTreeVariants>& treeBoundsAll() const {
        return treeBounds;
    }
    // The same three of any variant (another prop has no bare trunk).
    Vec3 propBounds(u32 variant) const {
        if (variant < kTreeVariants) {
            return treeBounds[variant];
        }
        return variant < kVariantCount
                   ? Vec3 { variantExtents[variant].top,
                            variantExtents[variant].radial, 0.0f }
                   : Vec3 { 0.0f };
    }
    // Bumps whenever a tree variant's full-detail mesh lands (generate,
    // reseed, authored override): the impostor atlas re-bakes on it.
    u64 treeMeshGeneration() const { return meshGeneration; }
    bool treeVariantReady(u32 variant) const {
        return variant < kTreeVariants &&
               variantMeshes[variant].indexCount != 0;
    }
    static constexpr u32 kRockVariants = 4;
    static constexpr u32 kBushVariants = 4;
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
    // The masses of a cliff (docs/PAYSAGE.md): generated outcrops and
    // slabs, 8 to 25 m once scaled, set close on the steep rock faces
    // and turned along the regional bedding.
    static constexpr u32 kOutcropVariants = 6;
    static constexpr u32 kVariantCount =
        kTreeVariants + kRockVariants + kBushVariants + kDebrisVariants +
        kPlantVariants + kMassVariants + kPebbleVariants + kOutcropVariants;
    static constexpr u32 kFirstRock = kTreeVariants;
    static constexpr u32 kFirstBush = kTreeVariants + kRockVariants;
    static constexpr u32 kFirstDebris = kFirstBush + kBushVariants;
    static constexpr u32 kFirstPlant = kFirstDebris + kDebrisVariants;
    static constexpr u32 kFirstMass = kFirstPlant + kPlantVariants;
    static constexpr u32 kFirstPebble = kFirstMass + kMassVariants;
    static constexpr u32 kFirstOutcrop = kFirstPebble + kPebbleVariants;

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
        Outcrop,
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
        { kFirstOutcrop, kOutcropVariants, true, 1, true },         // Outcrop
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
    // What a variant's fragments are made of: each kind has its own shader,
    // one body compiled for it (prop_surface.glsl). A shader that carried
    // all three cost the M1 two milliseconds a frame in a wood.
    // The cliffs wear the stone's two over their own vertices (StoneMesh.hpp).
    enum class PropSurface : u8 { Wood, Textured, Stone, CliffStone,
                                  CliffWall, Count };
    static constexpr const char* kSurfaceShaders[] = { "tree", "prop_textured",
                                                       "prop_stone",
                                                       "prop_stone",
                                                       "prop_wall" };
    static_assert(std::size(kSurfaceShaders) ==
                  static_cast<size_t>(PropSurface::Count));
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
    // The species of each tree slot, from the records (TreeFloraBuilder);
    // unset = a plain broadleaf. Slot partition contract:
    // 0..kBroadleafVariants-1 = broadleaf, the rest = conifer; without a flora
    // (TerrainParams::treeFlora) the altitude bands pick among them.
    struct TreeSpecies {
        sptr<const TreeSpeciesParams> grown {};
        i32 leafSlot { 0 }; // its tile of the leaf atlas
    };
    // Every level of one tree: far, mid, near, the camera's chunk, and the
    // far cascades' caster. Any thread.
    struct TreeLevels {
        array<MeshData, 4> mesh;
        MeshData caster;
    };
    static TreeLevels buildTree(const TreeSpecies& species, u32 seed);
    static constexpr u32 kBroadleafVariants = 7;
    // Tiles of the leaf atlas.
    static constexpr i32 kLeafStyleCount = propenc::kLeafTileCount;
    array<std::optional<TreeSpecies>, kTreeVariants> treeSpecies {};
    // Per-slot season data (rgb = autumn tint, a = seasonality), filled
    // by rebuildLeafMask from the claiming species — the frame UBO
    // ships it to tree.vert/frag.
    const array<Vec4, kLeafStyleCount>& leafSeason() const {
        return leafSeasonTable;
    }
    // Per slot: the leaves' own colour, a = 1 when the slot pictures sprigs.
    const array<Vec4, kLeafStyleCount>& leafColour() const {
        return leafColourTable;
    }
    // The bush slots' species; unset = a plain shrub.
    array<std::optional<TreeSpecies>, kBushVariants> bushSpecies {};
    // The species grown in a tree or bush slot, null when none is.
    const TreeSpeciesParams* grownAt(u32 variant) const;
    // Chunk-AABB pads for the culling tests (draw/drawDepth): chunk
    // min/maxY track prop BASES, so Y must absorb the tallest scaled
    // tree (~7.5 m mesh x 11.2 scale) and XZ the widest canopy overhang.
    static constexpr f32 kPropPadXz = 26.0f;
    static constexpr f32 kPropPadY = 86.0f;
    // Scatter jobs are budgeted (see TerrainSystem — the unbudgeted ring
    // edge was part of the fast-travel stutter): this many per frame on a
    // small machine, more with the workers (ChunkStreamer::requestBudget).
    // Uploads go by frame time (ChunkStreamer::kUploadMsBudget).
    static constexpr u32 kMinRequestsPerFrame = 4;

    void create(rhi::Device& device, ShaderLibrary& shaders,
                core::JobSystem& jobSystem, u32 terrainSeed);
    void destroy(rhi::Device& device);

    // Streaming pump — main thread, once per frame (top of render).
    // `holdRequests`: keep the ring from scattering (sandbox boot, before
    // the base regions are published — see TerrainSystem::update).
    void update(rhi::Device& device, const TerrainParams& params,
                const Vec3& cameraPos, bool holdRequests = false);

    // The scatter keeps off the BAKED water, the same for everyone; the live
    // water runs further, and a shrub on the bed of a flood reads as a
    // mistake. Where one's foot is under it, it is not drawn; it comes back
    // when the water goes. `sim` = the water on display, null = none. Main
    // thread, once a frame: a few chunks each time. Trees stay: they stand
    // in a flood, and their trunks are solid.
    void hideDrowned(rhi::Device& device,
                     const terrain::WaterSimSnapshot* sim);

    // Drops every chunk (terrain seed changed). Variant meshes are reseeded
    // on the next update.
    void regenerate(rhi::Device& device, u32 terrainSeed);

    // Drops only these chunks (cx,cz keys) so update() re-scatters props onto
    // the current terrain — the sculpt path. Non-resident chunks are left to
    // finish streaming. Keys share the terrain chunk grid (keyOf).
    void invalidateChunks(rhi::Device& device, const vector<u64>& keys);

    // Mesh-only swap: variant meshes rebuild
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

    // Stone for the generated rocks (docs/PAYSAGE.md): the same
    // triplanar path as the bark, three sets stored after the two barks:
    // 0 = grey and 1 = brown, the photos of the terrain's cliff layers
    // (the masses of a cliff), 2 = slate, the photo of its rock layer
    // (the boulders and pebbles lying on it). A rock slot draws stone
    // once it has been declared with setRockSlot and its set is resident.
    static constexpr u32 kStoneSets = 4;
    void setStoneTextures(rhi::Device& device,
                          array<BarkImage, kStoneSets> albedo,
                          array<BarkImage, kStoneSets> nrmHeight);
    bool stoneLoaded() const {
        return barkTextures[kFirstStoneSet].get().id != 0;
    }
    // One stone set's look: the knobs a photo needs to sit right on a
    // rock. `bandTurnDeg` turns the side projections so the photo's
    // strata lie along the rock's beds.
    struct StoneLook {
        Vec3 tint { 1.0f };
        f32 tilesPerMeter { 0.22f };
        f32 bandTurnDeg { 0.0f };
    };
    // The look shared by every generated rock, edited live.
    struct RockLook {
        array<StoneLook, kStoneSets> stones { {
            { Vec3 { 1.0f }, 0.20f, -30.0f },
            { Vec3 { 1.0f }, 0.16f, 0.0f },
            { Vec3 { 1.0f }, 0.25f, 0.0f },
            { Vec3 { 1.0f }, 0.12f, 0.0f },
        } };
        f32 hexCell { 0.85f };      // anti-repetition lattice (uv units)
        f32 hexSharpness { 6.0f };
        f32 parallax { 0.05f };     // relief depth (uv units)
        // Deposits on what faces up: strength, the upward slope (the
        // normal's y) they start at, snow above the snow line, the moss
        // share of the soil, and how far a deposit smooths the stone.
        f32 depositStrength { 0.85f };
        f32 depositSlope { 0.72f };
        f32 snowStrength { 1.0f };
        f32 mossShare { 0.35f };
        f32 depositSoften { 0.7f };
        // The form of a large face (prop_triplanar.glsl uMatter3): the
        // stone's own relief read `formScale` times larger, how far it
        // turns the normal and darkens its hollows; and the turf on the
        // flat tops of the masoned cliffs.
        f32 formScale { 0.22f };
        f32 formNormal { 4.0f };
        f32 formShade { 0.6f };
        f32 cliffTurf { 1.0f };
        // What a cliff's faces carry beyond their photo (prop_rock.glsl,
        // rockFace), 0 = none: streaks running down, patches of lighter
        // and darker stone, strata along the beds.
        f32 cliffStreaks { 0.6f };
        f32 cliffPatches { 0.6f };
        f32 cliffStrata { 0.5f };
        // The width (m) of the band where a cliff's stone meets the
        // ground: it gives way to it over part of that, and takes its
        // colour and normal over the rest (prop_rock.glsl). 0 = none.
        f32 cliffContact { 0.6f };
        // The turf of a cliff is the ground's own grass, textures and
        // climate stages (terrain_grass.glsl); off = a flat green.
        bool cliffGroundGrass { true };
    };
    RockLook rockLook {};
    // The ground's splat arrays for the prop pass
    // (TerrainSystem::groundTexturesGroup), set by the renderer each
    // frame and bound with the pass's own groups.
    rhi::BindGroupHandle groundTextures {};
    // The MASONED CLIFFS (docs/PAYSAGE.md, rock/Cliff.hpp): the steep
    // ground of each chunk within `reach` rebuilt as fitted blocks, one
    // mesh per chunk, drawn as a rock prop in the stone of the ground
    // it stands on — the photo of the ground's cliff layer where the
    // rock is exposed, of its rock layer elsewhere — under the ground's
    // region tint. Edited live: a change rebuilds the chunks.
    struct CliffLook {
        bool enabled { true };
        f32 reach { 500.0f }; // m: drawn this far, fading at the end
        rock::CliffParams blocks;
        // Occlusion baked in the creases: it costs seconds per chunk on
        // its worker, where the blocks themselves take tens of
        // milliseconds.
        bool occlusion { false };
        // Every chunk's blocks are checked, as they are built, against
        // the ground they must leave open (cliffFaults). A check for
        // the developer: it costs a ground reading per sampled point.
        bool audit { false };
        // The blocks are drawn as their tall scales
        // (rock::CliffForm::scalesOnly); nearer than this (m) as the stones
        // the scales break into, over which they dissolve. 0 = never.
        f32 stoneDistance { 70.0f };
        // The stones of a chunk nearer than this (m) have their edges
        // rounded: further off a bevel is thinner than a pixel, and dear.
        f32 roundedDistance { 24.0f };
        bool operator==(const CliffLook&) const = default;
    };
    CliffLook cliffs {};
    // The cliffs FAR away (docs/PAYSAGE.md): past the blocks' reach the
    // same blocks, tile by tile in one mesh, without the cuts too shallow
    // to be seen from there (rock::CliffForm). Built once per tile on a
    // worker and kept on disk.
    struct FarCliffLook {
        bool enabled { true };
        f32 reach { 2000.0f }; // m
        f32 leastCut { 1.0f }; // m: how far a far block may be off its own
        // Past the tiles the far ground itself is raised by what the
        // blocks add to a steep face, in the mean (FarTerrain).
        bool raiseFarGround { true };
        bool operator==(const FarCliffLook&) const = default;
    };
    FarCliffLook farCliffs {};
    static constexpr f32 kFarCliffTile = 512.0f; // m a side
    static constexpr u32 kFarCliffParts = 64; // the tile's chunks, 8 by 8
    // The tiles' cache on disk: its size, and how much it may grow between
    // two looks at it.
    static constexpr u64 kFarCacheBytes = u64 { 500 } * 1000 * 1000;
    static constexpr u64 kFarCacheCheck = u64 { 20 } * 1000 * 1000;
    // What one chunk holds of its tile's indices: the unit that is culled.
    struct FarCliffPart {
        u32 first { 0 };
        u32 count { 0 };
        // Its blocks' own bounds, in the tile's frame: they overhang the
        // chunk's square by up to a third of it.
        Vec3 lo { 0.0f };
        Vec3 hi { 0.0f };
    };
    struct FarCliffBuilt {
        MeshData mesh; // in the tile's frame (its min corner, y world)
        StoneMeshData packed; // the same for the GPU, made by the streamer
        array<FarCliffPart, kFarCliffParts> parts {};
        u32 stone { 0 };
        f32 milliseconds { 0.0f };
        bool fromDisk { false };
    };
    // One tile's blocks: a pure function of its arguments.
    static FarCliffBuilt buildFarCliffTile(const TerrainParams& params,
                                           const rock::CliffParams& blocks,
                                           f32 leastCut, i32 tx, i32 tz);
    u32 farCliffTileCount() const { return farCliffTiles; }
    u32 farCliffTriangleCount() const { return farCliffTriangles; }
    u32 cliffStoneTriangleCount() const { return stoneTriangles; }
    // What the cliffs' meshes hold on the GPU: the near blocks, the far
    // tiles, the stones.
    struct CliffBytes {
        u64 blocks { 0 };
        u64 tiles { 0 };
        u64 stones { 0 };
    };
    CliffBytes cliffBytes() const;
    // Chunks where rock shows from afar whose near blocks are not there yet,
    // within the blocks' reach of the eye.
    u32 cliffChunksAwaited() const;
    // Whether a chunk's near blocks are there, or known to be none.
    bool cliffArrived(u64 key) const;
    // One chunk's blocks as plain triangles in the world, for whoever
    // must collide with what is drawn (the bake is a pure function of
    // its arguments). Empty where the chunk holds no cliff.
    struct CliffSolid {
        vector<Vec3> vertices;
        vector<u32> indices;
    };
    // The resident cliffs as rock standing on the ground, for the water
    // simulation: non-null once since the last call when a chunk's rock
    // came or went, with the rect (min x, min z, max x, max z) that
    // changed.
    sptr<const terrain::GroundRelief> takeCliffRelief(Vec4& changed);
    // The blocks of a chunk for whoever dresses its ground (the grass, the
    // talus), null where there are none or they are still awaited.
    sptr<const CliffTops> cliffTops(i32 cx, i32 cz) const;
    // All of them, once none is awaited any more within the blocks' reach
    // (null until then), and which set of them it is.
    std::optional<vector<sptr<const CliffTops>>> settledCliffTops() const;
    u32 cliffGeneration() const { return cliffEpoch; }
    static CliffSolid chunkCliffSolid(const TerrainParams& params,
                                      const rock::CliffParams& blocks, i32 cx,
                                      i32 cz, bool stones = false);
    // Stone found where none should stand: within the headroom over a
    // path, over a river's course, or over a lake.
    struct CliffFault {
        enum class Kind : u8 { Path, River, Lake };
        Kind kind { Kind::Path };
        Vec3 at { 0.0f }; // one such point of the stone, in the world
        u32 points { 0 }; // how many sampled points of the chunk's stone
    };
    // The faults of the resident chunks, the largest first; empty
    // unless `cliffs.audit` was set when they were built.
    vector<CliffFault> cliffFaults() const;
    u32 cliffChunkCount() const { return cliffChunks; }
    // Chunks whose plants are there (console `jobs`).
    u32 residentChunkCount() const {
        u32 there = 0;
        for (const auto& [key, chunk] : streamer.chunks) {
            there += chunk.resident ? 1 : 0;
        }
        return there;
    }
    u32 cliffTriangleCount() const { return cliffTriangles; }
    // Declares a slot as generated rock: `tiltRad` is its beds' dip (the
    // projection follows them), `stoneSet` its stone, `textureScale` how
    // many times finer the photo is laid than the set's tiles per metre.
    // Call after the slot's mesh is set; a textured (scanned) slot
    // ignores it.
    // `groundLike` = a piece of the ground itself (a masoned cliff): it
    // takes the region's tint, the form map and the turf.
    void setRockSlot(rhi::Device& device, u32 variant, f32 tiltRad,
                     u32 stoneSet, f32 textureScale = 1.0f,
                     bool groundLike = false);
    // Per-slot rock TYPES of the Rock (boulder), Pebble and Outcrop families,
    // wired by the scene from the rock-type records (the treeSpecies
    // pattern); an unwired slot draws from rock::baseType. Applied by
    // reseedVariantMeshes / regenerate.
    struct RockSpecies {
        rock::RockType type {};
        u32 stoneSet { 0 };
        f32 textureScale { 1.0f };
    };
    array<std::optional<RockSpecies>, kRockVariants> boulderSpecies {};
    array<std::optional<RockSpecies>, kPebbleVariants> pebbleSpecies {};
    array<std::optional<RockSpecies>, kOutcropVariants> outcropSpecies {};
    // What each boulder slot's mesh occupies, mesh units (the collision
    // boxes); zero while a slot is not generated.
    const array<rock::RockBounds, kRockVariants>& boulderBounds() const {
        return boulderBoundsTable;
    }
    // A/B against the scanned rocks: while set, the scatter flags the
    // Rock and Pebble instances as textured props (the scans' real uv);
    // the scene owns the mesh overrides. Changing it needs regenerate().
    bool scannedRocks { false };
    // Forgets a slot's authored mesh and albedo: the generated mesh comes
    // back at the next reseedVariantMeshes.
    void clearVariantOverride(u32 variant);
    // Marks a generated mesh as rigid triplanar matter (PropEncoding.hpp:
    // no sway, the slot's bark or stone instead of mesh uv).
    static void flagTriplanar(MeshData& mesh);
    array<u8, kTreeVariants> variantBark {
        { 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1 }
    };
    bool barkGroupsDirty { false }; // panel edits; applied in update()
    // Fade the resident chunks scattered with (per-instance, frozen):
    // a live radius change re-scatters the ring against it. -1 = none.
    u32 drownTurn { 0 }; // whose chunks' turn it is (hideDrowned)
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
                      const u32* groupCount, const Frustum* frustum,
                      const std::unordered_set<u64>* occluded = nullptr);

    // Chunks the last culled draw() recorded (for the debug panel).
    u32 drawnLastFrame() const { return lastDrawn; }
    // The ring's triangle load by (variant, level), no frustum or
    // occlusion culling: what the resident chunks in reach would cost
    // if every one drew, largest first.
    // A diagnostic for the `vegload` console command.
    str describeLoad(const Vec3& cameraPos) const;
    // CPU-side geometry counters, summed across every pass this frame
    // (mid-pass GPU timestamps are meaningless on Metal).
    u32 indicesThisFrame() const { return frameIndices; }
    // Nothing of this system is drawn this frame (an interior): the
    // counters say so instead of keeping the last exterior frame's.
    void clearFrameCounters() { frameIndices = 0; }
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
    // `texelWorld` = the size of one shadow texel (m): a prop smaller
    // than it draws no shadow, only noise, and is left out. 0 = keep all.
    void drawDepth(rhi::CommandBuffer& cmd,
                   rhi::BindGroupHandle frameBindGroup,
                   rhi::BindGroupHandle casterBindGroup, const Vec3& cameraPos,
                   i32 maxChunkDistance, const Frustum* frustum = nullptr,
                   bool ultraDetail = false, f32 texelWorld = 0.0f);

    u32 propTotal() const { return instances; }

    // One placed prop. Layout mirrors tree.vert's instance attributes.
    struct Instance {
        Vec4 positionScale; // xyz = terrain point, w = uniform scale
        // x = yaw, y = tint jitter (also the thinning key), z = sway
        // phase, w = fade end in meters. The z/w lanes carry the rigid
        // and textured flags as negative values — PropEncoding.hpp.
        Vec4 params;
    };

    // Tool scenes (tree and rock builders): when set, draw()/drawDepth()
    // render ONLY these explicit instances, and update() skips the scatter
    // streaming — the showcase replaces the streamed world, it does not
    // overlay it. All with `variant`'s mesh, or, for a `row`, each with the
    // next variant's. Empty list = off.
    void setShowcase(rhi::Device& device, const vector<Instance>& list,
                     u32 variant = 0, bool row = false);
    // The level the showcase draws: 3 the nearest there is, 0 near, 1 mid,
    // 2 far (levelMesh's order).
    u32 showcaseLevel { 3 };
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
        u8 variant;    // its mesh (propBounds)
    };
    // Appends props within `halfSpan` (Chebyshev) of `center`, nearest
    // chunks first, until `out` reaches `maxProps`.
    void collectGiProps(const Vec3& center, f32 halfSpan,
                        vector<GiProp>& out, size_t maxProps) const;

private:
    static constexpr u32 kNoOffset = 0xffffffffu;

    // Fine culling (docs/RENDERING.md §4.5). A chunk padded for the
    // largest prop is 116 m wide: around the camera half the triangles
    // it submits lie outside the frustum. Within kFineCullRing a
    // variant's instances go cell by cell (kCullCells per chunk side),
    // each cell with the box of ITS instances grown by the variant's
    // measured extent (VariantExtent). Same instances, same order of
    // operations per instance: the image does not change.
    static constexpr u32 kCullCells = 4;
    static constexpr i32 kFineCullRing = 4; // chunks (Chebyshev)
    // The cell candidates a frame may add; past it a chunk goes whole.
    static constexpr u32 kFineCullBudget = 12288;
    // tree.vert's gust moves a vertex by 0.0672 x wind strength per unit
    // of scale: holds up to a strength of 7.
    static constexpr f32 kSwayReach = 0.5f;
    struct CullRange {
        u32 first { 0 }; // relative to the chunk's pool block
        u32 count { 0 };
        Vec3 lo {};      // the instances' positions
        Vec3 hi {};
        f32 maxScale { 0.0f };
    };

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
        // The farthest fade end among the chunk's instances of each
        // variant (m): past it every one of them has dissolved
        // (propPresence), so the chunk submits nothing for the variant.
        array<f32, kVariantCount> reach {};
        array<f32, kVariantCount> maxScale {}; // the largest instance's
        u32 total { 0 };
        // Prop-base height range, for the frustum AABB.
        f32 minY { 0.0f };
        f32 maxY { 0.0f };
        vector<GiProp> giProps; // CPU copy for the GI injection
        // The shrubs and low plants, which leave the picture where the
        // live water drowns their foot (hideDrowned).
        struct LowPlant {
            u32 slot { 0 }; // in the chunk's block of the pool
            f32 scale { 1.0f };
            Vec3 foot { 0.0f };
            bool hidden { false };
        };
        vector<LowPlant> lowPlants;
        // A variant's instances cell by cell (they are packed in cell
        // order): ranges [rangeFirst[v], rangeFirst[v + 1]).
        vector<CullRange> ranges;
        array<u16, kVariantCount + 1> rangeFirst {};
    };

    // Packs a chunk's props into the pool and publishes them, in place of
    // what it showed before; false when the pool is full.
    bool landProps(rhi::Device& device, u64 key, Chunk& chunk,
                   VariantBuckets props);

    // The extent of a variant's meshes around the instance origin at
    // unit scale, every detail level and the leaf cards' expansion
    // included. Grown as meshes land, never shrunk: it holds across a
    // mesh swap. `known` = some mesh was measured.
    struct VariantExtent {
        f32 radial { 0.0f };
        f32 top { 0.0f };
        f32 bottom { 0.0f }; // <= 0
        bool known { false };
    };
    array<VariantExtent, kVariantCount> variantExtents {};
    void growVariantExtent(u32 variant, const MeshData& mesh);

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
        // plantShadowProxy). Empty = cast with the LODs.
        rhi::UniqueBuffer casterVertexBuffer;
        rhi::UniqueBuffer casterIndexBuffer;
        u32 casterIndexCount { 0 };
    };

    // The canonical canopy LOD pick — ONE rule for the CPU draw() and
    // the GPU-driven collectDrawCandidates, so the two paths cannot
    // drift: 0 = hero, 1 = low twin, 2 = ultra, 3 = hero-near
    // (`nearChunk` already folds the cheb<=1 + world-distance test).
    // `sizesAway` = the distance counted in the prop's own size: the rings
    // are cut for trees, and a shrub a tenth as tall must step down ten
    // times sooner to keep the same triangles per pixel.
    u32 canopyLevel(const VariantMesh& mesh, u32 variant, i32 cheb,
                    bool nearChunk, f32 sizesAway,
                    bool forceLowDetail) const;
    // The size of a variant's largest instance at `scale` (m); 0 = its
    // mesh has not landed.
    f32 propSize(u32 variant, f32 scale) const;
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
    void uploadTree(rhi::Device& device, u32 variant, const TreeLevels& tree);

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
        f32 distance { 0.0f }; // camera to the chunk's square, XZ (m)
    };
    vector<DrawChunkRef> drawScratch;
    vector<DrawChunkRef> casterScratch; // drawDepth()'s, per pass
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
    // The stone sets follow the two barks in the same arrays.
    static constexpr u32 kFirstStoneSet = 2;
    static constexpr u32 kMatterSets = kFirstStoneSet + kStoneSets;
    array<BarkImage, kMatterSets> barkImages;
    array<BarkImage, kMatterSets> barkNrmImages;
    array<rhi::UniqueTexture, kMatterSets> barkTextures;
    array<rhi::UniqueTexture, kMatterSets> barkNrmTextures;
    rhi::UniqueSampler barkSampler;
    void uploadMatterSet(rhi::Device& device, u32 set);
    // The triplanar group of one matter set (leaf atlas + flat normal +
    // the set's albedo and normal-height).
    // `map` takes the textured props' normal slot, which flagged matter
    // leaves unread (a cliff's ground heights).
    rhi::UniqueBindGroup matterGroup(rhi::Device& device, u32 set,
                                     rhi::TextureHandle map = {},
                                     rhi::SamplerHandle mapSampler = {});
    static void uploadMeshBuffers(rhi::Device& device, const MeshData& mesh,
                                  rhi::UniqueBuffer& vertexBuffer,
                                  rhi::UniqueBuffer& indexBuffer,
                                  u32& indexCount);
    // A cliff's mesh on the GPU (StoneMesh.hpp).
    struct StoneBuffers {
        rhi::UniqueBuffer vertices;
        rhi::UniqueBuffer indices;
        rhi::IndexFormat format { rhi::IndexFormat::U16 };
        u32 indexCount { 0 };
        u32 bytes { 0 };

        void upload(rhi::Device& device, const StoneMeshData& mesh);
        void bind(rhi::CommandBuffer& cmd) const;
    };
    // The triplanar material a variant draw pushes (tree.frag BarkPush).
    struct MatterPush {
        Vec4 tintTile;
        Vec4 hex;
        Vec4 matter;
        Vec4 matter2;
        Vec4 matter3;
        Vec4 matter4;
    };
    // Slots declared as generated rock (setRockSlot).
    struct RockSlot {
        bool declared { false };
        f32 tiltRad { 0.0f };
        u32 stoneSet { 0 };
        f32 textureScale { 1.0f };
        // The share of the ground's region tint the stone takes (the
        // ground's own strength knob applies on top).
        f32 groundTint { 0.0f };
        // The shares of RockLook's form map and of its turf the slot
        // takes: for faces of several metres, and for tops the meadow
        // runs onto.
        f32 form { 0.0f };
        f32 turf { 0.0f };
        // The share of RockLook's face fields (streaks, patches, strata)
        // the slot takes: for the faces of a cliff.
        f32 face { 0.0f };
    };
    MatterPush stonePush(const RockSlot& rock) const;
    MatterPush cliffPush(u32 stone) const; // index into kCliffStones

    // One chunk's masoned cliff: its mesh, in the frame of its one
    // instance (the chunk's centre, turned to the regional bedding).
    struct CliffChunk {
        bool resident { false };
        bool stale { false }; // see Chunk::stale
        StoneBuffers mesh;
        rhi::UniqueBuffer instance; // its scale is the meshes' span
        // The same, dissolving near the eye (tree.vert): over its stones.
        rhi::UniqueBuffer overStones;
        f32 span { 1.0f };
        u32 stone { 0 }; // index into kCliffStones
        // The ground's heights around the mesh (CliffBuilt::ground) and
        // the group that binds them with the chunk's stone.
        rhi::UniqueTexture ground;
        rhi::UniqueBindGroup group;
        // What it spans in the world: its blocks overhang its square.
        Vec3 lo { 0.0f };
        Vec3 hi { 0.0f };
        vector<CliffFault> faults;
        sptr<const vector<f32>> relief; // GroundRelief chunk, null = none
        // Null where the chunk holds no cliff.
        sptr<const CliffTops> tops;
        sptr<const VariantBuckets> dressed;
        // The blocks as carved, for their stones, and the mesh's frame.
        sptr<const rock::CliffMasonry> masonry;
        Instance frame {};
    };
public:
    // A chunk's relief for the water (GroundRelief) with its boulders and
    // scree added to the blocks' tops; `blocks` may be null, and so may the
    // result where nothing stands.
    static sptr<const vector<f32>> withBoulders(
        const array<rock::RockBounds, kRockVariants>& bounds,
        const VariantBuckets& props, i32 cx, i32 cz,
        const sptr<const vector<f32>>& blocks);
    // One chunk's blocks, as the ring draws them: a pure function of its
    // arguments. With `lone`, only their mesh in full and those forms (in
    // `made`) are.
    struct CliffBuilt {
        MeshData mesh;
        MeshData scales; // what is drawn; `mesh` is the whole blocks
        StoneMeshData packed; // `scales` for the GPU, made by the streamer
        vector<Vec3> sizes; // rock::CliffMesh::sizes
        sptr<const vector<f32>> relief;
        sptr<const CliffTops> tops;            // CliffChunk's
        sptr<const VariantBuckets> dressed;
        sptr<const rock::CliffMasonry> masonry;
        Instance instance {};
        u32 stone { 0 };
        // The ground's heights above the instance, in the mesh's frame:
        // groundSize texels a side, one a metre, centred on its origin
        // (prop_rock.glsl, groundContact).
        vector<f32> ground;
        u32 groundSize { 0 };
        vector<CliffFault> faults;
        f32 milliseconds { 0.0f }; // the build's cost on its worker
        f32 occlusionMs { 0.0f };  // the share its baked occlusion took
    };
    // The stone sets a cliff may be made of: the ground's rock layer
    // (slate) and its cliff layer.
    static constexpr array<u32, 2> kCliffStones { 2, 3 };
    // A mesh of one chunk's blocks as plain triangles in the world.
    static CliffSolid solidOf(const MeshData& mesh, const Instance& instance);
    // Another form of a chunk's blocks, already carved; `frame` is the
    // chunk's CliffBuilt::instance.
    static MeshData cliffForm(const TerrainParams& params,
                              const rock::CliffMasonry& masonry,
                              const Instance& frame,
                              const rock::CliffForm& form);
    // A chunk's cliff for whoever would otherwise carve it again (the
    // collision). Nothing until it is there; both null = no cliff in it.
    struct CliffShare {
        sptr<const rock::CliffMasonry> masonry;
        sptr<const VariantBuckets> props; // the chunk's, dressed
        Instance frame {};
    };
    std::optional<CliffShare> cliffShare(i32 cx, i32 cz) const;
    static CliffBuilt buildChunkCliff(const TerrainParams& params,
                                      const CliffLook& look, i32 cx, i32 cz,
                                      const vector<rock::CliffForm>& lone = {},
                                      vector<MeshData>* made = nullptr);

private:
    void updateCliffs(rhi::Device& device, const TerrainParams& params,
                      const Vec3& cameraPos, bool holdRequests);
    void dropCliffs();
    // The resident cliffs within reach; the caller has bound the prop
    // pipeline and its frame groups.
    static bool cliffInside(const Frustum& frustum, const CliffChunk& chunk);
    void drawCliffs(rhi::CommandBuffer& cmd,
                    std::optional<PropSurface>& surface,
                    const Frustum* frustum,
                    const std::unordered_set<u64>* occluded);
    // Binds and draws one chunk: its stones near `eye`, its blocks beyond;
    // returns the indices drawn.
    // `wear(solid)` puts on the stone's surface before each draw, without a
    // discard where nothing dissolves; empty = the caster's pass.
    u32 drawCliffChunk(rhi::CommandBuffer& cmd, u64 key,
                       const CliffChunk& chunk, const Vec3& eye,
                       const std::function<void(bool solid)>& wear) const;
    // Its own pipeline: the caller binds its groups again after it.
    void drawCliffsDepth(rhi::CommandBuffer& cmd,
                         rhi::BindGroupHandle frameBindGroup,
                         rhi::BindGroupHandle casterBindGroup,
                         const Vec3& cameraPos, i32 maxChunkDistance,
                         const Frustum* frustum);
    core::ChunkStreamer<CliffChunk, CliffBuilt> cliffStreamer;
    // The same chunks near the eye, broken up into stones; in the frame of
    // the chunk's blocks.
    struct CliffStones {
        bool resident { false };
        bool stale { false };
        StoneBuffers sharp;
        StoneBuffers rounded; // CliffLook::roundedDistance
    };
    struct CliffStonesBuilt {
        StoneMeshData sharp;
        StoneMeshData rounded;
    };
    core::ChunkStreamer<CliffStones, CliffStonesBuilt> stoneStreamer;
    // Everything that streams in waits in one queue: the cliffs, dear to
    // make, never hold more than a share of the workers.
    u32 cliffsInFlight { 0 };
    u32 stonesInFlight { 0 };
    u32 cliffEpoch { 0 }; // moves when the cliffs are made anew
    bool cliffRingFull { false };
    bool plantRingFull { false }; // no plant chunk was missing last frame
    u32 stoneTriangles { 0 };
    void updateStones(rhi::Device& device, const TerrainParams& params,
                      const Vec3& cameraPos, bool holdRequests);
    // The stones to draw for a chunk, null where it is drawn as blocks.
    const CliffStones* stonesOf(u64 key) const;
    struct FarCliffTile {
        bool resident { false };
        StoneBuffers mesh;
        rhi::UniqueBuffer instance; // fades in where the near blocks end
        rhi::UniqueBuffer whole;    // does not: for a chunk still awaited
        u32 stone { 0 };
        array<FarCliffPart, kFarCliffParts> parts {};
    };
    core::ChunkStreamer<FarCliffTile, FarCliffBuilt> farCliffStreamer;
    // Bytes the workers wrote to the tiles' cache since it was last held
    // under its size; it starts due.
    sptr<std::atomic<u64>> farCacheGrown {
        std::make_shared<std::atomic<u64>>(kFarCacheCheck)
    };
    FarCliffLook farCliffsBuilt {};
    u32 farCliffInFlight { 0 };
    u32 farCliffTiles { 0 };
    u32 farCliffTriangles { 0 };
    void updateFarCliffs(rhi::Device& device, const TerrainParams& params,
                         const Vec3& cameraPos, bool holdRequests);
    void dropFarCliffs();
    void drawFarCliffs(rhi::CommandBuffer& cmd,
                       std::optional<PropSurface>& surface,
                       const Frustum* frustum,
                       const std::unordered_set<u64>* occluded);
    CliffLook cliffsBuilt {}; // what the resident chunks were built with
    array<rhi::UniqueBindGroup, 2> cliffGroups;
    rhi::UniqueSampler cliffGroundSampler;
    void bindCliffGround(rhi::Device& device, CliffChunk& chunk);
    Vec3 cliffCamera { 0.0f };
    // The rect of the cliff relief that changed since takeCliffRelief;
    // min > max = nothing.
    Vec4 cliffReliefChanged { 1.0e30f, 1.0e30f, -1.0e30f, -1.0e30f };
    void touchCliffRelief(f32 minX, f32 minZ, f32 maxX, f32 maxZ);
    u32 cliffChunks { 0 };
    u32 cliffTriangles { 0 };
    array<rock::RockBounds, kRockVariants> boulderBoundsTable {};
    RockSpecies rockSpeciesFor(u32 variant) const;
    array<RockSlot, kVariantCount> rockSlots {};
    MatterPush matterPushFor(u32 variant) const;
    // Textured props sample with REPEAT: scan uvs can exceed [0,1]
    // (rock_boulder_dry reaches u = 2.25) — the atlas' clamp sampler
    // smeared the last texel column into stripes across one face.
    rhi::UniqueSampler propAlbedoSampler;
    void rebuildTreeBarkGroups(rhi::Device& device);
    // Shared leaf-cluster cutout mask (all tree variants; cards only).
    array<Vec4, kLeafStyleCount> leafSeasonTable {};
    array<Vec4, kLeafStyleCount> leafColourTable {};
    rhi::UniqueTexture leafMask;
    rhi::UniqueSampler leafMaskSampler;
    rhi::UniqueBindGroup leafMaskGroup;
    // One per PropSurface.
    array<WatchedPipeline, static_cast<size_t>(PropSurface::Count)>
        surfacePipelines;
    PropSurface surfaceOf(u32 variant) const;
    // Binds the surface's pipeline unless `bound` already is it. The bind
    // groups survive (the command buffer replays them), push constants
    // do not: set them after.
    void useSurface(rhi::CommandBuffer& cmd, PropSurface surface,
                    std::optional<PropSurface>& bound) const;
    WatchedPipeline casterPipeline;
    WatchedPipeline cliffCasterPipeline;
    // Showcase mode (tool scenes): explicit instances of one variant.
    rhi::UniqueBuffer showcaseInstances;
    u32 showcaseCount { 0 };
    u32 showcaseVariant { 0 };
    bool showcaseRow { false };

    // Async reseed state (reseedVariantMeshesAsync): inputs snapshotted
    // by value, outputs filled by the worker, swapped in pumpReseed().
    struct ReseedJob {
        u32 seed { 0 };
        array<TreeSpecies, kTreeVariants> species {}; // resolved per slot
        array<TreeLevels, kTreeVariants> trees;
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
                  VegetationSystem::kFirstPebble &&
              VegetationSystem::familyTraits(VegetationSystem::PropFamily::Outcrop).first ==
                  VegetationSystem::kFirstOutcrop);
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

// One of the species at home at a spot (treeSuits), by a draw; -1 and no
// draw where none is. `ofTreeLine`: the height, as a share of the tree line.
i32 pickSpecies(const TerrainParams& params, const vector<TreeHabitat>& species,
                f32 x, f32 z, f32 ofTreeLine, core::HashRng& rng);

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
