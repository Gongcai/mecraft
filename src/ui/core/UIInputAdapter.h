#pragma once

#include "UIEventResult.h"
#include "UIInputEvent.h"

class InputContextManager;
struct InputSnapshot;
class UIRenderer;

struct UIInputRouteResult {
    UIEventResult aggregate = UIEventResult::Ignored;
    UIEventResult primaryDown = UIEventResult::Ignored;
    bool primaryPressed = false;
    bool secondaryPressed = false;
    bool primaryReleased = false;
    bool secondaryReleased = false;
};

// Explicit pointer tracking state used by routeInput to suppress redundant hover moves.
struct UIInputPointerState {
    float lastX = -1.0f;
    float lastY = -1.0f;
    bool initialized = false;
};

namespace UIInputAdapter {
// Resets the shared pointer tracking state used by the default routeInput overload.
void resetState();

UIInputRouteResult routeInput(UIRenderer& renderer, const InputSnapshot& snapshot, const InputContextManager& context);
UIInputRouteResult routeInput(UIInputPointerState& pointerState, UIRenderer& renderer, const InputSnapshot& snapshot,
                              const InputContextManager& context);
}
