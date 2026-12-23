#version 460 core
#include "common.glsl"
#include "eye_clip.glsl"

// Textured stylized mesh: MeshVertex layout + a
// per-draw ModelUbo.

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec3 aColor;

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;      // MaterialForm.tint
    vec4 uMeshInfo;  // x = emissive
    vec4 uMeshInfo2; // x = 1: metal (mesh_surface.glsl), y: eye_clip.glsl
    mat4 uEyeModel;
};

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vWorldPos;
layout(location = 2) out vec2 vUv;
layout(location = 3) out vec3 vColor;

void main() {
    const vec4 world = uModel * vec4(aPos, 1.0);
    vNormal = mat3(uModel) * aNormal; // uniform scale assumed for the proof
    vWorldPos = world.xyz;
    vUv = aUv;
    vColor = aColor;
    gl_Position = uMeshInfo2.y != 0.0
                      ? eyeClip((uEyeModel * vec4(aPos, 1.0)).xyz, uMeshInfo2.y)
                      : uViewProj * world;
}
