[← Back to the hub](README.md)

# World, levels & prefabs

## Spaces and cells

The world is organized as **worldspaces** (an exterior region, or a single
interior) divided into **cells** on a grid. Cells stream in and out around
the player.

```toml
[[records]]
form = "GUID-CELL"
type = "CellForm"
new = true
[records.fields]
worldspace = "GUID-WORLDSPACE"
gridX = 3
gridY = -1
```

## Placing things: references

A `ReferenceForm` places any base form (a static, an actor, a light, a
piece of furniture...) into a cell:

```toml
[[records]]
form = "GUID-MY-BARREL"
type = "ReferenceForm"
new = true
[records.fields]
baseForm = "GUID-BARREL-STATIC"
cell = "GUID-CELL"
position = [12.0, 0.0, -4.5]
```

Because references are records, mods can **move** (`position`),
**disable** (`enabled = false`) or **re-home** (`cell`) anything the base
game placed — with one-field patches.

Placeable base-form families: statics (`StaticForm`), actors
(`ActorForm`), lights (`LightForm`), invisible **markers**
(`MarkerForm` — spawn points, patrol stops, schedule locations), gameplay
**triggers** (`TriggerForm` — volumes that fire events or scripts), and
furniture ([Schedules & furniture](schedules-and-furniture.md)).

## Prefabs

A **prefab** is a reusable group — a campfire with its logs, light and
cooking pot; a whole house with its furniture. The group is a `PrefabForm`
plus template references pointing at it:

```toml
[[records]]
form = "GUID-CAMPFIRE"
type = "PrefabForm"
new = true
[records.fields]
displayName = "Campfire"

# A template child: `prefab` set, transform RELATIVE to the prefab pivot
[[records]]
form = "GUID-CAMPFIRE-LIGHT"
type = "ReferenceForm"
new = true
[records.fields]
prefab = "GUID-CAMPFIRE"
baseForm = "GUID-FIRE-LIGHT"
position = [0.0, 0.5, 0.0]
```

Placing the prefab = one ordinary reference whose `baseForm` is the
`PrefabForm`; the game expands the group on load. The in-game level editor
will offer *create prefab from selection*.

## 3D props: models and materials

A `StaticForm` gives a placed prop its 3D look: a glTF model asset plus a
`MaterialForm` (flat albedo texture × tint, stylized ramp lighting):

```toml
[assets]
"GUID-BARREL-MODEL" = "models/barrel.gltf"

[[records]]
form = "GUID-BARREL-MATERIAL"
type = "MaterialForm"
new = true
[records.fields]
editorId = "BarrelWood"
tint = [0.45, 0.32, 0.20, 1.0]   # keep tints well below 1.0: the sun is
                                 # HDR — near-white tints blow out to white

[[records]]
form = "GUID-BARREL-STATIC"
type = "StaticForm"
new = true
[records.fields]
editorId = "Barrel"
model = "GUID-BARREL-MODEL"
material = "GUID-BARREL-MATERIAL"
```

`metal = true` makes the surface mirror its surroundings. The mesh then
carries no texture: its uv is metalness and roughness (0 to 1), its vertex
colour the metal's reflectance. The base game's sword uses it
(`WeaponSteel` in `base/combat.toml`); name your own in a `WeaponForm`'s
`material`.

Model conventions: meters, the engine recenters the footprint and drops
the base to the ground (references place the base on the terrain);
per-instance size comes from the reference's `scale`. While a model
streams in, a placeholder box renders — nothing ever blocks.

## Characters: appearance and animation

An actor's look and motion are data too. `ActorForm.appearance` points at
an `AppearanceForm` (the rig's glTF asset + a body mesh per slot + skin
tint) and `ActorForm.animGraph` at an `AnimGraphForm` — a locomotion
state machine whose states and transitions are child records (a mod adds
an animation or retunes a blend threshold with one record). Clips
reference animations *inside* a glTF by name; they must be authored
**in-place** (the engine drives movement, and syncs playback to the
entity's real speed so feet don't slide). A state with `AnimGaitForm`
children (`parent`, `clip`, `speed`) plays no clip of its own: it mixes the
two gaits around the current speed, in step with each other — the base
game's walk, jog and sprint. `speed` is the ground speed the cycle was made
for, in m/s; add a gait by adding a record. `stride` throws the legs
further than the clip does, for a short cycle that must cover more ground
(count it in `speed`). On a state, `planted = true` makes the feet follow
the ground — slopes, steps; leave it off for a jump, a seat, a body lying
down.

The player's body plays the same graph, on four parameters: `speed` (m/s),
`crouch` (1 = bent low), `jump` (1 = in a jump of his own) and `air`
(seconds off the ground). NPCs feed `speed` only.

Timeline events (`AnimEventForm` children of a clip: hit frames, effects)
are the animation→gameplay bridge. A gait needs none for its footsteps: they
are heard where its feet come down, read off the clip. To place them
yourself, give the clip `AnimEventForm`s named `Footstep`.

The rest of a character's sheet is child records and appended fields on
the same `ActorForm`:

- **`ActorTagForm`** children — gameplay tags (`Faction.Bandits` makes
  it hostile).
- **`LoadoutEntryForm`** children — starting items (`item`, `count`,
  `chance` rolled on the seeded RNG at spawn). This IS the vendor's
  stock and purse, the bandit's lootable pockets, the player's kit —
  a mod adds one record to slip something into anyone's inventory.
- **`ActorForm.dialogue`** — a `DialogueForm` guid; [E] Talk runs that
  conversation (nodes are child records, options gated by the shared
  condition evaluator; a node's `event` can open systems — the
  Villager's "OpenBarter" option opens the trade screen).

## Doors and interiors

An interior is its own worldspace (`WorldspaceForm` with
`interior = true`) with its own cells — no terrain or sky, ambient plus
local lights. A `DoorForm` links spaces: its `targetMarker` is the GUID of
a placed marker *reference* — position, facing AND destination cell (thus
worldspace) all come from that one record:

```toml
[[records]]
form = "GUID-HOUSE-DOOR"
type = "DoorForm"
new = true
[records.fields]
displayName = "House door"
model = "GUID-DOOR-MODEL"
targetMarker = "GUID-ARRIVAL-MARKER-REF"
```

## Authored terrain

Terrain height = the procedural base + **authored delta grids**, one per
64 m chunk, stored as `.ter` assets referenced by `TerrainPatchForm`
records — so terrain edits are moddable like everything else (override
the asset by guid, or patch the record). Sculpt in the in-game level
editor (F3 → Sculpt terrain), or generate a leveled pad offline with
`cooker terrain-pad`. Building modules use `snapToGround = false` in
their `StaticForm` (absolute heights on a leveled pad); loose props keep
the default (their `y` is an offset above the ground).

## Grass and meadow plants

Every grass, sedge, clover or meadow flower is a `GrassSpeciesForm`
(`base/grass.toml`). You never list species per biome: a species states the
climate it lives in, and it grows wherever the land has that climate.

```toml
[[records]]
form = "YOUR-GUID"
type = "GrassSpeciesForm"
new = true
[records.fields]
editorId = "GrassRedPoppy"
order = 20
height = 0.45                 # metres
halfWidth = 0.0035            # of one blade
head = "Flower"               # "", "Ear", "Plume", "Flower", "Cattail"
headShare = 0.4               # part of the tufts that bear one
headSize = 0.03
headColour = [0.6, 0.03, 0.02]
abundance = 0.4               # against its neighbours
temperature = [0.0, 0.5]      # as BiomeForm: -1 frozen .. 1 hot
wetness = [0.0, 0.4]          # 0 dry .. 1 soaked
forest = [-1.0, 0.3]          # 0 open ground .. 1 deep wood
altitude = [-9000.0, -150.0]  # metres above the snow line
```

- `turf = true` puts it in the short sward that fills in between tall patches.
- `base` and `tip` multiply the colour of the ground it grows on; `own` (0 to 1)
  replaces that colour by `colour`.
- **Sixteen species at most**, and the game ships that many. Patch one, or set the
  `abundance` of one to 0: that frees its place for yours.
- In the console, `flora` tells the climate under the camera and what grows there.

## Trees and shrubs

Each species is a `TreeSpeciesForm` (`base/trees.toml`). As for the grass, a
species states its climate and grows where the land has it.

```toml
[[records]]
form = "YOUR-GUID"
type = "TreeSpeciesForm"
new = true
[records.fields]
editorId = "TreeMaple"
habit = "Broadleaf"        # "Broadleaf", "Conifer", "Shrub"
order = 1                  # low = first served
height = 16.0              # metres, a grown tree
trunkRadius = 0.3
crownBase = 0.25           # where the crown starts, share of the height
crownWidth = 0.8           # share of the height
leader = 0.45              # how far up the crown the trunk stays one
leafShape = "Lobed"        # "Ovate", "Lobed", "Toothed", "Rounded",
                           # "Narrow", "Needles", "Tufts"
leafLength = 0.12
leafColour = [0.055, 0.12, 0.022]   # linear
autumnColour = [0.5, 0.08, 0.02]
temperature = [-0.4, 0.2]  # as BiomeForm
wetness = [0.0, 0.8]
altitude = [-9.0, 0.7]     # share of the tree line
```

- A conifer also has `storey`, `storeyLimbs`, `limbAngle`, `limbAngleTop`,
  `limbCurl` and `bare` (the needle-less share of a limb).
- At most **seven** broadleaves, **five** conifers and **four** shrubs grow
  together; the last in `order` are left out. `abundance = 0` frees a place.
- `solid = true` replaces the leafy twigs by a few solid lumps, for a stylized
  look (`solidLumps`, `solidSize`, `solidFlatten`).

### Making a tree without writing a line

In the game, **F3** (edit mode), then **Scenes → Tree creation**:

1. Pick a species close to what you want, type a name, **New from this one**.
2. Shape it. Three trees grow side by side as you turn the knobs, because no two
   in the forest are the same; **Other seeds** shows more. Hover a label for
   what it does. *Seen from* shows the cheaper trees drawn far away, *Autumn*
   and *Leaves fallen* the year.
3. **Save**: it grows in your own game from its next start
   (`data/mods/tree-species.toml`).
4. **Export as a mod** writes that species alone to `data/mods/<name>.toml`, and
   tells the lines others add to their `plugins.toml`.

You can also change the game's own species: only the knobs you turned are
written, so two mods that change different knobs of the same oak get along.
**Revert** puts one back as the game ships it.

To see a species without starting the game:
`cooker tree-bench <gameDir> sheet.bmp TreeMaple 8`.

## A generated world you can edit

The world of the game is generated from a seed: terrain, villages, houses,
dungeons. What comes out is ordinary records, so a mod can patch it, and a
whole map can be exported and retouched by hand
([Bounded maps](maps.md)).

## Generated dungeons

They stand on the generated maps by themselves; [Dungeons](dungeons.md) tells
how to write their themes. To place one yourself, the editor's **Dungeon
generation** panel bakes it from a seed:
a cyclic layout (two ways around, locks and keys, hidden shortcuts)
carved as organic cavern meshes across several floors — ramps, shafts
and tall rooms included. **Accept** places the entrance door where the
camera stands (in the overworld or inside another interior) and stages
everything as ordinary records: an interior worldspace, its cells, one
cavern mesh per cell (`.cmesh` asset), torches, doors, arrival markers
and a walkable-grid asset (`.nvg`) NPCs use to navigate the floors.
Re-generating with the same seed patches the same records — your manual
retouches (props, lights, extra rooms placed with the level editor)
layer on top and survive. **Export** ships the dungeon as a normal mod.

## Bounded maps

The overworld is one **bounded map** in an endless graph of 8 km maps, and a
mod can ship its own. That story has its page: [Bounded maps](maps.md).

Related: [The data model](data-model.md) · [In-game tools](tools.md)
