#include "DamageSystem.h"

#include <algorithm>

#include "../../util/DamageEventBuffer.h"
#include "../../util/AudioEventBuffer.h"
#include "../../util/GameplayRuntimeContext.h"
#include "../../util/SimulationDistance.h"

namespace ecs {
namespace {

constexpr float kDamageKnockbackHorizontalSpeed = 5.5f;
constexpr float kDamageKnockbackVerticalSpeed = 3.2f;

bool isCreativeLocalPlayer(GameplayRegistry& registry, const entt::entity target) {
    if (!registry.has<LocalPlayerTag>(target) || !registry.ctxHas<GameplayRuntimeContext>()) {
        return false;
    }
    return registry.ctxGet<GameplayRuntimeContext>().gameplayMode == GameplayMode::Creative;
}

/// Apply a horizontal knockback impulse away from the damage source and a capped upward bump.
/// @param reg Entt registry containing target and source components.
/// @param target Damaged entity receiving the impulse.
/// @param source Entity that dealt the damage; must carry a TransformComponent.
void applyDamageKnockback(entt::registry& reg, const entt::entity target, const entt::entity source) {
    auto* bodyComponent = reg.try_get<PhysicsBodyComponent>(target);
    if (bodyComponent == nullptr || source == entt::null || !reg.valid(source) || source == target) {
        return;
    }
    const auto* sourceTransform = reg.try_get<TransformComponent>(source);
    if (sourceTransform == nullptr) {
        return;
    }
    const auto* targetTransform = reg.try_get<TransformComponent>(target);
    const glm::vec3 targetPosition =
        targetTransform != nullptr ? targetTransform->position : bodyComponent->body.position;

    glm::vec3 horizontalDirection(targetPosition.x - sourceTransform->position.x, 0.0f,
                                  targetPosition.z - sourceTransform->position.z);
    float horizontalLength = glm::length(horizontalDirection);
    if (horizontalLength < 0.001f) {
        // Nearly overlapping entities: fall back to the source's horizontal facing direction.
        if (const auto* sourceCamera = reg.try_get<CameraStateComponent>(source)) {
            horizontalDirection = glm::vec3(sourceCamera->front.x, 0.0f, sourceCamera->front.z);
            horizontalLength = glm::length(horizontalDirection);
        }
    }

    PhysicsBody& body = bodyComponent->body;
    if (horizontalLength >= 0.001f) {
        horizontalDirection /= horizontalLength;
        body.velocity.x = horizontalDirection.x * kDamageKnockbackHorizontalSpeed;
        body.velocity.z = horizontalDirection.z * kDamageKnockbackHorizontalSpeed;
    }
    body.velocity.y = std::max(body.velocity.y, kDamageKnockbackVerticalSpeed);

    if (auto* velocity = reg.try_get<VelocityComponent>(target)) {
        velocity->velocity = body.velocity;
    }
}

void queueHurtAudio(SystemContext& ctx, const entt::entity target, const HurtEffectComponent& hurt) {
    if (!ctx.services.audioEngine || hurt.soundId.empty()) {
        return;
    }

    glm::vec3 position{0.0f};
    if (const auto* transform = ctx.registry.try_get<TransformComponent>(target)) {
        position = transform->position;
    }
    ensureAudioEventBus(ctx.registry).push({hurt.soundId, position, true, hurt.soundVolume});
}

} // namespace

void DamageSystem::update(SystemContext& ctx) {
    auto& registry = ctx.registry;
    if (!registry.ctxHas<DamageEventBus>()) {
        return;
    }

    auto& damageBus = registry.ctxGet<DamageEventBus>();
    auto& reg = registry.registry();

    for (const DamageEvent& event : damageBus.events) {
        if (event.amount <= 0 || event.target == entt::null || !reg.valid(event.target)) {
            continue;
        }
        if (isCreativeLocalPlayer(registry, event.target)) {
            continue;
        }
        if (!simulation::isEntityTicking(ctx, event.target)) {
            continue;
        }

        auto* health = reg.try_get<HealthComponent>(event.target);
        if (health == nullptr || health->current <= 0) {
            continue;
        }

        health->current = std::max(0, health->current - event.amount);
        if (event.source != entt::null && reg.valid(event.source)) {
            reg.emplace_or_replace<LastDamageSourceComponent>(event.target, event.source, ctx.tickIndex);
            applyDamageKnockback(reg, event.target, event.source);
        }
        if (auto* hurt = reg.try_get<HurtEffectComponent>(event.target)) {
            hurt->triggerClassicHurt();
            queueHurtAudio(ctx, event.target, *hurt);
        }
    }

    damageBus.clear();
}

} // namespace ecs
