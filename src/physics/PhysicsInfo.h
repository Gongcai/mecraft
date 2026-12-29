//
// Created by Caiwe on 2026/3/24.
//

#ifndef MECRAFT_PHYSICS_INFO_H
#define MECRAFT_PHYSICS_INFO_H

#include <glm/glm.hpp>

enum class RayHitKind { None, Block, Fluid };

struct PhysicsInfo {
    glm::vec3 origin; // Ray start position in world space.
    glm::vec3 direction; // Normalized ray direction in world space.

    PhysicsInfo(const glm::vec3& o, const glm::vec3& d) : origin(o), direction(glm::normalize(d)) {}
};

struct RayHit {
    bool hit = false;
    RayHitKind kind = RayHitKind::None;
    glm::ivec3 blockPos{};
    glm::ivec3 normal{}; // Surface normal used to compute adjacent placement positions.
    glm::vec3 position{};
    float distance = 0.0f;
};

struct PhysicsBody {
    glm::vec3 position{}; // Body origin in world space.
    glm::vec3 velocity{}; // Body velocity in meters per second.
    glm::vec3 halfExtents{0.3f, 0.9f, 0.3f};
    glm::vec3 colliderOffset{}; // Collision box center offset from position.
    float eyeOffsetY = 1.62f; // Eye height relative to position.

    bool isGrounded = false;
    float landingImpactSpeed = 0.0f; // Absolute vertical speed at latest ground contact.
    bool isInWater = false;
    bool hitWall = false;
    bool isFullySubmerged = false;
    bool isEyesInWater = false;
    float coyoteTimeRemaining = 0.0f; // Remaining grace time after leaving ground where a jump is still allowed, in seconds.
    float jumpBufferRemaining = 0.0f; // Remaining time during which an earlier jump press is buffered before landing, in seconds.
    bool wasJumpHeld = false; // Jump input state from the previous tick, used to detect fresh presses.
    float lastStepUpLift = 0.0f; // Vertical lift applied by step-up resolution during the latest tick, in meters.
};

struct MoveIntent {
    glm::vec2 move{}; // x=strafe, y=forward, both in [-1, 1].
    bool wantsJump = false;
    bool wantsSprint = false;
    bool wantsCrouch = false;
    bool isFlying = false;
};

struct PhysicsTuning {
    float gravity = 30.0f;
    float jumpSpeed = 9.0f;
    float moveSpeed = 4.5f;
    float stepHeight = 0.6f;
    float sprintMultiplier = 1.3f;
    float crouchSpeedMultiplier = 0.35f; // Crouch horizontal speed relative to moveSpeed, independent of sprint speed.
    float groundAcceleration = 58.0f;
    float airAcceleration = 24.0f;
    float waterAcceleration = 18.0f;
    float flyingSpeed = 10.5f; // Horizontal creative flight speed in meters per second.
    float flyingVerticalSpeed = 7.5f; // Ascent and descent target speed during creative flight in meters per second.
    float flyingAcceleration = 80.0f;
    float airControl = 0.5f;
    float groundFriction = 36.0f;
    float groundDamping = 0.0f;
    float airDrag = 1.0f; // Horizontal air drag applied while airborne; vertical motion is governed by gravity.
    float flyingDrag = 6.0f; // Horizontal damping applied on input release during creative flight.
    float terminalVelocity = 30.0f;
    float coyoteTimeSeconds = 0.09f; // Grace window after walking off a ledge during which jumping remains valid.
    float jumpBufferSeconds = 0.10f; // Duration a fresh jump press stays buffered while airborne.

    float waterBuoyancyScale = 1.0f; // Buoyant acceleration relative to gravity at full submersion.
    float waterDrag = 6.0f;
    float swimSpeed = 3.2f;
    float swimVerticalAccel = 40.0f; // Acceleration used to approach target swim vertical speed.
    float swimUpwardSpeed = 4.5f; // Target upward swim speed while jump is held in meaningful immersion.
    float waterFlowPush = 18.0f;
};

#endif // MECRAFT_PHYSICS_INFO_H
