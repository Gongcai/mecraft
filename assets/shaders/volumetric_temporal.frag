#version 450 core
// Volumetric fog temporal resolve. Reads velocity to reproject previous frame's
// temporally-resolved volumetric fog, applies 3x3 neighborhood clamp and
// depth-based disocclusion rejection to prevent ghosting.
// Operates on RGBA16F half-resolution data:
//   rgb = volumetric scattering
//   a   = transmittance

#include "volumetric_sampling.glsl"

layout(location = 0) in vec2 vScreenUv;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uCurrentTex;
layout(binding = 1) uniform sampler2D uHistoryTex;
layout(binding = 2) uniform sampler2D uVelocityTex;
layout(binding = 3) uniform sampler2D uDepthTex;
layout(binding = 4) uniform sampler2D uHistoryDepthTex;

layout(push_constant) uniform RhiPushConstants {
    vec4 uTemporalParams0;
    vec4 uTemporalParams1;
};

void main() {
    ivec2 texel = ivec2(gl_FragCoord.xy);
    ivec2 currentSize = textureSize(uCurrentTex, 0);
    ivec2 depthSize = textureSize(uDepthTex, 0);
    ivec2 fullResolutionTexel = volumetricMapTexelToDepth(texel, currentSize, depthSize);
    vec2 texelSize = 1.0 / max(uTemporalParams0.xy, vec2(1.0));
    vec2 textureUv = (vec2(fullResolutionTexel) + 0.5) / vec2(depthSize);

    vec4 current = texelFetch(uCurrentTex, texel, 0);

    // Reproject using the full-resolution velocity texel aligned with this fog sample.
    vec2 velocity = texelFetch(uVelocityTex, fullResolutionTexel, 0).rg;
    vec2 prevCoord = textureUv - velocity;

    // Out-of-bounds history: use current frame
    if (prevCoord.x < 0.0 || prevCoord.x > 1.0 ||
        prevCoord.y < 0.0 || prevCoord.y > 1.0) {
        FragColor = current;
        return;
    }

    // Depth disocclusion: compare linearized current depth with linearized depth at prev frame's reprojected position
    float currentDepth = texelFetch(uDepthTex, fullResolutionTexel, 0).r;
    float historyDepth = texture(uHistoryDepthTex, prevCoord).r;
    float maxFogDistance = max(uTemporalParams1.y, 1.0);
    float linCurrent = min(volumetricLinearViewDistance(currentDepth, uTemporalParams0.w,
                                                        uTemporalParams1.x), maxFogDistance);
    float linHistory = min(volumetricLinearViewDistance(historyDepth, uTemporalParams0.w,
                                                        uTemporalParams1.x), maxFogDistance);
    float relDepthDiff = abs(linCurrent - linHistory) / max(linCurrent, 0.1);
    float disocclusion = smoothstep(0.05, 0.5, relDepthDiff);

    // 3x3 neighborhood min/max clamp for RGB and Alpha to prevent ghosting
    ivec2 clampedSize = textureSize(uCurrentTex, 0) - 1;
    vec3 minColor = current.rgb;
    vec3 maxColor = current.rgb;
    float minAlpha = current.a;
    float maxAlpha = current.a;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            if (x == 0 && y == 0) continue;
            ivec2 sampleTexel = clamp(texel + ivec2(x, y), clampedSize * 0 + ivec2(0), clampedSize);
            vec4 s = texelFetch(uCurrentTex, sampleTexel, 0);
            minColor = min(minColor, s.rgb);
            maxColor = max(maxColor, s.rgb);
            minAlpha = min(minAlpha, s.a);
            maxAlpha = max(maxAlpha, s.a);
        }
    }

    // Sample and clamp history
    vec2 safeHistoryUv = clamp(prevCoord, texelSize * 0.5, 1.0 - texelSize * 0.5);
    vec4 history = texture(uHistoryTex, safeHistoryUv);
    history.rgb = clamp(history.rgb, minColor, maxColor);
    history.a = clamp(history.a, minAlpha, maxAlpha);

    // Blend weight: base weight reduced by disocclusion
    float blendWeight = uTemporalParams0.z * (1.0 - disocclusion);

    vec4 result = mix(current, history, blendWeight);
    FragColor = vec4(max(result.rgb, vec3(0.0)), result.a);
}
