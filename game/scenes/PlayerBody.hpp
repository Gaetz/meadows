#pragma once

#include <optional>

#include "engine/anim/Anim.hpp"
#include "engine/core/Defines.hpp"
#include "engine/render/SceneView.hpp"
#include "engine/rhi/Rhi.hpp"
#include "game/CharacterLibrary.hpp"
#include "gameplay/combat/MeleeSwing.hpp"

namespace assets {
class AssetDatabase;
}
namespace rhi {
class Device;
}

namespace game {

struct RigData;

struct PlayerBodyContext {
    rhi::Device& device;
    data::FormDatabase& forms;
    assets::AssetDatabase& assetDb;
    CharacterLibrary& characters;
    // The look the player made (null = the data's default appearance).
    const world::CharacterDraft* look;
    // The skeleton and clips of a glTF asset, from the NPC rig cache.
    std::function<const RigData*(const core::Guid& asset)> rig;
};

// The player's own body, seen from its eyes (docs/PERSONNAGES.md,
// "première personne"). It is the character the creator made, of which
// the arms and the legs are drawn — the camera stands where the head and
// the chest would be — animated by the same clips the NPCs play. THE ANIMATION IS THE AUTHORITY OVER THE BLADE: the sword
// is drawn in the animated hand, and the melee hit test follows that same
// blade (PlayerController reads weaponSocket()), as it does for NPCs.
//
// The weapon's swing timings stay the clock of the fight: the attack clip
// is warped onto them — its wind-up over the swing's wind-up, its fastest
// stretch over the active window, the rest over the recovery.
class PlayerBody {
public:
    // What the body does this frame.
    struct Frame {
        Vec3 feet { 0.0f };
        f32 yaw { 0.0f };   // the camera's
        f32 pitch { 0.0f }; // the camera's: the arms turn with the look
        f32 eyeHeight { 1.6f };
        bool weaponDrawn { false };
        bool visible { false };
        const gameplay::MeleeSwing* swing { nullptr };
        gameplay::SwingTiming timing {};
    };

    // Bakes the body and fetches its clips; rebuilt when invalidated (a
    // new look). false = no character base on this machine: the game keeps
    // the bare sword it had.
    bool ensure(const PlayerBodyContext& ctx);
    void invalidate() { dirty_ = true; }
    void destroy(rhi::Device& device);
    bool ready() const { return assets_ != nullptr && vertices_.id != 0; }

    // Tries another animation in a slot ("idle", "attack", "block"): the
    // first asset of `assets` that holds one named `animation`. To audition
    // clips from the console (`fp clip`); the data's AnimClipForms are what
    // a build ships. The message says what was found.
    str audition(const PlayerBodyContext& ctx, const str& slot,
                 const str& animation, const vector<core::Guid>& assets);

    void update(const Frame& frame, f32 dt);
    void extract(render::RenderSnapshot& out) const;

    // How a drawn weapon is carried before the eye, on top of the clip:
    // raised by `carryRaise` (radians, about the eye) and brought
    // `carryForward` metres nearer the middle of the view. The clips were
    // posed to be seen from outside and hold the blade low. [cpp-tuning],
    // live through the console (`fp carry`).
    f32 carryRaise { 0.61f };
    f32 carryForward { 0.75f };

    // The hand's weapon socket in world space, as of the last update: the
    // grip at its origin, the blade along its +y. nullopt while the body
    // is not shown.
    std::optional<Mat4> weaponSocket() const;

private:
    // One clip of the body, on the base's reference skeleton.
    struct Clip {
        anim::AnimClip clip;
        // Attack clips: where the wind-up ends and where the strike ends,
        // in clip seconds (the stretch the blade moves fastest over).
        f32 strikeStart { 0.0f };
        f32 strikeEnd { 0.0f };
    };
    bool fetchClip(const PlayerBodyContext& ctx, const char* editorId,
                   Clip& out);
    void findStrike(Clip& clip) const;
    void pose(const Clip& clip, f32 time, anim::Pose& out) const;

    CharacterAssets* assets_ { nullptr };
    bool dirty_ { true };
    bool failed_ { false };
    anim::Skeleton skeleton_;
    anim::Pose pose_;
    anim::Pose blendFrom_; // the pose a state change fades out of
    f32 blend_ { 1.0f };   // 0 -> 1 across the fade
    i32 state_ { -1 };     // which clip family was playing last frame
    vector<Mat4> jointModel_;
    vector<Mat4> palette_;
    Clip idle_;        // unarmed
    Clip swordIdle_;
    Clip swordAttack_;
    Clip swordBlock_;
    f32 time_ { 0.0f };
    i32 handJoint_ { -1 };
    // The joints that turn with the look: the top of the spine and all
    // that hangs from it (shoulders, arms, hands).
    vector<u8> upperBody_;
    f32 bodyEyeHeight_ { 1.55f };

    Mat4 world_ { 1.0f };
    bool shown_ { false };
    bool blocking_ { false };

    rhi::BufferHandle vertices_ {};
    rhi::BufferHandle indices_ {};
    u32 indexCount_ { 0 };
    vector<render::RenderSnapshot::SkinnedPart> parts_;
};

} // namespace game
