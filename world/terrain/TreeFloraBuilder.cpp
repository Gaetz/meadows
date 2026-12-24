#include "world/terrain/TreeFloraBuilder.hpp"

#include <algorithm>
#include <iterator>

#include "data/forms/FormQuery.hpp"
#include "data/forms/TreeForms.hpp"
#include "engine/core/Log.hpp"

namespace world {

namespace {

static_assert(std::size(data::vocab::kTreeHabitNames) ==
              static_cast<size_t>(render::TreeHabit::Shrub) + 1);
static_assert(std::size(data::vocab::kLeafShapeNames) ==
              static_cast<size_t>(render::LeafShape::Tufts) + 1);

// The loader refuses a name outside its table: an unknown one is a form built
// by hand, and takes the first.
template <typename Enum>
Enum named(const reflect::EnumTable& table, const str& name) {
    for (size_t i = 0; i < table.names.size(); ++i) {
        if (name == table.names[i]) {
            return static_cast<Enum>(i);
        }
    }
    return static_cast<Enum>(0);
}

render::TreeHabit habitOf(const data::TreeSpeciesForm& form) {
    return named<render::TreeHabit>(data::vocab::kTreeHabits, form.habit);
}

} // namespace

render::TreeSpeciesParams treeSpeciesParams(const data::TreeSpeciesForm& form) {
    return {
        .habit = habitOf(form),
        .height = form.height,
        .heightVariety = form.heightVariety,
        .trunkRadius = form.trunkRadius,
        .crownBase = form.crownBase,
        .crownWidth = form.crownWidth,
        .crownPeak = form.crownPeak,
        .crownFull = form.crownFull,
        .crownLumps = form.crownLumps,
        .leader = form.leader,
        .storey = form.storey,
        .storeyLimbs = form.storeyLimbs,
        .limbAngle = form.limbAngle,
        .limbAngleTop = form.limbAngleTop,
        .limbCurl = form.limbCurl,
        .bare = form.bare,
        .branching = form.branching,
        .wander = form.wander,
        .rise = form.rise,
        .lean = form.lean,
        .fineness = form.fineness,
        .thinning = form.thinning,
        .woodSides = form.woodSides,
        .woodCurves = form.woodCurves,
        .woodBends = form.woodBends,
        .woodKinks = form.woodKinks,
        .woodUneven = form.woodUneven,
        .flare = form.flare,
        .flareHeight = form.flareHeight,
        .flareLobes = form.flareLobes,
        .foliage = form.foliage,
        .sprigLength = form.sprigLength,
        .sprigWidth = form.sprigWidth,
        .droop = form.droop,
        .sprigVariety = form.sprigVariety,
        .lightSeeking = form.lightSeeking,
        .solid = form.solid,
        .solidLumps = form.solidLumps,
        .solidSize = form.solidSize,
        .solidFlatten = form.solidFlatten,
        .leafShape = named<render::LeafShape>(data::vocab::kLeafShapes,
                                              form.leafShape),
        .leafLength = form.leafLength,
        .leafWidth = form.leafWidth,
        .leafDensity = form.leafDensity,
        .leafVariety = form.leafVariety,
        .leafColour = form.leafColour,
        .autumnColour = form.autumnColour,
        .seasonality = form.seasonality,
        .bark = named<u32>(data::vocab::kBarks, form.bark),
        .barkTint = form.barkTint,
        .barkTileScale = form.barkTileScale,
        .barkHexCell = form.barkHexCell,
        .barkHexSharpness = form.barkHexSharpness,
    };
}

vector<const data::TreeSpeciesForm*> treeSpeciesOf(
    const data::FormDatabase& forms, render::TreeHabit habit) {
    vector<const data::TreeSpeciesForm*> out;
    data::forEach<data::TreeSpeciesForm>(
        forms, [&](const data::TreeSpeciesForm& form) {
            if (form.abundance > 0.0f && habitOf(form) == habit) {
                out.push_back(&form);
            }
        });
    // det-ok: total, the id decides last
    std::sort(out.begin(), out.end(), [](const auto* a, const auto* b) {
        if (a->order != b->order) {
            return a->order < b->order;
        }
        return a->editorId != b->editorId ? a->editorId < b->editorId
                                          : a->id < b->id;
    });
    return out;
}

TreeCast buildTreeCast(const data::FormDatabase& forms, u32 broadleaves,
                       u32 conifers, u32 shrubs) {
    TreeCast cast;
    auto flora = std::make_shared<render::TreeFlora>();
    i32 leafSlot = 0;
    const auto stand = [&](render::TreeHabit habit, u32 count,
                           vector<TreeSlot>& slots,
                           vector<render::TreeHabitat>& habitats) {
        auto records = treeSpeciesOf(forms, habit);
        if (records.size() > count) {
            LOG_WARN("Trees: {} species for {} variants, the last are left out",
                     records.size(), count);
            records.resize(count);
        }
        const size_t first = slots.size();
        for (u32 i = 0; i < count; ++i) {
            if (records.empty()) {
                slots.push_back({});
                habitats.push_back({ .abundance = 0.0f });
            } else if (i >= records.size()) { // another shape of the same
                slots.push_back(slots[first + i % records.size()]);
                habitats.push_back(habitats[first + i % records.size()]);
            } else {
                const data::TreeSpeciesForm& form = *records[i];
                const auto species = std::make_shared<render::TreeSpeciesParams>(
                    treeSpeciesParams(form));
                slots.push_back({ species, leafSlot++ });
                habitats.push_back(
                    { .abundance = form.abundance,
                      .temperature = form.temperature,
                      .wetness = form.wetness,
                      .altitude = form.altitude,
                      .trunk = species->trunkRadius /
                               render::metresPerUnit(species->habit) });
            }
        }
    };
    stand(render::TreeHabit::Broadleaf, broadleaves, cast.trees,
          flora->variants);
    stand(render::TreeHabit::Conifer, conifers, cast.trees, flora->variants);
    stand(render::TreeHabit::Shrub, shrubs, cast.shrubs, flora->shrubs);
    cast.flora = std::move(flora);
    return cast;
}

} // namespace world
