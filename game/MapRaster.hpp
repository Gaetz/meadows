#pragma once

#include <atomic>

#include "engine/core/Defines.hpp"
#include "engine/render/landscape/HeightField.hpp"
#include "engine/render/landscape/TerrainNoise.hpp"

// The in-game map raster: a stylized top-down RGBA image
// of an exterior worldspace, generated on the CPU from the SAME pure
// terrain functions the renderer and collision use (render::terrain::
// height / materialWeights — deterministic, authored .ter patches
// included via TerrainParams.patches). No GL, no rhi: bytes in, bytes out
// — headless-testable (MapRasterTest), pushed to the UI through
// UiSystem::setRuntimeTexture.

namespace game {

// The raster request: world extent [minX..maxX] x [minZ..maxZ] rendered
// into a size x size RGBA8 image. Row 0 = minZ (world +Z runs DOWN the
// image), column 0 = minX — the same mapping mapUv() below exposes, so
// markers positioned by CSS left/top percentages land on their pixel.
struct MapRasterDesc {
    const render::TerrainParams* terrain { nullptr };
    f32 minX { 0.0f };
    f32 minZ { 0.0f };
    f32 maxX { 1.0f };
    f32 maxZ { 1.0f };
    u32 size { 512 };
};

// World position -> map UV in [0, 1] (clamped). u = left->right (+X),
// v = top->bottom (+Z) — THE one world->map mapping; the raster loop and
// every marker/POI placement go through it so they can never disagree.
Vec2 mapUv(const MapRasterDesc& desc, f32 worldX, f32 worldZ);

// Generates the stylized raster: water below seaLevel (depth-blended
// blues), land tinted by the material weights (grass/rock/snow/sand) and
// shaded by the terrain normal + a quantized hypsometric lift. Returns
// size * size * 4 tightly packed RGBA bytes (alpha 255). Deterministic:
// the same desc gives bit-identical bytes. `cancel` is the JobSystem
// stop flag: polled per row, a raised flag returns a PARTIAL raster the
// caller must drop (shutdown path — never display or cache it).
// `field` (nullable): the shared height pyramid — the height grid then
// reads it (its own fallback covers what it does not) instead of the
// pointwise function. The minimap passes it; the full-map painter and
// tests stay exact.
vector<u8> generateMapRaster(
    const MapRasterDesc& desc, const std::atomic<bool>* cancel = nullptr,
    sptr<const render::HeightField::Snapshot> field = nullptr);

// What the map draws OVER its ground: the settlements (placed by the
// screen as markers, through mapUv) and the paths between them with
// their crossings (painted into the raster by drawMapOverlay). Plain
// world positions — the controller fills it from the map's settlement
// records or from the baked map's sidecar.
struct MapOverlay {
    struct Site {
        str name;
        f32 x { 0.0f };
        f32 z { 0.0f };
        bool hamlet { false }; // a smaller marker
    };
    // A path meeting a course: tier 1 = a ford, 2 and over = a bridge
    // site (nothing built — the path stops at the water).
    struct Crossing {
        f32 x { 0.0f };
        f32 z { 0.0f };
        bool bridge { false }; // else a ford
    };
    vector<Site> sites;
    vector<vector<Vec2>> paths; // world (x, z) polylines
    vector<vector<Vec2>> sentiers; // the hamlets' ways: a thinner line
    vector<Crossing> crossings;

    bool empty() const {
        return sites.empty() && paths.empty() && sentiers.empty() &&
               crossings.empty();
    }
};

// Paints the overlay's paths (a dark line in a pale casing) and
// crossings into an RGBA raster generateMapRaster produced for `desc`.
// Deterministic; sites are not painted (they are screen markers).
void drawMapOverlay(vector<u8>& pixels, const MapRasterDesc& desc,
                    const MapOverlay& overlay);

} // namespace game
