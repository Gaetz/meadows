#pragma once

#include <filesystem>
#include <functional>
#include <optional>

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/TileBake.hpp"

namespace core {
class JobSystem;
}

namespace game {

// The bounded-map baker (docs/PAYSAGE.md §1.1, chantier CARTES M1):
// ONE global erosion for the whole map — stage-1 on a map-sized window
// — then every 4096 m slice finalized against that single shared
// surface (the map stage-1 stands in for all nine 3x3 neighbours, so
// interior slice borders are derived from identical ground by
// construction; measured 0-8 m of band divergence vs 200-441 m for
// independently-windowed tiles). Slices ship in the streamer's own
// cache format (tile_<tx>_<tz>_v<N>.trg + .twb) inside
// <cacheDir>/map_<mx>_<mz>/ next to a manifest, so the runtime can
// stream a baked map with the existing machinery.
constexpr u32 kMapBakeVersion = 2; // 2: manifest carries the bake key
constexpr i32 kMapTilesPerSide = 2; // 2 x 4096 m = 8192 m — the Skyrim
                                    // scale (docs/PAYSAGE.md §7.5); a
                                    // MasterNetwork super-region (49152 m,
                                    // offset -16384) holds 6x6 maps and
                                    // ONE continent (§7.8 E1c)

struct MapBakeStats {
    f64 continentSeconds { 0.0 }; // 0 when cached or disabled
    f64 stage1Seconds { 0.0 };
    f64 sliceSeconds { 0.0 };
    u32 slicesWritten { 0 };
    bool cancelled { false };
    // Under lineLocks: the ring and the four lines (west, east, north,
    // south) the map baked against.
    f64 ringSeconds { 0.0 };
    f64 lineSeconds { 0.0 };
    vector<render::terraingen::MapLine> lines;
};

// Diagnostic tap on the map pipeline (the seam instrument of `cooker
// bake-map --stages`): called on the calling thread after each ground
// stage, in pipeline order, with a sampler of the ground as that stage
// leaves it (NaN = no sample there). The sampler dies with the call.
using MapBakeProbe = std::function<void(
    const char* stage, const std::function<f32(f32 x, f32 z)>& at)>;

// Bakes map (mapX, mapZ) into <cacheDir>/map_<mx>_<mz>/ (created).
// `params` is the game's TileBakeParams (tileSize = the slice size);
// the map window derives from it (tileSize * tilesPerSide, apron =
// kMapApron). Slices run on `jobs` workers when given (the map stage-1
// is shared read-only), synchronously otherwise. `progress` (nullable)
// is called from the calling thread as slices land: (done, total).
// Cancellation: the JobSystem stop flag — a cancelled bake writes no
// manifest (partial slices are orphaned by the missing manifest and
// overwritten on the next run).
// Its stage order (stage-1 -> slice grounds -> map hydrology -> slice
// water) must match terraingen::bakeSoloTile, the same pipeline on a
// 1x1 map: a stage added on one side is added on the other.
MapBakeStats bakeMap(const render::terraingen::TileBakeParams& params,
                     i32 mapX, i32 mapZ,
                     const std::filesystem::path& cacheDir,
                     core::JobSystem* jobs = nullptr,
                     i32 tilesPerSide = kMapTilesPerSide,
                     const std::function<void(u32, u32)>& progress = {},
                     const MapBakeProbe& probe = {});

// The map's cache directory under the seed cache root.
std::filesystem::path mapCacheDir(const std::filesystem::path& cacheDir,
                                  i32 mapX, i32 mapZ);

// The map OVERVIEW: the global stage-1 surface decimated to 64 m,
// written by bakeMap next to the slices (rim + 3 km of shaped apron
// included). It is the runtime fallback INSIDE a baked map — a
// pointwise analytic mirror cannot follow a globally carved valley
// network (measured -250..-456 m mean drift in the highlands), the
// map's own coarse truth can (upsampling error only).
struct MapOverview {
    render::terraingen::GridSpec grid;
    vector<f32> heights;
};
std::optional<MapOverview> loadMapOverview(
    const std::filesystem::path& mapDir);

// The map's settlements sidecar, written with the manifest: its
// villages and the paths between them (Settlements.hpp) as text — what
// the map export stages as records and the instruments read back.
// readMapSettlements appends; false = no file or a malformed one.
inline constexpr const char* kMapSettlementsFile = "settlements.txt";
bool writeMapSettlements(const std::filesystem::path& mapDir,
                         const vector<render::terraingen::Village>& villages,
                         const vector<render::terraingen::MapPath>& paths);
bool readMapSettlements(const std::filesystem::path& mapDir,
                        vector<render::terraingen::Village>& villages,
                        vector<render::terraingen::MapPath>& paths);

// The bake KEY of a map: every DATA input that can differ between two
// bakes of the same binary — the world seed, the sea level, the recurve
// knobs, the slice size and layout, the border lattice — plus
// kTileBakeVersion for the C++ defaults and the key of the continent it
// is cut from (its own code version included). Stored in the manifest and
// compared on read, so a changed landscape.toml can never be judged on
// a stale cache (the seed-only cache key was the trap: a sea-level
// change reached the player only after a hand-cleared terrain-cache).
// Grows with the data inputs: when generation parameters become a
// Form, that Form hashes in here.
// The params a map's stage-1 bakes with: the slice params widened to
// the whole map (tileSize = the map's, the production apron, the border
// lattice filled from the world seed).
render::terraingen::TileBakeParams mapStage1Params(
    const render::terraingen::TileBakeParams& params, i32 tilesPerSide);

u64 mapBakeKey(const render::terraingen::TileBakeParams& params,
               i32 tilesPerSide);

// A map is usable only when its manifest MATCHES (coords, slice
// layout, bake version, and the bake key when `params` is given) — a
// stale dir from another configuration must re-bake, not half-load
// (existence alone lied: a 2x2 test map masqueraded as a 6x6
// production one).
bool mapBakedAndValid(const std::filesystem::path& cacheDir, i32 mapX,
                      i32 mapZ, i32 tilesPerSide,
                      const render::terraingen::TileBakeParams* params =
                          nullptr);

// The SEAM of two adjacent baked maps, read off their caches (the
// line rule's measure, docs/PAYSAGE.md §1.1): what the two maps a line separates
// must publish alike. The ground is compared over the band both carry
// (+-overlapMargin); the water where a published course crosses the line
// itself — beside the line each map draws its own side alone.
struct MapSeamCrossing {
    f32 along { 0.0f }; // world coordinate along the line
    f32 surface { 0.0f };
    f32 halfWidth { 0.0f };
    u32 tier { 0 };
};
struct MapSeam {
    bool vertical { false }; // the line is x = lineAt (else z = lineAt)
    f32 lineAt { 0.0f };
    f32 groundRms { 0.0f };
    f32 groundWorst { 0.0f };
    f32 groundWorstX { 0.0f }; // where
    f32 groundWorstZ { 0.0f };
    u64 groundSamples { 0 };
    // Crossings both maps publish within kMapSeamCrossingMatch of each
    // other, and what separates them at worst.
    u32 paired { 0 };
    f32 placeWorst { 0.0f };
    f32 levelWorst { 0.0f };
    f32 levelMean { 0.0f };
    f32 widthWorst { 0.0f };
    // Crossings one map publishes with no ribbon of the other within
    // kMapSeamCrossingMatch: a course cut at the line.
    vector<MapSeamCrossing> loneFirst;
    vector<MapSeamCrossing> loneSecond;
};
constexpr f32 kMapSeamCrossingMatch = 24.0f;
// nullopt when the maps are not neighbours across one line or a facing
// slice cannot be read.
std::optional<MapSeam> measureMapSeam(
    const render::terraingen::TileBakeParams& params,
    const std::filesystem::path& cacheDir, i32 tilesPerSide, i32 mapX,
    i32 mapZ, i32 pairX, i32 pairZ);

} // namespace game
