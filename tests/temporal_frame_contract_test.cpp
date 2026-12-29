#include "app/AppSettings.h"
#include "renderer/contracts/SceneIdentityContract.h"
#include "renderer/contracts/TemporalFrameContract.h"
#include "renderer/contracts/TemporalReprojectionContract.h"
#include "renderer/core/RenderSettings.h"
#include "renderer/passes/TemporalUpscalePass.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

namespace {

bool requireTrue(const bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        return false;
    }
    return true;
}

bool nearFloat(const float lhs, const float rhs, const float tolerance = 1.0e-4f) {
    return std::abs(lhs - rhs) <= tolerance;
}

bool finiteVec2(const glm::vec2 value) {
    return std::isfinite(value.x) && std::isfinite(value.y);
}

RhiTextureHandle textureHandle(const uint32_t index) {
    return {index, 1u};
}

RhiTextureViewHandle textureViewHandle(const uint32_t index) {
    return {index, 1u};
}

TemporalFrameInput completeFrame() {
    TemporalFrameInput frame;
    frame.extents = makeTemporalFrameExtents({1600u, 900u}, {1280u, 720u}, {640u, 360u}, {1920u, 1080u});
    frame.jitter.pixels = {0.25f, -0.5f};
    frame.jitter.projectionOffset = {frame.jitter.pixels.x / static_cast<float>(frame.extents.renderExtent.width),
                                     -frame.jitter.pixels.y / static_cast<float>(frame.extents.renderExtent.height)};
    frame.motionVectorScale = {static_cast<float>(frame.extents.renderExtent.width),
                               static_cast<float>(frame.extents.renderExtent.height)};
    frame.frameDeltaMilliseconds = 16.0f;
    frame.preExposure = 1.0f;
    frame.previousPreExposure = 1.0f;
    frame.cameraNear = 0.1f;
    frame.cameraFar = 500.0f;
    frame.verticalFovRadians = 1.22173048f;
    frame.resetReasons = temporalResetReasonBit(TemporalResetReason::None);
    frame.textures.hdrColor = textureHandle(1u);
    frame.textures.hdrColorView = textureViewHandle(1u);
    frame.textures.depth = textureHandle(2u);
    frame.textures.depthView = textureViewHandle(2u);
    frame.textures.velocity = textureHandle(3u);
    frame.textures.velocityView = textureViewHandle(3u);
    frame.textures.exposure = textureHandle(4u);
    frame.textures.exposureView = textureViewHandle(4u);
    frame.textures.reactiveMask = textureHandle(5u);
    frame.textures.reactiveMaskView = textureViewHandle(5u);
    frame.textures.transparencyMask = textureHandle(6u);
    frame.textures.transparencyMaskView = textureViewHandle(6u);
    frame.textures.outputHdrColor = textureHandle(7u);
    frame.textures.outputHdrColorView = textureViewHandle(7u);
    return frame;
}

bool testSettingsDefaults() {
    const UpscaleSettings settings;
    return requireTrue(settings.type == TemporalUpscalerType::Native, "temporal upscaler must default to native") &&
           requireTrue(settings.quality == TemporalUpscaleQuality::Native,
                       "native upscaling must use native quality") &&
           requireTrue(!settings.dynamicResolutionEnabled, "dynamic resolution must require explicit enablement") &&
           requireTrue(!settings.debugVisualizationEnabled, "temporal debug visualization must default to disabled");
}

bool testRtgiNrdDependencyNormalization() {
    RenderSettings settings;
    settings.rtgi.enabled = true;
    settings.nrd.enabled = true;

    nlohmann::json encoded = app::serializeRenderSettings(settings);
    encoded["rtgi"]["enabled"] = false;

    RenderSettings decoded;
    std::string error;
    if (!requireTrue(app::deserializeRenderSettings(encoded, decoded, error),
                     "legacy RTGI/NRD settings must remain loadable")) {
        return false;
    }
    if (!requireTrue(!decoded.rtgi.enabled && !decoded.nrd.enabled, "loading disabled RTGI must also disable NRD")) {
        return false;
    }

    settings.rtgi.enabled = false;
    settings.nrd.enabled = true;
    if (!requireTrue(normalizeRenderSettingsDependencies(settings) && !settings.nrd.enabled,
                     "runtime settings normalization must disable NRD with RTGI")) {
        return false;
    }

    RenderSettings checkerboardSource;
    checkerboardSource.nrd.method = NrdDiffuseMethod::Reblur;
    checkerboardSource.nrd.checkerboardEnabled = true;
    RenderSettings checkerboardDecoded;
    return requireTrue(
        app::deserializeRenderSettings(app::serializeRenderSettings(checkerboardSource), checkerboardDecoded, error) &&
            checkerboardDecoded.nrd.method == NrdDiffuseMethod::Reblur &&
            checkerboardDecoded.nrd.checkerboardEnabled,
        "NRD checkerboard settings must round-trip through render settings JSON");
}

bool testTemporalReconstructionSelection() {
    return requireTrue(usesTemporalProjectionJitter(TemporalUpscalerType::Native, true),
                       "native TAA must jitter scene rasterization") &&
           requireTrue(!usesTemporalProjectionJitter(TemporalUpscalerType::Native, false),
                       "native rendering without TAA must not jitter scene rasterization") &&
           requireTrue(usesTemporalProjectionJitter(TemporalUpscalerType::Fsr31, false),
                       "FSR 3.1 must jitter scene rasterization independently of native TAA") &&
           requireTrue(usesTemporalProjectionJitter(TemporalUpscalerType::Dlss, false),
                       "DLSS must jitter scene rasterization independently of native TAA") &&
           requireTrue(usesNativeTaaResolve(TemporalUpscalerType::Native, true),
                       "native TAA must execute only in Native reconstruction mode") &&
           requireTrue(!usesNativeTaaResolve(TemporalUpscalerType::Fsr31, true),
                       "FSR 3.1 must exclude the native TAA resolve");
}

bool testNrdValidationDebugViewSelection() {
    return requireTrue(isNrdValidationView(100), "NRD validation view must consume the optional validation output") &&
           requireTrue(!isNrdValidationView(101),
                       "NRD reprojection coverage view must not consume the optional validation output");
}

bool testTemporalUpscalerInputChangeSelection() {
    const DebugSettings baseline;
    DebugSettings changed = baseline;
    changed.viewMode = 98;
    if (!requireTrue(changesTemporalUpscalerInput(baseline, changed),
                     "deferred debug views must invalidate temporal upscaler history")) {
        return false;
    }

    changed = baseline;
    changed.deferredLightDebugMode = 1;
    if (!requireTrue(changesTemporalUpscalerInput(baseline, changed),
                     "lighting debug output must invalidate temporal upscaler history")) {
        return false;
    }

    changed = baseline;
    changed.reflectionDebugMode = 1;
    if (!requireTrue(changesTemporalUpscalerInput(baseline, changed),
                     "reflection debug output must invalidate temporal upscaler history")) {
        return false;
    }

    changed = baseline;
    changed.postprocessDebugMode = 1;
    return requireTrue(!changesTemporalUpscalerInput(baseline, changed),
                       "post-upscale debug output must preserve temporal upscaler history");
}

bool testMotionVectorConvention() {
    return requireTrue(TemporalMotionVectorConvention::currentMinusPrevious,
                       "motion vectors must store current minus previous UV") &&
           requireTrue(TemporalMotionVectorConvention::normalizedTextureCoordinates,
                       "motion vectors must use normalized texture coordinates") &&
           requireTrue(TemporalMotionVectorConvention::positiveYDown,
                       "temporal SDK motion vectors must use top-left texture UV") &&
           requireTrue(TemporalMotionVectorConvention::minimumStoredValue == -2.0f &&
                           TemporalMotionVectorConvention::maximumStoredValue == 2.0f,
                       "motion-vector storage range must match RG16F resolve clamping");
}

// CPU mirror of the Rgba16Float PerObjectVelocity 4-channel contract:
// rg = current minus previous top-left texture UV velocity,
// b = previous minus current positive view-space Z motion,
// a = 1.0 when valid dynamic 2.5D motion was written, 0.0 otherwise.
struct PerObjectVelocitySample final {
    glm::vec2 textureUvVelocity{0.0f};
    float currentPositiveViewZ = 0.0f;
    float previousPositiveViewZ = 0.0f;
    float motionViewZ = 0.0f;
    float alpha = 0.0f;
};

struct GuideMotionSample final {
    glm::vec2 uvMotion{0.0f};
    float motionViewZ = 0.0f;
    bool fromPerObject = false;
};

glm::vec2 clipToTopLeftTextureUv(const glm::vec4& clip) {
    const glm::vec2 ndc = glm::vec2(clip.x, clip.y) / clip.w;
    return glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
}

PerObjectVelocitySample evaluatePerObjectVelocity(const glm::mat4& currentModelViewProj,
                                                  const glm::mat4& previousModelViewProj,
                                                  const glm::vec4& localPosition) {
    PerObjectVelocitySample sample;
    const glm::vec4 currentClip = currentModelViewProj * localPosition;
    const glm::vec4 previousClip = previousModelViewProj * localPosition;
    const bool clipFinite = std::isfinite(currentClip.x) && std::isfinite(currentClip.y) &&
                            std::isfinite(currentClip.z) && std::isfinite(currentClip.w) &&
                            std::isfinite(previousClip.x) && std::isfinite(previousClip.y) &&
                            std::isfinite(previousClip.z) && std::isfinite(previousClip.w);
    if (!clipFinite || currentClip.w <= 1.0e-5f || previousClip.w <= 1.0e-5f) {
        return sample;
    }
    const glm::vec2 currentUv = clipToTopLeftTextureUv(currentClip);
    const glm::vec2 previousUv = clipToTopLeftTextureUv(previousClip);
    if (!finiteVec2(currentUv) || !finiteVec2(previousUv)) {
        return sample;
    }
    sample.textureUvVelocity = currentUv - previousUv;
    sample.currentPositiveViewZ = currentClip.w;
    sample.previousPositiveViewZ = previousClip.w;
    sample.motionViewZ = sample.previousPositiveViewZ - sample.currentPositiveViewZ;
    sample.alpha = 1.0f;
    return sample;
}

bool sampleMotionFinite(const PerObjectVelocitySample& sample) {
    return finiteVec2(sample.textureUvVelocity) && std::isfinite(sample.currentPositiveViewZ) &&
           std::isfinite(sample.previousPositiveViewZ) && std::isfinite(sample.motionViewZ) &&
           std::isfinite(sample.alpha);
}

glm::vec2 resolveVelocity(const PerObjectVelocitySample& sample, const glm::vec2& cameraVelocity) {
    return (sampleMotionFinite(sample) && sample.alpha > 0.5f) ? sample.textureUvVelocity : cameraVelocity;
}

GuideMotionSample selectGuideMotion(const PerObjectVelocitySample& sample, const glm::vec2& cameraUvMotion,
                                    const float cameraMotionViewZ) {
    if (sampleMotionFinite(sample) && sample.alpha > 0.5f) {
        return {-sample.textureUvVelocity, sample.motionViewZ, true};
    }
    return {cameraUvMotion, cameraMotionViewZ, false};
}

// NRD stores signed negative View-Z, takes abs() in UnpackViewZ, then adds
// IN_MV.z * motionVectorScale.z to obtain the previous positive linear Z.
float nrdPreviousLinearZ(const float currentPositiveViewZ, const float motionViewZ) {
    const float storedSignedViewZ = -currentPositiveViewZ;
    const float currentLinearZ = std::abs(storedSignedViewZ);
    return currentLinearZ + motionViewZ;
}

glm::vec2 applySkyHomography(const renderer::contracts::TemporalSkyReprojectionHomography& homography,
                             const glm::vec2 clipPosition) {
    const glm::vec3 source(clipPosition, 1.0f);
    const glm::vec3 projected(glm::dot(glm::vec3(homography.row0), source),
                              glm::dot(glm::vec3(homography.row1), source),
                              glm::dot(glm::vec3(homography.row2), source));
    return glm::vec2(projected) / projected.z;
}

glm::mat4 applyProjectionJitter(glm::mat4 projection, const glm::vec2 jitterOffset) {
    for (int column = 0; column < 4; ++column) {
        projection[column][0] += jitterOffset.x * projection[column][3];
        projection[column][1] += jitterOffset.y * projection[column][3];
    }
    return projection;
}

bool testSkyVelocityReprojection() {
    const glm::mat4 projection = glm::perspective(glm::radians(70.0f), 16.0f / 9.0f, 0.1f, 500.0f);
    const glm::vec3 forward = glm::normalize(glm::vec3(0.12f, -0.04f, -1.0f));
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const glm::mat4 previousView =
        glm::lookAt(glm::vec3(-24.0f, 71.0f, 18.0f), glm::vec3(-24.0f, 71.0f, 18.0f) + forward, up);
    const glm::mat4 translatedView =
        glm::lookAt(glm::vec3(43.0f, 64.0f, -31.0f), glm::vec3(43.0f, 64.0f, -31.0f) + forward, up);
    const glm::vec2 jitterOffset(0.00031f, -0.00047f);
    const glm::mat4 translationOnly = renderer::contracts::makeTemporalSkyClipToPrevClip(
        projection, translatedView, projection, previousView, jitterOffset, true);
    const auto translationHomography = renderer::contracts::makeTemporalSkyReprojectionHomography(translationOnly);
    constexpr std::array<glm::vec2, 4u> kClipSamples{glm::vec2(-0.8f, -0.6f), glm::vec2(0.7f, -0.4f),
                                                     glm::vec2(-0.3f, 0.75f), glm::vec2(0.2f, 0.1f)};
    for (const glm::vec2 sample : kClipSamples) {
        const glm::vec2 reprojected = applySkyHomography(translationHomography, sample);
        if (!requireTrue(glm::length(reprojected - sample) < 1.0e-5f,
                         "camera translation must not produce velocity on infinite sky pixels")) {
            return false;
        }
    }

    const glm::vec3 previousForward = glm::normalize(glm::vec3(-0.16f, 0.06f, -1.0f));
    const glm::vec3 currentForward = glm::normalize(glm::vec3(0.19f, -0.03f, -1.0f));
    const glm::mat4 rotatedPreviousView =
        glm::lookAt(glm::vec3(-8.0f, 67.0f, 11.0f), glm::vec3(-8.0f, 67.0f, 11.0f) + previousForward, up);
    const glm::mat4 rotatedCurrentView =
        glm::lookAt(glm::vec3(35.0f, 59.0f, -27.0f), glm::vec3(35.0f, 59.0f, -27.0f) + currentForward, up);
    const glm::mat4 rotationReprojection = renderer::contracts::makeTemporalSkyClipToPrevClip(
        projection, rotatedCurrentView, projection, rotatedPreviousView, jitterOffset, true);
    const auto rotationHomography = renderer::contracts::makeTemporalSkyReprojectionHomography(rotationReprojection);
    const glm::vec3 worldDirection = glm::normalize(glm::vec3(0.02f, 0.01f, -1.0f));
    const glm::mat4 jitteredProjection = applyProjectionJitter(projection, jitterOffset);
    const glm::vec4 currentClip = jitteredProjection * rotatedCurrentView * glm::vec4(worldDirection, 0.0f);
    const glm::vec4 expectedPreviousClip = jitteredProjection * rotatedPreviousView * glm::vec4(worldDirection, 0.0f);
    const glm::vec2 currentNdc = glm::vec2(currentClip) / currentClip.w;
    const glm::vec2 expectedPreviousNdc = glm::vec2(expectedPreviousClip) / expectedPreviousClip.w;
    const glm::vec2 reprojectedPreviousNdc = applySkyHomography(rotationHomography, currentNdc);
    return requireTrue(glm::length(reprojectedPreviousNdc - expectedPreviousNdc) < 1.0e-5f,
                       "sky reprojection must preserve rotational camera motion and current jitter");
}

bool testTemporalExtents() {
    TemporalFrameExtents extents =
        makeTemporalFrameExtents({1920u, 1080u}, {1280u, 720u}, {640u, 360u}, {2560u, 1440u});
    if (!requireTrue(extents.isValid(), "separate resource, render, signal, and output extents must validate") ||
        !requireTrue(extents.renderRect == TemporalRect{0u, 0u, 1280u, 720u},
                     "render rect must match the active render extent") ||
        !requireTrue(extents.signalRect == TemporalRect{0u, 0u, 640u, 360u},
                     "signal rect must match the active signal extent")) {
        return false;
    }

    extents.renderRect = {64u, 32u, 1280u, 720u};
    extents.signalRect = {16u, 8u, 640u, 360u};
    if (!requireTrue(extents.isValid(), "non-zero active-rect origins inside the resource must validate")) {
        return false;
    }

    extents.renderRect = {1000u, 500u, 1280u, 720u};
    return requireTrue(!extents.isValid(), "active rectangles extending beyond the resource must be rejected");
}

bool testTemporalReset() {
    const TemporalFrameExtents previous =
        makeTemporalFrameExtents({1920u, 1080u}, {1280u, 720u}, {640u, 360u}, {2560u, 1440u});
    const TemporalResetReasons noExplicitReasons = temporalResetReasonBit(TemporalResetReason::None);

    const TemporalResetReasons firstFrame =
        evaluateTemporalResetReasons(false, previous, previous, noExplicitReasons, {});
    if (!requireTrue(requiresTemporalReset(firstFrame) &&
                         hasTemporalResetReason(firstFrame, TemporalResetReason::FirstFrame),
                     "missing previous frame must report FirstFrame")) {
        return false;
    }

    const TemporalResetReasons methodChange = evaluateTemporalResetReasons(
        false, previous, previous, temporalResetReasonBit(TemporalResetReason::Method), {});
    if (!requireTrue(hasTemporalResetReason(methodChange, TemporalResetReason::Method) &&
                         !hasTemporalResetReason(methodChange, TemporalResetReason::FirstFrame),
                     "known invalidation causes must not be relabeled as FirstFrame")) {
        return false;
    }

    const TemporalResetReasons stable = evaluateTemporalResetReasons(true, previous, previous, noExplicitReasons, {});
    if (!requireTrue(!requiresTemporalReset(stable), "stable extents without explicit causes must preserve history")) {
        return false;
    }

    TemporalFrameExtents changed = previous;
    changed.resourceExtent = {2048u, 1152u};
    TemporalResetReasons reasons = evaluateTemporalResetReasons(true, previous, changed, noExplicitReasons, {});
    if (!requireTrue(hasTemporalResetReason(reasons, TemporalResetReason::ResourceExtent),
                     "resource allocation changes must report ResourceExtent")) {
        return false;
    }

    changed = previous;
    changed.outputExtent = {3840u, 2160u};
    reasons = evaluateTemporalResetReasons(true, previous, changed, noExplicitReasons, {});
    if (!requireTrue(hasTemporalResetReason(reasons, TemporalResetReason::ResourceExtent),
                     "output allocation changes must report ResourceExtent")) {
        return false;
    }

    changed = previous;
    changed.renderExtent = {960u, 540u};
    changed.renderRect = {32u, 24u, 960u, 540u};
    reasons = evaluateTemporalResetReasons(true, previous, changed, noExplicitReasons, {});
    if (!requireTrue(hasTemporalResetReason(reasons, TemporalResetReason::ActiveRect),
                     "unaccepted render active-rect changes must report ActiveRect")) {
        return false;
    }
    reasons = evaluateTemporalResetReasons(true, previous, changed, noExplicitReasons, {true, false});
    if (!requireTrue(!requiresTemporalReset(reasons),
                     "consumers may preserve history across accepted render-rect changes")) {
        return false;
    }

    changed = previous;
    changed.signalExtent = {480u, 270u};
    changed.signalRect = {8u, 4u, 480u, 270u};
    reasons = evaluateTemporalResetReasons(true, previous, changed, noExplicitReasons, {false, true});
    if (!requireTrue(!requiresTemporalReset(reasons),
                     "consumers may preserve history across accepted signal-rect changes")) {
        return false;
    }

    const TemporalResetReasons explicitReasons = TemporalResetReason::CameraCut | TemporalResetReason::AssetRevision;
    reasons = evaluateTemporalResetReasons(true, previous, previous, explicitReasons, {true, true});
    if (!requireTrue(hasTemporalResetReason(reasons, TemporalResetReason::CameraCut) &&
                         hasTemporalResetReason(reasons, TemporalResetReason::AssetRevision),
                     "explicit reset causes must remain independently observable")) {
        return false;
    }

    TemporalResetReasons describedReasons = temporalResetReasonBit(TemporalResetReason::None);
    for (const TemporalResetReasonDescriptor& descriptor : temporalResetReasonDescriptors()) {
        if (!requireTrue(descriptor.reason != TemporalResetReason::None && descriptor.stableId != nullptr &&
                             descriptor.stableId[0] != '\0' &&
                             !hasTemporalResetReason(describedReasons, descriptor.reason),
                         "reset descriptors must contain unique non-zero reasons and stable IDs")) {
            return false;
        }
        describedReasons |= temporalResetReasonBit(descriptor.reason);
    }
    if (!requireTrue(describedReasons == ((1u << 15u) - 1u),
                     "reset descriptors must cover every declared temporal reset bit")) {
        return false;
    }

    // Owner-scoped filtering keeps scene-domain histories alive when only the
    // denoiser/upscaler signal chain changes.
    const TemporalResetReasons denoiserOnly = temporalResetReasonBit(TemporalResetReason::DenoiserMethod);
    const TemporalResetReasons upscalerInputOnly = temporalResetReasonBit(TemporalResetReason::UpscalerInput);
    const TemporalResetReasons preExposureOnly = temporalResetReasonBit(TemporalResetReason::PreExposure);
    const TemporalResetReasons assetRevisionOnly = temporalResetReasonBit(TemporalResetReason::AssetRevision);
    const TemporalResetReasons cameraCut = temporalResetReasonBit(TemporalResetReason::CameraCut);
    if (!requireTrue(ownerRequiresTemporalReset(TemporalHistoryOwner::NrdDiffuse, denoiserOnly) &&
                         !ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, denoiserOnly) &&
                         !ownerRequiresTemporalReset(TemporalHistoryOwner::Clouds, denoiserOnly) &&
                         !ownerRequiresTemporalReset(TemporalHistoryOwner::Volumetrics, denoiserOnly) &&
                         ownerRequiresTemporalReset(TemporalHistoryOwner::Upscaler, denoiserOnly),
                     "a denoiser method change must reset NRD and its temporal upscaler consumer")) {
        return false;
    }
    if (!requireTrue(!ownerRequiresTemporalReset(TemporalHistoryOwner::NrdDiffuse, upscalerInputOnly) &&
                         !ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, upscalerInputOnly) &&
                         !ownerRequiresTemporalReset(TemporalHistoryOwner::Clouds, upscalerInputOnly) &&
                         !ownerRequiresTemporalReset(TemporalHistoryOwner::Volumetrics, upscalerInputOnly) &&
                         ownerRequiresTemporalReset(TemporalHistoryOwner::Upscaler, upscalerInputOnly),
                     "an upscaler input change must only reset the temporal upscaler")) {
        return false;
    }
    if (!requireTrue(!ownerRequiresTemporalReset(TemporalHistoryOwner::NrdDiffuse, preExposureOnly) &&
                         ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, preExposureOnly) &&
                         ownerRequiresTemporalReset(TemporalHistoryOwner::Upscaler, preExposureOnly),
                     "a pre-exposure step must reset scene-domain owners but never NRD")) {
        return false;
    }
    if (!requireTrue(ownerRequiresTemporalReset(TemporalHistoryOwner::NrdDiffuse, assetRevisionOnly) &&
                         ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, assetRevisionOnly) &&
                         ownerRequiresTemporalReset(TemporalHistoryOwner::Upscaler, assetRevisionOnly),
                     "an asset edit must reset NRD and scene-domain histories")) {
        return false;
    }
    return requireTrue(ownerRequiresTemporalReset(TemporalHistoryOwner::NrdDiffuse, cameraCut) &&
                           ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, cameraCut) &&
                           ownerRequiresTemporalReset(TemporalHistoryOwner::Clouds, cameraCut),
                       "world and camera causes must reset every history owner");
}

bool testWorldEditsPreserveTemporalContinuity() {
    // Guard the scene-to-history boundary: local world revisions must not
    // become global reset events before the per-pixel rejection passes run.
    const std::string scenePath = std::string(MECRAFT_TEST_SOURCE_DIR) + "/src/renderer/core/RenderScene.cpp";
    std::ifstream sceneFile(scenePath, std::ios::binary);
    if (!requireTrue(sceneFile.is_open(), "RenderScene source must be readable")) {
        return false;
    }
    const std::string source{std::istreambuf_iterator<char>(sceneFile), std::istreambuf_iterator<char>()};
    const size_t begin = source.find("RenderScene::buildFrameContext(");
    const size_t end = source.find("RenderScene::internalRenderSize(", begin);
    if (!requireTrue(begin != std::string::npos && end != std::string::npos && end > begin,
                     "frame context construction must be available for the continuity contract")) {
        return false;
    }
    const std::string_view frameContext = std::string_view(source).substr(begin, end - begin);
    if (!requireTrue(frameContext.find("getBlockEditRevision") == std::string_view::npos &&
                         frameContext.find("getBlockContentRevision") == std::string_view::npos &&
                         frameContext.find("getActiveChunkRevision") == std::string_view::npos,
                     "block edits and chunk streaming must not drive global temporal resets")) {
        return false;
    }

    constexpr std::array<TemporalHistoryOwner, 5u> owners{
        TemporalHistoryOwner::NrdDiffuse, TemporalHistoryOwner::Clouds, TemporalHistoryOwner::Volumetrics,
        TemporalHistoryOwner::ScreenSpace, TemporalHistoryOwner::Upscaler};
    const TemporalFrameExtents extents = makeTemporalFrameExtents({1600u, 900u}, {1600u, 900u},
                                                                {800u, 450u}, {1600u, 900u});
    const TemporalResetReasons stable = evaluateTemporalResetReasons(true, extents, extents, 0u, {});
    const TemporalResetReasons reloaded = evaluateTemporalResetReasons(
        true, extents, extents, temporalResetReasonBit(TemporalResetReason::WorldReload), {});
    for (const TemporalHistoryOwner owner : owners) {
        if (!requireTrue(!ownerRequiresTemporalReset(owner, stable),
                         "continuous frames must preserve fog, cloud, denoiser, screen-space and upscaler history") ||
            !requireTrue(ownerRequiresTemporalReset(owner, reloaded),
                         "world replacement must still reset every temporal history owner")) {
            return false;
        }
    }
    return true;
}

bool testStableSceneIdentity() {
    using renderer::contracts::allocateStableSceneId;
    using renderer::contracts::kVoxelMaterialIdCapacity;
    using renderer::contracts::StableGeometryId;
    using renderer::contracts::StableGeometryIdTag;
    using renderer::contracts::StableMaterialId;
    using renderer::contracts::stableMaterialIdForVoxelLayer;
    using renderer::contracts::StableMaterialIdTag;
    using renderer::contracts::StableObjectId;
    using renderer::contracts::StableObjectIdTag;

    static_assert(!std::is_same_v<StableObjectId, StableMaterialId>);
    static_assert(!std::is_same_v<StableObjectId, StableGeometryId>);
    static_assert(!std::is_convertible_v<StableObjectId, StableMaterialId>);

    const StableObjectId invalidObject;
    const StableObjectId object{42u};
    const StableObjectId sameObject{42u};
    const StableObjectId differentObject{43u};
    const StableMaterialId material{42u};
    const StableGeometryId geometry{7u};
    const auto firstObject = allocateStableSceneId<StableObjectIdTag>();
    const auto secondObject = allocateStableSceneId<StableObjectIdTag>();
    const auto firstMaterial = allocateStableSceneId<StableMaterialIdTag>();
    const auto secondMaterial = allocateStableSceneId<StableMaterialIdTag>();
    const auto firstGeometry = allocateStableSceneId<StableGeometryIdTag>();
    const auto secondGeometry = allocateStableSceneId<StableGeometryIdTag>();
    constexpr uint32_t kAnimatedBaseLayer = 37u;
    constexpr uint32_t kAnimationFrameLayer = kAnimatedBaseLayer + 5u;
    const auto animatedMaterial = stableMaterialIdForVoxelLayer(kAnimatedBaseLayer);
    const auto lastVoxelMaterial = stableMaterialIdForVoxelLayer(kVoxelMaterialIdCapacity - 1u);
    const auto outOfRangeVoxelMaterial = stableMaterialIdForVoxelLayer(kVoxelMaterialIdCapacity);

    return requireTrue(!invalidObject.isValid(), "zero must remain the explicit invalid stable object ID") &&
           requireTrue(object.isValid() && material.isValid() && geometry.isValid(),
                       "non-zero stable scene IDs must be valid") &&
           requireTrue(object == sameObject && object != differentObject,
                       "stable IDs must compare by their preserved numeric identity") &&
           requireTrue(object.value == material.value,
                       "different ID domains may reuse numeric values without type aliasing") &&
           requireTrue(firstObject.has_value() && secondObject.has_value() && firstMaterial.has_value() &&
                           secondMaterial.has_value() && firstGeometry.has_value() && secondGeometry.has_value(),
                       "stable scene ID allocation must return valid non-zero values") &&
           requireTrue(secondObject->value == firstObject->value + 1u &&
                           secondMaterial->value == firstMaterial->value + 1u &&
                           secondGeometry->value == firstGeometry->value + 1u,
                       "stable scene IDs must increase monotonically without reuse") &&
           requireTrue(firstObject->value == firstGeometry->value &&
                           firstMaterial->value == kVoxelMaterialIdCapacity + 1u,
                       "strong identity domains must own independent allocation sequences") &&
           requireTrue(animatedMaterial.has_value() && animatedMaterial->value == kAnimatedBaseLayer + 1u &&
                           animatedMaterial->value != kAnimationFrameLayer + 1u,
                       "voxel material identity must derive from the base layer only") &&
           requireTrue(lastVoxelMaterial.has_value() && lastVoxelMaterial->value == kVoxelMaterialIdCapacity &&
                           !outOfRangeVoxelMaterial.has_value(),
                       "voxel material IDs must exactly cover the reserved layer range");
}

bool testFrameValidation() {
    TemporalFrameInput frame = completeFrame();
    if (!requireTrue(!validateTemporalFrame(frame).has_value(), "complete temporal frame must validate")) {
        return false;
    }

    frame.extents.resourceExtent = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::InvalidResourceExtent,
                     "zero resource extent must be rejected")) {
        return false;
    }

    frame = completeFrame();
    frame.extents.renderExtent = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::InvalidRenderExtent,
                     "zero render extent must be rejected")) {
        return false;
    }

    frame = completeFrame();
    frame.extents.signalRect = {1500u, 800u, 640u, 360u};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::InvalidSignalRect,
                     "signal rectangles outside the resource must be rejected")) {
        return false;
    }

    frame = completeFrame();
    frame.motionVectorScale.x = 0.0f;
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::InvalidMotionVectorScale,
                     "motion-vector scale must match the render extent")) {
        return false;
    }

    frame = completeFrame();
    frame.previousPreExposure = std::numeric_limits<float>::infinity();
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::InvalidPreExposure,
                     "current and previous pre-exposure must remain finite and positive")) {
        return false;
    }

    frame = completeFrame();
    frame.clipToPrevClip[0][0] = std::numeric_limits<float>::quiet_NaN();
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::InvalidCameraMatrices,
                     "non-finite camera matrices must be rejected")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.hdrColorView = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingHdrColorView,
                     "missing HDR color view must be rejected explicitly")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.depthView = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingDepthView,
                     "missing depth view must be rejected explicitly")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.velocityView = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingVelocityView,
                     "missing velocity view must be rejected explicitly")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.exposureView = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingExposureView,
                     "missing exposure view must be rejected explicitly")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.reactiveMask = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingReactiveMask,
                     "missing reactive mask must be rejected explicitly")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.reactiveMaskView = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingReactiveMaskView,
                     "missing reactive-mask view must be rejected explicitly")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.transparencyMaskView = {};
    if (!requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingTransparencyMaskView,
                     "missing transparency-mask view must be rejected explicitly")) {
        return false;
    }

    frame = completeFrame();
    frame.textures.outputHdrColorView = {};
    return requireTrue(validateTemporalFrame(frame) == TemporalFrameValidationError::MissingOutputHdrColorView,
                       "missing HDR output view must be rejected explicitly");
}

bool testDynamicObject25DMotion() {
    const glm::mat4 projection = glm::perspective(glm::radians(70.0f), 16.0f / 9.0f, 0.1f, 500.0f);
    if (!requireTrue(projection[2][3] == -1.0f && projection[3][3] == 0.0f,
                     "right-handed perspective projection must make clip W equal -viewPos.z")) {
        return false;
    }
    const glm::mat4 view =
        glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 viewProj = projection * view;
    const glm::vec4 localPoint(0.0f, 0.0f, 0.0f, 1.0f);

    // Pure view-Z motion toward the camera: previous depth 10 -> current 8.
    {
        const PerObjectVelocitySample sample = evaluatePerObjectVelocity(
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -8.0f)),
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -10.0f)), localPoint);
        if (!requireTrue(sample.alpha > 0.5f && nearFloat(sample.currentPositiveViewZ, 8.0f) &&
                             nearFloat(sample.previousPositiveViewZ, 10.0f) &&
                             nearFloat(sample.motionViewZ, 2.0f) &&
                             nearFloat(sample.textureUvVelocity.x, 0.0f) &&
                             nearFloat(sample.textureUvVelocity.y, 0.0f),
                         "pure Z motion toward the camera must produce positive previous-minus-current view Z")) {
            return false;
        }
        if (!requireTrue(nearFloat(nrdPreviousLinearZ(sample.currentPositiveViewZ, sample.motionViewZ), 10.0f),
                         "NRD must reconstruct the previous positive linear Z from pure Z motion")) {
            return false;
        }
        const GuideMotionSample guide = selectGuideMotion(sample, glm::vec2(0.25f, -0.1f), -1.5f);
        if (!requireTrue(guide.fromPerObject && nearFloat(guide.uvMotion.x, 0.0f) &&
                             nearFloat(guide.uvMotion.y, 0.0f) && nearFloat(guide.motionViewZ, 2.0f),
                         "guide prep must use valid per-object pure Z motion with zero XY motion")) {
            return false;
        }
        // Pure Z motion has zero XY velocity; alpha must still select the
        // per-object branch instead of a magnitude threshold on rg.
        const glm::vec2 resolvedWithCameraVarying = resolveVelocity(sample, glm::vec2(0.25f, -0.1f));
        if (!requireTrue(nearFloat(resolvedWithCameraVarying.x, 0.0f) &&
                             nearFloat(resolvedWithCameraVarying.y, 0.0f),
                         "velocity resolve must override camera motion for a pure Z dynamic object")) {
            return false;
        }
        const float oldMagnitudeHeuristic = glm::dot(sample.textureUvVelocity, sample.textureUvVelocity);
        if (!requireTrue(oldMagnitudeHeuristic <= 1.0e-10f,
                         "pure Z regression case must keep rg near zero to guard the alpha flag contract")) {
            return false;
        }
    }

    // Pure view-Z motion away from the camera: previous depth 8 -> current 10.
    {
        const PerObjectVelocitySample sample = evaluatePerObjectVelocity(
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -10.0f)),
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -8.0f)), localPoint);
        if (!requireTrue(sample.alpha > 0.5f && nearFloat(sample.motionViewZ, -2.0f) &&
                             nearFloat(nrdPreviousLinearZ(sample.currentPositiveViewZ, sample.motionViewZ), 8.0f),
                         "pure Z motion away from the camera must reconstruct the previous depth")) {
            return false;
        }
    }

    // Lateral motion: same depth, object moves along +X.
    {
        const glm::mat4 currentMvp =
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, -10.0f));
        const glm::mat4 previousMvp = viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -10.0f));
        const PerObjectVelocitySample sample =
            evaluatePerObjectVelocity(currentMvp, previousMvp, localPoint);
        const glm::vec2 currentUv = clipToTopLeftTextureUv(currentMvp * localPoint);
        const glm::vec2 previousUv = clipToTopLeftTextureUv(previousMvp * localPoint);
        if (!requireTrue(sample.alpha > 0.5f && sample.textureUvVelocity.x > 1.0e-4f &&
                             nearFloat(sample.textureUvVelocity.y, 0.0f) &&
                             nearFloat(sample.motionViewZ, 0.0f),
                         "lateral dynamic motion must populate rg velocity with zero view Z motion")) {
            return false;
        }
        const GuideMotionSample guide = selectGuideMotion(sample, glm::vec2(0.0f), 0.0f);
        const glm::vec2 previousFromGuide = currentUv + guide.uvMotion;
        if (!requireTrue(guide.fromPerObject && nearFloat(previousFromGuide.x, previousUv.x) &&
                             nearFloat(previousFromGuide.y, previousUv.y),
                         "guide previous UV must reconstruct the previous lateral screen position")) {
            return false;
        }
        const glm::vec2 resolved = resolveVelocity(sample, glm::vec2(0.3f, 0.2f));
        if (!requireTrue(nearFloat(resolved.x, sample.textureUvVelocity.x) &&
                             nearFloat(resolved.y, sample.textureUvVelocity.y),
                         "velocity resolve must select per-object lateral velocity")) {
            return false;
        }
    }

    // Combined camera + object motion.
    {
        const glm::mat4 previousCameraView =
            glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 currentCameraView =
            glm::lookAt(glm::vec3(0.25f, 0.05f, 0.5f), glm::vec3(0.25f, 0.05f, -0.5f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 previousMvp = projection * previousCameraView *
                                      glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -10.0f));
        const glm::mat4 currentMvp = projection * currentCameraView *
                                     glm::translate(glm::mat4(1.0f), glm::vec3(0.4f, 0.0f, -9.0f));
        const PerObjectVelocitySample sample =
            evaluatePerObjectVelocity(currentMvp, previousMvp, localPoint);
        const glm::vec2 currentUv = clipToTopLeftTextureUv(currentMvp * localPoint);
        const glm::vec2 previousUv = clipToTopLeftTextureUv(previousMvp * localPoint);
        if (!requireTrue(sample.alpha > 0.5f && nearFloat(sample.currentPositiveViewZ, 9.5f) &&
                             nearFloat(sample.previousPositiveViewZ, 10.0f) &&
                             nearFloat(sample.motionViewZ, 0.5f),
                         "combined camera and object motion must keep current and previous view depths exact")) {
            return false;
        }
        const GuideMotionSample guide = selectGuideMotion(sample, glm::vec2(0.0f), 0.0f);
        const glm::vec2 previousFromGuide = currentUv + guide.uvMotion;
        if (!requireTrue(guide.fromPerObject && nearFloat(previousFromGuide.x, previousUv.x) &&
                             nearFloat(previousFromGuide.y, previousUv.y) &&
                             nearFloat(nrdPreviousLinearZ(sample.currentPositiveViewZ, guide.motionViewZ), 10.0f),
                         "guide prep must combine camera and object motion into exact previous UV and view Z")) {
            return false;
        }

        // Static camera reprojection of the current world point sees depth 9.0,
        // which differs from the object's true previous depth 10.0.
        const glm::mat4 cameraOnlyPreviousMvp = projection * previousCameraView *
                                                glm::translate(glm::mat4(1.0f), glm::vec3(0.4f, 0.0f, -9.0f));
        const PerObjectVelocitySample cameraOnlySample =
            evaluatePerObjectVelocity(currentMvp, cameraOnlyPreviousMvp, localPoint);
        const float cameraMotionViewZ = cameraOnlySample.previousPositiveViewZ - cameraOnlySample.currentPositiveViewZ;
        if (!requireTrue(nearFloat(cameraOnlySample.currentPositiveViewZ, 9.5f) &&
                             nearFloat(cameraOnlySample.previousPositiveViewZ, 9.0f) &&
                             nearFloat(cameraMotionViewZ, -0.5f),
                         "static camera reprojection must ignore object motion in view Z")) {
            return false;
        }

        // alpha == 0 selects the static camera fallback.
        PerObjectVelocitySample staticSample = sample;
        staticSample.alpha = 0.0f;
        const GuideMotionSample staticGuide =
            selectGuideMotion(staticSample, glm::vec2(0.125f, -0.25f), cameraMotionViewZ);
        const glm::vec2 resolvedStatic = resolveVelocity(staticSample, glm::vec2(0.125f, -0.25f));
        if (!requireTrue(!staticGuide.fromPerObject &&
                             nearFloat(staticGuide.uvMotion.x, 0.125f) &&
                             nearFloat(staticGuide.uvMotion.y, -0.25f) &&
                             nearFloat(staticGuide.motionViewZ, cameraMotionViewZ) &&
                             nearFloat(resolvedStatic.x, 0.125f) && nearFloat(resolvedStatic.y, -0.25f),
                         "alpha 0 must fall back to camera-derived UV and view Z motion")) {
            return false;
        }
    }

    // Invalid clip-space depths and non-finite transforms must write alpha 0.
    {
        const PerObjectVelocitySample behindCurrent = evaluatePerObjectVelocity(
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 1.0f)),
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -8.0f)), localPoint);
        const PerObjectVelocitySample behindPrevious = evaluatePerObjectVelocity(
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -8.0f)),
            viewProj * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 1.0f)), localPoint);
        glm::mat4 nonFiniteMvp = viewProj;
        nonFiniteMvp[3][3] = std::numeric_limits<float>::quiet_NaN();
        const PerObjectVelocitySample nonFinite =
            evaluatePerObjectVelocity(nonFiniteMvp, viewProj, localPoint);
        if (!requireTrue(behindCurrent.alpha == 0.0f && behindPrevious.alpha == 0.0f && nonFinite.alpha == 0.0f &&
                             behindCurrent.textureUvVelocity == glm::vec2(0.0f) &&
                             behindPrevious.motionViewZ == 0.0f &&
                             finiteVec2(nonFinite.textureUvVelocity) && std::isfinite(nonFinite.motionViewZ),
                         "invalid clip W or non-finite transforms must reject cleanly with alpha 0")) {
            return false;
        }
        const GuideMotionSample fallback =
            selectGuideMotion(behindCurrent, glm::vec2(0.05f, 0.0f), 0.5f);
        if (!requireTrue(!fallback.fromPerObject && nearFloat(fallback.motionViewZ, 0.5f),
                         "invalid dynamic samples must fall back to static reprojection")) {
            return false;
        }
    }

    const std::string targetsPath =
        std::string(MECRAFT_TEST_SOURCE_DIR) + "/src/renderer/targets/DeferredRenderTargets.cpp";
    std::ifstream targetsFile(targetsPath, std::ios::binary);
    if (!requireTrue(targetsFile.is_open(), "DeferredRenderTargets source must be readable")) {
        return false;
    }
    const std::string targetsSource{std::istreambuf_iterator<char>(targetsFile),
                                    std::istreambuf_iterator<char>()};
    if (!requireTrue(targetsSource.find("DeferredTargets.PerObjectVelocity\", RhiTextureFormat::Rgba16Float") !=
                             std::string::npos &&
                         targetsSource.find("desc.texture = m_perObjectVelocityHandle;\n    desc.viewType = "
                                            "RhiTextureViewType::Texture2D;\n    desc.format = "
                                            "RhiTextureFormat::Rgba16Float;") != std::string::npos,
                     "PerObjectVelocity texture and view must use RGBA16F")) {
        return false;
    }
    return true;
}

bool testTemporalUpscaleDispatch() {
    TemporalUpscalePass pass;
    UpscaleSettings settings;
    TemporalFrameInput frame = completeFrame();
    frame.extents.outputExtent = frame.extents.renderExtent;

    const TemporalUpscaleResult nativeResult = pass.execute(settings, frame);
    if (!requireTrue(nativeResult.succeeded(), "native temporal reconstruction must accept matching extents") ||
        !requireTrue(nativeResult.outputHdrColor.index == frame.textures.hdrColor.index,
                     "native temporal reconstruction must preserve the HDR scene input") ||
        !requireTrue(nativeResult.outputHdrColorView.index == frame.textures.hdrColorView.index,
                     "native temporal reconstruction must preserve the HDR scene view") ||
        !requireTrue(nativeResult.outputExtent == frame.extents.outputExtent,
                     "native temporal reconstruction must preserve the output extent")) {
        return false;
    }

    frame.extents.outputExtent = {1920u, 1080u};
    if (!requireTrue(pass.execute(settings, frame).status == TemporalUpscaleStatus::NativeExtentMismatch,
                     "native temporal reconstruction must reject mismatched extents")) {
        return false;
    }

    frame.extents.outputExtent = frame.extents.renderExtent;
    settings.type = TemporalUpscalerType::Fsr31;
    if (!requireTrue(pass.execute(settings, frame).status == TemporalUpscaleStatus::Fsr31Unavailable,
                     "FSR 3.1 must report unavailable before SDK initialization")) {
        return false;
    }

    settings.type = TemporalUpscalerType::Dlss;
    if (!requireTrue(pass.execute(settings, frame).status == TemporalUpscaleStatus::DlssUnavailable,
                     "DLSS must report unavailable before Streamline initialization")) {
        return false;
    }

    frame.textures.exposure = {};
    settings.type = TemporalUpscalerType::Native;
    return requireTrue(pass.execute(settings, frame).status == TemporalUpscaleStatus::InvalidFrame,
                       "temporal dispatch must reject incomplete frame resources");
}

} // namespace

int main() {
    if (!testSettingsDefaults())
        return 1;
    if (!testRtgiNrdDependencyNormalization())
        return 1;
    if (!testTemporalReconstructionSelection())
        return 1;
    if (!testNrdValidationDebugViewSelection())
        return 1;
    if (!testTemporalUpscalerInputChangeSelection())
        return 1;
    if (!testMotionVectorConvention())
        return 1;
    if (!testSkyVelocityReprojection())
        return 1;
    if (!testTemporalExtents())
        return 1;
    if (!testTemporalReset())
        return 1;
    if (!testWorldEditsPreserveTemporalContinuity())
        return 1;
    if (!testStableSceneIdentity())
        return 1;
    if (!testFrameValidation())
        return 1;
    if (!testDynamicObject25DMotion())
        return 1;
    if (!testTemporalUpscaleDispatch())
        return 1;
    return 0;
}
