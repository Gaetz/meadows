#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include <doctest/doctest.h>

#include "engine/assets/MeshSimplify.hpp"
#include "engine/render/landscape/CliffDressing.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/VegetationSystem.hpp"
#include "engine/terrain/HeightPatches.hpp"
#include "engine/terrain/TerrainNoise.hpp"

// The prop scatter's RNG draw ORDER is a contract: every candidate draws
// (position, filters, variant, scale, yaw, tint, phase) in a fixed
// sequence, so reordering or merging draws reseeds every prop in the
// world. These tests freeze that contract so a refactor of scatterProps
// is provably output-preserving.

namespace {

using render::VegetationSystem;

u64 hashBuckets(const VegetationSystem::VariantBuckets& buckets) {
    u64 h = 1469598103934665603ull; // FNV-1a offset basis
    const auto mix = [&](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            h ^= bytes[i];
            h *= 1099511628211ull;
        }
    };
    for (const auto& bucket : buckets) {
        const u64 count = bucket.size();
        mix(&count, sizeof(count));
        for (const VegetationSystem::Instance& instance : bucket) {
            mix(&instance.positionScale, sizeof(Vec4));
            mix(&instance.params, sizeof(Vec4));
        }
    }
    return h;
}

u64 tierCount(const VegetationSystem::VariantBuckets& buckets, u32 first,
              u32 count) {
    u64 total = 0;
    for (u32 v = first; v < first + count; ++v) {
        total += buckets[v].size();
    }
    return total;
}

} // namespace

TEST_CASE("vegetation scatter: deterministic and every tier populated") {
    render::TerrainParams params; // seed 1337, pure procedural

    // A few chunks spread over the default landscape so every tier
    // (trees, rocks, bushes, debris, plants, mass, pebbles) fires
    // somewhere in the sample.
    const std::pair<i32, i32> chunks[] = { { 0, 0 },   { 3, -2 },
                                           { -5, 7 },  { 9, 4 },
                                           { -11, -8 } };
    u64 trees = 0, rocks = 0, bushes = 0, debris = 0, plants = 0,
        mass = 0, pebbles = 0;
    for (const auto& [cx, cz] : chunks) {
        const auto buckets = render::scatterProps(params, cx, cz);
        const auto again = render::scatterProps(params, cx, cz);
        for (u32 v = 0; v < VegetationSystem::kVariantCount; ++v) {
            REQUIRE(buckets[v].size() == again[v].size());
            if (!buckets[v].empty()) {
                CHECK(std::memcmp(buckets[v].data(), again[v].data(),
                                  buckets[v].size() *
                                      sizeof(VegetationSystem::Instance)) ==
                      0);
            }
        }
        trees += tierCount(buckets, 0, VegetationSystem::kTreeVariants);
        rocks += tierCount(buckets, VegetationSystem::kFirstRock,
                           VegetationSystem::kRockVariants);
        bushes += tierCount(buckets, VegetationSystem::kFirstBush,
                            VegetationSystem::kBushVariants);
        debris += tierCount(buckets, VegetationSystem::kFirstDebris,
                            VegetationSystem::kDebrisVariants);
        plants += tierCount(buckets, VegetationSystem::kFirstPlant,
                            VegetationSystem::kPlantVariants);
        mass += tierCount(buckets, VegetationSystem::kFirstMass,
                          VegetationSystem::kMassVariants);
        pebbles += tierCount(buckets, VegetationSystem::kFirstPebble,
                             VegetationSystem::kPebbleVariants);
    }
    MESSAGE("trees=" << trees << " rocks=" << rocks << " bushes=" << bushes
                     << " debris=" << debris << " plants=" << plants
                     << " mass=" << mass << " pebbles=" << pebbles);
    CHECK(trees > 0);
    CHECK(rocks > 0);
    CHECK(bushes > 0);
    CHECK(debris > 0);
    CHECK(plants > 0);
    CHECK(mass > 0);
    CHECK(pebbles > 0);
}

TEST_CASE("vegetation scatter: instance buffers are frozen (golden)") {
    // Golden hash over the raw instance bytes of a chunk sample. It pins
    // the RNG draw sequence AND the placement math: an INTENTIONAL
    // tuning change re-captures it (print below); an accidental one is
    // exactly what this test exists to catch. ONE value for every
    // platform (docs/DETERMINISM.md): a toolchain where it moves has a
    // construct to fix, not a golden of its own.
    render::TerrainParams params;
    u64 h = 1469598103934665603ull;
    for (i32 c = -6; c <= 6; c += 3) {
        const u64 chunkHash =
            hashBuckets(render::scatterProps(params, c, -c + 1));
        h ^= chunkHash;
        h *= 1099511628211ull;
    }
    MESSAGE("scatter golden hash: " << h);
    CHECK(h == 16911324488944885005ull);
}

TEST_CASE("scatter: slope rocks lie on slopes, to size, no daylight below") {
    using render::VegetationSystem;
    const auto& rocks =
        VegetationSystem::familyTraits(VegetationSystem::PropFamily::Rock);
    u32 found = 0;
    u32 fewer = 0;
    f32 widest = 0.0f;
    for (const u32 seed : { 1337u, 7u, 90210u, 424242u }) {
        render::TerrainParams none;
        none.seed = seed;
        none.slopeRocks = 0.0f;
        render::TerrainParams some = none;
        some.slopeRocks = 0.4f;
        render::TerrainParams many = none;
        many.slopeRocks = 1.0f;
        for (i32 c = -4; c <= 4; c += 2) {
            const auto without = render::scatterProps(none, c, c + 3);
            const auto partly = render::scatterProps(some, c, c + 3);
            const auto with = render::scatterProps(many, c, c + 3);
            for (u32 v = 0; v < VegetationSystem::kVariantCount; ++v) {
                const bool rock = v >= rocks.first && v < rocks.end();
                // Nothing else moves, and a bucket keeps its order: the
                // slope rocks come after the ones it had.
                REQUIRE(with[v].size() >= without[v].size());
                REQUIRE((rock || with[v].size() == without[v].size()));
                if (!without[v].empty()) {
                    CHECK(std::memcmp(with[v].data(), without[v].data(),
                                      without[v].size() *
                                          sizeof(VegetationSystem::Instance)) ==
                          0);
                }
                fewer += static_cast<u32>(partly[v].size() - without[v].size());
                for (size_t i = without[v].size(); i < with[v].size(); ++i) {
                    ++found;
                    const Vec4 at = with[v][i].positionScale;
                    const f32 width = at.w * 1.5f;
                    widest = std::max(widest, width);
                    CHECK(width >= many.slopeRockSizeMin - 0.01f);
                    CHECK(width <= many.slopeRockSizeMax + 0.01f);
                    const f32 slope =
                        1.0f - render::terrain::normal(many, at.x, at.z).y;
                    CHECK(slope <= render::terrain::kWalkableSlope);
                    // Its root (0.3 at scale 1) is in the ground all round.
                    for (int k = 0; k < 12; ++k) {
                        const f32 angle = static_cast<f32>(k) * 0.5236f;
                        const f32 x = at.x + std::cos(angle) * 0.7f * at.w;
                        const f32 z = at.z + std::sin(angle) * 0.7f * at.w;
                        CHECK(at.y - 0.3f * at.w <
                              render::terrain::height(many, x, z) +
                                  0.15f * at.w);
                    }
                }
            }
        }
    }
    MESSAGE("slope rocks: ", found, " at full share, ", fewer,
            " at 0.4, widest ", widest, " m");
    CHECK(found > 50);
    CHECK(fewer < found * 0.55f);
    CHECK(fewer > found * 0.25f);
    CHECK(widest > 3.0f);
}

TEST_CASE("scatter: boulders enter the relief the water reads") {
    using render::VegetationSystem;
    render::TerrainParams params;
    array<rock::RockBounds, VegetationSystem::kRockVariants> bounds {};
    for (rock::RockBounds& fit : bounds) {
        fit = { 1.5f, 1.2f, 0.2f };
    }
    const auto& rocks =
        VegetationSystem::familyTraits(VegetationSystem::PropFamily::Rock);
    u32 chunksWithRocks = 0;
    for (i32 c = -6; c <= 6 && chunksWithRocks < 3; ++c) {
        const rock::CliffParams cliffs;
        const auto buckets = render::standingProps(params, &cliffs, c, -c + 1);
        const VegetationSystem::Instance* first = nullptr;
        for (u32 v = rocks.first; v < rocks.end() && first == nullptr; ++v) {
            for (const auto& prop : buckets[v]) {
                // Clear of the border: the dome's centre cell is this
                // chunk's.
                const f32 lx = prop.positionScale.x - static_cast<f32>(c) * 64.0f;
                const f32 lz = prop.positionScale.z -
                               static_cast<f32>(-c + 1) * 64.0f;
                if (lx > 1.0f && lx < 63.0f && lz > 1.0f && lz < 63.0f) {
                    first = &prop;
                    break;
                }
            }
        }
        const auto relief =
            VegetationSystem::withBoulders(bounds, buckets, c, -c + 1, nullptr);
        if (first == nullptr) {
            continue;
        }
        ++chunksWithRocks;
        REQUIRE(relief != nullptr);
        render::terrain::GroundRelief ground;
        ground.chunks.emplace(core::chunkKey(c, -c + 1), relief);
        const f32 top =
            ground.topAt(first->positionScale.x, first->positionScale.z);
        CHECK(top > first->positionScale.y + 0.3f * first->positionScale.w);
    }
    CHECK(chunksWithRocks > 0);
}

TEST_CASE("far cliffs: a tile holds the blocks of its chunks" *
          doctest::test_suite("slow")) {
    using render::VegetationSystem;
    render::TerrainParams params;
    rock::CliffParams blocks;
    // The first tile around the origin that holds a cliff.
    VegetationSystem::FarCliffBuilt far;
    i32 tx = 0;
    for (; tx < 12 && far.mesh.indices.empty(); ++tx) {
        far = VegetationSystem::buildFarCliffTile(params, blocks, 1.0f, tx, 0);
    }
    REQUIRE(!far.mesh.indices.empty());
    --tx;
    // The full blocks of the tile's chunks, for the ground they span.
    Vec3 lo { 1.0e30f };
    Vec3 hi { -1.0e30f };
    size_t full = 0;
    const i32 chunks = static_cast<i32>(VegetationSystem::kFarCliffTile /
                                        render::TerrainSystem::kChunkSize);
    for (i32 cz = 0; cz < chunks; ++cz) {
        for (i32 cx = 0; cx < chunks; ++cx) {
            const auto solid = VegetationSystem::chunkCliffSolid(
                params, blocks, tx * chunks + cx, cz);
            full += solid.indices.size() / 3;
            for (const Vec3& p : solid.vertices) {
                lo = glm::min(lo, p);
                hi = glm::max(hi, p);
            }
        }
    }
    const f32 x0 = static_cast<f32>(tx) * VegetationSystem::kFarCliffTile;
    // A sharp corner stands out further than its rounded one, by the
    // least cut and the bevel.
    for (const auto& v : far.mesh.vertices) {
        const Vec3 p = v.position + Vec3 { x0, 0.0f, 0.0f };
        CHECK(glm::all(glm::greaterThan(p, lo - Vec3 { 3.0f })));
        CHECK(glm::all(glm::lessThan(p, hi + Vec3 { 3.0f })));
    }
    const size_t triangles = far.mesh.indices.size() / 3;
    CHECK(triangles * 2 < full);
    const auto again =
        VegetationSystem::buildFarCliffTile(params, blocks, 1.0f, tx, 0);
    CHECK(again.mesh.indices == far.mesh.indices);
    // Packed for the disk, it comes back the same to the eye.
    const vector<u8> bytes = assets::packStone(far.mesh);
    render::MeshData back;
    REQUIRE(assets::unpackStone(bytes, back));
    CHECK(back.indices.size() == far.mesh.indices.size());
    REQUIRE(back.vertices.size() == far.mesh.vertices.size());
    // The codec may turn a triangle's three corners about.
    for (size_t i = 0; i < back.indices.size(); i += 3) {
        Vec3 was { 0.0f };
        Vec3 is { 0.0f };
        for (size_t k = i; k < i + 3; ++k) {
            was += far.mesh.vertices[far.mesh.indices[k]].position;
            is += back.vertices[back.indices[k]].position;
        }
        CHECK(glm::distance(was, is) < 0.1f);
    }
    CHECK(bytes.size() * 5 <
          far.mesh.vertices.size() * sizeof(render::MeshVertex));
    CHECK(!assets::unpackStone({ bytes.begin(), bytes.end() - 7 }, back));
    CHECK(back.indices.empty());
    MESSAGE("far cliff tile " << tx << " 0: " << triangles << " triangles of "
                              << full << ", " << far.milliseconds << " ms");
}

TEST_CASE("cliffs: a talus at the foot of the blocks, nothing inside them") {
    using render::CliffTops;
    using Family = VegetationSystem::PropFamily;
    render::TerrainParams params;
    const rock::CliffParams blocks;
    u32 rocky = 0;
    u32 onLedges = 0;
    u32 stones = 0;
    u32 large = 0;
    for (i32 cz = 0; cz < 24 && rocky < 6; ++cz) {
        for (i32 cx = 0; cx < 24 && rocky < 6; ++cx) {
            const auto tops = CliffTops::build(params, blocks, cx, cz);
            if (!tops) {
                CHECK(hashBuckets(render::standingProps(params, &blocks, cx,
                                                        cz)) ==
                      hashBuckets(render::scatterProps(params, cx, cz)));
                continue;
            }
            ++rocky;
            const auto props = render::standingProps(params, &blocks, cx, cz);
            const auto scattered = render::scatterProps(params, cx, cz);
            CHECK(hashBuckets(props) ==
                  hashBuckets(render::standingProps(params, &blocks, cx, cz)));
            for (u32 v = 0; v < VegetationSystem::kVariantCount; ++v) {
                const Family family = VegetationSystem::familyOf(v);
                for (const auto& prop : props[v]) {
                    const Vec3 at { prop.positionScale };
                    const f32 top = tops->topAt(at.x, at.z);
                    if (top > 0.5f * CliffTops::kNone) {
                        CHECK(top - at.y < 1.0f);
                        onLedges += at.y > render::terrain::height(
                                                   params, at.x, at.z) +
                                               1.0f
                                        ? 1
                                        : 0;
                        continue;
                    }
                    const f32 talus = tops->talusAt(
                        params, at.x, at.z,
                        render::terrain::height(params, at.x, at.z));
                    CHECK(talus >= 0.0f);
                    CHECK(talus <= 1.0f);
                    // The boulders of the open ground are of any size.
                    const bool shed = std::none_of(
                        scattered[v].begin(), scattered[v].end(),
                        [&](const auto& other) {
                            return Vec3 { other.positionScale } == at;
                        });
                    if (family == Family::Rock && talus > 0.0f && shed) {
                        // The large ones lie against the rock.
                        const i32 i = static_cast<i32>(at.x - tops->x0);
                        const i32 j = static_cast<i32>(at.z - tops->z0);
                        const i32 near = tops->nearest[static_cast<size_t>(
                            j * tops->cells + i)];
                        const f32 away = glm::length(
                            Vec2 { static_cast<f32>(near % tops->cells - i),
                                   static_cast<f32>(near / tops->cells - j) });
                        ++stones;
                        if (prop.positionScale.w > 0.8f) {
                            ++large;
                            CHECK(away < 5.0f);
                        }
                    }
                }
            }
        }
    }
    REQUIRE(rocky > 0);
    CHECK(onLedges > 0);
    CHECK(large > 10);
    CHECK(stones > 2 * large);
    MESSAGE(rocky << " rocky chunks: " << stones << " stones shed, " << large
                  << " of them large, " << onLedges << " plants on ledges");
}

TEST_CASE("cliffs: no block stands over ground levelled by hand") {
    // A village pad cut flat into a hillside, one chunk of it: its banks
    // are as steep as any cliff.
    constexpr i32 kCx = 0;
    constexpr i32 kCz = 5;
    constexpr f32 kPad = 109.6f;
    constexpr u32 kSamples = 65;
    const f32 size = render::TerrainSystem::kChunkSize;
    render::TerrainParams params;
    auto patches = std::make_shared<render::HeightPatches>();
    patches->chunkSize = size;
    render::HeightPatch pad { .samples = kSamples };
    const f32 x0 = static_cast<f32>(kCx) * size;
    const f32 z0 = static_cast<f32>(kCz) * size;
    for (u32 row = 0; row < kSamples; ++row) {
        for (u32 col = 0; col < kSamples; ++col) {
            const f32 x = x0 + size * static_cast<f32>(col) / (kSamples - 1);
            const f32 z = z0 + size * static_cast<f32>(row) / (kSamples - 1);
            pad.deltas.push_back(kPad -
                                 render::terrain::height(params, x, z));
        }
    }
    patches->chunks.emplace(render::HeightPatches::keyOf(kCx, kCz),
                            std::move(pad));
    params.patches = patches;
    CHECK(!render::terrain::handShaped(params, x0 - 20.0f, z0 + 30.0f));

    u32 shaped = 0;
    u32 covered = 0;
    u32 triangles = 0;
    for (i32 cz = kCz - 1; cz <= kCz + 1; ++cz) {
        for (i32 cx = kCx - 1; cx <= kCx + 1; ++cx) {
            const auto solid =
                VegetationSystem::chunkCliffSolid(params, {}, cx, cz);
            triangles += static_cast<u32>(solid.indices.size() / 3);
            for (f32 z = z0 + 3.0f; z < z0 + size - 2.0f; z += 4.0f) {
                for (f32 x = x0 + 3.0f; x < x0 + size - 2.0f; x += 4.0f) {
                    if (!render::terrain::handShaped(params, x, z)) {
                        continue;
                    }
                    ++shaped;
                    for (size_t i = 0; i + 2 < solid.indices.size(); i += 3) {
                        const Vec3& a = solid.vertices[solid.indices[i]];
                        const Vec3& b = solid.vertices[solid.indices[i + 1]];
                        const Vec3& c = solid.vertices[solid.indices[i + 2]];
                        const f32 area = (b.x - a.x) * (c.z - a.z) -
                                         (b.z - a.z) * (c.x - a.x);
                        if (std::abs(area) < 1.0e-6f) {
                            continue;
                        }
                        const f32 u = ((x - a.x) * (c.z - a.z) -
                                       (z - a.z) * (c.x - a.x)) / area;
                        const f32 v = ((b.x - a.x) * (z - a.z) -
                                       (b.z - a.z) * (x - a.x)) / area;
                        if (u < 0.0f || v < 0.0f || u + v > 1.0f) {
                            continue;
                        }
                        const f32 y =
                            a.y + (b.y - a.y) * u + (c.y - a.y) * v;
                        covered += y > kPad + 1.0f ? 1u : 0u;
                    }
                }
            }
        }
    }
    CHECK(shaped > 500);
    CHECK(triangles > 0); // the hillside around it is masoned still
    CHECK(covered == 0);
}
