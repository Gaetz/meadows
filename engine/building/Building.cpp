#include "engine/building/Building.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include <glm/glm.hpp>

#include "engine/building/BuildingLayers.hpp"
#include "engine/core/Hash.hpp"
#include "engine/terrain/Noise.hpp"

namespace building {

namespace {

namespace noise = render::noise;

constexpr f32 kPi = 3.14159265358979f;
constexpr Vec3 kUp { 0.0f, 1.0f, 0.0f };
// How high a wall the ruin has not touched stands: to its full height.
constexpr f32 kWhole = 1.0e9f;

// Flat colours of the build stage: only their relative shade survives
// (a vertex's final colour is its baked channels — finish()).
constexpr Vec3 kStone { 0.30f, 0.285f, 0.25f };
constexpr Vec3 kRoofTile { 0.20f, 0.105f, 0.075f };
constexpr Vec3 kWood { 0.13f, 0.09f, 0.055f };
constexpr Vec3 kPane { 0.015f, 0.018f, 0.025f };

// What a vertex belongs to: the ageing layer treats each differently.
enum class Part : u8 { WallOuter, WallInner, Masonry, Roof, Timber };

// A mesh under construction: the vertices keep their part and a small
// payload (a wall's index; a roof point's place on its slope and the
// slope's side) until the ageing layer has run.
struct Builder {
    render::MeshData mesh;
    vector<Part> part;
    vector<Vec3> aux;
    // Per vertex: the surface's material layer and the one it is
    // repaired with (BuildingLayers.hpp) — set by use() for what follows.
    vector<Vec2> layers;
    Vec2 current { 0.0f };

    void use(f32 material, f32 repair) { current = { material, repair }; }
    void use(BuildingLayer material, BuildingLayer repair) {
        use(static_cast<f32>(material), static_cast<f32>(repair));
    }

    u32 add(const Vec3& position, const Vec3& color, Part p,
            Vec3 payload = Vec3 { 0.0f }) {
        mesh.vertices.push_back({ position, kUp, Vec2 { 0.0f }, color });
        part.push_back(p);
        aux.push_back(payload);
        layers.push_back(current);
        return static_cast<u32>(mesh.vertices.size() - 1);
    }
    // A vertex's twin: same place, part, payload and materials.
    u32 twin(u32 source, f32 shade) {
        const render::MeshVertex v = mesh.vertices[source];
        const u32 index = add(v.position, v.color * shade, part[source],
                              aux[source]);
        layers[index] = layers[source];
        return index;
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
    void triangle(u32 a, u32 b, u32 c, const Vec3& facing) {
        const Vec3& pa = mesh.vertices[a].position;
        const Vec3 n = glm::cross(mesh.vertices[b].position - pa,
                                  mesh.vertices[c].position - pa);
        if (glm::dot(n, facing) < 0.0f) {
            std::swap(b, c);
        }
        mesh.indices.insert(mesh.indices.end(), { a, b, c });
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
    bool broken { false }; // the ruin took its head: a notch in the wall
};

struct Wall {
    Vec3 origin;  // middle of the wall's axis, on the ground
    Vec3 tangent; // along the wall
    Vec3 outward;
    f32 axisLength { 0.0f };
    bool sloped { false }; // its top follows the roof (a gable, a lean-to's side)
    bool built { true };   // false = the side a volume is attached by
    vector<Opening> openings;
    // Spans of the wall another volume stands against: no opening there.
    vector<Vec2> taken;
    // The wall as vertical bands (layOutBands): their edges along it, and
    // how high the ruin leaves each one standing (kWhole = untouched).
    vector<f32> bandEdges;
    vector<f32> bandTop;
    // Two per band: how far a cropped band's top has crumbled below
    // bandTop at its left and right ends. One end always keeps the full
    // height, so bandTop stays the band's highest point.
    vector<f32> bandDip;

    f32 dipAt(size_t band, bool rightEnd) const {
        return bandDip.empty() ? 0.0f : bandDip[band * 2 + (rightEnd ? 1 : 0)];
    }
    f32 standingAt(f32 s) const {
        for (size_t k = 0; k < bandTop.size(); ++k) {
            if (s <= bandEdges[k + 1] || k + 1 == bandTop.size()) {
                if (bandTop[k] >= kWhole) {
                    return kWhole;
                }
                const f32 t = glm::clamp((s - bandEdges[k]) /
                                             (bandEdges[k + 1] - bandEdges[k]),
                                         0.0f, 1.0f);
                return bandTop[k] -
                       glm::mix(dipAt(k, false), dipAt(k, true), t);
            }
        }
        return kWhole;
    }
    f32 lowest() const {
        f32 low = kWhole;
        for (const f32 top : bandTop) {
            low = glm::min(low, top);
        }
        return low;
    }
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

// What a volume is to the building: its main body or something built
// onto it since.
// Upper = a storey standing on the main body.
enum class VolumeKind : u8 { Main, Extension, Wing, LeanTo, Upper };

// One VOLUME of a building — a room under its own roof — in its own
// frame: x along the ridge, z across, the door side at -z. Walls 0 / 1
// are the -z / +z long walls, 2 / 3 the -x / +x ends. A volume built
// onto another is attached by its +x end, a lean-to by its +z side.
struct Volume {
    VolumeKind kind { VolumeKind::Main };
    u32 seed { 1 };
    f32 age { 0.0f };
    f32 length { 0.0f };
    f32 depth { 0.0f };
    f32 wallHeight { 0.0f };
    f32 wallThickness { 0.0f };
    f32 plinthHeight { 0.0f };   // above the ground
    f32 plinthProud { 0.0f };    // beyond the wall's faces
    f32 foundationDepth { 0.0f };
    f32 overhang { 0.0f };       // at the eaves
    f32 overhangEnds[2] {};      // at the -x and +x ends
    bool leanTo { false };       // one slope, rising toward +z
    f32 step { 1.3f };           // the fabric's longest edge
    bool dressings { true };
    bool stoneLintels { false };
    bool roofed { true };        // false = a storey stands on it
    u32 level { 0 };             // 0 = on the ground
    bool framed { false };       // its walls show their timber frame
    f32 jetty { 0.0f };          // how far it overhangs what carries it, at -z
    f32 batter { 0.11f };        // how far a wall's foot steps out, aged
    f32 chimneyTop { 0.0f };     // 0 = just over its own ridge
    // The saddle of the ridge, shared by the storeys of one stack: where
    // this volume's foot stands, the heights the sag grows between, its
    // middle and half length.
    bool sagShared { false };
    f32 sagBase { 0.0f };
    f32 sagFrom { 0.0f };
    f32 sagTo { 0.0f };
    f32 sagHalf { 1.0f };
    // Its materials: what the walls and the roof are made of, and what
    // each was patched with since.
    BuildingLayer wallMain { Layer_WallRubble };
    BuildingLayer wallRepair { Layer_WallRough };
    // A wall that follows the roof, above the eave: the attic's gable.
    BuildingLayer gableMain { Layer_WallRubble };
    BuildingLayer gableRepair { Layer_WallRough };
    bool gableBoarded { false };
    BuildingLayer roofMain { Layer_RoofTiles };
    BuildingLayer roofRepair { Layer_RoofTilesNew };
    bool chimney { false };
    // How far its +x end is carried INTO the volume it is built onto
    // (hidden there): not part of its room.
    f32 carried { 0.0f };
    // Its place in the building: a turn about +y, then a shift.
    f32 turnCos { 1.0f };
    f32 turnSin { 0.0f };
    Vec3 shift { 0.0f };
    // The ruin, one field for the whole building: how far gone it is,
    // the way it fell, its half extent and the height it stood to.
    f32 ruin { 0.0f };
    u32 ruinSeed { 1 };
    Vec2 ruinFall { 1.0f, 0.0f };
    f32 ruinReach { 6.0f };
    f32 ruinTop { 5.0f };

    f32 halfSpan { 0.0f }; // outer wall face to the ridge line, horizontal
    f32 tanPitch { 0.0f };
    f32 cosPitch { 1.0f };
    f32 sinPitch { 0.0f };
    f32 ridgeHeight { 0.0f }; // the roof's underside at its highest
    Wall walls[4];
    vector<OpeningField> openingFields;
    // The ageing draws, fixed per volume.
    f32 wallBelly[4] {};
    f32 panDepth { 0.0f };
    f32 sagCentre { 0.0f };

    // The roof's underside over a point across the volume.
    f32 roofUnderside(f32 z) const {
        return leanTo ? wallHeight + (glm::min(z, halfSpan) + halfSpan) * tanPitch
                      : wallHeight + (halfSpan - std::abs(z)) * tanPitch;
    }
    Vec3 toBuilding(const Vec3& p) const {
        return Vec3 { p.x * turnCos + p.z * turnSin, p.y,
                      -p.x * turnSin + p.z * turnCos } +
               shift;
    }
    Vec3 turned(const Vec3& d) const {
        return Vec3 { d.x * turnCos + d.z * turnSin, d.y,
                      -d.x * turnSin + d.z * turnCos };
    }

    // How weak the fabric is over a place, 0..1: slow patches, leaning
    // the way the building fell. It does not change with the ruin — only
    // how much of it the ruin has reached — so nothing ever comes back.
    f32 weakness(const Vec3& local) const {
        const Vec3 p = toBuilding(local);
        const f32 patch = glm::clamp(
            (noise::value(ruinSeed, p.x * 0.28f, p.z * 0.28f) - 0.2f) / 0.6f,
            0.0f, 1.0f);
        const f32 fine =
            noise::value(ruinSeed ^ 0x51a7e050u, p.x * 1.3f, p.z * 1.3f);
        const f32 lean = glm::clamp(
            0.5f + 0.5f * (p.x * ruinFall.x + p.z * ruinFall.y) / ruinReach,
            0.0f, 1.0f);
        return glm::clamp(0.5f * patch + 0.35f * lean + 0.15f * fine, 0.0f,
                          1.0f);
    }
    // The share of the roof's cover that is gone.
    f32 roofLoss() const {
        return glm::clamp((ruin - 0.05f) / 0.4f, 0.0f, 1.0f);
    }
    // How high the fabric still stands over a place, in this volume's
    // frame (kWhole = untouched). The walls outlast the roof; `spared`
    // sets back what outlasts the walls (a chimney stack).
    f32 standing(const Vec3& local, f32 spared = 0.0f) const {
        const f32 gone = ruin - spared;
        if (gone <= 0.4f) {
            return kWhole;
        }
        const f32 loss = glm::clamp(
            (gone - 0.4f) / 0.6f * (0.4f + 1.2f * weakness(local)) +
                glm::max(gone - 0.8f, 0.0f) * 3.0f,
            0.0f, 1.0f);
        const Vec3 p = toBuilding(local);
        const f32 stub =
            0.25f + 0.5f * noise::value(ruinSeed ^ 0x51a7e051u, p.x * 0.9f,
                                        p.z * 0.9f);
        return stub + (ruinTop - stub) * (1.0f - loss) - shift.y;
    }

    void setPitch(f32 radians) {
        tanPitch = std::tan(radians);
        cosPitch = std::cos(radians);
        sinPitch = std::sin(radians);
    }
    // Derives the frame once the sizes and the pitch are set.
    void frame() {
        halfSpan = depth * 0.5f + wallThickness * 0.5f;
        ridgeHeight = roofUnderside(leanTo ? halfSpan : 0.0f);
        const f32 halfLength = length * 0.5f;
        const f32 halfDepth = depth * 0.5f;
        walls[0] = { { 0.0f, 0.0f, -halfDepth }, { 1.0f, 0.0f, 0.0f },
                     { 0.0f, 0.0f, -1.0f }, length, false, true, {}, {} };
        walls[1] = { { 0.0f, 0.0f, halfDepth }, { 1.0f, 0.0f, 0.0f },
                     { 0.0f, 0.0f, 1.0f }, length, false, true, {}, {} };
        walls[2] = { { -halfLength, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
                     { -1.0f, 0.0f, 0.0f }, depth, true, true, {}, {} };
        walls[3] = { { halfLength, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
                     { 1.0f, 0.0f, 0.0f }, depth, true, true, {}, {} };
    }
};

Vec3 stoneColor(const Volume& volume, const Vec3& p) {
    const f32 mottle =
        noise::fbm3(volume.seed ^ 0x51a7e001u, p, 0.9f, 2, 2.0f, 0.5f);
    // Damp at the foot.
    const f32 foot = 1.0f - 0.22f * (1.0f - glm::smoothstep(0.0f, 0.9f, p.y));
    return kStone * (0.86f + 0.28f * mottle) * foot;
}

Vec3 woodColor(const Volume& volume, const Vec3& p) {
    return kWood *
           (0.8f + 0.4f * noise::fbm3(volume.seed ^ 0x51a7e002u, p, 1.7f, 2,
                                      2.0f, 0.5f));
}

// A wall as two faces, the openings left out, with the reveals through
// its thickness, its top and its ends. It is cut into vertical BANDS at
// its ends and at every opening's sides (layOutBands); each cut carries
// only the heights it needs (the foot, an opening's sill and head or one
// point at mid-height for the belly, the tops of the two bands it
// parts), and a band is the strip zipped between its two cuts — no
// vertex lies on an edge it is not part of, so nothing can part when the
// wall bends. A band the ruin has cropped stops at its own height: the
// wall's top steps down from band to band, by courses.
void buildWall(Builder& out, const Volume& volume, u32 wallIndex) {
    const Wall& wall = volume.walls[wallIndex];
    const f32 thickness = volume.wallThickness;
    const f32 eave = volume.wallHeight;
    // The inner face is shorter: the same cuts, drawn in.
    const f32 inward = (wall.axisLength - thickness) /
                       (wall.axisLength + thickness);
    const vector<f32>& sLines = wall.bandEdges;
    const u32 columns = static_cast<u32>(sLines.size());

    // A broken opening is no opening any more: a low band of the wall.
    const auto openingAt = [&](f32 s, f32 slack) -> const Opening* {
        for (const Opening& o : wall.openings) {
            if (!o.broken && s > o.s0 - slack && s < o.s1 + slack) {
                return &o;
            }
        }
        return nullptr;
    };
    const auto place = [&](f32 s, f32 y, bool outer) {
        return wall.origin + wall.tangent * (outer ? s : s * inward) +
               wall.outward * (outer ? thickness * 0.5f : -thickness * 0.5f) +
               kUp * y;
    };
    const Vec3 payload { static_cast<f32>(wallIndex), 0.0f, 0.0f };

    // How high a band stands at one of its two cuts: to the eave, or to
    // the roof line where the wall follows the roof, or to where the
    // ruin left it.
    const auto topAt = [&](u32 band, u32 col) {
        f32 full = eave;
        if (wall.sloped) {
            const f32 roofLine = volume.roofUnderside(sLines[col]) - 0.02f;
            full = roofLine > eave + 0.02f ? roofLine : eave;
        }
        const f32 top = glm::min(
            full, wall.bandTop[band] - wall.dipAt(band, col > band));
        return top > eave && top < eave + 0.05f ? eave : top;
    };
    const auto above = [&](f32 y) { return y > eave + 0.01f; };

    // One cut: its points from the foot up, on both faces. Above the
    // eave a wall that follows the roof goes on in the gable's own
    // materials: a second run, starting with its own points at the eave.
    struct Run {
        vector<f32> y;
        vector<u32> outer;
        vector<u32> inner;
    };
    struct Cut {
        Run wall;
        Run gable;
    };
    const auto fill = [&](Run& run, vector<f32> heights, f32 s) {
        std::sort(heights.begin(), heights.end());
        for (const f32 y : heights) {
            if (!run.y.empty() && y - run.y.back() < 0.03f) {
                continue;
            }
            const Vec3 po = place(s, y, true);
            const Vec3 pi = place(s, y, false);
            run.y.push_back(y);
            run.outer.push_back(
                out.add(po, stoneColor(volume, po), Part::WallOuter, payload));
            run.inner.push_back(out.add(pi, stoneColor(volume, pi) * 0.8f,
                                        Part::WallInner, payload));
        }
    };
    const auto find = [](const Run& run, f32 y) {
        u32 best = 0;
        for (u32 k = 1; k < run.y.size(); ++k) {
            if (std::abs(run.y[k] - y) < std::abs(run.y[best] - y)) {
                best = k;
            }
        }
        return best;
    };
    vector<Cut> cuts(columns);
    for (u32 col = 0; col < columns; ++col) {
        const f32 s = sLines[col];
        f32 tops[2] {};
        u32 count = 0;
        bool rises = false;
        const auto take = [&](u32 band) {
            tops[count++] = topAt(band, col);
            rises = rises ||
                    above(glm::max(topAt(band, band), topAt(band, band + 1)));
        };
        if (col > 0) {
            take(col - 1);
        }
        if (col + 1 < columns) {
            take(col);
        }
        const f32 top = glm::max(tops[0], tops[count - 1]);
        vector<f32> heights { 0.0f };
        if (const Opening* o = openingAt(s, 1.0e-3f)) {
            heights.insert(heights.end(), { o->y0, o->y1 });
        } else if (eave * 0.5f < glm::min(top, eave) - 0.3f) {
            heights.push_back(eave * 0.5f);
        }
        for (u32 k = 0; k < count; ++k) {
            heights.push_back(glm::min(tops[k], eave));
        }
        out.use(volume.wallMain, volume.wallRepair);
        fill(cuts[col].wall, heights, s);
        if (rises) {
            vector<f32> over { eave };
            for (u32 k = 0; k < count; ++k) {
                if (above(tops[k])) {
                    over.push_back(tops[k]);
                }
            }
            out.use(volume.gableMain, volume.gableRepair);
            fill(cuts[col].gable, over, s);
        }
    }
    // The strip between two cuts over a range of their points, both
    // faces: the lower next point advances first.
    const auto zip = [&](const Run& a, u32 a0, u32 a1, const Run& b, u32 b0,
                         u32 b1) {
        u32 i = a0;
        u32 j = b0;
        while (i < a1 || j < b1) {
            const bool left = j >= b1 || (i < a1 && a.y[i + 1] <= b.y[j + 1]);
            if (left) {
                out.triangle(a.outer[i], b.outer[j], a.outer[i + 1],
                             wall.outward);
                out.triangle(a.inner[i], b.inner[j], a.inner[i + 1],
                             -wall.outward);
                ++i;
            } else {
                out.triangle(a.outer[i], b.outer[j], b.outer[j + 1],
                             wall.outward);
                out.triangle(a.inner[i], b.inner[j], b.inner[j + 1],
                             -wall.outward);
                ++j;
            }
        }
    };
    // A strip through the thickness along one edge: its own vertices, so
    // the edge stays sharp — but each one the TWIN of the face vertex it
    // copies (same part, same payload), so the ageing moves both alike
    // and the strip never parts from its face.
    const auto through = [&](u32 outerA, u32 innerA, u32 outerB, u32 innerB,
                             const Vec3& facing) {
        const auto copy = [&](u32 source) { return out.twin(source, 0.85f); };
        out.quad(copy(outerA), copy(outerB), copy(innerB), copy(innerA), facing);
    };
    const auto across = [&](const Run& a, u32 ka, const Run& b, u32 kb,
                            const Vec3& facing) {
        through(a.outer[ka], a.inner[ka], b.outer[kb], b.inner[kb], facing);
    };
    // The faces through the thickness up a cut, between two heights.
    const auto side = [&](const Cut& cut, f32 from, f32 to,
                          const Vec3& facing) {
        const auto up = [&](const Run& run, u32 k0, u32 k1) {
            for (u32 k = k0; k < k1; ++k) {
                across(run, k, run, k + 1, facing);
            }
        };
        up(cut.wall, find(cut.wall, glm::min(from, eave)),
           find(cut.wall, glm::min(to, eave)));
        if (above(to) && !cut.gable.y.empty()) {
            up(cut.gable, above(from) ? find(cut.gable, from) : 0u,
               find(cut.gable, to));
        }
    };
    const auto point = [&](const Cut& cut, f32 y) {
        const Run& run = above(y) && !cut.gable.y.empty() ? cut.gable : cut.wall;
        const u32 k = find(run, y);
        return std::pair<u32, u32> { run.outer[k], run.inner[k] };
    };

    for (u32 col = 0; col + 1 < columns; ++col) {
        const Cut& a = cuts[col];
        const Cut& b = cuts[col + 1];
        const f32 topA = topAt(col, col);
        const f32 topB = topAt(col, col + 1);
        if (glm::max(topA, topB) < 0.05f) {
            continue; // nothing of this band stands
        }
        // Its top, then the gable above the eave.
        const std::pair<u32, u32> headA = point(a, topA);
        const std::pair<u32, u32> headB = point(b, topB);
        through(headA.first, headA.second, headB.first, headB.second, kUp);
        if (above(glm::max(topA, topB))) {
            zip(a.gable, 0, above(topA) ? find(a.gable, topA) : 0u, b.gable, 0,
                above(topB) ? find(b.gable, topB) : 0u);
        }
        const u32 eaveA = find(a.wall, glm::min(topA, eave));
        const u32 eaveB = find(b.wall, glm::min(topB, eave));

        const Opening* o =
            openingAt((sLines[col] + sLines[col + 1]) * 0.5f, 0.0f);
        if (o == nullptr) {
            zip(a.wall, 0, eaveA, b.wall, 0, eaveB);
            continue;
        }
        const u32 lintelA = find(a.wall, o->y1);
        const u32 lintelB = find(b.wall, o->y1);
        zip(a.wall, lintelA, eaveA, b.wall, lintelB, eaveB);
        across(a.wall, lintelA, b.wall, lintelB, -kUp);
        if (o->y0 > 1.0e-3f) {
            const u32 sillA = find(a.wall, o->y0);
            const u32 sillB = find(b.wall, o->y0);
            zip(a.wall, 0, sillA, b.wall, 0, sillB);
            across(a.wall, sillA, b.wall, sillB, kUp);
        }
        // The reveals, where the band meets standing masonry.
        if (std::abs(sLines[col] - o->s0) < 1.0e-3f) {
            side(a, o->y0, o->y1, wall.tangent);
        }
        if (std::abs(sLines[col + 1] - o->s1) < 1.0e-3f) {
            side(b, o->y0, o->y1, -wall.tangent);
        }
    }
    // Where two bands of different heights meet, the taller shows its
    // flank — and so does the wall at its two ends: a wall is a solid of
    // its own, closed all round, so walls meet by running into one
    // another, with no joint to keep shut when they settle apart.
    for (u32 col = 0; col < columns; ++col) {
        const f32 left = col > 0 ? topAt(col - 1, col) : 0.0f;
        const f32 right = col + 1 < columns ? topAt(col, col) : 0.0f;
        if (std::abs(left - right) < 0.01f) {
            continue;
        }
        const f32 low = glm::min(left, right);
        const f32 high = glm::max(left, right);
        side(cuts[col], low, high,
             left < right ? -wall.tangent : wall.tangent);
        // A step is seldom clean: broken stones still bonded into the
        // taller band jut over the lower one, uneven from face to face.
        const u32 salt = 950 + wallIndex * 131 +
                         static_cast<u32>(sLines[col] * 4.0f + 400.0f) * 3;
        if (col == 0 || col + 1 == columns || high - low < 0.45f ||
            hash01(volume.seed, salt) > 0.8f) {
            continue;
        }
        const bool toRight = right < left;
        const u32 lower = toRight ? col : col - 1;
        const u32 farCol = toRight ? col + 1 : col - 1;
        const f32 room = std::abs(sLines[farCol] - sLines[col]);
        const f32 farTop = topAt(lower, farCol);
        if (above(low)) {
            out.use(volume.gableMain, volume.gableRepair);
        } else {
            out.use(volume.wallMain, volume.wallRepair);
        }
        u32 tooth[2][3]; // per face: foot, head, toe
        for (u32 face = 0; face < 2; ++face) {
            const bool outer = face == 0;
            const f32 tall = glm::min(high - low, 0.9f) *
                             (0.35f + 0.55f * hash01(volume.seed, salt + 1 + face));
            const f32 reach = glm::min(
                room * 0.8f, 0.3f + 0.55f * hash01(volume.seed, salt + 3 + face));
            const f32 t = reach / room;
            const Vec3 points[3] = {
                place(sLines[col], low - 0.04f, outer),
                place(sLines[col], low + tall, outer),
                place(glm::mix(sLines[col], sLines[farCol], t),
                      glm::mix(low, farTop, t) - 0.04f, outer),
            };
            for (u32 k = 0; k < 3; ++k) {
                tooth[face][k] = out.add(
                    points[k],
                    stoneColor(volume, points[k]) * (outer ? 0.9f : 0.75f),
                    outer ? Part::WallOuter : Part::WallInner, payload);
            }
        }
        out.triangle(tooth[0][0], tooth[0][2], tooth[0][1], wall.outward);
        out.triangle(tooth[1][0], tooth[1][2], tooth[1][1], -wall.outward);
        const u32 head[2] { out.twin(tooth[0][1], 0.95f),
                            out.twin(tooth[1][1], 0.95f) };
        const u32 toe[2] { out.twin(tooth[0][2], 0.95f),
                           out.twin(tooth[1][2], 0.95f) };
        out.quad(head[0], toe[0], toe[1], head[1],
                 kUp + wall.tangent * (toRight ? 1.0f : -1.0f));
    }
}

// One slope of a roof, with its ridge row and which of the quads along
// the ridge still hold their cover.
struct Slope {
    vector<u32> ridge;
    vector<u8> kept;
    // Its columns along the ridge, and which have lost some of their
    // cover from eave to ridge.
    vector<f32> xLines;
    vector<u8> open;

    bool openAt(f32 x) const {
        for (size_t col = 0; col < open.size(); ++col) {
            if (x <= xLines[col + 1]) {
                return open[col] != 0;
            }
        }
        return open.empty() || open.back() != 0;
    }
};

// One slope of a roof as a slab, from its eave edge (zBottom) up to
// zTop: its underside lies on the plane the walls' tops reach, its top a
// thickness above. A ruin takes its cover quad by quad, the weakest
// places first.
Slope buildSlope(Builder& out, const Volume& volume, f32 zBottom, f32 zTop) {
    constexpr f32 kThickness = 0.16f;
    const f32 side = zBottom < zTop ? -1.0f : 1.0f;
    const f32 loss = volume.roofLoss();
    const bool holed = loss > 0.0f;
    // A roof that is going is cut finer: its holes are its silhouette.
    const f32 step = holed ? glm::min(volume.step, 1.6f) : volume.step;
    const f32 xMin = -(volume.length * 0.5f + volume.wallThickness * 0.5f +
                       volume.overhangEnds[0]);
    const f32 xMax = volume.length * 0.5f + volume.wallThickness * 0.5f +
                     volume.overhangEnds[1];
    const vector<f32> xLines = gridLines({ xMin, xMax }, step);
    const f32 slopeLength = std::abs(zTop - zBottom) / volume.cosPitch;
    // One row at mid-slope at least: the pan hollows there.
    const u32 vCount =
        glm::max(3u, static_cast<u32>(std::ceil(slopeLength / step)) + 1);
    const Vec3 normal { 0.0f, volume.cosPitch, side * volume.sinPitch };
    const u32 columns = static_cast<u32>(xLines.size());
    const f32 halfWidth = glm::max(-xMin, xMax);

    vector<u32> top(static_cast<size_t>(columns) * vCount);
    vector<u32> bottom(top.size());
    for (u32 row = 0; row < vCount; ++row) {
        const f32 v = static_cast<f32>(row) / static_cast<f32>(vCount - 1);
        const f32 z = glm::mix(zBottom, zTop, v);
        const f32 y = volume.roofUnderside(z);
        for (u32 col = 0; col < columns; ++col) {
            const Vec3 under { xLines[col], y, z };
            const Vec3 payload { xLines[col] / halfWidth, v, side };
            const f32 shade =
                0.82f + 0.36f * noise::fbm3(volume.seed ^ 0x51a7e003u, under,
                                            1.1f, 2, 2.0f, 0.5f);
            const size_t at = static_cast<size_t>(row) * columns + col;
            out.use(volume.roofMain, volume.roofRepair);
            top[at] = out.add(under + normal * kThickness, kRoofTile * shade,
                              Part::Roof, payload);
            out.use(Layer_PlanksDark, Layer_Planks);
            bottom[at] = out.add(under, kWood * 0.7f, Part::Roof, payload);
        }
    }
    const auto index = [&](const vector<u32>& grid, u32 col, u32 row) {
        return grid[static_cast<size_t>(row) * columns + col];
    };
    const u32 quadCols = columns - 1;
    const u32 quadRows = vCount - 1;
    vector<u8> kept(static_cast<size_t>(quadCols) * quadRows, 1);
    if (holed) {
        for (u32 row = 0; row < quadRows; ++row) {
            const f32 z = glm::mix(zBottom, zTop,
                                   (static_cast<f32>(row) + 0.5f) /
                                       static_cast<f32>(quadRows));
            for (u32 col = 0; col < quadCols; ++col) {
                const Vec3 centre { (xLines[col] + xLines[col + 1]) * 0.5f,
                                    volume.roofUnderside(z), z };
                const f32 frail =
                    0.7f * volume.weakness(centre) +
                    0.3f * hash01(volume.seed ^ 0x51a7e060u,
                                  (col * 131u + row * 17u) * 2u +
                                      (side > 0.0f ? 1u : 0u));
                kept[static_cast<size_t>(row) * quadCols + col] =
                    frail < 1.0f - loss ? 1 : 0;
            }
        }
    }
    const auto holds = [&](i32 col, i32 row) {
        return col >= 0 && row >= 0 && col < static_cast<i32>(quadCols) &&
               row < static_cast<i32>(quadRows) &&
               kept[static_cast<size_t>(row) * quadCols + col] != 0;
    };
    // The slab's edges, wherever the cover stops: sharp, on their own
    // vertices.
    const auto edge = [&](u32 colA, u32 rowA, u32 colB, u32 rowB,
                          const Vec3& facing) {
        const auto copy = [&](u32 source, f32 shade) {
            return out.twin(source, shade);
        };
        out.quad(copy(index(top, colA, rowA), 0.7f),
                 copy(index(top, colB, rowB), 0.7f),
                 copy(index(bottom, colB, rowB), 0.55f),
                 copy(index(bottom, colA, rowA), 0.55f), facing);
    };
    for (u32 row = 0; row < quadRows; ++row) {
        for (u32 col = 0; col < quadCols; ++col) {
            const i32 c = static_cast<i32>(col);
            const i32 r = static_cast<i32>(row);
            if (!holds(c, r)) {
                continue;
            }
            out.quad(index(top, col, row), index(top, col + 1, row),
                     index(top, col + 1, row + 1), index(top, col, row + 1),
                     normal);
            out.quad(index(bottom, col, row), index(bottom, col + 1, row),
                     index(bottom, col + 1, row + 1),
                     index(bottom, col, row + 1), -normal);
            if (!holds(c, r - 1)) {
                edge(col, row, col + 1, row, Vec3 { 0.0f, 0.0f, side });
            }
            // Along the ridge the other slope closes a whole roof.
            if (row + 1 == quadRows ? (volume.leanTo || holed)
                                    : !holds(c, r + 1)) {
                edge(col, row + 1, col + 1, row + 1,
                     Vec3 { 0.0f, 0.0f, -side });
            }
            if (!holds(c - 1, r)) {
                edge(col, row, col, row + 1, Vec3 { -1.0f, 0.0f, 0.0f });
            }
            if (!holds(c + 1, r)) {
                edge(col + 1, row, col + 1, row + 1, Vec3 { 1.0f, 0.0f, 0.0f });
            }
        }
    }
    Slope slope;
    for (u32 col = 0; col < columns; ++col) {
        slope.ridge.push_back(index(top, col, vCount - 1));
    }
    slope.xLines = xLines;
    for (u32 col = 0; col < quadCols; ++col) {
        slope.kept.push_back(holds(static_cast<i32>(col),
                                   static_cast<i32>(quadRows) - 1)
                                 ? 1
                                 : 0);
        u8 open = 0;
        for (u32 row = 0; row < quadRows; ++row) {
            open |= holds(static_cast<i32>(col), static_cast<i32>(row)) ? 0 : 1;
        }
        slope.open.push_back(open);
    }
    return slope;
}

// The faces of a beam nobody can see, left out.
enum BeamSkip : u32 {
    Skip_None = 0,
    Skip_Start = 1,  // the cap at a
    Skip_End = 2,    // the cap at b
    Skip_Under = 4,  // the face along -rise (down, for a lying beam)
    Skip_Over = 8,   // the face along +rise
    Skip_Caps = Skip_Start | Skip_End,
    // A broken end: its four corners snapped off at uneven lengths, never
    // past where the whole beam ended.
    Break_Start = 16,
    Break_End = 32,
};

// A beam from a to b, cut along its length so it bends with the house.
void appendBeam(Builder& out, const Volume& volume, const Vec3& a,
                const Vec3& b, f32 width, f32 height, Part part,
                const Vec3& tint, bool stone = false, u32 skip = Skip_None,
                u32 minCuts = 1) {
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
    const u32 cuts = glm::max(
        minCuts, static_cast<u32>(std::ceil(length / volume.step)));
    const Vec3 corners[4] = { -side * (width * 0.5f) - rise * (height * 0.5f),
                              side * (width * 0.5f) - rise * (height * 0.5f),
                              side * (width * 0.5f) + rise * (height * 0.5f),
                              -side * (width * 0.5f) + rise * (height * 0.5f) };
    const Vec3 facings[4] = { -rise, side, rise, -side };
    const auto colorAt = [&](const Vec3& p) {
        return stone ? stoneColor(volume, p) : woodColor(volume, p) * tint;
    };
    // How far each corner of each end is snapped back: wood splinters
    // long, stone breaks short. One corner keeps the full length.
    Vec3 snapped[2][4] {};
    const u32 breakSalt =
        1100 + static_cast<u32>(static_cast<i32>(std::floor(
                   (a.x * 3.1f + a.y * 5.3f + a.z * 7.7f + b.x * 1.3f) * 10.0f)));
    for (u32 end = 0; end < 2; ++end) {
        if (!(skip & (end == 0 ? Break_Start : Break_End))) {
            continue;
        }
        const f32 thick = glm::max(width, height);
        const f32 most = glm::min(
            length * 0.45f, stone ? glm::min(thick * 0.6f, 0.4f)
                                  : glm::min(thick * 3.0f, 0.55f));
        const u32 whole =
            static_cast<u32>(hash01(volume.seed, breakSalt + end) * 3.99f);
        for (u32 k = 0; k < 4; ++k) {
            const f32 back =
                k == whole ? 0.0f
                           : most * (0.25f + 0.75f * hash01(volume.seed,
                                                            breakSalt + 10 +
                                                                end * 4 + k));
            snapped[end][k] = dir * (end == 0 ? back : -back);
        }
    }
    const auto corner = [&](u32 cut, u32 k) {
        const Vec3 centre =
            a + along * (static_cast<f32>(cut) / static_cast<f32>(cuts));
        return centre + corners[k] +
               (cut == 0 ? snapped[0][k]
                         : (cut == cuts ? snapped[1][k] : Vec3 { 0.0f }));
    };
    for (u32 face = 0; face < 4; ++face) {
        if ((face == 0 && (skip & Skip_Under)) ||
            (face == 2 && (skip & Skip_Over))) {
            continue;
        }
        u32 prev0 = 0, prev1 = 0;
        for (u32 k = 0; k <= cuts; ++k) {
            const Vec3 p0 = corner(k, face);
            const Vec3 p1 = corner(k, (face + 1) % 4);
            const u32 v0 = out.add(p0, colorAt(p0), part);
            const u32 v1 = out.add(p1, colorAt(p1), part);
            if (k > 0) {
                out.quad(prev0, prev1, v1, v0, facings[face]);
            }
            prev0 = v0;
            prev1 = v1;
        }
    }
    for (const f32 end : { 0.0f, 1.0f }) {
        if (skip & (end > 0.5f ? Skip_End : Skip_Start)) {
            continue;
        }
        u32 v[4];
        for (u32 k = 0; k < 4; ++k) {
            const Vec3 p = corner(end > 0.5f ? cuts : 0u, k);
            v[k] = out.add(p, colorAt(p) * 0.85f, part);
        }
        out.quad(v[0], v[1], v[2], v[3], end > 0.5f ? dir : -dir);
    }
}

// A thin slab standing in a wall's plane (a door leaf, a window's dark
// infill), both faces.
void appendPanel(Builder& out, const Wall& wall, f32 s0, f32 s1, f32 y0,
                 f32 y1, f32 offset, const Vec3& color, f32 step) {
    const vector<f32> sLines = gridLines({ s0, s1 }, step);
    const vector<f32> yLines = gridLines({ y0, y1 }, step);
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

// A heap of fallen stone: a low cone of two uneven rings, its foot sunk
// in the ground.
void appendMound(Builder& out, const Volume& volume, const Vec3& centre,
                 f32 radius, f32 height, u32 salt) {
    constexpr u32 kSides = 5;
    const u32 seed = volume.seed ^ 0x51a7e070u;
    const auto at = [&](const Vec3& p) {
        return out.add(p, stoneColor(volume, p), Part::Masonry);
    };
    const f32 turn = hash01(seed, salt) * 2.0f * kPi;
    const u32 apex =
        at(centre + Vec3 { signedHash(seed, salt + 1) * radius * 0.2f, height,
                           signedHash(seed, salt + 2) * radius * 0.2f });
    u32 mid[kSides];
    u32 foot[kSides];
    for (u32 k = 0; k < kSides; ++k) {
        const f32 angle = turn + 2.0f * kPi * static_cast<f32>(k) /
                                     static_cast<f32>(kSides);
        const f32 inner = radius * (0.5f + 0.22f * hash01(seed, salt + 10 + k));
        mid[k] = at(centre +
                    Vec3 { std::cos(angle) * inner,
                           height * (0.55f + 0.4f * hash01(seed, salt + 20 + k)),
                           std::sin(angle) * inner });
        const f32 between = angle + kPi / static_cast<f32>(kSides);
        const f32 outer = radius * (0.85f + 0.3f * hash01(seed, salt + 30 + k));
        foot[k] = at(centre + Vec3 { std::cos(between) * outer, -0.3f,
                                     std::sin(between) * outer });
    }
    for (u32 k = 0; k < kSides; ++k) {
        const u32 next = (k + 1) % kSides;
        out.triangle(apex, mid[k], mid[next], kUp);
        out.triangle(mid[k], foot[k], mid[next], kUp);
        out.triangle(mid[next], foot[k], foot[next], kUp);
    }
}

// The ageing of one volume, in its own frame: slow position fields,
// applied to every vertex of every part alike wherever parts touch — so
// a roof stays on its walls and a lintel in its opening however far the
// volume has settled.
Vec3 agedVolume(const Volume& volume, const Vec3& source, Part part,
                const Vec3& payload) {
    const f32 age = volume.age;
    if (age <= 0.0f) {
        return source;
    }
    Vec3 p = source;
    const f32 eave = volume.wallHeight;

    // Openings gone askew, their lintels bowed.
    for (const OpeningField& o : volume.openingFields) {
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
    for (u32 w = 0; w < 4; ++w) {
        const Wall& wall = volume.walls[w];
        if (!wall.built) {
            continue;
        }
        const Vec3 rel = source - wall.origin;
        const f32 s = glm::dot(rel, wall.tangent);
        const f32 across = glm::dot(rel, wall.outward);
        const f32 half = (wall.axisLength + volume.wallThickness) * 0.5f;
        if (std::abs(s) > half + 0.8f) {
            continue;
        }
        const f32 closeBy =
            1.0f - glm::smoothstep(volume.wallThickness * 0.9f,
                                   volume.wallThickness * 2.4f,
                                   std::abs(across));
        const f32 swell =
            0.45f + 0.55f * noise::value(volume.seed ^ (0x51a7e010u + w),
                                         s * 0.35f, 7.0f);
        p += wall.outward * (volume.wallBelly[w] * age *
                             std::sin(kPi * heightShare) * swell * closeBy);
    }
    // A wall is thicker at its foot: its outer face steps out, away from
    // the volume's middle. The direction comes from the PLACE, not from
    // the wall — at a corner the two walls' faces share their vertices'
    // positions and so move as one, and the corner stays shut.
    if (part == Part::WallOuter) {
        const f32 u = source.x / (volume.length * 0.5f + volume.wallThickness * 0.5f);
        const f32 w = source.z / (volume.depth * 0.5f + volume.wallThickness * 0.5f);
        const Vec2 away { u * u * u * u * u, w * w * w * w * w };
        const f32 size = glm::length(away);
        if (size > 1.0e-5f) {
            const Vec2 dir = away / size;
            p += Vec3 { dir.x, 0.0f, dir.y } *
                 (volume.batter * age * (1.0f - heightShare) *
                  (1.0f - heightShare));
        }
    }

    // The roof's slopes hollow between eave and ridge, and the eave line
    // wanders.
    if (part == Part::Roof) {
        const f32 side = payload.z;
        const Vec3 normal { 0.0f, volume.cosPitch, side * volume.sinPitch };
        const f32 ripple =
            0.5f + 0.5f * noise::value(volume.seed ^ 0x51a7e020u,
                                       source.x * 0.45f, side * 3.0f);
        p -= normal *
             (volume.panDepth * age * std::sin(kPi * payload.y) * ripple);
        const f32 toEave = (1.0f - payload.y) * (1.0f - payload.y);
        p.y += 0.06f * age * toEave *
               (noise::value(volume.seed ^ 0x51a7e021u, source.x * 0.7f,
                             side * 5.0f) *
                    2.0f -
                1.0f);
    }

    // The ridge sags into a saddle; the walls' tops follow a little. A
    // lean-to hangs from the wall it is built against: it barely sags.
    const f32 alongRidge = (source.x - volume.sagCentre) / volume.sagHalf;
    const f32 saddle = glm::max(0.0f, 1.0f - alongRidge * alongRidge);
    const f32 lift =
        glm::clamp((source.y + volume.sagBase - volume.sagFrom) /
                       glm::max(volume.sagTo - volume.sagFrom, 0.5f),
                   0.0f, 1.15f);
    p.y -= (volume.leanTo ? 0.015f : 0.05f) * volume.length * age * saddle *
           lift * lift;
    return p;
}

// What the whole building shares, in ITS frame: nothing is plumb — a
// slow wander of the fabric, held at the ground, and a lean. One field
// for every volume, so what was joined stays joined.
struct Settling {
    u32 seed { 1 };
    f32 age { 0.0f };
    f32 ruin { 0.0f };
    f32 height { 2.6f }; // the main body's eave
    f32 leanX { 0.0f };
    f32 leanZ { 0.0f };

    Vec3 apply(const Vec3& source) const {
        if (age <= 0.0f) {
            return source;
        }
        const f32 held =
            0.25f + 0.75f * glm::clamp(source.y / height, 0.0f, 1.0f);
        const Vec3 wander {
            noise::fbm3(seed ^ 0x51a7e030u, source, 1.0f / 4.2f, 2, 2.0f, 0.5f) -
                0.5f,
            (noise::fbm3(seed ^ 0x51a7e031u, source, 1.0f / 4.2f, 2, 2.0f,
                         0.5f) -
             0.5f) *
                0.4f,
            noise::fbm3(seed ^ 0x51a7e032u, source, 1.0f / 4.2f, 2, 2.0f, 0.5f) -
                0.5f
        };
        Vec3 p = source + wander * (0.22f * age * held);
        p.x += leanX * age * source.y;
        p.z += leanZ * age * source.y;
        return p;
    }
};

// The three meshes a building is merged into.
struct Meshes {
    Builder walls;
    Builder roof;
    Builder timber;
};

// A window on a wall, if its span is free: sizes drawn per opening,
// never a regular rhythm.
bool addWindow(const Volume& volume, Wall& wall, f32 centre, u32 salt,
               f32 scale) {
    const f32 width = (0.62f + 0.22f * hash01(volume.seed, salt)) * scale;
    const f32 height = (0.72f + 0.25f * hash01(volume.seed, salt + 1)) * scale;
    const f32 sill = glm::min(0.98f + 0.22f * hash01(volume.seed, salt + 2),
                              volume.wallHeight - 1.2f);
    const f32 top = glm::min(sill + height, volume.wallHeight - 0.35f);
    const f32 s0 = centre - width * 0.5f;
    const f32 s1 = centre + width * 0.5f;
    const f32 limit =
        wall.axisLength * 0.5f - volume.wallThickness * 0.5f - 0.4f;
    if (top - sill < 0.4f || s0 < -limit || s1 > limit) {
        return false;
    }
    for (const Vec2& taken : wall.taken) {
        if (s1 > taken.x - 0.35f && s0 < taken.y + 0.35f) {
            return false;
        }
    }
    for (const Opening& o : wall.openings) {
        if (s1 > o.s0 - 0.6f && s0 < o.s1 + 0.6f) {
            return false;
        }
    }
    wall.openings.push_back({ s0, s1, sill, top, false });
    return true;
}

bool addDoor(const Volume& volume, Wall& wall, f32 centre, u32 salt) {
    const f32 width = 0.88f + 0.16f * hash01(volume.seed, salt);
    const f32 top = glm::min(1.85f + 0.15f * hash01(volume.seed, salt + 1),
                             volume.wallHeight - 0.3f);
    const f32 s0 = centre - width * 0.5f;
    const f32 s1 = centre + width * 0.5f;
    for (const Vec2& taken : wall.taken) {
        if (s1 > taken.x - 0.35f && s0 < taken.y + 0.35f) {
            return false;
        }
    }
    wall.openings.push_back({ s0, s1, 0.0f, top, true });
    return true;
}

// Where a volume's door and windows go.
void layOutOpenings(Volume& volume) {
    const u32 seed = volume.seed;
    const f32 clear = volume.wallThickness * 0.5f + 0.45f; // from a corner
    Wall& front = volume.walls[0];
    Wall& back = volume.walls[1];
    const f32 frontHalf = front.axisLength * 0.5f - clear;

    switch (volume.kind) {
    case VolumeKind::Main: {
        // The façade: a door off-centre, a window or two where there is
        // room.
        const f32 doorCentre =
            signedHash(seed, 12) * glm::max(frontHalf - 1.2f, 0.0f) * 0.55f;
        addDoor(volume, front, doorCentre, 11);
        const Opening door = front.openings.back();
        const f32 leftRoom = door.s0 + frontHalf;
        const f32 rightRoom = frontHalf - door.s1;
        if (leftRoom > 1.5f) {
            addWindow(volume, front,
                      -frontHalf + leftRoom * (0.4f + 0.2f * hash01(seed, 21)),
                      22, 1.0f);
        }
        if (rightRoom > 1.5f) {
            addWindow(volume, front,
                      frontHalf - rightRoom * (0.4f + 0.2f * hash01(seed, 31)),
                      32, 1.0f);
        }
        // The back: fewer, smaller.
        const f32 backHalf = back.axisLength * 0.5f - clear;
        addWindow(volume, back, signedHash(seed, 41) * backHalf * 0.6f, 42,
                  0.85f);
        if (back.axisLength > 6.5f && hash01(seed, 45) > 0.4f) {
            addWindow(volume, back, signedHash(seed, 46) * backHalf * 0.7f, 47,
                      0.8f);
        }
        // The gable away from the chimney.
        addWindow(volume, volume.walls[2], signedHash(seed, 51) * 0.5f, 52,
                  0.8f);
        break;
    }
    case VolumeKind::Extension:
    case VolumeKind::Wing: {
        // Its free end, and one of its sides; sometimes its own door.
        addWindow(volume, volume.walls[2], signedHash(seed, 61) * 0.4f, 62,
                  0.85f);
        Wall& side = hash01(seed, 63) > 0.5f ? front : back;
        const f32 along = -frontHalf * 0.2f + signedHash(seed, 64) * 0.4f;
        if (hash01(seed, 65) > 0.6f) {
            addDoor(volume, side, along, 66);
        } else {
            addWindow(volume, side, along, 67, 0.85f);
        }
        break;
    }
    case VolumeKind::Upper: {
        // Small windows over the façade, one behind, one in the gable
        // away from the chimney.
        if (volume.wallHeight < 1.7f) {
            break; // too low a wall for a window: the gable's hatch serves
        }
        const u32 count = front.axisLength > 6.0f ? 3u : 2u;
        for (u32 k = 0; k < count; ++k) {
            const f32 share = (static_cast<f32>(k) + 0.5f) /
                              static_cast<f32>(count);
            addWindow(volume, front,
                      frontHalf * (share * 1.5f - 0.75f) +
                          signedHash(seed, 110 + k * 10) * 0.25f,
                      111 + k * 10, 0.85f);
        }
        const f32 backHalf = back.axisLength * 0.5f - clear;
        addWindow(volume, back, signedHash(seed, 141) * backHalf * 0.6f, 142,
                  0.8f);
        addWindow(volume, volume.walls[2], signedHash(seed, 151) * 0.4f, 152,
                  0.8f);
        break;
    }
    case VolumeKind::LeanTo:
        // A shed: one low door on its outer wall.
        addDoor(volume, front, signedHash(seed, 71) * frontHalf * 0.4f, 72);
        break;
    }

    u32 salt = 100;
    for (const Wall& wall : volume.walls) {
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
            volume.openingFields.push_back(field);
            salt += 7;
        }
    }
}

// Cuts every wall of a volume into its bands, and finds how high the
// ruin leaves each one standing.
void layOutBands(Volume& volume) {
    const bool crumbling = volume.ruin > 0.4f;
    for (Wall& wall : volume.walls) {
        if (!wall.built) {
            continue;
        }
        const f32 outerHalf = (wall.axisLength + volume.wallThickness) * 0.5f;
        vector<f32> marks { -outerHalf, outerHalf };
        for (const Opening& o : wall.openings) {
            marks.insert(marks.end(), { o.s0, o.s1 });
        }
        if (wall.sloped && !volume.leanTo) {
            marks.push_back(0.0f); // the peak
        }
        // A ruin's broken skyline is where its triangles go.
        wall.bandEdges = gridLines(
            marks, crumbling ? glm::min(volume.step, 1.2f) : volume.step);
        const size_t bands = wall.bandEdges.size() - 1;
        wall.bandTop.assign(bands, kWhole);
        wall.bandDip.clear();
        if (!crumbling) {
            continue;
        }
        const auto middle = [&](size_t k) {
            return (wall.bandEdges[k] + wall.bandEdges[k + 1]) * 0.5f;
        };
        // A wall comes down by courses.
        constexpr f32 kCourse = 0.3f;
        for (size_t k = 0; k < bands; ++k) {
            const f32 top =
                volume.standing(wall.origin + wall.tangent * middle(k));
            wall.bandTop[k] =
                top < 0.05f ? 0.0f
                            : (top >= kWhole
                                   ? kWhole
                                   : std::ceil(top / kCourse) * kCourse);
        }
        // An opening keeps its head while the wall stands well above it,
        // over it and on both sides; after that it is a notch down to its
        // sill, or to the ground for a door.
        for (Opening& o : wall.openings) {
            f32 around = kWhole;
            for (size_t k = 0; k < bands; ++k) {
                if (wall.bandEdges[k + 1] >= o.s0 - 0.01f &&
                    wall.bandEdges[k] <= o.s1 + 0.01f) {
                    around = glm::min(around, wall.bandTop[k]);
                }
            }
            o.broken = around < o.y1 + 0.25f;
            if (!o.broken) {
                continue;
            }
            for (size_t k = 0; k < bands; ++k) {
                if (middle(k) > o.s0 && middle(k) < o.s1) {
                    wall.bandTop[k] = glm::min(wall.bandTop[k], o.y0);
                }
            }
        }
        // Neighbours left at the same height are one band again: only a
        // step in the skyline, a standing opening's side or the peak of a
        // gable that still rises is worth a cut.
        vector<f32> kept { wall.bandEdges.front(), wall.bandEdges.back() };
        for (size_t k = 1; k < bands; ++k) {
            const f32 s = wall.bandEdges[k];
            bool needed = wall.bandTop[k - 1] != wall.bandTop[k];
            for (const Opening& o : wall.openings) {
                needed = needed ||
                         (!o.broken && (std::abs(s - o.s0) < 1.0e-3f ||
                                        std::abs(s - o.s1) < 1.0e-3f));
            }
            needed = needed ||
                     (wall.sloped && std::abs(s) < 1.0e-3f &&
                      glm::max(wall.bandTop[k - 1], wall.bandTop[k]) >
                          volume.wallHeight);
            if (needed) {
                kept.push_back(s);
            }
        }
        const vector<f32> fineEdges = wall.bandEdges;
        const vector<f32> fineTop = wall.bandTop;
        wall.bandEdges = gridLines(kept, volume.step);
        wall.bandTop.clear();
        for (size_t k = 0; k + 1 < wall.bandEdges.size(); ++k) {
            const f32 s = (wall.bandEdges[k] + wall.bandEdges[k + 1]) * 0.5f;
            size_t from = 0;
            while (from + 1 < fineTop.size() && fineEdges[from + 1] < s) {
                ++from;
            }
            wall.bandTop.push_back(fineTop[from]);
        }
        // A cropped band's top is not level: it crumbles away at one end,
        // toward its lower neighbour. Not over a standing opening (its
        // head needs the wall), not inside a notch (its sill is a course),
        // never below the eave for a band that still reaches it.
        const size_t count = wall.bandTop.size();
        const u32 wallSalt =
            900 + static_cast<u32>(&wall - &volume.walls[0]) * 211;
        wall.bandDip.assign(count * 2, 0.0f);
        for (size_t k = 0; k < count; ++k) {
            const f32 top = wall.bandTop[k];
            const f32 s0 = wall.bandEdges[k];
            const f32 s1 = wall.bandEdges[k + 1];
            bool plain = top < kWhole && top > 0.3f;
            for (const Opening& o : wall.openings) {
                plain = plain &&
                        (o.broken ? (s0 < o.s0 - 0.01f || s1 > o.s1 + 0.01f)
                                  : (s1 < o.s0 - 0.01f || s0 > o.s1 + 0.01f));
            }
            if (!plain) {
                continue;
            }
            const f32 before = k > 0 ? wall.bandTop[k - 1] : top;
            const f32 after = k + 1 < count ? wall.bandTop[k + 1] : top;
            const u32 salt =
                wallSalt + static_cast<u32>((s0 + s1) * 2.0f + 400.0f) * 5;
            const bool rightEnd = before == after
                                      ? hash01(volume.seed, salt) < 0.5f
                                      : after < before;
            const f32 lower = rightEnd ? after : before;
            f32 dip = 0.1f + 0.32f * hash01(volume.seed, salt + 1);
            if (lower < top) {
                dip = glm::min(dip, 0.7f * (top - lower));
            }
            dip = glm::min(dip, top * 0.45f);
            if (top >= volume.wallHeight) {
                dip = glm::min(dip, top - volume.wallHeight);
            }
            wall.bandDip[k * 2 + (rightEnd ? 1 : 0)] = dip;
        }
    }
}

// Builds one volume into the building's meshes: square in its own
// frame, aged there, then turned and shifted to its place.
void buildVolume(Meshes& meshes, Volume& volume, vector<Anchor>& anchors) {
    layOutOpenings(volume);
    layOutBands(volume);
    // The ageing draws: mostly out and hollow, sometimes the other way.
    for (u32 w = 0; w < 4; ++w) {
        const f32 draw = signedHash(volume.seed, 200 + w);
        // Boards belly less than stone, and a frame not at all: its
        // posts are straight timbers, the infill cannot pass them.
        volume.wallBelly[w] =
            (draw > -0.5f ? 1.0f : -0.6f) *
            (0.06f + 0.10f * hash01(volume.seed, 210 + w)) *
            (volume.framed ? 0.0f
                           : (volume.kind == VolumeKind::Upper ? 0.5f : 1.0f));
    }
    volume.panDepth = (hash01(volume.seed, 220) > 0.2f ? 1.0f : -0.5f) *
                      (0.07f + 0.09f * hash01(volume.seed, 221));
    if (!volume.sagShared) {
        volume.sagCentre = signedHash(volume.seed, 230) * volume.length * 0.14f;
        volume.sagFrom = 0.4f * volume.wallHeight;
        volume.sagTo = volume.ridgeHeight;
        volume.sagHalf = volume.length * 0.5f + volume.wallThickness * 0.5f;
    }

    Builder* builders[3] = { &meshes.walls, &meshes.roof, &meshes.timber };
    size_t first[3];
    for (u32 k = 0; k < 3; ++k) {
        first[k] = builders[k]->mesh.vertices.size();
    }
    Builder& walls = meshes.walls;
    Builder& roof = meshes.roof;
    Builder& timber = meshes.timber;
    const f32 halfLength = volume.length * 0.5f;

    for (u32 w = 0; w < 4; ++w) {
        if (volume.walls[w].built) {
            buildWall(walls, volume, w);
        }
    }
    // The plinth: a wider course of stone under every wall, carried
    // below the ground, broken only where a door steps through — there a
    // threshold stone lies instead.
    for (const Wall& wall : volume.walls) {
        if (!wall.built || volume.plinthHeight <= 0.0f) {
            continue;
        }
        const f32 reachS = (wall.axisLength + volume.wallThickness) * 0.5f +
                           volume.plinthProud;
        vector<Vec2> doors;
        for (const Opening& o : wall.openings) {
            if (o.door) {
                doors.push_back({ o.s0 - 0.03f, o.s1 + 0.03f });
            }
        }
        std::sort(doors.begin(), doors.end(),
                  [](const Vec2& a, const Vec2& b) { return a.x < b.x; });
        const f32 middle = (volume.plinthHeight - volume.foundationDepth) * 0.5f;
        const f32 tall = volume.plinthHeight + volume.foundationDepth;
        const f32 wide = volume.wallThickness + 2.0f * volume.plinthProud;
        walls.use(Layer_WallBlocks, Layer_WallMossy);
        f32 from = -reachS;
        const auto course = [&](f32 s0, f32 s1) {
            if (s1 - s0 > 0.05f) {
                appendBeam(walls, volume,
                           wall.origin + wall.tangent * s0 + kUp * middle,
                           wall.origin + wall.tangent * s1 + kUp * middle, wide,
                           tall, Part::Masonry, Vec3 { 1.0f }, true,
                           Skip_Under);
            }
        };
        for (const Vec2& door : doors) {
            course(from, door.x);
            // The threshold: a worn slab, proud of the wall outside.
            const Vec3 sill = wall.origin + wall.outward * 0.16f +
                              kUp * (0.04f - volume.foundationDepth * 0.5f);
            appendBeam(walls, volume, sill + wall.tangent * (door.x - 0.12f),
                       sill + wall.tangent * (door.y + 0.12f), wide + 0.34f,
                       volume.foundationDepth + 0.08f, Part::Masonry,
                       Vec3 { 1.0f }, true, Skip_Under);
            from = door.y;
        }
        course(from, reachS);
    }

    // Quoins: a pier of dressed stone at every free corner, proud of both
    // walls. It takes the walls' foot spread (Part::WallOuter), so the
    // wall never swallows it.
    if (volume.dressings && !volume.leanTo) {
        constexpr f32 kProud = 0.07f;
        const f32 size = volume.wallThickness + 0.12f;
        const f32 inset = volume.wallThickness * 0.5f + kProud - size * 0.5f;
        const f32 foot = glm::max(volume.plinthHeight - 0.05f, 0.0f);
        walls.use(Layer_WallBlocks, Layer_WallMossy);
        for (const f32 sx : { -1.0f, 1.0f }) {
            for (const f32 sz : { -1.0f, 1.0f }) {
                if (!volume.walls[sx < 0.0f ? 2 : 3].built ||
                    !volume.walls[sz < 0.0f ? 0 : 1].built) {
                    continue;
                }
                const Vec3 corner { sx * (halfLength + inset), 0.0f,
                                    sz * (volume.depth * 0.5f + inset) };
                // No higher than the lower of its two walls.
                const f32 stands = glm::min(
                    volume.walls[sx < 0.0f ? 2 : 3].standingAt(
                        sz * volume.depth * 0.5f),
                    volume.walls[sz < 0.0f ? 0 : 1].standingAt(sx * halfLength));
                const f32 top =
                    glm::min(volume.wallHeight - 0.12f, stands - 0.05f);
                if (top < foot + 0.3f) {
                    continue;
                }
                appendBeam(walls, volume, corner + kUp * foot,
                           corner + kUp * top, size, size, Part::WallOuter,
                           Vec3 { 1.0f }, true,
                           Skip_Start |
                               (top < volume.wallHeight - 0.13f ? Break_End
                                                                : Skip_None),
                           2);
            }
        }
    }

    f32 chimneyX = 0.0f;
    f32 chimneyZ = 0.0f;
    if (volume.chimney) {
        // Inside the far gable, clearing the ridge.
        chimneyX = halfLength - volume.wallThickness * 0.5f - 0.42f;
        chimneyZ = signedHash(volume.seed, 250) * volume.depth * 0.16f;
        const f32 full = volume.chimneyTop > 0.0f ? volume.chimneyTop
                                                  : volume.ridgeHeight + 0.95f;
        // A stack outlasts the walls round it, then comes down with the
        // last of them.
        const f32 stands = volume.standing(
            { chimneyX, 0.0f, chimneyZ },
            0.25f * glm::clamp((1.0f - volume.ruin) / 0.25f, 0.0f, 1.0f));
        const bool headed = stands >= full;
        const f32 top = headed ? full : glm::max(stands, 0.7f);
        walls.use(Layer_WallRough, Layer_WallRubble);
        appendBeam(walls, volume, { chimneyX, 0.0f, chimneyZ },
                   { chimneyX, top, chimneyZ }, 0.72f, 0.86f, Part::Masonry,
                   Vec3 { 1.0f }, true,
                   headed ? Skip_Caps : Skip_Start | Break_End);
        // A drip course under the head, the cap, and over the flue
        // either a pair of pots or a mitre of two leaning slabs.
        walls.use(Layer_WallBlocks, Layer_WallMossy);
        if (headed) {
            appendBeam(walls, volume, { chimneyX, top - 0.36f, chimneyZ },
                       { chimneyX, top - 0.26f, chimneyZ }, 0.84f, 0.98f,
                       Part::Masonry, Vec3 { 1.0f }, true);
            appendBeam(walls, volume, { chimneyX, top, chimneyZ },
                       { chimneyX, top + 0.14f, chimneyZ }, 0.9f, 1.04f,
                       Part::Masonry, Vec3 { 1.0f }, true);
        }
        const f32 head = top + 0.14f;
        if (!headed) {
            // Its head lies in the rubble.
        } else if (hash01(volume.seed, 251) < 0.5f) {
            walls.use(Layer_RoofTilesNew, Layer_RoofTilesMossy);
            for (const f32 side : { -1.0f, 1.0f }) {
                const f32 z = chimneyZ + side * 0.2f;
                const f32 tall = 0.26f + 0.12f * hash01(volume.seed,
                                                        side < 0.0f ? 252 : 253);
                appendBeam(walls, volume, { chimneyX, head, z },
                           { chimneyX, head + tall, z }, 0.22f, 0.22f,
                           Part::Masonry, Vec3 { 1.0f }, true, Skip_Start);
            }
        } else {
            walls.use(Layer_RoofSlates, Layer_RoofTilesMossy);
            for (const f32 side : { -1.0f, 1.0f }) {
                appendBeam(walls, volume,
                           { chimneyX, head, chimneyZ + side * 0.46f },
                           { chimneyX, head + 0.4f, chimneyZ + side * 0.02f },
                           0.8f, 0.06f, Part::Masonry, Vec3 { 1.0f }, true);
            }
        }
    }

    const f32 reach = volume.halfSpan + volume.overhang;
    const bool bare = volume.roofLoss() > 0.0f; // its cover is going
    Slope slopes[2]; // the -z slope, the +z one
    if (!volume.roofed || volume.roofLoss() >= 1.0f) {
        // A storey stands on it, or the ruin took it whole.
    } else if (volume.leanTo) {
        slopes[0] = buildSlope(roof, volume, -reach, volume.halfSpan);
    } else {
        slopes[0] = buildSlope(roof, volume, -reach, 0.0f);
        slopes[1] = buildSlope(roof, volume, reach, 0.0f);
        const Slope& front = slopes[0];
        const Slope& back = slopes[1];
        for (size_t col = 0; col + 1 < front.ridge.size(); ++col) {
            if (front.kept[col] != 0 && back.kept[col] != 0) {
                roof.quad(front.ridge[col], front.ridge[col + 1],
                          back.ridge[col + 1], back.ridge[col], kUp);
            }
        }
    }

    // What the walls shed lies at their feet, inside and out; once the
    // roof is down a few of its timbers lie on the floor.
    if (volume.level == 0 && volume.ruin > 0.4f) {
        walls.use(Layer_WallRubble, Layer_WallMossy);
        for (u32 w = 0; w < 4; ++w) {
            const Wall& wall = volume.walls[w];
            if (!wall.built) {
                continue;
            }
            // A heap or none every couple of metres along the wall.
            const f32 half = wall.axisLength * 0.5f;
            const u32 places =
                glm::max(1u, static_cast<u32>(wall.axisLength / 2.2f));
            for (u32 k = 0; k < places; ++k) {
                const u32 salt = 600 + w * 97 + k * 7;
                const f32 s = glm::mix(-half, half,
                                       (static_cast<f32>(k) + 0.2f +
                                        0.6f * hash01(volume.seed, salt + 3)) /
                                           static_cast<f32>(places));
                const f32 lost =
                    volume.wallHeight -
                    glm::min(wall.standingAt(s), volume.wallHeight);
                const f32 pick = hash01(volume.seed, salt);
                if (lost < 0.6f || pick > 0.6f) {
                    continue;
                }
                const f32 radius = 0.8f + 0.45f * std::sqrt(lost);
                appendMound(walls, volume,
                            wall.origin + wall.tangent * s +
                                wall.outward *
                                    ((pick < 0.25f ? -1.0f : 1.0f) *
                                     (volume.wallThickness * 0.5f +
                                      radius * 0.5f)),
                            radius, glm::min(0.25f + 0.16f * lost, 0.7f), salt);
                // A block or two that rolled clear of the heap, half sunk
                // and askew.
                for (u32 b = 0; b < 2; ++b) {
                    const u32 own = salt + 40 + b * 9;
                    if (hash01(volume.seed, own) > 0.55f) {
                        continue;
                    }
                    const f32 angle = hash01(volume.seed, own + 1) * 2.0f * kPi;
                    const Vec3 heading { std::cos(angle), 0.0f, std::sin(angle) };
                    const f32 away =
                        (pick < 0.25f ? -1.0f : 1.0f) *
                        (volume.wallThickness * 0.5f + 0.35f +
                         radius * (0.6f + 0.9f * hash01(volume.seed, own + 2)));
                    const Vec3 at =
                        wall.origin +
                        wall.tangent * (s + signedHash(volume.seed, own + 3) *
                                                radius) +
                        wall.outward * away;
                    const f32 size = 0.32f + 0.3f * hash01(volume.seed, own + 4);
                    appendBeam(walls, volume,
                               at - heading * (size * 0.6f) + kUp * 0.02f,
                               at + heading * (size * 0.6f) +
                                   kUp * (0.02f + size * 0.5f *
                                                      hash01(volume.seed, own + 5)),
                               size * 0.8f, size * 0.7f, Part::Masonry,
                               Vec3 { 1.0f }, true,
                               Skip_Under | Break_Start | Break_End);
                }
            }
        }
    }
    if (volume.level == 0 && volume.roofLoss() >= 1.0f && volume.ruin < 0.9f) {
        timber.use(Layer_Timber, Layer_PlanksPatch);
        const f32 hx = halfLength - volume.wallThickness * 0.5f - 0.3f;
        const f32 hz = volume.depth * 0.5f - volume.wallThickness * 0.5f - 0.3f;
        for (u32 k = 0; k < 3; ++k) {
            const u32 salt = 700 + k * 11;
            if (hash01(volume.seed, salt) > 0.7f) {
                continue;
            }
            const Vec3 from { signedHash(volume.seed, salt + 1) * hx, 0.09f,
                              signedHash(volume.seed, salt + 2) * hz };
            const f32 angle = hash01(volume.seed, salt + 3) * 2.0f * kPi;
            const f32 length = 1.6f + 1.6f * hash01(volume.seed, salt + 4);
            Vec3 to = from + Vec3 { std::cos(angle), 0.0f, std::sin(angle) } *
                                 length;
            to.x = glm::clamp(to.x, -hx, hx);
            to.z = glm::clamp(to.z, -hz, hz);
            to.y = 0.09f + 0.5f * hash01(volume.seed, salt + 5);
            appendBeam(timber, volume, from, to, 0.14f, 0.16f, Part::Timber,
                       Vec3 { 0.8f }, false, Break_Start | Break_End);
        }
    }

    // Timber: a ridge beam, rafter feet under the eaves, a lintel and a
    // sill per opening, the doors, the windows' dark infill.
    const f32 xMin = -(halfLength + volume.wallThickness * 0.5f +
                       volume.overhangEnds[0]);
    const f32 xMax =
        halfLength + volume.wallThickness * 0.5f + volume.overhangEnds[1];
    timber.use(Layer_Timber, Layer_PlanksPatch);
    if (volume.roofed && !volume.leanTo && volume.ruin < 0.5f) {
        appendBeam(timber, volume,
                   { xMin + 0.04f, volume.ridgeHeight - 0.13f, 0.0f },
                   { xMax - 0.04f, volume.ridgeHeight - 0.13f, 0.0f }, 0.18f,
                   0.22f, Part::Timber, Vec3 { 1.0f });
    }
    const u32 rafters =
        glm::max(2u, static_cast<u32>(std::round((xMax - xMin) / 1.6f)));
    for (const f32 side : { -1.0f, 1.0f }) {
        if (!volume.roofed || (volume.leanTo && side > 0.0f)) {
            continue;
        }
        for (u32 k = 0; k <= rafters; ++k) {
            const f32 x = glm::mix(xMin + 0.08f, xMax - 0.08f,
                                   static_cast<f32>(k) /
                                       static_cast<f32>(rafters));
            const f32 zIn = side * (volume.halfSpan - 0.35f);
            const f32 zOut = side * (volume.halfSpan + volume.overhang * 0.94f);
            if (bare && slopes[side < 0.0f ? 0 : 1].openAt(x)) {
                // The frame laid bare where the cover is gone: a whole
                // rafter, while both walls stand — the weakest go first.
                const f32 held =
                    0.6f * hash01(volume.seed, 400 + k) +
                    0.4f * (1.0f - volume.weakness({ x, 0.0f, 0.0f }));
                const bool walled =
                    volume.walls[0].standingAt(x) >= volume.wallHeight &&
                    (volume.leanTo ||
                     volume.walls[1].standingAt(x) >= volume.wallHeight);
                const f32 zRidge =
                    volume.leanTo ? volume.halfSpan - 0.05f : side * 0.06f;
                const f32 need = (volume.ruin - 0.15f) / 0.5f;
                if (!walled || held < need) {
                    // Snapped: for a while its foot still hangs on the
                    // wall plate, if that wall stands.
                    const u32 own = 440 + k * 2 + (side < 0.0f ? 0 : 1);
                    const bool footed =
                        volume.walls[volume.leanTo || side < 0.0f ? 0 : 1]
                            .standingAt(x) >= volume.wallHeight;
                    if (footed && held >= need - 0.35f &&
                        hash01(volume.seed, own) < 0.65f) {
                        const f32 zBreak =
                            glm::mix(zOut, zRidge,
                                     0.3f + 0.35f * hash01(volume.seed, own + 50));
                        appendBeam(timber, volume,
                                   { x, volume.roofUnderside(zOut) - 0.08f, zOut },
                                   { x, volume.roofUnderside(zBreak) - 0.08f,
                                     zBreak },
                                   0.1f, 0.14f, Part::Timber, Vec3 { 0.9f },
                                   false, Break_End);
                    }
                    continue;
                }
                appendBeam(timber, volume,
                           { x, volume.roofUnderside(zOut) - 0.08f, zOut },
                           { x, volume.roofUnderside(zRidge) - 0.08f, zRidge },
                           0.1f, 0.14f, Part::Timber, Vec3 { 0.9f });
                continue;
            }
            appendBeam(timber, volume,
                       { x, volume.roofUnderside(zIn) - 0.08f, zIn },
                       { x, volume.roofUnderside(zOut) - 0.08f, zOut }, 0.1f,
                       0.14f, Part::Timber, Vec3 { 0.9f }, false,
                       Skip_Start | Skip_Over);
        }
    }
    // A timber frame, showing on both faces of its walls: plates at the
    // foot and the head, posts at the corners, beside every opening and
    // wherever a bay grows wide, a brace in the end bays, a king post in
    // a gable.
    if (volume.framed) {
        const f32 across = volume.wallThickness + 0.07f;
        const f32 eave = volume.wallHeight;
        for (u32 w = 0; w < 4; ++w) {
            const Wall& wall = volume.walls[w];
            if (!wall.built) {
                continue;
            }
            const f32 half = (wall.axisLength + volume.wallThickness) * 0.5f;
            const bool alongX = std::abs(wall.tangent.x) > 0.5f;
            const auto on = [&](f32 s, f32 y) {
                return wall.origin + wall.tangent * s + kUp * y;
            };
            // An upright beam is sized along x then z.
            const auto post = [&](f32 s, f32 y0, f32 y1, u32 skip) {
                appendBeam(timber, volume, on(s, y0), on(s, y1),
                           alongX ? 0.16f : across, alongX ? across : 0.16f,
                           Part::Timber, Vec3 { 1.0f }, false, skip);
            };
            // What the ruin left of this wall.
            f32 highest = 0.0f;
            for (const f32 top : wall.bandTop) {
                highest = glm::max(highest, top);
            }
            if (highest < 0.3f) {
                continue;
            }
            const bool toEave = wall.lowest() >= eave;
            const bool untouched = wall.lowest() >= kWhole;
            const auto rail = [&](f32 s0, f32 y0, f32 s1, f32 y1, f32 tall,
                                  u32 skip) {
                appendBeam(timber, volume, on(s0, y0), on(s1, y1), across, tall,
                           Part::Timber, Vec3 { 1.0f }, false, skip);
            };
            rail(-half, 0.09f, half, 0.09f, 0.18f, Skip_Caps | Skip_Under);
            // The head plate shows in a gable; under an eave the roof
            // hides it.
            if (toEave && (wall.sloped || !volume.roofed || bare)) {
                rail(-half, eave - 0.09f, half, eave - 0.09f, 0.18f, Skip_Caps);
            }
            // The corner posts belong to the long walls; they stand proud
            // of the gable's face as of their own.
            const f32 corner = half - 0.08f + 0.035f;
            vector<f32> posts { -corner, corner };
            for (const Opening& o : wall.openings) {
                posts.insert(posts.end(), { o.s0 - 0.08f, o.s1 + 0.08f });
            }
            std::sort(posts.begin(), posts.end());
            const size_t marked = posts.size();
            for (size_t k = 0; k + 1 < marked; ++k) {
                const f32 gap = posts[k + 1] - posts[k];
                const bool inOpening = k % 2 == 1;
                if (inOpening || gap <= 2.4f) {
                    continue;
                }
                const u32 more = static_cast<u32>(std::ceil(gap / 2.4f)) - 1;
                for (u32 m = 1; m <= more; ++m) {
                    posts.push_back(posts[k] + gap * static_cast<f32>(m) /
                                                   static_cast<f32>(more + 1));
                }
            }
            for (size_t k = 0; k < posts.size(); ++k) {
                const bool atCorner = k == 0 || k == marked - 1;
                if (atCorner && !alongX) {
                    continue;
                }
                // A post stands as high as the wall it is in.
                const f32 top = glm::min(eave - 0.18f,
                                         wall.standingAt(posts[k]) - 0.03f);
                if (top > 0.6f) {
                    post(posts[k], 0.18f, top,
                         top < eave - 0.18f ? Skip_Start | Break_End
                                            : Skip_Caps);
                }
            }
            // Braces: from the foot of the bay up to the corner post.
            std::sort(posts.begin(), posts.end());
            for (const bool last : { false, true }) {
                const f32 at = last ? posts.back() : posts.front();
                const f32 next = last ? posts[posts.size() - 2] : posts[1];
                const f32 bay = std::abs(next - at);
                if (!toEave || bay < 0.8f ||
                    hash01(volume.seed, 290 + w * 2 + (last ? 1 : 0)) > 0.75f) {
                    continue;
                }
                const f32 toward = next > at ? 1.0f : -1.0f;
                rail(at + toward * (glm::min(bay, 1.3f) - 0.12f), 0.2f,
                     at + toward * 0.1f, eave - 0.3f, 0.13f, Skip_Caps);
            }
            if (untouched && wall.sloped && !volume.leanTo &&
                !volume.gableBoarded) {
                post(0.0f, eave, volume.roofUnderside(0.0f) - 0.1f, Skip_Caps);
            }
        }
    }
    // A boarded gable: a tie beam marks the eave line where the boards
    // begin, and the free gable may keep its loft hatch.
    if (volume.gableBoarded && volume.roofed && !volume.leanTo) {
        for (u32 w = 2; w < 4; ++w) {
            const Wall& wall = volume.walls[w];
            if (!wall.built || wall.lowest() < kWhole) {
                continue;
            }
            const f32 half = (wall.axisLength + volume.wallThickness) * 0.5f;
            const f32 eave = volume.wallHeight;
            timber.use(Layer_Timber, Layer_PlanksPatch);
            if (!volume.framed) {
                appendBeam(timber, volume,
                           wall.origin + wall.tangent * -half + kUp * eave,
                           wall.origin + wall.tangent * half + kUp * eave,
                           volume.wallThickness + 0.08f, 0.16f, Part::Timber,
                           Vec3 { 1.0f }, false, Skip_Caps);
            }
            const f32 hatchTop = glm::min(
                eave + 1.15f, volume.roofUnderside(0.42f) - 0.2f);
            if (w == 2 && hatchTop - eave > 0.75f && volume.ruin < 0.25f &&
                hash01(volume.seed, 277) < 0.6f) {
                timber.use(Layer_Planks, Layer_PlanksPatch);
                appendPanel(timber, wall, -0.36f, 0.36f, eave + 0.2f, hatchTop,
                            volume.wallThickness * 0.5f + 0.03f, kWood,
                            volume.step);
            }
        }
    }
    // The floor an upper storey stands on, and the joist ends that
    // carry its jetty.
    if (volume.kind == VolumeKind::Upper) {
        const f32 hx = halfLength + volume.wallThickness * 0.5f;
        const f32 hz = volume.halfSpan;
        timber.use(Layer_PlanksDark, Layer_Planks);
        // It fills the whole gap down to the walls that carry it and
        // bites into their tops: two storeys never bend quite alike.
        const bool floored = volume.ruin < 0.5f;
        if (floored) {
            appendBeam(timber, volume, { -hx, -0.14f, 0.0f },
                       { hx, -0.14f, 0.0f }, 2.0f * hz, 0.28f, Part::Timber,
                       Vec3 { 1.0f });
        } else {
            // The boards are gone: what joists are left span the walls
            // that still carry them.
            timber.use(Layer_Timber, Layer_PlanksPatch);
            const u32 joists =
                glm::max(2u, static_cast<u32>(std::round(2.0f * hx / 1.6f)));
            for (u32 k = 0; k <= joists; ++k) {
                const f32 x = glm::mix(-hx + 0.1f, hx - 0.1f,
                                       static_cast<f32>(k) /
                                           static_cast<f32>(joists));
                const bool carried =
                    volume.standing({ x, 0.0f, -hz + volume.jetty + 0.3f }) >
                        -0.25f &&
                    volume.standing({ x, 0.0f, hz - 0.3f }) > -0.25f;
                if (!carried || hash01(volume.seed, 420 + k) <
                                    (volume.ruin - 0.5f) / 0.35f) {
                    continue;
                }
                appendBeam(timber, volume, { x, -0.14f, -hz + 0.02f },
                           { x, -0.14f, hz - 0.02f }, 0.16f, 0.2f, Part::Timber,
                           Vec3 { 0.9f });
            }
        }
        if (floored && volume.jetty > 0.05f) {
            timber.use(Layer_Timber, Layer_PlanksPatch);
            const u32 joists =
                glm::max(2u, static_cast<u32>(std::round(2.0f * hx / 1.6f)));
            for (u32 k = 0; k <= joists; ++k) {
                const f32 x = glm::mix(-hx + 0.1f, hx - 0.1f,
                                       static_cast<f32>(k) /
                                           static_cast<f32>(joists));
                appendBeam(timber, volume, { x, -0.35f, -hz + 0.02f },
                           { x, -0.35f, -hz + volume.jetty + 0.3f }, 0.14f, 0.16f,
                           Part::Timber, Vec3 { 0.9f }, false,
                           Skip_End | Skip_Over);
            }
        }
    }
    // A prop: a wall that leans gets a timber set against it.
    if (volume.kind == VolumeKind::Main && volume.age > 0.45f &&
        volume.ruin < 0.4f && hash01(volume.seed, 280) < 0.45f) {
        const Wall& wall = volume.walls[1];
        const f32 first = hash01(volume.seed, 281) < 0.5f ? -1.0f : 1.0f;
        for (const f32 side : { first, -first }) {
            const f32 s = side * (wall.axisLength * 0.5f - 0.9f) *
                          (0.7f + 0.3f * hash01(volume.seed, 282));
            bool free = true;
            for (const Opening& o : wall.openings) {
                free = free && (s < o.s0 - 0.5f || s > o.s1 + 0.5f);
            }
            for (const Vec2& taken : wall.taken) {
                free = free && (s < taken.x || s > taken.y);
            }
            if (!free) {
                continue;
            }
            const Vec3 base = wall.origin + wall.tangent * s;
            const f32 face = volume.wallThickness * 0.5f;
            timber.use(Layer_Timber, Layer_PlanksPatch);
            appendBeam(timber, volume,
                       base + wall.outward * (face + 1.35f) - kUp * 0.15f,
                       base + wall.outward * (face + 0.03f) +
                           kUp * (volume.wallHeight * 0.74f),
                       0.15f, 0.15f, Part::Timber, Vec3 { 1.0f });
            break;
        }
    }

    const size_t firstAnchor = anchors.size();
    for (const Wall& wall : volume.walls) {
        const f32 facing = std::atan2(volume.turned(wall.outward).x,
                                      volume.turned(wall.outward).z);
        for (const Opening& o : wall.openings) {
            const f32 centre = (o.s0 + o.s1) * 0.5f;
            const auto on = [&](f32 s, f32 y) {
                return wall.origin + wall.tangent * s + kUp * y;
            };
            // What goes first: the leaf and the glazing, by their own
            // draw; the lintel with the wall over it.
            const u32 fate = 500 + static_cast<u32>(anchors.size()) * 3;
            const bool hung =
                !o.broken &&
                volume.ruin < 0.1f + 0.22f * hash01(volume.seed, fate);
            if (o.broken) {
                // No lintel left to carry.
            } else if (volume.dressings && volume.stoneLintels) {
                walls.use(Layer_WallBlocks, Layer_WallMossy);
                appendBeam(walls, volume, on(o.s0 - 0.28f, o.y1 + 0.1f),
                           on(o.s1 + 0.28f, o.y1 + 0.1f),
                           volume.wallThickness + 0.1f, 0.22f, Part::Masonry,
                           Vec3 { 1.0f }, true, Skip_Caps);
            } else {
                appendBeam(timber, volume, on(o.s0 - 0.28f, o.y1 + 0.1f),
                           on(o.s1 + 0.28f, o.y1 + 0.1f),
                           volume.wallThickness + 0.1f, 0.22f, Part::Timber,
                           Vec3 { 1.0f }, false, Skip_Caps);
            }
            if (volume.dressings) {
                // The jambs: dressed stone astride each side of the
                // opening, proud of both faces. An upright beam is sized
                // along x then z, whichever way its wall runs.
                const bool alongX = std::abs(wall.tangent.x) > 0.5f;
                const f32 across = volume.wallThickness + 0.1f;
                walls.use(Layer_WallBlocks, Layer_WallMossy);
                for (const f32 s : { o.s0 - 0.09f, o.s1 + 0.09f }) {
                    const f32 top =
                        glm::min(o.y1 - 0.01f, wall.standingAt(s) - 0.03f);
                    if (top < o.y0 + 0.25f) {
                        continue;
                    }
                    appendBeam(walls, volume, on(s, o.y0), on(s, top),
                               alongX ? 0.24f : across, alongX ? across : 0.24f,
                               Part::WallOuter, Vec3 { 1.0f }, true,
                               o.broken ? Skip_Start | Break_End : Skip_Caps);
                }
            }
            if (o.door) {
                if (hung) {
                    timber.use(Layer_Planks, Layer_PlanksPatch);
                    appendPanel(timber, wall, o.s0, o.s1, o.y0, o.y1,
                                volume.wallThickness * 0.5f - 0.2f,
                                kWood * 1.15f, volume.step);
                }
                timber.use(Layer_Timber, Layer_PlanksPatch);
                anchors.push_back(
                    { Anchor::Kind::Door,
                      on(centre, 0.0f) +
                          wall.outward * (volume.wallThickness * 0.5f + 0.6f),
                      facing });
            } else {
                const bool silled =
                    glm::min(wall.standingAt(centre),
                             glm::min(wall.standingAt(o.s0 - 0.09f),
                                      wall.standingAt(o.s1 + 0.09f))) >=
                    o.y0 - 0.01f;
                if (!silled) {
                    // The wall is down past its sill.
                } else if (volume.dressings) {
                    // The sill: a slab of stone standing out under the
                    // window, wider than its jambs.
                    const Vec3 out = wall.outward * 0.07f;
                    walls.use(Layer_WallBlocks, Layer_WallMossy);
                    appendBeam(walls, volume,
                               on(o.s0 - 0.3f, o.y0 - 0.065f) + out,
                               on(o.s1 + 0.3f, o.y0 - 0.065f) + out,
                               volume.wallThickness + 0.26f, 0.13f,
                               Part::WallOuter, Vec3 { 1.0f }, true);
                } else {
                    appendBeam(timber, volume, on(o.s0 - 0.12f, o.y0 - 0.05f),
                               on(o.s1 + 0.12f, o.y0 - 0.05f),
                               volume.wallThickness + 0.14f, 0.1f, Part::Timber,
                               Vec3 { 0.95f });
                }
                const f32 middle = (o.y0 + o.y1) * 0.5f;
                if (hung) {
                    timber.use(kGlassLayer, kGlassLayer);
                    appendPanel(timber, wall, o.s0, o.s1, o.y0, o.y1, 0.0f,
                                kPane, volume.step);
                    timber.use(Layer_Timber, Layer_PlanksPatch);
                    // A cross of glazing bars in front of the dark.
                    const Vec3 proud = wall.outward * 0.06f;
                    appendBeam(timber, volume, on(centre, o.y0) + proud,
                               on(centre, o.y1) + proud, 0.06f, 0.06f,
                               Part::Timber, Vec3 { 0.85f }, false, Skip_Caps);
                    appendBeam(timber, volume, on(o.s0, middle) + proud,
                               on(o.s1, middle) + proud, 0.06f, 0.06f,
                               Part::Timber, Vec3 { 0.85f }, false, Skip_Caps);
                }
                anchors.push_back(
                    { Anchor::Kind::Window,
                      on(centre, middle) +
                          wall.outward * (volume.wallThickness * 0.5f),
                      facing });
            }
        }
    }
    if (volume.chimney) {
        anchors.push_back({ Anchor::Kind::Hearth,
                            { chimneyX - 0.7f, 0.0f, chimneyZ },
                            std::atan2(volume.turned({ -1.0f, 0.0f, 0.0f }).x,
                                       volume.turned({ -1.0f, 0.0f, 0.0f }).z) });
    }

    // Aged in its own frame, then set in its place.
    for (u32 k = 0; k < 3; ++k) {
        Builder& builder = *builders[k];
        for (size_t i = first[k]; i < builder.mesh.vertices.size(); ++i) {
            Vec3& position = builder.mesh.vertices[i].position;
            position = volume.toBuilding(
                agedVolume(volume, position, builder.part[i], builder.aux[i]));
        }
    }
    for (size_t i = firstAnchor; i < anchors.size(); ++i) {
        const f32 ground = anchors[i].position.y;
        Vec3 moved =
            agedVolume(volume, anchors[i].position, Part::Timber, Vec3 { 0.0f });
        if (anchors[i].kind != Anchor::Kind::Window) {
            moved.y = ground;
        }
        anchors[i].position = volume.toBuilding(moved);
    }
}

// Settles a mesh with the rest of the building, then gives it the
// normals of its bent surfaces (smooth across a face's shared vertices,
// sharp where vertices were split).
void finish(Builder& builder, const Settling& settling) {
    render::MeshData& mesh = builder.mesh;
    // What the ruin took left vertices no triangle uses: dropped, so the
    // mesh and its bounds are what stands.
    {
        vector<u32> remap(mesh.vertices.size(), ~0u);
        for (const u32 index : mesh.indices) {
            remap[index] = 0;
        }
        u32 next = 0;
        for (size_t i = 0; i < remap.size(); ++i) {
            if (remap[i] != 0) {
                continue;
            }
            mesh.vertices[next] = mesh.vertices[i];
            builder.part[next] = builder.part[i];
            builder.layers[next] = builder.layers[i];
            remap[i] = next++;
        }
        mesh.vertices.resize(next);
        for (u32& index : mesh.indices) {
            index = remap[index];
        }
    }
    // Open to the sky, the inside of a wall is lit and rained on.
    const f32 open = glm::clamp((settling.ruin - 0.05f) / 0.4f, 0.0f, 1.0f);
    const f32 wet = glm::max(settling.age, settling.ruin);
    for (render::MeshVertex& v : mesh.vertices) {
        v.position = settling.apply(v.position);
        v.normal = Vec3 { 0.0f };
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
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        render::MeshVertex& v = mesh.vertices[i];
        const f32 length = glm::length(v.normal);
        v.normal = length > 1.0e-8f ? v.normal / length : kUp;
        // What the shader reads (shaders/building.frag): the two material
        // layers in the uv, and in the colour the channels only the
        // generator can know — a baked shade, where repairs gather, how
        // damp the place is (the foot of a wall, the wall under an eave,
        // a roof).
        v.uv = builder.layers[i];
        const Vec3& p = v.position;
        const Part part = builder.part[i];
        const f32 shade =
            part == Part::WallInner ? glm::mix(0.7f, 1.0f, open) : 1.0f;
        // A roof is mended here and there; a wall shows its other
        // material wherever the first one fell.
        const bool roofing = part == Part::Roof;
        const f32 repairs =
            noise::smoothstep01(roofing ? 0.64f : 0.32f, roofing ? 0.8f : 0.72f,
                                noise::fbm3(settling.seed ^ 0x51a7e040u, p,
                                            1.0f / 3.0f, 2, 2.0f, 0.5f)) *
            (0.35f + 0.65f * settling.age);
        const f32 foot = 1.0f - noise::smoothstep01(0.1f, 1.5f, p.y);
        const f32 seep = noise::fbm3(settling.seed ^ 0x51a7e041u, p,
                                     1.0f / 2.2f, 2, 2.0f, 0.5f);
        f32 damp = foot;
        if (part == Part::Roof) {
            damp = glm::max(damp, 0.3f + 0.7f * seep);
        } else if (part == Part::Timber) {
            damp = glm::max(damp, 0.35f * seep);
        } else {
            // Under the eaves the water runs down the wall.
            const f32 underEave = noise::smoothstep01(
                settling.height - 1.1f, settling.height - 0.1f, p.y);
            damp = glm::max(damp, underEave * noise::smoothstep01(0.35f, 0.7f,
                                                                  seep));
        }
        damp *= 0.4f + 0.6f * wet;
        v.color = Vec3 { shade, glm::clamp(repairs, 0.0f, 1.0f),
                         glm::clamp(damp, 0.0f, 1.0f) };
    }
}

Volume makeVolume(VolumeKind kind, u32 seed, const BuildingParams& bp,
                  f32 thicknessShare) {
    Volume volume;
    volume.kind = kind;
    volume.seed = seed;
    volume.age = glm::clamp(bp.age, 0.0f, 1.0f);
    volume.wallThickness = bp.wallThickness * thicknessShare;
    // Each volume was founded in its own time: its plinth has its own
    // height and its own step out.
    volume.plinthHeight =
        bp.plinthHeight > 0.0f
            ? bp.plinthHeight * (0.7f + 0.6f * hash01(seed, 261))
            : 0.0f;
    volume.plinthProud = 0.09f + 0.07f * hash01(seed, 262);
    volume.foundationDepth = glm::max(bp.foundationDepth, 0.0f);
    volume.step = glm::clamp(bp.meshStep, 1.2f, 6.0f);
    volume.dressings = bp.dressings;
    // The materials: the building's own for its main body; what was
    // built on later mostly follows it, sometimes not.
    const u32 from = (kind == VolumeKind::Main || hash01(seed, 271) < 0.65f)
                         ? bp.seed
                         : seed;
    const f32 wall = hash01(from, 272);
    if (wall < 0.40f) {
        volume.wallMain = Layer_WallRubble;
        volume.wallRepair = Layer_WallRough;
    } else if (wall < 0.62f) {
        volume.wallMain = Layer_WallRough;
        volume.wallRepair = Layer_WallRubble;
    } else if (wall < 0.86f) {
        // Rendered once: the plaster has fallen in places.
        volume.wallMain = Layer_Plaster;
        volume.wallRepair = Layer_WallRubble;
    } else {
        volume.wallMain = Layer_PlasterWorn;
        volume.wallRepair = Layer_WallRough;
    }
    volume.stoneLintels = hash01(from, 275) < 0.35f;
    // The gables: the wall's own stuff, or boards from the eave up.
    volume.gableBoarded =
        kind != VolumeKind::LeanTo &&
        (bp.woodenGables >= 0 ? bp.woodenGables > 0
                              : hash01(from, 276) < 0.3f);
    volume.gableMain = volume.gableBoarded ? Layer_PlanksDark : volume.wallMain;
    volume.gableRepair = volume.gableBoarded ? Layer_Planks : volume.wallRepair;
    const f32 roof = hash01(from, 273);
    if (kind == VolumeKind::LeanTo && hash01(seed, 274) < 0.5f) {
        volume.roofMain = Layer_PlanksDark;
        volume.roofRepair = Layer_PlanksPatch;
    } else if (roof < 0.58f) {
        // Tiles are the rule; slates and thatch the exception.
        volume.roofMain = Layer_RoofTiles;
        volume.roofRepair = Layer_RoofTilesNew;
    } else if (roof < 0.80f) {
        volume.roofMain = Layer_RoofTilesMossy;
        volume.roofRepair = Layer_RoofTiles;
    } else if (roof < 0.91f) {
        volume.roofMain = Layer_RoofSlates;
        volume.roofRepair = Layer_RoofTilesMossy;
    } else {
        volume.roofMain = Layer_RoofThatch;
        volume.roofRepair = Layer_PlanksDark;
    }
    return volume;
}

// Turns a volume by quarter turns and sets its centre.
void setPlace(Volume& volume, i32 quarterTurns, const Vec3& centre) {
    const f32 angle = static_cast<f32>(quarterTurns) * kPi * 0.5f;
    volume.turnCos = std::round(std::cos(angle));
    volume.turnSin = std::round(std::sin(angle));
    volume.shift = centre;
}

} // namespace

BuildingBake bakeBuilding(const BuildingParams& input) {
    BuildingParams bp = input;
    bp.length = glm::max(bp.length, 3.0f);
    bp.depth = glm::max(bp.depth, 2.8f);
    bp.wallHeight = glm::max(bp.wallHeight, 2.1f);
    bp.wallThickness = glm::clamp(bp.wallThickness, 0.3f, 1.2f);
    const f32 age = glm::clamp(bp.age, 0.0f, 1.0f);
    const f32 pitch = glm::radians(glm::clamp(bp.roofPitchDeg, 20.0f, 65.0f));
    const u32 seed = bp.seed;

    // The main body.
    vector<Volume> volumes;
    {
        Volume main = makeVolume(VolumeKind::Main, seed, bp, 1.0f);
        main.length = bp.length;
        main.depth = bp.depth;
        main.wallHeight = bp.wallHeight;
        main.overhang = bp.roofOverhang;
        main.overhangEnds[0] = main.overhangEnds[1] = bp.roofOverhang;
        main.chimney = true;
        main.setPitch(pitch);
        main.frame();
        volumes.push_back(main);
    }
    const f32 halfLength = bp.length * 0.5f;
    const f32 halfDepth = bp.depth * 0.5f;
    const f32 mainEave = bp.wallHeight;
    const f32 mainTan = volumes[0].tanPitch;
    const f32 mainRidge = volumes[0].ridgeHeight;

    // What was built onto it since: a lower extension in line with it,
    // a wing or a lean-to behind, a lean-to against the chimney's gable.
    const u32 wanted =
        bp.wings >= 0 ? static_cast<u32>(glm::min(bp.wings, 3))
                      : (hash01(seed, 300) < 0.22f
                             ? 0u
                             : (hash01(seed, 300) < 0.68f ? 1u : 2u));
    u32 order[3] = { 0, 1, 2 };
    for (u32 k = 2; k > 0; --k) { // a seeded shuffle of the three places
        std::swap(order[k], order[static_cast<u32>(hash01(seed, 301 + k) *
                                                   static_cast<f32>(k + 1)) %
                                (k + 1)]);
    }
    for (u32 pick = 0; pick < wanted; ++pick) {
        const u32 place = order[pick];
        const u32 vseed = core::hashU32(seed ^ (0x8a11f00du + place));
        if (place == 0) {
            // In line with the body, off its -x gable: shorter, narrower,
            // lower, its roof running into the gable.
            Volume v = makeVolume(VolumeKind::Extension, vseed, bp, 0.9f);
            v.length = 2.6f + 2.2f * hash01(vseed, 1);
            v.depth = bp.depth * (0.6f + 0.25f * hash01(vseed, 2));
            v.wallHeight = glm::max(mainEave - 0.2f - 0.4f * hash01(vseed, 3),
                                    2.0f);
            v.overhang = bp.roofOverhang * 0.85f;
            v.overhangEnds[0] = bp.roofOverhang * 0.85f;
            v.overhangEnds[1] = 0.0f;
            v.setPitch(pitch);
            v.walls[3].built = false;
            v.frame();
            v.walls[3].built = false;
            v.carried = 0.2f;
            // Flush with the façade, the back, or between.
            const f32 slack = halfDepth - v.depth * 0.5f;
            const f32 across = slack * (hash01(vseed, 4) < 0.4f
                                            ? -1.0f
                                            : (hash01(vseed, 4) < 0.7f ? 1.0f
                                                                       : 0.0f));
            setPlace(v, 0,
                     { -halfLength - v.length * 0.5f + v.carried, 0.0f, across });
            volumes[0].walls[2].taken.push_back(
                { across - v.depth * 0.5f - 0.3f, across + v.depth * 0.5f + 0.3f });
            volumes.push_back(v);
        } else if (place == 1 && hash01(vseed, 9) < 0.6f) {
            // A wing behind, at right angles: an L or a T. Its ridge
            // runs into the body's roof, so it is carried in until it
            // meets the slope.
            Volume v = makeVolume(VolumeKind::Wing, vseed, bp, 0.95f);
            v.depth = glm::min(3.4f + 1.4f * hash01(vseed, 2), bp.length - 1.0f);
            v.wallHeight = glm::max(mainEave - 0.35f * hash01(vseed, 3), 2.0f);
            v.setPitch(pitch);
            v.depth = glm::max(v.depth, 2.8f);
            const f32 ridge =
                v.wallHeight + (v.depth + v.wallThickness) * 0.5f * v.tanPitch;
            // Never higher than the body's own ridge.
            if (ridge > mainRidge - 0.25f) {
                v.wallHeight -= ridge - (mainRidge - 0.25f);
            }
            const f32 wingRidge =
                v.wallHeight + (v.depth + v.wallThickness) * 0.5f * v.tanPitch;
            const f32 carried =
                glm::clamp((wingRidge - mainEave) / mainTan + 0.5f, 0.5f,
                           halfDepth + 0.3f);
            const f32 outward = 2.8f + 2.4f * hash01(vseed, 1);
            v.length = outward + carried;
            v.carried = carried;
            v.overhang = bp.roofOverhang * 0.85f;
            v.overhangEnds[0] = bp.roofOverhang * 0.85f;
            v.overhangEnds[1] = 0.0f;
            v.frame();
            v.walls[3].built = false;
            const f32 slack =
                glm::max(halfLength - v.depth * 0.5f - 0.2f, 0.0f);
            const f32 along = slack * (hash01(vseed, 4) < 0.7f
                                           ? (hash01(vseed, 5) < 0.5f ? -1.0f
                                                                      : 1.0f)
                                           : signedHash(vseed, 6) * 0.4f);
            // Its +x end points back at the body.
            setPlace(v, 1,
                     { along, 0.0f, halfDepth + v.length * 0.5f - carried });
            volumes[0].walls[1].taken.push_back(
                { along - v.depth * 0.5f - 0.4f, along + v.depth * 0.5f + 0.4f });
            volumes.push_back(v);
        } else {
            // A lean-to: against the back wall, or against the
            // chimney's gable.
            const bool behind = place == 1;
            Volume v = makeVolume(VolumeKind::LeanTo, vseed, bp, 0.8f);
            v.leanTo = true;
            v.depth = 1.9f + 0.9f * hash01(vseed, 2);
            const f32 room = (behind ? bp.length : bp.depth) - 0.6f;
            v.length = glm::clamp(2.6f + 2.6f * hash01(vseed, 1), 2.2f, room);
            v.wallHeight = 1.75f + 0.2f * hash01(vseed, 3);
            // Under the body's eave, whatever its depth.
            const f32 rise = glm::max(mainEave - 0.2f - v.wallHeight, 0.35f);
            v.setPitch(std::atan(rise / (v.depth + v.wallThickness)));
            v.overhang = bp.roofOverhang * 0.7f;
            v.overhangEnds[0] = v.overhangEnds[1] = bp.roofOverhang * 0.5f;
            v.frame();
            v.walls[1].built = false;
            const f32 out = (behind ? halfDepth : halfLength) +
                            bp.wallThickness * 0.5f + v.halfSpan - 0.04f;
            const f32 slack =
                glm::max(((behind ? bp.length : bp.depth) - v.length) * 0.5f -
                             0.2f,
                         0.0f);
            const f32 along = slack * signedHash(vseed, 4);
            if (behind) {
                setPlace(v, 2, { along, 0.0f, out });
                volumes[0].walls[1].taken.push_back(
                    { along - v.length * 0.5f - 0.4f,
                      along + v.length * 0.5f + 0.4f });
            } else {
                setPlace(v, -1, { out, 0.0f, along });
            }
            volumes.push_back(v);
        }
    }

    // Storeys on the main body: lighter than the stone below, each
    // jettied over the façade and set down a little askew.
    const u32 storeys =
        bp.storeys >= 0
            ? static_cast<u32>(glm::clamp(bp.storeys, 1, 3))
            : (hash01(seed, 320) < 0.35f
                   ? (hash01(seed, 321) < 0.25f ? 3u : 2u)
                   : 1u);
    // The wooden part under the roof: the top storey of three, or a
    // loft added over one or two.
    const f32 loft = bp.loftHeight < 0.0f
                         ? (hash01(seed, 322) < 0.2f
                                ? 0.6f + 1.8f * hash01(seed, 323)
                                : 0.0f)
                         : (bp.loftHeight > 0.0f
                                ? glm::clamp(bp.loftHeight, 0.4f, 4.0f)
                                : 0.0f);
    const bool woodenTop = storeys == 3 || loft > 0.0f;
    const u32 levels = storeys + (storeys < 3 && loft > 0.0f ? 1u : 0u);
    if (levels > 1) {
        constexpr f32 kFloor = 0.22f; // joists and boards
        bool extended = false;
        for (const Volume& v : volumes) {
            extended = extended || v.kind == VolumeKind::Extension;
        }
        // What the next storey stands on: its outer size, its middle,
        // the height of its walls' heads.
        f32 outerDepth = bp.depth + bp.wallThickness;
        f32 outerLength = bp.length + bp.wallThickness;
        f32 middleX = 0.0f;
        f32 middleZ = 0.0f;
        f32 head = mainEave;
        size_t below = 0;
        vector<size_t> stack { 0 };
        for (u32 level = 1; level < levels; ++level) {
            const bool top = level + 1 == levels;
            const u32 useed = core::hashU32(seed ^ (0x5707e7a1u + level - 1));
            Volume up = makeVolume(VolumeKind::Upper, useed, bp, 1.0f);
            up.level = level;
            up.wallThickness = 0.22f;
            up.plinthHeight = 0.0f;
            up.dressings = false;
            up.batter = 0.0f;
            // 0 a timber frame, 1 boards, 2 a lime render. The wooden
            // part under the roof is of wood; otherwise the first storey
            // is the caller's to choose, and a storey that carries
            // another is rendered more often.
            const f32 draw = hash01(useed, 1);
            i32 style = 0;
            if (level == 1 && bp.upperWalls >= 0) {
                style = glm::min(bp.upperWalls, 2);
            }
            if (top && woodenTop) {
                style = draw < 0.7f ? 1 : 0;
            } else if (level == 1 && bp.upperWalls >= 0) {
                // The caller's choice stands.
            } else if (!top) {
                style = draw < 0.3f ? 0 : (draw < 0.4f ? 1 : 2);
            } else {
                style = draw < 0.45f ? 0 : (draw < 0.7f ? 1 : 2);
            }
            up.framed = style == 0;
            up.jetty = level == 1 ? 0.28f + 0.22f * hash01(useed, 2)
                                  : 0.14f + 0.16f * hash01(useed, 2);
            const f32 jettyEnd =
                !extended && hash01(useed, 3) < 0.4f ? 0.2f : 0.0f;
            // Outer face to outer face it covers what carries it, plus
            // its jetties.
            outerDepth += up.jetty;
            outerLength += jettyEnd;
            middleX -= jettyEnd * 0.5f;
            middleZ -= up.jetty * 0.5f;
            up.depth = outerDepth - up.wallThickness;
            up.length = outerLength - up.wallThickness;
            up.wallHeight = (level == 1 ? 2.0f : 1.85f) +
                            (level == 1 ? 0.35f : 0.25f) * hash01(useed, 4);
            if (top && woodenTop && loft > 0.0f) {
                up.wallHeight = loft;
            }
            up.overhang = bp.roofOverhang;
            up.overhangEnds[0] = up.overhangEnds[1] = bp.roofOverhang;
            up.setPitch(pitch);
            up.frame();
            if (style == 1) {
                up.wallMain = Layer_Planks;
                up.wallRepair = Layer_PlanksPatch;
            } else {
                up.wallMain = hash01(useed, 6) < 0.6f ? Layer_Plaster
                                                      : Layer_PlasterWorn;
                up.wallRepair = up.wallMain == Layer_Plaster ? Layer_PlasterWorn
                                                             : Layer_Plaster;
            }
            // The attic over a storey is boarded more often than not.
            up.gableBoarded = bp.woodenGables >= 0 ? bp.woodenGables > 0
                                                   : hash01(useed, 9) < 0.6f;
            // A wooden part is wood to the ridge.
            up.gableBoarded = up.gableBoarded || (top && woodenTop);
            up.gableMain = up.gableBoarded ? Layer_PlanksDark : up.wallMain;
            up.gableRepair = up.gableBoarded ? Layer_Planks : up.wallRepair;
            up.roofMain = volumes[0].roofMain;
            up.roofRepair = volumes[0].roofRepair;
            up.walls[1].taken = volumes[0].walls[1].taken;
            up.walls[2].taken = volumes[0].walls[2].taken;
            const f32 base = head + kFloor;
            const f32 askew = signedHash(useed, 5) * 0.02f * age;
            up.turnCos = std::cos(askew);
            up.turnSin = std::sin(askew);
            up.shift = { middleX + signedHash(useed, 7) * 0.06f * age, base,
                         middleZ + signedHash(useed, 8) * 0.04f * age };
            up.sagBase = base;

            Volume& carrier = volumes[below];
            carrier.roofed = false;
            carrier.walls[2].sloped = false;
            carrier.walls[3].sloped = false;
            head = base + up.wallHeight;
            below = volumes.size();
            stack.push_back(below);
            volumes.push_back(up);
        }
        // One chimney through them all, one saddle for the stack.
        const Volume& crown = volumes[below];
        const f32 ridge = crown.sagBase + crown.ridgeHeight;
        volumes[0].chimneyTop = ridge + 0.95f;
        for (const size_t index : stack) {
            Volume& v = volumes[index];
            v.sagShared = true;
            v.sagCentre = signedHash(seed, 230) * bp.length * 0.14f;
            v.sagFrom = 0.4f * mainEave;
            v.sagTo = ridge;
            v.sagHalf = halfLength + bp.wallThickness * 0.5f;
        }
    }

    // The ruin: one field for every volume, so the building falls as one.
    const f32 ruin = glm::clamp(bp.ruin, 0.0f, 1.0f);
    {
        f32 top = 0.0f;
        for (const Volume& v : volumes) {
            top = glm::max(top, v.shift.y +
                                    (v.roofed ? v.ridgeHeight : v.wallHeight));
        }
        const f32 way = hash01(seed, 330) * 2.0f * kPi;
        for (Volume& v : volumes) {
            v.ruin = ruin;
            v.ruinSeed = core::hashU32(seed ^ 0x51a7e052u);
            v.ruinFall = { std::cos(way), std::sin(way) };
            v.ruinReach = 0.5f * std::hypot(bp.length, bp.depth) + 1.5f;
            v.ruinTop = top;
        }
    }

    Meshes meshes;
    BuildingBake bake;
    for (Volume& volume : volumes) {
        buildVolume(meshes, volume, bake.anchors);
        // The room under this roof, inside its walls.
        const Vec3 half = volume.turned(
            { (volume.length - volume.carried) * 0.5f -
                  volume.wallThickness * 0.5f,
              0.0f, volume.depth * 0.5f - volume.wallThickness * 0.5f });
        bake.rooms.push_back(
            { volume.level,
              volume.toBuilding({ -volume.carried * 0.5f, 0.0f, 0.0f }),
              glm::abs(half.x), glm::abs(half.z), volume.wallHeight });
    }

    Settling settling;
    settling.seed = seed;
    settling.age = age;
    settling.ruin = ruin;
    settling.height = mainEave;
    settling.leanX = signedHash(seed, 240) * 0.03f;
    settling.leanZ = signedHash(seed, 241) * 0.04f;
    finish(meshes.walls, settling);
    finish(meshes.roof, settling);
    finish(meshes.timber, settling);
    for (Anchor& anchor : bake.anchors) {
        const f32 ground = anchor.position.y;
        anchor.position = settling.apply(anchor.position);
        if (anchor.kind != Anchor::Kind::Window) {
            anchor.position.y = ground;
        }
    }

    bake.walls = std::move(meshes.walls.mesh);
    bake.roof = std::move(meshes.roof.mesh);
    bake.timber = std::move(meshes.timber.mesh);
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
