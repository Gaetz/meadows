#version 460 core
#include "common.glsl"

// A generated building (engine/building): the MeshVertex layout, its uv
// carrying the surface's two material layers and its colour the baked
// channels (building.frag).

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec3 aColor;

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;
    vec4 uMeshInfo;
};

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vWorldPos;
// The building's own frame: the materials are projected from it, so
// they stay put on the walls wherever the building stands.
layout(location = 2) out vec3 vLocalPos;
layout(location = 3) out vec3 vLocalNormal;
layout(location = 4) flat out vec2 vLayers;
layout(location = 5) out vec3 vChannels;

void main() {
    const vec4 world = uModel * vec4(aPos, 1.0);
    vNormal = mat3(uModel) * aNormal;
    vWorldPos = world.xyz;
    vLocalPos = aPos;
    vLocalNormal = aNormal;
    vLayers = aUv;
    vChannels = aColor;
    gl_Position = uViewProj * world;
}
