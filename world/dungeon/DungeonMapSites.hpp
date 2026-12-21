#pragma once

#include "data/forms/FormDatabase.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Guid.hpp"
#include "engine/terrain/generation/DungeonSites.hpp"

// The dungeons of a generated map (docs/DUNGEON-GEN.md §8): the data ->
// engine seam of their placement. The engine finds the sites
// (render::terraingen::planDungeonSites, a pure function of the map); the
// themes the plugins hold say how many a map may have and which theme a
// kind of site takes. One plan per map, shared by whoever bakes, stages or
// lists it.

namespace world {

struct MapDungeon {
    render::terraingen::DungeonSite site;
    core::Guid id;    // the dungeon's identity: its worldspace record
    core::Guid theme; // DungeonThemeForm
    str name;         // editor id stem: "<map>_<theme>_<n>"
};

struct MapDungeonPlan {
    core::Guid mapGuid;
    vector<MapDungeon> dungeons;
};

// The site-planning parameters with the quotas of the themes: a kind no
// theme answers gets none.
render::terraingen::DungeonSiteParams dungeonSiteParams(
    const data::FormDatabase& forms, f32 snowLine);

// A theme for every site (sites of a kind without a theme are dropped),
// each under an identity that depends only on the map, the site and the
// theme: the same map brings the same dungeons back, their saved state
// with them.
MapDungeonPlan planMapDungeons(
    const data::FormDatabase& forms, const core::Guid& mapGuid,
    const str& mapName, const vector<render::terraingen::DungeonSite>& sites);

} // namespace world
