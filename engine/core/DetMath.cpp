#include "engine/core/DetMath.hpp"

#include <cstring>

#include "engine/core/Hash.hpp"

// The backend: CORE-MATH, vendored in extern/core-math (see its README).
extern "C" {
float cr_sinf(float x);
float cr_cosf(float x);
float cr_tanf(float x);
float cr_acosf(float x);
float cr_atanf(float x);
float cr_atan2f(float y, float x);
float cr_expf(float x);
float cr_log10f(float x);
float cr_powf(float x, float y);
float cr_hypotf(float x, float y);
}

namespace dmath {

f32 sin(f32 x) { return cr_sinf(x); }
f32 cos(f32 x) { return cr_cosf(x); }
f32 tan(f32 x) { return cr_tanf(x); }
f32 acos(f32 x) { return cr_acosf(x); }
f32 atan(f32 x) { return cr_atanf(x); }
f32 atan2(f32 y, f32 x) { return cr_atan2f(y, x); }
f32 exp(f32 x) { return cr_expf(x); }
f32 log10(f32 x) { return cr_log10f(x); }
f32 pow(f32 x, f32 y) { return cr_powf(x, y); }
f32 hypot(f32 x, f32 y) { return cr_hypotf(x, y); }

namespace {

// A reproducible spread of floats, from integer arithmetic and exact
// operations only.
struct Sweep {
    u32 state { 0x9e3779b9u };
    f32 unit() { // [0, 1)
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>(state >> 8) * (1.0f / 16777216.0f);
    }
    f32 in(f32 lo, f32 hi) { return lo + (hi - lo) * unit(); }
};

template <class F>
u64 fingerprintOf(F&& sample) {
    core::Fnv64 hash;
    Sweep sweep;
    for (u32 i = 0; i < 200000; ++i) {
        const f32 value = sample(sweep);
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        hash.mix(bits);
    }
    return hash.value;
}

} // namespace

vector<Fingerprint> fingerprints() {
    return {
        { "sin", fingerprintOf([](Sweep& s) { return sin(s.in(-40.0f, 40.0f)); }) },
        { "cos", fingerprintOf([](Sweep& s) { return cos(s.in(-40.0f, 40.0f)); }) },
        { "tan", fingerprintOf([](Sweep& s) { return tan(s.in(-1.5f, 1.5f)); }) },
        { "acos", fingerprintOf([](Sweep& s) { return acos(s.in(-1.0f, 1.0f)); }) },
        { "atan", fingerprintOf([](Sweep& s) { return atan(s.in(-200.0f, 200.0f)); }) },
        { "atan2", fingerprintOf([](Sweep& s) {
              const f32 y = s.in(-8000.0f, 8000.0f);
              return atan2(y, s.in(-8000.0f, 8000.0f));
          }) },
        { "exp", fingerprintOf([](Sweep& s) { return exp(s.in(-20.0f, 20.0f)); }) },
        { "log10", fingerprintOf([](Sweep& s) { return log10(s.in(1.0e-3f, 1.0e7f)); }) },
        { "pow", fingerprintOf([](Sweep& s) {
              const f32 x = s.in(1.0e-3f, 5000.0f);
              return pow(x, s.in(0.0f, 3.0f));
          }) },
        { "hypot", fingerprintOf([](Sweep& s) {
              const f32 x = s.in(-8000.0f, 8000.0f);
              return hypot(x, s.in(-8000.0f, 8000.0f));
          }) },
        // Huge arguments take a path of their own (128-bit reduction).
        { "huge sin", fingerprintOf([](Sweep& s) { return sin(s.in(1.0e9f, 1.0e30f)); }) },
        { "huge cos", fingerprintOf([](Sweep& s) { return cos(s.in(1.0e9f, 1.0e30f)); }) },
        { "huge tan", fingerprintOf([](Sweep& s) { return tan(s.in(1.0e9f, 1.0e30f)); }) },
    };
}

} // namespace dmath
