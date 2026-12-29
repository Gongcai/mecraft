#include "PhysicsSystem.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "PhysicsInfo.h"
#include "../world/IWorldView.h"
#include "../world/block/Block.h"
#include "../world/block/BlockCollision.h"
#include "../world/block/BlockStateRegistry.h"
#include "../world/fluid/FluidFlow.h"
#include "../world/fluid/FluidState.h"
#include "../world/World.h"

namespace {

constexpr float kContactEpsilon = 0.0005f;
constexpr float kSweepFlushEpsilon = 0.0001f;
constexpr float kSweepFaceTolerance = 0.0005f;
constexpr float kAxisStepLength = 0.45f;
constexpr float kStepLiftEpsilon = 0.001f;
constexpr float kPenetrationScoreEpsilon = 0.000001f;
constexpr float kShallowWaterGroundedJumpMaxFill = 0.4f;
constexpr float kAirborneSwimMinWaterFill = 0.15f;

struct AABB {
    glm::vec3 min{};
    glm::vec3 max{};
};

struct SurfacePhysics {
    float friction = 1.0f;
    float speedFactor = 1.0f;
    float damping = 0.0f;
};

AABB makeBodyAABBAt(const PhysicsBody& body, const glm::vec3& position) {
    const glm::vec3 center = position + body.colliderOffset;
    return AABB{center - body.halfExtents, center + body.halfExtents};
}

bool isWaterBlock(const IWorldView& world, const int x, const int y, const int z) {
    // Check fluid layer first (waterlogged blocks), then block layer (pure water)
    const BlockStateId fluidState = world.getFluidState(x, y, z);
    return FluidState::isWater(fluidState);
}

float waterTopY(const IWorldView& world, const int x, const int y, const int z) {
    const BlockStateId fluidState = world.getFluidState(x, y, z);
    if (!FluidState::isWater(fluidState)) {
        return static_cast<float>(y);
    }
    return static_cast<float>(y) + FluidState::surfaceHeight(fluidState);
}

float overlapLen(float aMin, float aMax, float bMin, float bMax);

float queryWaterFillRatio(const PhysicsBody& body, const IWorldView& world) {
    const AABB box = makeBodyAABBAt(body, body.position);
    const int minX = static_cast<int>(std::floor(box.min.x));
    const int maxX = static_cast<int>(std::floor(box.max.x - kContactEpsilon));
    const int minY = static_cast<int>(std::floor(box.min.y));
    const int maxY = static_cast<int>(std::floor(box.max.y - kContactEpsilon));
    const int minZ = static_cast<int>(std::floor(box.min.z));
    const int maxZ = static_cast<int>(std::floor(box.max.z - kContactEpsilon));

    const float totalVolume = (box.max.x - box.min.x) * (box.max.y - box.min.y) * (box.max.z - box.min.z);
    if (totalVolume <= 0.0f) {
        return 0.0f;
    }

    float waterVolume = 0.0f;
    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                if (!isWaterBlock(world, x, y, z)) {
                    continue;
                }
                const float ox = overlapLen(box.min.x, box.max.x, static_cast<float>(x), static_cast<float>(x + 1));
                const float oy = overlapLen(box.min.y, box.max.y, static_cast<float>(y), waterTopY(world, x, y, z));
                const float oz = overlapLen(box.min.z, box.max.z, static_cast<float>(z), static_cast<float>(z + 1));
                waterVolume += ox * oy * oz;
            }
        }
    }

    return std::clamp(waterVolume / totalVolume, 0.0f, 1.0f);
}

glm::vec3 queryWaterFlowVector(const PhysicsBody& body, const IWorldView& world, const World* concreteWorld) {
    if (concreteWorld == nullptr) {
        return glm::vec3(0.0f);
    }
    const AABB box = makeBodyAABBAt(body, body.position);
    const int minX = static_cast<int>(std::floor(box.min.x));
    const int maxX = static_cast<int>(std::floor(box.max.x - kContactEpsilon));
    const int minY = static_cast<int>(std::floor(box.min.y));
    const int maxY = static_cast<int>(std::floor(box.max.y - kContactEpsilon));
    const int minZ = static_cast<int>(std::floor(box.min.z));
    const int maxZ = static_cast<int>(std::floor(box.max.z - kContactEpsilon));

    glm::vec3 weightedFlow(0.0f);
    float weightSum = 0.0f;
    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                if (!isWaterBlock(world, x, y, z)) {
                    continue;
                }
                const float ox = overlapLen(box.min.x, box.max.x, static_cast<float>(x), static_cast<float>(x + 1));
                const float oy = overlapLen(box.min.y, box.max.y, static_cast<float>(y), waterTopY(world, x, y, z));
                const float oz = overlapLen(box.min.z, box.max.z, static_cast<float>(z), static_cast<float>(z + 1));
                const float overlap = ox * oy * oz;
                if (overlap <= 0.0f) {
                    continue;
                }

                weightedFlow += computeFluidFlowVector(*concreteWorld, glm::ivec3(x, y, z), FluidKind::Water) * overlap;
                weightSum += overlap;
            }
        }
    }

    if (weightSum <= 0.0f) {
        return glm::vec3(0.0f);
    }
    return weightedFlow / weightSum;
}

float overlapLen(const float aMin, const float aMax, const float bMin, const float bMax) {
    return std::max(0.0f, std::min(aMax, bMax) - std::max(aMin, bMin));
}

bool overlapsCollision(const IWorldView& world, const AABB& box) {
    const int minX = static_cast<int>(std::floor(box.min.x));
    const int maxX = static_cast<int>(std::floor(box.max.x - kContactEpsilon));
    const int minY = static_cast<int>(std::floor(box.min.y));
    const int maxY = static_cast<int>(std::floor(box.max.y - kContactEpsilon));
    const int minZ = static_cast<int>(std::floor(box.min.z));
    const int maxZ = static_cast<int>(std::floor(box.max.z - kContactEpsilon));

    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                const BlockStateId stateId = world.getBlockState(x, y, z);
                if (BlockCollision::intersects(stateId, glm::ivec3(x, y, z), box.min, box.max)) {
                    return true;
                }
            }
        }
    }
    return false;
}

float collisionOverlapScore(const IWorldView& world, const AABB& box) {
    const int minX = static_cast<int>(std::floor(box.min.x));
    const int maxX = static_cast<int>(std::floor(box.max.x - kContactEpsilon));
    const int minY = static_cast<int>(std::floor(box.min.y));
    const int maxY = static_cast<int>(std::floor(box.max.y - kContactEpsilon));
    const int minZ = static_cast<int>(std::floor(box.min.z));
    const int maxZ = static_cast<int>(std::floor(box.max.z - kContactEpsilon));

    float score = 0.0f;
    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                const BlockStateId stateId = world.getBlockState(x, y, z);
                const glm::vec3 blockOffset(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
                for (const BlockCollisionBox& localBox : BlockCollision::getBoxes(stateId)) {
                    const glm::vec3 obstacleMin = blockOffset + localBox.min;
                    const glm::vec3 obstacleMax = blockOffset + localBox.max;
                    const float ox = overlapLen(box.min.x, box.max.x, obstacleMin.x, obstacleMax.x);
                    const float oy = overlapLen(box.min.y, box.max.y, obstacleMin.y, obstacleMax.y);
                    const float oz = overlapLen(box.min.z, box.max.z, obstacleMin.z, obstacleMax.z);
                    score += ox * oy * oz;
                }
            }
        }
    }
    return score;
}

bool aabbIntersects(const glm::vec3& aMin, const glm::vec3& aMax, const glm::vec3& bMin, const glm::vec3& bMax) {
    return aMin.x < bMax.x && aMax.x > bMin.x && aMin.y < bMax.y && aMax.y > bMin.y && aMin.z < bMax.z &&
           aMax.z > bMin.z;
}

bool computeRequiredStepLift(const IWorldView& world, const AABB& box, const float maxStepHeight, float& outLift) {
    outLift = 0.0f;
    const int minX = static_cast<int>(std::floor(box.min.x));
    const int maxX = static_cast<int>(std::floor(box.max.x - kContactEpsilon));
    const int minY = static_cast<int>(std::floor(box.min.y));
    const int maxY = static_cast<int>(std::floor(box.max.y - kContactEpsilon));
    const int minZ = static_cast<int>(std::floor(box.min.z));
    const int maxZ = static_cast<int>(std::floor(box.max.z - kContactEpsilon));

    bool hasContact = false;
    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                const BlockStateId stateId = world.getBlockState(x, y, z);
                const glm::vec3 blockOffset(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
                for (const BlockCollisionBox& localBox : BlockCollision::getBoxes(stateId)) {
                    const glm::vec3 obstacleMin = blockOffset + localBox.min;
                    const glm::vec3 obstacleMax = blockOffset + localBox.max;
                    if (!aabbIntersects(box.min, box.max, obstacleMin, obstacleMax)) {
                        continue;
                    }

                    hasContact = true;
                    const float requiredLift = obstacleMax.y - box.min.y;
                    if (requiredLift <= 0.0f) {
                        continue;
                    }
                    if (requiredLift > maxStepHeight + kStepLiftEpsilon) {
                        return false;
                    }
                    outLift = std::max(outLift, requiredLift + kStepLiftEpsilon);
                }
            }
        }
    }

    return hasContact && outLift > 0.0f && outLift <= maxStepHeight + kStepLiftEpsilon;
}

bool queryEyesInWater(const PhysicsBody& body, const IWorldView& world) {
    const glm::vec3 eyePos = body.position + glm::vec3(0.0f, body.eyeOffsetY, 0.0f);
    const int blockX = static_cast<int>(std::floor(eyePos.x));
    const int blockY = static_cast<int>(std::floor(eyePos.y));
    const int blockZ = static_cast<int>(std::floor(eyePos.z));
    const BlockStateId fluidState = world.getFluidState(blockX, blockY, blockZ);
    if (!FluidState::isWater(fluidState)) {
        return false;
    }
    const float localEyeY = eyePos.y - static_cast<float>(blockY);
    return localEyeY <= FluidState::surfaceHeight(fluidState) + 0.0001f;
}

bool hasGroundSupportAt(const PhysicsBody& body, const IWorldView& world, const glm::vec3& position) {
    const AABB box = makeBodyAABBAt(body, position);
    constexpr float kSupportProbeDepth = 0.08f;
    const int supportMinY = static_cast<int>(std::floor(box.min.y - kSupportProbeDepth));
    const int supportMaxY = static_cast<int>(std::floor(box.min.y - kContactEpsilon));

    constexpr float kProbeInset = 0.02f;
    const float minX = box.min.x + kProbeInset;
    const float maxX = box.max.x - kProbeInset;
    const float minZ = box.min.z + kProbeInset;
    const float maxZ = box.max.z - kProbeInset;
    const float centerX = (minX + maxX) * 0.5f;
    const float centerZ = (minZ + maxZ) * 0.5f;

    const std::array<glm::vec2, 5> probes = {
        glm::vec2(centerX, centerZ), glm::vec2(minX, minZ), glm::vec2(minX, maxZ),
        glm::vec2(maxX, minZ),       glm::vec2(maxX, maxZ),
    };

    for (const glm::vec2& probe : probes) {
        const int bx = static_cast<int>(std::floor(probe.x));
        const int bz = static_cast<int>(std::floor(probe.y));
        constexpr float kProbeRadius = 0.005f;
        const glm::vec3 probeMin(probe.x - kProbeRadius, box.min.y - kSupportProbeDepth, probe.y - kProbeRadius);
        const glm::vec3 probeMax(probe.x + kProbeRadius, box.min.y, probe.y + kProbeRadius);
        for (int by = supportMinY; by <= supportMaxY; ++by) {
            const BlockStateId stateId = world.getBlockState(bx, by, bz);
            if (BlockCollision::intersects(stateId, glm::ivec3(bx, by, bz), probeMin, probeMax)) {
                return true;
            }
        }
    }

    return false;
}

SurfacePhysics querySurfacePhysics(const PhysicsBody& body, const IWorldView& world, const bool grounded) {
    SurfacePhysics surface{};
    if (!grounded) {
        return surface;
    }

    const AABB box = makeBodyAABBAt(body, body.position);
    constexpr float kSupportProbeDepth = 0.08f;
    const int supportMinY = static_cast<int>(std::floor(box.min.y - kSupportProbeDepth));
    const int supportMaxY = static_cast<int>(std::floor(box.min.y - kContactEpsilon));

    constexpr float kProbeInset = 0.02f;
    const float minX = box.min.x + kProbeInset;
    const float maxX = box.max.x - kProbeInset;
    const float minZ = box.min.z + kProbeInset;
    const float maxZ = box.max.z - kProbeInset;
    const float centerX = (minX + maxX) * 0.5f;
    const float centerZ = (minZ + maxZ) * 0.5f;

    const std::array<glm::vec2, 5> probes = {
        glm::vec2(centerX, centerZ), glm::vec2(minX, minZ), glm::vec2(minX, maxZ),
        glm::vec2(maxX, minZ),       glm::vec2(maxX, maxZ),
    };

    float frictionSum = 0.0f;
    float speedFactorSum = 0.0f;
    float dampingSum = 0.0f;
    int contactCount = 0;
    for (const glm::vec2& probe : probes) {
        const int bx = static_cast<int>(std::floor(probe.x));
        const int bz = static_cast<int>(std::floor(probe.y));
        constexpr float kProbeRadius = 0.005f;
        const glm::vec3 probeMin(probe.x - kProbeRadius, box.min.y - kSupportProbeDepth, probe.y - kProbeRadius);
        const glm::vec3 probeMax(probe.x + kProbeRadius, box.min.y, probe.y + kProbeRadius);
        for (int by = supportMinY; by <= supportMaxY; ++by) {
            const BlockStateId stateId = world.getBlockState(bx, by, bz);
            if (stateId == NULL_BLOCK_STATE ||
                !BlockCollision::intersects(stateId, glm::ivec3(bx, by, bz), probeMin, probeMax)) {
                continue;
            }

            const BlockID blockId = BlockStateRegistry::getBlockId(stateId);
            const BlockDef& def = BlockRegistry::getFast(blockId);
            frictionSum += def.surfaceFriction;
            speedFactorSum += def.surfaceSpeedFactor;
            dampingSum += def.surfaceDamping;
            ++contactCount;
        }
    }

    if (contactCount > 0) {
        const float invCount = 1.0f / static_cast<float>(contactCount);
        surface.friction = frictionSum * invCount;
        surface.speedFactor = speedFactorSum * invCount;
        surface.damping = dampingSum * invCount;
    }
    return surface;
}

/**
 * Steps a grounded body onto an intersecting obstacle when a clear, supported lift is available.
 * @param body Body position and grounded state to update after a successful step.
 * @param world Collision source used to calculate and validate the lift.
 * @param maxStepHeight Maximum allowed vertical lift in world units.
 * @return True when the body is lifted clear of the obstacle and has support at the new position.
 */
bool tryStepUp(PhysicsBody& body, const IWorldView& world, const float maxStepHeight) {
    if (body.isInWater || !body.isGrounded || maxStepHeight <= 0.0f) {
        return false;
    }

    const AABB collisionBox = makeBodyAABBAt(body, body.position);
    float lift = 0.0f;
    if (!computeRequiredStepLift(world, collisionBox, maxStepHeight, lift)) {
        return false;
    }

    glm::vec3 steppedPosition = body.position;
    steppedPosition.y += lift;
    if (overlapsCollision(world, makeBodyAABBAt(body, steppedPosition))) {
        return false;
    }

    body.position = steppedPosition;
    body.velocity.y = std::max(body.velocity.y, 0.0f);
    body.isGrounded = hasGroundSupportAt(body, world, steppedPosition);
    return true;
}

float moveTowards(const float current, const float target, const float maxDelta) {
    if (current < target) {
        return std::min(current + maxDelta, target);
    }
    return std::max(current - maxDelta, target);
}

struct VerticalMotionContext {
    bool useSwimVertical = false; // True when immersion is deep enough for swim vertical control.
    bool activeSwimUp = false; // True when upward swim thrust drives vertical velocity this tick.
    bool jumpedThisTick = false; // True when a ground, coyote, or buffered jump launched this tick.
};

/**
 * Applies horizontal target speed, acceleration, and directional friction braking for ground, water, and flight.
 * @param body Body whose horizontal velocity is updated in place.
 * @param intent Movement intent containing wish direction, sprint, crouch, and flight flags.
 * @param tuning Physics tuning constants for speed, acceleration, and friction.
 * @param surface Surface friction and speed factor sampled beneath the body.
 * @param wasGrounded Grounded state at the start of the simulation tick.
 * @param dt Simulation step duration in seconds.
 */
void applyHorizontalControl(PhysicsBody& body, const MoveIntent& intent, const PhysicsTuning& tuning,
                            const SurfacePhysics& surface, const bool wasGrounded, const float dt) {
    glm::vec2 input = intent.move;
    const float len = glm::length(input);
    const bool hasInput = len >= 0.001f;
    if (len > 1.0f) {
        input /= len;
    } else if (!hasInput) {
        input = glm::vec2(0.0f);
    }

    float speed = tuning.moveSpeed;
    if (intent.isFlying) {
        speed = tuning.flyingSpeed * (intent.wantsSprint ? tuning.sprintMultiplier : 1.0f);
    } else if (body.isInWater) {
        speed = tuning.swimSpeed;
    } else if (intent.wantsCrouch) {
        speed = tuning.moveSpeed * tuning.crouchSpeedMultiplier;
    } else if (intent.wantsSprint) {
        speed = tuning.moveSpeed * tuning.sprintMultiplier;
    }
    if (wasGrounded && !body.isInWater && !intent.isFlying) {
        speed *= surface.speedFactor;
    }

    const float targetX = input.x * speed;
    const float targetZ = input.y * speed;

    if (hasInput) {
        float acceleration = tuning.groundAcceleration * surface.friction;
        if (intent.isFlying) {
            acceleration = tuning.flyingAcceleration;
        } else if (body.isInWater) {
            acceleration = tuning.waterAcceleration;
        } else if (!wasGrounded) {
            acceleration = tuning.airAcceleration * tuning.airControl;
        }
        const float maxDelta = acceleration * dt;
        const glm::vec2 horizontalVelocity(body.velocity.x, body.velocity.z);
        const glm::vec2 targetVelocity(targetX, targetZ);
        const glm::vec2 velocityDelta = targetVelocity - horizontalVelocity;
        const float velocityDeltaLength = glm::length(velocityDelta);
        const glm::vec2 updatedVelocity = velocityDeltaLength <= maxDelta
                                              ? targetVelocity
                                              : horizontalVelocity + velocityDelta * (maxDelta / velocityDeltaLength);
        body.velocity.x = updatedVelocity.x;
        body.velocity.z = updatedVelocity.y;
        return;
    }

    float braking = 0.0f;
    if (intent.isFlying) {
        braking = tuning.flyingAcceleration;
    } else if (wasGrounded && !body.isInWater) {
        braking = tuning.groundFriction * surface.friction;
    }
    if (braking <= 0.0f) {
        return;
    }

    // Brake along the current travel direction so friction slows the body
    // without bending its heading toward either axis.
    const float travelSpeed = std::hypot(body.velocity.x, body.velocity.z);
    if (travelSpeed <= kContactEpsilon) {
        body.velocity.x = 0.0f;
        body.velocity.z = 0.0f;
        return;
    }
    const float remainingSpeed = std::max(0.0f, travelSpeed - braking * dt);
    const float scale = remainingSpeed / travelSpeed;
    body.velocity.x *= scale;
    body.velocity.z *= scale;
}

/**
 * Updates coyote-time and jump-buffer timers and integrates flight control, gravity, buoyancy, and jumps.
 * @param body Body whose vertical velocity and jump timers are updated in place.
 * @param intent Current flight and jump controls.
 * @param tuning Physics constants controlling gravity, buoyancy, jump impulse, and movement.
 * @param wasGrounded Grounded state at the beginning of the simulation step.
 * @param waterFillRatio Fraction of the body volume displaced by water, in [0, 1].
 * @param dt Simulation step duration in seconds.
 * @param motion Output context reporting whether swim vertical control or a jump fired this tick.
 */
void applyVerticalForces(PhysicsBody& body, const MoveIntent& intent, const PhysicsTuning& tuning,
                         const bool wasGrounded, const float waterFillRatio, const float dt,
                         VerticalMotionContext& motion) {
    if (intent.isFlying) {
        const float verticalSpeed = tuning.flyingVerticalSpeed;
        float targetVelocityY = 0.0f;
        if (intent.wantsJump) {
            targetVelocityY += verticalSpeed;
        }
        if (intent.wantsCrouch) {
            targetVelocityY -= verticalSpeed;
        }
        body.velocity.y = moveTowards(body.velocity.y, targetVelocityY, tuning.flyingAcceleration * dt);
        body.coyoteTimeRemaining = 0.0f;
        body.jumpBufferRemaining = 0.0f;
        body.wasJumpHeld = intent.wantsJump;
        return;
    }

    const bool freshJumpPress = intent.wantsJump && !body.wasJumpHeld;
    if (freshJumpPress) {
        body.jumpBufferRemaining = tuning.jumpBufferSeconds;
    } else {
        body.jumpBufferRemaining = std::max(0.0f, body.jumpBufferRemaining - dt);
    }

    if (wasGrounded) {
        body.coyoteTimeRemaining = tuning.coyoteTimeSeconds;
    } else {
        body.coyoteTimeRemaining = std::max(0.0f, body.coyoteTimeRemaining - dt);
    }
    body.wasJumpHeld = intent.wantsJump;

    // Shallow water while standing on solid ground allows normal grounded jumps so shorelines never trap the body.
    motion.useSwimVertical =
        waterFillRatio >= kShallowWaterGroundedJumpMaxFill ||
        (!wasGrounded && waterFillRatio > kAirborneSwimMinWaterFill);

    // Buoyancy follows displaced water volume and balances gravity at partial submersion.
    const float netGravityScale = 1.0f - waterFillRatio * tuning.waterBuoyancyScale;
    body.velocity.y -= tuning.gravity * netGravityScale * dt;

    if (motion.useSwimVertical) {
        if (intent.wantsJump) {
            body.velocity.y = moveTowards(body.velocity.y, tuning.swimUpwardSpeed, tuning.swimVerticalAccel * dt);
            motion.activeSwimUp = true;
        } else if (intent.wantsCrouch) {
            body.velocity.y = moveTowards(body.velocity.y, -tuning.swimSpeed, tuning.swimVerticalAccel * dt);
        }
    } else {
        const bool canGroundJump = wasGrounded || body.coyoteTimeRemaining > 0.0f;
        const bool jumpRequested = intent.wantsJump || body.jumpBufferRemaining > 0.0f;
        if (canGroundJump && jumpRequested) {
            // Supports hold-to-bounce and buffered press jumps; coyote time is consumed to prevent double jumps.
            body.velocity.y = tuning.jumpSpeed;
            body.coyoteTimeRemaining = 0.0f;
            body.jumpBufferRemaining = 0.0f;
            motion.jumpedThisTick = true;
        }
    }

    body.velocity.y = std::clamp(body.velocity.y, -tuning.terminalVelocity, tuning.terminalVelocity);
}

/**
 * Applies environmental exponential damping without crushing active jump arcs or upward swim thrust.
 * @param body Body velocity to damp in place.
 * @param intent Current movement intent.
 * @param tuning Physics damping constants.
 * @param surface Surface damping properties beneath the body.
 * @param wasGrounded Grounded state at the start of the tick.
 * @param hasHorizontalInput True when horizontal movement input is active this tick.
 * @param activeSwimUp True when upward swim thrust is driving vertical velocity this tick.
 * @param dt Simulation step duration in seconds.
 */
void applyDrag(PhysicsBody& body, const MoveIntent& intent, const PhysicsTuning& tuning, const SurfacePhysics& surface,
               const bool wasGrounded, const bool hasHorizontalInput, const bool activeSwimUp, const float dt) {
    if (intent.isFlying) {
        if (!hasHorizontalInput) {
            const float factor = std::exp(-tuning.flyingDrag * dt);
            body.velocity.x *= factor;
            body.velocity.z *= factor;
        }
        return;
    }
    if (body.isInWater) {
        const float factor = std::exp(-tuning.waterDrag * dt);
        body.velocity.x *= factor;
        body.velocity.z *= factor;
        if (!activeSwimUp) {
            body.velocity.y *= factor;
        }
        return;
    }
    if (wasGrounded) {
        const float factor = std::exp(-(tuning.groundDamping + surface.damping) * dt);
        body.velocity.x *= factor;
        body.velocity.z *= factor;
        return;
    }
    const float factor = std::exp(-tuning.airDrag * dt);
    body.velocity.x *= factor;
    body.velocity.z *= factor;
}

void applyFluidFlow(PhysicsBody& body, const IWorldView& world, const MoveIntent& intent, const PhysicsTuning& tuning,
                    const float waterFillRatio, const float dt, const World* concreteWorld) {
    if (intent.isFlying || !body.isInWater || waterFillRatio <= 0.0f) {
        return;
    }

    const glm::vec3 flow = queryWaterFlowVector(body, world, concreteWorld);
    if (glm::length(flow) <= 0.0001f) {
        return;
    }

    const float pushScale = body.isFullySubmerged ? 1.0f : std::max(0.8f, std::clamp(waterFillRatio, 0.0f, 1.0f));
    body.velocity += flow * (tuning.waterFlowPush * pushScale * dt);
}

/**
 * Finds the body origin coordinate on one axis that stops flush against blocking obstacle faces.
 * Only obstacles intersecting the swept AABB between previous and candidate positions can constrain the move,
 * so the returned coordinate always lies on the segment from prevPos[axis] to candidatePos[axis] and never overlaps.
 * @param world Collision world queried for block collision boxes.
 * @param body Body providing collider half-extents and collider offset.
 * @param prevPos Body origin before the colliding sub-step.
 * @param candidatePos Body origin after the colliding sub-step.
 * @param axis Axis index (0 = X, 1 = Y, 2 = Z) being swept.
 * @return Flush body origin coordinate along the given axis, offset by kSweepFlushEpsilon from the contact face.
 */
float computeClampedAxisPosition(const IWorldView& world, const PhysicsBody& body, const glm::vec3& prevPos,
                                 const glm::vec3& candidatePos, const int axis) {
    const AABB prevBox = makeBodyAABBAt(body, prevPos);
    const AABB candidateBox = makeBodyAABBAt(body, candidatePos);
    AABB sweepBox{};
    for (int i = 0; i < 3; ++i) {
        sweepBox.min[i] = std::min(prevBox.min[i], candidateBox.min[i]);
        sweepBox.max[i] = std::max(prevBox.max[i], candidateBox.max[i]);
    }

    const int minX = static_cast<int>(std::floor(sweepBox.min.x));
    const int maxX = static_cast<int>(std::floor(sweepBox.max.x - kContactEpsilon));
    const int minY = static_cast<int>(std::floor(sweepBox.min.y));
    const int maxY = static_cast<int>(std::floor(sweepBox.max.y - kContactEpsilon));
    const int minZ = static_cast<int>(std::floor(sweepBox.min.z));
    const int maxZ = static_cast<int>(std::floor(sweepBox.max.z - kContactEpsilon));

    const bool positiveDirection = candidatePos[axis] > prevPos[axis];
    float clampedPosition = candidatePos[axis];
    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                const BlockStateId stateId = world.getBlockState(x, y, z);
                if (stateId == NULL_BLOCK_STATE) {
                    continue;
                }
                const glm::vec3 blockOffset(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
                for (const BlockCollisionBox& localBox : BlockCollision::getBoxes(stateId)) {
                    const glm::vec3 obstacleMin = blockOffset + localBox.min;
                    const glm::vec3 obstacleMax = blockOffset + localBox.max;
                    if (!aabbIntersects(sweepBox.min, sweepBox.max, obstacleMin, obstacleMax)) {
                        continue;
                    }
                    // Ignore obstacles already behind the body's leading face at prevPos (e.g. pre-existing micro-overlap).
                    if (positiveDirection) {
                        if (obstacleMin[axis] < prevBox.max[axis] - kSweepFaceTolerance) {
                            continue;
                        }
                    } else if (obstacleMax[axis] > prevBox.min[axis] + kSweepFaceTolerance) {
                        continue;
                    }

                    if (positiveDirection) {
                        const float limit = obstacleMin[axis] - body.colliderOffset[axis] - body.halfExtents[axis] -
                                            kSweepFlushEpsilon;
                        clampedPosition = std::min(clampedPosition, limit);
                    } else {
                        const float limit = obstacleMax[axis] - body.colliderOffset[axis] + body.halfExtents[axis] +
                                            kSweepFlushEpsilon;
                        clampedPosition = std::max(clampedPosition, limit);
                    }
                }
            }
        }
    }
    return clampedPosition;
}

void moveAndCollideAxis(PhysicsBody& body, const IWorldView& world, const MoveIntent& intent,
                        const PhysicsTuning& tuning, const float dt, const int axis) {
    const float delta = body.velocity[axis] * dt;
    if (std::abs(delta) <= 0.0f) {
        return;
    }

    const int steps = std::max(1, static_cast<int>(std::ceil(std::abs(delta) / kAxisStepLength)));
    const float stepDelta = delta / static_cast<float>(steps);
    const bool protectLedge =
        axis != 1 && intent.wantsCrouch && !intent.isFlying && body.isGrounded && !body.isInWater;

    for (int i = 0; i < steps; ++i) {
        const glm::vec3 prevPos = body.position;
        glm::vec3 candidatePos = prevPos;
        candidatePos[axis] += stepDelta;

        if (protectLedge && !hasGroundSupportAt(body, world, candidatePos)) {
            // Slide up to the furthest supported point along the axis rather than rejecting the whole step.
            float lowerBound = 0.0f;
            float upperBound = 1.0f;
            for (int iteration = 0; iteration < 12; ++iteration) {
                const float midpoint = (lowerBound + upperBound) * 0.5f;
                glm::vec3 probePos = prevPos;
                probePos[axis] += stepDelta * midpoint;
                if (hasGroundSupportAt(body, world, probePos)) {
                    lowerBound = midpoint;
                } else {
                    upperBound = midpoint;
                }
            }
            body.position[axis] = prevPos[axis] + stepDelta * lowerBound;
            body.velocity[axis] = 0.0f;
            return;
        }

        body.position = candidatePos;

        const AABB candidateBox = makeBodyAABBAt(body, candidatePos);
        if (!overlapsCollision(world, candidateBox)) {
            continue;
        }

        if (axis != 1 && !intent.isFlying && body.isGrounded && !body.isInWater) {
            const float preStepY = body.position.y;
            if (tryStepUp(body, world, tuning.stepHeight)) {
                body.lastStepUpLift += body.position.y - preStepY;
                continue;
            }
        }

        const AABB previousBox = makeBodyAABBAt(body, prevPos);
        const float previousPenetrationScore = collisionOverlapScore(world, previousBox);
        const float candidatePenetrationScore = collisionOverlapScore(world, candidateBox);
        if (previousPenetrationScore > kPenetrationScoreEpsilon &&
            candidatePenetrationScore <= previousPenetrationScore + kPenetrationScoreEpsilon) {
            continue;
        }

        // Clamp flush against the contacted obstacle face to remove hover gaps and wall air gaps.
        body.position[axis] = computeClampedAxisPosition(world, body, prevPos, candidatePos, axis);

        if (axis == 1 && stepDelta < 0.0f) {
            body.landingImpactSpeed = -body.velocity.y;
            body.isGrounded = true;
        }
        body.velocity[axis] = 0.0f;
        if (axis != 1) {
            body.hitWall = true;
        }
        return;
    }
}

} // namespace

namespace physics {

PhysicsSystem::PhysicsSystem(const IWorldView* worldView)
    : m_worldView(worldView), m_concreteWorld(worldView ? worldView->asWorld() : nullptr) {}

bool PhysicsSystem::canResizeColliderHeight(const PhysicsBody& body, const float targetHalfHeight) const {
    if (m_worldView == nullptr || targetHalfHeight <= 0.0f) {
        return false;
    }
    PhysicsBody testBody = body;
    const float bottomOffsetFromOrigin = body.colliderOffset.y - body.halfExtents.y;
    testBody.halfExtents.y = targetHalfHeight;
    testBody.colliderOffset.y = bottomOffsetFromOrigin + targetHalfHeight;
    return !overlapsCollision(*m_worldView, makeBodyAABBAt(testBody, body.position));
}

void PhysicsSystem::updateBody(PhysicsBody& body, const MoveIntent& intent, const float dt) {
    updateBody(body, intent, dt, tuning);
}

void PhysicsSystem::updateBody(PhysicsBody& body, const MoveIntent& intent, const float dt,
                               const PhysicsTuning& tuningOverride) {
    if (dt <= 0.0f || m_worldView == nullptr) {
        return;
    }

    const bool wasGrounded = body.isGrounded;

    body.hitWall = false;
    body.landingImpactSpeed = 0.0f;
    body.lastStepUpLift = 0.0f;
    const float waterFillRatio = queryWaterFillRatio(body, *m_worldView);
    body.isInWater = waterFillRatio > 0.2f;
    body.isFullySubmerged = waterFillRatio > 0.95f;
    body.isEyesInWater = queryEyesInWater(body, *m_worldView);
    const SurfacePhysics surface = querySurfacePhysics(body, *m_worldView, wasGrounded);
    const bool hasHorizontalInput = glm::length(intent.move) >= 0.001f;

    VerticalMotionContext verticalMotion{};
    applyHorizontalControl(body, intent, tuningOverride, surface, wasGrounded, dt);
    applyVerticalForces(body, intent, tuningOverride, wasGrounded, waterFillRatio, dt, verticalMotion);
    applyDrag(body, intent, tuningOverride, surface, wasGrounded, hasHorizontalInput, verticalMotion.activeSwimUp, dt);
    applyFluidFlow(body, *m_worldView, intent, tuningOverride, waterFillRatio, dt, m_concreteWorld);

    body.isGrounded = false;
    moveAndCollideAxis(body, *m_worldView, intent, tuningOverride, dt, 1); // Y
    moveAndCollideAxis(body, *m_worldView, intent, tuningOverride, dt, 0); // X
    moveAndCollideAxis(body, *m_worldView, intent, tuningOverride, dt, 2); // Z

    // Keep grounded state stable while resting on solid support to avoid
    // one-frame false negatives that can retrigger landing events.
    if (!intent.isFlying && !verticalMotion.jumpedThisTick && !body.isGrounded && wasGrounded &&
        body.velocity.y <= 0.0f && hasGroundSupportAt(body, *m_worldView, body.position)) {
        body.isGrounded = true;
        body.velocity.y = 0.0f;
    }

    const float postMoveWaterFillRatio = queryWaterFillRatio(body, *m_worldView);
    body.isInWater = postMoveWaterFillRatio > 0.2f;
    body.isFullySubmerged = postMoveWaterFillRatio > 0.95f;
    body.isEyesInWater = queryEyesInWater(body, *m_worldView);
}

} // namespace physics
