# 实施路线图

> 修订说明（2026-12-10）：将 2026-08 实验流水账抽离至 [experiment-log.md](experiment-log.md)；重构 M3 静态画质与分项性能门禁并补充冗余代码清理任务；将 M4 拆分为 M4a（核心 GPU Scene/剔除）/ M4b（LOD/Meshlet/变形动画），将 M5 拆分为 M5a（PPLL 多层透明）/ M5b（RT Reflection），移除 M5 与 M1 重叠的 Reflection Probe 项；M6 保持 Linear Rec.709 工作色域并对齐 DLSS-G 实际平台边界。

## 1. 执行原则

- 每个阶段同时覆盖体素世界与模型场景。
- 每个公共数据结构先写契约测试，再接入 Pass。
- 每个阶段提交 Debug View、Timestamp、错误码和自动化验收。
- Vulkan 现代功能与 OpenGL 基础功能使用明确能力表，不在不可用时静默切算法。
- 错误通过返回值、错误码或 `std::optional` 传播，严禁使用异常。
- 验证专用纹理/Pass 必须按需门控，禁止在正常生产帧常驻或空跑。
- Linux 编译测试参考 `build.sh`，Windows 编译测试参考 `build.ps1`。

## 2. 阶段依赖

```text
M0 契约与测量基线 [已完成]
 ├──► M1 统一材质 / Clustered Lighting / PBR IBL / Reflection Probe [主体完成]
 └──► M2 Bindless GPU Scene 底层 / AS RHI / BLAS / TLAS [已完成]
          │
M1 + M2 ──┼──► M3 RTGI / NRD 闭环与冗余清理 [收口中]
          └──► M4a 核心 GPU Scene / 修复 Hi-Z 与阴影剔除 / GPU Culling
                    └──► M4b 离线 LOD / Meshlet / Compute Skinning & Morph (不阻塞 M5/M6)

M1 + M2 + M3 ──► M5a Vulkan PPLL 多层透明与真实厚度/折射
                      └──► M5b RT Reflection + NRD Specular (按 4060 实测预算评估)

M3 + M4a + M5a ──► M6 动态分辨率 / HDR10 & scRGB / 全管线 60 FPS 优化
M0..M6 (+已交付的 M4b/M5b) ──► M7 双场景发布验收
```

## 3. M0：契约与测量基线【已完成】

### 交付物与状态

- 固定 Vulkan Modern 与 OpenGL Base 能力表及结构化错误（`RenderFeatureContract`）。
- 彻底删除 `VoxelGiClipmap` 实现、CMake 项、Pass、3D 纹理、Shader Variant、设置与 UI 控件，由 `renderer_removed_feature_test` 拒绝回归。
- 建立版本化体素与模型测试场景、Camera Path、Reference Capture、Render Graph 大阶段 Timestamp 与显存分类。

## 4. M1：统一灯光、PBR IBL 与 Reflection Probe【主体完成】

### 任务与状态

1. 256 字节 `GpuMaterial` 与 glTF/LabPBR 1.3 规范化【已完成】。
2. 主光栅与次级命中共享材质与 BRDF Include【已完成】。
3. 升级 GBuffer 的 RGB F0、Stable Object ID 与 Material ID【已完成；彩色 HDR Emissive 缺口与按需 SSGI 历史分配记入后续优化】。
4. `GpuLight`、View-space Clustered Lighting、Camera-relative `WorldLightGrid` 与双路径读取【已完成】。
5. 体素发光方块解析光代理（含 `analyticLightOwnsEmission` 归属）与 glTF `KHR_lights_punctual` / 场景格式 v4 手工 Point Light 实体【已完成】。
6. 局部灯阴影（Spot Atlas / Point Cube Array / 缓存失效修订）【已完成】。
7. Sky IBL（128×128 HDR Cubemap、8 级 GGX Prefilter、256×256 DFG LUT、双代分帧更新）【已完成】。
8. Reflection Probe Grid（96B GPU 布局、16 米网格、Top-4 Box Projection）与双场景 128×128 RGBA16F 六面异步捕获【已完成，并锁定 18 项 OpenGL/Vulkan 参考图清单】。

### 剩余收尾项

- 在 `src/renderer/contracts/RenderFeatureContract.cpp` 中将 `ReflectionProbeGrid` 加入 `currentImplementedRenderFeatureMask()` 并同步单元测试。

## 5. M2：Bindless GPU Scene 底层与 AS 基础【已完成】

### 任务与状态

1. Vulkan Shader Target 升级至 Vulkan 1.3 / SPIR-V 1.6（强制 `shaderDemoteToHelperInvocation`）【已完成】。
2. RHI Descriptor Array、Binding Flags、批量原子更新与代际安全生命周期【已完成】。
3. Vulkan `GlobalBindlessSet`（Binding 0–3 固定数组 + Binding 4 Active TLAS）、192B/128B `GpuSceneBufferSet` 底层表及双运行时所有权【已完成】。
4. RHI AS/OMM Handle、Build Size、Build/Copy/Query/Barrier、Device Address 与 `drawIndexedIndirectCount`【已完成】。
5. Vulkan AS/Ray Query/OMM 扩展加载、Submission Sequence 延迟销毁与 OpenGL 明确拒绝【已完成】。
6. `TerrainBlasCache`（SubChunk 粒度共形单位面 + `1/2048` 壳外扩 + 16B `TerrainPrimitiveMetadata` + OMM + 预算化 Build/Compaction/原子换代）【已完成】。
7. `StaticMeshBlasCache`（多资产共享压缩 BLAS）与 `SceneTlasCache`（代际快照、24-bit Custom Index、固定 Mask）【已完成】。
8. 全套 RHI / AS / Cutout Candidate / OMM Vulkan Smoke 与 Validation 验收【已完成】。

## 6. M3：RTGI 与 NRD【收口中】

### 已完成任务

1. RTGI Compute Ray Query、固定空间 Blue Noise + 像素扰动 R2 + Cosine Sampling 与生产 `RtgiTracePass`。
2. 体素 Cutout Candidate（含 `0.1` Cutoff、Ray Cone LOD、动画纹理层）与 Terrain Opacity Micromap（V03 正式 1000 帧 A/B 已通过，Trace p95 `-25.40%`）。
3. 模型静态几何/材质次级命中读取与 Alpha Mask Candidate。
4. 次级太阳/月亮、Camera-relative `WorldLightGrid` 局部灯、Emissive 与太阳瓣抑制的天空 Miss。
5. 按 NRD Method 独立编译的 `RtgiSignalPackPass`（线性 RGB / 真实距离 与 YCoCg / 归一化距离）。
6. NRD 4.17.3 离线源码/SPIR-V/License 集成与 `NrdRenderGraphBridge`。
7. Pre-exposure 异步读回闭环、按 `TemporalHistoryOwner` 细分的历史重置、`complete_gpu_frame_ms` 跨图计时、AS 分项遥测、RTGI Counter 归约、Deferred Debug View 89–92/98–101 与 Linear EXR 捕获基础链。

### M3 剩余收口任务（按执行顺序）

1. **清理旧门禁遗留的错误/冗余代码（先止血降噪、释放显存与 GPU 时间）**：
   - 移除编译期已禁用的辅助估算器死链路：`RtgiEmissiveTemporalPass`（含 2×RGBA32F + 2×RGBA16F 全零历史与每帧 Compute Pass）、`RTGI.EmissiveDirectRadiance`、`deferred_lighting.frag` 的 `uRtgiEmissiveDirectTex`、`SceneTlasCache` 的 `rtgiEmissiveGeometryBuffer`、`rtgi_trace.comp` 中 `#if RTGI_ENABLE_AUXILIARY_LIGHTING` 下约 680 行死代码及 `rtgi_trace_counter_reduce.comp` 中 12 个恒为 Inactive 的 Emissive 计数器 word。
   - 将 4 张全分辨率验证纹理（`RTGI.RawDiffuseValidationOutput`、`NRD.DiffuseValidationOutput`、`RTGI.LeakageNormalValidationOutput`、`RTGI.LeakageViewZValidationOutput`）、`RtgiValidationComposePass` 及 `rtgi_trace`/`nrd_guide_prep` 的额外验证写入改为**仅在显式 HDR 验证捕获激活时创建和执行**；`DeferredPipeline` 仅按当前 Method 创建单张 Signal Pack 目标。
   - `DeferredRenderTargets` 按需分配 SSGI 历史纹理（RTGI 启用且 SSGI 关闭时不常驻）。
2. **修复静态画质验证契约并通过 V01/V02/M03 静态门禁**：
   - 将离线 Reference 采样序列解除 64 帧周期上限，升级为 **1024–4096 spp 收敛 Reference** 并先执行两半收敛自检（局部 SSIM ≥ 0.99、均值锚定 p95 ≤ 3%）。
   - 重写 `RtgiQualityValidationContract`：改为曝光归一化 11×11 局部滑窗 SSIM（≥ 0.95）、稳态均值能量偏差（≤ 5%）、均值锚定相对误差（p50 ≤ 8%、p95 ≤ 25%）；修复 `calculateRtgiLeakageBand` 起点未泄漏仍扩张的 BFS Bug，改用 `p99 ≤ 2 px` 且泄漏占比 ≤ 5%；调整 V02 ROI 至真实包含几何不连续边界的区域。
3. **补齐动态 2.5D Z Motion 并闭环动态门禁**：
   - 补齐 `nrd_guide_prep.comp` 对动态物体的真实 `previousPositiveViewZ - currentPositiveViewZ` 计算（不再仅靠静态 `currentClipToPreviousView`）。
   - 为 V03/V06/M06 接入受控残影（8 帧 < 2%）、风动拖尾与 Camera Cut 历史重置自动验收。
4. **补齐 Performance 模式 `REBLUR_DIFFUSE` + Checkerboard 1 spp**：
   - 在 `RtgiSettings`、`RtgiTracePass`、`RtgiSignalPackPass` 与 `NrdRenderGraphBridge` 接通 Checkerboard 1 spp 追踪与 NRD Checkerboard Mode，独立完成 REBLUR 质量与成本验证。
5. **M3 分项性能与 384 高度区块基线验收**：
   - 在 RTX 4060 Laptop 8GB 的 **720p Render Extent（产品性能基准 Profile）** 上，以 300 帧预热 + 1000 帧采样验收 `RTGI + NRD` 合计 GPU p95 ≤ `5.50 ms`（Quality）/ ≤ `3.80 ms`（Performance）；同步复测 384 高度区块（24 SubChunk）下的 `TerrainBlasCache` 驻留与构建峰值，并定位体素 `update+render` 墙钟热点。

### 完成条件

- 体素洞穴间接光不随屏幕朝向消失，模型次级材质/Emissive/法线正确，Vulkan Modern 间接漫反射仅来自 RTGI。
- V01/V02/M03 通过修订后的静态门禁（收敛 Reference），V03/V06/M06 通过动态门禁。
- Quality（RELAX）与 Performance（REBLUR + Checkerboard）均满足 M3 分项 GPU 预算，正常生产帧无验证/废弃辅助资源常驻。

## 7. M4：GPU Scene、剔除与资产管线（拆分为 M4a / M4b）

### M4a：核心 GPU Scene 与剔除闭环（M6 强依赖）

1. **前置修复**：定位并根治体素现有 `hiz_build.comp`、`hiz_cull.comp` 与 `shadow_cull.comp` 的错误剔除缺陷，建立零误剔除自动回归。
2. 将 `GpuSceneBufferSet`（Instance/Geometry/Material Dirty Span Upload）正式接入体素 `WorldRenderBuffer` 与模型资产注册表。
3. 建设统一 GPU Frustum/Distance/Hi-Z Occlusion Culling 与 Visibility History，输出 GBuffer/Shadow/Transparent/Probe 的 Indirect Command 与 Draw Count（消费 RHI `drawIndexedIndirectCount`）。
4. `ModelSceneRuntime` 彻底移除逐实例/逐 Primitive CPU 提交。

**M4a 完成条件**：体素 Hi-Z/Shadow 剔除零误剔除；384 高度区块高速流送（V05）与编辑（V06）无句柄/代际错误；1000 模型实例（M05）CPU Submission 不随实例数线性增长，资产卸载无悬空引用。

### M4b：离线 LOD、Meshlet 与变形动画（独立扩展，不阻塞 M5/M6）

1. glTF 离线 LOD Chain 与 64v/126t Meshlet 构建产物，Compute Meshlet Culling（及可选 `VK_EXT_mesh_shader` 模式）。
2. 体素远景简化 LOD 与接缝裙边。
3. Compute Morph/Skinning 双帧顶点缓冲、物体级 2.5D Velocity 与动态 BLAS Update（遵循已冻结的 `DynamicBlasPolicyContract`）。

**M4b 完成条件**：模型 LOD 切换与 Meshlet 剔除通过 Debug Overlay 验收；M06 蒙皮/Morph 动画的光栅、运动矢量与动态 BLAS 同帧一致。

## 8. M5：多层透明与光追反射（拆分为 M5a / M5b）

> 说明：Reflection Probe Grid 与双场景 Capture 已在 M1 完成，不再重复排入 M5。

### M5a：Vulkan PPLL 多层透明与真实厚度/折射

1. PPLL Head/Node/Counter、Gather、全局池耗尽报错与单像素超 `K` 层尾层近似 + 溢出计数/热图。
2. 逐像素确定性排序（键 `(linearDepth, stableObjectId, primitiveId)`）、Closed Volume Interface Pairing 与真实几何厚度。
3. Tile-based Active Layer Skip + Back-to-front Ping/Pong Layer Resolve、粗糙透射卷积、Beer-Lambert 吸收与 TIR。
4. 体素玻璃/冰/水与 glTF Transmission/Volume 共用核心；输出 `TransparentVelocity`、`ReactiveMask` 与 `TransparencyAndCompositionMask`。
5. 在 RTX 4060 Laptop 8GB 上实测 `K=4` / `K=8` 的 GPU p95 与显存，标定 Quality/Performance 预设默认 `K` 值。

**M5a 完成条件**：多层玻璃顺序与 100 次随机提交顺序无关（含共面）；体素连续玻璃、水下切换与模型厚玻璃呈现真实厚度与层间吸收；透明运动无持续拖影；V04/M04 零层数溢出，压测准确报告溢出与热图。

### M5b：RT Reflection + NRD Specular（独立评估接入）

1. 接入独立 Specular Ray Query Trace 与 `RELAX_SPECULAR`/`REBLUR_SPECULAR`（独立 NRD Permanent History，不与 Diffuse RTGI 共享）。
2. 接入统一反射合成与分来源 Debug View；在 RTX 4060 Laptop 8GB 上核验叠加 RTGI + PPLL 后的总帧时间与显存，决定是否纳入默认 Modern Quality 或保持独立可选项。

## 9. M6：动态分辨率、HDR 与全管线 60 FPS 优化

### 任务

1. `TemporalFrameContract` 拆分 `resourceExtent`/`renderExtent`/`signalExtent`/`outputExtent` 与 `renderRect`/`signalRect`。
2. 接入跨图 GPU Timestamp 驱动的 `DynamicResolutionController`（仅调 Active Rect，不改渲染算法）。
3. 补全全场景运动矢量与统一 `TemporalHistoryRegistry`。
4. 保持 **Linear Rec.709 工作色域**，完善 Display Tone Map 与向 SDR sRGB / HDR10（Rec.2020 PQ）/ Linear scRGB 的显式 Output Transform。
5. 实现 Vulkan SDR / HDR10 / scRGB Swapchain、`VK_EXT_hdr_metadata` 与 Windows DLSS-G（Streamline 2.12.0）格式/色域 Interop 契约。
6. 基于 Nsight / RenderDoc 的全管线 Shader、Async Compute、显存与 Transient Aliasing 优化，打通 1080p Output（720p Render Extent）产品性能基准 Profile。

### 完成条件

- RTX 4060 Laptop 8GB 在产品性能基准 Profile 下，V07/V05/M03/M05 四个场景均满足完整 GPU Span p95 ≤ `16.67 ms`、CPU Render p95 ≤ `3.0 ms`（V05 ≤ `3.5 ms`）、显存 ≤ `6.5 GiB`。
- 动态分辨率稳定收敛且不改变选中算法。
- SDR/HDR 转换与 PQ 码值通过自动化数值验证，无显存预算超订与瞬态资源生命周期错误。

## 10. M7：双场景发布验收

### 分层任务

- **自动化 CI 矩阵**：全量单元/契约/Smoke Test、Linux Vulkan/OpenGL（`build.sh`）与 Windows Vulkan/OpenGL（`build.ps1`）构建、带图像容差的参考回归、NRD License/Notice/Hash/构建开关自动检查。
- **发布候选长稳与实机门禁**：RTX 4060 Laptop 长时 30 分钟 V05（384 高度）飞行与 M06 动画、100 次 Resize/Fullscreen/World Reload/Backend Restart、实机 HDR 显示器目视与 UI 合成核验、设置 UI / Dashboard / 发布说明终审。

## 11. 风险与控制

| 风险 | 观测信号 | 工程控制 |
| --- | --- | --- |
| 384 高度区块编辑/流送造成 AS 尖峰 | Build Queue、Scratch、p95 AS ms、显存 | SubChunk 粒度、Compaction、每帧公开预算、V05 重建基线 |
| Cutout 射线成本过高 | Candidate/Confirmed 比、Trace ms | Opaque/Cutout BLAS 分类、OMM（已验证 -25.4%）、Ray Cone LOD |
| 动态物体 NRD 拖影 | 残影误差、Disocclusion、动态 2.5D Z Motion | 补齐物体级 2.5D Z Motion、受控移动残影测试、按 Owner 重置 |
| PPLL 耗时与显存过高 | Node 峰值、Tile 活跃层数、Layer Heatmap | Tile 跳过优化、4060 实测标定 `K` 值、超 `K` 层尾层近似 + 计数 |
| 验证/实验代码滞留生产路径 | 分类显存、每帧 Pass 数 | 显式验证模式门控、废弃实验代码及时清理（M3 首要收口） |
| 8GB 显存压力 | `gbuffer_history`、AS、NRD、PPLL 显存峰值 | 按需分配 SSGI/验证历史、AS 压缩、Transient Aliasing、Residency 状态机 |
| 门禁脱离物理可实现性 | Reference 自检两半误差、空边界 ROI | 强制收敛 Reference 前置自检、感知/均值锚定指标、非单点否决统计 |

## 12. 每轮提交要求

每个可验证增量独立提交，提交消息遵循 `<type>(<scope>): <中文 subject>`（不含 AI 生成署名或额外 Footer），示例：

```text
refactor(rtgi): 清理废弃辅助采样链路并门控验证纹理
fix(validation): 升级RTGI收敛参考与局部SSIM门禁契约
feat(nrd): 补齐动态物体2.5D深度运动矢量
```
