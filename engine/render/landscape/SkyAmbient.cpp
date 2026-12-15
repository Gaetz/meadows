#include "engine/render/landscape/SkyAmbient.hpp"

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

namespace render {

namespace {

const Vec3 kLuma { 0.299f, 0.587f, 0.114f };
constexpr i32 kSkySamples = 96; // over the upper hemisphere

// The dome's colour along `dir`, without the sun disc (the sun is the
// direct light's business) — KEEP IN SYNC with skyGradient (sky.glsl).
Vec3 skyGradient(const SkySystem::SkyState& sky, const Vec3& dir) {
    const Vec2 sunH { sky.sunDirection.x, sky.sunDirection.z };
    const Vec2 dirH { dir.x, dir.z };
    const f32 sunward =
        glm::dot(dirH / glm::max(glm::length(dirH), 1e-4f),
                 sunH / glm::max(glm::length(sunH), 1e-4f)) *
            0.5f +
        0.5f;
    const Vec3 horizon = glm::mix(sky.horizonFarColor, sky.horizonColor,
                                  sunward * sunward);
    const f32 horizonT =
        std::pow(1.0f - glm::clamp(dir.y, 0.0f, 1.0f), 2.5f);
    Vec3 color = glm::mix(sky.zenithColor, horizon, horizonT);
    const f32 sunAmount = glm::max(glm::dot(dir, sky.sunDirection), 0.0f);
    const f32 lowSun =
        1.0f - glm::smoothstep(0.05f, 0.35f, sky.sunDirection.y);
    color += sky.glowColor * (std::pow(sunAmount, 24.0f) * 0.30f);
    color += sky.glowColor * (std::pow(sunAmount, 5.0f) * 0.24f * lowSun);
    return color;
}

// Sample `i` of a Fibonacci spiral over the upper hemisphere.
Vec3 hemisphereDirection(i32 i) {
    constexpr f32 kGoldenAngle = 2.39996323f;
    const f32 up = (static_cast<f32>(i) + 0.5f) / kSkySamples;
    const f32 flat = std::sqrt(glm::max(1.0f - up * up, 0.0f));
    const f32 angle = kGoldenAngle * static_cast<f32>(i);
    return { flat * std::cos(angle), up, flat * std::sin(angle) };
}

// Moves a coefficient's hue toward `hue` (a colour of luminance 1),
// keeping its signed luminance: linear, so it applies per coefficient.
Vec3 tinted(const Vec3& coefficient, const Vec3& hue, f32 skyTint) {
    return glm::mix(hue * glm::dot(coefficient, kLuma), coefficient,
                    skyTint);
}

} // namespace

Vec3 SkyAmbient::evaluate(const Vec3& normal, f32 groundLit,
                          f32 slopeReturn) const {
    const Vec3 fromSky = glm::max(
        constant + x * normal.x + y * normal.y + z * normal.z, Vec3 { 0.0f });
    return fromSky +
           sunBounce * ((0.5f - 0.5f * normal.y) * groundLit + slopeReturn);
}

SkyAmbient evaluateSkyAmbient(const SkySystem::SkyState& sky,
                              const SkyAmbientParams& params) {
    const f32 cover = glm::clamp(params.cloudCoverage, 0.0f, 1.0f);
    // Seen from the ground, the underside of the cloud layer: the sky's
    // light gone grey, darker as the layer closes.
    const Vec3 cloudColor =
        (sky.ambientColor * 1.9f + sky.glowColor * 0.34f) *
        (1.0f - 0.5f * cover);

    // Radiance of the upper hemisphere, cosine-convolved: with samples
    // uniform over the sphere, the irradiance / pi of a first-order
    // expansion is mean(L) + 2 * mean(L * direction) . n. The lower half
    // of the sphere counts as black here, hence the 2 * kSkySamples.
    Vec3 sum { 0.0f };
    Vec3 sumX { 0.0f };
    Vec3 sumY { 0.0f };
    Vec3 sumZ { 0.0f };
    for (i32 i = 0; i < kSkySamples; ++i) {
        const Vec3 dir = hemisphereDirection(i);
        // A layer of gaps: the lower the ray, the more cloud it crosses.
        const f32 clouded =
            1.0f - std::pow(1.0f - cover, 1.0f / glm::max(dir.y, 0.12f));
        const Vec3 radiance =
            glm::mix(skyGradient(sky, dir), cloudColor, clouded);
        sum += radiance;
        sumX += radiance * dir.x;
        sumY += radiance * dir.y;
        sumZ += radiance * dir.z;
    }
    const f32 mean = 1.0f / (2.0f * kSkySamples);
    SkyAmbient out;
    out.constant = sum * mean;
    out.x = sumX * (2.0f * mean);
    out.y = sumY * (2.0f * mean);
    out.z = sumZ * (2.0f * mean);

    // The level an up-facing surface receives: the authored ambient's
    // luminance, raised toward the sky's own where that is brighter.
    const f32 ambientLuma = glm::dot(sky.ambientColor, kLuma);
    const f32 upLuma = glm::dot(out.constant + out.y, kLuma);
    const f32 level = glm::max(
        ambientLuma, glm::mix(ambientLuma, upLuma * params.weatherLevel,
                              glm::clamp(params.skyEnergy, 0.0f, 1.0f)));
    const f32 scale = upLuma > 1e-6f ? level / upLuma : 0.0f;
    const Vec3 hue = ambientLuma > 1e-6f ? sky.ambientColor / ambientLuma
                                         : Vec3 { 1.0f };
    const f32 skyTint = glm::clamp(params.skyTint, 0.0f, 1.0f);
    out.constant = tinted(out.constant * scale, hue, skyTint);
    out.x = tinted(out.x * scale, hue, skyTint);
    out.y = tinted(out.y * scale, hue, skyTint);
    out.z = tinted(out.z * scale, hue, skyTint);

    // The ground under the lower hemisphere returns the sky light it
    // receives: a uniform radiance L below adds L * (1 - n.y) / 2.
    const Vec3 groundSky =
        params.groundBounce * (out.constant + out.y) * 0.5f;
    out.constant += groundSky;
    out.y -= groundSky;
    // ...and the sunlight, which the receiver gates by its surroundings.
    out.sunBounce = params.groundBounce * sky.sunColor;
    out.flatGroundLit = glm::max(sky.sunDirection.y, 0.0f);
    return out;
}

} // namespace render
