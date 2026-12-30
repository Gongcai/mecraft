#ifndef MECRAFT_CHUNKMESHER_H
#define MECRAFT_CHUNKMESHER_H

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <glm/vec3.hpp>

#include "../../resource/GameResources.h"
#include "../../world/chunk/Chunk.h"
#include "../../world/redstone/WireContainerParts.h"

class IWorldView;
class World;

// Per-sub-chunk snapshot constants
constexpr std::size_t SC_BLOCK_COUNT =
    static_cast<std::size_t>(SubChunk::SIZE) * SubChunk::SIZE * SubChunk::SIZE; // 4096
constexpr std::size_t SC_BORDER_SIZE = static_cast<std::size_t>(SubChunk::SIZE) * SubChunk::SIZE; // 256
constexpr int SC_HALO_SIZE = SubChunk::SIZE + 2;
constexpr std::size_t SC_HALO_BLOCK_COUNT = static_cast<std::size_t>(SC_HALO_SIZE) * SC_HALO_SIZE * SC_HALO_SIZE;

struct WireContainerMeshingEntry {
    uint16_t localIndex = 0;
    WireContainerParts parts;
};

// Snapshot of a single SubChunk for meshing.
// Contains the 16x16x16 interior data, the 18x18x18 neighbor halo, and legacy
// border slices still inspected by unit tests.
struct SubChunkMeshingSnapshot {
    // Core data (16x16x16)
    std::array<BlockStateId, SC_BLOCK_COUNT> blocks;
    std::array<BlockStateId, SC_BLOCK_COUNT> fluidBlocks;
    // 18x18x18 padded halo covering [-1, 16]^3 (blocks, effective fluid states, packed light)
    std::array<BlockStateId, SC_HALO_BLOCK_COUNT> haloBlocks;
    std::array<BlockStateId, SC_HALO_BLOCK_COUNT> haloFluidBlocks;
    std::array<uint8_t, SC_HALO_BLOCK_COUNT> haloLightMap;
    std::vector<WireContainerMeshingEntry> wireContainers;

    // Mirrored border slices kept for snapshot contract tests (+X blocks, +Y packed light).
    std::array<BlockStateId, SC_BORDER_SIZE> posXBorder;
    std::array<uint8_t, SC_BORDER_SIZE> posYLightBorder;

    // Column-relative Y base (scy * 16)
    int yBase = 0;
    int worldOffsetX = 0;
    int worldOffsetZ = 0;
    const IWorldView* worldView = nullptr;
    // Sub-chunk index within the column (0..23)
    int scy = 0;
    // Whether this is the topmost sub-chunk (for sky light at y=Chunk::SIZE_Y)
    bool isTopSection = false;
    // Whether this is the bottommost sub-chunk
    bool isBottomSection = false;
    // Builds a topology-conforming opaque surface for hardware ray tracing.
    // Raster geometry remains greedily merged independently of this surface.
    bool buildRayTracingGeometry = false;
    // Tracks whether fluidBlocks contains any non-null entries so pooled snapshots
    // can skip clearing 32 KB on sections without a waterlogged fluid layer.
    bool fluidLayerPopulated = false;
};

using SubChunkMeshingSnapshotPtr = std::shared_ptr<SubChunkMeshingSnapshot>;

struct ChunkMeshData {

    std::vector<BlockVertex> opaqueVertices;
    std::vector<BlockVertex> rayTracingOpaqueVertices;
    std::vector<BlockVertex> cutoutVertices;
    std::vector<BlockVertex> cutoutDistanceVertices;
    std::vector<BlockVertex> transparentVertices;
    std::vector<BlockVertex> waterVertices;
    uint32_t opaqueFaceCountBeforeGreedy = 0;
    uint32_t opaqueFaceCountAfterGreedy = 0;
    uint32_t transparentFaceCountBeforeGreedy = 0;
    uint32_t transparentFaceCountAfterGreedy = 0;
    uint32_t opaqueVertexCount = 0;
    bool rayTracingGeometryBuilt = false;
    double buildTimeMs = 0.0;
    bool hasBounds = false;
    glm::vec3 boundsMin = glm::vec3(0.0f);
    glm::vec3 boundsMax = glm::vec3(0.0f);
};

class ChunkMesher {
public:
    static void setDebugDisableGreedyMeshing(bool disabled);
    [[nodiscard]] static bool debugDisableGreedyMeshing();

    // --- Per-sub-chunk snapshot capture ---
    static SubChunkMeshingSnapshotPtr captureSubChunkSnapshot(const Chunk& chunk, int scy, const Chunk* neighborPosX,
                                                              const Chunk* neighborNegX, const Chunk* neighborPosZ,
                                                              const Chunk* neighborNegZ,
                                                              const IWorldView* worldView = nullptr,
                                                              const Chunk* neighborPosXPosZ = nullptr,
                                                              const Chunk* neighborPosXNegZ = nullptr,
                                                              const Chunk* neighborNegXPosZ = nullptr,
                                                              const Chunk* neighborNegXNegZ = nullptr);

    static SubChunkMeshingSnapshotPtr captureSubChunkSnapshot(const Chunk& chunk, int scy,
                                                              const IWorldView* worldView = nullptr);

    // --- Per-sub-chunk mesh building ---
    static ChunkMeshData buildSubChunkMeshData(const SubChunkMeshingSnapshot& snapshot);
    static void buildSubChunkMeshData(const SubChunkMeshingSnapshot& snapshot, ChunkMeshData& meshData);

    // Check if a sub-chunk should be skipped (air or fully occluded semantic-solid sub-chunk)
    static bool shouldSkipSubChunk(const Chunk& chunk, int scy);
};

namespace ChunkMeshBuilders {
void buildCross(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                const BlockDef& def, int x, int y, int z);
void buildTorch(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                const BlockDef& def, int x, int y, int z);
void buildWater(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                const BlockDef& def, int x, int y, int z);
void buildModelBlock(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                     const BlockDef& def, int x, int y, int z);
void buildBlockEntity(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                      const BlockDef& def, int x, int y, int z);
void buildFacePlane(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                    const BlockDef& def, int x, int y, int z);
void buildRedstoneWire(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                       const BlockDef& def, int x, int y, int z);
void buildWireContainer(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                        const BlockDef& def, int x, int y, int z);
void buildUnitFaces(ChunkMeshData& meshData, const SubChunkMeshingSnapshot& snapshot, BlockStateId stateId,
                    const BlockDef& def, int x, int y, int z);
} // namespace ChunkMeshBuilders

#endif // MECRAFT_CHUNKMESHER_H
