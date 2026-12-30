#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "../block/BlockStateRegistry.h"
#include "FluidRegistry.h"

struct DecodedFluid {
    FluidKind kind = FluidKind::None;
    uint8_t level = 0;
    bool falling = false;
    bool isSource = false;
};

struct FluidCellView {
    BlockStateId blockState = NULL_BLOCK_STATE;
    BlockStateId fluidState = NULL_BLOCK_STATE;

    [[nodiscard]] bool hasBlock() const { return blockState != NULL_BLOCK_STATE; }
    [[nodiscard]] bool hasFluid() const { return fluidState != NULL_BLOCK_STATE; }
    [[nodiscard]] bool isEmpty() const { return !hasBlock() && !hasFluid(); }
};

namespace FluidState {

namespace detail {

/// Immutable view of precomputed per-BlockStateId fluid metadata.
/// Published atomically for lock-free O(1) reads across main and meshing threads.
struct DecodeTable {
    const DecodedFluid* decoded = nullptr;
    const float* surfaceHeights = nullptr;
    std::size_t count = 0;
};

extern std::atomic<const DecodeTable*> g_decodeTable;

/// Initializes or refreshes the decode table when the table is missing or smaller
/// than the queried BlockStateId index, then returns the decoded fluid metadata.
/// @param id Block state identifier to decode.
/// @return Decoded fluid metadata, or default FluidKind::None if non-fluid or invalid.
DecodedFluid decodeSlow(BlockStateId id);

/// Initializes or refreshes the decode table on demand and returns the fluid surface height.
/// @param id Block state identifier to evaluate.
/// @return Surface height in [0, 1], or 0.0f for non-fluid states.
float surfaceHeightSlow(BlockStateId id);

} // namespace detail

/// Rebuilds and atomically publishes the O(1) flat decode table for all registered block states.
/// Safe to invoke after FluidRegistry::init() or whenever BlockStateRegistry grows.
void rebuildDecodeTable();

/// Decodes fluid kind, level, falling, and source flags for a block state in O(1) time.
/// @param id Concrete block state identifier.
/// @return Decoded fluid attributes; FluidKind::None for air or non-fluid blocks.
[[nodiscard]] inline DecodedFluid decode(const BlockStateId id) {
    const std::size_t index = id.registryIndex();
    if (index == 0) {
        return {};
    }
    const detail::DecodeTable* table = detail::g_decodeTable.load(std::memory_order_acquire);
    if (table != nullptr && index < table->count) {
        return table->decoded[index];
    }
    return detail::decodeSlow(id);
}

BlockStateId encode(const DecodedFluid& fluid);

[[nodiscard]] inline bool isFluidOf(const BlockStateId id, const FluidKind kind) {
    return decode(id).kind == kind;
}

[[nodiscard]] inline bool isWater(const BlockStateId id) {
    return isFluidOf(id, FluidKind::Water);
}

[[nodiscard]] inline bool isSource(const BlockStateId id) {
    return decode(id).isSource;
}

[[nodiscard]] inline bool isFalling(const BlockStateId id) {
    return decode(id).falling;
}

[[nodiscard]] inline uint8_t level(const BlockStateId id) {
    return decode(id).level;
}

/// Returns the precomputed fluid surface height in [0, 1] for a block state in O(1) time.
/// @param id Concrete block state identifier.
/// @return Fluid surface height, or 0.0f when id is not a fluid state.
[[nodiscard]] inline float surfaceHeight(const BlockStateId id) {
    const std::size_t index = id.registryIndex();
    if (index == 0) {
        return 0.0f;
    }
    const detail::DecodeTable* table = detail::g_decodeTable.load(std::memory_order_acquire);
    if (table != nullptr && index < table->count) {
        return table->surfaceHeights[index];
    }
    return detail::surfaceHeightSlow(id);
}

BlockStateId makeWater(uint8_t level, bool falling);
bool canReplace(const FluidDesc& desc, BlockStateId occupant);
bool canCoexist(const FluidDesc& desc, BlockStateId occupant);
bool canWaterReplace(BlockStateId id);

[[nodiscard]] inline bool isSameWater(const BlockStateId a, const BlockStateId b) {
    return isFluidOf(a, FluidKind::Water) && isFluidOf(b, FluidKind::Water);
}

[[nodiscard]] inline BlockStateId getFluidState(const BlockStateId cellState) {
    return decode(cellState).kind == FluidKind::None ? NULL_BLOCK_STATE : cellState;
}

[[nodiscard]] inline FluidCellView getCombinedCell(const BlockStateId cellState) {
    if (decode(cellState).kind != FluidKind::None) {
        return FluidCellView{NULL_BLOCK_STATE, cellState};
    }
    return FluidCellView{cellState, NULL_BLOCK_STATE};
}

} // namespace FluidState
