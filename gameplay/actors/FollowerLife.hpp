#pragma once

#include "engine/core/Defines.hpp"

namespace core {
class Rng;
}

namespace gameplay {

struct StatsTuningForm;

// ---- Convalescence -----------------------------------------------------
// The rules live HERE (sim, headless, doctested); the game side
// (FollowerController) only sweeps the live NPCs and calls in. A
// follower falls unconscious and wakes like anyone (docs/STATS.md §4,
// gameplay::tickUnconscious); what is follower-specific is the rest he
// demands once wounded past the bar (a wound's aggravation is the
// general injuries rule, gameplay::rollAggravation). Reused systems
// (§2.11): the Injuries container and its recovery clocks.

struct Injury;
struct Injuries;
struct StatBlock;
struct FollowerState;
class GameplayTagRegistry;

// Convalescence rules: a follower whose injuries crossed the severity bar
// (any injury at severity >= 1 — i.e. wounded AGAIN before healing)
// demands rest at home. `convalescenceHours` = the longest remaining
// recovery among his injuries (the Injury.recoveryHoursRemaining clock —
// the injuries system's own timer, not a new one).
bool needsConvalescence(const Injuries& injuries);
f32 convalescenceHours(const Injuries& injuries);

// True while `state.followerDownedRecoveryHours` (an absolute GameClock
// game-hour stamp — the VendorState.lastRestockHours idiom) lies in the
// future: recruiting is refused, mirrored as the player's
// Follower.Convalescent tag for the dialogue conditions.
bool followerConvalescent(const FollowerState& state, f64 nowHours);

} // namespace gameplay
