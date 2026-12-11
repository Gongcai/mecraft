#include "WorldLightGridContract.h"

#include "ClusteredLightingContract.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace renderer::contracts {
namespace {

static_assert(kWorldLightGridMaxIndexCount >= kClusterMaxLightCount);

constexpr double kInverseWorldLightGridCellSize = 1.0 / static_cast<double>(kWorldLightGridCellSizeMeters);
constexpr size_t kMinHashBucketCount = 256u;

[[nodiscard]] bool finite(const glm::vec4& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
}

[[nodiscard]] bool validLight(const GpuLight& light) {
    return light.classificationAndIdentity.x <= static_cast<uint32_t>(GpuLightType::Rect) &&
           light.classificationAndIdentity.y != 0u &&
           light.classificationAndIdentity.z <= static_cast<uint32_t>(GpuLightShadowPolicy::RayQuery) &&
           light.resourcesAndFlags.w == kGpuLightContractVersion &&
           (light.resourcesAndFlags.z & ~kGpuLightKnownContributionFlags) == 0u && gpuLightPackedRangeValid(light) &&
           finite(light.positionAndRange) && finite(light.direction) && finite(light.colorAndIntensity) &&
           finite(light.spotCosinesAndRectSize);
}

[[nodiscard]] bool coordinateLess(const glm::ivec3& lhs, const glm::ivec3& rhs) {
    if (lhs.x != rhs.x) {
        return lhs.x < rhs.x;
    }
    if (lhs.y != rhs.y) {
        return lhs.y < rhs.y;
    }
    return lhs.z < rhs.z;
}

[[nodiscard]] bool cellCoordinate(const float value, int32_t& coordinate) {
    const double cell = std::floor(static_cast<double>(value) * kInverseWorldLightGridCellSize);
    if (!std::isfinite(cell) || cell < static_cast<double>(std::numeric_limits<int32_t>::min()) ||
        cell > static_cast<double>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    coordinate = static_cast<int32_t>(cell);
    return true;
}

/// Computes the squared distance from a scalar coordinate to a 1D interval.
/// @param value Scalar point coordinate.
/// @param intervalMin Inclusive interval lower bound.
/// @param intervalMax Inclusive interval upper bound.
/// @return Squared distance to the nearest point inside [intervalMin, intervalMax].
[[nodiscard]] float axisDistanceSquared(const float value, const float intervalMin, const float intervalMax) {
    const float clamped = std::clamp(value, intervalMin, intervalMax);
    const float delta = clamped - value;
    return delta * delta;
}

/// Hashes a 3D integer cell coordinate into a uniform 32-bit bucket index.
/// @param coord 3D integer cell coordinate.
/// @return Mixed 32-bit hash value.
[[nodiscard]] uint32_t hashCellCoordinate(const glm::ivec3& coord) {
    uint32_t h = static_cast<uint32_t>(coord.x) * 73856093u ^ static_cast<uint32_t>(coord.y) * 19349663u ^
                 static_cast<uint32_t>(coord.z) * 83492791u;
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    return h;
}

/// Resets the open-addressing cell hash table in O(1) using generation counters.
/// @param scratch Reusable build scratch storage.
/// @param minBuckets Minimum required power-of-two bucket count.
void resetCellTable(WorldLightGridBuildScratch& scratch, const size_t minBuckets) {
    size_t targetSize = std::max(kMinHashBucketCount, scratch.buckets.size());
    while (targetSize < minBuckets) {
        targetSize <<= 1u;
    }
    if (scratch.buckets.size() < targetSize) {
        scratch.buckets.assign(targetSize, {});
        scratch.generation = 1u;
        return;
    }
    ++scratch.generation;
    if (scratch.generation == 0u) {
        for (WorldLightGridBuildScratch::CellBucket& bucket : scratch.buckets) {
            bucket.generation = 0u;
        }
        scratch.generation = 1u;
    }
}

/// Doubles the open-addressing hash table capacity and reinserts all active cells.
/// @param scratch Reusable build scratch storage whose buckets will be grown.
void growCellTable(WorldLightGridBuildScratch& scratch) {
    const size_t newSize = std::max(kMinHashBucketCount, scratch.buckets.size() * 2u);
    scratch.buckets.assign(newSize, {});
    scratch.generation = 1u;
    const size_t mask = newSize - 1u;
    for (uint32_t slot = 0u; slot < static_cast<uint32_t>(scratch.uniqueCells.size()); ++slot) {
        const glm::ivec3& coord = scratch.uniqueCells[slot].coordinate;
        size_t idx = static_cast<size_t>(hashCellCoordinate(coord)) & mask;
        while (scratch.buckets[idx].generation == 1u) {
            idx = (idx + 1u) & mask;
        }
        scratch.buckets[idx] = {coord, slot, 1u};
    }
}

/// Looks up or inserts one unique cell coordinate and increments its light count.
/// @param scratch Reusable build scratch storage.
/// @param coord 3D integer cell coordinate.
/// @return Dense slot index identifying this unique cell.
[[nodiscard]] uint32_t findOrInsertCell(WorldLightGridBuildScratch& scratch, const glm::ivec3& coord) {
    if ((scratch.uniqueCells.size() + 1u) * 2u > scratch.buckets.size()) {
        growCellTable(scratch);
    }
    const uint32_t gen = scratch.generation;
    const size_t mask = scratch.buckets.size() - 1u;
    size_t idx = static_cast<size_t>(hashCellCoordinate(coord)) & mask;
    while (true) {
        WorldLightGridBuildScratch::CellBucket& bucket = scratch.buckets[idx];
        if (bucket.generation != gen) {
            const uint32_t slot = static_cast<uint32_t>(scratch.uniqueCells.size());
            bucket = {coord, slot, gen};
            scratch.uniqueCells.push_back({coord, 1u});
            return slot;
        }
        if (bucket.coordinate.x == coord.x && bucket.coordinate.y == coord.y && bucket.coordinate.z == coord.z) {
            ++scratch.uniqueCells[bucket.cellSlot].count;
            return bucket.cellSlot;
        }
        idx = (idx + 1u) & mask;
    }
}

void setFailure(WorldLightGridBuildResult& outResult, const WorldLightGridBuildError error) {
    outResult.header = {};
    outResult.cells.clear();
    outResult.lightIndices.clear();
    outResult.maxLightsPerCell = 0u;
    outResult.error = error;
}

} // namespace

void buildWorldLightGrid(const std::vector<GpuLight>& lights, WorldLightGridBuildScratch& scratch,
                         WorldLightGridBuildResult& outResult) {
    outResult.header = {};
    outResult.cells.clear();
    outResult.lightIndices.clear();
    outResult.maxLightsPerCell = 0u;
    outResult.error = WorldLightGridBuildError::None;

    if (lights.size() > kClusterMaxLightCount) {
        setFailure(outResult, WorldLightGridBuildError::TooManyLights);
        return;
    }

    scratch.globalIndices.clear();
    scratch.uniqueCells.clear();
    scratch.entries.clear();
    scratch.sortedSlots.clear();
    scratch.writeCursors.clear();
    resetCellTable(scratch, lights.size() * 2u);

    for (uint32_t lightIndex = 0u; lightIndex < static_cast<uint32_t>(lights.size()); ++lightIndex) {
        const GpuLight& light = lights[lightIndex];
        if (!validLight(light)) {
            setFailure(outResult, WorldLightGridBuildError::InvalidLight);
            return;
        }
        if (light.classificationAndIdentity.x == static_cast<uint32_t>(GpuLightType::Directional)) {
            if (scratch.globalIndices.size() + scratch.entries.size() >= kWorldLightGridMaxIndexCount) {
                setFailure(outResult, WorldLightGridBuildError::IndexCapacityExceeded);
                return;
            }
            scratch.globalIndices.push_back(lightIndex);
            continue;
        }

        const glm::vec3 center(light.positionAndRange);
        const float radius = light.positionAndRange.w;
        glm::ivec3 minimumCell;
        glm::ivec3 maximumCell;
        for (uint32_t axis = 0u; axis < 3u; ++axis) {
            if (!cellCoordinate(center[axis] - radius, minimumCell[axis]) ||
                !cellCoordinate(center[axis] + radius, maximumCell[axis])) {
                setFailure(outResult, WorldLightGridBuildError::CoordinateOverflow);
                return;
            }
        }
        const uint64_t countX = static_cast<uint64_t>(static_cast<int64_t>(maximumCell.x) - minimumCell.x) + 1u;
        const uint64_t countY = static_cast<uint64_t>(static_cast<int64_t>(maximumCell.y) - minimumCell.y) + 1u;
        const uint64_t countZ = static_cast<uint64_t>(static_cast<int64_t>(maximumCell.z) - minimumCell.z) + 1u;
        if (countX > kWorldLightGridMaxCellsPerLight || countY > kWorldLightGridMaxCellsPerLight ||
            countZ > kWorldLightGridMaxCellsPerLight || countX * countY > kWorldLightGridMaxCellsPerLight ||
            countX * countY * countZ > kWorldLightGridMaxCellsPerLight) {
            setFailure(outResult, WorldLightGridBuildError::CellsPerLightExceeded);
            return;
        }

        const float radiusSquared = radius * radius;
        for (int64_t z = minimumCell.z; z <= maximumCell.z; ++z) {
            const float cellMinZ = static_cast<float>(z) * kWorldLightGridCellSizeMeters;
            const float dzSq = axisDistanceSquared(center.z, cellMinZ, cellMinZ + kWorldLightGridCellSizeMeters);
            if (dzSq > radiusSquared) {
                continue;
            }
            for (int64_t y = minimumCell.y; y <= maximumCell.y; ++y) {
                const float cellMinY = static_cast<float>(y) * kWorldLightGridCellSizeMeters;
                const float dyzSq =
                    dzSq + axisDistanceSquared(center.y, cellMinY, cellMinY + kWorldLightGridCellSizeMeters);
                if (dyzSq > radiusSquared) {
                    continue;
                }
                for (int64_t x = minimumCell.x; x <= maximumCell.x; ++x) {
                    const float cellMinX = static_cast<float>(x) * kWorldLightGridCellSizeMeters;
                    const float dxSq =
                        axisDistanceSquared(center.x, cellMinX, cellMinX + kWorldLightGridCellSizeMeters);
                    if (dxSq + dyzSq <= radiusSquared) {
                        if (scratch.globalIndices.size() + scratch.entries.size() >= kWorldLightGridMaxIndexCount) {
                            setFailure(outResult, WorldLightGridBuildError::IndexCapacityExceeded);
                            return;
                        }
                        const glm::ivec3 coordinate{static_cast<int32_t>(x), static_cast<int32_t>(y),
                                                    static_cast<int32_t>(z)};
                        const uint32_t cellSlot = findOrInsertCell(scratch, coordinate);
                        scratch.entries.push_back({cellSlot, lightIndex});
                    }
                }
            }
        }
    }

    const size_t uniqueCellCount = scratch.uniqueCells.size();
    const size_t globalLightCount = scratch.globalIndices.size();
    const size_t totalIndexCount = globalLightCount + scratch.entries.size();
    if (uniqueCellCount > kWorldLightGridMaxIndexCount || totalIndexCount > kWorldLightGridMaxIndexCount) {
        setFailure(outResult, WorldLightGridBuildError::IndexCapacityExceeded);
        return;
    }

    scratch.sortedSlots.resize(uniqueCellCount);
    for (uint32_t slot = 0u; slot < static_cast<uint32_t>(uniqueCellCount); ++slot) {
        scratch.sortedSlots[slot] = slot;
    }
    std::sort(scratch.sortedSlots.begin(), scratch.sortedSlots.end(),
              [&uniqueCells = scratch.uniqueCells](const uint32_t lhsSlot, const uint32_t rhsSlot) {
                  return coordinateLess(uniqueCells[lhsSlot].coordinate, uniqueCells[rhsSlot].coordinate);
              });

    outResult.cells.reserve(uniqueCellCount);
    outResult.lightIndices.resize(totalIndexCount);
    if (globalLightCount > 0u) {
        std::copy(scratch.globalIndices.begin(), scratch.globalIndices.end(), outResult.lightIndices.begin());
    }

    scratch.writeCursors.resize(uniqueCellCount);
    uint32_t offset = static_cast<uint32_t>(globalLightCount);
    for (const uint32_t slot : scratch.sortedSlots) {
        const WorldLightGridBuildScratch::UniqueCell& cell = scratch.uniqueCells[slot];
        outResult.cells.push_back(
            {glm::ivec4(cell.coordinate, 0), glm::uvec4(offset, cell.count, 0u, kWorldLightGridContractVersion)});
        outResult.maxLightsPerCell = std::max(outResult.maxLightsPerCell, cell.count);
        scratch.writeCursors[slot] = offset;
        offset += cell.count;
    }

    // Entries were pushed in strictly ascending lightIndex order, so scattering by
    // cell slot preserves ascending light indices within every cell.
    for (const WorldLightGridBuildScratch::CellLightEntry& entry : scratch.entries) {
        outResult.lightIndices[scratch.writeCursors[entry.cellSlot]++] = entry.lightIndex;
    }

    outResult.header.countsAndVersion = {static_cast<uint32_t>(outResult.cells.size()),
                                         static_cast<uint32_t>(outResult.lightIndices.size()),
                                         static_cast<uint32_t>(globalLightCount), kWorldLightGridContractVersion};
}

WorldLightGridBuildResult buildWorldLightGrid(const std::vector<GpuLight>& lights) {
    WorldLightGridBuildScratch scratch;
    WorldLightGridBuildResult result;
    buildWorldLightGrid(lights, scratch, result);
    return result;
}

const char* worldLightGridBuildErrorStableId(const WorldLightGridBuildError error) {
    switch (error) {
    case WorldLightGridBuildError::None: return "None";
    case WorldLightGridBuildError::TooManyLights: return "TooManyLights";
    case WorldLightGridBuildError::InvalidLight: return "InvalidLight";
    case WorldLightGridBuildError::CoordinateOverflow: return "CoordinateOverflow";
    case WorldLightGridBuildError::CellsPerLightExceeded: return "CellsPerLightExceeded";
    case WorldLightGridBuildError::IndexCapacityExceeded: return "IndexCapacityExceeded";
    }
    std::abort();
}

} // namespace renderer::contracts
