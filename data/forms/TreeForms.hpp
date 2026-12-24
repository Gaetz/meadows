#pragma once

#include "data/forms/Form.hpp"
#include "data/forms/Vocabularies.hpp"

namespace data {

class FormTypeRegistry;

// A species of tree (render::TreeSpeciesParams; docs/PAYSAGE.md §1.7): how it
// grows, its leaves, its bark and where it lives. Lengths in metres, for a
// grown tree.
struct TreeSpeciesForm : Form {
    str habit { "Broadleaf" }; // "Broadleaf", "Conifer", "Shrub"
    i32 order { 0 };           // rank in the table, then the editorId's
    f32 height { 16.0f };
    f32 heightVariety { 0.25f };
    f32 trunkRadius { 0.26f };
    f32 crownBase { 0.28f };
    f32 crownWidth { 0.7f };
    f32 crownPeak { 0.42f };
    f32 crownFull { 0.55f };
    f32 crownLumps { 0.22f };
    f32 leader { 0.55f };
    // Conifers: storeys of limbs up the one trunk; angles in degrees over
    // the horizontal.
    f32 storey { 0.65f };
    f32 storeyLimbs { 5.0f };
    f32 limbAngle { -8.0f };
    f32 limbAngleTop { 48.0f };
    f32 limbCurl { 0.25f };
    f32 bare { 0.0f };
    f32 branching { 1.0f };
    f32 wander { 0.25f };
    f32 rise { 0.12f };
    f32 lean { 0.1f };
    f32 fineness { 1.0f };
    f32 thinning { 1.85f };
    i32 woodSides { 8 };
    i32 woodCurves { 0 };
    f32 woodBends { 0.35f };
    f32 woodKinks { 0.0f };
    f32 woodUneven { 0.15f };
    f32 flare { 0.5f };
    f32 flareHeight { 5.0f };
    i32 flareLobes { 5 };
    f32 foliage { 1.0f };
    f32 sprigLength { 1.25f };
    f32 sprigWidth { 0.85f };
    f32 droop { 0.25f };
    f32 sprigVariety { 0.45f };
    f32 lightSeeking { 0.0f };
    bool solid { false };
    i32 solidLumps { 9 };
    f32 solidSize { 1.0f };
    f32 solidFlatten { 0.85f };
    str leafShape { "Ovate" }; // "Ovate", "Lobed", "Toothed", "Rounded",
                               // "Narrow", "Needles", "Tufts"
    f32 leafLength { 0.11f };
    f32 leafWidth { 0.5f };
    f32 leafDensity { 1.0f };
    f32 leafVariety { 0.35f };
    Vec3 leafColour { 0.052f, 0.098f, 0.022f }; // linear
    Vec3 autumnColour { 0.30f, 0.13f, 0.025f };
    f32 seasonality { 1.0f }; // 0 = evergreen
    str bark { "Oak" };       // "Oak", "Pine"
    Vec3 barkTint { 1.0f };
    f32 barkTileScale { 0.3f };
    f32 barkHexCell { 0.85f };
    f32 barkHexSharpness { 6.0f };
    // Habitat, lowest and highest: BiomeForm's temperature and wetness, and
    // the height as a share of the tree line.
    f32 abundance { 1.0f };
    Vec2 temperature { -2.0f, 2.0f };
    Vec2 wetness { -1.0f, 2.0f };
    Vec2 altitude { -9.0f, 1.0f };

    REFLECT_BEGIN(TreeSpeciesForm, Form)
        REFLECT_FIELD_ENUM(habit, vocab::kTreeHabits)
        REFLECT_FIELD(order)
        REFLECT_FIELD_RANGE(height, 0.3f, 45.0f, 1)
        REFLECT_FIELD_RANGE(heightVariety, 0.0f, 0.8f, 2)
        REFLECT_FIELD_RANGE(trunkRadius, 0.005f, 1.5f, 3)
        REFLECT_FIELD_RANGE(crownBase, 0.0f, 0.9f, 2)
        REFLECT_FIELD_RANGE(crownWidth, 0.1f, 2.5f, 2)
        REFLECT_FIELD_RANGE(crownPeak, 0.05f, 0.95f, 2)
        REFLECT_FIELD_RANGE(crownFull, 0.05f, 2.0f, 2)
        REFLECT_FIELD_RANGE(crownLumps, 0.0f, 0.6f, 2)
        REFLECT_FIELD_RANGE(leader, 0.0f, 0.97f, 2)
        REFLECT_FIELD_RANGE(storey, 0.1f, 3.0f, 2)
        REFLECT_FIELD_RANGE(storeyLimbs, 2.0f, 10.0f, 1)
        REFLECT_FIELD_RANGE(limbAngle, -60.0f, 80.0f, 0)
        REFLECT_FIELD_RANGE(limbAngleTop, -60.0f, 85.0f, 0)
        REFLECT_FIELD_RANGE(limbCurl, -1.0f, 1.5f, 2)
        REFLECT_FIELD_RANGE(bare, 0.0f, 0.9f, 2)
        REFLECT_FIELD_RANGE(branching, 0.2f, 4.0f, 2)
        REFLECT_FIELD_RANGE(wander, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(rise, -1.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(lean, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(fineness, 0.4f, 2.5f, 2)
        REFLECT_FIELD_RANGE(thinning, 1.0f, 4.0f, 2)
        REFLECT_FIELD_RANGE(woodSides, 3.0f, 12.0f)
        REFLECT_FIELD_RANGE(woodCurves, 0.0f, 3.0f)
        REFLECT_FIELD_RANGE(woodBends, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(woodKinks, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(woodUneven, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(flare, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(flareHeight, 0.5f, 20.0f, 1)
        REFLECT_FIELD_RANGE(flareLobes, 1.0f, 8.0f)
        REFLECT_FIELD_RANGE(foliage, 0.0f, 4.0f, 2)
        REFLECT_FIELD_RANGE(sprigLength, 0.05f, 3.0f, 2)
        REFLECT_FIELD_RANGE(sprigWidth, 0.2f, 1.5f, 2)
        REFLECT_FIELD_RANGE(droop, -0.5f, 2.0f, 2)
        REFLECT_FIELD_RANGE(sprigVariety, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(lightSeeking, 0.0f, 1.0f, 2)
        REFLECT_FIELD(solid)
        REFLECT_FIELD_RANGE(solidLumps, 1.0f, 40.0f)
        REFLECT_FIELD_RANGE(solidSize, 0.3f, 2.5f, 2)
        REFLECT_FIELD_RANGE(solidFlatten, 0.3f, 1.5f, 2)
        REFLECT_FIELD_ENUM(leafShape, vocab::kLeafShapes)
        REFLECT_FIELD_RANGE(leafLength, 0.01f, 0.4f, 3)
        REFLECT_FIELD_RANGE(leafWidth, 0.05f, 1.2f, 2)
        REFLECT_FIELD_RANGE(leafDensity, 0.2f, 3.0f, 2)
        REFLECT_FIELD_RANGE(leafVariety, 0.0f, 0.8f, 2)
        REFLECT_FIELD(leafColour)
        REFLECT_FIELD(autumnColour)
        REFLECT_FIELD_RANGE(seasonality, 0.0f, 1.0f, 2)
        REFLECT_FIELD_ENUM(bark, vocab::kBarks)
        REFLECT_FIELD(barkTint)
        REFLECT_FIELD_RANGE(barkTileScale, 0.05f, 3.0f, 2)
        REFLECT_FIELD_RANGE(barkHexCell, 0.1f, 4.0f, 2)
        REFLECT_FIELD_RANGE(barkHexSharpness, 1.0f, 16.0f, 1)
        REFLECT_FIELD_RANGE(abundance, 0.0f, 4.0f, 2)
        REFLECT_FIELD(temperature)
        REFLECT_FIELD(wetness)
        REFLECT_FIELD(altitude)
    REFLECT_END()
};

void registerTreeFormTypes(FormTypeRegistry& registry);

} // namespace data
