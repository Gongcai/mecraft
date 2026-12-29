//
// Created by Caiwe on 2026/3/21.
//
#include "Game.h"
#include "../Diagnostics.h"
#include "states/GameStateMachine.h"
#include "render/GameplayRenderRuntime.h"
#include "audio/AudioListenerSyncSystem.h"
#include "orchestrator/GameFrameOrchestrator.h"
#include "presentation/GameplayHudPresenter.h"
#include "server/GameServer.h"
#include "save/SaveManager.h"
#include "app/validation/ValidationVoxelFixture.h"
#include "renderer/rhi/RhiCommandList.h"
#include "renderer/rhi/RhiDevice.h"
#include "renderer/rhi/RhiResources.h"
#include "renderer/core/RenderScene.h"
#include "renderer/mesh/TerrainStreamingService.h"
#include "engine/platform/Window.h"
#include "world/World.h"
#include "world/WeatherSystem.h"
#include "world/light/LightTypes.h"
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <vector>

#ifdef MECRAFT_DEBUG
#include "debug/DebugFrameProfiler.h"
#include <chrono>
#endif

// DebugRuntime struct has been migrated to GameplayRenderRuntime

Game::Game(GameSessionConfig config, GameSessionDependencies deps)
    : m_config(std::move(config)), m_deps(std::move(deps)), m_renderRuntime(std::make_unique<GameplayRenderRuntime>()),
      m_hudPresenter(nullptr), m_audioSyncSystem(nullptr),
      m_frameOrchestrator(std::make_unique<GameFrameOrchestrator>()) {}

Game::~Game() = default;

bool Game::init() {
    beginLoading();
    while (!isLoadingComplete()) {
        if (!updateLoading(1.0f / 60.0f)) {
            return false;
        }
    }
    return true;
}

void Game::beginLoading() {
    if (m_loadPhase != LoadPhase::NotStarted) {
        return;
    }
    m_initialized = true;
    m_loadPhase = LoadPhase::Session;
}

bool Game::updateLoading(const float deltaTime) {
    if (m_loadPhase == LoadPhase::NotStarted) {
        beginLoading();
    }

    switch (m_loadPhase) {
    case LoadPhase::Session:
        m_session.init(m_config, m_deps.resources, &m_deps.threadPool);
        m_session.initWorld(m_config.seed);
        m_loadPhase = LoadPhase::RenderRuntime;
        break;
    case LoadPhase::RenderRuntime:
        if (!m_renderRuntime->init(m_deps.resources, m_session, m_deps.uiRenderer, m_deps.threadPool, m_deps.window,
                                   m_deps.rhiDevice, m_deps.commandListPool, m_config.renderSettingsSource,
                                   m_config.fixedRenderSettings)) {
            MECRAFT_LOG_STREAM(std::cerr << "[Game] Render runtime initialization failed\n");
            m_loadPhase = LoadPhase::Failed;
            return false;
        }
        m_session.setRenderScene(&m_renderRuntime->renderScene());
        m_deps.presentationController = &m_renderRuntime->presentationController();
        m_loadPhase = LoadPhase::Ecs;
        break;
    case LoadPhase::Ecs:
        m_session.initECS(m_deps);
        m_session.loadLocalPlayer(); // Restore saved player state before preloading chunks.
        m_session.initStateMachine(m_deps);

        m_audioSyncSystem = std::make_unique<AudioListenerSyncSystem>(m_deps.bgmSystem, m_deps.audioEngine);
        m_hudPresenter = std::make_unique<GameplayHudPresenter>(m_deps.window, m_deps.uiRenderer, m_deps.input);

#ifdef MECRAFT_DEBUG
        if (m_deps.enableDebugDashboard) {
            if (!m_renderRuntime->initDebug(m_deps.window, m_deps.rhiDevice)) {
                MECRAFT_LOG_STREAM(std::cerr << "[Game] Debug dashboard initialization failed\n");
                m_loadPhase = LoadPhase::Failed;
                return false;
            }
            m_hudPresenter->setDashboard(m_renderRuntime->dashboard());
        }
#endif
        m_loadPhase = LoadPhase::InitialChunks;
        break;
    case LoadPhase::InitialChunks: {
        constexpr int kMaxPumpsPerFrame = 4;
        constexpr float kInitialLoadTickDt = 1.0f / 20.0f;
        const int pumpCount = deltaTime > 0.03f ? 1 : kMaxPumpsPerFrame;
        for (int i = 0; i < pumpCount && !m_session.isInitialChunkLoadComplete(); ++i) {
            m_session.pumpInitialChunkLoad(kInitialLoadTickDt);
        }
        if (m_session.isInitialChunkLoadComplete() && m_session.stabilizeLocalPlayerAfterInitialLoad()) {
            m_loadPhase = LoadPhase::Complete;
        }
        break;
    }
    case LoadPhase::Complete:
    case LoadPhase::Failed:
    case LoadPhase::NotStarted: break;
    }
    return m_loadPhase != LoadPhase::Failed;
}

bool Game::fixedUpdate(const double fixedStep, double& accumulator) {
    m_frameOrchestrator->runFixedUpdate(m_session, m_deps.input, m_renderRuntime.get(), fixedStep, accumulator);
    return true;
}

void Game::updatePerFrameInput(const float frameTime) {
    if (!m_initialized || !isLoadingComplete() || !m_renderRuntime) {
        return;
    }
    if (m_deps.input.isInputReplayActive()) {
        return;
    }
    m_frameOrchestrator->updatePerFrameInput(m_session, m_deps.input, m_deps.contextManager, frameTime);
}

bool Game::updateFrame(const float deltaTime) {
    // G5: Delegate to orchestrator
    if (m_validationWorldSynchronizationPending) {
        m_session.server().synchronizeValidationWorld(m_session.getLocalPlayerPosition());
        m_session.receiveWorldMessages();
        if (!m_validationVoxelFixture.has_value()) {
            m_validationSceneError = "validation world synchronization has no fixture identity";
            return false;
        }
        const app::validation::ValidationVoxelFixtureResult synchronized =
            app::validation::verifyValidationVoxelFixture(m_session.worldView(), *m_validationVoxelFixture);
        if (synchronized.succeeded()) {
            if (isLightFrameSettled(m_session.world().getLightFrameStats())) {
                m_validationWorldSynchronizationPending = false;
            }
        } else if (synchronized.error != app::validation::ValidationVoxelFixtureError::ChunkNotLoaded &&
                   synchronized.error != app::validation::ValidationVoxelFixtureError::StateMismatch) {
            m_validationSceneError =
                std::string(app::validation::validationVoxelFixtureErrorStableId(synchronized.error)) + ":" +
                synchronized.detail;
            return false;
        }
    }
#ifdef MECRAFT_DEBUG
    const auto audioStart = std::chrono::steady_clock::now();
#endif
    if (m_audioSyncSystem) {
        m_frameOrchestrator->syncAudioListener(*m_audioSyncSystem, deltaTime, m_session);
    } else {
        m_validationSceneError = "audio listener system is not initialized";
        MECRAFT_LOG_STREAM(std::cerr << "[Game] Audio listener system is not initialized\n");
        return false;
    }
#ifdef MECRAFT_DEBUG
    const auto audioEnd = std::chrono::steady_clock::now();
    if (m_renderRuntime) {
        if (auto* profiler = m_renderRuntime->profiler()) {
            profiler->recordAudio(std::chrono::duration<double, std::milli>(audioEnd - audioStart).count());
        }
    }
#endif
    return true;
}

void Game::setFixedInterpolationAlpha(const float alpha) {
    m_fixedInterpolationAlpha = std::clamp(alpha, 0.0f, 1.0f);
}

#ifdef MECRAFT_DEBUG
void Game::publishDebugStats(const float frameTime) {
    if (m_renderRuntime) {
        m_renderRuntime->publishDebugStats(frameTime);
    }
}

void Game::recordPollEvents(double ms, unsigned keyEvents, unsigned mouseButtonEvents, unsigned cursorPosEvents,
                            unsigned scrollEvents, unsigned charEvents, double inputCallbackMs,
                            double cursorPosCallbackMs, double imguiCallbackMs, double imguiCursorPosCallbackMs,
                            double imguiCursorPosBackendMs, double imguiWndProcMs, double imguiWndProcSlowestMs,
                            unsigned imguiWndProcSlowestMsg, unsigned imguiWndProcCount) {
    if (m_renderRuntime) {
        if (auto* profiler = m_renderRuntime->profiler()) {
            profiler->recordPollEvents(ms, keyEvents, mouseButtonEvents, cursorPosEvents, scrollEvents, charEvents,
                                       inputCallbackMs, cursorPosCallbackMs, imguiCallbackMs, imguiCursorPosCallbackMs,
                                       imguiCursorPosBackendMs, imguiWndProcMs, imguiWndProcSlowestMs,
                                       imguiWndProcSlowestMsg, imguiWndProcCount);
        }
    }
}

void Game::recordAppUpdateDispatch(double ms) {
    if (m_renderRuntime) {
        if (auto* profiler = m_renderRuntime->profiler()) {
            profiler->recordAppUpdateDispatch(ms);
        }
    }
}

void Game::recordAppRenderDispatch(double ms) {
    if (m_renderRuntime) {
        if (auto* profiler = m_renderRuntime->profiler()) {
            profiler->recordAppRenderDispatch(ms);
        }
    }
}
#endif

bool Game::renderFrame(const float frameTime) {
    if (!m_initialized) {
        return true;
    }

    if (m_captureScreenshotOnNextFrame && m_validationCapturePath.has_value()) {
        return false;
    }
    bool rtgiHdrCaptureRequested = false;
    // Set validation capture callback before UI overlay.
    if (m_validationCapturePath.has_value() || m_validationRtgiRawCapturePath.has_value() ||
        m_validationNrdDiffuseCapturePath.has_value() || m_validationLeakageNormalCapturePath.has_value() ||
        m_validationLeakageViewZCapturePath.has_value()) {
        const std::optional<std::filesystem::path> capturePath = std::move(m_validationCapturePath);
        const std::optional<std::filesystem::path> rawCapturePath = std::move(m_validationRtgiRawCapturePath);
        const std::optional<std::filesystem::path> denoisedCapturePath = std::move(m_validationNrdDiffuseCapturePath);
        const std::optional<std::filesystem::path> leakageNormalCapturePath =
            std::move(m_validationLeakageNormalCapturePath);
        const std::optional<std::filesystem::path> leakageViewZCapturePath =
            std::move(m_validationLeakageViewZCapturePath);
        rtgiHdrCaptureRequested = rawCapturePath.has_value() || denoisedCapturePath.has_value() ||
                                  leakageNormalCapturePath.has_value() || leakageViewZCapturePath.has_value();
        m_validationCapturePath.reset();
        m_validationRtgiRawCapturePath.reset();
        m_validationNrdDiffuseCapturePath.reset();
        m_validationLeakageNormalCapturePath.reset();
        m_validationLeakageViewZCapturePath.reset();
        m_validationCaptureResult.reset();
        m_frameOrchestrator->setPreUiCallback(
            [this, capturePath, rawCapturePath, denoisedCapturePath, leakageNormalCapturePath,
             leakageViewZCapturePath]() {
            const auto fail = [this](const char* detail) {
                renderer::capture::TextureCaptureResult result;
                result.error = renderer::capture::TextureCaptureError::InvalidRequest;
                result.detail = detail;
                m_validationCaptureResult = std::move(result);
            };
            if (capturePath.has_value()) {
                const Window::FramebufferSize framebufferSize = m_deps.window.getFramebufferSize();
                if (framebufferSize.width <= 0 || framebufferSize.height <= 0) {
                    fail("validation framebuffer extent is invalid");
                    return;
                }
                renderer::capture::TextureCaptureRequest request;
                request.sourceTexture = m_deps.rhiDevice.currentSwapchainColorTexture();
                request.sourceState = RhiResourceState::Present;
                request.sourceFormat = m_deps.rhiDevice.swapchainColorFormat();
                request.width = static_cast<uint32_t>(framebufferSize.width);
                request.height = static_cast<uint32_t>(framebufferSize.height);
                request.origin = m_deps.rhiDevice.backend() == RhiBackend::OpenGL
                                     ? renderer::capture::TextureCaptureOrigin::BottomLeft
                                     : renderer::capture::TextureCaptureOrigin::TopLeft;
                request.outputPath = *capturePath;
                m_validationCaptureResult =
                    renderer::capture::captureTextureToPng(m_deps.rhiDevice, m_deps.commandListPool, request);
                if (!m_validationCaptureResult->succeeded()) {
                    return;
                }
            }
            const FrameOutput& output = m_renderRuntime->renderScene().getLastFrameOutput();
            const auto captureHdr = [this](const RhiTextureHandle texture, const bool available,
                                           const renderer::capture::TextureCaptureLinearEncoding linearEncoding,
                                           const float linearRgbScale, const std::filesystem::path& outputPath) {
                if (!available || !texture.isValid()) {
                    renderer::capture::TextureCaptureResult result;
                    result.error = renderer::capture::TextureCaptureError::InvalidRequest;
                    result.detail = "requested RTGI HDR validation signal is not available";
                    m_validationCaptureResult = std::move(result);
                    return false;
                }
                renderer::capture::TextureCaptureRequest request;
                RhiTextureDesc textureDesc;
                if (!m_deps.rhiDevice.getTextureDesc(texture, textureDesc) ||
                    textureDesc.format != RhiTextureFormat::Rgba16Float) {
                    renderer::capture::TextureCaptureResult result;
                    result.error = renderer::capture::TextureCaptureError::InvalidRequest;
                    result.detail = "requested RTGI HDR validation signal has an invalid texture contract";
                    m_validationCaptureResult = std::move(result);
                    return false;
                }
                request.sourceTexture = texture;
                request.sourceState = RhiResourceState::ShaderRead;
                request.sourceFormat = RhiTextureFormat::Rgba16Float;
                request.width = textureDesc.width;
                request.height = textureDesc.height;
                request.origin = renderer::capture::TextureCaptureOrigin::TopLeft;
                request.linearEncoding = linearEncoding;
                request.linearRgbScale = linearRgbScale;
                request.outputPath = outputPath;
                m_validationCaptureResult =
                    renderer::capture::captureTextureToExr(m_deps.rhiDevice, m_deps.commandListPool, request);
                return m_validationCaptureResult->succeeded();
            };
            if (rawCapturePath.has_value() &&
                !captureHdr(output.rtgiRawDiffuse, output.hasRtgiRawDiffuse,
                            renderer::capture::TextureCaptureLinearEncoding::NonNegativeLinearRgb, 1.0f,
                            *rawCapturePath)) {
                return;
            }
            if (denoisedCapturePath.has_value() &&
                !captureHdr(output.nrdDiffuse, output.hasNrdDiffuse,
                            output.nrdDiffuseEncoding == NrdDiffuseOutputEncoding::ReblurYCoCg
                                ? renderer::capture::TextureCaptureLinearEncoding::NrdReblurYCoCg
                                : renderer::capture::TextureCaptureLinearEncoding::NrdRelaxLinearRgb,
                            output.nrdDiffuseToPreExposedScale, *denoisedCapturePath)) {
                return;
            }
            if (leakageNormalCapturePath.has_value() &&
                !captureHdr(output.rtgiLeakageNormal, output.hasRtgiLeakageGuides,
                            renderer::capture::TextureCaptureLinearEncoding::NonNegativeLinearRgb, 1.0f,
                            *leakageNormalCapturePath)) {
                return;
            }
            if (leakageViewZCapturePath.has_value() &&
                !captureHdr(output.rtgiLeakageViewZ, output.hasRtgiLeakageGuides,
                            renderer::capture::TextureCaptureLinearEncoding::NonNegativeLinearRgb, 1.0f,
                            *leakageViewZCapturePath)) {
                return;
            }
            if (!m_validationCaptureResult.has_value()) {
                m_validationCaptureResult = renderer::capture::TextureCaptureResult{};
            }
        });
    } else if (m_captureScreenshotOnNextFrame) {
        m_captureScreenshotOnNextFrame = false;
        m_frameOrchestrator->setPreUiCallback([this]() { captureExitScreenshot(); });
    }

    if (m_renderRuntime) {
        m_renderRuntime->renderScene().setRtgiValidationCaptureRequested(rtgiHdrCaptureRequested);
    }

    // G5: Delegate frame rendering to orchestrator
    const float renderInterpolationAlpha =
        m_session.stateMachine().pausesSimulation() ? 1.0f : m_fixedInterpolationAlpha;
    return m_frameOrchestrator->renderFrame(
        m_session, *m_renderRuntime, m_validationCamera ? nullptr : m_hudPresenter.get(), m_deps.window, frameTime,
        renderInterpolationAlpha, m_validationCamera ? &*m_validationCamera : nullptr,
        m_validationFrameClock ? &*m_validationFrameClock : nullptr);
}

bool Game::configureValidationFrame(const renderer::contracts::CameraPathPose& pose, const RenderFrameClock& clock,
                                    const std::filesystem::path* capturePath,
                                    const std::filesystem::path* rtgiRawCapturePath,
                                    const std::filesystem::path* nrdDiffuseCapturePath,
                                    const std::filesystem::path* leakageNormalCapturePath,
                                    const std::filesystem::path* leakageViewZCapturePath) {
    const glm::vec3 position(pose.position);
    const glm::vec3 forward(pose.forward);
    const glm::vec3 up(pose.up);
    const float fov = static_cast<float>(pose.verticalFovDegrees);
    Camera camera;
    if (!camera.setViewPose(position, forward, up, fov)) {
        return false;
    }
    m_validationCamera = camera;
    m_validationFrameClock = clock;
    m_validationCaptureResult.reset();
    if (capturePath != nullptr) {
        m_validationCapturePath = *capturePath;
    } else {
        m_validationCapturePath.reset();
    }
    if (rtgiRawCapturePath != nullptr) {
        m_validationRtgiRawCapturePath = *rtgiRawCapturePath;
    } else {
        m_validationRtgiRawCapturePath.reset();
    }
    if (nrdDiffuseCapturePath != nullptr) {
        m_validationNrdDiffuseCapturePath = *nrdDiffuseCapturePath;
    } else {
        m_validationNrdDiffuseCapturePath.reset();
    }
    if (leakageNormalCapturePath != nullptr) {
        m_validationLeakageNormalCapturePath = *leakageNormalCapturePath;
    } else {
        m_validationLeakageNormalCapturePath.reset();
    }
    if (leakageViewZCapturePath != nullptr) {
        m_validationLeakageViewZCapturePath = *leakageViewZCapturePath;
    } else {
        m_validationLeakageViewZCapturePath.reset();
    }
    return true;
}

std::optional<renderer::capture::TextureCaptureResult> Game::takeValidationCaptureResult() {
    std::optional<renderer::capture::TextureCaptureResult> result = std::move(m_validationCaptureResult);
    m_validationCaptureResult.reset();
    return result;
}

bool Game::prepareValidationScene(const app::validation::ValidationSceneContract& contract) {
    m_validationSceneError.clear();
    if (!m_initialized) {
        m_validationSceneError = "validation gameplay session is not initialized";
        return false;
    }
    if (!isLoadingComplete()) {
        m_validationSceneError = "validation gameplay session has not completed loading";
        return false;
    }
    if (m_config.isMultiplayer()) {
        m_validationSceneError = "validation gameplay requires a local session";
        return false;
    }
    if (m_config.enableSaving) {
        m_validationSceneError = "validation gameplay requires persistence to be disabled";
        return false;
    }
    if (m_config.renderSettingsSource != GameRenderSettingsSource::FixedProfile) {
        m_validationSceneError = "validation gameplay requires a fixed renderer profile";
        return false;
    }
    if (contract.scene != ValidationScene::Voxel) {
        m_validationSceneError = "validation gameplay requires a voxel scene contract";
        return false;
    }
    if (!contract.voxelWorld.has_value()) {
        m_validationSceneError = "validation voxel scene contract has no world identity";
        return false;
    }
    World& world = m_session.world();
    world.getDayNightSystem().setTimeOfDay(static_cast<float>(contract.environment.timeOfDaySeconds));
    world.getWeatherSystem().setDebugWeatherPresetInstant(WeatherType::Clear);
    m_validationVoxelFixture = contract.voxelWorld->fixture;
    m_validationWorldSynchronizationPending = false;
    if (m_validationVoxelFixture.has_value()) {
        const app::validation::ValidationVoxelFixtureResult applied =
            app::validation::applyValidationVoxelFixture(world, *m_validationVoxelFixture);
        if (!applied.succeeded()) {
            m_validationSceneError =
                std::string(app::validation::validationVoxelFixtureErrorStableId(applied.error)) + ":" + applied.detail;
            return false;
        }
        m_validationWorldSynchronizationPending =
            m_validationVoxelFixture->id != app::validation::kValidationVoxelFixtureNoneId;
    }
    return true;
}

bool Game::isValidationSceneReady() const {
    if (!m_initialized || !isLoadingComplete() || !m_renderRuntime || m_validationWorldSynchronizationPending) {
        return false;
    }
    const RenderScene& renderScene = m_renderRuntime->renderScene();
    const ReflectionProbeCaptureFrameStats probes = renderScene.reflectionProbeCaptureStats();
    const bool probesSettled = probes.sourceCount > 0u && probes.activeProbeCount == probes.sourceCount &&
                               probes.buildingProbeCount == 0u && probes.pendingWorkItemCount == 0u &&
                               !probes.workScheduled;
    return probesSettled && renderScene.getTerrainStreamingService().isSettled(m_session.worldView());
}

void Game::discardValidationTemporalFrame() {
    if (!m_initialized || !m_renderRuntime) {
        std::abort();
    }
    m_renderRuntime->renderScene().discardValidationTemporalFrame();
}

const GpuFrameStats* Game::gpuFrameStats() const {
    if (!m_initialized || !m_renderRuntime) {
        return nullptr;
    }
    return &m_renderRuntime->renderScene().debugService().getGpuFrameStats();
}

RenderGraphFrameStats Game::renderGraphFrameStats() const {
    if (!m_initialized || !m_renderRuntime) {
        return {};
    }
    return m_renderRuntime->renderScene().renderGraphFrameStats();
}

void Game::shutdown() {
    if (!m_initialized) {
        return;
    }

    // Render runtime holds non-owning references to session-owned render systems,
    // so it must release GPU resources before the session destroys those systems.
    m_renderRuntime->shutdown();
    // Session still shuts down before the app-owned thread pool because GameServer
    // flushes pending saves through that pool.
    m_session.shutdown();
    m_initialized = false;
    m_loadPhase = LoadPhase::NotStarted;
}

bool Game::isQuitToMenuRequested() const {
    return m_session.stateMachine().isQuitToMenuRequested();
}

Game::LoadProgress Game::getLoadProgress() const {
    LoadProgress progress{};
    progress.phase = m_loadPhase;

    switch (m_loadPhase) {
    case LoadPhase::NotStarted:
        progress.progress = 0.0f;
        progress.label = "Preparing";
        break;
    case LoadPhase::Session:
        progress.progress = 0.08f;
        progress.label = "Loading world";
        break;
    case LoadPhase::RenderRuntime:
        progress.progress = 0.22f;
        progress.label = "Initializing renderer";
        break;
    case LoadPhase::Ecs:
        progress.progress = 0.38f;
        progress.label = "Restoring player";
        break;
    case LoadPhase::InitialChunks: {
        const auto chunkProgress = m_session.getInitialLoadProgress();
        progress.loadedChunks = chunkProgress.clientLoaded;
        progress.targetChunks = chunkProgress.target;
        progress.inFlightChunks = chunkProgress.inFlight;
        const float chunkRatio = chunkProgress.target > 0 ? static_cast<float>(chunkProgress.clientLoaded) /
                                                                static_cast<float>(chunkProgress.target)
                                                          : 0.0f;
        progress.progress = 0.45f + std::clamp(chunkRatio, 0.0f, 1.0f) * 0.55f;
        progress.label = chunkProgress.target > 0 && chunkProgress.clientLoaded >= chunkProgress.target &&
                                 !chunkProgress.lightingSettled
                             ? "Stabilizing lighting"
                             : "Loading chunks";
        progress.complete = chunkProgress.complete;
        break;
    }
    case LoadPhase::Complete:
        progress.progress = 1.0f;
        progress.label = "Ready";
        progress.complete = true;
        break;
    case LoadPhase::Failed:
        progress.progress = 1.0f;
        progress.label = "Loading failed";
        break;
    }
    return progress;
}

void Game::captureExitScreenshot() {
    // Only capture in single-player mode with saving enabled
    if (m_config.isMultiplayer() || m_config.worldName.empty())
        return;

    auto* server = &m_session.server();
    auto* sm = server->saveManager();
    if (!sm)
        return;

    const int w = m_deps.window.getWidth();
    const int h = m_deps.window.getHeight();
    if (w <= 0 || h <= 0)
        return;

    // Downscale to thumbnail size for reasonable file size
    constexpr int THUMB_W = 640;
    constexpr int THUMB_H = 360;
    const int readW = std::min(w, THUMB_W * 2);
    const int readH = std::min(h, THUMB_H * 2);

    RhiDevice& rhiDevice = m_deps.rhiDevice;
    const RhiTextureHandle swapchainTexture = rhiDevice.currentSwapchainColorTexture();
    if (!swapchainTexture.isValid())
        return;

    constexpr uint32_t kBytesPerPixel = 4u;
    const uint32_t tightRowBytes = static_cast<uint32_t>(readW) * kBytesPerPixel;
    const uint32_t rowAlignment = std::max(1u, rhiDevice.capabilities().textureBufferCopyRowPitchAlignment);
    const uint32_t bytesPerRow = ((tightRowBytes + rowAlignment - 1u) / rowAlignment) * rowAlignment;
    const uint64_t readbackSize = static_cast<uint64_t>(bytesPerRow) * static_cast<uint32_t>(readH);

    RhiBufferDesc readbackDesc;
    readbackDesc.debugName = "ExitScreenshot.Readback";
    readbackDesc.size = readbackSize;
    readbackDesc.usage = rhiFlag(RhiBufferUsage::TransferDst) | rhiFlag(RhiBufferUsage::MapRead);
    readbackDesc.memoryUsage = RhiMemoryUsage::GpuToCpu;
    readbackDesc.initialState = RhiResourceState::TransferDst;
    readbackDesc.memoryCategory = RhiMemoryCategory::Readback;
    const RhiBufferHandle readbackBuffer = rhiDevice.createBuffer(readbackDesc, nullptr, 0u);
    if (!readbackBuffer.isValid())
        return;

    RhiCommandList* commandListStorage = m_deps.commandListPool.acquire(RhiCommandListType::Graphics);
    if (commandListStorage == nullptr ||
        !commandListStorage->begin({"ExitScreenshot.Commands", RhiCommandListType::Graphics})) {
        rhiDevice.destroyBuffer(readbackBuffer);
        return;
    }
    RhiCommandList& commandList = *commandListStorage;
    commandList.textureBarrier({swapchainTexture, RhiResourceState::Present, RhiResourceState::TransferSrc});
    RhiTextureBufferCopy copy;
    copy.srcTexture = swapchainTexture;
    copy.dstBuffer = readbackBuffer;
    copy.bytesPerRow = bytesPerRow;
    copy.rowsPerImage = static_cast<uint32_t>(readH);
    copy.width = static_cast<uint32_t>(readW);
    copy.height = static_cast<uint32_t>(readH);
    commandList.copyTextureToBuffer(copy);
    commandList.bufferBarrier({readbackBuffer, RhiResourceState::TransferDst, RhiResourceState::HostRead});
    commandList.textureBarrier({swapchainTexture, RhiResourceState::TransferSrc, RhiResourceState::Present});
    if (!commandList.end()) {
        std::abort();
    }
    RhiCommandList* submittedCommandLists[] = {&commandList};
    if (!rhiDevice.submit({"ExitScreenshot.Submit", submittedCommandLists, 1u})) {
        std::abort();
    }
    rhiDevice.waitIdle();

    const auto* pixels = static_cast<const uint8_t*>(rhiDevice.mapBuffer(readbackBuffer, 0u, readbackSize));
    if (pixels == nullptr) {
        rhiDevice.destroyBuffer(readbackBuffer);
        return;
    }

    std::vector<uint8_t> flipped(readW * readH * 3);
    for (int y = 0; y < readH; ++y) {
        const uint8_t* sourceRow = pixels + static_cast<uint64_t>(readH - 1 - y) * bytesPerRow;
        uint8_t* destinationRow = flipped.data() + static_cast<size_t>(y) * static_cast<size_t>(readW) * 3u;
        for (int x = 0; x < readW; ++x) {
            destinationRow[x * 3 + 0] = sourceRow[x * 4 + 0];
            destinationRow[x * 3 + 1] = sourceRow[x * 4 + 1];
            destinationRow[x * 3 + 2] = sourceRow[x * 4 + 2];
        }
    }
    rhiDevice.unmapBuffer(readbackBuffer);
    rhiDevice.destroyBuffer(readbackBuffer);

    sm->saveScreenshot(flipped.data(), readW, readH);
    MECRAFT_LOG_PRINTF("[Save] Captured exit screenshot (%dx%d)\n", readW, readH);
}

void Game::clearQuitToMenuRequest() {
    m_session.stateMachine().clearQuitToMenuRequest();
}

void Game::requestExitScreenshot() {
    if (m_loadPhase == LoadPhase::Complete) {
        m_captureScreenshotOnNextFrame = true;
    }
}
