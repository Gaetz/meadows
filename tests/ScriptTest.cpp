#include <doctest/doctest.h>

#include <memory>
#include <variant>
#include <vector>

#include "data/forms/FormDatabase.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Attributes.hpp"
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/event/EventBus.hpp"
#include "gameplay/stats/StatusBuildup.hpp"
#include "script/ScriptVars.hpp"
#include "script/Vm.hpp"

using core::Guid;
using namespace script;

TEST_CASE("script: ScriptVars read/write through self.x") {
    Vm vm;
    ScriptVars vars;
    ScriptContext ctx;
    ctx.scriptVars = &vars;

    CHECK(vm.run("self.counter = (self.counter or 0) + 1", ctx).ok);
    CHECK(vm.run("self.counter = (self.counter or 0) + 1", ctx).ok);
    REQUIRE(vars.vars.count("counter") == 1);
    CHECK(std::get<f32>(vars.vars.at("counter")) == 2.0f);

    CHECK(vm.run("self.name = 'hero'; self.alive = true", ctx).ok);
    CHECK(std::get<str>(vars.vars.at("name")) == "hero");
    CHECK(std::get<bool>(vars.vars.at("alive")) == true);
}

TEST_CASE("script: attributes are read-only from scripts (§2.9)") {
    Vm vm;
    gameplay::AttributeSet attributes;
    gameplay::AbilitySystem system;
    gameplay::initializeCurrent(system, attributes);
    ScriptVars vars;
    ScriptContext ctx;
    ctx.attributes = &attributes;
    ctx.abilitySystem = &system;
    ctx.scriptVars = &vars;

    CHECK(vm.run("self.saved = self.health", ctx).ok); // read an attribute
    CHECK(std::get<f32>(vars.vars.at("saved")) == 100.0f);

    const RunResult result = vm.run("self.health = 5", ctx); // write must fail
    CHECK_FALSE(result.ok);
    CHECK(gameplay::currentValueOf(system, gameplay::attr("health")) == 100.0f);
}

TEST_CASE("script: addTag / hasTag through self") {
    Vm vm;
    gameplay::AbilitySystem system;
    gameplay::GameplayTagRegistry tags;
    tags.registerTag("Status.Buffed");
    ScriptVars vars;
    ScriptContext ctx;
    ctx.abilitySystem = &system;
    ctx.tags = &tags;
    ctx.scriptVars = &vars;

    CHECK(vm.run("self:addTag('Status.Buffed'); "
                 "self.buffed = self:hasTag('Status.Buffed')",
                 ctx)
              .ok);
    CHECK(system.tags.has(*tags.find("Status.Buffed")));
    CHECK(std::get<bool>(vars.vars.at("buffed")) == true);
}

TEST_CASE("script: deterministic rng; sandbox removes os") {
    Vm vmA;
    vmA.seedRng(42);
    ScriptVars varsA;
    ScriptContext ctxA;
    ctxA.scriptVars = &varsA;
    vmA.run("self.r = rng()", ctxA);
    const f32 first = std::get<f32>(varsA.vars.at("r"));

    Vm vmB;
    vmB.seedRng(42);
    ScriptVars varsB;
    ScriptContext ctxB;
    ctxB.scriptVars = &varsB;
    vmB.run("self.r = rng()", ctxB);
    CHECK(std::get<f32>(varsB.vars.at("r")) == first); // same seed → same draw

    CHECK_FALSE(vmA.run("return os.time()").ok); // os was removed
}

TEST_CASE("script: evalPredicate evaluates a boolean expression with self") {
    Vm vm;
    gameplay::AttributeSet attributes;
    gameplay::AbilitySystem system;
    gameplay::initializeCurrent(system, attributes);
    ScriptContext ctx;
    ctx.attributes = &attributes;
    ctx.abilitySystem = &system;

    CHECK(vm.evalPredicate("self.health > 50", ctx));
    CHECK_FALSE(vm.evalPredicate("self.health < 50", ctx));
    CHECK_FALSE(vm.evalPredicate("this is not valid lua ((", ctx)); // error → false
}

TEST_CASE("script: a Lua handler subscribes to the event bus") {
    Vm vm;
    gameplay::EventBus bus;
    vm.bindEvents(bus);

    REQUIRE(vm.run("hits = 0\n"
                   "events.on('OnHit', function(e) hits = hits + e.value end)")
                .ok);

    bus.dispatch({ gameplay::eventKind("OnHit"), {}, {}, {}, 5.0f, "" });
    bus.dispatch({ gameplay::eventKind("OnHit"), {}, {}, {}, 3.0f, "" });
    bus.dispatch({ gameplay::eventKind("OnDeath"), {}, {}, {}, 99.0f, "" });

    const auto hits = vm.getNumber("hits");
    REQUIRE(hits.has_value());
    CHECK(*hits == 8.0); // 5 + 3; the OnDeath dispatch is ignored
}

TEST_CASE("script: a coroutine ability waits then applies an effect") {
    const Guid damageId =
        *Guid::fromString("d4000000-0000-4000-8000-000000000001");
    data::FormDatabase db;
    auto effect = std::make_unique<gameplay::EffectForm>();
    effect->id = damageId;
    effect->attribute = "damage";
    effect->op = "add";
    effect->magnitude = 30.0f;
    effect->duration = "instant";
    db.add(std::move(effect), gameplay::EffectForm::staticTypeInfo());

    gameplay::GameplayTagRegistry tags;
    gameplay::AttributeSet casterAttrs;
    gameplay::AbilitySystem casterSys;
    gameplay::initializeCurrent(casterSys, casterAttrs);
    gameplay::AttributeSet targetAttrs;
    gameplay::AbilitySystem targetSys;
    gameplay::initializeCurrent(targetSys, targetAttrs);

    Vm vm;
    ScriptContext caster;
    caster.attributes = &casterAttrs;
    caster.abilitySystem = &casterSys;
    caster.tags = &tags;
    caster.forms = &db;
    ScriptContext target;
    target.attributes = &targetAttrs;
    target.abilitySystem = &targetSys;
    target.tags = &tags;
    target.forms = &db;

    vm.startCoroutine(
        "wait(2.0)\n"
        "target:applyEffect('d4000000-0000-4000-8000-000000000001')",
        caster, target);
    CHECK(vm.pendingCoroutines() == 1);
    CHECK(gameplay::baseValueOf(targetAttrs, gameplay::attr("health")) == 100.0f);

    vm.tickCoroutines(1.0f);
    CHECK(vm.pendingCoroutines() == 1); // still waiting
    CHECK(gameplay::baseValueOf(targetAttrs, gameplay::attr("health")) == 100.0f);

    vm.tickCoroutines(1.5f); // 2.5s elapsed >= 2.0 → resume, apply, finish
    CHECK(vm.pendingCoroutines() == 0);
    CHECK(gameplay::baseValueOf(targetAttrs, gameplay::attr("health")) == 70.0f);
}

// --- Coroutine liveness ---------------------------------------------------------------

#include "engine/ecs/World.hpp"

namespace {

// World-backed fixture: the contexts carry their entity handle so the Vm
// re-resolves component pointers on every resume.
struct CoroWorldFixture {
    ecs::World world;
    gameplay::GameplayTagRegistry tags;
    data::FormDatabase db;

    CoroWorldFixture() {
        gameplay::registerGameplayComponents(world);
    }

    ecs::Entity makeActor() {
        ecs::Entity e = world.create();
        e.set<gameplay::AttributeSet>({});
        e.set<gameplay::AbilitySystem>({});
        auto& sys = e.get_mut<gameplay::AbilitySystem>();
        gameplay::initializeCurrent(sys, e.get<gameplay::AttributeSet>());
        return e;
    }

    script::ScriptContext contextFor(ecs::Entity e) {
        script::ScriptContext ctx;
        ctx.attributes = &e.get_mut<gameplay::AttributeSet>();
        ctx.abilitySystem = &e.get_mut<gameplay::AbilitySystem>();
        ctx.tags = &tags;
        ctx.forms = &db;
        ctx.entity = e;
        return ctx;
    }
};

} // namespace

TEST_CASE("script: chained waits keep their cadence (residual carried)") {
    CoroWorldFixture f;
    ecs::Entity actor = f.makeActor();

    Vm vm;
    // Ten chained 0.05 s waits under a 0.03 s tick. Without the residual
    // carry each wait rounds up to the tick grid (2 ticks = 0.06 s) and
    // the chain needs 20 ticks; with it, ~17 ticks (0.5 s + slack).
    vm.startCoroutine("for i = 1, 10 do wait(0.05) steps = i end",
                      f.contextFor(actor), script::ScriptContext {});
    u32 ticks = 0;
    while (vm.pendingCoroutines() > 0 && ticks < 40) {
        vm.tickCoroutines(0.03f);
        ++ticks;
    }
    REQUIRE(vm.getNumber("steps").has_value());
    CHECK(*vm.getNumber("steps") == 10.0);
    CHECK(ticks <= 18); // 0.5 s / 0.03 rounded up, +1 slack — not 20
}

TEST_CASE("script: a coroutine is abandoned when its entity dies mid-wait") {
    CoroWorldFixture f;
    ecs::Entity actor = f.makeActor();

    Vm vm;
    vm.run("resumed = 0");
    vm.startCoroutine("wait(1.0)\nresumed = 1", f.contextFor(actor),
                      script::ScriptContext {});
    REQUIRE(vm.pendingCoroutines() == 1);

    actor.destruct(); // cell unload / death while the script sleeps

    vm.tickCoroutines(2.0f); // would resume — must abandon instead
    CHECK(vm.pendingCoroutines() == 0);
    CHECK(*vm.getNumber("resumed") == 0.0); // never resumed over freed parts
}

TEST_CASE("script: a resume survives an archetype move (pointers re-resolved)") {
    CoroWorldFixture f;
    ecs::Entity actor = f.makeActor();

    Vm vm;
    vm.startCoroutine("wait(1.0)\nhealthAfter = self.health",
                      f.contextFor(actor), script::ScriptContext {});
    REQUIRE(vm.pendingCoroutines() == 1);

    // Any component add moves the entity to another archetype: every
    // component pointer captured at start is now dangling.
    struct Marker {};
    actor.add<Marker>();
    actor.get_mut<gameplay::AttributeSet>().health = 42.0f;
    // self.health reads the CURRENT overlay — refresh it on the moved parts.
    gameplay::recomputeCurrent(actor.get<gameplay::AttributeSet>(),
                               actor.get_mut<gameplay::AbilitySystem>());

    vm.tickCoroutines(2.0f);
    CHECK(vm.pendingCoroutines() == 0);
    REQUIRE(vm.getNumber("healthAfter").has_value());
    CHECK(*vm.getNumber("healthAfter") == 42.0); // read the MOVED component
}

TEST_CASE("script: applyEffect routes a buildup effect into the entity's gauges") {
    CoroWorldFixture f;
    const Guid poisonId =
        *Guid::fromString("d4000000-0000-4000-8000-000000000002");
    auto effect = std::make_unique<gameplay::EffectForm>();
    effect->id = poisonId;
    effect->buildupType = "poison";
    effect->magnitude = 40.0f;
    f.db.add(std::move(effect), gameplay::EffectForm::staticTypeInfo());

    ecs::Entity actor = f.makeActor();
    script::ScriptContext ctx = f.contextFor(actor);
    // Gauges attached after the context was built: the resume re-resolves.
    actor.set<gameplay::StatusBuildup>({});

    Vm vm;
    vm.startCoroutine(
        "wait(0.5)\n"
        "self:applyEffect('d4000000-0000-4000-8000-000000000002')",
        ctx, script::ScriptContext {});
    vm.tickCoroutines(1.0f);
    CHECK(vm.pendingCoroutines() == 0);
    CHECK(actor.get<gameplay::StatusBuildup>().poison == doctest::Approx(40.0f));
}

TEST_CASE("script: a coroutine erroring on resume is dropped, not retried") {
    Vm vm;
    script::ScriptContext none;
    vm.startCoroutine("wait(0.5)\nerror('boom')", none, none);
    REQUIRE(vm.pendingCoroutines() == 1);
    vm.tickCoroutines(1.0f); // resume raises — logged and dropped
    CHECK(vm.pendingCoroutines() == 0);
}

// --- World actions (chantier ESPRITS): the ability -> world seam ---------

namespace {

struct SpawnCall {
    std::string kind;
    f32 x, z, rate, radius, seconds;
};

} // namespace

TEST_CASE("script: spirit.spawn from a coroutine reaches the bound callback") {
    Vm vm;
    std::vector<SpawnCall> calls;
    vm.bindWorldActions(Vm::WorldActions {
        [] { return std::optional<Vec3> { Vec3 { 10.0f, 2.0f, -5.0f } }; },
        [&](const std::string& kind, f32 x, f32 z, f32 rate, f32 radius,
            f32 seconds) {
            calls.push_back({ kind, x, z, rate, radius, seconds });
        },
        nullptr,
    });
    ScriptContext ctx;
    vm.startCoroutine(
        "local p = aim()\n"
        "if p then spirit.spawn('Water', p.x, p.z, 3.0, 4.0, 10.0) end",
        ctx, ctx);
    // The body runs to its first wait (none here) at start.
    CHECK(vm.pendingCoroutines() == 0);
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].kind == "Water");
    CHECK(calls[0].x == 10.0f);
    CHECK(calls[0].z == -5.0f);
    CHECK(calls[0].rate == 3.0f);
    CHECK(calls[0].radius == 4.0f);
    CHECK(calls[0].seconds == 10.0f);
}

TEST_CASE("script: aim() is nil without a ground hit, so the script spawns nothing") {
    Vm vm;
    int spawns = 0;
    vm.bindWorldActions(Vm::WorldActions {
        [] { return std::optional<Vec3> {}; },
        [&](const std::string&, f32, f32, f32, f32, f32) { ++spawns; },
        nullptr,
    });
    ScriptContext ctx;
    const RunResult r = vm.run(
        "local p = aim()\n"
        "if p then spirit.spawn('Water', p.x, p.z, 3, 4, 10) end\n"
        "aimed = p and 1 or 0",
        ctx);
    CHECK(r.ok);
    CHECK(spawns == 0);
    CHECK(vm.getNumber("aimed") == 0.0);
    // push_terrain without an earth handler is a logged no-op, not an error.
    CHECK(vm.run("spirit.push_terrain(0, 0, 4, 1, 'raise')", ctx).ok);
}

TEST_CASE("script: wait(1) then spawn resumes on the tick") {
    Vm vm;
    int spawns = 0;
    vm.bindWorldActions(Vm::WorldActions {
        [] { return std::optional<Vec3> { Vec3 { 0.0f } }; },
        [&](const std::string&, f32, f32, f32, f32, f32) { ++spawns; },
        nullptr,
    });
    ScriptContext ctx;
    vm.startCoroutine(
        "local p = aim()\n"
        "spirit.spawn('Water', p.x, p.z, 3, 2, 1)\n"
        "wait(1.0)\n"
        "spirit.spawn('Water', p.x + 2, p.z, 3, 2, 1)",
        ctx, ctx);
    CHECK(spawns == 1); // the first jet at start
    CHECK(vm.pendingCoroutines() == 1);
    vm.tickCoroutines(0.5f);
    CHECK(spawns == 1);
    vm.tickCoroutines(0.6f);
    CHECK(spawns == 2); // the second jet after the wait
    CHECK(vm.pendingCoroutines() == 0);
}

TEST_CASE("script: spirit.jet reaches the jet callback with its launch speed") {
    Vm vm;
    std::string kind;
    f32 speed = 0.0f, rate = 0.0f, radius = 0.0f, seconds = 0.0f;
    Vm::WorldActions actions;
    actions.spawnJet = [&](const std::string& k, f32 sp, f32 r, f32 rad,
                           f32 s) {
        kind = k;
        speed = sp;
        rate = r;
        radius = rad;
        seconds = s;
    };
    vm.bindWorldActions(actions);
    ScriptContext ctx;
    CHECK(vm.run("spirit.jet('Water', 14.0, 2.0, 2.0, 3.0)", ctx).ok);
    CHECK(kind == "Water");
    CHECK(speed == 14.0f);
    CHECK(rate == 2.0f);
    CHECK(radius == 2.0f);
    CHECK(seconds == 3.0f);
    // Unbound = a silent no-op, never an error.
    Vm bare;
    bare.bindWorldActions(Vm::WorldActions {});
    CHECK(bare.run("spirit.jet('Water', 1, 1, 1, 1)", ctx).ok);
}

TEST_CASE("script: the first self.x write attaches ScriptVars to a live "
          "entity (§2.8) and keeps the moved pointers valid") {
    CoroWorldFixture f;
    ecs::Entity actor = f.makeActor();
    REQUIRE_FALSE(actor.has<script::ScriptVars>());

    Vm vm;
    script::ScriptContext ctx = f.contextFor(actor);
    // The write adds a component (archetype move); the read right after
    // goes through the re-resolved attribute pointer.
    const auto result =
        vm.run("self.visits = 2\nhealthAfter = self.health", ctx);
    REQUIRE(result.ok);
    REQUIRE(actor.has<script::ScriptVars>());
    const auto& vars = actor.get<script::ScriptVars>().vars;
    REQUIRE(vars.contains("visits"));
    CHECK(std::get<f32>(vars.at("visits")) == doctest::Approx(2.0f));
    CHECK(ctx.scriptVars == &actor.get_mut<script::ScriptVars>());
    REQUIRE(vm.getNumber("healthAfter").has_value());
    CHECK(*vm.getNumber("healthAfter") ==
          doctest::Approx(gameplay::currentValueOf(
              actor.get<gameplay::AbilitySystem>(), gameplay::attr("health"))));

    // A detached context (no entity handle, tests / immediate use) still
    // drops the write silently instead of attaching to nothing.
    script::ScriptContext detached;
    CHECK(vm.run("self.visits = 5", detached).ok);
}
