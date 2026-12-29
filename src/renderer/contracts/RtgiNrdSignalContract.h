#ifndef MECRAFT_RTGI_NRD_SIGNAL_CONTRACT_H
#define MECRAFT_RTGI_NRD_SIGNAL_CONTRACT_H

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>

namespace renderer::contracts {

inline constexpr float kRtgiNrdFp16Max = 65504.0f;
inline constexpr float kRtgiNrdEpsilon = 1.0e-6f;

/// NRD 4.17.3 checkerboard field orientation for even frames.
/// The values are the diffuse parity fields assigned by NRD's Reblur.cpp:
/// nrd::CheckerboardMode::BLACK maps to 0 and WHITE maps to 1.
enum class RtgiCheckerboardMode : uint32_t { Black = 0u, White = 1u };

/// Trace material-geometry flag bits packed into RtgiTracePushConstants::materialGeometryCounts.z.
inline constexpr uint32_t kRtgiTraceMaterialFlagReferenceSampling = 1u << 0u;
inline constexpr uint32_t kRtgiTraceMaterialFlagCheckerboardEnabled = 1u << 1u;
inline constexpr uint32_t kRtgiTraceMaterialFlagCheckerboardWhite = 1u << 2u;

/// Tests whether an enum value is one of NRD's two checkerboard orientations.
/// @param mode Checkerboard orientation to validate.
/// @return True for Black or White.
[[nodiscard]] constexpr bool rtgiCheckerboardModeValid(const RtgiCheckerboardMode mode) {
    return mode == RtgiCheckerboardMode::Black || mode == RtgiCheckerboardMode::White;
}

/// Reproduces NRD 4.17.3 Sequence::CheckerBoard for one full-resolution screen pixel.
/// NRD evaluates ((x ^ y) ^ frameIndex) & 1 in REBLUR_PrePass, REBLUR_TemporalAccumulation,
/// and REBLUR_SplitScreen.
/// @param pixel Full-resolution screen pixel coordinate in the logical NRD image.
/// @param frameIndex NRD CommonSettings::frameIndex; only its low bit affects parity.
/// @return Checkerboard field value 0 or 1.
[[nodiscard]] constexpr uint32_t rtgiCheckerboardField(const glm::uvec2& pixel, const uint32_t frameIndex) {
    return ((pixel.x ^ pixel.y) ^ frameIndex) & 1u;
}

/// Tests whether a full-resolution pixel carries valid diffuse data for the mode and frame.
/// @param pixel Full-resolution screen pixel coordinate.
/// @param frameIndex NRD CommonSettings::frameIndex.
/// @param mode Checkerboard orientation matching the first valid field.
/// @return True when the field equals the selected mode's NRD field value.
[[nodiscard]] constexpr bool rtgiCheckerboardPixelValid(const glm::uvec2& pixel, const uint32_t frameIndex,
                                                        const RtgiCheckerboardMode mode) {
    return rtgiCheckerboardField(pixel, frameIndex) == static_cast<uint32_t>(mode);
}

/// Returns the left-half packed texture width NRD addresses with pixel.x >> 1.
/// @param fullWidth Logical full-resolution image width.
/// @return Ceiling half width, matching NRD's indexing for odd extents.
[[nodiscard]] constexpr uint32_t rtgiCheckerboardPackedWidth(const uint32_t fullWidth) {
    return (fullWidth + 1u) >> 1u;
}

/// Returns the active traced width for a logical full-resolution render extent.
/// @param fullWidth Logical render width.
/// @param checkerboardEnabled True when the NRD checkerboard input contract is active.
/// @return Packed half width for checkerboard mode, otherwise the full width.
[[nodiscard]] constexpr uint32_t rtgiActiveTraceWidth(const uint32_t fullWidth, const bool checkerboardEnabled) {
    return checkerboardEnabled ? rtgiCheckerboardPackedWidth(fullWidth) : fullWidth;
}

/// Maps a packed left-half texel to the unique valid full-resolution screen pixel for this frame.
/// NRD's REBLUR_PrePass reads noisy inputs at (screenX >> 1, y) and keeps only pixels whose
/// checkerboard field equals gDiffCheckerboard. For odd full widths, the trailing pair can map to
/// fullWidth, which is outside the image; NRD treats the matching full-resolution column as invalid
/// on that frame and ignores the packed texel, so callers must skip out-of-bounds results.
/// @param packedTexel Packed left-half texel coordinate (packedX < ceil(fullWidth / 2)).
/// @param frameIndex NRD CommonSettings::frameIndex.
/// @param mode Checkerboard orientation matching NRD ReblurSettings::checkerboardMode.
/// @return Full-resolution screen pixel (screenX, y) carrying the packed sample.
[[nodiscard]] constexpr glm::uvec2 rtgiCheckerboardScreenTexel(const glm::uvec2& packedTexel, const uint32_t frameIndex,
                                                               const RtgiCheckerboardMode mode) {
    const uint32_t parity = (static_cast<uint32_t>(mode) ^ (packedTexel.y & 1u) ^ (frameIndex & 1u)) & 1u;
    return glm::uvec2((packedTexel.x << 1u) | parity, packedTexel.y);
}

/// Maps a full-resolution screen pixel to the packed left-half texel NRD reads via x >> 1.
/// @param screenTexel Full-resolution screen pixel coordinate.
/// @return Packed texture coordinate (screenX >> 1, y).
[[nodiscard]] constexpr glm::uvec2 rtgiCheckerboardPackedTexel(const glm::uvec2& screenTexel) {
    return glm::uvec2(screenTexel.x >> 1u, screenTexel.y);
}

/// Packs the RTGI trace material-geometry flags shared with rtgi_trace.comp.
/// @param referenceSamplingEnabled True for the offline Reference sample sequence.
/// @param checkerboardEnabled True when NRD checkerboard tracing is active.
/// @param mode Checkerboard orientation used when checkerboard tracing is active.
/// @return Flag word stored in RtgiTracePushConstants::materialGeometryCounts.z.
[[nodiscard]] constexpr uint32_t rtgiTraceMaterialFlags(const bool referenceSamplingEnabled,
                                                        const bool checkerboardEnabled,
                                                        const RtgiCheckerboardMode mode) {
    return (referenceSamplingEnabled ? kRtgiTraceMaterialFlagReferenceSampling : 0u) |
           (checkerboardEnabled ? kRtgiTraceMaterialFlagCheckerboardEnabled : 0u) |
           (checkerboardEnabled && mode == RtgiCheckerboardMode::White ? kRtgiTraceMaterialFlagCheckerboardWhite : 0u);
}

/// Parameters shared with NRD's REBLUR hit-distance normalization.
struct RtgiReblurHitDistanceParameters final {
    float constantScale = 3.0f;
    float viewZScale = 0.1f;
    float roughnessScale = 20.0f;
};

/// Push constants shared by the RTGI NRD signal pack shader and Vulkan validation.
/// checkerboardState is (enabled, mode field parity, active traced width, NRD frameIndex).
struct alignas(16) RtgiSignalPackPushConstants final {
    glm::mat4 inverseProjection{1.0f};
    glm::vec4 renderExtentAndInverse{1.0f};
    glm::vec4 reblurParametersAndDiffuseRoughness{3.0f, 0.1f, 20.0f, 1.0f};
    glm::vec4 preExposureAndInverse{1.0f};
    glm::uvec4 checkerboardState{0u, 0u, 1u, 0u};
};

static_assert(sizeof(RtgiSignalPackPushConstants) == 128u);

/// Removes the finite positive pre-exposure scale before radiance enters NRD history.
/// @param radiance Non-negative radiance stored in the pre-exposed scene domain.
/// @param preExposure Finite positive scale applied before HDR storage.
/// @return Scene-referred radiance, or no value for an invalid contract.
[[nodiscard]] std::optional<glm::vec3> rtgiRemovePreExposure(const glm::vec3& radiance, float preExposure);

/// Restores scene radiance to the current pre-exposed domain after NRD resolves history.
/// @param radiance Non-negative scene-referred NRD output radiance.
/// @param preExposure Finite positive scale applied by the current frame.
/// @return Pre-exposed radiance, or no value for an invalid contract.
[[nodiscard]] std::optional<glm::vec3> rtgiApplyPreExposure(const glm::vec3& radiance, float preExposure);

/// Validates the three positive scales required by NRD REBLUR normalization.
/// @param parameters Constant, view-Z, and roughness scales passed to NRD.
/// @return True when the values satisfy the fixed REBLUR input domain.
[[nodiscard]] bool rtgiReblurHitDistanceParametersValid(const RtgiReblurHitDistanceParameters& parameters);

/// Reproduces REBLUR_FrontEnd_GetNormHitDist for one diffuse sample.
/// @param hitDistance Finite non-negative first-bounce distance in world units.
/// @param viewZ Finite primary-surface view-space Z coordinate.
/// @param parameters REBLUR hit-distance normalization parameters.
/// @param roughness Linear roughness in the closed interval [0, 1].
/// @return Normalized hit distance in [NRD_EPS, 1], or no value for an invalid contract.
[[nodiscard]] std::optional<float> rtgiReblurNormalizedHitDistance(float hitDistance, float viewZ,
                                                                   const RtgiReblurHitDistanceParameters& parameters,
                                                                   float roughness);

/// Reproduces RELAX_FrontEnd_PackRadianceAndHitDist with explicit input validation.
/// @param radiance Finite non-negative linear diffuse radiance.
/// @param hitDistance Finite non-negative first-bounce distance.
/// @return FP16-bounded RGB radiance and raw hit distance, or no value for invalid input.
[[nodiscard]] std::optional<glm::vec4> rtgiPackRelaxRadianceAndHitDistance(const glm::vec3& radiance,
                                                                           float hitDistance);

/// Reproduces REBLUR_FrontEnd_PackRadianceAndNormHitDist with explicit input validation.
/// @param radiance Finite non-negative linear diffuse radiance.
/// @param normalizedHitDistance Value produced by rtgiReblurNormalizedHitDistance.
/// @return YCoCg radiance and normalized hit distance, or no value for invalid input.
[[nodiscard]] std::optional<glm::vec4> rtgiPackReblurRadianceAndNormalizedHitDistance(const glm::vec3& radiance,
                                                                                      float normalizedHitDistance);

} // namespace renderer::contracts

#endif // MECRAFT_RTGI_NRD_SIGNAL_CONTRACT_H
