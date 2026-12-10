#include "RtgiQualityValidationContract.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <limits>

namespace renderer::contracts {
namespace {

constexpr double kLuminanceRed = 0.2126;
constexpr double kLuminanceGreen = 0.7152;
constexpr double kLuminanceBlue = 0.0722;
constexpr double kSsimLuminanceStability = 0.01 * 0.01;
constexpr double kSsimContrastStability = 0.03 * 0.03;
constexpr double kLeakageVisibleContrastFloor = 1.0e-4;
constexpr uint32_t kSsimKernelSize = kRtgiSsimWindowRadius * 2u + 1u;

struct LuminanceErrorSample final {
    double relative = 0.0;
    double absolute = 0.0;
    double compared = 0.0;
    double reference = 0.0;
    uint32_t x = 0u;
    uint32_t y = 0u;
};

[[nodiscard]] std::array<double, kSsimKernelSize> buildGaussianKernel1D() {
    std::array<double, kSsimKernelSize> kernel{};
    const double invTwoSigmaSq = 1.0 / (2.0 * kRtgiSsimGaussianSigma * kRtgiSsimGaussianSigma);
    double sum = 0.0;
    for (uint32_t index = 0u; index < kSsimKernelSize; ++index) {
        const double offset = static_cast<double>(index) - static_cast<double>(kRtgiSsimWindowRadius);
        kernel[index] = std::exp(-(offset * offset) * invTwoSigmaSq);
        sum += kernel[index];
    }
    for (double& weight : kernel) {
        weight /= sum;
    }
    return kernel;
}

/// Applies separable 1D horizontal then vertical Gaussian filtering in double precision.
/// Uses exact valid interior windows when both dimensions are at least 11x11, and
/// boundary-renormalized truncated windows for smaller synthetic ROIs.
void gaussianBlur2D(const std::vector<double>& input, const uint32_t width, const uint32_t height,
                    const std::array<double, kSsimKernelSize>& kernel, const bool validInteriorOnly,
                    std::vector<double>& scratch, std::vector<double>& output) {
    const int32_t radius = static_cast<int32_t>(kRtgiSsimWindowRadius);
    const int32_t w = static_cast<int32_t>(width);
    const int32_t h = static_cast<int32_t>(height);
    scratch.assign(static_cast<size_t>(width) * height, 0.0);
    output.assign(static_cast<size_t>(width) * height, 0.0);

    const int32_t xBegin = validInteriorOnly ? radius : 0;
    const int32_t xEnd = validInteriorOnly ? (w - radius) : w;
    for (int32_t y = 0; y < h; ++y) {
        const size_t rowOffset = static_cast<size_t>(y) * width;
        for (int32_t x = xBegin; x < xEnd; ++x) {
            double accum = 0.0;
            double weightSum = 0.0;
            const int32_t kMin = std::max(-radius, -x);
            const int32_t kMax = std::min(radius, w - 1 - x);
            for (int32_t k = kMin; k <= kMax; ++k) {
                const double weight = kernel[static_cast<size_t>(k + radius)];
                accum += input[rowOffset + static_cast<size_t>(x + k)] * weight;
                weightSum += weight;
            }
            scratch[rowOffset + static_cast<size_t>(x)] = accum / weightSum;
        }
    }

    const int32_t yBegin = validInteriorOnly ? radius : 0;
    const int32_t yEnd = validInteriorOnly ? (h - radius) : h;
    for (int32_t y = yBegin; y < yEnd; ++y) {
        const int32_t kMin = std::max(-radius, -y);
        const int32_t kMax = std::min(radius, h - 1 - y);
        double weightSum = 0.0;
        for (int32_t k = kMin; k <= kMax; ++k) {
            weightSum += kernel[static_cast<size_t>(k + radius)];
        }
        const double invWeightSum = 1.0 / weightSum;
        const size_t outRow = static_cast<size_t>(y) * width;
        for (int32_t x = xBegin; x < xEnd; ++x) {
            double accum = 0.0;
            for (int32_t k = kMin; k <= kMax; ++k) {
                const double weight = kernel[static_cast<size_t>(k + radius)];
                accum += scratch[static_cast<size_t>(y + k) * width + static_cast<size_t>(x)] * weight;
            }
            output[outRow + static_cast<size_t>(x)] = accum * invWeightSum;
        }
    }
}

[[nodiscard]] double toneMapExposureNormalized(const double linearLuminance, const double exposureScale) {
    const double exposed = std::max(0.0, linearLuminance * exposureScale);
    return exposed / (1.0 + exposed);
}

[[nodiscard]] bool validExtent(const RtgiLinearImage& image) {
    const uint64_t pixelCount = static_cast<uint64_t>(image.width) * image.height;
    return image.width != 0u && image.height != 0u && pixelCount <= std::numeric_limits<size_t>::max() &&
           image.pixels.size() == pixelCount;
}

[[nodiscard]] bool validRoi(const RtgiLinearImage& image, const RtgiValidationRoi& roi) {
    return roi.width != 0u && roi.height != 0u && roi.x <= image.width && roi.y <= image.height &&
           roi.width <= image.width - roi.x && roi.height <= image.height - roi.y;
}

[[nodiscard]] double luminance(const glm::vec3& value) {
    return kLuminanceRed * value.x + kLuminanceGreen * value.y + kLuminanceBlue * value.z;
}

[[nodiscard]] size_t pixelIndex(const RtgiLinearImage& image, const uint32_t x, const uint32_t y) {
    return static_cast<size_t>(y) * image.width + x;
}

} // namespace

RtgiQualityMetricError validateRtgiLinearImage(const RtgiLinearImage& image, const RtgiValidationRoi& roi) {
    if (!validExtent(image)) {
        return RtgiQualityMetricError::InvalidImage;
    }
    if (!validRoi(image, roi)) {
        return RtgiQualityMetricError::InvalidRoi;
    }
    for (uint32_t y = roi.y; y < roi.y + roi.height; ++y) {
        for (uint32_t x = roi.x; x < roi.x + roi.width; ++x) {
            const glm::vec3 value = image.pixels[pixelIndex(image, x, y)];
            if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
                return RtgiQualityMetricError::NonFiniteRadiance;
            }
            if (value.x < 0.0f || value.y < 0.0f || value.z < 0.0f) {
                return RtgiQualityMetricError::NegativeRadiance;
            }
        }
    }
    return RtgiQualityMetricError::None;
}

RtgiQualityMetricError calculateRtgiTemporalVariance(const std::vector<const RtgiLinearImage*>& rawFrames,
                                                     const std::vector<const RtgiLinearImage*>& denoisedFrames,
                                                     const RtgiValidationRoi& roi,
                                                     RtgiTemporalVarianceMetrics& metrics) {
    metrics = {};
    if (rawFrames.size() < 2u || rawFrames.size() != denoisedFrames.size()) {
        return RtgiQualityMetricError::InsufficientFrames;
    }
    const RtgiLinearImage* const firstRaw = rawFrames.front();
    const RtgiLinearImage* const firstDenoised = denoisedFrames.front();
    if (firstRaw == nullptr || firstDenoised == nullptr) {
        return RtgiQualityMetricError::InvalidImage;
    }
    if (firstRaw->width != firstDenoised->width || firstRaw->height != firstDenoised->height) {
        return RtgiQualityMetricError::ImageExtentMismatch;
    }
    for (size_t frame = 0u; frame < rawFrames.size(); ++frame) {
        if (rawFrames[frame] == nullptr || denoisedFrames[frame] == nullptr ||
            rawFrames[frame]->width != firstRaw->width || rawFrames[frame]->height != firstRaw->height ||
            denoisedFrames[frame]->width != firstRaw->width || denoisedFrames[frame]->height != firstRaw->height) {
            return RtgiQualityMetricError::ImageExtentMismatch;
        }
        const RtgiQualityMetricError rawError = validateRtgiLinearImage(*rawFrames[frame], roi);
        const RtgiQualityMetricError denoisedError = validateRtgiLinearImage(*denoisedFrames[frame], roi);
        if (rawError != RtgiQualityMetricError::None) {
            return rawError;
        }
        if (denoisedError != RtgiQualityMetricError::None) {
            return denoisedError;
        }
    }

    const double frameCount = static_cast<double>(rawFrames.size());
    const double inverseFrameCount = 1.0 / frameCount;
    const double inverseSampleCount = 1.0 / (frameCount - 1.0);
    double rawVarianceSum = 0.0;
    double denoisedVarianceSum = 0.0;
    for (uint32_t y = roi.y; y < roi.y + roi.height; ++y) {
        for (uint32_t x = roi.x; x < roi.x + roi.width; ++x) {
            double rawSum = 0.0;
            double rawSquareSum = 0.0;
            double denoisedSum = 0.0;
            double denoisedSquareSum = 0.0;
            for (size_t frame = 0u; frame < rawFrames.size(); ++frame) {
                const double rawValue = luminance(rawFrames[frame]->pixels[pixelIndex(*firstRaw, x, y)]);
                const double denoisedValue = luminance(denoisedFrames[frame]->pixels[pixelIndex(*firstRaw, x, y)]);
                rawSum += rawValue;
                rawSquareSum += rawValue * rawValue;
                denoisedSum += denoisedValue;
                denoisedSquareSum += denoisedValue * denoisedValue;
            }
            rawVarianceSum += (rawSquareSum - rawSum * rawSum * inverseFrameCount) * inverseSampleCount;
            denoisedVarianceSum +=
                (denoisedSquareSum - denoisedSum * denoisedSum * inverseFrameCount) * inverseSampleCount;
        }
    }
    const double pixelCount = static_cast<double>(roi.width) * roi.height;
    metrics.rawVariance = std::max(0.0, rawVarianceSum / pixelCount);
    metrics.denoisedVariance = std::max(0.0, denoisedVarianceSum / pixelCount);
    metrics.reductionPercent = metrics.rawVariance > 0.0
                                   ? (metrics.rawVariance - metrics.denoisedVariance) * 100.0 / metrics.rawVariance
                                   : 0.0;
    return RtgiQualityMetricError::None;
}

RtgiQualityMetricError compareRtgiLinearReference(const RtgiLinearImage& denoised, const RtgiLinearImage& reference,
                                                  const RtgiValidationRoi& roi,
                                                  RtgiReferenceComparisonMetrics& metrics) {
    metrics = {};
    if (denoised.width != reference.width || denoised.height != reference.height) {
        return RtgiQualityMetricError::ImageExtentMismatch;
    }
    const RtgiQualityMetricError denoisedError = validateRtgiLinearImage(denoised, roi);
    const RtgiQualityMetricError referenceError = validateRtgiLinearImage(reference, roi);
    if (denoisedError != RtgiQualityMetricError::None) {
        return denoisedError;
    }
    if (referenceError != RtgiQualityMetricError::None) {
        return referenceError;
    }

    const size_t roiPixelCount = static_cast<size_t>(roi.width) * roi.height;
    const double pixelCount = static_cast<double>(roiPixelCount);
    std::vector<double> denoisedLum(roiPixelCount);
    std::vector<double> referenceLum(roiPixelCount);
    double denoisedSum = 0.0;
    double referenceSum = 0.0;
    for (uint32_t localY = 0u; localY < roi.height; ++localY) {
        const uint32_t y = roi.y + localY;
        const size_t rowOffset = static_cast<size_t>(localY) * roi.width;
        for (uint32_t localX = 0u; localX < roi.width; ++localX) {
            const uint32_t x = roi.x + localX;
            const double dLum = luminance(denoised.pixels[pixelIndex(denoised, x, y)]);
            const double rLum = luminance(reference.pixels[pixelIndex(reference, x, y)]);
            denoisedLum[rowOffset + localX] = dLum;
            referenceLum[rowOffset + localX] = rLum;
            denoisedSum += dLum;
            referenceSum += rLum;
        }
    }

    const double denoisedMean = denoisedSum / pixelCount;
    const double referenceMean = referenceSum / pixelCount;
    const double meanFloor = std::max(referenceMean, kRtgiMeanLuminanceFloor);
    const double relativeAnchorFloor = std::max(kRtgiRelativeErrorMeanScale * referenceMean, kRtgiMeanLuminanceFloor);
    const double exposureScale = referenceMean > kRtgiMeanLuminanceFloor ? (kRtgiSsimMiddleGrayTarget / referenceMean)
                                                                         : 1.0;

    metrics.comparedMeanLuminance = denoisedMean;
    metrics.referenceMeanLuminance = referenceMean;
    metrics.meanLuminanceRelativeBias = std::abs(denoisedMean - referenceMean) / meanFloor;
    metrics.relativeErrorAnchorFloor = relativeAnchorFloor;
    metrics.exposureNormalizationScale = exposureScale;

    std::vector<LuminanceErrorSample> errors;
    errors.reserve(roiPixelCount);
    std::vector<double> toneMappedD(roiPixelCount);
    std::vector<double> toneMappedR(roiPixelCount);
    std::vector<double> toneMappedD2(roiPixelCount);
    std::vector<double> toneMappedR2(roiPixelCount);
    std::vector<double> toneMappedDR(roiPixelCount);
    uint64_t denominatorFloorPixelCount = 0u;
    for (uint32_t localY = 0u; localY < roi.height; ++localY) {
        const size_t rowOffset = static_cast<size_t>(localY) * roi.width;
        for (uint32_t localX = 0u; localX < roi.width; ++localX) {
            const size_t idx = rowOffset + localX;
            const double dLum = denoisedLum[idx];
            const double rLum = referenceLum[idx];
            const double absoluteError = std::abs(dLum - rLum);
            errors.push_back({absoluteError / std::max(rLum, relativeAnchorFloor), absoluteError, dLum, rLum,
                              roi.x + localX, roi.y + localY});
            denominatorFloorPixelCount += rLum < relativeAnchorFloor ? 1u : 0u;

            const double tmD = toneMapExposureNormalized(dLum, exposureScale);
            const double tmR = toneMapExposureNormalized(rLum, exposureScale);
            toneMappedD[idx] = tmD;
            toneMappedR[idx] = tmR;
            toneMappedD2[idx] = tmD * tmD;
            toneMappedR2[idx] = tmR * tmR;
            toneMappedDR[idx] = tmD * tmR;
        }
    }

    const std::array<double, kSsimKernelSize> kernel = buildGaussianKernel1D();
    const bool validInteriorOnly = roi.width >= kSsimKernelSize && roi.height >= kSsimKernelSize;
    std::vector<double> scratch;
    std::vector<double> muD;
    std::vector<double> muR;
    std::vector<double> muD2;
    std::vector<double> muR2;
    std::vector<double> muDR;
    gaussianBlur2D(toneMappedD, roi.width, roi.height, kernel, validInteriorOnly, scratch, muD);
    gaussianBlur2D(toneMappedR, roi.width, roi.height, kernel, validInteriorOnly, scratch, muR);
    gaussianBlur2D(toneMappedD2, roi.width, roi.height, kernel, validInteriorOnly, scratch, muD2);
    gaussianBlur2D(toneMappedR2, roi.width, roi.height, kernel, validInteriorOnly, scratch, muR2);
    gaussianBlur2D(toneMappedDR, roi.width, roi.height, kernel, validInteriorOnly, scratch, muDR);

    const uint32_t yBegin = validInteriorOnly ? kRtgiSsimWindowRadius : 0u;
    const uint32_t yEnd = validInteriorOnly ? (roi.height - kRtgiSsimWindowRadius) : roi.height;
    const uint32_t xBegin = validInteriorOnly ? kRtgiSsimWindowRadius : 0u;
    const uint32_t xEnd = validInteriorOnly ? (roi.width - kRtgiSsimWindowRadius) : roi.width;
    double ssimSum = 0.0;
    uint64_t ssimWindowCount = 0u;
    for (uint32_t localY = yBegin; localY < yEnd; ++localY) {
        const size_t rowOffset = static_cast<size_t>(localY) * roi.width;
        for (uint32_t localX = xBegin; localX < xEnd; ++localX) {
            const size_t idx = rowOffset + localX;
            const double mD = muD[idx];
            const double mR = muR[idx];
            const double varD = std::max(0.0, muD2[idx] - mD * mD);
            const double varR = std::max(0.0, muR2[idx] - mR * mR);
            const double covDR = muDR[idx] - mD * mR;
            const double numerator =
                (2.0 * mD * mR + kSsimLuminanceStability) * (2.0 * covDR + kSsimContrastStability);
            const double denominator =
                (mD * mD + mR * mR + kSsimLuminanceStability) * (varD + varR + kSsimContrastStability);
            ssimSum += numerator / denominator;
            ++ssimWindowCount;
        }
    }
    metrics.luminanceSsim = ssimWindowCount != 0u ? (ssimSum / static_cast<double>(ssimWindowCount)) : 0.0;

    const size_t p50Index = static_cast<size_t>(std::ceil(0.50 * errors.size())) - 1u;
    const size_t p95Index = static_cast<size_t>(std::ceil(0.95 * errors.size())) - 1u;
    std::sort(errors.begin(), errors.end(), [](const LuminanceErrorSample& lhs, const LuminanceErrorSample& rhs) {
        if (lhs.relative != rhs.relative) {
            return lhs.relative < rhs.relative;
        }
        if (lhs.y != rhs.y) {
            return lhs.y < rhs.y;
        }
        return lhs.x < rhs.x;
    });
    metrics.relativeLuminanceErrorP50 = errors[p50Index].relative;
    metrics.relativeLuminanceErrorP95 = errors[p95Index].relative;
    metrics.comparedLuminanceAtRelativeP95 = errors[p95Index].compared;
    metrics.referenceLuminanceAtRelativeP95 = errors[p95Index].reference;
    metrics.relativeP95X = errors[p95Index].x;
    metrics.relativeP95Y = errors[p95Index].y;
    metrics.denominatorFloorPixelPercent =
        100.0 * static_cast<double>(denominatorFloorPixelCount) / pixelCount;
    std::nth_element(errors.begin(), errors.begin() + p95Index, errors.end(),
                     [](const LuminanceErrorSample& lhs, const LuminanceErrorSample& rhs) {
                         return lhs.absolute < rhs.absolute;
                     });
    metrics.absoluteLuminanceErrorP95 = errors[p95Index].absolute;
    return RtgiQualityMetricError::None;
}

RtgiQualityMetricError calculateRtgiLeakageBand(const RtgiLinearImage& denoised, const RtgiLinearImage& reference,
                                                const RtgiLinearImage& worldNormal, const RtgiLinearImage& viewZ,
                                                const RtgiValidationRoi& roi, RtgiLeakageBandMetrics& metrics) {
    metrics = {};
    if (denoised.width != reference.width || denoised.height != reference.height ||
        denoised.width != worldNormal.width || denoised.height != worldNormal.height ||
        denoised.width != viewZ.width || denoised.height != viewZ.height) {
        return RtgiQualityMetricError::ImageExtentMismatch;
    }
    const RtgiQualityMetricError denoisedError = validateRtgiLinearImage(denoised, roi);
    const RtgiQualityMetricError referenceError = validateRtgiLinearImage(reference, roi);
    if (denoisedError != RtgiQualityMetricError::None) {
        return denoisedError;
    }
    if (referenceError != RtgiQualityMetricError::None) {
        return referenceError;
    }
    if (!validExtent(worldNormal) || !validExtent(viewZ) || !validRoi(worldNormal, roi) || !validRoi(viewZ, roi)) {
        return RtgiQualityMetricError::InvalidImage;
    }

    struct LeakageFrontier final {
        size_t index = 0u;
        size_t seedIndex = 0u;
        size_t oppositeSeedIndex = 0u;
        double threshold = 0.0;
        double seedReferenceLuminance = 0.0;
        double oppositeSeedReferenceLuminance = 0.0;
        double seedRelativeDepthDifference = 0.0;
        double seedNormalDot = 1.0;
        uint32_t distance = 0u;
        bool positiveError = false;
    };
    const size_t roiPixelCount = static_cast<size_t>(roi.width) * roi.height;
    std::vector<uint8_t> boundary(roiPixelCount, 0u);
    std::vector<uint8_t> countedLeakage(roiPixelCount, 0u);
    std::deque<LeakageFrontier> queue;
    const auto roiIndex = [&roi](const uint32_t x, const uint32_t y) {
        return static_cast<size_t>(y - roi.y) * roi.width + x - roi.x;
    };
    for (uint32_t y = roi.y; y < roi.y + roi.height; ++y) {
        for (uint32_t x = roi.x; x < roi.x + roi.width; ++x) {
            const glm::vec3 normal = worldNormal.pixels[pixelIndex(worldNormal, x, y)];
            const float depth = viewZ.pixels[pixelIndex(viewZ, x, y)].x;
            const float normalLengthSquared = glm::dot(normal, normal);
            if (!std::isfinite(normal.x) || !std::isfinite(normal.y) || !std::isfinite(normal.z) ||
                !std::isfinite(depth) || depth <= 0.0f || !std::isfinite(normalLengthSquared) ||
                std::abs(normalLengthSquared - 1.0f) > 1.0e-3f) {
                return RtgiQualityMetricError::InvalidImage;
            }
            constexpr int32_t kNeighborX[2] = {1, 0};
            constexpr int32_t kNeighborY[2] = {0, 1};
            for (size_t neighborIndex = 0u; neighborIndex < 2u; ++neighborIndex) {
                const uint32_t neighborX = x + static_cast<uint32_t>(kNeighborX[neighborIndex]);
                const uint32_t neighborY = y + static_cast<uint32_t>(kNeighborY[neighborIndex]);
                if (neighborX >= roi.x + roi.width || neighborY >= roi.y + roi.height) {
                    continue;
                }
                const glm::vec3 neighborNormal = worldNormal.pixels[pixelIndex(worldNormal, neighborX, neighborY)];
                const float neighborDepth = viewZ.pixels[pixelIndex(viewZ, neighborX, neighborY)].x;
                const float neighborNormalLengthSquared = glm::dot(neighborNormal, neighborNormal);
                if (!std::isfinite(neighborDepth) || neighborDepth <= 0.0f ||
                    !std::isfinite(neighborNormalLengthSquared) ||
                    std::abs(neighborNormalLengthSquared - 1.0f) > 1.0e-3f) {
                    return RtgiQualityMetricError::InvalidImage;
                }
                const double relativeDepthDifference =
                    std::abs(static_cast<double>(depth) - neighborDepth) /
                    std::max(std::min(static_cast<double>(depth), static_cast<double>(neighborDepth)), 1.0e-4);
                if (relativeDepthDifference > kRtgiLeakageDepthDiscontinuityThreshold ||
                    glm::dot(normal, neighborNormal) < kRtgiLeakageNormalDotThreshold) {
                    const size_t currentIndex = roiIndex(x, y);
                    const size_t neighborIndexInRoi = roiIndex(neighborX, neighborY);
                    boundary[currentIndex] = 1u;
                    boundary[neighborIndexInRoi] = 1u;
                    const double currentReference =
                        luminance(reference.pixels[pixelIndex(reference, x, y)]);
                    const double neighborReference =
                        luminance(reference.pixels[pixelIndex(reference, neighborX, neighborY)]);
                    const double contrast = std::abs(currentReference - neighborReference);
                    const double visibleContrast =
                        std::max(kLeakageVisibleContrastFloor,
                                 kRtgiLeakageRelativeErrorThreshold * std::max(currentReference, neighborReference));
                    if (contrast > visibleContrast) {
                        const double leakageThreshold = kRtgiLeakageRelativeErrorThreshold * contrast;
                        const bool currentIsDark = currentReference < neighborReference;
                        const double boundaryNormalDot = glm::dot(normal, neighborNormal);
                        queue.push_back({currentIndex, currentIndex, neighborIndexInRoi, leakageThreshold,
                                         currentReference, neighborReference, relativeDepthDifference,
                                         boundaryNormalDot, 0u, currentIsDark});
                        queue.push_back({neighborIndexInRoi, neighborIndexInRoi, currentIndex, leakageThreshold,
                                         neighborReference, currentReference, relativeDepthDifference,
                                         boundaryNormalDot, 0u, !currentIsDark});
                    }
                }
            }
        }
    }

    constexpr int32_t kExpansionX[4] = {-1, 1, 0, 0};
    constexpr int32_t kExpansionY[4] = {0, 0, -1, 1};
    constexpr uint32_t kMaxSearchDistance = kRtgiLeakageMaximumBandWidthPixels + 1u;

    // Count the continuous surface neighborhood within kMaxSearchDistance of every geometric boundary pixel.
    std::vector<uint8_t> inBoundaryNeighborhood(roiPixelCount, 0u);
    std::deque<std::pair<size_t, uint32_t>> neighborhoodQueue;
    for (size_t index = 0u; index < roiPixelCount; ++index) {
        if (boundary[index] != 0u) {
            ++metrics.boundaryPixelCount;
            inBoundaryNeighborhood[index] = 1u;
            ++metrics.boundaryNeighborhoodPixelCount;
            neighborhoodQueue.emplace_back(index, 0u);
        }
    }
    while (!neighborhoodQueue.empty()) {
        const auto [currentIndex, distance] = neighborhoodQueue.front();
        neighborhoodQueue.pop_front();
        if (distance >= kMaxSearchDistance) {
            continue;
        }
        const uint32_t localX = static_cast<uint32_t>(currentIndex % roi.width);
        const uint32_t localY = static_cast<uint32_t>(currentIndex / roi.width);
        const uint32_t x = roi.x + localX;
        const uint32_t y = roi.y + localY;
        const float currentDepth = viewZ.pixels[pixelIndex(viewZ, x, y)].x;
        const glm::vec3 currentNormal = worldNormal.pixels[pixelIndex(worldNormal, x, y)];
        for (size_t neighborIndex = 0u; neighborIndex < 4u; ++neighborIndex) {
            const int32_t neighborX = static_cast<int32_t>(localX) + kExpansionX[neighborIndex];
            const int32_t neighborY = static_cast<int32_t>(localY) + kExpansionY[neighborIndex];
            if (neighborX < 0 || neighborY < 0 || neighborX >= static_cast<int32_t>(roi.width) ||
                neighborY >= static_cast<int32_t>(roi.height)) {
                continue;
            }
            const size_t neighbor = static_cast<size_t>(neighborY) * roi.width + static_cast<uint32_t>(neighborX);
            if (inBoundaryNeighborhood[neighbor] != 0u) {
                continue;
            }
            const uint32_t neighborPixelX = roi.x + static_cast<uint32_t>(neighborX);
            const uint32_t neighborPixelY = roi.y + static_cast<uint32_t>(neighborY);
            const float neighborDepth = viewZ.pixels[pixelIndex(viewZ, neighborPixelX, neighborPixelY)].x;
            const double relativeDepthDifference =
                std::abs(static_cast<double>(currentDepth) - neighborDepth) /
                std::max(std::min(static_cast<double>(currentDepth), static_cast<double>(neighborDepth)), 1.0e-4);
            const glm::vec3 neighborNormal =
                worldNormal.pixels[pixelIndex(worldNormal, neighborPixelX, neighborPixelY)];
            if (relativeDepthDifference > kRtgiLeakageDepthDiscontinuityThreshold ||
                glm::dot(currentNormal, neighborNormal) < kRtgiLeakageNormalDotThreshold) {
                continue;
            }
            inBoundaryNeighborhood[neighbor] = 1u;
            ++metrics.boundaryNeighborhoodPixelCount;
            neighborhoodQueue.emplace_back(neighbor, distance + 1u);
        }
    }

    std::vector<uint32_t> seedMaxBandWidth(roiPixelCount, 0u);
    std::array<std::vector<double>, 2u> visitedThreshold{
        std::vector<double>(roiPixelCount, std::numeric_limits<double>::infinity()),
        std::vector<double>(roiPixelCount, std::numeric_limits<double>::infinity())};
    while (!queue.empty()) {
        const LeakageFrontier frontier = queue.front();
        queue.pop_front();
        const size_t signIndex = frontier.positiveError ? 1u : 0u;
        if (frontier.threshold >= visitedThreshold[signIndex][frontier.index]) {
            continue;
        }
        visitedThreshold[signIndex][frontier.index] = frontier.threshold;
        const uint32_t localX = static_cast<uint32_t>(frontier.index % roi.width);
        const uint32_t localY = static_cast<uint32_t>(frontier.index / roi.width);
        const uint32_t x = roi.x + localX;
        const uint32_t y = roi.y + localY;
        const double signedError = luminance(denoised.pixels[pixelIndex(denoised, x, y)]) -
                                   luminance(reference.pixels[pixelIndex(reference, x, y)]);
        const bool leakage = frontier.positiveError ? signedError > frontier.threshold
                                                    : signedError < -frontier.threshold;
        // Only pixels that exhibit directional leakage themselves may expand a connected leakage band.
        if (!leakage) {
            continue;
        }
        if (countedLeakage[frontier.index] == 0u) {
            countedLeakage[frontier.index] = 1u;
            ++metrics.leakagePixelCount;
        }
        seedMaxBandWidth[frontier.seedIndex] = std::max(seedMaxBandWidth[frontier.seedIndex], frontier.distance);
        if (metrics.leakagePixelCount == 1u || frontier.distance > metrics.maximumBandWidthPixels) {
            metrics.maximumBandWidthPixels = frontier.distance;
            metrics.maximumBandX = x;
            metrics.maximumBandY = y;
            metrics.maximumBandSeedX = roi.x + static_cast<uint32_t>(frontier.seedIndex % roi.width);
            metrics.maximumBandSeedY = roi.y + static_cast<uint32_t>(frontier.seedIndex / roi.width);
            metrics.maximumBandOppositeSeedX =
                roi.x + static_cast<uint32_t>(frontier.oppositeSeedIndex % roi.width);
            metrics.maximumBandOppositeSeedY =
                roi.y + static_cast<uint32_t>(frontier.oppositeSeedIndex / roi.width);
            metrics.denoisedLuminanceAtMaximum = luminance(denoised.pixels[pixelIndex(denoised, x, y)]);
            metrics.referenceLuminanceAtMaximum = luminance(reference.pixels[pixelIndex(reference, x, y)]);
            metrics.seedReferenceLuminanceAtMaximum = frontier.seedReferenceLuminance;
            metrics.oppositeSeedReferenceLuminanceAtMaximum = frontier.oppositeSeedReferenceLuminance;
            metrics.seedRelativeDepthDifferenceAtMaximum = frontier.seedRelativeDepthDifference;
            metrics.seedNormalDotAtMaximum = frontier.seedNormalDot;
            metrics.positiveErrorAtMaximum = frontier.positiveError;
        }
        if (frontier.distance >= kMaxSearchDistance) {
            continue;
        }
        for (size_t neighborIndex = 0u; neighborIndex < 4u; ++neighborIndex) {
            const int32_t neighborX = static_cast<int32_t>(localX) + kExpansionX[neighborIndex];
            const int32_t neighborY = static_cast<int32_t>(localY) + kExpansionY[neighborIndex];
            if (neighborX < 0 || neighborY < 0 || neighborX >= static_cast<int32_t>(roi.width) ||
                neighborY >= static_cast<int32_t>(roi.height)) {
                continue;
            }
            const size_t neighbor = static_cast<size_t>(neighborY) * roi.width + static_cast<uint32_t>(neighborX);
            const uint32_t neighborPixelX = roi.x + static_cast<uint32_t>(neighborX);
            const uint32_t neighborPixelY = roi.y + static_cast<uint32_t>(neighborY);
            const float currentDepth = viewZ.pixels[pixelIndex(viewZ, x, y)].x;
            const float neighborDepth = viewZ.pixels[pixelIndex(viewZ, neighborPixelX, neighborPixelY)].x;
            const double relativeDepthDifference =
                std::abs(static_cast<double>(currentDepth) - neighborDepth) /
                std::max(std::min(static_cast<double>(currentDepth), static_cast<double>(neighborDepth)), 1.0e-4);
            const glm::vec3 currentNormal = worldNormal.pixels[pixelIndex(worldNormal, x, y)];
            const glm::vec3 neighborNormal =
                worldNormal.pixels[pixelIndex(worldNormal, neighborPixelX, neighborPixelY)];
            if (relativeDepthDifference > kRtgiLeakageDepthDiscontinuityThreshold ||
                glm::dot(currentNormal, neighborNormal) < kRtgiLeakageNormalDotThreshold) {
                continue;
            }
            const double neighborSignedError =
                luminance(denoised.pixels[pixelIndex(denoised, neighborPixelX, neighborPixelY)]) -
                luminance(reference.pixels[pixelIndex(reference, neighborPixelX, neighborPixelY)]);
            const bool neighborLeaks = frontier.positiveError ? neighborSignedError > frontier.threshold
                                                              : neighborSignedError < -frontier.threshold;
            if (!neighborLeaks) {
                continue;
            }
            queue.push_back({neighbor, frontier.seedIndex, frontier.oppositeSeedIndex, frontier.threshold,
                             frontier.seedReferenceLuminance, frontier.oppositeSeedReferenceLuminance,
                             frontier.seedRelativeDepthDifference, frontier.seedNormalDot, frontier.distance + 1u,
                             frontier.positiveError});
        }
    }

    if (metrics.boundaryPixelCount != 0u) {
        std::vector<uint32_t> boundaryWidths;
        boundaryWidths.reserve(static_cast<size_t>(metrics.boundaryPixelCount));
        for (size_t index = 0u; index < roiPixelCount; ++index) {
            if (boundary[index] != 0u) {
                boundaryWidths.push_back(seedMaxBandWidth[index]);
            }
        }
        const size_t p99Index = static_cast<size_t>(std::ceil(0.99 * boundaryWidths.size())) - 1u;
        std::nth_element(boundaryWidths.begin(), boundaryWidths.begin() + p99Index, boundaryWidths.end());
        metrics.bandWidthP99Pixels = boundaryWidths[p99Index];
    }
    metrics.leakedNeighborhoodRatio = metrics.boundaryNeighborhoodPixelCount != 0u
                                          ? static_cast<double>(metrics.leakagePixelCount) /
                                                static_cast<double>(metrics.boundaryNeighborhoodPixelCount)
                                          : 0.0;
    return RtgiQualityMetricError::None;
}

const char* rtgiQualityMetricErrorStableId(const RtgiQualityMetricError error) {
    switch (error) {
    case RtgiQualityMetricError::None: return "None";
    case RtgiQualityMetricError::InvalidImage: return "InvalidImage";
    case RtgiQualityMetricError::InvalidRoi: return "InvalidRoi";
    case RtgiQualityMetricError::ImageExtentMismatch: return "ImageExtentMismatch";
    case RtgiQualityMetricError::InsufficientFrames: return "InsufficientFrames";
    case RtgiQualityMetricError::NonFiniteRadiance: return "NonFiniteRadiance";
    case RtgiQualityMetricError::NegativeRadiance: return "NegativeRadiance";
    }
    std::abort();
}

} // namespace renderer::contracts
