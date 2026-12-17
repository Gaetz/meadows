#version 460 core
#include "common.glsl"

// Half-res SSDM resolve over the scatter compute's verdict (see
// ssdm_resolve_body.glsl): writes the chain-res intermediate, alpha =
// "this pixel moved" for the upsample.
layout(binding = 0) uniform sampler2D uSceneColor;
layout(binding = 1) uniform sampler2D uSceneDepth;
layout(binding = 2) uniform sampler2D uFlow;
layout(std430, binding = 3) readonly buffer SsdmDepthKeys { uint depthKeys[]; };
layout(std430, binding = 4) readonly buffer SsdmWinners { uint winners[]; };
#include "view_util.glsl"
#include "ssdm_common.glsl"
#include "ssdm_scatter.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

#define SSDM_SCATTER
#define SSDM_HALF
#include "ssdm_resolve_body.glsl"
