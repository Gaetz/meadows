#include <doctest/doctest.h>

#include <variant>

#include "data/forms/CoreForms.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/ecs/World.hpp"
#include "game/SaveGame.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/actors/ActorKit.hpp"
#include "gameplay/actors/ActorState.hpp"
#include "gameplay/actors/ScriptVars.hpp"
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/save/SaveState.hpp"
#include "gameplay/stats/Skills.hpp"
#include "world/scene/Components.hpp"
#include "world/scene/Spawner.hpp"
#include "world/streaming/CellLoader.hpp"
#include "world/worldspace/FormCategory.hpp"
#include "world/worldspace/WorldForms.hpp"
#include "world/worldspace/WorldModel.hpp"

// The pending in-memory layer — a looted/battered cell
// remembers its state across unload/reload, without any disk.

using core::Guid;

namespace {

const Guid kCell = *Guid::fromString("22220000-0000-4000-8000-000000000000");
const Guid kItemRef =
    *Guid::fromString("44440000-0000-4000-8000-000000000001");
const Guid kActorRef =
    *Guid::fromString("44440000-0000-4000-8000-000000000002");
const Guid kSword =
    *Guid::fromString("3d8b1f6a-92c4-4e07-b8d9-1a5c7e30f482");

constexpr const char* kBase = R"toml(
[plugin]
id = "11111111-1111-4111-8111-111111111111"
name = "base"

[[records]]
form = "11110000-0000-4000-8000-000000000001"
type = "WorldspaceForm"
new = true
[records.fields]
editorId = "Overworld"

[[records]]
form = "22220000-0000-4000-8000-000000000000"
type = "CellForm"
new = true
[records.fields]
worldspace = "11110000-0000-4000-8000-000000000001"

[[records]]
form = "3d8b1f6a-92c4-4e07-b8d9-1a5c7e30f482"
type = "WeaponForm"
new = true
[records.fields]
editorId = "IronSword"

[[records]]
form = "44440000-0000-4000-8000-000000000001"
type = "ReferenceForm"
new = true
[records.fields]
baseForm = "3d8b1f6a-92c4-4e07-b8d9-1a5c7e30f482"
cell = "22220000-0000-4000-8000-000000000000"
position = [-2.0, 1.0, 0.0]

[[records]]
form = "44440000-0000-4000-8000-000000000002"
type = "ReferenceForm"
new = true
[records.fields]
baseForm = "3d8b1f6a-92c4-4e07-b8d9-1a5c7e30f482"
cell = "22220000-0000-4000-8000-000000000000"
position = [3.0, 0.0, 3.0]
)toml";

ecs::Entity findByRef(ecs::World& world, const Guid& refGuid) {
    ecs::Entity found {};
    world.handle().query<const world::RefId>().each(
        [&](flecs::entity e, const world::RefId& ref) {
            if (ref.referenceId == refGuid) {
                found = ecs::Entity { e };
            }
        });
    return found;
}

} // namespace

TEST_CASE("cell delta: loot + damage survive unload/reload without disk") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    world::registerWorldFormTypes(types);
    gameplay::registerSaveFormTypes(types);
    const auto plugin = data::parsePluginToml(kBase, types, "base");
    REQUIRE(plugin.has_value());
    data::FormDatabase db;
    data::resolve({ &*plugin }, types, db);

    ecs::World world;
    world::registerSceneComponents(world);
    gameplay::registerGameplayComponents(world);
    world::FormCategoryRegistry categories;
    world::registerCoreCategories(categories);
    world::Spawner spawner;
    world::registerCoreSpawners(spawner);
    const world::WorldModel model = world::WorldModel::build(db);
    world::CellLoader loader { world, db, model, spawner, categories };

    gameplay::GameplayTagRegistry tags;
    tags.registerTag("State.Dead");
    game::PendingSaveLayer pending;
    loader.beforeUnload = [&](data::FormHandle, ecs::Entity cellEntity) {
        pending.captureCell(world, db, cellEntity, tags);
    };
    loader.spawnFilter = [&](const Guid& referenceId) {
        return pending.isEnabled(referenceId);
    };

    // First visit: both references spawn.
    loader.loadCell(db.handleOf(kCell));
    REQUIRE(findByRef(world, kItemRef).is_alive());
    ecs::Entity actor = findByRef(world, kActorRef);
    REQUIRE(actor.is_alive());

    // The "actor" gets a stat sheet and takes a beating; the item is
    // picked up (destroyed + pending-disabled, the scene's pickup path).
    gameplay::AttributeSet vitals;
    vitals.health = 21.0f;
    actor.set<gameplay::AttributeSet>(vitals);
    actor.set<gameplay::AbilitySystem>({});
    gameplay::Inventory pockets;
    gameplay::addItem(pockets, kSword, 2);
    actor.set<gameplay::Inventory>(pockets);
    pending.disableReference(kItemRef, db, findByRef(world, kItemRef));
    findByRef(world, kItemRef).destruct();

    // Leave, come back.
    loader.unloadCell(db.handleOf(kCell));
    CHECK_FALSE(findByRef(world, kActorRef).is_alive());
    CHECK(pending.trackedCount() == 2);
    loader.loadCell(db.handleOf(kCell));

    // The item stayed looted; the actor's state re-applies.
    CHECK_FALSE(findByRef(world, kItemRef).is_alive());
    ecs::Entity reloaded = findByRef(world, kActorRef);
    REQUIRE(reloaded.is_alive());
    REQUIRE(pending.hasActorState(kActorRef));
    reloaded.set<gameplay::AttributeSet>({});
    reloaded.set<gameplay::AbilitySystem>({});
    reloaded.set<gameplay::Inventory>({});
    gameplay::applySavedState(reloaded, pending.actorState(kActorRef), tags);
    CHECK(reloaded.get<gameplay::AttributeSet>().health ==
          doctest::Approx(21.0f));
    CHECK(gameplay::itemCount(reloaded.get<gameplay::Inventory>(), kSword) ==
          2);

    // The flush is the disk save's input: deterministic, field-level.
    const auto records = pending.flush();
    CHECK(records.size() >= 2); // enabled=false patch + actor children
    bool sawDisable = false;
    const u32 enabledId =
        world::ReferenceForm::staticTypeInfo().findField("enabled")->id;
    for (const auto& record : records) {
        if (record.formId == kItemRef) {
            sawDisable = record.fields.contains(enabledId);
        }
    }
    CHECK(sawDisable);
}

namespace {

const Guid kActorCell =
    *Guid::fromString("22220000-0000-4000-8000-0000000000a0");
const Guid kActorForm =
    *Guid::fromString("55550000-0000-4000-8000-0000000000a1");
const Guid kMovedActorRef =
    *Guid::fromString("55550000-0000-4000-8000-0000000000a2");

constexpr const char* kActorPlugin = R"toml(
[plugin]
id = "11111111-1111-4111-8111-1111111111a0"
name = "base"

[[records]]
form = "11110000-0000-4000-8000-0000000000a0"
type = "WorldspaceForm"
new = true
[records.fields]
editorId = "Overworld"

[[records]]
form = "22220000-0000-4000-8000-0000000000a0"
type = "CellForm"
new = true
[records.fields]
worldspace = "11110000-0000-4000-8000-0000000000a0"

[[records]]
form = "55550000-0000-4000-8000-0000000000a1"
type = "ActorForm"
new = true
[records.fields]
editorId = "Guard"
maxHealth = 45.0

[[records]]
form = "55550000-0000-4000-8000-0000000000a2"
type = "ReferenceForm"
new = true
[records.fields]
baseForm = "55550000-0000-4000-8000-0000000000a1"
cell = "22220000-0000-4000-8000-0000000000a0"
position = [3.0, 0.0, 3.0]
)toml";

} // namespace

TEST_CASE("cell delta: a moved actor reloads where it moved, not at its spawn") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    world::registerWorldFormTypes(types);
    gameplay::registerSaveFormTypes(types);
    const auto plugin = data::parsePluginToml(kActorPlugin, types, "base");
    REQUIRE(plugin.has_value());
    data::FormDatabase db;
    data::resolve({ &*plugin }, types, db);

    ecs::World world;
    world::registerSceneComponents(world);
    gameplay::registerGameplayComponents(world);
    world::FormCategoryRegistry categories;
    world::registerCoreCategories(categories);
    world::Spawner spawner;
    world::registerCoreSpawners(spawner);
    const world::WorldModel model = world::WorldModel::build(db);
    world::CellLoader loader { world, db, model, spawner, categories };

    gameplay::GameplayTagRegistry tags;
    tags.registerTag("State.Dead");
    game::PendingSaveLayer pending;
    loader.beforeUnload = [&](data::FormHandle, ecs::Entity cellEntity) {
        pending.captureCell(world, db, cellEntity, tags);
    };
    loader.spawnFilter = [&](const Guid& referenceId) {
        return pending.isEnabled(referenceId);
    };

    loader.loadCell(db.handleOf(kActorCell));
    ecs::Entity actor = findByRef(world, kMovedActorRef);
    REQUIRE(actor.is_alive());
    REQUIRE(actor.has<world::ActorMarker>()); // spawnActor marks actors

    // It walks off its authored spot (combat chase / a wander) and is left
    // there (dead or alive — position capture is actors-only either way).
    const Vec3 movedTo { 41.0f, 0.5f, 58.0f };
    actor.get_mut<world::Transform>().position = movedTo;

    loader.unloadCell(db.handleOf(kActorCell)); // captures the moved position
    loader.loadCell(db.handleOf(kActorCell));

    ecs::Entity reloaded = findByRef(world, kMovedActorRef);
    REQUIRE(reloaded.is_alive());
    // The cell loader respawns it at the AUTHORED spot...
    CHECK(reloaded.get<world::Transform>().position.x == doctest::Approx(3.0f));

    // ...until the pending reference override re-homes it (finalizeActorSpawn).
    pending.applyReferenceOverrides(reloaded, kMovedActorRef);
    CHECK(reloaded.get<world::Transform>().position.x ==
          doctest::Approx(movedTo.x));
    CHECK(reloaded.get<world::Transform>().position.z ==
          doctest::Approx(movedTo.z));
}

TEST_CASE("cell delta: a scale change survives the unload/reload (audit U5-5)") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    world::registerWorldFormTypes(types);
    gameplay::registerSaveFormTypes(types);
    const auto plugin = data::parsePluginToml(kActorPlugin, types, "base");
    REQUIRE(plugin.has_value());
    data::FormDatabase db;
    data::resolve({ &*plugin }, types, db);

    ecs::World world;
    world::registerSceneComponents(world);
    gameplay::registerGameplayComponents(world);
    world::FormCategoryRegistry categories;
    world::registerCoreCategories(categories);
    world::Spawner spawner;
    world::registerCoreSpawners(spawner);
    const world::WorldModel model = world::WorldModel::build(db);
    world::CellLoader loader { world, db, model, spawner, categories };

    gameplay::GameplayTagRegistry tags;
    game::PendingSaveLayer pending;
    loader.beforeUnload = [&](data::FormHandle, ecs::Entity cellEntity) {
        pending.captureCell(world, db, cellEntity, tags);
    };

    loader.loadCell(db.handleOf(kActorCell));
    ecs::Entity actor = findByRef(world, kMovedActorRef);
    REQUIRE(actor.is_alive());

    // A script/console shrinks it (setscale). The patch path used to drop
    // scale entirely — only the prefab materialize path carried it.
    actor.get_mut<world::Transform>().scale = Vec3 { 0.5f, 0.5f, 0.5f };

    loader.unloadCell(db.handleOf(kActorCell));
    loader.loadCell(db.handleOf(kActorCell));

    ecs::Entity reloaded = findByRef(world, kMovedActorRef);
    REQUIRE(reloaded.is_alive());
    CHECK(reloaded.get<world::Transform>().scale.x == doctest::Approx(1.0f));
    pending.applyReferenceOverrides(reloaded, kMovedActorRef);
    CHECK(reloaded.get<world::Transform>().scale.x == doctest::Approx(0.5f));
    CHECK(reloaded.get<world::Transform>().scale.y == doctest::Approx(0.5f));
}

TEST_CASE("cell delta: skills, bounty slices and script vars survive an "
          "in-session unload/reload") {
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    world::registerWorldFormTypes(types);
    gameplay::registerSaveFormTypes(types);
    const auto plugin = data::parsePluginToml(kBase, types, "base");
    REQUIRE(plugin.has_value());
    data::FormDatabase db;
    data::resolve({ &*plugin }, types, db);

    ecs::World world;
    world::registerSceneComponents(world);
    gameplay::registerGameplayComponents(world);
    world::FormCategoryRegistry categories;
    world::registerCoreCategories(categories);
    world::Spawner spawner;
    world::registerCoreSpawners(spawner);
    const world::WorldModel model = world::WorldModel::build(db);
    world::CellLoader loader { world, db, model, spawner, categories };

    gameplay::GameplayTagRegistry tags;
    tags.registerTag("State.Dead");
    const gameplay::GameplayTag bandits = tags.registerTag("Faction.Bandits");
    game::PendingSaveLayer pending;
    loader.beforeUnload = [&](data::FormHandle, ecs::Entity cellEntity) {
        pending.captureCell(world, db, cellEntity, tags);
    };

    loader.loadCell(db.handleOf(kCell));
    ecs::Entity actor = findByRef(world, kActorRef);
    REQUIRE(actor.is_alive());
    gameplay::attachActorKit(world, actor);
    actor.get_mut<gameplay::SkillProgress>().skills[kSword] = { 12.5f, 1 };
    auto& bounty = actor.get_mut<gameplay::Bounty>();
    bounty.bounty = 40.0f;
    bounty.perFaction.push_back({ bandits, 40.0f });
    gameplay::ScriptVars vars;
    vars.vars["visits"] = reflect::Value { 3.0f };
    vars.vars["greeted"] = reflect::Value { true };
    actor.set<gameplay::ScriptVars>(vars);

    // Leave, come back: the SAME rows captureActor writes must reach the
    // respawned entity through the pending layer, not only through a
    // resolved save plugin.
    loader.unloadCell(db.handleOf(kCell));
    loader.loadCell(db.handleOf(kCell));
    ecs::Entity reloaded = findByRef(world, kActorRef);
    REQUIRE(reloaded.is_alive());
    REQUIRE(pending.hasActorState(kActorRef));
    gameplay::attachActorKit(world, reloaded);
    gameplay::applySavedState(reloaded, pending.actorState(kActorRef), tags);

    const auto& skills = reloaded.get<gameplay::SkillProgress>().skills;
    REQUIRE(skills.contains(kSword));
    CHECK(skills.at(kSword).xp == doctest::Approx(12.5f));
    CHECK(skills.at(kSword).granted == 1);
    const auto& slices = reloaded.get<gameplay::Bounty>().perFaction;
    REQUIRE(slices.size() == 1);
    CHECK(slices[0].faction == bandits);
    CHECK(slices[0].amount == doctest::Approx(40.0f));
    REQUIRE(reloaded.has<gameplay::ScriptVars>());
    const auto& restored = reloaded.get<gameplay::ScriptVars>().vars;
    REQUIRE(restored.size() == 2);
    CHECK(std::get<f32>(restored.at("visits")) == doctest::Approx(3.0f));
    CHECK(std::get<bool>(restored.at("greeted")) == true);
}

namespace {

data::Record referencePatch(const Guid& id, const char* field,
                            const reflect::Value& value) {
    data::Record record;
    record.formId = id;
    record.typeId = world::ReferenceForm::staticTypeInfo().id;
    record.fields.emplace(core::fnv1a(field), value);
    return record;
}

data::Record bagRow(const Guid& actor, i32 count) {
    gameplay::SavedItemForm row;
    row.parent = actor;
    row.item = kSword;
    row.count = count;
    return gameplay::createRecord(row, Guid::combine(actor, kSword));
}

const data::Record* recordOf(const vector<data::Record>& records,
                             const Guid& id) {
    for (const data::Record& record : records) {
        if (record.formId == id) {
            return &record;
        }
    }
    return nullptr;
}

template <typename T>
T fieldOf(const data::Record& record, const char* name) {
    return std::get<T>(record.fields.at(core::fnv1a(name)));
}

} // namespace

TEST_CASE("a save made after a load keeps what the loaded one said of the "
          "places not seen since") {
    const Guid chest = Guid::combine(kItemRef, kSword); // nobody goes there
    data::Plugin first;
    first.records.push_back(referencePatch(kItemRef, "enabled", false));
    first.records.push_back(referencePatch(chest, "scale", 2.0f));
    first.records.push_back(bagRow(chest, 3));
    first.records.push_back(
        referencePatch(kActorRef, "position", Vec3 { 1.0f, 2.0f, 3.0f }));
    first.records.push_back(bagRow(kActorRef, 5));
    gameplay::WorldStateForm clock; // the scene's: written afresh each time
    clock.gameSeconds = 7.0;
    first.records.push_back(gameplay::createRecord(
        clock, Guid::combine(kItemRef, kActorRef)));

    game::PendingSaveLayer pending;
    pending.restartFrom(first);
    // The resolve has played them: the layer itself vetoes nothing.
    CHECK(pending.isEnabled(kItemRef));
    CHECK_FALSE(pending.hasActorState(kActorRef));
    CHECK(pending.trackedCount() == 0);

    // Nothing visited: the same records, the clock aside, twice over.
    const vector<data::Record> untouched = pending.flush();
    CHECK(untouched.size() == 5);
    CHECK_FALSE(fieldOf<bool>(*recordOf(untouched, kItemRef), "enabled"));
    CHECK(fieldOf<i32>(*recordOf(untouched, Guid::combine(chest, kSword)),
                       "count") == 3);
    data::Plugin second;
    second.records = untouched;
    pending.restartFrom(second);
    CHECK(pending.flush().size() == 5);

    // A session patch goes over the loaded one, field by field.
    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    world::registerWorldFormTypes(types);
    gameplay::registerSaveFormTypes(types);
    const auto base = data::parsePluginToml(kBase, types, "base");
    REQUIRE(base.has_value());
    data::FormDatabase db;
    data::resolve({ &*base, &second }, types, db);
    pending.disableReference(kActorRef, db);
    const vector<data::Record> after = pending.flush();
    const data::Record* actor = recordOf(after, kActorRef);
    REQUIRE(actor != nullptr);
    CHECK_FALSE(fieldOf<bool>(*actor, "enabled"));
    CHECK(fieldOf<Vec3>(*actor, "position") == Vec3 { 1.0f, 2.0f, 3.0f });
    CHECK(after.size() == 5);

    // Another game forgets it all.
    pending.clear();
    CHECK(pending.flush().empty());
}

TEST_CASE("a child a save created stays created in the next one") {
    // A prefab's child, a grave: no plugin makes them, the save does.
    world::ReferenceForm grave;
    grave.id = Guid::combine(kItemRef, kActorRef);
    grave.baseForm = kSword;
    grave.position = { 4.0f, 0.0f, 4.0f };
    data::Plugin first;
    first.records.push_back(gameplay::createRecord(grave, grave.id));
    game::PendingSaveLayer pending;
    pending.restartFrom(first);

    data::FormTypeRegistry types;
    data::registerCoreFormTypes(types);
    world::registerWorldFormTypes(types);
    data::FormDatabase db;
    data::resolve({ &first }, types, db);
    pending.disableReference(grave.id, db);
    const vector<data::Record> records = pending.flush();
    REQUIRE(records.size() == 1);
    CHECK(records[0].creates);
    CHECK(fieldOf<Guid>(records[0], "baseForm") == kSword);
    CHECK_FALSE(fieldOf<bool>(records[0], "enabled"));
}
