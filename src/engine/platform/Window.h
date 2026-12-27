#pragma once

#include <string>

struct GLFWwindow;

/// RAII wrapper around a GLFW platform window and its fullscreen placement state.
class Window {
public:
    /// Logical window dimensions in screen coordinates.
    struct WindowSize {
        int width = 0;
        int height = 0;
    };

    /// Backing framebuffer dimensions in pixels.
    struct FramebufferSize {
        int width = 0;
        int height = 0;
    };

    Window() = default;
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&&) = delete;
    Window& operator=(Window&&) = delete;

    /// Initializes the underlying GLFW platform library with process-wide reference counting.
    /// @return True when GLFW is initialized and ready to create windows.
    [[nodiscard]] bool initializePlatform();

    /// Creates a windowed GLFW window using the requested initial dimensions and title.
    /// @param width Initial window width in screen coordinates; must be positive.
    /// @param height Initial window height in screen coordinates; must be positive.
    /// @param title UTF-8 window title string; must not be null.
    /// @return True when the window is created successfully.
    [[nodiscard]] bool create(int width, int height, const char* title);

    /// Destroys the owned GLFW window and releases this instance's GLFW platform reference.
    void destroy();

    /// Reports whether the window should close.
    /// @return True when no live window exists or GLFW has flagged window closure.
    [[nodiscard]] bool shouldClose() const;

    /// Polls pending platform window and input events.
    void pollEvents();

    /// Queries the current logical window size in screen coordinates.
    /// @return Window dimensions, or {0, 0} when no live window exists.
    [[nodiscard]] WindowSize getWindowSize() const;

    /// Queries the current framebuffer size in pixels.
    /// @return Framebuffer dimensions, or {0, 0} when no live window exists.
    [[nodiscard]] FramebufferSize getFramebufferSize() const;

    /// Returns the current framebuffer width in pixels.
    [[nodiscard]] int getWidth() const;

    /// Returns the current framebuffer height in pixels.
    [[nodiscard]] int getHeight() const;

    /// Computes framebuffer width divided by height, or 0.0f while minimized or uninitialized.
    [[nodiscard]] float getAspectRatio() const;

    /// Updates the native window title when a live window exists.
    /// @param title New UTF-8 window title.
    void setTitle(const std::string& title) const;

    /// Changes the GLFW window between its saved windowed placement and primary-monitor mode.
    /// @param enabled True requests fullscreen mode; false restores the saved windowed placement.
    /// @return True when GLFW reports the requested monitor attachment state.
    [[nodiscard]] bool setFullscreen(bool enabled);

    /// Reports whether the window is currently attached to a monitor.
    /// @return True while the GLFW window is in fullscreen mode.
    [[nodiscard]] bool isFullscreen() const;

    /// Reports whether the current GLFW platform can perform a fullscreen state change.
    /// @return True when a live window and a usable monitor mode are available.
    [[nodiscard]] bool fullscreenControlAvailable() const;

    /// Returns the underlying native GLFW window handle, or nullptr when not created.
    [[nodiscard]] GLFWwindow* getHandle() const;

private:
    GLFWwindow* m_window = nullptr;
    bool m_platformInitialized = false;
    int m_windowedX = 0;
    int m_windowedY = 0;
    int m_windowedWidth = 0;
    int m_windowedHeight = 0;
    bool m_fullscreen = false;
};
