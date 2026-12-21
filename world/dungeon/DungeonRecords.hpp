#pragma once

#include <functional>

#include "data/plugins/EditSession.hpp"
#include "engine/dungeon/DungeonBake.hpp"
#include "world/worldspace/WorldModel.hpp"

// Stage D7 of the dungeon pipeline (docs/DUNGEON-GEN.md) — the bake mapped
// onto ORDINARY records: an interior WorldspaceForm, materialized CellForms,
// a StaticForm + ReferenceForm per cavern chunk, torch lights, entry/exit
// doors and their arrival markers, and the NavGridForm. Everything derives
// its guid from `dungeonId` (Guid::combine), so a re-Accept PATCHES the same
// records instead of duplicating them, and hand retouches layer on top (§5).
// Records go through the EditSession (export = an ordinary mod) AND live
// cells through WorldModel::materializeCell so the current session can
// travel there before the next resolve.

namespace world {

// Where a door into the dungeon stands, in an EXISTING worldspace — the
// overworld or another interior. Several anchors = several entrances.
struct DungeonAnchor {
    core::Guid cell;   // the cell record holding the outside door
    Vec3 doorPos {};   // outside door position (that worldspace's frame)
    f32 yawDeg { 0.0f };
    // The door stands on open terrain: it and its dressing are seated on
    // the ground where they spawn (doorPos.y is where one arrives).
    bool onGround { false };
    // A mesh asset standing with the door, in its frame (the doorway and
    // what it leads under — dungeon::entranceMesh). Null = the door alone.
    core::Guid dressing;
};

// What the bake's opaque slots stand for: the form each one is instantiated
// from, and the look of the place. Built from a DungeonThemeForm
// (world/dungeon/DungeonTheme) or, for a bare kit, by paletteOf. A slot
// without a valid form skips its anchor — the dungeon stays walkable, just
// barer.
struct DungeonPalette {
    vector<core::Guid> forms; // index = slot; slot 0 is "nothing"
    f32 rockTile { 3.5f }; // meters of rock one texture tile covers
    Vec3 waterTint { 0.06f, 0.20f, 0.22f };
    f32 waterChop { 0.15f };

    core::Guid at(u32 slot) const {
        return slot < forms.size() ? forms[slot] : core::Guid {};
    }
};

// A fixed kit, one form per role, on the slots of the bake's default pools.
struct DungeonKit {
    core::Guid barrier; // StaticForm, across Locked tunnels
    core::Guid lever;   // FurnitureForm category "lever"
    core::Guid chest;   // FurnitureForm category "container" (+ loadout)
    core::Guid oreItem; // what a dead end keeps: spawns as a pickable item
    core::Guid enemy;   // ActorForm (hostile through its faction tag)
    core::Guid npc;     // ActorForm flavor character
};
DungeonPalette paletteOf(const DungeonKit& kit);

// The asset identities of a dungeon's baked files, derived from its own:
// a cell's mesh, a made piece's mesh, the nav grid, what stands outside
// over its way in.
core::Guid dungeonCellMeshGuid(const core::Guid& dungeonId, i32 cx, i32 cz);
core::Guid dungeonPieceMeshGuid(const core::Guid& dungeonId, i32 piece);
core::Guid dungeonNavGuid(const core::Guid& dungeonId);
core::Guid dungeonEntranceMeshGuid(const core::Guid& dungeonId);
core::Guid dungeonDoorMeshGuid(const core::Guid& dungeonId);

// The barrier a lever opens, derived from the lever's REFERENCE guid — the
// scene inverts the pairing at pull time with zero stored state.
core::Guid barrierForLever(const core::Guid& leverReference);

struct DungeonStageResult {
    core::Guid worldspace;
    core::Guid navGridRecord;
    vector<core::Guid> outsideDoorRefs; // one per anchor
    // Where one arrives INSIDE through each of them: the marker reference
    // a travel into the dungeon targets.
    vector<core::Guid> insideArrivalRefs;
    u32 cellCount { 0 };
    u32 torchCount { 0 };
};

// Everything one Accept stages, grouped: WHERE the records go (the session
// drafts the export ships, the resolved database and world model they go
// live in) and WHAT is staged (the bake plus the assets and forms dressing
// it). `cellMeshAsset` maps a baked cell to its registered `.cmesh` asset
// guid; `navAsset` is the registered `.nvg` guid; `doorModel`/`doorMaterial`
// dress the door leaves (null = placeholder visuals). The tool registers
// those assets (live + export list) before calling this. References only:
// the inputs live for the duration of the call.
struct DungeonStageInputs {
    data::EditSession& session;
    data::FormDatabase& forms;
    WorldModel& model;
    const dungeon::DungeonBakeResult& bake;
    const core::Guid& dungeonId;
    const str& dungeonName;
    const std::function<core::Guid(i32 cx, i32 cz)>& cellMeshAsset;
    const core::Guid& navAsset;
    const vector<DungeonAnchor>& anchors;
    const DungeonPalette& palette;
    // The registered `.cmesh` asset of a mesh the bake made
    // (bake.pieces[i]). Null = the bake has no pieces to place.
    const std::function<core::Guid(i32 piece)>* pieceMeshAsset { nullptr };
    const core::Guid& doorModel;
    const core::Guid& doorMaterial;
    // The door leaf is a mesh the dungeon's kit made (dungeon::doorMesh):
    // it wears the dungeon's own materials, `doorMaterial` is not read.
    bool doorOfKit { false };
};

DungeonStageResult stageDungeonRecords(const DungeonStageInputs& inputs);

// Parameter form of the above: builds the inputs and runs the sequence.
DungeonStageResult stageDungeonRecords(
    data::EditSession& session, data::FormDatabase& forms, WorldModel& model,
    const dungeon::DungeonBakeResult& bake, const core::Guid& dungeonId,
    const str& dungeonName,
    const std::function<core::Guid(i32 cx, i32 cz)>& cellMeshAsset,
    const core::Guid& navAsset, const vector<DungeonAnchor>& anchors,
    const DungeonKit& kit = {}, const core::Guid& doorModel = {},
    const core::Guid& doorMaterial = {});

} // namespace world
