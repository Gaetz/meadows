#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

#include "data/forms/CoreForms.hpp"
#include "data/forms/DungeonForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/forms/VisualForms.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "world/dungeon/DungeonMapSites.hpp"
#include "world/dungeon/DungeonTheme.hpp"

// Seconds-to-minutes cases (bakes, sims): the "slow" suite, skipped by
// the fast run (-tse=slow), kept by the full one (docs/AUDIT/U9-tests.md).
TEST_SUITE_BEGIN("slow");

using namespace world;

namespace {

// The shipped themes, through the real parser and resolver, with one stub
// StaticForm standing for every form the themes instantiate (they live in
// other plugins): what is under test is the themes file itself.
struct ShippedThemes {
    data::FormTypeRegistry types;
    data::FormDatabase db;
    std::optional<data::Plugin> plugin;

    ShippedThemes() {
        data::registerCoreFormTypes(types);
        data::registerVisualFormTypes(types);
        data::registerDungeonFormTypes(types);
        const auto path = std::filesystem::path(__FILE__)
                              .parent_path()
                              .parent_path() /
                          "game" / "data" / "base" / "dungeons.toml";
        std::ifstream file { path };
        std::stringstream content;
        content << file.rdbuf();
        auto parsed = data::parsePluginToml(content.str(), types, "dungeons");
        if (parsed.has_value()) {
            plugin = std::move(*parsed);
        }
    }
};

} // namespace

TEST_CASE("dungeon theme: the shipped themes parse and carry their children") {
    ShippedThemes shipped;
    REQUIRE(shipped.plugin.has_value());
    data::resolve({ &*shipped.plugin }, shipped.types, shipped.db);

    i32 themes = 0;
    data::forEach<data::DungeonThemeForm>(
        shipped.db, [&](const data::DungeonThemeForm& theme) {
            ++themes;
            CAPTURE(theme.editorId);
            CHECK_FALSE(theme.displayName.empty());
            CHECK(theme.patternMask > 0);
            CHECK(theme.floors >= 1);
            i32 spawns = 0;
            bool hasEnemy = false;
            bool hasChest = false;
            data::childrenOf<data::DungeonSpawnForm>(
                shipped.db, theme.id, [&](const data::DungeonSpawnForm& s) {
                    ++spawns;
                    CHECK(s.form.isValid());
                    CHECK(s.weight > 0.0f);
                    CHECK(s.minIntensity <= s.maxIntensity);
                    hasEnemy = hasEnemy || s.role == "enemy";
                    hasChest = hasChest || s.role == "chest";
                });
            CHECK(spawns >= 4);
            CHECK(hasEnemy);
            CHECK(hasChest);
            i32 pieces = 0;
            data::childrenOf<data::DungeonSetpieceForm>(
                shipped.db, theme.id,
                [&](const data::DungeonSetpieceForm& piece) {
                    ++pieces;
                    i32 features = 0;
                    data::childrenOf<data::DungeonSetpieceFeatureForm>(
                        shipped.db, piece.id,
                        [&](const data::DungeonSetpieceFeatureForm& f) {
                            ++features;
                            CHECK(f.form.isValid());
                            CHECK(f.countMin <= f.countMax);
                        });
                    CHECK(features >= 1);
                });
            CHECK(pieces >= 2);
        });
    CHECK(themes >= 5);
    for (const char* name : { "DungeonIceCave", "DungeonCrypt",
                              "DungeonBarrow" }) {
        CHECK(data::findByEditorId<data::DungeonThemeForm>(shipped.db, name));
    }
    CHECK(data::findByEditorId<data::DungeonThemeForm>(shipped.db,
                                                       "DungeonCave"));
    CHECK(data::findByEditorId<data::DungeonThemeForm>(shipped.db,
                                                       "DungeonMine"));
}

TEST_CASE("dungeon theme: a theme maps to params, pools and a palette") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    data::registerVisualFormTypes(types);
    data::registerDungeonFormTypes(types);
    data::FormDatabase db;
    const core::Guid themeId { 1, 0x7e };
    const core::Guid enemyA { 2, 0x7e };
    const core::Guid enemyB { 3, 0x7e };
    const core::Guid crate { 4, 0x7e };
    for (const core::Guid& id : { enemyA, enemyB, crate }) {
        auto stub = std::make_unique<data::StaticForm>();
        stub->id = id;
        db.add(std::move(stub), data::StaticForm::staticTypeInfo());
    }
    {
        auto theme = std::make_unique<data::DungeonThemeForm>();
        theme->id = themeId;
        theme->editorId = "TestTheme";
        theme->archetype = 1;
        theme->patternMask = 0b101; // two paths, hidden shortcut
        theme->floors = 2;
        theme->grid = 12;
        theme->waterShare = 1.0f;
        theme->torchSpacing = 0.0f;
        theme->waterTint = { 0.1f, 0.2f, 0.3f };
        db.add(std::move(theme), data::DungeonThemeForm::staticTypeInfo());
    }
    const auto addSpawn = [&](u64 n, const char* role, const core::Guid& form,
                              f32 lo, f32 hi) {
        auto spawn = std::make_unique<data::DungeonSpawnForm>();
        spawn->id = { n, 0x5a };
        spawn->parent = themeId;
        spawn->role = role;
        spawn->form = form;
        spawn->minIntensity = lo;
        spawn->maxIntensity = hi;
        db.add(std::move(spawn), data::DungeonSpawnForm::staticTypeInfo());
    };
    addSpawn(1, "enemy", enemyA, 0.0f, 0.5f);
    addSpawn(2, "enemy", enemyB, 0.5f, 1.0f);
    addSpawn(3, "guardian", enemyB, 0.0f, 1.0f);
    addSpawn(4, "nonsense", enemyA, 0.0f, 1.0f); // unknown role: dropped
    addSpawn(5, "chest", core::Guid { 99, 99 }, 0.0f, 1.0f); // unresolved
    {
        auto piece = std::make_unique<data::DungeonSetpieceForm>();
        piece->id = { 1, 0x5e };
        piece->parent = themeId;
        piece->site = "deadend";
        piece->maxPerDungeon = 2;
        db.add(std::move(piece), data::DungeonSetpieceForm::staticTypeInfo());
        auto feature = std::make_unique<data::DungeonSetpieceFeatureForm>();
        feature->id = { 2, 0x5e };
        feature->parent = { 1, 0x5e };
        feature->form = crate;
        feature->countMin = 2;
        feature->countMax = 3;
        feature->place = "wall";
        db.add(std::move(feature),
               data::DungeonSetpieceFeatureForm::staticTypeInfo());
    }

    const auto* theme = static_cast<const data::DungeonThemeForm*>(
        db.get(db.handleOf(themeId)));
    REQUIRE(theme != nullptr);
    const DungeonThemeBuild build = buildDungeonTheme(db, *theme, 77);
    const dungeon::DungeonParams& p = build.params;
    CHECK(p.seed == 77);
    CHECK(p.mission.archetype == dungeon::Archetype::Hub);
    REQUIRE(p.mission.patterns.size() == 2);
    CHECK(p.mission.patterns[1] == dungeon::CyclePattern::HiddenShortcut);
    CHECK(p.space.floors == 2);
    CHECK(p.space.gridX == 12);
    CHECK(p.space.waterShare == 1.0);
    CHECK(p.torchSpacing == 0.0f);
    CHECK(build.palette.waterTint.z == doctest::Approx(0.3f));

    // Slot 0 is nothing; the three resolved forms follow, each once.
    REQUIRE(build.palette.forms.size() == 4);
    CHECK_FALSE(build.palette.at(0).isValid());
    const auto& enemies =
        p.populate.pools[static_cast<size_t>(dungeon::SpawnRole::Enemy)];
    REQUIRE(enemies.size() == 2);
    CHECK(build.palette.at(enemies[0].slot) == enemyA);
    CHECK(build.palette.at(enemies[1].slot) == enemyB);
    CHECK(enemies[1].minIntensity == 0.5f);
    const auto& guardians =
        p.populate.pools[static_cast<size_t>(dungeon::SpawnRole::Guardian)];
    REQUIRE(guardians.size() == 1);
    CHECK(guardians[0].slot == enemies[1].slot); // one slot per form
    CHECK(p.populate.pools[static_cast<size_t>(dungeon::SpawnRole::Chest)]
              .empty());
    REQUIRE(p.populate.setpieces.size() == 1);
    CHECK(p.populate.setpieces[0].site == dungeon::SetpieceSite::DeadEnd);
    CHECK(p.populate.setpieces[0].maxPerDungeon == 2);
    REQUIRE(p.populate.setpieces[0].features.size() == 1);
    CHECK(p.populate.setpieces[0].features[0].place ==
          dungeon::FeaturePlace::Wall);
    CHECK(build.palette.at(p.populate.setpieces[0].features[0].slot) == crate);
}

TEST_CASE("dungeon theme: the shipped cave bakes dark, doorless and wet") {
    ShippedThemes shipped;
    REQUIRE(shipped.plugin.has_value());
    // Stand a stub for every form the themes point at.
    data::resolve({ &*shipped.plugin }, shipped.types, shipped.db);
    vector<core::Guid> wanted;
    data::forEach<data::DungeonSpawnForm>(
        shipped.db,
        [&](const data::DungeonSpawnForm& s) { wanted.push_back(s.form); });
    data::forEach<data::DungeonSetpieceFeatureForm>(
        shipped.db, [&](const data::DungeonSetpieceFeatureForm& f) {
            wanted.push_back(f.form);
        });
    for (const core::Guid& id : wanted) {
        if (!shipped.db.handleOf(id).isValid()) {
            auto stub = std::make_unique<data::StaticForm>();
            stub->id = id;
            shipped.db.add(std::move(stub), data::StaticForm::staticTypeInfo());
        }
    }
    const auto* cave = data::findByEditorId<data::DungeonThemeForm>(
        shipped.db, "DungeonCave");
    REQUIRE(cave != nullptr);

    u32 flooded = 0;
    u32 props = 0;
    for (u32 seed = 1; seed <= 4; ++seed) {
        DungeonThemeBuild build = buildDungeonTheme(shipped.db, *cave, seed);
        build.params.voxelSize = 1.8f;
        const dungeon::DungeonBakeResult r = dungeon::bakeDungeon(build.params);
        CAPTURE(seed);
        REQUIRE_FALSE(r.empty());
        CHECK(r.torches.empty());
        CHECK(r.countOf(dungeon::AnchorKind::Barrier) == 0);
        CHECK(r.countOf(dungeon::AnchorKind::Lever) == 0);
        CHECK(r.countOf(dungeon::AnchorKind::Chest) == 1);
        CHECK(r.countOf(dungeon::AnchorKind::EnemySpawn) >= 3);
        for (const auto& anchor : r.anchors) {
            // Everything the bake places resolves in the palette.
            if (anchor.kind != dungeon::AnchorKind::PatrolPoint &&
                anchor.kind != dungeon::AnchorKind::Water &&
                anchor.kind != dungeon::AnchorKind::Piece) {
                CHECK(build.palette.at(anchor.slot).isValid());
            }
        }
        flooded += static_cast<u32>(r.countOf(dungeon::AnchorKind::Water));
        props += static_cast<u32>(r.countOf(dungeon::AnchorKind::Prop));
        for (const auto& water : r.anchorsOf(dungeon::AnchorKind::Water)) {
            CHECK(water.halfExtents.y > 0.5f);
            // No station stands in the water.
            for (const dungeon::Station& station : r.space.stations) {
                const bool inside =
                    std::abs(station.floor.x - water.position.x) <
                        water.halfExtents.x &&
                    std::abs(station.floor.z - water.position.z) <
                        water.halfExtents.z;
                if (inside) {
                    CHECK(station.floor.y >
                          water.position.y + water.halfExtents.y);
                }
            }
        }
    }
    CHECK(flooded >= 1);
    CHECK(props >= 4);
}

TEST_CASE("dungeon theme: every shipped theme bakes on the first layouts") {
    ShippedThemes shipped;
    REQUIRE(shipped.plugin.has_value());
    data::resolve({ &*shipped.plugin }, shipped.types, shipped.db);
    vector<core::Guid> wanted;
    data::forEach<data::DungeonSpawnForm>(
        shipped.db,
        [&](const data::DungeonSpawnForm& s) { wanted.push_back(s.form); });
    data::forEach<data::DungeonSetpieceFeatureForm>(
        shipped.db, [&](const data::DungeonSetpieceFeatureForm& f) {
            wanted.push_back(f.form);
        });
    for (const core::Guid& id : wanted) {
        if (!shipped.db.handleOf(id).isValid()) {
            auto stub = std::make_unique<data::StaticForm>();
            stub->id = id;
            shipped.db.add(std::move(stub), data::StaticForm::staticTypeInfo());
        }
    }
    vector<const data::DungeonThemeForm*> themes;
    data::forEach<data::DungeonThemeForm>(
        shipped.db,
        [&](const data::DungeonThemeForm& t) { themes.push_back(&t); });
    for (const data::DungeonThemeForm* theme : themes) {
        u32 layouts = 0;
        u32 ladders = 0;
        u32 pieces = 0;
        u32 torches = 0;
        f32 sight = 0.0f;
        for (u32 seed = 1; seed <= 4; ++seed) {
            DungeonThemeBuild build =
                buildDungeonTheme(shipped.db, *theme, seed);
            build.params.voxelSize = 1.8f;
            const dungeon::DungeonBakeResult r =
                dungeon::bakeDungeon(build.params);
            CAPTURE(theme->editorId);
            CAPTURE(seed);
            REQUIRE_FALSE(r.empty());
            layouts += r.metrics.layouts;
            ladders += static_cast<u32>(r.countOf(dungeon::AnchorKind::Ladder));
            pieces += static_cast<u32>(r.countOf(dungeon::AnchorKind::Piece));
            torches += static_cast<u32>(r.torches.size());
            sight += r.metrics.sightP90;
            CHECK(r.metrics.criticalPath >= 6);
            CHECK(r.built == theme->built);
            // A made piece is only ever placed by index.
            for (const auto& anchor : r.anchors) {
                if (anchor.kind == dungeon::AnchorKind::Ladder ||
                    anchor.kind == dungeon::AnchorKind::Piece) {
                    REQUIRE(anchor.piece >= 0);
                    CHECK(static_cast<size_t>(anchor.piece) < r.pieces.size());
                }
            }
        }
        MESSAGE(theme->editorId, ": ", layouts, " layouts for 4 dungeons, ",
                ladders, " ladders, ", pieces, " pieces stood, ", torches,
                " torches, sight p90 ", sight / 4.0f, " m");
        // Concretions, benches and shafts must not cost the layout its
        // first tries.
        CHECK(layouts <= 10);
        const bool mine = theme->editorId == "DungeonMine";
        const bool lit = mine || theme->editorId == "DungeonCrypt";
        CHECK(pieces >= 4); // every theme stands a kit
        CHECK((torches > 0) == lit);
        if (!mine) {
            CHECK(ladders == 0);
        }
    }
    CHECK(themes.size() == 5);
}

TEST_CASE("dungeon theme: the shipped themes people a map") {
    using render::terraingen::DungeonKind;
    using render::terraingen::DungeonSite;
    ShippedThemes shipped;
    REQUIRE(shipped.plugin.has_value());
    data::resolve({ &*shipped.plugin }, shipped.types, shipped.db);

    // The quotas are the themes': every kind has its theme.
    const auto params = dungeonSiteParams(shipped.db, 1250.0f);
    CHECK(params.snowLine == 1250.0f);
    CHECK(params.perMap[static_cast<size_t>(DungeonKind::Cave)] == 3);
    CHECK(params.perMap[static_cast<size_t>(DungeonKind::Mine)] == 2);
    CHECK(params.perMap[static_cast<size_t>(DungeonKind::IceCave)] == 2);
    CHECK(params.perMap[static_cast<size_t>(DungeonKind::Crypt)] == 3);
    CHECK(params.perMap[static_cast<size_t>(DungeonKind::Barrow)] == 2);

    vector<DungeonSite> sites;
    for (u32 i = 0; i < 5; ++i) {
        DungeonSite site;
        site.kind = static_cast<DungeonKind>(i);
        site.x = 100.0f * static_cast<f32>(i);
        site.seed = 1000u + i;
        sites.push_back(site);
    }
    sites.push_back(sites[0]);
    sites.back().seed = 2000u; // a second cave
    const core::Guid mapA { 1, 0xAAAA };
    const core::Guid mapB { 2, 0xAAAA };
    const MapDungeonPlan plan = planMapDungeons(shipped.db, mapA, "map_0_0", sites);
    REQUIRE(plan.dungeons.size() == sites.size());
    static constexpr const char* kThemes[] = { "DungeonCave", "DungeonMine",
                                               "DungeonIceCave", "DungeonCrypt",
                                               "DungeonBarrow" };
    for (size_t i = 0; i < 5; ++i) {
        const auto* theme =
            shipped.db.find<data::DungeonThemeForm>(plan.dungeons[i].theme);
        REQUIRE(theme != nullptr);
        CHECK(theme->editorId == kThemes[i]);
        CHECK(plan.dungeons[i].name == str { "map_0_0_" } + kThemes[i] + "_0");
        // Its doorway is the theme's.
        const DungeonThemeBuild build =
            buildDungeonTheme(shipped.db, *theme, plan.dungeons[i].site.seed);
        CHECK(build.entrance.arch == (theme->entrance == "stair"));
        CHECK(build.entrance.rock == (theme->entrance == "outcrop"));
        // And its door: bars for the crypt, a stone for the barrow, boards
        // for whoever dug.
        static constexpr dungeon::DoorStyle kDoors[] = {
            dungeon::DoorStyle::Planks, dungeon::DoorStyle::Planks,
            dungeon::DoorStyle::Planks, dungeon::DoorStyle::Grille,
            dungeon::DoorStyle::Slab };
        CHECK(build.entrance.door == kDoors[i]);
    }
    CHECK(plan.dungeons[5].name == "map_0_0_DungeonCave_1");
    // One identity each; the same map brings the same ones back, another
    // map other ones.
    for (size_t i = 0; i < plan.dungeons.size(); ++i) {
        for (size_t j = i + 1; j < plan.dungeons.size(); ++j) {
            CHECK(plan.dungeons[i].id != plan.dungeons[j].id);
        }
    }
    const MapDungeonPlan again = planMapDungeons(shipped.db, mapA, "map_0_0", sites);
    const MapDungeonPlan other = planMapDungeons(shipped.db, mapB, "map_1_0", sites);
    for (size_t i = 0; i < plan.dungeons.size(); ++i) {
        CHECK(again.dungeons[i].id == plan.dungeons[i].id);
        CHECK(other.dungeons[i].id != plan.dungeons[i].id);
    }

    // No theme asks for a map: no quota, no dungeon.
    data::FormDatabase empty;
    const auto none = dungeonSiteParams(empty, 1250.0f);
    for (const i32 quota : none.perMap) {
        CHECK(quota == 0);
    }
    CHECK(planMapDungeons(empty, mapA, "map_0_0", sites).dungeons.empty());
}

TEST_SUITE_END();
