#version 460 core
#include "common.glsl"

// Half-res screen-space occlusion + one bounce of light, for the AMBIENT
// term (docs/RENDERING.md §3.4). Along a few screen directions around
// each pixel the depth snapshot is walked outward; a sample that rises
// above the horizon found so far hides that much more of the hemisphere,
// and sends its own lit colour from there. rgb = the bounced light (in
// the ambient's units), a = how much of the cosine-weighted hemisphere
// stays open. Surface shaders read it back NEXT frame through
// uScreenGiViewProj (screengi.glsl): the occlusion then scales the ambient
// alone and the bounce takes the receiver's albedo — which a composite
// over the finished image cannot do.
layout(binding = 0) uniform sampler2D uSceneDepth;
layout(binding = 2) uniform sampler2D uSceneColor;
#include "view_util.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

const vec4 kOpen = vec4(0.0, 0.0, 0.0, 1.0);

// The neighbour of `position` one texel along `step`, on the side whose
// depth is closest: at a silhouette the far side belongs to another
// surface and would tilt the normal. Returns the edge vector, oriented
// along +step.
vec3 nearEdge(vec3 position, float depth, vec2 step) {
    float ahead = textureLod(uSceneDepth, vUv + step, 0.0).r;
    float behind = textureLod(uSceneDepth, vUv - step, 0.0).r;
    return abs(ahead - depth) <= abs(behind - depth)
               ? worldFromDepth(vUv + step, ahead) - position
               : position - worldFromDepth(vUv - step, behind);
}

// Geometric normal from the depth snapshot, facing the camera; zero
// when the neighbourhood is degenerate.
vec3 surfaceNormal(vec3 position, float depth) {
    vec2 texel = 1.0 / vec2(textureSize(uSceneDepth, 0));
    vec3 n = cross(nearEdge(position, depth, vec2(texel.x, 0.0)),
                   nearEdge(position, depth, vec2(0.0, texel.y)));
    float len2 = dot(n, n);
    if (!(len2 > 1.0e-16)) {
        return vec3(0.0);
    }
    n *= inversesqrt(len2);
    return dot(n, uCameraPos.xyz - position) < 0.0 ? -n : n;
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
    float dist = distance(position, uCameraPos.xyz);
    float reach = uScreenGiInfo2.z;
    float fade = 1.0 - smoothstep(reach * 0.6, reach, dist);
    if (fade <= 0.001) {
        fragColor = kOpen;
        return;
    }
    vec3 nrm = surfaceNormal(position, depth);
    if (dot(nrm, nrm) < 0.5) {
        fragColor = kOpen;
        return;
    }

    float radius = uScreenGiInfo.w;
    // Projected screen radius (symmetric ~60° fov: focal ~1 in uv/2).
    float uvRadius = min(radius / max(dist, 0.5) * 0.9, 0.2);
    vec2 aspect = vec2(uScreenInfo.y / uScreenInfo.x, 1.0);

    int slices = int(uScreenGiInfo2.x);
    int steps = int(uScreenGiInfo2.y);
    float turn = ignJitter(gl_FragCoord.xy);
    float offset = fract(turn * 7.31 + 0.37);
    vec3 bounce = vec3(0.0);
    float hidden = 0.0;
    for (int s = 0; s < slices; ++s) {
        float angle = (float(s) + turn) / float(slices) * 3.14159265;
        vec2 dir = vec2(cos(angle), sin(angle)) * aspect * uvRadius;
        for (int side = -1; side <= 1; side += 2) {
            // sin² of the horizon's elevation over the tangent plane:
            // the share of the cosine-weighted half-slice it hides.
            float horizon = 0.0;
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
                vec3 toSample = worldFromDepth(uv, d) - position;
                float len2 = dot(toSample, toSample);
                // Slope bias: the derivative normals are faceted.
                float rise = dot(toSample, nrm) *
                                 inversesqrt(max(len2, 1.0e-4)) -
                             0.08;
                if (rise <= 0.0) {
                    continue;
                }
                float raised = rise * rise *
                               clamp(1.0 - len2 / (radius * radius), 0.0, 1.0);
                if (raised <= horizon) {
                    continue;
                }
                vec3 lit = textureLod(uSceneColor, uv, 0.0).rgb;
                bounce += min(lit, vec3(8.0)) * (raised - horizon);
                horizon = raised;
            }
            hidden += horizon;
        }
    }
    float share = 1.0 / float(2 * slices);
    fragColor = vec4(bounce * (share * fade),
                     1.0 - clamp(hidden * share, 0.0, 1.0) * fade);
}
