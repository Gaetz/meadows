#pragma once

#include "data/forms/Form.hpp"
#include "gameplay/ability/GameplayTags.hpp"

// Moddable tuning constants (§5), in five Forms by subject — stats, combat,
// NPCs, followers, player feel. Each is a singleton resolved from the FormDatabase
// by a canonical guid; the defaults are the shipped values, so behaviour is
// unchanged when no plugin ships the record. Design: docs/STATS.md.

namespace data {
class FormDatabase;
class FormTypeRegistry;
} // namespace data

namespace gameplay {

// Attributes, derived stats, regeneration, statuses, survival, injuries, age.
struct StatsTuningForm : data::Form {
    // Derived stats (CharacterStats).
    f32 attributeToMax { 5.0f };          // primary max = Σ(linked attr) × this
    f32 mitigationPerAttribute { 0.5f };  // defense / armor / resistance per attr
    f32 willBase { 1.0f };
    f32 willPerEgo { 0.25f };
    f32 basePosture { 50.0f };
    f32 posturePerAlacrity { 1.0f };
    f32 postureRegenBase { 2.0f };
    f32 postureRegenPerAlacrity { 0.333333f };
    f32 energyRegenBase { 17.5f };      // energy/s base (docs/STATS.md §3)
    f32 energyRegenPerAlacrity { 1.0f };
    // Pause after an energy spend before regen resumes:
    // max(min, base - alacrity × perAlacrity) seconds (energyRegenDelay stat).
    f32 energyRegenDelayBase { 1.75f };
    f32 energyRegenDelayPerAlacrity { 0.05f };
    f32 energyRegenDelayMin { 0.5f };
    f32 healthRegenPerGrace { 0.0002f };    // HP/s per grace (very slow; food raises it)
    f32 essenceRegenBase { 0.01f };         // essence/s base (docs/STATS.md §3)
    f32 essenceRegenPerInsight { 0.0025f }; // essence/s per insight
    // Armor / resistance penetration start above this alacrity / insight.
    f32 penetrationAttributePivot { 5.0f };
    // maxEncumbrance = base + strength × perStrength + constitution × perConstitution.
    f32 encumbranceBase { 50.0f };
    f32 encumbrancePerStrength { 10.0f };
    f32 encumbrancePerConstitution { 2.0f };
    f32 critSensBase { 25.0f };
    f32 critSensPerConstitution { 0.1f }; // subtracted
    // Status buildup / endurance (StatusBuildup).
    f32 enduranceBase { 100.0f };            // buildup threshold to trigger a status
    f32 endurancePerAttribute { 0.5f };
    f32 statusBuildupDecayFlat { 3.0f };     // points/s before status acquired
    f32 statusBuildupDecayPercent { 0.01f }; // fraction/s after status acquired (1%/s)
    // Status effect magnitudes (all moddable via §5 patch layer).
    f32 poisonBaseDamagePerSecond { 1.0f };        // HP/s base while poisoned (vitality-reduced)
    f32 ignitionDamagePercent { 0.002f };          // fraction of maxHealth lost/s while ignited
    f32 electrocutionDamagePercent { 0.002f };     // fraction of maxEssence lost/s while electrocuted
    f32 electrocutionPostureDrainPercent { 1.0f }; // fraction of maxPosture removed on trigger
    f32 glaciationParalysisDuration { 3.0f };      // paralysis seconds on glaciation trigger
    f32 glaciationEnergyRegenMult { 0.7f };        // energy regen multiplier while glaciated
    // Rest (Rest.cpp).
    f32 comfortableSleepHours { 8.0f };  // hours for a full-rest sleep (restores sleep to 100)
    f32 sleepPerHour { 2.0f };           // sleep points recovered per hour below comfortable
    // Damage (Damage).
    f32 flatMitigationCapBase { 25.0f };  // flat reduction cap = (this + attr) %
    // Survival (Survival).
    f32 survivalThreshold { 75.0f };      // below this, a need drives resonance
    f32 survivalResonanceAtEmpty { -50.0f };
    f32 hungerHoursPerPoint { 0.96f };   // 1.042 pts/game_h → threshold (75) in 24h from 100
    f32 thirstHoursPerPoint { 0.32f };   // 3.125 pts/game_h → threshold (75) in 8h from 100
    f32 sleepHoursPerPoint { 0.72f };    // 1.389 pts/game_h → threshold (75) in 18h from 100
    // A resting body (asleep, or unconscious) burns less and loses less
    // water: hunger and thirst decay at these fractions of their rate.
    // The sleep need keeps its rate (sleepGameTime restores it after the
    // night; fainting is no restful sleep).
    f32 restingHungerFactor { 0.5f };
    f32 restingThirstFactor { 0.4f };
    // Offensive stats + combat state machine.
    f32 attackBase { 5.0f };            // attack = base + strength
    f32 critDamageBase { 1.5f };        // crit multiplier base
    f32 critDamagePerDexterity { 0.05f };
    // Posture damage scale = 1 + (strength - pivot) × perStrength / 100
    // (postureDamageScale stat): strength is the stagger power whatever
    // attribute scales the weapon's damage channels.
    f32 postureDamageStrengthPivot { 5.0f };
    f32 postureDamagePerStrength { 1.0f };
    f32 armorPenPerAlacrity { 0.5f };   // (alacrity−5) × this, floor 0
    f32 resistPenPerInsight { 0.5f };   // (insight−5) × this, floor 0
    // sneakSpeed stat = base + alacrity × perAlacrity + dexterity ×
    // perDexterity + grace × perGrace, in movementSpeed units.
    f32 sneakSpeedBase { 60.0f };
    f32 sneakSpeedPerAlacrity { 2.0f };
    f32 sneakSpeedPerDexterity { 1.0f };
    f32 sneakSpeedPerGrace { 1.0f };
    // Aggravation (gameplay::rollAggravation, docs/STATS.md §5): a wound
    // landing on an already-wounded body may knock him out (death chance
    // = per-severity × (worst severity carried + 1)) or come in one rank
    // worse — seeded engine RNG (§8).
    f32 aggravationWorseChance { 0.4f };
    f32 aggravationDeathChancePerSeverity { 0.05f };
    // The age curve (docs/
    // FOLLOWERS.md §2 — one physical, one mental multiplier < 1):
    //   mult = max(ageFloor, 1 - max(0, age - ageOnsetYears) × perYear)
    // Applied per tick as StatModifiers (gameplay::foldAgeModifiers — the
    // equipmentMods fold; §2.9: never a direct attribute write, nothing
    // persisted). ActorForm.age 0 = ageless.
    f32 ageOnsetYears { 45.0f };
    f32 agePhysicalPerYear { 0.008f };
    f32 ageMentalPerYear { 0.005f };
    f32 ageFloor { 0.5f };

    REFLECT_BEGIN(StatsTuningForm, data::Form)
        REFLECT_FIELD(attributeToMax)
        REFLECT_FIELD(mitigationPerAttribute)
        REFLECT_FIELD(willBase)
        REFLECT_FIELD(willPerEgo)
        REFLECT_FIELD(basePosture)
        REFLECT_FIELD(posturePerAlacrity)
        REFLECT_FIELD(postureRegenBase)
        REFLECT_FIELD(postureRegenPerAlacrity)
        REFLECT_FIELD(energyRegenBase)
        REFLECT_FIELD(energyRegenPerAlacrity)
        REFLECT_FIELD(energyRegenDelayBase)
        REFLECT_FIELD(energyRegenDelayPerAlacrity)
        REFLECT_FIELD(energyRegenDelayMin)
        REFLECT_FIELD(healthRegenPerGrace)
        REFLECT_FIELD(essenceRegenBase)
        REFLECT_FIELD(essenceRegenPerInsight)
        REFLECT_FIELD(penetrationAttributePivot)
        REFLECT_FIELD(encumbranceBase)
        REFLECT_FIELD(encumbrancePerStrength)
        REFLECT_FIELD(encumbrancePerConstitution)
        REFLECT_FIELD(critSensBase)
        REFLECT_FIELD(critSensPerConstitution)
        REFLECT_FIELD(enduranceBase)
        REFLECT_FIELD(endurancePerAttribute)
        REFLECT_FIELD(statusBuildupDecayFlat)
        REFLECT_FIELD(statusBuildupDecayPercent)
        REFLECT_FIELD(poisonBaseDamagePerSecond)
        REFLECT_FIELD(ignitionDamagePercent)
        REFLECT_FIELD(electrocutionDamagePercent)
        REFLECT_FIELD(electrocutionPostureDrainPercent)
        REFLECT_FIELD(glaciationParalysisDuration)
        REFLECT_FIELD(glaciationEnergyRegenMult)
        REFLECT_FIELD(comfortableSleepHours)
        REFLECT_FIELD(sleepPerHour)
        REFLECT_FIELD(flatMitigationCapBase)
        REFLECT_FIELD(survivalThreshold)
        REFLECT_FIELD(survivalResonanceAtEmpty)
        REFLECT_FIELD(hungerHoursPerPoint)
        REFLECT_FIELD(thirstHoursPerPoint)
        REFLECT_FIELD(sleepHoursPerPoint)
        REFLECT_FIELD(restingHungerFactor)
        REFLECT_FIELD(restingThirstFactor)
        REFLECT_FIELD(attackBase)
        REFLECT_FIELD(critDamageBase)
        REFLECT_FIELD(critDamagePerDexterity)
        REFLECT_FIELD(postureDamageStrengthPivot)
        REFLECT_FIELD(postureDamagePerStrength)
        REFLECT_FIELD(armorPenPerAlacrity)
        REFLECT_FIELD(resistPenPerInsight)
        REFLECT_FIELD(sneakSpeedBase)
        REFLECT_FIELD(sneakSpeedPerAlacrity)
        REFLECT_FIELD(sneakSpeedPerDexterity)
        REFLECT_FIELD(sneakSpeedPerGrace)
        REFLECT_FIELD(aggravationWorseChance)
        REFLECT_FIELD(aggravationDeathChancePerSeverity)
        REFLECT_FIELD(ageOnsetYears)
        REFLECT_FIELD(agePhysicalPerYear)
        REFLECT_FIELD(ageMentalPerYear)
        REFLECT_FIELD(ageFloor)
    REFLECT_END()
};

// The fight: stagger and the prostrate window, unconsciousness and defeat,
// the guard, the dodge, the bow, falls. Rules that hold for every fighter.
struct CombatTuningForm : data::Form {
    // Stun of a status trigger (electrocution); a posture break uses the
    // prostrate window below instead.
    f32 staggerSeconds { 1.5f };
    f32 shakenThresholdBase { 15.0f };  // shaken if posture hit > (base+con)% of max
    f32 shakenSeconds { 0.6f };         // brief flinch window
    f32 critWindowSeconds { 4.0f };     // posture break → knocked down, prostrate
    // After the prostrate window (expiry or the critical) the actor is still
    // staggered while it gets back up — matches the get-up clip.
    f32 getUpSeconds { 1.0f };
    // Unconsciousness (docs/STATS.md §4): 0 HP knocks out, it does not
    // kill. Unconscious, an actor dies after constitution ×
    // unconsciousHoursPerConstitution game hours unless finished (any hit)
    // or stabilized; stabilized, he wakes at 1 HP after
    // max(stabilizeWakeMinutesMin, stabilizeWakeMinutesBase −
    // constitution × stabilizeWakeMinutesPerConstitution) game minutes.
    // He may stabilize himself: constitution ×
    // selfStabilizeChancePerConstitution chance at the fall, then again
    // every selfStabilizeRollHours game hours down (seeded engine RNG, §8).
    f32 unconsciousHoursPerConstitution { 1.0f };
    f32 stabilizeWakeMinutesBase { 10.0f };
    f32 stabilizeWakeMinutesPerConstitution { 0.5f };
    f32 stabilizeWakeMinutesMin { 1.0f };
    f32 selfStabilizeChancePerConstitution { 0.005f };
    f32 selfStabilizeRollHours { 1.0f };
    // Back on his feet (waking, or a heal on an unconscious ally), the actor
    // is staggered while he gets up off the ground — matches the get-up
    // clip (hand-tuned).
    f32 wakeGetUpSeconds { 1.5f };
    // The defeated player (docs/STATS.md §4): the hostiles within
    // defeatEngageRadius metres of him when he falls each roll their
    // ActorForm.finishChance; spared, they leave him alone for
    // defeatSpareHours game hours after he wakes.
    f32 defeatEngageRadius { 15.0f };
    f32 defeatSpareHours { 1.0f };
    // The finish: the player's view turns to his killer over
    // finishTurnSeconds before the killer closes in for the blow; a blow
    // that never lands kills him after finishTimeoutSeconds anyway.
    f32 finishTurnSeconds { 1.0f };
    f32 finishTimeoutSeconds { 8.0f };
    // Hands on an unconscious body: stabilizing him keeps the player on
    // his knees for stabilizeActionSeconds (moving, attacking or a blow
    // breaks it off).
    f32 stabilizeActionSeconds { 3.0f };
    // Damage a prostrate target (critical window) takes from anything but
    // the charged heavy's execution (docs/STATS.md §4).
    f32 proneDamageFactor { 0.5f };
    // Directional blocking. A raised guard
    // catches hits whose attacker stands inside the front cone: caught
    // channels shrink by blockFactor, the blocked amount lands on
    // POSTURE (× blockPostureFactor) — stagger = broken guard.
    f32 blockAngleDegrees { 120.0f }; // full width of the guard cone
    f32 blockFactor { 0.7f };         // caught damage reduced by this
    f32 blockPostureFactor { 0.6f };  // blocked amount -> posture damage
    f32 blockSpeedFactor { 0.5f };    // move speed while guarding
    // Perfect parry (docs/STATS.md §4): a guard raised at
    // most `window` seconds before the hit negates it entirely and costs
    // the ATTACKER `posture` poise (through applyDamage — stagger =
    // riposte opening).
    f32 perfectParryWindow { 0.2f };
    f32 perfectParryPosture { 10.0f };
    // Dodge move (docs/STATS.md §4 — the 2D arena move in 3D):
    // TAPPING sprint (released within dodgeTapSeconds) bursts in the held
    // move direction, backward when none. Speed = jog × the multiplier;
    // the i-frames/cost/cooldown are the Dodge ability's effects.
    f32 dodgeTapSeconds { 0.25f };
    // An attack pressed this little before one may start (the swing's end,
    // its recovery opening) is kept and starts then; pressed earlier in the
    // swing it is lost.
    f32 attackBufferSeconds { 0.12f };
    f32 dodgeDurationSeconds { 0.28f }; // match DodgeIFrames.durationSeconds
    f32 dodgeSpeedMultiplier { 2.08f }; // hand-tuned
    // STATS.md §4: holding the guard is effortful — energy regen halves
    // while State.Blocking is up.
    f32 blockEnergyRegenFactor { 0.5f };
    // STATS.md §4: staggered = can't act/parry/dodge and VERY slow.
    f32 staggerSpeedFactor { 0.3f };
    f32 drownDamagePerSecond { 8.0f };
    // Sneak (docs/STATS.md §4): detection ranges (sight AND hearing)
    // scale by this while State.Sneaking — the sneak SKILL will drive it
    // later. Footstep sounds soften too.
    f32 sneakDetectionFactor { 0.5f };
    // Charged bow shot — seconds to a full draw and the speed floor a
    // bare tap still looses at (the drain is the BowDrawCost effect,
    // data).
    f32 bowDrawSeconds { 1.1f };
    f32 bowMinChargeFactor { 0.3f };
    // Walking within this of a planted arrow recovers it (m).
    f32 arrowPickupRadius { 1.5f };
    // Fall damage (docs/STATS.md §4):
    // below minHeight a landing is free; above it, blunt
    // damage per meter (unmitigated — the drowning idiom); at/past
    // lethalHeight the landing kills outright (the kill-z idiom, death
    // through the normal pipeline).
    f32 fallMinHeight { 4.0f };
    f32 fallDamagePerMeter { 10.0f };
    f32 fallLethalHeight { 30.0f };
    // Sneak attack (docs/STATS.md §4): the multiplier a
    // State.Sneaking attacker lands on an UNAWARE defender (Perception
    // Calm) — resolveMeleeStrike, arrows included.
    f32 sneakAttackMultiplier { 3.0f };

    REFLECT_BEGIN(CombatTuningForm, data::Form)
        REFLECT_FIELD(staggerSeconds)
        REFLECT_FIELD(shakenThresholdBase)
        REFLECT_FIELD(shakenSeconds)
        REFLECT_FIELD(critWindowSeconds)
        REFLECT_FIELD(getUpSeconds)
        REFLECT_FIELD(unconsciousHoursPerConstitution)
        REFLECT_FIELD(stabilizeWakeMinutesBase)
        REFLECT_FIELD(stabilizeWakeMinutesPerConstitution)
        REFLECT_FIELD(stabilizeWakeMinutesMin)
        REFLECT_FIELD(selfStabilizeChancePerConstitution)
        REFLECT_FIELD(selfStabilizeRollHours)
        REFLECT_FIELD(wakeGetUpSeconds)
        REFLECT_FIELD(defeatEngageRadius)
        REFLECT_FIELD(defeatSpareHours)
        REFLECT_FIELD(finishTurnSeconds)
        REFLECT_FIELD(finishTimeoutSeconds)
        REFLECT_FIELD(stabilizeActionSeconds)
        REFLECT_FIELD(proneDamageFactor)
        REFLECT_FIELD(blockAngleDegrees)
        REFLECT_FIELD(blockFactor)
        REFLECT_FIELD(blockPostureFactor)
        REFLECT_FIELD(blockSpeedFactor)
        REFLECT_FIELD(perfectParryWindow)
        REFLECT_FIELD(perfectParryPosture)
        REFLECT_FIELD(dodgeTapSeconds)
        REFLECT_FIELD(attackBufferSeconds)
        REFLECT_FIELD(dodgeDurationSeconds)
        REFLECT_FIELD(dodgeSpeedMultiplier)
        REFLECT_FIELD(blockEnergyRegenFactor)
        REFLECT_FIELD(staggerSpeedFactor)
        REFLECT_FIELD(drownDamagePerSecond)
        REFLECT_FIELD(sneakDetectionFactor)
        REFLECT_FIELD(bowDrawSeconds)
        REFLECT_FIELD(bowMinChargeFactor)
        REFLECT_FIELD(arrowPickupRadius)
        REFLECT_FIELD(fallMinHeight)
        REFLECT_FIELD(fallDamagePerMeter)
        REFLECT_FIELD(fallLethalHeight)
        REFLECT_FIELD(sneakAttackMultiplier)
    REFLECT_END()
};

// NPCs and enemies: how they fight, how they move, how they witness a crime
// and how they trade.
struct NpcTuningForm : data::Form {
    // Odds an NPC charges a heavy on an ordinary swing (it always does on
    // a target in its critical window) — seeded combat RNG (§8).
    f32 npcHeavyChance { 0.25f };
    f32 npcBlockChance { 0.35f }; // odds an NPC guards between swings
    f32 archerSpread { 0.06f };   // arrow aim jitter (per axis)
    // Entering Alert shouts — same-faction allies within this radius of
    // the caller join the hunt.
    f32 helpCallRadius { 20.0f };
    f32 npcWalkFactor { 0.35f };        // walk = jog × this (STATS.md)
    f32 npcPatrolPauseSeconds { 2.5f }; // idle beat at each patrol end
    // Crime: who sees it, and the bounty it puts on the player.
    f32 crimeWitnessRange { 20.0f };     // witness detection radius (m)
    f32 crimeBountyAssault { 40.0f };    // bounty per witnessed assault
    f32 crimeBountyPickpocket { 25.0f }; // bounty when a victim catches him
    // Barter. Prices = goldValue × these; charisma/speechcraft scaling
    // joins with a later stats pass.
    f32 barterBuyMult { 1.5f };       // the player BUYS at value × this
    f32 barterSellMult { 0.5f };      // the player SELLS at value × this
    f32 vendorRestockHours { 24.0f }; // vendor inventory restock period

    REFLECT_BEGIN(NpcTuningForm, data::Form)
        REFLECT_FIELD(npcHeavyChance)
        REFLECT_FIELD(npcBlockChance)
        REFLECT_FIELD(helpCallRadius)
        REFLECT_FIELD(archerSpread)
        REFLECT_FIELD(npcWalkFactor)
        REFLECT_FIELD(npcPatrolPauseSeconds)
        REFLECT_FIELD(crimeWitnessRange)
        REFLECT_FIELD(crimeBountyAssault)
        REFLECT_FIELD(crimeBountyPickpocket)
        REFLECT_FIELD(vendorRestockHours)
        REFLECT_FIELD(barterBuyMult)
        REFLECT_FIELD(barterSellMult)
    REFLECT_END()
};

// Followers: the follow bands, powers, the party caps, banter, mercenaries.
struct FollowerTuningForm : data::Form {
    // An active follower out of combat comes to stabilize an unconscious
    // ally (the player or another follower) within aidSearchRadius, on his
    // knees for CombatTuningForm.stabilizeActionSeconds.
    f32 aidSearchRadius { 30.0f };
    // Follow feel (gameplay/actors/Followers.hpp bands;
    // docs/FOLLOWERS.md). Near = stand and face the
    // player; near→catchup = walk; catchup→teleport = hurry; beyond
    // teleport = reposition next to the player. Repath cadence bounds
    // the per-follower pathfinding cost.
    f32 followNearRadius { 3.5f };
    f32 followCatchupRadius { 8.0f };
    f32 followCatchupSpeed { 1.25f };
    f32 followTeleportRadius { 40.0f };
    f32 followRepathSeconds { 0.75f };
    // Passive affinity growth per game-hour spent traveling together
    // (accrueTimeTogether).
    f32 affinityPerHourTogether { 0.5f };
    // Follower special powers.
    // A follower in combat re-tries their power every retry window
    // (tryActivate's own cooldown/cost effects gate the cadence — the
    // timer only bounds the call rate); a "healer" heals the lowest ally
    // strictly below the threshold and holds the preferred distance from
    // its combat target instead of closing in.
    f32 followerPowerRetrySeconds { 2.0f };
    f32 followerHealThreshold { 0.5f };
    f32 healerPreferredDistance { 8.0f };
    // Party caps by
    // ActorForm.followerCategory ("major"/"minor"; "mount" is exempt —
    // docs/FOLLOWERS.md §8), checked at recruit time; and the banter
    // cadence — two active followers within banterRangeMeters of each
    // other, out of combat and not sneaking, chat every
    // banterIntervalHours of game time (the VendorState hour-stamp idiom).
    f32 followerMajorCap { 5.0f };
    f32 followerMinorCap { 6.0f };
    f32 banterIntervalHours { 2.0f };
    f32 banterRangeMeters { 8.0f };
    // The mercenary price
    // formula (gameplay::mercenaryPrice — level and wealth axes; the
    // reputation/faction axis joins when that system exists) and the
    // near-expiry warning window of the contract sweep.
    f32 mercenaryLevelPricePerLevel { 0.15f }; // +15% per player level > 1
    f32 mercenaryWealthPivot { 1000.0f };      // gold where wealth saturates
    f32 mercenaryWealthFactor { 0.5f };        // +50% at/after the pivot
    f32 mercenaryWarningHours { 12.0f };       // one toast this far ahead

    REFLECT_BEGIN(FollowerTuningForm, data::Form)
        REFLECT_FIELD(aidSearchRadius)
        REFLECT_FIELD(followNearRadius)
        REFLECT_FIELD(followCatchupRadius)
        REFLECT_FIELD(followCatchupSpeed)
        REFLECT_FIELD(followTeleportRadius)
        REFLECT_FIELD(followRepathSeconds)
        REFLECT_FIELD(affinityPerHourTogether)
        REFLECT_FIELD(followerPowerRetrySeconds)
        REFLECT_FIELD(followerHealThreshold)
        REFLECT_FIELD(healerPreferredDistance)
        REFLECT_FIELD(followerMajorCap)
        REFLECT_FIELD(followerMinorCap)
        REFLECT_FIELD(banterIntervalHours)
        REFLECT_FIELD(banterRangeMeters)
        REFLECT_FIELD(mercenaryLevelPricePerLevel)
        REFLECT_FIELD(mercenaryWealthPivot)
        REFLECT_FIELD(mercenaryWealthFactor)
        REFLECT_FIELD(mercenaryWarningHours)
    REFLECT_END()
};

// Movement and the dealings with the world: the stat -> world mapping, the
// first-person feel, interaction, carrying and throwing, swimming, pickpocket,
// the HUD scale.
struct PlayerFeelTuningForm : data::Form {
    // First-person eye height while prostrate, × eyeHeight.
    f32 prostrateEyeFactor { 0.25f };
    // Death: the screen tints red over deathRedSeconds, then darkens to
    // black over deathBlackSeconds; the death screen follows.
    f32 deathRedSeconds { 0.6f };
    f32 deathBlackSeconds { 1.4f };
    // A body on the shoulder: Shift+[E] held interactHoldSeconds lifts him
    // (released sooner, it searches him); carried, the player moves at
    // carrySpeedFactor of his pace, no sprint, jump, dodge or sneak.
    f32 interactHoldSeconds { 0.5f };
    f32 carrySpeedFactor { 0.5f };
    // [E] held interactHoldSeconds on an object on the ground or a small
    // prop grabs it: no larger than grabMaxRadius (its largest half
    // extent, m); its body weighs its bounding box × grabDensity (kg/m³).
    // It stays up by itself; [F] throws it at throwMinSpeed (m/s), held
    // throwChargeSeconds at throwMaxSpeed.
    f32 grabMaxRadius { 0.6f };
    f32 grabDensity { 500.0f };
    f32 throwMinSpeed { 4.0f };
    f32 throwMaxSpeed { 14.0f };
    f32 throwChargeSeconds { 1.0f };
    // How much the view follows an attack (its clip's own eye motion): 1 = as
    // animated, 0 = a still camera. The picture only: aim never moves.
    f32 attackCameraMotion { 1.0f };
    // How far the eye dips on landing; 0 = not at all.
    f32 landingDip { 1.0f };
    // Opacity of the smear behind a swung blade; 0 = none.
    f32 bladeTrail { 0.45f };
    // The defeated player waits for a follower's aid this long before his
    // time skip.
    f32 aidWaitSeconds { 30.0f };
    // Picking a pocket (gameplay::pickpocketChance): one roll per stack,
    // on the thief's stealth against the victim's perception, the stack's
    // weight and value; halved (the faced factor) when the victim looks
    // toward him (within pickpocketFacedDegrees of his facing).
    f32 pickpocketBaseChance { 0.75f };
    f32 pickpocketPerStealth { 0.04f };
    f32 pickpocketPerKg { 0.05f };
    f32 pickpocketPerValue { 0.002f };
    f32 pickpocketFacedFactor { 0.5f };
    f32 pickpocketFacedDegrees { 120.0f };
    f32 pickpocketMinChance { 0.05f };
    f32 pickpocketMaxChance { 0.95f };
    // Movement & world interaction: the stat-space -> world mapping
    // (docs/STATS.md §3) and the first-person feel constants, moddable.
    // What deliberately STAYS C++ is tagged [cpp-tuning].
    f32 movementSpeedScale3D { 1.0f / 20.0f }; // movementSpeed stat -> m/s
    f32 sprintMultiplier { 2.0f };             // "sprint multiplies" (STATS.md)
    f32 jumpPowerScale3D { 1.0f / 20.8f };     // jumpPower stat -> jump m/s
    f32 accelerationRate3D { 0.12f };          // acceleration stat -> 1/s ramp
    f32 eyeHeight { 1.7f };             // first-person eye above the feet (m)
    // From the nape to the eye (m): looking down, the eye goes round it,
    // forward and down, and back when looking up. 0 = it turns on the spot.
    f32 headArc { 0.16f };
    f32 interactionRange { 3.0f };      // [E] prompt reach (m)
    f32 travelFadeSeconds { 0.3f };     // door/travel fade to black (s)
    // Footsteps are heard where the feet of the walk come down. Without a
    // body to walk (no character base cooked), the player's fire every
    // strideLength meters of grounded travel.
    f32 strideLength { 2.2f };
    // Swimming — speed vs jog, and the drowning tick once energy is gone
    // (the SwimCost effect drains it, data).
    f32 swimSpeedFactor { 0.7f };
    // How much of the river current pushes a swimmer (0 = none).
    f32 swimDriftFactor { 0.8f };
    f32 sneakVolumeFactor { 0.5f };
    f32 sneakPitchFactor { 0.85f };
    // Swim feel.
    f32 swimSubmergeDepth { 0.3f };  // head this far under the surface -> Swim
    f32 swimWadeOutRatio { 0.65f };  // grounded + depth < body × this -> wade out
    f32 swimExhaustedSink { 1.2f };  // m/s downward pull once exhausted
    // HUD vitals-bar scale — stat points per 1% of the (half-screen)
    // bar container (5 -> 500 points = full width).
    f32 hudStatPointsScale { 5.0f };

    REFLECT_BEGIN(PlayerFeelTuningForm, data::Form)
        REFLECT_FIELD(prostrateEyeFactor)
        REFLECT_FIELD(deathRedSeconds)
        REFLECT_FIELD(deathBlackSeconds)
        REFLECT_FIELD(interactHoldSeconds)
        REFLECT_FIELD(carrySpeedFactor)
        REFLECT_FIELD(grabMaxRadius)
        REFLECT_FIELD(grabDensity)
        REFLECT_FIELD(throwMinSpeed)
        REFLECT_FIELD(throwMaxSpeed)
        REFLECT_FIELD(throwChargeSeconds)
        REFLECT_FIELD(attackCameraMotion)
        REFLECT_FIELD(landingDip)
        REFLECT_FIELD(bladeTrail)
        REFLECT_FIELD(aidWaitSeconds)
        REFLECT_FIELD(pickpocketBaseChance)
        REFLECT_FIELD(pickpocketPerStealth)
        REFLECT_FIELD(pickpocketPerKg)
        REFLECT_FIELD(pickpocketPerValue)
        REFLECT_FIELD(pickpocketFacedFactor)
        REFLECT_FIELD(pickpocketFacedDegrees)
        REFLECT_FIELD(pickpocketMinChance)
        REFLECT_FIELD(pickpocketMaxChance)
        REFLECT_FIELD(movementSpeedScale3D)
        REFLECT_FIELD(sprintMultiplier)
        REFLECT_FIELD(jumpPowerScale3D)
        REFLECT_FIELD(accelerationRate3D)
        REFLECT_FIELD(eyeHeight)
        REFLECT_FIELD(headArc)
        REFLECT_FIELD(interactionRange)
        REFLECT_FIELD(travelFadeSeconds)
        REFLECT_FIELD(strideLength)
        REFLECT_FIELD(swimSpeedFactor)
        REFLECT_FIELD(sneakVolumeFactor)
        REFLECT_FIELD(sneakPitchFactor)
        REFLECT_FIELD(swimSubmergeDepth)
        REFLECT_FIELD(swimWadeOutRatio)
        REFLECT_FIELD(swimExhaustedSink)
        REFLECT_FIELD(hudStatPointsScale)
        REFLECT_FIELD(swimDriftFactor)
    REFLECT_END()
};

// The five tuning singletons, resolved together: what the simulation and
// the scenes carry around.
struct GameTuning {
    StatsTuningForm stats;
    CombatTuningForm combat;
    NpcTuningForm npc;
    FollowerTuningForm follower;
    PlayerFeelTuningForm feel;
};

// Registers the five tuning Form types. Call at startup.
void registerStatsFormTypes(data::FormTypeRegistry& registry);

// Registers internal gameplay tags needed by the stats system (injury, survival).
// Call once after creating the GameplayTagRegistry at startup.
void registerStatsRuntimeTags(GameplayTagRegistry& tags);

// The FULL runtime tag vocabulary every character-ticking scene needs
// : life state, the combat statuses, the ten buildup tags,
// exhaustion, plus the stats runtime tags above. One aggregator so a new
// runtime tag can no longer reach one scene and silently miss the others.
// Scene-specific vocabulary (abilities, quest gates, crime) is registered
// on top by each scene (registerTag is idempotent).
void registerCharacterRuntimeTags(GameplayTagRegistry& tags);

// Resolves the five tunings from the database (canonical guids); a missing
// record reads as its defaults.
GameTuning resolveGameTuning(const data::FormDatabase& forms);

} // namespace gameplay
