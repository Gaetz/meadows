// The pure-CPU prop scatter (worker-side): masks + scatterProps. Split
// from VegetationSystem.cpp — one TU per trade (scatter / assets /
// streaming / render); the class stays whole in the header. The RNG
// draw order is the contract (VegetationScatterTest).
#include "engine/render/landscape/VegetationSystem.hpp"

#include <chrono>
#include <algorithm>
#include <cmath>
#include <limits>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Math.hpp"
#include "engine/render/landscape/PropEncoding.hpp"
#include "engine/render/landscape/TerrainSystem.hpp"
#include "engine/render/landscape/TreeSpecies.hpp"
#include "engine/terrain/PathField.hpp"

namespace render {

namespace {

// hashU32 / HashRng live in engine/core/Hash.hpp (shared scatter hash family).
using core::hashU32;
using core::HashRng;
using PropFamily = VegetationSystem::PropFamily;

// Bush clumps: medium-frequency blobs so shrubs come in family groups —
// and, crossed with the forest-edge factor, break its isoline into clusters
// instead of tracing it as a string.
f32 bushClumpMask(u32 seed, f32 x, f32 z) {
    const f32 blob = terrain::noise01(seed ^ 0x452821e6u, x / 13.0f,
                                      z / 13.0f);
    return glm::smoothstep(0.52f, 0.66f, blob);
}

// The forest belt thinned by aridity into savanna: the steppe keeps
// isolated trees (~1/5 density), the arid core almost none — the SAME
// dryBand vocabulary as the shader's withered-grass deposit, so the
// trees (and their floor litter) thin exactly where the ground dries.
f32 aridForestAt(const TerrainParams& params, f32 x, f32 z) {
    f32 forest = forestAt(params, x, z);
    forest *= 1.0f -
              0.88f * glm::smoothstep(
                          0.08f, 0.38f,
                          terrain::regionFieldsAt(params, x, z).sandiness);
    return forest;
}

// --- The scatter rules ------------------------------------------------
// Every prop family scatters through ONE loop over a rule table: a
// jittered candidate grid, the terrain probe, the common gates (sea,
// slope, tree line, local water), the family's accept hook, then the
// placement draws. The per-candidate RNG draw ORDER is the contract
// (VegetationScatterTest golden): position (2 draws), whatever the
// accept hook draws, then variant (when drawn), scale, yaw,
// [preAccept], tint, phase. A rule turned along the bedding still takes
// its yaw draw: it becomes the jitter round the regional strike. The gates are pure (no draw), so their
// order against the hook never moves a draw.

// The chunk the loop scatters into (shared by the hooks).
struct ChunkScatter {
    const TerrainParams& params;
    const terrain::WaterBodiesSubset& water;
    VegetationSystem::VariantBuckets& buckets;
    f32 treeFadeEnd;
    ScatterTiming* timing { nullptr }; // bench census, null in the game
};

// One candidate after the terrain probe.
struct Candidate {
    f32 x;
    f32 z;
    f32 h;
    Vec3 n;
    f32 slope; // 1 - n.y
};

// What the loop places for an accepted candidate. Pre-filled from the
// rule's columns; the accept hook may override it (the tree rule's
// altitude bands pick their own variant range, scale and even family).
struct Placement {
    u32 firstVariant;
    u32 variantCount;
    f32 y;
    f32 scaleMin;
    // Width of the scale range, carried as such (not as a max): the
    // span is what the scale draw multiplies, and a literal span does
    // not round-trip through (min + span) - min in float.
    f32 scaleSpan;
    f32 fadeEnd;
    bool textured;
    bool rigid;
    bool drawn { false }; // the accept hook drew the variant itself
};

// How the variant slot is chosen: one RNG draw across the family's
// slots, or fixed by the accept hook (habitat-picked species).
enum class VariantPick : u8 { Draw, Fixed };

// Which way a prop faces: any (the yaw draw as it comes), or along the
// regional bedding (terrain::beddingAt), the draw a jitter round it.
enum class Orient : u8 { Free, Bedding };
constexpr f32 kBeddingJitter = 0.26f; // radians either side (15 degrees)

constexpr f32 kNoSeaGate = -std::numeric_limits<f32>::infinity();
constexpr f32 kNoSlopeGate = std::numeric_limits<f32>::infinity();

struct ScatterRule {
    u32 salt;
    f32 spacing;     // meters between candidates
    f32 seaMargin;   // reject h < seaLevel + margin (kNoSeaGate = none)
    f32 slopeMax;    // reject slope > max (kNoSlopeGate = none)
    f32 slopeMin;    // reject slope < min (0 = none)
    f32 waterMargin; // underLocalWater margin (m)
    bool belowTreeLine; // reject h >= treeLine
    PropFamily family;
    VariantPick pick;
    Orient orient;
    f32 scaleMin;
    f32 scaleSpan;
    f32 ySink;   // seat below the terrain point (m)
    f32 fadeEnd; // reach (m); the trees take the live ring value
    bool textured;
    bool rigid;
    // Plants/mass: acceptance by species slot (tall grass, fern,
    // dandelion, shrub) — each density tunes independently.
    f32 speciesAccept[4];
    // The accept's own grass-weight floor (0 = none): the chunk skips
    // the rule outright when its grass-presence ceiling is under it —
    // no candidate could pass (terrain::grassPresenceCeiling).
    f32 grassFloor;
    // Draws the rule's acceptance; may rewrite `out`.
    bool (*accept)(const ChunkScatter&, const ScatterRule&, const Candidate&,
                   HashRng&, Placement& out);
    // Optional veto AFTER the variant/scale/yaw draws and BEFORE the
    // tint/phase draws, for footprints that need their yaw first; may
    // reseat `y` and shrink `scale` to the room there is.
    bool (*preAccept)(const ChunkScatter&, const Candidate&, u32 variant,
                      f32& scale, f32 yaw, f32& y);
};

// Trees: forest belts on gentle grassy mid-altitude ground.
// The WALLS around a candidate, read off the heights `reach` away in
// six directions: `rise` is the steepest climb to one of them (the
// candidate lies at the foot of a wall), `drop` the steepest fall (it
// lies at a brink), both as rise over run, 0 or more.
struct WallsNear {
    f32 rise { 0.0f };
    f32 drop { 0.0f };
};

// From this rise over run on, what stands `reach` away is a wall, the
// ground the masoned cliffs cover (rock/Cliff.hpp) with blocks that
// stand a couple of metres proud of it. That ground rises 1.19 for 1
// at a point (terrain::kWalkableSlope); read from its foot over the
// reach, a wall shows a little less.
constexpr f32 kWallRise = 1.0f;

WallsNear wallsNear(const TerrainParams& params, const Candidate& c,
                    f32 reach) {
    constexpr f32 kRing[6][2] = { { 1.0f, 0.0f },   { 0.5f, 0.8660254f },
                                  { -0.5f, 0.8660254f }, { -1.0f, 0.0f },
                                  { -0.5f, -0.8660254f },
                                  { 0.5f, -0.8660254f } };
    WallsNear walls;
    for (const auto& dir : kRing) {
        const f32 climb = (terrain::height(params, c.x + dir[0] * reach,
                                           c.z + dir[1] * reach) -
                           c.h) /
                          reach;
        walls.rise = glm::max(walls.rise, climb);
        walls.drop = glm::max(walls.drop, -climb);
    }
    return walls;
}

// The species at home at a spot share the variant's own draw, taken here at
// its place in the order; none at home = no draw, the caller's range stands.
void drawSpecies(const TerrainParams& params,
                 const vector<TreeHabitat>& species, u32 first,
                 const Candidate& c, f32 ofTreeLine, HashRng& rng,
                 Placement& out) {
    const i32 kind = pickSpecies(params, species, c.x, c.z, ofTreeLine, rng);
    if (kind >= 0) {
        out.firstVariant = first + static_cast<u32>(kind);
        out.drawn = true;
    }
}

bool acceptTree(const ChunkScatter& chunk, const ScatterRule&,
                const Candidate& c, HashRng& rng, Placement& out) {
    const f32 forest = aridForestAt(chunk.params, c.x, c.z);
    // Density halving done on the acceptance rather than the spacing so
    // the grid keeps its resolution (spacing x sqrt(2) would truncate).
    if (forest < 0.05f || rng.next() >= forest * 0.475f) {
        return false;
    }
    // Hard against the foot of a wall a trunk would stand inside the
    // cliff's blocks.
    constexpr f32 kBlockFoot = 3.0f;
    if (wallsNear(chunk.params, c, kBlockFoot).rise >= kWallRise) {
        return false;
    }
    // ALTITUDE BANDS, fractions of the tree line: broadleaf country low,
    // a mixed belt, conifers up to the line (the forest thins and
    // stunts over its last stretch — a real treeline dissolves), then a
    // krummholz band of bushes just past it. Grass and rock own
    // everything above.
    const f32 h01 = c.h / terrain::treeLine(chunk.params);
    if (h01 >= 1.0f) {
        if (h01 < 1.15f && rng.next() < 0.35f) {
            // Krummholz: a bush placed by the tree rule.
            const auto& bushes =
                VegetationSystem::familyTraits(PropFamily::Bush);
            out.firstVariant = bushes.first;
            out.variantCount = bushes.count;
            out.y = c.h - 0.05f;
            out.scaleMin = 0.8f;
            out.scaleSpan = 1.5f - 0.8f;
            out.fadeEnd = 660.0f;
            if (chunk.params.treeFlora) {
                drawSpecies(chunk.params, chunk.params.treeFlora->shrubs,
                            bushes.first, c, h01, rng, out);
            }
            return true;
        }
        return false;
    }
    const f32 lineFade = 1.0f - glm::smoothstep(0.82f, 1.0f, h01);
    if (rng.next() >= lineFade) {
        return false;
    }
    out.firstVariant = 0;
    out.variantCount = VegetationSystem::kBroadleafVariants;
    if (h01 >= 0.7f) { // conifer belt
        out.firstVariant = VegetationSystem::kBroadleafVariants;
        out.variantCount = VegetationSystem::kTreeVariants -
                           VegetationSystem::kBroadleafVariants;
    } else if (h01 >= 0.45f) { // mixed belt
        out.variantCount = VegetationSystem::kTreeVariants;
    }
    const f32 stunt = 0.55f + 0.45f * lineFade;
    const f32 scaleMin = chunk.params.treeScaleMin * stunt;
    const f32 scaleMax = chunk.params.treeScaleMax * stunt;
    out.scaleMin = scaleMin;
    out.scaleSpan = scaleMax - scaleMin;
    out.fadeEnd = chunk.treeFadeEnd;
    // Where none is at home the bands above decide.
    if (chunk.params.treeFlora) {
        drawSpecies(chunk.params, chunk.params.treeFlora->variants, 0, c, h01,
                    rng, out);
    }
    return true;
}

// Rocks: sparse everywhere, denser on rocky/alpine ground.
bool acceptRock(const ChunkScatter& chunk, const ScatterRule&,
                const Candidate& c, HashRng& rng, Placement&) {
    const auto weights =
        terrain::materialWeightsAt(chunk.params, c.x, c.z, c.h, c.n);
    // Boulders belong to rocky and alpine ground first, meadows get the
    // occasional loner.
    const f32 chance = 0.08f + 0.42f * weights.rock + 0.32f * weights.snow;
    return !(rng.next() >= chance);
}

// Scree boulders: the blocks a wall has shed, lying in the talus at its
// foot — the scree band of terrain_weights.glsl (without its wander)
// under real rock exposure, gathered in fields.
bool acceptScreeBoulder(const ChunkScatter& chunk, const ScatterRule&,
                        const Candidate& c, HashRng& rng, Placement&) {
    const f32 band = glm::smoothstep(0.07f, 0.14f, c.slope) *
                     (1.0f - glm::smoothstep(0.16f, 0.26f, c.slope));
    f32 chance = 0.0f;
    if (band > 0.0f) {
        const f32 exposure = terrain::rockExposureAt(chunk.params, c.x, c.z);
        if (exposure > 0.05f) {
            const f32 field = glm::smoothstep(
                0.35f, 0.70f,
                terrain::noise01(chunk.params.seed ^ 0x5c4ee0b1u,
                                 c.x * 0.045f, c.z * 0.045f));
            chance = 0.45f * band * exposure * field;
        }
    }
    // The TALUS proper: whatever the ground's slope, the foot of a wall
    // carries what the wall has shed, thick against it and thinning
    // out.
    constexpr f32 kTalusNear = 6.0f;
    constexpr f32 kTalusFar = 13.0f;
    if (wallsNear(chunk.params, c, kTalusNear).rise >= kWallRise) {
        chance = glm::max(chance, 0.6f);
    } else if (wallsNear(chunk.params, c, kTalusFar).rise >= kWallRise) {
        chance = glm::max(chance, 0.25f);
    }
    return !(rng.next() >= chance);
}

// Slope rocks: the blocks that lie about a hillside between its crags,
// each on its own, more of them on some shoulders than on others. How many
// and how large is TerrainParams'; many small ones for a large one.
constexpr f32 kBoulderWidth = 1.5f; // of the base boulder types, scale 1

bool acceptSlopeRock(const ChunkScatter& chunk, const ScatterRule&,
                     const Candidate& c, HashRng& rng, Placement& out) {
    const TerrainParams& params = chunk.params;
    if (params.slopeRocks <= 0.0f) {
        return false;
    }
    constexpr f32 kBareShare = 0.12f; // what the emptier ground keeps
    const f32 field = glm::smoothstep(
        0.40f, 0.66f,
        terrain::noise01(params.seed ^ 0x51a9e0c5u, c.x * 0.016f,
                         c.z * 0.016f));
    const f32 chance = params.slopeRocks *
                       glm::smoothstep(0.02f, 0.07f, c.slope) *
                       glm::mix(kBareShare, 1.0f, field);
    if (rng.next() >= chance) {
        return false;
    }
    // At the foot of a wall lies its talus, not a lone block.
    constexpr f32 kBlockFoot = 3.0f;
    if (wallsNear(params, c, kBlockFoot).rise >= kWallRise) {
        return false;
    }
    const f32 draw = rng.next();
    out.scaleMin = glm::mix(params.slopeRockSizeMin, params.slopeRockSizeMax,
                            draw * draw) /
                   kBoulderWidth;
    out.scaleSpan = 0.0f;
    return true;
}

// A block of metres leaves no daylight under its lower side: it is sunk
// until its root reaches the ground there. Refused where that would bury
// it, and over a trunk.
bool preAcceptSlopeRock(const ChunkScatter& chunk, const Candidate& c, u32,
                        f32& scale, f32, f32& y) {
    // Mesh units of the base boulder types.
    constexpr f32 kRadius = 0.7f;
    constexpr f32 kRoot = 0.3f;
    constexpr f32 kMostSunk = 0.45f;
    const f32 reach = kRadius * scale;
    const auto& trees = VegetationSystem::familyTraits(PropFamily::Tree);
    for (u32 v = trees.first; v < trees.end(); ++v) {
        for (const VegetationSystem::Instance& tree : chunk.buckets[v]) {
            const f32 dx = tree.positionScale.x - c.x;
            const f32 dz = tree.positionScale.z - c.z;
            const f32 clear = reach + 0.3f * tree.positionScale.w;
            if (dx * dx + dz * dz < clear * clear) {
                return false;
            }
        }
    }
    constexpr f32 kD = 0.70710678f;
    constexpr f32 kRing[8][2] = { { 1.0f, 0.0f },  { kD, kD },
                                  { 0.0f, 1.0f },  { -kD, kD },
                                  { -1.0f, 0.0f }, { -kD, -kD },
                                  { 0.0f, -1.0f }, { kD, -kD } };
    f32 lowest = c.h;
    for (const auto& dir : kRing) {
        lowest = glm::min(lowest, terrain::height(chunk.params,
                                                  c.x + dir[0] * reach,
                                                  c.z + dir[1] * reach));
    }
    y = glm::min(c.h - 0.1f * scale, lowest + kRoot * scale);
    return c.h - y <= kMostSunk * scale;
}

// Pebbles: the ground-clutter read (docs/PAYSAGE.md §1.7) — small
// stones: dense along the grass/rock blend
// band (cross-scatter — stones spill into the fringe grass), sparse
// elsewhere on rocky or bare-dirt ground.
bool acceptPebble(const ChunkScatter& chunk, const ScatterRule&,
                  const Candidate& c, HashRng& rng, Placement&) {
    const auto weights =
        terrain::materialWeightsAt(chunk.params, c.x, c.z, c.h, c.n);
    // The blend band peaks at 50/50 grass/rock; the stony (2) and
    // bare-dirt (3) ground variants carry extra loners. Pure meadow
    // keeps only a thin floor — the plants own the grassy read, pebbles
    // own the transition.
    const f32 band = 4.0f * weights.grass * weights.rock;
    f32 chance = 0.02f + 0.45f * band + 0.10f * weights.rock;
    const u32 zone = terrain::grassZoneAt(c.x, c.z).variantA;
    if (zone == 2 || zone == 3) {
        chance *= 1.6f;
    }
    return !(rng.next() >= chance);
}

// Forest-floor debris (stumps, fallen trunks): forest interior only —
// debris is what a forest floor leaves behind; a savanna floor keeps no
// litter.
bool acceptDebris(const ChunkScatter& chunk, const ScatterRule&,
                  const Candidate& c, HashRng& rng, Placement&) {
    const f32 forest = aridForestAt(chunk.params, c.x, c.z);
    return !(forest < 0.55f || rng.next() >= 0.16f * forest);
}

// The fallen trunk needs its yaw and footprint BEFORE acceptance (tree
// clearance, ground probes).
bool preAcceptDebris(const ChunkScatter& chunk, const Candidate& c,
                     u32 variant, f32& scale, f32 yaw, f32& y) {
    const auto& debris = VegetationSystem::familyTraits(PropFamily::Debris);
    const bool log = variant == debris.first + 1;
    // tree.vert maps local X to (cos yaw, 0, sin yaw).
    const f32 halfLen = log ? 1.1f * scale : 0.0f;
    const f32 dx = dmath::cos(yaw) * halfLen;
    const f32 dz = dmath::sin(yaw) * halfLen;
    // Trees landed first (rule order): reject debris lying into a
    // standing trunk — bark-on-bark interpenetration z-fights.
    // Segment-to-base distance in XZ; same-chunk trees only (a
    // neighbour's tree can still graze a log near the border — rare,
    // accepted).
    const auto& trees = VegetationSystem::familyTraits(PropFamily::Tree);
    for (u32 tv = trees.first; tv < trees.end(); ++tv) {
        for (const VegetationSystem::Instance& tree : chunk.buckets[tv]) {
            const f32 tx = tree.positionScale.x - c.x;
            const f32 tz = tree.positionScale.z - c.z;
            const f32 along =
                halfLen > 0.0f
                    ? glm::clamp(tx * (dx / halfLen) + tz * (dz / halfLen),
                                 -halfLen, halfLen)
                    : 0.0f;
            const f32 ox =
                tx - (halfLen > 0.0f ? along * (dx / halfLen) : 0.0f);
            const f32 oz =
                tz - (halfLen > 0.0f ? along * (dz / halfLen) : 0.0f);
            // Bark radius grows with the tree scale (the collision box
            // uses 0.28 x scale) + log girth.
            const f32 r = 0.7f + 0.3f * tree.positionScale.w;
            if (ox * ox + oz * oz < r * r) {
                return false;
            }
        }
    }
    if (log) {
        // Props carry yaw only (no slope alignment) — probe the ground
        // along the axis, reject ground a straight log cannot lie on,
        // seat on the CREST (a half-buried log leaves a grazing surface
        // that z-fights the terrain).
        const f32 hA = terrain::height(chunk.params, c.x + dx, c.z + dz);
        const f32 hB = terrain::height(chunk.params, c.x - dx, c.z - dz);
        const f32 hi = glm::max(c.h, glm::max(hA, hB));
        const f32 lo = glm::min(c.h, glm::min(hA, hB));
        if (hi - lo > 0.30f * scale) {
            return false;
        }
        y = hi - 0.05f * scale;
    }
    return true;
}

// Plants + mass tier: the photoreal understory (docs/PAYSAGE.md §1.7
// palier 2). Textured cutout scans picked by HABITAT: fern inside
// forests, shrub on their edges, dandelion in open meadow, tall grass
// anywhere grassy. Two rules over the SAME habitat/colony/zone logic:
// the hero plants (sparse, focal), then the mass tier — cheap clones at
// high density and shorter reach, the carpet the heroes sit on. Same
// colony field, so carpets and heroes agree.
bool acceptPlant(const ChunkScatter& chunk, const ScatterRule& rule,
                 const Candidate& c, HashRng& rng, Placement& out) {
    if (terrain::materialWeightsAt(chunk.params, c.x, c.z, c.h, c.n).grass <
        rule.grassFloor) {
        return false;
    }
    const f32 forest = forestAt(chunk.params, c.x, c.z);
    // Habitat pick.
    u32 species = 0; // tall grass
    if (forest > 0.4f) {
        species = 1; // fern
    } else if (forest > 0.15f) {
        species = 3; // shrub
    } else if (rng.next() < 0.35f) {
        species = 2; // dandelion
    }
    f32 accept = rule.speciesAccept[species];
    // COLONY noise (~12 m, per species): nature grows in patches —
    // dense hearts, empty clearings.
    const f32 colony = glm::smoothstep(
        0.45f, 0.75f,
        terrain::noise01(chunk.params.seed ^ (0xa11c03du + species),
                         c.x * 0.08f, c.z * 0.08f));
    accept *= 2.0f * colony;
    // Worn/dirt ground variants carry fewer plants.
    const u32 zone = terrain::grassZoneAt(c.x, c.z).variantA;
    if (zone == 1 || zone == 3) {
        accept *= 0.5f;
    }
    if (rng.next() >= accept) {
        return false;
    }
    out.firstVariant = VegetationSystem::familyTraits(rule.family).first +
                       species;
    return true;
}

// Bushes: grassy ground, biased toward forest edges.
bool acceptBush(const ChunkScatter& chunk, const ScatterRule& rule,
                const Candidate& c, HashRng& rng, Placement& out) {
    // 0.5 keeps bushes alive in the alpine biome (grassPresence 0.6);
    // arid scrub stays excluded.
    if (terrain::materialWeightsAt(chunk.params, c.x, c.z, c.h, c.n).grass <
        rule.grassFloor) {
        return false;
    }
    // Clumps gate everything (bushes come in family groups); the
    // forest-edge factor then biases WHICH clumps are lush, without
    // tracing the treeline as a string.
    // A FRINGE of scrub lines the foot and the brink of a wall, clump
    // or no clump: the cliff does not end on mown grass.
    constexpr f32 kFringe = 4.0f;
    const WallsNear walls = wallsNear(chunk.params, c, kFringe);
    const f32 fringe =
        glm::max(walls.rise, walls.drop) >= kWallRise ? 0.45f : 0.0f;
    const f32 clump = bushClumpMask(chunk.params.seed, c.x, c.z);
    if (clump < 0.05f && fringe <= 0.0f) {
        return false;
    }
    const f32 forest = forestAt(chunk.params, c.x, c.z);
    const f32 edge = forest * (1.0f - forest) * 4.0f;
    if (rng.next() >= glm::max(clump * (0.35f + 0.65f * edge), fringe)) {
        return false;
    }
    if (chunk.params.treeFlora) {
        drawSpecies(chunk.params, chunk.params.treeFlora->shrubs,
                    VegetationSystem::kFirstBush, c,
                    c.h / terrain::treeLine(chunk.params), rng, out);
    }
    return true;
}

// Cliff outcrops: on the steep bare faces, as many as the face is cliff.
// The candidates are a grid in plan, where a steep face is narrow: the
// chance grows with the face's true area (1 / normal.y), all kept from
// kFullSteepness on, so a wall and a bank carry the same masses per
// square metre of rock.
bool acceptOutcrop(const ChunkScatter& chunk, const ScatterRule&,
                   const Candidate& c, HashRng& rng, Placement& out) {
    const TerrainParams& params = chunk.params;
    if (params.outcropDensity <= 0.0f) {
        return false;
    }
    const f32 cliff =
        terrain::materialWeightsAt(params, c.x, c.z, c.h, c.n).cliff;
    out.scaleMin = params.outcropScaleMin;
    out.scaleSpan =
        glm::max(params.outcropScaleMax - params.outcropScaleMin, 0.0f);
    constexpr f32 kFullSteepness = 2.5f; // 1 / normal.y: about 66 degrees
    const f32 area =
        glm::min(1.0f / glm::max(c.n.y, 0.05f), kFullSteepness) /
        kFullSteepness;
    return !(rng.next() >= cliff * area * params.outcropDensity);
}

// A mass only stands where nobody walks, and no larger than the room
// there is: the drawn scale shrinks until the footprint clears the paths
// and the water and covers little walkable ground; none fits = no mass.
// Then it is seated so its root reaches the ground on the downhill side.
bool preAcceptOutcrop(const ChunkScatter& chunk, const Candidate& c, u32,
                      f32& scale, f32, f32& y) {
    // Calibrated on the base outcrop and slab types, mesh units: the
    // widest plan radius and the shallower root.
    constexpr f32 kRadius = 5.5f;
    constexpr f32 kRoot = 3.5f;
    constexpr f32 kShrink[] = { 1.0f, 0.75f, 0.55f, 0.4f };
    // Eight probes round the footprint (unit directions, no trig).
    constexpr f32 kD = 0.70710678f;
    constexpr f32 kRing[8][2] = { { 1.0f, 0.0f },  { kD, kD },
                                  { 0.0f, 1.0f },  { -kD, kD },
                                  { -1.0f, 0.0f }, { -kD, -kD },
                                  { 0.0f, -1.0f }, { kD, -kD } };
    constexpr u32 kWalkableMost = 2; // of the nine probes: a quarter
    const TerrainParams& params = chunk.params;
    for (const f32 share : kShrink) {
        const f32 s = scale * share;
        if (s < params.outcropScaleMin * 0.5f) {
            break;
        }
        const f32 reach = kRadius * s;
        if (terrain::onPath(params, c.x, c.z, kPathClearance + reach)) {
            continue;
        }
        u32 walkable = c.slope < terrain::kWalkableSlope ? 1u : 0u;
        f32 lowest = c.h;
        bool wet = false;
        for (const auto& dir : kRing) {
            const f32 px = c.x + dir[0] * reach * 0.7f;
            const f32 pz = c.z + dir[1] * reach * 0.7f;
            const f32 h = terrain::height(params, px, pz);
            if (1.0f - terrain::normal(params, px, pz).y <
                terrain::kWalkableSlope) {
                ++walkable;
            }
            lowest = glm::min(lowest, h);
            wet = wet || terrain::underLocalWater(params, chunk.water, px,
                                                  pz, h, 0.3f);
        }
        // A drop of several footprints is a wall this mass cannot root
        // in: a smaller one may.
        if (wet || walkable > kWalkableMost || c.h - lowest > 3.0f * reach) {
            continue;
        }
        scale = s;
        y = glm::min(c.h - 0.3f * s, lowest + kRoot * s - 0.5f);
        return true;
    }
    return false;
}

// Rule ORDER is part of the contract: a family's bucket keeps its push
// order (the krummholz bushes land before the bush rule's own), and the
// debris veto reads the trees already placed.
constexpr ScatterRule kRules[] = {
    // Trees: 2x the candidate spacing = 1/4 the density — tall forests,
    // not hedges of them. Sunk so leaning trunks never float on slopes.
    // Scale (TerrainParams::treeScaleMin / Max), variant range and reach
    // come from the altitude bands (acceptTree).
    { .salt = 0x2545f491u,
      .spacing = 8.0f,
      .seaMargin = 3.0f,
      .slopeMax = 0.3f,
      .waterMargin = 1.0f,
      .belowTreeLine = false,
      .family = PropFamily::Tree,
      .pick = VariantPick::Draw,
      .scaleMin = 1.0f,
      .scaleSpan = 0.0f,
      .ySink = 0.9f,
      .fadeEnd = 880.0f,
      .textured = false,
      .rigid = false,
      .speciesAccept = {},
      .grassFloor = 0.0f,
      .accept = acceptTree,
      .preAccept = nullptr },
    // Rocks: shoreline boulders stay (0.5 m), no cliff faces; the
    // fresh-water test keeps them (and their colliders) out of lake
    // sheets and rivers. Generated stone (triplanar, no uv), rigid; 25%
    // shorter reach than trees.
    { .salt = 0x8f14ab5du,
      .spacing = 7.5f,
      .seaMargin = 0.5f,
      .slopeMax = 0.55f,
      .waterMargin = 0.3f,
      .belowTreeLine = false,
      .family = PropFamily::Rock,
      .pick = VariantPick::Draw,
      .scaleMin = 0.5f,
      .scaleSpan = 2.0f - 0.5f,
      .ySink = 0.10f,
      .fadeEnd = 660.0f,
      .textured = false,
      .rigid = true,
      .speciesAccept = {},
      .grassFloor = 0.0f,
      .accept = acceptRock,
      .preAccept = nullptr },
    // Scree boulders: the same family, smaller and closer set, on the
    // talus under the walls. After the rock rule: the family's bucket
    // keeps its push order.
    { .salt = 0x61c8a3f7u,
      .spacing = 5.0f,
      .seaMargin = 0.5f,
      .slopeMax = 0.27f,
      .waterMargin = 0.3f,
      .belowTreeLine = false,
      .family = PropFamily::Rock,
      .pick = VariantPick::Draw,
      .scaleMin = 0.4f,
      .scaleSpan = 1.5f - 0.4f,
      .ySink = 0.12f,
      .fadeEnd = 440.0f,
      .textured = false,
      .rigid = true,
      .speciesAccept = {},
      .grassFloor = 0.0f,
      .accept = acceptScreeBoulder,
      .preAccept = nullptr },
    // Pebbles: generated, rigid; short reach — a near-field read.
    { .salt = 0x3e5a91c7u,
      .spacing = 1.8f,
      .seaMargin = 0.5f,
      .slopeMax = 0.6f,
      .waterMargin = 0.05f,
      .belowTreeLine = false,
      .family = PropFamily::Pebble,
      .pick = VariantPick::Draw,
      .scaleMin = 0.06f,
      .scaleSpan = 0.25f - 0.06f,
      .ySink = 0.02f,
      .fadeEnd = 90.0f,
      .textured = false,
      .rigid = true,
      .speciesAccept = {},
      .grassFloor = 0.0f,
      .accept = acceptPebble,
      .preAccept = nullptr },
    // Forest-floor debris: scanned, rigid; the long reach keeps it out
    // of the distance thinning (structural, like the boulders).
    { .salt = 0x7a3f19e5u,
      .spacing = 14.0f,
      .seaMargin = 3.0f,
      .slopeMax = 0.35f,
      .waterMargin = 0.5f,
      .belowTreeLine = true,
      .family = PropFamily::Debris,
      .pick = VariantPick::Draw,
      .scaleMin = 1.2f,
      .scaleSpan = 2.6f - 1.2f,
      .ySink = 0.06f,
      .fadeEnd = 300.0f,
      .textured = true,
      .rigid = true,
      .speciesAccept = {},
      .grassFloor = 0.0f,
      .accept = acceptDebris,
      .preAccept = preAcceptDebris },
    // Hero plants: textured cutouts that sway; density leans on the
    // shader's distance ramp (thin key) — the near field is dense, the
    // far field a deterministic subset.
    { .salt = 0x5c17ba31u,
      .spacing = 3.0f,
      .seaMargin = 0.5f,
      .slopeMax = 0.4f,
      .waterMargin = 0.1f,
      .belowTreeLine = true,
      .family = PropFamily::Plant,
      .pick = VariantPick::Fixed,
      .scaleMin = 0.9f,
      .scaleSpan = 0.6f,
      .ySink = 0.03f,
      .fadeEnd = 60.0f,
      .textured = true,
      .rigid = false,
      .speciesAccept = { 0.18f, 0.32f, 0.20f, 0.14f },
      .grassFloor = 0.55f,
      .accept = acceptPlant,
      .preAccept = nullptr },
    // Mass tier: the same species as cheap clones, denser and shorter.
    { .salt = 0x9dd23b71u,
      .spacing = 2.0f,
      .seaMargin = 0.5f,
      .slopeMax = 0.4f,
      .waterMargin = 0.1f,
      .belowTreeLine = true,
      .family = PropFamily::Mass,
      .pick = VariantPick::Fixed,
      .scaleMin = 0.7f,
      .scaleSpan = 0.6f,
      .ySink = 0.03f,
      .fadeEnd = 35.0f,
      .textured = true,
      .rigid = false,
      .speciesAccept = { 0.35f, 0.55f, 0.35f, 0.25f },
      .grassFloor = 0.55f,
      .accept = acceptPlant,
      .preAccept = nullptr },
    // Bushes: no sea or slope gate (the grass weight gates them); small
    // silhouettes, rock reach.
    { .salt = 0xc1d1f0adu,
      .spacing = 5.0f,
      .seaMargin = kNoSeaGate,
      .slopeMax = kNoSlopeGate,
      .waterMargin = 0.3f,
      .belowTreeLine = false,
      .family = PropFamily::Bush,
      .pick = VariantPick::Draw,
      .scaleMin = 0.7f,
      .scaleSpan = 1.3f - 0.7f,
      .ySink = 0.05f,
      .fadeEnd = 660.0f,
      .textured = false,
      .rigid = false,
      .speciesAccept = {},
      .grassFloor = 0.5f,
      .accept = acceptBush,
      .preAccept = nullptr },
    // Cliff outcrops: the masses of a rock face, a grid tighter than
    // they are wide so they run into one another; only past the slope
    // nobody walks (ramps, scree and passes stay bare by construction),
    // all turned along the regional bedding. Scale comes from
    // TerrainParams (acceptOutcrop), the footprint rules from
    // preAcceptOutcrop. Last: no other family's bucket order moves.
    { .salt = 0x4b1d7c93u,
      .spacing = 7.0f,
      .seaMargin = 1.0f,
      .slopeMax = kNoSlopeGate,
      .slopeMin = terrain::kWalkableSlope,
      .waterMargin = 0.5f,
      .belowTreeLine = false,
      .family = PropFamily::Outcrop,
      .pick = VariantPick::Draw,
      .orient = Orient::Bedding,
      .scaleMin = 0.8f,
      .scaleSpan = 2.5f - 0.8f,
      .ySink = 0.3f,
      .fadeEnd = 880.0f,
      .textured = false,
      .rigid = true,
      .speciesAccept = {},
      .grassFloor = 0.0f,
      .accept = acceptOutcrop,
      .preAccept = preAcceptOutcrop },
    // Slope rocks: the boulder family again, larger and far apart, on the
    // ground a man still climbs. Scale comes from TerrainParams, in metres
    // (acceptSlopeRock).
    { .salt = 0xa7d1586bu,
      .spacing = 9.0f,
      .seaMargin = 1.0f,
      .slopeMax = terrain::kWalkableSlope,
      .slopeMin = 0.02f,
      .waterMargin = 2.0f,
      .belowTreeLine = false,
      .family = PropFamily::Rock,
      .pick = VariantPick::Draw,
      .scaleMin = 1.0f,
      .scaleSpan = 0.0f,
      .ySink = 0.1f,
      .fadeEnd = 660.0f,
      .textured = false,
      .rigid = true,
      .speciesAccept = {},
      .grassFloor = 0.0f,
      .accept = acceptSlopeRock,
      .preAccept = preAcceptSlopeRock },
};

} // namespace

i32 pickSpecies(const TerrainParams& params, const vector<TreeHabitat>& species,
                f32 x, f32 z, f32 ofTreeLine, core::HashRng& rng) {
    constexpr size_t kMost = 32;
    const terrain::RegionFields fields = terrain::regionFieldsAt(params, x, z);
    array<f32, kMost> upTo {};
    const size_t count = glm::min(species.size(), kMost);
    f32 all = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        all += treeSuits(species[i], fields.temperature, fields.biomeWetness,
                         ofTreeLine);
        upTo[i] = all;
    }
    if (all <= 0.0f) {
        return -1;
    }
    const f32 pick = rng.next() * all;
    size_t kind = 0;
    while (kind + 1 < count && pick >= upTo[kind]) {
        ++kind;
    }
    return static_cast<i32>(kind);
}

// Forest belts: broad noise thresholded, so woods come as forests and
// clearings — not confetti. Public: FarTerrain raises and darkens its
// coarse mesh with the SAME mask so the distant forest fringe continues
// the real scatter past the vegetation ring.
f32 forestMask(u32 seed, f32 x, f32 z) {
    const f32 broad =
        terrain::noise01(seed ^ 0x3c6ef372u, x / 105.0f, z / 105.0f);
    const f32 detail =
        terrain::noise01(seed ^ 0xa54ff53au, x / 28.0f, z / 28.0f);
    return glm::smoothstep(0.46f, 0.58f, broad * 0.78f + detail * 0.22f);
}

f32 forestAt(const TerrainParams& params, f32 x, f32 z) {
    const f32 density = terrain::regionFieldsAt(params, x, z).forestDensity;
    return glm::clamp(forestMask(params.seed, x, z) * density, 0.0f, 1.0f);
}

// The rule loop — ONE body for scatterProps (every rule, the exact
// terrain, the chunk buckets) and replayTreeScatter (the tree rule on the
// caller's ground). keep / ground / water / emit are the only seams; the
// draw order inside is the contract (VegetationScatterTest golden).
template <class Keep, class Ground, class Water, class Emit>
void scatterRule(const ChunkScatter& chunk, const ScatterRule& rule, i32 cx,
                 i32 cz, Keep&& keep, Ground&& ground, Water&& water,
                 Emit&& emit) {
    const TerrainParams& params = chunk.params;
    const f32 originX = static_cast<f32>(cx) * TerrainSystem::kChunkSize;
    const f32 originZ = static_cast<f32>(cz) * TerrainSystem::kChunkSize;
    const VegetationSystem::PropFamilyTraits& family =
        VegetationSystem::familyTraits(rule.family);
    const u32 perSide =
        static_cast<u32>(TerrainSystem::kChunkSize / rule.spacing);
    using Clock = std::chrono::steady_clock;
    ScatterTiming::Row* row =
        chunk.timing ? &chunk.timing->rows[static_cast<size_t>(rule.family)]
                     : nullptr;
    const auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<f64, std::milli>(b - a).count();
    };
    for (u32 i = 0; i < perSide * perSide; ++i) {
        if (!keep(i)) {
            continue;
        }
        if (row) {
            ++row->candidates;
        }
        HashRng rng { hashU32(params.seed ^ rule.salt) ^
                      hashU32(static_cast<u32>(cx * 83492791 ^
                                               cz * 297121507) ^
                              i) };
        Candidate c;
        c.x = originX +
              (static_cast<f32>(i % perSide) + rng.next()) * rule.spacing;
        c.z = originZ +
              (static_cast<f32>(i / perSide) + rng.next()) * rule.spacing;
        if (row) {
            const auto t0 = Clock::now();
            ground(c);
            const auto t1 = Clock::now();
            row->groundMs += ms(t0, t1);
            if (c.h < params.seaLevel + rule.seaMargin ||
                c.slope > rule.slopeMax || c.slope < rule.slopeMin ||
                (rule.belowTreeLine && c.h >= terrain::treeLine(params))) {
                continue;
            }
            const bool wet = water(c.x, c.z, c.h, rule.waterMargin);
            row->waterMs += ms(t1, Clock::now());
            if (wet) {
                continue;
            }
            ++row->gated;
        } else {
            ground(c);
            if (c.h < params.seaLevel + rule.seaMargin ||
                c.slope > rule.slopeMax || c.slope < rule.slopeMin ||
                (rule.belowTreeLine && c.h >= terrain::treeLine(params)) ||
                water(c.x, c.z, c.h, rule.waterMargin)) {
                continue;
            }
        }
        Placement p { family.first,   family.count,  c.h - rule.ySink,
                      rule.scaleMin,  rule.scaleSpan, rule.fadeEnd,
                      rule.textured,  rule.rigid };
        const auto tAccept = row ? Clock::now() : Clock::time_point {};
        const bool accepted = rule.accept(chunk, rule, c, rng, p);
        if (row) {
            row->acceptMs += ms(tAccept, Clock::now());
        }
        if (!accepted) {
            continue;
        }
        // Draw order is a CONTRACT: variant, scale, yaw, tint,
        // phase — reordering reseeds every prop in the world.
        u32 variant = p.firstVariant;
        if (rule.pick == VariantPick::Draw && !p.drawn) {
            variant += glm::min(
                static_cast<u32>(rng.next() *
                                 static_cast<f32>(p.variantCount)),
                p.variantCount - 1);
        }
        f32 scale = p.scaleMin + rng.next() * p.scaleSpan;
        f32 yaw = rng.next() * core::kTau;
        if (rule.orient == Orient::Bedding) {
            yaw = terrain::beddingAt(params, c.x, c.z) +
                  (yaw / core::kTau - 0.5f) * 2.0f * kBeddingJitter;
            // An instance yaw stays in [0, tau): the shaders pack the
            // matter flag with it (prop_encoding.glsl, barkLane).
            yaw += yaw < 0.0f ? core::kTau : 0.0f;
            yaw -= yaw >= core::kTau ? core::kTau : 0.0f;
        }
        if (rule.preAccept != nullptr) {
            const auto tPre = row ? Clock::now() : Clock::time_point {};
            const bool ok = rule.preAccept(chunk, c, variant, scale, yaw, p.y);
            if (row) {
                row->acceptMs += ms(tPre, Clock::now());
            }
            if (!ok) {
                continue;
            }
        }
        if (row) {
            ++row->accepted;
        }
        const f32 tint = rng.next();
        const f32 phase = rng.next() * core::kTau;
        emit(VegetationSystem::Instance {
                 .positionScale = { c.x, p.y, c.z, scale },
                 .params = { yaw,
                             tint, // tint jitter / thin key
                             p.rigid ? propenc::rigidPhase(phase) : phase,
                             p.textured ? propenc::texturedFade(p.fadeEnd)
                                        : p.fadeEnd },
             },
             variant);
    }
}

VegetationSystem::VariantBuckets scatterProps(const TerrainParams& params,
                                              i32 cx, i32 cz,
                                              f32 treeFadeEnd,
                                              ScatterTiming* timing) {
    const f32 originX = static_cast<f32>(cx) * TerrainSystem::kChunkSize;
    const f32 originZ = static_cast<f32>(cz) * TerrainSystem::kChunkSize;
    VegetationSystem::VariantBuckets buckets;

    // Chunk-scoped water subset: every candidate below queries only the
    // bodies whose bounds reach this chunk (±8 m slack over the jittered
    // grids) instead of all resident lakes/rivers — bit-identical
    // (WaterBodies.hpp).
    const terrain::WaterBodiesSubset chunkWater =
        params.water
            ? terrain::waterBodiesInRect(
                  *params.water, originX - 8.0f, originZ - 8.0f,
                  originX + TerrainSystem::kChunkSize + 8.0f,
                  originZ + TerrainSystem::kChunkSize + 8.0f)
            : terrain::WaterBodiesSubset {};
    const ChunkScatter chunk { params, chunkWater, buckets, treeFadeEnd,
                               timing };
    // The chunk's grass-presence ceiling: a rule whose grass floor lies
    // above it cannot accept a single candidate (grass <= presence),
    // so its whole candidate loop is skipped — same buckets, same draws
    // for every other rule (each candidate seeds its own rng).
    const f32 presenceCeiling = terrain::grassPresenceCeiling(
        params, originX, originZ, originX + TerrainSystem::kChunkSize,
        originZ + TerrainSystem::kChunkSize);
    for (const ScatterRule& rule : kRules) {
        if (rule.grassFloor > 0.0f && presenceCeiling < rule.grassFloor) {
            if (timing) {
                ++timing->rows[static_cast<size_t>(rule.family)].skipped;
            }
            continue;
        }
        scatterRule(
            chunk, rule, cx, cz, [](u32) { return true; },
            [&](Candidate& c) {
                c.h = terrain::height(params, c.x, c.z);
                c.n = terrain::normal(params, c.x, c.z);
                c.slope = 1.0f - c.n.y;
            },
            [&](f32 x, f32 z, f32 h, f32 margin) {
                // A path is cleared like water is: the rule's water
                // margin widens the clearance with the prop's footprint.
                return terrain::underLocalWater(params, chunkWater, x, z, h,
                                                margin) ||
                       terrain::onPath(params, x, z,
                                       kPathClearance + margin);
            },
            [&](const VegetationSystem::Instance& instance, u32 variant) {
                buckets[variant].push_back(instance);
            });
    }
    return buckets;
}

void replayTreeScatter(
    const TerrainParams& params, i32 cx, i32 cz,
    const std::function<bool(u32 index)>& keep,
    const std::function<TreeReplayGround(f32 x, f32 z)>& ground,
    const std::function<bool(f32 x, f32 z, f32 h, f32 margin)>& underWater,
    const std::function<void(const VegetationSystem::Instance&, u32 variant)>&
        emit) {
    static const ScatterRule* const kTreeRule = [] {
        for (const ScatterRule& rule : kRules) {
            if (rule.family == PropFamily::Tree) {
                return &rule;
            }
        }
        return static_cast<const ScatterRule*>(nullptr);
    }();
    // The tree rule reads neither the water subset nor the buckets
    // (those serve the rock/pebble/debris hooks).
    const terrain::WaterBodiesSubset noWater {};
    VegetationSystem::VariantBuckets noBuckets;
    const ChunkScatter chunk { params, noWater, noBuckets, 880.0f };
    scatterRule(
        chunk, *kTreeRule, cx, cz, keep,
        [&](Candidate& c) {
            const TreeReplayGround g = ground(c.x, c.z);
            c.h = g.h;
            c.slope = g.slope;
            c.n = { 0.0f, 1.0f - g.slope, 0.0f };
        },
        underWater, emit);
}

} // namespace render
