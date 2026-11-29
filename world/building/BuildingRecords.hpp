#pragma once

#include <functional>

#include "data/forms/FormDatabase.hpp"
#include "engine/building/Furniture.hpp"
#include "world/building/VillagePlan.hpp"
#include "world/worldspace/WorldModel.hpp"

namespace data {
class EditSession;
}

// A map's village buildings mapped onto ORDINARY records (docs/BATI.md):
// one StaticForm per building (its own mesh, solid, set at an absolute
// height) and one ReferenceForm placing it in the cell under it, plus the
// one MaterialForm that sends them down the building render path. Every
// guid derives from the map guid and the lot's index, so staging the same
// map again PATCHES the same records, and hand retouches layer on top
// (§5). The records go LIVE into the resolved database and the world
// model — the cell streamer then shows them, the static-collider pass
// makes them solid — and, when a session is given, into its drafts too
// (the export ships them).
//
// A building that still stands whole is ENTERED: it gets an interior
// worldspace of its own holding the same mesh, turned as it stands
// outside so the sun comes through the right windows, plus what the
// inside lacks (building::interiorFit), a hearth light and a sun-linked
// light per ground window. Every door of the building is a pair of
// DoorForms, each leading to the arrival marker on the other side. Its
// furniture (building::furnish) is references of the kit forms.
//
// A map shipped as a mod carries the same records in its plugin and the
// meshes as `.cmesh` assets (exportVillageBuildings): the map then plays
// its buildings without generating anything, and a later plugin moves,
// disables or replaces any of them by patching its record (§5).

namespace world {

// The mesh asset identity of the building on lot `lot` of a map.
core::Guid villageBuildingMeshGuid(const core::Guid& mapGuid, u32 lot);
// The mesh asset identity of its interior fit (building::interiorFit).
core::Guid villageInteriorMeshGuid(const core::Guid& mapGuid, u32 lot);

// True for a building one walks into through a door: whole, its roof on.
bool lotHasInterior(const render::terraingen::BuildingLot& lot);

// What one lot's building offers inside (no anchors = no interior).
struct LotInterior {
    vector<building::Anchor> anchors; // BuildingBake::anchors
    vector<building::Furnishing> furniture;
};

// The base forms a house is furnished with, one per FurnitureKind
// (game/data/base/building-kit.toml, resolved by editorId). A null guid
// skips that kind: a house stays enterable without the kit, just bare.
struct VillageKit {
    core::Guid forms[static_cast<size_t>(building::FurnitureKind::Count)];
};

// The base forms of the kit the resolved data holds (logs when the kit is
// not loaded).
VillageKit findVillageKit(const data::FormDatabase& forms);

// One lot's building, generated: its mesh and, for a building one enters
// (lotHasInterior), the interior fit and what stands inside. `fit` is
// empty and `interior` bare otherwise.
struct LotBake {
    render::MeshData shell;
    render::MeshData fit;
    LotInterior interior;
};
LotBake bakeLot(const VillageBuildingPlan& plan, u32 lot);

struct VillageBuildingStage {
    u32 buildings { 0 };
    u32 leftovers { 0 };            // references of a longer, older plan, disabled
    u32 interiors { 0 };
    u32 doors { 0 }; // pairs, outside and inside
    u32 furniture { 0 };
    vector<data::FormHandle> cells; // the cells that hold a building
};

// `worldspace` is the one the map plays in (its cell grid places the
// references). `session` may be null: live records only. `interiors`
// holds one entry per lot, read for the lots that have an interior;
// shorter than the plan = no interior past its end.
VillageBuildingStage stageVillageBuildings(
    data::EditSession* session, data::FormDatabase& forms, WorldModel& model,
    data::FormHandle worldspace, const core::Guid& mapGuid,
    const str& mapName, const VillageBuildingPlan& plan,
    const vector<LotInterior>& interiors = {}, const VillageKit& kit = {});

// The content version of the `.cmesh` files an export writes.
constexpr u32 kVillageMeshVersion = 1;

// Receives one mesh of the export under its asset guid and a file name
// (`building_12.cmesh`); false = it could not be written.
using VillageMeshWriter = std::function<bool(
    const core::Guid& asset, const str& fileName, const render::MeshData& mesh)>;

struct VillageExport {
    bool ok { false }; // false: a mesh was refused, nothing was staged
    u32 meshes { 0 };
    VillageBuildingStage stage;
};

// The map's buildings for a shipped mod: every mesh goes to `writeMesh`
// first, then the records are staged as drafts of `session`, placed in
// the map's OWN worldspace (guid = mapGuid, cells of `cellSize`). Staged
// against a scratch database: the running session's records do not move,
// and every record is created by the plugin that ships the map. `forms`
// is the resolved game data (the furniture kit).
VillageExport exportVillageBuildings(
    data::EditSession& session, const data::FormDatabase& forms,
    const core::Guid& mapGuid, const str& mapName, f32 cellSize,
    const VillageBuildingPlan& plan, const VillageMeshWriter& writeMesh);

} // namespace world
