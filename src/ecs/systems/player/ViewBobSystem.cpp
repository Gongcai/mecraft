#include "ViewBobSystem.h"

#include <algorithm>
#include <cmath>

#include "../../components/Components.h"

namespace ecs {

void ViewBobSystem::update(SystemContext& ctx) {
    auto& registry = ctx.registry;
    const float dt = ctx.dt;
    constexpr float kWalkReferenceSpeed = 4.5f;

    auto view =
        registry
            .view<LocalPlayerTag, MoveIntentComponent, PhysicsBodyComponent, CameraStateComponent, ViewBobComponent>();
    for (auto e : view) {
        const auto& moveIntent = view.get<MoveIntentComponent>(e);
        const auto& physicsBody = view.get<PhysicsBodyComponent>(e);
        auto& viewBob = view.get<ViewBobComponent>(e);

        const glm::vec2 horizontalVelocity(physicsBody.body.velocity.x, physicsBody.body.velocity.z);
        const float horizontalSpeed = glm::length(horizontalVelocity);
        const bool shouldBob =
            viewBob.enabled && horizontalSpeed > 0.25f && physicsBody.body.isGrounded && !moveIntent.wantsCrouch;

        const float targetBlend = shouldBob ? 1.0f : 0.0f;
        const float blendSpeed = shouldBob ? viewBob.fadeInSpeed : viewBob.fadeOutSpeed;
        viewBob.blend = std::clamp(viewBob.blend + (targetBlend - viewBob.blend) * dt * blendSpeed, 0.0f, 1.0f);

        viewBob.previousVerticalOffset = viewBob.verticalOffset;
        viewBob.previousHorizontalOffset = viewBob.horizontalOffset;

        const float speedScale = std::clamp(horizontalSpeed / kWalkReferenceSpeed, 0.0f, 2.0f);
        viewBob.phase += dt * viewBob.frequency * speedScale;

        const float verticalBob = viewBob.amplitude * static_cast<float>(std::sin(viewBob.phase)) * viewBob.blend;
        viewBob.verticalOffset = verticalBob * verticalBob;

        viewBob.horizontalOffset =
            viewBob.horizontalAmplitude * static_cast<float>(std::cos(viewBob.phase + viewBob.phaseOffset)) *
            viewBob.blend;
    }
}

} // namespace ecs
