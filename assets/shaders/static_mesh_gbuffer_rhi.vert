#version 450 core
#extension GL_ARB_shader_draw_parameters : require

#include "rhi_screen_coordinates.glsl"

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aTangent;
layout(location = 3) in vec2 aUv;

layout(location = 0) out vec2 vUv;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec3 vTangent;
layout(location = 3) out float vTangentSign;
// xy: current minus previous native texture UV velocity.
// z: current positive view-space depth, w: previous positive view-space depth.
layout(location = 4) out vec4 vVelocity;
layout(location = 5) flat out uint vObjectId;

layout(push_constant) uniform StaticMeshPushConstants {
    mat4 uModel;
    mat4 uPreviousModel;
};
layout(std140, binding = 6) uniform StaticMeshFrameParams {
    vec4 uVoxelLight;
    mat4 uViewProj;
    mat4 uPreviousViewProj;
    vec4 uCameraPosition;
    vec4 uSunDirection;
    vec4 uSunColor;
    vec4 uAmbientColor;
    vec4 uFogColor;
    vec4 uFogParams;
};

void main() {
    vec4 worldPosition = uModel * vec4(aPosition, 1.0);
    vec4 previousWorldPosition = uPreviousModel * vec4(aPosition, 1.0);
    vec4 currentClip = uViewProj * worldPosition;
    gl_Position = currentClip;
    vec4 previousClip = uPreviousViewProj * previousWorldPosition;
    vec2 currentNdc = currentClip.xy / max(currentClip.w, 0.00001);
    vec2 previousNdc = previousClip.xy / max(previousClip.w, 0.00001);
    vec2 currentClipUv = currentNdc * 0.5 + 0.5;
    vec2 previousClipUv = previousNdc * 0.5 + 0.5;

    vUv = aUv;
    mat3 modelLinear = mat3(uModel);
    vNormal = normalize(transpose(inverse(modelLinear)) * aNormal);
    vTangent = normalize(modelLinear * aTangent.xyz);
    vTangentSign = aTangent.w;
    // Clip W equals -viewPos.z under the right-handed perspective projection,
    // so it is the positive view-space depth for both frames.
    vVelocity = vec4(rhiScreenUvToTextureUv(rhiScreenUvToClipUv(currentClipUv)) -
                         rhiScreenUvToTextureUv(rhiScreenUvToClipUv(previousClipUv)),
                     currentClip.w, previousClip.w);
    vObjectId = gl_BaseInstanceARB;
}
