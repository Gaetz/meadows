#pragma once

#include <functional>

#include "game/scenes/CharacterBench.hpp"

namespace ui {
class UiSystem;
}
namespace data {
class TextTable;
}

namespace game {

class ScreenStack;

struct ChargenScreenContext {
    ::ui::UiSystem& ui;       // the "chargen" and "chargenTabs" models
    ScreenStack& screenStack;
    const data::TextTable& texts;
    CharacterBench& bench;
    CharacterBenchContext benchContext;
    // The player is done: `accepted` = keep the look (false = skipped).
    std::function<void(bool accepted)> finished;
};

// The character creator screen (docs/PERSONNAGES.md §4, brick 9): the
// game's face of the character bench. The bench stands the character in
// the world and owns the edited draft; this screen shows its sliders one
// category at a time and turns the player's clicks into bench edits. The
// dev panel (CharacterBench::drawPanel) edits the same draft.
class ChargenScreen {
public:
    // Stands the character and shows the screen. false when the character
    // base cannot be loaded: the game then starts without a creator.
    bool open(const ChargenScreenContext& ctx);
    void handleEvent(const ChargenScreenContext& ctx, const str& model,
                     const str& event, const vector<str>& args);
    bool active() const { return active_; }

private:
    void pushModel(const ChargenScreenContext& ctx);
    void remember(const ChargenScreenContext& ctx);

    bool active_ { false };
    bool symmetric_ { true };
    str category_ { "macro" };
    u32 randomSeed_ { 1 };
    size_t hairColour_ { 0 }; // index into the screen's hair colours
    vector<world::CharacterDraft> undo_; // newest last, bounded
    core::Guid lastSlider_;              // the slider being dragged
};

} // namespace game
