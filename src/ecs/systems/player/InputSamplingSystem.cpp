#include "InputSamplingSystem.h"

#include "../../util/InputFrameState.h"
#include "../../components/Components.h"
#include "player/InputContextManager.h"

#include <algorithm>
#include <cmath>

namespace ecs {
namespace {

/// Recomputes the camera basis vectors from the current yaw and pitch.
void updateCameraVectors(CameraStateComponent& camera) {
    const glm::vec3 front = {std::cos(glm::radians(camera.yaw)) * std::cos(glm::radians(camera.pitch)),
                             std::sin(glm::radians(camera.pitch)),
                             std::sin(glm::radians(camera.yaw)) * std::cos(glm::radians(camera.pitch))};
    camera.front = glm::normalize(front);
    camera.right = glm::normalize(glm::cross(camera.front, glm::vec3(0.0f, 1.0f, 0.0f)));
    camera.up = glm::normalize(glm::cross(camera.right, camera.front));
}

} // namespace

void InputSamplingSystem::update(SystemContext& ctx) {
    if (!ctx.services.inputContextManager)
        return;
    auto& registry = ctx.registry;
    const auto& inputCtx = *ctx.services.inputContextManager;

    auto& frame = registry.ctxGet<InputFrameState>();

    // Context
    frame.gameplayContextActive = (inputCtx.getCurrentContext() == InputContextType::Gameplay);

    // Axes
    frame.verticalAxis = inputCtx.getAxisValue(Axis::Vertical);
    frame.horizontalAxis = inputCtx.getAxisValue(Axis::Horizontal);
    const AxisSample lookXSample = inputCtx.getAxisSample(Axis::LookX);
    const AxisSample lookYSample = inputCtx.getAxisSample(Axis::LookY);
    frame.lookX = lookXSample.value;
    frame.lookXSource = lookXSample.device;
    frame.lookY = lookYSample.value;
    frame.lookYSource = lookYSample.device;

    // Actions
    frame.jump = inputCtx.isActionTriggered(Action::Jump);
    frame.jumpDoubleTap = inputCtx.isActionDoubleTapped(Action::Jump);
    frame.sprint = inputCtx.isActionTriggered(Action::Sprint);
    frame.sprintDoubleTap = inputCtx.isActionDoubleTapped(Action::Sprint);
    frame.crouch = inputCtx.isActionTriggered(Action::Crouch);
    frame.attack = inputCtx.isActionTriggered(Action::Attack);
    frame.useItem = inputCtx.isActionTriggered(Action::UseItem);
    frame.inventory = inputCtx.isActionTriggered(Action::Inventory);
    frame.menu = inputCtx.isActionTriggered(Action::Menu);
    frame.openCommand = inputCtx.isActionTriggered(Action::OpenCommand);
    frame.toggleViewMode = inputCtx.isActionTriggered(Action::ToggleViewMode);

    // Hotbar
    for (int i = 0; i < 9; ++i) {
        const auto action = static_cast<Action>(static_cast<int>(Action::Hotbar1) + i);
        frame.hotbar[i] = inputCtx.isActionTriggered(action);
    }
    frame.hotbarScrollDelta = frame.gameplayContextActive
                                 ? static_cast<double>(inputCtx.getAxisValue(Axis::ScrollWheel))
                                 : 0.0;

    if (!frame.gameplayContextActive) {
        return;
    }

    // Apply look deltas to the local camera before PlayerIntentBuildSystem reads camera.front/right
    // and before BlockTargetSystem raycasts. Mouse deltas are normally applied per render frame and
    // cleared before the fixed tick; replay frames deliver mouse deltas through this fixed tick path.
    const float lookDeltaX =
        frame.lookXSource == InputDevice::Gamepad ? gamepadLookDelta(frame.lookX) : frame.lookX;
    const float lookDeltaY =
        frame.lookYSource == InputDevice::Gamepad ? gamepadLookDelta(frame.lookY) : frame.lookY;
    if (lookDeltaX == 0.0f && lookDeltaY == 0.0f) {
        return;
    }

    auto view = registry.view<LocalPlayerTag, CameraStateComponent>();
    for (auto e : view) {
        const auto* health = registry.registry().try_get<HealthComponent>(e);
        if (health != nullptr && health->current <= 0) {
            continue;
        }
        auto& camera = view.get<CameraStateComponent>(e);
        const float verticalSign = camera.invertY ? -1.0f : 1.0f;
        camera.yaw += lookDeltaX * camera.sensitivity;
        camera.pitch = std::clamp(camera.pitch + lookDeltaY * camera.sensitivity * verticalSign, -89.0f, 89.0f);
        updateCameraVectors(camera);
    }
}

} // namespace ecs
