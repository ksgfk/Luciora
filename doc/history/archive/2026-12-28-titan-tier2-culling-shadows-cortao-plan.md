# `luciora:titan` · Tier 2 长程实施计划：双阶段 Hi-Z 簇剔除、多尺度虚拟阴影（VSM + PCSS + 远山高度场）与 CORTAO 近场遮蔽

## 目标概述（Goal Description）

在 `luciora:titan` Tier 1（GPU ABI 82：双前端统一表面层、Hillaire 多重散射大气与现代色彩变换）及 MC 26.4.1 / RadRay `1f98ddbc` / LuisaCompute `2daa6601` 底座稳固后，当前 [titan_lighting_shaders.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_lighting_shaders.cpp#L293-L343) 仍存在两处过渡性简化，且主视锥几何提交尚未发挥桌面 GPU 驱动裁剪能力：

1. **可见性提交仍在 CPU 全量拼装**：[titan_world_pipeline.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_world_pipeline.cpp#L714-L746) 每帧在 CPU 侧线性合并可见区段的全部 `TitanClusterInstanceData`，尚未利用 [terrain_packer.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/core/terrain_packer.cpp#L217-L228) 已产出的第 4 段 `ClusterTable`（`16 B/Cluster` 量化 AABB 与朝向桶）做 GPU 簇级裁剪与 Hi-Z 遮挡剔除。
2. **室外直接光仍以 `SkyLight` 标量代替真实阴影**：太阳与月亮方向光仅乘以平滑重映射的 `skyVis`，缺少 360° 跨帧缓存的虚拟阴影图（VSM）、日月 `0.53°` 物理视张角接触硬化半影（PCSS）、亚纹素屏幕空间接触微阴影（Contact Shadows）以及百区块尺度的远山地平线长影。
3. **近场环境光与镜面遮蔽仍为各向同性标量**：漫反射天光仅沿表面法线采样 `Sky-View LUT` 并乘以顶点体素 AO × 贴图 AO，尚未引入无偏屏幕空间光线追踪 AO 与 3D 弯曲法线（Bent Normal），高光暗角仅使用 Lagarde 标量近似，缺少反射锥与可见锥求交的物理镜面防漏光（GTSO）。

本计划将 Tier 2 全量特性拆解为 **`CP-0 → CP-7` 共 8 个严格串行的准入检查点（Checkpoints）**。**任何检查点必须 100% 通过对应的编译、静态检查、纯 C++ 双后端（D3D12 + Vulkan）离屏 GPU 回读断言与零验证层错误门禁后，方可进入下一检查点施工。**

---

## 关键架构决策与需确认事项（User Review Required）

> [!IMPORTANT]
> **核心架构取舍（已结合源码与硬件边界排雷定稿，请审阅确认）**
> 1. **以 CORTAO + Jimenez 多跳反照率解析补偿替代 1D 切片式 Bitmask GTAO/SSIL**：
>    - 采用 MIT 协议的 **CORTAO**（圆形遮挡面元代理 + `24×24×16` `36 KiB` 3D `R32_UINT` 球冠位掩码 LUT，单次查表并行判定 32 条余弦半球射线），根除 1D 屏幕切片在斜视方块表面上的半球畸变（Slice Skew）及在草丛/树叶/栅栏上的深度跳变黑晕。
>    - **近场漫反射反弹策略**：不在 CORTAO 螺旋采样循环内额外读取宽半径 `RGBA` 颜色缓冲（避免破坏 `R32_UINT` 单缓冲 L2 Cache 局部性使耗时翻倍，且避免编写将在 Tier 4 被彻底废弃的屏幕空间 1-Bounce 临时代码）；改在 `Titan.DeferredLighting` 中以 **6 条 FMA 指令的 Jimenez 反照率多跳解析多项式**保留积雪、石英、砂岩、木板凹角的温暖饱和内反射色，而跨方块真实色溢完整交由 **Tier 4（空间哈希 `Surface Cache` + `Radiance Cascades`）** 一步到位实现。
> 2. **100% 原生兼容 D3D12 SM 6.5/6.6 与 Vulkan 1.2（零 SM 6.7 依赖）**：
>    - CORTAO 对 `PackedData` Mip 链与 3D `OccluderLut` 本质均为纯 `NEAREST` 点采样；在 Luisa DSL 中统一采用整数坐标 `ImageVar<uint32_t>::read` 与 `VolumeVar<uint32_t>::read`（底层生成 SM 6.5 `Texture2D/3D<uint>.Load` 与 SPIR-V `OpImageFetch`），无损启用完整 **32-Ray `R32_UINT` LUT**；空间双边预滤波采用 `Shared<uint32_t>` LDS 邻域预取，彻底消除 SM 6.7 `Gather` 依赖。
>    - 配套基于 `VelocityBuffer` 的专属轻量时域累积器（`Titan.CortaoTemporal`），在 Tier 3 TSR 上线前即刻实现 `8～12` 采样的无噪收敛，并在进入非线性 `GTSO` 镜面遮蔽前稳定 `AO + 3D BentNormal`。
> 3. **VSM 静态地形页池与动态刚体页池双层解耦 + 纯 `BufferVar<uint32_t>` 原子调度**：
>    - 经核查 Luisa DSL 仅在 `BufferVar<T>` 与 `Shared<T>` 上提供 `.atomic(...)`（`ImageVar` 无纹理原子），且 `LuisaTextureInput` 原生面向 `Dim2D` / `Dim3D`。因此 VSM 页请求位图、LRU/空闲页分配栈及 2D 高度场列归约全部落在 `BufferVar<uint32_t>::atomic` 上；VSM 物理页池采用单张 **`4096×4096` `D32_FLOAT` 2D 静态物理图集（`1024` 页 × `128²`，`64 MiB`）** + 按需覆盖的 **`2048×2048` `D32_FLOAT` 动态刚体页池（`256` 页 × `128²`）**。生物/玩家走动绝不触发静态地形阴影页失效重绘，且 `95%+` 无刚体覆盖的页面在着色时仅采样单张静态页。
> 4. **零外部子模块改动、零场景/GPU C ABI 破坏**：
>    - `RadRay`、`LuisaCompute`、`bridge.h`（场景 ABI v12）与 `gpu.h`（GPU ABI 82）保持 **0 破坏性改动**；`luciora:vanilla` 与 `luciora:passthrough` 保持 **0 路径变动与 0 性能回退**。

---

## 八级串行检查点路线与准入门禁（Checkpoint Progression & Gate Matrix）

```mermaid
flowchart TD
    CP0["CP-0: RHI 能力位 + VisibleScene 16^3 脏区提取\n+ ClusterTexelOffset + Luisa 原语双端单测"]
    CP1["CP-1: 主视锥 GPU Cluster 视锥/朝向桶/亚像素剔除\n+ Reverse-Z 保守 Min Hi-Z 金字塔构建"]
    CP2["CP-2: Two-Phase Hi-Z 双阶段零漏块遮挡剔除闭环\n(上帧 Hi-Z 首遍 + 当帧 Hi-Z 复检补画)"]
    CP3["CP-3: 360° VSM 虚拟阴影图静态页池与跨帧增量缓存\n+ 动态可替换刚体阴影分页叠加"]
    CP4["CP-4: 日月 0.53° 物理视张角 PCSS 软阴影\n+ 屏幕空间接触微阴影 (含 0A 外部地形保底)"]
    CP5["CP-5: 共享 2D 环绕顶视地形高度 Clipmap\n+ 百区块远景地平线高度锥长影"]
    CP6["CP-6: CORTAO 32-Ray 2D 半球追迹 + 时域累积\n+ 孔径锥微阴影 + 锥求交 GTSO 镜面防漏光"]
    CP7["CP-7: JSON 热重载扩展 + 5 项新 DebugView AOV\n+ 全冲突/回归门禁 + Tideworn 原地基准审计"]

    CP0 -->|"门禁 0 全绿"| CP1
    CP1 -->|"门禁 1 全绿"| CP2
    CP2 -->|"门禁 2 全绿"| CP3
    CP3 -->|"门禁 3 全绿"| CP4
    CP4 -->|"门禁 4 全绿"| CP5
    CP5 -->|"门禁 5 全绿"| CP6
    CP6 -->|"门禁 6 全绿"| CP7
```

| 检查点 | 交付闭环边界 | 阻断式准出门禁（未全部通过严禁进入下一检查点） |
| --- | --- | --- |
| **CP-0** | `DeviceCaps::IndirectDrawCount`、`VisibleScene` 帧间 `16³` 脏区提取与正交平行光收集、`TitanClusterInstanceData::ClusterTexelOffset`、`Volume<uint>::read` / `popcount` / 单 Mip `R32_UINT` 编译器单测 | `gpu.abi`、`gpu.visible_scene`（含移除/同 ID 复用/跨纪元脏区正负例）、`gpu.luisa_rhi`（DXIL + SPIR-V 官方校验器全过）、`gpu.world_depth` 双后端 `0` 验证层告警 |
| **CP-1** | `Titan.ClusterCull` 单阶段 GPU 簇剔除 + `DrawIndexedIndirectCount`（含非 Count 设备回退）+ `Titan.HiZBuild` 奇偶尺寸保守 `min` Hi-Z 金字塔 | `gpu.world_depth` 新增双后端离屏测试：视锥外/背向桶簇被精确剔除且存活画面与未剔除参考图 **逐像素 100% 一致**；奇数分辨率（`127×71`）Hi-Z 各级 Mip 严格不大于子纹素最小值 |
| **CP-2** | 跨帧 `PrevHiZ` + Phase 1 主体绘制 + Phase 2 当帧 Hi-Z 复检补画完整接入 `TitanWorldPipeline` | `gpu.world_depth` 双帧遮挡揭露（Disocclusion）回读断言：第 0 帧被挡簇在第 1 帧遮挡物移开后 **0 漏像素（与无 Hi-Z 真值 100% 一致）**；`scene_gate.py --terrain-regression` D3D12/Vulkan 全过 |
| **CP-3** | 4 级 Clipmap VSM 页表、按需页请求、静态地形页池跨帧缓存与 `16³` 脏区精确失效、360° 地形单遍图集光栅 + 动态刚体阴影页池 | `gpu.world_depth` 多帧 VSM 缓存回读测试：① 相机背后 360° 高塔在前方地面投出精确阴影；② 静止帧静态脏页重绘数 `== 0`；③ 单区段更新仅重绘受影响页；④ 刚体移动投影且静态页重绘数 `== 0` |
| **CP-4** | 日月 `0.53°` Blocker Search 自适应半影 PCSS + 几何面法线自适应偏移 + 屏幕空间短距 `Contact Shadows` 接入 `DeferredLighting` | `gpu.world_depth` 半影接触硬化断言（贴地锐利、高处柔和、斜坡零摩尔纹自阴影）；`scene_gate.py` 原版 L3 与 Sodium `0A` 双源 × 双后端 `0` 验证层错误 |
| **CP-5** | 双级环绕（Toroidal）2D 顶视高度 Clipmap（`2×512²`）增量维护 + 远景高度锥日出日落长影接入 `DeferredLighting` | `gpu.world_depth` 远景山体（超出近距 VSM 覆盖半径、`300 m` 外）低仰角长影投射断言 + 环绕滚动与方块拆除高度列即时回落断言 |
| **CP-6** | 启动期 `36 KiB` 32-Ray 3D LUT 生成、CORTAO 四阶段（Prepass Mip → Main → LDS Filter → Velocity Temporal）+ Jimenez 多跳反照率 AO + 孔径锥微阴影 + 锥求交 GTSO | `gpu.world_depth` 90° 墙角单调遮蔽与 45° `BentNormal` 方向断言、1 像素薄遮挡物背景**零黑晕**断言、斜视平面旋转视角均值稳定断言、跨帧时域重置/收敛无残影断言 |
| **CP-7** | `luciora-pipelines.json` 新增阴影/AO 热配置键、5 项新 `debugView` AOV（共 18 项）、全量门禁回归与 Tideworn 原地基准采样 | `gradlew check nativeTestDebug nativeTestRelease rhiBuildRelease verifyNativePackage`、`.clang-tidy`、15 项冲突回退与 18 项 AOV 热切换全绿；Tideworn 原地存档测速确认 `luciora:vanilla` 零退化并产出 Tier 2 分 Pass 账本 |

---

## 模块级文件变更设计（Proposed Changes）

以下按依赖自底向上分组列出全部新增与修改文件。所有 C++ 单元严格遵循 [AGENTS.md](file:///c:/Users/xiaoxs/Desktop/Luciora/AGENTS.md)：`.h`/`.cpp` 同名 1:1 配对、无二段式 `Init`、禁止非授权 `using namespace`，所有 `native/src/shader/*_shaders.h` 边界头及整个 `luciora_rhi` 目标保持**零 `<luisa/...>` 依赖**。

---

### 组件 1：RHI 能力位、360° 增量脏区提取与簇元数据接线（`CP-0`）

#### [MODIFY] [device_info.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/abi/device_info.h)
#### [MODIFY] [device_info.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/abi/device_info.cpp)
在 `DeviceCaps` 中补充缓存 RadRay 已实现的 `radray::gpu::capabilities::IndirectDrawCount` 布尔能力位：
```cpp
struct DeviceCaps {
    // ... 既有字段保持不变 ...
    bool IndirectDraw{false};
    bool IndirectDrawCount{false};
    bool IndirectFirstInstance{false};
    // ...
};
```
在 `QueryDeviceCaps` 中通过 `device.QueryCapability<radray::gpu::capabilities::IndirectDrawCount>()` 填充 `caps.IndirectDrawCount`（D3D12 原生 `ExecuteIndirect` 为 `true`；Vulkan 1.2 开启 `drawIndirectCount` 为 `true`）。

#### [MODIFY] [visible_scene.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/core/visible_scene.h)
#### [MODIFY] [visible_scene.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/core/visible_scene.cpp)
1. **零 ABI 改动提取每帧 `16×16×16` 脏区世界包围盒与跨纪元全量重置信号**：
   - 新增纯数据结构 `DirtySectionBox { int32_t Origin[3]; uint32_t Flags; };`（`16B`，世界方块坐标 `[Origin, Origin + 16]`）。
   - 在 `VisibleScene::Apply(...)` 通过全部输入合法性校验后（[visible_scene.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/core/visible_scene.cpp#L182) 提交变更前）：
     - 记录 `_epochChanged = (epoch != _epoch)` 并清空当帧 `_dirtySections`；
     - 若 `!_epochChanged`：对 `removed` 中每个有效旧 `id` 记录旧 `_sections[id].Desc.origin`；对 `updates` 中每个 `section`，若旧槽位曾存活（`id < _sections.size() && _sections[id].Desc.layer_count != 0`）且原点或几何变化，同时推入**旧 `origin`** 与**新 `section.origin`**（完美覆盖 `TerrainResidency` 同帧释放并复用同一 `section_id` 的情形）。
   - 暴露只读访问器 `bool EpochChanged() const noexcept;` 与 `std::span<const DirtySectionBox> DirtySections() const noexcept;`。
2. **新增面向平行光/顶视正交投影的常驻区段收集接口 `CollectResidentBox`**：
   - 现有 `VisibleScene::CollectResident` 内部调用的 `VisibleScene::Mask(section, view)` 是**透视点相机**的 6 向背面桶剔除（基于点相机与区段盒的相对方位），不能用于平行光正交阴影视锥。
   - 新增 `void CollectResidentOrtho(const Frustum& lightFrustum, uint32_t bucketMask, luciora_terrain_layer layer, std::pmr::vector<VisibleLayer>& output) const;`：遍历 `_sections` 全量 360° 常驻表，仅用正交视锥（或世界 AABB）做保守相交过滤并写入传入的方向桶掩码（如 `0x7Fu` 全 7 桶，精细朝向剔除留给 GPU `ClusterCull`），零点相机误剔除。

#### [MODIFY] [titan_pipeline_shaders.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_pipeline_shaders.h)
#### [MODIFY] [world_renderer.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/world_renderer.h)
#### [MODIFY] [world_renderer.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/world_renderer.cpp)
1. 利用 `TitanClusterInstanceData` 现有的 24 字节 `Pad[6]` 空余槽位，将 `Pad[0]` 正式命名为 `ClusterTexelOffset`（保持 `sizeof(TitanClusterInstanceData) == 64` 字节对齐不变）：
```cpp
struct alignas(16) TitanClusterInstanceData {
    int32_t Origin[3];
    uint32_t ClusterIdPlusOne;
    uint32_t HotTexelOffset;
    uint32_t ColdTexelOffset;
    uint32_t DictTexelOffset;
    uint32_t PageSlot;
    float Visibility;
    uint32_t Flags;               // bits 0..15: quadCount, bit 16: cutout, bit 17: extendedColor, bits 24..29: bucket
    uint32_t ClusterTexelOffset;  // Bindless 页内第 4 段 ClusterTable 当前簇条目的 uint4 偏移
    uint32_t Pad[5];
};
static_assert(sizeof(TitanClusterInstanceData) == 64);
```
2. 在 `ManagedTerrain::PackLayers` 生成每个簇实例时，直接由 `luciora_terrain_layer_desc` 计算并填入：
   $$\text{clusterTableBaseTexel} = \frac{\text{byte\_offset} + \text{byte\_size}}{16} - \sum_{b=0}^{6}\left\lceil\frac{\text{quad\_count}_b}{64}\right\rceil,\quad \text{ClusterTexelOffset} = \text{clusterTableBaseTexel} + \text{clusterIdxInLayer}$$
3. 在 `WorldRenderer` 暴露只读场景增量与 360° 簇收集辅助接口：`const VisibleScene* RawScene() const noexcept;`（供 `TitanVsm` 与 `TitanHeightmap` 读取 `EpochChanged()`、`DirtySections()` 并收集主视锥外的 360° 常驻 `SOLID`/`CUTOUT` 簇描述符）。

---

### 组件 2：主视锥 Two-Phase Hi-Z 深度金字塔与 GPU Cluster 剔除（`CP-1`、`CP-2`）

```mermaid
flowchart LR
    CAND["CPU 上传可见区段候选簇\nCandidateClusters (N 簇)"]
    P1CULL["Titan.ClusterCullPhase1 (Compute)\n读取 Bindless ClusterTable 16B AABB+Bucket\n视锥 + 6轴精确背面 + 亚像素 + PrevHiZ 测试"]
    P1VIS["Titan.VisBufferPhase1 (Raster)\nDrawIndexedIndirectCount 绘制首遍存活簇\n写 VisBuffer + MainDepth"]
    HIZ1["Titan.HiZBuildEarly (Compute)\nMainDepth -> 保守 Min Hi-Z Mip 0..L"]
    P2CULL["Titan.ClusterCullPhase2 (Compute)\n仅对首遍被 PrevHiZ 拦下的候选簇\n用当帧新 HiZ 复检 -> 补画列表"]
    P2VIS["Titan.VisBufferPhase2 (Raster)\nLoadAction::Load 零延迟补画新揭露簇"]
    HIZ2["Titan.HiZBuildFinal (Compute)\n刷新完整当帧 HiZ 供阴影/CORTAO 消费\n并持久化为下帧 PrevHiZ"]

    CAND --> P1CULL
    P1CULL -->|"首遍可见"| P1VIS --> HIZ1 --> P2CULL
    P1CULL -->|"PrevHiZ 暂剔队列"| P2CULL
    P2CULL -->|"揭露补画"| P2VIS --> HIZ2
```

#### [NEW] [titan_cull_shaders.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_cull_shaders.h)
#### [NEW] [titan_cull_shaders.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_cull_shaders.cpp)
#### [NEW] [titan_cull.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_cull.h)
#### [NEW] [titan_cull.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_cull.cpp)

1. **Cluster 几何解包与三重解析剔除（`Titan.ClusterCullPhase1`）**：
   - 每个线程处理 1 个候选簇，从 `BindlessArray.buffer(cluster.PageSlot)` 在 `cluster.ClusterTexelOffset * 16` 处单次读取 `16B` `ClusterTable` 条目，反量化局部包围盒 `minLocal = minQ * (1.0f / 2048.0f) - 8.0f`、`maxLocal = maxQ * (1.0f / 2048.0f) - 8.0f`，加上相对相机双精度差 `(cluster.Origin - CameraBlock) - CameraFraction` 得到精确相机空间 AABB `[bMin, bMax]`。
   - **6 向轴对齐桶精确背面剔除**：`bucket = (packedMeta >> 26u) & 0x3Fu`。当 `bucket < 6u`（对应 MC `-Y, +Y, -Z, +Z, -X, +X` 六个单朝向平面桶，法线锥张角严格为 `0°`）时，若整个相机空间盒位于面向背侧半空间（例如 `+X` 桶满足 `bMax.x <= 0.0f`，`-X` 桶满足 `bMin.x >= 0.0f`），100% 确定背向相机，直接剔除；`bucket == 6u`（十字草、斜梯等混合桶）保持双面保守保留。
   - **6 平面视锥与亚像素微簇剔除**：测试相机空间 AABB 与主视锥 6 平面；投影包围盒屏幕像素跨度 `< 0.5 px` 且非近裁面相交的远景退化微簇保守剔除。
   - **Phase 1 上帧 `PrevHiZ` 重投影测试**：当 `HasPrevHiZ != 0` 时，将簇世界空间 8 角点加上 `PrevCameraDelta` 变换至上一帧裁剪空间（若任一角点落入近裁面后或出屏则视为“首遍可见”不延迟）；根据屏幕包围盒最大边长选择覆盖不超过 `2×2` 纹素的 `PrevHiZ` Mip 层级，读取 4 个纹素取 Reverse-Z **最远值** $z_{\text{hiz}} = \min(z_{00}, z_{10}, z_{01}, z_{11})$。若簇最近深度 $z_{\text{cluster,max}} < z_{\text{hiz}}$，说明上一帧被完全遮挡——**绝不丢弃**，而是通过 `BufferVar<uint32_t>::atomic` 推入 `Phase2Queue`（待当帧新 Hi-Z 复检）；否则写入 `Phase1Clusters` 与 `Phase1IndirectArgs`（`SOLID` 与 `CUTOUT` 分段计数）。
2. **奇偶尺寸安全的 Reverse-Z 保守 `Min` Hi-Z 金字塔（`Titan.HiZBuild`）**：
   - Mip 0 直接从 `MainDepth` 降采样为 `ceil(W/2) × ceil(H/2)` `R32_FLOAT`（或全尺寸 Mip 0 拷贝），后续逐级按单 Mip 视图（`LuisaImage2DTag<float>` 读 `m-1`，`LuisaRWImage2DTag<float>` 写 `m`，显式设置 `MipLevelCount = 1u`）构建至 `1×1`。
   - **关键奇数边防漏块规则**：当上一级宽度或高度为奇数时，边界纹素额外纳入第 3 列 / 第 3 行（`2×3`、`3×2` 或 `3×3` `min` 归约），严格保证父纹素值 $\le$ 其覆盖的所有子纹素深度，彻底封死奇数窗口尺寸下的遮挡误剔除。
3. **Phase 2 当帧复检与 `IndirectDrawCount` 双路径录制**：
   - `Titan.ClusterCullPhase2` 对 `Phase2Queue` 中的暂剔簇采样当帧 `EarlyHiZ`：一旦 $z_{\text{cluster,max}} \ge z_{\text{hiz}}$（刚转过墙角或遮挡方块被挖开），立即写入 `Phase2Clusters` 与 `Phase2IndirectArgs`，以 `LoadAction::Load` 补画进同一 `VisBuffer + MainDepth`，随后刷新最终 `HiZ` 并通过 `ImportPersistentOwned` + `MarkOutput` 留存为下一帧 `PrevHiZ`。
   - 若设备 `caps.IndirectDrawCount == true`，使用 `RDGRasterPassBuilder::ReadIndexedIndirectCount` + `enc.DrawIndexedIndirectCount(...)`；若极端 Vulkan 设备未开启 `drawIndirectCount`，预清零间接参数缓冲的 `InstanceCount = 0` 并回退 `enc.DrawIndexedIndirect(..., maxClusters)`，行为 100% 等价。

---

### 组件 3：360° 虚拟阴影图（VSM）静态页缓存、刚体动态页与 PCSS / 接触微阴影（`CP-3`、`CP-4`）

```mermaid
flowchart TD
    subgraph VSM_CTRL["VSM 页表与静态缓存调度 (全 Buffer<uint32_t> 原子，零 CPU 回读)"]
        INV["Titan.VsmInvalidate\n消费 VisibleScene 16^3 脏区 + 日月角度步进\n仅将受影响虚拟页标为 Dirty"]
        MARK["Titan.VsmMarkPages\n反投影 MainDepth 可见表面像素\n原子置位 4 级 Clipmap 所需虚拟页位图"]
        ALLOC["Titan.VsmAllocatePages\n命中干净缓存页 -> 0 开销直接复用\n新增/脏页 -> 分配空闲或 LRU 物理槽\n产出 ClearIndirectArgs + DirtyPageList"]
        INV --> MARK --> ALLOC
    end

    subgraph VSM_RAST["双层物理阴影图集光栅 (零逐页 CPU SetViewport 循环)"]
        CLR["Titan.VsmClearDirty (Depth-Only)\nDrawIndexedIndirect 仅清空 K 个脏物理页为 0.0f\nLoadAction::Load 保留全部干净静态缓存页"]
        CULL360["Titan.VsmCull360 (Compute)\n遍历 L3 360° 常驻 SOLID/CUTOUT 簇\n与本帧 K 个脏页求交 -> VsmIndirectArgs"]
        RAST_S["Titan.VsmRasterStatic (4096x4096 D32_FLOAT)\n单次 DrawIndexedIndirectCount 光栅化至物理页\nPS 越界 tileUv 严格 raster_discard 防串页"]
        RAST_D["Titan.VsmRasterDynamic (2048x2048 D32_FLOAT)\n仅对与可替换刚体 AABB 相交的活跃页\n光栅化刚体不透明/镂空深度 (不污染静态页)"]
        CLR --> CULL360 --> RAST_S
    end

    ALLOC --> CLR
    ALLOC --> RAST_D
```

#### [NEW] [titan_shadow_shaders.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_shadow_shaders.h)
#### [NEW] [titan_shadow_shaders.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_shadow_shaders.cpp)
#### [NEW] [titan_vsm.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_vsm.h)
#### [NEW] [titan_vsm.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_vsm.cpp)

1. **4 级环绕对齐 Clipmap 虚拟页表与持久静态池规格**：
   - **虚拟级联（4 Cascades）**：围绕主相机按 2 倍半径递增布置 4 级平行光正交 Clipmap（默认覆盖半径 `R0 = 16 m`、`R1 = 48 m`、`R2 = 128 m`、`R3 = 288 m`），每级划分为 `16 × 16 = 256` 个虚拟页（共 `1,024` 个虚拟页，单页 `128 × 128` 纹素，近景 `R0` 等效分辨率达 `2048²` ≈ **`1.56 cm/纹素`**，足以清晰解析铁轨、火把杆与草叶投影，4 级总等效跨度达 `16k` 级别）。
   - **世界网格页对齐（Toroidal Page Snapping）**：每级光空间正交中心严格量化对齐到**整虚拟页世界跨度**的整数倍。玩家平滑移动时，已缓存虚拟页的光空间投影矩阵纹素网格**纹丝不动（0 亚纹素游走闪烁、0 整表失效）**，仅在跨过单页边界时环绕淘汰最外圈 1 行/列旧页！
   - **天体方向量化稳态门控**：白天追踪太阳、夜晚平滑交接追踪月亮；将光方向量化为微小立体角步长（如 `~0.15°` 步进阈值）更新静态缓存，保证时间静止或慢速推进时静态区块 **100% 跨帧零重绘**，跨步进时分批或整表平滑刷新。
   - **持久 GPU 资源（`TitanVsm` 持有，`OnDeactivate()` 释放）**：
     - `_staticAtlas`：`4096 × 4096` `D32_FLOAT`（`32 × 32 = 1024` 物理页，`64 MiB`，运行时校验 `caps.MaxTexture2DDimension`，若设备上限为 `4096` 原生满配）；
     - `_pageTable`：持久 `GpuBuffer`（`1024 × uint32_t`，记录虚拟页状态、绑定的静态物理页槽 `0..1023` 与动态刚体页槽 `0..255 / 0xFFF`）；
     - `_physMeta`：持久 `GpuBuffer`（`1024 × 16B`，记录物理页反向归属、世界高度范围与最后访问帧号供 LRU 回收）。
2. **单遍无回读物理页清空与 360° 簇光栅（防跨页污染硬契约）**：
   - **按需清空**：`Titan.VsmClearDirty` 使用 `LoadAction::Load` 绑定 `_staticAtlas`，由 GPU 写入的 `ClearIndirectArgs`（`6` 索引 × `K` 个脏页实例）绘制深度为 `0.0f`、`CompareFunction::Always` 的精确页矩形——当 `K == 0`（静止帧）时 GPU 零像素操作。
   - **360° 地形单遍图集光栅**：CPU 通过 `CollectResidentOrtho` 收集全部 360° 常驻 `SOLID` 与 `CUTOUT` 簇；GPU `Titan.VsmCull360` 将每个簇的世界包围盒投向各 Cascade 光空间，仅对命中当帧脏页列表的 `(Cluster, DirtyPage)` 组合发射间接绘制项。VS 将顶点从虚拟页局部坐标 `[0, 1]²` 重映射至该物理页在 `4096×4096` 图集中的裁剪坐标，并将未夹紧的 `tileLocalUv` 传给 PS；**PS 首行强制执行 `if (any(tileLocalUv < 0.0f) | any(tileLocalUv >= 1.0f)) raster_discard();`**（`CUTOUT` 叠加 `BlockAtlas.a < 0.5f` 丢弃），从根源上杜绝跨页三角形越界污染相邻干净缓存页。
3. **动态可替换刚体阴影分页叠加（`Titan.VsmRasterDynamic`）**：
   - 复用 [titan_rigid_gbuffer.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_rigid_gbuffer.cpp#L74-L96) 的正交能力准入（放宽主画布颜色/深度绑定限制，保留 `Domain == LUCIORA_WORLD_LIT`、`SemanticKind::Rigid`、`LUCIORA_CAP_SHADER_REPLACEABLE | LUCIORA_CAP_VERTEX_POSITION_KNOWN`、`AlphaMode < 2`、`luciora_rigid_instance_desc` 192B 步长与 `ImmediateDraw::FindTextureRoute` 贴图路由）。
   - 对本帧被 `MainDepth` 请求且与可替换刚体世界包围盒相交的虚拟页，分配当帧瞬态 `2048 × 2048` `D32_FLOAT` `DynamicPagePool` 槽位（最多 256 页），光栅化刚体不透明与 `AlphaCutoff` 镂空深度，绝不触碰 `_staticAtlas` 静态页缓存。
4. **日月 `0.53°` 物理 PCSS 软阴影与屏幕空间 `Contact Shadows`（`CP-4`）**：
   - **法线偏移**：使用 `GBufferB.z` 精确 **16-bit 几何面法线**（而非凹凸法线贴图法线）沿面法线与光线方向施加纹素自适应偏移，彻底消除法线贴图伪自阴影与陡坡摩尔纹。
   - **跨页无缝 PCSS**：按相机距离选定最精细可用 Cascade（级联交界 `15%` 宽度线性混合）；首步以 **8-Tap Vogel 螺旋 + Interleaved Gradient Noise (IGN)** 在虚拟光空间做 Blocker Search（虚拟 UV 越过单页边界时自动重查 `VsmPageTable` 邻页静态+动态最大深度 `max(dStatic, dDynamic)`，实现**零页缝硬边**）；命中遮挡物后按日月物理视张角 $\tan(0.53^\circ) \approx 0.00925$ 计算物理半影半径：
     $$r_{\text{penumbra}} = \text{clamp}\!\left((z_{\text{blocker}} - z_{\text{receiver}}) \cdot \Delta Z_{\text{cascade}} \cdot \tan(0.53^\circ),\; r_{\min},\; r_{\max}\right)$$
     再执行 **12-Tap Vogel PCF** 输出平滑接触硬化软阴影（树根贴地锐利如刀，高空树冠投地柔和扩散）。
   - **屏幕空间接触微阴影（`Titan.ContactShadows`）**：在 `MainDepth` / `HiZ` 上沿光线方向步进 `20` 步（覆盖 `0.04 m ～ 0.55 m`），采用与步长成正比的有限表面厚度判定，补齐草根、圆石棱边、火把底座亚纹素微遮蔽，并在外部渲染器 `0A` 模式（无 `CAP_RESIDENT_360_SCENE`）下提供可靠的近距接触阴影兜底。

---

### 组件 4：共享 2D 顶视地形高度 Clipmap 与百区块远山地平线长影（`CP-5`）

#### [NEW] [titan_heightmap.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_heightmap.h)
#### [NEW] [titan_heightmap.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_heightmap.cpp)

1. **一次构建、跨 Tier 复用的双级环绕高度场资产**：
   - 持久维护 2 级环绕（Toroidal）顶视网格（每级 `512 × 512` 单元）：
     - **Level 0（近中场）**：`1.0 m / 格`（覆盖相机周围 `512 m × 512 m`，精确对齐 `1×1` 方块列）；
     - **Level 1（远景场）**：`2.0 m / 格`（覆盖 `1024 m × 1024 m` = **完整 32 视距直径**）。
   - 底层存储采用持久 `GpuBuffer`（`2 × 512 × 512 × uint32_t`，高位存不透明地形最高海拔 `maxSolidY`，低位存含树叶树冠最高海拔 `maxCanopyY`，支持 `BufferVar<uint32_t>::atomic(idx).fetch_max(...)`），每当有列更新时由轻量转换 Pass 同步写入持久 `RG16_FLOAT` 2D 纹理（`1024 × 512` 双级并排），不仅供本阶段远山长影采样，也为 **Tier 5 沉玉谷 2.5D 浅水山涧云海流体模拟** 与 **Tier 6 雨雪室内外顶视遮挡** 直接就位。
2. **零全表重扫的增量更新**：
   - 每帧仅对两类格子清零并重扫覆盖该 `(x, z)` 列的 360° 常驻区段 `ClusterTable` 包围盒顶面：① 相机移动引发环绕窗口新滑入的边缘条带；② `VisibleScene::DirtySections()` 报告发生方块增删重编的 `16×16` 水平区块列。稳态静止帧 **0 更新 Pass 开销**。
3. **远景地平线高度锥步进（Horizon Shadow Raymarch）**：
   - 在 `Titan.DeferredLighting`（或合并阴影评估）中，从 VSM 最外层覆盖半径起点开始，沿日月水平方位向量 `(L.x, L.z)` 在 `HeightClipmap` 上做 `16` 步指数步长采样（直达 `512+ m`），比较地形列高度仰角与日月真实视张角 `[-0.265°, +0.265°]` 区间，平滑积分出日出日落时数公里外高山横跨整个河谷的宏大软边长影（单帧耗时 `< 0.08 ms`）。

---

### 组件 5：CORTAO 2D 半球追迹、时域降噪、孔径锥微阴影与 GTSO 镜面防漏光（`CP-6`）

```mermaid
flowchart LR
    LUT["启动期一次性 Compute\n24x24x16 R32_UINT (36 KiB)\n32-Ray 余弦球冠位掩码 3D LUT"]
    PRE["Titan.CortaoPrepass\n线性深度(22b) + 几何夹紧视空间法线(10b)\n随机单纹素抽选生成 R32_UINT Mip 0..5"]
    MAIN["Titan.CortaoMain (8/12/16 螺旋采样)\n圆形面元斜率补偿 + 正背面偏移\nVolume<uint>::read 查 32-Ray 位掩码\npopcount -> AO & 真 3D BentNormal"]
    FILT["Titan.CortaoFilter (Compute LDS)\nShared<uint32_t> 邻域预取\n斜率补偿深度 + 法线双边稀疏预滤波"]
    TEMP["Titan.CortaoTemporal\nVelocityBuffer 历史重投影\n深度/法线双边拒绝 + 邻域裁剪 -> 稳定 AO + BentNormal"]

    LUT --> MAIN
    PRE --> MAIN --> FILT --> TEMP
```

#### [NEW] [titan_ao_shaders.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_ao_shaders.h)
#### [NEW] [titan_ao_shaders.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_ao_shaders.cpp)
#### [NEW] [titan_ao.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_ao.h)
#### [NEW] [titan_ao.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_ao.cpp)

1. **启动期程序化 `24×24×16` `R32_UINT` 32-Ray 遮挡查找表（零二进制文件入库）**：
   - 在 `TitanAo::EnsurePersistentResources` 首帧用 1 次 `24×24×16` Compute Dispatch 生成 32 条黄金角 Fibonacci 余弦分布半球射线（$r_i = \sqrt{(i + 0.5)/32},\; z_i = \sqrt{1 - r_i^2}$）与球面映射方向 × 面元角半径球冠的精确相交位掩码（含最近纹素保底置位，与 Daniel Isheden MIT 算法严格数学等价），常驻 `36 KiB` `Volume3D<uint32_t>`。
2. **CORTAO 四阶段 SM 6.5 / Vulkan 1.2 原生流水线**：
   - **`Titan.CortaoPrepass` + 逐级 Mip 抽选**：
     - 读取 `MainDepth` 与 `GBufferB`。为防止高对比 LabPBR 法线贴图在平整方块表面造成伪自遮挡，将像素着色法线向 `GBufferB.z` 几何面法线半球夹紧后变换至视空间，抖动量化为 10-bit 球面映射编码，与线性视空间深度的高 22 位合并写入 `PackedData`（`R32_UINT`，共 6 级 Mip）的 Mip 0。
     - Mip `1..5` 采用单 Mip `Image2D<uint32_t>` → `RWImage2D<uint32_t>` 绑定，以帧随机种子驱动的 `2×2` **随机单纹素抽选**（绝不做跨深度跳变的均值混合，杜绝草叶与背景间产生半空假遮挡点）。
   - **`Titan.CortaoMain`（支持 `8 / 12 / 16` 编译期展开档位，默认 `12`）**：
     - 对非天空像素构建随机旋转切线基与屏幕投影螺旋采样矩阵（最大世界半径默认 `2.5 m`，最大屏幕高度比 `0.2`）。
     - 循环展开采样 `S` 个圆形遮挡面元：整数坐标 `.read` 读取对应 Mip 层 `PackedData`（越界返回 `0u`），计算视角斜率补偿 `rsqrt(max(dot(sampleN, V), 0.25))`；正面面元（`dot(sampleN, dir) < 0.5`）沿 `sampleN` 内推 1 个面元半径消除平面自遮挡，背面面元保留原位防薄墙漏光；变换至切线半球后通过 `VolumeVar<uint32_t>::read` 查出 32 位 `occluderRayBits` 并执行 `rayBits |= occluderRayBits`。
     - 用 `1.0f - float(popcount(rayBits)) * (1.0f / 32.0f)` 得出无偏余弦积分 `AO`；累加所有 `(rayBits & (1u << k)) == 0` 的未遮挡射线并变换回**世界空间**归一化，得出真 3D `BentNormal`。
   - **`Titan.CortaoFilter`（基于 `Shared<uint32_t>` LDS 的稀疏双边预滤波）**：
     - `16×16` 线程组协同将含边界光环的 `PackedData` Mip 0 与 `MainPass` 输出预加载入片上 `Shared<uint32_t>`，执行平面斜率补偿深度权重 + 法线差异权重的对称稀疏双边滤波（完全替代 SM 6.7 `Gather` 且纹理带宽更低）。
   - **`Titan.CortaoTemporal`（`VelocityBuffer` 轻量时域累积）**：
     - 双缓冲持久持有 `RGBA8_UNORM` 历史纹理（`RG`: 八面体编码世界空间 `BentNormal`，`B`: `AO`，`A`: 累积帧计数权重）与上一帧线性深度备份。
     - 通过 `VelocityBuffer` 重投影历史 UV，校验线性深度相对误差（`< 5%`）与几何面法线夹角；通过校验则按指数滑动平均（最高等效累积 `8～12` 帧 = **等效 `96～144` 采样光线追踪真值收敛度**）融合，遮挡揭露处平滑回退至当帧 `3×3` 邻域夹紧值；进新世界或 `!has_temporal_history` 时首帧立即重置。

---

### 组件 6：`Titan.DeferredLighting` 物理光照收口、热配置与 18 项 AOV 集成（`CP-4`～`CP-7`）

#### [MODIFY] [titan_lighting_shaders.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_lighting_shaders.h)
#### [MODIFY] [titan_lighting_shaders.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_lighting_shaders.cpp)
1. **直接光真阴影替换临时 `skyVis`**：
   - 将 [titan_lighting_shaders.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_lighting_shaders.cpp#L305-L321) 中太阳/月亮直接光乘子从 `skyVis` 替换为：
     $$V_{\text{direct}} = \min\!\big(V_{\text{vsm\_pcss}},\; V_{\text{contact}},\; V_{\text{horizon}}\big) \cdot V_{\text{aperture\_micro}}(\mathbf{N}_{\text{tex}}, \text{AO}_{\text{micro}}, \mathbf{L})$$
   - 其中 $V_{\text{aperture\_micro}}$ 为 **Jimenez 法线贴图孔径锥微阴影（蓝图 `4.2`）**：将 `GBufferA.w`（体素 + `_n.z` 贴图微观 AO）映射为余弦孔径角 $\theta_{\text{ao}} = \arccos(\sqrt{1 - \text{AO}_{\text{micro}}})$，对掠射向凹凸砖缝背风侧的直射光施加解析微遮蔽。
   - 当运行在非 L3 的 `0A` 外部地形（`CAP_RESIDENT_360_SCENE` 未置位，此时主视锥内外部地形无法向 VSM 提供 360° 几何）时，室外直接光平滑结合 `skyVis` 洞穴天光衰减门控 + 屏幕空间 `Contact Shadows`，确保矿洞内部在非 L3 模式下绝不漏入阳光。
2. **方向性天光、Jimenez 反照率多跳 AO 与锥求交 GTSO（蓝图 `4.1`～`4.3`）**：
   - **方向性环境漫反射**：用 CORTAO 输出的 3D 世界空间 **`BentNormal`** 替代原表面法线 `N` 采样 `Sky-View LUT`，使墙根只接收未被挡住那一侧天空的冷暖天光；结合 CORTAO 宏遮蔽与 `GBufferA.w` 微遮蔽得到合成可见度 $v$，经 **Jimenez 多跳反照率三次多项式**：
     $$\mathbf{a} = 2.0404\boldsymbol{\rho} - 0.3324,\quad \mathbf{b} = -4.7951\boldsymbol{\rho} + 0.6417,\quad \mathbf{c} = 2.7552\boldsymbol{\rho} + 0.6903$$
     $$\mathbf{AO}_{\text{mb}}(v, \boldsymbol{\rho}) = \max\!\big(\mathbf{v},\; ((v\mathbf{a} + \mathbf{b})v + \mathbf{c})v\big)$$
     调制漫反射环境光（仅 6 条 FMA 指令，彻底告别白雪/石英/木屋暗角发灰发脏）。
   - **物理锥求交镜面防漏光（GTSO，蓝图 `4.3`）**：将视线沿 `N` 的反射方向 $\mathbf{R} = \text{reflect}(-\mathbf{V}, \mathbf{N})$ 构建 GGX 粗糙度孔径锥 $\alpha_r$，与以 **`BentNormal`** 为轴、以 $\alpha_v = \arccos(1 - \text{AO}_{\text{cortao}})$ 为半角的可见光锥做球冠立体角解析求交，精确压制墙角与洞穴入口背对开口方向的镜面反射漏光。

#### [MODIFY] [titan_world_pipeline.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_world_pipeline.h)
#### [MODIFY] [titan_world_pipeline.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_world_pipeline.cpp)
#### [MODIFY] [titan_post_process.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_post_process.h)
#### [MODIFY] [titan_post_process.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/world/titan_post_process.cpp)
#### [MODIFY] [titan_post_shaders.h](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_post_shaders.h)
#### [MODIFY] [titan_post_shaders.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/src/shader/titan_post_shaders.cpp)
1. 在 `TitanWorldPipeline` 中组合持有 `TitanCull _cull`、`TitanVsm _vsm`、`TitanHeightmap _heightmap`、`TitanAo _ao`，在 `OnDeactivate()` 中统一调用 `.Reset()` 释放全部跨帧持久纹理与缓冲。
2. 扩展 `TitanWorldPipeline::Configure` 支持 `/luciora pipeline config` 秒级热重载新键（未知键与越界值严格校验拒绝）：
   - `"shadows"`（bool，默认 `true`）、`"vsmCascades"`（int `2..4`，默认 `4`）、`"pcss"`（bool，默认 `true`）、`"contactShadows"`（bool，默认 `true`）、`"horizonShadows"`（bool，默认 `true`）；
   - `"ao"`（`"cortao"` | `"off"`，默认 `"cortao"`）、`"aoQuality"`（`"low"`=`8` | `"medium"`=`12` | `"high"`=`16`，默认 `"medium"`）、`"aoRadius"`（float `[0.5, 8.0]`，默认 `2.5`）。
3. 扩展 `DebugView` 枚举新增 5 项 Tier 2 专属真世界诊断视图（总数 `13 → 18` 项）：
   - `13` `"direct_shadow"`：合成直接光阴影灰度图（VSM PCSS + Contact + Horizon）；
   - `14` `"vsm_pages"`：4 级 Cascade 伪彩边界 + **物理页缓存命中绿 / 当帧重绘红 / 刚体动态叠加蓝** 实时热力叠显；
   - `15` `"height_clipmap"`：屏幕角落 + 世界投影叠显双级环绕 2D 顶视高度场；
   - `16` `"cortao"`：时域稳定后的纯净 CORTAO 遮蔽灰度图；
   - `17` `"bent_normal"`：世界空间真 3D `BentNormal` 法线球面色彩图。
4. 所有新增 RDG Pass 命名严格 `< 40` 字节（如 `"Titan.CullP1"`, `"Titan.HiZ"`, `"Titan.VsmMark"`, `"Titan.VsmStatic"`, `"Titan.CortaoMain"` 等），使总唯一 Pass 数远低于 `LUCIORA_GPU_PASS_CAPACITY = 96`，零插桩自动接入 RDG GPU 分阶段耗时遥测。

#### [MODIFY] [rhi.cmake](file:///c:/Users/xiaoxs/Desktop/Luciora/native/cmake/rhi.cmake)
#### [MODIFY] [AGENTS.md](file:///c:/Users/xiaoxs/Desktop/Luciora/AGENTS.md)
#### [MODIFY] [PipelineConfigsTest.java](file:///c:/Users/xiaoxs/Desktop/Luciora/src/test/java/dev/luciora/client/config/PipelineConfigsTest.java)
- 在 `rhi.cmake` 的 `luciora_shaders` 静态库源列表中显式登记 `src/shader/titan_cull_shaders.cpp`、`src/shader/titan_shadow_shaders.cpp`、`src/shader/titan_ao_shaders.cpp`；
- 在 `AGENTS.md` 着色器零 `<luisa/...>` 依赖边界头清单中同步加入 `titan_cull_shaders.h`、`titan_shadow_shaders.h`、`titan_ao_shaders.h`；
- 在 `PipelineConfigsTest.java` 增加新增 JSON 配置项与 18 项 `debugView` 枚举的序列化/校验单测。

---

## 验证计划与检查点硬门禁（Verification Plan）

> [!WARNING]
> **停线止损硬纪律（Stop-the-Line Rule）**
> 实施过程中严格按 `CP-0 → CP-1 → CP-2 → CP-3 → CP-4 → CP-5 → CP-6 → CP-7` 顺序推进。**每完成一个检查点，必须现场运行下表对应自动化命令并贴出真实通过结果；任何一项出现编译警告、验证层告警或像素断言偏差，立即在当前检查点内修复闭环，绝不带病跨入下一检查点。**

### 自动化测试与逐检查点门禁命令（Automated Tests）

#### 1. 通用基础门禁（每个检查点 `CP-0`～`CP-7` 均必跑）
```powershell
# 1) CMake Release + Debug 构建及全部 5 项 CTest (gpu.abi / visible_scene / luisa_rhi / spirv_dxil / world_depth)
.\gradlew.bat --offline nativeTestDebug nativeTestRelease rhiBuildRelease

# 2) Java 架构分层 (LayeringTest)、配置单测、Checkstyle 与 Python 工具链单测
.\gradlew.bat --offline check
```

#### 2. 各检查点专属新增 C++ 单元测试与双后端离屏 GPU 回读断言
- **`CP-0` 专属单测**：
  - [visible_scene_test.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/tests/visible_scene_test.cpp)：验证 `EpochChanged()`、区段移除、同 `section_id` 同帧先删后更、原地重建与 `CollectResidentOrtho` 的精确性；
  - [luisa_rhi.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/tests/luisa_rhi.cpp)：新增 `VolumeVar<uint32_t>::read`、`popcount`、`clz`、多级 Mip `R32_UINT` 单层绑定及所有新增着色器描述符在 **DXIL Validator 1.7 + SPIR-V Tools Validator** 双端的编译校验。
- **`CP-1` & `CP-2` 专属离屏 GPU 测试（扩展 [world_depth_test.cpp](file:///c:/Users/xiaoxs/Desktop/Luciora/native/tests/world_depth_test.cpp)，在真实 D3D12 + Vulkan 设备开启 `validation = true` 运行）**：
  - 构造多朝向桶 + 视锥内外 + 前后墙遮挡的 `TITAN_CLUSTER_SOA` 合成场景，回读验证奇数尺寸（`127×71`）Hi-Z 保守性，以及第 0 帧遮挡 → 第 1 帧移开遮挡墙后 Phase 2 补画与全量无剔除基准 **逐像素 `MAE == 0`**。
- **`CP-3` & `CP-4` 专属离屏 GPU 测试**：
  - 构造相机背后（主视锥外）高耸 `TITAN_CLUSTER_SOA` 方块塔 + 前方地面 + 移动 `Rigid` 实例：
    1. 断言地面回读亮度在塔影区内显著低于日照区，且近塔根部阴影边缘梯度明显陡于远端树冠半影（PCSS 接触硬化生效）；
    2. 连续提交第 2 帧静止场景，断言 `TitanVsm::LastRenderedStaticPages() == 0`（静态页 100% 跨帧缓存命中）；
    3. 提交单个 `16³` 区段拆除增量，断言仅局部脏页重绘且地面塔影即时消失；
    4. 仅移动 `Rigid` 实例矩阵，断言刚体阴影随之移动且 `LastRenderedStaticPages() == 0`。
- **`CP-5` 专属离屏 GPU 测试**：
  - 在距相机 `320 m`（超出近距 VSM 精细级联）处放置高山簇并以 `8°` 低仰角太阳照射，断言河谷地面接收到远山高度锥长影；相机环绕平移与山顶区段移除后阴影即时更新。
- **`CP-6` 专属离屏 GPU 测试**：
  - 构造 `90°` 正交白墙内角、斜视 `70°` 走廊墙面及距背景墙 `1.5 m` 的 1 像素宽薄栅栏条：
    1. 断言内角处 CORTAO 回读值显著低于开阔平面且 `BentNormal` 指向角平分线外侧（与 `(1, 1, 1)/√3` 夹角 `< 10°`）；
    2. 断言薄栅栏背后的背景墙像素无传统 GTAO 宽黑晕；
    3. 断言连续 8 帧动态种子在 `CortaoTemporal` 下方差单调收敛，`has_temporal_history = 0` 切帧无上帧鬼影。

#### 3. 真实 Minecraft 全矩阵视觉、冲突回退与原地跑图门禁（`CP-2`、`CP-4`、`CP-7` 必跑）
```powershell
# 预备 Release 原生运行目录
.\gradlew.bat --offline writeLaunchSpec nativeStageRelease

# D3D12 与 Vulkan 双后端 x 纯原版 L3 / Sodium 0A 视觉门禁、地形回归与冲突回退 (0 验证层错误)
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend d3d12 --source vanilla --managed --pipeline titan --terrain-regression --name tier2-titan-dx
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend vulkan --source vanilla --managed --pipeline titan --terrain-regression --name tier2-titan-vk
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend d3d12 --source sodium --managed --pipeline titan --name tier2-titan-sodium-dx
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend vulkan --source sodium --managed --pipeline titan --name tier2-titan-sodium-vk

# CP-7 终验：确认 luciora:vanilla 黄金参考图 MAE < 3.0 零变动 + 发布包自检
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend d3d12 --source vanilla --managed --pipeline vanilla --name tier2-vanilla-reg-dx
.\gradlew.bat --offline packageNativeMod verifyNativePackage
```

### 实机体验与性能核验（Manual & Benchmark Verification）

1. **Tideworn 原地存档基准采样（`CP-7`）**：使用同一 [tideworn.json](file:///c:/Users/xiaoxs/Desktop/Luciora/tools/benchmarks/tideworn.json) 原存档（严禁复制地图，通过预设命令固定天气与昼夜）正反序运行 `luciora:vanilla` 与 `luciora:titan`（D3D12 / Vulkan），核验 `luciora:vanilla` 帧率零回退，并导出 `luciora:titan` Tier 2 各新增 Pass 的 GPU 毫秒账本与显存峰值。
2. **游戏内交互快检**：进入世界后可通过 `/luciora pipeline config` 实时切换 `"debugView"` 至 `"vsm_pages"`（观察静止时全屏绿色缓存页、破坏方块时仅局部单页闪红重绘、生物走动呈蓝色动态页不染红静态页）、`"cortao"`（观察草丛/树叶零黑晕与斜看墙面稳定遮蔽）及 `"bent_normal"`。
