#include "engine/terrain/WaterSim.hpp"

#include <queue>
#include <functional>
#include <cmath>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <cstring>
#include <fstream>

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include "engine/core/DetMath.hpp"
#include "engine/core/Log.hpp"
#include "engine/terrain/generation/FluvialErosion.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"

namespace render::terrain {

namespace {

using terraingen::GridSpec;
using terraingen::WaterSource;

void pinSea(const WaterSimState& state, vector<f32>& depth,
            f32 seaLevel) {
    const size_t cells = state.spec.cells();
    for (size_t i = 0; i < cells; ++i) {
        if (state.terrain[i] < seaLevel) {
            depth[i] = seaLevel - state.terrain[i];
        }
    }
}

// Pinned reservoirs (baked lakes): the surface is HELD at the level —
// absorb and supply. The supply is bounded on the way OUT instead
// (reservoirOutflow in updatePipes), so holding the level here stays
// safe.
// `released` (optional, one byte per cell): cells a DRAINING source is
// emptying this step — the pin lets go there, so a spirit can dig a hole
// in a lake; the neighbours refill it at the weir rate, never instantly.
void applyPins(const WaterSimState& state, vector<f32>& depth,
               const vector<u8>* released = nullptr) {
    const size_t cells = state.spec.cells();
    if (state.pinned.size() != cells) {
        return;
    }
    const bool hasReleased = released && released->size() == cells;
    for (size_t i = 0; i < cells; ++i) {
        const f32 level = state.pinned[i];
        if (level > kWaterInfoDry + 1.0f &&
            !(hasReleased && (*released)[i] != 0)) {
            depth[i] = glm::max(0.0f, level - state.terrain[i]);
        }
    }
}

void zeroBorderWalls(WaterSimState& state) {
    const i32 n = static_cast<i32>(state.spec.n);
    const auto at = [&](i32 col, i32 row) {
        return static_cast<size_t>(row) * state.spec.n +
               static_cast<size_t>(col);
    };
    for (i32 col = 0; col < n; ++col) {
        state.fN[at(col, 0)] = 0.0f;
        state.fS[at(col, n - 1)] = 0.0f;
    }
    for (i32 row = 0; row < n; ++row) {
        state.fW[at(0, row)] = 0.0f;
        state.fE[at(n - 1, row)] = 0.0f;
    }
}

void fillTerrain(const GridSpec& spec, const HeightFn& height,
                 vector<f32>& terrain) {
    terrain.resize(spec.cells());
    for (u32 row = 0; row < spec.n; ++row) {
        for (u32 col = 0; col < spec.n; ++col) {
            terrain[static_cast<size_t>(row) * spec.n + col] =
                height(spec.x(col), spec.z(row));
        }
    }
}

// The interior rows of stepWindow, four cells at a time. Every lane does
// the scalar kernel's operations in the scalar kernel's order — an add, a
// multiply, a divide, a min and a max give the same bits in a lane as
// alone, and the operand order of each min / max is the one that returns
// what glm::min / glm::max return on equal values — so a window steps to
// the same state with or without it. Other targets run the scalar loop.
#if defined(_M_X64) || defined(__SSE2__)
#define MEADOWS_WATER_SIM_SSE2 1

struct RowKernel {
    const f32* head;
    const f32* depth;
    f32* fE;
    f32* fW;
    f32* fS;
    f32* fN;
    const f32* pinned; // null = no pinned plane
    size_t stride;
    f32 friction, gain, eqCap, cellArea, dt, weir, dtOverArea, net;
};

inline __m128 selectPs(__m128 mask, __m128 yes, __m128 no) {
    return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no));
}

// The pipes of the cells [1, end) of the row at `base`, whole groups of
// four; returns the first column left to the scalar loop.
i32 pipesRowSse2(const RowKernel& k, size_t base, i32 end) {
    const __m128 zero = _mm_setzero_ps();
    const __m128 friction = _mm_set1_ps(k.friction);
    const __m128 gain = _mm_set1_ps(k.gain);
    const __m128 eqCap = _mm_set1_ps(k.eqCap);
    const __m128 cellArea = _mm_set1_ps(k.cellArea);
    const __m128 quarter = _mm_set1_ps(0.25f);
    const __m128 dt = _mm_set1_ps(k.dt);
    const __m128 weir = _mm_set1_ps(k.weir);
    const __m128 pinFloor = _mm_set1_ps(kWaterInfoDry + 1.0f);
    const auto pipe = [&](f32* flux, size_t i, __m128 head, size_t other) {
        const __m128 dh = _mm_sub_ps(head, _mm_loadu_ps(k.head + other));
        // glm::max(0, f * friction + gain * dh)
        const __m128 pushed = _mm_max_ps(
            _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(flux + i), friction),
                       _mm_mul_ps(gain, dh)),
            zero);
        // glm::max(dh * eqCap, 0)
        const __m128 cap = _mm_max_ps(zero, _mm_mul_ps(dh, eqCap));
        // glm::min(pushed, cap)
        return _mm_min_ps(cap, pushed);
    };
    i32 col = 1;
    for (; col + 4 <= end; col += 4) {
        const size_t i = base + static_cast<size_t>(col);
        const __m128 head = _mm_loadu_ps(k.head + i);
        __m128 e = pipe(k.fE, i, head, i + 1);
        __m128 w = pipe(k.fW, i, head, i - 1);
        __m128 s = pipe(k.fS, i, head, i + k.stride);
        __m128 n = pipe(k.fN, i, head, i - k.stride);
        const __m128 total = _mm_add_ps(
            _mm_add_ps(_mm_add_ps(_mm_add_ps(zero, e), w), s), n);
        __m128 held = _mm_mul_ps(
            _mm_mul_ps(_mm_loadu_ps(k.depth + i), cellArea), quarter);
        if (k.pinned != nullptr) {
            const __m128 isPinned =
                _mm_cmpgt_ps(_mm_loadu_ps(k.pinned + i), pinFloor);
            // glm::min(held, weir)
            held = selectPs(isPinned, _mm_min_ps(weir, held), held);
        }
        const __m128 leaving = _mm_mul_ps(total, dt);
        const __m128 capped = _mm_and_ps(_mm_cmpgt_ps(leaving, held),
                                         _mm_cmpgt_ps(total, zero));
        const __m128 scale = _mm_div_ps(held, leaving);
        e = selectPs(capped, _mm_mul_ps(e, scale), e);
        w = selectPs(capped, _mm_mul_ps(w, scale), w);
        s = selectPs(capped, _mm_mul_ps(s, scale), s);
        n = selectPs(capped, _mm_mul_ps(n, scale), n);
        _mm_storeu_ps(k.fE + i, e);
        _mm_storeu_ps(k.fW + i, w);
        _mm_storeu_ps(k.fS + i, s);
        _mm_storeu_ps(k.fN + i, n);
    }
    return col;
}

// The next depth of the cells [1, end) of the row at `base`, whole groups
// of four; returns the first column left to the scalar loop.
i32 depthRowSse2(const RowKernel& k, f32* next, size_t base, i32 end) {
    const __m128 zero = _mm_setzero_ps();
    const __m128 dtOverArea = _mm_set1_ps(k.dtOverArea);
    const __m128 net = _mm_set1_ps(k.net);
    i32 col = 1;
    for (; col + 4 <= end; col += 4) {
        const size_t i = base + static_cast<size_t>(col);
        const __m128 inflow = _mm_add_ps(
            _mm_add_ps(_mm_add_ps(_mm_loadu_ps(k.fE + i - 1),
                                  _mm_loadu_ps(k.fW + i + 1)),
                       _mm_loadu_ps(k.fS + i - k.stride)),
            _mm_loadu_ps(k.fN + i + k.stride));
        const __m128 outflow = _mm_add_ps(
            _mm_add_ps(_mm_add_ps(_mm_loadu_ps(k.fE + i),
                                  _mm_loadu_ps(k.fW + i)),
                       _mm_loadu_ps(k.fS + i)),
            _mm_loadu_ps(k.fN + i));
        // glm::max(0, depth + (inflow - outflow) * dtOverArea + net)
        _mm_storeu_ps(
            next + i,
            _mm_max_ps(
                _mm_add_ps(_mm_add_ps(_mm_loadu_ps(k.depth + i),
                                      _mm_mul_ps(_mm_sub_ps(inflow, outflow),
                                                 dtOverArea)),
                           net),
                zero));
    }
    return col;
}
#else
#define MEADOWS_WATER_SIM_SSE2 0
#endif

} // namespace

void initWindow(WaterSimState& state, const GridSpec& spec,
                const HeightFn& height, f32 seaLevel) {
    state.spec = spec;
    const size_t cells = spec.cells();
    fillTerrain(spec, height, state.terrain);
    state.depth.assign(cells, 0.0f);
    state.fE.assign(cells, 0.0f);
    state.fW.assign(cells, 0.0f);
    state.fS.assign(cells, 0.0f);
    state.fN.assign(cells, 0.0f);
    state.headBuf.assign(cells, 0.0f);
    state.scratch.assign(cells, 0.0f);
    state.pinned.assign(cells, kWaterInfoDry);
    // Start DRY (sea pin only). The old priority-flood warm start
    // filled EVERY window-enclosed basin to its pass — a mountain
    // valley whose true exit lies past the window rim became a 138 m
    // phantom lake (9.5M m³, replay-measured) draining down the
    // hillsides. Standing water is the BAKE's authority: lakes arrive
    // through the pins, rivers through the sources — the sim only
    // moves water, it never invents it.
    pinSea(state, state.depth, seaLevel);
    zeroBorderWalls(state);
}

void stepWindow(WaterSimState& state, const WaterSimParams& params,
                const vector<WaterSource>& sources, u32 substeps) {
    // The offline solveLevel kernel verbatim (pipes -> mass limiter ->
    // divergence -> open borders -> sea pin -> sources), minus
    // convergence checking — the WaterSimTest equilibrium cross-check
    // guards the two copies against silent divergence.
    const GridSpec& spec = state.spec;
    const i32 n = static_cast<i32>(spec.n);
    const size_t cells = spec.cells();
    const f32 texel = spec.texelSize;
    const f32 cellArea = texel * texel;
    const f32 gain = params.gravity * params.dt * texel;
    const f32 friction = params.friction;
    const f32 eqCap = cellArea / (2.0f * params.dt);
    const f32 dtOverArea = params.dt / cellArea;
    const f32 net =
        params.dt * (params.rainRate - params.evaporationRate);
    // Per-second border drain -> per-substep keep factor.
    const f32 borderKeep = dmath::pow(
        glm::clamp(1.0f - params.borderDrainPerSecond, 0.0f, 1.0f),
        params.dt);

    vector<f32>& depth = state.depth;
    vector<f32>& fE = state.fE;
    vector<f32>& fW = state.fW;
    vector<f32>& fS = state.fS;
    vector<f32>& fN = state.fN;
    vector<f32>& headBuf = state.headBuf;
    vector<f32>& next = state.scratch;
    const vector<f32>& terrain = state.terrain;
    const vector<f32>& pinned = state.pinned;
    const bool hasPins = pinned.size() == cells;
    const auto at = [&](i32 col, i32 row) {
        return static_cast<size_t>(row) * spec.n +
               static_cast<size_t>(col);
    };
    // The cells a DRAINING source (negative discharge) empties: the pin
    // releases them for the step (a spirit removing lake water must see
    // a hole, not an instantly refilled surface). Inflows never release
    // — the river entry sources sit on pinned ribbons on purpose.
    vector<u8> released;
    for (const WaterSource& source : sources) {
        if (source.discharge >= 0.0f) {
            continue;
        }
        const auto [col, row] = spec.cellOf(source.x, source.z);
        for (i32 dz = -2; dz <= 2; ++dz) {
            for (i32 dx = -2; dx <= 2; ++dx) {
                if (dx * dx + dz * dz > 4) {
                    continue;
                }
                const i32 c = col + dx;
                const i32 r = row + dz;
                if (c >= 0 && r >= 0 && c < n && r < n) {
                    if (released.empty()) {
                        released.assign(cells, 0);
                    }
                    released[at(c, r)] = 1;
                }
            }
        }
    }
    const vector<u8>* releasedPtr = released.empty() ? nullptr : &released;

    for (u32 step = 0; step < substeps; ++step) {
        for (size_t i = 0; i < cells; ++i) {
            headBuf[i] = terrain[i] + depth[i];
        }
#if MEADOWS_WATER_SIM_SSE2
        // `depth` and `next` trade places every substep.
        const RowKernel rowKernel {
            .head = headBuf.data(),
            .depth = depth.data(),
            .fE = fE.data(),
            .fW = fW.data(),
            .fS = fS.data(),
            .fN = fN.data(),
            .pinned = hasPins ? pinned.data() : nullptr,
            .stride = static_cast<size_t>(spec.n),
            .friction = friction,
            .gain = gain,
            .eqCap = eqCap,
            .cellArea = cellArea,
            .dt = params.dt,
            .weir = params.reservoirOutflow * params.dt,
            .dtOverArea = dtOverArea,
            .net = net,
        };
#endif
        const auto updatePipes = [&](size_t i, bool e, bool w, bool s,
                                     bool nn) {
            const f32 head = headBuf[i];
            f32 total = 0.0f;
            if (e) {
                const f32 dh = head - headBuf[i + 1];
                fE[i] = glm::min(
                    glm::max(0.0f, fE[i] * friction + gain * dh),
                    glm::max(dh * eqCap, 0.0f));
                total += fE[i];
            }
            if (w) {
                const f32 dh = head - headBuf[i - 1];
                fW[i] = glm::min(
                    glm::max(0.0f, fW[i] * friction + gain * dh),
                    glm::max(dh * eqCap, 0.0f));
                total += fW[i];
            }
            if (s) {
                const f32 dh = head - headBuf[i + spec.n];
                fS[i] = glm::min(
                    glm::max(0.0f, fS[i] * friction + gain * dh),
                    glm::max(dh * eqCap, 0.0f));
                total += fS[i];
            }
            if (nn) {
                const f32 dh = head - headBuf[i - spec.n];
                fN[i] = glm::min(
                    glm::max(0.0f, fN[i] * friction + gain * dh),
                    glm::max(dh * eqCap, 0.0f));
                total += fN[i];
            }
            // Real-time drain cap: at most a QUARTER of the held
            // volume leaves per substep (the offline limiter allows
            // 100%). A cell that fully empties each substep turns a
            // cliff flow into m³ PACKETS hopping one cell per substep
            // — and a pinned reservoir, refilled instantly, machine-
            // gunned them (the accumulating checkerboard of detached
            // quads across the fall, measured in-game). The cap only
            // binds in that regime: gentle flows never drain 25% of a
            // cell in one substep; steep-cell equilibria shift by at
            // most ~0.2 m under storm rain (oracle cross-check bound).
            // PINNED cells additionally cap at their weir rate: held
            // by an infinite reservoir, their 25% would be meters of
            // column per substep (the 6,200 m³/s replay measurement).
            f32 held = depth[i] * cellArea * 0.25f;
            if (hasPins && pinned[i] > kWaterInfoDry + 1.0f) {
                held = glm::min(held,
                                params.reservoirOutflow * params.dt);
            }
            if (total * params.dt > held && total > 0.0f) {
                const f32 k = held / (total * params.dt);
                fE[i] *= k;
                fW[i] *= k;
                fS[i] *= k;
                fN[i] *= k;
            }
        };
        for (i32 row = 1; row < n - 1; ++row) {
            const size_t base = static_cast<size_t>(row) * spec.n;
            i32 col = 1;
#if MEADOWS_WATER_SIM_SSE2
            col = pipesRowSse2(rowKernel, base, n - 1);
#endif
            for (; col < n - 1; ++col) {
                updatePipes(base + col, true, true, true, true);
            }
        }
        for (i32 col = 0; col < n; ++col) {
            updatePipes(at(col, 0), col + 1 < n, col > 0, n > 1, false);
            updatePipes(at(col, n - 1), col + 1 < n, col > 0, false,
                        n > 1);
        }
        for (i32 row = 1; row < n - 1; ++row) {
            updatePipes(at(0, row), true, false, true, true);
            updatePipes(at(n - 1, row), false, true, true, true);
        }
        for (i32 row = 1; row < n - 1; ++row) {
            const size_t base = static_cast<size_t>(row) * spec.n;
            i32 col = 1;
#if MEADOWS_WATER_SIM_SSE2
            col = depthRowSse2(rowKernel, next.data(), base, n - 1);
#endif
            for (; col < n - 1; ++col) {
                const size_t i = base + col;
                const f32 inflow = fE[i - 1] + fW[i + 1] +
                                   fS[i - spec.n] + fN[i + spec.n];
                const f32 outflow = fE[i] + fW[i] + fS[i] + fN[i];
                next[i] = glm::max(
                    0.0f,
                    depth[i] + (inflow - outflow) * dtOverArea + net);
            }
        }
        for (i32 col = 0; col < n; ++col) {
            for (const i32 row : { 0, n - 1 }) {
                const size_t i = at(col, row);
                f32 inflow = 0.0f;
                if (col > 0) {
                    inflow += fE[i - 1];
                }
                if (col + 1 < n) {
                    inflow += fW[i + 1];
                }
                if (row > 0) {
                    inflow += fS[i - spec.n];
                }
                if (row + 1 < n) {
                    inflow += fN[i + spec.n];
                }
                const f32 outflow = fE[i] + fW[i] + fS[i] + fN[i];
                next[i] = glm::max(
                    0.0f,
                    (depth[i] + (inflow - outflow) * dtOverArea + net) *
                        borderKeep);
            }
        }
        for (i32 row = 1; row < n - 1; ++row) {
            for (const i32 col : { 0, n - 1 }) {
                const size_t i = at(col, row);
                f32 inflow = 0.0f;
                if (col > 0) {
                    inflow += fE[i - 1];
                }
                if (col + 1 < n) {
                    inflow += fW[i + 1];
                }
                inflow += fS[i - spec.n] + fN[i + spec.n];
                const f32 outflow = fE[i] + fW[i] + fS[i] + fN[i];
                next[i] = glm::max(
                    0.0f,
                    (depth[i] + (inflow - outflow) * dtOverArea + net) *
                        borderKeep);
            }
        }
        std::swap(depth, next);
        pinSea(state, depth, params.seaLevel);
        applyPins(state, depth, releasedPtr);
        // After the pin (a pinned source cell swallows its discharge;
        // a draining one has released its disc above).
        // Spread over a small DISC: dumped into one 2 m cell, a 45
        // m³/s source out-raced the capped outflow and dug a ~6 m
        // standing spike — a growing dark spot at every river entry
        // (measured in-game).
        for (const WaterSource& source : sources) {
            const auto [col, row] = spec.cellOf(source.x, source.z);
            i32 taps = 0;
            for (i32 dz = -2; dz <= 2; ++dz) {
                for (i32 dx = -2; dx <= 2; ++dx) {
                    if (dx * dx + dz * dz > 4) {
                        continue;
                    }
                    const i32 c = col + dx;
                    const i32 r = row + dz;
                    if (c >= 0 && r >= 0 && c < n && r < n &&
                        terrain[at(c, r)] >= params.seaLevel) {
                        ++taps;
                    }
                }
            }
            if (taps == 0) {
                continue;
            }
            const f32 share =
                source.discharge * params.dt / cellArea /
                static_cast<f32>(taps);
            for (i32 dz = -2; dz <= 2; ++dz) {
                for (i32 dx = -2; dx <= 2; ++dx) {
                    if (dx * dx + dz * dz > 4) {
                        continue;
                    }
                    const i32 c = col + dx;
                    const i32 r = row + dz;
                    if (c >= 0 && r >= 0 && c < n && r < n &&
                        terrain[at(c, r)] >= params.seaLevel) {
                        // Sink-safe: a negative discharge (a drain, an
                        // absorbing spirit) empties the cell, never
                        // drives it below dry.
                        depth[at(c, r)] =
                            glm::max(0.0f, depth[at(c, r)] + share);
                    }
                }
            }
        }
    }
}

void scrollWindow(WaterSimState& state, i32 dCol, i32 dRow,
                  const HeightFn& height, f32 seaLevel,
                  const vector<sptr<const WaterSimState>>* crumbs) {
    const i32 n = static_cast<i32>(state.spec.n);
    if ((dCol == 0 && dRow == 0) || std::abs(dCol) >= n ||
        std::abs(dRow) >= n) {
        if (dCol != 0 || dRow != 0) {
            // Jumped a whole window: teleport-grade re-init.
            GridSpec spec = state.spec;
            spec.originX += static_cast<f32>(dCol) * spec.texelSize;
            spec.originZ += static_cast<f32>(dRow) * spec.texelSize;
            initWindow(state, spec, height, seaLevel);
        }
        return;
    }
    if (state.pinned.size() != state.spec.cells()) {
        state.pinned.assign(state.spec.cells(), kWaterInfoDry);
    }
    if (state.wetMask.size() != state.spec.cells()) {
        state.wetMask.assign(state.spec.cells(), 0);
    }
    if (state.brookMask.size() != state.spec.cells()) {
        state.brookMask.assign(state.spec.cells(), 0);
    }
    // The pinned plane shifts with the rest; the caller rebuilds it
    // via pinLakes after every scroll (whole-plane, cheap), so the
    // entered strips never keep stale pins for long. The wetMask MUST
    // shift too, or the render hysteresis reads misaligned cells after
    // every scroll (flicker).
    vector<f32>* planes[] = { &state.terrain, &state.depth,  &state.fE,
                              &state.fW,      &state.fS,     &state.fN,
                              &state.pinned };
    const auto at = [&](i32 col, i32 row) {
        return static_cast<size_t>(row) * state.spec.n +
               static_cast<size_t>(col);
    };
    // Breadcrumb refill for an ENTERED cell: copy the remembered water
    // (depth, pipes, wet memory — NOT terrain, which is freshly
    // sampled, and NOT pins, which the caller re-rasterizes) from the
    // newest crumb covering the cell's world position. Called AFTER
    // the dry reset; leaves the cell dry when no crumb covers it.
    const auto refillFromCrumbs = [&](size_t i, i32 col, i32 row) {
        if (!crumbs) {
            return;
        }
        const f32 texel = state.spec.texelSize;
        const f32 x = state.spec.x(static_cast<u32>(col));
        const f32 z = state.spec.z(static_cast<u32>(row));
        for (auto it = crumbs->rbegin(); it != crumbs->rend(); ++it) {
            const WaterSimState& crumb = **it;
            if (std::abs(crumb.spec.texelSize - texel) > 1.0e-3f) {
                continue;
            }
            const i32 cc = static_cast<i32>(
                std::lround((x - crumb.spec.originX) / texel));
            const i32 cr = static_cast<i32>(
                std::lround((z - crumb.spec.originZ) / texel));
            if (cc < 0 || cr < 0 ||
                cc >= static_cast<i32>(crumb.spec.n) ||
                cr >= static_cast<i32>(crumb.spec.n)) {
                continue;
            }
            const size_t j =
                static_cast<size_t>(cr) * crumb.spec.n +
                static_cast<size_t>(cc);
            state.depth[i] = crumb.depth[j];
            state.fE[i] = crumb.fE[j];
            state.fW[i] = crumb.fW[j];
            state.fS[i] = crumb.fS[j];
            state.fN[i] = crumb.fN[j];
            if (j < crumb.wetMask.size() &&
                i < state.wetMask.size()) {
                state.wetMask[i] = crumb.wetMask[j];
            }
            return;
        }
    };

    // Entered strips start DRY (terrain sampled, water/pipes/wet
    // memory zeroed). The old "flood bounded by the survivor edge"
    // sweep INVENTED water: flying past a pinned lake painted its
    // level across every entered strip — 20 m of flood over whole
    // valleys (replay-measured, 3.9M m³). Doctrine: the sim moves
    // water, it never invents it — the caller's pinLakes re-rasterizes
    // baked lakes into the strips right after, sources refill the
    // rivers, and the settle margin hides the transition.
    // --- X shift, per row (avoids row-wrap bleed).
    if (dCol != 0) {
        const i32 keep = n - std::abs(dCol);
        for (vector<f32>* plane : planes) {
            f32* data = plane->data();
            for (i32 row = 0; row < n; ++row) {
                f32* r = data + at(0, row);
                if (dCol > 0) {
                    std::memmove(r, r + dCol,
                                 static_cast<size_t>(keep) *
                                     sizeof(f32));
                } else {
                    std::memmove(r - dCol, r,
                                 static_cast<size_t>(keep) *
                                     sizeof(f32));
                }
            }
        }
        for (u8* mask : { state.wetMask.data(),
                          state.brookMask.data() }) {
            for (i32 row = 0; row < n; ++row) {
                u8* r = mask + at(0, row);
                if (dCol > 0) {
                    std::memmove(r, r + dCol,
                                 static_cast<size_t>(keep));
                } else {
                    std::memmove(r - dCol, r,
                                 static_cast<size_t>(keep));
                }
            }
        }
        state.spec.originX +=
            static_cast<f32>(dCol) * state.spec.texelSize;
        const i32 firstNew = dCol > 0 ? keep : 0;
        const i32 lastNew = dCol > 0 ? n - 1 : std::abs(dCol) - 1;
        for (i32 row = 0; row < n; ++row) {
            for (i32 col = firstNew; col <= lastNew; ++col) {
                const size_t i = at(col, row);
                state.terrain[i] = height(
                    state.spec.x(static_cast<u32>(col)),
                    state.spec.z(static_cast<u32>(row)));
                state.depth[i] = 0.0f;
                state.fE[i] = 0.0f;
                state.fW[i] = 0.0f;
                state.fS[i] = 0.0f;
                state.fN[i] = 0.0f;
                state.pinned[i] = kWaterInfoDry;
                state.wetMask[i] = 0;
                state.brookMask[i] = 0;
                refillFromCrumbs(i, col, row);
            }
        }
    }

    // --- Z shift, whole-block move.
    if (dRow != 0) {
        const i32 keep = n - std::abs(dRow);
        const size_t rowFloats = static_cast<size_t>(n);
        for (vector<f32>* plane : planes) {
            f32* data = plane->data();
            if (dRow > 0) {
                std::memmove(data, data + at(0, dRow),
                             static_cast<size_t>(keep) * rowFloats *
                                 sizeof(f32));
            } else {
                std::memmove(data + at(0, -dRow), data,
                             static_cast<size_t>(keep) * rowFloats *
                                 sizeof(f32));
            }
        }
        for (u8* mask : { state.wetMask.data(),
                          state.brookMask.data() }) {
            if (dRow > 0) {
                std::memmove(mask, mask + at(0, dRow),
                             static_cast<size_t>(keep) * rowFloats);
            } else {
                std::memmove(mask + at(0, -dRow), mask,
                             static_cast<size_t>(keep) * rowFloats);
            }
        }
        state.spec.originZ +=
            static_cast<f32>(dRow) * state.spec.texelSize;
        const i32 firstNew = dRow > 0 ? keep : 0;
        const i32 lastNew = dRow > 0 ? n - 1 : std::abs(dRow) - 1;
        for (i32 row = firstNew; row <= lastNew; ++row) {
            for (i32 col = 0; col < n; ++col) {
                const size_t i = at(col, row);
                state.terrain[i] = height(
                    state.spec.x(static_cast<u32>(col)),
                    state.spec.z(static_cast<u32>(row)));
                state.depth[i] = 0.0f;
                state.fE[i] = 0.0f;
                state.fW[i] = 0.0f;
                state.fS[i] = 0.0f;
                state.fN[i] = 0.0f;
                state.pinned[i] = kWaterInfoDry;
                state.wetMask[i] = 0;
                state.brookMask[i] = 0;
                refillFromCrumbs(i, col, row);
            }
        }
    }

    pinSea(state, state.depth, seaLevel);
    zeroBorderWalls(state);
}

void refreshTerrain(WaterSimState& state, const HeightFn& height) {
    fillTerrain(state.spec, height, state.terrain);
}

void pinLakes(WaterSimState& state, const WaterBodies& bodies) {
    const GridSpec& spec = state.spec;
    const size_t cells = spec.cells();
    state.pinned.assign(cells, kWaterInfoDry);
    // Per-cell seed target (max covered lake level), then a BFS from
    // the pins: only basin cells CONNECTED to the pinned core get
    // seeded — a mask overhang patch on a downhill slope is
    // disconnected and stays dry (seeded blindly, those became 15 m
    // water TOWERS refilled at every scroll, measured in-game).
    vector<f32>& seedLevel = state.headBuf; // scratch reuse
    seedLevel.assign(cells, kWaterInfoDry);
    const f32 texel = spec.texelSize;
    const f32 maxX = spec.originX + static_cast<f32>(spec.n - 1) * texel;
    const f32 maxZ = spec.originZ + static_cast<f32>(spec.n - 1) * texel;
    for (const LakeSurface& lake : bodies.lakes) {
        if (lake.maxX < spec.originX || lake.minX > maxX ||
            lake.maxZ < spec.originZ || lake.minZ > maxZ) {
            continue;
        }
        // Masked (generated) lakes only: a maskless authored pond pins
        // its whole BBOX and would flood slopes the rectangle clips.
        if (lake.mask.empty() || lake.maskWidth == 0) {
            continue;
        }
        const i32 c0 = glm::max(
            static_cast<i32>((lake.minX - spec.originX) / texel), 0);
        const i32 c1 = glm::min(
            static_cast<i32>((lake.maxX - spec.originX) / texel) + 1,
            static_cast<i32>(spec.n) - 1);
        const i32 r0 = glm::max(
            static_cast<i32>((lake.minZ - spec.originZ) / texel), 0);
        const i32 r1 = glm::min(
            static_cast<i32>((lake.maxZ - spec.originZ) / texel) + 1,
            static_cast<i32>(spec.n) - 1);
        bool pinnedAny = false;
        size_t deepest = 0;
        f32 deepestColumn = 0.0f;
        for (i32 row = r0; row <= r1; ++row) {
            for (i32 col = c0; col <= c1; ++col) {
                const size_t i =
                    static_cast<size_t>(row) * spec.n + col;
                if (lake.level <= state.terrain[i] + 0.02f) {
                    continue; // rim/bank cell above the water
                }
                const f32 x = spec.x(static_cast<u32>(col));
                const f32 z = spec.z(static_cast<u32>(row));
                if (!lake.covers(x, z)) {
                    continue;
                }
                // Deepest covered cell FIRST (before the crest
                // guard): it is the narrow-lake fallback PIN — a
                // ledge pond surrounded by drops must keep its
                // lifeline even where the guard blocks seeding.
                const f32 column = lake.level - state.terrain[i];
                if (column > deepestColumn) {
                    deepestColumn = column;
                    deepest = i;
                }
                // Crest-overhang guard: the 8 m mask can overrun an
                // ERODED edge by up to one mask texel (4 sim cells),
                // and seeding those plants a full-height water column
                // jutting past the crest above the falls (the "lake
                // cube", measured dev, seen from above). The void
                // past the crest = ground far below the level and
                // OUTSIDE THE LAKE'S BBOX — a mere mask gap will not
                // do: rasterization holes, concave bays and island
                // rings sit over deep water INSIDE the bbox, and
                // keying the guard on coverage seeded a film crater
                // (a 4-cell disc showing the floor) around every such
                // texel — circles at the freshly scrolled margins,
                // measured dev. Such a cell gets the connective film
                // and no pin: the pour carves its real profile.
                {
                    bool pastCrest = false;
                    for (i32 dz = -4; dz <= 4 && !pastCrest; ++dz) {
                        for (i32 dx = -4; dx <= 4; ++dx) {
                            const i32 nc = col + dx;
                            const i32 nr = row + dz;
                            if (nc < 0 || nr < 0 ||
                                nc >= static_cast<i32>(spec.n) ||
                                nr >= static_cast<i32>(spec.n)) {
                                continue;
                            }
                            const size_t nj =
                                static_cast<size_t>(nr) * spec.n +
                                static_cast<size_t>(nc);
                            if (state.terrain[nj] >=
                                lake.level - 2.0f) {
                                continue;
                            }
                            const f32 nx =
                                spec.x(static_cast<u32>(nc));
                            const f32 nz =
                                spec.z(static_cast<u32>(nr));
                            // Wet mask: in-basin, never a crest.
                            if (lake.covers(nx, nz)) {
                                continue;
                            }
                            // A dry texel DEEP inside the bbox is a
                            // rasterization hole or an island ring
                            // over deep water — cresting there seeded
                            // 4-cell film craters (measured dev). But
                            // a pool's bbox pads its wet hull with a
                            // one-texel dry ring: a dry texel within
                            // one mask texel of the bbox edge IS the
                            // outer shore, and a drop there is the
                            // void past the crest (full-level columns
                            // grew on pool outlet lips without this).
                            const f32 edge = glm::min(
                                glm::min(nx - lake.minX,
                                         lake.maxX - nx),
                                glm::min(nz - lake.minZ,
                                         lake.maxZ - nz));
                            if (edge >= lake.maskTexel + 0.01f) {
                                continue;
                            }
                            // Beyond THIS piece's bbox — but a big
                            // lake is baked as PER-TILE pieces: the
                            // ground past a tile seam is the same
                            // lake, not the void. A sibling piece at
                            // the same level covering the point keeps
                            // the cell in the basin (without this,
                            // every interior tile seam grew a 16 m
                            // film band — "the floor rising as if
                            // the lake ended", measured dev).
                            bool sibling = false;
                            for (const LakeSurface& other :
                                 bodies.lakes) {
                                if (&other == &lake) {
                                    continue;
                                }
                                if (glm::abs(other.level - lake.level) <
                                        1.0f &&
                                    other.covers(nx, nz)) {
                                    sibling = true;
                                    break;
                                }
                            }
                            if (!sibling) {
                                pastCrest = true;
                                break;
                            }
                        }
                    }
                    if (pastCrest) {
                        // Interpolate, don't cut (dev feedback: the
                        // hard skip ended the lake short of the crest
                        // with a dry gap before the fall): seed a
                        // thin connective FILM following the terrain
                        // over the crest — publishable, cube-free —
                        // and let the pour carve its real profile.
                        // Never pin past the crest.
                        seedLevel[i] = glm::max(
                            seedLevel[i], state.terrain[i] + 0.08f);
                        continue;
                    }
                }
                // Seed candidate (validated by the pin-connectivity
                // BFS below).
                seedLevel[i] = glm::max(seedLevel[i], lake.level);
                // PIN the mask INTERIOR only (eroded by one mask
                // texel): the 8 m mask rasterized at sim resolution
                // overhangs its banks, and an over-hanging pin is an
                // artesian spring pouring on the hillside forever
                // (water appearing UPHILL of the lake, measured
                // in-game). The interior core supplies; the rim ring
                // lives on seeding + dynamics.
                const f32 mt = lake.maskTexel;
                if (!lake.covers(x - mt, z) || !lake.covers(x + mt, z) ||
                    !lake.covers(x, z - mt) || !lake.covers(x, z + mt)) {
                    continue;
                }
                state.pinned[i] =
                    glm::max(state.pinned[i], lake.level);
                pinnedAny = true;
            }
        }
        // A NARROW lake (under ~3 mask texels) has no interior at all
        // after the erosion: no pin, no BFS root, no seed — it filled
        // at river speed, the remaining "flan" (measured at the spawn
        // cascade). Fall back to pinning its deepest covered cell so
        // the basin seeds and the reservoir supplies.
        if (!pinnedAny && deepestColumn > 0.02f) {
            state.pinned[deepest] =
                glm::max(state.pinned[deepest], lake.level);
        }
    }
    // Seed by CONNECTIVITY: BFS from the pinned core through covered
    // basin cells (terrain below the level) — the lake occupies its
    // whole baked footprint immediately (the "flan" fix), and a mask
    // overhang disconnected from the core never receives a drop.
    // The BFS also crosses into the UNCOVERED shore fringe: the 16 m
    // mask cannot represent a shallow submerged shelf around a small
    // deep lake, and left dry it filled at pin-outflow speed — minutes
    // of a stepped waterline hanging short of the banks (measured dev,
    // replay-confirmed convergence to the full basin). Fringe traversal
    // carries the arriving level and is triple-guarded so a breach
    // never re-invents the flood: shallow only (ground within 6 m of
    // the level — past a real crest the ground plunges deeper within a
    // texel), short reach (12 cells from the covered mask), and never
    // through film cells (a pastCrest film seeds ~0 depth, so the
    // fringe beyond a guarded crest stays dry and the pour still
    // carves its own profile). Mirrors the render-side shelf rule.
    constexpr f32 kFringeMaxDip = 6.0f;
    constexpr u8 kFringeReach = 12;
    vector<u32> queue;
    vector<u8> visited(cells, 0);
    vector<f32> fillLevel(cells, kWaterInfoDry);
    vector<u8> fringeSteps(cells, 0);
    queue.reserve(1024);
    for (size_t i = 0; i < cells; ++i) {
        if (state.pinned[i] > kWaterInfoDry + 1.0f) {
            visited[i] = 1;
            fillLevel[i] = seedLevel[i];
            queue.push_back(static_cast<u32>(i));
        }
    }
    const i32 n = static_cast<i32>(spec.n);
    while (!queue.empty()) {
        const u32 i = queue.back();
        queue.pop_back();
        const i32 col = static_cast<i32>(i % spec.n);
        const i32 row = static_cast<i32>(i / spec.n);
        const i32 dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 },
                                 { 0, -1 } };
        for (const auto& d : dirs) {
            const i32 nc = col + d[0];
            const i32 nr = row + d[1];
            if (nc < 0 || nr < 0 || nc >= n || nr >= n) {
                continue;
            }
            const size_t j =
                static_cast<size_t>(nr) * spec.n + static_cast<size_t>(nc);
            if (visited[j]) {
                continue;
            }
            f32 level = seedLevel[j];
            u8 steps = 0;
            if (level <= kWaterInfoDry + 1.0f) {
                // Uncovered fringe: inherit the arriving level, walk a
                // bounded number of steps, shallow ground only.
                level = fillLevel[i];
                steps = static_cast<u8>(fringeSteps[i] + 1);
                if (steps > kFringeReach ||
                    state.terrain[j] < level - kFringeMaxDip) {
                    continue;
                }
            }
            if (level <= kWaterInfoDry + 1.0f ||
                state.terrain[j] >= level - 0.02f) {
                continue;
            }
            visited[j] = 1;
            // A film cell (pastCrest seed, hairline over its ground)
            // has NO fringe authority: past its crest the ground drops
            // within the dip guard, and inheriting its level would
            // seed water towers on the fall slope. Only a genuinely
            // submerged cell exports the level to the fringe.
            fillLevel[j] = (level - state.terrain[j] >= 0.5f)
                               ? level
                               : kWaterInfoDry;
            fringeSteps[j] = steps;
            queue.push_back(static_cast<u32>(j));
            if (state.depth[j] < 0.01f) {
                state.depth[j] = level - state.terrain[j];
            }
        }
    }
    // The pinned core stands at its level from this call on, not from
    // the end of the next substep: a core cell still dry (fresh window,
    // strip scrolled in) is a hole at the lake bed's depth beside rim
    // cells just seeded at the level, and the first substep pours the
    // rim ring into it — the ring then stands metres under the core
    // and refills at the weir rate for minutes (bench-measured: 1 600
    // rim cells over 2 m low after the entry burst).
    applyPins(state, state.depth);
    // Where a lake crosses the window border, the border IS the lake:
    // its genuinely submerged border cells are held at the level over
    // the whole seeded footprint, not only the pinned core. The rim
    // ring (one mask texel, unpinned by design) otherwise drains
    // through the open border and draws the waterline down along the
    // shore deep into the trusted interior — a sheet stepped below the
    // pinned core on the mask's contour (bench-measured: 0.3 to over
    // 2 m low, up to 160 m from the border). A border pin cannot be
    // an artesian spring: fillLevel only holds basin cells connected
    // to the core and under at least 0.5 m of water.
    if (spec.n >= 2) {
        const auto holdBorder = [&](size_t j) {
            if (fillLevel[j] > kWaterInfoDry + 1.0f) {
                state.pinned[j] = glm::max(state.pinned[j], fillLevel[j]);
            }
        };
        const size_t side = spec.n;
        for (size_t k = 0; k < side; ++k) {
            holdBorder(k);
            holdBorder((side - 1) * side + k);
            holdBorder(k * side);
            holdBorder(k * side + side - 1);
        }
    }
}

void pinRivers(WaterSimState& state, const WaterBodies& bodies,
               f32 minHalfWidth) {
    const GridSpec& spec = state.spec;
    const f32 texel = spec.texelSize;
    const i32 n = static_cast<i32>(spec.n);
    // A held pool spills over its sill with this much water on the
    // sill (the carve's waterline over the ground, and the depth
    // gate below: a sill cell at exactly this depth is seeded, not
    // skipped).
    constexpr f32 kOverSill = 0.3f;
    // The cell under a point, or -1 outside the window.
    const auto cellOf = [&](f32 x, f32 z) -> i64 {
        const i32 col =
            static_cast<i32>(std::lround((x - spec.originX) / texel));
        const i32 row =
            static_cast<i32>(std::lround((z - spec.originZ) / texel));
        if (col < 0 || row < 0 || col >= n || row >= n) {
            return -1;
        }
        return static_cast<i64>(row) * n + col;
    };
    // The pass level between two course nodes ON THE SIM'S GRID: the
    // lowest level at which a 4-connected path of ground <= level
    // joins the two cells inside the segment's wet footprint (1.4 x
    // the half-width, at least two texels) — a minimax Dijkstra over
    // the cells the water itself flows through, so a pool held at
    // pass + kOverSill has an outlet. No constraint (-inf) when an
    // end lies outside the window or the footprint does not connect.
    vector<f32> passBest;
    vector<size_t> passTouched;
    const auto passLevel = [&](const RiverNode& a, const RiverNode& b) {
        const i64 from = cellOf(a.x, a.z);
        const i64 to = cellOf(b.x, b.z);
        if (from < 0 || to < 0) {
            return -1.0e30f;
        }
        if (passBest.empty()) {
            passBest.assign(spec.cells(), 1.0e30f);
        }
        const f32 abx = b.x - a.x;
        const f32 abz = b.z - a.z;
        const f32 abLen2 = glm::max(abx * abx + abz * abz, 1.0e-6f);
        const auto inFootprint = [&](i32 col, i32 row) {
            const f32 x = spec.x(static_cast<u32>(col));
            const f32 z = spec.z(static_cast<u32>(row));
            const f32 t = glm::clamp(
                ((x - a.x) * abx + (z - a.z) * abz) / abLen2, 0.0f, 1.0f);
            const f32 dx = x - (a.x + t * abx);
            const f32 dz = z - (a.z + t * abz);
            const f32 reach = glm::max(
                1.4f * glm::mix(a.halfWidth, b.halfWidth, t), 2.0f * texel);
            return dx * dx + dz * dz <= reach * reach;
        };
        using Item = std::pair<f32, size_t>;
        std::priority_queue<Item, vector<Item>, std::greater<Item>> open;
        const auto push = [&](size_t cell, f32 level) {
            level = glm::max(level, state.terrain[cell]);
            if (level < passBest[cell]) {
                if (passBest[cell] >= 1.0e30f) {
                    passTouched.push_back(cell);
                }
                passBest[cell] = level;
                open.emplace(level, cell);
            }
        };
        push(static_cast<size_t>(from), -1.0e30f);
        f32 pass = -1.0e30f;
        while (!open.empty()) {
            const auto [level, cell] = open.top();
            open.pop();
            if (level > passBest[cell]) {
                continue; // a stale entry
            }
            if (cell == static_cast<size_t>(to)) {
                pass = level;
                break;
            }
            const i32 col = static_cast<i32>(cell % spec.n);
            const i32 row = static_cast<i32>(cell / spec.n);
            const i32 step[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
            for (const auto& s : step) {
                const i32 c = col + s[0];
                const i32 r = row + s[1];
                if (c < 0 || r < 0 || c >= n || r >= n || !inFootprint(c, r)) {
                    continue;
                }
                push(static_cast<size_t>(r) * spec.n + static_cast<size_t>(c),
                     level);
            }
        }
        for (const size_t cell : passTouched) {
            passBest[cell] = 1.0e30f;
        }
        passTouched.clear();
        return pass;
    };
    // Brook footprints (E4b): cells under a ribbon too narrow to pin
    // get a publish-threshold RELIEF at extraction — a tier-0 film of
    // a centimetre or two runs in a carved bed the normal thresholds
    // hide. Rebuilt whole-plane with the pins on every init/scroll.
    state.brookMask.assign(spec.cells(), 0);
    const f32 winMaxX =
        spec.originX + static_cast<f32>(spec.n - 1) * texel;
    const f32 winMaxZ =
        spec.originZ + static_cast<f32>(spec.n - 1) * texel;
    for (const RiverSurface& river : bodies.rivers) {
        if (river.maxX < spec.originX || river.minX > winMaxX ||
            river.maxZ < spec.originZ || river.minZ > winMaxZ) {
            continue;
        }
        // Pin ceiling: the lowest level the water can REACH over the
        // next ~45 m of course (7 nodes). A pinned cell must never
        // HOLD water above what the course publishes just downstream
        // — the foot of a ramp then holds the POOL's level, not the
        // ramp's (holding the ramp materialized fixed water mesas at
        // every fall foot, measured dev). On the ramp itself the
        // ceiling dives under the carved bed, the depth gate skips the
        // cell, and the sim owns the flow; a blanket "never pin steep
        // water" gate instead starved every wide steep reach (placed
        // water drained for good — measured dev, the second
        // regression). Reaching a lower surface past a ground SILL
        // takes the sill's level, not the surface's: with the plain
        // forward minimum the pool before the sill was held under it
        // and never spilled — a dry course from there to the next
        // pinnable reach (course 146 at (5345, 4886), measured dev).
        // `crossing[j]` = the pass level from node j - 1 to node j on
        // the sim's grid.
        const size_t count = river.nodes.size();
        vector<f32> cap(count);
        vector<f32> crossing(count, -1.0e30f);
        for (size_t j = 1; j < count; ++j) {
            crossing[j] = passLevel(river.nodes[j - 1], river.nodes[j]);
        }
        for (size_t i = count; i-- > 0;) {
            f32 lo = river.nodes[i].surface;
            f32 sill = -1.0e30f;
            for (size_t k = i + 1; k < glm::min(i + 7, count); ++k) {
                sill = glm::max(sill, crossing[k]);
                lo = glm::min(lo, glm::max(river.nodes[k].surface,
                                           sill + kOverSill));
            }
            cap[i] = lo;
        }
        for (size_t s = 0; s + 1 < river.nodes.size(); ++s) {
            const RiverNode& a = river.nodes[s];
            const RiverNode& b = river.nodes[s + 1];
            if (a.halfWidth < 0.5f || b.halfWidth < 0.5f) {
                continue; // publishes no ribbon (bake hang gate)
            }
            const f32 segCap = glm::min(cap[s], cap[s + 1]);
            const f32 hwMax = glm::max(a.halfWidth, b.halfWidth);
            const f32 reach = hwMax * 1.4f + texel;
            const i32 c0 = glm::max(
                static_cast<i32>((glm::min(a.x, b.x) - reach -
                                  spec.originX) /
                                 texel),
                0);
            const i32 c1 = glm::min(
                static_cast<i32>((glm::max(a.x, b.x) + reach -
                                  spec.originX) /
                                 texel) +
                    1,
                n - 1);
            const i32 r0 = glm::max(
                static_cast<i32>((glm::min(a.z, b.z) - reach -
                                  spec.originZ) /
                                 texel),
                0);
            const i32 r1 = glm::min(
                static_cast<i32>((glm::max(a.z, b.z) + reach -
                                  spec.originZ) /
                                 texel) +
                    1,
                n - 1);
            const f32 abx = b.x - a.x;
            const f32 abz = b.z - a.z;
            const f32 abLen2 =
                glm::max(abx * abx + abz * abz, 1.0e-6f);
            for (i32 row = r0; row <= r1; ++row) {
                for (i32 col = c0; col <= c1; ++col) {
                    const f32 x = spec.x(static_cast<u32>(col));
                    const f32 z = spec.z(static_cast<u32>(row));
                    const f32 t = glm::clamp(
                        ((x - a.x) * abx + (z - a.z) * abz) / abLen2,
                        0.0f, 1.0f);
                    const f32 px = a.x + t * abx;
                    const f32 pz = a.z + t * abz;
                    const f32 dx = x - px;
                    const f32 dz = z - pz;
                    const f32 dist =
                        std::sqrt(dx * dx + dz * dz);
                    const f32 hw =
                        glm::mix(a.halfWidth, b.halfWidth, t);
                    // The carve wets past the law width: its shoulder
                    // cuts under the waterline out to ~1.4x hw (the
                    // ribbon quad spans the same). Water is PLACED on
                    // every carved-under texel of that footprint, not
                    // just the law ribbon — the dug apron between
                    // ribbon and bank otherwise waits on the pinned
                    // reservoirs' capped pour behind the settle
                    // curtain: a dry band under the waterline
                    // (measured dev). The depth gates below keep the
                    // placement on genuinely submerged ground.
                    if (dist > hw * 1.4f) {
                        continue;
                    }
                    const size_t i =
                        static_cast<size_t>(row) * spec.n +
                        static_cast<size_t>(col);
                    if (hw < minHalfWidth) {
                        // Too narrow to pin: brook relief only — the
                        // sim still derives the water, extraction just
                        // stops hiding its thin film. The relief stays
                        // on the law ribbon (the brook carve has no
                        // shoulder apron worth placing).
                        if (dist <= hw) {
                            state.brookMask[i] = 1;
                        }
                        continue;
                    }
                    const f32 surf = glm::min(
                        glm::mix(a.surface, b.surface, t), segCap);
                    const f32 ground = state.terrain[i];
                    // Banks never pin/seed (artesian lesson); and a
                    // surface hanging absurdly high over the ground
                    // (residual data error past the reconciled bed
                    // caps) is skipped rather than materialized. The
                    // plausible-depth ceiling scales with the local
                    // half-width: a wide fleuve legitimately carves
                    // a deep bed (a flat 9 m cap silently skipped the
                    // CENTER of wide courses — dry mid-river between
                    // pinned banks, measured dev), while a narrow
                    // residual ribbon keeps the tight cap.
                    if (ground > surf - 0.3f ||
                        surf - ground > glm::max(9.0f, 1.5f * hw)) {
                        continue;
                    }
                    if (state.depth[i] < 0.01f) {
                        state.depth[i] = surf - ground;
                    }
                    // Pin core: eroded one texel inside the ribbon.
                    if (dist <= hw - texel) {
                        state.pinned[i] =
                            glm::max(state.pinned[i], surf);
                    }
                }
            }
        }
    }
}

void extractSnapshot(WaterSimState& state, const WaterSimParams& params,
                     WaterSimSnapshot& out, u32 puddleMode) {
    const GridSpec& spec = state.spec;
    const size_t cells = spec.cells();
    const u32 n = spec.n;
    out.spec = spec;
    out.marginCells = params.marginCells;
    out.surface.assign(cells, kWaterInfoDry);
    out.depth.assign(cells, 0.0f);
    out.velX.assign(cells, 0.0f);
    out.velZ.assign(cells, 0.0f);
    out.gpuMap.assign(cells * 4, 0); // a half's zero is all bits clear
    out.meshVerts.clear();
    out.meshIndices.clear();
    // The mesh of a window changes little from a tick to the next: it is
    // given the room the last one took, instead of growing by doubling.
    thread_local size_t vertsLast = 0;
    thread_local size_t indicesLast = 0;
    out.meshVerts.reserve(vertsLast + vertsLast / 8);
    out.meshIndices.reserve(indicesLast + indicesLast / 8);
    const f32 texel = spec.texelSize;
    if (state.wetMask.size() != cells) {
        state.wetMask.assign(cells, 0);
    }

    // --- Pass 1: HYSTERETIC wetness (docs/PAYSAGE.md §1.5). A
    // cell turns wet above the high threshold and only dries below the
    // low one — cells hovering at one threshold blinked whole surfaces
    // out per tick. Fast films (a waterfall face runs centimeters)
    // publish at reduced thresholds.
    for (size_t i = 0; i < cells; ++i) {
        const f32 d = state.depth[i];
        const bool wasWet = state.wetMask[i] != 0;
        // Brook relief (E4b): under a baked tier-0 ribbon the carved
        // bed guides a legitimate thin film — publish it instead of
        // hiding it with the anti-flicker thresholds.
        const bool brook = i < state.brookMask.size() &&
                           state.brookMask[i] != 0;
        f32 onThr = brook ? 0.008f : 0.03f;
        f32 holdThr = brook ? 0.003f : 0.012f;
        // Rain-puddle relief (E6): a STILL film publishes at 4 mm
        // under an active storm; a published still film keeps a low
        // hold either way, so puddles linger and evaporate away after
        // the rain instead of blinking out. Moving water never uses
        // the relief — rivers keep the anti-flicker thresholds.
        if (puddleMode != 0 && d > 0.0015f && d < onThr) {
            const f32 fx = state.fE[i] - state.fW[i];
            const f32 fz = state.fS[i] - state.fN[i];
            const f32 div = glm::max(d, 0.05f) * texel;
            if ((fx * fx + fz * fz) / (div * div) < 0.15f * 0.15f) {
                if (puddleMode >= 2) {
                    onThr = glm::min(onThr, 0.004f);
                }
                holdThr = glm::min(holdThr, 0.0015f);
            }
        }
        bool wet = d > (wasWet ? holdThr : onThr);
        if (!wet && d > (wasWet ? 0.0025f : 0.005f)) {
            const f32 fx = state.fE[i] - state.fW[i];
            const f32 fz = state.fS[i] - state.fN[i];
            const f32 div = glm::max(d, 0.05f) * texel;
            wet = (fx * fx + fz * fz) / (div * div) > 1.5f * 1.5f;
        }
        // Sea-pinned: the ocean sheet's territory, published dry.
        if (wet && state.terrain[i] < params.seaLevel &&
            state.terrain[i] + d <= params.seaLevel + 0.01f) {
            wet = false;
        }
        // (Lakes PUBLISH — the sim mesh is the lake inside the rect.
        // A "publish lakes dry, render the baked sheet everywhere"
        // variant was tried and reverted: the rasterized baked sheet
        // OVERHANGS the fall lip — a surface floating over the void
        // at every lake outlet, measured in-game. The sim mesh hugs
        // the real water; the window-boundary continuity is the
        // SHADER's job — identical recipes and a lake-for-lake
        // handover at the rim.)
        state.wetMask[i] = wet ? 1 : 0;
    }
    // --- Pass 2: connectivity (EIGHT-way — a thread descends a cliff
    // diagonally; the 4-way test erased whole waterfalls). Isolated
    // wet cells are transient spray and lose their wet memory.
    {
        vector<f32>& keepBuf = state.headBuf; // scratch reuse
        for (size_t i = 0; i < cells; ++i) {
            keepBuf[i] = 0.0f;
            if (!state.wetMask[i]) {
                continue;
            }
            const i32 col = static_cast<i32>(i % n);
            const i32 row = static_cast<i32>(i / n);
            for (i32 dz = -1; dz <= 1 && keepBuf[i] == 0.0f; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dz == 0) {
                        continue;
                    }
                    const i32 nc = col + dx;
                    const i32 nr = row + dz;
                    if (nc >= 0 && nr >= 0 && nc < static_cast<i32>(n) &&
                        nr < static_cast<i32>(n) &&
                        state.wetMask[static_cast<size_t>(nr) * n +
                                      static_cast<size_t>(nc)]) {
                        keepBuf[i] = 1.0f;
                        break;
                    }
                }
            }
        }
        for (size_t i = 0; i < cells; ++i) {
            if (state.wetMask[i] && keepBuf[i] == 0.0f) {
                state.wetMask[i] = 0;
            }
        }
    }
    // --- Pass 3: publish fields for the retained cells.
    for (size_t i = 0; i < cells; ++i) {
        const f32 d = state.depth[i];
        if (!state.wetMask[i]) {
            continue;
        }
        out.depth[i] = d;
        out.surface[i] = state.terrain[i] + d;
        const f32 flowX = state.fE[i] - state.fW[i];
        const f32 flowZ = state.fS[i] - state.fN[i];
        const f32 div = glm::max(d, 0.05f) * texel;
        f32 vx = flowX / div;
        f32 vz = flowZ / div;
        const f32 speed = dmath::hypot(vx, vz);
        if (speed > 12.0f) {
            vx *= 12.0f / speed;
            vz *= 12.0f / speed;
        }
        out.velX[i] = vx;
        out.velZ[i] = vz;
        out.gpuMap[i * 4 + 0] = glm::packHalf1x16(d);
        out.gpuMap[i * 4 + 1] = glm::packHalf1x16(vx);
        out.gpuMap[i * 4 + 2] = glm::packHalf1x16(vz);
    }

    // --- Pass 4: the ONE closed mesh — MARCHING SQUARES on the DUAL
    // grid (docs/PAYSAGE.md §1.5). Samples live at CELL CENTERS
    // (wetness, surface, depth); every 2x2 block of cells is a dual
    // cell whose wet corners pick one of the 16 contour cases. Tops
    // cover the wet-region polygon; ONE wall follows every contour
    // segment down to the column-capped bottom. The shoreline is a
    // 45-degree-chamfered polyline refined sub-texel by depth
    // interpolation — never the axis-aligned 2 m staircase — and the
    // mesh NEVER leaves the wet cells' footprint (the From Dust
    // intersection ring put geometry on dry slopes and climbed
    // hillsides — reverted, see the ledger). Extent still lives in
    // this geometry: the shader has no dryness discard at all.
    {
        const u32 dn = n - 1;
        const auto cellAt = [&](u32 c, u32 r) {
            return static_cast<size_t>(r) * n + c;
        };
        const auto wetAt = [&](u32 c, u32 r) {
            return state.wetMask[cellAt(c, r)] != 0;
        };
        const auto pushVert = [&](f32 x, f32 y, f32 z, f32 u, f32 v) {
            out.meshVerts.push_back(x);
            out.meshVerts.push_back(y);
            out.meshVerts.push_back(z);
            out.meshVerts.push_back(u);
            out.meshVerts.push_back(v);
            return static_cast<u32>(out.meshVerts.size() / 5 - 1);
        };
        const auto centerU = [&](u32 c) {
            return (static_cast<f32>(c) + 0.5f) / static_cast<f32>(n);
        };
        const auto centerV = [&](u32 r) {
            return (static_cast<f32>(r) + 0.5f) / static_cast<f32>(n);
        };
        // The slot tables are kept by the thread from a tick to the next:
        // three window-sized allocations a tick, touched for the first
        // time each, cost more than the marching itself.
        thread_local vector<u32> centerSlotKept, hSlotKept, vSlotKept;
        vector<u32>& centerSlot = centerSlotKept;
        centerSlot.assign(cells, ~0u);
        const auto centerVert = [&](u32 c, u32 r) {
            u32& slot = centerSlot[cellAt(c, r)];
            if (slot == ~0u) {
                slot = pushVert(spec.x(c), out.surface[cellAt(c, r)],
                                spec.z(r), centerU(c), centerV(r));
            }
            return slot;
        };
        // A cut dual edge (exactly one wet end) carries one contour
        // vertex, interpolated from the WET center toward the dry one
        // by the depth (iso at ~1.5 cm, clamped [0.2, 0.8] so shore
        // triangles never degenerate). The vertex sits at the WET
        // surface height — the sheet stays level to its edge, the
        // wall drops from there.
        struct EdgeV {
            u32 slot;
            f32 x, z, top, bottom;
        };
        const auto edgeInfo = [&](u32 pc, u32 pr, u32 qc, u32 qr) {
            const size_t pi = cellAt(pc, pr);
            const bool pWet = state.wetMask[pi] != 0;
            const u32 wc = pWet ? pc : qc;
            const u32 wr = pWet ? pr : qr;
            const u32 dc = pWet ? qc : pc;
            const u32 dr = pWet ? qr : pr;
            const size_t wi = cellAt(wc, wr);
            const size_t di = cellAt(dc, dr);
            const f32 d = out.depth[wi];
            const f32 t = glm::clamp(
                d > 1.0e-4f ? 1.0f - 0.015f / d : 0.5f, 0.2f, 0.8f);
            EdgeV ev;
            ev.x = glm::mix(spec.x(wc), spec.x(dc), t);
            ev.z = glm::mix(spec.z(wr), spec.z(dr), t);
            ev.top = out.surface[wi];
            const f32 ground =
                glm::mix(state.terrain[wi], state.terrain[di], t);
            // Never above the sheet: against a cliff the ground between
            // the two cells stands far over the water, and the closing
            // face ran up the wall as a shard.
            ev.bottom = glm::min(
                ev.top, glm::max(ground - 0.15f,
                                 out.surface[wi] - out.depth[wi] - 0.15f));
            ev.slot = ~0u;
            return ev;
        };
        // Shared contour-vertex slots: one per cut dual edge.
        // Horizontal edges join (c,r)-(c+1,r); vertical (c,r)-(c,r+1).
        vector<u32>& hSlot = hSlotKept;
        vector<u32>& vSlot = vSlotKept;
        hSlot.assign(static_cast<size_t>(dn) * n, ~0u);
        vSlot.assign(static_cast<size_t>(n) * dn, ~0u);
        const auto hEdge = [&](u32 c, u32 r) {
            EdgeV ev = edgeInfo(c, r, c + 1, r);
            u32& slot = hSlot[static_cast<size_t>(r) * dn + c];
            if (slot == ~0u) {
                slot = pushVert(
                    ev.x, ev.top, ev.z,
                    glm::mix(centerU(c), centerU(c + 1),
                             (ev.x - spec.x(c)) / texel),
                    centerV(r));
            }
            ev.slot = slot;
            return ev;
        };
        const auto vEdge = [&](u32 c, u32 r) {
            EdgeV ev = edgeInfo(c, r, c, r + 1);
            u32& slot = vSlot[static_cast<size_t>(r) * n + c];
            if (slot == ~0u) {
                slot = pushVert(
                    ev.x, ev.top, ev.z, centerU(c),
                    glm::mix(centerV(r), centerV(r + 1),
                             (ev.z - spec.z(r)) / texel));
            }
            ev.slot = slot;
            return ev;
        };
        const auto wall = [&](const EdgeV& a, const EdgeV& b, u32 c,
                              u32 r) {
            if (a.bottom >= a.top - 0.01f &&
                b.bottom >= b.top - 0.01f) {
                return; // degenerate sliver on flat ground
            }
            const f32 u = centerU(c);
            const f32 v = centerV(r);
            const u32 ta = pushVert(a.x, a.top, a.z, u, v);
            const u32 tb = pushVert(b.x, b.top, b.z, u, v);
            const u32 ba = pushVert(a.x, a.bottom, a.z, u, v);
            const u32 bb = pushVert(b.x, b.bottom, b.z, u, v);
            for (const u32 k : { ta, tb, bb, ta, bb, ba }) {
                out.meshIndices.push_back(k);
            }
        };
        const auto tri = [&](u32 a, u32 b, u32 cIdx) {
            out.meshIndices.push_back(a);
            out.meshIndices.push_back(b);
            out.meshIndices.push_back(cIdx);
        };
        for (u32 r = 0; r < dn; ++r) {
            for (u32 c = 0; c < dn; ++c) {
                // Corners: A=(c,r) B=(c+1,r) C=(c+1,r+1) D=(c,r+1).
                const bool wA = wetAt(c, r);
                const bool wB = wetAt(c + 1, r);
                const bool wC = wetAt(c + 1, r + 1);
                const bool wD = wetAt(c, r + 1);
                const u32 mask = (wA ? 1u : 0u) | (wB ? 2u : 0u) |
                                 (wC ? 4u : 0u) | (wD ? 8u : 0u);
                if (mask == 0u) {
                    continue;
                }
                if (mask == 15u) {
                    const u32 a = centerVert(c, r);
                    const u32 b = centerVert(c + 1, r);
                    const u32 cc = centerVert(c + 1, r + 1);
                    const u32 dd = centerVert(c, r + 1);
                    tri(a, b, cc);
                    tri(a, cc, dd);
                    continue;
                }
                switch (mask) {
                case 1u: { // A alone
                    const EdgeV ab = hEdge(c, r);
                    const EdgeV da = vEdge(c, r);
                    tri(centerVert(c, r), ab.slot, da.slot);
                    wall(ab, da, c, r);
                    break;
                }
                case 2u: { // B alone
                    const EdgeV ab = hEdge(c, r);
                    const EdgeV bc = vEdge(c + 1, r);
                    tri(centerVert(c + 1, r), bc.slot, ab.slot);
                    wall(bc, ab, c + 1, r);
                    break;
                }
                case 4u: { // C alone
                    const EdgeV bc = vEdge(c + 1, r);
                    const EdgeV cd = hEdge(c, r + 1);
                    tri(centerVert(c + 1, r + 1), cd.slot, bc.slot);
                    wall(cd, bc, c + 1, r + 1);
                    break;
                }
                case 8u: { // D alone
                    const EdgeV cd = hEdge(c, r + 1);
                    const EdgeV da = vEdge(c, r);
                    tri(centerVert(c, r + 1), da.slot, cd.slot);
                    wall(da, cd, c, r + 1);
                    break;
                }
                case 3u: { // A + B
                    const EdgeV bc = vEdge(c + 1, r);
                    const EdgeV da = vEdge(c, r);
                    const u32 a = centerVert(c, r);
                    const u32 b = centerVert(c + 1, r);
                    tri(a, b, bc.slot);
                    tri(a, bc.slot, da.slot);
                    wall(bc, da, c, r);
                    break;
                }
                case 6u: { // B + C
                    const EdgeV cd = hEdge(c, r + 1);
                    const EdgeV ab = hEdge(c, r);
                    const u32 b = centerVert(c + 1, r);
                    const u32 cc = centerVert(c + 1, r + 1);
                    tri(b, cc, cd.slot);
                    tri(b, cd.slot, ab.slot);
                    wall(cd, ab, c + 1, r);
                    break;
                }
                case 12u: { // C + D
                    const EdgeV da = vEdge(c, r);
                    const EdgeV bc = vEdge(c + 1, r);
                    const u32 cc = centerVert(c + 1, r + 1);
                    const u32 dd = centerVert(c, r + 1);
                    tri(cc, dd, da.slot);
                    tri(cc, da.slot, bc.slot);
                    wall(da, bc, c, r + 1);
                    break;
                }
                case 9u: { // D + A
                    const EdgeV ab = hEdge(c, r);
                    const EdgeV cd = hEdge(c, r + 1);
                    const u32 dd = centerVert(c, r + 1);
                    const u32 a = centerVert(c, r);
                    tri(dd, a, ab.slot);
                    tri(dd, ab.slot, cd.slot);
                    wall(ab, cd, c, r);
                    break;
                }
                case 5u: { // A + C diagonal: kept DISCONNECTED
                    const EdgeV ab = hEdge(c, r);
                    const EdgeV da = vEdge(c, r);
                    tri(centerVert(c, r), ab.slot, da.slot);
                    wall(ab, da, c, r);
                    const EdgeV cd = hEdge(c, r + 1);
                    const EdgeV bc = vEdge(c + 1, r);
                    tri(centerVert(c + 1, r + 1), cd.slot, bc.slot);
                    wall(cd, bc, c + 1, r + 1);
                    break;
                }
                case 10u: { // B + D diagonal: kept DISCONNECTED
                    const EdgeV bc = vEdge(c + 1, r);
                    const EdgeV ab = hEdge(c, r);
                    tri(centerVert(c + 1, r), bc.slot, ab.slot);
                    wall(bc, ab, c + 1, r);
                    const EdgeV da = vEdge(c, r);
                    const EdgeV cd = hEdge(c, r + 1);
                    tri(centerVert(c, r + 1), da.slot, cd.slot);
                    wall(da, cd, c, r + 1);
                    break;
                }
                case 7u: { // D dry
                    const EdgeV cd = hEdge(c, r + 1);
                    const EdgeV da = vEdge(c, r);
                    const u32 a = centerVert(c, r);
                    const u32 b = centerVert(c + 1, r);
                    const u32 cc = centerVert(c + 1, r + 1);
                    tri(a, b, cc);
                    tri(a, cc, cd.slot);
                    tri(a, cd.slot, da.slot);
                    wall(cd, da, c, r);
                    break;
                }
                case 14u: { // A dry
                    const EdgeV ab = hEdge(c, r);
                    const EdgeV da = vEdge(c, r);
                    const u32 b = centerVert(c + 1, r);
                    const u32 cc = centerVert(c + 1, r + 1);
                    const u32 dd = centerVert(c, r + 1);
                    tri(b, cc, dd);
                    tri(b, dd, da.slot);
                    tri(b, da.slot, ab.slot);
                    wall(da, ab, c + 1, r);
                    break;
                }
                case 13u: { // B dry
                    const EdgeV ab = hEdge(c, r);
                    const EdgeV bc = vEdge(c + 1, r);
                    const u32 cc = centerVert(c + 1, r + 1);
                    const u32 dd = centerVert(c, r + 1);
                    const u32 a = centerVert(c, r);
                    tri(cc, dd, a);
                    tri(cc, a, ab.slot);
                    tri(cc, ab.slot, bc.slot);
                    wall(ab, bc, c, r);
                    break;
                }
                case 11u: { // C dry
                    const EdgeV bc = vEdge(c + 1, r);
                    const EdgeV cd = hEdge(c, r + 1);
                    const u32 dd = centerVert(c, r + 1);
                    const u32 a = centerVert(c, r);
                    const u32 b = centerVert(c + 1, r);
                    tri(dd, a, b);
                    tri(dd, b, bc.slot);
                    tri(dd, bc.slot, cd.slot);
                    wall(bc, cd, c, r + 1);
                    break;
                }
                default:
                    break;
                }
            }
        }
    }
    vertsLast = out.meshVerts.size();
    indicesLast = out.meshIndices.size();
}

WaterSimState preRollWindow(const GridSpec& spec, const HeightFn& height,
                            const WaterSimParams& params,
                            const vector<WaterSource>& sources) {
    WaterSimState state;
    state.spec = spec;
    fillTerrain(spec, height, state.terrain);
    // Offline multigrid to (approximate) equilibrium at the validated
    // Courant point — a few seconds of worker time replacing minutes
    // of visible filling. dryThreshold 0: the live state keeps films.
    terraingen::WaterSolveParams solve;
    solve.rainRate = params.rainRate;
    solve.evaporationRate = params.evaporationRate;
    solve.seaLevel = params.seaLevel;
    solve.dt = 0.05f * std::sqrt(spec.texelSize / 2.0f);
    solve.friction = params.friction;
    solve.dryThreshold = 0.0f;
    // No flood warm start: it invented phantom lakes in every
    // window-enclosed valley (see initWindow). Channels fill from the
    // sources + rain over the burst budget instead.
    solve.warmStart = false;
    solve.multigrid = true;
    solve.maxIterations = 4000;
    solve.fineIterations = 1500;
    const terraingen::WaterSolveResult settled =
        terraingen::solveSteadyWater(spec, state.terrain, solve,
                                     &sources);
    const size_t cells = spec.cells();
    state.depth = settled.depth;
    state.fE.assign(cells, 0.0f);
    state.fW.assign(cells, 0.0f);
    state.fS.assign(cells, 0.0f);
    state.fN.assign(cells, 0.0f);
    state.headBuf.assign(cells, 0.0f);
    state.scratch.assign(cells, 0.0f);
    state.pinned.assign(cells, kWaterInfoDry);
    pinSea(state, state.depth, params.seaLevel);
    zeroBorderWalls(state);
    return state;
}

vector<terraingen::WaterSource> entrySourcesFromBodies(
    const WaterBodies& bodies, const terraingen::GridSpec& spec,
    const vector<terraingen::WaterSource>& master,
    const WaterSimParams& params, f32 pinnedHalfWidth) {
    using terraingen::WaterSource;
    terraingen::WaterSolveParams runoff;
    runoff.rainRate = params.rainRate;
    const f32 maxX = spec.originX +
                     static_cast<f32>(spec.n - 1) * spec.texelSize;
    const f32 maxZ = spec.originZ +
                     static_cast<f32>(spec.n - 1) * spec.texelSize;
    const auto inside = [&](f32 x, f32 z) {
        return x >= spec.originX && x <= maxX && z >= spec.originZ &&
               z <= maxZ;
    };
    const f32 boost = params.bakedDischargeBoost;
    const auto nodeQ = [&](const RiverNode& node) {
        const f32 area =
            node.area > 0.0f
                ? node.area
                : terraingen::riverAreaFromHalfWidth(node.halfWidth);
        return boost * terraingen::runoffDischarge(area, runoff);
    };
    vector<WaterSource> out;
    for (const RiverSurface& river : bodies.rivers) {
        // A HEAD inside the window injects its own discharge (it
        // crosses no boundary and sits under the pin threshold: with
        // nothing here, its pre-roll water drained and the channel
        // stayed dry).
        if (!river.nodes.empty()) {
            const RiverNode& head = river.nodes.front();
            // Only a TRUE head injects: a run that merely RESUMES
            // (after a lake or pool sheet, or a tile-seam split)
            // re-injected the course's full discharge at every cut —
            // brooks ran visibly fatter downstream of each pool. A
            // lake outlet keeps its injection (the course's water
            // comes from a basin the window never integrates).
            const bool trueHead =
                river.headIsSource != 0 ||
                river.headType ==
                    static_cast<u32>(terraingen::RiverHeadType::LakeOutlet);
            if (trueHead && inside(head.x, head.z) &&
                head.halfWidth < pinnedHalfWidth) {
                out.push_back(
                    { head.x, head.z, glm::min(nodeQ(head), 90.0f) });
            }
        }
        // DISTRIBUTED runoff along in-window reaches: the drainage
        // area GROWS along a course as its local basin feeds it —
        // inject that growth (the discharge delta between consecutive
        // nodes, accumulated to a threshold). Pinned-wide reaches skip
        // it (the reservoir supplies).
        f32 accum = 0.0f;
        for (size_t k = 1; k < river.nodes.size(); ++k) {
            const RiverNode& na = river.nodes[k - 1];
            const RiverNode& nb = river.nodes[k];
            if (inside(na.x, na.z) && inside(nb.x, nb.z) &&
                nb.halfWidth < pinnedHalfWidth) {
                accum += glm::max(0.0f, nodeQ(nb) - nodeQ(na));
                if (accum >= 0.05f) {
                    out.push_back(
                        { nb.x, nb.z, glm::min(accum, 90.0f) });
                    accum = 0.0f;
                }
            }
        }
        for (size_t k = 1; k < river.nodes.size(); ++k) {
            const RiverNode& a = river.nodes[k - 1];
            const RiverNode& b = river.nodes[k];
            if (inside(a.x, a.z) || !inside(b.x, b.z)) {
                continue;
            }
            bool nearMaster = false;
            for (const WaterSource& m : master) {
                const f32 dx = m.x - b.x;
                const f32 dz = m.z - b.z;
                if (dx * dx + dz * dz < 80.0f * 80.0f) {
                    nearMaster = true;
                    break;
                }
            }
            if (nearMaster) {
                continue;
            }
            // A ribbon wide enough to be PINNED supplies itself
            // through its reservoir cells — injecting an entry source
            // on top would double its discharge.
            if (b.halfWidth >= pinnedHalfWidth) {
                continue;
            }
            out.push_back(
                { b.x, b.z, glm::min(nodeQ(b), 360.0f) });
        }
    }
    return out;
}

LiveStepResult stepLiveWindow(
    WaterSimState& state, const WaterSimParams& params,
    const HeightFn& height, const WaterBodies* bodies,
    const BoundarySourcesFn& boundary,
    vector<terraingen::WaterSource> sources,
    const vector<terraingen::WaterSource>& runtimeSources,
    const vector<sptr<const WaterSimState>>& crumbs,
    const LiveStepRequest& request) {
    LiveStepResult out;
    u32 substeps = request.substeps;
    const bool moved = request.dCol != 0 || request.dRow != 0;
    if (request.refreshGround) {
        refreshTerrain(state, height);
    }
    if (moved) {
        scrollWindow(state, request.dCol, request.dRow, height,
                     params.seaLevel, crumbs.empty() ? nullptr : &crumbs);
    }
    if (moved || request.refreshSources) {
        const auto& sp = state.spec;
        const f32 sMaxX =
            sp.originX + static_cast<f32>(sp.n - 1) * sp.texelSize;
        const f32 sMaxZ =
            sp.originZ + static_cast<f32>(sp.n - 1) * sp.texelSize;
        sources.clear();
        if (boundary) {
            sources = boundary(sp.originX, sp.originZ, sMaxX, sMaxZ);
        }
        if (bodies) {
            const auto baked = entrySourcesFromBodies(
                *bodies, sp, sources, params, request.pinRiverHalfWidth);
            sources.insert(sources.end(), baked.begin(), baked.end());
        }
        out.sourcesFresh = true;
    }
    if (bodies &&
        (request.refreshGround || moved || request.refreshSources)) {
        // Ground or window moved, or the pin law changed:
        // re-rasterize the reservoirs (and apply them — at least one
        // substep).
        pinLakes(state, *bodies);
        pinRivers(state, *bodies, request.pinRiverHalfWidth);
        substeps = glm::max(substeps, 1u);
    }
    // The storm multiplies the KERNEL rain only (up to 10x at full
    // intensity) — the source-law rainRate stays the calibrated
    // baseline, so river supply ignores the sky.
    WaterSimParams stepParams = params;
    stepParams.rainRate *= 1.0f + 9.0f * request.rainIntensity;
    // Runtime (gameplay) springs ride the step only: appended here,
    // never stored in `sources` — that list becomes the caller's source
    // cache on a fresh scroll and would double them next job.
    vector<terraingen::WaterSource> stepSources = sources;
    stepSources.insert(stepSources.end(), runtimeSources.begin(),
                       runtimeSources.end());
    stepWindow(state, stepParams, stepSources, substeps);
    auto snap = std::make_shared<WaterSimSnapshot>();
    const u32 puddleMode =
        request.rainPuddles ? (request.rainIntensity >= 0.2f ? 2u : 1u)
                            : 0u;
    extractSnapshot(state, params, *snap, puddleMode);
    f64 volume = 0.0;
    for (const f32 d : snap->depth) {
        volume += d;
    }
    out.volume = volume * state.spec.texelSize * state.spec.texelSize;
    out.snap = std::move(snap);
    out.sources = std::move(sources);
    return out;
}

namespace {
// Dump versions: the params struct is written whole; an older dump
// reads as a PREFIX of the current struct, the appended fields taking
// their defaults (one entry per version, newest first).
constexpr char kDumpMagic[4] = { 'W', 'S', 'D', '3' };
constexpr char kDumpMagicV2[4] = { 'W', 'S', 'D', '2' };
constexpr char kDumpMagicV1[4] = { 'W', 'S', 'D', '1' };
struct DumpVersion {
    const char* magic;
    size_t paramBytes; // of WaterSimParams present in the file
};
constexpr DumpVersion kDumpVersions[] = {
    { kDumpMagic, sizeof(WaterSimParams) },
    { kDumpMagicV2, sizeof(WaterSimParams) - sizeof(f32) },
    { kDumpMagicV1, sizeof(WaterSimParams) - 2 * sizeof(f32) },
};
}

bool dumpSimState(const WaterSimState& state,
                  const WaterSimParams& params,
                  const vector<terraingen::WaterSource>& sources,
                  const char* path) {
    if (!state.valid()) {
        return false;
    }
    std::ofstream file { path, std::ios::binary | std::ios::trunc };
    if (!file) {
        LOG_ERROR("dumpSimState: cannot open {}", path);
        return false;
    }
    const auto write = [&](const auto& v) {
        file.write(reinterpret_cast<const char*>(&v), sizeof(v));
    };
    const auto writePlane = [&](const vector<f32>& plane) {
        file.write(reinterpret_cast<const char*>(plane.data()),
                   static_cast<std::streamsize>(plane.size() *
                                                sizeof(f32)));
    };
    file.write(kDumpMagic, 4);
    write(state.spec.n);
    write(state.spec.originX);
    write(state.spec.originZ);
    write(state.spec.texelSize);
    write(params);
    const u32 count = static_cast<u32>(sources.size());
    write(count);
    for (const terraingen::WaterSource& s : sources) {
        write(s);
    }
    writePlane(state.terrain);
    writePlane(state.depth);
    writePlane(state.fE);
    writePlane(state.fW);
    writePlane(state.fS);
    writePlane(state.fN);
    const bool hasPins = state.pinned.size() == state.spec.cells();
    const u8 pins = hasPins ? 1 : 0;
    write(pins);
    if (hasPins) {
        writePlane(state.pinned);
    }
    // Appended LAST (E4b): older readers stop before it, the loader
    // tolerates its absence in older dumps.
    const bool hasBrooks =
        state.brookMask.size() == state.spec.cells();
    const u8 brooks = hasBrooks ? 1 : 0;
    write(brooks);
    if (hasBrooks) {
        file.write(
            reinterpret_cast<const char*>(state.brookMask.data()),
            static_cast<std::streamsize>(state.brookMask.size()));
    }
    return static_cast<bool>(file);
}

bool loadSimState(const char* path, WaterSimState& state,
                  WaterSimParams& params,
                  vector<terraingen::WaterSource>& sources) {
    std::ifstream file { path, std::ios::binary };
    if (!file) {
        LOG_ERROR("loadSimState: cannot open {}", path);
        return false;
    }
    const auto read = [&](auto& v) {
        file.read(reinterpret_cast<char*>(&v), sizeof(v));
    };
    char magic[4] = {};
    file.read(magic, 4);
    const DumpVersion* version = nullptr;
    for (const DumpVersion& v : kDumpVersions) {
        if (std::memcmp(magic, v.magic, 4) == 0) {
            version = &v;
            break;
        }
    }
    read(state.spec.n);
    read(state.spec.originX);
    read(state.spec.originZ);
    read(state.spec.texelSize);
    // The fields an older dump lacks keep the defaults `params` was
    // constructed with.
    params = WaterSimParams {};
    file.read(reinterpret_cast<char*>(&params),
              static_cast<std::streamsize>(
                  version ? version->paramBytes : sizeof(WaterSimParams)));
    if (!file || !version || state.spec.n < 8 ||
        state.spec.n > 4096 || state.spec.texelSize <= 0.0f) {
        LOG_ERROR("loadSimState: not a WSD dump: {}", path);
        return false;
    }
    u32 count = 0;
    read(count);
    if (!file || count > 4096) {
        return false;
    }
    sources.resize(count);
    for (terraingen::WaterSource& s : sources) {
        read(s);
    }
    const size_t cells = state.spec.cells();
    const auto readPlane = [&](vector<f32>& plane) {
        plane.resize(cells);
        file.read(reinterpret_cast<char*>(plane.data()),
                  static_cast<std::streamsize>(cells * sizeof(f32)));
    };
    readPlane(state.terrain);
    readPlane(state.depth);
    readPlane(state.fE);
    readPlane(state.fW);
    readPlane(state.fS);
    readPlane(state.fN);
    u8 pins = 0;
    read(pins);
    if (pins != 0) {
        readPlane(state.pinned);
    } else {
        state.pinned.assign(cells, kWaterInfoDry);
    }
    // Brook footprints: appended after the pins (E4b) — absent in
    // older dumps, which end here.
    state.brookMask.assign(cells, 0);
    u8 brooks = 0;
    read(brooks);
    if (file && brooks != 0) {
        file.read(reinterpret_cast<char*>(state.brookMask.data()),
                  static_cast<std::streamsize>(cells));
    }
    file.clear(); // absence of the appended block is not an error
    state.headBuf.assign(cells, 0.0f);
    state.scratch.assign(cells, 0.0f);
    return static_cast<bool>(file);
}

CachedWindowPick chooseCachedWindow(
    const vector<terraingen::GridSpec>& cached,
    const terraingen::GridSpec& target, f32 minOverlap) {
    CachedWindowPick pick;
    f32 best = glm::max(minOverlap, 1.0e-4f);
    const f32 texel = target.texelSize;
    const i32 n = static_cast<i32>(target.n);
    for (size_t c = 0; c < cached.size(); ++c) {
        const terraingen::GridSpec& spec = cached[c];
        if (spec.n != target.n ||
            std::abs(spec.texelSize - texel) > 1.0e-3f) {
            continue; // knob changed since it was cached
        }
        // Origins are texel-snapped, so the shift is (near-)integral.
        const f32 fCol = (target.originX - spec.originX) / texel;
        const f32 fRow = (target.originZ - spec.originZ) / texel;
        const i32 dCol = static_cast<i32>(std::lround(fCol));
        const i32 dRow = static_cast<i32>(std::lround(fRow));
        if (std::abs(fCol - static_cast<f32>(dCol)) > 0.01f ||
            std::abs(fRow - static_cast<f32>(dRow)) > 0.01f) {
            continue; // off-grid (shouldn't happen — be safe)
        }
        const i32 keepX = n - std::abs(dCol);
        const i32 keepZ = n - std::abs(dRow);
        if (keepX <= 0 || keepZ <= 0) {
            continue; // disjoint
        }
        const f32 overlap = static_cast<f32>(keepX) *
                            static_cast<f32>(keepZ) /
                            (static_cast<f32>(n) * static_cast<f32>(n));
        if (overlap > best) {
            best = overlap;
            pick.index = static_cast<i32>(c);
            pick.dCol = dCol;
            pick.dRow = dRow;
        }
    }
    return pick;
}

WaterSimSample sampleSnapshot(const WaterSimSnapshot& snap, f32 x,
                              f32 z) {
    WaterSimSample out;
    const GridSpec& spec = snap.spec;
    if (spec.n < 2 || snap.depth.size() != spec.cells()) {
        return out;
    }
    const f32 margin =
        static_cast<f32>(snap.marginCells) * spec.texelSize;
    const f32 span = static_cast<f32>(spec.n - 1) * spec.texelSize;
    if (x < spec.originX + margin || z < spec.originZ + margin ||
        x > spec.originX + span - margin ||
        z > spec.originZ + span - margin) {
        return out;
    }
    const f32 u = glm::clamp((x - spec.originX) / spec.texelSize, 0.0f,
                             static_cast<f32>(spec.n - 1));
    const f32 v = glm::clamp((z - spec.originZ) / spec.texelSize, 0.0f,
                             static_cast<f32>(spec.n - 1));
    const u32 u0 = glm::min(static_cast<u32>(u), spec.n - 2);
    const u32 v0 = glm::min(static_cast<u32>(v), spec.n - 2);
    const f32 tu = u - static_cast<f32>(u0);
    const f32 tv = v - static_cast<f32>(v0);
    const f32 w[4] = { (1.0f - tu) * (1.0f - tv), tu * (1.0f - tv),
                       (1.0f - tu) * tv, tu * tv };
    const size_t at[4] = { static_cast<size_t>(v0) * spec.n + u0,
                           static_cast<size_t>(v0) * spec.n + u0 + 1,
                           static_cast<size_t>(v0 + 1) * spec.n + u0,
                           static_cast<size_t>(v0 + 1) * spec.n + u0 +
                               1 };
    f32 wetWeight = 0.0f;
    for (i32 k = 0; k < 4; ++k) {
        const size_t i = at[k];
        const f32 d = snap.depth[i];
        out.depth += w[k] * d;
        if (d > 0.0f) {
            wetWeight += w[k];
            out.surface += w[k] * snap.surface[i];
            out.velocityX += w[k] * snap.velX[i];
            out.velocityZ += w[k] * snap.velZ[i];
        }
    }
    if (wetWeight > 0.0f) {
        const f32 inv = 1.0f / wetWeight;
        out.surface *= inv;
        out.velocityX *= inv;
        out.velocityZ *= inv;
    }
    return out;
}

} // namespace render::terrain
