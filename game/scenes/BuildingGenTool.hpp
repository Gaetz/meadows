#pragma once

#include "engine/building/Building.hpp"
#include "engine/core/Defines.hpp"
#include "engine/render/SceneView.hpp"

namespace data {
class FormDatabase;
}

namespace render {
class MeshCache;
struct TerrainParams;
}

namespace game {

class VillageBuildings;

// The building generator's preview (docs/BATI.md): one generated building
// stood on the ground, regenerated on every knob change, drawn through
// the ordinary scene-mesh path. Nothing is saved or staged — it is the
// bench where a building's look is judged before villages are covered
// with them.
struct BuildingGenContext {
    render::MeshCache& meshCache;
    const render::TerrainParams& terrain;
    const data::FormDatabase& forms; // the building types (BuildingTypeForm)
    Vec3 cameraPos {};
    Vec3 cameraForward { 0.0f, 0.0f, -1.0f };
    VillageBuildings* villages { nullptr }; // the map's, for their panel section
};

class BuildingGenTool {
public:
    // The dev window ("Buildings"): knobs, seed, placement.
    void drawPanel(const BuildingGenContext& ctx, bool* open);

    // Stands the preview on the ground at (x, z), its façade turned
    // `yawDeg` about the vertical, and (re)generates it.
    void place(const BuildingGenContext& ctx, f32 x, f32 z, f32 yawDeg);

    // Draws the parameters of one building of the named type from the
    // current seed (age and ruin are kept). False if no such type.
    bool drawFromType(const BuildingGenContext& ctx, const str& typeName);

    // The preview's instances for this frame's snapshot (none until
    // placed).
    void appendInstances(vector<render::RenderSnapshot::MeshInstance>& out) const;

    building::BuildingParams params;
    // The type the parameters were last drawn from; empty = set by hand.
    str typeName;

private:
    void regenerate(const BuildingGenContext& ctx);

    bool placed { false };
    Vec3 position {};
    f32 yawDeg { 0.0f };
    u32 triangles { 0 };
    bool present[3] {}; // a ruin may have no roof left to draw
};

} // namespace game
