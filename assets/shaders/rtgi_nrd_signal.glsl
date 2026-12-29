#ifndef MECRAFT_RTGI_NRD_SIGNAL_GLSL
#define MECRAFT_RTGI_NRD_SIGNAL_GLSL

const float RTGI_NRD_FP16_MAX = 65504.0;
const float RTGI_NRD_EPSILON = 1.0e-6;

// NRD 4.17.3 checkerboard field orientations for even frames.
const uint RTGI_CHECKERBOARD_MODE_BLACK = 0u;
const uint RTGI_CHECKERBOARD_MODE_WHITE = 1u;
// Material-geometry flags packed into RtgiTracePushConstants::materialGeometryCounts.z.
const uint RTGI_TRACE_MATERIAL_FLAG_REFERENCE_SAMPLING = 1u << 0u;
const uint RTGI_TRACE_MATERIAL_FLAG_CHECKERBOARD_ENABLED = 1u << 1u;
const uint RTGI_TRACE_MATERIAL_FLAG_CHECKERBOARD_WHITE = 1u << 2u;

// Reproduces NRD 4.17.3 Sequence::CheckerBoard for one full-resolution pixel.
uint rtgiCheckerboardField(uvec2 pixel, uint frameIndex) {
    return ((pixel.x ^ pixel.y) ^ frameIndex) & 1u;
}

// Tests whether a full-resolution pixel carries valid diffuse data for this phase.
bool rtgiCheckerboardPixelValid(uvec2 pixel, uint frameIndex, uint mode) {
    return rtgiCheckerboardField(pixel, frameIndex) == mode;
}

// Returns NRD's left-half packed texture width for the logical full width.
uint rtgiCheckerboardPackedWidth(uint fullWidth) {
    return (fullWidth + 1u) >> 1u;
}

// Maps a packed left-half texel to the unique valid full-resolution screen pixel for this frame.
uvec2 rtgiCheckerboardScreenTexel(uvec2 packedTexel, uint frameIndex, uint mode) {
    uint parity = (mode ^ (packedTexel.y & 1u) ^ (frameIndex & 1u)) & 1u;
    return uvec2((packedTexel.x << 1u) | parity, packedTexel.y);
}

// Maps a full-resolution screen pixel to the packed left-half texel NRD reads via x >> 1.
uvec2 rtgiCheckerboardPackedTexel(uvec2 screenTexel) {
    return uvec2(screenTexel.x >> 1u, screenTexel.y);
}

// Tests whether every component can be represented by finite floating-point arithmetic.
bool rtgiNrdFinite(float value) {
    return !isnan(value) && !isinf(value);
}

bool rtgiNrdFinite(vec3 value) {
    return !any(isnan(value)) && !any(isinf(value));
}

bool rtgiNrdFinite(vec4 value) {
    return !any(isnan(value)) && !any(isinf(value));
}

// Converts linear RGB to the exact YCoCg transform used by NRD 4.17.
vec3 rtgiNrdLinearToYCoCg(vec3 color) {
    float luminance = dot(color, vec3(0.25, 0.5, 0.25));
    float orangeChroma = dot(color, vec3(0.5, 0.0, -0.5));
    float greenChroma = dot(color, vec3(-0.25, 0.5, -0.25));
    return vec3(luminance, orangeChroma, greenChroma);
}

// Reproduces NRD's roughness-dependent REBLUR hit-distance scale.
float rtgiReblurHitDistanceNormalization(float viewZ, vec3 hitDistanceParameters, float roughness) {
    float magicCurve = 1.0 - exp2(-200.0 * roughness * roughness);
    magicCurve *= pow(clamp(roughness, 0.0, 1.0), 0.5);
    return (hitDistanceParameters.x + abs(viewZ) * hitDistanceParameters.y) *
           mix(hitDistanceParameters.z, 1.0, magicCurve);
}

// Reproduces REBLUR_FrontEnd_GetNormHitDist for a sampled diffuse lobe.
float rtgiReblurFrontEndGetNormalizedHitDistance(float hitDistance, float viewZ,
                                                 vec3 hitDistanceParameters, float roughness) {
    float normalization =
        rtgiReblurHitDistanceNormalization(viewZ, hitDistanceParameters, roughness);
    return max(clamp(hitDistance / normalization, 0.0, 1.0), RTGI_NRD_EPSILON);
}

// Reproduces RELAX_FrontEnd_PackRadianceAndHitDist after project validation.
vec4 rtgiRelaxFrontEndPackRadianceAndHitDistance(vec3 radiance, float hitDistance) {
    return vec4(clamp(radiance, vec3(0.0), vec3(RTGI_NRD_FP16_MAX)),
                clamp(hitDistance, 0.0, RTGI_NRD_FP16_MAX));
}

// Reproduces REBLUR_FrontEnd_PackRadianceAndNormHitDist after project validation.
vec4 rtgiReblurFrontEndPackRadianceAndNormalizedHitDistance(vec3 radiance,
                                                            float normalizedHitDistance) {
    vec3 boundedRadiance = clamp(radiance, vec3(0.0), vec3(RTGI_NRD_FP16_MAX));
    return vec4(rtgiNrdLinearToYCoCg(boundedRadiance), clamp(normalizedHitDistance, 0.0, 1.0));
}

#endif // MECRAFT_RTGI_NRD_SIGNAL_GLSL
