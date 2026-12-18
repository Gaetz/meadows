#pragma once

#include <atomic>

#include "engine/core/Defines.hpp"
#include "engine/reflect/Reflect.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"

// Stage S2 — fluvial erosion: tectonic uplift + stream-power incision,
// solved with the IMPLICIT scheme of Braun & Willett 2013 ("fastscape",
// the engine under Cordonnier et al. EG 2016). Unconditionally stable at
// large dt, O(n log n) per iteration, and the input is an uplift map —
// which is exactly what the control layer paints/derives. This is what
// turns noise bumps into dendritic ridge-and-valley macro structure.

namespace render::terraingen {

struct FluvialParams {
    // Dissection budget: the macro carries the altitude (the world
    // layer's floor), the erosion sculpts within the per-texel cut
    // budget (`maxCut`) — see docs/PAYSAGE.md §7.5.
    i32 iterations { 48 };
    f32 dt { 1.0f };
    // Stream-power erodibility: dh/dt = -k * A^m * slope, with A in m².
    // Sets the equilibrium slope S = upliftRate / (k * A^m): at A = 1e4 m²
    // these values give S ~ 1.0 (alpine walls), S ~ 0.3 in the big
    // valleys (A ~ 1e5) — real mountains, walkable floors.
    f32 k { 8.0e-2f };
    f32 areaExponent { 0.5f }; // m of A^m
    // Meters of rock raised per iteration where the uplift field is 1:
    // x iterations = what the massif crests regain against the stream
    // power (~70 m at the defaults — the étage carries the altitude).
    f32 upliftRate { 1.5f };
    // Base level: nodes at/below the sea (and the grid rim) are fixed —
    // erosion carves toward them and never below.
    f32 seaLevel { kDefaultSeaLevel };
    // Epsilon slope used by the depression routing so flats drain.
    f32 minSlope { 1.0e-4f };
    // The flood + receiver routing (the expensive O(n log n) part) is
    // recomputed every this many iterations — heights move slowly per
    // step, reusing the drainage tree in between is visually free and
    // ~3x faster end to end.
    i32 routingInterval { 4 };
    // Sediment transport: eroded material rides the flow and DEPOSITS
    // where the carrying capacity Qc = sedimentCapacity * A^m * S * dt
    // (m³/iteration) drops below the incoming flux — flat valley floors,
    // alluvial fans, and lake-entry deltas instead of pure V-carves.
    // Steep slopes have huge capacity, so peaks and dendrites are
    // untouched. 0 = transport-unlimited (pure detachment).
    f32 sedimentCapacity { 1.2f };
    f32 depositMax { 0.35f };   // m deposited per cell per iteration cap
    f32 depositSlack { 0.05f }; // m above the routed surface allowed
    // Slope floor in the capacity: on a flat valley floor S -> 0 killed
    // the carrying capacity — a physical guard, though measured nearly
    // toothless (the routed surface rarely drops under it): the real
    // bed protection is the channel keep below. 0 = legacy (no floor).
    f32 capacitySlopeFloor { 0.002f };
    // Channel keep: deposition may never fill a drainage path closer
    // than coef * A^exponent meters (capped) to its routed waterline —
    // the river-sized sibling of lakeKeepDepth. ~0.35 m at the stream
    // threshold (1.5e5 m²), ~1 m at riviere grade (2e6), capped 3 m on
    // the fleuves: channels stay INCISED through the aggrading floors
    // instead of burying themselves. 0 coef = legacy.
    f32 channelKeepCoef { 0.0018f };
    f32 channelKeepExponent { 0.44f };
    f32 channelKeepMax { 3.0f };
    // Below this drainage area the legacy ceiling applies untouched —
    // floodplains and hollows still aggrade to the waterline; only
    // CHANNELS earn their incision.
    f32 channelKeepMinArea { 1.0e5f };
    // In FLOODED cells deeper than this, deposits stop that far under
    // the water surface: deltas still build at lake entries (shallow
    // cells keep the old ceiling), but sediment can no longer pave a
    // whole basin up to its surface — lakes keep a real floor.
    f32 lakeKeepDepth { 2.0f };

    REFLECT_BEGIN(FluvialParams, void)
        REFLECT_FIELD(iterations)
        REFLECT_FIELD(dt)
        REFLECT_FIELD(k)
        REFLECT_FIELD(areaExponent)
        REFLECT_FIELD(upliftRate)
        REFLECT_FIELD(seaLevel)
        REFLECT_FIELD(minSlope)
        REFLECT_FIELD(routingInterval)
        REFLECT_FIELD(sedimentCapacity)
        REFLECT_FIELD(depositMax)
        REFLECT_FIELD(depositSlack)
        REFLECT_FIELD(capacitySlopeFloor)
        REFLECT_FIELD(channelKeepCoef)
        REFLECT_FIELD(channelKeepExponent)
        REFLECT_FIELD(channelKeepMax)
        REFLECT_FIELD(channelKeepMinArea)
        REFLECT_FIELD(lakeKeepDepth)
    REFLECT_END()
};

u64 hashKey(const FluvialParams& p);

struct FluvialResult {
    vector<f32> height;
    // Final drainage area per texel (m²) on the depression-routed
    // surface — stage S4 extracts rivers from it for free.
    vector<f32> area;
    // Cumulative sediment deposited per texel (m) — alluvium/scree mask
    // material for the finalize masks. Empty when sedimentCapacity is 0.
    vector<f32> deposit;
};

// `height`/`uplift` are spec-sized grids (S1 output). `keep`, if given,
// re-blends each texel toward its INPUT height by [0,1] — how mesa tiers
// survive full stream-power dissection (plateauKeep). `erodibility` and
// `capacityScale`, if given, scale k and the sediment capacity per texel
// (biome character: hard rock vs sediment, cohesive vs loose cover).
// `maxCut`, if given, is the HARD cut budget per texel (m): the implicit
// sweep never solves a cell below its input height minus the budget —
// the donors of a floored receiver resolve against the floored value,
// so a knickpoint stops at the budget instead of propagating upstream.
// nullptr = unbounded (bit-exact legacy). `cancel`, when set and raised,
// aborts between iterations and returns the partial surface — shutdown
// only (callers must DISCARD the result: never cache or publish a
// partially eroded tile).
FluvialResult erodeFluvial(const GridSpec& spec, const vector<f32>& height,
                           const vector<f32>& uplift,
                           const FluvialParams& params,
                           const vector<f32>* keep = nullptr,
                           const vector<f32>* erodibility = nullptr,
                           const vector<f32>* capacityScale = nullptr,
                           const vector<f32>* maxCut = nullptr,
                           const std::atomic<bool>* cancel = nullptr);

// Priority-flood depression fill (Barnes et al. 2014, epsilon variant):
// returns the water-routing surface >= height where every node drains to
// a base-level node (grid rim or height <= seaLevel). Shared by S2
// (receiver routing) and S4 (lakes = filled - height).
// The ONE home of the fill-epsilon jitter (E8): a seed-free white
// hash on WORLD coordinates — windows agree on their overlap, and a
// filled basin's ramp stops handing the water the queue's scan order.
// A bilinear VALUE noise on a fixed 64 m world grid: every
// resolution reads the same smooth field. Per-texel white hash made
// the 64 m overview and the 16 m stage-1 erode apart (11 % of
// samples drifting over 60 m); constant 64 m blocks printed chevron
// grain into every slope (seen on relief.png) — the interpolated
// field does neither.
inline f32 fillEpsJitterAt(f32 x, f32 z, u32 salt = 0x5eedbeefu) {
    const auto corner = [salt](i32 gx, i32 gz) {
        u32 h = static_cast<u32>(gx) * 0x9e3779b9u ^
                static_cast<u32>(gz) * 0x85ebca6bu ^ salt;
        h ^= h >> 16;
        h *= 0x7feb352du;
        h ^= h >> 15;
        return static_cast<f32>(h & 0xffffu) * (1.0f / 65535.0f);
    };
    const f32 u = x * (1.0f / 64.0f);
    const f32 v = z * (1.0f / 64.0f);
    const i32 gx = static_cast<i32>(std::floor(u));
    const i32 gz = static_cast<i32>(std::floor(v));
    const f32 fx = u - static_cast<f32>(gx);
    const f32 fz = v - static_cast<f32>(gz);
    const f32 top = glm::mix(corner(gx, gz), corner(gx + 1, gz), fx);
    const f32 bot =
        glm::mix(corner(gx, gz + 1), corner(gx + 1, gz + 1), fx);
    return 0.3f + 1.4f * glm::mix(top, bot, fz);
}

// `epsScale` (optional, spec.cells()): per-cell multiplier of the
// epsilon ramp. On a filled basin the ramp IS the routing surface:
// uniform, it hands the water the queue's scan order — dead-straight
// grid channels (the N2 "fleuves rectilignes"). A jittered scale
// keeps the fill monotone (the queue orders it) and the paths wander.
// `order` (optional) receives the cells as the flood pops them: the
// filled surface ascending, receivers first — routeFlow's order.
vector<f32> priorityFloodFill(const GridSpec& spec,
                              const vector<f32>& height, f32 seaLevel,
                              f32 minSlope,
                              const vector<f32>* epsScale = nullptr,
                              vector<u32>* order = nullptr);

// The same fill after `height` was LOWERED at `lowered` cells (and only
// there, and only lowered): `filled`, the fill of the ground before the
// cut, becomes the fill of `height` — the bytes priorityFloodFill
// returns, for the cost of the cells whose level actually drops. The
// fill is the one solution of
//   filled[p] = max(height[p], min over neighbours(filled) + eps[p])
// and a cut can only lower it: the drop spreads from the cut cells,
// lowest first, and stops where a cell keeps its level.
void priorityFloodLower(const GridSpec& spec, const vector<f32>& height,
                        f32 seaLevel, f32 minSlope,
                        const vector<f32>* epsScale,
                        const vector<u32>& lowered, vector<f32>& filled);

// Steepest-descent flow routing over an already-drained surface (the
// priority-flood fill): receiver graph, ascending process order and
// accumulated drainage area (m²). The shared core of S2's iteration and
// S4's river extraction. `trueHeight` decides base level (sea/rim);
// receivers/order follow `routed`. `ascending` (optional, consumed):
// the cells in the routed surface's ascending order when the caller
// holds it (the flood's pop order) — spares the sort.
struct FlowRouting {
    vector<u32> receiver; // self = base level
    vector<f32> recvDist; // meters to the receiver
    vector<u32> order;    // indices, routed surface ascending
    vector<f32> area;     // m², donors accumulated into receivers
};
// `runoff` (optional, spec.cells()): a per-cell multiplier of the cell
// area before accumulation — `area` then reads as an effective
// DISCHARGE area (qArea, passe EAU): wet mountains contribute more
// than dry plains. nullptr or all-ones = the raw topographic area,
// bit-exact.
FlowRouting routeFlow(const GridSpec& spec, const vector<f32>& routed,
                      const vector<f32>& trueHeight, f32 seaLevel,
                      const vector<f32>* runoff = nullptr,
                      vector<u32>* ascending = nullptr);
// The same receivers and areas, WITHOUT `order` (left empty): what the
// hydrology reads. The area of a cell is its count of upstream cells
// times the cell area; where that product is exact in a float (a
// power-of-two cell area, fewer than 2^24 cells) the sum does not depend
// on the order of its terms, so the cells are swept in dependency order
// (no sort) and the result is routeFlow's, bit for bit. Elsewhere it IS
// routeFlow.
FlowRouting routeFlowUnordered(const GridSpec& spec,
                               const vector<f32>& routed,
                               const vector<f32>& trueHeight, f32 seaLevel);


} // namespace render::terraingen
