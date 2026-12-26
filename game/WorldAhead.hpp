#pragma once

#include <filesystem>
#include <optional>

#include "engine/core/Defines.hpp"
#include "engine/terrain/generation/TileBake.hpp"

namespace core {
class JobSystem;
}

namespace game {

// The world of a new game, made while its player still does something else
// (the character creator stands in the world behind the menu). Its first map
// is baked in the background; whoever enters the world then waits only for
// what is left of it. Main thread.
class WorldAhead {
public:
    // `cacheDir` = the world's own cache root.
    void begin(const render::terraingen::TileBakeParams& params,
               std::filesystem::path cacheDir);
    // Every frame: starts the bake as soon as no other is under way.
    void update(core::JobSystem& jobs);
    // Forgets the world. A bake already started goes on: it is the cache of
    // a world that may be entered.
    void end() { wanted_.reset(); }
    bool active() const { return wanted_.has_value(); }

private:
    struct Wanted {
        render::terraingen::TileBakeParams params;
        std::filesystem::path cacheDir;
        bool started { false };
    };
    std::optional<Wanted> wanted_;
};

} // namespace game
