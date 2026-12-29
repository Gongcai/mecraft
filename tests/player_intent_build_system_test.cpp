#include <cmath>
#include <cstdlib>
#include <iostream>

#include "../src/app/AppSettings.h"
#include "../src/ecs/GameplayRegistry.h"
#include "../src/ecs/GameplayScene.h"
#include "../src/ecs/SystemContext.h"
#include "../src/ecs/components/Components.h"
#include "../src/ecs/systems/player/InputSamplingSystem.h"
#include "../src/ecs/systems/player/PlayerIntentBuildSystem.h"
#include "../src/ecs/systems/player/PlayerRuntimeUpdateSystem.h"
#include "../src/ecs/systems/player/ViewBobSystem.h"
#include "../src/ecs/util/InputFrameState.h"
#include "../src/engine/input/InputManager.h"
#include "../src/player/ActionMap.h"
#include "../src/player/InputContextManager.h"
#include "../src/player/Inventory.h"

#include <GLFW/glfw3.h>
#include <limits>

namespace {

int fail(const char* message) {
    std::cerr << "[player_intent_build_system_test] FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

bool nearlyEqual(const float a, const float b, const float epsilon = 0.001f) {
    return std::abs(a - b) <= epsilon;
}

float expectedGamepadLookDelta(const float value) {
    const float magnitude = std::abs(value);
    const float curved = 0.25f * magnitude + 0.75f * std::pow(magnitude, 2.2f);
    return (value < 0.0f ? -curved : curved) * ecs::kGamepadLookMultiplier;
}

bool failCheck(const char* message) {
    std::cerr << "[player_intent_build_system_test] FAIL: " << message << '\n';
    return false;
}

bool testControlSettingsClampingAndPersistence() {
    app::ControlSettings raw;
    raw.mouseSensitivity = 5.0f;
    raw.fov = 30.0f;
    const app::ControlSettings highClamped = app::clampControlSettings(raw);
    if (!nearlyEqual(highClamped.mouseSensitivity, 0.50f) || !nearlyEqual(highClamped.fov, 50.0f)) {
        return failCheck("control settings must clamp sensitivity and fov to upper/lower bounds");
    }

    raw.mouseSensitivity = 0.001f;
    raw.fov = 140.0f;
    raw.invertY = true;
    raw.viewBobbing = false;
    raw.toggleSprint = true;
    raw.toggleCrouch = true;
    const app::ControlSettings lowClamped = app::clampControlSettings(raw);
    if (!nearlyEqual(lowClamped.mouseSensitivity, 0.02f) || !nearlyEqual(lowClamped.fov, 110.0f) ||
        !lowClamped.invertY || lowClamped.viewBobbing || !lowClamped.toggleSprint || !lowClamped.toggleCrouch) {
        return failCheck("control settings must clamp numeric ranges and preserve boolean flags");
    }

    raw.mouseSensitivity = std::numeric_limits<float>::quiet_NaN();
    raw.fov = std::numeric_limits<float>::infinity();
    const app::ControlSettings finiteClamped = app::clampControlSettings(raw);
    if (!nearlyEqual(finiteClamped.mouseSensitivity, 0.1f) || !nearlyEqual(finiteClamped.fov, 75.0f)) {
        return failCheck("non-finite control settings must fall back to finite defaults");
    }

    const app::ControlSettings loaded = app::loadControlSettings();
    if (loaded.mouseSensitivity < 0.02f || loaded.mouseSensitivity > 0.50f || loaded.fov < 50.0f || loaded.fov > 110.0f) {
        return failCheck("loadControlSettings must return clamped numeric values");
    }
    const app::AppSettingsData allSettings = app::loadSettings();
    if (!nearlyEqual(allSettings.controlSettings.mouseSensitivity, loaded.mouseSensitivity) ||
        !nearlyEqual(allSettings.controlSettings.fov, loaded.fov)) {
        return failCheck("loadSettings must expose the same control settings as loadControlSettings");
    }
    return true;
}

bool testInvertYFixedTickLook() {
    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    ecs::SystemContext ctx{registry, services};
    registry.ctxSet<ecs::InputFrameState>();

    const auto entity = registry.create();
    registry.emplace<ecs::LocalPlayerTag>(entity);
    auto& camera = registry.emplace<ecs::CameraStateComponent>(entity);
    camera.sensitivity = 0.1f;
    camera.pitch = 0.0f;
    camera.invertY = false;

    ActionMap actionMap;
    actionMap.bindAxisKey(Axis::LookY, GLFW_KEY_UP, GLFW_KEY_DOWN, InputContextType::Gameplay);
    InputManager input;
    InputContextManager contextManager(actionMap, input);
    services.inputContextManager = &contextManager;

    input.injectKeyEvent(GLFW_KEY_UP, GLFW_PRESS);
    input.updateWithTimestamp(1.0);

    ecs::InputSamplingSystem samplingSystem;
    samplingSystem.update(ctx);
    const float normalPitch = camera.pitch;
    if (!(normalPitch > 0.0f)) {
        return failCheck("non-inverted vertical look must apply positive axis pitch delta");
    }

    camera.pitch = 0.0f;
    camera.invertY = true;
    samplingSystem.update(ctx);
    if (!nearlyEqual(camera.pitch, -normalPitch, 0.0005f)) {
        return failCheck("invertY must flip vertical pitch sign by exact opposite magnitude without double inversion");
    }
    return true;
}

bool testToggleModesAndControlSettingsSync() {
    ecs::GameplayScene scene;
    auto& registry = scene.registry();
    registry.ctxSet<ecs::InputFrameState>();

    const entt::entity playerEntity = registry.create();
    registry.emplace<ecs::LocalPlayerTag>(playerEntity);
    registry.emplace<ecs::MoveIntentComponent>(playerEntity);
    registry.emplace<ecs::LookIntentComponent>(playerEntity);
    registry.emplace<ecs::HotbarIntentComponent>(playerEntity);
    registry.emplace<ecs::BlockActionIntentComponent>(playerEntity);
    auto& cameraComp = registry.emplace<ecs::CameraStateComponent>(playerEntity);
    cameraComp.front = glm::vec3(0.0f, 0.0f, -1.0f);
    cameraComp.right = glm::vec3(1.0f, 0.0f, 0.0f);
    registry.emplace<ecs::CameraInterpolationComponent>(playerEntity);
    registry.emplace<ecs::SprintFovComponent>(playerEntity);
    registry.emplace<ecs::ViewBobComponent>(playerEntity);
    registry.emplace<ecs::PhysicsBodyComponent>(playerEntity);

    app::ControlSettings settings;
    settings.mouseSensitivity = 0.25f;
    settings.fov = 108.0f;
    settings.invertY = true;
    settings.viewBobbing = false;
    settings.toggleSprint = true;
    settings.toggleCrouch = true;
    scene.applyControlSettings(settings);

    const auto& camera = registry.get<ecs::CameraStateComponent>(playerEntity);
    const auto& cameraInterpolation = registry.get<ecs::CameraInterpolationComponent>(playerEntity);
    const auto& sprintFov = registry.get<ecs::SprintFovComponent>(playerEntity);
    auto& viewBob = registry.get<ecs::ViewBobComponent>(playerEntity);
    const auto* control = registry.try_get<ecs::PlayerControlSettingsComponent>(playerEntity);
    if (!nearlyEqual(camera.sensitivity, 0.25f) || !nearlyEqual(camera.fov, 108.0f) ||
        !nearlyEqual(cameraInterpolation.previousFov, 108.0f) || !camera.invertY ||
        !nearlyEqual(sprintFov.walkFov, 108.0f) || !nearlyEqual(sprintFov.sprintFov, 116.0f) || viewBob.enabled ||
        control == nullptr || !control->toggleSprint || !control->toggleCrouch) {
        return failCheck("applyControlSettings must update camera, sprintFov (capped at 120), and viewBob.enabled");
    }

    ecs::SystemContext ctx{registry, scene.services()};
    ctx.dt = 1.0f / 60.0f;
    ecs::PlayerIntentBuildSystem intentSystem;
    ecs::ViewBobSystem bobSystem;
    auto& frame = registry.ctxGet<ecs::InputFrameState>();

    // Disable bobbing while moving on the ground must fade blend smoothly instead of snapping to zero.
    viewBob.blend = 0.8f;
    registry.get<ecs::PhysicsBodyComponent>(playerEntity).body.velocity = glm::vec3(4.0f, 0.0f, 0.0f);
    registry.get<ecs::PhysicsBodyComponent>(playerEntity).body.isGrounded = true;
    bobSystem.update(ctx);
    const float blendAfterOneStep = viewBob.blend;
    if (!(blendAfterOneStep > 0.0f && blendAfterOneStep < 0.8f)) {
        return failCheck("disabling viewBobbing must fade blend smoothly from its current value");
    }
    for (int i = 0; i < 240; ++i) {
        bobSystem.update(ctx);
    }
    if (viewBob.blend > 0.001f) {
        return failCheck("view bob blend must converge to zero when viewBobbing is disabled");
    }

    // Enable toggleCrouch and toggleSprint from clean state for deterministic latch testing.
    settings.viewBobbing = true;
    settings.fov = 115.0f;
    scene.applyControlSettings(settings);
    if (!nearlyEqual(camera.fov, 110.0f) || !nearlyEqual(sprintFov.walkFov, 110.0f) ||
        !nearlyEqual(sprintFov.sprintFov, 118.0f)) {
        return failCheck("applyControlSettings must clamp fov to 110 so sprintFov = min(120, fov + 8) stays 118");
    }
    settings.fov = 100.0f;
    scene.applyControlSettings(settings);
    if (!nearlyEqual(sprintFov.sprintFov, 108.0f)) {
        return failCheck("sprintFov must equal fov + 8 below the 120 cap");
    }

    auto& move = registry.get<ecs::MoveIntentComponent>(playerEntity);
    frame = {};
    frame.gameplayContextActive = true;
    frame.verticalAxis = 1.0f;
    frame.crouch = true;
    intentSystem.update(ctx);
    if (!move.wantsCrouch || move.wantsSprint) {
        return failCheck("toggleCrouch rising edge must latch crouch and block sprint");
    }
    frame.crouch = false;
    intentSystem.update(ctx);
    if (!move.wantsCrouch) {
        return failCheck("toggleCrouch latch must persist after crouch key release");
    }
    frame.crouch = true;
    intentSystem.update(ctx);
    if (move.wantsCrouch) {
        return failCheck("second toggleCrouch press edge must toggle crouch off");
    }
    frame.crouch = false;
    intentSystem.update(ctx);
    if (move.wantsCrouch) {
        return failCheck("toggleCrouch must stay off after release");
    }

    // Toggle sprint on with a press edge, release key -> stays on, press again -> turns off.
    frame.sprint = true;
    intentSystem.update(ctx);
    if (!move.wantsSprint) {
        return failCheck("toggleSprint rising edge must enable sprint while moving forward");
    }
    frame.sprint = false;
    intentSystem.update(ctx);
    if (!move.wantsSprint) {
        return failCheck("toggleSprint latch must persist after sprint key release");
    }
    frame.sprint = true;
    intentSystem.update(ctx);
    if (move.wantsSprint) {
        return failCheck("second toggleSprint press edge must disable sprint");
    }

    // Latch sprint again and verify crouching clears the latch permanently.
    frame.sprint = false;
    intentSystem.update(ctx);
    frame.sprint = true;
    intentSystem.update(ctx);
    if (!move.wantsSprint) {
        return failCheck("toggleSprint should re-latch on a fresh press edge");
    }
    frame.sprint = false;
    frame.crouch = true;
    intentSystem.update(ctx);
    if (move.wantsSprint || !move.wantsCrouch) {
        return failCheck("crouching must clear a latched toggle sprint");
    }
    frame.crouch = false;
    intentSystem.update(ctx);
    if (move.wantsSprint) {
        return failCheck("toggleSprint must stay cleared after crouch is released");
    }

    // Toggle the latched crouch back off so crouching no longer blocks sprinting.
    frame.crouch = true;
    intentSystem.update(ctx);
    frame.crouch = false;
    intentSystem.update(ctx);
    if (move.wantsCrouch) {
        return failCheck("toggleCrouch second press must release crouch latch before forward-stop check");
    }

    // Latch sprint once more and verify stopping forward input clears it.
    frame.sprint = true;
    intentSystem.update(ctx);
    frame.sprint = false;
    intentSystem.update(ctx);
    if (!move.wantsSprint) {
        return failCheck("toggleSprint latch must be active before forward-stop check");
    }
    frame.verticalAxis = 0.0f;
    intentSystem.update(ctx);
    if (move.wantsSprint) {
        return failCheck("stopping forward input must clear latched toggle sprint");
    }
    frame.verticalAxis = 1.0f;
    intentSystem.update(ctx);
    if (move.wantsSprint) {
        return failCheck("restoring forward input alone must not re-enable cleared toggle sprint");
    }

    // Switching back to hold mode must clear active toggle latches so neither sprint nor crouch sticks.
    frame.crouch = true;
    intentSystem.update(ctx);
    frame.crouch = false;
    intentSystem.update(ctx);
    if (!move.wantsCrouch) {
        return failCheck("toggleCrouch should latch on before switching modes");
    }
    settings.toggleSprint = false;
    settings.toggleCrouch = false;
    scene.applyControlSettings(settings);
    intentSystem.update(ctx);
    if (move.wantsCrouch || move.wantsSprint) {
        return failCheck("switching toggle modes off must clear active latches");
    }
    frame.sprint = true;
    intentSystem.update(ctx);
    if (!move.wantsSprint) {
        return failCheck("hold-to-sprint must still work after leaving toggleSprint mode");
    }
    frame.sprint = false;
    intentSystem.update(ctx);
    if (move.wantsSprint) {
        return failCheck("releasing sprint in hold mode must stop sprinting immediately");
    }

    // Inactive gameplay context must clear toggle latches and block intents.
    settings.toggleSprint = true;
    settings.toggleCrouch = true;
    scene.applyControlSettings(settings);
    frame.gameplayContextActive = true;
    frame.sprint = true;
    frame.crouch = true;
    frame.verticalAxis = 1.0f;
    intentSystem.update(ctx);
    frame.gameplayContextActive = false;
    intentSystem.update(ctx);
    if (move.wantsSprint || move.wantsCrouch) {
        return failCheck("leaving gameplay context must clear toggle intents and latches");
    }
    return true;
}

} // namespace

int main() {
    ecs::GameplayRegistry registry;
    ecs::GameplayServices services;
    ecs::SystemContext ctx{registry, services};
    ecs::PlayerIntentBuildSystem system;
    ecs::PlayerRuntimeUpdateSystem runtimeSystem;
    auto& frame = registry.ctxSet<ecs::InputFrameState>();

    const auto entity = registry.create();
    registry.emplace<ecs::LocalPlayerTag>(entity);
    registry.emplace<ecs::MoveIntentComponent>(entity);
    registry.emplace<ecs::LookIntentComponent>(entity);
    registry.emplace<ecs::HotbarIntentComponent>(entity);
    registry.emplace<ecs::BlockActionIntentComponent>(entity);
    registry.emplace<ecs::InventoryComponent>(entity);
    auto& physics = registry.emplace<ecs::PhysicsBodyComponent>(entity);
    auto& camera = registry.emplace<ecs::CameraStateComponent>(entity);

    camera.front = glm::vec3(0.0f, 0.0f, -1.0f);
    camera.right = glm::vec3(1.0f, 0.0f, 0.0f);

    // Basic forward movement and non-sprint actions.
    frame.verticalAxis = 1.0f;
    frame.jump = true;
    frame.jumpDoubleTap = true;
    frame.sprint = true;
    frame.crouch = false;
    frame.lookX = 3.5f;
    frame.lookY = -1.25f;
    frame.lookXSource = InputDevice::Mouse;
    frame.lookYSource = InputDevice::Mouse;
    frame.attack = true;
    frame.useItem = true;
    frame.hotbar[2] = true;
    frame.hotbarScrollDelta = -1.0;
    frame.gameplayContextActive = true;

    system.update(ctx);

    const auto& move = registry.get<ecs::MoveIntentComponent>(entity);
    const auto& look = registry.get<ecs::LookIntentComponent>(entity);
    const auto& hotbar = registry.get<ecs::HotbarIntentComponent>(entity);
    const auto& block = registry.get<ecs::BlockActionIntentComponent>(entity);

    if (!nearlyEqual(move.move.x, 0.0f) || !nearlyEqual(move.move.y, -1.0f)) {
        return fail("forward input should be converted into world-space movement");
    }
    if (!move.wantsJump || !move.wantsSprint || move.wantsCrouch) {
        return fail("basic movement actions should propagate into move intent");
    }
    if (!move.toggleFlightMode) {
        return fail("double-tap jump should request a flight mode toggle");
    }
    if (!nearlyEqual(look.deltaX, 3.5f) || !nearlyEqual(look.deltaY, -1.25f)) {
        return fail("look deltas should propagate into look intent");
    }
    if (!hotbar.slotSelected[2] || !nearlyEqual(hotbar.scrollDelta, -1.0f)) {
        return fail("hotbar actions and exact wheel delta should propagate into hotbar intent");
    }
    if (!block.wantsBreak || !block.wantsPlace) {
        return fail("block actions should propagate into block intent");
    }

    // Forward-only sprint: crouching, backward, and strafe-only input must forbid sprinting.
    frame.crouch = true;
    frame.sprint = true;
    frame.verticalAxis = 1.0f;
    frame.horizontalAxis = 0.0f;
    system.update(ctx);
    if (registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("crouching must prevent sprinting");
    }

    frame.crouch = false;
    frame.verticalAxis = -1.0f;
    system.update(ctx);
    if (registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("backward movement must not allow sprinting");
    }

    frame.verticalAxis = 0.0f;
    frame.horizontalAxis = 1.0f;
    system.update(ctx);
    if (registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("strafe-only movement must not allow sprinting");
    }

    // Double-tap W latches sprinting until forward input stops, crouches, or movement stops.
    frame = {};
    frame.gameplayContextActive = true;
    frame.verticalAxis = 1.0f;
    frame.sprint = false;
    frame.sprintDoubleTap = true;
    physics.body.velocity = glm::vec3(0.0f, 0.0f, 1.0f);
    system.update(ctx);
    if (!registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("double-tap forward input should latch sprinting");
    }

    frame.sprintDoubleTap = false;
    frame.verticalAxis = 1.0f;
    system.update(ctx);
    if (!registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("latched sprint should persist while moving forward");
    }

    physics.body.velocity = glm::vec3(0.0f, 0.0f, 0.0f);
    system.update(ctx);
    if (registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("stopping movement should clear the latched sprint");
    }

    physics.body.velocity = glm::vec3(0.0f, 0.0f, 1.0f);
    system.update(ctx);
    if (registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("cleared sprint latch must require another double-tap");
    }

    frame.verticalAxis = 0.0f;
    system.update(ctx);
    if (registry.get<ecs::MoveIntentComponent>(entity).wantsSprint) {
        return fail("stopping forward input must clear the sprint latch");
    }

    // Small mouse deltas (<= 1.5px) must remain unscaled and never be misclassified as gamepad input.
    frame = {};
    frame.gameplayContextActive = true;
    frame.lookX = 0.5f;
    frame.lookY = -1.0f;
    frame.lookXSource = InputDevice::Mouse;
    frame.lookYSource = InputDevice::Mouse;
    system.update(ctx);
    const auto& smallMouseLook = registry.get<ecs::LookIntentComponent>(entity);
    if (!nearlyEqual(smallMouseLook.deltaX, 0.5f) || !nearlyEqual(smallMouseLook.deltaY, -1.0f)) {
        return fail("small mouse look deltas must not receive gamepad scaling");
    }

    // Explicit gamepad look samples must receive the nonlinear response curve and multiplier.
    frame.lookX = 0.5f;
    frame.lookY = -0.25f;
    frame.lookXSource = InputDevice::Gamepad;
    frame.lookYSource = InputDevice::Gamepad;
    system.update(ctx);
    const auto& gamepadLook = registry.get<ecs::LookIntentComponent>(entity);
    if (!nearlyEqual(gamepadLook.deltaX, expectedGamepadLookDelta(0.5f), 0.01f) ||
        !nearlyEqual(gamepadLook.deltaY, expectedGamepadLookDelta(-0.25f), 0.01f)) {
        return fail("gamepad look deltas must use the nonlinear response curve and gamepad multiplier");
    }
    if (std::abs(gamepadLook.deltaX) >= std::abs(0.5f * ecs::kGamepadLookMultiplier)) {
        return fail("gamepad response curve must reduce mid-stick deflection sensitivity");
    }

    // Fractional mouse wheel deltas accumulate into discrete hotbar steps and preserve the remainder.
    frame = {};
    frame.gameplayContextActive = true;
    frame.verticalAxis = 1.0f;
    frame.hotbarScrollDelta = 0.4;
    system.update(ctx);
    runtimeSystem.update(ctx);
    auto& inventory = registry.get<ecs::InventoryComponent>(entity);
    auto& hotbarState = registry.get<ecs::HotbarIntentComponent>(entity);
    if (inventory.selectedHotbarSlot != 0 || !nearlyEqual(hotbarState.scrollAccumulator, 0.4f, 0.005f)) {
        return fail("sub-step scroll deltas must accumulate without changing the hotbar slot");
    }

    frame.hotbarScrollDelta = 0.7;
    system.update(ctx);
    runtimeSystem.update(ctx);
    if (inventory.selectedHotbarSlot != Inventory::HOTBAR_SIZE - 1 ||
        !nearlyEqual(hotbarState.scrollAccumulator, 0.1f, 0.005f)) {
        return fail("accumulated positive scroll should step to the previous slot and keep the remainder");
    }

    frame.hotbarScrollDelta = -2.3;
    system.update(ctx);
    runtimeSystem.update(ctx);
    if (inventory.selectedHotbarSlot != 1 || !nearlyEqual(hotbarState.scrollAccumulator, -0.2f, 0.005f)) {
        return fail("negative scroll should step forward and keep the fractional remainder");
    }

    frame = {};
    frame.gameplayContextActive = false;
    system.update(ctx);

    const auto& clearedMove = registry.get<ecs::MoveIntentComponent>(entity);
    const auto& clearedHotbar = registry.get<ecs::HotbarIntentComponent>(entity);
    if (clearedMove.toggleFlightMode || clearedMove.wantsJump || clearedMove.wantsCrouch || clearedMove.wantsSprint) {
        return fail("move intent should clear when gameplay context is inactive");
    }
    if (clearedHotbar.scrollDelta != 0.0f || clearedHotbar.scrollAccumulator != 0.0f) {
        return fail("hotbar scroll state should clear when gameplay context is inactive");
    }

    if (!testControlSettingsClampingAndPersistence() || !testInvertYFixedTickLook() ||
        !testToggleModesAndControlSettingsSync()) {
        return EXIT_FAILURE;
    }

    std::cout << "[player_intent_build_system_test] PASS\n";
    return EXIT_SUCCESS;
}
