#include "engine/terrain/generation/FluvialErosion.hpp"
#include "engine/core/DetMath.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/terrain/generation/FloodHeap.hpp"
#include "engine/terrain/generation/GridOps.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/glm.hpp>
#include "engine/reflect/Fields.hpp"

namespace render::terraingen {

namespace {

bool isBaseLevel(const GridSpec& spec, const vector<f32>& height, u32 col,
                 u32 row, f32 seaLevel) {
    if (col == 0 || row == 0 || col == spec.n - 1 || row == spec.n - 1) {
        return true;
    }
    return height[static_cast<size_t>(row) * spec.n + col] <= seaLevel;
}

} // namespace

vector<f32> priorityFloodFill(const GridSpec& spec,
                              const vector<f32>& height, f32 seaLevel,
                              f32 minSlope,
                              const vector<f32>* epsScale,
                              vector<u32>* order) {
    const i32 n = static_cast<i32>(spec.n);
    const f32 eps = minSlope * spec.texelSize;
    vector<f32> filled(height.size());
    vector<u8> visited(height.size(), 0);
    FloodHeap open { height.size() / 8 + 4 * static_cast<size_t>(spec.n) };
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 0; col < spec.n; ++col) {
            const size_t i = static_cast<size_t>(row) * spec.n + col;
            if (isBaseLevel(spec, height, col, row, seaLevel)) {
                filled[i] = height[i];
                visited[i] = 1;
                open.push(floodKey(filled[i], static_cast<u32>(i)));
            }
        }
    }
    if (order != nullptr) {
        order->clear();
        order->reserve(height.size());
    }
    while (!open.empty()) {
        const u32 iu = static_cast<u32>(open.pop() & 0xffffffffull);
        const f32 level = filled[iu]; // the level it was pushed at
        if (order != nullptr) {
            order->push_back(iu);
        }
        const i32 cx = static_cast<i32>(iu % spec.n);
        const i32 cz = static_cast<i32>(iu / spec.n);
        for (const Neighbour& nb : kNeighbours8) {
            const i32 px = cx + nb.dx;
            const i32 pz = cz + nb.dz;
            if (px < 0 || pz < 0 || px >= n || pz >= n) {
                continue;
            }
            const size_t p =
                static_cast<size_t>(pz) * spec.n + static_cast<size_t>(px);
            if (visited[p]) {
                continue;
            }
            visited[p] = 1;
            const f32 cellEps =
                epsScale ? eps * (*epsScale)[p] : eps;
            filled[p] = glm::max(height[p], level + cellEps);
            open.push(floodKey(filled[p], static_cast<u32>(p)));
        }
    }
    return filled;
}

void priorityFloodLower(const GridSpec& spec, const vector<f32>& height,
                        f32 seaLevel, f32 minSlope,
                        const vector<f32>* epsScale,
                        const vector<u32>& lowered, vector<f32>& filled) {
    const i32 n = static_cast<i32>(spec.n);
    const f32 eps = minSlope * spec.texelSize;
    FloodHeap open { lowered.size() * 4 + 16 };
    // A cut cell's own level, from the levels around it as they stand:
    // an upper bound the spread below then lowers where a neighbour
    // drops too.
    for (const u32 iu : lowered) {
        const i32 cx = static_cast<i32>(iu % spec.n);
        const i32 cz = static_cast<i32>(iu / spec.n);
        f32 level = height[iu];
        if (!isBaseLevel(spec, height, static_cast<u32>(cx),
                         static_cast<u32>(cz), seaLevel)) {
            f32 least = std::numeric_limits<f32>::max();
            for (const Neighbour& nb : kNeighbours8) {
                const i32 px = cx + nb.dx;
                const i32 pz = cz + nb.dz;
                if (px < 0 || pz < 0 || px >= n || pz >= n) {
                    continue;
                }
                least = glm::min(
                    least, filled[static_cast<size_t>(pz) * spec.n +
                                  static_cast<size_t>(px)]);
            }
            const f32 cellEps = epsScale ? eps * (*epsScale)[iu] : eps;
            level = glm::max(height[iu], least + cellEps);
        }
        if (level < filled[iu]) {
            filled[iu] = level;
            open.push(floodKey(level, iu));
        }
    }
    while (!open.empty()) {
        const u64 key = open.pop();
        const u32 iu = static_cast<u32>(key & 0xffffffffull);
        const f32 level = filled[iu];
        if (key != floodKey(level, iu)) {
            continue; // lowered again since it was pushed
        }
        const i32 cx = static_cast<i32>(iu % spec.n);
        const i32 cz = static_cast<i32>(iu / spec.n);
        for (const Neighbour& nb : kNeighbours8) {
            const i32 px = cx + nb.dx;
            const i32 pz = cz + nb.dz;
            if (px < 0 || pz < 0 || px >= n || pz >= n) {
                continue;
            }
            const size_t p =
                static_cast<size_t>(pz) * spec.n + static_cast<size_t>(px);
            if (filled[p] <= level ||
                isBaseLevel(spec, height, static_cast<u32>(px),
                            static_cast<u32>(pz), seaLevel)) {
                continue;
            }
            const f32 cellEps = epsScale ? eps * (*epsScale)[p] : eps;
            const f32 through = glm::max(height[p], level + cellEps);
            if (through < filled[p]) {
                filled[p] = through;
                open.push(floodKey(through, static_cast<u32>(p)));
            }
        }
    }
}

namespace {

// Steepest-descent receivers on the routed surface, a row at a time: a
// cell reads its neighbours' routed level and writes itself.
void steepestReceivers(const GridSpec& spec, const vector<f32>& routed,
                       const vector<f32>& trueHeight, f32 seaLevel,
                       FlowRouting& flow) {
    const i32 n = static_cast<i32>(spec.n);
    core::parallelRows(spec.n, [&](u32 row) {
        const i32 cz = static_cast<i32>(row);
        for (i32 cx = 0; cx < n; ++cx) {
            const size_t i = static_cast<size_t>(cz) * spec.n + cx;
            flow.receiver[i] = static_cast<u32>(i);
            flow.recvDist[i] = spec.texelSize;
            if (isBaseLevel(spec, trueHeight, static_cast<u32>(cx),
                            static_cast<u32>(cz), seaLevel)) {
                continue;
            }
            f32 best = 0.0f;
            for (const Neighbour& nb : kNeighbours8) {
                const i32 px = cx + nb.dx;
                const i32 pz = cz + nb.dz;
                if (px < 0 || pz < 0 || px >= n || pz >= n) {
                    continue;
                }
                const size_t p = static_cast<size_t>(pz) * spec.n +
                                 static_cast<size_t>(px);
                const f32 dist = nb.dist * spec.texelSize;
                const f32 slope = (routed[i] - routed[p]) / dist;
                if (slope > best) {
                    best = slope;
                    flow.receiver[i] = static_cast<u32>(p);
                    flow.recvDist[i] = dist;
                }
            }
        }
    });
}

} // namespace

FlowRouting routeFlow(const GridSpec& spec, const vector<f32>& routed,
                      const vector<f32>& trueHeight, f32 seaLevel,
                      const vector<f32>* runoff, vector<u32>* ascending) {
    const size_t cells = spec.cells();
    const f32 cellArea = spec.texelSize * spec.texelSize;
    FlowRouting flow;
    flow.receiver.resize(cells);
    flow.recvDist.resize(cells);
    if (runoff != nullptr) {
        flow.area.resize(cells);
        for (size_t i = 0; i < cells; ++i) {
            flow.area[i] = cellArea * (*runoff)[i];
        }
    } else {
        flow.area.assign(cells, cellArea);
    }
    steepestReceivers(spec, routed, trueHeight, seaLevel, flow);
    // Process order: routed surface ascending (receivers first — strict,
    // since a receiver is always strictly lower on the routed surface).
    if (ascending != nullptr && ascending->size() == cells) {
        flow.order = std::move(*ascending);
    } else {
        flow.order.resize(cells);
        for (size_t i = 0; i < cells; ++i) {
            flow.order[i] = static_cast<u32>(i);
        }
        std::sort(flow.order.begin(), flow.order.end(), [&](u32 a, u32 b) {
            return routed[a] < routed[b] ||
                   (routed[a] == routed[b] && a < b);
        });
    }
    // Drainage area: descending sweep, donors into receivers.
    for (size_t k = cells; k-- > 0;) {
        const u32 i = flow.order[k];
        if (flow.receiver[i] != i) {
            flow.area[flow.receiver[i]] += flow.area[i];
        }
    }
    return flow;
}

FlowRouting routeFlowUnordered(const GridSpec& spec,
                               const vector<f32>& routed,
                               const vector<f32>& trueHeight, f32 seaLevel) {
    const size_t cells = spec.cells();
    const f32 cellArea = spec.texelSize * spec.texelSize;
    int exponent = 0;
    // The rim is base level and gives nothing: no cell gathers more
    // than the interior and itself.
    const size_t inner = spec.n > 2 ? static_cast<size_t>(spec.n) - 2 : 0;
    const bool exact = inner * inner + 1 < (size_t { 1 } << 24) &&
                       cellArea > 0.0f &&
                       std::frexp(cellArea, &exponent) == 0.5f;
    if (!exact) {
        FlowRouting flow = routeFlow(spec, routed, trueHeight, seaLevel);
        flow.order = {};
        return flow;
    }
    FlowRouting flow;
    flow.receiver.resize(cells);
    flow.recvDist.resize(cells);
    flow.area.assign(cells, cellArea);
    steepestReceivers(spec, routed, trueHeight, seaLevel, flow);
    // Donors into receivers, a cell once all its own donors are in (a
    // receiver is strictly lower on the routed surface: no cycle).
    vector<u8> waiting(cells, 0);
    for (size_t i = 0; i < cells; ++i) {
        if (flow.receiver[i] != i) {
            ++waiting[flow.receiver[i]];
        }
    }
    vector<u32> ready;
    ready.reserve(cells / 4);
    for (size_t i = 0; i < cells; ++i) {
        if (waiting[i] == 0) {
            ready.push_back(static_cast<u32>(i));
        }
    }
    while (!ready.empty()) {
        const u32 i = ready.back();
        ready.pop_back();
        const u32 r = flow.receiver[i];
        if (r != i) {
            flow.area[r] += flow.area[i];
            if (--waiting[r] == 0) {
                ready.push_back(r);
            }
        }
    }
    return flow;
}

FluvialResult erodeFluvial(const GridSpec& spec, const vector<f32>& height,
                           const vector<f32>& uplift,
                           const FluvialParams& params,
                           const vector<f32>* keep,
                           const vector<f32>* erodibility,
                           const vector<f32>* capacityScale,
                           const vector<f32>* maxCut,
                           const std::atomic<bool>* cancel) {
    const size_t cells = spec.cells();
    const f32 cellArea = spec.texelSize * spec.texelSize;
    FluvialResult out;
    out.height = height;

    const bool transport = params.sedimentCapacity > 0.0f;
    if (transport) {
        out.deposit.assign(cells, 0.0f);
    }

    FlowRouting flow;
    vector<f32> routed;
    // World-coordinate epsilon jitter (E8b): on the flats the uniform
    // fill ramp handed the INCISION the queue's scan order — the
    // fastscape carved axis-aligned valleys the water then followed
    // whatever the hydrology's own jitter did (dev report: the start
    // map's erosion and rivers all grid-aligned). Seed-free world
    // hash: windows agree on their overlap.
    vector<f32> epsScale(cells);
    core::parallelRows(spec.n, [&](u32 row) {
        for (u32 col = 0; col < spec.n; ++col) {
            epsScale[static_cast<size_t>(row) * spec.n + col] =
                fillEpsJitterAt(spec.x(col), spec.z(row));
        }
    });
    // The sweeps walk the drainage tree in the routing's order, which
    // jumps all over the grid: between two routings every per-cell term
    // is gathered ONCE into that order (the terms the routing fixes —
    // the stream power, the carrying capacity — computed there), so an
    // iteration reads its arrays front to back and jumps only to a
    // cell's receiver. Same terms, same order of operations as a sweep
    // over the grid arrays.
    struct Cell {
        u32 receiver; // its place in the order (itself: base level)
        f32 height;
        f32 power;    // dt k ks A^m / dx
        f32 lift;     // dt U uplift
        f32 floor;    // the cut budget's floor
    };
    struct Load {
        f32 capacity;    // what the flow carries on
        f32 routed;      // the routing surface
        f32 channelKeep; // the depth a channel keeps under it
        f32 deposit;
    };
    vector<Cell> cell;
    vector<Load> load;
    vector<f32> eroded;   // m removed this iteration (sediment source)
    vector<f32> sediment; // m³ of flux arriving per cell this iteration
    vector<u32> place;    // a grid cell's place in the order
    vector<u32> ascending;
    const auto scatter = [&]() {
        core::parallelRows(static_cast<u32>((cells + 65535) / 65536), [&](u32 block) {
            const size_t end = std::min(cells, (static_cast<size_t>(block) + 1) * 65536);
            for (size_t k = static_cast<size_t>(block) * 65536; k < end; ++k) {
                const u32 i = flow.order[k];
                out.height[i] = cell[k].height;
                if (transport) {
                    out.deposit[i] = load[k].deposit;
                }
            }
        });
    };
    const i32 interval = glm::max(params.routingInterval, 1);
    bool gathered = false;
    for (i32 iter = 0; iter < params.iterations; ++iter) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            break; // shutdown: partial surface, caller discards
        }
        if (iter % interval == 0) {
            if (gathered) {
                scatter();
            }
            // Depression-routed surface: every node can reach base
            // level. Reused for `interval` iterations (see the param).
            // The flood pops its cells in ascending level: the order.
            routed = priorityFloodFill(spec, out.height, params.seaLevel,
                                       params.minSlope, &epsScale, &ascending);
            flow = routeFlow(spec, routed, out.height, params.seaLevel, nullptr,
                             &ascending);
            place.resize(cells);
            cell.resize(cells);
            if (transport) {
                load.resize(cells);
                eroded.resize(cells);
                sediment.resize(cells);
            }
            const u32 blocks = static_cast<u32>((cells + 65535) / 65536);
            core::parallelRows(blocks, [&](u32 block) {
                const size_t end =
                    std::min(cells, (static_cast<size_t>(block) + 1) * 65536);
                for (size_t k = static_cast<size_t>(block) * 65536; k < end; ++k) {
                    place[flow.order[k]] = static_cast<u32>(k);
                }
            });
            core::parallelRows(blocks, [&](u32 block) {
                const size_t end =
                    std::min(cells, (static_cast<size_t>(block) + 1) * 65536);
                for (size_t k = static_cast<size_t>(block) * 65536; k < end; ++k) {
                    const u32 i = flow.order[k];
                    const u32 r = flow.receiver[i];
                    Cell& c = cell[k];
                    c.receiver = place[r];
                    c.height = out.height[i];
                    const f32 ks = erodibility ? (*erodibility)[i] : 1.0f;
                    const f32 areaPower =
                        dmath::pow(flow.area[i], params.areaExponent);
                    c.power = params.dt * params.k * ks * areaPower /
                              flow.recvDist[i];
                    c.lift = params.dt * params.upliftRate * uplift[i];
                    // The budget floors the carve against the INPUT grid.
                    c.floor = maxCut ? height[i] - (*maxCut)[i] : -1.0e30f;
                    if (!transport) {
                        continue;
                    }
                    Load& l = load[k];
                    l.routed = routed[i];
                    l.deposit = out.deposit[i];
                    const f32 slope = glm::max(
                        (routed[i] - routed[r]) / flow.recvDist[i],
                        params.capacitySlopeFloor);
                    const f32 cs = capacityScale ? (*capacityScale)[i] : 1.0f;
                    l.capacity = params.sedimentCapacity * cs * areaPower *
                                 slope * params.dt;
                    l.channelKeep =
                        params.channelKeepCoef > 0.0f &&
                                flow.area[i] > params.channelKeepMinArea
                            ? glm::min(params.channelKeepCoef *
                                           dmath::pow(flow.area[i],
                                                    params.channelKeepExponent),
                                       params.channelKeepMax)
                            : 0.0f;
                }
            });
            gathered = true;
        }
        // Implicit update, ascending: the receiver's NEW height is
        // already known when its donors solve — one O(n) pass down the
        // drainage tree, no CFL limit (Braun & Willett 2013).
        for (size_t k = 0; k < cells; ++k) {
            Cell& c = cell[k];
            if (c.receiver == k) {
                if (transport) {
                    eroded[k] = 0.0f;
                }
                continue; // base level: fixed
            }
            const f32 f = c.power;
            const f32 raised = c.height + c.lift;
            f32 solved = (raised + f * cell[c.receiver].height) / (1.0f + f);
            if (maxCut) {
                solved = glm::max(solved, c.floor);
            }
            if (transport) {
                eroded[k] = glm::max(raised - solved, 0.0f);
            }
            c.height = solved;
        }
        // Sediment sweep, descending (donors before receivers, fixed
        // order — deterministic): flux rides the drainage tree and
        // deposits wherever it exceeds the carrying capacity. Depositing
        // never raises a cell above the routed surface (+slack), so the
        // routing stays drained and lake floors cap below their spill.
        if (transport) {
            std::fill(sediment.begin(), sediment.end(), 0.0f);
            for (size_t k = cells; k-- > 0;) {
                Cell& c = cell[k];
                f32 flux = sediment[k] + eroded[k] * cellArea;
                if (c.receiver == k) {
                    continue; // base level: flux exits (sea/rim)
                }
                Load& l = load[k];
                const f32 excess = flux - l.capacity;
                if (excess > 0.0f) {
                    // Flooded-aware ceiling: deep lake cells keep
                    // lakeKeepDepth of water under the routed surface —
                    // and CHANNELS keep a drainage-scaled depth of their
                    // own: the old ceiling (routed + slack) let every
                    // river aggrade to its waterline and bury itself in
                    // its own sediment; physically a big river keeps its
                    // discharge and exports (the capacity slope-floor
                    // alone was measured toothless — the ceiling is what
                    // plugged the beds).
                    const f32 waterDepth = l.routed - c.height;
                    const f32 keepDepth = glm::max(
                        waterDepth > params.lakeKeepDepth
                            ? params.lakeKeepDepth
                            : 0.0f,
                        l.channelKeep);
                    const f32 ceiling =
                        keepDepth > 0.0f
                            ? l.routed - keepDepth
                            : l.routed + params.depositSlack;
                    const f32 room = glm::max(ceiling - c.height, 0.0f);
                    const f32 d = glm::min(
                        glm::min(excess / cellArea, params.depositMax),
                        room);
                    c.height += d;
                    l.deposit += d;
                    flux -= d * cellArea;
                }
                sediment[c.receiver] += flux;
            }
        }
    }
    if (gathered) {
        scatter();
    }
    out.area = std::move(flow.area);

    if (keep) {
        for (size_t i = 0; i < cells; ++i) {
            out.height[i] =
                glm::mix(out.height[i], height[i], (*keep)[i]);
        }
    }
    return out;
}

u64 hashKey(const FluvialParams& p) {
    core::Fnv64 h;
    reflect::hashReflected(FluvialParams::staticTypeInfo(), &p, h);
    return h.value;
}

} // namespace render::terraingen
