#pragma once

#include "data/forms/DungeonForms.hpp"
#include "data/forms/FormDatabase.hpp"
#include "engine/dungeon/DungeonBake.hpp"
#include "engine/dungeon/DungeonKit.hpp"
#include "world/dungeon/DungeonRecords.hpp"

// A dungeon theme turned into what the generator and the records stage
// take: the flat parameters of the bake, and the palette its slots resolve
// through. The one place that reads DungeonThemeForm — the dungeon library
// never sees a form (docs/DUNGEON-GEN.md §8).

namespace world {

struct DungeonThemeBuild {
    dungeon::DungeonParams params;
    DungeonPalette palette;
    // What stands outside over the way in (DungeonThemeForm.entrance).
    dungeon::EntranceParams entrance;
};

// `seed` becomes params.seed. Spawn and feature records whose form does not
// resolve are dropped with a warning: a theme with a typo stays bakeable.
DungeonThemeBuild buildDungeonTheme(const data::FormDatabase& database,
                                    const data::DungeonThemeForm& theme,
                                    u32 seed);

} // namespace world
