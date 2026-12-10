# Vulkan RTGI 与 NRD

## 1. 技术结论

Vulkan 现代管线从现有 SSGI 直接转向硬件 RTGI：TLAS 本身已经表达世界几何，次级命中可直接读取材质、灯光和天空辐射，不依赖世界空间 Voxel GI。`VoxelGiClipmap` 已彻底删除，Vulkan 现代预设只合成 RTGI；OpenGL 基础功能集继续使用其明确列出的 SSGI/SSR 能力。

历史实验数据、V03 OMM A/B 详表与旧 64 spp 门禁缺陷复盘见 [experiment-log.md](experiment-log.md)。

## 2. 范围划分

### 2.1 M3 首版范围

- Vulkan 1.3 Compute Shader + `VK_KHR_ray_query`。
- 不透明与 Alpha Mask 几何的 BLAS/TLAS，以及 Terrain Cutout 的可选 `VK_EXT_opacity_micromap` 加速。
- 质量档：Render Extent 全像素 1 spp + `RELAX_DIFFUSE`（已接通）。
- 性能档：Render Extent Checkerboard 1 spp + `REBLUR_DIFFUSE`（`REBLUR_DIFFUSE` Bridge 已接通，**Checkerboard 1 spp 追踪与 NRD Checkerboard Mode 配置待补齐**）。
- 天空 Miss、Emissive Hit、太阳/月亮和 Camera-relative `WorldLightGrid` 局部灯的次级命中辐射。
- `RGB Diffuse Radiance + First-bounce Hit Distance` 原始信号，以及按当前 Method 单独编译的打包管线。
- NRD 4.17.3 Render Graph Bridge、Pre-exposure、细分 History Reset、动态 2.5D Motion、调试视图与 GPU 时间统计。

### 2.2 后续范围

- 蒙皮/Morph 变形 BLAS Update（M4b）。
- 独立 Specular RT Reflection + NRD Specular Method（M5b）。
- 多反弹路径、ReSTIR GI、辐射缓存与 DLSS Ray Reconstruction（后续独立评估）。

## 3. 总体数据流

```text
Chunk Mesh / Model Mesh / Dynamic Entity
            │
            ├── Geometry + Primitive Metadata + Material ID
            └── Current/Previous Transform + Stable Object ID
            │
            ▼
BLAS Build/Compact/OMM ──► TLAS Build (Global Bindless Binding 4)
                                │
GBuffer + Depth + Blue Noise ───┴─► RTGI Trace (1 spp / Checkerboard 1 spp)
                                      ├── Reconstruct primary visible point
                                      ├── Sample diffuse direction (cosine hemisphere)
                                      ├── Ray Query + OMM / alpha candidate test
                                      ├── Hit material/direct radiance/emissive
                                      └── Miss sky radiance (solar lobe suppressed)
                                            │
                                            ▼
                            RtgiSignalPack (Method-specific)
                                            │
Normal/Roughness + Signed View-Z + 2.5D Motion ──┴─► NRD RELAX / REBLUR
                                                        │
                                                        ▼
                                              Denoised Diffuse Indirect
                                                        │
                                                        ▼
                                   Albedo/BRDF Modulation + Opaque HDR Composite
```

RTGI 在 Tonemap 和 Temporal Upscale 之前运行，处于线性 Rec.709、Pre-exposed HDR 域（进入 NRD 前除回当前 Pre-exposure，NRD 输出后在 Deferred Lighting 恢复，保证 NRD 历史始终在 Scene-referred 域）。

## 4. 加速结构架构（M2/M3 已落地）

### 4.1 基础层与 TLAS 生产链

- 公共 RHI 与 Vulkan 后端已完成 BLAS/TLAS、Triangles/AABBs/Instances、Build/Update、Clone/Compact、Build Size、Device Address、Compacted Size Query、AS Barrier、`VK_EXT_opacity_micromap` 协商与延迟销毁。
- `SceneTlasCache` 收集 Terrain 与 Static Mesh 实例，按稳定 Key 排序并分配 24-bit Custom Index，固定 `GI_OPAQUE`、`GI_CUTOUT`、`SHADOW_CASTER`、`REFLECTION_VISIBLE`、`FIRST_PERSON` 五类 Mask，通过 `Desired/Pending/Active/Retired` 代际状态机保证旧 TLAS 在退役前始终引用一致的 BLAS、Terrain 64 字节命中表及静态模型 Material/Geometry/Instance 表。
- Gameplay `RenderScene` 与 Model Scene Deferred 均已持有 Vulkan `GlobalBindlessSet`，帧首将最新 Active TLAS 发布至固定 Binding 4。

### 4.2 体素区块 BLAS 与 OMM

- `TerrainBlasCache` 以 SubChunk 为粒度（2026-10 起区块高度扩展至 **384 = 24 SubChunk/区块**），不对单方块建 Instance。
- **共形单位面与接缝封闭**：完整不透明方块生成 `1×1` 可见单位面（六向 1 体素 Halo 裁面，避免贪心网格 T-Junction 漏光），异形不透明方块保留真实网格；面内重叠 `1/1024` 方块，BLAS 顶点沿几何法线外扩 `1/2048` 方块；RTGI Ray Origin Bias 下限固定为 `1/1024` 方块（壳厚两倍）。
- **Metadata 与几何分组**：Opaque 在前（设 Opaque Flag）、Cutout 在后（保留 Candidate 路径），每三角形生成 16 字节 `TerrainPrimitiveMetadata`（纹理层、动画帧数/FPS、Face、Derivative Material、Tint 与 `analyticLightOwnsEmission` 标记）。Water/Glass/Blend 不进入 Solid BLAS。
- **Opacity Micromap（V03 正式采用）**：`BlockTextureLibrary` 按固定 `0.1` Cutoff 与动画全帧联合覆盖生成 4-state subdivision 4 Micromap，仅关联 Cutout Geometry。2026-08-09 V03 1000 帧 A/B 证明 OMM 使 `RTGI.Trace` p95 下降 **25.40%**、Candidate 下降 **82.09%**，内存仅增 ~600 KiB（详表见 [experiment-log.md](experiment-log.md)）。
- **待复核项**：区块高度扩至 384 后，需在 V05/V07 复测 SubChunk BLAS 驻留总量、每帧 Build/Compaction 预算与显存占比。

### 4.3 模型与动态对象 BLAS

- `StaticMeshBlasCache` 为每个静态 glTF 资产构建多 Geometry 压缩 BLAS（Opaque + Alpha Mask），同一资产多 ECS 实例共享 BLAS。
- 刚体动画只更新 TLAS Transform；蒙皮/Morph 的 Compute Deformation 与 BLAS Update 归属 M4b；`DynamicBlasPolicyContract`（RigidReuse / Update 上限 120 次 / Rebuild）已冻结契约，待 M4b 接入动态生产者。

## 5. Ray Query 着色与现网代码清理边界

### 5.1 主表面重建与方向采样

- 主表面从 Depth 与逆 View-Projection 重建相机相对世界坐标；体素材质范围 `0..58` 按 shading normal 最大绝对分量恢复轴对齐几何法线约束起点偏移与采样半球，防止射线穿过体素角点与接缝；模型表面使用深度邻域重建并与 shading normal 保持同向（`dot > 0.75`）。
- 方向采样使用固定空间 Blue Noise + 像素扰动 R2 Cranley-Patterson 旋转 + Cosine-weighted Hemisphere Sampling；天空与透明主表面不发射 RTGI 射线。
- **离线 Reference 采样契约修订**：原 `rtgiReferenceHammersleySample()` 与 `rtgiReferenceStratifiedScalar()` 硬编码 `batchSize = 64u` 导致 64 帧后采样完全重复，无法支持高 SPP 收敛参考图。M3 收口需将其替换为无 64 周期上限的低差异序列（如像素独立扰动 R2 / Halton / Sobol 或参数化 `N` 点 Hammersley），以支撑 `1024–4096 spp` 离线真值采集。
- **性能档 Checkerboard 1 spp（待补齐）**：`RtgiSettings`、`RtgiTracePass`、`RtgiSignalPackPass` 与 `NrdRenderGraphBridge` 需补齐 Checkerboard 开关、交错像素掩码与 NRD `checkerboardMode` 同步，使 Performance 模式真正减半追踪像素数。

### 5.2 Candidate 与次级命中辐射

- **Cutout Candidate**：Terrain 读取 32 字节 `BlockVertex` + 16 字节 `TerrainPrimitiveMetadata`，模型读取 48 字节顶点 + Uint32 Index + `GpuSceneGeometry`/`GpuMaterial`，双方均以 Ray Cone LOD 采样并调用统一 Alpha Test（体素含边界 `0.1`，glTF 用 `alphaCutoff`），通过后调用 `rayQueryConfirmIntersectionEXT`。
- **次级命中着色**：
  - 累加表面 Emissive（体素侧已注册解析点光源的方块通过 `analyticLightOwnsEmission` 置零自发光避免双重计能）、太阳/月亮直射（Alpha-aware Shadow Ray）、Camera-relative `WorldLightGrid` 局部灯（当前每命中按均匀采样 1 盏候选灯乘以 `candidateCount` 保持无偏且射线数有界）及天空漫反射环境项。
  - 仅输出 Diffuse BRDF 输运，不把次级镜面高光混入 NRD Diffuse 信号；金属方块暂保留 `0.35 * Albedo` 有界漫反射色溢补偿，待 M5b Specular RT 接入后替代。
  - Miss 返回物理天空辐射并抑制高亮太阳瓣，防止 1 spp 偶发命中太阳盘造成稀疏萤火虫和重复计能。
  - 写入 FP16 前执行有限值校验与有界萤火虫钳制（`RTGI_RADIANCE_FIREFLY_CLAMP` 随 Pre-exposure 缩放）；Miss 命中距离写 `65504`。

### 5.3 现网待清理的“旧门禁遗留冗余链路”

2026-08 期间为迎合旧 64 spp / 10% p95 门禁曾引入 World Light Guiding 与 Emissive Triangle NEE，后因寄存器压力导致 GPU occupancy 崩塌，已在 `rtgi_trace.comp` 中通过 `#define RTGI_ENABLE_AUXILIARY_LIGHTING 0` 编译禁用；但配套运行时资源与 Pass 仍在正常帧中无条件分配和空跑。M3 收口必须完成以下清理：

1. **移除僵尸 Emissive 辅助链路**：删除或下线每帧对全零做滤波的 `RtgiEmissiveTemporalPass`（省下 2×RGBA32F + 2×RGBA16F 历史纹理，1080p 约 100 MB）、`RTGI.EmissiveDirectRadiance`、`deferred_lighting.frag` 的 `uRtgiEmissiveDirectTex`、`SceneTlasCache` 的 `rtgiEmissiveGeometryBuffer` CDF 构建、`rtgi_trace.comp` 中编译禁用的 ~680 行死代码及 `rtgi_trace_counter_reduce.comp` 中恒为 `EmissiveInactive` 的 12 个冗余计数器 word。
2. **验证输出与 Pass 按需门控**：`DeferredPipeline` 当前无条件常驻 4 张全分辨率 `RGBA16F` 验证纹理（`RTGI.RawDiffuseValidationOutput`、`NRD.DiffuseValidationOutput`、`RTGI.LeakageNormalValidationOutput`、`RTGI.LeakageViewZValidationOutput`，1080p 约 66 MB）且每帧执行 `RtgiValidationComposePass` 及 `rtgi_trace`/`nrd_guide_prep` 的额外写入。必须改为**仅在显式 HDR 验证捕获激活时创建和执行**，正常游戏与性能基准帧零开销。
3. **单方法 Signal Pack 纹理分配**：`DeferredPipeline` 仅按当前 NRD Method 创建 `RTGI.RelaxDiffuseRadianceHitDistance` 或 `RTGI.ReblurDiffuseRadianceHitDistance` 之一，不再双建未使用的目标。

## 6. NRD 4.17.3 集成

### 6.1 方法与参数

| 设置模式 | NRD Method | Trace 密度 | 关键固定参数 |
| --- | --- | --- | --- |
| RTGI Quality | `RELAX_DIFFUSE` | Render Extent 全像素 1 spp | `enableAntiFirefly = false`、`minMaterialForDiffuse = 4`、`atrousIterationNum = 5`（用户可调 `2..8`）、主历史 0.5 s / Fast 0.1 s |
| RTGI Performance | `REBLUR_DIFFUSE` | Render Extent Checkerboard 1 spp（待补齐） | `minMaterialForDiffuse = 4`、Hit Distance 默认 `(A=3.0, B=0.1, C=20.0)`、YCoCg 编码、主历史 0.5 s / Fast 0.1 s |

Method 由用户设置显式选择，运行中绝不依据 GPU 时间切换 Method 或 A-Trous 迭代数。

### 6.2 输入契约（与现网代码对齐）

`NrdGuidePrepPass`（`assets/shaders/nrd_guide_prep.comp`）与 `NrdRenderGraphBridge` 的实际生产契约如下：

- **`IN_NORMAL_ROUGHNESS` (`Rgb10A2Unorm`)**：使用 `NRD_FrontEnd_PackNormalAndRoughness` 编码世界空间 shading normal、线性粗糙度与 Primary Material ID（配合 `minMaterialForDiffuse = 4` 不按材质拆分入射 Diffuse 历史）。
- **`IN_VIEWZ` (`R32Float`)**：输出**右手系有符号负 View-Z**（可见半空间为负值，无效像素为 `-invalidViewZ`），与 NRD 从投影矩阵推导的手性严格一致（此前正 `|z|` 曾导致运动重投影镜像错误，已修正）。
- **`IN_MV` (`Rgba16Float`) 与动态 2.5D Motion 补齐要求**：
  - XY 分量从公共 `GVelocity`（`currentUv - previousUv`）取反为 NRD 约定的 `previousUv - currentUv`，`motionVectorScale = (1, 1, 1)`。
  - **现网缺口**：Z 分量目前通过 `currentClipToPreviousView` 投影当前深度计算 `previousPositiveViewZ - currentPositiveViewZ`，**仅对静态场景几何精确**；对移动刚体、活塞方块、生物与蒙皮模型会忽略物体自身世界位移导致的深度变化。M3 动态门禁收口前，必须让动态物体写入真实上一帧视图深度差（例如结合物体上一帧世界位置或专用 `PerObjectMotion3D`/前帧深度重投影校验），确保动态物体深度变化能被 NRD 正确拒绝。
- **矩阵与 Jitter**：`CommonSettings` 传入当前/上一帧 Non-jittered 矩阵与像素域 Jitter；`NrdGuidePrep` 与 `RtgiTrace` 内部重建 GBuffer 深度时使用与光栅一致的 Jitter 投影矩阵。
- **非生产可选输入**：`IN_DIFF_CONFIDENCE` 与 `IN_DISOCCLUSION_THRESHOLD_MIX` 不接入；`OUT_VALIDATION` 仅在 Debug View 100 启用；`uLeakageNormal`/`uLeakageViewZ` 仅在显式验证捕获模式生成。

### 6.3 NRD Render Graph Bridge 与历史失效

- Bridge 严格校验 NRD 4.17.3 版本、`R10_G10_B10_A2_UNORM` 编码、SPIR-V 绑定偏移与外部纹理格式；将 Permanent Pool 创建为持久 RHI 纹理，Transient Pool 注册为图内可别名瞬态资源，并将每次 NRD Dispatch 注册为独立 Render Graph Compute Pass。
- 历史失效由 `TemporalHistoryOwner::NrdDiffuse` 独立过滤：首帧/新建资源用 `CLEAR_AND_RESTART`；Camera Cut、Teleport、World Reload、World Origin Shift、不兼容 Resource Extent 变化、Method/Checkerboard 切换、Frame Discontinuity 用 `RESTART`；平滑 FOV 变化通过双帧投影矩阵自然重投影不触发重置；`PreExposure` 变化不重启 NRD（因 NRD 输入已去曝光），只重启 Scene HDR 域历史。
- Demodulation：NRD 全程降噪入射漫反射辐射，主表面 `albedo` 在 `DeferredLightingPass` 统一乘入直接光与 RTGI 累积结果，避免重复调制。

### 6.4 后续待办：DLSS Ray Reconstruction

在 M3–M5 核心画质与性能达标后，再单独评估 Windows Vulkan 的 DLSS Ray Reconstruction（独立 NGX 能力门槛、输入输出与画质对比），不改变本轮 NRD 路线。

## 7. 双场景专项与体素 384 高度约束

- **体素高频编辑与流送**：方块编辑仅重建受影响 SubChunk 及 6 邻域边界 SubChunk，BLAS Manager 按 Mesh Revision 去重并受每帧 Build/Compaction 预算控制；区块高度现为 384（24 SubChunk），需在 V05 高速飞行中持续监控 BLAS 队列排空帧数与显存峰值。
- **模型场景**：编辑器 `.scene` 文档通过 `--model-scene-file <path>` 进入 `ModelSceneAppState`；验证运行固定通过 `--validation-scene-file` 锁定场景契约、Camera Path 与渲染配置。多实例共享静态 BLAS，Negative Scale 与 Double-sided 正确处理法线方向。

## 8. 调试视图、验收与第三方许可证

- 调试视图已接入 Deferred Debug View 89–92（Raw Radiance、Hit Distance、Trace Classification、Candidate/Confirmed 计数）、98–99（Scene-referred 统一域 NRD 输出与 Raw/Output Delta）、100（NRD Validation）与 101（NRD Reprojection Coverage）；89–92 固定采样相位与零投影抖动并在进出时重置历史。
- 修订后的 M3 静态画质（1024–4096 spp 收敛 Reference、曝光归一化 11×11 局部 SSIM、均值偏差 + 均值锚定误差、修复后 Leakage）、动态画质（V03/V06/M06）及 720p Render Extent 分项性能门禁详见 [validation-matrix.md](validation-matrix.md) 第 3 节与第 6 节。
- **NRD 许可证**：固定 NRD `v4.17.3`（Commit `792eff196afdd350fd9c3f862119017ccb438a0e`），属 NVIDIA RTX SDK License（非 OSI 开源），通过 `MECRAFT_ENABLE_NRD` 控制；发布包仅分发允许的 Object Code 形式产物并附完整许可证、归属说明与 Source Notice，由发布检查脚本核验。

## 9. 参考资料

- Vulkan Ray Query：<https://registry.khronos.org/vulkan/specs/latest/man/html/VK_KHR_ray_query.html>
- Vulkan Acceleration Structure：<https://registry.khronos.org/vulkan/specs/latest/man/html/VK_KHR_acceleration_structure.html>
- NVIDIA NRD：<https://github.com/NVIDIA-RTX/NRD>
- Ray Tracing Gems II：<https://developer.nvidia.com/ray-tracing-gems-ii>
