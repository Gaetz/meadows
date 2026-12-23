#pragma once

#include <functional>

#include "data/forms/FormDatabase.hpp"
#include "engine/anim/Anim.hpp"
#include "engine/core/Defines.hpp"
#include "engine/core/Guid.hpp"
#include "engine/render/SceneView.hpp"
#include "engine/rhi/Rhi.hpp"
#include "game/CharacterLibrary.hpp"

namespace assets {
class AssetDatabase;
}
namespace gameplay {
struct MorphSliderForm;
}
namespace rhi {
class Device;
}

namespace game {

// What the bench asks of the scene it runs in.
struct CharacterBenchContext {
    rhi::Device& device;
    data::FormDatabase& forms;
    assets::AssetDatabase& assetDb;
    CharacterLibrary& characters;
    // The free camera: where it is, and placing it at `eye` looking at
    // `target`.
    std::function<Vec3()> cameraPosition;
    std::function<Vec3()> cameraForward;
    std::function<void(const Vec3& eye, const Vec3& target)> lookFrom;
    std::function<f32(f32 x, f32 z)> groundHeight;
    // Runs a console line (the lighting presets are console commands).
    std::function<void(const str& line)> console;
    // The player's look: the one a save holds (null = none yet), and
    // making the draft the player's.
    std::function<const world::CharacterDraft*()> playerLook;
    std::function<void(const world::CharacterDraft&)> adopt;
};

// The character bench (docs/PERSONNAGES.md §4, brick 6): one character
// stood in the world scene, drawn by the game's own renderer under the
// game's own light, and every slider of the creator in a window. It is
// where a morph is judged, and the model the creator screen drives: the
// screen and this panel edit the same CharacterDraft.
class CharacterBench {
public:
    // Stands the character a few steps before the camera and frames it.
    // The message says what was done, or why not.
    str open(const CharacterBenchContext& ctx);
    void close(const CharacterBenchContext& ctx);
    bool isOpen() const { return assets_ != nullptr; }

    // Re-bakes after an edit and advances the idle pose. Runs with the
    // simulation paused: the bench lives in the spectator view.
    void update(const CharacterBenchContext& ctx, f32 dt);
    void extract(render::RenderSnapshot& out) const;
    void drawPanel(const CharacterBenchContext& ctx, bool* open);

    // `set <slider> <value> [right]`, `view face|body|side|back`,
    // `random <seed>`, `reset`, `animate 0|1`, `list [category]`,
    // `export <name>` — the bench by script.
    str command(const CharacterBenchContext& ctx, const str& args);

    // The creator's sliders, macro first then by category and order; and
    // what a draft holds for one (its default when the draft is silent).
    static vector<const gameplay::MorphSliderForm*> sliders(
        const data::FormDatabase& forms);
    static world::CharacterDraft::Value valueOf(
        const world::CharacterDraft& draft,
        const gameplay::MorphSliderForm& slider);

    // The edited appearance. Changing it by hand needs markDirty().
    world::CharacterDraft& draft() { return draft_; }
    const world::CharacterDraft& draft() const { return draft_; }
    void markDirty() { dirty_ = true; }

    f32 lastBakeMs() const { return lastBakeMs_; }

private:
    void rebake(const CharacterBenchContext& ctx);
    void view(const CharacterBenchContext& ctx, const str& which);
    void randomize(const CharacterBenchContext& ctx, u32 seed);
    str wear(const CharacterBenchContext& ctx, const str& slot, i32 index);

    CharacterAssets* assets_ { nullptr };
    world::CharacterDraft draft_;
    world::CharacterDraft initial_; // what `reset` goes back to
    bool dirty_ { false };
    bool symmetric_ { true };
    bool animate_ { true };
    i32 randomSeed_ { 1 };
    f32 lastBakeMs_ { 0.0f };

    Vec3 spot_ { 0.0f };
    f32 yaw_ { 0.0f }; // the character turned about its axis, radians
    f32 height_ { 1.7f };

    anim::Skeleton skeleton_;
    anim::Pose pose_;
    vector<Mat4> palette_;
    anim::AnimClip idle_; // on the base's reference skeleton; empty = rest
    f32 time_ { 0.0f };

    rhi::BufferHandle vertices_ {};
    rhi::BufferHandle indices_ {};
    u32 indexCount_ { 0 };
    u64 vertexBytes_ { 0 };
    vector<render::RenderSnapshot::SkinnedPart> parts_;
    char exportName_[64] { "my-character" };
    str message_;
};

} // namespace game
