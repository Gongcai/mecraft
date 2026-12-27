#pragma once

#include <vector>

#include "ActionMap.h"

/// Manages a stack of input contexts and queries actions/axes against the active context hierarchy.
///
/// Modal contexts (UI and Pause by default) block input propagation to lower contexts on the stack so
/// menus and pause screens do not leak keystrokes or look axes into gameplay.
class InputContextManager {
public:
    /// Constructs the context manager with Gameplay as the base context.
    /// @param actionMap Binding table queried for actions and axes.
    /// @param inputManager Live input manager providing per-frame snapshots.
    InputContextManager(ActionMap& actionMap, const InputManager& inputManager);

    /// Pushes a context onto the stack using its default blocking policy (UI and Pause block lower contexts).
    /// @param context Context type to activate on top of the stack.
    void pushContext(InputContextType context);

    /// Pushes a context onto the stack with an explicit lower-context blocking policy.
    /// @param context Context type to activate on top of the stack.
    /// @param blocksLowerContexts When true, queries stop after evaluating this layer.
    void pushContext(InputContextType context, bool blocksLowerContexts);

    /// Pops the topmost context while preserving the base context.
    void popContext();

    /// Replaces the topmost context using its default blocking policy.
    /// @param context Replacement context type.
    void switchContext(InputContextType context);

    /// Returns the topmost active context on the stack.
    [[nodiscard]] InputContextType getCurrentContext() const;

    /// Reports whether the specified context appears anywhere on the stack.
    [[nodiscard]] bool isContextActive(InputContextType context) const;

    /// Evaluates whether an action triggered this frame according to its configured TriggerType.
    [[nodiscard]] bool isActionTriggered(Action action) const;

    /// Evaluates whether any control bound to an action is currently held in the active context layers.
    [[nodiscard]] bool isActionHeld(Action action) const;

    /// Evaluates whether an action triggered a DoubleTap binding in the active context layers.
    [[nodiscard]] bool isActionDoubleTapped(Action action) const;

    /// Evaluates the first non-zero axis sample and its source device across active context layers.
    [[nodiscard]] AxisSample getAxisSample(Axis axis) const;

    /// Evaluates the first non-zero axis value across active context layers.
    [[nodiscard]] float getAxisValue(Axis axis) const;

    /// Returns the current cursor X coordinate from the active snapshot.
    [[nodiscard]] float getMouseX() const;

    /// Returns the current cursor Y coordinate from the active snapshot.
    [[nodiscard]] float getMouseY() const;

private:
    struct ContextEntry {
        InputContextType context = InputContextType::Gameplay;
        bool blocksLowerContexts = false;
    };

    /// Returns the default blocking policy for a context type.
    [[nodiscard]] static bool defaultBlocksLowerContexts(InputContextType context);

    std::vector<ContextEntry> m_contextStack;
    ActionMap& m_actionMap;
    const InputManager& m_inputManager;
};
