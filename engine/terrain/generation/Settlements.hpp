#pragma once

#include <atomic>
#include "engine/terrain/PathField.hpp"
#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/Finalize.hpp"
#include "engine/terrain/generation/Hydrology.hpp"
#include "engine/terrain/generation/MapLineTypes.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"

#include <functional>
#include <string_view>

// The SETTLEMENT SITES (docs/PAYSAGE.md §7.10): a village is chosen on
// the ground and the water the map really has — after the erosion, the
// piercing and the routing — and its terraces are then cut into that
// ground. A site drawn BEFORE the erosion does not hold (measured: the
// erosion moves the ground by tens of meters and routes its courses
// elsewhere than the plan believed). A village stands on several
// levels: a stair of terraces fitted to the slope it leans on, or a
// stepped mound where the ground is level. Pure functions of the map's
// hydrology window: every slice cuts the same villages.

namespace render::terraingen {

// A village's footprint is an ellipse this much longer across its axis
// than along it.
constexpr f32 kVillageAspect = 1.2f;
// Ground less than this over the sea level is the sea's to the
// settlements and their paths (its wash on the shore).
constexpr f32 kSeaShore = 0.5f;

struct Village {
    f32 x { 0.0f };
    f32 z { 0.0f };
    f32 theta { 0.0f };  // the stair rises along this axis (uphill)
    f32 radius { 0.0f }; // half-depth along the axis; wider across it
    static constexpr u32 kMaxLevels = 8;
    // As many terraces as the slope asks for (a few meters of rise each).
    u32 levels { 2 };
    // The terraces' heights (m, absolute), the lowest first: along the
    // axis for a stair, from the rim inward for a mound.
    f32 level[kMaxLevels] {};
    bool mound { false };
    // A hamlet: the same site at a few houses' size — one or two
    // terraces, never a mound.
    bool hamlet { false };
    u32 hash { 0 };
};

// The villages of a map: `window` / `ground` are the hydrology window
// and its final (pierced) ground, `hydro` the courses and lakes routed
// on it; the footprints stay inside the map rect (minX, minZ, size).
// params.villageSpacing = 0: none.
vector<Village> placeVillages(const GridSpec& window, const vector<f32>& ground,
                              const HydrologyResult& hydro, f32 seaLevel,
                              f32 minX, f32 minZ, f32 size,
                              const FinalizeParams& params, u32 seed);

// The terrace of a village under (x, z): 0 = the lowest, -1 = outside
// the footprint.
i32 villageTerraceAt(const Village& village, f32 x, f32 z);

// (x, z) in the village's own frame, as its terraces and banks read it:
// meters along its axis and across it, through the slow warp that keeps
// its outline from being a ruled ellipse.
Vec2 villageLocalAt(const Village& village, f32 x, f32 z);

// The village's main street, in its own frame (villageLocalAt): the
// line through its heart along `dir`, `half` meters each way. It climbs
// from the lowest terrace to the highest at its own grade, slanting
// across the slope where the slope is steep; the terraces' banks are cut
// where it passes, so it is the way from one terrace to the next.
struct VillageSpine {
    Vec2 dir { 1.0f, 0.0f };
    f32 half { 0.0f };
};
VillageSpine villageSpine(const Village& village);

// Where a terrace's lane runs, as a share of the terrace's depth from
// its lower edge: along the middle of a deep terrace (houses on both
// sides), near the lower edge of a shallow one (one row, its back to
// the bank above). The main street stands at the terrace's level there.
f32 villageLaneAt(const Village& village);

// The village's ground at (x, z) — terraces, the banks between them,
// the main street cut through them — and how much of it replaces the
// natural ground there ([0,1]: 1 on the footprint, fading to 0 across
// the skirt).
f32 villageGroundAt(const Village& village, f32 x, f32 z, f32& weight);

// A path's rank: a sentier, a hamlet's way (a walker's: narrow, a
// steeper grade held in switchbacks), or a chemin, between the villages
// and out to the map's lines (a cart's). Saved by value in the
// settlements sidecar and the map records: the order is the format.
enum class PathTier : u8 { Sentier, Chemin };
constexpr std::string_view nameOf(PathTier tier) {
    return tier == PathTier::Sentier ? "sentier" : "chemin";
}

// The bench a tier is cut to (FinalizeParams sentier* / path*): its
// half-width, the bound of its cut and fill, the steepest its profile
// climbs.
struct BenchSpec {
    f32 halfWidth;
    f32 cutMax;
    f32 steepMax;
};
inline BenchSpec benchOf(PathTier tier, const FinalizeParams& params) {
    return tier == PathTier::Sentier
               ? BenchSpec { params.sentierHalfWidth, params.sentierCutMax,
                             params.sentierSteepMax }
               : BenchSpec { params.pathHalfWidth, params.pathCutMax,
                             params.pathSteepMax };
}

// How a path crosses a run of water: a brook stepped over (the bench
// bridges it), a ford — a rivière's where the path enters it, a
// fleuve's on one of its ford sites, a point of its course; the bake
// cuts both — or a bridge site (a fleuve off its fords, a lake). Saved
// by value in the settlements sidecar: the order is the format
// (FleuveFord came last; an older sidecar holds its fleuve fords as
// RiviereFord).
enum class CrossingKind : u8 { Step, RiviereFord, Bridge, FleuveFord };
constexpr bool isFord(CrossingKind kind) {
    return kind == CrossingKind::RiviereFord || kind == CrossingKind::FleuveFord;
}

// Where a path's far end lands: on a settlement's heart (`to` names
// it), on the map's line where its neighbour's path goes on (a chemin
// out to a gate), or on another path (a sentier joining one on its
// way). The settlements sidecar writes `to` = `from` for the last two
// and tells them apart by the tier.
enum class PathEnd : u8 { Settlement, MapLine, Path };

// What a path's point stands on: its bench (cut by carvePaths), the
// water (a rivière, a fleuve or a lake — the water pass owns that
// ground) or a village's terraces (they are the ground). Saved by value
// in the map's settlements sidecar: the order is the format.
enum class PathFooting : u8 { Bench, Water, Terrace };
constexpr bool benched(PathFooting f) { return f == PathFooting::Bench; }

// A path between two villages: the route a walker takes on the map's
// final ground (least cost: the grade of each step — switchbacks where
// the slope is over the path's grade —, the cliffs, the water by its
// tier, the fords), from one village's heart to the other's. `points`
// are (x, the path's own level, z), ~8 m apart: the level is the long
// profile held under the grade, the bench carvePaths cuts. `footing`
// says what each point stands on (PathFooting); `crossings` are where
// the path enters the water, one per run of Water points, by how it
// crosses (CrossingKind).
struct MapPath {
    struct Crossing {
        Vec3 at { 0.0f };
        CrossingKind kind { CrossingKind::Step };
    };
    // Indices into the map's villages; `to` only when `end` is
    // PathEnd::Settlement (else it repeats `from`).
    u32 from { 0 };
    u32 to { 0 };
    PathEnd end { PathEnd::Settlement };
    PathTier tier { PathTier::Chemin };
    f32 length { 0.0f };
    vector<Vec3> points;
    vector<PathFooting> footing;
    vector<Crossing> crossings;
    // Per point, the slope (1 - normal.y) of the ground before the bench
    // was cut (surveyPathCountry); empty = not surveyed.
    vector<f32> country;
};

// The ground the benches are cut in, at a world point: the slices' fine
// ground, pierced. The window's ground holds one point of it per routing
// texel — a ravine or a ledge between two of them is not in it. Empty =
// the window's ground.
using GroundRead = std::function<f32(f32 x, f32 z)>;

// Where a path leaves the map for its neighbour: one place per map line,
// on the line. Both maps the line separates find the same one — it is
// read from the line (its gates and lakes) and from the ground within
// kMapLineBand of it, which both hold alike — and each leads a path of
// its own to it, at the level of the line's ground: the two meet.
struct PathGate {
    f32 x { 0.0f };
    f32 z { 0.0f };
    f32 level { 0.0f };
};
// The band of a map's lines the bake leaves as the fine ground stands
// (the line lock of bakeSliceWater, 1.5 x TileBakeParams::overlapMargin):
// no bench is cut in it, a path there walks the ground.
constexpr f32 kMapLineBand = 96.0f;

// The gates of a map's lines: on each, the dry and gentle place a
// walker reaches at the least cost from a kilometer inside both maps
// (on the ground alone), clear of the courses and of the lakes the
// line crosses and of the segment's ends (the corners belong to other
// lines too). None on a line with no such place. `groundAt` is the
// fine ground before any water, on the line and a kilometer across it.
vector<PathGate> pathGatesOf(const vector<MapLine>& lines,
                             const GroundRead& groundAt, f32 seaLevel);

// The paths of a map: its villages linked to their neighbours (two
// villages within params.villagePathReach with no third nearer to
// both), each link routed on the window's ground.
// The routes stay inside the map rect (minX, minZ, size): the benches
// are cut in this map's slices only. A path's profile is surveyed on
// `fine` when given. Each of `gates` is linked to the village nearest
// to it by a path that ends ON the gate (to == from: it joins no
// settlement of this map).
vector<MapPath> routeVillagePaths(const GridSpec& window,
                                  const vector<f32>& ground,
                                  const HydrologyResult& hydro, f32 seaLevel,
                                  f32 minX, f32 minZ, f32 size,
                                  const vector<Village>& villages,
                                  const FinalizeParams& params,
                                  const GroundRead& fine = {},
                                  const vector<PathGate>& gates = {},
                                  const std::atomic<bool>* cancel = nullptr);

// The hamlets of a map and their sentiers, drawn once its villages
// stand and their paths are routed. Each hamlet takes the emptiest site
// left, so they people the land the villages and the paths leave
// alone; they are then linked from the nearest outward, each to what
// is already linked — a village, a path of `paths`, a hamlet's sentier
// —, so a remote hamlet is walked to through its neighbour's. A site
// no sentier reaches (one that walks no more than
// params.sentierDetourMax times the crow's line to what it joins, or
// the way its climb needs at params.sentierGradeMax) is given up for
// the next emptiest. Like a path, a sentier stops at a
// fleuve it has to cross: a bridge site.
// The caller appends the hamlets AFTER the villages and the sentiers
// AFTER the paths (a village's or a path's index never depends on
// them): a sentier's `from` is villages.size() + its hamlet's rank,
// its tier 0.
struct HamletPlan {
    vector<Village> hamlets;
    vector<MapPath> sentiers;
};
HamletPlan placeHamlets(const GridSpec& window, const vector<f32>& ground,
                        const HydrologyResult& hydro, f32 seaLevel, f32 minX,
                        f32 minZ, f32 size, const vector<Village>& villages,
                        const vector<MapPath>& paths,
                        const FinalizeParams& params, u32 seed,
                        const GroundRead& fine = {},
                        const std::atomic<bool>* cancel = nullptr);

// The stretches of the paths that show on the ground, for the path
// field the renderer and the scatter read (PathField): a path is cut
// where it runs on a village's terraces and where it meets a bridge
// site (a fleuve, a lake — nothing is built, it stops at the water); a
// ford is walked through, so the stretch carries on across it.
vector<PathRun> pathRunsOf(const vector<MapPath>& paths);

// Reads, under every point of the paths, the slope of the ground they
// are about to be cut in (`groundAt`: the ground BEFORE carvePaths). A
// bench is flat on any hillside; what grows and lies on it is the
// hillside's (PathField::Sample::benchSlope).
void surveyPathCountry(vector<MapPath>& paths, const GroundRead& groundAt);

// Cuts the paths' benches into a fine ground: pathHalfWidth of level
// ground along each line (sentierHalfWidth along a sentier), banked
// back into the slope, the cut bounded by pathCutMax (sentierCutMax)
// but where the profile cut deeper to stay walkable (pathSteepMax);
// nothing where the path is in the water, the bench runs down to the
// water's edge. `floor`, when given, receives the benches' ground
// (FinalizeResult::pathFloor).
void carvePaths(const GridSpec& fine, vector<f32>& height,
                const vector<MapPath>& paths, const FinalizeParams& params,
                vector<f32>* floor = nullptr);

// Cuts the villages into a fine ground.
void stampVillages(const GridSpec& fine, vector<f32>& height,
                   const vector<Village>& villages);

} // namespace render::terraingen
