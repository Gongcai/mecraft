#include "InputContextManager.h"

#include <cmath>

InputContextManager::InputContextManager(ActionMap& actionMap, const InputManager& inputManager)
    : m_actionMap(actionMap), m_inputManager(inputManager) {
    m_contextStack.push_back({InputContextType::Gameplay, defaultBlocksLowerContexts(InputContextType::Gameplay)});
}

bool InputContextManager::defaultBlocksLowerContexts(const InputContextType context) {
    return context == InputContextType::UI || context == InputContextType::Pause;
}

void InputContextManager::pushContext(const InputContextType context) {
    pushContext(context, defaultBlocksLowerContexts(context));
}

void InputContextManager::pushContext(const InputContextType context, const bool blocksLowerContexts) {
    m_contextStack.push_back({context, blocksLowerContexts});
}

void InputContextManager::popContext() {
    if (m_contextStack.size() > 1u) {
        m_contextStack.pop_back();
    }
}

void InputContextManager::switchContext(const InputContextType context) {
    const ContextEntry entry{context, defaultBlocksLowerContexts(context)};
    if (!m_contextStack.empty()) {
        m_contextStack.back() = entry;
    } else {
        m_contextStack.push_back(entry);
    }
}

InputContextType InputContextManager::getCurrentContext() const {
    if (m_contextStack.empty()) {
        return InputContextType::Gameplay;
    }
    return m_contextStack.back().context;
}

bool InputContextManager::isContextActive(const InputContextType context) const {
    for (const ContextEntry& entry : m_contextStack) {
        if (entry.context == context) {
            return true;
        }
    }
    return false;
}

bool InputContextManager::isActionTriggered(const Action action) const {
    const InputSnapshot& snapshot = m_inputManager.snapshot();
    for (auto it = m_contextStack.rbegin(); it != m_contextStack.rend(); ++it) {
        if (m_actionMap.isActionTriggered(action, it->context, snapshot)) {
            return true;
        }
        if (it->blocksLowerContexts) {
            break;
        }
    }
    return false;
}

bool InputContextManager::isActionHeld(const Action action) const {
    const InputSnapshot& snapshot = m_inputManager.snapshot();
    for (auto it = m_contextStack.rbegin(); it != m_contextStack.rend(); ++it) {
        if (m_actionMap.isActionHeld(action, it->context, snapshot)) {
            return true;
        }
        if (it->blocksLowerContexts) {
            break;
        }
    }
    return false;
}

bool InputContextManager::isActionDoubleTapped(const Action action) const {
    const InputSnapshot& snapshot = m_inputManager.snapshot();
    for (auto it = m_contextStack.rbegin(); it != m_contextStack.rend(); ++it) {
        if (m_actionMap.isActionDoubleTapped(action, it->context, snapshot)) {
            return true;
        }
        if (it->blocksLowerContexts) {
            break;
        }
    }
    return false;
}

AxisSample InputContextManager::getAxisSample(const Axis axis) const {
    const InputSnapshot& snapshot = m_inputManager.snapshot();
    for (auto it = m_contextStack.rbegin(); it != m_contextStack.rend(); ++it) {
        const AxisSample sample = m_actionMap.getAxisSample(axis, it->context, snapshot);
        if (std::abs(sample.value) > 1.0e-6f) {
            return sample;
        }
        if (it->blocksLowerContexts) {
            break;
        }
    }
    return {};
}

float InputContextManager::getAxisValue(const Axis axis) const {
    return getAxisSample(axis).value;
}

float InputContextManager::getMouseX() const {
    return m_inputManager.snapshot().mousePosition.x;
}

float InputContextManager::getMouseY() const {
    return m_inputManager.snapshot().mousePosition.y;
}
