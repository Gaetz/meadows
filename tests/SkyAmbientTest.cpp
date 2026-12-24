#include <doctest/doctest.h>

#include "engine/render/FrameComposer.hpp"
#include "engine/render/landscape/SkyAmbient.hpp"

#include <glm/glm.hpp>

namespace {

const Vec3 kLuma { 0.299f, 0.587f, 0.114f };
const Vec3 kUp { 0.0f, 1.0f, 0.0f };

render::SkySystem::SkyState skyAt(f32 hour, f32 coverage = 0.0f) {
    render::SkySystem sky;
    sky.timeOfDay = hour;
    return sky.evaluate({ .cloudCoverage = coverage });
}

f32 luma(const Vec3& c) { return glm::dot(c, kLuma); }

} // namespace

TEST_CASE("sky ambient: an up-facing surface keeps the authored level") {
    for (const f32 hour : { 2.0f, 6.5f, 10.5f, 14.0f, 17.8f, 21.0f }) {
        const auto sky = skyAt(hour);
        const auto ambient = render::evaluateSkyAmbient(
            sky, { .skyTint = 1.0f, .groundBounce = Vec3 { 0.2f } });
        CHECK(luma(ambient.evaluate(kUp, 0.0f)) ==
              doctest::Approx(luma(sky.ambientColor)).epsilon(0.001));
    }
}

TEST_CASE("sky ambient: the sky's own level only ever raises the "
          "authored one") {
    for (const f32 hour : { 2.0f, 14.0f, 18.0f }) {
        const auto sky = skyAt(hour);
        const auto ambient = render::evaluateSkyAmbient(
            sky, { .skyEnergy = 1.0f, .groundBounce = Vec3 { 0.0f } });
        CHECK(luma(ambient.evaluate(kUp, 0.0f)) >=
              luma(sky.ambientColor) * 0.999f);
    }
    const auto noon = skyAt(14.0f);
    CHECK(luma(render::evaluateSkyAmbient(noon, { .skyEnergy = 1.0f })
                   .evaluate(kUp, 0.0f)) > 1.1f * luma(noon.ambientColor));
}

TEST_CASE("sky ambient: without sky tint every direction has the "
          "authored hue") {
    const auto sky = skyAt(14.0f);
    const auto ambient = render::evaluateSkyAmbient(
        sky, { .skyTint = 0.0f, .groundBounce = Vec3 { 0.0f } });
    const Vec3 side =
        ambient.evaluate(glm::normalize(Vec3 { 0.6f, 0.2f, -0.4f }), 0.0f);
    const Vec3 hue = sky.ambientColor / luma(sky.ambientColor);
    CHECK(side.x / luma(side) == doctest::Approx(hue.x).epsilon(0.001));
    CHECK(side.z / luma(side) == doctest::Approx(hue.z).epsilon(0.001));
}

TEST_CASE("sky ambient: walls receive less than the ground, undersides "
          "only the ground's return") {
    const auto sky = skyAt(14.0f);
    const auto ambient = render::evaluateSkyAmbient(
        sky, { .groundBounce = Vec3 { 0.0f } });
    const f32 up = luma(ambient.evaluate(kUp, 1.0f));
    const f32 wall = luma(ambient.evaluate({ 0.0f, 0.0f, 1.0f }, 1.0f));
    const f32 down = luma(ambient.evaluate(-kUp, 1.0f));
    CHECK(wall < up);
    CHECK(wall > 0.25f * up);
    // (a first-order expansion leaves some of a bright horizon below)
    CHECK(down < 0.2f * up);

    const auto bounced = render::evaluateSkyAmbient(
        sky, { .groundBounce = Vec3 { 0.2f } });
    CHECK(luma(bounced.evaluate(-kUp, 1.0f)) >
          luma(bounced.evaluate(-kUp, 0.0f)));
    CHECK(luma(bounced.evaluate(-kUp, 0.0f)) > down);
}

TEST_CASE("sky ambient: at dusk the wall facing the sun is the warm one") {
    const auto sky = skyAt(18.0f);
    const auto ambient = render::evaluateSkyAmbient(
        sky, { .skyTint = 1.0f, .groundBounce = Vec3 { 0.0f } });
    const Vec3 toSun = glm::normalize(
        Vec3 { sky.sunDirection.x, 0.0f, sky.sunDirection.z });
    const Vec3 facing = ambient.evaluate(toSun, 0.0f);
    const Vec3 away = ambient.evaluate(-toSun, 0.0f);
    CHECK(facing.x / facing.z > away.x / away.z);
}

TEST_CASE("sky ambient: the composer leaves the lanes off when unused and "
          "indoors") {
    render::FrameComposerInputs in;
    in.viewProj = Mat4 { 1.0f };
    in.width = 1280;
    in.height = 720;
    in.sky = skyAt(14.0f);
    CHECK(render::composeFrameUniforms(in).resolved.skyAmbient0.w == 0.0f);
    in.skyAmbientAmount = 1.0f;
    const auto outside = render::composeFrameUniforms(in);
    CHECK(outside.resolved.skyAmbient0.w == 1.0f);
    CHECK(outside.resolved.skyAmbientY.y > 0.0f);
    in.interiorMode = true;
    CHECK(render::composeFrameUniforms(in).resolved.skyAmbient0.w == 0.0f);
}
