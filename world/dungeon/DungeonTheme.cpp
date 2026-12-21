#include "world/dungeon/DungeonTheme.hpp"

#include <algorithm>

#include "data/forms/FormQuery.hpp"
#include "engine/core/Log.hpp"

namespace world {

namespace {

// The vocabularies of the theme's string fields, each in the order of the
// enum it names.
constexpr const char* kRoles[] = { "barrier", "lever",    "chest", "resource",
                                   "enemy",   "guardian", "npc" };
constexpr const char* kSites[] = { "any",   "deadend",     "reward", "obstacle",
                                   "heart", "antechamber", "vault",  "rim" };
constexpr const char* kKitPieces[] = { "arch",    "lintel",      "column",
                                       "pier",    "parapet",     "sarcophagus",
                                       "altar",   "rubble",      "boulder",
                                       "vault",   "rails",       "cart",
                                       "urn",     "bones",       "mushrooms",
                                       "icicles", "drums" };
constexpr const char* kKitSites[] = { "mouth", "rib",    "bridge",
                                      "ring",  "centre", "wall" };
static_assert(sizeof(kKitPieces) / sizeof(kKitPieces[0]) ==
              static_cast<size_t>(dungeon::KitPiece::Count));
static_assert(sizeof(kKitSites) / sizeof(kKitSites[0]) ==
              static_cast<size_t>(dungeon::KitSite::Count));
constexpr const char* kPlaces[] = { "centre", "scatter", "wall", "wayin",
                                    "farend" };
static_assert(sizeof(kRoles) / sizeof(kRoles[0]) ==
              static_cast<size_t>(dungeon::SpawnRole::Count));

template <size_t N>
i32 indexOf(const char* const (&names)[N], const str& name) {
    for (size_t i = 0; i < N; ++i) {
        if (name == names[i]) {
            return static_cast<i32>(i);
        }
    }
    return -1;
}

// The slot of a form in the palette, added on first use.
u32 slotOf(DungeonPalette& palette, const core::Guid& form) {
    const auto at = std::find(palette.forms.begin(), palette.forms.end(), form);
    if (at != palette.forms.end()) {
        return static_cast<u32>(at - palette.forms.begin());
    }
    palette.forms.push_back(form);
    return static_cast<u32>(palette.forms.size() - 1);
}

} // namespace

DungeonThemeBuild buildDungeonTheme(const data::FormDatabase& database,
                                    const data::DungeonThemeForm& theme,
                                    u32 seed) {
    DungeonThemeBuild out;
    dungeon::DungeonParams& p = out.params;
    p.seed = seed;

    p.mission.archetype = static_cast<dungeon::Archetype>(
        std::clamp(theme.archetype, 0, 2));
    p.mission.patterns.clear();
    for (i32 bit = 0; bit < 10; ++bit) {
        if ((theme.patternMask >> bit) & 1) {
            p.mission.patterns.push_back(
                static_cast<dungeon::CyclePattern>(bit));
        }
    }
    p.mission.approachRooms = theme.approachRooms;
    p.mission.arcRoomsMin = theme.arcRoomsMin;
    p.mission.arcRoomsMax = std::max(theme.arcRoomsMin, theme.arcRoomsMax);
    p.mission.nestedCycles = theme.nestedCycles;
    p.mission.maxDepth = theme.maxDepth;
    p.mission.sideBranches = theme.sideBranches;
    p.mission.serviceExit = theme.serviceExit;
    p.mission.foreshadow = theme.foreshadow;
    p.mission.vaultLocked = theme.vaultLocked;

    p.space.floors = std::max(1, theme.floors);
    p.space.gridX = p.space.gridZ = std::max(6, theme.grid);
    p.space.cellSpacing = theme.cellSpacing;
    p.space.floorSpacing = theme.floorSpacing;
    p.space.roomRadiusMin = theme.roomRadiusMin;
    p.space.roomRadiusMax = std::max(theme.roomRadiusMin, theme.roomRadiusMax);
    p.space.slotHeightJitter = theme.slotHeightJitter;
    p.space.spaces = theme.spaces;
    p.space.spaceStationsMin = theme.spaceStationsMin;
    p.space.spaceStationsMax =
        std::max(theme.spaceStationsMin, theme.spaceStationsMax);
    p.space.chamberShare = theme.chamberShare;
    p.space.spaceHeadroom = theme.spaceHeadroom;
    p.space.waterShare = theme.waterShare;
    p.space.waterDepth = theme.waterDepth;
    p.space.ladders = theme.ladders;

    p.carve.tunnelRadius = theme.tunnelRadius;
    p.carve.roomHeight = theme.roomHeight;
    p.carve.noiseAmplitude = theme.noiseAmplitude;
    p.carve.noiseWavelength = theme.noiseWavelength;
    p.carve.corridorWobble = theme.corridorWobble;
    p.carve.voidNoise = theme.voidNoise;
    p.carve.bridgeRadius = theme.bridgeRadius;
    p.carve.chamberPillars = theme.chamberPillars;
    p.carve.concretions = theme.concretions;
    p.carve.chamberBenches = theme.chamberBenches;

    p.torchSpacing = theme.torchSpacing;
    p.timberSpacing = theme.timberSpacing;
    p.populate.enemiesPerStation = theme.enemiesPerStation;
    p.populate.bonusResourceChance = theme.bonusResourceChance;
    p.populate.setpieceChance = theme.setpieceChance;

    const auto layer = [](i32 index) {
        return static_cast<u32>(
            std::clamp(index, 0, static_cast<i32>(dungeon::Layer_Count) - 1));
    };
    p.shade.wall = layer(theme.wallLayer);
    p.shade.wallPatch = layer(theme.wallPatchLayer);
    p.shade.floor = layer(theme.floorLayer);
    p.shade.floorPatch = layer(theme.floorPatchLayer);
    p.shade.damp = theme.damp;
    p.carve.built = theme.built;
    p.carve.corridorWidth = theme.corridorWidth;
    p.carve.corridorHeight = theme.corridorHeight;
    if (theme.built) {
        const auto pair = [](i32 base, i32 patch) {
            return Vec2 { static_cast<f32>(base), static_cast<f32>(patch) };
        };
        p.block.wallLayers = pair(theme.wallLayer, theme.wallPatchLayer);
        p.block.footLayers = pair(theme.footLayer, theme.wallLayer);
        p.block.floorLayers = pair(theme.floorLayer, theme.floorPatchLayer);
        p.block.ceilingLayers = pair(theme.ceilingLayer, theme.wallLayer);
        p.block.wear = theme.wear;
    }
    out.palette.rockTile = theme.rockTile;
    out.palette.waterTint = theme.waterTint;
    out.palette.waterChop = theme.waterChop;
    out.palette.forms = { core::Guid {} }; // slot 0: nothing

    for (auto& pool : p.populate.pools) {
        pool.clear();
    }
    data::childrenOf<data::DungeonSpawnForm>(
        database, theme.id, [&](const data::DungeonSpawnForm& spawn) {
            const i32 role = indexOf(kRoles, spawn.role);
            if (role < 0 || !database.handleOf(spawn.form).isValid()) {
                LOG_WARN("Dungeon theme '{}': spawn '{}' dropped (role '{}', "
                         "form {})",
                         theme.editorId, spawn.editorId, spawn.role,
                         role < 0 ? "unknown role" : "unresolved");
                return;
            }
            p.populate.pools[static_cast<size_t>(role)].push_back(
                { slotOf(out.palette, spawn.form), spawn.weight,
                  spawn.minIntensity, spawn.maxIntensity });
        });

    data::childrenOf<data::DungeonSetpieceForm>(
        database, theme.id, [&](const data::DungeonSetpieceForm& record) {
            const i32 site = indexOf(kSites, record.site);
            if (site < 0) {
                LOG_WARN("Dungeon theme '{}': set piece '{}' dropped "
                         "(unknown site '{}')",
                         theme.editorId, record.editorId, record.site);
                return;
            }
            dungeon::Setpiece piece;
            piece.site = static_cast<dungeon::SetpieceSite>(site);
            piece.weight = record.weight;
            piece.maxPerDungeon = record.maxPerDungeon;
            piece.minIntensity = record.minIntensity;
            piece.maxIntensity = record.maxIntensity;
            data::childrenOf<data::DungeonSetpieceFeatureForm>(
                database, record.id,
                [&](const data::DungeonSetpieceFeatureForm& feature) {
                    const i32 place = indexOf(kPlaces, feature.place);
                    if (place < 0 ||
                        !database.handleOf(feature.form).isValid()) {
                        LOG_WARN("Dungeon theme '{}': feature '{}' dropped",
                                 theme.editorId, feature.editorId);
                        return;
                    }
                    piece.features.push_back(
                        { slotOf(out.palette, feature.form), feature.countMin,
                          std::max(feature.countMin, feature.countMax),
                          static_cast<dungeon::FeaturePlace>(place),
                          feature.actor });
                });
            if (!piece.features.empty()) {
                p.populate.setpieces.push_back(std::move(piece));
            }
        });
    data::childrenOf<data::DungeonKitForm>(
        database, theme.id, [&](const data::DungeonKitForm& record) {
            const i32 piece = indexOf(kKitPieces, record.piece);
            const i32 site = indexOf(kKitSites, record.site);
            const i32 station = indexOf(kSites, record.station);
            if (piece < 0 || site < 0 || station < 0) {
                LOG_WARN("Dungeon theme '{}': kit rule '{}' dropped (piece "
                         "'{}', site '{}', station '{}')",
                         theme.editorId, record.editorId, record.piece,
                         record.site, record.station);
                return;
            }
            dungeon::KitRule rule;
            rule.piece = static_cast<dungeon::KitPiece>(piece);
            rule.site = static_cast<dungeon::KitSite>(site);
            rule.station = static_cast<dungeon::SetpieceSite>(station);
            rule.chance = record.chance;
            rule.spacing = std::max(1.0f, record.spacing);
            rule.countMin = record.countMin;
            rule.countMax = std::max(record.countMin, record.countMax);
            rule.layers = { static_cast<f32>(record.layerA),
                            static_cast<f32>(record.layerB) };
            p.kit.push_back(rule);
        });
    // The doorway outside, at the measure of the theme's own passages.
    dungeon::EntranceParams& e = out.entrance;
    e.frameLayers = { static_cast<f32>(theme.entranceFrameLayer),
                      static_cast<f32>(theme.entranceFramePatch) };
    e.moundLayers = { static_cast<f32>(theme.entranceMoundLayer),
                      static_cast<f32>(theme.entranceMoundPatch) };
    e.doorLayers = { static_cast<f32>(theme.doorLayer),
                     static_cast<f32>(theme.doorPatch) };
    if (theme.door == "grille") {
        e.door = dungeon::DoorStyle::Grille;
    } else if (theme.door == "slab") {
        e.door = dungeon::DoorStyle::Slab;
    } else if (theme.door != "planks") {
        LOG_WARN("Dungeon theme '{}': unknown door '{}', planks stand in",
                 theme.editorId, theme.door);
    }
    if (theme.entrance == "adit") {
        e.rock = false;
        e.mound = 4.0f;
    } else if (theme.entrance == "stair") {
        e.arch = true;
        e.rock = false;
        e.mound = 0.0f;
    } else if (theme.entrance == "mound") {
        e.rock = false;
        e.mound = 7.5f;
        e.width = 1.4f;
        e.height = 2.1f;
    } else {
        if (theme.entrance != "outcrop") {
            LOG_WARN("Dungeon theme '{}': unknown entrance '{}', an outcrop "
                     "stands in",
                     theme.editorId, theme.entrance);
        }
        e.rock = true;
        e.mound = 3.6f;
    }
    return out;
}

} // namespace world
