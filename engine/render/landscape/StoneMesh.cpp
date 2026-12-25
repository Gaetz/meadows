#include "engine/render/landscape/StoneMesh.hpp"

#include <cmath>
#include <cstddef>

namespace render {

namespace {

i8 toSnorm8(f32 v) {
    return static_cast<i8>(std::lround(glm::clamp(v, -1.0f, 1.0f) * 127.0f));
}

} // namespace

f32 stoneSpan(const MeshData& mesh) {
    f32 most = 0.0f;
    for (const MeshVertex& v : mesh.vertices) {
        const Vec3 at = glm::abs(v.position);
        most = glm::max(most, glm::max(at.x, glm::max(at.y, at.z)));
    }
    return glm::max(most, 1.0f);
}

StoneMeshData packStoneMesh(const MeshData& mesh, f32 span) {
    StoneMeshData out;
    out.span = span;
    out.vertices.resize(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const MeshVertex& from = mesh.vertices[i];
        StoneVertex& to = out.vertices[i];
        to = {};
        for (i32 a = 0; a < 3; ++a) {
            to.position[a] = static_cast<i16>(std::lround(
                glm::clamp(from.position[a] / span, -1.0f, 1.0f) * 32767.0f));
            to.normal[a] = toSnorm8(from.normal[a]);
            to.color[a] = static_cast<u8>(std::lround(
                glm::clamp(from.color[a] / kShadeSpan, 0.0f, 1.0f) * 255.0f));
        }
        to.uv[0] = toSnorm8(from.uv.x);
        to.uv[1] = toSnorm8(from.uv.y);
    }
    if (mesh.vertices.size() <= 65535) {
        out.shorts.assign(mesh.indices.begin(), mesh.indices.end());
    } else {
        out.longs = mesh.indices;
    }
    return out;
}

rhi::VertexBufferLayout stoneVertexLayout() {
    return { .stride = sizeof(StoneVertex),
             .attributes = { { .location = 0,
                               .format = rhi::VertexFormat::Snorm16x4,
                               .offset = offsetof(StoneVertex, position) },
                             { .location = 1,
                               .format = rhi::VertexFormat::Snorm8x4,
                               .offset = offsetof(StoneVertex, normal) },
                             { .location = 2,
                               .format = rhi::VertexFormat::Snorm8x4,
                               .offset = offsetof(StoneVertex, uv) },
                             { .location = 3,
                               .format = rhi::VertexFormat::Unorm8x4,
                               .offset = offsetof(StoneVertex, color) } } };
}

rhi::VertexBufferLayout stoneCasterLayout() {
    return { .stride = sizeof(StoneVertex),
             .attributes = { { .location = 0,
                               .format = rhi::VertexFormat::Snorm16x4,
                               .offset = offsetof(StoneVertex, position) },
                             { .location = 2,
                               .format = rhi::VertexFormat::Snorm8x4,
                               .offset = offsetof(StoneVertex, uv) } } };
}

} // namespace render
