#ifndef MECRAFT_CHUNK_H
#define MECRAFT_CHUNK_H

#include <array>
#include <cstdint>
#include <vector>
#include <memory>

#include <glm/vec3.hpp>

#include "../block/Block.h"
#include "SubChunk.h"

// Chunk = ChunkColumn. Internally composed of NUM_SUB_CHUNKS SubChunks along Y axis.
// Each SubChunk owns its terrain mesh ranges.
class Chunk {
public:
    static constexpr int SIZE_X = 16;
    static constexpr int SIZE_Y = 384;
    static constexpr int SIZE_Z = 16;
    static constexpr int SUB_CHUNK_SIZE = SubChunk::SIZE; // 16
    static constexpr int NUM_SUB_CHUNKS = SIZE_Y / SUB_CHUNK_SIZE; // 24
    static constexpr std::size_t BLOCK_COUNT = static_cast<std::size_t>(SIZE_X) * SIZE_Y * SIZE_Z;

    Chunk(int chunkX, int chunkZ);
    ~Chunk();

    // --- Block access (column-local coordinates, y in [0, SIZE_Y)) ---
    [[nodiscard]] BlockStateId getBlock(int x, int y, int z) const;
    [[nodiscard]] BlockStateId getFluidState(int x, int y, int z) const;
    void setBlock(int x, int y, int z, BlockStateId stateId);
    void setBlockWithoutMeshDirty(int x, int y, int z, BlockStateId stateId);
    void setBlockFast(int x, int y, int z, BlockStateId stateId);

    void optimizePalette();
    void seedInitialLightMap();

    static glm::ivec3 worldToLocal(int wx, int wy, int wz);
    [[nodiscard]] glm::ivec3 getWorldOffset() const;

    // --- Dirty tracking ---
    // A chunk is "dirty" if any of its sub-chunks is dirty.
    [[nodiscard]] bool isDirty() const;
    [[nodiscard]] bool isSubChunkDirty(int scy) const {
        if (scy < 0 || scy >= NUM_SUB_CHUNKS)
            return false;
        return (m_dirtySubChunkMask & (1u << scy)) != 0u;
    }
    [[nodiscard]] uint32_t dirtySubChunkMask() const { return m_dirtySubChunkMask; }
    void markSubChunkDirty(int scy);
    /// Records that a meshing job snapshot has been captured for the current revision of scy.
    /// Subsequent markSubChunkDirty() calls will advance the mesh revision to reject stale jobs.
    /// @param scy Sub-chunk Y index in [0, NUM_SUB_CHUNKS).
    void markSubChunkMeshJobSubmitted(int scy);
    void markInteractiveLightSubChunkDirty(int scy);
    void markInteractiveLightSubChunksDirty(uint32_t subChunkMask);
    [[nodiscard]] bool isInteractiveLightSubChunkDirty(int scy) const {
        if (scy < 0 || scy >= NUM_SUB_CHUNKS) {
            return false;
        }
        return (m_interactiveLightDirtySubChunkMask & (1u << scy)) != 0u;
    }
    [[nodiscard]] uint64_t getSubChunkMeshRevision(int scy) const;
    [[nodiscard]] uint64_t getRenderStateRevision() const { return m_renderStateRevision; }
    [[nodiscard]] uint64_t getBlockContentRevision() const { return m_blockContentRevision; }
    void markMeshClean(); // Clears all sub-chunk dirty flags

    // --- Per sub-chunk mesh access ---
    [[nodiscard]] const SubChunkMesh& getSubChunkMesh(int scy) const;
    [[nodiscard]] SubChunkMesh& getSubChunkMesh(int scy);
    void setSubChunkMesh(int scy, const SubChunkMesh& mesh);

    // --- Light access (column-local coordinates) ---
    [[nodiscard]] uint8_t getSunlight(int x, int y, int z) const;
    void setSunlight(int x, int y, int z, uint8_t level);
    [[nodiscard]] uint8_t getBlockLight(int x, int y, int z) const;
    void setBlockLight(int x, int y, int z, uint8_t level);

    // --- Height map ---
    [[nodiscard]] int getHeightMap(int x, int z) const;
    void setHeightMap(int x, int z, int height);
    void recalcHeightMap(int x, int z);

    // --- Sub-chunk access ---
    [[nodiscard]] SubChunk* getSubChunk(int scy) {
        if (scy < 0 || scy >= NUM_SUB_CHUNKS)
            return nullptr;
        return m_subChunks[scy].get();
    }
    [[nodiscard]] const SubChunk* getSubChunk(int scy) const {
        if (scy < 0 || scy >= NUM_SUB_CHUNKS)
            return nullptr;
        return m_subChunks[scy].get();
    }
    [[nodiscard]] SubChunk* getOrCreateSubChunk(int scy);

    [[nodiscard]] uint8_t getPackedLight(int x, int y, int z) const;
    /// Returns implicit packed light for an unallocated air sub-chunk at validated coordinates.
    /// @param x Local X coordinate in [0, SIZE_X).
    /// @param y Column Y coordinate in [0, SIZE_Y).
    /// @param z Local Z coordinate in [0, SIZE_Z).
    /// @return 0xF0 when at or above the column height map, otherwise 0x00.
    [[nodiscard]] uint8_t getImplicitPackedLightUnchecked(int x, int y, int z) const {
        return static_cast<uint8_t>(
            y >= m_heightMap[static_cast<std::size_t>(x) + static_cast<std::size_t>(z) * SIZE_X] ? 0xF0 : 0);
    }
    // Copies block IDs in x + z * SIZE_X + y * SIZE_X * SIZE_Z order.
    // Destination must hold BLOCK_COUNT entries; each section palette is resolved once.
    void copyBlockIdsTo(BlockID* destination) const;
    // Copies packed light in the same order, including implicit sunlight in absent sections.
    // Destination must hold BLOCK_COUNT bytes; existing air-section light is preserved.
    void copyPackedLightTo(uint8_t* destination) const;
    // Replaces packed light data and optionally reports changed sub-chunks and horizontal borders.
    bool replacePackedLight(const uint8_t* data, size_t size, uint32_t* outDirtySubChunkMask = nullptr,
                            uint8_t* outChangedBoundaryMask = nullptr);
    // Replaces one light section and optionally reports changed horizontal borders.
    bool replacePackedLightSection(int scy, const uint8_t* data, size_t size,
                                   uint8_t* outChangedBoundaryMask = nullptr);

    [[nodiscard]] uint64_t getLightRevision() const { return m_lightRevision; }
    uint64_t bumpLightRevision() { return ++m_lightRevision; }
    void setLightQueued(bool queued) { m_lightQueued = queued; }
    [[nodiscard]] bool isLightQueued() const { return m_lightQueued; }
    void setLightInFlight(bool inFlight) { m_lightInFlight = inFlight; }
    [[nodiscard]] bool isLightInFlight() const { return m_lightInFlight; }

    // Convert column-local Y to sub-chunk index and sub-chunk-local Y
    [[nodiscard]] static int toSubChunkIndex(int y) { return y / SUB_CHUNK_SIZE; }
    [[nodiscard]] static int toSubChunkLocalY(int y) { return y % SUB_CHUNK_SIZE; }

    void markExistingSubChunksDirty();
    void linkExistingSubChunksWithNeighbor(int direction);
    void unlinkExistingSubChunksFromNeighbor(int direction);

    // Column-level neighbor pointers (4 horizontal directions)
    // [0]=+X, [1]=-X, [2]=+Z, [3]=-Z
    Chunk* neighbors[4] = {nullptr, nullptr, nullptr, nullptr};

    int m_chunkX;
    int m_chunkZ;

    [[nodiscard]] static std::size_t toIndex(int x, int y, int z);

private:
    [[nodiscard]] static bool isInBounds(int x, int y, int z);
    void setBlockImpl(int x, int y, int z, BlockStateId stateId, bool markMeshDirty);
    [[nodiscard]] uint8_t getImplicitSunlight(int x, int y, int z) const;
    [[nodiscard]] uint8_t getImplicitPackedLight(int x, int y, int z) const;
    void initializeSubChunkLightDefaults(SubChunk& subChunk) const;
    [[nodiscard]] bool canRecycleSubChunk(const SubChunk& subChunk) const;
    void recycleSubChunk(int scy);
    void tryRecycleSubChunk(int scy);
    // Sub-chunks along Y axis. nullptr = all-air (SubChunkType::Air with no storage)
    std::array<std::unique_ptr<SubChunk>, NUM_SUB_CHUNKS> m_subChunks{};

    std::array<int, static_cast<std::size_t>(SIZE_X) * SIZE_Z> m_heightMap{};

    bool m_dirty = true;
    uint32_t m_dirtySubChunkMask = 0;
    uint32_t m_submittedSubChunkMask = 0;
    uint32_t m_interactiveLightDirtySubChunkMask = 0;
    uint64_t m_renderStateRevision = 1;
    uint64_t m_blockContentRevision = 1;
    uint64_t m_lightRevision = 1;
    bool m_lightQueued = false;
    bool m_lightInFlight = false;
};

#endif // MECRAFT_CHUNK_H
