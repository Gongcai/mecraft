#include "renderer/targets/DeferredRenderTargets.h"
#include "renderer/rhi/RhiCommandListPool.h"
#include "renderer/rhi/RhiDevice.h"
#include "renderer/rhi/gl/GlRhiDevice.h"

#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include <iostream>
#include <memory>

namespace {
GLFWwindow* g_testWindow = nullptr;

[[nodiscard]] bool requireTrue(const bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
    }
    return condition;
}

RhiDeviceDesc makeDeviceDesc() {
    RhiDeviceDesc desc;
    desc.nativeWindow = g_testWindow;
    desc.width = 64;
    desc.height = 64;
    return desc;
}

class GlTestContext {
public:
    ~GlTestContext() { shutdown(); }

    [[nodiscard]] bool init() {
        if (!glfwInit()) {
            std::cerr << "GLFW must initialize for deferred render target tests\n";
            return false;
        }
        m_glfwInitialized = true;

        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        m_window = glfwCreateWindow(64, 64, "deferred_render_targets_test", nullptr, nullptr);
        if (m_window == nullptr) {
            std::cerr << "hidden GLFW OpenGL test window must be created\n";
            shutdown();
            return false;
        }

        glfwMakeContextCurrent(m_window);
        g_testWindow = m_window;
        if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress))) {
            std::cerr << "GLAD must load OpenGL symbols for deferred render target tests\n";
            shutdown();
            return false;
        }
        if (!GLAD_GL_VERSION_4_5) {
            std::cerr << "OpenGL 4.5 must be available for deferred render target tests\n";
            shutdown();
            return false;
        }
        return true;
    }

private:
    void shutdown() {
        if (m_window != nullptr) {
            g_testWindow = nullptr;
            glfwDestroyWindow(m_window);
            m_window = nullptr;
        }
        if (m_glfwInitialized) {
            glfwTerminate();
            m_glfwInitialized = false;
        }
    }

    GLFWwindow* m_window = nullptr;
    bool m_glfwInitialized = false;
};

[[nodiscard]] bool ssgiViewsInvalid(const DeferredRenderTargets& targets) {
    return !targets.ssgiTextureViewHandle().isValid() && !targets.ssgiHalfResTextureViewHandle().isValid() &&
           !targets.ssgiDenoiseTextureViewHandle(0).isValid() &&
           !targets.ssgiDenoiseTextureViewHandle(1).isValid() &&
           !targets.ssgiHistoryTexturePrevViewHandle().isValid() &&
           !targets.ssgiMomentsHistoryTexturePrevViewHandle().isValid() &&
           !targets.ssgiTemporalTextureViewHandle().isValid() &&
           !targets.ssgiTemporalMomentsTextureViewHandle().isValid();
}

[[nodiscard]] bool ssgiTexturesInvalid(const DeferredRenderTargets& targets) {
    return !targets.ssgiTextureHandle().isValid() && !targets.ssgiHalfResTextureHandle().isValid() &&
           !targets.ssgiDenoiseTextureHandle(0).isValid() && !targets.ssgiDenoiseTextureHandle(1).isValid() &&
           !targets.ssgiHistoryTextureHandle().isValid() && !targets.ssgiHistoryTexturePrevHandle().isValid() &&
           !targets.ssgiMomentsHistoryTextureHandle().isValid() &&
           !targets.ssgiMomentsHistoryTexturePrevHandle().isValid() && !targets.ssgiTemporalTextureHandle().isValid() &&
           !targets.ssgiTemporalMomentsTextureHandle().isValid();
}

[[nodiscard]] bool ssgiTexturesValid(const DeferredRenderTargets& targets) {
    return targets.ssgiTextureHandle().isValid() && targets.ssgiHalfResTextureHandle().isValid() &&
           targets.ssgiDenoiseTextureHandle(0).isValid() && targets.ssgiDenoiseTextureHandle(1).isValid() &&
           targets.ssgiHistoryTextureHandle().isValid() && targets.ssgiHistoryTexturePrevHandle().isValid() &&
           targets.ssgiMomentsHistoryTextureHandle().isValid() &&
           targets.ssgiMomentsHistoryTexturePrevHandle().isValid() && targets.ssgiTemporalTextureHandle().isValid() &&
           targets.ssgiTemporalMomentsTextureHandle().isValid();
}

[[nodiscard]] bool viewMatchesTexture(RhiDevice& device, const RhiTextureViewHandle view,
                                      const RhiTextureHandle texture) {
    RhiTextureViewDesc desc;
    return view.isValid() && texture.isValid() && device.getTextureViewDesc(view, desc) &&
           desc.texture.index == texture.index && desc.texture.generation == texture.generation;
}

bool settleDevice(RhiDevice& device, RhiCommandListPool& pool) {
    device.waitIdle();
    return requireTrue(pool.reset(), "command list pool must reset after waiting for submissions");
}

bool testSsgiOnDemandAllocation() {
    GlTestContext context;
    if (!requireTrue(context.init(), "OpenGL test context must initialize for SSGI target tests")) {
        return false;
    }

    GlRhiDevice device;
    if (!requireTrue(device.init(makeDeviceDesc()), "OpenGL RHI device must initialize for SSGI target tests")) {
        return false;
    }
    std::unique_ptr<RhiCommandListPool> pool = device.createCommandListPool({"DeferredTargetsTest.Pool", 1u, 64u * 1024u});
    if (!requireTrue(pool != nullptr, "deferred render target test command pool must be created")) {
        device.shutdown();
        return false;
    }

    DeferredRenderTargets targets;
    if (!requireTrue(targets.init(device, *pool), "deferred render targets must initialize")) {
        device.shutdown();
        return false;
    }
    if (!requireTrue(targets.loadAtmosphereLut("assets/textures/atmosphere/Final.lut"),
                     "atmosphere LUT must load for persistent target registration")) {
        targets.shutdown();
        device.shutdown();
        return false;
    }

    bool passed = true;
    // Disabled SSGI must not allocate any of its ten persistent textures or views.
    passed = requireTrue(targets.ensureSize(320, 180, 256, false), "initial size with SSGI disabled must succeed") &&
             passed;
    passed = requireTrue(settleDevice(device, *pool), "settle initial state initialization") && passed;
    passed = requireTrue(targets.isReady() && !targets.isSsgiEnabled(),
                         "targets must be ready with SSGI disabled when requested disabled") &&
             passed;
    passed = requireTrue(ssgiTexturesInvalid(targets) && ssgiViewsInvalid(targets),
                         "SSGI disabled must leave every SSGI handle and view invalid") &&
             passed;
    const size_t baselineStateCount = targets.trackedTextureStateCount();
    passed = requireTrue(!targets.ensureSsgiTextureView(device) && !targets.ensureSsgiHalfResTextureView(device) &&
                             !targets.ensureSsgiDenoiseTextureView(device, 0) &&
                             !targets.ensureSsgiDenoiseTextureView(device, 1) &&
                             !targets.ensureSsgiTemporalTextureViews(device) &&
                             !targets.ensureSsgiHistoryTextureViews(device),
                         "SSGI view helpers must reject released SSGI textures") &&
             passed;
    passed = requireTrue(ssgiViewsInvalid(targets) &&
                             targets.trackedTextureStateCount() == baselineStateCount,
                         "failed SSGI view ensure calls must not create views or state entries") &&
             passed;

    // Enabling SSGI at the same extent allocates all ten textures, initializes
    // their states, and requests a history clear.
    passed = requireTrue(targets.ensureSize(320, 180, 256, true), "same-size SSGI enable must succeed") && passed;
    passed = requireTrue(settleDevice(device, *pool), "settle SSGI state initialization") && passed;
    const bool firstEnabled = targets.isSsgiEnabled();
    passed = requireTrue(firstEnabled && ssgiTexturesValid(targets),
                         "SSGI enable must allocate every SSGI texture at the current extent") &&
             passed;
    passed = requireTrue(targets.trackedTextureStateCount() == baselineStateCount + 10u,
                         "SSGI enable must register exactly ten texture states") &&
             passed;
    passed = requireTrue(targets.consumeRebuiltFlag(),
                         "SSGI enable must request a temporal history rebuild/clear") &&
             passed;
    passed = requireTrue(targets.ssgiHistoryIndex() == 0, "SSGI enable must reset the history index") && passed;
    const RhiTextureHandle firstSsgiHandle = targets.ssgiTextureHandle();
    const RhiTextureHandle firstHalfResHandle = targets.ssgiHalfResTextureHandle();
    passed = requireTrue(targets.ensureSsgiTextureView(device) && targets.ensureSsgiHalfResTextureView(device) &&
                             targets.ensureSsgiDenoiseTextureView(device, 0) &&
                             targets.ensureSsgiDenoiseTextureView(device, 1) &&
                             targets.ensureSsgiTemporalTextureViews(device) &&
                             targets.ensureSsgiHistoryTextureViews(device),
                         "SSGI views must be creatable while SSGI targets are allocated") &&
             passed;
    passed = requireTrue(viewMatchesTexture(device, targets.ssgiTextureViewHandle(), targets.ssgiTextureHandle()) &&
                             viewMatchesTexture(device, targets.ssgiHalfResTextureViewHandle(),
                                                targets.ssgiHalfResTextureHandle()) &&
                             viewMatchesTexture(device, targets.ssgiDenoiseTextureViewHandle(0),
                                                targets.ssgiDenoiseTextureHandle(0)) &&
                             viewMatchesTexture(device, targets.ssgiDenoiseTextureViewHandle(1),
                                                targets.ssgiDenoiseTextureHandle(1)) &&
                             viewMatchesTexture(device, targets.ssgiTemporalTextureViewHandle(),
                                                targets.ssgiTemporalTextureHandle()) &&
                             viewMatchesTexture(device, targets.ssgiTemporalMomentsTextureViewHandle(),
                                                targets.ssgiTemporalMomentsTextureHandle()) &&
                             viewMatchesTexture(device, targets.ssgiHistoryTexturePrevViewHandle(),
                                                targets.ssgiHistoryTexturePrevHandle()) &&
                             viewMatchesTexture(device, targets.ssgiMomentsHistoryTexturePrevViewHandle(),
                                                targets.ssgiMomentsHistoryTexturePrevHandle()),
                         "SSGI views must reference their matching SSGI textures") &&
             passed;

    // Disabling SSGI releases every SSGI texture and view and removes the
    // corresponding entries from the persistent state map.
    targets.swapSsgiHistory();
    passed = requireTrue(targets.ssgiHistoryIndex() == 1, "SSGI history swap must advance the slot") && passed;
    passed = requireTrue(targets.ensureSize(320, 180, 256, false), "same-size SSGI disable must succeed") && passed;
    passed = requireTrue(!targets.isSsgiEnabled() && ssgiTexturesInvalid(targets) && ssgiViewsInvalid(targets),
                         "SSGI disable must release every SSGI texture and view") &&
             passed;
    passed = requireTrue(targets.ssgiHistoryIndex() == 0, "SSGI disable must reset the history index") && passed;
    passed = requireTrue(targets.trackedTextureStateCount() == baselineStateCount,
                         "SSGI disable must remove every SSGI texture state entry") &&
             passed;
    passed = requireTrue(!targets.ensureSsgiTextureView(device) && !targets.ensureSsgiHalfResTextureView(device) &&
                             !targets.ensureSsgiDenoiseTextureView(device, 0) &&
                             !targets.ensureSsgiDenoiseTextureView(device, 1) &&
                             !targets.ensureSsgiTemporalTextureViews(device) &&
                             !targets.ensureSsgiHistoryTextureViews(device),
                         "disabled SSGI must reject every SSGI view request") &&
             passed;
    passed = requireTrue(ssgiViewsInvalid(targets), "disabled SSGI must report invalid views after ensure attempts") &&
             passed;

    // Re-enabling must allocate fresh handles and recreate views against them.
    passed = requireTrue(targets.ensureSize(320, 180, 256, true), "SSGI re-enable must succeed") && passed;
    passed = requireTrue(settleDevice(device, *pool), "settle re-enabled SSGI state initialization") && passed;
    passed = requireTrue(targets.isSsgiEnabled() && ssgiTexturesValid(targets),
                         "SSGI re-enable must allocate every SSGI texture again") &&
             passed;
    passed = requireTrue(targets.ssgiTextureHandle().index != firstSsgiHandle.index ||
                             targets.ssgiTextureHandle().generation != firstSsgiHandle.generation,
                         "SSGI re-enable must produce a fresh texture handle") &&
             passed;
    passed = requireTrue(targets.ssgiHalfResTextureHandle().index != firstHalfResHandle.index ||
                             targets.ssgiHalfResTextureHandle().generation != firstHalfResHandle.generation,
                         "SSGI re-enable must produce a fresh half-resolution handle") &&
             passed;
    passed = requireTrue(targets.trackedTextureStateCount() == baselineStateCount + 10u,
                         "SSGI re-enable must restore exactly ten texture states") &&
             passed;
    passed = requireTrue(targets.consumeRebuiltFlag(),
                         "SSGI re-enable must request another history clear") &&
             passed;
    passed = requireTrue(targets.ensureSsgiTextureView(device) && targets.ensureSsgiHalfResTextureView(device) &&
                             targets.ensureSsgiDenoiseTextureView(device, 0) &&
                             targets.ensureSsgiDenoiseTextureView(device, 1) &&
                             targets.ensureSsgiTemporalTextureViews(device) &&
                             targets.ensureSsgiHistoryTextureViews(device),
                         "SSGI views must recreate after SSGI re-enable") &&
             passed;
    passed = requireTrue(viewMatchesTexture(device, targets.ssgiTextureViewHandle(), targets.ssgiTextureHandle()) &&
                             viewMatchesTexture(device, targets.ssgiHistoryTexturePrevViewHandle(),
                                                targets.ssgiHistoryTexturePrevHandle()) &&
                             viewMatchesTexture(device, targets.ssgiMomentsHistoryTexturePrevViewHandle(),
                                                targets.ssgiMomentsHistoryTexturePrevHandle()),
                         "recreated SSGI views must not reference released handles") &&
             passed;

    // A resize while enabled must keep the optional SSGI set allocated.
    passed = requireTrue(targets.ensureSize(64, 64, 256, true), "resize with SSGI enabled must succeed") && passed;
    passed = requireTrue(settleDevice(device, *pool), "settle resized state initialization") && passed;
    passed = requireTrue(targets.isSsgiEnabled() && ssgiTexturesValid(targets) &&
                             targets.trackedTextureStateCount() == baselineStateCount + 10u,
                         "resize while SSGI is enabled must keep all SSGI targets and states alive") &&
             passed;
    passed = requireTrue(targets.consumeRebuiltFlag(), "resize must request a history rebuild") && passed;

    targets.shutdown();
    passed = requireTrue(!targets.isReady() && targets.trackedTextureStateCount() == 0u &&
                             ssgiTexturesInvalid(targets) && ssgiViewsInvalid(targets),
                         "shutdown must release every target and tracked texture state") &&
             passed;
    pool.reset();
    device.shutdown();
    return passed;
}
} // namespace

int main() {
    return testSsgiOnDemandAllocation() ? 0 : 1;
}
