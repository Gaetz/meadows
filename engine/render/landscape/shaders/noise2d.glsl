// 2D value noise on a lattice hash wrapped on a 256-cell torus: the
// inputs are world metres scaled and running clocks, both climbing into
// the thousands, where a float fract of (p * k) keeps a few bits and the
// field steps instead of flowing. Wrapped, every cell hashes at full
// precision and the noise tiles every 256 cells.
float hash21(vec2 p) {
    p = mod(p, 256.0);
    p = fract(p * vec2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return fract((p.x + p.y) * p.x);
}
float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 s = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash21(i), hash21(i + vec2(1, 0)), s.x),
               mix(hash21(i + vec2(0, 1)), hash21(i + vec2(1, 1)), s.x),
               s.y);
}
