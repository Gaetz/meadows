#include "engine/dungeon/DungeonBake.hpp"

#include <cmath>
#include <optional>
#include <string>

#include "engine/core/DetMath.hpp"
#include "engine/core/Rng.hpp"
#include "engine/dungeon/DungeonKit.hpp"
#include "engine/dungeon/DungeonStages.hpp"
#include "engine/dungeon/MeshExtract.hpp"

namespace dungeon {

DungeonBakeResult bakeDungeon(const DungeonParams& params) {
    DungeonBakeResult result;

    // One master seed drives every stage through fixed offsets: re-baking
    // with the same params replays the exact dungeon.
    MissionParams mission = params.mission;
    mission.seed = params.seed;
    CarveParams carve = params.carve;
    carve.seed = params.seed ^ 0xD4C3B2A1u;

    result.mission = buildMissionGraph(mission);

    // Nav-validated embedding: carve + nav bake + anchors are cheap next to
    // the mesh pass, so an embedding whose walkable grid breaks the
    // invariant is re-rolled with a new space seed (deterministic
    // schedule).
    std::optional<DensityField> field;
    bool navOk = false;
    u32 layouts = 0;
    for (u32 navAttempt = 0; navAttempt < 16 && !navOk; ++navAttempt) {
        ++layouts;
        SpaceParams space = params.space;
        space.seed = (params.seed ^ 0x51A9E37Bu) + navAttempt * 0x9E3779B9u;
        result.space = buildSpaceGraph(result.mission, space);
        if (result.space.empty()) {
            continue;
        }
        field.emplace(buildCarvePlan(result.space, carve));
        result.boundsMin = field->boundsMin();
        result.boundsMax = field->boundsMax();
        result.navGrid = bakeNavGrid(
            [&field](const Vec3& p) { return field->sample(p); },
            field->boundsMin(), field->boundsMax(), params.navCellSize,
            params.navMinClearance, field->margin());

        const Station& entrance = result.space.stations[result.space.entrance];
        result.entranceDir = result.space.entranceDir;
        result.entrancePos = entrance.floor +
                             result.entranceDir * (entrance.radius - 1.2f) +
                             Vec3 { 0.0f, 0.3f, 0.0f };

        // A sight line is checked like the walkability: blocked, the
        // layout is re-rolled — for the first half of the attempts; past
        // that, a dungeon without its view beats no dungeon.
        const bool viewsOk =
            navAttempt >= 8 ||
            clearSights(result.space, *field) == result.space.sights.size();
        navOk = viewsOk &&
                navValidates(result.space, result.navGrid, result.entrancePos,
                             laddersOf(result.space, carve));
    }
    if (!navOk) {
        return DungeonBakeResult {}; // caller retunes params
    }

    core::Rng populateRng(params.seed ^ 0xE11E31E5u);
    populateAnchors(result, params, populateRng, *field);
    placeTorches(result, params, *field);
    placeTimber(result, params);
    core::Rng kitRng(params.seed ^ 0x4B1754A7u);
    placeKit(result, params, *field, kitRng);

    // Ladders: one mesh per distinct height (to the quarter meter), one
    // anchor per ladder.
    for (const Ladder& ladder : laddersOf(result.space, carve)) {
        const f32 height = std::ceil(ladder.height * 4.0f) * 0.25f;
        const str name = "ladder_" + std::to_string(
                                          static_cast<i32>(height * 100.0f));
        i32 piece = -1;
        for (size_t i = 0; i < result.pieces.size(); ++i) {
            piece = result.pieces[i].name == name ? static_cast<i32>(i)
                                                  : piece;
        }
        if (piece < 0) {
            piece = static_cast<i32>(result.pieces.size());
            result.pieces.push_back({ name, ladderMesh(height) });
        }
        DungeonBakeResult::Anchor anchor;
        anchor.kind = AnchorKind::Ladder;
        anchor.position = ladder.foot;
        anchor.yawDeg = glm::degrees(
            dmath::atan2(ladder.facing.x, ladder.facing.z));
        anchor.halfExtents = { 0.0f, ladder.height, 0.0f };
        anchor.piece = piece;
        result.anchors.push_back(anchor);
    }

    const DensityFn densityFn = [&field](const Vec3& p) {
        return field->sample(p);
    };

    // Chunk the carved bounds by world cell; vertical extent rides in one
    // chunk per cell (the interior streamer loads whole XZ columns anyway).
    const f32 cell = params.cellSize;
    const i32 cx0 = static_cast<i32>(std::floor(field->boundsMin().x / cell));
    const i32 cz0 = static_cast<i32>(std::floor(field->boundsMin().z / cell));
    const i32 cx1 = static_cast<i32>(std::floor(field->boundsMax().x / cell));
    const i32 cz1 = static_cast<i32>(std::floor(field->boundsMax().z / cell));
    for (i32 cz = cz0; cz <= cz1; ++cz) {
        for (i32 cx = cx0; cx <= cx1; ++cx) {
            const Vec3 lo { static_cast<f32>(cx) * cell,
                            field->boundsMin().y - 2.0f,
                            static_cast<f32>(cz) * cell };
            const Vec3 hi { static_cast<f32>(cx + 1) * cell,
                            field->boundsMax().y + 2.0f,
                            static_cast<f32>(cz + 1) * cell };
            render::MeshData mesh;
            if (params.carve.built) {
                BlockParams block = params.block;
                block.seed = params.seed;
                mesh = extractBlockMesh(densityFn, lo, hi, block);
                occludeMesh(mesh, *field);
            } else {
                mesh = extractChunkMesh(densityFn, lo, hi, params.voxelSize);
                shadeMesh(mesh, *field, result.space, params.shade,
                          params.seed);
            }
            if (mesh.vertices.empty()) {
                continue;
            }
            // Re-base on the cell corner: the emitted reference carries the
            // corner as its position, so the mesh loads as an ordinary
            // static prop.
            const Vec3 corner { static_cast<f32>(cx) * cell, 0.0f,
                                static_cast<f32>(cz) * cell };
            for (render::MeshVertex& v : mesh.vertices) {
                v.position -= corner;
            }
            result.cellMeshes.push_back({ cx, cz, std::move(mesh) });
        }
    }
    result.cellSize = params.cellSize;
    result.built = params.carve.built;

    result.metrics = measureMission(result.mission);
    measureSpace(result.metrics, result.navGrid, densityFn, field->margin());
    result.metrics.layouts = layouts;
    result.metrics.spaces = static_cast<u32>(result.space.spaces.size());
    result.metrics.sights = static_cast<u32>(result.space.sights.size());
    result.metrics.sightsClear = clearSights(result.space, *field);
    for (const Link& link : result.space.links) {
        result.metrics.bridges += link.via == LinkKind::Bridge ? 1 : 0;
    }
    for (const DungeonBakeResult::CellMesh& cellMesh : result.cellMeshes) {
        result.metrics.triangles +=
            static_cast<u32>(cellMesh.mesh.indices.size()) / 3;
    }
    return result;
}

} // namespace dungeon
