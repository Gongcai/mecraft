#version 450 core

#include "rhi_screen_coordinates.glsl"
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec3 aNormal;
layout(location = 0) out vec2 vUv;
layout(location = 1) out vec3 vNormal;
// xy: current minus previous native texture UV velocity.
// z: current positive view-space depth, w: previous positive view-space depth.
layout(location = 2) out vec4 vVelocity;
layout(push_constant) uniform RhiPushConstants {
    mat4 uModelViewProj;
    mat4 uPreviousModelViewProj;
    mat4 uModel;
    vec2 uLight;
    float uHurtFlash;
    uint uObjectId;
};
void main() {
    vec4 worldPosition = uModel * vec4(aPosition, 1.0);
    vec4 currentClip = uModelViewProj * vec4(aPosition, 1.0);
    gl_Position = currentClip;
    vec4 previousClip = uPreviousModelViewProj * vec4(aPosition, 1.0);
    vec2 currentNdc = currentClip.xy / max(currentClip.w, 0.00001);
    vec2 previousNdc = previousClip.xy / max(previousClip.w, 0.00001);
    vUv = aUv;
    vNormal = normalize(mat3(uModel) * aNormal);
    vec2 currentClipUv = currentNdc * 0.5 + 0.5;
    vec2 previousClipUv = previousNdc * 0.5 + 0.5;
    vec2 currentTextureUv = rhiScreenUvToTextureUv(rhiScreenUvToClipUv(currentClipUv));
    vec2 previousTextureUv = rhiScreenUvToTextureUv(rhiScreenUvToClipUv(previousClipUv));
    // The right-handed perspective projection has clip W equal to -viewPos.z,
    // so both clip W values are the positive view-space depths (jitter only
    // touches X/Y and leaves W unchanged).
    vVelocity = vec4(currentTextureUv - previousTextureUv, currentClip.w, previousClip.w);
}
