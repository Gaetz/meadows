#include <doctest/doctest.h>

#include <set>

#include <glm/glm.hpp>

#include "engine/render/Camera3D.hpp"
#include "engine/render/landscape/TemporalAa.hpp"

using render::Camera3D;
using render::TemporalAa;

TEST_CASE("temporal AA: the shifts cover the pixel and lean nowhere") {
    for (const f32 scale : { 1.0f, 0.67f, 0.5f }) {
        const u32 count =
            static_cast<u32>(std::ceil(8.0f / (scale * scale)));
        Vec2 sum { 0.0f };
        std::set<std::pair<f32, f32>> seen;
        for (u32 i = 0; i < count; ++i) {
            const Vec2 shift = TemporalAa::jitter(i, scale);
            CHECK(glm::max(std::abs(shift.x), std::abs(shift.y)) <= 0.5f);
            sum += shift;
            seen.insert({ shift.x, shift.y });
        }
        CHECK(seen.size() == count);
        CHECK(glm::length(sum) / static_cast<f32>(count) < 0.12f);
        CHECK(TemporalAa::jitter(count, scale) ==
              TemporalAa::jitter(0, scale));
    }
}

TEST_CASE("temporal AA: a point is found where the last camera saw it, "
          "kilometres from the origin too") {
    constexpr f32 kAspect = 1.8f;
    Camera3D before;
    before.position = { 41234.5f, 812.0f, -73210.25f };
    before.yaw = 0.7f;
    before.pitch = -0.1f;
    before.farPlane = 24000.0f;
    Camera3D now = before;
    now.position += Vec3 { 0.25f, 0.0f, -0.5f };
    now.yaw += 0.02f;
    const auto nowView = TemporalAa::viewOf(now, kAspect);
    const auto beforeView = TemporalAa::viewOf(before, kAspect);
    const Mat4 back = TemporalAa::reprojection(nowView, beforeView);
    for (const f32 distance : { 0.6f, 12.0f, 900.0f }) {
        // Taken from the eye in doubles, as the matrices are.
        const glm::dvec3 point =
            nowView.eye +
            glm::dvec3 { now.forward() * distance +
                         now.right() * (0.2f * distance) };
        const auto clipFrom = [&](const TemporalAa::View& view) {
            const glm::dvec4 clip = view.rotationProjection *
                                    glm::dvec4 { point - view.eye, 1.0 };
            return glm::dvec3 { clip } / clip.w;
        };
        const Vec4 found = back * Vec4 { Vec3 { clipFrom(nowView) }, 1.0f };
        const glm::dvec3 expected = clipFrom(beforeView);
        // A hundredth of a pixel of a 4K screen.
        CHECK(std::abs(found.x / found.w - expected.x) < 0.02 / 3840.0 * 4.0);
        CHECK(std::abs(found.y / found.w - expected.y) < 0.02 / 2160.0 * 4.0);
    }
}
