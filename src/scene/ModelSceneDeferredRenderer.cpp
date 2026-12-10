#include "ModelSceneDeferredRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_inverse.hpp>

#include "renderer/core/DeferredPipeline.h"
#include "renderer/core/IDeferredGeometryProvider.h"
#include "renderer/core/RenderScene.h"
#include "renderer/contracts/TemporalReprojectionContract.h"
#include "renderer/debug/RenderDebugService.h"
#include "renderer/passes/PostProcessPass.h"
#include "renderer/passes/Fsr1Pass.h"
#include "renderer/passes/TemporalUpscalePass.h"
#include "renderer/renderers/GameplaySkyRenderer.h"
#include "renderer/rhi/RhiCommandList.h"
#include "renderer/rhi/RhiCommandListPool.h"
#include "renderer/rhi/RhiDevice.h"
#include "renderer/shadow/ShadowRenderer.h"
#include "renderer/targets/DeferredRenderTargets.h"
#include "renderer/upscaling/Fsr31TemporalConfig.h"
#include "resource/GameResources.h"
#include "ui/imgui/ImGuiRhiRenderer.h"
#include "world/DayNightSystem.h"
#include "world/WeatherSystem.h"

namespace {
SkyColorsData convertSkyColors(const GameplaySkyRenderer::SkyColors& source) {
    SkyColorsData result;
    result.top = source.top;
    result.horizon = source.horizon;
    result.fog = source.fog;
    result.halo = source.halo;
    result.sunDirection = source.sunDirection;
    result.sunScatter = source.sunScatter;
    result.sunLightColor = source.sunLightColor;
    result.skyAmbientColor = source.skyAmbientColor;
    result.shadowTintColor = source.shadowTintColor;
    result.horizonScatterColor = source.horizonScatterColor;
    result.cloudColor = source.cloudColor;
    result.moonDirection = source.moonDirection;
    result.moonLightColor = source.moonLightColor;
    result.haloStrength = source.haloStrength;
    result.horizonHaze = source.horizonHaze;
    result.sunGlare = source.sunGlare;
    result.sunVisibility = source.sunVisibility;
    result.moonVisibility = source.moonVisibility;
    result.moonPhaseAngle = source.moonPhaseAngle;
    result.dayFactor = source.dayFactor;
    result.nightFactor = source.nightFactor;
    result.horizonFactor = source.horizonFactor;
    result.rainFactor = source.rainFactor;
    result.wetnessFactor = source.wetnessFactor;
    result.cloudinessFactor = source.cloudinessFactor;
    return result;
}

SkyIlluminanceData convertSkyIlluminance(const GameplaySkyRenderer::SkyIlluminanceData& source) {
    SkyIlluminanceData result;
    result.directIlluminance = source.directIlluminance;
    result.skyIlluminance = source.skyIlluminance;
    result.sunIlluminance = source.sunIlluminance;
    result.moonIlluminance = source.moonIlluminance;
    result.cloudDynamicWeather = source.cloudDynamicWeather;
    return result;
}

RenderSettings modelSceneSettings() {
    RenderSettings settings;
    settings.pipelineMode = PipelineMode::Deferred;
    settings.occlusion.hiZEnabled = false;
    settings.transparent.waterEffectsEnabled = false;
    settings.transparent.compositeEnabled = false;
    settings.weather.particlesEnabled = false;
    settings.weather.rainLinesEnabled = false;
    settings.taa.enabled = false;
    settings.upscale.type = TemporalUpscalerType::Native;
    settings.postProcess.motionBlurEnabled = false;
    settings.postProcess.dofEnabled = false;
    settings.shadow.gpuCascadeCullEnabled = false;
    settings.renderGraph.multithreadedRecordEnabled = false;
    settings.fog.autoDistanceByRenderDistance = false;
    return settings;
}

PostProcessEffects buildPostProcessEffects(const RenderSettings& settings, const FrameContext& context) {
    PostProcessEffects effects;
    effects.preExposure = context.preExposure;
    effects.bloomEnabled = settings.postProcess.bloomEnabled;
    effects.bloomMipCount = settings.postProcess.bloomMipCount;
    effects.bloomThreshold = settings.postProcess.bloomThreshold;
    effects.bloomStrength = settings.postProcess.bloomStrength;
    effects.autoExposureEnabled = settings.postProcess.autoExposureEnabled;
    effects.autoExposureMin = settings.postProcess.autoExposureMin;
    effects.autoExposureMax = settings.postProcess.autoExposureMax;
    effects.autoExposureSpeed = settings.postProcess.autoExposureSpeed;
    effects.autoExposureBias = settings.postProcess.autoExposureBias;
    effects.autoExposureDayFactor = context.skyIntensity;
    effects.sunRaysEnabled = settings.postProcess.sunRaysEnabled;
    effects.sunRayStrength = settings.postProcess.sunRayStrength;
    effects.shaderpackGradingEnabled = settings.postProcess.shaderpackGradingEnabled;
    effects.tonemapMode = settings.postProcess.tonemapMode;
    effects.colorTemperature = settings.postProcess.colorTemperature;
    effects.vibrance = settings.postProcess.vibrance;
    effects.highlightCompression = settings.postProcess.highlightCompression;
    effects.filmEmulationStrength = settings.postProcess.filmEmulationStrength;
    effects.redModifierStrength = settings.postProcess.redModifierStrength;
    effects.colorLuma =
        glm::vec3(settings.postProcess.colorLumaR, settings.postProcess.colorLumaG, settings.postProcess.colorLumaB);
    effects.splitToneStrength = settings.postProcess.splitToneStrength;
    effects.vignetteStrength = settings.postProcess.vignetteStrength;
    effects.noiseDitherStrength = settings.postProcess.noiseDitherStrength;
    effects.sharpenStrength = settings.postProcess.sharpenStrength;
    effects.exposure = settings.postProcess.exposure;
    effects.gamma = settings.postProcess.gamma;
    effects.saturation = settings.postProcess.saturation;
    effects.contrast = settings.postProcess.contrast;
    effects.purkinjeShiftEnabled = settings.postProcess.purkinjeShiftEnabled;
    effects.bloomyFogEnabled = settings.postProcess.bloomyFogEnabled;
    effects.weatherWetness = context.weather.wetness;
    effects.weatherStorm = context.weather.storm;
    effects.skyWetness = context.weather.skyWetness;
    effects.fogWetness = context.weather.fogWetness;
    effects.cloudWetness = context.weather.cloudWetness;
    effects.weatherExposureBias = settings.weather.exposureBias;
    effects.weatherPostRainFog = settings.weather.postRainFog;
    effects.gameTime = context.shaderTime;

    const glm::vec4 sunClip =
        context.camera.viewProj * glm::vec4(context.camera.position + context.skyColors.sunDirection * 256.0f, 1.0f);
    if (sunClip.w > 0.0001f) {
        const glm::vec3 ndc = glm::vec3(sunClip) / sunClip.w;
        effects.sunScreenPos = glm::vec2(ndc.x * 0.5f + 0.5f, 1.0f - (ndc.y * 0.5f + 0.5f));
        const float onScreenX = 1.0f - std::clamp(std::abs(effects.sunScreenPos.x - 0.5f) * 2.0f, 0.0f, 1.0f);
        const float onScreenY = 1.0f - std::clamp(std::abs(effects.sunScreenPos.y - 0.5f) * 2.0f, 0.0f, 1.0f);
        const float horizonFade = std::clamp((context.skyColors.sunDirection.y + 0.05f) / 0.45f, 0.0f, 1.0f);
        effects.sunVisibility = std::clamp(onScreenX * onScreenY * horizonFade, 0.0f, 1.0f);
    }
    return effects;
}
} // namespace

struct ModelSceneDeferredRenderer::Impl {
    [[nodiscard]] bool fsr1Enabled() const {
        return settings.upscale.fsr1Enabled && settings.upscale.type == TemporalUpscalerType::Native &&
               settings.upscale.fsr1RenderScale < 0.999f;
    }

    [[nodiscard]] std::optional<TemporalExtent> resolveRenderExtent(const TemporalExtent outputExtent) const {
        if (settings.upscale.type == TemporalUpscalerType::Fsr31) {
#if defined(MECRAFT_ENABLE_FSR31)
            const Fsr31RenderExtentResult result = queryFsr31RenderExtent(settings.upscale.quality, outputExtent);
            if (!result.succeeded()) {
                return std::nullopt;
            }
            return result.extent;
#else
            return std::nullopt;
#endif
        }
        if (fsr1Enabled()) {
            const float scale = settings.upscale.fsr1RenderScale;
            return TemporalExtent{
                std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outputExtent.width) * scale))),
                std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outputExtent.height) * scale)))};
        }
        return outputExtent;
    }

    [[nodiscard]] bool beginDebugFrame() {
        RhiCommandList* commandList = commandListPool->acquire(RhiCommandListType::Graphics);
        if (commandList == nullptr || !commandList->begin({"ModelScene.DebugFrame", RhiCommandListType::Graphics})) {
            return false;
        }
        debugService.beginFrame(*commandList);
        if (!commandList->end()) {
            return false;
        }
        RhiCommandList* submitted[] = {commandList};
        return rhiDevice->submit({"ModelScene.DebugFrame.Submit", submitted, 1u, RhiQueueType::Graphics});
    }

    /// Invalidate model-scene histories and preserve their cause until a frame succeeds.
    /// @param reasons Non-empty bitmask describing why existing histories are invalid.
    void invalidateTemporalHistory(const TemporalResetReasons reasons) {
        pendingTemporalResetReasons |= reasons;
        hasPreviousContext = false;
        pipeline.invalidateHistory();
    }

    [[nodiscard]] std::optional<FrameContext> buildFrameContext(const glm::mat4& view, const glm::mat4& projection,
                                                                const glm::vec3& cameraPosition, const float nearPlane,
                                                                const float farPlane, const float verticalFovDegrees,
                                                                const RenderFrameClock& frameClock) {
        FrameContext context;
        context.camera.view = view;
        context.camera.projection = projection;
        context.camera.viewProj = projection * view;
        context.camera.jitteredViewProj = context.camera.viewProj;
        context.camera.invViewProj = glm::inverse(context.camera.viewProj);
        context.camera.jitteredInvViewProj = context.camera.invViewProj;
        context.camera.position = cameraPosition;
        context.camera.nearPlane = nearPlane;
        context.camera.farPlane = farPlane;
        context.camera.fovDegrees = verticalFovDegrees;
        const TemporalExtent renderExtent{renderWidth, renderHeight};
        const TemporalExtent outputExtent{width, height};
        context.temporalExtents = makeTemporalFrameExtents(renderExtent, renderExtent, renderExtent, outputExtent);
        context.sceneCaptureColorTexture = postProcess.sceneColorTextureHandle();
        context.sceneCaptureDepthTexture = postProcess.sceneDepthTextureHandle();
        context.sceneCaptureColorView = postProcess.sceneColorTextureViewHandle();
        context.sceneCaptureDepthView = postProcess.sceneDepthTextureViewHandle();
        context.frameIndex = frameClock.frameIndex;
        context.deltaTime = frameClock.deltaTimeSeconds;
        context.animationTime = static_cast<float>(std::fmod(frameClock.animationTimeSeconds, 16.0));
        context.shaderTime = static_cast<float>(std::fmod(frameClock.shaderTimeSeconds, 8192.0));
        context.preExposure = 1.0f;
        if (settings.upscale.type == TemporalUpscalerType::Fsr31) {
#if defined(MECRAFT_ENABLE_FSR31)
            const Fsr31JitterResult jitter = queryFsr31Jitter(context.frameIndex, context.temporalExtents.renderExtent,
                                                              context.temporalExtents.outputExtent);
            if (!jitter.succeeded()) {
                return std::nullopt;
            }
            context.jitter = jitter.jitter;
#endif
        }
        glm::mat4 jitteredProjection = context.camera.projection;
        for (int column = 0; column < 4; ++column) {
            jitteredProjection[column][0] += context.jitter.projectionOffset.x * context.camera.projection[column][3];
            jitteredProjection[column][1] += context.jitter.projectionOffset.y * context.camera.projection[column][3];
        }
        context.camera.jitteredViewProj = jitteredProjection * view;
        context.camera.jitteredInvViewProj = glm::inverse(context.camera.jitteredViewProj);
        TemporalResetReasons explicitResetReasons = pendingTemporalResetReasons;
        if (hasPreviousContext && previousContext.frameIndex + 1u != context.frameIndex) {
            explicitResetReasons = explicitResetReasons | TemporalResetReason::FrameDiscontinuity;
        }
        context.temporalResetReasons = evaluateTemporalResetReasons(hasPreviousContext, previousContext.temporalExtents,
                                                                    context.temporalExtents, explicitResetReasons, {});
        if (!ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, context.temporalResetReasons)) {
            context.prevCamera = previousContext.camera;
            context.previousJitter = previousContext.jitter;
            context.previousViewProj = previousContext.camera.viewProj;
            context.previousInvViewProj = previousContext.camera.invViewProj;
            context.previousJitteredViewProj = previousContext.camera.jitteredViewProj;
            context.previousPreExposure = previousContext.preExposure;
        } else {
            context.prevCamera = context.camera;
            context.previousJitter = context.jitter;
            context.previousViewProj = context.camera.viewProj;
            context.previousInvViewProj = context.camera.invViewProj;
            context.previousJitteredViewProj = context.camera.jitteredViewProj;
            context.previousPreExposure = context.preExposure;
        }
        context.previousViewProjWithCurrentJitter = context.previousViewProj;
        if (usesTemporalProjectionJitter(settings.upscale.type, settings.taa.enabled)) {
            for (int column = 0; column < 4; ++column) {
                context.previousViewProjWithCurrentJitter[column][0] +=
                    context.jitter.projectionOffset.x * context.previousViewProj[column][3];
                context.previousViewProjWithCurrentJitter[column][1] +=
                    context.jitter.projectionOffset.y * context.previousViewProj[column][3];
            }
        }
        const glm::mat4& rasterViewProjection =
            usesTemporalProjectionJitter(settings.upscale.type, settings.taa.enabled) ? context.camera.jitteredViewProj
                                                                                      : context.camera.viewProj;
        context.velocityClipToPrevClip = glm::mat4(glm::dmat4(context.previousViewProjWithCurrentJitter) *
                                                   glm::inverse(glm::dmat4(rasterViewProjection)));
        context.skyVelocityClipToPrevClip = renderer::contracts::makeTemporalSkyClipToPrevClip(
            context.camera.projection, context.camera.view, context.prevCamera.projection, context.prevCamera.view,
            context.jitter.projectionOffset, usesTemporalProjectionJitter(settings.upscale.type, settings.taa.enabled));

        const WeatherState& weatherState = weather.getRenderState();
        const WeatherDerived& weatherDerived = weather.getDerived();
        context.weather.wetness = weatherState.wetness;
        context.weather.storm = weatherState.storm;
        context.weather.surfaceWetness = weatherDerived.surfaceWetness;
        context.weather.skyWetness = weatherDerived.skyWetness;
        context.weather.fogWetness = weatherDerived.fogWetness;
        context.weather.cloudWetness = weatherDerived.cloudWetness;
        context.weather.precipitation = weatherDerived.precipitation;
        context.weather.rainStrength = weatherDerived.rainStrength;
        context.weather.thunderStrength = weatherDerived.thunderStrength;
        context.weather.lightningFlash = weatherDerived.lightningFlash;
        context.weather.aerialReduction = weatherState.aerialReduction;

        const GameplaySkyRenderer::SkyColors skyColors = sky.computeSkyColors(dayNight);
        context.skyColors = convertSkyColors(skyColors);
        context.skyIlluminance =
            convertSkyIlluminance(sky.computeSkyIlluminance(skyColors, context.weather.wetness, context.weather.storm));
        context.skyIntensity = dayNight.getSkyIntensity();

        context.fog.enabled = settings.fog.enabled;
        context.fog.mode = settings.fog.mode;
        context.fog.color = settings.fog.color;
        context.fog.startDistance = settings.fog.startDistance;
        context.fog.endDistance = settings.fog.endDistance;
        context.fog.density = settings.fog.density;
        context.volumetric.lightEnabled = settings.volumetric.lightEnabled;
        context.volumetric.uwLightEnabled = settings.volumetric.uwLightEnabled;
        context.volumetric.fogEnabled = settings.volumetric.fogEnabled;
        context.volumetric.fogStrength = settings.volumetric.fogStrength;
        context.volumetric.underwaterLightStrength = settings.volumetric.underwaterLightStrength;
        context.volumetric.fogCenterHeight = settings.volumetric.fogCenterHeight;
        context.volumetric.fogHeightSpread = settings.volumetric.fogHeightSpread;
        context.volumetric.fogNoiseScale = settings.volumetric.fogNoiseScale;
        context.volumetric.fogLightStrength = settings.volumetric.fogLightStrength;
        context.volumetric.fogDensityScale = settings.volumetric.fogDensityScale;
        context.volumetric.fogSamples = std::clamp(settings.volumetric.fogSamples, 2, 50);
        context.cloud.shadowsEnabled = settings.cloud.shadowsEnabled;
        context.cloud.shadowStrength = settings.cloud.shadowStrength;
        context.cloud.shadowScale = settings.cloud.shadowScale;
        context.cloud.shadowSpeed = settings.cloud.shadowSpeed;
        context.cloud.timeScale = settings.cloud.timeScale;
        context.cloud.coverage = 1.0f;
        context.cloud.density = 0.85f * std::clamp(settings.cloud.density, 0.0f, 2.5f);
        context.cloud.height = settings.cloud.height;
        context.cloud.thickness = settings.cloud.thickness;
        context.cloud.planarCoverage = settings.cloud.planarCoverage;
        context.cloud.planarDensity = settings.cloud.planarDensity;
        context.cloud.planarAltitude = settings.cloud.planarAltitude;
        context.atmosphere.aerialStrength = settings.postProcess.aerialStrength;
        context.atmosphere.horizonScatterStrength = settings.postProcess.horizonScatterStrength;
        context.atmosphere.sunWarmth = settings.postProcess.sunWarmth;
        context.atmosphere.skyCoolness = settings.postProcess.skyCoolness;
        context.atmosphere.directWeatherOcclusionOverride = 0;
        context.atmosphere.directWeatherOcclusion = 0.0f;
        context.moonShadowActive = context.skyColors.moonVisibility > context.skyColors.sunVisibility;
        context.shared = &shared;
        context.dayNightSystem = &dayNight;
        context.weatherSystem = &weather;
        context.debugService = &debugService;
        return context;
    }

    GameResources* resources = nullptr;
    RhiDevice* rhiDevice = nullptr;
    RhiCommandListPool* commandListPool = nullptr;
    ImGuiRhiRenderer* imguiRenderer = nullptr;
    IDeferredGeometryProvider* geometryProvider = nullptr;
    DeferredRenderTargets targets;
    GameplaySkyRenderer sky;
    shadow::ShadowRenderer shadowRenderer;
    DeferredPipeline pipeline;
    PostProcessPass postProcess;
    Fsr1Pass fsr1;
    TemporalUpscalePass temporalUpscale;
    RenderDebugService debugService;
    renderer::core::GlobalBindlessSet globalBindlessSet;
    renderer::rt::SceneTlasCache sceneTlasCache;
    DayNightSystem dayNight;
    WeatherSystem weather;
    bool timePaused = true;
    float timeScale = 1.0f;
    bool instantWeatherTransition = true;
    SharedRenderResources shared;
    RenderSettings settings = modelSceneSettings();
    FrameOutput lastFrameOutput;
    FrameContext previousContext;
    RhiSamplerHandle viewportSampler;
    uint64_t textureId = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t renderWidth = 0u;
    uint32_t renderHeight = 0u;
    bool viewportUsesFsr1 = false;
    bool initialized = false;
    bool hasPreviousContext = false;
    bool captureRtgiValidationOutputs = false;
    TemporalResetReasons pendingTemporalResetReasons = temporalResetReasonBit(TemporalResetReason::FirstFrame);
    std::string error;
};

ModelSceneDeferredRenderer::ModelSceneDeferredRenderer() : m_impl(std::make_unique<Impl>()) {}

ModelSceneDeferredRenderer::~ModelSceneDeferredRenderer() {
    shutdown();
}

bool ModelSceneDeferredRenderer::init(GameResources& resources, RhiDevice& rhiDevice,
                                      RhiCommandListPool& commandListPool, ImGuiRhiRenderer& imguiRenderer,
                                      IDeferredGeometryProvider& geometryProvider) {
    shutdown();
    Impl& state = *m_impl;
    state.resources = &resources;
    state.rhiDevice = &rhiDevice;
    state.commandListPool = &commandListPool;
    state.imguiRenderer = &imguiRenderer;
    state.geometryProvider = &geometryProvider;
    if (!state.targets.init(rhiDevice, commandListPool) ||
        !state.targets.loadAtmosphereLut("assets/textures/atmosphere/Final.lut")) {
        state.error = "failed to initialize model scene deferred targets";
        shutdown();
        return false;
    }
    state.sky.init(rhiDevice);
    state.postProcess.init(resources, commandListPool);
    state.fsr1.init(commandListPool);
    state.temporalUpscale.init(rhiDevice, commandListPool);
    state.debugService.init(rhiDevice);
    if (!state.sceneTlasCache.init(&rhiDevice)) {
        state.error = state.sceneTlasCache.lastError();
        shutdown();
        return false;
    }
    if (rhiDevice.backend() == RhiBackend::Vulkan) {
        const renderer::core::GlobalBindlessSetError bindlessError = state.globalBindlessSet.initialize(rhiDevice, {});
        if (bindlessError != renderer::core::GlobalBindlessSetError::None) {
            state.error = std::string("failed to initialize model scene Global Bindless Set: ") +
                          renderer::core::globalBindlessSetErrorStableId(bindlessError);
            shutdown();
            return false;
        }
    }
    state.dayNight.setTimeOfDay(300.0f);
    state.weather.setDebugWeatherPresetInstant(WeatherType::Clear);

    RhiSamplerDesc samplerDesc;
    samplerDesc.minFilter = RhiFilter::Linear;
    samplerDesc.magFilter = RhiFilter::Linear;
    samplerDesc.mipmapMode = RhiMipmapMode::Nearest;
    samplerDesc.addressU = RhiAddressMode::ClampToEdge;
    samplerDesc.addressV = RhiAddressMode::ClampToEdge;
    samplerDesc.addressW = RhiAddressMode::ClampToEdge;
    state.viewportSampler = rhiDevice.createSampler(samplerDesc);
    if (!state.viewportSampler.isValid()) {
        state.error = "failed to create model scene viewport sampler";
        shutdown();
        return false;
    }

    state.shared.rhiDevice = &rhiDevice;
    state.shared.commandListPool = &commandListPool;
    state.shared.sceneTlasCache = &state.sceneTlasCache;
    state.shared.globalBindlessSet = state.globalBindlessSet.initialized() ? &state.globalBindlessSet : nullptr;
    state.shared.deferredTargets = &state.targets;
    state.shared.sky = &state.sky;
    state.shared.shadowRenderer = &state.shadowRenderer;
    state.shared.resources = &resources;
    state.shared.deferredGeometryProvider = &geometryProvider;
    state.pipeline.init(state.shared);
    state.initialized = true;
    return true;
}

void ModelSceneDeferredRenderer::shutdown() {
    if (!m_impl) {
        return;
    }
    Impl& state = *m_impl;
    if (state.imguiRenderer != nullptr && state.textureId != 0u) {
        state.imguiRenderer->unregisterTexture(static_cast<ImTextureID>(state.textureId));
    }
    state.textureId = 0u;
    if (state.initialized) {
        state.pipeline.shutdown();
    }
    state.globalBindlessSet.shutdown();
    state.sceneTlasCache.shutdown();
    state.temporalUpscale.shutdown();
    state.fsr1.shutdown();
    state.postProcess.shutdown();
    state.debugService.shutdown();
    state.sky.shutdown();
    state.targets.shutdown();
    if (state.rhiDevice != nullptr && state.viewportSampler.isValid()) {
        state.rhiDevice->destroySampler(state.viewportSampler);
    }
    state.viewportSampler = {};
    state.shared = {};
    state.resources = nullptr;
    state.rhiDevice = nullptr;
    state.commandListPool = nullptr;
    state.imguiRenderer = nullptr;
    state.geometryProvider = nullptr;
    state.width = 0u;
    state.height = 0u;
    state.renderWidth = 0u;
    state.renderHeight = 0u;
    state.viewportUsesFsr1 = false;
    state.hasPreviousContext = false;
    state.captureRtgiValidationOutputs = false;
    state.pendingTemporalResetReasons = temporalResetReasonBit(TemporalResetReason::FirstFrame);
    state.initialized = false;
}

bool ModelSceneDeferredRenderer::ensureViewport(const uint32_t width, const uint32_t height) {
    Impl& state = *m_impl;
    if (!state.initialized || width == 0u || height == 0u) {
        return false;
    }
    const TemporalExtent outputExtent{width, height};
    const std::optional<TemporalExtent> renderExtent = state.resolveRenderExtent(outputExtent);
    if (!renderExtent.has_value()) {
        state.error = "invalid model scene upscaler resolution settings";
        return false;
    }
    const bool useFsr1 = state.fsr1Enabled();
    const bool resized = state.width != width || state.height != height || state.renderWidth != renderExtent->width ||
                         state.renderHeight != renderExtent->height;
    const bool bindingChanged = state.viewportUsesFsr1 != useFsr1;
    if ((resized || bindingChanged) && state.textureId != 0u) {
        state.imguiRenderer->unregisterTexture(static_cast<ImTextureID>(state.textureId));
        state.textureId = 0u;
    }
    if (!state.postProcess.beginSceneCapture(*state.rhiDevice, static_cast<int>(renderExtent->width),
                                             static_cast<int>(renderExtent->height)) ||
        !state.postProcess.prepareTextureOutput(*state.rhiDevice,
                                                static_cast<int>(useFsr1 ? renderExtent->width : width),
                                                static_cast<int>(useFsr1 ? renderExtent->height : height))) {
        state.error = "failed to allocate model scene post-process targets";
        return false;
    }
    if (!useFsr1 && !state.temporalUpscale.prepareOutputTarget(state.settings.upscale, *renderExtent, outputExtent)) {
        state.error = "failed to allocate model scene temporal upscale target";
        return false;
    }
    if (useFsr1 &&
        !state.fsr1.prepareTextureOutput(*state.rhiDevice, static_cast<int>(width), static_cast<int>(height))) {
        state.error = "failed to allocate model scene FSR 1 output target";
        return false;
    }
    if (resized) {
        state.width = width;
        state.height = height;
        state.renderWidth = renderExtent->width;
        state.renderHeight = renderExtent->height;
        state.invalidateTemporalHistory(temporalResetReasonBit(TemporalResetReason::ResourceExtent));
    }
    if (state.textureId == 0u) {
        const RhiTextureViewHandle viewportView =
            useFsr1 ? state.fsr1.outputTextureViewHandle() : state.postProcess.compositeTextureViewHandle();
        state.textureId =
            static_cast<uint64_t>(state.imguiRenderer->registerTexture(viewportView, state.viewportSampler));
        if (state.textureId == 0u) {
            state.error = "failed to register model scene post-process texture";
            return false;
        }
    }
    state.viewportUsesFsr1 = useFsr1;
    state.error.clear();
    return true;
}

bool ModelSceneDeferredRenderer::render(const glm::mat4& view, const glm::mat4& projection,
                                        const glm::vec3& cameraPosition, const float nearPlane, const float farPlane,
                                        const float verticalFovDegrees, const RenderFrameClock& frameClock) {
    Impl& state = *m_impl;
    if (!state.initialized || state.width == 0u || state.height == 0u || !state.beginDebugFrame()) {
        state.error = "failed to begin model scene deferred frame";
        return false;
    }
    state.sceneTlasCache.beginFrame();
    if (state.rhiDevice->backend() == RhiBackend::Vulkan) {
        const std::optional<renderer::rt::SceneTlasView> activeTlas = state.sceneTlasCache.activeView();
        if (activeTlas.has_value()) {
            const renderer::core::GlobalBindlessSetError bindlessError =
                state.globalBindlessSet.setAccelerationStructure(activeTlas->accelerationStructure);
            if (bindlessError != renderer::core::GlobalBindlessSetError::None) {
                state.error = std::string("failed to publish model scene Active TLAS: ") +
                              renderer::core::globalBindlessSetErrorStableId(bindlessError);
                return false;
            }
        }
    }
    if (!std::isfinite(verticalFovDegrees) || verticalFovDegrees <= 1.0f || verticalFovDegrees >= 179.0f ||
        !std::isfinite(frameClock.deltaTimeSeconds) || frameClock.deltaTimeSeconds < 0.0f ||
        !std::isfinite(frameClock.animationTimeSeconds) || !std::isfinite(frameClock.shaderTimeSeconds)) {
        state.error = "invalid model scene camera or frame clock";
        return false;
    }
    if (!state.timePaused) {
        state.dayNight.update(frameClock.deltaTimeSeconds * state.timeScale);
    }
    state.weather.update(frameClock.deltaTimeSeconds);
    const std::optional<FrameContext> builtContext =
        state.buildFrameContext(view, projection, cameraPosition, nearPlane, farPlane, verticalFovDegrees, frameClock);
    if (!builtContext.has_value()) {
        state.error = "failed to build model scene temporal frame context";
        return false;
    }
    FrameContext context = *builtContext;
    context.captureRtgiValidationOutputs = state.captureRtgiValidationOutputs;
    std::vector<renderer::contracts::SceneLight> lights;
    std::string lightError;
    if (state.geometryProvider == nullptr ||
        !state.geometryProvider->collectSceneLights(cameraPosition, lights, lightError)) {
        state.error = lightError.empty() ? "failed to collect model scene GPU lights" : std::move(lightError);
        return false;
    }
    if (!state.pipeline.setSceneLights(std::move(lights))) {
        state.error = "model scene light snapshot violates the local-shadow contract";
        return false;
    }
    const FrameOutput output = state.pipeline.renderFrame(context, state.settings, nullptr);
    if (!output.sceneColor.isValid() || !output.gbufferDepth.isValid()) {
        state.error = "failed to render model scene deferred pipeline";
        return false;
    }
    state.lastFrameOutput = output;
    if (!state.fsr1Enabled()) {
        TemporalFrameInput temporalInput;
        temporalInput.frameIndex = context.frameIndex;
        temporalInput.extents = context.temporalExtents;
        temporalInput.jitter = context.jitter;
        temporalInput.motionVectorScale = {static_cast<float>(context.temporalExtents.renderExtent.width),
                                           static_cast<float>(context.temporalExtents.renderExtent.height)};
        temporalInput.frameDeltaMilliseconds = frameClock.deltaTimeSeconds * 1000.0f;
        temporalInput.preExposure = context.preExposure;
        temporalInput.previousPreExposure = context.previousPreExposure;
        temporalInput.cameraNear = nearPlane;
        temporalInput.cameraFar = farPlane;
        temporalInput.verticalFovRadians = glm::radians(verticalFovDegrees);
        temporalInput.cameraAspectRatio = static_cast<float>(state.width) / static_cast<float>(state.height);
        temporalInput.cameraViewToClip = projection;
        temporalInput.clipToCameraView = glm::inverse(projection);
        temporalInput.clipToPrevClip = context.previousViewProj * glm::inverse(context.camera.viewProj);
        temporalInput.prevClipToClip = glm::inverse(temporalInput.clipToPrevClip);
        const glm::mat4 inverseView = glm::inverse(view);
        temporalInput.cameraPosition = cameraPosition;
        temporalInput.cameraRight = glm::normalize(glm::vec3(inverseView[0]));
        temporalInput.cameraUp = glm::normalize(glm::vec3(inverseView[1]));
        temporalInput.cameraForward = glm::normalize(-glm::vec3(inverseView[2]));
        temporalInput.depthInverted = false;
        temporalInput.resetReasons =
            context.temporalResetReasons & temporalResetReasonMaskForOwner(TemporalHistoryOwner::Upscaler);
        temporalInput.textures.hdrColor = state.postProcess.sceneColorTextureHandle();
        temporalInput.textures.hdrColorView = state.postProcess.sceneColorTextureViewHandle();
        temporalInput.textures.depth = output.gbufferDepth;
        temporalInput.textures.depthView = state.targets.depthTextureViewHandle();
        temporalInput.textures.velocity = state.targets.velocityTextureHandle();
        temporalInput.textures.velocityView = state.targets.velocityTextureViewHandle();
        temporalInput.textures.exposure = state.postProcess.exposureTextureHandle();
        temporalInput.textures.exposureView = state.postProcess.exposureTextureViewHandle();
        temporalInput.textures.reactiveMask = output.reactiveMask;
        temporalInput.textures.reactiveMaskView = state.targets.reactiveMaskTextureViewHandle();
        temporalInput.textures.transparencyMask = output.transparencyMask;
        temporalInput.textures.transparencyMaskView = state.targets.transparencyMaskTextureViewHandle();
        if (state.settings.upscale.type == TemporalUpscalerType::Native) {
            temporalInput.textures.outputHdrColor = output.sceneColor;
            temporalInput.textures.outputHdrColorView = state.postProcess.sceneColorTextureViewHandle();
        } else {
            temporalInput.textures.outputHdrColor = state.temporalUpscale.outputTextureHandle();
            temporalInput.textures.outputHdrColorView = state.temporalUpscale.outputTextureViewHandle();
        }
        const TemporalUpscaleResult upscaled = state.temporalUpscale.execute(state.settings.upscale, temporalInput);
        if (!upscaled.succeeded()) {
            state.error = std::string("failed to upscale model scene HDR output: ") +
                          TemporalUpscalePass::statusText(upscaled.status);
            return false;
        }
        if (!state.postProcess.setHdrInput(upscaled.outputHdrColor, upscaled.outputHdrColorView,
                                           static_cast<int>(upscaled.outputExtent.width),
                                           static_cast<int>(upscaled.outputExtent.height))) {
            state.error = "failed to bind model scene temporal HDR output";
            return false;
        }
    } else if (!state.postProcess.setHdrInput(
                   state.postProcess.sceneColorTextureHandle(), state.postProcess.sceneColorTextureViewHandle(),
                   static_cast<int>(state.renderWidth), static_cast<int>(state.renderHeight))) {
        state.error = "failed to configure model scene FSR 1 HDR input";
        return false;
    }
    const bool fsr1Enabled = state.fsr1Enabled();
    state.postProcess.setFrameEffects(buildPostProcessEffects(state.settings, context));
    const RhiTextureHandle texture = state.postProcess.compositeToTexture(
        *state.rhiDevice, frameClock.deltaTimeSeconds, output.gbufferDepth, state.debugService, !fsr1Enabled);
    if (!texture.isValid()) {
        state.error = "failed to composite model scene post-process output";
        return false;
    }
    if (fsr1Enabled &&
        !state.fsr1.executeToTexture(*state.rhiDevice, texture, state.postProcess.compositeTextureViewHandle(),
                                     static_cast<int>(state.renderWidth), static_cast<int>(state.renderHeight),
                                     static_cast<int>(state.width), static_cast<int>(state.height),
                                     state.settings.upscale.fsr1Sharpness, state.debugService, true)) {
        state.error = "failed to execute model scene FSR 1 pass";
        return false;
    }
    state.previousContext = context;
    state.hasPreviousContext = true;
    state.pendingTemporalResetReasons = temporalResetReasonBit(TemporalResetReason::None);
    state.error.clear();
    return true;
}

bool ModelSceneDeferredRenderer::configureReflectionProbeCapture(IReflectionProbeCaptureRenderer& renderer,
                                                                 std::vector<ReflectionProbeCaptureSource> sources) {
    Impl& state = *m_impl;
    if (!state.initialized) {
        state.error = "model scene reflection-probe capture is not initialized";
        return false;
    }
    ReflectionProbeCapturePass* capturePass = state.pipeline.reflectionProbeCapturePass();
    if (capturePass == nullptr) {
        state.error = "model scene reflection-probe capture pass is unavailable";
        return false;
    }
    capturePass->setCaptureRenderer(&renderer);
    capturePass->setSources(std::move(sources));
    return true;
}

void ModelSceneDeferredRenderer::setTimeOfDay(const float timeOfDaySeconds) {
    Impl& state = *m_impl;
    if (!state.initialized) {
        std::abort();
    }
    const float currentTime = state.dayNight.getTimeOfDay();
    if (std::abs(currentTime - timeOfDaySeconds) <= 0.001f) {
        return;
    }
    state.dayNight.setTimeOfDay(timeOfDaySeconds);
    state.invalidateTemporalHistory(temporalResetReasonBit(TemporalResetReason::FrameDiscontinuity));
}

float ModelSceneDeferredRenderer::timeOfDay() const {
    if (!m_impl->initialized) {
        std::abort();
    }
    return m_impl->dayNight.getTimeOfDay();
}

void ModelSceneDeferredRenderer::setTimePaused(const bool paused) {
    if (!m_impl->initialized) {
        std::abort();
    }
    m_impl->timePaused = paused;
}

bool ModelSceneDeferredRenderer::timePaused() const {
    if (!m_impl->initialized) {
        std::abort();
    }
    return m_impl->timePaused;
}

void ModelSceneDeferredRenderer::setTimeScale(const float scale) {
    if (!m_impl->initialized || !std::isfinite(scale) || scale <= 0.0f) {
        std::abort();
    }
    m_impl->timeScale = scale;
}

float ModelSceneDeferredRenderer::timeScale() const {
    if (!m_impl->initialized) {
        std::abort();
    }
    return m_impl->timeScale;
}

void ModelSceneDeferredRenderer::setWeather(const WeatherType weather, const bool instant) {
    if (!m_impl->initialized) {
        std::abort();
    }
    m_impl->weather.setDebugWeatherPreset(weather, instant);
    m_impl->instantWeatherTransition = instant;
    m_impl->invalidateTemporalHistory(temporalResetReasonBit(TemporalResetReason::FrameDiscontinuity));
}

WeatherType ModelSceneDeferredRenderer::weather() const {
    if (!m_impl->initialized) {
        std::abort();
    }
    return m_impl->weather.getTargetState().type;
}

bool ModelSceneDeferredRenderer::weatherTransitionInstant() const {
    if (!m_impl->initialized) {
        std::abort();
    }
    return m_impl->instantWeatherTransition;
}

void ModelSceneDeferredRenderer::setSettings(const RenderSettings& settings) {
    Impl& state = *m_impl;
    if (!state.initialized) {
        std::abort();
    }
    TemporalResetReasons resetReasons = temporalResetReasonBit(TemporalResetReason::Method);
    if (settings.upscale.quality != state.settings.upscale.quality ||
        settings.upscale.outputWidth != state.settings.upscale.outputWidth ||
        settings.upscale.outputHeight != state.settings.upscale.outputHeight ||
        settings.upscale.dynamicResolutionEnabled != state.settings.upscale.dynamicResolutionEnabled ||
        std::abs(settings.upscale.fsr1RenderScale - state.settings.upscale.fsr1RenderScale) > 0.0001f) {
        resetReasons = resetReasons | TemporalResetReason::ResourceExtent;
    }
    state.settings = settings;
    state.invalidateTemporalHistory(resetReasons);
}

void ModelSceneDeferredRenderer::setRtgiValidationCaptureRequested(const bool requested) {
    m_impl->captureRtgiValidationOutputs = requested;
}

RenderSettings ModelSceneDeferredRenderer::defaultSettings() {
    return modelSceneSettings();
}

bool ModelSceneDeferredRenderer::validateSettings(const RenderSettings& settings, std::string& error) {
    error.clear();
    if (settings.pipelineMode != PipelineMode::Deferred) {
        error = "model scenes require the deferred rendering pipeline";
        return false;
    }
    if (settings.occlusion.hiZEnabled) {
        error = "model scenes do not provide terrain Hi-Z occlusion resources";
        return false;
    }
    if (settings.transparent.waterEffectsEnabled || settings.transparent.compositeEnabled) {
        error = "model scenes do not provide gameplay water resources";
        return false;
    }
    if (settings.weather.particlesEnabled || settings.weather.rainLinesEnabled) {
        error = "model scenes do not provide gameplay weather renderers";
        return false;
    }
    if (settings.shadow.gpuCascadeCullEnabled) {
        error = "model scenes do not provide terrain GPU shadow culling resources";
        return false;
    }
    if (settings.renderGraph.multithreadedRecordEnabled) {
        error = "model scene geometry recording must remain on the device thread";
        return false;
    }
    if (settings.fog.autoDistanceByRenderDistance) {
        error = "model scenes do not have a gameplay render distance";
        return false;
    }
    if (settings.upscale.fsr1Enabled && settings.upscale.type != TemporalUpscalerType::Native) {
        error = "FSR 1 and temporal upscaling cannot be enabled together";
        return false;
    }
    return true;
}

const RenderSettings& ModelSceneDeferredRenderer::settings() const {
    if (!m_impl->initialized) {
        std::abort();
    }
    return m_impl->settings;
}

bool ModelSceneDeferredRenderer::isFsr1Supported() const {
    return m_impl->initialized && Fsr1Pass::isSupported(*m_impl->rhiDevice);
}

bool ModelSceneDeferredRenderer::isFsr31Supported() const {
#if defined(MECRAFT_ENABLE_FSR31)
    return m_impl->initialized && m_impl->rhiDevice->backend() == RhiBackend::Vulkan;
#else
    return false;
#endif
}

uint64_t ModelSceneDeferredRenderer::viewportTextureId() const {
    return m_impl->textureId;
}

uint32_t ModelSceneDeferredRenderer::viewportWidth() const {
    return m_impl->width;
}

uint32_t ModelSceneDeferredRenderer::viewportHeight() const {
    return m_impl->height;
}

RhiTextureHandle ModelSceneDeferredRenderer::captureTextureHandle() const {
    return m_impl->viewportUsesFsr1 ? m_impl->fsr1.outputTextureHandle() : m_impl->postProcess.compositeTextureHandle();
}

RhiTextureFormat ModelSceneDeferredRenderer::captureTextureFormat() const {
    return m_impl->viewportUsesFsr1 ? m_impl->rhiDevice->swapchainColorFormat() : RhiTextureFormat::Rgba8Unorm;
}

RhiTextureHandle ModelSceneDeferredRenderer::rtgiRawDiffuseTextureHandle() const {
    return m_impl->lastFrameOutput.hasRtgiRawDiffuse ? m_impl->lastFrameOutput.rtgiRawDiffuse : RhiTextureHandle{};
}

RhiTextureHandle ModelSceneDeferredRenderer::nrdDiffuseTextureHandle() const {
    return m_impl->lastFrameOutput.hasNrdDiffuse ? m_impl->lastFrameOutput.nrdDiffuse : RhiTextureHandle{};
}

RhiTextureHandle ModelSceneDeferredRenderer::rtgiLeakageNormalTextureHandle() const {
    return m_impl->lastFrameOutput.hasRtgiLeakageGuides ? m_impl->lastFrameOutput.rtgiLeakageNormal
                                                        : RhiTextureHandle{};
}

RhiTextureHandle ModelSceneDeferredRenderer::rtgiLeakageViewZTextureHandle() const {
    return m_impl->lastFrameOutput.hasRtgiLeakageGuides ? m_impl->lastFrameOutput.rtgiLeakageViewZ : RhiTextureHandle{};
}

float ModelSceneDeferredRenderer::nrdDiffuseToPreExposedScale() const {
    return m_impl->lastFrameOutput.nrdDiffuseToPreExposedScale;
}

const GpuFrameStats* ModelSceneDeferredRenderer::gpuFrameStats() const {
    return m_impl->initialized ? &m_impl->debugService.getGpuFrameStats() : nullptr;
}

RenderGraphFrameStats ModelSceneDeferredRenderer::renderGraphFrameStats() const {
    if (!m_impl->initialized) {
        return {};
    }
    RenderGraphFrameStats stats = m_impl->pipeline.renderGraphFrameStats();
    stats.completeGpuFrame = m_impl->debugService.getGpuFrameSpanStats();
    return stats;
}

ReflectionProbeCaptureFrameStats ModelSceneDeferredRenderer::reflectionProbeCaptureStats() const {
    if (!m_impl->initialized) {
        return {};
    }
    const ReflectionProbeCapturePass* capturePass = m_impl->pipeline.reflectionProbeCapturePass();
    return capturePass != nullptr ? capturePass->frameStats() : ReflectionProbeCaptureFrameStats{};
}

bool ModelSceneDeferredRenderer::isAccelerationStructureReady() const {
    if (!m_impl->initialized || m_impl->rhiDevice == nullptr || m_impl->rhiDevice->backend() != RhiBackend::Vulkan) {
        return true;
    }
    return m_impl->sceneTlasCache.isSettled();
}

void ModelSceneDeferredRenderer::discardValidationTemporalFrame() {
    if (!m_impl->initialized) {
        std::abort();
    }
    m_impl->invalidateTemporalHistory(temporalResetReasonBit(TemporalResetReason::FrameDiscontinuity));
}

renderer::core::GlobalBindlessSet* ModelSceneDeferredRenderer::globalBindlessSet() {
    return m_impl->globalBindlessSet.initialized() ? &m_impl->globalBindlessSet : nullptr;
}

const std::string& ModelSceneDeferredRenderer::lastError() const {
    return m_impl->error;
}
