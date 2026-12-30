# Luciora 零复制数据提取、多源适配与类 Unity 数据驱动材质架构全量设计记录

- **制定日期**：2026-12-15
- **修订日期**：2026-12-21（基于 Minecraft 26.4 客户端源码交叉核验与渲染链路排雷纠偏，补充渐进切片落地路线）
- **代码基线**：Luciora `73b5604d9d18c372e496cdec307b67c9e2a80c37`（基于 Fabric 的 Minecraft 26.4 客户端 / RenderPearl RHI）
- **文档性质**：架构路线纠偏、全链路技术推演、代价评估、真实用例排雷与顶层契约定稿的完整设计档案（本文仅记录已对齐的架构决策，未包含实施代码变更与验证门禁执行）

---

## 目录

1. [路线复盘：`73b5604` 既有世界提取真相与 Mod 兼容性症结](#1-路线复盘73b5604-既有世界提取真相与-mod-兼容性症结)
2. [架构总纲：本质定位重塑与四条顶层原则](#2-架构总纲本质定位重塑与四条顶层原则)
3. [标签体系演进：为什么区分粗细两级标签、五大渲染域与双轨绘制契约](#3-标签体系演进为什么区分粗细两级标签五大渲染域与双轨绘制契约)
4. [时域抗锯齿与超分闭环：排除出 TAA/DLSS 的代价分析与 `Reactive Mask` 方案](#4-时域抗锯齿与超分闭环排除出-taadlss-的代价分析与-reactive-mask-方案)
5. [MC 26.4 地形底层机制：两跳寻址、面头原位细标签、零拷贝原地 7 桶多级剔除与 VS 解析法线](#5-mc-264-地形底层机制两跳寻址面头原位细标签零拷贝原地-7-桶多级剔除与-vs-解析法线)
6. [类 Unity SRP 的 `Shader + Material` 体系与四层标准材质原型库](#6-类-unity-srp-的-shader--material-体系与四层标准材质原型库)
7. [扩展数据源与运行时生命周期：动态实体历史矩阵、伴生 PBR 图集、原版 OIT 动态联动与真实因果时间线](#7-扩展数据源与运行时生命周期动态实体历史矩阵伴生-pbr-图集原版-oit-动态联动与真实因果时间线)
8. [架构代价全面评估与真实游戏用例沙盘排雷总表](#8-架构代价全面评估与真实游戏用例沙盘排雷总表)
9. [渐进实施切片路线（避免多线并发重写）](#9-渐进实施切片路线避免多线并发重写)

---

## 1. 路线复盘：`73b5604` 既有世界提取真相与 Mod 兼容性症结

### 1.1 `73b5604` 是如何把世界数据拿到 Native 的？

经逐文件核对 `73b5604` 源码，既有架构**并非**“在区块编译期劫持 `BufferBuilder` 直写 Native 缓冲”，而是采用了**“原版编译后二次拷贝 + 架空原版 GPU 上传与绘制 + 平行快轨侵入”**的模式：

1. **地形编译阶段：事后读取原版产物并二次拷贝入 Java 堆外池**
   - 原版 `SectionCompiler.compile` 依然完整跑完自身逻辑，生成原版的 `SectionCompiler.Results`（MC 26.4 原版顶点缓冲已经是 `32B Face Header + 128B 去重 Baked Quad` 的紧凑打包布局）。
   - `SectionCompilerMixin` 在 `compile` 的 `@At("RETURN")` 挂载钩子，读取 `result.renderedLayers`，调用 `MeshPayload.fromSection` 在 Java Worker 线程上反解每个面的三维坐标，执行 CPU 预分析（计算子区块 AABB 包围盒，并对不透明层做 6 个轴向面 + 1 个通用组的分类，对镂空层分析连续同向游程）。
   - 随后从 `DirectUploadPool`（4 KiB ～ 8 MiB 按 2 的幂分桶、上限 64 MiB 的 `DirectByteBuffer` 池）借出一块新的堆外缓冲，用 `MemorySegment.copy` 将顶点字节**二次拷贝**进去，封装为带原子引用计数 Pin 的 `PinnedBytes`，依次挂载到 `SectionResultsMixin` → `CompiledSectionMeshMixin` 上；半透明层的排序索引同样在 `RenderSectionIndicesMixin` 中经 `copyIndices` 二次拷贝为 `IndexSnapshot`。
2. **地形上传阶段：抽空原版 `StagingBuffer` 与 `UberGpuBuffer`**
   - `SectionUploadMixin` 将 `SectionRenderDispatcher` 的 `StagingBuffer` 替换为空实现的 `NoopTerrainStagingBuffer`（调用 `getWriteBuffer()` 直接抛 `UnsupportedOperationException`，`copyTo()` 为空操作）。
   - 同时拦截 `UberGpuBuffer.uploadStagedAllocations` 转入 `UberBufferDrainMixin.luciora$drain`，仅运行 `TerrainVertexAddresses` 模拟虚拟地址分配并触发原版上传完成回调（`setVertexBufferUploaded` / `setIndexBufferUploaded`）。**因此原版自己的地形 `UberGpuBuffer` 显存里实际上没有任何真实顶点或索引字节。**
3. **地形绘制阶段：取消原版准备，改传堆外指针进 Native 常驻池**
   - `LevelTerrainHookMixin` 在 `LevelRenderer.prepareChunkRenders` 与 `prepareChunkRendersIndirect` 的 `@At("HEAD")` 直接 `cancel` 并返回空占位 `ChunkSectionsToRender`。
   - `ChunkSectionsViewOwnerMixin` 通过 `@WrapMethod("renderLayers")` 接管渲染，经 `WorldTerrainCollector` → `RetainedTerrain` → `TerrainCapture` → `TerrainResidency`，把前面 Pin 住的 `DirectByteBuffer` 内存地址与可见区块实例列表写入每帧的 `NativeFrameBuffer`（`Arena.ofConfined()`），提交至 C++ 侧独立的 `TerrainResidency` 常驻几何池。
4. **非地形部分（真正发生“Java 直写 Native 映射缓冲”或平行劫持的地方）**
   - 通用动态缓冲：`MappableRingBufferMixin` 与 `StagedBufferPoolMixin` 将 `GpuDevice.createBuffer` 替换为 `LucioraGpuDevice.createFenceRotatedBuffer`（底层为 Native 分配的可映射缓冲，供 Java 直写）。
   - 实体 / 粒子 / 阴影平行快轨：`ModelFeatureRendererMixin`、`ModelPartCompileMixin`、`QuadParticleFeatureMixin`、`ShadowFeatureRendererMixin` 侵入 `ModelPart` 与 `QuadParticleRenderState` 内部，缓存静态部件网格并绕过原版顶点发射直接向 `CommandTape` 写入紧凑实例流。

### 1.2 既有劫持方式对 Mod 生态兼容性的真实影响

按第三方 Mod 修改地形与世界的层级划分，既有方案呈现出三档截然不同的兼容表现：

| Mod 类型与介入层级 | 代表性 Mod 示例 | 在 `73b5604` 下的兼容表现 | 根本原因 |
| --- | --- | --- | --- |
| **世界生成 / 新方块 / 标准模型层** | Terralith、Biomes O' Plenty、常规内容方块 Mod | **完全兼容** | 仅修改 `BlockState`、生物群系或标准方块 JSON 模型，最终仍经原版 `SectionCompiler.compile` 产出标准 `Results`，`@At("RETURN")` 可正常捕获。 |
| **编译期几何注入 / FRAPI 层** | Indigo (Fabric Renderer API)、Continuity 连接纹理、斜坡/装饰微缩方块 Mod | **半兼容，存在两处硬编码崩溃隐患** | 未重写 `compile` 主循环，只要几何写入 `result.renderedLayers` 即可拿到；但 `SectionCompilerMixin` 写死 `new MeshPayload[3]`（假定 `ChunkSectionLayer` 恒为 3 层）与 `PrimitiveTopology.QUADS`，`MeshPayload.fromSection` 强校验 `faceStride == 32 && bakedStride == 128` 并按固定偏移（`q*32` 与 `q*32+20`）反解坐标。一旦有 Mod 新增渲染层或扩展地形 `VertexFormat` 即刻抛异常崩溃。 |
| **接管区块编译、上传调度或绘制管线层** | Sodium、ChunkAnimator（区块升起动画）、复用原版地形 `UberGpuBuffer` 做二次 Pass 的视觉 Mod | **硬冲突 / 完全不兼容** | ① Sodium 完全绕开原版 `SectionCompiler` 与 `SectionRenderDispatcher`，既抓不到 `SectionPayload`，Mixin 也会冲突；② `prepareChunkRenders*` 在 `HEAD` 被取消、`renderLayers` 被替换、`UberGpuBuffer` 被 `NoopTerrainStagingBuffer` 抽成空壳，挂载于上传/绘制阶段的 Mod 逻辑要么被跳过，要么读到空缓冲。 |

**核心症结总结**：在 MC 26.4 已经原生提供 RenderPearl RHI 与 `UberGpuBuffer` 间接绘制的前提下，既有路线跨过 RHI 向上深绑了 MC 内部实现，把**“特定上游（原版）的数据提取”、“CPU 几何重排拷贝”与“Native 内部驻留格式”**死锁在了一起——既造成了不必要的二次复制与维护负担，又封死了兼容 Sodium 等主流生态与用户自由扩展数据驱动管线的空间。

---

## 2. 架构总纲：本质定位重塑与四条顶层原则

### 2.1 Java + Bridge 层的本质定位

Java 与 Bridge 接入层除了为 2D GUI 等提供兜底的 RenderPearl `GpuDevice` 录制实现外，对 3D 世界而言，其核心职责是**“面向 MC 26.4 的零复制数据与语义分类导出器”**：
- 渲染器要做任何超越“原样重放”的高级特性（HDR 与 UI 分离、G-Buffer 延迟光照、OIT 半透明、水体反射、树叶风摆、实时阴影、TAA/DLSS 超分），**必然依赖对数据的结构化导出与语义分类**——若只拿到一串无标签的扁平 DrawCall，管线连最基本的阶段分层与材质区分都无法完成。
- 之前的问题不在于“需要导出和分类”，而在于没有把**“多源数据适配 + 打标签”**与**“渲染管线消费”**彻底解耦。

### 2.2 四条顶层架构原则

1. **原则一：几何零二次复制，数据源 100% 由游戏内或常驻刚体快轨直产**
   - Luciora 本身就是底层 RenderPearl `GpuDevice`（`LucioraGpuDevice`）。游戏内（原版 `UberGpuBuffer`、`StagedVertexBuffer`、`MappableRingBuffer`，以及走 RenderPearl 接口的 Mod 或经适配的 Sodium）创建并上传的所有 `GpuBuffer`、`GpuTexture` **天然就已经驻留在我们的 Native RadRay 设备里了**。
   - **地形彻底去二次拷贝**：废除 `DirectUploadPool` 二次几何拷贝池、废除抽空原版缓冲的 `NoopTerrainStagingBuffer` 与 Native 独立地形顶点拷贝池；Java 层只做**“引用原生 `UberGpuBuffer`（含多 Heap 分页）/ Texture 句柄 + 传递切片偏移 + 标注顶点布局枚举与语义标签”**。
   - **保留并演进刚体实体快轨（`ModelFastTrack`）**：严格区分“地形事后二次拷贝”与“刚体实体实例化快轨”。原版 `RenderTypeFeatureRenderer.Group` 会将同 `RenderType` 的多个实体与百余个肢体 `ModelPart` 在 Java CPU 上乘完 `PoseStack` 拍扁进同一个 `StagedVertexBuffer.Draw`（丢失局部坐标与部件边界，导致无法关联逐部件历史矩阵且合并后的巨型 AABB 使阴影剔除失效）。因此**保留 `ModelFastTrack` 常驻 `ModelPart` 静态局部网格 + 紧凑实例流**：既免除原版 CPU 烤顶点开销，又天然持有每个刚体部件独立的当前/上一渲染帧 `Pose` 与紧凑世界 AABB；不符合刚体准入条件的变形/非标网格则按原版零复制直通 `StagedVertexBuffer` 并自动回退 `REACTIVE`。
   - **明确生态兼容取舍**：
     - **不走 RenderPearl 的直接放弃**：由于 `LucioraBackendMixin` 彻底接管了 `GpuBackend`（SDL 窗口上是纯 RadRay D3D12/Vulkan 表面，无 OpenGL Context，也不暴露 Mojang 内部特定 Backend 类），任何绕过 RenderPearl 偷调原生 GL/VK API 或强转内部 Backend 类的 Mod 救不回来，明确不纳入支持范围。
     - **中途离屏回读主缓冲的特殊 Mod 按需个案适配**：合规走 RenderPearl、但在世界渲染中途开离屏 `RenderPass` 并回读采样 `mainRenderTarget` 颜色/深度（可能打断 Native 内部缩放分辨率或线性 HDR 帧图）的特殊视觉 Mod，按需逐个编写辅助兼容代码，不为极端个例拖垮主架构。
2. **原则二：可插拔多源适配器（Source Adapters）+ 通用 RHI 兜底**
   - **原版适配器（`VanillaAdapter`）**：在纯原版（含世界生成 Mod、常规方块 Mod、FRAPI/Indigo）下工作，不破坏原版 `UberGpuBuffer` 数据完整性，采集原生缓冲描述符并附加标签。
   - **专向适配器（如 `SodiumAdapter`）**：检测到安装 Sodium 时停用原版地形钩子，挂载 Sodium 区块网格与渲染列表钩子，输出与原版完全同构的统一场景描述符与标签。
   - **未知 Mod 通用兜底（Generic RHI Fallback）**：任何未经专门适配的第三方 Mod 绘制，直接顺着底层 `LucioraGpuDevice` 的 `RenderPass` 捕获进来，自动赋予所处阶段的粗粒度标签——哪怕没有细粒度高级材质特效，也保证画面不少、游戏不崩。
3. **原则三：“有数据则渲染，无数据则优雅回退”的开放数据层**
   - 核心目标是一个真正**数据驱动（Data-Driven）**的可编程渲染平台：用户不仅能编写 Native 渲染管线与 Shader，有深度需求时还可深入 Java 数据层扩展或修改数据提取逻辑。
   - 框架核心只内置最低侵入的基础几何提取、五大渲染域分流与标准材质表；高级管线依赖的额外数据（伴生 PBR 图集、渲染帧级实体历史变换矩阵、视锥外太阳阴影/光追几何等）均作为可选**命名数据流 / 旁路缓冲（Named Data Streams / Sidecars）**注入：数据层产出了，对应 Pass / Shader 特性即激活；未产出则自动跳过或走默认回退。
   - **克制核心边界**：若管线作者为特殊效果（如解决玩家背对高山/生物时的太阳阴影视锥剔除数据饥饿，或特殊 Mod 联动）深入 Java 数据层编写扩展，跨 Mod（如同时兼容原版与 Sodium）及跨 MC 版本的维护责任由管线作者配套的数据模块自行保证，框架核心不包揽无底洞式的内部抽象。
4. **原则四：几何过滤/分流不上 Java CPU，复杂预处理只走 Native GPU RDG**
   - 明确**禁止**同时开启“Java CPU 侧几何预处理”与“Native GPU Pass 预处理”两条路径（一旦在 Java CPU 侧做索引拆分或顶点重排拷贝，又得额外分配新堆外缓冲传给 Native，直接退回 `73b5604` 的二次复制泥潭，且 CPU/GPU 两套逻辑极易在 NaN、退化面、排序边界上产生双端语义漂移）。
   - 除 MC 26.4 原版构网期的 `SOLID` 32B 面头原地计数排序（零额外内存、不改字典）外，**初期几何一律 100% 纯零复制直通**（直接承受未重排层的背面 VS 开销以验证架构）；后续需要按数据源补偿背面剔除或做不透明/镂空同区间材质拆分时，**唯一允许的场所是在 Native RDG 前端按数据源插入 GPU Compute Pass**（例如针对原版插入，针对已做好分段剔除的 Sodium 则跳过；半透明层则固定收敛为受控的折射流体与透明表面两阶段，禁止任意拆多队列破坏前后遮挡序）。

```mermaid
flowchart TD
    subgraph GameSources["MC 26.4 游戏内原生数据源 (零二次复制)"]
        V_SRC["原版地形 UberGpuBuffer (多 Heap)\n刚体 ModelFastTrack 实例流 / 动态 StagedVertexBuffer + FRAPI"]
        S_SRC["Sodium Region Arena Buffer\n(原生 7 朝向分段 + MultiDraw baseVertex)"]
        M_SRC["第三方未知 Mod 绘制\n(标准 RenderPearl RenderPass)"]
    end

    subgraph JavaAdapters["Java 可插拔数据与适配层"]
        V_ADP["VanillaAdapter\nSOLID 32B 面头原地 7 桶重排\n面头末尾 8B (b.zw) 原位写 MaterialID/纯净 AO\n按管线模式动态联动原版 OIT 开关"]
        S_ADP["SodiumAdapter\n直接桥接 7 朝向分段与包围盒\n1:1 旁路 Tag 流 + 剥离顶点色假阴影"]
        G_FBK["Generic RHI Fallback\n录制黑盒闭包 + 自动推断域与时域策略"]
        OPT_EXT["可选/用户扩展数据提供器\n连续转码 PBR 伴生图集 | 渲染帧部件历史矩阵 | 扩展视锥阴影提取"]
    end

    subgraph BridgeABI["Java -> Native 统一场景与材质契约"]
        DOMAINS["五大渲染域 (World Lit / World VFX / World UI / ViewModel / Screen GUI)\n+ 2-bit TemporalPolicy (STABLE / REACTIVE / POST_TEMPORAL)"]
        SEM_PKT["Semantic Draw 语义材质包\n(相机旋转解耦 + 内联 Glint/Dissolve 槽位 + 贴图/AlphaMode/AABB)"]
        OPQ_CLS["Opaque Draw Closure 黑盒闭包\n(保留自带 PSO + 线性化/Reactive 双变体惰性派生 + Projection 安全重定向)"]
        MAT_SYS["四层覆盖标准表面原型 -> 类 Unity Shader/Material\n(独立物种批次 PSO + 地形/图集合批 GPU MaterialTable)"]
    end

    subgraph NativePipeline["Native 数据驱动渲染管线 (遵循 CommandTape 真实因果序)"]
        STAGE1["1. Pre-World 前置资源更新\n(Lightmap / animate_sprite 动态帧 / 前置离屏 RTT)"]
        GPU_PREP["可选数据源 GPU Compute 预处理\n(按需面剔除 / 不透明同区间跨 ShaderID 索引分流 / Hi-Z)"]
        STAGE2["2. WorldRenderer RDG\nShadow -> G-Buffer/Lit -> World VFX (+ R8 Reactive) & 贴深线框 -> TAA/DLSS -> 无深 World UI & ViewModel"]
        STAGE3["3. Post-World 帧尾提交\n(uploadTerrainBuffers Staging->Uber 拷贝 / 机制类 PostChain / Screen GUI)"]
    end

    V_SRC --> V_ADP
    S_SRC --> S_ADP
    M_SRC --> G_FBK
    V_ADP --> DOMAINS
    S_ADP --> DOMAINS
    G_FBK --> DOMAINS
    OPT_EXT --> BridgeABI
    DOMAINS --> SEM_PKT
    DOMAINS --> OPQ_CLS
    SEM_PKT --> STAGE2
    OPQ_CLS --> STAGE2
    MAT_SYS --> STAGE2
    STAGE1 --> GPU_PREP --> STAGE2 --> STAGE3
```

---

## 3. 标签体系演进：为什么区分粗细两级标签、五大渲染域与双轨绘制契约

### 3.1 区分“粗粒度标签”与“细粒度标签”的根本收益

这一设计直接源于 **Minecraft 的区块合批物理特性** 与 **零复制 + 优雅降级原则** 的结合：

1. **粗粒度标签（Draw / 批次 / 渲染域级标签）**
   - **作用**：给“一次绘制调用”或“一段 Buffer 区间”标记所属渲染阶段与行为契约。
   - **核心好处**：
     - **100% 零拷贝、零顶点侵入**：完全不触碰游戏产出的顶点字节，仅在捕获绘制时记录所引用的原生 `GpuBuffer` 切片与粗标签；
     - **天然兜底整个 Mod 生态**：哪怕是完全未知的第三方 Mod 自定义绘制，也能自动根据其提交时机与状态获得粗标签，进入正确的合成阶段而不丢失画面。
   - **物理局限**：普通引擎里水面、树叶、岩石各自是独立的 Mesh + Material DrawCall，粗标签已足够；**但 MC（以及 Sodium）为了压低 DrawCall，会将整个 `16×16×16` 子区块内的所有方块全部拍进同一个 Buffer、合进同一次 Draw 里**。例如：
     - 同一次 `TRANSLUCENT` 绘制中，第 0 个面是**水**（需要程序化水波法线与屏幕空间反射/折射），第 1 个面是**染色玻璃**（必须平整透明、严禁带水波）；
     - 同一次 `SOLID` 绘制中，既有普通石头，又有需随风摆动的**树叶**、需自发光的**萤石**、高金属度的**铁块**。
     仅靠粗标签，Shader 面对统一的 `(坐标, 颜色, UV, 光照)` 根本无法区分同一个区块内哪个三角形是水、哪个是玻璃。
2. **细粒度标签（Per-Quad / Per-Vertex 图元级材质标签）走“面头对齐留白原位写入”或“旁路流（Sidecar Buffer）”**
   - 若强行改变既有顶点步长，就必然要做 CPU 二次拷贝（违背零复制原则），且未知 Mod 提供不了细标签就会直接崩溃。
   - 将粗细拆开后：**原版有效顶点字段与步长一字节不改、不拷**；细标签在原版地形下直接利用 `32B` 面头末尾天然未使用的 `8B` 对齐留白（`b.zw`）原位携带，在无留白的紧凑格式（如 Sodium 20B 顶点）下则由数据层生成一块极小的**旁路 GPU Buffer**（如 `uint16 materialId`）挂在绘制描述符上：
     - 基础状态或未知 Mod 绘制只有粗标签 → 管线照常跑通 HDR、OIT、后处理，默认 `MaterialID = 0` 回退至标准着色；
     - 携带了原位或旁路细标签的地形/图集合批绘制 → 管线内的水波反射、树叶摇摆、自发光与逐方块 PBR 属性自动精准生效。

### 3.2 五大标准渲染域（消灭半降级组合爆炸与空间混用）

如果把标签设计成零散的可选属性布尔开关（“有无运动矢量”、“有无法线”、“有无粗糙度”），管线在混合场景（同屏既有全套标签的地形、又有缺标签的第三方科技 Mod 机器）下会陷入 $2^K$ 种半残废状态（G-Buffer 缺字段死黑/过曝、TAA 鬼影）。

因此将粗标签的抽象范围提升为 **5 个契约完整的标准渲染域（Render Domains）**：

1. **`World Lit`（世界受光表面域）**
   - **范围**：地形（Solid / Cutout / Translucent）、标准实体、方块实体、受光粒子。
   - **契约**：表面输入**永远完整同构**，不存在“缺字段”状态——细粒度标签只是一个 `MaterialID`（无细标签时固定为 `0` = 默认漫反射材质；地形法线/切线由 VS 解析推导；静态几何运动矢量由相机矩阵反算，动态实体由部件实例历史矩阵或 `REACTIVE` 兜底）。可完整进入 Shadow、G-Buffer 与主光照计算。
2. **`World VFX / Passthrough`（世界空间特效穿透域）**
   - **范围**：挖方块破坏裂纹（`crumbling`）、独立附魔流光（`pipeline/glint`）、`entity` 家族中的特效变体（`WIND` 风灵旋风、`SWIRL` 能量护盾、`BEAM` 光束）、信标光柱、闪电、天气雨雪、自发光粒子、以及**所有非白名单的未知第三方 Mod 3D 自定义 Shader 绘制**。
   - **契约**：位于 3D 世界空间内，参与主 `SceneDepth` 深度测试与场景雾，但**明确不强塞进 G-Buffer 伪造受光属性**，统一归入主场景光照合成之后、时域超分（TAA/DLSS）与 Tonemap 之前的线性 HDR Forward 合成层。
3. **`World UI / Gizmo`（世界内空间 UI 与辅助线域）**
   - **范围**：生物/玩家头顶名字牌（NameTag）、全息悬浮字（`TextDisplay`）、方块黑色瞄准选框线（Block Outline）、F3 碰撞箱与区块调试线框、小地图路径点光柱/图标。
   - **契约**：虽具有 3D 世界坐标，但本质是信息读取层——**严禁被体积雾遮蔽、严禁被景深（DoF）或动态模糊涂糊、也不应被激进的场景曝光压暗导致白字变灰**；内部按“是否强依赖与主 `SceneDepth` 做贴面遮挡测试”细分为两档时域执行点（详见 4.3 节），防止超分下方块选框线啃边闪烁。
4. **`ViewModel`（第一人称手持域）**
   - **范围**：第一人称手臂、手持武器/工具/火把/地图。
   - **契约（防空间错乱补丁）**：MC 第一人称手部采用独立的固定 ~70° FOV 投影矩阵且深度经过防穿墙压缩，与玩家（例如拉到 110° FOV 的）世界主相机**根本不在同一个三维投影空间**。**严禁**将 `ViewModel` 混同为普通 `World Lit` 实体塞进主世界 G-Buffer——否则延迟光照、SSAO、SSR、体积雾在用世界相机的 `InvViewProj` 反算 `SceneDepth` 时，会把玩家手里的剑反算成嵌在世界某处的畸形 3D 坐标（导致手上出现诡异的 SSAO 黑影、错误的世界点光源照明，甚至挡住身后的水面反射）。`ViewModel` 必须携带独立投影上下文单独受光合成，并完全排除在世界 SSAO/SSR 之外。
5. **`Screen GUI`（屏幕 2D 界面域）**
   - **范围**：HUD 快捷栏、准星、背包、聊天栏、主菜单。
   - **契约**：纯 2D 正交投影，完全独立于 3D 世界 RDG 与场景 Tonemap 之外（HDR 显示下直写独立透明 UI 图层做最终合成）。

### 3.3 双轨绘制数据结构：为什么必须拆开 `Semantic Draw` 与 `Opaque Draw Closure`

在顶层接口上，Java 向 Native 导出的绘制项不能混用同一种 RHI Draw 记录，必须按能否替换 Shader 严格一分为二：

- **第一轨：去 Shader 化的语义材质包（`Semantic Draw`，专供 `World Lit` 受管白名单）**
  - **原因实例（原版僵尸）**：MC 调 RenderPearl 画一只僵尸时，绑定的原版 `minecraft:rendertype_entity_cutout`（`entity.vsh + entity.fsh`）已经在片元着色器内部把“采僵尸贴图 `Sampler0` + 乘受伤闪红 `Sampler1` + 采 `Lightmap` `Sampler2` + 算原版头顶两个假方向光 + 混入原版线性雾”**全部算死并只输出单个成品 RGBA 颜色**。若不拆掉这层原版 Shader 外壳：
    1. 在太阳阴影 Pass（`ShadowCaster`）中无法切换太阳视角矩阵渲染深度；
    2. 在延迟 `GBuffer` Pass（或自定义 PBR 光照 Pass）中拿不到未受光、未加雾的纯净 Albedo、法线与粗糙度原料。
  - **导出结构与三项关键契约**：对我们认识其原版契约的受管管线（地形、`ModelFastTrack` 刚体实例、回退 `StagedVertexBuffer` 的标准 `entity_*` / `block` / `item` 等），Java 提取层扒掉原版 GLSL 外壳，还原为纯净原料包：
    `{ 顶点/实例布局枚举, VB/IB 或实例流切片, Albedo 贴图, Overlay 贴图, Lightmap, 矩阵/染色 UBO 或实例矩阵切片, 可选内联 Glint/Dissolve 语义槽位, AlphaMode (OPAQUE / ALPHA_CUTOUT / TRANSLUCENT), 批次/部件世界 AABB, 细标签来源 }`。
    1. **相机旋转空间解耦公式**：MC 26.4 中合批实体的 CPU 顶点已变换至未旋转的相机相对世界空间（$\mathbf{p}_{\text{world}} - \mathbf{c}$），`DynamicTransforms.ModelViewMat` 存的是主相机旋转矩阵 $R_{\text{view}}$；而部分直接提交的方块实体则将 $R_{\text{view}} \cdot M_{\text{model}}$ 放入 `ModelViewMat`。因此对消费 `DynamicTransforms` 的 `Semantic Draw`，Native 统一按 $M_{\text{world\_rel}} = R_{\text{view}}^{-1} \cdot \text{ModelViewMat}$（并叠加 `ModelOffset`）还原纯净相机相对世界坐标，确保切换太阳视角 `ShadowCaster` 时绝不混入主相机旋转。
    2. **MC 26.4 单遍内联流光（Inline Glint）与特殊表面保留**：核查 `entity.hlsli` 与 `RenderPipelines.java`，MC 26.4 中 90% 的附魔盔甲、手持/掉落附魔物品采用**单遍内联流光变体**（`SOLID_GLINT`、`CUTOUT_GLINT`、`CUTOUT_GLINT_SPECIAL`、`ARMOR_GLINT`，同次绘制同时绑定 `Sampler0` 与 `GlintSampler + TextureMat + GlintAlpha`），末影龙死亡采用 `DISSOLVING`（绑定 `DissolveMaskSampler`），蜘蛛/末影人发光眼采用 `EYES`。`Semantic Draw` 显式保留这些可选语义原料槽位（携带内联 `Glint` 时自动置 `TemporalPolicy = REACTIVE`），避免扒掉原版 Shader 后丢失附魔流光或产生时域糊影。
    3. **CSM 级联阴影零冗余提速**：显式带出 `AlphaMode` 与 `ModelFastTrack` 紧凑部件/批次 `AABB`，跑 3～4 级 CSM 时所有 `OPAQUE` 批次无需绑定纹理 Descriptor、直接共用单个无 PS 纯深度 PSO 连续绘制，并按每级阴影视锥提前剔除。
- **第二轨：黑盒 RHI 绘制闭包（`Opaque Draw Closure`，供 `World VFX` / `World UI` 及所有未知 Mod 自定义 Pipeline）**
  - **原因实例（未知魔法 Mod 法阵）**：某魔法 Mod 自写了非标 `magic_circle.vsh / .fsh`，在 VS 里用正弦波公式把平面网格扭成螺旋动画，还绑了它自己私有的 `uniform MagicParams { float waveSpeed; vec3 runeColor; }`。我们既不认识 `MagicParams`，也不能替换它的 VS（一换就会丢失正弦波顶点变形甚至因槽位不匹配崩溃）。
  - **导出结构与线性 HDR 色彩适配**：不拆壳，完整保留该 Mod 自带的编译后字节码、原始 UBO/Texture 绑定表与 Blend/Depth 状态。由于未知 Mod 的自定义 GLSL 均按原版 sRGB 伽马帧缓冲编写，当闭包在 **`World VFX` 线性 HDR（`RGBA16F`）宿主 Pass** 中重放时，由输出包装变体对 `Location 0` 的 `outColor.rgb` 自动执行 `srgb_to_linear` 解码（防止经管线末尾 Tonemap 后被二次伽马提亮发白）；而在 `POST_TEMPORAL` SDR/UI 层重放时则保持原始伽马输出。

---

## 4. 时域抗锯齿与超分闭环：排除出 TAA/DLSS 的代价分析与 `Reactive Mask` 方案

### 4.1 沙盘漏洞推演：挖方块裂纹与独立附魔流光的共面叠加真相

经核查 MC 26.4 `RenderPipelines.java` 源码，原版全线采用 **Reverse-Z（`CompareOp.GREATER_THAN_OR_EQUAL`）**，两类典型共面多遍叠加（Coplanar Multipass Overlay）的底层深度机制如下：
- **挖方块 1～10 级破坏裂纹（`RenderPipelines.crumbling`）**：因第一遍地形走 GPU `packed` 量化坐标解压，第二遍裂纹走 Java CPU `PoseStack` + `SheetedDecalTextureGenerator` 矩阵变换，两遍天然不可能比特级相等，故原版使用 **`CompareOp.GREATER_THAN_OR_EQUAL` + 硬件 `DepthBias(1.0F, 10.0F)`**（向相机方向微偏贴合）；
- **独立双遍附魔流光（`RenderPipelines.GLINT`，用于附魔箱子等方块实体及特殊 Mod）**：第一遍与第二遍消费同一套顶点缓冲与 `DynamicTransforms` UBO，第二遍作为 `World VFX` 严格依靠 **`CompareOp.EQUAL`** 叠加在第一遍表面上。

若此处设计不当，会立即触发两类严重故障：
1. **1 ULP 浮点深度失配**：对 `CompareOp.EQUAL` 的双遍绘制，若第一遍受光 Shader 使用预乘矩阵 `mul(ViewProj, worldPos)`，而第二遍透传原版 Shader 使用 `mul(ProjMat, mul(ModelViewMat, pos))`，浮点结合律舍入哪怕相差 1 个 ULP（$10^{-7}$），`EQUAL` 测试就会失败，附魔流光碎成满屏闪烁斑点。
2. **TAA / DLSS 亚像素抖动（Jitter）脱节**：若管线开启 TAA/DLSS 给受光相机加了 $\pm 0.5$ 像素抖动，而透传域的 `crumbling` 或 `GLINT` 仍读取无抖动的 `Projection` UBO，不仅 `EQUAL` 与窄 `DepthBias` 共面叠加全部错位破洞，未抖动的未知 Mod 物体还会在 TAA 解算去抖动时被反向每帧涂糊。

### 4.2 评估：能否把裂纹、附魔光、未知 3D 特效直接打标“排除出 TAA/DLSS（挪到时域解算后绘制）”？

经严谨评估，若强行将 **3D 贴面或空间穿插物体** 移至 TAA / DLSS 放大解算**之后**再画，必须承受以下 **4 项不可忽视的硬代价**：

1. **深度分辨率与抖动错位（共面直接暴毙）**：例如 DLSS 将 720p 抖动渲染画面超分重建为 1440p 稳定颜色图，但 DLSS/FSR **不会输出一张完美的去抖动 1440p 几何深度图**（只能对 720p 抖动深度做粗糙上采样）。用 1440p 不抖动相机去跟 720p 抖动上采样深度做测试，共面贴花会每隔一帧出现棋盘格破洞；普通穿插物体的遮挡交界处也会出现一圈每帧高频蠕动的锯齿光晕（Depth Halo）。
2. **半透明前后遮挡顺序倒挂**：若近处有一块进了 TAA 的染色玻璃或水面，玻璃**后面**有一个被挪到 TAA 之后画的 Mod 特效/粒子——若玻璃写了深度，后面的特效会被直接挡死消失；若玻璃没写深度，后画的特效又会直接叠在玻璃**前面**穿帮。
3. **自身彻底丧失抗锯齿**：在丝滑的 TAA/DLSS 背景衬托下，后画上去的 0xAA 3D 几何（如带细密网格的未知 Mod 机器、铁栅栏、粒子边缘）会满是刺眼的原始像素狗牙与闪烁。
4. **HDR 后处理管线分裂**：DLSS/FSR 位于线性 HDR 空间（Bloom 与 Tonemap 之前），将部分 3D 场景拆到超分之后会使泛光与曝光融合逻辑复杂化。

### 4.3 定稿方案：2-bit `TemporalPolicy` + 描述符级抖动重定向 + 按附件惰性派生 `R8` `Reactive Mask`

不需要发明额外复杂的标签系统，只需在粗标签上附带一个 **2-bit 时域策略属性（`TemporalPolicy`）**，且 **95% 以上由框架自动推断**：

1. **`STABLE`（正常参与 TAA/DLSS，`Reactive = 0`）**
   - **自动归属**：`World Lit` 中的静态地形 + 拿到了上一渲染帧变换矩阵的标准刚体实体（无内联动态流光）。
2. **`REACTIVE`（留在 TAA/DLSS 之前共享抖动投影与原生 `SceneDepth`，自动写 `Reactive Mask`）**
   - **自动归属**：
     - 整个 `World VFX` 域（`crumbling` 裂纹、独立 `GLINT`、粒子、天气、信标光柱，`World Lit` 中携带单遍内联 `Glint` 的附魔物品/盔甲）；
     - 没拿到历史矩阵的非刚体变形实体回退；
     - **所有未知第三方 Mod 的 3D 兜底绘制**（宁可当前帧少一点历史帧累积，也绝不产生拖影鬼影）；
     - 细粒度材质表 `MaterialID` 中标记了非零 `reactiveWeight` 的动态滚图方块（如下界传送门、流动岩浆）。
   - **共面、抖动隔离与 MRT 防冲突闭环机制**：
     - **矩阵顺序对齐与 `Projection` 描述符级安全重定向**：`World Lit` 与 `World VFX` 强制统一 `precise` 的 `View → Proj` 乘法顺序。**严禁原地篡改游戏 `Projection` `GpuBuffer` 内存**（一帧内背包 3D 小人、离屏 RTT、`ViewModel`、Screen GUI 均绑定名为 `"Projection"` 的 UBO，且 `POST_TEMPORAL` 阶段可能直接复用主世界无抖动的 `worldProjectionSlice`，原地改内存会连累后置 UI 一起抖动）；只能在 Native 绑定层**仅对处于抖动阶段且精确匹配当帧主世界 `worldProjectionSlice`（Buffer 句柄 + 偏移相等）的绑定槽，重定向至 Native 维护的 `JitteredProjection` 缓冲**。
     - **按宿主附件签名惰性派生 `VfxReactiveVariant`**：外部 Mod `RenderPipeline` 在编译期可能同时被用于其自身的单附件离屏 RTT、关闭 TAA 时的单附件 `SceneColor`、以及开启 TAA 时的双附件 `[RGBA16F, R8_UNORM]` MRT Pass。因此 `EntryPointWrapper` **绝不在主变体无条件写死 `Location 1`**（防止单附件 Pass 触发 Vulkan/D3D12 校验错误），而是像 `PixelLocalVariant` 一样按需生成配对的 **`VfxReactiveVariant`**（`Location 0` 线性化输出 + `Location 1` 写入掩码值：根据 `RenderPipeline.getColorTargetState()` 混合模式静态判定，叠加混合取颜色亮度 `max(r, max(g, b)) * a`、透明混合取 `outColor.a`、不透明取 `1.0`，宿主 Pass 对 Attachment 1 固定覆写 `BlendOp::Max`）。
3. **`POST_TEMPORAL`（不加相机抖动，排在 TAA/DLSS 超分放大至原生分辨率之后直画——严格区分主深度依赖）**
   - **无主深度依赖层直接归属**：**`Screen GUI`**，以及 `World UI / Gizmo` 中**不读取主 `SceneDepth`** 的 `SeeThrough`（穿墙名字牌/图标，无深度测试）和 `AlwaysOnTop`（调试 Gizmo，使用独立清零的原生分辨率 `GizmoDepth`），在超分后以原生 1440p/4K 分辨率直画最清晰锐利。
   - **紧贴主深度的几何线框（如方块黑色瞄准选框线 `Block Outline`）防啃边规则**：选框线紧贴方块棱边并开启主深度遮挡测试，若直接以 1440p 无抖动几何去测 720p 带抖动粗糙上采样的 `SceneDepth`，棱边会随每帧抖动相位发生周期性断线闪烁。因此依赖主深度的 `Block Outline` / 世界线框**要么留在时域前共享抖动与原生 `SceneDepth` 并输出满值 `Reactive = 1.0`**，**要么在 `POST_TEMPORAL` 的 `ResolveDepth` 阶段按当帧 `-JitterOffset` 逆向对齐 UV 并做 2×2 邻域保守深度上采样**。

---

## 5. MC 26.4 地形底层机制：两跳寻址、面头原位细标签、零拷贝原地 7 桶多级剔除与 VS 解析法线

### 5.1 MC 26.4 原版复合 `UberGpuBuffer` 的真实绘制机制（两跳查表与多 Heap 分桶）

基于 `native/shaders/vanilla/terrain/packed.hlsli`、`UberGpuBuffer.java` 与 `LevelRenderer.java` 核实的 MC 26.4 原版地形绘制事实：
- **多 Heap 动态分页与单次区块分配的复合内存结构**：原版 `UberGpuBuffer` 内部维护 `List<Pair<TlsfAllocator, UberGpuBufferHeap>>`（按需动态扩缩容出多块物理 `GpuBuffer`，`VanillaAdapter` 必须按物理 `GpuBuffer` 分批绑定 SRV）。单个子区块切片由两段变长结构拼接而成——前半段为 `N × 32B` 的 **Face Header 表**（`N` 为总 Quad 数），后半段为 `M × 128B` 的**去重后 Baked Quad 字典表**（`M <= N`，例如一面 256 块相同石头的墙有 256 个 32B Header，但字典可能只有 1 个 128B 项，`M/N` 比例随区块内容剧烈变化）。
- **两跳 Vertex Pulling 流程**：
  1. `UberGpuBuffer` 各物理 Heap **根本不绑进 IA 顶点槽**，而是作为 `Buffer<uint4> TerrainVertexBuffer`（SRV / StorageBuffer，每单位 16 字节）绑定在着色器资源槽上。
  2. **IA Slot 0 绑定的仅有 `PER_INSTANCE` 的“可见区块实例表”**（每个可见区块占 1 行 32B 实例），包含 `int3 ChunkPosition`、`float ChunkVisibility` 以及关键的 **`int2 BufferStartOffsets`**：
     - `BufferStartOffsets.x = byteOffset / 16`（前半段 `Face Header` 表的 16B 下标起点）；
     - `BufferStartOffsets.y = (byteOffset + N * 32) / 16`（后半段 `128B 去重字典` 的 16B 下标起点）。
  3. 所有区块在 `MultiDrawIndexedIndirect` 中的 `baseVertex` 均为 `0`（不透明层共用全局顺序 Quad 索引缓冲 `0,1,2,2,3,0, 4,5,6,6,7,4...`，半透明层在排序模式下使用该区块排序后的索引缓冲）。
  4. 进入 VS 后，对输入 `SV_VertexID` 计算面号 `q = vertex >> 2` 与角点号 `corner = vertex & 3`：
     - **第一跳**：读取 `BufferStartOffsets.x + q * 2` 处的两个 `uint4 (a, b)`，取出块内网格坐标 `a.x`、面染色 `a.y`、四角打包阴影亮度 `a.z`、四角打包光照 `a.w / b.x`、**去重字典索引 `bakedIndex = b.y`**，以及我们在 `b.zw` 原位写入的细粒度材质标签与纯净体素 AO；
     - **第二跳**：读取 `BufferStartOffsets.y + bakedIndex * 8 + corner * 2` 处的两个 `uint4`，取出局部模型顶点坐标与贴图 `UV`，与网格坐标相加得到世界相对位置。
- **半透明移动重排核验（无错位漏洞）**：玩家移动触发半透明重排序时，原版只重排半透明 Index Buffer，不改动 `UberGpuBuffer` 内的顶点排列。由于 `DrawIndexed` 送入 VS 的 `SV_VertexID` 就是重排后的索引值，`SV_VertexID >> 2` 依然严格指向同一个 `32B` Face Header，绝不错位。

### 5.2 面头原位细标签实锤（`b.zw` 8B 留白）与 Sodium 旁路细标签辨析

经核查 MC 26.4 `com.mojang.blaze3d.vertex.SectionBufferBuilder.addQuad` 源码与 Fabric Indigo 扩展实现，区分两套数据源的最优细粒度标签承载方式：

1. **MC 26.4 原版地形——利用 `32B` Face Header 末尾 `8B` 对齐留白（`b.zw`）原位零旁路存储（源码已实锤）**
   - **源码铁证**：`SectionBufferBuilder.addQuad` 调用 `this.buffer.reserve(32)` 后，仅写入 `+0L`（4B 网格坐标 `a.x`）、`+5L`（4B 面颜色 `a.y` 高 24 位，Indigo 扩展用 `+4L` 低 8 位）、`+8L`（4B 亮度 `a.z`）、`+12L`（8B 光照 `a.w / b.x`）与 `+20L`（4B 字典索引 `b.y`）；Indigo 的逐角点扩展颜色写入后半段 `128B` 字典每角点 `32B` 的 `attributes.y`。**因此面头末尾 `+24L .. +31L`（整整 8 字节 = `b.z` 与 `b.w` 两个 `uint32`）在原版与 FRAPI/Indigo 下 100% 是未使用的 16B Texel 对齐留白！**
   - **零旁路兑现**：
     - 彻底省去原版地形的任何外部 `TagArena` 旁路 GPU Buffer、省去区块释放碎片管理、也无需扩展 `ChunkSectionInfo` 实例步长；
     - 在 `SectionBufferBuilder.addQuad` 中直接向 `+24L`（`b.z`）写入 `uint16 MaterialID` + `uint16` 面级标志位（如当前 `quad.materialInfo().sprite()` 是否拥有伴生 `_n / _s` PBR 贴图的 `hasPbrNormal / hasPbrSpecular` 位），向 `+28L`（`b.w`）写入剥离原版轴向假方向光后的**纯净四角体素 AO**（对未命中特殊材质的面显式写入 `0L` 清零，防止 `ByteBufferBuilder` 复用池残留脏字节）；
     - VS 第一跳 `uint4 b = TerrainVertexBuffer.Load(face + 1)` **本来就已经将 `b.z` 与 `b.w` 读入寄存器**——零额外显存、零额外绑定槽、零额外内存带宽，且天然兼容含水楼梯与 Continuity 单方块跨层吐多面。
2. **Sodium 地形与紧凑逐顶点几何——旁路缓冲（IA 双 VB 或对齐 SRV）完全可行**
   - **Sodium 地形为何可行**：Sodium 的 20B 紧凑顶点无空闲字节，但其发 `MultiDraw` 时**每条子命令均填有真实的 `baseVertex`（切片在 Region Arena 中的起始顶点号）与 `count`**。可按相同 `vertexIndex`（或 `vertexIndex >> 2` 的 SRV）镜像维护紧凑旁路标签缓冲，同 Arena 内不同渲染层的区间互不干扰。
   - **IA 双 VB 的两项固有小代价**：① IA `PER_VERTEX` 步进无法每 4 个顶点走 1 步，每 Quad 需重复 4 份标签（若走 `(baseVertex + SV_VertexID) >> 2` 读 `ByteAddressBuffer` SRV 则每 Quad 仅存 1 份 `uint16`）；② 无细标签绘制若绑 Dummy VB 设 `stride = 0`，Vulkan 需 `VK_EXT_vertex_input_dynamic_state` / `vkCmdBindVertexBuffers2` 支持。

### 5.3 纯 MC 26.4 零拷贝“原地 32B 面头 7 桶重排”、跨后端 MDI 铁律与四级剔除

既不分配第二块几何缓冲、不架空原版 `UberGpuBuffer`，又能在纯原版 26.4 下拿回完整多级剔除性能的关键设计：

1. **为什么 26.4 原版 `SOLID` 层可以零成本原地重排**：
   - 前半段 `N` 个 `32B` Face Header（含原位写入的 `b.zw`）是彼此独立的定长记录，且各自通过绝对整数下标 `b.y` 指向后半段 `128B` 去重字典。
   - `VanillaAdapter` 在 `SectionCompiler` 产出缓冲进入 `StagingBuffer` 前，直接对 `SOLID` 层前半段的 `N` 个 `32B` 面头按 **7 个朝向桶（`+X, -X, +Y, -Y, +Z, -Z, Other`）做一次原地计数重排**，并在该 Section 元数据上记下 **紧凑子区块 AABB（`minXYZ, maxXYZ`）** 与 **7 个桶各自的 `(startQuad, quadCount)`**。
   - **零副作用与跨后端 MDI `firstInstance` 铁律**：
     - 后半段 `128B` 字典一字节不动、总字节长度一字节不变，照常走原版 `StagingBuffer → UberGpuBuffer` 上传；若有其它 Mod 按整块 `0..N` 绘制该 `SOLID` 区块，因不透明层有硬件深度测试与绘制序无关，画面 100% 合法。
     - 当渲染器剔除掉背对相机的 3 个轴向桶后，单个可见子区块的剩余 4 个桶在 `[0..N)` 中会形成 **1～4 段不连续的可见区间 `[startQuad, startQuad + count)`**。为每段连续可见区间发射 1 条 `DrawIndexedIndirect`（`firstIndex = startQuad * 6, indexCount = count * 6, baseVertex = 0, firstInstance = sectionInfoIndex, instanceCount = 1`），共用同一个 `ChunkSectionInfo` 实例，连 `BufferStartOffsets` 都无需改动。
     - **跨后端硬约束**：所有区块级参数必须全部通过 **IA Slot 0 `PER_INSTANCE` 顶点属性**输入 VS，**严禁在 MDI 地形 VS 中读取 `SV_InstanceID`**（D3D12 的 `SV_InstanceID` 恒从 0 起算、不包含 `StartInstanceLocation`，而 Vulkan `gl_InstanceIndex` 包含 `firstInstance`；唯独 IA `PER_INSTANCE` 属性拉取在双后端原生一致）。
2. **与 Sodium 天然同构汇聚**：
   - 安装 Sodium 时，原版构网钩子不激活；而 Sodium 自身的 `ChunkBuilderMeshingTask` 本来就已经把每个子区块按同样的 7 个 `ModelQuadFacing` 朝向桶分段并算好了紧凑包围盒。
   - 两套适配器向上交付**完全同构的多级剔除元数据**，在 Native 侧统一执行四级剔除流水线：
     1. **第 1 级**：区块级连通遮挡图剔除（原版 `SectionOcclusionGraph` / Sodium `OcclusionCuller`）；
     2. **第 2 级**：子区块紧凑 AABB 视锥剔除（例如仅底部有一层雪/地毯的子区块高度仅 `1/16` 格，大幅剔除视锥边缘半空区块）；
     3. **第 3 级**：7 朝向背面桶剔除（根据相机与子区块相对方位跳过背向轴向段，直接省去约 45% 的背面 VS 调用）；
     4. **第 4 级（管线可选）**：Native RDG 内的 GPU Hi-Z 层级深度遮挡剔除（以及针对不透明/镂空同区间混排材质的 GPU Compute 索引分流）。

### 5.4 地形无显式法线与烘焙假方向光问题：VS 双对角线解析 TBN、十字植物修正与纯净 AO 剥离

MC 26.4 原版地形不存储顶点法线（原版靠烘焙在 `a.z` 中的轴向阴影系数模拟立体感）。若依赖 PS 的屏幕空间偏导 `ddx(pos) × ddy(pos)`，既无法在无 PS 的 Shadow Depth Pass VS 阶段做沿法线偏移（Normal Offset Bias 防阴影条纹），又会在方块边缘产生 1 像素法线断裂锯齿并在远处 Mipmap 下闪烁。

**零修改顶点步长的 VS 解析推导与光照解耦方案**：
1. **双对角线叉乘 + `safeNormalize`（彻底防退化三角形 `NaN` 污染 HDR Bloom）**：
   - 无论原版 26.4（从同一 128B 字典块 `quadBase = BufferStartOffsets.y + b.y * 8` 读出四角点，GPU L1 Cache 命中率近 100%）还是 Sodium（经 SRV 读 `baseVertex + (SV_VertexID & ~3) + {0..3}`），均不可仅用前三点 `cross(p1 - p0, p2 - p0)`——因为**流动水/岩浆边角高度缩至 0 时，或斜坡/微缩方块 Mod 将三角形退化塞入 `QUADS` 时，常出现 `p0 == p1` 或前三点共线**，导致叉乘为零向量、`normalize` 产出 `NaN` 并在 HDR Bloom 降采样中扩散为全屏黑框。
   - **正解**：统一采用四边形**双对角线叉乘** $\mathbf{n}_{\text{raw}} = (\mathbf{p}_2 - \mathbf{p}_0) \times (\mathbf{p}_3 - \mathbf{p}_1)$（任意相邻两角点重合退化为三角形时，双对角线依然严格等于该有效三角形的非零边向量叉乘），并强制经过 `lenSq > 1e-12 ? n * rsqrt(lenSq) : float3(0, 1, 0)` 安全归一化，再结合 UV 边向量推导切线空间 TBN（纯色退化 UV 取正交参考轴兜底）。
2. **十字交叉植物（`foliage_cross`）法线朝上混合（消除“阴阳折纸”伪影）**：
   - 草丛、蕨类、花朵、树苗由两片 90° 垂直正交平面组成，若直接使用硬面几何法线计算方向光与阴影偏移，会导致同一丛草裂成“一片惨亮、一片死黑”。当 `MaterialTable` 标记表面原型为 `foliage_cross`（或 `upwardNormalWeight > 0`）时，VS 自动将着色法线向世界朝上 `(0, 1, 0)` 插值混合并配合次表面透射（SSS）。
3. **剥离原版轴向假方向光（`1.0 / 0.8 / 0.6 / 0.5`），保留纯净角落体素 AO**：
   - 原版构网在 `a.z` 中混乘了“轴向假方向光（顶 1.0、南北 0.8、东西 0.6、底 0.5）”与“角落体素平滑 AO”；Sodium 更是将 `Color × 假方向光 × AO` 直接乘进了 20B 顶点的 `ABGR8` 颜色中。若受光管线直接消费，方块侧面与底面在叠加真实光照和 SSAO 后会双重变黑。
   - 原版路径保留 `a.z` 供原版管线使用，受光管线直接读取 `b.w` 原位存储的**纯净无方向光体素 AO**（或按解析面法线除以原版轴向阴影系数反解）；`SodiumAdapter` 同步在构网钩子或解码前端剥离轴向假阴影系数。

---

## 6. 类 Unity SRP 的 `Shader + Material` 体系与四层标准材质原型库

### 6.1 模仿 Unity Material 的上层资产模型与底层双路径 GPU 兑现

将材质系统对齐 Unity SRP（URP / HDRP）的 **`Shader（多 LightMode Pass）+ Material（属性实例球）`** 直觉模型，同时针对 MC 合批特性做底层双路径兑现：

1. **上层资产定义（100% 类 Unity Material 体验）**
   - **`Shader`**：定义材质属性 Schema（如 `roughness`、`metallic`、`emission`、`porosity`、`subsurface`、`upwardNormalWeight`、`windStrength`、`reactiveWeight`）以及多个命名 `Pass`（LightMode，例如 `"ShadowCaster"`、`"DepthOnly"`、`"GBuffer"`、`"ForwardLit"`）。
   - **`Material`（`.mat.json`）**：像在 Unity 中创建材质球一样实例化具体属性值（如 `oak_leaves.mat`、`iron_block.mat`、`water.mat`），并通过选择器（方块/实体注册名、`#minecraft:leaves` 等原生 `BlockTags`、`FluidState`、`lightEmission > 0` 等条件）绑定到游戏对象（未命中规则的对象自动落入 `DefaultLit.mat`）。
2. **底层 GPU 双路径执行（对资产与管线作者透明）**
   - **路径 A：独立贴图物种实体批次（等同 Unity SRP Batcher）**
     - 按独立物种贴图（如 `zombie.png`、`creeper.png`）分批的实体 `Semantic Draw`，直接读取其绑定的 `Material`：管线跑到 `"ShadowCaster"` Pass 就绑定该 Material 所属 Shader 的 `ShadowCaster` PSO，跑到 `"GBuffer"` Pass 就绑定其 `GBuffer` PSO + `PerMaterial` 参数常量块。
     - **共享图集动态批次边界**：掉落物（`ItemEntity`）、移动活塞、`BlockDisplay`、箱子/告示牌（`Sheets`）等共用主方块图集合批在同一次 DrawCall 内的动态几何（地上同时掉落铁块、萤石与树叶也合在同 1 次绘制），**不可**按“单 Draw 批次绑单 Material 常量块”一锅端，而通过 `ModelFastTrack` 实例/旁路 `uint16 MaterialID` 查同一张 GPU `g_Materials` 表或走伴生 PBR 图集。
   - **路径 B：地形合批区块（等同 Unity 6 GPU Resident Material Table）**
     - **严禁**为了同一区块内的不同方块材质球在 CPU 上把区块切碎成几十次 DrawCall 频繁切 PSO。
     - **同 `Shader` 族参数查表**：只要方块材质球指向同一个地形 `Shader`（例如不透明方块均使用 `Luciora/TerrainLit`，仅粗糙度、金属度、发光、风摆参数不同），引擎在初始化期自动把所有地形材质球的参数打包进一张 GPU `StructuredBuffer<TerrainMaterialData> g_Materials` 大表，并在进存档/重载时将全部 `BlockState` 预编译为一张紧凑的一维数组 `BlockStateId → uint16 MaterialID`（区块构网期 `O(1)` 数组下标直查，零哈希查找开销）。地形 Shader 在 VS/PS 中直接 `g_Materials[materialId]` 取参——**1 次 Multidraw 画完全图所有区块，同时拥有逐方块的独立 Unity Material 属性**。
     - **纹素级伴生 PBR 图集与方块级 `MaterialTable` 融合规则**：当资源包同时提供部分方块的 `_n / _s` PBR 贴图时，Shader 依据面头 `b.z`（或 Sprite 元数据）中的 **`hasPbrNormal / hasPbrSpecular` 标志位**精确融合——该位为 `1` 时粗糙度/金属度/孔隙度/纹素自发光取自伴生图集（保留工作台、镶金黑石等单面多材质细节），为 `0` 时自动回退读取 `g_Materials[materialId]`（区分“贴图真 0 值”与“未配 PBR 贴图”）；而方块级风摆、表面原型、`reactiveWeight` 始终由 `g_Materials[materialId]` 驱动。
     - **跨 `Shader` 族分流的透明序边界**：对**不透明 / Cutout 层**，有硬件深度测试保障与绘制序无关，可由 Native RDG 前端的 GPU Compute Pass 按 `ShaderID` 安全拆分为多条 Indirect Draw 队列分别绑定不同 PSO；但对**半透明（`TRANSLUCENT`）层**，若任意拆分为多条队列（如把 `玻璃 A → 水面 → 玻璃 B` 拆成先画全部水再画全部玻璃），会直接破坏前后混合与屏幕空间水底折射顺序。因此半透明层固定收敛为 **`Refractive Fluid`（折射流体层，折射采样时对比 `SceneDepth` 拒止水面前的前景玻璃伪折射）+ `Translucent Surface`（OIT / 排序透明表面层）** 两级受控阶段，不开放任意多自定义半透明队列拆分。

### 6.2 标准表面原型解耦与四层优先级材质库（配一次、跨所有管线通用）

传统 OptiFine / Iris 生态最大的痛点是每个光影作者都得手写几千行 `block.properties` 魔法数字映射，玩家装个新 Mod 就没材质效果，换个光影包又得重配。为此建立**“标准表面原型解耦 + 四层覆盖栈 + 智能预填模板导出”**体系：

- **关键架构解耦（避免内置材质库与某条特定管线绑死）**：
  内置库与用户配置的 Mod 模板存储的是**与单一管线解耦的“客观标准物理/语义原型（Standard Surface Archetype）”**（例如：`archetype = metal / foliage_leaves / foliage_cross / water / glass / stone / emissive` + 标准基础参数 `roughness / metallic / emission / subsurface / windType`）：
  - **写实 PBR 管线**：直接读取这些标准物理参数编译进自身的 `MaterialTable`；
  - **风格化 / 卡通渲染管线**（其私有参数可能是 `toonRampId`、`rimLightWidth`）：将 `metal`、`foliage_leaves` 等标准原型映射到自身的卡通材质球上，同时允许管线包按需叠加管线私有扩展字段覆盖。
  - **收益**：玩家或官方配好的 Mod 材质库**配一次即可在所有渲染管线间通用**，管线作者也无需从零手抄全网方块列表。

- **四层优先级覆盖栈（由低到高）**：
  1. **第 1 层：MC 原生属性启发式自动兜底（零配置开箱可用）**
     即使面对从未配置过的冷门 Mod 方块，MC 26.4 每个 `BlockState` 原生自带 **`BlockTags`**（`#minecraft:leaves`、`#c:glass_blocks`、`#c:ores` 等）、**`lightEmission`**（0～15 发光度）、`FluidState`、以及极具辨识度的 **`SoundType`（敲击音效：`METAL` 金属、`GLASS` 玻璃、`AMETHYST` 水晶、`WOOD` 木头、`WET_GRASS` 水草、`WOOL` 羊毛、`SLIME` 黏液）**。引擎仅凭原生属性即可自动为未知 Mod 的金属块赋高金属度、发光块赋自发光、树叶开启风摆。
  2. **第 2 层：Luciora 官方内置材质库**
     随模组内置原版全量方块/实体的精细材质参数，以及主流热门 Mod（如机械动力 Create、Biomes O' Plenty、农夫乐事等）的预设包。
  3. **第 3 层：第三方 Mod / 资源包 / 管线包随包覆盖**
     任何 Mod 作者均可在自身 JAR 的 `assets/<modid>/luciora/materials/` 下附带材质 JSON 实现原生支持；资源包与管线包亦可按风格覆盖。
  4. **第 4 层：用户本地配置覆盖与一键智能模板导出（最高优先级）**
     提供导出工具扫描指定 `<modid>` 下的全部方块/实体，结合第 1 层启发式规则**自动预填好约 80% 的推荐初值**并附带原生标签注释，生成至 `config/luciora/materials/<modid>.json`；玩家或整合包作者只需微调剩余 20% 特殊方块，重载即可生效。

---

## 7. 扩展数据源与运行时生命周期：动态实体历史矩阵、伴生 PBR 图集、原版 OIT 动态联动与真实因果时间线

### 7.1 动态实体运动矢量（依托 `ModelFastTrack` 按渲染帧缓存，严禁混用 20 TPS 逻辑坐标）

- **频闪陷阱规避**：无历史矩阵会使移动生物与挥剑在 TAA / DLSS / FSR 下严重拖影；且**严禁直接使用 MC `Entity` 自带的 `xo / yo / zo` 坐标**——那是 20 TPS 的逻辑 Tick 坐标，在 120 FPS 下每 6 个渲染帧才跳变一次，直接算速度矢量会导致画面出现明显的 20Hz 残影频闪。
- **两档渲染帧（Render Frame）插值矩阵追踪**：
  - **刚体部件级（`ModelFastTrack` 主路径，精确还原四肢与挥剑）**：`ModelFastTrack` 本就按独立 `ModelPart` 录制当前帧局部网格到相机相对空间的实例 `Pose`；在提取层为实体分配稳定 `renderEntityId`，按 `(renderEntityId, partKey)` 缓存每个部件**上一渲染帧插值后**的世界 `PrevPose` 随实例流传入 VS，零误差算出迈腿、转头、挥剑的逐像素 Motion Vector（首帧刚出现或瞬移超阈值时自动复位为当前帧矩阵防拉丝）。
  - **非刚体回退（`StagedVertexBuffer` 路径）**：无法进入刚体实例快轨的第三方柔体/自定义顶点变形动画 Mod，因顶点已在 CPU 合批拍扁，自动回退标记 `TemporalPolicy = REACTIVE` 写入 `Reactive Mask`，确保零鬼影。

### 7.2 社区 PBR 资源包（LabPBR / OldPBR）连续化转码伴生图集加载

- **原版现状**：Java 版原版 MC 完全没有 PBR 资源包加载逻辑，`SpriteLoader` 只加载 `stone.png` 拼入主 `blocks` 图集，对同目录下的 `stone_n.png`（法线+Direct AO+高度）与 `stone_s.png`（光滑度+F0/金属 ID+孔隙度/SSS+自发光）视而不见。
- **按需构建与加载期连续化转码（严禁原样直传 Box Mipmap）**：
  1. Java 数据层在资源重载、`SpriteLoader` 确定主图集所有 `TextureAtlasSprite` 的排版坐标后介入扫描；**若当前资源包中一张 `_n` / `_s` 贴图都没有**，不创建任何伴生纹理，**零显存开销**。
  2. **为什么严禁把原始 LabPBR `_s / _n` PNG 原封不动送入 GPU 双线性过滤与普通颜色 Mipmap**：
     - LabPBR 1.3 中，`_s.g` 在 `0..229` 为连续 F0，而在 **`230..255` 断崖跳变为离散金属材质编号（230=铁、231=金…）**；`_s.a` 在 `0..254` 为自发光强度，而 **`255` 被定义为“完全不发光（0）”哨兵值**；`_n.b` 存的是 **PBR Direct AO 而非 $n_z$**（$n_z = \sqrt{1 - n_x^2 - n_y^2}$）。若直接做硬件双线性插值或普通 RGBA Box Filter Mipmap，金属边缘会插值出伪折射率或错误金属种类，`255` 不发光像素与微发光像素平均会爆出明亮的发光白边 Halo！
  3. **转码与排版契约**：
     - 在图集构建期将 LabPBR / OldPBR **转码为引擎内部连续线性的物理纹理通道格式**（如将 `_s.a == 255` 翻转为 `emissive = 0`、将离散金属 ID 解码为连续金属度/反射率，按主 Sprite `(width, height)` 支持跨分辨率重采样对齐），并使用**法线向量重归一化（保留 Direct AO / Height 独立滤波）与连续物理量降采样**生成 Mipmap；
     - 伴生动态流体/火焰贴图**独立解析其自身 `.mcmeta` 帧序**接入 GPU 动态帧更新（若主贴图为动态而伴生图无 `.mcmeta` 为静态帧，则不挂动态更新，防止采样越界）；
     - 伴生图集与主图集 UV 1:1 完全重合，顶点零改动，配合 `hasPbrNormal / hasPbrSpecular` 位精准采样。

### 7.3 提取边界“去原版管线化（De-pipelining）”——按管线模式动态联动原版 OIT 开关

- **问题根源与一刀切伪装 `false` 的副作用**：MC 26.4 开启 `Improved Transparency` 时，`LevelRenderer` 每帧对半透明几何重放 3 遍回调（`DEPTH_BOUNDS → TRANSMITTANCE → ACCUMULATE`）；但核查 `RenderTypeFeatureRenderer.java:103` 可知，当 `useImprovedTransparency == true` 时，MC **完全省去了每帧对所有半透明动态网格的 CPU `VertexSorting` 距离排序以及后台区块半透明重排重传开销**。若在 Luciora 管线自身使用 GPU OIT 时仍一刀切对游戏伪装 `false`，会白白把重度 CPU 排序与索引重传负担背回来。
- **动态联动根治契约**：
  - 当激活的 Luciora `WorldRenderer` 采用 **排序混合（Sorted Alpha-Blend）** 时：令 MC 侧看到的 `Improved Transparency` 为 `false`，由 MC 提供距离排序后的单遍半透明几何与 `WaterMask`；
  - 当激活的 Luciora `WorldRenderer` 采用 **GPU OIT（如 Native Tiled OIT）** 时：保持 `Improved Transparency` 为 `true`（彻底免除 CPU 距离排序与后台区块重排），仅在 `LevelRenderer.executeOit` 采集入口短路后 2 遍重复回调，**每帧同样只采集 1 遍干净的半透明几何数据**（唯有绑定了真实 `SubpassInput` 的未知自定义 OIT Mod 才保留多阶段重放）。
- **原版 `PostChain` 区分对待**：属于游戏玩法机制的后处理（如发光箭/旁观者轮廓 `minecraft:entity_outline`、蜘蛛/苦力怕附身视角滤镜、界面背景模糊 `minecraft:blur`）保留或作为命名输入交由管线合成；纯画质混合后处理由自定义管线接管。

### 7.4 遵循 `CommandTape` 的真实单帧因果时间线、跨帧安全、PSO 异步预编译与热切换重初始化

1. **真实单帧三段因果时间线（严禁将帧尾地形 `CopyBuffer` 提前至 `Pre-World`）**
   - 核查 MC 26.4 `LevelRenderer.renderLevel` 源码，原版在单帧内的真实执行顺序为：
     - **阶段 ① `Pre-World 前置资源更新`**：昼夜 `Lightmap` 更新、`animate_sprite` 动态贴图更新、前置离屏 RTT；
     - **阶段 ② `WorldRenderer RDG`**：导入阶段 ① 最新资源状态，内部按五大渲染域（Shadow → Lit → VFX → TAA/DLSS → World UI / ViewModel）重排执行（消费当帧 `prepareChunkRenders*` 锁定的当前 `UberGpuBuffer` 切片偏移）；
     - **阶段 ③ `Post-World 帧尾更新与 Screen GUI`**：**世界绘制完成后**，原版才调用 `compileSections` 与 `uploadTerrainBuffersToGpu()`（在 `UberGpuBuffer.uploadStagedAllocations` 中**先 `freeAllocation` 释放旧区块区间、立即原地复用偏移分配新区间并录制 `StagingBuffer → UberGpuBuffer` 的 `CopyBuffer`**），随后执行 `PostChain` 与 `Screen GUI`。
   - **因果铁律**：阶段 ③ 的地形 `CopyBuffer` **必须严格保留在当帧 `WorldRenderer RDG` 之后录制入图**！若将其错误提升至阶段 ① `Pre-World`，会直接覆写当帧阶段 ② 正在按旧偏移读取的区块数据，引发必现的顶点越界拉丝。对单帧内被某 Mod 反复“写 A → 画 1 → 覆写 B → 画 2”复用的动态纹理，按 `CommandTape` 写后读版本边界保持因果序。
2. **跨帧并发读写保护**
   - **CPU 映射动态缓冲**（`MappableRingBuffer` / 原版 `StagingBuffer.PersistentlyMapped` / `StagedVertexBuffer`）：沿用 Fence 轮转副本避免 CPU 覆写在途帧数据。
   - **GPU 驻留大池**（`UberGpuBuffer` 各 Heap / Sodium Arena）：其更新均为按帧因果顺序排在当帧 `WorldRenderer RDG` 之后的 GPU `CopyBuffer` 命令，RDG 管线屏障天然保证当帧 Draw 读完后才执行覆盖拷贝；整块空闲 Heap 被 `UberGpuBuffer` 关闭销毁时，经会话退役队列随在飞 `FrameSlot` Fence 安全延迟释放。
3. **有界 PSO 启动期后台多线程异步编译 + 缓存**
   - 受管顶点布局（`VanillaPacked` 与 `SodiumCompact` 同次运行互斥，加 `ModelFastTrack` 刚体实例与 `Standard_Entity` 等少量固定格式）× 管线材质 Pass 组合有界确定；启动或加载管线时采用**后台多线程异步预编译 + 磁盘/驱动缓存**（二次启动直读缓存），并收敛光栅状态维度防止冷启动卡顿；未知 Mod 临时动态 Shader 走懒编译缓存兜底。
4. **管线热切换全量重初始化（消除按需生产的状态饥饿死锁）**
   - 若从不生成细标签/PBR 图集的极简管线在存档内热切换到重度 PBR 延迟管线，驻留在 `UberGpuBuffer` 的旧区块不会自动重编。鉴于切换管线属于低频操作，直接采用**全量重初始化策略**：触发 `levelRenderer.allChanged()`（等同 `F3+A`，异步重编全部区块补齐面头 `b.zw` 细标签与 7 桶重排）+ 按需触发纹理图集重载（等同 `F3+T` 补齐转码伴生 PBR 图集），免去复杂的增量状态握手协议。

---

## 8. 架构代价全面评估与真实游戏用例沙盘排雷总表

| 审视维度 / 真实游戏用例 | 潜在硬伤或架构代价 | 定稿应对方案与责任边界 |
| --- | --- | --- |
| **异构原生顶点布局** | 不做 CPU 转码，渲染器需同时支持 `VanillaPacked`、`SodiumCompact`、刚体实例与 `Standard_Entity` 等布局 | 严格分离 Shader 的 `GeometryDecode` 前端与 `MaterialShade` 后端；受管布局数量极少且原版/Sodium 互斥，启动期异步多线程预编译并落盘缓存。 |
| **纯原版未分桶层的背面顶点开销与多 Heap MDI** | `CUTOUT / TRANSLUCENT` 保持原序；`UberGpuBuffer` 含多块物理 Heap；D3D12 `SV_InstanceID` 不含 `StartInstanceLocation` | `SOLID` 层做 **32B 面头原地 7 桶重排**（零拷贝拿回 ~45% 背面剔除 + 紧凑 AABB）；按物理 `GpuBuffer` 分桶 MDI，全部区块属性走 IA `PER_INSTANCE` 拉取、禁用 MDI `SV_InstanceID`。 |
| **原版复合 `UberGpuBuffer` 细标签承载** | `N×32B + M×128B` 总字节与 Quad 数非线性，建外部旁路缓冲有分配与同步负担 | 经核实 `SectionBufferBuilder.addQuad` 末尾 `+24L..+31L`（`b.zw` 8B）为纯对齐留白，**直接原位写入 `MaterialID` + `hasPbr` 标志 + 纯净体素 AO**（未命中面清零），实现零旁路缓冲与零额外带宽。 |
| **刚体实体合批拍扁与太阳阴影空间旋转** | 原版 `StagedVertexBuffer` 将多实体多肢体在 CPU 拍扁丢失部件边界；`ModelViewMat` 含主相机旋转；90% 附魔装备为单遍内联 `Glint` | **保留 `ModelFastTrack` 刚体实例快轨**（零 CPU 烤顶点 + 逐部件 AABB 与历史矩阵）；`DynamicTransforms` 按 $R_{\text{view}}^{-1} \cdot \text{ModelViewMat}$ 解耦相机旋转；`Semantic Draw` 保留内联 `Glint/Dissolve` 槽位。 |
| **挖方块裂纹、独立附魔光 & 未知 Mod 色彩/MRT** | `crumbling` 为 `GEQUAL + DepthBias`、独立 `GLINT` 为 `EQUAL`；未知 Mod 输出 sRGB 且可能复用于单附件 Pass；改 `Projection` 内存会污染后置 UI | 统一 `precise` `View → Proj`；仅在绑定层对匹配主世界 `worldProjectionSlice` 的抖动绘制重定向 `JitteredProjection`；按宿主附件惰性派生 `VfxReactiveVariant`（`Location 0` `srgb_to_linear` + `Location 1` `R8` `Reactive Mask`）。 |
| **第一人称手持物品（`ViewModel`）** | 玩家 110° 世界 FOV 与手部固定 ~70° FOV + 防穿墙深度不在同一三维空间，混入主 G-Buffer 反算坐标会穿帮 | `ViewModel` 独立为第 4 大渲染域，携带独立投影上下文单独受光合成，严格排除在主世界 SSAO / SSR / 深度反算之外。 |
| **名字牌 / 路径点 vs 方块黑色瞄准选框线** | 无遮挡文字进 TAA 会糊；但开启主深度测试的方块选框线若在超分后无抖动测低分抖动深度，棱边会每帧闪烁断线 | 无主深度依赖的 `SeeThrough / AlwaysOnTop` 走 `POST_TEMPORAL` 原生高分直画；贴合主深度的 `Block Outline` 留时域前共享抖动写满 `Reactive = 1.0`（或走逆 Jitter 保守 Depth Resolve）。 |
| **地形流动水退化面、十字草与烘焙假方向光** | 共线三角点叉乘产出 `NaN` 引爆 HDR Bloom；十字草硬面法线呈阴阳折纸；原版 `a.z` 与 Sodium 顶点色烤有 `0.5~0.8` 假阴影 | VS 改用**双对角线叉乘 `cross(p2-p0, p3-p1)` + `safeNormalize`**；`foliage_cross` 原型法线向 `(0,1,0)` 混合；剥离轴向假方向光保留纯净体素 AO。 |
| **LabPBR 离散编码伪影、共享图集批次与透明拆队列** | LabPBR `_s.g>=230` 金属 ID 与 `_s.a==255` 哨兵值直传滤波会爆亮边伪影；掉落物共用方块图集合批；半透明乱拆队列会倒挂遮挡 | 加载期将 LabPBR **转码为连续线性物理格式**再做物理 Mipmap，以 `hasPbr` 位融合 `MaterialTable`；图集合批动态几何查 `MaterialTable`；半透明层固定收敛为 `Refractive Fluid` + `Translucent Surface` 两阶段。 |
| **原版 OIT 开关联动 & 帧尾地形 `CopyBuffer` 时序** | 无脑伪装 OIT=`false` 会在 GPU OIT 下冤枉开启重度 CPU 排序；原版在世界画完后才 `free + CopyBuffer` 更新 `UberGpuBuffer` | 按激活管线 `TranslucencyMode` 动态联动原版 OIT 开关（GPU OIT 下报 `true` 并单遍短路采集）；严格遵循 `CommandTape` 因果序，帧尾地形 `CopyBuffer` 留在 `Post-World` 执行。 |
| **清晨玩家背对高山与生物的太阳阴影** | 原版 `LevelExtractor` 与 Sodium 默认按主相机视锥剔除，背后生物无顶点、背后新区块可能未编译进缓冲 | 明确划归“需要视锥外几何的管线作者及其配套 Java 数据层扩展”负责（须以 `主相机视锥 ∪ 阴影视锥` 扩充提取与编译调度），不污染框架核心。 |
| **绕过 RenderPearl / 中途回读主缓冲的 Mod** | 直调原生 GL/VK 句柄在 RadRay 后端下必崩；中途离屏回读 `mainRenderTarget` 会打断内部 HDR 帧图 | 不走 RenderPearl 的 Mod 明确放弃；中途离屏回读主缓冲的合规视觉 Mod 按需逐个编写辅助兼容代码。 |

---

## 9. 渐进实施切片路线（避免多线并发重写）

为避免多子系统同时推倒引发双后端回归失控，实施期严格拆分为 **4 个可独立编译、独立通过双后端视觉门禁与跑图基准的闭环切片**：

1. **Slice 1：原版地形零复制底盘与面头 `b.zw` 原位扩展（零画面回归基座）**
   - 恢复原版 `StagingBuffer → UberGpuBuffer` 上传链路（严守 `Post-World` 真实 `CopyBuffer` 因果序，支持多 `UberGpuBufferHeap` 分批 MDI，禁用 MDI `SV_InstanceID`），清退 `DirectUploadPool`、`NoopTerrainStagingBuffer` 与 Native 独立地形顶点拷贝池；
   - 在 `SectionCompiler / SectionBufferBuilder` 落地 `SOLID` 32B 面头原地 7 桶重排 + 紧凑 AABB + `+24L..+31L`（`b.zw`）清零与原位槽位写入，验收 `luciora:vanilla` 与 `luciora:urp` 双后端像素一致、显存与上传耗时双降。
2. **Slice 2：五大渲染域分流、`Opaque Draw Closure` 双变体兼容与 OIT 动态联动**
   - 落地五大渲染域（拆分 `World UI` 无深度依赖 `POST_TEMPORAL` 与贴深线框策略）及按管线 `TranslucencyMode` 的原版 OIT 动态联动单遍采集；
   - 落地 `Opaque Draw Closure` 的 `VfxReactiveVariant`（`Location 0` `srgb_to_linear` + 按附件惰性派生 `Location 1` `R8` `Reactive Mask`）与主世界 `Projection` 描述符级抖动重定向；升级 `ModelFastTrack` 承载刚体 `Semantic Draw`（补齐 $R_{\text{view}}^{-1} \cdot \text{ModelViewMat}$ 解耦与内联 `Glint / Dissolve` 槽位）。
3. **Slice 3：四层标准表面原型库、GPU `MaterialTable` 与 VS 双对角线解析 TBN**
   - 落地 `BlockStateId → uint16 MaterialID` 编译数组写入地形面头 `b.z` 与纯净体素 AO 写入 `b.w`；上线地形 VS 双对角线 `safeNormalize` 解析 TBN + `foliage_cross` 法线修正；打通四层 JSON 表面原型覆盖栈与首个消费 `MaterialTable` 的阴影/受光 Pass。
4. **Slice 4：刚体部件渲染帧历史矩阵、连续转码伴生 PBR 图集与 `SodiumAdapter`**
   - 在 `ModelFastTrack` 实例流接入渲染帧 `PrevPose` 输出动态实体精确 Motion Vector 闭环 TAA/DLSS；落地加载期连续化转码 + 物理 Mipmap 的 `NormalAtlas / SpecularAtlas`（含 `hasPbr` 位融合）；最后在稳定的多源 ABI 上独立接入 `SodiumAdapter`。
