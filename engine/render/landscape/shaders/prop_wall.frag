#version 460 core
// The masoned cliffs where nothing of them dissolves: prop_stone.frag
// without a discard, so a tiled GPU shades only what is seen.
#define PROP_MATTER
#define PROP_STONE
#define PROP_SOLID
#include "prop_surface.glsl"
