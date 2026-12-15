#version 460 core

// One-shot bake of the cloud WEATHER MAP (SkySystem): a tileable 2D field
// the sky layer reads instead of an FBM, so the sky holds distinct cumulus
// cells, banks and clear lanes. Every channel tiles over [0,1]² — sample
// with a repeat sampler.
//   R = where clouds form first (cellular: 1 at a cell core, 0 in the gaps),
//       spread over [0,1] so a coverage threshold fills about that share of
//       the sky
//   G = large-scale modulation of the local coverage (banks / clear lanes)
//   B = cloud type: 0 flat and low, 1 towering
//   A = the thin high layer the dome paints: fibres along the map's x axis,
//       gathered in patches
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

vec2 hash22(vec2 p) {
    p = vec2(dot(p, vec2(127.1, 311.7)), dot(p, vec2(269.5, 183.3)));
    return fract(sin(p) * 43758.5453123);
}

// Inverted Worley noise, tiling over `cells` per axis.
float tileableWorley(vec2 uv, float cells) {
    vec2 p = uv * cells;
    vec2 id = floor(p);
    vec2 f = fract(p);
    float dmin = 1e9;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 offset = vec2(x, y);
            vec2 point = hash22(mod(id + offset, cells));
            vec2 diff = offset + point - f;
            dmin = min(dmin, dot(diff, diff));
        }
    }
    return 1.0 - clamp(sqrt(dmin), 0.0, 1.0);
}

float worleyFbm(vec2 uv, float cells) {
    return tileableWorley(uv, cells) * 0.625 +
           tileableWorley(uv, cells * 2.0) * 0.25 +
           tileableWorley(uv, cells * 4.0) * 0.125;
}

// Tileable gradient noise: gradients hashed on the wrapped lattice. The
// period may differ per axis (stretched features).
float tileableGradientNoise(vec2 p, vec2 tile) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n00 = dot(hash22(mod(i, tile)) * 2.0 - 1.0, f);
    float n10 = dot(hash22(mod(i + vec2(1.0, 0.0), tile)) * 2.0 - 1.0,
                    f - vec2(1.0, 0.0));
    float n01 = dot(hash22(mod(i + vec2(0.0, 1.0), tile)) * 2.0 - 1.0,
                    f - vec2(0.0, 1.0));
    float n11 = dot(hash22(mod(i + vec2(1.0, 1.0), tile)) * 2.0 - 1.0,
                    f - vec2(1.0, 1.0));
    return mix(mix(n00, n10, u.x), mix(n01, n11, u.x), u.y) * 0.7 + 0.5;
}

float perlinFbm(vec2 uv, float freq, int octaves) {
    float amplitude = 0.5;
    float total = 0.0;
    float normalization = 0.0;
    for (int i = 0; i < octaves; ++i) {
        total += tileableGradientNoise(uv * freq, vec2(freq)) * amplitude;
        normalization += amplitude;
        amplitude *= 0.5;
        freq *= 2.0;
    }
    return total / normalization;
}

// Widens a noise that huddles around 0.5 to the whole [0,1] range.
float spread(float v, float gain) {
    return clamp((v - 0.5) * gain + 0.5, 0.0, 1.0);
}

void main() {
    // Cells: 20 across the tile, two finer octaves, broken up by a
    // gradient noise so the cores are not round discs.
    float cells = worleyFbm(vUv, 20.0);
    float breakup = perlinFbm(vUv + vec2(0.37, 0.11), 12.0, 4);
    float cover = spread(mix(cells, breakup, 0.35), 2.6);

    float banks = spread(perlinFbm(vUv + vec2(0.71, 0.53), 3.0, 3), 3.0);
    float type = spread(perlinFbm(vUv + vec2(0.19, 0.83), 2.0, 2), 3.0);
    // Fibres: a gradient noise six times finer across than along, bent
    // by a slow warp so they are not ruled lines.
    vec2 bend = vec2(0.0, perlinFbm(vUv + vec2(0.43, 0.27), 4.0, 2) - 0.5);
    vec2 q = vUv + bend * 0.06;
    float fibres = tileableGradientNoise(q * vec2(4.0, 24.0),
                                         vec2(4.0, 24.0)) * 0.55 +
                   tileableGradientNoise(q * vec2(8.0, 48.0),
                                         vec2(8.0, 48.0)) * 0.3 +
                   tileableGradientNoise(q * vec2(16.0, 96.0),
                                         vec2(16.0, 96.0)) * 0.15;
    float patches = spread(perlinFbm(vUv + vec2(0.61, 0.05), 3.0, 3), 3.5);
    float high = spread(fibres, 2.0) * smoothstep(0.15, 0.6, patches);
    fragColor = vec4(cover, banks, type, high);
}
