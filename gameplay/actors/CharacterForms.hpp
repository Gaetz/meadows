#pragma once

#include "data/forms/Form.hpp"
#include "data/forms/Vocabularies.hpp"

// Character visual data. The modular-appearance model:
// a character = one skeleton + interchangeable skinned meshes per FIXED
// slot (flat fields — the slot set is a C++ decision, richness is which
// meshes fill them, §2.7). Equipping armor swaps the matching slot's mesh
// (EquipmentVisuals, later); AppearanceForm holds the
// UNDRESSED defaults + tints.
//
// HOW TO FILL: EquipmentVisuals = ArmorForm gains slot mesh
// guids (append) + a system that recomputes the visible mesh per slot from
// (appearance, equipped items); tints multiply the material.

namespace core {
class Rng;
}
namespace data {
class FormDatabase;
class FormTypeRegistry;
}

namespace gameplay {

struct Inventory;

struct AppearanceForm : data::Form {
    core::Guid skeleton;  // glTF asset carrying the shared skeleton
    core::Guid headMesh;  // skinned mesh assets per slot (0 = none)
    core::Guid hairMesh;
    core::Guid torsoMesh;
    core::Guid legsMesh;
    core::Guid handsMesh;
    core::Guid feetMesh;
    Vec4 skinTint { 1.0f, 1.0f, 1.0f, 1.0f };
    Vec4 hairTint { 0.20f, 0.12f, 0.07f, 1.0f };
    // A morphed body (docs/PERSONNAGES.md): when set, the character is
    // baked from this base and the AppearanceMorphForm children, and the
    // slot meshes above are only what is drawn where the base cannot load.
    core::Guid character; // CharacterBaseForm (0 = slot meshes)
    // What the morphed body wears of its own. 0 = the base's choice: a
    // skin picked from the gender, age and morphology sliders, the first
    // eyes, eyebrows and eyelashes of the data, no hair.
    core::Guid skin;      // CharacterMaterialForm, slot "skin"
    core::Guid eyes;      // CharacterMaterialForm, slot "eyes"
    core::Guid hair;      // CharacterPartForm, slot "hair"
    core::Guid eyebrows;  // CharacterPartForm, slot "eyebrows"
    core::Guid eyelashes; // CharacterPartForm, slot "eyelashes"
    Vec4 eyeTint { 0.35f, 0.24f, 0.16f, 1.0f }; // the iris
    // How far each placed instance strays from this appearance, 0..1: the
    // sliders it does not set are drawn at random around their defaults,
    // from the instance's own guid — the same villager on every visit.
    f32 variation { 0.0f };

    REFLECT_BEGIN(AppearanceForm, data::Form)
        REFLECT_FIELD(skeleton)
        REFLECT_FIELD(headMesh)
        REFLECT_FIELD(hairMesh)
        REFLECT_FIELD(torsoMesh)
        REFLECT_FIELD(legsMesh)
        REFLECT_FIELD(handsMesh)
        REFLECT_FIELD(feetMesh)
        REFLECT_FIELD(skinTint)
        REFLECT_FIELD(hairTint)
        REFLECT_FIELD(character)
        REFLECT_FIELD(skin)
        REFLECT_FIELD(eyes)
        REFLECT_FIELD(hair)
        REFLECT_FIELD(eyebrows)
        REFLECT_FIELD(eyelashes)
        REFLECT_FIELD(eyeTint)
        REFLECT_FIELD_RANGE(variation, 0.0f, 1.0f)
    REFLECT_END()
};

// A character base: the cooked mesh every body of a kind is morphed from,
// with its morph packs (engine/character/CookedCharacter.hpp).
struct CharacterBaseForm : data::Form {
    core::Guid base;       // .mchar asset
    core::Guid macroPack;  // .mmorph asset: the macro targets
    core::Guid detailPack; // .mmorph asset: the detail targets
    core::Guid eyeTexture; // albedo of the eyes; its alpha masks the tint
    // glTF asset: the rig whose hand the weapon grips were set against.
    // Weapons sit in this base's hand the way they sit in that one's.
    core::Guid gripRig;

    REFLECT_BEGIN(CharacterBaseForm, data::Form)
        REFLECT_FIELD(base)
        REFLECT_FIELD(macroPack)
        REFLECT_FIELD(detailPack)
        REFLECT_FIELD(eyeTexture)
        REFLECT_FIELD(gripRig)
    REFLECT_END()
};

// A mesh fitted to a character base — a head of hair, a pair of eyebrows,
// eyelashes, the eyeballs: CHILD records of the base. `mesh` is a cooked
// .mfit (cooker cook-fitted); the part follows every morph of the body.
// `slot` says what it is; a mod adds a hairstyle with one record.
struct CharacterPartForm : data::Form {
    core::Guid parent; // CharacterBaseForm
    str slot;          // "hair", "eyebrows", "eyelashes", "eyes"
    str displayName;
    core::Guid mesh;   // .mfit asset
    core::Guid albedo; // texture; its alpha cuts the part out
    // The appearance's hair tint multiplies the albedo (a hair texture is
    // painted dark, to be coloured).
    bool tinted { false };
    bool twoSided { false }; // cards, seen from both sides

    REFLECT_BEGIN(CharacterPartForm, data::Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(slot)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD(mesh)
        REFLECT_FIELD(albedo)
        REFLECT_FIELD(tinted)
        REFLECT_FIELD(twoSided)
    REFLECT_END()
};

// A texture a slot of the body is drawn with — a skin, an eye colour:
// CHILD records of the base. A skin says who it suits (`gender` 0 woman to
// 1 man, `age` 0 young to 1 old, `component` a blend component of the
// base); an appearance that names no skin gets the nearest one.
struct CharacterMaterialForm : data::Form {
    core::Guid parent; // CharacterBaseForm
    str slot;          // "skin", "eyes"
    str displayName;
    core::Guid albedo;
    f32 gender { 0.5f };
    f32 age { 0.0f };
    str component;

    REFLECT_BEGIN(CharacterMaterialForm, data::Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(slot)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD(albedo)
        REFLECT_FIELD(gender)
        REFLECT_FIELD(age)
        REFLECT_FIELD(component)
    REFLECT_END()
};

// A morph target shipped as a file of its own: CHILD records of a
// character base. The file is the text MakeHuman's MakeTarget exports
// (`index dx dy dz` per moved vertex), read at load — a mod adds a target
// without cooking anything. `vertexCount`, when set, must be the base's:
// the guard against a target sculpted on another mesh.
struct MorphTargetForm : data::Form {
    core::Guid parent; // CharacterBaseForm
    str name;          // what the sliders call it
    core::Guid asset;  // the .target file
    f32 unitScale { 0.1f }; // file units -> metres (MakeHuman: decimetres)
    i32 vertexCount { 0 };  // 0 = not declared

    REFLECT_BEGIN(MorphTargetForm, data::Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(name)
        REFLECT_FIELD(asset)
        REFLECT_FIELD(unitScale)
        REFLECT_FIELD(vertexCount)
    REFLECT_END()
};

// One slider of the character creator. By `kind`:
//   detail  a pair of opposite morph targets: below 0 the value weighs
//           `negative`, above 0 `positive`. A sided slider also names the
//           pair of the right side; the appearance then holds one value a
//           side.
//   axis    a macro axis of the base (`axis`: "weight", "age"...), in [0, 1].
//   blend   the share of a blend component of the base (`axis`).
// A mod adds a slider with one record, and its targets as files.
struct MorphSliderForm : data::Form {
    str category;    // creator tab: "nose", "torso", "macro"...
    str displayName;
    str kind { "detail" };
    str axis;
    str negative;
    str positive;
    str negativeRight;
    str positiveRight;
    f32 minValue { -1.0f };
    f32 maxValue { 1.0f };
    f32 defaultValue { 0.0f };
    i32 order { 0 }; // place within the category
    // A random character takes one end or the other, never the middle
    // (the gender axis).
    bool bimodal { false };

    REFLECT_BEGIN(MorphSliderForm, data::Form)
        REFLECT_FIELD(category)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD_ENUM(kind, data::vocab::kMorphSliderKinds)
        REFLECT_FIELD(axis)
        REFLECT_FIELD(negative)
        REFLECT_FIELD(positive)
        REFLECT_FIELD(negativeRight)
        REFLECT_FIELD(positiveRight)
        REFLECT_FIELD(minValue)
        REFLECT_FIELD(maxValue)
        REFLECT_FIELD(defaultValue)
        REFLECT_FIELD(order)
        REFLECT_FIELD(bimodal)
    REFLECT_END()
};

// The value an appearance gives a slider: CHILD records, one per slider
// moved off its default. `valueRight` is read for sided sliders only.
struct AppearanceMorphForm : data::Form {
    core::Guid parent; // AppearanceForm
    core::Guid slider; // MorphSliderForm
    f32 value { 0.0f };
    f32 valueRight { 0.0f };

    REFLECT_BEGIN(AppearanceMorphForm, data::Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(slider)
        REFLECT_FIELD(value)
        REFLECT_FIELD(valueRight)
    REFLECT_END()
};

// Default gameplay tags of an actor: CHILD records — a mod adds a faction
// membership ("Faction.Bandits") with one record. The runtime reads them
// for hostility; the full grant-into-GAS (with the loadout/grants
// records) is a later slice of the character-definition work.
struct ActorTagForm : data::Form {
    core::Guid parent; // ActorForm
    str tag;           // "Faction.Bandits", "State.Invulnerable"...

    REFLECT_BEGIN(ActorTagForm, data::Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(tag)
    REFLECT_END()
};

// Starting items of an actor:
// CHILD records rolled once when the actor spawns. `chance` in [0,1] with
// the engine RNG (§8 determinism); a mod adds a loadout line with one
// record. Feeds vendors' stock, bandits' pockets, the player's kit.
struct LoadoutEntryForm : data::Form {
    core::Guid parent; // ActorForm
    core::Guid item;   // Weapon/Armor/Consumable/MiscItem Form
    i32 count { 1 };
    f32 chance { 1.0f };

    REFLECT_BEGIN(LoadoutEntryForm, data::Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(item)
        REFLECT_FIELD(count)
        REFLECT_FIELD(chance)
    REFLECT_END()
};

void registerCharacterFormTypes(data::FormTypeRegistry& registry);

// Rolls the actor's LoadoutEntryForm children into `inventory` (call once
// at spawn). `chance` rolls on the engine RNG (§8 — seeded, so saves and
// replays reproduce the same pockets).
void applyLoadout(const data::FormDatabase& forms, const core::Guid& actor,
                  Inventory& inventory, core::Rng& rng);

} // namespace gameplay
