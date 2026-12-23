// Bare metal (docs/RENDERING.md, "Metal"): it has no colour of its own to
// scatter, only what it mirrors, tinted. One evaluation, no extra pass and
// no cube map: the sky is the dome's own function, everything else the
// ambient the scene already has, read along the reflected ray. Requires
// common, sky, locallights, terrainlight, gi, screengi and surface_light.

float metalGgx(float ndh, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float d = ndh * ndh * (a2 - 1.0) + 1.0;
    return a2 / (3.14159265 * d * d);
}

// What stands in direction `r`: the sky where it opens, the lit ground, the
// walls and the foliage below it. The rougher the metal, the softer the
// horizon between the two.
vec3 metalSurroundings(vec3 worldPos, vec3 r, float roughness, vec4 tl) {
    vec3 ambient = interiorAmbient(surfaceSkyAmbient(r, tl, 1.0), r);
    vec3 around = screenGiAmbient(worldPos, giAmbient(worldPos, r, ambient));
    float outside = 1.0 - uVegInfo.y;
    float soft = mix(0.04, 0.6, roughness);
    float open = smoothstep(-soft, soft, r.y) * tl.y * outside;
    vec3 up = normalize(vec3(r.x, max(r.y, 0.02), r.z));
    // The clouds are drawn elsewhere: here they grey the sky by their cover,
    // and never less than a third — steel under a clear zenith reads as
    // steel, not as blue paint.
    vec3 sky = skyGradient(up);
    float grey = dot(sky, vec3(0.2126, 0.7152, 0.0722));
    float cover = clamp(uCloudInfo.x, 0.0, 1.0);
    sky = mix(sky, vec3(grey) * vec3(1.0, 1.01, 1.04),
              mix(0.35, 0.95, cover)); // hand-tuned
    return mix(around, sky, open);
}

// `colour` = the metal's reflectance facing it; `tl` = terrainLight(), its x
// the sun as the caller's surface receives it (sunReach).
vec3 metalLit(vec3 worldPos, vec3 n, vec3 colour, float roughness, vec4 tl) {
    roughness = clamp(roughness, 0.08, 1.0);
    vec3 v = normalize(uCameraPos.xyz - worldPos);
    float ndv = max(dot(n, v), 1.0e-3);
    vec3 r = reflect(-v, n);
    // Every metal whitens at grazing angles; a rough one less.
    vec3 f = colour + (vec3(1.0) - colour) * pow(1.0 - ndv, 5.0) *
                          (1.0 - roughness);
    vec3 lit = f * metalSurroundings(worldPos, r, roughness, tl);

    vec3 l = uSunDirection.xyz;
    float ndl = max(dot(n, l), 0.0);
    vec3 h = normalize(l + v);
    float visibility = 0.25 / (ndl * (1.0 - roughness) + roughness) /
                       (ndv * (1.0 - roughness) + roughness);
    // Capped: a polished facet squared to the sun is a flash, not a bomb
    // for the bloom.
    float glint = min(metalGgx(max(dot(n, h), 0.0), roughness) * visibility *
                          ndl, 6.0);
    lit += f * uSunColor.rgb * glint * tl.x;
    // Torches and fires: their light as it falls square to the reflected
    // ray, which slides along the blade as it turns.
    lit += f * localLights(worldPos, normalize(mix(r, n, roughness)));
    return lit;
}
