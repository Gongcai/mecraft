#include "PlayerRuntimeUpdateSystem.h"

#include <algorithm>
#include <cmath>

#include "../../components/Components.h"
#include "../../../player/Inventory.h"

namespace ecs {
namespace {

float lerp(const float a, const float b, const float t) {
    return a + (b - a) * t;
}

void applyHotbarIntent(HotbarIntentComponent& hotbar, InventoryComponent& inventory) {
    for (int i = 0; i < Inventory::HOTBAR_SIZE; ++i) {
        if (hotbar.slotSelected[i]) {
            inventory.selectedHotbarSlot = i;
        }
    }

    hotbar.scrollAccumulator += hotbar.scrollDelta;
    const int steps = static_cast<int>(std::trunc(hotbar.scrollAccumulator));
    if (steps == 0) {
        return;
    }
    hotbar.scrollAccumulator -= static_cast<float>(steps);
    // Positive wheel motion scrolls toward the previous slot.
    const int wrapped = ((inventory.selectedHotbarSlot - steps) % Inventory::HOTBAR_SIZE +
                         Inventory::HOTBAR_SIZE) %
                        Inventory::HOTBAR_SIZE;
    inventory.selectedHotbarSlot = wrapped;
}

void capturePreviousCamera(CameraInterpolationComponent* interpolation, const CameraStateComponent& camera) {
    if (interpolation == nullptr) {
        return;
    }
    interpolation->previousYaw = camera.yaw;
    interpolation->previousPitch = camera.pitch;
    interpolation->previousFov = camera.fov;
    interpolation->initialized = true;
}

} // namespace

void PlayerRuntimeUpdateSystem::update(SystemContext& ctx) {
    auto& registry = ctx.registry;
    const float dt = ctx.dt;

    auto view = registry.view<LocalPlayerTag, LookIntentComponent, HotbarIntentComponent, CameraStateComponent,
                              InventoryComponent>();
    for (auto e : view) {
        auto& hotbarIntent = view.get<HotbarIntentComponent>(e);
        auto& camera = view.get<CameraStateComponent>(e);
        auto& inventory = view.get<InventoryComponent>(e);
        auto* cameraInterpolation = registry.try_get<CameraInterpolationComponent>(e);

        applyHotbarIntent(hotbarIntent, inventory);
        capturePreviousCamera(cameraInterpolation, camera);

        const auto* sprintFov = registry.try_get<SprintFovComponent>(e);
        const auto* moveIntent = registry.try_get<MoveIntentComponent>(e);
        const auto* physicsBody = registry.try_get<PhysicsBodyComponent>(e);
        if (sprintFov == nullptr || moveIntent == nullptr || physicsBody == nullptr) {
            continue;
        }

        const glm::vec2 horizontalVelocity(physicsBody->body.velocity.x, physicsBody->body.velocity.z);
        const bool isSprinting =
            moveIntent->wantsSprint && !moveIntent->wantsCrouch && glm::length(horizontalVelocity) > 0.5f;
        const float targetFov = isSprinting ? sprintFov->sprintFov : sprintFov->walkFov;
        camera.fov = lerp(camera.fov, targetFov, dt * sprintFov->lerpSpeed);
    }
}

} // namespace ecs
