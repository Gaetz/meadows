#pragma once

#include "engine/core/Defines.hpp"
#include "engine/reflect/Reflect.hpp"
#include "engine/terrain/generation/FineErosion.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"

// Stages S5 + S6 — finalization: bicubic upsample of the eroded macro
// grid to runtime texels, river-bed carving along the extracted
// polylines, a mask-modulated mid-frequency relief pass (so the upsample
// does not read as blurred macro), and the derived mask channels the
// splat/scatter/water systems consume.

namespace render::terraingen {

struct FinalizeParams {
    u32 upsampleFactor { 8 }; // 16 m macro -> 2 m runtime texels
    // River cross-section: depth from local width, parabolic bed, then a
    // bank shoulder blending back into the terrain.
    f32 riverDepthCoef { 0.18f }; // depth = coef * (2 * halfWidth)
    f32 riverDepthMin { 0.6f };
    f32 riverDepthMax { 4.0f };
    f32 bankShoulder { 1.4f }; // extra halfWidths of bank blend
    // Per-tier caps (River::tier): the ruisseau stays wadeable
    // everywhere, the rivière entrenches (riverDepth* above), the
    // fleuve is the swim obstacle with a wide shoulder. Ford spots
    // (River::fords) cap the bed locally, in a band across the course
    // — a ford is TERRAIN, crossable on foot, not a gameplay marker.
    f32 streamDepthMax { 0.5f };
    f32 fleuveDepthMax { 7.0f };
    // How far past its ribbon's edge, in halfWidths, a fleuve looks
    // for its valley floor (the releveling's floor walk) and visits
    // texels in its carve. The bank shoulder itself is `bankShoulder`
    // for every tier.
    f32 fleuveFloorReach { 3.2f };
    f32 fordDepth { 0.4f };
    f32 fordRadius { 9.0f }; // full-cap core; the cap fades out by 2x
    // A fleuve's ford (a path's crossing, TileBake) is as long as the
    // fleuve is wide: its core is this share of the local half-width,
    // never under twice fordRadius.
    f32 fleuveFordSpan { 0.75f };
    // A water carve (bed, bank shoulder, lake bed) never lowers a texel
    // by more than its depth plus this bank: ground standing well
    // above the waterline is a hillside or a cliff the ribbon clips,
    // never a trench to dig (a stream along a 270 m zone wall notched
    // it to the waterline over a 2 m band).
    f32 bankMaxCut { 3.0f };
    // The most a bank SHOULDER texel may lose (m). The shoulder blends
    // the bank back into the hillside; unbounded, it brought every
    // wall within reach of a course down to its waterline — 400 m
    // cuts along the fleuves, a quarter of a slice's ground moved
    // (measured). Floodplain bumps flatten, cliffs stand.
    f32 shoulderCutMax { 12.0f };
    // The most a BED texel may lose (m): the course is as wide as its
    // discharge law says, its valley as narrow as the erosion dug it
    // (one texel in the steep country) — the bed band crossed the
    // walls and cut them to the water (400 m, measured). The bed
    // reaches its depth on the floor; against a wall it stops here
    // and the ribbon beyond is under the rock.
    f32 bedCutMax { 20.0f };
    // Publication gate: a course point whose surface hangs more than
    // max(ribbonHangFloor, 1.5 x half-width) above the FINAL fine
    // ground publishes a half-width of 0 — no ribbon, no sim pin, no
    // brook film. The water profile is smoother than the gorge floor
    // the carves dig (a bed 12-20 m under the water along a steep
    // ramp, measured), and a ribbon drawn at that surface is a sheet
    // in the air over a dry gorge; the sim refuses such cells too.
    f32 ribbonHangFloor { 6.0f };
    // The narrowest PUBLISHED brook (half-width, m): the fine
    // re-leveling floors every point of a course that is a brook by
    // its law at this value (narrowSteep, fitValleys); a river's floor
    // is the sim's pin width. The brook class spans [this, pin) — a
    // brook's visibility is its width (the sim films whatever
    // discharge it gets over the carved notch), so this is the
    // brook's size knob. Lives here and not in HydrologyParams: the
    // continent key hashes those, and a publication floor never
    // touches the continent ground.
    f32 brookMinHalfWidth { 2.5f };
    // The villages (Settlements.hpp): chosen on the map's final ground
    // and water, their terraces cut into the slices. One at most every
    // villageSpacing meters (0 = none: the ground without them); the
    // footprint's mean slope under villageSlopeMax degrees, water
    // within villageWaterReach of its edge, and no point of it moved
    // by more than villageCutMax meters (a steeper site is no site).
    f32 villageSpacing { 2500.0f };
    f32 villageSlopeMax { 10.0f };
    f32 villageWaterReach { 250.0f };
    f32 villageCutMax { 15.0f };
    // The hamlets (Settlements.hpp): a few houses on a small level spot
    // by a brook, drawn after the villages and their paths. Each takes
    // the EMPTIEST site left — the one furthest from every village,
    // hamlet, path and map line — until hamletMax stand on the map or
    // no site is left further than hamletSpacing from all of them (0 =
    // none); the same three tests as a village, at a hamlet's size. A
    // site no sentier can reach gives way to the next emptiest.
    f32 hamletSpacing { 700.0f };
    u32 hamletMax { 15 };
    f32 hamletSlopeMax { 12.0f };
    f32 hamletWaterReach { 400.0f };
    f32 hamletCutMax { 5.0f };
    // The paths between the villages (routeVillagePaths): two villages
    // closer than this are linked when no third stands between them
    // (0 = no path).
    f32 villagePathReach { 6000.0f };
    // A path's grade and bench (routeVillagePaths, carvePaths): the
    // route pays dearly for any step over pathGradeMax (it takes the
    // slope in switchbacks instead), its long profile is then held
    // under that grade, and a bench pathHalfWidth wide is cut along it
    // — never moving the ground by more than pathCutMax, except to
    // stay walkable: past pathSteepMax the profile cuts as deep as it
    // takes (a sunken lane through a ledge, a ramp down a bank to the
    // water; cut only, never a fill; 0 = the stretch stays steep).
    f32 pathGradeMax { 0.15f };
    f32 pathHalfWidth { 3.0f };
    f32 pathCutMax { 6.0f };
    f32 pathSteepMax { 0.50f };
    // The meters of route a path's or a sentier's grade is read over
    // when it is routed: the bench averages the ground along the line,
    // so a short steep step between level ones is a gentle traverse
    // (read as at least 1 m).
    f32 routeGradeBaseline { 48.0f };
    // The network is one: the links are routed in turn and each walks
    // the paths already laid where they serve it, on the same line at
    // the same level. A meter of laid path costs the next route this
    // many meters of flat walk.
    f32 pathLaidCost { 0.8f };
    // The walkers of the route (Settlements.cpp, moveCost / routeCells),
    // in meters of flat walk. overGrade = the share of the grade that
    // triples the excess price of a step past it; a radian of turn
    // costs turnCost; a full turn back costs routeHairpinCost more (a
    // platform to cut: the route takes a face in few long legs). A
    // chemin's cart wants long legs, a sentier's walker holds the
    // grade harder.
    f32 pathOverGrade { 0.4f };
    f32 pathTurnCost { 40.0f };
    f32 sentierOverGrade { 0.2f };
    f32 sentierTurnCost { 40.0f };
    f32 routeHairpinCost { 2500.0f };
    // The meters a route may stray past the box of its two ends.
    f32 routeMargin { 1500.0f };
    // A route walled by a crowded spot (two benches at two levels) is
    // routed again round it routeCrowdTries more times, the spot priced
    // routeCrowdCost meters of walk per cell, per try.
    f32 routeCrowdCost { 400.0f };
    u32 routeCrowdTries { 2 };
    // The deepest a path's profile cuts to stay walkable (both tiers:
    // a ledge, a bank, a brook's notch). Deeper, the route is wrong
    // there — legs stacked up a wall — and the stretch stays steep.
    f32 steepCutMax { 15.0f };
    // A fleuve's own fords (routeField): at most one per
    // fleuveFordSpacing meters of course, the section with the lowest
    // banks among those whose surface falls under fleuveFordSlope over
    // fleuveFordReach meters each side, whose bed lies no deeper than
    // fleuveFordBed under the water and whose banks stand no higher than
    // fleuveFordBank over it.
    f32 fleuveFordSpacing { 1000.0f };
    f32 fleuveFordSlope { 0.02f };
    f32 fleuveFordBed { 0.4f };
    f32 fleuveFordBank { 30.0f };
    f32 fleuveFordReach { 32.0f };
    // The rules of a path's line (Settlements.cpp). It fords a brook:
    // where its line crosses one, the bench comes down to the brook's
    // water and climbs out again. It reads the fine ground its bench is
    // cut in: its profile is surveyed on it and its route prices the
    // relief of it under each move. It keeps clear of the stretches it
    // does not walk — another path's, or its own further along: where
    // its bench would overlap one at another level, the link is routed
    // again round the spot. A map's paths go on into its neighbours: one
    // gate per map line (pathGatesOf), linked to the village nearest to
    // it. A path's own level may hold a wall where its profile gave up
    // its grade: such a line is routed again round the spot; still
    // walled, a village link is not laid when its two villages are
    // joined by way of others (the walker goes round), and a hamlet
    // stands without its sentier — so does one whose sentier is cut past
    // sentierDeepMax.
    // The hollow feet wear into the bench (m at its deepest; 0 = a flat
    // bench): uneven along the way, deepest on the line.
    f32 pathHollow { 0.4f };
    // A hamlet's sentier (placeHamlets): a walker on foot — a steeper
    // grade (sentierGradeMax) held harder, taken in switchbacks —, on a
    // narrower bench that moves the ground less. A site whose sentier
    // would walk more than sentierDetourMax times the crow's line to
    // what it joins, or the way its climb needs at that grade, is no
    // place for a hamlet.
    f32 sentierGradeMax { 0.20f };
    f32 sentierHalfWidth { 1.5f };
    f32 sentierCutMax { 3.0f };
    f32 sentierSteepMax { 0.60f };
    f32 sentierDetourMax { 3.0f };
    // The meters of a sentier its profile may cut past sentierCutMax to
    // stay walkable (cliff country): past it no sentier is laid and the
    // hamlet stands without one (0 = no bound).
    f32 sentierDeepMax { 60.0f };
    f32 seaLevel { kDefaultSeaLevel };
    // Derived masks.
    f32 beachBand { 90.0f };     // meters of shore flagged as beach
    f32 wetnessReach { 48.0f };  // meters of damp ground around water
    f32 flowLogSpan { 4.0f };    // log10 decades of area mapped to [0,1]
    // Mid-frequency relief (baked): keeps 1st-person scale alive between
    // macro texels; the runtime detail noise adds the last octaves.
    f32 reliefAmplitude { 1.1f };
    f32 reliefWavelength { 42.0f };
    // Drainage-preserving upsample: along every coarse cell's D8
    // descent to its receiver, the fine ground is lowered to the
    // linear profile between the two cells inside this half-width
    // (35-degree sides). A texel-wide coarse channel interpolated
    // bicubically became a chain of closed bowls as deep as the
    // channel (hundreds of metres at a pierced gorge), which the map
    // hydrology then drained through kilometres of window-dependent
    // trench — the seam at every map line. 0 = off (legacy).
    f32 drainageCarveHalf { 8.0f };
    // Crest-preserving upsample, the dual of the drainage carve: a
    // one-texel coarse crest running OBLIQUE to the grid resamples as
    // a chain of beads (the diagonal corners of a coarse square stand
    // above its other two, so its centre dips under both — a gorge rim
    // at 1 030-1 041 m on the texels with cols at 990-1 004 m every
    // 16 m, ~900 pinnacles a map, measured). For every coarse square
    // whose diagonal pair dominates the other pair, the fine ground
    // along that diagonal is raised to the chord between the two
    // corners inside this half-width (35-degree sides), BEFORE the
    // drainage carve so a channel still cuts the crest it crosses.
    // 0 = off (the beads, A/B).
    f32 ridgeBridgeHalf { 8.0f };
    // Fine window: the sub-rect of the coarse grid that is upsampled and
    // refined (world meters, clamped to the coarse rect). Zero span =
    // the whole grid (tests, tools). The bake restricts it to
    // tile + margin + fine-erosion halo — upsampling the full apron was
    // wasted work that pays for the fine-erosion pass.
    f32 fineMinX { 0.0f };
    f32 fineMinZ { 0.0f };
    f32 fineSpan { 0.0f };
    // Fine-scale erosion between the macro texels (FineErosion.hpp);
    // iterations = 0 disables the pass AND its micro-thermal follower,
    // restoring the plain bicubic upsample.
    FineErosionParams fine;
    // Lake-bed profile: natural (masked) lakes get a basin carved under
    // their surface — depth grows with the distance to the shore, so
    // banks stay wadeable and the middle is divable. Carve-only (never
    // raises ground); 0 coefficient disables.
    f32 lakeDepthCoef { 0.10f }; // m of depth per m from the shore
    f32 lakeDepthMax { 12.0f };
    // Geological strata. The rockExposure MASK always carries the
    // banding (material-side, zero geometric risk). strataAmplitude
    // additionally displaces the fine grid on very steep faces —
    // shipped OFF: it can beat against the S1 terracing, enable only
    // after a visual review.
    f32 strataAmplitude { 0.0f }; // meters of ledge displacement
    f32 strataPeriod { 14.0f };   // meters of altitude per band
    // Every scalar; `fine` (nested params) is hashed explicitly in
    // hashKey — reflection is flat.
    REFLECT_BEGIN(FinalizeParams, void)
        REFLECT_FIELD(upsampleFactor)
        REFLECT_FIELD(riverDepthCoef)
        REFLECT_FIELD(riverDepthMin)
        REFLECT_FIELD(riverDepthMax)
        REFLECT_FIELD(bankShoulder)
        REFLECT_FIELD(streamDepthMax)
        REFLECT_FIELD(fleuveDepthMax)
        REFLECT_FIELD(fleuveFloorReach)
        REFLECT_FIELD(fordDepth)
        REFLECT_FIELD(fordRadius)
        REFLECT_FIELD(fleuveFordSpan)
        REFLECT_FIELD(bankMaxCut)
        REFLECT_FIELD(shoulderCutMax)
        REFLECT_FIELD(bedCutMax)
        REFLECT_FIELD(ribbonHangFloor)
        REFLECT_FIELD(brookMinHalfWidth)
        REFLECT_FIELD(villageSpacing)
        REFLECT_FIELD(villageSlopeMax)
        REFLECT_FIELD(villageWaterReach)
        REFLECT_FIELD(villageCutMax)
        REFLECT_FIELD(hamletSpacing)
        REFLECT_FIELD(hamletMax)
        REFLECT_FIELD(hamletSlopeMax)
        REFLECT_FIELD(hamletWaterReach)
        REFLECT_FIELD(hamletCutMax)
        REFLECT_FIELD(villagePathReach)
        REFLECT_FIELD(pathGradeMax)
        REFLECT_FIELD(pathHalfWidth)
        REFLECT_FIELD(sentierGradeMax)
        REFLECT_FIELD(sentierHalfWidth)
        REFLECT_FIELD(sentierCutMax)
        REFLECT_FIELD(sentierDetourMax)
        REFLECT_FIELD(sentierDeepMax)
        REFLECT_FIELD(pathCutMax)
        REFLECT_FIELD(pathSteepMax)
        REFLECT_FIELD(routeGradeBaseline)
        REFLECT_FIELD(pathLaidCost)
        REFLECT_FIELD(pathOverGrade)
        REFLECT_FIELD(pathTurnCost)
        REFLECT_FIELD(sentierOverGrade)
        REFLECT_FIELD(sentierTurnCost)
        REFLECT_FIELD(routeHairpinCost)
        REFLECT_FIELD(routeMargin)
        REFLECT_FIELD(routeCrowdCost)
        REFLECT_FIELD(routeCrowdTries)
        REFLECT_FIELD(steepCutMax)
        REFLECT_FIELD(fleuveFordSpacing)
        REFLECT_FIELD(fleuveFordSlope)
        REFLECT_FIELD(fleuveFordBed)
        REFLECT_FIELD(fleuveFordBank)
        REFLECT_FIELD(fleuveFordReach)
        REFLECT_FIELD(sentierSteepMax)
        REFLECT_FIELD(pathHollow)
        REFLECT_FIELD(seaLevel)
        REFLECT_FIELD(beachBand)
        REFLECT_FIELD(wetnessReach)
        REFLECT_FIELD(flowLogSpan)
        REFLECT_FIELD(reliefAmplitude)
        REFLECT_FIELD(reliefWavelength)
        REFLECT_FIELD(drainageCarveHalf)
        REFLECT_FIELD(ridgeBridgeHalf)
        REFLECT_FIELD(fineMinX)
        REFLECT_FIELD(fineMinZ)
        REFLECT_FIELD(fineSpan)
        REFLECT_FIELD(lakeDepthCoef)
        REFLECT_FIELD(lakeDepthMax)
        REFLECT_FIELD(strataAmplitude)
        REFLECT_FIELD(strataPeriod)
    REFLECT_END()
};

u64 hashKey(const FinalizeParams& p);

// The drainage-preserving carve of a grid resampled from a coarser one
// (FinalizeParams::drainageCarveHalf): for each coarse cell with a
// strictly lower D8 neighbour, the target texels within `half` of the
// segment joining the two cell centres are lowered to the linear
// profile between the cells plus a 35-degree lateral rise. Lowering
// only, per cell pair, bounded support. Shared by the slice finalize
// (the published ground) and the map hydrology window past the rect
// (the stage-1 resampled at the routing texel): a texel-wide coarse
// channel resampled finer is otherwise a chain of closed bowls.
void carveCoarseDrainage(const GridSpec& coarse, const vector<f32>& eroded,
                         const GridSpec& target, vector<f32>& grid,
                         f32 half);

// The crest-preserving dual (FinalizeParams::ridgeBridgeHalf): for
// each coarse square whose diagonal corner pair stands above the other
// pair, the target texels within `half` of that diagonal are raised to
// the linear chord between the two corners minus a 35-degree lateral
// fall. Raising only, per square, bounded support. Runs before
// carveCoarseDrainage (a crossing channel wins).
void bridgeCoarseRidges(const GridSpec& coarse, const vector<f32>& eroded,
                        const GridSpec& target, vector<f32>& grid,
                        f32 half);

// The full-cap core of a ford on a course of `tier` and `halfWidth`.
inline f32 fordCoreRadius(const FinalizeParams& params, u32 tier, f32 halfWidth) {
    return tier >= 2 ? glm::max(2.0f * params.fordRadius,
                                params.fleuveFordSpan * halfWidth)
                     : params.fordRadius;
}

struct FinalizeResult {
    GridSpec fineSpec;
    vector<f32> height; // fine grid
    // Mask channels at the COARSE spec resolution (u8, [0,255]).
    vector<u8> flow;
    vector<u8> wetness;
    vector<u8> beach;
    vector<u8> detailAmp;
    vector<u8> rockExposure;
    // Bake-internal, never serialized: per-coarse-cell fine-incision
    // norm [0,1] from the ground pass — the water pass's S6 masks read
    // it (wetness up, detail down in fresh ravines).
    vector<f32> incisionNorm;
    // Bake-internal, never serialized: the paths' benches on the fine
    // grid (carvePaths; under -1e29 = no bench) — the water pass's bank
    // shoulders leave them standing.
    vector<f32> pathFloor;
};

// THE two-phase finalize (restructuration eau 2026-10-12, PAYSAGE
// §7.8): the GROUND pass makes the final terrain with no knowledge of
// water (fine erosion, relief, strata — only the SEA damps relief
// near shores); the map hydrology then runs on this final ground; the
// WATER pass carves the beds/basins/ponds of that hydrology and fills
// the water-aware masks. Water placed on the ground it lives on is
// correct BY CONSTRUCTION — the old order (hydrology on stage-1,
// ground reshaped after) needed a pile of reconcile/clamp correctors
// downstream, each masking the next divergence.
// `drainage`/`drainageSpec`: an accumulation field (drainageArea on
// the stage-1 window) steering the fine ravines toward the macro
// drainage — approximate ground-shaping info, NOT water placement.
FinalizeResult finalizeGround(const GridSpec& coarse,
                              const vector<f32>& eroded,
                              const MacroResult& macro,
                              const vector<f32>* drainage,
                              const GridSpec* drainageSpec,
                              const FinalizeParams& params, u32 seed,
                              const vector<f32>* fineScale = nullptr,
                              const std::atomic<bool>* cancel = nullptr);

// `macro` provides seaDist (beach band); `hydro` lives on ITS OWN grid
// `hydroSpec`, sampled by world coordinates; `deposit` the coarse
// sediment field — scree stays soil-covered in the rockExposure mask.
void finalizeWater(FinalizeResult& out, const GridSpec& coarse,
                   const vector<f32>& eroded, const MacroResult& macro,
                   const HydrologyResult& hydro,
                   const GridSpec& hydroSpec,
                   const FinalizeParams& params, u32 seed,
                   const vector<f32>* deposit = nullptr);

// Legacy single-call wrapper (benches/tests): ground pass then water
// pass. NOTE: the ground pass no longer protects lake/river corridors
// from fine erosion or relief (only the sea does) — the carves own
// the channels now.
FinalizeResult finalizeTerrain(const GridSpec& coarse,
                               const vector<f32>& eroded,
                               const MacroResult& macro,
                               const HydrologyResult& hydro,
                               const GridSpec& hydroSpec,
                               const FinalizeParams& params, u32 seed,
                               const vector<f32>* fineScale = nullptr,
                               const vector<f32>* deposit = nullptr,
                               const std::atomic<bool>* cancel = nullptr);

} // namespace render::terraingen
