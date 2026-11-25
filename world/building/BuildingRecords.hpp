#pragma once

#include "data/forms/FormDatabase.hpp"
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

namespace world {

// The mesh asset identity of the building on lot `lot` of a map.
core::Guid villageBuildingMeshGuid(const core::Guid& mapGuid, u32 lot);

struct VillageBuildingStage {
    u32 buildings { 0 };
    u32 leftovers { 0 };            // references of a longer, older plan, disabled
    vector<data::FormHandle> cells; // the cells that hold a building
};

// `worldspace` is the one the map plays in (its cell grid places the
// references). `session` may be null: live records only.
VillageBuildingStage stageVillageBuildings(
    data::EditSession* session, data::FormDatabase& forms, WorldModel& model,
    data::FormHandle worldspace, const core::Guid& mapGuid,
    const str& mapName, const VillageBuildingPlan& plan);

} // namespace world
