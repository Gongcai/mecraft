#include "WaterCompositePass.h"
#include "../targets/DeferredRenderTargets.h"
#include "../mesh/TerrainRhiPipelineSet.h"
#include "../mesh/WorldRenderBuffer.h"
#include "../core/RenderScene.h"
#include "../renderers/GameplaySkyRenderer.h"
#include "../debug/RenderDebugService.h"
#include "../rhi/RhiCommandList.h"
#include "../rhi/RhiDevice.h"
#include "../rhi/RhiResources.h"
#include "../../resource/GameResources.h"

#include <algorithm>

void WaterCompositePass::init(GameResources& resources) {
    m_resources = &resources;
}

void WaterCompositePass::shutdown() {
    m_resources = nullptr;
}

bool WaterCompositePass::recordGraphPass(const FrameContext& ctx, const RenderSettings& settings,
                                         DeferredRenderTargets& targets, const bool deferredFrameActive,
                                         const bool preTemporalResolve, const bool transparentCompositeEnabled,
                                         const bool waterEffectsEnabled, const bool rainSurfaceRipplesEnabled,
                                         const bool volumetricFogActive, RhiCommandList& commandList,
                                         WorldRenderBuffer& worldRenderBuffer,
                                         const std::vector<DrawBatchEntry>& transparentBatch,
                                         const TransparentPassPlan& transparentPlan) {
    if (!waterEffectsEnabled || !transparentPlan.hasWater()) {
        return true;
    }
    if (m_resources == nullptr || ctx.shared == nullptr || ctx.shared->rhiDevice == nullptr ||
        ctx.shared->terrainRhiPipelines == nullptr) {
        return false;
    }

    RhiDevice& rhiDevice = *ctx.shared->rhiDevice;
    const bool deferredInputsEnabled = deferredFrameActive && targets.isReady();
    const bool compositeInputsEnabled = deferredInputsEnabled && (preTemporalResolve || transparentCompositeEnabled);

    RhiColorAttachment colorAttachments[3];
    RhiDepthStencilAttachment depthAttachment;
    RhiRenderingInfo renderingInfo;
    if (compositeInputsEnabled) {
        if (!targets.ensureTransparentCompositeTextureViews(rhiDevice) ||
            !targets.ensureReactiveMaskTextureView(rhiDevice) ||
            !targets.ensureTransparencyMaskTextureView(rhiDevice)) {
            return false;
        }
        colorAttachments[0].view = targets.transparentCompositeTextureViewHandle();
        colorAttachments[1].view = targets.reactiveMaskTextureViewHandle();
        colorAttachments[2].view = targets.transparencyMaskTextureViewHandle();
        depthAttachment.view = targets.transparentCompositeDepthTextureViewHandle();
        renderingInfo.debugName = "WaterComposite.TransparentComposite";
        renderingInfo.renderArea = {0, 0, static_cast<uint32_t>(std::max(1, targets.width())),
                                    static_cast<uint32_t>(std::max(1, targets.height()))};
    } else if (deferredFrameActive) {
        if (!ctx.sceneCaptureColorView.isValid() || !ctx.sceneCaptureDepthView.isValid() ||
            !targets.ensureReactiveMaskTextureView(rhiDevice) ||
            !targets.ensureTransparencyMaskTextureView(rhiDevice)) {
            return false;
        }
        colorAttachments[0].view = ctx.sceneCaptureColorView;
        colorAttachments[1].view = targets.reactiveMaskTextureViewHandle();
        colorAttachments[2].view = targets.transparencyMaskTextureViewHandle();
        depthAttachment.view = ctx.sceneCaptureDepthView;
        renderingInfo.debugName = "WaterComposite.SceneCapture";
        renderingInfo.renderArea = {0, 0, ctx.temporalExtents.renderExtent.width,
                                    ctx.temporalExtents.renderExtent.height};
    } else {
        return true;
    }

    for (RhiColorAttachment& attachment : colorAttachments) {
        attachment.loadOp = RhiLoadOp::Load;
        attachment.storeOp = RhiStoreOp::Store;
    }
    depthAttachment.depthLoadOp = RhiLoadOp::Load;
    depthAttachment.depthStoreOp = RhiStoreOp::Store;
    renderingInfo.colorAttachments = colorAttachments;
    renderingInfo.colorAttachmentCount = 3u;
    renderingInfo.depthStencilAttachment = &depthAttachment;

    std::vector<const DrawBatchEntry*> waterEntries;
    waterEntries.reserve(transparentBatch.size());
    for (const DrawBatchEntry& entry : transparentBatch) {
        if (entry.kind == TransparentBatchKind::Water) {
            waterEntries.push_back(&entry);
        }
    }
    std::sort(waterEntries.begin(), waterEntries.end(),
              [](const DrawBatchEntry* lhs, const DrawBatchEntry* rhs) { return lhs->distanceSq > rhs->distanceSq; });
    if (waterEntries.empty()) {
        return true;
    }

    worldRenderBuffer.clearWaterCommands();
    for (const DrawBatchEntry* entry : waterEntries) {
        worldRenderBuffer.addWater(entry->range);
    }

    const bool useJitteredWater =
        preTemporalResolve && usesTemporalProjectionJitter(settings.upscale.type, settings.taa.enabled);
    TerrainWaterFrameData waterFrame;
    waterFrame.view = ctx.camera.view;
    waterFrame.viewProj = useJitteredWater ? ctx.camera.jitteredViewProj : ctx.camera.viewProj;
    waterFrame.invViewProj = useJitteredWater ? ctx.camera.jitteredInvViewProj : ctx.camera.invViewProj;
    waterFrame.cameraPos = ctx.camera.position;
    waterFrame.nearPlane = ctx.camera.nearPlane;
    waterFrame.farPlane = ctx.camera.farPlane;
    waterFrame.animationTime = ctx.animationTime;
    waterFrame.shaderTime = ctx.shaderTime;
    waterFrame.sunDirection = ctx.skyColors.sunDirection;
    waterFrame.moonDirection = ctx.skyColors.moonDirection;
    waterFrame.sunLightColor = ctx.skyColors.sunLightColor;
    waterFrame.moonLightColor = ctx.skyColors.moonLightColor;
    waterFrame.skyAmbientColor = ctx.skyColors.skyAmbientColor;
    waterFrame.skyIntensity = ctx.skyIntensity;
    waterFrame.moonVisibility = ctx.skyColors.moonVisibility;
    waterFrame.moonPhaseFlux = GameplaySkyRenderer::computeMoonPhaseFlux(ctx.skyColors.moonPhaseAngle);
    waterFrame.weatherWetness = ctx.weather.wetness;
    waterFrame.skyWetness = ctx.weather.skyWetness;
    waterFrame.fogWetness = ctx.weather.fogWetness;
    waterFrame.cloudWetness = ctx.weather.cloudWetness;
    waterFrame.surfaceWetness = ctx.weather.surfaceWetness;
    waterFrame.waterAbsorption = settings.transparent.waterAbsorption;
    waterFrame.waterIOR = settings.transparent.waterIOR;
    waterFrame.waterWaveHeight = settings.transparent.waterWaveHeight;
    waterFrame.waterWaveSpeed = settings.transparent.waterWaveSpeed;
    waterFrame.waterFogDensity = settings.transparent.waterFogDensity;
    waterFrame.waterScatterStrength = settings.transparent.waterScatterStrength;
    waterFrame.waterScatterAnisotropy = settings.transparent.waterScatterAnisotropy;
    waterFrame.underwaterFogDensity = settings.transparent.underwaterFogDensity;
    waterFrame.volumetricMaxDistance = ctx.volumetric.maxDistance;
    waterFrame.frameIndex = ctx.frameIndex;
    waterFrame.skyCaptureEnabled = deferredFrameActive;
    waterFrame.compositeInputsEnabled = compositeInputsEnabled;
    waterFrame.depthSofteningEnabled = deferredInputsEnabled;
    waterFrame.volumetricFogActive = volumetricFogActive;
    waterFrame.freezeBias = settings.volumetric.freezeBias;
    waterFrame.rainSurfaceRipplesEnabled = rainSurfaceRipplesEnabled;
    waterFrame.eyeInWater = ctx.eyeInWater;
    waterFrame.preExposure = ctx.preExposure;

    const GpuTimerSegmentToken gpuTimer = ctx.debugService != nullptr
                                              ? ctx.debugService->beginGpuTimer(commandList, GpuTimerPass::Water)
                                              : GpuTimerSegmentToken{};
    if (!ctx.shared->terrainRhiPipelines->prepareWater(commandList, *m_resources, targets, waterFrame) ||
        !worldRenderBuffer.prepareRhiWater(commandList, ctx.shared->terrainRhiPipelines->waterMetadataLayout())) {
        if (ctx.debugService != nullptr) {
            ctx.debugService->cancelGpuTimer(gpuTimer);
        }
        return false;
    }

    commandList.beginRendering(renderingInfo);
    worldRenderBuffer.recordRhiWater(commandList, ctx.shared->terrainRhiPipelines->waterPipeline(),
                                     ctx.shared->terrainRhiPipelines->waterBindGroup());
    worldRenderBuffer.mergeSceneWaterFrameStats();
    commandList.endRendering();
    if (ctx.debugService != nullptr) {
        ctx.debugService->endGpuTimer(commandList, gpuTimer);
    }
    return true;
}
