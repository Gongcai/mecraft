#version 450 core

#include "rhi_screen_coordinates.glsl"
#include "volumetric_sampling.glsl"

layout(location = 0) in vec2 vScreenUv;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D uSceneTex;
layout(binding = 1) uniform sampler2D uVolumetricTex;
layout(binding = 2) uniform sampler2D uDepthTex;

layout(push_constant) uniform RhiPushConstants {
    vec4 uDepthParams;
    ivec4 uCompositeFlags;
};

vec4 spatialUpscaleVolumetric(vec2 uv) {
    return volumetricDepthAwareUpscale(uVolumetricTex, uDepthTex, uv, uDepthParams.x, uDepthParams.y,
                                       uDepthParams.z);
}

void main() {
    vec2 textureUv = rhiScreenUvToTextureUv(vScreenUv);
    vec3 scene = texture(uSceneTex, textureUv).rgb;

    // When volumetric fog is disabled, output transmittance=1.0 (no fog) so that
    // Bloomy Fog in postprocess doesn't misinterpret alpha=0 as "fully fogged".
    if (uCompositeFlags.w == 0) {
        FragColor = vec4(scene, 1.0);
        return;
    }

    vec4 volumetric = (uCompositeFlags.z != 0)
        ? texture(uVolumetricTex, textureUv)
        : spatialUpscaleVolumetric(textureUv);
    // Output fog transmittance in alpha for Bloomy Fog in postprocess.
    // volumetric.a = 1 - opacity = transmittance (from volumetric_fog.fs).
    FragColor = vec4(scene * volumetric.a + volumetric.rgb, volumetric.a);
}
