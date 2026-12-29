#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

#include <glm/vec3.hpp>

#include "../src/game/modes/GameplayModeRules.h"
#include "../src/ecs/GameplayRegistry.h"
#include "../src/ecs/GameplayServices.h"
#include "../src/ecs/SystemContext.h"
#include "../src/ecs/components/Components.h"
#include "../src/ecs/systems/player/CharacterPhysicsSystem.h"
#include "../src/ecs/util/GameplayRuntimeContext.h"
#include "../src/physics/PhysicsSystem.h"
#include "../src/world/block/BlockCollision.h"
#include "../src/world/fluid/FluidState.h"
#include "../src/world/block/BlockStateRegistry.h"
#include "../src/world/block/PropIndices.h"
#include "../src/world/World.h"

namespace {

constexpr float kDt = 1.0f / 60.0f;

int fail(const char* message) {
    std::cerr << "[physics_mvp_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

void loadChunks(World& world) {
    world.setRenderDistance(1);
    for (int i = 0; i < 8; ++i) {
        world.update(glm::vec3(0.0f, 0.0f, 0.0f));
    }
}

bool bodyOverlapsWorld(const World& world, const PhysicsBody& body) {
    const glm::vec3 center = body.position + body.colliderOffset;
    const glm::vec3 queryMin = center - body.halfExtents;
    const glm::vec3 queryMax = center + body.halfExtents;
    const int minX = static_cast<int>(std::floor(queryMin.x));
    const int maxX = static_cast<int>(std::floor(queryMax.x - 0.001f));
    const int minY = static_cast<int>(std::floor(queryMin.y));
    const int maxY = static_cast<int>(std::floor(queryMax.y - 0.001f));
    const int minZ = static_cast<int>(std::floor(queryMin.z));
    const int maxZ = static_cast<int>(std::floor(queryMax.z - 0.001f));

    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                const BlockStateId state = world.getBlockState(x, y, z);
                if (BlockCollision::intersects(state, glm::ivec3(x, y, z), queryMin, queryMax)) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

int main() {
    BlockRegistry::init(nullptr);

    World world;
    world.init(20260328);
    loadChunks(world);

    const int surfaceY = world.getSurfaceY(0, 0);

    // Case 1: free-fall should land on the flat ground.
    PhysicsBody falling;
    falling.position = glm::vec3(0.5f, static_cast<float>(surfaceY) + 6.0f, 0.5f);

    physics::PhysicsSystem phys(&world);

    MoveIntent idleIntent{};
    for (int i = 0; i < 600; ++i) {
        phys.updateBody(falling, idleIntent, kDt);
    }

    const float expectedGroundY = static_cast<float>(surfaceY) + 1.0f + falling.halfExtents.y;
    if (!falling.isGrounded) {
        return fail("falling body did not become grounded");
    }
    if (std::abs(falling.position.y - expectedGroundY) > 0.03f) {
        return fail("falling body settled at unexpected Y");
    }
    if (std::abs(falling.velocity.y) > 0.01f) {
        return fail("vertical velocity should be near zero after landing");
    }

    // Case 2: moving into a wall should stop horizontal movement.
    world.setBlock(2, surfaceY + 1, 0, BlockRegistry::requireIdByName("minecraft:stone"));

    PhysicsBody runner;
    runner.position = glm::vec3(0.5f, expectedGroundY, 0.5f);
    runner.isGrounded = true;

    MoveIntent runRight{};
    runRight.move = glm::vec2(1.0f, 0.0f);

    for (int i = 0; i < 180; ++i) {
        phys.updateBody(runner, runRight, kDt);
    }

    if (!runner.hitWall) {
        return fail("runner should report wall contact");
    }
    if (runner.position.x > 1.71f) {
        return fail("runner passed through wall on X axis");
    }

    // Case 3: crouching on fully supported ground should still allow movement.
    const int stripY = surfaceY + 4;
    for (int x = -2; x <= 8; ++x) {
        for (int y = surfaceY + 1; y <= stripY + 2; ++y) {
            for (int z = 13; z <= 15; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = 0; x <= 5; ++x) {
        world.setBlock(x, stripY, 14, BlockRegistry::requireIdByName("minecraft:stone"));
    }

    const float stripTopY = static_cast<float>(stripY) + 1.0f + runner.halfExtents.y;

    PhysicsBody crouchRunner;
    crouchRunner.position = glm::vec3(0.5f, stripTopY + 0.0008f, 14.5f);
    crouchRunner.isGrounded = true;

    MoveIntent crouchRun{};
    crouchRun.move = glm::vec2(1.0f, 0.0f);
    crouchRun.wantsCrouch = true;

    for (int i = 0; i < 120; ++i) {
        phys.updateBody(crouchRunner, crouchRun, kDt);
    }

    if (crouchRunner.position.x <= 2.0f) {
        return fail("crouching body should move when there is ground support");
    }

    // Case 3.5: crouch speed should follow independent crouchSpeedMultiplier rather than sprint speed.
    const int speedLaneY = surfaceY + 5;
    for (int x = -2; x <= 40; ++x) {
        for (int y = surfaceY + 1; y <= speedLaneY + 2; ++y) {
            for (int z = 16; z <= 18; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = 0; x <= 35; ++x) {
        world.setBlock(x, speedLaneY, 17, BlockRegistry::requireIdByName("minecraft:stone"));
    }

    const float speedLaneTopY = static_cast<float>(speedLaneY) + 1.0f + runner.halfExtents.y;

    PhysicsBody sprintRunner;
    sprintRunner.position = glm::vec3(0.5f, speedLaneTopY, 17.5f);
    sprintRunner.isGrounded = true;

    PhysicsBody crouchSpeedRunner;
    crouchSpeedRunner.position = glm::vec3(0.5f, speedLaneTopY, 17.5f);
    crouchSpeedRunner.isGrounded = true;

    MoveIntent sprintMove{};
    sprintMove.move = glm::vec2(1.0f, 0.0f);
    sprintMove.wantsSprint = true;

    MoveIntent crouchSpeedMove{};
    crouchSpeedMove.move = glm::vec2(1.0f, 0.0f);
    crouchSpeedMove.wantsCrouch = true;

    for (int i = 0; i < 120; ++i) {
        phys.updateBody(sprintRunner, sprintMove, kDt);
        phys.updateBody(crouchSpeedRunner, crouchSpeedMove, kDt);
    }

    const float sprintDistance = sprintRunner.position.x - 0.5f;
    const float crouchDistance = crouchSpeedRunner.position.x - 0.5f;
    if (sprintDistance <= 0.05f) {
        return fail("sprint runner should have moved forward");
    }
    const float crouchToSprintRatio = crouchDistance / sprintDistance;
    const float crouchSpeed = crouchSpeedRunner.velocity.x;
    const float expectedCrouchSpeed = phys.tuning.moveSpeed * phys.tuning.crouchSpeedMultiplier;
    if (std::abs(crouchSpeed - expectedCrouchSpeed) > 0.08f) {
        return fail("crouch speed should match independent crouchSpeedMultiplier");
    }
    const float expectedRatio = phys.tuning.crouchSpeedMultiplier / phys.tuning.sprintMultiplier;
    if (std::abs(crouchToSprintRatio - expectedRatio) > 0.03f) {
        return fail("crouch to sprint distance ratio should match tuning multipliers");
    }

    // Case 4: crouching at a ledge should prevent moving into unsupported space.
    const int platformY = surfaceY + 2;
    for (int x = -5; x <= 20; ++x) {
        for (int y = surfaceY + 1; y <= platformY + 2; ++y) {
            for (int z = 5; z <= 12; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    world.setBlock(0, platformY, 8, BlockRegistry::requireIdByName("minecraft:stone"));
    world.setBlock(1, platformY, 8, BlockRegistry::requireIdByName("minecraft:stone"));
    world.setBlock(2, platformY, 8, BlockRegistry::requireIdByName("minecraft:stone"));

    const float platformTopY = static_cast<float>(platformY) + 1.0f + runner.halfExtents.y;

    PhysicsBody croucher;
    croucher.position = glm::vec3(1.5f, platformTopY, 8.5f);
    croucher.isGrounded = true;

    MoveIntent crouchMove{};
    crouchMove.move = glm::vec2(1.0f, 0.0f);
    crouchMove.wantsCrouch = true;

    for (int i = 0; i < 240; ++i) {
        phys.updateBody(croucher, crouchMove, kDt);
    }

    if (!croucher.isGrounded) {
        return fail("crouching body should stay grounded near ledge");
    }
    if (croucher.position.y < platformTopY - 0.03f) {
        return fail("crouching body should not fall from platform edge");
    }

    // Case 5: same movement without crouch should be able to drop off the ledge.
    PhysicsBody walker;
    walker.position = glm::vec3(1.5f, platformTopY, 8.5f);
    walker.isGrounded = true;

    MoveIntent walkOff{};
    walkOff.move = glm::vec2(1.0f, 0.0f);

    bool fellOffPlatform = false;
    for (int i = 0; i < 240; ++i) {
        phys.updateBody(walker, walkOff, kDt);
        if (walker.position.y < platformTopY - 0.3f) {
            fellOffPlatform = true;
            break;
        }
    }

    if (!fellOffPlatform) {
        return fail("non-crouching body should be able to walk off ledge");
    }

    // Case 6: model blocks should collide at their model element height.
    const BlockID oakSlab = BlockRegistry::findByName("oak_slab");
    if (oakSlab == RUNTIME_ID_NULL) {
        return fail("oak_slab should be registered for model collision physics");
    }
    const BlockStateId bottomSlab = BlockStateRegistry::getDefaultState(oakSlab);
    const BlockStateId topSlab = BlockStateRegistry::getState(
        oakSlab, std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::HALF, PropIndices::HALF_TOP}});

    const int slabY = surfaceY + 9;
    for (int x = -2; x <= 2; ++x) {
        for (int y = surfaceY + 1; y <= slabY + 4; ++y) {
            for (int z = 20; z <= 24; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }

    world.setBlockState(0, slabY, 21, bottomSlab);
    PhysicsBody bottomSlabBody;
    bottomSlabBody.position = glm::vec3(0.5f, static_cast<float>(slabY) + 4.0f, 21.5f);
    for (int i = 0; i < 600; ++i) {
        phys.updateBody(bottomSlabBody, idleIntent, kDt);
    }

    const float bottomSlabBodyY = static_cast<float>(slabY) + 0.5f + bottomSlabBody.halfExtents.y;
    if (!bottomSlabBody.isGrounded) {
        return fail("body should land on a bottom slab collision box");
    }
    if (std::abs(bottomSlabBody.position.y - bottomSlabBodyY) > 0.03f) {
        return fail("bottom slab collision should settle at half-block height");
    }

    world.setBlock(0, slabY, 21, RUNTIME_ID_NULL);
    world.setBlockState(0, slabY, 23, topSlab);
    PhysicsBody topSlabBody;
    topSlabBody.position = glm::vec3(0.5f, static_cast<float>(slabY) + 4.0f, 23.5f);
    for (int i = 0; i < 600; ++i) {
        phys.updateBody(topSlabBody, idleIntent, kDt);
    }

    const float topSlabBodyY = static_cast<float>(slabY) + 1.0f + topSlabBody.halfExtents.y;
    if (!topSlabBody.isGrounded) {
        return fail("body should land on a top slab collision box");
    }
    if (std::abs(topSlabBody.position.y - topSlabBodyY) > 0.03f) {
        return fail("top slab collision should settle at full-block height");
    }

    // Case 7: grounded movement should step onto half-height model blocks.
    const int stepLaneY = surfaceY + 13;
    for (int x = -2; x <= 14; ++x) {
        for (int y = surfaceY + 1; y <= stepLaneY + 4; ++y) {
            for (int z = 25; z <= 29; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = -1; x <= 13; ++x) {
        world.setBlock(x, stepLaneY, 26, BlockRegistry::requireIdByName("minecraft:stone"));
    }
    for (int x = 1; x <= 12; ++x) {
        world.setBlockState(x, stepLaneY + 1, 26, bottomSlab);
    }

    PhysicsBody slabStepper;
    slabStepper.position = glm::vec3(0.5f, static_cast<float>(stepLaneY) + 1.0f + slabStepper.halfExtents.y, 26.5f);
    slabStepper.isGrounded = true;

    MoveIntent stepForward{};
    stepForward.move = glm::vec2(1.0f, 0.0f);
    for (int i = 0; i < 120; ++i) {
        phys.updateBody(slabStepper, stepForward, kDt);
    }

    const float slabStepY = static_cast<float>(stepLaneY) + 1.5f + slabStepper.halfExtents.y;
    if (slabStepper.position.x <= 1.25f) {
        return fail("body should move onto a bottom slab instead of treating it as a wall");
    }
    if (std::abs(slabStepper.position.y - slabStepY) > 0.08f) {
        return fail("body should step up to bottom slab height during horizontal movement");
    }

    const BlockID oakStairs = BlockRegistry::findByName("oak_stairs");
    if (oakStairs == RUNTIME_ID_NULL) {
        return fail("oak_stairs should be registered for stair step physics");
    }
    const BlockStateId eastStairs = BlockStateRegistry::getDefaultState(oakStairs);
    for (int x = -2; x <= 14; ++x) {
        for (int y = surfaceY + 1; y <= stepLaneY + 4; ++y) {
            for (int z = 30; z <= 34; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = -1; x <= 13; ++x) {
        world.setBlock(x, stepLaneY, 31, BlockRegistry::requireIdByName("minecraft:stone"));
    }
    for (int x = 1; x <= 12; ++x) {
        world.setBlockState(x, stepLaneY + 1, 31, eastStairs);
    }

    PhysicsBody stairStepper;
    stairStepper.position = glm::vec3(0.5f, static_cast<float>(stepLaneY) + 1.0f + stairStepper.halfExtents.y, 31.5f);
    stairStepper.isGrounded = true;
    for (int i = 0; i < 120; ++i) {
        phys.updateBody(stairStepper, stepForward, kDt);
    }

    if (stairStepper.position.x <= 1.25f) {
        return fail("body should move onto stairs instead of treating them as a wall");
    }
    if (stairStepper.position.y <= static_cast<float>(stepLaneY) + 1.0f + stairStepper.halfExtents.y + 0.2f) {
        return fail("body should gain height while stepping through stairs");
    }

    // Case 8: pre-existing block overlap should allow movement that exits the collision volume.
    const int doorFloorY = surfaceY + 17;
    const int doorLowerY = doorFloorY + 1;
    const int doorZ = 37;
    for (int x = -2; x <= 2; ++x) {
        for (int y = surfaceY + 1; y <= doorLowerY + 3; ++y) {
            for (int z = doorZ - 2; z <= doorZ + 3; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = -2; x <= 2; ++x) {
        for (int z = doorZ - 2; z <= doorZ + 3; ++z) {
            world.setBlock(x, doorFloorY, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }

    const BlockStateId openDoorLower = BlockStateRegistry::getState(
        BlockRegistry::requireIdByName("minecraft:oak_door"),
        std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_EAST},
                                                   {PropIndices::HALF, PropIndices::HALF_LOWER},
                                                   {PropIndices::HINGE, PropIndices::HINGE_LEFT},
                                                   {PropIndices::OPEN, PropIndices::OPEN_TRUE},
                                                   {PropIndices::POWERED, PropIndices::POWERED_FALSE}});
    const BlockStateId openDoorUpper = BlockStateRegistry::getState(
        BlockRegistry::requireIdByName("minecraft:oak_door"),
        std::vector<std::pair<uint16_t, uint16_t>>{{PropIndices::FACING, PropIndices::FACING_EAST},
                                                   {PropIndices::HALF, PropIndices::HALF_UPPER},
                                                   {PropIndices::HINGE, PropIndices::HINGE_LEFT},
                                                   {PropIndices::OPEN, PropIndices::OPEN_TRUE},
                                                   {PropIndices::POWERED, PropIndices::POWERED_FALSE}});
    world.setBlockState(0, doorLowerY, doorZ, openDoorLower);
    world.setBlockState(0, doorLowerY + 1, doorZ, openDoorUpper);

    PhysicsBody doorEscaper;
    doorEscaper.position = glm::vec3(0.5f, static_cast<float>(doorLowerY) + doorEscaper.halfExtents.y, doorZ + 0.05f);
    doorEscaper.isGrounded = true;
    if (!bodyOverlapsWorld(world, doorEscaper)) {
        return fail("door escape test body should start inside the opened door collision");
    }

    MoveIntent moveOutOfDoor{};
    moveOutOfDoor.move = glm::vec2(0.0f, 1.0f);
    for (int i = 0; i < 80; ++i) {
        phys.updateBody(doorEscaper, moveOutOfDoor, kDt);
    }
    if (doorEscaper.position.z <= static_cast<float>(doorZ) + 0.49f || bodyOverlapsWorld(world, doorEscaper)) {
        return fail("body starting inside an opened door should be able to move out of the door collision");
    }

    PhysicsBody doorBlockedWalker;
    doorBlockedWalker.position =
        glm::vec3(0.5f, static_cast<float>(doorLowerY) + doorBlockedWalker.halfExtents.y, doorZ + 0.55f);
    doorBlockedWalker.isGrounded = true;
    if (bodyOverlapsWorld(world, doorBlockedWalker)) {
        return fail("door blocked-walker test body should start outside the opened door collision");
    }

    MoveIntent moveIntoDoor{};
    moveIntoDoor.move = glm::vec2(0.0f, -1.0f);
    for (int i = 0; i < 80; ++i) {
        phys.updateBody(doorBlockedWalker, moveIntoDoor, kDt);
    }
    if (doorBlockedWalker.position.z < static_cast<float>(doorZ) + 0.48f ||
        bodyOverlapsWorld(world, doorBlockedWalker)) {
        return fail("body starting outside an opened door should still be blocked from entering its collision");
    }

    // Case 9: fluid flow should impart a repeatable horizontal push.
    const int flowY = surfaceY + 8;
    for (int x = -2; x <= 4; ++x) {
        for (int y = surfaceY + 1; y <= flowY + 2; ++y) {
            for (int z = -1; z <= 1; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = -2; x <= 4; ++x) {
        for (int z = -1; z <= 1; ++z) {
            world.setBlock(x, flowY - 1, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }
    world.setBlockState(0, flowY, 0, FluidState::makeWater(0, false));
    world.setBlockState(1, flowY, 0, FluidState::makeWater(3, false));

    PhysicsBody floater;
    floater.position = glm::vec3(0.5f, static_cast<float>(flowY) + 1.2f, 0.5f);

    const float startX = floater.position.x;
    bool touchedWater = false;
    for (int i = 0; i < 120; ++i) {
        phys.updateBody(floater, idleIntent, kDt);
        touchedWater = touchedWater || floater.isInWater;
    }

    if (!touchedWater) {
        return fail("flow test body should remain in water long enough to sample fluid push");
    }
    if (floater.position.x <= startX + 0.03f) {
        return fail("water flow should push bodies in the direction of the fluid vector");
    }

    // Case 10: a passive body should enter the water and settle at neutral buoyancy.
    const int poolFloorY = surfaceY + 18;
    for (int x = 6; x <= 12; ++x) {
        for (int y = poolFloorY + 1; y <= poolFloorY + 10; ++y) {
            for (int z = 3; z <= 9; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
                world.setFluidState(x, y, z, NULL_BLOCK_STATE);
            }
        }
    }
    for (int x = 6; x <= 12; ++x) {
        for (int z = 3; z <= 9; ++z) {
            world.setBlock(x, poolFloorY, z, BlockRegistry::requireIdByName("minecraft:stone"));
            for (int y = poolFloorY + 1; y <= poolFloorY + 8; ++y) {
                world.setFluidState(x, y, z, FluidState::makeWater(0, false));
            }
        }
    }

    PhysicsBody submergedBody;
    const float poolSurfaceY = static_cast<float>(poolFloorY + 9);
    submergedBody.position = glm::vec3(9.5f, poolSurfaceY + 2.0f, 6.5f);
    for (int i = 0; i < 1200; ++i) {
        phys.updateBody(submergedBody, idleIntent, kDt);
    }

    if (!submergedBody.isInWater || !submergedBody.isFullySubmerged || submergedBody.isEyesInWater ||
        submergedBody.isGrounded || std::abs(submergedBody.velocity.y) > 0.03f) {
        return fail("neutral buoyancy should let an idle body enter and settle underwater");
    }

    const float surfaceRestY = submergedBody.position.y;
    MoveIntent diveIntent{};
    diveIntent.wantsCrouch = true;
    for (int i = 0; i < 60; ++i) {
        phys.updateBody(submergedBody, diveIntent, kDt);
    }
    if (submergedBody.position.y >= surfaceRestY - 0.5f || !submergedBody.isEyesInWater) {
        return fail("crouching in water should drive the body below the surface");
    }

    // Case 11: swimming against a one-block shore while jumping should climb out through vertical motion.
    const int shoreY = surfaceY + 18;
    for (int x = -4; x <= 24; ++x) {
        for (int y = surfaceY + 1; y <= shoreY + 4; ++y) {
            for (int z = -13; z <= -9; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
                world.setFluidState(x, y, z, NULL_BLOCK_STATE);
            }
        }
    }
    for (int x = -3; x <= 23; ++x) {
        for (int z = -12; z <= -10; ++z) {
            world.setBlock(x, shoreY - 1, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }
    for (int x = -3; x <= 1; ++x) {
        for (int z = -12; z <= -10; ++z) {
            world.setFluidState(x, shoreY, z, FluidState::makeWater(0, false));
        }
    }
    for (int x = 2; x <= 23; ++x) {
        for (int z = -12; z <= -10; ++z) {
            world.setBlock(x, shoreY, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }

    PhysicsBody swimmer;
    swimmer.position = glm::vec3(1.35f, static_cast<float>(shoreY) + swimmer.halfExtents.y, -11.5f);

    MoveIntent swimToShore{};
    swimToShore.move = glm::vec2(1.0f, 0.0f);
    swimToShore.wantsJump = true;
    bool reachedShore = false;
    const float shoreStandingY = static_cast<float>(shoreY) + 1.0f + swimmer.halfExtents.y;
    for (int i = 0; i < 180; ++i) {
        phys.updateBody(swimmer, swimToShore, kDt);
        if (!swimmer.isInWater && swimmer.position.x > 2.25f && swimmer.position.y >= shoreStandingY - 0.08f) {
            reachedShore = true;
            break;
        }
    }

    if (!reachedShore) {
        return fail("swimming jump against a shore ledge should climb out of water");
    }

    for (int i = 0; i < 120; ++i) {
        phys.updateBody(swimmer, idleIntent, kDt);
    }
    if (swimmer.isInWater || !swimmer.isGrounded || std::abs(swimmer.position.y - shoreStandingY) > 0.05f) {
        return fail("swimmer should settle on the shore after climbing out of water");
    }

    // Case 12: low-friction ice should preserve horizontal velocity after input is released.
    const int iceLaneY = surfaceY + 21;
    for (int x = -2; x <= 80; ++x) {
        for (int y = surfaceY + 1; y <= iceLaneY + 3; ++y) {
            for (int z = -9; z <= -7; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = -1; x <= 78; ++x) {
        world.setBlock(x, iceLaneY, -8, BlockRegistry::requireIdByName("minecraft:ice"));
    }

    PhysicsBody iceSlider;
    iceSlider.position = glm::vec3(0.5f, static_cast<float>(iceLaneY) + 1.0f + iceSlider.halfExtents.y, -7.5f);
    iceSlider.isGrounded = true;

    MoveIntent slideForward{};
    slideForward.move = glm::vec2(1.0f, 0.0f);
    for (int i = 0; i < 60; ++i) {
        phys.updateBody(iceSlider, slideForward, kDt);
    }

    const float releaseX = iceSlider.position.x;
    for (int i = 0; i < 60; ++i) {
        phys.updateBody(iceSlider, idleIntent, kDt);
    }

    if (iceSlider.position.x <= releaseX + 1.0f) {
        return fail("ice surface should keep the body sliding after input release");
    }
    if (iceSlider.velocity.x <= 1.0f) {
        return fail("ice surface should preserve significant horizontal velocity");
    }

    // Case 12: soul sand should reduce data-driven movement speed through surface properties.
    const int soulLaneY = surfaceY + 25;
    for (int x = -2; x <= 80; ++x) {
        for (int y = surfaceY + 1; y <= soulLaneY + 3; ++y) {
            for (int z = -6; z <= -2; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = -1; x <= 78; ++x) {
        world.setBlock(x, soulLaneY, -5, BlockRegistry::requireIdByName("minecraft:stone"));
        world.setBlock(x, soulLaneY, -3, BlockRegistry::requireIdByName("minecraft:soul_sand"));
    }

    PhysicsBody stoneWalker;
    stoneWalker.position = glm::vec3(0.5f, static_cast<float>(soulLaneY) + 1.0f + stoneWalker.halfExtents.y, -4.5f);
    stoneWalker.isGrounded = true;

    PhysicsBody soulWalker;
    soulWalker.position = glm::vec3(0.5f, static_cast<float>(soulLaneY) + 1.0f + soulWalker.halfExtents.y, -2.5f);
    soulWalker.isGrounded = true;

    MoveIntent walkForward{};
    walkForward.move = glm::vec2(1.0f, 0.0f);
    for (int i = 0; i < 180; ++i) {
        phys.updateBody(stoneWalker, walkForward, kDt);
        phys.updateBody(soulWalker, walkForward, kDt);
    }

    const float stoneDistance = stoneWalker.position.x - 0.5f;
    const float soulDistance = soulWalker.position.x - 0.5f;
    if (soulDistance >= stoneDistance * 0.55f) {
        return fail("soul sand surface speed factor should substantially reduce movement distance");
    }
    if (soulWalker.velocity.x >= stoneWalker.velocity.x * 0.55f) {
        return fail("soul sand surface speed factor should reduce steady horizontal velocity");
    }

    // Case 13: friction braking should slow a diagonal slider without bending its heading.
    const int brakeLaneY = surfaceY + 28;
    for (int x = -2; x <= 30; ++x) {
        for (int y = surfaceY + 1; y <= brakeLaneY + 3; ++y) {
            for (int z = 3; z <= 5; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = 0; x <= 28; ++x) {
        world.setBlock(x, brakeLaneY, 4, BlockRegistry::requireIdByName("minecraft:stone"));
    }

    PhysicsBody diagonalSlider;
    diagonalSlider.position =
        glm::vec3(0.5f, static_cast<float>(brakeLaneY) + 1.0f + diagonalSlider.halfExtents.y, 4.5f);
    diagonalSlider.isGrounded = true;

    MoveIntent diagonalRun{};
    diagonalRun.move = glm::vec2(0.6f, 0.8f);
    for (int i = 0; i < 120; ++i) {
        phys.updateBody(diagonalSlider, diagonalRun, kDt);
    }

    const float headingAtRelease = std::atan2(diagonalSlider.velocity.z, diagonalSlider.velocity.x);
    bool headingBent = false;
    for (int i = 0; i < 240; ++i) {
        phys.updateBody(diagonalSlider, idleIntent, kDt);
        if (std::hypot(diagonalSlider.velocity.x, diagonalSlider.velocity.z) < 0.05f) {
            break;
        }
        const float heading = std::atan2(diagonalSlider.velocity.z, diagonalSlider.velocity.x);
        if (std::abs(heading - headingAtRelease) > 0.01f) {
            headingBent = true;
            break;
        }
    }

    if (headingBent) {
        return fail("friction braking should decelerate without changing the travel direction");
    }

    // Ensure chunks covering all additional test platforms are loaded so setBlock does not skip unloaded chunks.
    world.setRenderDistance(5);
    for (int i = 0; i < 12; ++i) {
        world.update(glm::vec3(32.0f, 0.0f, 40.0f));
    }

    // Case 14: crisp ground braking on normal blocks should stop walk speed quickly within ~0.3 blocks.
    const int brakeTestY = surfaceY + 32;
    for (int x = -2; x <= 40; ++x) {
        for (int y = surfaceY + 1; y <= brakeTestY + 8; ++y) {
            for (int z = 40; z <= 44; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = -1; x <= 38; ++x) {
        for (int z = 40; z <= 44; ++z) {
            world.setBlock(x, brakeTestY, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }

    PhysicsBody brakeWalker;
    const float brakeFloorY = static_cast<float>(brakeTestY) + 1.0f + brakeWalker.halfExtents.y;
    brakeWalker.position = glm::vec3(0.5f, brakeFloorY, 42.5f);
    brakeWalker.isGrounded = true;
    for (int i = 0; i < 60; ++i) {
        phys.updateBody(brakeWalker, walkForward, kDt);
    }
    if (std::abs(brakeWalker.velocity.x - phys.tuning.moveSpeed) > 0.05f) {
        return fail("walk runner should reach steady walk speed before braking test");
    }

    const float brakeStartX = brakeWalker.position.x;
    int stopTicks = 0;
    for (int i = 0; i < 60; ++i) {
        phys.updateBody(brakeWalker, idleIntent, kDt);
        ++stopTicks;
        if (std::hypot(brakeWalker.velocity.x, brakeWalker.velocity.z) < 0.05f) {
            break;
        }
    }
    const float brakeSeconds = static_cast<float>(stopTicks) * kDt;
    const float brakeSlide = brakeWalker.position.x - brakeStartX;
    if (brakeSeconds < 0.09f || brakeSeconds > 0.20f) {
        return fail("ground braking from walk speed should take roughly 0.13s");
    }
    if (brakeSlide < 0.15f || brakeSlide > 0.40f) {
        return fail("ground braking from walk speed should slide roughly 0.25-0.35 blocks");
    }

    // Wall clamp should leave the runner flush against the wall face with negligible air gap.
    for (int z = 41; z <= 43; ++z) {
        world.setBlock(25, brakeTestY + 1, z, BlockRegistry::requireIdByName("minecraft:stone"));
        world.setBlock(25, brakeTestY + 2, z, BlockRegistry::requireIdByName("minecraft:stone"));
    }
    PhysicsBody wallFlushBody;
    wallFlushBody.position = glm::vec3(23.5f, brakeFloorY, 42.5f);
    wallFlushBody.isGrounded = true;
    for (int i = 0; i < 120; ++i) {
        phys.updateBody(wallFlushBody, runRight, kDt);
    }
    const float wallGap = 25.0f - (wallFlushBody.position.x + wallFlushBody.halfExtents.x);
    if (wallGap < 0.0f || wallGap > 0.001f) {
        std::cerr << "wallFlush pos=" << wallFlushBody.position.x << "," << wallFlushBody.position.y
                  << " brakeFloorY=" << brakeFloorY << " brakeTestY=" << brakeTestY
                  << " blockAt25=" << world.getBlockState(25, brakeTestY + 1, 42).registryIndex()
                  << " floorAt25=" << world.getBlockState(25, brakeTestY, 42).registryIndex() << '\n';
        return fail("runner should stop flush against wall face with negligible gap");
    }

    // Case 15: free fall should land flush on the ground with zero hover gap.
    PhysicsBody flushDrop;
    flushDrop.position = glm::vec3(5.5f, brakeFloorY + 5.0f, 42.5f);
    flushDrop.velocity.y = -25.0f;
    for (int i = 0; i < 300; ++i) {
        phys.updateBody(flushDrop, idleIntent, kDt);
    }
    const float flushExpectedY = brakeFloorY;
    if (!flushDrop.isGrounded || bodyOverlapsWorld(world, flushDrop)) {
        return fail("fast drop body should land grounded without block overlap");
    }
    if (flushDrop.position.y - flushExpectedY < 0.0f || flushDrop.position.y - flushExpectedY > 0.001f) {
        return fail("landed body should rest flush on ground top with no hover gap");
    }

    // Upward head collision should clamp flush to ceiling bottom without tunneling or hover gap.
    const int ceilingY = brakeTestY + 4;
    for (int x = 31; x <= 34; ++x) {
        for (int z = 41; z <= 43; ++z) {
            world.setBlock(x, ceilingY, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }
    const float ceilingBottomY = static_cast<float>(ceilingY);
    PhysicsBody ceilingHitBody;
    ceilingHitBody.position = glm::vec3(32.5f, ceilingBottomY - ceilingHitBody.halfExtents.y - 0.1f, 42.5f);
    ceilingHitBody.velocity.y = 20.0f;
    phys.updateBody(ceilingHitBody, idleIntent, kDt);
    const float headGap = ceilingBottomY - (ceilingHitBody.position.y + ceilingHitBody.halfExtents.y);
    if (headGap < 0.0f || headGap > 0.001f || bodyOverlapsWorld(world, ceilingHitBody)) {
        return fail("fast upward head collision should clamp flush against ceiling bottom face");
    }

    // Case 16: jump curve should clear 1.25 blocks with crisp hang time below 0.72s.
    PhysicsBody jumper;
    const float jumpRestY = brakeFloorY;
    jumper.position = glm::vec3(10.5f, jumpRestY, 42.5f);
    jumper.isGrounded = true;
    for (int i = 0; i < 5; ++i) {
        phys.updateBody(jumper, idleIntent, kDt);
    }
    const float jumpBaseY = jumper.position.y;

    float peakJumpY = jumpBaseY;
    int airTicks = 0;
    for (int i = 0; i < 120; ++i) {
        MoveIntent jumpIntent{};
        jumpIntent.wantsJump = (i == 0); // Single fresh tap; release immediately so hold-to-bounce cannot retrigger.
        phys.updateBody(jumper, jumpIntent, kDt);
        peakJumpY = std::max(peakJumpY, jumper.position.y);
        if (!jumper.isGrounded) {
            ++airTicks;
        } else if (i > 1) {
            break;
        }
    }
    const float jumpHeight = peakJumpY - jumpBaseY;
    const float hangTime = static_cast<float>(airTicks) * kDt;
    if (jumpHeight < 1.25f || jumpHeight > 1.65f) {
        return fail("discrete Euler jump height should clear at least 1.25 blocks");
    }
    if (hangTime < 0.5f || hangTime > 0.72f) {
        return fail("jump hang time should be crisp and under 0.72s");
    }

    // Case 17: coyote time allows a jump shortly after walking off a ledge but not after expiry or double jump.
    const int ledgeY = surfaceY + 40;
    for (int x = -2; x <= 16; ++x) {
        for (int y = surfaceY + 1; y <= ledgeY + 4; ++y) {
            for (int z = 45; z <= 48; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int z = 46; z <= 47; ++z) {
        world.setBlock(0, ledgeY, z, BlockRegistry::requireIdByName("minecraft:stone"));
        world.setBlock(1, ledgeY, z, BlockRegistry::requireIdByName("minecraft:stone"));
    }

    auto makeLedgeWalker = [&]() {
        PhysicsBody body;
        body.position = glm::vec3(0.5f, static_cast<float>(ledgeY) + 1.0f + body.halfExtents.y, 46.5f);
        body.isGrounded = true;
        return body;
    };
    MoveIntent walkRight{};
    walkRight.move = glm::vec2(1.0f, 0.0f);

    PhysicsBody coyoteBody = makeLedgeWalker();
    int guardTicks = 0;
    while (coyoteBody.isGrounded && guardTicks < 120) {
        phys.updateBody(coyoteBody, walkRight, kDt);
        ++guardTicks;
    }
    if (coyoteBody.isGrounded) {
        return fail("ledge walker should walk off platform into air");
    }
    for (int i = 0; i < 2; ++i) {
        phys.updateBody(coyoteBody, idleIntent, kDt);
    }
    MoveIntent coyoteJump{};
    coyoteJump.wantsJump = true;
    phys.updateBody(coyoteBody, coyoteJump, kDt);
    if (coyoteBody.velocity.y < 6.0f || coyoteBody.coyoteTimeRemaining > 0.0f) {
        return fail("jump within coyote window after leaving ledge should fire and consume coyote time");
    }

    // Re-pressing jump immediately after coyote jump in midair must not double jump.
    phys.updateBody(coyoteBody, idleIntent, kDt);
    const float velBeforeRepress = coyoteBody.velocity.y;
    phys.updateBody(coyoteBody, coyoteJump, kDt);
    if (coyoteBody.velocity.y >= velBeforeRepress || coyoteBody.velocity.y >= phys.tuning.jumpSpeed) {
        return fail("midair fresh jump press after coyote jump must not cause double jump");
    }

    PhysicsBody lateCoyoteBody = makeLedgeWalker();
    guardTicks = 0;
    while (lateCoyoteBody.isGrounded && guardTicks < 120) {
        phys.updateBody(lateCoyoteBody, walkRight, kDt);
        ++guardTicks;
    }
    for (int i = 0; i < 8; ++i) {
        phys.updateBody(lateCoyoteBody, idleIntent, kDt);
    }
    phys.updateBody(lateCoyoteBody, coyoteJump, kDt);
    if (lateCoyoteBody.velocity.y > 0.0f) {
        return fail("jump after coyote window expiry should not launch body upward");
    }

    // Case 18: jump buffering fires a jump on touchdown even after jump key is released, and expires otherwise.
    const int bufferFloorY = surfaceY + 50;
    for (int x = 18; x <= 24; ++x) {
        for (int y = surfaceY + 1; y <= bufferFloorY + 6; ++y) {
            for (int z = 45; z <= 49; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    for (int x = 19; x <= 23; ++x) {
        for (int z = 45; z <= 49; ++z) {
            world.setBlock(x, bufferFloorY, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }
    PhysicsBody dropTemplate;
    const float bufferRestY = static_cast<float>(bufferFloorY) + 1.0f + dropTemplate.halfExtents.y;
    dropTemplate.position = glm::vec3(21.5f, bufferRestY + 4.0f, 47.5f);

    PhysicsBody controlDrop = dropTemplate;
    int landingTick = -1;
    for (int i = 0; i < 120; ++i) {
        phys.updateBody(controlDrop, idleIntent, kDt);
        if (controlDrop.isGrounded) {
            landingTick = i;
            break;
        }
    }
    if (landingTick < 26 || landingTick > 38) {
        return fail("control drop should land on expected tick window for jump buffer test");
    }

    PhysicsBody bufferedDrop = dropTemplate;
    float bufferedPeakY = bufferRestY;
    bool bufferJumpedAfterLanding = false;
    for (int i = 0; i < landingTick + 60; ++i) {
        MoveIntent bufferedIntent{};
        bufferedIntent.wantsJump = (i >= landingTick - 4 && i <= landingTick - 2);
        phys.updateBody(bufferedDrop, bufferedIntent, kDt);
        if (i >= landingTick && bufferedDrop.velocity.y > 6.0f) {
            bufferJumpedAfterLanding = true;
        }
        if (i > landingTick) {
            bufferedPeakY = std::max(bufferedPeakY, bufferedDrop.position.y);
        }
    }
    if (!bufferJumpedAfterLanding || bufferedPeakY - bufferRestY < 0.8f) {
        return fail("jump pressed shortly before landing and released should trigger buffered jump on touchdown");
    }

    PhysicsBody expiredBufferDrop = dropTemplate;
    bool expiredBufferJumped = false;
    for (int i = 0; i < landingTick + 10; ++i) {
        MoveIntent earlyIntent{};
        earlyIntent.wantsJump = (i >= landingTick - 25 && i <= landingTick - 22);
        phys.updateBody(expiredBufferDrop, earlyIntent, kDt);
        if (i >= landingTick && expiredBufferDrop.velocity.y > 1.0f) {
            expiredBufferJumped = true;
        }
    }
    if (expiredBufferJumped || !expiredBufferDrop.isGrounded) {
        return fail("jump buffered too far before landing should expire before touchdown");
    }

    // Case 19: standing in shallow water (waterFillRatio between 0.2 and 0.4) should still allow a normal jump.
    const int shallowFloorY = surfaceY + 58;
    for (int x = 30; x <= 38; ++x) {
        for (int y = surfaceY + 1; y <= shallowFloorY + 6; ++y) {
            for (int z = 40; z <= 48; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
                world.setFluidState(x, y, z, NULL_BLOCK_STATE);
            }
        }
    }
    for (int x = 31; x <= 37; ++x) {
        for (int z = 41; z <= 47; ++z) {
            world.setBlock(x, shallowFloorY, z, BlockRegistry::requireIdByName("minecraft:stone"));
        }
    }
    BlockStateId shallowWaterState = FluidState::makeWater(0, false);
    float bestHeightDiff = 1.0f;
    for (uint8_t level = 1; level <= 8; ++level) {
        const BlockStateId candidate = FluidState::makeWater(level, false);
        const float diff = std::abs(FluidState::surfaceHeight(candidate) - 0.5f);
        if (diff < bestHeightDiff) {
            bestHeightDiff = diff;
            shallowWaterState = candidate;
        }
    }
    for (int x = 31; x <= 37; ++x) {
        for (int z = 41; z <= 47; ++z) {
            world.setFluidState(x, shallowFloorY + 1, z, shallowWaterState);
        }
    }

    PhysicsBody shallowBody;
    shallowBody.position = glm::vec3(34.5f, static_cast<float>(shallowFloorY) + 1.0f + shallowBody.halfExtents.y, 44.5f);
    shallowBody.isGrounded = true;
    for (int i = 0; i < 10; ++i) {
        phys.updateBody(shallowBody, idleIntent, kDt);
    }
    if (!shallowBody.isGrounded || !shallowBody.isInWater) {
        return fail("shallow-water test body should stand grounded and wet with fill ratio in (0.2, 0.4)");
    }
    const float shallowRestY = shallowBody.position.y;
    MoveIntent shallowJump{};
    shallowJump.wantsJump = true;
    phys.updateBody(shallowBody, shallowJump, kDt);
    if (shallowBody.velocity.y < 6.0f) {
        return fail("shallow-water grounded body should launch with normal jump speed instead of swimming only");
    }
    float shallowPeakY = shallowBody.position.y;
    for (int i = 0; i < 20; ++i) {
        phys.updateBody(shallowBody, idleIntent, kDt);
        shallowPeakY = std::max(shallowPeakY, shallowBody.position.y);
    }
    if (shallowPeakY - shallowRestY < 0.8f) {
        return fail("shallow-water jump should lift body substantially above pool floor");
    }

    // Case 20: ECS character crouch collider shrinking, ceiling-blocked uncrouch, and step-up smoothing.
    const int tunnelFloorY = surfaceY + 66;
    for (int x = 45; x <= 56; ++x) {
        for (int y = surfaceY + 1; y <= tunnelFloorY + 6; ++y) {
            for (int z = 40; z <= 44; ++z) {
                world.setBlock(x, y, z, RUNTIME_ID_NULL);
            }
        }
    }
    // Top slab occupies [blockY + 0.5, blockY + 1.0], giving a 1.5m opening above the stone floor top.
    for (int x = 46; x <= 55; ++x) {
        for (int z = 41; z <= 43; ++z) {
            world.setBlock(x, tunnelFloorY, z, BlockRegistry::requireIdByName("minecraft:stone"));
            world.setBlockState(x, tunnelFloorY + 2, z, topSlab);
        }
    }

    {
        ecs::GameplayRegistry registry;
        auto& runtime = registry.ctxSet<ecs::GameplayRuntimeContext>();
        runtime.modeRules = &CreativeModeRules::instance();
        runtime.gameplayMode = GameplayMode::Creative;

        physics::PhysicsSystem charPhysics(&world);
        ecs::GameplayServices services;
        services.physicsSystem = &charPhysics;
        ecs::CharacterPhysicsSystem characterSystem;

        // Open-area crouch shrink should lower halfExtents.y to 0.74 while keeping feet planted.
        const entt::entity shrinkEntity = registry.create();
        registry.emplace<ecs::MoveIntentComponent>(shrinkEntity);
        auto& shrinkTransform = registry.emplace<ecs::TransformComponent>(shrinkEntity);
        auto& shrinkBodyComp = registry.emplace<ecs::PhysicsBodyComponent>(shrinkEntity);
        const auto& shrinkController = registry.emplace<ecs::CharacterControllerComponent>(shrinkEntity);
        const float tunnelFloorTop = static_cast<float>(tunnelFloorY) + 1.0f;
        shrinkTransform.position = glm::vec3(50.5f, tunnelFloorTop, 42.5f);
        shrinkTransform.eyeHeight = 1.62f;
        shrinkBodyComp.body.position = shrinkTransform.position;
        shrinkBodyComp.body.colliderOffset = glm::vec3(0.0f, 0.9f, 0.0f);
        shrinkBodyComp.body.isGrounded = true;

        ecs::SystemContext shrinkCtx{registry, services, kDt, 0};
        for (int i = 0; i < 5; ++i) {
            characterSystem.update(shrinkCtx);
        }
        registry.get<ecs::MoveIntentComponent>(shrinkEntity).wantsCrouch = true;
        for (int i = 0; i < 20; ++i) {
            characterSystem.update(shrinkCtx);
        }
        if (std::abs(shrinkBodyComp.body.halfExtents.y - shrinkController.crouchHalfHeight) > 0.0001f) {
            return fail("crouching character should shrink collider halfExtents.y to crouchHalfHeight");
        }
        const float crouchedEye = shrinkTransform.eyeHeight;
        if (std::abs(crouchedEye - 1.27f) > 0.05f) {
            return fail("crouching character eye height should approach crouchEyeHeight 1.27m");
        }

        // Move character into tunnel with a 1.4m crouched collider (controller override gives margin below 1.5m ceiling)
        // and verify releasing crouch cannot expand to the 1.8m standing height while blocked.
        auto& tunnelController = registry.get<ecs::CharacterControllerComponent>(shrinkEntity);
        tunnelController.crouchHalfHeight = 0.7f;
        shrinkTransform.position = glm::vec3(47.5f, tunnelFloorTop + 0.001f, 42.5f);
        shrinkBodyComp.body.position = shrinkTransform.position;
        shrinkBodyComp.body.halfExtents.y = 0.7f;
        shrinkBodyComp.body.colliderOffset = glm::vec3(0.0f, 0.7f, 0.0f);
        shrinkBodyComp.body.velocity = glm::vec3(0.0f);
        shrinkBodyComp.body.isGrounded = true;
        registry.get<ecs::MoveIntentComponent>(shrinkEntity).wantsCrouch = true;
        for (int i = 0; i < 20; ++i) {
            characterSystem.update(shrinkCtx);
        }
        if (bodyOverlapsWorld(world, shrinkBodyComp.body)) {
            return fail("crouched character should fit without overlap inside low tunnel");
        }
        registry.get<ecs::MoveIntentComponent>(shrinkEntity).wantsCrouch = false;
        for (int i = 0; i < 30; ++i) {
            characterSystem.update(shrinkCtx);
        }
        if (std::abs(shrinkBodyComp.body.halfExtents.y - 0.7f) > 0.0001f) {
            return fail("character under low ceiling should stay crouched when uncrouch headroom is blocked");
        }
        if (shrinkTransform.eyeHeight > 1.35f) {
            return fail("camera eye height should stay crouched while collider is blocked from standing");
        }

        // Remove tunnel ceiling above character -> standing height and eye height should recover smoothly.
        for (int x = 45; x <= 51; ++x) {
            for (int z = 40; z <= 44; ++z) {
                world.setBlock(x, tunnelFloorY + 2, z, RUNTIME_ID_NULL);
            }
        }
        for (int i = 0; i < 60; ++i) {
            characterSystem.update(shrinkCtx);
        }
        if (std::abs(shrinkBodyComp.body.halfExtents.y - 0.9f) > 0.0001f) {
            return fail("character should stand back up to standHalfHeight once ceiling headroom clears");
        }
        if (std::abs(shrinkTransform.eyeHeight - 1.62f) > 0.02f) {
            return fail("eye height should return to standEyeHeight after standing up");
        }

        // Step-up lift reporting on PhysicsBody and smooth eye transition in ECS.
        const int stepSmoothY = tunnelFloorY + 8;
        for (int x = 60; x <= 78; ++x) {
            for (int y = surfaceY + 1; y <= stepSmoothY + 4; ++y) {
                for (int z = 40; z <= 44; ++z) {
                    world.setBlock(x, y, z, RUNTIME_ID_NULL);
                }
            }
        }
        for (int x = 61; x <= 77; ++x) {
            world.setBlock(x, stepSmoothY, 42, BlockRegistry::requireIdByName("minecraft:stone"));
            if (x >= 66) {
                world.setBlockState(x, stepSmoothY + 1, 42, bottomSlab);
            }
        }
        ecs::GameplayRegistry stepRegistry;
        auto& stepRuntime = stepRegistry.ctxSet<ecs::GameplayRuntimeContext>();
        stepRuntime.modeRules = &CreativeModeRules::instance();
        stepRuntime.gameplayMode = GameplayMode::Creative;
        ecs::GameplayServices stepServices;
        stepServices.physicsSystem = &charPhysics;
        ecs::SystemContext stepCtx{stepRegistry, stepServices, kDt, 0};

        const entt::entity stepEntity = stepRegistry.create();
        auto& stepMove = stepRegistry.emplace<ecs::MoveIntentComponent>(stepEntity);
        auto& stepTransform = stepRegistry.emplace<ecs::TransformComponent>(stepEntity);
        auto& stepBody = stepRegistry.emplace<ecs::PhysicsBodyComponent>(stepEntity);
        stepRegistry.emplace<ecs::CharacterControllerComponent>(stepEntity);
        const float stepFloorTop = static_cast<float>(stepSmoothY) + 1.0f;
        stepTransform.position = glm::vec3(64.5f, stepFloorTop, 42.5f);
        stepTransform.eyeHeight = 1.62f;
        stepBody.body.position = stepTransform.position;
        stepBody.body.colliderOffset = glm::vec3(0.0f, 0.9f, 0.0f);
        stepBody.body.isGrounded = true;

        stepMove.move = glm::vec2(1.0f, 0.0f);
        bool observedStepLift = false;
        float maxSingleTickCameraRise = 0.0f;
        for (int i = 0; i < 90; ++i) {
            const float prevCameraY = stepTransform.position.y + stepTransform.eyeHeight;
            characterSystem.update(stepCtx);
            const float cameraY = stepTransform.position.y + stepTransform.eyeHeight;
            maxSingleTickCameraRise = std::max(maxSingleTickCameraRise, cameraY - prevCameraY);
            if (stepBody.body.lastStepUpLift > 0.0f) {
                observedStepLift = true;
            }
        }
        if (!observedStepLift) {
            return fail("stepping onto bottom slab should report lastStepUpLift on PhysicsBody");
        }
        if (maxSingleTickCameraRise > 0.35f) {
            return fail("step-up camera smoothing should prevent instantaneous 0.5-block camera snap");
        }
        if (stepBody.body.position.x <= 67.0f || std::abs(stepTransform.eyeHeight - 1.62f) > 0.01f) {
            return fail("after climbing step player should move forward and settle stepEyeOffset back to zero");
        }

        // Creative flight horizontal speed and auto-exit on touchdown.
        const entt::entity flyEntity = registry.create();
        auto& flyMove = registry.emplace<ecs::MoveIntentComponent>(flyEntity);
        auto& flyTransform = registry.emplace<ecs::TransformComponent>(flyEntity);
        auto& flyBody = registry.emplace<ecs::PhysicsBodyComponent>(flyEntity);
        registry.emplace<ecs::CharacterControllerComponent>(flyEntity);
        auto& flyState = registry.emplace<ecs::FlightStateComponent>(flyEntity);
        flyTransform.position = glm::vec3(5.5f, static_cast<float>(tunnelFloorY) + 30.0f, 42.5f);
        flyBody.body.position = flyTransform.position;
        flyBody.body.colliderOffset = glm::vec3(0.0f, 0.9f, 0.0f);

        flyMove.toggleFlightMode = true;
        characterSystem.update(shrinkCtx);
        if (!flyState.isFlying) {
            return fail("creative toggle should enable flight for speed test");
        }
        flyMove = {};
        flyMove.move = glm::vec2(1.0f, 0.0f);
        for (int i = 0; i < 90; ++i) {
            characterSystem.update(shrinkCtx);
        }
        if (std::abs(flyBody.body.velocity.x - charPhysics.tuning.flyingSpeed) > 0.1f) {
            return fail("horizontal creative flight speed should reach flyingSpeed (10.5 m/s)");
        }
        flyMove.wantsSprint = true;
        for (int i = 0; i < 30; ++i) {
            characterSystem.update(shrinkCtx);
        }
        const float expectedSprintFly = charPhysics.tuning.flyingSpeed * charPhysics.tuning.sprintMultiplier;
        if (std::abs(flyBody.body.velocity.x - expectedSprintFly) > 0.1f) {
            return fail("sprint creative flight speed should reach flyingSpeed * sprintMultiplier");
        }

        // Descend onto solid ground -> flight auto-exits without double-tapping Space.
        flyTransform.position = glm::vec3(50.5f, tunnelFloorTop + 5.0f, 42.5f);
        flyBody.body.position = flyTransform.position;
        flyBody.body.velocity = glm::vec3(0.0f);
        flyBody.body.isGrounded = false;
        flyMove = {};
        flyMove.wantsCrouch = true;
        int flyDescentTicks = 0;
        while (flyState.isFlying && flyDescentTicks < 240) {
            characterSystem.update(shrinkCtx);
            ++flyDescentTicks;
        }
        if (flyState.isFlying) {
            return fail("descending onto ground while flying should automatically disable flight");
        }
        flyMove = {};
        for (int i = 0; i < 10; ++i) {
            characterSystem.update(shrinkCtx);
        }
        if (!flyBody.body.isGrounded || flyState.isFlying) {
            return fail("player after flight touchdown auto-exit should remain grounded and not flying");
        }

        // Toggle flight on directly from ground -> immediate lift prevents same/next-tick touchdown auto-exit.
        shrinkTransform.position = glm::vec3(50.5f, tunnelFloorTop, 42.5f);
        shrinkBodyComp.body.position = shrinkTransform.position;
        shrinkBodyComp.body.velocity = glm::vec3(0.0f);
        shrinkBodyComp.body.isGrounded = true;
        shrinkBodyComp.body.halfExtents.y = 0.9f;
        shrinkBodyComp.body.colliderOffset = glm::vec3(0.0f, 0.9f, 0.0f);
        auto& shrinkFly = registry.emplace<ecs::FlightStateComponent>(shrinkEntity);
        auto& shrinkMove = registry.get<ecs::MoveIntentComponent>(shrinkEntity);
        shrinkMove = {};
        shrinkMove.toggleFlightMode = true;
        characterSystem.update(shrinkCtx);
        if (!shrinkFly.isFlying || shrinkBodyComp.body.velocity.y <= 0.0f) {
            return fail("enabling flight from ground should give upward liftoff velocity");
        }
        shrinkMove = {};
        for (int i = 0; i < 30; ++i) {
            characterSystem.update(shrinkCtx);
        }
        if (!shrinkFly.isFlying) {
            return fail("flight started from ground should stay airborne instead of immediately auto-exiting");
        }
    }

    std::cout << "[physics_mvp_test] PASS\n";
    return EXIT_SUCCESS;
}
