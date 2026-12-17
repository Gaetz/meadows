#pragma once

#include "data/forms/Form.hpp"
#include "engine/core/Guid.hpp"

// Rock TYPES (docs/PAYSAGE.md): one record per kind of rock the generator
// can draw — a boulder, a pebble, an outcrop, a slab. A type holds the
// RANGES one rock's parameters are drawn from by its seed; it mirrors
// rock::RockType (world::toRockType maps it; the field meanings are
// documented there). Mods add types or retune these like any other record.

namespace data {

class FormDatabase;
class FormTypeRegistry;

struct RockTypeForm : Form {
    // Where the type is used: 0 boulder (the scattered blocks), 1 pebble
    // (ground clutter), 2 outcrop and 3 slab (the masses of a cliff). The
    // scatter slots of a family are shared out among its types, in the
    // order of their editor ids.
    i32 family { 0 };
    // Its stone: the set (0 grey and 1 brown, the cliff's; 2 slate, the
    // ground's rock) and how many times finer the
    // photo is laid than on a rock of metre size (small stones need it).
    i32 stoneSet { 0 };
    f32 textureScale { 1.0f };
    f32 radiusMin { 0.6f };
    f32 radiusMax { 0.8f };
    f32 elongationMin { 1.0f };
    f32 elongationMax { 1.4f };
    f32 heightMin { 0.65f };
    f32 heightMax { 1.0f };
    f32 rootDepth { 0.3f };
    f32 dipMin { 0.0f };
    f32 dipMax { 25.0f };
    i32 bedsMin { 1 };
    i32 bedsMax { 2 };
    f32 bedVariation { 0.5f };
    f32 setbackMin { 0.10f };
    f32 setbackMax { 0.25f };
    f32 scarpBias { 0.3f };
    f32 overhang { 0.0f };
    f32 splitChance { 0.0f };
    f32 jointJitterDeg { 16.0f };
    f32 jointLeanDeg { 12.0f };
    i32 corners { 2 };
    i32 wearCutsMin { 4 };
    i32 wearCutsMax { 7 };
    f32 wearMin { 0.25f };
    f32 wearMax { 0.38f };
    i32 hullFacetsMin { 7 };
    i32 hullFacetsMax { 10 };
    f32 hullTightnessMin { 0.85f };
    f32 hullTightnessMax { 1.0f };

    REFLECT_BEGIN(RockTypeForm, Form)
        REFLECT_FIELD_RANGE(family, 0.0f, 3.0f)
        REFLECT_FIELD_RANGE(stoneSet, 0.0f, 2.0f)
        REFLECT_FIELD_RANGE(textureScale, 0.25f, 12.0f, 2)
        REFLECT_FIELD_RANGE(radiusMin, 0.20f, 30.00f, 2)
        REFLECT_FIELD_RANGE(radiusMax, 0.20f, 30.00f, 2)
        REFLECT_FIELD_RANGE(elongationMin, 1.00f, 3.00f, 2)
        REFLECT_FIELD_RANGE(elongationMax, 1.00f, 3.00f, 2)
        REFLECT_FIELD_RANGE(heightMin, 0.10f, 30.00f, 2)
        REFLECT_FIELD_RANGE(heightMax, 0.10f, 30.00f, 2)
        REFLECT_FIELD_RANGE(rootDepth, 0.00f, 30.00f, 2)
        REFLECT_FIELD_RANGE(dipMin, 0.00f, 45.00f, 0)
        REFLECT_FIELD_RANGE(dipMax, 0.00f, 45.00f, 0)
        REFLECT_FIELD_RANGE(bedsMin, 1.00f, 8.00f)
        REFLECT_FIELD_RANGE(bedsMax, 1.00f, 8.00f)
        REFLECT_FIELD_RANGE(bedVariation, 0.00f, 1.00f, 2)
        REFLECT_FIELD_RANGE(setbackMin, 0.00f, 0.50f, 2)
        REFLECT_FIELD_RANGE(setbackMax, 0.00f, 0.50f, 2)
        REFLECT_FIELD_RANGE(scarpBias, 0.00f, 1.00f, 2)
        REFLECT_FIELD_RANGE(overhang, 0.00f, 1.00f, 2)
        REFLECT_FIELD_RANGE(splitChance, 0.00f, 1.00f, 2)
        REFLECT_FIELD_RANGE(jointJitterDeg, 0.00f, 40.00f, 0)
        REFLECT_FIELD_RANGE(jointLeanDeg, 0.00f, 30.00f, 0)
        REFLECT_FIELD_RANGE(corners, 0.00f, 4.00f)
        REFLECT_FIELD_RANGE(wearCutsMin, 0.00f, 12.00f)
        REFLECT_FIELD_RANGE(wearCutsMax, 0.00f, 12.00f)
        REFLECT_FIELD_RANGE(wearMin, 0.00f, 0.60f, 2)
        REFLECT_FIELD_RANGE(wearMax, 0.00f, 0.60f, 2)
        REFLECT_FIELD_RANGE(hullFacetsMin, 0.00f, 14.00f)
        REFLECT_FIELD_RANGE(hullFacetsMax, 0.00f, 14.00f)
        REFLECT_FIELD_RANGE(hullTightnessMin, 0.50f, 1.50f, 2)
        REFLECT_FIELD_RANGE(hullTightnessMax, 0.50f, 1.50f, 2)
    REFLECT_END()
};

// The LOOK shared by every generated rock (one record): how the stone
// photos are laid and what settles on the ledges. Mirrors
// render::VegetationSystem::RockLook; the "Rock creation" panel edits it
// live and saves it as the mods/rock-look.toml overlay.
struct RockLookForm : Form {
    // Per stone set: tint, tiles per metre, and the turn (degrees) that
    // lays the photo's strata along the beds.
    Vec3 greyTint { 1.0f, 1.0f, 1.0f };
    f32 greyTilesPerMeter { 0.20f };
    f32 greyBandTurnDeg { -30.0f };
    Vec3 brownTint { 1.0f, 1.0f, 1.0f };
    f32 brownTilesPerMeter { 0.16f };
    f32 brownBandTurnDeg { 0.0f };
    Vec3 slateTint { 1.0f, 1.0f, 1.0f };
    f32 slateTilesPerMeter { 0.25f };
    f32 slateBandTurnDeg { 0.0f };
    // Set 3: the ground's cliff layer, the stone of the masoned cliffs.
    Vec3 cliffTint { 1.0f, 1.0f, 1.0f };
    f32 cliffTilesPerMeter { 0.12f };
    f32 cliffBandTurnDeg { 0.0f };
    f32 hexCell { 0.85f };      // anti-repetition lattice (uv units)
    f32 hexSharpness { 6.0f };
    f32 parallax { 0.05f };     // relief depth (uv units)
    // Deposits on what faces up: strength, the upward slope (the
    // normal's y) they start at, snow above the snow line, the moss
    // share of the soil, how far a deposit smooths the stone.
    f32 depositStrength { 0.85f };
    f32 depositSlope { 0.72f };
    f32 snowStrength { 1.0f };
    f32 mossShare { 0.35f };
    f32 depositSoften { 0.7f };
    // The form of a large face and the turf of the cliffs' tops
    // (VegetationSystem::RockLook).
    f32 formScale { 0.22f };
    f32 formNormal { 4.0f };
    f32 formShade { 0.6f };
    f32 cliffTurf { 1.0f };
    // What a cliff's faces carry beyond their photo, 0 = none.
    f32 cliffStreaks { 0.6f };
    f32 cliffPatches { 0.6f };
    f32 cliffStrata { 0.5f };
    // The band (m) where a cliff's stone gives way to the ground.
    f32 cliffContact { 0.6f };
    // A/B: the turf of a cliff is the ground's own grass.
    bool cliffGroundGrass { true };
    // A/B: draw the scanned rocks instead of the generated ones.
    bool scannedRocks { false };

    REFLECT_BEGIN(RockLookForm, Form)
        REFLECT_FIELD(greyTint)
        REFLECT_FIELD_RANGE(greyTilesPerMeter, 0.03f, 1.0f, 2)
        REFLECT_FIELD_RANGE(greyBandTurnDeg, -90.0f, 90.0f, 0)
        REFLECT_FIELD(brownTint)
        REFLECT_FIELD_RANGE(brownTilesPerMeter, 0.03f, 1.0f, 2)
        REFLECT_FIELD_RANGE(brownBandTurnDeg, -90.0f, 90.0f, 0)
        REFLECT_FIELD(slateTint)
        REFLECT_FIELD_RANGE(slateTilesPerMeter, 0.03f, 1.0f, 2)
        REFLECT_FIELD_RANGE(slateBandTurnDeg, -90.0f, 90.0f, 0)
        REFLECT_FIELD(cliffTint)
        REFLECT_FIELD_RANGE(cliffTilesPerMeter, 0.03f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffBandTurnDeg, -90.0f, 90.0f, 0)
        REFLECT_FIELD_RANGE(hexCell, 0.2f, 3.0f, 2)
        REFLECT_FIELD_RANGE(hexSharpness, 1.0f, 16.0f, 1)
        REFLECT_FIELD_RANGE(parallax, 0.0f, 0.15f, 3)
        REFLECT_FIELD_RANGE(depositStrength, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(depositSlope, 0.3f, 1.0f, 2)
        REFLECT_FIELD_RANGE(snowStrength, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(mossShare, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(depositSoften, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(formScale, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(formNormal, 0.0f, 10.0f, 1)
        REFLECT_FIELD_RANGE(formShade, 0.0f, 1.5f, 2)
        REFLECT_FIELD_RANGE(cliffTurf, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffStreaks, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffPatches, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffStrata, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(cliffContact, 0.0f, 4.0f, 2)
        REFLECT_FIELD(cliffGroundGrass)
        REFLECT_FIELD(scannedRocks)
    REFLECT_END()
};

// Registers the rock Form types. Call before loading rocks.toml.
void registerRockFormTypes(FormTypeRegistry& registry);

// The one RockLookForm record, resolved (defaults when the stack holds
// none), and its stable guid.
const core::Guid& rockLookGuid();
RockLookForm resolveRockLook(const FormDatabase& forms);

} // namespace data
