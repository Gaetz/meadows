#include <doctest/doctest.h>

#include <cmath>

#include "engine/terrain/generation/DungeonSites.hpp"

using namespace render::terraingen;

namespace {

PoiSite poi(PoiType type, f32 x, f32 z, u32 hash) {
    PoiSite site;
    site.type = type;
    site.x = x;
    site.z = z;
    site.hash = hash;
    site.theta = 0.3f;
    return site;
}

Village village(f32 x, f32 z, u32 hash) {
    Village v;
    v.x = x;
    v.z = z;
    v.hash = hash;
    return v;
}

// A map 8 km wide: low in the south, above the snow line north of z = 6 km.
f32 slope(f32, f32 z) {
    return z > 6000.0f ? 1400.0f : 900.0f;
}

struct Map {
    vector<PoiSite> pois;
    vector<Village> villages;
    vector<f32> decay;
};

Map sampleMap() {
    Map m;
    m.villages = { village(2000, 2000, 11), village(5000, 3000, 12),
                   village(3000, 5000, 13) };
    m.decay = { 0.0f, 0.6f, 0.9f }; // one lived in, two gone
    u32 h = 100;
    for (const auto& [type, x, z] :
         { std::tuple { PoiType::Canyon, 1000.0f, 1000.0f },
           std::tuple { PoiType::Waterfall, 6500.0f, 1500.0f },
           std::tuple { PoiType::Spring, 4000.0f, 4500.0f },
           std::tuple { PoiType::KarstTowers, 7000.0f, 5000.0f },
           std::tuple { PoiType::Escarpment, 2600.0f, 2300.0f },
           std::tuple { PoiType::Ridge, 5700.0f, 3300.0f },
           std::tuple { PoiType::Butte, 1200.0f, 4800.0f },
           std::tuple { PoiType::Grove, 6800.0f, 3800.0f },
           std::tuple { PoiType::Cirque, 3000.0f, 7000.0f },
           std::tuple { PoiType::Tarn, 5000.0f, 7200.0f },
           std::tuple { PoiType::Summit, 6800.0f, 6900.0f },
           std::tuple { PoiType::Canyon, 2500.0f, 7300.0f }, // snowed in
           std::tuple { PoiType::PlainLake, 4200.0f, 1200.0f },
           std::tuple { PoiType::Butte, 2100.0f, 2050.0f } }) { // in a village
        m.pois.push_back(poi(type, x, z, ++h));
    }
    return m;
}

vector<DungeonSite> plan(const Map& m, u32 seed = 7,
                         const DungeonSiteParams& params = {}) {
    return planDungeonSites(seed, m.pois, m.villages, m.decay, slope, 0.0f,
                            0.0f, 8192.0f, params);
}

i32 count(const vector<DungeonSite>& sites, DungeonKind kind) {
    i32 n = 0;
    for (const DungeonSite& s : sites) {
        n += s.kind == kind ? 1 : 0;
    }
    return n;
}

} // namespace

TEST_CASE("dungeon sites: each kind stands where it belongs") {
    const Map m = sampleMap();
    const vector<DungeonSite> sites = plan(m);
    REQUIRE_FALSE(sites.empty());
    for (const DungeonSite& s : sites) {
        const f32 height = slope(s.x, s.z);
        CAPTURE(static_cast<int>(s.kind));
        CAPTURE(s.x);
        CAPTURE(s.z);
        switch (s.kind) {
        case DungeonKind::IceCave:
            CHECK(height >= 1250.0f);
            break;
        case DungeonKind::Crypt: {
            // Under a village, and one left to ruin.
            REQUIRE(s.village >= 0);
            const Village& v = m.villages[static_cast<size_t>(s.village)];
            CHECK(s.x == v.x);
            CHECK(s.z == v.z);
            CHECK(m.decay[static_cast<size_t>(s.village)] >= 0.3f);
            break;
        }
        case DungeonKind::Mine: {
            REQUIRE(s.village >= 0);
            const Village& v = m.villages[static_cast<size_t>(s.village)];
            const f32 d = std::hypot(s.x - v.x, s.z - v.z);
            CHECK(d >= 300.0f);
            CHECK(d < 1200.0f);
            CHECK(height < 1250.0f);
            break;
        }
        case DungeonKind::Barrow:
            for (const Village& v : m.villages) {
                CHECK(std::hypot(s.x - v.x, s.z - v.z) >= 400.0f);
            }
            CHECK(height < 1250.0f);
            break;
        case DungeonKind::Cave:
            CHECK(height < 1250.0f);
            break;
        case DungeonKind::Count:
            break;
        }
    }
    // Two villages gone: two crypts. The lived-in one has none.
    CHECK(count(sites, DungeonKind::Crypt) == 2);
    CHECK(count(sites, DungeonKind::IceCave) == 2); // capped at two
    CHECK(count(sites, DungeonKind::Cave) >= 2);
    CHECK(count(sites, DungeonKind::Mine) >= 1);
    CHECK(count(sites, DungeonKind::Barrow) >= 1);
}

TEST_CASE("dungeon sites: entrances keep their distance, kinds their quota") {
    const Map m = sampleMap();
    const DungeonSiteParams params;
    const vector<DungeonSite> sites = plan(m);
    for (size_t i = 0; i < sites.size(); ++i) {
        for (size_t j = i + 1; j < sites.size(); ++j) {
            CHECK(std::hypot(sites[i].x - sites[j].x,
                             sites[i].z - sites[j].z) >= params.minSpacing);
        }
    }
    for (i32 kind = 0; kind < static_cast<i32>(DungeonKind::Count); ++kind) {
        CHECK(count(sites, static_cast<DungeonKind>(kind)) <=
              params.perMap[kind]);
    }
    DungeonSiteParams none;
    for (i32& quota : none.perMap) {
        quota = 0;
    }
    CHECK(plan(m, 7, none).empty());
}

TEST_CASE("dungeon sites: same map, same sites; each dungeon its own seed") {
    const Map m = sampleMap();
    const vector<DungeonSite> a = plan(m);
    const vector<DungeonSite> b = plan(m);
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].kind == b[i].kind);
        CHECK(a[i].x == b[i].x);
        CHECK(a[i].z == b[i].z);
        CHECK(a[i].seed == b[i].seed);
        for (size_t j = i + 1; j < a.size(); ++j) {
            CHECK(a[i].seed != a[j].seed);
        }
    }
    // Another map seed keeps the places — they are the map's — and
    // changes the dungeons under them.
    const vector<DungeonSite> other = plan(m, 8);
    bool seedsDiffer = false;
    for (const DungeonSite& s : other) {
        for (const DungeonSite& t : a) {
            seedsDiffer = seedsDiffer ||
                          (s.x == t.x && s.z == t.z && s.kind == t.kind &&
                           s.seed != t.seed);
        }
    }
    CHECK(seedsDiffer);
}

TEST_CASE("dungeon sites: a map without snow has no ice cave") {
    const Map m = sampleMap();
    const auto flat = [](f32, f32) { return 600.0f; };
    const vector<DungeonSite> sites = planDungeonSites(
        7, m.pois, m.villages, m.decay, flat, 0.0f, 0.0f, 8192.0f, {});
    CHECK(count(sites, DungeonKind::IceCave) == 0);
    CHECK(count(sites, DungeonKind::Cave) >= 2);
    // And nothing at the map's edge or beyond it.
    Map edge = m;
    edge.pois = { poi(PoiType::Canyon, 20.0f, 4000.0f, 900),
                  poi(PoiType::Canyon, 9000.0f, 4000.0f, 901) };
    edge.villages.clear();
    edge.decay.clear();
    CHECK(planDungeonSites(7, edge.pois, edge.villages, edge.decay, flat,
                           0.0f, 0.0f, 8192.0f, {})
              .empty());
}

TEST_CASE("dungeon sites: a way in is at the foot of its landform, facing out") {
    // One butte, far from any village: the barrow it earns stands off its
    // footprint, on the low side, looking away from it.
    vector<PoiSite> pois { poi(PoiType::Butte, 4000.0f, 4000.0f, 9) };
    pois[0].radius = 60.0f;
    const auto tilted = [](f32 x, f32) { return 900.0f - 0.1f * x; };
    const vector<DungeonSite> sites = planDungeonSites(
        7, pois, {}, {}, tilted, 0.0f, 0.0f, 8192.0f, {});
    REQUIRE(sites.size() == 1);
    const DungeonSite& s = sites[0];
    CHECK(s.kind == DungeonKind::Barrow);
    const f32 off = std::hypot(s.x - 4000.0f, s.z - 4000.0f);
    CHECK(off == doctest::Approx(75.0f).epsilon(0.01));
    CHECK(s.x > 4040.0f); // the ground falls toward +x
    // Out along (sin theta, cos theta): away from the butte.
    CHECK((s.x - 4000.0f) * std::sin(s.theta) +
              (s.z - 4000.0f) * std::cos(s.theta) >
          70.0f);
}

TEST_CASE("dungeon sites: a way in settles on gentle, dry ground") {
    // A cliff band along x = 0 (50 m high over 10 m), a hillside east of
    // it, a pond on the flat west of it.
    const auto ground = [](f32 x, f32) {
        if (x < -5.0f) {
            return 0.0f;
        }
        if (x < 5.0f) {
            return (x + 5.0f) * 5.0f;
        }
        return 50.0f + (x - 5.0f) * 0.25f;
    };
    const auto wet = [](f32 x, f32) { return x < -20.0f; };
    DungeonSite site;
    site.x = 0.0f; // planned in the middle of the cliff
    site.z = 100.0f;
    CHECK(settleDungeonSite(site, ground, wet));
    CHECK(std::abs(site.x) > 14.0f); // off the cliff, disc and all
    CHECK(site.x > -20.0f + 13.0f);  // and clear of the pond's shore
    CHECK_FALSE(wet(site.x, site.z));
    if (site.x > 0.0f) {
        // On the hillside: facing down it, toward -x.
        CHECK(std::sin(site.theta) < -0.9f);
    }
    // The same ground, the same spot.
    DungeonSite again;
    again.x = 0.0f;
    again.z = 100.0f;
    settleDungeonSite(again, ground, wet);
    CHECK(again.x == site.x);
    CHECK(again.z == site.z);
    CHECK(again.theta == site.theta);

    // Nothing but cliff and water: the least steep dry spot, and it says so.
    const auto wall = [](f32 x, f32) { return x * 3.0f; };
    DungeonSite stuck;
    CHECK_FALSE(settleDungeonSite(stuck, wall, wet));
    CHECK_FALSE(wet(stuck.x, stuck.z));
}
