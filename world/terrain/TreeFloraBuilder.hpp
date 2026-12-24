#pragma once

#include "engine/render/landscape/TreeSpecies.hpp"

namespace data {
class FormDatabase;
struct TreeSpeciesForm;
}

namespace world {

// A species record as the generator reads it.
render::TreeSpeciesParams treeSpeciesParams(const data::TreeSpeciesForm& form);

// The records of one habit, in their order.
vector<const data::TreeSpeciesForm*> treeSpeciesOf(
    const data::FormDatabase& forms, render::TreeHabit habit);

// The species records shared out among the variant slots, each species in
// turn so that it comes in several shapes; what the scatter picks among
// (TerrainParams::treeFlora). A species has one tile of the leaf atlas.
struct TreeSlot {
    sptr<const render::TreeSpeciesParams> species; // null = none of the habit
    i32 leafSlot { 0 };
};
struct TreeCast {
    vector<TreeSlot> trees;  // broadleaves, then conifers
    vector<TreeSlot> shrubs;
    sptr<const render::TreeFlora> flora;
};
TreeCast buildTreeCast(const data::FormDatabase& forms, u32 broadleaves,
                       u32 conifers, u32 shrubs);

} // namespace world
