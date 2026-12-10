# 现代渲染升级实验与复测归档

> 本文件集中归档 2026-08 期间的 M3 RTGI/NRD 性能复测、Cutout OMM A/B、静态画质迭代实验及门禁复盘结论，避免在各架构规范文档中重复维护流水账。正式架构契约与现行门禁定义以对应专题文档及 [validation-matrix.md](validation-matrix.md) 为准。

## 1. 2026-08-08 性能复测基线（旧 Native 确定性口径）

设备与环境：RTX 4060 Laptop 8GB、Vulkan 驱动 610.43.03、`RELAX_DIFFUSE`、场景契约 v2、300 帧预热 + 1000 帧采样。

**口径说明**：该轮运行直接沿用了确定性验证 Profile（关闭 Async Compute、多线程录制、远级联隔帧更新、云/体积雾隔帧更新，且未启用超分，即 Native 渲染分辨率）；`已追踪 GPU p95` 仅为显式 Pass 阶段和，未包含跨图调度间隙与 AS/TLAS；`update+render p95` 为包含 GPU 等待的墙钟时间，非纯 CPU Render 时间。

| 场景 | 渲染/输出分辨率 | 已追踪 GPU p50 / p95 / p99 | RTGI.Trace p95 | NRD.Dispatch p95 | update+render p50 / p95 / p99 | 平均 FPS | 引擎追踪显存 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| V02 体素洞穴 | 1280×720 | 6.823 / 9.215 / 10.141 ms | 2.664 ms | 2.959 ms | 24.246 / 31.734 / 38.566 ms | 39.42 | 0.943 GiB |
| M03 Sponza | 1280×720 | 7.897 / 10.870 / 12.405 ms | 4.742 ms | 3.642 ms | 10.288 / 14.207 / 15.904 ms | 88.83 | 0.767 GiB |
| V02 体素洞穴 | 1920×1080 | 14.427 / 18.359 / 19.821 ms | 5.462 ms | 6.624 ms | 49.414 / 65.510 / 76.682 ms | 19.07 | 1.334 GiB |
| M03 Sponza | 1920×1080 | 18.594 / 23.321 / 25.547 ms | 10.665 ms | 7.261 ms | 23.123 / 29.974 / 33.493 ms | 40.92 | 1.154 GiB |

关键发现：
1. 720p（对应 1080p Quality 超分 Render Extent）下 GPU 负载健康（9.2–10.9 ms）；Native 1080p 像素量为 2.25×，在关闭全部产品并行优化时超过 16.67 ms。
2. 体素场景在 720p/1080p 下 `update+render` 墙钟显著高于 GPU 时间，且 720p 下 `gbuffer_history` 显存已达 563.6 MB（含未按需释放的 SSGI 历史与常驻验证纹理），成为后续 M3/M4 重点优化项。
3. 同日确认体素现有 Hi-Z 与 GPU Cascade Culling 存在错误剔除可见区块/近处阴影的缺陷，已从 `m3_voxel_rtgi_quality` v3（Hash `5aae41a7d7957a2d`）中显式关闭，移交 M4a 根因修复。

## 2. 2026-08-09 跨图完整 GPU Span、AS 分项与 V03 OMM 正式 A/B

### 2.1 跨图计时与 AS 驻留（3 帧契约验证，非 1000 帧性能门禁）

- `complete_gpu_frame_ms`（跨 `scene_render_graphs` 首尾 GPU Timestamp，不含 UI/Present）：720p Sponza 3 帧 p95 为 `10.768 ms`，体素洞穴 3 帧 p95 为 `9.475 ms`。
- 驻留快照：Sponza 为 1 个 TLAS Instance、1 个唯一 BLAS（18,176 B）；体素洞穴为 256 个 TLAS Instance、255 个 Terrain BLAS、203,188 个 Terrain Primitive（202,312 Opaque + 876 Cutout）、5,397,760 B Terrain BLAS。
- 注：2026-10-02 区块高度已扩展至 384（24 SubChunk），体素 BLAS 驻留与流送数据需按新高度重采。

### 2.2 V03 Forest Cutout：Candidate Loop vs Opacity Micromap（正式 1000 帧 A/B）

相同 `mecraft.forest_cutout` Fixture（12 个树冠、草地与高草，6,926 个 Cutout Primitive）、Camera Path、Alpha 纹理、质量 Profile 与 RTX 4060 Laptop，300 帧预热 + 1000 帧采样：

| 指标 | Candidate Loop | Opacity Micromap (4-state, subdiv 4) | 变化 |
| --- | ---: | ---: | ---: |
| `RTGI.Trace` p95 | 3.759872 ms | 2.804736 ms | -25.40% |
| Complete GPU Span p95 | 17.859584 ms | 16.940544 ms | -5.15% |
| Candidate 总量 | 716,114,823 | 128,248,955 | -82.09% |
| Confirmed 总量 | 538,191,865 | 92,007,395 | -82.90% |
| RHI 总内存 | 1,012,668,336 B | 1,013,282,224 B | +613,888 B |

- 常驻 52 个 Micromap（598,144 B），1,773,056 个 microtriangle 精确分为 `1,145,448` Opaque、`510,754` Transparent、`116,854` Unknown Opaque（`= 6,926 × 256`）。
- 最终显示 PNG 差异：RGB MAE `0.000992`、RMSE `0.002267`、全局亮度 SSIM `0.999885`。
- 结论：由 `rtgi_cutout_traversal_ab.json` 与 `rtgi_cutout_traversal_ab_test` 锁定，V03 Vulkan 质量路径正式采用 `opacity_micromap`，Candidate Loop 保留为诊断对照轴。

## 3. 2026-08-09 ~ 2026-08-21 M3 旧静态画质门禁实验记录与复盘

### 3.1 期间定位并修复的真实渲染/验证缺陷（有效成果）

以下改动解决的是真实架构或数值 Bug，均予以保留：
1. **Render Graph 瞬态别名误读**：图外捕获曾读到已复用的瞬态纹理，改为在图内最后有效访问点导出。
2. **验证帧时钟复用**：readiness render 与正式 render 复用逻辑样本编号，导致 NRD 每帧触发 `FrameDiscontinuity` Restart；引入独立实际渲染时钟后，V01 恢复为 Restart `0`、Continue `32`。
3. **未 settled 资源污染历史**：模型等待 `SceneTlasCache::isSettled()`、体素等待 Terrain/Probe settled，未就绪帧丢弃时域上下文与 NRD 历史，AS Pending 归零。
4. **RELAX Anti-firefly 负偏差**：在有界 1 spp Diffuse 信号上产生约 `-11.8%` 稳态能量损失；关闭后均值偏差收窄至 `-1.5%`，生产 RELAX 固定关闭 Anti-firefly（REBLUR 保持独立设置）。
5. **NRD `minMaterialForDiffuse` 语义**：Primary Material ID `0..3` 仅用于编码，Diffuse 降噪在主表面材质调制之前执行，恢复 `minMaterialForDiffuse = 4` 避免按粗糙度/SSS/发光拆分入射漫反射历史。
6. **NRD 右手系 View-Z 符号**：`nrd_guide_prep.comp` 改为输出负 `signedViewZ`，修复相机运动重投影镜像问题。
7. **体素解析光自发光归属**：通过 `analyticLightOwnsEmission` 避免已注册为 `GpuLight` 的体素发光方块在次级命中时被重复计能。
8. **主表面射线提交最近交点**：修正材质追踪不得使用 `TerminateOnFirstHit`。

### 3.2 被证伪或已撤回的调参/辅助采样实验

在旧门禁（64 spp Reference、固定 `1e-4` 分母下限的线性相对误差 `p95 <= 10%`、全局单窗口 SSIM `>= 0.95`、全图极值 `maxBandWidth <= 2 Pixels`）约束下，依次完成了以下单变量 A/B，均未通过旧门禁：

| 场景 | 实验变量 | 关键观测（旧口径） | 处置 |
| --- | --- | --- | --- |
| V01 | 采样序列：8×8 分层 vs 64 点 parity Hammersley | HDR p95 `0.782` vs `0.475`；Ref 两半 p95 仍达 `1.294`（129.4%） | 排除采样域漏覆盖，证明 64 spp Reference 未收敛 |
| V01 | RELAX 主历史上限 30 vs 64 帧 | HDR p95 `0.4733` vs `0.4733`（无变化） | 恢复按 0.5 s 计算 |
| V01 | RELAX Diffuse Pre-pass 半径 30/15/5/1 px | HDR p95 `0.475→0.421`，均值负偏扩至 `-4.2%`，max Leakage 仍 `3 px` | 恢复 SDK 默认 `30 px` |
| V02 | RELAX A-Trous 迭代 5 vs 8 vs 3 | SSIM `0.788/0.786`，HDR p95 `0.507/0.508`（或 `0.117/0.114`），max Leakage 仍 `3 px` | 生产保持 `5` |
| V02 | NRD Guide 法线改体素几何法线 | HDR p95 恶化至 `0.157` | 撤回，NRD Guide 保持 shading normal |
| V02 | 仅 Leakage Guide 改体素几何法线 | `boundary_pixel_count` 由 `10092` 骤降至 `0`（ROI 无几何断层） | 暴露 V02 ROI 选区不含真实几何边界 |
| V02 | 天空可见性先验 / 固定 Sky Ambient / REBLUR 替换 | REBLUR p95 `0.507`（后期双路径对照 `0.851`）、GPU p95 `25.36 ms`，均劣于 RELAX | 生产质量档保持 RELAX |
| V02 | 解析光前向导引（1/2 样本）+ 双主路径 + 发光体 NEE | Raw 方差下降，但 HDR p95 仍 `0.117`、max Leakage 仍 `3 px`，且 Shader 寄存器爆炸导致 GPU occupancy 崩塌 | 2026-08-21 提交 `6a812966` 编译期裁剪（`RTGI_ENABLE_AUXILIARY_LIGHTING=0`），遗留死链路列入清理清单 |
| M03 | 300+32/64 静态复测 + Counter v2 | 115,200 像素 100% 合法 Hit，无 Miss/NonFinite；但 Ref 非零覆盖仅 `31.12%`，Ref 两半 SSIM `0.146`、HDR p95 `1294.95`（129,495%），Denoised HDR p95 `302.83` | 确认旧 64 spp Reference 在间接光主导场景完全发散 |

### 3.3 旧 M3 静态门禁的根本缺陷复盘（2026-12 修订依据）

上述实验停滞的根因在于**旧门禁本身存在四个数学与实现错误**：
1. **离线 Reference 仅 64 spp 却卡 10% 逐像素 p95**：V01 两半误差 129.4%、M03 两半误差 129,495%，意味着连零误差理论真值对照该 Reference 也会惨败。离线参考图必须提升至真正收敛的 SPP（1024–4096 spp）并先通过自身两半收敛门槛。
2. **暗场景套用 LDR 常量单窗口全局 SSIM**：`C1=1e-4, C2=9e-4` 远大于 V01 线性亮度平方（`~6.8e-6`），导致 SSIM 被恒定拉高至 `~0.997` 失去区分度，且单窗口统计无法反映局部模糊。现已修订为曝光归一化/Tone-mapped 域的 11×11 局部滑窗 SSIM。
3. **固定 `1e-4` 分母下限放大暗部不可见误差**：实测 `0.0003` 的绝对误差在暗部即成 `300%` 相对误差。现已修订为稳态均值能量偏差（`±5%`）+ 均值锚定相对误差（`max(R, 0.05 * mean(R))`）。
4. **Leakage Band 存在 BFS 逻辑 Bug 与极值一票否决**：旧实现在 `distance == 0` 自身未泄漏时仍向外扩展，且以全 ROI 最大单链 `max <= 2 px` 一票否决。现已要求修复 BFS 起点判定、采用 `p99 <= 2 px` 与泄漏面积占比，并修正 V02 ROI 以覆盖真实几何断层。
