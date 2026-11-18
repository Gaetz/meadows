#include "engine/terrain/generation/PoiPlan.hpp"

#include <iterator>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <unordered_map>

#include <glm/glm.hpp>

#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp"
#include "engine/reflect/Fields.hpp"
#include "engine/terrain/Noise.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"
#include "engine/terrain/generation/ZonePlan.hpp"

namespace render::terraingen {

const char* poiCharacterName(PoiCharacter c) {
    static const char* kNames[] = { "rolling-meadow", "bocage",
                                    "wooded-hills",   "marsh",
                                    "rocky-plateau",  "heath" };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) ==
                  static_cast<size_t>(PoiCharacter::Count));
    return kNames[static_cast<size_t>(c)];
}

namespace {

// One row per PoiType (enum order). The numbers are the hand-tuned
// sculpting values; the shapes are documented on KernelShape.
constexpr PoiTypeTraits kPoiTypes[] = {
    { .name = "summit", .family = PoiFamily::Relief, .shape = KernelShape::Cone },
    { .name = "needle", .family = PoiFamily::Relief, .shape = KernelShape::Cone,
      .needleCone = true },
    { .name = "ridge", .family = PoiFamily::Relief, .shape = KernelShape::Ridge },
    { .name = "mesa", .family = PoiFamily::Relief, .shape = KernelShape::Mesa },
    { .name = "butte", .family = PoiFamily::Relief, .shape = KernelShape::Cone },
    { .name = "escarpment", .family = PoiFamily::Relief,
      .shape = KernelShape::Step, .stepHeightCap = 180.0f,
      .stepBackDrop = 0.65f },
    { .name = "canyon", .family = PoiFamily::Relief, .shape = KernelShape::Trench,
      .waterCourse = true, .alongCourse = true, .dryFallback = PoiType::Ridge },
    { .name = "col", .family = PoiFamily::Relief, .shape = KernelShape::Ridge,
      .saddle = true },
    { .name = "hoodoos", .family = PoiFamily::Relief, .shape = KernelShape::Field,
      .fieldCell = 45.0f, .fieldHeight = 20.0f },
    { .name = "karst-towers", .family = PoiFamily::Relief,
      .shape = KernelShape::Field, .fieldCell = 90.0f, .fieldHeight = 60.0f },
    { .name = "boulders", .family = PoiFamily::Relief, .shape = KernelShape::Field,
      .fieldCell = 25.0f, .fieldHeight = 6.0f },
    { .name = "crater", .family = PoiFamily::Relief, .shape = KernelShape::Crater },
    { .name = "cirque", .family = PoiFamily::Relief, .shape = KernelShape::Cirque,
      // The rim's own height; the kernel digs the tarn from it.
      .height = PoiRange { 120.0f, 200.0f }, .radius = PoiRange { 300.0f, 600.0f } },
    { .name = "waterfall", .family = PoiFamily::Water, .shape = KernelShape::Step,
      .waterCourse = true, .dryFallback = PoiType::Butte, .stepHeightCap = 60.0f },
    { .name = "plain-lake", .family = PoiFamily::Water, .shape = KernelShape::Basin,
      .depth = PoiRange { 5.0f, 15.0f } },
    { .name = "tarn", .family = PoiFamily::Water, .shape = KernelShape::Basin,
      .depth = PoiRange { 5.0f, 15.0f }, .radius = PoiRange { 100.0f, 300.0f } },
    { .name = "spring", .family = PoiFamily::Water, .shape = KernelShape::Mound,
      // A marker: the water comes with the peuplement, no relief.
      .heightCap = 12.0f, .radiusCap = 60.0f },
    { .name = "oasis", .family = PoiFamily::Water, .shape = KernelShape::Mound,
      .moundBasin = 3.0f },
    { .name = "confluence", .family = PoiFamily::Water, .shape = KernelShape::Pad,
      .waterCourse = true, .dryFallback = PoiType::LoneTree,
      .height = PoiRange { 0.0f, 0.0f }, .radius = PoiRange { 150.0f, 300.0f } },
    { .name = "headland", .family = PoiFamily::Coast, .shape = KernelShape::Cone,
      .coneAspect = 2.2f },
    { .name = "sea-cliff", .family = PoiFamily::Coast, .shape = KernelShape::Step,
      .stepHeightCap = 120.0f },
    { .name = "sea-stack", .family = PoiFamily::Coast, .shape = KernelShape::Cone,
      .heightCap = 80.0f, .radiusCap = 300.0f },
    { .name = "cove", .family = PoiFamily::Coast, .shape = KernelShape::Basin,
      .depth = PoiRange { 5.0f, 15.0f } },
    { .name = "fjord", .family = PoiFamily::Coast, .shape = KernelShape::Trench },
    { .name = "islet", .family = PoiFamily::Coast, .shape = KernelShape::Cone,
      .heightCap = 80.0f, .radiusCap = 300.0f },
    { .name = "lone-tree", .family = PoiFamily::Vegetation,
      .shape = KernelShape::Mound, .heightCap = 12.0f, .radiusCap = 60.0f,
      .moundLift = true },
    { .name = "grove", .family = PoiFamily::Vegetation, .shape = KernelShape::Mound,
      .moundLift = true },
    { .name = "city-pad", .family = PoiFamily::Site, .shape = KernelShape::Pad,
      .height = PoiRange { 0.0f, 0.0f }, .radius = PoiRange { 150.0f, 300.0f } },
};
static_assert(std::size(kPoiTypes) == static_cast<size_t>(PoiType::Count));

} // namespace

const PoiTypeTraits& poiTraits(PoiType type) {
    return kPoiTypes[static_cast<size_t>(type)];
}

namespace {

constexpr u32 kSaltTier[3] = { 0x9a0d0001u, 0x9a0d0002u, 0x9a0d0003u };

// Weighted draw by a [0,1) roll.
PoiType pick(const PoiWeight* table, size_t n, f32 roll) {
    f32 total = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        total += table[i].weight;
    }
    f32 acc = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        acc += table[i].weight;
        if (roll * total < acc) {
            return table[i].type;
        }
    }
    return table[n - 1].type;
}

f32 roll01(u32 h, u32 k) {
    return static_cast<f32>(core::hashU32(h + k * 0x9e3779b9u)) *
           (1.0f / 4294967295.0f);
}

PoiType poiTypeByName(std::string_view name) {
    for (size_t i = 0; i < std::size(kPoiTypes); ++i) {
        if (name == kPoiTypes[i].name) {
            return static_cast<PoiType>(i);
        }
    }
    return PoiType::Count;
}

} // namespace

PoiTable parsePoiTable(std::string_view table) {
    PoiTable out;
    std::string_view rest { table };
    while (!rest.empty()) {
        const size_t sp = rest.find(' ');
        const std::string_view tok = rest.substr(0, sp);
        rest = sp == std::string_view::npos ? std::string_view {}
                                            : rest.substr(sp + 1);
        if (tok.empty()) {
            continue;
        }
        const size_t colon = tok.find(':');
        const std::string_view name = tok.substr(0, colon);
        const PoiType type = poiTypeByName(name);
        if (type == PoiType::Count) {
            out.unknown.push_back(str { name });
            continue;
        }
        f32 weight = 1.0f;
        if (colon != std::string_view::npos) {
            weight = static_cast<f32>(
                std::atof(str { tok.substr(colon + 1) }.c_str()));
        }
        if (weight > 0.0f) {
            out.entries.push_back({ type, weight });
        }
    }
    return out;
}

u32 warnUnknownPoiNames(const vector<ZoneArchetype>& archetypes) {
    u32 count = 0;
    for (const ZoneArchetype& a : archetypes) {
        for (const str& name : parsePoiTable(a.poi).unknown) {
            LOG_WARN("zone archetype '{}': '{}' in its poi table is no POI "
                     "type (docs/POI-CATALOGUE.md), the entry is skipped",
                     a.name, name);
            ++count;
        }
    }
    return count;
}

namespace {

// The archetype's draw: the table as written (the sites are memoized,
// this runs once per site); empty = the climate tables.
std::optional<PoiType> pickNamed(const str& table, f32 roll) {
    const PoiTable t = parsePoiTable(table);
    if (t.entries.empty()) {
        return std::nullopt;
    }
    return pick(t.entries.data(), t.entries.size(), roll);
}

// The catalogue's tables (docs/POI-CATALOGUE.md §F1): the type of a
// site from its tier and its world sample. `alt` re-rolls (rules F2/F3).
// A moyen with a host archetype draws from the archetype's `poi` table
// first (the nested POI); the climate tables are the fallback.
PoiType drawType(PoiTier tier, const WorldSample& w, u32 hash, u32 alt,
                 const ZoneArchetype* arch) {
    const f32 r = roll01(hash, 11 + alt);
    if (tier == PoiTier::Moyen && arch && !arch->poi.empty()) {
        if (const auto t = pickNamed(arch->poi, r)) {
            return *t;
        }
    }
    const f32 base = glm::max(w.base, 0.0f);
    const bool arid = w.moisture < 0.38f && w.temperature > 0.58f;
    const bool cold = w.temperature < 0.34f;
    if (tier == PoiTier::Grand) {
        // The grand is the landmark of the map (rule F2): a SILHOUETTE
        // only — a peak, a tooth, a volcano, a headland — so the walkable
        // ground can see it (the visibility targets of the catalogue
        // §G). The mesa (rim capped at 150 m), the cirque (a 200 m rim)
        // and the trenches (canyon, fjord, islet) have no silhouette
        // and stay points of interest of the moyen tier: a canyon as
        // the grand of a map was seen from 0 % of its ground.
        if (w.sea || w.coast > 0.5f) {
            return PoiType::Headland;
        }
        if (w.massif > 0.4f) {
            const PoiWeight t[] = { { PoiType::Summit, 75.0f },
                                   { PoiType::Needle, 25.0f } };
            return pick(t, 2, r);
        }
        const PoiWeight t[] = { { PoiType::Summit, 70.0f },
                               { PoiType::Crater, arid ? 30.0f : 15.0f },
                               { PoiType::Needle, 10.0f } };
        return pick(t, 3, r);
    }
    if (tier == PoiTier::Petit) {
        const PoiWeight t[] = { { PoiType::Boulders, cold ? 45.0f : 25.0f },
                               { PoiType::Spring, 20.0f },
                               { PoiType::LoneTree, arid ? 5.0f : 20.0f },
                               { PoiType::Grove, arid ? 5.0f : 15.0f },
                               { PoiType::Butte, 20.0f } };
        return pick(t, 5, r);
    }
    // Moyen.
    if (w.sea) {
        return PoiType::Islet;
    }
    if (w.coast > 0.5f) {
        const PoiWeight t[] = { { PoiType::Headland, 35.0f },
                               { PoiType::SeaCliff, w.massif > 0.2f ||
                                                            base > 60.0f
                                                        ? 25.0f
                                                        : 10.0f },
                               { PoiType::Cove, 25.0f },
                               { PoiType::LoneTree, 10.0f } };
        return pick(t, 4, r);
    }
    if (w.massif > 0.5f) {
        const PoiWeight t[] = { { PoiType::Summit, 30.0f },
                               { PoiType::Needle, 18.0f },
                               { PoiType::Ridge, 18.0f },
                               { PoiType::Col, 10.0f },
                               { PoiType::Canyon, 14.0f }, // the gorge
                               { PoiType::Cirque, base > 650.0f ? 15.0f
                                                                : 0.0f },
                               { PoiType::Tarn, base > 650.0f ? 10.0f
                                                              : 0.0f } };
        return pick(t, 7, r);
    }
    if (base >= 450.0f) {
        const PoiWeight t[] = { { PoiType::Mesa, 35.0f },
                               { PoiType::Escarpment, 20.0f },
                               { PoiType::Canyon, 20.0f },
                               { PoiType::KarstTowers, arid ? 0.0f : 10.0f },
                               { PoiType::Hoodoos, arid ? 15.0f : 0.0f },
                               { PoiType::Butte, 15.0f } };
        return pick(t, 6, r);
    }
    if (base >= 150.0f) {
        const PoiWeight t[] = { { PoiType::Butte, 22.0f },
                               { PoiType::Ridge, 22.0f },
                               { PoiType::Mesa, 13.0f },
                               { PoiType::Waterfall, 15.0f },
                               { PoiType::Canyon, 10.0f },
                               { PoiType::PlainLake, 10.0f },
                               { PoiType::Grove, arid ? 0.0f : 8.0f },
                               { PoiType::Oasis, arid ? 10.0f : 0.0f } };
        return pick(t, 8, r);
    }
    const PoiWeight t[] = { { PoiType::Butte, 26.0f },
                           { PoiType::PlainLake, 16.0f },
                           { PoiType::Ridge, 10.0f },
                           { PoiType::Mesa, 8.0f },
                           { PoiType::Waterfall, 10.0f }, // a step, rapids
                           { PoiType::Confluence, 8.0f },
                           { PoiType::Grove, arid ? 0.0f : 8.0f },
                           { PoiType::LoneTree, 8.0f },
                           { PoiType::CityPad, 8.0f },
                           { PoiType::Oasis, arid ? 10.0f : 0.0f } };
    return pick(t, 10, r);
}

bool basinType(PoiType type) { return poiTraits(type).depth.has_value(); }

bool waterCourseType(PoiType type) { return poiTraits(type).waterCourse; }

// The nearest master course to (x, z), read on the PLAN-FREE analytic
// (rhythm.plan off: the network must not read the plan it types for —
// the memo keys on the whole params, so this network is its own).
using CourseHit = PoiCourseHit;

} // namespace

PoiCourseHit poiNearestCourse(const WorldLayerParams& world,
                              const PoiPlanParams& plan, f32 x, f32 z,
                              f32 reach) {
    ProceduralControlParams pc;
    pc.seed = world.seed;
    pc.world = world;
    pc.poi = plan;
    pc.rhythm.plan = false;
    const ProceduralControls controls { pc };
    const MacroParams macro;
    // Plan-free AND unshaped (mapGrid invalid): the border shaping
    // reads the zones, which read the plan this network types for —
    // the same cycle the plan-free macro avoids.
    MasterNetworkParams net;
    net.seaLevel = macro.seaLevel;
    // Down to the riviere tier: a waterfall or a gorge belongs to a
    // real river, not only to the rare fleuves (the memo keys on the
    // params, so this finer network lives beside the imprint's).
    net.riverExtractArea = 1.5e6f;
    net.fleuveArea = 1.5e6f;
    const auto rivers = masterRiversNear(controls, macro, net, x - reach,
                                         z - reach, x + reach, z + reach);
    CourseHit hit;
    for (const MasterRiver& river : rivers) {
        for (size_t k = 0; k < river.nodes.size(); ++k) {
            const MasterNode& n = river.nodes[k];
            const f32 d = std::hypot(n.x - x, n.z - z);
            if (d < hit.dist) {
                hit.dist = d;
                hit.found = true;
                hit.x = n.x;
                hit.z = n.z;
                const MasterNode& a = river.nodes[k > 0 ? k - 1 : k];
                const MasterNode& b =
                    river.nodes[k + 1 < river.nodes.size() ? k + 1 : k];
                const f32 dx = b.x - a.x;
                const f32 dz = b.z - a.z;
                const f32 len = std::hypot(dx, dz);
                if (len > 1.0f) {
                    hit.dirX = dx / len;
                    hit.dirZ = dz / len;
                }
            }
        }
    }
    return hit;
}

namespace {

CourseHit nearestCourse(const WorldLayerParams& world, const PoiPlanParams& plan,
                        f32 x, f32 z, f32 reach) {
    return poiNearestCourse(world, plan, x, z, reach);
}

struct CellKey {
    PoiTier tier;
    i32 cx;
    i32 cz;
};

u64 keyOf(const CellKey& k) {
    return (static_cast<u64>(static_cast<u32>(k.cx)) << 32) ^
           static_cast<u64>(static_cast<u32>(k.cz)) ^
           (static_cast<u64>(k.tier) << 61);
}

struct CellSite {
    bool present { false };
    PoiSite site;
};

f32 cellSize(const PoiPlanParams& plan, PoiTier tier) {
    switch (tier) {
    case PoiTier::Grand: return plan.grandCell;
    case PoiTier::Moyen: return plan.moyenCell;
    default: return plan.petitCell;
    }
}

// Every lattice is map-aligned (the grand cell IS the 8 km map); the
// jitter margins keep a site off the lines (a grand sits >= 2.4 km in).
f32 cellOffset(const PoiPlanParams&, PoiTier) {
    return 0.0f;
}

f32 lerpHash(f32 lo, f32 hi, u32 hash, u32 k) {
    return glm::mix(lo, hi, roll01(hash, k));
}

// The tier's height draw (sizeSite applies the type's rules over it).
f32 tierHeight(const PoiPlanParams& plan, PoiTier tier, u32 hash) {
    switch (tier) {
    case PoiTier::Grand:
        return lerpHash(plan.grandHeightMin, plan.grandHeightMax, hash, 4);
    case PoiTier::Moyen:
        return lerpHash(plan.moyenHeightMin, plan.moyenHeightMax, hash, 4);
    default:
        return lerpHash(plan.petitHeightMin, plan.petitHeightMax, hash, 4);
    }
}

f32 coneRadius(const PoiPlanParams& plan, const PoiSite& s, f32 height);

// The lattice point of a cell (type-free, zone-free): the jittered
// point every placement starts from.
struct LatticePoint {
    bool present { false };
    f32 x { 0.0f };
    f32 z { 0.0f };
    u32 hash { 0 };
    f32 jitter2 { 0.0f }; // a spare roll (the grand's push angle)
};

LatticePoint latticeOf(const WorldLayerParams& world, const PoiPlanParams& plan,
                       PoiTier tier, i32 cx, i32 cz) {
    LatticePoint out;
    const u32 salt = world.seed ^ kSaltTier[static_cast<u32>(tier)];
    const auto jitter = [&](u32 k) {
        return noise::lattice(salt + k * 0x9e3779b9u, cx, cz);
    };
    if (tier == PoiTier::Petit && jitter(9) > plan.petitChance) {
        return out;
    }
    const f32 size = cellSize(plan, tier);
    const f32 offset = cellOffset(plan, tier);
    const f32 lo = tier == PoiTier::Petit ? 0.2f
                   : tier == PoiTier::Moyen ? 0.25f
                                            : 0.3f;
    const f32 hi = 1.0f - lo;
    out.present = true;
    out.x = (static_cast<f32>(cx) + glm::mix(lo, hi, jitter(0))) * size -
            offset;
    out.z = (static_cast<f32>(cz) + glm::mix(lo, hi, jitter(1))) * size -
            offset;
    out.hash = core::hashU32(salt ^ core::hashU32(static_cast<u32>(cx) ^
                                                   (static_cast<u32>(cz) *
                                                    0x85ebca6bu)));
    out.jitter2 = jitter(2);
    return out;
}

// Position + hash of a cell's site (type-free: the edges read it). With
// `zones`, a moyen is the point of interest of the zone under its
// lattice point and sits at that zone's centre.
CellSite placeSite(const WorldLayerParams& world, const PoiPlanParams& plan,
                   PoiTier tier, i32 cx, i32 cz, const ZoneParams* zones) {
    CellSite out;
    const LatticePoint lp = latticeOf(world, plan, tier, cx, cz);
    if (!lp.present) {
        return out;
    }
    PoiSite& s = out.site;
    s.tier = tier;
    s.cellX = cx;
    s.cellZ = cz;
    s.x = lp.x;
    s.z = lp.z;
    s.hash = lp.hash;
    s.theta = roll01(s.hash, 6) * core::kPi;
    // The start cell's grand stands clear of the spawn (the probe lands
    // on the meadow, never on its flank): pushed away along the ray.
    // The clearance is measured at the FOOT of the flank, not at the
    // centre — the cone footprint the kernel takes from the drawn
    // height (type-free, like the rest of the placement: a needle is
    // narrower, a headland longer along its axis; the summit and the
    // crater, the common grands, are bounded exactly). Measured with
    // the centre rule: a 1.8 km volcano pushed to 1.5 km put the map's
    // middle on its flank.
    if (tier == PoiTier::Grand) {
        const f32 foot = coneRadius(plan, s, tierHeight(plan, tier, s.hash));
        const f32 clearance = plan.grandStartClearance + foot;
        const f32 dx = s.x - world.startX;
        const f32 dz = s.z - world.startZ;
        const f32 d = std::hypot(dx, dz);
        if (d < clearance) {
            const f32 ang = d > 1.0f ? std::atan2(dz, dx)
                                     : lp.jitter2 * core::kTau;
            s.x = world.startX + std::cos(ang) * clearance;
            s.z = world.startZ + std::sin(ang) * clearance;
        }
    }
    // The nested moyen: onto the centre of its host zone. A sea or
    // start-meadow zone hosts none (the lattice point stays), and a
    // zone hosts ONE moyen — when a neighbour cell's lattice point lies
    // nearer to the same centre, that cell's moyen is the zone's and
    // this one keeps its lattice point (distance only: both cells reach
    // the same verdict).
    if (tier == PoiTier::Moyen && zones) {
        const ZoneSite host = zoneSiteAt(world, *zones, s.x, s.z);
        if (host.valid && !host.sea && !host.startMeadow) {
            const f32 dSelf = std::hypot(host.x - s.x, host.z - s.z);
            bool claimed = false;
            for (i32 dz = -1; dz <= 1 && !claimed; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dz == 0) {
                        continue;
                    }
                    const LatticePoint n =
                        latticeOf(world, plan, tier, cx + dx, cz + dz);
                    if (!n.present) {
                        continue;
                    }
                    const ZoneSite other = zoneSiteAt(world, *zones, n.x, n.z);
                    if (other.valid && other.hash == host.hash &&
                        std::hypot(host.x - n.x, host.z - n.z) < dSelf) {
                        claimed = true;
                        break;
                    }
                }
            }
            if (!claimed) {
                s.x = host.x;
                s.z = host.z;
            }
        }
    }
    out.present = true;
    return out;
}

// Size and shape of a typed site.
void sizeSite(const PoiPlanParams& plan, PoiSite& s) {
    s.height = tierHeight(plan, s.tier, s.hash);
    switch (s.tier) {
    case PoiTier::Grand:
        s.radius = lerpHash(1200.0f, 2000.0f, s.hash, 3);
        break;
    case PoiTier::Moyen:
        s.radius = lerpHash(350.0f, 900.0f, s.hash, 3);
        break;
    default:
        s.radius = lerpHash(30.0f, 80.0f, s.hash, 3);
        break;
    }
    // The type's rules over the tier draw (PoiTypeTraits columns).
    const PoiTypeTraits& t = poiTraits(s.type);
    if (t.depth) {
        s.height = -lerpHash(t.depth->lo, t.depth->hi, s.hash, 5);
    }
    if (t.height) {
        s.height = lerpHash(t.height->lo, t.height->hi, s.hash, 4);
    }
    if (t.radius) {
        s.radius = lerpHash(t.radius->lo, t.radius->hi, s.hash, 3);
    }
    if (t.heightCap > 0.0f) {
        s.height = glm::min(s.height, t.heightCap);
    }
    if (t.radiusCap > 0.0f) {
        s.radius = glm::min(s.radius, t.radiusCap);
    }
}

// Lexicographic rank of a cell: the lower-ranked neighbour keeps its
// draw, the higher re-rolls (rules F2/F3, one level deep).
bool lowerRank(i32 ax, i32 az, i32 bx, i32 bz) {
    return az < bz || (az == bz && ax < bx);
}

// Memo of typed sites (and the moyen edges) per cell. Thread-local, so
// workers never share it; keyed by an exact copy of BOTH params — the
// sites' typing reads the world sample and the master network, so any
// field can move a site.
struct Memo {
    WorldLayerParams world;
    PoiPlanParams plan;
    std::optional<ZoneParams> zones; // the nested typing (none = climate)
    bool valid { false };
    std::unordered_map<u64, CellSite> sites;
    std::unordered_map<u64, vector<PoiSite>> rawEdges; // moyen: partners
};

// The memo is only ever CLEARED at a public entry point (memoReady):
// the internal functions hold references into it across nested calls.
Memo& memoFor(const WorldLayerParams&, const PoiPlanParams&) {
    thread_local Memo memo;
    return memo;
}

Memo& memoReady(const WorldLayerParams& world, const PoiPlanParams& plan,
                const ZoneParams* zones) {
    Memo& memo = memoFor(world, plan);
    const bool sameZones = zones ? (memo.zones && *memo.zones == *zones)
                                 : !memo.zones;
    if (!memo.valid || !(memo.world == world) || !(memo.plan == plan) ||
        !sameZones || memo.sites.size() > 32768) {
        memo.sites.clear();
        memo.rawEdges.clear();
        memo.world = world;
        memo.plan = plan;
        if (zones) {
            memo.zones = *zones;
        } else {
            memo.zones.reset();
        }
        memo.valid = true;
    }
    return memo;
}

const ZoneParams* zonesOf(const Memo& memo) {
    return memo.zones ? &*memo.zones : nullptr;
}

// The host archetype of a site: the zone under its point (null without
// zones, or with an empty table).
const ZoneArchetype* archetypeAt(const Memo& memo, const WorldLayerParams& world,
                                 const PoiSite& s) {
    if (!memo.zones) {
        return nullptr;
    }
    const vector<ZoneArchetype>& table = zoneArchetypesOf(*memo.zones);
    if (table.empty()) {
        return nullptr;
    }
    const u32 idx = zoneSampleAt(world, *memo.zones, s.x, s.z).archetype;
    return &table[glm::min<size_t>(idx, table.size() - 1)];
}

// The alt-0 draw of a cell (no neighbour rule): what the rules compare.
PoiType baseDraw(const Memo& memo, const WorldLayerParams& world, PoiTier tier,
                 const PoiSite& s) {
    const WorldSample w = worldSampleAt(world, s.x, s.z);
    return drawType(tier, w, s.hash, 0, archetypeAt(memo, world, s));
}

const CellSite& typedSite(const WorldLayerParams& world,
                          const PoiPlanParams& plan, PoiTier tier, i32 cx,
                          i32 cz);

// Partners of a moyen cell's site: its k nearest within reach that pass
// the relative-neighbourhood test (no third site closer to both).
const vector<PoiSite>& rawEdgesOf(const WorldLayerParams& world,
                                  const PoiPlanParams& plan, i32 cx,
                                  i32 cz) {
    Memo& memo = memoFor(world, plan);
    const u64 key = keyOf({ PoiTier::Moyen, cx, cz });
    if (const auto it = memo.rawEdges.find(key); it != memo.rawEdges.end()) {
        return it->second;
    }
    vector<PoiSite> partners;
    const CellSite& self = typedSite(world, plan, PoiTier::Moyen, cx, cz);
    if (self.present) {
        const i32 reachCells = static_cast<i32>(
            std::ceil(plan.edgeReach / plan.moyenCell));
        vector<PoiSite> candidates;
        for (i32 dz = -reachCells; dz <= reachCells; ++dz) {
            for (i32 dx = -reachCells; dx <= reachCells; ++dx) {
                if (dx == 0 && dz == 0) {
                    continue;
                }
                const CellSite& c =
                    typedSite(world, plan, PoiTier::Moyen, cx + dx, cz + dz);
                if (!c.present) {
                    continue;
                }
                if (std::hypot(c.site.x - self.site.x,
                               c.site.z - self.site.z) <= plan.edgeReach) {
                    candidates.push_back(c.site);
                }
            }
        }
        const auto dist = [&](const PoiSite& a, const PoiSite& b) {
            return std::hypot(a.x - b.x, a.z - b.z);
        };
        std::sort(candidates.begin(), candidates.end(),
                  [&](const PoiSite& a, const PoiSite& b) {
                      const f32 da = dist(a, self.site);
                      const f32 db = dist(b, self.site);
                      return da < db ||
                             (da == db && lowerRank(a.cellX, a.cellZ,
                                                    b.cellX, b.cellZ));
                  });
        for (const PoiSite& t : candidates) {
            if (partners.size() >= plan.edgeMax) {
                break;
            }
            const f32 d = dist(t, self.site);
            bool blocked = false;
            for (const PoiSite& c : candidates) {
                if (c.cellX == t.cellX && c.cellZ == t.cellZ) {
                    continue;
                }
                if (dist(c, self.site) < d && dist(c, t) < d) {
                    blocked = true;
                    break;
                }
            }
            if (!blocked) {
                partners.push_back(t);
            }
        }
    }
    return memo.rawEdges.emplace(key, std::move(partners)).first->second;
}

const CellSite& typedSite(const WorldLayerParams& world,
                          const PoiPlanParams& plan, PoiTier tier, i32 cx,
                          i32 cz) {
    Memo& memo = memoFor(world, plan);
    const u64 key = keyOf({ tier, cx, cz });
    if (const auto it = memo.sites.find(key); it != memo.sites.end()) {
        return it->second;
    }
    CellSite cell = placeSite(world, plan, tier, cx, cz, zonesOf(memo));
    if (cell.present) {
        PoiSite& s = cell.site;
        const WorldSample w = worldSampleAt(world, s.x, s.z);
        // Open ocean composes nothing (archipelago world): a site only
        // stands on land or on the shoreline belt, where its sea types
        // (islet, fjord, sea stack) belong. Without this, the moyen
        // lattice sprinkles cone islets across every strait.
        if (w.sea && w.coast <= 0.0f) {
            cell.present = false;
            return memo.sites.emplace(key, cell).first->second;
        }
        u32 alt = 0;
        const ZoneArchetype* arch = archetypeAt(memo, world, s);
        s.type = drawType(tier, w, s.hash, alt, arch);
        if (tier == PoiTier::Grand) {
            // F2: never the same grand as a lower-ranked neighbour.
            for (u32 tries = 0; tries < 3; ++tries) {
                bool clash = false;
                for (i32 dz = -1; dz <= 1 && !clash; ++dz) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        if ((dx == 0 && dz == 0) ||
                            !lowerRank(cx + dx, cz + dz, cx, cz)) {
                            continue;
                        }
                        const CellSite n = placeSite(world, plan, tier,
                                                     cx + dx, cz + dz,
                                                     zonesOf(memo));
                        if (n.present &&
                            baseDraw(memo, world, tier, n.site) == s.type) {
                            clash = true;
                            break;
                        }
                    }
                }
                if (!clash) {
                    break;
                }
                s.type = drawType(tier, w, s.hash, ++alt, arch);
            }
        } else if (tier == PoiTier::Moyen) {
            // F3: never the same type as a lower-ranked graph neighbour
            // (compared on their base draw: one level, no recursion).
            // The partner set is position-only, so it is safe to read
            // here through placeSite (no typedSite re-entry).
            const i32 reachCells = static_cast<i32>(
                std::ceil(plan.edgeReach / plan.moyenCell));
            for (u32 tries = 0; tries < 3; ++tries) {
                bool clash = false;
                for (i32 dz = -reachCells; dz <= reachCells && !clash; ++dz) {
                    for (i32 dx = -reachCells; dx <= reachCells; ++dx) {
                        if ((dx == 0 && dz == 0) ||
                            !lowerRank(cx + dx, cz + dz, cx, cz)) {
                            continue;
                        }
                        const CellSite n = placeSite(world, plan, tier,
                                                     cx + dx, cz + dz,
                                                     zonesOf(memo));
                        if (!n.present ||
                            std::hypot(n.site.x - s.x, n.site.z - s.z) >
                                plan.edgeReach) {
                            continue;
                        }
                        if (baseDraw(memo, world, tier, n.site) == s.type) {
                            clash = true;
                            break;
                        }
                    }
                }
                if (!clash) {
                    break;
                }
                s.type = drawType(tier, w, s.hash, ++alt, arch);
            }
        }
        // Rule F5: a waterfall, a canyon or a confluence needs a
        // master course under it — re-rolled otherwise, then the dry
        // fallback of its family; a kept one snaps onto the course and
        // takes its direction (the canyon runs along, the step across,
        // the uphill side upstream).
        if (tier == PoiTier::Moyen && waterCourseType(s.type)) {
            CourseHit hit = nearestCourse(world, plan, s.x, s.z,
                                          plan.waterPoiReach);
            for (u32 tries = 0; tries < 3 && waterCourseType(s.type) &&
                                !(hit.found && hit.dist <= plan.waterPoiReach);
                 ++tries) {
                s.type = drawType(tier, w, s.hash, ++alt, arch);
            }
            if (waterCourseType(s.type)) {
                if (hit.found && hit.dist <= plan.waterPoiReach) {
                    s.x = hit.x;
                    s.z = hit.z;
                    s.theta = poiTraits(s.type).alongCourse
                                  ? std::atan2(hit.dirZ, hit.dirX)
                                  : std::atan2(hit.dirX, -hit.dirZ);
                } else {
                    s.type = poiTraits(s.type).dryFallback;
                }
            }
        }
        sizeSite(plan, s);
    }
    return memo.sites.emplace(key, cell).first->second;
}

// --- Kernels ---------------------------------------------------------

struct KernelOut {
    f32 lift { 0.0f };
    f32 basin { 0.0f };
    f32 mesaTop { 0.0f };
    f32 flank { 0.0f };
    f32 padFlat { 0.0f };
};

// Elliptic normalized distance in the site's hashed frame.
struct Frame {
    f32 u, v; // normalized by radius (and aspect along u)
    f32 n;    // sqrt(u^2 + v^2)
};

Frame frameOf(const PoiSite& s, f32 radius, f32 aspect, f32 x, f32 z) {
    const f32 ct = std::cos(s.theta);
    const f32 st = std::sin(s.theta);
    const f32 rx = x - s.x;
    const f32 rz = z - s.z;
    Frame f;
    f.u = (ct * rx + st * rz) / (radius * aspect);
    f.v = (-st * rx + ct * rz) / radius;
    f.n = std::sqrt(f.u * f.u + f.v * f.v);
    return f;
}

f32 ss(f32 lo, f32 hi, f32 x) { return noise::smoothstep01(lo, hi, x); }

// The cone: a linear flank (the triangle silhouette) at a hashed slope,
// its footprint derived from the height — never a dome. Verticality
// keeps the FOOTPRINT of the soft slope and raises the summit to the
// steep one (a taller mountain, not a needle: the high ground it
// holds is what reads from afar).
f32 coneRadius(const PoiPlanParams& plan, const PoiSite& s, f32 height) {
    const f32 soft = glm::mix(plan.coneSlopeMinDeg, plan.coneSlopeMaxDeg,
                              roll01(s.hash, 7));
    return glm::max(height / std::tan(soft * 0.017453292f), 20.0f);
}

f32 coneHeightScale(const PoiPlanParams& plan, const PoiSite& s) {
    const f32 soft = glm::mix(plan.coneSlopeMinDeg, plan.coneSlopeMaxDeg,
                              roll01(s.hash, 7));
    const f32 steep = glm::mix(plan.coneSlopeSteepMinDeg,
                               plan.coneSlopeSteepMaxDeg, roll01(s.hash, 7));
    const f32 ratio = std::tan(steep * 0.017453292f) /
                      glm::max(std::tan(soft * 0.017453292f), 0.05f);
    return glm::mix(1.0f, ratio, plan.verticality);
}

KernelOut kernelAt(const WorldLayerParams& world, const PoiPlanParams& plan,
                   const PoiSite& s, f32 x, f32 z) {
    KernelOut k;
    const f32 h = glm::max(s.height, 0.0f);
    const f32 depth = glm::max(-s.height, 0.0f);
    const PoiTypeTraits& traits = poiTraits(s.type);
    switch (traits.shape) {
    case KernelShape::Cone: {
        const f32 r = traits.needleCone
                          ? glm::max(h / std::tan(0.7f), 20.0f) // ~40 deg
                          : coneRadius(plan, s, h);
        const Frame f = frameOf(s, r, traits.coneAspect, x, z);
        if (f.n < 1.0f) {
            // Rounded tip (C1 over the last 8 %), linear flank below.
            const f32 t = 1.0f - f.n;
            const f32 tip = 0.08f;
            const f32 kk = t > 1.0f - tip
                               ? 1.0f - (1.0f - t) * (1.0f - t) / (2.0f * tip) -
                                     tip * 0.5f
                               : t;
            k.lift = h * kk *
                     (traits.needleCone ? 1.0f : coneHeightScale(plan, s));
            k.flank = ss(0.05f, 0.3f, kk) * (1.0f - ss(0.85f, 1.0f, kk));
        }
        break;
    }
    case KernelShape::Crater: {
        const f32 r = coneRadius(plan, s, h);
        const Frame f = frameOf(s, r, 1.0f, x, z);
        if (f.n < 1.0f) {
            const f32 kk = glm::min(1.0f, (1.0f - f.n) / 0.85f);
            k.lift = h * kk * coneHeightScale(plan, s);
            k.mesaTop = 1.0f - ss(0.1f, 0.2f, f.n);
            // The crater: a bowl in the truncated top.
            k.basin = 0.35f * h * (1.0f - ss(0.05f, 0.18f, f.n));
            k.flank = ss(0.2f, 0.9f, f.n);
        }
        break;
    }
    case KernelShape::Mesa: {
        const Frame f = frameOf(s, s.radius, 1.0f + 0.4f * roll01(s.hash, 8),
                                x, z);
        if (f.n < 1.0f) {
            const f32 hm = glm::min(h, 150.0f);
            k.lift = hm * glm::min(1.0f, (1.0f - f.n) /
                                             glm::mix(0.35f, 0.18f,
                                                      plan.verticality));
            k.mesaTop = 1.0f - ss(0.55f, 0.68f, f.n);
            k.flank = ss(0.65f, 0.75f, f.n) * (1.0f - ss(0.95f, 1.0f, f.n));
        }
        break;
    }
    case KernelShape::Ridge: {
        const f32 aspect = glm::mix(2.8f, 4.5f, roll01(s.hash, 8));
        const Frame f = frameOf(s, s.radius, aspect, x, z);
        if (f.n < 1.0f) {
            const f32 kk = 1.0f - f.n;
            f32 mod = 1.0f;
            if (!traits.saddle) {
                mod = glm::mix(0.55f, 1.0f,
                               noise::fbm(s.hash ^ 0x51d9ec01u, x, z,
                                          1.0f / 1300.0f, 2, 2.0f, 0.5f));
            } else {
                // A col: the saddle is the point, the ridge rises on
                // both sides along the axis.
                mod = 0.4f + 0.6f * ss(0.15f, 0.6f, std::abs(f.u));
            }
            k.lift = h * kk * mod;
            k.flank = ss(0.05f, 0.4f, kk) * (1.0f - ss(0.6f, 0.9f, kk));
        }
        break;
    }
    case KernelShape::Step: {
        // A step across the footprint: the uphill half-plane rises
        // through the face (|v| < e), then holds (a shelf) or dips
        // along the back slope (stepBackDrop: the cuesta, its crest at
        // the top of the face). Measured with the flat shelf: an
        // escarpment's "summit" was the shelf itself, 6-137 m above
        // its ring, invisible from behind.
        const f32 r = s.radius * 2.0f;
        const Frame f = frameOf(s, r, 1.0f, x, z);
        if (f.n < 1.0f) {
            const f32 hs = glm::min(h, traits.stepHeightCap);
            const f32 edge = 1.0f - ss(0.6f, 1.0f, f.n);
            const f32 e = glm::mix(0.12f, 0.05f, plan.verticality);
            const f32 face = ss(-e, e, f.v);
            const f32 back =
                f.v > e ? glm::mix(1.0f, 1.0f - traits.stepBackDrop,
                                   (f.v - e) / (1.0f - e))
                        : 1.0f;
            k.lift = hs * face * back * edge;
            k.flank = (1.0f - ss(0.0f, 0.15f, std::abs(f.v))) * edge;
        }
        break;
    }
    case KernelShape::Trench: {
        const f32 aspect = glm::mix(3.0f, 5.0f, roll01(s.hash, 8));
        const Frame f = frameOf(s, s.radius, aspect, x, z);
        if (f.n < 1.0f) {
            const f32 d = glm::max(h, 60.0f);
            k.basin = d * glm::min(1.0f, (1.0f - f.n) / 0.3f);
            k.flank = ss(0.6f, 0.75f, f.n) * (1.0f - ss(0.95f, 1.0f, f.n));
        }
        break;
    }
    case KernelShape::Cirque: {
        // An amphitheatre: a rim on three sides, open along +u.
        const Frame f = frameOf(s, s.radius, 1.0f, x, z);
        if (f.n < 1.0f) {
            const f32 opening = ss(0.3f, 0.8f, f.u) * (1.0f - ss(0.5f, 1.0f, std::abs(f.v)));
            const f32 rim = ss(0.45f, 0.75f, f.n) * (1.0f - ss(0.9f, 1.0f, f.n));
            k.lift = h * rim * (1.0f - opening);
            k.basin = 0.25f * h * (1.0f - ss(0.2f, 0.5f, f.n)); // the tarn
            k.flank = rim;
        }
        break;
    }
    case KernelShape::Basin: {
        const Frame f = frameOf(s, s.radius, 1.0f + 0.5f * roll01(s.hash, 8),
                                x, z);
        if (f.n < 1.0f) {
            k.basin = depth * glm::min(1.0f, (1.0f - f.n * f.n) / 0.4f);
        }
        break;
    }
    case KernelShape::Field: {
        // A field of small cones on a jittered lattice inside the
        // footprint (towers are tall and thin, boulders squat).
        const f32 cell = traits.fieldCell;
        const f32 hc = traits.fieldHeight;
        const Frame f = frameOf(s, s.radius, 1.0f, x, z);
        if (f.n < 1.0f) {
            const i32 cx = static_cast<i32>(std::floor(x / cell));
            const i32 cz = static_cast<i32>(std::floor(z / cell));
            f32 best = 0.0f;
            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    const u32 salt = s.hash ^ 0x7007e25u;
                    const f32 px = (static_cast<f32>(cx + dx) +
                                    noise::lattice(salt, cx + dx, cz + dz)) *
                                   cell;
                    const f32 pz = (static_cast<f32>(cz + dz) +
                                    noise::lattice(salt + 1u, cx + dx, cz + dz)) *
                                   cell;
                    const f32 rr = cell * 0.45f;
                    const f32 d = std::hypot(x - px, z - pz) / rr;
                    if (d < 1.0f) {
                        best = glm::max(best, hc * (1.0f - d));
                    }
                }
            }
            k.lift = best * (1.0f - ss(0.8f, 1.0f, f.n));
            k.flank = k.lift > 1.0f ? 0.5f : 0.0f;
        }
        break;
    }
    case KernelShape::Mound: {
        const Frame f = frameOf(s, s.radius, 1.0f, x, z);
        if (f.n < 1.0f) {
            const f32 kk = (1.0f - f.n * f.n) * (1.0f - f.n * f.n);
            if (traits.moundBasin > 0.0f) {
                k.basin = traits.moundBasin * kk;
            } else if (traits.moundLift) {
                k.lift = glm::min(h, 12.0f) * kk;
            }
        }
        break;
    }
    case KernelShape::Pad: {
        const Frame f = frameOf(s, s.radius, 1.0f, x, z);
        if (f.n < 1.0f) {
            k.padFlat = 1.0f - ss(0.7f, 1.0f, f.n);
        }
        break;
    }
    }
    (void)world;
    return k;
}

// Distance to a segment and the parameter along it.
f32 segmentDistance(f32 px, f32 pz, f32 ax, f32 az, f32 bx, f32 bz,
                    f32& t) {
    const f32 dx = bx - ax;
    const f32 dz = bz - az;
    const f32 len2 = dx * dx + dz * dz;
    t = len2 > 0.0f
            ? glm::clamp(((px - ax) * dx + (pz - az) * dz) / len2, 0.0f, 1.0f)
            : 0.0f;
    return std::hypot(px - (ax + dx * t), pz - (az + dz * t));
}

} // namespace

namespace {

struct CharacterStyle {
    f32 reliefMul, wavelengthMul, wetBias, hardBias, coverBias, terrace;
};

// docs/POI-CATALOGUE.md §E, the temperate column (the other biomes
// reuse the styles; their palettes come from the climate).
constexpr CharacterStyle kCharacters[] = {
    { 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.25f },     // rolling meadow
    { 0.8f, 0.7f, 0.1f, 0.0f, 0.0f, 0.1f },      // bocage
    { 1.25f, 0.85f, 0.0f, 0.0f, 0.0f, 0.4f },    // wooded hills
    { 0.4f, 1.2f, 0.6f, -0.1f, 0.2f, 0.0f },     // marsh
    { 0.7f, 1.5f, -0.2f, 0.35f, -0.1f, 0.9f },   // rocky plateau
    { 0.9f, 1.8f, -0.1f, 0.1f, 0.3f, 0.55f },    // heath
};

} // namespace

u64 hashKey(const PoiPlanParams& p) {
    core::Fnv64 h;
    reflect::hashReflected(PoiPlanParams::staticTypeInfo(), &p, h);
    return h.value;
}

PlanSample planSampleAt(const WorldLayerParams& world,
                        const PoiPlanParams& plan, f32 x, f32 z,
                        const ZoneParams* zones) {
    PlanSample out;
    memoReady(world, plan, zones);
    // Sites: the 3x3 moyen and petit cells, the grand cells within reach
    // (a grand's cone reaches ~1 km: its own cell and the neighbours).
    f32 nearestD = 1.0e30f;
    // The three nearest moyen/grand sites for the character blend.
    f32 nearD[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
    u8 nearC[3] = { 0, 0, 0 };
    for (const PoiTier tier : { PoiTier::Grand, PoiTier::Moyen, PoiTier::Petit }) {
        const f32 size = cellSize(plan, tier);
        const i32 cx = static_cast<i32>(std::floor(x / size));
        const i32 cz = static_cast<i32>(std::floor(z / size));
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
                const CellSite& c = typedSite(world, plan, tier, cx + dx, cz + dz);
                if (!c.present) {
                    continue;
                }
                const PoiSite& s = c.site;
                const f32 d = std::hypot(x - s.x, z - s.z);
                if (tier != PoiTier::Petit) {
                    if (d < nearestD) {
                        nearestD = d;
                        out.character = static_cast<u8>(s.hash % 6u);
                    }
                    const u8 character = static_cast<u8>(s.hash % 6u);
                    for (u32 k = 0; k < 3; ++k) {
                        if (d < nearD[k]) {
                            for (u32 j = 2; j > k; --j) {
                                nearD[j] = nearD[j - 1];
                                nearC[j] = nearC[j - 1];
                            }
                            nearD[k] = d;
                            nearC[k] = character;
                            break;
                        }
                    }
                }
                // Footprint reject before any kernel (cones derive their
                // footprint from the height: bound by the max slope).
                const f32 reach = glm::max(
                    s.radius * 2.2f,
                    glm::max(s.height, 0.0f) / std::tan(plan.coneSlopeMinDeg *
                                                        0.017453292f));
                if (d > reach) {
                    continue;
                }
                const KernelOut k = kernelAt(world, plan, s, x, z);
                out.lift = glm::max(out.lift, k.lift);
                out.basin = glm::max(out.basin, k.basin);
                out.mesaTop = glm::max(out.mesaTop, k.mesaTop);
                out.flank = glm::max(out.flank, k.flank);
                out.padFlat = glm::max(out.padFlat, k.padFlat);
            }
        }
    }
    // The character blend: inverse-square weights of the three nearest
    // sites (a ~250 m fade at a Voronoi border).
    {
        f32 wsum = 0.0f;
        CharacterStyle mix { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        for (u32 k = 0; k < 3; ++k) {
            if (nearD[k] >= 1.0e29f) {
                continue;
            }
            const f32 w = 1.0f / (nearD[k] * nearD[k] + 150.0f * 150.0f);
            const CharacterStyle& c = kCharacters[nearC[k]];
            mix.reliefMul += w * c.reliefMul;
            mix.wavelengthMul += w * c.wavelengthMul;
            mix.wetBias += w * c.wetBias;
            mix.hardBias += w * c.hardBias;
            mix.coverBias += w * c.coverBias;
            mix.terrace += w * c.terrace;
            wsum += w;
        }
        if (wsum > 0.0f) {
            out.reliefMul = mix.reliefMul / wsum;
            out.wavelengthMul = mix.wavelengthMul / wsum;
            out.wetBias = mix.wetBias / wsum;
            out.hardBias = mix.hardBias / wsum;
            out.coverBias = mix.coverBias / wsum;
            out.terrace = mix.terrace / wsum;
        }
    }
    // Walks: corridors and screens of the edges around.
    {
        const f32 size = plan.moyenCell;
        const i32 reachCells = static_cast<i32>(std::ceil(plan.edgeReach / size));
        const i32 cx = static_cast<i32>(std::floor(x / size));
        const i32 cz = static_cast<i32>(std::floor(z / size));
        f32 screenLift = 0.0f;
        for (i32 dz = -reachCells; dz <= reachCells; ++dz) {
            for (i32 dx = -reachCells; dx <= reachCells; ++dx) {
                const CellSite& self = typedSite(world, plan, PoiTier::Moyen,
                                                 cx + dx, cz + dz);
                if (!self.present) {
                    continue;
                }
                for (const PoiSite& t : rawEdgesOf(world, plan, cx + dx, cz + dz)) {
                    if (!lowerRank(cx + dx, cz + dz, t.cellX, t.cellZ)) {
                        continue; // canonical endpoint only
                    }
                    bool mutual = false;
                    for (const PoiSite& back : rawEdgesOf(world, plan, t.cellX, t.cellZ)) {
                        if (back.cellX == cx + dx && back.cellZ == cz + dz) {
                            mutual = true;
                            break;
                        }
                    }
                    if (!mutual) {
                        continue;
                    }
                    const PoiSite& a = self.site;
                    const u32 eh = core::hashU32(a.hash ^ (t.hash * 0x27d4eb2fu));
                    const f32 ex = t.x - a.x;
                    const f32 ez = t.z - a.z;
                    const f32 len = std::hypot(ex, ez);
                    if (len < 1.0f) {
                        continue;
                    }
                    const f32 bend = glm::mix(-0.25f, 0.25f, roll01(eh, 1));
                    const f32 wx = (a.x + t.x) * 0.5f - ez / len * bend * len;
                    const f32 wz = (a.z + t.z) * 0.5f + ex / len * bend * len;
                    // Corridor: the nearer of the two segments.
                    f32 t1, t2;
                    const f32 d1 = segmentDistance(x, z, a.x, a.z, wx, wz, t1);
                    const f32 d2 = segmentDistance(x, z, wx, wz, t.x, t.z, t2);
                    const f32 half = glm::mix(plan.corridorHalfWidthMin,
                                              plan.corridorHalfWidthMax,
                                              roll01(eh, 2));
                    const f32 d = glm::min(d1, d2);
                    const f32 corridor = 1.0f - ss(half, half * 1.6f, d);
                    out.corridor = glm::max(out.corridor, corridor);
                    // Screen: a transverse ridge at 45-60 % of the walk,
                    // notched on the corridor (the col the walk crosses).
                    const f32 at = glm::mix(0.45f, 0.6f, roll01(eh, 3));
                    const f32 l1 = std::hypot(wx - a.x, wz - a.z);
                    const f32 total = l1 + std::hypot(t.x - wx, t.z - wz);
                    const f32 along = at * total;
                    f32 sx, sz, dirx, dirz;
                    if (along <= l1) {
                        const f32 u = along / glm::max(l1, 1.0f);
                        sx = glm::mix(a.x, wx, u);
                        sz = glm::mix(a.z, wz, u);
                        dirx = (wx - a.x) / glm::max(l1, 1.0f);
                        dirz = (wz - a.z) / glm::max(l1, 1.0f);
                    } else {
                        const f32 l2 = glm::max(total - l1, 1.0f);
                        const f32 u = (along - l1) / l2;
                        sx = glm::mix(wx, t.x, u);
                        sz = glm::mix(wz, t.z, u);
                        dirx = (t.x - wx) / l2;
                        dirz = (t.z - wz) / l2;
                    }
                    const f32 halfLen = glm::mix(plan.screenHalfLengthMin,
                                                 plan.screenHalfLengthMax,
                                                 roll01(eh, 4));
                    const f32 hs = glm::mix(plan.screenHeightMin,
                                            plan.screenHeightMax, roll01(eh, 5));
                    // Frame: u along the screen (perpendicular to the
                    // walk), v across it (along the walk).
                    const f32 rx = x - sx;
                    const f32 rz = z - sz;
                    const f32 su = (-dirz * rx + dirx * rz) / halfLen;
                    const f32 sv = (dirx * rx + dirz * rz) / plan.screenHalfWidth;
                    const f32 n = std::sqrt(su * su + sv * sv);
                    if (n < 1.0f) {
                        const f32 notch = 1.0f - plan.screenNotch * corridor;
                        screenLift = glm::max(screenLift, hs * (1.0f - n) * notch);
                    }
                }
            }
        }
        out.lift = glm::max(out.lift, screenLift);
    }
    // The cliffs: the character's terracing and the cones' flanks —
    // never across a walk's corridor or a pad (passability promised).
    out.terrace = glm::clamp(glm::max(out.terrace, 0.7f * out.flank) *
                                 (1.0f - out.corridor) * (1.0f - out.padFlat),
                             0.0f, 1.0f) *
                  plan.verticality;
    return out;
}

u8 characterPalette(u8 character) {
    switch (static_cast<PoiCharacter>(character % 6u)) {
    case PoiCharacter::WoodedHills: return 6;
    case PoiCharacter::Bocage: return 7;
    case PoiCharacter::Marsh: return 9;
    default: return 0; // meadow, rocky plateau, heath: cover variants
    }
}

PlanCharacter planCharacterAt(const WorldLayerParams& world,
                              const PoiPlanParams& plan, f32 x, f32 z,
                              const ZoneParams* zones) {
    PlanCharacter out;
    memoReady(world, plan, zones);
    f32 nearD[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
    u8 nearC[3] = { 0, 0, 0 };
    for (const PoiTier tier : { PoiTier::Grand, PoiTier::Moyen }) {
        const f32 size = cellSize(plan, tier);
        const i32 cx = static_cast<i32>(std::floor(x / size));
        const i32 cz = static_cast<i32>(std::floor(z / size));
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
                const CellSite& c = typedSite(world, plan, tier, cx + dx, cz + dz);
                if (!c.present) {
                    continue;
                }
                const f32 d = std::hypot(x - c.site.x, z - c.site.z);
                const u8 ch = static_cast<u8>(c.site.hash % 6u);
                for (u32 k = 0; k < 3; ++k) {
                    if (d < nearD[k]) {
                        for (u32 j = 2; j > k; --j) {
                            nearD[j] = nearD[j - 1];
                            nearC[j] = nearC[j - 1];
                        }
                        nearD[k] = d;
                        nearC[k] = ch;
                        break;
                    }
                }
            }
        }
    }
    f32 wsum = 0.0f, bias = 0.0f;
    for (u32 k = 0; k < 3; ++k) {
        if (nearD[k] >= 1.0e29f) {
            continue;
        }
        const f32 w = 1.0f / (nearD[k] * nearD[k] + 150.0f * 150.0f);
        bias += w * kCharacters[nearC[k]].coverBias;
        wsum += w;
    }
    out.character = nearC[0];
    out.coverBias = wsum > 0.0f ? bias / wsum : 0.0f;
    return out;
}

vector<PoiSite> poiSitesNear(const WorldLayerParams& world,
                             const PoiPlanParams& plan, f32 minX, f32 minZ,
                             f32 maxX, f32 maxZ, const ZoneParams* zones) {
    vector<PoiSite> out;
    memoReady(world, plan, zones);
    for (const PoiTier tier :
         { PoiTier::Grand, PoiTier::Moyen, PoiTier::Petit }) {
        const f32 size = cellSize(plan, tier);
        const f32 offset = cellOffset(plan, tier);
        // The grand may be pushed by the start clearance: one cell of
        // slack on the scan.
        const i32 slack = tier == PoiTier::Grand ? 1 : 0;
        const i32 cx0 = static_cast<i32>(std::floor((minX + offset) / size)) - slack;
        const i32 cx1 = static_cast<i32>(std::floor((maxX + offset) / size)) + slack;
        const i32 cz0 = static_cast<i32>(std::floor((minZ + offset) / size)) - slack;
        const i32 cz1 = static_cast<i32>(std::floor((maxZ + offset) / size)) + slack;
        for (i32 cz = cz0; cz <= cz1; ++cz) {
            for (i32 cx = cx0; cx <= cx1; ++cx) {
                const CellSite& c = typedSite(world, plan, tier, cx, cz);
                if (c.present && c.site.x >= minX && c.site.x < maxX &&
                    c.site.z >= minZ && c.site.z < maxZ) {
                    out.push_back(c.site);
                }
            }
        }
    }
    return out;
}

vector<PoiEdge> poiEdgesNear(const WorldLayerParams& world,
                             const PoiPlanParams& plan, f32 minX, f32 minZ,
                             f32 maxX, f32 maxZ, const ZoneParams* zones) {
    vector<PoiEdge> out;
    memoReady(world, plan, zones);
    const f32 size = plan.moyenCell;
    const i32 reachCells =
        static_cast<i32>(std::ceil(plan.edgeReach / size));
    const i32 cx0 = static_cast<i32>(std::floor(minX / size)) - reachCells;
    const i32 cx1 = static_cast<i32>(std::floor(maxX / size)) + reachCells;
    const i32 cz0 = static_cast<i32>(std::floor(minZ / size)) - reachCells;
    const i32 cz1 = static_cast<i32>(std::floor(maxZ / size)) + reachCells;
    const auto inRect = [&](const PoiSite& s) {
        return s.x >= minX && s.x < maxX && s.z >= minZ && s.z < maxZ;
    };
    for (i32 cz = cz0; cz <= cz1; ++cz) {
        for (i32 cx = cx0; cx <= cx1; ++cx) {
            const CellSite& self = typedSite(world, plan, PoiTier::Moyen, cx, cz);
            if (!self.present) {
                continue;
            }
            for (const PoiSite& t : rawEdgesOf(world, plan, cx, cz)) {
                // Canonical endpoint emits; symmetric: the partner must
                // list us too (its k-nearest may differ).
                if (!lowerRank(cx, cz, t.cellX, t.cellZ)) {
                    continue;
                }
                bool mutual = false;
                for (const PoiSite& back :
                     rawEdgesOf(world, plan, t.cellX, t.cellZ)) {
                    if (back.cellX == cx && back.cellZ == cz) {
                        mutual = true;
                        break;
                    }
                }
                if (!mutual || (!inRect(self.site) && !inRect(t))) {
                    continue;
                }
                PoiEdge e;
                e.a = self.site;
                e.b = t;
                const f32 mx = (e.a.x + e.b.x) * 0.5f;
                const f32 mz = (e.a.z + e.b.z) * 0.5f;
                const f32 dx = e.b.x - e.a.x;
                const f32 dz = e.b.z - e.a.z;
                const f32 len = std::hypot(dx, dz);
                const u32 eh = core::hashU32(e.a.hash ^ (e.b.hash * 0x27d4eb2fu));
                const f32 bend = glm::mix(-0.25f, 0.25f, roll01(eh, 1));
                e.wx = mx + (-dz / glm::max(len, 1.0f)) * bend * len;
                e.wz = mz + (dx / glm::max(len, 1.0f)) * bend * len;
                out.push_back(e);
            }
        }
    }
    return out;
}

} // namespace render::terraingen
