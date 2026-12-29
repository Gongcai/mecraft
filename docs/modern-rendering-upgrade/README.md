# Mecraft 现代渲染升级总纲

> 编制日期：2026-07-28（门禁与路线修订：2026-12-10）
>
> 目标后端：Vulkan 1.3 现代管线、OpenGL 基础管线
>
> 目标场景：Minecraft 风格体素游戏世界、glTF 模型展示场景

## 1. 结论

原 `VoxelGiClipmap` 已被画质测试否决并按废弃代码彻底删除，不保留后端、调试、兼容、基线或资产接入要求。

Mecraft 的 Vulkan 高级画面路线直接建设硬件 RTGI。RTGI 以 `VK_KHR_ray_query`、统一 GPU Scene、体素区块与模型 BLAS/TLAS、次级命中材质求值、NVIDIA NRD 4.17.3 时空降噪为核心。质量模式使用 `RELAX_DIFFUSE`，性能模式使用 `REBLUR_DIFFUSE`（配套 Checkerboard 1 spp）。

这不是模型预览器专属方案。方块地形、异形方块、水体、方块实体、生物、掉落物、粒子和 glTF 模型必须遵循同一套场景、材质、灯光、运动矢量、曝光与时域历史契约。任何阶段同时提交体素世界和模型场景的验收证据，单一场景通过不代表该阶段完成。

OpenGL 保持独立的基础功能集。Vulkan 现代功能未满足设备、驱动或构建条件时，设置项保持不可选并显示准确原因；渲染器不会暗中切换为名字相似的另一种效果。

## 2. 当前基线与关键缺口

当前已经具备 Deferred/Forward、Render Graph、Vulkan/OpenGL RHI、CSM/PCSS、SSAO、SSGI、SSR、体积雾、体积云、物理大气、TAA、FSR 1、FSR 3.1.4（Vulkan Upscaling）、DLSS SR / DLSS-G（Windows Streamline 2.12.0）、HDR 中间颜色和 Hi-Z。glTF 路径已支持 metallic-roughness、specular-glossiness 及 IOR、Clearcoat、Transmission、Volume 等主要材质参数。

已落地进展：

- **M0（完成）**：`VoxelGiClipmap` 运行时链路已删除，`renderer_removed_feature_test` 扫描拒绝遗留引用；后端能力契约与版本化参考图框架已建立。
- **M1（完成）**：统一 256 字节 `GpuMaterial`、Clustered Lighting、局部灯阴影（Spot Atlas / Point Cube Array）、Sky IBL（128×128 HDR Cubemap + 8 级 GGX Prefilter + 256×256 DFG LUT）、Reflection Probe Grid、`RenderFeatureContract` 实现掩码同步与双场景 Capture 已完成并锁定 18 项参考图清单。
- **M2（完成）**：Vulkan 1.3 / SPIR-V 1.6、Global Bindless Set、192B/128B GPU Scene 底层表、`TerrainBlasCache`（共形单位面 + OMM）、`StaticMeshBlasCache` 与 `SceneTlasCache` 已落地。
- **M3（主链路与代码收口完成，实机门禁验收中）**：RTGI Compute Ray Query、次级命中完整材质/光照（太阳/局部灯/Emissive/Sky）、NRD 4.17.3 `RELAX_DIFFUSE`/`REBLUR_DIFFUSE` Bridge、Pre-exposure、细分 History Reset、V03 Opacity Micromap A/B、跨图 GPU Span 与 Linear EXR 验证链已接通；废弃辅助估算器/僵尸 Pass 清理、验证纹理按需门控、SSGI 目标按需分配/释放、静态画质验证契约（v3/v6 收敛自检/11×11 局部 SSIM/修复 Leakage BFS）、动态物体 2.5D Z Motion（`PerObjectVelocity` RGBA16F + `nrd_guide_prep.comp`）以及 `REBLUR_DIFFUSE` Checkerboard 1 spp 代码均已落地。历史实验与旧 64 spp 门禁缺陷复盘归档在 [experiment-log.md](experiment-log.md)。

当前剩余关键缺口：

1. **M3 实机画质与性能门禁闭环**：在 RTX 4060 Laptop 上按 v3 Profile 采集收敛离线 Reference（1024–2048 spp）并完成 V01/V02/M03 静态门禁归档；补齐 V03/V06/M06 受控残影（8 帧 < 2%）、风动拖尾与 Camera Cut 动态验收；完成 REBLUR Checkerboard 1 spp 与 Quality RELAX 在 720p Render Extent 下的 RTGI+NRD 分项性能门禁，以及 384 高度区块（24 SubChunk）下的 BLAS 预算复核。
2. **M4a / M4b**：先修复体素现有 Hi-Z 与 GPU Cascade Culling 错误剔除缺陷，并将 `GpuSceneBufferSet` 接入体素区块与模型实例、消除模型逐实例 CPU 提交（M4a）；离线 LOD、Meshlet 与 Compute Skinning/Morph + 动态 BLAS Update 独立拆分为 M4b。
3. **M5a / M5b**：先完成 Vulkan PPLL 多层透明与真实厚度/粗糙折射并实测 RTX 4060 Laptop 耗时与显存（M5a）；再独立交付 RT Reflection + NRD Specular（M5b）。
4. **M6**：Extent 分离、GPU 时间驱动动态分辨率、完整 Temporal History Registry、基于 Linear Rec.709 工作色域的 SDR/HDR10 PQ/scRGB 交换链与 DLSS-G 契约，以及 1080p Output（Quality 超分 Render Extent）产品配置下的 16.67 ms 全管线达标。
5. **M7**：分层完成自动化 CI 回归与发布候选长时压力、Windows/Linux 构建、实机 HDR 与第三方许可证门禁。

## 3. 固定架构决策

| 主题 | 决策 |
| --- | --- |
| Voxel GI | 直接删除实现、资源、设置、UI、Shader Variant 和构建项 |
| Vulkan GI | 单次反弹 Diffuse RTGI + NRD 4.17.3，从统一场景与材质契约独立建设 |
| 首版光追执行模型 | Compute Shader + `VK_KHR_ray_query`，暂不引入 RayGen/Miss/Hit/SBT |
| 质量 / 性能降噪 | `RELAX_DIFFUSE`（全像素 1 spp）/ `REBLUR_DIFFUSE`（Checkerboard 1 spp） |
| OpenGL | 固定基础光栅功能集，不承诺 RTGI、NRD、Bindless GPU Scene 与 HDR 交换链 |
| PBR | 统一 256 字节 `GpuMaterial`，体素纹理数组与 glTF 纹理均映射到同一 BRDF 输入 |
| 局部灯 | Clustered Deferred + Forward+ 透明共享同一 `GpuLight`/Cluster；RTGI 次级命中读取 Camera-relative `WorldLightGrid` |
| 环境反射 | GGX 预过滤天空 + DFG LUT + Reflection Probe Grid（M1 交付）；Vulkan M5b 可增加混合光追反射 |
| 多层透明 | Vulkan PPLL 收集与确定性排序解析；全局池耗尽显式报错，单像素超层数上限采用有序尾层近似并上报计数与热图 |
| 场景提交 | GPU Scene、Bindless 材质、GPU Culling、Indirect Draw 为 Vulkan 主路径 |
| 工作色域与输出 | 保持 Linear Rec.709 HDR 工作色域，在 Tone Map / Output Transform 阶段映射到 SDR sRGB / HDR10 (Rec.2020 PQ) / Linear scRGB |
| 时域输出与帧生成 | 完整运动矢量与历史失效契约、GPU 时间驱动动态分辨率；帧生成当前支持 Windows Vulkan DLSS-G（Streamline 2.12.0），FSR FG 不在本轮承诺范围 |

## 4. 目标帧图

```text
World / Model Scene Update
        │
        ├── SceneUpload: instances, materials, lights, mesh revisions
        ├── AccelerationStructureBuild: chunk/model BLAS + TLAS
        └── GPU Culling: clusters, instances, indirect commands
        │
        ▼
Depth + GBuffer + Complete Motion Vectors
        │
        ├── Hi-Z / Clustered Light Lists / World Light Grid / Shadow Maps
        ├── Direct PBR Lighting
        ├── RTGI Trace ──► NRD RELAX or REBLUR
        ├── Reflection: SSR + Sky IBL / Probe + optional RT Reflection (M5b)
        └── Atmosphere / Volumetrics / Clouds
        │
        ▼
Opaque HDR Composite (Linear Rec.709, Pre-exposed)
        │
        ├── Scene Color Pyramid
        ├── Transparent Layer Gather (PPLL)
        └── Sorted Refraction / Absorption / Reflection Resolve
        │
        ▼
Temporal Upscale (Native TAA / FSR 3.1 / DLSS SR) / Exposure / Bloom / Tone Map
        │
        ├── SDR sRGB
        ├── HDR10 (Rec.2020 PQ)
        └── Linear scRGB
        │
        ▼
HUD-less Display Color ──► Native Present / DLSS-G (Windows) ──► UI Composite ──► Present
```

## 5. 双场景统一原则

### 5.1 体素世界不是简化版场景

体素世界必须获得完整的 RTGI、PBR、局部灯、反射、透明和时域能力：

- 光栅使用贪心网格；RT 为完整不透明方块使用共形单位面（带 `1/2048` 壳外扩与 `1/1024` 射线起点偏移下限），并让每个三角形定位自身方块的材质、面方向、纹理层和 UV 规则。
- 区块网格修订号驱动 SubChunk BLAS 生命周期（384 高度 = 24 SubChunk/区块），区块移动只改变 TLAS Instance Transform。
- Cutout 树叶、草和异形方块在 Ray Query Candidate 阶段执行统一 Alpha 判定，支持 `VK_EXT_opacity_micromap` 加速。
- 方块发光定义生成表面 Emissive，并可生成参与 Clustered Lighting 的解析光源代理；已注册解析光源的方块由 `analyticLightOwnsEmission` 避免二次计能。
- 天光、方块光、湿度、孔隙度、顶点 AO 等游戏语义进入统一材质与光照输入；Vulkan 现代直接/次级局部光统一来自 `GpuLight`。
- 水、玻璃、冰、染色玻璃使用与模型 Transmission/Volume 相同的透射核心。
- 生物、掉落物、方块实体、移动方块和第一人称物体提供当前/上一帧 Transform。

### 5.2 模型展示不是独立特效岛

模型展示场景使用同一 Deferred Lighting、RTGI、NRD、Reflection Probe、透明解析和时域输出链。glTF 扩展被规范化到统一材质表；静态、蒙皮、Morph 和实例化模型通过 GPU Scene 提交。模型预览中玻璃的折射与模糊必须来自正式透明链，不保留一套只在预览窗口生效的着色逻辑。

## 6. 后端能力契约

| 能力 | OpenGL 基础管线 | Vulkan 现代管线 |
| --- | --- | --- |
| Deferred PBR / CSM / SSAO | 支持 | 支持 |
| 现有 SSGI / SSR | 支持 | 可作为独立调试模式，现代预设不参与 GI 合成 |
| `VoxelGiClipmap` | 不保留 | 不保留 |
| glTF 基础材质与现有扩展 | 支持 | 支持 |
| Clustered 局部灯 | 不在本轮承诺范围 | 支持 |
| GGX IBL / Reflection Probe Grid | 不在本轮承诺范围 | 支持 |
| RTGI / NRD | 不支持 | 支持 |
| 多层折射 PPLL | 不支持 | 支持 |
| Bindless GPU Scene | 不支持 | 支持 |
| GPU 时间动态分辨率 | 不在本轮承诺范围 | 支持 |
| HDR10 / scRGB 交换链 | 不在本轮承诺范围 | 支持 |
| DLSS Frame Generation | 不支持 | 仅 Windows + Streamline 2.12.0 构建支持 |

能力选择由后端、构建开关、设备特性和用户设置共同确定。不可用状态包含稳定错误码、面向用户的中文原因和 Dashboard 诊断字段。

## 7. 文档导航

- [01-渲染架构与能力契约](01-渲染架构与能力契约.md)：RHI、Render Graph、统一场景数据和后端边界。
- [02-灯光与PBR材质链](02-灯光与PBR材质链.md)：Clustered Lighting、阴影、IBL、Reflection Probe 和双场景材质规范。
- [03-Vulkan-RTGI与NRD](03-Vulkan-RTGI与NRD.md)：AS、Ray Query、次级命中、NRD 集成和体素区块生命周期。
- [04-透明折射与反射](04-透明折射与反射.md)：PPLL、多层玻璃、厚度、Beer-Lambert 吸收和反射组合。
- [05-GPU-Scene与资产管线](05-GPU-Scene与资产管线.md)：Bindless、GPU Culling、LOD、Indirect 和动画资产。
- [06-时域输出与性能](06-时域输出与性能.md)：运动矢量、动态分辨率、HDR、预算与遥测。
- [roadmap](roadmap.md)：阶段依赖、M0–M7 交付物、完成定义和风险控制。
- [validation-matrix](validation-matrix.md)：体素世界、模型场景、跨后端与性能验收矩阵。
- [experiment-log](experiment-log.md)：历史性能复测、V03 OMM A/B 与旧 M3 门禁实验归档及复盘。

## 8. 方案完成定义

整个升级完成必须同时满足：

1. Vulkan 现代预设在体素世界与模型场景中均通过画质、稳定性和产品性能配置（1080p Output / Quality 超分 Render Extent，≤ 16.67 ms）验收。
2. RTGI 的输入、输出和 NRD 历史可在 Dashboard 中逐项检查，且生产路径不常驻未启用的验证或废弃辅助资源。
3. 透明玻璃能够正确呈现前后表面、粗糙折射、层间吸收和确定性多层排序。
4. 方块与 glTF 材质在相同灯光下遵循一致的 BRDF 与曝光响应。
5. GPU Scene 消除模型逐 Primitive CPU 提交，区块与模型共享可观测的剔除统计。
6. 所有时域效果对相机切换、传送、尺寸变化和内容修订执行统一历史失效，动态物体具备正确 2.5D/3D 运动矢量。
7. 不支持的功能状态可解释、可测试，且不会更改用户选择的渲染算法。
8. 第三方依赖许可证、版本、构建开关和运行时版本均可追踪。
9. 产品源码、CMake、设置、UI、Shader 与 Render Graph 中不再存在 Voxel GI 运行时链路。
