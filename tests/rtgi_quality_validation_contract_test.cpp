#include "renderer/contracts/RtgiQualityValidationContract.h"

#include <array>
#include <cmath>
#include <iostream>

namespace {

bool requireTrue(const bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[rtgi_quality_validation_contract_test] FAIL: " << message << '\n';
        return false;
    }
    return true;
}

renderer::contracts::RtgiLinearImage makeImage(const std::array<float, 4u>& luminance) {
    renderer::contracts::RtgiLinearImage image;
    image.width = 2u;
    image.height = 2u;
    for (const float value : luminance) {
        image.pixels.emplace_back(value, value, value);
    }
    return image;
}

renderer::contracts::RtgiLinearImage makeConstantImage(const uint32_t width, const uint32_t height,
                                                       const glm::vec3 value) {
    renderer::contracts::RtgiLinearImage image;
    image.width = width;
    image.height = height;
    image.pixels.assign(static_cast<size_t>(width) * height, value);
    return image;
}

} // namespace

int main() {
    using namespace renderer::contracts;
    const RtgiValidationRoi roi{0u, 0u, 2u, 2u};
    const RtgiLinearImage rawA = makeImage({1.0f, 2.0f, 3.0f, 4.0f});
    const RtgiLinearImage rawB = makeImage({3.0f, 4.0f, 5.0f, 6.0f});
    const RtgiLinearImage denoisedA = makeImage({1.5f, 2.5f, 3.5f, 4.5f});
    const RtgiLinearImage denoisedB = makeImage({2.0f, 3.0f, 4.0f, 5.0f});
    RtgiTemporalVarianceMetrics variance;
    if (!requireTrue(calculateRtgiTemporalVariance({&rawA, &rawB}, {&denoisedA, &denoisedB}, roi, variance) ==
                         RtgiQualityMetricError::None,
                     "matched finite frame sequences must calculate temporal variance") ||
        !requireTrue(std::abs(variance.rawVariance - 2.0) < 1.0e-12 &&
                         std::abs(variance.denoisedVariance - 0.125) < 1.0e-12 &&
                         std::abs(variance.reductionPercent - 93.75) < 1.0e-12,
                     "temporal variance must use per-pixel unbiased sequence variance")) {
        return 1;
    }

    const RtgiLinearImage reference = makeImage({2.0f, 3.0f, 4.0f, 5.0f});
    RtgiReferenceComparisonMetrics comparison;
    const bool exactComparison =
        compareRtgiLinearReference(reference, reference, roi, comparison) == RtgiQualityMetricError::None &&
        std::abs(comparison.luminanceSsim - 1.0) < 1.0e-12 &&
        std::abs(comparison.meanLuminanceRelativeBias) < 1.0e-12 &&
        std::abs(comparison.comparedMeanLuminance - 3.5) < 1.0e-6 &&
        std::abs(comparison.referenceMeanLuminance - 3.5) < 1.0e-6 &&
        std::abs(comparison.relativeErrorAnchorFloor - (0.05 * 3.5)) < 1.0e-6 &&
        comparison.relativeLuminanceErrorP50 == 0.0 && comparison.relativeLuminanceErrorP95 == 0.0 &&
        comparison.absoluteLuminanceErrorP95 == 0.0 &&
        std::abs(comparison.comparedLuminanceAtRelativeP95 - 5.0) < 1.0e-6 &&
        std::abs(comparison.referenceLuminanceAtRelativeP95 - 5.0) < 1.0e-6 &&
        comparison.denominatorFloorPixelPercent == 0.0 && comparison.relativeP95X == 1u &&
        comparison.relativeP95Y == 1u;
    if (!requireTrue(exactComparison, "an image must exactly match itself in linear reference metrics")) {
        std::cerr << "[rtgi_quality_validation_contract_test] exact metrics: ssim=" << comparison.luminanceSsim
                  << " bias=" << comparison.meanLuminanceRelativeBias
                  << " p50=" << comparison.relativeLuminanceErrorP50
                  << " p95=" << comparison.relativeLuminanceErrorP95
                  << " absolute_p95=" << comparison.absoluteLuminanceErrorP95
                  << " compared=" << comparison.comparedLuminanceAtRelativeP95
                  << " reference=" << comparison.referenceLuminanceAtRelativeP95
                  << " floor_percent=" << comparison.denominatorFloorPixelPercent
                  << " pixel=(" << comparison.relativeP95X << ',' << comparison.relativeP95Y << ")\n";
        return 1;
    }

    // Mean-anchored relative error must avoid amplifying invisible dark-pixel noise.
    // Mean is 0.75025, anchor floor is 0.05 * 0.75025 = 0.0375125, so the 0.0 and 0.001 pixels both use the floor.
    const RtgiLinearImage denominatorFloor = makeImage({0.0f, 0.001f, 1.0f, 2.0f});
    if (!requireTrue(compareRtgiLinearReference(denominatorFloor, denominatorFloor, roi, comparison) ==
                             RtgiQualityMetricError::None &&
                         comparison.denominatorFloorPixelPercent == 50.0,
                     "reference diagnostics must count pixels below the mean-anchored relative-error floor")) {
        return 1;
    }

    // Exposure-normalized 11x11 local SSIM must remain sensitive to 2x errors in dark interiors
    // where unnormalized linear LDR SSIM constants (C1/C2) previously saturated near 1.0.
    constexpr uint32_t kLocalSsimExtent = 16u;
    const RtgiValidationRoi localSsimRoi{0u, 0u, kLocalSsimExtent, kLocalSsimExtent};
    const RtgiLinearImage darkRef = makeConstantImage(kLocalSsimExtent, kLocalSsimExtent, glm::vec3(0.002f));
    const RtgiLinearImage darkDen = makeConstantImage(kLocalSsimExtent, kLocalSsimExtent, glm::vec3(0.001f));
    if (!requireTrue(compareRtgiLinearReference(darkDen, darkRef, localSsimRoi, comparison) ==
                             RtgiQualityMetricError::None &&
                         comparison.luminanceSsim < 0.90 &&
                         std::abs(comparison.meanLuminanceRelativeBias - 0.5) < 1.0e-5,
                     "exposure-normalized 11x11 local SSIM must detect 2x errors in dark scenes")) {
        return 1;
    }

    // Local 11x11 sliding-window SSIM must penalize spatial phase inversion even when global mean & variance match.
    RtgiLinearImage stripeRef = makeConstantImage(kLocalSsimExtent, kLocalSsimExtent, glm::vec3(0.2f));
    RtgiLinearImage stripeDen = makeConstantImage(kLocalSsimExtent, kLocalSsimExtent, glm::vec3(0.2f));
    for (uint32_t y = 0u; y < kLocalSsimExtent; ++y) {
        for (uint32_t x = 0u; x < kLocalSsimExtent; ++x) {
            const bool bright = ((x / 4u) + (y / 4u)) % 2u == 0u;
            stripeRef.pixels[static_cast<size_t>(y) * kLocalSsimExtent + x] = glm::vec3(bright ? 1.0f : 0.1f);
            stripeDen.pixels[static_cast<size_t>(y) * kLocalSsimExtent + x] = glm::vec3(bright ? 0.1f : 1.0f);
        }
    }
    if (!requireTrue(compareRtgiLinearReference(stripeDen, stripeRef, localSsimRoi, comparison) ==
                             RtgiQualityMetricError::None &&
                         comparison.luminanceSsim < 0.25 && comparison.meanLuminanceRelativeBias < 1.0e-6,
                     "11x11 local SSIM must penalize inverted local structure despite zero mean bias")) {
        return 1;
    }

    constexpr uint32_t kLeakageWidth = 7u;
    constexpr uint32_t kLeakageHeight = 3u;
    const RtgiValidationRoi leakageRoi{0u, 0u, kLeakageWidth, kLeakageHeight};
    RtgiLinearImage leakageReference =
        makeConstantImage(kLeakageWidth, kLeakageHeight, glm::vec3(1.0f));
    RtgiLinearImage leakageDenoised =
        makeConstantImage(kLeakageWidth, kLeakageHeight, glm::vec3(1.25f));
    const RtgiLinearImage leakageNormals =
        makeConstantImage(kLeakageWidth, kLeakageHeight, glm::vec3(0.0f, 0.0f, 1.0f));
    RtgiLinearImage leakageDepth = makeConstantImage(kLeakageWidth, kLeakageHeight, glm::vec3(1.0f));
    for (uint32_t y = 0u; y < kLeakageHeight; ++y) {
        for (uint32_t x = 3u; x < kLeakageWidth; ++x) {
            leakageDepth.pixels[static_cast<size_t>(y) * kLeakageWidth + x] = glm::vec3(2.0f);
            leakageReference.pixels[static_cast<size_t>(y) * kLeakageWidth + x] = glm::vec3(2.0f);
            leakageDenoised.pixels[static_cast<size_t>(y) * kLeakageWidth + x] = glm::vec3(1.75f);
        }
    }
    RtgiLeakageBandMetrics leakageMetrics;
    if (!requireTrue(calculateRtgiLeakageBand(leakageDenoised, leakageReference, leakageNormals, leakageDepth,
                                              leakageRoi, leakageMetrics) == RtgiQualityMetricError::None &&
                         leakageMetrics.boundaryPixelCount == 6u &&
                         leakageMetrics.boundaryNeighborhoodPixelCount == 21u &&
                         leakageMetrics.leakagePixelCount == 21u &&
                         std::abs(leakageMetrics.leakedNeighborhoodRatio - 1.0) < 1.0e-12 &&
                         leakageMetrics.bandWidthP99Pixels == 3u &&
                         leakageMetrics.maximumBandWidthPixels == 3u && leakageMetrics.maximumBandX == 6u &&
                         leakageMetrics.maximumBandY == 0u && leakageMetrics.maximumBandSeedX == 3u &&
                         leakageMetrics.maximumBandSeedY == 0u &&
                         leakageMetrics.maximumBandOppositeSeedX == 2u &&
                         leakageMetrics.maximumBandOppositeSeedY == 0u &&
                         leakageMetrics.seedReferenceLuminanceAtMaximum > 1.99 &&
                         leakageMetrics.oppositeSeedReferenceLuminanceAtMaximum < 1.01 &&
                         leakageMetrics.seedRelativeDepthDifferenceAtMaximum > 0.49 &&
                         leakageMetrics.seedNormalDotAtMaximum > 0.999 &&
                         !leakageMetrics.positiveErrorAtMaximum,
                     "leakage measurement must expand connected error from fixed depth boundaries") ||
        !requireTrue(leakageMetrics.bandWidthP99Pixels > kRtgiLeakageMaximumBandWidthPixels,
                     "a three-pixel stable leakage band must fail the fixed two-pixel p99 threshold")) {
        return 1;
    }
    for (uint32_t y = 0u; y < kLeakageHeight; ++y) {
        leakageDenoised.pixels[static_cast<size_t>(y) * kLeakageWidth] = glm::vec3(1.0f);
        leakageDenoised.pixels[static_cast<size_t>(y) * kLeakageWidth + 6u] = glm::vec3(2.0f);
    }
    if (!requireTrue(calculateRtgiLeakageBand(leakageDenoised, leakageReference, leakageNormals, leakageDepth,
                                              leakageRoi, leakageMetrics) == RtgiQualityMetricError::None &&
                         leakageMetrics.maximumBandWidthPixels == 2u && leakageMetrics.bandWidthP99Pixels == 2u,
                     "a two-pixel connected error band must measure a two-pixel p99 band width")) {
        return 1;
    }
    // Non-leaking boundary pixels must NOT expand BFS into disconnected interior errors.
    RtgiLinearImage disconnectedErrorDenoised = leakageReference;
    for (uint32_t y = 0u; y < kLeakageHeight; ++y) {
        disconnectedErrorDenoised.pixels[static_cast<size_t>(y) * kLeakageWidth + 4u] = glm::vec3(1.5f);
        disconnectedErrorDenoised.pixels[static_cast<size_t>(y) * kLeakageWidth + 5u] = glm::vec3(1.5f);
    }
    if (!requireTrue(calculateRtgiLeakageBand(disconnectedErrorDenoised, leakageReference, leakageNormals, leakageDepth,
                                              leakageRoi, leakageMetrics) == RtgiQualityMetricError::None &&
                         leakageMetrics.boundaryPixelCount == 6u && leakageMetrics.leakagePixelCount == 0u &&
                         leakageMetrics.bandWidthP99Pixels == 0u && leakageMetrics.maximumBandWidthPixels == 0u &&
                         leakageMetrics.leakedNeighborhoodRatio == 0.0,
                     "non-leaking boundary seeds must not expand BFS into disconnected interior errors")) {
        return 1;
    }
    RtgiLinearImage invalidNormals = leakageNormals;
    invalidNormals.pixels[0u] = glm::vec3(0.0f);
    if (!requireTrue(calculateRtgiLeakageBand(leakageDenoised, leakageReference, invalidNormals, leakageDepth,
                                              leakageRoi, leakageMetrics) == RtgiQualityMetricError::InvalidImage,
                     "non-unit guide normals must reject leakage measurement")) {
        return 1;
    }

    RtgiLinearImage nonFinite = reference;
    nonFinite.pixels[1].x = std::numeric_limits<float>::infinity();
    if (!requireTrue(validateRtgiLinearImage(nonFinite, roi) == RtgiQualityMetricError::NonFiniteRadiance &&
                         calculateRtgiTemporalVariance({&rawA}, {&denoisedA}, roi, variance) ==
                             RtgiQualityMetricError::InsufficientFrames,
                     "invalid radiance and incomplete sequences must reject metric evaluation")) {
        return 1;
    }

    std::cout << "[rtgi_quality_validation_contract_test] PASS\n";
    return 0;
}
