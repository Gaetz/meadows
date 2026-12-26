#include <doctest/doctest.h>

#include <chrono>
#include <cstring>
#include <array>
#include <filesystem>

#include "engine/anim/GltfSkeleton.hpp"
#include "engine/anim/Retarget.hpp"
#include "engine/character/CharacterBake.hpp"
#include "engine/character/CookedCharacter.hpp"
#include "engine/character/FittedPart.hpp"
#include "gameplay/actors/CharacterForms.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "world/scene/CharacterBridge.hpp"

namespace {

// A two-triangle strip with one UV seam, two bones and one macro axis:
// every field of the format carries something.
character::CharacterBase sampleBase() {
    character::CharacterBase base;
    base.positions = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f },
                       { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
    base.mirror = { 1, 0, 3, 2 };
    base.skin.resize(4);
    for (character::SkinInfluences& skin : base.skin) {
        skin.bones = { 0, 1, 0, 0 };
        skin.weights = { 0.75f, 0.25f, 0.0f, 0.0f };
    }
    // Base vertex 1 is split by the seam: render vertices 1 and 4.
    base.renderBase = { 0, 1, 2, 3, 1 };
    base.renderUv = { { 0.0f, 0.0f }, { 0.5f, 0.0f }, { 0.0f, 1.0f },
                      { 1.0f, 1.0f }, { 0.6f, 0.0f } };
    base.indices = { 0, 1, 2, 4, 3, 2 };
    base.sections = { { "skin", 0, 3 }, { "eyes", 3, 3 } };
    base.groups = { { "body", { { 0, 2 } } }, { "joint-a", { { 3, 3 } } } };
    base.bones = { { "root", -1, { 0, 1 }, { 2 }, 0.0f },
                   { "tip", 0, { 2 }, { 3 }, 0.5f } };
    base.macroAxes = { { "weight",
                         { { 0.0f, 0.5f, "minweight", "averageweight" },
                           { 0.5f, 1.0f, "averageweight", "maxweight" } } } };
    base.blendComponents = { "a", "b" };
    return base;
}

} // namespace

TEST_CASE("character base survives a round trip byte for byte") {
    vector<u8> first;
    character::encodeCharacterBase(sampleBase(), first);
    const auto decoded = character::decodeCharacterBase(first);
    REQUIRE(decoded.has_value());
    CHECK(decoded->positions.size() == 4);
    CHECK(decoded->bones[1].name == "tip");
    CHECK(decoded->bones[1].parent == 0);
    CHECK(decoded->sections[1].firstIndex == 3);
    CHECK(decoded->macroAxes[0].parts[1].high == "maxweight");

    vector<u8> second;
    character::encodeCharacterBase(*decoded, second);
    CHECK(first == second);
}

TEST_CASE("a damaged character base is refused, never read past its end") {
    vector<u8> bytes;
    character::encodeCharacterBase(sampleBase(), bytes);
    for (size_t size = 0; size < bytes.size(); ++size) {
        const std::span<const u8> cut { bytes.data(), size };
        CHECK_FALSE(character::decodeCharacterBase(cut).has_value());
    }
    // An index past the vertices it points into.
    character::CharacterBase wrong = sampleBase();
    wrong.indices[0] = 99;
    vector<u8> encoded;
    character::encodeCharacterBase(wrong, encoded);
    CHECK_FALSE(character::decodeCharacterBase(encoded).has_value());
}

TEST_CASE("a morph target keeps its offsets within the quantisation step") {
    const vector<u32> vertices = { 2, 7, 9 };
    const vector<Vec3> offsets = { { 0.01f, -0.02f, 0.0f },
                                   { 0.0f, 0.0f, 0.0000001f }, // below epsilon
                                   { -0.005f, 0.0f, 0.02f } };
    const character::MorphTarget target =
        character::makeMorphTarget("nose", vertices, offsets, 100);

    REQUIRE(target.indices.size() == 2); // sparse, the null offset dropped
    CHECK(target.indices[0] == 2);
    CHECK(target.indices[1] == 9);
    const f32 step = target.scale;
    CHECK(step == doctest::Approx(0.02f / 32767.0f));
    CHECK(static_cast<f32>(target.deltas[0]) * step ==
          doctest::Approx(0.01f).epsilon(0.001));
    CHECK(static_cast<f32>(target.deltas[1]) * step ==
          doctest::Approx(-0.02f).epsilon(0.001));
    CHECK(static_cast<f32>(target.deltas[5]) * step ==
          doctest::Approx(0.02f).epsilon(0.001));
}

TEST_CASE("a target touching most vertices is stored dense") {
    vector<u32> vertices;
    vector<Vec3> offsets;
    for (u32 v = 0; v < 9; ++v) {
        vertices.push_back(v);
        offsets.push_back({ 0.01f * static_cast<f32>(v + 1), 0.0f, 0.0f });
    }
    const character::MorphTarget target =
        character::makeMorphTarget("height", vertices, offsets, 10);
    CHECK(target.indices.empty());
    REQUIRE(target.deltas.size() == 30);
    CHECK(target.deltas[27] == 0); // vertex 9, untouched
    CHECK(target.deltas[24] == 32767); // vertex 8, the largest offset
}

TEST_CASE("morph pack survives a round trip byte for byte") {
    character::MorphPack pack;
    pack.vertexCount = 10;
    const vector<u32> sparse = { 1, 4 };
    const vector<Vec3> sparseOffsets = { { 0.1f, 0.0f, 0.0f },
                                         { 0.0f, -0.1f, 0.05f } };
    pack.targets.push_back(
        character::makeMorphTarget("a", sparse, sparseOffsets, 10));
    pack.targets.back().components = { "female", "young" };
    pack.targets.push_back(character::makeMorphTarget("empty", {}, {}, 10));

    vector<u8> first;
    character::encodeMorphPack(pack, first);
    const auto decoded = character::decodeMorphPack(first);
    REQUIRE(decoded.has_value());
    REQUIRE(decoded->targets.size() == 2);
    CHECK(decoded->targets[0].components.size() == 2);
    CHECK(decoded->targets[0].deltas == pack.targets[0].deltas);
    CHECK(decoded->targets[1].deltas.empty());

    vector<u8> second;
    character::encodeMorphPack(*decoded, second);
    CHECK(first == second);

    for (size_t size = 0; size < first.size(); ++size) {
        const std::span<const u8> cut { first.data(), size };
        CHECK_FALSE(character::decodeMorphPack(cut).has_value());
    }
}

// --- Baking ---------------------------------------------------------------------

namespace {

f32 component(const vector<std::pair<str, f32>>& components,
              std::string_view name) {
    for (const auto& [key, value] : components) {
        if (key == name) {
            return value;
        }
    }
    return -1.0f;
}

// One macro target per weight component and one detail target, each lifting
// vertex 2 (the head of the "tip" bone) by a different amount.
character::MorphPack samplePack() {
    character::MorphPack pack;
    pack.vertexCount = 4;
    const vector<u32> vertex = { 2 };
    const auto lift = [&](const char* name, f32 height) {
        const vector<Vec3> offset = { { 0.0f, height, 0.0f } };
        return character::makeMorphTarget(name, vertex, offset, 4);
    };
    pack.targets.push_back(lift("detail-up", 0.25f));
    pack.targets.push_back(lift("a-maxweight", 1.0f));
    pack.targets.back().components = { "a", "maxweight" };
    pack.targets.push_back(lift("a-minweight", -0.5f));
    pack.targets.back().components = { "a", "minweight" };
    return pack;
}

} // namespace

TEST_CASE("a macro axis shares 1 between the two ends of its stretch") {
    const character::CharacterBase base = sampleBase();
    character::CharacterShape shape;

    shape.axes = { { "weight", 0.25f } };
    auto components = character::macroComponents(base, shape);
    CHECK(component(components, "minweight") == doctest::Approx(0.5f));
    CHECK(component(components, "averageweight") == doctest::Approx(0.5f));
    CHECK(component(components, "maxweight") == doctest::Approx(0.0f));

    // On the border of the two stretches the value counts once.
    shape.axes = { { "weight", 0.5f } };
    components = character::macroComponents(base, shape);
    CHECK(component(components, "minweight") == doctest::Approx(0.0f));
    CHECK(component(components, "averageweight") == doctest::Approx(1.0f));
    CHECK(component(components, "maxweight") == doctest::Approx(0.0f));

    // No axis given: the middle, and an even share of the blend.
    components = character::macroComponents(base, {});
    CHECK(component(components, "averageweight") == doctest::Approx(1.0f));
    CHECK(component(components, "a") == doctest::Approx(0.5f));
    CHECK(component(components, "b") == doctest::Approx(0.5f));

    shape.blend = { { "a", 3.0f }, { "b", 1.0f } };
    components = character::macroComponents(base, shape);
    CHECK(component(components, "a") == doctest::Approx(0.75f));
    CHECK(component(components, "b") == doctest::Approx(0.25f));
}

TEST_CASE("a target weighs the product of its components, or its slider") {
    const character::CharacterBase base = sampleBase();
    const character::MorphPack pack = samplePack();
    character::CharacterShape shape;
    shape.axes = { { "weight", 1.0f } };
    shape.blend = { { "a", 1.0f }, { "b", 1.0f } };
    shape.details = { { "detail-up", 0.4f } };
    const vector<f32> weights = character::targetWeights(base, pack, shape);
    REQUIRE(weights.size() == 3);
    CHECK(weights[0] == doctest::Approx(0.4f)); // the slider
    CHECK(weights[1] == doctest::Approx(0.5f)); // a 0.5 x maxweight 1
    CHECK(weights[2] == doctest::Approx(0.0f)); // minweight 0
}

TEST_CASE("a baked bone is as long as the morphs made it") {
    const character::CharacterBase base = sampleBase();
    const character::MorphPack pack = samplePack();
    const character::MorphPack* packs[] = { &pack };

    const character::BakedCharacter neutral =
        character::bakeCharacter(base, packs, {});
    REQUIRE(neutral.skeleton.joints.size() == 2);
    // Grounded: the root's head (mean of vertices 0 and 1) is the origin.
    CHECK(neutral.skeleton.joints[0].bindPosition.x == doctest::Approx(0.0f));
    CHECK(neutral.positions[0].x == doctest::Approx(-0.5f));
    CHECK(neutral.skeleton.joints[1].parent == 0);
    CHECK(neutral.skeleton.joints[1].bindPosition.y == doctest::Approx(1.0f));

    character::CharacterShape shape;
    shape.details = { { "detail-up", 1.0f } };
    const character::BakedCharacter taller =
        character::bakeCharacter(base, packs, shape);
    CHECK(taller.skeleton.joints[1].bindPosition.y ==
          doctest::Approx(1.25f).epsilon(0.001));
    // The joint rests unrotated and its inverse bind undoes its position.
    const anim::Joint& tip = taller.skeleton.joints[1];
    CHECK(tip.bindRotation.w == doctest::Approx(1.0f));
    const Vec4 home = tip.inverseBind * Vec4 { -0.5f, 1.25f, 0.0f, 1.0f };
    CHECK(home.x == doctest::Approx(0.0f).epsilon(0.001));
    CHECK(home.y == doctest::Approx(0.0f).epsilon(0.001));
}

TEST_CASE("a baked mesh carries the base's skin, uvs and unit normals") {
    const character::CharacterBase base = sampleBase();
    const character::BakedCharacter baked =
        character::bakeCharacter(base, {}, {});
    REQUIRE(baked.mesh.vertices.size() == 5);
    CHECK(baked.mesh.indices == base.indices);
    CHECK(baked.sections.size() == 2);
    for (const render::SkinnedVertex& vertex : baked.mesh.vertices) {
        CHECK(glm::length(vertex.normal) == doctest::Approx(1.0f));
        CHECK(vertex.joints[1] == doctest::Approx(1.0f));
        CHECK(vertex.weights[0] == doctest::Approx(0.75f));
    }
    // The two render vertices of the seam are one base vertex: same place,
    // same normal, their own uv.
    CHECK(baked.mesh.vertices[1].position == baked.mesh.vertices[4].position);
    CHECK(baked.mesh.vertices[1].normal == baked.mesh.vertices[4].normal);
    CHECK(baked.mesh.vertices[4].uv.x == doctest::Approx(0.6f));
}

TEST_CASE("the same sliders bake the same bytes") {
    const character::CharacterBase base = sampleBase();
    const character::MorphPack pack = samplePack();
    const character::MorphPack* packs[] = { &pack };
    character::CharacterShape shape;
    shape.axes = { { "weight", 0.8f } };
    shape.details = { { "detail-up", 0.3f } };
    const auto first = character::bakeCharacter(base, packs, shape);
    const auto second = character::bakeCharacter(base, packs, shape);
    REQUIRE(first.mesh.vertices.size() == second.mesh.vertices.size());
    CHECK(std::memcmp(first.mesh.vertices.data(), second.mesh.vertices.data(),
                      first.mesh.vertices.size() *
                          sizeof(render::SkinnedVertex)) == 0);
}

TEST_CASE("a pack made for another base is skipped") {
    const character::CharacterBase base = sampleBase();
    character::MorphPack pack = samplePack();
    pack.vertexCount = 3;
    const character::MorphPack* packs[] = { &pack };
    character::CharacterShape shape;
    shape.details = { { "detail-up", 1.0f } };
    const auto baked = character::bakeCharacter(base, packs, shape);
    CHECK(baked.skeleton.joints[1].bindPosition.y == doctest::Approx(1.0f));
}

// These cases run on the cooked MakeHuman base (docs/PERSONNAGES.md §3.1)
// and are skipped where it is missing.
TEST_CASE("the cooked human base bakes a standing, symmetric adult") {
    const std::filesystem::path folder = "game/data/base/characters";
    if (!std::filesystem::exists(folder / "human.mchar")) {
        MESSAGE("cooked character base absent: case skipped");
        return;
    }
    const auto base = character::loadCharacterBase(folder / "human.mchar");
    const auto macro =
        character::loadMorphPack(folder / "human-macro.mmorph");
    const auto detail =
        character::loadMorphPack(folder / "human-detail.mmorph");
    REQUIRE(base.has_value());
    REQUIRE(macro.has_value());
    REQUIRE(detail.has_value());
    const character::MorphPack* packs[] = { &*macro, &*detail };

    // The weights of the targets that share one set of axes sum to 1.
    f32 universal = 0.0f;
    const vector<f32> weights =
        character::targetWeights(*base, *macro, {});
    for (size_t i = 0; i < macro->targets.size(); ++i) {
        if (macro->targets[i].name.starts_with("universal-")) {
            universal += weights[i];
        }
    }
    CHECK(universal == doctest::Approx(1.0f));

    const character::BakedCharacter average =
        character::bakeCharacter(*base, packs, {});
    const auto joint = [](const character::BakedCharacter& baked,
                          const char* name) {
        vector<Mat4> model;
        anim::Pose pose;
        anim::bindPose(baked.skeleton, pose);
        anim::modelMatrices(baked.skeleton, pose, model);
        const i32 index = baked.skeleton.findJoint(name);
        REQUIRE(index >= 0);
        return Vec3 { model[static_cast<size_t>(index)][3] };
    };
    f32 top = 0.0f;
    f32 bottom = 0.0f;
    for (const render::SkinnedVertex& vertex : average.mesh.vertices) {
        top = std::max(top, vertex.position.y);
        bottom = std::min(bottom, vertex.position.y);
    }
    CHECK(top > 1.5f);
    CHECK(top < 1.95f);
    CHECK(bottom > -0.03f); // the soles on the ground
    CHECK(joint(average, "pelvis").y > 0.8f);
    CHECK(joint(average, "head").y > joint(average, "neck_01").y);

    // The curvature the skin shading reads: within range, low over most
    // of the body, high somewhere (a nose, an ear, a fingertip).
    vector<f32> curvature;
    for (const render::SkinnedVertex& vertex : average.mesh.vertices) {
        CHECK(vertex.color.x >= 0.0f);
        CHECK(vertex.color.x <= 1.0f);
        curvature.push_back(vertex.color.x);
    }
    std::sort(curvature.begin(), curvature.end());
    // Most vertices sit on the face and the hands, where the mesh is
    // dense and the surface bends: the flat of the body is the low end.
    CHECK(curvature[curvature.size() / 10] < 0.15f);
    CHECK(curvature.back() > 0.6f);
    MESSAGE("curvature: 10% ", curvature[curvature.size() / 10], ", median ",
            curvature[curvature.size() / 2], ", 90% ",
            curvature[curvature.size() * 9 / 10]);

    // Left and right mirror each other, vertices and joints alike.
    f32 worst = 0.0f;
    for (size_t v = 0; v < average.positions.size(); ++v) {
        const Vec3 twin = average.positions[base->mirror[v]];
        const Vec3 here = average.positions[v];
        worst = std::max(worst, glm::length(Vec3 { -twin.x, twin.y, twin.z } -
                                            here));
    }
    CHECK(worst < 0.002f);
    const Vec3 left = joint(average, "hand_l");
    const Vec3 right = joint(average, "hand_r");
    CHECK(left.x == doctest::Approx(-right.x).epsilon(0.01));
    CHECK(left.y == doctest::Approx(right.y).epsilon(0.01));

    // The height axis makes longer bones, not scaled ones.
    character::CharacterShape tall;
    tall.axes = { { "height", 1.0f } };
    const character::BakedCharacter taller =
        character::bakeCharacter(*base, packs, tall);
    CHECK(joint(taller, "head").y > joint(average, "head").y + 0.05f);
    const f32 thigh = glm::length(joint(average, "calf_l") -
                                  joint(average, "thigh_l"));
    const f32 longerThigh = glm::length(joint(taller, "calf_l") -
                                        joint(taller, "thigh_l"));
    CHECK(longerThigh > thigh * 1.03f);
    for (const anim::Joint& bone : taller.skeleton.joints) {
        CHECK(bone.bindScale == Vec3 { 1.0f });
    }
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) {
        (void)character::bakeCharacter(*base, packs, tall);
    }
    const f64 bakeMs = std::chrono::duration<f64, std::milli>(
                           std::chrono::steady_clock::now() - started)
                           .count() / 10.0;
    MESSAGE("one bake: ", bakeMs, " ms");
    MESSAGE("average adult: ", top, " m tall, pelvis at ",
            joint(average, "pelvis").y, " m; tallest: head joint at ",
            joint(taller, "head").y, " m");
}

// The Quaternius rig rests in an A pose with rotated joints; the baked
// human rests in its own pose with unrotated ones. Same names, bar two.
TEST_CASE("Quaternius clips keep their bone directions on the baked human") {
    const std::filesystem::path folder = "game/data/base/characters";
    const std::filesystem::path rig = "game/data/base/models/UAL1_Standard.glb";
    if (!std::filesystem::exists(folder / "human.mchar") ||
        !std::filesystem::exists(rig)) {
        MESSAGE("cooked character base or UAL rig absent: case skipped");
        return;
    }
    const auto base = character::loadCharacterBase(folder / "human.mchar");
    const auto macro = character::loadMorphPack(folder / "human-macro.mmorph");
    REQUIRE(base.has_value());
    REQUIRE(macro.has_value());
    const character::MorphPack* packs[] = { &*macro };
    const character::BakedCharacter human =
        character::bakeCharacter(*base, packs, {});
    const auto source = anim::loadGltfSkeleton(rig);
    REQUIRE(source.has_value());
    const auto clips = anim::loadGltfAnimations(rig, *source);

    anim::RetargetMap map;
    for (const anim::Joint& joint : human.skeleton.joints) {
        str from = joint.name;
        if (from == "Root") {
            from = "root";
        } else if (from == "head") {
            from = "Head";
        }
        map.bones.emplace_back(from, joint.name);
    }
    const i32 hips = anim::retargetHips(*source, human.skeleton, map);
    REQUIRE(hips >= 0);
    CHECK(human.skeleton.joints[static_cast<size_t>(hips)].name == "pelvis");

    const auto positions = [](const anim::Skeleton& skeleton,
                              const anim::AnimClip& clip, f32 time) {
        anim::Pose pose;
        anim::bindPose(skeleton, pose);
        anim::samplePose(clip, time, pose);
        vector<Mat4> matrices;
        anim::modelMatrices(skeleton, pose, matrices);
        vector<Vec3> out;
        for (const Mat4& matrix : matrices) {
            out.emplace_back(matrix[3]);
        }
        return out;
    };
    // Bones with one child: the ones whose direction the clip must keep.
    const std::pair<const char*, const char*> bones[] = {
        { "thigh_l", "calf_l" },       { "calf_l", "foot_l" },
        { "thigh_r", "calf_r" },       { "calf_r", "foot_r" },
        { "upperarm_l", "lowerarm_l" }, { "lowerarm_l", "hand_l" },
        { "upperarm_r", "lowerarm_r" }, { "lowerarm_r", "hand_r" },
        { "clavicle_l", "upperarm_l" }, { "spine_01", "spine_02" },
        { "foot_l", "ball_l" },
    };
    f32 worst = 1.0f;
    u32 checkedClips = 0;
    for (const anim::GltfClip& named : clips) {
        if (named.name != "Walk_Loop" && named.name != "Sitting_Idle_Loop" &&
            named.name != "Sword_Attack" && named.name != "Roll") {
            continue;
        }
        ++checkedClips;
        const anim::AnimClip retargeted = anim::retargetClip(
            *source, named.clip, human.skeleton, map);
        for (int step = 0; step <= 8; ++step) {
            const f32 time = named.clip.duration * static_cast<f32>(step) / 8.0f;
            const auto from = positions(*source, named.clip, time);
            const auto to = positions(human.skeleton, retargeted, time);
            for (const auto& [head, tail] : bones) {
                const Vec3 wanted = glm::normalize(
                    from[static_cast<size_t>(source->findJoint(tail))] -
                    from[static_cast<size_t>(source->findJoint(head))]);
                const Vec3 got = glm::normalize(
                    to[static_cast<size_t>(human.skeleton.findJoint(tail))] -
                    to[static_cast<size_t>(human.skeleton.findJoint(head))]);
                worst = std::min(worst, glm::dot(wanted, got));
            }
            // The pelvis rides at the same share of its rest height.
            const f32 sourceRest = positions(*source, {}, 0.0f)[
                static_cast<size_t>(source->findJoint("pelvis"))].y;
            const f32 ownRest = positions(human.skeleton, {}, 0.0f)[
                static_cast<size_t>(hips)].y;
            CHECK(to[static_cast<size_t>(hips)].y / ownRest ==
                  doctest::Approx(
                      from[static_cast<size_t>(source->findJoint("pelvis"))].y /
                      sourceRest).epsilon(0.01));
        }
    }
    CHECK(checkedClips == 4);
    CHECK(worst > 0.999f);
    MESSAGE("worst bone direction match over 4 clips: ", worst);
}

// --- Forms -> shape -------------------------------------------------------------

namespace {

constexpr const char* kSliderPlugin = R"(
[plugin]
id = "00000000-0000-4000-8000-0000000000a0"
name = "sliders"

[[records]]
form = "00000000-0000-4000-8000-0000000000a1"
type = "MorphSliderForm"
new = true
[records.fields]
editorId = "SliderNose"
category = "nose"
negative = "nose-decr"
positive = "nose-incr"

[[records]]
form = "00000000-0000-4000-8000-0000000000a2"
type = "MorphSliderForm"
new = true
[records.fields]
editorId = "SliderArm"
category = "arms"
negative = "l-arm-decr"
positive = "l-arm-incr"
negativeRight = "r-arm-decr"
positiveRight = "r-arm-incr"

[[records]]
form = "00000000-0000-4000-8000-0000000000a3"
type = "MorphSliderForm"
new = true
[records.fields]
editorId = "SliderWeight"
category = "macro"
kind = "axis"
axis = "weight"
minValue = 0.0
maxValue = 1.0
defaultValue = 0.5

[[records]]
form = "00000000-0000-4000-8000-0000000000b0"
type = "AppearanceForm"
new = true
[records.fields]
editorId = "Hero"
character = "00000000-0000-4000-8000-0000000000c0"
skinTint = [0.8, 0.6, 0.5, 1.0]

[[records]]
form = "00000000-0000-4000-8000-0000000000b1"
type = "AppearanceMorphForm"
new = true
[records.fields]
parent = "00000000-0000-4000-8000-0000000000b0"
slider = "00000000-0000-4000-8000-0000000000a1"
value = -0.5

[[records]]
form = "00000000-0000-4000-8000-0000000000b2"
type = "AppearanceMorphForm"
new = true
[records.fields]
parent = "00000000-0000-4000-8000-0000000000b0"
slider = "00000000-0000-4000-8000-0000000000a2"
value = 0.25
valueRight = -4.0
)";

// A mod: one more slider, the hero's nose retuned, and a value for the new
// slider — three records, no file of the base game touched.
constexpr const char* kSliderMod = R"(
[plugin]
id = "00000000-0000-4000-8000-0000000000d0"
name = "more-sliders"
dependencies = ["00000000-0000-4000-8000-0000000000a0"]

[[records]]
form = "00000000-0000-4000-8000-0000000000d1"
type = "MorphSliderForm"
new = true
[records.fields]
editorId = "SliderJaw"
category = "chin"
positive = "jaw-wide"
minValue = 0.0

[[records]]
form = "00000000-0000-4000-8000-0000000000b1"
type = "AppearanceMorphForm"
[records.fields]
value = 0.75

[[records]]
form = "00000000-0000-4000-8000-0000000000d2"
type = "AppearanceMorphForm"
new = true
[records.fields]
parent = "00000000-0000-4000-8000-0000000000b0"
slider = "00000000-0000-4000-8000-0000000000d1"
value = 1.0
)";

f32 weightOf(const vector<std::pair<str, f32>>& list, std::string_view name) {
    for (const auto& [key, value] : list) {
        if (key == name) {
            return value;
        }
    }
    return -1.0f;
}

} // namespace

TEST_CASE("an appearance's sliders become the shape of its character") {
    data::FormTypeRegistry types;
    gameplay::registerCharacterFormTypes(types);
    const auto base = data::parsePluginToml(kSliderPlugin, types, "sliders");
    REQUIRE(base.has_value());
    data::FormDatabase forms;
    data::resolve({ &*base }, types, forms);
    const auto* hero = forms.find<gameplay::AppearanceForm>(
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000b0"));
    REQUIRE(hero != nullptr);

    const character::CharacterShape shape =
        world::resolveCharacterShape(forms, *hero);
    // Below zero the slider weighs its negative target.
    CHECK(weightOf(shape.details, "nose-decr") == doctest::Approx(0.5f));
    CHECK(weightOf(shape.details, "nose-incr") == doctest::Approx(-1.0f));
    // A sided slider: each side its own value, clamped to the range.
    CHECK(weightOf(shape.details, "l-arm-incr") == doctest::Approx(0.25f));
    CHECK(weightOf(shape.details, "r-arm-decr") == doctest::Approx(1.0f));
    // A slider the appearance leaves alone sits at its default.
    CHECK(weightOf(shape.axes, "weight") == doctest::Approx(0.5f));

    const world::CharacterDraft draft = world::draftOf(forms, *hero);
    CHECK(draft.values.size() == 2);
    CHECK(draft.skinTint.r == doctest::Approx(0.8f));
    // The base it names is no record here: no look to draw.
    CHECK_FALSE(world::resolveCharacterLook(forms, *hero).has_value());
}

TEST_CASE("a mod adds a slider and retunes a value, field by field") {
    data::FormTypeRegistry types;
    gameplay::registerCharacterFormTypes(types);
    const auto base = data::parsePluginToml(kSliderPlugin, types, "sliders");
    const auto mod = data::parsePluginToml(kSliderMod, types, "more");
    REQUIRE(base.has_value());
    REQUIRE(mod.has_value());
    data::FormDatabase forms;
    data::resolve({ &*base, &*mod }, types, forms);
    const auto* hero = forms.find<gameplay::AppearanceForm>(
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000b0"));
    REQUIRE(hero != nullptr);

    const character::CharacterShape shape =
        world::resolveCharacterShape(forms, *hero);
    CHECK(weightOf(shape.details, "nose-incr") == doctest::Approx(0.75f));
    CHECK(weightOf(shape.details, "nose-decr") == doctest::Approx(-1.0f));
    CHECK(weightOf(shape.details, "jaw-wide") == doctest::Approx(1.0f));
    // The other value of the base game is untouched.
    CHECK(weightOf(shape.details, "l-arm-incr") == doctest::Approx(0.25f));

    // A draft naming a slider no plugin holds any more is still a shape.
    world::CharacterDraft draft = world::draftOf(forms, *hero);
    draft.values[core::Guid { 1, 2 }] = { 1.0f, 1.0f };
    CHECK(world::shapeOf(forms, draft).details.size() ==
          shape.details.size());
}

TEST_CASE("a target file fits the base or is refused") {
    constexpr const char* kTarget =
        "# a target for MakeHuman\n"
        "3 0 .5 0\n"
        "1 -.2 0 0\n"
        "\n"
        "3 0 1 0\n"; // the vertex again: the last line wins
    const auto target = character::parseTargetText(kTarget, "lift", 4);
    REQUIRE(target.has_value());
    REQUIRE(target->indices.size() == 2);
    CHECK(target->indices[0] == 1);
    CHECK(target->indices[1] == 3);
    // Decimetres in the file, metres in the target.
    CHECK(static_cast<f32>(target->deltas[4]) * target->scale ==
          doctest::Approx(0.1f).epsilon(0.001));
    CHECK(static_cast<f32>(target->deltas[0]) * target->scale ==
          doctest::Approx(-0.02f).epsilon(0.001));

    // Sculpted on a mesh with more vertices than this base.
    CHECK_FALSE(character::parseTargetText(kTarget, "lift", 3).has_value());
    CHECK_FALSE(
        character::parseTargetText("2 0.1 oops 0\n", "bad", 4).has_value());
    // Comments and blank lines only: a target that moves nothing.
    const auto empty = character::parseTargetText("# nothing\n\n", "none", 4);
    REQUIRE(empty.has_value());
    CHECK(empty->deltas.empty());
}

TEST_CASE("a draft written as records reads back the same") {
    data::FormTypeRegistry types;
    gameplay::registerCharacterFormTypes(types);
    const auto base = data::parsePluginToml(kSliderPlugin, types, "sliders");
    REQUIRE(base.has_value());
    data::FormDatabase forms;
    data::resolve({ &*base }, types, forms);

    const core::Guid nose =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000a1");
    const core::Guid arm =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000a2");
    const core::Guid weight =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000a3");
    world::CharacterDraft draft;
    draft.character =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000c0");
    draft.values[nose] = { 0.3f, 0.3f };
    draft.values[arm] = { -0.2f, 0.6f };
    draft.values[weight] = { 0.5f, 0.5f }; // its default: not written
    draft.skinTint = { 0.7f, 0.5f, 0.4f, 1.0f };
    draft.eyeTint = { 0.2f, 0.4f, 0.3f, 1.0f };

    // The player's look, or a preset: a plugin layered over the game's.
    data::Plugin layer;
    layer.id = core::Guid { 7, 7 };
    layer.name = "look";
    const core::Guid lookId { 9, 9 };
    layer.records = world::recordsOf(forms, draft, lookId, "MyLook");
    CHECK(layer.records.size() == 3); // the appearance and two values

    // Through the text form too: what a shared preset file goes through.
    const str text = data::writePluginToml(layer, types);
    const auto reread = data::parsePluginToml(text, types, "look");
    REQUIRE(reread.has_value());
    data::FormDatabase layered;
    data::resolve({ &*base, &*reread }, types, layered);

    const auto* look = layered.find<gameplay::AppearanceForm>(lookId);
    REQUIRE(look != nullptr);
    CHECK(look->editorId == "MyLook");
    const world::CharacterDraft back = world::draftOf(layered, *look);
    CHECK(back.character == draft.character);
    CHECK(back.values.size() == 2);
    CHECK(back.values.at(nose).value == doctest::Approx(0.3f));
    CHECK(back.values.at(arm).value == doctest::Approx(-0.2f));
    CHECK(back.values.at(arm).valueRight == doctest::Approx(0.6f));
    CHECK(back.skinTint.g == doctest::Approx(0.5f));
    CHECK(back.eyeTint.b == doctest::Approx(0.3f));
    // Same shape either way.
    const auto before = world::shapeOf(forms, draft);
    const auto after = world::shapeOf(layered, back);
    CHECK(weightOf(after.details, "nose-incr") ==
          doctest::Approx(weightOf(before.details, "nose-incr")));
    CHECK(weightOf(after.details, "r-arm-incr") == doctest::Approx(0.6f));

    // Written twice, the same records under the same guids.
    const auto again = world::recordsOf(forms, draft, lookId, "MyLook");
    REQUIRE(again.size() == layer.records.size());
    for (size_t i = 0; i < again.size(); ++i) {
        CHECK(again[i].formId == layer.records[i].formId);
    }
}

TEST_CASE("the player's look rides in the save layer and points the actor at it") {
    data::FormTypeRegistry types;
    gameplay::registerCharacterFormTypes(types);
    data::registerCoreFormTypes(types);
    constexpr const char* kActor = R"(
[plugin]
id = "00000000-0000-4000-8000-0000000000e0"
name = "actors"

[[records]]
form = "00000000-0000-4000-8000-0000000000e1"
type = "ActorForm"
new = true
[records.fields]
editorId = "Player"
displayName = "The Adventurer"
)";
    const auto base = data::parsePluginToml(kSliderPlugin, types, "sliders");
    const auto actors = data::parsePluginToml(kActor, types, "actors");
    REQUIRE(base.has_value());
    REQUIRE(actors.has_value());
    data::FormDatabase forms;
    data::resolve({ &*base, &*actors }, types, forms);
    const core::Guid player =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000e1");
    const core::Guid nose =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000a1");

    world::CharacterDraft draft;
    draft.values[nose] = { -0.8f, -0.8f };
    data::Plugin save;
    save.id = core::Guid { 5, 5 };
    save.name = "save";
    save.records = world::playerLookRecords(forms, draft, player);

    data::FormDatabase loaded;
    data::resolve({ &*base, &*actors, &save }, types, loaded);
    const auto* actor = loaded.find<data::ActorForm>(player);
    REQUIRE(actor != nullptr);
    CHECK(actor->appearance == world::kPlayerAppearanceId);
    CHECK(actor->displayName == "The Adventurer"); // one field patched only
    const auto* look =
        loaded.find<gameplay::AppearanceForm>(world::kPlayerAppearanceId);
    REQUIRE(look != nullptr);
    CHECK(world::draftOf(loaded, *look).values.at(nose).value ==
          doctest::Approx(-0.8f));
}

TEST_CASE("a varied draft is the same for a seed and keeps what was set") {
    data::FormTypeRegistry types;
    gameplay::registerCharacterFormTypes(types);
    const auto base = data::parsePluginToml(kSliderPlugin, types, "sliders");
    REQUIRE(base.has_value());
    data::FormDatabase forms;
    data::resolve({ &*base }, types, forms);
    const core::Guid nose =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000a1");
    const core::Guid arm =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000a2");
    const core::Guid weight =
        *core::Guid::fromString("00000000-0000-4000-8000-0000000000a3");

    world::CharacterDraft first;
    first.values[nose] = { 0.9f, 0.9f };
    world::CharacterDraft second = first;
    world::CharacterDraft other = first;
    world::varyDraft(forms, first, 0.7f, 42);
    world::varyDraft(forms, second, 0.7f, 42);
    world::varyDraft(forms, other, 0.7f, 43);

    CHECK(first.values.at(nose).value == doctest::Approx(0.9f)); // kept
    REQUIRE(first.values.contains(arm));
    REQUIRE(first.values.contains(weight));
    CHECK(first.values.at(arm).value == second.values.at(arm).value);
    CHECK(first.values.at(weight).value == second.values.at(weight).value);
    CHECK(first.values.at(weight).value != other.values.at(weight).value);
    // Within the sliders' ranges, and off their defaults.
    CHECK(first.values.at(weight).value >= 0.0f);
    CHECK(first.values.at(weight).value <= 1.0f);
    CHECK(first.values.at(weight).value != doctest::Approx(0.5f));
    CHECK(std::abs(first.values.at(arm).value) <= 0.7f * 0.4f + 1.0e-5f);

    // Setting one more slider does not move the draws of the others.
    world::CharacterDraft withArm;
    withArm.values[nose] = { 0.9f, 0.9f };
    withArm.values[arm] = { 0.1f, 0.1f };
    world::varyDraft(forms, withArm, 0.7f, 42);
    CHECK(withArm.values.at(weight).value == first.values.at(weight).value);

    // No variation, no draw.
    world::CharacterDraft still;
    world::varyDraft(forms, still, 0.0f, 42);
    CHECK(still.values.empty());
}

// --- Fitted parts ----------------------------------------------------------------

namespace {

// A two-triangle card bound to the sample base: its first vertex sits on
// base vertex 2, the others hang off the triangle (0, 1, 2) with offsets
// measured in decimetres, as MakeHuman writes them.
constexpr const char* kCardMhclo =
    "# a card\n"
    "name card\n"
    "obj_file card.obj\n"
    "x_scale 0 1 10.0\n"
    "y_scale 0 2 10.0\n"
    "z_depth 50\n"
    "verts 0\n"
    "material card.mhmat\n"
    "2\n"
    "0 1 2 0.5 0.5 0.0 0.0 1.0 0.0\n"
    "0 1 2 0.0 0.0 1.0 2.0 0.0 0.0\n"
    "0 1 2 1.0 0.0 0.0 0.0 0.0 0.5\n"
    "\n"
    "delete_verts\n"
    " 0 - 1 3\n";
constexpr const char* kCardObj =
    "v 0 0 0\nv 0 0 0\nv 0 0 0\nv 0 0 0\n"
    "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.5 0.5\n"
    "f 1/1 2/2 3/3 4/4\n"
    "f 1/5 2/2 3/3\n";

} // namespace

TEST_CASE("a MakeHuman fitted asset reads as a part") {
    const auto part = character::parseFittedPart(kCardMhclo, kCardObj);
    REQUIRE(part.has_value());
    REQUIRE(part->vertices.size() == 4);
    CHECK(part->vertices[0].base[0] == 2); // the exact-match line
    CHECK(part->vertices[1].weights[1] == doctest::Approx(0.5f));
    CHECK(part->vertices[1].offset.y == doctest::Approx(0.1f)); // dm -> m
    CHECK(part->scale[0].reference == doctest::Approx(1.0f));
    CHECK(part->scale[2].reference == doctest::Approx(0.0f)); // no z_scale
    // A quad and a triangle; vertex 1 carries two UVs, so five are drawn.
    CHECK(part->indices.size() == 9);
    CHECK(part->renderVertex.size() == 5);
    REQUIRE(part->hidden.size() == 2);
    CHECK(part->hidden[0] == std::pair<u32, u32> { 0, 1 });
    CHECK(part->hidden[1] == std::pair<u32, u32> { 3, 3 });

    // A mesh of another vertex count is not this binding's.
    CHECK_FALSE(character::parseFittedPart(kCardMhclo, "v 0 0 0\nf 1 1 1\n")
                    .has_value());

    vector<u8> first;
    character::encodeFittedPart(*part, first);
    const auto decoded = character::decodeFittedPart(first, 4);
    REQUIRE(decoded.has_value());
    vector<u8> second;
    character::encodeFittedPart(*decoded, second);
    CHECK(first == second);
    // Bound to vertices this base does not have.
    CHECK_FALSE(character::decodeFittedPart(first, 2).has_value());
    for (size_t size = 0; size < first.size(); ++size) {
        const std::span<const u8> cut { first.data(), size };
        CHECK_FALSE(character::decodeFittedPart(cut).has_value());
    }
}

TEST_CASE("a part follows the base, its offsets growing with it") {
    const auto part = character::parseFittedPart(kCardMhclo, kCardObj);
    REQUIRE(part.has_value());
    const character::CharacterBase base = sampleBase();

    vector<Vec3> fitted;
    character::fitPart(*part, base.positions, fitted);
    REQUIRE(fitted.size() == 4);
    CHECK(fitted[0] == base.positions[2]);
    // Midway between vertices 0 and 1, lifted by the offset.
    CHECK(fitted[1].x == doctest::Approx(0.5f));
    CHECK(fitted[1].y == doctest::Approx(0.1f));

    // The base twice as wide: the x offsets double, the y ones do not.
    vector<Vec3> wide = base.positions;
    for (Vec3& position : wide) {
        position.x *= 2.0f;
    }
    character::fitPart(*part, wide, fitted);
    CHECK(fitted[2].x == doctest::Approx(wide[2].x + 0.4f));
    CHECK(fitted[1].y == doctest::Approx(0.1f));
}

TEST_CASE("a baked character carries its parts as sections, skinned like the base") {
    const auto part = character::parseFittedPart(kCardMhclo, kCardObj);
    REQUIRE(part.has_value());
    const character::CharacterBase base = sampleBase();
    const character::BakedPart parts[] = { { &*part, "part:hair" } };
    const character::BakedCharacter baked =
        character::bakeCharacter(base, {}, {}, parts);

    REQUIRE(baked.sections.size() == 3);
    const character::Section& hair = baked.sections.back();
    CHECK(hair.name == "part:hair");
    CHECK(hair.indexCount == 9);
    CHECK(hair.firstIndex == base.indices.size());
    CHECK(baked.mesh.vertices.size() == 5 + 5);
    // The part's indices point into its own vertices, after the base's.
    for (u32 i = hair.firstIndex; i < hair.firstIndex + hair.indexCount; ++i) {
        CHECK(baked.mesh.indices[i] >= 5);
    }
    // Every base vertex of the sample weighs bone 0 at 0.75: so does the part.
    const render::SkinnedVertex& vertex = baked.mesh.vertices[5];
    CHECK(vertex.weights[0] == doctest::Approx(0.75f));
    CHECK(vertex.joints[0] == doctest::Approx(0.0f));
    CHECK(vertex.weights[0] + vertex.weights[1] + vertex.weights[2] +
              vertex.weights[3] == doctest::Approx(1.0f));
}

TEST_CASE("an appearance wears what it names, or what suits its sliders") {
    data::FormTypeRegistry types;
    gameplay::registerCharacterFormTypes(types);
    constexpr const char* kWear = R"(
[plugin]
id = "00000000-0000-4000-8000-0000000000f0"
name = "wear"

[[records]]
form = "00000000-0000-4000-8000-0000000000c0"
type = "CharacterBaseForm"
new = true
[records.fields]
base = "00000000-0000-4000-8000-0000000000c1"

[[records]]
form = "00000000-0000-4000-8000-0000000000f1"
type = "MorphSliderForm"
new = true
[records.fields]
kind = "axis"
axis = "gender"
minValue = 0.0
defaultValue = 0.5

[[records]]
form = "00000000-0000-4000-8000-0000000000f2"
type = "CharacterMaterialForm"
new = true
[records.fields]
parent = "00000000-0000-4000-8000-0000000000c0"
slot = "skin"
displayName = "Young woman"
albedo = "00000000-0000-4000-8000-000000000a01"
gender = 0.0

[[records]]
form = "00000000-0000-4000-8000-0000000000f3"
type = "CharacterMaterialForm"
new = true
[records.fields]
parent = "00000000-0000-4000-8000-0000000000c0"
slot = "skin"
displayName = "Old man"
albedo = "00000000-0000-4000-8000-000000000a02"
gender = 1.0
age = 0.75

[[records]]
form = "00000000-0000-4000-8000-0000000000f4"
type = "CharacterPartForm"
new = true
[records.fields]
parent = "00000000-0000-4000-8000-0000000000c0"
slot = "eyebrows"
displayName = "Brows"
mesh = "00000000-0000-4000-8000-000000000b01"
tinted = true

[[records]]
form = "00000000-0000-4000-8000-0000000000f5"
type = "CharacterPartForm"
new = true
[records.fields]
parent = "00000000-0000-4000-8000-0000000000c0"
slot = "hair"
displayName = "Long"
mesh = "00000000-0000-4000-8000-000000000b02"
twoSided = true
)";
    const auto plugin = data::parsePluginToml(kWear, types, "wear");
    REQUIRE(plugin.has_value());
    data::FormDatabase forms;
    data::resolve({ &*plugin }, types, forms);
    const auto guid = [](const char* text) {
        return *core::Guid::fromString(text);
    };
    const core::Guid gender = guid("00000000-0000-4000-8000-0000000000f1");

    world::CharacterDraft draft;
    draft.character = guid("00000000-0000-4000-8000-0000000000c0");
    draft.values[gender] = { 0.9f, 0.9f };
    auto look = world::lookOf(forms, draft);
    REQUIRE(look.has_value());
    // A man: the man's skin. No hair named: none worn. Eyebrows: the first.
    CHECK(look->skinTexture == guid("00000000-0000-4000-8000-000000000a02"));
    REQUIRE(look->parts.size() == 1);
    CHECK(look->parts[0].slot == "eyebrows");
    CHECK(look->parts[0].tinted);

    draft.values[gender] = { 0.1f, 0.1f };
    draft.hair = guid("00000000-0000-4000-8000-0000000000f5");
    look = world::lookOf(forms, draft);
    REQUIRE(look.has_value());
    CHECK(look->skinTexture == guid("00000000-0000-4000-8000-000000000a01"));
    REQUIRE(look->parts.size() == 2);
    CHECK(look->parts[1].slot == "hair");
    CHECK(look->parts[1].twoSided);

    // A named skin wins over the suited one, and rides in the records.
    draft.skin = guid("00000000-0000-4000-8000-0000000000f3");
    look = world::lookOf(forms, draft);
    CHECK(look->skinTexture == guid("00000000-0000-4000-8000-000000000a02"));
    const auto records = world::recordsOf(forms, draft, core::Guid { 3, 3 }, "L");
    data::Plugin layer;
    layer.id = core::Guid { 4, 4 };
    layer.records = records;
    data::FormDatabase layered;
    data::resolve({ &*plugin, &layer }, types, layered);
    const auto* saved =
        layered.find<gameplay::AppearanceForm>(core::Guid { 3, 3 });
    REQUIRE(saved != nullptr);
    CHECK(saved->hair == draft.hair);
    CHECK(saved->skin == draft.skin);

    CHECK(world::wearChoices(forms, draft.character, "skin").size() == 2);
    CHECK(world::wearChoices(forms, draft.character, "hair").size() == 1);
    CHECK(world::wearSlot(draft, "nothing") == nullptr);

    // An instance of a varied appearance gets brows, and maybe hair.
    world::CharacterDraft varied;
    varied.character = draft.character;
    world::varyDraft(forms, varied, 0.7f, 99);
    CHECK(varied.eyebrows == guid("00000000-0000-4000-8000-0000000000f4"));
    world::CharacterDraft again;
    again.character = draft.character;
    world::varyDraft(forms, again, 0.7f, 99);
    CHECK(again.hair == varied.hair);
    CHECK(again.hairTint == varied.hairTint);
}

// What a player sees of a bad mix is feet: planted ones that skate. The base
// game's own gaits, at the speeds adventure.toml gives them.
TEST_CASE("walk, jog and sprint mix without the feet skating") {
    const std::filesystem::path rig = "game/data/base/models/UAL1_Standard.glb";
    if (!std::filesystem::exists(rig)) {
        MESSAGE("UAL rig absent: case skipped");
        return;
    }
    const auto skeleton = anim::loadGltfSkeleton(rig);
    REQUIRE(skeleton.has_value());
    const auto clips = anim::loadGltfAnimations(rig, *skeleton);
    const auto desc = [&](bool inStep) {
        anim::GraphDesc out;
        anim::GraphState moving;
        const std::pair<const char*, f32> gaits[] = {
            { "Walk_Loop", 0.98f }, { "Jog_Fwd_Loop", 5.5f },
            { "Sprint_Loop", 8.5f }
        };
        for (const auto& [name, speed] : gaits) {
            for (const anim::GltfClip& named : clips) {
                if (named.name == name) {
                    moving.gaits.push_back(
                        { static_cast<u32>(out.clips.size()), speed,
                          inStep ? anim::gaitPhase(*skeleton, named.clip)
                                 : 0.0f });
                    out.clips.push_back(named.clip);
                    break;
                }
            }
        }
        out.states = { moving };
        return out;
    };
    // The mean slip of a foot while it is on the ground, as a share of the
    // speed.
    const auto gauge = [&](const anim::GraphDesc& graph, f32 speed) {
        anim::GraphInstance instance { graph };
        constexpr f32 dt = 1.0f / 240.0f;
        const size_t balls[2] = {
            static_cast<size_t>(skeleton->findJoint("ball_l")),
            static_cast<size_t>(skeleton->findJoint("ball_r"))
        };
        vector<std::array<Vec3, 2>> feet;
        vector<Mat4> model;
        for (int i = 0; i < 480; ++i) {
            instance.update(dt, speed);
            anim::Pose pose;
            anim::bindPose(*skeleton, pose);
            instance.evaluate(pose);
            anim::modelMatrices(*skeleton, pose, model);
            feet.push_back({ Vec3 { model[balls[0]][3] },
                             Vec3 { model[balls[1]][3] } });
        }
        f32 ground = 1.0e9f;
        for (const auto& pair : feet) {
            ground = std::min({ ground, pair[0].y, pair[1].y });
        }
        f32 slip = 0.0f;
        int planted = 0;
        for (size_t i = 1; i < feet.size(); ++i) {
            for (int side = 0; side < 2; ++side) {
                if (feet[i][side].y < ground + 0.025f) {
                    slip += std::abs(
                        (feet[i][side].z - feet[i - 1][side].z) / dt + speed);
                    ++planted;
                }
            }
        }
        return slip / static_cast<f32>(std::max(planted, 1)) / speed;
    };
    const anim::GraphDesc inStep = desc(true);
    const anim::GraphDesc asTheyCome = desc(false);
    REQUIRE(inStep.states[0].gaits.size() == 3);
    for (const f32 speed : { 0.98f, 1.8f, 2.5f, 3.5f, 5.0f, 7.0f, 10.0f }) {
        const f32 slip = gauge(inStep, speed);
        const f32 outOfStep = gauge(asTheyCome, speed);
        MESSAGE(speed, " m/s: slip ", slip, ", out of step ", outOfStep);
        CHECK(slip < 0.16f);
        CHECK(slip < outOfStep + 0.02f);
    }
}

TEST_CASE("each gait of the base game is heard twice a cycle, as a foot "
          "takes the weight") {
    const std::filesystem::path rig = "game/data/base/models/UAL1_Standard.glb";
    if (!std::filesystem::exists(rig)) {
        MESSAGE("UAL rig absent: case skipped");
        return;
    }
    const auto skeleton = anim::loadGltfSkeleton(rig);
    REQUIRE(skeleton.has_value());
    const auto clips = anim::loadGltfAnimations(rig, *skeleton);
    for (const str name : { "Walk_Loop", "Jog_Fwd_Loop", "Sprint_Loop",
                            "Crouch_Fwd_Loop" }) {
        CAPTURE(name);
        const auto clip =
            std::find_if(clips.begin(), clips.end(),
                         [&](const anim::GltfClip& c) { return c.name == name; });
        REQUIRE(clip != clips.end());
        const f32 cycle = clip->clip.duration;
        const auto ankles = [&](f32 time) {
            anim::Pose pose;
            vector<Mat4> model;
            anim::bindPose(*skeleton, pose);
            anim::samplePose(clip->clip, std::fmod(time, cycle), pose);
            anim::modelMatrices(*skeleton, pose, model);
            const auto at = [&](const char* joint) {
                return Vec3 { model[static_cast<size_t>(
                    skeleton->findJoint(joint))][3] };
            };
            return std::array<Vec3, 2> { at("foot_l"), at("foot_r") };
        };
        const vector<f32> falls = anim::footfalls(*skeleton, clip->clip);
        REQUIRE(falls.size() == 2);
        CHECK((falls[1] - falls[0]) / cycle ==
              doctest::Approx(0.5f).epsilon(0.12));
        // The foot swung forward until then; from there on it goes back
        // under the body, as the ground does.
        size_t landed[2];
        for (int i = 0; i < 2; ++i) {
            const auto now = ankles(falls[i]);
            landed[i] = now[0].y < now[1].y ? 0 : 1;
            const auto then = ankles(falls[i] + 0.2f * cycle);
            CHECK(now[landed[i]].z - now[1 - landed[i]].z > 0.1f);
            CHECK(then[landed[i]].z < now[landed[i]].z - 0.02f);
        }
        CHECK(landed[0] != landed[1]);
    }
}
