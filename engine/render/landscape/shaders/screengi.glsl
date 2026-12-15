// Last frame's screen-space occlusion and bounce (screengi.frag), read
// back by the surface shaders (requires common.glsl). uScreenGiInfo.x = 0
// keeps the ambient untouched, byte-identical.

layout(binding = 14) uniform sampler2D uScreenGi;
#include "screengi_apply.glsl"
