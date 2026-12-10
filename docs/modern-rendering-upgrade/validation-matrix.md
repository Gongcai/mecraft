# 现代渲染验收矩阵

> 本矩阵定义各阶段的**可执行验收门禁**，并区分“自动化 CI / PR 门禁”与“发布候选长稳 / 实机门禁”。2026-08 历史复测记录及旧 M3 门禁缺陷复盘见 [experiment-log.md](experiment-log.md)。

## 1. 测试资产与环境

### 1.1 体素场景集

| ID | 场景 | 覆盖内容 |
| --- | --- | --- |
| V01 | Window Room | 单窗室内、太阳扫描、白炉材质、彩色发光方块 |
| V02 | Cave Turn | 洞穴拐角、完全离屏间接光、移动相机（须含真实几何不连续边界） |
| V03 | Forest Cutout | 12 树冠/草地/高草、风动、Cutout Ray Candidate / OMM |
| V04 | Glass Water Lab | 多层玻璃、染色玻璃、冰、水面、水下相机（声明最大有效层数预算） |
| V05 | Streaming Flight | 384 高度区块高速飞行、加载/卸载、浮动原点 |
| V06 | Dynamic Blocks | 方块破坏/放置、活塞、移动方块、方块实体、生物、2.5D Z Motion |
| V07 | Local Light Village | 火把、灯笼、发光方块、室内外 Probe 与局部阴影 |

### 1.2 模型场景集

| ID | 场景 | 覆盖内容 |
| --- | --- | --- |
| M01 | Material Grid | 4×5 Metallic/Roughness/IOR/Clearcoat 扫描 |
| M02 | Damaged Helmet | 标准 Metallic-Roughness、Normal、IBL |
| M03 | Sponza Atrium | 大场景、局部灯、阴影、RTGI、Emissive |
| M04 | Transmission Lab | glTF Transmission/Volume、厚玻璃、多 Primitive（声明最大有效层数预算） |
| M05 | Instance Stress | 1000 实例、遮挡、GPU Culling（M4b 叠加 LOD/Meshlet） |
| M06 | Animation Lab | Skin、Morph、Current/Previous Vertex、动态 2.5D Motion、BLAS Update |
| M07 | Probe Interior | 多房间 Reflection Probe、Box Projection、镜面材质 |

测试资产、世界存档、Camera Path、随机种子、天气、时间、资产 Hash 和渲染设置均版本化。

### 1.3 参考图锁定与跨平台图像回归策略

仓库已锁定 18 项 OpenGL/Vulkan 1280×720 参考图（`manifest.json`：2 个 M0 v1 基线 + 7 个 v2 场景 V01/V02/V07/M01/M02/M03/M07）及 Vulkan RTGI 专用的 `rtgi_manifest.json`（含 `v03_forest_cutout`、`m3_voxel_rtgi_cave`、`m3_model_rtgi_sponza`）。

区分两类校验，避免跨驱动/跨平台误报：

- **资产完整性校验（字节 Hash）**：以字节数、FNV-1a 64 和 SHA-256 锁定已入库的参考图与场景契约文件本身未被意外篡改。
- **渲染回归对比（图像容差）**：在跨 Linux/Windows 或驱动/GPU 变更环境中，禁止用 PNG 字节 Hash 作为像素通过门槛，改用带容差的感知/数值对比（sRGB 全局 SSIM ≥ 0.995 且 RGB RMSE ≤ 0.01，零 Validation/VUID 错误）。

## 2. 功能矩阵

| 能力 | 归属阶段 | 体素验收 | 模型验收 | 自动检查 | 通过标准 |
| --- | --- | --- | --- | --- | --- |
| Voxel GI 删除 | M0 | 全部 | 全部 | 源码/构建/设置/Shader 扫描 | 不创建 3D 体积、运行时引用为 0 |
| 统一材质 | M1 | V01/V07 | M01/M02 | Reference Pixel、Material ID | Base/F0/Roughness/Emission 语义一致 |
| Clustered Light & WorldLightGrid | M1/M3 | V07 | M03 | Cluster/Grid 统计与容量错误 | 无容量溢出，光源覆盖正确 |
| 局部灯阴影 | M1 | V07 | M03 | Shadow ID/Atlas Heatmap | 无错误复用，动态遮挡者更新 |
| GGX IBL | M1 | V01 | M01/M02 | Roughness Mip/DFG View | 扫描连续，高粗糙金属能量稳定 |
| Reflection Probe Grid | M1 | V02/V07 | M07 | Probe ID/Weight & Feature Mask | 过渡连续，Box Projection 正确，能力掩码已同步 |
| Bindless Set & Scene 表 | M2/M4a | V03/V07 | M05 | Slot/Generation Validation | 无悬空槽与错绑 |
| Chunk BLAS & OMM | M2/M3 | V03/V05/V06 | 不适用 | BLAS Revision/OMM 分区 | 共形无 T-Junction 漏光，OMM 收益锁定 |
| Model BLAS/TLAS | M2 | V06 实体 | M02/M05 | Instance Custom ID | 多实例共享，Transform 正确 |
| Cutout Ray Query | M3 | V03 | M03 Alpha Mask | Candidate/Confirmed Counter | 与光栅 Alpha Cutoff 一致 |
| Raw RTGI & NRD RELAX | M3 | V01/V02 | M03 | 第 3 节静态/动态门槛 | 达到收敛参考与泄漏/拖影门槛 |
| NRD REBLUR + Checkerboard | M3 | V02/V06 | M03/M06 | 质量门槛 + 分项 GPU ms | Checkerboard 追踪与 NRD 模式同步且达标 |
| GPU Culling & 修复 Hi-Z/Cascade | M4a | V05/V07 | M05 | 零误剔除测试 + Indirect Count | 可见结果完整，CPU Draw 不随实例线性增长 |
| LOD / Meshlet | M4b | V05 | M05 | LOD/Meshlet Overlay | 无抖动、裂缝、材质边界破坏 |
| Skin/Morph & 动态 BLAS | M4b | V06 实体 | M06 | Position Delta / BLAS Age | 光栅、2.5D Velocity、RT 几何同帧一致 |
| PPLL 多层透明与真实厚度 | M5a | V04 | M04 | 排序不变性 / 厚度 / 溢出计数 | 与提交顺序无关，层间吸收/折射正确 |
| RT Reflection + NRD Specular | M5b | V04/V07 | M04/M07 | 独立历史 / 反射来源权重 | 无重复计能，不共享 Diffuse 历史 |
| 动态分辨率 | M6 | V05/V07 | M03/M05 | Scale/GPU p95/边界清理 | 收敛稳定，不偷换渲染算法 |
| SDR / HDR10 / scRGB 输出 | M6 | V01/V07 | M01/M04 | Format/Metadata/PQ 码值 | 数值与实机显示、UI 合成正确 |

## 3. RTGI 与 NRD 画质门槛（M3 修订版）

> 修订说明：原 64 spp Reference + 固定 `1e-4` 分母下限 10% 相对误差 p95 + 单窗口 LDR 常数 SSIM + 极值 max-2px Leakage 经实测证伪（详见 [experiment-log.md](experiment-log.md) 第 3.3 节）。现统一采用以下统计学自洽、可执行的门禁契约。

### 3.1 离线收敛 Reference 契约（前置有效性门槛）

- 每个静态验证镜头离线采集 **1024–4096 spp**（默认 1024 spp，间接光极稀疏镜头如 M03 Sponza 使用 2048–4096 spp）Diffuse Reference，关闭 NRD，采用无 64 周期上限的像素独立低差异序列（如 R2 / Halton / Sobol 或参数化 N 点 Hammersley），使用与生产 1 spp 完全一致的一次反弹材质与灯光公式，以 Linear EXR 保存。
- **Reference 自身收敛硬前提**：在评测降噪器前，必须先将 Reference 拆为前后两半（`N/2` spp vs `N/2` spp）执行自检，满足：
  - 曝光归一化 11×11 局部滑窗 SSIM **≥ 0.99**；
  - 均值锚定相对亮度误差 p95 **≤ 3%**（公式见 3.2）。
  - 若 Reference 自身未通过收敛自检，报告直接返回 `ReferenceNotConverged`，禁止据此评测去噪器或驱动生产着色器改动。

### 3.2 静态画面门禁

在 V01、V02、M03 的固定版本化 ROI（须排除天空、曝光饱和区及随机动画，且经人工与工具复核**确实包含真实几何深度/法线断层**，其中 V02 ROI 须从旧无边界平面调整至含洞穴拐角几何边界的区域）中，预热 300 帧后采样 32 帧；取**第 32 帧稳态单帧**作为实时质量评价对象（32 帧平均作为偏置辅助诊断）：

| 编号 | 指标 | 定义与口径 | 通过门槛 |
| --- | --- | --- | --- |
| S1 | 时域方差降幅 | 32 帧序列中，ROI 内 Denoised 逐像素无偏亮度方差相对 Raw 1 spp 的降幅 | **≥ 70%** |
| S2 | 稳态能量守恒（均值偏差） | ROI 线性平均亮度偏差 `|mean(D) - mean(R)| / max(mean(R), 1e-6)` | **≤ 5%** |
| S3 | 感知结构保真（局部 SSIM） | 使用 Profile 固定曝光与统一 Tone Map 映射至 `[0, 1]` 后，计算标准 **11×11 高斯滑窗 SSIM**（消除旧单窗口与暗场 `C1/C2` 失效问题） | **≥ 0.95** |
| S4 | 均值锚定逐像素 HDR 误差 | 定义相对误差 `e(p) = |L(D_p) - L(R_p)| / max(L(R_p), 0.05 * mean(L(R)))`（避免暗区 `1e-4` 分母放大不可见误差） | **p50 ≤ 8% 且 p95 ≤ 25%** |
| S5 | 几何边界泄漏带（修复后 BFS） | 仅基于真实几何深度（相对差 > 2%）或几何法线（点积 < 0.95）断层建立边界，且 ROI 必须满足 `boundary_pixel_count > 0`；**修复 BFS 起点逻辑（仅自身发生方向性超阈泄漏的边界像素才向外扩张）**，以收敛 Reference 对比度 `10%` 判定 | **泄漏带宽 p99 ≤ 2 Pixels 且泄漏带像素占边界邻域比 ≤ 5%**（`maxBandWidth` 仅作诊断锚点，不再单点一票否决） |
| S6 | 非法像素与 AS 就绪 | 全 ROI `NaN/Inf`、Raw 负辐射与保守整帧 `AS Pending` 像素计数 | **全部严格为 0** |

**生产零泄漏约束**：捕获 EXR 与 `LeakageNormal`/`LeakageViewZ` 仅在显式验证捕获模式激活时创建和写入，禁止在正常游戏与性能基准帧常驻或运行。

### 3.3 动态画面门禁

在 V03、V06、M06 的 Camera Path 与受控动态 Fixture 中（**前置要求：`nrd_guide_prep.comp` 已补齐动态物体的真实 2.5D Z Motion**）：

- **受控残影测试**：黑背板前移动高对比发光/受光方块，对比无历史单帧 Reference；物体离开像素后 8 帧内，残留亮度低于峰值变化的 **2%**。
- **相机重投影**：Camera Translation / Rotation 的重投影方向错误像素为 **0**。
- **动态 2.5D Motion**：动态刚体与移动方块的 Z 分量满足真实 `previousPositiveViewZ - currentPositiveViewZ`，深度变化可被 NRD 正确拒绝。
- **Cutout 风动边缘**：V03 树叶/草风动边缘不形成持续超过 3 帧的实色拖尾。
- **历史重置**：Camera Cut 后首帧 History Length 为 0，后续单调进入稳定范围。
- **动态分辨率 Rect 变化（M6）**：Active Rect 缩放期间无未清理边缘与周期闪烁。

### 3.4 RELAX 与 REBLUR 独立判定

`RELAX_DIFFUSE`（全像素 1 spp）与 `REBLUR_DIFFUSE`（Checkerboard 1 spp）分开归档判定：RELAX 以 3.2 质量门槛为主，REBLUR 允许 S4 误差放宽至 `p50 ≤ 12% / p95 ≤ 32%`、`S3 ≥ 0.92`，但必须满足更低的分项 GPU 成本（见第 6 节）。Method 切换必须清空对应历史并上报 Reset Reason。

## 4. 透明画质门槛（M5a）

| 测试 | 操作 | 通过标准 |
| --- | --- | --- |
| 排序不变性 | 随机化 Primitive/Instance 提交顺序 100 次（含共面场景） | 按 `(depth, stableObjectId, primitiveId)` 二级键排序，输出在浮点容差内一致 |
| 多层观察 | 三层不同颜色玻璃叠放 | 前层可读取已处理后层，次序正确 |
| 厚度 | 0.25 / 0.5 / 1 / 2 m 同材质体积 | Optical Distance 线性，吸收符合 Beer-Lambert |
| 粗糙度 | 0..1 连续扫描 | 无 LOD 台阶，模糊半径单调 |
| IOR | 1.0 / 1.33 / 1.5 / 2.0 | 折射方向、F0、TIR 与参考一致 |
| 水下切换 | 相机穿越水面 | 介质、曝光与历史在同帧切换 |
| 动态玻璃 | 活塞/模型平移旋转 | Velocity 正确，无背景粘连 |
| 容量与溢出 | （1）V04/M04 正常预算场景；（2）构造超 `K` 层像素与超全局池压测 | （1）正常场景 `perPixelLayerOverflowCount == 0` 且无全局池耗尽；（2）压测准确上报 `perPixelLayerOverflowCount` / 热图与 `TransparentStorageExhausted` |

## 5. GPU Scene 与 AS 稳定性（分层执行）

### 5.1 自动化 CI / 阶段合入回归（短时）

- V06 连续编辑边界方块 100 帧，验证相邻 SubChunk 修订（384 高度）与 BLAS 换代。
- M05 创建/销毁 1000 实例与资产卸载循环 10 轮，验证无 Bindless Generation / Device Address / Submission Token 错误。
- Resize / World Reload 各 10 次。
- Vulkan Validation Error 严格为 0，光栅与 TLAS Overlay 一致。

### 5.2 发布候选长稳压力（M7 夜间/发版前）

- V05（384 高度区块）连续飞行 30 分钟，覆盖区块加载/卸载与浮动原点循环。
- M06 播放 Skin/Morph 动画 30 分钟并循环 Asset Reload（若纳入 M4b）。
- Resize / Fullscreen / World Reload / Backend Restart 各 100 次。
- 稳态显存无单调增长，峰值 ≤ 6.5 GiB，停止场景修改后 AS Build Queue 在规定帧数内排空。

## 6. 性能矩阵

### 6.1 统一口径

- **目标设备**：RTX 4060 Laptop 8GB，固定高性能电源模式，Release / RelWithDebInfo，关闭 GPU Debug Validation。
- **采集窗口**：每组预热 300 帧，采集 1000 个真实渲染帧；总 GPU p95 必须取跨图完整 `complete_gpu_frame_ms`。
- **执行配置**：使用 **产品性能基准 Profile**（`1920×1080` Output + **FSR 3.1 / DLSS Quality 对应 `1280×720` Render Extent**，开启正式产品 Async Compute、多线程录制、远级联隔帧与云/体积雾间隔）。Native 1080p 仅作附加观察存档。Frame Generation 展示 FPS 单列，不折算入 GPU p95。

### 6.2 M3 分项性能门禁（仅考核 RTGI + NRD 阶段）

| 场景 | 口径（720p Render Extent） | RTGI + NRD 合计 GPU p95 | 备注 |
| --- | --- | ---: | --- |
| V02 / V03 / M03 | Modern Quality (`RELAX_DIFFUSE`, 全像素 1 spp) | **≤ 5.50 ms** | 包含 `RTGI.Trace` + `SignalPack` + `NRD.GuidePrep` + `NRD.Dispatch` |
| V02 / V03 / M03 | Modern Performance (`REBLUR_DIFFUSE`, Checkerboard 1 spp) | **≤ 3.80 ms** | 验证 Checkerboard 实际降本 |

### 6.3 M6/M7 整帧性能门禁（产品性能基准 Profile）

| 场景 | Output / Render / 模式 | 完整 GPU Span p95 | CPU Render p95 | 引擎追踪显存 |
| --- | --- | ---: | ---: | ---: |
| V07 | 1080p Output (720p Render)、Modern Quality | **≤ 16.67 ms** | **≤ 3.0 ms** | **≤ 6.5 GiB** |
| V05 | 1080p Output (720p Render)、Modern Quality、384 高度 Streaming | **≤ 16.67 ms** | **≤ 3.5 ms** | **≤ 6.5 GiB** |
| M03 | 1080p Output (720p Render)、Modern Quality | **≤ 16.67 ms** | **≤ 3.0 ms** | **≤ 6.5 GiB** |
| M05 | 1080p Output (720p Render)、1000 Instances | **≤ 16.67 ms** | **≤ 3.0 ms** | **≤ 6.5 GiB** |

同时报告各大 Pass p50/p95/p99、Triangle、Ray、Candidate、Draw、Cluster、PPLL Node、BLAS/OMM/TLAS 与 NRD Dispatch 统计。

## 7. 后端能力与色彩显示测试

### 7.1 OpenGL Base vs Vulkan Modern

- OpenGL Base：基础 PBR/CSM/SSAO/SSGI/SSR 通过；`VoxelGiClipmap` 引用为 0；RTGI/NRD/PPLL/Bindless/HDR 不出现在可选设置并返回稳定 `BackendFeatureUnavailable`。
- Vulkan Modern：AS/Ray Query/OMM/Descriptor Indexing 校验通过；缺失单个扩展的模拟设备测试返回对应错误码；`RenderFeatureContract` 实现掩码与实际已交付里程碑保持严格同步。

### 7.2 色彩与 HDR 显示测试（自动化与实机分层）

- **自动化数值门禁（CI 可跑）**：Linear Rec.709 → sRGB / Rec.2020 PQ / Linear scRGB 转换矩阵 CPU/GPU 参考测试；Macbeth ColorChecker 与灰阶 SDR 差分；100/203/1000 Nit Patch 的 HDR10 PQ 码值回读；HDR Metadata 与 Peak/Paper White 一致性；Exposure 变化时历史无亮度脉冲。
- **发布候选实机核验（M7）**：在支持 HDR 的真实显示器上核验 HDR10/scRGB 亮度、色域、UI 白色与 Premultiplied Alpha 合成。

## 8. 构建、平台与第三方检查

| 平台 | 后端 | 构建脚本 | 必测内容 |
| --- | --- | --- | --- |
| Linux | Vulkan | `build.sh` | RHI、AS/OMM、RTGI、NRD、FSR 3.1 Upscaling、Render Graph、SDR；设备支持时测 HDR |
| Linux | OpenGL | `build.sh` | Base 能力与公共代码编译 |
| Windows | Vulkan | `build.ps1` | 全部现代管线、FSR 3.1 Upscaling、DLSS SR / DLSS-G（Streamline 2.12.0）、HDR |
| Windows | OpenGL | `build.ps1` | Base 能力与设置边界 |

第三方合规检查：NRD 固定 `4.17.3`（Commit 可追踪）、NVIDIA RTX SDK License 与 Notice 齐全、`MECRAFT_ENABLE_NRD` 开/关构建均通过、产物 Hash 记录与 UI 版本显示准确。

## 9. 发布门禁（M7）

发布候选必须同时满足：

1. 功能矩阵中 M0–M6（及已纳入发布的 M4b/M5b 项）全部 Must 项通过。
2. 体素与模型画质指标达到修订后的第 3、4 节门槛。
3. 四个产品性能场景达到第 6.3 节 GPU、CPU 与显存预算。
4. 自动化回归与发布前长稳压力测试无资源、同步、容量和历史错误。
5. OpenGL/Vulkan 能力状态准确，不改变用户所选算法。
6. Linux/Windows 规定构建与 Smoke Test 通过。
7. NRD 与其他第三方许可证检查通过。
