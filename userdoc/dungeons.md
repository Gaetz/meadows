# Dungeons

A dungeon is generated from a **theme** and a **seed**. The theme is an
ordinary record, so a mod can add a kind of dungeon, retune one, or change
what lives in it, without touching code. The reference for how the
generator works is `docs/DUNGEON-GEN.md` §8.

## Making one

In the editor, open **Dungeon generation**:

1. Pick a **Theme** and a **Dungeon seed**.
2. **Bake dungeon**. The panel shows its readings: critical path, how far
   one sees, how many voids and bridges, how many layouts were drawn.
3. **Accept** puts a door where the camera is and stages the dungeon as
   ordinary records: cells, rock or masonry, lights, enemies, props.
4. Retouch it with the level editor like any interior, then **Export**.

The same seed in another theme is another dungeon. Baking the same seed
and theme again patches the same records.

## The bench: look at it, then play it

The **Dungeons** button of the top bar opens the dungeon bench. Pick a
theme and a seed, **Generate and enter**, then:

- the *Look* buttons fly the camera to the entrance, the antechamber, the
  heart, the goal, or any station of a void, to see across it;
- *Inspection light* brightens the place to judge its rock (leave it at 0
  to play);
- **Play from the entrance** takes the body: the real game, with its
  enemies, levers, ladders and water.

The same from the console: `dungeon <theme> [seed]`, `dungeonview
<place>`, `dungeonlight <0..1>`. Starting the game with
`MEADOWS_BOOT=dungeon` (and `MEADOWS_DUNGEON="DungeonMine 4"`) opens it
straight on a dungeon. `dungeonview prop <n>` looks at the n-th thing a
scene placed, `dungeonview piece <name> [n]` at a kit piece (`vault`,
`urn`, `rails`…).

## Everyday things

`game/data/base/dungeon-props.toml` declares the barrels, crates, tools,
tables, lanterns, roots and the like that scenes place (`PropBarrel`,
`PropPickaxe`, `PropTable`…): ordinary statics, each with a model and an
albedo texture. A scene (`DungeonSetpieceForm`) lists them as features,
so a mod adds a scene, swaps a model or retextures one in data. To make
a sourced glTF model the game's: `cooker cook-prop in.gltf out.cmesh
<triangles> [lay]` (one light mesh standing on its base; `lay` lays a
tool flat).

## The shipped themes

`game/data/base/dungeons.toml`:

| Theme | What it is |
|---|---|
| `DungeonCave` | Natural cave: no door, no torch; gorges with stacked bridges, chambers, water, concretions |
| `DungeonMine` | Abandoned mine: timbered galleries, ladders, grilles and levers, torches |
| `DungeonIceCave` | Ice cave: tall gorges, ice and packed snow, meltwater |
| `DungeonCrypt` | Cellar and crypt: built — square rooms, a pillared hall, doors and keys |
| `DungeonBarrow` | Barrow: built of great slabs, low and narrow, one guarded way in |

## A theme record

`DungeonThemeForm` holds the whole dial. The fields that matter most:

| Field | Meaning |
|---|---|
| `archetype` | The anatomy of the place: 0 descent, 1 hub (two keys), 2 gauntlet |
| `patternMask` | Which cycle patterns may be drawn, one bit each (listed at the top of `dungeons.toml`) |
| `nestedCycles`, `sideBranches` | How much the mission branches; dead ends close on a reward |
| `vaultLocked`, `serviceExit` | The vault behind a lock; the shortcut back to the door |
| `spaces`, `chamberShare`, `spaceStationsMin/Max` | How many voids, gorges or chambers, how many stations on each |
| `waterShare`, `waterDepth` | The chance a gorge is flooded, and how deep |
| `ladders` | Tunnels may climb a shaft by ladder |
| `built` | Masonry instead of rock; set the noise amplitudes to 0 with it |
| `noiseAmplitude`, `voidNoise`, `concretions` | How rough the rock is, and how hung with stalactites |
| `torchSpacing`, `timberSpacing` | Meters between torches, between timber sets; 0 = none |
| `wallLayer`, `floorLayer`, ... | Material layers: of `dungeons/materials.toml` for rock, of `buildings/materials.toml` for a built theme |

## Who lives there: spawns

A `DungeonSpawnForm` is one candidate for a role. Its `parent` is the
theme; `role` is one of `barrier`, `lever`, `chest`, `resource`, `enemy`,
`guardian`, `npc`; `form` is what gets placed. `minIntensity` and
`maxIntensity` say where in the dungeon it belongs: intensity runs from 0
at the door to 1 at the goal. A weak enemy with `maxIntensity = 0.6`
never guards the vault.

```toml
[[records]]
form = "..."
type = "DungeonSpawnForm"
new = true
[records.fields]
parent = "<the theme>"
role = "enemy"
form = "<an ActorForm>"
weight = 1.0
minIntensity = 0.4
maxIntensity = 1.0
```

## Scenes: set pieces

A `DungeonSetpieceForm` is a small scene a station can be dressed as. Its
`site` says where it may stand: `any`, `deadend`, `reward`, `obstacle`,
`heart`, `antechamber`, `vault`, `rim` (a station opening on a void). Its
children, `DungeonSetpieceFeatureForm`, are what it is made of, each
placed by `place`: `centre`, `scatter`, `wall`, `wayin` (the side the
station is entered from), `farend`. `actor = true` spawns the form as a
hostile.

## The kit: what was built or left there

A `DungeonKitForm` is one rule of a theme's kit: a piece the generator
makes to measure, and where it stands. `piece` is one of `arch`, `lintel`,
`column`, `pier`, `parapet`, `sarcophagus`, `altar`, `rubble`, `boulder`,
`vault`, `rails`, `cart`, `urn`, `bones`, `mushrooms`, `icicles`, `drums`
(a fallen column). `site` is one of `mouth` (where a tunnel opens into a
room), `rib` (across a level tunnel, every `spacing` meters — a `vault`
or `rails` are `spacing` long and run end to end; a vault only lines a
built theme's passages), `bridge` (along a level bridge), `ring` (four
round a room, floor to roof), `centre`, `wall` (`icicles` hang from the
roof above it). `station` narrows ring, centre and wall to some rooms, by
the same names as a set piece's `site`. `layerA` and `layerB` are the
piece's material layers, by their index in
`game/data/base/dungeons/materials.toml` (24 layers: rock, floors, snow
and ice, then brick, flagstone, great blocks, dressed sandstone, iron,
planks, old timber, root-laced earth).

An arch is as wide as its tunnel and a column as tall as its room: the
same rule dresses a cave and a crypt.

## Dungeons on the map

A generated map places its own dungeons. Three fields of a theme decide:

- `mapSite`: the kind of place it answers — `cave` (where water or a
  fault opened the rock), `mine` (rock within a walk of a village),
  `icecave` (above the snow line), `crypt` (under a village left to
  ruin), `barrow` (a rise apart from the living). Empty: the theme is
  never placed by a map.
- `perMap`: how many a map may hold. Themes of one kind add up, and each
  site draws one of them, the likelier the larger its share.
- `entrance`: what stands outside — `outcrop` (a doorway under blocks of
  rock), `adit` (under a heap of earth), `stair` (masonry alone), `mound`
  (under a round barrow) — with `entranceFrameLayer`,
  `entranceFramePatch`, `entranceMoundLayer`, `entranceMoundPatch`.
- `door`: the leaf that closes the doorway, made to its measure —
  `planks` (boards strapped with iron), `grille` (iron bars), `slab` (a
  stone stood across the way) — with `doorLayer` and `doorPatch`. The
  same door stands at the foot of the way out, inside.

A dungeon is made when the traveler comes within a few hundred meters of
it, and is the same every time: its place, its layout and its records
depend only on the map and the theme. In the console, `mapdungeons` lists
those of the map, `mapdungeon <n>` stands the free camera before the n-th
way in, `mapdungeon <n> enter` goes in. The "Dungeons" button of the dev
bar shows the same list, and the spectator minimap ("Map", or `minimap`
in the console) marks every way in with a diamond: pale until the player has gone in,
dark after, numbered as in `mapdungeon <n>`. What has been visited is
kept by the save (one `VisitedPlaceForm` record per interior entered).

## What is not there yet

Enemies of every theme are the bandits. The ice is a dark
lake ice, waiting for its tint. Doors and grilles are not yet stood in
the doorways.

## Rebuilding the shipped materials and props

The textures and models the dungeons use are CC0 (Poly Haven, ambientCG);
their sources are not in the repository. `python
tools/scripts/fetch_dungeon_assets.py` downloads them into
`assets-src/dungeons`, and with `--cook` rebuilds the material arrays and
the props from them.
