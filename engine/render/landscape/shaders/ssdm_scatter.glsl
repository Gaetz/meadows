// SSDM scatter keys (docs/RENDERING.md §4.5). The includer declares
// uFlow and the two buffers:
//   depthKeys[pixel] = the nearest displaced depth landing on the pixel
//   winners[pixel]   = 1 + the priority of the source that owns it
// Both are indexed y * width + x in chain pixels; 0 = nothing landed.

// Order-preserving bits of a depth: a larger depth gives a larger key,
// negatives included (a point displaced behind the far plane).
uint ssdmDepthKey(float depth) {
    uint bits = floatBitsToUint(depth);
    return (bits & 0x80000000u) != 0u ? ~bits : (bits | 0x80000000u);
}

// Which of two sources at the same depth owns a pixel: the one a
// top-down walk of 16 px tiles would meet first — the last tile row,
// then the last tile, then the last child at every level (rows above
// columns). The quadtree resolve kept the first source it met; this
// key reproduces its choice.
uint ssdmPriority(ivec2 source) {
    uvec2 tile = uvec2(source) >> 4;
    uvec2 cell = uvec2(source) & 15u;
    uint morton = 0u;
    for (uint bit = 0u; bit < 4u; ++bit) {
        morton |= ((cell.x >> bit) & 1u) << (2u * bit);
        morton |= ((cell.y >> bit) & 1u) << (2u * bit + 1u);
    }
    return (tile.y << 20) | (tile.x << 8) | morton;
}

ivec2 ssdmSourceOf(uint priority) {
    uvec2 tile = uvec2((priority >> 8) & 0xfffu, priority >> 20);
    uint morton = priority & 0xffu;
    uvec2 cell = uvec2(0u);
    for (uint bit = 0u; bit < 4u; ++bit) {
        cell.x |= ((morton >> (2u * bit)) & 1u) << bit;
        cell.y |= ((morton >> (2u * bit + 1u)) & 1u) << bit;
    }
    return ivec2((tile << 4) | cell);
}
