#pragma once

#include <glm/glm.hpp>

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"
#include "engine/dungeon/BlockMesh.hpp"
#include "engine/dungeon/DensityField.hpp"
#include "engine/dungeon/DungeonLayers.hpp"
#include "engine/dungeon/DungeonMetrics.hpp"
#include "engine/dungeon/MissionGraph.hpp"
#include "engine/dungeon/NavGrid.hpp"
#include "engine/dungeon/SpaceCarve.hpp"
#include "engine/dungeon/SpaceGraph.hpp"

// The orchestration of the dungeon pipeline (docs/DUNGEON-GEN.md): one
// pure, deterministic call from a seed to CPU data ready for records —
// rock meshes chunked per 64 m cell (vertices LOCAL to the cell corner, the
// reference transform re-bases them), the nav grid, light and gameplay
// anchors, the entrance frame. Runs headless: JobSystem workers or
// doctests, never the render thread.

namespace dungeon {

constexpr u32 kDungeonBakeVersion = 2;

// The gameplay anchor families populateAnchors derives from the mission
// semantics. Enum order is the records emitter's staging order
// (world/dungeon/DungeonRecords.cpp, kAnchorEmits — pinned by static_assert).
enum class AnchorKind : u8 {
    Barrier,     // across each Locked tunnel (lockId set)
    Lever,       // in the matching Key station (lockId set)
    Chest,       // the Goal prize
    Resource,    // what a dead end or a Reward station keeps
    EnemySpawn,  // hostiles: by intensity, on Dangerous links, as guardians
    NpcSpawn,    // one flavor character
    PatrolPoint, // plain stations: NPC wander anchors
    Prop,        // set dressing placed by a set piece
    Water,       // a body of still water (halfExtents set)
    Ladder,      // up a shaft (piece set; halfExtents.y = its height)
    Piece,       // a mesh the bake made, standing where it is put
    Count,
};

// What a theme hands the populate stage, as opaque SLOTS: the dungeon
// library never sees a form. A slot is an index into the palette the
// records stage resolves (world::DungeonPalette); slot 0 is "nothing".
enum class SpawnRole : u8 {
    Barrier,
    Lever,
    Chest,
    Resource,
    Enemy,
    Guardian, // the one in front of a prize or holding an obstacle
    Npc,
    Count,
};

// One candidate of a role's pool. The intensity range is where in the
// dungeon it belongs: weak things near the door, the worst near the goal.
struct SpawnEntry {
    u32 slot { 0 };
    f32 weight { 1.0f };
    f32 minIntensity { 0.0f };
    f32 maxIntensity { 1.0f };
};

// Where a set piece may stand.
enum class SetpieceSite : u8 {
    Any,
    DeadEnd,     // a plain station with a single way in
    Reward,
    Obstacle,
    Heart,
    Antechamber,
    Vault,
    Rim,         // a station that opens on a void
};

// Where in its station a feature goes, relative to the way the player
// comes in — never as coordinates.
enum class FeaturePlace : u8 {
    Centre,
    Scatter, // anywhere on the floor
    Wall,    // against the rock
    WayIn,   // on the side the station is entered from
    FarEnd,  // across the station from the way in
};

struct SetpieceFeature {
    u32 slot { 0 };
    i32 countMin { 1 };
    i32 countMax { 1 };
    FeaturePlace place { FeaturePlace::Scatter };
    bool actor { false }; // spawned as a hostile, on a wall-clear floor
};

// A small scene a station is dressed as: a camp, a shrine, a collapsed
// store. Chosen per station among those whose site and intensity fit.
struct Setpiece {
    SetpieceSite site { SetpieceSite::Any };
    f32 weight { 1.0f };
    i32 maxPerDungeon { 99 };
    f32 minIntensity { 0.0f };
    f32 maxIntensity { 1.0f };
    vector<SetpieceFeature> features;
};

struct PopulateParams {
    // The default pools give each role its own slot, 1 + the role's index
    // (the legacy kit order of world::DungeonKit).
    vector<SpawnEntry> pools[static_cast<size_t>(SpawnRole::Count)] {
        { { 1 } }, { { 2 } }, { { 3 } }, { { 4 } },
        { { 5 } }, { { 6 } }, { { 7 } },
    };
    vector<Setpiece> setpieces;
    // Hostiles in a plain station: its intensity times this, rounded by
    // the seed.
    f32 enemiesPerStation { 1.4f };
    f64 bonusResourceChance { 0.25 };
    // The chance a plain station is dressed as a set piece when one fits;
    // the named places (heart, vault, obstacle, reward) always are.
    f64 setpieceChance { 0.6 };
};

// What a kit piece is.
enum class KitPiece : u8 {
    Arch,
    Lintel,
    Column,
    Pier,
    Parapet,
    Sarcophagus,
    Altar,
    Rubble,
    Boulder,
    Vault,     // Rib: a barrel vault, `spacing` long, end to end
    Rails,     // Rib: a length of track, `spacing` long, end to end
    Cart,
    Urn,
    Bones,
    Mushrooms,
    Icicles,   // Wall: hung from the roof above the spot
    Drums,     // a column that fell
    Count,
};

// Where a kit piece stands.
enum class KitSite : u8 {
    Mouth,   // where a tunnel opens into a station: a doorway
    Rib,     // across a level tunnel, every `spacing` meters
    Bridge,  // along both edges of a level bridge
    Ring,    // four round a station's middle, floor to roof
    Centre,  // the middle of a station
    Wall,    // against a station's wall
    Count,
};

// One rule of a theme's kit: this piece, there, that often.
struct KitRule {
    KitPiece piece { KitPiece::Arch };
    KitSite site { KitSite::Mouth };
    // Ring, Centre, Wall: which stations (Any = all of them).
    SetpieceSite station { SetpieceSite::Any };
    f32 chance { 1.0f };  // per place the rule applies to
    f32 spacing { 8.0f }; // Rib: meters between two
    i32 countMin { 1 };   // Wall: how many per station
    i32 countMax { 1 };
    // The piece's material layers (DungeonLayer): its own and its patch.
    Vec2 layers { 19.0f, 16.0f };
};

struct DungeonParams {
    u32 seed { 1337 };
    MissionParams mission; // seeds inside are overridden from `seed`
    SpaceParams space;
    CarveParams carve;
    PopulateParams populate;
    ShadeParams shade;
    vector<KitRule> kit;
    // The built backend (carve.built): the lattice and the masonry layers
    // of its faces. Unused for rock.
    BlockParams block;
    f32 cellSize { 64.0f }; // must match the interior WorldspaceForm
    f32 voxelSize { 0.8f };
    f32 torchSpacing { 13.0f }; // meters along a lit tunnel; <= 0: no torch
    // Timber sets — two posts and a cap — every so many meters of level
    // tunnel: a gallery that was shored. <= 0: bare rock.
    f32 timberSpacing { 0.0f };
    f32 navCellSize { 0.5f };
    f32 navMinClearance { 1.8f };
    // No per-chunk decimation: assets::simplifyMesh does not lock borders,
    // so it would crack the chunk seams. If profiling demands it, the named
    // extension is border-locked simplification (meshopt_SimplifyLockBorder).
};

struct DungeonBakeResult {
    MissionGraph mission;
    SpaceGraph space;

    struct CellMesh {
        i32 cx { 0 };
        i32 cz { 0 };
        render::MeshData mesh; // vertices local to the cell corner
    };
    vector<CellMesh> cellMeshes;

    NavGrid navGrid; // stage D5, baked from the same field as the meshes

    // Meshes the bake itself made, placed by anchors (Anchor::piece): a
    // ladder of the height its shaft asked for, the pieces of the kit.
    // Local frame: origin on the floor, +Z forward. Their vertices follow
    // the rock's own contract (two DungeonLayers in the uv, baked channels
    // in the colour).
    struct Piece {
        str name;
        render::MeshData mesh;
        bool collides { false };
    };
    vector<Piece> pieces;

    DungeonMetrics metrics; // structure and openness readings of this bake

    struct Torch {
        Vec3 position;   // on a rock wall, world (interior) coordinates
        Vec3 wallNormal; // out of the wall, toward the air
    };
    vector<Torch> torches;

    // Gameplay anchors, derived from the mission semantics (floors are flat
    // planes, so y is exact). lockId pairs a barrier with its lever.
    // width widens the prop across the tunnel: a barrier on a corridor
    // TURN spans the junction's diagonal, wider than a straight tube.
    struct Anchor {
        AnchorKind kind { AnchorKind::Barrier };
        Vec3 position;
        f32 yawDeg { 0.0f };
        u32 lockId { 0 };
        f32 width { 1.0f };
        u32 slot { 0 };              // palette slot, 0 = none
        Vec3 halfExtents { 0.0f };   // Water: the box, centred on position
        i32 piece { -1 };            // index into pieces, -1 = none
    };
    // All kinds interleaved in populate order. Within one kind the order
    // is the family's index order: the records emitter keys reference ids
    // on the index within the kind, so anchorsOf(kind) IS the identity.
    vector<Anchor> anchors;

    vector<Anchor> anchorsOf(AnchorKind kind) const {
        vector<Anchor> family;
        for (const Anchor& anchor : anchors) {
            if (anchor.kind == kind) {
                family.push_back(anchor);
            }
        }
        return family;
    }
    size_t countOf(AnchorKind kind) const {
        size_t count = 0;
        for (const Anchor& anchor : anchors) {
            count += anchor.kind == kind ? 1 : 0;
        }
        return count;
    }
    const Anchor* firstOf(AnchorKind kind) const {
        for (const Anchor& anchor : anchors) {
            if (anchor.kind == kind) {
                return &anchor;
            }
        }
        return nullptr;
    }

    // The cell meshes are masonry (the block mesher), not rock.
    bool built { false };

    Vec3 entrancePos { 0.0f }; // floor point of the entrance station
    Vec3 entranceDir { -1.0f, 0.0f, 0.0f }; // toward the outside door
    Vec3 boundsMin { 0.0f }; // carved volume bounds (killZ / buriedBelowY)
    Vec3 boundsMax { 0.0f };
    f32 cellSize { 64.0f }; // the chunking the cell meshes were cut on

    bool empty() const { return cellMeshes.empty(); }
};

// The tunnel cell a Locked tunnel's barrier stands on, as an index into
// Link::cells (never an endpoint). `straight` is false on a turn, where
// the gate must span the junction's diagonal (Anchor::width).
struct BarrierCell {
    size_t index { 0 };
    bool straight { false };
};

// Pure decision on the tunnel's cells: the flat cell nearest the target
// (the entrance mouth when the lock touches the entrance station, the
// middle otherwise), straight cells preferred over turns. Requires
// link.cells.size() >= 3.
BarrierCell pickBarrierCell(const Link& link, u32 entrance);

// Deterministic for (params): same seed -> same result, bit for bit.
DungeonBakeResult bakeDungeon(const DungeonParams& params);

} // namespace dungeon
