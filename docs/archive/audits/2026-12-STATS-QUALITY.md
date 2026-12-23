# Revue de qualité du code des stats — 2026-12-14

> Archivée depuis `docs/STATS.md`. Tout est fait sauf ce que `docs/STATS.md` garde en tête.

**Code quality TODO** (file-by-file review, 2026-12-14). The core is
sound (trait tables with `static_assert`, single-writer timers,
sim-pure arbiters, one strike resolver, no §2.9 violation); the debt is
in state that outgrew those patterns and in game-side god functions.
Most important first:
1. ~~**Bug — fall and drowning are not unmitigated**~~ — **done**:
   `enum class Mitigation { Full, None }` on `DamageEvent`; `None` lands
   the channels on health as they are (no flat, no %, no prone factor);
   fall and drowning use it instead of the penetration-1000 fake; the
   test checks exact values (9 m = 50, not 36).
2. ~~**Life state as an enum**~~ — **done**: `enum class LifeState
   { Alive, Unconscious, Stabilized, Dead }` (`gameplay/stats/
   LifeState`), saved as `CombatState.life` (replaces `dead`);
   `setLifeState()` the only writer (clocks reset on a change, the
   three tags kept as mirrors for data); `updateLifeState` /
   `killActor` / `stabilize` / `tickUnconscious` / `knockOut` go
   through it; readers use `lifeState()` / `lifeStateOf(entity)`
   (ActorKit) with `isDown()` / `outOfFight()` (`downedOrDead` gone);
   `Npc::dead/downed` stay scene mirrors written from it; `hasTag()` in
   AbilitySystem. Damage no longer includes Combat. A stabilized body
   now reloads stabilized (its tag used to be lost). Old saves: a
   corpse saved before reloads unconscious (`dead` is no longer read).
3. ~~**Player body control as an enum**~~ — **done**: `enum class
   BodyControl { Free, Staggered, Prostrate, Fallen, Kneeling,
   Carrying, Grabbing }` decided sim-pure by `decideBodyControl`
   (`gameplay/combat/PlayerAction`), one row of `kBodyControlTraits`
   per state (`handsBusy`, `losesSwing`, `reeling`, `canMove`,
   `canJump`, `canSprint`, `canDodge`, `lying`); `StanceFrame` carries
   the one value, the three early-outs of `updateStance` are one
   `releaseHands()`, locomotion reads the row. Two behaviours follow
   the table: a prostrate player always counts as reeling (the tags
   used to be read apart) and no longer pays the sprint cost while on
   the ground.
4. ~~**InteractionController**~~ — **done**: `enum class Hands
   { Empty, Arming, Kneeling, Carrying, Grabbing }` + one target +
   `setHands()` (the only writer; it restarts the state's clock);
   `GrabPhase { Held, SettingDown, Charging }` + one clock instead of
   the sentinel floats; `enum class Fade { Clear, Out, In }` + one
   armed `AtBlack` (Travel / Rest / Action), `beginFade()` /
   `tickFade()`. `update` is the frame's order only: `scanPrompt`,
   `labelFor`, `onInteract`, `onInteractAlt` (one exhaustive
   `PromptKind` switch each), `tickFade`. Files by concern:
   `InteractionController.cpp` (prompt and dispatch),
   `InteractionBodies.cpp` (kneel, tap-or-hold, carry),
   `InteractionGrab.cpp`, `InteractionFade.cpp` (fade, travel, rest),
   helpers shared through `InteractionDetail.hpp`. Not validated in
   game yet (compiled only).
5. ~~**PlayerDefeat**~~ — **done**: `Phase { Standing, Finishing,
   AwaitingAid, FadingToSkip, Dead }`, `enter(Phase)` the only writer
   (it restarts the phase's clocks), `beginSkip()` arms the fade;
   `awaitingAid_` is gone. Not validated in game yet (compiled only).
6. ~~**NpcCombatController**~~ — **done** for the override chain:
   the healer band, bare hands against a weapon and the finisher are
   `CombatSituation` inputs (`supportBand` / `supportDistance`,
   `bareHanded`, `targetArmed`, `finishing`) read by the sim-pure
   `gameplay::resolveCombatMove(move, situation)`, applied after the
   brain (C++ or script) and tested headless. `update` itself is still
   long: splitting it stays open.
7. ~~**Duplicates**~~ — **done**: `recomputeCharacter` (the 3-phase
   recompute), `registerExpiringDecays` (the decay pre-scan),
   `gameTimeArgsFor` everywhere, `rollUnderDissonance` (injuries and
   afflictions), `statBlockOf`, `finish`, `needsAid`, `kPrimaryChannels`
   (channel → attributes → max), `kAttributeEndurances`, `armorSlotOf` +
   `kArmorSlotNames`, `gearPower` over `kDamageTypes`. Left open: the
   player kneeling to stabilize does not carry State.Tending (the anim
   graph reads that tag — needs a visual check before it is mirrored).
8. ~~**Correctness of results**~~ — **done**: `GameTimeResult::died`
   is true when death fires in the last chunk of a skip;
   `UnconsciousEvent` stays (the headless tests read it).
9. ~~**Per-frame effect churn**~~ — **done**: `syncTaggedEffects`
   compares the infinite effects under a tag with the wanted list and
   re-applies only on a difference; injuries and survival needs go
   through it.
10. ~~**Magic numbers to tuning**~~ — **done**: `StatsTuningForm`
    gains `penetrationAttributePivot`, `encumbranceBase`,
    `encumbrancePerStrength`, `encumbrancePerConstitution`; the rule
    constants are named (`kHarmonyFirstShare` / `kHarmonySecondShare`,
    `kResonancePerAttributePoint`, `kFractureHealthFraction`, `kNeedMax`,
    the `kEncumbrance` table); the rest text reads
    `comfortableSleepHours`; the scene's tag literals are `tags::`
    constants. Left as code tables: the injury malus tables and the
    vitality formula.
11. ~~**Split `StatsTuningForm`**~~ — **done**: five singleton Forms,
    `StatsTuningForm` (attributes, derived stats, regen, statuses,
    survival, injuries, age), `CombatTuningForm` (stagger, prostrate
    window, unconsciousness and defeat, guard, dodge, bow, falls),
    `NpcTuningForm` (NPC and enemy behaviour: heavy and guard odds,
    archer spread, call for help, walk and patrol, crime witnesses and
    bounties, barter and vendor restock), `FollowerTuningForm` (follow
    bands, powers, party caps, banter, mercenaries) and
    `PlayerFeelTuningForm` (movement mapping, interaction, carrying and
    throwing, swimming, pickpocket, HUD scale). The code carries them
    together as `gameplay::GameTuning` (`tuning.stats` / `.combat` /
    `.npc` / `.follower` / `.feel`), resolved by
    `resolveGameTuning`. `applyBlock` takes a `BlockParams`.
12. ~~**Clean-up**~~ — **done**: `updateStagger` / `updateParalysis` /
    `updateCritWindow` removed, `bleedBurstDamage` removed (unused,
    absent from the data files), `combatMoveName` reads
    `kCombatMoveNames`, plan tags and history comments rewritten.
