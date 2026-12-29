#pragma once

#ifndef GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_NONE
#endif
#include <GLFW/glfw3.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <glm/vec2.hpp>

#include "InputReplay.h"

/// Immutable per-frame snapshot of keyboard, mouse, gamepad, text input, and shared UI drag state.
struct InputSnapshot {
    static constexpr size_t kKeyCount = static_cast<size_t>(GLFW_KEY_LAST) + 1u;
    static constexpr size_t kMouseButtonCount = static_cast<size_t>(GLFW_MOUSE_BUTTON_LAST) + 1u;
    static constexpr size_t kGamepadButtonCount = static_cast<size_t>(GLFW_GAMEPAD_BUTTON_LAST) + 1u;
    static constexpr size_t kGamepadAxisCount = static_cast<size_t>(GLFW_GAMEPAD_AXIS_LAST) + 1u;
    static constexpr size_t kMaxTypedCharsPerFrame = 64u;
    static constexpr double kDefaultDoubleTapTimeout = 0.3;

    std::array<bool, kKeyCount> keys{};
    std::array<bool, kKeyCount> keysJustPressed{};
    std::array<bool, kKeyCount> keysJustReleased{};
    std::array<bool, kKeyCount> keysDoubleTapped{};

    std::array<bool, kMouseButtonCount> mouseButtons{};
    std::array<bool, kMouseButtonCount> mouseButtonsJustPressed{};
    std::array<bool, kMouseButtonCount> mouseButtonsJustReleased{};
    std::array<bool, kMouseButtonCount> mouseButtonsDoubleTapped{};

    glm::vec2 mousePosition{0.0f, 0.0f};
    glm::vec2 mouseDelta{0.0f, 0.0f};
    double scrollDelta = 0.0; // Positive scrolls up, negative scrolls down.
    std::array<uint32_t, kMaxTypedCharsPerFrame> typedChars{};
    size_t typedCharCount = 0u;

    /// Shared UI drag payload propagated across input snapshots and replay frames.
    struct UIDragPayload {
        bool active = false;
        int itemId = 0;
        int count = 0;
        int sourceSlot = -1;
        glm::vec2 pointerPosition{0.0f, 0.0f};
    };
    UIDragPayload draggedItem{};

    /// Standard GLFW gamepad button and analog axis states for the active frame.
    struct GamepadState {
        bool connected = false;

        std::array<bool, kGamepadButtonCount> buttons{};
        std::array<bool, kGamepadButtonCount> buttonsJustPressed{};
        std::array<bool, kGamepadButtonCount> buttonsJustReleased{};
        std::array<bool, kGamepadButtonCount> buttonsDoubleTapped{};

        std::array<float, kGamepadAxisCount> axes{};

        static constexpr float kStickDeadZone = 0.15f;
        static constexpr float kTriggerThreshold = 0.1f;
    };
    GamepadState gamepad{};

    /// Reports whether the specified GLFW key is held in this snapshot.
    [[nodiscard]] bool isKeyHeld(int key) const;
    /// Reports whether the specified GLFW key transitioned to pressed during this frame.
    [[nodiscard]] bool isKeyJustPressed(int key) const;
    /// Reports whether the specified GLFW key transitioned to released during this frame.
    [[nodiscard]] bool isKeyJustReleased(int key) const;
    /// Reports whether the specified GLFW key triggered a double-tap during this frame.
    [[nodiscard]] bool isKeyDoubleTapped(int key) const;

    /// Reports whether the specified GLFW mouse button is held in this snapshot.
    [[nodiscard]] bool isMouseButtonHeld(int button) const;
    /// Reports whether the specified GLFW mouse button transitioned to pressed during this frame.
    [[nodiscard]] bool isMouseButtonJustPressed(int button) const;
    /// Reports whether the specified GLFW mouse button transitioned to released during this frame.
    [[nodiscard]] bool isMouseButtonJustReleased(int button) const;
    /// Reports whether the specified GLFW mouse button triggered a double-tap during this frame.
    [[nodiscard]] bool isMouseButtonDoubleTapped(int button) const;

    /// Reports whether the primary gamepad is currently connected.
    [[nodiscard]] bool isGamepadConnected() const;
    /// Reports whether the specified GLFW gamepad button is held in this snapshot.
    [[nodiscard]] bool isGamepadButtonHeld(int button) const;
    /// Reports whether the specified GLFW gamepad button transitioned to pressed during this frame.
    [[nodiscard]] bool isGamepadButtonJustPressed(int button) const;
    /// Reports whether the specified GLFW gamepad button transitioned to released during this frame.
    [[nodiscard]] bool isGamepadButtonJustReleased(int button) const;
    /// Reports whether the specified GLFW gamepad button triggered a double-tap during this frame.
    [[nodiscard]] bool isGamepadButtonDoubleTapped(int button) const;
    /// Returns the processed analog value for the specified GLFW gamepad axis, or 0.0f if out of range.
    [[nodiscard]] float getGamepadAxis(int axis) const;
};

/// Collects GLFW input callbacks and gamepad polls, producing a consistent InputSnapshot each frame.
class InputManager {
public:
    using ReplayMode = InputReplayController::Mode;

#ifdef MECRAFT_DEBUG
    /// Per-frame callback counts and execution time diagnostics compiled in debug builds.
    struct DebugEventStats {
        uint32_t keyEvents = 0u;
        uint32_t mouseButtonEvents = 0u;
        uint32_t cursorPosEvents = 0u;
        uint32_t scrollEvents = 0u;
        uint32_t charEvents = 0u;
        double keyCallbackMs = 0.0;
        double mouseButtonCallbackMs = 0.0;
        double cursorPosCallbackMs = 0.0;
        double scrollCallbackMs = 0.0;
        double charCallbackMs = 0.0;

        [[nodiscard]] uint32_t total() const {
            return keyEvents + mouseButtonEvents + cursorPosEvents + scrollEvents + charEvents;
        }

        [[nodiscard]] double callbackMs() const {
            return keyCallbackMs + mouseButtonCallbackMs + cursorPosCallbackMs + scrollCallbackMs + charCallbackMs;
        }
    };
#endif

    InputManager() = default;
    ~InputManager();

    InputManager(const InputManager&) = delete;
    InputManager& operator=(const InputManager&) = delete;
    InputManager(InputManager&&) = delete;
    InputManager& operator=(InputManager&&) = delete;

    /// Registers GLFW input callbacks for windowHandle without occupying GLFW's window user pointer.
    /// @param windowHandle Native GLFW window handle, or nullptr to detach.
    void init(GLFWwindow* windowHandle);

    /// Detaches GLFW callbacks registered by this instance and flushes any active input recording.
    void shutdown();

    /// Advances input state for the current frame using glfwGetTime() and updates snapshot().
    void update();

    /// Advances input state using an explicit monotonic timestamp in seconds (primarily for deterministic testing).
    /// @param nowSeconds Monotonic timestamp in seconds.
    void updateWithTimestamp(double nowSeconds);

    /// Begins a fixed-tick input view. The fixed snapshot inherits the latest held input state and
    /// carries the accumulated discrete edges and scroll delta latched since the previous tick.
    void beginFixedTick();

    /// Ends the fixed-tick input view and restores the live per-frame snapshot for UI queries.
    void endFixedTick();

    /// Discards latched discrete edges and scroll delta without consuming them for gameplay.
    /// UI and pause states consume input per render frame and must not leak stale edges into gameplay.
    void clearPendingFixedEdges();

    /// Clears the per-frame mouse look delta after it has been applied to the local camera.
    void clearMouseDelta();

    /// Returns the read-only input snapshot captured by the most recent update.
    [[nodiscard]] const InputSnapshot& snapshot() const;

    /// Configures recording of captured snapshots to path.
    [[nodiscard]] bool configureInputRecording(const std::filesystem::path& path);

    /// Configures deterministic playback from a recorded JSON file at path.
    [[nodiscard]] bool configureInputPlayback(const std::filesystem::path& path);

    /// Activates or deactivates configured recording/playback.
    void setInputReplayActive(bool active);

    /// Flushes active recordings and clears replay state.
    void shutdownInputReplay();

    [[nodiscard]] bool isInputReplayConfigured() const { return m_replay.isConfigured(); }
    [[nodiscard]] bool isInputReplayActive() const { return m_replay.isActive(); }
    [[nodiscard]] bool isInputPlaybackFinished() const { return m_replay.isPlaybackFinished(); }
    [[nodiscard]] double inputReplayActiveSeconds() const;

    /// Enables or disables FPS cursor capture (GLFW_CURSOR_DISABLED and raw mouse motion when supported).
    /// @param capture True to lock and hide the cursor; false to restore normal cursor mode.
    void captureMouse(bool capture);

    /// Resets accumulated mouse/scroll deltas and baselines the cursor position to prevent mode-switch spikes.
    void resetMouseDelta();

    /// Publishes an active UI drag payload shared with UI renderers and input replay.
    void beginUIDragItem(int itemId, int count, int sourceSlot);

    /// Clears the active UI drag payload.
    void clearUIDragItem();

    /// Returns the current UI drag payload.
    [[nodiscard]] const InputSnapshot::UIDragPayload& getUIDragItem() const;

    /// Injects a synthetic keyboard press/release event through the same edge-latching path as GLFW callbacks.
    void injectKeyEvent(int key, int action);

    /// Injects a synthetic mouse button press/release event through the same edge-latching path as GLFW callbacks.
    void injectMouseButtonEvent(int button, int action);

    /// Injects a synthetic cursor position sample in screen coordinates.
    void injectCursorPosition(double xpos, double ypos);

    /// Injects a synthetic vertical scroll offset sample.
    void injectScrollOffset(double yoffset);

    /// Injects a synthetic Unicode codepoint typed by the user.
    void injectCharCodepoint(uint32_t codepoint);

#ifdef MECRAFT_DEBUG
    void resetDebugEventStats() { m_debugEventStats = {}; }
    [[nodiscard]] const DebugEventStats& debugEventStats() const { return m_debugEventStats; }
#endif

private:
    GLFWwindow* m_handle = nullptr;

    // Keyboard state, previous-frame state, and per-frame edge latches so intra-frame press+release pulses are never lost.
    std::array<bool, InputSnapshot::kKeyCount> m_keys{};
    std::array<bool, InputSnapshot::kKeyCount> m_keysPrev{};
    std::array<bool, InputSnapshot::kKeyCount> m_keysPressedSinceUpdate{};
    std::array<bool, InputSnapshot::kKeyCount> m_keysReleasedSinceUpdate{};
    std::array<bool, InputSnapshot::kKeyCount> m_keysJustPressed{};
    std::array<bool, InputSnapshot::kKeyCount> m_keysJustReleased{};
    std::array<double, InputSnapshot::kKeyCount> m_keyLastPressTime{};
    double m_doubleTapTimeout = InputSnapshot::kDefaultDoubleTapTimeout;

    // Mouse button state, previous-frame state, and per-frame edge latches.
    std::array<bool, InputSnapshot::kMouseButtonCount> m_mouseButtons{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_mouseButtonsPrev{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_mouseButtonsPressedSinceUpdate{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_mouseButtonsReleasedSinceUpdate{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_mouseButtonsJustPressed{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_mouseButtonsJustReleased{};
    std::array<double, InputSnapshot::kMouseButtonCount> m_mouseButtonLastPressTime{};

    // Cursor tracking and per-frame accumulated deltas.
    double m_mouseX = 0.0;
    double m_mouseY = 0.0;
    double m_lastMouseX = 0.0;
    double m_lastMouseY = 0.0;
    double m_mouseDeltaX = 0.0;
    double m_mouseDeltaY = 0.0;
    double m_accumDeltaX = 0.0;
    double m_accumDeltaY = 0.0;
    double m_accumScrollY = 0.0;
    bool m_firstMouse = true;
    std::array<uint32_t, InputSnapshot::kMaxTypedCharsPerFrame> m_typedChars{};
    size_t m_typedCharCount = 0u;

    InputSnapshot m_snapshot{};
    InputSnapshot::UIDragPayload m_draggedItem{};
    InputReplayController m_replay{};

    // Discrete edge latches accumulated across render frames until consumed by the next fixed tick.
    std::array<bool, InputSnapshot::kKeyCount> m_pendingKeysJustPressed{};
    std::array<bool, InputSnapshot::kKeyCount> m_pendingKeysJustReleased{};
    std::array<bool, InputSnapshot::kKeyCount> m_pendingKeysDoubleTapped{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_pendingMouseButtonsJustPressed{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_pendingMouseButtonsJustReleased{};
    std::array<bool, InputSnapshot::kMouseButtonCount> m_pendingMouseButtonsDoubleTapped{};
    std::array<bool, InputSnapshot::kGamepadButtonCount> m_pendingGamepadButtonsJustPressed{};
    std::array<bool, InputSnapshot::kGamepadButtonCount> m_pendingGamepadButtonsJustReleased{};
    std::array<bool, InputSnapshot::kGamepadButtonCount> m_pendingGamepadButtonsDoubleTapped{};
    double m_pendingScrollDelta = 0.0;

    // Fixed-tick snapshot presented to gameplay systems while m_fixedSnapshotActive is true.
    InputSnapshot m_fixedSnapshot{};
    bool m_fixedSnapshotActive = false;

    // Gamepad state tracking for the first joystick slot (GLFW_JOYSTICK_1 == 0).
    static constexpr int kGamepadJoystickId = GLFW_JOYSTICK_1;
    std::array<bool, InputSnapshot::kGamepadButtonCount> m_gamepadButtons{};
    std::array<bool, InputSnapshot::kGamepadButtonCount> m_gamepadButtonsPrev{};
    std::array<bool, InputSnapshot::kGamepadButtonCount> m_gamepadButtonsJustPressed{};
    std::array<bool, InputSnapshot::kGamepadButtonCount> m_gamepadButtonsJustReleased{};
    std::array<double, InputSnapshot::kGamepadButtonCount> m_gamepadButtonLastPressTime{};
    std::array<float, InputSnapshot::kGamepadAxisCount> m_gamepadAxes{};
    bool m_gamepadConnected = false;

#ifdef MECRAFT_DEBUG
    DebugEventStats m_debugEventStats{};
#endif

    /// Looks up the registered InputManager bound to a GLFW window handle.
    static InputManager* fromWindow(GLFWwindow* w);

    /// Rescales a two-axis stick sample outside a radial dead zone back into the unit disc.
    static glm::vec2 applyRadialDeadZone(float x, float y, float deadZone);

    /// Merges the live snapshot discrete edges and scroll delta into the fixed-tick latches.
    void latchPendingEdges(const InputSnapshot& snapshot);

    /// Clears held keys, mouse buttons, edge latches, mouse deltas, and scroll deltas on focus loss.
    void clearInputOnFocusLoss();

    /// Updates gamepad button/axis state or clears all gamepad fields on disconnect.
    void updateGamepadState(double nowSeconds);

    static void keyCallback(GLFWwindow* w, int key, int scancode, int action, int mods);
    static void mouseButtonCallback(GLFWwindow* w, int button, int action, int mods);
    static void cursorPosCallback(GLFWwindow* w, double xpos, double ypos);
    static void scrollCallback(GLFWwindow* w, double xoffset, double yoffset);
    static void charCallback(GLFWwindow* w, unsigned int codepoint);
    static void focusCallback(GLFWwindow* w, int focused);

    GLFWwindowfocusfun m_previousFocusCallback = nullptr;
};
