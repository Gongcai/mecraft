#include "PlayerFootstepAudioSystem.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "../../util/AudioEventBuffer.h"
#include "../../util/BlockSoundEvents.h"
#include "../../components/Components.h"
#include "../../../world/IWorldView.h"
#include "../../../world/block/Block.h"
#include "../../../world/block/BlockStateRegistry.h"

namespace ecs {

namespace {
constexpr float kMinFallSoundImpactSpeed = 6.0f;
constexpr float kBigFallImpactSpeed = 10.0f;
constexpr float kMinFootstepSpeed = 0.35f;
constexpr float kFootstepStrideLength = 1.85f;
constexpr float kGroundProbeDepth = 0.05f;
constexpr float kFootprintInset = 0.05f;

/// Resolve the solid block supporting the player's feet.
/// Samples the cell directly beneath the feet first, then lateral footprint offsets so standing
/// on a block edge still resolves the supporting material.
/// @param worldView World view used to query block states.
/// @param feetPosition Player feet position in world space.
/// @param halfExtents Player collider half extents in world space.
/// @return Supporting block id, or RUNTIME_ID_NULL when no solid non-fluid block is found.
BlockID resolveSupportingBlock(const IWorldView& worldView, const glm::vec3& feetPosition,
                               const glm::vec3& halfExtents) {
    const int y = static_cast<int>(std::floor(feetPosition.y - kGroundProbeDepth));
    const float offsetX = std::max(0.0f, halfExtents.x - kFootprintInset);
    const float offsetZ = std::max(0.0f, halfExtents.z - kFootprintInset);
    const float offsets[][2] = {
        {0.0f, 0.0f}, {offsetX, 0.0f}, {-offsetX, 0.0f}, {0.0f, offsetZ}, {0.0f, -offsetZ}};
    for (const auto& offset : offsets) {
        const int x = static_cast<int>(std::floor(feetPosition.x + offset[0]));
        const int z = static_cast<int>(std::floor(feetPosition.z + offset[1]));
        const BlockStateId state = worldView.getBlockState(x, y, z);
        if (state == NULL_BLOCK_STATE) {
            continue;
        }
        const BlockID blockId = BlockStateRegistry::getBlockId(state);
        if (blockId == RUNTIME_ID_NULL) {
            continue;
        }
        if (isWaterMaterial(BlockRegistry::getFast(blockId))) {
            continue;
        }
        return blockId;
    }
    return RUNTIME_ID_NULL;
}

/// Select the material-appropriate step sound event for the supporting block.
/// @param worldView Optional world view used to sample the ground; nullptr keeps the legacy grass step.
/// @param feetPosition Player feet position in world space.
/// @param halfExtents Player collider half extents in world space.
/// @return Registered sound event id in the form "block.<group>.step".
std::string resolveFootstepClip(const IWorldView* worldView, const glm::vec3& feetPosition,
                                const glm::vec3& halfExtents) {
    if (worldView == nullptr) {
        return "player.step.grass";
    }
    const BlockID supportingBlock = resolveSupportingBlock(*worldView, feetPosition, halfExtents);
    if (supportingBlock == RUNTIME_ID_NULL) {
        return "block.grass.step";
    }
    return blockSoundEventId(supportingBlock, "step");
}

} // namespace

void PlayerFootstepAudioSystem::update(SystemContext& ctx) {
    auto& registry = ctx.registry;
    const float dt = ctx.dt;
    const IWorldView* worldView = ctx.services.worldView.get();

    auto& audioBus = ensureAudioEventBus(registry);

    auto view = registry.view<LocalPlayerTag, TransformComponent, PhysicsBodyComponent, MoveIntentComponent,
                              FootstepStateComponent, LandingStateComponent>();
    for (auto e : view) {
        const auto& transform = view.get<TransformComponent>(e);
        const auto& body = view.get<PhysicsBodyComponent>(e).body;
        const auto& moveIntent = view.get<MoveIntentComponent>(e);
        auto& footstep = view.get<FootstepStateComponent>(e);
        const auto& landing = view.get<LandingStateComponent>(e);

        const float horizontalSpeed = glm::length(glm::vec2(body.velocity.x, body.velocity.z));
        const bool stepping =
            body.isGrounded && !body.isInWater && !moveIntent.wantsCrouch && horizontalSpeed > kMinFootstepSpeed;
        if (stepping) {
            footstep.timer -= horizontalSpeed * dt;
            if (footstep.timer <= 0.0f) {
                footstep.timer = kFootstepStrideLength;
                const std::string clipName = resolveFootstepClip(worldView, transform.position, body.halfExtents);
                audioBus.push({clipName, transform.position, false, 1.0f});
            }
        }

        if (!landing.justLanded) {
            continue;
        }

        const float impactSpeed = landing.impactSpeed;
        if (impactSpeed < kMinFallSoundImpactSpeed) {
            continue;
        }

        const bool isBigFall = impactSpeed >= kBigFallImpactSpeed;
        const char* clipName = isBigFall ? "player.land.big" : "player.land.small";
        audioBus.push({clipName, transform.position, true, 1.0f});
        if (isBigFall) {
            // Trigger classic hurt effect via ECS component
            auto hurtView = registry.view<LocalPlayerTag, HurtEffectComponent>();
            for (auto he : hurtView) {
                hurtView.get<HurtEffectComponent>(he).triggerClassicHurt();
            }
        }
    }
}

} // namespace ecs
