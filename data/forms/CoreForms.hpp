#pragma once

#include "data/forms/Form.hpp"
#include "data/forms/Vocabularies.hpp"

// The core item/actor form types (weapons, armor, consumables, misc
// items, actors). New kinds of behavior come from effects/scripts, not
// new component types (§2.7).

namespace data {

class FormTypeRegistry;

// What every carryable shares: unit weight (encumbrance), trade value
// (barter) and the follower base-kit lock — an `unremovable` item cannot be
// transferred out of its owner's inventory (docs/FOLLOWERS.md §5). Not a
// record type of its own: the four item types derive from it so a lookup
// by ItemForm (FormDatabase::find checks isA) answers for all of them.
// Each derived type's constructor sets its own default weight.
struct ItemForm : Form {
    f32 weight { 0.1f };
    i32 goldValue { 0 };
    bool unremovable { false };
    // What a robber takes off a defeated body before anything else
    // (docs/STATS.md §4): coin, gems, jewels.
    bool precious { false };
    // The authored item this one was made from at runtime
    // (gameplay/inventory/MadeItem.hpp). Invalid = authored itself.
    core::Guid madeFrom;

    REFLECT_BEGIN(ItemForm, Form)
        REFLECT_FIELD(weight)
        REFLECT_FIELD(goldValue)
        REFLECT_FIELD(unremovable)
        REFLECT_FIELD(precious)
        REFLECT_FIELD(madeFrom)
    REFLECT_END()
};

struct WeaponForm : ItemForm {
    WeaponForm() { weight = 1.0f; }

    str displayName;
    f32 damage { 10.0f };
    bool twoHanded { false };
    core::Guid sprite; // asset reference, resolved through the asset DB

    // Typed attack channels (docs/STATS.md §3 Offensive): flat damage per type,
    // scaled at use by (1 + scalingK · <scalingAttribute> %). 0 = the weapon does
    // not deal that type. Per-channel scaling is a later refinement.
    f32 slashAttack { 0.0f };
    f32 pierceAttack { 0.0f };
    f32 bluntAttack { 0.0f };
    f32 fireAttack { 0.0f };
    f32 lightningAttack { 0.0f };
    str scalingAttribute { "strength" };
    f32 scalingK { 1.0f };
    f32 postureDamage { 0.0f };
    // Status buildup applied on hit (docs/STATS.md §3): buildupType routes through
    // parseStatusType ("poison"|"bleed"|"ignition"|…); buildupAmount = points per
    // hit. Empty = no status.
    str buildupType;
    f32 buildupAmount { 0.0f };
    // 3D world visual: wired by
    // the universal reflected model/material spawner path. Also the first
    // step of EquipmentVisuals: the drawn/sheathed weapon mesh.
    core::Guid model;
    core::Guid material;
    // The blade-touch
    // combat (docs/ARCHITECTURE.md §4.2 — the VISIBLE blade is what hits).
    // grip -> tip (m): the hit segment. The default is the default sword's
    // (game/WeaponMeshes, kSwordBladeLength).
    f32 bladeLength { 1.1f };
    f32 hitTolerance { 1.2f };    // blade-length multiplier for the test
    f32 swingWindup { 0.25f };    // seconds: raise
    f32 swingActive { 0.20f };    // seconds: the damaging sweep
    f32 swingRecovery { 0.35f };  // seconds: back to guard
    // Seconds into the recovery from which the player's next attack may cut
    // it short and chain.
    f32 swingChain { 0.1f };
    // The player's blow hangs this long on what it hits, and so does the one
    // hit (seconds; half as much again for a heavy). 0 = cuts straight on.
    f32 hitStop { 0.07f };
    // The charged heavy swing (docs/STATS.md §4): holding the attack past
    // the windup charges it; released after heavyChargeSeconds it lands
    // as a heavy — the only strike that executes a critical. The two
    // motion values multiply its damage channels and its posture hit.
    f32 heavyChargeSeconds { 0.8f };
    f32 heavyDamageMult { 1.5f };
    f32 heavyPostureMult { 1.5f };
    f32 reach { 2.4f };           // AI engagement distance
    f32 projectileSpeed { 0.0f }; // > 0 = ranged: launch m/s
    // The ITEM one shot consumes;
    // invalid = no ammo needed. Planted arrows give it back on pickup.
    core::Guid ammo;
    // AI pause between attacks, seconds.
    // 0 = the C++ fallback (2.2 ranged / 1.6 melee) for unmodded weapons.
    f32 attackCooldown { 0.0f };
    // The player's hands: taking the weapon out, putting it away; a bow's
    // next arrow on the string (projectileSpeed > 0). Seconds. Nothing is
    // struck, parried or shot meanwhile. 0 = at once.
    f32 drawSeconds { 0.6f };
    f32 sheatheSeconds { 0.7f };
    f32 nockSeconds { 0.8f };
    // `upgradesTo` names the next tier the forge dialogue swaps a
    // follower's base-kit item for (§2.2: Forms never mutate — an upgrade
    // IS a different Form).
    core::Guid upgradesTo;
    // FirstPersonAnimForm: how the player's body wields it. Invalid = the
    // common one-handed set.
    core::Guid firstPersonAnims;

    REFLECT_BEGIN(WeaponForm, ItemForm)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD(damage)
        REFLECT_FIELD(twoHanded)
        REFLECT_FIELD(sprite)
        REFLECT_FIELD(slashAttack)
        REFLECT_FIELD(pierceAttack)
        REFLECT_FIELD(bluntAttack)
        REFLECT_FIELD(fireAttack)
        REFLECT_FIELD(lightningAttack)
        REFLECT_FIELD(scalingAttribute)
        REFLECT_FIELD(scalingK)
        REFLECT_FIELD(postureDamage)
        REFLECT_FIELD_ENUM(buildupType, vocab::kStatusTypes)
        REFLECT_FIELD(buildupAmount)
        REFLECT_FIELD(model)
        REFLECT_FIELD(material)
        REFLECT_FIELD(bladeLength)
        REFLECT_FIELD(hitTolerance)
        REFLECT_FIELD(swingWindup)
        REFLECT_FIELD(swingActive)
        REFLECT_FIELD(swingRecovery)
        REFLECT_FIELD(swingChain)
        REFLECT_FIELD(hitStop)
        REFLECT_FIELD(heavyChargeSeconds)
        REFLECT_FIELD(heavyDamageMult)
        REFLECT_FIELD(heavyPostureMult)
        REFLECT_FIELD(reach)
        REFLECT_FIELD(projectileSpeed)
        REFLECT_FIELD(ammo)
        REFLECT_FIELD(attackCooldown)
        REFLECT_FIELD(drawSeconds)
        REFLECT_FIELD(sheatheSeconds)
        REFLECT_FIELD(nockSeconds)
        REFLECT_FIELD(upgradesTo)
        REFLECT_FIELD(firstPersonAnims)
    REFLECT_END()
};

// A wearable piece (docs/STATS.md §3). `slot` is head/torso/arms/legs. Equipping
// it contributes its mitigation % to the derived stats (via StatModifiers) and
// its weight to encumbrance (later). Exposure fields back the temperature loop
// (later). A new C++ Form type (§2.7), extended by data.
struct ArmorForm : ItemForm {
    ArmorForm() { weight = 2.0f; }

    str displayName;
    str slot { "torso" };
    f32 armorSlash { 0.0f };
    f32 armorBlunt { 0.0f };
    f32 armorPierce { 0.0f };
    f32 resistFire { 0.0f };
    f32 resistLightning { 0.0f };
    f32 coldExposure { 0.0f }; // exposure reduction — temperature loop (later)
    f32 heatExposure { 0.0f };
    core::Guid sprite;
    // The remaining elemental resistances (docs/STATS.md §3). resistCold
    // completes the core trio; sonic/chemical/psychic/holy/dark/ether
    // cover the full element set.
    f32 resistCold { 0.0f };
    f32 resistSonic { 0.0f };
    f32 resistChemical { 0.0f };
    f32 resistPsychic { 0.0f };
    f32 resistHoly { 0.0f };
    f32 resistDark { 0.0f };
    f32 resistEther { 0.0f };
    // Status-buildup endurance bonuses (docs/STATS.md §3): raise the matching
    // buildup threshold. The three elemental buildups (ignition/glaciation/
    // electrocution) follow resistFire/Cold/Lightning instead, so no fields here.
    f32 endurancePoison { 0.0f };
    f32 enduranceBleed { 0.0f };
    f32 enduranceMental { 0.0f };
    f32 enduranceDisease { 0.0f };
    f32 enduranceCurse { 0.0f };
    f32 enduranceDeath { 0.0f };

    REFLECT_BEGIN(ArmorForm, ItemForm)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD_ENUM(slot, vocab::kArmorSlots)
        REFLECT_FIELD(armorSlash)
        REFLECT_FIELD(armorBlunt)
        REFLECT_FIELD(armorPierce)
        REFLECT_FIELD(resistFire)
        REFLECT_FIELD(resistLightning)
        REFLECT_FIELD(coldExposure)
        REFLECT_FIELD(heatExposure)
        REFLECT_FIELD(sprite)
        REFLECT_FIELD(resistCold)
        REFLECT_FIELD(resistSonic)
        REFLECT_FIELD(resistChemical)
        REFLECT_FIELD(resistPsychic)
        REFLECT_FIELD(resistHoly)
        REFLECT_FIELD(resistDark)
        REFLECT_FIELD(resistEther)
        REFLECT_FIELD(endurancePoison)
        REFLECT_FIELD(enduranceBleed)
        REFLECT_FIELD(enduranceMental)
        REFLECT_FIELD(enduranceDisease)
        REFLECT_FIELD(enduranceCurse)
        REFLECT_FIELD(enduranceDeath)
    REFLECT_END()
};

// A consumable (food / drug / treatment). It applies `effect` (a GameplayEffect
// guid) when used; the drug/treatment semantics (harmony break, aftershock,
// injury cure) are wired by the status mechanics that consume it
// (docs/STATS.md).
struct ConsumableForm : ItemForm {
    str displayName;
    str category { "food" }; // food | drug | treatment
    core::Guid effect;       // the GameplayEffect applied on use
    // 3D world visual.
    core::Guid model;
    core::Guid material;
    // Survival restoration on use (needs are
    // component fields, not attributes — the sleep()/rest precedent).
    f32 restoreHunger { 0.0f };
    f32 restoreThirst { 0.0f };

    REFLECT_BEGIN(ConsumableForm, ItemForm)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD_ENUM(category, vocab::kConsumableCategories)
        REFLECT_FIELD(effect)
        REFLECT_FIELD(model)
        REFLECT_FIELD(material)
        REFLECT_FIELD(restoreHunger)
        REFLECT_FIELD(restoreThirst)
    REFLECT_END()
};

// A plain tradable/carryable item with no behavior — Skyrim's MISC
// record: gold coins, trinkets, crafting junk. New kinds of behavior
// come from effects/scripts, not new component types (§2.7).
struct MiscItemForm : ItemForm {
    str displayName;
    core::Guid model;
    core::Guid material;

    REFLECT_BEGIN(MiscItemForm, ItemForm)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD(model)
        REFLECT_FIELD(material)
    REFLECT_END()
};

struct ActorForm : Form {
    str displayName;
    f32 maxHealth { 100.0f };
    f32 walkSpeed { 3.0f };
    core::Guid sprite;
    // 3D-demo hooks. All optional (0 = the 2D/legacy path).
    core::Guid appearance; // gameplay::AppearanceForm (modular visual)
    core::Guid animGraph;  // AnimGraphForm (animation controller)
    core::Guid schedule;   // gameplay::ScheduleForm (daily routine)
    // The conversation opened by
    // [E] Talk (a quest::DialogueForm guid; invalid = a placeholder line).
    core::Guid dialogue;
    // Per-vendor barter multipliers.
    // 0 = use the global NpcTuningForm barterBuyMult/barterSellMult.
    f32 buyMult { 0.0f };
    f32 sellMult { 0.0f };
    // Grit in combat — the actor flees below
    // (1 - courage) of its max health (0.75 = runs under 25%).
    f32 courage { 0.75f };
    // The chance this actor finishes a defeated player instead of robbing
    // him (docs/STATS.md §4); 0 = never.
    f32 finishChance { 0.0f };
    // Brain script (docs/BOSS-SCRIPTING.md):
    // Lua source RETURNING a decide(situation) -> move-name function,
    // called on low-frequency decision ticks. Empty = the C++ brain
    // (chooseCombatMove). Works for ANY hostile actor, boss or mugger.
    str brainScript;
    // The authored follower identity (docs/FOLLOWERS.md).
    // All optional (empty/0 = not a follower); the
    // runtime state lives in gameplay::FollowerState, never here (§2.2).
    str followerCategory;      // "" | "major" | "minor" | "mount"
    core::Guid followerClass;  // gameplay::FollowerClassForm (level curves)
    f32 age { 0.0f };          // years; 0 = ageless (no age effects)
    f32 minLevel { 1.0f };     // recruit gate (condition evaluator)
    bool mainCharacter { false }; // full level catch-up on re-recruit
    core::Guid homeMarker;     // where a dismissed follower returns
    core::Guid recruitDialogue; // if distinct from `dialogue`
    core::Guid buryMarker;     // authored grave spot
    core::Guid buryContact;    // NPC who buries a nearby dead follower
    // The mercenary identity.
    // A mercenary follows for GOLD over a fixed game-time span; the real
    // price scales on the player (gameplay::mercenaryPrice), this is only
    // the base the formula starts from (and the coarse HasItem gate the
    // hire option mirrors in data).
    bool mercenary { false };
    f32 contractDays { 7.0f };       // contract length, game DAYS
    f32 contractBasePrice { 100.0f };// gold at level 1, empty pockets

    REFLECT_BEGIN(ActorForm, Form)
        REFLECT_FIELD(displayName)
        REFLECT_FIELD(maxHealth)
        REFLECT_FIELD(walkSpeed)
        REFLECT_FIELD(sprite)
        REFLECT_FIELD(appearance)
        REFLECT_FIELD(animGraph)
        REFLECT_FIELD(schedule)
        REFLECT_FIELD(dialogue)
        REFLECT_FIELD(buyMult)
        REFLECT_FIELD(sellMult)
        REFLECT_FIELD(courage)
        REFLECT_FIELD(finishChance)
        REFLECT_FIELD(brainScript)
        REFLECT_FIELD(followerCategory)
        REFLECT_FIELD(followerClass)
        REFLECT_FIELD(age)
        REFLECT_FIELD(minLevel)
        REFLECT_FIELD(mainCharacter)
        REFLECT_FIELD(homeMarker)
        REFLECT_FIELD(recruitDialogue)
        REFLECT_FIELD(buryMarker)
        REFLECT_FIELD(buryContact)
        REFLECT_FIELD(mercenary)
        REFLECT_FIELD(contractDays)
        REFLECT_FIELD(contractBasePrice)
    REFLECT_END()
};

// Registers every core form type; call once at startup before loading
// plugins. Mods cannot add form *types* (§2.7) — richness comes from data
// on existing types, effects, and scripts.
void registerCoreFormTypes(FormTypeRegistry& registry);

} // namespace data
