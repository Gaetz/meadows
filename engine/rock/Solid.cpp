#include "engine/rock/Solid.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/DetMath.hpp"
#include "engine/core/Math.hpp"

namespace rock::solid {

Solid makeBox(const Vec3& lo, const Vec3& hi) {
    Solid box;
    const auto face = [&](FaceKind kind, const Vec3& normal, const Vec3& a,
                          const Vec3& b, const Vec3& c, const Vec3& d) {
        box.faces.push_back({ { a, b, c, d }, normal, kind });
    };
    face(FaceKind::Side, { 1.0f, 0.0f, 0.0f }, { hi.x, lo.y, lo.z },
         { hi.x, hi.y, lo.z }, { hi.x, hi.y, hi.z }, { hi.x, lo.y, hi.z });
    face(FaceKind::Side, { -1.0f, 0.0f, 0.0f }, { lo.x, lo.y, lo.z },
         { lo.x, lo.y, hi.z }, { lo.x, hi.y, hi.z }, { lo.x, hi.y, lo.z });
    face(FaceKind::Top, { 0.0f, 1.0f, 0.0f }, { lo.x, hi.y, lo.z },
         { lo.x, hi.y, hi.z }, { hi.x, hi.y, hi.z }, { hi.x, hi.y, lo.z });
    face(FaceKind::Bottom, { 0.0f, -1.0f, 0.0f }, { lo.x, lo.y, lo.z },
         { hi.x, lo.y, lo.z }, { hi.x, lo.y, hi.z }, { lo.x, lo.y, hi.z });
    face(FaceKind::Side, { 0.0f, 0.0f, 1.0f }, { lo.x, lo.y, hi.z },
         { hi.x, lo.y, hi.z }, { hi.x, hi.y, hi.z }, { lo.x, hi.y, hi.z });
    face(FaceKind::Side, { 0.0f, 0.0f, -1.0f }, { lo.x, lo.y, lo.z },
         { lo.x, hi.y, lo.z }, { hi.x, hi.y, lo.z }, { hi.x, lo.y, lo.z });
    return box;
}

bool samePoint(const Vec3& a, const Vec3& b) {
    return std::abs(a.x - b.x) < kWeld && std::abs(a.y - b.y) < kWeld &&
           std::abs(a.z - b.z) < kWeld;
}

namespace {

void dropRepeats(vector<Vec3>& ring) {
    vector<Vec3> kept;
    kept.reserve(ring.size());
    for (const Vec3& p : ring) {
        if (kept.empty() || !samePoint(kept.back(), p)) {
            kept.push_back(p);
        }
    }
    while (kept.size() > 1 && samePoint(kept.front(), kept.back())) {
        kept.pop_back();
    }
    ring = std::move(kept);
}

} // namespace

void clip(Solid& solid, const Plane& plane, FaceKind capKind, bool cap) {
    vector<Vec3> rim;
    vector<Face> kept;
    kept.reserve(solid.faces.size() + 1);
    bool cut = false;
    vector<f32> dist;
    for (Face& face : solid.faces) {
        const size_t count = face.ring.size();
        dist.resize(count);
        bool anyOut = false;
        bool anyIn = false;
        for (size_t i = 0; i < count; ++i) {
            dist[i] = glm::dot(plane.n, face.ring[i]) - plane.d;
            anyOut |= dist[i] > kPlaneEps;
            anyIn |= dist[i] < -kPlaneEps;
        }
        if (!anyOut) {
            kept.push_back(std::move(face));
            continue;
        }
        cut = true;
        if (!anyIn) {
            continue; // the whole face is beyond the plane
        }
        vector<Vec3> ring;
        ring.reserve(count + 2);
        for (size_t i = 0; i < count; ++i) {
            const size_t j = (i + 1) % count;
            const bool inA = dist[i] <= kPlaneEps;
            const bool inB = dist[j] <= kPlaneEps;
            if (inA) {
                ring.push_back(face.ring[i]);
            }
            if (inA != inB) {
                // From the inside end to the outside one, whichever way
                // the ring runs: the two faces that share this edge then
                // compute the same point, bit for bit.
                const size_t in = inA ? i : j;
                const size_t out = inA ? j : i;
                const f32 t = dist[in] / (dist[in] - dist[out]);
                const Vec3 p =
                    face.ring[in] + (face.ring[out] - face.ring[in]) * t;
                ring.push_back(p);
                rim.push_back(p);
            }
        }
        dropRepeats(ring);
        if (ring.size() >= 3) {
            face.ring = std::move(ring);
            kept.push_back(std::move(face));
        }
    }
    solid.faces = std::move(kept);
    if (!cut || !cap) {
        return;
    }
    // The cap: the cut points in order round the plane's normal.
    vector<Vec3> points;
    for (const Vec3& p : rim) {
        const bool known =
            std::any_of(points.begin(), points.end(),
                        [&](const Vec3& q) { return samePoint(p, q); });
        if (!known) {
            points.push_back(p);
        }
    }
    if (points.size() < 3) {
        return;
    }
    Vec3 centre { 0.0f };
    for (const Vec3& p : points) {
        centre += p;
    }
    centre /= static_cast<f32>(points.size());
    const Vec3 axis = std::abs(plane.n.y) < 0.9f ? Vec3 { 0.0f, 1.0f, 0.0f }
                                                 : Vec3 { 1.0f, 0.0f, 0.0f };
    const Vec3 e1 = glm::normalize(glm::cross(plane.n, axis));
    const Vec3 e2 = glm::cross(plane.n, e1);
    struct Turned {
        f32 angle;
        u32 index;
    };
    vector<Turned> order;
    order.reserve(points.size());
    for (u32 i = 0; i < points.size(); ++i) {
        const Vec3 r = points[i] - centre;
        order.push_back({ dmath::atan2(glm::dot(r, e2), glm::dot(r, e1)), i });
    }
    // det-ok: the angle, then the index — a total order
    std::sort(order.begin(), order.end(),
              [](const Turned& a, const Turned& b) {
                  return a.angle != b.angle ? a.angle < b.angle
                                            : a.index < b.index;
              });
    Face capFace { {}, plane.n, capKind };
    capFace.ring.reserve(order.size());
    for (const Turned& t : order) {
        capFace.ring.push_back(points[t.index]);
    }
    solid.faces.push_back(std::move(capFace));
}

void bevelEdges(Solid& solid, const Vec3& toward, const Vec3& up, f32 arete,
                f32 crown) {
    constexpr f32 kTurnedUp = 0.7f;
    const auto shown = [&](const Face& face) {
        return face.kind != FaceKind::Bottom && face.kind != FaceKind::Bevel &&
               glm::dot(face.normal, toward) > -0.3f;
    };
    // Every edge is found before the first cut: a cut moves the ends of
    // the edges next to it.
    vector<Plane> cuts;
    vector<Vec3> shared;
    for (size_t i = 0; i < solid.faces.size(); ++i) {
        const Face& a = solid.faces[i];
        if (!shown(a)) {
            continue;
        }
        for (size_t j = i + 1; j < solid.faces.size(); ++j) {
            const Face& b = solid.faces[j];
            const f32 cosine = glm::dot(a.normal, b.normal);
            if (!shown(b) || cosine > kSmoothCos || cosine < -0.6f) {
                continue;
            }
            shared.clear();
            for (const Vec3& p : a.ring) {
                const bool both =
                    std::any_of(b.ring.begin(), b.ring.end(),
                                [&](const Vec3& q) { return samePoint(p, q); });
                if (both) {
                    shared.push_back(p);
                }
            }
            if (shared.size() < 2) {
                continue;
            }
            f32 longest = 0.0f;
            Vec3 end = shared[0];
            for (const Vec3& p : shared) {
                const f32 length = glm::distance(shared[0], p);
                if (length > longest) {
                    longest = length;
                    end = p;
                }
            }
            const bool runsUp =
                std::abs(glm::dot(end - shared[0], up)) >= 0.7f * longest;
            const bool crowns = (glm::dot(a.normal, up) > kTurnedUp) !=
                                (glm::dot(b.normal, up) > kTurnedUp);
            const f32 depth = runsUp ? arete : crowns ? crown : 0.0f;
            if (depth <= kWeld || longest < 4.0f * depth) {
                continue;
            }
            const Vec3 n = glm::normalize(a.normal + b.normal);
            cuts.push_back({ n, glm::dot(n, shared[0]) - depth });
        }
    }
    for (const Plane& cut : cuts) {
        clip(solid, cut, FaceKind::Bevel, true);
    }
}

bool isClosedEnough(const Solid& solid) { return solid.faces.size() >= 4; }

void weldSolid(Solid& solid) {
    vector<Vec3> known;
    vector<size_t> group; // per known point: the lowest index of its chain
    for (const Face& face : solid.faces) {
        for (const Vec3& p : face.ring) {
            size_t lowest = known.size();
            for (size_t i = 0; i < known.size(); ++i) {
                if (samePoint(p, known[i])) {
                    lowest = glm::min(lowest, group[i]);
                }
            }
            // Every chain the new point touches becomes the lowest one.
            for (size_t i = 0; i < known.size(); ++i) {
                if (samePoint(p, known[i]) && group[i] != lowest) {
                    const size_t old = group[i];
                    std::replace(group.begin(), group.end(), old, lowest);
                }
            }
            known.push_back(p);
            group.push_back(lowest);
        }
    }
    size_t at = 0;
    for (Face& face : solid.faces) {
        for (Vec3& p : face.ring) {
            p = known[group[at++]];
        }
        dropRepeats(face.ring);
    }
    std::erase_if(solid.faces,
                  [](const Face& face) { return face.ring.size() < 3; });

    vector<Vec3> points;
    for (size_t i = 0; i < known.size(); ++i) {
        if (group[i] == i) {
            points.push_back(known[i]);
        }
    }
    struct Between {
        f32 along;
        Vec3 point;
    };
    for (Face& face : solid.faces) {
        vector<Vec3> ring;
        ring.reserve(face.ring.size());
        for (size_t i = 0; i < face.ring.size(); ++i) {
            const Vec3& from = face.ring[i];
            const Vec3& to = face.ring[(i + 1) % face.ring.size()];
            ring.push_back(from);
            const Vec3 edge = to - from;
            const f32 length2 = glm::dot(edge, edge);
            vector<Between> inside;
            for (const Vec3& q : points) {
                if (samePoint(q, from) || samePoint(q, to)) {
                    continue;
                }
                const f32 along = glm::dot(q - from, edge) / length2;
                if (along > 0.0f && along < 1.0f &&
                    samePoint(q, from + edge * along)) {
                    inside.push_back({ along, q });
                }
            }
            // det-ok: chained points are one point, so `along` is unique
            std::sort(inside.begin(), inside.end(),
                      [](const Between& a, const Between& b) {
                          return a.along < b.along;
                      });
            for (const Between& b : inside) {
                ring.push_back(b.point);
            }
        }
        face.ring = std::move(ring);
    }
}

namespace {

f32 areaOf(const Face& face) {
    Vec3 sum { 0.0f };
    for (size_t i = 1; i + 1 < face.ring.size(); ++i) {
        sum += glm::cross(face.ring[i] - face.ring[0],
                          face.ring[i + 1] - face.ring[0]);
    }
    return 0.5f * glm::length(sum);
}

} // namespace

void appendSolid(render::MeshData& mesh, const Solid& solid, f32 cosDip,
                 f32 sinDip) {
    vector<f32> areas;
    areas.reserve(solid.faces.size());
    for (const Face& face : solid.faces) {
        areas.push_back(areaOf(face));
    }
    // Bed space to the local frame: a turn of the dip about the strike.
    const auto toLocal = [&](const Vec3& v) {
        return Vec3 { v.x, v.y * cosDip - v.z * sinDip,
                      v.y * sinDip + v.z * cosDip };
    };
    for (size_t f = 0; f < solid.faces.size(); ++f) {
        const Face& face = solid.faces[f];
        if (face.ring.size() < 3 || areas[f] <= 0.0f) {
            continue;
        }
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (const Vec3& p : face.ring) {
            // The shading normal: this face's, pulled toward the
            // neighbours that meet it at a shallow angle here (by area,
            // so a small chamfer leans on the large face, not the
            // reverse).
            // A bevel carries the normals of the faces it joins, so the
            // edge shades round with the large faces left flat.
            const bool bevel = face.kind == FaceKind::Bevel;
            Vec3 normal { 0.0f };
            for (size_t g = 0; g < solid.faces.size(); ++g) {
                const Face& other = solid.faces[g];
                if (other.kind == FaceKind::Bevel ||
                    glm::dot(other.normal, face.normal) <
                        (bevel ? 0.35f : kSmoothCos)) {
                    continue;
                }
                const bool meets =
                    std::any_of(other.ring.begin(), other.ring.end(),
                                [&](const Vec3& q) { return samePoint(p, q); });
                if (meets) {
                    normal += other.normal * areas[g];
                }
            }
            if (glm::dot(normal, normal) < 1.0e-12f) {
                normal = face.normal;
            }
            render::MeshVertex vertex;
            vertex.position = toLocal(p);
            vertex.normal = glm::normalize(toLocal(normal));
            vertex.uv = { 0.0f, 0.0f };
            vertex.color =
                solid.bare ? Vec3 { 1.0f, 1.0f, kBareBlue } *
                                 (solid.tint / (0.886f + 0.114f * kBareBlue))
                           : Vec3 { solid.tint };
            mesh.vertices.push_back(vertex);
        }
        for (u32 i = 1; i + 1 < face.ring.size(); ++i) {
            mesh.indices.push_back(base);
            mesh.indices.push_back(base + i);
            mesh.indices.push_back(base + i + 1);
        }
    }
}

} // namespace rock::solid
