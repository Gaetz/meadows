#version 460 core
#define CLOUD_BAKE_PASS
#define CLOUD_WEATHER_MAP
#include "common.glsl"
#include "clouds.glsl"
#include "volumetric_media.glsl"
#include "cloud_volume.glsl"

// Once per frame: the cloud field over the area around the camera
// (uCloudMapInfo), so every shadow consumer samples a texture.
//   FBM clouds: r = the drifting 2D density.
//   Weather-map clouds: the slab seen from the sun, along cloudLightDir()
//   from the texel's point of the base plane —
//     r = the optical depth through the whole slab (the ground shadow),
//     g = the height (fraction of the slab) where the light first meets
//         cloud, 0 when it meets none.
//   The view march reads its own shadowing off g instead of marching
//   toward the sun: a point just under the lit surface is lit, whatever
//   lies deeper along the ray.
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

// The previous frame's map (uCloudMapHistory places it).
layout(binding = 2) uniform sampler2D uCloudHistory;

const int kSteps = 24;

void main() {
    vec2 planePos = uCloudMapInfo.xy + (vUv - 0.5) / uCloudMapInfo.z;
    if (uCloudWeatherInfo.x < 0.5) {
        fragColor = vec4(cloudDensityAnalytic(planePos), 0.0, 0.0, 1.0);
        return;
    }
    vec2 historyUv =
        (planePos - uCloudMapHistory.xy) * uCloudMapHistory.z + 0.5;
    bool history = uCloudMapHistory.w > 0.0 &&
                   all(greaterThan(historyUv, vec2(0.0))) &&
                   all(lessThan(historyUv, vec2(1.0)));
    // Amortized like the view march (uCloudSheetInfo.w): one texel in N
    // is integrated per frame, the others keep the previous map's value
    // (the map moves by whole texels, so the copy is exact).
    int every = int(uCloudSheetInfo.w + 0.5);
    if (every > 1 && history) {
        ivec2 px = ivec2(gl_FragCoord.xy);
        int turn = int(uTime.y);
        bool mine = every >= 4
                        ? ((px.x & 1) + ((px.y & 1) << 1)) ==
                              ((turn & 1) * 3 ^ ((turn >> 1) & 1))
                        : ((px.x + px.y + turn) & 1) == 0;
        if (!mine) {
            fragColor = texture(uCloudHistory, historyUv);
            return;
        }
    }
    float thick = cloudSlabThickness();
    vec3 lightDir = cloudLightDir();
    vec3 origin = vec3(planePos.x, uCloudInfo.y, planePos.y);
    float stepLen = thick / lightDir.y / float(kSteps);
    // The samples sit at a per-texel, per-frame offset (interleaved
    // gradient noise). At fixed heights, a cloud surface crossing a sample
    // plane changes the sum by a whole step at once, and the lighting
    // draws the surface's contour lines; dithered, the offsets average
    // into the true integral over the frames: in the view march's
    // temporal resolve, and for the optical depth right here, against
    // the previous map (the ground shadow has no resolve of its own, and
    // a cloud's thin edge would flicker on the ground).
    float frame = mod(floor(uTime.x * 60.0), 64.0);
    vec2 cell = gl_FragCoord.xy + 5.588238 * frame;
    float offset =
        fract(52.9829189 * fract(0.06711056 * cell.x + 0.00583715 * cell.y));
    float tau = 0.0;
    float front = 0.0;
    bool met = false;
    // Top down: the first cloud met is the lit surface.
    for (int i = kSteps - 1; i >= 0; --i) {
        vec3 p = origin + lightDir * ((float(i) + offset) * stepLen);
        float density = cloudDensityWeather(p, cloudWeatherCover(p.xz),
                                            thick, 0.0, stepLen);
        if (density <= 0.0) {
            continue;
        }
        if (!met) {
            met = true;
            // The lit surface lies between this sample and the clear one
            // above it: bisect, or its height comes in whole steps and
            // the lighting draws them as strata.
            float inside = float(i) + offset;
            float clear = min(inside + 1.0, float(kSteps));
            for (int k = 0; k < 4; ++k) {
                float mid = 0.5 * (inside + clear);
                vec3 mp = origin + lightDir * (mid * stepLen);
                if (cloudDensityWeather(mp, cloudWeatherCover(mp.xz), thick,
                                        0.0, stepLen) > 0.0) {
                    inside = mid;
                } else {
                    clear = mid;
                }
            }
            front = inside / float(kSteps);
        }
        tau += density * stepLen;
    }
    if (history) {
        // Same share kept when amortized: the edge of a shadow stays as
        // steady, it only follows its cloud N times more slowly.
        tau = mix(tau, texture(uCloudHistory, historyUv).r,
                  uCloudMapHistory.w);
    }
    fragColor = vec4(tau, front, 0.0, 1.0);
}
