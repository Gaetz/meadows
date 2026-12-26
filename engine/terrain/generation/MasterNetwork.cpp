#include "engine/terrain/generation/MasterNetwork.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <future>
#include <mutex>
#include <unordered_map>

#include <glm/glm.hpp>

#include "engine/core/DiskCache.hpp"
#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/reflect/Fields.hpp"
#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/FluvialErosion.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/PoiPlan.hpp"
#include "engine/terrain/generation/WorldLayer.hpp"

namespace render::terraingen {

namespace {

// Process-level memo of computeMasterNetwork (the B5 plan's promised
// memoization): the routing is a pure function, and since the fleuve
// imprint every stage-1 bake asks for the SAME super cells, recomputing
// them per window multiplied the bake cost (measured +17 s/tile — 9
// stage-1 windows x ~4 cells x ~0.5 s). A hit requires EXACT parameter
// equality (memcmp / field compare) — equal inputs make the cached pure
// result correct by construction; padding-driven false misses only cost
// a recompute. Thread-safe: bake workers share it.


// Memo identity by the params HASH (world, rhythm, POI, zones, macro,
// network params): a byte comparison of the param structs compared
// their padding too (indeterminate on the stack: every fresh copy
// missed the memo and recomputed a super cell, 0.2-3 s each — the
// headless tests ran for hours) and could not see past the archetype
// table's heap buffer.
struct NetworkMemo {
    u64 paramsHash { 0 };
    MasterNetwork net;
};
// An entry stands from the moment its first caller sets out to make it:
// the bake's workers ask for the same super cell together, and the ones
// that come while it is being made wait for it instead of making it
// again (a cold continent made 98 networks for 27 distinct ones).
struct NetworkEntry {
    u64 paramsHash { 0 };
    std::shared_future<sptr<const NetworkMemo>> memo;
};
std::mutex gNetworkMemoMutex;
std::unordered_map<u64, vector<NetworkEntry>> gNetworkMemo;

// Course smoothing (E8/E8b): a box average over ~5 nodes (640 m)
// first — the D8 trace walks in AXIS/DIAGONAL legs several cells
// long, and a one-node Chaikin round-off is invisible against a
// 100 m-wide imprinted channel (measured on relief.png: angular
// flat-bottomed canals, bead-shaped stamps on dense zigzags) — then
// one Chaikin pass for the residual corners. Endpoints stay EXACT
// (the head's core ownership, the confluence junction); surfaces
// re-monotonized after — the imprint's reprofile expects them
// non-increasing.
void boxSmoothCourse(MasterRiver& river) {
    const size_t n = river.nodes.size();
    if (n < 5) {
        return;
    }
    vector<MasterNode> out = river.nodes;
    for (size_t k = 1; k + 1 < n; ++k) {
        const size_t lo = k >= 2 ? k - 2 : 0;
        const size_t hi = glm::min(k + 2, n - 1);
        f32 sx = 0.0f;
        f32 sz = 0.0f;
        f32 count = 0.0f;
        for (size_t j = lo; j <= hi; ++j) {
            sx += river.nodes[j].x;
            sz += river.nodes[j].z;
            count += 1.0f;
        }
        out[k].x = sx / count;
        out[k].z = sz / count;
    }
    river.nodes = std::move(out);
}

void chaikinSmooth(MasterRiver& river) {
    if (river.nodes.size() < 3) {
        return;
    }
    vector<MasterNode> out;
    out.reserve(river.nodes.size() * 2);
    out.push_back(river.nodes.front());
    for (size_t k = 0; k + 1 < river.nodes.size(); ++k) {
        const MasterNode& a = river.nodes[k];
        const MasterNode& b = river.nodes[k + 1];
        const auto mixNode = [&](f32 t) {
            MasterNode m;
            m.x = glm::mix(a.x, b.x, t);
            m.z = glm::mix(a.z, b.z, t);
            m.surface = glm::mix(a.surface, b.surface, t);
            m.area = glm::mix(a.area, b.area, t);
            m.qArea = glm::mix(a.qArea, b.qArea, t);
            m.depth = glm::mix(a.depth, b.depth, t);
            m.flags = t < 0.5f ? a.flags : b.flags;
            m.headType = a.headType;
            return m;
        };
        if (k > 0) {
            out.push_back(mixNode(0.25f));
        }
        if (k + 2 < river.nodes.size()) {
            out.push_back(mixNode(0.75f));
        }
    }
    out.push_back(river.nodes.back());
    for (size_t k = 1; k < out.size(); ++k) {
        out[k].surface = glm::min(out[k].surface, out[k - 1].surface);
    }
    river.nodes = std::move(out);
}

MasterNetwork computeMasterNetworkUncached(
    const ProceduralControls& controls, const MacroParams& macro,
    const MasterNetworkParams& params, i32 superX, i32 superZ);

// ---- the disk cache ------------------------------------------------
std::mutex gCacheDirMutex;
WorldCacheDirFn gCacheDirOf;

u64 networkFileKey(const ProceduralControls& controls,
                   const MacroParams& macro,
                   const MasterNetworkParams& params) {
    // Every input of computeMasterNetwork, by the params' own keys
    // (controls = seed + world + zones + rhythm + POI plan), and the
    // continent's format version: the controls are CODE as much as
    // params (a kernel shape, a zone placement) and that bump is the
    // one signal that the code moved — without it a network cached
    // under an older plan fed every continent re-cook after it
    // (measured: one network file outlived three changes of the plan
    // code).
    core::Fnv64 h;
    h.mix(hashKey(controls.params()));
    h.mix(hashKey(macro));
    h.mix(hashKey(params));
    h.mix(kContinentFormatVersion);
    const u32 version = 3; // the file format below (MNW3: qArea,
                           // depth, flags, headType on the node)
    h.mix(version);
    return h.value;
}

std::filesystem::path networkFilePath(const std::filesystem::path& dir,
                                      u64 key, i32 superX, i32 superZ) {
    char name[96];
    std::snprintf(name, sizeof(name), "network_%d_%d_%016llx.bin", superX,
                  superZ, static_cast<unsigned long long>(key));
    return dir / name;
}

bool readNetworkFile(const std::filesystem::path& path, MasterNetwork& out) {
    std::ifstream file { path, std::ios::binary };
    if (!file) {
        return false;
    }
    char magic[4];
    file.read(magic, 4);
    if (!file || std::memcmp(magic, "MNW3", 4) != 0) {
        return false;
    }
    f32 originX = 0.0f, originZ = 0.0f, texel = 0.0f;
    u32 n = 0, riverCount = 0;
    file.read(reinterpret_cast<char*>(&originX), sizeof(originX));
    file.read(reinterpret_cast<char*>(&originZ), sizeof(originZ));
    file.read(reinterpret_cast<char*>(&texel), sizeof(texel));
    file.read(reinterpret_cast<char*>(&n), sizeof(n));
    file.read(reinterpret_cast<char*>(&riverCount), sizeof(riverCount));
    if (!file || n == 0 || riverCount > 100000) {
        return false;
    }
    out.grid = GridSpec { originX, originZ, texel, n };
    out.rivers.clear();
    out.rivers.reserve(riverCount);
    for (u32 r = 0; r < riverCount; ++r) {
        MasterRiver river;
        u8 sea = 0;
        u32 nodes = 0;
        file.read(reinterpret_cast<char*>(&sea), sizeof(sea));
        file.read(reinterpret_cast<char*>(&nodes), sizeof(nodes));
        if (!file || nodes > 1000000) {
            return false;
        }
        river.reachesSea = sea != 0;
        river.nodes.resize(nodes);
        file.read(reinterpret_cast<char*>(river.nodes.data()),
                  static_cast<std::streamsize>(nodes * sizeof(MasterNode)));
        if (!file) {
            return false;
        }
        out.rivers.push_back(std::move(river));
    }
    core::touchCached(path); // the game's sweep takes the longest unused
    return true;
}

void writeNetworkFile(const std::filesystem::path& path,
                      const MasterNetwork& net) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream file { tmp, std::ios::binary | std::ios::trunc };
        if (!file) {
            return;
        }
        file.write("MNW3", 4);
        const u32 n = net.grid.n;
        const u32 riverCount = static_cast<u32>(net.rivers.size());
        file.write(reinterpret_cast<const char*>(&net.grid.originX),
                   sizeof(f32));
        file.write(reinterpret_cast<const char*>(&net.grid.originZ),
                   sizeof(f32));
        file.write(reinterpret_cast<const char*>(&net.grid.texelSize),
                   sizeof(f32));
        file.write(reinterpret_cast<const char*>(&n), sizeof(n));
        file.write(reinterpret_cast<const char*>(&riverCount),
                   sizeof(riverCount));
        for (const MasterRiver& river : net.rivers) {
            const u8 sea = river.reachesSea ? 1 : 0;
            const u32 nodes = static_cast<u32>(river.nodes.size());
            file.write(reinterpret_cast<const char*>(&sea), sizeof(sea));
            file.write(reinterpret_cast<const char*>(&nodes), sizeof(nodes));
            file.write(reinterpret_cast<const char*>(river.nodes.data()),
                       static_cast<std::streamsize>(nodes *
                                                    sizeof(MasterNode)));
        }
    }
    // A concurrent writer of the same file loses the race harmlessly.
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
    }
}

sptr<const NetworkMemo> masterNetworkFor(const ProceduralControls& controls,
                                         const MacroParams& macro,
                                         const MasterNetworkParams& params,
                                         i32 superX, i32 superZ) {
    const u64 key = (static_cast<u64>(controls.params().seed) << 32) ^
                    (static_cast<u64>(static_cast<u32>(superX)) << 16) ^
                    static_cast<u64>(static_cast<u32>(superZ));
    const u64 paramsHash = networkFileKey(controls, macro, params);
    std::promise<sptr<const NetworkMemo>> made;
    {
        std::unique_lock<std::mutex> lock { gNetworkMemoMutex };
        vector<NetworkEntry>& entries = gNetworkMemo[key];
        for (const NetworkEntry& entry : entries) {
            if (entry.paramsHash == paramsHash) {
                const std::shared_future<sptr<const NetworkMemo>> memo =
                    entry.memo;
                lock.unlock();
                return memo.get();
            }
        }
        entries.push_back({ paramsHash, made.get_future().share() });
    }
    auto memo = std::make_shared<NetworkMemo>();
    memo->paramsHash = paramsHash;
    const std::filesystem::path dir =
        masterNetworkCacheDir(controls.params().seed);
    std::filesystem::path file;
    bool fromDisk = false;
    if (!dir.empty()) {
        file = networkFilePath(dir, paramsHash, superX, superZ);
        fromDisk = readNetworkFile(file, memo->net);
    }
    if (!fromDisk) {
        memo->net = computeMasterNetworkUncached(controls, macro, params,
                                                 superX, superZ);
        if (!file.empty()) {
            writeNetworkFile(file, memo->net);
        }
    }
    made.set_value(memo);
    return memo;
}

} // namespace

MasterNetwork computeMasterNetwork(const ProceduralControls& controls,
                                   const MacroParams& macro,
                                   const MasterNetworkParams& params,
                                   i32 superX, i32 superZ) {
    return masterNetworkFor(controls, macro, params, superX, superZ)->net;
}

void setMasterNetworkCacheDirs(WorldCacheDirFn dirOf) {
    std::lock_guard<std::mutex> lock { gCacheDirMutex };
    gCacheDirOf = std::move(dirOf);
}

void setMasterNetworkCacheDir(const std::filesystem::path& dir) {
    setMasterNetworkCacheDirs([dir](u32) { return dir; });
}

std::filesystem::path masterNetworkCacheDir(u32 worldSeed) {
    std::lock_guard<std::mutex> lock { gCacheDirMutex };
    return gCacheDirOf ? gCacheDirOf(worldSeed) : std::filesystem::path {};
}

namespace {

constexpr u32 kSaltRouteDither = 0xd17e4000u;

MasterNetwork computeMasterNetworkUncached(
    const ProceduralControls& controls, const MacroParams& macro,
    const MasterNetworkParams& params, i32 superX, i32 superZ) {
    MasterNetwork out;
    const f32 originX = params.superOrigin +
                        static_cast<f32>(superX) * params.superRegionSize -
                        params.apron;
    const f32 originZ = params.superOrigin +
                        static_cast<f32>(superZ) * params.superRegionSize -
                        params.apron;
    const f32 span = params.superRegionSize + 2.0f * params.apron;
    const u32 n = static_cast<u32>(std::lround(span / params.texel)) + 1;
    out.grid = GridSpec { originX, originZ, params.texel, n };

    const auto clock0 = std::chrono::steady_clock::now();
    vector<f32> height(out.grid.cells());
    vector<f32> runoff(params.runoffWeights ? out.grid.cells() : 0,
                       1.0f);
    for (u32 row = 0; row < n; ++row) {
        for (u32 col = 0; col < n; ++col) {
            const f32 x = out.grid.x(col);
            const f32 z = out.grid.z(row);
            WorldSample w;
            f32 h = macroHeightAnalytic(controls, macro, x, z, w);
            if (params.routeOnShaped && params.mapGrid.valid) {
                h = applyMapGridShape(controls, macro, params.mapGrid,
                                      x, z, h);
            }
            const size_t i = static_cast<size_t>(row) * n + col;
            height[i] = h;
            if (params.runoffWeights) {
                const f32 cold =
                    1.0f - noise::smoothstep01(params.snowlineTemp,
                                               params.snowlineTemp +
                                                   0.15f,
                                               w.temperature);
                runoff[i] = glm::mix(params.runoffDryMin,
                                     params.runoffWetMax,
                                     glm::clamp(w.moisture, 0.0f,
                                                1.0f)) *
                            (1.0f + params.snowBonus * cold);
            }
        }
    }
    const auto clock1 = std::chrono::steady_clock::now();
    // The ROUTING terrain (E8): the real heights plus the dither
    // micro-relief — receivers meander across the flats; base level
    // (`height` below) and every consumer stay on the real ground.
    vector<f32> routing(out.grid.cells());
    for (u32 row = 0; row < n; ++row) {
        for (u32 col = 0; col < n; ++col) {
            const size_t i = static_cast<size_t>(row) * n + col;
            routing[i] =
                height[i] +
                (noise::fbm(controls.params().seed ^ kSaltRouteDither,
                            out.grid.x(col), out.grid.z(row),
                            1.0f / 1600.0f, 3, 2.0f, 0.5f) -
                 0.5f) *
                    2.0f * params.routeDither;
        }
    }
    vector<f32> epsScale(out.grid.cells());
    for (u32 row = 0; row < n; ++row) {
        for (u32 col = 0; col < n; ++col) {
            epsScale[static_cast<size_t>(row) * n + col] =
                fillEpsJitterAt(out.grid.x(col), out.grid.z(row),
                                controls.params().seed ^ 0x5eedbeefu);
        }
    }
    const vector<f32> filled =
        priorityFloodFill(out.grid, routing, params.seaLevel,
                          params.minSlope, &epsScale);
    const FlowRouting flow =
        routeFlow(out.grid, filled, height, params.seaLevel);
    // The effective-discharge accumulation (qArea) rides a second
    // sweep over the same receiver graph: the LAWS read it, the
    // channel extraction below keeps the raw topographic area.
    const FlowRouting flowQ =
        params.runoffWeights
            ? routeFlow(out.grid, filled, height, params.seaLevel,
                        &runoff)
            : FlowRouting {};
    const vector<f32>& qAreaOf =
        params.runoffWeights ? flowQ.area : flow.area;
    const auto clock2 = std::chrono::steady_clock::now();
    LOG_INFO("master network super ({}, {}) {}x{}: analytic samples "
             "{:.2f} s | flood+route {:.2f} s",
             superX, superZ, n, n,
             std::chrono::duration<f64>(clock1 - clock0).count(),
             std::chrono::duration<f64>(clock2 - clock1).count());

    // Channel cells: effective discharge above the EXTRACTION
    // threshold (rivière gabarit — the tier thresholds slice the
    // course later), on dry ground. Heads = channel cells fed by no
    // channel donor.
    const size_t cells = out.grid.cells();
    vector<u8> channel(cells, 0);
    vector<u8> hasChannelDonor(cells, 0);
    for (size_t i = 0; i < cells; ++i) {
        channel[i] = qAreaOf[i] >= params.riverExtractArea &&
                     height[i] > params.seaLevel;
    }
    for (size_t i = 0; i < cells; ++i) {
        if (channel[i] && flow.receiver[i] != i) {
            hasChannelDonor[flow.receiver[i]] |= channel[i];
        }
    }

    // Ownership: a river belongs to the super cell holding its head —
    // every caller computing this cell gets the same courses.
    const f32 coreMinX = originX + params.apron;
    const f32 coreMinZ = originZ + params.apron;
    const f32 coreMax = params.superRegionSize;
    vector<u8> claimed(cells, 0);
    // Deterministic head order: grid order (row-major), no float sort.
    for (size_t head = 0; head < cells; ++head) {
        if (!channel[head] || hasChannelDonor[head]) {
            continue;
        }
        const f32 hx =
            out.grid.x(static_cast<u32>(head % n));
        const f32 hz =
            out.grid.z(static_cast<u32>(head / n));
        // HALF-OPEN core: a head exactly on the boundary must belong
        // to ONE super cell, or two owners trace it through different
        // windows and publish two truncations of the same river.
        if (hx < coreMinX || hx >= coreMinX + coreMax ||
            hz < coreMinZ || hz >= coreMinZ + coreMax) {
            continue; // apron head: the neighbour cell owns it
        }
        MasterRiver river;
        // The head's typology (E6): born in a flooded basin = a lake
        // outlet; else the head country's climate decides (one world
        // sample per head — a handful per super cell).
        u32 headType = static_cast<u32>(RiverHeadType::Spring);
        if (filled[head] - height[head] > params.lakeDepth) {
            headType = static_cast<u32>(RiverHeadType::LakeOutlet);
        } else {
            const WorldSample w =
                worldSampleAt(controls.params().world, hx, hz);
            if (w.temperature < params.glacierTemp) {
                headType = static_cast<u32>(RiverHeadType::Glacier);
            } else if (w.temperature < params.neveTemp) {
                headType = static_cast<u32>(RiverHeadType::Neve);
            }
        }
        size_t i = head;
        while (true) {
            const u32 col = static_cast<u32>(i % n);
            const u32 row = static_cast<u32>(i / n);
            const u32 flags = filled[i] - height[i] > params.lakeDepth
                                  ? kMasterNodeLake
                                  : 0u;
            river.nodes.push_back({ out.grid.x(col), out.grid.z(row),
                                    filled[i], flow.area[i], qAreaOf[i],
                                    glm::max(filled[i] - height[i], 0.0f),
                                    flags, headType });
            if (claimed[i]) {
                break; // joined an earlier course (confluence)
            }
            claimed[i] = 1;
            const u32 r = flow.receiver[i];
            if (r == i) {
                river.reachesSea = height[i] <= params.seaLevel + 0.5f;
                break; // base level: sea or window rim
            }
            if (height[r] <= params.seaLevel) {
                river.reachesSea = true;
                break;
            }
            i = r;
        }
        if (river.nodes.size() >= 4) {
            boxSmoothCourse(river);
            boxSmoothCourse(river);
            chaikinSmooth(river);
            out.rivers.push_back(std::move(river));
        }
    }
    return out;
}

} // namespace

vector<MasterRiver> masterRiversNear(const ProceduralControls& controls,
                                     const MacroParams& macro,
                                     const MasterNetworkParams& params,
                                     f32 minX, f32 minZ, f32 maxX,
                                     f32 maxZ) {
    vector<MasterRiver> out;
    // A neighbour cell's course runs up to `apron` past its own core:
    // widen the cell range by it, or a map smaller than a super-cell
    // misses the tail its neighbour imprints (a fleuve on one side of a
    // line, nothing on the other).
    const f32 reach = params.apron;
    const i32 sx0 = static_cast<i32>(std::floor(
        (minX - reach - params.superOrigin) / params.superRegionSize));
    const i32 sx1 = static_cast<i32>(std::floor(
        (maxX + reach - params.superOrigin) / params.superRegionSize));
    const i32 sz0 = static_cast<i32>(std::floor(
        (minZ - reach - params.superOrigin) / params.superRegionSize));
    const i32 sz1 = static_cast<i32>(std::floor(
        (maxZ + reach - params.superOrigin) / params.superRegionSize));
    // The super cells not memoized yet compute IN PARALLEL (each is a
    // pure function: ~100 k analytic samples, 0.2-3 s): a cold bake
    // or load pays one cell's time, not the sum. Duplicates in the
    // memo are impossible (one task per cell).
    {
        // One thread asked for: the cells run in turn, at the wait.
        const std::launch policy = core::parallelLimit().load() == 1
                                       ? std::launch::deferred
                                       : std::launch::async;
        vector<std::future<void>> tasks;
        for (i32 sz = sz0; sz <= sz1; ++sz) {
            for (i32 sx = sx0; sx <= sx1; ++sx) {
                tasks.push_back(std::async(policy, [&, sx, sz] {
                    (void)masterNetworkFor(controls, macro, params, sx, sz);
                }));
            }
        }
        for (auto& task : tasks) {
            task.wait();
        }
    }
    for (i32 sz = sz0; sz <= sz1; ++sz) {
        for (i32 sx = sx0; sx <= sx1; ++sx) {
            // Through the memo: the shared network is read in place,
            // only the touching courses are copied out.
            const auto memo =
                masterNetworkFor(controls, macro, params, sx, sz);
            for (const MasterRiver& river : memo->net.rivers) {
                bool touches = false;
                for (const MasterNode& node : river.nodes) {
                    if (node.x >= minX && node.x <= maxX &&
                        node.z >= minZ && node.z <= maxZ) {
                        touches = true;
                        break;
                    }
                }
                if (touches) {
                    out.push_back(river);
                }
            }
        }
    }
    return out;
}

MasterBedProfile reprofileMasterCourse(const MasterRiver& river,
                                       const MasterImprintParams& imprint,
                                       f32 seaLevel) {
    MasterBedProfile bed;
    const size_t count = river.nodes.size();
    if (count == 0) {
        return bed;
    }
    // Downstream lower-only walk with a minimum gradient: the
    // flood-flat stretches of the routed surface become a bed that
    // FLOWS instead of ponding.
    bed.surface.resize(count);
    bed.arc.resize(count);
    bed.surface[0] = river.nodes[0].surface;
    bed.arc[0] = 0.0f;
    for (size_t k = 1; k < count; ++k) {
        const f32 dist = dmath::hypot(river.nodes[k].x - river.nodes[k - 1].x,
                                    river.nodes[k].z - river.nodes[k - 1].z);
        bed.arc[k] = bed.arc[k - 1] + dist;
        bed.surface[k] = glm::max(
            glm::min(bed.surface[k - 1] - imprint.minGradient * dist,
                     river.nodes[k].surface),
            seaLevel - 2.0f);
    }
    return bed;
}

void imprintMasterChannels(const GridSpec& sim, MacroResult& macro,
                           vector<f32>& extraKeep,
                           const ProceduralControls& controls,
                           const MacroParams& macroParams,
                           const MasterNetworkParams& network,
                           const MasterImprintParams& imprint,
                           const RiverWidthLaw& law) {
    const f32 simMaxX =
        sim.originX + static_cast<f32>(sim.n - 1) * sim.texelSize;
    const f32 simMaxZ =
        sim.originZ + static_cast<f32>(sim.n - 1) * sim.texelSize;
    const auto rivers =
        masterRiversNear(controls, macroParams, network, sim.originX,
                         sim.originZ, simMaxX, simMaxZ);
    const i32 n = static_cast<i32>(sim.n);
    for (const MasterRiver& river : rivers) {
        if (river.nodes.size() < 2) {
            continue;
        }
        const MasterBedProfile bed =
            reprofileMasterCourse(river, imprint, network.seaLevel);
        const vector<f32>& surf = bed.surface;
        for (size_t s = 0; s + 1 < river.nodes.size(); ++s) {
            const MasterNode& a = river.nodes[s];
            const MasterNode& b = river.nodes[s + 1];
            // Width law shared with classifyRivers: the imprinted
            // channel and the promoted ribbon agree by construction.
            // On qArea, floor-free: the head digs its own gabarit.
            const f32 halfA = riverLawHalfWidth(law, a.qArea);
            const f32 halfB = riverLawHalfWidth(law, b.qArea);
            const f32 reach =
                glm::max(halfA, halfB) * imprint.plainFactor +
                sim.texelSize;
            const i32 c0 = static_cast<i32>(
                std::floor((glm::min(a.x, b.x) - reach - sim.originX) /
                           sim.texelSize));
            const i32 c1 = static_cast<i32>(
                std::ceil((glm::max(a.x, b.x) + reach - sim.originX) /
                          sim.texelSize));
            const i32 r0 = static_cast<i32>(
                std::floor((glm::min(a.z, b.z) - reach - sim.originZ) /
                           sim.texelSize));
            const i32 r1 = static_cast<i32>(
                std::ceil((glm::max(a.z, b.z) + reach - sim.originZ) /
                          sim.texelSize));
            const f32 abx = b.x - a.x;
            const f32 abz = b.z - a.z;
            const f32 abLen2 = abx * abx + abz * abz;
            for (i32 row = glm::max(r0, 0);
                 row <= glm::min(r1, n - 1); ++row) {
                for (i32 col = glm::max(c0, 0);
                     col <= glm::min(c1, n - 1); ++col) {
                    const f32 x = sim.x(static_cast<u32>(col));
                    const f32 z = sim.z(static_cast<u32>(row));
                    const f32 t =
                        abLen2 > 0.0f
                            ? glm::clamp(((x - a.x) * abx +
                                          (z - a.z) * abz) /
                                             abLen2,
                                         0.0f, 1.0f)
                            : 0.0f;
                    const f32 px = a.x + abx * t;
                    const f32 pz = a.z + abz * t;
                    const f32 d = dmath::hypot(x - px, z - pz);
                    const f32 halfT = glm::mix(halfA, halfB, t);
                    const f32 plainT = halfT * imprint.plainFactor;
                    if (d >= plainT) {
                        continue;
                    }
                    const f32 surfT =
                        glm::mix(surf[s], surf[s + 1], t);
                    const size_t i =
                        static_cast<size_t>(row) * sim.n +
                        static_cast<size_t>(col);
                    f32 keepT;
                    if (d < halfT) {
                        // The channel: parabolic bed under the
                        // reprofiled surface. min() only — never a dam;
                        // a locally deeper valley keeps its floor.
                        const f32 nd = d / glm::max(halfT, 0.01f);
                        macro.height[i] = glm::min(
                            macro.height[i],
                            surfT -
                                imprint.bedDepth * (1.0f - nd * nd));
                        keepT = imprint.keepChannel;
                    } else {
                        // The alluvial plain: a bounded flatten toward
                        // the waterline — deeper crossings stay GORGES
                        // (only the channel cuts them).
                        const f32 f =
                            (d - halfT) / glm::max(plainT - halfT,
                                                   0.01f);
                        const f32 cap =
                            surfT + imprint.plainLift + f * 6.0f;
                        macro.height[i] = glm::min(
                            macro.height[i],
                            glm::max(cap, macro.height[i] -
                                              imprint.maxPlainCut));
                        keepT = imprint.keepPlain * (1.0f - f);
                    }
                    extraKeep[i] = glm::max(extraKeep[i], keepT);
                    // The course claims its floor for the habitable/
                    // soft-erosion families (future site scoring reads
                    // the same fields).
                    const f32 band =
                        1.0f - glm::clamp((d - halfT) /
                                              glm::max(plainT - halfT,
                                                       0.01f),
                                          0.0f, 1.0f);
                    macro.calm[i] =
                        glm::max(macro.calm[i], 0.8f * band);
                    macro.gentle[i] =
                        glm::max(macro.gentle[i], 0.6f * band);
                }
            }
        }
    }
}

u64 hashKey(const MasterNetworkParams& p) {
    core::Fnv64 h;
    reflect::hashReflected(MasterNetworkParams::staticTypeInfo(), &p, h);
    // Nested spec, by its own key — the only member to keep in step
    // with the struct:
    h.mix(hashKey(p.mapGrid));
    return h.value;
}

u64 hashKey(const MasterImprintParams& p) {
    core::Fnv64 h;
    reflect::hashReflected(MasterImprintParams::staticTypeInfo(), &p, h);
    return h.value;
}

} // namespace render::terraingen
