#include "engine/building/Building.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include "engine/core/Hash.hpp"
#include "engine/terrain/Noise.hpp"

namespace building {

namespace {

namespace noise = render::noise;

constexpr f32 kPi = 3.14159265358979f;
// The mesh is cut fine enough for the ageing fields to read as curves.
constexpr f32 kGridStep = 0.55f;
constexpr Vec3 kUp { 0.0f, 1.0f, 0.0f };

// [cpp-tuning] Flat base colours; the materials replace them (BATI B1).
constexpr Vec3 kStone { 0.30f, 0.285f, 0.25f };
constexpr Vec3 kRoofTile { 0.20f, 0.105f, 0.075f };
constexpr Vec3 kWood { 0.13f, 0.09f, 0.055f };
constexpr Vec3 kPane { 0.015f, 0.018f, 0.025f };

// What a vertex belongs to: the ageing layer treats each differently.
enum class Part : u8 { WallOuter, WallInner, Masonry, Roof, Timber };

// A mesh under construction: the vertices keep their part and a small
// payload (a wall's index, a roof point's place on its slope) until the
// ageing layer has run.
struct Builder {
    render::MeshData mesh;
    vector<Part> part;
    vector<Vec2> aux;

    u32 add(const Vec3& position, const Vec3& color, Part p,
            Vec2 payload = Vec2 { 0.0f }) {
        mesh.vertices.push_back({ position, kUp, Vec2 { 0.0f }, color });
        part.push_back(p);
        aux.push_back(payload);
        return static_cast<u32>(mesh.vertices.size() - 1);
    }

    // One quad as two triangles, wound so its face looks along `facing`.
    void quad(u32 a, u32 b, u32 c, u32 d, const Vec3& facing) {
        const Vec3& pa = mesh.vertices[a].position;
        const Vec3 n = glm::cross(mesh.vertices[b].position - pa,
                                  mesh.vertices[d].position - pa);
        if (glm::dot(n, facing) < 0.0f) {
            std::swap(b, d);
        }
        mesh.indices.insert(mesh.indices.end(), { a, b, c, a, c, d });
    }
};

f32 hash01(u32 seed, u32 salt) {
    return static_cast<f32>(core::hashU32(seed ^ (salt * 0x9e3779b9u)) &
                            0xffffffu) /
           static_cast<f32>(0x1000000);
}

f32 signedHash(u32 seed, u32 salt) { return hash01(seed, salt) * 2.0f - 1.0f; }

// Sorted marks with every gap cut to at most `maxStep`.
vector<f32> gridLines(vector<f32> marks, f32 maxStep) {
    std::sort(marks.begin(), marks.end());
    vector<f32> lines;
    for (const f32 mark : marks) {
        if (lines.empty()) {
            lines.push_back(mark);
            continue;
        }
        const f32 gap = mark - lines.back();
        if (gap < 1.0e-3f) {
            continue;
        }
        const f32 from = lines.back();
        const u32 cuts = static_cast<u32>(std::ceil(gap / maxStep));
        for (u32 k = 1; k <= cuts; ++k) {
            lines.push_back(from + gap * static_cast<f32>(k) /
                                       static_cast<f32>(cuts));
        }
    }
    return lines;
}

struct Opening {
    f32 s0, s1; // along the wall, on its outer face
    f32 y0, y1;
    bool door { false };
};

struct Wall {
    Vec3 origin;  // middle of the wall's axis, on the ground
    Vec3 tangent; // along the wall
    Vec3 outward;
    f32 axisLength { 0.0f };
    bool gable { false };
    vector<Opening> openings;
};

// An opening as the ageing layer sees it: a place to twist.
struct OpeningField {
    Vec3 pivot; // on the wall's axis plane
    Vec3 tangent;
    Vec3 outward;
    f32 halfWidth { 0.0f };
    f32 bottom { 0.0f }; // relative to the pivot
    f32 top { 0.0f };
    f32 angle { 0.0f };
    f32 sag { 0.0f };
};

// Everything the generator derives once from the parameters.
struct Frame {
    BuildingParams params;
    f32 halfSpan { 0.0f };  // outer wall face to the ridge line, horizontal
    f32 tanPitch { 0.0f };
    f32 cosPitch { 1.0f };
    f32 sinPitch { 0.0f };
    f32 ridgeHeight { 0.0f }; // underside of the roof at the ridge
    vector<Wall> walls;
    vector<OpeningField> openingFields;
    // The ageing draws, fixed per building.
    f32 wallBelly[4] {};
    f32 panDepth { 0.0f };
    f32 sagCentre { 0.0f };
    f32 leanX { 0.0f };
    f32 leanZ { 0.0f };

    // The roof's underside over a point across the house.
    f32 roofUnderside(f32 z) const {
        return params.wallHeight + (halfSpan - std::abs(z)) * tanPitch;
    }
};

Vec3 stoneColor(const Frame& frame, const Vec3& p) {
    const f32 mottle =
        noise::fbm3(frame.params.seed ^ 0x51a7e001u, p, 0.9f, 2, 2.0f, 0.5f);
    // Damp foot, sheltered and darker under the eaves.
    const f32 foot = 1.0f - 0.22f * (1.0f - glm::smoothstep(0.0f, 0.9f, p.y));
    return kStone * (0.86f + 0.28f * mottle) * foot;
}

Vec3 woodColor(const Frame& frame, const Vec3& p) {
    return kWood *
           (0.8f + 0.4f * noise::fbm3(frame.params.seed ^ 0x51a7e002u, p, 1.7f,
                                      2, 2.0f, 0.5f));
}

// A wall as two faces cut on one grid, the openings left out, with the
// reveals through its thickness and its top.
void buildWall(Builder& out, const Frame& frame, u32 wallIndex) {
    const Wall& wall = frame.walls[wallIndex];
    const f32 thickness = frame.params.wallThickness;
    const f32 eave = frame.params.wallHeight;
    const f32 outerHalf = (wall.axisLength + thickness) * 0.5f;
    // The inner face is shorter: the same grid, drawn in.
    const f32 inward = (wall.axisLength - thickness) /
                       (wall.axisLength + thickness);

    vector<f32> sMarks { -outerHalf, outerHalf };
    vector<f32> yMarks { 0.0f, eave };
    for (const Opening& o : wall.openings) {
        sMarks.insert(sMarks.end(), { o.s0, o.s1 });
        yMarks.insert(yMarks.end(), { o.y0, o.y1 });
    }
    if (wall.gable) {
        sMarks.push_back(0.0f); // the peak
    }
    const vector<f32> sLines = gridLines(sMarks, kGridStep);
    const vector<f32> yLines = gridLines(yMarks, kGridStep);
    const u32 gableRows =
        wall.gable ? static_cast<u32>(std::ceil(
                         (frame.ridgeHeight - eave) / kGridStep))
                   : 0u;
    const u32 columns = static_cast<u32>(sLines.size());
    const u32 squareRows = static_cast<u32>(yLines.size());
    const u32 rows = squareRows + gableRows;

    const auto heightAt = [&](u32 row, f32 s) {
        if (row < squareRows) {
            return yLines[row];
        }
        // A gable's rows fan up to the roof's underside.
        const f32 f = static_cast<f32>(row - squareRows + 1) /
                      static_cast<f32>(gableRows);
        return eave + f * (frame.roofUnderside(s) - 0.02f - eave);
    };
    const auto place = [&](f32 s, f32 y, bool outer) {
        return wall.origin + wall.tangent * (outer ? s : s * inward) +
               wall.outward * (outer ? thickness * 0.5f : -thickness * 0.5f) +
               kUp * y;
    };
    const Vec2 payload { static_cast<f32>(wallIndex), 0.0f };

    vector<u32> outer(static_cast<size_t>(columns) * rows);
    vector<u32> inner(outer.size());
    for (u32 row = 0; row < rows; ++row) {
        for (u32 col = 0; col < columns; ++col) {
            const f32 s = sLines[col];
            const f32 y = heightAt(row, s);
            const Vec3 po = place(s, y, true);
            const Vec3 pi = place(s, y, false);
            const size_t at = static_cast<size_t>(row) * columns + col;
            outer[at] = out.add(po, stoneColor(frame, po), Part::WallOuter,
                                payload);
            inner[at] = out.add(pi, stoneColor(frame, pi) * 0.8f,
                                Part::WallInner, payload);
        }
    }
    const auto open = [&](u32 col, u32 row) {
        if (row + 1 >= squareRows) {
            return false; // gable cells are never pierced
        }
        const f32 sc = (sLines[col] + sLines[col + 1]) * 0.5f;
        const f32 yc = (yLines[row] + yLines[row + 1]) * 0.5f;
        for (const Opening& o : wall.openings) {
            if (sc > o.s0 && sc < o.s1 && yc > o.y0 && yc < o.y1) {
                return true;
            }
        }
        return false;
    };
    const auto index = [&](const vector<u32>& grid, u32 col, u32 row) {
        return grid[static_cast<size_t>(row) * columns + col];
    };
    // A strip through the thickness along one grid edge: its own
    // vertices, so the edge stays sharp.
    const auto through = [&](u32 colA, u32 rowA, u32 colB, u32 rowB,
                             const Vec3& facing) {
        const auto copy = [&](u32 source) {
            const render::MeshVertex& v = out.mesh.vertices[source];
            return out.add(v.position, v.color * 0.85f, Part::Masonry);
        };
        out.quad(copy(index(outer, colA, rowA)), copy(index(outer, colB, rowB)),
                 copy(index(inner, colB, rowB)), copy(index(inner, colA, rowA)),
                 facing);
    };

    for (u32 row = 0; row + 1 < rows; ++row) {
        for (u32 col = 0; col + 1 < columns; ++col) {
            if (open(col, row)) {
                // The reveals: every side shared with standing masonry.
                if (col > 0 && !open(col - 1, row)) {
                    through(col, row, col, row + 1, wall.tangent);
                }
                if (col + 2 < columns && !open(col + 1, row)) {
                    through(col + 1, row, col + 1, row + 1, -wall.tangent);
                }
                if (row > 0 && !open(col, row - 1)) {
                    through(col, row, col + 1, row, kUp);
                }
                if (!open(col, row + 1)) {
                    through(col, row + 1, col + 1, row + 1, -kUp);
                }
                continue;
            }
            out.quad(index(outer, col, row), index(outer, col + 1, row),
                     index(outer, col + 1, row + 1), index(outer, col, row + 1),
                     wall.outward);
            out.quad(index(inner, col, row), index(inner, col + 1, row),
                     index(inner, col + 1, row + 1), index(inner, col, row + 1),
                     -wall.outward);
        }
    }
    for (u32 col = 0; col + 1 < columns; ++col) {
        through(col, rows - 1, col + 1, rows - 1, kUp);
    }
}

// One slope of the roof as a slab: its underside lies on the plane the
// walls' tops reach, its top a thickness above.
struct SlopeRidge {
    vector<u32> top; // the top surface's ridge row, along x
};

SlopeRidge buildSlope(Builder& out, const Frame& frame, f32 side) {
    constexpr f32 kThickness = 0.16f;
    const BuildingParams& p = frame.params;
    const f32 halfLength =
        p.length * 0.5f + p.wallThickness * 0.5f + p.roofOverhang;
    const f32 reach = frame.halfSpan + p.roofOverhang; // horizontal, eave edge
    const vector<f32> xLines = gridLines({ -halfLength, halfLength }, kGridStep);
    const f32 slopeLength = reach / frame.cosPitch;
    const u32 vCount =
        static_cast<u32>(std::ceil(slopeLength / kGridStep)) + 1;
    const Vec3 normal { 0.0f, frame.cosPitch, side * frame.sinPitch };
    const u32 columns = static_cast<u32>(xLines.size());

    vector<u32> top(static_cast<size_t>(columns) * vCount);
    vector<u32> bottom(top.size());
    for (u32 row = 0; row < vCount; ++row) {
        const f32 v = static_cast<f32>(row) / static_cast<f32>(vCount - 1);
        const f32 z = side * reach * (1.0f - v);
        const f32 y = frame.roofUnderside(z);
        for (u32 col = 0; col < columns; ++col) {
            const Vec3 under { xLines[col], y, z };
            const Vec2 payload { xLines[col] / halfLength, v };
            const f32 shade =
                0.82f + 0.36f * noise::fbm3(p.seed ^ 0x51a7e003u, under, 1.1f, 2,
                                            2.0f, 0.5f);
            const size_t at = static_cast<size_t>(row) * columns + col;
            top[at] = out.add(under + normal * kThickness, kRoofTile * shade,
                              Part::Roof, payload);
            bottom[at] = out.add(under, kWood * 0.7f, Part::Roof, payload);
        }
    }
    const auto index = [&](const vector<u32>& grid, u32 col, u32 row) {
        return grid[static_cast<size_t>(row) * columns + col];
    };
    for (u32 row = 0; row + 1 < vCount; ++row) {
        for (u32 col = 0; col + 1 < columns; ++col) {
            out.quad(index(top, col, row), index(top, col + 1, row),
                     index(top, col + 1, row + 1), index(top, col, row + 1),
                     normal);
            out.quad(index(bottom, col, row), index(bottom, col + 1, row),
                     index(bottom, col + 1, row + 1),
                     index(bottom, col, row + 1), -normal);
        }
    }
    // The slab's edges: sharp, on their own vertices.
    const auto edge = [&](u32 colA, u32 rowA, u32 colB, u32 rowB,
                          const Vec3& facing) {
        const auto copy = [&](u32 source, f32 shade) {
            return out.add(out.mesh.vertices[source].position,
                           kRoofTile * shade, Part::Roof, out.aux[source]);
        };
        out.quad(copy(index(top, colA, rowA), 0.7f),
                 copy(index(top, colB, rowB), 0.7f),
                 copy(index(bottom, colB, rowB), 0.55f),
                 copy(index(bottom, colA, rowA), 0.55f), facing);
    };
    for (u32 col = 0; col + 1 < columns; ++col) {
        edge(col, 0, col + 1, 0, Vec3 { 0.0f, 0.0f, side });
    }
    for (u32 row = 0; row + 1 < vCount; ++row) {
        edge(0, row, 0, row + 1, Vec3 { -1.0f, 0.0f, 0.0f });
        edge(columns - 1, row, columns - 1, row + 1, Vec3 { 1.0f, 0.0f, 0.0f });
    }
    SlopeRidge ridge;
    for (u32 col = 0; col < columns; ++col) {
        ridge.top.push_back(index(top, col, vCount - 1));
    }
    return ridge;
}

// A beam from a to b, cut along its length so it bends with the house.
void appendBeam(Builder& out, const Frame& frame, const Vec3& a, const Vec3& b,
                f32 width, f32 height, Part part, const Vec3& tint,
                bool stone = false) {
    const Vec3 along = b - a;
    const f32 length = glm::length(along);
    if (length < 1.0e-4f) {
        return;
    }
    const Vec3 dir = along / length;
    const Vec3 side = glm::normalize(
        std::abs(dir.y) > 0.95f ? Vec3 { 1.0f, 0.0f, 0.0f }
                                : glm::cross(kUp, dir));
    const Vec3 rise = glm::cross(dir, side);
    const u32 cuts = glm::max(1u, static_cast<u32>(std::ceil(length / kGridStep)));
    const Vec3 corners[4] = { -side * (width * 0.5f) - rise * (height * 0.5f),
                              side * (width * 0.5f) - rise * (height * 0.5f),
                              side * (width * 0.5f) + rise * (height * 0.5f),
                              -side * (width * 0.5f) + rise * (height * 0.5f) };
    const Vec3 facings[4] = { -rise, side, rise, -side };
    const auto colorAt = [&](const Vec3& p) {
        return stone ? stoneColor(frame, p) : woodColor(frame, p) * tint;
    };
    for (u32 face = 0; face < 4; ++face) {
        const Vec3& c0 = corners[face];
        const Vec3& c1 = corners[(face + 1) % 4];
        u32 prev0 = 0, prev1 = 0;
        for (u32 k = 0; k <= cuts; ++k) {
            const Vec3 centre =
                a + along * (static_cast<f32>(k) / static_cast<f32>(cuts));
            const u32 v0 = out.add(centre + c0, colorAt(centre + c0), part);
            const u32 v1 = out.add(centre + c1, colorAt(centre + c1), part);
            if (k > 0) {
                out.quad(prev0, prev1, v1, v0, facings[face]);
            }
            prev0 = v0;
            prev1 = v1;
        }
    }
    for (const f32 end : { 0.0f, 1.0f }) {
        const Vec3 centre = a + along * end;
        u32 v[4];
        for (u32 k = 0; k < 4; ++k) {
            v[k] = out.add(centre + corners[k],
                           colorAt(centre + corners[k]) * 0.85f, part);
        }
        out.quad(v[0], v[1], v[2], v[3], end > 0.5f ? dir : -dir);
    }
}

// A thin slab standing in a wall's plane (a door leaf, a window's dark
// infill), cut on a small grid, both faces.
void appendPanel(Builder& out, const Wall& wall, f32 s0, f32 s1, f32 y0,
                 f32 y1, f32 offset, const Vec3& color, f32 plankStep) {
    const vector<f32> sLines = gridLines({ s0, s1 }, plankStep);
    const vector<f32> yLines = gridLines({ y0, y1 }, kGridStep);
    const u32 columns = static_cast<u32>(sLines.size());
    for (const f32 face : { 1.0f, -1.0f }) {
        vector<u32> grid;
        for (const f32 y : yLines) {
            for (u32 col = 0; col < columns; ++col) {
                // Each plank its own tint.
                const f32 plank = 0.8f + 0.4f * hash01(col * 7919u + 17u, 3u);
                grid.push_back(out.add(
                    wall.origin + wall.tangent * sLines[col] +
                        wall.outward * (offset + face * 0.03f) + kUp * y,
                    color * plank * (face > 0.0f ? 1.0f : 0.7f), Part::Timber));
            }
        }
        for (u32 row = 0; row + 1 < yLines.size(); ++row) {
            for (u32 col = 0; col + 1 < columns; ++col) {
                const u32 at = row * columns + col;
                out.quad(grid[at], grid[at + 1], grid[at + columns + 1],
                         grid[at + columns], wall.outward * face);
            }
        }
    }
}

// The ageing layer: slow position fields, applied to every vertex of
// every part alike wherever parts touch — so a roof stays on its walls
// and a lintel in its opening however far the house has settled.
Vec3 aged(const Frame& frame, const Vec3& source, Part part, Vec2 payload) {
    const BuildingParams& bp = frame.params;
    const f32 age = glm::clamp(bp.age, 0.0f, 1.0f);
    if (age <= 0.0f) {
        return source;
    }
    Vec3 p = source;
    const f32 eave = bp.wallHeight;

    // Openings gone askew, their lintels bowed.
    for (const OpeningField& o : frame.openingFields) {
        const Vec3 rel = p - o.pivot;
        const f32 across = glm::dot(rel, o.outward);
        if (std::abs(across) > 1.2f) {
            continue;
        }
        const f32 s = glm::dot(rel, o.tangent);
        const f32 y = rel.y;
        const f32 ds = glm::max(std::abs(s) - o.halfWidth, 0.0f);
        const f32 dy = glm::max(glm::max(o.bottom - y, y - o.top), 0.0f);
        const f32 hold = (1.0f - glm::smoothstep(0.0f, 0.75f, std::hypot(ds, dy))) *
                         (1.0f - glm::smoothstep(0.6f, 1.2f, std::abs(across)));
        if (hold <= 0.0f) {
            continue;
        }
        const f32 angle = o.angle * age * hold;
        const f32 c = std::cos(angle);
        const f32 sn = std::sin(angle);
        const f32 bow = glm::max(
            0.0f, 1.0f - (s * s) / ((o.halfWidth + 0.3f) * (o.halfWidth + 0.3f)));
        const f32 nearTop = glm::smoothstep(o.bottom, o.top, y);
        const f32 s2 = s * c - y * sn;
        const f32 y2 = s * sn + y * c - o.sag * age * hold * bow * nearTop;
        p = o.pivot + o.tangent * s2 + kUp * y2 + o.outward * across;
    }

    // Walls bellying out (or in) at mid-height; anything close to the
    // wall's plane goes with it.
    const f32 heightShare = glm::clamp(source.y / eave, 0.0f, 1.0f);
    for (u32 w = 0; w < frame.walls.size(); ++w) {
        const Wall& wall = frame.walls[w];
        const Vec3 rel = source - wall.origin;
        const f32 s = glm::dot(rel, wall.tangent);
        const f32 across = glm::dot(rel, wall.outward);
        const f32 half = (wall.axisLength + bp.wallThickness) * 0.5f;
        if (std::abs(s) > half + 0.8f) {
            continue;
        }
        const f32 closeBy =
            1.0f - glm::smoothstep(bp.wallThickness * 0.9f,
                                   bp.wallThickness * 2.4f, std::abs(across));
        const f32 swell =
            0.45f + 0.55f * noise::value(bp.seed ^ (0x51a7e010u + w), s * 0.35f,
                                         7.0f);
        p += wall.outward * (frame.wallBelly[w] * age *
                             std::sin(kPi * heightShare) * swell * closeBy);
    }
    // A wall is thicker at its foot.
    if (part == Part::WallOuter) {
        const Wall& wall = frame.walls[static_cast<u32>(payload.x)];
        p += wall.outward *
             (0.11f * age * (1.0f - heightShare) * (1.0f - heightShare));
    }

    // The roof's slopes hollow between eave and ridge, and the eave line
    // wanders.
    if (part == Part::Roof) {
        const f32 side = source.z < 0.0f ? -1.0f : 1.0f;
        const Vec3 normal { 0.0f, frame.cosPitch, side * frame.sinPitch };
        const f32 ripple =
            0.5f + 0.5f * noise::value(bp.seed ^ 0x51a7e020u,
                                       source.x * 0.45f, side * 3.0f);
        p -= normal * (frame.panDepth * age * std::sin(kPi * payload.y) * ripple);
        const f32 toEave = (1.0f - payload.y) * (1.0f - payload.y);
        p.y += 0.06f * age * toEave *
               (noise::value(bp.seed ^ 0x51a7e021u, source.x * 0.7f,
                             side * 5.0f) *
                    2.0f -
                1.0f);
    }

    // The ridge sags into a saddle; the walls' tops follow a little.
    const f32 halfLength = bp.length * 0.5f + bp.wallThickness * 0.5f;
    const f32 alongRidge = (source.x - frame.sagCentre) / halfLength;
    const f32 saddle = glm::max(0.0f, 1.0f - alongRidge * alongRidge);
    const f32 lift = glm::clamp((source.y - 0.4f * eave) /
                                    (frame.ridgeHeight - 0.4f * eave),
                                0.0f, 1.15f);
    p.y -= 0.05f * bp.length * age * saddle * lift * lift;

    // Nothing is plumb: a slow wander of the whole fabric, held at the
    // ground, and a lean.
    const f32 held = 0.25f + 0.75f * heightShare;
    const Vec3 wander {
        noise::fbm3(bp.seed ^ 0x51a7e030u, source, 1.0f / 4.2f, 2, 2.0f, 0.5f) -
            0.5f,
        (noise::fbm3(bp.seed ^ 0x51a7e031u, source, 1.0f / 4.2f, 2, 2.0f,
                     0.5f) -
         0.5f) *
            0.4f,
        noise::fbm3(bp.seed ^ 0x51a7e032u, source, 1.0f / 4.2f, 2, 2.0f, 0.5f) -
            0.5f
    };
    p += wander * (0.22f * age * held);
    p.x += frame.leanX * age * source.y;
    p.z += frame.leanZ * age * source.y;
    return p;
}

// Ages a part, then gives it the normals of its bent surfaces (smooth
// across a face's shared vertices, sharp where vertices were split).
void finish(Builder& builder, const Frame& frame) {
    render::MeshData& mesh = builder.mesh;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        mesh.vertices[i].position = aged(frame, mesh.vertices[i].position,
                                         builder.part[i], builder.aux[i]);
        mesh.vertices[i].normal = Vec3 { 0.0f };
    }
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        render::MeshVertex& a = mesh.vertices[mesh.indices[i]];
        render::MeshVertex& b = mesh.vertices[mesh.indices[i + 1]];
        render::MeshVertex& c = mesh.vertices[mesh.indices[i + 2]];
        const Vec3 n = glm::cross(b.position - a.position,
                                  c.position - a.position); // area-weighted
        a.normal += n;
        b.normal += n;
        c.normal += n;
    }
    for (render::MeshVertex& v : mesh.vertices) {
        const f32 length = glm::length(v.normal);
        v.normal = length > 1.0e-8f ? v.normal / length : kUp;
        // Planar coordinates until the materials take over.
        v.uv = Vec2 { v.position.x + v.position.z, v.position.y } * 0.5f;
    }
}

// Where the door and the windows go: drawn per building, never on a
// regular rhythm.
void layOutOpenings(Frame& frame) {
    const BuildingParams& bp = frame.params;
    const u32 seed = bp.seed;
    const f32 clear = bp.wallThickness * 0.5f + 0.45f; // from a corner
    const auto window = [&](Wall& wall, f32 centre, u32 salt, f32 scale) {
        const f32 width = (0.62f + 0.22f * hash01(seed, salt)) * scale;
        const f32 height = (0.72f + 0.25f * hash01(seed, salt + 1)) * scale;
        const f32 sill = 0.98f + 0.22f * hash01(seed, salt + 2);
        wall.openings.push_back({ centre - width * 0.5f, centre + width * 0.5f,
                                  sill, glm::min(sill + height,
                                                 bp.wallHeight - 0.35f),
                                  false });
    };

    // The façade: a door off-centre, a window or two where there is room.
    Wall& front = frame.walls[0];
    const f32 frontHalf = front.axisLength * 0.5f - clear;
    const f32 doorWidth = 0.9f + 0.15f * hash01(seed, 11);
    const f32 doorCentre = signedHash(seed, 12) * glm::max(frontHalf - 1.2f, 0.0f) *
                           0.55f;
    front.openings.push_back({ doorCentre - doorWidth * 0.5f,
                               doorCentre + doorWidth * 0.5f, 0.0f,
                               glm::min(1.85f + 0.15f * hash01(seed, 13),
                                        bp.wallHeight - 0.4f),
                               true });
    const f32 leftRoom = (doorCentre - doorWidth * 0.5f) - (-frontHalf);
    const f32 rightRoom = frontHalf - (doorCentre + doorWidth * 0.5f);
    if (leftRoom > 1.5f) {
        window(front, -frontHalf + leftRoom * (0.4f + 0.2f * hash01(seed, 21)),
               22, 1.0f);
    }
    if (rightRoom > 1.5f) {
        window(front, frontHalf - rightRoom * (0.4f + 0.2f * hash01(seed, 31)),
               32, 1.0f);
    }
    // The back: fewer, smaller.
    Wall& back = frame.walls[1];
    const f32 backHalf = back.axisLength * 0.5f - clear;
    window(back, signedHash(seed, 41) * backHalf * 0.6f, 42, 0.85f);
    if (back.axisLength > 6.5f && hash01(seed, 45) > 0.4f) {
        const f32 other = signedHash(seed, 46) * backHalf * 0.7f;
        if (std::abs(other - (back.openings[0].s0 + back.openings[0].s1) * 0.5f) >
            1.6f) {
            window(back, other, 47, 0.8f);
        }
    }
    // The gable away from the chimney.
    window(frame.walls[2], signedHash(seed, 51) * 0.5f, 52, 0.8f);

    u32 salt = 100;
    for (const Wall& wall : frame.walls) {
        for (const Opening& o : wall.openings) {
            OpeningField field;
            field.tangent = wall.tangent;
            field.outward = wall.outward;
            field.halfWidth = (o.s1 - o.s0) * 0.5f;
            // A door turns about its threshold, a window about its middle.
            const f32 pivotY = o.door ? 0.0f : (o.y0 + o.y1) * 0.5f;
            field.pivot = wall.origin + wall.tangent * ((o.s0 + o.s1) * 0.5f) +
                          kUp * pivotY;
            field.bottom = o.y0 - pivotY;
            field.top = o.y1 - pivotY;
            field.angle = signedHash(seed, salt) * (o.door ? 0.035f : 0.075f);
            field.sag = 0.05f + 0.07f * hash01(seed, salt + 1);
            frame.openingFields.push_back(field);
            salt += 7;
        }
    }
}

} // namespace

BuildingBake bakeBuilding(const BuildingParams& input) {
    Frame frame;
    frame.params = input;
    BuildingParams& bp = frame.params;
    bp.length = glm::max(bp.length, 3.0f);
    bp.depth = glm::max(bp.depth, 2.8f);
    bp.wallHeight = glm::max(bp.wallHeight, 2.1f);
    bp.wallThickness = glm::clamp(bp.wallThickness, 0.25f, 0.9f);
    const f32 pitch = glm::radians(glm::clamp(bp.roofPitchDeg, 20.0f, 65.0f));
    frame.tanPitch = std::tan(pitch);
    frame.cosPitch = std::cos(pitch);
    frame.sinPitch = std::sin(pitch);
    frame.halfSpan = bp.depth * 0.5f + bp.wallThickness * 0.5f;
    frame.ridgeHeight = frame.roofUnderside(0.0f);

    const f32 halfLength = bp.length * 0.5f;
    const f32 halfDepth = bp.depth * 0.5f;
    frame.walls = {
        { { 0.0f, 0.0f, -halfDepth }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f },
          bp.length, false, {} }, // façade
        { { 0.0f, 0.0f, halfDepth }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
          bp.length, false, {} }, // back
        { { -halfLength, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { -1.0f, 0.0f, 0.0f },
          bp.depth, true, {} },
        { { halfLength, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f },
          bp.depth, true, {} }, // the chimney's gable
    };
    layOutOpenings(frame);

    // The ageing draws: mostly out and hollow, sometimes the other way.
    for (u32 w = 0; w < 4; ++w) {
        const f32 draw = signedHash(bp.seed, 200 + w);
        frame.wallBelly[w] = (draw > -0.5f ? 1.0f : -0.6f) *
                             (0.06f + 0.10f * hash01(bp.seed, 210 + w));
    }
    frame.panDepth = (hash01(bp.seed, 220) > 0.2f ? 1.0f : -0.5f) *
                     (0.07f + 0.09f * hash01(bp.seed, 221));
    frame.sagCentre = signedHash(bp.seed, 230) * bp.length * 0.14f;
    frame.leanX = signedHash(bp.seed, 240) * 0.03f;
    frame.leanZ = signedHash(bp.seed, 241) * 0.04f;

    Builder walls, roof, timber;
    for (u32 w = 0; w < frame.walls.size(); ++w) {
        buildWall(walls, frame, w);
    }
    // The chimney stands inside the far gable and clears the ridge.
    const f32 chimneyX = halfLength - bp.wallThickness * 0.5f - 0.42f;
    const f32 chimneyZ = signedHash(bp.seed, 250) * bp.depth * 0.16f;
    const f32 chimneyTop = frame.ridgeHeight + 0.95f;
    appendBeam(walls, frame, { chimneyX, 0.0f, chimneyZ },
               { chimneyX, chimneyTop, chimneyZ }, 0.72f, 0.86f, Part::Masonry,
               Vec3 { 1.0f }, true);
    appendBeam(walls, frame, { chimneyX, chimneyTop, chimneyZ },
               { chimneyX, chimneyTop + 0.14f, chimneyZ }, 0.9f, 1.04f,
               Part::Masonry, Vec3 { 1.0f }, true);

    const SlopeRidge front = buildSlope(roof, frame, -1.0f);
    const SlopeRidge back = buildSlope(roof, frame, 1.0f);
    for (size_t col = 0; col + 1 < front.top.size(); ++col) {
        roof.quad(front.top[col], front.top[col + 1], back.top[col + 1],
                  back.top[col], kUp);
    }

    // Timber: a ridge beam, rafter feet under the eaves, a lintel and a
    // sill per opening, the door, the windows' dark infill.
    const f32 roofHalf = halfLength + bp.wallThickness * 0.5f + bp.roofOverhang;
    appendBeam(timber, frame,
               { -roofHalf * 0.97f, frame.ridgeHeight - 0.13f, 0.0f },
               { roofHalf * 0.97f, frame.ridgeHeight - 0.13f, 0.0f }, 0.18f,
               0.22f, Part::Timber, Vec3 { 1.0f });
    const u32 rafters =
        glm::max(2u, static_cast<u32>(std::round(2.0f * roofHalf / 0.9f)));
    for (const f32 side : { -1.0f, 1.0f }) {
        for (u32 k = 0; k <= rafters; ++k) {
            const f32 x = -roofHalf * 0.96f +
                          2.0f * roofHalf * 0.96f * static_cast<f32>(k) /
                              static_cast<f32>(rafters);
            const f32 zIn = side * (frame.halfSpan - 0.35f);
            const f32 zOut = side * (frame.halfSpan + bp.roofOverhang * 0.94f);
            appendBeam(timber, frame,
                       { x, frame.roofUnderside(zIn) - 0.08f, zIn },
                       { x, frame.roofUnderside(zOut) - 0.08f, zOut }, 0.1f,
                       0.14f, Part::Timber, Vec3 { 0.9f });
        }
    }
    BuildingBake bake;
    for (const Wall& wall : frame.walls) {
        for (const Opening& o : wall.openings) {
            const f32 centre = (o.s0 + o.s1) * 0.5f;
            const auto on = [&](f32 s, f32 y) {
                return wall.origin + wall.tangent * s + kUp * y;
            };
            appendBeam(timber, frame, on(o.s0 - 0.28f, o.y1 + 0.1f),
                       on(o.s1 + 0.28f, o.y1 + 0.1f), bp.wallThickness + 0.1f,
                       0.22f, Part::Timber, Vec3 { 1.0f });
            if (o.door) {
                appendPanel(timber, wall, o.s0, o.s1, o.y0, o.y1,
                            bp.wallThickness * 0.5f - 0.2f, kWood * 1.15f, 0.2f);
                bake.anchors.push_back(
                    { Anchor::Kind::Door,
                      on(centre, 0.0f) +
                          wall.outward * (bp.wallThickness * 0.5f + 0.6f),
                      std::atan2(wall.outward.x, wall.outward.z) });
            } else {
                appendBeam(timber, frame, on(o.s0 - 0.12f, o.y0 - 0.05f),
                           on(o.s1 + 0.12f, o.y0 - 0.05f),
                           bp.wallThickness + 0.14f, 0.1f, Part::Timber,
                           Vec3 { 0.95f });
                appendPanel(timber, wall, o.s0, o.s1, o.y0, o.y1, 0.0f, kPane,
                            kGridStep);
                // A cross of glazing bars in front of the dark.
                const f32 middle = (o.y0 + o.y1) * 0.5f;
                const Vec3 proud = wall.outward * 0.06f;
                appendBeam(timber, frame, on(centre, o.y0) + proud,
                           on(centre, o.y1) + proud, 0.06f, 0.06f, Part::Timber,
                           Vec3 { 0.85f });
                appendBeam(timber, frame, on(o.s0, middle) + proud,
                           on(o.s1, middle) + proud, 0.06f, 0.06f, Part::Timber,
                           Vec3 { 0.85f });
                bake.anchors.push_back(
                    { Anchor::Kind::Window,
                      on(centre, middle) + wall.outward * (bp.wallThickness * 0.5f),
                      std::atan2(wall.outward.x, wall.outward.z) });
            }
        }
    }
    bake.anchors.push_back({ Anchor::Kind::Hearth,
                             { chimneyX - 0.7f, 0.0f, chimneyZ },
                             std::atan2(-1.0f, 0.0f) });

    finish(walls, frame);
    finish(roof, frame);
    finish(timber, frame);
    // The anchors move with the house.
    for (Anchor& anchor : bake.anchors) {
        const f32 ground = anchor.position.y;
        anchor.position = aged(frame, anchor.position, Part::Timber, Vec2 { 0.0f });
        if (anchor.kind != Anchor::Kind::Window) {
            anchor.position.y = ground;
        }
    }

    bake.walls = std::move(walls.mesh);
    bake.roof = std::move(roof.mesh);
    bake.timber = std::move(timber.mesh);
    bool any = false;
    for (const render::MeshData* mesh : { &bake.walls, &bake.roof, &bake.timber }) {
        for (const render::MeshVertex& v : mesh->vertices) {
            if (!any) {
                bake.boundsMin = bake.boundsMax = v.position;
                any = true;
            }
            bake.boundsMin = glm::min(bake.boundsMin, v.position);
            bake.boundsMax = glm::max(bake.boundsMax, v.position);
        }
    }
    return bake;
}

} // namespace building
