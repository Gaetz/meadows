#pragma once

#include <functional>

#include "engine/core/Defines.hpp"

namespace ui {
class UiSystem;
}

namespace game {

class ScreenStack;

struct NewWorldScreenContext {
    ::ui::UiSystem& ui; // the "newworld" model
    ScreenStack& screenStack;
    u32 seed { 0 }; // of the world behind the menu
    // A generated game is under way behind the menu: it can be resumed.
    bool gameUnderWay { false };
    std::function<void(u32 seed)> start; // a new game in that world
    std::function<void()> resume;
};

// The screen before a new game in the generated world: the seed of the world
// already loaded, until another is typed (a number or a name,
// worldSeedFromText) or drawn. A drawn one is only shown, never started at
// once: its world may take minutes to make, and a player can note it first.
class NewWorldScreen {
public:
    void open(const NewWorldScreenContext& ctx);
    void handleEvent(const NewWorldScreenContext& ctx, const str& event);

private:
    void drawSeed(const NewWorldScreenContext& ctx);
};

} // namespace game
