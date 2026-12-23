#include "game/scenes/ChargenScreen.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

#include "data/forms/LocForms.hpp"
#include "engine/ui/UiSystem.hpp"
#include "game/ScreenStack.hpp"
#include "gameplay/actors/CharacterForms.hpp"

namespace game {

namespace {

// A range input counts in whole steps: the slider's span maps onto it.
constexpr f32 kRangeSteps = 1000.0f;
constexpr size_t kUndoDepth = 32;

constexpr const char* kWearSlots[] = { "skin", "eyes", "hair", "eyebrows",
                                       "eyelashes" };

// The hair colours the screen steps through. The dev bench has a free
// colour picker; a picker for the game screen comes with its own widget.
struct HairColour {
    const char* name;
    Vec4 tint;
};
constexpr HairColour kHairColours[] = {
    { "Dark brown", { 0.20f, 0.12f, 0.07f, 1.0f } },
    { "Black", { 0.05f, 0.05f, 0.06f, 1.0f } },
    { "Brown", { 0.36f, 0.22f, 0.12f, 1.0f } },
    { "Chestnut", { 0.48f, 0.26f, 0.13f, 1.0f } },
    { "Red", { 0.62f, 0.24f, 0.10f, 1.0f } },
    { "Blond", { 0.80f, 0.62f, 0.34f, 1.0f } },
    { "Light blond", { 0.92f, 0.82f, 0.58f, 1.0f } },
    { "Grey", { 0.55f, 0.55f, 0.56f, 1.0f } },
    { "White", { 0.92f, 0.92f, 0.90f, 1.0f } },
};

// The screen's colour nearest the draft's: the draft is the one truth, it
// may come from the bench, a preset, an undo.
size_t hairColourOf(const Vec4& tint) {
    size_t nearest = 0;
    f32 best = std::numeric_limits<f32>::max();
    for (size_t i = 0; i < std::size(kHairColours); ++i) {
        const Vec3 apart = Vec3 { kHairColours[i].tint } - Vec3 { tint };
        const f32 distance = glm::dot(apart, apart);
        if (distance < best) {
            best = distance;
            nearest = i;
        }
    }
    return nearest;
}

bool isSided(const gameplay::MorphSliderForm& slider) {
    return !slider.negativeRight.empty() || !slider.positiveRight.empty();
}

str toRange(const gameplay::MorphSliderForm& slider, f32 value) {
    const f32 span = slider.maxValue - slider.minValue;
    const f32 t = span != 0.0f ? (value - slider.minValue) / span : 0.0f;
    return std::to_string(static_cast<i32>(
        std::lround(std::clamp(t, 0.0f, 1.0f) * kRangeSteps)));
}

f32 fromRange(const gameplay::MorphSliderForm& slider, const str& text) {
    const f32 t = std::clamp(static_cast<f32>(std::atof(text.c_str())) /
                                 kRangeSteps, 0.0f, 1.0f);
    return slider.minValue + t * (slider.maxValue - slider.minValue);
}

str titled(const str& category) {
    str out = category;
    if (!out.empty()) {
        out[0] = static_cast<char>(std::toupper(
            static_cast<unsigned char>(out[0])));
    }
    return out;
}

} // namespace

bool ChargenScreen::open(const ChargenScreenContext& ctx) {
    ctx.bench.open(ctx.benchContext);
    if (!ctx.bench.isOpen()) {
        return false;
    }
    active_ = true;
    undo_.clear();
    category_ = "macro";
    ctx.bench.command(ctx.benchContext, "view body");
    pushModel(ctx);
    ctx.screenStack.show("chargen");
    return true;
}

void ChargenScreen::remember(const ChargenScreenContext& ctx) {
    undo_.push_back(ctx.bench.draft());
    if (undo_.size() > kUndoDepth) {
        undo_.erase(undo_.begin());
    }
}

void ChargenScreen::pushModel(const ChargenScreenContext& ctx) {
    const vector<const gameplay::MorphSliderForm*> sliders =
        CharacterBench::sliders(ctx.benchContext.forms);

    vector<::ui::UiRow> tabs;
    for (const gameplay::MorphSliderForm* slider : sliders) {
        if (!tabs.empty() && tabs.back().id == slider->category) {
            continue;
        }
        ::ui::UiRow tab;
        tab.id = slider->category;
        tab.c0 = titled(slider->category);
        tab.selected = slider->category == category_;
        tabs.push_back(std::move(tab));
    }
    ctx.ui.setRows("chargenTabs", std::move(tabs));

    vector<::ui::UiRow> rows;
    for (const gameplay::MorphSliderForm* slider : sliders) {
        if (slider->category != category_) {
            continue;
        }
        const world::CharacterDraft::Value value =
            CharacterBench::valueOf(ctx.bench.draft(), *slider);
        ::ui::UiRow row;
        row.id = slider->id.toString();
        row.c0 = slider->displayName;
        row.c1 = toRange(*slider, value.value);
        row.c2 = toRange(*slider, value.valueRight);
        row.c3 = ctx.texts.get("ui.chargen.rightSide");
        if (isSided(*slider) && !symmetric_) {
            row.tag = "sided";
        }
        rows.push_back(std::move(row));
    }
    ctx.ui.setRows("chargen", std::move(rows));
    world::CharacterDraft& draft = ctx.bench.draft();
    for (const char* slot : kWearSlots) {
        const core::Guid chosen = *world::wearSlot(draft, slot);
        str shown = ctx.texts.get("ui.chargen.auto");
        for (const auto& [id, name] : world::wearChoices(
                 ctx.benchContext.forms, draft.character, slot)) {
            if (id == chosen) {
                shown = name;
            }
        }
        ctx.ui.setString("chargen", str { slot } + "Text", shown);
    }
    ctx.ui.setString("chargen", "hairColourText",
                     kHairColours[hairColourOf(draft.hairTint)].name);
    ctx.ui.setString("chargen", "categoryText", titled(category_));
    ctx.ui.setString("chargen", "symText",
                     ctx.texts.get(symmetric_ ? "ui.chargen.symmetric"
                                              : "ui.chargen.asymmetric"));
}

void ChargenScreen::handleEvent(const ChargenScreenContext& ctx,
                                const str& /*model*/, const str& event,
                                const vector<str>& args) {
    if (!active_) {
        return;
    }
    const auto sliderOf = [&](const str& id) {
        const auto guid = core::Guid::fromString(id);
        return guid ? ctx.benchContext.forms
                          .find<gameplay::MorphSliderForm>(*guid)
                    : nullptr;
    };
    if ((event == "slide" || event == "slideRight") && args.size() >= 2) {
        const gameplay::MorphSliderForm* slider = sliderOf(args[0]);
        if (!slider) {
            return;
        }
        world::CharacterDraft::Value value =
            CharacterBench::valueOf(ctx.bench.draft(), *slider);
        const f32 moved = fromRange(*slider, args[1]);
        // The range input reports every step of a drag: one undo entry a
        // slider, not one a step.
        const bool sameSlider = !undo_.empty() &&
                                lastSlider_ == slider->id;
        if (!sameSlider) {
            remember(ctx);
            lastSlider_ = slider->id;
        }
        if (event == "slideRight") {
            value.valueRight = moved;
        } else {
            value.value = moved;
            if (!isSided(*slider) || symmetric_) {
                value.valueRight = moved;
            }
        }
        ctx.bench.draft().values[slider->id] = value;
        ctx.bench.markDirty();
        // No pushModel: the input holds the value it just reported, and
        // rebuilding the rows under a drag would drop the grab.
        return;
    }
    lastSlider_ = {};
    if (event == "wear" && args.size() >= 2) {
        // One step through the slot's choices; before the first and after
        // the last sits "automatic", the base's own choice.
        remember(ctx);
        world::CharacterDraft& draft = ctx.bench.draft();
        core::Guid* chosen = world::wearSlot(draft, args[0]);
        const auto choices = world::wearChoices(ctx.benchContext.forms,
                                                draft.character, args[0]);
        if (chosen && !choices.empty()) {
            i32 at = -1;
            for (size_t i = 0; i < choices.size(); ++i) {
                if (choices[i].first == *chosen) {
                    at = static_cast<i32>(i);
                }
            }
            const i32 count = static_cast<i32>(choices.size()) + 1;
            at = (at + 1 + (args[1] == "+" ? 1 : count - 1)) % count - 1;
            *chosen = at < 0 ? core::Guid {}
                             : choices[static_cast<size_t>(at)].first;
            ctx.bench.markDirty();
        }
    } else if (event == "hairColour") {
        remember(ctx);
        Vec4& tint = ctx.bench.draft().hairTint;
        tint = kHairColours[(hairColourOf(tint) + 1) %
                            std::size(kHairColours)].tint;
        ctx.bench.markDirty();
    } else if (event == "tab" && !args.empty()) {
        category_ = args[0];
    } else if (event == "toggleSym") {
        symmetric_ = !symmetric_;
    } else if (event == "random") {
        remember(ctx);
        ctx.bench.command(ctx.benchContext,
                          "random " + std::to_string(randomSeed_++));
    } else if (event == "reset") {
        remember(ctx);
        ctx.bench.command(ctx.benchContext, "reset");
    } else if (event == "undo") {
        if (!undo_.empty()) {
            ctx.bench.draft() = undo_.back();
            undo_.pop_back();
            ctx.bench.markDirty();
        }
    } else if (event == "view" && !args.empty()) {
        ctx.bench.command(ctx.benchContext, "view " + args[0]);
        return;
    } else if (event == "turn" && !args.empty()) {
        ctx.bench.command(ctx.benchContext, "turn " + args[0]);
        return;
    } else if (event == "light" && !args.empty()) {
        ctx.benchContext.console("settime " + args[0]);
        return;
    } else if (event == "done" || event == "skip") {
        active_ = false;
        ctx.screenStack.close("chargen");
        ctx.finished(event == "done");
        return;
    }
    pushModel(ctx);
}

} // namespace game
