# Luciora 零复制数据提取、多源适配与类 Unity 数据驱动材质架构全量设计记录

- **制定日期**：2026-12-15
- **代码基线**：Luciora `73b5604d9d18c372e496cdec307b67c9e2a80c37`（基于 Fabric 的 Minecraft 26.4 客户端 / RenderPearl RHI）
- **文档性质**：架构路线纠偏、全链路技术推演、代价评估、真实用例排雷与顶层契约定稿的完整设计档案（本文仅记录已对齐的架构决策，未包含实施代码变更与验证门禁执行）

---

## 目录

1. [路线复盘：`73b5604` 既有世界提取真相与 Mod 兼容性症结](#1-路线复盘73b5604-既有世界提取真相与-mod-兼容性症结)
2. [架构总纲：本质定位重塑与四条顶层原则](#2-架构总纲本质定位重塑与四条顶层原则)
3. [标签体系演进：为什么区分粗细两级标签、五大渲染域与双轨绘制契约](#3-标签体系演进为什么区分粗细两级标签五大渲染域与双轨绘制契约)
4. [时域抗锯齿与超分闭环：排除出 TAA/DLSS 的代价分析与 `Reactive Mask` 方案](#4-时域抗锯齿与超分闭环排除出-taadlss-的代价分析与-reactive-mask-方案)
5. [MC 26.4 地形底层机制：两跳寻址、IA 双 VB 辨析、零拷贝原地 7 桶多级剔除与 VS 解析法线](#5-mc-264-地形底层机制两跳寻址ia-双-vb-辨析零拷贝原地-7-桶多级剔除与-vs-解析法线)
6. [类 Unity SRP 的 `Shader + Material` 体系与四层标准材质原型库](#6-类-unity-srp-的-shader--material-体系与四层标准材质原型库)
7. [扩展数据源与运行时生命周期：动态实体历史矩阵、伴生 PBR 图集、去原版 OIT 与三段式时间线](#7-扩展数据源与运行时生命周期动态实体历史矩阵伴生-pbr-图集去原版-oit-与三段式时间线)
8. [架构代价全面评估与真实游戏用例沙盘排雷总表](#8-架构代价全面评估与真实游戏用例沙盘排雷总表)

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

1. **原则一：几何零二次复制，数据源 100% 由游戏内产生**
   - Luciora 本身就是底层 RenderPearl `GpuDevice`（`LucioraGpuDevice`）。游戏内（原版 `UberGpuBuffer`、`StagedVertexBuffer`、`MappableRingBuffer`，以及走 RenderPearl 接口的 Mod 或经适配的 Sodium）创建并上传的所有 `GpuBuffer`、`GpuTexture` **天然就已经驻留在我们的 Native RadRay 设备里了**。
   - 彻底废除 `DirectUploadPool` 二次几何拷贝池、废除抽空原版缓冲的 `NoopTerrainStagingBuffer`、废除在 Java 侧拆解重排动态顶点；Java 层只做**“引用原生 Buffer/Texture 句柄 + 传递切片偏移 + 标注顶点布局枚举与语义标签”**。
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
   - 除 MC 26.4 原版构网期的 `SOLID` 32B 面头原地计数排序（零额外内存、不改字典）外，**初期几何一律 100% 纯零复制直通**（直接承受未重排层的背面 VS 开销以验证架构）；后续需要按数据源补偿背面剔除或做同区间材质拆分（如把混排在半透明层内的水与染色玻璃分流为两个 Pass）时，**唯一允许的场所是在 Native RDG 前端按数据源插入 GPU Compute Pass**（例如针对原版插入，针对已做好分段剔除的 Sodium 则跳过）。

```mermaid
flowchart TD
    subgraph GameSources["MC 26.4 游戏内原生数据源 (零二次复制)"]
        V_SRC["原版地形 UberGpuBuffer\n实体/粒子 StagedVertexBuffer + FRAPI"]
        S_SRC["Sodium Region Arena Buffer\n(原生 7 朝向分段 + MultiDraw baseVertex)"]
        M_SRC["第三方未知 Mod 绘制\n(标准 RenderPearl RenderPass)"]
    end

    subgraph JavaAdapters["Java 可插拔数据与适配层"]
        V_ADP["VanillaAdapter\nSOLID 32B 面头原地 7 桶重排\n分层紧凑 TagArena + OIT 屏蔽"]
        S_ADP["SodiumAdapter\n直接桥接 7 朝向分段与包围盒\n1:1 旁路 Tag 流"]
        G_FBK["Generic RHI Fallback\n录制黑盒闭包 + 自动推断域与时域策略"]
        OPT_EXT["可选/用户扩展数据提供器\nPBR 伴生图集 | 渲染帧实体历史矩阵 | 扩展视锥阴影提取"]
    end

    subgraph BridgeABI["Java -> Native 统一场景与材质契约"]
        DOMAINS["五大渲染域 (World Lit / World VFX / World UI / ViewModel / Screen GUI)\n+ 2-bit TemporalPolicy (STABLE / REACTIVE / POST_TEMPORAL)"]
        SEM_PKT["Semantic Draw 语义材质包\n(剥离原版 Shader: VB/IB 切片 + 布局枚举 + 贴图/矩阵/AlphaMode/AABB)"]
        OPQ_CLS["Opaque Draw Closure 黑盒闭包\n(保留自带 SPIR-V PSO + 原始 Uniform 绑定 + EntryPoint Reactive 输出)"]
        MAT_SYS["四层覆盖标准表面原型 -> 类 Unity Shader/Material\n(独立实体批次 PSO + 地形 GPU StructuredBuffer MaterialTable)"]
    end

    subgraph NativePipeline["Native 数据驱动渲染管线 (RadRay RDG)"]
        STAGE1["1. Pre-World 资源准备与上传\n(Staging->Uber 拷贝 / Lightmap / animate_sprite 动态帧)"]
        GPU_PREP["可选数据源 GPU Compute 预处理\n(按需面剔除 / 同区间跨 ShaderID 索引分流 / Hi-Z)"]
        STAGE2["2. WorldRenderer RDG\nShadow -> G-Buffer/Lit -> World VFX (+ R8 Reactive Mask) -> TAA/DLSS -> World UI & ViewModel"]
        STAGE3["3. Post-World (机制类 PostChain) & Screen GUI 合成"]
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
2. **细粒度标签（Per-Quad / Per-Vertex 图元级材质标签）走“旁路流（Sidecar Buffer）”**
   - 若不区分粗细、强行把细标签塞进顶点结构体，就必然要篡改顶点格式、做 CPU 二次拷贝（违背零复制原则），且未知 Mod 提供不了细标签就会直接崩溃。
   - 将粗细拆开后：**原版顶点 Buffer 一字节不改、不拷**；细标签由数据层额外生成一块极小的**旁路 GPU Buffer**（如 `uint16 materialId[quadCount]`）挂在绘制描述符上：
     - 基础状态或未知 Mod 绘制只有粗标签 → 管线照常跑通 HDR、OIT、后处理，默认 `MaterialID = 0` 回退至标准着色；
     - 挂载了旁路细标签流的地形绘制 → 管线内的水波反射、树叶摇摆、自发光与逐方块 PBR 属性自动精准生效。

### 3.2 五大标准渲染域（消灭半降级组合爆炸与空间混用）

如果把标签设计成零散的可选属性布尔开关（“有无运动矢量”、“有无法线”、“有无粗糙度”），管线在混合场景（同屏既有全套标签的地形、又有缺标签的第三方科技 Mod 机器）下会陷入 $2^K$ 种半残废状态（G-Buffer 缺字段死黑/过曝、TAA 鬼影）。

因此将粗标签的抽象范围提升为 **5 个契约完整的标准渲染域（Render Domains）**：

1. **`World Lit`（世界受光表面域）**
   - **范围**：地形（Solid / Cutout / Translucent）、标准实体、方块实体、受光粒子。
   - **契约**：表面输入**永远完整同构**，不存在“缺字段”状态——细粒度标签只是一个 `MaterialID`（无旁路流时固定为 `0` = 默认漫反射材质；地形法线/切线由 VS 解析推导；静态几何运动矢量由相机矩阵反算，动态实体由历史矩阵或 `REACTIVE` 兜底）。可完整进入 Shadow、G-Buffer 与主光照计算。
2. **`World VFX / Passthrough`（世界空间特效穿透域）**
   - **范围**：挖方块破坏裂纹（`crumbling`）、附魔流光（`glint`）、信标光柱、闪电、天气雨雪、自发光粒子、以及**所有非白名单的未知第三方 Mod 3D 自定义 Shader 绘制**。
   - **契约**：位于 3D 世界空间内，参与主 `SceneDepth` 深度测试与场景雾，但**明确不强塞进 G-Buffer 伪造受光属性**，统一归入主场景光照合成之后、时域超分（TAA/DLSS）与 Tonemap 之前的线性 HDR Forward 合成层。
3. **`World UI / Gizmo`（世界内空间 UI 与辅助线域）**
   - **范围**：生物/玩家头顶名字牌（NameTag）、全息悬浮字（`TextDisplay`）、方块黑色瞄准选框线（Block Outline）、F3 碰撞箱与区块调试线框、小地图路径点光柱/图标。
   - **契约**：虽具有 3D 世界坐标（部分需与主深度做遮挡测试，部分带 `SEE_THROUGH` 穿墙半透明显示），但本质是信息读取层——**严禁被体积雾遮蔽、严禁被景深（DoF）或动态模糊涂糊、严禁进 TAA 产生重影、也不应被激进的场景曝光压暗导致白字变灰**。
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
  - **导出结构**：对我们认识其原版契约的受管管线（地形、标准 `entity_*`、`block`、`item` 等），Java 提取层扒掉原版 GLSL 外壳，还原成类似 Unity 的纯净原料三元组 **`(Mesh 切片 + Transform + Material 原料)`**：
    `{ 顶点布局枚举, VB/IB 切片, Albedo 贴图, Overlay 贴图, Lightmap, 矩阵/染色 UBO 切片, AlphaMode (OPAQUE / ALPHA_CUTOUT / TRANSLUCENT), 批次世界 AABB, 旁路细标签偏移 }`。
    - *性能关键点*：显式带出 `AlphaMode` 与批次 `AABB`，使管线在跑 3～4 级级联阴影（CSM）时，所有 `OPAQUE` 实体根本无需绑定纹理 Descriptor、直接共用单个无 PS 纯深度 PSO 连续绘制，且可按每级阴影包围盒提前剔除，彻底避免“上百个实体批次 × 4 级阴影”引发 5 倍 DrawCall 与纹理绑定爆炸。
- **第二轨：黑盒 RHI 绘制闭包（`Opaque Draw Closure`，供 `World VFX` / `World UI` 及所有未知 Mod 自定义 Pipeline）**
  - **原因实例（未知魔法 Mod 法阵）**：某魔法 Mod 自写了非标 `magic_circle.vsh / .fsh`，在 VS 里用正弦波公式把平面网格扭成螺旋动画，还绑了它自己私有的 `uniform MagicParams { float waveSpeed; vec3 runeColor; }`。我们既不认识 `MagicParams`，也不能替换它的 VS（一换就会丢失正弦波顶点变形甚至因槽位不匹配崩溃）。
  - **导出结构**：不拆壳，完整保留该 Mod 自带的编译后 SPIR-V PSO、原始 UBO/Texture 绑定表与 Blend/Depth 状态；自定义管线只需在主场景光照合成后的 HDR 缓冲上提供宿主 RenderPass（并注入全局抖动 `Projection`）让其原样重放。

---

## 4. 时域抗锯齿与超分闭环：排除出 TAA/DLSS 的代价分析与 `Reactive Mask` 方案

### 4.1 沙盘漏洞推演：挖方块裂纹与附魔流光的共面叠加问题

在真实游戏中，玩家挖石头时的 1～10 级破坏裂纹（`crumbling`）以及附魔钻石剑表面的紫色流光（`glint`）均采用**共面多遍叠加（Coplanar Multipass Overlay）**：
- 第一遍：石头或剑本身作为 `World Lit` 进入管线自定义受光 Shader（如 G-Buffer Pass），写入主深度缓冲 `SceneDepth`；
- 第二遍：裂纹或附魔流光作为 `World VFX` 跑原版透传 Shader，依靠 **`DepthTest == EQUAL`**（或极窄深度贴合）叠加在第一遍的表面上。

若此处设计不当，会立即触发两类严重故障：
1. **1 ULP 浮点深度失配**：若受光 Shader 使用预乘矩阵 `mul(ViewProj, worldPos)`，而透传原版 Shader 使用 `mul(ProjMat, mul(ViewMat, pos))`，浮点结合律舍入哪怕相差 1 个 ULP（$10^{-7}$），`DepthTest == EQUAL` 就会失败，挖方块看不见裂纹、附魔光碎成满屏闪烁斑点。
2. **TAA / DLSS 亚像素抖动（Jitter）脱节**：若管线开启 TAA/DLSS 给受光相机加了 $\pm 0.5$ 像素抖动，却未同步改写透传域读取的原版 `Projection` UBO，不仅共面叠加全部错位，未抖动的未知 Mod 物体还会在 TAA 解算去抖动时被反向每帧涂糊。

### 4.2 评估：能否把裂纹、附魔光、未知 3D 特效直接打标“排除出 TAA/DLSS（挪到时域解算后绘制）”？

经严谨评估，若强行将 **3D 贴面或空间穿插物体** 移至 TAA / DLSS 放大解算**之后**再画，必须承受以下 **4 项不可忽视的硬代价**：

1. **深度分辨率与抖动错位（共面直接暴毙）**：例如 DLSS 将 720p 抖动渲染画面超分重建为 1440p 稳定颜色图，但 DLSS/FSR **不会输出一张完美的去抖动 1440p 几何深度图**（只能对 720p 抖动深度做粗糙上采样）。用 1440p 不抖动相机去跟 720p 抖动上采样深度做 `EQUAL` 测试，裂纹和附魔光会每隔一帧出现棋盘格破洞；普通穿插物体的遮挡交界处也会出现一圈每帧高频蠕动的锯齿光晕（Depth Halo）。
2. **半透明前后遮挡顺序倒挂**：若近处有一块进了 TAA 的染色玻璃或水面，玻璃**后面**有一个被挪到 TAA 之后画的 Mod 特效/粒子——若玻璃写了深度，后面的特效会被直接挡死消失；若玻璃没写深度，后画的特效又会直接叠在玻璃**前面**穿帮。
3. **自身彻底丧失抗锯齿**：在丝滑的 TAA/DLSS 背景衬托下，后画上去的 0xAA 3D 几何（如带细密网格的未知 Mod 机器、铁栅栏、粒子边缘）会满是刺眼的原始像素狗牙与闪烁。
4. **HDR 后处理管线分裂**：DLSS/FSR 位于线性 HDR 空间（Bloom 与 Tonemap 之前），将部分 3D 场景拆到超分之后会使泛光与曝光融合逻辑复杂化。

### 4.3 定稿方案：2-bit `TemporalPolicy` + 统一抖动 + 自动 `R8` `Reactive Mask`

不需要发明额外复杂的标签系统，只需在粗标签上附带一个 **2-bit 时域策略属性（`TemporalPolicy`）**，且 **95% 以上由框架自动推断**：

1. **`STABLE`（正常参与 TAA/DLSS，`Reactive = 0`）**
   - **自动归属**：`World Lit` 中的静态地形 + 拿到了上一渲染帧变换矩阵的标准实体。
2. **`REACTIVE`（留在 TAA/DLSS 之前共享抖动投影与原生 `SceneDepth`，自动写 `Reactive Mask`）**
   - **自动归属**：
     - 整个 `World VFX` 域（`crumbling` 裂纹、`glint` 附魔流光、粒子、天气、信标光柱——MC 26.4 中均有明确内置 `RenderPipeline` ID 或 Feature 入口，静态表直接映射）；
     - 没拿到历史矩阵的变形实体回退；
     - **所有未知第三方 Mod 的 3D 兜底绘制**（宁可当前帧少一点历史帧累积，也绝不产生拖影鬼影）；
     - 细粒度材质表 `MaterialID` 中标记了非零 `reactiveWeight` 的动态滚图方块（如下界传送门、流动岩浆）。
   - **共面与防鬼影闭环机制**：
     - `World Lit` 与 `World VFX` 强制统一 `precise` 的 `View → Proj` 矩阵乘法顺序，且管线的相机 Jitter / 渲染缩放同步覆写透传域全局 `Projection` UBO，确保 `EQUAL` 深度 100% 比特级贴合、玻璃遮挡顺序完全正确。
     - **未知 Mod 零改码自动写 `Reactive Mask`**：`Reactive Mask` 是 DLSS、FSR 2/3/4、XeSS 与自研 TAA 原生支持的单通道 `R8_UNORM` 标准输入贴图（高值通知时域算法压低历史帧权重、直接采信当前帧颜色）。由于所有原版/Mod GLSL 本来就要经过我们的 SPIR-V 入口包装器 `EntryPointWrapper.java`，当 Pass 在 MRT `Location 1` 挂载了 `Reactive Mask` 附件时，包装器对 `REACTIVE` 绘制自动将片元输出的 `outColor.a`（叠加混合则取颜色亮度）顺手输出一份至 `Location 1` 并采用 `MAX` 混合——完全符合 DLSS / FSR 官方推荐的半透明特效掩码生成规范。
3. **`POST_TEMPORAL`（不加相机抖动，排在 TAA/DLSS 超分放大至原生分辨率之后直画）**
   - **自动归属**：仅限 **`World UI / Gizmo`**（头顶名字牌、全息字、选框线、调试线，以及在世界末尾关闭深度测试 `DepthTest == ALWAYS` 的路径点 Mod）和 **`Screen GUI`**——它们本质是线条和文字，无需贴合方块表面纹理，在超分后以原生 1440p/4K 分辨率直画反而最清晰锐利。

---

## 5. MC 26.4 地形底层机制：两跳寻址、IA 双 VB 辨析、零拷贝原地 7 桶多级剔除与 VS 解析法线

### 5.1 MC 26.4 原版复合 `UberGpuBuffer` 的真实绘制机制（两跳查表）

基于 `native/shaders/vanilla/terrain/packed.hlsli` 核实的 MC 26.4 原版地形绘制事实：
- **单次区块分配的复合内存结构**：原版写入 `UberGpuBuffer` 的单个子区块数据由两段变长结构拼接而成——前半段为 `N × 32B` 的 **Face Header 表**（`N` 为总 Quad 数），后半段为 `M × 128B` 的**去重后 Baked Quad 字典表**（`M <= N`，例如一面 256 块相同石头的墙有 256 个 32B Header，但字典可能只有 1 个 128B 项，`M/N` 比例随区块内容剧烈变化）。
- **两跳 Vertex Pulling 流程**：
  1. 整块 `UberGpuBuffer` **根本不绑进 IA 顶点槽**，而是作为 `Buffer<uint4> TerrainVertexBuffer`（SRV / Texel Buffer，每单位 16 字节）绑定在着色器资源槽上。
  2. **IA Slot 0 绑定的仅有 `PER_INSTANCE` 的“可见区块实例表”**（每个可见区块占 1 行实例），包含 `int3 ChunkPosition`、`float ChunkVisibility` 以及关键的 **`int2 BufferStartOffsets`**：
     - `BufferStartOffsets.x = byteOffset / 16`（前半段 `Face Header` 表的 16B 下标起点）；
     - `BufferStartOffsets.y = (byteOffset + N * 32) / 16`（后半段 `128B 去重字典` 的 16B 下标起点）。
  3. 所有区块在 `MultiDrawIndexedIndirect` 中的 `baseVertex` 均为 `0`（不透明层共用全局顺序 Quad 索引缓冲 `0,1,2,2,3,0, 4,5,6,6,7,4...`，半透明层使用该区块排序后的索引缓冲）。
  4. 进入 VS 后，对输入 `SV_VertexID` 计算面号 `q = vertex >> 2` 与角点号 `corner = vertex & 3`：
     - **第一跳**：读取 `BufferStartOffsets.x + q * 2` 处的两个 `uint4 (a, b)`，取出块内网格坐标 `a.x`、面染色 `a.y`、四角 AO 亮度 `a.z`、四角打包光照 `a.w / b.x`，以及**去重字典索引 `bakedIndex = b.y`**；
     - **第二跳**：读取 `BufferStartOffsets.y + bakedIndex * 8 + corner * 2` 处的两个 `uint4`，取出局部模型顶点坐标与贴图 `UV`，与网格坐标相加得到世界相对位置。
- **半透明移动重排核验（无错位漏洞）**：玩家移动触发半透明重排序时，原版只重排半透明 Index Buffer，不改动 `UberGpuBuffer` 内的顶点排列。由于 `DrawIndexed` 送入 VS 的 `SV_VertexID` 就是重排后的索引值，`SV_VertexID >> 2` 在原版 Face Header 表与我们的旁路细标签表中依然严格指向同一个 Quad，绝不错位。

### 5.2 关于“双 Vertex Buffer 在 IA 阶段由硬件 Prefetch 旁路细标签”的精确辨析

针对“Slot 0 绑原生顶点 Buffer、Slot 1 绑细标签 Buffer 交由 IA 硬件预取”的探讨结论：

1. **常规逐顶点几何（实体、方块实体、通用绘制）及 Sodium 地形——IA 双 VB 完全可行**
   - **Sodium 地形为何可行**：Sodium 虽然把一个 `RenderRegion`（`8×4×8` 区块）的不同层/朝向切片压在同一个 Region Arena Buffer 里，但 Sodium 发 `MultiDraw` 时，**每条子命令都填有真实的 `baseVertex`（该切片在 Region Arena 中的起始顶点号）与 `count`**。只要旁路标签 Buffer（Slot 1）按相同的 `vertexIndex` 1:1 镜像分配，IA 硬件用 `baseVertex + index` 抓 Slot 0 20B 顶点的同时就能抓到 Slot 1 完全对齐的标签，同 Buffer 内不同 Pass（Solid / Cutout / Translucent）的区间互不干扰。
   - **IA 双 VB 的两项固有小代价**：① IA `PER_VERTEX` 步进无法每 4 个顶点走 1 步，每个 Quad 的 4 个角点需重复存 4 份相同标签（内存/带宽 ×4）；② 无细标签的兜底绘制若绑 4 字节全 0 Dummy Buffer 并设 `stride = 0`，D3D12 原生支持 `StrideInBytes = 0`，而 Vulkan 需开启 `VK_EXT_vertex_input_dynamic_state` / Vulkan 1.3 `vkCmdBindVertexBuffers2` 动态 stride（否则需多编无 Slot 1 的 PSO 变体）。
2. **MC 26.4 原版地形——不走 IA `PER_VERTEX`，走对齐 SRV 查表更优**
   - 因原版地形 `MultiDrawIndexedIndirect` 中所有区块 `baseVertex == 0`（靠实例属性 `BufferStartOffsets` 寻址），硬绑 `PER_VERTEX` IA Slot 1 会导致所有区块都从标签缓冲第 0 项重复读取而撞车。
   - 同时纠正“底层 `GpuBuffer` 盲按固定字节比例做 Shadow 镜像”的误区：因 `N × 32B + M × 128B` 总字节大小与 `N` 非线性，底层仅看 `copyToBuffer(offset, size)` 无法推算面数（除非按每 32B 强配槽位，浪费后半段字典区 30%～50% 的空洞）。
   - **正解**：在区块分配层按渲染层（`Solid / Cutout / Translucent` 各自独立钩在每层 `BufferBuilder` 每满 4 顶点记录当前方块/FRAPI 上下文材质，天然兼容含水楼梯与 Continuity 连接纹理单方块跨层吐多面）维护紧凑 `TagArena`，像 `BufferStartOffsets` 一样往区块实例多塞一个 `int tagStartOffset`。VS 按 `tagStartOffset + (SV_VertexID >> 2)` 从 SRV / `ByteAddressBuffer` 读取：每 Quad 仅占 1 份 `uint16`（省 75% 空间），且现代 GPU L1 / Texture Cache 对单调递增地址同样满速预取。
   - *后续实施核查项*：`packed.hlsli` 中 32B Face Header（`a.xyzw` + `b.xyzw`）原版仅读取前 24 字节（至 `b.y`），末尾 8 字节 `b.zw` 未被使用，实施期可反编译核查 `SectionCompiler` 是否为纯 32B 对齐留白（若是，甚至可直接原位写入 `MaterialID` 实现零旁路缓冲）。

### 5.3 纯 MC 26.4 零拷贝“原地 32B 面头 7 桶重排”与跨适配器多级剔除

既不分配第二块几何缓冲、不架空原版 `UberGpuBuffer`，又能在纯原版 26.4 下拿回完整多级剔除性能的关键设计：

1. **为什么 26.4 原版 `SOLID` 层可以零成本原地重排**：
   - 前半段 `N` 个 `32B` Face Header 是彼此独立的定长记录，且各自通过绝对整数下标 `b.y` 指向后半段 `128B` 去重字典。
   - `VanillaAdapter` 在 `SectionCompiler` 产出缓冲进入 `StagingBuffer` 前，直接对 `SOLID` 层前半段的 `N` 个 `32B` 面头按 **7 个朝向桶（`+X, -X, +Y, -Y, +Z, -Z, Other`）做一次原地计数重排**，并在该 Section 元数据上记下 **紧凑子区块 AABB（`minXYZ, maxXYZ`）** 与 **7 个桶各自的 `(startQuad, quadCount)`**。
   - **零副作用验证**：
     - 后半段 `128B` 字典一字节不动、总字节长度一字节不变，照常走原版 `StagingBuffer → UberGpuBuffer` 上传；若有其它 Mod 按整块 `0..N` 绘制该 `SOLID` 区块，因不透明层有硬件深度测试与绘制序无关，画面 100% 合法。
     - 当渲染器剔除掉背对相机的 3 个轴向桶、只绘制可见桶区间 `[startQuad, startQuad + count)` 时：直接使用全局共享顺序 Quad 索引缓冲，填写 `DrawIndexedIndirect` 的 `firstIndex = startQuad * 6, indexCount = count * 6, baseVertex = 0`——硬件送入 VS 的 `SV_VertexID` 即为 `startQuad * 4 .. (startQuad + count) * 4 - 1`，`(SV_VertexID >> 2)` 依然精确落入 `BufferStartOffsets.x + q * 2`，**连 `BufferStartOffsets` 都不需要改动一分一毫**！
2. **与 Sodium 天然同构汇聚**：
   - 安装 Sodium 时，原版构网钩子不激活；而 Sodium 自身的 `ChunkBuilderMeshingTask` 本来就已经把每个子区块按同样的 7 个 `ModelQuadFacing` 朝向桶分段并算好了紧凑包围盒。
   - 两套适配器向上交付**完全同构的多级剔除元数据**，在 Native 侧统一执行四级剔除流水线：
     1. **第 1 级**：区块级连通遮挡图剔除（原版 `SectionOcclusionGraph` / Sodium `OcclusionCuller`）；
     2. **第 2 级**：子区块紧凑 AABB 视锥剔除（例如仅底部有一层雪/地毯的子区块高度仅 `1/16` 格，大幅剔除视锥边缘半空区块）；
     3. **第 3 级**：7 朝向背面桶剔除（根据相机与子区块相对方位跳过背向轴向段，直接省去约 45% 的背面 VS 调用）；
     4. **第 4 级（管线可选）**：Native RDG 内的 GPU Hi-Z 层级深度遮挡剔除（以及针对同区间混排材质的 GPU Compute 索引分流）。

### 5.4 地形无显式法线问题：VS 阶段零误差解析推导法线与 TBN

MC 26.4 原版地形不存储顶点法线（原版靠烘焙在 `a.z` 中的轴向阴影系数模拟立体感）。若依赖 PS 的屏幕空间偏导 `ddx(pos) × ddy(pos)`，既无法在无 PS 的 Shadow Depth Pass VS 阶段做沿法线偏移（Normal Offset Bias 防阴影条纹），又会在方块边缘产生 1 像素法线断裂锯齿并在远处 Mipmap 下闪烁。

**零修改顶点的 VS 解析推导解法**：
- **两条雷打不动的几何不变量**：① MC 体素与方块模型全是硬边平面（Flat-shaded），不存在跨面平滑顶点法线需求，面的几何叉乘法线就是唯一真实的物理法线；② 无论原版 26.4 还是 Sodium，地形图元恒为独立不共享顶点的 4 顶点 `QUADS`（连续 4 个逻辑顶点必属同一平面四边形）。
- **VS 内一步计算**：
  - **原版路径**：VS 已持有当前面的去重字典基址 `quadBase = BufferStartOffsets.y + b.y * 8`，同 Quad 的前 3 个角点坐标 `(p0, p1, p2)` 与 `(uv0, uv1, uv2)` 紧挨着存放在该基址处（且由于是去重字典，同一区块内几百个相同方块面反复读取同一字典项，**GPU L1 Cache 命中率接近 100%**）。
  - **Sodium 路径**：将 Sodium 的顶点 `GpuBuffer` 同时绑一份 SRV / `ByteAddressBuffer` 给 VS，通过 `baseVertex + (SV_VertexID & ~3) + {0, 1, 2}` 同样直接取出同面三个角点。
  - **解析公式**：无论标准正方体六面还是楼梯、斜坡、交叉草，直接在 VS 中由 `normalize(cross(p1 - p0, p2 - p0))` 结合 `(uv1 - uv0, uv2 - uv0)` 算出**零误差的几何面法线与切线空间（TBN）**（遇到纯色退化 UV 则取与法线正交的参考轴兜底），彻底解决 Shadow VS Normal Bias 与 G-Buffer 高精度法线贴图需求。

---

## 6. 类 Unity SRP 的 `Shader + Material` 体系与四层标准材质原型库

### 6.1 模仿 Unity Material 的上层资产模型与底层双路径 GPU 兑现

将材质系统对齐 Unity SRP（URP / HDRP）的 **`Shader（多 LightMode Pass）+ Material（属性实例球）`** 直觉模型，同时针对 MC 与 Unity 的唯一核心物理差异（**MC 区块将几十种方块合批在单次 Multidraw 中**）做底层双路径兑现：

1. **上层资产定义（100% 类 Unity Material 体验）**
   - **`Shader`**：定义材质属性 Schema（如 `roughness`、`metallic`、`emission`、`porosity`、`subsurface`、`windStrength`、`reactiveWeight`）以及多个命名 `Pass`（LightMode，例如 `"ShadowCaster"`、`"DepthOnly"`、`"GBuffer"`、`"ForwardLit"`）。
   - **`Material`（`.mat.json`）**：像在 Unity 中创建材质球一样实例化具体属性值（如 `oak_leaves.mat`、`iron_block.mat`、`water.mat`），并通过选择器（方块/实体注册名、`#minecraft:leaves` 等原生 `BlockTags`、`FluidState`、`lightEmission > 0` 等条件）绑定到游戏对象（未命中规则的对象自动落入 `DefaultLit.mat`）。
2. **底层 GPU 双路径执行（对资产与管线作者透明）**
   - **路径 A：实体 / 方块实体 / 独立网格批次（等同 Unity SRP Batcher）**
     每个独立 `Semantic Draw` 批次原本就按物种/贴图分批提交，直接读取其绑定的 `Material`：管线跑到 `"ShadowCaster"` Pass 就绑定该 Material 所属 Shader 的 `ShadowCaster` PSO，跑到 `"GBuffer"` Pass 就绑定其 `GBuffer` PSO + `PerMaterial` 参数常量块。
   - **路径 B：地形合批区块（等同 Unity 6 GPU Resident Material Table）**
     - **严禁**为了同一区块内的不同方块材质球在 CPU 上把区块切碎成几十次 DrawCall 频繁切 PSO。
     - **同 `Shader` 族参数查表**：只要方块材质球指向同一个地形 `Shader`（例如不透明方块均使用 `Luciora/TerrainLit`，仅粗糙度、金属度、发光、风摆参数不同），引擎在初始化期自动把所有地形材质球的参数打包进一张 GPU `StructuredBuffer<TerrainMaterialData> g_Materials` 大表，并在进存档/重载时将全部 `BlockState` 预编译为一张紧凑的一维数组 `BlockStateId → uint16 MaterialID`（区块构网期 `O(1)` 数组下标直查，零哈希查找开销）。地形 Shader 在 VS/PS 中直接 `g_Materials[materialId]` 取参——**1 次 Multidraw 画完全图所有区块，同时拥有逐方块的独立 Unity Material 属性**。
     - **跨 `Shader` 族自动分流**：若两个地形材质球确实指向了完全不同的 `Shader`（例如半透明层内 `water.mat` 指向 `Luciora/Water`，而 `stained_glass.mat` 指向 `Luciora/Glass`），初期可在单 Pass 内按 `ShaderID` 分支或双次提交 `discard`，后期由 Native RDG 前端的 GPU Compute Pass 按 `MaterialID` 关联的 `ShaderID` 自动将索引拆分为两条 Indirect Draw 队列，分别绑定 `Water` PSO 与 `Glass` PSO 执行。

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

## 7. 扩展数据源与运行时生命周期：动态实体历史矩阵、伴生 PBR 图集、去原版 OIT 与三段式时间线

### 7.1 动态实体运动矢量（按渲染帧缓存，严禁混用 20 TPS 逻辑坐标）

- **频闪陷阱规避**：原版每帧将实体变换后的顶点直接烤入临时 `StagedVertexBuffer`，无历史矩阵会使移动生物与挥剑在 TAA / DLSS / FSR 下严重拖影；且**严禁直接使用 MC `Entity` 自带的 `xo / yo / zo` 坐标**——那是 20 TPS 的逻辑 Tick 坐标，在 120 FPS 下每 6 个渲染帧才跳变一次，直接算速度矢量会导致画面出现明显的 20Hz 残影频闪。
- **两档渲染帧（Render Frame）插值矩阵追踪**：
  - **实体根级（低成本保底）**：为实体分配稳定 `renderEntityId`，在渲染提取层记录**上一渲染帧插值后**的实体根 `Pose` 传入 Shader，消除生物跑动、矿车移动的整体拖影。
  - **刚体部件级（精确还原四肢与挥剑）**：在 MC 26.4 `ModelFeatureRenderer` 提交层，按 `(renderEntityId, partIndex)` 记录每个 `ModelPart` 上一渲染帧的 `Pose` 作为自定义数据传入 VS，精确算出迈腿、转头、挥剑的逐像素 Motion Vector；无法拆解部件的第三方变形动画 Mod（如柔体/自定义骨骼）自动回退至实体根级矩阵或 `REACTIVE` 掩码。

### 7.2 社区 PBR 资源包（LabPBR / OldPBR）伴生图集加载

- **原版现状**：Java 版原版 MC 完全没有 PBR 资源包加载逻辑，`SpriteLoader` 只加载 `stone.png` 拼入主 `blocks` 图集，对同目录下的 `stone_n.png`（法线+高度/AO）与 `stone_s.png`（粗糙度+金属度+孔隙度+自发光）视而不见。
- **按需数据驱动伴生构建**：
  1. Java 数据层在资源重载、`SpriteLoader` 确定主图集所有 `TextureAtlasSprite` 的排版坐标后介入扫描；
  2. **若当前资源包中一张 `_n` / `_s` 贴图都没有**（普通原版材质包）：不创建任何伴生纹理，**零显存开销**；
  3. **若存在**：完全照抄主图集每个方块的 `(x, y, width, height)` 像素排版，拼出像素级 1:1 对齐的 `NormalAtlas` 与 `SpecularAtlas` 两张伴生 `GpuTexture`（未配 PBR 的普通方块区域填充平坦默认法线 `(128,128,255,255)` 与空高光 `(0,0,0,0)`；对水流、岩浆、火焰等动态贴图同步接入 MC 26.4 的 `animate_sprite` GPU 动态帧更新），作为命名纹理资源注册给 Native；
  4. **顶点零改动**：三张图集 UV 完全重合，Shader 直接拿原版顶点现成的 `uv` 同时采样即可。

### 7.3 提取边界“去原版管线化（De-pipelining）”——屏蔽 MC 26.4 多遍 OIT 污染

- **问题根源**：MC 26.4 视频设置开启 `Improved Transparency` 时，`LevelRenderer` **在每一帧**都会对同一批半透明地形、半透明实体、云和粒子连续重放 **3 遍渲染回调**（`OitStage.DEPTH_BOUNDS` → `TRANSMITTANCE` → `ACCUMULATE`）并绑定原版 OIT 专用管线；关闭时又只调 1 遍。这属于“每一帧都在发生的重复提交”，单靠切换设置时重初始化无法消除。
- **极简根治契约**：原版的 3 遍 OIT 循环（以及原版为算雾拷贝天空/云的临时 Pass）是“原版默认管线的实现手段”，不是“世界场景数据”。一旦激活 Luciora 自定义渲染管线，直接在 Mixin 中令 `LevelRenderer` 看到的原版 OIT 开关恒为 `false`（将半透明渲染模式收归 Luciora 管线自身配置接管），使 MC **每一帧天然只提交 1 遍干净规范的半透明几何数据**。
- **原版 `PostChain` 区分对待**：属于游戏玩法机制的后处理（如发光箭/旁观者轮廓 `minecraft:entity_outline`、蜘蛛/苦力怕附身视角滤镜、界面背景模糊 `minecraft:blur`）保留或作为命名输入交由管线合成；纯画质混合后处理由自定义管线接管。

### 7.4 单帧三段式因果时间线、跨帧安全、PSO 异步预编译与热切换全量重初始化

1. **三段式单帧因果时间线（为兼容性保留的必要秩序）**
   - 一帧内 MC 会在画世界前/中更新本帧依赖的 GPU 资源（`StagingBuffer → UberGpuBuffer` 新区块拷贝、昼夜 `Lightmap` 更新、`animate_sprite` 动态流体贴图更新、`DynamicTransforms` UBO 写入）。整帧执行严格锁死三段顺序：
     **① `Pre-World 资源写入与预渲染`** → **② `WorldRenderer RDG`（自动导入阶段①产出的最新资源句柄状态与同步屏障，内部按五大渲染域重排执行）** → **③ `Post-World & Screen GUI`**。
   - 若遇到单帧内某 Mod 反复覆写复用同一张临时离屏纹理 `TexTemp`（写图案 A → 画屏幕 1 → 覆写图案 B → 画屏幕 2）的 WAW/RAW 边界情形，利用框架纹理 `writeVersion` 追踪或针对性切分因果阶段修复。
2. **跨帧并发读写保护**
   - **CPU 映射动态缓冲**（`MappableRingBuffer` / `StagedVertexBuffer`）：沿用 Fence 轮转副本 / COW 避免 CPU 覆写在途帧数据。
   - **GPU 驻留大池**（`UberGpuBuffer` / Sodium Arena）：其写入本就录制成 GPU 队列上的 `CopyBuffer` 命令；按帧时间线提交在 GPU 队列上时，硬件管线屏障天然保证上一帧 Draw 读完后才执行下一帧覆盖拷贝（仅在整块 Buffer 扩容销毁时做 Fence 延迟释放），连物理内存复制都无需发生。
3. **有界 PSO 启动期后台多线程异步编译 + 缓存**
   - 受管顶点布局（`VanillaPacked` 与 `SodiumCompact` 同次运行互斥，加 `Standard_Entity` 等少量固定格式）× 管线材质 Pass 组合有界确定；启动或加载管线时采用**后台多线程异步预编译 + 磁盘/驱动缓存**（二次启动直读缓存），并收敛光栅状态维度（利用动态状态或限制 Blend/Depth 组合）防止冷启动或驱动升级后缓存失效时卡白屏；未知 Mod 临时动态 GLSL 走懒编译缓存兜底。
4. **管线热切换全量重初始化（消除按需生产的状态饥饿死锁）**
   - 若从不生成细标签/PBR 图集的极简管线在存档内热切换到重度 PBR 延迟管线，驻留在 `UberGpuBuffer` 的旧区块不会自动重编。鉴于切换管线与修改核心视频设置属于极低频操作，直接采用**全量重初始化策略**：触发 `levelRenderer.allChanged()`（等同 `F3+A`，0.5～1 秒内异步重编全部区块补齐细标签与 7 桶重排）+ 按需触发纹理图集重载（等同 `F3+T` 补齐伴生 PBR 图集），彻底免去复杂的增量状态握手协议，100% 状态干净自洽。

---

## 8. 架构代价全面评估与真实游戏用例沙盘排雷总表

| 审视维度 / 真实游戏用例 | 潜在硬伤或架构代价 | 定稿应对方案与责任边界 |
| --- | --- | --- |
| **异构原生顶点布局** | 不做 CPU 转码，渲染器需同时支持 `VanillaPacked`、`SodiumCompact`、`Standard_Entity` 等布局 | 严格分离 Shader 的 `GeometryDecode` 前端与 `MaterialShade` 后端；受管布局数量极少且原版/Sodium 互斥，启动期异步多线程预编译并落盘缓存。 |
| **纯原版未分桶层的背面顶点开销** | 零复制不走 `DirectUploadPool` 重排时，`CUTOUT / TRANSLUCENT` 保持原序；同时双端预处理易漂移 | 纯原版 `SOLID` 层采用 **32B 面头原地 7 桶重排**（零拷贝拿回 ~45% 背面剔除 + 紧凑子 AABB）；严禁再建 Java CPU 几何加工线，进阶过滤与同区间拆 Pass 后期统一走 Native GPU Compute。 |
| **原版复合 `UberGpuBuffer` 旁路对齐** | `N×32B + M×128B` 总字节与 Quad 数非线性，底层 `GpuBuffer` 无法盲按固定字节比例做影子镜像 | 上移至区块分配层按渲染层（Solid/Cutout/Translucent 独立计数，适配含水楼梯与连接纹理）维护紧凑 `TagArena`，随区块实例传递 `tagStartOffset`（并核查 32B 面头末尾 8B `b.zw` 留白）。 |
| **挖方块裂纹 & 附魔剑流光** | 底层进受光 G-Buffer、顶层走原版透传靠 `DepthTest == EQUAL` 贴合；矩阵误差或 TAA Jitter 脱节会碎裂消失 | 受光域与透传域强制统一 `precise` `View → Proj` 乘法顺序；管线相机 Jitter / 缩放同步覆写透传全局 `Projection` UBO；不挪到时域后，留时域前由 `EntryPointWrapper` 自动写 `R8` `Reactive Mask`。 |
| **第一人称手持物品（`ViewModel`）** | 玩家 110° 世界 FOV 与手部固定 ~70° FOV + 防穿墙深度不在同一三维空间，混入主 G-Buffer 反算坐标会穿帮 | `ViewModel` 独立为第 4 大渲染域，携带独立投影上下文单独受光合成，严格排除在主世界 SSAO / SSR / 深度反算之外。 |
| **生物头顶名字牌 / 选框线 / 路径点** | 若混入 3D 特效域会被雾、景深、动态模糊、TAA 涂糊或被 Tonemap 压暗影响可读性 | 独立为第 3 大渲染域 `World UI / Gizmo`，标记 `POST_TEMPORAL`，在 TAA/DLSS 超分放大至原生高分辨率之后锐利直画。 |
| **清晨玩家背对高山与生物的太阳阴影** | 原版 `LevelExtractor` 与 Sodium 默认按主相机视锥剔除，背后生物无顶点、背后新区块可能未编译进缓冲 | 明确划归“需要视锥外几何的管线作者及其配套 Java 数据层扩展”负责（须以 `主相机视锥 ∪ 阴影视锥` 扩充提取与编译调度），不污染框架核心。 |
| **跑动生物与挥剑的时域超分鬼影** | 原版每帧将变形顶点烤入临时缓冲无历史矩阵；MC 实体 `xo/yo/zo` 为 20 TPS 逻辑坐标会引发 20Hz 频闪 | 数据层按**渲染帧**缓存插值矩阵（实体根级保底 + `ModelFeatureRenderer` 刚体部件级精确速度）；未知变形动画 Mod 自动回退实体根级或 `REACTIVE`。 |
| **单帧内复用同一动态临时纹理的 Mod** | Mod 单帧内对同一 `TexTemp`“写 A → 画 1 → 覆写 B → 画 2”，延迟集中重排会使两次绘制都读到 B | 顶点与动态 UBO 单帧只追加可自由重排；对动态纹理跟踪单帧 `writeVersion` 或针对性保留写后读因果阶段切分。 |
| **绕过 RenderPearl / 中途回读主缓冲的 Mod** | 直调原生 GL/VK 句柄在 RadRay 后端下必崩；中途离屏回读 `mainRenderTarget` 会打断内部 HDR 帧图 | 不走 RenderPearl 的 Mod 明确放弃；中途离屏回读主缓冲的合规视觉 Mod 按需逐个编写辅助兼容代码。 |
