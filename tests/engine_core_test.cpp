#include "engine/camera/Camera.h"
#include "engine/input/InputManager.h"
#include "engine/platform/Time.h"
#include "engine/platform/Window.h"
#include "engine/registry/IdRegistry.h"
#include "engine/registry/NamespacedId.h"
#include "player/ActionMap.h"
#include "player/InputContextManager.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>

namespace {

[[noreturn]] void fail(const char* message) {
    std::fprintf(stderr, "[engine_core_test] FAIL: %s\n", message);
    std::abort();
}

void require(const bool condition, const char* message) {
    if (!condition) {
        fail(message);
    }
}

bool isFiniteVec3(const glm::vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

void testCameraValidationAndDegeneracy() {
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // Extreme constructor pitch must clamp instead of producing NaN basis vectors.
    const Camera straightUp({1.0f, 2.0f, 3.0f}, -90.0f, 90.0f);
    require(straightUp.getPitch() <= Camera::kMaxPitchDegrees, "constructor must clamp pitch <= 89");
    require(isFiniteVec3(straightUp.getFront()) && isFiniteVec3(straightUp.getRight()) &&
                isFiniteVec3(straightUp.getUp()),
            "constructor must produce finite orthonormal basis at pitch=90");

    Camera cam;
    require(cam.setFOV(90.0f) && std::abs(cam.getFOV() - 90.0f) < 1.0e-5f, "valid FOV must be accepted");
    require(!cam.setFOV(nan) && !cam.setFOV(0.0f) && !cam.setFOV(180.0f),
            "NaN and out-of-range FOV must be rejected");
    require(std::abs(cam.getFOV() - 90.0f) < 1.0e-5f, "rejected FOV must preserve previous value");

    require(!cam.setNear(nan) && !cam.setNear(0.0f) && !cam.setNear(-1.0f) && !cam.setNear(cam.getFar()),
            "invalid near plane must be rejected");
    require(cam.setNear(0.25f) && std::abs(cam.getNear() - 0.25f) < 1.0e-5f, "valid near plane must be accepted");

    require(!cam.setFar(nan) && !cam.setFar(cam.getNear()), "invalid far plane must be rejected");
    require(cam.setFar(1000.0f) && std::abs(cam.getFar() - 1000.0f) < 1.0e-5f, "valid far plane must be accepted");

    require(!cam.setSensitivity(nan) && !cam.setSensitivity(0.0f) && !cam.setSensitivity(-0.5f),
            "invalid sensitivity must be rejected");
    require(cam.setSensitivity(0.2f) && std::abs(cam.getSensitivity() - 0.2f) < 1.0e-5f,
            "valid sensitivity must be accepted");

    require(!cam.tryGetProjectionMatrix(0.0f).has_value(), "aspect=0 must fail projection creation");
    require(!cam.tryGetProjectionMatrix(-1.0f).has_value(), "negative aspect must fail projection creation");
    require(!cam.tryGetProjectionMatrix(nan).has_value(), "NaN aspect must fail projection creation");
    require(cam.tryGetProjectionMatrix(16.0f / 9.0f).has_value(), "positive aspect must produce projection matrix");

    cam.setPosition({4.0f, 5.0f, 6.0f});
    cam.setPosition({nan, 0.0f, 0.0f});
    require(cam.getPosition() == glm::vec3(4.0f, 5.0f, 6.0f), "non-finite position must be rejected");

    const CameraRay ray = cam.getViewRay();
    require(ray.origin == cam.getPosition() && ray.direction == cam.getFront(), "getViewRay must match camera pose");
}

void testWindowNullSafety() {
    Window window;
    require(window.getHandle() == nullptr, "default Window handle must be null");
    require(window.shouldClose(), "uninitialized Window should report shouldClose() == true");
    require(window.getWidth() == 0 && window.getHeight() == 0, "uninitialized Window dimensions must be zero");
    require(window.getAspectRatio() == 0.0f, "uninitialized Window aspect ratio must be 0.0f");
    require(!window.isFullscreen(), "uninitialized Window must not report fullscreen");
    require(!window.fullscreenControlAvailable(), "uninitialized Window must not report fullscreen control");
    require(!window.setFullscreen(true), "setFullscreen on uninitialized Window must fail cleanly");
    window.setTitle("safe_when_null");
    window.pollEvents();
    window.destroy();
}

void testTimeEncapsulationAndValidation() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    Time::init();
    require(Time::getFrameIndex() == 0u, "Time::init must reset frameIndex");
    require(Time::beginFrame() == 1u && Time::getFrameIndex() == 1u, "beginFrame must increment frameIndex");

    Time::setTimeSpeed(2.5);
    require(std::abs(Time::getTimeSpeed() - 2.5) < 1.0e-9, "valid time speed must be stored");
    Time::setTimeSpeed(-1.0);
    require(Time::getTimeSpeed() == 0.0, "negative time speed must clamp to 0.0");
    Time::setTimeSpeed(nan);
    require(Time::getTimeSpeed() == 0.0, "NaN time speed must clamp to 0.0");

    Time::advanceGameTime(0.05);
    require(std::abs(Time::getDeltaTime() - 0.05) < 1.0e-9 && std::abs(Time::getGameTime() - 0.05) < 1.0e-9,
            "advanceGameTime must update deltaTime and gameTime");
    Time::advanceGameTime(nan);
    require(Time::getDeltaTime() == 0.0 && std::abs(Time::getGameTime() - 0.05) < 1.0e-9,
            "NaN advanceGameTime must clear deltaTime without corrupting gameTime");
}

void testNamespacedIdAndIdRegistry() {
    const NamespacedId defaultId;
    require(defaultId.empty() && !defaultId.isValid() && defaultId.full().empty(),
            "default NamespacedId must be empty and invalid");

    require(!NamespacedId::tryParse("").has_value(), "tryParse must reject empty string");
    require(!NamespacedId::tryParse(":stone").has_value(), "tryParse must reject empty namespace");
    require(!NamespacedId::tryParse("minecraft:").has_value(), "tryParse must reject empty path");
    require(!NamespacedId::tryParse("a:b:c").has_value(), "tryParse must reject multiple colons");

    const auto parsedDefault = NamespacedId::tryParse("stone");
    require(parsedDefault.has_value() && parsedDefault->namespaceStr() == "minecraft" &&
                parsedDefault->path() == "stone",
            "tryParse without colon must apply default namespace");

    const auto parsedCustom = NamespacedId::tryParse("mecraft:copper_wire");
    require(parsedCustom.has_value() && parsedCustom->full() == "mecraft:copper_wire",
            "tryParse with namespace must preserve both components");

    // Registry without reserved null slot (index 0 is a valid registered entry, distinct from std::nullopt).
    IdRegistry denseRegistry(false);
    const NamespacedId air("minecraft", "air");
    const NamespacedId stone("minecraft", "stone");
    require(!denseRegistry.tryGetRuntimeId(air).has_value(), "missing ID must return std::nullopt, not 0");
    require(denseRegistry.tryGetNamespacedId(0) == nullptr, "empty registry must return nullptr for slot 0");

    const auto airId = denseRegistry.tryRegisterId(air);
    const auto stoneId = denseRegistry.tryRegisterId(stone);
    require(airId.has_value() && *airId == 0u, "first entry in dense registry should receive RuntimeId 0");
    require(stoneId.has_value() && *stoneId == 1u, "second entry should receive RuntimeId 1");
    require(denseRegistry.tryGetRuntimeId(air) == std::optional<RuntimeId>(0u),
            "tryGetRuntimeId must distinguish registered 0 from missing");
    require(denseRegistry.tryGetNamespacedId(99u) == nullptr, "out-of-range RuntimeId must return nullptr");
    require(!denseRegistry.tryRegisterId(NamespacedId{}).has_value(), "invalid NamespacedId must be rejected");

    // Registry with reserved null slot (slot 0 stays empty, first entry gets 1).
    IdRegistry reservedRegistry(true);
    require(reservedRegistry.tryGetNamespacedId(RUNTIME_ID_NULL) == nullptr,
            "reserved null slot must resolve to nullptr");
    const auto firstValid = reservedRegistry.tryRegisterId(stone);
    require(firstValid.has_value() && *firstValid == 1u, "first entry in reserved registry must start at 1");
}

void testInputManagerEdgeLatchDoubleTapAndSubpixelDelta() {
    InputManager input;

    // 1. Sub-pixel mouse movement (< 1.5px) must be preserved, never swallowed.
    input.injectCursorPosition(100.0, 200.0); // baseline first sample
    input.injectCursorPosition(100.25, 199.5);
    input.updateWithTimestamp(1.0);
    require(std::abs(input.snapshot().mouseDelta.x - 0.25f) < 1.0e-5f &&
                std::abs(input.snapshot().mouseDelta.y - (-0.5f)) < 1.0e-5f,
            "sub-pixel mouse delta must not be zeroed by a dead zone");

    // 2. Intra-frame press + release must preserve both edge pulses.
    input.injectKeyEvent(GLFW_KEY_E, GLFW_PRESS);
    input.injectKeyEvent(GLFW_KEY_E, GLFW_RELEASE);
    input.updateWithTimestamp(2.0);
    require(input.snapshot().isKeyJustPressed(GLFW_KEY_E), "intra-frame press+release must report justPressed");
    require(input.snapshot().isKeyJustReleased(GLFW_KEY_E), "intra-frame press+release must report justReleased");
    require(!input.snapshot().isKeyHeld(GLFW_KEY_E), "released key must not report held");

    // 3. Double-tap must trigger on the 2nd press, NOT re-trigger on a rapid 3rd press, and trigger again on the 4th.
    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_PRESS);
    input.updateWithTimestamp(10.00);
    require(!input.snapshot().isKeyDoubleTapped(GLFW_KEY_SPACE), "1st press must not double-tap");

    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_RELEASE);
    input.updateWithTimestamp(10.05);

    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_PRESS);
    input.updateWithTimestamp(10.10);
    require(input.snapshot().isKeyDoubleTapped(GLFW_KEY_SPACE), "2nd rapid press must trigger double-tap");

    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_RELEASE);
    input.updateWithTimestamp(10.15);

    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_PRESS);
    input.updateWithTimestamp(10.20);
    require(!input.snapshot().isKeyDoubleTapped(GLFW_KEY_SPACE), "3rd rapid press must not re-fire double-tap");

    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_RELEASE);
    input.updateWithTimestamp(10.25);

    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_PRESS);
    input.updateWithTimestamp(10.30);
    require(input.snapshot().isKeyDoubleTapped(GLFW_KEY_SPACE), "4th rapid press must trigger next double-tap");
}

void testInputReplayRoundTrip() {
    const std::filesystem::path replayPath =
        std::filesystem::temp_directory_path() / "mecraft_engine_core_test_replay.json";
    std::error_code ec;
    std::filesystem::remove(replayPath, ec);

    {
        InputManager recorder;
        require(recorder.configureInputRecording(replayPath), "configureInputRecording must succeed");
        recorder.setInputReplayActive(true);

        recorder.injectCursorPosition(10.0, 20.0);
        recorder.injectCursorPosition(10.5, 21.25);
        recorder.injectKeyEvent(GLFW_KEY_W, GLFW_PRESS);
        recorder.injectScrollOffset(1.0);
        recorder.injectCharCodepoint('A');
        recorder.beginUIDragItem(42, 7, 3);
        recorder.updateWithTimestamp(1.0);

        recorder.setInputReplayActive(false);
        recorder.shutdownInputReplay();
    }

    {
        InputManager player;
        require(player.configureInputPlayback(replayPath), "configureInputPlayback must load recorded file");
        player.setInputReplayActive(true);
        player.updateWithTimestamp(2.0);

        const InputSnapshot& snap = player.snapshot();
        require(snap.isKeyHeld(GLFW_KEY_W) && snap.isKeyJustPressed(GLFW_KEY_W),
                "replayed key state must match recording");
        require(std::abs(snap.mouseDelta.x - 0.5f) < 1.0e-5f && std::abs(snap.mouseDelta.y - 1.25f) < 1.0e-5f,
                "replayed sub-pixel mouse delta must match recording");
        require(std::abs(snap.scrollDelta - 1.0) < 1.0e-9, "replayed scroll delta must match recording");
        require(snap.typedCharCount == 1u && snap.typedChars[0] == 'A', "replayed typed chars must match recording");
        require(snap.draggedItem.active && snap.draggedItem.itemId == 42 && snap.draggedItem.count == 7 &&
                    snap.draggedItem.sourceSlot == 3,
                "replayed drag payload must match recording");
        require(player.isInputPlaybackFinished(), "single-frame replay should finish after 1 update");
    }

    std::filesystem::remove(replayPath, ec);
}

void testInputContextBlockingAndHeldSemantics() {
    ActionMap actionMap;
    actionMap.bindKey(Action::Jump, GLFW_KEY_SPACE, TriggerType::Pressed, InputContextType::Gameplay);
    actionMap.bindAxisKey(Axis::Vertical, GLFW_KEY_W, GLFW_KEY_S, InputContextType::Gameplay);
    actionMap.bindNativeAxis(Axis::LookX, NativeAxis::MouseX, InputContextType::Gameplay);
    actionMap.bindKey(Action::Inventory, GLFW_KEY_E, TriggerType::Pressed, InputContextType::UI);

    InputManager input;
    InputContextManager context(actionMap, input);

    // Frame 1: Space pressed -> both triggered and held in Gameplay.
    input.injectCursorPosition(50.0, 50.0);
    input.injectCursorPosition(50.75, 50.0);
    input.injectKeyEvent(GLFW_KEY_SPACE, GLFW_PRESS);
    input.injectKeyEvent(GLFW_KEY_W, GLFW_PRESS);
    input.updateWithTimestamp(1.0);
    require(context.isActionTriggered(Action::Jump), "Pressed binding should trigger on press frame");
    require(context.isActionHeld(Action::Jump), "isActionHeld should be true while key is held");
    require(context.getAxisValue(Axis::Vertical) > 0.5f, "Gameplay axis should be active");
    const AxisSample lookSample = context.getAxisSample(Axis::LookX);
    require(std::abs(lookSample.value - 0.75f) < 1.0e-5f && lookSample.device == InputDevice::Mouse,
            "LookX axis sample must preserve Mouse source device for sub-pixel deltas");

    // Frame 2: Space still held (no new press) -> isActionTriggered is false, but isActionHeld remains true!
    input.updateWithTimestamp(1.1);
    require(!context.isActionTriggered(Action::Jump), "Pressed binding must not re-trigger on held frame");
    require(context.isActionHeld(Action::Jump), "isActionHeld must remain true even when binding TriggerType=Pressed");

    // Push modal UI context: Gameplay actions & axes must be blocked, UI actions remain active.
    context.pushContext(InputContextType::UI);
    require(!context.isActionHeld(Action::Jump), "UI modal context must block Gameplay action queries");
    require(context.getAxisValue(Axis::Vertical) == 0.0f, "UI modal context must block Gameplay axis queries");

    input.injectKeyEvent(GLFW_KEY_E, GLFW_PRESS);
    input.updateWithTimestamp(1.2);
    require(context.isActionTriggered(Action::Inventory), "UI-bound Inventory action must still work in UI context");

    // Popping UI restores Gameplay access.
    context.popContext();
    require(context.isActionHeld(Action::Jump), "popping UI context must restore Gameplay action queries");
}

} // namespace

int main() {
    testCameraValidationAndDegeneracy();
    testWindowNullSafety();
    testTimeEncapsulationAndValidation();
    testNamespacedIdAndIdRegistry();
    testInputManagerEdgeLatchDoubleTapAndSubpixelDelta();
    testInputReplayRoundTrip();
    testInputContextBlockingAndHeldSemantics();
    std::printf("[engine_core_test] PASS\n");
    return EXIT_SUCCESS;
}
