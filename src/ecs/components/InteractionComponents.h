#ifndef MECRAFT_ECS_INTERACTION_COMPONENTS_H
#define MECRAFT_ECS_INTERACTION_COMPONENTS_H

#include <cstdint>

#include <glm/glm.hpp>

#include "../../player/Inventory.h"
#include "../../world/block/BlockStateRegistry.h"

namespace ecs {

struct InventoryComponent {
    int selectedHotbarSlot = 0;
};

struct InventoryDataComponent {
    Inventory inventory;
};

struct BlockTargetComponent {
    bool hasTarget = false;
    BlockStateId targetState = NULL_BLOCK_STATE;
    glm::ivec3 targetBlock{};
    glm::ivec3 placeBlock{};
    glm::ivec3 hitNormal{};
    glm::vec3 hitPosition{};
    bool hasFluidTarget = false;
    BlockStateId fluidTargetState = NULL_BLOCK_STATE;
    glm::ivec3 fluidTargetBlock{};
    glm::ivec3 fluidPlaceBlock{};
    glm::ivec3 fluidHitNormal{};
    glm::vec3 fluidHitPosition{};
};

struct BlockBreakComponent {
    bool active = false;
    glm::ivec3 blockPos{};
    glm::ivec3 hitNormal{};
    float progress01 = 0.0f;
};

struct BlockInteractionRuntimeComponent {
    float placeCooldownRemaining = 0.0f;
    float creativeBreakCooldownRemaining = 0.0f;
    float survivalBreakCooldownRemaining = 0.0f;
    float breakFeedbackTimer = 0.0f;
    bool wasBreakHeld = false;
    bool wasPlaceHeld = false;
    bool breakActive = false;
    glm::ivec3 breakBlockPos{};
    float breakElapsedMs = 0.0f;
    float breakRequiredMs = 0.0f;
    glm::ivec3 recentlyPlacedBlock{};
    float postPlaceInteractionSuppressSeconds = 0.0f;
    uint32_t heldItemSwingSequence = 0;
};

/// Maximum eye-to-AABB distance shared by block targeting, breaking, and placement validation.
inline constexpr float kBlockInteractionReach = 6.0f;
/// Small reach tolerance for placement cells adjacent to a 6.0m raycast target.
inline constexpr float kBlockPlacementReach = 6.2f;

/// Check whether a player eye position is within reach of the closest point on a block's unit AABB.
/// @param eyePos Player eye position in world space.
/// @param blockPos Integer block cell coordinate.
/// @param maxReach Maximum allowed distance from the eye to the closest AABB point in meters.
/// @return True when the closest point on [blockPos, blockPos + 1] lies within maxReach of the eye.
inline bool isBlockWithinEyeReach(const glm::vec3& eyePos, const glm::ivec3& blockPos, const float maxReach) {
    const glm::vec3 blockMin(blockPos);
    const glm::vec3 blockMax = blockMin + glm::vec3(1.0f);
    const glm::vec3 closestPoint = glm::clamp(eyePos, blockMin, blockMax);
    const glm::vec3 delta = eyePos - closestPoint;
    return glm::dot(delta, delta) <= maxReach * maxReach;
}

} // namespace ecs

#endif // MECRAFT_ECS_INTERACTION_COMPONENTS_H
