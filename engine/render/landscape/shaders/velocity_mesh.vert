#version 460 core
#include "compat.glsl"
#include "common.glsl"
#include "eye_clip.glsl"

// Where a mesh that moves stood last frame, for the temporal anti-aliasing
// (velocity.glsl). Drawn over the finished depth: the position must be the
// one mesh.vert gives, or the depth test drops it.

layout(location = 0) in vec3 aPos;

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;
    vec4 uMeshInfo;
    vec4 uMeshInfo2; // y: eye_clip.glsl
    mat4 uEyeModel;
};

// Last frame's model space -> its stable clip space.
MEADOWS_PUSH_CONSTANTS(VelocityPush) {
    mat4 uPreviousClip;
};

layout(location = 0) out vec4 vNow;
layout(location = 1) out vec4 vThen;

void main() {
    const vec4 posed = vec4(aPos, 1.0);
    const vec4 before = posed;
    gl_Position = uMeshInfo2.y != 0.0
                      ? eyeClip((uEyeModel * posed).xyz, uMeshInfo2.y)
                      : uViewProj * (uModel * posed);
    vNow = gl_Position;
    vThen = uPreviousClip * before;
}
