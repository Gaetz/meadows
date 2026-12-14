#include "world/building/BuildingRecords.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include "data/forms/FormQuery.hpp"
#include "data/forms/VisualForms.hpp"
#include "data/plugins/RecordStager.hpp"
#include "gameplay/interaction/FurnitureForms.hpp"
#include "world/worldspace/WorldForms.hpp"
#include "engine/core/DetMath.hpp"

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
// Interiors. The shared forms, then one record per lot, then the
// families keyed on a lot and a door or window of it.
constexpr u64 kArrivalMarker = 0xA001;
constexpr u64 kHearthLight = 0xA002;
constexpr u64 kWindowLight = 0xA003;
constexpr u64 kInteriorMeshBase = 0xD1000;
constexpr u64 kSpaceBase = 0xE1000;
constexpr u64 kFitBase = 0xF1000;
constexpr u64 kShellRefBase = 0x101000;
constexpr u64 kFitRefBase = 0x111000;
constexpr u64 kHearthRefBase = 0x121000;
constexpr u64 kDoorsPerLot = 4;
constexpr u64 kWindowsPerLot = 12;
constexpr u64 kDoorInBase = 0x1000000;  // outside -> inside
constexpr u64 kDoorOutBase = 0x2000000; // inside -> outside
constexpr u64 kDoorInRefBase = 0x3000000;
constexpr u64 kDoorOutRefBase = 0x4000000;
constexpr u64 kArriveInBase = 0x5000000;
constexpr u64 kArriveOutBase = 0x6000000;
constexpr u64 kWindowRefBase = 0x7000000;
constexpr u64 kFurniturePerLot = 16;
constexpr u64 kFurnitureRefBase = 0x8000000;

// An interior is one cell; its building stands at the cell's middle.
constexpr f32 kInteriorCell = 64.0f;
constexpr Vec3 kInteriorOrigin { 32.0f, 0.0f, 32.0f };
// Ground windows only: an upper storey is not entered.
constexpr f32 kGroundWindowTop = 2.4f;

Quat yawRotation(f32 yaw) {
    // glm::angleAxis by hand: its sine and cosine are the library's.
    return Quat { dmath::cos(0.5f * yaw), 0.0f, dmath::sin(0.5f * yaw), 0.0f };
}

} // namespace

core::Guid villageInteriorMeshGuid(const core::Guid& mapGuid, u32 lot) {
    return derived(mapGuid, kInteriorMeshBase + lot);
}

bool lotHasInterior(const render::terraingen::BuildingLot& lot) {
    return lot.ruin < 0.05f;
}

core::Guid villageBuildingMeshGuid(const core::Guid& mapGuid, u32 lot) {
    return derived(mapGuid, kMeshBase + lot);
}

VillageKit findVillageKit(const data::FormDatabase& forms) {
    VillageKit kit;
    const auto piece = [&](building::FurnitureKind kind, const char* id) {
        if (const auto* form =
                data::findByEditorId<gameplay::FurnitureForm>(forms, id)) {
            kit.forms[static_cast<size_t>(kind)] = form->id;
        }
    };
    piece(building::FurnitureKind::Bed, "HouseBed");
    piece(building::FurnitureKind::Bench, "HouseBench");
    piece(building::FurnitureKind::Stool, "HouseStool");
    piece(building::FurnitureKind::Chest, "HouseChest");
    if (const auto* table =
            data::findByEditorId<data::StaticForm>(forms, "HouseTable")) {
        kit.forms[static_cast<size_t>(building::FurnitureKind::Table)] =
            table->id;
    } else {
        LOG_WARN("Village buildings: the furniture kit is missing (is "
                 "building-kit.toml in plugins.toml?) — bare interiors");
    }
    return kit;
}

LotBake bakeLot(const VillageBuildingPlan& plan, u32 index) {
    const render::terraingen::BuildingLot& lot = plan.plan.lots[index];
    building::BuildingBake bake =
        building::bakeBuilding(lotBuildingParams(plan, lot));
    LotBake out;
    out.shell = building::mergedMesh(bake);
    if (lotHasInterior(lot)) {
        out.fit = building::interiorFit(bake);
        // Nobody sleeps or eats in an outbuilding.
        using render::terraingen::LotRole;
        out.interior.furniture = building::furnish(
            bake, lot.seed,
            render::terraingen::lotRoleOf(plan.types[lot.kind].role) != LotRole::Outbuilding);
        out.interior.anchors = std::move(bake.anchors);
    }
    return out;
}

VillageExport exportVillageBuildings(
    data::EditSession& session, const data::FormDatabase& forms,
    const core::Guid& mapGuid, const str& mapName, f32 cellSize,
    const VillageBuildingPlan& plan, const VillageMeshWriter& writeMesh) {
    VillageExport out;
    const auto& lots = plan.plan.lots;
    vector<LotInterior> interiors(lots.size());
    char name[64];
    for (u32 i = 0; i < lots.size(); ++i) {
        LotBake bake = bakeLot(plan, i);
        std::snprintf(name, sizeof(name), "building_%u.cmesh", i);
        if (!writeMesh(villageBuildingMeshGuid(mapGuid, i), name,
                       bake.shell)) {
            return out;
        }
        ++out.meshes;
        if (!bake.fit.indices.empty()) {
            std::snprintf(name, sizeof(name), "building_%u_inside.cmesh", i);
            if (!writeMesh(villageInteriorMeshGuid(mapGuid, i), name,
                           bake.fit)) {
                return out;
            }
            ++out.meshes;
        }
        interiors[i] = std::move(bake.interior);
    }

    data::FormDatabase scratch;
    auto space = std::make_unique<WorldspaceForm>();
    space->id = mapGuid;
    space->editorId = mapName;
    space->cellSize = cellSize;
    scratch.add(std::move(space), WorldspaceForm::staticTypeInfo());
    WorldModel model = WorldModel::build(scratch);
    out.stage = stageVillageBuildings(
        &session, scratch, model, scratch.handleOf(mapGuid), mapGuid, mapName,
        plan, interiors, findVillageKit(forms));
    out.ok = true;
    return out;
}

VillageBuildingStage stageVillageBuildings(
    data::EditSession* session, data::FormDatabase& forms, WorldModel& model,
    data::FormHandle worldspace, const core::Guid& mapGuid,
    const str& mapName, const VillageBuildingPlan& plan,
    const vector<LotInterior>& interiors, const VillageKit& kit) {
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

    const auto put = [&](const auto& form) {
        stage(form);
        data::RecordStager::live(forms, form);
        draft(form);
    };
    // A live reference keeps the world model's cell index in step.
    const auto putReference = [&](const ReferenceForm& ref) {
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
    };
    const reflect::TypeInfo& refType = ReferenceForm::staticTypeInfo();
    // A reference a shorter or changed plan no longer places.
    const auto retire = [&](const core::Guid& guid) {
        const data::FormHandle handle = forms.handleOf(guid);
        if (!handle.isValid() || !forms.typeOf(handle)->isA(refType.id)) {
            return false;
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
        return true;
    };
    // The cell of a worldspace, live and in the drafts (the export must
    // CREATE it: the ensureCell pattern).
    const auto cellOf = [&](data::FormHandle space, i32 gx,
                            i32 gy) -> const CellForm* {
        const data::FormHandle cell =
            model.materializeCell(forms, space, gx, gy);
        if (!cell.isValid()) {
            return nullptr;
        }
        const CellForm* cellForm =
            static_cast<const CellForm*>(forms.get(cell));
        if (session) {
            data::RecordStager st { *session, forms };
            const reflect::TypeInfo& cellType = CellForm::staticTypeInfo();
            if (!session->isCreated(cellForm->id)) {
                session->createForm(cellType.id, cellForm->editorId,
                                    cellForm->id);
            }
            st.set(cellType, cellForm->id, "worldspace", cellForm->worldspace);
            st.set(cellType, cellForm->id, "gridX", cellForm->gridX);
            st.set(cellType, cellForm->id, "gridY", cellForm->gridY);
            st.set(cellType, cellForm->id, "interior", cellForm->interior);
        }
        return cellForm;
    };

    data::MaterialForm material;
    material.id = derived(mapGuid, kMaterial);
    material.editorId = mapName + "_building_material";
    material.building = true;
    put(material);

    // What every interior shares: where a door sets a traveler down, the
    // fire in the hearth, the daylight a window lets in.
    MarkerForm arrival;
    arrival.id = derived(mapGuid, kArrivalMarker);
    arrival.editorId = mapName + "_building_door_target";
    put(arrival);
    data::LightForm hearth;
    hearth.id = derived(mapGuid, kHearthLight);
    hearth.editorId = mapName + "_building_hearth";
    hearth.color = { 1.0f, 0.6f, 0.3f };
    hearth.intensity = 2.4f;
    hearth.radius = 8.0f;
    hearth.flicker = 0.4f;
    put(hearth);
    data::LightForm window;
    window.id = derived(mapGuid, kWindowLight);
    window.editorId = mapName + "_building_window";
    window.kind = "spot";
    window.color = { 1.0f, 0.95f, 0.85f };
    window.intensity = 2.0f;
    window.radius = 9.0f;
    window.spotAngle = 34.0f;
    window.windowHalfWidth = 0.35f;
    window.windowHalfHeight = 0.45f;
    window.sunLinked = true;
    put(window);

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
        put(building);

        const CellForm* cellForm = cellOf(
            worldspace,
            static_cast<i32>(std::floor(lot.position.x / cellSize)),
            static_cast<i32>(std::floor(lot.position.z / cellSize)));
        if (!cellForm) {
            continue;
        }
        const data::FormHandle cell = forms.handleOf(cellForm->id);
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
        ref.rotation = yawRotation(lot.yaw);
        putReference(ref);
        ++out.buildings;

        // The interior, entered by every door of the building.
        vector<const building::Anchor*> doors;
        if (lotHasInterior(lot) && i < interiors.size()) {
            for (const building::Anchor& anchor : interiors[i].anchors) {
                if (anchor.kind == building::Anchor::Kind::Door &&
                    doors.size() < kDoorsPerLot) {
                    doors.push_back(&anchor);
                }
            }
        }
        for (u64 d = doors.size(); d < kDoorsPerLot; ++d) {
            retire(derived(mapGuid, kDoorInRefBase + i * kDoorsPerLot + d));
        }
        if (doors.empty()) {
            for (u64 k = 0; k < kFurniturePerLot; ++k) {
                retire(derived(mapGuid,
                               kFurnitureRefBase + i * kFurniturePerLot + k));
            }
            continue;
        }
        WorldspaceForm inside;
        inside.id = derived(mapGuid, kSpaceBase + i);
        std::snprintf(name, sizeof(name), "%s_building_%u_inside",
                      mapName.c_str(), i);
        inside.editorId = name;
        inside.cellSize = kInteriorCell;
        inside.interior = true;
        inside.killZ = -50.0f;
        put(inside);
        const CellForm* room = cellOf(forms.handleOf(inside.id), 0, 0);
        if (!room) {
            continue;
        }
        const Quat turn = yawRotation(lot.yaw);
        const auto reference = [&](u64 index, const char* tag, u64 number,
                                   const core::Guid& base,
                                   const core::Guid& inCell,
                                   const Vec3& position, f32 yaw) {
            ReferenceForm r;
            r.id = derived(mapGuid, index);
            std::snprintf(name, sizeof(name), "%s_building_%u_%s_%u",
                          mapName.c_str(), i, tag,
                          static_cast<u32>(number));
            r.editorId = name;
            r.baseForm = base;
            r.cell = inCell;
            r.position = position;
            r.rotation = yawRotation(yaw);
            putReference(r);
            return r.id;
        };

        data::StaticForm fit;
        fit.id = derived(mapGuid, kFitBase + i);
        std::snprintf(name, sizeof(name), "%s_building_%u_fit",
                      mapName.c_str(), i);
        fit.editorId = name;
        fit.model = villageInteriorMeshGuid(mapGuid, i);
        fit.material = material.id;
        fit.collides = true;
        fit.snapToGround = false;
        put(fit);
        reference(kShellRefBase + i, "shell", 0, building.id, room->id,
                  kInteriorOrigin, lot.yaw);
        reference(kFitRefBase + i, "fit", 0, fit.id, room->id,
                  kInteriorOrigin, lot.yaw);

        for (u64 d = 0; d < doors.size(); ++d) {
            const building::Anchor& door = *doors[d];
            const u64 key = i * kDoorsPerLot + d;
            const Vec3 outward { dmath::sin(door.yaw), 0.0f,
                                 dmath::cos(door.yaw) };
            const f32 yaw = door.yaw + lot.yaw; // out of the wall
            // The anchor stands 0.6 m outside the wall face.
            const f32 through = 0.6f + door.thickness;
            const Vec3 step { 0.0f, 0.1f, 0.0f };
            // A marker faces the door it is reached through.
            const core::Guid arriveIn = reference(
                kArriveInBase + key, "arrive_in", d, arrival.id, room->id,
                kInteriorOrigin + step +
                    turn * (door.position - outward * (through + 1.0f)),
                yaw);
            const core::Guid arriveOut = reference(
                kArriveOutBase + key, "arrive_out", d, arrival.id,
                cellForm->id,
                lot.position + step + turn * (door.position + outward * 0.6f),
                yaw + glm::pi<f32>());

            DoorForm in;
            in.id = derived(mapGuid, kDoorInBase + key);
            std::snprintf(name, sizeof(name), "%s_building_%u_door_%u",
                          mapName.c_str(), i, static_cast<u32>(d));
            in.editorId = name;
            in.collides = false; // the leaf is in the building mesh
            in.targetMarker = arriveIn;
            put(in);
            DoorForm leave = in;
            leave.id = derived(mapGuid, kDoorOutBase + key);
            std::snprintf(name, sizeof(name), "%s_building_%u_exit_%u",
                          mapName.c_str(), i, static_cast<u32>(d));
            leave.editorId = name;
            leave.targetMarker = arriveOut;
            put(leave);
            reference(kDoorInRefBase + key, "door_ref", d, in.id,
                      cellForm->id,
                      lot.position + turn * (door.position - outward * 0.45f),
                      yaw);
            reference(kDoorOutRefBase + key, "exit_ref", d, leave.id,
                      room->id,
                      kInteriorOrigin +
                          turn * (door.position - outward * (through + 0.15f)),
                      yaw + glm::pi<f32>());
            ++out.doors;
        }

        u64 windows = 0;
        for (const building::Anchor& anchor : interiors[i].anchors) {
            const Vec3 outward { dmath::sin(anchor.yaw), 0.0f,
                                 dmath::cos(anchor.yaw) };
            if (anchor.kind == building::Anchor::Kind::Hearth) {
                reference(kHearthRefBase + i, "hearth", 0, hearth.id,
                          room->id,
                          kInteriorOrigin +
                              turn * (anchor.position +
                                      Vec3 { 0.0f, 0.6f, 0.0f }),
                          0.0f);
            } else if (anchor.kind == building::Anchor::Kind::Window &&
                       anchor.position.y < kGroundWindowTop &&
                       windows < kWindowsPerLot) {
                // The light looks into the room (LightForm window
                // projector: +z of the reference is the window normal).
                reference(kWindowRefBase + i * kWindowsPerLot + windows,
                          "window", windows, window.id, room->id,
                          kInteriorOrigin +
                              turn * (anchor.position - outward * 0.15f),
                          anchor.yaw + lot.yaw + glm::pi<f32>());
                ++windows;
            }
        }
        // The furniture: references of the kit forms, on the floor.
        u64 pieces = 0;
        for (const building::Furnishing& piece : interiors[i].furniture) {
            const core::Guid& base = kit.forms[static_cast<size_t>(piece.kind)];
            if (!base.isValid() || pieces >= kFurniturePerLot) {
                continue;
            }
            reference(kFurnitureRefBase + i * kFurniturePerLot + pieces,
                      "furniture", pieces, base, room->id,
                      kInteriorOrigin + Vec3 { 0.0f, 0.03f, 0.0f } +
                          turn * piece.position,
                      piece.yaw + lot.yaw);
            ++pieces;
            ++out.furniture;
        }
        for (u64 k = pieces; k < kFurniturePerLot; ++k) {
            retire(
                derived(mapGuid, kFurnitureRefBase + i * kFurniturePerLot + k));
        }
        ++out.interiors;
    }

    // A plan shorter than the one staged before leaves references past
    // its end: disable them, live and in the drafts.
    for (u64 i = lots.size();; ++i) {
        if (!retire(derived(mapGuid, kReferenceBase + i))) {
            break;
        }
        for (u64 d = 0; d < kDoorsPerLot; ++d) {
            retire(derived(mapGuid, kDoorInRefBase + i * kDoorsPerLot + d));
        }
    }
    return out;
}

} // namespace world
