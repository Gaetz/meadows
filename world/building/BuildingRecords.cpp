#include "world/building/BuildingRecords.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <glm/gtc/quaternion.hpp>

#include "data/forms/VisualForms.hpp"
#include "data/plugins/RecordStager.hpp"
#include "world/worldspace/WorldForms.hpp"

namespace world {

namespace {

// Derived-identity family of a map's buildings, beside the map records'
// own (world/terrain/MapRecords.cpp).
core::Guid derived(const core::Guid& mapGuid, u64 index) {
    return core::Guid::combine(mapGuid,
                               core::Guid { index, 0x6d61706275696c64ull });
}

constexpr u64 kMaterial = 0xA000;
constexpr u64 kStaticBase = 0xA1000;
constexpr u64 kReferenceBase = 0xB1000;
constexpr u64 kMeshBase = 0xC1000;

} // namespace

core::Guid villageBuildingMeshGuid(const core::Guid& mapGuid, u32 lot) {
    return derived(mapGuid, kMeshBase + lot);
}

VillageBuildingStage stageVillageBuildings(
    data::EditSession* session, data::FormDatabase& forms, WorldModel& model,
    data::FormHandle worldspace, const core::Guid& mapGuid,
    const str& mapName, const VillageBuildingPlan& plan) {
    VillageBuildingStage out;
    const auto* space =
        static_cast<const WorldspaceForm*>(forms.get(worldspace));
    const reflect::TypeInfo* spaceType = forms.typeOf(worldspace);
    if (!space || !spaceType ||
        !spaceType->isA(WorldspaceForm::staticTypeInfo().id) ||
        space->cellSize <= 0.0f) {
        return out;
    }
    const f32 cellSize = space->cellSize;

    // ensure() runs BEFORE the live copy exists (the RecordStager rule).
    const auto stage = [&](const auto& form) {
        if (session) {
            data::RecordStager { *session, forms }.ensure(
                form.staticTypeInfo(), form.id, form.editorId);
        }
    };
    const auto draft = [&](const auto& form) {
        if (session) {
            data::RecordStager { *session, forms }.setAll(form);
        }
    };

    data::MaterialForm material;
    material.id = derived(mapGuid, kMaterial);
    material.editorId = mapName + "_building_material";
    material.building = true;
    stage(material);
    data::RecordStager::live(forms, material);
    draft(material);

    char name[96];
    const auto& lots = plan.plan.lots;
    for (u32 i = 0; i < lots.size(); ++i) {
        const render::terraingen::BuildingLot& lot = lots[i];

        data::StaticForm building;
        building.id = derived(mapGuid, kStaticBase + i);
        std::snprintf(name, sizeof(name), "%s_building_%u", mapName.c_str(),
                      i);
        building.editorId = name;
        building.displayName = plan.typeNames[lot.kind];
        building.model = villageBuildingMeshGuid(mapGuid, i);
        building.material = material.id;
        building.collides = true;
        building.snapToGround = false; // set on its terrace's level
        stage(building);
        data::RecordStager::live(forms, building);
        draft(building);

        const data::FormHandle cell = model.materializeCell(
            forms, worldspace,
            static_cast<i32>(std::floor(lot.position.x / cellSize)),
            static_cast<i32>(std::floor(lot.position.z / cellSize)));
        if (!cell.isValid()) {
            continue;
        }
        const CellForm* cellForm =
            static_cast<const CellForm*>(forms.get(cell));
        if (session) {
            // The export must CREATE the cell (the ensureCell pattern).
            data::RecordStager st { *session, forms };
            const reflect::TypeInfo& cellType = CellForm::staticTypeInfo();
            if (!session->isCreated(cellForm->id)) {
                session->createForm(cellType.id, cellForm->editorId,
                                    cellForm->id);
            }
            st.set(cellType, cellForm->id, "worldspace", cellForm->worldspace);
            st.set(cellType, cellForm->id, "gridX", cellForm->gridX);
            st.set(cellType, cellForm->id, "gridY", cellForm->gridY);
        }
        if (std::find(out.cells.begin(), out.cells.end(), cell) ==
            out.cells.end()) {
            out.cells.push_back(cell);
        }

        ReferenceForm ref;
        ref.id = derived(mapGuid, kReferenceBase + i);
        std::snprintf(name, sizeof(name), "%s_building_ref_%u",
                      mapName.c_str(), i);
        ref.editorId = name;
        ref.baseForm = building.id;
        ref.cell = cellForm->id;
        ref.position = lot.position;
        ref.rotation = glm::angleAxis(lot.yaw, Vec3 { 0.0f, 1.0f, 0.0f });
        stage(ref);
        data::RecordStager::live(
            forms, ref,
            [&](data::FormHandle handle, const ReferenceForm* before) {
                if (!before) {
                    model.indexReference(forms, handle);
                } else if (before->cell != ref.cell) {
                    model.unindexReference(forms.handleOf(before->cell),
                                           handle);
                    model.indexReference(forms, handle);
                }
            });
        draft(ref);
        ++out.buildings;
    }

    // A plan shorter than the one staged before leaves references past
    // its end: disable them, live and in the drafts.
    const reflect::TypeInfo& refType = ReferenceForm::staticTypeInfo();
    for (u64 i = lots.size();; ++i) {
        const core::Guid guid = derived(mapGuid, kReferenceBase + i);
        const data::FormHandle handle = forms.handleOf(guid);
        if (!handle.isValid() || !forms.typeOf(handle)->isA(refType.id)) {
            break;
        }
        auto* ref = static_cast<ReferenceForm*>(forms.getMutable(handle));
        if (ref->enabled) {
            ref->enabled = false;
            if (session) {
                data::RecordStager { *session, forms }.set(refType, guid,
                                                           "enabled", false);
            }
            const data::FormHandle cell = forms.handleOf(ref->cell);
            if (std::find(out.cells.begin(), out.cells.end(), cell) ==
                out.cells.end()) {
                out.cells.push_back(cell);
            }
            ++out.leftovers;
        }
    }
    return out;
}

} // namespace world
