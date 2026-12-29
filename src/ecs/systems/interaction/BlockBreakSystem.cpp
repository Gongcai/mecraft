#include "BlockBreakSystem.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "../../util/AudioEventBuffer.h"
#include "../../util/BlockSoundEvents.h"
#include "../../util/DropSpawnEventBuffer.h"
#include "../../util/ParticleEventBuffer.h"
#include "../../util/GameplayRuntimeContext.h"
#include "../../util/ToolDurability.h"
#include "../../components/Components.h"
#include "../../../game/modes/GameplayModeRules.h"
#include "../../../game/inventory/BlockEntityInventoryLifecycle.h"
#include "../../../game/inventory/MachineInventoryLifecycle.h"
#include "../../../client/GameClient.h"
#include "../../../item/Item.h"
#include "../../../world/IWorldView.h"
#include "../../../world/block/BedBlock.h"
#include "../../../world/block/DoorBlock.h"
#include "../../../world/block/PistonBlock.h"
#include "../../../world/redstone/WireContainerPlacement.h"
#include "../../../world/redstone/WireFaceGeometry.h"
#include "../../../world/World.h"
#include "../item/ItemSpawnSystem.h"

namespace ecs {

namespace {

[[noreturn]] void failBlockBreakSystem(const std::string& message) {
    std::cerr << message << '\n';
    std::abort();
}

const IGameplayModeRules& resolveModeRules(const GameplayRegistry& registry) {
    if (registry.ctxHas<GameplayRuntimeContext>()) {
        const auto& runtime = registry.ctxGet<GameplayRuntimeContext>();
        if (runtime.modeRules != nullptr) {
            return *runtime.modeRules;
        }
    }
    return SurvivalModeRules::instance();
}

void resetBreakSession(BlockBreakComponent& blockBreak, BlockInteractionRuntimeComponent& runtime) {
    runtime.breakActive = false;
    runtime.breakElapsedMs = 0.0f;
    runtime.breakRequiredMs = 0.0f;
    runtime.breakFeedbackTimer = 0.0f;
    runtime.breakBlockPos = glm::ivec3{};
    blockBreak.active = false;
    blockBreak.blockPos = glm::ivec3{};
    blockBreak.hitNormal = glm::ivec3{};
    blockBreak.progress01 = 0.0f;
}

constexpr float kSurvivalBreakCooldownSeconds = 0.25f;
constexpr float kSurvivalBreakFeedbackIntervalSeconds = 0.20f;
constexpr float kBreakHitSoundVolume = 0.55f;
constexpr int kBreakHitParticleCount = 10;

std::string_view requiredToolKind(const BlockDef& blockDef) {
    switch (blockDef.materialKind) {
    case BlockMaterialKinds::STONE:
    case BlockMaterialKinds::ORE:
    case BlockMaterialKinds::METAL: return "pickaxe";
    case BlockMaterialKinds::WOOD: return "axe";
    case BlockMaterialKinds::DIRT:
    case BlockMaterialKinds::GRASS:
    case BlockMaterialKinds::SAND: return "shovel";
    default: return {};
    }
}

float survivalBreakDurationMs(const BlockID targetBlock, const ItemStack& heldStack) {
    const BlockDef& blockDef = BlockRegistry::get(targetBlock);
    const float baseDurationMs = std::max(1.0f, static_cast<float>(blockDef.timeToBreak));
    const std::string_view requiredKind = requiredToolKind(blockDef);

    if (heldStack.isEmpty() || requiredKind.empty()) {
        return baseDurationMs;
    }

    const ItemDef& itemDef = ItemRegistry::get(heldStack.itemId);
    if (!itemDef.isTool || itemDef.toolKind != requiredKind) {
        return baseDurationMs;
    }

    return std::max(1.0f, baseDurationMs / itemDef.toolEfficiency);
}

bool isWireContainerState(const BlockStateId stateId) {
    if (stateId == NULL_BLOCK_STATE) {
        return false;
    }
    const BlockID blockId = BlockStateRegistry::getBlockId(stateId);
    return BlockRegistry::getFast(blockId).isWireContainer;
}

bool isAxisNormal(const glm::ivec3& normal) {
    const int components = (normal.x == 0 ? 0 : 1) + (normal.y == 0 ? 0 : 1) + (normal.z == 0 ? 0 : 1);
    return components == 1 && normal.x >= -1 && normal.x <= 1 && normal.y >= -1 && normal.y <= 1 && normal.z >= -1 &&
           normal.z <= 1;
}

WireContainerParts removeTargetWireContainerParts(World& world, const glm::ivec3& hitBlock,
                                                  const glm::ivec3& hitNormal) {
    const BlockStateId targetState = world.getBlockState(hitBlock.x, hitBlock.y, hitBlock.z);
    if (!isWireContainerState(targetState)) {
        return {};
    }
    if (!isAxisNormal(hitNormal)) {
        failBlockBreakSystem("Wire container part break requires an axis-aligned hit normal");
    }

    const uint16_t facing = WireFaceGeometry::facingFromSurfaceNormal(hitNormal);
    return WireContainerPlacement::removePartsOnFace(world, hitBlock, facing);
}

BlockID removeTargetBlock(World& world, const glm::ivec3& hitBlock, std::vector<glm::ivec3>& removedPositions) {
    const BlockStateId targetState = world.getBlockState(hitBlock.x, hitBlock.y, hitBlock.z);
    if (BedBlockLogic::isBedState(targetState)) {
        return BedBlockLogic::removeBed(world, hitBlock, &removedPositions);
    }
    if (DoorBlockLogic::isDoorState(targetState)) {
        return DoorBlockLogic::removeDoor(world, hitBlock, &removedPositions);
    }
    if (PistonBlockLogic::isPistonAssemblyState(targetState)) {
        return PistonBlockLogic::removePistonAssembly(world, hitBlock, &removedPositions);
    }

    world.setBlockState(hitBlock.x, hitBlock.y, hitBlock.z, NULL_BLOCK_STATE);
    removedPositions.push_back(hitBlock);
    return BlockStateRegistry::getBlockId(targetState);
}

WireContainerParts copyWireContainerPartsAt(const World& world, const glm::ivec3& position) {
    WireContainerParts parts;
    if (const WireContainerParts* storedParts = world.wireContainerParts().find(position)) {
        parts = *storedParts;
    }
    return parts;
}

void spawnWireContainerPartDrops(GameplayRegistry& registry, const WireContainerParts& parts,
                                 const glm::ivec3& position) {
    for (const BlockID blockId : WireContainerPlacement::wireBlocksForParts(parts)) {
        const ItemID dropItem = BlockDropTable::getDropItem(blockId);
        if (dropItem == RUNTIME_ID_NULL) {
            failBlockBreakSystem("Wire container part block has no drop item: " +
                                 BlockRegistry::getFast(blockId).namespacedId.full());
        }
        ItemSpawnSystem::spawn(registry, dropItem, position, 1);
    }
}

} // namespace

void BlockBreakSystem::update(SystemContext& ctx) {
    if (!ctx.services.worldView)
        return;
    const auto& worldView = *ctx.services.worldView;
    World* mutableWorld = ctx.services.world.get();
    auto& registry = ctx.registry;
    const float dt = ctx.dt;

    const IGameplayModeRules& modeRules = resolveModeRules(registry);
    auto& audioBus = ensureAudioEventBus(registry);
    auto& particleBus = ensureParticleEventBus(registry);
    auto& dropBus = ensureDropSpawnEventBus(registry);

    auto view =
        registry
            .view<LocalPlayerTag, BlockActionIntentComponent, BlockTargetComponent, BlockBreakComponent,
                  BlockInteractionRuntimeComponent, InventoryComponent, InventoryDataComponent, TransformComponent>();
    for (auto e : view) {
        auto& runtime = view.get<BlockInteractionRuntimeComponent>(e);
        auto& blockBreak = view.get<BlockBreakComponent>(e);
        const auto& intent = view.get<BlockActionIntentComponent>(e);
        const auto& target = view.get<BlockTargetComponent>(e);
        const auto& transform = view.get<TransformComponent>(e);
        const auto& inventoryState = view.get<InventoryComponent>(e);
        auto& inventoryData = view.get<InventoryDataComponent>(e);

        inventoryData.inventory.setSelectedSlot(inventoryState.selectedHotbarSlot);

        // Track button edges so single taps bypass hold-to-repeat cooldowns.
        const bool freshBreakClick = intent.wantsBreak && !runtime.wasBreakHeld;
        runtime.wasBreakHeld = intent.wantsBreak;

        runtime.creativeBreakCooldownRemaining = std::max(0.0f, runtime.creativeBreakCooldownRemaining - dt);
        runtime.survivalBreakCooldownRemaining = std::max(0.0f, runtime.survivalBreakCooldownRemaining - dt);

        if (!intent.wantsBreak) {
            runtime.creativeBreakCooldownRemaining = 0.0f;
            runtime.survivalBreakCooldownRemaining = 0.0f;
            resetBreakSession(blockBreak, runtime);
            continue;
        }

        if (!target.hasTarget) {
            resetBreakSession(blockBreak, runtime);
            if (freshBreakClick) {
                ++runtime.heldItemSwingSequence;
            }
            continue;
        }

        const glm::ivec3 hitBlock = target.targetBlock;

        // Server-side distance validation: the player's eye must be within reach of the block AABB.
        const glm::vec3 eyePos = transform.position + glm::vec3(0.0f, transform.eyeHeight, 0.0f);
        if (!isBlockWithinEyeReach(eyePos, hitBlock, kBlockInteractionReach)) {
            resetBreakSession(blockBreak, runtime);
            continue;
        }

        const BlockStateId targetState = worldView.getBlockState(hitBlock.x, hitBlock.y, hitBlock.z);
        const BlockID targetBlock = BlockStateRegistry::getBlockId(targetState);
        if (targetState == NULL_BLOCK_STATE || !BlockRegistry::get(targetBlock).isSelectable) {
            resetBreakSession(blockBreak, runtime);
            continue;
        }

        if (!modeRules.shouldReportBreakProgress()) {
            // Creative instant break
            if (!freshBreakClick && runtime.creativeBreakCooldownRemaining > 0.0f)
                continue;
            if (mutableWorld == nullptr) {
                if (ctx.services.gameClient) {
                    net::ClientBlockAction action;
                    action.sequence = ++runtime.heldItemSwingSequence;
                    action.action = net::ClientBlockActionType::Break;
                    action.targetBlock = hitBlock;
                    action.placeBlock = target.placeBlock;
                    action.hitNormal = target.hitNormal;
                    action.playerPosition = transform.position;
                    ctx.services.gameClient->sendBlockAction(action);
                } else {
                    ++runtime.heldItemSwingSequence;
                }
                runtime.creativeBreakCooldownRemaining = modeRules.breakDurationMs(targetBlock) / 1000.0f;
                resetBreakSession(blockBreak, runtime);
                continue;
            }

            const WireContainerParts removedWireParts =
                removeTargetWireContainerParts(*mutableWorld, hitBlock, target.hitNormal);
            if (!removedWireParts.empty()) {
                audioBus.push({blockSoundEventId(targetBlock, "break"), glm::vec3(hitBlock), true, 1.0f});
                particleBus.push({hitBlock, targetBlock});
                runtime.creativeBreakCooldownRemaining = modeRules.breakDurationMs(targetBlock) / 1000.0f;
                ++runtime.heldItemSwingSequence;
                resetBreakSession(blockBreak, runtime);
                continue;
            }
            if (isWireContainerState(targetState)) {
                resetBreakSession(blockBreak, runtime);
                continue;
            }

            std::vector<glm::ivec3> removedPositions;
            const BlockID brokenBlock = removeTargetBlock(*mutableWorld, hitBlock, removedPositions);
            const bool handledStorage = handleBlockEntityInventoryBreak(registry, brokenBlock, hitBlock, true);
            const bool handledMachine = handleMachineInventoryBreak(registry, brokenBlock, hitBlock, true);
            static_cast<void>(handledStorage);
            static_cast<void>(handledMachine);
            audioBus.push({blockSoundEventId(brokenBlock, "break"), glm::vec3(hitBlock), true, 1.0f});
            for (const glm::ivec3& removedPos : removedPositions) {
                particleBus.push({removedPos, brokenBlock});
            }
            runtime.creativeBreakCooldownRemaining = modeRules.breakDurationMs(targetBlock) / 1000.0f;
            ++runtime.heldItemSwingSequence;
            resetBreakSession(blockBreak, runtime);
            continue;
        }

        // Survival break with progress
        if (runtime.survivalBreakCooldownRemaining > 0.0f) {
            resetBreakSession(blockBreak, runtime);
            continue;
        }

        const float requiredMs = survivalBreakDurationMs(targetBlock, inventoryData.inventory.getSelectedStack());
        if (!runtime.breakActive || runtime.breakBlockPos != hitBlock) {
            runtime.breakActive = true;
            runtime.breakBlockPos = hitBlock;
            runtime.breakElapsedMs = 0.0f;
            runtime.breakRequiredMs = requiredMs;
            runtime.breakFeedbackTimer = 0.0f;
        }
        runtime.breakRequiredMs = requiredMs;

        runtime.breakElapsedMs += dt * 1000.0f;
        blockBreak.active = true;
        blockBreak.blockPos = hitBlock;
        blockBreak.hitNormal = target.hitNormal;
        blockBreak.progress01 = std::clamp(runtime.breakElapsedMs / runtime.breakRequiredMs, 0.0f, 1.0f);

        // Periodically emit mining chip particles and a quieter hit sound while progress is ongoing.
        runtime.breakFeedbackTimer -= dt;
        if (runtime.breakFeedbackTimer <= 0.0f) {
            if (runtime.breakElapsedMs < runtime.breakRequiredMs) {
                audioBus.push({blockSoundEventId(targetBlock, "hit"), glm::vec3(hitBlock) + glm::vec3(0.5f), true,
                               kBreakHitSoundVolume});
                particleBus.push(makeImpactParticleEvent(target.hitPosition, targetBlock, kBreakHitParticleCount));
            }
            runtime.breakFeedbackTimer = kSurvivalBreakFeedbackIntervalSeconds;
        }

        if (runtime.breakElapsedMs >= runtime.breakRequiredMs) {
            if (mutableWorld == nullptr) {
                if (ctx.services.gameClient) {
                    net::ClientBlockAction action;
                    action.sequence = ++runtime.heldItemSwingSequence;
                    action.action = net::ClientBlockActionType::Break;
                    action.targetBlock = hitBlock;
                    action.placeBlock = target.placeBlock;
                    action.hitNormal = target.hitNormal;
                    action.playerPosition = transform.position;
                    ctx.services.gameClient->sendBlockAction(action);
                } else {
                    ++runtime.heldItemSwingSequence;
                }
                runtime.survivalBreakCooldownRemaining = kSurvivalBreakCooldownSeconds;
                resetBreakSession(blockBreak, runtime);
                continue;
            }
            const WireContainerParts removedWireParts =
                removeTargetWireContainerParts(*mutableWorld, hitBlock, target.hitNormal);
            if (!removedWireParts.empty()) {
                audioBus.push({blockSoundEventId(targetBlock, "break"), glm::vec3(hitBlock), true, 1.0f});
                particleBus.push({hitBlock, targetBlock});
                spawnWireContainerPartDrops(registry, removedWireParts, hitBlock);
                applySelectedToolDurabilityWear(inventoryData.inventory);
                ++runtime.heldItemSwingSequence;
                runtime.survivalBreakCooldownRemaining = kSurvivalBreakCooldownSeconds;
                resetBreakSession(blockBreak, runtime);
                continue;
            }
            if (isWireContainerState(targetState)) {
                resetBreakSession(blockBreak, runtime);
                continue;
            }
            std::vector<glm::ivec3> removedPositions;
            const WireContainerParts brokenWireParts = copyWireContainerPartsAt(*mutableWorld, hitBlock);
            const BlockID brokenBlock = removeTargetBlock(*mutableWorld, hitBlock, removedPositions);
            const bool handledStorage = handleBlockEntityInventoryBreak(registry, brokenBlock, hitBlock, true);
            const bool handledMachine = handleMachineInventoryBreak(registry, brokenBlock, hitBlock, true);
            static_cast<void>(handledStorage);
            static_cast<void>(handledMachine);
            audioBus.push({blockSoundEventId(brokenBlock, "break"), glm::vec3(hitBlock), true, 1.0f});
            for (const glm::ivec3& removedPos : removedPositions) {
                particleBus.push({removedPos, brokenBlock});
            }
            if (brokenWireParts.empty()) {
                dropBus.push({brokenBlock, hitBlock});
            } else {
                spawnWireContainerPartDrops(registry, brokenWireParts, hitBlock);
            }
            applySelectedToolDurabilityWear(inventoryData.inventory);
            ++runtime.heldItemSwingSequence;
            runtime.survivalBreakCooldownRemaining = kSurvivalBreakCooldownSeconds;
            resetBreakSession(blockBreak, runtime);
        }
    }
}

} // namespace ecs
