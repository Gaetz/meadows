#include "world/dungeon/DungeonRecords.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <glm/gtc/quaternion.hpp>

#include "data/forms/VisualForms.hpp"
#include "data/plugins/RecordStager.hpp"
#include "engine/core/DetMath.hpp"
#include "engine/core/Log.hpp"
#include "gameplay/interaction/FurnitureForms.hpp"
#include "world/worldspace/WorldForms.hpp"

namespace world {

namespace {

using dungeon::AnchorKind;
using BakeAnchor = dungeon::DungeonBakeResult::Anchor;

// Derived-identity family for one dungeon: every record hangs off the
// dungeon guid through the same combine the cell/prefab contracts use.
core::Guid derived(const core::Guid& dungeonId, u64 index) {
    return core::Guid::combine(dungeonId,
                               core::Guid { index, 0x64756E67656F6E31ull });
}

// Fixed index bases per record family (stable across re-Accepts).
constexpr u64 kMaterial = 0x01;
constexpr u64 kTorchLight = 0x02;
constexpr u64 kMarkerKind = 0x03;
constexpr u64 kNavGrid = 0x04;
constexpr u64 kStaticBase = 0x1000;
constexpr u64 kCellRefBase = 0x2000;
constexpr u64 kTorchRefBase = 0x3000;
constexpr u64 kInMarkerBase = 0x4000;
constexpr u64 kOutMarkerBase = 0x4100;
constexpr u64 kDoorInBase = 0x4200;  // outside -> dungeon
constexpr u64 kDoorOutBase = 0x4300; // dungeon -> outside
constexpr u64 kDoorInRefBase = 0x4400;
constexpr u64 kDoorOutRefBase = 0x4500;
constexpr u64 kDressFormBase = 0x4600; // what stands with an outside door
constexpr u64 kDressRefBase = 0x4700;
constexpr u64 kPatrolMarker = 0x06; // the shared "patrol" MarkerForm
// Anchor families: 65 536 references each, so no family runs into the next.
constexpr u64 kLeverRefBase = 0x100000; // + lockId (unique per dungeon)
constexpr u64 kChestRefBase = 0x110000;
constexpr u64 kResourceRefBase = 0x120000;
constexpr u64 kEnemyRefBase = 0x130000;
constexpr u64 kNpcRefBase = 0x140000;
constexpr u64 kPatrolRefBase = 0x150000; // NPC wander anchors
constexpr u64 kPropRefBase = 0x160000;
constexpr u64 kWaterRefBase = 0x170000;
constexpr u64 kWaterFormBase = 0x180000; // one WaterVolumeForm per body
constexpr u64 kLadderRefBase = 0x190000;
constexpr u64 kLadderFormBase = 0x1A0000; // one FurnitureForm per ladder
constexpr u64 kTimberMaterial = 0x07;     // what the made pieces wear
constexpr u64 kPieceRefBase = 0x1B0000;
constexpr u64 kPieceFormBase = 0x1C0000;  // one StaticForm per made piece

// How each anchor family becomes references, one row per AnchorKind in
// enum order (pinned by static_assert) — also the STAGING order, which
// the export's record order follows. `indexed` families key their guid
// on the anchor's index within its kind (refBase + i) and are staged by
// the generic loop; the lock pair is keyed on the lockId instead
// (barrierForLever) and keeps its own step. The form comes from the
// palette slot each anchor carries.
struct AnchorEmit {
    AnchorKind kind;
    u64 refBase;
    const char* tag; // editorId suffix: <dungeon>_<tag>_<i>
    bool indexed;
};
constexpr AnchorEmit kAnchorEmits[] = {
    { AnchorKind::Barrier, 0, "barrier", false },
    { AnchorKind::Lever, kLeverRefBase, "lever", false },
    { AnchorKind::Chest, kChestRefBase, "chest", true },
    { AnchorKind::Resource, kResourceRefBase, "resource", true },
    { AnchorKind::EnemySpawn, kEnemyRefBase, "enemy", true },
    { AnchorKind::NpcSpawn, kNpcRefBase, "npc", true },
    { AnchorKind::PatrolPoint, kPatrolRefBase, "patrol", true },
    { AnchorKind::Prop, kPropRefBase, "prop", true },
    { AnchorKind::Water, kWaterRefBase, "water", true },
    { AnchorKind::Ladder, kLadderRefBase, "ladder", true },
    { AnchorKind::Piece, kPieceRefBase, "piece", true },
};
static_assert(sizeof(kAnchorEmits) / sizeof(kAnchorEmits[0]) ==
              static_cast<size_t>(AnchorKind::Count));

constexpr const AnchorEmit& anchorEmit(AnchorKind kind) {
    return kAnchorEmits[static_cast<size_t>(kind)];
}

Quat yawRotation(f32 yawDeg) {
    // glm::angleAxis by hand: its sine and cosine are the library's.
    const f32 half = 0.5f * glm::radians(yawDeg);
    return Quat { dmath::cos(half), 0.0f, dmath::sin(half), 0.0f };
}

// The cell-grid coordinate a world position falls in.
i32 cellIndex(f32 coord, f32 cellSize) {
    return static_cast<i32>(std::floor(coord / cellSize));
}

// The mutable state one Accept threads through its stages, in staging
// order. Records are staged twice on purpose: LIVE in the resolved
// database (so this session can stream and travel into the dungeon right
// away) and as SESSION drafts (so the export ships them) —
// data::RecordStager. `wsHandle` is set by the worldspace stage and read
// by every cell materialization after it; `editorId` is the shared
// scratch buffer every record name is formatted into.
struct Staging {
    const DungeonStageInputs& in;
    data::RecordStager stage;
    data::FormHandle wsHandle;
    f32 cell;
    char editorId[96];
    u32 leftovers;
};

// A live reference keeps the world model's cell index in step.
void liveReference(Staging& st, const ReferenceForm& ref) {
    data::FormDatabase& forms = st.in.forms;
    WorldModel& model = st.in.model;
    st.stage.live(forms, ref,
                  [&](data::FormHandle handle, const ReferenceForm* before) {
                      if (!before) {
                          model.indexReference(forms, handle);
                      } else if (before->cell != ref.cell) {
                          model.unindexReference(forms.handleOf(before->cell),
                                                 handle);
                          model.indexReference(forms, handle);
                      }
                  });
}

// ensure() runs BEFORE live(): the ensureCell shadowing rule.
void stageReference(Staging& st, const ReferenceForm& ref) {
    st.stage.ensure(ReferenceForm::staticTypeInfo(), ref.id, ref.editorId);
    liveReference(st, ref);
    st.stage.setAll(ref);
}

// Cells: live materialization (idempotent, deterministic guid) + the
// session shadow so the export CREATES them (the ensureCell pattern).
core::Guid stageCell(Staging& st, i32 cx, i32 cz) {
    const DungeonStageInputs& in = st.in;
    in.model.materializeCell(in.forms, st.wsHandle, cx, cz);
    const core::Guid guid = cellGuidFor(in.dungeonId, cx, cz);
    std::snprintf(st.editorId, sizeof(st.editorId), "%s_cell_%d_%d",
                  in.dungeonName.c_str(), cx, cz);
    const reflect::TypeInfo& cellType = CellForm::staticTypeInfo();
    if (!in.session.isCreated(guid)) {
        in.session.createForm(cellType.id, st.editorId, guid);
    }
    st.stage.set(cellType, guid, "worldspace", in.dungeonId);
    st.stage.set(cellType, guid, "gridX", cx);
    st.stage.set(cellType, guid, "gridY", cz);
    st.stage.set(cellType, guid, "interior", true);
    return guid;
}

// The interior worldspace; the dungeon guid IS the worldspace guid.
void stageWorldspace(Staging& st, DungeonStageResult& result) {
    const DungeonStageInputs& in = st.in;
    WorldspaceForm ws;
    ws.id = in.dungeonId;
    ws.editorId = in.dungeonName;
    ws.cellSize = st.cell;
    ws.interior = true;
    ws.killZ = in.bake.boundsMin.y - 50.0f;
    ws.buriedBelowY = in.bake.boundsMax.y + 10.0f;
    // Lights carry across the longest void: its torches must show from
    // its far end. Without a void the interior default stands.
    for (const dungeon::Space& space : in.bake.space.spaces) {
        const Vec3 span = space.boxMax - space.boxMin;
        ws.interiorReach = std::max(
            ws.interiorReach,
            std::min(160.0f, glm::length(span) + 16.0f));
    }
    const reflect::TypeInfo& wsType = WorldspaceForm::staticTypeInfo();
    st.stage.ensure(wsType, in.dungeonId, in.dungeonName);
    st.stage.live(in.forms, ws);
    st.stage.set(wsType, in.dungeonId, "cellSize", ws.cellSize);
    st.stage.set(wsType, in.dungeonId, "interior", true);
    st.stage.set(wsType, in.dungeonId, "killZ", ws.killZ);
    st.stage.set(wsType, in.dungeonId, "buriedBelowY", ws.buriedBelowY);
    st.stage.set(wsType, in.dungeonId, "interiorReach", ws.interiorReach);
    result.worldspace = in.dungeonId;
    st.wsHandle = in.forms.handleOf(in.dungeonId);
}

// The cavern rock material, then one StaticForm + one ReferenceForm per
// cavern chunk (each chunk materializing its cell first).
void stageCaverns(Staging& st, DungeonStageResult& result) {
    const DungeonStageInputs& in = st.in;

    // Cavern rock material: white albedo, vertex colors do the talking.
    data::MaterialForm rock;
    rock.id = derived(in.dungeonId, kMaterial);
    rock.editorId = in.dungeonName + "_rock";
    // The chunk vertices carry dungeon material layers, not colours.
    rock.dungeon = true;
    rock.worldProjected = true;
    rock.surfaceTile = in.palette.rockTile;
    st.stage.ensure(data::MaterialForm::staticTypeInfo(), rock.id,
                    rock.editorId);
    st.stage.live(in.forms, rock);
    st.stage.setAll(rock);

    const reflect::TypeInfo& staticType = data::StaticForm::staticTypeInfo();
    for (size_t i = 0; i < in.bake.cellMeshes.size(); ++i) {
        const auto& cellMesh = in.bake.cellMeshes[i];
        const core::Guid cellGuid = stageCell(st, cellMesh.cx, cellMesh.cz);

        data::StaticForm cavern;
        cavern.id = derived(in.dungeonId, kStaticBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_cavern_%d_%d",
                      in.dungeonName.c_str(), cellMesh.cx, cellMesh.cz);
        cavern.editorId = st.editorId;
        cavern.displayName = st.editorId;
        cavern.model = in.cellMeshAsset(cellMesh.cx, cellMesh.cz);
        cavern.material = rock.id;
        cavern.collides = true;
        cavern.snapToGround = false;
        st.stage.ensure(staticType, cavern.id, cavern.editorId);
        st.stage.live(in.forms, cavern);
        st.stage.set(staticType, cavern.id, "displayName",
                     cavern.displayName);
        st.stage.set(staticType, cavern.id, "model", cavern.model);
        st.stage.set(staticType, cavern.id, "material", cavern.material);
        st.stage.set(staticType, cavern.id, "collides", true);
        st.stage.set(staticType, cavern.id, "snapToGround", false);

        ReferenceForm ref;
        ref.id = derived(in.dungeonId, kCellRefBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_cavern_ref_%d_%d",
                      in.dungeonName.c_str(), cellMesh.cx, cellMesh.cz);
        ref.editorId = st.editorId;
        ref.baseForm = cavern.id;
        ref.cell = cellGuid;
        ref.position = { static_cast<f32>(cellMesh.cx) * st.cell, 0.0f,
                         static_cast<f32>(cellMesh.cz) * st.cell };
        stageReference(st, ref);
        ++result.cellCount;
    }
}

// The mine torch: one LightForm, one reference per baked anchor.
void stageTorches(Staging& st, DungeonStageResult& result) {
    const DungeonStageInputs& in = st.in;
    data::LightForm torch;
    torch.id = derived(in.dungeonId, kTorchLight);
    torch.editorId = in.dungeonName + "_torch";
    torch.color = { 1.0f, 0.62f, 0.32f };
    torch.intensity = 2.9f;
    torch.radius = 11.0f;
    torch.flicker = 0.5f;
    torch.castsShadow = false;
    const reflect::TypeInfo& lightType = data::LightForm::staticTypeInfo();
    st.stage.ensure(lightType, torch.id, torch.editorId);
    st.stage.live(in.forms, torch);
    st.stage.set(lightType, torch.id, "color", torch.color);
    st.stage.set(lightType, torch.id, "intensity", torch.intensity);
    st.stage.set(lightType, torch.id, "radius", torch.radius);
    st.stage.set(lightType, torch.id, "flicker", torch.flicker);
    st.stage.set(lightType, torch.id, "castsShadow", false);
    for (size_t i = 0; i < in.bake.torches.size(); ++i) {
        const auto& anchor = in.bake.torches[i];
        const i32 cx = cellIndex(anchor.position.x, st.cell);
        const i32 cz = cellIndex(anchor.position.z, st.cell);
        ReferenceForm ref;
        ref.id = derived(in.dungeonId, kTorchRefBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_torch_%zu",
                      in.dungeonName.c_str(), i);
        ref.editorId = st.editorId;
        ref.baseForm = torch.id;
        ref.cell = stageCell(st, cx, cz);
        ref.position = anchor.position + anchor.wallNormal * 0.3f;
        stageReference(st, ref);
        ++result.torchCount;
    }
}

// Navigation record: the scene resolves it on interior travel.
void stageNav(Staging& st, DungeonStageResult& result) {
    const DungeonStageInputs& in = st.in;
    NavGridForm nav;
    nav.id = derived(in.dungeonId, kNavGrid);
    nav.editorId = in.dungeonName + "_nav";
    nav.worldspace = in.dungeonId;
    nav.asset = in.navAsset;
    const reflect::TypeInfo& navType = NavGridForm::staticTypeInfo();
    st.stage.ensure(navType, nav.id, nav.editorId);
    st.stage.live(in.forms, nav);
    st.stage.set(navType, nav.id, "worldspace", in.dungeonId);
    st.stage.set(navType, nav.id, "asset", in.navAsset);
    result.navGridRecord = nav.id;
}

// One door leaf, dressed from the kit's door model/material, leading to the
// OTHER side's arrival marker reference.
core::Guid stagePieceMaterial(Staging& st);

void stageDoorForm(Staging& st, const core::Guid& guid, const str& name,
                   const str& display, const core::Guid& target,
                   bool onGround = false) {
    const DungeonStageInputs& in = st.in;
    const core::Guid material =
        in.doorOfKit ? stagePieceMaterial(st) : in.doorMaterial;
    const reflect::TypeInfo& doorType = DoorForm::staticTypeInfo();
    DoorForm door;
    door.id = guid;
    door.editorId = name;
    door.displayName = display;
    door.model = in.doorModel;
    door.material = material;
    door.targetMarker = target;
    door.snapToGround = onGround;
    st.stage.ensure(doorType, guid, name);
    st.stage.live(in.forms, door);
    st.stage.set(doorType, guid, "snapToGround", onGround);
    st.stage.set(doorType, guid, "displayName", display);
    st.stage.set(doorType, guid, "model", in.doorModel);
    st.stage.set(doorType, guid, "material", material);
    st.stage.set(doorType, guid, "targetMarker", target);
}

// Doors, per anchor: arrival markers are ReferenceForms of one shared
// MarkerForm; each DoorForm targets the OTHER side's marker reference
// (the transition resolves entirely from records).
void stageDoors(Staging& st, DungeonStageResult& result) {
    const DungeonStageInputs& in = st.in;
    const dungeon::DungeonBakeResult& bake = in.bake;

    MarkerForm marker;
    marker.id = derived(in.dungeonId, kMarkerKind);
    marker.editorId = in.dungeonName + "_door_target";
    st.stage.ensure(MarkerForm::staticTypeInfo(), marker.id,
                    marker.editorId);
    st.stage.live(in.forms, marker);

    const i32 entranceCx = cellIndex(bake.entrancePos.x, st.cell);
    const i32 entranceCz = cellIndex(bake.entrancePos.z, st.cell);
    const core::Guid entranceCell = stageCell(st, entranceCx, entranceCz);
    const f32 insideYaw =
        glm::degrees(dmath::atan2(bake.entranceDir.x, bake.entranceDir.z));

    for (size_t i = 0; i < in.anchors.size(); ++i) {
        const DungeonAnchor& anchor = in.anchors[i];

        // Arrival spots: inside (a step into the entrance room) and
        // outside (a step in front of the outside door).
        ReferenceForm arriveIn;
        arriveIn.id = derived(in.dungeonId, kInMarkerBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_arrive_in_%zu",
                      in.dungeonName.c_str(), i);
        arriveIn.editorId = st.editorId;
        arriveIn.baseForm = marker.id;
        arriveIn.cell = entranceCell;
        arriveIn.position = bake.entrancePos - bake.entranceDir * 1.5f;
        arriveIn.rotation = yawRotation(insideYaw + 180.0f);
        result.insideArrivalRefs.push_back(arriveIn.id);
        stageReference(st, arriveIn);

        const Vec3 outFacing { dmath::sin(glm::radians(anchor.yawDeg)), 0.0f,
                               dmath::cos(glm::radians(anchor.yawDeg)) };
        ReferenceForm arriveOut;
        arriveOut.id = derived(in.dungeonId, kOutMarkerBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_arrive_out_%zu",
                      in.dungeonName.c_str(), i);
        arriveOut.editorId = st.editorId;
        arriveOut.baseForm = marker.id;
        arriveOut.cell = anchor.cell;
        arriveOut.position = anchor.doorPos + outFacing * 1.5f;
        arriveOut.rotation = yawRotation(anchor.yawDeg + 180.0f);
        stageReference(st, arriveOut);

        // The door pair.
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_entrance_%zu",
                      in.dungeonName.c_str(), i);
        stageDoorForm(st, derived(in.dungeonId, kDoorInBase + i), st.editorId,
                      in.dungeonName + " entrance", arriveIn.id,
                      anchor.onGround);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_exit_%zu",
                      in.dungeonName.c_str(), i);
        stageDoorForm(st, derived(in.dungeonId, kDoorOutBase + i),
                      st.editorId, in.dungeonName + " exit", arriveOut.id);

        ReferenceForm doorInRef;
        doorInRef.id = derived(in.dungeonId, kDoorInRefBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_entrance_ref_%zu",
                      in.dungeonName.c_str(), i);
        doorInRef.editorId = st.editorId;
        doorInRef.baseForm = derived(in.dungeonId, kDoorInBase + i);
        doorInRef.cell = anchor.cell;
        // Seated on the ground: the reference's y is then an offset.
        doorInRef.position = anchor.onGround
                                 ? Vec3 { anchor.doorPos.x, 0.0f,
                                          anchor.doorPos.z }
                                 : anchor.doorPos;
        doorInRef.rotation = yawRotation(anchor.yawDeg);
        stageReference(st, doorInRef);
        result.outsideDoorRefs.push_back(doorInRef.id);

        ReferenceForm doorOutRef;
        doorOutRef.id = derived(in.dungeonId, kDoorOutRefBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_exit_ref_%zu",
                      in.dungeonName.c_str(), i);
        doorOutRef.editorId = st.editorId;
        doorOutRef.baseForm = derived(in.dungeonId, kDoorOutBase + i);
        doorOutRef.cell = entranceCell;
        doorOutRef.position = bake.entrancePos;
        doorOutRef.rotation = yawRotation(insideYaw);
        stageReference(st, doorOutRef);
    }
}

// One gameplay anchor as a reference of a kit form, in the cell under it.
void stageAnchored(Staging& st, const BakeAnchor& anchor,
                   const core::Guid& refGuid, const core::Guid& baseForm,
                   const char* tag, size_t i, const Vec3& scale) {
    const i32 cx = cellIndex(anchor.position.x, st.cell);
    const i32 cz = cellIndex(anchor.position.z, st.cell);
    ReferenceForm ref;
    ref.id = refGuid;
    std::snprintf(st.editorId, sizeof(st.editorId), "%s_%s_%zu",
                  st.in.dungeonName.c_str(), tag, i);
    ref.editorId = st.editorId;
    ref.baseForm = baseForm;
    ref.cell = stageCell(st, cx, cz);
    ref.position = anchor.position;
    ref.rotation = yawRotation(anchor.yawDeg);
    ref.scale = scale;
    stageReference(st, ref);
}

// The lock pairs from the mission semantics (bake.populateAnchors): the
// lever's guid is keyed on the lockId; its barrier derives from the lever
// reference (barrierForLever — the scene inverts the pairing at pull
// time). Both palette slots must resolve for a pair to exist.
void stageLocks(Staging& st, const vector<BakeAnchor>& levers) {
    const DungeonStageInputs& in = st.in;
    const AnchorEmit& leverEmit = anchorEmit(AnchorKind::Lever);
    const AnchorEmit& barrierEmit = anchorEmit(AnchorKind::Barrier);
    const Vec3 unit { 1.0f };
    const vector<BakeAnchor> barriers = in.bake.anchorsOf(AnchorKind::Barrier);
    for (size_t i = 0; i < levers.size(); ++i) {
        const auto& lever = levers[i];
        const core::Guid leverForm = in.palette.at(lever.slot);
        if (!leverForm.isValid()) {
            continue;
        }
        const core::Guid leverRef =
            derived(in.dungeonId, leverEmit.refBase + lever.lockId);
        for (const auto& barrier : barriers) {
            if (barrier.lockId != lever.lockId) {
                continue;
            }
            const core::Guid barrierForm = in.palette.at(barrier.slot);
            if (!barrierForm.isValid()) {
                break; // a lever with nothing to open is not staged
            }
            stageAnchored(st, lever, leverRef, leverForm, leverEmit.tag, i,
                          unit);
            // Stretched across the tunnel (wider on a turn, bake.width);
            // hand-retouchable like any reference. ONE barrier per lock:
            // barrierForLever(leverRef) is the whole identity — a second
            // match would silently overwrite the first and leave its
            // tunnel open.
            stageAnchored(st, barrier, barrierForLever(leverRef), barrierForm,
                          barrierEmit.tag, i,
                          { 3.0f * barrier.width, 2.5f, 1.0f });
            break;
        }
    }
}

// Patrol anchors: without loaded "patrol" markers the NPCs never wander —
// frozen bandits neither look around nor spot the player. The shared
// MarkerForm is staged with its family.
core::Guid stagePatrolMarker(Staging& st) {
    const DungeonStageInputs& in = st.in;
    MarkerForm patrol;
    patrol.id = derived(in.dungeonId, kPatrolMarker);
    patrol.editorId = in.dungeonName + "_patrol";
    patrol.kind = "patrol";
    const reflect::TypeInfo& markerType = MarkerForm::staticTypeInfo();
    st.stage.ensure(markerType, patrol.id, patrol.editorId);
    st.stage.live(in.forms, patrol);
    st.stage.set(markerType, patrol.id, "kind", patrol.kind);
    return patrol.id;
}

// Disables one leftover reference, live + session. False when no reference
// record carries that guid (the end of a contiguous family).
bool disableReference(Staging& st, const core::Guid& guid) {
    data::FormDatabase& forms = st.in.forms;
    const reflect::TypeInfo& refType = ReferenceForm::staticTypeInfo();
    const data::FormHandle handle = forms.handleOf(guid);
    if (!handle.isValid() || !forms.typeOf(handle)->isA(refType.id)) {
        return false;
    }
    auto* ref = static_cast<ReferenceForm*>(forms.getMutable(handle));
    if (ref->enabled) {
        ref->enabled = false;
        st.stage.set(refType, guid, "enabled", false);
        ++st.leftovers;
    }
    return true;
}

// A body of still water: its own WaterVolumeForm (the box is the form's),
// placed by its base — the volume rises from the reference's position.
core::Guid stageWaterForm(Staging& st, const BakeAnchor& anchor, size_t i) {
    const DungeonStageInputs& in = st.in;
    data::WaterVolumeForm water;
    water.id = derived(in.dungeonId, kWaterFormBase + i);
    std::snprintf(st.editorId, sizeof(st.editorId), "%s_water_form_%zu",
                  in.dungeonName.c_str(), i);
    water.editorId = st.editorId;
    water.halfExtents = anchor.halfExtents;
    water.tint = in.palette.waterTint;
    water.chop = in.palette.waterChop;
    st.stage.ensure(data::WaterVolumeForm::staticTypeInfo(), water.id,
                    water.editorId);
    st.stage.live(in.forms, water);
    st.stage.setAll(water);
    return water.id;
}

// The material of the pieces the bake made: dungeon material layers in
// their vertices, like the rock's.
core::Guid stagePieceMaterial(Staging& st) {
    const DungeonStageInputs& in = st.in;
    data::MaterialForm wood;
    wood.id = derived(in.dungeonId, kTimberMaterial);
    wood.editorId = in.dungeonName + "_pieces";
    wood.dungeon = true;
    st.stage.ensure(data::MaterialForm::staticTypeInfo(), wood.id,
                    wood.editorId);
    st.stage.live(in.forms, wood);
    st.stage.setAll(wood);
    return wood.id;
}

// What stands with each outside door: a StaticForm over the anchor's
// dressing mesh, in the door's own frame.
void stageEntranceDressing(Staging& st) {
    const DungeonStageInputs& in = st.in;
    for (size_t i = 0; i < in.anchors.size(); ++i) {
        const DungeonAnchor& anchor = in.anchors[i];
        if (!anchor.dressing.isValid()) {
            continue;
        }
        data::StaticForm dress;
        dress.id = derived(in.dungeonId, kDressFormBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_way_in_%zu",
                      in.dungeonName.c_str(), i);
        dress.editorId = st.editorId;
        dress.displayName = dress.editorId;
        dress.model = anchor.dressing;
        dress.material = stagePieceMaterial(st);
        dress.collides = true;
        dress.snapToGround = anchor.onGround;
        st.stage.ensure(data::StaticForm::staticTypeInfo(), dress.id,
                        dress.editorId);
        st.stage.live(in.forms, dress);
        st.stage.setAll(dress);

        ReferenceForm ref;
        ref.id = derived(in.dungeonId, kDressRefBase + i);
        std::snprintf(st.editorId, sizeof(st.editorId), "%s_way_in_ref_%zu",
                      in.dungeonName.c_str(), i);
        ref.editorId = st.editorId;
        ref.baseForm = dress.id;
        ref.cell = anchor.cell;
        ref.position = anchor.onGround ? Vec3 { anchor.doorPos.x, 0.0f,
                                                anchor.doorPos.z }
                                       : anchor.doorPos;
        ref.rotation = yawRotation(anchor.yawDeg);
        stageReference(st, ref);
    }
}

// A made piece standing as plain scenery: one StaticForm per piece, shared
// by every place it is put.
core::Guid stagePieceForm(Staging& st, const BakeAnchor& anchor) {
    const DungeonStageInputs& in = st.in;
    if (!in.pieceMeshAsset || anchor.piece < 0 ||
        static_cast<size_t>(anchor.piece) >= in.bake.pieces.size()) {
        return {};
    }
    data::StaticForm piece;
    piece.id = derived(in.dungeonId,
                       kPieceFormBase + static_cast<u64>(anchor.piece));
    piece.editorId =
        in.dungeonName + "_" +
        in.bake.pieces[static_cast<size_t>(anchor.piece)].name;
    piece.displayName = piece.editorId;
    piece.model = (*in.pieceMeshAsset)(anchor.piece);
    piece.material = stagePieceMaterial(st);
    piece.collides =
        in.bake.pieces[static_cast<size_t>(anchor.piece)].collides;
    piece.snapToGround = false;
    st.stage.ensure(data::StaticForm::staticTypeInfo(), piece.id,
                    piece.editorId);
    st.stage.live(in.forms, piece);
    st.stage.setAll(piece);
    return piece.id;
}

// A ladder: its own FurnitureForm — the height is the form's — over the
// mesh the bake made for it.
core::Guid stageLadderForm(Staging& st, const BakeAnchor& anchor, size_t i) {
    const DungeonStageInputs& in = st.in;
    if (!in.pieceMeshAsset || anchor.piece < 0) {
        return {};
    }
    const core::Guid wood = stagePieceMaterial(st);

    gameplay::FurnitureForm ladder;
    ladder.id = derived(in.dungeonId, kLadderFormBase + i);
    std::snprintf(st.editorId, sizeof(st.editorId), "%s_ladder_form_%zu",
                  in.dungeonName.c_str(), i);
    ladder.editorId = st.editorId;
    ladder.displayName = "Echelle";
    ladder.category = "ladder";
    ladder.interaction = "ladder";
    ladder.model = (*in.pieceMeshAsset)(anchor.piece);
    ladder.material = wood;
    ladder.climbHeight = anchor.halfExtents.y;
    st.stage.ensure(gameplay::FurnitureForm::staticTypeInfo(), ladder.id,
                    ladder.editorId);
    st.stage.live(in.forms, ladder);
    st.stage.setAll(ladder);
    return ladder.id;
}

// The indexed anchor families (bake.populateAnchors), instantiated from
// the palette per kAnchorEmits in table (= enum) order. An anchor whose
// slot resolves to no form is skipped, and whatever an earlier Accept
// staged at its index is disabled.
void stageIndexedAnchors(Staging& st) {
    const DungeonStageInputs& in = st.in;
    const Vec3 unit { 1.0f };
    for (const AnchorEmit& row : kAnchorEmits) {
        if (!row.indexed) {
            continue;
        }
        const vector<BakeAnchor> family = in.bake.anchorsOf(row.kind);
        core::Guid patrolMarker;
        for (size_t i = 0; i < family.size(); ++i) {
            BakeAnchor anchor = family[i];
            core::Guid base;
            if (row.kind == AnchorKind::PatrolPoint) {
                if (!patrolMarker.isValid()) {
                    patrolMarker = stagePatrolMarker(st);
                }
                base = patrolMarker;
            } else if (row.kind == AnchorKind::Water) {
                base = stageWaterForm(st, anchor, i);
                anchor.position.y -= anchor.halfExtents.y;
            } else if (row.kind == AnchorKind::Ladder) {
                base = stageLadderForm(st, anchor, i);
            } else if (row.kind == AnchorKind::Piece) {
                base = stagePieceForm(st, anchor);
            } else {
                base = in.palette.at(anchor.slot);
            }
            const core::Guid ref = derived(in.dungeonId, row.refBase + i);
            if (!base.isValid()) {
                disableReference(st, ref);
                continue;
            }
            stageAnchored(st, anchor, ref, base, row.tag, i, unit);
        }
    }
}

// Disables one contiguous guid family past its new end.
void disablePast(Staging& st, u64 base, size_t from) {
    for (size_t i = from;
         disableReference(st, derived(st.in.dungeonId, base + i)); ++i) {
    }
}

// A re-Accept can shrink a family (fewer enemies, fewer cells): the
// shipped records past the new count would linger with their OLD
// layout's positions. Disable them, live + session, scanning each
// contiguous guid family past its new end.
void disableLeftovers(Staging& st, const vector<BakeAnchor>& levers) {
    const DungeonStageInputs& in = st.in;
    disablePast(st, kCellRefBase, in.bake.cellMeshes.size());
    disablePast(st, kTorchRefBase, in.bake.torches.size());
    for (const AnchorEmit& row : kAnchorEmits) {
        if (row.indexed) {
            disablePast(st, row.refBase, in.bake.countOf(row.kind));
        }
    }
    disablePast(st, kInMarkerBase, in.anchors.size());
    disablePast(st, kOutMarkerBase, in.anchors.size());
    disablePast(st, kDoorInRefBase, in.anchors.size());
    disablePast(st, kDoorOutRefBase, in.anchors.size());
    // Levers are keyed by lockId, not by index: sweep a bounded id range
    // and disable any lever (and its derived barrier) no current lock owns.
    const AnchorEmit& leverEmit = anchorEmit(AnchorKind::Lever);
    for (u64 id = 0; id < 64; ++id) {
        bool owned = false;
        for (const auto& lever : levers) {
            owned = owned || lever.lockId == id;
        }
        if (owned) {
            continue;
        }
        const core::Guid leverRef =
            derived(in.dungeonId, leverEmit.refBase + id);
        if (disableReference(st, leverRef)) {
            disableReference(st, barrierForLever(leverRef));
        }
    }
}

} // namespace

DungeonPalette paletteOf(const DungeonKit& kit) {
    // Slot = 1 + the SpawnRole's index: the bake's default pools.
    DungeonPalette palette;
    palette.forms = { core::Guid {}, kit.barrier, kit.lever, kit.chest,
                      kit.oreItem,   kit.enemy,   kit.enemy, kit.npc };
    return palette;
}

core::Guid barrierForLever(const core::Guid& leverReference) {
    return core::Guid::combine(leverReference,
                               core::Guid { 1, 0x6261727269657231ull });
}

core::Guid dungeonCellMeshGuid(const core::Guid& dungeonId, i32 cx, i32 cz) {
    const u64 key = (static_cast<u64>(static_cast<u32>(cx)) << 32) |
                    static_cast<u64>(static_cast<u32>(cz));
    return core::Guid::combine(dungeonId,
                               core::Guid { key, 0x636D657368617373ull });
}

core::Guid dungeonPieceMeshGuid(const core::Guid& dungeonId, i32 piece) {
    return core::Guid::combine(
        dungeonId,
        core::Guid { static_cast<u64>(piece), 0x7069656365617373ull });
}

core::Guid dungeonNavGuid(const core::Guid& dungeonId) {
    return core::Guid::combine(dungeonId,
                               core::Guid { 1, 0x6E76676173736574ull });
}

core::Guid dungeonDoorMeshGuid(const core::Guid& dungeonId) {
    return core::Guid::combine(dungeonId,
                               core::Guid { 3, 0x646F6F726C656166ull });
}

core::Guid dungeonEntranceMeshGuid(const core::Guid& dungeonId) {
    return core::Guid::combine(dungeonId,
                               core::Guid { 2, 0x656E7472616E6365ull });
}

DungeonStageResult stageDungeonRecords(const DungeonStageInputs& in) {
    DungeonStageResult result;
    if (in.bake.empty()) {
        return result;
    }
    Staging st { in, data::RecordStager { in.session, in.forms }, {},
                 in.bake.cellSize, {}, 0 };

    stageWorldspace(st, result);
    stageCaverns(st, result);
    stageTorches(st, result);
    stageNav(st, result);
    stageDoors(st, result);
    stageEntranceDressing(st);
    const vector<BakeAnchor> levers = in.bake.anchorsOf(AnchorKind::Lever);
    stageLocks(st, levers);
    stageIndexedAnchors(st);
    disableLeftovers(st, levers);

    LOG_INFO("Dungeon '{}': staged {} cells, {} torches, {} anchors, "
             "{} locks, {} enemies, {} resources, {} props, {} waters, "
             "{} patrols ({} leftovers disabled, live + session)",
             in.dungeonName, result.cellCount, result.torchCount,
             in.anchors.size(), levers.size(),
             in.bake.countOf(AnchorKind::EnemySpawn),
             in.bake.countOf(AnchorKind::Resource),
             in.bake.countOf(AnchorKind::Prop),
             in.bake.countOf(AnchorKind::Water),
             in.bake.countOf(AnchorKind::PatrolPoint), st.leftovers);
    return result;
}

DungeonStageResult stageDungeonRecords(
    data::EditSession& session, data::FormDatabase& forms, WorldModel& model,
    const dungeon::DungeonBakeResult& bake, const core::Guid& dungeonId,
    const str& dungeonName,
    const std::function<core::Guid(i32 cx, i32 cz)>& cellMeshAsset,
    const core::Guid& navAsset, const vector<DungeonAnchor>& anchors,
    const DungeonKit& kit, const core::Guid& doorModel,
    const core::Guid& doorMaterial) {
    const DungeonPalette palette = paletteOf(kit);
    return stageDungeonRecords(DungeonStageInputs {
        session, forms, model, bake, dungeonId, dungeonName, cellMeshAsset,
        navAsset, anchors, palette, nullptr, doorModel, doorMaterial });
}

} // namespace world
