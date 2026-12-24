#pragma once

#include <memory>

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"
#include "engine/render/landscape/TreeWood.hpp"

namespace render {

// A species of tree and the generator that grows one from a seed
// (docs/PAYSAGE.md §1.7). Everything is in METRES, for a grown tree; the
// mesh comes out in the scatter's unit (kTreeMetresPerUnit).

enum class TreeHabit : u32 { Broadleaf, Conifer, Shrub };
enum class LeafShape : u32 {
    Ovate, // beech
    Lobed, // oak
    Toothed, // birch: a broad base, a long point
    Rounded, // hazel, alder
    Narrow, // willow
    Needles, // all round the twig, in a flat spray
    Tufts, // long needles in bunches at the twigs' ends: pine
};

struct TreeSpeciesParams {
    TreeHabit habit { TreeHabit::Broadleaf };
    f32 height { 16.0f };
    f32 heightVariety { 0.25f }; // the smallest is this share shorter
    f32 trunkRadius { 0.26f };   // at the foot of a tree of full height
    // The crown, a solid the branches grow to fill. Shares of the height,
    // then of the crown's own height.
    f32 crownBase { 0.28f };
    f32 crownWidth { 0.7f };
    f32 crownPeak { 0.42f };  // where it is widest
    f32 crownFull { 0.55f };  // 0 a barrel .. 1 a lens
    f32 crownLumps { 0.22f }; // how uneven its outline is
    f32 leader { 0.55f };     // how far up the crown the trunk stays one
    // A conifer's branches: storeys up the one trunk (Conifer habit only).
    f32 storey { 0.65f };      // metres between two of them
    f32 storeyLimbs { 5.0f };  // branches in each
    f32 limbAngle { -8.0f };   // degrees over the horizontal, at the foot
    f32 limbAngleTop { 48.0f };// ...and at the top
    f32 limbCurl { 0.25f };    // how the tips turn up again
    f32 bare { 0.0f };         // share of the limbs' length without needles
    // The wood.
    f32 branching { 1.0f }; // how many limbs and twigs
    f32 wander { 0.25f };   // how crooked they grow
    f32 rise { 0.12f };     // toward the sky (+) or the ground (-)
    f32 lean { 0.1f };      // how far from upright it may start
    f32 fineness { 1.0f };  // steps of growth: more = smoother, dearer
    f32 thinning { 1.85f }; // how slowly wood thins as it forks (2 = Leonardo)
    // The look of the wood: rings of `woodSides` at the foot, fewer above.
    i32 woodSides { 8 };
    i32 woodCurves { 0 };       // points added to round each elbow
    f32 woodBends { 0.35f };    // small bends kept rather than straightened
    f32 woodKinks { 0.0f };     // sharp breaks in the branches
    f32 woodUneven { 0.15f };   // rings out of round
    f32 flare { 0.5f };         // the roots' buttress
    f32 flareHeight { 5.0f };   // how high it climbs, in trunk radii
    i32 flareLobes { 5 };
    // The foliage: sprigs, each one card that pictures a leafy twig.
    f32 foliage { 1.0f };
    f32 sprigLength { 1.25f };
    f32 sprigWidth { 0.85f }; // of its length
    f32 droop { 0.25f };      // how the sprigs hang
    f32 sprigVariety { 0.45f }; // longest against shortest
    // Leaves seek the light: 0 = everywhere alike, 1 = the underside and the
    // inside of the crown stay bare.
    f32 lightSeeking { 0.0f };
    // A stylized crown: a few solid lumps in place of the sprigs.
    bool solid { false };
    i32 solidLumps { 9 };
    f32 solidSize { 1.0f };
    f32 solidFlatten { 0.85f };
    LeafShape leafShape { LeafShape::Ovate };
    f32 leafLength { 0.11f };
    f32 leafWidth { 0.5f };   // of its length
    f32 leafDensity { 1.0f };
    f32 leafVariety { 0.35f }; // of their sizes
    Vec3 leafColour { 0.052f, 0.098f, 0.022f }; // linear
    Vec3 autumnColour { 0.30f, 0.13f, 0.025f };
    f32 seasonality { 1.0f }; // 0 = evergreen
    // The bark: which photo, its tint, its tiles per metre.
    u32 bark { 0 };
    Vec3 barkTint { 1.0f };
    f32 barkTileScale { 0.3f };
    f32 barkHexCell { 0.85f };     // the hexagons that hide its repeats
    f32 barkHexSharpness { 6.0f }; // ...and how sharp their seams
};

// The scatter's scale is drawn round this value (treeScaleMin/Max): a mesh of
// height h / kTreeMetresPerUnit stands h metres tall at the mean draw.
inline constexpr f32 kTreeMetresPerUnit = 3.35f;
// ...and the shrubs' (the bush rule draws round 1).
constexpr f32 metresPerUnit(TreeHabit habit) {
    return habit == TreeHabit::Shrub ? 1.0f : kTreeMetresPerUnit;
}

// Where the tree of a variant slot is at home, and what stands in the way of
// a walker: the scatter and the collision read it (TerrainParams::treeFlora).
struct TreeHabitat {
    f32 abundance { 1.0f }; // against the others at home there
    Vec2 temperature { -2.0f, 2.0f };
    Vec2 wetness { -1.0f, 2.0f };
    Vec2 altitude { -9.0f, 1.0f }; // share of the tree line
    f32 trunk { 0.13f };           // radius, in the scatter's unit
};
struct TreeFlora {
    vector<TreeHabitat> variants; // by tree variant
    vector<TreeHabitat> shrubs;   // by bush variant
};

// How well a species does in a climate, abundance included; 0 = not at all.
f32 treeSuits(const TreeHabitat& habitat, f32 temperature, f32 wetness,
              f32 altitude);

// One sprig of foliage: from its foot, along `along`, `across` its width.
struct Sprig {
    Vec3 foot { 0.0f };
    Vec3 along { 0.0f, 1.0f, 0.0f }; // unit
    Vec3 across { 1.0f, 0.0f, 0.0f }; // unit
    Vec3 normal { 0.0f, 1.0f, 0.0f }; // of the crown there, for the light
    f32 length { 1.0f };
    f32 open { 1.0f }; // how much of the sky it sees, 0..1
    f32 tint { 0.5f };
    u32 key { 0 }; // the coarser levels keep the lowest
};

struct GrownPlant {
    vector<WoodNode> wood; // metres
    vector<Sprig> sprigs;  // metres, sorted by key
    f32 height { 0.0f };
    f32 trunkRadius { 0.0f };
    f32 crownBase { 0.0f };
    f32 step { 0.0f }; // the growth step
};

// Deterministic per (seed, species), on any thread.
GrownPlant growPlant(u32 seed, const TreeSpeciesParams& species);

// The mesh of a grown plant. `detail`: 0 far, 1 mid, 2 near, 3 the camera's
// own chunk. `leafSlot`: its tile in the leaf atlas.
MeshData plantMesh(const GrownPlant& plant, const TreeSpeciesParams& species,
                   u32 seed, u32 detail, i32 leafSlot);

// The far cascades' caster: coarse wood (none for a shrub, whose foliage
// hides it) and a few solid balls of foliage.
MeshData plantShadowProxy(const GrownPlant& plant,
                          const TreeSpeciesParams& species, u32 seed,
                          u32 balls = 14);

// The picture on a sprig's card, size x size, RGBA8: r = shade, g = twig
// rather than leaf, a = coverage. The twig's foot is at the middle of the
// first row and grows along the rows.
vector<u8> sprigPixels(u32 size, u32 seed, const TreeSpeciesParams& species);

} // namespace render
