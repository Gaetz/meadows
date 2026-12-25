#include "engine/render/landscape/CliffDressing.hpp"

#include <cmath>
#include <optional>

#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "engine/terrain/PathField.hpp"
#include "engine/terrain/WaterBodies.hpp"

namespace render {

namespace {

using core::hashU32;
using core::HashRng;
using PropFamily = VegetationSystem::PropFamily;

constexpr f32 kCell = 1.0f;
// A prop this deep under a block's top stands inside it.
constexpr f32 kInside = 0.4f;

// How much a block must stand over the ground to have shed on it.
constexpr f32 kTalusFace = 1.5f;
// Stones do not lie on ground steeper than this (1 - normal.y).
constexpr f32 kTalusSlope = 0.42f;

// For each cell without a block, the nearest cell of one: two sweeps that
// hand the nearest known on from neighbour to neighbour.
vector<i32> nearestRock(const CliffTops& grid) {
    const i32 n = grid.cells;
    vector<i32> nearest(static_cast<size_t>(n) * static_cast<size_t>(n), -1);
    const auto away = [n](i32 from, i32 i, i32 j) {
        const i32 di = from % n - i;
        const i32 dj = from / n - j;
        return di * di + dj * dj;
    };
    const auto take = [&](i32 i, i32 j, i32 ni, i32 nj) {
        if (ni < 0 || nj < 0 || ni >= n || nj >= n) {
            return;
        }
        const i32 other = nearest[static_cast<size_t>(nj * n + ni)];
        i32& mine = nearest[static_cast<size_t>(j * n + i)];
        if (other >= 0 && (mine < 0 || away(other, i, j) < away(mine, i, j))) {
            mine = other;
        }
    };
    for (i32 k = 0; k < n * n; ++k) {
        if (grid.tops[static_cast<size_t>(k)] > 0.5f * CliffTops::kNone) {
            nearest[static_cast<size_t>(k)] = k;
        }
    }
    for (i32 j = 0; j < n; ++j) {
        for (i32 i = 0; i < n; ++i) {
            take(i, j, i - 1, j);
            take(i, j, i - 1, j - 1);
            take(i, j, i, j - 1);
            take(i, j, i + 1, j - 1);
        }
        for (i32 i = n - 1; i >= 0; --i) {
            take(i, j, i + 1, j);
        }
    }
    for (i32 j = n - 1; j >= 0; --j) {
        for (i32 i = n - 1; i >= 0; --i) {
            take(i, j, i + 1, j);
            take(i, j, i + 1, j + 1);
            take(i, j, i, j + 1);
            take(i, j, i - 1, j + 1);
        }
        for (i32 i = 0; i < n; ++i) {
            take(i, j, i - 1, j);
        }
    }
    return nearest;
}

} // namespace

void raiseTops(vector<f32>& tops, u32 cells, f32 cell,
               const array<Vec3, 3>& at) {
    // Twice the triangle's area in plan; turned down or on edge, it is no
    // top.
    const f32 area = (at[1].z - at[0].z) * (at[2].x - at[0].x) -
                     (at[1].x - at[0].x) * (at[2].z - at[0].z);
    if (area < 1.0e-4f) {
        return;
    }
    const i32 last = static_cast<i32>(cells) - 1;
    const f32 span = static_cast<f32>(cells) * cell;
    const Vec3 lo = glm::min(at[0], glm::min(at[1], at[2]));
    const Vec3 hi = glm::max(at[0], glm::max(at[1], at[2]));
    if (hi.x < 0.0f || hi.z < 0.0f || lo.x > span || lo.z > span) {
        return;
    }
    const auto cellOf = [&](f32 v) {
        return glm::clamp(static_cast<i32>(std::floor(v / cell)), 0, last);
    };
    for (i32 j = cellOf(lo.z); j <= cellOf(hi.z); ++j) {
        for (i32 i = cellOf(lo.x); i <= cellOf(hi.x); ++i) {
            const f32 px = (static_cast<f32>(i) + 0.5f) * cell;
            const f32 pz = (static_cast<f32>(j) + 0.5f) * cell;
            const f32 b1 = ((px - at[0].x) * (at[2].z - at[0].z) -
                            (pz - at[0].z) * (at[2].x - at[0].x)) /
                           -area;
            const f32 b2 = ((pz - at[0].z) * (at[1].x - at[0].x) -
                            (px - at[0].x) * (at[1].z - at[0].z)) /
                           -area;
            if (b1 < 0.0f || b2 < 0.0f || b1 + b2 > 1.0f) {
                continue;
            }
            f32& top = tops[static_cast<size_t>(j) * cells +
                            static_cast<size_t>(i)];
            top = glm::max(top, at[0].y + b1 * (at[1].y - at[0].y) +
                                    b2 * (at[2].y - at[0].y));
        }
    }
}

sptr<const CliffTops> CliffTops::build(const TerrainParams& params,
                                       const rock::CliffParams& blocks, i32 cx,
                                       i32 cz) {
    return of(VegetationSystem::chunkCliffSolid(params, blocks, cx, cz), cx,
              cz);
}

sptr<const CliffTops> CliffTops::of(const VegetationSystem::CliffSolid& solid,
                                    i32 cx, i32 cz) {
    if (solid.indices.empty()) {
        return nullptr;
    }
    const f32 size = TerrainSystem::kChunkSize;
    auto grid = std::make_shared<CliffTops>();
    grid->x0 = static_cast<f32>(cx) * size - static_cast<f32>(kPad);
    grid->z0 = static_cast<f32>(cz) * size - static_cast<f32>(kPad);
    grid->cells = static_cast<i32>(size) + 2 * kPad;
    grid->tops.assign(static_cast<size_t>(grid->cells) *
                          static_cast<size_t>(grid->cells),
                      kNone);
    const Vec3 origin { grid->x0, 0.0f, grid->z0 };
    for (size_t i = 0; i + 2 < solid.indices.size(); i += 3) {
        raiseTops(grid->tops, static_cast<u32>(grid->cells), kCell,
                  { solid.vertices[solid.indices[i]] - origin,
                    solid.vertices[solid.indices[i + 1]] - origin,
                    solid.vertices[solid.indices[i + 2]] - origin });
    }
    grid->nearest = nearestRock(*grid);
    return grid;
}

f32 CliffTops::talusAt(const TerrainParams& params, f32 x, f32 z,
                       f32 h) const {
    const i32 i = static_cast<i32>(std::floor(x - x0));
    const i32 j = static_cast<i32>(std::floor(z - z0));
    if (i < 0 || j < 0 || i >= cells || j >= cells) {
        return 0.0f;
    }
    const i32 rock = nearest[static_cast<size_t>(j * cells + i)];
    if (rock < 0 || rock == j * cells + i ||
        tops[static_cast<size_t>(rock)] - h < kTalusFace) {
        return 0.0f;
    }
    const f32 away =
        glm::length(Vec2 { static_cast<f32>(rock % cells) + 0.5f - (x - x0),
                           static_cast<f32>(rock / cells) + 0.5f - (z - z0) });
    const f32 cone = glm::smoothstep(
        0.3f, 0.7f,
        terrain::noise01(params.seed ^ 0x6f0d41b7u, x / 11.0f, z / 11.0f));
    return 1.0f - glm::smoothstep(1.0f, glm::mix(0.3f, 1.0f, cone) * kTalusReach,
                                  away);
}

f32 CliffTops::topAt(f32 x, f32 z) const {
    return cellAt(static_cast<i32>(std::floor(x - x0)),
                  static_cast<i32>(std::floor(z - z0)));
}

std::optional<CliffTops::Ledge> CliffTops::ledgeAt(f32 x, f32 z) const {
    // A rise over run a clod of soil still holds on, and no step between two
    // readings.
    constexpr f32 kGentle = 0.7f;
    const f32 u = x - x0 - 0.5f;
    const f32 v = z - z0 - 0.5f;
    const i32 i = static_cast<i32>(std::floor(u));
    const i32 j = static_cast<i32>(std::floor(v));
    const f32 h00 = cellAt(i, j);
    const f32 h10 = cellAt(i + 1, j);
    const f32 h01 = cellAt(i, j + 1);
    const f32 h11 = cellAt(i + 1, j + 1);
    const f32 lowest = glm::min(glm::min(h00, h10), glm::min(h01, h11));
    if (lowest <= 0.5f * kNone) {
        return std::nullopt;
    }
    const f32 alongX = 0.5f * (h10 - h00 + h11 - h01);
    const f32 alongZ = 0.5f * (h01 - h00 + h11 - h10);
    const f32 twist = std::abs(h00 + h11 - h10 - h01);
    if (alongX * alongX + alongZ * alongZ > kGentle * kGentle ||
        twist > 0.5f) {
        return std::nullopt;
    }
    const f32 fu = u - static_cast<f32>(i);
    const f32 fv = v - static_cast<f32>(j);
    return Ledge { glm::mix(glm::mix(h00, h10, fu), glm::mix(h01, h11, fu),
                            fv),
                   glm::normalize(Vec3 { -alongX, 1.0f, -alongZ }) };
}

void dressCliffs(const TerrainParams& params, const CliffTops& tops, i32 cx,
                 i32 cz, f32 treeFadeEnd,
                 VegetationSystem::VariantBuckets& buckets) {
    // A trunk or a shrub half in the rock is as wrong as one inside.
    constexpr f32 kStem = 0.8f;
    for (u32 v = 0; v < VegetationSystem::kVariantCount; ++v) {
        const PropFamily family = VegetationSystem::familyOf(v);
        const f32 round = family == PropFamily::Tree ||
                                  family == PropFamily::Bush
                              ? kStem
                              : 0.0f;
        std::erase_if(buckets[v], [&](const VegetationSystem::Instance& prop) {
            const Vec4& at = prop.positionScale;
            const auto inside = [&](f32 dx, f32 dz) {
                return tops.topAt(at.x + dx, at.z + dz) > at.y + kInside;
            };
            return inside(0.0f, 0.0f) ||
                   (round > 0.0f && (inside(round, 0.0f) ||
                                     inside(-round, 0.0f) ||
                                     inside(0.0f, round) ||
                                     inside(0.0f, -round)));
        });
    }

    const auto& rocks = VegetationSystem::familyTraits(PropFamily::Rock);
    const auto& pebbles = VegetationSystem::familyTraits(PropFamily::Pebble);
    const auto& bushes = VegetationSystem::familyTraits(PropFamily::Bush);
    const auto& plants = VegetationSystem::familyTraits(PropFamily::Plant);
    const f32 span = static_cast<f32>(tops.cells);
    const terrain::WaterBodiesSubset water =
        params.water ? terrain::waterBodiesInRect(*params.water, tops.x0,
                                                  tops.z0, tops.x0 + span,
                                                  tops.z0 + span)
                     : terrain::WaterBodiesSubset {};
    const f32 treeLine = terrain::treeLine(params);
    const u32 chunkSeed =
        hashU32(params.seed ^ 0x7d13c0e5u ^
                hashU32(static_cast<u32>(cx * 83492791 ^ cz * 297121507)));
    // Draw order: where in the cell, what, which variant, scale, yaw, tint,
    // phase. Each cell owns its generator.
    const auto place = [&](HashRng& rng, u32 variant, const Vec3& at,
                           f32 scale, f32 fade, bool rigid, bool textured) {
        const f32 yaw = rng.next() * core::kTau;
        const f32 tint = rng.next();
        const f32 phase = rng.next() * core::kTau;
        buckets[variant].push_back(
            { .positionScale = { at, scale },
              .params = { yaw, tint,
                          rigid ? propenc::rigidPhase(phase) : phase,
                          textured ? propenc::texturedFade(fade) : fade } });
    };
    const auto oneOf = [](HashRng& rng,
                          const VegetationSystem::PropFamilyTraits& family) {
        return family.first +
               glm::min(static_cast<u32>(rng.next() *
                                         static_cast<f32>(family.count)),
                        family.count - 1);
    };
    // The drawing pads a chunk's bounds by this much.
    constexpr i32 kOver = 8;
    for (i32 j = CliffTops::kPad - kOver;
         j < tops.cells - CliffTops::kPad + kOver; ++j) {
        for (i32 i = CliffTops::kPad - kOver;
             i < tops.cells - CliffTops::kPad + kOver; ++i) {
            const i32 rockCell =
                tops.nearest[static_cast<size_t>(j * tops.cells + i)];
            if (rockCell < 0) {
                continue;
            }
            const f32 di = static_cast<f32>(rockCell % tops.cells - i);
            const f32 dj = static_cast<f32>(rockCell / tops.cells - j);
            const f32 away = std::sqrt(di * di + dj * dj);
            if (away > CliffTops::kTalusReach) {
                continue;
            }
            HashRng rng { chunkSeed ^
                          hashU32(static_cast<u32>(j * tops.cells + i)) };
            const f32 x = tops.x0 + static_cast<f32>(i) + rng.next();
            const f32 z = tops.z0 + static_cast<f32>(j) + rng.next();
            const f32 what = rng.next();
            if (rockCell == j * tops.cells + i) {
                // A ledge: soil gathers in patches, and what grows there is
                // what the climate lets grow beside it.
                const auto ledge = tops.ledgeAt(x, z);
                if (!ledge || ledge->y < params.seaLevel + 0.5f) {
                    continue;
                }
                const f32 grass =
                    terrain::materialWeightsAt(params, x, z, ledge->y,
                                               ledge->normal)
                        .grass;
                const f32 soil =
                    grass * glm::smoothstep(
                                0.35f, 0.65f,
                                terrain::noise01(params.seed ^ 0x2be1a9c3u,
                                                 x / 7.0f, z / 7.0f));
                const Vec3 at { x, ledge->y, z };
                const f32 ofLine = ledge->y / treeLine;
                if (what < 0.006f * soil) {
                    // A stunted tree that found a crack.
                    if (ofLine < 1.0f && params.treeFlora) {
                        const i32 kind = pickSpecies(
                            params, params.treeFlora->variants, x, z, ofLine,
                            rng);
                        if (kind >= 0) {
                            place(rng, static_cast<u32>(kind),
                                  at - Vec3 { 0.0f, 0.25f, 0.0f },
                                  glm::mix(0.28f, 0.5f, rng.next()),
                                  treeFadeEnd, false, false);
                        }
                    }
                } else if (what < 0.045f * soil) {
                    i32 kind = -1;
                    if (params.treeFlora) {
                        kind = pickSpecies(params, params.treeFlora->shrubs, x,
                                           z, ofLine, rng);
                    }
                    const u32 variant =
                        kind >= 0 ? bushes.first + static_cast<u32>(kind)
                                  : oneOf(rng, bushes);
                    place(rng, variant, at - Vec3 { 0.0f, 0.08f, 0.0f },
                          glm::mix(0.45f, 1.0f, rng.next()), 660.0f, false,
                          false);
                } else if (what < 0.16f * soil && ofLine < 1.0f) {
                    // Tall grass, or a fern in the shade.
                    const u32 species = rng.next() < 0.35f ? 1u : 0u;
                    place(rng, plants.first + species,
                          at - Vec3 { 0.0f, 0.04f, 0.0f },
                          glm::mix(0.7f, 1.2f, rng.next()), 60.0f, false,
                          true);
                }
                continue;
            }
            // The talus: the largest stones against the rock, gravel far out.
            constexpr f32 kMost = 0.95f; // of the cells, where it is thickest
            if (what >= kMost) {
                continue;
            }
            const f32 h = terrain::height(params, x, z);
            const f32 talus = tops.talusAt(params, x, z, h);
            const f32 large = away < 4.5f ? 0.14f * talus : 0.0f;
            const f32 middling = large + 0.30f * talus * talus;
            if (what >= middling + 0.50f * talus || h < params.seaLevel + 0.3f ||
                1.0f - terrain::normal(params, x, z).y > kTalusSlope ||
                terrain::onPath(params, x, z, kPathClearance + 1.0f) ||
                terrain::handShaped(params, x, z) ||
                terrain::underLocalWater(params, water, x, z, h, 0.1f)) {
                continue;
            }
            const bool stone = what < middling;
            const u32 variant = oneOf(rng, stone ? rocks : pebbles);
            const f32 scale =
                what < large ? glm::mix(0.7f, 1.9f, rng.next())
                : stone      ? glm::mix(0.28f, 0.75f, rng.next())
                             : glm::mix(0.12f, 0.35f, rng.next());
            place(rng, variant, { x, h - 0.18f * scale, z }, scale,
                  what < large ? 440.0f : stone ? 220.0f : 90.0f, true, false);
        }
    }
}

VegetationSystem::VariantBuckets
standingProps(const TerrainParams& params, const sptr<const CliffTops>& tops,
              i32 cx, i32 cz, f32 treeFadeEnd) {
    VegetationSystem::VariantBuckets buckets =
        scatterProps(params, cx, cz, treeFadeEnd);
    if (tops) {
        dressCliffs(params, *tops, cx, cz, treeFadeEnd, buckets);
    }
    return buckets;
}

VegetationSystem::VariantBuckets
standingProps(const TerrainParams& params, const rock::CliffParams* cliffs,
              i32 cx, i32 cz, f32 treeFadeEnd) {
    return standingProps(params,
                         cliffs != nullptr
                             ? CliffTops::build(params, *cliffs, cx, cz)
                             : sptr<const CliffTops> {},
                         cx, cz, treeFadeEnd);
}

} // namespace render
