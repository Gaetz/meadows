#include "TreeBenchTool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/forms/TreeForms.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "game/AllForms.hpp"
#include "world/terrain/TreeFloraBuilder.hpp"

namespace cooker {

namespace {

using Clock = std::chrono::steady_clock;

struct Metrics {
    f64 growMs { 0.0 };
    f32 height { 0.0f };
    f32 width { 0.0f };
    f32 trunkRadius { 0.0f };
    f32 firstFork { 0.0f };  // share of the height
    u32 nodes { 0 };
    u32 tips { 0 };
    u32 order { 0 };
    f32 forkAngle { 0.0f };  // mean angle between a branch and its bearer
    f32 bend { 0.0f };       // mean turn from a segment to the next (deg)
    u32 woodTriangles[3] {}; // far, mid, near
    u32 cardTriangles[3] {};
    u32 casterTriangles { 0 };
    u32 unsound { 0 }; // vertices no shader can light
    f32 layers { 0.0f };     // card area over the crown's outline
    f32 loose { 0.0f };      // share of the cards away from any wood
    f32 bareTips { 0.0f };   // share of the twigs without a card
};

// One tree, in metres, whichever generator made it.
struct Specimen {
    f64 growMs { 0.0 };
    vector<render::WoodNode> wood;
    render::MeshData mesh[4];
    render::MeshData caster;
};

// One type of tree to look at.
struct Subject {
    str name;
    std::function<Specimen(u32 seed)> grow;
    vector<u8> mask;
    Vec3 leaf { 1.0f }; // what the vertex colour multiplies
};

bool isSprig(const render::MeshVertex& v) {
    return v.uv.x < render::propenc::kSprigThreshold;
}
void toMetres(render::MeshData& mesh,
              f32 unit = render::kTreeMetresPerUnit) {
    for (render::MeshVertex& v : mesh.vertices) {
        v.position *= unit;
    }
}

f32 segmentDistance(const Vec3& p, const Vec3& a, const Vec3& b) {
    const Vec3 ab = b - a;
    const f32 t = glm::clamp(
        glm::dot(p - a, ab) / glm::max(glm::dot(ab, ab), 1e-8f), 0.0f, 1.0f);
    return glm::distance(p, a + ab * t);
}

Metrics measure(const Specimen& specimen) {
    Metrics m;
    const auto& wood = specimen.wood;
    m.growMs = specimen.growMs;
    Vec3 lo { 1e9f };
    Vec3 hi { -1e9f };
    u32 forks = 0;
    u32 runs = 0;
    m.nodes = static_cast<u32>(wood.size());
    m.trunkRadius = wood[0].radius;
    f32 firstForkY = 1e9f;
    for (size_t i = 0; i < wood.size(); ++i) {
        const auto& node = wood[i];
        lo = glm::min(lo, node.position);
        hi = glm::max(hi, node.position);
        m.order = glm::max<u32>(m.order, node.order);
        m.tips += node.childCount == 0 ? 1u : 0u;
        if (node.childCount > 1) {
            firstForkY = glm::min(firstForkY, node.position.y);
        }
        if (node.parent <= 0) {
            continue;
        }
        const auto& from = wood[static_cast<size_t>(node.parent)];
        const auto& before = wood[static_cast<size_t>(from.parent)];
        const Vec3 along = glm::normalize(node.position - from.position);
        const Vec3 was = glm::normalize(from.position - before.position);
        const f32 turn = glm::degrees(
            std::acos(glm::clamp(glm::dot(along, was), -1.0f, 1.0f)));
        if (from.childCount > 1) {
            m.forkAngle += turn;
            ++forks;
        } else {
            m.bend += turn;
            ++runs;
        }
    }
    m.forkAngle /= static_cast<f32>(glm::max(forks, 1u));
    m.bend /= static_cast<f32>(glm::max(runs, 1u));
    m.height = hi.y;
    m.firstFork = glm::min(firstForkY, hi.y) / hi.y;
    m.width = glm::max(hi.x - lo.x, hi.z - lo.z);
    for (u32 lod = 0; lod < 3; ++lod) {
        const render::MeshData& mesh = specimen.mesh[lod];
        vector<Vec3> cards;
        f32 area = 0.0f;
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto& v = mesh.vertices[mesh.indices[i]];
            if (!isSprig(v)) {
                ++m.woodTriangles[lod];
            } else {
                ++m.cardTriangles[lod];
                const Vec3& b = mesh.vertices[mesh.indices[i + 1]].position;
                const Vec3& c = mesh.vertices[mesh.indices[i + 2]].position;
                area += 0.5f * glm::length(
                                   glm::cross(b - v.position, c - v.position));
                cards.push_back((v.position + b + c) / 3.0f);
            }
        }
        if (lod != 2 || cards.empty()) {
            continue;
        }
        // The outline of the crown, seen from the side, on a coarse grid.
        constexpr f32 kStep = 0.5f;
        std::map<std::pair<i32, i32>, bool> outline;
        u32 loose = 0;
        for (const Vec3& card : cards) {
            outline[{ static_cast<i32>(std::floor(card.x / kStep)),
                      static_cast<i32>(std::floor(card.y / kStep)) }] = true;
            f32 nearest = 1e9f;
            for (size_t i = 1; i < wood.size(); ++i) {
                nearest = glm::min(
                    nearest,
                    segmentDistance(
                        card, wood[i].position,
                        wood[static_cast<size_t>(wood[i].parent)].position));
            }
            loose += nearest > 0.8f ? 1u : 0u;
        }
        m.layers = area / (static_cast<f32>(outline.size()) * kStep * kStep);
        m.loose = static_cast<f32>(loose) / static_cast<f32>(cards.size());
        u32 bare = 0;
        for (const auto& node : wood) {
            if (node.childCount != 0) {
                continue;
            }
            bool dressed = false;
            for (const Vec3& card : cards) {
                dressed = dressed || glm::distance(card, node.position) < 1.0f;
            }
            bare += dressed ? 0u : 1u;
        }
        m.bareTips = static_cast<f32>(bare) / static_cast<f32>(m.tips);
    }
    for (const render::MeshData* mesh :
         { &specimen.mesh[0], &specimen.mesh[1], &specimen.mesh[2],
           &specimen.mesh[3], &specimen.caster }) {
        for (const render::MeshVertex& v : mesh->vertices) {
            const f32 all = glm::dot(v.position, Vec3 { 1.0f }) +
                            glm::dot(v.color, Vec3 { 1.0f }) + v.uv.x + v.uv.y;
            const f32 length = glm::length(v.normal);
            const bool dark = v.color.x < 0.0f || v.color.y < 0.0f ||
                              v.color.z < 0.0f;
            m.unsound += !std::isfinite(all) || dark ||
                                 !(std::abs(length - 1.0f) < 0.02f)
                             ? 1u
                             : 0u;
        }
    }
    m.casterTriangles =
        static_cast<u32>(specimen.caster.indices.size() / 3);
    return m;
}

// --- The contact sheet: a z-buffered orthographic side view ---------------
struct Sheet {
    i32 width;
    i32 height;
    vector<Vec3> colour;
    vector<f32> depth;

    Sheet(i32 w, i32 h)
        : width(w), height(h),
          colour(static_cast<size_t>(w) * static_cast<size_t>(h),
                 Vec3 { 0.62f, 0.72f, 0.84f }),
          depth(colour.size(), -1e9f) {}

    void put(i32 x, i32 y, f32 z, const Vec3& c) {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return;
        }
        const size_t at = static_cast<size_t>(y) * static_cast<size_t>(width) +
                          static_cast<size_t>(x);
        if (z > depth[at]) {
            depth[at] = z;
            colour[at] = c;
        }
    }

    bool save(const std::filesystem::path& path) const {
        std::ofstream file(path, std::ios::binary);
        const u32 row = (static_cast<u32>(width) * 3u + 3u) & ~3u;
        const u32 size = 54u + row * static_cast<u32>(height);
        const auto le = [&](u32 v, u32 bytes) {
            for (u32 i = 0; i < bytes; ++i) {
                file.put(static_cast<char>((v >> (8u * i)) & 255u));
            }
        };
        file << "BM";
        le(size, 4); le(0, 4); le(54, 4); le(40, 4);
        le(static_cast<u32>(width), 4); le(static_cast<u32>(height), 4);
        le(1, 2); le(24, 2);
        for (u32 i = 0; i < 6; ++i) {
            le(0, 4);
        }
        for (i32 y = height - 1; y >= 0; --y) {
            for (i32 x = 0; x < width; ++x) {
                const Vec3& c = colour[static_cast<size_t>(y) *
                                           static_cast<size_t>(width) +
                                       static_cast<size_t>(x)];
                for (const f32 v : { c.z, c.y, c.x }) {
                    file.put(static_cast<char>(static_cast<u8>(
                        std::pow(glm::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f) *
                        255.0f)));
                }
            }
            for (u32 i = static_cast<u32>(width) * 3u; i < row; ++i) {
                file.put(0);
            }
        }
        return file.good();
    }
};

constexpr u32 kMask = 512;

void drawTree(Sheet& sheet, const render::MeshData& mesh,
              const vector<u8>& mask, const Vec3& leaf, i32 left, i32 bottom,
              f32 pixels) {
    const Vec3 sun = glm::normalize(Vec3 { 0.45f, 0.75f, 0.5f });
    const auto lit = [&](const Vec3& n, const Vec3& c) {
        const Vec3 light =
            c * (0.9f + 3.4f * glm::max(glm::dot(n, sun), 0.0f));
        return light / (Vec3 { 1.0f } + light);
    };
    const auto at = [&](const Vec3& p) {
        return Vec3 { static_cast<f32>(left) + p.x * pixels,
                      static_cast<f32>(bottom) - p.y * pixels, p.z };
    };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto& a = mesh.vertices[mesh.indices[i]];
        const auto& b = mesh.vertices[mesh.indices[i + 1]];
        const auto& c = mesh.vertices[mesh.indices[i + 2]];
        const bool sprig = isSprig(a);
        const Vec3 pa = at(a.position);
        const Vec3 pb = at(b.position);
        const Vec3 pc = at(c.position);
        const f32 area =
            (pb.x - pa.x) * (pc.y - pa.y) - (pb.y - pa.y) * (pc.x - pa.x);
        if (std::abs(area) < 1e-6f) {
            continue;
        }
        const Vec3 colour = lit(glm::normalize(a.normal + b.normal + c.normal),
                                a.color * 1.6f);
        const i32 x0 = static_cast<i32>(std::min({ pa.x, pb.x, pc.x }));
        const i32 x1 = static_cast<i32>(std::max({ pa.x, pb.x, pc.x })) + 1;
        const i32 y0 = static_cast<i32>(std::min({ pa.y, pb.y, pc.y }));
        const i32 y1 = static_cast<i32>(std::max({ pa.y, pb.y, pc.y })) + 1;
        for (i32 y = y0; y <= y1; ++y) {
            for (i32 x = x0; x <= x1; ++x) {
                const f32 px = static_cast<f32>(x) + 0.5f;
                const f32 py = static_cast<f32>(y) + 0.5f;
                const f32 wb = ((px - pa.x) * (pc.y - pa.y) -
                                (py - pa.y) * (pc.x - pa.x)) / area;
                const f32 wc = ((pb.x - pa.x) * (py - pa.y) -
                                (pb.y - pa.y) * (px - pa.x)) / area;
                if (wb < 0.0f || wc < 0.0f || wb + wc > 1.0f) {
                    continue;
                }
                const f32 z = pa.z + wb * (pb.z - pa.z) + wc * (pc.z - pa.z);
                if (!sprig) {
                    sheet.put(x, y, z, colour);
                    continue;
                }
                const auto corner = [](const render::MeshVertex& v) {
                    const f32 past = render::propenc::kSprigBias - v.uv.x;
                    return Vec2 { past - 2.0f * std::floor(past * 0.5f),
                                  (v.uv.y - std::floor(v.uv.y)) * 2.0f };
                };
                const Vec2 uv = corner(a) * (1.0f - wb - wc) + corner(b) * wb +
                                corner(c) * wc;
                const size_t texel =
                    (static_cast<size_t>(glm::clamp(uv.y, 0.0f, 0.999f) *
                                         kMask) * kMask +
                     static_cast<size_t>(glm::clamp(uv.x, 0.0f, 0.999f) *
                                         kMask)) * 4;
                if (mask[texel + 3] < 128) {
                    continue;
                }
                const f32 shade =
                    0.4f + 1.2f * static_cast<f32>(mask[texel]) / 255.0f;
                const Vec3 matter =
                    mask[texel + 1] > 128 ? Vec3 { 0.06f, 0.045f, 0.03f }
                                          : leaf;
                sheet.put(x, y, z,
                          lit(glm::normalize(a.normal + b.normal + c.normal),
                              matter * a.color * shade));
            }
        }
    }
}

} // namespace

int treeBench(char** argv, int argc) {
    const std::filesystem::path dataDir =
        std::filesystem::path { argv[2] } / "data";
    const str only = argc > 4 && argv[4][0] != 0 ? str { "," } + argv[4] + ","
                                            : str {};
    const u32 seeds =
        argc > 5 ? static_cast<u32>(glm::clamp(std::atoi(argv[5]), 1, 200))
                 : 6u;
    const u32 detail =
        argc > 6 ? static_cast<u32>(glm::clamp(std::atoi(argv[6]), 0, 4)) : 2u;
    data::FormTypeRegistry formTypes;
    game::registerAllFormTypes(formTypes);
    const auto config = data::loadPluginConfigFile(dataDir / "plugins.toml");
    if (!config) {
        LOG_ERROR("tree-bench: no plugins under {} — wrong gameDir?",
                  dataDir.string());
        return 1;
    }
    const data::PluginStack stack =
        data::loadPluginStack(dataDir, *config, formTypes);
    data::FormDatabase forms;
    data::resolve(data::pointersOf(stack), formTypes, forms);

    vector<Subject> subjects;
    const auto wanted = [&](const str& name) {
        return only.empty() || only.find("," + name + ",") != str::npos;
    };
    const auto since = [](Clock::time_point t0) {
        return std::chrono::duration<f64, std::milli>(Clock::now() - t0)
            .count();
    };
    for (const auto habit : { render::TreeHabit::Broadleaf,
                              render::TreeHabit::Conifer,
                              render::TreeHabit::Shrub }) {
        for (const auto* form : world::treeSpeciesOf(forms, habit)) {
            if (!wanted(form->editorId)) {
                continue;
            }
            const render::TreeSpeciesParams species =
                world::treeSpeciesParams(*form);
            subjects.push_back(
                { form->editorId,
                  [species, since](u32 seed) {
                      Specimen out;
                      const auto t0 = Clock::now();
                      const render::GrownPlant plant =
                          render::growPlant(seed, species);
                      out.growMs = since(t0);
                      out.wood = plant.wood;
                      for (u32 lod = 0; lod < 4; ++lod) {
                          out.mesh[lod] =
                              render::plantMesh(plant, species, seed, lod, 0);
                          toMetres(out.mesh[lod],
                                   render::metresPerUnit(species.habit));
                      }
                      out.caster =
                          render::plantShadowProxy(plant, species, seed);
                      toMetres(out.caster,
                               render::metresPerUnit(species.habit));
                      return out;
                  },
                  render::sprigPixels(kMask, 1, species),
                  species.leafColour });
        }
    }
    if (subjects.empty()) {
        LOG_ERROR("tree-bench: no tree type named so");
        return 1;
    }
    constexpr i32 kTile = 420;
    // As many trees on the sheet as stay readable; the metrics take them all.
    const u32 shown = glm::min(seeds, 8u);
    Sheet sheet { kTile * static_cast<i32>(shown),
                  kTile * static_cast<i32>(subjects.size()) };
    for (size_t row = 0; row < subjects.size(); ++row) {
        const Subject& subject = subjects[row];
        vector<Specimen> trees;
        vector<Metrics> all;
        f32 tallest = 0.1f;
        for (u32 seed = 0; seed < seeds; ++seed) {
            trees.push_back(subject.grow(seed * 977u + 11u));
            all.push_back(measure(trees.back()));
            if (trees.size() > shown) {
                trees.pop_back(); // measured: only the drawn ones are kept
            }
            tallest = glm::max(tallest, glm::max(all.back().height * 1.15f,
                                                 all.back().width * 1.1f));
        }
        const auto mean = [&](auto field) {
            f64 sum = 0.0;
            for (const Metrics& m : all) {
                sum += static_cast<f64>(field(m));
            }
            return sum / static_cast<f64>(all.size());
        };
        LOG_INFO("tree-bench: {} — {:.1f} ms to grow; {:.1f} m tall, {:.1f} m "
                 "wide, trunk {:.0f} cm across, first fork at {:.0f} % of the "
                 "height",
                 subjects[row].name, mean([](auto& m) { return m.growMs; }),
                 mean([](auto& m) { return m.height; }),
                 mean([](auto& m) { return m.width; }),
                 mean([](auto& m) { return m.trunkRadius; }) * 200.0,
                 mean([](auto& m) { return m.firstFork; }) * 100.0);
        LOG_INFO("tree-bench: {} wood — {:.0f} nodes, {:.0f} twigs, up to "
                 "order {:.0f}, forks open {:.0f} deg, a run turns {:.0f} deg "
                 "per step",
                 subjects[row].name, mean([](auto& m) { return m.nodes; }),
                 mean([](auto& m) { return m.tips; }),
                 mean([](auto& m) { return m.order; }),
                 mean([](auto& m) { return m.forkAngle; }),
                 mean([](auto& m) { return m.bend; }));
        LOG_INFO("tree-bench: {} foliage — {:.1f} layers of cards, {:.0f} % of "
                 "them over 80 cm from any wood, {:.0f} % of the twigs bare",
                 subjects[row].name, mean([](auto& m) { return m.layers; }),
                 mean([](auto& m) { return m.loose; }) * 100.0,
                 mean([](auto& m) { return m.bareTips; }) * 100.0);
        if (const f64 bad = mean([](auto& m) { return m.unsound; }); bad > 0.0) {
            LOG_ERROR("tree-bench: {} — {:.1f} unsound vertices a tree",
                      subject.name, bad);
        }
        size_t covered = 0;
        for (size_t i = 3; i < subject.mask.size(); i += 4) {
            covered += subject.mask[i] >= 128 ? 1 : 0;
        }
        LOG_INFO("tree-bench: {} card — {:.0f} % of it covered", subject.name,
                 100.0 * static_cast<f64>(covered) /
                     static_cast<f64>(kMask * kMask));
        LOG_INFO("tree-bench: {} triangles (wood + cards) — near {:.0f} + "
                 "{:.0f}, mid {:.0f} + {:.0f}, far {:.0f} + {:.0f}, caster {:.0f}",
                 subjects[row].name,
                 mean([](auto& m) { return m.woodTriangles[2]; }),
                 mean([](auto& m) { return m.cardTriangles[2]; }),
                 mean([](auto& m) { return m.woodTriangles[1]; }),
                 mean([](auto& m) { return m.cardTriangles[1]; }),
                 mean([](auto& m) { return m.woodTriangles[0]; }),
                 mean([](auto& m) { return m.cardTriangles[0]; }),
                 mean([](auto& m) { return m.casterTriangles; }));
        const f32 pixels = static_cast<f32>(kTile) / tallest;
        // The card's picture, in the row's corner.
        for (i32 y = 0; y < 128; ++y) {
            for (i32 x = 0; x < 128; ++x) {
                const size_t texel =
                    (static_cast<size_t>(y) * (kMask / 128) * kMask +
                     static_cast<size_t>(x) * (kMask / 128)) * 4;
                if (subject.mask[texel + 3] >= 128) {
                    const f32 v =
                        static_cast<f32>(subject.mask[texel]) / 255.0f;
                    sheet.put(x + 4, static_cast<i32>(row) * kTile + 132 - y,
                              1e8f, Vec3 { v * v });
                }
            }
        }
        for (u32 i = 0; i < shown; ++i) {
            drawTree(sheet, detail == 4 ? trees[i].caster : trees[i].mesh[detail],
                     subject.mask, subject.leaf,
                     static_cast<i32>(i) * kTile + kTile / 2,
                     static_cast<i32>(row + 1) * kTile - 12, pixels);
        }
    }
    if (argc > 3 && !sheet.save(argv[3])) {
        LOG_ERROR("tree-bench: cannot write {}", argv[3]);
        return 1;
    }
    return 0;
}

} // namespace cooker
