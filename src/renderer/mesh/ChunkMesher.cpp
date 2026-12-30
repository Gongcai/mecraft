#include "ChunkMesher.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/vec2.hpp>

#include "MeshBuilderRegistry.h"
#include "../../world/fluid/FluidFlow.h"
#include "../../world/block/BlockModelRegistry.h"
#include "../../world/block/BlockStateRegistry.h"
#include "../../world/fluid/FluidState.h"
#include "../../world/block/PropIndices.h"
#include "../../world/redstone/WireFaceGeometry.h"
#include "../../world/IWorldView.h"
#include "../../world/World.h"

#if defined(_MSC_VER)
#define MECRAFT_FORCEINLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define MECRAFT_FORCEINLINE inline __attribute__((always_inline))
#else
#define MECRAFT_FORCEINLINE inline
#endif

namespace {
std::atomic_bool g_debugDisableGreedyMeshing{false};

[[noreturn]] void failChunkMesher(const std::string& message) {
    std::cerr << message << '\n';
    std::abort();
}

struct IVec3 {
    int x;
    int y;
    int z;
};

struct VertexLightData {
    uint8_t ao = 0;
    uint8_t sunLight = 0;
    uint8_t blockLight = 0;
    uint16_t sunKey = 0;
    uint16_t blockKey = 0;
    float sunNormalized = 0.0f;
    float blockNormalized = 0.0f;
};

struct FaceRenderData {
    std::array<VertexLightData, 4> vertices{};
    int tileIndex = 0;
    float layer = 0.0f;
    float animationFrameCount = 1.0f;
    float animationFps = 0.0f;
    float animated = 0.0f;
    bool analyticLightOwnsEmission = false;
    bool flipDiagonal = false;
    uint8_t tintKind = BlockTintKinds::NONE;
    uint8_t tintU = 0;
    uint8_t tintV = 0;
    uint8_t derivativeMaterialId = DerivativeMaterialIds::DEFAULT;
    uint8_t uvQuarterTurns = 0;
};

struct CachedModelFace {
    std::array<glm::vec3, 4> localCorners{};
    std::array<glm::vec2, 4> uv{};
    std::string textureName;
    int transformedFace = 0;
    uint8_t cullfaceBits = 0;
    int8_t tintIndex = -1;
    bool ambientOcclusion = true;
};

struct CachedModelGeometry {
    std::vector<CachedModelFace> faces;
};

struct ModelGeometryCacheKey {
    const BlockModel* model = nullptr;
    uint16_t rotX = 0;
    uint16_t rotY = 0;
    uint16_t rotZ = 0;
    bool uvLock = false;

    bool operator==(const ModelGeometryCacheKey& other) const {
        return model == other.model && rotX == other.rotX && rotY == other.rotY && rotZ == other.rotZ &&
               uvLock == other.uvLock;
    }
};

struct ModelGeometryCacheKeyHash {
    size_t operator()(const ModelGeometryCacheKey& key) const {
        size_t hash = std::hash<const BlockModel*>{}(key.model);
        hash ^= static_cast<size_t>(key.rotX) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        hash ^= static_cast<size_t>(key.rotY) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        hash ^= static_cast<size_t>(key.rotZ) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        hash ^= static_cast<size_t>(key.uvLock ? 1u : 0u) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        return hash;
    }
};

std::mutex g_modelGeometryCacheMutex;
std::unordered_map<ModelGeometryCacheKey, std::shared_ptr<const CachedModelGeometry>, ModelGeometryCacheKeyHash>
    g_modelGeometryCache;

/// Losslessly packed 32-byte key identifying merge-compatible faces without hashing.
struct FaceMergeKey {
    uint64_t w0 = 0;
    uint64_t w1 = 0;
    uint64_t w2 = 0;
    uint64_t w3 = 0;
};

struct FaceCell {
    bool valid = false;
    int x = 0;
    int y = 0;
    int z = 0;
    FaceRenderData renderData{};
    FaceMergeKey key{};
};

constexpr size_t kMaxGreedyPlaneSize = static_cast<size_t>(SubChunk::SIZE) * SubChunk::SIZE;

struct MeshFaceInfo {
    int tileIndex = 0;
    float layer = 0.0f;
    float animationFrameCount = 1.0f;
    float animationFps = 0.0f;
    float animated = 0.0f;
    uint8_t tintKind = BlockTintKinds::NONE;
    uint8_t uvQuarterTurns = 0;
};

enum class MeshCubeClass : uint8_t { Air, Opaque, Transparent, Water, Cutout, CutoutDistance, Other };

struct MeshBlockInfo {
    const BlockDef* def = nullptr;
    std::array<MeshFaceInfo, 6> faces{};
    MeshCubeClass cubeClass = MeshCubeClass::Air;
    bool isSolid = false;
    bool isTransparent = false;
    bool analyticLightOwnsEmission = false;
};

MECRAFT_FORCEINLINE const MeshBlockInfo& getMeshBlockInfo(BlockStateId stateId);

constexpr int FACE_TOP = 0;
constexpr int FACE_BOTTOM = 1;
constexpr int FACE_FRONT = 2;
constexpr int FACE_BACK = 3;
constexpr int FACE_LEFT = 4;
constexpr int FACE_RIGHT = 5;
constexpr float CROSS_BIOME_TINT_MARKER = -1.0f;
constexpr float CROSS_FLOWER_MARKER = -2.0f;
constexpr float kNormalizedQuantizationScale = 180.0f;
constexpr float kAxisAlignedFaceOverlapEpsilon = 1.0f / 1024.0f;

constexpr std::array<IVec3, 6> kFaceNormals = {{{0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {-1, 0, 0}, {1, 0, 0}}};

constexpr std::array<std::array<glm::vec3, 4>, 6> kFaceCorners = {{{{{0, 1, 1}, {1, 1, 1}, {1, 1, 0}, {0, 1, 0}}},
                                                                   {{{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}},
                                                                   {{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}},
                                                                   {{{1, 0, 0}, {0, 0, 0}, {0, 1, 0}, {1, 1, 0}}},
                                                                   {{{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}}},
                                                                   {{{1, 0, 1}, {1, 0, 0}, {1, 1, 0}, {1, 1, 1}}}}};

constexpr std::array<glm::vec3, 4> kCrossQuadA = {
    {{0.1464f, 0.0f, 0.1464f}, {0.8536f, 0.0f, 0.8536f}, {0.8536f, 1.0f, 0.8536f}, {0.1464f, 1.0f, 0.1464f}}};
constexpr std::array<glm::vec3, 4> kCrossQuadB = {
    {{0.8536f, 0.0f, 0.1464f}, {0.1464f, 0.0f, 0.8536f}, {0.1464f, 1.0f, 0.8536f}, {0.8536f, 1.0f, 0.1464f}}};

void resetMeshData(ChunkMeshData& meshData) {
    meshData.opaqueVertices.clear();
    meshData.rayTracingOpaqueVertices.clear();
    meshData.cutoutVertices.clear();
    meshData.cutoutDistanceVertices.clear();
    meshData.transparentVertices.clear();
    meshData.waterVertices.clear();
    meshData.opaqueFaceCountBeforeGreedy = 0;
    meshData.opaqueFaceCountAfterGreedy = 0;
    meshData.transparentFaceCountBeforeGreedy = 0;
    meshData.transparentFaceCountAfterGreedy = 0;
    meshData.opaqueVertexCount = 0;
    meshData.rayTracingGeometryBuilt = false;
    meshData.buildTimeMs = 0.0;
    meshData.hasBounds = false;
    meshData.boundsMin = glm::vec3(0.0f);
    meshData.boundsMax = glm::vec3(0.0f);
}

void reserveDefaultMeshDataCapacity(ChunkMeshData& meshData) {
    meshData.opaqueVertices.reserve(2048);
    meshData.cutoutVertices.reserve(512);
    meshData.cutoutDistanceVertices.reserve(512);
    meshData.transparentVertices.reserve(1024);
}

// Sub-chunk local index (16x16x16)
MECRAFT_FORCEINLINE std::size_t scToIndex(const int x, const int y, const int z) {
    return static_cast<std::size_t>(x) + static_cast<std::size_t>(z) * SubChunk::SIZE +
           static_cast<std::size_t>(y) * SubChunk::SIZE * SubChunk::SIZE;
}

MECRAFT_FORCEINLINE std::size_t haloToIndex(const int x, const int y, const int z) {
    return static_cast<std::size_t>(x + 1) + static_cast<std::size_t>(z + 1) * SC_HALO_SIZE +
           static_cast<std::size_t>(y + 1) * SC_HALO_SIZE * SC_HALO_SIZE;
}

// Border index helpers for sub-chunk borders (16x16 slice)
std::size_t toBorderXZIndex(const int x, const int z) {
    return static_cast<std::size_t>(x) + static_cast<std::size_t>(z) * SubChunk::SIZE;
}

// ======================== Halo block/fluid/light lookup (sub-chunk) ========================

MECRAFT_FORCEINLINE BlockStateId getResolvedBlockSC(const SubChunkMeshingSnapshot& snapshot, int x, int y, int z) {
    if (x < -1 || x > SubChunk::SIZE || y < -1 || y > SubChunk::SIZE || z < -1 || z > SubChunk::SIZE) {
        return NULL_BLOCK_STATE;
    }
    return snapshot.haloBlocks[haloToIndex(x, y, z)];
}

MECRAFT_FORCEINLINE BlockStateId getResolvedFluidSC(const SubChunkMeshingSnapshot& snapshot, int x, int y, int z) {
    if (x < -1 || x > SubChunk::SIZE || y < -1 || y > SubChunk::SIZE || z < -1 || z > SubChunk::SIZE) {
        return NULL_BLOCK_STATE;
    }
    // haloFluidBlocks already stores the resolved effective fluid state (separate
    // waterlogged fluid layer with block-layer fluid fallback) captured once per voxel.
    return snapshot.haloFluidBlocks[haloToIndex(x, y, z)];
}

MECRAFT_FORCEINLINE uint8_t getResolvedLightSC(const SubChunkMeshingSnapshot& snapshot, int x, int y, int z) {
    if (x < -1 || x > SubChunk::SIZE || y < -1 || y > SubChunk::SIZE || z < -1 || z > SubChunk::SIZE) {
        return 0;
    }
    return snapshot.haloLightMap[haloToIndex(x, y, z)];
}

uint8_t getResolvedSunlightSC(const SubChunkMeshingSnapshot& snapshot, int x, int y, int z) {
    return static_cast<uint8_t>((getResolvedLightSC(snapshot, x, y, z) >> 4) & 0x0F);
}

uint8_t getResolvedBlockLightSC(const SubChunkMeshingSnapshot& snapshot, int x, int y, int z) {
    return static_cast<uint8_t>(getResolvedLightSC(snapshot, x, y, z) & 0x0F);
}

// ======================== AO / light computation ========================

MECRAFT_FORCEINLINE uint8_t computeVertexAO(const bool side1, const bool side2, const bool corner) {
    if (side1 && side2) {
        return 0;
    }
    return static_cast<uint8_t>(3 - (static_cast<int>(side1) + static_cast<int>(side2) + static_cast<int>(corner)));
}

MECRAFT_FORCEINLINE bool isSolidForAO(const SubChunkMeshingSnapshot& snapshot, const int x, const int y, const int z) {
    const BlockStateId stateId = getResolvedBlockSC(snapshot, x, y, z);
    return getMeshBlockInfo(stateId).isSolid;
}

MECRAFT_FORCEINLINE uint8_t getSafePackedLightForAO(const SubChunkMeshingSnapshot& snapshot, const int x, const int y,
                                                    const int z, const bool isSolid, const uint8_t basePacked) {
    if (isSolid) {
        return basePacked;
    }
    if (y >= SubChunk::SIZE && snapshot.isTopSection) {
        return 0xF0;
    }
    return getResolvedLightSC(snapshot, x, y, z);
}

MECRAFT_FORCEINLINE float lightToNormalized(const uint8_t level) {
    return static_cast<float>(level) / 15.0f;
}

MECRAFT_FORCEINLINE float computeVertexNormalized(const uint8_t base, const uint8_t s1, const uint8_t s2,
                                                  const uint8_t cn, const bool s1Solid, const bool s2Solid) {
    float avg = 0.0f;
    if (s1Solid && s2Solid) {
        avg = static_cast<float>(base + s1 + s2) / 3.0f;
    } else {
        avg = static_cast<float>(base + s1 + s2 + cn) / 4.0f;
    }
    return avg / 15.0f;
}

MECRAFT_FORCEINLINE uint16_t computeVertexLightKey(const uint8_t base, const uint8_t s1, const uint8_t s2,
                                                   const uint8_t cn, const bool s1Solid, const bool s2Solid) {
    const int sum = s1Solid && s2Solid
                        ? static_cast<int>(base) + static_cast<int>(s1) + static_cast<int>(s2)
                        : static_cast<int>(base) + static_cast<int>(s1) + static_cast<int>(s2) + static_cast<int>(cn);
    const int denominator = s1Solid && s2Solid ? 45 : 60;
    return static_cast<uint16_t>((sum * static_cast<int>(kNormalizedQuantizationScale) + denominator / 2) /
                                 denominator);
}

void computeTintMapPosition(const SubChunkMeshingSnapshot& snapshot, const int x, const int z, uint8_t& outU,
                            uint8_t& outV) {
    const int worldX = snapshot.worldOffsetX + x;
    const int worldZ = snapshot.worldOffsetZ + z;
    double temperature = 0.70;
    double moisture = 0.65;

    if (snapshot.worldView != nullptr) {
        switch (snapshot.worldView->getBiome(worldX, worldZ)) {
        case TerrainBiome::Arid:
            temperature = 0.95;
            moisture = 0.18;
            break;
        case TerrainBiome::Mountain:
            temperature = 0.55;
            moisture = 0.50;
            break;
        case TerrainBiome::HighMountain:
            temperature = 0.35;
            moisture = 0.40;
            break;
        case TerrainBiome::Temperate:
        default:
            temperature = 0.70;
            moisture = 0.65;
            break;
        }

        const double detail =
            std::sin(static_cast<double>(worldX) * 0.071 + static_cast<double>(worldZ) * 0.043) * 0.035;
        temperature = std::clamp(temperature + detail, 0.0, 1.0);
        moisture = std::clamp(moisture - detail, 0.0, 1.0);
    }

    outU = static_cast<uint8_t>(std::lround((1.0 - temperature) * 255.0));
    outV = static_cast<uint8_t>(std::lround((1.0 - moisture * temperature) * 255.0));
}

std::array<VertexLightData, 4> computeFaceVertexData(const SubChunkMeshingSnapshot& snapshot, const int x, const int y,
                                                     const int z, const int face) {
    const int nx = kFaceNormals[face].x;
    const int ny = kFaceNormals[face].y;
    const int nz = kFaceNormals[face].z;

    const int bx = x + nx;
    const int by = y + ny;
    const int bz = z + nz;

    int a0 = 0;
    int a1 = 0;
    if (ny != 0) {
        a0 = 0;
        a1 = 2;
    } else if (nz != 0) {
        a0 = 0;
        a1 = 1;
    } else {
        a0 = 2;
        a1 = 1;
    }

    std::array<VertexLightData, 4> data{};
    const uint8_t basePacked = getResolvedLightSC(snapshot, bx, by, bz);
    const uint8_t baseSun = static_cast<uint8_t>((basePacked >> 4) & 0x0F);
    const uint8_t baseBlock = static_cast<uint8_t>(basePacked & 0x0F);

    // Pre-sample the 4 shared edge neighbors once instead of twice across the 4 corners.
    bool edge0Solid[2];
    uint8_t edge0Packed[2];
    bool edge1Solid[2];
    uint8_t edge1Packed[2];
    for (int s = 0; s < 2; ++s) {
        const int delta = (s == 0) ? -1 : 1;
        int e0[3] = {bx, by, bz};
        e0[a0] += delta;
        edge0Solid[s] = isSolidForAO(snapshot, e0[0], e0[1], e0[2]);
        edge0Packed[s] = getSafePackedLightForAO(snapshot, e0[0], e0[1], e0[2], edge0Solid[s], basePacked);

        int e1[3] = {bx, by, bz};
        e1[a1] += delta;
        edge1Solid[s] = isSolidForAO(snapshot, e1[0], e1[1], e1[2]);
        edge1Packed[s] = getSafePackedLightForAO(snapshot, e1[0], e1[1], e1[2], edge1Solid[s], basePacked);
    }

    for (int i = 0; i < 4; ++i) {
        const glm::vec3 corner = kFaceCorners[face][i];
        const int idx0 = (corner[static_cast<size_t>(a0)] > 0.5f) ? 1 : 0;
        const int idx1 = (corner[static_cast<size_t>(a1)] > 0.5f) ? 1 : 0;

        const bool side1 = edge0Solid[idx0];
        const bool side2 = edge1Solid[idx1];
        const uint8_t s1Packed = edge0Packed[idx0];
        const uint8_t s2Packed = edge1Packed[idx1];

        const uint8_t s1Sun = static_cast<uint8_t>((s1Packed >> 4) & 0x0F);
        const uint8_t s2Sun = static_cast<uint8_t>((s2Packed >> 4) & 0x0F);
        const uint8_t s1Block = static_cast<uint8_t>(s1Packed & 0x0F);
        const uint8_t s2Block = static_cast<uint8_t>(s2Packed & 0x0F);

        if (side1 && side2) {
            data[i].ao = 0;
            data[i].sunLight = static_cast<uint8_t>((baseSun + s1Sun + s2Sun) / 3);
            data[i].blockLight = static_cast<uint8_t>((baseBlock + s1Block + s2Block) / 3);
            data[i].sunNormalized = computeVertexNormalized(baseSun, s1Sun, s2Sun, 0, true, true);
            data[i].blockNormalized = computeVertexNormalized(baseBlock, s1Block, s2Block, 0, true, true);
            data[i].sunKey = computeVertexLightKey(baseSun, s1Sun, s2Sun, 0, true, true);
            data[i].blockKey = computeVertexLightKey(baseBlock, s1Block, s2Block, 0, true, true);
            continue;
        }

        int cn[3] = {bx, by, bz};
        cn[a0] += (idx0 == 1) ? 1 : -1;
        cn[a1] += (idx1 == 1) ? 1 : -1;
        const bool cornerSolid = isSolidForAO(snapshot, cn[0], cn[1], cn[2]);
        const uint8_t cnPacked = getSafePackedLightForAO(snapshot, cn[0], cn[1], cn[2], cornerSolid, basePacked);
        const uint8_t cnSun = static_cast<uint8_t>((cnPacked >> 4) & 0x0F);
        const uint8_t cnBlock = static_cast<uint8_t>(cnPacked & 0x0F);

        data[i].ao = computeVertexAO(side1, side2, cornerSolid);
        data[i].sunLight = static_cast<uint8_t>((baseSun + s1Sun + s2Sun + cnSun) / 4);
        data[i].blockLight = static_cast<uint8_t>((baseBlock + s1Block + s2Block + cnBlock) / 4);
        data[i].sunNormalized = computeVertexNormalized(baseSun, s1Sun, s2Sun, cnSun, side1, side2);
        data[i].blockNormalized = computeVertexNormalized(baseBlock, s1Block, s2Block, cnBlock, side1, side2);
        data[i].sunKey = computeVertexLightKey(baseSun, s1Sun, s2Sun, cnSun, side1, side2);
        data[i].blockKey = computeVertexLightKey(baseBlock, s1Block, s2Block, cnBlock, side1, side2);
    }

    return data;
}

const AnimatedTextureRef& getFaceTextureRef(const StateTextureIndices& textures, const int face) {
    switch (face) {
    case FACE_TOP: return textures.faceTop;
    case FACE_BOTTOM: return textures.faceBottom;
    case FACE_FRONT: return textures.faceFront;
    case FACE_BACK: return textures.faceBack;
    case FACE_LEFT: return textures.faceLeft;
    case FACE_RIGHT: return textures.faceRight;
    default: return textures.faceTop;
    }
}

uint8_t getFaceUvQuarterTurns(const BlockStateId stateId, const int face) {
    if (PropIndices::AXIS == PropIndices::INVALID) {
        return 0;
    }

    const uint16_t axisValue = BlockStateRegistry::getPropertyIndex(stateId, PropIndices::AXIS);
    if (axisValue == PropIndices::INVALID) {
        return 0;
    }

    if (axisValue == PropIndices::AXIS_X) {
        switch (face) {
        case FACE_TOP:
        case FACE_BOTTOM:
        case FACE_FRONT:
        case FACE_BACK: return 1;
        default: return 0;
        }
    }

    if (axisValue == PropIndices::AXIS_Z) {
        switch (face) {
        case FACE_LEFT:
        case FACE_RIGHT: return 1;
        default: return 0;
        }
    }

    return 0;
}

MeshFaceInfo buildMeshFaceInfo(const BlockStateId stateId, const int face) {
    const StateTextureIndices& textures = BlockStateRegistry::getStateTextures(stateId);
    const AnimatedTextureRef& faceTexture = getFaceTextureRef(textures, face);

    MeshFaceInfo info;
    info.tileIndex = std::max(0, faceTexture.firstLayer);
    info.layer = static_cast<float>(faceTexture.firstLayer);
    info.animationFrameCount = static_cast<float>(std::max<uint16_t>(1, faceTexture.frameCount));
    info.animationFps = faceTexture.isAnimated ? faceTexture.fps : 0.0f;
    info.animated = faceTexture.isAnimated ? 1.0f : 0.0f;
    info.tintKind = blockTintKindFromBiomeTint(faceTexture.tint);
    info.uvQuarterTurns = getFaceUvQuarterTurns(stateId, face);
    return info;
}

FaceRenderData buildFaceRenderData(const SubChunkMeshingSnapshot& snapshot, const BlockDef& def,
                                   const MeshBlockInfo& info, const int x, const int y, const int z,
                                   const int face) {
    FaceRenderData renderData;
    const MeshFaceInfo& faceInfo = info.faces[static_cast<size_t>(face)];
    renderData.tileIndex = faceInfo.tileIndex;
    renderData.layer = faceInfo.layer;
    renderData.animationFrameCount = faceInfo.animationFrameCount;
    renderData.animationFps = faceInfo.animationFps;
    renderData.animated = faceInfo.animated;
    renderData.analyticLightOwnsEmission = info.analyticLightOwnsEmission;
    renderData.tintKind =
        faceInfo.tintKind != BlockTintKinds::NONE ? faceInfo.tintKind : blockTintKindFromBiomeTint(def.biomeTint);
    renderData.derivativeMaterialId = def.derivativeMaterialId;
    if (renderData.tintKind != BlockTintKinds::NONE) {
        computeTintMapPosition(snapshot, x, z, renderData.tintU, renderData.tintV);
    }
    renderData.vertices = computeFaceVertexData(snapshot, x, y, z, face);
    renderData.uvQuarterTurns = faceInfo.uvQuarterTurns;

    int metric02 = 0;
    int metric13 = 0;
    for (const int index : {0, 2}) {
        metric02 += renderData.vertices[index].ao;
        metric02 += renderData.vertices[index].sunLight;
        metric02 += renderData.vertices[index].blockLight;
    }
    for (const int index : {1, 3}) {
        metric13 += renderData.vertices[index].ao;
        metric13 += renderData.vertices[index].sunLight;
        metric13 += renderData.vertices[index].blockLight;
    }
    renderData.flipDiagonal = metric02 < metric13;
    return renderData;
}

FaceRenderData buildFaceRenderData(const SubChunkMeshingSnapshot& snapshot, const BlockStateId stateId,
                                   const BlockDef& def, const int x, const int y, const int z, const int face) {
    return buildFaceRenderData(snapshot, def, getMeshBlockInfo(stateId), x, y, z, face);
}

MECRAFT_FORCEINLINE FaceMergeKey buildFaceMergeKey(const BlockStateId stateId, const FaceRenderData& renderData) {
    FaceMergeKey key;
    key.w0 = (static_cast<uint64_t>(stateId.registryIndex()) << 32u) |
             static_cast<uint64_t>(static_cast<uint32_t>(renderData.tileIndex));
    const uint64_t aoPacked = static_cast<uint64_t>(renderData.vertices[0].ao & 0x03u) |
                              (static_cast<uint64_t>(renderData.vertices[1].ao & 0x03u) << 2u) |
                              (static_cast<uint64_t>(renderData.vertices[2].ao & 0x03u) << 4u) |
                              (static_cast<uint64_t>(renderData.vertices[3].ao & 0x03u) << 6u);
    key.w1 = static_cast<uint64_t>(renderData.tintKind) | (static_cast<uint64_t>(renderData.tintU) << 8u) |
             (static_cast<uint64_t>(renderData.tintV) << 16u) |
             (static_cast<uint64_t>(renderData.derivativeMaterialId) << 24u) |
             (static_cast<uint64_t>(renderData.uvQuarterTurns) << 32u) |
             (static_cast<uint64_t>(renderData.flipDiagonal ? 1u : 0u) << 40u) | (aoPacked << 48u);
    key.w2 = static_cast<uint64_t>(renderData.vertices[0].sunKey) |
             (static_cast<uint64_t>(renderData.vertices[1].sunKey) << 16u) |
             (static_cast<uint64_t>(renderData.vertices[2].sunKey) << 32u) |
             (static_cast<uint64_t>(renderData.vertices[3].sunKey) << 48u);
    key.w3 = static_cast<uint64_t>(renderData.vertices[0].blockKey) |
             (static_cast<uint64_t>(renderData.vertices[1].blockKey) << 16u) |
             (static_cast<uint64_t>(renderData.vertices[2].blockKey) << 32u) |
             (static_cast<uint64_t>(renderData.vertices[3].blockKey) << 48u);
    return key;
}

MECRAFT_FORCEINLINE bool sameMergeKey(const FaceMergeKey& lhs, const FaceMergeKey& rhs) {
    return lhs.w0 == rhs.w0 && lhs.w1 == rhs.w1 && lhs.w2 == rhs.w2 && lhs.w3 == rhs.w3;
}

MECRAFT_FORCEINLINE bool samePlaneFaceCell(const FaceCell& lhs, const FaceCell& rhs) {
    return rhs.valid && sameMergeKey(lhs.key, rhs.key);
}

std::vector<MeshBlockInfo> g_meshBlockInfoCache;
std::once_flag g_meshBlockInfoCacheInitFlag;

MeshBlockInfo buildMeshBlockInfo(const BlockStateId stateId) {
    MeshBlockInfo info;
    const BlockID blockId = BlockStateRegistry::getBlockId(stateId);
    const BlockDef& def = BlockRegistry::getFast(blockId);
    info.def = &def;
    info.isSolid = def.isSolid;
    info.isTransparent = def.isTransparent;
    info.analyticLightOwnsEmission = BlockStateRegistry::analyticLightEnabledForState(stateId);
    for (int face = 0; face < 6; ++face) {
        info.faces[static_cast<size_t>(face)] = buildMeshFaceInfo(stateId, face);
    }

    if (stateId == NULL_BLOCK_STATE) {
        info.cubeClass = MeshCubeClass::Air;
    } else if (def.renderShape != BlockRenderShape::Cube) {
        info.cubeClass = MeshCubeClass::Other;
    } else if (def.renderLayer == BlockRenderLayer::Opaque) {
        info.cubeClass = MeshCubeClass::Opaque;
    } else if (def.renderLayer == BlockRenderLayer::Transparent) {
        info.cubeClass = usesWaterRendering(def) ? MeshCubeClass::Water : MeshCubeClass::Transparent;
    } else if (def.renderLayer == BlockRenderLayer::Cutout) {
        info.cubeClass = def.cutoutDistanceCull ? MeshCubeClass::CutoutDistance : MeshCubeClass::Cutout;
    } else {
        info.cubeClass = MeshCubeClass::Other;
    }
    return info;
}

void ensureMeshBlockInfoCache() {
    std::call_once(g_meshBlockInfoCacheInitFlag, []() {
        const std::size_t count = BlockStateRegistry::getStateCount();
        g_meshBlockInfoCache.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            g_meshBlockInfoCache[i] = buildMeshBlockInfo(BlockStateId::fromRegistryIndex(i));
        }
    });
}

MECRAFT_FORCEINLINE const MeshBlockInfo& getMeshBlockInfo(const BlockStateId stateId) {
    return g_meshBlockInfoCache[stateId.registryIndex()];
}

struct SubChunkMeshClassPresence {
    bool hasOpaqueCube = false;
    bool hasTransparentCube = false;
    bool hasWaterCube = false;
    bool hasCutoutCube = false;
    bool hasCutoutDistanceCube = false;
    bool hasCustomBlock = false;
    bool hasFluidLayer = false;
    bool hasAnyWater = false;
};

SubChunkMeshClassPresence scanMeshClassPresence(const SubChunkMeshingSnapshot& snapshot) {
    SubChunkMeshClassPresence presence;
    const bool scanFluidLayer = snapshot.fluidLayerPopulated;
    for (std::size_t i = 0; i < SC_BLOCK_COUNT; ++i) {
        const BlockStateId stateId = snapshot.blocks[i];
        if (stateId != NULL_BLOCK_STATE) {
            switch (getMeshBlockInfo(stateId).cubeClass) {
            case MeshCubeClass::Opaque: presence.hasOpaqueCube = true; break;
            case MeshCubeClass::Transparent: presence.hasTransparentCube = true; break;
            case MeshCubeClass::Water:
                presence.hasWaterCube = true;
                presence.hasAnyWater = true;
                break;
            case MeshCubeClass::Cutout: presence.hasCutoutCube = true; break;
            case MeshCubeClass::CutoutDistance: presence.hasCutoutDistanceCube = true; break;
            case MeshCubeClass::Air:
            case MeshCubeClass::Other: presence.hasCustomBlock = true; break;
            default: break;
            }

            if (!presence.hasAnyWater && FluidState::isWater(stateId)) {
                presence.hasAnyWater = true;
            }
        }

        if (scanFluidLayer) {
            const BlockStateId fluidState = snapshot.fluidBlocks[i];
            if (fluidState != NULL_BLOCK_STATE) {
                presence.hasFluidLayer = true;
                if (FluidState::isWater(fluidState)) {
                    presence.hasAnyWater = true;
                }
            }
        }
    }
    return presence;
}

bool shouldRenderFaceImpl(const SubChunkMeshingSnapshot& snapshot, const int nx, const int ny, const int nz,
                          const BlockStateId currentState, const BlockDef& currentDef) {
    const BlockStateId neighborState = getResolvedBlockSC(snapshot, nx, ny, nz);
    if (currentDef.renderShape == BlockRenderShape::Cube && currentDef.isTransparent && neighborState == currentState) {
        return false;
    }

    if (neighborState == NULL_BLOCK_STATE) {
        return true;
    }

    const MeshBlockInfo& neighborInfo = getMeshBlockInfo(neighborState);

    if (!neighborInfo.isSolid) {
        return true;
    }

    if (neighborInfo.isTransparent) {
        if (!currentDef.isTransparent) {
            return true;
        }
        return neighborState != currentState;
    }

    return false;
}

MECRAFT_FORCEINLINE bool shouldRenderOpaqueCubeFace(const SubChunkMeshingSnapshot& snapshot, const int nx, const int ny,
                                                    const int nz) {
    const BlockStateId neighborState = getResolvedBlockSC(snapshot, nx, ny, nz);
    if (neighborState == NULL_BLOCK_STATE) {
        return true;
    }

    const MeshBlockInfo& neighborInfo = getMeshBlockInfo(neighborState);
    return !neighborInfo.isSolid || neighborInfo.isTransparent;
}

// ======================== Snapshot pool and capture helpers ========================

/// Thread-safe bounded pool for reusing SubChunkMeshingSnapshot buffers across
/// main-thread capture and worker-thread meshing without per-job heap churn.
struct SubChunkSnapshotPool {
    static constexpr std::size_t kMaxPooledSnapshots = 128;
    std::mutex mutex;
    std::vector<SubChunkMeshingSnapshot*> freeList;

    ~SubChunkSnapshotPool() {
        for (SubChunkMeshingSnapshot* snapshot : freeList) {
            delete snapshot;
        }
    }
};

const std::shared_ptr<SubChunkSnapshotPool>& getSnapshotPool() {
    static const std::shared_ptr<SubChunkSnapshotPool> pool = std::make_shared<SubChunkSnapshotPool>();
    return pool;
}

/// Acquires a snapshot from the bounded pool (or allocates a new one on miss)
/// with a custom shared_ptr deleter that returns it to the pool when released.
/// @return Shared pointer owning a ready-to-populate snapshot.
SubChunkMeshingSnapshotPtr acquireSnapshotFromPool() {
    const std::shared_ptr<SubChunkSnapshotPool>& pool = getSnapshotPool();
    SubChunkMeshingSnapshot* raw = nullptr;
    {
        std::lock_guard<std::mutex> lock(pool->mutex);
        if (!pool->freeList.empty()) {
            raw = pool->freeList.back();
            pool->freeList.pop_back();
        }
    }

    if (raw == nullptr) {
        raw = new SubChunkMeshingSnapshot();
    }
    raw->wireContainers.clear();
    raw->buildRayTracingGeometry = false;

    std::weak_ptr<SubChunkSnapshotPool> weakPool = pool;
    return SubChunkMeshingSnapshotPtr(raw, [weakPool](SubChunkMeshingSnapshot* snapshot) {
        if (snapshot == nullptr) {
            return;
        }
        if (const std::shared_ptr<SubChunkSnapshotPool> lockedPool = weakPool.lock()) {
            std::lock_guard<std::mutex> lock(lockedPool->mutex);
            if (lockedPool->freeList.size() < SubChunkSnapshotPool::kMaxPooledSnapshots) {
                lockedPool->freeList.push_back(snapshot);
                return;
            }
        }
        delete snapshot;
    });
}

struct HaloChunkNeighbors {
    const Chunk* posX = nullptr;
    const Chunk* negX = nullptr;
    const Chunk* posZ = nullptr;
    const Chunk* negZ = nullptr;
    const Chunk* posXPosZ = nullptr;
    const Chunk* posXNegZ = nullptr;
    const Chunk* negXPosZ = nullptr;
    const Chunk* negXNegZ = nullptr;
};

/// Pre-resolved metadata for sampling one neighbor SubChunk face, edge, or corner
/// without per-voxel bounds checks, sub-chunk lookups, or redundant fluid decoding.
struct SubChunkSampleView {
    const Chunk* chunk = nullptr;
    const SubChunk* sc = nullptr;
    int yBase = 0;
    bool hasFluidLayer = false;
    bool hasBlockFluid = false;
    bool uniformBlock = false;
    BlockStateId singleBlock = NULL_BLOCK_STATE;
    BlockStateId singleBlockFluid = NULL_BLOCK_STATE;
};

MECRAFT_FORCEINLINE uint8_t maxPackedLightComponents(const uint8_t lhs, const uint8_t rhs) {
    const uint8_t sky = std::max(static_cast<uint8_t>((lhs >> 4) & 0x0F), static_cast<uint8_t>((rhs >> 4) & 0x0F));
    const uint8_t block = std::max(static_cast<uint8_t>(lhs & 0x0F), static_cast<uint8_t>(rhs & 0x0F));
    return static_cast<uint8_t>((sky << 4) | block);
}

/// Resolves a neighbor SubChunk pointer and palette fluid presence once per face/edge/corner.
/// @param chunk Source chunk column, or nullptr when unloaded.
/// @param targetScy Sub-chunk Y index to inspect.
/// @return Precomputed sampling view for fast unchecked voxel reads.
SubChunkSampleView makeSubChunkSampleView(const Chunk* chunk, const int targetScy) {
    SubChunkSampleView view;
    if (chunk == nullptr || targetScy < 0 || targetScy >= Chunk::NUM_SUB_CHUNKS) {
        return view;
    }

    view.chunk = chunk;
    view.yBase = targetScy * SubChunk::SIZE;
    view.sc = chunk->getSubChunk(targetScy);
    if (view.sc == nullptr) {
        return view;
    }

    view.hasFluidLayer = view.sc->hasFluidLayer();
    const Palette& palette = view.sc->blockPalette();
    const std::size_t paletteSize = palette.size();
    if (paletteSize == 1) {
        view.uniformBlock = true;
        view.singleBlock = palette.getStateIdUnchecked(0);
        if (FluidState::decode(view.singleBlock).kind != FluidKind::None) {
            view.singleBlockFluid = view.singleBlock;
            view.hasBlockFluid = true;
        }
    } else {
        for (std::size_t index = 0; index < paletteSize; ++index) {
            if (FluidState::decode(palette.getStateIdUnchecked(index)).kind != FluidKind::None) {
                view.hasBlockFluid = true;
                break;
            }
        }
    }
    return view;
}

/// Samples block, effective fluid state, and packed light from a pre-resolved SubChunkSampleView.
/// @param view Pre-resolved neighbor sub-chunk view.
/// @param lx Local X coordinate in [0, SubChunk::SIZE).
/// @param localY Local Y coordinate in [0, SubChunk::SIZE).
/// @param lz Local Z coordinate in [0, SubChunk::SIZE).
/// @param outBlock Receives the voxel's block state.
/// @param outFluid Receives the voxel's effective fluid state (fluid layer or block-layer fluid).
/// @param outLight Receives the voxel's packed light byte.
MECRAFT_FORCEINLINE void sampleVoxelFromView(const SubChunkSampleView& view, const int lx, const int localY,
                                             const int lz, BlockStateId& outBlock, BlockStateId& outFluid,
                                             uint8_t& outLight) {
    if (view.sc == nullptr) {
        outBlock = NULL_BLOCK_STATE;
        outFluid = NULL_BLOCK_STATE;
        outLight = view.chunk != nullptr ? view.chunk->getImplicitPackedLightUnchecked(lx, view.yBase + localY, lz)
                                         : static_cast<uint8_t>(0);
        return;
    }

    const BlockStateId block = view.uniformBlock ? view.singleBlock : view.sc->getBlockUnchecked(lx, localY, lz);
    outBlock = block;
    outLight = view.sc->m_lightMap[SubChunk::toIndex(lx, localY, lz)];

    if (!view.hasFluidLayer && !view.hasBlockFluid) {
        outFluid = NULL_BLOCK_STATE;
        return;
    }

    if (view.hasFluidLayer) {
        const BlockStateId layerFluid = view.sc->getFluidLayerUnchecked(lx, localY, lz);
        if (layerFluid != NULL_BLOCK_STATE) {
            outFluid = layerFluid;
            return;
        }
    }

    if (view.hasBlockFluid) {
        if (view.uniformBlock) {
            outFluid = view.singleBlockFluid;
        } else {
            outFluid = FluidState::decode(block).kind != FluidKind::None ? block : NULL_BLOCK_STATE;
        }
        return;
    }

    outFluid = NULL_BLOCK_STATE;
}

/// Copies the interior 16x16x16 block, fluid, and light arrays into the 18x18x18 halo
/// without re-sampling voxels through Chunk::getBlock/getFluidState/getPackedLight.
/// @param chunk Source chunk column.
/// @param sc Source sub-chunk, or nullptr for an unallocated all-air section.
/// @param yBase Column Y offset of this sub-chunk (scy * 16).
/// @param blockPaletteHasFluid True when at least one block palette entry is a fluid state.
/// @param snapshot Snapshot whose interior blocks/fluidBlocks are populated and whose halo interior is written.
void copyInteriorIntoHalo(const Chunk& chunk, const SubChunk* sc, const int yBase, const bool blockPaletteHasFluid,
                          SubChunkMeshingSnapshot& snapshot) {
    constexpr int S = SubChunk::SIZE;
    if (sc == nullptr) {
        for (int ly = 0; ly < S; ++ly) {
            const int worldY = yBase + ly;
            for (int lz = 0; lz < S; ++lz) {
                const std::size_t haloRow = haloToIndex(0, ly, lz);
                std::fill_n(&snapshot.haloBlocks[haloRow], S, NULL_BLOCK_STATE);
                std::fill_n(&snapshot.haloFluidBlocks[haloRow], S, NULL_BLOCK_STATE);
                if (worldY >= 0 && worldY < Chunk::SIZE_Y) {
                    for (int lx = 0; lx < S; ++lx) {
                        snapshot.haloLightMap[haloRow + static_cast<std::size_t>(lx)] =
                            chunk.getImplicitPackedLightUnchecked(lx, worldY, lz);
                    }
                } else {
                    std::fill_n(&snapshot.haloLightMap[haloRow], S, static_cast<uint8_t>(0));
                }
            }
        }
        return;
    }

    const bool hasFluidLayer = sc->hasFluidLayer();
    const bool uniformBlockFluid = !hasFluidLayer && blockPaletteHasFluid && sc->blockPalette().size() == 1;
    const BlockStateId uniformFluidState = uniformBlockFluid ? snapshot.blocks[0] : NULL_BLOCK_STATE;

    for (int ly = 0; ly < S; ++ly) {
        for (int lz = 0; lz < S; ++lz) {
            const std::size_t scRow = scToIndex(0, ly, lz);
            const std::size_t haloRow = haloToIndex(0, ly, lz);
            std::memcpy(&snapshot.haloBlocks[haloRow], &snapshot.blocks[scRow],
                        static_cast<std::size_t>(S) * sizeof(BlockStateId));
            std::memcpy(&snapshot.haloLightMap[haloRow], &sc->m_lightMap[scRow], static_cast<std::size_t>(S));

            if (!hasFluidLayer && !blockPaletteHasFluid) {
                std::fill_n(&snapshot.haloFluidBlocks[haloRow], S, NULL_BLOCK_STATE);
            } else if (uniformBlockFluid) {
                std::fill_n(&snapshot.haloFluidBlocks[haloRow], S, uniformFluidState);
            } else if (!hasFluidLayer) {
                for (int lx = 0; lx < S; ++lx) {
                    const BlockStateId blockState = snapshot.blocks[scRow + static_cast<std::size_t>(lx)];
                    snapshot.haloFluidBlocks[haloRow + static_cast<std::size_t>(lx)] =
                        FluidState::decode(blockState).kind != FluidKind::None ? blockState : NULL_BLOCK_STATE;
                }
            } else {
                for (int lx = 0; lx < S; ++lx) {
                    const std::size_t offset = static_cast<std::size_t>(lx);
                    const BlockStateId layerFluid = snapshot.fluidBlocks[scRow + offset];
                    if (layerFluid != NULL_BLOCK_STATE) {
                        snapshot.haloFluidBlocks[haloRow + offset] = layerFluid;
                    } else if (blockPaletteHasFluid) {
                        const BlockStateId blockState = snapshot.blocks[scRow + offset];
                        snapshot.haloFluidBlocks[haloRow + offset] =
                            FluidState::decode(blockState).kind != FluidKind::None ? blockState : NULL_BLOCK_STATE;
                    } else {
                        snapshot.haloFluidBlocks[haloRow + offset] = NULL_BLOCK_STATE;
                    }
                }
            }
        }
    }
}

/// Populates only the 1-voxel outer halo shell (1,736 voxels: 2 vertical faces,
/// 4 cardinal sides with vertical edges, and 4 diagonal corner columns) plus the
/// mirrored posXBorder and posYLightBorder slices.
/// Requires copyInteriorIntoHalo() to have already populated the interior cube
/// so missing-neighbor light fallbacks can read directly from haloLightMap.
void captureOuterHaloShell(const Chunk& chunk, const int scy, SubChunkMeshingSnapshot& snapshot,
                           const HaloChunkNeighbors& neighbors) {
    constexpr int S = SubChunk::SIZE;

    // 1. Vertical -Y face (ly = -1, lx in [0..15], lz in [0..15])
    {
        const SubChunkSampleView belowView = makeSubChunkSampleView(&chunk, scy - 1);
        for (int lz = 0; lz < S; ++lz) {
            for (int lx = 0; lx < S; ++lx) {
                const std::size_t haloIdx = haloToIndex(lx, -1, lz);
                sampleVoxelFromView(belowView, lx, S - 1, lz, snapshot.haloBlocks[haloIdx],
                                    snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
            }
        }
    }

    // 2. Vertical +Y face (ly = 16, lx in [0..15], lz in [0..15]) and posYLightBorder mirror
    {
        const SubChunkSampleView aboveView = makeSubChunkSampleView(&chunk, scy + 1);
        for (int lz = 0; lz < S; ++lz) {
            for (int lx = 0; lx < S; ++lx) {
                const std::size_t haloIdx = haloToIndex(lx, S, lz);
                sampleVoxelFromView(aboveView, lx, 0, lz, snapshot.haloBlocks[haloIdx],
                                    snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
                snapshot.posYLightBorder[toBorderXZIndex(lx, lz)] = snapshot.haloLightMap[haloIdx];
            }
        }
    }

    // 3. Cardinal X sides (+X and -X across ly in [-1..16], lz in [0..15])
    auto captureCardinalXSide = [&](const int haloX, const int fallbackX, const int sampleX, const Chunk* neighbor,
                                    const bool writePosXBorder) {
        if (neighbor == nullptr) {
            for (int ly = -1; ly <= S; ++ly) {
                for (int lz = 0; lz < S; ++lz) {
                    const std::size_t haloIdx = haloToIndex(haloX, ly, lz);
                    snapshot.haloBlocks[haloIdx] = NULL_BLOCK_STATE;
                    snapshot.haloFluidBlocks[haloIdx] = NULL_BLOCK_STATE;
                    snapshot.haloLightMap[haloIdx] = snapshot.haloLightMap[haloToIndex(fallbackX, ly, lz)];
                }
            }
            if (writePosXBorder) {
                snapshot.posXBorder.fill(NULL_BLOCK_STATE);
            }
            return;
        }

        const SubChunkSampleView viewBelow = makeSubChunkSampleView(neighbor, scy - 1);
        const SubChunkSampleView viewMid = makeSubChunkSampleView(neighbor, scy);
        const SubChunkSampleView viewAbove = makeSubChunkSampleView(neighbor, scy + 1);

        for (int lz = 0; lz < S; ++lz) {
            const std::size_t haloIdx = haloToIndex(haloX, -1, lz);
            sampleVoxelFromView(viewBelow, sampleX, S - 1, lz, snapshot.haloBlocks[haloIdx],
                                snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
        }
        for (int ly = 0; ly < S; ++ly) {
            for (int lz = 0; lz < S; ++lz) {
                const std::size_t haloIdx = haloToIndex(haloX, ly, lz);
                sampleVoxelFromView(viewMid, sampleX, ly, lz, snapshot.haloBlocks[haloIdx],
                                    snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
                if (writePosXBorder) {
                    snapshot.posXBorder[toBorderXZIndex(ly, lz)] = snapshot.haloBlocks[haloIdx];
                }
            }
        }
        for (int lz = 0; lz < S; ++lz) {
            const std::size_t haloIdx = haloToIndex(haloX, S, lz);
            sampleVoxelFromView(viewAbove, sampleX, 0, lz, snapshot.haloBlocks[haloIdx],
                                snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
        }
    };

    captureCardinalXSide(S, S - 1, 0, neighbors.posX, true);
    captureCardinalXSide(-1, 0, S - 1, neighbors.negX, false);

    // 4. Cardinal Z sides (+Z and -Z across ly in [-1..16], lx in [0..15])
    auto captureCardinalZSide = [&](const int haloZ, const int fallbackZ, const int sampleZ, const Chunk* neighbor) {
        if (neighbor == nullptr) {
            for (int ly = -1; ly <= S; ++ly) {
                for (int lx = 0; lx < S; ++lx) {
                    const std::size_t haloIdx = haloToIndex(lx, ly, haloZ);
                    snapshot.haloBlocks[haloIdx] = NULL_BLOCK_STATE;
                    snapshot.haloFluidBlocks[haloIdx] = NULL_BLOCK_STATE;
                    snapshot.haloLightMap[haloIdx] = snapshot.haloLightMap[haloToIndex(lx, ly, fallbackZ)];
                }
            }
            return;
        }

        const SubChunkSampleView viewBelow = makeSubChunkSampleView(neighbor, scy - 1);
        const SubChunkSampleView viewMid = makeSubChunkSampleView(neighbor, scy);
        const SubChunkSampleView viewAbove = makeSubChunkSampleView(neighbor, scy + 1);

        for (int lx = 0; lx < S; ++lx) {
            const std::size_t haloIdx = haloToIndex(lx, -1, haloZ);
            sampleVoxelFromView(viewBelow, lx, S - 1, sampleZ, snapshot.haloBlocks[haloIdx],
                                snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
        }
        for (int ly = 0; ly < S; ++ly) {
            for (int lx = 0; lx < S; ++lx) {
                const std::size_t haloIdx = haloToIndex(lx, ly, haloZ);
                sampleVoxelFromView(viewMid, lx, ly, sampleZ, snapshot.haloBlocks[haloIdx],
                                    snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
            }
        }
        for (int lx = 0; lx < S; ++lx) {
            const std::size_t haloIdx = haloToIndex(lx, S, haloZ);
            sampleVoxelFromView(viewAbove, lx, 0, sampleZ, snapshot.haloBlocks[haloIdx],
                                snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
        }
    };

    captureCardinalZSide(S, S - 1, 0, neighbors.posZ);
    captureCardinalZSide(-1, 0, S - 1, neighbors.negZ);

    // 5. Four diagonal vertical corner columns across ly in [-1..16]
    auto captureCornerColumn = [&](const int haloX, const int haloZ, const int clampedX, const int clampedZ,
                                   const int sampleX, const int sampleZ, const Chunk* neighbor) {
        if (neighbor == nullptr) {
            for (int ly = -1; ly <= S; ++ly) {
                const std::size_t haloIdx = haloToIndex(haloX, ly, haloZ);
                snapshot.haloBlocks[haloIdx] = NULL_BLOCK_STATE;
                snapshot.haloFluidBlocks[haloIdx] = NULL_BLOCK_STATE;
                uint8_t best = snapshot.haloLightMap[haloToIndex(clampedX, ly, clampedZ)];
                best = maxPackedLightComponents(best, snapshot.haloLightMap[haloToIndex(haloX, ly, clampedZ)]);
                best = maxPackedLightComponents(best, snapshot.haloLightMap[haloToIndex(clampedX, ly, haloZ)]);
                snapshot.haloLightMap[haloIdx] = best;
            }
            return;
        }

        const SubChunkSampleView viewBelow = makeSubChunkSampleView(neighbor, scy - 1);
        const SubChunkSampleView viewMid = makeSubChunkSampleView(neighbor, scy);
        const SubChunkSampleView viewAbove = makeSubChunkSampleView(neighbor, scy + 1);

        {
            const std::size_t haloIdx = haloToIndex(haloX, -1, haloZ);
            sampleVoxelFromView(viewBelow, sampleX, S - 1, sampleZ, snapshot.haloBlocks[haloIdx],
                                snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
        }
        for (int ly = 0; ly < S; ++ly) {
            const std::size_t haloIdx = haloToIndex(haloX, ly, haloZ);
            sampleVoxelFromView(viewMid, sampleX, ly, sampleZ, snapshot.haloBlocks[haloIdx],
                                snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
        }
        {
            const std::size_t haloIdx = haloToIndex(haloX, S, haloZ);
            sampleVoxelFromView(viewAbove, sampleX, 0, sampleZ, snapshot.haloBlocks[haloIdx],
                                snapshot.haloFluidBlocks[haloIdx], snapshot.haloLightMap[haloIdx]);
        }
    };

    captureCornerColumn(S, S, S - 1, S - 1, 0, 0, neighbors.posXPosZ);
    captureCornerColumn(S, -1, S - 1, 0, 0, S - 1, neighbors.posXNegZ);
    captureCornerColumn(-1, S, 0, S - 1, S - 1, 0, neighbors.negXPosZ);
    captureCornerColumn(-1, -1, 0, 0, S - 1, S - 1, neighbors.negXNegZ);
}

// ======================== Face vertex emission ========================

void expandBounds(ChunkMeshData& meshData, const glm::vec3& blockMin, const glm::vec3& blockMax) {
    if (!meshData.hasBounds) {
        meshData.hasBounds = true;
        meshData.boundsMin = blockMin;
        meshData.boundsMax = blockMax;
        return;
    }

    meshData.boundsMin.x = std::min(meshData.boundsMin.x, blockMin.x);
    meshData.boundsMin.y = std::min(meshData.boundsMin.y, blockMin.y);
    meshData.boundsMin.z = std::min(meshData.boundsMin.z, blockMin.z);
    meshData.boundsMax.x = std::max(meshData.boundsMax.x, blockMax.x);
    meshData.boundsMax.y = std::max(meshData.boundsMax.y, blockMax.y);
    meshData.boundsMax.z = std::max(meshData.boundsMax.z, blockMax.z);
}

void appendFaceVertices(std::vector<BlockVertex>& vertices, const std::array<glm::vec3, 4>& corners,
                        const std::array<glm::vec2, 4>& faceUV, const int face, const FaceRenderData& renderData) {
    const float faceFloat = static_cast<float>(face);
    BlockVertex quad[4];
    for (size_t i = 0; i < 4; ++i) {
        quad[i] = makeBlockVertex(corners[i].x, corners[i].y, corners[i].z, faceUV[i].x, faceUV[i].y, faceFloat,
                                  renderData.vertices[i].sunNormalized, renderData.vertices[i].blockNormalized,
                                  static_cast<float>(renderData.vertices[i].ao), renderData.layer,
                                  renderData.animationFrameCount, renderData.animationFps, renderData.animated,
                                  renderData.tintKind, renderData.tintU, renderData.tintV,
                                  renderData.derivativeMaterialId);
        setBlockVertexAnalyticLightOwnsEmission(quad[i], renderData.analyticLightOwnsEmission);
    }

    const size_t base = vertices.size();
    vertices.resize(base + 6u);
    BlockVertex* const dst = vertices.data() + base;
    if (renderData.flipDiagonal) {
        dst[0] = quad[1];
        dst[1] = quad[2];
        dst[2] = quad[3];
        dst[3] = quad[1];
        dst[4] = quad[3];
        dst[5] = quad[0];
    } else {
        dst[0] = quad[0];
        dst[1] = quad[1];
        dst[2] = quad[2];
        dst[3] = quad[0];
        dst[4] = quad[2];
        dst[5] = quad[3];
    }
}

// Greedy meshing corners — coordinates are in sub-chunk local space
std::array<glm::vec3, 4> buildGreedyFaceCorners(const int face, const int x, const int y, const int z, const int width,
                                                const int height) {
    switch (face) {
    case FACE_TOP:
        return {{{static_cast<float>(x), static_cast<float>(y + 1), static_cast<float>(z + height)},
                 {static_cast<float>(x + width), static_cast<float>(y + 1), static_cast<float>(z + height)},
                 {static_cast<float>(x + width), static_cast<float>(y + 1), static_cast<float>(z)},
                 {static_cast<float>(x), static_cast<float>(y + 1), static_cast<float>(z)}}};
    case FACE_BOTTOM:
        return {{{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
                 {static_cast<float>(x + width), static_cast<float>(y), static_cast<float>(z)},
                 {static_cast<float>(x + width), static_cast<float>(y), static_cast<float>(z + height)},
                 {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z + height)}}};
    case FACE_FRONT:
        return {{{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z + 1)},
                 {static_cast<float>(x + width), static_cast<float>(y), static_cast<float>(z + 1)},
                 {static_cast<float>(x + width), static_cast<float>(y + height), static_cast<float>(z + 1)},
                 {static_cast<float>(x), static_cast<float>(y + height), static_cast<float>(z + 1)}}};
    case FACE_BACK:
        return {{{static_cast<float>(x + width), static_cast<float>(y), static_cast<float>(z)},
                 {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
                 {static_cast<float>(x), static_cast<float>(y + height), static_cast<float>(z)},
                 {static_cast<float>(x + width), static_cast<float>(y + height), static_cast<float>(z)}}};
    case FACE_LEFT:
        return {{{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
                 {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z + width)},
                 {static_cast<float>(x), static_cast<float>(y + height), static_cast<float>(z + width)},
                 {static_cast<float>(x), static_cast<float>(y + height), static_cast<float>(z)}}};
    case FACE_RIGHT:
    default:
        return {{{static_cast<float>(x + 1), static_cast<float>(y), static_cast<float>(z + width)},
                 {static_cast<float>(x + 1), static_cast<float>(y), static_cast<float>(z)},
                 {static_cast<float>(x + 1), static_cast<float>(y + height), static_cast<float>(z)},
                 {static_cast<float>(x + 1), static_cast<float>(y + height), static_cast<float>(z + width)}}};
    }
}

void expandAxisAlignedFaceCornersInPlane(std::array<glm::vec3, 4>& corners, const int face) {
    glm::vec3 center(0.0f);
    for (const glm::vec3& corner : corners) {
        center += corner;
    }
    center *= 0.25f;

    const auto expandAxis = [](float& value, const float centerValue) {
        value += (value >= centerValue) ? kAxisAlignedFaceOverlapEpsilon : -kAxisAlignedFaceOverlapEpsilon;
    };

    switch (face) {
    case FACE_TOP:
    case FACE_BOTTOM:
        for (glm::vec3& corner : corners) {
            expandAxis(corner.x, center.x);
            expandAxis(corner.z, center.z);
        }
        break;
    case FACE_FRONT:
    case FACE_BACK:
        for (glm::vec3& corner : corners) {
            expandAxis(corner.x, center.x);
            expandAxis(corner.y, center.y);
        }
        break;
    case FACE_LEFT:
    case FACE_RIGHT:
        for (glm::vec3& corner : corners) {
            expandAxis(corner.y, center.y);
            expandAxis(corner.z, center.z);
        }
        break;
    default: break;
    }
}

std::array<glm::vec2, 4> buildFaceUv(const float width, const float height, const uint8_t quarterTurns) {
    switch (quarterTurns % 4) {
    case 1: return {{{0.0f, 0.0f}, {0.0f, width}, {height, width}, {height, 0.0f}}};
    case 2: return {{{width, height}, {0.0f, height}, {0.0f, 0.0f}, {width, 0.0f}}};
    case 3: return {{{height, width}, {height, 0.0f}, {0.0f, 0.0f}, {0.0f, width}}};
    case 0:
    default: return {{{0.0f, 0.0f}, {width, 0.0f}, {width, height}, {0.0f, height}}};
    }
}

void emitGreedyFace(std::vector<BlockVertex>& vertices, ChunkMeshData& meshData, const FaceCell& cell, const int face,
                    const int width, const int height) {
    std::array<glm::vec3, 4> corners = buildGreedyFaceCorners(face, cell.x, cell.y, cell.z, width, height);
    // Greedy quads can form T-junctions against neighbouring smaller quads.
    // Expanding them by a tiny amount in-plane hides raster cracks without
    // changing the face depth.
    expandAxisAlignedFaceCornersInPlane(corners, face);
    const std::array<glm::vec2, 4> faceUV =
        buildFaceUv(static_cast<float>(width), static_cast<float>(height), cell.renderData.uvQuarterTurns);

    appendFaceVertices(vertices, corners, faceUV, face, cell.renderData);

    glm::vec3 boundsMin = corners[0];
    glm::vec3 boundsMax = corners[0];
    for (const glm::vec3& corner : corners) {
        boundsMin.x = std::min(boundsMin.x, corner.x);
        boundsMin.y = std::min(boundsMin.y, corner.y);
        boundsMin.z = std::min(boundsMin.z, corner.z);
        boundsMax.x = std::max(boundsMax.x, corner.x);
        boundsMax.y = std::max(boundsMax.y, corner.y);
        boundsMax.z = std::max(boundsMax.z, corner.z);
    }
    expandBounds(meshData, boundsMin, boundsMax);
}

void emitUnitFace(std::vector<BlockVertex>& vertices, const glm::vec3& pos, const int face,
                  const FaceRenderData& renderData) {
    const std::array<glm::vec2, 4> faceUV = buildFaceUv(1.0f, 1.0f, renderData.uvQuarterTurns);
    std::array<glm::vec3, 4> corners{};
    for (size_t i = 0; i < corners.size(); ++i) {
        corners[i] = pos + kFaceCorners[static_cast<size_t>(face)][i];
    }
    appendFaceVertices(vertices, corners, faceUV, face, renderData);
}

void emitRayTracingUnitFace(std::vector<BlockVertex>& vertices, const SubChunkMeshingSnapshot& snapshot,
                            const FaceCell& cell, const int face) {
    std::array<glm::vec3, 4> corners = buildGreedyFaceCorners(face, cell.x, cell.y, cell.z, 1, 1);
    // Adjacent unit quads share the same integer-grid edge. A small in-plane
    // overlap makes that shared edge conservative for triangle intersection
    // without introducing the T-junctions created by variable-size quads.
    expandAxisAlignedFaceCornersInPlane(corners, face);
    const std::array<glm::vec2, 4> faceUV = buildFaceUv(1.0f, 1.0f, cell.renderData.uvQuarterTurns);

    // RT terrain attributes must describe the voxel face itself. Raster vertex
    // lighting averages side and corner cells, which is correct for a greedy
    // raster quad but lets bright corner samples bleed across an RT hit.
    FaceRenderData renderData = cell.renderData;
    const IVec3& normal = kFaceNormals[face];
    const uint8_t packedLight = getResolvedLightSC(snapshot, cell.x + normal.x, cell.y + normal.y, cell.z + normal.z);
    const uint8_t sunLight = static_cast<uint8_t>((packedLight >> 4) & 0x0F);
    const uint8_t blockLight = static_cast<uint8_t>(packedLight & 0x0F);
    VertexLightData faceLight;
    faceLight.ao = 3;
    faceLight.sunLight = sunLight;
    faceLight.blockLight = blockLight;
    faceLight.sunKey = sunLight;
    faceLight.blockKey = blockLight;
    faceLight.sunNormalized = lightToNormalized(sunLight);
    faceLight.blockNormalized = lightToNormalized(blockLight);
    renderData.vertices.fill(faceLight);
    renderData.flipDiagonal = false;
    appendFaceVertices(vertices, corners, faceUV, face, renderData);
}

void emitCustomFace(std::vector<BlockVertex>& vertices, const std::array<glm::vec3, 4>& corners, const int face,
                    const FaceRenderData& renderData) {
    const std::array<glm::vec2, 4> faceUV = buildFaceUv(1.0f, 1.0f, renderData.uvQuarterTurns);
    appendFaceVertices(vertices, corners, faceUV, face, renderData);
}

glm::vec3 rotatePointX90(const glm::vec3& p, const uint16_t rotation) {
    switch ((rotation / 90u) % 4u) {
    case 1: return {p.x, 1.0f - p.z, p.y};
    case 2: return {p.x, 1.0f - p.y, 1.0f - p.z};
    case 3: return {p.x, p.z, 1.0f - p.y};
    case 0:
    default: return p;
    }
}

glm::vec3 rotatePointY90(const glm::vec3& p, const uint16_t rotation) {
    switch ((rotation / 90u) % 4u) {
    case 1: return {1.0f - p.z, p.y, p.x};
    case 2: return {1.0f - p.x, p.y, 1.0f - p.z};
    case 3: return {p.z, p.y, 1.0f - p.x};
    case 0:
    default: return p;
    }
}

glm::vec3 rotatePointZ90(const glm::vec3& p, const uint16_t rotation) {
    switch ((rotation / 90u) % 4u) {
    case 1: return {1.0f - p.y, p.x, p.z};
    case 2: return {1.0f - p.x, 1.0f - p.y, p.z};
    case 3: return {p.y, 1.0f - p.x, p.z};
    case 0:
    default: return p;
    }
}

glm::vec3 applyModelTransform(glm::vec3 p, const ModelTransform& transform) {
    p = rotatePointX90(p, transform.rotX);
    p = rotatePointY90(p, transform.rotY);
    p = rotatePointZ90(p, transform.rotZ);
    return p;
}

glm::vec3 applyElementRotation(glm::vec3 point, const ModelElement& element) {
    // Rotate an element corner before applying the block-state transform.
    if (!element.hasRotation) {
        return point;
    }
    const glm::vec3 origin(element.rotationOrigin[0] / 16.0f, element.rotationOrigin[1] / 16.0f,
                            element.rotationOrigin[2] / 16.0f);
    glm::vec3 axis(0.0f);
    axis[element.rotationAxis == 'x' ? 0 : element.rotationAxis == 'y' ? 1 : 2] = 1.0f;
    const glm::mat4 rotation = glm::translate(glm::mat4(1.0f), origin) *
                               glm::rotate(glm::mat4(1.0f), glm::radians(element.rotationAngle), axis) *
                               glm::translate(glm::mat4(1.0f), -origin);
    return glm::vec3(rotation * glm::vec4(point, 1.0f));
}

IVec3 rotateDirectionX90(const IVec3 direction, const uint16_t rotation) {
    switch ((rotation / 90u) % 4u) {
    case 1: return {direction.x, -direction.z, direction.y};
    case 2: return {direction.x, -direction.y, -direction.z};
    case 3: return {direction.x, direction.z, -direction.y};
    case 0:
    default: return direction;
    }
}

IVec3 rotateDirectionY90(const IVec3 direction, const uint16_t rotation) {
    switch ((rotation / 90u) % 4u) {
    case 1: return {-direction.z, direction.y, direction.x};
    case 2: return {-direction.x, direction.y, -direction.z};
    case 3: return {direction.z, direction.y, -direction.x};
    case 0:
    default: return direction;
    }
}

IVec3 rotateDirectionZ90(const IVec3 direction, const uint16_t rotation) {
    switch ((rotation / 90u) % 4u) {
    case 1: return {-direction.y, direction.x, direction.z};
    case 2: return {-direction.x, -direction.y, direction.z};
    case 3: return {direction.y, -direction.x, direction.z};
    case 0:
    default: return direction;
    }
}

IVec3 applyModelTransformToDirection(IVec3 direction, const ModelTransform& transform) {
    direction = rotateDirectionX90(direction, transform.rotX);
    direction = rotateDirectionY90(direction, transform.rotY);
    direction = rotateDirectionZ90(direction, transform.rotZ);
    return direction;
}

int faceFromDirection(const IVec3 direction) {
    if (direction.x == 0 && direction.y == 1 && direction.z == 0)
        return FACE_TOP;
    if (direction.x == 0 && direction.y == -1 && direction.z == 0)
        return FACE_BOTTOM;
    if (direction.x == 0 && direction.y == 0 && direction.z == 1)
        return FACE_FRONT;
    if (direction.x == 0 && direction.y == 0 && direction.z == -1)
        return FACE_BACK;
    if (direction.x == -1 && direction.y == 0 && direction.z == 0)
        return FACE_LEFT;
    if (direction.x == 1 && direction.y == 0 && direction.z == 0)
        return FACE_RIGHT;
    failChunkMesher("Model transform produced an invalid face direction");
}

int transformFaceIndex(const int face, const ModelTransform& transform) {
    return faceFromDirection(applyModelTransformToDirection(kFaceNormals[static_cast<size_t>(face)], transform));
}

uint8_t transformCullfaceBits(const uint8_t bits, const ModelTransform& transform) {
    uint8_t transformed = 0;
    for (int face = 0; face < 6; ++face) {
        if ((bits & static_cast<uint8_t>(1u << static_cast<uint8_t>(face))) == 0) {
            continue;
        }
        const int transformedFace = transformFaceIndex(face, transform);
        transformed |= static_cast<uint8_t>(1u << static_cast<uint8_t>(transformedFace));
    }
    return transformed;
}

bool shouldCullModelFace(const uint8_t transformedCullfaceBits, const SubChunkMeshingSnapshot& snapshot, const int x,
                         const int y, const int z) {
    for (int face = 0; face < 6; ++face) {
        if ((transformedCullfaceBits & static_cast<uint8_t>(1u << static_cast<uint8_t>(face))) == 0) {
            continue;
        }
        const IVec3 normal = kFaceNormals[static_cast<size_t>(face)];
        const BlockStateId neighborState = getResolvedBlockSC(snapshot, x + normal.x, y + normal.y, z + normal.z);
        const MeshBlockInfo& neighborInfo = getMeshBlockInfo(neighborState);
        if (neighborInfo.cubeClass == MeshCubeClass::Opaque && neighborInfo.isSolid) {
            return true;
        }
    }
    return false;
}

std::array<glm::vec3, 4> buildModelFaceCorners(const ModelElement& element, const int face) {
    const float x0 = element.from[0] / 16.0f;
    const float y0 = element.from[1] / 16.0f;
    const float z0 = element.from[2] / 16.0f;
    const float x1 = element.to[0] / 16.0f;
    const float y1 = element.to[1] / 16.0f;
    const float z1 = element.to[2] / 16.0f;

    switch (face) {
    case FACE_TOP: return {{{x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}}};
    case FACE_BOTTOM: return {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}};
    case FACE_FRONT: return {{{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}};
    case FACE_BACK: return {{{x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}}};
    case FACE_LEFT: return {{{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}}};
    case FACE_RIGHT:
    default: return {{{x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}}};
    }
}

std::array<glm::vec2, 4> buildModelFaceUv(const ModelFace& face) {
    const float x0 = face.uv[0] / 16.0f;
    // Minecraft model UVs use a top-left origin, while the block texture
    // array is sampled with a bottom-left origin after image loading flips
    // the source vertically. Convert both edges before applying rotation.
    const float y0 = 1.0f - face.uv[3] / 16.0f;
    const float x1 = face.uv[2] / 16.0f;
    const float y1 = 1.0f - face.uv[1] / 16.0f;

    switch ((face.uvRotation / 90u) % 4u) {
    case 1: return {{{x1, y0}, {x1, y1}, {x0, y1}, {x0, y0}}};
    case 2: return {{{x1, y1}, {x0, y1}, {x0, y0}, {x1, y0}}};
    case 3: return {{{x0, y1}, {x0, y0}, {x1, y0}, {x1, y1}}};
    case 0:
    default: return {{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}};
    }
}

std::array<glm::vec2, 4> applyHorizontalUvLock(std::array<glm::vec2, 4> uv, const int face,
                                               const ModelTransform& transform) {
    if (!transform.uvLock || (face != FACE_TOP && face != FACE_BOTTOM)) {
        return uv;
    }

    const uint16_t turns = static_cast<uint16_t>((transform.rotY / 90u) % 4u);
    if (turns == 0) {
        return uv;
    }

    std::array<glm::vec2, 4> locked{};
    for (size_t i = 0; i < uv.size(); ++i) {
        locked[i] = uv[(i + uv.size() - turns) % uv.size()];
    }
    return locked;
}

std::string resolveModelFaceTextureName(const BlockModel& model, const ModelFace& face) {
    const std::string textureKey = face.textureVar.substr(1);
    const auto it = model.textures.find(textureKey);
    if (it == model.textures.end()) {
        failChunkMesher("Model face references unknown texture variable: " + model.name + "." + textureKey);
    }
    return it->second;
}

std::shared_ptr<const CachedModelGeometry> buildCachedModelGeometry(const ModelVariant& variant) {
    const BlockModel& model = *variant.model;
    auto geometry = std::make_shared<CachedModelGeometry>();

    size_t faceCount = 0;
    for (const ModelElement& element : model.elements) {
        for (const std::unique_ptr<ModelFace>& face : element.faces) {
            if (face) {
                ++faceCount;
            }
        }
    }
    geometry->faces.reserve(faceCount);

    for (const ModelElement& element : model.elements) {
        for (int faceIndex = 0; faceIndex < 6; ++faceIndex) {
            const std::unique_ptr<ModelFace>& facePtr = element.faces[static_cast<size_t>(faceIndex)];
            if (!facePtr) {
                continue;
            }

            const ModelFace& face = *facePtr;
            CachedModelFace cached;
            cached.localCorners = buildModelFaceCorners(element, faceIndex);
            for (glm::vec3& corner : cached.localCorners) {
                corner = applyElementRotation(corner, element);
                corner = applyModelTransform(corner, variant.transform);
            }
            cached.uv = applyHorizontalUvLock(buildModelFaceUv(face), faceIndex, variant.transform);
            cached.textureName = resolveModelFaceTextureName(model, face);
            cached.transformedFace = transformFaceIndex(faceIndex, variant.transform);
            cached.cullfaceBits = transformCullfaceBits(face.cullfaceBits, variant.transform);
            cached.tintIndex = face.tintIndex;
            cached.ambientOcclusion = model.ambientOcclusion;
            geometry->faces.push_back(std::move(cached));
        }
    }

    return geometry;
}

const CachedModelGeometry& getCachedModelGeometry(const ModelVariant& variant) {
    if (variant.model == nullptr) {
        failChunkMesher("Model geometry cache requires a model");
    }

    const ModelGeometryCacheKey key{
        variant.model, variant.transform.rotX, variant.transform.rotY, variant.transform.rotZ, variant.transform.uvLock,
    };

    {
        std::lock_guard<std::mutex> lock(g_modelGeometryCacheMutex);
        const auto it = g_modelGeometryCache.find(key);
        if (it != g_modelGeometryCache.end()) {
            return *it->second;
        }
    }

    std::shared_ptr<const CachedModelGeometry> built = buildCachedModelGeometry(variant);

    std::lock_guard<std::mutex> lock(g_modelGeometryCacheMutex);
    auto [it, inserted] = g_modelGeometryCache.emplace(key, built);
    (void)inserted;
    return *it->second;
}

std::array<VertexLightData, 4> computeModelFaceVertexData(const SubChunkMeshingSnapshot& snapshot, const int x,
                                                          const int y, const int z, const int face,
                                                          const std::array<glm::vec3, 4>& localCorners,
                                                          const bool ambientOcclusion) {
    const IVec3 normal = kFaceNormals[static_cast<size_t>(face)];
    const int bx = x + normal.x;
    const int by = y + normal.y;
    const int bz = z + normal.z;

    int axis0 = 0;
    int axis1 = 0;
    if (normal.y != 0) {
        axis0 = 0;
        axis1 = 2;
    } else if (normal.z != 0) {
        axis0 = 0;
        axis1 = 1;
    } else {
        axis0 = 2;
        axis1 = 1;
    }

    std::array<VertexLightData, 4> data{};
    const uint8_t basePacked = getResolvedLightSC(snapshot, bx, by, bz);
    const uint8_t baseSun = static_cast<uint8_t>((basePacked >> 4) & 0x0F);
    const uint8_t baseBlock = static_cast<uint8_t>(basePacked & 0x0F);

    for (size_t i = 0; i < data.size(); ++i) {
        const glm::vec3& corner = localCorners[i];
        const int d0 = (corner[static_cast<size_t>(axis0)] > 0.5f) ? 1 : -1;
        const int d1 = (corner[static_cast<size_t>(axis1)] > 0.5f) ? 1 : -1;

        int s1[3] = {bx, by, bz};
        int s2[3] = {bx, by, bz};
        int cn[3] = {bx, by, bz};
        s1[axis0] += d0;
        s2[axis1] += d1;
        cn[axis0] += d0;
        cn[axis1] += d1;

        const bool side1 = isSolidForAO(snapshot, s1[0], s1[1], s1[2]);
        const bool side2 = isSolidForAO(snapshot, s2[0], s2[1], s2[2]);
        const bool cornerSolid = isSolidForAO(snapshot, cn[0], cn[1], cn[2]);

        data[i].ao = ambientOcclusion ? computeVertexAO(side1, side2, cornerSolid) : 3;

        const uint8_t s1Packed = getSafePackedLightForAO(snapshot, s1[0], s1[1], s1[2], side1, basePacked);
        const uint8_t s2Packed = getSafePackedLightForAO(snapshot, s2[0], s2[1], s2[2], side2, basePacked);
        const uint8_t cnPacked = getSafePackedLightForAO(snapshot, cn[0], cn[1], cn[2], cornerSolid, basePacked);

        const uint8_t s1Sun = static_cast<uint8_t>((s1Packed >> 4) & 0x0F);
        const uint8_t s2Sun = static_cast<uint8_t>((s2Packed >> 4) & 0x0F);
        const uint8_t cnSun = static_cast<uint8_t>((cnPacked >> 4) & 0x0F);
        const uint8_t s1Block = static_cast<uint8_t>(s1Packed & 0x0F);
        const uint8_t s2Block = static_cast<uint8_t>(s2Packed & 0x0F);
        const uint8_t cnBlock = static_cast<uint8_t>(cnPacked & 0x0F);

        data[i].sunNormalized = computeVertexNormalized(baseSun, s1Sun, s2Sun, cnSun, side1, side2);
        data[i].blockNormalized = computeVertexNormalized(baseBlock, s1Block, s2Block, cnBlock, side1, side2);
        data[i].sunKey = computeVertexLightKey(baseSun, s1Sun, s2Sun, cnSun, side1, side2);
        data[i].blockKey = computeVertexLightKey(baseBlock, s1Block, s2Block, cnBlock, side1, side2);
    }
    return data;
}

std::vector<BlockVertex>& selectModelVertexTarget(ChunkMeshData& meshData, const BlockDef& def) {
    switch (def.renderLayer) {
    case BlockRenderLayer::Opaque: return meshData.opaqueVertices;
    case BlockRenderLayer::Cutout:
        return def.cutoutDistanceCull ? meshData.cutoutDistanceVertices : meshData.cutoutVertices;
    case BlockRenderLayer::Transparent: return meshData.transparentVertices;
    }
    failChunkMesher("Unknown render layer for model block");
}

FaceRenderData buildCachedModelFaceRenderData(const SubChunkMeshingSnapshot& snapshot, const BlockStateId stateId,
                                              const BlockDef& def, const CachedModelFace& face, const int x,
                                              const int y, const int z) {
    const AnimatedTextureRef textureRef = BlockModelRegistry::resolveTextureRef(face.textureName);

    FaceRenderData renderData;
    renderData.tileIndex = std::max(0, textureRef.firstLayer);
    renderData.layer = static_cast<float>(textureRef.firstLayer);
    renderData.animationFrameCount = static_cast<float>(std::max<uint16_t>(1, textureRef.frameCount));
    renderData.animationFps = textureRef.isAnimated ? textureRef.fps : 0.0f;
    renderData.animated = textureRef.isAnimated ? 1.0f : 0.0f;
    renderData.analyticLightOwnsEmission = getMeshBlockInfo(stateId).analyticLightOwnsEmission;
    renderData.derivativeMaterialId = def.derivativeMaterialId;
    renderData.tintKind = face.tintIndex >= 0 ? blockTintKindFromBiomeTint(def.biomeTint) : BlockTintKinds::NONE;
    if (renderData.tintKind != BlockTintKinds::NONE) {
        computeTintMapPosition(snapshot, x, z, renderData.tintU, renderData.tintV);
    }
    renderData.vertices =
        computeModelFaceVertexData(snapshot, x, y, z, face.transformedFace, face.localCorners, face.ambientOcclusion);

    int metric02 = 0;
    int metric13 = 0;
    for (const int index : {0, 2}) {
        metric02 += renderData.vertices[static_cast<size_t>(index)].ao;
        metric02 += renderData.vertices[static_cast<size_t>(index)].sunKey;
        metric02 += renderData.vertices[static_cast<size_t>(index)].blockKey;
    }
    for (const int index : {1, 3}) {
        metric13 += renderData.vertices[static_cast<size_t>(index)].ao;
        metric13 += renderData.vertices[static_cast<size_t>(index)].sunKey;
        metric13 += renderData.vertices[static_cast<size_t>(index)].blockKey;
    }
    renderData.flipDiagonal = metric02 < metric13;
    return renderData;
}

bool shouldRenderWaterFace(const SubChunkMeshingSnapshot& snapshot, const int nx, const int ny, const int nz,
                           const BlockStateId currentState) {
    const BlockStateId neighborState = getResolvedBlockSC(snapshot, nx, ny, nz);
    const DecodedFluid currentFluid = FluidState::decode(currentState);
    if (currentFluid.kind != FluidKind::None && FluidState::decode(neighborState).kind == currentFluid.kind) {
        return false;
    }
    // Check fluid layer for waterlogged neighbors
    const BlockStateId neighborFluidState = getResolvedFluidSC(snapshot, nx, ny, nz);
    if (currentFluid.kind != FluidKind::None && FluidState::decode(neighborFluidState).kind == currentFluid.kind) {
        return false;
    }
    if (neighborState == NULL_BLOCK_STATE && neighborFluidState == NULL_BLOCK_STATE) {
        return true;
    }

    const BlockDef& neighborDef = *getMeshBlockInfo(neighborState).def;
    if (!neighborDef.isSolid) {
        return true;
    }

    return neighborDef.isTransparent;
}

float sampleWaterColumnSurfaceHeight(const SubChunkMeshingSnapshot& snapshot, const int x, const int y, const int z) {
    const BlockStateId aboveState = getResolvedFluidSC(snapshot, x, y + 1, z);
    const BlockStateId stateId = getResolvedFluidSC(snapshot, x, y, z);
    const DecodedFluid fluid = FluidState::decode(stateId);
    if (fluid.kind == FluidKind::None) {
        return 0.0f;
    }
    if (FluidState::decode(aboveState).kind == fluid.kind) {
        return 1.0f;
    }
    return FluidState::surfaceHeight(stateId);
}

bool isOpenWaterSurfaceSample(const BlockStateId stateId) {
    if (stateId == NULL_BLOCK_STATE) {
        return true;
    }

    if (FluidState::isWater(stateId)) {
        return false;
    }

    return !getMeshBlockInfo(stateId).isSolid;
}

float computeWaterCornerHeight(const SubChunkMeshingSnapshot& snapshot, const BlockStateId currentState, const int x0,
                               const int y, const int z0, const int x1, const int z1, const int x2, const int z2,
                               const int x3, const int z3) {
    const std::array<glm::ivec2, 4> samples = {{{x0, z0}, {x1, z1}, {x2, z2}, {x3, z3}}};

    float liquidPercentSum = 0.0f;
    int weightSum = 0;
    for (const glm::ivec2& sample : samples) {
        const BlockStateId aboveState = getResolvedFluidSC(snapshot, sample.x, y + 1, sample.y);
        if (FluidState::isWater(aboveState)) {
            return 1.0f;
        }

        const BlockStateId sampleState = getResolvedFluidSC(snapshot, sample.x, y, sample.y);
        if (FluidState::isWater(sampleState)) {
            const float liquidPercent = static_cast<float>(FluidState::level(sampleState) + 1) / 9.0f;
            const int weight = (FluidState::level(sampleState) == 0) ? 10 : 1;
            liquidPercentSum += liquidPercent * static_cast<float>(weight);
            weightSum += weight;

            liquidPercentSum += liquidPercent;
            ++weightSum;
            continue;
        }

        const BlockStateId sampleBlockState = getResolvedBlockSC(snapshot, sample.x, y, sample.y);
        if (isOpenWaterSurfaceSample(sampleBlockState)) {
            liquidPercentSum += 1.0f;
            ++weightSum;
        }
    }

    if (weightSum == 0) {
        return sampleWaterColumnSurfaceHeight(snapshot, x1, y, z1);
    }
    static_cast<void>(currentState);
    return 1.0f - liquidPercentSum / static_cast<float>(weightSum);
}

void expandBoundsForCorners(ChunkMeshData& meshData, const std::array<glm::vec3, 4>& corners) {
    glm::vec3 boundsMin = corners[0];
    glm::vec3 boundsMax = corners[0];
    for (const glm::vec3& corner : corners) {
        boundsMin.x = std::min(boundsMin.x, corner.x);
        boundsMin.y = std::min(boundsMin.y, corner.y);
        boundsMin.z = std::min(boundsMin.z, corner.z);
        boundsMax.x = std::max(boundsMax.x, corner.x);
        boundsMax.y = std::max(boundsMax.y, corner.y);
        boundsMax.z = std::max(boundsMax.z, corner.z);
    }
    expandBounds(meshData, boundsMin, boundsMax);
}

uint8_t computeWaterTopQuarterTurns(const glm::vec3& flow) {
    if (std::abs(flow.x) >= std::abs(flow.z)) {
        if (flow.x > 0.001f) {
            return 1;
        }
        if (flow.x < -0.001f) {
            return 3;
        }
        return 0;
    }

    if (flow.z > 0.001f) {
        return 2;
    }
    if (flow.z < -0.001f) {
        return 0;
    }
    return 0;
}

bool isFlowingWaterVector(const glm::vec3& flow) {
    return std::abs(flow.x) > 0.001f || std::abs(flow.y) > 0.001f || std::abs(flow.z) > 0.001f;
}

const AnimatedTextureRef* findNamedWaterTexture(const BlockDef& def, const char* alias) {
    const auto it = def.namedTextureAnimations.find(alias);
    if (it == def.namedTextureAnimations.end()) {
        return nullptr;
    }
    return &it->second.ref;
}

void applyWaterTextureRef(FaceRenderData& renderData, const AnimatedTextureRef& texture) {
    renderData.tileIndex = std::max(0, texture.firstLayer);
    renderData.layer = static_cast<float>(texture.firstLayer);
    renderData.animationFrameCount = static_cast<float>(std::max<uint16_t>(1, texture.frameCount));
    renderData.animationFps = texture.isAnimated ? texture.fps : 0.0f;
    renderData.animated = texture.isAnimated ? 1.0f : 0.0f;
}

void applyTextureRef(FaceRenderData& renderData, const AnimatedTextureRef& texture) {
    renderData.tileIndex = std::max(0, texture.firstLayer);
    renderData.layer = static_cast<float>(texture.firstLayer);
    renderData.animationFrameCount = static_cast<float>(std::max<uint16_t>(1, texture.frameCount));
    renderData.animationFps = texture.isAnimated ? texture.fps : 0.0f;
    renderData.animated = texture.isAnimated ? 1.0f : 0.0f;
}

void addWaterFacesImpl(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, const BlockStateId stateId,
                       const BlockDef& def, const int x, const int y, const int z, const bool skipTopFace = false) {
    const float frontLeft = computeWaterCornerHeight(snapshot, stateId, x - 1, y, z, x, z, x - 1, z + 1, x, z + 1);
    const float frontRight = computeWaterCornerHeight(snapshot, stateId, x, y, z, x + 1, z, x, z + 1, x + 1, z + 1);
    const float backRight = computeWaterCornerHeight(snapshot, stateId, x, y, z - 1, x + 1, z - 1, x, z, x + 1, z);
    const float backLeft = computeWaterCornerHeight(snapshot, stateId, x - 1, y, z - 1, x, z - 1, x - 1, z, x, z);

    const glm::vec3 flow = computeFluidFlowVector(snapshot, x, y, z, FluidKind::Water);
    const bool flowing = isFlowingWaterVector(flow);
    const uint8_t flowQuarterTurns = computeWaterTopQuarterTurns(flow);
    const AnimatedTextureRef* waterTexture = findNamedWaterTexture(def, flowing ? "flow" : "still");

    const glm::vec3 pos(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    const MeshBlockInfo& info = getMeshBlockInfo(stateId);
    const auto emitWaterFace = [&](const int face, const std::array<glm::vec3, 4>& corners) {
        FaceRenderData renderData = buildFaceRenderData(snapshot, def, info, x, y, z, face);
        if (waterTexture != nullptr) {
            applyWaterTextureRef(renderData, *waterTexture);
        }
        if (face == FACE_TOP) {
            renderData.uvQuarterTurns = flowing ? flowQuarterTurns : 0;
        } else if (flow.y < -0.001f && (face == FACE_BACK || face == FACE_RIGHT)) {
            renderData.uvQuarterTurns = 2;
        }
        emitCustomFace(meshData.waterVertices, corners, face, renderData);
        expandBoundsForCorners(meshData, corners);
        ++meshData.transparentFaceCountBeforeGreedy;
        ++meshData.transparentFaceCountAfterGreedy;
    };

    if (!skipTopFace && shouldRenderWaterFace(snapshot, x, y + 1, z, stateId)) {
        emitWaterFace(FACE_TOP, {{pos + glm::vec3(0.0f, frontLeft, 1.0f), pos + glm::vec3(1.0f, frontRight, 1.0f),
                                  pos + glm::vec3(1.0f, backRight, 0.0f), pos + glm::vec3(0.0f, backLeft, 0.0f)}});
    }

    if (shouldRenderWaterFace(snapshot, x, y - 1, z, stateId)) {
        emitWaterFace(FACE_BOTTOM, {{pos + glm::vec3(0.0f, 0.0f, 0.0f), pos + glm::vec3(1.0f, 0.0f, 0.0f),
                                     pos + glm::vec3(1.0f, 0.0f, 1.0f), pos + glm::vec3(0.0f, 0.0f, 1.0f)}});
    }

    if (shouldRenderWaterFace(snapshot, x, y, z + 1, stateId) && (frontLeft > 0.0f || frontRight > 0.0f)) {
        emitWaterFace(FACE_FRONT, {{pos + glm::vec3(0.0f, 0.0f, 1.0f), pos + glm::vec3(1.0f, 0.0f, 1.0f),
                                    pos + glm::vec3(1.0f, frontRight, 1.0f), pos + glm::vec3(0.0f, frontLeft, 1.0f)}});
    }

    if (shouldRenderWaterFace(snapshot, x, y, z - 1, stateId) && (backLeft > 0.0f || backRight > 0.0f)) {
        emitWaterFace(FACE_BACK, {{pos + glm::vec3(1.0f, 0.0f, 0.0f), pos + glm::vec3(0.0f, 0.0f, 0.0f),
                                   pos + glm::vec3(0.0f, backLeft, 0.0f), pos + glm::vec3(1.0f, backRight, 0.0f)}});
    }

    if (shouldRenderWaterFace(snapshot, x - 1, y, z, stateId) && (frontLeft > 0.0f || backLeft > 0.0f)) {
        emitWaterFace(FACE_LEFT, {{pos + glm::vec3(0.0f, 0.0f, 0.0f), pos + glm::vec3(0.0f, 0.0f, 1.0f),
                                   pos + glm::vec3(0.0f, frontLeft, 1.0f), pos + glm::vec3(0.0f, backLeft, 0.0f)}});
    }

    if (shouldRenderWaterFace(snapshot, x + 1, y, z, stateId) && (frontRight > 0.0f || backRight > 0.0f)) {
        emitWaterFace(FACE_RIGHT, {{pos + glm::vec3(1.0f, 0.0f, 1.0f), pos + glm::vec3(1.0f, 0.0f, 0.0f),
                                    pos + glm::vec3(1.0f, backRight, 0.0f), pos + glm::vec3(1.0f, frontRight, 1.0f)}});
    }
}

bool isOpaqueCubeCandidate(const BlockDef& def) {
    return def.renderShape == BlockRenderShape::Cube && def.renderLayer == BlockRenderLayer::Opaque;
}

bool isCutoutCubeCandidate(const BlockDef& def) {
    return def.renderShape == BlockRenderShape::Cube && def.renderLayer == BlockRenderLayer::Cutout;
}

bool isTransparentCubeCandidate(const BlockDef& def) {
    return def.renderShape == BlockRenderShape::Cube && def.renderLayer == BlockRenderLayer::Transparent;
}

std::vector<BlockVertex>& cutoutTargetFor(ChunkMeshData& meshData, const BlockDef& def) {
    return def.cutoutDistanceCull ? meshData.cutoutDistanceVertices : meshData.cutoutVertices;
}

bool populateTransparentFaceCellForTarget(const SubChunkMeshingSnapshot& snapshot, const int face, const int x,
                                          const int y, const int z, const bool waterTarget, FaceCell& outCell) {
    const BlockStateId stateId = snapshot.blocks[scToIndex(x, y, z)];
    if (stateId == NULL_BLOCK_STATE) {
        return false;
    }

    const MeshBlockInfo& info = getMeshBlockInfo(stateId);
    const MeshCubeClass expectedClass = waterTarget ? MeshCubeClass::Water : MeshCubeClass::Transparent;
    if (info.cubeClass != expectedClass) {
        return false;
    }
    const BlockDef& def = *info.def;

    const IVec3 normal = kFaceNormals[static_cast<size_t>(face)];
    if (!shouldRenderFaceImpl(snapshot, x + normal.x, y + normal.y, z + normal.z, stateId, def)) {
        return false;
    }

    outCell.valid = true;
    outCell.x = x;
    outCell.y = y;
    outCell.z = z;
    outCell.renderData = buildFaceRenderData(snapshot, def, info, x, y, z, face);
    outCell.key = buildFaceMergeKey(stateId, outCell.renderData);
    return true;
}

bool populateTransparentFaceCell(const SubChunkMeshingSnapshot& snapshot, const int face, const int x, const int y,
                                 const int z, FaceCell& outCell) {
    return populateTransparentFaceCellForTarget(snapshot, face, x, y, z, false, outCell);
}

bool populateWaterMaterialFaceCell(const SubChunkMeshingSnapshot& snapshot, const int face, const int x, const int y,
                                   const int z, FaceCell& outCell) {
    return populateTransparentFaceCellForTarget(snapshot, face, x, y, z, true, outCell);
}

bool populateCutoutFaceCell(const SubChunkMeshingSnapshot& snapshot, const int face, const int x, const int y,
                            const int z, FaceCell& outCell) {
    const BlockStateId stateId = snapshot.blocks[scToIndex(x, y, z)];
    if (stateId == NULL_BLOCK_STATE) {
        return false;
    }

    const MeshBlockInfo& info = getMeshBlockInfo(stateId);
    if (info.cubeClass != MeshCubeClass::Cutout) {
        return false;
    }
    const BlockDef& def = *info.def;

    const IVec3 normal = kFaceNormals[static_cast<size_t>(face)];
    if (!shouldRenderFaceImpl(snapshot, x + normal.x, y + normal.y, z + normal.z, stateId, def)) {
        return false;
    }

    outCell.valid = true;
    outCell.x = x;
    outCell.y = y;
    outCell.z = z;
    outCell.renderData = buildFaceRenderData(snapshot, def, info, x, y, z, face);
    outCell.key = buildFaceMergeKey(stateId, outCell.renderData);
    return true;
}

bool populateCutoutDistanceFaceCell(const SubChunkMeshingSnapshot& snapshot, const int face, const int x, const int y,
                                    const int z, FaceCell& outCell) {
    const BlockStateId stateId = snapshot.blocks[scToIndex(x, y, z)];
    if (stateId == NULL_BLOCK_STATE) {
        return false;
    }

    const MeshBlockInfo& info = getMeshBlockInfo(stateId);
    if (info.cubeClass != MeshCubeClass::CutoutDistance) {
        return false;
    }
    const BlockDef& def = *info.def;

    const IVec3 normal = kFaceNormals[static_cast<size_t>(face)];
    if (!shouldRenderFaceImpl(snapshot, x + normal.x, y + normal.y, z + normal.z, stateId, def)) {
        return false;
    }

    outCell.valid = true;
    outCell.x = x;
    outCell.y = y;
    outCell.z = z;
    outCell.renderData = buildFaceRenderData(snapshot, def, info, x, y, z, face);
    outCell.key = buildFaceMergeKey(stateId, outCell.renderData);
    return true;
}

void emitGreedyPlaneRuns(ChunkMeshData& meshData, std::vector<BlockVertex>& targetVertices, const int face,
                         const int width, const int height, const std::array<FaceCell, kMaxGreedyPlaneSize>& plane,
                         std::array<uint8_t, kMaxGreedyPlaneSize>& consumed, uint32_t& faceCountAfterGreedy) {
    const bool debugDisableGreedy = g_debugDisableGreedyMeshing.load(std::memory_order_relaxed);

    for (int v = 0; v < height; ++v) {
        for (int u = 0; u < width; ++u) {
            const size_t startIndex = static_cast<size_t>(u) + static_cast<size_t>(v) * static_cast<size_t>(width);
            if (consumed[startIndex] != 0 || !plane[startIndex].valid) {
                continue;
            }

            const FaceCell& startCell = plane[startIndex];

            int runWidth = 1;
            while (u + runWidth < width) {
                const size_t nextIndex =
                    static_cast<size_t>(u + runWidth) + static_cast<size_t>(v) * static_cast<size_t>(width);
                if (consumed[nextIndex] != 0 || !samePlaneFaceCell(startCell, plane[nextIndex])) {
                    break;
                }
                ++runWidth;
            }

            int runHeight = 1;
            bool canGrow = true;
            while (v + runHeight < height && canGrow) {
                for (int rowX = 0; rowX < runWidth; ++rowX) {
                    const size_t candidateIndex =
                        static_cast<size_t>(u + rowX) + static_cast<size_t>(v + runHeight) * static_cast<size_t>(width);
                    if (consumed[candidateIndex] != 0 || !samePlaneFaceCell(startCell, plane[candidateIndex])) {
                        canGrow = false;
                        break;
                    }
                }
                if (canGrow) {
                    ++runHeight;
                }
            }

            for (int dy = 0; dy < runHeight; ++dy) {
                for (int dx = 0; dx < runWidth; ++dx) {
                    consumed[static_cast<size_t>(u + dx) + static_cast<size_t>(v + dy) * static_cast<size_t>(width)] =
                        1;
                }
            }

            if (debugDisableGreedy) {
                for (int dy = 0; dy < runHeight; ++dy) {
                    for (int dx = 0; dx < runWidth; ++dx) {
                        const size_t cellIndex =
                            static_cast<size_t>(u + dx) + static_cast<size_t>(v + dy) * static_cast<size_t>(width);
                        const FaceCell& unitCell = plane[cellIndex];
                        const glm::vec3 unitPos(unitCell.x, unitCell.y, unitCell.z);
                        emitUnitFace(targetVertices, unitPos, face, unitCell.renderData);
                        expandBounds(meshData, unitPos, unitPos + glm::vec3(1.0f));
                        ++faceCountAfterGreedy;
                    }
                }
            } else {
                emitGreedyFace(targetVertices, meshData, startCell, face, runWidth, runHeight);
                ++faceCountAfterGreedy;
            }
        }
    }
}

template <typename PopulateCellFn>
void buildCubeGreedyFaces(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData,
                          std::vector<BlockVertex>& targetVertices, uint32_t& faceCountBeforeGreedy,
                          uint32_t& faceCountAfterGreedy, PopulateCellFn&& populateCell) {
    std::array<FaceCell, kMaxGreedyPlaneSize> plane{};
    std::array<uint8_t, kMaxGreedyPlaneSize> consumed{};

    auto buildPlane = [&](const int face, const int width, const int height, const int slices, auto&& mapper) {
        const size_t planeSize = static_cast<size_t>(width) * static_cast<size_t>(height);

        bool planeDirty = true;
        for (int slice = 0; slice < slices; ++slice) {
            if (planeDirty) {
                for (size_t i = 0; i < planeSize; ++i) {
                    plane[i].valid = false;
                    consumed[i] = 0;
                }
                planeDirty = false;
            }

            uint32_t sliceFaceCount = 0;
            for (int v = 0; v < height; ++v) {
                for (int u = 0; u < width; ++u) {
                    int x = 0;
                    int y = 0;
                    int z = 0;
                    mapper(slice, u, v, x, y, z);
                    FaceCell& cell =
                        plane[static_cast<size_t>(u) + static_cast<size_t>(v) * static_cast<size_t>(width)];
                    if (populateCell(snapshot, face, x, y, z, cell)) {
                        ++faceCountBeforeGreedy;
                        ++sliceFaceCount;
                    }
                }
            }

            if (sliceFaceCount > 0) {
                emitGreedyPlaneRuns(meshData, targetVertices, face, width, height, plane, consumed,
                                    faceCountAfterGreedy);
                planeDirty = true;
            }
        }
    };

    constexpr int S = SubChunk::SIZE;

    buildPlane(FACE_TOP, S, S, S, [](const int slice, const int u, const int v, int& x, int& y, int& z) {
        x = u;
        y = slice;
        z = v;
    });
    buildPlane(FACE_BOTTOM, S, S, S, [](const int slice, const int u, const int v, int& x, int& y, int& z) {
        x = u;
        y = slice;
        z = v;
    });
    buildPlane(FACE_FRONT, S, S, S, [](const int slice, const int u, const int v, int& x, int& y, int& z) {
        x = u;
        y = v;
        z = slice;
    });
    buildPlane(FACE_BACK, S, S, S, [](const int slice, const int u, const int v, int& x, int& y, int& z) {
        x = u;
        y = v;
        z = slice;
    });
    buildPlane(FACE_LEFT, S, S, S, [](const int slice, const int u, const int v, int& x, int& y, int& z) {
        x = slice;
        y = v;
        z = u;
    });
    buildPlane(FACE_RIGHT, S, S, S, [](const int slice, const int u, const int v, int& x, int& y, int& z) {
        x = slice;
        y = v;
        z = u;
    });
}

template <int Face, int NormalX, int NormalY, int NormalZ>
void buildOpaqueGreedyPlane(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData,
                            std::array<FaceCell, kMaxGreedyPlaneSize>& plane,
                            std::array<uint8_t, kMaxGreedyPlaneSize>& consumed) {
    constexpr int S = SubChunk::SIZE;
    constexpr size_t planeSize = static_cast<size_t>(S) * S;

    bool planeDirty = true;
    for (int slice = 0; slice < S; ++slice) {
        if (planeDirty) {
            for (size_t i = 0; i < planeSize; ++i) {
                plane[i].valid = false;
                consumed[i] = 0;
            }
            planeDirty = false;
        }

        uint32_t sliceFaceCount = 0;
        for (int v = 0; v < S; ++v) {
            for (int u = 0; u < S; ++u) {
                int x = 0;
                int y = 0;
                int z = 0;
                if constexpr (Face == FACE_TOP || Face == FACE_BOTTOM) {
                    x = u;
                    y = slice;
                    z = v;
                } else if constexpr (Face == FACE_FRONT || Face == FACE_BACK) {
                    x = u;
                    y = v;
                    z = slice;
                } else {
                    x = slice;
                    y = v;
                    z = u;
                }

                const BlockStateId stateId = snapshot.blocks[scToIndex(x, y, z)];
                if (stateId == NULL_BLOCK_STATE) {
                    continue;
                }

                const MeshBlockInfo& info = getMeshBlockInfo(stateId);
                if (info.cubeClass != MeshCubeClass::Opaque) {
                    continue;
                }

                if (!shouldRenderOpaqueCubeFace(snapshot, x + NormalX, y + NormalY, z + NormalZ)) {
                    continue;
                }

                FaceCell& cell = plane[static_cast<size_t>(u) + static_cast<size_t>(v) * S];
                cell.valid = true;
                cell.x = x;
                cell.y = y;
                cell.z = z;
                cell.renderData = buildFaceRenderData(snapshot, *info.def, info, x, y, z, Face);
                cell.key = buildFaceMergeKey(stateId, cell.renderData);
                ++meshData.opaqueFaceCountBeforeGreedy;
                ++sliceFaceCount;
                if (meshData.rayTracingGeometryBuilt) {
                    emitRayTracingUnitFace(meshData.rayTracingOpaqueVertices, snapshot, cell, Face);
                }
            }
        }

        if (sliceFaceCount > 0) {
            emitGreedyPlaneRuns(meshData, meshData.opaqueVertices, Face, S, S, plane, consumed,
                                meshData.opaqueFaceCountAfterGreedy);
            planeDirty = true;
        }
    }
}

void buildOpaqueGreedyFaces(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData,
                            const SubChunkMeshClassPresence& presence) {
    if (!presence.hasOpaqueCube) {
        return;
    }

    std::array<FaceCell, kMaxGreedyPlaneSize> plane{};
    std::array<uint8_t, kMaxGreedyPlaneSize> consumed{};

    buildOpaqueGreedyPlane<FACE_TOP, 0, 1, 0>(snapshot, meshData, plane, consumed);
    buildOpaqueGreedyPlane<FACE_BOTTOM, 0, -1, 0>(snapshot, meshData, plane, consumed);
    buildOpaqueGreedyPlane<FACE_FRONT, 0, 0, 1>(snapshot, meshData, plane, consumed);
    buildOpaqueGreedyPlane<FACE_BACK, 0, 0, -1>(snapshot, meshData, plane, consumed);
    buildOpaqueGreedyPlane<FACE_LEFT, -1, 0, 0>(snapshot, meshData, plane, consumed);
    buildOpaqueGreedyPlane<FACE_RIGHT, 1, 0, 0>(snapshot, meshData, plane, consumed);
}

void buildTransparentGreedyFaces(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData,
                                 const SubChunkMeshClassPresence& presence) {
    if (presence.hasTransparentCube) {
        buildCubeGreedyFaces(snapshot, meshData, meshData.transparentVertices,
                             meshData.transparentFaceCountBeforeGreedy, meshData.transparentFaceCountAfterGreedy,
                             populateTransparentFaceCell);
    }

    if (presence.hasWaterCube) {
        buildCubeGreedyFaces(snapshot, meshData, meshData.waterVertices, meshData.transparentFaceCountBeforeGreedy,
                             meshData.transparentFaceCountAfterGreedy, populateWaterMaterialFaceCell);
    }
}

void buildCutoutGreedyFaces(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData,
                            const SubChunkMeshClassPresence& presence) {
    if (presence.hasCutoutCube) {
        buildCubeGreedyFaces(snapshot, meshData, meshData.cutoutVertices, meshData.transparentFaceCountBeforeGreedy,
                             meshData.transparentFaceCountAfterGreedy, populateCutoutFaceCell);
    }

    if (presence.hasCutoutDistanceCube) {
        buildCubeGreedyFaces(snapshot, meshData, meshData.cutoutDistanceVertices,
                             meshData.transparentFaceCountBeforeGreedy, meshData.transparentFaceCountAfterGreedy,
                             populateCutoutDistanceFaceCell);
    }
}

using WaterTopMask = std::array<bool, SC_BLOCK_COUNT>;

struct WaterTopCell {
    bool valid = false;
    int x = 0;
    int y = 0;
    int z = 0;
    float height = 0.0f;
    uint16_t heightKey = 0;
    FaceRenderData renderData{};
    FaceMergeKey key{};
};

bool isMergeableStillWaterTop(const SubChunkMeshingSnapshot& snapshot, const int x, const int y, const int z,
                              BlockStateId& outStateId, const BlockDef*& outDef, float& outHeight,
                              uint16_t& outHeightKey) {
    const BlockStateId stateId = getResolvedFluidSC(snapshot, x, y, z);
    if (!FluidState::isWater(stateId) || !FluidState::isSource(stateId) || FluidState::isFalling(stateId)) {
        return false;
    }
    if (!shouldRenderWaterFace(snapshot, x, y + 1, z, stateId)) {
        return false;
    }
    if (isFlowingWaterVector(computeFluidFlowVector(snapshot, x, y, z, FluidKind::Water))) {
        return false;
    }

    const float frontLeft = computeWaterCornerHeight(snapshot, stateId, x - 1, y, z, x, z, x - 1, z + 1, x, z + 1);
    const float frontRight = computeWaterCornerHeight(snapshot, stateId, x, y, z, x + 1, z, x, z + 1, x + 1, z + 1);
    const float backRight = computeWaterCornerHeight(snapshot, stateId, x, y, z - 1, x + 1, z - 1, x, z, x + 1, z);
    const float backLeft = computeWaterCornerHeight(snapshot, stateId, x - 1, y, z - 1, x, z - 1, x - 1, z, x, z);
    constexpr float kHeightEpsilon = 1.0f / 1024.0f;
    if (std::abs(frontLeft - frontRight) > kHeightEpsilon || std::abs(frontLeft - backRight) > kHeightEpsilon ||
        std::abs(frontLeft - backLeft) > kHeightEpsilon) {
        return false;
    }

    const BlockDef& def = *getMeshBlockInfo(stateId).def;
    outStateId = stateId;
    outDef = &def;
    outHeight = frontLeft;
    outHeightKey = static_cast<uint16_t>(std::clamp(frontLeft, 0.0f, 1.0f) * 1024.0f + 0.5f);
    return true;
}

void buildStillWaterTopGreedyFaces(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData,
                                   WaterTopMask& mergedTopFaces) {
    mergedTopFaces.fill(false);

    constexpr int S = SubChunk::SIZE;
    std::array<WaterTopCell, static_cast<size_t>(S) * S> plane{};
    std::array<bool, static_cast<size_t>(S) * S> consumed{};

    for (int y = 0; y < S; ++y) {
        for (WaterTopCell& cell : plane) {
            cell.valid = false;
        }
        consumed.fill(false);

        for (int z = 0; z < S; ++z) {
            for (int x = 0; x < S; ++x) {
                BlockStateId stateId = NULL_BLOCK_STATE;
                const BlockDef* def = nullptr;
                float height = 0.0f;
                uint16_t heightKey = 0;
                if (!isMergeableStillWaterTop(snapshot, x, y, z, stateId, def, height, heightKey)) {
                    continue;
                }

                WaterTopCell& cell = plane[static_cast<size_t>(x) + static_cast<size_t>(z) * S];
                cell.valid = true;
                cell.x = x;
                cell.y = y;
                cell.z = z;
                cell.height = height;
                cell.heightKey = heightKey;
                cell.renderData =
                    buildFaceRenderData(snapshot, *def, getMeshBlockInfo(stateId), x, y, z, FACE_TOP);
                if (const AnimatedTextureRef* waterTexture = findNamedWaterTexture(*def, "still")) {
                    applyWaterTextureRef(cell.renderData, *waterTexture);
                }
                cell.renderData.uvQuarterTurns = 0;
                cell.key = buildFaceMergeKey(stateId, cell.renderData);
                ++meshData.transparentFaceCountBeforeGreedy;
            }
        }

        for (int z = 0; z < S; ++z) {
            for (int x = 0; x < S; ++x) {
                const size_t startIndex = static_cast<size_t>(x) + static_cast<size_t>(z) * S;
                if (consumed[startIndex] || !plane[startIndex].valid) {
                    continue;
                }

                int runWidth = 1;
                while (x + runWidth < S) {
                    const size_t nextIndex = static_cast<size_t>(x + runWidth) + static_cast<size_t>(z) * S;
                    if (consumed[nextIndex] || !plane[nextIndex].valid ||
                        plane[nextIndex].heightKey != plane[startIndex].heightKey ||
                        !sameMergeKey(plane[startIndex].key, plane[nextIndex].key)) {
                        break;
                    }
                    ++runWidth;
                }

                int runHeight = 1;
                bool canGrow = true;
                while (z + runHeight < S && canGrow) {
                    for (int dx = 0; dx < runWidth; ++dx) {
                        const size_t candidateIndex =
                            static_cast<size_t>(x + dx) + static_cast<size_t>(z + runHeight) * S;
                        if (consumed[candidateIndex] || !plane[candidateIndex].valid ||
                            plane[candidateIndex].heightKey != plane[startIndex].heightKey ||
                            !sameMergeKey(plane[startIndex].key, plane[candidateIndex].key)) {
                            canGrow = false;
                            break;
                        }
                    }
                    if (canGrow) {
                        ++runHeight;
                    }
                }

                for (int dz = 0; dz < runHeight; ++dz) {
                    for (int dx = 0; dx < runWidth; ++dx) {
                        const size_t index = static_cast<size_t>(x + dx) + static_cast<size_t>(z + dz) * S;
                        consumed[index] = true;
                        mergedTopFaces[scToIndex(x + dx, y, z + dz)] = true;
                    }
                }

                const WaterTopCell& start = plane[startIndex];
                const float x0 = static_cast<float>(start.x);
                const float x1 = static_cast<float>(start.x + runWidth);
                const float z0 = static_cast<float>(start.z);
                const float z1 = static_cast<float>(start.z + runHeight);
                const float topY = static_cast<float>(start.y) + start.height;
                const std::array<glm::vec3, 4> corners = {
                    {{x0, topY, z1}, {x1, topY, z1}, {x1, topY, z0}, {x0, topY, z0}}};
                const std::array<glm::vec2, 4> faceUV = buildFaceUv(
                    static_cast<float>(runWidth), static_cast<float>(runHeight), start.renderData.uvQuarterTurns);
                appendFaceVertices(meshData.waterVertices, corners, faceUV, FACE_TOP, start.renderData);
                expandBoundsForCorners(meshData, corners);
                ++meshData.transparentFaceCountAfterGreedy;
            }
        }
    }
}

void addCrossedQuadsImpl(std::vector<BlockVertex>& vertices, const glm::vec3& pos, const BlockStateId stateId,
                         const BlockDef& def, const int x, const int y, const int z,
                         const SubChunkMeshingSnapshot& snapshot) {
    const StateTextureIndices& textures = BlockStateRegistry::getStateTextures(stateId);
    const float layer = static_cast<float>(textures.faceTop.firstLayer);
    const bool analyticLightOwnsEmission = getMeshBlockInfo(stateId).analyticLightOwnsEmission;

    uint8_t sunLevel = getResolvedSunlightSC(snapshot, x, y, z);
    uint8_t blockLevel = getResolvedBlockLightSC(snapshot, x, y, z);
    for (int d = 0; d < 6; ++d) {
        const int nx = x + kFaceNormals[static_cast<size_t>(d)].x;
        const int ny = y + kFaceNormals[static_cast<size_t>(d)].y;
        const int nz = z + kFaceNormals[static_cast<size_t>(d)].z;
        sunLevel = std::max(sunLevel, getResolvedSunlightSC(snapshot, nx, ny, nz));
        blockLevel = std::max(blockLevel, getResolvedBlockLightSC(snapshot, nx, ny, nz));
    }
    const float sunNormalized = lightToNormalized(sunLevel);
    const float blockNormalized = lightToNormalized(blockLevel);

    const std::array<glm::vec2, 4> quadUV = {{{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}};
    const std::array<int, 6> indices = {{0, 1, 2, 0, 2, 3}};
    uint8_t tintU = 0;
    uint8_t tintV = 0;
    const uint8_t tintKind = blockTintKindFromBiomeTint(def.biomeTint);
    if (tintKind != BlockTintKinds::NONE) {
        computeTintMapPosition(snapshot, x, z, tintU, tintV);
    }
    const float crossMarker = tintKind != BlockTintKinds::NONE ? CROSS_BIOME_TINT_MARKER : CROSS_FLOWER_MARKER;

    const auto emitQuad = [&](const std::array<glm::vec3, 4>& corners) {
        for (const int index : indices) {
            BlockVertex vertex = makeBlockVertex(
                pos.x + corners[static_cast<size_t>(index)].x, pos.y + corners[static_cast<size_t>(index)].y,
                pos.z + corners[static_cast<size_t>(index)].z, quadUV[static_cast<size_t>(index)].x,
                quadUV[static_cast<size_t>(index)].y, crossMarker, sunNormalized, blockNormalized, 3.0f, layer, 1.0f,
                0.0f, 0.0f, tintKind, tintU, tintV, def.derivativeMaterialId);
            setBlockVertexAnalyticLightOwnsEmission(vertex, analyticLightOwnsEmission);
            vertices.push_back(vertex);
        }
    };

    emitQuad(kCrossQuadA);
    emitQuad(kCrossQuadB);
}

// ── Torch mesh builder ──────────────────────────────────────────────────────
// Torch texture: 16×16 pixels, valid region = center 2 columns × bottom 10 rows.
// UV mapping:  U = [7/16, 9/16],  V = [6/16, 16/16]  (bottom-aligned)
//
// Geometry:
//   floor  — two thin crossed quads standing upright, centered in the block
//   north  — single quad in Z-min plane, offset toward -Z wall
//   south  — single quad in Z-max plane, offset toward +Z wall
//   east   — single quad in X-max plane, offset toward +X wall
//   west   — single quad in X-min plane, offset toward -X wall

// Torch opaque texels occupy inclusive pixel coordinates:
// left=7, right=8, top=6, bottom=15 on a 16x16 tile.
// We sample at texel centers to avoid pulling in the transparent neighbors.
constexpr float kTorchPixelLeft = 7.0f;
constexpr float kTorchPixelRight = 8.0f;
constexpr float kTorchPixelTop = 6.0f;
constexpr float kTorchPixelBottom = 15.0f;
constexpr float kTorchU0 = (kTorchPixelLeft + 0.5f) / 16.0f;
constexpr float kTorchU1 = (kTorchPixelRight + 0.5f) / 16.0f;
constexpr float kTorchSideV0 = (kTorchPixelTop + 0.5f) / 16.0f;
constexpr float kTorchSideV1 = (kTorchPixelBottom + 0.5f) / 16.0f;
constexpr float kTorchTopV0 = (kTorchPixelTop + 0.5f) / 16.0f;
constexpr float kTorchTopV1 = (kTorchPixelTop + 1.5f) / 16.0f;

// Torch half-width in world units (1 pixel = 1/16 block)
constexpr float kTorchHW = 1.0f / 16.0f;
constexpr float kTorchHeight = 10.0f / 16.0f;
constexpr float kFloorTorchBottom = 0.0f;
constexpr float kFloorTorchTop = kFloorTorchBottom + kTorchHeight;
constexpr float kWallTorchBottom = 3.0f / 16.0f;
constexpr float kWallTorchTop = kWallTorchBottom + kTorchHeight;
// Wall offset: how far the torch center sits from the wall
constexpr float kTorchWallOffset = 1.0f / 16.0f;

void addTorchCuboidImpl(std::vector<BlockVertex>& vertices, const glm::vec3& pos, const BlockStateId stateId,
                        const int x, const int y, const int z, const SubChunkMeshingSnapshot& snapshot) {
    const BlockDef& def = *getMeshBlockInfo(stateId).def;
    const StateTextureIndices& textures = BlockStateRegistry::getStateTextures(stateId);
    const bool analyticLightOwnsEmission = getMeshBlockInfo(stateId).analyticLightOwnsEmission;
    int tileIndex = textures.faceTop.firstLayer;
    if (tileIndex < 0)
        tileIndex = 0;
    const float layer = static_cast<float>(tileIndex);

    // Lighting: take max of self + all 6 neighbors (same as cross)
    uint8_t sunLevel = getResolvedSunlightSC(snapshot, x, y, z);
    uint8_t blockLevel = getResolvedBlockLightSC(snapshot, x, y, z);
    for (int d = 0; d < 6; ++d) {
        sunLevel = std::max(sunLevel, getResolvedSunlightSC(snapshot, x + kFaceNormals[static_cast<size_t>(d)].x,
                                                            y + kFaceNormals[static_cast<size_t>(d)].y,
                                                            z + kFaceNormals[static_cast<size_t>(d)].z));
        blockLevel = std::max(blockLevel, getResolvedBlockLightSC(snapshot, x + kFaceNormals[static_cast<size_t>(d)].x,
                                                                  y + kFaceNormals[static_cast<size_t>(d)].y,
                                                                  z + kFaceNormals[static_cast<size_t>(d)].z));
    }
    const float sunNorm = lightToNormalized(sunLevel);
    const float blockNorm = lightToNormalized(blockLevel);

    // Determine facing from block state
    uint16_t facingValue = PropIndices::FACING_FLOOR;
    if (PropIndices::FACING != PropIndices::INVALID) {
        facingValue = BlockStateRegistry::getPropertyIndex(stateId, PropIndices::FACING);
    }

    const std::array<int, 6> indices = {{0, 1, 2, 0, 2, 3}};

    const std::array<glm::vec2, 4> sideUV = {
        {{kTorchU0, kTorchSideV0}, {kTorchU1, kTorchSideV0}, {kTorchU1, kTorchSideV1}, {kTorchU0, kTorchSideV1}}};
    const std::array<glm::vec2, 4> topUV = {
        {{kTorchU0, kTorchTopV0}, {kTorchU1, kTorchTopV0}, {kTorchU1, kTorchTopV1}, {kTorchU0, kTorchTopV1}}};

    const auto emitFace = [&](const std::array<glm::vec3, 4>& corners, const int face,
                              const std::array<glm::vec2, 4>& uv) {
        for (const int idx : indices) {
            BlockVertex vertex = makeBlockVertex(
                pos.x + corners[static_cast<size_t>(idx)].x, pos.y + corners[static_cast<size_t>(idx)].y,
                pos.z + corners[static_cast<size_t>(idx)].z, uv[static_cast<size_t>(idx)].x,
                uv[static_cast<size_t>(idx)].y, static_cast<float>(face), sunNorm, blockNorm, 3.0f, layer, 1.0f, 0.0f,
                0.0f, BlockTintKinds::NONE, 0, 0, def.derivativeMaterialId);
            setBlockVertexAnalyticLightOwnsEmission(vertex, analyticLightOwnsEmission);
            vertices.push_back(vertex);
        }
    };

    float x0 = 0.5f - kTorchHW;
    float x1 = 0.5f + kTorchHW;
    float z0 = 0.5f - kTorchHW;
    float z1 = 0.5f + kTorchHW;
    float y0 = kFloorTorchBottom;
    float y1 = kFloorTorchTop;
    const auto emitQuad = [&](const std::array<glm::vec3, 4>& corners) {
        emitFace(corners, FACE_FRONT, sideUV);
    };

    if (facingValue == PropIndices::FACING_FLOOR) {
        // ── Floor torch: two thin crossed quads, centered ──
        // Quad A: diagonal along (X+Z)
        emitQuad({{{0.5f - kTorchHW, kFloorTorchBottom, 0.5f - kTorchHW},
                   {0.5f + kTorchHW, kFloorTorchBottom, 0.5f + kTorchHW},
                   {0.5f + kTorchHW, kFloorTorchTop, 0.5f + kTorchHW},
                   {0.5f - kTorchHW, kFloorTorchTop, 0.5f - kTorchHW}}});
        // Quad B: diagonal along (X-Z)
        emitQuad({{{0.5f + kTorchHW, kFloorTorchBottom, 0.5f - kTorchHW},
                   {0.5f - kTorchHW, kFloorTorchBottom, 0.5f + kTorchHW},
                   {0.5f - kTorchHW, kFloorTorchTop, 0.5f + kTorchHW},
                   {0.5f + kTorchHW, kFloorTorchTop, 0.5f - kTorchHW}}});
    } else if (facingValue == PropIndices::FACING_NORTH) {
        // ── Wall torch on -Z face ──
        const float cz = kTorchWallOffset;
        emitQuad({{{0.5f - kTorchHW, kWallTorchBottom, cz - kTorchHW},
                   {0.5f + kTorchHW, kWallTorchBottom, cz + kTorchHW},
                   {0.5f + kTorchHW, kWallTorchTop, cz + kTorchHW},
                   {0.5f - kTorchHW, kWallTorchTop, cz - kTorchHW}}});
    } else if (facingValue == PropIndices::FACING_SOUTH) {
        // ── Wall torch on +Z face ──
        const float cz = 1.0f - kTorchWallOffset;
        emitQuad({{{0.5f + kTorchHW, kWallTorchBottom, cz + kTorchHW},
                   {0.5f - kTorchHW, kWallTorchBottom, cz - kTorchHW},
                   {0.5f - kTorchHW, kWallTorchTop, cz - kTorchHW},
                   {0.5f + kTorchHW, kWallTorchTop, cz + kTorchHW}}});
    } else if (facingValue == PropIndices::FACING_WEST) {
        // ── Wall torch on -X face ──
        const float cx = kTorchWallOffset;
        emitQuad({{{cx + kTorchHW, kWallTorchBottom, 0.5f - kTorchHW},
                   {cx - kTorchHW, kWallTorchBottom, 0.5f + kTorchHW},
                   {cx - kTorchHW, kWallTorchTop, 0.5f + kTorchHW},
                   {cx + kTorchHW, kWallTorchTop, 0.5f - kTorchHW}}});
    } else if (facingValue == PropIndices::FACING_EAST) {
        // ── Wall torch on +X face ──
        const float cx = 1.0f - kTorchWallOffset;
        emitQuad({{{cx - kTorchHW, kWallTorchBottom, 0.5f + kTorchHW},
                   {cx + kTorchHW, kWallTorchBottom, 0.5f - kTorchHW},
                   {cx + kTorchHW, kWallTorchTop, 0.5f - kTorchHW},
                   {cx - kTorchHW, kWallTorchTop, 0.5f + kTorchHW}}});
    }
}

void addTorchPrismImpl(std::vector<BlockVertex>& vertices, const glm::vec3& pos, const BlockStateId stateId,
                       const int x, const int y, const int z, const SubChunkMeshingSnapshot& snapshot) {
    const BlockDef& def = *getMeshBlockInfo(stateId).def;
    const StateTextureIndices& textures = BlockStateRegistry::getStateTextures(stateId);
    const float layer = static_cast<float>(textures.faceTop.firstLayer);
    const bool analyticLightOwnsEmission = getMeshBlockInfo(stateId).analyticLightOwnsEmission;

    uint8_t sunLevel = getResolvedSunlightSC(snapshot, x, y, z);
    uint8_t blockLevel = getResolvedBlockLightSC(snapshot, x, y, z);
    for (int d = 0; d < 6; ++d) {
        sunLevel = std::max(sunLevel, getResolvedSunlightSC(snapshot, x + kFaceNormals[static_cast<size_t>(d)].x,
                                                            y + kFaceNormals[static_cast<size_t>(d)].y,
                                                            z + kFaceNormals[static_cast<size_t>(d)].z));
        blockLevel = std::max(blockLevel, getResolvedBlockLightSC(snapshot, x + kFaceNormals[static_cast<size_t>(d)].x,
                                                                  y + kFaceNormals[static_cast<size_t>(d)].y,
                                                                  z + kFaceNormals[static_cast<size_t>(d)].z));
    }
    const float sunNorm = lightToNormalized(sunLevel);
    const float blockNorm = lightToNormalized(blockLevel);

    uint16_t facingValue = PropIndices::FACING_FLOOR;
    if (PropIndices::FACING != PropIndices::INVALID) {
        facingValue = BlockStateRegistry::getPropertyIndex(stateId, PropIndices::FACING);
    }

    const std::array<int, 6> indices = {{0, 1, 2, 0, 2, 3}};
    const std::array<glm::vec2, 4> sideUV = {
        {{kTorchU0, kTorchSideV0}, {kTorchU1, kTorchSideV0}, {kTorchU1, kTorchSideV1}, {kTorchU0, kTorchSideV1}}};
    const std::array<glm::vec2, 4> topUV = {
        {{kTorchU0, kTorchTopV0}, {kTorchU1, kTorchTopV0}, {kTorchU1, kTorchTopV1}, {kTorchU0, kTorchTopV1}}};

    const auto emitFace = [&](const std::array<glm::vec3, 4>& corners, const int face,
                              const std::array<glm::vec2, 4>& uv) {
        for (const int idx : indices) {
            BlockVertex vertex = makeBlockVertex(
                pos.x + corners[static_cast<size_t>(idx)].x, pos.y + corners[static_cast<size_t>(idx)].y,
                pos.z + corners[static_cast<size_t>(idx)].z, uv[static_cast<size_t>(idx)].x,
                uv[static_cast<size_t>(idx)].y, static_cast<float>(face), sunNorm, blockNorm, 3.0f, layer, 1.0f, 0.0f,
                0.0f, BlockTintKinds::NONE, 0, 0, def.derivativeMaterialId);
            setBlockVertexAnalyticLightOwnsEmission(vertex, analyticLightOwnsEmission);
            vertices.push_back(vertex);
        }
    };

    float x0 = 0.5f - kTorchHW;
    float x1 = 0.5f + kTorchHW;
    float z0 = 0.5f - kTorchHW;
    float z1 = 0.5f + kTorchHW;
    float y0 = kFloorTorchBottom;
    float y1 = kFloorTorchTop;

    if (facingValue == PropIndices::FACING_NORTH) {
        z0 = 0.0f;
        z1 = 2.0f * kTorchHW;
        y0 = kWallTorchBottom;
        y1 = kWallTorchTop;
    } else if (facingValue == PropIndices::FACING_SOUTH) {
        z0 = 1.0f - 2.0f * kTorchHW;
        z1 = 1.0f;
        y0 = kWallTorchBottom;
        y1 = kWallTorchTop;
    } else if (facingValue == PropIndices::FACING_WEST) {
        x0 = 0.0f;
        x1 = 2.0f * kTorchHW;
        y0 = kWallTorchBottom;
        y1 = kWallTorchTop;
    } else if (facingValue == PropIndices::FACING_EAST) {
        x0 = 1.0f - 2.0f * kTorchHW;
        x1 = 1.0f;
        y0 = kWallTorchBottom;
        y1 = kWallTorchTop;
    }

    emitFace({{{x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}}}, FACE_TOP, topUV);
    emitFace({{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}}, FACE_BOTTOM, topUV);
    emitFace({{{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}}, FACE_FRONT, sideUV);
    emitFace({{{x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}}}, FACE_BACK, sideUV);
    emitFace({{{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}}}, FACE_LEFT, sideUV);
    emitFace({{{x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}}}, FACE_RIGHT, sideUV);
}

constexpr float kTorchModelPixel = 1.0f / 16.0f;
constexpr float kTorchModelCoreMin = 7.0f * kTorchModelPixel;
constexpr float kTorchModelCoreMax = 9.0f * kTorchModelPixel;
constexpr float kTorchModelCoreTop = 10.0f * kTorchModelPixel;

struct TorchModelUvRect {
    float u0;
    float v0;
    float u1;
    float v1;
};

TorchModelUvRect makeTorchModelSourceUvRect(const float left, const float top, const float right, const float bottom) {
    return {left * kTorchModelPixel, 1.0f - bottom * kTorchModelPixel, right * kTorchModelPixel,
            1.0f - top * kTorchModelPixel};
}

glm::vec3 transformTorchModelPoint(const glm::mat4& transform, const glm::vec3& point) {
    return glm::vec3(transform * glm::vec4(point, 1.0f));
}

glm::mat4 makeTorchModelRotation(const float angleDegrees, const glm::vec3& axis, const glm::vec3& origin) {
    glm::mat4 transform(1.0f);
    transform = glm::translate(transform, origin);
    transform = glm::rotate(transform, glm::radians(angleDegrees), axis);
    transform = glm::translate(transform, -origin);
    return transform;
}

glm::mat4 buildWallTorchModelTransform(const uint16_t facingValue) {
    const glm::mat4 tilt = makeTorchModelRotation(-22.5f, glm::vec3(0.0f, 0.0f, 1.0f),
                                                  glm::vec3(0.0f, 3.5f * kTorchModelPixel, 8.0f * kTorchModelPixel));

    float yDegrees = 0.0f;
    if (facingValue == PropIndices::FACING_NORTH) {
        yDegrees = 90.0f;
    } else if (facingValue == PropIndices::FACING_SOUTH) {
        yDegrees = -90.0f;
    } else if (facingValue == PropIndices::FACING_WEST) {
        yDegrees = 180.0f;
    } else if (facingValue == PropIndices::FACING_EAST) {
        yDegrees = 0.0f;
    }

    const glm::mat4 yaw = makeTorchModelRotation(yDegrees, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.5f, 0.5f, 0.5f));
    return yaw * tilt;
}

void emitTorchModelFace(std::vector<BlockVertex>& vertices, const glm::vec3& pos, const float layer,
                        const float sunNorm, const float blockNorm, const int face,
                        const std::array<glm::vec3, 4>& localCorners, const TorchModelUvRect& uvRect,
                        const uint8_t derivativeMaterialId, const bool analyticLightOwnsEmission,
                        const glm::mat4& transform = glm::mat4(1.0f)) {
    const std::array<int, 6> indices = {{0, 1, 2, 0, 2, 3}};
    const std::array<glm::vec2, 4> uv = {
        {{uvRect.u0, uvRect.v0}, {uvRect.u1, uvRect.v0}, {uvRect.u1, uvRect.v1}, {uvRect.u0, uvRect.v1}}};

    for (const int idx : indices) {
        const glm::vec3 localPos = transformTorchModelPoint(transform, localCorners[static_cast<size_t>(idx)]);
        BlockVertex vertex = makeBlockVertex(pos.x + localPos.x, pos.y + localPos.y, pos.z + localPos.z,
                                             uv[static_cast<size_t>(idx)].x, uv[static_cast<size_t>(idx)].y,
                                             static_cast<float>(face), sunNorm, blockNorm, 3.0f, layer, 1.0f, 0.0f,
                                             0.0f, BlockTintKinds::NONE, 0, 0, derivativeMaterialId);
        setBlockVertexAnalyticLightOwnsEmission(vertex, analyticLightOwnsEmission);
        vertices.push_back(vertex);
    }
}

void emitTorchModelCuboidFaces(std::vector<BlockVertex>& vertices, const glm::vec3& pos, const float layer,
                               const float sunNorm, const float blockNorm, const glm::vec3& from, const glm::vec3& to,
                               const glm::mat4& transform, const bool emitTop, const TorchModelUvRect& topUv,
                               const bool emitBottom, const TorchModelUvRect& bottomUv, const bool emitFront,
                               const TorchModelUvRect& frontUv, const bool emitBack, const TorchModelUvRect& backUv,
                               const bool emitLeft, const TorchModelUvRect& leftUv, const bool emitRight,
                               const TorchModelUvRect& rightUv, const uint8_t derivativeMaterialId,
                               const bool analyticLightOwnsEmission) {
    if (emitTop) {
        emitTorchModelFace(vertices, pos, layer, sunNorm, blockNorm, FACE_TOP,
                           {{{from.x, to.y, to.z}, {to.x, to.y, to.z}, {to.x, to.y, from.z}, {from.x, to.y, from.z}}},
                           topUv, derivativeMaterialId, analyticLightOwnsEmission, transform);
    }
    if (emitBottom) {
        emitTorchModelFace(
            vertices, pos, layer, sunNorm, blockNorm, FACE_BOTTOM,
            {{{from.x, from.y, from.z}, {to.x, from.y, from.z}, {to.x, from.y, to.z}, {from.x, from.y, to.z}}},
            bottomUv, derivativeMaterialId, analyticLightOwnsEmission, transform);
    }
    if (emitFront) {
        emitTorchModelFace(vertices, pos, layer, sunNorm, blockNorm, FACE_FRONT,
                           {{{from.x, from.y, to.z}, {to.x, from.y, to.z}, {to.x, to.y, to.z}, {from.x, to.y, to.z}}},
                           frontUv, derivativeMaterialId, analyticLightOwnsEmission, transform);
    }
    if (emitBack) {
        emitTorchModelFace(
            vertices, pos, layer, sunNorm, blockNorm, FACE_BACK,
            {{{to.x, from.y, from.z}, {from.x, from.y, from.z}, {from.x, to.y, from.z}, {to.x, to.y, from.z}}}, backUv,
            derivativeMaterialId, analyticLightOwnsEmission, transform);
    }
    if (emitLeft) {
        emitTorchModelFace(
            vertices, pos, layer, sunNorm, blockNorm, FACE_LEFT,
            {{{from.x, from.y, from.z}, {from.x, from.y, to.z}, {from.x, to.y, to.z}, {from.x, to.y, from.z}}}, leftUv,
            derivativeMaterialId, analyticLightOwnsEmission, transform);
    }
    if (emitRight) {
        emitTorchModelFace(vertices, pos, layer, sunNorm, blockNorm, FACE_RIGHT,
                           {{{to.x, from.y, to.z}, {to.x, from.y, from.z}, {to.x, to.y, from.z}, {to.x, to.y, to.z}}},
                           rightUv, derivativeMaterialId, analyticLightOwnsEmission, transform);
    }
}

void addTorchTemplateImpl(std::vector<BlockVertex>& vertices, const glm::vec3& pos, const BlockStateId stateId,
                          const int x, const int y, const int z, const SubChunkMeshingSnapshot& snapshot) {
    const BlockDef& def = *getMeshBlockInfo(stateId).def;
    const StateTextureIndices& textures = BlockStateRegistry::getStateTextures(stateId);
    const float layer = static_cast<float>(textures.faceTop.firstLayer);
    const bool analyticLightOwnsEmission = getMeshBlockInfo(stateId).analyticLightOwnsEmission;

    uint8_t sunLevel = getResolvedSunlightSC(snapshot, x, y, z);
    uint8_t blockLevel = getResolvedBlockLightSC(snapshot, x, y, z);
    for (int d = 0; d < 6; ++d) {
        sunLevel = std::max(sunLevel, getResolvedSunlightSC(snapshot, x + kFaceNormals[static_cast<size_t>(d)].x,
                                                            y + kFaceNormals[static_cast<size_t>(d)].y,
                                                            z + kFaceNormals[static_cast<size_t>(d)].z));
        blockLevel = std::max(blockLevel, getResolvedBlockLightSC(snapshot, x + kFaceNormals[static_cast<size_t>(d)].x,
                                                                  y + kFaceNormals[static_cast<size_t>(d)].y,
                                                                  z + kFaceNormals[static_cast<size_t>(d)].z));
    }
    const float sunNorm = lightToNormalized(sunLevel);
    const float blockNorm = lightToNormalized(blockLevel);

    uint16_t facingValue = PropIndices::FACING_FLOOR;
    if (PropIndices::FACING != PropIndices::INVALID) {
        facingValue = BlockStateRegistry::getPropertyIndex(stateId, PropIndices::FACING);
    }

    const TorchModelUvRect kTorchTopUv = makeTorchModelSourceUvRect(7.0f, 6.0f, 9.0f, 8.0f);
    const TorchModelUvRect kTorchBottomUv = makeTorchModelSourceUvRect(7.0f, 13.0f, 9.0f, 15.0f);
    const TorchModelUvRect kTorchFullUv = makeTorchModelSourceUvRect(0.0f, 0.0f, 16.0f, 16.0f);

    if (facingValue == PropIndices::FACING_FLOOR) {
        emitTorchModelCuboidFaces(vertices, pos, layer, sunNorm, blockNorm,
                                  glm::vec3(kTorchModelCoreMin, 0.0f, kTorchModelCoreMin),
                                  glm::vec3(kTorchModelCoreMax, kTorchModelCoreTop, kTorchModelCoreMax),
                                  glm::mat4(1.0f), true, kTorchTopUv, true, kTorchBottomUv, false, kTorchFullUv, false,
                                  kTorchFullUv, false, kTorchFullUv, false, kTorchFullUv, def.derivativeMaterialId,
                                  analyticLightOwnsEmission);
        emitTorchModelCuboidFaces(vertices, pos, layer, sunNorm, blockNorm, glm::vec3(kTorchModelCoreMin, 0.0f, 0.0f),
                                  glm::vec3(kTorchModelCoreMax, 1.0f, 1.0f), glm::mat4(1.0f), false, kTorchFullUv,
                                  false, kTorchFullUv, false, kTorchFullUv, false, kTorchFullUv, true, kTorchFullUv,
                                  true, kTorchFullUv, def.derivativeMaterialId, analyticLightOwnsEmission);
        emitTorchModelCuboidFaces(vertices, pos, layer, sunNorm, blockNorm, glm::vec3(0.0f, 0.0f, kTorchModelCoreMin),
                                  glm::vec3(1.0f, 1.0f, kTorchModelCoreMax), glm::mat4(1.0f), false, kTorchFullUv,
                                  false, kTorchFullUv, true, kTorchFullUv, true, kTorchFullUv, false, kTorchFullUv,
                                  false, kTorchFullUv, def.derivativeMaterialId, analyticLightOwnsEmission);
        return;
    }

    const glm::mat4 wallTransform = buildWallTorchModelTransform(facingValue);
    emitTorchModelCuboidFaces(vertices, pos, layer, sunNorm, blockNorm,
                              glm::vec3(-1.0f * kTorchModelPixel, 3.5f * kTorchModelPixel, 7.0f * kTorchModelPixel),
                              glm::vec3(1.0f * kTorchModelPixel, 13.5f * kTorchModelPixel, 9.0f * kTorchModelPixel),
                              wallTransform, true, kTorchTopUv, true, kTorchBottomUv, false, kTorchFullUv, false,
                              kTorchFullUv, false, kTorchFullUv, false, kTorchFullUv, def.derivativeMaterialId,
                              analyticLightOwnsEmission);
    emitTorchModelCuboidFaces(vertices, pos, layer, sunNorm, blockNorm,
                              glm::vec3(-1.0f * kTorchModelPixel, 3.5f * kTorchModelPixel, 0.0f),
                              glm::vec3(1.0f * kTorchModelPixel, 19.5f * kTorchModelPixel, 1.0f), wallTransform, false,
                              kTorchFullUv, false, kTorchFullUv, false, kTorchFullUv, false, kTorchFullUv, true,
                              kTorchFullUv, true, kTorchFullUv, def.derivativeMaterialId,
                              analyticLightOwnsEmission);
    emitTorchModelCuboidFaces(vertices, pos, layer, sunNorm, blockNorm,
                              glm::vec3(-8.0f * kTorchModelPixel, 3.5f * kTorchModelPixel, 7.0f * kTorchModelPixel),
                              glm::vec3(8.0f * kTorchModelPixel, 19.5f * kTorchModelPixel, 9.0f * kTorchModelPixel),
                              wallTransform, false, kTorchFullUv, false, kTorchFullUv, true, kTorchFullUv, true,
                              kTorchFullUv, false, kTorchFullUv, false, kTorchFullUv, def.derivativeMaterialId,
                              analyticLightOwnsEmission);
}

constexpr float kFacePlaneSurfaceOffset = 1.0f / 128.0f;

uint16_t requireFacePlaneFacing(const BlockStateId stateId) {
    if (PropIndices::FACING == PropIndices::INVALID) {
        failChunkMesher("Face plane mesh requires the facing property");
    }
    const uint16_t facing = BlockStateRegistry::getPropertyIndex(stateId, PropIndices::FACING);
    if (facing == BlockStateRegistry::INVALID_INDEX) {
        failChunkMesher("Face plane mesh requires a facing state value");
    }
    return facing;
}

int facePlaneRenderFace(const uint16_t facing) {
    if (facing == PropIndices::FACING_FLOOR) {
        return FACE_TOP;
    }
    if (facing == PropIndices::FACING_CEILING) {
        return FACE_BOTTOM;
    }
    if (facing == PropIndices::FACING_NORTH) {
        return FACE_BACK;
    }
    if (facing == PropIndices::FACING_SOUTH) {
        return FACE_FRONT;
    }
    if (facing == PropIndices::FACING_EAST) {
        return FACE_RIGHT;
    }
    if (facing == PropIndices::FACING_WEST) {
        return FACE_LEFT;
    }
    failChunkMesher("Face plane mesh received an unsupported facing value");
}

std::array<glm::vec3, 4> buildFacePlaneCorners(const glm::vec3& pos, const uint16_t facing) {
    const float nearMin = kFacePlaneSurfaceOffset;
    const float nearMax = 1.0f - kFacePlaneSurfaceOffset;

    if (facing == PropIndices::FACING_FLOOR) {
        const float y = nearMin;
        return {{{pos.x + 0.0f, pos.y + y, pos.z + 1.0f},
                 {pos.x + 1.0f, pos.y + y, pos.z + 1.0f},
                 {pos.x + 1.0f, pos.y + y, pos.z + 0.0f},
                 {pos.x + 0.0f, pos.y + y, pos.z + 0.0f}}};
    }
    if (facing == PropIndices::FACING_CEILING) {
        const float y = nearMax;
        return {{{pos.x + 0.0f, pos.y + y, pos.z + 0.0f},
                 {pos.x + 1.0f, pos.y + y, pos.z + 0.0f},
                 {pos.x + 1.0f, pos.y + y, pos.z + 1.0f},
                 {pos.x + 0.0f, pos.y + y, pos.z + 1.0f}}};
    }
    if (facing == PropIndices::FACING_NORTH) {
        const float z = nearMax;
        return {{{pos.x + 1.0f, pos.y + 0.0f, pos.z + z},
                 {pos.x + 0.0f, pos.y + 0.0f, pos.z + z},
                 {pos.x + 0.0f, pos.y + 1.0f, pos.z + z},
                 {pos.x + 1.0f, pos.y + 1.0f, pos.z + z}}};
    }
    if (facing == PropIndices::FACING_SOUTH) {
        const float z = nearMin;
        return {{{pos.x + 0.0f, pos.y + 0.0f, pos.z + z},
                 {pos.x + 1.0f, pos.y + 0.0f, pos.z + z},
                 {pos.x + 1.0f, pos.y + 1.0f, pos.z + z},
                 {pos.x + 0.0f, pos.y + 1.0f, pos.z + z}}};
    }
    if (facing == PropIndices::FACING_EAST) {
        const float x = nearMin;
        return {{{pos.x + x, pos.y + 0.0f, pos.z + 1.0f},
                 {pos.x + x, pos.y + 0.0f, pos.z + 0.0f},
                 {pos.x + x, pos.y + 1.0f, pos.z + 0.0f},
                 {pos.x + x, pos.y + 1.0f, pos.z + 1.0f}}};
    }
    if (facing == PropIndices::FACING_WEST) {
        const float x = nearMax;
        return {{{pos.x + x, pos.y + 0.0f, pos.z + 0.0f},
                 {pos.x + x, pos.y + 0.0f, pos.z + 1.0f},
                 {pos.x + x, pos.y + 1.0f, pos.z + 1.0f},
                 {pos.x + x, pos.y + 1.0f, pos.z + 0.0f}}};
    }
    failChunkMesher("Face plane mesh received an unsupported facing value");
}

void requireRedstoneWireMeshProperties() {
    if (PropIndices::FACING == PropIndices::INVALID || PropIndices::POWER == PropIndices::INVALID ||
        PropIndices::NORTH == PropIndices::INVALID || PropIndices::SOUTH == PropIndices::INVALID ||
        PropIndices::EAST == PropIndices::INVALID || PropIndices::WEST == PropIndices::INVALID ||
        PropIndices::FACING_FLOOR == PropIndices::INVALID || PropIndices::FACING_CEILING == PropIndices::INVALID ||
        PropIndices::NORTH_NONE == PropIndices::INVALID || PropIndices::NORTH_SIDE == PropIndices::INVALID ||
        PropIndices::SOUTH_NONE == PropIndices::INVALID || PropIndices::SOUTH_SIDE == PropIndices::INVALID ||
        PropIndices::EAST_NONE == PropIndices::INVALID || PropIndices::EAST_SIDE == PropIndices::INVALID ||
        PropIndices::WEST_NONE == PropIndices::INVALID || PropIndices::WEST_SIDE == PropIndices::INVALID ||
        PropIndices::POWER_0 == PropIndices::INVALID || PropIndices::POWER_1 == PropIndices::INVALID ||
        PropIndices::POWER_2 == PropIndices::INVALID || PropIndices::POWER_3 == PropIndices::INVALID ||
        PropIndices::POWER_4 == PropIndices::INVALID || PropIndices::POWER_5 == PropIndices::INVALID ||
        PropIndices::POWER_6 == PropIndices::INVALID || PropIndices::POWER_7 == PropIndices::INVALID ||
        PropIndices::POWER_8 == PropIndices::INVALID || PropIndices::POWER_9 == PropIndices::INVALID ||
        PropIndices::POWER_10 == PropIndices::INVALID || PropIndices::POWER_11 == PropIndices::INVALID ||
        PropIndices::POWER_12 == PropIndices::INVALID || PropIndices::POWER_13 == PropIndices::INVALID ||
        PropIndices::POWER_14 == PropIndices::INVALID || PropIndices::POWER_15 == PropIndices::INVALID) {
        failChunkMesher("Redstone wire mesh requires facing, power, and horizontal connection properties");
    }
}

uint8_t redstonePowerLevel(const BlockStateId stateId) {
    const uint16_t powerValue = BlockStateRegistry::getPropertyIndex(stateId, PropIndices::POWER);
    static const std::array<uint16_t, 16> kPowerValues = {
        {PropIndices::POWER_0, PropIndices::POWER_1, PropIndices::POWER_2, PropIndices::POWER_3, PropIndices::POWER_4,
         PropIndices::POWER_5, PropIndices::POWER_6, PropIndices::POWER_7, PropIndices::POWER_8, PropIndices::POWER_9,
         PropIndices::POWER_10, PropIndices::POWER_11, PropIndices::POWER_12, PropIndices::POWER_13,
         PropIndices::POWER_14, PropIndices::POWER_15}};

    for (size_t i = 0; i < kPowerValues.size(); ++i) {
        if (powerValue == kPowerValues[i]) {
            return static_cast<uint8_t>(i);
        }
    }

    failChunkMesher("Redstone wire mesh received an unsupported power value");
}

// Returns 0 for "none" and 1 for "side".
// Throws if the property value is not one of the recognized connection states.
uint8_t redstoneWireConnectionLevel(const BlockStateId stateId, const uint16_t property, const uint16_t noneValue,
                                    const uint16_t sideValue, const char* propertyName) {
    const uint16_t value = BlockStateRegistry::getPropertyIndex(stateId, property);
    if (value == noneValue) {
        return 0;
    }
    if (value == sideValue) {
        return 1;
    }
    failChunkMesher(std::string("Redstone wire mesh received an unsupported ") + propertyName + " value");
}

const AnimatedTextureRef& requireNamedTextureRef(const BlockDef& def, const char* name) {
    const auto it = def.namedTextureRefs.find(name);
    if (it == def.namedTextureRefs.end()) {
        failChunkMesher("Redstone wire mesh requires named texture: " + std::string(name));
    }
    return it->second;
}

enum class PlanarWireSegmentDirection : uint8_t { NegativeA, PositiveA, NegativeB, PositiveB };

struct PlanarWireSegmentRect {
    float a0 = 0.0f;
    float b0 = 0.0f;
    float a1 = 1.0f;
    float b1 = 1.0f;
};

PlanarWireSegmentDirection planarWireSegmentDirection(const uint16_t facing, const uint16_t property) {
    const bool horizontalFace = facing == PropIndices::FACING_FLOOR || facing == PropIndices::FACING_CEILING;
    if (property == PropIndices::NORTH) {
        return horizontalFace ? PlanarWireSegmentDirection::NegativeB : PlanarWireSegmentDirection::PositiveB;
    }
    if (property == PropIndices::SOUTH) {
        return horizontalFace ? PlanarWireSegmentDirection::PositiveB : PlanarWireSegmentDirection::NegativeB;
    }
    if (property == PropIndices::EAST) {
        return PlanarWireSegmentDirection::PositiveA;
    }
    if (property == PropIndices::WEST) {
        return PlanarWireSegmentDirection::NegativeA;
    }
    failChunkMesher("Redstone wire segment received an unsupported connection property");
}

PlanarWireSegmentRect planarWireSegmentRect(const PlanarWireSegmentDirection direction) {
    switch (direction) {
    case PlanarWireSegmentDirection::NegativeA: return {0.0f, 0.0f, 0.5f, 1.0f};
    case PlanarWireSegmentDirection::PositiveA: return {0.5f, 0.0f, 1.0f, 1.0f};
    case PlanarWireSegmentDirection::NegativeB: return {0.0f, 0.0f, 1.0f, 0.5f};
    case PlanarWireSegmentDirection::PositiveB: return {0.0f, 0.5f, 1.0f, 1.0f};
    }
    failChunkMesher("Redstone wire segment received an unsupported planar direction");
}

std::array<glm::vec2, 4> faceWireQuadLocalCoords(const uint16_t facing, const PlanarWireSegmentRect& rect) {
    if (facing == PropIndices::FACING_FLOOR || facing == PropIndices::FACING_NORTH) {
        return {{{rect.a0, rect.b1}, {rect.a1, rect.b1}, {rect.a1, rect.b0}, {rect.a0, rect.b0}}};
    }
    if (facing == PropIndices::FACING_CEILING || facing == PropIndices::FACING_SOUTH ||
        facing == PropIndices::FACING_WEST) {
        return {{{rect.a0, rect.b0}, {rect.a1, rect.b0}, {rect.a1, rect.b1}, {rect.a0, rect.b1}}};
    }
    if (facing == PropIndices::FACING_EAST) {
        return {{{rect.a1, rect.b0}, {rect.a0, rect.b0}, {rect.a0, rect.b1}, {rect.a1, rect.b1}}};
    }
    failChunkMesher("Redstone wire segment received an unsupported facing value");
}

glm::vec2 planarWireSegmentUv(const PlanarWireSegmentDirection direction, const glm::vec2& local) {
    switch (direction) {
    case PlanarWireSegmentDirection::NegativeA: return {1.0f - local.y, 0.5f - local.x};
    case PlanarWireSegmentDirection::PositiveA: return {local.y, local.x - 0.5f};
    case PlanarWireSegmentDirection::NegativeB: return {local.x, 0.5f - local.y};
    case PlanarWireSegmentDirection::PositiveB: return {local.x, 1.5f - local.y};
    }
    failChunkMesher("Redstone wire segment received an unsupported planar direction");
}

std::array<glm::vec2, 4> buildPlanarWireSegmentUv(const uint16_t facing, const uint16_t property) {
    const PlanarWireSegmentDirection direction = planarWireSegmentDirection(facing, property);
    const PlanarWireSegmentRect rect = planarWireSegmentRect(direction);
    const std::array<glm::vec2, 4> localCoords = faceWireQuadLocalCoords(facing, rect);
    return {{
        planarWireSegmentUv(direction, localCoords[0]),
        planarWireSegmentUv(direction, localCoords[1]),
        planarWireSegmentUv(direction, localCoords[2]),
        planarWireSegmentUv(direction, localCoords[3]),
    }};
}

std::array<glm::vec3, 4> buildFloorWireQuad(const glm::vec3& pos, const float x0, const float z0, const float x1,
                                            const float z1) {
    const float y = pos.y + kFacePlaneSurfaceOffset;
    return {{{pos.x + x0, y, pos.z + z1},
             {pos.x + x1, y, pos.z + z1},
             {pos.x + x1, y, pos.z + z0},
             {pos.x + x0, y, pos.z + z0}}};
}

// Builds a wire quad on any attachable face. The first coordinate maps to X on
// floor/ceiling/north/south faces and to Z on east/west faces. The second
// coordinate maps to Z on horizontal faces and to Y on wall faces.
std::array<glm::vec3, 4> buildFaceWireQuad(const glm::vec3& pos, const uint16_t facing, const float a0, const float b0,
                                           const float a1, const float b1) {
    const float nearMin = kFacePlaneSurfaceOffset;
    const float nearMax = 1.0f - kFacePlaneSurfaceOffset;

    if (facing == PropIndices::FACING_FLOOR) {
        return buildFloorWireQuad(pos, a0, b0, a1, b1);
    }
    if (facing == PropIndices::FACING_CEILING) {
        const float y = pos.y + nearMax;
        return {{{pos.x + a0, y, pos.z + b0},
                 {pos.x + a1, y, pos.z + b0},
                 {pos.x + a1, y, pos.z + b1},
                 {pos.x + a0, y, pos.z + b1}}};
    }
    if (facing == PropIndices::FACING_NORTH) {
        const float z = pos.z + nearMax;
        return {{{pos.x + a0, pos.y + b1, z},
                 {pos.x + a1, pos.y + b1, z},
                 {pos.x + a1, pos.y + b0, z},
                 {pos.x + a0, pos.y + b0, z}}};
    }
    if (facing == PropIndices::FACING_SOUTH) {
        const float z = pos.z + nearMin;
        return {{{pos.x + a0, pos.y + b0, z},
                 {pos.x + a1, pos.y + b0, z},
                 {pos.x + a1, pos.y + b1, z},
                 {pos.x + a0, pos.y + b1, z}}};
    }
    if (facing == PropIndices::FACING_EAST) {
        const float x = pos.x + nearMin;
        return {{{x, pos.y + b0, pos.z + a1},
                 {x, pos.y + b0, pos.z + a0},
                 {x, pos.y + b1, pos.z + a0},
                 {x, pos.y + b1, pos.z + a1}}};
    }
    if (facing == PropIndices::FACING_WEST) {
        const float x = pos.x + nearMax;
        return {{{x, pos.y + b0, pos.z + a0},
                 {x, pos.y + b0, pos.z + a1},
                 {x, pos.y + b1, pos.z + a1},
                 {x, pos.y + b1, pos.z + a0}}};
    }
    failChunkMesher("Redstone wire quad received an unsupported facing value");
}

std::array<glm::vec3, 4> buildPlanarWireSegment(const glm::vec3& pos, const uint16_t facing, const uint16_t property) {
    const PlanarWireSegmentRect rect = planarWireSegmentRect(planarWireSegmentDirection(facing, property));
    return buildFaceWireQuad(pos, facing, rect.a0, rect.b0, rect.a1, rect.b1);
}

std::array<glm::vec3, 4> buildRotatedFloorWireSegment(const glm::vec3& pos, const uint16_t rotY) {
    const float y = kFacePlaneSurfaceOffset;
    std::array<glm::vec3, 4> corners = {{{0.0f, y, 0.5f}, {1.0f, y, 0.5f}, {1.0f, y, 0.0f}, {0.0f, y, 0.0f}}};
    for (glm::vec3& corner : corners) {
        corner = rotatePointY90(corner, rotY) + pos;
    }
    return corners;
}

std::array<glm::vec2, 4> buildUvRect(const float u0, const float v0, const float u1, const float v1) {
    return {{{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}}};
}

uint16_t redstonePowerPropertyValue(const uint8_t power) {
    static const std::array<uint16_t, 16> kPowerValues = {
        {PropIndices::POWER_0, PropIndices::POWER_1, PropIndices::POWER_2, PropIndices::POWER_3, PropIndices::POWER_4,
         PropIndices::POWER_5, PropIndices::POWER_6, PropIndices::POWER_7, PropIndices::POWER_8, PropIndices::POWER_9,
         PropIndices::POWER_10, PropIndices::POWER_11, PropIndices::POWER_12, PropIndices::POWER_13,
         PropIndices::POWER_14, PropIndices::POWER_15}};
    if (power >= kPowerValues.size()) {
        failChunkMesher("Wire container mesh received an unsupported power level");
    }
    return kPowerValues[power];
}

const std::unordered_map<uint16_t, BlockID>& redstoneWireBlockIdsByChannel() {
    static const std::unordered_map<uint16_t, BlockID> kWireBlockIdsByChannel = [] {
        std::unordered_map<uint16_t, BlockID> mapping;
        const std::size_t blockCount = BlockRegistry::getBlockCount();
        for (std::size_t index = 0; index < blockCount; ++index) {
            const BlockID blockId = static_cast<BlockID>(index);
            const BlockDef& def = BlockRegistry::getFast(blockId);
            if (def.redstoneBehavior != "wire" || def.redstoneWireChannelId == 0) {
                continue;
            }
            const auto [it, inserted] = mapping.emplace(def.redstoneWireChannelId, blockId);
            static_cast<void>(it);
            if (!inserted) {
                failChunkMesher("Wire container mesh found multiple wire blocks for one channel");
            }
        }
        return mapping;
    }();
    return kWireBlockIdsByChannel;
}

BlockID blockIdForWireChannel(const uint16_t channelId) {
    if (channelId == 0) {
        failChunkMesher("Wire container mesh received an empty wire channel");
    }

    const auto& mapping = redstoneWireBlockIdsByChannel();
    const auto it = mapping.find(channelId);
    if (it == mapping.end()) {
        failChunkMesher("Wire container mesh could not resolve a wire block for the channel");
    }
    return it->second;
}

bool hasConnectionBit(const WirePart& part, const uint8_t bit) {
    return (part.connections & bit) != 0;
}

uint16_t northConnectionValueForPart(const WirePart& part) {
    if (part.facing == PropIndices::FACING_FLOOR || part.facing == PropIndices::FACING_CEILING) {
        return hasConnectionBit(part, WireConnectionBits::AXIS2_NEG) ? PropIndices::NORTH_SIDE
                                                                     : PropIndices::NORTH_NONE;
    }
    return hasConnectionBit(part, WireConnectionBits::AXIS2_POS) ? PropIndices::NORTH_SIDE : PropIndices::NORTH_NONE;
}

uint16_t southConnectionValueForPart(const WirePart& part) {
    if (part.facing == PropIndices::FACING_FLOOR || part.facing == PropIndices::FACING_CEILING) {
        return hasConnectionBit(part, WireConnectionBits::AXIS2_POS) ? PropIndices::SOUTH_SIDE
                                                                     : PropIndices::SOUTH_NONE;
    }
    return hasConnectionBit(part, WireConnectionBits::AXIS2_NEG) ? PropIndices::SOUTH_SIDE : PropIndices::SOUTH_NONE;
}

uint16_t eastConnectionValueForPart(const WirePart& part) {
    return hasConnectionBit(part, WireConnectionBits::AXIS1_POS) ? PropIndices::EAST_SIDE : PropIndices::EAST_NONE;
}

uint16_t westConnectionValueForPart(const WirePart& part) {
    return hasConnectionBit(part, WireConnectionBits::AXIS1_NEG) ? PropIndices::WEST_SIDE : PropIndices::WEST_NONE;
}

BlockStateId stateForWirePart(const WirePart& part) {
    if (!WireFaceGeometry::isWireFacing(part.facing)) {
        failChunkMesher("Wire container mesh received an unsupported wire facing");
    }
    const BlockID blockId = blockIdForWireChannel(part.channelId);
    return BlockStateRegistry::getState(blockId, std::vector<std::pair<uint16_t, uint16_t>>{
                                                     {PropIndices::FACING, part.facing},
                                                     {PropIndices::POWER, redstonePowerPropertyValue(part.power)},
                                                     {PropIndices::NORTH, northConnectionValueForPart(part)},
                                                     {PropIndices::SOUTH, southConnectionValueForPart(part)},
                                                     {PropIndices::EAST, eastConnectionValueForPart(part)},
                                                     {PropIndices::WEST, westConnectionValueForPart(part)}});
}

const WireContainerParts* findWireContainerParts(const SubChunkMeshingSnapshot& snapshot, const int x, const int y,
                                                 const int z) {
    const uint16_t localIndex = static_cast<uint16_t>(scToIndex(x, y, z));
    for (const WireContainerMeshingEntry& entry : snapshot.wireContainers) {
        if (entry.localIndex == localIndex) {
            return &entry.parts;
        }
    }
    return nullptr;
}

bool isWireContainerMeshState(const BlockStateId stateId) {
    if (stateId == NULL_BLOCK_STATE) {
        return false;
    }
    const BlockID blockId = BlockStateRegistry::getBlockId(stateId);
    return BlockRegistry::getFast(blockId).isWireContainer;
}

void captureWireContainerParts(const IWorldView* worldView, SubChunkMeshingSnapshot& snapshot) {
    if (worldView == nullptr) {
        return;
    }

    for (int y = 0; y < SubChunk::SIZE; ++y) {
        for (int z = 0; z < SubChunk::SIZE; ++z) {
            for (int x = 0; x < SubChunk::SIZE; ++x) {
                const BlockStateId stateId = snapshot.blocks[scToIndex(x, y, z)];
                if (!isWireContainerMeshState(stateId)) {
                    continue;
                }

                WireContainerParts parts;
                const glm::ivec3 position(snapshot.worldOffsetX + x, snapshot.yBase + y, snapshot.worldOffsetZ + z);
                if (!worldView->copyWireContainerParts(position, parts) || parts.empty()) {
                    continue;
                }

                WireContainerMeshingEntry entry;
                entry.localIndex = static_cast<uint16_t>(scToIndex(x, y, z));
                entry.parts = parts;
                snapshot.wireContainers.push_back(entry);
            }
        }
    }
}

} // anonymous namespace

void ChunkMesher::setDebugDisableGreedyMeshing(const bool disabled) {
    g_debugDisableGreedyMeshing.store(disabled, std::memory_order_relaxed);
}

bool ChunkMesher::debugDisableGreedyMeshing() {
    return g_debugDisableGreedyMeshing.load(std::memory_order_relaxed);
}

void ChunkMeshBuilders::buildCross(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                   const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                   const int z) {
    addCrossedQuadsImpl(cutoutTargetFor(meshData, def),
                        glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)), stateId, def, x,
                        y, z, snapshot);
    expandBounds(meshData, glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)),
                 glm::vec3(static_cast<float>(x + 1), static_cast<float>(y + 1), static_cast<float>(z + 1)));
}

void ChunkMeshBuilders::buildTorch(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                   const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                   const int z) {
    addTorchTemplateImpl(cutoutTargetFor(meshData, def),
                         glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)), stateId, x, y,
                         z, snapshot);
    expandBounds(meshData, glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)),
                 glm::vec3(static_cast<float>(x + 1), static_cast<float>(y + 1), static_cast<float>(z + 1)));
}

void ChunkMeshBuilders::buildWater(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                   const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                   const int z) {
    addWaterFacesImpl(meshData, snapshot, stateId, def, x, y, z);
}

void ChunkMeshBuilders::buildModelBlock(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                        const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                        const int z) {
    const ModelVariant* variant = BlockStateRegistry::getModelVariant(stateId);
    if (variant == nullptr || variant->model == nullptr) {
        failChunkMesher("Model block is missing a model variant: " +
                        BlockRegistry::getNamespacedId(BlockStateRegistry::getBlockId(stateId)).full());
    }

    const CachedModelGeometry& geometry = getCachedModelGeometry(*variant);
    std::vector<BlockVertex>& target = selectModelVertexTarget(meshData, def);

    for (const CachedModelFace& face : geometry.faces) {
        if (shouldCullModelFace(face.cullfaceBits, snapshot, x, y, z)) {
            continue;
        }

        std::array<glm::vec3, 4> worldCorners = face.localCorners;
        const glm::vec3 blockOffset(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
        for (glm::vec3& corner : worldCorners) {
            corner += blockOffset;
        }

        FaceRenderData renderData = buildCachedModelFaceRenderData(snapshot, stateId, def, face, x, y, z);
        appendFaceVertices(target, worldCorners, face.uv, face.transformedFace, renderData);
        expandBoundsForCorners(meshData, worldCorners);
    }
}

void ChunkMeshBuilders::buildBlockEntity(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                         const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                         const int z) {
    static_cast<void>(meshData);
    static_cast<void>(snapshot);
    static_cast<void>(stateId);
    static_cast<void>(def);
    static_cast<void>(x);
    static_cast<void>(y);
    static_cast<void>(z);
}

void ChunkMeshBuilders::buildWireContainer(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                           const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                           const int z) {
    static_cast<void>(stateId);
    static_cast<void>(def);

    const WireContainerParts* parts = findWireContainerParts(snapshot, x, y, z);
    if (parts == nullptr || parts->empty()) {
        return;
    }

    parts->forEach([&](const WirePart& part) {
        const BlockStateId partState = stateForWirePart(part);
        const BlockDef& wireDef = BlockRegistry::getFast(BlockStateRegistry::getBlockId(partState));
        ChunkMeshBuilders::buildRedstoneWire(meshData, snapshot, partState, wireDef, x, y, z);
    });
}

void ChunkMeshBuilders::buildFacePlane(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                       const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                       const int z) {
    const uint16_t facing = requireFacePlaneFacing(stateId);
    const int face = facePlaneRenderFace(facing);
    const glm::vec3 blockOffset(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    const std::array<glm::vec3, 4> corners = buildFacePlaneCorners(blockOffset, facing);

    FaceRenderData renderData = buildFaceRenderData(snapshot, stateId, def, x, y, z, face);
    const std::array<glm::vec2, 4> faceUV = buildFaceUv(1.0f, 1.0f, renderData.uvQuarterTurns);
    appendFaceVertices(selectModelVertexTarget(meshData, def), corners, faceUV, face, renderData);
    expandBoundsForCorners(meshData, corners);
}

void ChunkMeshBuilders::buildRedstoneWire(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                          const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                          const int z) {
    requireRedstoneWireMeshProperties();

    const uint16_t facing = BlockStateRegistry::getPropertyIndex(stateId, PropIndices::FACING);
    if (!WireFaceGeometry::isWireFacing(facing)) {
        failChunkMesher("Redstone wire mesh received an unsupported facing value");
    }

    // Connection level per horizontal direction: 0 = none, 1 = side.
    const uint8_t north = redstoneWireConnectionLevel(stateId, PropIndices::NORTH, PropIndices::NORTH_NONE,
                                                      PropIndices::NORTH_SIDE, "north");
    const uint8_t south = redstoneWireConnectionLevel(stateId, PropIndices::SOUTH, PropIndices::SOUTH_NONE,
                                                      PropIndices::SOUTH_SIDE, "south");
    const uint8_t east =
        redstoneWireConnectionLevel(stateId, PropIndices::EAST, PropIndices::EAST_NONE, PropIndices::EAST_SIDE, "east");
    const uint8_t west =
        redstoneWireConnectionLevel(stateId, PropIndices::WEST, PropIndices::WEST_NONE, PropIndices::WEST_SIDE, "west");
    const bool isolated = north == 0 && south == 0 && east == 0 && west == 0;
    const uint8_t power = redstonePowerLevel(stateId);

    const AnimatedTextureRef& dotTexture = requireNamedTextureRef(def, "dot");
    const AnimatedTextureRef& lineTexture = requireNamedTextureRef(def, "line0");
    std::vector<BlockVertex>& target = selectModelVertexTarget(meshData, def);
    const glm::vec3 blockOffset(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));

    auto renderDataFor = [&](const AnimatedTextureRef& texture, const int face) {
        FaceRenderData renderData = buildFaceRenderData(snapshot, stateId, def, x, y, z, face);
        applyTextureRef(renderData, texture);
        renderData.tintKind = BlockTintKinds::REDSTONE;
        renderData.tintU = static_cast<uint8_t>(power << 4U);
        renderData.tintV = static_cast<uint8_t>(def.redstoneWireTint << 4U);
        renderData.flipDiagonal = false;
        return renderData;
    };

    auto emitWireQuad = [&](const AnimatedTextureRef& texture, const std::array<glm::vec3, 4>& corners,
                            const std::array<glm::vec2, 4>& uv, const int face) {
        const FaceRenderData renderData = renderDataFor(texture, face);
        appendFaceVertices(target, corners, uv, face, renderData);
        expandBoundsForCorners(meshData, corners);
    };

    auto emitFloorWireQuad = [&](const AnimatedTextureRef& texture, const std::array<glm::vec3, 4>& corners,
                                 const std::array<glm::vec2, 4>& uv) {
        emitWireQuad(texture, corners, uv, FACE_TOP);
    };

    if (facing != PropIndices::FACING_FLOOR) {
        const int face = facePlaneRenderFace(facing);
        const auto emitPlanarSegment = [&](const AnimatedTextureRef& texture, const uint16_t property) {
            emitWireQuad(texture, buildPlanarWireSegment(blockOffset, facing, property),
                         buildPlanarWireSegmentUv(facing, property), face);
        };

        if (isolated) {
            emitWireQuad(dotTexture, buildFaceWireQuad(blockOffset, facing, 0.0f, 0.0f, 1.0f, 1.0f),
                         buildUvRect(0.0f, 0.0f, 1.0f, 1.0f), face);
            return;
        }
        if (north >= 1) {
            emitPlanarSegment(lineTexture, PropIndices::NORTH);
        }
        if (south >= 1) {
            emitPlanarSegment(lineTexture, PropIndices::SOUTH);
        }
        if (east >= 1) {
            emitPlanarSegment(lineTexture, PropIndices::EAST);
        }
        if (west >= 1) {
            emitPlanarSegment(lineTexture, PropIndices::WEST);
        }
        return;
    }

    if (isolated) {
        emitFloorWireQuad(dotTexture, buildFloorWireQuad(blockOffset, 0.0f, 0.0f, 1.0f, 1.0f),
                          buildUvRect(0.0f, 0.0f, 1.0f, 1.0f));
        return;
    }

    // Flat floor segments for side connections.
    if (north >= 1) {
        emitFloorWireQuad(lineTexture, buildFloorWireQuad(blockOffset, 0.0f, 0.0f, 1.0f, 0.5f),
                          buildUvRect(0.0f, 0.0f, 1.0f, 0.5f));
    }
    if (south >= 1) {
        emitFloorWireQuad(lineTexture, buildFloorWireQuad(blockOffset, 0.0f, 0.5f, 1.0f, 1.0f),
                          buildUvRect(0.0f, 0.5f, 1.0f, 1.0f));
    }
    if (east >= 1) {
        emitFloorWireQuad(lineTexture, buildRotatedFloorWireSegment(blockOffset, 90),
                          buildUvRect(0.0f, 0.0f, 1.0f, 0.5f));
    }
    if (west >= 1) {
        emitFloorWireQuad(lineTexture, buildRotatedFloorWireSegment(blockOffset, 270),
                          buildUvRect(0.0f, 0.0f, 1.0f, 0.5f));
    }
}

void buildWaterSkippingTop(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, const BlockStateId stateId,
                           const BlockDef& def, const int x, const int y, const int z, const bool skipTopFace) {
    addWaterFacesImpl(meshData, snapshot, stateId, def, x, y, z, skipTopFace);
}

void ChunkMeshBuilders::buildUnitFaces(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot,
                                       const BlockStateId stateId, const BlockDef& def, const int x, const int y,
                                       const int z) {
    for (int face = 0; face < 6; ++face) {
        const IVec3 normal = kFaceNormals[static_cast<size_t>(face)];
        const int nx = x + normal.x;
        const int ny = y + normal.y;
        const int nz = z + normal.z;

        if (!shouldRenderFaceImpl(snapshot, nx, ny, nz, stateId, def)) {
            continue;
        }

        auto& target = def.renderLayer == BlockRenderLayer::Transparent
                           ? (usesWaterRendering(def) ? meshData.waterVertices : meshData.transparentVertices)
                           : (def.renderLayer == BlockRenderLayer::Cutout ? cutoutTargetFor(meshData, def)
                                                                          : meshData.opaqueVertices);
        FaceRenderData renderData = buildFaceRenderData(snapshot, stateId, def, x, y, z, face);
        emitUnitFace(target, glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)), face,
                     renderData);
        expandBounds(meshData, glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)),
                     glm::vec3(static_cast<float>(x + 1), static_cast<float>(y + 1), static_cast<float>(z + 1)));
    }
}

// ======================== Public API: Per-sub-chunk ========================

SubChunkMeshingSnapshotPtr ChunkMesher::captureSubChunkSnapshot(const Chunk& chunk, const int scy,
                                                                const Chunk* neighborPosX, const Chunk* neighborNegX,
                                                                const Chunk* neighborPosZ, const Chunk* neighborNegZ,
                                                                const IWorldView* worldView,
                                                                const Chunk* neighborPosXPosZ,
                                                                const Chunk* neighborPosXNegZ,
                                                                const Chunk* neighborNegXPosZ,
                                                                const Chunk* neighborNegXNegZ) {
    const HaloChunkNeighbors haloNeighbors{neighborPosX, neighborNegX, neighborPosZ, neighborNegZ,
                                           neighborPosXPosZ, neighborPosXNegZ, neighborNegXPosZ,
                                           neighborNegXNegZ};
    SubChunkMeshingSnapshotPtr snapshot = acquireSnapshotFromPool();
    snapshot->scy = scy;
    snapshot->yBase = scy * SubChunk::SIZE;
    snapshot->isTopSection = (scy == Chunk::NUM_SUB_CHUNKS - 1);
    snapshot->isBottomSection = (scy == 0);
    snapshot->worldView = worldView;
    const glm::ivec3 chunkOffset = chunk.getWorldOffset();
    snapshot->worldOffsetX = chunkOffset.x;
    snapshot->worldOffsetZ = chunkOffset.z;

    const SubChunk* sc = chunk.getSubChunk(scy);
    if (!sc) {
        // Unallocated all-air sub-chunk: fill interior blocks with air and clear fluid layer if reused.
        snapshot->blocks.fill(NULL_BLOCK_STATE);
        if (snapshot->fluidLayerPopulated) {
            snapshot->fluidBlocks.fill(NULL_BLOCK_STATE);
            snapshot->fluidLayerPopulated = false;
        }
        copyInteriorIntoHalo(chunk, nullptr, snapshot->yBase, false, *snapshot);
        captureOuterHaloShell(chunk, scy, *snapshot, haloNeighbors);
        return snapshot;
    }

    // Inspect the small section palette once to detect block-layer fluids and wire containers.
    bool blockPaletteHasFluid = false;
    bool blockPaletteHasWireContainer = false;
    const Palette& blockPalette = sc->blockPalette();
    const std::size_t paletteSize = blockPalette.size();
    for (std::size_t i = 0; i < paletteSize; ++i) {
        const BlockStateId stateId = blockPalette.getStateIdUnchecked(i);
        if (stateId == NULL_BLOCK_STATE) {
            continue;
        }
        if (!blockPaletteHasFluid && FluidState::decode(stateId).kind != FluidKind::None) {
            blockPaletteHasFluid = true;
        }
        if (!blockPaletteHasWireContainer && isWireContainerMeshState(stateId)) {
            blockPaletteHasWireContainer = true;
        }
        if (blockPaletteHasFluid && blockPaletteHasWireContainer) {
            break;
        }
    }

    // Bulk-unpack interior block data directly from the bit-packed section storage.
    sc->copyBlocksTo(snapshot->blocks);

    // Unpack the separate fluid layer only when present; avoid touching 32 KB on reused empty snapshots.
    if (sc->hasFluidLayer()) {
        sc->copyFluidLayerTo(snapshot->fluidBlocks);
        snapshot->fluidLayerPopulated = true;
    } else if (snapshot->fluidLayerPopulated) {
        snapshot->fluidBlocks.fill(NULL_BLOCK_STATE);
        snapshot->fluidLayerPopulated = false;
    }

    // Copy the interior 16x16x16 into the 18x18x18 halo, then populate only the 1,736 outer shell voxels.
    copyInteriorIntoHalo(chunk, sc, snapshot->yBase, blockPaletteHasFluid, *snapshot);
    captureOuterHaloShell(chunk, scy, *snapshot, haloNeighbors);

    if (blockPaletteHasWireContainer) {
        captureWireContainerParts(worldView, *snapshot);
    }

    return snapshot;
}

SubChunkMeshingSnapshotPtr ChunkMesher::captureSubChunkSnapshot(const Chunk& chunk, const int scy,
                                                                const IWorldView* worldView) {
    const Chunk* neighborPosX = chunk.neighbors[0];
    const Chunk* neighborNegX = chunk.neighbors[1];
    const Chunk* neighborPosZ = chunk.neighbors[2];
    const Chunk* neighborNegZ = chunk.neighbors[3];
    return captureSubChunkSnapshot(chunk, scy, neighborPosX, neighborNegX, neighborPosZ, neighborNegZ, worldView,
                                   neighborPosX ? neighborPosX->neighbors[2] : nullptr,
                                   neighborPosX ? neighborPosX->neighbors[3] : nullptr,
                                   neighborNegX ? neighborNegX->neighbors[2] : nullptr,
                                   neighborNegX ? neighborNegX->neighbors[3] : nullptr);
}

ChunkMeshData ChunkMesher::buildSubChunkMeshData(const SubChunkMeshingSnapshot& snapshot) {
    ChunkMeshData meshData;
    buildSubChunkMeshData(snapshot, meshData);
    return meshData;
}

void ChunkMesher::buildSubChunkMeshData(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData) {
    ensureMeshBlockInfoCache();

    resetMeshData(meshData);
    reserveDefaultMeshDataCapacity(meshData);
    meshData.rayTracingGeometryBuilt = snapshot.buildRayTracingGeometry;
    if (meshData.rayTracingGeometryBuilt) {
        meshData.rayTracingOpaqueVertices.reserve(4096);
    }
    const auto startTime = std::chrono::steady_clock::now();

    const SubChunkMeshClassPresence presence = scanMeshClassPresence(snapshot);

    buildOpaqueGreedyFaces(snapshot, meshData, presence);
    const size_t opaqueCubeRasterVertexCount = meshData.opaqueVertices.size();
    buildCutoutGreedyFaces(snapshot, meshData, presence);
    buildTransparentGreedyFaces(snapshot, meshData, presence);
    WaterTopMask mergedWaterTopFaces{};
    if (presence.hasAnyWater) {
        buildStillWaterTopGreedyFaces(snapshot, meshData, mergedWaterTopFaces);
    } else {
        mergedWaterTopFaces.fill(false);
    }

    if (presence.hasCustomBlock || presence.hasFluidLayer) {
        // Non-cube blocks (cross shapes, etc.) and waterlogged fluid rendering
        constexpr int S = SubChunk::SIZE;
        for (int y = 0; y < S; ++y) {
            for (int z = 0; z < S; ++z) {
                for (int x = 0; x < S; ++x) {
                    const std::size_t index = scToIndex(x, y, z);
                    const BlockStateId stateId = snapshot.blocks[index];
                    const BlockStateId fluidState = snapshot.fluidBlocks[index];

                    // Render the block (if any)
                    if (stateId != NULL_BLOCK_STATE) {
                        const MeshBlockInfo& info = getMeshBlockInfo(stateId);

                        if (info.cubeClass == MeshCubeClass::Other) {
                            const BlockDef& def = *info.def;
                            MeshBuilderFn builder = MeshBuilderRegistry::getBuilder(def.renderShapeTag);
                            if (builder == nullptr) {
                                builder = &ChunkMeshBuilders::buildUnitFaces;
                            }
                            if (FluidState::isWater(stateId)) {
                                buildWaterSkippingTop(meshData, snapshot, stateId, def, x, y, z,
                                                      mergedWaterTopFaces[index]);
                            } else {
                                builder(meshData, snapshot, stateId, def, x, y, z);
                            }
                        }
                    }

                    // Render waterlogged fluid overlay
                    if (fluidState != NULL_BLOCK_STATE && FluidState::decode(fluidState).kind != FluidKind::None) {
                        // Render water for waterlogged blocks and tolerate fluid-only cells.
                        // Pure water in the block layer is already handled by the water builder above.
                        if (FluidState::decode(stateId).kind == FluidKind::None) {
                            const BlockDef& fluidDef = *getMeshBlockInfo(fluidState).def;
                            buildWaterSkippingTop(meshData, snapshot, fluidState, fluidDef, x, y, z,
                                                  mergedWaterTopFaces[index]);
                        }
                    }
                }
            }
        }
    }

    if (meshData.rayTracingGeometryBuilt && meshData.opaqueVertices.size() > opaqueCubeRasterVertexCount) {
        meshData.rayTracingOpaqueVertices.insert(meshData.rayTracingOpaqueVertices.end(),
                                                 meshData.opaqueVertices.begin() + opaqueCubeRasterVertexCount,
                                                 meshData.opaqueVertices.end());
    }

    meshData.opaqueVertexCount = static_cast<uint32_t>(meshData.opaqueVertices.size());
    meshData.buildTimeMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime).count();
}

bool ChunkMesher::shouldSkipSubChunk(const Chunk& chunk, const int scy) {
    const SubChunk* sc = chunk.getSubChunk(scy);
    if (!sc) {
        return true;
    }

    const SubChunkType type = sc->getType();
    if (type == SubChunkType::Air) {
        return true;
    }
    if (type != SubChunkType::Solid) {
        return false;
    }

    for (const SubChunk* neighbor : sc->neighbors) {
        if (!neighbor || neighbor->getType() != SubChunkType::Solid) {
            return false;
        }
    }

    return true;
}
