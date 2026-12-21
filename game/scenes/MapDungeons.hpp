#pragma once

#include <filesystem>
#include <functional>
#include <set>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/FormTypeRegistry.hpp"
#include "engine/core/ConcurrentQueue.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Guid.hpp"
#include "engine/dungeon/DungeonBake.hpp"
#include "world/dungeon/DungeonMapSites.hpp"
#include "world/dungeon/DungeonTheme.hpp"

namespace assets {
class AssetDatabase;
}
namespace core {
class JobSystem;
}
namespace render {
class MeshCache;
struct TerrainParams;
}
namespace world {
class WorldModel;
}

namespace game {

// The dungeons of the sandbox map (docs/DUNGEON-GEN.md §8), VillageBuildings'
// sibling. A map's plan says where they are; each one is baked on a worker
// when the traveler comes near, then staged as ordinary records — its
// meshes into the mesh cache, its way in on the ground of the map, its
// cells behind the door. Nothing is written but the nav grid: the plan is
// a pure function of the map, the same dungeons come back, and what a save
// holds of them lands on the same records.
class MapDungeons {
public:
    struct Context {
        render::MeshCache& meshCache;
        data::FormDatabase& forms;
        const data::FormTypeRegistry& types;
        world::WorldModel& model;
        assets::AssetDatabase& assetDb;
        const render::TerrainParams& terrain; // the ground the doors stand on
        data::FormHandle worldspace;          // the one the map plays in
        core::JobSystem* jobs;                // null: bakes block
        std::filesystem::path cacheDir;       // where nav grids are written
        // The baked ground round (x, z) is resident: a way in is settled
        // on it, never on the coarse ground shown before it lands.
        std::function<bool(f32 x, f32 z)> groundResident;
        // Water stands at (x, z): no way in there.
        std::function<bool(f32 x, f32 z)> wetAt;
    };

    enum class State : u8 { Planned, Baking, Staged, Failed };

    // The plan to follow (null = none). A new plan forgets the previous
    // map's bakes in flight.
    void setPlan(sptr<const world::MapDungeonPlan> plan);
    const world::MapDungeonPlan* plan() const { return plan_.get(); }

    // Per frame, in the map's own worldspace: starts the bake of the
    // nearest dungeon within `range` of `focus` whose ground is resident,
    // stages those that finished. Returns the cells that gained a way in, for the caller to
    // reload where resident.
    vector<data::FormHandle> update(const Context& ctx, const Vec3& focus);

    // Bakes and stages dungeon `index` now, blocking (a save made inside
    // it, the console). False when it has no layout.
    bool ensure(const Context& ctx, u32 index,
                vector<data::FormHandle>* cells = nullptr);
    // The dungeon whose identity is `id`, or -1.
    i32 indexOf(const core::Guid& id) const;
    // The nearest dungeon to `focus`, or -1.
    i32 nearest(const Vec3& focus) const;

    State state(u32 index) const { return entries_[index].state; }
    // Where one stands before the door of a staged dungeon, and the marker
    // one arrives at inside.
    const Vec3& doorPosition(u32 index) const { return entries_[index].door; }
    const Vec3& doorFacing(u32 index) const { return entries_[index].facing; }
    const core::Guid& arrival(u32 index) const {
        return entries_[index].arrival;
    }
    // Where each way in is — the settled spot once staged, the planned
    // one before — with its kind and state, and whether the player has
    // been in (its identity is among `visited`): the minimap's marks.
    struct Mark {
        f32 x { 0.0f };
        f32 z { 0.0f };
        str label;
        bool visited { false };
    };
    vector<Mark> marks(const std::set<core::Guid>& visited) const;
    // One line per dungeon: kind, theme, distance, state.
    str describe(const Vec3& focus) const;
    void drawPanelSection(const Vec3& focus);

    bool enabled { true };
    f32 range { 450.0f }; // m: a dungeon nearer than this is made ready

private:
    struct Entry {
        State state { State::Planned };
        Vec3 door { 0.0f };
        Vec3 facing { 0.0f, 0.0f, 1.0f };
        core::Guid arrival;
        f32 bakeMs { 0.0f };
        f32 stageMs { 0.0f };
        u32 triangles { 0 };
    };
    struct Done {
        u32 generation { 0 };
        u32 index { 0 };
        dungeon::DungeonBakeResult result;
        world::DungeonPalette palette;
        dungeon::EntranceParams entrance;
        f32 bakeMs { 0.0f };
    };

    world::DungeonThemeBuild buildOf(const Context& ctx, u32 index) const;
    data::FormHandle stage(const Context& ctx, Done&& done);

    sptr<const world::MapDungeonPlan> plan_;
    vector<Entry> entries_;
    sptr<core::ConcurrentQueue<Done>> done_ {
        std::make_shared<core::ConcurrentQueue<Done>>()
    };
    u32 generation_ { 0 };
    bool baking_ { false };
};

} // namespace game
