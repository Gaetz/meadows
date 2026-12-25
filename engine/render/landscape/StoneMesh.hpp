#pragma once

#include "engine/assets/MeshData.hpp"
#include "engine/core/Defines.hpp"
#include "engine/rhi/Rhi.hpp"

namespace render {

// A masoned cliff's mesh as the GPU holds it: 20 bytes a vertex where a
// MeshVertex takes 44, and 16-bit indices where they reach. The vertex
// stages read it as they read a MeshVertex: the formats decode in the fetch,
// and what is left is a scale, carried by the instance (`span`), and a
// brightness, carried by the material (kShadeSpan).
struct StoneVertex {
    i16 position[4]; // over `span`, w unused
    i8 normal[4];
    u8 color[4]; // over kShadeSpan
    i8 uv[4];    // the triplanar flag (propenc::kBarkUvY)
};
static_assert(sizeof(StoneVertex) == 20);

struct StoneMeshData {
    vector<StoneVertex> vertices;
    vector<u16> shorts; // the indices, in one of the two
    vector<u32> longs;
    f32 span { 1.0f }; // the scale its instance takes

    u32 indexCount() const {
        return static_cast<u32>(shorts.empty() ? longs.size() : shorts.size());
    }
};

// A stone that holds no soil is a little over white (rock::solid::kBareBlue).
inline constexpr f32 kShadeSpan = 1.125f;

// The span that holds every vertex of a mesh: meshes drawn with one
// instance share the largest of theirs.
f32 stoneSpan(const MeshData& mesh);
StoneMeshData packStoneMesh(const MeshData& mesh, f32 span);

rhi::VertexBufferLayout stoneVertexLayout();
// Position and uv alone, for the shadow casters.
rhi::VertexBufferLayout stoneCasterLayout();

} // namespace render
