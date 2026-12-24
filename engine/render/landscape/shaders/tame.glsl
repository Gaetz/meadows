// The scale the temporal history is kept and filtered in: light squeezed under
// one. Bright samples then weigh no more than others (one glint would own its
// pixel for a second), and the negative lobes of a sharp filter cannot dig a
// black line beside a bright sky, as they do in plain light.
vec3 tame(vec3 c) {
    return c / (1.0 + max(c.r, max(c.g, c.b)));
}
vec3 untame(vec3 c) {
    return c / max(1.0 - max(c.r, max(c.g, c.b)), 1.0e-3);
}
