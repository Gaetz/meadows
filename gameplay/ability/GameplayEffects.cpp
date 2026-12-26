#include "gameplay/ability/GameplayEffects.hpp"

#include <algorithm>

#include "gameplay/ability/Tags.hpp"
#include "gameplay/stats/StatusBuildup.hpp" // for buildupType routing

namespace gameplay {

namespace {

// The loader already rejected values outside the tables; the fallbacks
// only cover records that bypassed it (hand-built forms in code).
ModifierOp parseOp(const str& op) {
    return reflect::parseEnum<ModifierOp>(kModifierOps, op)
        .value_or(ModifierOp::Add);
}

DurationPolicy parseDuration(const str& duration) {
    return reflect::parseEnum<DurationPolicy>(kDurationPolicies, duration)
        .value_or(DurationPolicy::Instant);
}

void applyModifierToBase(AttributeSet& set, u32 attrId, ModifierOp op, f32 mag) {
    const auto base = baseValueOf(set, attrId);
    if (!base) {
        return;
    }
    f32 value = *base;
    switch (op) {
    case ModifierOp::Add:      value += mag; break;
    case ModifierOp::Multiply: value *= mag; break;
    case ModifierOp::Override: value = mag; break;
    }
    setBaseValue(set, attrId, value);
}

// PostExecute (§6 meta-attribute): a write to the transient `damage` attribute
// is routed into `health` (so the damage formula stays data-driven), then reset.
void routeDamageMeta(AttributeSet& set) {
    const auto damage = baseValueOf(set, attr("damage"));
    if (!damage || *damage == 0.0f) {
        return;
    }
    if (const auto health = baseValueOf(set, attr("health"))) {
        setBaseValue(set, attr("health"), *health - *damage);
    }
    setBaseValue(set, attr("damage"), 0.0f);
}

void clampBasePair(AttributeSet& set, const AbilitySystem& system,
                   u32 valueId, u32 maxId) {
    const auto value = baseValueOf(set, valueId);
    if (!value) {
        return;
    }
    // The CURRENT max is the truth (derived formula, the STATS.md
    // balance override, buffs); the BASE max may be a stale seed — the
    // Spawner's authored value predates the derived pass, and the
    // Player authors 0 (= "use the formula"). This mismatch is what
    // would snap a fresh 90-health NPC to its authored 35 on its FIRST
    // instant effect. Fall back to
    // the base max only while no recompute has run yet; with neither
    // positive, only floor at zero.
    f32 upper = currentValueOf(system, maxId);
    if (upper <= 0.0f) {
        const auto baseMax = baseValueOf(set, maxId);
        upper = baseMax && *baseMax > 0.0f ? *baseMax : *value;
    }
    setBaseValue(set, valueId,
                 std::clamp(*value, 0.0f, std::max(upper, 0.0f)));
}

void clampBaseVitals(AttributeSet& set, const AbilitySystem& system) {
    for (const VitalPair& vital : kVitals) {
        clampBasePair(set, system, attr(vital.value), attr(vital.max));
    }
}

// Whether `attrId` is the vital whose spending arms the regen delay (the
// kVitals column), so the rule has no attribute name of its own here.
bool spendPausesRegen(u32 attrId) {
    for (const VitalPair& vital : kVitals) {
        if (vital.spendPausesRegen && attr(vital.value) == attrId) {
            return true;
        }
    }
    return false;
}

// Aggregates the non-periodic effect modifiers (plus any continuous `extra`
// modifiers) targeting `id` onto `base`: (base + Σadd)·Πmult, with Override
// winning. The shared core of recompute.
f32 aggregateModifiers(const AbilitySystem& system, u32 id, f32 base,
                       const StatModifiers* extra) {
    f32 addSum = 0.0f;
    f32 mulProduct = 1.0f;
    bool hasOverride = false;
    f32 overrideValue = 0.0f;
    for (const ActiveEffect& active : system.activeEffects) {
        if (active.period > 0.0f || active.attribute != id) {
            continue; // periodic effects act on BaseValue, not aggregation
        }
        switch (active.op) {
        case ModifierOp::Add:      addSum += active.magnitude; break;
        case ModifierOp::Multiply: mulProduct *= active.magnitude; break;
        case ModifierOp::Override: hasOverride = true;
                                   overrideValue = active.magnitude; break;
        }
    }
    if (extra) {
        if (const auto it = extra->add.find(id); it != extra->add.end()) {
            addSum += it->second;
        }
        if (const auto it = extra->mul.find(id); it != extra->mul.end()) {
            mulProduct *= it->second;
        }
    }
    const f32 current = (base + addSum) * mulProduct;
    return hasOverride ? overrideValue : current;
}

bool setPresent(std::span<const AttrSetRef> sets, const reflect::TypeInfo* type) {
    for (const AttrSetRef& ref : sets) {
        if (ref.type == type) {
            return true;
        }
    }
    return false;
}

f32 readF32(const reflect::FieldInfo& field, const void* instance) {
    const reflect::Value value = field.get(instance);
    const f32* result = std::get_if<f32>(&value);
    return result ? *result : 0.0f;
}

void clampVitalsCurrent(AbilitySystem& system) {
    const auto clampCurrent = [&](u32 valueId, u32 maxId) {
        const auto value = system.current.find(valueId);
        const auto max = system.current.find(maxId);
        if (value != system.current.end() && max != system.current.end()) {
            // A stacked malus can drive the max itself below zero; the
            // vital then floors at zero (std::clamp requires lo <= hi).
            value->second = std::clamp(value->second, 0.0f,
                                       std::max(max->second, 0.0f));
        }
    };
    for (const VitalPair& vital : kVitals) {
        clampCurrent(attr(vital.value), attr(vital.max));
    }
}

// Removes the granted tag for an expired effect (if any) and erases it.
void expireEffect(AbilitySystem& system, const ActiveEffect& active,
                  const GameplayTagRegistry& registry) {
    if (active.grantedTag.isValid()) {
        system.tags.remove(active.grantedTag, registry);
    }
}

} // namespace

void recomputeCurrent(AbilitySystem& system, std::span<const AttrSetRef> sets,
                      const DerivedStatRegistry* derived,
                      const StatModifiers* extra) {
    // Which derived calculators apply this recompute (their source set present)?
    // Pass 1 skips their targets; pass 2 fills them from their formula.
    vector<const DerivedStat*> applied;
    if (derived) {
        for (const DerivedStat& stat : derived->all()) {
            if (stat.formula &&
                (stat.sourceSet == nullptr || setPresent(sets, stat.sourceSet))) {
                applied.push_back(&stat);
            }
        }
        // Refresh the actor's derived-target cache: a later PARTIAL recompute
        // (2-arg form, no registry at hand) skips these ids in pass 1 instead
        // of clobbering the formula results with the raw AttributeSet field
        // defaults. Without a registry the cache from the last
        // full recompute stands.
        system.derivedTargetIds.clear();
        for (const DerivedStat* stat : applied) {
            system.derivedTargetIds.push_back(stat->target);
        }
    }
    const auto isDerivedTarget = [&](u32 id) {
        return std::find(system.derivedTargetIds.begin(),
                         system.derivedTargetIds.end(),
                         id) != system.derivedTargetIds.end();
    };

    // Pass 1 — non-derived fields across every set: aggregate over the base.
    for (const AttrSetRef& ref : sets) {
        if (!ref.type || !ref.instance) {
            continue;
        }
        for (const reflect::FieldInfo& field : ref.type->fields) {
            if (field.kind != reflect::FieldKind::F32 || isDerivedTarget(field.id)) {
                continue;
            }
            system.current[field.id] = aggregateModifiers(
                system, field.id, readF32(field, ref.instance), extra);
        }
    }

    // Pass 2 — derived fields: aggregate over the formula. Sources (the nine
    // attributes) are non-derived, already computed in pass 1.
    const StatView view { system, sets };
    for (const DerivedStat* stat : applied) {
        system.current[stat->target] =
            aggregateModifiers(system, stat->target, stat->formula(view), extra);
    }

    clampVitalsCurrent(system);
}

void recomputeCurrent(const AttributeSet& set, AbilitySystem& system) {
    const AttrSetRef one { &AttributeSet::staticTypeInfo(), &set };
    recomputeCurrent(system, std::span<const AttrSetRef> { &one, 1 }, nullptr);
}

bool applyEffect(AttributeSet& set, AbilitySystem& system,
                 const EffectForm& effect, const GameplayTagRegistry& registry,
                 StatusBuildup* buildup, u32* outEffectId) {
    // Tag gate.
    if (!effect.requiredTag.empty()) {
        const auto tag = registry.find(effect.requiredTag);
        if (!tag || !system.tags.has(*tag)) {
            return false;
        }
    }
    if (!effect.blockedTag.empty()) {
        const auto tag = registry.find(effect.blockedTag);
        if (tag && system.tags.has(*tag)) {
            return false; // immunity
        }
    }

    // StatusBuildup routing: if buildupType is set, delegate and return. A
    // target without gauges cannot take it — refused, never a silent success.
    if (!effect.buildupType.empty()) {
        if (!buildup) {
            return false;
        }
        const StatusType st = parseStatusType(effect.buildupType);
        tryAddBuildup(*buildup, st, effect.magnitude, system, registry);
        return true;
    }

    const u32 attrId = attr(effect.attribute);
    const ModifierOp op = parseOp(effect.op);
    const DurationPolicy policy = parseDuration(effect.duration);

    // Spending energy pauses its regen for a beat (unless the effect opts out via
    // bypassEnergyRegenDelay), so rapid energy use carries a recharge cost.
    // CharacterTick counts the timer down and holds regen while it is > 0. The
    // pause length is the actor's energyRegenDelay derived stat (absent on an
    // actor without derived stats = no pause). Refreshes (max) so back-to-back
    // spends don't shorten the pause.
    if (!effect.bypassEnergyRegenDelay && op == ModifierOp::Add &&
        effect.magnitude < 0.0f && spendPausesRegen(attrId)) {
        system.energyRegenDelay =
            std::max(system.energyRegenDelay,
                     currentValueOf(system, attr("energyRegenDelay")));
    }

    // durationHours > 0 implies a game-time duration effect, overriding the default "instant".
    const bool isGameTime = (effect.durationHours > 0.0f);

    if (!isGameTime && policy == DurationPolicy::Instant) {
        applyModifierToBase(set, attrId, op, effect.magnitude);
        routeDamageMeta(set);
        clampBaseVitals(set, system);
        recomputeCurrent(set, system);
        return true;
    }
    const f32 remainingSeconds = isGameTime
        ? effect.durationHours * 3600.0f
        : effect.durationSeconds;

    const u32 effectId = system.nextEffectId++;

    // Primary effect.
    ActiveEffect active;
    active.attribute = attrId;
    active.op = op;
    active.magnitude = effect.magnitude;
    active.infinite = (policy == DurationPolicy::Infinite);
    active.remaining = remainingSeconds;
    active.period = policy == DurationPolicy::Periodic ? effect.period : 0.0f;
    active.decayOnExpiry = (effect.expiryMode == "decay");
    active.decayPerHour  = effect.decayPerHour;
    active.expiryMagnitude = effect.expiryMagnitude;
    active.gameTime = isGameTime;
    active.effectId = effectId;
    if (!effect.grantedTag.empty()) {
        if (const auto tag = registry.find(effect.grantedTag)) {
            active.grantedTag = *tag;
            system.tags.add(*tag, registry);
        }
    }
    system.activeEffects.push_back(active);

    // Optional second attribute (e.g. affliction attribute malus).
    if (!effect.attribute2.empty()) {
        ActiveEffect active2;
        active2.attribute = attr(effect.attribute2);
        active2.op = op; // inherit op from primary
        active2.magnitude = effect.magnitude2;
        active2.infinite = active.infinite;
        active2.remaining = remainingSeconds;
        active2.period = 0.0f;
        active2.gameTime = isGameTime;
        // SAME id as the primary line: removeEffectById must take both
        // lines out, or the attribute2 malus would linger forever.
        active2.effectId = effectId;
        active2.grantedTag = active.grantedTag; // same tag for grouped removal
        if (active.grantedTag.isValid()) {
            system.tags.add(active.grantedTag, registry); // extra ref-count
        }
        system.activeEffects.push_back(active2);
    }

    if (outEffectId) {
        *outEffectId = effectId;
    }

    recomputeCurrent(set, system);
    return true;
}

namespace {

// The shared age/expire/sweep half of the two tick clocks:
// decrement `remaining` for every effect on the requested clock, fire the
// expiry side effects, erase the expired, recompute. The real-time path
// additionally re-applies PERIODIC effects before aging (game-time effects
// have no periodic support) — that stays in tickEffects.
void ageAndExpireEffects(AttributeSet& set, AbilitySystem& system, f32 dt,
                         const GameplayTagRegistry& registry, bool gameTime) {
    for (ActiveEffect& active : system.activeEffects) {
        if (active.gameTime != gameTime) {
            continue; // the other clock's tick handles it
        }
        if (!active.infinite) {
            active.remaining -= dt;
        }
    }

    for (const ActiveEffect& active : system.activeEffects) {
        if (active.gameTime != gameTime) continue;
        const bool expired = !active.infinite && active.remaining <= 0.0f;
        if (expired) {
            expireEffect(system, active, registry);
        }
    }
    std::erase_if(system.activeEffects, [gameTime](const ActiveEffect& active) {
        return active.gameTime == gameTime && !active.infinite &&
               active.remaining <= 0.0f;
    });

    recomputeCurrent(set, system);
}

} // namespace

void tickPeriodicEffect(f32& accumulator, f32 dt, f32 period,
                        AttributeSet& set, AbilitySystem& system,
                        const EffectForm& effect,
                        const GameplayTagRegistry& registry) {
    if (period <= 0.0f) {
        return;
    }
    accumulator += dt;
    while (accumulator >= period) {
        accumulator -= period;
        applyEffect(set, system, effect, registry);
    }
}

void tickEffects(AttributeSet& set, AbilitySystem& system, f32 dt,
                 const GameplayTagRegistry& registry) {
    for (ActiveEffect& active : system.activeEffects) {
        if (active.gameTime || active.period <= 0.0f) {
            continue;
        }
        active.sinceLastTick += dt;
        while (active.sinceLastTick >= active.period) {
            applyModifierToBase(set, active.attribute, active.op,
                                active.magnitude);
            routeDamageMeta(set);
            clampBaseVitals(set, system);
            active.sinceLastTick -= active.period;
        }
    }
    ageAndExpireEffects(set, system, dt, registry, /*gameTime=*/false);
}

void updateExhaustion(const AttributeSet& set, AbilitySystem& system,
                      const GameplayTagRegistry& registry, f32 recoverFraction) {
    const auto exhausted = registry.find(tags::Exhausted);
    if (!exhausted) {
        return; // gate not in this scene's vocabulary → nothing to do
    }
    const f32 maxEnergy = currentValueOf(system, attr("maxEnergy"));
    const bool has = system.tags.has(*exhausted);
    if (!has && set.energy <= 0.0f) {
        system.tags.add(*exhausted, registry);
        noteLack(system, attr("energy"));
    } else if (has && set.energy >= maxEnergy * recoverFraction) {
        system.tags.remove(*exhausted, registry);
    }
}

void tickGameTimeEffects(AttributeSet& set, AbilitySystem& system, f64 gameDt,
                         const GameplayTagRegistry& registry) {
    ageAndExpireEffects(set, system, static_cast<f32>(gameDt), registry,
                        /*gameTime=*/true);
}

void syncTaggedEffects(AttributeSet& set, AbilitySystem& system,
                       const GameplayTagRegistry& registry,
                       std::string_view tagName,
                       std::span<const TaggedModifier> wanted) {
    const auto tag = registry.find(tagName);
    if (!tag) {
        return;
    }
    size_t matched = 0;
    bool same = true;
    for (const ActiveEffect& active : system.activeEffects) {
        if (active.grantedTag != *tag) {
            continue;
        }
        if (matched >= wanted.size() || !active.infinite ||
            active.attribute != attr(wanted[matched].attribute) ||
            active.op != wanted[matched].op ||
            active.magnitude != wanted[matched].magnitude) {
            same = false;
            break;
        }
        ++matched;
    }
    if (same && matched == wanted.size()) {
        return;
    }
    removeEffectsByGrantedTag(system, *tag, registry);
    for (const TaggedModifier& modifier : wanted) {
        EffectForm effect;
        effect.attribute = modifier.attribute;
        effect.op = modifier.op == ModifierOp::Multiply ? "multiply" : "add";
        effect.magnitude = modifier.magnitude;
        effect.duration = "infinite";
        effect.grantedTag = str { tagName };
        applyEffect(set, system, effect, registry);
    }
}

void removeEffectsByGrantedTag(AbilitySystem& system, GameplayTag tag,
                               const GameplayTagRegistry& registry) {
    if (!tag.isValid()) return;
    for (const ActiveEffect& active : system.activeEffects) {
        if (active.grantedTag == tag) {
            system.tags.remove(tag, registry); // one ref per effect
        }
    }
    std::erase_if(system.activeEffects,
                  [tag](const ActiveEffect& a) { return a.grantedTag == tag; });
}

void removeEffectById(AbilitySystem& system, u32 effectId,
                      const GameplayTagRegistry& registry) {
    if (effectId == 0) return;
    for (const ActiveEffect& active : system.activeEffects) {
        if (active.effectId == effectId) {
            expireEffect(system, active, registry);
        }
    }
    std::erase_if(system.activeEffects,
                  [effectId](const ActiveEffect& a) { return a.effectId == effectId; });
}

vector<str> effectWarnings(const EffectForm& effect) {
    vector<str> warnings;
    if (effect.op != "add" && effect.op != "multiply" &&
        effect.op != "override") {
        warnings.push_back("unknown op '" + effect.op + "'");
    }
    if (effect.duration != "instant" && effect.duration != "duration" &&
        effect.duration != "infinite" && effect.duration != "periodic") {
        warnings.push_back("unknown duration kind '" + effect.duration +
                           "'");
    }
    if (effect.duration == "periodic" && effect.period <= 0.0f) {
        warnings.push_back("periodic with period <= 0 (never ticks)");
    }
    if ((effect.duration == "duration" || effect.duration == "periodic") &&
        effect.durationSeconds <= 0.0f && effect.durationHours <= 0.0f) {
        warnings.push_back("'" + effect.duration +
                           "' without durationSeconds or durationHours");
    }
    if (effect.duration == "instant" &&
        (effect.durationSeconds > 0.0f || effect.durationHours > 0.0f)) {
        warnings.push_back("instant ignores its duration fields");
    }
    if (!effect.buildupType.empty() && !effect.attribute.empty()) {
        warnings.push_back("buildupType AND attribute set - buildup "
                           "routing wins, the modifier is ignored");
    }
    // Instant and periodic write a BaseValue, and only the AttributeSet
    // (the vitals) has one the pipeline writes: on the nine attributes,
    // resonance or a derived stat the write lands nowhere.
    const bool gameTime = effect.durationHours > 0.0f;
    const bool writesBase = (effect.duration == "instant" && !gameTime) ||
                            effect.duration == "periodic";
    if (writesBase && effect.buildupType.empty() && !effect.attribute.empty()) {
        const auto& fields = AttributeSet::staticTypeInfo().fields;
        const bool vital = std::any_of(
            fields.begin(), fields.end(), [&](const reflect::FieldInfo& field) {
                return field.name == effect.attribute;
            });
        if (!vital) {
            warnings.push_back("'" + effect.duration + "' on '" +
                               effect.attribute +
                               "' does nothing - only the vitals take a "
                               "base-value write; use 'infinite' or "
                               "'duration'");
        }
    }
    if (effect.duration == "instant" && !gameTime &&
        !effect.attribute2.empty()) {
        warnings.push_back("instant ignores attribute2");
    }
    if (effect.duration == "periodic" && gameTime) {
        warnings.push_back("periodic with durationHours never ticks - "
                           "periodic effects run on real time only "
                           "(durationSeconds)");
    }
    if (effect.attribute.empty() && effect.buildupType.empty() &&
        effect.grantedTag.empty()) {
        warnings.push_back("no attribute, no buildup, no granted tag - "
                           "the effect does nothing");
    }
    const bool resonance = effect.attribute == "onyx" ||
                           effect.attribute == "amber" ||
                           effect.attribute == "garnet";
    if (effect.expiryMode == "decay" && !resonance) {
        warnings.push_back("decay expiry only applies to resonance "
                           "attributes (onyx/amber/garnet)");
    }
    return warnings;
}

} // namespace gameplay
