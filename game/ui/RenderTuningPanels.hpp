#pragma once

namespace core {
class FrameProbe;
}
namespace render {
class WorldRenderer;
struct AtmosphereParams;
struct TerrainParams;
}

namespace game {

// The world renderer's ImGui dev panels (tuning, tree builder, GPU
// perf), kept out of render::WorldRenderer so the renderer itself carries no
// dev-UI code (docs/RENDERING.md §7). Stateless: every panel edits the
// renderer's live knobs in place through its public tuning accessors —
// this class is the renderer's debug UI, not a subsystem. The "Save
// render tuning" buttons only raise the renderer's save request; the
// scene owns the plugin write (consumeSaveTuningRequest).
class RenderTuningPanels {
public:
    // Terrain & streaming: stats, seed, vegetation radii, culling A/Bs.
    // `terrain` is the scene-owned world params (the seed and sea level
    // edits land there; Regenerate requests the renderer's rebuild).
    static void drawTerrainPanel(render::WorldRenderer& r,
                                 render::TerrainParams& terrain);
    // Rendering & post-FX: every live render knob (grass, GI, lighting,
    // sun FX, fog, water, post) + the atmosphere sliders.
    static void drawRenderPanel(render::WorldRenderer& r,
                                render::AtmosphereParams& atmos);
    // Tree builder: what grows in this world, and its seasons (the species
    // themselves are edited in the TreeCreation scene).
    static void drawTreeBuilderPanel(render::WorldRenderer& r);
    // Per-pass GPU/CPU budget table ("GPU Perf" window).
    // `cpuProbe` = the scene's FrameProbe for the CPU column (nullable).
    static void drawPerfPanel(render::WorldRenderer& r,
                              const core::FrameProbe* cpuProbe);
};

} // namespace game
