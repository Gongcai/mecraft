#ifndef MECRAFT_ECS_PHYSICS_COMPONENTS_H
#define MECRAFT_ECS_PHYSICS_COMPONENTS_H

#include <glm/glm.hpp>

#include "../../physics/PhysicsInfo.h"

namespace ecs {

struct PhysicsBodyComponent {
    PhysicsBody body{};
};

struct CharacterControllerComponent {
    PhysicsTuning tuning{};
    float standEyeHeight = 1.62f;
    float crouchEyeHeight = 1.27f;
    float standHalfHeight = 0.9f; // Standing collider vertical half-extent (1.8m total height).
    float crouchHalfHeight = 0.74f; // Crouched collider vertical half-extent (1.48m total height, fits 1.5m gaps).
    float stepSmoothSpeed = 18.0f; // Exponential decay rate for smoothing step-up camera lift.
    float stepEyeOffset = 0.0f; // Runtime camera height offset remaining from recent step-up lifts.
    float eyeHeightLerpSpeed = 15.0f;
    bool crouchChangesEyeHeight = true;
};

struct FlightStateComponent {
    bool isFlying = false;
};

struct VelocityComponent {
    glm::vec3 velocity{0.0f};
};

struct BoundsComponent {
    glm::vec3 halfExtents{0.0f};
};

struct GroundedStateComponent {
    bool grounded = false;
};

} // namespace ecs

#endif // MECRAFT_ECS_PHYSICS_COMPONENTS_H
