#ifndef MECRAFT_ECS_INPUT_FRAME_STATE_H
#define MECRAFT_ECS_INPUT_FRAME_STATE_H

#include "../../player/ActionMap.h"

#include <algorithm>
#include <cmath>

class InputContextManager;

namespace ecs {

constexpr float kGamepadLookMultiplier = 50.0f;

/// Applies a nonlinear response curve to a normalized gamepad look axis so fine aiming near the center
/// is precise while full deflection turns briskly.
/// @param value Processed stick axis value in [-1, 1].
/// @return Curved axis value in [-1, 1] with the same sign as value.
inline float applyGamepadLookCurve(const float value) {
    const float clamped = std::clamp(value, -1.0f, 1.0f);
    const float magnitude = std::abs(clamped);
    if (magnitude <= 0.0f) {
        return 0.0f;
    }
    const float curved = 0.25f * magnitude + 0.75f * std::pow(magnitude, 2.2f);
    return clamped < 0.0f ? -curved : curved;
}

/// Converts a normalized gamepad look axis value into a pixel-equivalent look delta.
/// @param value Processed stick axis value in [-1, 1].
/// @return Look delta scaled by the gamepad look multiplier.
inline float gamepadLookDelta(const float value) {
    return applyGamepadLookCurve(value) * kGamepadLookMultiplier;
}

/// Singleton context stored in the registry.
/// Populated each fixed step by InputSamplingSystem before any gameplay systems run.
struct InputFrameState {
    // Raw axis values sampled from InputContextManager
    float verticalAxis = 0.0f;
    float horizontalAxis = 0.0f;
    float lookX = 0.0f;
    float lookY = 0.0f;
    InputDevice lookXSource = InputDevice::Mouse;
    InputDevice lookYSource = InputDevice::Mouse;

    // Action states
    bool jump = false;
    bool jumpDoubleTap = false;
    bool sprint = false;
    bool sprintDoubleTap = false;
    bool sprintLatched = false; // Transient double-tap W sprint latch cleared when forward input stops or movement stops.
    bool crouch = false;
    bool attack = false;
    bool useItem = false;
    bool blockInteractionConsumedUseItem = false; // Set when gameplay state handled a right-click interaction this tick.
    bool inventory = false;
    bool menu = false;
    bool openCommand = false;
    bool toggleViewMode = false;
    bool hotbar[9] = {};
    double hotbarScrollDelta = 0.0;

    /// Whether gameplay context is currently active (i.e. not in UI/Pause).
    bool gameplayContextActive = true;
};

} // namespace ecs

#endif // MECRAFT_ECS_INPUT_FRAME_STATE_H
