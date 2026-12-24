#pragma once

#include "engine/core/Defines.hpp"
#include "engine/rock/Cliff.hpp"
#include "engine/rock/Rock.hpp"

namespace data {
class FormDatabase;
class FormTypeRegistry;
}
namespace render {
class WorldRenderer;
struct TerrainParams;
}
namespace rhi {
class Device;
}

namespace game {

// The rock generator's specimen (docs/PAYSAGE.md): one generated rock
// stood on the ground, regenerated on every knob change and drawn as the
// world will draw it — a rock slot of the vegetation system in showcase
// mode, with its stone. The rocks come from the RockTypeForm records
// (rocks.toml); only the stone's look is saved from here
// (mods/rock-look.toml). RockCreationScene hosts it as the bench where
// a rock is judged.
struct RockGenContext {
    rhi::Device& device;
    render::WorldRenderer& renderer;
    const render::TerrainParams& terrain;
    const data::FormDatabase& forms; // the rock types and the saved look
    const data::FormTypeRegistry& formTypes;
};

// What stands on the bench: one rock, or a test wall of ground rebuilt
// as a masoned cliff (Cliff.hpp).
enum class RockSubject : u8 { Rock, Cliff };

// The bench's test wall: an escarpment of this height rising over this
// run of ground, its face turned off the beds' strike, bulging in and
// out, with an optional gully — gentle ground the masonry must leave
// bare.
struct TestWall {
    f32 height { 70.0f };
    f32 run { 40.0f };
    f32 faceTurnDeg { 20.0f };
    f32 bulge { 5.0f };
    bool gully { true };
    f32 at(f32 x, f32 z) const;
};

class RockGenTool {
public:
    // The knobs, inside the caller's window: type, seed, detail, every
    // parameter of the rock, the stone and its look, the instance's
    // scale and facing. A change only marks the specimen stale.
    void drawKnobs(const RockGenContext& ctx);

    // Stands the specimen on the ground at (x, z), its strike turned
    // `yawDeg` about the vertical.
    void place(const RockGenContext& ctx, f32 x, f32 z, f32 yawDeg);

    // Rebuilds what the knobs left stale. Once per frame, BEFORE the
    // frame is recorded: it replaces GPU buffers.
    void apply(const RockGenContext& ctx);

    // Draws the parameters of one rock of the named type (a
    // RockTypeForm's editor id) from the current seed, with the type's
    // stone. False when no record bears the name: the generator's base
    // outcrop stands in.
    bool drawFromType(const RockGenContext& ctx, const str& name);

    void setSubject(RockSubject next);

    RockSubject subject { RockSubject::Rock };
    rock::CliffParams cliff;
    TestWall wall;
    bool showStones { true }; // the cliff as seen near: broken into stones
    bool showGround { true }; // the wall's smooth ground under the blocks
    rock::RockParams params;
    str typeName { "outcrop" };
    bool byHand { false }; // a knob was moved since the last draw
    i32 detail { 2 };
    i32 stoneSet { 0 };
    f32 textureScale { 1.0f }; // the type's own share of the tiling
    bool occlusion { true }; // bake the creases' vertex occlusion
    f32 scale { 1.0f };      // the scatter's uniform instance scale

private:
    void drawRockKnobs(const RockGenContext& ctx);
    void drawCliffKnobs();
    void drawStoneKnobs(const RockGenContext& ctx);
    render::MeshData bakeSubject();

    u32 blocks { 0 };
    bool placed { false };
    bool meshStale { false };
    bool instanceStale { false };
    Vec3 position {};
    f32 yawDeg { 0.0f };
    u32 triangles { 0 };
    rock::RockBounds bounds;
};

} // namespace game
