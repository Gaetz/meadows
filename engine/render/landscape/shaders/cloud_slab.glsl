// The marched cloud slab as the view sees it (frame UBO only, no
// sampler): shared by the march (skyclouds.frag) and its upsample
// (tonemap.frag), which must agree on where the slab starts.
// Thickness scales with the WEATHER's coverage: filling skies tower
// (storm slabs), sparse skies stay shallow cumulus.
float cloudViewThickness() {
    return uCloudWeatherInfo.x > 0.5
               ? uCloudLayerInfo.w
               : uCloudVolInfo.y * mix(max(1.0 - uCloudVolShapeInfo.x, 0.15),
                                       1.0 + uCloudVolShapeInfo.x,
                                       clamp(uCloudInfo.x, 0.0, 1.0));
}

// Distances along `dir` from the camera to the slab's entry (x, 0 from
// inside) and exit (y; negative = the ray never meets it).
vec2 cloudViewSlab(vec3 dir) {
    float base = uCloudInfo.y;
    float top = base + cloudViewThickness();
    float dirY = abs(dir.y) < 1e-4 ? (dir.y < 0.0 ? -1e-4 : 1e-4) : dir.y;
    float tBase = (base - uCameraPos.y) / dirY;
    float tTop = (top - uCameraPos.y) / dirY;
    return vec2(max(min(tBase, tTop), 0.0), max(tBase, tTop));
}

// Amortized cloud work (uCloudSheetInfo.w = N): whether pixel `px` is
// computed on frame `frame` — every pixel at N = 1, a checkerboard at 2,
// one of each 2x2 block at 4 (corners 0, 3, 1, 2: opposite ones in
// turn). The others keep last frame's value.
bool cloudAmortizedTurn(ivec2 px, int frame) {
    int every = int(uCloudSheetInfo.w + 0.5);
    if (every <= 1) {
        return true;
    }
    return every >= 4 ? ((px.x & 1) + ((px.y & 1) << 1)) ==
                            ((frame & 1) * 3 ^ ((frame >> 1) & 1))
                      : ((px.x + px.y + frame) & 1) == 0;
}
