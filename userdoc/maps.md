# Bounded maps — the world as a graph of lands

The overworld is a **graph of bounded maps**, each a square of 8 192 m, laid
side by side without end. One world seed decides them all. Land comes in
**continents** some forty kilometres wide, with ocean between them: rivers,
valleys and ranges run on from one map to the next.

A map is generated the first time the player comes near, then kept in a cache.
Another map is another worldspace, swapped in as you walk over the line.

## What a line between two maps looks like

- **Open** — the landscape simply goes on. The usual case inside a continent.
- **Ridges** — the line runs along a mountain range.
- **Sea** — water separates the two maps, at the edge of a continent.

What crosses a line (a river, a lake, a path) crosses it at the same place and
the same height on both sides.

## Traveling between maps

Walking over the line is enough: the next map is prepared as you come near it,
and it takes over with what is already loaded. A map that was never generated
is made behind a loading veil.

A script can also send the player to a map, for instance from a `TriggerForm`:

```lua
travelToMap(mapX, mapZ, arrivalX, arrivalZ)
```

The in-game map screen (M) shows the full extent of the current
bounded map, its villages as pale square markers and the paths between
them as dark lines; where a path meets a river a pale dot marks the
ford, an amber dot a bridge site (nothing is built there yet). Saves made on any map reload on that map.

## A map is a worldspace (and a mod can add one)

A bounded map IS a `WorldspaceForm` with these fields:

```toml
[[records]]
form = "GUID-OF-THE-MAP"
type = "WorldspaceForm"
new = true
[records.fields]
editorId = "MyIsland"
bounded = true
mapX = 1          # grid coords: the rect is map(X,Z) * mapSize
mapZ = 0
mapSize = 8192.0
```

Its terrain is the set of `TerrainRegionForm` records scoped to it
(field `worldspace`), each pointing at a `.trg` slice asset; its water
is `WaterBodyForm` / `RiverForm` records scoped the same way. Records
not tagged with a worldspace belong to the default overworld only —
a bounded map never inherits them by accident.

## Shipping a map as a mod

Two ways, both producing an ordinary plugin:

1. **Command line** — bake and export in one go:

   ```
   cooker bake-map <gameDir> <mapX> <mapZ> --export-plugin my-island
   ```

   This writes `data/mods/my-island.toml` (worldspace + slice records +
   water + settlements + village buildings) plus the terrain assets and
   the building meshes under `data/mods/terrain/`, and tells you the
   line to add to `plugins.toml`. The command bakes the map again
   before exporting it.

2. **In the editor** — the *Terrain generation* panel's **Bounded
   map** section: pick the map coords, **Bake map** (progress bar; a
   map already in the cache accepts instantly), then **Accept map →
   records** and the ordinary **Export** ships the mod.

Re-baking or re-exporting the same map **patches the same records**
(identities derive from the map's GUID), so hand retouches made on top
of a generated map survive a re-export, exactly like generated
dungeons.

## The village buildings of an exported map

The export writes every building of the map's villages as ordinary
records, placed in the map's own worldspace:

| What | Record | Editor id (map `Map_0_0`, building 12) |
|---|---|---|
| the building | `StaticForm` (solid, its own mesh) | `Map_0_0_building_12` |
| where it stands | `ReferenceForm` | `Map_0_0_building_ref_12` |
| its inside | `WorldspaceForm` (`interior = true`) | `Map_0_0_building_12_inside` |
| a door, outside and inside | `DoorForm` + `ReferenceForm` | `..._door_0`, `..._exit_0` |
| where a door sets you down | `ReferenceForm` of a marker | `..._arrive_in_0`, `..._arrive_out_0` |
| hearth and window lights | `ReferenceForm` of a `LightForm` | `..._hearth_0`, `..._window_3` |
| a piece of furniture | `ReferenceForm` of a kit form | `..._furniture_2` |

Only a building that still stands whole has an inside; a ruin is an
open shell you walk into. The meshes are `.cmesh` files under
`data/mods/terrain/map_X_Z/buildings/`, listed in the plugin's
`[assets]` table.

To retouch a village, write a plugin loaded **after** the map's and
patch the record by its guid (copy it from the exported file):

```toml
# Move a house and turn another one off.
[[records]]
form = "GUID-OF-Map_0_0_building_ref_12"
type = "ReferenceForm"
[records.fields]
position = [3240.0, 907.7, 4652.0]

[[records]]
form = "GUID-OF-Map_0_0_building_ref_13"
type = "ReferenceForm"
[records.fields]
enabled = false
```

Moving a building leaves its doors and its inside where they were:
patch the `door_ref` and `arrive_out` references the same way. To
replace a building's shape, ship a mesh under the asset guid of its
`.cmesh`. The furniture forms (`HouseBed`, `HouseTable`, `HouseBench`,
`HouseStool`, `HouseChest`) live in `base/building-kit.toml`: patching
one changes it in every house.

The identities follow the order of the buildings in the village plan.
After a change to the building-type library (`base/buildings.toml`) or
a new bake of the map, a re-export may shift them: check your retouches
against the new file.

Related: [World, levels & prefabs](world-and-levels.md) ·
[In-game tools](tools.md) · [How plugins work](plugins.md)
