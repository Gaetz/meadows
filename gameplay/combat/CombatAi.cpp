#include "gameplay/combat/CombatAi.hpp"

#include <glm/glm.hpp>

namespace gameplay {

CombatMove chooseCombatMove(const CombatSituation& s) {
    // Courage first: a broken fighter runs no matter the geometry
    // (0.75 courage = flees below 25% health).
    if (s.healthFraction < 1.0f - glm::clamp(s.courage, 0.0f, 1.0f)) {
        return CombatMove::Flee;
    }
    // A swing in flight plays out where it stands.
    if (s.swinging) {
        return CombatMove::Strike;
    }
    // No sight: go where the target was (investigation).
    if (!s.canSee) {
        return CombatMove::Approach;
    }
    if (s.distance <= s.attackRange && s.cooldownSeconds <= 0.0f) {
        // A prostrate target is the execution opening: charge the heavy.
        return s.targetOpen ? CombatMove::Heavy : CombatMove::Strike;
    }
    // In the band but the attack is cooling: circle instead of standing
    // like a training dummy.
    if (s.distance <= s.preferredRange) {
        return CombatMove::Strafe;
    }
    return CombatMove::Approach;
}

CombatMove resolveCombatMove(CombatMove move, const CombatSituation& s) {
    if (s.finishing) {
        return s.distance <= s.attackRange ? CombatMove::Heavy
                                           : CombatMove::Approach;
    }
    const bool closing = move == CombatMove::Strike ||
                         move == CombatMove::Heavy ||
                         move == CombatMove::Approach;
    if (!closing) {
        return move;
    }
    constexpr f32 kTooClose = 0.75f; // of the band; hand-tuned
    if (s.supportBand) {
        return s.distance < s.supportDistance * kTooClose ? CombatMove::Flee
                                                          : CombatMove::Strafe;
    }
    if (s.bareHanded && s.targetArmed) {
        return CombatMove::Flee;
    }
    return move;
}

std::optional<CombatMove> parseCombatMove(std::string_view name) {
    return reflect::parseEnum<CombatMove>(kCombatMoves, name);
}

CombatStyle parseCombatStyle(std::string_view name) {
    return reflect::parseEnum<CombatStyle>(kCombatStyles, name)
        .value_or(CombatStyle::Default);
}

const char* combatMoveName(CombatMove move) {
    switch (move) {
    case CombatMove::Approach: return "approach";
    case CombatMove::Strike:   return "strike";
    case CombatMove::Strafe:   return "strafe";
    case CombatMove::Flee:     return "flee";
    case CombatMove::Heavy:    return "heavy";
    }
    return "?";
}

} // namespace gameplay
