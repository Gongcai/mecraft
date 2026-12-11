#include "TerrainRenderer.h"
#include "TerrainRenderCache.h"
#include "WorldRenderBuffer.h"
#include "../shadow/ShadowCasterCuller.h"
#include "../../world/IWorldView.h"
#include "../../world/chunk/Chunk.h"
#include <algorithm>
#include <cmath>

namespace {

/// Tests an AABB (expressed as center and half-extents) against one shadow cascade.
/// Orthographic cascades have clipW == 1 and skip the perspective divide; axes
/// exit early so rejected boxes avoid computing unused extent dot products.
/// @param center World-space AABB center.
/// @param extents World-space AABB half-extents.
/// @param culler Precomputed cascade projection and clip-extent basis.
/// @return True when the AABB intersects the padded cascade volume.
bool isCascadeAabbVisible(const glm::vec3& center, const glm::vec3& extents, const CascadeAabbCuller& culler) {
    const glm::mat4& m = culler.viewProj;
    const float clipW = m[0][3] * center.x + m[1][3] * center.y + m[2][3] * center.z + m[3][3];
    const float xyLimit = 1.0f + culler.xyPaddingNdc;

    if (clipW == 1.0f) {
        const float clipX = m[0][0] * center.x + m[1][0] * center.y + m[2][0] * center.z + m[3][0];
        const float extX = glm::dot(culler.absClipExtentX, extents);
        if (std::abs(clipX) > xyLimit + extX) {
            return false;
        }
        const float clipY = m[0][1] * center.x + m[1][1] * center.y + m[2][1] * center.z + m[3][1];
        const float extY = glm::dot(culler.absClipExtentY, extents);
        if (std::abs(clipY) > xyLimit + extY) {
            return false;
        }
        if (culler.useZCulling) {
            const float clipZ = m[0][2] * center.x + m[1][2] * center.y + m[2][2] * center.z + m[3][2];
            const float extZ = glm::dot(culler.absClipExtentZ, extents);
            if (std::abs(clipZ) > (1.0f + culler.zPaddingNdc) + extZ) {
                return false;
            }
        }
        return true;
    }

    const float invW = 1.0f / clipW;
    const float absInvW = std::abs(invW);
    const float ndcX = (m[0][0] * center.x + m[1][0] * center.y + m[2][0] * center.z + m[3][0]) * invW;
    const float extX = glm::dot(culler.absClipExtentX, extents) * absInvW;
    if (std::abs(ndcX) > xyLimit + extX) {
        return false;
    }
    const float ndcY = (m[0][1] * center.x + m[1][1] * center.y + m[2][1] * center.z + m[3][1]) * invW;
    const float extY = glm::dot(culler.absClipExtentY, extents) * absInvW;
    if (std::abs(ndcY) > xyLimit + extY) {
        return false;
    }
    if (culler.useZCulling) {
        const float ndcZ = (m[0][2] * center.x + m[1][2] * center.y + m[2][2] * center.z + m[3][2]) * invW;
        const float extZ = glm::dot(culler.absClipExtentZ, extents) * absInvW;
        if (std::abs(ndcZ) > (1.0f + culler.zPaddingNdc) + extZ) {
            return false;
        }
    }
    return true;
}

unsigned int buildCascadeVisibilityMask(const glm::vec3& boundsMin, const glm::vec3& boundsMax,
                                        const std::array<CascadeAabbCuller, 4>& cascadeCullers,
                                        const unsigned int candidateMask = 0xFu) {
    const glm::vec3 center = (boundsMin + boundsMax) * 0.5f;
    const glm::vec3 extents = (boundsMax - boundsMin) * 0.5f;
    unsigned int mask = 0;
    for (int c = 0; c < 4; ++c) {
        const unsigned int bit = 1u << c;
        if ((candidateMask & bit) == 0 || !cascadeCullers[c].enabled) {
            continue;
        }
        if (isCascadeAabbVisible(center, extents, cascadeCullers[c])) {
            mask |= bit;
        }
    }
    return mask;
}

[[nodiscard]] bool sphereIntersectsAabb(const glm::vec3& center, const float radius, const glm::vec3& boundsMin,
                                        const glm::vec3& boundsMax) {
    const glm::vec3 closest = glm::clamp(center, boundsMin, boundsMax);
    const glm::vec3 delta = center - closest;
    return glm::dot(delta, delta) <= radius * radius;
}

[[nodiscard]] bool frustumIntersectsAabb(const std::array<glm::vec4, 6>& planes, const glm::vec3& boundsMin,
                                         const glm::vec3& boundsMax) {
    for (const glm::vec4& plane : planes) {
        const glm::vec3 positive{plane.x >= 0.0f ? boundsMax.x : boundsMin.x,
                                 plane.y >= 0.0f ? boundsMax.y : boundsMin.y,
                                 plane.z >= 0.0f ? boundsMax.z : boundsMin.z};
        if (glm::dot(glm::vec3(plane), positive) + plane.w < 0.0f) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool localShadowVolumeIntersectsAabb(const LocalShadowCullVolume& volume, const glm::vec3& boundsMin,
                                                   const glm::vec3& boundsMax) {
    if (volume.type == renderer::contracts::LocalShadowType::Point) {
        return sphereIntersectsAabb(volume.position, volume.range, boundsMin, boundsMax);
    }
    return frustumIntersectsAabb(volume.frustumPlanes, boundsMin, boundsMax);
}

} // namespace

void TerrainRenderer::init() {
    // No owned resources to initialize; dependencies are injected via setters.
}

void TerrainRenderer::shutdown() {
    m_worldRenderBuffer = nullptr;
    m_terrainCache = nullptr;
}

// ============================================================================
// Frustum management
// ============================================================================

void TerrainRenderer::updateFrustum(const glm::mat4& viewProj) {
    m_viewProj = viewProj;

    const glm::vec4 row0(viewProj[0][0], viewProj[1][0], viewProj[2][0], viewProj[3][0]);
    const glm::vec4 row1(viewProj[0][1], viewProj[1][1], viewProj[2][1], viewProj[3][1]);
    const glm::vec4 row2(viewProj[0][2], viewProj[1][2], viewProj[2][2], viewProj[3][2]);
    const glm::vec4 row3(viewProj[0][3], viewProj[1][3], viewProj[2][3], viewProj[3][3]);

    const std::array<glm::vec4, 6> rawPlanes = {
        row3 + row0, // left
        row3 - row0, // right
        row3 + row1, // bottom
        row3 - row1, // top
        row3 + row2, // near
        row3 - row2 // far
    };

    for (size_t i = 0; i < rawPlanes.size(); ++i) {
        const glm::vec3 n(rawPlanes[i].x, rawPlanes[i].y, rawPlanes[i].z);
        const float length = glm::length(n);
        if (length > 0.0f) {
            m_frustumPlanes[i].normal = n / length;
            m_frustumPlanes[i].distance = rawPlanes[i].w / length;
        } else {
            m_frustumPlanes[i].normal = glm::vec3(0.0f);
            m_frustumPlanes[i].distance = 0.0f;
        }
    }
}

bool TerrainRenderer::isChunkInFrustum(const glm::vec3& chunkMin, const glm::vec3& chunkMax,
                                       FrustumPlane* culledPlane) const {
    for (const Plane& plane : m_frustumPlanes) {
        const glm::vec3 positive(plane.normal.x >= 0.0f ? chunkMax.x : chunkMin.x,
                                 plane.normal.y >= 0.0f ? chunkMax.y : chunkMin.y,
                                 plane.normal.z >= 0.0f ? chunkMax.z : chunkMin.z);

        if (glm::dot(plane.normal, positive) + plane.distance < 0.0f) {
            if (culledPlane != nullptr) {
                *culledPlane = kPlaneFromIndex(static_cast<size_t>(&plane - m_frustumPlanes.data()));
            }
            return false;
        }
    }

    if (culledPlane != nullptr) {
        *culledPlane = FrustumPlane::Count;
    }

    return true;
}

void TerrainRenderer::recordChunkCull(const FrustumPlane plane, const int count) {
    if (!m_chunkCullingDebugEnabled || count <= 0) {
        return;
    }

    m_chunkCulledThisFrame += count;
    const size_t planeIndex = static_cast<size_t>(plane);
    if (planeIndex < m_chunkCulledByPlaneThisFrame.size()) {
        m_chunkCulledByPlaneThisFrame[planeIndex] += count;
    }
}

void TerrainRenderer::expandBounds(glm::vec3& minBounds, glm::vec3& maxBounds, bool& hasBounds,
                                   const glm::vec3& candidateMin, const glm::vec3& candidateMax) {
    if (!hasBounds) {
        minBounds = candidateMin;
        maxBounds = candidateMax;
        hasBounds = true;
        return;
    }

    minBounds.x = std::min(minBounds.x, candidateMin.x);
    minBounds.y = std::min(minBounds.y, candidateMin.y);
    minBounds.z = std::min(minBounds.z, candidateMin.z);
    maxBounds.x = std::max(maxBounds.x, candidateMax.x);
    maxBounds.y = std::max(maxBounds.y, candidateMax.y);
    maxBounds.z = std::max(maxBounds.z, candidateMax.z);
}

// ============================================================================
// Debug counters
// ============================================================================

void TerrainRenderer::resetDebugCounters() {
    m_drawCallCount = 0;
    m_regionTestsThisFrame = 0;
    m_regionPassedThisFrame = 0;
    m_columnTestsThisFrame = 0;
    m_columnPassedThisFrame = 0;
    m_chunkTestsThisFrame = 0;
    m_chunkPassedThisFrame = 0;
    m_chunkCulledThisFrame = 0;
    m_cutoutCandidatesThisFrame = 0;
    m_cutoutSkippedByDistanceThisFrame = 0;
    m_mdiSubChunkTestsThisFrame = 0;
    m_mdiSubChunksCulledThisFrame = 0;
    m_chunkCulledByPlaneThisFrame.fill(0);
}

// ============================================================================
// Opaque chunk traversal with hierarchical frustum culling
// ============================================================================

void TerrainRenderer::renderOpaqueChunksAndCollectPasses(const IWorldView& worldView, const bool frustumCull,
                                                         const float maxCameraDistance,
                                                         shadow::ShadowCasterCuller* shadowCuller,
                                                         AabbVisibilityFn extraAabbCuller,
                                                         void* extraAabbCullerUserData) {
    resetDebugCounters();
    m_terrainCache->syncChunkRenderColumns(worldView);
    std::vector<ChunkRenderColumnCache>& chunkRenderColumns = m_terrainCache->chunkRenderColumns();
    if (chunkRenderColumns.empty()) {
        return;
    }

    const bool distanceCull = maxCameraDistance > 0.0f || shadowCuller != nullptr;
    const float maxCameraDistanceSq = maxCameraDistance * maxCameraDistance;

    // A shadow culler uses Iris BoxCuller AABB cube semantics.
    // Main-view traversal uses the original XZ clamped distance check.
    auto boundsWithinCameraDistance = [&](const glm::vec3& boundsMin, const glm::vec3& boundsMax) {
        if (!distanceCull) {
            return true;
        }
        if (shadowCuller) {
            const bool visible = shadowCuller->isAabbVisible(boundsMin, boundsMax);
            if (visible) {
                const glm::vec3 center = (boundsMin + boundsMax) * 0.5f;
                const glm::vec3 delta = center - m_cameraPos;
                shadowCuller->recordVisibleDistanceSq(glm::dot(delta, delta));
            } else {
                shadowCuller->recordCulled();
            }
            return visible;
        }
        const float clampedX = std::clamp(m_cameraPos.x, boundsMin.x, boundsMax.x);
        const float clampedZ = std::clamp(m_cameraPos.z, boundsMin.z, boundsMax.z);
        const float dx = clampedX - m_cameraPos.x;
        const float dz = clampedZ - m_cameraPos.z;
        return dx * dx + dz * dz <= maxCameraDistanceSq;
    };

    auto boundsVisibleToExtraCuller = [&](const glm::vec3& boundsMin, const glm::vec3& boundsMax) {
        return extraAabbCuller == nullptr || extraAabbCuller(boundsMin, boundsMax, extraAabbCullerUserData);
    };

    size_t regionBegin = 0;
    while (regionBegin < chunkRenderColumns.size()) {
        size_t regionEnd = regionBegin + 1;
        const ChunkRenderColumnCache& regionFirst = chunkRenderColumns[regionBegin];
        while (regionEnd < chunkRenderColumns.size()) {
            const ChunkRenderColumnCache& candidate = chunkRenderColumns[regionEnd];
            if (candidate.regionX != regionFirst.regionX || candidate.regionZ != regionFirst.regionZ) {
                break;
            }
            ++regionEnd;
        }

        bool regionHasBounds = false;
        glm::vec3 regionMin(0.0f);
        glm::vec3 regionMax(0.0f);
        [[maybe_unused]] int regionCandidateCount = 0;
        for (size_t i = regionBegin; i < regionEnd; ++i) {
            ChunkRenderColumnCache& column = chunkRenderColumns[i];
            m_terrainCache->refreshChunkRenderColumnCache(column);
            if (!column.columnHasBounds) {
                continue;
            }
            expandBounds(regionMin, regionMax, regionHasBounds, column.columnBoundsMin, column.columnBoundsMax);
            regionCandidateCount += column.renderableCount;
        }

        if (!regionHasBounds) {
            regionBegin = regionEnd;
            continue;
        }

        if (!boundsWithinCameraDistance(regionMin, regionMax)) {
            regionBegin = regionEnd;
            continue;
        }
        if (!boundsVisibleToExtraCuller(regionMin, regionMax)) {
            regionBegin = regionEnd;
            continue;
        }

#ifdef MECRAFT_DEBUG
        ++m_regionTestsThisFrame;
        FrustumPlane culledPlane = FrustumPlane::Count;
        if (frustumCull &&
            !isChunkInFrustum(regionMin, regionMax, m_chunkCullingDebugEnabled ? &culledPlane : nullptr)) {
            if (m_chunkCullingDebugEnabled) {
                recordChunkCull(culledPlane, regionCandidateCount);
            }
            regionBegin = regionEnd;
            continue;
        }
        ++m_regionPassedThisFrame;
#else
        if (frustumCull && !isChunkInFrustum(regionMin, regionMax)) {
            regionBegin = regionEnd;
            continue;
        }
#endif

        for (size_t i = regionBegin; i < regionEnd; ++i) {
            ChunkRenderColumnCache& column = chunkRenderColumns[i];
            if (column.chunk == nullptr || !column.columnHasBounds) {
                continue;
            }

            [[maybe_unused]] const int columnCandidateCount = column.renderableCount;

            if (!boundsWithinCameraDistance(column.columnBoundsMin, column.columnBoundsMax)) {
                continue;
            }
            if (!boundsVisibleToExtraCuller(column.columnBoundsMin, column.columnBoundsMax)) {
                continue;
            }

#ifdef MECRAFT_DEBUG
            ++m_columnTestsThisFrame;
            FrustumPlane culledPlane = FrustumPlane::Count;
            if (frustumCull && !isChunkInFrustum(column.columnBoundsMin, column.columnBoundsMax,
                                                 m_chunkCullingDebugEnabled ? &culledPlane : nullptr)) {
                if (m_chunkCullingDebugEnabled) {
                    recordChunkCull(culledPlane, columnCandidateCount);
                }
                continue;
            }
            ++m_columnPassedThisFrame;
#else
            if (frustumCull && !isChunkInFrustum(column.columnBoundsMin, column.columnBoundsMax)) {
                continue;
            }
#endif

            const float cutoutLimitBlocks = m_cutoutRenderDistanceChunks * static_cast<float>(Chunk::SIZE_X);
            const float cutoutLimitSq = cutoutLimitBlocks * cutoutLimitBlocks;
            for (int r = 0; r < column.renderableCount; ++r) {
                const int scy = static_cast<int>(column.renderableScys[static_cast<size_t>(r)]);
                const WorldGpuMesh& mesh = column.subChunkMeshes[scy];

#ifdef MECRAFT_DEBUG
                ++m_mdiSubChunkTestsThisFrame;
                ++m_chunkTestsThisFrame;
#endif
                const glm::vec3& boundsMin = column.subChunkBoundsMin[scy];
                const glm::vec3& boundsMax = column.subChunkBoundsMax[scy];
                if (!boundsWithinCameraDistance(boundsMin, boundsMax)) {
                    continue;
                }
                if (!boundsVisibleToExtraCuller(boundsMin, boundsMax)) {
                    continue;
                }
#ifdef MECRAFT_DEBUG
                FrustumPlane subChunkCulledPlane = FrustumPlane::Count;
                if (frustumCull && !isChunkInFrustum(boundsMin, boundsMax,
                                                     m_chunkCullingDebugEnabled ? &subChunkCulledPlane : nullptr)) {
                    ++m_mdiSubChunksCulledThisFrame;
                    if (m_chunkCullingDebugEnabled) {
                        recordChunkCull(subChunkCulledPlane, 1);
                    }
                    continue;
                }
                ++m_chunkPassedThisFrame;
#else
                if (frustumCull && !isChunkInFrustum(boundsMin, boundsMax)) {
                    continue;
                }
#endif

                if (mesh.opaque.vertexCount > 0) {
                    m_worldRenderBuffer->addOpaque(mesh.opaque);
                }
                if (mesh.cutout.vertexCount > 0) {
                    m_worldRenderBuffer->addCutout(mesh.cutout);
                }
                if (mesh.cutoutDistance.vertexCount > 0) {
                    const glm::vec3 sectionCenter = (boundsMin + boundsMax) * 0.5f;
                    const glm::vec2 toCameraXZ(sectionCenter.x - m_cameraPos.x, sectionCenter.z - m_cameraPos.z);
                    const float distanceSq = glm::dot(toCameraXZ, toCameraXZ);
#ifdef MECRAFT_DEBUG
                    ++m_cutoutCandidatesThisFrame;
#endif
                    if (!m_cutoutDistanceLimitEnabled || distanceSq <= cutoutLimitSq) {
                        m_worldRenderBuffer->addCutout(mesh.cutoutDistance);
                    }
#ifdef MECRAFT_DEBUG
                    else {
                        ++m_cutoutSkippedByDistanceThisFrame;
                    }
#endif
                }
                if (mesh.transparent.vertexCount > 0) {
                    const glm::vec3 sectionCenter = (boundsMin + boundsMax) * 0.5f;
                    const glm::vec3 toCamera = sectionCenter - m_cameraPos;
                    m_terrainCache->addTransparentBatch(mesh.transparent, glm::dot(toCamera, toCamera),
                                                        TransparentBatchKind::Generic);
                }
                if (mesh.water.vertexCount > 0) {
                    const glm::vec3 sectionCenter = (boundsMin + boundsMax) * 0.5f;
                    const glm::vec3 toCamera = sectionCenter - m_cameraPos;
                    m_terrainCache->addTransparentBatch(mesh.water, glm::dot(toCamera, toCamera),
                                                        TransparentBatchKind::Water);
                }
            }
        }

        regionBegin = regionEnd;
    }
}

void TerrainRenderer::collectShadowChunks(const IWorldView& worldView, const glm::vec3& cameraPos,
                                          float maxShadowDistance, shadow::ShadowCasterCuller* shadowCuller,
                                          const std::array<CascadeAabbCuller, 4>& cascadeCullers,
                                          std::array<std::vector<GpuMeshRange>, 4>& outOpaqueRanges,
                                          std::array<std::vector<GpuMeshRange>, 4>& outCutoutRanges,
                                          std::array<std::vector<GpuMeshRange>, 4>& outTransparentRanges,
                                          const int transparentCascadeCount) {
    resetDebugCounters();
    m_terrainCache->syncChunkRenderColumns(worldView);
    std::vector<ChunkRenderColumnCache>& chunkRenderColumns = m_terrainCache->chunkRenderColumns();
    if (chunkRenderColumns.empty()) {
        return;
    }

    const bool distanceCull = maxShadowDistance > 0.0f || shadowCuller != nullptr;
    const float maxCameraDistanceSq = maxShadowDistance * maxShadowDistance;
    const float cutoutLimitBlocks = m_cutoutRenderDistanceChunks * static_cast<float>(Chunk::SIZE_X);
    const float cutoutLimitSq = cutoutLimitBlocks * cutoutLimitBlocks;
    const int clampedTransparentCascades = std::clamp(transparentCascadeCount, 0, 4);

    auto boundsWithinCameraDistance = [&](const glm::vec3& boundsMin, const glm::vec3& boundsMax) {
        if (!distanceCull) {
            return true;
        }
        if (shadowCuller) {
            const bool visible = shadowCuller->isAabbVisible(boundsMin, boundsMax);
            if (visible) {
                const glm::vec3 center = (boundsMin + boundsMax) * 0.5f;
                const glm::vec3 delta = center - cameraPos;
                shadowCuller->recordVisibleDistanceSq(glm::dot(delta, delta));
            } else {
                shadowCuller->recordCulled();
            }
            return visible;
        }
        const float clampedX = std::clamp(cameraPos.x, boundsMin.x, boundsMax.x);
        const float clampedZ = std::clamp(cameraPos.z, boundsMin.z, boundsMax.z);
        const float dx = clampedX - cameraPos.x;
        const float dz = clampedZ - cameraPos.z;
        return dx * dx + dz * dz <= maxCameraDistanceSq;
    };

    size_t regionBegin = 0;
    while (regionBegin < chunkRenderColumns.size()) {
        size_t regionEnd = regionBegin + 1;
        const ChunkRenderColumnCache& regionFirst = chunkRenderColumns[regionBegin];
        while (regionEnd < chunkRenderColumns.size()) {
            const ChunkRenderColumnCache& candidate = chunkRenderColumns[regionEnd];
            if (candidate.regionX != regionFirst.regionX || candidate.regionZ != regionFirst.regionZ) {
                break;
            }
            ++regionEnd;
        }

        bool regionHasBounds = false;
        glm::vec3 regionMin(0.0f);
        glm::vec3 regionMax(0.0f);
        for (size_t i = regionBegin; i < regionEnd; ++i) {
            ChunkRenderColumnCache& column = chunkRenderColumns[i];
            m_terrainCache->refreshChunkRenderColumnCache(column);
            if (!column.columnHasBounds) {
                continue;
            }
            expandBounds(regionMin, regionMax, regionHasBounds, column.columnBoundsMin, column.columnBoundsMax);
        }

        if (!regionHasBounds) {
            regionBegin = regionEnd;
            continue;
        }

        if (!boundsWithinCameraDistance(regionMin, regionMax)) {
            regionBegin = regionEnd;
            continue;
        }
        const unsigned int regionCascadeMask = buildCascadeVisibilityMask(regionMin, regionMax, cascadeCullers);
        if (regionCascadeMask == 0) {
            regionBegin = regionEnd;
            continue;
        }

        for (size_t i = regionBegin; i < regionEnd; ++i) {
            ChunkRenderColumnCache& column = chunkRenderColumns[i];
            if (column.chunk == nullptr || !column.columnHasBounds || column.renderableCount == 0) {
                continue;
            }

            if (!boundsWithinCameraDistance(column.columnBoundsMin, column.columnBoundsMax)) {
                continue;
            }
            const unsigned int columnCascadeMask = buildCascadeVisibilityMask(
                column.columnBoundsMin, column.columnBoundsMax, cascadeCullers, regionCascadeMask);
            if (columnCascadeMask == 0) {
                continue;
            }

            const bool columnFullyInsideBox =
                shadowCuller != nullptr && shadowCuller->isAabbFullyInside(column.columnBoundsMin, column.columnBoundsMax);

            for (int r = 0; r < column.renderableCount; ++r) {
                const int scy = static_cast<int>(column.renderableScys[static_cast<size_t>(r)]);
                const WorldGpuMesh& mesh = column.subChunkMeshes[scy];
                const glm::vec3& boundsMin = column.subChunkBoundsMin[scy];
                const glm::vec3& boundsMax = column.subChunkBoundsMax[scy];

                if (columnFullyInsideBox) {
                    const glm::vec3 center = (boundsMin + boundsMax) * 0.5f;
                    const glm::vec3 delta = center - cameraPos;
                    shadowCuller->recordVisibleDistanceSq(glm::dot(delta, delta));
                } else if (!boundsWithinCameraDistance(boundsMin, boundsMax)) {
                    continue;
                }

                const unsigned int cascadeMask =
                    buildCascadeVisibilityMask(boundsMin, boundsMax, cascadeCullers, columnCascadeMask);
                if (cascadeMask == 0) {
                    continue;
                }

                bool cutoutDistanceVisible = false;
                if (mesh.cutoutDistance.vertexCount > 0) {
                    if (!m_cutoutDistanceLimitEnabled) {
                        cutoutDistanceVisible = true;
                    } else {
                        const glm::vec3 sectionCenter = (boundsMin + boundsMax) * 0.5f;
                        const float dx = sectionCenter.x - cameraPos.x;
                        const float dz = sectionCenter.z - cameraPos.z;
                        cutoutDistanceVisible = (dx * dx + dz * dz) <= cutoutLimitSq;
                    }
                }

                // Bin to cascades from the visibility mask computed for this sub-chunk.
                for (int c = 0; c < 4; ++c) {
                    const unsigned int bit = 1u << c;
                    if ((columnCascadeMask & bit) == 0) {
                        continue;
                    }
                    if ((cascadeMask & bit) != 0) {
                        cascadeCullers[c].visibleCount++;
                        if (mesh.opaque.vertexCount > 0) {
                            outOpaqueRanges[c].push_back(mesh.opaque);
                        }
                        if (mesh.cutout.vertexCount > 0) {
                            outCutoutRanges[c].push_back(mesh.cutout);
                        }
                        if (cutoutDistanceVisible) {
                            outCutoutRanges[c].push_back(mesh.cutoutDistance);
                        }
                        if (c < clampedTransparentCascades) {
                            if (mesh.transparent.vertexCount > 0) {
                                outTransparentRanges[c].push_back(mesh.transparent);
                            }
                            if (mesh.water.vertexCount > 0) {
                                outTransparentRanges[c].push_back(mesh.water);
                            }
                        }
                    } else {
                        cascadeCullers[c].culledCount++;
                    }
                }
            }
        }

        regionBegin = regionEnd;
    }
}

void TerrainRenderer::collectLocalShadowChunks(const IWorldView& worldView,
                                               const std::vector<LocalShadowCullVolume>& volumes,
                                               std::vector<LocalShadowChunkRanges>& ranges) {
    ranges.clear();
    ranges.resize(volumes.size());
    if (volumes.empty()) {
        return;
    }

    m_terrainCache->syncChunkRenderColumns(worldView);
    std::vector<ChunkRenderColumnCache>& columns = m_terrainCache->chunkRenderColumns();
    if (columns.empty()) {
        return;
    }

    // Sign every logical sub-chunk in the light volume, including meshes that
    // are still waiting for GPU upload. The resident flag and allocation
    // fingerprint then force a cached page to refresh when async meshing
    // publishes the real ranges on a later frame.
    for (const ChunkRenderColumnCache& column : columns) {
        if (column.chunk == nullptr) {
            continue;
        }
        for (int sectionY = 0; sectionY < Chunk::NUM_SUB_CHUNKS; ++sectionY) {
            const SubChunk* subChunk = column.chunk->getSubChunk(sectionY);
            if (subChunk == nullptr) {
                continue;
            }
            const int yBase = sectionY * SubChunk::SIZE;
            const glm::vec3 boundsMin = column.worldOffset + glm::vec3(0.0f, static_cast<float>(yBase), 0.0f);
            const glm::vec3 boundsMax = column.worldOffset +
                                        glm::vec3(static_cast<float>(Chunk::SIZE_X),
                                                  static_cast<float>(yBase + SubChunk::SIZE),
                                                  static_cast<float>(Chunk::SIZE_Z));
            const SubChunkMesh& mesh = subChunk->getMesh();
            for (size_t lightIndex = 0u; lightIndex < volumes.size(); ++lightIndex) {
                if (!localShadowVolumeIntersectsAabb(volumes[lightIndex], boundsMin, boundsMax)) {
                    continue;
                }
                LocalShadowChunkRanges& output = ranges[lightIndex];
                output.geometrySignature = renderer::contracts::extendLocalShadowGeometrySignature(
                    output.geometrySignature, column.chunkKey, static_cast<uint32_t>(sectionY),
                    column.chunk->getSubChunkMeshRevision(sectionY), mesh.metadataFingerprint, mesh.inGlobalPool);
            }
        }
    }

    std::vector<uint8_t> regionVisible(volumes.size());
    std::vector<uint8_t> columnVisible(volumes.size());
    size_t regionBegin = 0u;
    while (regionBegin < columns.size()) {
        size_t regionEnd = regionBegin + 1u;
        const ChunkRenderColumnCache& regionFirst = columns[regionBegin];
        while (regionEnd < columns.size() && columns[regionEnd].regionX == regionFirst.regionX &&
               columns[regionEnd].regionZ == regionFirst.regionZ) {
            ++regionEnd;
        }

        bool regionHasBounds = false;
        glm::vec3 regionMin(0.0f);
        glm::vec3 regionMax(0.0f);
        for (size_t index = regionBegin; index < regionEnd; ++index) {
            ChunkRenderColumnCache& column = columns[index];
            m_terrainCache->refreshChunkRenderColumnCache(column);
            if (column.columnHasBounds) {
                expandBounds(regionMin, regionMax, regionHasBounds, column.columnBoundsMin, column.columnBoundsMax);
            }
        }
        if (!regionHasBounds) {
            regionBegin = regionEnd;
            continue;
        }

        bool anyRegionVisible = false;
        for (size_t lightIndex = 0u; lightIndex < volumes.size(); ++lightIndex) {
            regionVisible[lightIndex] =
                static_cast<uint8_t>(localShadowVolumeIntersectsAabb(volumes[lightIndex], regionMin, regionMax));
            anyRegionVisible = anyRegionVisible || regionVisible[lightIndex] != 0u;
        }
        if (!anyRegionVisible) {
            regionBegin = regionEnd;
            continue;
        }

        for (size_t index = regionBegin; index < regionEnd; ++index) {
            ChunkRenderColumnCache& column = columns[index];
            if (column.chunk == nullptr || !column.columnHasBounds) {
                continue;
            }
            bool anyColumnVisible = false;
            for (size_t lightIndex = 0u; lightIndex < volumes.size(); ++lightIndex) {
                columnVisible[lightIndex] =
                    static_cast<uint8_t>(regionVisible[lightIndex] != 0u &&
                                         localShadowVolumeIntersectsAabb(volumes[lightIndex], column.columnBoundsMin,
                                                                         column.columnBoundsMax));
                anyColumnVisible = anyColumnVisible || columnVisible[lightIndex] != 0u;
            }
            if (!anyColumnVisible) {
                continue;
            }

            const glm::vec3 offset = column.worldOffset;
            for (int sectionY = 0; sectionY < Chunk::NUM_SUB_CHUNKS; ++sectionY) {
                const SubChunk* subChunk = column.chunk->getSubChunk(sectionY);
                if (subChunk == nullptr) {
                    continue;
                }
                const SubChunkMesh& mesh = subChunk->getMesh();
                if (!mesh.inGlobalPool || (mesh.opaqueRange.vertexCount == 0u && mesh.cutoutRange.vertexCount == 0u &&
                                           mesh.cutoutDistanceRange.vertexCount == 0u)) {
                    continue;
                }
                const int yBase = sectionY * SubChunk::SIZE;
                const glm::vec3 derivedMin{offset.x, offset.y + static_cast<float>(yBase), offset.z};
                const glm::vec3 derivedMax{offset.x + static_cast<float>(Chunk::SIZE_X),
                                           offset.y + static_cast<float>(yBase + SubChunk::SIZE),
                                           offset.z + static_cast<float>(Chunk::SIZE_Z)};
                const glm::vec3 boundsMin = mesh.hasBounds ? mesh.boundsMin : derivedMin;
                const glm::vec3 boundsMax = mesh.hasBounds ? mesh.boundsMax : derivedMax;

                for (size_t lightIndex = 0u; lightIndex < volumes.size(); ++lightIndex) {
                    if (columnVisible[lightIndex] == 0u ||
                        !localShadowVolumeIntersectsAabb(volumes[lightIndex], boundsMin, boundsMax)) {
                        continue;
                    }
                    LocalShadowChunkRanges& output = ranges[lightIndex];
                    if (mesh.opaqueRange.vertexCount > 0u) {
                        output.opaque.push_back(mesh.opaqueRange);
                    }
                    if (mesh.cutoutRange.vertexCount > 0u) {
                        output.cutout.push_back(mesh.cutoutRange);
                    }
                    if (mesh.cutoutDistanceRange.vertexCount > 0u) {
                        output.cutout.push_back(mesh.cutoutDistanceRange);
                    }
                }
            }
        }
        regionBegin = regionEnd;
    }
}

uint64_t TerrainRenderer::localShadowGeometryRevision() const {
    return m_terrainCache != nullptr ? m_terrainCache->localShadowGeometryRevision() : 0u;
}

// ============================================================================
// Transparent batch management
// ============================================================================

void TerrainRenderer::syncTransparentBatches() {
    // Transparent batches are accumulated in TerrainRenderCache during traversal.
    // This method is a no-op in the extracted design — callers read directly from cache.
    // Kept for API symmetry with Renderer.
}

void TerrainRenderer::clearTransparentBatches() {
    m_terrainCache->clearTransparentBatches();
}

const std::vector<DrawBatchEntry>& TerrainRenderer::transparentBatches() const {
    return m_terrainCache->deferredTransparentBatch();
}

const TransparentPassPlan& TerrainRenderer::transparentPassPlan() const {
    return m_terrainCache->transparentPassPlan();
}

const std::vector<ChunkRenderColumnCache>& TerrainRenderer::chunkRenderColumns() const {
    return m_terrainCache->chunkRenderColumns();
}
