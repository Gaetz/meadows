#include <doctest/doctest.h>

#include <cmath>

#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/StoneMesh.hpp"
#include "engine/rock/Solid.hpp"

TEST_CASE("stone mesh: 20 bytes a vertex give back the mesh") {
    render::MeshData mesh;
    for (i32 i = 0; i < 300; ++i) {
        const f32 a = 0.37f * static_cast<f32>(i);
        const f32 tint = 0.70f + 0.001f * static_cast<f32>(i); // up to 1
        const bool bare = i % 2 == 1;
        mesh.vertices.push_back(
            { .position = { 80.0f * std::cos(a), 0.4f * a - 20.0f,
                            60.0f * std::sin(a) },
              .normal = glm::normalize(
                  Vec3 { std::cos(a), 0.5f, std::sin(a) }),
              .uv = { 0.0f, render::propenc::kBarkUvY },
              .color = bare ? Vec3 { 1.0f, 1.0f, rock::solid::kBareBlue } *
                                  (tint / (0.886f + 0.114f * rock::solid::kBareBlue))
                            : Vec3 { tint } });
        mesh.indices.push_back(static_cast<u32>(i));
    }
    const f32 span = 1.02f * render::stoneSpan(mesh);
    CHECK(span > 80.0f);
    const render::StoneMeshData packed = render::packStoneMesh(mesh, span);
    REQUIRE(packed.vertices.size() == mesh.vertices.size());
    CHECK(packed.longs.empty());
    CHECK(packed.indexCount() == mesh.indices.size());
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        // As the vertex fetch decodes them, and the instance and the
        // material scale them.
        const render::StoneVertex& v = packed.vertices[i];
        const render::MeshVertex& from = mesh.vertices[i];
        CHECK(packed.shorts[i] == mesh.indices[i]);
        for (i32 a = 0; a < 3; ++a) {
            CHECK(std::abs(static_cast<f32>(v.position[a]) / 32767.0f * span -
                           from.position[a]) < 0.002f);
            CHECK(std::abs(static_cast<f32>(v.normal[a]) / 127.0f -
                           from.normal[a]) < 0.005f);
            CHECK(std::abs(static_cast<f32>(v.color[a]) / 255.0f *
                               render::kShadeSpan -
                           from.color[a]) < 0.003f);
        }
        CHECK(static_cast<f32>(v.uv[1]) / 127.0f == from.uv.y);
    }
}

TEST_CASE("stone mesh: indices past 16 bits stay whole") {
    render::MeshData mesh;
    mesh.vertices.resize(70000);
    mesh.indices = { 0, 1, 69999 };
    const render::StoneMeshData packed = render::packStoneMesh(mesh, 1.0f);
    CHECK(packed.shorts.empty());
    CHECK(packed.longs == mesh.indices);
}
