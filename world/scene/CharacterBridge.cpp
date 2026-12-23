#include "world/scene/CharacterBridge.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "data/forms/CoreForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Hash.hpp"
#include "engine/core/Rng.hpp"
#include "gameplay/actors/CharacterForms.hpp"
#include "gameplay/save/SaveState.hpp"

namespace world {

void applySlider(const gameplay::MorphSliderForm& slider, f32 value,
                 f32 valueRight, character::CharacterShape& shape) {
    const f32 low = std::min(slider.minValue, slider.maxValue);
    const f32 high = std::max(slider.minValue, slider.maxValue);
    value = std::clamp(value, low, high);
    valueRight = std::clamp(valueRight, low, high);
    if (slider.kind == "axis") {
        shape.axes.emplace_back(slider.axis, value);
        return;
    }
    if (slider.kind == "blend") {
        shape.blend.emplace_back(slider.axis, value);
        return;
    }
    const auto side = [&](const str& negative, const str& positive, f32 v) {
        if (v < 0.0f && !negative.empty()) {
            shape.details.emplace_back(negative, -v);
        } else if (v > 0.0f && !positive.empty()) {
            shape.details.emplace_back(positive, v);
        }
    };
    side(slider.negative, slider.positive, value);
    side(slider.negativeRight, slider.positiveRight, valueRight);
}

CharacterDraft draftOf(const data::FormDatabase& forms,
                       const gameplay::AppearanceForm& appearance) {
    CharacterDraft draft;
    draft.character = appearance.character;
    draft.skinTint = appearance.skinTint;
    draft.eyeTint = appearance.eyeTint;
    draft.hairTint = appearance.hairTint;
    draft.skin = appearance.skin;
    draft.eyes = appearance.eyes;
    draft.hair = appearance.hair;
    draft.eyebrows = appearance.eyebrows;
    draft.eyelashes = appearance.eyelashes;
    draft.variation = appearance.variation;
    data::childrenOf<gameplay::AppearanceMorphForm>(
        forms, appearance.id, [&](const gameplay::AppearanceMorphForm& morph) {
            draft.values[morph.slider] = { morph.value, morph.valueRight };
        });
    return draft;
}

void varyDraft(const data::FormDatabase& forms, CharacterDraft& draft,
               f32 amount, u64 seed) {
    amount = std::clamp(amount, 0.0f, 1.0f);
    if (amount <= 0.0f) {
        return;
    }
    core::Rng rng { seed };
    // Every slider draws, set or not: a draft that sets one more slider
    // leaves the others' draws where they were.
    data::forEach<gameplay::MorphSliderForm>(
        forms, [&](const gameplay::MorphSliderForm& slider) {
            const f32 first = static_cast<f32>(rng.unit()) * 2.0f - 1.0f;
            const f32 second = static_cast<f32>(rng.unit());
            if (draft.values.contains(slider.id)) {
                return;
            }
            f32 value = slider.defaultValue;
            if (slider.bimodal) {
                // One end or the other, `amount` deciding how close.
                const f32 end = first < 0.0f ? slider.minValue
                                             : slider.maxValue;
                value = end + (slider.defaultValue - end) * second *
                                  (1.0f - amount);
            } else {
                const f32 reach = slider.kind == "detail" ? 0.4f : 0.8f;
                const f32 span = first < 0.0f
                                     ? slider.defaultValue - slider.minValue
                                     : slider.maxValue - slider.defaultValue;
                value = slider.defaultValue + first * amount * reach * span;
            }
            draft.values[slider.id] = { value, value };
        });
    // After the sliders, so their draws stay where they were: a head of
    // hair (or none), an eye colour, a pair of eyebrows.
    const auto pick = [&](core::Guid& chosen, std::string_view slot,
                          bool orNone, auto&& each) {
        vector<core::Guid> choices;
        each([&](const auto& form) {
            if (form.slot == slot) {
                choices.push_back(form.id);
            }
        });
        const i32 roll = rng.range(orNone ? -1 : 0,
                                   static_cast<i32>(choices.size()) - 1);
        if (!chosen.isValid() && roll >= 0 &&
            roll < static_cast<i32>(choices.size())) {
            chosen = choices[static_cast<size_t>(roll)];
        }
    };
    const auto parts = [&](auto&& fn) {
        data::childrenOf<gameplay::CharacterPartForm>(forms, draft.character,
                                                      fn);
    };
    const auto materials = [&](auto&& fn) {
        data::childrenOf<gameplay::CharacterMaterialForm>(
            forms, draft.character, fn);
    };
    pick(draft.hair, "hair", true, parts);
    pick(draft.eyes, "eyes", false, materials);
    pick(draft.eyebrows, "eyebrows", false, parts);
    // A hair colour, where the appearance kept the default one.
    constexpr Vec3 kHairColours[] = {
        { 0.05f, 0.05f, 0.06f }, { 0.20f, 0.12f, 0.07f },
        { 0.36f, 0.22f, 0.12f }, { 0.48f, 0.26f, 0.13f },
        { 0.62f, 0.24f, 0.10f }, { 0.80f, 0.62f, 0.34f },
        { 0.55f, 0.55f, 0.56f },
    };
    const i32 colour = rng.range(0, static_cast<i32>(std::size(kHairColours)) - 1);
    if (draft.hairTint == CharacterDraft {}.hairTint) {
        draft.hairTint = Vec4 { kHairColours[colour], 1.0f };
    }
}

character::CharacterShape shapeOf(const data::FormDatabase& forms,
                                  const CharacterDraft& draft) {
    character::CharacterShape shape;
    data::forEach<gameplay::MorphSliderForm>(
        forms, [&](const gameplay::MorphSliderForm& slider) {
            const auto it = draft.values.find(slider.id);
            if (it != draft.values.end()) {
                applySlider(slider, it->second.value, it->second.valueRight,
                            shape);
            } else {
                applySlider(slider, slider.defaultValue, slider.defaultValue,
                            shape);
            }
        });
    return shape;
}

vector<data::Record> recordsOf(const data::FormDatabase& forms,
                               const CharacterDraft& draft,
                               const core::Guid& appearanceId,
                               const str& editorId) {
    vector<data::Record> records;
    gameplay::AppearanceForm appearance;
    appearance.character = draft.character;
    appearance.skinTint = draft.skinTint;
    appearance.eyeTint = draft.eyeTint;
    appearance.hairTint = draft.hairTint;
    appearance.skin = draft.skin;
    appearance.eyes = draft.eyes;
    appearance.hair = draft.hair;
    appearance.eyebrows = draft.eyebrows;
    appearance.eyelashes = draft.eyelashes;
    appearance.variation = draft.variation;
    data::Record head = gameplay::createRecord(appearance, appearanceId);
    if (!editorId.empty()) {
        head.fields[core::fnv1a("editorId")] = reflect::Value { editorId };
    }
    records.push_back(std::move(head));
    for (const auto& [sliderId, value] : draft.values) {
        const auto* slider = forms.find<gameplay::MorphSliderForm>(sliderId);
        if (!slider) {
            continue; // its plugin is gone: nothing to write it against
        }
        const bool sided = !slider->negativeRight.empty() ||
                           !slider->positiveRight.empty();
        if (value.value == slider->defaultValue &&
            (!sided || value.valueRight == slider->defaultValue)) {
            continue;
        }
        gameplay::AppearanceMorphForm morph;
        morph.parent = appearanceId;
        morph.slider = sliderId;
        morph.value = value.value;
        morph.valueRight = sided ? value.valueRight : 0.0f;
        records.push_back(gameplay::createRecord(
            morph, core::Guid::combine(appearanceId, sliderId)));
    }
    return records;
}

vector<data::Record> playerLookRecords(const data::FormDatabase& forms,
                                       const CharacterDraft& draft,
                                       const core::Guid& actor) {
    vector<data::Record> records =
        recordsOf(forms, draft, kPlayerAppearanceId, "PlayerLook");
    data::Record patch;
    patch.formId = actor;
    patch.typeId = data::ActorForm::staticTypeInfo().id;
    patch.fields[core::fnv1a("appearance")] =
        reflect::Value { kPlayerAppearanceId };
    records.push_back(std::move(patch));
    return records;
}

character::CharacterShape resolveCharacterShape(
    const data::FormDatabase& forms,
    const gameplay::AppearanceForm& appearance) {
    return shapeOf(forms, draftOf(forms, appearance));
}

namespace {

f32 valueIn(const vector<std::pair<str, f32>>& list, std::string_view name,
            f32 fallback) {
    for (const auto& [key, value] : list) {
        if (key == name) {
            return value;
        }
    }
    return fallback;
}

// The skin of the base that suits the shape best: the right gender first,
// then the morphology, then the nearest age.
const gameplay::CharacterMaterialForm* suitedSkin(
    const data::FormDatabase& forms, const core::Guid& base,
    const character::CharacterShape& shape) {
    const f32 gender = valueIn(shape.axes, "gender", 0.5f);
    const f32 age = valueIn(shape.axes, "age", 0.0f);
    str component;
    f32 share = -1.0f;
    for (const auto& [name, value] : shape.blend) {
        if (value > share) {
            share = value;
            component = name;
        }
    }
    const gameplay::CharacterMaterialForm* best = nullptr;
    f32 bestScore = 0.0f;
    data::childrenOf<gameplay::CharacterMaterialForm>(
        forms, base, [&](const gameplay::CharacterMaterialForm& skin) {
            if (skin.slot != "skin") {
                return;
            }
            const f32 score =
                ((gender < 0.5f) == (skin.gender < 0.5f) ? 0.0f : 4.0f) +
                (skin.component.empty() || skin.component == component
                     ? 0.0f : 2.0f) +
                std::abs(skin.age - age);
            if (!best || score < bestScore) {
                best = &skin;
                bestScore = score;
            }
        });
    return best;
}

template<typename T>
const T* firstOfSlot(const data::FormDatabase& forms, const core::Guid& base,
                     std::string_view slot) {
    const T* first = nullptr;
    data::childrenOf<T>(forms, base, [&](const T& form) {
        if (!first && form.slot == slot) {
            first = &form;
        }
    });
    return first;
}

} // namespace

vector<std::pair<core::Guid, str>> wearChoices(const data::FormDatabase& forms,
                                               const core::Guid& base,
                                               std::string_view slot) {
    vector<std::pair<core::Guid, str>> choices;
    if (slot == "skin" || slot == "eyes") {
        data::childrenOf<gameplay::CharacterMaterialForm>(
            forms, base, [&](const gameplay::CharacterMaterialForm& form) {
                if (form.slot == slot) {
                    choices.emplace_back(form.id, form.displayName);
                }
            });
    } else {
        data::childrenOf<gameplay::CharacterPartForm>(
            forms, base, [&](const gameplay::CharacterPartForm& form) {
                if (form.slot == slot) {
                    choices.emplace_back(form.id, form.displayName);
                }
            });
    }
    return choices;
}

core::Guid* wearSlot(CharacterDraft& draft, std::string_view slot) {
    if (slot == "skin") {
        return &draft.skin;
    }
    if (slot == "eyes") {
        return &draft.eyes;
    }
    if (slot == "hair") {
        return &draft.hair;
    }
    if (slot == "eyebrows") {
        return &draft.eyebrows;
    }
    if (slot == "eyelashes") {
        return &draft.eyelashes;
    }
    return nullptr;
}

std::optional<CharacterLook> lookOf(const data::FormDatabase& forms,
                                    const CharacterDraft& draft) {
    const auto* base =
        forms.find<gameplay::CharacterBaseForm>(draft.character);
    if (!base || !base->base.isValid()) {
        return std::nullopt;
    }
    CharacterLook look;
    look.baseForm = base->id;
    look.base = base->base;
    look.macroPack = base->macroPack;
    look.detailPack = base->detailPack;
    look.eyeTexture = base->eyeTexture;
    look.shape = shapeOf(forms, draft);
    look.skinTint = draft.skinTint;
    look.eyeTint = draft.eyeTint;
    look.hairTint = draft.hairTint;

    const auto* skin = forms.find<gameplay::CharacterMaterialForm>(draft.skin);
    if (!skin) {
        skin = suitedSkin(forms, base->id, look.shape);
    }
    if (skin) {
        look.skinTexture = skin->albedo;
    }

    const auto wear = [&](const gameplay::CharacterPartForm* part,
                          const core::Guid& albedo) {
        if (part && part->mesh.isValid()) {
            look.parts.push_back({ part->slot, part->mesh,
                                   albedo.isValid() ? albedo : part->albedo,
                                   part->tinted, part->twoSided });
        }
    };
    // The eyeballs are the base's; the appearance picks their colour.
    const auto* eyeColour =
        forms.find<gameplay::CharacterMaterialForm>(draft.eyes);
    if (!eyeColour) {
        eyeColour = firstOfSlot<gameplay::CharacterMaterialForm>(
            forms, base->id, "eyes");
    }
    wear(firstOfSlot<gameplay::CharacterPartForm>(forms, base->id, "eyes"),
         eyeColour ? eyeColour->albedo : core::Guid {});
    const auto* eyebrows =
        forms.find<gameplay::CharacterPartForm>(draft.eyebrows);
    wear(eyebrows ? eyebrows
                  : firstOfSlot<gameplay::CharacterPartForm>(
                        forms, base->id, "eyebrows"),
         {});
    const auto* eyelashes =
        forms.find<gameplay::CharacterPartForm>(draft.eyelashes);
    wear(eyelashes ? eyelashes
                   : firstOfSlot<gameplay::CharacterPartForm>(
                         forms, base->id, "eyelashes"),
         {});
    wear(forms.find<gameplay::CharacterPartForm>(draft.hair), {});
    return look;
}

std::optional<CharacterLook> resolveCharacterLook(
    const data::FormDatabase& forms,
    const gameplay::AppearanceForm& appearance, u64 instanceSeed) {
    if (!appearance.character.isValid()) {
        return std::nullopt;
    }
    CharacterDraft draft = draftOf(forms, appearance);
    if (instanceSeed != 0) {
        varyDraft(forms, draft, appearance.variation, instanceSeed);
    }
    auto look = lookOf(forms, draft);
    if (!look) {
        LOG_WARN("resolveCharacterLook: appearance '{}' names no usable "
                 "character base", appearance.editorId);
    }
    return look;
}

} // namespace world
