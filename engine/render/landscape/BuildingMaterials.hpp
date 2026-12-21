#pragma once

#include "engine/core/Defines.hpp"
#include "engine/rhi/Rhi.hpp"
#include "engine/rhi/UniqueHandle.hpp"

namespace rhi {
class Device;
}

namespace render {

// The look of generated buildings (shaders/building.frag reads it
// through uBuildingLook / uBuildingLook2). Live knobs: the render
// panel's "Buildings" section.
struct BuildingLook {
    f32 tileMeters { 2.4f };  // m of wall one texture tile covers
    f32 reliefDepth { 0.05f }; // parallax depth, in tiles (0 = off)
    f32 reliefShadow { 0.7f }; // 0..1, the crevices' own shadow
    f32 repairs { 0.55f };    // 0..1, how much is patched
    f32 moss { 0.6f };        // 0..1, moss on the damp faces
    f32 damp { 0.6f };        // 0..1, dark stains of water
    f32 normalStrength { 1.0f };
    bool screenRelief { false }; // also feeds the screen-space displacement
};

// The cooked building material arrays (albedo, normal, ORM, height —
// the terrain's .mtex container, the layers of building::BuildingLayer)
// and their bind group: units 0 / 8 / 9 / 3, the terrain's own units,
// so the two shaders share their sampling helpers.
class BuildingMaterials {
public:
    struct Paths {
        str albedo;
        str normal;
        str orm;
        str height;
    };

    BuildingLook look;

    // `layers`: how many the library holds — the count its layer enum
    // says (building::Layer_Count, dungeon::Layer_Count). Arrays of
    // another depth are refused: the vertices index them by that enum.
    void create(rhi::Device& device, const Paths& paths, u32 layers);
    void destroy();

    // False = no cooked arrays (missing files, or a backend without
    // block compression): buildings fall back to the plain mesh shader.
    bool ready() const { return group.id() != 0; }
    rhi::BindGroupHandle bindGroup() const { return group; }

private:
    rhi::UniqueTexture albedo;
    rhi::UniqueTexture normal;
    rhi::UniqueTexture orm;
    rhi::UniqueTexture height;
    rhi::UniqueSampler sampler;
    rhi::UniqueBindGroup group;
};

} // namespace render
