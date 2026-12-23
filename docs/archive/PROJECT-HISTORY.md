# PROJECT-HISTORY — the phases, 2026-06 to 2026-07

> Archived on 2026-12-23 from `CLAUDE.md` §9, as it stood. It tells how the
> project was built, 2D first, then toward a hand-made demo. Neither its aim
> (a Skyrim-like demo, Godot as an option) nor its state of the work is
> current: read `CLAUDE.md` §1 and `docs/MEADOWS-PLAN.md`. "§" below refers to
> the `CLAUDE.md` of the time. The phase journals it cites (`docs/PHASE-*.md`)
> are still the reference for the decisions they hold.

**The living roadmap is `docs/MEADOWS-PLAN.md`** (single driver since the
2026-07-05 pivot: the gameplay demo is built in Meadows; work proceeds in
*chantiers*, each planned brick-by-brick when it starts). This section is
the **history** of the phased 2D build-up — kept because each phase's
journal (`docs/PHASE-*.md`) documents decisions you must read before
touching the corresponding systems.

- **Phase 0 — Foundations** (2026-06-12): CMake+CPM.cmake, SDL3
  window/input, logging, job system, math, RHI interface + GL 4.6 backend,
  instanced 2D sprite renderer, ImGui integration.
- **Phase 1 — Data model** (2026-06-12): reflection system, Forms,
  **field-level patch resolution**, text↔binary cooker, GUID asset DB.
  **Journal: `docs/PHASE-1.md` — read it before touching the data/modding
  model** (the non-obvious decisions live there).
- **Phase 2 — ECS + world model** (2026-06-13): entities/components,
  worldspace→cell→reference hierarchy, 2D world populated.
  **Journal: `docs/PHASE-2.md` — read before touching ecs/world.**
- **Phase 3 — Gameplay 2D + GAS core** (2026-06-14): player controller,
  2D collision/triggers, inventory/items, simplified GAS (attributes +
  effects + tags + abilities), combat as effects, grid-A* AI, factions,
  perception. Lib `meadows-gameplay`. **Journal: `docs/PHASE-3.md` — read
  before touching gameplay/GAS.**
- **Phase 4 — Scripting, abilities & quests** (2026-06-14): Lua (sol2)
  VM, event dispatch, scripts on forms/refs, tag-based condition evaluator,
  quest state machines + aliases, dialogue trees. Libs `meadows-script` +
  `meadows-narrative`. **Journal: `docs/PHASE-4.md`.**
- **Phase 5 — Multithreading architecture** (2026-06-15): the thread
  model, the **JobSystem-vs-flecs-scheduler boundary**, and the async
  asset-residency path (§7: background decode → main-thread GPU upload,
  never block spawn or the frame). Three rules constrain new code daily:
  - **Decouple ≠ thread.** The sim produces a self-owning **render
    snapshot** each frame (`extractScene` → `RenderSnapshot` →
    `submitSnapshot`, `game/SceneSubmit`); the renderer never touches the
    `World`. So where the consumer runs is a **scheduling policy, not an
    architectural invariant** — sim+render on the main thread stays the
    default, and the strict snapshot keeps a render thread cheap to add.
  - **JobSystem owns task parallelism; flecs systems stay
    single-threaded** until profiling says otherwise. Orthogonal axes —
    do not conflate them.
  - **Main owns the ECS world and the GPU; a worker touches neither.**
    Workers publish into a non-blocking completion queue, drained at a
    fixed point each frame in a **deterministic order** (never
    `JobSystem::wait()` on the frame thread) so completion order never
    perturbs the engine RNG or saves (§8).

  **Journal + crash postmortem: `docs/PHASE-5.md` — read before touching
  `game/SceneSubmit`, `engine/core/`, or `game/TextureCache`.** Build
  lesson: after a shared-type layout change, do a **clean rebuild** (ninja
  header-dep miss → stale-obj heap corruption).
- **Phase 6 — Character stats: vertical slice** (2026-06-15): 9
  attributes → 3 primary stats (Health/Energy/Essence), **Resonance**
  (hidden signed stat) + **Harmony** cascade, derived secondary stats via
  C++ calculators + data constants, typed-damage → armor/resistance →
  health+posture pipeline with stagger, game clock, survival→resonance
  loop. **Journal: `docs/PHASE-6.md`; design: `docs/STATS.md`.**
- **Phase 7 — Permanent-status & resonance mechanics** (2026-06-17):
  seeded engine RNG (`core::Rng`, §8), `StatsTuningForm` (Phase-6
  constants → moddable data, §5), stat-bearing **items/equipment**,
  **rest/sleep** recovery, status **buildup**, body-part **injuries**,
  **diseases/psychoses**, **drugs + harmony break**. Everything routes
  through `EffectForm`/`applyEffect` (GAS unification). **Journal:
  `docs/PHASE-7.md`; design: `docs/STATS.md`; modder reference:
  `docs/MODDING-EFFECTS.md`.**
- **Phase 8 — Combat 2D dynamique (PARTIELLE, absorbée) :** steps 1-3
  faits (tick multi-combattants, contrôleur joueur move/dodge, attaque
  mêlée à dégâts typés) ; la scène CombatArena reste le banc d'essai GAS.
  Le reliquat (IA ennemie, PNJ repos/marchand) est absorbé par le
  **chantier « vivant »**. **Journal: `docs/PHASE-8.md`.**
- **Phases 8.5 → 14 — ABSORBÉES par `docs/MEADOWS-PLAN.md` (2026-07-06)**,
  à une exception près : la *validation Godot* (ex-Phase 8.5) est
  **reportée post-démo**, son scope conservé dans
  `docs/SIMULATION-AND-PRESENTATION.md` — le seam sim/présentation (§2.10)
  reste un invariant prouvé par les tests headless.

> **WHERE THE PROJECT IS (2026-07-06) — the roadmap now has ONE driver:**
> **`docs/MEADOWS-PLAN.md`** (décision 2026-07-05 : la démo de gameplay se
> fait dans Meadows ; Godot reporté post-démo). La numérotation de phases
> s'arrête ici : les phases 0-8 ci-dessus sont l'HISTORIQUE (avec leurs
> journaux `docs/PHASE-*.md`), les phases 8.5-14 sont absorbées par les
> chantiers de MEADOWS-PLAN (mapping ci-dessus). **Toute planification de
> la suite part de MEADOWS-PLAN, pas de cette section.**
>
> **Trois documents d'état, un par piste :**
> 1. **`docs/MEADOWS-PLAN.md`** — LE plan de la démo : décisions actées
>    (RmlUi, in-place, skills-by-use, texturé stylisé, monde fait main),
>    chantiers verticaux à venir. À lire avant tout nouveau chantier.
> 2. **`docs/HORIZONTAL-PASS.md`** — la passe d'architecture FAITE
>    (2026-07-06) : nouveaux Forms, boucle éditeur→plugins (GameDB/
>    console), seams Jolt/RmlUi/anim/miniaudio (libs meadows-physics/-ui/
>    -audio), cues/schedules/mobilier/particules/nav, prefabs, contrats
>    renderer + audit de compat. **C'est le contrat d'implémentation des
>    verticales : suivre les seams, ne pas les redessiner.**
> 3. **`docs/RENDERING.md`** — LE doc du rendu (anglais, 2026-07-26) :
>    architecture RHI/backends (Vulkan = renderer final), lighting/GI/
>    volumétrique, perf, leçons, roadmap, chantiers RENDERER-EXTRACT et
>    nuages. Les journaux détaillés d'origine sont dans `docs/archive/`.
>    À lire avant de toucher `engine/rhi/`, `engine/render/` (dont
>    `render::WorldRenderer`) ou `LandscapeScene`.
>
> 4. **`docs/CHANTIER-ESPRITS.md`** — chantier **EN PAUSE** depuis le
>    2026-10-05 (4 esprits sur 9 ; le chantier COURANT est **PAYSAGE** —
>    point d'entrée `docs/MEADOWS-PLAN.md`, tableau « CHANTIERS » ;
>    référence et journal : `docs/PAYSAGE.md`, point 5 ci-dessous) :
>    la manipulation du monde par les **9 esprits** (trois triades en
>    shifumi, sources placées `SpiritSourceForm`, règles BotW « un
>    matériau ne change jamais un matériau », `AbilityForm.script` exécuté
>    via `AbilityContext.scriptRunner` + `Vm::bindWorldActions`). À lire
>    avant de toucher `world/spirit/`, `SpiritDirector` ou la sim d'eau.
>    **`docs/SPELLS.md`** — le système de sortilèges (forme × élément +
>    caractéristiques ; `SpellForm` enfant de l'`AbilityForm`, matrice
>    `spellSupported`) : à lire avant d'ajouter un sort.
>    **`docs/FIRE-RENDER.md`** — la référence du rendu du feu et de son
>    éclairage (quads de flamme, liseré de braises, lumières agrégées,
>    briques F1-F4) : à lire avant de toucher aux flammes ou au scorch.
>
> 5. **`docs/PAYSAGE.md`** — LA référence du paysage généré (chantier
>    **PAYSAGE**, COURANT depuis le 2026-10-05) : cartes bornées 24 km,
>    pipeline de bake, contrôles analytiques, eau (sim option C), sol,
>    scatter/arbres/herbe, peuplement ; décisions avec leur pourquoi,
>    leçons mesurées, **état des lieux total du 2026-10-05** (§5), cible
>    « Paysage & peuplement » (§4), backlog, périmètre et journal du
>    chantier (§7). Consolide six journaux archivés sous `docs/archive/`
>    (TERRAIN-GEN, TERRAIN-MAPS, TERRAIN-TEXTURING, WATER-RENDER,
>    WATER-RESEARCH, GRASS-REDO). À lire avant de toucher
>    `engine/terrain/`, `world/terrain/`, `game/MapBaker`,
>    `game/TerrainBakeStreamer`, les systèmes Terrain/Water/Vegetation/
>    Grass/Tree de `engine/render/landscape/` ou le panneau « Terrain
>    generation ».
>
> 6. **`docs/BATI.md`** — la référence et le journal du chantier **BÂTI**
>    (ouvert le 2026-11-23) : générateur de bâtiments et de ruines
>    (`engine/building/`, couche de vieillissement des formes, matières
>    mêlées, disposition des villages, intérieurs). À lire avant de
>    toucher `engine/building/` ou `game/scenes/BuildingGenTool`.
>
> 7. **`docs/DUNGEON-GEN.md`** — la référence et le journal des
>    **donjons** (passe v2 close le 2026-12-22) : mission cyclique →
>    espaces → plan de creusement → roche ou maçonnerie → nav → records ;
>    thèmes en données, kit de pièces, placement sur la carte ; état
>    laissé et revue des différés au §8.9. À lire avant de toucher
>    `engine/dungeon/`, `world/dungeon/`, `game/scenes/MapDungeons`,
>    `DungeonBench` ou `DungeonGenTool`.
>
> 8. **`docs/PERSONNAGES.md`** — la référence et le journal du chantier
>    **PERSONNAGES** (ouvert le 2026-12-22) : création détaillée du corps
>    et de la tête sur la base MakeHuman (CC0), morphs cuits sur le CPU,
>    squelette recalculé par personnage, retargeting des animations,
>    écran du créateur. À lire avant de toucher `engine/character/`,
>    `engine/anim/Retarget`, la cuisson des personnages, `AppearanceForm`,
>    `CharacterBench` ou `ChargenScreen`.
>
> Doc utilisateur/moddeur : `userdoc/README.md` (hub) — à maintenir à
> chaque verticale livrée. Entrée du dépôt : `README.md`.
