#include "game/scenes/MapController.hpp"

#include <algorithm>
#include <cstdio>

#include "data/forms/FormQuery.hpp"
#include "data/forms/LocForms.hpp"
#include "engine/core/Clock.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/core/Log.hpp"
#include "engine/ui/UiSystem.hpp"
#include "game/MapBaker.hpp"
#include "game/ScreenStack.hpp"
#include "world/worldspace/WorldForms.hpp"

namespace game {

namespace {

// [cpp-tuning] Raster resolution (square). The world extent is padded to
// a square too, so one texel = the same meters on both axes and markers
// keep their aspect.
constexpr u32 kMapRasterSize = 512;

str pct(f32 value01) {
    char text[16];
    std::snprintf(text, sizeof(text), "%.2f", value01 * 100.0f);
    return text;
}

} // namespace

const world::WorldspaceForm* MapController::exteriorWorldspace(
    const MapContext& ctx) const {
    // The map always shows the exterior overworld: indoors, fall back to
    // it (the raster stays useful, the marker hides).
    const data::FormHandle handle =
        ctx.interior ? ctx.overworld : ctx.activeWorldspace;
    const data::Form* form = ctx.forms.get(handle);
    if (!form) {
        return nullptr;
    }
    return ctx.forms.find<world::WorldspaceForm>(form->id);
}

MapOverlay MapController::gatherOverlay(const MapContext& ctx,
                                        const world::WorldspaceForm& space,
                                        bool activeMap) const {
    MapOverlay overlay;
    const str fallbackName =
        ctx.texts ? str { ctx.texts->get("ui.map.village") }
                  : str { "Village" };
    const str hamletName =
        ctx.texts ? str { ctx.texts->get("ui.map.hamlet") } : str { "Hamlet" };

    // The records first: an exported or authored map names its own
    // settlements and a mod may have moved them. A sandbox map shares
    // the one Overworld record, so its records are never the active
    // map's — it reads the sidecar.
    if (!activeMap) {
        data::forEach<world::SettlementForm>(
            ctx.forms, [&](const world::SettlementForm& site) {
                if (site.worldspace == space.id) {
                    const bool hamlet = site.kind == "hamlet";
                    overlay.sites.push_back(
                        { site.displayName.empty()
                              ? (hamlet ? hamletName : fallbackName)
                              : site.displayName,
                          site.position.x, site.position.z, hamlet });
                }
            });
        data::forEach<world::PathForm>(
            ctx.forms, [&](const world::PathForm& path) {
                if (path.worldspace != space.id) {
                    return;
                }
                auto points = data::collectChildren<world::PathPointForm>(
                    ctx.forms, path.id);
                std::sort(points.begin(), points.end(),
                          [](const auto* a, const auto* b) {
                              return a->index < b->index;
                          });
                vector<Vec2> line;
                line.reserve(points.size());
                for (const world::PathPointForm* point : points) {
                    line.push_back({ point->position.x, point->position.z });
                }
                (path.tier == static_cast<i32>(render::terraingen::PathTier::Sentier)
                     ? overlay.sentiers
                     : overlay.paths)
                    .push_back(std::move(line));
            });
        if (!overlay.empty()) {
            return overlay;
        }
    }
    if (ctx.mapDir.empty()) {
        return overlay;
    }
    vector<render::terraingen::Village> villages;
    vector<render::terraingen::MapPath> paths;
    if (!readMapSettlements(ctx.mapDir, villages, paths)) {
        return overlay;
    }
    for (const render::terraingen::Village& village : villages) {
        overlay.sites.push_back({ village.hamlet ? hamletName : fallbackName,
                                  village.x, village.z, village.hamlet });
    }
    for (const render::terraingen::MapPath& path : paths) {
        vector<Vec2> line;
        line.reserve(path.points.size());
        for (const Vec3& point : path.points) {
            line.push_back({ point.x, point.z });
        }
        (path.tier == render::terraingen::PathTier::Sentier ? overlay.sentiers : overlay.paths)
            .push_back(std::move(line));
        for (const auto& crossing : path.crossings) {
            using render::terraingen::CrossingKind;
            if (crossing.kind != CrossingKind::Step) { // a brook is stepped over
                overlay.crossings.push_back({ crossing.at.x, crossing.at.z,
                                              crossing.kind == CrossingKind::Bridge });
            }
        }
    }
    return overlay;
}

void MapController::ensureOverlay(const MapContext& ctx,
                                  const world::WorldspaceForm& space,
                                  bool activeMap, i32 mapX, i32 mapZ) {
    if (overlayValid_ && overlayWorldspace_ == space.id &&
        overlayMapX_ == mapX && overlayMapZ_ == mapZ) {
        return;
    }
    overlay_ = gatherOverlay(ctx, space, activeMap);
    overlayWorldspace_ = space.id;
    overlayMapX_ = mapX;
    overlayMapZ_ = mapZ;
    overlayValid_ = true;
}

const MapOverlay* MapController::overlayOf(const MapContext& ctx) {
    const world::WorldspaceForm* space = exteriorWorldspace(ctx);
    if (!space) {
        return nullptr;
    }
    const bool activeMap = ctx.sandboxMap && !ctx.interior;
    ensureOverlay(ctx, *space, activeMap,
                  activeMap ? ctx.mapX : space->mapX,
                  activeMap ? ctx.mapZ : space->mapZ);
    return &overlay_;
}

void MapController::open(const MapContext& ctx) {
    const world::WorldspaceForm* space = exteriorWorldspace(ctx);
    if (!space) {
        LOG_WARN("no exterior worldspace to map");
        return;
    }

    f32 minX = 0.0f;
    f32 maxX = 0.0f;
    f32 minZ = 0.0f;
    f32 maxZ = 0.0f;
    // A bounded map IS its own extent (procedural maps have only
    // implicit cells — no authored bbox to scan); the margin shows the
    // border transitions (range crests, sea arms) in full. The sandbox
    // tells which map is ACTIVE (every procedural map shares the one
    // Overworld record); an authored bounded map carries its own coords.
    const bool useActiveMap = ctx.sandboxMap && !ctx.interior;
    const i32 mapX = useActiveMap ? ctx.mapX : space->mapX;
    const i32 mapZ = useActiveMap ? ctx.mapZ : space->mapZ;
    const f32 mapSize = useActiveMap ? ctx.mapSize : space->mapSize;
    if (useActiveMap || space->bounded) {
        const f32 margin = 1024.0f;
        minX = static_cast<f32>(mapX) * mapSize - margin;
        maxX = static_cast<f32>(mapX + 1) * mapSize + margin;
        minZ = static_cast<f32>(mapZ) * mapSize - margin;
        maxZ = static_cast<f32>(mapZ + 1) * mapSize + margin;
    } else {
        // Extent = bbox of the worldspace's authored cells (the world
        // has no stored bounds) + one cell of margin, padded square.
        i32 minGX = 0, maxGX = 0, minGY = 0, maxGY = 0;
        bool any = false;
        data::forEach<world::CellForm>(
            ctx.forms, [&](const world::CellForm& cell) {
                if (cell.worldspace != space->id) {
                    return;
                }
                if (!any) {
                    minGX = maxGX = cell.gridX;
                    minGY = maxGY = cell.gridY;
                    any = true;
                    return;
                }
                minGX = std::min(minGX, cell.gridX);
                maxGX = std::max(maxGX, cell.gridX);
                minGY = std::min(minGY, cell.gridY);
                maxGY = std::max(maxGY, cell.gridY);
            });
        if (!any) {
            LOG_WARN("worldspace '{}' has no cells — no map",
                     space->editorId);
            return;
        }
        const f32 cellSize = space->cellSize;
        // Cell (gx, gy) spans [gx*cs, (gx+1)*cs) (CellStreamer
        // convention); one margin cell on every side.
        minX = static_cast<f32>(minGX - 1) * cellSize;
        maxX = static_cast<f32>(maxGX + 2) * cellSize;
        minZ = static_cast<f32>(minGY - 1) * cellSize;
        maxZ = static_cast<f32>(maxGY + 2) * cellSize;
    }
    const f32 spanX = maxX - minX;
    const f32 spanZ = maxZ - minZ;
    if (spanX > spanZ) {
        minZ -= (spanX - spanZ) * 0.5f;
        maxZ += (spanX - spanZ) * 0.5f;
    } else if (spanZ > spanX) {
        minX -= (spanZ - spanX) * 0.5f;
        maxX += (spanZ - spanX) * 0.5f;
    }

    // The extent alone places every marker — valid right now, while the
    // pixels may still be baking. terrain stays null in desc_: mapUv
    // never dereferences it, and the worker uses its OWN params copy.
    desc_ = { .terrain = nullptr,
              .minX = minX,
              .minZ = minZ,
              .maxX = maxX,
              .maxZ = maxZ,
              .size = kMapRasterSize };
    extentValid_ = true;

    // The overlay of this map: read once per map, like the raster.
    ensureOverlay(ctx, *space, useActiveMap, mapX, mapZ);

    // Kick the raster to a worker when this exterior isn't the one on
    // screen (first open, worldspace changed) and it isn't already
    // baking. updateOpen() publishes it once done.
    const bool baking = pending_ && pending_->worldspace == space->id &&
                        pending_->mapX == mapX && pending_->mapZ == mapZ;
    const bool shown = hasRaster_ && rasterWorldspace_ == space->id &&
                       rasterMapX_ == mapX && rasterMapZ_ == mapZ;
    if (!shown && !baking) {
        auto job = std::make_shared<AsyncRaster>();
        job->params = ctx.terrain; // deep enough: patches ride an sptr
        job->desc = desc_;
        job->desc.terrain = &job->params;
        job->worldspace = space->id;
        job->mapX = mapX;
        job->mapZ = mapZ;
        job->overlay = overlay_;
        pending_ = job;
        const str spaceName = space->editorId;
        ctx.jobs.enqueue([job, spaceName, jobsRef = &ctx.jobs] {
            if (jobsRef->isStopping()) {
                return; // abandonable at shutdown: never marks done
            }
            core::JobProbe::Scope probe { &jobsRef->probe(), "worldMap" };
            const core::TimePoint start = core::clockNow();
            job->pixels =
                generateMapRaster(job->desc, &jobsRef->stopFlag());
            if (jobsRef->isStopping()) {
                return; // partial raster: never lands
            }
            drawMapOverlay(job->pixels, job->desc, job->overlay);
            LOG_INFO("map raster {}x{} of '{}' ({} x {} m) "
                     "generated in {:.1f} ms",
                     job->desc.size, job->desc.size, spaceName,
                     job->desc.maxX - job->desc.minX,
                     job->desc.maxZ - job->desc.minZ,
                     core::secondsSince(start) * 1000.0);
            job->done.store(true, std::memory_order_release);
        });
    }

    // Door POIs: authored placed references whose base Form is a door and
    // whose cell lives in the mapped worldspace — straight from the
    // resolved records (positions are authored; live entities only exist
    // for RESIDENT cells).
    vector<::ui::UiRow> rows;
    data::forEach<world::ReferenceForm>(
        ctx.forms, [&](const world::ReferenceForm& ref) {
            if (!ref.enabled || ref.prefab.isValid()) {
                return; // disabled, or a prefab TEMPLATE child
            }
            const auto* door =
                ctx.forms.find<world::DoorForm>(ref.baseForm);
            if (!door || door->displayName.empty()) {
                return; // a door without a name is no place on the map
            }
            const auto* cell = ctx.forms.find<world::CellForm>(ref.cell);
            if (!cell || cell->worldspace != space->id) {
                return;
            }
            const Vec2 uv = mapUv(desc_, ref.position.x, ref.position.z);
            ::ui::UiRow row;
            row.id = ref.editorId;
            row.c0 = door->displayName;
            row.c1 = pct(uv.x); // CSS left %
            row.c2 = pct(uv.y); // CSS top %
            rows.push_back(std::move(row));
        });
    // The settlements, by the same mapping; the tag picks the marker style.
    for (size_t i = 0; i < overlay_.sites.size(); ++i) {
        const MapOverlay::Site& site = overlay_.sites[i];
        const Vec2 uv = mapUv(desc_, site.x, site.z);
        ::ui::UiRow row;
        row.id = "settlement-" + std::to_string(i);
        row.c0 = site.name;
        row.c1 = pct(uv.x);
        row.c2 = pct(uv.y);
        row.tag = site.hamlet ? "hamlet" : "village";
        rows.push_back(std::move(row));
    }
    ctx.ui.setRows("map", std::move(rows));

    ctx.ui.setBool("map", "interiorNote", ctx.interior);
    pushMarker(ctx);
    ctx.screenStack.show("map");
}

void MapController::pushMarker(const MapContext& ctx) {
    // Indoors the overworld position is meaningless — hide the marker.
    const bool visible = extentValid_ && !ctx.interior;
    ctx.ui.setBool("map", "playerVisible", visible);
    if (visible) {
        const Vec2 uv = mapUv(desc_, ctx.playerPos.x, ctx.playerPos.z);
        ctx.ui.setNumber("map", "playerX", uv.x * 100.0f);
        ctx.ui.setNumber("map", "playerY", uv.y * 100.0f);
    }
}

void MapController::updateOpen(const MapContext& ctx) {
    // Publish a finished bake — MAIN thread only (setRuntimeTexture
    // releases the old GL texture through RmlUi).
    if (pending_ && pending_->done.load(std::memory_order_acquire)) {
        ctx.ui.setRuntimeTexture("map", pending_->pixels.data(),
                                 pending_->desc.size, pending_->desc.size);
        rasterWorldspace_ = pending_->worldspace;
        rasterMapX_ = pending_->mapX;
        rasterMapZ_ = pending_->mapZ;
        hasRaster_ = true;
        pending_.reset();
    }
    pushMarker(ctx);
}

void MapController::handleEvent(const MapContext& ctx, const str& event) {
    if (event == "mapBack") {
        ctx.screenStack.closeTop();
    }
}

} // namespace game
