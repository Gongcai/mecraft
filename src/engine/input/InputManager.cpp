#include "InputManager.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#ifdef MECRAFT_DEBUG
#include <chrono>
#endif

namespace {

/// Process-local registry mapping GLFWwindow handles to InputManager instances without using glfwSetWindowUserPointer.
std::vector<std::pair<GLFWwindow*, InputManager*>>& windowRegistry() {
    static std::vector<std::pair<GLFWwindow*, InputManager*>> registry;
    return registry;
}

void registerWindowBinding(GLFWwindow* window, InputManager* manager) {
    auto& registry = windowRegistry();
    for (auto& [handle, owner] : registry) {
        if (handle == window) {
            owner = manager;
            return;
        }
    }
    registry.emplace_back(window, manager);
}

void unregisterWindowBinding(GLFWwindow* window, const InputManager* manager) {
    auto& registry = windowRegistry();
    registry.erase(std::remove_if(registry.begin(), registry.end(),
                                  [window, manager](const auto& entry) {
                                      return entry.first == window && entry.second == manager;
                                  }),
                   registry.end());
}

/// Evaluates double-tap state for one control and resets its last-press timestamp on trigger to prevent triple-tap
/// re-firing.
bool evaluateDoubleTap(const bool justPressed, const double nowSeconds, const double timeoutSeconds,
                       double& lastPressTime) {
    if (!justPressed) {
        return false;
    }

    const bool doubleTapped = lastPressTime > 0.0 && (nowSeconds - lastPressTime) <= timeoutSeconds;
    if (doubleTapped) {
        // Clear timestamp after a double-tap fires so a third rapid press starts a fresh sequence.
        lastPressTime = 0.0;
        return true;
    }

    lastPressTime = nowSeconds;
    return false;
}

#ifdef MECRAFT_DEBUG
double debugElapsedMs(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}
#endif

} // namespace

bool InputSnapshot::isKeyHeld(const int key) const {
    return key >= 0 && key <= GLFW_KEY_LAST && keys[static_cast<size_t>(key)];
}

bool InputSnapshot::isKeyJustPressed(const int key) const {
    return key >= 0 && key <= GLFW_KEY_LAST && keysJustPressed[static_cast<size_t>(key)];
}

bool InputSnapshot::isKeyJustReleased(const int key) const {
    return key >= 0 && key <= GLFW_KEY_LAST && keysJustReleased[static_cast<size_t>(key)];
}

bool InputSnapshot::isKeyDoubleTapped(const int key) const {
    return key >= 0 && key <= GLFW_KEY_LAST && keysDoubleTapped[static_cast<size_t>(key)];
}

bool InputSnapshot::isMouseButtonHeld(const int button) const {
    return button >= 0 && button <= GLFW_MOUSE_BUTTON_LAST && mouseButtons[static_cast<size_t>(button)];
}

bool InputSnapshot::isMouseButtonJustPressed(const int button) const {
    return button >= 0 && button <= GLFW_MOUSE_BUTTON_LAST && mouseButtonsJustPressed[static_cast<size_t>(button)];
}

bool InputSnapshot::isMouseButtonJustReleased(const int button) const {
    return button >= 0 && button <= GLFW_MOUSE_BUTTON_LAST && mouseButtonsJustReleased[static_cast<size_t>(button)];
}

bool InputSnapshot::isMouseButtonDoubleTapped(const int button) const {
    return button >= 0 && button <= GLFW_MOUSE_BUTTON_LAST && mouseButtonsDoubleTapped[static_cast<size_t>(button)];
}

bool InputSnapshot::isGamepadConnected() const {
    return gamepad.connected;
}

bool InputSnapshot::isGamepadButtonHeld(const int button) const {
    return button >= 0 && button <= GLFW_GAMEPAD_BUTTON_LAST && gamepad.buttons[static_cast<size_t>(button)];
}

bool InputSnapshot::isGamepadButtonJustPressed(const int button) const {
    return button >= 0 && button <= GLFW_GAMEPAD_BUTTON_LAST &&
           gamepad.buttonsJustPressed[static_cast<size_t>(button)];
}

bool InputSnapshot::isGamepadButtonJustReleased(const int button) const {
    return button >= 0 && button <= GLFW_GAMEPAD_BUTTON_LAST &&
           gamepad.buttonsJustReleased[static_cast<size_t>(button)];
}

bool InputSnapshot::isGamepadButtonDoubleTapped(const int button) const {
    return button >= 0 && button <= GLFW_GAMEPAD_BUTTON_LAST &&
           gamepad.buttonsDoubleTapped[static_cast<size_t>(button)];
}

float InputSnapshot::getGamepadAxis(const int axis) const {
    if (axis < 0 || axis > GLFW_GAMEPAD_AXIS_LAST) {
        return 0.0f;
    }
    return gamepad.axes[static_cast<size_t>(axis)];
}

InputManager::~InputManager() {
    m_replay.shutdown();
    if (m_handle != nullptr) {
        // Never call GLFW on a non-owning handle during destruction because the Window may already be destroyed.
        // Removing our entry from windowRegistry guarantees any remaining GLFW callbacks safely no-op.
        unregisterWindowBinding(m_handle, this);
        m_handle = nullptr;
    }
}

void InputManager::init(GLFWwindow* windowHandle) {
    if (m_handle != nullptr) {
        if (fromWindow(m_handle) == this) {
            glfwSetKeyCallback(m_handle, nullptr);
            glfwSetMouseButtonCallback(m_handle, nullptr);
            glfwSetCursorPosCallback(m_handle, nullptr);
            glfwSetScrollCallback(m_handle, nullptr);
            glfwSetCharCallback(m_handle, nullptr);
            glfwSetWindowFocusCallback(m_handle, m_previousFocusCallback);
            m_previousFocusCallback = nullptr;
        }
        unregisterWindowBinding(m_handle, this);
        m_handle = nullptr;
    }

    m_handle = windowHandle;
    if (m_handle == nullptr) {
        return;
    }

    registerWindowBinding(m_handle, this);

    glfwSetKeyCallback(m_handle, keyCallback);
    glfwSetMouseButtonCallback(m_handle, mouseButtonCallback);
    glfwSetCursorPosCallback(m_handle, cursorPosCallback);
    glfwSetScrollCallback(m_handle, scrollCallback);
    glfwSetCharCallback(m_handle, charCallback);
    const GLFWwindowfocusfun previousFocus = glfwSetWindowFocusCallback(m_handle, focusCallback);
    m_previousFocusCallback = previousFocus == focusCallback ? nullptr : previousFocus;

    // Initialize baseline cursor position to avoid a large first-frame delta.
    resetMouseDelta();
}

void InputManager::shutdown() {
    m_replay.shutdown();

    if (m_handle != nullptr) {
        if (fromWindow(m_handle) == this) {
            glfwSetKeyCallback(m_handle, nullptr);
            glfwSetMouseButtonCallback(m_handle, nullptr);
            glfwSetCursorPosCallback(m_handle, nullptr);
            glfwSetScrollCallback(m_handle, nullptr);
            glfwSetCharCallback(m_handle, nullptr);
            glfwSetWindowFocusCallback(m_handle, m_previousFocusCallback);
            m_previousFocusCallback = nullptr;
        }
        unregisterWindowBinding(m_handle, this);
        m_handle = nullptr;
    }
}

void InputManager::update() {
    updateWithTimestamp(glfwGetTime());
}

void InputManager::updateWithTimestamp(const double nowSeconds) {
    if (m_replay.isActive() && m_replay.mode() == ReplayMode::Playback) {
        const std::optional<InputSnapshot> frame = m_replay.consumePlaybackFrame();
        if (frame.has_value()) {
            m_snapshot = *frame;
            m_draggedItem = m_snapshot.draggedItem;
            m_mouseX = static_cast<double>(m_snapshot.mousePosition.x);
            m_mouseY = static_cast<double>(m_snapshot.mousePosition.y);
            m_mouseDeltaX = static_cast<double>(m_snapshot.mouseDelta.x);
            m_mouseDeltaY = static_cast<double>(m_snapshot.mouseDelta.y);
            latchPendingEdges(m_snapshot);
            return;
        }
        m_snapshot = {};
        m_draggedItem = {};
        return;
    }

    for (size_t key = 0u; key < InputSnapshot::kKeyCount; ++key) {
        const bool justPressed = m_keysPressedSinceUpdate[key] || (m_keys[key] && !m_keysPrev[key]);
        const bool justReleased = m_keysReleasedSinceUpdate[key] || (!m_keys[key] && m_keysPrev[key]);

        m_keysJustPressed[key] = justPressed;
        m_keysJustReleased[key] = justReleased;
        m_snapshot.keysDoubleTapped[key] =
            evaluateDoubleTap(justPressed, nowSeconds, m_doubleTapTimeout, m_keyLastPressTime[key]);

        m_keysPrev[key] = m_keys[key];
    }
    m_keysPressedSinceUpdate.fill(false);
    m_keysReleasedSinceUpdate.fill(false);

    for (size_t button = 0u; button < InputSnapshot::kMouseButtonCount; ++button) {
        const bool justPressed = m_mouseButtonsPressedSinceUpdate[button] ||
                                 (m_mouseButtons[button] && !m_mouseButtonsPrev[button]);
        const bool justReleased = m_mouseButtonsReleasedSinceUpdate[button] ||
                                  (!m_mouseButtons[button] && m_mouseButtonsPrev[button]);

        m_mouseButtonsJustPressed[button] = justPressed;
        m_mouseButtonsJustReleased[button] = justReleased;
        m_snapshot.mouseButtonsDoubleTapped[button] =
            evaluateDoubleTap(justPressed, nowSeconds, m_doubleTapTimeout, m_mouseButtonLastPressTime[button]);

        m_mouseButtonsPrev[button] = m_mouseButtons[button];
    }
    m_mouseButtonsPressedSinceUpdate.fill(false);
    m_mouseButtonsReleasedSinceUpdate.fill(false);

    updateGamepadState(nowSeconds);

    m_mouseDeltaX = m_accumDeltaX;
    m_mouseDeltaY = m_accumDeltaY;
    m_accumDeltaX = 0.0;
    m_accumDeltaY = 0.0;

    m_snapshot.keys = m_keys;
    m_snapshot.keysJustPressed = m_keysJustPressed;
    m_snapshot.keysJustReleased = m_keysJustReleased;

    m_snapshot.mouseButtons = m_mouseButtons;
    m_snapshot.mouseButtonsJustPressed = m_mouseButtonsJustPressed;
    m_snapshot.mouseButtonsJustReleased = m_mouseButtonsJustReleased;

    m_snapshot.gamepad.connected = m_gamepadConnected;
    m_snapshot.gamepad.buttons = m_gamepadButtons;
    m_snapshot.gamepad.buttonsJustPressed = m_gamepadButtonsJustPressed;
    m_snapshot.gamepad.buttonsJustReleased = m_gamepadButtonsJustReleased;
    m_snapshot.gamepad.axes = m_gamepadAxes;

    m_snapshot.mousePosition = {static_cast<float>(m_mouseX), static_cast<float>(m_mouseY)};
    m_snapshot.mouseDelta = {static_cast<float>(m_mouseDeltaX), static_cast<float>(m_mouseDeltaY)};

    if (m_draggedItem.active) {
        m_draggedItem.pointerPosition = m_snapshot.mousePosition;
    }
    m_snapshot.draggedItem = m_draggedItem;
    m_snapshot.scrollDelta = m_accumScrollY;
    m_accumScrollY = 0.0;

    m_snapshot.typedCharCount = m_typedCharCount;
    for (size_t i = 0u; i < m_typedCharCount; ++i) {
        m_snapshot.typedChars[i] = m_typedChars[i];
    }
    m_typedCharCount = 0u;

    latchPendingEdges(m_snapshot);
    m_replay.recordFrame(m_snapshot);
}

void InputManager::updateGamepadState(const double nowSeconds) {
    m_gamepadConnected =
        m_handle != nullptr && glfwJoystickPresent(kGamepadJoystickId) && glfwJoystickIsGamepad(kGamepadJoystickId);

    if (m_gamepadConnected) {
        GLFWgamepadstate state;
        if (glfwGetGamepadState(kGamepadJoystickId, &state)) {
            for (size_t btn = 0u; btn < InputSnapshot::kGamepadButtonCount; ++btn) {
                const bool pressed = (state.buttons[btn] == GLFW_PRESS);
                const bool justPressed = pressed && !m_gamepadButtonsPrev[btn];
                const bool justReleased = !pressed && m_gamepadButtonsPrev[btn];

                m_gamepadButtonsJustPressed[btn] = justPressed;
                m_gamepadButtonsJustReleased[btn] = justReleased;
                m_snapshot.gamepad.buttonsDoubleTapped[btn] =
                    evaluateDoubleTap(justPressed, nowSeconds, m_doubleTapTimeout, m_gamepadButtonLastPressTime[btn]);

                m_gamepadButtons[btn] = pressed;
                m_gamepadButtonsPrev[btn] = pressed;
            }

            const glm::vec2 leftStick =
                applyRadialDeadZone(state.axes[GLFW_GAMEPAD_AXIS_LEFT_X], state.axes[GLFW_GAMEPAD_AXIS_LEFT_Y],
                                    InputSnapshot::GamepadState::kStickDeadZone);
            const glm::vec2 rightStick =
                applyRadialDeadZone(state.axes[GLFW_GAMEPAD_AXIS_RIGHT_X], state.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y],
                                    InputSnapshot::GamepadState::kStickDeadZone);

            for (size_t axis = 0u; axis < InputSnapshot::kGamepadAxisCount; ++axis) {
                float rawValue = state.axes[axis];
                if (axis == GLFW_GAMEPAD_AXIS_LEFT_X) {
                    rawValue = leftStick.x;
                } else if (axis == GLFW_GAMEPAD_AXIS_LEFT_Y) {
                    rawValue = leftStick.y;
                } else if (axis == GLFW_GAMEPAD_AXIS_RIGHT_X) {
                    rawValue = rightStick.x;
                } else if (axis == GLFW_GAMEPAD_AXIS_RIGHT_Y) {
                    rawValue = rightStick.y;
                } else if (axis == GLFW_GAMEPAD_AXIS_LEFT_TRIGGER || axis == GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER) {
                    // GLFW maps triggers to [-1, 1]; normalize into [0, 1].
                    rawValue = (rawValue + 1.0f) * 0.5f;
                }
                m_gamepadAxes[axis] = rawValue;
            }
            return;
        }
        m_gamepadConnected = false;
    }

    // Clear all gamepad state including double-tap latches when disconnected.
    m_gamepadButtons.fill(false);
    m_gamepadButtonsPrev.fill(false);
    m_gamepadButtonsJustPressed.fill(false);
    m_gamepadButtonsJustReleased.fill(false);
    m_gamepadButtonLastPressTime.fill(0.0);
    m_gamepadAxes.fill(0.0f);
    m_snapshot.gamepad.buttonsDoubleTapped.fill(false);
}

const InputSnapshot& InputManager::snapshot() const {
    return m_fixedSnapshotActive ? m_fixedSnapshot : m_snapshot;
}

void InputManager::beginFixedTick() {
    m_fixedSnapshot = m_snapshot;
    // Present a latched press as held for the consuming tick so Held-triggered actions
    // (jump, attack, use item) never drop a press that was released before the fixed tick.
    for (size_t key = 0u; key < InputSnapshot::kKeyCount; ++key) {
        m_fixedSnapshot.keys[key] = m_fixedSnapshot.keys[key] || m_pendingKeysJustPressed[key];
    }
    for (size_t button = 0u; button < InputSnapshot::kMouseButtonCount; ++button) {
        m_fixedSnapshot.mouseButtons[button] =
            m_fixedSnapshot.mouseButtons[button] || m_pendingMouseButtonsJustPressed[button];
    }
    for (size_t button = 0u; button < InputSnapshot::kGamepadButtonCount; ++button) {
        m_fixedSnapshot.gamepad.buttons[button] =
            m_fixedSnapshot.gamepad.buttons[button] || m_pendingGamepadButtonsJustPressed[button];
    }
    m_fixedSnapshot.keysJustPressed = m_pendingKeysJustPressed;
    m_fixedSnapshot.keysJustReleased = m_pendingKeysJustReleased;
    m_fixedSnapshot.keysDoubleTapped = m_pendingKeysDoubleTapped;
    m_fixedSnapshot.mouseButtonsJustPressed = m_pendingMouseButtonsJustPressed;
    m_fixedSnapshot.mouseButtonsJustReleased = m_pendingMouseButtonsJustReleased;
    m_fixedSnapshot.mouseButtonsDoubleTapped = m_pendingMouseButtonsDoubleTapped;
    m_fixedSnapshot.gamepad.buttonsJustPressed = m_pendingGamepadButtonsJustPressed;
    m_fixedSnapshot.gamepad.buttonsJustReleased = m_pendingGamepadButtonsJustReleased;
    m_fixedSnapshot.gamepad.buttonsDoubleTapped = m_pendingGamepadButtonsDoubleTapped;
    m_fixedSnapshot.scrollDelta = m_pendingScrollDelta;
    clearPendingFixedEdges();
    m_fixedSnapshotActive = true;
}

void InputManager::endFixedTick() {
    m_fixedSnapshotActive = false;
}

void InputManager::clearPendingFixedEdges() {
    m_pendingKeysJustPressed.fill(false);
    m_pendingKeysJustReleased.fill(false);
    m_pendingKeysDoubleTapped.fill(false);
    m_pendingMouseButtonsJustPressed.fill(false);
    m_pendingMouseButtonsJustReleased.fill(false);
    m_pendingMouseButtonsDoubleTapped.fill(false);
    m_pendingGamepadButtonsJustPressed.fill(false);
    m_pendingGamepadButtonsJustReleased.fill(false);
    m_pendingGamepadButtonsDoubleTapped.fill(false);
    m_pendingScrollDelta = 0.0;
}

void InputManager::clearMouseDelta() {
    m_mouseDeltaX = 0.0;
    m_mouseDeltaY = 0.0;
    m_snapshot.mouseDelta = {0.0f, 0.0f};
}

void InputManager::latchPendingEdges(const InputSnapshot& snapshot) {
    for (size_t key = 0u; key < InputSnapshot::kKeyCount; ++key) {
        m_pendingKeysJustPressed[key] = m_pendingKeysJustPressed[key] || snapshot.keysJustPressed[key];
        m_pendingKeysJustReleased[key] = m_pendingKeysJustReleased[key] || snapshot.keysJustReleased[key];
        m_pendingKeysDoubleTapped[key] = m_pendingKeysDoubleTapped[key] || snapshot.keysDoubleTapped[key];
    }
    for (size_t button = 0u; button < InputSnapshot::kMouseButtonCount; ++button) {
        m_pendingMouseButtonsJustPressed[button] =
            m_pendingMouseButtonsJustPressed[button] || snapshot.mouseButtonsJustPressed[button];
        m_pendingMouseButtonsJustReleased[button] =
            m_pendingMouseButtonsJustReleased[button] || snapshot.mouseButtonsJustReleased[button];
        m_pendingMouseButtonsDoubleTapped[button] =
            m_pendingMouseButtonsDoubleTapped[button] || snapshot.mouseButtonsDoubleTapped[button];
    }
    for (size_t button = 0u; button < InputSnapshot::kGamepadButtonCount; ++button) {
        m_pendingGamepadButtonsJustPressed[button] =
            m_pendingGamepadButtonsJustPressed[button] || snapshot.gamepad.buttonsJustPressed[button];
        m_pendingGamepadButtonsJustReleased[button] =
            m_pendingGamepadButtonsJustReleased[button] || snapshot.gamepad.buttonsJustReleased[button];
        m_pendingGamepadButtonsDoubleTapped[button] =
            m_pendingGamepadButtonsDoubleTapped[button] || snapshot.gamepad.buttonsDoubleTapped[button];
    }
    m_pendingScrollDelta += snapshot.scrollDelta;
}

void InputManager::clearInputOnFocusLoss() {
    m_keys.fill(false);
    m_keysPrev.fill(false);
    m_keysPressedSinceUpdate.fill(false);
    m_keysReleasedSinceUpdate.fill(false);
    m_keysJustPressed.fill(false);
    m_keysJustReleased.fill(false);
    m_keyLastPressTime.fill(0.0);

    m_mouseButtons.fill(false);
    m_mouseButtonsPrev.fill(false);
    m_mouseButtonsPressedSinceUpdate.fill(false);
    m_mouseButtonsReleasedSinceUpdate.fill(false);
    m_mouseButtonsJustPressed.fill(false);
    m_mouseButtonsJustReleased.fill(false);
    m_mouseButtonLastPressTime.fill(0.0);

    m_mouseDeltaX = 0.0;
    m_mouseDeltaY = 0.0;
    m_accumDeltaX = 0.0;
    m_accumDeltaY = 0.0;
    m_accumScrollY = 0.0;
    m_typedCharCount = 0u;

    clearPendingFixedEdges();

    m_snapshot.keys.fill(false);
    m_snapshot.keysJustPressed.fill(false);
    m_snapshot.keysJustReleased.fill(false);
    m_snapshot.keysDoubleTapped.fill(false);
    m_snapshot.mouseButtons.fill(false);
    m_snapshot.mouseButtonsJustPressed.fill(false);
    m_snapshot.mouseButtonsJustReleased.fill(false);
    m_snapshot.mouseButtonsDoubleTapped.fill(false);
    m_snapshot.mouseDelta = {0.0f, 0.0f};
    m_snapshot.scrollDelta = 0.0;
    m_fixedSnapshotActive = false;
}

bool InputManager::configureInputRecording(const std::filesystem::path& path) {
    return m_replay.configureRecording(path);
}

bool InputManager::configureInputPlayback(const std::filesystem::path& path) {
    return m_replay.configurePlayback(path);
}

void InputManager::setInputReplayActive(const bool active) {
    const bool wasActive = m_replay.isActive();
    m_replay.setActive(active, glfwGetTime());
    if (!wasActive && m_replay.isActive()) {
        resetMouseDelta();
    }
}

void InputManager::shutdownInputReplay() {
    m_replay.shutdown();
}

double InputManager::inputReplayActiveSeconds() const {
    return m_replay.activeSeconds(glfwGetTime());
}

InputManager* InputManager::fromWindow(GLFWwindow* w) {
    if (w == nullptr) {
        return nullptr;
    }
    const auto& registry = windowRegistry();
    for (const auto& [handle, owner] : registry) {
        if (handle == w) {
            return owner;
        }
    }
    return nullptr;
}

void InputManager::captureMouse(const bool capture) {
    if (m_handle == nullptr) {
        return;
    }

    glfwSetInputMode(m_handle, GLFW_CURSOR, capture ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);

    // Enable raw mouse motion when supported so cursor capture uses unaccelerated hardware deltas.
    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(m_handle, GLFW_RAW_MOUSE_MOTION, capture ? GLFW_TRUE : GLFW_FALSE);
    }

    // Avoid stale delta spikes after cursor mode switches.
    resetMouseDelta();
}

void InputManager::resetMouseDelta() {
    if (m_handle != nullptr) {
        glfwGetCursorPos(m_handle, &m_mouseX, &m_mouseY);
    }
    m_lastMouseX = m_mouseX;
    m_lastMouseY = m_mouseY;
    m_mouseDeltaX = 0.0;
    m_mouseDeltaY = 0.0;
    m_accumDeltaX = 0.0;
    m_accumDeltaY = 0.0;
    m_accumScrollY = 0.0;
    m_pendingScrollDelta = 0.0;
    m_snapshot.mouseDelta = {0.0f, 0.0f};
    m_snapshot.scrollDelta = 0.0;
    // Ignore the first sample after reset or capture toggle to prevent cursor-warp spikes.
    m_firstMouse = true;
}

void InputManager::beginUIDragItem(const int itemId, const int count, const int sourceSlot) {
    if (itemId <= 0) {
        clearUIDragItem();
        return;
    }

    m_draggedItem.active = true;
    m_draggedItem.itemId = itemId;
    m_draggedItem.count = count;
    m_draggedItem.sourceSlot = sourceSlot;
    m_draggedItem.pointerPosition = {static_cast<float>(m_mouseX), static_cast<float>(m_mouseY)};
    m_snapshot.draggedItem = m_draggedItem;
}

void InputManager::clearUIDragItem() {
    m_draggedItem = {};
    m_snapshot.draggedItem = m_draggedItem;
}

const InputSnapshot::UIDragPayload& InputManager::getUIDragItem() const {
    return m_draggedItem;
}

void InputManager::injectKeyEvent(const int key, const int action) {
    if (key < 0 || key > GLFW_KEY_LAST) {
        return;
    }
    const size_t keyIndex = static_cast<size_t>(key);
    if (action == GLFW_PRESS) {
        m_keys[keyIndex] = true;
        m_keysPressedSinceUpdate[keyIndex] = true;
    } else if (action == GLFW_REPEAT) {
        m_keys[keyIndex] = true;
    } else if (action == GLFW_RELEASE) {
        m_keys[keyIndex] = false;
        m_keysReleasedSinceUpdate[keyIndex] = true;
    }
}

void InputManager::injectMouseButtonEvent(const int button, const int action) {
    if (button < 0 || button > GLFW_MOUSE_BUTTON_LAST) {
        return;
    }
    const size_t buttonIndex = static_cast<size_t>(button);
    if (action == GLFW_PRESS) {
        m_mouseButtons[buttonIndex] = true;
        m_mouseButtonsPressedSinceUpdate[buttonIndex] = true;
    } else if (action == GLFW_RELEASE) {
        m_mouseButtons[buttonIndex] = false;
        m_mouseButtonsReleasedSinceUpdate[buttonIndex] = true;
    }
}

void InputManager::injectCursorPosition(const double xpos, const double ypos) {
    if (m_firstMouse) {
        m_lastMouseX = xpos;
        m_lastMouseY = ypos;
        m_firstMouse = false;
    }

    // Keep absolute cursor position updated; frame delta baseline lives in m_lastMouseX/m_lastMouseY.
    m_accumDeltaX += xpos - m_lastMouseX;
    m_accumDeltaY += ypos - m_lastMouseY;

    m_lastMouseX = xpos;
    m_lastMouseY = ypos;
    m_mouseX = xpos;
    m_mouseY = ypos;
}

void InputManager::injectScrollOffset(const double yoffset) {
    m_accumScrollY += yoffset;
}

void InputManager::injectCharCodepoint(const uint32_t codepoint) {
    if (m_typedCharCount >= InputSnapshot::kMaxTypedCharsPerFrame) {
        return;
    }
    m_typedChars[m_typedCharCount++] = codepoint;
}

void InputManager::keyCallback(GLFWwindow* w, int key, int /*scancode*/, int action, int /*mods*/) {
    auto* self = fromWindow(w);
    if (self == nullptr || key < 0 || key > GLFW_KEY_LAST) {
        return;
    }
#ifdef MECRAFT_DEBUG
    const auto debugStart = std::chrono::steady_clock::now();
    ++self->m_debugEventStats.keyEvents;
#endif
    self->injectKeyEvent(key, action);
#ifdef MECRAFT_DEBUG
    self->m_debugEventStats.keyCallbackMs += debugElapsedMs(debugStart);
#endif
}

void InputManager::mouseButtonCallback(GLFWwindow* w, int button, int action, int /*mods*/) {
    auto* self = fromWindow(w);
    if (self == nullptr || button < 0 || button > GLFW_MOUSE_BUTTON_LAST) {
        return;
    }
#ifdef MECRAFT_DEBUG
    const auto debugStart = std::chrono::steady_clock::now();
    ++self->m_debugEventStats.mouseButtonEvents;
#endif
    self->injectMouseButtonEvent(button, action);
#ifdef MECRAFT_DEBUG
    self->m_debugEventStats.mouseButtonCallbackMs += debugElapsedMs(debugStart);
#endif
}

void InputManager::cursorPosCallback(GLFWwindow* w, double xpos, double ypos) {
    auto* self = fromWindow(w);
    if (self == nullptr) {
        return;
    }
#ifdef MECRAFT_DEBUG
    const auto debugStart = std::chrono::steady_clock::now();
    ++self->m_debugEventStats.cursorPosEvents;
#endif
    self->injectCursorPosition(xpos, ypos);
#ifdef MECRAFT_DEBUG
    self->m_debugEventStats.cursorPosCallbackMs += debugElapsedMs(debugStart);
#endif
}

void InputManager::scrollCallback(GLFWwindow* w, double /*xoffset*/, double yoffset) {
    auto* self = fromWindow(w);
    if (self == nullptr) {
        return;
    }
#ifdef MECRAFT_DEBUG
    const auto debugStart = std::chrono::steady_clock::now();
    ++self->m_debugEventStats.scrollEvents;
#endif
    self->injectScrollOffset(yoffset);
#ifdef MECRAFT_DEBUG
    self->m_debugEventStats.scrollCallbackMs += debugElapsedMs(debugStart);
#endif
}

void InputManager::charCallback(GLFWwindow* w, unsigned int codepoint) {
    auto* self = fromWindow(w);
    if (self == nullptr) {
        return;
    }
#ifdef MECRAFT_DEBUG
    const auto debugStart = std::chrono::steady_clock::now();
    ++self->m_debugEventStats.charEvents;
#endif
    self->injectCharCodepoint(codepoint);
#ifdef MECRAFT_DEBUG
    self->m_debugEventStats.charCallbackMs += debugElapsedMs(debugStart);
#endif
}

void InputManager::focusCallback(GLFWwindow* w, int focused) {
    auto* self = fromWindow(w);
    if (self == nullptr) {
        return;
    }
    if (self->m_previousFocusCallback != nullptr) {
        self->m_previousFocusCallback(w, focused);
    }
    if (focused == GLFW_FALSE) {
        self->clearInputOnFocusLoss();
        return;
    }
    self->clearPendingFixedEdges();
    self->resetMouseDelta();
}

glm::vec2 InputManager::applyRadialDeadZone(const float x, const float y, const float deadZone) {
    const float magnitude = std::sqrt(x * x + y * y);
    if (magnitude <= deadZone) {
        return {0.0f, 0.0f};
    }
    const float normalizedMagnitude = std::min(1.0f, (magnitude - deadZone) / (1.0f - deadZone));
    return {x / magnitude * normalizedMagnitude, y / magnitude * normalizedMagnitude};
}
