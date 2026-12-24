#include "engine/assets/VertexAo.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

namespace assets {

namespace {

// Möller–Trumbore, front+back faces (an occluder occludes either way).
bool rayTriangle(const Vec3& origin, const Vec3& direction, const Vec3& a,
                 const Vec3& b, const Vec3& c, f32& t) {
    const Vec3 e1 = b - a;
    const Vec3 e2 = c - a;
    const Vec3 p = glm::cross(direction, e2);
    const f32 det = glm::dot(e1, p);
    if (std::abs(det) < 1e-7f) {
        return false;
    }
    const f32 inv = 1.0f / det;
    const Vec3 s = origin - a;
    const f32 u = glm::dot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) {
        return false;
    }
    const Vec3 q = glm::cross(s, e1);
    const f32 v = glm::dot(direction, q) * inv;
    if (v < 0.0f || u + v > 1.0f) {
        return false;
    }
    t = glm::dot(e2, q) * inv;
    return t > 1e-4f;
}

// The mesh's triangles in a box hierarchy (median split of the longest
// axis). It only skips triangles a ray cannot reach: the nearest hit is the
// one a walk over every triangle finds, to the bit — the cached bakes of
// before stay valid.
class TriangleTree {
public:
    explicit TriangleTree(const render::MeshData& mesh) {
        triangles_.reserve(mesh.indices.size() / 3);
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const Triangle tri { mesh.vertices[mesh.indices[i]].position,
                                 mesh.vertices[mesh.indices[i + 1]].position,
                                 mesh.vertices[mesh.indices[i + 2]].position };
            // A leaf card is a point until the vertex shader opens it: it
            // has no surface to hit.
            if (tri.a != tri.b && tri.a != tri.c) {
                triangles_.push_back(tri);
            }
        }
        if (!triangles_.empty()) {
            nodes_.reserve(triangles_.size());
            build(0, static_cast<u32>(triangles_.size()));
        }
    }

    // The nearest hit under `reach`; `reach` itself when nothing is hit.
    f32 nearest(const Vec3& origin, const Vec3& direction, f32 reach) const {
        if (nodes_.empty()) {
            return reach;
        }
        const auto inverse = [](f32 d) {
            constexpr f32 kTiny = 1.0e-12f;
            return 1.0f / (std::abs(d) < kTiny ? std::copysign(kTiny, d) : d);
        };
        const Vec3 inv { inverse(direction.x), inverse(direction.y),
                         inverse(direction.z) };
        u32 stack[64]; // the median split keeps the depth at log2(triangles)
        u32 depth = 0;
        stack[depth++] = 0;
        while (depth > 0) {
            const Node& node = nodes_[stack[--depth]];
            const Vec3 t0 = (node.lo - origin) * inv;
            const Vec3 t1 = (node.hi - origin) * inv;
            const Vec3 enter = glm::min(t0, t1);
            const Vec3 leave = glm::max(t0, t1);
            const f32 first =
                glm::max(glm::max(enter.x, enter.y), glm::max(enter.z, 0.0f));
            const f32 last =
                glm::min(glm::min(leave.x, leave.y), glm::min(leave.z, reach));
            if (first > last) {
                continue;
            }
            if (node.count == 0) {
                stack[depth++] = node.first;     // the right child
                stack[depth++] = node.first - node.leftSize; // the left one
                continue;
            }
            for (u32 i = node.first; i < node.first + node.count; ++i) {
                const Triangle& tri = triangles_[i];
                f32 t = 0.0f;
                if (rayTriangle(origin, direction, tri.a, tri.b, tri.c, t) &&
                    t < reach) {
                    reach = t;
                }
            }
        }
        return reach;
    }

private:
    struct Triangle {
        Vec3 a, b, c;
        Vec3 centre() const { return a + b + c; }
    };
    struct Node {
        Vec3 lo, hi;
        u32 first { 0 };    // leaf: its triangles; else the right child
        u32 count { 0 };    // 0 = an inner node
        u32 leftSize { 0 }; // inner: nodes between the left child and `first`
    };

    u32 build(u32 first, u32 count) {
        const u32 index = static_cast<u32>(nodes_.size());
        nodes_.push_back({});
        Vec3 lo { 1.0e30f };
        Vec3 hi { -1.0e30f };
        Vec3 centreLo { 1.0e30f };
        Vec3 centreHi { -1.0e30f };
        for (u32 i = first; i < first + count; ++i) {
            const Triangle& tri = triangles_[i];
            lo = glm::min(lo, glm::min(tri.a, glm::min(tri.b, tri.c)));
            hi = glm::max(hi, glm::max(tri.a, glm::max(tri.b, tri.c)));
            centreLo = glm::min(centreLo, tri.centre());
            centreHi = glm::max(centreHi, tri.centre());
        }
        // Wider than the triangles by more than the rounding of the test:
        // a box may never hide a hit.
        const Vec3 margin = (hi - lo) * 1.0e-4f + Vec3 { 1.0e-3f };
        nodes_[index].lo = lo - margin;
        nodes_[index].hi = hi + margin;
        constexpr u32 kLeaf = 4;
        if (count <= kLeaf) {
            nodes_[index].first = first;
            nodes_[index].count = count;
            return index;
        }
        const Vec3 span = centreHi - centreLo;
        const i32 axis = span.x >= span.y && span.x >= span.z ? 0
                         : span.y >= span.z                   ? 1
                                                              : 2;
        const u32 half = count / 2;
        const auto begin = triangles_.begin() + first;
        std::nth_element(begin, begin + half, begin + count,
                         [axis](const Triangle& a, const Triangle& b) {
                             return a.centre()[axis] < b.centre()[axis];
                         });
        const u32 left = build(first, half);
        const u32 right = build(first + half, count - half);
        nodes_[index].first = right;
        nodes_[index].leftSize = right - left;
        return index;
    }

    vector<Triangle> triangles_;
    vector<Node> nodes_;
};

} // namespace

void bakeVertexAo(render::MeshData& mesh, f32 strength, u32 rayCount,
                  f32 maxDistance) {
    if (strength <= 0.0f || rayCount == 0 || mesh.indices.size() < 3) {
        return;
    }
    applyVertexOcclusion(
        mesh, computeVertexOcclusion(mesh, rayCount, maxDistance), strength);
}

vector<f32> computeVertexOcclusion(const render::MeshData& mesh,
                                   u32 rayCount, f32 maxDistance) {
    vector<f32> result;
    result.reserve(mesh.vertices.size());
    if (rayCount == 0 || mesh.indices.size() < 3) {
        result.assign(mesh.vertices.size(), 0.0f);
        return result;
    }
    const TriangleTree tree { mesh };
    const f32 goldenAngle = 2.3999632f;
    for (const render::MeshVertex& vertex : mesh.vertices) {
        const Vec3 normal = glm::normalize(vertex.normal);
        const Vec3 helper = std::abs(normal.y) < 0.9f
                                ? Vec3 { 0.0f, 1.0f, 0.0f }
                                : Vec3 { 1.0f, 0.0f, 0.0f };
        const Vec3 tangent = glm::normalize(glm::cross(helper, normal));
        const Vec3 bitangent = glm::cross(normal, tangent);
        // Nudge off the surface so the vertex's own faces don't self-hit.
        const Vec3 origin = vertex.position + normal * 0.01f;

        f32 occlusion = 0.0f;
        for (u32 i = 0; i < rayCount; ++i) {
            // Golden-spiral hemisphere (deterministic — the bake must be
            // stable across runs and machines, §8 spirit).
            const f32 z = (static_cast<f32>(i) + 0.5f) /
                          static_cast<f32>(rayCount);
            const f32 r = std::sqrt(std::max(0.0f, 1.0f - z * z));
            const f32 angle = goldenAngle * static_cast<f32>(i);
            const Vec3 direction = tangent * (r * std::cos(angle)) +
                                   bitangent * (r * std::sin(angle)) +
                                   normal * z;
            // Nearest self-hit within reach: close = dark.
            const f32 nearest = tree.nearest(origin, direction, maxDistance);
            if (nearest < maxDistance) {
                occlusion += 1.0f - nearest / maxDistance;
            }
        }
        result.push_back(occlusion / static_cast<f32>(rayCount));
    }
    return result;
}

void applyVertexOcclusion(render::MeshData& mesh,
                          const vector<f32>& occlusion, f32 strength) {
    if (strength <= 0.0f || occlusion.size() != mesh.vertices.size()) {
        return;
    }
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const f32 ao =
            glm::clamp(1.0f - strength * occlusion[i], 0.0f, 1.0f);
        mesh.vertices[i].color *= ao;
    }
}

} // namespace assets
