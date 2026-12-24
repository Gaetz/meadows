#include <doctest/doctest.h>

#include <cmath>

#include <glm/glm.hpp>

#include "engine/render/landscape/Atmosphere.hpp"
#include "engine/render/landscape/SkySystem.hpp"

namespace {

const Vec3 kLuma { 0.299f, 0.587f, 0.114f };

Vec3 sunAt(f32 degrees) {
    const f32 angle = glm::radians(degrees);
    return { std::cos(angle), std::sin(angle), 0.0f };
}

Vec3 skyColour(f32 sunDegrees, const Vec3& dir) {
    const Vec3 sun = sunAt(sunDegrees);
    return render::atmosphere::scatter(sun.y).radiance(glm::normalize(dir),
                                                       sun);
}

} // namespace

TEST_CASE("atmosphere: blue overhead at noon, paler toward the horizon") {
    const Vec3 up = skyColour(60.0f, { 0.0f, 1.0f, 0.0f });
    const Vec3 low = skyColour(60.0f, { 0.0f, 0.05f, 1.0f });
    CHECK(up.b > 2.0f * up.r);
    CHECK(glm::dot(low, kLuma) > 2.0f * glm::dot(up, kLuma));
    CHECK(low.r / low.b > 1.5f * up.r / up.b);
}

TEST_CASE("atmosphere: the sun reddens and dims as it sets, then is gone") {
    using render::atmosphere::sunTransmittance;
    f32 before = 1.0f;
    f32 redness = 0.0f;
    for (const f32 degrees : { 80.0f, 40.0f, 15.0f, 5.0f, 1.0f }) {
        const Vec3 light = sunTransmittance(sunAt(degrees).y);
        CHECK(glm::dot(light, kLuma) < before);
        CHECK(light.r / light.b > redness);
        before = glm::dot(light, kLuma);
        redness = light.r / light.b;
    }
    CHECK(glm::length(sunTransmittance(sunAt(-3.0f).y)) < 1e-4f);
    // The low sky on its side burns, the far one does not.
    const Vec3 toward = skyColour(2.0f, { 1.0f, 0.05f, 0.3f });
    const Vec3 away = skyColour(2.0f, { -1.0f, 0.05f, 0.3f });
    CHECK(toward.r > 1.5f * away.r);
}

TEST_CASE("atmosphere: every direction and hour gives a finite light, never "
          "below nothing") {
    for (f32 degrees = -18.0f; degrees <= 90.0f; degrees += 4.0f) {
        for (i32 i = 0; i < 40; ++i) {
            const f32 turn = 2.4f * static_cast<f32>(i);
            const Vec3 dir { std::cos(turn),
                             static_cast<f32>(i) / 39.0f * 1.4f - 0.4f,
                             std::sin(turn) };
            const Vec3 c = skyColour(degrees, dir);
            CHECK(std::isfinite(c.r + c.g + c.b));
            CHECK(glm::min(c.r, glm::min(c.g, c.b)) >= 0.0f);
        }
    }
}

TEST_CASE("atmosphere: the low sun and the night keep the painted sky") {
    render::SkySystem scattered;
    render::SkySystem painted;
    painted.scatteredSky = false;
    for (const f32 hour : { 0.0f, 3.0f, 18.1f, 21.0f }) {
        scattered.timeOfDay = painted.timeOfDay = hour;
        const auto a = scattered.evaluate();
        const auto b = painted.evaluate();
        CHECK(a.scattered);
        CHECK(glm::distance(a.sunColor, b.sunColor) < 1e-4f);
        // Away from the sun's glow, which takes another shape.
        for (const f32 up : { 0.0f, 0.2f, 1.0f }) {
            const Vec3 dir = glm::normalize(
                Vec3 { -b.sunDirection.x, up * 4.0f, -b.sunDirection.z });
            const Vec3 one = a.radiance(dir);
            const Vec3 other = b.radiance(dir);
            CHECK(glm::distance(one, other) <
                  0.03f + 0.15f * glm::length(other));
        }
    }
}
