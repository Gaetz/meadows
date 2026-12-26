#pragma once

#include <functional>
#include <optional>

#include "data/forms/FormDatabase.hpp"
#include "engine/anim/Anim.hpp"
#include "engine/anim/Retarget.hpp"

// Forms -> anim runtime mapping. The engine's anim
// module consumes plain structs (rule n°2 of the pass: engine never sees
// data::); THIS is where AnimGraphForm + its child states/transitions and
// AnimClipForm + events become an anim::GraphDesc.
//
// Clips live in glTF assets: the caller provides the resolver (runtime
// side — it owns the asset database and caching). The bridge itself is
// pure and headless-testable with a fake resolver.
//
// HOW TO FILL: cache GraphDescs by graph guid (they are
// immutable per resolve); one GraphInstance per animated entity, stored
// in a runtime component; entity speed and tags flow in per frame.

namespace data {
struct ActorForm;
class EditSession;
}

namespace world {

// (assetGuid, animationName) -> clip. Return nullopt on failure; the
// bridge then skips the state (logged) instead of failing the graph.
using ClipResolver = std::function<std::optional<anim::AnimClip>(
    const core::Guid& asset, const str& animationName)>;

// The timeline event of a foot coming down (sound by ground, noise).
inline constexpr const char* kFootstepEvent = "Footstep";

// `skeleton` = the one the resolved clips play on: the gaits of a blended
// state are lined up on its feet (without it they are mixed as they come),
// and fire kFootstepEvent where those come down, unless the clip's own
// AnimEventForms say when.
std::optional<anim::GraphDesc> buildAnimGraph(
    const data::FormDatabase& forms, const core::Guid& graphId,
    const ClipResolver& resolveClip,
    const anim::Skeleton* skeleton = nullptr);

// Session-aware variant (anim preview): the SAME mapping, but
// forms are read through an EditSession so unsaved drafts and
// session-created states/transitions/events preview live before export.
// Child order: base handle order first, then session-created children
// sorted by (editorId, guid) — deterministic within a session.
std::optional<anim::GraphDesc> buildAnimGraph(
    const data::EditSession& session, const core::Guid& graphId,
    const ClipResolver& resolveClip,
    const anim::Skeleton* skeleton = nullptr);

// Actor visual resolution: ActorForm.appearance ->
// what to draw. v1 picks the FIRST filled slot mesh (a single body mesh);
// full per-slot compositing (equipment swaps a slot's mesh) is the
// EquipmentVisuals vertical. nullopt = no 3D visual (2D/legacy actor).
struct ActorVisual {
    core::Guid skeleton;  // glTF asset carrying the rig (and its clips)
    core::Guid mesh;      // skinned body mesh asset
    Vec4 tint { 1.0f };   // AppearanceForm.skinTint
    core::Guid animGraph; // ActorForm.animGraph
};
std::optional<ActorVisual> resolveActorVisual(const data::FormDatabase& forms,
                                              const data::ActorForm& actor);

// The retargeting table for clips of `source` played on `target`: the
// RetargetMapForm that binds the most joints (ties: first in load order).
// An empty map (no table binds anything) means the clip cannot be carried
// over.
anim::RetargetMap resolveRetargetMap(const data::FormDatabase& forms,
                                     const anim::Skeleton& source,
                                     const anim::Skeleton& target);

} // namespace world
