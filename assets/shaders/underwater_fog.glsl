// Shared underwater atmospheric scattering for opaque geometry and water surfaces.
#ifndef MECRAFT_UNDERWATER_FOG_GLSL
#define MECRAFT_UNDERWATER_FOG_GLSL

const float UNDERWATER_FOG_REFERENCE_DISTANCE = 32.0;

// Returns scene-linear aqua scattering radiance derived from the captured sky.
// env provides the captured sky radiance used as the underwater light source.
vec3 underwaterFogScatteringColor(LightingEnvironment env) {
    vec3 skyFogBase = max(mix(env.skyHorizonAvg, env.skyZenith, 0.3), vec3(0.0));
    vec3 aquaSkyRadiance = skyFogBase * vec3(0.78, 0.96, 1.08);
    const vec3 lowLightAquaRadiance = vec3(0.015, 0.055, 0.08);
    return max(aquaSkyRadiance, lowLightAquaRadiance);
}

// Applies scalar Beer-Lambert extinction over the configured reference distance.
// color is the scene-linear input and output color, distanceToCamera is world distance,
// density is the 0..1 underwater fog setting, and env supplies captured sky radiance.
void applyUnderwaterFog(inout vec3 color, float distanceToCamera, float density, LightingEnvironment env) {
    float opticalDepth = max(density, 0.0) * max(distanceToCamera, 0.0) / UNDERWATER_FOG_REFERENCE_DISTANCE;
    float transmittance = exp(-opticalDepth);
    vec3 scatteringColor = underwaterFogScatteringColor(env);
    color = color * transmittance + scatteringColor * (1.0 - transmittance);
}

#endif
