#include "world/terrain/GrassFloraBuilder.hpp"

#include <algorithm>
#include <iterator>

#include "data/forms/FormQuery.hpp"
#include "data/forms/GrassForms.hpp"
#include "engine/core/Log.hpp"

namespace world {

namespace {

render::GrassHead headNamed(const str& name, const str& species) {
    constexpr const char* kNames[] { "", "Ear", "Plume", "Flower", "Cattail" };
    for (size_t i = 0; i < std::size(kNames); ++i) {
        if (name == kNames[i]) {
            return static_cast<render::GrassHead>(i);
        }
    }
    LOG_WARN("Grass species '{}': no head named '{}'", species, name);
    return render::GrassHead::None;
}

render::GrassRange range(const Vec2& bounds) { return { bounds.x, bounds.y }; }

} // namespace

sptr<const render::GrassFlora> buildGrassFlora(
    const data::FormDatabase& forms) {
    vector<const data::GrassSpeciesForm*> records;
    data::forEach<data::GrassSpeciesForm>(
        forms, [&](const data::GrassSpeciesForm& form) {
            if (form.abundance > 0.0f) { // none: its place is another's
                records.push_back(&form);
            }
        });
    // det-ok: total, the id decides last
    std::sort(records.begin(), records.end(), [](const auto* a, const auto* b) {
        if (a->order != b->order) {
            return a->order < b->order;
        }
        return a->editorId != b->editorId ? a->editorId < b->editorId
                                          : a->id < b->id;
    });
    if (records.size() > render::kGrassSpeciesCount) {
        LOG_WARN("Grass: {} species, only the first {} grow", records.size(),
                 render::kGrassSpeciesCount);
        records.resize(render::kGrassSpeciesCount);
    }
    auto flora = std::make_shared<render::GrassFlora>();
    for (const data::GrassSpeciesForm* form : records) {
        flora->species.push_back({
            .tier = form->turf ? render::GrassTier::Turf
                               : render::GrassTier::Tall,
            .height = form->height,
            .heightVariety = form->heightVariety,
            .halfWidth = form->halfWidth,
            .spread = form->spread,
            .lean = form->lean,
            .stiffness = form->stiffness,
            .roundness = form->roundness,
            .base = form->base,
            .tip = form->tip,
            .colour = form->colour,
            .own = form->own,
            .dead = form->dead,
            .head = headNamed(form->head, form->editorId),
            .headShare = form->headShare,
            .headSize = form->headSize,
            .headColour = form->headColour,
            .headHeart = form->headHeart,
            .abundance = form->abundance,
            .patch = form->patch,
            .temperature = range(form->temperature),
            .wetness = range(form->wetness),
            .forest = range(form->forest),
            .altitude = range(form->altitude),
        });
    }
    return flora;
}

} // namespace world
