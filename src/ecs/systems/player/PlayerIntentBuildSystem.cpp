#include "PlayerIntentBuildSystem.h"

#include "../../util/InputFrameState.h"
#include "../../components/Components.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>

namespace ecs {

void PlayerIntentBuildSystem::update(SystemContext& ctx) {
    auto& registry = ctx.registry;
    InputFrameState& frame = registry.ctxGet<InputFrameState>();

    auto view = registry.view<LocalPlayerTag, MoveIntentComponent, LookIntentComponent, HotbarIntentComponent,
                              BlockActionIntentComponent, CameraStateComponent>();

    if (!frame.gameplayContextActive) {
        frame.sprintLatched = false;
        frame.blockInteractionConsumedUseItem = false;
        for (auto e : view) {
            auto& move = view.get<MoveIntentComponent>(e);
            auto& look = view.get<LookIntentComponent>(e);
            auto& hotbar = view.get<HotbarIntentComponent>(e);
            auto& block = view.get<BlockActionIntentComponent>(e);

            move = {};
            look = {};
            hotbar = {};
            block = {};

            if (auto* control = registry.try_get<PlayerControlSettingsComponent>(e)) {
                control->sprintToggleLatched = false;
                control->crouchToggleLatched = false;
                control->prevSprintInput = frame.sprint;
                control->prevCrouchInput = frame.crouch;
            }
        }
        return;
    }

    const bool forwardInput = frame.verticalAxis > 0.1f;
    const bool blockInteractionConsumedUseItem = frame.blockInteractionConsumedUseItem;
    frame.blockInteractionConsumedUseItem = false;

    for (auto e : view) {
        auto* control = registry.try_get<PlayerControlSettingsComponent>(e);
        if (const auto* health = registry.registry().try_get<HealthComponent>(e);
            health != nullptr && health->current <= 0) {
            auto& move = view.get<MoveIntentComponent>(e);
            auto& look = view.get<LookIntentComponent>(e);
            auto& hotbar = view.get<HotbarIntentComponent>(e);
            auto& block = view.get<BlockActionIntentComponent>(e);

            move = {};
            look = {};
            hotbar = {};
            block = {};
            frame.sprintLatched = false;
            if (control != nullptr) {
                control->sprintToggleLatched = false;
                control->crouchToggleLatched = false;
                control->prevSprintInput = frame.sprint;
                control->prevCrouchInput = frame.crouch;
            }
            continue;
        }

        const auto& camera = view.get<CameraStateComponent>(e);
        auto& move = view.get<MoveIntentComponent>(e);
        auto& look = view.get<LookIntentComponent>(e);
        auto& hotbar = view.get<HotbarIntentComponent>(e);
        auto& block = view.get<BlockActionIntentComponent>(e);

        glm::vec3 front = camera.front;
        glm::vec3 right = camera.right;
        front.y = 0.0f;
        right.y = 0.0f;
        if (glm::length(front) > 0.001f) {
            front = glm::normalize(front);
        }
        if (glm::length(right) > 0.001f) {
            right = glm::normalize(right);
        }

        glm::vec3 wishDir = frame.verticalAxis * front + frame.horizontalAxis * right;
        if (glm::length(wishDir) > 0.001f) {
            wishDir = glm::normalize(wishDir);
        }

        const bool toggleSprintMode = control != nullptr && control->toggleSprint;
        const bool toggleCrouchMode = control != nullptr && control->toggleCrouch;
        bool crouching = frame.crouch;
        bool sprintToggleActive = false;

        if (control != nullptr) {
            const bool sprintRisingEdge = frame.sprint && !control->prevSprintInput;
            const bool crouchRisingEdge = frame.crouch && !control->prevCrouchInput;

            if (toggleCrouchMode) {
                if (crouchRisingEdge) {
                    control->crouchToggleLatched = !control->crouchToggleLatched;
                }
                crouching = control->crouchToggleLatched;
            } else {
                // Clear latched crouch outside toggle mode so switching modes never sticks crouch on.
                control->crouchToggleLatched = false;
            }

            if (toggleSprintMode) {
                // Toggle-sprint latches on a sprint press edge and releases on forward release or crouch.
                if (!forwardInput || crouching) {
                    control->sprintToggleLatched = false;
                } else if (sprintRisingEdge) {
                    control->sprintToggleLatched = !control->sprintToggleLatched;
                }
                frame.sprintLatched = false;
                sprintToggleActive = control->sprintToggleLatched;
            } else {
                // Clear latched sprint outside toggle mode so hold-to-sprint owns sprint state cleanly.
                control->sprintToggleLatched = false;
            }

            control->prevSprintInput = frame.sprint;
            control->prevCrouchInput = frame.crouch;
        }

        const bool sprintAllowed = forwardInput && !crouching;

        // Double-tap W (or the bound Sprint double-tap) latches sprinting until forward input stops,
        // the player crouches, or the player stops moving. Active only when toggle-sprint is disabled.
        if (!toggleSprintMode) {
            if (!sprintAllowed) {
                frame.sprintLatched = false;
            }
            if (frame.sprintDoubleTap && sprintAllowed) {
                frame.sprintLatched = true;
            }
            if (frame.sprintLatched && !frame.sprintDoubleTap) {
                const auto* physicsBody = registry.registry().try_get<PhysicsBodyComponent>(e);
                if (physicsBody != nullptr) {
                    const float horizontalSpeed =
                        glm::length(glm::vec2(physicsBody->body.velocity.x, physicsBody->body.velocity.z));
                    if (horizontalSpeed <= 0.25f) {
                        frame.sprintLatched = false;
                    }
                }
            }
        }

        move.move = glm::vec2(wishDir.x, wishDir.z);
        move.wantsJump = frame.jump;
        move.wantsSprint = sprintAllowed && (toggleSprintMode ? sprintToggleActive : (frame.sprint || frame.sprintLatched));
        move.wantsCrouch = crouching;
        move.toggleFlightMode = frame.jumpDoubleTap;

        // Scale normalized gamepad analog stick deltas [-1, 1] into pixel-equivalent look units while leaving
        // mouse pixel deltas unscaled regardless of magnitude. Gamepad input receives a nonlinear response curve
        // so fine aiming near the stick center stays precise and full deflection turns briskly.
        look.deltaX = frame.lookXSource == InputDevice::Gamepad ? gamepadLookDelta(frame.lookX) : frame.lookX;
        look.deltaY = frame.lookYSource == InputDevice::Gamepad ? gamepadLookDelta(frame.lookY) : frame.lookY;

        for (int i = 0; i < 9; ++i) {
            hotbar.slotSelected[i] = frame.hotbar[i];
        }
        hotbar.scrollDelta = static_cast<float>(frame.hotbarScrollDelta);

        block.wantsBreak = frame.attack;
        block.wantsPlace = frame.useItem && !blockInteractionConsumedUseItem;
    }
}

} // namespace ecs
