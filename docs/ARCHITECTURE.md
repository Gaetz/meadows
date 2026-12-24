# ARCHITECTURE — how the engine is put together

> The one reference for what lies under the features: layers, data model,
> world, gameplay core, scripts, threads, saves, and the rules between them.
> `CLAUDE.md` §2 holds the invariants; this says how they are kept, and what
> was learnt keeping them. Read the section that covers what you touch.
>
> Written on 2026-12-23 from the phase and chantier journals, checked against
> the code. The journals themselves: `docs/archive/`.

## 1. Layers

```
game (scenes, controllers, panels, data)          true-adventurer + meadows-runtime
  script (Lua)    quest (quests, dialogue)        meadows-script, meadows-narrative
    world (cells, spawners, generators' bridges)  meadows-world
      gameplay (GAS, stats, combat, AI, saves)    meadows-gameplay
        data (Forms, plugins, resolver)           meadows-data
          engine                                  meadows, meadows-ecs, -render,
                                                  -physics, -audio, -ui
```

- `world` stands **above** `gameplay`: the spawner wires the GAS components.
- `engine/*` includes nothing of the game. Its runtimes take **flat
  parameters**; the mapping from Forms lives in `world/`, `gameplay/` or
  `game/` (`world/scene/AnimBridge`, `world/scene/CharacterBridge`,
  `world/building`, `world/dungeon`, `game/scenes/RenderTuningIo`).
- The simulation includes nothing of rendering. The link itself proves it:
  the `meadows-simlink` target links the whole simulation without
  `meadows-render`.
- External libraries stay behind a pimpl: no flecs type outside
  `engine/ecs` and the systems, no Jolt, RmlUi, miniaudio or sol2 type in any
  public header.

**The guard.** `tools/scripts/layers_audit.py` reads every include, gives each
module a rank and fails on an edge that climbs or a cycle that is not in
`tools/scripts/layers_baseline.txt` (`ctest -R layers_audit`). Ranks: core and
platform 0; reflect 1; ecs, rhi, assets, terrain, nav, dungeon, building, rock,
data 2; anim, physics, audio, fx 3; render, ui 4; engine root and gameplay 5;
world 6; script and quest 7; game 9. A new module takes a rank in the script. A
fix that breaks a cycle removes its line from the baseline in the same commit:
the baseline only shrinks. What it still tolerates: `game ↔ game/scenes ↔
game/ui`, which will fall with `LandscapeScene` (§9).

## 2. Data model

### 2.1 Reflection
`engine/reflect/Reflect.hpp`: `REFLECT_BEGIN / REFLECT_FIELD / REFLECT_END`
beside the type. Field ids are the FNV-1a hash of the name, so **appending a
field is safe and renaming one breaks files**. Reflection is **flat**: no
containers, no nested structs. `EnumTable` gives a field a closed vocabulary
(`data/forms/Vocabularies.hpp`), `FieldLane` a lane in a GPU block,
`FieldFlags` such as `Transient` keep one out of saves.

### 2.2 Forms and child records
Everything whose number varies is a **child Form with a `parent` GUID**
(`data/forms/FormQuery.hpp`: `childrenOf`, `collectChildren`, `forEach`,
`findByEditorId`, indexed): a loadout entry, an animation event, a quest task,
a dungeon spawn. A mod adds one without touching the parent, and two mods
adding one each do not conflict. Lists inside a field would patch badly: that
is why they do not exist.

`Form::id` is identity, not payload, and is not reflected. A quaternion is
written `[x, y, z, w]`.

**An item of its own** (`gameplay/inventory/MadeItem`): a sword with its own
edge or its own name is a Form made at runtime from a base, `madeFrom` naming
the authored one. Items stay GUIDs everywhere, so nothing that reads one
changes, and two made items never stack. Its GUID comes from the place it was
made at (`madeItemId`): the same world makes the same items, and making one
twice gives back the first. Why not an instance beside the Form, with a list of
overrides: some fifty places read an item as a GUID that leads to a Form, and
each would have had to learn the second way.

### 2.3 Resolution
`data/plugins/Resolver`: plugins in load order, last writer wins per field.
A second `create` counts as a patch; a wrong type is skipped; the result does
not depend on file order. **A patch with no creator waits**
(`FormDatabase::awaitForm`): the world makes most of its forms after the
resolve, and what a mod or a save says of a chest in a dungeon is laid over it
the moment `add()` receives it, and again when a generator rewrites it.
Conflicts are reported with who wrote what. `data::validatePlugins`
(`cooker validate`) turns dangling GUIDs, orphan patches and missing
dependencies into errors.

`data::loadPluginStack` reads `game/data/plugins.toml` for the game, the
editor and the tools. Files are TOML; `BinaryFormat` is the cooked form.
Unknown types are skipped with a log.

New Form types are registered in one place, `game/AllForms.cpp`; the game, the
editor, the cooker and the tests all use it.

### 2.4 Tools write plugins
`data::EditSession`: drafts by reflection, undo and redo, export of the
difference. `data::RecordStager` puts whole records live from code. No tool has
a file format of its own. Known trap: some saved tunings capture whole records,
so a field added later stays frozen at its value of that day.

### 2.5 Assets
`AssetDatabase`: GUID → path, last layer wins; fed by the `[assets]` table of
each plugin.

## 3. World

### 3.1 Cells and references
A `ReferenceForm` names its cell; a cell has no list. Moving a reference is
patching one field, disabling it another. `world::WorldModel` is the index
built from the resolved database.

**Any outdoor square exists.** A cell's GUID derives from
`(worldspace, x, y)` (`world::cellGuidFor`); `WorldModel::materializeCell`
creates the `CellForm` the first time something is put there. The editor, the
dungeons, the villages and the exported maps all go through it.

A reference with **no cell** is persistent: the player, an active companion.
Recruiting is patching `cell` to null.

### 3.2 Streaming
`CellStreamer` keeps a ring round the player and loads one cell a frame when a
line is crossed; travels and the first ring load whole, behind the fade.
`CellLoader` spawns the references and calls `beforeUnload` before it drops
them, which is where their state is captured (§6). A partly filled ring must
stay marked incomplete, or the streamer stops filling it.

### 3.3 Spawning
`world::Spawner::spawn`: base form → category (`FormCategory`) → common
components by reflection → the category's hook. **Prefabs** expand there:
a child's GUID is `Guid::combine(instance, template)`, so saves and patches can
name it. A template never spawns alone.

flecs ids carry a generation and are **never saved, indexed or interpreted**:
identity is `RefId`. Do not add or remove components while iterating a query;
gather, then change.

### 3.4 What the generated world costs in memory
`state = generation(seed) ⊕ what the player changed`. What the seed can give
back is thrown away and rebuilt; only the changes are kept. Chunks, tiles and
entities are bounded by their ring. Changes grow: a touched reference is a few
dozen bytes, but a **sculpted chunk is about 17 KB, kept in RAM for the whole
game**. If digging becomes a mechanic, these need a region file beside the
save. An NPC out of the ring is not simulated: its schedule says where it is
when it comes back.

A plant from the scatter is not a reference and has no lasting identity
(`docs/PAYSAGE.md` §5.5).

## 4. Gameplay core

### 4.1 Tags
Dotted names, interned; `TagContainer` counts its sources and holds every
ancestor, so `has("Status")` is true with `Status.Burning`. They are data, not
flecs tags.

### 4.2 Attributes and effects
`AttributeSet` reflects the **bases**; the current values are an overlay on
`AbilitySystem`, rebuilt by `recomputeCurrent`: `(base + Σ add) · Π multiply`,
an override wins, then clamps. `EffectForm` is one modifier (two at most), a
duration policy and one tag per slot; a richer effect is several effects. The
pipeline is a flat sequence on purpose: branches are tags and conditions, since
a graph does not patch by field.

Damage goes through the damage path (`gameplay/stats/Damage`): typed channels,
armour and resistance, posture, life state. One function resolves a strike for
the player, the NPCs and arrows (`gameplay/combat/MeleeStrike`).

### 4.3 Abilities
`tryActivate`: tags, conditions, cooldown, cost, then the effects and the
optional `script`. Cost and cooldown are effects.

### 4.4 Conditions
`ConditionForm` children, all of which must pass, `negate` turning one round.
**The one evaluator** for abilities, dialogue, quests and animation graphs. A
new clause is one entry in its table (`gameplay/condition`).

### 4.5 Events and cues
`gameplay::EventBus`: named events, handlers in subscription order. Quests
advance on them, scripts listen to them, triggers and combat send them.
**Cues** are the way out to the senses: the simulation emits `Cue.Hit.Slash`,
`CueTable` finds the closest `CueForm` (`Cue.Hit` failing that), and the game
plays its particles, sound and camera shake. The simulation never knows what
was shown.

### 4.6 NPCs
`ActorForm` is the whole definition of a character: look, graph, schedule,
dialogue, and by children its loadout, abilities, tags, trade. Schedules are
functions of the hour (`gameplay/ai/ScheduleSystem`), interrupted by combat and
dialogue, evaluated again on return. Perception is a component
(`world/ai/Perception`) over the shared `SpatialIndex`. The combat brain is C++;
a `brainScript` in Lua may take its decisions (`docs/BOSS-SCRIPTING.md`).
Navigation stands behind `nav::Navigator`: terrain grid, interiors, a dungeon's
baked `NavGrid`.

## 5. Scripts, quests, dialogue

- **One sandboxed Lua VM** (`script::Vm`): no `os`, `io` or `math.random`;
  `rng()` is seeded. `self` is a handle: `self.x` reads and writes
  `ScriptVars`, attributes are read-only, effects go through
  `self:applyEffect`.
- `wait(t)` suspends a coroutine held by a central scheduler. Its context points
  at components: the entity must live through the wait.
- Quests are states, branches and tasks as records, advanced by events;
  dialogue is a tree of nodes, options gated by conditions, a node sending its
  event when entered. Nothing binds a quest to a *generated* place or person
  yet: a quest names its targets by GUID or tag.

## 6. Saves

**A save is a plugin**, resolved last (`gameplay/save`, `game/SaveGame`).

- `captureActor` walks the reflected components of the actor kit
  (`ActorKit.hpp`); `SavedStatsForm` is generated from them. A field left out
  must be listed with its reason: a test holds the list.
- Bases and active effects are saved; current values and most state tags are
  derived again. An active effect does not know its Form: the row is saved.
- Record GUIDs derive from the reference: saving twice gives the same file.
- **The pending layer** (`PendingSaveLayer`) is the same thing in RAM: a cell
  that unloads leaves its changes there and finds them again. Saving to disk
  writes it out.
- A patch on something that no plugin creates (a prefab's child, a generated
  thing) would be dropped by the resolver: the save writes it as a **whole
  created record**, and the spawner steps aside for it.
- `SavedStatsForm` present = "this actor was captured": its loadout is not
  rolled again, even if its bag is empty.
- **A save starts from the one that was loaded** (`PendingSaveLayer::
  restartFrom`): a place not visited since keeps what the older save said of it.
  A session patch goes over the loaded one field by field, because it only says
  what differs from the *resolved* reference, that save included.
- **Made items** (§2.2) are written whole, defaults included, when a record of
  the save names them (`appendMadeItems`): kept as long as somebody or something
  holds them.

**The world of a save** (`game/WorldIdentity`). The world is made again, never
saved; `WorldStateForm` says which one it was: the seed, the versions of the
terrain, continent and dungeon generators, `kWorldPlanVersion` (what is laid on
a baked map by code with no version of its own: village buildings, dungeon
sites; bump it by hand), and the maps' bake key, which also covers every
generation parameter, a mod's included.

- The seed comes from the loaded save, else from the new-game screen, else from
  the data (`LandscapeScene::chooseWorld`). `tuning.terrainSeed` is only the
  default; code reads the scene's copy, never the record.
- Another seed re-enters the scene: everything is built from it. The new-game
  screen proposes the seed already loaded, whose world is baked; a drawn one is
  a choice, for it costs minutes.
- **When the generators changed** (`WorldMatch::Changed`), the game goes on in
  the world they make today: the player keeps all they carry, is told, and is
  set down on dry ground near where they stood (at the map's start, if that
  was inside a dungeon that is gone). What the save says of a place that
  no longer exists lies idle. An older save, with no record, is trusted.
- Two other rules were possible, and stay so before a release: keep each game's
  baked maps beside its save (its explored maps never move; 77 MB a map and
  130 MB a continent), or keep the old generators in the code. Both cost more
  than they give while the generators change every week.

## 7. Threads

- **The main thread owns the ECS world and the GPU.** Workers get a copy or an
  immutable `sptr`, and give their result to a `core::ConcurrentQueue` drained
  at a fixed point of the frame, in an order that does not depend on who
  finished first. Never `JobSystem::wait` in a frame.
- `core::JobSystem` is for tasks; flecs systems stay single-threaded, and so
  does Jolt (determinism).
- **Extract, then draw.** The game fills a `RenderSnapshot`
  (`engine/render/SceneView.hpp`) that holds everything the renderer reads; the
  renderer never sees the world.
- **Nothing blocks on an asset.** `ResidencyCache` (textures, meshes): asked for
  → pending, a placeholder drawn → decoded on a worker → uploaded on main. A
  *generation* number drops the results of a world that is gone.
- A job must not capture `this`: it holds a `sptr` to a shared block, so an
  orphan job finishes harmlessly.
- `core::ChunkStreamer` is the pattern for rings of generated things.

## 8. Engine modules: what to know before using them

- **Physics** (`engine/physics`): the character is a kinematic capsule moved by
  intent. No root motion: animations play in place at the speed walked. Triggers
  are analytic boxes (`world/scene/TriggerSystem`), since the capsule is not in
  Jolt's broad phase.
- **Animation** (`engine/anim`): headless; graphs, gaits and layers in data,
  events on the clips. `docs/PERSONNAGES.md`.
- **UI** (`engine/ui`): RmlUi, documents found through the plugins, screens in a
  stack (`UiScreenForm`). One `UiSystem` per process. A `data-model` never goes
  on `<body>`, never nests, and its slots are fixed when it is created. In
  `game/`, write `::ui::` (`game::ui` hides it).
- **Audio** (`engine/audio`): fixed buses; `ma_sound_group` needs a stable
  address. Null backend in tests.
- **Particles** (`engine/fx`): simulated on the CPU, handed over by the
  snapshot.
- `Defines.hpp` only forward-declares glm: include `glm/glm.hpp` where a member
  is a vector.
- Reading back from the GPU goes through a staging buffer, never the working
  one.

## 9. The scenes

`LandscapeScene` is the game: it owns the renderer, the world and some thirty
controllers and directors (`PlayerController`, `NpcDirector`,
`InteractionController`, `QuestDirector`, `SandboxWorldController`,
`MapDungeons`, `VillageBuildings`, `SaveController`…). It is still 6 500 lines,
the main debt of the code. New behaviour goes into a controller that receives
what it needs in a `Context`; the decision itself goes down into `gameplay/` or
`world/`, where a test can reach it.

Other scenes: the database editor, the tree and rock creators, and the 2D test
scenes of the beginnings (`CombatArenaScene`, `StatsScene`).

Building trap: the data in `game/data` is copied to the build folder. Edits
exported by the game land in the copy: bring back by hand what must stay.
After changing a type that many files share, a stale object can corrupt memory
in ways that look like a real bug: rebuild clean before hunting it.
