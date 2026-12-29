#include "GameFrameOrchestrator.h"
#include "../../Diagnostics.h"
#include "../session/GameSession.h"
#include "../states/GameStateMachine.h"
#include "../../client/GameClient.h"
#include "../../engine/input/InputManager.h"
#include "../../player/InputContextManager.h"
#include "../../player/ActionMap.h"
#ifdef MECRAFT_DEBUG
#include <chrono>
#include "../debug/DebugFrameProfiler.h"
#endif
#include "../presentation/GameplayPresentationBuilder.h"
#include "../presentation/GameplayPresentationSnapshot.h"
#include "../../renderer/core/RenderResourceHub.h"
#include "../../renderer/core/RenderScene.h"
#include "../../renderer/rhi/RhiCommandList.h"
#include "../../renderer/rhi/RhiDevice.h"
#include "../../renderer/rhi/RhiResources.h"
#include "../../renderer/presentation/PresentationController.h"
#include "../../renderer/renderers/FirstPersonHeldItemRenderer.h"
#include "../../renderer/passes/PostProcessPass.h"
#include "../render/GameplayRenderRuntime.h"
#include "../presentation/GameplayHudPresenter.h"
#include "../audio/AudioListenerSyncSystem.h"
#include "../../engine/platform/Window.h"
#include "../../engine/platform/Time.h"
#include "../../ecs/GameplayScene.h"
#include "../../ecs/components/Components.h"
#include "../../ecs/util/InputFrameState.h"
#include "../../net/Protocol.h"
#include "../../world/World.h"
#include "../../player/Inventory.h"
#include "../../renderer/overlays/BlockInteractionOverlayRenderer.h"
#include "../camera/CameraController.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <optional>

namespace {

bool prepareUiOverlayFrame(RenderResourceHub& renderer, GameplayHudPresenter& hudPresenter,
                           RhiCommandList*& commandList) {
    commandList = renderer.commandListPool().acquire(RhiCommandListType::Graphics);
    if (commandList == nullptr || !commandList->begin({"Gameplay.UiOverlay.Commands", RhiCommandListType::Graphics})) {
        return false;
    }
    return hudPresenter.prepareTextFrame(*commandList);
}

/// Recomputes camera basis vectors after applying Euler-angle look deltas outside the ECS pipeline.
void updateCameraStateVectors(ecs::CameraStateComponent& camera) {
    const glm::vec3 front = {std::cos(glm::radians(camera.yaw)) * std::cos(glm::radians(camera.pitch)),
                             std::sin(glm::radians(camera.pitch)),
                             std::sin(glm::radians(camera.yaw)) * std::cos(glm::radians(camera.pitch))};
    camera.front = glm::normalize(front);
    camera.right = glm::normalize(glm::cross(camera.front, glm::vec3(0.0f, 1.0f, 0.0f)));
    camera.up = glm::normalize(glm::cross(camera.right, camera.front));
}

void sendClientInput(GameSession& session, const float fixedStep) {
    if (!session.client().areSpawnChunksReady()) {
        return;
    }

    auto& gameplayRegistry = session.gameplayScene().registry();
    auto& reg = gameplayRegistry.registry();
    const bool playerDead = session.client().isPlayerDead();
    auto view =
        reg.view<ecs::LocalPlayerTag, ecs::MoveIntentComponent, ecs::LookIntentComponent, ecs::TransformComponent,
                 ecs::PhysicsBodyComponent, ecs::CameraStateComponent, ecs::InventoryComponent>();
    for (auto entity : view) {
        const auto& move = view.get<ecs::MoveIntentComponent>(entity);
        const auto& look = view.get<ecs::LookIntentComponent>(entity);
        const auto& transform = view.get<ecs::TransformComponent>(entity);
        const auto& physics = view.get<ecs::PhysicsBodyComponent>(entity);
        const auto& camera = view.get<ecs::CameraStateComponent>(entity);
        const auto& inventory = view.get<ecs::InventoryComponent>(entity);
        uint32_t actions = 0;
        if (!playerDead && gameplayRegistry.ctxHas<ecs::InputFrameState>()) {
            const auto& frame = gameplayRegistry.ctxGet<ecs::InputFrameState>();
            if (frame.gameplayContextActive && frame.attack) {
                actions |= net::ClientInputActions::Attack;
            }
            if (frame.gameplayContextActive && frame.useItem) {
                actions |= net::ClientInputActions::UseItem;
            }
        }
        session.client().sendInput(fixedStep, playerDead ? glm::vec3(0.0f) : glm::vec3(move.move.x, 0.0f, move.move.y),
                                   glm::vec2(look.deltaX, look.deltaY), !playerDead && move.wantsJump,
                                   !playerDead && move.wantsCrouch, !playerDead && move.wantsSprint, transform.position,
                                   physics.body.velocity, camera.yaw, camera.pitch, actions,
                                   static_cast<uint8_t>(std::clamp(inventory.selectedHotbarSlot, 0, 8)));
        return;
    }
}

} // namespace

void GameFrameOrchestrator::updatePerFrameInput(GameSession& session, InputManager& input,
                                                InputContextManager& contextManager, const float frameTime) {
    GameStateMachine& stateMachine = session.stateMachine();
    const InputContextType currentContext = contextManager.getCurrentContext();
    const bool uiOrPaused = currentContext != InputContextType::Gameplay || stateMachine.pausesSimulation();

    if (uiOrPaused) {
        // UI and pause states consume input at native display refresh rate. Discard latched
        // fixed-tick edges so a closing UI press cannot immediately re-trigger gameplay.
        input.clearPendingFixedEdges();
        stateMachine.update(frameTime, input.snapshot());
        input.clearMouseDelta();
    }

    const bool gameplayActiveNow =
        contextManager.getCurrentContext() == InputContextType::Gameplay && !stateMachine.pausesSimulation();
    if (gameplayActiveNow) {
        const AxisSample lookX = contextManager.getAxisSample(Axis::LookX);
        const AxisSample lookY = contextManager.getAxisSample(Axis::LookY);
        const bool mouseLookX = lookX.device == InputDevice::Mouse && lookX.value != 0.0f;
        const bool mouseLookY = lookY.device == InputDevice::Mouse && lookY.value != 0.0f;
        if (mouseLookX || mouseLookY) {
            auto& gameplayRegistry = session.gameplayScene().registry();
            auto& reg = gameplayRegistry.registry();
            auto view = reg.view<ecs::LocalPlayerTag, ecs::CameraStateComponent>();
            for (auto entity : view) {
                const auto* health = reg.try_get<ecs::HealthComponent>(entity);
                if (health != nullptr && health->current <= 0) {
                    continue;
                }
                auto& camera = view.get<ecs::CameraStateComponent>(entity);
                if (mouseLookX) {
                    camera.yaw += lookX.value * camera.sensitivity;
                }
                if (mouseLookY) {
                    const float verticalSign = camera.invertY ? -1.0f : 1.0f;
                    camera.pitch =
                        std::clamp(camera.pitch + lookY.value * camera.sensitivity * verticalSign, -89.0f, 89.0f);
                }
                updateCameraStateVectors(camera);
            }
        }
    }

    // The mouse delta has either been applied above or belongs to UI handling; clear it so the
    // fixed-step sampling path cannot apply the same mouse look a second time.
    input.clearMouseDelta();
}

bool GameFrameOrchestrator::runFixedUpdate(GameSession& session, InputManager& input,
                                           GameplayRenderRuntime* renderRuntime, double fixedStep,
                                           double& accumulator) {
#ifndef MECRAFT_DEBUG
    (void)renderRuntime;
#endif
#ifdef MECRAFT_DEBUG
    const auto inputStart = std::chrono::steady_clock::now();
#endif
    const bool replayActive = input.isInputReplayActive();
    if (replayActive) {
        // Deterministic replay/recording owns fixed-tick sampling cadence.
        input.update();
    }
    input.beginFixedTick();
    struct FixedTickScope {
        InputManager& manager;
        ~FixedTickScope() { manager.endFixedTick(); }
    } fixedTickScope{input};
    const InputSnapshot& inputSnapshot = input.snapshot();
#ifdef MECRAFT_DEBUG
    const auto inputEnd = std::chrono::steady_clock::now();
#endif

    accumulator -= fixedStep;
    session.receiveWorldMessages();

    if (session.client().isPlayerDead() && inputSnapshot.isKeyJustPressed(GLFW_KEY_R)) {
        session.client().sendRespawnRequest();
    }

#ifdef MECRAFT_DEBUG
    const auto stateMachineStart = std::chrono::steady_clock::now();
#endif
    bool updateStateInFixedTick = true;
    if (!replayActive) {
        const auto* inputCtx = session.gameplayScene().services().inputContextManager.get();
        const bool uiContext =
            inputCtx != nullptr && inputCtx->getCurrentContext() != InputContextType::Gameplay;
        updateStateInFixedTick = !uiContext && !session.stateMachine().pausesSimulation();
    }
    if (updateStateInFixedTick) {
        session.stateMachine().update(static_cast<float>(fixedStep), inputSnapshot);
    }
#ifdef MECRAFT_DEBUG
    const auto stateEnd = std::chrono::steady_clock::now();
#endif

#ifdef MECRAFT_DEBUG
    auto recordFixedProfile = [&](double stateMs, double particleMs, double dropMs, double worldMs) {
        if (!renderRuntime) {
            return;
        }
        if (auto* profiler = renderRuntime->profiler()) {
            profiler->recordFixedInput(std::chrono::duration<double, std::milli>(inputEnd - inputStart).count());
            profiler->recordFixedState(stateMs);
            profiler->recordFixedParticle(particleMs);
            profiler->recordFixedDrop(dropMs);
            profiler->recordFixedWorld(worldMs);
            profiler->incrementFixedStep();
        }
    };
    const double stateMachineMs = std::chrono::duration<double, std::milli>(stateEnd - stateMachineStart).count();
#endif

    const bool simulationPaused = session.stateMachine().pausesSimulation();
    const double simulationScale = simulationPaused ? 0.0 : Time::getTimeSpeed();
    const double scaledFixedStep = fixedStep * simulationScale;
    if (scaledFixedStep <= 0.0) {
        Time::advanceGameTime(0.0);
        m_serverAccumulator = 0.0;
#ifdef MECRAFT_DEBUG
        recordFixedProfile(stateMachineMs, 0.0, 0.0, 0.0);
#endif
        return session.stateMachine().isQuitToMenuRequested();
    }

#ifdef MECRAFT_DEBUG
    double fixedStateMs = 0.0;
    double fixedDropMs = 0.0;
    double fixedParticleMs = 0.0;
    double fixedWorldMs = 0.0;
#endif

    Time::advanceGameTime(scaledFixedStep);

    if (session.isMultiplayer() && !session.client().areSpawnChunksReady()) {
#ifdef MECRAFT_DEBUG
        recordFixedProfile(stateMachineMs, 0.0, 0.0, 0.0);
#endif
        return session.stateMachine().isQuitToMenuRequested();
    }

#ifdef MECRAFT_DEBUG
    const auto worldStart = std::chrono::steady_clock::now();
#endif
    m_serverAccumulator += scaledFixedStep;
    constexpr double kServerStep = 1.0 / 20.0;
    constexpr uint32_t kMaxServerTicksPerFixedUpdate = 4;
    uint32_t serverTicks = 0;
    while (m_serverAccumulator >= kServerStep && serverTicks < kMaxServerTicksPerFixedUpdate) {
        session.updateWorldAroundLocalPlayer(static_cast<float>(kServerStep));
        m_serverAccumulator -= kServerStep;
        ++serverTicks;
    }
    if (serverTicks == kMaxServerTicksPerFixedUpdate) {
        m_serverAccumulator = std::min(m_serverAccumulator, kServerStep);
    }
#ifdef MECRAFT_DEBUG
    const auto worldEnd = std::chrono::steady_clock::now();
    fixedWorldMs += std::chrono::duration<double, std::milli>(worldEnd - worldStart).count();
#endif

    // ECS pre-state stage: sample input and build intents before states consume them.
#ifdef MECRAFT_DEBUG
    const auto fixedSystemsStart = std::chrono::steady_clock::now();
    const auto fixedProfile = session.gameplayScene().runFixedUpdateProfiled(static_cast<float>(scaledFixedStep));
    const auto fixedSystemsEnd = std::chrono::steady_clock::now();
#else
    session.gameplayScene().runFixedUpdate(static_cast<float>(scaledFixedStep));
#endif
    session.world().flushInteractiveLighting(session.getLocalPlayerPosition());
    sendClientInput(session, static_cast<float>(scaledFixedStep));

#ifdef MECRAFT_DEBUG
    const auto tickStart = std::chrono::steady_clock::now();
#endif
    session.gameplayScene().tickClock().advance(scaledFixedStep);
    uint32_t ticksThisFrame = 0;
    while (session.gameplayScene().tickClock().shouldTick() &&
           ticksThisFrame < session.gameplayScene().tickClock().maxTicksPerFrame()) {
        session.gameplayScene().runOneTick();
        session.gameplayScene().tickClock().consumeTick();
        ++ticksThisFrame;
    }
#ifdef MECRAFT_DEBUG
    const auto tickEnd = std::chrono::steady_clock::now();
    const double fixedSystemMs = std::chrono::duration<double, std::milli>(fixedSystemsEnd - fixedSystemsStart).count();
    const double categorizedMs = fixedProfile.stateMs() + fixedProfile.dropMs() + fixedProfile.particleMs();
    const double uncategorizedMs = std::max(0.0, fixedSystemMs - categorizedMs);
    const double tickMs = std::chrono::duration<double, std::milli>(tickEnd - tickStart).count();
    fixedStateMs += fixedProfile.stateMs() + uncategorizedMs;
    fixedParticleMs += fixedProfile.particleMs();
    fixedDropMs += fixedProfile.dropMs();
    fixedWorldMs += tickMs;
#endif

#ifdef MECRAFT_DEBUG
    recordFixedProfile(fixedStateMs + stateMachineMs, fixedParticleMs, fixedDropMs, fixedWorldMs);
#endif
    return session.stateMachine().isQuitToMenuRequested();
}

void GameFrameOrchestrator::syncAudioListener(AudioListenerSyncSystem& audioSync, float deltaTime,
                                              GameSession& session) {
    audioSync.update(deltaTime, session.gameplayScene().registry());
}

bool GameFrameOrchestrator::renderFrame(GameSession& session, GameplayRenderRuntime& renderRuntime,
                                        GameplayHudPresenter* hudPresenter, Window& window, const float frameTime,
                                        const float interpolationAlpha, const Camera* cameraOverride,
                                        const RenderFrameClock* frameClock) {
    if (session.isMultiplayer() && !session.client().areSpawnChunksReady()) {
        session.client().receiveMessages();
        return true;
    }

    // Obtain renderer references from the aggregate.
    auto& renderer = renderRuntime.resourceHub();
    PresentationController& presentation = renderRuntime.presentationController();
    const bool renderingGameFrames = !session.stateMachine().pausesSimulation();
    if (!presentation.requestRenderingGameFrames(renderingGameFrames)) {
        MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Failed to update frame-generation activity\n");
        return false;
    }
#ifdef MECRAFT_DEBUG
    const auto presentationAcquireStart = std::chrono::steady_clock::now();
#endif
    const PresentationFrame presentationFrame = presentation.beginFrame(window);
#ifdef MECRAFT_DEBUG
    if (auto* profiler = renderRuntime.profiler()) {
        profiler->recordPresentationAcquire(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentationAcquireStart)
                .count());
    }
#endif
    if (!presentationFrame.shouldContinue()) {
        MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] "
                                     << presentationFailureMessage(presentationFrame.failure) << '\n');
        return false;
    }
    const auto cancelAcquiredFrame = [&presentation, &presentationFrame]() {
        return !presentationFrame.shouldRender() || presentation.cancelFrame(presentationFrame);
    };
    if (!renderRuntime.applyFrameBoundaryNvidiaSettings()) {
        MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Failed to apply NVIDIA frame-boundary settings\n");
        if (!cancelAcquiredFrame()) {
            MECRAFT_LOG_STREAM(
                std::cerr << "[GameFrameOrchestrator] Failed to cancel the acquired presentation frame\n");
        }
        return false;
    }
    if (!presentationFrame.shouldRender()) {
        return true;
    }
    const RhiFrameAcquireResult& frame = presentationFrame.acquired;
    const auto failOpenFrame = [&cancelAcquiredFrame]() {
        if (!cancelAcquiredFrame()) {
            MECRAFT_LOG_STREAM(
                std::cerr << "[GameFrameOrchestrator] Failed to cancel the acquired presentation frame\n");
        }
        return false;
    };

    auto& renderScene = renderRuntime.renderScene();
    auto& firstPersonHeldItemRenderer = renderRuntime.firstPersonHeldItemRenderer();
#ifdef MECRAFT_DEBUG
    auto& postProcess = renderScene.postProcessPass();
#endif

#ifdef MECRAFT_DEBUG
    const auto renderStart = std::chrono::steady_clock::now();
#endif

    // Build presentation snapshot from ECS (single point of ECS access)
    auto& reg = session.gameplayScene().registry();
    auto snap =
        session.presentationBuilder().build(reg, session.cameraController(), session.worldView(), interpolationAlpha);
    if (cameraOverride != nullptr) {
        snap.renderCamera = *cameraOverride;
        snap.renderLocalPlayerModel = true;
        snap.eyeInWater = false;
        snap.blockTarget = {};
        snap.blockBreak = {};
        snap.inventory = nullptr;
    }
#ifdef MECRAFT_DEBUG
    const auto snapshotEnd = std::chrono::steady_clock::now();
#endif

    // Apply snapshot state to RenderScene
    renderScene.setRenderLocalPlayerModel(snap.renderLocalPlayerModel);
    renderScene.setHeldBlockLightValue(snap.heldBlockLightLevel);
    renderScene.setEyeInWater(snap.eyeInWater);

    // Convert snapshot types to renderer types
    BlockTargetRenderData targetData;
    targetData.hasTarget = snap.blockTarget.hasTarget;
    targetData.targetBlock = snap.blockTarget.targetBlock;
    targetData.hitNormal = snap.blockTarget.hitNormal;
    BlockBreakRenderData breakData;
    breakData.active = snap.blockBreak.active;
    breakData.progress01 = snap.blockBreak.progress01;
    breakData.blockPos = snap.blockBreak.blockPos;
    breakData.hitNormal = snap.blockBreak.hitNormal;

    FirstPersonHeldItemMotion firstPersonMotion;
    firstPersonMotion.moving = snap.heldItemMotion.moving;
    firstPersonMotion.sprinting = snap.heldItemMotion.sprinting;
    firstPersonMotion.bobFrequency = snap.heldItemMotion.bobFrequency;
    firstPersonMotion.bobPhaseOffset = snap.heldItemMotion.bobPhaseOffset;
    firstPersonMotion.cameraYawDegrees = snap.heldItemMotion.cameraYawDegrees;
    firstPersonMotion.cameraPitchDegrees = snap.heldItemMotion.cameraPitchDegrees;
    if (snap.blockBreak.active) {
        firstPersonHeldItemRenderer.setContinuousSwing(true);
    } else {
        firstPersonHeldItemRenderer.setContinuousSwing(false);
        if (snap.heldItemSwingSequence != m_lastHeldItemSwingSequence) {
            firstPersonHeldItemRenderer.triggerSwing();
        }
    }
    m_lastHeldItemSwingSequence = snap.heldItemSwingSequence;

    RenderGameplayFrameRequest renderRequest{session.worldView(),
                                             snap.renderScene,
                                             snap.renderCamera,
                                             window,
                                             static_cast<int>(frame.width),
                                             static_cast<int>(frame.height),
                                             session.dayNightSystem(),
                                             session.weatherSystem(),
                                             targetData,
                                             breakData,
                                             session.rainRenderer(),
                                             frameTime,
                                             snap.fallRollRadians,
                                             &firstPersonHeldItemRenderer,
                                             snap.inventory,
                                             &firstPersonMotion,
                                             snap.inventory != nullptr && !snap.renderLocalPlayerModel,
                                             !session.stateMachine().pausesSimulation(),
                                             frameClock != nullptr ? std::optional<RenderFrameClock>(*frameClock)
                                                                   : std::nullopt};
    if (!renderScene.renderGameplayFrame(renderRequest)) {
        MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Gameplay scene rendering failed\n");
        return failOpenFrame();
    }
#ifdef MECRAFT_DEBUG
    const auto sceneEnd = std::chrono::steady_clock::now();
    auto uiEnd = sceneEnd;
    auto dashboardEnd = sceneEnd;
    double dashboardPrepareMs = 0.0;
#endif

    // Invoke pre-UI callback (e.g., screenshot capture) after 3D scene, before UI
    if (m_preUiCallback) {
        m_preUiCallback();
        m_preUiCallback = nullptr; // One-shot
    }

    std::optional<PresentationUiFrame> uiFrame;

    // G3: Delegate UI rendering to GameplayHudPresenter
    if (hudPresenter) {
        uiFrame = presentation.acquireUiFrame(presentationFrame);
        if (!uiFrame.has_value()) {
            MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Failed to acquire the independent UI target\n");
            return failOpenFrame();
        }
        UIRenderContext uiContext = hudPresenter->prepareRenderContext(
            snap, renderer.rhiDevice(), static_cast<int>(frame.width), static_cast<int>(frame.height));
        RhiCommandList* uiCommandList = nullptr;
        if (!prepareUiOverlayFrame(renderer, *hudPresenter, uiCommandList)) {
            return failOpenFrame();
        }
        uiContext.commandList = uiCommandList;

#ifdef MECRAFT_DEBUG
        bool dashboardPrepared = false;
        if (hudPresenter->hasDashboard() && renderRuntime.dashboardProfilerStats()) {
            const auto dashboardPrepareStart = std::chrono::steady_clock::now();
            dashboardPrepared = hudPresenter->prepareDashboard(
                *uiCommandList, static_cast<int>(frame.width), static_cast<int>(frame.height), reg, session.world(),
                snap.renderCamera, renderer, renderScene, postProcess, *renderRuntime.dashboardProfilerStats(),
                [&session](const int distance) {
                    session.world().setRenderDistance(distance);
                    session.client().clientWorld().setRenderDistance(distance);
                    session.client().sendViewConfig(distance);
                });
            dashboardPrepareMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - dashboardPrepareStart)
                    .count();
            if (!dashboardPrepared) {
                return failOpenFrame();
            }
        }
#endif
        if (!presentation.beginUiRendering(*uiCommandList, *uiFrame)) {
            MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Failed to begin independent UI rendering\n");
            return failOpenFrame();
        }
        hudPresenter->renderPrepared(uiContext, session.stateMachine());
#ifdef MECRAFT_DEBUG
        uiEnd = std::chrono::steady_clock::now();
        if (dashboardPrepared) {
            hudPresenter->recordDashboard(*uiCommandList);
        }
        dashboardEnd = std::chrono::steady_clock::now();
#endif
        if (!presentation.endUiRenderingAndComposite(*uiCommandList, presentationFrame, *uiFrame)) {
            MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Failed to record independent UI composition\n");
            return failOpenFrame();
        }
        if (!presentation.submitUiFrame(*uiCommandList, *uiFrame)) {
            MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Failed to submit independent UI composition\n");
            return failOpenFrame();
        }
    }
    if (presentation.frameGenerationActive()) {
        const std::optional<TemporalFrameInput>& temporalFrame = renderScene.temporalFrameInput();
        if (!uiFrame.has_value() || !temporalFrame.has_value() ||
            !presentation.prepareFrameGeneration(presentationFrame, *uiFrame, *temporalFrame)) {
            MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] Failed to prepare DLSS Frame Generation inputs\n");
            return failOpenFrame();
        }
    }
#ifdef MECRAFT_DEBUG
    const auto preSwapEnd = std::chrono::steady_clock::now();
#endif
    const PresentationCompleteResult presentResult = presentation.presentFrame(presentationFrame);
    if (!presentResult.shouldContinue()) {
        MECRAFT_LOG_STREAM(std::cerr << "[GameFrameOrchestrator] " << presentationFailureMessage(presentResult.failure)
                                     << '\n');
        return false;
    }

#ifdef MECRAFT_DEBUG
    const auto renderEnd = std::chrono::steady_clock::now();
    if (auto* profiler = renderRuntime.profiler()) {
        const double uiTotalMs = std::chrono::duration<double, std::milli>(uiEnd - sceneEnd).count();
        const double dashboardRecordMs = std::chrono::duration<double, std::milli>(dashboardEnd - uiEnd).count();
        profiler->recordRenderSnapshot(std::chrono::duration<double, std::milli>(snapshotEnd - renderStart).count());
        profiler->recordRenderScene(std::chrono::duration<double, std::milli>(sceneEnd - snapshotEnd).count());
        profiler->recordRenderUi(std::max(0.0, uiTotalMs - dashboardPrepareMs));
        profiler->recordRenderDashboard(dashboardPrepareMs + dashboardRecordMs);
        profiler->recordSwapBuffers(std::chrono::duration<double, std::milli>(renderEnd - preSwapEnd).count());
        profiler->recordRender(std::chrono::duration<double, std::milli>(renderEnd - renderStart).count());
    }
#endif
    return true;
}
