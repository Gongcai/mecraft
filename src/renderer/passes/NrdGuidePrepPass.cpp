#include "NrdGuidePrepPass.h"

#include "renderer/core/RenderScene.h"
#include "renderer/debug/RenderDebugService.h"
#include "renderer/rhi/RhiCommandList.h"
#include "renderer/rhi/RhiDevice.h"
#include "renderer/rhi/RhiShaderSourceLoader.h"

#include <cmath>
#include <optional>

namespace {
struct alignas(16) NrdGuidePrepPushConstants final {
    glm::mat4 inverseProjection{1.0f};
    glm::mat4 currentClipToPreviousView{1.0f};
    glm::vec4 renderExtentInvalidViewZAndHistory{1.0f};
    glm::vec4 flags{0.0f};
};
static_assert(sizeof(NrdGuidePrepPushConstants) == 160u);

[[nodiscard]] bool sameHandle(const RhiTextureViewHandle lhs, const RhiTextureViewHandle rhs) {
    return lhs.index == rhs.index && lhs.generation == rhs.generation;
}

[[nodiscard]] bool finiteMatrix(const glm::mat4& matrix) {
    for (uint32_t column = 0u; column < 4u; ++column) {
        for (uint32_t row = 0u; row < 4u; ++row) {
            if (!std::isfinite(matrix[column][row])) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool textureViewMatches(RhiDevice& rhiDevice, const RhiTextureViewHandle view,
                                      const RhiTextureFormat format, const RhiTextureUsage requiredUsage,
                                      const uint32_t width, const uint32_t height) {
    RhiTextureViewDesc viewDesc;
    RhiTextureDesc textureDesc;
    return view.isValid() && rhiDevice.getTextureViewDesc(view, viewDesc) &&
           rhiDevice.getTextureDesc(viewDesc.texture, textureDesc) &&
           viewDesc.viewType == RhiTextureViewType::Texture2D && viewDesc.format == format && viewDesc.baseMip == 0u &&
           viewDesc.mipCount == 1u && viewDesc.baseLayer == 0u && viewDesc.layerCount == 1u &&
           textureDesc.dimension == RhiTextureDimension::Texture2D && textureDesc.format == format &&
           textureDesc.width == width && textureDesc.height == height && textureDesc.depthOrLayers == 1u &&
           textureDesc.mipLevels == 1u && textureDesc.sampleCount == 1u &&
           (textureDesc.usage & rhiFlag(requiredUsage)) != 0u;
}
} // namespace

void NrdGuidePrepPass::shutdown() {
    destroyRhiResources();
    m_stats = {};
}

RgPassHandle NrdGuidePrepPass::addGraphPass(RenderGraph& graph, const FrameContext& ctx, const Settings& settings,
                                            const GraphResources& resources, const RgPassHandle dependency) {
    if (!dependency.isValid() || ctx.shared == nullptr || ctx.shared->rhiDevice == nullptr ||
        ctx.shared->rhiDevice->backend() != RhiBackend::Vulkan || !ctx.temporalExtents.renderExtent.isValid() ||
        !ctx.shared->rhiDevice->capabilities().storageImageExtendedFormats || !std::isfinite(settings.denoisingRange) ||
        settings.denoisingRange <= 0.0f || !resources.depth.isValid() || !resources.normalAo.isValid() ||
        !resources.material.isValid() || !resources.velocity.isValid() || !resources.perObjectVelocity.isValid() ||
        !resources.motion.isValid() || !resources.normalRoughness.isValid() || !resources.viewZ.isValid() ||
        !resources.reprojectionCoverage.isValid() ||
        (settings.writeLeakageGuides && (!resources.leakageNormal.isValid() || !resources.leakageViewZ.isValid()))) {
        return {};
    }

    const FrameContext* frame = &ctx;
    const GraphResources frameResources = resources;
    RenderGraphPassBuilder guide = graph.addPass({"NRD.GuidePrep", RgPassType::Compute, RhiQueueType::Graphics});
    guide.dependsOn(dependency)
        .readTexture(resources.depth, RhiResourceState::DepthRead)
        .readTexture(resources.normalAo, RhiResourceState::ShaderRead)
        .readTexture(resources.material, RhiResourceState::ShaderRead)
        .readTexture(resources.velocity, RhiResourceState::ShaderRead)
        .readTexture(resources.perObjectVelocity, RhiResourceState::ShaderRead)
        .writeTexture(resources.motion, RhiResourceState::ShaderWrite)
        .writeTexture(resources.normalRoughness, RhiResourceState::ShaderWrite)
        .writeTexture(resources.viewZ, RhiResourceState::ShaderWrite)
        .writeTexture(resources.reprojectionCoverage, RhiResourceState::ShaderWrite);
    if (settings.writeLeakageGuides) {
        guide.writeTexture(resources.leakageNormal, RhiResourceState::ShaderWrite)
            .writeTexture(resources.leakageViewZ, RhiResourceState::ShaderWrite);
    }
    guide.setExecute([this, frame, settings, frameResources](RgPassContext& pass) {
        const GuideViews views{
            pass.textureView(frameResources.depth),
            pass.textureView(frameResources.normalAo),
            pass.textureView(frameResources.material),
            pass.textureView(frameResources.velocity),
            pass.textureView(frameResources.perObjectVelocity),
            pass.textureView(frameResources.motion),
            pass.textureView(frameResources.normalRoughness),
            pass.textureView(frameResources.viewZ),
            pass.textureView(frameResources.reprojectionCoverage),
            settings.writeLeakageGuides ? pass.textureView(frameResources.leakageNormal) : RhiTextureViewHandle{},
            settings.writeLeakageGuides ? pass.textureView(frameResources.leakageViewZ) : RhiTextureViewHandle{}};
        return recordGuide(pass.commandList(), *frame, settings, views);
    });
    return guide.handle();
}

bool NrdGuidePrepPass::recordGuide(RhiCommandList& commandList, const FrameContext& ctx, const Settings& settings,
                                   const GuideViews& views) {
    glm::mat4 projection = ctx.camera.projection;
    if (settings.useJitteredProjection) {
        for (uint32_t column = 0u; column < 4u; ++column) {
            projection[column][0] += ctx.jitter.projectionOffset.x * ctx.camera.projection[column][3];
            projection[column][1] += ctx.jitter.projectionOffset.y * ctx.camera.projection[column][3];
        }
    }
    const glm::mat4 inverseProjection = glm::inverse(projection);
    glm::mat4 currentViewRotation = ctx.camera.view;
    glm::mat4 previousViewRotation = ctx.prevCamera.view;
    currentViewRotation[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    previousViewRotation[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    const glm::mat4 currentClipToPreviousView =
        previousViewRotation * glm::translate(glm::mat4(1.0f), ctx.camera.position - ctx.prevCamera.position) *
        glm::inverse(currentViewRotation) * inverseProjection;
    const TemporalExtent extent = ctx.temporalExtents.renderExtent;
    if (ctx.shared == nullptr || ctx.shared->rhiDevice == nullptr || !finiteMatrix(inverseProjection) ||
        !finiteMatrix(currentClipToPreviousView) ||
        !ensurePipeline(*ctx.shared->rhiDevice, settings.writeLeakageGuides) ||
        !ensureBindGroup(*ctx.shared->rhiDevice, settings.writeLeakageGuides, views, extent.width, extent.height)) {
        return false;
    }

    NrdGuidePrepPushConstants pushConstants;
    pushConstants.inverseProjection = inverseProjection;
    pushConstants.currentClipToPreviousView = currentClipToPreviousView;
    pushConstants.renderExtentInvalidViewZAndHistory =
        glm::vec4(static_cast<float>(extent.width), static_cast<float>(extent.height), settings.denoisingRange * 2.0f,
                  settings.historyValid ? 1.0f : 0.0f);
    pushConstants.flags.x = settings.useVoxelGeometricNormal ? 1.0f : 0.0f;

    const PipelineVariant& variant = settings.writeLeakageGuides ? m_leakageVariant : m_standardVariant;
    const GpuTimerSegmentToken gpuTimer = ctx.debugService != nullptr
                                              ? ctx.debugService->beginGpuTimer(commandList, GpuTimerPass::NrdGuidePrep)
                                              : GpuTimerSegmentToken{};
    commandList.setComputePipeline(variant.pipeline);
    commandList.setBindGroup(0u, variant.bindGroup);
    commandList.pushConstants(&pushConstants, sizeof(pushConstants), rhiFlag(RhiShaderStage::Compute));
    commandList.dispatch((extent.width + 7u) / 8u, (extent.height + 7u) / 8u, 1u);
    if (ctx.debugService != nullptr) {
        ctx.debugService->endGpuTimer(commandList, gpuTimer);
    }

    m_stats.dispatched = true;
    m_stats.width = extent.width;
    m_stats.height = extent.height;
    m_stats.denoisingRange = settings.denoisingRange;
    return true;
}

bool NrdGuidePrepPass::ensurePipeline(RhiDevice& rhiDevice, const bool writeLeakageGuides) {
    if (m_rhiDevice != nullptr && m_rhiDevice != &rhiDevice) {
        destroyRhiResources();
    }
    m_rhiDevice = &rhiDevice;

    if (!m_sampler.isValid()) {
        RhiSamplerDesc samplerDesc;
        samplerDesc.minFilter = RhiFilter::Nearest;
        samplerDesc.magFilter = RhiFilter::Nearest;
        samplerDesc.mipmapMode = RhiMipmapMode::Nearest;
        samplerDesc.addressU = RhiAddressMode::ClampToEdge;
        samplerDesc.addressV = RhiAddressMode::ClampToEdge;
        samplerDesc.addressW = RhiAddressMode::ClampToEdge;
        m_sampler = rhiDevice.createSampler(samplerDesc);
        if (!m_sampler.isValid()) {
            destroyRhiResources();
            return false;
        }
    }

    PipelineVariant& variant = writeLeakageGuides ? m_leakageVariant : m_standardVariant;
    if (variant.pipeline.isValid()) {
        return true;
    }

    renderer::rhi::RhiShaderSourceOptions sourceOptions;
    if (writeLeakageGuides) {
        sourceOptions.preprocessorDefinitions.emplace_back("MECRAFT_NRD_GUIDE_PREP_LEAKAGE_GUIDES");
    }
    const std::optional<std::string> source =
        renderer::rhi::loadShaderSource("assets/shaders/nrd_guide_prep.comp", sourceOptions);
    if (!source.has_value()) {
        destroyPipelineVariant(variant);
        return false;
    }
    RhiShaderDesc shaderDesc;
    shaderDesc.debugName = writeLeakageGuides ? "NRD.GuidePrep.Leakage.Compute" : "NRD.GuidePrep.Compute";
    shaderDesc.stage = RhiShaderStage::Compute;
    shaderDesc.source = source->c_str();
    shaderDesc.sourceSize = source->size();
    variant.shader = rhiDevice.createShader(shaderDesc);
    if (!variant.shader.isValid()) {
        destroyPipelineVariant(variant);
        return false;
    }

    const uint32_t bindingCount = writeLeakageGuides ? 11u : 9u;
    RhiBindGroupLayoutDesc layoutDesc;
    layoutDesc.debugName = writeLeakageGuides ? "NRD.GuidePrep.Leakage.BindGroupLayout" : "NRD.GuidePrep.BindGroupLayout";
    for (uint32_t binding = 0u; binding < 5u; ++binding) {
        layoutDesc.entries.push_back(
            {binding, RhiBindingType::CombinedTextureSampler, rhiFlag(RhiShaderStage::Compute), 1u});
    }
    for (uint32_t binding = 5u; binding < bindingCount; ++binding) {
        layoutDesc.entries.push_back({binding, RhiBindingType::StorageTexture, rhiFlag(RhiShaderStage::Compute), 1u});
    }
    variant.bindGroupLayout = rhiDevice.createBindGroupLayout(layoutDesc);
    if (!variant.bindGroupLayout.isValid()) {
        destroyPipelineVariant(variant);
        return false;
    }

    RhiPipelineLayoutDesc pipelineLayoutDesc;
    pipelineLayoutDesc.debugName =
        writeLeakageGuides ? "NRD.GuidePrep.Leakage.PipelineLayout" : "NRD.GuidePrep.PipelineLayout";
    pipelineLayoutDesc.bindGroupLayouts.push_back(variant.bindGroupLayout);
    pipelineLayoutDesc.pushConstantBytes = sizeof(NrdGuidePrepPushConstants);
    pipelineLayoutDesc.pushConstantStages = rhiFlag(RhiShaderStage::Compute);
    variant.pipelineLayout = rhiDevice.createPipelineLayout(pipelineLayoutDesc);
    if (!variant.pipelineLayout.isValid()) {
        destroyPipelineVariant(variant);
        return false;
    }

    RhiComputePipelineDesc pipelineDesc;
    pipelineDesc.debugName = writeLeakageGuides ? "NRD.GuidePrep.Leakage.Pipeline" : "NRD.GuidePrep.Pipeline";
    pipelineDesc.computeShader = variant.shader;
    pipelineDesc.layout = variant.pipelineLayout;
    variant.pipeline = rhiDevice.createComputePipeline(pipelineDesc);
    if (!variant.pipeline.isValid()) {
        destroyPipelineVariant(variant);
        return false;
    }
    return true;
}

bool NrdGuidePrepPass::ensureBindGroup(RhiDevice& rhiDevice, const bool writeLeakageGuides, const GuideViews& views,
                                       const uint32_t width, const uint32_t height) {
    PipelineVariant& variant = writeLeakageGuides ? m_leakageVariant : m_standardVariant;
    const uint32_t bindingCount = writeLeakageGuides ? 11u : 9u;
    const std::array<RhiTextureViewHandle, 11u> boundViews{
        views.depth,  views.normalAo,        views.material, views.velocity,
        views.perObjectVelocity, views.motion, views.normalRoughness, views.viewZ,
        views.reprojectionCoverage, views.leakageNormal, views.leakageViewZ};
    const std::array<RhiTextureFormat, 11u> formats{
        RhiTextureFormat::Depth32Float, RhiTextureFormat::Rgb10A2Unorm, RhiTextureFormat::Rgba8Unorm,
        RhiTextureFormat::Rg16Float, RhiTextureFormat::Rgba16Float, RhiTextureFormat::Rgba16Float,
        RhiTextureFormat::Rgb10A2Unorm, RhiTextureFormat::R32Float, RhiTextureFormat::R8Unorm,
        RhiTextureFormat::Rgba16Float, RhiTextureFormat::Rgba16Float};
    for (uint32_t index = 0u; index < bindingCount; ++index) {
        const RhiTextureUsage usage = index < 5u ? RhiTextureUsage::Sampled : RhiTextureUsage::Storage;
        if (!textureViewMatches(rhiDevice, boundViews[index], formats[index], usage, width, height)) {
            return false;
        }
    }

    bool unchanged = variant.bindGroup.isValid();
    for (uint32_t index = 0u; index < bindingCount; ++index) {
        unchanged = unchanged && sameHandle(variant.boundViews[index], boundViews[index]);
    }
    if (unchanged) {
        return true;
    }
    if (variant.bindGroup.isValid()) {
        rhiDevice.destroyBindGroup(variant.bindGroup);
        variant.bindGroup = {};
    }

    RhiBindGroupDesc bindGroupDesc;
    bindGroupDesc.layout = variant.bindGroupLayout;
    for (uint32_t binding = 0u; binding < 5u; ++binding) {
        RhiBindGroupEntry entry;
        entry.binding = binding;
        entry.resource.combinedTextureSampler = {boundViews[binding], m_sampler};
        bindGroupDesc.entries.push_back(entry);
    }
    for (uint32_t binding = 5u; binding < bindingCount; ++binding) {
        RhiBindGroupEntry entry;
        entry.binding = binding;
        entry.resource.textureView = boundViews[binding];
        bindGroupDesc.entries.push_back(entry);
    }
    variant.bindGroup = rhiDevice.createBindGroup(bindGroupDesc);
    if (!variant.bindGroup.isValid()) {
        variant.boundViews = {};
        return false;
    }
    variant.boundViews = boundViews;
    return true;
}

void NrdGuidePrepPass::destroyPipelineVariant(PipelineVariant& variant) {
    if (m_rhiDevice != nullptr) {
        if (variant.bindGroup.isValid()) {
            m_rhiDevice->destroyBindGroup(variant.bindGroup);
        }
        if (variant.pipeline.isValid()) {
            m_rhiDevice->destroyPipeline(variant.pipeline);
        }
        if (variant.pipelineLayout.isValid()) {
            m_rhiDevice->destroyPipelineLayout(variant.pipelineLayout);
        }
        if (variant.bindGroupLayout.isValid()) {
            m_rhiDevice->destroyBindGroupLayout(variant.bindGroupLayout);
        }
        if (variant.shader.isValid()) {
            m_rhiDevice->destroyShader(variant.shader);
        }
    }
    variant = {};
}

void NrdGuidePrepPass::destroyRhiResources() {
    destroyPipelineVariant(m_standardVariant);
    destroyPipelineVariant(m_leakageVariant);
    if (m_rhiDevice != nullptr && m_sampler.isValid()) {
        m_rhiDevice->destroySampler(m_sampler);
    }
    m_rhiDevice = nullptr;
    m_sampler = {};
}
