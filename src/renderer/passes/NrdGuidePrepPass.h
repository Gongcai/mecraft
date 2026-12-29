#ifndef MECRAFT_NRD_GUIDE_PREP_PASS_H
#define MECRAFT_NRD_GUIDE_PREP_PASS_H

#include "RenderPass.h"
#include "renderer/core/FrameContext.h"
#include "renderer/rhi/RhiHandles.h"
#include "renderer/rhi/RhiRenderGraph.h"

#include <array>
#include <cstdint>

class RhiCommandList;
class RhiDevice;

/// Converts the deferred G-buffer into the fixed NRD diffuse guide encodings.
class NrdGuidePrepPass final : public RenderPass {
public:
    /// Deferred inputs and graph-owned NRD guide outputs.
    struct GraphResources final {
        RgTextureHandle depth;
        RgTextureHandle normalAo;
        RgTextureHandle material;
        RgTextureHandle velocity;
        RgTextureHandle perObjectVelocity;
        RgTextureHandle motion;
        RgTextureHandle normalRoughness;
        RgTextureHandle viewZ;
        RgTextureHandle reprojectionCoverage;
        RgTextureHandle leakageNormal;
        RgTextureHandle leakageViewZ;
    };

    /// Explicit projection and valid-depth range used to prepare one guide frame.
    struct Settings final {
        float denoisingRange = 500.0f;
        bool historyValid = false;
        // Selects the projection used by the G-buffer depth reconstruction.
        // The NRD common matrices remain non-jittered, while the guide must
        // match the projection that produced the current and previous depth.
        bool useJitteredProjection = false;
        // Uses the axis-aligned voxel surface normal for leakage diagnostics.
        // NRD normal/roughness continues to use the G-buffer shading normal.
        bool useVoxelGeometricNormal = false;
        // Writes the optional validation leakage guide textures (bindings 8 and 9).
        // Normal production frames leave this disabled so zero leakage outputs are bound or written.
        bool writeLeakageGuides = false;
    };

    /// Latest successfully recorded guide dispatch diagnostics.
    struct Stats final {
        bool dispatched = false;
        uint32_t width = 0u;
        uint32_t height = 0u;
        float denoisingRange = 0.0f;
    };

    void shutdown() override;
    [[nodiscard]] const char* name() const override { return "NRD Guide Prep"; }

    /// Adds one compute pass that writes NRD motion, normal/roughness, and linear View-Z guides.
    /// @param graph Render graph receiving the guide declaration.
    /// @param ctx Current frame matrices and render extent.
    /// @param settings Projection selection and finite denoising range.
    /// @param resources Deferred inputs and fixed-format NRD outputs.
    /// @param dependency Pass that completed the G-buffer and dense velocity.
    /// @return Guide pass handle, or an invalid handle when the contract is invalid.
    [[nodiscard]] RgPassHandle addGraphPass(RenderGraph& graph, const FrameContext& ctx, const Settings& settings,
                                            const GraphResources& resources, RgPassHandle dependency);

    /// Returns diagnostics for the latest successfully recorded dispatch.
    [[nodiscard]] const Stats& stats() const { return m_stats; }

private:
    struct GuideViews final {
        RhiTextureViewHandle depth;
        RhiTextureViewHandle normalAo;
        RhiTextureViewHandle material;
        RhiTextureViewHandle velocity;
        RhiTextureViewHandle perObjectVelocity;
        RhiTextureViewHandle motion;
        RhiTextureViewHandle normalRoughness;
        RhiTextureViewHandle viewZ;
        RhiTextureViewHandle reprojectionCoverage;
        RhiTextureViewHandle leakageNormal;
        RhiTextureViewHandle leakageViewZ;
    };

    struct PipelineVariant final {
        RhiShaderHandle shader;
        RhiBindGroupLayoutHandle bindGroupLayout;
        RhiPipelineLayoutHandle pipelineLayout;
        RhiPipelineHandle pipeline;
        RhiBindGroupHandle bindGroup;
        std::array<RhiTextureViewHandle, 11u> boundViews{};
    };

    [[nodiscard]] bool recordGuide(RhiCommandList& commandList, const FrameContext& ctx, const Settings& settings,
                                   const GuideViews& views);
    [[nodiscard]] bool ensurePipeline(RhiDevice& rhiDevice, bool writeLeakageGuides);
    [[nodiscard]] bool ensureBindGroup(RhiDevice& rhiDevice, bool writeLeakageGuides, const GuideViews& views,
                                       uint32_t width, uint32_t height);
    void destroyPipelineVariant(PipelineVariant& variant);
    void destroyRhiResources();

    RhiDevice* m_rhiDevice = nullptr;
    RhiSamplerHandle m_sampler;
    PipelineVariant m_standardVariant;
    PipelineVariant m_leakageVariant;
    Stats m_stats;
};

#endif // MECRAFT_NRD_GUIDE_PREP_PASS_H
