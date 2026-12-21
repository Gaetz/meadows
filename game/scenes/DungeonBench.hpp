#pragma once

#include <functional>

#include "data/forms/FormDatabase.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Guid.hpp"
#include "game/scenes/DungeonGenTool.hpp"

namespace game {

// What the bench asks of the scene it runs in: nothing of the dungeon is
// the bench's own — it drives the generator and the scene's camera, travel
// and play mode.
struct DungeonBenchContext {
    data::FormDatabase& forms;
    DungeonGenTool& tool;
    std::function<DungeonGenContext()> genContext;
    // Go through a door: the marker reference to arrive at.
    std::function<void(const core::Guid& arrival)> travel;
    // The free camera at `eye`, looking at `target`.
    std::function<void(const Vec3& eye, const Vec3& target)> lookFrom;
    // Take the body: play from where the last travel arrived.
    std::function<void()> play;
};

// The dungeon bench (docs/DUNGEON-GEN.md §8): the world scene opened on a
// generated dungeon, to look at it and to PLAY it — the tree and rock
// benches' sibling, except that it is the game's own scene, so the player,
// the enemies, the levers, the ladders and the water are the real ones.
// Pick a theme and a seed, generate, fly to any named place, light the
// rock to judge it, then take the body at the entrance.
class DungeonBench {
public:
    // Bakes and stages a dungeon and goes in. The message says what was
    // made, or why not.
    str generate(const DungeonBenchContext& ctx, const str& theme, u32 seed);

    // The free camera at a named place of the last dungeon: "entrance",
    // "antechamber", "heart", "goal", "station <n>", "void <n> [member]"
    // (from a station of that void, looking across it).
    str view(const DungeonBenchContext& ctx, const str& place);

    // The same from a window: theme, seed, the readings, the places.
    void drawPanel(const DungeonBenchContext& ctx, bool* open);

    // Inspection light, 0..1: added to the interior ambient so the rock
    // and the voids can be judged where nobody lit them. A bench aid, not
    // a look: play-test with it at 0.
    f32 light { 0.0f };

    bool hasDungeon() const { return arrival_.isValid(); }

private:
    i32 themeIndex_ { 0 };
    i32 seed_ { 1 };
    i32 station_ { 0 };
    core::Guid arrival_;
    str message_;
};

} // namespace game
