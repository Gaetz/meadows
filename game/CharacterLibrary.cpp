#include "game/CharacterLibrary.hpp"

#include <algorithm>
#include <chrono>

#include <glm/gtc/quaternion.hpp>
#include <fstream>
#include <sstream>

#include "engine/anim/Retarget.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "engine/core/Log.hpp"
#include "data/forms/FormQuery.hpp"
#include "gameplay/actors/CharacterForms.hpp"
#include "world/scene/AnimBridge.hpp"

namespace game {

CharacterAssets* CharacterLibrary::load(assets::AssetDatabase& assetDb,
                                        const data::FormDatabase& forms,
                                        const world::CharacterLook& look) {
    if (const auto it = bases.find(look.base); it != bases.end()) {
        return it->second.get();
    }
    uptr<CharacterAssets>& slot = bases[look.base]; // null = negative cache
    const auto started = std::chrono::steady_clock::now();
    const auto basePath = assetDb.resolve(look.base);
    const auto macroPath = assetDb.resolve(look.macroPack);
    const auto detailPath = assetDb.resolve(look.detailPack);
    if (!basePath || !std::filesystem::exists(*basePath)) {
        LOG_WARN("character base {} is not cooked on this machine — run "
                 "tools/scripts/fetch_character_assets.py --cook; the slot "
                 "meshes are drawn instead", look.base.toString());
        return nullptr;
    }
    auto loaded = std::make_unique<CharacterAssets>();
    auto base = character::loadCharacterBase(*basePath);
    if (!base) {
        return nullptr;
    }
    loaded->base = std::move(*base);
    if (macroPath) {
        if (auto pack = character::loadMorphPack(*macroPath)) {
            loaded->macro = std::move(*pack);
        }
    }
    if (detailPath) {
        if (auto pack = character::loadMorphPack(*detailPath)) {
            loaded->detail = std::move(*pack);
        }
    }
    // The loose targets, in load order; a later one of the same name
    // replaces the earlier (last writer wins, as for fields).
    const u32 vertexCount = static_cast<u32>(loaded->base.positions.size());
    loaded->loose.vertexCount = vertexCount;
    data::childrenOf<gameplay::MorphTargetForm>(
        forms, look.baseForm, [&](const gameplay::MorphTargetForm& form) {
            if (form.vertexCount != 0 &&
                static_cast<u32>(form.vertexCount) != vertexCount) {
                LOG_WARN("morph target '{}' was made for {} vertices, the "
                         "base has {}: skipped", form.name, form.vertexCount,
                         vertexCount);
                return;
            }
            const auto path = assetDb.resolve(form.asset);
            std::ifstream file;
            if (path) {
                file.open(*path, std::ios::binary);
            }
            if (!file) {
                LOG_WARN("morph target '{}': file not found", form.name);
                return;
            }
            std::ostringstream text;
            text << file.rdbuf();
            auto target = character::parseTargetText(
                text.str(), form.name, vertexCount, form.unitScale);
            if (!target) {
                LOG_WARN("morph target '{}' does not fit the base (a vertex "
                         "out of range, or an unreadable line): skipped",
                         form.name);
                return;
            }
            auto& targets = loaded->loose.targets;
            const auto same = std::find_if(
                targets.begin(), targets.end(),
                [&](const auto& held) { return held.name == form.name; });
            if (same != targets.end()) {
                *same = std::move(*target);
            } else {
                targets.push_back(std::move(*target));
            }
        });
    {
        const character::MorphPack* packs[] = { &loaded->macro,
                                                &loaded->detail,
                                                &loaded->loose };
        loaded->reference =
            character::bakeCharacter(loaded->base, packs, {}).skeleton;
    }
    LOG_INFO("character base loaded in {:.0f} ms — {} vertices, {} bones, {} "
             "macro and {} detail targets, {} from files",
             std::chrono::duration<f64, std::milli>(
                 std::chrono::steady_clock::now() - started).count(),
             loaded->base.positions.size(), loaded->base.bones.size(),
             loaded->macro.targets.size(), loaded->detail.targets.size(),
             loaded->loose.targets.size());
    slot = std::move(loaded);
    return slot.get();
}

character::BakedCharacter CharacterLibrary::bake(
    assets::AssetDatabase& assetDb, const CharacterAssets& assets,
    const world::CharacterLook& look) {
    vector<character::BakedPart> parts;
    for (const world::CharacterLook::Part& worn : look.parts) {
        auto it = fitted.find(worn.mesh);
        if (it == fitted.end()) {
            uptr<character::FittedPart> loaded;
            const auto path = assetDb.resolve(worn.mesh);
            if (path && std::filesystem::exists(*path)) {
                if (auto part = character::loadFittedPart(
                        *path,
                        static_cast<u32>(assets.base.positions.size()))) {
                    loaded =
                        std::make_unique<character::FittedPart>(std::move(*part));
                }
            } else {
                LOG_WARN("character part {} is not cooked on this machine "
                         "(fetch_character_assets.py --cook): left out",
                         worn.mesh.toString());
            }
            it = fitted.emplace(worn.mesh, std::move(loaded)).first;
        }
        if (it->second) {
            parts.push_back({ it->second.get(), "part:" + worn.slot });
        }
    }
    const character::MorphPack* packs[] = { &assets.macro, &assets.detail,
                                            &assets.loose };
    return character::bakeCharacter(assets.base, packs, look.shape, parts);
}

const anim::AnimClip* CharacterLibrary::retargeted(
    const data::FormDatabase& forms, CharacterAssets& assets,
    const core::Guid& asset, const str& name, const anim::Skeleton& source,
    const anim::AnimClip& clip) {
    const std::pair<core::Guid, str> key { asset, name };
    if (const auto it = assets.clips.find(key); it != assets.clips.end()) {
        return &it->second;
    }
    const anim::RetargetMap map =
        world::resolveRetargetMap(forms, source, assets.reference);
    if (map.bones.empty()) {
        LOG_WARN("no retargeting table binds the skeleton of asset {}",
                 asset.toString());
        return nullptr;
    }
    if (assets.hips < 0) {
        assets.hips = anim::retargetHips(source, assets.reference, map);
        assets.weaponHandFrame = glm::mat4_cast(anim::retargetSourceFrame(
            source, assets.reference, map,
            assets.reference.findJoint("hand_r")));
    }
    const auto [it, added] = assets.clips.emplace(
        key, anim::retargetClip(source, clip, assets.reference, map));
    return &it->second;
}

vector<render::RenderSnapshot::SkinnedPart> characterParts(
    const character::BakedCharacter& baked, const world::CharacterLook& look) {
    // A hair texture is painted near black, to be coloured: the tint is
    // brought up to where a mid-brown reads as brown.
    constexpr f32 kHairGain = 4.0f; // hand-tuned
    const auto wears = [&](std::string_view slot) {
        return std::any_of(baked.sections.begin(), baked.sections.end(),
                           [&](const character::Section& section) {
                               return section.name ==
                                      str { "part:" } + str { slot };
                           });
    };
    vector<render::RenderSnapshot::SkinnedPart> parts;
    for (const character::Section& section : baked.sections) {
        if (section.indexCount == 0) {
            continue;
        }
        render::RenderSnapshot::SkinnedPart part;
        part.firstIndex = section.firstIndex;
        part.indexCount = section.indexCount;
        if (section.name == "skin") {
            part.tint = look.skinTint;
            part.albedoTexture = look.skinTexture;
            part.material = 1; // skin
        } else if (section.name == "eyes") {
            if (wears("eyes")) {
                continue; // the fitted eyeballs replace the base's
            }
            part.tint = look.eyeTint;
            part.albedoTexture = look.eyeTexture;
            part.tintByAlpha = look.eyeTexture.isValid();
            part.material = 3; // wet
            if (!part.tintByAlpha) {
                part.tint = Vec4 { 0.9f, 0.9f, 0.88f, 1.0f }; // a plain white
            }
        } else if (section.name == "teeth") {
            part.tint = { 0.85f, 0.82f, 0.74f, 1.0f };
            part.material = 3; // wet: the vertex colour is not a colour here
        } else if (section.name == "tongue") {
            part.tint = { 0.62f, 0.30f, 0.30f, 1.0f };
            part.material = 3;
        } else if (section.name.starts_with("part:")) {
            const std::string_view slot =
                std::string_view { section.name }.substr(5);
            const auto worn = std::find_if(
                look.parts.begin(), look.parts.end(),
                [&](const auto& candidate) { return candidate.slot == slot; });
            if (worn == look.parts.end()) {
                continue;
            }
            part.albedoTexture = worn->albedo;
            part.alphaCutout = 0.4f; // hand-tuned
            part.twoSided = worn->twoSided;
            if (worn->tinted) {
                part.tint = Vec4 { Vec3 { look.hairTint } * kHairGain, 1.0f };
                part.material = 2; // hair, eyebrows
            } else if (slot == "eyes") {
                part.material = 3;
            }
        } else {
            continue; // the base's lashes: cards without a texture
        }
        parts.push_back(part);
    }
    return parts;
}

} // namespace game
