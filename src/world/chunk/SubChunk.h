#ifndef MECRAFT_SUBCHUNK_H
#define MECRAFT_SUBCHUNK_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

#include "../block/BlockStateRegistry.h"
#include "../block/Palette.h"
#include "BitPackedArray.h"

// GPU buffer range handle used by the global vertex pool (MDI path).
struct GpuMeshRange {
    uint32_t firstVertex = 0;
    uint32_t vertexCount = 0;
    uint64_t generation = 0;
    uint32_t metadataIndex = 0xFFFFFFFFu;
};

// Logical handle for a sub-chunk mesh in the global GPU buffer pool.
struct WorldGpuMesh {
    GpuMeshRange opaque;
    GpuMeshRange cutout;
    GpuMeshRange cutoutDistance;
    GpuMeshRange transparent;
    GpuMeshRange water;
    uint32_t metadataIndex = 0xFFFFFFFFu;
    bool hasBounds = false;
    glm::vec3 boundsMin{};
    glm::vec3 boundsMax{};
};

class WorldRenderBuffer;

struct BlockVertex {
    float x;
    float y;
    float z;
    float u;
    float v;
    int8_t normal;
    uint8_t sunlight;
    uint8_t blockLight;
    uint8_t ao;
    uint16_t layer;
    uint16_t animationFrameCount;
    uint8_t animationFps;
    uint8_t animationAndFlags;
    uint16_t tintPacked;
};

namespace BlockVertexFlags {
inline constexpr uint8_t ANIMATED = 1u << 0u;
inline constexpr uint8_t ANALYTIC_LIGHT_OWNS_EMISSION = 1u << 1u;
inline constexpr uint8_t KNOWN_MASK = ANIMATED | ANALYTIC_LIGHT_OWNS_EMISSION;
} // namespace BlockVertexFlags

struct PackedBlockVertex {
    uint32_t posPacked;
    uint32_t uvPacked;
    uint32_t lightAoLayer;
    uint32_t tintAnim;
};

namespace BlockTintKinds {
constexpr uint8_t NONE = 0;
constexpr uint8_t GRASS = 1;
constexpr uint8_t FOLIAGE = 2;
constexpr uint8_t REDSTONE = 3;
} // namespace BlockTintKinds

inline uint8_t blockTintKindFromBiomeTint(const BiomeTintKind tintKind) {
    switch (tintKind) {
    case BiomeTintKind::Grass: return BlockTintKinds::GRASS;
    case BiomeTintKind::Foliage: return BlockTintKinds::FOLIAGE;
    case BiomeTintKind::None:
    default: return BlockTintKinds::NONE;
    }
}

inline void computeDefaultBlockTintMapPosition(uint8_t& outU, uint8_t& outV) {
    constexpr double temperature = 0.70;
    constexpr double moisture = 0.65;
    outU = static_cast<uint8_t>((1.0 - temperature) * 255.0 + 0.5);
    outV = static_cast<uint8_t>((1.0 - moisture * temperature) * 255.0 + 0.5);
}

inline uint8_t packBlockVertexNormalizedByte(float value) {
    value = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
    return static_cast<uint8_t>(value * 255.0f + 0.5f);
}

inline uint8_t packBlockVertexByte(float value) {
    value = value < 0.0f ? 0.0f : (value > 255.0f ? 255.0f : value);
    return static_cast<uint8_t>(value + 0.5f);
}

inline uint16_t packBlockVertexU16(float value) {
    value = value < 0.0f ? 0.0f : (value > 65535.0f ? 65535.0f : value);
    return static_cast<uint16_t>(value + 0.5f);
}

inline uint16_t packBlockVertexTint(uint8_t kind, uint8_t u, uint8_t v,
                                    uint8_t derivativeMaterialId = DerivativeMaterialIds::DEFAULT) {
    const uint16_t packedKind = static_cast<uint16_t>(kind & 0x03U);
    const uint16_t packedMaterial = static_cast<uint16_t>(derivativeMaterialId & 0x3FU);
    const uint16_t packedU = static_cast<uint16_t>((u >> 4U) & 0x0FU);
    const uint16_t packedV = static_cast<uint16_t>((v >> 4U) & 0x0FU);
    return static_cast<uint16_t>((packedKind << 14U) | (packedMaterial << 8U) | (packedU << 4U) | packedV);
}

/// Tests whether the texture animation bit is enabled for one terrain vertex.
/// @param vertex Source vertex whose packed animation and transport flags are inspected.
/// @return True when texture-array frame selection advances with render time.
inline bool blockVertexAnimated(const BlockVertex& vertex) {
    return (vertex.animationAndFlags & BlockVertexFlags::ANIMATED) != 0u;
}

/// Tests whether an enabled analytic voxel light owns this surface's emissive transport.
/// @param vertex Source vertex whose packed animation and transport flags are inspected.
/// @return True when RTGI must not count the matching surface emission a second time.
inline bool blockVertexAnalyticLightOwnsEmission(const BlockVertex& vertex) {
    return (vertex.animationAndFlags & BlockVertexFlags::ANALYTIC_LIGHT_OWNS_EMISSION) != 0u;
}

/// Validates the packed terrain-vertex animation and transport flag byte.
/// @param vertex Source vertex to validate.
/// @return True when no undefined flag bits are set.
inline bool validBlockVertexFlags(const BlockVertex& vertex) {
    return (vertex.animationAndFlags & ~BlockVertexFlags::KNOWN_MASK) == 0u;
}

/// Updates only the analytic-light emissive-transport ownership bit.
/// @param vertex Vertex whose packed flag byte is updated in place.
/// @param enabled True when the placed block state's analytic light owns emissive transport.
inline void setBlockVertexAnalyticLightOwnsEmission(BlockVertex& vertex, const bool enabled) {
    const uint8_t encoded = enabled ? BlockVertexFlags::ANALYTIC_LIGHT_OWNS_EMISSION : 0u;
    vertex.animationAndFlags = static_cast<uint8_t>(
        (vertex.animationAndFlags & ~BlockVertexFlags::ANALYTIC_LIGHT_OWNS_EMISSION) | encoded);
}

inline BlockVertex makeBlockVertex(float x, float y, float z, float u, float v, float normal, float sunlight,
                                   float blockLight, float ao, float layer, float animationFrameCount = 1.0f,
                                   float animationFps = 0.0f, float animated = 0.0f,
                                   uint8_t tintKind = BlockTintKinds::NONE, uint8_t tintU = 0, uint8_t tintV = 0,
                                   uint8_t derivativeMaterialId = DerivativeMaterialIds::DEFAULT) {
    return {x,
            y,
            z,
            u,
            v,
            static_cast<int8_t>(normal),
            packBlockVertexNormalizedByte(sunlight),
            packBlockVertexNormalizedByte(blockLight),
            packBlockVertexByte(ao),
            packBlockVertexU16(layer),
            packBlockVertexU16(animationFrameCount),
            packBlockVertexByte(animationFps),
            animated > 0.5f ? BlockVertexFlags::ANIMATED : static_cast<uint8_t>(0),
            packBlockVertexTint(tintKind, tintU, tintV, derivativeMaterialId)};
}

static_assert(sizeof(BlockVertex) <= 32, "BlockVertex should stay bandwidth-friendly");
static_assert(sizeof(PackedBlockVertex) == 16, "PackedBlockVertex must stay 16 bytes");

struct SubChunkMesh {
    bool hasBounds = false;
    glm::vec3 boundsMin = glm::vec3(0.0f);
    glm::vec3 boundsMax = glm::vec3(0.0f);

    GpuMeshRange opaqueRange;
    GpuMeshRange cutoutRange;
    GpuMeshRange cutoutDistanceRange;
    GpuMeshRange transparentRange;
    GpuMeshRange waterRange;
    bool inGlobalPool = false;
    uint64_t metadataFingerprint = 0;

    [[nodiscard]] uint64_t computeMetadataFingerprint() const;
    void destroy();
};

// Semantic type for a sub-chunk — enables zero-cost skipping during
// rendering/meshing
enum class SubChunkType : uint8_t {
    Air = 0, // Entire sub-chunk is air — no storage, no mesh, no render
    Solid = 1, // Entire sub-chunk is a single non-air block — minimal storage,
    // rarely rendered
    Normal = 2 // Mixed content — needs full storage, meshing, and rendering
};

// SubChunk: a 16x16x16 slice of a ChunkColumn.
// Each SubChunk owns its own mesh for per-section draw calls.
class SubChunk {
public:
    static constexpr int SIZE = 16;
    static constexpr std::size_t BLOCK_COUNT = static_cast<std::size_t>(SIZE) * SIZE * SIZE; // 4096

    SubChunk();
    ~SubChunk();

    // Disallow copy
    SubChunk(const SubChunk&) = delete;
    SubChunk& operator=(const SubChunk&) = delete;
    SubChunk(SubChunk&& other) noexcept;
    SubChunk& operator=(SubChunk&& other) noexcept;

    [[nodiscard]] BlockStateId getBlock(int x, int y, int z) const;
    // Read a block when the caller has already validated local coordinates.
    [[nodiscard]] BlockStateId getBlockUnchecked(int x, int y, int z) const {
        const std::size_t index = static_cast<std::size_t>(x) + static_cast<std::size_t>(z) * SIZE +
                                  static_cast<std::size_t>(y) * SIZE * SIZE;
        const uint32_t paletteIndex = m_blockData.getUnchecked(index);
        return m_palette.getStateIdUnchecked(paletteIndex);
    }
    void setBlock(int x, int y, int z, BlockStateId stateId);
    void setBlockWithoutMeshDirty(int x, int y, int z, BlockStateId stateId);
    void setBlockFast(int x, int y, int z, BlockStateId stateId);
    void initializeFromBlocks(const std::array<BlockStateId, BLOCK_COUNT>& blocks);
    void copyBlocksTo(std::array<BlockStateId, BLOCK_COUNT>& out) const;

    // --- Fluid layer access (for waterlogged blocks) ---
    /// Returns true if any voxel in the separate fluid layer holds a non-null state.
    [[nodiscard]] bool hasFluidLayer() const { return m_nonEmptyFluidLayerCount != 0u; }
    [[nodiscard]] BlockStateId getFluidLayer(int x, int y, int z) const;
    // Read a fluid layer when the caller has already validated local coordinates.
    [[nodiscard]] BlockStateId getFluidLayerUnchecked(int x, int y, int z) const {
        if (m_nonEmptyFluidLayerCount == 0u) {
            return NULL_BLOCK_STATE;
        }
        const std::size_t index = static_cast<std::size_t>(x) + static_cast<std::size_t>(z) * SIZE +
                                  static_cast<std::size_t>(y) * SIZE * SIZE;
        const uint32_t paletteIndex = m_fluidData.getUnchecked(index);
        return m_fluidPalette.getStateIdUnchecked(paletteIndex);
    }
    void setFluidLayer(int x, int y, int z, BlockStateId stateId);
    /// Bulk-copies all 4096 separate fluid-layer states into out in SubChunk::toIndex order.
    /// @param out Destination array receiving every voxel's fluid-layer state.
    void copyFluidLayerTo(std::array<BlockStateId, BLOCK_COUNT>& out) const;

    void optimizePalette();

    // Direct palette and packed data access for serialization.
    // These expose read-only references to the internal storage.
    [[nodiscard]] const Palette& blockPalette() const { return m_palette; }
    [[nodiscard]] const BitPackedArray& blockData() const { return m_blockData; }
    [[nodiscard]] const Palette& fluidPalette() const { return m_fluidPalette; }
    [[nodiscard]] const BitPackedArray& fluidData() const { return m_fluidData; }

    [[nodiscard]] static std::size_t toIndex(int x, int y, int z);

    [[nodiscard]] bool isDirty() const { return m_dirty; }
    void markDirty();
    [[nodiscard]] uint64_t getMeshRevision() const;
    void markMeshClean();

    // Light access — same packing as before: high nibble = sun, low nibble =
    // block
    [[nodiscard]] uint8_t getSunlight(int x, int y, int z) const;
    void setSunlight(int x, int y, int z, uint8_t level);
    [[nodiscard]] uint8_t getBlockLight(int x, int y, int z) const;
    void setBlockLight(int x, int y, int z, uint8_t level);

    // Sub-chunk type — for semantic culling
    [[nodiscard]] SubChunkType getType() const { return m_type; }
    void setType(SubChunkType type) { m_type = type; }
    void inferType(); // Scan contents and set type accordingly

    // Per-sub-chunk mesh
    [[nodiscard]] const SubChunkMesh& getMesh() const;
    [[nodiscard]] SubChunkMesh& getMesh();
    void setMesh(const SubChunkMesh& mesh);
    [[nodiscard]] std::size_t estimatedMemoryBytes() const;

    // 6-direction neighbor pointers: [0]=+X, [1]=-X, [2]=+Y, [3]=-Y, [4]=+Z,
    // [5]=-Z
    SubChunk* neighbors[6] = {};

    // Public for snapshot capture (same pattern as old Chunk)
    std::array<uint8_t, BLOCK_COUNT> m_lightMap{};

    // Which sub-chunk index (0..15) within the column — set by Chunk on creation
    int m_subChunkY = 0;

private:
    [[nodiscard]] static bool isInBounds(int x, int y, int z);
    void setBlockImpl(int x, int y, int z, BlockStateId stateId, bool markMeshDirty);

    Palette m_palette;
    BitPackedArray m_blockData;
    std::unordered_map<BlockStateId, uint32_t> m_blockCounts;

    Palette m_fluidPalette;
    BitPackedArray m_fluidData;
    std::unordered_map<BlockStateId, uint32_t> m_fluidCounts;
    uint32_t m_nonEmptyFluidLayerCount = 0;

    SubChunkType m_type = SubChunkType::Air;
    bool m_dirty = true;
    uint64_t m_meshRevision = 1;
    SubChunkMesh m_mesh;
};

#endif // MECRAFT_SUBCHUNK_H
