#pragma once

#include <functional>

#include "data/forms/Form.hpp"
#include "data/forms/FormDatabase.hpp"
#include "engine/ecs/World.hpp" // AbilityContext.caster (usage events)
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/ability/GameplayTags.hpp"

namespace data {
class FormTypeRegistry;
}

namespace gameplay {

struct EvalContext;
class EventBus;

// Cost gating (AbilityForm.costPolicy); "" = by resource (see canAfford).
inline constexpr std::string_view kCostPolicyNames[] = { "permissive",
                                                         "strict" };
inline constexpr reflect::EnumTable kCostPolicies { kCostPolicyNames, true };

// A minimal GameplayAbility (§6): an activatable action. Faithful to GAS in that
// **cost and cooldown are themselves GameplayEffects**. Kept flat
// and data-only — no AbilityTasks. The
// "what it does" is the primary `effect` applied to the target; richer custom
// logic rides the optional Lua `script`.
struct AbilityForm : data::Form {
    str requiredTag;       // the caster must have it to activate
    str blockedTag;        // the caster must NOT have it (e.g. Status.Stunned)
    core::Guid cost;       // EffectForm applied to self on activation (optional)
    core::Guid cooldown;   // EffectForm applied to self; its grantedTag IS the
                           // cooldown tag checked on re-activation (optional)
    core::Guid effect;     // primary EffectForm applied to the target (optional)
    str script;            // optional Lua coroutine run on activation (latent
                           // logic: wait(t), self:applyEffect(...), …)

    // How the cost is gated (see canAfford):
    //   ""            auto — energy costs are "permissive", others "strict".
    //   "permissive"  activate with ANY reserve of the cost resource (spend what
    //                 you have; overdraw clamps to 0). Empty (0) still blocks —
    //                 for energy that is the State.Exhausted gate. Stamina model.
    //   "strict"      require the FULL cost (current >= cost). Magic model.
    str costPolicy; // kCostPolicies

    // Skills-by-use: the SkillForm this ability
    // trains. Each successful activation grants the skill's xpPerUse
    // through the OnAbilityUsed event (gameplay/stats/Skills.hpp).
    core::Guid skill;

    REFLECT_BEGIN(AbilityForm, data::Form)
        REFLECT_FIELD(requiredTag)
        REFLECT_FIELD(blockedTag)
        REFLECT_FIELD(cost)
        REFLECT_FIELD(cooldown)
        REFLECT_FIELD(effect)
        REFLECT_FIELD(script)
        REFLECT_FIELD_ENUM(costPolicy, kCostPolicies)
        REFLECT_FIELD(skill)
    REFLECT_END()
};

// Registers the gameplay Form types (EffectForm + AbilityForm). Call once at
// startup before loading plugins that define effects/abilities.
void registerGameplayFormTypes(data::FormTypeRegistry& registry);

// Records that an actor can activate an ability (bookkeeping; §6 "AbilitySystem
// owns granted abilities").
void grantAbility(AbilitySystem& system, const core::Guid& ability);

// Resolved context an activation needs: where to look up effect Forms, and the
// tag vocabulary.
struct AbilityContext {
    const data::FormDatabase& forms;
    const GameplayTagRegistry& tags;
    // Optional: when set, the caster's ConditionForms (parent == ability.id)
    // must also pass for activation. Null = Phase-3 behaviour (tags/cost only).
    const EvalContext* eval { nullptr };
    // Optional usage-event channel (skills-by-use + open quest vocabulary):
    // when set, a successful activation dispatches OnAbilityUsed with
    // source = caster and name = the ability's editorId. Call sites that
    // don't care (tests, tools) leave both unset — zero behavior change.
    EventBus* events { nullptr };
    ecs::Entity caster {};
    // Runs `ability.script` after a COMMITTED activation (cost paid,
    // cooldown started, primary effect applied) — the host that owns the
    // Lua Vm supplies it (gameplay/ cannot see script/). Null = the
    // script is inert, as it was before the spirit chantier.
    std::function<void(const AbilityForm&)> scriptRunner;
};

// Tries to activate `ability` from caster onto target (caster == target for a
// self-buff). Rejects (returns false, no state change) if an activation tag
// fails, the ability is on cooldown, or the cost is unaffordable. On success:
// applies cost + cooldown to the caster and the primary effect to the target.
// `targetBuildup` is the target's StatusBuildup (null only for a target
// without gauges): a primary effect carrying buildupType routes through it.
// Cost and cooldown never carry one.
bool tryActivate(const AbilityForm& ability,
                 AttributeSet& casterSet, AbilitySystem& casterSystem,
                 AttributeSet& targetSet, AbilitySystem& targetSystem,
                 StatusBuildup* targetBuildup, const AbilityContext& ctx);

// Pays the ability's cost again without re-activating (a channeled
// spell's upkeep), scaled by `scale` (an upkeep is a fraction of the
// activation): false, and nothing paid, when the caster cannot afford it
// under the ability's costPolicy. An ability without a cost is free.
bool payAbilityCost(const AbilityForm& ability, AttributeSet& casterSet,
                    AbilitySystem& casterSystem, const AbilityContext& ctx,
                    f32 scale = 1.0f);

} // namespace gameplay
