#version 460 core
#include "common.glsl"

// Half-res screen-space occlusion + one bounce of light, for the AMBIENT
// term (docs/RENDERING.md §3.4). Along a few screen directions the depth
// snapshot is walked outward; the hemisphere of each direction is cut in 32
// sectors of equal cosine weight, and a sample fills those it covers, from its
// face to its back a hand's breadth behind (a visibility bitmask: Therrien,
// Levesque, Gilet 2023). A post hides what stands behind it, not the whole
// sky above it, which a horizon cannot tell. Every sector a sample is the
// first to fill sends back its own lit colour.
//
// rgb = the bounced light (in the ambient's units), a = how much of the
// cosine-weighted hemisphere stays open. Surface shaders read it back NEXT
// frame through uScreenGiViewProj (screengi.glsl): the occlusion then scales
// the ambient alone and the bounce takes the receiver's albedo — which a
// composite over the finished image cannot do.
layout(binding = 0) uniform sampler2D uSceneDepth;
layout(binding = 2) uniform sampler2D uSceneColor;
#include "view_util.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

const vec4 kOpen = vec4(0.0, 0.0, 0.0, 1.0);
const float kPi = 3.14159265;

// The sectors between two directions of the slice, given by their share of
// the hemisphere (0..1).
uint sectorsBetween(float from, float to) {
    uint first = uint(clamp(from, 0.0, 1.0) * 32.0);
    uint last = uint(ceil(clamp(to, 0.0, 1.0) * 32.0));
    uint count = last > first ? last - first : 0u;
    return count == 0u ? 0u
                       : ((0xFFFFFFFFu >> (32u - count)) << min(first, 31u));
}

void main() {
    float depth = texture(uSceneDepth, vUv).r;
    // Sky, and grass as a RECEIVER (scene alpha below 0.5): the meadow
    // stays one flat mass, as for the contact shadows. Grass still hides
    // and lights what stands in it.
    if (depth < 1e-8 || texture(uSceneColor, vUv).a < 0.5) {
        fragColor = kOpen;
        return;
    }
    vec3 position = worldFromDepth(vUv, depth);
    vec3 toEye = uCameraPos.xyz - position;
    float dist = length(toEye);
    toEye /= dist;
    float reach = uScreenGiInfo2.z;
    float fade = 1.0 - smoothstep(reach * 0.6, reach, dist);
    if (fade <= 0.001) {
        fragColor = kOpen;
        return;
    }
    vec3 nrm = depthSurfaceNormal(
        uSceneDepth, vUv, 1.0 / vec2(textureSize(uSceneDepth, 0)), position,
        depth);
    if (dot(nrm, nrm) < 0.5) {
        fragColor = kOpen;
        return;
    }

    float radius = uScreenGiInfo.w;
    // Projected screen radius (symmetric ~60° fov: focal ~1 in uv/2).
    float uvRadius = min(radius / max(dist, 0.5) * 0.9, 0.2);
    vec2 aspect = vec2(uScreenInfo.y / uScreenInfo.x, 1.0);
    // How deep what the screen shows is taken to be: a little more far away,
    // where a pixel holds more.
    float thickness = uScreenGiInfo2.w * (1.0 + dist * 0.05);

    int slices = int(uScreenGiInfo2.x);
    int steps = int(uScreenGiInfo2.y);
    float turn = ignJitter(gl_FragCoord.xy);
    float offset = fract(turn * 7.31 + 0.37);
    vec3 bounce = vec3(0.0);
    float open = 0.0;
    for (int s = 0; s < slices; ++s) {
        float angle = (float(s) + turn) / float(slices) * kPi;
        vec2 dir = vec2(cos(angle), sin(angle)) * aspect * uvRadius;
        // The slice: the plane through the eye and that screen direction.
        vec3 along = worldFromDepth(vUv + dir * 0.05, depth) - position;
        along = normalize(along - toEye * dot(along, toEye));
        vec3 across = cross(along, toEye);
        vec3 inPlane = nrm - across * dot(nrm, across);
        float inPlaneLength = length(inPlane);
        if (inPlaneLength < 1.0e-3) {
            open += 1.0;
            continue;
        }
        inPlane /= inPlaneLength;
        // The surface's tangent in the slice: a direction's height above it
        // and its lean along it give its share of the hemisphere.
        vec3 tangent = cross(across, inPlane) *
                       (dot(cross(across, inPlane), along) < 0.0 ? -1.0 : 1.0);
        uint filled = 0u;
        for (int side = -1; side <= 1; side += 2) {
            for (int i = 0; i < steps; ++i) {
                float t = (float(i) + offset) / float(steps);
                vec2 uv = vUv + dir * (float(side) * t * t);
                if (any(lessThan(uv, vec2(0.0))) ||
                    any(greaterThan(uv, vec2(1.0)))) {
                    break;
                }
                float d = textureLod(uSceneDepth, uv, 0.0).r;
                if (d < 1e-8) {
                    continue; // sky never occludes
                }
                vec3 face = worldFromDepth(uv, d) - position;
                float away2 = dot(face, face);
                if (away2 > radius * radius) {
                    continue;
                }
                vec3 back = face - toEye * thickness;
                // Slope bias: the normals drawn from the depth are faceted.
                vec2 a = vec2(dot(face, tangent), dot(face, inPlane));
                vec2 b = vec2(dot(back, tangent), dot(back, inPlane));
                a = normalize(vec2(a.x, a.y - 0.06 * length(a)) + 1.0e-6);
                b = normalize(vec2(b.x, b.y - 0.06 * length(b)) + 1.0e-6);
                if (a.y <= 0.0 && b.y <= 0.0) {
                    continue; // the surface itself, or under it
                }
                // The end that dives under the surface leaves the half-circle
                // by the side the thing's depth leads to.
                float turnTo = a.x * b.y - a.y * b.x;
                float from = a.y > 0.0 ? a.x : (turnTo > 0.0 ? 1.0 : -1.0);
                float to = b.y > 0.0 ? b.x : (turnTo > 0.0 ? -1.0 : 1.0);
                // The cosine-weighted share of the half-circle up to a
                // direction is linear in its lean along the tangent.
                vec2 span = vec2(min(from, to), max(from, to)) * 0.5 + 0.5;
                uint covered = sectorsBetween(span.x, span.y) & ~filled;
                if (covered == 0u) {
                    continue;
                }
                filled |= covered;
                float share = float(bitCount(covered)) / 32.0;
                // Falling light keeps the edge of the radius from showing.
                float near = 1.0 - away2 / (radius * radius);
                vec3 lit = textureLod(uSceneColor, uv, 0.0).rgb;
                bounce += min(lit, vec3(8.0)) * (share * near);
            }
        }
        open += 1.0 - float(bitCount(filled)) / 32.0;
    }
    float share = 1.0 / float(slices);
    fragColor = vec4(bounce * (share * fade),
                     mix(1.0, open * share, fade));
}
