#pragma once

#include "engine/core/Defines.hpp"
#include "gameplay/stats/Resonance.hpp"

// ResonanceDecays: transient resonance contributions that fade toward 0
// after a duration effect with expiryMode="decay" expires. One per actor,
// invisible to designers — populated automatically by tickCharacter().

namespace gameplay {

struct ResonanceDecay {
    u32 attrId       { 0 };      // attr("onyx"), attr("amber"), or attr("garnet")
    f32 remaining    { 0.0f };   // approaches 0; same sign as original magnitude
    f32 decayPerHour { 1.0f };   // pts/game-hour toward 0
    f32 initial      { 0.0f };   // snapshot for UI progress bars
};

struct AbilitySystem;

struct ResonanceDecays {
    vector<ResonanceDecay> list;
};

// Adds all active decay contributions to `res` (before the harmony cascade).
void addResonanceDecayToResonance(const ResonanceDecays& decays, Resonance& res);

// Advances all decays toward 0 by `gameHours`; removes fully-decayed entries.
void tickResonanceDecays(ResonanceDecays& decays, f32 gameHours);

// Which clock an effect's duration runs on.
enum class EffectClock : u8 { RealTime, GameTime };

// The resonance effects of `clock` that expire within `dt` (their clock's
// seconds) and decay on expiry leave a decay entry behind. Called BEFORE
// the tick that removes them.
void registerExpiringDecays(const AbilitySystem& system, ResonanceDecays& decays,
                            f32 dt, EffectClock clock);

} // namespace gameplay
