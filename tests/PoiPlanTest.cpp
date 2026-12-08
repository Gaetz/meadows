#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

#include "engine/terrain/generation/PoiPlan.hpp"
#include "engine/terrain/generation/MasterNetwork.hpp"
#include "engine/terrain/generation/TerrainGen.hpp"
#include "engine/terrain/generation/ZonePlan.hpp"

// The POI plan (docs/POI-CATALOGUE.md): world-anchored, deterministic,
// identical from either side of a map line; the densities and the
// variety rules the catalogue promises.

using namespace render::terraingen;

namespace {

ProceduralControlParams paramsFor(u32 seed) {
    ProceduralControlParams pc;
    pc.seed = seed;
    const ProceduralControls controls { pc }; // syncs world.seed
    return controls.params();
}

u64 siteKey(const PoiSite& s) {
    return (static_cast<u64>(static_cast<u32>(s.cellX)) << 34) ^
           (static_cast<u64>(static_cast<u32>(s.cellZ)) << 2) ^
           static_cast<u64>(s.tier);
}

u64 edgeKey(const PoiEdge& e) {
    const u64 a = siteKey(e.a);
    const u64 b = siteKey(e.b);
    return (a < b ? a : b) * 0x9e3779b97f4a7c15ull + (a < b ? b : a);
}

} // namespace

TEST_CASE("poi plan: deterministic and typed") {
    const ProceduralControlParams pc = paramsFor(1337);
    const auto a = poiSitesNear(pc.world, pc.poi, 0.0f, 0.0f, 8192.0f, 8192.0f);
    const auto b = poiSitesNear(pc.world, pc.poi, 0.0f, 0.0f, 8192.0f, 8192.0f);
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].x == b[i].x);
        CHECK(a[i].type == b[i].type);
        CHECK(a[i].height == b[i].height);
        CHECK(static_cast<u8>(a[i].type) < static_cast<u8>(PoiType::Count));
        CHECK(a[i].radius > 0.0f);
    }
    // Another seed moves them.
    const ProceduralControlParams other = paramsFor(42);
    const auto c = poiSitesNear(other.world, other.poi, 0.0f, 0.0f, 8192.0f, 8192.0f);
    bool moved = c.size() != a.size();
    for (size_t i = 0; !moved && i < a.size(); ++i) {
        moved = a[i].x != c[i].x;
    }
    CHECK(moved);
}

TEST_CASE("poi plan: densities per 8 km map") {
    // Over the LAND maps of the start continent: one grand each, 16
    // moyens each (one per 2 km cell), moyens never closer than a
    // kilometer, a few hundred petits. Archipelago world: the open
    // ocean composes nothing, so the sweep stays on the host core
    // (maps 0..2 of continent (0,0)).
    const ProceduralControlParams pc = paramsFor(1337);
    u32 grands = 0, moyens = 0, petits = 0, landMaps = 0;
    f32 closest = 1.0e9f;
    for (i32 mz = 0; mz < 3; ++mz) {
        for (i32 mx = 0; mx < 3; ++mx) {
            const f32 x0 = static_cast<f32>(mx) * 8192.0f;
            const f32 z0 = static_cast<f32>(mz) * 8192.0f;
            // The densities hold on the maps that are themselves land;
            // a coastal map loses its ocean share of the lattice.
            u32 wet = 0;
            for (u32 sz = 0; sz < 5; ++sz) {
                for (u32 sx = 0; sx < 5; ++sx) {
                    wet += worldSampleAt(pc.world,
                                         x0 + (0.5f + static_cast<f32>(sx)) *
                                                  (8192.0f / 5.0f),
                                         z0 + (0.5f + static_cast<f32>(sz)) *
                                                  (8192.0f / 5.0f))
                               .sea;
                }
            }
            const bool landMap = wet == 0;
            landMaps += landMap;
            const auto sites =
                poiSitesNear(pc.world, pc.poi, x0, z0, x0 + 8192.0f, z0 + 8192.0f);
            u32 g = 0, m = 0, p = 0;
            vector<const PoiSite*> ms;
            for (const PoiSite& s : sites) {
                if (s.tier == PoiTier::Grand) {
                    ++g;
                } else if (s.tier == PoiTier::Moyen) {
                    ++m;
                    ms.push_back(&s);
                } else {
                    ++p;
                }
            }
            if (landMap) {
                CHECK(g == 1);
                CHECK(m >= 14);
                CHECK(m <= 18);
            }
            for (size_t i = 0; i < ms.size(); ++i) {
                for (size_t j = i + 1; j < ms.size(); ++j) {
                    closest = std::min(
                        closest, std::hypot(ms[i]->x - ms[j]->x,
                                            ms[i]->z - ms[j]->z));
                }
            }
            grands += g;
            moyens += m;
            petits += p;
        }
    }
    MESSAGE("9 maps (", landMaps, " land): grands ", grands, ", moyens ",
            moyens, ", petits ", petits, ", closest moyen pair ", closest,
            " m");
    // A ~19 km continent often keeps ONE fully-land 8 km map; the
    // per-map gauges carry the guarantee there.
    CHECK(landMaps >= 1);
    // The big-continent world packs more land maps: the measured
    // floor of the moyen lattice sits at ~940 m (one per 2 km cell,
    // jittered) — never ADJACENT, which is the composition rule.
    CHECK(closest >= 900.0f);
    CHECK(petits >= landMaps * 150);
}

TEST_CASE("poi plan: symmetric at a map line") {
    // Sites and edges straddling x = 8192 computed from the west map's
    // rect and from the east map's rect are the SAME objects: the plan
    // has no per-map state.
    const ProceduralControlParams pc = paramsFor(1337);
    const auto west = poiEdgesNear(pc.world, pc.poi, 0.0f, 0.0f, 8192.0f, 8192.0f);
    const auto east = poiEdgesNear(pc.world, pc.poi, 8192.0f, 0.0f, 16384.0f, 8192.0f);
    std::map<u64, PoiEdge> byKey;
    for (const PoiEdge& e : west) {
        byKey[edgeKey(e)] = e;
    }
    u32 shared = 0;
    for (const PoiEdge& e : east) {
        const auto it = byKey.find(edgeKey(e));
        const bool straddles = (e.a.x < 8192.0f) != (e.b.x < 8192.0f);
        if (!straddles) {
            continue;
        }
        REQUIRE(it != byKey.end()); // the west map knows this crossing walk
        CHECK(it->second.wx == e.wx);
        CHECK(it->second.a.type == e.a.type);
        CHECK(it->second.b.type == e.b.type);
        ++shared;
    }
    // One row of maps may genuinely hold no east-west walk across its
    // line: the seam guarantee is that SOME walk crosses SOME map
    // line here — count the horizontal line too.
    const auto north = poiEdgesNear(pc.world, pc.poi, 0.0f, 8192.0f,
                                    8192.0f, 16384.0f);
    for (const PoiEdge& e : north) {
        shared += (e.a.z < 8192.0f) != (e.b.z < 8192.0f) ? 1u : 0u;
    }
    MESSAGE("walks crossing the lines at 8192: ", shared);
    CHECK(shared >= 1);
    // Each unordered pair appears once per query.
    std::map<u64, u32> counts;
    for (const PoiEdge& e : west) {
        ++counts[edgeKey(e)];
    }
    for (const auto& [k, n] : counts) {
        CHECK(n == 1);
    }
}

TEST_CASE("poi plan: the graph links every moyen, never two alike adjacent") {
    const ProceduralControlParams pc = paramsFor(1337);
    const auto sites = poiSitesNear(pc.world, pc.poi, -8192.0f, -8192.0f,
                                    16384.0f, 16384.0f);
    const auto edges = poiEdgesNear(pc.world, pc.poi, -8192.0f, -8192.0f,
                                    16384.0f, 16384.0f);
    std::map<u64, u32> degree;
    u32 alike = 0;
    for (const PoiEdge& e : edges) {
        ++degree[siteKey(e.a)];
        ++degree[siteKey(e.b)];
        alike += e.a.type == e.b.type;
        CHECK(std::hypot(e.a.x - e.b.x, e.a.z - e.b.z) <= pc.poi.edgeReach);
    }
    u32 moyens = 0, isolated = 0;
    std::map<u8, u32> typeCounts;
    for (const PoiSite& s : sites) {
        if (s.tier != PoiTier::Moyen) {
            continue;
        }
        ++moyens;
        isolated += degree[siteKey(s)] == 0;
        ++typeCounts[static_cast<u8>(s.type)];
    }
    MESSAGE("moyens ", moyens, ", edges ", edges.size(), ", isolated ",
            isolated, ", alike-adjacent ", alike, ", distinct types ",
            typeCounts.size());
    // Archipelago coasts: a headland site can stand alone on its
    // stretch of coast, every land partner slot drowned — a walk
    // cannot reach it and that is the geography's say (the warped
    // coasts of E1b cut a couple per sweep).
    CHECK(isolated <= 2);
    // F3 compares a site with its lower-rank neighbour on one draw:
    // a share of alike pairs survives. Measured 4-8 % by world while
    // the start disc drew from its own wide table; 12-13 % with the
    // start typed from the normal (narrower) massif tables like
    // everywhere else — the guard only catches a collapse of variety.
    CHECK(100 * alike <= 16 * static_cast<u32>(edges.size())); // water fallbacks re-type after the F3 pass
    CHECK(typeCounts.size() >= 5);
}

TEST_CASE("poi plan: an escarpment is a cuesta — a crest over a back slope") {
    // Across an escarpment (its theta is the face line): the lift at
    // the top of the face exceeds the lift deep on the back side, and
    // the low side carries none. The plan's lift is the max over every
    // site, so a neighbour's kernel may cover a sample: most, not all.
    u32 checked = 0, cuestas = 0;
    for (const u32 seed : { 1u, 42u, 1337u, 2024u, 7u, 99u }) {
        const ProceduralControlParams pc = paramsFor(seed);
        const auto* zones = &pc.zones;
        const auto sites = poiSitesNear(pc.world, pc.poi, -8192.0f, -8192.0f,
                                        16384.0f, 16384.0f, zones);
        for (const PoiSite& s : sites) {
            if (s.type != PoiType::Escarpment || s.tier != PoiTier::Moyen) {
                continue;
            }
            const f32 r = s.radius * 2.0f;
            const f32 nx = -std::sin(s.theta);
            const f32 nz = std::cos(s.theta);
            const auto liftAt = [&](f32 v) {
                return planSampleAt(pc.world, pc.poi, s.x + nx * v * r,
                                    s.z + nz * v * r, zones)
                    .lift;
            };
            const f32 crest = liftAt(0.12f);
            const f32 back = liftAt(0.55f);
            const f32 low = liftAt(-0.3f);
            cuestas += crest > back + 20.0f && low < crest * 0.2f;
            ++checked;
        }
    }
    MESSAGE("escarpments checked ", checked, ", cuestas ", cuestas);
    CHECK(checked >= 3);
    CHECK(cuestas * 100 >= checked * 85);
}

TEST_CASE("poi plan: no form is cut at its footprint") {
    // Past poiFootprintReach a site shapes nothing: what it shapes just
    // inside must have come to nothing, or the reject leaves a wall (a
    // ridge's end stood 44-124 m, a canyon's its whole depth).
    f32 worst = 0.0f;
    PoiSite worstSite;
    u32 rings = 0;
    for (const u32 seed : { 1u, 42u, 1337u, 2024u }) {
        const ProceduralControlParams pc = paramsFor(seed);
        const auto* zones = &pc.zones;
        const auto sites = poiSitesNear(pc.world, pc.poi, -8192.0f, -8192.0f,
                                        16384.0f, 16384.0f, zones);
        for (const PoiSite& s : sites) {
            if (s.tier == PoiTier::Petit) {
                continue; // thousands, and the same code path
            }
            const f32 reach = poiFootprintReach(pc.poi, s);
            for (u32 k = 0; k < 32; ++k) {
                const f32 a = static_cast<f32>(k) * 0.19634954f;
                const f32 cx = std::cos(a), cz = std::sin(a);
                // Four samples a metre apart across the ring: a wall is
                // a step at the ring that its two neighbours do not
                // show (a steep flank shows in all three).
                PlanSample p[4];
                for (u32 i = 0; i < 4; ++i) {
                    const f32 d = reach - 1.5f + static_cast<f32>(i);
                    p[i] = planSampleAt(pc.world, pc.poi, s.x + cx * d,
                                        s.z + cz * d, zones);
                }
                const auto wall = [](f32 a0, f32 a1, f32 a2, f32 a3) {
                    return std::abs(a1 - a2) -
                           std::max(std::abs(a0 - a1), std::abs(a2 - a3));
                };
                const f32 step =
                    std::max(wall(p[0].lift, p[1].lift, p[2].lift, p[3].lift),
                             wall(p[0].basin, p[1].basin, p[2].basin,
                                  p[3].basin));
                if (step > worst) {
                    worst = step;
                    worstSite = s;
                }
            }
            ++rings;
        }
    }
    MESSAGE("footprint rings ", rings, ", worst wall ", worst, " m (",
            std::string(poiTypeName(worstSite.type)), " at ", worstSite.x,
            ", ", worstSite.z, ")");
    CHECK(rings >= 40);
    CHECK(worst < 2.0f);
}

TEST_CASE("poi plan: the start cell's grand stands clear of the spawn") {
    for (const u32 seed : { 1u, 42u, 1337u, 2024u }) {
        const ProceduralControlParams pc = paramsFor(seed);
        const auto sites = poiSitesNear(pc.world, pc.poi, 0.0f, 0.0f, 8192.0f, 8192.0f);
        for (const PoiSite& s : sites) {
            if (s.tier == PoiTier::Grand) {
                // Clear at the FOOT of the flank: the centre is at least
                // the clearance plus the narrowest cone footprint of its
                // height (the kernel's soft slope is at most the max).
                const f32 foot =
                    s.height / std::tan(pc.poi.coneSlopeMaxDeg * 0.017453292f);
                CHECK(std::hypot(s.x - pc.world.startX, s.z - pc.world.startZ) >=
                      pc.poi.grandStartClearance + foot - 1.0f);
            }
        }
    }
}

TEST_CASE("poi plan: the terrain reads the plan") {
    // A summit site lifts the controls at its centre by its height, a
    // basin site digs, a pad flattens, and a walk's corridor is a
    // gentle corridor at its waypoint. Plan off = no lift from sites.
    ProceduralControlParams pc;
    pc.seed = 1337;
    const ProceduralControls controls { pc };
    const auto& world = controls.params().world;
    const auto& plan = controls.params().poi;
    // The controls type the moyens by their zones: ask the plan the same.
    const auto* zones = &controls.params().zones;
    const auto sites = poiSitesNear(world, plan, -8192.0f, -8192.0f, 16384.0f,
                                    16384.0f, zones);
    u32 summits = 0, basins = 0, pads = 0;
    for (const PoiSite& s : sites) {
        const ControlSample c = controls.at(s.x, s.z);
        if (c.sea || c.base < 12.0f) {
            continue; // the shore gate
        }
        if ((s.type == PoiType::Summit || s.type == PoiType::Butte) &&
            s.tier != PoiTier::Petit) {
            CHECK(c.plateau >= 0.9f * s.height);
            ++summits;
        } else if (poiTraits(s.type).shape == KernelShape::Basin) {
            // A basin kernel (a plain lake among the petits, a tarn on
            // a high plateau) digs by the drawn depth.
            CHECK(c.basinDepth >= 0.9f * -s.height);
            ++basins;
        } else if (s.type == PoiType::CityPad) {
            CHECK(c.reliefScale <= 0.25f);
            ++pads;
        }
    }
    MESSAGE("checked summits ", summits, ", basins ", basins, ", pads ", pads);
    CHECK(summits >= 10);
    CHECK(basins >= 1);
    const auto edges =
        poiEdgesNear(world, plan, 0.0f, 0.0f, 8192.0f, 8192.0f, zones);
    u32 corridors = 0;
    for (const PoiEdge& e : edges) {
        const ControlSample c = controls.at(e.wx, e.wz);
        if (c.sea) {
            continue;
        }
        CHECK(c.gentle >= 0.5f);
        CHECK(c.calm >= 0.5f);
        ++corridors;
    }
    CHECK(corridors >= 10);
    // Plan off: the zones alone, no kernel — the sites no longer lift
    // the ground at their centre.
    ProceduralControlParams off = pc;
    off.rhythm.plan = false;
    const ProceduralControls reference { off };
    u32 differs = 0;
    for (const PoiSite& s : sites) {
        if (s.tier == PoiTier::Moyen &&
            reference.at(s.x, s.z).plateau != controls.at(s.x, s.z).plateau) {
            ++differs;
        }
    }
    CHECK(differs > 50);
}

TEST_CASE("poi plan: belvedere candidates around the start" * doctest::skip()) {
    ProceduralControlParams pc;
    pc.seed = 1337;
    const ProceduralControls controls { pc };
    const auto sites = poiSitesNear(controls.params().world, controls.params().poi,
                                    4096.0f - 2500.0f, 4096.0f - 2500.0f,
                                    4096.0f + 2500.0f, 4096.0f + 2500.0f);
    for (const PoiSite& s : sites) {
        if (s.tier == PoiTier::Petit) {
            continue;
        }
        MESSAGE("site ", std::string(poiTypeName(s.type)), " tier ", static_cast<int>(s.tier),
                " at (", s.x, ", ", s.z, ") d ",
                std::hypot(s.x - 4096.0f, s.z - 4096.0f), " h ", s.height);
    }
    CHECK(true);
}

TEST_CASE("poi plan: water points of interest sit on a master course") {
    // Rule F5: every moyen waterfall, canyon or confluence lies within
    // reach of a plan-free master course (the network the imprint
    // carves), oriented along it.
    ProceduralControlParams pc;
    pc.seed = 1337;
    const ProceduralControls controls { pc };
    const auto& world = controls.params().world;
    const auto& plan = controls.params().poi;
    ProceduralControlParams dry = pc;
    dry.rhythm.plan = false;
    const ProceduralControls dryControls { dry };
    const MacroParams macro;
    MasterNetworkParams net;
    net.seaLevel = macro.seaLevel;
    net.fleuveArea = 1.5e6f;
    const auto rivers = masterRiversNear(dryControls, macro, net, -9000.0f,
                                         -9000.0f, 17000.0f, 17000.0f);
    const auto sites = poiSitesNear(world, plan, -8192.0f, -8192.0f, 16384.0f, 16384.0f);
    u32 water = 0, nearAny = 0, moyens = 0;
    for (const PoiSite& s : sites) {
        if (s.tier != PoiTier::Moyen) {
            continue;
        }
        ++moyens;
        f32 nearest = 1.0e30f;
        for (const MasterRiver& river : rivers) {
            for (const MasterNode& n : river.nodes) {
                nearest = glm::min(nearest, std::hypot(n.x - s.x, n.z - s.z));
            }
        }
        nearAny += nearest <= plan.waterPoiReach;
        if (nearest <= plan.waterPoiReach && nearAny <= 3) {
            const PoiCourseHit hit =
                poiNearestCourse(world, plan, s.x, s.z, plan.waterPoiReach);
            MESSAGE("near site (", s.x, ", ", s.z, ") test-dist ", nearest,
                    " -> poiNearestCourse found ", hit.found, " dist ",
                    hit.dist);
        }
    }
    MESSAGE("fine courses in the rect: ", rivers.size(), "; moyens ", moyens,
            ", within reach of a course: ", nearAny);
    {
        std::map<std::string, u32> hist;
        for (const PoiSite& s : sites) {
            if (s.tier == PoiTier::Moyen) {
                ++hist[poiTypeName(s.type)];
            }
        }
        std::string line;
        for (const auto& [name, n] : hist) {
            line += name + " " + std::to_string(n) + ", ";
        }
        MESSAGE("moyen types: ", line);
    }
    for (const PoiSite& s : sites) {
        if (s.tier != PoiTier::Moyen ||
            (s.type != PoiType::Waterfall && s.type != PoiType::Canyon &&
             s.type != PoiType::Confluence)) {
            continue;
        }
        f32 nearest = 1.0e30f;
        for (const MasterRiver& river : rivers) {
            for (const MasterNode& n : river.nodes) {
                nearest = glm::min(nearest, std::hypot(n.x - s.x, n.z - s.z));
            }
        }
        CHECK(nearest <= plan.waterPoiReach + 1.0f);
        ++water;
    }
    MESSAGE("water POIs on courses: ", water);
    CHECK(water >= 3);
}

TEST_CASE("poi plan: archetype tables name catalogue types") {
    // The default table has no typo; a table is parsed as written, a
    // weight of 0 drops the entry and an unknown name is reported, not
    // drawn.
    CHECK(warnUnknownPoiNames(defaultZoneArchetypes()) == 0);
    const PoiTable t = parsePoiTable(" butte:40  sumit:30 ridge mesa:0");
    REQUIRE(t.entries.size() == 2);
    CHECK(t.entries[0].type == PoiType::Butte);
    CHECK(t.entries[0].weight == 40.0f);
    CHECK(t.entries[1].type == PoiType::Ridge);
    CHECK(t.entries[1].weight == 1.0f);
    REQUIRE(t.unknown.size() == 1);
    CHECK(t.unknown[0] == "sumit");
    ZoneArchetype bad;
    bad.name = "typo";
    bad.poi = "sumit:30 butte";
    CHECK(warnUnknownPoiNames({ bad }) == 1);
}
