#include "Window.h"

#include "../../Diagnostics.h"

#include <GLFW/glfw3.h>
#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

namespace {

uint32_t g_glfwPlatformRefCount = 0u;

/// Callback binding associating a GLFWwindow handle with its owning Window and chained prior callbacks.
struct WindowCallbackBinding {
    GLFWwindow* handle = nullptr;
    Window* owner = nullptr;
    GLFWwindowsizefun prevWindowSizeCallback = nullptr;
    GLFWframebuffersizefun prevFramebufferSizeCallback = nullptr;
    GLFWwindowiconifyfun prevWindowIconifyCallback = nullptr;
};

/// Process-local registry mapping GLFWwindow handles to Window instances without occupying glfwSetWindowUserPointer.
std::vector<WindowCallbackBinding>& windowRegistry() {
    static std::vector<WindowCallbackBinding> registry;
    return registry;
}

/// Finds the callback binding registered for a given GLFWwindow handle, or nullptr if unregistered.
WindowCallbackBinding* findWindowBinding(GLFWwindow* window) {
    if (window == nullptr) {
        return nullptr;
    }
    auto& registry = windowRegistry();
    for (WindowCallbackBinding& entry : registry) {
        if (entry.handle == window) {
            return &entry;
        }
    }
    return nullptr;
}

/// Inserts or updates the registry binding for a GLFWwindow handle.
WindowCallbackBinding& registerWindowBinding(GLFWwindow* window, Window* owner) {
    if (WindowCallbackBinding* existing = findWindowBinding(window)) {
        existing->owner = owner;
        existing->prevWindowSizeCallback = nullptr;
        existing->prevFramebufferSizeCallback = nullptr;
        existing->prevWindowIconifyCallback = nullptr;
        return *existing;
    }
    auto& registry = windowRegistry();
    registry.push_back({window, owner, nullptr, nullptr, nullptr});
    return registry.back();
}

/// Removes the registry binding owned by owner for window and returns the removed entry for callback restoration.
std::optional<WindowCallbackBinding> unregisterWindowBinding(GLFWwindow* window, const Window* owner) {
    auto& registry = windowRegistry();
    for (auto it = registry.begin(); it != registry.end(); ++it) {
        if (it->handle == window && it->owner == owner) {
            const WindowCallbackBinding removed = *it;
            registry.erase(it);
            return removed;
        }
    }
    return std::nullopt;
}

/// Logs GLFW error diagnostics to stderr.
void glfwErrorCallback(int error, const char* description) {
    MECRAFT_LOG_STREAM(std::cerr << "GLFW error " << error << ": " << (description != nullptr ? description : "unknown")
                                 << "\n");
}

} // namespace

Window::~Window() {
    destroy();
}

bool Window::initializePlatform() {
    if (m_platformInitialized) {
        return true;
    }

    if (g_glfwPlatformRefCount == 0u) {
        glfwSetErrorCallback(glfwErrorCallback);
        if (!glfwInit()) {
            const char* description = nullptr;
            const int error = glfwGetError(&description);
            MECRAFT_LOG_STREAM(std::cerr << "Failed to initialize GLFW");
            if (error != GLFW_NO_ERROR) {
                MECRAFT_LOG_STREAM(std::cerr << " (" << error << ": "
                                             << (description != nullptr ? description : "unknown") << ")");
            }
            MECRAFT_LOG_STREAM(std::cerr << "\n");
            return false;
        }
    }

    ++g_glfwPlatformRefCount;
    m_platformInitialized = true;
    return true;
}

bool Window::create(const int width, const int height, const char* title) {
    if (!m_platformInitialized || m_window != nullptr) {
        MECRAFT_LOG_STREAM(std::cerr << "Window creation requires an initialized platform and no existing window\n");
        return false;
    }
    if (width <= 0 || height <= 0 || title == nullptr) {
        MECRAFT_LOG_STREAM(std::cerr << "Window creation requires positive dimensions and a non-null title\n");
        return false;
    }

    m_window = glfwCreateWindow(width, height, title, nullptr, nullptr);
    if (m_window == nullptr) {
        const char* description = nullptr;
        const int error = glfwGetError(&description);
        MECRAFT_LOG_STREAM(std::cerr << "Failed to create GLFW window");
        if (error != GLFW_NO_ERROR) {
            MECRAFT_LOG_STREAM(std::cerr << " (" << error << ": " << (description != nullptr ? description : "unknown")
                                         << ")");
        }
        MECRAFT_LOG_STREAM(std::cerr << "\n");
        return false;
    }

    WindowCallbackBinding& binding = registerWindowBinding(m_window, this);
    const GLFWwindowsizefun prevWindowSize = glfwSetWindowSizeCallback(m_window, &Window::windowSizeCallback);
    const GLFWframebuffersizefun prevFramebufferSize =
        glfwSetFramebufferSizeCallback(m_window, &Window::framebufferSizeCallback);
    const GLFWwindowiconifyfun prevWindowIconify =
        glfwSetWindowIconifyCallback(m_window, &Window::windowIconifyCallback);
    binding.prevWindowSizeCallback = prevWindowSize == &Window::windowSizeCallback ? nullptr : prevWindowSize;
    binding.prevFramebufferSizeCallback =
        prevFramebufferSize == &Window::framebufferSizeCallback ? nullptr : prevFramebufferSize;
    binding.prevWindowIconifyCallback =
        prevWindowIconify == &Window::windowIconifyCallback ? nullptr : prevWindowIconify;

    refreshCachedMetrics();
    glfwGetWindowPos(m_window, &m_windowedX, &m_windowedY);
    m_windowedWidth = m_windowWidth;
    m_windowedHeight = m_windowHeight;
    m_fullscreen = false;
    return true;
}

void Window::destroy() {
    if (m_window != nullptr) {
        if (const std::optional<WindowCallbackBinding> binding = unregisterWindowBinding(m_window, this)) {
            glfwSetWindowSizeCallback(m_window, binding->prevWindowSizeCallback);
            glfwSetFramebufferSizeCallback(m_window, binding->prevFramebufferSizeCallback);
            glfwSetWindowIconifyCallback(m_window, binding->prevWindowIconifyCallback);
        }
        glfwDestroyWindow(m_window);
        m_window = nullptr;
    }

    m_windowedX = 0;
    m_windowedY = 0;
    m_windowedWidth = 0;
    m_windowedHeight = 0;
    m_windowWidth = 0;
    m_windowHeight = 0;
    m_framebufferWidth = 0;
    m_framebufferHeight = 0;
    m_fullscreen = false;
    m_iconified = false;

    if (m_platformInitialized) {
        m_platformInitialized = false;
        if (g_glfwPlatformRefCount > 0u) {
            --g_glfwPlatformRefCount;
            if (g_glfwPlatformRefCount == 0u) {
                glfwTerminate();
            }
        }
    }
}

bool Window::shouldClose() const {
    if (m_window == nullptr) {
        return true;
    }
    return glfwWindowShouldClose(m_window) == GLFW_TRUE;
}

void Window::pollEvents() {
    if (!m_platformInitialized) {
        return;
    }
    glfwPollEvents();
}

Window::WindowSize Window::getWindowSize() const {
    if (m_window == nullptr || m_iconified) {
        return {0, 0};
    }
    return {m_windowWidth, m_windowHeight};
}

Window::FramebufferSize Window::getFramebufferSize() const {
    if (m_window == nullptr || m_iconified) {
        return {0, 0};
    }
    return {m_framebufferWidth, m_framebufferHeight};
}

int Window::getWidth() const {
    return getFramebufferSize().width;
}

int Window::getHeight() const {
    return getFramebufferSize().height;
}

float Window::getAspectRatio() const {
    const FramebufferSize size = getFramebufferSize();
    if (size.width <= 0 || size.height <= 0) {
        return 0.0f;
    }
    return static_cast<float>(size.width) / static_cast<float>(size.height);
}

void Window::setTitle(const std::string& title) const {
    if (m_window == nullptr) {
        return;
    }
    glfwSetWindowTitle(m_window, title.c_str());
}

bool Window::setFullscreen(const bool enabled) {
    if (m_window == nullptr) {
        return false;
    }
    if (enabled == m_fullscreen) {
        return true;
    }

    (void)glfwGetError(nullptr);
    if (enabled) {
        GLFWmonitor* const monitor = glfwGetPrimaryMonitor();
        const GLFWvidmode* const mode = monitor != nullptr ? glfwGetVideoMode(monitor) : nullptr;
        if (monitor == nullptr || mode == nullptr) {
            return false;
        }
        glfwGetWindowPos(m_window, &m_windowedX, &m_windowedY);
        glfwGetWindowSize(m_window, &m_windowedWidth, &m_windowedHeight);
        if (m_windowedWidth <= 0 || m_windowedHeight <= 0) {
            return false;
        }
        glfwSetWindowMonitor(m_window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
    } else {
        if (m_windowedWidth <= 0 || m_windowedHeight <= 0) {
            return false;
        }
        glfwSetWindowMonitor(m_window, nullptr, m_windowedX, m_windowedY, m_windowedWidth, m_windowedHeight,
                             GLFW_DONT_CARE);
    }

    const int error = glfwGetError(nullptr);
    m_fullscreen = glfwGetWindowMonitor(m_window) != nullptr;
    refreshCachedMetrics();
    return error == GLFW_NO_ERROR && m_fullscreen == enabled;
}

bool Window::isFullscreen() const {
    return m_window != nullptr && m_fullscreen;
}

bool Window::isIconified() const {
    return m_window != nullptr && m_iconified;
}

bool Window::fullscreenControlAvailable() const {
    if (m_window == nullptr) {
        return false;
    }
    if (m_fullscreen) {
        return true;
    }
    GLFWmonitor* const monitor = glfwGetPrimaryMonitor();
    return monitor != nullptr && glfwGetVideoMode(monitor) != nullptr;
}

GLFWwindow* Window::getHandle() const {
    return m_window;
}

void Window::refreshCachedSizes() {
    if (m_window == nullptr) {
        m_windowWidth = 0;
        m_windowHeight = 0;
        m_framebufferWidth = 0;
        m_framebufferHeight = 0;
        return;
    }
    glfwGetWindowSize(m_window, &m_windowWidth, &m_windowHeight);
    glfwGetFramebufferSize(m_window, &m_framebufferWidth, &m_framebufferHeight);
}

void Window::refreshCachedMetrics() {
    if (m_window == nullptr) {
        m_windowWidth = 0;
        m_windowHeight = 0;
        m_framebufferWidth = 0;
        m_framebufferHeight = 0;
        m_iconified = false;
        return;
    }
    refreshCachedSizes();
    m_iconified = glfwGetWindowAttrib(m_window, GLFW_ICONIFIED) == GLFW_TRUE;
}

void Window::windowSizeCallback(GLFWwindow* window, const int width, const int height) {
    GLFWwindowsizefun prevCallback = nullptr;
    if (WindowCallbackBinding* binding = findWindowBinding(window)) {
        prevCallback = binding->prevWindowSizeCallback;
        if (binding->owner != nullptr) {
            binding->owner->m_windowWidth = width;
            binding->owner->m_windowHeight = height;
        }
    }
    if (prevCallback != nullptr) {
        prevCallback(window, width, height);
    }
}

void Window::framebufferSizeCallback(GLFWwindow* window, const int width, const int height) {
    GLFWframebuffersizefun prevCallback = nullptr;
    if (WindowCallbackBinding* binding = findWindowBinding(window)) {
        prevCallback = binding->prevFramebufferSizeCallback;
        if (binding->owner != nullptr) {
            binding->owner->m_framebufferWidth = width;
            binding->owner->m_framebufferHeight = height;
        }
    }
    if (prevCallback != nullptr) {
        prevCallback(window, width, height);
    }
}

void Window::windowIconifyCallback(GLFWwindow* window, const int iconified) {
    GLFWwindowiconifyfun prevCallback = nullptr;
    if (WindowCallbackBinding* binding = findWindowBinding(window)) {
        prevCallback = binding->prevWindowIconifyCallback;
        if (binding->owner != nullptr) {
            const bool isIconified = iconified == GLFW_TRUE;
            binding->owner->m_iconified = isIconified;
            if (!isIconified) {
                binding->owner->refreshCachedSizes();
            }
        }
    }
    if (prevCallback != nullptr) {
        prevCallback(window, iconified);
    }
}
