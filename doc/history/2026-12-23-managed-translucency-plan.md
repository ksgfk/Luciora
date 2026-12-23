# ManagedTranslucency 与命令带回池优化实施计划

## 1. 背景与定量基线

基于 `a001472` 在 Minecraft 26.4（i7-13700K、RTX 4080、1080p、32 区块视距、完整 Fabric API、`luciora:vanilla` Release）上的 Tideworn 实测数据，当前纯原版路径在 `SOLID` 与 `CUTOUT` 完成 L3 常驻 MDI 接管（每帧约 `35` 次 MDI）后，主线程瓶颈已高度集中于**未受管的 `TRANSLUCENT` 半透明地形回放**与**高频间接绘制触发的命令带回池失效**。

### 1.1 中段飞行（15–30s）核心观测

| 指标（每帧均值 / 中位） | D3D12（15–30s） | Vulkan（15–30s） | 诊断结论 |
|---|---:|---:|---|
| 平均帧率 | `405.5 FPS` | `590.5 FPS` | 主线程完全受限于 CPU（GPU 仅 `~0.90 ms`） |
| 主线程帧耗时 | `2.394 ms` | `1.632 ms` | D3D12 比 Vulkan 慢 `+0.76 ms/frame` |
| Java 堆分配 | `1,456 KiB` | `1,189 KiB` | D3D12 存在额外堆内/堆外容器重建开销 |
| `ImmediateDraw`（`scene_calls`） | `1,098` | `1,081` | 约 `1,080` 次来自半透明跨页/跨索引位宽断批 |
| 命令带绑定记录（`bind_calls`） | `12,998` | `12,824` | 每次半透明绘制在 Java 与 C++ 间往返约 12 条绑定 |
| 受管不透明地形 MDI（`terrainMdi`） | `35.2` | `35.5` | `SOLID + CUTOUT` 共占用约 `36` 个 `16 MiB` 几何页 |
| 可见几何堆总数（`heaps` 中位） | `41` | `41` | **半透明实际仅占约 `5` 个页（约 `3` 顶点页 + `2` 索引页）** |

### 1.2 两个关键根因归因

1. **`ZeroBaseDraws` 容量翻倍击穿 `CommandTape.Storage` 空闲池（D3D12 专属悬崖）**
   - `CommandTape.beginDraw` 仅对具备零基变体的地形 `drawIndexedIndirect` 记录 `ZeroBaseDraws`（仅 D3D12 启用，Vulkan 为空）。
   - 当单帧地形间接绘制数从 `1,024` 跨入 `1,025`（加上约 `15` 次非地形常规绘制，对应 `nonMdiDraws >= 1,040`）时，`ZeroBaseDraws` 的 `pipelines` 与 `arguments` 数组双双扩至 `2,048`，单此一项即占满 `CommandTape.MAX_IDLE_REFERENCES = 4096`，导致 `Storage.fitsIdlePool()` 恒为 `false`。
   - 一旦回池被拒，`CommandTape.release()` 每帧关闭 `Storage` 持有的 4 个 `Arena.ofConfined()` 堆外内存段；下一帧从 `16 KiB` 重新起步，单帧内 `commands` 连续翻倍扩容 6 次至 `1 MiB`（伴随 6 次堆外分配、`~1 MiB` `MemorySegment.copy` 与 5 次 `Arena.close()`），帧末再次销毁。
   - 在现有 `a001472` 飞行数据中剔除网格构建帧（`Δbuilds == 0`）做细粒度分桶，`nonMdiDraws` 从 `[1030, 1034]` 跨入 `[1040, 1044]` 时，D3D12 中位帧耗时从 **`1.301 ms` 阶跃至 `2.432 ms`**（分配同步阶跃 `+71.7 KiB/frame`），而 Vulkan 在同一边界稳定在 `1.08～1.17 ms`。

2. **半透明保序遍历在小页与混合索引位宽上的高频乒乓断批**
   - `DrawPolicy` 已在入口排除非外部渲染器的 `Scope.TERRAIN` 捕获，因此开销不在 `SceneSink` 逐绘制校验，而在 **Java `extractSectionDrawGroups`（遍历 ~1,500 个区段）→ `prepareChunkRendersIndirect`（构建 ~1,080 个 `ChunkDrawGroup` 并写入动态间接参数）→ `CommandTape`（序列化 ~1,080 条绘制与 ~12,900 条 `48B` 绑定记录）→ Native `ImmediateDraw`（逐条解码、RDG 导入声明、状态准备与录制）**。
   - 半透明可见数据总量并不大（约 `3 × 16 MiB` 顶点页 + `2 × 4 MiB` 索引页 ≈ `56 MiB`），但因必须严格保持远→近画家序、不能像不透明层那样按页重排聚类，相邻距离的区段在 `3` 个顶点页、`2` 个索引页及 `{UINT16, UINT32}` 索引类型间高频跳变，平均每 `1.4` 个区段即被迫断批一次。

---

## 2. 架构边界与设计守则

本计划遵循工程架构守则，将**管线语义契约、场景常驻表示、硬件提交策略**三层彻底解耦，并确立四条硬边界：

1. **当帧同步准入，严禁投机省略**
   - 半透明层存在运行期不触发资源重载的动态路径切换（如切换 Fabulous `useImprovedTransparency()` 进入 OIT 多目标管线、切换调试线框、或外部模组动态改绑目标）。
   - 严禁沿用“上一帧事后观测、本帧事前省略”的跨帧滞后模型；**必须在 `extractSectionDrawGroups` 省略发生前完成当帧全部准入证明**。同时在 L3 常驻层完整保留 `stream == 2`（顶点）与 `stream == 3`（原始索引）切片，任何一帧准入不满足时，当帧零延迟原地回放完整原版绘制，无需 `allChanged()` 重建区块。

2. **严守 ABI v11 契约与稳定原始 Quad ID**
   - 不修改 `native/include/luciora/bridge.h` 的 ABI v11 语义，不复用 `buckets[0..5]` 几何朝向桶表达材质分类，不在 `SectionCompiler.compile()` 返回后原地重排 32B 面头（否则会破坏已生成的 `SortState` 质心与原始 Quad 编号映射）。
   - 紧凑顺序表（`QuadOrder`）与 M3 材质分类视图均作为**稳定原始 Quad ID 之上的派生数据**构建。

3. **不把跨页描述符数组作为前置依赖**
   - 当前 Vulkan 设备未启用 `shaderStorageBufferArrayNonUniformIndexing`（`RhiPipelineLibrary::ResolvePack` 显式跳过 `RawBuffer.Count > 1` 的非 D3D12 着色器族），且 DXIL / SPIR-V XIR 发射器目前仅维护单一只读 `Raw` 成员。
   - 先通过**半透明专属大页**（P1）与**共享 `QuadIndices` + `QuadOrder`**（P2）在双后端无差别地将半透明提交收敛至 `1～3` 次保序 MDI；跨页描述符数组仅作为 P3 可选后端能力扩展。

4. **M3 透明合成算法定稿前保留原版排序与单流画家序**
   - 在 `相机 → 近处玻璃 → 水面 → 水下玻璃 → 不透明地形` 视线链上，简单将水与玻璃拆成全局先后两遍绘制会破坏水下玻璃与折射背景的遮挡混合顺序。M3 前保持严格保序单流，不提前关闭原版 CPU 视点移动重排。

```mermaid
flowchart TD
    A["WorldScene.extract() 当帧同步准入"]
    B["不满足准入: OIT / 线框 / 外部接管 / Passthrough 管线"]
    C["保留全部可见半透明区段 → 原版完整回放"]
    D["准入通过: L3 常驻 + VanillaOrdered 管线契约"]
    E["ManagedLayersMixin 仅保留 1 个有效半透明锚点绘制"]
    F["锚点携带原版 Atlas / Lightmap / Fog / WaterMask 绑定进入 CommandTape"]
    G["WorldRenderer::Terrain 捕获锚点状态并构建 ManagedTranslucent"]
    H["P1: 半透明大页 (64M/16M) + 原始索引保序 MDI (1~5 批)"]
    I["P2: 独立 32B Header + 2B/Quad OrderHeap + 共享 QuadIndices (单页 1 批)"]
    J["P3: 可选跨页 RawBuffer 描述符数组 (跨页单批)"]
    K["M3: 基于稳定 Quad ID 与 MaterialLut 派生水体/透明表面物理合成"]

    A -->|否决| B --> C
    A -->|通过| D --> E --> F --> G
    G --> H --> I --> J
    I --> K
```

---

## 3. 核心技术设计

### 3.1 `CommandTape` 空闲池解耦与拒绝遥测（P0）

**问题定位**：`CommandTape.Storage` 同时持有高成本的堆外 `Stream`（4 个 `Arena.ofConfined()`，稳态约 `1～2 MiB`）与轻量的 Java 引用数组。因 `ZeroBaseDraws` 在峰值帧扩容至 `2,048` 长度而连带销毁整个堆外 `Storage`，属于典型的生命周期粒度耦合过粗。

**设计方案**：
- 在 `ZeroBaseDraws` 中新增 `trim(int maxEntries)`（阈值取 `1024`，对应 `capacity() == 2048`）：`Storage.reset()` 时若单数组长度超过 `1024`，仅将 `pipelines`、`arguments`、`offsets` 三个 Java 数组缩容回 `1024`，释放瞬时膨胀的引用槽位。
- 在 `Storage.fitsIdlePool()` 中，不再让可于 `reset()` 缩容的 `ZeroBaseDraws` 峰值容量阻断堆外 `Stream` 回池（`bytes <= MAX_IDLE_BYTES` 仍严格执行；常规引用列表若超限也可在 `reset()` 中 `trim` 回安全上限，而非直接 `close()` 堆外 `Arena`）。
- 在 `CommandTape` / `BenchmarkTelemetry` 增加空闲池回收计数（回池命中、池满丢弃、字节超限丢弃、引用超限丢弃），确保回池健康度可观测。

### 3.2 `WorldPipeline` 透明渲染契约与前端同步可见

在 `rhi/include/luciora/world/world_pipeline.h` 中引入与硬件无关的透明需求声明：

```cpp
enum class TransparencyModel : uint32_t {
    Passthrough = 0,
    VanillaOrdered = 1,
    Physical = 2
};

struct TranslucencyRequirements {
    TransparencyModel Model{TransparencyModel::Passthrough};
    bool RequiresSortedQuads{true};
    bool RequiresMaterialFamilies{false};
};
```

- `WorldPipeline` 新增虚函数 `virtual TranslucencyRequirements Translucency() const noexcept`，默认返回 `Passthrough`。
- `VanillaWorldPipeline`（以及 M3 物理透明落地前的 `ModernWorldPipeline`）在受管半透明就绪后返回 `{TransparencyModel::VanillaOrdered, true, false}`。
- 在 `rhi/include/luciora/gpu.h` 的世界渲染器激活接口（或只读查询接口）中将 `TransparencyModel` 同步回传 `NativeRenderer`，保证 Java 前端在 `WorldScene.extract()` 阶段直接读取当前激活管线的透明契约，无需跨帧试探。

### 3.3 当帧同步准入与 L3 单锚点省略

1. **`WorldScene.extract()` 当帧准入判定**
   - 将地形可省略层掩码拆分为“不透明受管层”与“当帧同步计算的半透明受管位（bit 2，值 `4`）”。
   - 半透明准入位 `elideTranslucent` 仅在当帧同时满足以下全部条件时置 `1`：
     - `MANAGED && GpuWorldScene.current() != null && TerrainGate.allowElision()`；
     - `!game.useImprovedTransparency()`（非 Fabulous OIT）且当前非地形线框渲染模式；
     - `device.nativeRenderer().worldTransparencyModel() == VANILLA_ORDERED`；
     - 当前帧经典半透明参数对应的 `ChunkSectionLayer.TRANSLUCENT` `RenderPipeline` 通过 `Pipelines.trusted(...)` 校验（含顶点/片元着色器来源、光栅状态与绑定布局签名）。

2. **`GpuWorldScene` 双模态可见列表缓存**
   - 当前 `GpuWorldScene.visibility(visible)` 仅以 `sourceSize == visible.size()` 短路，且无条件将所有可见半透明区段放入 `draws`。
   - 修改后，`visibleIds` 仍完整输出全部可见区段 ID（保持原版近→远遍历顺序；Native 构建半透明批次时**逆序遍历** `WorldRenderer::Layers()`，严格等价于原版 `extractSectionDrawGroups` 的远→近排序）。
   - `draws` 缓存键扩展为 `(sourceSize, elideTranslucent)`：
     - 当 `elideTranslucent == true` 时，`draws` 仅收集首个具备有效 `SOLID` 切片、首个具备有效 `CUTOUT` 切片、以及**首个具备有效 `TRANSLUCENT` 顶点+索引切片**的区段（最多 `3` 个区段），使 `extractSectionDrawGroups` 的 Java 循环从 `~1,500` 个区段缩减至 `≤ 3` 个。
     - 当 `elideTranslucent == false`（如玩家在游戏内开启 Fabulous OIT）时，`visibility` 立即失效重算并填充全部可见半透明区段，当帧完整走原版回放。

3. **`ManagedLayersMixin` 3-bit 层掩码扩展**
   - `luciora$layers` 扩展为 8 项查找表（覆盖 `SOLID = 1`、`CUTOUT = 2`、`TRANSLUCENT = 4` 的全部组合），`luciora$ready` 在首个已上传半透明区段到达时置位 `4`，其余半透明区段在同帧内被安全跳过。

### 3.4 半透明专属大页策略（P1 核心增益点）

在 `GpuWorldScene.Page` 中按流编号特化最小页容量：
- `stream == 0`（`SOLID` 顶点）、`stream == 1`（`CUTOUT` 顶点）：维持 `16 MiB`（不透明层支持按页聚类，无需扩大单页）。
- `stream == 2`（`TRANSLUCENT` 顶点）：默认容量设为 **`64 MiB`**。
- `stream == 3`（`TRANSLUCENT` 索引）：默认容量设为 **`16 MiB`**。

**收益核算**：32 视距 Tideworn 全程半透明常驻几何原本分散在 `~3 × 16 MiB` 顶点页与 `~2 × 4 MiB` 索引页（共 `~56 MiB`）。特化为 `64 MiB / 16 MiB` 后，顶点与索引在稳态下各自收敛为 **单页**，显存预留仅增加约 `24 MiB`，却能让 P1 的**严格保序分批**直接避免跨页乒乓，将 Native MDI 调用次数从 `~1,080` 次一步压降至 **`1～5` 次**（仅在极少数超过 `16,383` 面的 `UINT32` 索引大区段边界发生索引格式切换，待 P2 彻底归零）。

### 3.5 经典半透明原版视觉语义的完整对齐（P1）

核对 Minecraft 26.4 `terrain.vsh`、`terrain.fsh`、`TerrainRenderPipelineVariant.TRANSLUCENT` 与 `ChunkSectionsToRender.renderLayers` 字节码，Native 受管半透明（`ManagedTranslucent`，或统一扩展后的 `ManagedTerrain` 第 3 层）必须精确复现以下 6 项原版语义：

1. **光栅与混合状态**
   - 颜色混合：`SrcColor = SrcAlpha, DstColor = OneMinusSrcAlpha, ColorOp = Add`；`SrcAlpha = One, DstAlpha = OneMinusSrcAlpha, AlphaOp = Add`（精确对齐 `BlendFunction.TRANSLUCENT`）。
   - 深度与剔除：Reverse-Z `CompareFunction::GreaterEqual`、`DepthTestEnable = true`、**`DepthWriteEnable = true`**（原版经典半透明开启深度写入）、`CullMode::Back`、`FrontFace::CW`。
   - 画布兼容：同时支持 LDR 单目标（`RGBA8_UNORM`）与 `ModernWorldPipeline` 线性双目标（`RGBA16_FLOAT` 场景色 + `R8_UNORM` reactive 掩码）。

2. **`ALPHA_CUTOUT = 0.1f` 阈值丢弃**
   - 原版 `TerrainRenderPipelineVariant.TRANSLUCENT` 定义了 `ALPHA_CUTOUT = 0.1f`。因 `DepthWriteEnable = true`，片元阶段必须执行 `color.a < 0.1f` 的 `discard`，防止染色玻璃边框、冰裂纹、睡莲等完全透明纹素写入深度缓冲遮挡后方水体。

3. **船体水面遮罩（`CHECK_WATER_MASK` / `WaterMaskSampler`）**
   - 当锚点管线启用 `CHECK_WATER_MASK` 时，从锚点 `wire::Draw` 提取 `WaterMaskSampler` 纹理绑定；片元阶段按整数像素坐标 `texelFetch` 读取遮罩深度 `waterMaskDepth`，在 Reverse-Z 下当 `FragCoord.z <= waterMaskDepth` 时 `discard`，保证船体内部水面被正确裁掉。

4. **改进大气雾与云层深度遮挡（`IMPROVED_FOG` / `CLOUDS_IN_FOG`）及 RGSS 开关**
   - 从锚点绘制提取可选的 `SkySampler`、`CloudsSampler`、`CloudsDepthSampler` 纹理以及 `TerrainGlobals` UBO 中的 `UseRgss` 标志。
   - 在 `builtin_terrain_shaders.cpp` 中补齐与 `terrain.fsh` 一致的 `smoothstep(0.9, 1.0, environmentalValue)` 天空背景雾采样及 `step(cloudDepth, FragCoord.z)` 云层混色逻辑（同时提升受管不透明与半透明地形在远景天际线及云海交界处的视觉一致性）。

5. **区段淡入（`ChunkVisibility`）**
   - 利用 `luciora_terrain_section_desc::fade_start_ms` 与帧级时间参数计算真实的 `Visibility ∈ [0.0f, 1.0f]` 填入实例头（修正当前硬编码 `1.0f`），并在片元阶段对齐 `chunkVisibility < 1.0` 时向背景色（`FogColor` 或 `SkySampler` 背景）的淡入混合公式。

6. **保序分批生成与防吞保护**
   - `ManagedTerrain` 对 `LUCIORA_TRANSLUCENT` **禁止按页重排**，严格按 `WorldRenderer::Layers()` 逆序（远→近）扫描：仅当相邻可见半透明区段的 `(VertexArena, IndexArena, IndexFormat)` 三元组相同时合并进同一 `Batch`，否则推入新 `Batch`。
   - 若命令带标记为受管半透明锚点但 Native 因资源校验失败无法构建受管绘制，立即记录错误并返回失败/触发会话降级，严禁静默丢弃半透明层。

### 3.6 紧凑 `QuadOrder`、共享 `QuadIndices` 与独立 32B Header（P2）

在 P1 跑通原版严格等价闭环后，P2 消除动态 `UINT16/UINT32` 索引缓冲切换并压缩排序上传带宽：

1. **XIR 发射器多只读 `RawBuffer` 扩展（P2 前置编译器改造）**
   - 将 `rhi/src/shader/xir_dxil_emitter.cpp` 与 `rhi/src/shader/xir_spirv_emitter.cpp` 中的标量 `Raw` 与 `bool Pages` 改为按 `(Set, Slot)`（或 `Slot`）索引的表结构（与现有 `Textures` / `Samplers` 对齐），支持同一顶点着色器同时绑定几何 `Heap`（`ByteAddressBuffer`）与顺序表 `OrderHeap`（`ByteAddressBuffer`）。

2. **`2B/Quad`（及超大区段 `4B/Quad`）紧凑顺序表**
   - 原版 `SortState` 写入的 `6` 个索引恒满足 `[4q, 4q+1, 4q+2, 4q+2, 4q+3, 4q]`。
   - 在保持 ABI v11 校验契约不变的前提下，从每次上传或重排的索引切片提取紧凑 `physicalQuad` 序列写入按需扩容/分页的 `OrderHeap`（常规 `face_count <= 65535` 使用 `UINT16` `2B/Quad`，`> 65535` 使用 `UINT32` `4B/Quad`，较原版 `12B～24B/Quad` 降低 **6 倍**排序数据体积）。
   - 绘制时统一绑定 `WorldRenderer::Indices()`（共享 `QuadIndices`），消除因索引位宽不同导致的 `BindIndexBuffer` 断批。

3. **独立 32B `TranslucentHeader`**
   - 不挤压 24B `TerrainHeader` 位域，为半透明层定义独立 32B 实例头：

```cpp
struct TranslucentHeader {
    int32_t Origin[3];
    float Visibility;
    uint32_t Face;
    uint32_t Baked;
    uint32_t OrderByteOffset;
    uint32_t Flags;  // bit 0: 32-bit quad order; reserved high bits for page/family metadata.
};
static_assert(sizeof(TranslucentHeader) == 32);
```

   - 1,500 个可见半透明区段每帧实例头上传仅 `48 KiB`（比 24B 多 `11.7 KiB`），顶点着色器由 `logicalQuad = VertexIndex >> 2` 查 `OrderHeap` 得到 `physicalQuad`，再读取 `Face` 与 `Baked` 数据。需通过配对跑图实测 `OrderHeap → Face → Baked` 依赖访存链对 GPU 时间的实际影响。

### 3.7 可选跨页描述符数组（P3）与 M3 物理透明演进预留

- **P3（按需启用）**：仅当超大视距或极端碎片化导致 `64 MiB` 半透明顶点页仍出现多页且实测 `2～4` 次 MDI 仍有压缩价值时推进。需同步在 RadRay Vulkan 设备层探测并启用 `shaderStorageBufferArrayNonUniformIndexing` / `runtimeDescriptorArray`，将 `RhiPipelineLibrary::ResolvePack` 改为按设备能力标志动态判定，并在 `TranslucentHeader::Flags` 中编码页序号；不支持该特性的设备自动保留 P2 的按页保序 MDI。
- **M3（`TransparencyModel::Physical`）**：保持 `SectionGeometry` 的原始 Quad ID 不变，基于 `MaterialLut` 材质表在 GPU 或上传侧派生按 `luciora_translucency_family`（`WATER` / `SURFACE`）标记的分类视图。合成管线必须结合深度与背景拷贝正确处理“水下透明物体先入折射背景 → 水面折射着色 → 近处透明表面深度测试后混合”的光学层次，不以粗暴的全局材质先后绘制替代深度排序。

---

## 4. 分阶段实施顺序与文件清单

| 阶段 | 核心目标 | 主要涉及文件 | 风险等级 |
|---|---|---|---|
| **P0** | 解耦 `ZeroBaseDraws` 与 `CommandTape.Storage` 空闲池；补充空闲池拒绝与半透明专项遥测 | `ZeroBaseDraws.java`、`CommandTape.java`、`gpu.h`、`BenchmarkTelemetry.java` | 极低（纯性能止血，零渲染语义变更） |
| **P1** | `WorldPipeline` 透明契约 + `WorldScene.extract()` 当帧同步准入 + `stream 2/3` 半透明大页（`64M/16M`）+ Native 严格保序 MDI + 完整原版半透明着色语义（水面遮罩/改进雾/云深度/淡入/`0.1` 裁切） | `world_pipeline.{h,cpp}`、`gpu.h`、`NativeRenderer.java`、`WorldScene.java`、`GpuWorldScene.java`、`ManagedLayersMixin.java`、`LucioraPipeline.java`、`command_tape.cpp`、`world_renderer.{h,cpp}`、`builtin_terrain_shaders.{h,cpp}` | 中（重点验证全特性视觉等价与动态回退） |
| **P2** | XIR 多只读 `RawBuffer` 支持 + 32B `TranslucentHeader` + `2B/Quad` `OrderHeap` + 共享 `QuadIndices` | `xir_dxil_emitter.cpp`、`xir_spirv_emitter.cpp`、`world_renderer.{h,cpp}`、`builtin_terrain_shaders.cpp` | 中（需实测 GPU 间接访存延迟与弹性扩容） |
| **P3** | 可选跨页 `RawBuffer` 描述符数组（D3D12 + Vulkan 设备能力打通） | RadRay Vulkan 设备特性、`rhi_pipeline_library.cpp`、`world_renderer.cpp`、`builtin_terrain_shaders.cpp` | 可选（不阻塞 M3） |

---

## 5. 验证与硬性验收门禁

每一阶段独立提交、独立验收，未通过上一阶段门禁不进入下一阶段：

1. **静态检查与单元测试门禁**
   - Java 通过 Checkstyle（无通配符导入、无冗余全限定名、严守 `diagnostics → bridge → client` 单向包依赖与 `luciora` / `luciora-harness` 源码集隔离）。
   - Native C++ 通过 `.clang-format`、`.clang-tidy` 及双后端着色器离线编译/反射测试，无 `ABI v11` `SceneSink` 校验错误（`errors == 0`）。

2. **视觉与当帧回退门禁（P1 硬性阻断项）**
   - **经典半透明全语义对齐**：在含大面积海洋、船只（触发 `WaterMaskSampler`）、多层染色玻璃叠透（验证远→近顺序与 `ALPHA_CUTOUT = 0.1f`）、远景海天交界与云层穿雾（触发 `IMPROVED_FOG` + `CLOUDS_IN_FOG`）、新区块加载淡入（`ChunkVisibility`）的场景下，D3D12 与 Vulkan 输出与原版回放视觉一致。
   - **当帧无损回退**：在世界内实时来回切换经典透明与 Fabulous OIT（`useImprovedTransparency()`）、切换调试线框模式、切换 `Passthrough` 管线，**切换当帧及后续帧零漏画、零闪烁、无需触发 `allChanged()`**。
   - **外部渲染器共存**：安装 Sodium 时 `TerrainGate.external()` 生效，半透明受管路径自动静默退避，不侵入外部构网与绘制批次。

3. **原地同存档性能基准门禁（Tideworn 预设）**
   - 严格原地复用同一存档与固定天气/昼夜预设，在 D3D12 与 Vulkan 双后端执行配对跑图：
     - **P0 验收**：D3D12 中段（`15–30s`）`CommandTape` 因引用超限导致的回池拒绝归零，D3D12 在 `nonMdiDraws > 1,040` 区间的 `+0.85 ms` 阶跃消失。
     - **P1 验收**：`luciora:vanilla` 中段 `ImmediateDraw` 从 `~1,098` 降至 **`< 40`**（仅余非地形绘制与单锚点跳过），`bind_calls` 从 `~12,998` 降至 **`< 500`**，半透明受管 MDI 稳定在 **`1～5` 次/帧**，主线程 CPU 帧耗时与慢帧（P99 / 1% Low）在 D3D12 与 Vulkan 双后端取得可复现净收益。
     - **P2 验收**：对比 P1 配对测量 CPU 索引处理/上传收益与 GPU `World.Translucent` pass 耗时，仅在 GPU 耗时不发生净退化的前提下合入常驻主线。
