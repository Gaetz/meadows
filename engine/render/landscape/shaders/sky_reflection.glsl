// What ordinary matter — ground, stone, wood, leaves, walls — mirrors of the
// sky and of the sun (docs/RENDERING.md §3.4). Every one of them returns four
// parts in a hundred of the light that falls square on it, and most of the
// light that grazes it: without it a rock and a leaf are paper. No cube map:
// the rough see the sky as the ambient already describes it, read along the
// mirrored ray; the wet see the dome itself. Metal has its own answer
// (metal_light.glsl). Requires common.glsl, sky.glsl and terrainlight.glsl.

// The share of its surroundings a dielectric mirrors, seen at `ndv` (Karis'
// fit of the integrated GGX lobe, for a reflectance of 0.04).
float mirroredShare(float ndv, float roughness) {
    vec4 r = roughness * vec4(-1.0, -0.0275, -0.572, 0.022) +
             vec4(1.0, 0.0425, 1.04, -0.04);
    float a = min(r.x * r.x, exp2(-9.28 * ndv)) * r.x + r.y;
    return max(0.04 * (-1.04 * a + r.z) + 1.04 * a + r.w, 0.0);
}

// The light a surface of normal `n` sends to the eye without colouring it.
// `indirect` = the ambient light it receives, everything that hides the sky
// from it counted, and `sky` = what an open spot would (surfaceSkyAmbient):
// their ratio is how much of the sky the mirrored ray can find. `sun` = how
// much of the sun reaches it.
vec3 skyReflection(vec3 worldPos, vec3 n, float roughness, vec4 tl,
                   float cloudVis, vec3 indirect, vec3 sky, float sun) {
    vec3 v = normalize(uCameraPos.xyz - worldPos);
    float ndv = clamp(dot(n, v), 0.02, 1.0);
    vec3 r = reflect(-v, n);
    const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722);
    float open = clamp(dot(indirect, kLuma) / max(dot(sky, kLuma), 1.0e-4),
                       0.0, 1.0);
    // The rougher, the more the lobe spreads around the ray.
    vec3 around = surfaceSkyAmbient(normalize(mix(r, n, roughness * roughness)),
                                    tl, cloudVis);
    if (roughness < 0.4 && uVegInfo.y < 0.5) {
        vec3 dome = skyGradient(normalize(vec3(r.x, max(r.y, 0.02), r.z)));
        // Clouds are drawn elsewhere: here they grey the sky by their cover.
        dome = mix(dome, vec3(dot(dome, kLuma)),
                   0.8 * clamp(uCloudInfo.x, 0.0, 1.0));
        around = mix(dome * tl.y, around, smoothstep(0.1, 0.4, roughness));
    }
    vec3 lit = around * (open * mirroredShare(ndv, roughness) * uReflectInfo.x);

    if (sun > 0.0) {
        vec3 l = uSunDirection.xyz;
        float ndl = clamp(dot(n, l), 0.0, 1.0);
        vec3 h = normalize(l + v);
        float ndh = clamp(dot(n, h), 0.0, 1.0);
        float a = roughness * roughness;
        float d = ndh * ndh * (a * a - 1.0) + 1.0;
        float shape = a * a / (d * d); // the lobe, times pi: so are the lights
        float hidden = 0.25 / ((ndl * (1.0 - a) + a) * (ndv * (1.0 - a) + a));
        float fresnel = 0.04 + 0.96 * pow(1.0 - clamp(dot(v, h), 0.0, 1.0), 5.0);
        // Capped: a wet stone flashes, it does not blind the bloom.
        lit += uSunColor.rgb *
               (min(shape * hidden * fresnel * ndl, 2.0) * sun * uReflectInfo.y);
    }
    return lit;
}
