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

    /// Returns the cached logical window size in screen coordinates, updated via GLFW callbacks.
    /// @return Window dimensions, or {0, 0} when no live window exists or while iconified.
    [[nodiscard]] WindowSize getWindowSize() const;

    /// Returns the cached framebuffer size in pixels, updated via GLFW callbacks.
    /// @return Framebuffer dimensions, or {0, 0} when no live window exists or while iconified.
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

    /// Reports whether the window is currently iconified (minimized).
    /// @return True when a live window exists and GLFW has reported it as iconified.
    [[nodiscard]] bool isIconified() const;

    /// Reports whether the current GLFW platform can perform a fullscreen state change.
    /// @return True when a live window and a usable monitor mode are available.
    [[nodiscard]] bool fullscreenControlAvailable() const;

    /// Returns the underlying native GLFW window handle, or nullptr when not created.
    [[nodiscard]] GLFWwindow* getHandle() const;

private:
    /// Queries GLFW once to synchronize cached window and framebuffer dimensions.
    void refreshCachedSizes();

    /// Queries GLFW once to synchronize cached dimensions and iconified state.
    void refreshCachedMetrics();

    /// GLFW window size callback updating cached logical dimensions and chaining prior handlers.
    static void windowSizeCallback(GLFWwindow* window, int width, int height);

    /// GLFW framebuffer size callback updating cached pixel dimensions and chaining prior handlers.
    static void framebufferSizeCallback(GLFWwindow* window, int width, int height);

    /// GLFW iconify callback updating minimized state, refreshing sizes on restore, and chaining prior handlers.
    static void windowIconifyCallback(GLFWwindow* window, int iconified);

    GLFWwindow* m_window = nullptr;
    bool m_platformInitialized = false;
    int m_windowedX = 0;
    int m_windowedY = 0;
    int m_windowedWidth = 0;
    int m_windowedHeight = 0;
    int m_windowWidth = 0;
    int m_windowHeight = 0;
    int m_framebufferWidth = 0;
    int m_framebufferHeight = 0;
    bool m_fullscreen = false;
    bool m_iconified = false;
};
