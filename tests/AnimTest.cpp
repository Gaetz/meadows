#include <doctest/doctest.h>

#include <glm/gtc/constants.hpp>

#include "data/forms/AnimForms.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "data/plugins/EditSession.hpp"
#include "data/plugins/PluginLoader.hpp"
#include "data/plugins/Resolver.hpp"
#include "engine/anim/Anim.hpp"
#include "engine/anim/FootPlant.hpp"
#include "engine/anim/Inertialize.hpp"
#include "engine/anim/Retarget.hpp"
#include "engine/anim/TwoBoneIk.hpp"
#include "engine/core/Hash.hpp"
#include "gameplay/condition/Condition.hpp"
#include "world/scene/AnimBridge.hpp"

// The anim runtime is pure and deterministic — synthetic skeleton +
// clip, sampled, blended, driven through the graph, all headless.

namespace {

anim::Skeleton twoBoneSkeleton() {
    anim::Skeleton skeleton;
    skeleton.joints.resize(2);
    skeleton.joints[0].name = "root";
    skeleton.joints[0].parent = -1;
    skeleton.joints[1].name = "arm";
    skeleton.joints[1].parent = 0;
    skeleton.joints[1].bindPosition = { 0.0f, 1.0f, 0.0f };
    return skeleton;
}

// 1-second clip rotating "arm" 0 -> 90° around Z.
anim::AnimClip armSwingClip() {
    anim::AnimClip clip;
    clip.name = "swing";
    clip.duration = 1.0f;
    clip.tracks.resize(2);
    clip.tracks[1].rotationTimes = { 0.0f, 1.0f };
    clip.tracks[1].rotations = {
        Quat { 1.0f, 0.0f, 0.0f, 0.0f },
        glm::angleAxis(glm::half_pi<f32>(), Vec3 { 0.0f, 0.0f, 1.0f }),
    };
    return clip;
}

} // namespace

TEST_CASE("clip sampling interpolates keys deterministically") {
    const anim::Skeleton skeleton = twoBoneSkeleton();
    const anim::AnimClip clip = armSwingClip();

    anim::Pose pose;
    anim::bindPose(skeleton, pose);
    anim::samplePose(clip, 0.5f, pose);
    // Halfway: 45° around Z.
    const f32 angle = glm::angle(pose[1].rotation);
    CHECK(angle == doctest::Approx(glm::quarter_pi<f32>()).epsilon(0.01));
    // Untouched channels keep the bind values.
    CHECK(pose[1].position.y == doctest::Approx(1.0f));

    // Same time, same result (pure function).
    anim::Pose again;
    anim::bindPose(skeleton, again);
    anim::samplePose(clip, 0.5f, again);
    CHECK(again[1].rotation.z == doctest::Approx(pose[1].rotation.z));
}

TEST_CASE("a clip slice plays that stretch of the source; start == end holds one frame") {
    const anim::Skeleton skeleton = twoBoneSkeleton();
    const anim::AnimClip clip = armSwingClip();
    const auto angleAt = [&](const anim::AnimClip& c, f32 t) {
        anim::Pose pose;
        anim::bindPose(skeleton, pose);
        anim::samplePose(c, t, pose);
        return glm::angle(pose[1].rotation);
    };

    const anim::AnimClip slice = anim::sliceClip(clip, 0.25f, 0.75f);
    CHECK(slice.duration == doctest::Approx(0.5f));
    CHECK(angleAt(slice, 0.0f) == doctest::Approx(angleAt(clip, 0.25f)));
    CHECK(angleAt(slice, 0.25f) == doctest::Approx(angleAt(clip, 0.5f)));
    CHECK(angleAt(slice, 0.5f) == doctest::Approx(angleAt(clip, 0.75f)));

    const anim::AnimClip frame = anim::sliceClip(clip, 0.5f, 0.5f);
    CHECK(frame.duration == 0.0f);
    CHECK(angleAt(frame, 0.0f) == doctest::Approx(angleAt(clip, 0.5f)));
    CHECK(angleAt(frame, 3.0f) == doctest::Approx(angleAt(clip, 0.5f)));

    // end < 0 = to the clip's end; bounds clamp to the clip.
    const anim::AnimClip tail = anim::sliceClip(clip, 0.6f, -1.0f);
    CHECK(tail.duration == doctest::Approx(0.4f));
    CHECK(anim::sliceClip(clip, 0.5f, 9.0f).duration == doctest::Approx(0.5f));
}

TEST_CASE("model matrices chain parents; skin matrices invert the bind") {
    const anim::Skeleton skeleton = twoBoneSkeleton();
    anim::Pose pose;
    anim::bindPose(skeleton, pose);
    pose[0].position = { 2.0f, 0.0f, 0.0f };

    vector<Mat4> model;
    anim::modelMatrices(skeleton, pose, model);
    // Child = parent translation + its own bind offset.
    CHECK(model[1][3][0] == doctest::Approx(2.0f));
    CHECK(model[1][3][1] == doctest::Approx(1.0f));
}

TEST_CASE("loop wrap fires the wrapped sliver's events the same frame") {
    // An event EARLY in a looping clip (0.02 s) must fire during the
    // frame whose tick jumps past the wrap (0.98 -> 1.03 == 0.03), not
    // one whole loop later.
    anim::GraphDesc desc;
    desc.clips.push_back(armSwingClip()); // duration 1.0
    desc.clipEvents.push_back({ { 0.02f, "Sliver" }, { 0.99f, "Tail" } });
    desc.states.push_back({ 0, 1.0f, true, 0.0f });
    anim::GraphInstance instance { desc };
    u32 sliver = 0;
    u32 tail = 0;
    instance.setEventSink([&](std::string_view name) {
        if (name == "Sliver") { ++sliver; }
        if (name == "Tail") { ++tail; }
    });
    instance.update(0.98f); // 0 -> 0.98: crosses Sliver's first pass
    CHECK(sliver == 1);
    CHECK(tail == 0);
    instance.update(0.05f); // 0.98 -> wrap -> 0.03: Tail AND Sliver again
    CHECK(tail == 1);
    CHECK(sliver == 2);
}

TEST_CASE("graph transitions fire on params and blend over time") {
    anim::GraphDesc desc;
    desc.clips.push_back(armSwingClip());
    desc.clipEvents.emplace_back();
    desc.states.push_back({ 0, 1.0f, true, 0.0f });  // idle-ish
    desc.states.push_back({ 0, 2.0f, true, 0.0f });  // "run": same clip 2x
    desc.transitions.push_back(
        { 0, 1, "speed", true, 0.5f, "", "", 0.2f, false });
    desc.transitions.push_back(
        { 1, 0, "speed", false, 0.5f, "", "", 0.2f, false });

    anim::GraphInstance instance { desc };
    CHECK(instance.currentState() == 0);

    instance.update(0.016f);
    CHECK(instance.currentState() == 0); // speed defaults to 0

    instance.setParam("speed", 1.0f);
    instance.update(0.016f);
    CHECK(instance.blending());
    for (int i = 0; i < 20; ++i) {
        instance.update(0.016f); // ride out the 0.2 s blend
    }
    CHECK(instance.currentState() == 1);
    CHECK_FALSE(instance.blending());

    instance.setParam("speed", 0.0f);
    for (int i = 0; i < 20; ++i) {
        instance.update(0.016f);
    }
    CHECK(instance.currentState() == 0);
}

TEST_CASE("timeline events fire exactly once when crossed") {
    anim::GraphDesc desc;
    desc.clips.push_back(armSwingClip());
    desc.clipEvents.push_back({ { 0.5f, "Hit" } });
    desc.states.push_back({ 0, 1.0f, false, 0.0f });

    anim::GraphInstance instance { desc };
    u32 hits = 0;
    instance.setEventSink([&](std::string_view name) {
        if (name == "Hit") {
            ++hits;
        }
    });
    for (int i = 0; i < 100; ++i) {
        instance.update(0.016f); // 1.6 s > clip duration, no loop
    }
    CHECK(hits == 1);
}

TEST_CASE("AnimBridge maps graph forms to a runtime desc") {
    constexpr const char* kToml = R"(
[plugin]
id = "dddd0000-0000-4000-8000-000000000001"
name = "anim"

[[records]]
form = "dddd0001-0000-4000-8000-000000000001"
type = "AnimClipForm"
new = true
[records.fields]
editorId = "Swing"
rate = 1.0

[[records]]
form = "dddd0001-0000-4000-8000-000000000002"
type = "AnimEventForm"
new = true
[records.fields]
parent = "dddd0001-0000-4000-8000-000000000001"
time = 0.25
name = "Footstep"

[[records]]
form = "dddd0002-0000-4000-8000-000000000001"
type = "AnimGraphForm"
new = true
[records.fields]
editorId = "Locomotion"
initialState = "dddd0002-0000-4000-8000-000000000002"

[[records]]
form = "dddd0002-0000-4000-8000-000000000002"
type = "AnimStateForm"
new = true
[records.fields]
parent = "dddd0002-0000-4000-8000-000000000001"
clip = "dddd0001-0000-4000-8000-000000000001"

[[records]]
form = "dddd0002-0000-4000-8000-000000000003"
type = "AnimStateForm"
new = true
[records.fields]
parent = "dddd0002-0000-4000-8000-000000000001"
clip = "dddd0001-0000-4000-8000-000000000001"
speed = 2.0

[[records]]
form = "dddd0002-0000-4000-8000-000000000004"
type = "AnimTransitionForm"
new = true
[records.fields]
parent = "dddd0002-0000-4000-8000-000000000001"
from = "dddd0002-0000-4000-8000-000000000002"
to = "dddd0002-0000-4000-8000-000000000003"
param = "speed"
threshold = 0.5
)";
    data::FormTypeRegistry types;
    data::registerAnimFormTypes(types);
    const auto plugin = data::parsePluginToml(kToml, types, "anim");
    REQUIRE(plugin.has_value());
    data::FormDatabase db;
    data::resolve({ &*plugin }, types, db);

    const auto graphId =
        *core::Guid::fromString("dddd0002-0000-4000-8000-000000000001");
    u32 resolverCalls = 0;
    const auto desc = world::buildAnimGraph(
        db, graphId,
        [&](const core::Guid&, const str&) {
            ++resolverCalls;
            return armSwingClip();
        });
    REQUIRE(desc.has_value());
    CHECK(desc->states.size() == 2);
    CHECK(desc->transitions.size() == 1);
    CHECK(resolverCalls == 1); // clip deduplicated across the two states
    REQUIRE(desc->clipEvents.size() == 1);
    REQUIRE(desc->clipEvents[0].size() == 1);
    CHECK(desc->clipEvents[0][0].name == "Footstep");
    CHECK(desc->states[1].speed == doctest::Approx(2.0f));
    CHECK(desc->initialState == 0);
}

TEST_CASE("locomotion graph from records cycles idle/walk/run on the speed "
          "param") {
    // The adventure.toml shape: three states, up transitions on "greater"
    // and down transitions on compare = "less" (not covered above).
    constexpr const char* kToml = R"(
[plugin]
id = "dddd0000-0000-4000-8000-000000000002"
name = "locomotion"

[[records]]
form = "dddd0003-0000-4000-8000-000000000001"
type = "AnimClipForm"
new = true
[records.fields]
editorId = "Clip"

[[records]]
form = "dddd0004-0000-4000-8000-000000000001"
type = "AnimGraphForm"
new = true
[records.fields]
editorId = "Locomotion"
initialState = "dddd0004-0000-4000-8000-000000000002"

[[records]]
form = "dddd0004-0000-4000-8000-000000000002"
type = "AnimStateForm"
new = true
[records.fields]
editorId = "Idle"
parent = "dddd0004-0000-4000-8000-000000000001"
clip = "dddd0003-0000-4000-8000-000000000001"

[[records]]
form = "dddd0004-0000-4000-8000-000000000003"
type = "AnimStateForm"
new = true
[records.fields]
editorId = "Walk"
parent = "dddd0004-0000-4000-8000-000000000001"
clip = "dddd0003-0000-4000-8000-000000000001"
referenceSpeed = 1.5

[[records]]
form = "dddd0004-0000-4000-8000-000000000004"
type = "AnimStateForm"
new = true
[records.fields]
editorId = "Run"
parent = "dddd0004-0000-4000-8000-000000000001"
clip = "dddd0003-0000-4000-8000-000000000001"
referenceSpeed = 4.0

[[records]]
form = "dddd0004-0000-4000-8000-000000000005"
type = "AnimTransitionForm"
new = true
[records.fields]
parent = "dddd0004-0000-4000-8000-000000000001"
from = "dddd0004-0000-4000-8000-000000000002"
to = "dddd0004-0000-4000-8000-000000000003"
param = "speed"
threshold = 0.1
blendTime = 0.1

[[records]]
form = "dddd0004-0000-4000-8000-000000000006"
type = "AnimTransitionForm"
new = true
[records.fields]
parent = "dddd0004-0000-4000-8000-000000000001"
from = "dddd0004-0000-4000-8000-000000000003"
to = "dddd0004-0000-4000-8000-000000000002"
param = "speed"
compare = "less"
threshold = 0.1
blendTime = 0.1

[[records]]
form = "dddd0004-0000-4000-8000-000000000007"
type = "AnimTransitionForm"
new = true
[records.fields]
parent = "dddd0004-0000-4000-8000-000000000001"
from = "dddd0004-0000-4000-8000-000000000003"
to = "dddd0004-0000-4000-8000-000000000004"
param = "speed"
threshold = 3.0
blendTime = 0.1

[[records]]
form = "dddd0004-0000-4000-8000-000000000008"
type = "AnimTransitionForm"
new = true
[records.fields]
parent = "dddd0004-0000-4000-8000-000000000001"
from = "dddd0004-0000-4000-8000-000000000004"
to = "dddd0004-0000-4000-8000-000000000003"
param = "speed"
compare = "less"
threshold = 3.0
blendTime = 0.1
)";
    data::FormTypeRegistry types;
    data::registerAnimFormTypes(types);
    const auto plugin = data::parsePluginToml(kToml, types, "locomotion");
    REQUIRE(plugin.has_value());
    data::FormDatabase db;
    data::resolve({ &*plugin }, types, db);

    const auto desc = world::buildAnimGraph(
        db, *core::Guid::fromString("dddd0004-0000-4000-8000-000000000001"),
        [](const core::Guid&, const str&) { return armSwingClip(); });
    REQUIRE(desc.has_value());
    REQUIRE(desc->states.size() == 3);
    CHECK(desc->transitions.size() == 4);
    CHECK(desc->states[1].referenceSpeed == doctest::Approx(1.5f));

    anim::GraphInstance instance { *desc };
    const auto settle = [&](f32 speed) {
        instance.setParam("speed", speed);
        for (int i = 0; i < 30; ++i) {
            instance.update(0.016f, speed);
        }
    };
    CHECK(instance.currentState() == 0); // idle
    settle(1.0f);
    CHECK(instance.currentState() == 1); // walk
    settle(5.0f);
    CHECK(instance.currentState() == 2); // run
    settle(1.0f);
    CHECK(instance.currentState() == 1); // back to walk ("less")
    settle(0.0f);
    CHECK(instance.currentState() == 0); // and idle
}

TEST_CASE("session-aware AnimBridge previews drafts and created children") {
    // Anim preview: the EditSession overload must see UNSAVED
    // work — a draft field edit and session-created state/event records —
    // while the database overload keeps seeing only the resolved base.
    constexpr const char* kToml = R"(
[plugin]
id = "dddd0000-0000-4000-8000-000000000003"
name = "anim-session"

[[records]]
form = "dddd0005-0000-4000-8000-000000000001"
type = "AnimClipForm"
new = true
[records.fields]
editorId = "Swing"

[[records]]
form = "dddd0006-0000-4000-8000-000000000001"
type = "AnimGraphForm"
new = true
[records.fields]
editorId = "Graph"
initialState = "dddd0006-0000-4000-8000-000000000002"

[[records]]
form = "dddd0006-0000-4000-8000-000000000002"
type = "AnimStateForm"
new = true
[records.fields]
editorId = "Idle"
parent = "dddd0006-0000-4000-8000-000000000001"
clip = "dddd0005-0000-4000-8000-000000000001"

[[records]]
form = "dddd0006-0000-4000-8000-000000000003"
type = "AnimTransitionForm"
new = true
[records.fields]
parent = "dddd0006-0000-4000-8000-000000000001"
from = "dddd0006-0000-4000-8000-000000000002"
to = "dddd0006-0000-4000-8000-000000000002"
param = "speed"
threshold = 0.5
)";
    data::FormTypeRegistry types;
    data::registerAnimFormTypes(types);
    const auto plugin = data::parsePluginToml(kToml, types, "anim-session");
    REQUIRE(plugin.has_value());
    data::FormDatabase db;
    data::resolve({ &*plugin }, types, db);

    const auto graphId =
        *core::Guid::fromString("dddd0006-0000-4000-8000-000000000001");
    const auto clipId =
        *core::Guid::fromString("dddd0005-0000-4000-8000-000000000001");
    const auto transitionId =
        *core::Guid::fromString("dddd0006-0000-4000-8000-000000000003");

    data::EditSession session { db, types };
    // Draft edit on a base record (not exported).
    REQUIRE(session.setField(transitionId, core::fnv1a("threshold"),
                             reflect::Value { 2.5f }));
    // Session-created state on the same graph...
    const core::Guid newState = session.createForm(
        data::AnimStateForm::staticTypeInfo().id, "Run");
    REQUIRE(newState.isValid());
    REQUIRE(session.setField(newState, core::fnv1a("parent"),
                             reflect::Value { graphId }));
    REQUIRE(session.setField(newState, core::fnv1a("clip"),
                             reflect::Value { clipId }));
    REQUIRE(session.setField(newState, core::fnv1a("speed"),
                             reflect::Value { 2.0f }));
    // ...and a session-created timeline event on the clip.
    const core::Guid newEvent = session.createForm(
        data::AnimEventForm::staticTypeInfo().id, "HitEvent");
    REQUIRE(session.setField(newEvent, core::fnv1a("parent"),
                             reflect::Value { clipId }));
    REQUIRE(session.setField(newEvent, core::fnv1a("time"),
                             reflect::Value { 0.25f }));
    REQUIRE(session.setField(newEvent, core::fnv1a("name"),
                             reflect::Value { str { "Hit" } }));

    const auto resolver = [](const core::Guid&, const str&) {
        return armSwingClip();
    };
    const auto live = world::buildAnimGraph(session, graphId, resolver);
    REQUIRE(live.has_value());
    REQUIRE(live->states.size() == 2); // base Idle + created Run (after)
    CHECK(live->states[1].speed == doctest::Approx(2.0f));
    REQUIRE(live->transitions.size() == 1);
    CHECK(live->transitions[0].threshold == doctest::Approx(2.5f)); // draft
    REQUIRE(live->clipEvents.size() == 1);
    REQUIRE(live->clipEvents[0].size() == 1);
    CHECK(live->clipEvents[0][0].name == "Hit");
    CHECK(live->initialState == 0);

    // The resolved database is untouched by session drafts (§2.2).
    const auto base = world::buildAnimGraph(db, graphId, resolver);
    REQUIRE(base.has_value());
    CHECK(base->states.size() == 1);
    REQUIRE(base->transitions.size() == 1);
    CHECK(base->transitions[0].threshold == doctest::Approx(0.5f));
    CHECK(base->clipEvents[0].empty());
}

TEST_CASE("graph transitions honor the condition callback seam") {
    // A transition carrying a conditionRef fires only
    // when the runtime callback approves it — and fails CLOSED without a
    // callback, exactly like requiredTag without a tagCheck.
    anim::GraphDesc desc;
    desc.clips.push_back(armSwingClip());
    desc.clipEvents.emplace_back();
    desc.states.push_back({ 0, 1.0f, true, 0.0f });
    desc.states.push_back({ 0, 2.0f, true, 0.0f });
    anim::GraphTransition gated;
    gated.from = 0;
    gated.to = 1;
    gated.param = "speed";
    gated.threshold = 0.5f;
    gated.blendTime = 0.0f;
    gated.conditionRef = "cond-1";
    desc.transitions.push_back(gated);

    {
        anim::GraphInstance instance { desc }; // no callback set
        instance.setParam("speed", 1.0f);
        for (int i = 0; i < 10; ++i) {
            instance.update(0.016f);
        }
        CHECK(instance.currentState() == 0); // fails closed
    }
    {
        anim::GraphInstance instance { desc };
        bool allow = false;
        str seen;
        instance.setConditionCheck([&](std::string_view ref) {
            seen = str { ref };
            return allow;
        });
        instance.setParam("speed", 1.0f);
        for (int i = 0; i < 5; ++i) {
            instance.update(0.016f);
        }
        CHECK(instance.currentState() == 0); // callback vetoes
        CHECK(seen == "cond-1");             // the opaque ref round-trips
        allow = true;
        for (int i = 0; i < 5; ++i) {
            instance.update(0.016f);
        }
        CHECK(instance.currentState() == 1); // callback approves
    }
}

TEST_CASE("AnimBridge flags condition-gated transitions with their guid") {
    // Only transitions carrying ConditionForm children pay the runtime
    // callback: the bridge stamps conditionRef = the transition's own guid
    // (conditionsPass then evaluates its children — the shared pattern).
    data::FormDatabase db;
    const auto clipId =
        *core::Guid::fromString("dddd0007-0000-4000-8000-000000000001");
    const auto graphId =
        *core::Guid::fromString("dddd0007-0000-4000-8000-000000000002");
    const auto stateA =
        *core::Guid::fromString("dddd0007-0000-4000-8000-000000000003");
    const auto stateB =
        *core::Guid::fromString("dddd0007-0000-4000-8000-000000000004");
    const auto gatedId =
        *core::Guid::fromString("dddd0007-0000-4000-8000-000000000005");
    const auto freeId =
        *core::Guid::fromString("dddd0007-0000-4000-8000-000000000006");

    auto clip = std::make_unique<data::AnimClipForm>();
    clip->id = clipId;
    db.add(std::move(clip), data::AnimClipForm::staticTypeInfo());
    auto graph = std::make_unique<data::AnimGraphForm>();
    graph->id = graphId;
    graph->initialState = stateA;
    db.add(std::move(graph), data::AnimGraphForm::staticTypeInfo());
    for (const auto& stateId : { stateA, stateB }) {
        auto state = std::make_unique<data::AnimStateForm>();
        state->id = stateId;
        state->parent = graphId;
        state->clip = clipId;
        db.add(std::move(state), data::AnimStateForm::staticTypeInfo());
    }
    for (const auto& [id, from, to] :
         { std::tuple { gatedId, stateA, stateB },
           std::tuple { freeId, stateB, stateA } }) {
        auto transition = std::make_unique<data::AnimTransitionForm>();
        transition->id = id;
        transition->parent = graphId;
        transition->from = from;
        transition->to = to;
        transition->param = "speed";
        db.add(std::move(transition),
               data::AnimTransitionForm::staticTypeInfo());
    }
    auto condition = std::make_unique<gameplay::ConditionForm>();
    condition->id =
        *core::Guid::fromString("dddd0007-0000-4000-8000-000000000007");
    condition->parent = gatedId; // gates the FIRST transition only
    condition->kind = "HasTag";
    condition->tag = "State.InCombat";
    db.add(std::move(condition), gameplay::ConditionForm::staticTypeInfo());

    const auto desc = world::buildAnimGraph(
        db, graphId, [](const core::Guid&, const str&) {
            return armSwingClip();
        });
    REQUIRE(desc.has_value());
    REQUIRE(desc->transitions.size() == 2);
    CHECK(desc->transitions[0].conditionRef == gatedId.toString());
    CHECK(desc->transitions[1].conditionRef.empty());
}

// --- Retargeting ----------------------------------------------------------------

namespace {

// root -> shoulder -> elbow -> wrist. `armDirection` is where the arm points
// at rest; `twisted` gives the joints rest rotations of their own, the way
// an authored rig has them (the arm then runs along each joint's local +y).
anim::Skeleton armSkeleton(Vec3 armDirection, bool twisted, f32 hipHeight) {
    anim::Skeleton skeleton;
    skeleton.joints.resize(4);
    const char* names[] = { "root", "shoulder", "elbow", "wrist" };
    for (size_t i = 0; i < 4; ++i) {
        skeleton.joints[i].name = names[i];
        skeleton.joints[i].parent = static_cast<i32>(i) - 1;
    }
    armDirection = glm::normalize(armDirection);
    skeleton.joints[1].bindPosition = { 0.0f, hipHeight, 0.0f };
    if (twisted) {
        // The shoulder turns its +y onto the arm; the rest follows unturned.
        const Vec3 up { 0.0f, 1.0f, 0.0f };
        const Vec3 axis = glm::cross(up, armDirection);
        const f32 angle = std::acos(glm::dot(up, armDirection));
        skeleton.joints[1].bindRotation =
            glm::length(axis) > 1.0e-5f
                ? glm::angleAxis(angle, glm::normalize(axis))
                : Quat { 1.0f, 0.0f, 0.0f, 0.0f };
        skeleton.joints[2].bindPosition = { 0.0f, 0.3f, 0.0f };
        skeleton.joints[3].bindPosition = { 0.0f, 0.3f, 0.0f };
    } else {
        skeleton.joints[2].bindPosition = armDirection * 0.3f;
        skeleton.joints[3].bindPosition = armDirection * 0.3f;
    }
    return skeleton;
}

vector<Vec3> jointPositions(const anim::Skeleton& skeleton,
                            const anim::AnimClip& clip, f32 time) {
    anim::Pose pose;
    anim::bindPose(skeleton, pose);
    anim::samplePose(clip, time, pose);
    vector<Mat4> matrices;
    anim::modelMatrices(skeleton, pose, matrices);
    vector<Vec3> positions;
    for (const Mat4& matrix : matrices) {
        positions.emplace_back(matrix[3]);
    }
    return positions;
}

anim::RetargetMap sameNames(const anim::Skeleton& skeleton) {
    anim::RetargetMap map;
    for (const anim::Joint& joint : skeleton.joints) {
        map.bones.emplace_back(joint.name, joint.name);
    }
    return map;
}

// The elbow swings a quarter turn over one second.
anim::AnimClip elbowSwing(const anim::Skeleton& skeleton) {
    anim::AnimClip clip;
    clip.duration = 1.0f;
    clip.tracks.resize(skeleton.joints.size());
    anim::JointTrack& elbow = clip.tracks[2];
    elbow.rotationTimes = { 0.0f, 1.0f };
    elbow.rotations = { skeleton.joints[2].bindRotation,
                        skeleton.joints[2].bindRotation *
                            glm::angleAxis(1.5707963f,
                                           Vec3 { 0.0f, 0.0f, 1.0f }) };
    return clip;
}

} // namespace

TEST_CASE("retargeting a clip onto its own skeleton changes nothing") {
    const anim::Skeleton skeleton =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, true, 1.0f);
    const anim::AnimClip clip = elbowSwing(skeleton);
    const anim::AnimClip same = anim::retargetClip(
        skeleton, clip, skeleton, sameNames(skeleton));
    CHECK(same.duration == doctest::Approx(1.0f));
    for (const f32 time : { 0.0f, 0.5f, 1.0f }) {
        const auto before = jointPositions(skeleton, clip, time);
        const auto after = jointPositions(skeleton, same, time);
        for (size_t i = 0; i < before.size(); ++i) {
            CHECK(glm::length(before[i] - after[i]) < 0.002f);
        }
    }
}

TEST_CASE("a clip from a T pose rig plays on an A pose rig") {
    // Source: arm out along +x, joints with their own rest rotations.
    // Target: arm hanging at 45 degrees, joints unrotated — a baked
    // character (engine/character/CharacterBake.hpp).
    const anim::Skeleton source =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, true, 1.0f);
    const anim::Skeleton target =
        armSkeleton({ 1.0f, -1.0f, 0.0f }, false, 1.0f);
    const anim::AnimClip clip = elbowSwing(source);
    const anim::AnimClip retargeted =
        anim::retargetClip(source, clip, target, sameNames(source));

    for (const f32 time : { 0.0f, 0.5f, 1.0f }) {
        const auto from = jointPositions(source, clip, time);
        const auto to = jointPositions(target, retargeted, time);
        // Upper arm and forearm point where the source's do.
        for (const size_t bone : { size_t { 1 }, size_t { 2 } }) {
            const Vec3 wanted = glm::normalize(from[bone + 1] - from[bone]);
            const Vec3 got = glm::normalize(to[bone + 1] - to[bone]);
            CHECK(glm::dot(wanted, got) > 0.9995f);
        }
        // The target keeps its own bone lengths.
        CHECK(glm::length(to[2] - to[1]) == doctest::Approx(0.3f));
    }
}

TEST_CASE("retargeted hips travel in proportion to the hip height") {
    // The shoulder stands in for the hips here: the only mapped joint, so
    // the one whose position is carried over.
    const anim::Skeleton source =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, false, 1.0f);
    const anim::Skeleton target =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, false, 0.5f);
    anim::RetargetMap map;
    map.bones = { { "shoulder", "shoulder" } };
    CHECK(anim::retargetHips(source, target, map) == 1);

    anim::AnimClip clip;
    clip.duration = 1.0f;
    clip.tracks.resize(4);
    clip.tracks[1].positionTimes = { 0.0f, 1.0f };
    clip.tracks[1].positions = { { 0.0f, 1.0f, 0.0f }, { 0.2f, 1.1f, 0.0f } };
    const anim::AnimClip retargeted =
        anim::retargetClip(source, clip, target, map);
    const auto end = jointPositions(target, retargeted, 1.0f);
    CHECK(end[1].x == doctest::Approx(0.1f));
    CHECK(end[1].y == doctest::Approx(0.55f));

    // A character with hips 20 % higher than the reference travels 20 % more.
    anim::Skeleton taller = target;
    taller.joints[1].bindPosition.y = 0.6f;
    anim::Pose pose;
    anim::bindPose(taller, pose);
    anim::samplePose(retargeted, 1.0f, pose);
    anim::rescaleHips(pose, 1, target, taller);
    CHECK(pose[1].position.x == doctest::Approx(0.12f));
    CHECK(pose[1].position.y == doctest::Approx(0.66f));
}

TEST_CASE("an unmapped target bone keeps its rest, a missing name is ignored") {
    const anim::Skeleton source =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, true, 1.0f);
    const anim::Skeleton target =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, false, 1.0f);
    anim::RetargetMap map;
    map.bones = { { "shoulder", "shoulder" }, { "nowhere", "elbow" },
                  { "elbow", "nowhere" } };
    const anim::AnimClip retargeted =
        anim::retargetClip(source, elbowSwing(source), target, map);
    CHECK(retargeted.tracks[2].rotations.empty());
    CHECK_FALSE(retargeted.tracks[1].rotations.empty());
}

TEST_CASE("the table binding the most joints of a skeleton is applied") {
    data::FormTypeRegistry types;
    data::registerAnimFormTypes(types);
    data::FormDatabase forms;
    const auto addTable = [&](u64 id, const char* prefix) {
        auto table = std::make_unique<data::RetargetMapForm>();
        table->id = core::Guid { 0x77, id };
        table->sourcePrefix = prefix;
        forms.add(std::move(table), data::RetargetMapForm::staticTypeInfo());
    };
    const auto addBone = [&](u64 id, u64 parent, const char* source,
                             const char* target) {
        auto bone = std::make_unique<data::RetargetBoneForm>();
        bone->id = core::Guid { 0x78, id };
        bone->parent = core::Guid { 0x77, parent };
        bone->source = source;
        bone->target = target;
        forms.add(std::move(bone), data::RetargetBoneForm::staticTypeInfo());
    };
    addTable(1, "");
    addTable(2, "rig:");
    addBone(1, 2, "Arm", "elbow");
    addBone(2, 2, "Tip", ""); // left out on purpose

    const anim::Skeleton target =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, false, 1.0f);

    // Same names, case aside: the unprefixed table binds all four.
    anim::Skeleton sameNames = target;
    sameNames.joints[0].name = "Root";
    anim::RetargetMap map =
        world::resolveRetargetMap(forms, sameNames, target);
    REQUIRE(map.bones.size() == 4);
    CHECK(map.bones[0].first == "Root");
    CHECK(map.bones[0].second == "root");

    // A prefixed family: only the second table knows it.
    anim::Skeleton prefixed = target;
    const char* names[] = { "rig:Root", "rig:Shoulder", "rig:Arm", "rig:Tip" };
    for (size_t i = 0; i < 4; ++i) {
        prefixed.joints[i].name = names[i];
    }
    map = world::resolveRetargetMap(forms, prefixed, target);
    REQUIRE(map.bones.size() == 3);
    CHECK(map.bones[2].first == "rig:Arm");
    CHECK(map.bones[2].second == "elbow");

    // A skeleton no table knows.
    anim::Skeleton foreign = target;
    for (anim::Joint& joint : foreign.joints) {
        joint.name = "bone_" + joint.name + "_x";
    }
    CHECK(world::resolveRetargetMap(forms, foreign, target).bones.empty());
}

TEST_CASE("a retargeted joint gives back the frame of the source joint") {
    // The source's joints have rest rotations of their own; the target's
    // do not. A prop set in the source hand's axes needs them back.
    const anim::Skeleton source =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, true, 1.0f);
    const anim::Skeleton target =
        armSkeleton({ 1.0f, -1.0f, 0.0f }, false, 1.0f);
    const anim::RetargetMap map = sameNames(source);
    const anim::AnimClip clip = elbowSwing(source);
    const anim::AnimClip retargeted =
        anim::retargetClip(source, clip, target, map);
    const auto worldRotation = [](const anim::Skeleton& skeleton,
                                  const anim::AnimClip& played, f32 time,
                                  size_t joint) {
        anim::Pose pose;
        anim::bindPose(skeleton, pose);
        anim::samplePose(played, time, pose);
        vector<Mat4> matrices;
        anim::modelMatrices(skeleton, pose, matrices);
        return glm::quat_cast(Mat3 { matrices[joint] });
    };
    for (const size_t joint : { size_t { 1 }, size_t { 2 }, size_t { 3 } }) {
        const Quat frame = anim::retargetSourceFrame(
            source, target, map, static_cast<i32>(joint));
        for (const f32 time : { 0.0f, 0.5f, 1.0f }) {
            const Quat wanted = worldRotation(source, clip, time, joint);
            const Quat got =
                worldRotation(target, retargeted, time, joint) * frame;
            CHECK(std::abs(glm::dot(wanted, got)) > 0.9995f);
        }
    }
    // An unmapped joint has no source frame to give.
    anim::RetargetMap partial;
    partial.bones = { { "shoulder", "shoulder" } };
    const Quat none = anim::retargetSourceFrame(source, target, partial, 3);
    CHECK(none.w == doctest::Approx(1.0f));
}

// --- Hands ----------------------------------------------------------------------

namespace {

// wrist chain with three knuckles; `roll` turns the hand about the forearm
// (+x) at rest, `turned` gives the wrist joint axes of its own.
anim::Skeleton handSkeleton(f32 roll, const Quat& turned) {
    anim::Skeleton skeleton;
    const Quat rolled = glm::angleAxis(roll, Vec3 { 1.0f, 0.0f, 0.0f });
    const auto add = [&](const char* name, i32 parent, Vec3 at) {
        anim::Joint joint;
        joint.name = name;
        joint.parent = parent;
        joint.bindPosition = at;
        skeleton.joints.push_back(joint);
    };
    add("root", -1, {});
    add("upperarm", 0, { 0.0f, 1.4f, 0.0f });
    add("lowerarm", 1, { 0.3f, 0.0f, 0.0f });
    add("hand", 2, { 0.25f, 0.0f, 0.0f });
    skeleton.joints[3].bindRotation = turned;
    const Quat local = glm::inverse(turned) * rolled;
    add("index_01", 3, local * Vec3 { 0.09f, 0.0f, 0.03f });
    add("middle_01", 3, local * Vec3 { 0.09f, 0.0f, 0.0f });
    add("pinky_01", 3, local * Vec3 { 0.08f, 0.0f, -0.04f });
    return skeleton;
}

} // namespace

TEST_CASE("a retargeted palm faces where the source's does") {
    const anim::Skeleton source = handSkeleton(
        1.2f, glm::angleAxis(0.7f, glm::normalize(Vec3 { 1.0f, 2.0f, 0.5f })));
    const anim::Skeleton target =
        handSkeleton(0.0f, Quat { 1.0f, 0.0f, 0.0f, 0.0f });
    anim::AnimClip still;
    still.duration = 0.0f;
    still.tracks.resize(source.joints.size());
    const anim::AnimClip retargeted = anim::retargetClip(
        source, still, target, sameNames(source));
    const auto from = jointPositions(source, still, 0.0f);
    const auto to = jointPositions(target, retargeted, 0.0f);
    for (size_t knuckle = 4; knuckle < 7; ++knuckle) {
        CHECK(glm::length((from[knuckle] - from[3]) -
                          (to[knuckle] - to[3])) < 0.002f);
    }
}

TEST_CASE("a joint path is seen from its origin, the root's travel left out") {
    const anim::Skeleton source =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, false, 1.0f);
    anim::AnimClip walk;
    walk.duration = 1.0f;
    walk.tracks.resize(4);
    walk.tracks[0].positionTimes = { 0.0f, 1.0f };
    walk.tracks[0].positions = { Vec3 { 0.0f }, Vec3 { 0.0f, 0.0f, 3.0f } };
    walk.tracks[1].positionTimes = { 0.0f, 1.0f };
    walk.tracks[1].positions = { { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.2f, 0.0f } };
    const anim::JointPath path = anim::jointPath(
        source, walk, 3, Vec3 { 0.0f, 1.5f, 0.0f }, 2.0f);
    CHECK(glm::length(path.at(0.0f) - Vec3 { 1.2f, -1.0f, 0.0f }) < 1.0e-4f);
    CHECK(glm::length(path.at(0.5f) - Vec3 { 1.2f, -0.8f, 0.0f }) < 1.0e-3f);
    CHECK(glm::length(path.at(9.0f) - Vec3 { 1.2f, -0.6f, 0.0f }) < 1.0e-4f);
}

TEST_CASE("an arm reaches its target, or as far as it is long") {
    const Vec3 root { 0.0f, 1.4f, 0.0f };
    const Vec3 mid { 0.3f, 1.4f, 0.0f };
    const Vec3 end { 0.55f, 1.4f, 0.0f };
    const Vec3 below { 0.0f, 0.0f, 0.0f };

    const Vec3 near { 0.1f, 1.3f, 0.35f };
    const auto bent = anim::solveTwoBone(root, mid, end, near, below);
    CHECK(glm::length(bent.end - near) < 1.0e-4f);
    CHECK(glm::length(bent.mid - root) == doctest::Approx(0.3f));
    CHECK(glm::length(bent.end - bent.mid) == doctest::Approx(0.25f));
    // The elbow hangs on the pole's side of the shoulder-hand line.
    const Vec3 line = glm::normalize(near - root);
    const Vec3 elbow = bent.mid - root;
    CHECK((elbow - line * glm::dot(elbow, line)).y < -0.01f);

    const auto far =
        anim::solveTwoBone(root, mid, end, { 0.0f, 1.4f, 3.0f }, below);
    CHECK(glm::length(far.end - root) < 0.5501f);
    CHECK(glm::length(far.end - root) > 0.545f);
    CHECK(glm::normalize(far.end - root).z == doctest::Approx(1.0f));

    // Onto the shoulder itself: finite, bones whole.
    const auto folded = anim::solveTwoBone(root, mid, end, root, below);
    CHECK(glm::length(folded.mid - root) == doctest::Approx(0.3f));
    CHECK(glm::length(folded.end - folded.mid) == doctest::Approx(0.25f));
}

TEST_CASE("a posed limb is bent onto a target, its hand turned as asked") {
    for (const bool twisted : { false, true }) {
        const anim::Skeleton skeleton =
            armSkeleton({ 1.0f, -0.5f, 0.0f }, twisted, 1.4f);
        anim::Pose pose;
        anim::bindPose(skeleton, pose);
        const Vec3 target { 0.15f, 1.3f, 0.4f };
        const Quat turned =
            glm::angleAxis(0.8f, glm::normalize(Vec3 { 0.2f, 1.0f, 0.4f }));
        vector<Mat4> matrices;
        anim::reachWithLimb(skeleton, pose, 3, target, turned,
                            Vec3 { 0.2f, 0.5f, 0.0f }, matrices);
        anim::modelMatrices(skeleton, pose, matrices);
        CHECK(glm::length(Vec3 { matrices[3][3] } - target) < 1.0e-3f);
        CHECK(std::abs(glm::dot(glm::quat_cast(Mat3 { matrices[3] }),
                                turned)) > 0.9999f);
        CHECK(glm::length(Vec3 { matrices[1][3] } -
                          Vec3 { 0.0f, 1.4f, 0.0f }) < 1.0e-5f);
    }
}

TEST_CASE("a changed clip takes over the pose and its speed, then lets go") {
    // One joint, turning about y at 4 rad/s and rising at 1 m/s.
    const auto at = [](f32 angle, f32 height) {
        return anim::Pose { anim::JointPose {
            { 0.0f, height, 0.0f },
            glm::angleAxis(angle, Vec3 { 0.0f, 1.0f, 0.0f }) } };
    };
    const auto angleOf = [](const anim::Pose& pose) {
        return 2.0f * std::atan2(pose[0].rotation.y, pose[0].rotation.w);
    };
    constexpr f32 dt = 0.01f;
    const anim::Pose before = at(0.96f, 0.49f);
    const anim::Pose shown = at(1.00f, 0.50f);
    const anim::Pose target = at(0.0f, 0.0f); // the new clip stands still
    anim::Inertializer transition;
    transition.start(shown, before, dt, target, 0.25f);
    REQUIRE(transition.active());

    anim::Pose pose = target;
    transition.apply(pose, dt);
    // It coasts on: no jump back, no halt.
    CHECK(angleOf(pose) == doctest::Approx(1.04f).epsilon(0.01));
    CHECK(pose[0].position.y == doctest::Approx(0.51f).epsilon(0.01));

    f32 highest = 0.0f;
    f32 last = angleOf(pose);
    f32 fastest = 0.0f;
    while (transition.active()) {
        pose = target;
        transition.apply(pose, dt);
        highest = std::max(highest, angleOf(pose));
        fastest = std::max(fastest, std::abs(angleOf(pose) - last));
        last = angleOf(pose);
    }
    CHECK(highest < 1.2f);               // carried, not thrown
    CHECK(fastest < 0.12f);              // no step anywhere
    CHECK(std::abs(angleOf(pose)) < 0.001f); // the clip's own at the end

    // Another rig, or no time at all: the new clip as it is.
    transition.start({}, {}, dt, target, 0.25f);
    CHECK(!transition.active());
    transition.start(shown, before, 0.0f, target, 0.25f);
    pose = target;
    transition.apply(pose, 0.0f);
    CHECK(angleOf(pose) == doctest::Approx(1.0f));
}

// --- Gaits ----------------------------------------------------------------------

TEST_CASE("a layer covers the joints it is given, by its weight") {
    const anim::Skeleton skeleton =
        armSkeleton({ 1.0f, 0.0f, 0.0f }, false, 1.0f);
    anim::Pose base;
    anim::bindPose(skeleton, base);
    anim::Pose over = base;
    for (anim::JointPose& joint : over) {
        joint.rotation = glm::angleAxis(1.0f, Vec3 { 0.0f, 0.0f, 1.0f });
    }
    anim::Pose mixed = base;
    anim::layerPose(over, { 0.0f, 0.0f, 0.5f, 1.0f }, mixed);
    const auto angle = [](const anim::JointPose& joint) {
        return 2.0f * std::atan2(joint.rotation.z, joint.rotation.w);
    };
    CHECK(angle(mixed[1]) == doctest::Approx(0.0f));
    CHECK(angle(mixed[2]) == doctest::Approx(0.5f));
    CHECK(angle(mixed[3]) == doctest::Approx(1.0f));
}

namespace {

// Two legs from the hips, straight, swinging about x: `phase` = the share of
// the cycle at which the left one leads.
anim::Skeleton walker() {
    anim::Skeleton skeleton;
    for (const char* name : { "pelvis", "foot_l", "foot_r" }) {
        anim::Joint joint;
        joint.name = name;
        joint.parent = skeleton.joints.empty() ? -1 : 0;
        skeleton.joints.push_back(joint);
    }
    skeleton.joints[0].bindPosition = { 0.0f, 1.0f, 0.0f };
    return skeleton;
}

anim::AnimClip stepping(f32 duration, f32 reach, f32 phase) {
    anim::AnimClip clip;
    clip.duration = duration;
    clip.tracks.resize(3);
    for (int i = 0; i <= 32; ++i) {
        const f32 share = static_cast<f32>(i) / 32.0f;
        const f32 lead = std::cos((share - phase) * 6.2831853f) * reach;
        for (int foot = 1; foot <= 2; ++foot) {
            clip.tracks[foot].positionTimes.push_back(share * duration);
            clip.tracks[foot].positions.push_back(
                { 0.0f, -1.0f, foot == 1 ? lead : -lead });
        }
    }
    return clip;
}

} // namespace

TEST_CASE("a blended state mixes gaits in step, at the speed's cadence") {
    const anim::Skeleton skeleton = walker();
    anim::GraphDesc desc;
    desc.clips = { stepping(1.0f, 0.3f, 0.1f), stepping(0.5f, 0.7f, 0.85f) };
    desc.clipEvents = { { { 0.1f, "Left" } }, {} };
    CHECK(anim::gaitPhase(skeleton, desc.clips[0]) ==
          doctest::Approx(0.1f).epsilon(0.02));
    CHECK(anim::gaitPhase(skeleton, desc.clips[1]) ==
          doctest::Approx(0.85f).epsilon(0.02));

    anim::GraphState moving;
    moving.gaits = { { 0, 1.0f, 0.1f }, { 1, 3.0f, 0.85f } };
    desc.states = { moving };
    anim::GraphInstance graph { desc };
    int lefts = 0;
    graph.setEventSink([&](std::string_view) { ++lefts; });
    const auto lead = [&] {
        anim::Pose pose;
        anim::bindPose(skeleton, pose);
        graph.evaluate(pose);
        return pose[1].position.z;
    };

    // Its own speed: its own cycle, a metre a second in one second.
    graph.update(0.0f, 1.0f);
    CHECK(lead() == doctest::Approx(0.3f).epsilon(0.02));
    for (int i = 0; i < 10; ++i) {
        graph.update(0.1f, 1.0f);
    }
    CHECK(lead() == doctest::Approx(0.3f).epsilon(0.02));
    CHECK(lefts == 1);

    // Half way: half of each, and in step — out of it the two would eat
    // each other up.
    graph.update(0.0f, 2.0f);
    CHECK(lead() == doctest::Approx(0.5f).epsilon(0.02));
    // Strides of 1 and 1.5 m: 1.25 m, taken in 0.625 s.
    graph.update(0.3125f, 2.0f);
    CHECK(lead() == doctest::Approx(-0.5f).epsilon(0.03));

    // Backwards, the cycle runs the other way: back where it was.
    graph.update(0.3125f, -2.0f);
    CHECK(lead() == doctest::Approx(0.5f).epsilon(0.03));

    // Past the fastest: that one, quicker.
    graph.update(0.0f, 9.0f);
    CHECK(lead() == doctest::Approx(0.7f).epsilon(0.02));
    CHECK(anim::gaitMixAt(moving.gaits, 0.2f).weight == doctest::Approx(0.0f));
}

TEST_CASE("a foot is heard when it comes down, not when it wobbles") {
    const anim::Skeleton skeleton = walker();
    anim::AnimClip clip;
    clip.duration = 2.0f;
    clip.tracks.resize(3);
    // Up over the first fifth, down by the second, a wobble while it stands;
    // the other foot half a cycle later.
    for (int i = 0; i <= 100; ++i) {
        const f32 share = static_cast<f32>(i) / 100.0f;
        for (int foot = 1; foot <= 2; ++foot) {
            const f32 own = glm::fract(share + (foot == 1 ? 0.0f : 0.5f));
            f32 lift = own < 0.4f ? 0.2f * std::sin(own / 0.4f * 3.1415927f)
                                  : 0.0f;
            lift += own > 0.6f && own < 0.7f ? 0.05f : 0.0f;
            clip.tracks[foot].positionTimes.push_back(share * clip.duration);
            clip.tracks[foot].positions.push_back({ 0.0f, lift - 1.0f, 0.0f });
        }
    }
    const vector<f32> falls = anim::footfalls(skeleton, clip);
    REQUIRE(falls.size() == 2);
    CHECK(falls[0] == doctest::Approx(0.78f).epsilon(0.05));
    CHECK(falls[1] == doctest::Approx(1.78f).epsilon(0.05));

    // Feet that slide without leaving the ground make no step.
    CHECK(anim::footfalls(skeleton, stepping(1.0f, 0.3f, 0.1f)).empty());
    CHECK(anim::footfalls(anim::Skeleton {}, clip).empty());
}

// --- Feet on the ground ------------------------------------------------------------

namespace {

// Hips at 1 m, a leg of twice 0.5 m each side, slightly bent, feet below.
anim::Skeleton legged() {
    anim::Skeleton skeleton;
    const auto add = [&](const char* name, i32 parent, const Vec3& at) {
        anim::Joint joint;
        joint.name = name;
        joint.parent = parent;
        joint.bindPosition = at;
        skeleton.joints.push_back(joint);
    };
    add("pelvis", -1, { 0.0f, 1.0f, 0.0f });
    for (const auto& [side, x] : { std::pair { "l", 0.1f }, { "r", -0.1f } }) {
        const i32 thigh = static_cast<i32>(skeleton.joints.size());
        add((str { "thigh_" } + side).c_str(), 0, { x, 0.0f, 0.0f });
        add((str { "calf_" } + side).c_str(), thigh, { 0.0f, -0.46f, 0.08f });
        add((str { "foot_" } + side).c_str(), thigh + 1,
            { 0.0f, -0.46f, -0.08f });
    }
    return skeleton;
}

} // namespace

TEST_CASE("feet follow the ground, the hips only as far as they must") {
    const anim::Skeleton skeleton = legged();
    anim::FootPlanter planter;
    REQUIRE(planter.bind(skeleton));
    anim::Pose rest;
    anim::bindPose(skeleton, rest);
    vector<Mat4> model;
    const auto placed = [&](const anim::FootPlanter::Stance& stance,
                            const array<anim::FootPlanter::Ground, 2>& ground) {
        planter.reset();
        anim::Pose pose = rest;
        planter.apply(skeleton, pose, stance, ground, 0.016f);
        anim::modelMatrices(skeleton, pose, model);
        return array<Vec3, 3> { Vec3 { model[0][3] }, Vec3 { model[3][3] },
                                Vec3 { model[6][3] } };
    };
    anim::FootPlanter::Stance stance;
    stance.hips = 0;

    // Level: the pose as it is.
    auto at = placed(stance, {});
    CHECK(at[0].y == doctest::Approx(1.0f));
    CHECK(at[1].y == doctest::Approx(0.08f));
    CHECK(at[2].z == doctest::Approx(0.0f).epsilon(0.001));

    // One foot down a step: the hips go with it, the other knee bends.
    anim::FootPlanter::Ground lower;
    lower.height = -0.2f;
    at = placed(stance, { lower, {} });
    CHECK(at[0].y == doctest::Approx(0.8f));
    CHECK(at[1].y == doctest::Approx(-0.12f).epsilon(0.01));
    CHECK(at[2].y == doctest::Approx(0.08f).epsilon(0.01));

    // One foot up on it: the hips stay... at the lower foot's height.
    anim::FootPlanter::Ground higher;
    higher.height = 0.2f;
    at = placed(stance, { higher, {} });
    CHECK(at[0].y == doctest::Approx(1.0f));
    CHECK(at[1].y == doctest::Approx(0.28f).epsilon(0.01));

    // The sole lies along the slope.
    anim::FootPlanter::Ground slope;
    slope.normal = glm::normalize(Vec3 { 0.0f, 1.0f, -0.4f });
    placed(stance, { slope, slope });
    CHECK(glm::dot(glm::normalize(Vec3 { model[3][1] }), slope.normal) >
          0.999f);

    // In the air nothing holds the feet.
    stance.weight = 0.0f;
    at = placed(stance, { lower, higher });
    CHECK(at[0].y == doctest::Approx(1.0f));
    CHECK(at[1].y == doctest::Approx(0.08f));

    // Hips held higher by what hangs over them: the feet stay down.
    stance.weight = 1.0f;
    stance.rise = -0.1f;
    at = placed(stance, {});
    CHECK(at[0].y == doctest::Approx(0.9f));
    CHECK(at[1].y == doctest::Approx(0.08f).epsilon(0.01));
    stance.rise = 0.0f;

    // Bent low under an eye that came down: the whole pose goes up in the
    // body's space, and the feet with it.
    stance.weight = 1.0f;
    stance.floor = 0.3f;
    at = placed(stance, {});
    CHECK(at[0].y == doctest::Approx(1.3f));
    CHECK(at[2].y == doctest::Approx(0.38f));
}

TEST_CASE("a longer stride goes the way he walks, and counts in the cadence") {
    const anim::Skeleton skeleton = legged();
    anim::FootPlanter planter;
    REQUIRE(planter.bind(skeleton));
    anim::Pose pose;
    anim::bindPose(skeleton, pose);
    pose[1].rotation = glm::angleAxis(-0.3f, Vec3 { 1.0f, 0.0f, 0.0f });
    anim::FootPlanter::Stance stance;
    stance.hips = 0;
    const Vec3 clip = planter.feet(skeleton, pose, stance)[0];
    stance.stride = 1.5f;
    const Vec3 longer = planter.feet(skeleton, pose, stance)[0];
    CHECK(clip.z > 0.1f);
    CHECK(longer.z == doctest::Approx(clip.z * 1.5f));
    CHECK(longer.x == doctest::Approx(clip.x));
    CHECK(longer.y == doctest::Approx(clip.y));
}

TEST_CASE("a graph says when the feet stand and how far they are thrown") {
    anim::GraphDesc desc;
    desc.clips = { stepping(1.0f, 0.3f, 0.0f) };
    anim::GraphState creeping;
    creeping.planted = true;
    creeping.gaits = { { 0, 1.0f, 0.0f, 1.0f }, { 0, 2.0f, 0.0f, 2.0f } };
    anim::GraphState leaping;
    desc.states = { creeping, leaping };
    anim::GraphTransition jump;
    jump.from = 0;
    jump.to = 1;
    jump.param = "jump";
    jump.threshold = 0.5f;
    jump.blendTime = 0.2f;
    desc.transitions = { jump };
    anim::GraphInstance graph { desc };
    graph.update(0.1f, 1.5f);
    CHECK(graph.stride() == doctest::Approx(1.5f));
    CHECK(graph.planted() == doctest::Approx(1.0f));
    graph.setParam("jump", 1.0f);
    graph.update(0.0f, 1.5f);
    graph.update(0.1f, 1.5f);
    CHECK(graph.planted() == doctest::Approx(0.5f));
    CHECK(graph.stateMix().to == 1);
    graph.update(0.15f, 1.5f);
    CHECK(graph.planted() == doctest::Approx(0.0f));
}

TEST_CASE("a hand out of reach takes its shoulder along, no further than it must") {
    const anim::Skeleton skeleton = legged(); // a leg is a limb like another
    anim::Pose pose;
    anim::bindPose(skeleton, pose);
    vector<Mat4> model;
    // Near: nothing moves.
    anim::Pose near = pose;
    anim::loosenLimb(skeleton, near, 3, { 0.1f, 0.3f, 0.2f }, model);
    CHECK(near[1].position == pose[1].position);
    // Far: the hand gets there.
    const Vec3 far { 0.4f, -0.5f, 0.3f };
    anim::Pose reached = pose;
    anim::loosenLimb(skeleton, reached, 3, far, model);
    anim::reachWithLimb(skeleton, reached, 3, far,
                        Quat { 1.0f, 0.0f, 0.0f, 0.0f },
                        { 0.0f, 0.5f, 1.0f }, model);
    anim::modelMatrices(skeleton, reached, model);
    CHECK(glm::length(Vec3 { model[3][3] } - far) < 1.0e-3f);
    const f32 leg = 2.0f * glm::length(Vec3 { 0.0f, 0.46f, 0.08f });
    CHECK(glm::length(reached[1].position - pose[1].position) <
          glm::length(far - Vec3 { 0.1f, 1.0f, 0.0f }) - leg + 0.02f);
}
