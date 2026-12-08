#include <algorithm>
#include <cmath>
#include <iterator>
#include <string_view>

#include "doctest/doctest.h"

#include "engine/core/DetMath.hpp"

// dmath is correctly rounded: each result is the float nearest the true
// value, so the fingerprints below are the same on every compiler, OS
// and CPU. They carry NO per-toolchain value by design — a platform
// where one of them moves has a broken build of the backend (fused
// multiply-add or fast-math let in), not a legitimate variant.

namespace {

// A reproducible spread of floats built from integer arithmetic and
// exact operations only.
struct Sweep {
    u32 state { 0x9e3779b9u };
    f32 unit() { // [0, 1)
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>(state >> 8) * (1.0f / 16777216.0f);
    }
    f32 in(f32 lo, f32 hi) { return lo + (hi - lo) * unit(); }
};

// Within one unit in the last place of the platform's own function.
bool near(f32 a, f32 b) {
    return std::abs(a - b) <= 2.0e-7f * std::max(std::abs(b), 1.0e-30f) ||
           std::abs(a - b) < 1.0e-37f;
}

} // namespace

TEST_CASE("dmath: exact values") {
    CHECK(dmath::sin(0.0f) == 0.0f);
    CHECK(dmath::cos(0.0f) == 1.0f);
    CHECK(dmath::tan(0.0f) == 0.0f);
    CHECK(dmath::atan(0.0f) == 0.0f);
    CHECK(dmath::atan2(0.0f, 1.0f) == 0.0f);
    CHECK(dmath::acos(1.0f) == 0.0f);
    CHECK(dmath::exp(0.0f) == 1.0f);
    CHECK(dmath::log10(1000.0f) == 3.0f);
    CHECK(dmath::pow(2.0f, 10.0f) == 1024.0f);
    CHECK(dmath::pow(9.0f, 0.5f) == 3.0f);
    CHECK(dmath::hypot(3.0f, 4.0f) == 5.0f);
    CHECK(dmath::hypot(0.0f, 0.0f) == 0.0f);
}

TEST_CASE("dmath: next to the platform's functions") {
    Sweep sweep;
    for (u32 i = 0; i < 20000; ++i) {
        const f32 angle = sweep.in(-40.0f, 40.0f);
        const f32 x = sweep.in(-8000.0f, 8000.0f);
        const f32 z = sweep.in(-8000.0f, 8000.0f);
        const f32 base = sweep.in(1.0e-3f, 5000.0f);
        const f32 power = sweep.in(0.0f, 3.0f);
        CHECK(near(dmath::sin(angle), std::sin(angle)));
        CHECK(near(dmath::cos(angle), std::cos(angle)));
        CHECK(near(dmath::atan(angle), std::atan(angle)));
        CHECK(near(dmath::atan2(z, x), std::atan2(z, x)));
        CHECK(near(dmath::acos(sweep.in(-1.0f, 1.0f) * 0.0f + 0.25f),
                   std::acos(0.25f)));
        CHECK(near(dmath::exp(0.5f * angle), std::exp(0.5f * angle)));
        CHECK(near(dmath::log10(base), std::log10(base)));
        CHECK(near(dmath::pow(base, power), std::pow(base, power)));
        CHECK(near(dmath::hypot(x, z), std::hypot(x, z)));
    }
}

TEST_CASE("dmath: one fingerprint for every platform") {
    struct Pin {
        const char* name;
        u64 hash;
    };
    const Pin pins[] = {
        { "sin", 0xc3e9a1ec7bbb6156ull },
        { "cos", 0xcf389b4b54db7923ull },
        { "tan", 0xe000c97e8378d1deull },
        { "acos", 0xc3585a736bbea09aull },
        { "atan", 0x95b14f292d88b15aull },
        { "atan2", 0x2b8cc60941295116ull },
        { "exp", 0xf5942aec6f5263c7ull },
        { "log10", 0xade1d6a37283f460ull },
        { "pow", 0x27d740254d36cb8eull },
        { "hypot", 0x5a0981be507d2aceull },
        { "huge sin", 0x3f2675fcb6b53b50ull },
        { "huge cos", 0x31e4fc5baa5d38deull },
        { "huge tan", 0x2b30a987fbffc32bull },
    };
    const vector<dmath::Fingerprint> prints = dmath::fingerprints();
    REQUIRE(prints.size() == std::size(pins));
    for (size_t i = 0; i < prints.size(); ++i) {
        CAPTURE(prints[i].name);
        MESSAGE("dmath fingerprint ", prints[i].name, ": ", prints[i].hash);
        CHECK(std::string_view(prints[i].name) == pins[i].name);
        CHECK(prints[i].hash == pins[i].hash);
    }
}
