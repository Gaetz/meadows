#include "game/scenes/NewWorldScreen.hpp"

#include <random>

#include "engine/ui/UiSystem.hpp"
#include "game/ScreenStack.hpp"
#include "game/WorldIdentity.hpp"

namespace game {

void NewWorldScreen::open(const NewWorldScreenContext& ctx) {
    ctx.ui.setBool("newworld", "underWay", ctx.gameUnderWay);
    // The world behind the menu: starting there waits for nothing.
    ctx.ui.setString("newworld", "seed", std::to_string(ctx.seed));
    ctx.screenStack.show("newworld");
}

void NewWorldScreen::drawSeed(const NewWorldScreenContext& ctx) {
    // det-ok: the one draw that must differ every time; everything after it
    // is a function of the number shown.
    std::random_device entropy;
    // Six digits: easy to read out, and a million worlds to draw from.
    ctx.ui.setString("newworld", "seed",
                     std::to_string(100000u + entropy() % 900000u));
}

void NewWorldScreen::handleEvent(const NewWorldScreenContext& ctx,
                                 const str& event) {
    if (event == "randomSeed") {
        drawSeed(ctx);
    } else if (event == "startWorld") {
        const auto seed =
            worldSeedFromText(ctx.ui.getString("newworld", "seed"));
        if (!seed) {
            drawSeed(ctx); // blank: show the world drawn, start on the next
            return;
        }
        ctx.start(*seed);
    } else if (event == "resumeWorld") {
        ctx.resume();
    } else if (event == "newWorldBack") {
        ctx.screenStack.closeTop();
    }
}

} // namespace game
