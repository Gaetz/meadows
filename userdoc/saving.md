[← Back to the hub](README.md)

> Since the spirits chantier a save can carry **files**: the terrain the
> player reshaped is written as `.ter` grids under `saves/<slot>/terrain/`
> and listed in the save plugin's `[assets]` table, like any mod asset.

# Save games

**A save is an ordinary plugin.** No custom binary blob, no parallel
format: when you save, the engine diffs the live world against the
resolved data and writes the differences as **field-level patch records**
— the exact mechanism mods use. Loading = resolving your mod stack with
the save as the **last layer**.

## Where and what

Saves live in `saves/<slot>.toml` next to the executable. **F5**
quicksaves, **F9** quickloads; the pause menu saves timestamped slots and
the main menu's *Load game* lists them. The console (`F8`) accepts
`save [name]` / `load [name]`.

Open one in a text editor — it reads like any plugin:

- **`ReferenceForm` patches** — a moved actor patches `position`; a
  picked-up item patches `enabled = false`; a re-homed actor patches
  `cell`. Only the changed fields appear.
- **Per-actor child records**, keyed by `parent` = the actor's reference
  guid: one `SavedStatsForm` (attributes, vitals BASE values, resonance,
  survival, buildup, posture, equipment slots), `SavedItemForm` per
  inventory stack, `SavedEffectForm` per ACTIVE durational effect,
  `SavedInjuryForm` per injury. Current values are never stored — they
  recompute from the bases on load (instant effects are already baked in).
- One **`WorldStateForm`** — game clock, active worldspace, camera, and
  **which generated world** the game is played in (below).
- **Made items**: a weapon or an armour that exists only once is a whole
  record of its own (`madeFrom` names the authored item it comes from).
- Prefab-derived children (a crate inside a placed prefab) materialize
  as full records under their deterministic derived guid.

Record guids are deterministic: saving twice produces the same
identities, so two saves **diff cleanly** under version control.

## The world of a save

The generated world is never written to the save: it is made again from its
**seed**. The main menu's *Sandbox mode* shows the seed of the world already
loaded: start there at once, or ask for another one first — a number, any text
(`Broceliande`), or a random one. A world never entered takes a few minutes to
make, once; you create your character meanwhile. The same seed gives the same world on every machine; the console's `where` prints it, and
`newworld <seed>` starts a game in it.

The save records the seed (`worldSeed`), the versions of the generators and a
key (`worldKey`) that also covers every generation parameter. If a new version
of the game, or a mod that changes the terrain settings, makes another world
from the same seed, the save still loads: you keep everything you carry, a
message says that the land may have moved, and you are set down on dry ground
near where you stood.

## Consequences worth knowing

- **A save remembers places you have not been back to.** Loading a game and
  saving it again keeps every change of the first save.
- **Mods and saves can patch generated things** (a chest in a generated
  dungeon) by their guid: the patch waits until the world makes them.

- **Mods layer under saves.** Retuning a weapon in a mod affects a
  saved game immediately (the save only stores what CHANGED at runtime).
  Removing a mod mid-playthrough leaves the save's references to it
  dangling — they are skipped with a log, never fatal.
- **Unloaded cells remember without saving**: loot a crate, walk away,
  come back — the runtime keeps a pending patch layer in memory; saving
  to disk just flushes it.
- A mod (or a curious player) can hand-edit a save: it is data like
  everything else.

Related: [How plugins work](plugins.md) · [The data model](data-model.md)
