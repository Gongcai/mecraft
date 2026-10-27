#ifndef MECRAFT_LIGHTTYPES_H
#define MECRAFT_LIGHTTYPES_H

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "../block/Block.h"

class Chunk;

enum class LightKind : uint8_t { Sky, Block };

enum class LightDirtyReason : uint8_t {
    ChunkLoaded,
    BlockChanged,
    NeighborBoundary,
};

struct BorderLightNode {
    uint8_t localX = 0;
    // World Y spans [0, Chunk::SIZE_Y) which is 384, so it does not fit in
    // uint8_t. Narrowing here would alias column cells above y=255 onto lower
    // rows and inject sky light into sealed spaces near chunk borders.
    uint16_t y = 0;
    uint8_t localZ = 0;
    uint8_t level = 0;
    LightKind kind = LightKind::Sky;
};

struct BorderUpdateBatch {
    int64_t targetChunkKey = 0;
    uint64_t sourceRevision = 0;
    // Emitting chunk's boundary direction: 0=+X,1=-X,2=+Z,3=-Z. Nodes target
    // the adjacent cells on the receiving side. Receivers store the batch in
    // the slot with the same index, so slot 0 (source +X) feeds their x=0 face.
    uint8_t fromDirection = 0;
    uint32_t dirtySubChunkMask = 0;
    std::vector<BorderLightNode> nodes;
};

struct LocalLightChange {
    uint8_t localX = 0;
    // See BorderLightNode::y: world Y exceeds uint8_t.
    uint16_t y = 0;
    uint8_t localZ = 0;
    BlockID oldBlock = RUNTIME_ID_NULL;
    BlockID newBlock = RUNTIME_ID_NULL;
};

struct LightJob {
    int64_t chunkKey = 0;
    uint64_t revision = 0;
    std::shared_ptr<Chunk> chunk;
    std::shared_ptr<const Chunk> neighborPosX;
    std::shared_ptr<const Chunk> neighborNegX;
    std::shared_ptr<const Chunk> neighborPosZ;
    std::shared_ptr<const Chunk> neighborNegZ;
    std::vector<BlockID> blockSnapshot;
    std::vector<uint8_t> packedLightSnapshot;
    std::vector<uint8_t> baseLightPacked; // pre-computed intrinsic base (no boundary seeds)
    std::vector<LocalLightChange> blockChanges;
    std::vector<BorderUpdateBatch> previousInbox;
    std::vector<BorderUpdateBatch> inbox;
    // Slots follow BorderUpdateBatch::fromDirection, i.e. slot 0 is the face
    // at x=0, slot 1 is x=SIZE_X-1, slot 2 is z=0, slot 3 is z=SIZE_Z-1.
    std::array<bool, 4> changedBoundaryDirections{};
    uint8_t suppressedBoundaryMask = 0; // Input directions ignored while an emission decrease is recomputed.
    uint8_t forceOutgoingBoundaryMask = 0;
    LightDirtyReason reason = LightDirtyReason::NeighborBoundary;
};

struct LightChunkDelta {
    int64_t chunkKey = 0;
    uint64_t revision = 0;
    std::vector<uint8_t> packedLight;
    uint32_t dirtySubChunkMask = 0;
};

struct LightResult {
    LightChunkDelta selfDelta;
    std::vector<BorderUpdateBatch> outgoing;
    uint32_t nodesVisited = 0;
    float workerMs = 0.0f;
};

struct LightFrameStats {
    int submitted = 0;
    int completed = 0;
    int inFlight = 0;
    int queued = 0;
    int dirty = 0;
    int pendingCompleted = 0;
    int submittedChunkLoaded = 0;
    int submittedBlockChanged = 0;
    int submittedNeighborBoundary = 0;
    int dirtyChunkLoaded = 0;
    int dirtyBlockChanged = 0;
    int dirtyNeighborBoundary = 0;
    int blockChangeCalls = 0;
    int blockChangeUniqueChunks = 0;
    int lastBlockChangeX = 0;
    int lastBlockChangeY = 0;
    int lastBlockChangeZ = 0;
    BlockID lastBlockChangeOld = RUNTIME_ID_NULL;
    BlockID lastBlockChangeNew = RUNTIME_ID_NULL;
    int boundarySync = 0;
    int nodesVisited = 0;
    int staleDropped = 0;
    int requeued = 0;
    float workerMs = 0.0f;
    float mergeMs = 0.0f;
    // Main-thread cost of building job payloads (block/light snapshots plus
    // base-light copy), accumulated over both the async submit path and the
    // interactive inline path. captureCount is the number of jobs captured.
    float captureMs = 0.0f;
    int captureCount = 0;
};

/// Reports whether all queued, executing, and completed lighting work has drained.
/// @param stats Current lighting scheduler state.
/// @return True when lighting can no longer mutate loaded chunk meshes.
[[nodiscard]] inline bool isLightFrameSettled(const LightFrameStats& stats) {
    return stats.inFlight == 0 && stats.queued == 0 && stats.dirty == 0 && stats.pendingCompleted == 0;
}

#endif // MECRAFT_LIGHTTYPES_H
