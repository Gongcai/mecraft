#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

#include <glm/vec3.hpp>

#include "../src/ecs/GameplayRegistry.h"
#include "../src/ecs/GameplayServices.h"
#include "../src/ecs/SystemContext.h"
#include "../src/ecs/components/Components.h"
#include "../src/ecs/systems/audio/PlayerFootstepAudioSystem.h"
#include "../src/ecs/systems/interaction/BlockBreakSystem.h"
#include "../src/ecs/systems/interaction/BlockPlaceSystem.h"
#include "../src/ecs/systems/interaction/BlockTargetSystem.h"
#include "../src/ecs/util/AudioEventBuffer.h"
#include "../src/ecs/util/GameplayRuntimeContext.h"
#include "../src/ecs/util/ParticleEventBuffer.h"
#include "../src/game/modes/GameplayModeRules.h"
#include "../src/item/Item.h"
#include "../src/world/World.h"

namespace {

int fail(const char* message) {
    std::cerr << "[block_break_tool_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

template <typename System>
void runUpdate(System& system, ecs::GameplayRegistry& registry, ecs::GameplayServices& services, const float dt,
               const uint64_t tickIndex = 0) {
    ecs::SystemContext ctx{registry, services, dt, tickIndex};
    system.update(ctx);
}

void initWorld(World& world) {
    world.init(20260624);
    world.setRenderDistance(1);
    for (int i = 0; i < 8; ++i) {
        world.update(glm::vec3(0.0f), 1.0f / 20.0f);
    }
}

void clearCell(World& world, const glm::ivec3& pos) {
    world.setBlockState(pos.x, pos.y, pos.z, NULL_BLOCK_STATE);
}

entt::entity createInteractionPlayer(ecs::GameplayRegistry& registry, const glm::vec3& feetPosition) {
    const entt::entity player = registry.create();
    registry.emplace<ecs::LocalPlayerTag>(player);

    ecs::TransformComponent transform;
    transform.position = feetPosition;
    transform.eyeHeight = 1.62f;
    registry.emplace<ecs::TransformComponent>(player, transform);

    registry.emplace<ecs::BlockActionIntentComponent>(player);
    registry.emplace<ecs::BlockTargetComponent>(player);
    registry.emplace<ecs::BlockBreakComponent>(player);
    registry.emplace<ecs::BlockInteractionRuntimeComponent>(player);

    ecs::InventoryComponent inventoryComponent;
    inventoryComponent.selectedHotbarSlot = 0;
    registry.emplace<ecs::InventoryComponent>(player, inventoryComponent);
    registry.emplace<ecs::InventoryDataComponent>(player);

    return player;
}

void setTargetBlock(ecs::GameplayRegistry& registry, const entt::entity player, const glm::ivec3& blockPos,
                    const glm::ivec3& hitNormal = glm::ivec3(0, 1, 0)) {
    auto& target = registry.get<ecs::BlockTargetComponent>(player);
    target.hasTarget = true;
    target.targetBlock = blockPos;
    target.placeBlock = blockPos + hitNormal;
    target.hitNormal = hitNormal;
    target.hitPosition = glm::vec3(blockPos) + glm::vec3(0.5f);
}

void enableCreativeMode(ecs::GameplayRegistry& registry) {
    auto& runtimeContext = registry.ctxSet<ecs::GameplayRuntimeContext>();
    runtimeContext.modeRules = &CreativeModeRules::instance();
    runtimeContext.gameplayMode = GameplayMode::Creative;
}

int testToolBreakDurationAndDurability() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const glm::ivec3 stonePos(0, 122, 0);
    world.setBlock(stonePos.x, stonePos.y, stonePos.z, stoneId);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    const entt::entity player =
        createInteractionPlayer(registry, glm::vec3(stonePos) + glm::vec3(0.5f, 0.5f, 2.5f));
    registry.get<ecs::BlockActionIntentComponent>(player).wantsBreak = true;
    setTargetBlock(registry, player, stonePos);

    ecs::InventoryDataComponent& inventoryData = registry.get<ecs::InventoryDataComponent>(player);
    const ItemID pickaxeId = ItemRegistry::requireIdByName("minecraft:iron_pickaxe");
    ItemStack pickaxe;
    pickaxe.itemId = pickaxeId;
    pickaxe.count = 1;
    pickaxe.durability = 2;
    inventoryData.inventory.setSlotStack(0, pickaxe);

    ecs::BlockBreakSystem breakSystem;
    runUpdate(breakSystem, registry, services, 0.30f, 1);

    if (world.getBlock(stonePos.x, stonePos.y, stonePos.z) != NULL_BLOCK_STATE) {
        return fail("iron pickaxe should break stone within the accelerated duration");
    }

    const ItemStack held = inventoryData.inventory.getSlotStack(0);
    if (held.itemId != pickaxeId || held.count != 1 || held.durability != 1) {
        return fail("successful block break should consume one point of tool durability");
    }
    return EXIT_SUCCESS;
}

int testEyeBasedOverheadBlockReach() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const glm::ivec3 overheadPos(0, 125, 0);
    world.setBlock(overheadPos.x, overheadPos.y, overheadPos.z, stoneId);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    // Eye sits at y=120.12: 4.88m below the overhead block, while feet-to-center is 7.0m.
    const entt::entity player = createInteractionPlayer(registry, glm::vec3(0.5f, 118.5f, 0.5f));
    auto& camera = registry.emplace<ecs::CameraStateComponent>(player);
    camera.front = glm::vec3(0.0f, 1.0f, 0.0f);
    camera.up = glm::vec3(0.0f, 0.0f, -1.0f);
    registry.get<ecs::BlockActionIntentComponent>(player).wantsBreak = true;
    enableCreativeMode(registry);

    ecs::BlockTargetSystem targetSystem;
    runUpdate(targetSystem, registry, services, 0.05f, 1);

    const ecs::BlockTargetComponent& target = registry.get<ecs::BlockTargetComponent>(player);
    if (!target.hasTarget || target.targetBlock != overheadPos) {
        return fail("looking straight up should highlight a block 4.9m above the eyes within the 6m pick distance");
    }
    if (std::fabs(target.hitPosition.y - 125.0f) > 0.01f) {
        return fail("overhead raycast hit position should lie on the block bottom face");
    }

    ecs::BlockBreakSystem breakSystem;
    runUpdate(breakSystem, registry, services, 0.05f, 2);
    if (world.getBlock(overheadPos.x, overheadPos.y, overheadPos.z) != NULL_BLOCK_STATE) {
        return fail("a highlighted overhead block must be breakable using eye-to-AABB reach");
    }
    return EXIT_SUCCESS;
}

int testEyeBasedDownwardBlockReach() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const glm::ivec3 floorPos(0, 120, 0);
    world.setBlock(floorPos.x, floorPos.y, floorPos.z, stoneId);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    // Eye sits at y=126.62: 5.62m above the block top face.
    const entt::entity player = createInteractionPlayer(registry, glm::vec3(0.5f, 125.0f, 0.5f));
    auto& camera = registry.emplace<ecs::CameraStateComponent>(player);
    camera.front = glm::vec3(0.0f, -1.0f, 0.0f);
    camera.up = glm::vec3(0.0f, 0.0f, -1.0f);
    registry.get<ecs::BlockActionIntentComponent>(player).wantsBreak = true;
    enableCreativeMode(registry);

    ecs::BlockTargetSystem targetSystem;
    runUpdate(targetSystem, registry, services, 0.05f, 1);

    const ecs::BlockTargetComponent& target = registry.get<ecs::BlockTargetComponent>(player);
    if (!target.hasTarget || target.targetBlock != floorPos) {
        return fail("looking straight down should highlight the floor block within reach");
    }
    if (std::fabs(target.hitPosition.y - 121.0f) > 0.01f) {
        return fail("downward raycast hit position should lie on the block top face");
    }

    ecs::BlockBreakSystem breakSystem;
    runUpdate(breakSystem, registry, services, 0.05f, 2);
    if (world.getBlock(floorPos.x, floorPos.y, floorPos.z) != NULL_BLOCK_STATE) {
        return fail("a highlighted block 5.6m below the eyes must be breakable");
    }
    return EXIT_SUCCESS;
}

int testRapidClickResetsCreativeBreakCooldown() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const glm::ivec3 firstPos(0, 122, 0);
    const glm::ivec3 secondPos(1, 122, 0);
    world.setBlock(firstPos.x, firstPos.y, firstPos.z, stoneId);
    world.setBlock(secondPos.x, secondPos.y, secondPos.z, stoneId);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    const entt::entity player = createInteractionPlayer(registry, glm::vec3(0.5f, 120.0f, 0.5f));
    auto& intent = registry.get<ecs::BlockActionIntentComponent>(player);
    intent.wantsBreak = true;
    setTargetBlock(registry, player, firstPos);
    enableCreativeMode(registry);

    ecs::BlockBreakSystem breakSystem;
    runUpdate(breakSystem, registry, services, 0.05f, 1);
    if (world.getBlock(firstPos.x, firstPos.y, firstPos.z) != NULL_BLOCK_STATE) {
        return fail("first creative break should succeed immediately");
    }

    auto& runtime = registry.get<ecs::BlockInteractionRuntimeComponent>(player);
    if (runtime.creativeBreakCooldownRemaining <= 0.0f) {
        return fail("creative break should start its repeat cooldown");
    }

    // Holding LMB keeps the cooldown active and paces repeated breaks.
    setTargetBlock(registry, player, secondPos);
    runUpdate(breakSystem, registry, services, 0.05f, 2);
    if (world.getBlock(secondPos.x, secondPos.y, secondPos.z) == NULL_BLOCK_STATE) {
        return fail("holding break should respect the creative repeat cooldown");
    }

    // Releasing LMB clears the repeat cooldown immediately.
    intent.wantsBreak = false;
    runUpdate(breakSystem, registry, services, 0.05f, 3);
    if (runtime.creativeBreakCooldownRemaining != 0.0f) {
        return fail("releasing break should clear the creative repeat cooldown");
    }

    // A fresh tap breaks the next block without waiting out the old cooldown.
    intent.wantsBreak = true;
    runUpdate(breakSystem, registry, services, 0.05f, 4);
    if (world.getBlock(secondPos.x, secondPos.y, secondPos.z) != NULL_BLOCK_STATE) {
        return fail("rapid single-click after release should not be swallowed by the creative cooldown");
    }
    return EXIT_SUCCESS;
}

int testEmptyAirSwingFeedback() {
    World world;
    initWorld(world);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    const entt::entity player = createInteractionPlayer(registry, glm::vec3(0.5f, 120.0f, 0.5f));
    auto& intent = registry.get<ecs::BlockActionIntentComponent>(player);
    auto& runtime = registry.get<ecs::BlockInteractionRuntimeComponent>(player);
    intent.wantsBreak = true;

    ecs::BlockBreakSystem breakSystem;
    runUpdate(breakSystem, registry, services, 0.05f, 1);
    if (runtime.heldItemSwingSequence != 1) {
        return fail("first empty-air click should trigger one hand swing");
    }
    if (!runtime.wasBreakHeld) {
        return fail("held break state should be recorded on press");
    }

    runUpdate(breakSystem, registry, services, 0.05f, 2);
    if (runtime.heldItemSwingSequence != 1) {
        return fail("continuing to hold on empty air should not repeat the swing");
    }

    intent.wantsBreak = false;
    runUpdate(breakSystem, registry, services, 0.05f, 3);
    if (runtime.wasBreakHeld) {
        return fail("release tick should clear the held break state");
    }

    intent.wantsBreak = true;
    runUpdate(breakSystem, registry, services, 0.05f, 4);
    if (runtime.heldItemSwingSequence != 2) {
        return fail("second empty-air click after release should trigger a fresh swing");
    }
    return EXIT_SUCCESS;
}

int testSurvivalBreakFeedbackAndPostBreakCooldown() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const glm::ivec3 firstPos(0, 122, 0);
    const glm::ivec3 secondPos(2, 122, 0);
    world.setBlock(firstPos.x, firstPos.y, firstPos.z, stoneId);
    world.setBlock(secondPos.x, secondPos.y, secondPos.z, stoneId);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    const entt::entity player = createInteractionPlayer(registry, glm::vec3(0.5f, 120.0f, 0.5f));
    auto& intent = registry.get<ecs::BlockActionIntentComponent>(player);
    auto& runtime = registry.get<ecs::BlockInteractionRuntimeComponent>(player);
    intent.wantsBreak = true;
    setTargetBlock(registry, player, firstPos);

    const ItemID pickaxeId = ItemRegistry::requireIdByName("minecraft:iron_pickaxe");
    auto& inventoryData = registry.get<ecs::InventoryDataComponent>(player);
    ItemStack pickaxe;
    pickaxe.itemId = pickaxeId;
    pickaxe.count = 1;
    pickaxe.durability = 10;
    inventoryData.inventory.setSlotStack(0, pickaxe);

    ecs::BlockBreakSystem breakSystem;
    for (int i = 0; i < 4; ++i) {
        runUpdate(breakSystem, registry, services, 0.05f, static_cast<uint64_t>(1 + i));
    }
    if (world.getBlock(firstPos.x, firstPos.y, firstPos.z) == NULL_BLOCK_STATE) {
        return fail("stone should still be mining before the required survival duration elapses");
    }
    runUpdate(breakSystem, registry, services, 0.05f, 5);
    if (world.getBlock(firstPos.x, firstPos.y, firstPos.z) != NULL_BLOCK_STATE) {
        return fail("stone should break after 250ms of iron pickaxe mining");
    }

    const auto& audioEvents = ecs::ensureAudioEventBus(registry).events;
    bool foundHit = false;
    bool foundBreak = false;
    for (const ecs::PlaySoundEvent& event : audioEvents) {
        if (event.clipName == "block.stone.hit" && std::fabs(event.volume - 0.55f) < 0.001f) {
            foundHit = true;
        }
        if (event.clipName == "block.stone.break") {
            foundBreak = true;
        }
    }
    if (!foundHit || !foundBreak) {
        return fail("survival mining should emit periodic block.stone.hit feedback and a block.stone.break sound");
    }

    const auto& particleEvents = ecs::ensureParticleEventBus(registry).events;
    bool foundImpactChips = false;
    for (const ecs::BlockBreakParticleEvent& event : particleEvents) {
        if (event.useWorldPos && event.blockType == stoneId) {
            foundImpactChips = true;
        }
    }
    if (!foundImpactChips) {
        return fail("survival mining should spawn hit chip particles at the ray hit position");
    }

    if (runtime.survivalBreakCooldownRemaining <= 0.0f) {
        return fail("survival break should start the post-break guard cooldown");
    }
    if (runtime.breakActive) {
        return fail("break session should reset after completing a survival break");
    }

    // Holding LMB must not immediately chew through the next block behind the broken one.
    setTargetBlock(registry, player, secondPos);
    runUpdate(breakSystem, registry, services, 0.05f, 6);
    if (world.getBlock(secondPos.x, secondPos.y, secondPos.z) == NULL_BLOCK_STATE) {
        return fail("post-break guard cooldown should protect the next block while LMB stays held");
    }
    if (runtime.breakElapsedMs != 0.0f) {
        return fail("guarded block should not accumulate break progress");
    }

    // Releasing LMB clears the guard cooldown for deliberate rapid clicks.
    intent.wantsBreak = false;
    runUpdate(breakSystem, registry, services, 0.05f, 7);
    if (runtime.survivalBreakCooldownRemaining != 0.0f) {
        return fail("releasing break should clear the post-break guard cooldown");
    }

    intent.wantsBreak = true;
    for (int i = 0; i < 5; ++i) {
        runUpdate(breakSystem, registry, services, 0.05f, static_cast<uint64_t>(8 + i));
    }
    if (world.getBlock(secondPos.x, secondPos.y, secondPos.z) != NULL_BLOCK_STATE) {
        return fail("fresh click after release should break the next block after its full mining duration");
    }
    return EXIT_SUCCESS;
}

int testEyeBasedHighPlacementReach() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const glm::ivec3 supportPos(0, 122, 0);
    const glm::ivec3 highPlacePos(0, 127, 0);
    world.setBlock(supportPos.x, supportPos.y, supportPos.z, stoneId);
    clearCell(world, highPlacePos);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    // Eye sits at y=121.62: 5.38m below the placement cell, while feet-to-center is 7.5m.
    const entt::entity player = createInteractionPlayer(registry, glm::vec3(0.5f, 120.0f, 0.5f));
    registry.emplace<ecs::MoveIntentComponent>(player);
    registry.emplace<ecs::PhysicsBodyComponent>(player);
    registry.emplace<ecs::CameraStateComponent>(player);

    auto& intent = registry.get<ecs::BlockActionIntentComponent>(player);
    intent.wantsPlace = true;
    auto& target = registry.get<ecs::BlockTargetComponent>(player);
    target.hasTarget = true;
    target.targetBlock = supportPos;
    target.placeBlock = highPlacePos;
    target.hitNormal = glm::ivec3(0, 1, 0);
    target.hitPosition = glm::vec3(0.5f, 123.0f, 0.5f);

    auto& inventoryData = registry.get<ecs::InventoryDataComponent>(player);
    ItemStack stoneStack;
    stoneStack.itemId = ItemRegistry::requireIdByName("minecraft:stone");
    stoneStack.count = 1;
    inventoryData.inventory.setSlotStack(0, stoneStack);

    ecs::BlockPlaceSystem placeSystem;
    runUpdate(placeSystem, registry, services, 0.05f, 1);
    if (world.getBlock(highPlacePos.x, highPlacePos.y, highPlacePos.z) == NULL_BLOCK_STATE) {
        return fail("placement validation should use eye-to-AABB reach for cells above the player");
    }
    return EXIT_SUCCESS;
}

int testRapidClickResetsPlaceCooldown() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const glm::ivec3 groundPos(0, 122, 0);
    const glm::ivec3 firstPlace(0, 123, 0);
    const glm::ivec3 secondPlace(1, 123, 0);
    world.setBlock(groundPos.x, groundPos.y, groundPos.z, stoneId);
    clearCell(world, firstPlace);
    clearCell(world, secondPlace);

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.world = &world;
    services.worldView = &world;

    const entt::entity player = createInteractionPlayer(registry, glm::vec3(0.5f, 120.0f, 0.5f));
    registry.emplace<ecs::MoveIntentComponent>(player);
    registry.emplace<ecs::PhysicsBodyComponent>(player);
    registry.emplace<ecs::CameraStateComponent>(player);

    auto& intent = registry.get<ecs::BlockActionIntentComponent>(player);
    intent.wantsPlace = true;
    auto& target = registry.get<ecs::BlockTargetComponent>(player);
    target.hasTarget = true;
    target.targetBlock = groundPos;
    target.placeBlock = firstPlace;
    target.hitNormal = glm::ivec3(0, 1, 0);
    target.hitPosition = glm::vec3(0.5f, 123.0f, 0.5f);

    auto& inventoryData = registry.get<ecs::InventoryDataComponent>(player);
    ItemStack stoneStack;
    stoneStack.itemId = ItemRegistry::requireIdByName("minecraft:stone");
    stoneStack.count = 2;
    inventoryData.inventory.setSlotStack(0, stoneStack);

    ecs::BlockPlaceSystem placeSystem;
    runUpdate(placeSystem, registry, services, 0.05f, 1);
    if (world.getBlock(firstPlace.x, firstPlace.y, firstPlace.z) == NULL_BLOCK_STATE) {
        return fail("first placement should succeed immediately");
    }
    auto& runtime = registry.get<ecs::BlockInteractionRuntimeComponent>(player);
    if (runtime.placeCooldownRemaining <= 0.0f) {
        return fail("placement should start its repeat cooldown");
    }
    if (inventoryData.inventory.getSelectedStack().count != 1) {
        return fail("placement should consume one item");
    }

    target.placeBlock = secondPlace;
    target.hitPosition = glm::vec3(1.5f, 123.0f, 0.5f);
    runUpdate(placeSystem, registry, services, 0.05f, 2);
    if (world.getBlock(secondPlace.x, secondPlace.y, secondPlace.z) != NULL_BLOCK_STATE) {
        return fail("holding place should respect the placement cooldown");
    }

    intent.wantsPlace = false;
    runUpdate(placeSystem, registry, services, 0.05f, 3);
    if (runtime.placeCooldownRemaining != 0.0f) {
        return fail("releasing place should clear the placement cooldown");
    }
    if (runtime.wasPlaceHeld) {
        return fail("release tick should clear the held place state");
    }

    intent.wantsPlace = true;
    runUpdate(placeSystem, registry, services, 0.05f, 4);
    if (!runtime.wasPlaceHeld) {
        return fail("press tick should record the held place state");
    }
    if (world.getBlock(secondPlace.x, secondPlace.y, secondPlace.z) == NULL_BLOCK_STATE) {
        return fail("rapid single-click place after release should not be swallowed by the cooldown");
    }
    if (inventoryData.inventory.getSelectedStack().count != 0) {
        return fail("second placement should consume the last item");
    }
    return EXIT_SUCCESS;
}

int testMaterialFootstepAudio() {
    World world;
    initWorld(world);

    const BlockID stoneId = BlockRegistry::requireIdByName("minecraft:stone");
    const BlockID sandId = BlockRegistry::requireIdByName("minecraft:sand");
    const glm::ivec3 groundPos(0, 122, 0);
    world.setBlock(groundPos.x, groundPos.y, groundPos.z, stoneId);
    clearCell(world, glm::ivec3(0, 123, 0));

    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    services.worldView = &world;

    const entt::entity player = registry.create();
    registry.emplace<ecs::LocalPlayerTag>(player);
    ecs::TransformComponent transform;
    transform.position = glm::vec3(0.5f, 123.0f, 0.5f);
    registry.emplace<ecs::TransformComponent>(player, transform);

    ecs::PhysicsBodyComponent physics;
    physics.body.isGrounded = true;
    physics.body.velocity = glm::vec3(4.5f, 0.0f, 0.0f);
    physics.body.halfExtents = glm::vec3(0.3f, 0.9f, 0.3f);
    registry.emplace<ecs::PhysicsBodyComponent>(player, physics);
    registry.emplace<ecs::MoveIntentComponent>(player);
    registry.emplace<ecs::FootstepStateComponent>(player);
    registry.emplace<ecs::LandingStateComponent>(player);

    auto& audioBus = ecs::ensureAudioEventBus(registry);
    ecs::PlayerFootstepAudioSystem footstepSystem;
    runUpdate(footstepSystem, registry, services, 0.1f, 1);

    if (audioBus.events.empty() || audioBus.events.front().clipName != "block.stone.step") {
        return fail("walking on stone should emit block.stone.step");
    }
    auto& footstep = registry.get<ecs::FootstepStateComponent>(player);
    if (footstep.timer <= 0.0f) {
        return fail("footstep stride distance should reset after emitting a step");
    }

    // Sneaking suppresses footsteps.
    audioBus.clear();
    registry.get<ecs::MoveIntentComponent>(player).wantsCrouch = true;
    runUpdate(footstepSystem, registry, services, 0.5f, 2);
    if (!audioBus.events.empty()) {
        return fail("sneaking should not emit footsteps");
    }

    // Pushing against a wall (near-zero speed) emits no footsteps.
    registry.get<ecs::MoveIntentComponent>(player).wantsCrouch = false;
    registry.get<ecs::PhysicsBodyComponent>(player).body.velocity = glm::vec3(0.0f);
    footstep.timer = 0.0f;
    runUpdate(footstepSystem, registry, services, 0.5f, 3);
    if (!audioBus.events.empty()) {
        return fail("standing against a wall should not emit footsteps");
    }

    // Material changes to sand.
    world.setBlock(groundPos.x, groundPos.y, groundPos.z, sandId);
    registry.get<ecs::PhysicsBodyComponent>(player).body.velocity = glm::vec3(4.5f, 0.0f, 0.0f);
    footstep.timer = 0.0f;
    runUpdate(footstepSystem, registry, services, 0.1f, 4);
    if (audioBus.events.empty() || audioBus.events.front().clipName != "block.sand.step") {
        return fail("walking on sand should emit block.sand.step");
    }

    // Material changes to grass_block (must map to grass, not stone).
    const BlockID grassBlockId = BlockRegistry::requireIdByName("minecraft:grass_block");
    if (BlockRegistry::get(grassBlockId).materialKind != BlockMaterialKinds::GRASS) {
        return fail("grass_block should infer BlockMaterialKinds::GRASS");
    }
    audioBus.clear();
    world.setBlock(groundPos.x, groundPos.y, groundPos.z, grassBlockId);
    footstep.timer = 0.0f;
    runUpdate(footstepSystem, registry, services, 0.1f, 5);
    if (audioBus.events.empty() || audioBus.events.front().clipName != "block.grass.step") {
        return fail("walking on grass_block should emit block.grass.step");
    }

    // Verify dirt, farmland, wooden stairs, and ice infer their proper material categories.
    const BlockID dirtId = BlockRegistry::requireIdByName("minecraft:dirt");
    const BlockID farmlandId = BlockRegistry::requireIdByName("minecraft:farmland");
    const BlockID oakStairsId = BlockRegistry::requireIdByName("minecraft:oak_stairs");
    const BlockID iceId = BlockRegistry::requireIdByName("minecraft:ice");
    if (BlockRegistry::get(dirtId).materialKind != BlockMaterialKinds::DIRT ||
        BlockRegistry::get(farmlandId).materialKind != BlockMaterialKinds::DIRT ||
        BlockRegistry::get(oakStairsId).materialKind != BlockMaterialKinds::WOOD ||
        BlockRegistry::get(iceId).materialKind != BlockMaterialKinds::ICE) {
        return fail("dirt, farmland, oak_stairs, and ice should infer non-default material kinds");
    }
    return EXIT_SUCCESS;
}

} // namespace

int main() {
    BlockRegistry::init(nullptr);
    ItemRegistry::init();
    BlockDropTable::init();

    if (testToolBreakDurationAndDurability() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testEyeBasedOverheadBlockReach() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testEyeBasedDownwardBlockReach() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testRapidClickResetsCreativeBreakCooldown() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testEmptyAirSwingFeedback() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testSurvivalBreakFeedbackAndPostBreakCooldown() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testEyeBasedHighPlacementReach() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testRapidClickResetsPlaceCooldown() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    if (testMaterialFootstepAudio() != EXIT_SUCCESS)
        return EXIT_FAILURE;

    std::cout << "[block_break_tool_test] PASS\n";
    return EXIT_SUCCESS;
}
