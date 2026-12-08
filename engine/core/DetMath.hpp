#pragma once

#include "engine/core/Defines.hpp"

// Deterministic math: the transcendental functions whose result the C++
// standard leaves to the library (each platform's libm rounds its own
// way). Everything a generated world is made of — terrain, water,
// settlements, buildings, scatter — calls these instead of <cmath>, so a
// seed gives the same world whatever compiled the binary. See
// docs/DETERMINISM.md; tools/scripts/determinism_audit.py enforces it.
//
// The contract: each function returns the float NEAREST the true value
// (correct rounding), in the default rounding mode. That value is unique,
// so the backend behind this header (CORE-MATH today, DetMath.cpp) can be
// replaced by any other correctly rounded implementation without moving a
// single bit.
//
// Exact by the IEEE standard on every platform, free to use from <cmath>
// and glm: + - * /, std::sqrt, std::floor, std::ceil, std::round,
// std::trunc, std::lround, std::abs, std::fmod, std::fma, std::copysign,
// min / max / clamp / mix, glm::length, glm::dot, glm::normalize.
namespace dmath {

f32 sin(f32 x);
f32 cos(f32 x);
f32 tan(f32 x);
f32 acos(f32 x);
f32 atan(f32 x);
f32 atan2(f32 y, f32 x);
f32 exp(f32 x);
f32 log10(f32 x);
f32 pow(f32 x, f32 y);
f32 hypot(f32 x, f32 y);

// Single precision only: a double argument would be narrowed in silence.
f64 sin(f64) = delete;
f64 cos(f64) = delete;
f64 tan(f64) = delete;
f64 acos(f64) = delete;
f64 atan(f64) = delete;
f64 atan2(f64, f64) = delete;
f64 exp(f64) = delete;
f64 log10(f64) = delete;
f64 pow(f64, f64) = delete;
f64 hypot(f64, f64) = delete;

// The fingerprint of each function over a fixed spread of arguments,
// by name. The same on every platform by the contract above: the tests
// pin the values, `cooker determinism-report` prints them.
struct Fingerprint {
    const char* name;
    u64 hash;
};
vector<Fingerprint> fingerprints();

} // namespace dmath
