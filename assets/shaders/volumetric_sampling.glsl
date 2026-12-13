#ifndef MECRAFT_VOLUMETRIC_SAMPLING_GLSL
#define MECRAFT_VOLUMETRIC_SAMPLING_GLSL

// Maps a low-resolution fog texel center to the corresponding full-resolution depth texel.
// sourceTexel is the fog-buffer coordinate, sourceSize is its extent, and depthSize is the depth extent.
// Returns a clamped depth-buffer coordinate using exact integer center mapping.
ivec2 volumetricMapTexelToDepth(ivec2 sourceTexel, ivec2 sourceSize, ivec2 depthSize) {
    ivec2 mappedTexel = ((2 * sourceTexel + 1) * depthSize) / (2 * sourceSize);
    return clamp(mappedTexel, ivec2(0), depthSize - ivec2(1));
}

// Converts hardware depth to positive view-space Z distance.
// depth is the hardware depth, nearPlane and farPlane define the projection range.
// Returns the linear view distance, or a large sentinel for sky pixels.
float volumetricLinearViewDistance(float depth, float nearPlane, float farPlane) {
    if (depth >= 0.9999) {
        return 1e6;
    }
    return (nearPlane * farPlane) /
           (depth * (nearPlane - farPlane) + farPlane);
}

// Limits linear view distance to the maximum distance covered by fog integration.
// depth, nearPlane, and farPlane define the depth sample, and maxDistance is the integration limit.
// Returns the smaller of linear view distance and the positive fog limit.
float volumetricCappedViewDistance(float depth, float nearPlane, float farPlane, float maxDistance) {
    return min(volumetricLinearViewDistance(depth, nearPlane, farPlane), max(maxDistance, 1.0));
}

// Reconstructs full-resolution fog from four neighboring fog samples with bilinear and depth weights.
// volumetricTex and depthTex are the source buffers, textureUv is the shared texel-space position,
// nearPlane and farPlane define depth linearization, and maxDistance bounds the depth comparison.
// Returns weighted scattering and transmittance without discarding all samples at depth edges.
vec4 volumetricDepthAwareUpscale(sampler2D volumetricTex, sampler2D depthTex, vec2 textureUv,
                                 float nearPlane, float farPlane, float maxDistance) {
    ivec2 volumetricSize = textureSize(volumetricTex, 0);
    ivec2 depthSize = textureSize(depthTex, 0);
    ivec2 centerDepthTexel = clamp(ivec2(textureUv * vec2(depthSize)), ivec2(0), depthSize - ivec2(1));
    float centerDistance = volumetricCappedViewDistance(
        texelFetch(depthTex, centerDepthTexel, 0).r, nearPlane, farPlane, maxDistance);

    // Blend the nearest 2x2 footprint with a bounded exponential depth similarity weight.
    vec2 sourcePosition = textureUv * vec2(volumetricSize) - 0.5;
    ivec2 baseTexel = ivec2(floor(sourcePosition));
    vec2 fraction = fract(sourcePosition);
    vec4 weightedSum = vec4(0.0);
    float weightSum = 0.0;

    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            ivec2 sampleTexel = clamp(baseTexel + ivec2(x, y), ivec2(0), volumetricSize - ivec2(1));
            ivec2 sampleDepthTexel = volumetricMapTexelToDepth(sampleTexel, volumetricSize, depthSize);
            float sampleDistance = volumetricCappedViewDistance(
                texelFetch(depthTex, sampleDepthTexel, 0).r, nearPlane, farPlane, maxDistance);
            float bilinearWeight = (x == 0 ? 1.0 - fraction.x : fraction.x) *
                                   (y == 0 ? 1.0 - fraction.y : fraction.y);
            float depthError = abs(sampleDistance - centerDistance) * 64.0 / max(centerDistance, 1.0);
            float depthWeight = exp2(-min(depthError, 16.0));
            float weight = bilinearWeight * depthWeight;
            weightedSum += texelFetch(volumetricTex, sampleTexel, 0) * weight;
            weightSum += weight;
        }
    }

    return weightedSum / max(weightSum, 1e-6);
}

#endif // MECRAFT_VOLUMETRIC_SAMPLING_GLSL
