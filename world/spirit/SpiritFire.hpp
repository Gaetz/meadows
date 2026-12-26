#pragma once

#include <array>

#include "engine/core/Defines.hpp"
#include "engine/terrain/FireField.hpp"
#include "engine/terrain/WindField.hpp"
#include "world/spirit/SpiritRules.hpp"

// Chantier ESPRITS E3 — the fire lane, headless: the camera window the
// fire field lives in (the water sim's footprint and scroll discipline),
// the material -> fuel blend the kernel's FuelFn is built from, and the
// ONE job body a worker runs (init/scroll, ignitions, N steps, the render
// mask and the emitter centers). The scene owns the grid between jobs
// and moves it in and out (one job in flight, value copies of everything
// else — the Phase-5 rule: a worker touches neither the World nor the
// GPU). Deterministic for a given input, like the kernel.

namespace world {

struct FireWindow {
    static constexpr f32 kSpan = 512.0f; // the water sim's footprint
    static constexpr f32 kTexel = 2.0f;
    // The focus straying past this from the window's center scrolls it
    // (a cast reaches ~180 m: the window must still cover the aim).
    static constexpr f32 kRecenter = kSpan * 0.125f;
    // The window centered (cell-snapped) on the focus.
    static render::terraingen::GridSpec specFor(f32 focusX, f32 focusZ);
    // The whole-cell scroll bringing `spec` back over the focus — zero
    // while the focus is within kRecenter of the window's center.
    static void scrollFor(const render::terraingen::GridSpec& spec,
                          f32 focusX, f32 focusZ, i32* dCol, i32* dRow);
};

// The terrain's splat families, the per-cell weights the fuel is blended
// from (render::terrain::MaterialWeights channels, in this order). Each
// family feeds the rule table's material class of the same name
// (SurfaceMaterialForm.materialClass).
enum class SplatFamily : u8 { Grass = 0, Rock, Cliff, Snow, Sand, kCount };
constexpr size_t kSplatFamilies = static_cast<size_t>(SplatFamily::kCount);
using SplatWeights = std::array<f32, kSplatFamilies>;
// The fuel blend's inputs, resolved ONCE from the compiled rule table:
// the props of every material class in `SpiritRuleTable::classIndex`
// order, and the class each splat family feeds (by name; -1 = no record,
// the family is inert). A class no splat family names gets no weight.
struct GroundProps {
    vector<MaterialProps> classes;
    std::array<i32, kSplatFamilies> classOf;
    GroundProps() { classOf.fill(-1); }
};
GroundProps groundPropsFrom(const SpiritRuleTable& rules);
// One cell's fuel from the splat weights (normalized here) and the
// baked region wetness (a marsh damps like a wet material).
render::terrain::FireCellFuel fuelFromWeights(const GroundProps& props,
                                              const SplatWeights& weights,
                                              f32 wetness);

struct FireIgnition {
    f32 x { 0.0f };
    f32 z { 0.0f };
    f32 radius { 1.0f };
    f32 heat { 1.0f };
};

struct FireDouse {
    f32 x { 0.0f };
    f32 z { 0.0f };
    f32 radius { 1.0f };
};

// One job's input, moved in. An invalid grid (no window yet) is
// initialised at `spec`; a valid one is scrolled to `spec` when the
// origins differ (whole cells, bit-exact interior).
struct FireJobInput {
    render::terrain::FireGrid grid;
    render::terraingen::GridSpec spec;
    render::terrain::FireParams params;
    vector<FireIgnition> ignitions;
    vector<FireDouse> douses; // applied before the ignitions
    u32 steps { 1 };
    render::terrain::FuelFn fuel;
    render::terrain::WetFn wet;
    // The wind field (m/s) copied in; the kernel takes |wind| / windFullSpeed
    // as its 0..1 strength. Empty gusts + zero global = calm.
    render::terrain::WindField wind;
    f32 windFullSpeed { 10.0f };
    u32 epoch { 0 };
    u32 maxCenters { 1024 };
    // Cells of a loaded save, written into the window before anything
    // else (FireStateForm -> unpackFireCells).
    vector<render::terrain::FireSavedCell> restores;
};

struct FireJobOutput {
    render::terrain::FireGrid grid;
    render::terrain::FireStats stats;
    vector<u8> scorch;    // the render mask (fireScorch)
    vector<u8> glow;      // the ember mask (fireGlow)
    vector<u8> state;     // FireState per cell (the gameplay's "is it burning")
    // The burning and burnt cells, what a save carries (packFireCells).
    vector<render::terrain::FireSavedCell> cells;
    vector<Vec2> burning; // burning cell centers, hottest first
    u32 epoch { 0 };
    f32 millis { 0.0f };
    // False once nothing burns: the lane idles (no job) until the next
    // ignition; the scorch stays as it is.
    bool active { false };
};

FireJobOutput runFireJob(FireJobInput&& in);

// A TREE in the fire (docs/CHANTIER-ESPRITS.md E3.e): never removed —
// it heats while the cells around its trunk burn, catches, burns for a
// while (its canopy going progressively, like winter's leaf fall, the
// wood charring), then stands bare and regrows over a long time. Data
// per spirit (SpiritForm tree*); the scene keeps one state per tree.
struct TreeFireParams {
    f32 ignitionSeconds { 6.0f }; // in full surrounding fire
    f32 burnSeconds { 25.0f };
    f32 regrowSeconds { 900.0f };
};
enum class TreeFirePhase : u8 { Cold = 0, Burning, Burnt };
struct TreeFire {
    TreeFirePhase phase { TreeFirePhase::Cold };
    f32 heat { 0.0f };  // 0..1 toward ignition
    f32 burn { 0.0f };  // 0..1 canopy gone (the mask's B channel)
    f32 timer { 0.0f }; // seconds in the current phase
    bool idle() const { return phase == TreeFirePhase::Cold && heat <= 0.0f && burn <= 0.0f; }
};
// `exposure` = the share (0..1) of the cells around the trunk that burn; a
// flame turned on the tree itself counts for more than 1. Returns true the
// tick the tree catches.
bool advanceTreeFire(TreeFire& tree, f32 exposure, f32 dt,
                     const TreeFireParams& params);

// A tree as a flame meets it, metres.
struct TreeShape {
    Vec3 base { 0.0f };
    f32 height { 10.0f };
    f32 radius { 3.0f };     // the crown's, at its widest
    f32 crownStart { 3.0f }; // bare trunk below, above the base
};
// Does a cone of flames (`halfAngle` radians, `forward` a unit vector) touch
// the trunk or the crown?
bool flameReachesTree(const Vec3& origin, const Vec3& forward, f32 range,
                      f32 halfAngle, const TreeShape& tree);

// The FireStateForm's `cells` text: "x z state fuel regrow ember;" per
// cell, burning cells first (a cap keeps the record bounded: the burnt
// tail is the least precious).
str packFireCells(const vector<render::terrain::FireSavedCell>& cells,
                  size_t maxCells = 65536);
vector<render::terrain::FireSavedCell> unpackFireCells(const str& text);

} // namespace world
