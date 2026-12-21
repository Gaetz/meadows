#pragma once

#include <functional>
#include <optional>

#include "data/forms/FormDatabase.hpp"
#include "engine/assets/AssetDatabase.hpp"
#include "engine/core/ConcurrentQueue.hpp"
#include "engine/core/Jobs.hpp"
#include "engine/dungeon/DungeonBake.hpp"
#include "game/LevelEditor.hpp"
#include "world/dungeon/DungeonRecords.hpp"
#include "world/worldspace/WorldModel.hpp"

namespace game {

// The dungeon-generation sub-contract (TerrainGenTool's sibling): the tool
// bakes a dungeon of a chosen THEME from a seed on a worker, then Accept
// writes the `.cmesh` + `.nvg` assets (registered LIVE so the session can
// travel there, and on the export list so the mod ships them) and stages
// every record through world::stageDungeonRecords. The outside door lands
// at the camera, in the active worldspace. docs/DUNGEON-GEN.md.
struct DungeonGenContext {
    data::FormDatabase& forms;
    LevelEditor& levelEditor;
    world::WorldModel& worldModel;
    assets::AssetDatabase& assetDb;
    data::FormHandle activeWorldspace; // where the outside door stands
    core::JobSystem* jobs { nullptr };
    u32 defaultSeed { 1337 };
    Vec3 cameraPos {};
    f32 cameraYawDeg { 0.0f };
};

class DungeonGenTool {
public:
    void drawPanel(const DungeonGenContext& ctx);

private:
    void accept(const DungeonGenContext& ctx);

    u32 seed { 0 };
    bool seedInit { false };
    i32 themeIndex { 0 };
    // Layout overrides of the theme, for quick trials.
    bool overrideLayout { false };
    i32 floors { 3 };
    i32 gridXZ { 10 };
    i32 voids { 2 };
    bool baking { false };

    // A finished bake with what it was baked as: the palette its slots
    // resolve through, the theme and seed its identity derives from.
    struct Baked {
        dungeon::DungeonBakeResult result;
        world::DungeonPalette palette;
        core::Guid theme;
        str themeName;
        u32 seed { 0 };
    };
    sptr<core::ConcurrentQueue<Baked>> done {
        std::make_shared<core::ConcurrentQueue<Baked>>()
    };
    std::optional<Baked> baked;
    // Dungeons accepted THIS session: re-Accepting one is coherent;
    // accepting over a mod from an EARLIER session is not (see the
    // warning).
    vector<core::Guid> accepted;
};

} // namespace game
