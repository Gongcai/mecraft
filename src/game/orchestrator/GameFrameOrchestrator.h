#ifndef MECRAFT_GAME_FRAME_ORCHESTRATOR_H
#define MECRAFT_GAME_FRAME_ORCHESTRATOR_H

#include <cstdint>
#include <functional>

#ifdef MECRAFT_DEBUG
#include "../../ui/Dashboard.h"
#endif

class GameSession;
class InputManager;
class InputContextManager;
class GameplayRenderRuntime;
class Window;
class AudioListenerSyncSystem;
class GameplayHudPresenter;
class Camera;
struct RenderFrameClock;

namespace ecs {
class GameplayRegistry;
}

/// Orchestrates the per-frame update/render sequence for a gameplay session.
/// Extracted from Game to reduce its responsibilities.
/// Owns no state; delegates to session, renderers, and presenters.
class GameFrameOrchestrator {
public:
    /// Run a fixed timestep update (physics, ECS, world, state machine).
    /// @return true if quit-to-menu was requested
    bool runFixedUpdate(GameSession& session, InputManager& input, GameplayRenderRuntime* renderRuntime,
                        double fixedStep, double& accumulator);

    /// Advances render-rate input handling: UI/pause state updates and zero-lag local mouse look.
    /// Clears latched fixed-tick edges while UI/pause contexts own input per render frame.
    /// @param frameTime Render-frame elapsed seconds.
    void updatePerFrameInput(GameSession& session, InputManager& input, InputContextManager& contextManager,
                             float frameTime);

    /// Update audio listener position/orientation from player state.
    void syncAudioListener(AudioListenerSyncSystem& audioSync, float deltaTime, GameSession& session);

    /// Render a full frame (scene, precipitation, UI).
    [[nodiscard]] bool renderFrame(GameSession& session, GameplayRenderRuntime& renderRuntime,
                                   GameplayHudPresenter* hudPresenter, Window& window, float frameTime,
                                   float interpolationAlpha, const Camera* cameraOverride,
                                   const RenderFrameClock* frameClock);

    /// Set a callback to be invoked after 3D scene render but before UI overlay.
    /// Used for screenshot capture.
    void setPreUiCallback(std::function<void()> callback) { m_preUiCallback = std::move(callback); }

private:
    uint32_t m_lastHeldItemSwingSequence = 0;
    double m_serverAccumulator = 0.0;
    std::function<void()> m_preUiCallback;
};

#endif // MECRAFT_GAME_FRAME_ORCHESTRATOR_H
