#include "CharacterPhysicsSystem.h"

#include <algorithm>
#include <cmath>

#include "../../components/Components.h"
#include "../../util/GameplayRuntimeContext.h"
#include "../../util/SimulationDistance.h"
#include "../../../physics/PhysicsSystem.h"

namespace ecs {
namespace {

constexpr float kColliderHalfHeightEpsilon = 0.0005f;

float lerp(const float a, const float b, const float t) {
    return a + (b - a) * t;
}

bool isCreativeModeActive(const GameplayRegistry& registry) {
    if (!registry.ctxHas<GameplayRuntimeContext>()) {
        return false;
    }
    return registry.ctxGet<GameplayRuntimeContext>().gameplayMode == GameplayMode::Creative;
}

MoveIntent toLegacyIntent(const MoveIntentComponent& moveIntent, const bool isFlying) {
    MoveIntent legacyIntent{};
    legacyIntent.move = moveIntent.move;
    legacyIntent.wantsJump = moveIntent.wantsJump;
    legacyIntent.wantsSprint = moveIntent.wantsSprint;
    legacyIntent.wantsCrouch = moveIntent.wantsCrouch;
    legacyIntent.isFlying = isFlying;
    return legacyIntent;
}

/**
 * Synchronizes collider half-height and vertical offset with crouch state while keeping collider bottom fixed.
 * Standing back up requires headroom verified by PhysicsSystem::canResizeColliderHeight, so low tunnels keep the
 * player crouched until clear space is reached.
 * @param physicsSystem Physics system used to query ceiling clearance for standing up.
 * @param body Physics body whose halfExtents.y and colliderOffset.y are synchronized.
 * @param moveIntent Current crouch intent.
 * @param isFlying True while creative flight is active; flying never uses the crouched collider.
 * @param controller Character controller dimensions for standing and crouching half-heights.
 */
void syncCrouchCollider(physics::PhysicsSystem& physicsSystem, PhysicsBody& body,
                        const MoveIntentComponent& moveIntent, const bool isFlying,
                        const CharacterControllerComponent& controller) {
    const bool wantsCrouchedCollider = moveIntent.wantsCrouch && !isFlying;
    const float bottomOffsetFromOrigin = body.colliderOffset.y - body.halfExtents.y;

    if (wantsCrouchedCollider) {
        body.halfExtents.y = controller.crouchHalfHeight;
        body.colliderOffset.y = bottomOffsetFromOrigin + controller.crouchHalfHeight;
        return;
    }

    if (body.halfExtents.y < controller.standHalfHeight - kColliderHalfHeightEpsilon &&
        physicsSystem.canResizeColliderHeight(body, controller.standHalfHeight)) {
        body.halfExtents.y = controller.standHalfHeight;
        body.colliderOffset.y = bottomOffsetFromOrigin + controller.standHalfHeight;
    }
}

/**
 * Updates smooth crouch eye height and exponential step-up camera offset decay.
 * Eye height follows the effective collider posture so a blocked uncrouch never pushes the camera into a ceiling.
 * @param body Physics body providing current collider height and latest step-up lift.
 * @param controller Character controller whose stepEyeOffset is updated in place.
 * @param transform Transform whose eyeHeight is updated in place.
 * @param dt Simulation step duration in seconds.
 */
void updateEyeHeight(const PhysicsBody& body, CharacterControllerComponent& controller,
                     TransformComponent& transform, const float dt) {
    const float midpointHalfHeight = (controller.standHalfHeight + controller.crouchHalfHeight) * 0.5f;
    const bool isCrouchedCollider = body.halfExtents.y < midpointHalfHeight;
    const float targetBaseEyeHeight = (controller.crouchChangesEyeHeight && isCrouchedCollider)
                                          ? controller.crouchEyeHeight
                                          : controller.standEyeHeight;

    const float previousBaseEyeHeight = transform.eyeHeight - controller.stepEyeOffset;
    const float lerpFactor = std::clamp(dt * controller.eyeHeightLerpSpeed, 0.0f, 1.0f);
    const float baseEyeHeight = lerp(previousBaseEyeHeight, targetBaseEyeHeight, lerpFactor);

    if (body.lastStepUpLift > 0.0f) {
        controller.stepEyeOffset = std::clamp(controller.stepEyeOffset - body.lastStepUpLift, -1.0f, 0.0f);
    }
    controller.stepEyeOffset *= std::exp(-controller.stepSmoothSpeed * dt);
    if (std::abs(controller.stepEyeOffset) < 0.0001f) {
        controller.stepEyeOffset = 0.0f;
    }

    transform.eyeHeight = baseEyeHeight + controller.stepEyeOffset;
}

void capturePreviousTransform(TransformInterpolationComponent* interpolation, const TransformComponent& transform) {
    if (interpolation == nullptr) {
        return;
    }
    interpolation->previousPosition = transform.position;
    interpolation->previousEyeHeight = transform.eyeHeight;
    interpolation->initialized = true;
}

} // namespace

void CharacterPhysicsSystem::update(SystemContext& ctx) {
    if (!ctx.services.physicsSystem)
        return;
    auto& registry = ctx.registry;
    auto& physicsSystem = *ctx.services.physicsSystem;
    const float dt = ctx.dt;

    auto view = registry.view<MoveIntentComponent, TransformComponent, PhysicsBodyComponent>();
    for (const auto entity : view) {
        if (!simulation::isEntityTicking(ctx, entity)) {
            continue;
        }

        const auto& moveIntent = view.get<MoveIntentComponent>(entity);
        auto& transform = view.get<TransformComponent>(entity);
        auto& physicsBody = view.get<PhysicsBodyComponent>(entity);
        auto* controller = registry.try_get<CharacterControllerComponent>(entity);
        auto* landing = registry.try_get<LandingStateComponent>(entity);
        auto* grounded = registry.try_get<GroundedStateComponent>(entity);
        auto* velocity = registry.try_get<VelocityComponent>(entity);
        auto* flightState = registry.try_get<FlightStateComponent>(entity);
        auto* transformInterpolation = registry.try_get<TransformInterpolationComponent>(entity);

        const bool wasGrounded = physicsBody.body.isGrounded;
        const bool creativeModeActive = isCreativeModeActive(registry);
        bool isFlying = flightState != nullptr && flightState->isFlying;
        bool justEnabledFlight = false;

        if (flightState != nullptr) {
            if (!creativeModeActive) {
                flightState->isFlying = false;
            } else if (moveIntent.toggleFlightMode) {
                flightState->isFlying = !flightState->isFlying;
                if (flightState->isFlying) {
                    // Apply a gentle upward takeoff lift so starting flight from ground never re-triggers touchdown.
                    const PhysicsTuning& flightTuning = controller != nullptr ? controller->tuning : physicsSystem.tuning;
                    physicsBody.body.velocity.y = flightTuning.flyingVerticalSpeed * 0.6f;
                    physicsBody.body.isGrounded = false;
                    justEnabledFlight = true;
                } else {
                    physicsBody.body.velocity.y = 0.0f;
                }
            }
            isFlying = flightState->isFlying;
        }

        capturePreviousTransform(transformInterpolation, transform);

        physicsBody.body.position = transform.position;
        physicsBody.body.eyeOffsetY = transform.eyeHeight;

        if (controller != nullptr) {
            syncCrouchCollider(physicsSystem, physicsBody.body, moveIntent, isFlying, *controller);
            physicsSystem.updateBody(physicsBody.body, toLegacyIntent(moveIntent, isFlying), dt, controller->tuning);
        } else {
            physicsSystem.updateBody(physicsBody.body, toLegacyIntent(moveIntent, isFlying), dt);
        }

        // Touching down on solid ground while flying exits flight naturally without an extra double-tap.
        if (flightState != nullptr && isFlying && !justEnabledFlight && physicsBody.body.isGrounded) {
            flightState->isFlying = false;
            isFlying = false;
        }

        if (controller != nullptr) {
            if (!isFlying) {
                // Immediately try to restore stand height after an auto-exit or mode switch when headroom allows.
                syncCrouchCollider(physicsSystem, physicsBody.body, moveIntent, isFlying, *controller);
            }
            updateEyeHeight(physicsBody.body, *controller, transform, dt);
            physicsBody.body.eyeOffsetY = transform.eyeHeight;
        }

        transform.position = physicsBody.body.position;

        if (landing != nullptr) {
            landing->justLanded = physicsBody.body.isGrounded && !wasGrounded;
            landing->impactSpeed = landing->justLanded ? physicsBody.body.landingImpactSpeed : 0.0f;
        }
        if (grounded != nullptr) {
            grounded->grounded = physicsBody.body.isGrounded;
        }
        if (velocity != nullptr) {
            velocity->velocity = physicsBody.body.velocity;
        }
    }
}

} // namespace ecs
