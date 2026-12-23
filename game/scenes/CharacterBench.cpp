#include "game/scenes/CharacterBench.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <sstream>

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include "data/forms/AnimForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "engine/anim/GltfSkeleton.hpp"
#include "engine/anim/Retarget.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Rng.hpp"
#include "engine/platform/Paths.hpp"
#include "engine/rhi/Device.hpp"
#include "game/AllForms.hpp"
#include "gameplay/actors/CharacterForms.hpp"

namespace game {

namespace {

// The bench's character in the snapshot: an id no entity carries.
constexpr u64 kBenchEntityId = 0xC4A2AC70BE4C4000ull;

bool isSided(const gameplay::MorphSliderForm& slider) {
    return !slider.negativeRight.empty() || !slider.positiveRight.empty();
}

} // namespace

vector<const gameplay::MorphSliderForm*> CharacterBench::sliders(
    const data::FormDatabase& forms) {
    vector<const gameplay::MorphSliderForm*> sliders;
    data::forEach<gameplay::MorphSliderForm>(
        forms, [&](const gameplay::MorphSliderForm& slider) {
            sliders.push_back(&slider);
        });
    // The macro sliders first, the rest by category name; stable, so the
    // load order settles what the keys leave equal.
    std::stable_sort(sliders.begin(), sliders.end(),
                     [](const auto* a, const auto* b) {
                         const bool aMacro = a->category == "macro";
                         const bool bMacro = b->category == "macro";
                         if (aMacro != bMacro) {
                             return aMacro;
                         }
                         if (a->category != b->category) {
                             return a->category < b->category;
                         }
                         return a->order < b->order;
                     });
    return sliders;
}

world::CharacterDraft::Value CharacterBench::valueOf(
    const world::CharacterDraft& draft,
    const gameplay::MorphSliderForm& slider) {
    const auto it = draft.values.find(slider.id);
    return it != draft.values.end()
               ? it->second
               : world::CharacterDraft::Value { slider.defaultValue,
                                                slider.defaultValue };
}

str CharacterBench::open(const CharacterBenchContext& ctx) {
    // The appearance edited: "PlayerAppearance" when the data has one, else
    // the first that names a character base.
    const gameplay::AppearanceForm* seed = nullptr;
    data::forEach<gameplay::AppearanceForm>(
        ctx.forms, [&](const gameplay::AppearanceForm& appearance) {
            if (!appearance.character.isValid()) {
                return;
            }
            if (!seed || appearance.editorId == "PlayerAppearance") {
                seed = &appearance;
            }
        });
    if (!seed) {
        return "no appearance names a character base";
    }
    const auto look = world::resolveCharacterLook(ctx.forms, *seed);
    CharacterAssets* assets =
        look ? ctx.characters.load(ctx.assetDb, ctx.forms, *look) : nullptr;
    if (!assets) {
        return "the character base is not cooked on this machine "
               "(tools/scripts/fetch_character_assets.py --cook)";
    }
    close(ctx);
    assets_ = assets;
    draft_ = world::draftOf(ctx.forms, *seed);
    initial_ = draft_;
    // The player's own look, when a save brought one, is what is edited.
    if (const world::CharacterDraft* own = ctx.playerLook()) {
        if (own->character == draft_.character) {
            draft_ = *own;
        }
    }

    // The idle clip the villagers play, if the data still has it.
    idle_ = {};
    data::forEach<data::AnimClipForm>(
        ctx.forms, [&](const data::AnimClipForm& clip) {
            if (clip.editorId != "CharIdle" || !idle_.tracks.empty()) {
                return;
            }
            const auto path = ctx.assetDb.resolve(clip.asset);
            const auto source =
                path ? anim::loadGltfSkeleton(*path) : std::nullopt;
            if (!source) {
                return;
            }
            for (const anim::GltfClip& named :
                 anim::loadGltfAnimations(*path, *source)) {
                if (named.name != clip.animationName) {
                    continue;
                }
                if (const anim::AnimClip* fitted = ctx.characters.retargeted(
                        ctx.forms, *assets_, clip.asset, named.name, *source,
                        named.clip)) {
                    idle_ = *fitted;
                }
                break;
            }
        });

    Vec3 forward = ctx.cameraForward();
    forward.y = 0.0f;
    forward = glm::length(forward) > 1.0e-3f ? glm::normalize(forward)
                                             : Vec3 { 0.0f, 0.0f, -1.0f };
    spot_ = ctx.cameraPosition() + forward * 4.0f;
    spot_.y = ctx.groundHeight(spot_.x, spot_.z);
    // Facing the camera: the character's front is +z.
    yaw_ = std::atan2(-forward.x, -forward.z);
    time_ = 0.0f;
    dirty_ = true;
    rebake(ctx);
    view(ctx, "body");
    return "character bench open — " +
           std::to_string(sliders(ctx.forms).size()) + " sliders, " +
           std::to_string(draft_.values.size()) + " values set" +
           (ctx.playerLook() ? " (the player's look)" : "");
}

void CharacterBench::close(const CharacterBenchContext& ctx) {
    if (vertices_.id != 0) {
        ctx.device.destroyBuffer(vertices_);
        ctx.device.destroyBuffer(indices_);
    }
    vertices_ = {};
    indices_ = {};
    indexCount_ = 0;
    parts_.clear();
    assets_ = nullptr;
}

void CharacterBench::rebake(const CharacterBenchContext& ctx) {
    if (!assets_) {
        return;
    }
    const auto look = world::lookOf(ctx.forms, draft_);
    if (!look) {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    character::BakedCharacter baked =
        ctx.characters.bake(ctx.assetDb, *assets_, *look);
    lastBakeMs_ = std::chrono::duration<f32, std::milli>(
                      std::chrono::steady_clock::now() - started)
                      .count();

    const u64 vertexBytes =
        baked.mesh.vertices.size() * sizeof(render::SkinnedVertex);
    if (vertices_.id != 0 &&
        (vertexBytes != vertexBytes_ ||
         baked.mesh.indices.size() != indexCount_)) {
        // Another head of hair: other buffers.
        ctx.device.destroyBuffer(vertices_);
        ctx.device.destroyBuffer(indices_);
        vertices_ = {};
        indices_ = {};
    }
    vertexBytes_ = vertexBytes;
    if (vertices_.id == 0) {
        // The vertex count holds while the parts do: one buffer an edit.
        vertices_ = ctx.device.createBuffer(
            { .usage = rhi::BufferUsage::Vertex,
              .size = vertexBytes,
              .dynamic = true },
            baked.mesh.vertices.data());
        indices_ = ctx.device.createBuffer(
            { .usage = rhi::BufferUsage::Index,
              .size = baked.mesh.indices.size() * sizeof(u32) },
            baked.mesh.indices.data());
        indexCount_ = static_cast<u32>(baked.mesh.indices.size());
    } else {
        ctx.device.updateBuffer(vertices_, baked.mesh.vertices.data(),
                                vertexBytes, 0);
    }
    parts_ = characterParts(baked, *look);
    height_ = 0.0f;
    for (const render::SkinnedVertex& vertex : baked.mesh.vertices) {
        height_ = std::max(height_, vertex.position.y);
    }
    skeleton_ = std::move(baked.skeleton);
    dirty_ = false;
}

void CharacterBench::update(const CharacterBenchContext& ctx, f32 dt) {
    if (!assets_) {
        return;
    }
    if (dirty_) {
        rebake(ctx);
    }
    anim::bindPose(skeleton_, pose_);
    if (animate_ && idle_.duration > 0.0f) {
        time_ = std::fmod(time_ + dt, idle_.duration);
        anim::samplePose(idle_, time_, pose_);
        anim::rescaleHips(pose_, assets_->hips, assets_->reference, skeleton_);
    }
    anim::skinMatrices(skeleton_, pose_, palette_);
}

void CharacterBench::extract(render::RenderSnapshot& out) const {
    if (!assets_ || vertices_.id == 0 || palette_.empty()) {
        return;
    }
    const Mat4 world = glm::translate(Mat4 { 1.0f }, spot_) *
                       glm::rotate(Mat4 { 1.0f }, yaw_,
                                   Vec3 { 0.0f, 1.0f, 0.0f });
    out.skinned.push_back({ kBenchEntityId, world, draft_.skinTint, vertices_,
                            indices_, indexCount_, palette_, parts_ });
}

void CharacterBench::view(const CharacterBenchContext& ctx, const str& which) {
    const Mat4 turn =
        glm::rotate(Mat4 { 1.0f }, yaw_, Vec3 { 0.0f, 1.0f, 0.0f });
    const Vec3 front = Vec3 { turn * Vec4 { 0.0f, 0.0f, 1.0f, 0.0f } };
    const Vec3 side = Vec3 { turn * Vec4 { 1.0f, 0.0f, 0.0f, 0.0f } };
    const f32 face = height_ * 0.93f;
    const f32 middle = height_ * 0.55f;
    Vec3 eye;
    Vec3 target = spot_ + Vec3 { 0.0f, middle, 0.0f };
    if (which == "close") {
        target = spot_ + Vec3 { 0.0f, face, 0.0f };
        eye = target + front * 0.42f + side * 0.12f;
    } else if (which == "face") {
        target = spot_ + Vec3 { 0.0f, face, 0.0f };
        eye = target + front * 0.75f;
    } else if (which == "profile") {
        target = spot_ + Vec3 { 0.0f, face, 0.0f };
        eye = target + side * 0.75f;
    } else if (which == "bust") {
        target = spot_ + Vec3 { 0.0f, height_ * 0.78f, 0.0f };
        eye = target + front * 1.3f;
    } else if (which == "side") {
        eye = target + side * 3.0f;
    } else if (which == "back") {
        eye = target - front * 3.0f;
    } else {
        eye = target + front * 3.0f;
    }
    ctx.lookFrom(eye, target);
}

str CharacterBench::wear(const CharacterBenchContext& ctx, const str& slot,
                         i32 index) {
    core::Guid* chosen = world::wearSlot(draft_, slot);
    if (!chosen) {
        return "no slot named '" + slot + "'";
    }
    const auto choices = world::wearChoices(ctx.forms, draft_.character, slot);
    dirty_ = true;
    if (index < 0 || index >= static_cast<i32>(choices.size())) {
        *chosen = {};
        return slot + ": the default (" + std::to_string(choices.size()) +
               " choices)";
    }
    *chosen = choices[static_cast<size_t>(index)].first;
    return slot + ": " + choices[static_cast<size_t>(index)].second;
}

void CharacterBench::randomize(const CharacterBenchContext& ctx, u32 seed) {
    core::Rng rng { seed };
    draft_.values.clear();
    for (const gameplay::MorphSliderForm* slider : sliders(ctx.forms)) {
        // Macro sliders range over their whole span; details stay near the
        // middle, where a face still reads as a face.
        const f32 spread = slider->kind == "detail" ? 0.45f : 1.0f;
        const f32 centre = slider->defaultValue;
        const auto roll = [&] {
            const f32 t =
                (static_cast<f32>(rng.unit()) * 2.0f - 1.0f) * spread;
            const f32 span = t < 0.0f ? centre - slider->minValue
                                      : slider->maxValue - centre;
            return centre + t * span;
        };
        world::CharacterDraft::Value value;
        value.value = roll();
        value.valueRight = isSided(*slider) && !symmetric_ ? roll() : value.value;
        draft_.values[slider->id] = value;
    }
    dirty_ = true;
}

str CharacterBench::command(const CharacterBenchContext& ctx, const str& args) {
    std::istringstream in { args };
    str verb;
    in >> verb;
    if (verb.empty() || verb == "open") {
        return open(ctx);
    }
    if (verb == "close") {
        close(ctx);
        return "character bench closed";
    }
    if (!isOpen()) {
        return "open the bench first: chargen";
    }
    if (verb == "view") {
        str which;
        in >> which;
        view(ctx, which);
        return "view " + which;
    }
    if (verb == "turn") {
        f32 degrees = 0.0f;
        in >> degrees;
        yaw_ += glm::radians(degrees);
        return "turned";
    }
    if (verb == "animate") {
        i32 on = 1;
        in >> on;
        animate_ = on != 0;
        return animate_ ? "idle pose" : "rest pose";
    }
    if (verb == "reset") {
        draft_ = initial_;
        dirty_ = true;
        return "sliders reset";
    }
    if (verb == "random") {
        u32 seed = 1;
        in >> seed;
        randomize(ctx, seed);
        return "random character " + std::to_string(seed);
    }
    if (verb == "list") {
        str category;
        in >> category;
        str out;
        for (const gameplay::MorphSliderForm* slider :
             sliders(ctx.forms)) {
            if (category.empty() || slider->category == category) {
                out += slider->editorId + " ";
            }
        }
        return out;
    }
    if (verb == "set") {
        str name;
        f32 value = 0.0f;
        if (!(in >> name >> value)) {
            return "usage: chargen set <SliderEditorId> <value> [right]";
        }
        f32 right = value;
        in >> right;
        for (const gameplay::MorphSliderForm* slider :
             sliders(ctx.forms)) {
            if (slider->editorId == name) {
                draft_.values[slider->id] = { value, right };
                dirty_ = true;
                return name + " set";
            }
        }
        return "no slider named '" + name + "'";
    }
    if (verb == "wear") {
        // wear <slot> <n>: the n-th choice of the slot; -1 = the base's.
        str slot;
        i32 index = -1;
        if (!(in >> slot >> index)) {
            return "usage: chargen wear skin|eyes|hair|eyebrows|eyelashes "
                   "<n> (-1 = default)";
        }
        return wear(ctx, slot, index);
    }
    if (verb == "tint") {
        str which;
        Vec4 colour { 1.0f };
        if (!(in >> which >> colour.r >> colour.g >> colour.b)) {
            return "usage: chargen tint skin|eyes|hair <r> <g> <b>";
        }
        if (which == "skin") {
            draft_.skinTint = colour;
        } else if (which == "eyes") {
            draft_.eyeTint = colour;
        } else {
            draft_.hairTint = colour;
        }
        dirty_ = true;
        return which + " tinted";
    }
    if (verb == "adopt") {
        ctx.adopt(draft_);
        return "this is now the player's look — it is saved with the game";
    }
    if (verb == "export") {
        str name;
        in >> name;
        if (name.empty()) {
            return "usage: chargen export <name>";
        }
        // A preset is an ordinary plugin: one appearance and its values.
        data::Plugin plugin;
        plugin.id = core::Guid { core::fnv1a64("character-preset"),
                                 core::fnv1a64(name) };
        plugin.name = "preset-" + name;
        const core::Guid appearance { core::fnv1a64("character-preset-form"),
                                      core::fnv1a64(name) };
        plugin.records = world::recordsOf(ctx.forms, draft_, appearance,
                                          "Preset" + name);
        data::FormTypeRegistry types;
        registerAllFormTypes(types);
        const auto path = platform::executableDir() / "data" / "mods" /
                          ("preset-" + name + ".toml");
        std::ofstream file { path, std::ios::trunc };
        file << data::writePluginToml(plugin, types);
        if (!file) {
            return "cannot write " + path.string();
        }
        return "preset written: " + path.string() + " (" +
               std::to_string(plugin.records.size() - 1) + " values)";
    }
    return "chargen [open|close|view face|profile|bust|body|side|back|turn "
           "<deg>|animate 0/1|set <slider> <v> [right]|random <seed>|reset|"
           "list [category]|wear <slot> <n>|tint skin|hair <r> <g> <b>|adopt|"
           "export <name>]";
}

void CharacterBench::drawPanel(const CharacterBenchContext& ctx, bool* open) {
    if (!ImGui::Begin("Character bench", open)) {
        ImGui::End();
        return;
    }
    if (!isOpen()) {
        if (ImGui::Button("Stand a character before the camera")) {
            message_ = this->open(ctx);
        }
        if (!message_.empty()) {
            ImGui::TextWrapped("%s", message_.c_str());
        }
        ImGui::End();
        return;
    }

    ImGui::SeparatorText("Look");
    for (const char* which : { "face", "profile", "bust", "body", "side",
                               "back" }) {
        if (ImGui::Button(which)) {
            view(ctx, which);
        }
        ImGui::SameLine();
    }
    ImGui::NewLine();
    f32 degrees = glm::degrees(yaw_);
    if (ImGui::SliderFloat("Turn", &degrees, -360.0f, 360.0f, "%.0f deg")) {
        yaw_ = glm::radians(degrees);
    }
    ImGui::Checkbox("Idle pose", &animate_);
    ImGui::SameLine();
    ImGui::Checkbox("Symmetric", &symmetric_);

    ImGui::SeparatorText("Light");
    // The game's own light: the creator shows what the world will.
    const std::pair<const char*, const char*> lights[] = {
        { "Noon", "settime 12" },
        { "Morning", "settime 8" },
        { "Dusk", "settime 18.5" },
        { "Night", "settime 23" },
    };
    for (const auto& [label, line] : lights) {
        if (ImGui::Button(label)) {
            ctx.console(line);
        }
        ImGui::SameLine();
    }
    ImGui::NewLine();

    ImGui::SeparatorText("Character");
    if (ImGui::Button("Reset")) {
        draft_ = initial_;
        dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Random")) {
        randomize(ctx, static_cast<u32>(randomSeed_++));
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::InputInt("seed", &randomSeed_);
    dirty_ |= ImGui::ColorEdit3("Skin", &draft_.skinTint.x);
    dirty_ |= ImGui::ColorEdit3("Hair", &draft_.hairTint.x);
    for (const char* slot : { "skin", "eyes", "hair", "eyebrows",
                              "eyelashes" }) {
        core::Guid* chosen = world::wearSlot(draft_, slot);
        const auto choices =
            world::wearChoices(ctx.forms, draft_.character, slot);
        str current = "(default)";
        for (const auto& [id, name] : choices) {
            if (id == *chosen) {
                current = name;
            }
        }
        if (ImGui::BeginCombo(slot, current.c_str())) {
            if (ImGui::Selectable("(default)", !chosen->isValid())) {
                *chosen = {};
                dirty_ = true;
            }
            for (const auto& [id, name] : choices) {
                ImGui::PushID(id.toString().c_str());
                if (ImGui::Selectable(name.c_str(), id == *chosen)) {
                    *chosen = id;
                    dirty_ = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    if (ImGui::Button("Make this my character")) {
        message_ = command(ctx, "adopt");
    }
    ImGui::InputText("##preset", exportName_, sizeof(exportName_));
    ImGui::SameLine();
    if (ImGui::Button("Export preset")) {
        message_ = command(ctx, str { "export " } + exportName_);
    }
    ImGui::TextDisabled("bake %.2f ms, %.2f m tall, %zu values set",
                        static_cast<f64>(lastBakeMs_),
                        static_cast<f64>(height_), draft_.values.size());
    if (!message_.empty()) {
        ImGui::TextWrapped("%s", message_.c_str());
    }

    ImGui::SeparatorText("Sliders");
    const vector<const gameplay::MorphSliderForm*> all =
        sliders(ctx.forms);
    size_t at = 0;
    while (at < all.size()) {
        const str& category = all[at]->category;
        size_t end = at;
        while (end < all.size() && all[end]->category == category) {
            ++end;
        }
        const str header =
            category + " (" + std::to_string(end - at) + ")###" + category;
        if (ImGui::CollapsingHeader(
                header.c_str(), category == "macro"
                                    ? ImGuiTreeNodeFlags_DefaultOpen
                                    : ImGuiTreeNodeFlags_None)) {
            for (size_t i = at; i < end; ++i) {
                const gameplay::MorphSliderForm& slider = *all[i];
                world::CharacterDraft::Value value = valueOf(draft_, slider);
                ImGui::PushID(slider.editorId.c_str());
                bool changed = false;
                if (isSided(slider) && !symmetric_) {
                    changed |= ImGui::SliderFloat(
                        (slider.displayName + " L").c_str(), &value.value,
                        slider.minValue, slider.maxValue);
                    changed |= ImGui::SliderFloat(
                        (slider.displayName + " R").c_str(),
                        &value.valueRight, slider.minValue, slider.maxValue);
                } else if (ImGui::SliderFloat(slider.displayName.c_str(),
                                              &value.value, slider.minValue,
                                              slider.maxValue)) {
                    value.valueRight = value.value;
                    changed = true;
                }
                if (changed) {
                    draft_.values[slider.id] = value;
                    dirty_ = true;
                }
                ImGui::PopID();
            }
        }
        at = end;
    }
    ImGui::End();
}

} // namespace game
