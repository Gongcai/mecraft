#ifndef MECRAFT_RENDER_SETTINGS_H
#define MECRAFT_RENDER_SETTINGS_H

#include "renderer/contracts/RtgiSamplingContract.h"

#include <glm/glm.hpp>

#include <cstdint>

/// Pipeline mode selection
enum class PipelineMode { Forward = 0, Deferred = 1 };

/// Shadow subsystem settings
struct ShadowSettings {
    bool enabled = true;
    bool softShadowsEnabled = true;
    bool pcssShadowsEnabled = true;
    bool contactShadowsEnabled = false;
    /// Update far cascades (2/3) on alternating frames; they cover 46m+
    /// where one frame of light/camera staleness is not resolvable.
    bool farCascadeInterleaved = true;
    /// Tighten each cascade's caster set on the GPU: a compute pass re-tests
    /// every indirect draw against the cascade's light frustum with a small
    /// padding and zeroes draws the wide CPU binning kept conservatively.
    bool gpuCascadeCullEnabled = true;
    int resolution = 2048;
    float distance = 192.0f;
    float softness = 1.0f;
    float pcssStrength = 0.72f;
    float constantBias = 0.0007f;
    float slopeBias = 0.0022f;
    float normalOffset = 0.035f;
    float contactShadowStrength = 0.12f;
    // R8: Cloud shadow settings moved to CloudSettings to avoid duplication
};

/// SSAO subsystem settings
struct SsaoSettings {
    bool enabled = true;
    /// Run the SSAO chain on the async compute queue (Vulkan devices with a
    /// dedicated compute queue and extended storage image formats only).
    bool asyncComputeEnabled = true;
    bool filterEnabled = true;
    bool temporalEnabled = true;
    float historyWeight = 0.85f;
    float radius = 0.6f;
    float strength = 0.75f;
    int samples = 8;
};

/// Screen-space global illumination settings.
struct SsgiSettings {
    bool enabled = true;
    bool temporalEnabled = true;
    bool denoiseEnabled = true;
    float historyWeight = 0.82f;
    float radius = 5.5f;
    float strength = 1.2f;
    float maxDistance = 16.0f;
    float thickness = 1.5f;
    float denoiseStrength = 0.85f;
    float radianceFilterStrength = 0.55f;
    float colorBleedStrength = 0.35f;
    int samples = 12;
    int denoiseIterations = 2;
};

/// Selects the fixed diffuse denoiser used for one NRD instance lifetime.
enum class NrdDiffuseMethod { Relax = 0, Reblur = 1 };

/// Selects one explicit alpha-tested terrain traversal implementation for RTGI BLAS builds.
enum class RtgiCutoutTraversalMode { CandidateLoop = 0, OpacityMicromap = 1 };

/// Ray-traced diffuse global illumination controls.
struct RtgiSettings {
    bool enabled = false;
    /// Advances raw samples without NRD only for the explicit offline Reference runner.
    bool referenceSamplingEnabled = false;
    RtgiCutoutTraversalMode cutoutTraversal = RtgiCutoutTraversalMode::CandidateLoop;
    float intensity = 1.0f;
    float maxRayDistance = 64.0f;
    float maxShadowRayDistance = 128.0f;
    float minimumRayOriginBias = renderer::contracts::kRtgiMinimumRayOriginBias;
};

/// NVIDIA Real-time Denoiser controls for the RTGI diffuse signal.
struct NrdSettings {
    bool enabled = false;
    NrdDiffuseMethod method = NrdDiffuseMethod::Relax;
    float denoisingRange = 500.0f;
    // Guide depth is reconstructed with the same jittered projection that
    // produced the G-buffer; this threshold covers real reprojection error at
    // surface boundaries rather than a camera-jitter mismatch.
    float disocclusionThreshold = 0.02f;
    float disocclusionThresholdAlternate = 0.05f;
    int relaxAtrousIterations = 5;
    float reblurHitDistanceConstantScale = 3.0f;
    float reblurHitDistanceViewZScale = 0.1f;
    float reblurHitDistanceRoughnessScale = 20.0f;
    // REBLUR checkerboard 1 spp tracing with the noisy input packed into the left half.
    // Valid only when method is Reblur and reference sampling is disabled.
    bool checkerboardEnabled = false;
};

/// Validates the explicit NRD checkerboard setting against the selected denoiser and RTGI sampling mode.
/// @param nrd NRD diffuse denoiser settings.
/// @param rtgi RTGI diffuse controls that feed the denoiser.
/// @return True when checkerboard is disabled or uses REBLUR without reference sampling.
[[nodiscard]] constexpr bool nrdCheckerboardConfigurationValid(const NrdSettings& nrd, const RtgiSettings& rtgi) {
    return !nrd.checkerboardEnabled ||
           (nrd.method == NrdDiffuseMethod::Reblur && !rtgi.referenceSamplingEnabled);
}

/// Volumetric fog/light settings
struct VolumetricSettings {
    bool lightEnabled = true;
    bool uwLightEnabled = true;
    bool fogEnabled = true;
    bool skyRayEnabled = true;
    bool timeFadeEnabled = true;
    bool temporalEnabled = true;
    int qualityTier = 1; // 0=Low, 1=Medium, 2=High, 3=Ultra
    int fogSamples = 8;
    int updateInterval = 1; // 1=every frame, 2=half rate, stationary camera only
    float temporalWeight = 0.90f;
    float shadowBiasScale = 1.0f;
    float fogStrength = 1.0f;
    float underwaterLightStrength = 0.1f;
    float fogCenterHeight = 63.0f;
    float fogHeightSpread = 100.0f;
    float fogNoiseScale = 0.04f;
    float fogLightStrength = 0.2f;
    float fogDensityScale = 1.0f;
    float baseDensity = 1.0f;
    float maxDistance = 260.0f;
    // A/B testing
    bool freezeR1 = false;
    bool freezeBias = false;
};

/// Cloud settings
struct CloudSettings {
    bool shadowsEnabled = true;
    /// Dispatch the cloud raymarch on the async compute queue so it overlaps
    /// shadow/SSAO rasterization. Effective only on Vulkan devices exposing a
    /// dedicated compute queue; other configurations fall back to graphics.
    bool asyncComputeEnabled = true;
    int updateInterval = 2; // 1=every frame, 2=half rate, 3=third rate
    float shadowStrength = 0.0f;
    float shadowScale = 0.0045f;
    float shadowSpeed = 0.018f;
    float timeScale = 0.35f;
    float coverage = 0.35f;
    float density = 1.0f;
    float height = 1000.0f;
    float thickness = 1400.0f;
    float planarCoverage = 0.5f;
    float planarDensity = 1.0f;
    float planarAltitude = 7000.0f;
    float sceneCloudCompositeStrength = 0.85f;
};

/// Reflection/SSR settings
struct ReflectionSettings {
    bool filterEnabled = true;
    bool temporalEnabled = true;
    float historyWeight = 0.90f;
    float filterStrength = 1.0f;
    float sceneReflectionCompositeStrength = 1.0f;
};

/// Transparent and water composition settings
struct TransparentSettings {
    bool waterEffectsEnabled = true;
    bool compositeEnabled = true;
    /// RGB Beer-Lambert absorption coefficients used by water fog and volumetric light.
    glm::vec3 waterAbsorption = glm::vec3(0.193f, 0.132f, 0.193f);
    /// Refractive index of water used by Fresnel and screen-space refraction.
    float waterIOR = 1.33f;
    /// Procedural wave normal displacement and animation speed.
    float waterWaveHeight = 1.0f;
    float waterWaveSpeed = 1.0f;
    /// Surface water fog density multiplier and forward-scattering strength.
    float waterFogDensity = 1.0f;
    float waterScatterStrength = 28.0f;
    float waterScatterAnisotropy = 0.65f;
    /// Underwater direct-light attenuation and volumetric scattering controls.
    float underwaterFogDensity = 0.1f;
    float underwaterScatterStrength = 8.0f;
    float underwaterScatterAnisotropy = 0.8f;
    float underwaterScatterAnisotropySecondary = 0.6f;
};

/// Block material sidecar texture settings.
struct BlockMaterialMapSettings {
    bool enabled = true;
    bool normalMapsEnabled = true;
    bool specularMapsEnabled = true;
    bool parallaxMapsEnabled = true;
    float parallaxDepth = 0.075f;
};

/// TAA settings
struct TaaSettings {
    bool enabled = true;
    float blendMin = 0.08f;
    float blendMax = 0.26f;
    // A/B testing
    bool forceZeroVelocity = false;
    bool freezeJitter = false;
};

/// Post-process settings
struct PostProcessSettings {
    // Bloom
    bool bloomEnabled = true;
    int bloomMipCount = 5;
    float bloomThreshold = 0.0f;
    float bloomStrength = 1.0f;
    bool bloomyFogEnabled = true;

    // Exposure
    bool autoExposureEnabled = true;
    float autoExposureMin = 0.001f;
    float autoExposureMax = 64.0f;
    float autoExposureSpeed = 1.0f;
    float autoExposureBias = 0.0f;
    float exposure = 12.0f;

    // Tonemap
    int tonemapMode = 1; // 0=Reinhard, 1=AcademyFit, 2=Filmic, 3=AgX_Minimal, 4=AcademyFull, 5=AgX_Full

    // Color grading
    float gamma = 1.0f;
    float saturation = 1.0f;
    float contrast = 1.0f;
    float colorTemperature = 1.0f;
    float vibrance = 0.0f;
    float highlightCompression = 0.0f;
    float filmEmulationStrength = 0.0f;
    float redModifierStrength = 0.35f;
    float colorLumaR = 1.02f;
    float colorLumaG = 1.00f;
    float colorLumaB = 0.96f;
    float albedoDesaturation = 0.0f;
    float splitToneStrength = 0.0f;
    float vignetteStrength = 0.0f;

    // Lighting grading
    float sunWarmth = 0.34f;
    float skyCoolness = 0.18f;
    float shadowDesaturation = 0.22f;
    float shadowTintStrength = 0.40f;
    float directSunStrength = 1.0f;
    float skyAmbientStrength = 0.36f;
    float minimumAmbient = 0.055f;
    float shadowMinLight = 0.0f;
    float shadowContrast = 1.0f;
    float blockLightStrength = 1.00f;
    float fakeBounceStrength = 0.06f;

    // Atmosphere
    bool aerialPerspectiveEnabled = true;
    float aerialStrength = 0.65f;
    float horizonScatterStrength = 0.78f;

    // Sharpen
    float sharpenStrength = 0.3f;

    // Dither
    float noiseDitherStrength = 0.015f;

    // Effects
    bool purkinjeShiftEnabled = false;
    bool sunRaysEnabled = false;
    bool shaderpackGradingEnabled = true;
    float sunRayStrength = 0.18f;

    // Motion blur
    bool motionBlurEnabled = false;
    float motionBlurStrength = 1.0f;
    int motionBlurSamples = 8;

    // Depth of field
    bool dofEnabled = false;
    float dofIntensity = 0.15f;
    float dofAperture = 2.8f;
    float dofFocusDistance = 5.0f;
};

enum class TemporalUpscalerType { Native = 0, Fsr31 = 1, Dlss = 2 };

enum class TemporalUpscaleQuality { Native = 0, Quality = 1, Balanced = 2, Performance = 3, UltraPerformance = 4 };

/// Determine whether scene rasterization must use the frame jitter.
/// @param type Selected temporal reconstruction implementation.
/// @param nativeTaaEnabled Whether the native TAA resolve is enabled.
/// @return True for native TAA and every SDK temporal upscaler.
[[nodiscard]] constexpr bool usesTemporalProjectionJitter(const TemporalUpscalerType type,
                                                          const bool nativeTaaEnabled) {
    return type != TemporalUpscalerType::Native || nativeTaaEnabled;
}

/// Determine whether the renderer-owned TAA resolve participates in this frame.
/// @param type Selected temporal reconstruction implementation.
/// @param nativeTaaEnabled Whether the native TAA resolve is enabled.
/// @return True only when Native reconstruction explicitly enables TAA.
[[nodiscard]] constexpr bool usesNativeTaaResolve(const TemporalUpscalerType type, const bool nativeTaaEnabled) {
    return type == TemporalUpscalerType::Native && nativeTaaEnabled;
}

/// Temporal reconstruction settings plus the existing OpenGL spatial upscaler.
struct UpscaleSettings {
    TemporalUpscalerType type = TemporalUpscalerType::Native;
    TemporalUpscaleQuality quality = TemporalUpscaleQuality::Native;
    uint32_t outputWidth = 0u;
    uint32_t outputHeight = 0u;
    bool sharpeningEnabled = true;
    float sharpeningStrength = 0.2f;
    bool dynamicResolutionEnabled = false;
    bool debugVisualizationEnabled = false;

    // OpenGL-only FSR 1 spatial upscaling remains an independent legacy feature.
    bool fsr1Enabled = false;
    float fsr1RenderScale = 0.77f;
    float fsr1Sharpness = 0.2f;
};

enum class FrameGenerationType { Disabled = 0, Dlss = 1 };

enum class ReflexLowLatencyMode { Off = 0, On = 1, OnWithBoost = 2 };

/// NVIDIA presentation and latency settings persisted with the renderer profile.
struct NvidiaFeatureSettings {
    FrameGenerationType frameGeneration = FrameGenerationType::Disabled;
    ReflexLowLatencyMode reflexMode = ReflexLowLatencyMode::On;
};

/// Debug visualization settings
struct DebugSettings {
    int viewMode = 0;
    int lightDebugMode = 0;
    int deferredLightDebugMode = 0;
    int postprocessDebugMode = 0;
    int reflectionDebugMode = 0;
    bool derivativeStrictMode = false;
    bool disableGreedyMeshing = false;
};

/// Determine whether debug output selection changes the HDR signal presented to a temporal upscaler.
/// @param previous Debug configuration used to produce the existing upscaler history.
/// @param current Debug configuration that will produce the next upscaler input.
/// @return True when a pre-upscale debug selector changes the input signal domain.
[[nodiscard]] constexpr bool changesTemporalUpscalerInput(const DebugSettings& previous, const DebugSettings& current) {
    return previous.viewMode != current.viewMode || previous.deferredLightDebugMode != current.deferredLightDebugMode ||
           previous.reflectionDebugMode != current.reflectionDebugMode;
}

/// Determines whether the selected view inspects raw RTGI trace products.
/// @param debugViewMode Deferred debug-view identifier.
/// @return True for RTGI trace products whose sampling phase must remain fixed while inspecting them.
[[nodiscard]] constexpr bool isRtgiTraceInspectionView(const int debugViewMode) {
    return debugViewMode >= 89 && debugViewMode <= 94;
}

/// Determines whether the selected view consumes NRD's optional validation output.
/// @param debugViewMode Deferred debug-view identifier.
/// @return True only for the NRD validation overlay view.
[[nodiscard]] constexpr bool isNrdValidationView(const int debugViewMode) {
    return debugViewMode == 100;
}

/// Fog settings
struct FogSettings {
    bool enabled = true;
    int mode = 0; // 0=linear, 1=exp, 2=exp2 (matches GL fog modes)
    glm::vec3 color = glm::vec3(0.67f, 0.84f, 1.0f);
    float startDistance = 140.0f;
    float endDistance = 260.0f;
    float density = 0.01f;
    bool autoDistanceByRenderDistance = true;
    float autoEndOffsetChunks = -0.5f;
    float autoFadeWidthChunks = 2.0f;
};

/// Weather render settings
struct WeatherRenderSettings {
    float skylightScale = 1.0f;
    float exposureBias = 0.0f;
    float postRainFog = 1.0f;
    float rainAlphaScale = 2.5f;
    bool rainLinesEnabled = true;
    bool particlesEnabled = true;
    bool wetSurfacesEnabled = true;
    bool surfaceRipplesEnabled = true;
    float directWeatherOcclusion = -1.0f;
};

/// Complete render settings — single source of truth for the renderer configuration.
/// GPU occlusion culling configuration.
struct OcclusionSettings {
    /// Build the Hi-Z pyramid and cull occluded indirect terrain draws.
    bool hiZEnabled = true;
};

/// Render graph scheduling and memory configuration.
struct RenderGraphSettings {
    /// Place lifetime-disjoint transient textures on shared memory pages.
    /// Only takes effect on backends reporting texture aliasing support.
    bool textureAliasingEnabled = true;
    /// Record thread-safe submission batches on worker threads. Only takes
    /// effect on backends that allow recording off the device thread.
    bool multithreadedRecordEnabled = true;
};

struct RenderSettings {
    PipelineMode pipelineMode = PipelineMode::Deferred;

    // Subsystem settings
    ShadowSettings shadow;
    SsaoSettings ssao;
    SsgiSettings ssgi;
    RtgiSettings rtgi;
    NrdSettings nrd;
    VolumetricSettings volumetric;
    CloudSettings cloud;
    OcclusionSettings occlusion;
    RenderGraphSettings renderGraph;
    ReflectionSettings reflection;
    TransparentSettings transparent;
    BlockMaterialMapSettings blockMaterialMaps;
    TaaSettings taa;
    PostProcessSettings postProcess;
    UpscaleSettings upscale;
    NvidiaFeatureSettings nvidia;
    DebugSettings debug;
    FogSettings fog;
    WeatherRenderSettings weather;
};

/// Enforces dependencies between renderer features after settings are edited or loaded.
/// @return True when the settings were changed.
inline bool normalizeRenderSettingsDependencies(RenderSettings& settings) {
    bool changed = false;
    if (settings.rtgi.minimumRayOriginBias < renderer::contracts::kRtgiMinimumRayOriginBias) {
        settings.rtgi.minimumRayOriginBias = renderer::contracts::kRtgiMinimumRayOriginBias;
        changed = true;
    }
    if (!settings.rtgi.enabled && settings.nrd.enabled) {
        settings.nrd.enabled = false;
        changed = true;
    }
    return changed;
}

/// Reports whether a renderer configuration provides the temporal inputs required by DLSS-G.
/// @param settings Candidate renderer configuration.
/// @param fsr1Supported True when the active RHI can execute the configured FSR 1 pass.
/// @return True when deferred depth, dense motion vectors, and output-resolution color remain available.
[[nodiscard]] inline bool supportsDlssFrameGenerationInputs(const RenderSettings& settings, const bool fsr1Supported) {
    const bool fsr1RuntimeEnabled =
        fsr1Supported && settings.upscale.fsr1Enabled && settings.upscale.fsr1RenderScale < 0.999f;
    return settings.pipelineMode == PipelineMode::Deferred && !fsr1RuntimeEnabled;
}

#endif // MECRAFT_RENDER_SETTINGS_H
