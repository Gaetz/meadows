// SSDM scatter, the compute between the flow and the resolve: every
// moved source pixel visits the pixels it lands on (the resolve's own
// landing test) — first to raise their nearest depth
// (SSDM_SCATTER_DEPTH), then, where it holds that depth, to claim them
// (SSDM_SCATTER_PICK). One thread per chain pixel.

void main() {
    ivec2 source = ivec2(gl_GlobalInvocationID.xy);
    ivec2 res = textureSize(uFlow, 0);
    if (source.x >= res.x || source.y >= res.y) {
        return;
    }
#ifdef SSDM_SCATTER_CLEAR
    int index = source.y * res.x + source.x;
    depthKeys[index] = 0u;
    winners[index] = 0u;
#else
    vec4 flow = texelFetch(uFlow, source, 0);
    if (flow.a <= 0.5) {
        return; // unmoved: it only ever covers itself (the resolve)
    }
    vec2 landed = vec2(source) + 0.5 + flow.rg * vec2(res);
    ivec2 base = ivec2(floor(landed));
    uint key = ssdmDepthKey(flow.b);
#ifdef SSDM_SCATTER_PICK
    uint claim = ssdmPriority(source) + 1u;
#endif
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            ivec2 pixel = base + ivec2(dx, dy);
            if (pixel.x < 0 || pixel.y < 0 || pixel.x >= res.x ||
                pixel.y >= res.y) {
                continue;
            }
            vec2 centre = vec2(pixel) + 0.5;
            if (max(abs(landed.x - centre.x), abs(landed.y - centre.y)) >
                kSsdmLandPx) {
                continue;
            }
            int index = pixel.y * res.x + pixel.x;
#ifdef SSDM_SCATTER_PICK
            if (depthKeys[index] == key) {
                atomicMax(winners[index], claim);
            }
#else
            atomicMax(depthKeys[index], key);
#endif
        }
    }
#endif
}
