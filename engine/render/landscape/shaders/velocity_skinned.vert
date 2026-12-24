#version 460 core
#include "compat.glsl"
#include "common.glsl"
#include "eye_clip.glsl"

// Where a character stood last frame, for the temporal anti-aliasing
// (velocity.glsl). Drawn over the finished depth: the position must be the
// one skinned.vert gives, or the depth test drops it.

layout(location = 0) in vec3 aPos;
layout(location = 4) in vec4 aJoints;
layout(location = 5) in vec4 aWeights;

layout(std140, binding = 1) uniform ModelUbo {
    mat4 uModel;
    vec4 uTint;
    vec4 uMeshInfo;
    vec4 uMeshInfo2; // y: eye_clip.glsl
    mat4 uEyeModel;
};

layout(std430, binding = 2) readonly buffer BonePalette {
    mat4 uBones[];
};
layout(std430, binding = 3) readonly buffer PreviousPalette {
    mat4 uPreviousBones[];
};

// Last frame's model space -> its stable clip space.
MEADOWS_PUSH_CONSTANTS(VelocityPush) {
    mat4 uPreviousClip;
};

layout(location = 0) out vec4 vNow;
layout(location = 1) out vec4 vThen;

void main() {
    mat4 skin = aWeights.x * uBones[int(aJoints.x)] +
                aWeights.y * uBones[int(aJoints.y)] +
                aWeights.z * uBones[int(aJoints.z)] +
                aWeights.w * uBones[int(aJoints.w)];
    mat4 skinBefore = aWeights.x * uPreviousBones[int(aJoints.x)] +
                      aWeights.y * uPreviousBones[int(aJoints.y)] +
                      aWeights.z * uPreviousBones[int(aJoints.z)] +
                      aWeights.w * uPreviousBones[int(aJoints.w)];
    const vec4 posed = skin * vec4(aPos, 1.0);
    const vec4 before = skinBefore * vec4(aPos, 1.0);
    gl_Position = uMeshInfo2.y != 0.0
                      ? eyeClip((uEyeModel * posed).xyz, uMeshInfo2.y)
                      : uViewProj * (uModel * posed);
    vNow = gl_Position;
    vThen = uPreviousClip * before;
}
