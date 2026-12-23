# CLAUDE.md — Meadows

> Guidance for any Claude Code instance working in this repository.
> The dev's latest word beats this file, and this file beats older docs.
> When this file turns out wrong or stale, say so and propose the edit:
> never bend the work to a rule the project has outgrown.
>
> **Section numbers are stable**: the code and the docs cite them (§2.9, §5,
> §8…). Rewrite a section in place; never renumber.

---

## 1. What this project is

**A first-person, semi-realistic, open-world RPG whose whole world is
generated**: terrain, water, vegetation, buildings, dungeons, characters,
treasures and, in time, the people, their stories and their quests. It runs
on Meadows, a custom C++20 engine by a solo developer (professional C++ /
graphics programmer).

The order of things:

1. **The generated game** (the "sandbox") is the product. An endless graph
   of maps, each made when the player comes near, all from one seed.
   Priorities are judged by it.
2. **The story mode** comes only if the generated game is a commercial
   success, and pays for designers and artists. Until then: no work for it
   alone. What it will need is already the way we build — generators whose
   output can be taken over by hand (§2.12), editors that write plugins (§5).
   The story mode that exists today (the hand-made village, its quests) is a
   test bed, not content to grow.

What follows from it:

- **There is no artist and no designer.** Content comes from a generator,
  from data, or from CC0 sources. A plan that needs hand-made content in
  quantity is the wrong plan.
- **The quality to aim for is variety that holds up**: a player sees a
  hundred of everything. One fine example proves nothing (§2.14).
- **Two assets last**: the simulation (gameplay, data model) and the
  generators. The renderer serves them, and it is part of the product: the
  game must look good.
- **It must run well on both of the dev's machines** (§3.1): the MacBook Air
  M1 is the floor to hold, the RTX 4070 PC the comfortable target.

---

## 2. Architecture invariants

Load-bearing decisions. Breaking one needs the dev's agreement; working
inside them does not.

1. **Renderer behind an RHI.** Nothing outside `engine/rhi/backends/` calls a
   graphics API. **Vulkan is the renderer** (MoltenVK on macOS); new features
   are written for it alone. The GL backends are frozen: no parity work.

2. **Forms vs References.** A **Form** is a definition: data, reflected,
   moddable. A **Reference** is an instance placed in the world, with its own
   overrides; references are ECS entities. Gameplay never *mutates* a Form
   at runtime. Generators *create* Forms at runtime, and that is normal
   (§2.12).

3. **Reflection is the keystone.** Every Form and component registers its
   fields; serialization, patches, saves and editors follow. No per-type
   serialization code.

4. **One layering mechanism.** Base data, generated records, mods and the
   save are layers of field-level patches, last writer wins per field (§5).
   No parallel save or override system.

5. **Stable identity by GUID**, never by load order. What is generated
   derives its GUID from the seed and its place (`Guid::combine`): the same
   world gives the same identities, so a save lands on them.

6. **Gameplay knows no renderer and no platform.** The game itself is 3D and
   first person: 3D is assumed freely.

7. **Entities are spawned by per-category C++ spawners**, in one place, fields
   applied through reflection. Richness comes from GAS (§6), scripts and
   generated data, not from free-form component composition.

8. **Per-entity state lives in reflected components**, not in Lua tables.
   Scripts are shared and stateless. Latent waits are ability tasks.

9. **Attributes change only through GameplayEffects**, or through the
   execution calculations of the damage path and the character tick (they
   write `BaseValue`s and recompute). Nowhere else.

10. **Simulation and generation run headless.** `gameplay/`, `world/`,
    `data/`, `script/`, `quest/` never include `engine/platform|rhi|render`;
    `engine/*` never includes `data/*`. This is what lets a test bake a
    thousand dungeons.

11. **Reuse before build.** Name the existing system a new need extends
    before writing one. When nothing fits, build the new one and say why in
    the plan or the journal. Two mechanisms for one job is the fault to
    avoid, not novelty.

12. **A generator is a pure function whose output is ordinary data.**
    `(seed, place, parameters) → records`, the same Forms and references a
    human would author. So every game system works on generated content with
    no special path, every editor can take it over, and a mod can patch it.
    Meshes and textures too heavy for records are a cache, rebuilt at will.
    The parameters are Forms: themes, types, tables, palettes.

13. **Same seed, same world, on every platform** (`docs/DETERMINISM.md`):
    `dmath::`, total orders, no walk over an unordered container, a
    `core::Rng` of its own for each generator: a draw added to one must not
    move another. **A save pins its world**: the seed, and the generator
    version it was made with. *(To build: today a save holds neither.)*

14. **A generator is judged on many seeds.** Each ships with a validator (the
    hard rules: reachable, on the ground, not in water), metrics with targets,
    and a contact sheet or bench. A defect is fixed in the rule that made it,
    never by a special case for the seed that showed it.

---

## 3. Tech stack

C++20, CMake + CPM (versions pinned in `CMakeLists.txt`, the reference for
them). SDL3, GLM, Vulkan, flecs, Jolt, Lua/sol2, RmlUi (game UI), Dear ImGui
(dev tools), miniaudio, cgltf, spdlog, doctest. Authoring in TOML; cooked
binaries at runtime (`tools/cooker`). Adding a dependency: ask.

### 3.1 Platforms

Developed on two machines, and both must build at all times:
- a **MacBook Air M1** (macOS, Vulkan through MoltenVK);
- a **PC with an RTX 4070**, under **Windows** and **Linux**.

There is no CI: a session sees one machine only. Write portable code, and say
what could not be checked on the other systems.
- Per-OS code lives in `engine/platform/` only; no native header in a `.hpp`.
- The OS is a compile-time choice, the RHI backend a runtime one.

---

## 4. Layout

| Directory | Holds |
|---|---|
| `engine/` | core, reflect, rhi, render, assets, ecs, anim, physics, ui, audio, fx, nav, platform — and the **generators**: `terrain`, `building`, `dungeon`, `rock`, `character` (flat parameters in, no `data/`) |
| `data/` | Form types, plugin resolution, edit sessions |
| `gameplay/` | GAS, stats, combat, AI, factions, inventory, interaction, save |
| `world/` | worldspaces, streaming, spawners; the bridges from Forms to generators and from their output to records |
| `script/`, `quest/` | Lua VM, quests, dialogue |
| `game/` | the executable: scenes, controllers, HUD, dev panels, data plugins |
| `tools/`, `tests/` | cooker, scripts; the headless suite |
| `docs/`, `userdoc/` | references and journals; user and modder documentation |

Dependencies run `data → gameplay → world → script/quest → game`. Check:
`tools/scripts/layers_audit.py`, `docs/ARCHITECTURE.md` §1.
`LandscapeScene.cpp` is too big: new behaviour goes in a controller or a
director of its own.

---

## 5. Data and modding model

- A **plugin** is an ordered set of **records**; a record creates a Form or
  patches some of its fields. Load order decides, field by field; conflicts
  are reported.
- **Assets** layer the same way, by GUID, through a virtual file system.
- **References** are records too: a plugin adds, moves or disables them.
- **A save** is a layer applied last: what the player changed, never the
  generated world itself.
- **Generated records** sit under the mods and the save: both must be able to
  patch them by their derived GUID.

Whole-record overrides are never the mechanism. Details: `docs/ARCHITECTURE.md` §2.

### 5.1 Conflict arbitration

A synthesis patch is an ordinary plugin loaded last. Forcing a value is always
one more layer, never a second resolver.

---

## 6. Gameplay systems — simplified GAS

Single-player: no prediction, no replication. All of it is data.

- **Attributes** (`BaseValue`/`CurrentValue`), **GameplayEffects** (§2.9),
  **Abilities** (costs and cooldowns are effects), hierarchical **Tags** (the
  vocabulary of the condition evaluator), one **AbilitySystem** per actor,
  player and NPC alike.
- Persisted: `BaseValue`s and active effects; the rest is derived on load.
- The dev wants gameplay systems **complete and characterful**, tried in play,
  not reduced to a minimal subset.

References: `docs/STATS.md` (before `gameplay/stats/`), `docs/SPELLS.md`,
`userdoc/modding-effects.md`.

### 6.1 Factions

Membership is tags; relations are one moddable table.

---

## 7. Rendering

- **Semi-realistic**: physically based materials, scanned CC0 textures,
  realistic bodies, dynamic light and GI. Not low-poly, not flat-shaded.
- Generated content must take light, shadow, GI, fog and weather like the
  rest. A lighting plan states its contract with each (`docs/RENDERING.md`).
- **A frame never waits**: baking and loading run on workers, publish through
  the queue drained at a fixed point, and show a placeholder meanwhile. Main
  alone owns the ECS world and the GPU (`docs/ARCHITECTURE.md` §7).
- Every rendering or generation plan has a measured budget, and its
  optimization is part of the plan, not a leftover. The two machines are bound
  by different things (geometry on the M1): a gain on one is measured on the
  other before it is claimed.

---

## 8. Coding conventions

- RAII, no owning raw pointers, handles across subsystems. No exceptions in
  hot paths; `core::Result` for recoverable errors, `ENGINE_ASSERT` for
  invariants. No global mutable singletons.
- Names, comments and logs in **English**.
- **Comments carry only durable information**: why, invariants, contracts,
  warnings, one-line pointers to `docs/`. Never dates, attributions, old
  values or plan tags. `[cpp-tuning]` marks a constant kept in C++ on purpose;
  a hand-tuned number gets `// hand-tuned`. Contracts in the header, detail in
  the `.cpp`.
- A Form or component registers its reflection where it is declared.
- Generation code follows §2.13; a new generator joins the `SCOPE` of
  `tools/scripts/determinism_audit.py`.
- **Tests are mandatory** for the data model, the resolver, saves, and the
  hard rules of every generator.
- **Two test speeds** (`docs/TESTS.md`): `meadows-tests -tse=slow`
  before a commit; the whole suite, in Release, before a push. A test that
  takes seconds joins the `slow` suite.
- After changing a type shared by many files, rebuild clean if anything
  behaves oddly (`docs/ARCHITECTURE.md` §7).

---

## 9. Where to read

**`docs/MEADOWS-PLAN.md` says which work is open and in what order.** Before
touching:

| Subject | Read |
|---|---|
| terrain, water, ground, vegetation, settlements | `docs/PAYSAGE.md` |
| buildings, ruins, villages | `docs/BATI.md` |
| dungeons | `docs/DUNGEON-GEN.md` |
| characters, animation, first-person body | `docs/PERSONNAGES.md` |
| renderer, RHI, lighting | `docs/RENDERING.md` |
| spirits, spells, fire | `docs/CHANTIER-ESPRITS.md`, `docs/SPELLS.md`, `docs/FIRE-RENDER.md` |
| layers, data model, world, GAS, scripts, saves, threads | `docs/ARCHITECTURE.md` |
| generated worlds being the same everywhere | `docs/DETERMINISM.md` |
| stats, statuses, combat rules | `docs/STATS.md` |
| companions; combat brains in Lua | `docs/FOLLOWERS.md`; `docs/BOSS-SCRIPTING.md` |
| tests | `docs/TESTS.md` |

**One living reference per subject**, at the top of `docs/`: it tells the
present state, the decisions with their why, the lessons, what is open. Keep it
that way: when a brick is delivered, *correct the text*, do not append a diary;
git keeps the story. `docs/archive/` holds the finished journals: history to
search, never the truth about today. No new document when an existing one covers
the subject. `userdoc/` follows whatever a player or a modder can see.

---

## 10. When in doubt

- **Decide and say so** when the choice can be undone. **Ask** when it is
  expensive to undo (data model, save format, identities, dependencies) or a
  matter of the dev's taste.
- Prove headless what can be; look at the rest yourself with a scripted
  capture (`MEADOWS_BOOT`, `MEADOWS_BOOT_CONSOLE`) before showing it.
- A visible defect: analyse the whole pipeline and fix the step at fault. No
  chain of local patches. If it follows your own last change, suspect that
  first.
- Of two pieces of work, take the one that makes the *generated game* richer
  to play.
