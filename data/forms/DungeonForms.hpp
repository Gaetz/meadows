#pragma once

#include "data/forms/Form.hpp"

// Dungeon THEMES (docs/DUNGEON-GEN.md §8): one record per kind of dungeon
// the generator can make — a natural cave, an abandoned mine, an ice cave.
// A theme is the whole dial: the anatomy and patterns of the mission, how
// the place is laid out and dug, what lives in it and how it is dressed.
// It mirrors dungeon::DungeonParams (world::buildDungeonTheme maps it) and
// owns four families of child records (the fourth, DungeonKitForm, below):
//   - DungeonSpawnForm: what a role is instantiated from (a pool, weighted,
//     each entry at home in a range of intensity);
//   - DungeonSetpieceForm: a small scene a station can be dressed as;
//   - DungeonSetpieceFeatureForm: what a scene is made of, placed by
//     relation to the way in, never by coordinates.
// Mods add themes, or retune and extend these like any other record.

namespace data {

class FormTypeRegistry;

struct DungeonThemeForm : Form {
    str displayName;

    // Mission. archetype: 0 descent, 1 hub, 2 gauntlet. patternMask: one
    // bit per dungeon::CyclePattern, in enum order.
    i32 archetype { 0 };
    i32 patternMask { 0x3FF };
    i32 approachRooms { 1 };
    i32 arcRoomsMin { 1 };
    i32 arcRoomsMax { 2 };
    i32 nestedCycles { 1 };
    i32 maxDepth { 2 };
    i32 sideBranches { 2 };
    bool serviceExit { true };
    bool foreshadow { true };
    bool vaultLocked { true };

    // Layout.
    i32 floors { 3 };
    i32 grid { 10 };
    f32 cellSpacing { 14.0f };
    f32 floorSpacing { 11.0f };
    f32 roomRadiusMin { 6.0f };
    f32 roomRadiusMax { 8.0f };
    f32 slotHeightJitter { 1.5f };
    i32 spaces { 2 };
    i32 spaceStationsMin { 2 };
    i32 spaceStationsMax { 4 };
    f32 chamberShare { 0.35f };
    f32 spaceHeadroom { 9.0f };
    f32 waterShare { 0.0f };
    f32 waterDepth { 2.2f };
    bool ladders { false }; // two-way tunnels may climb a shaft by ladder

    // Carving.
    f32 tunnelRadius { 2.2f };
    f32 roomHeight { 7.5f };
    f32 noiseAmplitude { 0.9f };
    f32 noiseWavelength { 7.0f };
    f32 corridorWobble { 2.0f };
    f32 voidNoise { 2.2f };
    f32 bridgeRadius { 2.0f };
    i32 chamberPillars { 3 };
    // Built: square rooms and corridors, columns in ranks, masonry. Set
    // the noise amplitudes and corridorWobble to 0 with it.
    bool built { false };
    f32 corridorWidth { 2.6f };
    f32 corridorHeight { 3.0f };
    i32 footLayer { 18 };    // built: the lowest meter of a wall
    i32 ceilingLayer { 16 }; // built
    f32 wear { 0.05f };      // built: m a corner is off true
    f32 concretions { 0.0f };  // 0..1: stalagmites, stalactites
    i32 chamberBenches { 0 };  // benches of rock up a chamber wall

    // Population. torchSpacing <= 0: nobody lit the place.
    f32 torchSpacing { 13.0f };
    f32 timberSpacing { 0.0f }; // m between timber sets; <= 0: none
    f32 enemiesPerStation { 1.4f };
    f32 bonusResourceChance { 0.25f };
    f32 setpieceChance { 0.6f };

    // Look. The rock's material layers (dungeon::DungeonLayer, the order
    // of dungeons/materials.toml): walls and floors, each with the layer
    // it is patched with; how damp the place is; meters per texture tile.
    i32 wallLayer { 0 };
    i32 wallPatchLayer { 1 };
    i32 floorLayer { 4 };
    i32 floorPatchLayer { 5 };
    f32 damp { 0.5f };
    f32 rockTile { 3.5f };
    Vec3 waterTint { 0.06f, 0.20f, 0.22f };
    f32 waterChop { 0.15f };

    // On the map. mapSite: the kind of place a generated map puts this
    // theme at — "cave", "mine", "icecave", "crypt", "barrow"; empty: never
    // placed by a map. perMap: how many a map may hold (themes of one kind
    // add up, each site draws one of them). entrance: what stands on the
    // ground outside — "outcrop" (a doorway under a block of rock), "adit"
    // (under a heap of earth), "stair" (a doorway of masonry alone),
    // "mound" (under a great round barrow); and its material layers.
    // door: the leaf that closes it, made to its measure — "planks"
    // (boards strapped with iron), "grille" (iron bars), "slab" (a stone
    // stood across the way) — and the layers it wears.
    str mapSite;
    i32 perMap { 0 };
    str entrance { "outcrop" };
    i32 entranceFrameLayer { 18 };
    i32 entranceFramePatch { 15 };
    i32 entranceMoundLayer { 0 };
    i32 entranceMoundPatch { 15 };
    str door { "planks" };
    i32 doorLayer { 21 };
    i32 doorPatch { 22 };

    REFLECT_BEGIN(DungeonThemeForm, Form)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD(archetype)
        REFLECT_FIELD(patternMask)
        REFLECT_FIELD(approachRooms)
        REFLECT_FIELD(arcRoomsMin)
        REFLECT_FIELD(arcRoomsMax)
        REFLECT_FIELD(nestedCycles)
        REFLECT_FIELD(maxDepth)
        REFLECT_FIELD(sideBranches)
        REFLECT_FIELD(serviceExit)
        REFLECT_FIELD(foreshadow)
        REFLECT_FIELD(vaultLocked)
        REFLECT_FIELD(floors)
        REFLECT_FIELD(grid)
        REFLECT_FIELD(cellSpacing)
        REFLECT_FIELD(floorSpacing)
        REFLECT_FIELD(roomRadiusMin)
        REFLECT_FIELD(roomRadiusMax)
        REFLECT_FIELD(slotHeightJitter)
        REFLECT_FIELD(spaces)
        REFLECT_FIELD(spaceStationsMin)
        REFLECT_FIELD(spaceStationsMax)
        REFLECT_FIELD(chamberShare)
        REFLECT_FIELD(spaceHeadroom)
        REFLECT_FIELD(waterShare)
        REFLECT_FIELD(waterDepth)
        REFLECT_FIELD(ladders)
        REFLECT_FIELD(tunnelRadius)
        REFLECT_FIELD(roomHeight)
        REFLECT_FIELD(noiseAmplitude)
        REFLECT_FIELD(noiseWavelength)
        REFLECT_FIELD(corridorWobble)
        REFLECT_FIELD(voidNoise)
        REFLECT_FIELD(bridgeRadius)
        REFLECT_FIELD(chamberPillars)
        REFLECT_FIELD(built)
        REFLECT_FIELD(corridorWidth)
        REFLECT_FIELD(corridorHeight)
        REFLECT_FIELD(footLayer)
        REFLECT_FIELD(ceilingLayer)
        REFLECT_FIELD(wear)
        REFLECT_FIELD(concretions)
        REFLECT_FIELD(chamberBenches)
        REFLECT_FIELD(torchSpacing)
        REFLECT_FIELD(timberSpacing)
        REFLECT_FIELD(enemiesPerStation)
        REFLECT_FIELD(bonusResourceChance)
        REFLECT_FIELD(setpieceChance)
        REFLECT_FIELD(wallLayer)
        REFLECT_FIELD(wallPatchLayer)
        REFLECT_FIELD(floorLayer)
        REFLECT_FIELD(floorPatchLayer)
        REFLECT_FIELD(damp)
        REFLECT_FIELD(rockTile)
        REFLECT_FIELD(mapSite)
        REFLECT_FIELD(perMap)
        REFLECT_FIELD(entrance)
        REFLECT_FIELD(entranceFrameLayer)
        REFLECT_FIELD(entranceFramePatch)
        REFLECT_FIELD(entranceMoundLayer)
        REFLECT_FIELD(entranceMoundPatch)
        REFLECT_FIELD(door)
        REFLECT_FIELD(doorLayer)
        REFLECT_FIELD(doorPatch)
        REFLECT_FIELD(waterTint)
        REFLECT_FIELD(waterChop)
    REFLECT_END()
};

// One candidate of a role's pool. role: "barrier", "lever", "chest",
// "resource", "enemy", "guardian", "npc".
struct DungeonSpawnForm : Form {
    core::Guid parent; // DungeonThemeForm
    str role { "enemy" };
    core::Guid form;
    f32 weight { 1.0f };
    f32 minIntensity { 0.0f };
    f32 maxIntensity { 1.0f };

    REFLECT_BEGIN(DungeonSpawnForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(role)
        REFLECT_FIELD(form)
        REFLECT_FIELD(weight)
        REFLECT_FIELD(minIntensity)
        REFLECT_FIELD(maxIntensity)
    REFLECT_END()
};

// A scene. site: "any", "deadend", "reward", "obstacle", "heart",
// "antechamber", "vault", "rim".
struct DungeonSetpieceForm : Form {
    core::Guid parent; // DungeonThemeForm
    str site { "any" };
    f32 weight { 1.0f };
    i32 maxPerDungeon { 99 };
    f32 minIntensity { 0.0f };
    f32 maxIntensity { 1.0f };

    REFLECT_BEGIN(DungeonSetpieceForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(site)
        REFLECT_FIELD(weight)
        REFLECT_FIELD(maxPerDungeon)
        REFLECT_FIELD(minIntensity)
        REFLECT_FIELD(maxIntensity)
    REFLECT_END()
};

// One thing of a scene. place: "centre", "scatter", "wall", "wayin",
// "farend". actor: spawned as a hostile, on a wall-clear floor.
struct DungeonSetpieceFeatureForm : Form {
    core::Guid parent; // DungeonSetpieceForm
    core::Guid form;
    i32 countMin { 1 };
    i32 countMax { 1 };
    str place { "scatter" };
    bool actor { false };

    REFLECT_BEGIN(DungeonSetpieceFeatureForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(form)
        REFLECT_FIELD(countMin)
        REFLECT_FIELD(countMax)
        REFLECT_FIELD(place)
        REFLECT_FIELD(actor)
    REFLECT_END()
};

// One rule of a theme's KIT: a piece the bake makes to measure and where
// it stands. piece: "arch", "lintel", "column", "pier", "parapet",
// "sarcophagus", "altar", "rubble", "boulder", "vault", "rails", "cart",
// "urn", "bones", "mushrooms", "icicles", "drums". site: "mouth" (where a
// tunnel opens into a station), "rib" (across a level tunnel, every
// `spacing` meters; a vault or rails are `spacing` long and run end to
// end), "bridge" (along a level bridge's edges), "ring" (four round a
// station's middle, floor to roof), "centre", "wall" (icicles hang from
// the roof above it).
// station (ring, centre, wall): which stations, a set piece site name.
// layerA / layerB: the piece's material layers (dungeons/materials.toml):
// its own and what it is patched with.
struct DungeonKitForm : Form {
    core::Guid parent; // DungeonThemeForm
    str piece { "arch" };
    str site { "mouth" };
    str station { "any" };
    f32 chance { 1.0f };
    f32 spacing { 8.0f };
    i32 countMin { 1 };
    i32 countMax { 1 };
    i32 layerA { 19 };
    i32 layerB { 16 };

    REFLECT_BEGIN(DungeonKitForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(piece)
        REFLECT_FIELD(site)
        REFLECT_FIELD(station)
        REFLECT_FIELD(chance)
        REFLECT_FIELD(spacing)
        REFLECT_FIELD(countMin)
        REFLECT_FIELD(countMax)
        REFLECT_FIELD(layerA)
        REFLECT_FIELD(layerB)
    REFLECT_END()
};

void registerDungeonFormTypes(FormTypeRegistry& registry);

} // namespace data
