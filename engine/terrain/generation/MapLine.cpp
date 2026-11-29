#include "MapLine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "engine/terrain/generation/Finalize.hpp"
#include "engine/terrain/generation/GridOps.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"

namespace render::terraingen {

MapLine computeMapLine(const TileBakeParams& params,
                       const ContinentGround& continent, f32 mapSize,
                       i32 lineIndex, i32 cellCross, bool vertical,
                       f32 texel) {
    MapLine line;
    line.vertical = vertical;
    line.lineAt = static_cast<f32>(lineIndex) * mapSize;
    line.alongMin = static_cast<f32>(cellCross) * mapSize;
    line.length = mapSize;
    const f32 lineAt = line.lineAt;
    const f32 centre = line.alongMin + 0.5f * mapSize;

    // The continent ground on its own lattice over the window: one map
    // deep on each side, half a map past each end.
    GridSpec coarse;
    coarse.texelSize = continent.grid.texelSize;
    coarse.n = static_cast<u32>(2.0f * mapSize / coarse.texelSize) + 1;
    coarse.originX = vertical ? lineAt - mapSize : centre - mapSize;
    coarse.originZ = vertical ? centre - mapSize : lineAt - mapSize;
    vector<f32> coarseGround(coarse.cells());
    for (u32 row = 0; row < coarse.n; ++row) {
        for (u32 col = 0; col < coarse.n; ++col) {
            f32 h = 0.0f;
            if (!continent.heightAt(coarse.x(col), coarse.z(row), h)) {
                h = params.macro.seaLevel - 50.0f;
                ++line.offContinent;
            }
            coarseGround[static_cast<size_t>(row) * coarse.n + col] = h;
        }
    }

    // The same suite a map's hydrology window runs past its rect: the
    // coarse ground at the routing texel, its drainage-preserving carve,
    // the outlet piercing, the extraction, the master network's tiers.
    GridSpec window = coarse;
    const f32 routing = texel > 0.0f ? texel : params.hydroTexelResolved();
    vector<f32> ground;
    if (routing < coarse.texelSize) {
        window.texelSize = routing;
        window.n = static_cast<u32>(2.0f * mapSize / routing) + 1;
        ground.resize(window.cells());
        for (u32 row = 0; row < window.n; ++row) {
            for (u32 col = 0; col < window.n; ++col) {
                ground[static_cast<size_t>(row) * window.n + col] =
                    bilinearWorld(coarse, coarseGround, window.x(col),
                                  window.z(row));
            }
        }
        if (params.finalize.drainageCarveHalf > 0.0f) {
            carveCoarseDrainage(coarse, coarseGround, window, ground,
                                params.finalize.drainageCarveHalf);
        }
    } else {
        ground = coarseGround;
    }
    HydrologyParams hydrology = params.hydrology;
    hydrology.seaLevel = params.macro.seaLevel;
    const vector<f32> pre = ground;
    pierceLakeOutlets(window, ground, hydrology);
    HydrologyResult hydro = extractHydrology(window, ground, hydrology);

    ProceduralControlParams cp = params.controls;
    cp.seed = params.worldSeed;
    MasterNetworkParams network = params.network;
    network.seaLevel = params.macro.seaLevel;
    network.mapGrid = params.mapGrid;
    network.mapGrid.seed = params.worldSeed;
    network.mapGrid.mapSize = mapSize;
    network.mapGrid.seaLevel = params.macro.seaLevel;
    const f32 span = static_cast<f32>(window.n - 1) * window.texelSize;
    const vector<MasterRiver> master = masterRiversNear(
        ProceduralControls { cp }, params.macro, network, window.originX,
        window.originZ, window.originX + span, window.originZ + span);
    classifyRivers(hydro.rivers, hydrology, params.worldSeed, master);

    for (const River& river : hydro.rivers) {
        for (size_t i = 0; i + 1 < river.points.size(); ++i) {
            const RiverPoint& a = river.points[i];
            const RiverPoint& b = river.points[i + 1];
            const f32 da = (vertical ? a.x : a.z) - lineAt;
            const f32 db = (vertical ? b.x : b.z) - lineAt;
            if ((da < 0.0f) == (db < 0.0f)) {
                continue;
            }
            const f32 t = da / (da - db);
            const f32 along =
                glm::mix(vertical ? a.z : a.x, vertical ? b.z : b.x, t);
            if (along < line.alongMin || along >= line.alongMin + mapSize) {
                continue;
            }
            LineGate gate;
            gate.along = along;
            gate.x = vertical ? lineAt : along;
            gate.z = vertical ? along : lineAt;
            gate.surface = glm::mix(a.surface, b.surface, t);
            gate.halfWidth = glm::mix(a.halfWidth, b.halfWidth, t);
            gate.area = glm::max(a.area, b.area);
            gate.tier = glm::max(a.tier, b.tier);
            gate.bed = bilinearWorld(window, ground, gate.x, gate.z);
            gate.pierce = gate.bed - bilinearWorld(window, pre, gate.x, gate.z);
            line.gates.push_back(gate);
        }
    }
    std::sort(line.gates.begin(), line.gates.end(),
              [](const LineGate& l, const LineGate& r) {
                  return l.along < r.along;
              });

    // Lake stretches, sampled on a fixed world step so the stretch ends
    // do not depend on the routing texel.
    constexpr f32 kLakeStep = 8.0f;
    for (f32 along = line.alongMin; along < line.alongMin + mapSize;
         along += kLakeStep) {
        f32 level = std::numeric_limits<f32>::quiet_NaN();
        for (const Lake& lake : hydro.lakes) {
            if (lake.covers(vertical ? lineAt : along,
                            vertical ? along : lineAt)) {
                level = lake.level;
                break;
            }
        }
        if (std::isnan(level)) {
            continue;
        }
        if (!line.lakes.empty() &&
            along - line.lakes.back().to <= kLakeStep + 0.5f &&
            std::abs(line.lakes.back().level - level) < 0.05f) {
            line.lakes.back().to = along;
        } else {
            line.lakes.push_back({ along, along, level });
        }
    }
    return line;
}

} // namespace render::terraingen
