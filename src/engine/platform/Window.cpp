#include "Window.h"

#include "../../Diagnostics.h"

#include <GLFW/glfw3.h>
#include <cstdint>
#include <iostream>

namespace {

uint32_t g_glfwPlatformRefCount = 0u;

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

    glfwGetWindowPos(m_window, &m_windowedX, &m_windowedY);
    glfwGetWindowSize(m_window, &m_windowedWidth, &m_windowedHeight);
    m_fullscreen = false;
    return true;
}

void Window::destroy() {
    if (m_window != nullptr) {
        glfwDestroyWindow(m_window);
        m_window = nullptr;
    }

    m_windowedX = 0;
    m_windowedY = 0;
    m_windowedWidth = 0;
    m_windowedHeight = 0;
    m_fullscreen = false;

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
    if (m_window == nullptr) {
        return {0, 0};
    }
    int windowWidth = 0;
    int windowHeight = 0;
    glfwGetWindowSize(m_window, &windowWidth, &windowHeight);
    return {windowWidth, windowHeight};
}

Window::FramebufferSize Window::getFramebufferSize() const {
    if (m_window == nullptr) {
        return {0, 0};
    }
    int framebufferWidth = 0;
    int framebufferHeight = 0;
    glfwGetFramebufferSize(m_window, &framebufferWidth, &framebufferHeight);
    return {framebufferWidth, framebufferHeight};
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
    return error == GLFW_NO_ERROR && m_fullscreen == enabled;
}

bool Window::isFullscreen() const {
    return m_window != nullptr && m_fullscreen;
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
