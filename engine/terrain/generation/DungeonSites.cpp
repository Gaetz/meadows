#include "engine/terrain/generation/DungeonSites.hpp"

#include <algorithm>
#include <tuple>

#include "engine/core/DetMath.hpp"
#include "engine/core/Hash.hpp"

namespace render::terraingen {

namespace {

// A place a dungeon could be, before the draw.
struct Candidate {
    DungeonSite site;
    u32 order { 0 }; // seeded rank within its kind
    u32 index { 0 }; // its source's index: the total order's last word
};

bool oneOf(PoiType type, std::initializer_list<PoiType> set) {
    return std::find(set.begin(), set.end(), type) != set.end();
}

f32 distance(f32 ax, f32 az, f32 bx, f32 bz) {
    const f32 dx = ax - bx;
    const f32 dz = az - bz;
    return std::sqrt(dx * dx + dz * dz);
}

} // namespace

vector<DungeonSite> planDungeonSites(
    u32 mapSeed, const vector<PoiSite>& pois, const vector<Village>& villages,
    const vector<f32>& villageDecay,
    const std::function<f32(f32 x, f32 z)>& heightAt, f32 minX, f32 minZ,
    f32 size, const DungeonSiteParams& params) {
    // Entrances keep clear of the map's edge: the dungeon is this map's.
    const f32 margin = 96.0f;
    const auto inside = [&](f32 x, f32 z) {
        return x > minX + margin && z > minZ + margin &&
               x < minX + size - margin && z < minZ + size - margin;
    };
    const auto nearestVillage = [&](f32 x, f32 z) {
        f32 best = 1e9f;
        for (const Village& village : villages) {
            best = std::min(best, distance(x, z, village.x, village.z));
        }
        return best;
    };

    vector<Candidate> candidates;
    const auto add = [&](DungeonKind kind, f32 x, f32 z, f32 theta, u32 salt,
                         u32 index, i32 village) {
        Candidate c;
        c.site.kind = kind;
        c.site.x = x;
        c.site.z = z;
        c.site.theta = theta;
        c.site.seed = core::hashU32(mapSeed ^ core::hashU32(salt) ^
                                    (static_cast<u32>(kind) * 0x9E3779B9u));
        c.site.village = village;
        c.order = core::hashU32(c.site.seed ^ 0x51E5u);
        c.index = index;
        candidates.push_back(c);
    };

    // The way in is at the FOOT of its landform, facing out: the lowest
    // ground round its footprint. A landform's middle is its rock, its
    // water or its summit — no place for a door.
    const auto footOf = [&](const PoiSite& poi, f32& x, f32& z, f32& theta) {
        const f32 reach = poi.radius + 15.0f;
        f32 lowest = 1e9f;
        for (i32 step = 0; step < 8; ++step) {
            const f32 angle = poi.theta + 0.785398f * static_cast<f32>(step);
            const f32 fx = poi.x + dmath::sin(angle) * reach;
            const f32 fz = poi.z + dmath::cos(angle) * reach;
            const f32 h = heightAt(fx, fz);
            if (h < lowest) {
                lowest = h;
                x = fx;
                z = fz;
                theta = angle;
            }
        }
    };

    for (u32 i = 0; i < pois.size(); ++i) {
        const PoiSite& poi = pois[i];
        PoiSite foot = poi;
        footOf(poi, foot.x, foot.z, foot.theta);
        if (!inside(poi.x, poi.z) || !inside(foot.x, foot.z)) {
            continue;
        }
        const f32 height = heightAt(poi.x, poi.z);
        const bool snow = height >= params.snowLine;
        // Above the snow: where ice gathers and cuts.
        if (snow && oneOf(poi.type, { PoiType::Cirque, PoiType::Tarn,
                                      PoiType::Col, PoiType::Summit,
                                      PoiType::Needle, PoiType::Ridge })) {
            add(DungeonKind::IceCave, foot.x, foot.z, foot.theta, poi.hash, i,
                -1);
        }
        if (snow) {
            continue;
        }
        // Where water or a fault opened the rock.
        if (oneOf(poi.type, { PoiType::Canyon, PoiType::Escarpment,
                              PoiType::Waterfall, PoiType::KarstTowers,
                              PoiType::Spring, PoiType::Crater })) {
            add(DungeonKind::Cave, foot.x, foot.z, foot.theta, poi.hash, i, -1);
        }
        // A rise apart from the living.
        if (oneOf(poi.type, { PoiType::Butte, PoiType::LoneTree,
                              PoiType::Grove, PoiType::Boulders }) &&
            nearestVillage(poi.x, poi.z) >= params.barrowClearance) {
            add(DungeonKind::Barrow, foot.x, foot.z, foot.theta,
                poi.hash ^ 0xBA220u, i, -1);
        }
        // Rock worth digging, within a walk of a village: the nearest
        // village owns it.
        if (oneOf(poi.type, { PoiType::Escarpment, PoiType::Ridge,
                              PoiType::Butte, PoiType::Mesa, PoiType::Hoodoos,
                              PoiType::Boulders, PoiType::Canyon })) {
            i32 owner = -1;
            f32 best = params.mineMaxDistance;
            for (u32 v = 0; v < villages.size(); ++v) {
                const f32 d =
                    distance(poi.x, poi.z, villages[v].x, villages[v].z);
                if (d >= params.mineMinDistance && d < best) {
                    best = d;
                    owner = static_cast<i32>(v);
                }
            }
            if (owner >= 0) {
                add(DungeonKind::Mine, foot.x, foot.z, foot.theta,
                    poi.hash ^ 0x313E5u, i, owner);
            }
        }
    }
    // Under a village left to ruin.
    for (u32 v = 0; v < villages.size(); ++v) {
        const Village& village = villages[v];
        const f32 decay = v < villageDecay.size() ? villageDecay[v] : 0.0f;
        if (decay >= params.cryptMinDecay && inside(village.x, village.z)) {
            add(DungeonKind::Crypt, village.x, village.z, village.theta,
                village.hash, v, static_cast<i32>(v));
        }
    }

    // The draw: kind by kind, each kind's candidates in their seeded
    // order, a candidate kept when no entrance already stands too near.
    // Crypts first — they are tied to their village and cannot move —
    // then the rest.
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) {
                  return std::tuple { a.site.kind, a.order, a.index } <
                         std::tuple { b.site.kind, b.order, b.index };
              });
    vector<DungeonSite> sites;
    static constexpr DungeonKind kDrawOrder[] = {
        DungeonKind::Crypt, DungeonKind::Mine, DungeonKind::IceCave,
        DungeonKind::Cave,  DungeonKind::Barrow,
    };
    for (const DungeonKind kind : kDrawOrder) {
        i32 taken = 0;
        for (const Candidate& c : candidates) {
            if (c.site.kind != kind ||
                taken >= params.perMap[static_cast<size_t>(kind)]) {
                continue;
            }
            bool clear = true;
            for (const DungeonSite& placed : sites) {
                // A crypt may sit by its own village's mine; nothing else
                // shares a spot.
                clear = clear && distance(c.site.x, c.site.z, placed.x,
                                          placed.z) >= params.minSpacing;
            }
            if (clear) {
                sites.push_back(c.site);
                ++taken;
            }
        }
    }
    return sites;
}

bool settleDungeonSite(DungeonSite& site,
                       const std::function<f32(f32 x, f32 z)>& heightAt,
                       const std::function<bool(f32 x, f32 z)>& wetAt,
                       f32 reach, f32 clear) {
    constexpr f32 kWet = 1e6f;
    // How far the ground rises or falls across a disc, per meter: the
    // steepest of its spokes. Water on it or at its edge rules it out.
    const auto steepness = [&](f32 x, f32 z) {
        if (wetAt(x, z)) {
            return kWet;
        }
        for (i32 step = 0; step < 8; ++step) {
            const f32 angle = 0.785398f * static_cast<f32>(step);
            if (wetAt(x + dmath::sin(angle) * clear * 1.5f,
                      z + dmath::cos(angle) * clear * 1.5f)) {
                return kWet;
            }
        }
        // The steepest the ground gets anywhere on the disc, read at the
        // scale of a step: what matters is rock faces, not the hillside's
        // own lean — a doorway is dug INTO a slope.
        constexpr f32 kStep = 2.0f;
        const auto gradient = [&](f32 px, f32 pz) {
            const f32 dx = heightAt(px + kStep, pz) - heightAt(px - kStep, pz);
            const f32 dz = heightAt(px, pz + kStep) - heightAt(px, pz - kStep);
            return std::sqrt(dx * dx + dz * dz) / (2.0f * kStep);
        };
        f32 worst = gradient(x, z);
        for (i32 ring = 1; ring <= 2; ++ring) {
            const f32 radius = clear * 0.5f * static_cast<f32>(ring);
            for (i32 step = 0; step < 8; ++step) {
                const f32 angle = 0.785398f * static_cast<f32>(step);
                worst = std::max(worst,
                                 gradient(x + dmath::sin(angle) * radius,
                                          z + dmath::cos(angle) * radius));
            }
        }
        return worst;
    };
    // Rise over run. Ground steeper than about 1.2 is clad in cliff stone
    // (rock::CliffParams::slopeMin): well under it, with room to spare.
    constexpr f32 kGentle = 0.8f;
    constexpr f32 kRing = 8.0f;
    f32 bestX = site.x;
    f32 bestZ = site.z;
    f32 best = steepness(site.x, site.z);
    bool found = best < kGentle;
    for (f32 radius = kRing; radius <= reach && !found; radius += kRing) {
        for (i32 step = 0; step < 12 && !found; ++step) {
            const f32 angle = site.theta + 0.523599f * static_cast<f32>(step);
            const f32 x = site.x + dmath::sin(angle) * radius;
            const f32 z = site.z + dmath::cos(angle) * radius;
            const f32 steep = steepness(x, z);
            if (steep < best) {
                best = steep;
                bestX = x;
                bestZ = z;
                found = steep < kGentle;
            }
        }
    }
    site.x = bestX;
    site.z = bestZ;
    // Facing down the slope behind it, read wide enough to see the hill
    // and not the stone.
    const f32 span = clear * 2.0f;
    const f32 fallX = heightAt(site.x - span, site.z) -
                      heightAt(site.x + span, site.z);
    const f32 fallZ = heightAt(site.x, site.z - span) -
                      heightAt(site.x, site.z + span);
    if (std::sqrt(fallX * fallX + fallZ * fallZ) > 0.06f * 2.0f * span) {
        site.theta = dmath::atan2(fallX, fallZ);
    }
    return found;
}

} // namespace render::terraingen
