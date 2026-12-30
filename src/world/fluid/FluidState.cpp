#include "FluidState.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <vector>

#include "../block/Block.h"
#include "FluidRegistry.h"
#include "../block/PropIndices.h"

namespace {

struct OwnedDecodeTable {
    std::vector<DecodedFluid> decoded;
    std::vector<float> surfaceHeights;
    FluidState::detail::DecodeTable view{};
};

std::mutex g_decodeTableMutex;
// Retains previously published tables until process shutdown so concurrent
// lock-free readers holding an older view pointer never access freed memory.
std::vector<std::unique_ptr<OwnedDecodeTable>> g_publishedDecodeTables;

uint8_t clampFluidLevel(const FluidDesc& desc, const uint8_t level) {
    return static_cast<uint8_t>(std::min<uint8_t>(level, desc.maxLevel));
}

uint16_t resolveLevelValue(const uint8_t level, const FluidDesc& desc) {
    switch (clampFluidLevel(desc, level)) {
    case 0: return PropIndices::LEVEL_0;
    case 1: return PropIndices::LEVEL_1;
    case 2: return PropIndices::LEVEL_2;
    case 3: return PropIndices::LEVEL_3;
    case 4: return PropIndices::LEVEL_4;
    case 5: return PropIndices::LEVEL_5;
    case 6: return PropIndices::LEVEL_6;
    case 7:
    default: return PropIndices::LEVEL_7;
    }
}

/// Computes decoded fluid properties directly from BlockStateRegistry and FluidRegistry.
/// @param id Concrete block state identifier.
/// @return Decoded fluid attributes for populating the flat lookup table.
DecodedFluid computeDecodedFluidUncached(const BlockStateId id) {
    const FluidKind kind = FluidRegistry::kindForBlock(BlockStateRegistry::getBlockId(id));
    if (kind == FluidKind::None) {
        return {};
    }

    DecodedFluid fluid;
    fluid.kind = kind;

    if (PropIndices::LEVEL != PropIndices::INVALID) {
        const uint16_t value = BlockStateRegistry::getPropertyIndex(id, PropIndices::LEVEL);
        if (value == PropIndices::LEVEL_1)
            fluid.level = 1;
        else if (value == PropIndices::LEVEL_2)
            fluid.level = 2;
        else if (value == PropIndices::LEVEL_3)
            fluid.level = 3;
        else if (value == PropIndices::LEVEL_4)
            fluid.level = 4;
        else if (value == PropIndices::LEVEL_5)
            fluid.level = 5;
        else if (value == PropIndices::LEVEL_6)
            fluid.level = 6;
        else if (value == PropIndices::LEVEL_7)
            fluid.level = 7;
    }

    if (PropIndices::FALLING != PropIndices::INVALID) {
        const uint16_t value = BlockStateRegistry::getPropertyIndex(id, PropIndices::FALLING);
        fluid.falling = value == PropIndices::FALLING_TRUE;
    }

    fluid.isSource = !fluid.falling && fluid.level == 0;
    return fluid;
}

/// Computes the surface height corresponding to an already-decoded fluid state.
/// @param fluid Pre-decoded fluid attributes.
/// @return Surface height in [0, 1], or 0.0f for non-fluid entries.
float computeSurfaceHeightFromDecoded(const DecodedFluid& fluid) {
    if (fluid.kind == FluidKind::None) {
        return 0.0f;
    }

    const FluidDesc& desc = FluidRegistry::get(fluid.kind);
    if (fluid.falling && fluid.level == 0) {
        return 1.0f;
    }

    return 1.0f - static_cast<float>(fluid.level) / static_cast<float>(desc.maxLevel + 1);
}

/// Builds and publishes a new immutable decode table covering stateCount entries.
/// Caller must hold g_decodeTableMutex and have ensured FluidRegistry is initialized.
/// @param stateCount Number of registered block states to cover.
/// @return Pointer to the newly published DecodeTable view.
const FluidState::detail::DecodeTable* buildAndPublishDecodeTableLocked(const std::size_t stateCount) {
    auto owned = std::make_unique<OwnedDecodeTable>();
    owned->decoded.resize(stateCount);
    owned->surfaceHeights.resize(stateCount, 0.0f);

    for (std::size_t index = 1; index < stateCount; ++index) {
        const DecodedFluid fluid = computeDecodedFluidUncached(BlockStateId::fromRegistryIndex(index));
        owned->decoded[index] = fluid;
        owned->surfaceHeights[index] = computeSurfaceHeightFromDecoded(fluid);
    }

    owned->view.decoded = owned->decoded.data();
    owned->view.surfaceHeights = owned->surfaceHeights.data();
    owned->view.count = stateCount;

    const FluidState::detail::DecodeTable* publishedView = &owned->view;
    g_publishedDecodeTables.push_back(std::move(owned));
    FluidState::detail::g_decodeTable.store(publishedView, std::memory_order_release);
    return publishedView;
}

/// Ensures the published decode table covers the current BlockStateRegistry state count.
/// @return Active DecodeTable view, or nullptr if FluidRegistry cannot initialize.
const FluidState::detail::DecodeTable* ensureDecodeTableCurrent() {
    if (!FluidRegistry::ensureInitialized()) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(g_decodeTableMutex);
    const std::size_t stateCount = BlockStateRegistry::getStateCount();
    const FluidState::detail::DecodeTable* current = FluidState::detail::g_decodeTable.load(std::memory_order_relaxed);
    if (current != nullptr && current->count >= stateCount) {
        return current;
    }
    return buildAndPublishDecodeTableLocked(stateCount);
}

} // namespace

namespace FluidState {

namespace detail {

std::atomic<const DecodeTable*> g_decodeTable{nullptr};

DecodedFluid decodeSlow(const BlockStateId id) {
    const DecodeTable* table = ensureDecodeTableCurrent();
    const std::size_t index = id.registryIndex();
    if (table != nullptr && index < table->count) {
        return table->decoded[index];
    }
    return {};
}

float surfaceHeightSlow(const BlockStateId id) {
    const DecodeTable* table = ensureDecodeTableCurrent();
    const std::size_t index = id.registryIndex();
    if (table != nullptr && index < table->count) {
        return table->surfaceHeights[index];
    }
    return 0.0f;
}

} // namespace detail

void rebuildDecodeTable() {
    if (!FluidRegistry::ensureInitialized()) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_decodeTableMutex);
    buildAndPublishDecodeTableLocked(BlockStateRegistry::getStateCount());
}

BlockStateId encode(const DecodedFluid& fluid) {
    if (fluid.kind == FluidKind::None) {
        return NULL_BLOCK_STATE;
    }

    const FluidDesc& desc = FluidRegistry::get(fluid.kind);
    if (desc.blockId == RUNTIME_ID_NULL) {
        return NULL_BLOCK_STATE;
    }

    if (PropIndices::LEVEL == PropIndices::INVALID || PropIndices::FALLING == PropIndices::INVALID) {
        return BlockStateRegistry::getDefaultState(desc.blockId);
    }

    BlockStateId state = BlockStateRegistry::getDefaultState(desc.blockId);
    state = BlockStateRegistry::withProperty(state, PropIndices::LEVEL, resolveLevelValue(fluid.level, desc));
    state = BlockStateRegistry::withProperty(state, PropIndices::FALLING,
                                             fluid.falling ? PropIndices::FALLING_TRUE : PropIndices::FALLING_FALSE);
    return state;
}

BlockStateId makeWater(const uint8_t requestedLevel, const bool falling) {
    return encode(DecodedFluid{FluidKind::Water, requestedLevel, falling, !falling && requestedLevel == 0});
}

bool canReplace(const FluidDesc& desc, const BlockStateId occupant) {
    return occupant == NULL_BLOCK_STATE || decode(occupant).kind == desc.kind;
}

bool canCoexist(const FluidDesc& desc, const BlockStateId occupant) {
    if (desc.kind == FluidKind::None || occupant == NULL_BLOCK_STATE) {
        return false;
    }
    if (decode(occupant).kind != FluidKind::None) {
        return false;
    }
    return BlockRegistry::getFast(BlockStateRegistry::getBlockId(occupant)).allowsFluidCoexistence;
}

bool canWaterReplace(const BlockStateId id) {
    return canReplace(FluidRegistry::get(FluidKind::Water), id);
}

} // namespace FluidState
