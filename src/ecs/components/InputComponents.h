#ifndef MECRAFT_ECS_INPUT_COMPONENTS_H
#define MECRAFT_ECS_INPUT_COMPONENTS_H

#include <glm/glm.hpp>

namespace ecs {

struct MoveIntentComponent {
    glm::vec2 move{0.0f}; // world-space X/Z wish direction
    bool wantsJump = false;
    bool wantsSprint = false;
    bool wantsCrouch = false;
    bool toggleFlightMode = false;
};

/// Per-player toggle control mode configuration and transient latch/edge tracking state.
struct PlayerControlSettingsComponent {
    bool toggleSprint = false;
    bool toggleCrouch = false;
    bool sprintToggleLatched = false;
    bool crouchToggleLatched = false;
    bool prevSprintInput = false;
    bool prevCrouchInput = false;
};

struct LookIntentComponent {
    float deltaX = 0.0f; // horizontal mouse delta
    float deltaY = 0.0f; // vertical mouse delta
};

struct HotbarIntentComponent {
    bool slotSelected[9] = {}; // Hotbar1~9 triggered
    float scrollDelta = 0.0f; // Exact wheel delta for this fixed tick.
    float scrollAccumulator = 0.0f; // Persistent fractional wheel accumulator carried across ticks.
};

struct BlockActionIntentComponent {
    bool wantsBreak = false;
    bool wantsPlace = false;
};

} // namespace ecs

#endif // MECRAFT_ECS_INPUT_COMPONENTS_H
