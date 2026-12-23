// The sun as the placed surfaces receive it (building, mesh, skinned): the
// cascades, the clouds, then the relief past the cascades. Requires
// common.glsl and stylized.glsl; the pass binds the shadow map
// (ShadowMapper::receiverBindGroup) and the cloud map.
layout(binding = 1) uniform sampler2DArrayShadow uShadowMap;
#include "shadow.glsl"
#include "clouds.glsl"

// How much of the sun reaches `worldPos`, 0..1. `cloudVis` =
// cloudShadowFactor(), `relief` = terrainLight().x.
float sunReach(vec3 worldPos, vec3 n, float cloudVis, float relief) {
    return stylizedShadow(shadowFactor(worldPos, n)) * cloudVis * relief;
}
