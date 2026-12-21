#include "game/scenes/MapDungeons.hpp"

#include <cmath>

#include <imgui.h>

#include "data/forms/DungeonForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/plugins/EditSession.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "engine/core/Clock.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/core/Log.hpp"
#include "engine/dungeon/NavGrid.hpp"
#include "engine/render/MeshCache.hpp"
#include "engine/terrain/TerrainNoise.hpp"
#include "world/dungeon/DungeonRecords.hpp"
#include "world/worldspace/WorldForms.hpp"
#include "world/worldspace/WorldModel.hpp"

namespace game {

namespace {

constexpr const char* kKindNames[] = { "cave", "mine", "ice cave", "crypt",
                                       "barrow" };
constexpr const char* kStateNames[] = { "planned", "baking", "ready",
                                        "no layout" };

f32 flatDistance(const render::terraingen::DungeonSite& site, const Vec3& p) {
    return std::hypot(site.x - p.x, site.z - p.z);
}

} // namespace

void MapDungeons::setPlan(sptr<const world::MapDungeonPlan> plan) {
    if (plan == plan_) {
        return;
    }
    plan_ = std::move(plan);
    entries_.assign(plan_ ? plan_->dungeons.size() : 0, Entry {});
    // A bake of the previous map still in flight lands under a generation
    // nobody waits for.
    ++generation_;
    baking_ = false;
}

world::DungeonThemeBuild MapDungeons::buildOf(const Context& ctx,
                                              u32 index) const {
    const world::MapDungeon& dungeon = plan_->dungeons[index];
    const auto* theme = ctx.forms.find<data::DungeonThemeForm>(dungeon.theme);
    return theme ? world::buildDungeonTheme(ctx.forms, *theme,
                                            dungeon.site.seed)
                 : world::DungeonThemeBuild {};
}

i32 MapDungeons::indexOf(const core::Guid& id) const {
    if (plan_) {
        for (size_t i = 0; i < plan_->dungeons.size(); ++i) {
            if (plan_->dungeons[i].id == id) {
                return static_cast<i32>(i);
            }
        }
    }
    return -1;
}

i32 MapDungeons::nearest(const Vec3& focus) const {
    i32 best = -1;
    f32 bestDistance = 0.0f;
    if (plan_) {
        for (size_t i = 0; i < plan_->dungeons.size(); ++i) {
            const f32 d = flatDistance(plan_->dungeons[i].site, focus);
            if (best < 0 || d < bestDistance) {
                best = static_cast<i32>(i);
                bestDistance = d;
            }
        }
    }
    return best;
}

vector<data::FormHandle> MapDungeons::update(const Context& ctx,
                                             const Vec3& focus) {
    vector<data::FormHandle> cells;
    if (!plan_) {
        return cells;
    }
    Done done;
    while (done_->tryPop(done)) {
        if (done.generation != generation_) {
            continue;
        }
        baking_ = false;
        const data::FormHandle cell = stage(ctx, std::move(done));
        if (cell.isValid()) {
            cells.push_back(cell);
        }
    }
    if (!enabled || baking_) {
        return cells;
    }
    // One at a time, the nearest first: a bake is seconds of a worker.
    i32 next = -1;
    f32 nextDistance = range;
    for (size_t i = 0; i < entries_.size(); ++i) {
        const f32 d = flatDistance(plan_->dungeons[i].site, focus);
        if (entries_[i].state == State::Planned && d < nextDistance &&
            ctx.groundResident(plan_->dungeons[i].site.x,
                               plan_->dungeons[i].site.z)) {
            next = static_cast<i32>(i);
            nextDistance = d;
        }
    }
    if (next < 0) {
        return cells;
    }
    const u32 index = static_cast<u32>(next);
    entries_[index].state = State::Baking;
    baking_ = true;
    const auto work = [build = buildOf(ctx, index), queue = done_,
                       jobs = ctx.jobs, generation = generation_, index] {
        if (jobs && jobs->isStopping()) {
            return; // abandonable at shutdown
        }
        const core::TimePoint start = core::clockNow();
        Done out;
        out.generation = generation;
        out.index = index;
        out.result = dungeon::bakeDungeon(build.params);
        out.palette = build.palette;
        out.entrance = build.entrance;
        out.bakeMs = static_cast<f32>(core::millisecondsSince(start));
        queue->push(std::move(out));
    };
    if (ctx.jobs) {
        ctx.jobs->enqueue(work);
    } else {
        work();
    }
    return cells;
}

bool MapDungeons::ensure(const Context& ctx, u32 index,
                         vector<data::FormHandle>* cells) {
    if (!plan_ || index >= entries_.size()) {
        return false;
    }
    if (entries_[index].state == State::Staged) {
        return true;
    }
    if (entries_[index].state == State::Failed) {
        return false;
    }
    // A worker may be on this very dungeon: its result is dropped when it
    // lands (the entry is no longer waiting for it).
    const bool wasBaking = entries_[index].state == State::Baking;
    const world::DungeonThemeBuild build = buildOf(ctx, index);
    const core::TimePoint start = core::clockNow();
    Done done;
    done.generation = generation_;
    done.index = index;
    done.result = dungeon::bakeDungeon(build.params);
    done.palette = build.palette;
    done.entrance = build.entrance;
    done.bakeMs = static_cast<f32>(core::millisecondsSince(start));
    const data::FormHandle cell = stage(ctx, std::move(done));
    if (wasBaking) {
        baking_ = false;
    }
    if (cell.isValid() && cells) {
        cells->push_back(cell);
    }
    return entries_[index].state == State::Staged;
}

data::FormHandle MapDungeons::stage(const Context& ctx, Done&& done) {
    Entry& entry = entries_[done.index];
    if (entry.state == State::Staged) {
        return {}; // staged meanwhile by ensure()
    }
    const world::MapDungeon& dungeon = plan_->dungeons[done.index];
    entry.bakeMs = done.bakeMs;
    if (done.result.empty()) {
        entry.state = State::Failed;
        LOG_WARN("Map dungeons: '{}' has no layout (seed {})", dungeon.name,
                 dungeon.site.seed);
        return {};
    }
    const auto* space = static_cast<const world::WorldspaceForm*>(
        ctx.forms.get(ctx.worldspace));
    if (!space) {
        entry.state = State::Failed;
        return {};
    }
    const core::TimePoint start = core::clockNow();
    // The way in settles on the gentle ground nearest its site — on the
    // baked ground, so that it stands at the same place every session. A
    // dungeon asked for before its ground landed (a save made inside it)
    // keeps the planned spot.
    render::terraingen::DungeonSite site = dungeon.site;
    if (ctx.groundResident(site.x, site.z)) {
        if (!render::terraingen::settleDungeonSite(
                site,
                [&](f32 x, f32 z) {
                    return render::terrain::height(ctx.terrain, x, z);
                },
                ctx.wetAt)) {
            LOG_WARN("Map dungeons: no gentle ground near '{}' — its way in "
                     "stands on the least steep spot",
                     dungeon.name);
        }
    } else {
        LOG_WARN("Map dungeons: '{}' staged before its ground was resident "
                 "— its way in stands at the planned spot",
                 dungeon.name);
    }
    const Vec3 facing { std::sin(site.theta), 0.0f, std::cos(site.theta) };
    world::DungeonAnchor anchor;
    anchor.doorPos = { site.x,
                       render::terrain::height(ctx.terrain, site.x, site.z),
                       site.z };
    anchor.yawDeg = glm::degrees(std::atan2(facing.x, facing.z));
    anchor.onGround = true;
    anchor.dressing = world::dungeonEntranceMeshGuid(dungeon.id);
    const data::FormHandle cell = ctx.model.materializeCell(
        ctx.forms, ctx.worldspace,
        static_cast<i32>(std::floor(site.x / space->cellSize)),
        static_cast<i32>(std::floor(site.z / space->cellSize)));
    const data::Form* cellForm = ctx.forms.get(cell);
    if (!cellForm) {
        entry.state = State::Failed;
        return {};
    }
    anchor.cell = cellForm->id;

    // The nav grid is read from a file when one travels in.
    const str navName = dungeon.name + ".nvg";
    std::error_code errc;
    std::filesystem::create_directories(ctx.cacheDir, errc);
    if (dungeon::writeNvgFile(ctx.cacheDir / navName, done.result.navGrid,
                              dungeon::kDungeonBakeVersion)) {
        ctx.assetDb.add(world::dungeonNavGuid(dungeon.id), ctx.cacheDir,
                        navName);
    } else {
        LOG_WARN("Map dungeons: could not write {} — the creatures of '{}' "
                 "will not find their way",
                 (ctx.cacheDir / navName).string(), dungeon.name);
    }

    // The leaf of both doors: the kit's, at the measure of the doorway.
    const core::Guid doorModel = world::dungeonDoorMeshGuid(dungeon.id);
    const core::Guid doorMaterial;
    const std::function<core::Guid(i32, i32)> cellAsset = [&](i32 cx, i32 cz) {
        return world::dungeonCellMeshGuid(dungeon.id, cx, cz);
    };
    const std::function<core::Guid(i32)> pieceAsset = [&](i32 piece) {
        return world::dungeonPieceMeshGuid(dungeon.id, piece);
    };
    const vector<world::DungeonAnchor> anchors { anchor };
    // Played, never exported: the drafts of this session are thrown away.
    data::EditSession scratch { ctx.forms, ctx.types };
    const world::DungeonStageResult staged =
        world::stageDungeonRecords(world::DungeonStageInputs {
            scratch, ctx.forms, ctx.model, done.result, dungeon.id,
            dungeon.name, cellAsset, world::dungeonNavGuid(dungeon.id),
            anchors, done.palette, &pieceAsset, doorModel, doorMaterial,
            /*doorOfKit=*/true });

    // The meshes last: the stage read the bake, the cache takes it.
    entry.triangles = 0;
    for (auto& cellMesh : done.result.cellMeshes) {
        entry.triangles += static_cast<u32>(cellMesh.mesh.indices.size() / 3);
        ctx.meshCache.injectProcedural(
            world::dungeonCellMeshGuid(dungeon.id, cellMesh.cx, cellMesh.cz),
            std::move(cellMesh.mesh));
    }
    for (size_t i = 0; i < done.result.pieces.size(); ++i) {
        ctx.meshCache.injectProcedural(
            world::dungeonPieceMeshGuid(dungeon.id, static_cast<i32>(i)),
            std::move(done.result.pieces[i].mesh));
    }
    ctx.meshCache.injectProcedural(
        anchor.dressing, dungeon::entranceMesh(done.entrance, site.seed));
    ctx.meshCache.injectProcedural(
        doorModel, dungeon::doorMesh(done.entrance.doorParams(), site.seed));

    entry.state = State::Staged;
    entry.door = anchor.doorPos;
    entry.facing = facing;
    entry.arrival = staged.insideArrivalRefs.empty()
                        ? core::Guid {}
                        : staged.insideArrivalRefs[0];
    entry.stageMs = static_cast<f32>(core::millisecondsSince(start));
    LOG_INFO("Map dungeons: '{}' ready at ({:.0f}, {:.0f}) — baked in "
             "{:.0f} ms, staged in {:.0f} ms, {} cell(s), {} triangles",
             dungeon.name, site.x, site.z, entry.bakeMs, entry.stageMs,
             staged.cellCount, entry.triangles);
    return cell;
}

vector<MapDungeons::Mark> MapDungeons::marks(
    const std::set<core::Guid>& visited) const {
    vector<Mark> out;
    if (!plan_) {
        return out;
    }
    for (size_t i = 0; i < plan_->dungeons.size(); ++i) {
        const world::MapDungeon& dungeon = plan_->dungeons[i];
        const Entry& entry = entries_[i];
        const bool ready = entry.state == State::Staged;
        const bool been = visited.contains(dungeon.id);
        out.push_back(
            { ready ? entry.door.x : dungeon.site.x,
              ready ? entry.door.z : dungeon.site.z,
              std::to_string(i) + "  " +
                  kKindNames[static_cast<size_t>(dungeon.site.kind)] + ", " +
                  (been ? "visited"
                        : kStateNames[static_cast<size_t>(entry.state)]),
              been });
    }
    return out;
}

str MapDungeons::describe(const Vec3& focus) const {
    if (!plan_) {
        return "no dungeon on this map (not baked, or no theme asks for one)";
    }
    str out;
    for (size_t i = 0; i < plan_->dungeons.size(); ++i) {
        const world::MapDungeon& dungeon = plan_->dungeons[i];
        char line[160];
        std::snprintf(line, sizeof(line), "%s%zu %s %s at %.0f %.0f, %.0f m, %s",
                      i == 0 ? "" : " | ", i,
                      kKindNames[static_cast<size_t>(dungeon.site.kind)],
                      dungeon.name.c_str(), dungeon.site.x, dungeon.site.z,
                      flatDistance(dungeon.site, focus),
                      kStateNames[static_cast<size_t>(entries_[i].state)]);
        out += line;
    }
    return out;
}

void MapDungeons::drawPanelSection(const Vec3& focus) {
    if (!ImGui::CollapsingHeader("Dungeons of the map",
                                 ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    if (!plan_) {
        ImGui::TextDisabled("No baked map with dungeons here.");
        return;
    }
    ImGui::Checkbox("Make the near ones ready", &enabled);
    ImGui::SliderFloat("Within (m)", &range, 100.0f, 2000.0f, "%.0f");
    for (size_t i = 0; i < plan_->dungeons.size(); ++i) {
        const world::MapDungeon& dungeon = plan_->dungeons[i];
        const Entry& entry = entries_[i];
        ImGui::TextDisabled(
            "%zu  %-8s %-26s %5.0f m  %s", i,
            kKindNames[static_cast<size_t>(dungeon.site.kind)],
            dungeon.name.c_str(), flatDistance(dungeon.site, focus),
            kStateNames[static_cast<size_t>(entry.state)]);
        if (entry.state == State::Staged) {
            ImGui::SameLine();
            ImGui::TextDisabled("(%.1f s bake, %.0f ms stage, %u tris)",
                                entry.bakeMs * 0.001f, entry.stageMs,
                                entry.triangles);
        }
    }
}

} // namespace game
