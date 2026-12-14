# Character statistics — design reference

> Canonical reference for the game's character-stats system. Distilled from the
> dev's design doc + decisions taken with the dev. **Read this before touching
> `gameplay/stats/`.** This is the *design* (what the stats are); the
> implementation journal lives in `docs/PHASE-6.md` / `PHASE-7.md`.
>
> **Implementation status: `docs/AUDIT/STATS-CONFORMANCE.md`** — the
> rule-by-rule conformance audit. Its two lists are the live TODO:
> "Décisions design à trancher" (19 items — death/unconsciousness loop,
> attribute progression through skills, per-actor authored attributes,
> energy-regen base…) and "le DOC est en retard sur le code" (survival
> constants, acceleration formula… to be folded back into THIS file).
> Update both when a rule lands or a value is (re)tuned.
>
> **TODO, in the order agreed with the dev** (numbers = the audit's rows):
> 1. **Finish the unconsciousness & death loop** (§4, "Unconscious"):
>    - the finish chance's **motives** (a hungry animal wants to eat, an
>      enemy avenges a dead relative) as bonuses on the per-actor %;
>    - quests telling **kill X / molest X / capture X** apart, in bricks:
>      a "tie up" action (rope in the bag, a bound state the waking cannot
>      flee from), the three objective kinds, a demo quest exercising them;
>    - docs: the audit's row 1 and `userdoc/` (stabilize, search, finish,
>      carry, grab, pickpocket, companions tending).
> 2. **The two high-impact gaps, together with the dev's planned
>    rebalance** (more attribute points, each worth less):
>    - row 2 — attribute **progression** (skill thresholds, level-up +5
>      max; `applyEffect` cannot write `CoreAttributes` bases yet, a
>      silent no-op);
>    - row 3 — **per-actor authored attributes** (`ActorForm` has none:
>      every NPC is 6/6/6, insight 0).
> 3. **The rest of the audit, as one batch of small fixes**: row 6
>    `shaken` has no consumer; row 9 no source of diseases/psychoses;
>    row 10 resonance unclamped (−100..1500); row 11 the resonance-state
>    tags (`Status.Wound/Exhaustion/Stress/Stimulation`); row 12 at most
>    two fractures; row 13 attack speed / bonus attack / range / dodge
>    stats; row 17 overencumbered blocks only one action; row 18 injuries
>    always hit the torso; fold "the doc is behind the code" into this
>    file; clean-up (`AttributeSet.armorRating` unread, obsolete
>    `bleedBurstDamage`, check `registerStatsComponents` vs saves).
> 4. **Later**: dismemberment (§4), pickpocket follow-ups (stealth skill
>    XP, stolen-item flag confiscated by guards, fences).
>
> **Code quality TODO** (file-by-file review, 2026-12-14). The core is
> sound (trait tables with `static_assert`, single-writer timers,
> sim-pure arbiters, one strike resolver, no §2.9 violation); the debt is
> in state that outgrew those patterns and in game-side god functions.
> Most important first:
> 1. ~~**Bug — fall and drowning are not unmitigated**~~ — **done**:
>    `enum class Mitigation { Full, None }` on `DamageEvent`; `None` lands
>    the channels on health as they are (no flat, no %, no prone factor);
>    fall and drowning use it instead of the penetration-1000 fake; the
>    test checks exact values (9 m = 50, not 36).
> 2. ~~**Life state as an enum**~~ — **done**: `enum class LifeState
>    { Alive, Unconscious, Stabilized, Dead }` (`gameplay/stats/
>    LifeState`), saved as `CombatState.life` (replaces `dead`);
>    `setLifeState()` the only writer (clocks reset on a change, the
>    three tags kept as mirrors for data); `updateLifeState` /
>    `killActor` / `stabilize` / `tickUnconscious` / `knockOut` go
>    through it; readers use `lifeState()` / `lifeStateOf(entity)`
>    (ActorKit) with `isDown()` / `outOfFight()` (`downedOrDead` gone);
>    `Npc::dead/downed` stay scene mirrors written from it; `hasTag()` in
>    AbilitySystem. Damage no longer includes Combat. A stabilized body
>    now reloads stabilized (its tag used to be lost). Old saves: a
>    corpse saved before reloads unconscious (`dead` is no longer read).
> 3. ~~**Player body control as an enum**~~ — **done**: `enum class
>    BodyControl { Free, Staggered, Prostrate, Fallen, Kneeling,
>    Carrying, Grabbing }` decided sim-pure by `decideBodyControl`
>    (`gameplay/combat/PlayerAction`), one row of `kBodyControlTraits`
>    per state (`handsBusy`, `losesSwing`, `reeling`, `canMove`,
>    `canJump`, `canSprint`, `canDodge`, `lying`); `StanceFrame` carries
>    the one value, the three early-outs of `updateStance` are one
>    `releaseHands()`, locomotion reads the row. Two behaviours follow
>    the table: a prostrate player always counts as reeling (the tags
>    used to be read apart) and no longer pays the sprint cost while on
>    the ground.
> 4. ~~**InteractionController**~~ — **done**: `enum class Hands
>    { Empty, Arming, Kneeling, Carrying, Grabbing }` + one target +
>    `setHands()` (the only writer; it restarts the state's clock);
>    `GrabPhase { Held, SettingDown, Charging }` + one clock instead of
>    the sentinel floats; `enum class Fade { Clear, Out, In }` + one
>    armed `AtBlack` (Travel / Rest / Action), `beginFade()` /
>    `tickFade()`. `update` is the frame's order only: `scanPrompt`,
>    `labelFor`, `onInteract`, `onInteractAlt` (one exhaustive
>    `PromptKind` switch each), `tickFade`. Files by concern:
>    `InteractionController.cpp` (prompt and dispatch),
>    `InteractionBodies.cpp` (kneel, tap-or-hold, carry),
>    `InteractionGrab.cpp`, `InteractionFade.cpp` (fade, travel, rest),
>    helpers shared through `InteractionDetail.hpp`. Not validated in
>    game yet (compiled only).
> 5. ~~**PlayerDefeat**~~ — **done**: `Phase { Standing, Finishing,
>    AwaitingAid, FadingToSkip, Dead }`, `enter(Phase)` the only writer
>    (it restarts the phase's clocks), `beginSkip()` arms the fade;
>    `awaitingAid_` is gone. Not validated in game yet (compiled only).
> 6. ~~**NpcCombatController**~~ — **done** for the override chain:
>    the healer band, bare hands against a weapon and the finisher are
>    `CombatSituation` inputs (`supportBand` / `supportDistance`,
>    `bareHanded`, `targetArmed`, `finishing`) read by the sim-pure
>    `gameplay::resolveCombatMove(move, situation)`, applied after the
>    brain (C++ or script) and tested headless. `update` itself is still
>    long: splitting it stays open.
> 7. ~~**Duplicates**~~ — **done**: `recomputeCharacter` (the 3-phase
>    recompute), `registerExpiringDecays` (the decay pre-scan),
>    `gameTimeArgsFor` everywhere, `rollUnderDissonance` (injuries and
>    afflictions), `statBlockOf`, `finish`, `needsAid`, `kPrimaryChannels`
>    (channel → attributes → max), `kAttributeEndurances`, `armorSlotOf` +
>    `kArmorSlotNames`, `gearPower` over `kDamageTypes`. Left open: the
>    player kneeling to stabilize does not carry State.Tending (the anim
>    graph reads that tag — needs a visual check before it is mirrored).
> 8. ~~**Correctness of results**~~ — **done**: `GameTimeResult::died`
>    is true when death fires in the last chunk of a skip;
>    `UnconsciousEvent` stays (the headless tests read it).
> 9. ~~**Per-frame effect churn**~~ — **done**: `syncTaggedEffects`
>    compares the infinite effects under a tag with the wanted list and
>    re-applies only on a difference; injuries and survival needs go
>    through it.
> 10. ~~**Magic numbers to tuning**~~ — **done**: `StatsTuningForm`
>     gains `penetrationAttributePivot`, `encumbranceBase`,
>     `encumbrancePerStrength`, `encumbrancePerConstitution`; the rule
>     constants are named (`kHarmonyFirstShare` / `kHarmonySecondShare`,
>     `kResonancePerAttributePoint`, `kFractureHealthFraction`, `kNeedMax`,
>     the `kEncumbrance` table); the rest text reads
>     `comfortableSleepHours`; the scene's tag literals are `tags::`
>     constants. Left as code tables: the injury malus tables and the
>     vitality formula.
> 11. ~~**Split `StatsTuningForm`**~~ — **done**: five singleton Forms,
>     `StatsTuningForm` (attributes, derived stats, regen, statuses,
>     survival, injuries, age), `CombatTuningForm` (stagger, prostrate
>     window, unconsciousness and defeat, guard, dodge, bow, falls),
>     `NpcTuningForm` (NPC and enemy behaviour: heavy and guard odds,
>     archer spread, call for help, walk and patrol, crime witnesses and
>     bounties, barter and vendor restock), `FollowerTuningForm` (follow
>     bands, powers, party caps, banter, mercenaries) and
>     `PlayerFeelTuningForm` (movement mapping, interaction, carrying and
>     throwing, swimming, pickpocket, HUD scale). The code carries them
>     together as `gameplay::GameTuning` (`tuning.stats` / `.combat` /
>     `.npc` / `.follower` / `.feel`), resolved by
>     `resolveGameTuning`. `applyBlock` takes a `BlockParams`.
> 12. ~~**Clean-up**~~ — **done**: `updateStagger` / `updateParalysis` /
>     `updateCritWindow` removed, `bleedBurstDamage` removed (unused,
>     absent from the data files), `combatMoveName` reads
>     `kCombatMoveNames`, plan tags and history comments rewritten.
>
> **Scope tags:** `[6]` = vertical-slice core (built first, tested in 2D).
> `[7]` = full system (bolts onto the 6 machinery, still 2D). Everything is
> validated in 2D before streaming (Phase 8) and 3D (Phase 9).

The system is a richer, data-driven extension of the simplified GAS (CLAUDE.md
§6, `docs/PHASE-3.md`): attributes are reflected C++ AttributeSets, the only
mutator is a GameplayEffect (§2.9), state is expressed with GameplayTags. What is
**new** vs the Phase-3 GAS: multiple AttributeSets, **derived stats via formula**,
and **typed damage**.

## Naming (FR design doc → EN code)

Identifiers stay English (§8). New concept names were chosen with the dev.

| Design (FR)        | Code (EN)        | Notes |
|--------------------|------------------|-------|
| Santé / Énergie / Essence | health / energy / essence | the 3 primary (visible) stats |
| Force              | strength         | attribute |
| Constitution       | constitution     | attribute |
| Grâce              | grace            | attribute |
| Dextérité          | dexterity        | attribute |
| Alacrité           | alacrity         | attribute |
| Perception         | perception       | attribute (kept; not "acuity") |
| Charisme           | charisma         | attribute |
| Ego                | ego              | attribute |
| Clairvoyance/Mystique | insight       | attribute (starts at 0) |
| Déphasage          | **resonance**    | hidden signed stat; negative = dissonance |
| Sphère Onyx / Ambre / Grenat | onyx / amber / garnet | resonance channel for health / energy / essence |
| Harmonie           | harmony          | cross-channel resonance cascade |
| Blessure/Épuisement/Stress/Stimulation | Status.Wound / Exhaustion / Stress / Stimulation | temporary resonance status tags |
| Ecchymose / Plaie / Fracture | Injury.Bruise / Cut / Fracture | permanent injuries (7) |

## 1. Primary stats & attributes

Three **visible** primary stats: **health** (survival), **energy** (fatiguing
actions — every action but move/parry costs energy), **essence** (supernatural
actions / spells).

Nine **attributes**, grouped three-per-primary:

- **health:** strength, constitution, grace
- **energy:** dexterity, alacrity, perception
- **essence:** charisma, ego, insight

Attributes start at **6** on average (origin can modify), except **insight = 0**.
**Each attribute point grants +5 to its primary stat's maximum.** So a starting
character has maxHealth 90, maxEnergy 90, maxEssence 60. `[6]`

Growth: each level the player may add +5 to one of health/energy/essence max;
attributes also rise when associated skills pass thresholds (skills = separate
doc, later), which raises the associated primary. `[6]` for the derivation;
leveling UI later.

> **Derivation:** maxHealth = (strength+constitution+grace)·5, maxEnergy =
> (dexterity+alacrity+perception)·5, maxEssence = (charisma+ego+insight)·5.
> The maxima derive from the attributes' **base** (starting / leveled) value, not
> their current value: a *temporary* attribute change (Resonance, buffs) must
> **not** move the max — only Resonance's % does (§2); a *permanent* change
> (leveling) does. (Decided with the dev to avoid Resonance hitting the max
> twice.) The Resonance attribute offset still feeds the **secondary** stats,
> which read the current value.

## 2. Resonance (hidden stat) & Harmony

**Resonance** is a float per channel (onyx=health, amber=energy, garnet=essence),
range **-100..1500**, base **0**. Two effects `[6]`: (1) a **percentage modifier
on the maximum** of its primary stat — `max × (1 + r/100)` — the *only* direct
effect on the max; (2) **every 15 points, ±1 to all attributes linked to that
primary** (`trunc(r/15)`), which lowers/raises the attributes' *current* value and
thereby the **secondary** stats derived from them. Because the maxima derive from
*base* attributes (§1), effect (2) does **not** touch the max — avoiding a double
hit.

It is only *visible* through its effects: bars that no longer refill to max (or
overfill), and the attribute bonus/malus. Temporary negative resonance is tagged
**Status.Wound** (health), **Status.Exhaustion** (energy), **Status.Stress**
(essence); positive is **Status.Stimulation**.

Lore: synchronization/desynchronization with the three spheres — Onyx (bodily
health/form/structure), Amber (insertion in time/causality), Garnet (essence /
persistence-in-being).

**Acquisition** `[6 minimal — one source; 7 full]`:
- Neglecting needs: hunger/thirst → energy (amber) resonance; sleep → essence
  (garnet) resonance; cold/heat → health (onyx) resonance. `[6: hunger,
  thirst, sleep; temperature → 7]` A resting body — asleep, or unconscious —
  hungers and thirsts slower (`restingHungerFactor` 0.5, `restingThirstFactor`
  0.4); the sleep need keeps its rate (fainting is no restful sleep).
- Using stats: losing health/energy/essence accrues a matching negative
  resonance; bars won't refill to max until an 8h rest. `[7]`
- Fighting negative resonance: enduring builds resistance — +0.001 positive
  resonance per negative point removed during an 8h rest. This shifts the
  character's *default* phase, so it does **not** affect attributes. `[7]`
- Drugs: sharp positive/negative resonance, time-limited, with an aftershock of
  negative resonance + side effects (8h/day rest removes 10 negative points). `[7]`

**Harmony** `[6]`: resonance channels are coupled. From the most-displaced
channel, a displacement cascades **half** to the next channel and **quarter**
(truncated) to the third, **once**, in order Amber→Garnet→Onyx (energy→essence→
health→…). Example: -10 health resonance ⇒ -5 energy ⇒ -2 essence. It is a
*minimum*, applied once from the most-displaced stat.

**Harmony break** `[7]`: most drugs break harmony (channels become independent)
during the positive effect. When the drug wears off, harmony is restored and the
aftershock kicks in — but not as an instant hit to persistent resonance. Instead,
each affected channel accumulates a **progressive penalty** (initially equal to
`aftershockResonance`, e.g. −30) that fades back to 0 at `aftershockRecoveryPerHour`
pts/game-hour (default 1). Multiple drug aftershocks accumulate independently.
Because this penalty is **transient** (not baked into persistent resonance), it
stacks correctly across repeated drug use and does not interact with the 8h rest
recovery (which operates on `persistent` only). With harmony restored, the harmony
cascade applies to the aftereffect, so it spreads to the other channels.

**Resonance as resistance to permanent statuses** `[7]`: permanent negative
statuses (injuries/diseases/psychoses) have a low inflict chance (~10%). Phase
acts as resistance: with non-negative resonance the status **cannot** apply; with
negative resonance of value `d`, the chance to actually take it is `d%`. Net
chance ≈ `inflict% · d%` (e.g. 10% · 10% = 1%).

## 3. Secondary (derived) stats

Derived from attributes (and equipment). All computed by **C++ calculators with
data-tuned constants** (`StatsTuningForm`), never stored as base — except the
**override/offset** mechanism (see §6) that lets non-humanoids / legendary gear
bypass the humanoid formula. Defaults below assume humanoid attributes 1–20.

### Defensive
- **health regen** — per second. 0.0002 · grace (very slow). Food increases it.
- **defense** `[6]` — flat physical reduction before %. constitution·0.5, capped
  at 25+constitution % of incoming damage.
- **critical sensitivity** — % health removed by a crit (on top of the weapon's
  crit damage). 25 − constitution·0.1.
- **armor/slash · blunt · pierce** `[6]` — % reduction of that physical type.
  0.5·strength / 0.5·constitution / 0.5·grace.
- **energy regen** — 17.5 + alacrity per second; pauses after an energy spend,
  resumes after `1.75 − alacrity·0.05` s (min 0.5; the `energyRegenDelay` stat).
  Food: small %.
- **dodge** — % chance an incoming hit is nullified. Default 0 (rare/strong).
- **posture** `[6]` — poise points. 50 + alacrity (current value, like every
  secondary stat: an alacrity buff raises it).
- **posture regen** `[6]` — 2 + alacrity/3 per second. Food: small %.
- **vitality** — reduces a status's damage by % once its buildup is met. 1 +
  alacrity/4, capped at 25+alacrity %.
- **endurance/poison · bleed** — buildup threshold. 100 + dexterity·0.5.
- **endurance/mental · disease · curse · death** — 100 + alacrity·0.5.
- **endurance/ignition** — 100 + resistFire (= 100 + charisma·0.5).
- **endurance/glaciation** — 100 + resistCold (= 100 + ego·0.5).
- **endurance/electrocution** — 100 + resistLightning (= 100 + insight·0.5).
- **essence regen** — 0.01 + 0.0025 · insight per second (slow; the base keeps
  a 0-insight character regenerating).
- **will** — flat non-physical reduction before %. 1 + ego/4, capped at 25+ego %.
- **resistance/fire · cold · lightning · sonic · chemical · psychic · holy · dark
  · ether** `[6: fire+lightning; 7: cold; 8: sonic/chemical/psychic/holy/dark/ether]`
  — % reduction (negative = vulnerability, capped at ×2); also raises the matching
  elemental buildup threshold by the same value. 0.5 · {charisma|ego|insight} per
  the table below. (`resistCold = 0.5·ego`; `resistFire = 0.5·charisma`; `resistLightning = 0.5·insight`.)

Attribute → defense mapping:

| Primary | Attribute    | Physical armor | Endurance         | Elemental resistance |
|---------|--------------|----------------|-------------------|----------------------|
| health  | strength     | slash          | —                 | —                    |
| health  | constitution | blunt          | —                 | —                    |
| health  | grace        | pierce         | —                 | —                    |
| energy  | dexterity    | —              | bleed, poison     | —                    |
| energy  | alacrity     | —              | mental, disease   | —                    |
| energy  | perception   | —              | curse, death      | —                    |
| essence | charisma     | —              | —                 | fire, sonic, holy    |
| essence | ego          | —              | —                 | cold, chemical, dark |
| essence | insight      | —              | —                 | lightning, psychic, ether |

### Elemental buildup statuses `[7]`

The three elemental buildups work like poison/bleed but trigger different effects.
Buildup decays at 3/s before the status is acquired; at 1% of threshold/s once
acquired (flat rate — status lasts ~100 s from threshold). Cannot re-acquire
while active. Status expires when buildup reaches 0.

**Ignition** (`Status.Ignited`). Triggered by fire buildup reaching `enduranceIgnition`.
- **Ongoing** while buildup decays: loses **0.2% of maxHealth per second**.
  Reduced by vitality. Unlike poison (which is a flat 1 HP/s), ignition scales
  with the target's max HP so it is a % drain.

**Glaciation** (`Status.Glaciated`). Triggered by cold buildup reaching `enduranceGlaciation`.
- **On trigger**: paralyzes for 3 seconds (reuses `staggerSeconds`).
- **Ongoing** while buildup decays: slows energy regeneration to **0.7× normal**.

**Electrocution** (`Status.Electrocuted`). Triggered by lightning buildup reaching
`enduranceElectrocution`.
- **On trigger**: collapses posture to 0 instantly (opening a stagger/critical window).
- **Ongoing** while buildup decays: drains **0.2% of maxEssence per second**.

**Resistance duality.** Each elemental resistance serves two roles simultaneously:
it reduces incoming elemental damage *and* it raises the matching buildup threshold
by the same amount. High-charisma characters are harder to ignite *and* take less
fire damage; this is the same stat, not two separate systems.

### Offensive
- **attack** `[6]` — flat damage; also unarmed damage. 5 + strength.
- **bonus attack** — flat damage of the weapon's type from its attribute(s).
- **slash / pierce / blunt attack** `[6 slash]` — flat physical of that type.
  A weapon's physical type is exclusive per attack animation (a short sword's
  side strikes deal slash, its thrust deals pierce).
- **fire / lightning / ice / holy / dark attack** `[6 fire]` (+ chemical / sonic
  / psychic / ether — NPC-only) — flat elemental, added to physical each hit.
- Each attack channel scales by `k · attribute %` (k usually 0.5–2.0, total per
  classic weapon = 2.0 ⇒ +40% at 20 attribute points; rare/legendary push beyond).
- **posture damage** `[6]` — per hit. base + base·(strength−5)%, whatever
  attribute scales the weapon's damage channels (strength = stagger power; the
  `postureDamageScale` stat).
- **critical damage** — crit multiplier. 1.5 + 0.05·dexterity. Weapons can raise
  the base.
- **attack speed** — animation speed mult. 95% + 1%/alacrity.
- **armor penetration** — subtract from armor %, floor 0. (alacrity−5)·0.5%.
- **resistance penetration** — subtract from resistance %, floor 0. (insight−5)·0.5%.
- **status damage** — flat buildup points. value + value·(attribute−10)%.
- **range** — projectile range before drop.

Each attack animation carries **two motion values**: one multiplies weapon
damage, one multiplies posture damage (usually equal; lunges can be high-damage,
low-posture). A light-attack combo averages motion value 1.
*Implemented (2026-12-10) for the two swings that exist:* the light swing = 1;
the **charged heavy** = `WeaponForm.heavyDamageMult` / `heavyPostureMult`
(1.5 / 1.5 by default). Per-animation values wait for the attack clips.

**Charged heavy** (2026-12-10, implemented): holding the attack past the
swing's windup holds the blade back (Charging); released after
`WeaponForm.heavyChargeSeconds` (0.8 s) it lands as a heavy and pays the
`HeavyAttack` ability's extra cost (15 energy, on top of the swing's 20);
released early, or refused (exhausted), it lands light. The HUD shows the
charge on the bow gauge. NPCs charge one on every prostrate target (the
`heavy` combat move, also open to Lua brains) and on `npcHeavyChance` (25 %)
of their ordinary swings.

**Headshot** (2026-12-10, implemented): an arrow through the head (a 0.15 m
sphere atop the hit capsule) multiplies its damage channels by the shooter's
critical damage, mitigated as usual — no health % and no armor bypass (that is
the heavy's execution only).

### Social (0..100) `[7]`
- **beauty** — (strength+constitution)/2 + grace + charisma.
- **prestige** (apparat) — status/wealth impression. Default 0.
- **menace** — danger impression. Default 0.
- **suspicion** — dishonesty impression (draws guards). Default 0.
- **stealth** (discrétion) — (dexterity+alacrity)/2 (the `stealth` stat;
  the thief's side of a pickpocket roll, §4).
- **erudition** — (grace+insight+alacrity)/3 + 80·(1 − e^(−x/k)), x = books read.
- **faction reputation** — per-faction score −100..100, geographically located;
  one location's faction reputation partially influences another's.

### Utility `[7]`
- **encumbrance / max** — max = 50 + strength·10 + constitution·2.
- **encumbrance category** — light (<40% max, no effect) / medium (40–70%, −25%
  speeds, −44% accel) / heavy (70–100%, −50%, −75% accel) / overencumbered
  (>100%, −75% speed+accel, no jump/sprint/mount).
- **movement speed** — m/s at light jog (walk divides, sprint multiplies).
  90 + (alacrity + strength).
- **acceleration** — speed ramp; heavier encumbrance ⇒ slower; also braking inertia.
- **stealth speed** — 60 + alacrity·2 + dexterity + grace, in movement-speed
  units (84 vs a 102 jog at 6 everywhere); encumbrance and leg injuries slow it
  like the jog (the `sneakSpeed` stat).
- **jump power** — 80 + (grace + dexterity + strength·2).
- **climb grip / swim speed** — % modifiers.
- **breath** (apnea) — seconds; at 0, lose health; −2× during sprint.

## 4. Combat model `[6 subset]`

- Attacks/actions (except move & parry) cost energy; at 0 energy, no action.
  Energy regen halves while parrying.
- **Sneak** (decided 2026-07-12, implemented): a toggle that crouches the
  character to half height. Moving while sneaked drains energy (3/s, the
  SneakCost effect); standing still is free. Speed = stealth speed (§3);
  footsteps play softer/lower and carry half as far; sight detection range
  ×0.5. The 0.5 detection factor becomes a function of the sneak SKILL later.
- **Pickpocket** (implemented): crouched, [E] on a living, conscious,
  peaceful actor who is not a follower and is still Calm or Suspicious
  opens his bag in pickpocket mode (the container screen, "Take all"
  hidden, nothing put in). Each stack is one roll on the engine RNG for
  the whole stack: `pickpocketBaseChance` (75 %) + (thief's **stealth** −
  victim's **perception**) × `pickpocketPerStealth` (4 %/pt) − the stack's
  weight × `pickpocketPerKg` (5 %/kg) − its value × `pickpocketPerValue`
  (0.2 %/gold), × `pickpocketFacedFactor` (½) when the thief stands in
  the victim's `pickpocketFacedDegrees` (120°) facing cone, clamped to
  5–95 %; the odds show in the panel's last column. What he wears cannot
  be lifted. A failed roll closes the screen: the victim's faction puts
  `crimeBountyPickpocket` (25) on the player and the victim turns Alert.
- **Sneak attack** (2026-07-13, implemented): a sneaking attacker striking
  a target whose perception never left Calm multiplies every damage
  channel and the posture hit by `sneakAttackMultiplier` (default ×3,
  CombatTuningForm). Applies to melee (the single strike resolution) AND
  arrows. Becomes skill-scaled with the sneak skill later.
- **Fall damage** (2026-07-13, implemented): landings are free below
  `fallMinHeight` (4 m), then blunt and UNMITIGATED (the drowning idiom)
  at `fallDamagePerMeter` (10/m) above the floor; at `fallLethalHeight`
  (30 m) the landing kills outright through the normal pipeline (the
  kill-z idiom). Water absorbs any fall.
- A hit while parrying with no energy **staggers** the character (loses posture %
  = critical sensitivity, plus normal posture damage).
- **Perfect parry** (decided 2026-07-11, implemented): a guard raised at most
  `perfectParryWindow` seconds (0.2) before the hit negates it entirely and
  costs the ATTACKER `perfectParryPosture` poise (10, through the normal
  `applyDamage` path — a stagger is the riposte opening). Tuning in
  `CombatTuningForm`.
- **Dodge move** (decided 2026-07-11, implemented — the 2D arena move carried
  to 3D): TAPPING sprint (released within `dodgeTapSeconds`, 0.25) bursts in
  the held move direction, backward when none. Speed = jog ×
  `dodgeSpeedMultiplier`; duration `dodgeDurationSeconds`. The i-frames, cost
  and cooldown are the `Dodge` ability's effects (data, `base.toml` — see
  `docs/PHASE-8.md` step 2); distinct from the **dodge** *stat* (§3, % chance).
- **States:** normal, **staggered** (can't act/parry/dodge, very slow), **shaken**
  (like stagger but fast recovery, dodge-cancellable), **critical weakness**
  (posture at 0 → **knocked down** for `critWindowSeconds` (4 s): can't act,
  parry, dodge or move, then gets back up over `getUpSeconds` (1 s, still
  staggered); open to a charged heavy = critical attack:
  removes critical sensitivity % of max health **plus** the heavy's raw damage ×
  critical damage, all ignoring armor and defense; non-crit hits while down deal
  × `proneDamageFactor` (0.5), encouraging the crit). One execution per break:
  the critical closes the window at once and refills posture (the target gets
  back up, staggered for `getUpSeconds`). A hit on a target already broken
  neither re-breaks it nor restarts the window. Knocked down, a swing in flight
  is lost (a mere stagger lets it finish). The look is data: the character
  graph (`adventure.toml`) gates a kneel (held on its last frame) / get-up state on
  `State.CriticalWeakness` (slices of UAL1 `Fixing_Kneeling` through
  `AnimClipForm.start`/`end`; dying down there falls back with UAL2
  `Hit_Knockback`), and
  the first-person eye drops to `prostrateEyeFactor` × `eyeHeight`.
- **shaken** triggers when posture damage exceeds 15+constitution % of total posture.
- **death:** health 0 → unconscious (`State.Downed`); dies after `constitution`
  hours unless finished (instant) or stabilized (`State.Stabilized`, regains 1
  health after max(1, 10−constitution/2) minutes). An unconscious actor stabilizes
  himself with constitution / 2 % chance, rolled at the fall then every game
  hour down (a roll on death's instant is still rolled: ties go to life). Finishing = any hit that lands on him
  (melee, arrow, attack ability; a DoT does not). The death status, kill-z and
  a lethal fall kill outright. Knobs: `unconsciousHoursPerConstitution`,
  `stabilizeWakeMinutes*`, `selfStabilizeChancePerConstitution`,
  `selfStabilizeRollHours`; the clocks are
  game-time (`CombatState.unconsciousHours` / `wakeHours`, they run through a
  time skip) and `CombatState.life` (the `LifeState`, `gameplay/stats/
  LifeState.hpp`) is what makes a corpse reload dead and a stabilized
  body reload stabilized; `State.Downed` / `State.Stabilized` /
  `State.Dead` are its mirror tags.
  Back on his feet (waking, or a heal), the actor is staggered for
  `wakeGetUpSeconds` while he gets up off the ground. Followers follow the
  same rule.
- **the defeated player:** at 0 health he falls unconscious like anyone; his
  controls lock and his eye drops to the ground. Each hostile within
  `defeatEngageRadius` (15 m) rolls its own **finish chance**
  (`ActorForm.finishChance`, 0 by default, 15 % for the bandits; none for a
  bare-handed one — he cannot finish anyone) in actor order; the first
  success is his **killer**: the player's view turns to him
  over `finishTurnSeconds` (1 s), then he walks up and strikes a charged
  heavy, by hand even with a bow — the hit on an unconscious actor kills
  (a blow that never lands kills after `finishTimeoutSeconds`); a killer
  who falls first leaves the player to the others' spare. Spared, the
  **nearest robs him**: every
  **precious** stack (`ItemForm.precious` — the gold coin today) and **one
  worn piece** drawn at random (unremovable items stay), all into the
  robber's inventory, where killing him gets them back. The screen fades and
  the unconscious time skip runs at black under the general rule above (he
  bleeds out alone unless he stabilizes himself); the world does not move
  during it. Awake, a toast lists what was taken, and the band leaves him
  alone for `defeatSpareHours` (1 game hour) — a blow from him ends that
  enemy's spare. Dead, by any cause, the screen tints red
  (`deathRedSeconds`), darkens to black (`deathBlackSeconds`), then the
  **death screen** (load the last save,
  load a game, main menu on a fresh world, quit) takes the game; it cannot be
  closed away. A downed player is no target for blades or arrows but his
  killer's: his fate is the roll, not a stray hit.
- **hands on an unconscious body** (any actor, ally or enemy): he can
  be **stabilized**, no item needed — the player kneels for
  `stabilizeActionSeconds` (3 s; a step taken once kneeling — not the
  key still held from the walk up —, a swing, a jump or a blow breaks
  it off; a ring at the crosshair shows the progress) — or **searched**
  (the container screen). A companion (active follower) is tended
  first: **[E] stabilizes, Shift+[E] searches**; anyone else is searched
  first: **[E] searches, Shift+[E] stabilizes** (the Shift layer of the
  prompt shows only while Shift is held, and a Shift+[E] never dodges;
  the prompt aims at a lying body on the ground, not at a standing
  chest); what he
  wore and loses leaves his hands — an actor fights only with the weapon
  his Equipment holds (and still carries); an empty hand strikes with the
  Fists (`WeaponForm` "Fists", no model), an NPC with bare hands flees an
  armed opponent, and fists finish no one. **[F] finishes**
  him: a heavy of the equipped weapon charges while [F] stays held (the
  same ring) and strikes at full charge, landing on him whatever the
  blade's path; released early, it is called off; the crime pass applies.
  An active follower on the ground is spared (no [F], the blade passes).
  **A follower stabilizes** too: an active follower out of combat (not
  on a Stay order) runs to the nearest unconscious ally within
  `aidSearchRadius` (30 m) — the player or another active follower, still
  dying, not already tended by another — kneels by him
  (`State.Tending`) for `stabilizeActionSeconds` and stabilizes him; a
  fight, a dialogue or his own fall breaks it off. The defeated player
  waits for this in real time under a dark veil, up to `aidWaitSeconds`
  (30 s) and only while such a follower stands within reach; then the
  fade and the time skip run as before (stabilized, he wakes; the toast
  names who knelt by him). **Shift+[E] on a body** (unconscious or
  dead) is a tap-or-hold gesture: released before `interactHoldSeconds`
  (0.5 s) it runs the Shift layer's action (a corpse is searched on
  both layers), held that long (the ring shows it) it lifts him onto
  the shoulder. Carried, the player moves at `carrySpeedFactor`
  (½) of his pace, weapon away, no sprint, jump, dodge or sneak; [E]
  lays the body down across in front of him, and so does his own fall or
  a fade (a door, sleep). **[E] held grabs**: an object on the ground
  (a tap still takes it) or a small prop (a StaticForm that snaps to the
  ground and carries no light, flame or sound) no larger than
  `grabMaxRadius` (0.6 m, its largest half extent) is lifted ahead of
  the eye and stays up by itself — weapon away, his pace unchanged, kept
  out of his capsule and above the ground under it. **[E] sets it
  down** (lowered to the ground ahead, then left at rest); **[F] throws it** along the look,
  a little lofted, at `throwMinSpeed` (4 m/s) — held, [F] charges the
  throw (the ring) up to `throwMaxSpeed` (14 m/s) over
  `throwChargeSeconds` (1 s) and lets fly on release. A fall or a fade
  drops it. The
  grabbed thing becomes physical for good: a dynamic body cooked from
  its mesh (`grabDensity` kg/m³ over its bounding box) — the same loose
  props the earth spirit's seized rocks are (`game/scenes/LooseProps`) —
  and the save keeps where it came to rest. Not built yet:
  - the finish chance's **motives** (an animal wants to eat, an enemy
    avenges a dead relative) as bonuses on the per-actor %;
  - quests tell three outcomes apart: **kill X**, **molest X** (beaten,
    never killed) and **capture X** (knock out, tie up, carry, stabilize
    so he does not die on the way).

  Charged heavy as the killing blow → chance of **dismemberment** (death
  in constitution/2 minutes; head = instant). Player + essential companions are
  immune to dismemberment.

> **6 slice:** posture + posture damage + posture→0 ⇒ `State.Staggered` (timed),
> reusing the `Combat.cpp::updateLifeState` pattern. Full critical-weakness /
> shaken / dismemberment / bleed-out timers are `[7]`.

## 5. Injuries & permanent statuses

Permanent negative statuses don't fade with time — they recover only over **Rest**
(in-game time without taking a hit; §4/F4) and with treatment. Inflict is gated:
a low base chance (from the hit) **× resonance-resistance** (§2 — with non-negative
resonance the injury **cannot** apply; with negative onyx `d`, the chance is scaled
by `|d|/100`), rolled via the engine RNG (§8). Health injuries are **bruise**,
**cut**, **fracture**, by body part (head/torso/arms/legs). Diseases (energy) and
psychoses (essence) follow the same shape (N3).

Each injury carries an **onyx resonance penalty**, a **per-body-part attribute
malus** (and a leg **speed** malus), and a **recovery time** (in rest-hours; when
it elapses the severity drops one rank, then the injury clears). `N2` implements
this core, and the **aggravation** roll (below); **open/infected** cut sub-states, **treatment items**
(compress/herbs, clean/dirty bandage, alcohol, needle & thread, splint) and the
exact source-probability tables are `[7+]` (a follow-up).

**Bruise** (`Injury.Bruise`, severity light/hematoma; one per body part). Resonance
−1/−2. Recovery 24h/rank.

| Body part | Malus (light / hematoma) |
|-----------|--------------------------|
| head  | grace 0 / −1 |
| torso | strength 0 / −1 |
| arms  | dexterity 0 / −1 |
| legs  | movement speed 0% / −5% |

**Cut** (`Injury.Cut`, light/major/severe). Resonance −1/−2/−4. Recovery 48h/rank.

| Body part | Malus (light / major / severe) |
|-----------|--------------------------------|
| head  | alacrity −1 / −2 / −3 |
| torso | constitution −1 / −2 / −3 |
| arms  | dexterity 0 / −1 / −2 |
| legs  | strength −1/−2/−3 + speed 0% / −5% / −10% |

**Fracture** (`Injury.Fracture`, light/major/severe; longest, max two at once).
Resonance −10/−20/−30. Recovery 72h/rank.

| Body part | Malus (light / major / severe) |
|-----------|--------------------------------|
| head  | alacrity −1 / −3 / −4 |
| torso | ego −1 / −3 / −4 |
| arms  | dexterity −1 / −2 / −3 |
| legs  | strength −1/−2/−3 + speed −10% / −25% / −40% |

A second injury of the same type on the same part **aggravates** it (severity +1,
capped). **Aggravation roll** (docs/FOLLOWERS.md §2, for every actor): a wound
landing on an already-wounded body risks death or a worse wound — first a death
roll at `aggravationDeathChancePerSeverity` × (worst severity carried + 1), i.e.
5 / 10 / 15 % by default, then a worse-wound roll at `aggravationWorseChance`
(40 %: the new wound lands one rank up). Death is never instant: the actor is
knocked out (`knockOut`) and dies of the unconscious clock unless stabilized (§4).
A first wound never aggravates and draws nothing (`rollAggravation`,
`inflictInjury`). Maluses feed the stat system through `StatModifiers`; the resonance
penalty feeds the onyx channel (so it also resists further injuries, §2). Leg speed
maluses need a `movementSpeed` derived stat (added with N2; full utility later).

## 6. Implementation architecture

- **Multiple reflected AttributeSets** (CoreAttributes = the 9; Vitals = the 3
  primary + maxima; Defenses/Offense/Survival as built). The `AbilitySystem`
  current-value overlay aggregates fields across all present sets (key =
  `fnv1a(field name)`, names globally unique). `recomputeCurrent` is generalized
  to multiple sets.
- **Derived pass = C++ calculators + data constants** (§2.7/§6). A
  `DerivedStatRegistry` of `{ target, sourceSetMask, fn(StatView) }`. Order:
  base → derived value (`override ?? formula(attributes)`) → effect modifiers →
  clamp. **Opt-in**: a calculator runs only when its source sets are present, so
  the Phase-3 combat (TrainingDummy with authored maxHealth) stays unchanged.
- **Override / offset for non-humanoids** (§6 concern raised by the dev): humanoid
  formulas assume attributes 1–20; a monster (e.g. 90% armor) or legendary item
  authors a per-stat override/offset in data → the formula is bypassed. Keeps
  recomputation (never stale) while covering out-of-range stats.
  **IMPLEMENTED for maxHealth (2026-07-12, the archer-flees bug):**
  `ActorForm.maxHealth > 0` = the balance override — the Spawner seeds
  `AttributeSet.maxHealthOverride` and the calculator returns it instead of
  the formula (a bandit really has its authored 35); `0` = the attribute
  formula (the Player's record — his max progresses with attributes).
  Resonance's % and effect modifiers still apply after, per the order above.
  Other stats keep the infinite-Override-effect route until a case bites.
- **Resonance** integrates into the derived pass: scales maxima by `(1 +
  resonance%/100)`, offsets linked attributes by `trunc(resonance/15)`, applies
  the Harmony cascade.
- **Game clock** (`GameClock`, timescale ×10) backs time-based stats (regen,
  survival, rest, injury recovery).
- **§2.9**: derived stats are *recomputed*, never set directly; survival/resonance
  mutate through the resonance/effect path. **§8**: any probability roll
  (injuries, dismemberment) goes through the engine RNG. **§5**: constants,
  overrides, and sets are moddable data.

See `docs/PHASE-6.md` for the brick-by-brick build of the 6 slice.
