# GPU Scene 与资产管线

## 1. 目标与分阶段策略

当前体素地形已具备池化 Buffer 与 Multi-Draw Indirect（MDI），模型路径的光追侧也已接入资产级静态 BLAS 与 `SceneTlasCache`；但模型光栅侧仍由 `ModelSceneRuntime` 逐实例、逐 Primitive 提交，且体素现有 Hi-Z 与 GPU Cascade Culling 存在已知误剔除缺陷（当前在体素 RTGI Profile 中被关闭）。

为控制工程风险并避免重资产工具链阻塞主性能闭环，本章工作明确拆分为两阶段：

- **M4a（核心 GPU Scene 与剔除闭环，M6 强依赖）**：修复体素现有 Hi-Z / GPU Cascade Culling 误剔除缺陷；将 `GpuSceneBufferSet` 接入体素区块（含 384 高度 = 24 SubChunk 预算复核）与模型实例；实现 Frustum/Distance/Hi-Z Occlusion GPU Culling 与 `drawIndexedIndirectCount`；消除 `ModelSceneRuntime` 逐实例 CPU 提交。
- **M4b（资产 LOD、Meshlet 与变形动画，独立扩展，不阻塞 M5/M6）**：离线 glTF LOD/Meshlet 生成、Compute Meshlet Culling（及可选 `VK_EXT_mesh_shader`）、体素远景 LOD，以及 Compute Skinning/Morph 双帧顶点与动态 BLAS Update。

## 2. 数据分层

```text
Asset Source
  ├── glTF Mesh / Material / Texture / Skin / Animation
  └── Block Definition / Texture Array / Chunk Mesh (384 height, 24 SubChunks)
          │
          ▼
Canonical Asset Data
  ├── Mesh Geometry + Primitive Metadata
  ├── GpuMaterial (256B) + Bindless Texture Handles
  ├── [M4b] LOD Group + Meshlets
  └── [M4b] Skeleton / Morph / Animation Clips
          │
          ▼
Resident GPU Resources
  ├── Vertex/Index/[M4b]Meshlet Buffers
  ├── Texture/Sampler Descriptors
  ├── BLAS (+ Terrain OMM)
  └── Generation Handles
          │
          ▼
Frame GPU Scene
  ├── Instance (192B) / Previous Transform
  ├── Geometry (128B) / Material (256B) / Light Tables
  ├── Visible Instance / [M4b] Visible Meshlet Lists
  └── Indirect Draw + Draw Count + TLAS Instance Buffers
```

资产数据与帧实例数据分离：相同模型的千个实例共享 Mesh、Material、Texture 和 BLAS，只新增 192 字节 Instance 记录。

## 3. Bindless 资源（M2 已完成底层与运行时发布）

- Vulkan `GlobalBindlessSet` 已实现固定容量的 2D Texture、Cube Texture、Sampler、Storage Buffer（Binding 0–3）与固定 Binding 4 TLAS 的强类型发布、整批原子更新、Submission Sequence 退役与代际槽复用；OpenGL 明确不创建该集合。
- 句柄遵循 `index + generation` 生命周期：资产完全 Resident 后才可进入可见 GPU Scene；销毁前先发布不再引用该槽的新一代 Scene/Material 表，等待最后 Submission Token 完成后再递增 Generation 复用。
- 方块 Albedo/Normal/Specular Texture Array 继续各占一个 Bindless 槽，通过 Material/Primitive Metadata 的 Layer Index 寻址。

## 4. GPU Scene Buffer 与当前实现边界

| Buffer | 内容 | 更新方式 | 阶段归属 |
| --- | --- | --- | --- |
| Instance (192B) | 当前/上一帧 Transform、Bounds、Geometry Range、Stable ID | Dirty Span Upload | 底层 M2 完成，生产者接入 M4a |
| Geometry (128B) | Device Address、Index Range、Material、Bounds、Meshlet Range | 资产修订上传 | 底层 M2 完成，生产者接入 M4a |
| Material (256B) | 统一 PBR 参数与 Bindless Index | Dirty Span Upload | 底层 M2 完成，生产者接入 M4a |
| Light | 统一局部灯 | Dirty Range Upload | M1 已完成 |
| Visible Instance | 实例剔除结果 | GPU 写 | M4a |
| Indirect Command / Draw Count | GBuffer/Shadow/Transparent/Probe 绘制命令与计数 | GPU 写 | RHI `drawIndexedIndirectCount` 已完成，Pass 接入 M4a |
| Visible Meshlet | Meshlet 剔除结果 | GPU 写 | M4b |
| TLAS Instance | Ray Tracing 64B Instance | CPU/GPU 写，AS Build 读 | M2 已完成 CPU 生产链 |

当前底层边界：

- `GpuSceneBufferSet` 已提供固定容量 Material/Geometry/Instance GPU-only Buffer、连续 Dirty Span 上传、Submission Token 确认、Revision 保护与整批原子退役；目前仅 RTGI 使用 `SceneTlasCache` 按代际生成的只读副本，光栅路径的常驻接入归属 M4a。
- `RhiCommandList::drawIndexedIndirectCount` 已在 Vulkan 1.2/1.3 落地并带完整参数校验（OpenGL 显式返回 Unsupported），待 M4a 剔除 Pass 写入命令与计数缓冲。

## 5. GPU Culling 与间接绘制（M4a）

### 5.1 前置缺陷修复（必须先于新剔除链路）

现有体素 `hiz_build.comp`、`hiz_cull.comp` 与 `shadow_cull.comp` 存在错误剔除可见区块或近处阴影的已知问题（因此在 M3 体素 RTGI Profile v3 中被迫关闭）。M4a 首要任务是定位并根治其视锥边界、深度精度/保守 Mip 归约及阴影级联包围盒误差，建立零误剔除回归测试后，再将其推广为统一 GPU Scene 剔除链。

### 5.2 Pass 链与遮挡历史

```text
InstanceUpload (Dirty Span)
      │
      ▼
FrustumAndDistanceCull + Hi-Z Occlusion Test + Visibility History Update
      │
      ├── [M4a] GBuffer / Shadow Cascade / Transparent / Probe Indirect Commands + Draw Count
      └── [M4b] LOD Selection ─► MeshletCull ─► Indirect Commands
```

- 按 Pipeline/Material Class 分桶生成 Indirect Command，配合 Bindless Material ID 彻底消除逐材质 Bind Group 切换。
- Hi-Z 使用上一帧最远深度金字塔做保守遮挡剔除；新出现、快速移动、相机切换或历史失效的实例保持可见标记，遮挡历史按 `stableObjectId` 索引。
- 体素 `WorldRenderBuffer` 将 SubChunk Bounds、Mesh Class、Buffer Range 与 Revision 写入 GPU Scene，GBuffer、CSM 与 Probe Capture 复用统一可见区块产品；Buffer Pool 搬迁改变 Device Address 时同步递增 Geometry Revision。
- `ModelSceneRuntime` 移除逐 Entity 的 `renderToGBuffer`/`renderToShadowMap` 循环，千个实例的 CPU 提交时间不随实例数线性增长。

## 6. LOD、Meshlet 与动画变形（M4b，独立阶段）

### 6.1 模型与体素 LOD / Meshlet

- **模型 LOD**：离线生成保留 UV Seam、Hard Normal、Skin Weight、Morph Target、Material Boundary 与 Alpha Mask 轮廓的 LOD Chain；屏幕空间投影误差选择并带滞回区间；切换阶段支持 Dithered Transition 与 Reactive Mask；光栅 LOD 与 BLAS 几何保持同步策略。
- **体素远景 LOD**：近距离保持完整 Greedy Mesh + 共形单位面 BLAS；远距离环提供保持轮廓与材质分类的简化 LOD 与防裂缝裙边，独立验证不阻塞近景主路径。
- **Meshlet**：离线划分为约 64 Vertices / 126 Triangles（带 Bounding Sphere 与 Normal Cone），首版在 Compute Culling + `drawIndexedIndirectCount` 中消费；`VK_EXT_mesh_shader` 作为独立可选 Vulkan Feature Mode，不可用时 Indexed Indirect 仍是完整正式路径。

### 6.2 glTF 资产规范化

glTF 2.0 为唯一运行时规范格式，导入阶段完成 Accessor/Index/Node/Extension 校验、坐标系与正面绕序规范化、缺失 Tangent 的 MikkTSpace 生成、顶点缓存优化、PBR 材质与 Texture Transform 规范化及 Asset Manifest 内容 Hash。不支持的 Required Extension 返回明确错误，Optional Extension 不静默忽略。

纹理规范：Base Color/Emissive 用 sRGB 解码，数据纹理线性解码；Normal Mip 重归一化，Roughness Mip 能量守恒过滤；GPU 压缩格式（BC/ASTC）在构建平台 Manifest 显式记录。

后续材质扩展（Sheen / Anisotropy / Diffuse Transmission）按依赖独立排期，任何新增扩展必须同时覆盖主光栅、Shadow、Probe Capture 与 Ray Query 材质求值。

### 6.3 Compute Skinning / Morph 与动态 BLAS Update

```text
AnimationEvaluate (TRS Linear/Step/Cubic Spline, stable timeline)
        │
        ▼
MorphTargets ─► Skinning ─► Current Deformed Vertex Buffer (双代资源)
        │                         │
        ├── Previous Buffer ──────┴──► Per-Object Velocity + 2.5D Z Motion
        └────────────────────────────► Dynamic BLAS Update (遵循 DynamicBlasPolicyContract)
```

双代变形缓冲保证同一帧内 GBuffer、运动矢量与 RTGI 读取同一 Current Position；动画切换、Skeleton 重建或 Asset Reload 触发局部历史失效；连续 BLAS Update 达到策略上限（120 次）或拓扑变化时执行完整 Rebuild。体素方块纹理动画只改 Texture Frame，不重建 BLAS；活塞/移动方块/生物先以刚体双 Transform 接入。

## 7. Streaming、预算与调试视图

资产状态机严格遵循 `Unloaded → CPU Ready → Uploading → GPU Resident → AS Ready → Visible`，由错误码和 Submission Token 驱动，Visible 永不引用未 Resident 的资源。

预算监控项：Vertex/Index/Meshlet Buffer、Texture Resident Mip、Bindless 槽位、BLAS/OMM 压缩前后字节、TLAS 与唯一 BLAS 字节、Frame GPU Scene 与 Indirect Buffer 峰值、每帧上传耗时。

调试视图：Instance/Geometry/Material ID、Frustum/Distance/Occlusion/LOD 剔除原因、Meshlet Bounds/Normal Cone、Bindless Slot/Generation、TLAS Custom Index/Mask、Draw/Triangle/Bucket 计数、光栅与 BLAS 叠加校验。

## 8. 验收

- **M4a 完成标准**：体素 Hi-Z 与 Shadow Cascade Culling 零误剔除；高速飞行（V05，384 高度区块）与方块编辑（V06）无句柄/代际错误；1000 个模型实例（M05）由 GPU Scene + `drawIndexedIndirectCount` 提交，CPU Submission 时间与 Draw 数不随实例数线性增长；资产卸载无悬空 Descriptor/Device Address。
- **M4b 完成标准**：模型 LOD 切换无抖动与裂缝；Meshlet 剔除正确；蒙皮/Morph 动画（M06）光栅、速度与动态 BLAS Update 同帧一致。
