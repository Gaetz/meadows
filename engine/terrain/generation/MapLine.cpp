#include "MapLine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "engine/core/Log.hpp"
#include "engine/terrain/generation/Finalize.hpp"
#include "engine/terrain/generation/GridOps.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"

namespace render::terraingen {

namespace {

// The line's reading of a window ground: the outlet piercing, the
// extraction, the master network's tiers, then the gates and the lakes.
void readLine(const TileBakeParams& params, const GridSpec& window,
              vector<f32>& ground, f32 mapSize, MapLine& line,
              const std::atomic<bool>* cancel = nullptr);

} // namespace

MapLine computeMapLineOn(const TileBakeParams& params,
                         const std::function<f32(f32, f32)>& groundAt,
                         f32 mapSize, i32 lineIndex, i32 cellCross,
                         bool vertical, f32 texel, f32 depth,
                         const std::atomic<bool>* cancel) {
    MapLine line;
    line.vertical = vertical;
    line.lineAt = static_cast<f32>(lineIndex) * mapSize;
    line.alongMin = static_cast<f32>(cellCross) * mapSize;
    line.length = mapSize;
    const f32 centre = line.alongMin + 0.5f * mapSize;
    const f32 halfAlong = 0.5f * mapSize + depth;
    // A square window (the grids are square): the deeper of the two
    // extents, centred on the segment's middle.
    const f32 half = glm::max(halfAlong, depth);
    GridSpec window;
    window.texelSize = texel;
    window.n = static_cast<u32>(2.0f * half / texel) + 1;
    window.originX = vertical ? line.lineAt - half : centre - half;
    window.originZ = vertical ? centre - half : line.lineAt - half;
    vector<f32> ground(window.cells());
    for (u32 row = 0; row < window.n; ++row) {
        for (u32 col = 0; col < window.n; ++col) {
            ground[static_cast<size_t>(row) * window.n + col] =
                groundAt(window.x(col), window.z(row));
        }
    }
    readLine(params, window, ground, mapSize, line, cancel);
    return line;
}

LineSlice lineSliceOf(const TileBakeParams& params, i32 tx, i32 tz,
                      const FinalizeResult& ground) {
    LineSlice out;
    out.tx = tx;
    out.tz = tz;
    out.spec.texelSize = params.hydroTexelResolved();
    out.spec.originX = static_cast<f32>(tx) * params.tileSize;
    out.spec.originZ = static_cast<f32>(tz) * params.tileSize;
    out.spec.n =
        static_cast<u32>(std::lround(params.tileSize / out.spec.texelSize)) +
        1;
    out.height.resize(out.spec.cells());
    for (u32 row = 0; row < out.spec.n; ++row) {
        for (u32 col = 0; col < out.spec.n; ++col) {
            out.height[static_cast<size_t>(row) * out.spec.n + col] =
                bilinearWorld(ground.fineSpec, ground.height, out.spec.x(col),
                              out.spec.z(row));
        }
    }
    return out;
}

MapLine computeFineMapLine(const TileBakeParams& params,
                           const ContinentGround& continent,
                           const vector<LineSlice>& slices, f32 mapSize,
                           i32 tilesPerSide, i32 lineIndex, i32 cellCross,
                           bool vertical, const std::atomic<bool>* cancel) {
    const f32 tile = params.tileSize;
    // The slices the line reads: two across (one each side), the
    // segment's own along plus one past each end.
    const i32 crossFirst = lineIndex * tilesPerSide - 1;
    const i32 alongFirst = cellCross * tilesPerSide - 1;
    const i32 alongCount = tilesPerSide + 2;
    vector<const LineSlice*> table(static_cast<size_t>(2 * alongCount),
                                   nullptr);
    for (const LineSlice& slice : slices) {
        const i32 c = (vertical ? slice.tx : slice.tz) - crossFirst;
        const i32 a = (vertical ? slice.tz : slice.tx) - alongFirst;
        if (c >= 0 && c < 2 && a >= 0 && a < alongCount) {
            table[static_cast<size_t>(c * alongCount + a)] = &slice;
        }
    }
    u32 missing = 0;
    for (const LineSlice* slice : table) {
        missing += slice == nullptr;
    }
    const f32 crossMin = static_cast<f32>(crossFirst) * tile;
    const f32 crossMax = crossMin + 2.0f * tile;
    const f32 alongLo = static_cast<f32>(alongFirst) * tile;
    const f32 alongHi = alongLo + static_cast<f32>(alongCount) * tile;
    const f32 sea = params.macro.seaLevel - 50.0f;
    const auto groundAt = [&](f32 x, f32 z) {
        const f32 cross = vertical ? x : z;
        const f32 along = vertical ? z : x;
        const f32 inside = glm::min(glm::min(cross - crossMin, crossMax - cross),
                                    glm::min(along - alongLo, alongHi - along));
        const LineSlice* slice = nullptr;
        if (inside > 0.0f) {
            const i32 c = glm::clamp(
                static_cast<i32>(std::floor(cross / tile)) - crossFirst, 0, 1);
            const i32 a = glm::clamp(
                static_cast<i32>(std::floor(along / tile)) - alongFirst, 0,
                alongCount - 1);
            slice = table[static_cast<size_t>(c * alongCount + a)];
        }
        const f32 w = slice ? glm::smoothstep(0.0f, kFineErosionHalo, inside)
                            : 0.0f;
        f32 coarse = sea;
        if (w < 1.0f) {
            continent.heightAt(x, z, coarse);
        }
        return slice ? glm::mix(coarse,
                                bilinearWorld(slice->spec, slice->height, x, z),
                                w)
                     : coarse;
    };
    MapLine line =
        computeMapLineOn(params, groundAt, mapSize, lineIndex, cellCross,
                         vertical, params.hydroTexelResolved(), 0.5f * tile,
                         cancel);
    line.missingSlices = missing;
    return line;
}

bool sameMapLine(const MapLine& a, const MapLine& b, str& what) {
    if (a.gates.size() != b.gates.size()) {
        what = "gate count";
        return false;
    }
    for (size_t i = 0; i < a.gates.size(); ++i) {
        const LineGate& ga = a.gates[i];
        const LineGate& gb = b.gates[i];
        if (ga.along != gb.along || ga.surface != gb.surface ||
            ga.halfWidth != gb.halfWidth || ga.area != gb.area ||
            ga.tier != gb.tier) {
            what = "a gate";
            return false;
        }
    }
    if (a.lakes.size() != b.lakes.size()) {
        what = "lake stretch count";
        return false;
    }
    for (size_t i = 0; i < a.lakes.size(); ++i) {
        if (a.lakes[i].from != b.lakes[i].from ||
            a.lakes[i].to != b.lakes[i].to ||
            a.lakes[i].level != b.lakes[i].level) {
            what = "a lake stretch";
            return false;
        }
    }
    if (a.basins.size() != b.basins.size()) {
        what = "basin count";
        return false;
    }
    for (size_t i = 0; i < a.basins.size(); ++i) {
        if (a.basins[i].level != b.basins[i].level ||
            a.basins[i].cells != b.basins[i].cells ||
            a.basins[i].mask != b.basins[i].mask) {
            what = "a basin";
            return false;
        }
    }
    return true;
}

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
    readLine(params, window, ground, mapSize, line);
    return line;
}

namespace {

void readLine(const TileBakeParams& params, const GridSpec& window,
              vector<f32>& ground, f32 mapSize, MapLine& line,
              const std::atomic<bool>* cancel) {
    const bool vertical = line.vertical;
    const f32 lineAt = line.lineAt;
    HydrologyParams hydrology = params.hydrology;
    hydrology.seaLevel = params.macro.seaLevel;
    const vector<f32> pre = ground;
    pierceLakeOutlets(window, ground, hydrology, nullptr, cancel);
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return; // the bake discards the line
    }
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
                  return l.along < r.along ||
                         (l.along == r.along &&
                          (l.x < r.x || (l.x == r.x && l.z < r.z)));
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
    // The basins of the band: any natural lake with water within
    // overlapMargin of the segment (the strip both maps publish).
    const f32 band = params.overlapMargin;
    for (const Lake& lake : hydro.lakes) {
        if (lake.dug || lake.mask.empty()) {
            continue;
        }
        bool inBand = false;
        for (u32 mr = 0; mr < lake.maskHeight && !inBand; ++mr) {
            for (u32 mc = 0; mc < lake.maskWidth; ++mc) {
                if (!lake.mask[static_cast<size_t>(mr) * lake.maskWidth +
                               mc]) {
                    continue;
                }
                const f32 x = lake.minX + static_cast<f32>(mc) * lake.maskTexel;
                const f32 z = lake.minZ + static_cast<f32>(mr) * lake.maskTexel;
                const f32 cross = vertical ? x : z;
                const f32 along = vertical ? z : x;
                if (std::abs(cross - lineAt) <= band &&
                    along >= line.alongMin - band &&
                    along <= line.alongMin + mapSize + band) {
                    inBand = true;
                    break;
                }
            }
        }
        if (inBand) {
            line.basins.push_back(lake);
        }
    }
}

} // namespace

vector<MapLine> computeMapLines(const TileBakeParams& params,
                                const ContinentGround& continent,
                                f32 mapSize, i32 mapX, i32 mapZ) {
    const f32 texel = continent.grid.texelSize;
    return {
        computeMapLine(params, continent, mapSize, mapX, mapZ, true, texel),
        computeMapLine(params, continent, mapSize, mapX + 1, mapZ, true,
                       texel),
        computeMapLine(params, continent, mapSize, mapZ, mapX, false, texel),
        computeMapLine(params, continent, mapSize, mapZ + 1, mapX, false,
                       texel),
    };
}

vector<GateStamp> buildGateStamps(const TileBakeParams& params,
                                  const vector<MapLine>& lines,
                                  const std::function<f32(f32, f32)>& fineAt) {
    constexpr f32 kSeatReach = 48.0f; // the talweg search, along the line
    constexpr f32 kSeatStep = 2.0f;
    constexpr f32 kSeatDepth = 0.3f;  // the water over its talweg
    constexpr f32 kBedUnder = 0.5f;   // the notch floor under the water
    // What a notch may open over its talweg: a sill of the fine ground
    // inside the band, not a wall.
    constexpr f32 kSillAllowance = 8.0f;
    // No notch near a segment's ends: there the band of the crossing
    // line is shared with the maps of the next segment, which do not
    // carry this line's gates. The course passes on the natural ground,
    // at the place and the level the gate still gives both neighbours.
    const f32 cornerClear = 2.0f * params.overlapMargin + 64.0f;
    vector<GateStamp> stamps;
    for (const MapLine& line : lines) {
        for (const LineGate& gate : line.gates) {
            const bool nearEnd =
                gate.along < line.alongMin + cornerClear ||
                gate.along > line.alongMin + line.length - cornerClear;
            // No notch under a line lake: the band there is held full.
            bool underLake = false;
            for (const Lake& basin : line.basins) {
                underLake = underLake || basin.covers(gate.x, gate.z);
            }
            if (underLake) {
                continue;
            }
            // The talweg: the lowest fine ground on the line near the
            // crossing; its place is the centroid of the samples within
            // half a metre of it (continuous in the ground, so two
            // grounds a centimetre apart place it the same).
            f32 floor = 1.0e30f;
            for (f32 o = -kSeatReach; o <= kSeatReach; o += kSeatStep) {
                const f32 a = gate.along + o;
                floor = glm::min(floor, line.vertical ? fineAt(line.lineAt, a)
                                                      : fineAt(a, line.lineAt));
            }
            f64 sum = 0.0, weight = 0.0;
            for (f32 o = -kSeatReach; o <= kSeatReach; o += kSeatStep) {
                const f32 a = gate.along + o;
                const f32 h = line.vertical ? fineAt(line.lineAt, a)
                                            : fineAt(a, line.lineAt);
                const f32 w = glm::max(floor + 0.5f - h, 0.0f);
                sum += static_cast<f64>(w) * a;
                weight += w;
            }
            const f32 along =
                weight > 0.0 ? static_cast<f32>(sum / weight) : gate.along;
            GateStamp stamp;
            stamp.x = line.vertical ? line.lineAt : along;
            stamp.z = line.vertical ? along : line.lineAt;
            stamp.dirX = line.vertical ? 1.0f : 0.0f;
            stamp.dirZ = line.vertical ? 0.0f : 1.0f;
            stamp.halfLength = params.overlapMargin;
            stamp.surface = glm::min(gate.surface, floor + kSeatDepth);
            stamp.bed = stamp.surface - kBedUnder;
            stamp.halfWidth = gate.halfWidth;
            stamp.bandHalf = glm::clamp(gate.halfWidth * 1.6f, 6.0f, 48.0f);
            stamp.maxCut =
                nearEnd ? 0.0f : floor - stamp.bed + kSillAllowance;
            if (nearEnd) {
                stamp.surface = floor + kSeatDepth;
            }
            stamp.area = gate.area;
            stamp.tier = gate.tier;
            stamps.push_back(stamp);
        }
    }
    return stamps;
}

namespace {

bool basinsOverlap(const Lake& a, const Lake& b) {
    if (a.minX > b.maxX || b.minX > a.maxX || a.minZ > b.maxZ ||
        b.minZ > a.maxZ) {
        return false;
    }
    for (u32 mr = 0; mr < a.maskHeight; ++mr) {
        for (u32 mc = 0; mc < a.maskWidth; ++mc) {
            if (a.mask[static_cast<size_t>(mr) * a.maskWidth + mc] &&
                b.covers(a.minX + static_cast<f32>(mc) * a.maskTexel,
                         a.minZ + static_cast<f32>(mr) * a.maskTexel)) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

vector<Lake> lineBasins(const vector<MapLine>& lines) {
    vector<Lake> basins;
    for (const MapLine& line : lines) {
        for (const Lake& basin : line.basins) {
            bool merged = false;
            for (Lake& kept : basins) {
                if (!basinsOverlap(kept, basin)) {
                    continue;
                }
                merged = true;
                if (std::abs(kept.level - basin.level) > 0.05f) {
                    LOG_WARN("map lines: a basin read at {:.2f} m by one "
                             "line and {:.2f} m by another, near ({:.0f}, "
                             "{:.0f})",
                             kept.level, basin.level, basin.minX, basin.minZ);
                }
                if (basin.level < kept.level) {
                    kept = basin;
                }
                break;
            }
            if (!merged) {
                basins.push_back(basin);
            }
        }
    }
    return basins;
}

Lake holdLineBasin(const TileBakeParams& params, const Lake& basin,
                   const GridSpec& window, const vector<f32>& ground,
                   f32 mapMinX, f32 mapMinZ, f32 mapSize) {
    Lake held;
    held.level = basin.level;
    held.catchment = basin.catchment;
    held.maskTexel = window.texelSize;
    const GridSpec::CellRange range =
        window.cellRange(basin.minX, basin.minZ, basin.maxX, basin.maxZ);
    const i32 last = static_cast<i32>(window.n) - 1;
    const i32 r0 = glm::max(range.r0, 0), r1 = glm::min(range.r1, last);
    const i32 c0 = glm::max(range.c0, 0), c1 = glm::min(range.c1, last);
    if (r0 > r1 || c0 > c1) {
        return held;
    }
    const auto wet = [&](i32 row, i32 col) {
        const f32 x = window.x(static_cast<u32>(col));
        const f32 z = window.z(static_cast<u32>(row));
        if (!basin.covers(x, z)) {
            return false;
        }
        const f32 inside =
            glm::min(glm::min(x - mapMinX, mapMinX + mapSize - x),
                     glm::min(z - mapMinZ, mapMinZ + mapSize - z));
        if (inside <= params.overlapMargin) {
            return true; // the band and beyond: the line's footprint
        }
        return ground[static_cast<size_t>(row) * window.n +
                      static_cast<size_t>(col)] <= basin.level + 0.5f;
    };
    i32 wr0 = r1 + 1, wr1 = r0 - 1, wc0 = c1 + 1, wc1 = c0 - 1;
    for (i32 row = r0; row <= r1; ++row) {
        for (i32 col = c0; col <= c1; ++col) {
            if (wet(row, col)) {
                wr0 = glm::min(wr0, row);
                wr1 = glm::max(wr1, row);
                wc0 = glm::min(wc0, col);
                wc1 = glm::max(wc1, col);
            }
        }
    }
    if (wr0 > wr1) {
        return held;
    }
    held.minX = window.x(static_cast<u32>(wc0));
    held.maxX = window.x(static_cast<u32>(wc1));
    held.minZ = window.z(static_cast<u32>(wr0));
    held.maxZ = window.z(static_cast<u32>(wr1));
    held.maskWidth = static_cast<u32>(wc1 - wc0 + 1);
    held.maskHeight = static_cast<u32>(wr1 - wr0 + 1);
    held.mask.assign(static_cast<size_t>(held.maskWidth) * held.maskHeight, 0);
    for (i32 row = wr0; row <= wr1; ++row) {
        for (i32 col = wc0; col <= wc1; ++col) {
            if (wet(row, col)) {
                held.mask[static_cast<size_t>(row - wr0) * held.maskWidth +
                          static_cast<size_t>(col - wc0)] = 1;
                ++held.cells;
            }
        }
    }
    return held;
}

} // namespace render::terraingen
