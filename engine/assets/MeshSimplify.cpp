#include "engine/assets/MeshSimplify.hpp"

#include <cmath>
#include <cstring>

#include <meshoptimizer.h>

#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"

namespace assets {

void simplifyMesh(render::MeshData& mesh, u32 targetTriangles) {
    const size_t indexCount = mesh.indices.size();
    if (indexCount / 3 <= targetTriangles || mesh.vertices.empty()) {
        return;
    }
    const size_t targetIndices = static_cast<size_t>(targetTriangles) * 3;
    const f32* positions = &mesh.vertices[0].position.x;
    const size_t stride = sizeof(render::MeshVertex);

    vector<u32> simplified(indexCount);
    f32 error = 0.0f;
    // UV-aware collapse: the position-only path merged vertices across
    // the scans' UV-atlas seams — one side of a boulder ended with
    // stretched, striped texels ("la texture n'en fait pas le tour").
    // The uv attribute weight keeps island boundaries intact.
    const f32* uvs = &mesh.vertices[0].uv.x;
    const f32 kUvWeight[2] = { 1.0f, 1.0f };
    size_t count = meshopt_simplifyWithAttributes(
        simplified.data(), mesh.indices.data(), indexCount, positions,
        mesh.vertices.size(), stride, uvs, stride, kUvWeight, 2, nullptr,
        targetIndices, 0.05f, 0, &error);
    if (count > targetIndices * 3 / 2) {
        // Give the error budget room before surrendering topology.
        count = meshopt_simplifyWithAttributes(
            simplified.data(), mesh.indices.data(), indexCount,
            positions, mesh.vertices.size(), stride, uvs, stride,
            kUvWeight, 2, nullptr, targetIndices, 0.3f, 0, &error);
    }
    if (count > targetIndices * 3 / 2) {
        // Topology resisted (scans are full of tiny disconnected shells):
        // the sloppy simplifier ignores topology and always converges —
        // last resort only, it is what caused the seam smearing.
        count = meshopt_simplifySloppy(simplified.data(),
                                       mesh.indices.data(), indexCount,
                                       positions, mesh.vertices.size(),
                                       stride, targetIndices, 0.1f, &error);
    }
    simplified.resize(count);

    // Compact the vertex buffer to the surviving set.
    vector<render::MeshVertex> packed(mesh.vertices.size());
    const size_t unique = meshopt_optimizeVertexFetch(
        packed.data(), simplified.data(), count, mesh.vertices.data(),
        mesh.vertices.size(), stride);
    packed.resize(unique);
    mesh.vertices = std::move(packed);
    mesh.indices = std::move(simplified);
    LOG_INFO("simplifyMesh: {} tris -> {} ({} verts)", indexCount / 3,
             count / 3, unique);
}

namespace {

struct PackedStone {
    u16 position[3];
    i8 normal[3];
    u8 grey;
    // meshoptimizer packs vertices by multiples of four bytes.
    u8 pad[2] { 0, 0 };
};
static_assert(sizeof(PackedStone) == 12);

struct PackedHeader {
    u32 vertices { 0 };
    u32 indices { 0 };
    u32 vertexBytes { 0 };
    u32 indexBytes { 0 };
    Vec3 lo { 0.0f };
    Vec3 size { 0.0f };
};

} // namespace

vector<u8> packStone(const render::MeshData& mesh) {
    PackedHeader header;
    header.vertices = static_cast<u32>(mesh.vertices.size());
    header.indices = static_cast<u32>(mesh.indices.size());
    if (!mesh.vertices.empty()) {
        Vec3 hi { -1.0e30f };
        header.lo = Vec3 { 1.0e30f };
        for (const render::MeshVertex& v : mesh.vertices) {
            header.lo = glm::min(header.lo, v.position);
            hi = glm::max(hi, v.position);
        }
        header.size = glm::max(hi - header.lo, Vec3 { 1.0e-3f });
    }
    vector<PackedStone> packed(mesh.vertices.size());
    for (size_t i = 0; i < packed.size(); ++i) {
        const render::MeshVertex& v = mesh.vertices[i];
        const Vec3 at = (v.position - header.lo) / header.size;
        for (i32 a = 0; a < 3; ++a) {
            packed[i].position[a] =
                static_cast<u16>(glm::clamp(at[a], 0.0f, 1.0f) * 65535.0f + 0.5f);
            packed[i].normal[a] = static_cast<i8>(
                std::lround(glm::clamp(v.normal[a], -1.0f, 1.0f) * 127.0f));
        }
        packed[i].grey = static_cast<u8>(
            glm::clamp(v.color.x, 0.0f, 1.0f) * 255.0f + 0.5f);
    }
    vector<u8> bytes(sizeof(PackedHeader) +
                     meshopt_encodeVertexBufferBound(packed.size(),
                                                     sizeof(PackedStone)) +
                     meshopt_encodeIndexBufferBound(mesh.indices.size(),
                                                    packed.size()));
    u8* at = bytes.data() + sizeof(PackedHeader);
    const u8* end = bytes.data() + bytes.size();
    if (!packed.empty()) {
        header.vertexBytes = static_cast<u32>(meshopt_encodeVertexBuffer(
            at, static_cast<size_t>(end - at), packed.data(), packed.size(),
            sizeof(PackedStone)));
        at += header.vertexBytes;
        header.indexBytes = static_cast<u32>(meshopt_encodeIndexBuffer(
            at, static_cast<size_t>(end - at), mesh.indices.data(),
            mesh.indices.size()));
        at += header.indexBytes;
    }
    std::memcpy(bytes.data(), &header, sizeof(header));
    bytes.resize(static_cast<size_t>(at - bytes.data()));
    return bytes;
}

bool unpackStone(const vector<u8>& bytes, render::MeshData& mesh) {
    constexpr u32 kMost = 1u << 24;
    mesh = {};
    PackedHeader header;
    if (bytes.size() < sizeof(header)) {
        return false;
    }
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.vertices > kMost || header.indices > kMost ||
        header.indices % 3 != 0 ||
        sizeof(header) + size_t { header.vertexBytes } + header.indexBytes !=
            bytes.size()) {
        return false;
    }
    if (header.vertices == 0) {
        return header.indices == 0;
    }
    vector<PackedStone> packed(header.vertices);
    vector<u32> indices(header.indices);
    const u8* at = bytes.data() + sizeof(header);
    if (meshopt_decodeVertexBuffer(packed.data(), packed.size(),
                                   sizeof(PackedStone), at,
                                   header.vertexBytes) != 0 ||
        meshopt_decodeIndexBuffer(indices.data(), indices.size(), sizeof(u32),
                                  at + header.vertexBytes,
                                  header.indexBytes) != 0) {
        return false;
    }
    for (const u32 index : indices) {
        if (index >= header.vertices) {
            return false;
        }
    }
    mesh.vertices.resize(packed.size());
    for (size_t i = 0; i < packed.size(); ++i) {
        const PackedStone& from = packed[i];
        render::MeshVertex& v = mesh.vertices[i];
        v.position = header.lo + header.size *
                                     Vec3 { from.position[0], from.position[1],
                                            from.position[2] } /
                                     65535.0f;
        v.normal = glm::normalize(
            Vec3 { from.normal[0], from.normal[1], from.normal[2] } +
            Vec3 { 0.0f, 1.0e-4f, 0.0f });
        v.uv = { 0.0f, 0.0f };
        v.color = Vec3 { static_cast<f32>(from.grey) / 255.0f };
    }
    mesh.indices = std::move(indices);
    return true;
}

} // namespace assets
