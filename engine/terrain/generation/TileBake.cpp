#include <chrono>
#include <cstdio>

#include "engine/core/DetMath.hpp"
#include "engine/core/ParallelRows.hpp"
#include "engine/core/Log.hpp"
#include "engine/terrain/generation/TileBake.hpp"
#include "engine/terrain/generation/MapHydrology.hpp"
#include "engine/terrain/generation/MapLine.hpp"
#include "engine/terrain/generation/GridOps.hpp"

#include <algorithm>
#include <cmath>
#include <queue>

#include <glm/glm.hpp>

#include "engine/core/Assert.hpp"
#include "engine/reflect/Fields.hpp"

namespace render::terraingen {

namespace {

// Snap a world span to a whole texel count (grids must land exactly on
// texel corners for the crop indexing below).
u32 texels(f32 meters, f32 texel) {
    return static_cast<u32>(std::lround(meters / texel));
}

GridSpec simSpecFor(const TileBakeParams& params, i32 tx, i32 tz) {
    GridSpec sim;
    sim.texelSize = params.macroTexel;
    sim.originX =
        static_cast<f32>(tx) * params.tileSize - params.apron;
    sim.originZ =
        static_cast<f32>(tz) * params.tileSize - params.apron;
    sim.n = texels(params.tileSize + 2.0f * params.apron,
                   params.macroTexel) +
            1;
    return sim;
}

// Bounded-map border transitions: shaped BEFORE the imprint (a
// master course may carve its gorge through a range — the river
// exit) and BEFORE the erosion (a sea arm is a perfect drainage
// outlet).
void shapeMapBorders(const TileBakeParams& params,
                     const ProceduralControls& controls,
                     const GridSpec& sim, MacroResult& macro) {
    if (!params.mapGrid.valid) {
        return;
    }
    core::parallelRows(sim.n, [&](u32 row) {
        for (u32 col = 0; col < sim.n; ++col) {
            f32& h =
                macro.height[static_cast<size_t>(row) * sim.n +
                             col];
            h = applyMapGridShape(controls, params.macro,
                                  params.mapGrid, sim.x(col),
                                  sim.z(row), h);
        }
    });
}

// Sediment fills the socle's LOCAL closed basins BEFORE the
// erosion: with the hard cut budget the fastscape can no longer
// breach every dimple of the relief carrier, and each one became a
// lake (141 on the first budgeted map). The dimples are found on
// the HIGH-PASS of a 64 m copy (a ~1 km box mean removed — the
// lowland enclosed by its province is not a dimple, a flood of the
// raw surface drowned the whole map to its far spill), flooded to
// their local spill with a draining slope; the fill depth comes
// back bilinearly, on calm ground. The versants keep their basins
// (the erosion dissects them, the budget is wide there).
void fillCalmDimples(const TileBakeParams& params, const GridSpec& sim,
                     MacroResult& macro) {
    const u32 step = glm::max(
        1u, static_cast<u32>(std::lround(64.0f / sim.texelSize)));
    const GridSpec coarse { sim.originX, sim.originZ,
                            sim.texelSize * static_cast<f32>(step),
                            (sim.n - 1) / step + 1 };
    vector<f32> h(coarse.cells());
    for (u32 row = 0; row < coarse.n; ++row) {
        for (u32 col = 0; col < coarse.n; ++col) {
            h[static_cast<size_t>(row) * coarse.n + col] =
                macro.height[static_cast<size_t>(row * step) *
                                 sim.n +
                             col * step];
        }
    }
    vector<f32> low = h;
    for (u32 pass = 0; pass < 60; ++pass) { // ~1 km box mean
        low = boxBlur3(coarse, low);
    }
    vector<f32> hp(coarse.cells());
    for (size_t i = 0; i < hp.size(); ++i) {
        hp[i] = h[i] - low[i];
    }
    const vector<f32> filled =
        priorityFloodFill(coarse, hp, -1.0e9f, 1.0e-3f);
    // Dimples only: a hollow deeper than this between two ridges
    // is a valley the walker descends into, not a pond to fill.
    vector<f32> depth(coarse.cells());
    for (size_t i = 0; i < depth.size(); ++i) {
        depth[i] = glm::clamp(filled[i] - hp[i], 0.0f,
                              params.dimpleFillMax);
    }
    core::parallelRows(sim.n, [&](u32 row) {
        for (u32 col = 0; col < sim.n; ++col) {
            const size_t i = static_cast<size_t>(row) * sim.n + col;
            if (macro.height[i] <= params.macro.seaLevel) {
                continue;
            }
            f32 w = glm::smoothstep(0.25f, 0.75f, macro.calm[i]);
            if (!macro.basin.empty()) {
                // A designed basin is water: never filled.
                w *= 1.0f - glm::smoothstep(0.5f, 2.0f, macro.basin[i]);
            }
            if (w <= 0.0f) {
                continue;
            }
            macro.height[i] +=
                w * bilinearGrid(coarse, depth,
                                 static_cast<f32>(col) /
                                     static_cast<f32>(step),
                                 static_cast<f32>(row) /
                                     static_cast<f32>(step));
        }
    });
}

// The fleuve imprint — the "authored -> S1 before erosion" slot: the
// master courses carve their channel, plain and monotone bed into
// the macro BEFORE the fastscape, which then sculpts around them
// (imprintKeep). The apron makes neighbours stamp identically.
vector<f32> imprintFleuves(const TileBakeParams& params,
                           const ProceduralControls& controls,
                           const MacroParams& macroParams,
                           const GridSpec& sim, MacroResult& macro) {
    vector<f32> imprintKeep(sim.cells(), 0.0f);
    MasterNetworkParams network = params.network;
    network.seaLevel = params.macro.seaLevel;
    network.mapGrid = params.mapGrid;
    imprintMasterChannels(sim, macro, imprintKeep, controls, macroParams,
                          network, params.imprint,
                          params.hydrology.widthLaw());
    return imprintKeep;
}

// Passability corridors soften the erosion locally: softer rock
// (higher k -> LOWER equilibrium slopes: the physics of a mountain
// pass) and smoother scree. Heights are never touched directly.
// The uplift/plains/lithology character below applies with or without
// corridors; only the corridor softening itself is gated on `gentle`.
BiomeCharacter erosionCharacter(const TileBakeParams& params,
                                const GridSpec& sim,
                                const MacroResult& macro) {
    BiomeCharacter character =
        biomeCharacter(sim, macro.biome, params.biomeErosion);
    if (character.erodibility.empty()) {
        const size_t cells = sim.cells();
        character.erodibility.assign(cells, 1.0f);
        character.talusScale.assign(cells, 1.0f);
        character.capacityScale.assign(cells, 1.0f);
        character.fineScale.assign(cells, 1.0f);
    }
    for (size_t i = 0; i < macro.gentle.size(); ++i) {
        const f32 g = macro.gentle[i];
        character.erodibility[i] *= 1.0f + 1.6f * g;
        character.talusScale[i] *= 1.0f - 0.25f * g;
    }
    // Ranges shed steeper: a lower angle of repose where the uplift
    // is strong relaxes aretes into walkable scree shoulders. And
    // TRUE plains are soft sediment: doubled erodibility halves
    // their valley slopes — but only where no orogeny runs, no hill
    // chain rolls and no massif plateau stands. Foothills and hill
    // country keep hard rock: fastscape base-level lowering
    // propagates upstream, so a soft ring around a massif pulls its
    // summits down over the iterations.
    for (size_t i = 0; i < macro.uplift.size(); ++i) {
        const f32 u = glm::smoothstep(0.15f, 0.5f, macro.uplift[i]);
        character.talusScale[i] *= 1.0f - 0.3f * u;
        const f32 plain =
            (1.0f - glm::smoothstep(0.03f, 0.15f, macro.uplift[i])) *
            (1.0f -
             glm::smoothstep(30.0f, 90.0f, macro.hillRelief[i])) *
            (1.0f -
             glm::smoothstep(60.0f, 180.0f, macro.plateau[i]));
        character.erodibility[i] *= 1.0f + 0.3f * plain;
        // Lithology: hard pockets erode slow and hold steeper
        // scree, soft pockets roll — neutralized where a corridor
        // runs (a pass is a promise) and clamped so the stacked
        // factors (biome, plains, gentle) never run away.
        if (!macro.hardness.empty()) {
            const f32 gentleHere =
                i < macro.gentle.size() ? macro.gentle[i] : 0.0f;
            const f32 hard =
                glm::mix(macro.hardness[i], 0.5f, gentleHere);
            character.erodibility[i] *=
                glm::mix(1.6f, 0.55f, hard);
            character.talusScale[i] *= glm::mix(0.9f, 1.25f, hard);
        }
        // Calm socles shed gentle (a softer talus rounds what the
        // budget leaves) and fill flat; their erodibility is NOT
        // boosted any more — the cut budget below is what keeps
        // the walking rhythm, a soft socle only eroded faster.
        if (i < macro.calm.size()) {
            const f32 calm = macro.calm[i];
            const f32 low =
                1.0f - glm::smoothstep(
                           150.0f, 400.0f,
                           macro.height[i] - params.macro.seaLevel);
            character.talusScale[i] *= 1.0f - 0.2f * calm;
            // Sediment fills the low socle floors flat: LOWER
            // capacity makes the flux drop its load here
            // (deposition fires where flux exceeds capacity).
            character.capacityScale[i] *= 1.0f - 0.5f * calm * low;
        }
        character.erodibility[i] =
            glm::clamp(character.erodibility[i], 0.4f, 3.0f);
        character.talusScale[i] =
            glm::clamp(character.talusScale[i], 0.5f, 1.6f);
        // The plan's cliffs hold: a designed wall is not scree.
        if (i < macro.cliff.size()) {
            character.talusScale[i] *= 1.0f + 2.0f * macro.cliff[i];
        }
    }
    return character;
}

// The erosion's two per-texel bounds: `keep` re-blends toward the
// input height (the lifts, the border ridges and the imprinted
// channels survive the stream power), `maxCut` is the HARD cut budget
// (docs/PAYSAGE.md §7.5).
struct ErosionBounds {
    vector<f32> keep;
    vector<f32> maxCut;
};

ErosionBounds erosionBounds(const TileBakeParams& params,
                            const ProceduralControls& controls,
                            const GridSpec& sim, const MacroResult& macro,
                            const vector<f32>& imprintKeep) {
    // Base lifts (swell, old-massif plateau) partially survive the
    // stream power: without this keep, the fastscape carves highlands
    // back toward sea base level and summits lose most of the lift.
    vector<f32> keep(macro.plateau.size());
    // Crest field for the graduated keep: what stands above the ~500 m
    // mean is a crest and deserves full protection; the mid-slopes
    // below give their keep back to the erosion (the measured profile:
    // dissection belongs to the flanks, summits only need shaping).
    vector<f32> crest;
    if (params.keepCrestFade > 0.0f) {
        vector<f32> mean = macro.height;
        for (u32 pass = 0; pass < 30; ++pass) {
            mean = boxBlur3(sim, mean);
        }
        crest.resize(macro.height.size());
        for (size_t i = 0; i < crest.size(); ++i) {
            crest[i] = glm::smoothstep(10.0f, 80.0f,
                                       macro.height[i] - mean[i]);
        }
    }
    // The ridge factor of the border ranges, kept for the budget.
    vector<f32> ridgeFactor(macro.plateau.size(), 0.0f);
    core::parallelRows(sim.n, [&](u32 gridRow) {
        const size_t rowEnd = glm::min(
            macro.plateau.size(), (static_cast<size_t>(gridRow) + 1) * sim.n);
        for (size_t i = static_cast<size_t>(gridRow) * sim.n; i < rowEnd; ++i) {
            // The pieces' lift resists the carve (the summit survives,
            // the flanks dissect); the socles are protected by the cut
            // budget instead.
            keep[i] = glm::min(kPlateauKeepMax,
                               macro.plateau[i] * kPlateauKeepCoef);
            if (!crest.empty()) {
                keep[i] *= glm::mix(1.0f - params.keepCrestFade, 1.0f,
                                    crest[i]);
            }
            // The border ranges resist too: the artificial crest has no
            // plateau field — without this keep the fastscape carved a
            // 670 m crest down to a 313 m median.
            if (params.mapGrid.valid) {
                const u32 col = static_cast<u32>(i % sim.n);
                const u32 row = static_cast<u32>(i / sim.n);
                ridgeFactor[i] = mapGridRidgeFactor(
                    controls, params.macro, params.mapGrid, sim.x(col),
                    sim.z(row), macro.height[i]);
                keep[i] = glm::max(keep[i],
                                   kMapBorderRidgeKeep * ridgeFactor[i]);
            }
            // The imprinted fleuve channel/plain resists the fastscape: the
            // constructed course must survive erosion like a pad would.
            keep[i] = glm::max(keep[i], imprintKeep[i]);
        }
    });
    // The HARD cut budget: calm socles keep their macro (the walking
    // rhythm), everything else dissects; the imprinted channels and
    // the border ridges' cols take the rough budget (the fleuve wins
    // its bed, a col gets carved walkable).
    vector<f32> maxCut(macro.height.size());
    for (size_t i = 0; i < maxCut.size(); ++i) {
        f32 cut = glm::mix(params.roughCut, params.calmCut,
                           glm::smoothstep(0.25f, 0.75f, macro.calm[i]));
        // A DESIGNED landform (a POI kernel, a zone piece) gets a light
        // dissection, never a carve to the plain — by its absolute lift
        // or by the share of its OWN lift: a petit butte of 25 m is a
        // landmark at its scale, and the absolute floor alone let the
        // continent erosion erase it (measured: 24 -> 3 m).
        f32 designed = glm::smoothstep(30.0f, 80.0f, macro.plateau[i]);
        if (i < macro.landform.size()) {
            designed = glm::max(
                designed, glm::smoothstep(0.3f, 0.8f, macro.landform[i]));
        }
        cut = glm::mix(cut, 4.0f * params.calmCut, designed);
        // The zone's own dissection (its archetype's erosionCut): a
        // floor under the rule, off the designed landforms' flanks.
        if (i < macro.cut.size()) {
            cut = glm::max(cut, macro.cut[i] * (1.0f - designed));
        }
        // A plateau's escarpment is a designed wall too: dissected
        // lightly, never carved to the plain (a carve that depended on
        // the window's drainage).
        if (i < macro.scarp.size()) {
            cut = glm::mix(cut, 4.0f * params.calmCut, macro.scarp[i]);
        }
        if (imprintKeep[i] > 0.0f) {
            cut = params.roughCut;
        } else if (ridgeFactor[i] > 0.2f) {
            // A border range is a DESIGNED landform: the light budget
            // of a piece. The band used to take the rough budget to
            // carve its cols, and the fastscape, fed along the crest
            // into every saddle, dug a 250 m trench ALONG the line — a
            // river running the border for a kilometer (dev bug report
            // 2026-10-08). A saddle is walkable by its own lowered
            // crest (a third of the lift over 900 m): no carve needed.
            cut = 4.0f * params.calmCut;
        }
        maxCut[i] = cut;
    }
    return { std::move(keep), std::move(maxCut) };
}

// The socle keeps the RAW story relief: the thermal pass (and the
// rounding below) only sculpt the rough ground — massifs, pieces'
// flanks, versants. Blended back per texel on the control calm.
vector<f32> roughWeights(const MacroResult& macro) {
    vector<f32> roughW(macro.calm.size());
    for (size_t i = 0; i < roughW.size(); ++i) {
        roughW[i] = 1.0f - glm::smoothstep(0.25f, 0.75f, macro.calm[i]);
    }
    return roughW;
}

// Round the knife edges the orogeny built. Uplift-gated: hill tops
// and mesa rims keep their edge, peaks and aretes lose theirs.
void roundCrests(const TileBakeParams& params, const GridSpec& sim,
                 const MacroResult& macro, const vector<f32>& roughW,
                 vector<f32>& eroded) {
    RidgeRoundParams rounding = params.rounding;
    rounding.seaLevel = params.macro.seaLevel;
    vector<f32> crestWeight(macro.uplift.size());
    for (size_t i = 0; i < macro.uplift.size(); ++i) {
        crestWeight[i] =
            glm::smoothstep(0.15f, 0.5f, macro.uplift[i]);
    }
    const vector<f32> rounded =
        roundRidges(sim, eroded, rounding, &crestWeight);
    for (size_t i = 0; i < eroded.size(); ++i) {
        eroded[i] = glm::mix(eroded[i], rounded[i], roughW[i]);
    }
}

// Valley floors join the calm-socle family here: they only exist
// after erosion carved them. A floor = low local relief (mean
// absolute deviation from a ~160 m box mean) and not the pit of a
// lake basin (those belong to the water). Pure gathers — the
// stage-1 determinism contract holds.
void fuseValleyFloors(const TileBakeParams& params, const GridSpec& sim,
                      const vector<f32>& eroded, vector<f32>& calm) {
    vector<f32> mean = eroded;
    for (u32 pass = 0; pass < 10; ++pass) {
        mean = boxBlur3(sim, mean);
    }
    vector<f32> dev(sim.cells());
    for (size_t i = 0; i < dev.size(); ++i) {
        dev[i] = std::abs(eroded[i] - mean[i]);
    }
    for (u32 pass = 0; pass < 3; ++pass) {
        dev = boxBlur3(sim, dev);
    }
    const vector<f32> filled = priorityFloodFill(
        sim, eroded, params.macro.seaLevel, 1.0e-4f);
    for (size_t i = 0; i < calm.size(); ++i) {
        if (eroded[i] <= params.macro.seaLevel) {
            continue;
        }
        const f32 floor =
            (1.0f - glm::smoothstep(2.5f, 6.0f, dev[i])) *
            (1.0f -
             glm::smoothstep(1.5f, 3.0f, filled[i] - eroded[i]));
        calm[i] = glm::max(calm[i], floor);
    }
}

// Tier classification (S4 tail): the master network's TRUE drainage
// areas, once for the whole map.
void classifyMapRivers(const TileBakeParams& params,
                       const HydrologyParams& hydrology,
                       MapHydrology& out) {
    ProceduralControlParams cp = params.controls;
    cp.seed = params.worldSeed;
    MasterNetworkParams network = params.network;
    network.seaLevel = params.macro.seaLevel;
    network.mapGrid = params.mapGrid;
    const f32 windowMaxX =
        out.window.originX +
        static_cast<f32>(out.window.n - 1) * out.window.texelSize;
    const f32 windowMaxZ =
        out.window.originZ +
        static_cast<f32>(out.window.n - 1) * out.window.texelSize;
    const vector<MasterRiver> master = masterRiversNear(
        ProceduralControls { cp }, params.macro, network,
        out.window.originX, out.window.originZ, windowMaxX,
        windowMaxZ);
    classifyRivers(out.hydro.rivers, hydrology, params.worldSeed,
                   master);
}

// Mouth flare (estuaries): a course that reaches the sea opens
// over its last mouthFlareLength metres. Width-only — the ribbon
// and the S5c bed carve both read hw, so the estuary bed follows.
void flareRiverMouths(const HydrologyParams& hydrology, f32 seaLevel,
                      vector<River>& rivers) {
    if (hydrology.mouthFlare > 1.0f &&
        hydrology.mouthFlareLength > 1.0f) {
        for (River& river : rivers) {
            if (river.points.size() < 2 ||
                river.points.back().surface >
                    seaLevel + 0.5f) {
                continue;
            }
            f32 arc = 0.0f; // from the mouth, upstream
            for (size_t k = river.points.size(); k-- > 0;) {
                if (k + 1 < river.points.size()) {
                    const RiverPoint& dn = river.points[k + 1];
                    arc += dmath::hypot(river.points[k].x - dn.x,
                                      river.points[k].z - dn.z);
                }
                if (arc >= hydrology.mouthFlareLength) {
                    break;
                }
                const f32 t = 1.0f - arc / hydrology.mouthFlareLength;
                river.points[k].halfWidth *= glm::mix(
                    1.0f, hydrology.mouthFlare,
                    t * t * (3.0f - 2.0f * t));
            }
        }
    }
}

// A map's stage-1 window CUT out of the continent ground: the two grids
// share texel and lattice (the continent is baked at the maps' texel on
// the master lattice, the map window sits on it), so a node copies its
// node — bit-identical for every map that covers it. A misaligned pair
// (bench params) samples bilinearly instead.
vector<f32> cropFromContinent(const GridSpec& sim, const GridSpec& cg,
                              const vector<f32>& src) {
    vector<f32> dst(sim.cells());
    if (src.size() != cg.cells()) {
        return dst;
    }
    const f32 du = (sim.originX - cg.originX) / cg.texelSize;
    const f32 dv = (sim.originZ - cg.originZ) / cg.texelSize;
    const bool aligned =
        std::abs(sim.texelSize - cg.texelSize) < 1.0e-3f &&
        std::abs(du - std::round(du)) < 1.0e-3f &&
        std::abs(dv - std::round(dv)) < 1.0e-3f;
    if (aligned) {
        const i32 c0 = static_cast<i32>(std::lround(du));
        const i32 r0 = static_cast<i32>(std::lround(dv));
        for (u32 row = 0; row < sim.n; ++row) {
            const i32 r = glm::clamp(r0 + static_cast<i32>(row), 0,
                                     static_cast<i32>(cg.n) - 1);
            for (u32 col = 0; col < sim.n; ++col) {
                const i32 c = glm::clamp(c0 + static_cast<i32>(col), 0,
                                         static_cast<i32>(cg.n) - 1);
                dst[static_cast<size_t>(row) * sim.n + col] =
                    src[static_cast<size_t>(r) * cg.n +
                        static_cast<size_t>(c)];
            }
        }
        return dst;
    }
    for (u32 row = 0; row < sim.n; ++row) {
        for (u32 col = 0; col < sim.n; ++col) {
            dst[static_cast<size_t>(row) * sim.n + col] =
                bilinearWorld(cg, src, sim.x(col), sim.z(row));
        }
    }
    return dst;
}

} // namespace

BiomeCharacter biomeCharacter(const GridSpec& spec,
                              const vector<u8>& biome,
                              const vector<BiomeErosion>& table) {
    BiomeCharacter out;
    if (table.empty() || biome.size() != spec.cells()) {
        return out;
    }
    const BiomeErosion neutral;
    const auto entry = [&](u8 id) -> const BiomeErosion& {
        return id < table.size() ? table[id] : neutral;
    };
    const size_t cells = spec.cells();
    vector<f32> rawErod(cells);
    vector<f32> rawTalus(cells);
    vector<f32> rawCapacity(cells);
    vector<f32> rawFine(cells);
    for (size_t i = 0; i < cells; ++i) {
        const BiomeErosion& e = entry(biome[i]);
        rawErod[i] = e.erodibility;
        rawTalus[i] = e.talusScale;
        rawCapacity[i] = e.capacityScale;
        rawFine[i] = e.fineScale;
    }
    // 3x3 box blur (GridOps, deterministic row-major): the ids are
    // nearest-sampled, the blur keeps erosion from stepping at borders.
    out.erodibility = boxBlur3(spec, rawErod);
    out.talusScale = boxBlur3(spec, rawTalus);
    out.capacityScale = boxBlur3(spec, rawCapacity);
    out.fineScale = boxBlur3(spec, rawFine);
    return out;
}

TileStage1 bakeTileStage1(const TileBakeParams& params, i32 tx, i32 tz,
                          const std::atomic<bool>* cancel,
                          const ContinentGround* coarse) {
    return bakeTileStage1(params, simSpecFor(params, tx, tz), coarse,
                          cancel);
}

TileStage1 bakeTileStage1(const TileBakeParams& params, const GridSpec& sim,
                          const ContinentGround* coarse,
                          const std::atomic<bool>* cancel) {
    const auto cancelled = [cancel] {
        return cancel && cancel->load(std::memory_order_relaxed);
    };
    TileStage1 out;
    out.sim = sim;

    ProceduralControlParams controlParams = params.controls;
    controlParams.seed = params.worldSeed;
    const ProceduralControls controls { controlParams };

    MacroParams macroParams = params.macro;
    macroParams.hillChainWavelength = controlParams.rhythm.crestWavelength;
    macroParams.bedWavelength = controlParams.rhythm.bedWavelength;
    // Phase clock (docs/archive/chantiers/CPU-PERF.md, Z1): one line per stage-1 with
    // the seconds of each pass — the measure the perf bricks read.
    const auto phaseStart = std::chrono::steady_clock::now();
    auto lapStart = phaseStart;
    char phases[512];
    size_t phasesLen = 0;
    const auto lap = [&](const char* name) {
        const auto now = std::chrono::steady_clock::now();
        const f64 sec =
            std::chrono::duration<f64>(now - lapStart).count();
        lapStart = now;
        const int n = std::snprintf(phases + phasesLen,
                                    sizeof(phases) - phasesLen, "%s%s %.2f",
                                    phasesLen ? " | " : "", name, sec);
        if (n > 0) {
            phasesLen = glm::min(phasesLen + static_cast<size_t>(n),
                                 sizeof(phases) - 1);
        }
    };
    MacroResult macro =
        synthesizeMacro(controls, out.sim, macroParams, params.worldSeed);
    lap("synthesis");
    shapeMapBorders(params, controls, out.sim, macro);
    fillCalmDimples(params, out.sim, macro);
    lap("borders+dimple");
    // The common tail: the calm family fused with the carved valley
    // floors, the control fields handed down, the phase line.
    const auto finish = [&]() -> TileStage1 {
        out.calm = macro.calm;
        fuseValleyFloors(params, out.sim, out.eroded, out.calm);
        out.seaDist = std::move(macro.seaDist);
        out.biome = std::move(macro.biome);
        out.gentle = std::move(macro.gentle);
        out.uplift = std::move(macro.uplift);
        lap("fusion");
        LOG_INFO("stage-1 [{:.0f}, {:.0f}] {}x{} at {:.0f} m: {} | total "
                 "{:.1f} s",
                 out.sim.originX, out.sim.originZ, out.sim.n, out.sim.n,
                 out.sim.texelSize, phases,
                 std::chrono::duration<f64>(
                     std::chrono::steady_clock::now() - phaseStart)
                     .count());
        return std::move(out);
    };
    if (coarse != nullptr && coarse->valid()) {
        // Stage 0 bis: the erosion and the piercing already ran over the
        // whole continent — this window is a crop of them. The macro
        // fields above stay the map's (pure per texel: identical to the
        // continent's where the two windows overlap).
        out.macroHeight = macro.height;
        out.eroded = cropFromContinent(out.sim, coarse->grid, coarse->height);
        out.deposit =
            cropFromContinent(out.sim, coarse->grid, coarse->deposit);
        lap("continent crop");
        return finish();
    }
    const vector<f32> imprintKeep =
        imprintFleuves(params, controls, macroParams, out.sim, macro);
    BiomeCharacter character = erosionCharacter(params, out.sim, macro);
    const ErosionBounds bounds =
        erosionBounds(params, controls, out.sim, macro, imprintKeep);
    out.macroHeight = macro.height;
    out.budget = bounds.maxCut;
    lap("imprint+budget");
    FluvialParams fluvial = params.fluvial;
    fluvial.seaLevel = params.macro.seaLevel;
    const FluvialResult eroded = erodeFluvial(
        out.sim, macro.height, macro.uplift, fluvial,
        bounds.keep.empty() ? nullptr : &bounds.keep,
        character.erodibility.empty() ? nullptr : &character.erodibility,
        character.capacityScale.empty() ? nullptr
                                        : &character.capacityScale,
        &bounds.maxCut, cancel);
    if (cancelled()) {
        out.eroded = eroded.height;
        return out; // partial, discarded by the caller
    }
    lap("fluvial");

    ThermalParams thermal = params.thermal;
    thermal.seaLevel = params.macro.seaLevel;
    ThermalResult relaxed = erodeThermal(
        out.sim, eroded.height, thermal,
        character.talusScale.empty() ? nullptr : &character.talusScale,
        cancel);

    out.eroded = std::move(relaxed.height);
    if (cancelled()) {
        return out; // partial, discarded by the caller
    }
    const vector<f32> roughW = roughWeights(macro);
    for (size_t i = 0; i < out.eroded.size(); ++i) {
        out.eroded[i] = glm::mix(eroded.height[i], out.eroded[i], roughW[i]);
    }
    lap("thermal");
    roundCrests(params, out.sim, macro, roughW, out.eroded);
    // One sediment field: thermal scree + fluvial alluvium.
    out.deposit = std::move(relaxed.deposit);
    if (!eroded.deposit.empty()) {
        for (size_t i = 0; i < out.deposit.size(); ++i) {
            out.deposit[i] += eroded.deposit[i];
        }
    }
    lap("rounding");
    return finish();
}

MapHydrology extractMapHydrology(
    const TileBakeParams& params, const TileStage1& mapS1, i32 mapX,
    i32 mapZ, i32 tilesPerSide,
    const vector<const FinalizeResult*>& groundSlices,
    const std::atomic<bool>* cancel, const vector<MapLine>& lines,
    const vector<LineSlice>& ring) {
    MapHydrology out;
    // Phase clock (docs/archive/chantiers/CPU-PERF.md): one line per map with the seconds
    // of each hydrology pass plus the corrective-pass activity counters
    // — the measure that decides which correction survives a routing
    // change and where the perf levers go.
    const auto phaseStart = std::chrono::steady_clock::now();
    auto lapStart = phaseStart;
    char phases[768];
    size_t phasesLen = 0;
    const auto lap = [&](const char* name) {
        const auto now = std::chrono::steady_clock::now();
        const f64 sec =
            std::chrono::duration<f64>(now - lapStart).count();
        lapStart = now;
        const int n = std::snprintf(phases + phasesLen,
                                    sizeof(phases) - phasesLen, "%s%s %.2f",
                                    phasesLen ? " | " : "", name, sec);
        if (n > 0) {
            phasesLen = glm::min(phasesLen + static_cast<size_t>(n),
                                 sizeof(phases) - 1);
        }
    };
    const f32 mapSize =
        params.tileSize * static_cast<f32>(tilesPerSide);
    out.window.texelSize = params.hydroTexelResolved();
    out.window.originX =
        static_cast<f32>(mapX) * mapSize - params.waterMargin;
    out.window.originZ =
        static_cast<f32>(mapZ) * mapSize - params.waterMargin;
    out.window.n = texels(mapSize + 2.0f * params.waterMargin,
                          out.window.texelSize) +
                   1;
    // The window samples the FINAL (phase-A) ground where the slices
    // cover it — water placed on the terrain the player walks — and
    // falls back to the stage-1 past the map rect (blended over
    // ~192 m so the flood sees no step along the coverage edge). A
    // window finer than the 16 m fallback simply oversamples a smooth
    // bilinear patch out there: no new pits, no step at the seam.
    const f32 mapMinX = static_cast<f32>(mapX) * mapSize;
    const f32 mapMinZ = static_cast<f32>(mapZ) * mapSize;
    const MapGroundSampler ground { mapS1, groundSlices, mapMinX,
                                    mapMinZ, mapSize,
                                    ring.empty() ? nullptr : &ring };
    out.ground.resize(out.window.cells());
    for (u32 row = 0; row < out.window.n; ++row) {
        for (u32 col = 0; col < out.window.n; ++col) {
            out.ground[static_cast<size_t>(row) * out.window.n + col] =
                ground.at(out.window.x(col), out.window.z(row));
        }
    }
    // Past the rect the window is the stage-1 resampled at the routing
    // texel: the same drainage-preserving carve the slices got, or
    // every diagonal 16 m channel out there is a chain of bowls the
    // piercing drains through kilometres of trench INTO the map.
    if (params.finalize.drainageCarveHalf > 0.0f) {
        vector<f32> carved = out.ground;
        carveCoarseDrainage(mapS1.sim, mapS1.eroded, out.window, carved,
                            params.finalize.drainageCarveHalf);
        for (u32 row = 0; row < out.window.n; ++row) {
            const f32 z = out.window.z(row);
            for (u32 col = 0; col < out.window.n; ++col) {
                const f32 x = out.window.x(col);
                // A ring slice's ground is fine ground: it keeps its own
                // channels.
                if ((x < mapMinX || x > mapMinX + mapSize || z < mapMinZ ||
                     z > mapMinZ + mapSize) &&
                    !ground.ringSliceAt(x, z)) {
                    const size_t i =
                        static_cast<size_t>(row) * out.window.n + col;
                    out.ground[i] = carved[i];
                }
            }
        }
    }
    lap("fill");
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return out; // partial: caller discards
    }
    HydrologyParams hydrology = params.hydrology;
    hydrology.seaLevel = params.macro.seaLevel;
    // The outlet piercing (E5): the depressions that earn no lake are
    // drained BEFORE extraction — valleys again, and their accumulation
    // flows on to the real lakes and courses downstream.
    if (params.lineLocks && !lines.empty()) {
        // The gates open the band BEFORE the lock closes it: the same
        // notch for both neighbours, then nothing else cuts there.
        out.gateStamps = buildGateStamps(
            params, lines, [&](f32 x, f32 z) { return ground.at(x, z); });
        u32 cells = 0;
        f32 deepest = 0.0f;
        for (const GateStamp& stamp : out.gateStamps) {
            const f32 reach = gateStampReach(stamp);
            const GridSpec::CellRange range = out.window.cellRange(
                stamp.x - reach, stamp.z - reach, stamp.x + reach,
                stamp.z + reach);
            const i32 last = static_cast<i32>(out.window.n) - 1;
            for (i32 row = glm::max(range.r0, 0);
                 row <= glm::min(range.r1, last); ++row) {
                for (i32 col = glm::max(range.c0, 0);
                     col <= glm::min(range.c1, last); ++col) {
                    const size_t i = static_cast<size_t>(row) * out.window.n +
                                     static_cast<size_t>(col);
                    const f32 target = gateStampApplied(
                        stamp, out.window.x(static_cast<u32>(col)),
                        out.window.z(static_cast<u32>(row)), out.ground[i]);
                    if (target < out.ground[i]) {
                        deepest = glm::max(deepest, out.ground[i] - target);
                        out.ground[i] = target;
                        ++cells;
                    }
                }
            }
        }
        LOG_INFO("map hydrology: {} gate stamp(s) on the map's lines, {} "
                 "window cell(s) cut, deepest {:.1f} m",
                 out.gateStamps.size(), cells, deepest);
    }
    const vector<f32> preGround = out.ground;
    if (params.lineLocks) {
        // Nothing is cut within overlapMargin of a map line, on either
        // side: that band is what both neighbours publish. Past it the
        // bound falls away at the gorge wall slope.
        const f32 slope = glm::max(hydrology.gorgeWallSlope, 0.7f);
        out.cutFloor.resize(out.ground.size());
        for (u32 row = 0; row < out.window.n; ++row) {
            const f32 z = out.window.z(row);
            for (u32 col = 0; col < out.window.n; ++col) {
                const f32 x = out.window.x(col);
                const f32 toLine = glm::min(
                    glm::min(std::abs(x - mapMinX),
                             std::abs(x - (mapMinX + mapSize))),
                    glm::min(std::abs(z - mapMinZ),
                             std::abs(z - (mapMinZ + mapSize))));
                const size_t i =
                    static_cast<size_t>(row) * out.window.n + col;
                out.cutFloor[i] =
                    preGround[i] -
                    glm::max(toLine - params.overlapMargin, 0.0f) * slope;
            }
        }
    }
    // The line lakes are held, not read again: their basins stand full
    // through the piercing (nothing to drain, nothing cut under the
    // sheet) and come back as they were for the extraction.
    vector<u32> heldCells;
    if (params.lineLocks && !lines.empty()) {
        const i32 last = static_cast<i32>(out.window.n) - 1;
        for (const Lake& basin : lineBasins(lines)) {
            Lake held = holdLineBasin(params, basin, out.window, preGround,
                                      mapMinX, mapMinZ, mapSize);
            if (held.cells == 0) {
                continue;
            }
            const GridSpec::CellRange range = out.window.cellRange(
                basin.minX, basin.minZ, basin.maxX, basin.maxZ);
            for (i32 row = glm::max(range.r0, 0);
                 row <= glm::min(range.r1, last); ++row) {
                for (i32 col = glm::max(range.c0, 0);
                     col <= glm::min(range.c1, last); ++col) {
                    if (!basin.covers(out.window.x(static_cast<u32>(col)),
                                      out.window.z(static_cast<u32>(row)))) {
                        continue;
                    }
                    const size_t i = static_cast<size_t>(row) * out.window.n +
                                     static_cast<size_t>(col);
                    out.cutFloor[i] = glm::max(out.cutFloor[i], basin.level);
                    if (out.ground[i] < basin.level) {
                        out.ground[i] = basin.level;
                        heldCells.push_back(static_cast<u32>(i));
                    }
                }
            }
            LOG_INFO("map hydrology: line lake held at {:.1f} m — {:.1f} ha "
                     "on the window, x {:.0f}..{:.0f}, z {:.0f}..{:.0f}",
                     held.level,
                     static_cast<f32>(held.cells) * out.window.texelSize *
                         out.window.texelSize / 10000.0f,
                     held.minX, held.maxX, held.minZ, held.maxZ);
            out.lineLakes.push_back(std::move(held));
        }
    }
    pierceLakeOutlets(out.window, out.ground, hydrology,
                      out.cutFloor.empty() ? nullptr : &out.cutFloor, cancel);
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return out; // partial: caller discards
    }
    for (const u32 i : heldCells) {
        out.ground[i] = preGround[i];
    }
    out.pierceDelta.resize(out.ground.size());
    for (size_t i = 0; i < out.ground.size(); ++i) {
        out.pierceDelta[i] = out.ground[i] - preGround[i];
    }
    lap("pierce");
    out.hydro = extractHydrology(out.window, out.ground, hydrology);
    out.hydro.widthLaw = hydrology.widthLaw();
    if (!out.lineLakes.empty()) {
        // The map's own reading of a held basin gives way to the line's.
        const auto overHeld = [&](const Lake& own) {
            for (const Lake& held : out.lineLakes) {
                if (own.minX > held.maxX || held.minX > own.maxX ||
                    own.minZ > held.maxZ || held.minZ > own.maxZ) {
                    continue;
                }
                for (u32 mr = 0; mr < own.maskHeight; ++mr) {
                    for (u32 mc = 0; mc < own.maskWidth; ++mc) {
                        if (own.mask[static_cast<size_t>(mr) * own.maskWidth +
                                     mc] &&
                            held.covers(
                                own.minX + static_cast<f32>(mc) * own.maskTexel,
                                own.minZ +
                                    static_cast<f32>(mr) * own.maskTexel)) {
                            return true;
                        }
                    }
                }
            }
            return false;
        };
        size_t replaced = 0;
        for (size_t l = out.hydro.lakes.size(); l-- > 0;) {
            if (overHeld(out.hydro.lakes[l])) {
                LOG_INFO("map hydrology: the map's own lake at {:.1f} m "
                         "({} cells) gives way to a line lake",
                         out.hydro.lakes[l].level, out.hydro.lakes[l].cells);
                out.dropLake(l);
                ++replaced;
            }
        }
        out.hydro.lakes.insert(out.hydro.lakes.end(), out.lineLakes.begin(),
                               out.lineLakes.end());
        LOG_INFO("map hydrology: {} line lake(s) held, {} own lake(s) "
                 "replaced",
                 out.lineLakes.size(), replaced);
    }
    lap("extract");
    classifyMapRivers(params, hydrology, out);
    flareRiverMouths(hydrology, params.macro.seaLevel, out.hydro.rivers);
    lap("classify");
    const HydroRelevelStats stats =
        relevelMapHydrology(params, hydrology, ground, preGround, out, lap);
    LOG_INFO("map hydrology phases: {} | total {:.1f} s | recenter {} "
             "pts | retrace {} runs | join {} tributaries cut back ({:.0f} m, "
             "{} pockets left) | fill |ds| {:.0f} m | pools {} | beds {} | "
             "gorge {} runs, {:.1f} km, deepest {:.0f} m | seat {} pts, "
             "-{:.0f} m, deepest {:.1f} m, held by a sill {} | valley {} "
             "pts, -{:.0f} m of half-width, {:.0f} m of re-seat, {} widened "
             "over their wet floor (+{:.0f} m; {} wider floors, {} points "
             "fixed under a lake level)",
             phases,
             std::chrono::duration<f64>(std::chrono::steady_clock::now() -
                                        phaseStart)
                 .count(),
             stats.recenterMoved, stats.retracedRuns, stats.joinedEarly,
             stats.joinedEarlyM, stats.joinPockets,
             stats.fillShift,
             stats.poolLakes, stats.bedLakes, stats.gorgeRuns, stats.gorgeKm,
             stats.gorgeDeepest, stats.seated, stats.seatDrop,
             stats.seatDeepest, stats.seatHeld, stats.valleyFitted,
             stats.valleyShrink,
             stats.valleyShift, stats.valleyWidened, stats.valleyGrow,
             stats.valleyWide, stats.valleyLakeFixed);
    if (!out.gateStamps.empty()) {
        // A course meets its gate: near the line its place, level and
        // width are the gate's, so the two neighbours' ribbons join.
        // The pull is whole within overlapMargin of the gate and fades
        // over the same distance again.
        const f32 whole = params.overlapMargin;
        u32 pinned = 0;
        for (River& river : out.hydro.rivers) {
            // Each point answers to its NEAREST gate alone, and a point
            // a gate holds whole is never moved again: two gates close
            // to each other, or a place two courses share, give the
            // same water whatever the order of the courses. And only to
            // a gate of ITS line segment — the nearest grid line, the
            // map cell along it: near a corner a map carries gates of
            // two lines, and the neighbour across one of them knows
            // nothing of the other's.
            vector<u8> held(river.points.size(), 0);
            for (size_t i = 0; i < river.points.size(); ++i) {
                RiverPoint& pt = river.points[i];
                const f32 lineX = std::round(pt.x / mapSize) * mapSize;
                const f32 lineZ = std::round(pt.z / mapSize) * mapSize;
                const bool ptVertical =
                    std::abs(pt.x - lineX) <= std::abs(pt.z - lineZ);
                const f32 ptLine = ptVertical ? lineX : lineZ;
                const f32 ptCell =
                    std::floor((ptVertical ? pt.z : pt.x) / mapSize);
                const GateStamp* gate = nullptr;
                f32 nearestD = 2.0f * whole;
                for (const GateStamp& stamp : out.gateStamps) {
                    const bool vertical = stamp.dirX != 0.0f;
                    if (vertical != ptVertical ||
                        std::abs((vertical ? stamp.x : stamp.z) - ptLine) >
                            0.5f ||
                        std::floor((vertical ? stamp.z : stamp.x) / mapSize) !=
                            ptCell) {
                        continue;
                    }
                    const f32 d = dmath::hypot(pt.x - stamp.x, pt.z - stamp.z);
                    if (d < nearestD) {
                        nearestD = d;
                        gate = &stamp;
                    }
                }
                if (!gate) {
                    continue;
                }
                const f32 w =
                    1.0f - glm::smoothstep(whole, 2.0f * whole, nearestD);
                // Onto the gate's axis (the offset across it fades).
                const f32 px = pt.x - gate->x;
                const f32 pz = pt.z - gate->z;
                const f32 q = px * gate->dirZ - pz * gate->dirX;
                pt.x -= w * q * gate->dirZ;
                pt.z += w * q * gate->dirX;
                pt.surface = glm::mix(pt.surface, gate->surface, w);
                pt.halfWidth =
                    glm::mix(pt.halfWidth, gate->bandHalf / 1.6f, w);
                held[i] = nearestD <= whole;
                ++pinned;
            }
            // The profile stays monotone between the held points:
            // nothing downstream above its upstream, nothing upstream
            // under its downstream.
            for (size_t i = 1; i < river.points.size(); ++i) {
                if (!held[i]) {
                    river.points[i].surface = glm::min(
                        river.points[i].surface, river.points[i - 1].surface);
                }
            }
            for (size_t i = river.points.size(); i-- > 1;) {
                if (!held[i - 1]) {
                    river.points[i - 1].surface = glm::max(
                        river.points[i - 1].surface, river.points[i].surface);
                }
            }
        }
        LOG_INFO("map hydrology: {} course point(s) drawn onto their gate",
                 pinned);
    }
    if (!out.gateStamps.empty()) {
        // A gate's notch is a course, by the line's word: a pool the
        // map's own reading leaves standing in it (the lock keeps the
        // piercing out of the band) would cover the ribbon on this map
        // and not on its neighbour. A lake that lies whole inside a
        // notch goes; a lake that reaches past it is a lake.
        constexpr f32 kNotchRim = 16.0f;
        u32 dropped = 0;
        for (size_t l = out.hydro.lakes.size(); l-- > 0;) {
            const Lake& lake = out.hydro.lakes[l];
            if (lake.mask.empty() || out.holdsLineLake(lake)) {
                continue;
            }
            bool inNotch = false;
            for (const GateStamp& stamp : out.gateStamps) {
                if (stamp.maxCut <= 0.0f) {
                    continue;
                }
                bool whole = true;
                for (u32 mr = 0; mr < lake.maskHeight && whole; ++mr) {
                    for (u32 mc = 0; mc < lake.maskWidth; ++mc) {
                        if (!lake.mask[static_cast<size_t>(mr) * lake.maskWidth +
                                       mc]) {
                            continue;
                        }
                        const f32 px = lake.minX +
                                       static_cast<f32>(mc) * lake.maskTexel -
                                       stamp.x;
                        const f32 pz = lake.minZ +
                                       static_cast<f32>(mr) * lake.maskTexel -
                                       stamp.z;
                        if (std::abs(px * stamp.dirX + pz * stamp.dirZ) >
                                stamp.halfLength + kNotchRim ||
                            std::abs(px * stamp.dirZ - pz * stamp.dirX) >
                                stamp.bandHalf + kNotchRim) {
                            whole = false;
                            break;
                        }
                    }
                }
                if (whole) {
                    inNotch = true;
                    break;
                }
            }
            if (inNotch) {
                LOG_INFO("map hydrology: a pool at {:.1f} m ({} cells) in a "
                         "gate's notch gives way to the course",
                         lake.level, lake.cells);
                out.dropLake(l);
                ++dropped;
            }
        }
        LOG_INFO("map hydrology: {} pool(s) dropped from the gates' notches",
                 dropped);
    }
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return out; // partial: caller discards
    }
    // Phase clock of the settlements and their paths (docs/archive/chantiers/CPU-PERF.md).
    auto settleLap = std::chrono::steady_clock::now();
    const auto settleSeconds = [&] {
        const auto now = std::chrono::steady_clock::now();
        const f64 sec = std::chrono::duration<f64>(now - settleLap).count();
        settleLap = now;
        return sec;
    };
    out.villages = placeVillages(out.window, out.ground, out.hydro,
                                 params.macro.seaLevel, mapMinX, mapMinZ,
                                 mapSize, params.finalize, params.worldSeed);
    // The ground the slices cut the benches in: theirs, pierced — held
    // over the map rect at their texel (the paths read it point by
    // point, millions of times), the sampler past it.
    GridSpec fineSpec;
    vector<f32> fineHeights;
    const auto piercedAt = [&](f32 x, f32 z) {
        const f32 pierced = out.pierceDelta.empty()
                                ? 0.0f
                                : bilinearWorld(out.window, out.pierceDelta, x, z);
        return ground.at(x, z) + (pierced < -0.01f ? pierced : 0.0f);
    };
    fineSpec.texelSize =
        mapS1.sim.texelSize /
        static_cast<f32>(glm::max(params.finalize.upsampleFactor, 1u));
    fineSpec.originX = mapMinX;
    fineSpec.originZ = mapMinZ;
    fineSpec.n = texels(mapSize, fineSpec.texelSize) + 1;
    fineHeights.resize(fineSpec.cells());
    core::parallelRows(fineSpec.n, [&](u32 row) {
        for (u32 col = 0; col < fineSpec.n; ++col) {
            fineHeights[static_cast<size_t>(row) * fineSpec.n + col] =
                piercedAt(fineSpec.x(col), fineSpec.z(row));
        }
    });
    const GroundRead fineGround { [&](f32 x, f32 z) {
        return x >= mapMinX && z >= mapMinZ && x <= mapMinX + mapSize &&
                       z <= mapMinZ + mapSize
                   ? bilinearWorld(fineSpec, fineHeights, x, z)
                   : piercedAt(x, z);
    } };
    // Where the paths go on into the neighbours: read on the lines and
    // on the fine ground about them, before any water — what the two
    // maps of a line hold alike.
    const f64 villagesSec = settleSeconds();
    vector<PathGate> pathGates;
    if (params.lineLocks) {
        pathGates = pathGatesOf(
            lines, [&](f32 x, f32 z) { return ground.at(x, z); },
            params.macro.seaLevel);
    }
    out.paths = routeVillagePaths(out.window, out.ground, out.hydro,
                                  params.macro.seaLevel, mapMinX, mapMinZ,
                                  mapSize, out.villages, params.finalize,
                                  fineGround, pathGates, cancel);
    const f64 pathsSec = settleSeconds();
    {
        HamletPlan plan = placeHamlets(
            out.window, out.ground, out.hydro, params.macro.seaLevel, mapMinX,
            mapMinZ, mapSize, out.villages, out.paths, params.finalize,
            params.worldSeed, fineGround, cancel);
        out.villages.insert(out.villages.end(), plan.hamlets.begin(),
                            plan.hamlets.end());
        out.paths.insert(out.paths.end(),
                         std::make_move_iterator(plan.sentiers.begin()),
                         std::make_move_iterator(plan.sentiers.end()));
    }
    const f64 hamletsSec = settleSeconds();
    surveyPathCountry(out.paths,
                      [&](f32 x, f32 z) { return ground.at(x, z); });
    // A path crosses a rivière at a FORD: the crossing joins the fords
    // of the nearest rivière course, the water pass caps its bed there.
    // A fleuve's ford sits ON a point of its course (the route's site).
    u32 riviereFords = 0, fleuveFords = 0;
    for (const MapPath& path : out.paths) {
        for (const MapPath::Crossing& crossing : path.crossings) {
            if (!isFord(crossing.kind)) {
                continue;
            }
            const bool onFleuve = crossing.kind == CrossingKind::FleuveFord;
            // A rivière's ford joins the nearest rivière course within
            // kRiviereReach; a fleuve's is one of its course's points.
            constexpr f32 kRiviereReach = 60.0f;
            constexpr f32 kOnPoint = 0.5f;
            River* nearest = nullptr;
            f32 best = kRiviereReach;
            for (River& river : out.hydro.rivers) {
                for (const RiverPoint& p : river.points) {
                    const f32 d = dmath::hypot(p.x - crossing.at.x,
                                             p.z - crossing.at.z);
                    if (onFleuve ? p.tier == 2 && d < kOnPoint
                                 : p.tier == 1 && d < best) {
                        best = d;
                        nearest = &river;
                    }
                }
            }
            if (nearest) {
                nearest->fords.push_back({ crossing.at.x, crossing.at.z });
                ++(onFleuve ? fleuveFords : riviereFords);
                if (onFleuve) {
                    LOG_INFO("paths: a fleuve forded at ({:.0f}, {:.0f}) by a "
                             "{}",
                             crossing.at.x, crossing.at.z, nameOf(path.tier));
                }
            }
        }
    }
    LOG_INFO("paths: {} ford(s) cut on rivieres, {} on fleuves", riviereFords,
             fleuveFords);
    LOG_INFO("map settlements phases: villages + fine ground {:.2f} | village paths "
             "{:.2f} | hamlets {:.2f} | country + fords {:.2f} s",
             villagesSec, pathsSec, hamletsSec, settleSeconds());
    return out;
}

void applyPierceDelta(FinalizeResult& fine, const MapHydrology& hydro) {
    if (hydro.pierceDelta.empty() || fine.height.empty()) {
        return;
    }
    const GridSpec& window = hydro.window;
    const GridSpec& fs = fine.fineSpec;
    const f32 winMaxX =
        window.originX +
        static_cast<f32>(window.n - 1) * window.texelSize;
    const f32 winMaxZ =
        window.originZ +
        static_cast<f32>(window.n - 1) * window.texelSize;
    for (u32 row = 0; row < fs.n; ++row) {
        const f32 z = fs.z(row);
        if (z < window.originZ || z > winMaxZ) {
            continue;
        }
        for (u32 col = 0; col < fs.n; ++col) {
            const f32 x = fs.x(col);
            if (x < window.originX || x > winMaxX) {
                continue;
            }
            const f32 d =
                bilinearWorld(window, hydro.pierceDelta, x, z);
            if (d < -0.01f) {
                fine.height[static_cast<size_t>(row) * fs.n + col] +=
                    d;
            }
        }
    }
}

MapDrainage computeMapDrainage(const TileBakeParams& params,
                               const TileStage1& mapS1, i32 mapX,
                               i32 mapZ, i32 tilesPerSide) {
    return computeMapDrainage(params, mapS1.sim, mapS1.eroded, mapX, mapZ,
                              tilesPerSide);
}

MapDrainage computeMapDrainage(const TileBakeParams& params,
                               const GridSpec& groundSpec,
                               const vector<f32>& stage1Ground, i32 mapX,
                               i32 mapZ, i32 tilesPerSide) {
    MapDrainage out;
    const f32 mapSize =
        params.tileSize * static_cast<f32>(tilesPerSide);
    // Deliberately macroTexel, NOT hydroTexelResolved: this drainage
    // field only orients the fine erosion over the stage-1 ground —
    // the routing window's texel is a separate concern.
    out.window.texelSize = params.macroTexel;
    out.window.originX =
        static_cast<f32>(mapX) * mapSize - params.waterMargin;
    out.window.originZ =
        static_cast<f32>(mapZ) * mapSize - params.waterMargin;
    out.window.n =
        texels(mapSize + 2.0f * params.waterMargin, params.macroTexel) +
        1;
    vector<f32> ground(out.window.cells());
    for (u32 row = 0; row < out.window.n; ++row) {
        for (u32 col = 0; col < out.window.n; ++col) {
            ground[static_cast<size_t>(row) * out.window.n + col] =
                bilinearWorld(groundSpec, stage1Ground,
                              out.window.x(col), out.window.z(row));
        }
    }
    HydrologyParams hydrology = params.hydrology;
    hydrology.seaLevel = params.macro.seaLevel;
    out.area = drainageArea(out.window, ground, hydrology);
    return out;
}

FinalizeResult bakeSliceGround(const TileBakeParams& params, i32 tx,
                               i32 tz, const TileStage1& mapS1,
                               const MapDrainage& drainage,
                               const std::atomic<bool>* cancel) {
    const f32 tileMinX = static_cast<f32>(tx) * params.tileSize;
    const f32 tileMinZ = static_cast<f32>(tz) * params.tileSize;
    const TileStage1& self = mapS1;
    const GridSpec& sim = self.sim;

    // --- The slice finalize prologue (self = the map).
    MacroResult macroFields;
    macroFields.spec = sim;
    macroFields.seaDist = self.seaDist;
    macroFields.biome = self.biome;
    BiomeCharacter character =
        biomeCharacter(sim, self.biome, params.biomeErosion);
    const vector<f32>& fineDamp =
        self.calm.empty() ? self.gentle : self.calm;
    if (!fineDamp.empty()) {
        if (character.fineScale.empty()) {
            character.fineScale.assign(sim.cells(), 1.0f);
        }
        const u32 simN = sim.n;
        for (size_t i = 0; i < fineDamp.size(); ++i) {
            const f32 damp =
                params.fineCalmGateHigh > 0.0f
                    ? glm::smoothstep(params.fineCalmGateLow,
                                      params.fineCalmGateHigh,
                                      fineDamp[i])
                    : fineDamp[i];
            character.fineScale[i] *= 1.0f - 0.95f * damp;
            if (params.fineSlopeReturn > 0.0f &&
                !self.eroded.empty()) {
                const u32 col = static_cast<u32>(i % simN);
                const u32 row = static_cast<u32>(i / simN);
                const u32 c1 = glm::min(col + 1, simN - 1);
                const u32 r1 = glm::min(row + 1, simN - 1);
                const f32 sx =
                    (self.eroded[static_cast<size_t>(row) * simN + c1] -
                     self.eroded[i]) /
                    sim.texelSize;
                const f32 sz =
                    (self.eroded[static_cast<size_t>(r1) * simN + col] -
                     self.eroded[i]) /
                    sim.texelSize;
                const f32 steep = glm::smoothstep(
                    0.18f, 0.45f, std::sqrt(sx * sx + sz * sz));
                character.fineScale[i] *=
                    1.0f +
                    params.fineSlopeReturn * steep * (1.0f - damp);
            }
        }
    }
    if (!self.uplift.empty()) {
        if (character.fineScale.empty()) {
            character.fineScale.assign(sim.cells(), 1.0f);
        }
        for (size_t i = 0; i < self.uplift.size(); ++i) {
            const f32 low =
                1.0f - glm::smoothstep(0.05f, 0.4f, self.uplift[i]);
            character.fineScale[i] *= 1.0f - 0.5f * low;
        }
    }
    const f32 keepMinX = tileMinX - params.overlapMargin;
    const f32 keepMinZ = tileMinZ - params.overlapMargin;
    const f32 keepSpan = params.tileSize + 2.0f * params.overlapMargin;

    FinalizeParams finalize = params.finalize;
    finalize.seaLevel = params.macro.seaLevel;
    finalize.upsampleFactor = glm::max(finalize.upsampleFactor, 1u);
    finalize.fineMinX = keepMinX - kFineErosionHalo;
    finalize.fineMinZ = keepMinZ - kFineErosionHalo;
    finalize.fineSpan = keepSpan + 2.0f * kFineErosionHalo;
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return {};
    }
    return finalizeGround(
        sim, self.eroded, macroFields,
        drainage.area.empty() ? nullptr : &drainage.area,
        drainage.area.empty() ? nullptr : &drainage.window, finalize,
        params.worldSeed,
        character.fineScale.empty() ? nullptr : &character.fineScale,
        cancel);
}

TileBakeResult bakeSliceWater(const TileBakeParams& params, i32 tx,
                              i32 tz, const TileStage1& mapS1,
                              const MapHydrology& mapHydro,
                              FinalizeResult&& fineIn,
                              const std::atomic<bool>* cancel) {
    const auto cancelled = [cancel] {
        return cancel && cancel->load(std::memory_order_relaxed);
    };
    const f32 tileMinX = static_cast<f32>(tx) * params.tileSize;
    const f32 tileMinZ = static_cast<f32>(tz) * params.tileSize;
    const TileStage1& self = mapS1;
    const GridSpec& sim = self.sim;
    const GridSpec& window = mapHydro.window;
    const HydrologyResult& hydro = mapHydro.hydro;
    const f32 keepMinX = tileMinX - params.overlapMargin;
    const f32 keepMinZ = tileMinZ - params.overlapMargin;
    const f32 keepSpan = params.tileSize + 2.0f * params.overlapMargin;

    FinalizeResult fine = std::move(fineIn);
    // The piercing is terrain: gorges and drained basin floors land
    // in the fine ground BEFORE the carves ride it.
    applyPierceDelta(fine, mapHydro);
    // The line gates' notches, on the fine ground itself: an absolute
    // target, so both neighbours publish the same cut in the band.
    for (const GateStamp& stamp : mapHydro.gateStamps) {
        const f32 reach = gateStampReach(stamp);
        const GridSpec& fs = fine.fineSpec;
        const GridSpec::CellRange range = fs.cellRange(
            stamp.x - reach, stamp.z - reach, stamp.x + reach, stamp.z + reach);
        const i32 last = static_cast<i32>(fs.n) - 1;
        for (i32 row = glm::max(range.r0, 0); row <= glm::min(range.r1, last);
             ++row) {
            for (i32 col = glm::max(range.c0, 0);
                 col <= glm::min(range.c1, last); ++col) {
                f32& h = fine.height[static_cast<size_t>(row) * fs.n +
                                     static_cast<size_t>(col)];
                h = gateStampApplied(stamp, fs.x(static_cast<u32>(col)),
                                     fs.z(static_cast<u32>(row)), h);
            }
        }
    }
    // The line lock of phase C: whatever is cut from here on (terraces,
    // paths, beds, lake floors) leaves the band of the map's lines as
    // it stands now — the fine ground and the gates' notches, which
    // both neighbours hold alike.
    const vector<f32> lineBand =
        params.lineLocks ? fine.height : vector<f32> {};
    // The villages' terraces are terrain too, cut before the water
    // carves and the masks read the ground.
    stampVillages(fine.fineSpec, fine.height, mapHydro.villages);
    carvePaths(fine.fineSpec, fine.height, mapHydro.paths, params.finalize,
               &fine.pathFloor);
    MacroResult macroFields;
    macroFields.spec = sim;
    macroFields.seaDist = self.seaDist;
    macroFields.biome = self.biome;
    FinalizeParams finalize = params.finalize;
    finalize.seaLevel = params.macro.seaLevel;
    if (cancelled()) {
        return {};
    }
    finalizeWater(fine, sim, self.eroded, macroFields, hydro, window,
                  finalize, params.worldSeed,
                  self.deposit.empty() ? nullptr : &self.deposit);
    fine.pathFloor = {};
    if (!lineBand.empty()) {
        const f32 mapMinX = window.originX + params.waterMargin;
        const f32 mapMinZ = window.originZ + params.waterMargin;
        const f32 mapSize = static_cast<f32>(window.n - 1) * window.texelSize -
                            2.0f * params.waterMargin;
        const GridSpec& fs = fine.fineSpec;
        for (u32 row = 0; row < fs.n; ++row) {
            const f32 z = fs.z(row);
            const f32 dz = glm::min(std::abs(z - mapMinZ),
                                    std::abs(z - (mapMinZ + mapSize)));
            for (u32 col = 0; col < fs.n; ++col) {
                const f32 x = fs.x(col);
                const f32 toLine =
                    glm::min(dz, glm::min(std::abs(x - mapMinX),
                                          std::abs(x - (mapMinX + mapSize))));
                if (toLine >= 1.5f * params.overlapMargin) {
                    continue;
                }
                const size_t i = static_cast<size_t>(row) * fs.n + col;
                fine.height[i] = glm::mix(
                    lineBand[i], fine.height[i],
                    glm::smoothstep(params.overlapMargin,
                                    1.5f * params.overlapMargin, toLine));
            }
        }
    }

    // Crop to slice + overlap margin (the same crop the windowed
    // path used —
    // neighbouring slices carry bit-identical bands by construction).
    TileBakeResult out;
    TerrainRegion& region = out.region;
    region.originX = keepMinX;
    region.originZ = keepMinZ;
    region.texelSize = fine.fineSpec.texelSize;
    region.edgeBlend = 2.0f * params.overlapMargin;
    const u32 fineOff = texels(keepMinX - fine.fineSpec.originX,
                               fine.fineSpec.texelSize);
    const u32 fineN = texels(keepSpan, fine.fineSpec.texelSize) + 1;
    region.width = fineN;
    region.height = fineN;
    region.heights.resize(static_cast<size_t>(fineN) * fineN);
    for (u32 row = 0; row < fineN; ++row) {
        const size_t src =
            static_cast<size_t>(row + fineOff) * fine.fineSpec.n +
            fineOff;
        std::copy_n(fine.height.begin() + static_cast<ptrdiff_t>(src),
                    fineN,
                    region.heights.begin() +
                        static_cast<ptrdiff_t>(
                            static_cast<size_t>(row) * fineN));
    }
    // The masks lie on the whole map's grid: a slice has its own offset
    // along each axis (the fine ground above is the slice's own, square).
    const u32 maskCol = texels(keepMinX - sim.originX, sim.texelSize);
    const u32 maskRow = texels(keepMinZ - sim.originZ, sim.texelSize);
    const u32 maskN = texels(keepSpan, sim.texelSize) + 1;
    region.maskWidth = maskN;
    region.maskHeight = maskN;
    const auto crop = [&](const vector<u8>& srcGrid, vector<u8>& dst) {
        dst.resize(static_cast<size_t>(maskN) * maskN);
        for (u32 row = 0; row < maskN; ++row) {
            const size_t src =
                static_cast<size_t>(row + maskRow) * sim.n + maskCol;
            std::copy_n(srcGrid.begin() + static_cast<ptrdiff_t>(src),
                        maskN,
                        dst.begin() + static_cast<ptrdiff_t>(
                                          static_cast<size_t>(row) *
                                          maskN));
        }
    };
    crop(fine.flow, region.flow);
    crop(fine.wetness, region.wetness);
    crop(fine.beach, region.beach);
    crop(fine.detailAmp, region.detailAmp);
    crop(self.biome, region.biome);
    crop(fine.rockExposure, region.rockExposure);
    region.detailAmplitude = kRegionDetailAmplitude;
    region.detailWavelength = kRegionDetailWavelength;
    region.detailOctaves = kRegionDetailOctaves;

    // Water ownership: ONE hydrology per map — a lake belongs to the
    // slice holding its bbox center, CLAMPED to the map rect: a
    // margin basin straddling a map line kept cutting the ribbons
    // (its mask covers them) while NO slice ever published its sheet
    // — courses shredded into stubs around an invisible lake
    // (measured dev at (7846, 9844)). The edge slice publishes it;
    // the runtime clip to the map rect keeps line authority clean.
    const f32 tileMaxX = tileMinX + params.tileSize;
    const f32 tileMaxZ = tileMinZ + params.tileSize;
    const f32 mapMinX = window.originX + params.waterMargin;
    const f32 mapMinZ = window.originZ + params.waterMargin;
    const f32 mapSpanW =
        static_cast<f32>(window.n - 1) * window.texelSize -
        2.0f * params.waterMargin;
    for (const Lake& lake : hydro.lakes) {
        const f32 cx =
            glm::clamp((lake.minX + lake.maxX) * 0.5f, mapMinX,
                       mapMinX + mapSpanW - 0.01f);
        const f32 cz =
            glm::clamp((lake.minZ + lake.maxZ) * 0.5f, mapMinZ,
                       mapMinZ + mapSpanW - 0.01f);
        if (cx < tileMinX || cx >= tileMaxX || cz < tileMinZ ||
            cz >= tileMaxZ) {
            continue;
        }
        out.lakes.push_back(lake);
        if (mapHydro.holdsLineLake(lake)) {
            LOG_INFO("slice ({}, {}): publishes the line lake at {:.1f} m "
                     "({:.1f} ha on the window)",
                     tx, tz, lake.level,
                     static_cast<f32>(lake.cells) * lake.maskTexel *
                         lake.maskTexel / 10000.0f);
        }
    }
    // No re-validation pass any more: the hydrology ran ON the final
    // ground (two-phase bake) — its lakes ARE the published truth.
    const vector<Lake>& allLakes = hydro.lakes;
    const f32 keepMaxX = keepMinX + keepSpan;
    const f32 keepMaxZ = keepMinZ + keepSpan;
    const auto inKeep = [&](const RiverPoint& pt) {
        return pt.x >= keepMinX && pt.x <= keepMaxX && pt.z >= keepMinZ &&
               pt.z <= keepMaxZ;
    };
    // Ribbon hang gate (FinalizeParams::ribbonHangFloor): read on the
    // FINAL fine ground, after every carve.
    u32 gatedPts = 0;
    u32 publishedPts = 0;
    u32 gatedBanked = 0; // gated, yet both banks stand above the water
    vector<f32> gatedHang, bankedHang;
    const auto hangGated = [&](const RiverPoint& pt, const RiverPoint& bw,
                               const RiverPoint& fw) {
        if (pt.halfWidth <= 0.0f) {
            return false;
        }
        const f32 ground =
            bilinearWorld(fine.fineSpec, fine.height, pt.x, pt.z);
        const f32 hang = pt.surface - ground;
        if (hang <= glm::max(params.finalize.ribbonHangFloor,
                             1.5f * pt.halfWidth)) {
            return false;
        }
        // Banks at the carve's edge, 1.4 hw either side of the axis.
        const f32 dx = fw.x - bw.x;
        const f32 dz = fw.z - bw.z;
        const f32 len = dmath::hypot(dx, dz);
        if (len > 0.01f) {
            const f32 px = -dz / len * 1.4f * pt.halfWidth;
            const f32 pz = dx / len * 1.4f * pt.halfWidth;
            const f32 gl = bilinearWorld(fine.fineSpec, fine.height,
                                         pt.x - px, pt.z - pz);
            const f32 gr = bilinearWorld(fine.fineSpec, fine.height,
                                         pt.x + px, pt.z + pz);
            if (gl >= pt.surface - 0.5f && gr >= pt.surface - 0.5f) {
                ++gatedBanked;
                bankedHang.push_back(hang);
            }
        }
        gatedHang.push_back(hang);
        return true;
    };
    const auto medianOf = [](vector<f32>& v) {
        if (v.empty()) {
            return 0.0f;
        }
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    for (const River& river : hydro.rivers) {
        // A lake-fed head whose source lake is not under it (rim
        // basins clipped at the window edge): DEMOTED to a spring —
        // dropping the whole course would delete a long river for
        // its first metre.
        const bool headLakeGone =
            river.lakeFed != 0 && !river.points.empty() &&
            !lakeReachesPoint(allLakes, river.points.front().x,
                              river.points.front().z);
        const auto emit = [&](River&& run) {
            for (const Vec2& ford : river.fords) {
                for (const RiverPoint& pt : run.points) {
                    const f32 dx = pt.x - ford.x;
                    const f32 dz = pt.z - ford.y;
                    if (dx * dx + dz * dz < 64.0f * 64.0f) {
                        run.fords.push_back(ford);
                        break;
                    }
                }
            }
            out.rivers.push_back(std::move(run));
        };
        // A clipped run keeps the course's identity fields — the .twb
        // readers reclassify and name sources off them (TWB5).
        const auto freshRun = [&] {
            River run;
            run.tier = river.tier;
            run.mouthArea = river.mouthArea;
            run.lakeFed = headLakeGone ? u8 { 0 } : river.lakeFed;
            run.sourceLake = headLakeGone ? -1 : river.sourceLake;
            run.headType =
                headLakeGone
                    ? static_cast<u32>(RiverHeadType::Spring)
                    : river.headType;
            return run;
        };
        // Ribbon-vs-nappe contract: the trace runs THROUGH lakes;
        // the emission drops the points a nappe covers. One point of
        // overlap survives on each side (the ribbon reaches under
        // the sheet), and a run resuming past a nappe skips the
        // spring taper like any outlet. The nappe covers a point when it
        // holds the CHANNEL there, the axis and both sides: in a neck
        // narrower than the course the ribbon goes on, or the rest of
        // the channel is dry.
        const auto inFinalLake = [&](const RiverPoint& pt,
                                     const RiverPoint& bw,
                                     const RiverPoint& fw) {
            constexpr f32 kSide = 0.6f; // of the half-width
            if (!lakeCovering(allLakes, pt.x, pt.z)) {
                return false;
            }
            const f32 dx = fw.x - bw.x;
            const f32 dz = fw.z - bw.z;
            const f32 len = dmath::hypot(dx, dz);
            if (len < 0.01f) {
                return true;
            }
            const f32 px = -dz / len * kSide * pt.halfWidth;
            const f32 pz = dx / len * kSide * pt.halfWidth;
            return lakeCovering(allLakes, pt.x - px, pt.z - pz) != nullptr &&
                   lakeCovering(allLakes, pt.x + px, pt.z + pz) != nullptr;
        };
        River run = freshRun();
        bool lastInLake = false;
        bool atHead = true; // next accepted point IS the course head
        const RiverPoint* lastLakePt = nullptr;
        for (size_t pi = 0; pi < river.points.size(); ++pi) {
            const RiverPoint& pt = river.points[pi];
            const RiverPoint& bw = river.points[pi > 0 ? pi - 1 : pi];
            const RiverPoint& fw =
                river.points[glm::min(pi + 1, river.points.size() - 1)];
            const bool head = atHead;
            atHead = false;
            if (!inKeep(pt)) {
                if (run.points.size() >= 2) {
                    emit(std::move(run));
                }
                run = freshRun();
                lastInLake = false;
                lastLakePt = nullptr;
                continue;
            }
            if (inFinalLake(pt, bw, fw)) {
                if (!lastInLake) {
                    run.points.push_back(pt); // reach under the sheet
                    if (run.points.size() >= 2) {
                        emit(std::move(run));
                    }
                    run = freshRun();
                }
                lastInLake = true;
                lastLakePt = &pt;
                continue;
            }
            if (lastInLake) {
                run = freshRun();
                run.lakeFed = 1;
                run.headType =
                    static_cast<u32>(RiverHeadType::LakeOutlet);
                if (lastLakePt) {
                    run.points.push_back(*lastLakePt);
                }
                lastInLake = false;
            }
            if (head) {
                run.headIsSource = 1;
            }
            ++publishedPts;
            if (hangGated(pt, bw, fw)) {
                ++gatedPts;
                RiverPoint gated = pt;
                gated.halfWidth = 0.0f;
                run.points.push_back(gated);
            } else {
                run.points.push_back(pt);
            }
        }
        if (run.points.size() >= 2) {
            emit(std::move(run));
        }
    }
    if (gatedPts > 0) {
        LOG_INFO("tile ({}, {}): ribbon hang gate: {} of {} published "
                 "points publish no ribbon (surface > max({:.0f} m, 1.5 hw) "
                 "over the final ground), hang median {:.1f} m; of which "
                 "banked (both banks at 1.4 hw above the water) {}, hang "
                 "median {:.1f} m",
                 tx, tz, gatedPts, publishedPts,
                 params.finalize.ribbonHangFloor, medianOf(gatedHang),
                 gatedBanked, medianOf(bankedHang));
    }
    return out;
}

TileBakeResult bakeSoloTile(const TileBakeParams& params, i32 tx,
                            i32 tz, const std::atomic<bool>* cancel) {
    // A 1x1-slice map: the tile IS the map rect, so the map pipeline
    // applies unchanged — one stage-1, one hydrology, one finalize.
    // The apron only needs to COVER the hydrology window (rect +
    // waterMargin); production maps widen it to kMapApron
    // (game::bakeMap) so rim basins resolve fully — a bench tile
    // accepts window-clipped rim basins instead of a 6 km sim.
    TileBakeParams solo = params;
    solo.apron = glm::max(params.apron, params.waterMargin);
    const TileStage1 mapS1 = bakeTileStage1(solo, tx, tz, cancel);
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return {};
    }
    const MapDrainage drainage =
        computeMapDrainage(solo, mapS1, tx, tz, 1);
    FinalizeResult ground =
        bakeSliceGround(solo, tx, tz, mapS1, drainage, cancel);
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return {};
    }
    const vector<const FinalizeResult*> grounds { &ground };
    const MapHydrology hydro =
        extractMapHydrology(solo, mapS1, tx, tz, 1, grounds,
                            cancel);
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        return {};
    }
    return bakeSliceWater(solo, tx, tz, mapS1, hydro,
                          std::move(ground), cancel);
}

bool lakeReachesPoint(const vector<Lake>& lakes, f32 x, f32 z) {
    for (const Lake& lake : lakes) {
        if (lake.mask.empty() || lake.maskWidth == 0 ||
            lake.cells == 0) {
            continue;
        }
        // 16 m of reach, in world metres (not mask texels, which
        // follow the routing grid): a receded lake whose nearest
        // covered cell sits farther is a COINCIDENCE, not a supply
        // (measured dev at the spawn col: a pocket of the receded
        // lake 32 m from the head, walled off by its own rim, kept
        // the orphan fleuve alive at 32 m of reach).
        constexpr f32 reach = 16.0f;
        if (x < lake.minX - reach || x > lake.maxX + reach ||
            z < lake.minZ - reach || z > lake.maxZ + reach) {
            continue;
        }
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
                const f32 px = x + static_cast<f32>(dx) * reach;
                const f32 pz = z + static_cast<f32>(dz) * reach;
                if (lake.covers(px, pz)) {
                    return true;
                }
            }
        }
    }
    return false;
}

u64 hashKey(const TileBakeParams& p) {
    core::Fnv64 h;
    reflect::hashReflected(TileBakeParams::staticTypeInfo(), &p, h);
    // Nested params, each by its own key, and the biome table — the
    // only members to keep in step with the struct:
    h.mix(hashKey(p.controls));
    h.mix(hashKey(p.macro));
    h.mix(hashKey(p.fluvial));
    h.mix(hashKey(p.thermal));
    h.mix(hashKey(p.rounding));
    h.mix(hashKey(p.hydrology));
    h.mix(hashKey(p.network));
    h.mix(hashKey(p.imprint));
    h.mix(hashKey(p.mapGrid));
    h.mix(hashKey(p.continent));
    h.mix(hashKey(p.finalize));
    h.mix(hashKey(p.waterSolve));
    h.mix(static_cast<u32>(p.biomeErosion.size()));
    for (const BiomeErosion& b : p.biomeErosion) {
        reflect::hashReflected(BiomeErosion::staticTypeInfo(), &b, h);
    }
    return h.value;
}

} // namespace render::terraingen
