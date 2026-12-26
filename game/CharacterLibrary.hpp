#pragma once

#include <map>
#include <unordered_map>

#include "engine/anim/Anim.hpp"
#include "engine/character/CharacterBake.hpp"
#include "engine/core/Guid.hpp"
#include "engine/render/SceneView.hpp"
#include "world/scene/CharacterBridge.hpp"

namespace assets {
class AssetDatabase;
}

namespace game {

// One character base as loaded: the cooked mesh, its morph packs, and the
// REFERENCE skeleton — the base baked with every slider at its default.
// Clips are retargeted onto the reference once and shared by every
// character of the base (engine/anim/Retarget.hpp: rescaleHips).
struct CharacterAssets {
    character::CharacterBase base;
    character::MorphPack macro;
    character::MorphPack detail;
    // The targets shipped as files (MorphTargetForm), mods' included.
    character::MorphPack loose;
    anim::Skeleton reference;
    i32 hips { -1 }; // joint of `reference` the retargeted clips move
    // From the weapon hand's joint to its closed fist, turned as the clips'
    // rig the grip constants were set against has there
    // (CharacterBaseForm.gripRig, anim::retargetSourceFrame). The same
    // whatever rig a clip comes from.
    Mat4 weaponHandFrame { 1.0f };
    Mat4 offHandFrame { 1.0f }; // the same of the left hand
    // (source asset, animation name) -> the clip on `reference`.
    std::map<std::pair<core::Guid, str>, anim::AnimClip> clips;
};

// Loads character bases, bakes characters from them, and keeps the clips
// retargeted for each base. Shared by the NPC spawner, the character
// creation scene and the previews.
class CharacterLibrary {
public:
    // nullptr when the cooked files are missing
    // (tools/scripts/fetch_character_assets.py --cook makes them) — the
    // caller then falls back to the appearance's slot meshes.
    // Logged once per base.
    CharacterAssets* load(assets::AssetDatabase& assetDb,
                          const data::FormDatabase& forms,
                          const world::CharacterLook& look);

    // The character of `look`: its shape, and the fitted parts it wears
    // (their meshes are loaded on first use; one that is missing is left
    // out, logged once).
    character::BakedCharacter bake(assets::AssetDatabase& assetDb,
                                   const CharacterAssets& assets,
                                   const world::CharacterLook& look);

    // `clip`, made for `source`, on the base's reference skeleton. Cached
    // under (asset, name); nullptr when no retargeting table binds `source`.
    const anim::AnimClip* retargeted(const data::FormDatabase& forms,
                                     CharacterAssets& assets,
                                     const core::Guid& asset, const str& name,
                                     const anim::Skeleton& source,
                                     const anim::AnimClip& clip);

    void clear() {
        bases.clear();
        fitted.clear();
    }

private:
    std::unordered_map<core::Guid, uptr<CharacterAssets>> bases;
    // By .mfit asset; null = could not be loaded.
    std::unordered_map<core::Guid, uptr<character::FittedPart>> fitted;
};

// The parts a baked character draws: the skin under its texture and tint,
// teeth and tongue, then what the look wears — eyeballs, eyebrows,
// eyelashes, hair. The base's own eyes and lashes are drawn only where the
// look brings none.
vector<render::RenderSnapshot::SkinnedPart> characterParts(
    const character::BakedCharacter& baked, const world::CharacterLook& look);

} // namespace game
