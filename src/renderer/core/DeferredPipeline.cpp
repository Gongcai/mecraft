#include "DeferredPipeline.h"
#include "RenderScene.h"
#include "GlobalBindlessSet.h"
#include "FrameOutput.h"
#include "IDeferredGeometryProvider.h"
#include "../debug/RenderDebugService.h"
#include "../../resource/GameResources.h"
#include "../shadow/ShadowRenderer.h"
#include "../targets/DeferredRenderTargets.h"
#include "../rhi/RhiCommandList.h"
#include "../rhi/RhiDevice.h"
#include "../rhi/RhiResources.h"
#include "../rhi/SceneTlasCache.h"
#include "../renderers/GameplaySkyRenderer.h"
#include "../renderers/StaticMeshRenderer.h"
#include "../renderers/BlockEntityRenderer.h"
#include "../renderers/DropRenderer.h"
#include "../renderers/FallingBlockRenderer.h"
#include "../renderers/HumanoidRenderer.h"
#include "../renderers/FirstPersonHeldItemRenderer.h"
#include "../mesh/TerrainRhiPipelineSet.h"
#include "../mesh/TerrainRenderer.h"
#include "../mesh/WorldRenderBuffer.h"
#include "../mesh/TerrainRenderCache.h"
#include "../contracts/VoxelReflectionProbeSourceContract.h"
#include "../contracts/GameplayRenderSnapshot.h"
#include "../../world/World.h"
#include "../../world/chunk/Chunk.h"
#include "../../particle/ParticleSystem.h"
#include "../../Diagnostics.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>

#include <glm/gtc/matrix_transform.hpp>

namespace {
[[nodiscard]] bool validRtgiSettings(const RtgiSettings& settings) {
    const bool traversalValid = settings.cutoutTraversal == RtgiCutoutTraversalMode::CandidateLoop ||
                                settings.cutoutTraversal == RtgiCutoutTraversalMode::OpacityMicromap;
    return traversalValid && std::isfinite(settings.intensity) && settings.intensity >= 0.0f &&
           std::isfinite(settings.maxRayDistance) && settings.maxRayDistance > 0.0f &&
           std::isfinite(settings.maxShadowRayDistance) && settings.maxShadowRayDistance > 0.0f &&
           std::isfinite(settings.minimumRayOriginBias) &&
           settings.minimumRayOriginBias >= renderer::contracts::kRtgiMinimumRayOriginBias &&
           settings.minimumRayOriginBias < settings.maxRayDistance &&
           settings.minimumRayOriginBias < settings.maxShadowRayDistance;
}

[[nodiscard]] bool validNrdSettings(const NrdSettings& settings) {
    const bool methodValid = settings.method == NrdDiffuseMethod::Relax || settings.method == NrdDiffuseMethod::Reblur;
    const bool checkerboardValid = !settings.checkerboardEnabled || settings.method == NrdDiffuseMethod::Reblur;
    return methodValid && checkerboardValid && std::isfinite(settings.denoisingRange) &&
           settings.denoisingRange > 0.0f &&
           std::isfinite(settings.disocclusionThreshold) && settings.disocclusionThreshold >= 0.01f &&
           settings.disocclusionThreshold <= 0.02f && std::isfinite(settings.disocclusionThresholdAlternate) &&
           settings.disocclusionThresholdAlternate >= 0.02f && settings.disocclusionThresholdAlternate <= 0.2f &&
           settings.relaxAtrousIterations >= 2 && settings.relaxAtrousIterations <= 8 &&
           std::isfinite(settings.reblurHitDistanceConstantScale) && settings.reblurHitDistanceConstantScale > 0.0f &&
           std::isfinite(settings.reblurHitDistanceViewZScale) && settings.reblurHitDistanceViewZScale > 0.0f &&
           std::isfinite(settings.reblurHitDistanceRoughnessScale) && settings.reblurHitDistanceRoughnessScale >= 1.0f;
}

#if defined(MECRAFT_ENABLE_NRD)
[[nodiscard]] renderer::nrd::NrdDiffuseMethod nrdBridgeMethod(const NrdDiffuseMethod method) {
    return method == NrdDiffuseMethod::Relax ? renderer::nrd::NrdDiffuseMethod::Relax
                                             : renderer::nrd::NrdDiffuseMethod::Reblur;
}

[[nodiscard]] glm::mat4 nrdViewToClipMatrix(const glm::mat4& projection) {
    glm::mat4 depthRemap(1.0f);
    depthRemap[2][2] = 0.5f;
    depthRemap[3][2] = 0.5f;
    return depthRemap * projection;
}

void copyNrdMatrix(const glm::mat4& source, float (&destination)[16]) {
    std::memcpy(destination, &source[0][0], sizeof(destination));
}

[[nodiscard]] glm::vec2 nrdCameraJitterPixels(const TemporalJitter& jitter) {
    // NRD's CommonSettings::cameraJitter is expressed in pixel units, not
    // normalized projection/NDC units. The projection matrix shifts geometry
    // by TemporalJitter::pixels, while NRD defines sampleUv = pixelUv + jitter,
    // so the SDK-facing sample offset has the opposite sign.
    return -jitter.pixels;
}

[[nodiscard]] uint32_t nrdAccumulationFrameCount(const float accumulationSeconds, const float deltaSeconds,
                                                 const uint32_t maximumFrameCount) {
    constexpr float kMinimumFrameSeconds = 1.0f / 240.0f;
    constexpr float kMaximumFrameSeconds = 1.0f / 15.0f;
    const float frameSeconds = std::clamp(deltaSeconds, kMinimumFrameSeconds, kMaximumFrameSeconds);
    const float framesPerSecond = 1.0f / frameSeconds;
    const uint32_t frameCount = ::nrd::GetMaxAccumulatedFrameNum(accumulationSeconds, framesPerSecond);
    return std::clamp(frameCount, 1u, maximumFrameCount);
}

[[nodiscard]] uint32_t nrdFastAccumulationFrameCount(const float deltaSeconds, const uint32_t maximumFrameCount) {
    const uint32_t desiredFrameCount = nrdAccumulationFrameCount(0.1f, deltaSeconds, maximumFrameCount);
    const uint32_t upperFrameCount = std::max(1u, maximumFrameCount - 1u);
    return std::min(upperFrameCount, std::max(4u, desiredFrameCount));
}
#endif

void setClearAttachment(RhiColorAttachment& attachment, const RhiTextureViewHandle view, const float red,
                        const float green, const float blue, const float alpha) {
    attachment.view = view;
    attachment.loadOp = RhiLoadOp::Clear;
    attachment.storeOp = RhiStoreOp::Store;
    attachment.clearColor[0] = red;
    attachment.clearColor[1] = green;
    attachment.clearColor[2] = blue;
    attachment.clearColor[3] = alpha;
}

void setClearAttachmentUint(RhiColorAttachment& attachment, const RhiTextureViewHandle view, const uint32_t red,
                            const uint32_t green) {
    attachment.view = view;
    attachment.loadOp = RhiLoadOp::Clear;
    attachment.storeOp = RhiStoreOp::Store;
    attachment.clearValueType = RhiColorClearValueType::Uint;
    attachment.clearColorUint[0] = red;
    attachment.clearColorUint[1] = green;
    attachment.clearColorUint[2] = 0u;
    attachment.clearColorUint[3] = 0u;
}

void clearColorAttachments(RhiCommandList& commandList, const char* debugName, const int width, const int height,
                           const RhiColorAttachment* attachments, const uint32_t attachmentCount) {
    RhiRenderingInfo renderingInfo;
    renderingInfo.debugName = debugName;
    renderingInfo.renderArea = {0, 0, static_cast<uint32_t>(std::max(1, width)),
                                static_cast<uint32_t>(std::max(1, height))};
    renderingInfo.colorAttachments = attachments;
    renderingInfo.colorAttachmentCount = attachmentCount;

    commandList.beginRendering(renderingInfo);
    commandList.endRendering();
}

void clearDepthAttachment(RhiCommandList& commandList, const char* debugName, const int width, const int height,
                          const RhiTextureViewHandle view, const float depth) {
    RhiDepthStencilAttachment depthAttachment;
    depthAttachment.view = view;
    depthAttachment.depthLoadOp = RhiLoadOp::Clear;
    depthAttachment.depthStoreOp = RhiStoreOp::Store;
    depthAttachment.clearDepth = depth;

    RhiRenderingInfo renderingInfo;
    renderingInfo.debugName = debugName;
    renderingInfo.renderArea = {0, 0, static_cast<uint32_t>(std::max(1, width)),
                                static_cast<uint32_t>(std::max(1, height))};
    renderingInfo.depthStencilAttachment = &depthAttachment;

    commandList.beginRendering(renderingInfo);
    commandList.endRendering();
}

RhiTextureViewHandle createTexture2DView(RhiDevice& rhiDevice, const RhiTextureHandle texture,
                                         const RhiTextureFormat format) {
    if (!texture.isValid()) {
        return {};
    }

    RhiTextureViewDesc desc;
    desc.texture = texture;
    desc.viewType = RhiTextureViewType::Texture2D;
    desc.format = format;
    desc.baseMip = 0;
    desc.mipCount = 1;
    desc.baseLayer = 0;
    desc.layerCount = 1;
    return rhiDevice.createTextureView(desc);
}

void destroyTextureViews(RhiDevice& rhiDevice, RhiTextureViewHandle* views, const int viewCount) {
    for (int i = 0; i < viewCount; ++i) {
        if (views[i].isValid()) {
            rhiDevice.destroyTextureView(views[i]);
            views[i] = {};
        }
    }
}

bool clearRebuiltHistoryTargets(RhiDevice& rhiDevice, RhiCommandListPool& commandListPool,
                                DeferredRenderTargets& targets) {
    RhiTextureViewHandle views[10];
    int viewCount = 0;

    const auto createView = [&](const RhiTextureHandle texture, const RhiTextureFormat format) {
        RhiTextureViewHandle view = createTexture2DView(rhiDevice, texture, format);
        if (view.isValid()) {
            views[viewCount] = view;
            ++viewCount;
        }
        return view;
    };

    const bool ssgiEnabled = targets.isSsgiEnabled();
    const RhiTextureViewHandle ssaoHistoryView =
        createView(targets.ssaoHistoryTextureHandle(), RhiTextureFormat::R8Unorm);
    const RhiTextureViewHandle ssaoHistoryPrevView =
        createView(targets.ssaoHistoryTexturePrevHandle(), RhiTextureFormat::R8Unorm);
    RhiTextureViewHandle ssgiHistoryView;
    RhiTextureViewHandle ssgiMomentsHistoryView;
    RhiTextureViewHandle ssgiHistoryPrevView;
    RhiTextureViewHandle ssgiMomentsHistoryPrevView;
    if (ssgiEnabled) {
        ssgiHistoryView = createView(targets.ssgiHistoryTextureHandle(), RhiTextureFormat::Rgba16Float);
        ssgiMomentsHistoryView = createView(targets.ssgiMomentsHistoryTextureHandle(), RhiTextureFormat::Rgba16Float);
        ssgiHistoryPrevView = createView(targets.ssgiHistoryTexturePrevHandle(), RhiTextureFormat::Rgba16Float);
        ssgiMomentsHistoryPrevView =
            createView(targets.ssgiMomentsHistoryTexturePrevHandle(), RhiTextureFormat::Rgba16Float);
    }
    const RhiTextureViewHandle historyDepthView =
        createView(targets.historyDepthTextureHandle(), RhiTextureFormat::Depth32Float);
    const RhiTextureViewHandle historyDepthPrevView =
        createView(targets.historyDepthTexturePrevHandle(), RhiTextureFormat::Depth32Float);
    const RhiTextureViewHandle taaHistoryDepthView =
        createView(targets.taaHistoryDepthTextureHandle(), RhiTextureFormat::Depth32Float);
    const RhiTextureViewHandle taaHistoryDepthPrevView =
        createView(targets.taaHistoryDepthTexturePrevHandle(), RhiTextureFormat::Depth32Float);

    if (!ssaoHistoryView.isValid() || !ssaoHistoryPrevView.isValid() || !historyDepthView.isValid() ||
        !historyDepthPrevView.isValid() || !taaHistoryDepthView.isValid() || !taaHistoryDepthPrevView.isValid() ||
        (ssgiEnabled &&
         (!ssgiHistoryView.isValid() || !ssgiMomentsHistoryView.isValid() || !ssgiHistoryPrevView.isValid() ||
          !ssgiMomentsHistoryPrevView.isValid()))) {
        destroyTextureViews(rhiDevice, views, viewCount);
        return false;
    }

    RhiCommandList* commandListStorage = commandListPool.acquire(RhiCommandListType::Graphics);
    if (commandListStorage == nullptr ||
        !commandListStorage->begin({"DeferredPipeline.Commands", RhiCommandListType::Graphics})) {
        std::abort();
    }
    RhiCommandList& commandList = *commandListStorage;
    targets.transitionTexture(commandList, targets.ssaoHistoryTextureHandle(), RhiResourceState::RenderTarget);
    targets.transitionTexture(commandList, targets.ssaoHistoryTexturePrevHandle(), RhiResourceState::RenderTarget);
    if (ssgiEnabled) {
        targets.transitionTexture(commandList, targets.ssgiHistoryTextureHandle(), RhiResourceState::RenderTarget);
        targets.transitionTexture(commandList, targets.ssgiMomentsHistoryTextureHandle(), RhiResourceState::RenderTarget);
        targets.transitionTexture(commandList, targets.ssgiHistoryTexturePrevHandle(), RhiResourceState::RenderTarget);
        targets.transitionTexture(commandList, targets.ssgiMomentsHistoryTexturePrevHandle(),
                                  RhiResourceState::RenderTarget);
    }
    targets.transitionTexture(commandList, targets.historyDepthTextureHandle(), RhiResourceState::DepthWrite);
    targets.transitionTexture(commandList, targets.historyDepthTexturePrevHandle(), RhiResourceState::DepthWrite);
    targets.transitionTexture(commandList, targets.taaHistoryDepthTextureHandle(), RhiResourceState::DepthWrite);
    targets.transitionTexture(commandList, targets.taaHistoryDepthTexturePrevHandle(), RhiResourceState::DepthWrite);

    RhiColorAttachment ssaoAttachments[2];
    setClearAttachment(ssaoAttachments[0], ssaoHistoryView, 1.0f, 1.0f, 1.0f, 1.0f);
    setClearAttachment(ssaoAttachments[1], ssaoHistoryPrevView, 1.0f, 1.0f, 1.0f, 1.0f);
    clearColorAttachments(commandList, "DeferredHistorySsaoInit", targets.width(), targets.height(), ssaoAttachments,
                          2u);

    if (ssgiEnabled) {
        RhiColorAttachment ssgiAttachments[4];
        setClearAttachment(ssgiAttachments[0], ssgiHistoryView, 0.0f, 0.0f, 0.0f, 0.0f);
        setClearAttachment(ssgiAttachments[1], ssgiMomentsHistoryView, 0.0f, 0.0f, 0.0f, 0.0f);
        setClearAttachment(ssgiAttachments[2], ssgiHistoryPrevView, 0.0f, 0.0f, 0.0f, 0.0f);
        setClearAttachment(ssgiAttachments[3], ssgiMomentsHistoryPrevView, 0.0f, 0.0f, 0.0f, 0.0f);
        clearColorAttachments(commandList, "DeferredHistorySsgiInit", targets.width(), targets.height(),
                              ssgiAttachments, 4u);
    }

    clearDepthAttachment(commandList, "DeferredHistoryDepthInit", targets.width(), targets.height(), historyDepthView,
                         1.0f);
    clearDepthAttachment(commandList, "DeferredHistoryDepthPrevInit", targets.width(), targets.height(),
                         historyDepthPrevView, 1.0f);
    clearDepthAttachment(commandList, "DeferredTaaHistoryDepthInit", targets.width(), targets.height(),
                         taaHistoryDepthView, 1.0f);
    clearDepthAttachment(commandList, "DeferredTaaHistoryDepthPrevInit", targets.width(), targets.height(),
                         taaHistoryDepthPrevView, 1.0f);

    targets.transitionTexture(commandList, targets.ssaoHistoryTextureHandle(), RhiResourceState::ShaderRead);
    targets.transitionTexture(commandList, targets.ssaoHistoryTexturePrevHandle(), RhiResourceState::ShaderRead);
    if (ssgiEnabled) {
        targets.transitionTexture(commandList, targets.ssgiHistoryTextureHandle(), RhiResourceState::ShaderRead);
        targets.transitionTexture(commandList, targets.ssgiMomentsHistoryTextureHandle(), RhiResourceState::ShaderRead);
        targets.transitionTexture(commandList, targets.ssgiHistoryTexturePrevHandle(), RhiResourceState::ShaderRead);
        targets.transitionTexture(commandList, targets.ssgiMomentsHistoryTexturePrevHandle(),
                                  RhiResourceState::ShaderRead);
    }
    targets.transitionTexture(commandList, targets.historyDepthTextureHandle(), RhiResourceState::DepthRead);
    targets.transitionTexture(commandList, targets.historyDepthTexturePrevHandle(), RhiResourceState::DepthRead);
    targets.transitionTexture(commandList, targets.taaHistoryDepthTextureHandle(), RhiResourceState::DepthRead);
    targets.transitionTexture(commandList, targets.taaHistoryDepthTexturePrevHandle(), RhiResourceState::DepthRead);
    // The Hi-Z pyramid is rebuilt from scratch every frame, so no clear is
    // needed; it only has to leave the Undefined layout and register its
    // stable state so the render graph's planned barriers line up.
    targets.initializeTextureState(commandList, targets.hiZTextureHandle(), RhiResourceState::ShaderRead);

    if (!commandList.end()) {
        std::abort();
    }
    {
        RhiCommandList* submittedCommandLists[] = {&commandList};
        if (!rhiDevice.submit({"DeferredPipeline.Submit", submittedCommandLists, 1u})) {
            std::abort();
        }
    }
    destroyTextureViews(rhiDevice, views, viewCount);
    return true;
}
} // namespace

bool DeferredPipeline::setSceneLights(std::vector<renderer::contracts::SceneLight> lights) {
    m_sceneLights = std::move(lights);
    return true;
}

bool DeferredPipeline::configureVoxelReflectionProbe(const FrameContext& ctx) {
    using namespace renderer::contracts;

    if (ctx.worldView == nullptr || m_reflectionProbeCapturePass == nullptr) {
        return false;
    }
    if (!m_voxelReflectionProbeId.isValid()) {
        const std::optional<StableReflectionProbeId> allocated = allocateStableSceneId<StableReflectionProbeIdTag>();
        if (!allocated.has_value()) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] voxel reflection-probe ID range is exhausted\n");
            return false;
        }
        m_voxelReflectionProbeId = *allocated;
    }

    constexpr float kCellSizeMeters = kReflectionProbeGridCellSizeMeters;
    const glm::ivec3 cameraCell = glm::ivec3(glm::floor(ctx.camera.position / kCellSizeMeters));
    const uint64_t activeChunkRevision = ctx.worldView->getActiveChunkRevision();
    const uint64_t blockContentRevision = ctx.worldView->getBlockContentRevision();
    const bool sourceChanged =
        !m_voxelReflectionProbeCellInitialized || m_voxelReflectionProbeWorldView != ctx.worldView ||
        cameraCell != m_voxelReflectionProbeCell || activeChunkRevision != m_voxelReflectionProbeActiveChunkRevision ||
        blockContentRevision != m_voxelReflectionProbeBlockContentRevision;
    if (sourceChanged) {
        if (m_voxelReflectionProbeCaptureRevision == std::numeric_limits<uint32_t>::max()) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] voxel reflection-probe revision is exhausted\n");
            return false;
        }
        ++m_voxelReflectionProbeCaptureRevision;
    }

    const glm::vec3 cellMin = glm::vec3(cameraCell) * kCellSizeMeters;
    const glm::vec3 cellMax = cellMin + glm::vec3(kCellSizeMeters);
    VoxelReflectionProbeSourceBuildInput input;
    input.firstProbeId = m_voxelReflectionProbeId;
    input.boundsMinWorldMeters = cellMin;
    input.boundsMaxWorldMeters = cellMax;
    input.cellSizeMeters = kCellSizeMeters;
    input.boundsPaddingMeters = 0.0f;
    input.requestedRevision = m_voxelReflectionProbeCaptureRevision;
    VoxelReflectionProbeSourceBuildResult built = buildVoxelReflectionProbeSources(input);
    if (!built.succeeded() || built.sources.size() != 1u) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] voxel reflection-probe source build failed: "
                                     << voxelReflectionProbeSourceBuildErrorStableId(built.error) << '\n');
        return false;
    }

    glm::vec3 captureMin = cellMin;
    glm::vec3 captureMax = cellMax;
    for (const auto& entry : ctx.worldView->getActiveChunks()) {
        if (entry.second == nullptr) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] active voxel chunk entry is null\n");
            return false;
        }
        const glm::vec3 chunkMin = glm::vec3(entry.second->getWorldOffset());
        const glm::vec3 chunkMax =
            chunkMin + glm::vec3(static_cast<float>(Chunk::SIZE_X), static_cast<float>(Chunk::SIZE_Y),
                                 static_cast<float>(Chunk::SIZE_Z));
        captureMin = glm::min(captureMin, chunkMin);
        captureMax = glm::max(captureMax, chunkMax);
    }
    built.sources.front().boxProjectionMinWorldMeters = captureMin;
    built.sources.front().boxProjectionMaxWorldMeters = captureMax;

    const VoxelReflectionProbeSource& voxelSource = built.sources.front();
    ReflectionProbeCaptureSource source;
    source.probeId = voxelSource.probeId;
    source.positionWorldMeters = voxelSource.positionWorldMeters;
    source.exposureScale = voxelSource.exposureScale;
    source.influenceMinWorldMeters = voxelSource.influenceMinWorldMeters;
    source.influenceMaxWorldMeters = voxelSource.influenceMaxWorldMeters;
    source.blendDistanceMeters = voxelSource.blendDistanceMeters;
    source.boxProjectionMinWorldMeters = voxelSource.boxProjectionMinWorldMeters;
    source.boxProjectionMaxWorldMeters = voxelSource.boxProjectionMaxWorldMeters;
    source.requestedRevision = voxelSource.requestedRevision;
    m_reflectionProbeCapturePass->setCaptureRenderer(this);
    m_reflectionProbeCapturePass->setSources({source});

    if (sourceChanged) {
        m_voxelReflectionProbeCell = cameraCell;
        m_voxelReflectionProbeWorldView = ctx.worldView;
        m_voxelReflectionProbeActiveChunkRevision = activeChunkRevision;
        m_voxelReflectionProbeBlockContentRevision = blockContentRevision;
        m_voxelReflectionProbeCellInitialized = true;
    }
    return true;
}

bool DeferredPipeline::recordReflectionProbeRadianceOpaque(RhiCommandList& commandList, const FrameContext& context,
                                                           const ReflectionProbeCaptureWork& work) {
    if (m_shared == nullptr || m_shared->terrain == nullptr || m_shared->worldRenderBuffer == nullptr ||
        m_shared->terrainRhiPipelines == nullptr || m_resources == nullptr || context.worldView == nullptr ||
        !work.targetView.isValid() || !work.depthTargetView.isValid() || !work.opaqueColorView.isValid() ||
        !work.opaqueDepthView.isValid() || work.face >= renderer::contracts::kReflectionProbeCubeFaceCount) {
        return false;
    }

    TerrainFrameData frame;
    frame.view = work.view;
    frame.viewProj = work.viewProjection;
    frame.cameraPos = work.positionWorldMeters;
    frame.animationTime = context.animationTime;
    frame.shaderTime = context.shaderTime;
    frame.surfaceWetness = context.weather.surfaceWetness;
    frame.preExposure = context.preExposure;
    frame.fog.enabled = false;
    frame.skyLighting.sunDirection = context.skyColors.sunDirection;
    frame.skyLighting.moonDirection = context.skyColors.moonDirection;
    frame.skyLighting.sunLightColor = context.skyColors.sunLightColor;
    frame.skyLighting.moonLightColor = context.skyColors.moonLightColor;
    frame.skyLighting.skyAmbientColor = context.skyColors.skyAmbientColor;
    frame.skyLighting.skyIntensity = context.skyIntensity;
    frame.skyLighting.moonVisibility = context.skyColors.moonVisibility;

    TerrainRenderSettings terrainSettings;
    terrainSettings.rainWetSurfacesEnabled = m_currentSettings.weather.wetSurfacesEnabled;
    terrainSettings.rainSurfaceRipplesEnabled = m_currentSettings.weather.surfaceRipplesEnabled;
    terrainSettings.blockMaterialMapsEnabled = m_currentSettings.blockMaterialMaps.enabled;
    terrainSettings.blockNormalMapsEnabled = m_currentSettings.blockMaterialMaps.normalMapsEnabled;
    terrainSettings.blockSpecularMapsEnabled = m_currentSettings.blockMaterialMaps.specularMapsEnabled;
    terrainSettings.blockParallaxMapsEnabled = m_currentSettings.blockMaterialMaps.parallaxMapsEnabled;
    terrainSettings.blockParallaxDepth = m_currentSettings.blockMaterialMaps.parallaxDepth;

    std::vector<renderer::contracts::SceneLight> probeLights = m_sceneLights;
    const glm::vec3 cameraToProbeOffset = context.camera.position - work.positionWorldMeters;
    for (renderer::contracts::SceneLight& sceneLight : probeLights) {
        if (sceneLight.light.classificationAndIdentity.x !=
            static_cast<uint32_t>(renderer::contracts::GpuLightType::Directional)) {
            sceneLight.light.positionAndRange.x += cameraToProbeOffset.x;
            sceneLight.light.positionAndRange.y += cameraToProbeOffset.y;
            sceneLight.light.positionAndRange.z += cameraToProbeOffset.z;
        }
    }

    TerrainRenderer& terrain = *m_shared->terrain;
    WorldRenderBuffer& worldBuffer = *m_shared->worldRenderBuffer;
    worldBuffer.resetDrawCommands();
    terrain.clearTransparentBatches();
    terrain.setCameraPos(work.positionWorldMeters);
    terrain.updateFrustum(work.viewProjection);
    terrain.renderOpaqueChunksAndCollectPasses(*context.worldView, true);
    terrain.syncTransparentBatches();
    std::vector<DrawBatchEntry> transparentBatch = terrain.transparentBatches();
    std::sort(transparentBatch.begin(), transparentBatch.end(),
              [](const DrawBatchEntry& lhs, const DrawBatchEntry& rhs) { return lhs.distanceSq > rhs.distanceSq; });
    for (const DrawBatchEntry& entry : transparentBatch) {
        worldBuffer.addTransparent(entry.range);
    }
    if (!m_shared->terrainRhiPipelines->prepareReflectionProbeCapture(commandList, *m_resources, frame, terrainSettings,
                                                                      probeLights, work.opaqueColorView,
                                                                      work.opaqueDepthView) ||
        !worldBuffer.prepareRhiOpaqueAndCutout(commandList,
                                               m_shared->terrainRhiPipelines->reflectionProbeCaptureMetadataLayout()) ||
        !worldBuffer.prepareRhiTransparent(commandList,
                                           m_shared->terrainRhiPipelines->reflectionProbeCaptureMetadataLayout())) {
        return false;
    }
    if (m_shared->staticMeshRenderer != nullptr &&
        (!m_shared->staticMeshRenderer->ensureReflectionProbeCaptureLightCapacity(
             static_cast<uint32_t>(probeLights.size())) ||
         !m_shared->staticMeshRenderer->prepareReflectionProbeCapture(
             commandList, work.viewProjection, work.positionWorldMeters, context, probeLights))) {
        return false;
    }
    if (m_shared->blockEntityRenderer != nullptr && (!m_shared->blockEntityRenderer->prepareFrame(*context.worldView) ||
                                                     !m_shared->blockEntityRenderer->prepareForward(commandList))) {
        return false;
    }
    if (m_shared->dropRenderer != nullptr && m_gameplaySnapshot != nullptr &&
        !m_shared->dropRenderer->prepareFrame(*m_gameplaySnapshot)) {
        return false;
    }
    if (m_shared->fallingBlockRenderer != nullptr && m_gameplaySnapshot != nullptr &&
        !m_shared->fallingBlockRenderer->prepareFrame(*m_gameplaySnapshot)) {
        return false;
    }
    if (m_shared->humanoidRenderer != nullptr && m_gameplaySnapshot != nullptr &&
        !m_shared->humanoidRenderer->prepareFrame(*m_gameplaySnapshot, HumanoidRenderer::kRenderMobsOnly)) {
        return false;
    }

    RhiColorAttachment colorAttachment;
    colorAttachment.view = work.targetView;
    colorAttachment.loadOp = RhiLoadOp::Clear;
    colorAttachment.storeOp = RhiStoreOp::Store;
    const glm::vec3 skyRadiance = context.skyColors.horizon * context.skyIntensity;
    colorAttachment.clearColor[0] = skyRadiance.r;
    colorAttachment.clearColor[1] = skyRadiance.g;
    colorAttachment.clearColor[2] = skyRadiance.b;
    colorAttachment.clearColor[3] = 1.0f;
    RhiDepthStencilAttachment depthAttachment;
    depthAttachment.view = work.depthTargetView;
    depthAttachment.depthLoadOp = RhiLoadOp::Clear;
    depthAttachment.depthStoreOp = RhiStoreOp::Store;
    depthAttachment.clearDepth = 1.0f;
    RhiRenderingInfo renderingInfo;
    renderingInfo.debugName = "VoxelTerrain.ReflectionProbeCapture.Opaque";
    renderingInfo.renderArea = {0, 0, renderer::contracts::kReflectionProbeCubeExtent,
                                renderer::contracts::kReflectionProbeCubeExtent};
    renderingInfo.colorAttachments = &colorAttachment;
    renderingInfo.colorAttachmentCount = 1u;
    renderingInfo.depthStencilAttachment = &depthAttachment;
    commandList.beginRendering(renderingInfo);
    commandList.setViewport({0.0f, 0.0f, static_cast<float>(renderer::contracts::kReflectionProbeCubeExtent),
                             static_cast<float>(renderer::contracts::kReflectionProbeCubeExtent), 0.0f, 1.0f});
    commandList.setScissor(renderingInfo.renderArea);
    worldBuffer.recordRhiOpaque(commandList, m_shared->terrainRhiPipelines->reflectionProbeCaptureOpaquePipeline(),
                                m_shared->terrainRhiPipelines->reflectionProbeCaptureMaterialBindGroup(),
                                m_shared->terrainRhiPipelines->reflectionProbeCaptureFrameBindGroup());
    worldBuffer.recordRhiCutout(commandList, m_shared->terrainRhiPipelines->reflectionProbeCaptureCutoutPipeline(),
                                m_shared->terrainRhiPipelines->reflectionProbeCaptureMaterialBindGroup(),
                                m_shared->terrainRhiPipelines->reflectionProbeCaptureFrameBindGroup());
    if (m_shared->staticMeshRenderer != nullptr) {
        m_shared->staticMeshRenderer->renderReflectionProbeCaptureOpaque(commandList);
    }
    if (m_shared->blockEntityRenderer != nullptr) {
        m_shared->blockEntityRenderer->renderForward(commandList, work.viewProjection, context.skyIntensity);
    }
    if (m_shared->dropRenderer != nullptr && m_gameplaySnapshot != nullptr) {
        m_shared->dropRenderer->renderForward(commandList, work.viewProjection, context.skyIntensity,
                                              context.animationTime);
    }
    if (m_shared->fallingBlockRenderer != nullptr && m_gameplaySnapshot != nullptr) {
        m_shared->fallingBlockRenderer->renderForward(commandList, work.viewProjection, context.skyIntensity,
                                                      context.animationTime);
    }
    if (m_shared->humanoidRenderer != nullptr && m_gameplaySnapshot != nullptr) {
        m_shared->humanoidRenderer->renderPreparedForward(commandList, work.viewProjection, context.skyIntensity);
    }
    commandList.endRendering();
    return true;
}

bool DeferredPipeline::recordReflectionProbeRadianceTransparent(RhiCommandList& commandList, const FrameContext&,
                                                                const ReflectionProbeCaptureWork& work) {
    if (m_shared == nullptr || m_shared->worldRenderBuffer == nullptr || m_shared->terrainRhiPipelines == nullptr ||
        !work.targetView.isValid() || !work.depthTargetView.isValid() || !work.opaqueColorView.isValid() ||
        !work.opaqueDepthView.isValid() || work.face >= renderer::contracts::kReflectionProbeCubeFaceCount) {
        return false;
    }

    std::vector<StaticMeshRenderer::TransparentDraw> staticMeshDraws;
    if (m_shared->staticMeshRenderer != nullptr) {
        m_shared->staticMeshRenderer->appendPreparedTransparentDraws(work.positionWorldMeters, staticMeshDraws);
        std::sort(staticMeshDraws.begin(), staticMeshDraws.end(),
                  [](const StaticMeshRenderer::TransparentDraw& lhs, const StaticMeshRenderer::TransparentDraw& rhs) {
                      return lhs.distanceSquared > rhs.distanceSquared;
                  });
    }

    RhiColorAttachment colorAttachment;
    colorAttachment.view = work.targetView;
    colorAttachment.loadOp = RhiLoadOp::Load;
    colorAttachment.storeOp = RhiStoreOp::Store;
    RhiDepthStencilAttachment depthAttachment;
    depthAttachment.view = work.depthTargetView;
    depthAttachment.depthLoadOp = RhiLoadOp::Load;
    depthAttachment.depthStoreOp = RhiStoreOp::Store;
    RhiRenderingInfo renderingInfo;
    renderingInfo.debugName = "VoxelTerrain.ReflectionProbeCapture.Transparent";
    renderingInfo.renderArea = {0, 0, renderer::contracts::kReflectionProbeCubeExtent,
                                renderer::contracts::kReflectionProbeCubeExtent};
    renderingInfo.colorAttachments = &colorAttachment;
    renderingInfo.colorAttachmentCount = 1u;
    renderingInfo.depthStencilAttachment = &depthAttachment;
    commandList.beginRendering(renderingInfo);
    commandList.setViewport({0.0f, 0.0f, static_cast<float>(renderer::contracts::kReflectionProbeCubeExtent),
                             static_cast<float>(renderer::contracts::kReflectionProbeCubeExtent), 0.0f, 1.0f});
    commandList.setScissor(renderingInfo.renderArea);
    m_shared->worldRenderBuffer->recordRhiTransparent(
        commandList, m_shared->terrainRhiPipelines->reflectionProbeCaptureTransparentPipeline(),
        m_shared->terrainRhiPipelines->reflectionProbeCaptureMaterialBindGroup(),
        m_shared->terrainRhiPipelines->reflectionProbeCaptureFrameBindGroup());
    if (m_shared->staticMeshRenderer != nullptr) {
        for (const StaticMeshRenderer::TransparentDraw& draw : staticMeshDraws) {
            m_shared->staticMeshRenderer->renderReflectionProbeCaptureTransparent(commandList, draw);
        }
    }
    commandList.endRendering();
    return true;
}

void DeferredPipeline::initializePasses(GameResources& resources, shadow::ShadowRenderer* shadowRenderer) {
    m_resources = &resources;
    m_shadowRenderer = shadowRenderer;

    m_skyCapturePass = std::make_unique<SkyCapturePass>();
    m_skyIblPass = std::make_unique<SkyIblPass>();
    m_gbufferPass = std::make_unique<GBufferPass>();
    m_shadowPass = std::make_unique<ShadowPass>();
    m_waterCompositePass = std::make_unique<WaterCompositePass>();
    m_velocityPass = std::make_unique<VelocityPass>();
    m_hiZPass = std::make_unique<HiZPass>();
    m_ssaoPass = std::make_unique<SsaoPass>();
    m_ssgiPass = std::make_unique<SsgiPass>();
    m_rtgiTracePass = std::make_unique<RtgiTracePass>();
    m_nrdGuidePrepPass = std::make_unique<NrdGuidePrepPass>();
    m_rtgiSignalPackPass = std::make_unique<RtgiSignalPackPass>();
#if defined(MECRAFT_ENABLE_NRD)
    m_nrdBridge = std::make_unique<renderer::nrd::NrdRenderGraphBridge>();
    m_nrdClearHistory = true;
#endif
    m_localShadowPass = std::make_unique<LocalShadowPass>();
    m_clusteredLightingPass = std::make_unique<ClusteredLightingPass>();
    m_lightingPass = std::make_unique<DeferredLightingPass>();
    m_reflectionProbeCapturePass = std::make_unique<ReflectionProbeCapturePass>();
    m_reflectionProbeGridPass = std::make_unique<ReflectionProbeGridPass>();
    m_reflectionPass = std::make_unique<ReflectionPass>();
    m_cloudPass = std::make_unique<CloudPass>();
    m_sceneCompositePass = std::make_unique<SceneCompositePass>();
    m_volumetricPass = std::make_unique<VolumetricPass>();
    m_taaPass = std::make_unique<TemporalResolvePass>();
    m_motionBlurPass = std::make_unique<MotionBlurPass>();
    m_dofPass = std::make_unique<DepthOfFieldPass>();
    m_debugPass = std::make_unique<DebugPass>();

    m_skyCapturePass->init(resources);
    m_gbufferPass->init(resources);
    m_shadowPass->init(resources);
    m_waterCompositePass->init(resources);
    m_velocityPass->init(resources);
    m_ssaoPass->init(resources);
    m_ssgiPass->init(resources);
    m_localShadowPass->init(resources);
    m_lightingPass->init(resources);
    m_lightingPass->setClusteredLightingPass(m_clusteredLightingPass.get());
    m_reflectionPass->setSkyIblPass(m_skyIblPass.get());
    m_reflectionPass->setReflectionProbeGridPass(m_reflectionProbeGridPass.get());
    m_reflectionPass->init(resources);
    m_cloudPass->init(resources);
    m_sceneCompositePass->init(resources);
    m_volumetricPass->init(resources);
    m_taaPass->init(resources);
    m_motionBlurPass->init(resources);
    m_dofPass->init(resources);
    m_debugPass->init(resources);

    if (shadowRenderer) {
        m_shadowPass->setShadowRenderer(shadowRenderer);
        m_lightingPass->setShadowRenderer(shadowRenderer);
        m_volumetricPass->setShadowRenderer(shadowRenderer);
        m_debugPass->setShadowRenderer(shadowRenderer);
    }

    // Passes that consume renderer-owned state receive it through execute().
}

void DeferredPipeline::init(SharedRenderResources& shared) {
    // Store shared resources pointer
    m_shared = &shared;
    m_accelerationStructureFrameSequence = 0u;
    m_sceneTlasPrepareCpuMs = 0.0;
    m_rtgiSceneTlasBootstrapCpuMs = 0.0;
    m_sceneTlasPreparedSignature = {};

    // Extract GameResources and ShadowRenderer from shared resources
    if (shared.resources) {
        m_resources = shared.resources;
        m_shadowRenderer = shared.shadowRenderer;
        initializePasses(*m_resources, m_shadowRenderer);
    }

    // Inject ShadowPass dependencies from shared resources
    if (m_shadowPass) {
        m_shadowPass->setTerrainRenderer(shared.terrain);
        m_shadowPass->setWorldRenderBuffer(shared.worldRenderBuffer);
        m_shadowPass->setBlockEntityRenderer(shared.blockEntityRenderer);
        m_shadowPass->setStaticMeshRenderer(shared.staticMeshRenderer);
        m_shadowPass->setHumanoidRenderer(shared.humanoidRenderer);
        m_shadowPass->setDropRenderer(shared.dropRenderer);
        m_shadowPass->setFallingBlockRenderer(shared.fallingBlockRenderer);
    }
    if (m_localShadowPass) {
        m_localShadowPass->setTerrainRenderer(shared.terrain);
        m_localShadowPass->setWorldRenderBuffer(shared.worldRenderBuffer);
        m_localShadowPass->setBlockEntityRenderer(shared.blockEntityRenderer);
        m_localShadowPass->setStaticMeshRenderer(shared.staticMeshRenderer);
        m_localShadowPass->setHumanoidRenderer(shared.humanoidRenderer);
        m_localShadowPass->setDropRenderer(shared.dropRenderer);
        m_localShadowPass->setFallingBlockRenderer(shared.fallingBlockRenderer);
    }
}

void DeferredPipeline::shutdown() {
    if (m_shared != nullptr && m_shared->rhiDevice != nullptr) {
        m_renderGraph.releaseTransientResources(*m_shared->rhiDevice);
        destroyRtgiValidationOutputTextures(*m_shared->rhiDevice);
    }
    if (m_debugPass)
        m_debugPass->shutdown();
#if defined(MECRAFT_ENABLE_NRD)
    if (m_nrdBridge)
        m_nrdBridge->shutdown();
#endif
    if (m_rtgiSignalPackPass)
        m_rtgiSignalPackPass->shutdown();
    if (m_nrdGuidePrepPass)
        m_nrdGuidePrepPass->shutdown();
    if (m_rtgiTracePass)
        m_rtgiTracePass->shutdown();
    if (m_dofPass)
        m_dofPass->shutdown();
    if (m_motionBlurPass)
        m_motionBlurPass->shutdown();
    if (m_taaPass)
        m_taaPass->shutdown();
    if (m_volumetricPass)
        m_volumetricPass->shutdown();
    if (m_sceneCompositePass)
        m_sceneCompositePass->shutdown();
    if (m_cloudPass)
        m_cloudPass->shutdown();
    if (m_reflectionPass)
        m_reflectionPass->shutdown();
    if (m_reflectionProbeGridPass)
        m_reflectionProbeGridPass->shutdown();
    if (m_reflectionProbeCapturePass) {
        m_reflectionProbeCapturePass->shutdown();
    }
    if (m_lightingPass)
        m_lightingPass->shutdown();
    if (m_clusteredLightingPass)
        m_clusteredLightingPass->shutdown();
    if (m_localShadowPass)
        m_localShadowPass->shutdown();
    if (m_ssgiPass)
        m_ssgiPass->shutdown();
    if (m_ssaoPass)
        m_ssaoPass->shutdown();
    if (m_velocityPass)
        m_velocityPass->shutdown();
    if (m_hiZPass)
        m_hiZPass->shutdown();
    if (m_waterCompositePass)
        m_waterCompositePass->shutdown();
    if (m_shadowPass)
        m_shadowPass->shutdown();
    if (m_gbufferPass)
        m_gbufferPass->shutdown();
    if (m_skyIblPass)
        m_skyIblPass->shutdown();
    if (m_skyCapturePass)
        m_skyCapturePass->shutdown();

    m_debugPass.reset();
#if defined(MECRAFT_ENABLE_NRD)
    m_nrdBridge.reset();
    m_nrdClearHistory = true;
#endif
    m_rtgiSignalPackPass.reset();
    m_nrdGuidePrepPass.reset();
    m_rtgiTracePass.reset();
    m_dofPass.reset();
    m_motionBlurPass.reset();
    m_taaPass.reset();
    m_volumetricPass.reset();
    m_sceneCompositePass.reset();
    m_cloudPass.reset();
    m_reflectionPass.reset();
    m_reflectionProbeGridPass.reset();
    m_reflectionProbeCapturePass.reset();
    m_reflectionProbeGridOwnedByCapture = false;
    m_lightingPass.reset();
    m_clusteredLightingPass.reset();
    m_localShadowPass.reset();
    m_ssgiPass.reset();
    m_ssaoPass.reset();
    m_velocityPass.reset();
    m_shadowPass.reset();
    m_waterCompositePass.reset();
    m_gbufferPass.reset();
    m_skyCapturePass.reset();
    m_skyIblPass.reset();
    m_resources = nullptr;
    m_shadowRenderer = nullptr;
    m_gameplaySnapshot = nullptr;
    m_shared = nullptr;
    m_rtgiTemporalSampleIndex = 0u;
    m_rtgiTraceInspectionActive = false;
    m_accelerationStructureFrameSequence = 0u;
    m_sceneTlasPrepareCpuMs = 0.0;
    m_rtgiSceneTlasBootstrapCpuMs = 0.0;
    m_sceneTlasPreparedSignature = {};
}

bool DeferredPipeline::ensureRtgiValidationOutputTextures(RhiDevice& rhiDevice, const uint32_t width,
                                                          const uint32_t height) {
    const bool matchingExtent = m_rtgiValidationOutputWidth == width && m_rtgiValidationOutputHeight == height;
    if (matchingExtent && m_rtgiRawDiffuseValidationTexture.isValid() && m_rtgiRawDiffuseValidationView.isValid() &&
        m_nrdDiffuseValidationTexture.isValid() && m_nrdDiffuseValidationView.isValid() &&
        m_rtgiLeakageNormalValidationTexture.isValid() && m_rtgiLeakageNormalValidationView.isValid() &&
        m_rtgiLeakageViewZValidationTexture.isValid() && m_rtgiLeakageViewZValidationView.isValid()) {
        return true;
    }

    destroyRtgiValidationOutputTextures(rhiDevice);

    RhiTextureDesc textureDesc;
    textureDesc.dimension = RhiTextureDimension::Texture2D;
    textureDesc.format = RhiTextureFormat::Rgba16Float;
    textureDesc.width = width;
    textureDesc.height = height;
    textureDesc.depthOrLayers = 1u;
    textureDesc.mipLevels = 1u;
    textureDesc.sampleCount = 1u;
    textureDesc.usage = rhiFlag(RhiTextureUsage::Sampled) | rhiFlag(RhiTextureUsage::Storage) |
                        rhiFlag(RhiTextureUsage::TransferSrc) | rhiFlag(RhiTextureUsage::TransferDst);
    textureDesc.memoryCategory = RhiMemoryCategory::Nrd;

    const auto createTextureAndView = [&rhiDevice, &textureDesc](const char* debugName, RhiTextureHandle& texture,
                                                                 RhiTextureViewHandle& view) {
        textureDesc.debugName = debugName;
        texture = rhiDevice.createTexture(textureDesc, nullptr);
        if (!texture.isValid()) {
            return false;
        }
        RhiTextureViewDesc viewDesc;
        viewDesc.texture = texture;
        viewDesc.viewType = RhiTextureViewType::Texture2D;
        viewDesc.format = textureDesc.format;
        view = rhiDevice.createTextureView(viewDesc);
        return view.isValid();
    };

    if (!createTextureAndView("RTGI.RawDiffuseValidationOutput", m_rtgiRawDiffuseValidationTexture,
                              m_rtgiRawDiffuseValidationView) ||
        !createTextureAndView("NRD.DiffuseValidationOutput", m_nrdDiffuseValidationTexture,
                              m_nrdDiffuseValidationView) ||
        !createTextureAndView("RTGI.LeakageNormalValidationOutput", m_rtgiLeakageNormalValidationTexture,
                              m_rtgiLeakageNormalValidationView) ||
        !createTextureAndView("RTGI.LeakageViewZValidationOutput", m_rtgiLeakageViewZValidationTexture,
                              m_rtgiLeakageViewZValidationView)) {
        destroyRtgiValidationOutputTextures(rhiDevice);
        return false;
    }

    m_rtgiValidationOutputWidth = width;
    m_rtgiValidationOutputHeight = height;
    m_rtgiRawValidationOutputInitialized = false;
    m_nrdValidationOutputsInitialized = false;
    return true;
}

void DeferredPipeline::destroyRtgiValidationOutputTextures(RhiDevice& rhiDevice) {
    if (m_rtgiRawDiffuseValidationView.isValid()) {
        rhiDevice.destroyTextureView(m_rtgiRawDiffuseValidationView);
    }
    if (m_nrdDiffuseValidationView.isValid()) {
        rhiDevice.destroyTextureView(m_nrdDiffuseValidationView);
    }
    if (m_rtgiLeakageNormalValidationView.isValid()) {
        rhiDevice.destroyTextureView(m_rtgiLeakageNormalValidationView);
    }
    if (m_rtgiLeakageViewZValidationView.isValid()) {
        rhiDevice.destroyTextureView(m_rtgiLeakageViewZValidationView);
    }
    if (m_rtgiRawDiffuseValidationTexture.isValid()) {
        rhiDevice.destroyTexture(m_rtgiRawDiffuseValidationTexture);
    }
    if (m_nrdDiffuseValidationTexture.isValid()) {
        rhiDevice.destroyTexture(m_nrdDiffuseValidationTexture);
    }
    if (m_rtgiLeakageNormalValidationTexture.isValid()) {
        rhiDevice.destroyTexture(m_rtgiLeakageNormalValidationTexture);
    }
    if (m_rtgiLeakageViewZValidationTexture.isValid()) {
        rhiDevice.destroyTexture(m_rtgiLeakageViewZValidationTexture);
    }
    m_rtgiRawDiffuseValidationTexture = {};
    m_rtgiRawDiffuseValidationView = {};
    m_nrdDiffuseValidationTexture = {};
    m_nrdDiffuseValidationView = {};
    m_rtgiLeakageNormalValidationTexture = {};
    m_rtgiLeakageNormalValidationView = {};
    m_rtgiLeakageViewZValidationTexture = {};
    m_rtgiLeakageViewZValidationView = {};
    m_rtgiValidationOutputWidth = 0u;
    m_rtgiValidationOutputHeight = 0u;
    m_rtgiRawValidationOutputInitialized = false;
    m_nrdValidationOutputsInitialized = false;
    m_rtgiLeakageGuidesCaptured = false;
}

void DeferredPipeline::invalidateHistory() {
    m_hasPreviousFrameData = false;
    m_rtgiTemporalSampleIndex = 0u;
#if defined(MECRAFT_ENABLE_NRD)
    m_nrdClearHistory = true;
#endif
    if (m_cloudPass) {
        m_cloudPass->invalidateHistory();
    }
    if (m_volumetricPass) {
        m_volumetricPass->invalidateHistory();
    }
}

FrameOutput DeferredPipeline::renderFrame(const FrameContext& ctx, const RenderSettings& settings,
                                          const renderer::contracts::GameplayRenderSnapshot* gameplaySnapshot) {
    m_gameplaySnapshot = nullptr;
    // Pre-condition checks
    if (!m_shared || !m_resources || !m_shared->deferredTargets) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] render frame aborted: shared resources are missing\n");
        return {};
    }

    auto& targets = *m_shared->deferredTargets;
    RhiDevice& rhiDevice = *m_shared->rhiDevice;
    const int windowWidth = static_cast<int>(ctx.temporalExtents.renderExtent.width);
    const int windowHeight = static_cast<int>(ctx.temporalExtents.renderExtent.height);

    // Use settings from RenderScene
#if defined(MECRAFT_ENABLE_NRD)
    if (m_currentSettings.nrd.checkerboardEnabled != settings.nrd.checkerboardEnabled) {
        // Never reuse NRD history across checkerboard/full-resolution transitions.
        m_nrdClearHistory = true;
        m_rtgiTemporalSampleIndex = 0u;
    }
#endif
    m_currentSettings = settings;

    // Per-frame state reset
    m_waterRenderedBeforeTemporal = false;
    m_waterRenderedAfterTemporal = false;
    m_rtgiRawDiffuseTexture = {};
    m_nrdDiffuseTexture = {};
    m_rtgiLeakageGuidesCaptured = false;

    // Ensure deferred targets are sized correctly. SSGI persistent targets are
    // allocated only while the SSGI pass is active.
    const bool ssgiActive = m_currentSettings.ssgi.enabled && m_currentSettings.debug.deferredLightDebugMode <= 0;
    if (!targets.ensureSize(windowWidth, windowHeight, m_currentSettings.shadow.resolution, ssgiActive)) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] deferred target resize failed for " << windowWidth << 'x'
                                     << windowHeight << '\n');
        return {};
    }

    // After resize/rebuild, invalidate temporal history
    if (targets.consumeRebuiltFlag()) {
        if (!clearRebuiltHistoryTargets(rhiDevice, *m_shared->commandListPool, targets)) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] failed to clear rebuilt history targets\n");
            return {};
        }
        m_hasPreviousFrameData = false;
        if (m_cloudPass) {
            m_cloudPass->invalidateHistory();
        }
        if (m_volumetricPass) {
            m_volumetricPass->invalidateHistory();
        }
    }

    m_deferredFrameActive = true;

    // Deferred geometry, shadows, SSAO, and lighting execute through one graph.
    m_gameplaySnapshot = gameplaySnapshot;
    const bool frameGraphSucceeded = executeFrameGraph(ctx, m_currentSettings);
    m_gameplaySnapshot = nullptr;
    if (!frameGraphSucceeded) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] frame graph execution failed\n");
        return {};
    }

    // Mark that we now have valid previous frame data for temporal effects
    m_hasPreviousFrameData = true;

    return buildFrameOutput(ctx);
}

bool DeferredPipeline::recordDeferredAuxiliaryClear(RhiCommandList& commandList, DeferredRenderTargets& targets,
                                                    const bool clearReflection, const bool clearSceneComposite,
                                                    const bool clearCloud, const bool clearSsaoFiltered,
                                                    const bool clearSsgi) {
    // Optional clears must mirror the AuxiliaryClear write declarations. The
    // transient targets are cleared only when their producers do not run, and
    // disabled SSAO is defined as fully unoccluded for lighting and debug views.
    RhiColorAttachment sceneAttachments[4];
    uint32_t sceneAttachmentCount = 0u;
    if (clearReflection) {
        setClearAttachment(sceneAttachments[sceneAttachmentCount++], targets.reflectionTextureViewHandle(), 0.0f, 0.0f,
                           0.0f, 1.0f);
    }
    if (clearSceneComposite) {
        setClearAttachment(sceneAttachments[sceneAttachmentCount++], targets.sceneCompositeTextureViewHandle(), 0.0f,
                           0.0f, 0.0f, 1.0f);
    }
    setClearAttachment(sceneAttachments[sceneAttachmentCount++], targets.sceneResolvedTextureViewHandle(), 0.0f, 0.0f,
                       0.0f, 1.0f);
    if (clearSsaoFiltered) {
        setClearAttachment(sceneAttachments[sceneAttachmentCount++], targets.ssaoFilteredTextureViewHandle(), 1.0f,
                           1.0f, 1.0f, 1.0f);
    }
    clearColorAttachments(commandList, "DeferredAuxiliarySceneClear", targets.width(), targets.height(),
                          sceneAttachments, sceneAttachmentCount);

    RhiColorAttachment halfResAttachments[2];
    uint32_t halfResAttachmentCount = 0u;
    if (clearCloud) {
        setClearAttachment(halfResAttachments[halfResAttachmentCount++], targets.cloudTextureViewHandle(), 0.0f, 0.0f,
                           0.0f, 1.0f);
    }
    if (clearSsgi) {
        setClearAttachment(halfResAttachments[halfResAttachmentCount++], targets.ssgiHalfResTextureViewHandle(), 0.0f,
                           0.0f, 0.0f, 0.0f);
    }
    if (halfResAttachmentCount > 0u) {
        clearColorAttachments(commandList, "DeferredAuxiliaryHalfResClear", targets.halfWidth(), targets.halfHeight(),
                              halfResAttachments, halfResAttachmentCount);
    }

    RhiColorAttachment fullResAttachments[8];
    uint32_t fullResAttachmentCount = 0u;
    if (clearSsgi) {
        setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.ssgiTextureViewHandle(), 0.0f, 0.0f,
                           0.0f, 0.0f);
        setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.ssgiDenoiseTextureViewHandle(0), 0.0f,
                           0.0f, 0.0f, 0.0f);
        setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.ssgiDenoiseTextureViewHandle(1), 0.0f,
                           0.0f, 0.0f, 0.0f);
        setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.ssgiTemporalTextureViewHandle(), 0.0f,
                           0.0f, 0.0f, 0.0f);
        setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.ssgiTemporalMomentsTextureViewHandle(),
                           0.0f, 0.0f, 0.0f, 0.0f);
    }
    setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.weatherMaskTextureViewHandle(), 0.0f, 0.0f,
                       0.0f, 0.0f);
    setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.reactiveMaskTextureViewHandle(), 0.0f,
                       0.0f, 0.0f, 0.0f);
    setClearAttachment(fullResAttachments[fullResAttachmentCount++], targets.transparencyMaskTextureViewHandle(), 0.0f,
                       0.0f, 0.0f, 0.0f);
    clearColorAttachments(commandList, "DeferredAuxiliarySsgiClear", targets.width(), targets.height(),
                          fullResAttachments, fullResAttachmentCount);

    return true;
}

bool DeferredPipeline::executeFrameGraph(const FrameContext& ctx, const RenderSettings& settings) {
    m_lastTemporalResetReasons = ctx.temporalResetReasons;
    const bool externalGeometry = m_shared != nullptr && m_shared->deferredGeometryProvider != nullptr;
    if (m_shared == nullptr || m_shared->rhiDevice == nullptr || m_shared->commandListPool == nullptr ||
        m_shared->deferredTargets == nullptr || m_resources == nullptr || m_skyCapturePass == nullptr ||
        m_skyIblPass == nullptr || m_reflectionProbeCapturePass == nullptr || m_reflectionProbeGridPass == nullptr ||
        m_lightingPass == nullptr || m_sceneCompositePass == nullptr || m_waterCompositePass == nullptr ||
        m_volumetricPass == nullptr || !ctx.sceneCaptureColorTexture.isValid() ||
        !ctx.sceneCaptureDepthTexture.isValid() || !ctx.sceneCaptureColorView.isValid() ||
        !ctx.sceneCaptureDepthView.isValid() || m_shared->sky == nullptr || ctx.dayNightSystem == nullptr ||
        ctx.weatherSystem == nullptr) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] frame graph preconditions are not satisfied\n");
        return false;
    }
    if (!externalGeometry && (ctx.worldView == nullptr || m_shared->worldRenderBuffer == nullptr ||
                              m_shared->terrainRhiPipelines == nullptr)) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] terrain rendering resources are missing\n");
        return false;
    }
    if (!externalGeometry && !configureVoxelReflectionProbe(ctx)) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] voxel reflection probe configuration failed\n");
        return false;
    }
    RhiDevice& rhiDevice = *m_shared->rhiDevice;
    DeferredRenderTargets& targets = *m_shared->deferredTargets;
    const bool rtgiEnabled = settings.rtgi.enabled;
    const bool nrdEnabled = rtgiEnabled && settings.nrd.enabled;
    const bool rtgiReferenceSampling = rtgiEnabled && settings.rtgi.referenceSamplingEnabled && !nrdEnabled;
    const bool captureRtgiValidation = rtgiEnabled && ctx.captureRtgiValidationOutputs;
    if ((nrdEnabled || (rtgiEnabled && settings.rtgi.referenceSamplingEnabled)) &&
        !nrdCheckerboardConfigurationValid(settings.nrd, settings.rtgi)) {
        MECRAFT_LOG_STREAM(std::cerr
                           << "[DeferredPipeline] NRD checkerboard requires REBLUR and non-reference RTGI sampling\n");
        return false;
    }
    if (nrdEnabled && (!std::isfinite(ctx.deltaTime) || ctx.deltaTime < 0.0f)) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] NRD requires a finite non-negative frame delta\n");
        return false;
    }
    if ((rtgiEnabled && !validRtgiSettings(settings.rtgi)) || (nrdEnabled && !validNrdSettings(settings.nrd))) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] RTGI or NRD settings are invalid\n");
        return false;
    }
    const bool nrdCheckerboard = nrdEnabled && settings.nrd.method == NrdDiffuseMethod::Reblur &&
                                 settings.nrd.checkerboardEnabled;
    const uint32_t nrdFrameIndex = static_cast<uint32_t>(ctx.frameIndex);
    if (rtgiEnabled) {
        const RhiCapabilities& capabilities = rhiDevice.capabilities();
        if (rhiDevice.backend() != RhiBackend::Vulkan || !capabilities.accelerationStructure ||
            !capabilities.rayQuery || !capabilities.bufferDeviceAddress || m_shared->globalBindlessSet == nullptr ||
            !m_shared->globalBindlessSet->initialized() || m_shared->sceneTlasCache == nullptr ||
            !m_shared->sceneTlasCache->supported() || m_rtgiTracePass == nullptr) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] RTGI production requirements are unavailable\n");
            return false;
        }
    }
    if (nrdEnabled) {
#if defined(MECRAFT_ENABLE_NRD)
        if (!rhiDevice.capabilities().storageImageExtendedFormats || m_nrdGuidePrepPass == nullptr ||
            m_rtgiSignalPackPass == nullptr || m_nrdBridge == nullptr) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] NRD production requirements are unavailable\n");
            return false;
        }
#else
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] This build does not include NRD\n");
        return false;
#endif
    }
    const bool externalTransparent = externalGeometry && m_shared->deferredGeometryProvider->hasTransparentGeometry();
    if (!externalGeometry && m_shared->staticMeshRenderer != nullptr) {
        m_shared->staticMeshRenderer->prepareFrame(ctx, *ctx.worldView);
    }
    m_sceneTlasPrepareCpuMs = 0.0;
    m_rtgiSceneTlasBootstrapCpuMs = 0.0;
    const auto sceneTlasPrepareStart = std::chrono::steady_clock::now();
    const bool sceneTlasPrepared = prepareSceneTlas(ctx.camera.position);
    m_sceneTlasPrepareCpuMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sceneTlasPrepareStart).count();
    if (!sceneTlasPrepared) {
        return false;
    }
    if (rtgiEnabled && !bootstrapSceneTlasForRtgi(ctx.debugService)) {
        return false;
    }
    if (externalGeometry) {
        m_transparentBatch.clear();
        m_transparentPassPlan = {};
        m_graphCpuTerrainPrepMs = 0.0;
    }
    const bool temporalReset = ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, ctx.temporalResetReasons);
    const bool nrdTemporalReset =
        ownerRequiresTemporalReset(TemporalHistoryOwner::NrdDiffuse, ctx.temporalResetReasons);
    const bool rtgiTraceInspection = isRtgiTraceInspectionView(settings.debug.viewMode);
    const bool rtgiTraceInspectionChanged = rtgiTraceInspection != m_rtgiTraceInspectionActive;
    m_rtgiTraceInspectionActive = rtgiTraceInspection;
    if ((!nrdEnabled && !rtgiReferenceSampling) || (nrdEnabled && nrdTemporalReset) || rtgiTraceInspectionChanged) {
        m_rtgiTemporalSampleIndex = 0u;
    }
#if defined(MECRAFT_ENABLE_NRD)
    if (rtgiTraceInspectionChanged) {
        m_nrdClearHistory = true;
    }
#endif
    const bool ssaoEnabled = settings.ssao.enabled;
    const bool ssaoTemporalEnabled = ssaoEnabled && settings.ssao.temporalEnabled && !temporalReset;
    const bool ssgiEnabled = settings.ssgi.enabled && settings.debug.deferredLightDebugMode <= 0;
    const bool ssgiTemporalEnabled = ssgiEnabled && settings.ssgi.temporalEnabled && !temporalReset;
    const bool reflectionFilterEnabled = settings.debug.deferredLightDebugMode <= 0 &&
                                         settings.reflection.filterEnabled && settings.debug.reflectionDebugMode == 0;
    const bool reflectionTemporalEnabled = settings.debug.deferredLightDebugMode <= 0 &&
                                           settings.reflection.temporalEnabled &&
                                           settings.debug.reflectionDebugMode == 0 && !temporalReset;
    const bool cloudEnabled = settings.debug.deferredLightDebugMode <= 0;
    const bool hasPreviousFrame = m_hasPreviousFrameData && !temporalReset;
    const bool nativeTaaEnabled = usesNativeTaaResolve(settings.upscale.type, settings.taa.enabled) && hasPreviousFrame;
    const bool motionBlurEnabled = settings.postProcess.motionBlurEnabled && hasPreviousFrame;
    const bool dofEnabled = settings.postProcess.dofEnabled;
    // SceneLighting/SceneComposite/TransparentComposite/Reflection/Cloud are
    // render-graph transients: their views are published inside execute(),
    // so no ensure* call may run for them before the graph resolves.
    if (!targets.ensureGBufferTextureViews(rhiDevice) || !targets.ensurePerObjectVelocityTextureView(rhiDevice) ||
        !targets.ensureVelocityTextureView(rhiDevice) || !targets.ensureSceneResolvedTextureView(rhiDevice) ||
        !targets.ensureHistorySceneTextureViews(rhiDevice) ||
        !targets.ensureNrdReprojectionCoverageTextureViews(rhiDevice) ||
        !targets.ensureTemporalCurrentTextureView(rhiDevice) || !targets.ensureHalfResTextureView(rhiDevice) ||
        !targets.ensureHistoryVolumetricTextureViews(rhiDevice) || !targets.ensureHistoryDepthTextureViews(rhiDevice) ||
        (ssgiEnabled && (!targets.ensureSsgiTextureView(rhiDevice) ||
                         !targets.ensureSsgiHalfResTextureView(rhiDevice) ||
                         !targets.ensureSsgiDenoiseTextureView(rhiDevice, 0) ||
                         !targets.ensureSsgiDenoiseTextureView(rhiDevice, 1) ||
                         !targets.ensureSsgiTemporalTextureViews(rhiDevice))) ||
        !targets.ensureWeatherMaskTextureView(rhiDevice) ||
        !targets.ensureReactiveMaskTextureView(rhiDevice) || !targets.ensureTransparencyMaskTextureView(rhiDevice) ||
        !targets.ensureSkyCaptureTextureView(rhiDevice) || !targets.ensureVolumetricFogTextureViews(rhiDevice) ||
        !targets.ensureSsaoFilteredTextureView(rhiDevice) ||
        (ssaoEnabled && !targets.ensureSsaoHalfResTextureView(rhiDevice)) ||
        (ssaoEnabled && settings.ssao.filterEnabled && !targets.ensureSsaoHalfResFilteredTextureView(rhiDevice)) ||
        (ssaoTemporalEnabled &&
         (!targets.ensureSsaoTemporalTextureView(rhiDevice) || !targets.ensureSsaoHistoryTextureViews(rhiDevice))) ||
        (ssgiTemporalEnabled &&
         (!targets.ensureSsgiHistoryTextureViews(rhiDevice) || !targets.ensureHistoryDepthTextureViews(rhiDevice))) ||
        ((reflectionFilterEnabled || reflectionTemporalEnabled) &&
         !targets.ensureReflectionTemporalScratchTextureView(rhiDevice)) ||
        ((reflectionTemporalEnabled || settings.debug.viewMode == 28) &&
         !targets.ensureHistoryReflectionTextureViews(rhiDevice)) ||
        ((cloudEnabled || settings.debug.viewMode == 29) && !targets.ensureHistoryCloudTextureViews(rhiDevice))) {
        return false;
    }
    if (!m_skyIblPass->prepareFrame(rhiDevice, targets.skyCaptureTextureViewHandle(), ctx.frameIndex)) {
        return false;
    }
    if (!m_reflectionProbeCapturePass->prepareFrame(rhiDevice, ctx.camera.position)) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << m_reflectionProbeCapturePass->lastError() << '\n');
        return false;
    }
    const auto& capturedProbes = m_reflectionProbeCapturePass->activeProbes();
    if (m_reflectionProbeCapturePass->hasSources()) {
        const auto captureConsumer = m_reflectionProbeCapturePass->consumerResources();
        if ((!capturedProbes.empty() || m_reflectionProbeCapturePass->hasPendingWork()) &&
            (!captureConsumer.prefilteredTexture.isValid() || !captureConsumer.prefilteredView.isValid())) {
            return false;
        }
        m_reflectionProbeGridPass->setSceneProbes(capturedProbes);
        m_reflectionProbeGridPass->setPrefilteredCubeArray(captureConsumer.prefilteredTexture,
                                                           captureConsumer.prefilteredView);
        m_reflectionProbeGridOwnedByCapture = true;
    } else if (m_reflectionProbeGridOwnedByCapture) {
        m_reflectionProbeGridPass->setSceneProbes({});
        m_reflectionProbeGridPass->setPrefilteredCubeArray({}, {});
        m_reflectionProbeGridOwnedByCapture = false;
    }
    if (!m_reflectionProbeGridPass->prepareGraphFrame(rhiDevice)) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << m_reflectionProbeGridPass->lastError() << '\n');
        return false;
    }
    if (ssaoEnabled && m_ssaoPass == nullptr) {
        return false;
    }
    if (ssgiEnabled && m_ssgiPass == nullptr) {
        return false;
    }
    if (settings.debug.deferredLightDebugMode <= 0 && (m_reflectionPass == nullptr || m_cloudPass == nullptr)) {
        return false;
    }
    if ((nativeTaaEnabled && m_taaPass == nullptr) || (motionBlurEnabled && m_motionBlurPass == nullptr) ||
        (dofEnabled && m_dofPass == nullptr)) {
        return false;
    }
    const RhiTextureHandle skyNoiseTexture = m_resources->texture2D.getHandle("shader_noise2d");
    if (!skyNoiseTexture.isValid()) {
        return false;
    }

    const bool shadowEnabled = settings.shadow.enabled;
    const bool clusteredLightingActive = rhiDevice.backend() == RhiBackend::Vulkan;
    if (m_hiZPass != nullptr && (externalGeometry || !settings.occlusion.hiZEnabled)) {
        m_hiZPass->invalidateCullStats();
    }
    if (m_shadowPass != nullptr && (externalGeometry || !settings.shadow.gpuCascadeCullEnabled || !shadowEnabled)) {
        m_shadowPass->invalidateCullStats();
    }
    if (externalGeometry && !m_shared->deferredGeometryProvider->prepareShadowFrame()) {
        return false;
    }
    {
        const auto shadowPrepStart = std::chrono::steady_clock::now();
        if (shadowEnabled &&
            (m_shadowPass == nullptr || m_shared->shadowRenderer == nullptr ||
             !m_shadowPass->prepareGraphFrame(ctx, settings, targets, ctx.worldView, m_gameplaySnapshot))) {
            return false;
        }
        m_graphCpuShadowPrepMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - shadowPrepStart).count();
    }
    bool cloudGraphPrepared = false;
    bool volumetricGraphPrepared = false;
    bool localShadowGraphPrepared = false;
    bool clusteredLightingGraphPrepared = false;
    uint32_t clusteredLightingSlotIndex = std::numeric_limits<uint32_t>::max();
    bool rtgiTraceGraphPrepared = false;
    bool skyIblGraphPrepared = false;
    bool reflectionProbeCaptureGraphPrepared = false;
    bool reflectionProbeGridGraphPrepared = false;
    std::vector<RhiTextureViewHandle> graphOwnedTextureViews;
    const auto failGraphSetup = [&](const int sourceLine = 0) {
        MECRAFT_LOG_STREAM(
            std::cerr << "[DeferredPipeline] frame graph setup failed (DeferredPipeline.cpp:" << sourceLine << ")\n");
#if defined(MECRAFT_ENABLE_NRD)
        if (m_nrdBridge != nullptr && m_nrdBridge->framePending()) {
            RgExecuteResult failedExecution;
            failedExecution.error = RgExecuteError::NotCompiled;
            m_nrdBridge->completeGraphExecution(failedExecution);
        }
#endif
        for (const RhiTextureViewHandle view : graphOwnedTextureViews) {
            if (view.isValid()) {
                rhiDevice.destroyTextureView(view);
            }
        }
        graphOwnedTextureViews.clear();
        if (reflectionProbeGridGraphPrepared) {
            m_reflectionProbeGridPass->finishGraphExecution(false);
            reflectionProbeGridGraphPrepared = false;
        }
        if (reflectionProbeCaptureGraphPrepared) {
            m_reflectionProbeCapturePass->finishGraphExecution(false);
            reflectionProbeCaptureGraphPrepared = false;
        }
        if (skyIblGraphPrepared) {
            m_skyIblPass->finishGraphExecution(false);
            skyIblGraphPrepared = false;
        }
        if (clusteredLightingGraphPrepared) {
            m_clusteredLightingPass->finishGraphExecution(false, RhiSubmissionToken{}, clusteredLightingSlotIndex);
            clusteredLightingGraphPrepared = false;
        }
        if (rtgiTraceGraphPrepared) {
            m_rtgiTracePass->finishGraphExecution(false, RhiSubmissionToken{});
            rtgiTraceGraphPrepared = false;
        }
        if (localShadowGraphPrepared) {
            m_localShadowPass->finishGraphExecution(false);
            localShadowGraphPrepared = false;
        }
        if (volumetricGraphPrepared) {
            m_volumetricPass->finishGraphExecution(false);
            volumetricGraphPrepared = false;
        }
        if (cloudGraphPrepared) {
            m_cloudPass->finishGraphExecution(false);
            cloudGraphPrepared = false;
        }
        if (shadowEnabled) {
            m_shadowPass->finishGraphExecution(false);
        }
        return false;
    };

    const auto featurePrepStart = std::chrono::steady_clock::now();
    if (clusteredLightingActive) {
        if (m_localShadowPass == nullptr || m_clusteredLightingPass == nullptr) {
            return failGraphSetup(__LINE__);
        }
        m_localShadowPass->setSceneLights(m_sceneLights);
        if (!m_localShadowPass->prepareGraphFrame(ctx, ctx.worldView, m_gameplaySnapshot)) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << m_localShadowPass->lastError() << '\n');
            return failGraphSetup(__LINE__);
        }
        localShadowGraphPrepared = true;
        const LocalShadowPass::ConsumerResources localShadowResources = m_localShadowPass->consumerResources();
        if (!m_clusteredLightingPass->setLights(m_localShadowPass->resolvedLights()) ||
            !m_clusteredLightingPass->setLocalShadowResources(
                {localShadowResources.metadataBuffer, localShadowResources.metadataBufferBytes,
                 localShadowResources.spotAtlasView, localShadowResources.pointCubeArrayView,
                 localShadowResources.sampler}) ||
            !m_clusteredLightingPass->prepareGraphFrame(rhiDevice, ctx, ctx.temporalExtents.renderExtent.width,
                                                        ctx.temporalExtents.renderExtent.height)) {
            return failGraphSetup(__LINE__);
        }
        const uint32_t slotIndex = m_clusteredLightingPass->preparedSlotIndex();
        clusteredLightingGraphPrepared = true;
        clusteredLightingSlotIndex = slotIndex;
        const DeferredClusteredLightingResources clusteredResources{
            m_clusteredLightingPass->consumerBindGroupLayout(), m_clusteredLightingPass->consumerBindGroup(slotIndex),
            m_clusteredLightingPass->grid()};
        if ((m_shared->staticMeshRenderer != nullptr &&
             !m_shared->staticMeshRenderer->configureClusteredLighting(
                 clusteredResources.bindGroupLayout, clusteredResources.bindGroup, clusteredResources.grid)) ||
            (!externalGeometry &&
             !m_shared->terrainRhiPipelines->configureClusteredLighting(
                 clusteredResources.bindGroupLayout, clusteredResources.bindGroup, clusteredResources.grid)) ||
            (externalGeometry && !m_shared->deferredGeometryProvider->configureClusteredLighting(clusteredResources))) {
            return failGraphSetup(__LINE__);
        }
    }
    m_graphCpuFeaturePrepMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - featurePrepStart).count();

#if defined(MECRAFT_ENABLE_NRD)
    if (!nrdEnabled && m_nrdBridge->initialized()) {
        rhiDevice.waitIdle();
        m_nrdBridge->shutdown();
        m_nrdClearHistory = true;
    }
    if (nrdEnabled) {
        const TemporalExtent extent = ctx.temporalExtents.renderExtent;
        if (extent.width > std::numeric_limits<uint16_t>::max() ||
            extent.height > std::numeric_limits<uint16_t>::max()) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] NRD render extent exceeds the SDK contract\n");
            return failGraphSetup(__LINE__);
        }
        const renderer::nrd::NrdDiffuseMethod method = nrdBridgeMethod(settings.nrd.method);
        const bool rebuildBridge = !m_nrdBridge->initialized() || m_nrdBridge->method() != std::optional(method) ||
                                   m_nrdBridge->resourceWidth() != extent.width ||
                                   m_nrdBridge->resourceHeight() != extent.height ||
                                   m_nrdBridge->lastError() == renderer::nrd::NrdBridgeError::ExecutionStateInvalid;
        if (rebuildBridge) {
            if (m_nrdBridge->initialized()) {
                rhiDevice.waitIdle();
                m_nrdBridge->shutdown();
            }
            const renderer::nrd::NrdBridgeError bridgeError = m_nrdBridge->initialize(
                rhiDevice, method, static_cast<uint16_t>(extent.width), static_cast<uint16_t>(extent.height));
            if (bridgeError != renderer::nrd::NrdBridgeError::None) {
                const std::optional<std::string_view> stableError = renderer::nrd::nrdBridgeErrorStableId(bridgeError);
                MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] NRD bridge initialization failed: "
                                             << (stableError.has_value() ? *stableError : std::string_view("Invalid"))
                                             << '\n');
                return failGraphSetup(__LINE__);
            }
            m_nrdClearHistory = true;
        }
    }
#endif

    const auto graphBuildStart = std::chrono::steady_clock::now();
    m_renderGraph.reset();
    // Aliasing only takes effect on backends reporting textureAliasing; the
    // setting is forwarded every frame so dashboard toggles apply instantly.
    m_renderGraph.setTextureAliasingEnabled(settings.renderGraph.textureAliasingEnabled);
    // Multithreaded batch recording: forwarded every frame like aliasing so
    // the dashboard toggle applies instantly. The graph itself restricts the
    // feature to thread-safe batches on backends that allow it.
    m_renderGraph.setRecordThreading(settings.renderGraph.multithreadedRecordEnabled ? m_shared->threadPool : nullptr);
    // The composite stages below always write sceneResolved, so every frame
    // graph starts its scene color ping-pong chain at index 0.
    targets.resetSceneColorChain();
    const auto defaultTextureViewType = [](const RhiTextureDimension dimension) {
        switch (dimension) {
        case RhiTextureDimension::Texture2D: return RhiTextureViewType::Texture2D;
        case RhiTextureDimension::Texture2DArray: return RhiTextureViewType::Texture2DArray;
        case RhiTextureDimension::Texture3D: return RhiTextureViewType::Texture3D;
        case RhiTextureDimension::Cube: return RhiTextureViewType::Cube;
        case RhiTextureDimension::CubeArray: return RhiTextureViewType::CubeArray;
        }
        return RhiTextureViewType::Texture2D;
    };
    const auto importTexture = [&](const RhiTextureHandle texture, RhiTextureViewHandle view,
                                   const RhiResourceState stableState, RgTextureHandle& graphTexture) {
        RhiTextureDesc desc;
        if (!rhiDevice.getTextureDesc(texture, desc))
            return false;
        if (!view.isValid()) {
            RhiTextureViewDesc viewDesc;
            viewDesc.texture = texture;
            viewDesc.viewType = defaultTextureViewType(desc.dimension);
            viewDesc.format = desc.format;
            viewDesc.mipCount = desc.mipLevels;
            viewDesc.layerCount = desc.depthOrLayers;
            view = rhiDevice.createTextureView(viewDesc);
            if (!view.isValid()) {
                return false;
            }
            graphOwnedTextureViews.push_back(view);
        }
        RgImportedTextureDesc imported;
        imported.name = desc.debugName;
        imported.texture = texture;
        imported.desc = desc;
        imported.initialState = stableState;
        imported.finalState = stableState;
        imported.defaultView = view;
        graphTexture = m_renderGraph.importTexture(imported);
        return graphTexture.isValid();
    };

    RgTextureHandle albedo;
    RgTextureHandle normalAo;
    RgTextureHandle voxelLight;
    RgTextureHandle material;
    RgTextureHandle materialAux;
    RgTextureHandle f0Metallic;
    RgTextureHandle objectMaterialId;
    RgTextureHandle depth;
    RgTextureHandle perObjectVelocity;
    RgTextureHandle velocity;
    if (!importTexture(targets.albedoTextureHandle(), targets.albedoTextureViewHandle(), RhiResourceState::ShaderRead,
                       albedo) ||
        !importTexture(targets.normalAoTextureHandle(), targets.normalAoTextureViewHandle(),
                       RhiResourceState::ShaderRead, normalAo) ||
        !importTexture(targets.voxelLightTextureHandle(), targets.voxelLightTextureViewHandle(),
                       RhiResourceState::ShaderRead, voxelLight) ||
        !importTexture(targets.materialTextureHandle(), targets.materialTextureViewHandle(),
                       RhiResourceState::ShaderRead, material) ||
        !importTexture(targets.materialAuxTextureHandle(), targets.materialAuxTextureViewHandle(),
                       RhiResourceState::ShaderRead, materialAux) ||
        !importTexture(targets.f0MetallicTextureHandle(), targets.f0MetallicTextureViewHandle(),
                       RhiResourceState::ShaderRead, f0Metallic) ||
        !importTexture(targets.objectMaterialIdTextureHandle(), targets.objectMaterialIdTextureViewHandle(),
                       RhiResourceState::ShaderRead, objectMaterialId) ||
        !importTexture(targets.depthTextureHandle(), targets.depthTextureViewHandle(), RhiResourceState::DepthRead,
                       depth) ||
        !importTexture(targets.perObjectVelocityTextureHandle(), targets.perObjectVelocityTextureViewHandle(),
                       RhiResourceState::ShaderRead, perObjectVelocity) ||
        !importTexture(targets.velocityTextureHandle(), targets.velocityTextureViewHandle(),
                       RhiResourceState::ShaderRead, velocity)) {
        return failGraphSetup(__LINE__);
    }

    ClusteredLightingPass::GraphResources clusteredLightingResources;
    LocalShadowPass::GraphResources localShadowResources;
    ReflectionProbeCapturePass::GraphResources reflectionProbeCaptureResources;
    ReflectionProbeGridPass::GraphResources reflectionProbeGridResources;
    if (clusteredLightingActive) {
        if (!m_localShadowPass->importGraphResources(m_renderGraph, localShadowResources) ||
            !m_clusteredLightingPass->importGraphResources(m_renderGraph, clusteredLightingResources)) {
            return failGraphSetup(__LINE__);
        }
    }
    if (!m_reflectionProbeCapturePass->importGraphResources(m_renderGraph, reflectionProbeCaptureResources)) {
        return failGraphSetup(__LINE__);
    }
    const RgTextureHandle capturedCubeArray = m_reflectionProbeCapturePass->activeProbes().empty()
                                                  ? RgTextureHandle{}
                                                  : reflectionProbeCaptureResources.prefiltered;
    if (!m_reflectionProbeGridPass->importGraphResources(m_renderGraph, reflectionProbeGridResources,
                                                         capturedCubeArray)) {
        return failGraphSetup(__LINE__);
    }

    ShadowPass::GraphResources shadowResources;
    if (!importTexture(targets.csmShadowDepthTextureHandle(), targets.csmShadowDepthArrayTextureViewHandle(),
                       RhiResourceState::DepthRead, shadowResources.depthOpaque) ||
        !importTexture(targets.csmShadowDepthAllTextureHandle(), targets.csmShadowDepthAllArrayTextureViewHandle(),
                       RhiResourceState::DepthRead, shadowResources.depthAll) ||
        !importTexture(targets.csmShadowColor0TextureHandle(), targets.csmShadowColor0ArrayTextureViewHandle(),
                       RhiResourceState::ShaderRead, shadowResources.color0) ||
        !importTexture(targets.csmShadowColor1TextureHandle(), targets.csmShadowColor1ArrayTextureViewHandle(),
                       RhiResourceState::ShaderRead, shadowResources.color1)) {
        return failGraphSetup(__LINE__);
    }

    SsaoPass::GraphResources ssaoResources;
    ssaoResources.depth = depth;
    ssaoResources.normalAo = normalAo;
    ssaoResources.velocity = velocity;
    if (!importTexture(targets.ssaoFilteredTextureHandle(), targets.ssaoFilteredTextureViewHandle(),
                       RhiResourceState::ShaderRead, ssaoResources.filtered) ||
        (ssaoEnabled &&
         (!importTexture(targets.ssaoHalfResTextureHandle(), targets.ssaoHalfResTextureViewHandle(),
                         RhiResourceState::ShaderRead, ssaoResources.halfRes) ||
          (settings.ssao.filterEnabled &&
           !importTexture(targets.ssaoHalfResFilteredTextureHandle(), targets.ssaoHalfResFilteredTextureViewHandle(),
                          RhiResourceState::ShaderRead, ssaoResources.halfResFiltered)) ||
          (ssaoTemporalEnabled &&
           (!importTexture(targets.ssaoTemporalTextureHandle(), targets.ssaoTemporalTextureViewHandle(),
                           RhiResourceState::ShaderRead, ssaoResources.temporal) ||
            !importTexture(targets.ssaoHistoryTextureHandle(), {}, RhiResourceState::ShaderRead,
                           ssaoResources.historyCurrent) ||
            !importTexture(targets.ssaoHistoryTexturePrevHandle(), targets.ssaoHistoryTexturePrevViewHandle(),
                           RhiResourceState::ShaderRead, ssaoResources.historyPrevious)))))) {
        return failGraphSetup(__LINE__);
    }

    RgTextureHandle reflection;
    RgTextureHandle sceneComposite;
    RgTextureHandle sceneResolved;
    RgTextureHandle temporalCurrent;
    RgTextureHandle hiZ;
    RgTextureHandle historySceneCurrent;
    RgTextureHandle historyScenePrevious;
    RgTextureHandle transparentComposite;
    RgTextureHandle transparentCompositeDepth;
    RgTextureHandle transmissionSource;
    uint32_t transmissionSourceMipLevels = 0u;
    RgTextureHandle cloud;
    RgTextureHandle halfRes;
    RgTextureHandle ssgiHalfRes;
    RgTextureHandle ssgi;
    RgTextureHandle ssgiDenoise0;
    RgTextureHandle ssgiDenoise1;
    RgTextureHandle ssgiTemporal;
    RgTextureHandle ssgiTemporalMoments;
    RgTextureHandle weatherMask;
    RgTextureHandle reactiveMask;
    RgTextureHandle transparencyMask;
    RgTextureHandle skyCapture;
    RgTextureHandle atmosphereLut;
    RgTextureHandle skyNoise;
    RgTextureHandle sceneCaptureColor;
    RgTextureHandle sceneCaptureDepth;
    RgTextureHandle sceneLighting;
    RgTextureHandle lightmapDay;
    RgTextureHandle lightmapNight;
    RgTextureHandle rippleNormal;
    RgTextureHandle ssgiHistoryCurrent;
    RgTextureHandle ssgiHistoryPrevious;
    RgTextureHandle ssgiMomentsHistoryCurrent;
    RgTextureHandle ssgiMomentsHistoryPrevious;
    RgTextureHandle nrdReprojectionCoverage;
    RgTextureHandle historyDepthCurrent;
    RgTextureHandle historyDepthPrevious;
    RgTextureHandle taaHistoryDepthCurrent;
    RgTextureHandle taaHistoryDepthPrevious;
    RgTextureHandle historyVolumetricCurrent;
    RgTextureHandle historyVolumetricPrevious;
    RgTextureHandle reflectionScratch;
    RgTextureHandle historyReflectionCurrent;
    RgTextureHandle historyReflectionPrevious;
    RgTextureHandle historyCloudCurrent;
    RgTextureHandle historyCloudPrevious;
    RgTextureHandle terrainAlbedo;
    RgTextureHandle terrainNormal;
    RgTextureHandle terrainSpecular;
    RgTextureHandle grassColormap;
    RgTextureHandle foliageColormap;
    RgTextureHandle rtgiRawDiffuse;
    RgTextureHandle rtgiRawValidationOutput;
    RgTextureHandle rtgiValidation;
    RgTextureHandle rtgiPackedDiffuse;
    RgTextureHandle nrdMotion;
    RgTextureHandle nrdNormalRoughness;
    RgTextureHandle nrdViewZ;
    RgTextureHandle nrdOutputDiffuse;
    RgTextureHandle nrdDiffuseValidationOutput;
    RgTextureHandle rtgiLeakageNormalValidationOutput;
    RgTextureHandle rtgiLeakageViewZValidationOutput;
    RgTextureHandle nrdValidation;
    SkyIblPass::GraphResources skyIblResources;
    const RhiTextureHandle lightmapDayTexture = m_resources->environmentTextures.getLightmapDay();
    const RhiTextureHandle lightmapNightTexture = m_resources->environmentTextures.getLightmapNight();
    const RhiTextureHandle rippleNormalTexture = m_resources->texture2D.getHandle("shader_ripple_normal");

    const RhiTextureHandle terrainAlbedoTexture = m_resources->blockTextures.textureArray().texture;
    const RhiTextureHandle terrainNormalTexture = m_resources->blockTextures.normalTextureArray().texture;
    const RhiTextureHandle terrainSpecularTexture = m_resources->blockTextures.specularTextureArray().texture;
    const RhiTextureHandle grassColormapTexture = m_resources->environmentTextures.getGrassColormap();
    const RhiTextureHandle foliageColormapTexture = m_resources->environmentTextures.getFoliageColormap();

    // Frame-scoped scene targets are declared as graph transients: every one
    // is fully rewritten before it is read each frame, so the lifetime-aware
    // allocator may alias their memory with other single-frame textures.
    sceneLighting = m_renderGraph.createTexture({"Deferred.SceneLighting",
                                                 targets.transientTargetDesc(DeferredTransientTarget::SceneLighting),
                                                 RhiResourceState::Undefined});
    sceneComposite = m_renderGraph.createTexture({"Deferred.SceneComposite",
                                                  targets.transientTargetDesc(DeferredTransientTarget::SceneComposite),
                                                  RhiResourceState::Undefined});
    transparentComposite = m_renderGraph.createTexture(
        {"Deferred.TransparentComposite", targets.transientTargetDesc(DeferredTransientTarget::TransparentComposite),
         RhiResourceState::Undefined});
    transparentCompositeDepth = m_renderGraph.createTexture(
        {"Deferred.TransparentCompositeDepth",
         targets.transientTargetDesc(DeferredTransientTarget::TransparentCompositeDepth), RhiResourceState::Undefined});
    if (externalTransparent) {
        RhiTextureDesc transmissionSourceDesc = targets.transientTargetDesc(DeferredTransientTarget::SceneComposite);
        // Rough transmission samples the opaque HDR scene at a material-driven
        // LOD, so the source must retain the complete downsample chain.
        uint32_t largestExtent = std::max(transmissionSourceDesc.width, transmissionSourceDesc.height);
        while (largestExtent > 1u) {
            largestExtent >>= 1u;
            ++transmissionSourceDesc.mipLevels;
        }
        transmissionSourceMipLevels = transmissionSourceDesc.mipLevels;
        transmissionSource = m_renderGraph.createTexture(
            {"Deferred.TransmissionSource", transmissionSourceDesc, RhiResourceState::Undefined});
    }
    reflection = m_renderGraph.createTexture({"Deferred.Reflection",
                                              targets.transientTargetDesc(DeferredTransientTarget::Reflection),
                                              RhiResourceState::Undefined});
    cloud = m_renderGraph.createTexture(
        {"Deferred.Cloud", targets.transientTargetDesc(DeferredTransientTarget::Cloud), RhiResourceState::Undefined});
    if (!sceneLighting.isValid() || !sceneComposite.isValid() || !transparentComposite.isValid() ||
        !transparentCompositeDepth.isValid() || !reflection.isValid() || !cloud.isValid() ||
        (externalTransparent && !transmissionSource.isValid())) {
        return failGraphSetup(__LINE__);
    }

    if (rtgiEnabled) {
        if (captureRtgiValidation) {
            if (!ensureRtgiValidationOutputTextures(rhiDevice, ctx.temporalExtents.renderExtent.width,
                                                    ctx.temporalExtents.renderExtent.height)) {
                return failGraphSetup(__LINE__);
            }
            RhiTextureDesc rawValidationOutputDesc;
            if (!rhiDevice.getTextureDesc(m_rtgiRawDiffuseValidationTexture, rawValidationOutputDesc)) {
                return failGraphSetup(__LINE__);
            }
            const RhiResourceState rawInitialState =
                m_rtgiRawValidationOutputInitialized ? RhiResourceState::ShaderRead : RhiResourceState::Undefined;
            rtgiRawValidationOutput = m_renderGraph.importTexture(
                {"RTGI.RawDiffuseValidationOutput", m_rtgiRawDiffuseValidationTexture, rawValidationOutputDesc,
                 rawInitialState, RhiResourceState::ShaderRead, m_rtgiRawDiffuseValidationView,
                 RhiQueueType::Graphics, RhiQueueType::Graphics});
            if (!rtgiRawValidationOutput.isValid()) {
                return failGraphSetup(__LINE__);
            }
            if (nrdEnabled) {
                RhiTextureDesc denoisedValidationOutputDesc;
                RhiTextureDesc leakageNormalValidationOutputDesc;
                RhiTextureDesc leakageViewZValidationOutputDesc;
                if (!rhiDevice.getTextureDesc(m_nrdDiffuseValidationTexture, denoisedValidationOutputDesc) ||
                    !rhiDevice.getTextureDesc(m_rtgiLeakageNormalValidationTexture,
                                              leakageNormalValidationOutputDesc) ||
                    !rhiDevice.getTextureDesc(m_rtgiLeakageViewZValidationTexture, leakageViewZValidationOutputDesc)) {
                    return failGraphSetup(__LINE__);
                }
                const RhiResourceState nrdValidationInitialState =
                    m_nrdValidationOutputsInitialized ? RhiResourceState::ShaderRead : RhiResourceState::Undefined;
                nrdDiffuseValidationOutput = m_renderGraph.importTexture(
                    {"NRD.DiffuseValidationOutput", m_nrdDiffuseValidationTexture, denoisedValidationOutputDesc,
                     nrdValidationInitialState, RhiResourceState::ShaderRead, m_nrdDiffuseValidationView,
                     RhiQueueType::Graphics, RhiQueueType::Graphics});
                rtgiLeakageNormalValidationOutput = m_renderGraph.importTexture(
                    {"RTGI.LeakageNormalValidationOutput", m_rtgiLeakageNormalValidationTexture,
                     leakageNormalValidationOutputDesc, nrdValidationInitialState, RhiResourceState::ShaderRead,
                     m_rtgiLeakageNormalValidationView, RhiQueueType::Graphics, RhiQueueType::Graphics});
                rtgiLeakageViewZValidationOutput = m_renderGraph.importTexture(
                    {"RTGI.LeakageViewZValidationOutput", m_rtgiLeakageViewZValidationTexture,
                     leakageViewZValidationOutputDesc, nrdValidationInitialState, RhiResourceState::ShaderRead,
                     m_rtgiLeakageViewZValidationView, RhiQueueType::Graphics, RhiQueueType::Graphics});
                if (!nrdDiffuseValidationOutput.isValid() || !rtgiLeakageNormalValidationOutput.isValid() ||
                    !rtgiLeakageViewZValidationOutput.isValid()) {
                    return failGraphSetup(__LINE__);
                }
            }
        }
        if (!importTexture(terrainAlbedoTexture, {}, RhiResourceState::ShaderRead, terrainAlbedo) ||
            !importTexture(terrainNormalTexture, {}, RhiResourceState::ShaderRead, terrainNormal) ||
            !importTexture(terrainSpecularTexture, {}, RhiResourceState::ShaderRead, terrainSpecular) ||
            !importTexture(grassColormapTexture, {}, RhiResourceState::ShaderRead, grassColormap) ||
            !importTexture(foliageColormapTexture, {}, RhiResourceState::ShaderRead, foliageColormap)) {
            return failGraphSetup(__LINE__);
        }
        const auto createRtgiTexture = [&](const char* name, const RhiTextureFormat format,
                                           const RhiTextureUsageFlags usage, RgTextureHandle& handle) {
            RhiTextureDesc desc;
            desc.debugName = name;
            desc.format = format;
            desc.width = ctx.temporalExtents.renderExtent.width;
            desc.height = ctx.temporalExtents.renderExtent.height;
            desc.depthOrLayers = 1u;
            desc.mipLevels = 1u;
            desc.sampleCount = 1u;
            desc.usage = usage;
            desc.memoryCategory = RhiMemoryCategory::Nrd;
            handle = m_renderGraph.createTexture({name, desc, RhiResourceState::ShaderRead});
            return handle.isValid();
        };
        // Validation exports the resolved linear HDR RTGI outputs through a texture-to-texture copy.
        // Every transient signal sharing this usage must therefore support TransferSrc.
        const RhiTextureUsageFlags sampledStorage = rhiFlag(RhiTextureUsage::Sampled) |
                                                    rhiFlag(RhiTextureUsage::Storage) |
                                                    rhiFlag(RhiTextureUsage::TransferSrc);
        const RhiTextureUsageFlags nrdOutputUsage = sampledStorage | rhiFlag(RhiTextureUsage::ColorAttachment);
        const RhiTextureUsageFlags nrdValidationUsage = sampledStorage | rhiFlag(RhiTextureUsage::ColorAttachment);
        if (!createRtgiTexture("RTGI.RawDiffuseRadianceHitDistance", RhiTextureFormat::Rgba16Float, sampledStorage,
                               rtgiRawDiffuse) ||
            !createRtgiTexture("RTGI.Validation", RhiTextureFormat::Rg32Uint, sampledStorage, rtgiValidation)) {
            return failGraphSetup(__LINE__);
        }
        if (nrdEnabled &&
            (!createRtgiTexture("RTGI.PackedDiffuseRadianceHitDistance", RhiTextureFormat::Rgba16Float, sampledStorage,
                                rtgiPackedDiffuse) ||
             !createRtgiTexture("NRD.Motion", RhiTextureFormat::Rgba16Float, sampledStorage, nrdMotion) ||
             !createRtgiTexture("NRD.NormalRoughness", RhiTextureFormat::Rgb10A2Unorm, sampledStorage,
                                nrdNormalRoughness) ||
             !createRtgiTexture("NRD.ViewZ", RhiTextureFormat::R32Float, sampledStorage, nrdViewZ) ||
             !createRtgiTexture("NRD.OutputDiffuseRadianceHitDistance", RhiTextureFormat::Rgba16Float, nrdOutputUsage,
                                nrdOutputDiffuse) ||
             !createRtgiTexture("NRD.Validation", RhiTextureFormat::Rgba8Unorm, nrdValidationUsage, nrdValidation))) {
            return failGraphSetup(__LINE__);
        }
    }

    // Publish the resolved transient handles into DeferredRenderTargets right
    // before recording so every pass body keeps using the existing accessors.
    // The six graph handles are captured by value; `targets` is owned by
    // m_shared and outlives the graph execution.
    {
        DeferredRenderTargets* const targetsPointer = &targets;
        m_renderGraph.setPreRecordCallback([this, targetsPointer, sceneLighting, sceneComposite, transparentComposite,
                                            transparentCompositeDepth, reflection, cloud, rtgiRawValidationOutput,
                                            nrdOutputDiffuse, nrdDiffuseValidationOutput,
                                            rtgiLeakageNormalValidationOutput, rtgiLeakageViewZValidationOutput]() {
            const auto publish = [this, targetsPointer](const DeferredTransientTarget target,
                                                        const RgTextureHandle handle) {
                targetsPointer->publishTransientTarget(target, m_renderGraph.resolvedTexture(handle),
                                                       m_renderGraph.resolvedTextureView(handle));
            };
            publish(DeferredTransientTarget::SceneLighting, sceneLighting);
            publish(DeferredTransientTarget::SceneComposite, sceneComposite);
            publish(DeferredTransientTarget::TransparentComposite, transparentComposite);
            publish(DeferredTransientTarget::TransparentCompositeDepth, transparentCompositeDepth);
            publish(DeferredTransientTarget::Reflection, reflection);
            publish(DeferredTransientTarget::Cloud, cloud);
            m_rtgiRawDiffuseTexture =
                rtgiRawValidationOutput.isValid() ? m_rtgiRawDiffuseValidationTexture : RhiTextureHandle{};
            m_nrdDiffuseTexture = nrdOutputDiffuse.isValid() && nrdDiffuseValidationOutput.isValid()
                                      ? m_nrdDiffuseValidationTexture
                                      : RhiTextureHandle{};
            m_rtgiLeakageGuidesCaptured =
                rtgiLeakageNormalValidationOutput.isValid() && rtgiLeakageViewZValidationOutput.isValid();
        });
    }

    if (!importTexture(targets.sceneResolvedTextureHandle(), targets.sceneResolvedTextureViewHandle(),
                       RhiResourceState::ShaderRead, sceneResolved) ||
        !importTexture(targets.temporalCurrentTextureHandle(), targets.temporalCurrentTextureViewHandle(),
                       RhiResourceState::ShaderRead, temporalCurrent) ||
        !importTexture(targets.hiZTextureHandle(), {}, RhiResourceState::ShaderRead, hiZ) ||
        !importTexture(targets.historySceneTextureHandle(), targets.historySceneTextureViewHandle(),
                       RhiResourceState::ShaderRead, historySceneCurrent) ||
        !importTexture(targets.historySceneTexturePrevHandle(), targets.historySceneTexturePrevViewHandle(),
                       RhiResourceState::ShaderRead, historyScenePrevious) ||
        !importTexture(targets.halfResTextureHandle(), targets.halfResTextureViewHandle(), RhiResourceState::ShaderRead,
                       halfRes) ||
        !importTexture(targets.weatherMaskTextureHandle(), targets.weatherMaskTextureViewHandle(),
                       RhiResourceState::ShaderRead, weatherMask) ||
        !importTexture(targets.reactiveMaskTextureHandle(), targets.reactiveMaskTextureViewHandle(),
                       RhiResourceState::ShaderRead, reactiveMask) ||
        !importTexture(targets.transparencyMaskTextureHandle(), targets.transparencyMaskTextureViewHandle(),
                       RhiResourceState::ShaderRead, transparencyMask) ||
        !importTexture(targets.skyCaptureTextureHandle(), targets.skyCaptureTextureViewHandle(),
                       RhiResourceState::ShaderRead, skyCapture) ||
        !importTexture(targets.atmosphereLutTextureHandle(), targets.atmosphereLutTextureViewHandle(),
                       RhiResourceState::ShaderRead, atmosphereLut) ||
        !importTexture(skyNoiseTexture, {}, RhiResourceState::ShaderRead, skyNoise) ||
        !importTexture(ctx.sceneCaptureColorTexture, ctx.sceneCaptureColorView, RhiResourceState::ShaderRead,
                       sceneCaptureColor) ||
        !importTexture(ctx.sceneCaptureDepthTexture, ctx.sceneCaptureDepthView, RhiResourceState::DepthRead,
                       sceneCaptureDepth) ||
        !importTexture(lightmapDayTexture, {}, RhiResourceState::ShaderRead, lightmapDay) ||
        !importTexture(lightmapNightTexture, {}, RhiResourceState::ShaderRead, lightmapNight) ||
        !importTexture(rippleNormalTexture, {}, RhiResourceState::ShaderRead, rippleNormal)) {
        return failGraphSetup(__LINE__);
    }
    if (ssgiEnabled &&
        (!importTexture(targets.ssgiHalfResTextureHandle(), targets.ssgiHalfResTextureViewHandle(),
                        RhiResourceState::ShaderRead, ssgiHalfRes) ||
         !importTexture(targets.ssgiTextureHandle(), targets.ssgiTextureViewHandle(), RhiResourceState::ShaderRead,
                        ssgi) ||
         !importTexture(targets.ssgiDenoiseTextureHandle(0), targets.ssgiDenoiseTextureViewHandle(0),
                        RhiResourceState::ShaderRead, ssgiDenoise0) ||
         !importTexture(targets.ssgiDenoiseTextureHandle(1), targets.ssgiDenoiseTextureViewHandle(1),
                        RhiResourceState::ShaderRead, ssgiDenoise1) ||
         !importTexture(targets.ssgiTemporalTextureHandle(), targets.ssgiTemporalTextureViewHandle(),
                        RhiResourceState::ShaderRead, ssgiTemporal) ||
         !importTexture(targets.ssgiTemporalMomentsTextureHandle(), targets.ssgiTemporalMomentsTextureViewHandle(),
                        RhiResourceState::ShaderRead, ssgiTemporalMoments))) {
        return failGraphSetup(__LINE__);
    }
    if (!importTexture(targets.historyDepthTextureHandle(), {}, RhiResourceState::DepthRead, historyDepthCurrent) ||
        !importTexture(targets.historyDepthTexturePrevHandle(), targets.historyDepthTexturePrevViewHandle(),
                       RhiResourceState::DepthRead, historyDepthPrevious)) {
        return failGraphSetup(__LINE__);
    }
    if (!importTexture(targets.nrdReprojectionCoverageTextureHandle(),
                       targets.nrdReprojectionCoverageTextureViewHandle(), RhiResourceState::ShaderRead,
                       nrdReprojectionCoverage)) {
        return failGraphSetup(__LINE__);
    }
    if (!m_skyIblPass->importGraphResources(m_renderGraph, skyIblResources)) {
        return failGraphSetup(__LINE__);
    }
    if (!importTexture(targets.taaHistoryDepthTextureHandle(), {}, RhiResourceState::DepthRead,
                       taaHistoryDepthCurrent) ||
        !importTexture(targets.taaHistoryDepthTexturePrevHandle(), targets.taaHistoryDepthTexturePrevViewHandle(),
                       RhiResourceState::DepthRead, taaHistoryDepthPrevious)) {
        return failGraphSetup(__LINE__);
    }
    if (ssgiTemporalEnabled &&
        (!importTexture(targets.ssgiHistoryTextureHandle(), {}, RhiResourceState::ShaderRead, ssgiHistoryCurrent) ||
         !importTexture(targets.ssgiHistoryTexturePrevHandle(), targets.ssgiHistoryTexturePrevViewHandle(),
                        RhiResourceState::ShaderRead, ssgiHistoryPrevious) ||
         !importTexture(targets.ssgiMomentsHistoryTextureHandle(), {}, RhiResourceState::ShaderRead,
                        ssgiMomentsHistoryCurrent) ||
         !importTexture(targets.ssgiMomentsHistoryTexturePrevHandle(),
                        targets.ssgiMomentsHistoryTexturePrevViewHandle(), RhiResourceState::ShaderRead,
                        ssgiMomentsHistoryPrevious))) {
        return failGraphSetup(__LINE__);
    }
    if (!importTexture(targets.historyVolumetricTextureHandle(), targets.historyVolumetricTextureViewHandle(),
                       RhiResourceState::ShaderRead, historyVolumetricCurrent) ||
        !importTexture(targets.historyVolumetricTexturePrevHandle(), targets.historyVolumetricTexturePrevViewHandle(),
                       RhiResourceState::ShaderRead, historyVolumetricPrevious)) {
        return failGraphSetup(__LINE__);
    }
    if ((reflectionFilterEnabled || reflectionTemporalEnabled) &&
        !importTexture(targets.reflectionTemporalScratchTextureHandle(),
                       targets.reflectionTemporalScratchTextureViewHandle(), RhiResourceState::ShaderRead,
                       reflectionScratch)) {
        return failGraphSetup(__LINE__);
    }
    if (!importTexture(targets.historyReflectionTextureHandle(), {}, RhiResourceState::ShaderRead,
                       historyReflectionCurrent) ||
        !importTexture(targets.historyReflectionTexturePrevHandle(), targets.historyReflectionTexturePrevViewHandle(),
                       RhiResourceState::ShaderRead, historyReflectionPrevious)) {
        return failGraphSetup(__LINE__);
    }
    if (!importTexture(targets.historyCloudTextureHandle(), {}, RhiResourceState::ShaderRead, historyCloudCurrent) ||
        !importTexture(targets.historyCloudTexturePrevHandle(), targets.historyCloudTexturePrevViewHandle(),
                       RhiResourceState::ShaderRead, historyCloudPrevious)) {
        return failGraphSetup(__LINE__);
    }
    ssaoResources.noise = skyNoise;

    // Reflection, sceneComposite, and cloud are transients whose producer
    // passes fully rewrite them when they run (reflection chain, the
    // SceneComposite pass with LoadOp::Clear attachments, and the cloud pass
    // including its history-copy skip branch). Clearing them here anyway
    // would extend their transient lifetimes to the frame start and defeat
    // memory aliasing, so both the write declarations and the recorded
    // clears run only when the matching producer pass is skipped this frame.
    const bool reflectionPassAdded = settings.debug.deferredLightDebugMode <= 0;
    const bool sceneCompositePassAdded = settings.debug.deferredLightDebugMode <= 0;
    const bool cloudPassAdded = cloudEnabled;
    const bool auxClearReflection = !reflectionPassAdded;
    const bool auxClearSceneComposite = !sceneCompositePassAdded;
    const bool auxClearCloud = !cloudPassAdded;
    const bool auxClearSsaoFiltered = !ssaoEnabled;
    const bool auxClearSsgi = ssgiEnabled;
    RenderGraphPassBuilder auxiliaryClear =
        m_renderGraph.addPass({"Deferred.AuxiliaryClear", RgPassType::Graphics, RhiQueueType::Graphics});
    if (auxClearReflection) {
        auxiliaryClear.writeTexture(reflection, RhiResourceState::RenderTarget);
    }
    if (auxClearSceneComposite) {
        auxiliaryClear.writeTexture(sceneComposite, RhiResourceState::RenderTarget);
    }
    if (auxClearCloud) {
        auxiliaryClear.writeTexture(cloud, RhiResourceState::RenderTarget);
    }
    if (auxClearSsaoFiltered) {
        auxiliaryClear.writeTexture(ssaoResources.filtered, RhiResourceState::RenderTarget);
    }
    auxiliaryClear.writeTexture(sceneResolved, RhiResourceState::RenderTarget);
    if (auxClearSsgi) {
        auxiliaryClear.writeTexture(ssgiHalfRes, RhiResourceState::RenderTarget)
            .writeTexture(ssgi, RhiResourceState::RenderTarget)
            .writeTexture(ssgiDenoise0, RhiResourceState::RenderTarget)
            .writeTexture(ssgiDenoise1, RhiResourceState::RenderTarget)
            .writeTexture(ssgiTemporal, RhiResourceState::RenderTarget)
            .writeTexture(ssgiTemporalMoments, RhiResourceState::RenderTarget);
    }
    auxiliaryClear.writeTexture(weatherMask, RhiResourceState::RenderTarget)
        .writeTexture(reactiveMask, RhiResourceState::RenderTarget)
        .writeTexture(transparencyMask, RhiResourceState::RenderTarget)
        .setExecute([&, auxClearReflection, auxClearSceneComposite, auxClearCloud, auxClearSsaoFiltered,
                     auxClearSsgi](RgPassContext& pass) {
            return recordDeferredAuxiliaryClear(pass.commandList(), targets, auxClearReflection,
                                                auxClearSceneComposite, auxClearCloud, auxClearSsaoFiltered,
                                                auxClearSsgi);
        });
    RgPassHandle graphTail = auxiliaryClear.handle();

    RenderGraphPassBuilder skyCapturePass =
        m_renderGraph.addPass({"Deferred.SkyCapture", RgPassType::Graphics, RhiQueueType::Graphics,
                               /*threadSafeRecord=*/true});
    skyCapturePass.dependsOn(graphTail)
        .readTexture(atmosphereLut, RhiResourceState::ShaderRead)
        .readTexture(skyNoise, RhiResourceState::ShaderRead)
        .writeTexture(skyCapture, RhiResourceState::RenderTarget)
        .setExecute([&](RgPassContext& pass) {
            return m_skyCapturePass->execute(pass.commandList(), *ctx.dayNightSystem, *ctx.weatherSystem, rhiDevice,
                                             targets, *m_shared->sky, *m_resources, ctx.camera.position.y,
                                             ctx.shaderTime, ctx.camera.position, settings.cloud.timeScale);
        });
    graphTail = skyCapturePass.handle();

    graphTail = m_skyIblPass->addGraphPasses(m_renderGraph, skyCapture, skyIblResources, graphTail);
    if (!graphTail.isValid()) {
        return failGraphSetup(__LINE__);
    }
    skyIblGraphPrepared = true;
    if (m_shared->sceneTlasCache != nullptr && m_shared->sceneTlasCache->supported() &&
        m_shared->sceneTlasCache->enabled()) {
        RenderGraphPassBuilder sceneTlas =
            m_renderGraph.addPass({"Deferred.SceneTLAS", RgPassType::Graphics, RhiQueueType::Graphics});
        sceneTlas.dependsOn(graphTail).setExecute([&](RgPassContext& pass) {
            return m_shared->sceneTlasCache->recordFrame(pass.commandList(), ctx.debugService);
        });
        graphTail = sceneTlas.handle();
    }
    // Hi-Z occlusion culling: reduce the previous frame's depth into a
    // max-depth pyramid, upload this frame's indirect terrain commands in a
    // dedicated pass, and defer predicted occlusions until a current-depth
    // retest. Temporal resets render all terrain without history prediction.
    m_terrainDrawsPrepared = false;
    const bool hiZCullActive = !externalGeometry && settings.occlusion.hiZEnabled && m_hiZPass != nullptr &&
                               m_hasPreviousFrameData &&
                               !ownerRequiresTemporalReset(TemporalHistoryOwner::ScreenSpace, ctx.temporalResetReasons);
    if (hiZCullActive) {
        HiZPass::GraphResources hiZResources;
        hiZResources.sourceDepth = historyDepthPrevious;
        hiZResources.hiZ = hiZ;
        const RgPassHandle hiZHandle = m_hiZPass->addGraphPasses(m_renderGraph, ctx, targets, hiZResources, graphTail);
        if (!hiZHandle.isValid()) {
            return failGraphSetup(__LINE__);
        }
        graphTail = hiZHandle;
    }
    if (hiZCullActive) {
        RenderGraphPassBuilder terrainPrepare =
            m_renderGraph.addPass({"Deferred.TerrainPrepare", RgPassType::Copy, RhiQueueType::Graphics});
        terrainPrepare.dependsOn(graphTail).setExecute(
            [&](RgPassContext& pass) { return recordTerrainDrawPreparation(pass.commandList(), ctx); });
        graphTail = terrainPrepare.handle();

        const RgPassHandle cullHandle =
            m_hiZPass->addCullPass(m_renderGraph, ctx, settings, targets, *m_shared->worldRenderBuffer, hiZ, graphTail);
        if (!cullHandle.isValid()) {
            return failGraphSetup(__LINE__);
        }
        graphTail = cullHandle;
    }

    // Terrain recovery must finish before objects write their motion vectors.
    // Otherwise newly exposed terrain can overwrite object depth while leaving
    // the object's velocity in a pixel that now belongs to static terrain.
    const auto renderGBufferObjects = [&](RhiCommandList& commandList) {
        if (m_gbufferPass == nullptr) {
            return true;
        }
        return m_gbufferPass->executeEntities(commandList, ctx, settings, targets, m_shared->humanoidRenderer,
                                              m_gameplaySnapshot, ctx.renderLocalPlayerModel) &&
               m_gbufferPass->executeBlockEntities(commandList, *ctx.worldView, ctx, settings, targets,
                                                   m_shared->blockEntityRenderer) &&
               m_gbufferPass->executeStaticMeshes(commandList, ctx, settings, targets, m_shared->staticMeshRenderer) &&
               m_gbufferPass->executeDrops(commandList, ctx, settings, targets, m_shared->dropRenderer,
                                           m_gameplaySnapshot) &&
               m_gbufferPass->executeFallingBlocks(commandList, ctx, settings, targets, m_shared->fallingBlockRenderer,
                                                   m_gameplaySnapshot) &&
               m_gbufferPass->executeFirstPersonHeldItem(commandList, ctx, settings, targets,
                                                         m_shared->firstPersonHeldItemRenderer);
    };
    RenderGraphPassBuilder gbuffer =
        m_renderGraph.addPass({"Deferred.GBuffer", RgPassType::Graphics, RhiQueueType::Graphics});
    gbuffer.dependsOn(graphTail)
        .writeTexture(albedo, RhiResourceState::RenderTarget)
        .writeTexture(normalAo, RhiResourceState::RenderTarget)
        .writeTexture(voxelLight, RhiResourceState::RenderTarget)
        .writeTexture(material, RhiResourceState::RenderTarget)
        .writeTexture(materialAux, RhiResourceState::RenderTarget)
        .writeTexture(f0Metallic, RhiResourceState::RenderTarget)
        .writeTexture(objectMaterialId, RhiResourceState::RenderTarget)
        .writeTexture(depth, RhiResourceState::DepthWrite)
        .writeTexture(perObjectVelocity, RhiResourceState::RenderTarget)
        .setExecute([&](RgPassContext& pass) {
            if (externalGeometry) {
                if (m_gbufferPass == nullptr) {
                    return false;
                }
                return m_gbufferPass->executeExternalGeometry(pass.commandList(), ctx, settings, targets,
                                                              *m_shared->deferredGeometryProvider);
            }
            RhiColorAttachment velocityClear;
            setClearAttachment(velocityClear, targets.perObjectVelocityTextureViewHandle(), 0.0f, 0.0f, 0.0f, 0.0f);
            clearColorAttachments(pass.commandList(), "GBuffer.VelocityClear", targets.width(), targets.height(),
                                  &velocityClear, 1u);
            if (!renderGBufferTerrain(pass.commandList(), ctx)) {
                return false;
            }
            return hiZCullActive || renderGBufferObjects(pass.commandList());
        });
    graphTail = gbuffer.handle();

    if (hiZCullActive) {
        HiZPass::GraphResources currentHiZResources;
        currentHiZResources.sourceDepth = depth;
        currentHiZResources.hiZ = hiZ;
        currentHiZResources.currentFrame = true;
        graphTail = m_hiZPass->addGraphPasses(m_renderGraph, ctx, targets, currentHiZResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
        graphTail = m_hiZPass->addCullPass(m_renderGraph, ctx, settings, targets, *m_shared->worldRenderBuffer, hiZ,
                                           graphTail, true);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
        RenderGraphPassBuilder recovery =
            m_renderGraph.addPass({"Deferred.GBufferRecovery", RgPassType::Graphics, RhiQueueType::Graphics});
        recovery.dependsOn(graphTail)
            .readWriteTexture(albedo, RhiResourceState::RenderTarget)
            .readWriteTexture(normalAo, RhiResourceState::RenderTarget)
            .readWriteTexture(voxelLight, RhiResourceState::RenderTarget)
            .readWriteTexture(material, RhiResourceState::RenderTarget)
            .readWriteTexture(materialAux, RhiResourceState::RenderTarget)
            .readWriteTexture(f0Metallic, RhiResourceState::RenderTarget)
            .readWriteTexture(objectMaterialId, RhiResourceState::RenderTarget)
            .readWriteTexture(depth, RhiResourceState::DepthWrite)
            .setExecute([&](RgPassContext& pass) { return renderGBufferTerrain(pass.commandList(), ctx, true); });
        graphTail = recovery.handle();

        RenderGraphPassBuilder objects =
            m_renderGraph.addPass({"Deferred.GBufferObjects", RgPassType::Graphics, RhiQueueType::Graphics});
        objects.dependsOn(graphTail)
            .readWriteTexture(albedo, RhiResourceState::RenderTarget)
            .readWriteTexture(normalAo, RhiResourceState::RenderTarget)
            .readWriteTexture(voxelLight, RhiResourceState::RenderTarget)
            .readWriteTexture(material, RhiResourceState::RenderTarget)
            .readWriteTexture(materialAux, RhiResourceState::RenderTarget)
            .readWriteTexture(f0Metallic, RhiResourceState::RenderTarget)
            .readWriteTexture(objectMaterialId, RhiResourceState::RenderTarget)
            .readWriteTexture(depth, RhiResourceState::DepthWrite)
            .readWriteTexture(perObjectVelocity, RhiResourceState::RenderTarget)
            .setExecute([&](RgPassContext& pass) { return renderGBufferObjects(pass.commandList()); });
        graphTail = objects.handle();
    }

    if (m_velocityPass != nullptr) {
        RenderGraphPassBuilder velocityPass =
            m_renderGraph.addPass({"Deferred.Velocity", RgPassType::Graphics, RhiQueueType::Graphics,
                                   /*threadSafeRecord=*/true});
        velocityPass.dependsOn(graphTail)
            .readTexture(depth, RhiResourceState::DepthRead)
            .readTexture(perObjectVelocity, RhiResourceState::ShaderRead)
            .writeTexture(velocity, RhiResourceState::RenderTarget)
            .setExecute([&](RgPassContext& pass) {
                return m_velocityPass->execute(pass.commandList(), ctx, settings, targets);
            });
        graphTail = velocityPass.handle();
    }

    const RgPassHandle postGBufferDependency = graphTail;

    // SSAO is the first compute submission because deferred lighting consumes
    // its result directly. Cloud work is declared after the independent shadow
    // chain below so it forms a second compute submission and cannot extend the
    // SSAO completion token that deferred lighting waits on.
    bool cloudGraphAdded = false;
    const bool cloudAsyncCompute = cloudEnabled && m_cloudPass != nullptr && settings.cloud.asyncComputeEnabled &&
                                   rhiDevice.backend() == RhiBackend::Vulkan &&
                                   rhiDevice.capabilities().dedicatedComputeQueue;
    bool ssaoGraphAdded = false;
    const bool ssaoAsyncCompute = ssaoEnabled && m_ssaoPass != nullptr && settings.ssao.asyncComputeEnabled &&
                                  rhiDevice.backend() == RhiBackend::Vulkan &&
                                  rhiDevice.capabilities().dedicatedComputeQueue &&
                                  rhiDevice.capabilities().storageImageExtendedFormats;
    if (!m_asyncComputeGateLogged) {
        m_asyncComputeGateLogged = true;
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] async compute gates:"
                                     << " vulkan=" << (rhiDevice.backend() == RhiBackend::Vulkan)
                                     << " dedicatedComputeQueue=" << rhiDevice.capabilities().dedicatedComputeQueue
                                     << " storageImageExtendedFormats="
                                     << rhiDevice.capabilities().storageImageExtendedFormats
                                     << " ssaoSetting=" << settings.ssao.asyncComputeEnabled
                                     << " cloudSetting=" << settings.cloud.asyncComputeEnabled << '\n');
    }
    if (ssaoAsyncCompute) {
        const RgPassHandle ssaoHandle = m_ssaoPass->addGraphPasses(m_renderGraph, ctx, settings.ssao, targets,
                                                                   ssaoResources, postGBufferDependency, true);
        if (!ssaoHandle.isValid()) {
            return failGraphSetup(__LINE__);
        }
        ssaoGraphAdded = true;
    }

    if (shadowEnabled) {
        graphTail = m_shadowPass->addGraphPasses(m_renderGraph, shadowResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
    }

    if (clusteredLightingActive) {
        graphTail = m_localShadowPass->addGraphPasses(m_renderGraph, localShadowResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
    }

    // The shared Cloud inputs use concurrent graphics/compute image sharing,
    // so this independent compute submission may overlap deferred lighting
    // without forcing read-only queue-family ownership transfers. Downstream
    // cloud consumers are ordered by their read of the Cloud output.
    if (cloudAsyncCompute) {
        CloudPass::GraphResources cloudResources;
        cloudResources.depth = depth;
        cloudResources.skyCapture = skyCapture;
        cloudResources.noise = skyNoise;
        cloudResources.historyPrevious = historyCloudPrevious;
        cloudResources.cloud = cloud;
        const RgPassHandle cloudHandle = m_cloudPass->addGraphPass(m_renderGraph, ctx, settings, targets,
                                                                   cloudResources, postGBufferDependency, true);
        if (!cloudHandle.isValid()) {
            return failGraphSetup(__LINE__);
        }
        cloudGraphPrepared = true;
        cloudGraphAdded = true;
    }

    if (ssaoEnabled && !ssaoGraphAdded) {
        graphTail = m_ssaoPass->addGraphPasses(m_renderGraph, ctx, settings.ssao, targets, ssaoResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
    }

    if (clusteredLightingActive) {
        graphTail = m_clusteredLightingPass->addGraphPasses(m_renderGraph, clusteredLightingResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
    }

    graphTail =
        m_reflectionProbeCapturePass->addGraphPasses(m_renderGraph, reflectionProbeCaptureResources, ctx, graphTail);
    if (!graphTail.isValid()) {
        return failGraphSetup(__LINE__);
    }
    reflectionProbeCaptureGraphPrepared = true;
    graphTail = m_reflectionProbeGridPass->addGraphPasses(m_renderGraph, reflectionProbeGridResources, graphTail);
    if (!graphTail.isValid()) {
        return failGraphSetup(__LINE__);
    }
    reflectionProbeGridGraphPrepared = true;

    RgTextureHandle rtgiDiffuseTexture = albedo;
    DeferredLightingPass::RtgiDiffuseEncoding rtgiDiffuseEncoding = DeferredLightingPass::RtgiDiffuseEncoding::Disabled;
    float rtgiRadianceScale = 1.0f;
    if (rtgiEnabled) {
        RtgiTracePass::GraphResources rtgiResources;
        rtgiResources.depth = depth;
        rtgiResources.normalAo = normalAo;
        rtgiResources.materialAux = materialAux;
        rtgiResources.voxelLight = voxelLight;
        rtgiResources.blueNoise = skyNoise;
        rtgiResources.terrainAlbedo = terrainAlbedo;
        rtgiResources.terrainNormal = terrainNormal;
        rtgiResources.terrainSpecular = terrainSpecular;
        rtgiResources.grassColormap = grassColormap;
        rtgiResources.foliageColormap = foliageColormap;
        rtgiResources.skyCapture = skyCapture;
        rtgiResources.diffuseRadianceHitDistance = rtgiRawDiffuse;
        rtgiResources.validation = rtgiValidation;

        RtgiTracePass::LightingResources rtgiLighting;
        rtgiLighting.bindGroupLayout = m_clusteredLightingPass->consumerBindGroupLayout();
        rtgiLighting.bindGroup = clusteredLightingResources.consumerBindGroup;
        rtgiLighting.lights = clusteredLightingResources.lights;
        rtgiLighting.worldCells = clusteredLightingResources.worldCells;
        rtgiLighting.worldIndices = clusteredLightingResources.worldIndices;
        rtgiLighting.worldHeader = clusteredLightingResources.worldHeader;
        rtgiLighting.localShadowMetadata = localShadowResources.metadata;
        rtgiLighting.localShadowSpotAtlas = localShadowResources.spotAtlas;
        rtgiLighting.localShadowPointCubeArray = localShadowResources.pointCubeArray;

        RtgiTracePass::Settings traceSettings;
        traceSettings.maxRayDistance = settings.rtgi.maxRayDistance;
        traceSettings.maxShadowRayDistance = settings.rtgi.maxShadowRayDistance;
        traceSettings.minimumRayOriginBias = settings.rtgi.minimumRayOriginBias;
        traceSettings.instanceMask = renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::GiOpaque) |
                                     renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::GiCutout);
        traceSettings.shadowInstanceMask =
            renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::ShadowCaster);
        traceSettings.temporalSamplingEnabled = (nrdEnabled || rtgiReferenceSampling) && !rtgiTraceInspection;
        traceSettings.temporalSampleIndex = m_rtgiTemporalSampleIndex;
        traceSettings.referenceSamplingEnabled = rtgiReferenceSampling;
        traceSettings.checkerboardEnabled = nrdCheckerboard;
        traceSettings.checkerboardMode = renderer::contracts::RtgiCheckerboardMode::Black;
        traceSettings.checkerboardFrameIndex = nrdFrameIndex;
        traceSettings.useJitteredProjection = usesTemporalProjectionJitter(settings.upscale.type, settings.taa.enabled);
        traceSettings.terrainNormalMapsEnabled =
            settings.blockMaterialMaps.enabled && settings.blockMaterialMaps.normalMapsEnabled;
        traceSettings.terrainSpecularMapsEnabled =
            settings.blockMaterialMaps.enabled && settings.blockMaterialMaps.specularMapsEnabled;
        // Deferred sunlight uses this artistic 64x irradiance scale. Apply it
        // to the secondary celestial bounce so RTGI is visible at the same
        // scene-referred energy scale as direct lighting.
        traceSettings.celestialRadianceScale = settings.postProcess.directSunStrength * 64.0f;
        graphTail =
            m_rtgiTracePass->addGraphPass(m_renderGraph, ctx, traceSettings, rtgiResources, rtgiLighting, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
        rtgiTraceGraphPrepared = true;
        if (captureRtgiValidation) {
            const uint32_t validationWidth = ctx.temporalExtents.renderExtent.width;
            const uint32_t validationHeight = ctx.temporalExtents.renderExtent.height;
            RenderGraphPassBuilder rawValidationCopy = m_renderGraph.addPass(
                {"RTGI.RawDiffuseValidationCopy", RgPassType::Copy, RhiQueueType::Graphics,
                 /*threadSafeRecord=*/true});
            rawValidationCopy.dependsOn(graphTail)
                .readTexture(rtgiRawDiffuse, RhiResourceState::TransferSrc)
                .writeTexture(rtgiRawValidationOutput, RhiResourceState::TransferDst)
                .setExecute([rtgiRawDiffuse, rtgiRawValidationOutput, validationWidth,
                             validationHeight](RgPassContext& pass) {
                    RhiTextureCopy copy;
                    copy.src = pass.texture(rtgiRawDiffuse);
                    copy.dst = pass.texture(rtgiRawValidationOutput);
                    copy.extent = {validationWidth, validationHeight, 1u};
                    pass.commandList().copyTexture(copy);
                    return true;
                });
            graphTail = rawValidationCopy.handle();
        }
        rtgiDiffuseTexture = rtgiRawDiffuse;
        rtgiDiffuseEncoding = DeferredLightingPass::RtgiDiffuseEncoding::LinearRgb;
        // The raw trace target and Scene HDR use the same pre-exposed domain.
        rtgiRadianceScale = 1.0f;

#if defined(MECRAFT_ENABLE_NRD)
        if (nrdEnabled) {
            RtgiSignalPackPass::Settings packSettings;
            packSettings.reblurHitDistance.constantScale = settings.nrd.reblurHitDistanceConstantScale;
            packSettings.reblurHitDistance.viewZScale = settings.nrd.reblurHitDistanceViewZScale;
            packSettings.reblurHitDistance.roughnessScale = settings.nrd.reblurHitDistanceRoughnessScale;
            packSettings.diffuseRoughness = 1.0f;
            packSettings.useJitteredProjection = traceSettings.useJitteredProjection;
            packSettings.method = settings.nrd.method == NrdDiffuseMethod::Relax ? RtgiSignalPackPass::Method::Relax
                                                                                 : RtgiSignalPackPass::Method::Reblur;
            packSettings.checkerboardEnabled = nrdCheckerboard;
            packSettings.checkerboardMode = renderer::contracts::RtgiCheckerboardMode::Black;
            packSettings.checkerboardFrameIndex = nrdFrameIndex;
            RtgiSignalPackPass::GraphResources packResources;
            packResources.rawDiffuseRadianceHitDistance = rtgiRawDiffuse;
            packResources.depth = depth;
            packResources.packedDiffuseRadianceHitDistance = rtgiPackedDiffuse;
            packResources.validation = rtgiValidation;
            graphTail = m_rtgiSignalPackPass->addGraphPass(m_renderGraph, ctx, packSettings, packResources, graphTail);
            if (!graphTail.isValid()) {
                return failGraphSetup(__LINE__);
            }

            NrdGuidePrepPass::Settings guideSettings;
            guideSettings.denoisingRange = settings.nrd.denoisingRange;
            guideSettings.historyValid = !m_nrdClearHistory && !nrdTemporalReset;
            guideSettings.useJitteredProjection = traceSettings.useJitteredProjection;
            guideSettings.useVoxelGeometricNormal = m_shared->terrain != nullptr;
            guideSettings.writeLeakageGuides = captureRtgiValidation;
            NrdGuidePrepPass::GraphResources guideResources;
            guideResources.depth = depth;
            guideResources.normalAo = normalAo;
            guideResources.material = material;
            guideResources.velocity = velocity;
            guideResources.perObjectVelocity = perObjectVelocity;
            guideResources.motion = nrdMotion;
            guideResources.normalRoughness = nrdNormalRoughness;
            guideResources.viewZ = nrdViewZ;
            guideResources.reprojectionCoverage = nrdReprojectionCoverage;
            if (captureRtgiValidation) {
                guideResources.leakageNormal = rtgiLeakageNormalValidationOutput;
                guideResources.leakageViewZ = rtgiLeakageViewZValidationOutput;
            }
            graphTail = m_nrdGuidePrepPass->addGraphPass(m_renderGraph, ctx, guideSettings, guideResources, graphTail);
            if (!graphTail.isValid()) {
                return failGraphSetup(__LINE__);
            }

            // NRD deliberately skips pixels beyond denoisingRange. Define
            // those pixels as zero indirect radiance before every dispatch so
            // sky silhouettes cannot expose aliased transient texture data.
            const int nrdOutputWidth = static_cast<int>(ctx.temporalExtents.renderExtent.width);
            const int nrdOutputHeight = static_cast<int>(ctx.temporalExtents.renderExtent.height);
            RenderGraphPassBuilder nrdOutputInit =
                m_renderGraph.addPass({"NRD.OutputInit", RgPassType::Graphics, RhiQueueType::Graphics,
                                       /*threadSafeRecord=*/true});
            nrdOutputInit.dependsOn(graphTail)
                .writeTexture(nrdOutputDiffuse, RhiResourceState::RenderTarget)
                .setExecute([nrdOutputDiffuse, nrdOutputWidth, nrdOutputHeight](RgPassContext& pass) {
                    RhiColorAttachment attachment;
                    setClearAttachment(attachment, pass.textureView(nrdOutputDiffuse), 0.0f, 0.0f, 0.0f, 0.0f);
                    clearColorAttachments(pass.commandList(), "NRD.OutputInit", nrdOutputWidth, nrdOutputHeight,
                                          &attachment, 1u);
                    return true;
                });
            graphTail = nrdOutputInit.handle();

            renderer::nrd::NrdExternalResources externalResources;
            if (!externalResources.bind(::nrd::ResourceType::IN_MV, nrdMotion) ||
                !externalResources.bind(::nrd::ResourceType::IN_NORMAL_ROUGHNESS, nrdNormalRoughness) ||
                !externalResources.bind(::nrd::ResourceType::IN_VIEWZ, nrdViewZ) ||
                !externalResources.bind(::nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST, rtgiPackedDiffuse) ||
                !externalResources.bind(::nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST, nrdOutputDiffuse) ||
                !externalResources.bind(::nrd::ResourceType::OUT_VALIDATION, nrdValidation)) {
                return failGraphSetup(__LINE__);
            }

            ::nrd::CommonSettings commonSettings{};
            const TemporalExtent extent = ctx.temporalExtents.renderExtent;
            copyNrdMatrix(nrdViewToClipMatrix(ctx.camera.projection), commonSettings.viewToClipMatrix);
            copyNrdMatrix(nrdViewToClipMatrix(ctx.prevCamera.projection), commonSettings.viewToClipMatrixPrev);
            copyNrdMatrix(ctx.camera.view, commonSettings.worldToViewMatrix);
            copyNrdMatrix(ctx.prevCamera.view, commonSettings.worldToViewMatrixPrev);
            commonSettings.resourceSize[0] = static_cast<uint16_t>(extent.width);
            commonSettings.resourceSize[1] = static_cast<uint16_t>(extent.height);
            commonSettings.resourceSizePrev[0] = static_cast<uint16_t>(extent.width);
            commonSettings.resourceSizePrev[1] = static_cast<uint16_t>(extent.height);
            commonSettings.rectSize[0] = static_cast<uint16_t>(extent.width);
            commonSettings.rectSize[1] = static_cast<uint16_t>(extent.height);
            commonSettings.rectSizePrev[0] = static_cast<uint16_t>(extent.width);
            commonSettings.rectSizePrev[1] = static_cast<uint16_t>(extent.height);
            commonSettings.motionVectorScale[0] = 1.0f;
            commonSettings.motionVectorScale[1] = 1.0f;
            // The guide publishes 2.5D screen-space motion: xy is previous
            // minus current texture UV and z is previous positive view depth
            // minus current positive view depth, sourced from per-object
            // motion for dynamic objects and camera reprojection otherwise.
            commonSettings.motionVectorScale[2] = 1.0f;
            const glm::vec2 cameraJitter = nrdCameraJitterPixels(ctx.jitter);
            const glm::vec2 previousCameraJitter = nrdCameraJitterPixels(ctx.previousJitter);
            commonSettings.cameraJitter[0] = cameraJitter.x;
            commonSettings.cameraJitter[1] = cameraJitter.y;
            commonSettings.cameraJitterPrev[0] = previousCameraJitter.x;
            commonSettings.cameraJitterPrev[1] = previousCameraJitter.y;
            commonSettings.viewZScale = 1.0f;
            commonSettings.timeDeltaBetweenFrames = std::max(ctx.deltaTime * 1000.0f, 0.0f);
            commonSettings.denoisingRange = settings.nrd.denoisingRange;
            commonSettings.disocclusionThreshold = settings.nrd.disocclusionThreshold;
            commonSettings.disocclusionThresholdAlternate = settings.nrd.disocclusionThresholdAlternate;
            commonSettings.isHistoryConfidenceAvailable = false;
            commonSettings.enableValidation = isNrdValidationView(settings.debug.viewMode);
            commonSettings.frameIndex = nrdFrameIndex;
            commonSettings.accumulationMode = m_nrdClearHistory  ? ::nrd::AccumulationMode::CLEAR_AND_RESTART
                                              : nrdTemporalReset ? ::nrd::AccumulationMode::RESTART
                                                                 : ::nrd::AccumulationMode::CONTINUE;

            renderer::nrd::NrdDiffuseSettings methodSettings;
            if (settings.nrd.method == NrdDiffuseMethod::Relax) {
                // Preserve RELAX's default energy response. Its anti-firefly
                // filter causes a stable negative luminance bias for this
                // bounded one-sample diffuse signal.
                ::nrd::RelaxSettings relaxSettings{};
                relaxSettings.atrousIterationNum = static_cast<uint32_t>(settings.nrd.relaxAtrousIterations);
                // Raw RTGI contains incident diffuse radiance before the
                // primary material response. Collapse guide IDs 0..3 so
                // primary roughness, SSS, and emission cannot split history.
                relaxSettings.minMaterialForDiffuse = 4.0f;
                relaxSettings.enableAntiFirefly = false;
                relaxSettings.diffuseMaxAccumulatedFrameNum = nrdAccumulationFrameCount(
                    ::nrd::RELAX_DEFAULT_ACCUMULATION_TIME, ctx.deltaTime, ::nrd::RELAX_MAX_HISTORY_FRAME_NUM);
                relaxSettings.diffuseMaxFastAccumulatedFrameNum =
                    nrdFastAccumulationFrameCount(ctx.deltaTime, relaxSettings.diffuseMaxAccumulatedFrameNum);
                methodSettings = relaxSettings;
            } else {
                ::nrd::ReblurSettings reblurSettings{};
                reblurSettings.hitDistanceParameters.A = settings.nrd.reblurHitDistanceConstantScale;
                reblurSettings.hitDistanceParameters.B = settings.nrd.reblurHitDistanceViewZScale;
                reblurSettings.hitDistanceParameters.C = settings.nrd.reblurHitDistanceRoughnessScale;
                reblurSettings.minMaterialForDiffuse = 4.0f;
                reblurSettings.enableAntiFirefly = true;
                reblurSettings.maxAccumulatedFrameNum = nrdAccumulationFrameCount(
                    ::nrd::REBLUR_DEFAULT_ACCUMULATION_TIME, ctx.deltaTime, ::nrd::REBLUR_MAX_HISTORY_FRAME_NUM);
                reblurSettings.maxFastAccumulatedFrameNum =
                    nrdFastAccumulationFrameCount(ctx.deltaTime, reblurSettings.maxAccumulatedFrameNum);
                // RtgiTracePass and RtgiSignalPackPass pack and trace the same BLACK field
                // parity as NRD's diffuse checkerboard (CheckerboardMode::BLACK -> field 0).
                reblurSettings.checkerboardMode =
                    nrdCheckerboard ? ::nrd::CheckerboardMode::BLACK : ::nrd::CheckerboardMode::OFF;
                methodSettings = reblurSettings;
            }
            const renderer::nrd::NrdGraphDispatchResult nrdDispatch = m_nrdBridge->addGraphDispatches(
                m_renderGraph, commonSettings, methodSettings, externalResources, graphTail, ctx.debugService);
            if (!nrdDispatch.succeeded()) {
                const std::optional<std::string_view> stableError =
                    renderer::nrd::nrdBridgeErrorStableId(nrdDispatch.error);
                MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] NRD dispatch setup failed: "
                                             << (stableError.has_value() ? *stableError : std::string_view("Invalid"))
                                             << '\n');
                return failGraphSetup(__LINE__);
            }
            graphTail = nrdDispatch.lastPass;
            if (captureRtgiValidation) {
                const uint32_t validationWidth = ctx.temporalExtents.renderExtent.width;
                const uint32_t validationHeight = ctx.temporalExtents.renderExtent.height;
                RenderGraphPassBuilder nrdValidationCopy = m_renderGraph.addPass(
                    {"NRD.DiffuseValidationCopy", RgPassType::Copy, RhiQueueType::Graphics,
                     /*threadSafeRecord=*/true});
                nrdValidationCopy.dependsOn(graphTail)
                    .readTexture(nrdOutputDiffuse, RhiResourceState::TransferSrc)
                    .writeTexture(nrdDiffuseValidationOutput, RhiResourceState::TransferDst)
                    .setExecute([nrdOutputDiffuse, nrdDiffuseValidationOutput, validationWidth,
                                 validationHeight](RgPassContext& pass) {
                        RhiTextureCopy copy;
                        copy.src = pass.texture(nrdOutputDiffuse);
                        copy.dst = pass.texture(nrdDiffuseValidationOutput);
                        copy.extent = {validationWidth, validationHeight, 1u};
                        pass.commandList().copyTexture(copy);
                        return true;
                    });
                graphTail = nrdValidationCopy.handle();
            }
            rtgiDiffuseTexture = nrdOutputDiffuse;
            rtgiDiffuseEncoding = settings.nrd.method == NrdDiffuseMethod::Reblur
                                      ? DeferredLightingPass::RtgiDiffuseEncoding::ReblurYCoCg
                                      : DeferredLightingPass::RtgiDiffuseEncoding::LinearRgb;
            // NRD consumes and returns scene-referred radiance, so restore the
            // current Scene HDR pre-exposure at composite.
            rtgiRadianceScale = ctx.preExposure;
        }
#endif
    }

    RenderGraphPassBuilder sceneLightingCopy = m_renderGraph.addPass(
        {"Deferred.SceneLightingCopy", RgPassType::Copy, RhiQueueType::Graphics, /*threadSafeRecord=*/true});
    sceneLightingCopy.dependsOn(graphTail)
        .readTexture(sceneCaptureColor, RhiResourceState::TransferSrc)
        .writeTexture(sceneLighting, RhiResourceState::TransferDst)
        .setExecute([&](RgPassContext& pass) {
            RhiTextureBlit blit;
            blit.src = ctx.sceneCaptureColorTexture;
            blit.dst = targets.sceneLightingTextureHandle();
            pass.commandList().blitTexture(blit);
            return true;
        });
    graphTail = sceneLightingCopy.handle();

    const RgTextureHandle lightingSsao = ssaoTemporalEnabled ? ssaoResources.temporal : ssaoResources.filtered;
    m_lightingPass->setHeldBlockLightValue(m_heldBlockLightValue);
    RenderGraphPassBuilder lighting =
        m_renderGraph.addPass({"Deferred.Lighting", RgPassType::Graphics, RhiQueueType::Graphics,
                               /*threadSafeRecord=*/true});
    lighting.dependsOn(graphTail)
        .readTexture(albedo, RhiResourceState::ShaderRead)
        .readTexture(normalAo, RhiResourceState::ShaderRead)
        .readTexture(voxelLight, RhiResourceState::ShaderRead)
        .readTexture(material, RhiResourceState::ShaderRead)
        .readTexture(materialAux, RhiResourceState::ShaderRead)
        .readTexture(f0Metallic, RhiResourceState::ShaderRead)
        .readTexture(depth, RhiResourceState::DepthRead)
        .readTexture(lightmapDay, RhiResourceState::ShaderRead)
        .readTexture(lightmapNight, RhiResourceState::ShaderRead)
        .readTexture(lightingSsao, RhiResourceState::ShaderRead)
        .readTexture(skyCapture, RhiResourceState::ShaderRead)
        .readTexture(skyNoise, RhiResourceState::ShaderRead)
        .readTexture(atmosphereLut, RhiResourceState::ShaderRead)
        .readTexture(shadowResources.depthOpaque, RhiResourceState::DepthRead)
        .readTexture(shadowResources.depthAll, RhiResourceState::DepthRead)
        .readTexture(shadowResources.color0, RhiResourceState::ShaderRead)
        .readTexture(shadowResources.color1, RhiResourceState::ShaderRead)
        .readTexture(rippleNormal, RhiResourceState::ShaderRead)
        .readWriteTexture(sceneLighting, RhiResourceState::RenderTarget);
    if (rtgiDiffuseEncoding != DeferredLightingPass::RtgiDiffuseEncoding::Disabled) {
        lighting.readTexture(rtgiDiffuseTexture, RhiResourceState::ShaderRead);
    }
    lighting.setExecute([&, rtgiDiffuseTexture, rtgiDiffuseEncoding, rtgiRadianceScale](RgPassContext& pass) {
        return m_lightingPass->execute(pass.commandList(), ctx, settings, targets, pass.textureView(rtgiDiffuseTexture),
                                       rtgiDiffuseEncoding, rtgiRadianceScale,
                                       clusteredLightingResources.consumerBindGroup,
                                       clusteredLightingResources.activeLightCount, clusteredLightingResources.grid);
    });
    if (clusteredLightingActive) {
        lighting.readBuffer(clusteredLightingResources.lights, RhiResourceState::StorageBuffer)
            .readBuffer(clusteredLightingResources.records, RhiResourceState::StorageBuffer)
            .readBuffer(clusteredLightingResources.compactIndices, RhiResourceState::StorageBuffer)
            .readBuffer(clusteredLightingResources.stats, RhiResourceState::StorageBuffer)
            .readBuffer(clusteredLightingResources.worldCells, RhiResourceState::StorageBuffer)
            .readBuffer(clusteredLightingResources.worldIndices, RhiResourceState::StorageBuffer)
            .readBuffer(clusteredLightingResources.worldHeader, RhiResourceState::StorageBuffer)
            .readBuffer(localShadowResources.metadata, RhiResourceState::StorageBuffer)
            .readTexture(localShadowResources.spotAtlas, RhiResourceState::DepthRead)
            .readTexture(localShadowResources.pointCubeArray, RhiResourceState::DepthRead);
    }
    graphTail = lighting.handle();

    if (ssgiEnabled) {
        SsgiPass::GraphResources ssgiResources;
        ssgiResources.sceneLighting = sceneLighting;
        ssgiResources.albedo = albedo;
        ssgiResources.normalAo = normalAo;
        ssgiResources.materialAux = materialAux;
        ssgiResources.depth = depth;
        ssgiResources.noise = skyNoise;
        ssgiResources.halfRes = ssgiHalfRes;
        ssgiResources.output = ssgi;
        ssgiResources.denoise = {ssgiDenoise0, ssgiDenoise1};
        ssgiResources.velocity = velocity;
        ssgiResources.historyDepthPrevious = historyDepthPrevious;
        ssgiResources.historyPrevious = ssgiHistoryPrevious;
        ssgiResources.momentsHistoryPrevious = ssgiMomentsHistoryPrevious;
        ssgiResources.temporal = ssgiTemporal;
        ssgiResources.temporalMoments = ssgiTemporalMoments;
        ssgiResources.historyCurrent = ssgiHistoryCurrent;
        ssgiResources.momentsHistoryCurrent = ssgiMomentsHistoryCurrent;
        graphTail = m_ssgiPass->addGraphPasses(m_renderGraph, ctx, settings, targets, ssgiResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
    }

    if (settings.debug.deferredLightDebugMode <= 0) {
        ReflectionPass::GraphResources reflectionResources;
        reflectionResources.sceneLighting = sceneLighting;
        reflectionResources.albedo = albedo;
        reflectionResources.depth = depth;
        reflectionResources.normalAo = normalAo;
        reflectionResources.material = material;
        reflectionResources.materialAux = materialAux;
        reflectionResources.f0Metallic = f0Metallic;
        reflectionResources.skyCapture = skyCapture;
        reflectionResources.skySpecularPrefilter = skyIblResources.consumerSpecularPrefilter;
        reflectionResources.skyDfgLut = skyIblResources.dfgLut;
        reflectionResources.probeSpecularPrefilter = reflectionProbeGridResources.prefilteredCubeArray;
        reflectionResources.probes = reflectionProbeGridResources.probes;
        reflectionResources.probeGridMetadata = reflectionProbeGridResources.metadata;
        reflectionResources.probeGridCells = reflectionProbeGridResources.cells;
        reflectionResources.probeGridIndices = reflectionProbeGridResources.indices;
        reflectionResources.voxelLight = voxelLight;
        reflectionResources.reflection = reflection;
        reflectionResources.scratch = reflectionScratch;
        reflectionResources.historyPrevious = historyReflectionPrevious;
        reflectionResources.velocity = velocity;
        graphTail =
            m_reflectionPass->addGraphPasses(m_renderGraph, ctx, settings, targets, reflectionResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }

        if (!cloudGraphAdded) {
            CloudPass::GraphResources cloudResources;
            cloudResources.depth = depth;
            cloudResources.skyCapture = skyCapture;
            cloudResources.noise = skyNoise;
            cloudResources.historyPrevious = historyCloudPrevious;
            cloudResources.cloud = cloud;
            graphTail = m_cloudPass->addGraphPass(m_renderGraph, ctx, settings, targets, cloudResources, graphTail);
            if (!graphTail.isValid()) {
                return failGraphSetup(__LINE__);
            }
            cloudGraphPrepared = true;
        }
    }

    if (settings.debug.deferredLightDebugMode <= 0) {
        SceneCompositePass::GraphResources sceneCompositeResources;
        sceneCompositeResources.sceneLighting = sceneLighting;
        sceneCompositeResources.reflection = reflection;
        sceneCompositeResources.cloud = cloud;
        sceneCompositeResources.depth = depth;
        sceneCompositeResources.normalAo = normalAo;
        sceneCompositeResources.material = material;
        sceneCompositeResources.materialAux = materialAux;
        sceneCompositeResources.skyCapture = skyCapture;
        sceneCompositeResources.albedo = albedo;
        sceneCompositeResources.ssgi = ssgi;
        sceneCompositeResources.output = sceneComposite;
        sceneCompositeResources.reactiveMask = reactiveMask;
        sceneCompositeResources.transparencyMask = transparencyMask;
        graphTail = m_sceneCompositePass->addGraphPasses(m_renderGraph, ctx, settings, targets, sceneCompositeResources,
                                                         graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }

        RenderGraphPassBuilder sceneCompositeCopies = m_renderGraph.addPass(
            {"Deferred.SceneCompositeCopies", RgPassType::Copy, RhiQueueType::Graphics, /*threadSafeRecord=*/true});
        sceneCompositeCopies.dependsOn(graphTail)
            .readTexture(sceneComposite, RhiResourceState::TransferSrc)
            .readTexture(depth, RhiResourceState::TransferSrc)
            .writeTexture(transparentComposite, RhiResourceState::TransferDst)
            .writeTexture(sceneResolved, RhiResourceState::TransferDst)
            .writeTexture(transparentCompositeDepth, RhiResourceState::TransferDst)
            .setExecute([&](RgPassContext& pass) {
                RhiTextureBlit transparentBlit;
                transparentBlit.src = targets.sceneCompositeTextureHandle();
                transparentBlit.dst = targets.transparentCompositeTextureHandle();
                pass.commandList().blitTexture(transparentBlit);

                RhiTextureBlit resolvedBlit;
                resolvedBlit.src = targets.sceneCompositeTextureHandle();
                resolvedBlit.dst = targets.sceneResolvedTextureHandle();
                pass.commandList().blitTexture(resolvedBlit);

                RhiTextureBlit depthBlit;
                depthBlit.src = targets.depthTextureHandle();
                depthBlit.dst = targets.transparentCompositeDepthTextureHandle();
                pass.commandList().blitTexture(depthBlit);
                return true;
            });
        graphTail = sceneCompositeCopies.handle();

        if (settings.debug.reflectionDebugMode <= 0) {
            // Produce this frame's volumetric field before transparent layers.
            // Jittered water is composited after the opaque volumetric result;
            // the non-jittered path keeps its post-temporal water ordering.
            VolumetricPass::GraphResources volumetricResources;
            volumetricResources.depth = depth;
            volumetricResources.skyCapture = skyCapture;
            volumetricResources.noise = skyNoise;
            volumetricResources.atmosphereLut = atmosphereLut;
            volumetricResources.shadowDepthOpaque = shadowResources.depthOpaque;
            volumetricResources.shadowDepthAll = shadowResources.depthAll;
            volumetricResources.shadowColor0 = shadowResources.color0;
            volumetricResources.shadowColor1 = shadowResources.color1;
            volumetricResources.velocity = velocity;
            volumetricResources.historyDepthPrevious = historyDepthPrevious;
            volumetricResources.halfRes = halfRes;
            volumetricResources.historyPrevious = historyVolumetricPrevious;
            volumetricResources.historyCurrent = historyVolumetricCurrent;
            volumetricResources.sceneComposite = sceneComposite;
            volumetricResources.sceneResolved = sceneResolved;
            graphTail = m_volumetricPass->addGraphPreparationPasses(m_renderGraph, ctx, settings, targets,
                                                                    hasPreviousFrame, volumetricResources, graphTail);
            if (!graphTail.isValid()) {
                return failGraphSetup(__LINE__);
            }
            volumetricGraphPrepared = m_volumetricPass->graphFramePrepared();

            // Composite volumetric scattering over opaque geometry before the
            // jittered water pass. Water applies the same field only up to its
            // own surface, preserving opaque water coverage.
            const bool compositeBeforeTemporalWater =
                !externalGeometry && usesTemporalProjectionJitter(settings.upscale.type, settings.taa.enabled);
            if (compositeBeforeTemporalWater) {
                graphTail = m_volumetricPass->addGraphCompositePass(m_renderGraph, ctx, settings, targets,
                                                                    hasPreviousFrame, volumetricResources, graphTail);
                if (!graphTail.isValid()) {
                    return failGraphSetup(__LINE__);
                }

                RenderGraphPassBuilder volumetricSceneCopy = m_renderGraph.addPass(
                    {"Deferred.VolumetricSceneCopy", RgPassType::Copy, RhiQueueType::Graphics,
                     /*threadSafeRecord=*/true});
                volumetricSceneCopy.dependsOn(graphTail)
                    .readTexture(sceneResolved, RhiResourceState::TransferSrc)
                    .writeTexture(sceneComposite, RhiResourceState::TransferDst)
                    .writeTexture(transparentComposite, RhiResourceState::TransferDst)
                    .setExecute([&](RgPassContext& pass) {
                        RhiTextureBlit blit;
                        blit.src = targets.sceneResolvedTextureHandle();
                        blit.dst = targets.sceneCompositeTextureHandle();
                        pass.commandList().blitTexture(blit);
                        blit.dst = targets.transparentCompositeTextureHandle();
                        pass.commandList().blitTexture(blit);
                        return true;
                    });
                graphTail = volumetricSceneCopy.handle();
            }

            if (compositeBeforeTemporalWater) {
                RenderGraphPassBuilder water =
                    m_renderGraph.addPass({"Deferred.WaterPreTemporal", RgPassType::Graphics, RhiQueueType::Graphics});
                water.dependsOn(graphTail)
                    .readTexture(depth, RhiResourceState::DepthRead)
                    .readTexture(sceneResolved, RhiResourceState::ShaderRead)
                    .readTexture(skyCapture, RhiResourceState::ShaderRead)
                    .readTexture(reflection, RhiResourceState::ShaderRead)
                    .readTexture(atmosphereLut, RhiResourceState::ShaderRead)
                    .readTexture(halfRes, RhiResourceState::ShaderRead)
                    .readTexture(skyNoise, RhiResourceState::ShaderRead)
                    .readTexture(rippleNormal, RhiResourceState::ShaderRead)
                    .readWriteTexture(transparentComposite, RhiResourceState::RenderTarget)
                    .readWriteTexture(transparentCompositeDepth, RhiResourceState::DepthWrite)
                    .readWriteTexture(reactiveMask, RhiResourceState::RenderTarget)
                    .readWriteTexture(transparencyMask, RhiResourceState::RenderTarget)
                    .setExecute([&](RgPassContext& pass) {
                        const bool hasWater = m_transparentPassPlan.hasWater();
                        const bool succeeded = m_waterCompositePass->recordGraphPass(
                            ctx, settings, targets, m_deferredFrameActive, true, settings.transparent.compositeEnabled,
                            settings.transparent.waterEffectsEnabled, settings.weather.surfaceRipplesEnabled,
                            (settings.volumetric.lightEnabled ||
                             (settings.volumetric.fogEnabled && settings.volumetric.fogStrength > 0.001f)) &&
                                m_volumetricPass && m_volumetricPass->hasShaders(),
                            pass.commandList(), *m_shared->worldRenderBuffer, m_transparentBatch,
                            m_transparentPassPlan);
                        if (succeeded && hasWater && settings.transparent.waterEffectsEnabled) {
                            m_waterRenderedBeforeTemporal = true;
                        }
                        return succeeded;
                    });
                graphTail = water.handle();

                RenderGraphPassBuilder waterCopies = m_renderGraph.addPass(
                    {"Deferred.WaterPreTemporalCopies", RgPassType::Copy, RhiQueueType::Graphics});
                waterCopies.dependsOn(graphTail)
                    .readTexture(transparentComposite, RhiResourceState::TransferSrc)
                    .writeTexture(sceneComposite, RhiResourceState::TransferDst)
                    .writeTexture(sceneResolved, RhiResourceState::TransferDst)
                    .setExecute([&](RgPassContext& pass) {
                        // Without water draws the working buffer still equals the
                        // clean scene copies, so the writeback is a no-op.
                        if (!m_transparentPassPlan.hasWater()) {
                            return true;
                        }
                        RhiTextureBlit sceneBlit;
                        sceneBlit.src = targets.transparentCompositeTextureHandle();
                        sceneBlit.dst = targets.sceneCompositeTextureHandle();
                        pass.commandList().blitTexture(sceneBlit);

                        RhiTextureBlit resolvedBlit;
                        resolvedBlit.src = targets.transparentCompositeTextureHandle();
                        resolvedBlit.dst = targets.sceneResolvedTextureHandle();
                        pass.commandList().blitTexture(resolvedBlit);
                        return true;
                    });
                graphTail = waterCopies.handle();
            }

            if (externalTransparent) {
                RenderGraphPassBuilder transmissionPyramid =
                    m_renderGraph.addPass({"Deferred.TransmissionPyramid", RgPassType::Copy, RhiQueueType::Graphics});
                transmissionPyramid.dependsOn(graphTail)
                    .readTexture(sceneComposite, RhiResourceState::TransferSrc)
                    .writeTexture(transmissionSource, RhiResourceState::TransferDst)
                    .setExecute([&, transmissionSource, transmissionSourceMipLevels](RgPassContext& pass) {
                        RhiTextureBlit blit;
                        blit.src = targets.sceneCompositeTextureHandle();
                        blit.dst = pass.texture(transmissionSource);
                        pass.commandList().blitTexture(blit);
                        if (transmissionSourceMipLevels > 1u) {
                            pass.commandList().generateMipmaps(pass.texture(transmissionSource));
                        }
                        return true;
                    });
                graphTail = transmissionPyramid.handle();
            }

            RenderGraphPassBuilder genericTransparent =
                m_renderGraph.addPass({"Deferred.GenericTransparent", RgPassType::Graphics, RhiQueueType::Graphics});
            genericTransparent.dependsOn(graphTail)
                .readTexture(depth, RhiResourceState::DepthRead)
                .readTexture(skyCapture, RhiResourceState::ShaderRead)
                .readTexture(sceneComposite, RhiResourceState::ShaderRead)
                .readTexture(skyNoise, RhiResourceState::ShaderRead)
                .readTexture(atmosphereLut, RhiResourceState::ShaderRead)
                .readTexture(lightmapDay, RhiResourceState::ShaderRead)
                .readTexture(lightmapNight, RhiResourceState::ShaderRead)
                .readWriteTexture(transparentComposite, RhiResourceState::RenderTarget)
                .readWriteTexture(transparentCompositeDepth, RhiResourceState::DepthWrite)
                .readWriteTexture(reactiveMask, RhiResourceState::RenderTarget)
                .readWriteTexture(transparencyMask, RhiResourceState::RenderTarget)
                .setExecute([&, transmissionSource](RgPassContext& pass) {
                    return recordGenericTransparentPass(pass.commandList(), ctx,
                                                        externalTransparent ? pass.textureView(transmissionSource)
                                                                            : RhiTextureViewHandle{});
                });
            if (clusteredLightingActive) {
                genericTransparent.readBuffer(clusteredLightingResources.lights, RhiResourceState::StorageBuffer)
                    .readBuffer(clusteredLightingResources.records, RhiResourceState::StorageBuffer)
                    .readBuffer(clusteredLightingResources.compactIndices, RhiResourceState::StorageBuffer)
                    .readBuffer(clusteredLightingResources.stats, RhiResourceState::StorageBuffer)
                    .readBuffer(clusteredLightingResources.worldCells, RhiResourceState::StorageBuffer)
                    .readBuffer(clusteredLightingResources.worldIndices, RhiResourceState::StorageBuffer)
                    .readBuffer(clusteredLightingResources.worldHeader, RhiResourceState::StorageBuffer)
                    .readBuffer(localShadowResources.metadata, RhiResourceState::StorageBuffer)
                    .readTexture(localShadowResources.spotAtlas, RhiResourceState::DepthRead)
                    .readTexture(localShadowResources.pointCubeArray, RhiResourceState::DepthRead);
            }
            if (externalTransparent) {
                genericTransparent.readTexture(transmissionSource, RhiResourceState::ShaderRead);
            }
            graphTail = genericTransparent.handle();

            RenderGraphPassBuilder genericCopies =
                m_renderGraph.addPass({"Deferred.GenericTransparentCopies", RgPassType::Copy, RhiQueueType::Graphics});
            genericCopies.dependsOn(graphTail)
                .readTexture(transparentComposite, RhiResourceState::TransferSrc)
                .writeTexture(sceneComposite, RhiResourceState::TransferDst)
                .writeTexture(sceneResolved, RhiResourceState::TransferDst)
                .setExecute([&](RgPassContext& pass) {
                    // Mirrors recordGenericTransparentPass: no generic draws means
                    // the working buffer was untouched and needs no writeback.
                    if (!hasGenericTransparentGeometry()) {
                        return true;
                    }
                    RhiTextureBlit sceneBlit;
                    sceneBlit.src = targets.transparentCompositeTextureHandle();
                    sceneBlit.dst = targets.sceneCompositeTextureHandle();
                    pass.commandList().blitTexture(sceneBlit);

                    RhiTextureBlit resolvedBlit;
                    resolvedBlit.src = targets.transparentCompositeTextureHandle();
                    resolvedBlit.dst = targets.sceneResolvedTextureHandle();
                    pass.commandList().blitTexture(resolvedBlit);
                    return true;
                });
            graphTail = genericCopies.handle();

            RenderGraphPassBuilder particles =
                m_renderGraph.addPass({"Deferred.Particles", RgPassType::Graphics, RhiQueueType::Graphics});
            particles.dependsOn(graphTail)
                .readTexture(voxelLight, RhiResourceState::ShaderRead)
                .readTexture(depth, RhiResourceState::DepthRead)
                .readWriteTexture(sceneComposite, RhiResourceState::RenderTarget)
                .readWriteTexture(reactiveMask, RhiResourceState::RenderTarget)
                .readWriteTexture(transparencyMask, RhiResourceState::RenderTarget)
                .setExecute([&](RgPassContext& pass) { return recordParticlesPass(pass.commandList(), ctx); });
            graphTail = particles.handle();

            RenderGraphPassBuilder particleCopy =
                m_renderGraph.addPass({"Deferred.ParticlesCopy", RgPassType::Copy, RhiQueueType::Graphics});
            particleCopy.dependsOn(graphTail)
                .readTexture(sceneComposite, RhiResourceState::TransferSrc)
                .writeTexture(sceneResolved, RhiResourceState::TransferDst)
                .setExecute([&](RgPassContext& pass) {
                    // Particles draw into sceneComposite; when none were prepared
                    // this frame, sceneResolved is already identical to it.
                    if (!m_currentSettings.weather.particlesEnabled || m_shared->particleSystem == nullptr ||
                        !m_shared->particleSystem->hasPreparedVertices()) {
                        return true;
                    }
                    RhiTextureBlit blit;
                    blit.src = targets.sceneCompositeTextureHandle();
                    blit.dst = targets.sceneResolvedTextureHandle();
                    pass.commandList().blitTexture(blit);
                    return true;
                });
            graphTail = particleCopy.handle();

            if (m_velocityPass != nullptr) {
                RenderGraphPassBuilder transparentVelocity =
                    m_renderGraph.addPass({"Deferred.TransparentVelocity", RgPassType::Graphics, RhiQueueType::Graphics,
                                           /*threadSafeRecord=*/true});
                transparentVelocity.dependsOn(graphTail)
                    .readTexture(depth, RhiResourceState::DepthRead)
                    .readTexture(transparentCompositeDepth, RhiResourceState::DepthRead)
                    .readTexture(transparencyMask, RhiResourceState::ShaderRead)
                    .readWriteTexture(velocity, RhiResourceState::RenderTarget)
                    .setExecute([&](RgPassContext& pass) {
                        return m_velocityPass->executeTransparent(pass.commandList(), ctx, settings, targets);
                    });
                graphTail = transparentVelocity.handle();
            }

            if (!compositeBeforeTemporalWater) {
                graphTail = m_volumetricPass->addGraphCompositePass(m_renderGraph, ctx, settings, targets,
                                                                    hasPreviousFrame, volumetricResources, graphTail);
                if (!graphTail.isValid()) {
                    return failGraphSetup(__LINE__);
                }
            }
        }
    }

    if (settings.debug.deferredLightDebugMode <= 0 && settings.debug.reflectionDebugMode <= 0) {
        if (nativeTaaEnabled) {
            TemporalResolvePass::GraphResources taaResources;
            taaResources.sceneResolved = sceneResolved;
            taaResources.temporalCurrent = temporalCurrent;
            taaResources.historyPrevious = historyScenePrevious;
            taaResources.historyDepthPrevious = taaHistoryDepthPrevious;
            taaResources.velocity = velocity;
            taaResources.depth = depth;
            taaResources.transparentDepth = transparentCompositeDepth;
            taaResources.reactiveMask = reactiveMask;
            taaResources.transparencyMask = transparencyMask;
            taaResources.materialAux = materialAux;
            graphTail = m_taaPass->addGraphPasses(m_renderGraph, ctx, settings, targets, taaResources, graphTail);
            if (!graphTail.isValid()) {
                return failGraphSetup(__LINE__);
            }
        }

        if (motionBlurEnabled) {
            MotionBlurPass::GraphResources motionResources;
            motionResources.sceneResolved = sceneResolved;
            motionResources.temporalCurrent = temporalCurrent;
            motionResources.velocity = velocity;
            motionResources.depth = depth;
            graphTail =
                m_motionBlurPass->addGraphPasses(m_renderGraph, ctx, settings, targets, motionResources, graphTail);
            if (!graphTail.isValid()) {
                return failGraphSetup(__LINE__);
            }
        }

        if (dofEnabled) {
            DepthOfFieldPass::GraphResources dofResources;
            dofResources.sceneResolved = sceneResolved;
            dofResources.temporalCurrent = temporalCurrent;
            dofResources.depth = depth;
            dofResources.objectMaterialId = objectMaterialId;
            dofResources.firstPersonObjectId =
                m_shared != nullptr && m_shared->firstPersonHeldItemRenderer != nullptr
                    ? m_shared->firstPersonHeldItemRenderer->firstPersonObjectId()
                    : 0u;
            graphTail = m_dofPass->addGraphPasses(m_renderGraph, ctx, settings, targets, dofResources, graphTail);
            if (!graphTail.isValid()) {
                return failGraphSetup(__LINE__);
            }
        }
    }

    if (settings.debug.deferredLightDebugMode > 0) {
        RenderGraphPassBuilder lightingDebugCopy = m_renderGraph.addPass(
            {"Deferred.DebugLightingCopy", RgPassType::Copy, RhiQueueType::Graphics, /*threadSafeRecord=*/true});
        lightingDebugCopy.dependsOn(graphTail)
            .readTexture(sceneLighting, RhiResourceState::TransferSrc)
            .writeTexture(sceneComposite, RhiResourceState::TransferDst)
            .setExecute([&](RgPassContext& pass) {
                RhiTextureBlit blit;
                blit.src = targets.sceneLightingTextureHandle();
                blit.dst = targets.sceneCompositeTextureHandle();
                pass.commandList().blitTexture(blit);
                return true;
            });
        graphTail = lightingDebugCopy.handle();

        RenderGraphPassBuilder resolvedDebugCopy = m_renderGraph.addPass(
            {"Deferred.DebugResolvedCopy", RgPassType::Copy, RhiQueueType::Graphics, /*threadSafeRecord=*/true});
        resolvedDebugCopy.dependsOn(graphTail)
            .readTexture(sceneComposite, RhiResourceState::TransferSrc)
            .writeTexture(sceneResolved, RhiResourceState::TransferDst)
            .setExecute([&](RgPassContext& pass) {
                RhiTextureBlit blit;
                blit.src = targets.sceneCompositeTextureHandle();
                blit.dst = targets.sceneResolvedTextureHandle();
                pass.commandList().blitTexture(blit);
                return true;
            });
        graphTail = resolvedDebugCopy.handle();
    }

    const bool volumetricHistoryWrittenByGraph = volumetricGraphPrepared && m_volumetricPass->graphWritesHistory();
    const bool volumetricCurrentFrameAvailable = volumetricGraphPrepared;
    const bool taaTransparentDepthAvailable =
        settings.debug.deferredLightDebugMode <= 0 && settings.debug.reflectionDebugMode <= 0;
    RenderGraphPassBuilder historyCopy =
        m_renderGraph.addPass({"Deferred.HistoryCopy", RgPassType::Copy, RhiQueueType::Graphics,
                               /*threadSafeRecord=*/true});
    const RgTextureHandle sceneColorFinal = targets.sceneColorIndex() == 0 ? sceneResolved : temporalCurrent;
    historyCopy.dependsOn(graphTail)
        .readTexture(sceneColorFinal, RhiResourceState::TransferSrc)
        .readTexture(depth, RhiResourceState::TransferSrc)
        .readTexture(reflection, RhiResourceState::TransferSrc)
        .readTexture(cloud, RhiResourceState::TransferSrc)
        .writeTexture(historySceneCurrent, RhiResourceState::TransferDst)
        .writeTexture(historyDepthCurrent, RhiResourceState::TransferDst)
        .writeTexture(taaHistoryDepthCurrent, RhiResourceState::TransferDst)
        .writeTexture(historyReflectionCurrent, RhiResourceState::TransferDst)
        .writeTexture(historyCloudCurrent, RhiResourceState::TransferDst);
    if (taaTransparentDepthAvailable) {
        historyCopy.readTexture(transparentCompositeDepth, RhiResourceState::TransferSrc);
    }
    if (!volumetricHistoryWrittenByGraph) {
        historyCopy
            .readTexture(volumetricCurrentFrameAvailable ? halfRes : historyVolumetricPrevious,
                         RhiResourceState::TransferSrc)
            .writeTexture(historyVolumetricCurrent, RhiResourceState::TransferDst);
    }
    historyCopy.setExecute([&, volumetricHistoryWrittenByGraph, volumetricCurrentFrameAvailable,
                            taaTransparentDepthAvailable](RgPassContext& pass) {
        RhiTextureBlit sceneBlit;
        sceneBlit.src = targets.currentSceneColorTextureHandle();
        sceneBlit.dst = targets.historySceneTextureHandle();
        pass.commandList().blitTexture(sceneBlit);

        RhiTextureBlit depthBlit;
        depthBlit.src = targets.depthTextureHandle();
        depthBlit.dst = targets.historyDepthTextureHandle();
        pass.commandList().blitTexture(depthBlit);

        RhiTextureBlit taaDepthBlit;
        taaDepthBlit.src = taaTransparentDepthAvailable ? targets.transparentCompositeDepthTextureHandle()
                                                        : targets.depthTextureHandle();
        taaDepthBlit.dst = targets.taaHistoryDepthTextureHandle();
        pass.commandList().blitTexture(taaDepthBlit);

        RhiTextureBlit reflectionBlit;
        reflectionBlit.src = targets.reflectionTextureHandle();
        reflectionBlit.dst = targets.historyReflectionTextureHandle();
        pass.commandList().blitTexture(reflectionBlit);

        RhiTextureBlit cloudBlit;
        cloudBlit.src = targets.cloudTextureHandle();
        cloudBlit.dst = targets.historyCloudTextureHandle();
        pass.commandList().blitTexture(cloudBlit);

        if (!volumetricHistoryWrittenByGraph) {
            RhiTextureBlit volumetricBlit;
            volumetricBlit.src = volumetricCurrentFrameAvailable ? targets.halfResTextureHandle()
                                                                 : targets.historyVolumetricTexturePrevHandle();
            volumetricBlit.dst = targets.historyVolumetricTextureHandle();
            pass.commandList().blitTexture(volumetricBlit);
        }
        return true;
    });
    graphTail = historyCopy.handle();

    const bool debugViewActive = settings.debug.deferredLightDebugMode <= 0 &&
                                 settings.debug.reflectionDebugMode <= 0 && settings.debug.viewMode > 0 &&
                                 m_debugPass != nullptr;
    if (debugViewActive && nrdEnabled && !isNrdValidationView(settings.debug.viewMode)) {
        const int nrdValidationWidth = static_cast<int>(ctx.temporalExtents.renderExtent.width);
        const int nrdValidationHeight = static_cast<int>(ctx.temporalExtents.renderExtent.height);
        RenderGraphPassBuilder validationDescriptorInit =
            m_renderGraph.addPass({"NRD.ValidationDescriptorInit", RgPassType::Graphics, RhiQueueType::Graphics,
                                   /*threadSafeRecord=*/true});
        validationDescriptorInit.dependsOn(graphTail)
            .writeTexture(nrdValidation, RhiResourceState::RenderTarget)
            .setExecute([nrdValidation, nrdValidationWidth, nrdValidationHeight](RgPassContext& pass) {
                RhiColorAttachment attachment;
                setClearAttachment(attachment, pass.textureView(nrdValidation), 0.0f, 0.0f, 0.0f, 0.0f);
                clearColorAttachments(pass.commandList(), "NRD.ValidationDescriptorInit", nrdValidationWidth,
                                      nrdValidationHeight, &attachment, 1u);
                return true;
            });
        graphTail = validationDescriptorInit.handle();
    }
    if (debugViewActive) {
        RgTextureHandle debugGraphBinding13 = historyScenePrevious;
        if (settings.debug.viewMode == 19) {
            debugGraphBinding13 = historyDepthPrevious;
        } else if (settings.debug.viewMode == 21 || settings.debug.viewMode == 22 || settings.debug.viewMode == 34 ||
                   settings.debug.viewMode == 35) {
            debugGraphBinding13 = skyNoise;
        } else if (settings.debug.viewMode == 26 || settings.debug.viewMode == 27 || settings.debug.viewMode == 80) {
            debugGraphBinding13 = materialAux;
        }

        RgTextureHandle debugGraphBinding14 = reflection;
        if (settings.debug.viewMode == 28) {
            debugGraphBinding14 = historyReflectionPrevious;
        }
        RgTextureHandle debugGraphBinding15 = cloud;
        if (settings.debug.viewMode == 31 || settings.debug.viewMode == 79) {
            debugGraphBinding15 = targets.sceneColorIndex() == 0 ? sceneResolved : temporalCurrent;
        } else if (settings.debug.viewMode == 11 || settings.debug.viewMode == 78) {
            debugGraphBinding15 = sceneComposite;
        } else if (settings.debug.viewMode == 29) {
            debugGraphBinding15 = historyCloudPrevious;
        }

        DebugPass::GraphResources debugResources;
        debugResources.textures = {albedo,
                                   normalAo,
                                   voxelLight,
                                   material,
                                   depth,
                                   shadowResources.depthOpaque,
                                   ssaoResources.filtered,
                                   sceneLighting,
                                   transparentComposite,
                                   transparentCompositeDepth,
                                   halfRes,
                                   skyCapture,
                                   velocity,
                                   debugGraphBinding13,
                                   debugGraphBinding14,
                                   debugGraphBinding15,
                                   shadowResources.depthOpaque,
                                   temporalCurrent,
                                   ssgi.isValid() ? ssgi : sceneLighting,
                                   shadowResources.color0,
                                   shadowResources.color1,
                                   reactiveMask,
                                   transparencyMask,
                                   f0Metallic,
                                   objectMaterialId,
                                   rtgiRawDiffuse.isValid() ? rtgiRawDiffuse : sceneLighting,
                                   rtgiValidation.isValid() ? rtgiValidation : objectMaterialId,
                                   nrdMotion.isValid() ? nrdMotion : velocity,
                                   nrdNormalRoughness.isValid() ? nrdNormalRoughness : normalAo,
                                   nrdViewZ.isValid() ? nrdViewZ : depth,
                                   nrdOutputDiffuse.isValid() ? nrdOutputDiffuse : sceneLighting,
                                   nrdValidation.isValid() ? nrdValidation : sceneLighting,
                                   nrdReprojectionCoverage};
        debugResources.output = sceneCaptureColor;
        graphTail = m_debugPass->addGraphPass(m_renderGraph, ctx, settings, targets, debugResources, graphTail);
        if (!graphTail.isValid()) {
            return failGraphSetup(__LINE__);
        }
    } else {
        RenderGraphPassBuilder sceneOutput =
            m_renderGraph.addPass({"Deferred.SceneOutput", RgPassType::Copy, RhiQueueType::Graphics,
                                   /*threadSafeRecord=*/true});
        sceneOutput.dependsOn(graphTail)
            .readTexture(targets.sceneColorIndex() == 0 ? sceneResolved : temporalCurrent,
                         RhiResourceState::TransferSrc)
            .writeTexture(sceneCaptureColor, RhiResourceState::TransferDst)
            .setExecute([&](RgPassContext& pass) {
                RhiTextureBlit blit;
                blit.src = targets.currentSceneColorTextureHandle();
                blit.dst = ctx.sceneCaptureColorTexture;
                pass.commandList().blitTexture(blit);
                return true;
            });
        graphTail = sceneOutput.handle();
    }

    RenderGraphPassBuilder depthOutput =
        m_renderGraph.addPass({"Deferred.DepthOutput", RgPassType::Copy, RhiQueueType::Graphics,
                               /*threadSafeRecord=*/true});
    depthOutput.dependsOn(graphTail)
        .readTexture(depth, RhiResourceState::TransferSrc)
        .writeTexture(sceneCaptureDepth, RhiResourceState::TransferDst)
        .setExecute([&](RgPassContext& pass) {
            RhiTextureBlit blit;
            blit.src = targets.depthTextureHandle();
            blit.dst = ctx.sceneCaptureDepthTexture;
            pass.commandList().blitTexture(blit);
            return true;
        });
    graphTail = depthOutput.handle();

    const bool postWaterCandidate = !externalGeometry && settings.debug.deferredLightDebugMode <= 0 &&
                                    settings.debug.reflectionDebugMode <= 0 && settings.transparent.waterEffectsEnabled;
    if (postWaterCandidate) {
        // Post-temporal water only draws on the non-jittered path and samples
        // a fixed sceneResolved binding. When the ping-pong chain ended on the
        // other buffer, mirror it back so that binding stays valid. The chain
        // index itself must NOT change here: earlier passes already declared
        // their graph reads against the final index at build time, so a late
        // reset would desynchronize their recorded blits from the barrier
        // plan. Both buffers hold identical content after this copy.
        if (!usesTemporalProjectionJitter(settings.upscale.type, settings.taa.enabled) &&
            targets.sceneColorIndex() != 0) {
            RenderGraphPassBuilder normalize = m_renderGraph.addPass(
                {"Deferred.SceneColorNormalize", RgPassType::Copy, RhiQueueType::Graphics, /*threadSafeRecord=*/true});
            normalize.dependsOn(graphTail)
                .readTexture(temporalCurrent, RhiResourceState::TransferSrc)
                .writeTexture(sceneResolved, RhiResourceState::TransferDst)
                .setExecute([&](RgPassContext& pass) {
                    RhiTextureBlit blit;
                    blit.src = targets.temporalCurrentTextureHandle();
                    blit.dst = targets.sceneResolvedTextureHandle();
                    pass.commandList().blitTexture(blit);
                    return true;
                });
            graphTail = normalize.handle();
        }
        const bool postWaterComposite = m_deferredFrameActive && settings.transparent.compositeEnabled;
        if (postWaterComposite) {
            RenderGraphPassBuilder waterInput =
                m_renderGraph.addPass({"Deferred.WaterPostTemporalInput", RgPassType::Copy, RhiQueueType::Graphics});
            waterInput.dependsOn(graphTail)
                .readTexture(sceneResolved, RhiResourceState::TransferSrc)
                .readTexture(depth, RhiResourceState::TransferSrc)
                .writeTexture(transparentComposite, RhiResourceState::TransferDst)
                .writeTexture(transparentCompositeDepth, RhiResourceState::TransferDst)
                .setExecute([&](RgPassContext& pass) {
                    if (m_waterRenderedBeforeTemporal || !m_transparentPassPlan.hasWater()) {
                        return true;
                    }
                    RhiTextureBlit colorBlit;
                    colorBlit.src = targets.sceneResolvedTextureHandle();
                    colorBlit.dst = targets.transparentCompositeTextureHandle();
                    pass.commandList().blitTexture(colorBlit);

                    RhiTextureBlit depthBlit;
                    depthBlit.src = targets.depthTextureHandle();
                    depthBlit.dst = targets.transparentCompositeDepthTextureHandle();
                    pass.commandList().blitTexture(depthBlit);
                    return true;
                });
            graphTail = waterInput.handle();
        }

        RenderGraphPassBuilder postWater =
            m_renderGraph.addPass({"Deferred.WaterPostTemporal", RgPassType::Graphics, RhiQueueType::Graphics});
        postWater.dependsOn(graphTail)
            .readTexture(depth, RhiResourceState::DepthRead)
            .readTexture(sceneResolved, RhiResourceState::ShaderRead)
            .readTexture(skyCapture, RhiResourceState::ShaderRead)
            .readTexture(reflection, RhiResourceState::ShaderRead)
            .readTexture(atmosphereLut, RhiResourceState::ShaderRead)
            .readTexture(halfRes, RhiResourceState::ShaderRead)
            .readTexture(skyNoise, RhiResourceState::ShaderRead)
            .readTexture(rippleNormal, RhiResourceState::ShaderRead)
            .readWriteTexture(reactiveMask, RhiResourceState::RenderTarget)
            .readWriteTexture(transparencyMask, RhiResourceState::RenderTarget);
        if (postWaterComposite) {
            postWater.readWriteTexture(transparentComposite, RhiResourceState::RenderTarget)
                .readWriteTexture(transparentCompositeDepth, RhiResourceState::DepthWrite);
        } else {
            postWater.readWriteTexture(sceneCaptureColor, RhiResourceState::RenderTarget)
                .readWriteTexture(sceneCaptureDepth, RhiResourceState::DepthWrite);
        }
        postWater.setExecute([&, postWaterComposite](RgPassContext& pass) {
            if (m_waterRenderedBeforeTemporal) {
                return true;
            }
            const bool succeeded = m_waterCompositePass->recordGraphPass(
                ctx, settings, targets, m_deferredFrameActive, false, settings.transparent.compositeEnabled,
                settings.transparent.waterEffectsEnabled, settings.weather.surfaceRipplesEnabled,
                (settings.volumetric.lightEnabled ||
                 (settings.volumetric.fogEnabled && settings.volumetric.fogStrength > 0.001f)) &&
                    m_volumetricPass && m_volumetricPass->hasShaders(),
                pass.commandList(), *m_shared->worldRenderBuffer, m_transparentBatch, m_transparentPassPlan);
            if (succeeded && postWaterComposite && m_transparentPassPlan.hasWater()) {
                m_waterRenderedAfterTemporal = true;
            }
            return succeeded;
        });
        graphTail = postWater.handle();

        if (postWaterComposite) {
            RenderGraphPassBuilder waterOutput =
                m_renderGraph.addPass({"Deferred.WaterPostTemporalOutput", RgPassType::Copy, RhiQueueType::Graphics});
            waterOutput.dependsOn(graphTail)
                .readTexture(transparentComposite, RhiResourceState::TransferSrc)
                .writeTexture(sceneCaptureColor, RhiResourceState::TransferDst)
                .setExecute([&](RgPassContext& pass) {
                    if (!m_waterRenderedAfterTemporal) {
                        return true;
                    }
                    RhiTextureBlit blit;
                    blit.src = targets.transparentCompositeTextureHandle();
                    blit.dst = ctx.sceneCaptureColorTexture;
                    pass.commandList().blitTexture(blit);
                    return true;
                });
            graphTail = waterOutput.handle();
        }
    }

    const auto graphCompileStart = std::chrono::steady_clock::now();
    const RgCompileResult compiled = m_renderGraph.compile();
    const auto graphCompileEnd = std::chrono::steady_clock::now();
    if (!compiled.succeeded()) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] Render Graph compile failed: " << compiled.message << '\n');
        return failGraphSetup(__LINE__);
    }
    const GpuTimerCheckpoint timerCheckpoint =
        ctx.debugService != nullptr ? ctx.debugService->gpuTimerCheckpoint() : GpuTimerCheckpoint{};
    if (shadowEnabled) {
        m_shadowPass->beginGraphExecution();
    }
    const auto graphExecuteStart = std::chrono::steady_clock::now();
    const RgExecuteResult executed = m_renderGraph.execute(rhiDevice, *m_shared->commandListPool);
    const auto graphExecuteEnd = std::chrono::steady_clock::now();
    const auto toMilliseconds = [](const auto begin, const auto end) {
        return std::chrono::duration<double, std::milli>(end - begin).count();
    };
    m_graphCpuBuildMs = toMilliseconds(graphBuildStart, graphCompileStart);
    m_graphCpuCompileMs = toMilliseconds(graphCompileStart, graphCompileEnd);
    m_graphCpuExecuteMs = toMilliseconds(graphExecuteStart, graphExecuteEnd);
    m_graphCpuRecordMs = executed.recordMilliseconds;
    m_graphCpuSubmitMs = executed.submitMilliseconds;
    m_graphSubmitCount = static_cast<uint32_t>(executed.submissions.size());
    m_graphWorkerRecordedBatchCount = executed.workerRecordedBatchCount;
    m_graphCpuStatsValid = true;
    ++m_accelerationStructureFrameSequence;
    if (m_accelerationStructureFrameSequence == 0u) {
        std::abort();
    }
    if (!executed.succeeded()) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] Render Graph execution failed: " << executed.message
                                     << '\n');
    }
    if (executed.succeeded() && captureRtgiValidation) {
        m_rtgiRawValidationOutputInitialized = true;
        if (nrdEnabled) {
            m_nrdValidationOutputsInitialized = true;
        }
    }
    // A restarted NRD frame still consumes its trace sample. Advancing after
    // every successful temporal dispatch prevents sample zero from being
    // repeated across restarted histories.
    if (executed.succeeded() && (rtgiReferenceSampling || nrdEnabled) && !rtgiTraceInspection) {
        ++m_rtgiTemporalSampleIndex;
    }
    if (m_shared->terrainCache != nullptr) {
        m_shared->terrainCache->finishGraphExecution(executed.succeeded(), executed.completionToken());
    }
    if (m_shared->sceneTlasCache != nullptr) {
        m_shared->sceneTlasCache->finishGraphExecution(executed.succeeded(), executed.completionToken());
    }
    if (rtgiTraceGraphPrepared) {
        m_rtgiTracePass->finishGraphExecution(executed.succeeded(), executed.completionToken());
    }
#if defined(MECRAFT_ENABLE_NRD)
    if (m_nrdBridge != nullptr && m_nrdBridge->framePending()) {
        m_nrdBridge->completeGraphExecution(executed);
        if (executed.succeeded()) {
            m_nrdClearHistory = false;
        }
    }
#endif
    for (const RhiTextureViewHandle view : graphOwnedTextureViews) {
        if (view.isValid()) {
            rhiDevice.destroyTextureView(view);
        }
    }
    graphOwnedTextureViews.clear();
    if (!executed.succeeded() && ctx.debugService != nullptr) {
        ctx.debugService->cancelGpuTimersSince(timerCheckpoint);
    }
    if (shadowEnabled) {
        m_shadowPass->finishGraphExecution(executed.succeeded());
    }
    if (cloudGraphPrepared) {
        m_cloudPass->finishGraphExecution(executed.succeeded());
    }
    if (volumetricGraphPrepared) {
        m_volumetricPass->finishGraphExecution(executed.succeeded());
    }
    if (m_hiZPass) {
        m_hiZPass->finishGraphExecution(executed.succeeded());
    }
    if (clusteredLightingGraphPrepared) {
        m_clusteredLightingPass->finishGraphExecution(executed.succeeded(), executed.completionToken(),
                                                      clusteredLightingSlotIndex);
    }
    if (localShadowGraphPrepared) {
        m_localShadowPass->finishGraphExecution(executed.succeeded());
    }
    if (skyIblGraphPrepared) {
        m_skyIblPass->finishGraphExecution(executed.succeeded());
    }
    if (reflectionProbeGridGraphPrepared) {
        m_reflectionProbeGridPass->finishGraphExecution(executed.succeeded());
    }
    if (reflectionProbeCaptureGraphPrepared) {
        m_reflectionProbeCapturePass->finishGraphExecution(executed.succeeded());
    }
    if (executed.succeeded()) {
        commitDeferredHistoryState();
    }
    return executed.succeeded();
}

RenderGraphFrameStats DeferredPipeline::renderGraphFrameStats() const {
    RenderGraphFrameStats stats;
    stats.valid = m_graphCpuStatsValid;
    stats.temporalResetReasons = m_lastTemporalResetReasons;
    if (m_rtgiTracePass != nullptr) {
        stats.rtgiTraceCounters = m_rtgiTracePass->counterStats();
    }
    if (m_clusteredLightingPass != nullptr) {
        const ClusteredLightingFrameStats& clustered = m_clusteredLightingPass->frameStats();
        stats.clusteredLighting.valid = clustered.valid;
        stats.clusteredLighting.lightCount = clustered.lightCount;
        stats.clusteredLighting.worldCellCount = clustered.worldCellCount;
        stats.clusteredLighting.worldIndexCount = clustered.worldIndexCount;
        stats.clusteredLighting.worldGlobalLightCount = clustered.worldGlobalLightCount;
        stats.clusteredLighting.maxWorldLightsPerCell = clustered.maxWorldLightsPerCell;
        stats.clusteredLighting.buildError = clustered.buildError;
    }
    stats.cpuBuildMs = m_graphCpuBuildMs;
    stats.cpuCompileMs = m_graphCpuCompileMs;
    stats.cpuExecuteMs = m_graphCpuExecuteMs;
    stats.cpuRecordMs = m_graphCpuRecordMs;
    stats.cpuSubmitMs = m_graphCpuSubmitMs;
    stats.cpuShadowPrepMs = m_graphCpuShadowPrepMs;
    stats.cpuTerrainPrepMs = m_graphCpuTerrainPrepMs;
    stats.cpuFeaturePrepMs = m_graphCpuFeaturePrepMs;
    stats.submitCount = m_graphSubmitCount;
    stats.workerRecordedBatches = m_graphWorkerRecordedBatchCount;
    stats.passCount = static_cast<uint32_t>(m_renderGraph.compiledPasses().size());
    stats.batchCount = static_cast<uint32_t>(m_renderGraph.submissionBatches().size());
    const RgTransientMemoryStats& transientStats = m_renderGraph.transientMemoryStats();
    stats.aliasedTextureCount = transientStats.aliasedTextureCount;
    stats.aliasPageCount = transientStats.pageCount;
    stats.aliasedRequestBytes = transientStats.aliasedRequestBytes;
    stats.aliasTotalPageBytes = transientStats.totalPageBytes;

    AccelerationStructureFrameStats& accelerationStructures = stats.accelerationStructures;
    accelerationStructures.valid = stats.valid;
    accelerationStructures.sequence = m_accelerationStructureFrameSequence;
    renderer::rt::SceneTlasStats sceneTlasStats;
    if (m_shared != nullptr && m_shared->sceneTlasCache != nullptr) {
        sceneTlasStats = m_shared->sceneTlasCache->stats();
    }
    TerrainBlasStats terrainBlasStats;
    if (m_shared != nullptr && m_shared->terrainCache != nullptr) {
        terrainBlasStats = m_shared->terrainCache->blasCache().stats();
    }
    renderer::rt::StaticMeshBlasAggregateStats staticBlasStats;
    if (m_shared != nullptr && m_shared->deferredGeometryProvider != nullptr) {
        staticBlasStats = m_shared->deferredGeometryProvider->staticBlasAggregateStats();
    } else if (m_shared != nullptr && m_shared->staticMeshRenderer != nullptr) {
        staticBlasStats.add(m_shared->staticMeshRenderer->staticBlasStats());
    }
    accelerationStructures.supported =
        sceneTlasStats.supported || terrainBlasStats.supported || staticBlasStats.supported;

    auto& sceneTlasStage = accelerationStructures.stages[static_cast<size_t>(AccelerationStructureStage::SceneTlas)];
    sceneTlasStage.cpuMs = sceneTlasStats.buildCpuMsThisFrame;
    sceneTlasStage.operationCount = sceneTlasStats.buildsRecordedThisFrame;
    sceneTlasStage.instanceCount = sceneTlasStats.instancesRecordedThisFrame;
    sceneTlasStage.scratchBytes = sceneTlasStats.scratchBytesThisFrame;
    sceneTlasStage.structureBytes = sceneTlasStats.tlasBytesThisFrame;

    auto& terrainBuildStage =
        accelerationStructures.stages[static_cast<size_t>(AccelerationStructureStage::TerrainBlasBuild)];
    terrainBuildStage.cpuMs = terrainBlasStats.buildCpuMsThisFrame;
    terrainBuildStage.operationCount = terrainBlasStats.buildsRecordedThisFrame;
    terrainBuildStage.primitiveCount = terrainBlasStats.buildPrimitiveCountThisFrame;
    terrainBuildStage.scratchBytes = terrainBlasStats.scratchPeakBytesThisFrame;
    terrainBuildStage.structureBytes = terrainBlasStats.buildBlasBytesThisFrame;

    auto& terrainCompactionStage =
        accelerationStructures.stages[static_cast<size_t>(AccelerationStructureStage::TerrainBlasCompaction)];
    terrainCompactionStage.cpuMs = terrainBlasStats.compactionCpuMsThisFrame;
    terrainCompactionStage.operationCount = terrainBlasStats.compactionsRecordedThisFrame;
    terrainCompactionStage.primitiveCount = terrainBlasStats.compactionPrimitiveCountThisFrame;
    terrainCompactionStage.structureBytes = terrainBlasStats.compactedBlasBytesThisFrame;

    auto& dynamicResourceStage =
        accelerationStructures.stages[static_cast<size_t>(AccelerationStructureStage::DynamicResourcePreparation)];
    dynamicResourceStage.cpuMs = m_sceneTlasPrepareCpuMs + sceneTlasStats.dynamicResourceCpuMsThisFrame +
                                 terrainBlasStats.dynamicResourceCpuMsThisFrame;
    dynamicResourceStage.operationCount =
        (sceneTlasStats.supported ? 1u : 0u) + terrainBlasStats.buildsRecordedThisFrame;
    dynamicResourceStage.instanceCount = sceneTlasStats.desiredInstanceCount;
    dynamicResourceStage.primitiveCount = terrainBlasStats.buildPrimitiveCountThisFrame;
    dynamicResourceStage.structureBytes =
        sceneTlasStats.dynamicResourceBytesThisFrame + terrainBlasStats.dynamicResourceBytesThisFrame;

    auto& bootstrapStage =
        accelerationStructures.stages[static_cast<size_t>(AccelerationStructureStage::RtgiSceneTlasBootstrap)];
    bootstrapStage.cpuMs = m_rtgiSceneTlasBootstrapCpuMs;
    if (m_rtgiSceneTlasBootstrapCpuMs > 0.0) {
        bootstrapStage.operationCount = sceneTlasStats.buildsRecordedThisFrame;
        bootstrapStage.instanceCount = sceneTlasStats.instancesRecordedThisFrame;
        bootstrapStage.scratchBytes = sceneTlasStats.scratchBytesThisFrame;
        bootstrapStage.structureBytes = sceneTlasStats.tlasBytesThisFrame;
    }

    accelerationStructures.activeSceneTlasInstances = sceneTlasStats.activeInstanceCount;
    accelerationStructures.activeSceneTlasBlas = sceneTlasStats.activeBlasCount;
    accelerationStructures.activeTerrainBlas = terrainBlasStats.activeBlasCount;
    accelerationStructures.activeSceneTlasBytes = sceneTlasStats.activeTlasBytes;
    accelerationStructures.activeSceneReferencedBlasBytes = sceneTlasStats.activeBlasBytes;
    accelerationStructures.activeTerrainBlasBytes = terrainBlasStats.activeBlasBytes;
    accelerationStructures.activeTerrainPrimitiveCount = terrainBlasStats.activePrimitiveCount;
    accelerationStructures.sceneTlasPending =
        sceneTlasStats.pending || sceneTlasStats.desiredRevision != sceneTlasStats.activeRevision;
    accelerationStructures.pendingTerrainBlasBuilds = terrainBlasStats.pendingBuildCount;
    accelerationStructures.pendingTerrainBlasCompactions = terrainBlasStats.pendingCompactionCount;
    accelerationStructures.sceneTlasGenerationAllocations = sceneTlasStats.generationAllocationsThisFrame;
    accelerationStructures.sceneTlasGenerationReuses = sceneTlasStats.generationReusesThisFrame;
    accelerationStructures.sceneTlasGenerationReuseWaits = sceneTlasStats.generationReuseWaitsThisFrame;
    accelerationStructures.retiredSceneTlasGenerations = sceneTlasStats.retiredGenerationCount;
    accelerationStructures.terrainBuckets.activeOpaquePrimitives = terrainBlasStats.activeOpaquePrimitiveCount;
    accelerationStructures.terrainBuckets.activeCutoutPrimitives = terrainBlasStats.activeCutoutPrimitiveCount;
    accelerationStructures.terrainBuckets.builtOpaquePrimitives = terrainBlasStats.buildOpaquePrimitiveCountThisFrame;
    accelerationStructures.terrainBuckets.builtCutoutPrimitives = terrainBlasStats.buildCutoutPrimitiveCountThisFrame;
    TerrainOpacityMicromapFrameStats& opacityMicromaps = accelerationStructures.terrainOpacityMicromaps;
    opacityMicromaps.enabled = terrainBlasStats.opacityMicromapEnabled;
    opacityMicromaps.subdivisionLevel = terrainBlasStats.opacityMicromapSubdivisionLevel;
    opacityMicromaps.alphaTextureHash = terrainBlasStats.opacityMicromapAlphaTextureHash;
    opacityMicromaps.profileHash = terrainBlasStats.opacityMicromapProfileHash;
    opacityMicromaps.activeMicromapCount = terrainBlasStats.activeOpacityMicromapCount;
    opacityMicromaps.activeMicromapBytes = terrainBlasStats.activeOpacityMicromapBytes;
    opacityMicromaps.activeOpaqueMicroTriangles = terrainBlasStats.activeOpacityMicromapOpaqueMicroTriangles;
    opacityMicromaps.activeTransparentMicroTriangles = terrainBlasStats.activeOpacityMicromapTransparentMicroTriangles;
    opacityMicromaps.activeUnknownMicroTriangles = terrainBlasStats.activeOpacityMicromapUnknownMicroTriangles;
    opacityMicromaps.builtMicromapCount = terrainBlasStats.opacityMicromapsBuiltThisFrame;
    opacityMicromaps.builtPrimitiveCount = terrainBlasStats.opacityMicromapPrimitivesBuiltThisFrame;
    opacityMicromaps.buildInputBytes = terrainBlasStats.opacityMicromapInputBytesThisFrame;
    opacityMicromaps.buildStorageBytes = terrainBlasStats.opacityMicromapStorageBytesThisFrame;
    opacityMicromaps.buildScratchBytes = terrainBlasStats.opacityMicromapScratchBytesThisFrame;
    opacityMicromaps.builtOpaqueMicroTriangles = terrainBlasStats.opacityMicromapOpaqueMicroTrianglesBuiltThisFrame;
    opacityMicromaps.builtTransparentMicroTriangles =
        terrainBlasStats.opacityMicromapTransparentMicroTrianglesBuiltThisFrame;
    opacityMicromaps.builtUnknownMicroTriangles = terrainBlasStats.opacityMicromapUnknownMicroTrianglesBuiltThisFrame;
    StaticBlasFrameStats& staticBlas = accelerationStructures.staticBlas;
    staticBlas.supported = staticBlasStats.supported;
    staticBlas.assetCount = staticBlasStats.assetCount;
    staticBlas.residentAssetCount = staticBlasStats.residentAssetCount;
    staticBlas.buildCount = staticBlasStats.buildCount;
    staticBlas.compactionCount = staticBlasStats.compactionCount;
    staticBlas.geometryCount = staticBlasStats.geometryCount;
    staticBlas.primitiveCount = staticBlasStats.primitiveCount;
    staticBlas.opaquePrimitiveCount = staticBlasStats.opaquePrimitiveCount;
    staticBlas.cutoutPrimitiveCount = staticBlasStats.cutoutPrimitiveCount;
    staticBlas.scratchPeakBytes = staticBlasStats.scratchPeakBytes;
    staticBlas.uncompactedBlasBytes = staticBlasStats.uncompactedBlasBytes;
    staticBlas.compactedBlasBytes = staticBlasStats.compactedBlasBytes;
    staticBlas.buildCpuMs = staticBlasStats.buildCpuMs;
    staticBlas.buildGpuMs = staticBlasStats.buildGpuMs;
    staticBlas.compactionCpuMs = staticBlasStats.compactionCpuMs;
    staticBlas.compactionGpuMs = staticBlasStats.compactionGpuMs;

    const RgTimingSnapshot& timings = m_renderGraph.latestTimings();
    stats.execution = timings.execution;
    if (!timings.isValid() || timings.passes.empty()) {
        return stats;
    }

    constexpr double kNanosecondsToMilliseconds = 1.0e-6;
    uint64_t firstBegin = std::numeric_limits<uint64_t>::max();
    uint64_t lastEnd = 0u;
    uint64_t previousEnd = 0u;
    stats.passes.reserve(timings.passes.size());
    for (const RgPassTiming& pass : timings.passes) {
        RenderGraphPassStats entry;
        entry.name = pass.name;
        entry.queue = pass.queue;
        entry.gpuMs = static_cast<double>(pass.durationNanoseconds) * kNanosecondsToMilliseconds;
        if (previousEnd != 0u && pass.beginNanoseconds > previousEnd) {
            entry.gapMs = static_cast<double>(pass.beginNanoseconds - previousEnd) * kNanosecondsToMilliseconds;
        }
        previousEnd = pass.endNanoseconds;
        firstBegin = std::min(firstBegin, pass.beginNanoseconds);
        lastEnd = std::max(lastEnd, pass.endNanoseconds);
        stats.gpuTotalMs += entry.gpuMs;
        stats.passes.push_back(std::move(entry));
    }
    if (lastEnd > firstBegin) {
        stats.gpuSpanMs = static_cast<double>(lastEnd - firstBegin) * kNanosecondsToMilliseconds;
        stats.gpuIdleMs = std::max(0.0, stats.gpuSpanMs - stats.gpuTotalMs);
    }
    return stats;
}

bool DeferredPipeline::bootstrapSceneTlasForRtgi(RenderDebugService* const debugService) {
    if (m_shared == nullptr || m_shared->rhiDevice == nullptr || m_shared->commandListPool == nullptr ||
        m_shared->sceneTlasCache == nullptr || m_shared->globalBindlessSet == nullptr) {
        return false;
    }

    RhiDevice& rhiDevice = *m_shared->rhiDevice;
    renderer::rt::SceneTlasCache& cache = *m_shared->sceneTlasCache;
    std::optional<renderer::rt::SceneTlasViewSummary> activeTlas = cache.activeViewSummary();
    if (!activeTlas.has_value()) {
        const auto bootstrapCpuStart = std::chrono::steady_clock::now();
        RenderGraph bootstrapGraph;
        RenderGraphPassBuilder tlasBuild =
            bootstrapGraph.addPass({"RTGI.SceneTLASBootstrap", RgPassType::Graphics, RhiQueueType::Graphics});
        const GpuTimerCheckpoint timerCheckpoint =
            debugService != nullptr ? debugService->gpuTimerCheckpoint() : GpuTimerCheckpoint{};
        tlasBuild.setExecute([&](RgPassContext& pass) {
            const GpuTimerSegmentToken bootstrapTimer =
                debugService != nullptr
                    ? debugService->beginGpuTimer(pass.commandList(), GpuTimerPass::RtgiSceneTlasBootstrap)
                    : GpuTimerSegmentToken{};
            if (!cache.recordFrame(pass.commandList(), debugService)) {
                if (debugService != nullptr) {
                    debugService->cancelGpuTimer(bootstrapTimer);
                }
                return false;
            }
            if (debugService != nullptr) {
                debugService->endGpuTimer(pass.commandList(), bootstrapTimer);
            }
            return true;
        });
        const RgCompileResult compiled = bootstrapGraph.compile();
        if (!compiled.succeeded()) {
            MECRAFT_LOG_STREAM(
                std::cerr << "[DeferredPipeline] RTGI TLAS bootstrap compile failed: " << compiled.message << '\n');
            return false;
        }

        const RgExecuteResult executed = bootstrapGraph.execute(rhiDevice, *m_shared->commandListPool);
        cache.finishGraphExecution(executed.succeeded(), executed.completionToken());
        if (!executed.succeeded() && debugService != nullptr) {
            debugService->cancelGpuTimersSince(timerCheckpoint);
        }
        if (!executed.succeeded() || !executed.completionToken().isValid() ||
            !rhiDevice.waitForSubmission(executed.completionToken())) {
            MECRAFT_LOG_STREAM(
                std::cerr << "[DeferredPipeline] RTGI TLAS bootstrap execution failed: " << executed.message << '\n');
            return false;
        }
        m_rtgiSceneTlasBootstrapCpuMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bootstrapCpuStart).count();
        cache.pollCompletedWork();
        if (!cache.healthy()) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << cache.lastError() << '\n');
            return false;
        }
        activeTlas = cache.activeViewSummary();
    }
    if (!activeTlas.has_value()) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] RTGI requires a completed Active TLAS\n");
        return false;
    }

    const renderer::core::GlobalBindlessSetError bindlessError =
        m_shared->globalBindlessSet->setAccelerationStructure(activeTlas->accelerationStructure);
    if (bindlessError != renderer::core::GlobalBindlessSetError::None) {
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] RTGI Active TLAS publication failed: "
                                     << renderer::core::globalBindlessSetErrorStableId(bindlessError) << '\n');
        return false;
    }
    return true;
}

bool DeferredPipeline::prepareSceneTlas(const glm::vec3& cameraPosition) {
    if (m_shared == nullptr || m_shared->sceneTlasCache == nullptr) {
        m_sceneTlasPreparedSignature.valid = false;
        return true;
    }
    renderer::rt::SceneTlasCache& cache = *m_shared->sceneTlasCache;
    if (!cache.supported() || !cache.enabled()) {
        m_sceneTlasPreparedSignature.valid = false;
        return true;
    }
    if (!cache.healthy()) {
        m_sceneTlasPreparedSignature.valid = false;
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << cache.lastError() << '\n');
        return false;
    }
    const std::optional<glm::vec3> sceneOrigin = renderer::rt::SceneTlasCache::sceneOriginForCamera(cameraPosition);
    if (!sceneOrigin.has_value()) {
        m_sceneTlasPreparedSignature.valid = false;
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] Camera position is invalid for RT scene rebasing\n");
        return false;
    }

    std::vector<renderer::rt::SceneTlasInstanceInput> instances;
    SceneTlasPreparedSignature currentSignature;
    const bool externalGeometry = m_shared->deferredGeometryProvider != nullptr;
    if (externalGeometry) {
        m_sceneTlasPreparedSignature.valid = false;
        std::string error;
        if (!m_shared->deferredGeometryProvider->collectRayTracingInstances(instances, error)) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << error << '\n');
            return false;
        }
    } else {
        currentSignature.cache = &cache;
        currentSignature.terrainCache = m_shared->terrainCache;
        currentSignature.staticMeshRenderer = m_shared->staticMeshRenderer;
        currentSignature.tlasDesiredRevision = cache.desiredRevision();
        currentSignature.terrainActiveRevision =
            m_shared->terrainCache != nullptr ? m_shared->terrainCache->blasCache().activeRevision() : 0u;
        currentSignature.sceneOrigin = *sceneOrigin;
        if (m_shared->staticMeshRenderer != nullptr) {
            const renderer::rt::StaticMeshBlasStats& blasStats = m_shared->staticMeshRenderer->staticBlasStats();
            currentSignature.hasStaticMesh = blasStats.geometryCount != 0u;
            if (currentSignature.hasStaticMesh) {
                const renderer::rt::SceneBlasResourcePtr& blas = m_shared->staticMeshRenderer->staticBlasResource();
                currentSignature.staticMeshResident = blasStats.resident;
                currentSignature.staticMeshOpaque = blasStats.containsOpaque;
                currentSignature.staticMeshCutout = blasStats.containsCutout;
                currentSignature.staticMeshDoubleSided = blasStats.containsDoubleSided;
                currentSignature.staticMeshObjectId = m_shared->staticMeshRenderer->stableObjectId().value;
                currentSignature.staticMeshBlas = blas.get();
                currentSignature.staticMeshBlasAddress = blas != nullptr ? blas->deviceAddress() : 0u;
                currentSignature.staticMeshBlasBytes = blas != nullptr ? blas->blasBytes() : 0u;
                currentSignature.staticMeshHitData = m_shared->staticMeshRenderer->staticRayTracingResource().get();
                currentSignature.staticMeshTransform = m_shared->staticMeshRenderer->instanceTransform();
            }
        }

        const bool unchanged =
            m_sceneTlasPreparedSignature.valid && !cache.hasRecordedPending() &&
            m_sceneTlasPreparedSignature.cache == currentSignature.cache &&
            m_sceneTlasPreparedSignature.terrainCache == currentSignature.terrainCache &&
            m_sceneTlasPreparedSignature.staticMeshRenderer == currentSignature.staticMeshRenderer &&
            m_sceneTlasPreparedSignature.tlasDesiredRevision == currentSignature.tlasDesiredRevision &&
            m_sceneTlasPreparedSignature.terrainActiveRevision == currentSignature.terrainActiveRevision &&
            m_sceneTlasPreparedSignature.sceneOrigin.x == currentSignature.sceneOrigin.x &&
            m_sceneTlasPreparedSignature.sceneOrigin.y == currentSignature.sceneOrigin.y &&
            m_sceneTlasPreparedSignature.sceneOrigin.z == currentSignature.sceneOrigin.z &&
            m_sceneTlasPreparedSignature.hasStaticMesh == currentSignature.hasStaticMesh &&
            (!currentSignature.hasStaticMesh ||
             (m_sceneTlasPreparedSignature.staticMeshResident == currentSignature.staticMeshResident &&
              m_sceneTlasPreparedSignature.staticMeshOpaque == currentSignature.staticMeshOpaque &&
              m_sceneTlasPreparedSignature.staticMeshCutout == currentSignature.staticMeshCutout &&
              m_sceneTlasPreparedSignature.staticMeshDoubleSided == currentSignature.staticMeshDoubleSided &&
              m_sceneTlasPreparedSignature.staticMeshObjectId == currentSignature.staticMeshObjectId &&
              m_sceneTlasPreparedSignature.staticMeshBlas == currentSignature.staticMeshBlas &&
              m_sceneTlasPreparedSignature.staticMeshBlasAddress == currentSignature.staticMeshBlasAddress &&
              m_sceneTlasPreparedSignature.staticMeshBlasBytes == currentSignature.staticMeshBlasBytes &&
              m_sceneTlasPreparedSignature.staticMeshHitData == currentSignature.staticMeshHitData &&
              std::memcmp(&m_sceneTlasPreparedSignature.staticMeshTransform, &currentSignature.staticMeshTransform,
                          sizeof(glm::mat4)) == 0));
        if (unchanged) {
            return true;
        }

        if (m_shared->terrainCache != nullptr) {
            const std::vector<TerrainBlasView>& terrainViews = m_shared->terrainCache->blasCache().activeViewsRef();
            instances.reserve(terrainViews.size() + (currentSignature.hasStaticMesh ? 1u : 0u));
            for (const TerrainBlasView& terrain : terrainViews) {
                uint8_t mask = renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::ShadowCaster) |
                               renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::ReflectionVisible);
                if (terrain.opaqueVertexCount != 0u) {
                    mask |= renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::GiOpaque);
                }
                if (terrain.cutoutVertexCount != 0u) {
                    mask |= renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::GiCutout);
                }
                instances.push_back({{renderer::rt::SceneTlasInstanceKind::Terrain, terrain.key.chunkKey,
                                      static_cast<int64_t>(terrain.key.scy)},
                                     terrain.resource,
                                     glm::translate(glm::mat4(1.0f), terrain.worldOrigin),
                                     mask,
                                     false,
                                     renderer::rt::SceneTlasTerrainHitData{terrain.hitData, terrain.geometryBuffer,
                                                                           terrain.primitiveMetadataBuffer},
                                     {}});
            }
        }
        if (currentSignature.hasStaticMesh) {
            const renderer::rt::StaticMeshBlasStats& blasStats = m_shared->staticMeshRenderer->staticBlasStats();
            const renderer::rt::SceneBlasResourcePtr& blas = m_shared->staticMeshRenderer->staticBlasResource();
            if (blas == nullptr || !blasStats.resident) {
                m_sceneTlasPreparedSignature.valid = false;
                MECRAFT_LOG_STREAM(std::cerr
                                   << "[DeferredPipeline] Gameplay static mesh has no resident asset-level BLAS\n");
                return false;
            }
            uint8_t mask = renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::ShadowCaster) |
                           renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::ReflectionVisible);
            if (blasStats.containsOpaque) {
                mask |= renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::GiOpaque);
            }
            if (blasStats.containsCutout) {
                mask |= renderer::rt::sceneTlasMaskBit(renderer::rt::SceneTlasInstanceMask::GiCutout);
            }
            const renderer::contracts::StableObjectId objectId = m_shared->staticMeshRenderer->stableObjectId();
            const renderer::rt::StaticMeshRayTracingResourcePtr& hitData =
                m_shared->staticMeshRenderer->staticRayTracingResource();
            if (hitData == nullptr) {
                m_sceneTlasPreparedSignature.valid = false;
                MECRAFT_LOG_STREAM(std::cerr
                                   << "[DeferredPipeline] Gameplay static mesh has no ray-tracing hit data\n");
                return false;
            }
            instances.push_back(
                {{renderer::rt::SceneTlasInstanceKind::StaticMesh, static_cast<int64_t>(objectId.value), 0},
                 blas,
                 m_shared->staticMeshRenderer->instanceTransform(),
                 mask,
                 blasStats.containsDoubleSided,
                 std::nullopt,
                 hitData});
        }
    }

    const renderer::rt::SceneTlasSetResult result = cache.setInstances(std::move(instances), *sceneOrigin);
    switch (result) {
    case renderer::rt::SceneTlasSetResult::Accepted:
    case renderer::rt::SceneTlasSetResult::Unchanged:
        if (!externalGeometry) {
            currentSignature.tlasDesiredRevision = cache.desiredRevision();
            currentSignature.valid = true;
            m_sceneTlasPreparedSignature = currentSignature;
        }
        return true;
    case renderer::rt::SceneTlasSetResult::Unsupported:
        m_sceneTlasPreparedSignature.valid = false;
        return true;
    case renderer::rt::SceneTlasSetResult::InvalidInstance:
        m_sceneTlasPreparedSignature.valid = false;
        MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << cache.lastError() << '\n');
        return false;
    }
    return false;
}

bool DeferredPipeline::recordTerrainDrawPreparation(RhiCommandList& commandList, const FrameContext& ctx) {
    if (m_terrainDrawsPrepared) {
        return true;
    }
    if (!m_shared || !m_shared->terrain || !m_shared->worldRenderBuffer || !m_shared->terrainRhiPipelines ||
        !m_shared->resources || ctx.worldView == nullptr) {
        return false;
    }
    auto& terrain = *m_shared->terrain;
    auto& worldBuffer = *m_shared->worldRenderBuffer;
    const auto terrainPrepStart = std::chrono::steady_clock::now();

    if (m_shared->terrainCache) {
        m_shared->terrainCache->releaseStaleMdiAllocations(*ctx.worldView);
        if (!m_shared->terrainCache->drainMeshingResults(*ctx.worldView, commandList, ctx.debugService)) {
            MECRAFT_LOG_STREAM(std::cerr << "[DeferredPipeline] " << m_shared->terrainCache->blasCache().lastError()
                                         << '\n');
            return false;
        }
    }
    worldBuffer.beginFrame();
    terrain.clearTransparentBatches();

    // Build terrain frame data from FrameContext
    TerrainFrameData tfd;
    tfd.view = ctx.camera.view;
    tfd.viewProj = usesTemporalProjectionJitter(m_currentSettings.upscale.type, m_currentSettings.taa.enabled)
                       ? ctx.camera.jitteredViewProj
                       : ctx.camera.viewProj;
    tfd.cameraPos = ctx.camera.position;
    tfd.animationTime = ctx.animationTime;
    tfd.shaderTime = ctx.shaderTime;
    tfd.surfaceWetness = ctx.weather.surfaceWetness;
    tfd.fog.enabled = ctx.fog.enabled;
    tfd.fog.color = ctx.fog.color;
    tfd.fog.start = ctx.fog.startDistance;
    tfd.fog.end = ctx.fog.endDistance;
    tfd.fog.density = ctx.fog.density;
    tfd.skyLighting.cameraPos = ctx.camera.position;
    tfd.skyLighting.sunDirection = ctx.skyColors.sunDirection;
    tfd.skyLighting.moonDirection = ctx.skyColors.moonDirection;
    tfd.skyLighting.sunLightColor = ctx.skyColors.sunLightColor;
    tfd.skyLighting.moonLightColor = ctx.skyColors.moonLightColor;
    tfd.skyLighting.skyAmbientColor = ctx.skyColors.skyAmbientColor;
    tfd.skyLighting.shadowTintColor = ctx.skyColors.shadowTintColor;
    tfd.skyLighting.horizonScatterColor = ctx.skyColors.horizonScatterColor;
    tfd.skyLighting.skyIntensity = ctx.skyIntensity;
    tfd.skyLighting.moonVisibility = ctx.skyColors.moonVisibility;
    tfd.skyLighting.moonPhaseFlux = GameplaySkyRenderer::computeMoonPhaseFlux(ctx.skyColors.moonPhaseAngle);
    tfd.skyLighting.directIlluminance = ctx.skyIlluminance.directIlluminance;
    tfd.skyLighting.skyIlluminance = ctx.skyIlluminance.skyIlluminance;
    tfd.skyLighting.sunIlluminance = ctx.skyIlluminance.sunIlluminance;
    tfd.skyLighting.moonIlluminance = ctx.skyIlluminance.moonIlluminance;
    tfd.skyLighting.cloudDynamicWeather = ctx.skyIlluminance.cloudDynamicWeather;
    tfd.atmosphere.aerialStrength = ctx.atmosphere.aerialStrength;
    tfd.atmosphere.horizonScatterStrength = ctx.atmosphere.horizonScatterStrength;
    tfd.atmosphere.sunWarmth = ctx.atmosphere.sunWarmth;
    tfd.atmosphere.skyCoolness = ctx.atmosphere.skyCoolness;
    tfd.atmosphere.weatherWetness = ctx.weather.wetness;
    tfd.atmosphere.weatherStorm = ctx.weather.storm;
    tfd.atmosphere.aerialReduction = ctx.weather.aerialReduction;
    tfd.atmosphere.lightningFlash = ctx.weather.lightningFlash;
    tfd.atmosphere.surfaceWetness = ctx.weather.surfaceWetness;
    tfd.atmosphere.skyWetness = ctx.weather.skyWetness;
    tfd.atmosphere.fogWetness = ctx.weather.fogWetness;
    tfd.atmosphere.cloudWetness = ctx.weather.cloudWetness;
    tfd.atmosphere.precipitation = ctx.weather.precipitation;
    tfd.atmosphere.directWeatherOcclusion = ctx.atmosphere.directWeatherOcclusion;
    tfd.atmosphere.directWeatherOcclusionOverride = ctx.atmosphere.directWeatherOcclusionOverride;

    terrain.setCameraPos(ctx.camera.position);
    terrain.updateFrustum(ctx.camera.viewProj);

    // Build terrain render settings from RenderSettings
    TerrainRenderSettings trs;
    trs.rainWetSurfacesEnabled = m_currentSettings.weather.wetSurfacesEnabled;
    trs.rainSurfaceRipplesEnabled = m_currentSettings.weather.surfaceRipplesEnabled;
    trs.aerialPerspectiveEnabled = m_currentSettings.postProcess.aerialPerspectiveEnabled;
    trs.volumetricLightEnabled = m_currentSettings.volumetric.lightEnabled;
    trs.volumetricFogEnabled = m_currentSettings.volumetric.fogEnabled;
    trs.volumetricFogStrength = m_currentSettings.volumetric.fogStrength;
    trs.directSunStrength = m_currentSettings.postProcess.directSunStrength;
    trs.skyAmbientStrength = m_currentSettings.postProcess.skyAmbientStrength;
    trs.weatherSkylightScale = m_currentSettings.weather.skylightScale;
    trs.minimumAmbient = m_currentSettings.postProcess.minimumAmbient;
    trs.blockLightStrength = m_currentSettings.postProcess.blockLightStrength;
    trs.fakeBounceStrength = m_currentSettings.postProcess.fakeBounceStrength;
    trs.albedoDesaturation = m_currentSettings.postProcess.albedoDesaturation;
    trs.shadowDesaturation = m_currentSettings.postProcess.shadowDesaturation;
    trs.blockMaterialMapsEnabled = m_currentSettings.blockMaterialMaps.enabled;
    trs.blockNormalMapsEnabled = m_currentSettings.blockMaterialMaps.normalMapsEnabled;
    trs.blockSpecularMapsEnabled = m_currentSettings.blockMaterialMaps.specularMapsEnabled;
    trs.blockParallaxMapsEnabled = m_currentSettings.blockMaterialMaps.parallaxMapsEnabled;
    trs.blockParallaxDepth = m_currentSettings.blockMaterialMaps.parallaxDepth;
    trs.waterAbsorption = m_currentSettings.transparent.waterAbsorption;
    trs.waterIOR = m_currentSettings.transparent.waterIOR;
    trs.waterWaveHeight = m_currentSettings.transparent.waterWaveHeight;
    trs.waterWaveSpeed = m_currentSettings.transparent.waterWaveSpeed;

    if (m_shared->terrainRhiPipelines == nullptr ||
        !m_shared->terrainRhiPipelines->prepareGBuffer(commandList, *m_shared->resources, tfd, trs)) {
        return false;
    }

    if (m_shared->terrainCache) {
        m_shared->terrainCache->submitMeshingJobs(*ctx.worldView, ctx.camera.position);
    }

    terrain.renderOpaqueChunksAndCollectPasses(*ctx.worldView, true);
    terrain.syncTransparentBatches();
    m_transparentBatch = terrain.transparentBatches();
    m_transparentPassPlan = terrain.transparentPassPlan();
    if (!worldBuffer.prepareRhiOpaqueAndCutout(commandList, m_shared->terrainRhiPipelines->metadataLayout())) {
        return false;
    }
    m_terrainDrawsPrepared = true;
    m_graphCpuTerrainPrepMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - terrainPrepStart).count();
    return true;
}

bool DeferredPipeline::renderGBufferTerrain(RhiCommandList& commandList, const FrameContext& ctx,
                                            const bool loadExisting) {
    if (!m_shared || !m_shared->deferredTargets || !m_shared->terrain || !m_shared->worldRenderBuffer ||
        !m_shared->resources || !m_shared->rhiDevice) {
        return false;
    }

    auto& targets = *m_shared->deferredTargets;
    auto& worldBuffer = *m_shared->worldRenderBuffer;
    RhiDevice& rhiDevice = *m_shared->rhiDevice;

    if (!targets.ensureGBufferTextureViews(rhiDevice)) {
        return false;
    }

    RhiColorAttachment gbufferAttachments[7];
    setClearAttachment(gbufferAttachments[0], targets.albedoTextureViewHandle(), 0.0f, 0.0f, 0.0f, 0.0f);
    setClearAttachment(gbufferAttachments[1], targets.normalAoTextureViewHandle(), 0.5f, 0.5f, 1.0f, 1.0f);
    setClearAttachment(gbufferAttachments[2], targets.voxelLightTextureViewHandle(), 0.0f, 0.0f, 0.0f, 1.0f);
    setClearAttachment(gbufferAttachments[3], targets.materialTextureViewHandle(), 0.86f, 1.0f, 0.0f, 0.0f);
    setClearAttachment(gbufferAttachments[4], targets.materialAuxTextureViewHandle(), 0.0f, 0.0f, 0.65f, 0.0f);
    setClearAttachment(gbufferAttachments[5], targets.f0MetallicTextureViewHandle(), 0.0f, 0.0f, 0.0f, 0.0f);
    setClearAttachmentUint(gbufferAttachments[6], targets.objectMaterialIdTextureViewHandle(), 0u, 0u);
    if (loadExisting) {
        for (RhiColorAttachment& attachment : gbufferAttachments) {
            attachment.loadOp = RhiLoadOp::Load;
        }
    }

    RhiDepthStencilAttachment depthAttachment;
    depthAttachment.view = targets.depthTextureViewHandle();
    depthAttachment.depthLoadOp = loadExisting ? RhiLoadOp::Load : RhiLoadOp::Clear;
    depthAttachment.depthStoreOp = RhiStoreOp::Store;
    depthAttachment.clearDepth = 1.0f;

    RhiRenderingInfo renderingInfo;
    renderingInfo.debugName = loadExisting ? "GBufferRecovery" : "GBufferInitialClear";
    renderingInfo.renderArea = {0, 0, static_cast<uint32_t>(std::max(1, targets.width())),
                                static_cast<uint32_t>(std::max(1, targets.height()))};
    renderingInfo.colorAttachments = gbufferAttachments;
    renderingInfo.colorAttachmentCount = 7u;
    renderingInfo.depthStencilAttachment = &depthAttachment;

    const GpuTimerSegmentToken gpuTimer = ctx.debugService != nullptr
                                              ? ctx.debugService->beginGpuTimer(commandList, GpuTimerPass::GBuffer)
                                              : GpuTimerSegmentToken{};
    if (!recordTerrainDrawPreparation(commandList, ctx)) {
        if (ctx.debugService != nullptr) {
            ctx.debugService->cancelGpuTimer(gpuTimer);
        }
        return false;
    }

    commandList.beginRendering(renderingInfo);
    commandList.setViewport({0.0f, 0.0f, static_cast<float>(std::max(1, targets.width())),
                             static_cast<float>(std::max(1, targets.height())), 0.0f, 1.0f});
    commandList.setScissor(renderingInfo.renderArea);

    worldBuffer.recordRhiOpaque(commandList, m_shared->terrainRhiPipelines->gbufferOpaquePipeline(),
                                m_shared->terrainRhiPipelines->gbufferOpaqueBindGroup());
    worldBuffer.recordRhiCutout(commandList, m_shared->terrainRhiPipelines->gbufferCutoutPipeline(),
                                m_shared->terrainRhiPipelines->gbufferCutoutBindGroup());
    if (!loadExisting) {
        worldBuffer.captureSceneFrameStats();
    }

    commandList.endRendering();
    if (ctx.debugService != nullptr) {
        ctx.debugService->endGpuTimer(commandList, gpuTimer);
    }
    return true;
}

bool DeferredPipeline::recordGenericTransparentPass(RhiCommandList& commandList, const FrameContext& ctx,
                                                    const RhiTextureViewHandle transmissionSourceView) {
    if (!hasGenericTransparentGeometry()) {
        return true;
    }
    if (!m_shared || !m_shared->deferredTargets || !m_shared->rhiDevice) {
        return false;
    }

    IDeferredGeometryProvider* geometryProvider = m_shared->deferredGeometryProvider;
    const bool externalTransparent = geometryProvider != nullptr && geometryProvider->hasTransparentGeometry();
    if (!externalTransparent && (!m_shared->worldRenderBuffer || !m_shared->terrainRhiPipelines || !m_resources)) {
        return false;
    }

    auto& targets = *m_shared->deferredTargets;
    RhiDevice& rhiDevice = *m_shared->rhiDevice;

    if (!targets.ensureTransparentCompositeTextureViews(rhiDevice) ||
        !targets.ensureSceneCompositeTextureView(rhiDevice) || !targets.ensureSkyCaptureTextureView(rhiDevice) ||
        !targets.ensureReactiveMaskTextureView(rhiDevice) || !targets.ensureTransparencyMaskTextureView(rhiDevice)) {
        return false;
    }

    RhiColorAttachment colorAttachments[3];
    colorAttachments[0].view = targets.transparentCompositeTextureViewHandle();
    colorAttachments[0].loadOp = RhiLoadOp::Load;
    colorAttachments[0].storeOp = RhiStoreOp::Store;
    colorAttachments[1].view = targets.reactiveMaskTextureViewHandle();
    colorAttachments[1].loadOp = RhiLoadOp::Load;
    colorAttachments[1].storeOp = RhiStoreOp::Store;
    colorAttachments[2].view = targets.transparencyMaskTextureViewHandle();
    colorAttachments[2].loadOp = RhiLoadOp::Load;
    colorAttachments[2].storeOp = RhiStoreOp::Store;

    RhiDepthStencilAttachment depthAttachment;
    depthAttachment.view = targets.transparentCompositeDepthTextureViewHandle();
    depthAttachment.depthLoadOp = RhiLoadOp::Load;
    depthAttachment.depthStoreOp = RhiStoreOp::Store;

    RhiRenderingInfo renderingInfo;
    renderingInfo.debugName = "GenericTransparent.TransparentComposite";
    renderingInfo.renderArea = {0, 0, static_cast<uint32_t>(std::max(1, targets.width())),
                                static_cast<uint32_t>(std::max(1, targets.height()))};
    renderingInfo.colorAttachments = colorAttachments;
    renderingInfo.colorAttachmentCount = 3u;
    renderingInfo.depthStencilAttachment = &depthAttachment;

    const GpuTimerSegmentToken gpuTimer = ctx.debugService != nullptr
                                              ? ctx.debugService->beginGpuTimer(commandList, GpuTimerPass::Transparent)
                                              : GpuTimerSegmentToken{};

    if (externalTransparent) {
        const DeferredTransparentResources resources{transmissionSourceView, targets.depthTextureViewHandle(),
                                                     targets.skyCaptureTextureViewHandle(),
                                                     m_currentSettings.reflection.sceneReflectionCompositeStrength};
        if (!geometryProvider->prepareTransparentResources(resources)) {
            return false;
        }
        commandList.beginRendering(renderingInfo);
        commandList.setViewport({0.0f, 0.0f, static_cast<float>(std::max(1, targets.width())),
                                 static_cast<float>(std::max(1, targets.height())), 0.0f, 1.0f});
        commandList.setScissor(renderingInfo.renderArea);
        geometryProvider->renderTransparent(commandList, ctx.camera.position, resources.reflectionCompositeStrength);
        commandList.endRendering();
        if (ctx.debugService != nullptr) {
            ctx.debugService->endGpuTimer(commandList, gpuTimer);
        }
        return true;
    }

    auto& worldBuffer = *m_shared->worldRenderBuffer;

    TerrainFrameData tfd;
    tfd.view = ctx.camera.view;
    tfd.viewProj = usesTemporalProjectionJitter(m_currentSettings.upscale.type, m_currentSettings.taa.enabled)
                       ? ctx.camera.jitteredViewProj
                       : ctx.camera.viewProj;
    tfd.cameraPos = ctx.camera.position;
    tfd.animationTime = ctx.animationTime;
    tfd.shaderTime = ctx.shaderTime;
    tfd.surfaceWetness = ctx.weather.surfaceWetness;
    tfd.fog.enabled = ctx.fog.enabled;
    tfd.fog.mode = ctx.fog.mode;
    tfd.fog.color = ctx.fog.color;
    tfd.fog.start = ctx.fog.startDistance;
    tfd.fog.end = ctx.fog.endDistance;
    tfd.fog.density = ctx.fog.density;
    tfd.skyLighting.cameraPos = ctx.camera.position;
    tfd.skyLighting.sunDirection = ctx.skyColors.sunDirection;
    tfd.skyLighting.moonDirection = ctx.skyColors.moonDirection;
    tfd.skyLighting.sunLightColor = ctx.skyColors.sunLightColor;
    tfd.skyLighting.moonLightColor = ctx.skyColors.moonLightColor;
    tfd.skyLighting.skyAmbientColor = ctx.skyColors.skyAmbientColor;
    tfd.skyLighting.shadowTintColor = ctx.skyColors.shadowTintColor;
    tfd.skyLighting.horizonScatterColor = ctx.skyColors.horizonScatterColor;
    tfd.skyLighting.skyIntensity = ctx.skyIntensity;
    tfd.skyLighting.moonVisibility = ctx.skyColors.moonVisibility;
    tfd.skyLighting.moonPhaseFlux = GameplaySkyRenderer::computeMoonPhaseFlux(ctx.skyColors.moonPhaseAngle);
    tfd.skyLighting.directIlluminance = ctx.skyIlluminance.directIlluminance;
    tfd.skyLighting.skyIlluminance = ctx.skyIlluminance.skyIlluminance;
    tfd.skyLighting.sunIlluminance = ctx.skyIlluminance.sunIlluminance;
    tfd.skyLighting.moonIlluminance = ctx.skyIlluminance.moonIlluminance;
    tfd.skyLighting.cloudDynamicWeather = ctx.skyIlluminance.cloudDynamicWeather;
    tfd.atmosphere.aerialStrength = ctx.atmosphere.aerialStrength;
    tfd.atmosphere.horizonScatterStrength = ctx.atmosphere.horizonScatterStrength;
    tfd.atmosphere.sunWarmth = ctx.atmosphere.sunWarmth;
    tfd.atmosphere.skyCoolness = ctx.atmosphere.skyCoolness;
    tfd.atmosphere.weatherWetness = ctx.weather.wetness;
    tfd.atmosphere.weatherStorm = ctx.weather.storm;
    tfd.atmosphere.aerialReduction = ctx.weather.aerialReduction;
    tfd.atmosphere.lightningFlash = ctx.weather.lightningFlash;
    tfd.atmosphere.surfaceWetness = ctx.weather.surfaceWetness;
    tfd.atmosphere.skyWetness = ctx.weather.skyWetness;
    tfd.atmosphere.fogWetness = ctx.weather.fogWetness;
    tfd.atmosphere.cloudWetness = ctx.weather.cloudWetness;
    tfd.atmosphere.precipitation = ctx.weather.precipitation;
    tfd.atmosphere.directWeatherOcclusion = ctx.atmosphere.directWeatherOcclusion;
    tfd.atmosphere.directWeatherOcclusionOverride = ctx.atmosphere.directWeatherOcclusionOverride;

    TerrainRenderSettings trs;
    trs.rainWetSurfacesEnabled = m_currentSettings.weather.wetSurfacesEnabled;
    trs.rainSurfaceRipplesEnabled = m_currentSettings.weather.surfaceRipplesEnabled;
    trs.aerialPerspectiveEnabled = m_currentSettings.postProcess.aerialPerspectiveEnabled;
    trs.volumetricLightEnabled = m_currentSettings.volumetric.lightEnabled;
    trs.volumetricFogEnabled = m_currentSettings.volumetric.fogEnabled;
    trs.volumetricFogStrength = m_currentSettings.volumetric.fogStrength;
    trs.directSunStrength = m_currentSettings.postProcess.directSunStrength;
    trs.skyAmbientStrength = m_currentSettings.postProcess.skyAmbientStrength;
    trs.weatherSkylightScale = m_currentSettings.weather.skylightScale;
    trs.minimumAmbient = m_currentSettings.postProcess.minimumAmbient;
    trs.blockLightStrength = m_currentSettings.postProcess.blockLightStrength;
    trs.fakeBounceStrength = m_currentSettings.postProcess.fakeBounceStrength;
    trs.albedoDesaturation = m_currentSettings.postProcess.albedoDesaturation;
    trs.shadowDesaturation = m_currentSettings.postProcess.shadowDesaturation;
    trs.blockMaterialMapsEnabled = m_currentSettings.blockMaterialMaps.enabled;
    trs.blockNormalMapsEnabled = m_currentSettings.blockMaterialMaps.normalMapsEnabled;
    trs.blockSpecularMapsEnabled = m_currentSettings.blockMaterialMaps.specularMapsEnabled;
    trs.blockParallaxMapsEnabled = m_currentSettings.blockMaterialMaps.parallaxMapsEnabled;
    trs.blockParallaxDepth = m_currentSettings.blockMaterialMaps.parallaxDepth;
    trs.waterAbsorption = m_currentSettings.transparent.waterAbsorption;
    trs.waterIOR = m_currentSettings.transparent.waterIOR;
    trs.waterWaveHeight = m_currentSettings.transparent.waterWaveHeight;
    trs.waterWaveSpeed = m_currentSettings.transparent.waterWaveSpeed;

    const bool volFogShadersReady = m_volumetricPass && m_volumetricPass->hasShaders();

    std::vector<const DrawBatchEntry*> genericEntries;
    genericEntries.reserve(m_transparentBatch.size());
    for (const DrawBatchEntry& entry : m_transparentBatch) {
        if (entry.kind == TransparentBatchKind::Generic) {
            genericEntries.push_back(&entry);
        }
    }
    std::sort(genericEntries.begin(), genericEntries.end(),
              [](const DrawBatchEntry* a, const DrawBatchEntry* b) { return a->distanceSq > b->distanceSq; });

    worldBuffer.resetDrawCommands();
    for (const DrawBatchEntry* entry : genericEntries) {
        worldBuffer.addTransparent(entry->range);
    }

    if (!m_shared->terrainRhiPipelines->prepareTransparent(commandList, *m_resources, targets, tfd, trs,
                                                           m_heldBlockLightValue, volFogShadersReady) ||
        !worldBuffer.prepareRhiTransparent(commandList, m_shared->terrainRhiPipelines->transparentMetadataLayout())) {
        if (ctx.debugService != nullptr) {
            ctx.debugService->cancelGpuTimer(gpuTimer);
        }
        return false;
    }

    commandList.beginRendering(renderingInfo);
    commandList.setViewport({0.0f, 0.0f, static_cast<float>(std::max(1, targets.width())),
                             static_cast<float>(std::max(1, targets.height())), 0.0f, 1.0f});
    commandList.setScissor(renderingInfo.renderArea);
    if (m_shared->rhiDevice->backend() == RhiBackend::Vulkan) {
        worldBuffer.recordRhiTransparent(commandList, m_shared->terrainRhiPipelines->transparentPipeline(),
                                         m_shared->terrainRhiPipelines->transparentBindGroup(),
                                         m_shared->terrainRhiPipelines->transparentClusterBindGroup());
    } else {
        worldBuffer.recordRhiTransparent(commandList, m_shared->terrainRhiPipelines->transparentPipeline(),
                                         m_shared->terrainRhiPipelines->transparentBindGroup());
    }

    commandList.endRendering();
    if (ctx.debugService != nullptr) {
        ctx.debugService->endGpuTimer(commandList, gpuTimer);
    }
    return true;
}

bool DeferredPipeline::hasGenericTransparentGeometry() const {
    return m_transparentPassPlan.hasGeneric() ||
           (m_shared != nullptr && m_shared->deferredGeometryProvider != nullptr &&
            m_shared->deferredGeometryProvider->hasTransparentGeometry());
}

void DeferredPipeline::commitDeferredHistoryState() {
    if (!m_shared || !m_shared->deferredTargets) {
        return;
    }
    auto& targets = *m_shared->deferredTargets;
    if (!targets.isReady()) {
        return;
    }
    targets.swapHistory();
    targets.swapSsaoHistory();
    targets.swapSsgiHistory();
}

bool DeferredPipeline::recordParticlesPass(RhiCommandList& commandList, const FrameContext& ctx) {
    if (!m_currentSettings.weather.particlesEnabled || m_gameplaySnapshot == nullptr) {
        return true;
    }
    if (!m_shared || !m_shared->particleSystem || !m_resources || !m_shared->deferredTargets || !m_shared->rhiDevice) {
        return false;
    }
    auto& targets = *m_shared->deferredTargets;

    RhiDevice& rhiDevice = *m_shared->rhiDevice;
    if (!targets.ensureSceneCompositeTextureView(rhiDevice) || !targets.ensureReactiveMaskTextureView(rhiDevice) ||
        !targets.ensureTransparencyMaskTextureView(rhiDevice)) {
        return false;
    }

    RhiColorAttachment colorAttachments[3];
    colorAttachments[0].view = targets.sceneCompositeTextureViewHandle();
    colorAttachments[0].loadOp = RhiLoadOp::Load;
    colorAttachments[0].storeOp = RhiStoreOp::Store;
    colorAttachments[1].view = targets.reactiveMaskTextureViewHandle();
    colorAttachments[1].loadOp = RhiLoadOp::Load;
    colorAttachments[1].storeOp = RhiStoreOp::Store;
    colorAttachments[2].view = targets.transparencyMaskTextureViewHandle();
    colorAttachments[2].loadOp = RhiLoadOp::Load;
    colorAttachments[2].storeOp = RhiStoreOp::Store;

    RhiRenderingInfo renderingInfo;
    renderingInfo.debugName = "Particles.SceneComposite";
    renderingInfo.renderArea = {0, 0, static_cast<uint32_t>(std::max(1, targets.width())),
                                static_cast<uint32_t>(std::max(1, targets.height()))};
    renderingInfo.colorAttachments = colorAttachments;
    renderingInfo.colorAttachmentCount = 3u;

    const GpuTimerSegmentToken gpuTimer = ctx.debugService != nullptr
                                              ? ctx.debugService->beginGpuTimer(commandList, GpuTimerPass::Transparent)
                                              : GpuTimerSegmentToken{};
    m_shared->particleSystem->prepareFrame(ctx.camera.view, m_gameplaySnapshot->particles, commandList);
    commandList.beginRendering(renderingInfo);

    const glm::mat4& viewProj =
        usesTemporalProjectionJitter(m_currentSettings.upscale.type, m_currentSettings.taa.enabled)
            ? ctx.camera.jitteredViewProj
            : ctx.camera.viewProj;
    const glm::vec2 screenSize(static_cast<float>(std::max(1, targets.width())),
                               static_cast<float>(std::max(1, targets.height())));

    m_shared->particleSystem->renderToSceneResolved(commandList, targets.voxelLightTextureHandle(),
                                                    targets.depthTextureHandle(), viewProj, screenSize,
                                                    ctx.preExposure);

    commandList.endRendering();
    if (ctx.debugService != nullptr) {
        ctx.debugService->endGpuTimer(commandList, gpuTimer);
    }
    return true;
}

FrameOutput DeferredPipeline::buildFrameOutput(const FrameContext& ctx) {
    FrameOutput output;

    if (m_shared && m_shared->deferredTargets) {
        output.sceneColor = m_shared->deferredTargets->currentSceneColorTextureHandle();
        output.sceneDepth = m_shared->deferredTargets->depthTextureHandle();
        output.gbufferDepth = m_shared->deferredTargets->depthTextureHandle();
        output.weatherMask = m_shared->deferredTargets->weatherMaskTextureHandle();
        output.reactiveMask = m_shared->deferredTargets->reactiveMaskTextureHandle();
        output.transparencyMask = m_shared->deferredTargets->transparencyMaskTextureHandle();
    }

    output.hasDeferredInputs = m_deferredFrameActive;
    output.hasDebugView = (m_debugPass != nullptr);
    output.skipPostProcess = false;
    output.rtgiRawDiffuse = m_rtgiRawDiffuseTexture;
    output.nrdDiffuse = m_nrdDiffuseTexture;
    output.rtgiLeakageNormal = m_rtgiLeakageGuidesCaptured ? m_rtgiLeakageNormalValidationTexture : RhiTextureHandle{};
    output.rtgiLeakageViewZ = m_rtgiLeakageGuidesCaptured ? m_rtgiLeakageViewZValidationTexture : RhiTextureHandle{};
    output.nrdDiffuseEncoding = m_currentSettings.nrd.method == NrdDiffuseMethod::Reblur
                                    ? NrdDiffuseOutputEncoding::ReblurYCoCg
                                    : NrdDiffuseOutputEncoding::LinearRgb;
    output.nrdDiffuseToPreExposedScale = ctx.preExposure;
    output.hasRtgiRawDiffuse = output.rtgiRawDiffuse.isValid();
    output.hasNrdDiffuse = output.nrdDiffuse.isValid();
    output.hasRtgiLeakageGuides =
        m_rtgiLeakageGuidesCaptured && output.hasNrdDiffuse && output.rtgiLeakageNormal.isValid() &&
        output.rtgiLeakageViewZ.isValid();

    return output;
}
