# 灯光与 PBR 材质链

## 1. 目标与现状判断

M1 主体已完成四条统一端到端链路建设：

1. 方块与模型共用的 256 字节随机访问 `GpuMaterial` 契约与规范化器。
2. `GpuLight`、View-space Clustered Lighting、Camera-relative `WorldLightGrid` 与局部灯阴影（Spot Atlas / Point Cube Array）。
3. 粗糙度正确的 GGX 天空预过滤、Split-sum DFG LUT 与双场景 Reflection Probe Grid / Capture。
4. 主视图与 RTGI 次级命中复用的无渲染目标依赖材质/BRDF 函数。

本章保留统一链路契约，并明确记录当前 GBuffer 实现布局与后续显存/精度优化缺口。

## 2. 统一材质语义

### 2.1 `GpuMaterial`

现网已冻结 256 字节 CPU/GPU 对齐结构（见 `src/renderer/contracts/GpuMaterialContract.h`），通过静态断言校验全部字段偏移：

```cpp
struct alignas(16) GpuMaterial final { // 256 bytes
    glm::vec4 baseColorFactor{1.0f};
    glm::vec4 emissiveFactorAndStrength{0.0f, 0.0f, 0.0f, 1.0f};
    glm::vec4 materialFactors{1.0f, 1.0f, 1.0f, 1.0f};      // metallic, perceptualRoughness, normalScale, occlusionStrength
    glm::vec4 specularGlossinessFactors{1.0f};               // specularRGB, glossiness
    glm::vec4 dielectricSpecularFactors{1.0f};               // dielectricSpecularColorRGB, weight
    glm::vec4 clearcoatFactors{0.0f, 0.0f, 1.0f, 0.0f};      // factor, perceptualRoughness, normalScale, reserved
    glm::vec4 transmissionVolumeFactors{0.0f, 0.0f, 0.5f, 1.5f}; // transmission, thickness, alphaCutoff, ior
    glm::vec4 attenuationColorAndDistance{1.0f, 1.0f, 1.0f, 0.0f};
    glm::vec4 gameplaySurfaceFactors{0.0f};                  // wetness, porosity, subsurface, custom
    std::array<glm::uvec4, 3> textureIndices{};              // 12 semantics
    std::array<glm::uvec4, 3> samplerIndices{};              // 12 semantics
    glm::uvec4 modesAndFlags{0u, 0u, 0u, 1u};                // alphaMode, workflow, flags, contractVersion
};
```

语义要求：

- Base Color、Emissive 使用线性 Rec.709 工作色域；颜色纹理由 sRGB 采样格式完成解码。
- Normal、Metallic、Roughness、Occlusion、Thickness 等数据纹理按线性格式采样。
- Roughness 存感知粗糙度，BRDF 内部统一一次转换为 `alpha = roughness²`。
- 电介质 F0 由 IOR 和 Specular 扩展共同计算，保存 RGB F0，不压成标量。
- Metallic、Clearcoat、Transmission、Thickness 和 Emissive 是独立语义，不复用同一位域；无限衰减距离由显式标志位 `InfiniteAttenuationDistance` 表示。
- `gameplaySurfaceFactors` 表示 Wetness、Porosity、Subsurface 和自定义游戏表面参数。
- Alpha Mode 明确区分 Opaque、Mask、Blend、Transmission 和 Additive；Workflow 区分 MetallicRoughness、SpecularGlossiness 与 LabPbr。
- 纹理索引指向 Global Bindless Set，缺省纹理使用显式单位值常量纹理槽。

### 2.2 glTF 映射

资产加载时执行以下规范化：

| glTF 语义 | 统一材质字段 |
| --- | --- |
| Base Color / Alpha | `baseColorFactor` + Base Color Texture |
| Metallic-Roughness / Specular-Glossiness | 对应 `workflow`、`materialFactors` / `specularGlossinessFactors` |
| Normal / Occlusion / Emissive | 对应独立纹理及强度 |
| `KHR_materials_specular` | `dielectricSpecularFactors` 与 RGB Dielectric F0 |
| `KHR_materials_ior` | IOR 与 Dielectric F0 |
| `KHR_materials_clearcoat` | Clearcoat、Clearcoat Roughness、Clearcoat Normal |
| `KHR_materials_transmission` | Transmission |
| `KHR_materials_volume` | Thickness、Attenuation Color/Distance |
| `KHR_texture_transform` | 每纹理 UV Transform |
| `KHR_materials_emissive_strength` | Emissive Strength |

当前明确拒绝的 Sheen、Anisotropy 和 Diffuse Transmission 保留结构化导入错误，Importer 不应接受但静默忽略扩展。

### 2.3 体素材质映射

体素资源兼容方块纹理数组与 LabPBR 1.3，加载阶段解码为同一语义：

| 体素输入 | 统一材质字段 |
| --- | --- |
| 方块 Albedo/Tint | Base Color；Biome/Redstone Tint 在采样后相乘 |
| Normal Texture Array | Tangent-space Normal、Material AO、Height（POM） |
| Specular/LabPBR 通道 | Smoothness 转 Roughness；F0/Metal ID 转 RGB F0 与 Metallic |
| Emissive 通道/方块定义 | Emissive Color 与 Strength；已注册解析灯的方块由 `analyticLightOwnsEmission` 避免重复计能 |
| Porosity / SSS | Gameplay Surface Factors |
| 方块透明类型 | Alpha Mode、IOR、Transmission、Thickness、Attenuation |
| 顶点天光/方块光/AO | 几何插值输入，不写进材质常量 |

透明方块配置在 M5a 中统一表达玻璃、染色玻璃、冰与水的光学参数，使体素玻璃与 glTF 玻璃共用同一透明解析核心。

### 2.4 主视图与次级命中共享函数

材质采样与 BRDF 已拆分为无渲染目标依赖的 GLSL include（`material_decode.glsl`、`pbr_brdf.glsl`、`terrain_material_sampling.glsl`、`static_mesh_material.glsl`）：

- 光栅路径提供显式纹理梯度；Ray Query 路径依据像素世界覆盖、射线距离与三角形 UV 梯度计算 Ray Cone LOD。
- Cutout 判定（体素固定含边界 `0.1` Cutoff、glTF 按材质 `alphaCutoff`）、法线解码、Emissive 和 Metallic-Roughness 在主光栅与次级命中中保持同一公式。

## 3. GBuffer 契约（现网布局与优化缺口）

现网 `DeferredRenderTargets`（见 `src/renderer/targets/DeferredRenderTargets.cpp`）实际采用 **7 色 MRT + 深度 + 独立速度**：

| 槽位 / 目标 | 现网实际格式 | 内容 |
| --- | --- | --- |
| `GBufferAlbedo` | `Rgba8Unorm` | Linear Albedo RGB、Emissive Hint A |
| `GBufferNormalAo` | `Rgb10A2Unorm` | 编码世界法线 RGB、Vertex AO A |
| `GBufferVoxelLight` | `Rg8Unorm` | Sky Light R、Block Light G（游戏逻辑/OpenGL/天空先验） |
| `GBufferMaterial` | `Rgba8Unorm` | Perceptual Roughness R、Specular F90 G、Scalar Emission B、SSS A |
| `GBufferMaterialAux` | `Rgba8Unorm` | Material Kind R、Wetness G、Porosity B、Metalness A |
| `GBufferF0Metallic` | `Rgba8Unorm` | Resolved RGB F0、Metallic A |
| `GBufferObjectMaterialId` | `Rg32Uint` | Stable Object ID R、Stable Material ID G |
| `GBufferDepth` | `Depth32Float` | 主深度 |
| `Velocity` / `PerObjectVelocity` | `Rg16Float` | `currentTextureUv - previousTextureUv` |

已知缺口与后续演进方向：

1. **彩色高动态自发光受限**：现网主 GBuffer 仅在 `GBufferMaterial.b` 存 8-bit 标量 Emission（乘 Albedo），无法独立表达与 Albedo 不同色或高动态范围的彩色自发光；若后续资产需要彩色 HDR Emissive，应在不增加总显存的前提下重排 MRT（例如将 `VoxelLight` 与 `MaterialAux` 紧凑化或用 `RGBA16F` 替代标量通道）。
2. **`gbuffer_history` 显存偏高**：720p 下现网 `gbuffer_history` 分类已达 **563.6 MB**，原因之一是即使 Vulkan Modern 启用 RTGI 关闭 SSGI，仍常驻分配全部 SSGI 半分辨率/去噪/历史纹理。M3/M6 必须实现按需分配历史资源，避免 8GB 显卡在叠加 PPLL 与 384 高度 BLAS 后超预算。
3. **Clearcoat / Transmission / Volume** 保持在 Forward+ / 透明层求值，不塞进不透明 GBuffer。
4. **NRD Guide 转换**：`NrdGuidePrepPass` 将 GBuffer 的 Perceptual Roughness 转为线性粗糙度，并按 NRD 4.17.3 固定的 `R10_G10_B10_A2_UNORM` 编码打包世界法线与粗糙度。

## 4. BRDF 与能量守恒

不透明与透明路径统一使用：

- GGX/Trowbridge-Reitz NDF + Smith Correlated Visibility。
- Schlick Fresnel，电介质 RGB F0 由 IOR/Specular 确定。
- Lambert Diffuse（固定一致），Metallic 工作流的 Diffuse/Specular 能量分配。
- 多次散射能量补偿，避免高 Roughness 金属明显变暗。
- Clearcoat 独立 GGX Lobe，并对基底层做 Fresnel 能量衰减。
- Emissive 采用绝对场景强度并参与曝光、Bloom 和 RTGI 次级命中。
- 湿润表面通过受约束材质变换降低 Roughness、加深 Base Color 并改变表面水膜 F0；该变换在 GBuffer 生成前完成，RTGI 次级命中使用同一函数。

## 5. Clustered Lighting 与 World Light Grid

### 5.1 光源数据

`GpuLight` 包含类型、稳定 Light ID、位置、方向、范围、RGB 颜色与物理强度、Spot 内外锥角、Rect 尺寸、Shadow Policy/Index、Cookie/IES Index 以及 Volumetric/Diffuse/Specular Contribution Flags。

单位约定：Directional 使用 Lux，Point/Spot 使用 Lumen 或 Candela 并在 CPU 规范化，Rect 使用 Nit。

### 5.2 View-space Cluster 与 World Light Grid

- **主视图与透明 Forward+**：采用 `16×16` 像素 Tile × 24 对数 Z Slice 的 View-space Cluster，经 Compute 计数、Prefix Sum、填充与容量校验构建紧凑光源列表。
- **RTGI 次级命中与屏幕外位置**：同一次 Light Revision 同步构建固定 16 米 Cell 的 Camera-relative 稀疏 `WorldLightGrid`（Directional 进入全局前缀，Point/Spot/Rect 按精确 Sphere/AABB 相交写入，索引上限 262,144，超限原子报错）。次级命中不能读取视锥 Cluster。
- Rect Light 在主表面使用 LTC LUT 求值，在次级命中使用固定分布采样；衰减与作用范围共用同一光源函数。

### 5.3 体素与模型光源

- 体素发光方块（火把、灯笼、熔岩、红石灯等）注册进入统一 Light Registry，并由 `analyticLightOwnsEmission` 避免同一发光体在解析灯与表面自发光通道被重复计能。普通火把保留为体素 Point Light 与局部阴影压力测试入口。
- 模型场景手工 Point Light 已纳入场景格式 v4 的标准场景实体（支持层级、Gizmo、Inspector、复制/撤销与 Stable Light ID，容量契约 64 盏），并与 glTF `KHR_lights_punctual` 一同收集进入 `GpuLight`。
- 方块光等级保留给游戏逻辑与 OpenGL 基础管线；Vulkan 现代管线的直接/次级局部光统一来自 `GpuLight`，不在着色器中叠加无阴影传播方块光。

## 6. 阴影链

### 6.1 太阳与月亮

保留四级 CSM 与彩色透明阴影，持续改进：Stable CSM Texel Snapping、Receiver Plane Depth Bias / Normal Bias 可视化、级联连续过渡、统一 Cutout Alpha Test，以及在 M4a 中修复现有 `gpuCascadeCullEnabled` 误剔除缺陷后接入 GPU Scene Shadow Culling。PCSS 为显式画质选项并计入 GPU 统计。

### 6.2 局部灯阴影

Spot Light 使用 2D Shadow Atlas，Point Light 使用 Cube Array，按稳定 Light ID 分配缓存页。每个光源的 Shadow Policy 明确为 `None`、`RasterDynamic`、`RasterCached` 或 `RayQuery`，不随帧时间临时改写。

模型场景通过 `DeferredLocalShadowSceneRevisions` 追踪不透明/Cutout 几何、层级变换与异步网格常驻状态以触发精准缓存失效。RTGI 次级命中的局部灯可见性直接在 TLAS 上发射 Alpha-aware Shadow Ray；主视图 `SceneLight` 的 `RayQuery` 阴影策略按当前契约在未启用生产入口前显式返回 `RayQueryUnavailable`。

## 7. PBR IBL 与 Reflection Probe（M1 已主体交付）

### 7.1 天空环境

`SkyIblPass` 已落地：动态天气天空生成 `128×128` HDR Cubemap、8 级 GGX 预过滤链与 `256×256` Split-sum DFG LUT；`ReflectionPass` 按连续 Roughness Mip 与 NoV/Roughness DFG 消费并提供 Mip/DFG 调试视图。采用双代资源分帧更新（首帧引导，后续每 48 帧更新，先单帧快照 6 Face Radiance，再逐帧更新 48 项 Prefilter Face/Mip，全部成功后原子切换）。

### 7.2 Reflection Probe Grid 与 Capture

已落地完整基础契约与双场景运行时：

- **GPU 布局与空间网格**：单个 GPU Probe 固定 96 字节（世界位置/曝光、影响 AABB/混合距离、Box Projection AABB、Validity、Prefiltered Cubemap Index、稳定 ID、Capture Revision）；16 米单元 Grid（单单元最多 16 候选），Top-4 权重排序与 Box Projection 在 CPU 参考与 GLSL 间完全一致。
- **双槽异步捕获**：`ReflectionProbeCapturePass` 维护 `128×128` RGBA16F Radiance/Prefilter Cube Array，每 Probe 双槽按 6 Radiance Face + 48 Prefilter Face/Mip 的确定性队列更新，全部 54 项提交后原子换代。
- **双场景接入**：模型场景支持手工 Probe 与规则网格（接入编辑器面板与 v2 场景契约）；体素场景以相机所在 16 米单元维护流式 Probe，六面捕获拆为不透明（含地形、方块实体、掉落物、下落/移动方块、生物、静态 glTF，排除本地第一人称）→ 颜色/深度快照 → 透明（玻璃与水体按距离全局排序，含水面折射/吸收），不读取主视图时域历史。粒子不纳入本轮 Probe 验收。
- **已锁定验收**：V01、V02、V07、M01、M02、M03、M07 共 7 个 v2 场景（连同 2 个 M0 v1 基线形成 18 项 OpenGL/Vulkan 清单）已完成 1280×720 捕获与 Vulkan Validation 检查。
- **待同步项**：在 `RenderFeatureContract.cpp` 中将 `ReflectionProbeGrid` 加入 `currentImplementedRenderFeatureMask()` 并同步对应测试断言。

## 8. 反射能量组合

现代模式将镜面能量分解为：

- Sky IBL / Reflection Probe Grid 提供完整粗糙镜面 Lobe 的环境基线（M1 已完成）。
- Hi-Z SSR 解析屏幕内高置信度、低粗糙度可见反射。
- M5b 可选的 Vulkan RT Reflection + NRD Specular（独立历史，不与 Diffuse RTGI 共享）解析屏幕外或遮挡区域定向信号。
- 统一按 BRDF 权重、SSR Confidence、Ray Hit Validity 与 Probe Visibility 一次合成，保证同一镜面能量只计一次并提供分来源 Debug View。

## 9. 双场景验收要点

- **体素世界**：火把移动时 Cluster、局部光与阴影实时更新；洞穴入口 Probe 与天空过渡平滑；金属方块 Roughness 0..1 响应连续；玻璃/冰/水读取统一 IBL 与局部灯；Wetness/Porosity 在主视图与次级命中一致。
- **模型场景**：M01 材质球阵列与 Khronos glTF Sample Viewer 趋势一致；M02/M03/M07 法线、F0、Emissive、局部灯阴影与 Probe Box Projection 正确；多实例结果与提交顺序无关；手工 Point Light 层级变换与复制/撤销 ID 生命周期正确。

## 10. 参考资料

- glTF 2.0 Specification：<https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html>
- glTF Material Extensions：<https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos>
- Physically Based Rendering, 4th Edition：<https://pbr-book.org/4ed/contents>
- LearnOpenGL PBR IBL：<https://learnopengl.com/PBR/IBL/Specular-IBL>
