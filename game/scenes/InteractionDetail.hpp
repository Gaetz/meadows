#pragma once

#include "data/forms/CoreForms.hpp" // data::ActorForm
#include "game/scenes/InteractionController.hpp"
#include "gameplay/interaction/FurnitureForms.hpp"

// Shared by the InteractionController's files (the prompt, the bodies,
// the grab): what an aimed entity is to the player.

namespace game::interaction {

// The prompted actor's authored follower identity — any actor you COULD
// recruit exposes his gear ([F]), not just an active party member
// (followerCategory != ""). Null for non-followers and non-actors.
const data::ActorForm* followerActor(const InteractionContext& ctx,
                                     ecs::Entity entity);

// An active follower: the player's blade spares him on the ground, and so
// does the finishing blow.
bool activeFollower(ecs::Entity entity);

// Crouched, the player may pick this actor's pocket: a living, conscious,
// peaceful actor who is not his follower and suspects nothing yet.
bool pocketable(const InteractionContext& ctx, ecs::Entity entity);

// The base form as furniture; null when the handle is not a FurnitureForm.
const gameplay::FurnitureForm* furnitureOf(const InteractionContext& ctx,
                                           const data::FormHandle& base);

// The interaction the base form offers (gameplay::furnitureInteraction);
// Use for anything that is not a FurnitureForm.
gameplay::FurnitureInteraction furnitureInteractionOf(
    const InteractionContext& ctx, const data::FormHandle& base);

// The entity's display name (its base form's); empty when it has none.
str displayNameOf(const InteractionContext& ctx, ecs::Entity entity);

} // namespace game::interaction
