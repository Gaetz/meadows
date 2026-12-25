#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/reflect/Reflect.hpp"
#include "engine/terrain/TerrainBase.hpp"
#include "engine/terrain/generation/ContinentGround.hpp"
#include "engine/terrain/generation/Finalize.hpp"
#include "engine/terrain/generation/FluvialErosion.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/MapLineTypes.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "engine/terrain/generation/Settlements.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"
#include "engine/terrain/generation/ThermalErosion.hpp"
#include "engine/terrain/generation/WaterSolve.hpp"

// The bake pipeline of ONE BOUNDED MAP (docs/PAYSAGE.md §1.3), in
// ordered passes over the whole map (the Peytavie 2019 / UE Water
// lesson: water is a LATER pass over the FINAL terrain):
//   stage 1 — bakeTileStage1: macro + erosion on the map window
//     (map rect + apron), once per map, deterministic;
//   hydrology — extractMapHydrology: lakes/rivers/tiers routed ONCE on
//     that single surface, so every slice carves toward the same water;
//   slices — bakeMapSlice: fine upsample, fine erosion, carves, masks
//     and the lake/river reconcile for ONE slice rect, in parallel.
// bakeSoloTile is the same pipeline on a 1x1-slice map (benches/tests).
//
// Vocabulary: a baked "slice" (historically "tile") ships as a runtime
// render::TerrainRegion (slice + overlapMargin rect); the halo widths
// are, inside out:
//   overlapMargin — ring KEPT in the published region, shared with the
//     neighbour slices (height() blends it away by edge weight; slices
//     of one map are bit-identical there by construction);
//   waterMargin — how far past the map rect the hydrology window
//     extends;
//   apron — stage-1 simulation ring past the map rect, cropped away
//     (kMapApron in production, see below).

namespace render::terraingen {

// Per-biome erosion character, indexed by the biome palette contract
// (TerrainGen.hpp: 0 temperate, 1 arid, 2 alpine, 3 tundra,
// 4 subalpine, 5 steppe). The
// vegetation-cohesion idea: temperate cover holds soil together, arid
// terrain gullies deep, alpine rock stands steeper. capacityScale and
// fineScale feed the sediment-deposition and fine-erosion passes.
struct BiomeErosion {
    f32 erodibility { 1.0f };   // scales the fluvial k per texel
    f32 talusScale { 1.0f };    // scales the thermal angle of repose
    f32 capacityScale { 1.0f }; // scales sediment capacity
    f32 fineScale { 1.0f };     // scales the fine-erosion carve
    REFLECT_BEGIN(BiomeErosion, void)
        REFLECT_FIELD(erodibility)
        REFLECT_FIELD(talusScale)
        REFLECT_FIELD(capacityScale)
        REFLECT_FIELD(fineScale)
    REFLECT_END()
};

struct TileBakeParams {
    u32 worldSeed { 1337 };
    f32 tileSize { 4096.0f };
    // Extra simulated ring past the map rect, cropped away; its rim is
    // the erosion base level. This default is the bench/test value —
    // game::bakeMap overrides it with kMapApron.
    f32 apron { 1536.0f };
    f32 overlapMargin { 64.0f };  // kept ring shared with neighbours
    // Erosion/hydrology grid resolution. This is the FREQUENCY of the
    // fastscape dissection: ridge-valley spacing scales with it (the
    // finalize chain re-details at 4 m / 2 m either way), so it is the
    // knob that spreads the same relief over fewer, broader ups and
    // downs.
    f32 macroTexel { 16.0f };
    // Stage-2 hydrology window: tile + this margin, sampled from the
    // composed neighbourhood terrain.
    f32 waterMargin { 1024.0f };
    // Hydrology ROUTING texel — the grid extractMapHydrology floods,
    // routes and extracts on, decoupled from the erosion's macroTexel
    // (the window samples the phase-A fine ground either way; a finer
    // grid sees the counter-ridges that bury courses). 0 = follow
    // macroTexel. The course PUBLICATION step stays 8 m regardless
    // (kCourseTexel in Hydrology.cpp — the downstream contract).
    // Default 8: measured −61 % buried course points vs 16 m; 4 m
    // gains less than it costs (x4 cells) and 2 m REGRESSES (the
    // routing fragments into parallel rills in the micro-relief).
    f32 hydroTexel { 8.0f };
    // The map-line lock (MapLine.hpp, docs/PAYSAGE.md §1.1): the
    // map hydrology cuts nothing within overlapMargin of the map's
    // lines, and the lines themselves are read above the maps (ring,
    // fine lines, held line lakes). Not reflected, so not in the bake
    // key: flipping the default needs a kTileBakeVersion bump.
    bool lineLocks { true };
    f32 hydroTexelResolved() const {
        return hydroTexel > 0.0f ? hydroTexel : macroTexel;
    }
    ProceduralControlParams controls; // .seed overwritten by worldSeed
    MacroParams macro;
    FluvialParams fluvial;
    ThermalParams thermal;
    RidgeRoundParams rounding; // crest relaxation, uplift-gated
    HydrologyParams hydrology;
    // Stage-0 master network (fleuve promotion in S4 — the true
    // drainage areas the tile window cannot know).
    MasterNetworkParams network;
    // The fleuve imprint (S1): the master courses are CONSTRUCTED into
    // the macro before erosion — channel, alluvial plain, monotone bed.
    MasterImprintParams imprint;
    // Bounded-map border transitions (chantier CARTES v2): shaped
    // into the macro BEFORE the imprint and the erosion. .valid =
    // false = no transitions (the windowed path never sets it).
    MapGridSpec mapGrid;
    // Stage 0 bis — the continent ground a map's stage-1 is cut from
    // (ContinentGround.hpp): one erosion per continent, every map
    // reads the same valleys and gorges across its lines.
    ContinentGroundParams continent;
    FinalizeParams finalize;
    // Solver parameters shared with the sim's boundary sources and the
    // offline oracle (the per-tile option-D solve itself is purged —
    // the real-time windowed sim owns runtime water).
    WaterSolveParams waterSolve { .rainRate = 4.0e-6f };
    // Measured fine-erosion reintroduction (B6) — the carved-rock
    // character coming back on the slopes without re-hatching the
    // socles. All defaults are the LEGACY behavior (bit-exact); the
    // erosion bench (cooker erosion-bench) explores the variants.
    //   fineCalmGate*: the fine-erosion damp reads
    //     smoothstep01(low, high, calm) instead of raw calm, so the
    //     mid-calm halo (0.3-0.6) stops blanketing the slopes.
    //     high <= 0 = legacy raw-calm damp.
    f32 fineCalmGateLow { 0.35f };
    f32 fineCalmGateHigh { 0.7f };
    //   fineSlopeReturn: extra fineScale on steep, non-calm ground
    //     (x(1 + r*steep*(1-calmGated))). 0 = off.
    f32 fineSlopeReturn { 0.35f };
    // The HARD erosion budget (docs/PAYSAGE.md §7.5): meters a texel
    // may lose to the fastscape — `calmCut` on the calm socles (the
    // walking rhythm survives), `roughCut` elsewhere (the versants
    // and massifs dissect), blended on the control calm; the fleuve
    // imprint and the border ridges' cols get the rough budget.
    f32 calmCut { 0.5f }; // the socle is the raw story relief
    f32 roughCut { 250.0f };
    // Cap (m) of the local dimple fill on calm ground before the
    // erosion (0 = no fill: the hollows stay, and become lakes).
    f32 dimpleFillMax { 20.0f };
    //   keepCrestFade: 0 = keep as-is; else the erosion keep fades to
    //     keep*(1-fade) OFF the local crests (crest = stands above the
    //     ~500 m mean), matching the measured profile: erosion belongs
    //     to the mid-slopes, the summits only need light shaping.
    f32 keepCrestFade { 0.35f };
    // Indexed by biome palette id; empty = neutral everywhere. Ids past
    // the table's end fall back to neutral.
    vector<BiomeErosion> biomeErosion {
        { 0.9f, 1.0f, 1.15f, 0.8f },  // temperate
        { 1.3f, 0.85f, 0.7f, 1.5f },  // arid
        { 0.75f, 1.25f, 1.0f, 1.0f }, // alpine
        { 1.0f, 0.9f, 1.2f, 0.7f },   // tundra
        { 0.85f, 1.1f, 1.05f, 0.9f }, // subalpine (temperate->alpine mid)
        { 1.15f, 0.9f, 0.85f, 1.25f }, // steppe (temperate->arid mid)
        { 0.85f, 1.05f, 1.15f, 0.7f }, // dense forest (temperate, soil-bound)
        { 0.9f, 1.0f, 1.15f, 0.8f },   // bocage (temperate)
        { 0.9f, 1.0f, 1.15f, 0.8f },   // clearing (temperate)
        { 1.0f, 0.9f, 1.4f, 0.5f },    // marsh (soft, fills flat)
    };
    // The bake-time witness (docs/PAYSAGE.md §7.7): when `on`, the map
    // hydrology logs, after every re-leveling pass, the course point
    // nearest (x, z) — surface, half-width, the fine ground across it
    // and the floor walk — and the seat and valley passes log their
    // decision on that point. A diagnostic: not reflected, in no key,
    // no effect on the bake (`cooker landscape-report --witness x z`).
    struct Witness {
        bool on { false };
        f32 x { 0.0f };
        f32 z { 0.0f };
    } witness;
    // The top-level scalars; every nested params struct and the biome
    // table are hashed explicitly in hashKey — reflection is flat.
    REFLECT_BEGIN(TileBakeParams, void)
        REFLECT_FIELD(worldSeed)
        REFLECT_FIELD(tileSize)
        REFLECT_FIELD(apron)
        REFLECT_FIELD(overlapMargin)
        REFLECT_FIELD(macroTexel)
        REFLECT_FIELD(waterMargin)
        REFLECT_FIELD(hydroTexel)
        REFLECT_FIELD(fineCalmGateLow)
        REFLECT_FIELD(fineCalmGateHigh)
        REFLECT_FIELD(fineSlopeReturn)
        REFLECT_FIELD(calmCut)
        REFLECT_FIELD(roughCut)
        REFLECT_FIELD(dimpleFillMax)
        REFLECT_FIELD(keepCrestFade)
    REFLECT_END()
};

// The cache key of a whole bake input: every field of every nested
// params struct, by their own keys. game::mapBakeKey is built on it.
u64 hashKey(const TileBakeParams& p);

// Stage-1 output: the tile's eroded coarse terrain + the macro fields
// the finalize masks need. Deterministic per (params, tile).
struct TileStage1 {
    GridSpec sim;
    vector<f32> eroded;  // S3 output
    vector<f32> uplift;  // [0,1] orogeny field (fine-erosion lowland damp)
    vector<f32> deposit; // fluvial + thermal sediment (m) — mask material
    vector<f32> seaDist; // macro coast field (beach mask)
    vector<u8> biome;    // macro biome ids
    vector<f32> gentle;  // passability corridors (fine-erosion damp)
    vector<f32> calm;    // calm-socle family, control calm fused with
                         //   post-erosion valley floors (erosion damp)
    // Diagnostics (never persisted): the pre-erosion macro the
    // budget applied to, and the per-texel cut budget itself.
    vector<f32> macroHeight;
    vector<f32> budget;
};

struct TileBakeResult {
    TerrainRegion region; // cropped to tile + margin, masks included
    vector<Lake> lakes;   // world coordinates, tile-interior only
    vector<River> rivers;
};

// Per-texel erosion-character grids resolved from the biome id grid and
// the BiomeErosion table, box-blurred so erosion sees no seam at biome
// borders (ids are nearest-sampled). Empty table -> empty grids.
struct BiomeCharacter {
    vector<f32> erodibility;
    vector<f32> talusScale;
    vector<f32> capacityScale;
    vector<f32> fineScale;
};
BiomeCharacter biomeCharacter(const GridSpec& spec,
                              const vector<u8>& biome,
                              const vector<BiomeErosion>& table);

// `cancel` (all three functions below): when set and raised, the bake
// aborts at the next pass/iteration boundary and returns a PARTIAL
// result — shutdown only. Callers must discard it: never cache it to
// disk, never publish it to the streamer.
// `coarse` (nullable): the continent ground (stage 0 bis) this window
// is CUT from — the erosion and the piercing already ran over the
// whole continent; only the macro fields are synthesized here. Null =
// the lone erosion of the window (the continent's own bake, benches).
TileStage1 bakeTileStage1(const TileBakeParams& params, i32 tx, i32 tz,
                          const std::atomic<bool>* cancel = nullptr,
                          const ContinentGround* coarse = nullptr);
// The same recipe on an explicit window (the continent's own bake
// runs it over a super cell at its coarse texel).
TileStage1 bakeTileStage1(const TileBakeParams& params, const GridSpec& sim,
                          const ContinentGround* coarse,
                          const std::atomic<bool>* cancel);

// ONE tile through the PRODUCTION (map) pipeline: a 1x1-slice map —
// stage-1 with a basin-resolving apron, the shared map hydrology, one
// slice finalize. Benches, oracles and tests bake through this so they
// exercise exactly what ships. (The windowed per-tile stage-2 — 3x3
// composite, per-tile hydrology, canonical basin resolution, anchor
// ownership — died with the windowed streamer path, chantier CARTES
// M1.5b, docs/PAYSAGE.md §1.1.)
// CONTRACT: the stage order here (stage-1 -> drainage -> slice ground
// -> map hydrology -> slice water) must match game::bakeMap
// (game/MapBaker.cpp); a stage added to one side is added to both.
TileBakeResult bakeSoloTile(const TileBakeParams& params, i32 tx,
                            i32 tz,
                            const std::atomic<bool>* cancel = nullptr);

// --- Bounded-map path (chantier CARTES, docs/PAYSAGE.md §1.1). The
// map is eroded ONCE (a map-sized stage-1); its hydrology is derived
// ONCE over the whole map window; every slice then finalizes against
// that same surface AND the same routed water. Per-slice hydrology
// windows carved toward different water surfaces — up to ~100 m of
// band divergence measured; sharing the hydrology is what makes slice
// borders agree to the fine-erosion residual.

struct MapHydrology {
    GridSpec window;    // map rect + waterMargin, at macroTexel
    vector<f32> ground; // the FINAL map surface on `window` (the
                        //   phase-A grounds decimated, pierced)
    // What pierceLakeOutlets CUT out of the hydrology ground (<= 0,
    // on `window`). Applied onto each slice's FINE ground
    // (applyPierceDelta) before the water carves: gorges and drained
    // basin floors are terrain, not just hydrology bookkeeping.
    vector<f32> pierceDelta;
    // The lowest ground each window cell may be cut to (empty = no
    // bound): the map-line lock, read by every pass that cuts.
    vector<f32> cutFloor;
    // The cuts the map's line gates open through the locked band
    // (MapLine.hpp): stamped on the window before the piercing and on
    // every slice's fine ground in phase C.
    vector<GateStamp> gateStamps;
    // The lakes of the map's lines as this map holds them (MapLine.hpp,
    // holdLineBasin): level and band footprint are the line's, so no
    // pass re-reads them on the map's own ground. Also in hydro.lakes.
    vector<Lake> lineLakes;
    bool holdsLineLake(const Lake& lake) const {
        for (const Lake& held : lineLakes) {
            if (held.level == lake.level && held.minX == lake.minX &&
                held.minZ == lake.minZ && held.maxX == lake.maxX &&
                held.maxZ == lake.maxZ) {
                return true;
            }
        }
        return false;
    }
    // A lake leaves the list: the courses that name a lake by its index
    // follow.
    void dropLake(size_t l);
    HydrologyResult hydro;
    // The villages chosen on this ground and this water (placeVillages);
    // every slice cuts their terraces before its water carves.
    vector<Village> villages;
    // The paths between them (routeVillagePaths); every slice cuts
    // their benches (carvePaths), and a rivière they cross gets a ford.
    vector<MapPath> paths;
};

// The TWO-PHASE map bake (restructuration eau, PAYSAGE §7.8):
//   A. bakeSliceGround — the final terrain, water-free (fine erosion
//      steered by the stage-1 drainage field only);
//   B. extractMapHydrology ON those grounds — flood, piercing, lakes
//      and courses live on the terrain the player walks, so water
//      meets its banks BY CONSTRUCTION (no reconcile pile);
//   C. bakeSliceWater — pierce delta + water carves + masks + the
//      published region and .twb content.

// The stage-1 drainage steering field (drainageArea on the hydrology
// window): computed once per map, shared by every slice's ground pass.
struct MapDrainage {
    GridSpec window;
    vector<f32> area;
};
MapDrainage computeMapDrainage(const TileBakeParams& params,
                               const TileStage1& mapS1, i32 mapX,
                               i32 mapZ, i32 tilesPerSide);
// The same field from any grid holding the stage-1 ground over the
// map's hydrology window (the continent ground: a map's stage-1 is its
// crop, node for node) — the drainage of a map another map's bake needs.
MapDrainage computeMapDrainage(const TileBakeParams& params,
                               const GridSpec& groundSpec,
                               const vector<f32>& stage1Ground, i32 mapX,
                               i32 mapZ, i32 tilesPerSide);

// Phase A — one slice's final ground, no water.
FinalizeResult bakeSliceGround(const TileBakeParams& params, i32 tx,
                               i32 tz, const TileStage1& mapS1,
                               const MapDrainage& drainage,
                               const std::atomic<bool>* cancel =
                                   nullptr);

// Lowers a slice's FINE ground by the piercing's delta. Called by
// bakeSliceWater before the carves.
void applyPierceDelta(FinalizeResult& fine, const MapHydrology& hydro);

// Phase B — `groundSlices` are the phase-A results (any order); the
// window samples them where covered. Past the map rect it reads the
// `ring` (the neighbours' fine ground, computed by this bake) and,
// where no ring slice covers, falls back to the stage-1 (blended over
// ~192 m); it reads no other map's bake, so the result does not depend
// on the bake order. `mapS1.sim` must cover `window` (production apron
// kMapApron >= waterMargin).
MapHydrology extractMapHydrology(
    const TileBakeParams& params, const TileStage1& mapS1, i32 mapX,
    i32 mapZ, i32 tilesPerSide,
    const vector<const FinalizeResult*>& groundSlices,
    const std::atomic<bool>* cancel = nullptr,
    const vector<MapLine>& lines = {},
    const vector<LineSlice>& ring = {});

// Phase C — water carves + masks + region crop + water sidecar
// content for ONE slice, consuming its phase-A ground. Lake ownership
// = bbox center in the slice rect (one solve, one identity per
// basin).
TileBakeResult bakeSliceWater(const TileBakeParams& params, i32 tx,
                              i32 tz, const TileStage1& mapS1,
                              const MapHydrology& mapHydro,
                              FinalizeResult&& fine,
                              const std::atomic<bool>* cancel =
                                  nullptr);

// Does any lake's footprint still cover the neighbourhood of (x, z)
// (a dilated probe, ONE mask texel)? Used to drop lake-fed courses
// whose feeding lake RECEDED after reconciliation: the course was
// traced when the lake overflowed its old spill — keeping it paints
// a water slope down a col nothing feeds any more (measured dev at
// the spawn col).
bool lakeReachesPoint(const vector<Lake>& lakes, f32 x, f32 z);

// Cache identity of the published slices (.trg/.twb file names and the
// map manifest): bump when ANY published output changes — a stage-1,
// hydrology, finalize or default-parameter change alike. Miss it and
// stale caches keep the old landscape. The map cache key also hashes
// the generation pupitre (game::mapBakeKey): an edited parameter is a
// new map on its own; a changed C++ DEFAULT still needs this bump.
constexpr u32 kTileBakeVersion = 173;

// The production stage-1 apron of a map (game::bakeMap): the ring past
// the map rect that the erosion simulates and the rim basins resolve
// in, cropped away. Must cover the hydrology window (>= waterMargin).
constexpr f32 kMapApron = 3072.0f;

// Extra fine-window ring past the kept rect: the fine-erosion pass has
// bounded support (reach + receiver drift + thermal), and this halo
// keeps its edge effects outside what ships. Must exceed that support
// radius; overlapMargin + halo must stay within the apron.
constexpr f32 kFineErosionHalo = 192.0f;

// Runtime detail knobs stamped on every published region. The .trg asset
// does not carry them, so the disk-cache hit path (TerrainBakeStreamer)
// re-stamps these SAME constants — change them only here.
constexpr f32 kRegionDetailAmplitude = 0.35f;
constexpr f32 kRegionDetailWavelength = 5.0f;
constexpr i32 kRegionDetailOctaves = 2;

} // namespace render::terraingen
