# 启动锁定自定义管线、管线驱动场景提取塑形与 SM 6.5 Bindless 实施计划

- **制定日期**：2026-12-25
- **代码基线**：Luciora `d356715`（`develop` 分支；[场景 ABI v12](../../../native/include/luciora/bridge.h) + [GPU ABI 80](../../../native/include/luciora/gpu.h)，已完成 `native/` 统一收归、清单 Schema v6、全库 Release Full LTO 及上游 LuisaCompute 原生 Codegen 接入）
- **锁定依赖**：[dependencies.lock.json](../../../dependencies.lock.json)（RadRay `c9a451e0a43aa1d4b2bc533a3911a198836b7085` · LuisaCompute `7b55122b25d32d23705090d9b0e9a0981c540e1c`）
- **关联记录**：[图形开发就绪度评估、管线驱动数据塑形与约束放宽决策推演记录](2026-12-25-pipeline-data-shaping-and-constraint-relaxation-notes.md) · [桌面管线方向锁定与 M3.0 可扩展基座松绑实施计划](2026-12-24-pipeline-direction-and-m3-extensibility-foundation-plan.md) · [桌面高保真渲染管线基座就绪度审计与 HPC 数据驱动基础设施思考记录](2026-12-24-desktop-pipeline-readiness-and-hpc-infrastructure-audit.md) · [Pre-M3 基础加固验收](2026-12-23-pre-m3-foundation-hardening-verification.md) · [Pre-M3 经典半透明收官与 `205fa8e` 验收](2026-12-23-managed-translucency-verification.md) · [分层能力解耦、纯原版激进主攻与多模组零信任兼容架构设计记录](2026-12-22-capability-decoupling-and-multimod-compatibility-architecture.md)
- **文档性质**：在 M3.0 与 Luisa 原生 Codegen 收敛完成后，正式铺开 M3 图形 Feature 前定稿的**自定义管线注册与启动期锁定生命周期**、**管线驱动的场景按需提取与 C++ 闭环几何塑形（含 `luciora:vanilla` 极简布局实战）**、**Release 零旁路校验双写**及 **SM 6.5 / Vulkan 1.2 Bindless 地形合批**文件级实施计划。**归档时尚未实施文中代码变更，所有检查与量化指标均为待执行验收门禁。**

---

## 目录

1. [背景复盘、约束取舍与六项核心架构决策](#1-背景复盘约束取舍与六项核心架构决策)
2. [五阶段单向加载周期与生命周期契约（Phase 0 → Phase 4）](#2-五阶段单向加载周期与生命周期契约phase-0--phase-4)
3. [工作包 W1：C++ 管线注册表、启动期锁定契约与提前预审/JIT 预热](#3-工作包-w1c-管线注册表启动期锁定契约与提前预审jit-预热)
4. [工作包 W2：Release 关闭 `luciora-scene` 旁路双写与按需数据源门控](#4-工作包-w2release-关闭-luciora-scene-旁路双写与按需数据源门控)
5. [工作包 W3：FFM 构网封口 `PackSection` 闭环与 `luciora:vanilla` 极简布局实战](#5-工作包-w3ffm-构网封口-packsection-闭环与-lucioravanilla-极简布局实战)
6. [工作包 W4：协同 `RadRay` 解锁 SM 6.5 / Vulkan 1.2 Bindless 与全视距单次间接绘制](#6-工作包-w4协同-radray-解锁-sm-65--vulkan-12-bindless-与全视距单次间接绘制)
7. [施工次序与待执行验收门禁](#7-施工次序与待执行验收门禁)

---

## 1. 背景复盘、约束取舍与六项核心架构决策

### 1.1 现状基线与剩余四处架构束缚

至 `d356715`，工程已具备上游 LuisaCompute 原生 `dxil-codegen` / `spirv` 编译器栈、会话级有状态 `WorldPipeline`、RadRay RDG 自动屏障与 `luciora-pipelines.json` 热调参底座。但在结合 Minecraft 流式构网特性审视“自定义管线扩展与极致性能数据形状”后，当前代码仍存在四处束缚：

1. **双端三管线白名单硬编码与冗余热切钩子**：
   - [world_pipeline.cpp](../../../native/src/world/world_pipeline.cpp) 仍为硬编码 `if-else` 分支，[LucioraConfig.java](../../../src/client/java/dev/luciora/client/config/LucioraConfig.java) 亦将 `worldPipeline` 锁死在 `"luciora:vanilla"` / `"luciora:modern"` / `"luciora:passthrough"` 三个固定字符串，新增自定义 C++ 管线会被前端配置解析器直接拒绝回退；
   - 生产代码虽仅在设备初始化时选定管线，却为测试保留了运行期 `setActiveWorldRenderer` 热切入口，迫使前端与驻留池为“运行期随时切换管线与透明模式”背负动态模式跳变负担。
2. **场景提取“大一统”布局导致轻量管线与物理管线互相背负死数据**：
   - 在 Minecraft 中，地形几何由后台多线程 `SectionCompiler` 流式产出。当前无论激活何种管线，均无条件产出同一套数据：
     - **`luciora:vanilla` 背负的死数据**：无条件解码重采样 `_n`/`_s` PBR 伴生图集、生成全分辨率 `R16_UINT` [AtlasMaterialLut.java](../../../src/client/java/dev/luciora/client/material/AtlasMaterialLut.java)、上传 `GpuMaterialTable`、在构网期逐面执行 [TerrainMaterials.java](../../../src/client/java/dev/luciora/client/terrain/TerrainMaterials.java) 材质查表与 `unshade()` 四通道除法还原纯体素 AO、每帧计算 [PoseHistory.java](../../../src/client/java/dev/luciora/client/world/PoseHistory.java) 历史矩阵与 288B `Environment` 扩展块；同时在 VS（[builtin_terrain_shaders.cpp](../../../native/src/shader/builtin_terrain_shaders.cpp)）中承受原版 `32B 面头 → b.y 跳转 128B 烘焙字典` 的两跳串行依赖访存（Dependent Memory Fetch，每顶点 4 次 `uint4` 读取，其中烘焙法线与面头后 8B 完全弃用）。
     - **未来物理管线背负的原版包袱**：原版 `32B` 面头中的 CPU 光照引擎 `BlockLight / SkyLight` 衰减阴影范围（8B/Quad）与揉入了维度假方向乘数的烘焙 `brightness`（4B/Quad），在具备真实天体阴影与体素/点光源光照的管线中纯属冗余且污染物理着色。
3. **分页地形跨页提交尚未解锁 SM 6.5 / Vulkan 1.2 Bindless**：
   - 32 视距飞行时可见地形分散在 30～40 个 `64 MiB / 16 MiB` 分页缓冲中，[world_renderer.cpp](../../../native/src/world/world_renderer.cpp) 仍按页分配并切换 `ShaderParameterSet` 循环提交多次 `DrawIndexedIndirect`。而当前运行线已抬升至 D3D12 SM 6.5 与 Vulkan 1.2，上游 `LuisaCompute` 原生 Codegen 已内置 `BindlessArray` 支持，`RadRay` 亦已探测 `DescriptorIndexing`，仅差最后一步 RHI 描述符表接线。
4. **Release 模式无条件运行 `luciora-scene` 旁路校验双写**：
   - [SceneResources.java](../../../src/client/java/dev/luciora/client/SceneResources.java) 只要定位到打包内的 `luciora-scene` 动态库，即便在 Release 自定义 RHI 运行态且未开启 `-Dluciora.verify=true` 时，仍每帧在主线程同步登记全部资源并向 `NativeSceneSink` 提交整帧场景校验，白耗约 `0.3–0.5 ms/帧` 主线程时间。

### 1.2 锁定的六项架构决策

经针对性审视与取舍（明确**排除**工作量巨大且存在模组方块模型/连接纹理兼容隐患的“全套 C++ 原生体素构网替代 `SectionCompiler`”方案），锁定以下六项决策：

1. **`WorldPipeline` 与 `Improved Transparency` 统一改为启动期锁定（重启生效）**：
   - 管线选择与原版 `Improved Transparency` 开关均在客户端启动创建设备时一次性锁定，运行期修改需重启游戏生效；彻底废除运行期跨管线热切与运行期 `ORDERED ↔ OIT` 模式跳变状态机。
   - 单条管线内部的业务参数与 AOV 调试视图（`config/luciora-pipelines.json` 及 `/luciora pipeline reload|config`）以及材质表数值（`/luciora materials reload`）继续保留运行时秒级热重载。
2. **确立单向无环的五阶段加载周期（Phase 0 → Phase 4），并在资源加载末尾提前预审/JIT 预热模组 `RenderPipeline`**：
   - 严禁在 Mixin 织入期（Phase 0，DLL 尚未加载）查询 C++ 管线属性；统一在 `LucioraGpuDevice` 创建期（Phase 1）实例化唯一 `WorldPipeline` 并冻结全进程恒定的 `ExtractionProfile`；
   - 在 `ShaderManager.apply`（Phase 2）遍历全部已注册的 Mojang `RenderPipeline`，提前执行 `Pipelines.trusted()` 准入预审与 SPIR-V/DXIL 预编译预热（消灭进世界后的首次编译卡顿并前置锁定 L3 准入）；同时保留 [LevelMaterialsMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/LevelMaterialsMixin.java) 现有的帧间 `epoch(true) + allChanged()` 降级兜底，防御极少数在渲染分支内动态 `new RenderPipeline` 偷读地形缓冲的极端情况（当帧拦截该未知绘制读取私有驻留页，下一 Tick 重建回 L1）。
3. **保留 Java `SectionCompiler` 构网前端，放宽纯原版 L3 驻留缓冲的原版字节兼容束缚**：
   - 构网期继续运行原版模型、流体、群系染色与 Fabric FRAPI 构网扩展以保证 100% 模组方块兼容；
   - 在纯原版 L3 下，不再要求 `Luciora.WorldPage` 二进制兼容 Mojang `terrain.vsh`；地形调试线框统一收归 RHI `ManagedTerrain` 自身的 `PolygonMode::Line` PSO 原地绘制，不再退回原版 `terrain.vsh`。
4. **声明式 `ExtractionProfile` + FFM 构网封口直调 C++ `PackSection` 自产自销**：
   - 每条 C++ `WorldPipeline` 在自身实现单元内成对定义 **`ExtractionProfile`（粗粒度数据源启停掩码 + 线程安全纯函数 `PackSection`）** 与 **Luisa 着色器 / RDG 图**：
     - Java 工作线程在 `SectionCompiler.compile` 完成标准构网准备封口时，经 FFM 零拷贝传入堆外 `ByteBuffer` 指针调用当前管线的 C++ `PackSection`（可启用 AVX2 SIMD）直接重编码写入 [TerrainStaging.java](../../../src/client/java/dev/luciora/client/terrain/TerrainStaging.java) Slab——**新增自定义几何布局的 C++ 管线零 Java 构网逻辑改动**；
     - 对 `TRANSLUCENT` 层保持 `0..N-1` 的 Quad 槽位序号不变，利用硬件 Indexed Draw 传入 VS 的 `SV_VertexID >> 2 == originalQuadIndex` 数学性质，**零改动天然兼容原版后台线程的半透明 `Index-Only Resort`**；
     - 外部渲染器（Sodium）维持 `Request ↔ Granted` 双向协商：不侵入其私有 20B 构网，实授 `ExternalTerrain`（`VK_INDIRECT` + 按需 `AtlasMaterialLut`），不满足管线硬依赖（`RequiredCapabilities`）时在启动/进世界纪元安全告警并回退 `luciora:vanilla`。
5. **以 `luciora:vanilla` 作为首个极致精简自定义形状实战用例**：
   - 三条内置管线形成完整契约对照矩阵：
     - `luciora:passthrough`：`NATIVE_RAW`（零转码保留原版 `32B+128B` 字典布局，守住原版直通对照基线）；
     - `luciora:vanilla`：**`VANILLA_SLIM`**（消除字典二次跳转，合并网格偏移与局部顶点坐标，砍掉法线、`MaterialID`、PBR 标志与纯体素 AO，压为单跳紧凑格式，仅保留量化坐标 + 图集 UV + 原版烘焙 `brightness`/可选 `tint` + 原版 `lightmap` 光照阴影范围；同时关停 PBR 图集、`AtlasMaterialLut`、`GpuMaterialTable`、`TerrainMaterials.unshade()`、`PoseHistory` 与 `Environment` 提取）；
     - `luciora:modern`：开启完整材质/PBR/环境/时域流，并为后续 M3.1/M3.2 切换至剔除原版 `lightmap` 与假方向 `brightness` 的定长 Cluster SoA 热冷双流就位。
6. **Release 默认关闭 `luciora-scene` 旁路双写，并协同 `RadRay` 解锁 SM 6.5 / Vulkan 1.2 Bindless**：
   - Release 自定义 RHI 运行态默认不创建 `NativeSceneSink`（仅 `-Dluciora.verify=true` 或 `backend == mojang` 原生场景校验模式启用）；
   - 协同 `RadRay` 补齐可变容量 / Partially-Bound 描述符表原语并接出 Luisa 原生 `BindlessArray`，将全视距多页常驻地形合并为每层单次间接绘制。

---

## 2. 五阶段单向加载周期与生命周期契约（Phase 0 → Phase 4）

整个客户端从 JVM 启动到稳态帧循环严格遵循单向无环的数据流与契约冻结次序：

```mermaid
flowchart TD
    P0["Phase 0: Mixin 织入期 (TerrainPlugin)\n读 luciora.json 静态快照与 Mod 列表\n核验原版地形类字节码，不触碰 Native DLL"]
    P1["Phase 1: 设备与管线冻结期 (LucioraGpuDevice 构造)\n查询 C++ WorldPipelineRegistry 实例化唯一管线\n一次性冻结 ExtractionProfile 与 ImprovedTransparency 快照\n按 VERIFY / backend 决定是否启用 NativeSceneSink"]
    P2["Phase 2: 资源构建与管线预审期 (SpriteLoader / ShaderManager.apply)\n按 ExtractionProfile 按需构建 PBR 图集 / AtlasMaterialLut / GpuMaterialTable\n遍历已注册 Mojang RenderPipeline 完成准入预审与 SPIR-V/DXIL 预热"]
    P3["Phase 3: 世界纪元准入期 (setLevel / reload -> GpuWorldScene.epoch)\n结合 TerrainGate 与 ExtractionProfile 协商实授 GrantedProfile\n原版 L3 初始化管线专属布局页表与 Bindless 注册"]
    P4["Phase 4: 稳态构网与帧循环 (SectionCompiler + WorldScene)\n工作线程 FFM 直调 C++ PackSection 产出管线专属几何流\n主线程仅提取已开启动态流，RHI 自管线框与单次 Bindless MDI"]

    P0 --> P1 --> P2 --> P3 --> P4
```

| 阶段 | 源码锚点 | 冻结产出与硬不变量 |
| --- | --- | --- |
| **Phase 0** | [TerrainPlugin.java](../../../src/client/java/dev/luciora/client/mixin/TerrainPlugin.java) | 仅依据 `LucioraConfig.current()` 的 `backend`、`managedWorld` 及字节码契约决定织入集合；严禁加载或调用 Native 库。 |
| **Phase 1** | [LucioraGpuBackend.java](../../../src/client/java/dev/luciora/client/renderpearl/LucioraGpuBackend.java) → [LucioraGpuDevice.java](../../../src/client/java/dev/luciora/client/renderpearl/LucioraGpuDevice.java) | `WorldPipeline` 实例、激活管线 ID、`ExtractionProfile` 与会话 `improvedTransparency` 布尔值在此刻**永久冻结**（早于任何 `GpuTexture` / `TextureAtlas` 创建）。未知管线 ID 告警并确定性回退 `luciora:vanilla`。 |
| **Phase 2** | [SpriteLoaderMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/SpriteLoaderMixin.java) · [TextureAtlasMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/TextureAtlasMixin.java) · [ShaderManagerMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/ShaderManagerMixin.java) | 未被 `ExtractionProfile` 请求的重型 GPU 资产（PBR `_n`/`_s` 图集、`AtlasMaterialLut`、`GpuMaterialTable`）零分配、零上传；全量已登记 `RenderPipeline` 完成预审与编译缓存落盘；`F3+T` 同步热重载 `luciora-pipelines.json`。 |
| **Phase 3** | [LevelMaterialsMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/LevelMaterialsMixin.java) · [GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java) | 协商产出本纪元 `GrantedProfile`。若激活管线声明了不可降级的 `RequiredCapabilities` 而当前环境（如安装 Sodium 或资源包改写地形 GLSL）无法满足，拒绝该管线 L3 接管并明确记录原因。 |
| **Phase 4** | [SectionCompilerMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/SectionCompilerMixin.java) · [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java) · [Renderer](../../../native/src/session/renderer.h) | 会话内无管线切换、无 OIT 模式切换；线框直接走 `ManagedTerrain` 线框 PSO；若遭遇 `0.1%` 运行期动态 `new RenderPipeline` 地形冲突（`hot`），当帧跳过未知地形读取私有页，下一 Tick `allChanged()` 退回 L1 原版缓冲。 |

---

## 3. 工作包 W1：C++ 管线注册表、启动期锁定契约与提前预审/JIT 预热

### W1.1 C++ `WorldPipelineRegistry` 与 `ExtractionProfile` C ABI（GPU ABI 81）

推进 [native/include/luciora/gpu.h](../../../native/include/luciora/gpu.h) 至 **`LUCIORA_GPU_ABI_VERSION 81u`**（同步更新 [native/tests/gpu_abi.c](../../../native/tests/gpu_abi.c)、[native/cmake/rhi.cmake](../../../native/cmake/rhi.cmake) 与 Java `NativeManifest` / `client.rhi.NativeBindings`）：

1. **提取与打包契约描述符（`luciora_gpu_extraction_profile`）**：
   - 定义提取流能力位掩码 `luciora_gpu_extraction_flags`：
     - `LUCIORA_GPU_EXTRACT_MATERIALS`（是否编译上传 `GpuMaterialTable` 并在构网期追踪方块/流体材质 ID）；
     - `LUCIORA_GPU_EXTRACT_PURE_VOXEL_AO`（是否在 `BlockModelLighter` / `TerrainMaterials` 中采集并执行 `unshade()` 还原纯体素四角 AO）；
     - `LUCIORA_GPU_EXTRACT_PBR_ATLASES`（是否扫描、解码、重采样并上传 `_n` / `_s` 伴生图集）；
     - `LUCIORA_GPU_EXTRACT_MATERIAL_LUT`（是否构建并上传 `R16_UINT` `AtlasMaterialLut`）；
     - `LUCIORA_GPU_EXTRACT_ENVIRONMENT`（是否每帧提取并编码 `LUCIORA_SCENE_EXT_ENVIRONMENT` / `SceneTag::Environment`）；
     - `LUCIORA_GPU_EXTRACT_TEMPORAL_HISTORY`（是否运行 `PoseHistory` 实体部件帧间配对并填充历史矩阵）；
     - `LUCIORA_GPU_EXTRACT_RESIDENT_360`（是否向 RHI 导出主视锥外的全量 360° 常驻区段页表，供后续太阳阴影等消费）。
   - 定义地形驻留布局标识 `luciora_gpu_terrain_layout`（如 `LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW = 0`、`LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM = 1`、`LUCIORA_GPU_TERRAIN_LAYOUT_MODERN_CLUSTER_SOA = 2`），结构体携带 `struct_size`、`canvas_mode`、`transparency_model`、`terrain_layout`、`preferred_streams`、`required_capabilities` 与 `quad_stride_bytes`。
2. **C++ 管线静态注册表（`native/src/world/world_pipeline_registry.{h,cpp}`，严守 1:1 配对）**：
   - 以 `WorldPipelineDescriptor`（含 `Id`、静态 `ExtractionProfile`、工厂函数 `Create`）注册表取代 [world_pipeline.cpp](../../../native/src/world/world_pipeline.cpp) 硬编码分支；
   - 在 `gpu.h` 提供已注册管线枚举查询接口 `luciora_gpu_list_world_renderers` 与启动期一次性绑定接口（绑定成功后锁定 `Renderer` 会话内的唯一 `WorldPipeline` 实例，二次切换直接返回 `LUCIORA_STATUS_FAILED`）。

### W1.2 Java 启动配置解绑、OIT 快照锁死、线框原生化与 `RenderPipeline` 预热

1. **配置与命令更新**：
   - 修改 [LucioraConfig.java](../../../src/client/java/dev/luciora/client/config/LucioraConfig.java)：将 `worldPipeline` 校验放宽为非空合法 `namespace:path` 标识符（默认 `"luciora:vanilla"`），存在性交由 Phase 1 `LucioraGpuDevice` 向 Native 注册表核验（未知 ID 告警并回退 `"luciora:vanilla"`）；
   - 修改 [LucioraClientMod.java](../../../src/client/java/dev/luciora/client/LucioraClientMod.java)：新增 `/luciora pipeline list`（列出全部已注册 C++ 管线、当前锁定管线及其实授 `ExtractionProfile`，提示切换管线需修改 `config/luciora.json` 并重启）；移除 [SceneTelemetry.java](../../../src/client/java/dev/luciora/diagnostics/SceneTelemetry.java) 中的运行期切管线接口 `PipelineControl`。
2. **锁死 `Improved Transparency` 启动期快照与原生线框接管**：
   - 在 Phase 1 捕获客户端初始 `improvedTransparency` 状态并在自定义后端激活期间固定 `GameRenderer` / `OptionsRenderState` 的透明路径返回值（玩家在设置界面变更该项时输出一次重启生效提示）；
   - 在 `ManagedTerrain` 中接入 `wireframe` 标志（通过 [rhi_pipeline_library.cpp](../../../native/src/program/rhi_pipeline_library.cpp) `SetPolygonMode` 创建 `PolygonMode::Line` PSO 变体），移除 [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java) 中因 `wireframe` 将受管地形退回原版 `terrain.vsh` 的分支。
3. **Phase 2 已注册 `RenderPipeline` 提前预审与 JIT 预热**：
   - 在 `RenderPipelines` / `RenderPipeline` 构造登记处维护已声明管线弱引用集，于 [ShaderManagerMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/ShaderManagerMixin.java) `apply` 完成时统一遍历执行 `Pipelines.trusted(pipeline, activeSource)` 准入审计及外部着色器缓存预编译；
   - 加固 `hot` 极端兜底：当自定义地形布局激活且某帧中途首次遇到未知地形消费者触发 `TerrainGate.veto` 时，当帧阻断该外来绘制绑定私有格式 `Luciora.WorldPage`，由下一 Tick `LevelMaterialsMixin` 重建回 L1 原版缓冲。

---

## 4. 工作包 W2：Release 关闭 `luciora-scene` 旁路双写与按需数据源门控

### W2.1 `SceneResources` 旁路校验门控与遥测解耦

1. **按运行角色精确启停 `NativeSceneSink`**：
   - 修改 [SceneResources.java](../../../src/client/java/dev/luciora/client/SceneResources.java)：仅在 **`SceneResources.VERIFY`（`-Dluciora.verify=true`）为真**，或 **`LucioraConfig.current().backend().equals("mojang")`（独立场景提取器/旁路基准模式）** 时才加载 `luciora-scene` 并创建 `NativeSceneSink`；
   - 在普通 Release 自定义 RHI（`d3d12` / `vulkan` 且未开启 `luciora.verify`）下，`sink == null`：跳过 `registerBuffer` / `registerTexture` / `unregister`、`TRANSIENT` 列表维护、`setMaterialTable` / `upsertRigidMesh` 向 `sink` 的镜像同步、以及帧末 `sink.submit(WorldScene.WRITER)` 与仅服务于 `luciora-scene` 的 `SceneFrameWriter` 冗余序列化。
2. **基准驱动适配**：
   - 修改 [Benchmark.java](../../../src/harness/java/dev/luciora/harness/benchmark/Benchmark.java) 与 [BenchmarkTelemetry.java](../../../src/harness/java/dev/luciora/harness/benchmark/BenchmarkTelemetry.java)：仅当 `luciora-scene` 实际启用（旁路基准 `tools/benchmark.py` 或显式 `-Dluciora.verify=true`）时才核对 `SceneTelemetry.latest()`；Release RHI 性能审计（`tools/rhi_audit.py`）直接消费前端提取计数与 `LucioraTelemetry` 退休 GPU 批次指标，确保零旁路校验污染。

### W2.2 `ExtractionProfile` 驱动的零死数据提取门控

在 Java 客户端各提取子系统读取 Phase 1 冻结的 `ExtractionProfile`（当 `backend == mojang` 或开启 `-Dluciora.verify=true` 全量契约探针时，默认按全量校验或当前锁定管线配置执行）：

- **图集与材质侧**：
  - `LUCIORA_GPU_EXTRACT_PBR_ATLASES == 0` 时，[PbrAtlases.java](../../../src/client/java/dev/luciora/client/material/PbrAtlases.java) 直接跳过 `_n.png` / `_s.png` 资源查找、解码、Mip 生成与伴生纹理分配；
  - `LUCIORA_GPU_EXTRACT_MATERIAL_LUT == 0` 时，跳过 [AtlasMaterialLut.java](../../../src/client/java/dev/luciora/client/material/AtlasMaterialLut.java) 构建与上传；
  - `LUCIORA_GPU_EXTRACT_MATERIALS == 0 && LUCIORA_GPU_EXTRACT_PURE_VOXEL_AO == 0` 时，[SectionCompilerMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/SectionCompilerMixin.java) 与 [BlockModelLighterMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/BlockModelLighterMixin.java) 短路跳过 `TerrainMaterials` 逐方块查表与 `unshade()` 计算，[GpuMaterialTable.java](../../../src/client/java/dev/luciora/client/renderpearl/GpuMaterialTable.java) 不分配设备缓冲。
- **每帧动态流侧**：
  - `LUCIORA_GPU_EXTRACT_TEMPORAL_HISTORY == 0` 时，[ModelCapture.java](../../../src/client/java/dev/luciora/client/world/ModelCapture.java) 短路跳过 `PoseHistory` 配对与双精度位移差计算；
  - `LUCIORA_GPU_EXTRACT_ENVIRONMENT == 0` 时，[WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java) 跳过 `extractEnvironment` 与 `CommandTape` `SceneTag::Environment` 子块写入。

---

## 5. 工作包 W3：FFM 构网封口 `PackSection` 闭环与 `luciora:vanilla` 极简布局实战

### W3.1 FFM 后台无锁 `PackSection` 构网封口通道

1. **跨 ABI 无锁区段打包接口**：
   - 在 [gpu.h](../../../native/include/luciora/gpu.h) 增加纯无锁（线程安全、可在任意 Java 构网工作线程并发调用、无设备状态依赖）的区段几何打包入口 `luciora_gpu_pack_terrain_layer`：
     - 输入：`terrain_layout`、`luciora_terrain_layer`、源原版构网堆外缓冲 `(src_ptr, src_bytes, face_count)`、以及由 C++ 写入的目标预留堆外缓冲或两段计算（`luciora_gpu_measure_terrain_layer` 计算精确字节数 → Java 从 [TerrainStaging.java](../../../src/client/java/dev/luciora/client/terrain/TerrainStaging.java) Slab 一次 `reserve` 目标切片 → `luciora_gpu_pack_terrain_layer` 原位编码写入并输出区段局部 `AABB[6]` 与 7 朝向 `(start_quad, quad_count)` 分桶表）。
   - **一步消除双遍扫描与临时拷贝**：原本 Java 侧先跑一遍 `FaceBuckets.analyze` 算包围盒和原地交换面头、再在 `TerrainStaging.stage` 整块 `copyFrom` 一次；改为 C++ `PackSection` 后，**直接在从 `SectionBufferBuilder` 拷入 `TerrainStaging` Slab 的同一次线性扫描中完成包围盒计算、7 朝向分桶重排（仅 `SOLID` / `CUTOUT`）与紧凑顶点格式编码**，内存带宽反而比原来少一趟读写！
2. **半透明 `Index-Only Resort` 零改动保持**：
   - 对 `LUCIORA_TRANSLUCENT` 层，`PackSection` 严格保持输入第 `q`（`0 <= q < face_count`）个 Quad 在输出紧凑数组中的下标仍为 `q`；原版后台重排线程异步更新自定义 `IndexBuffer`（索引值 `4 * q + corner`）时，VS 通过 `quadIdx = SV_VertexID >> 2` 与 `corner = SV_VertexID & 3` 直接寻址紧凑记录 `packedQuads[quadIdx]`，无需重编顶点。

### W3.2 `luciora:vanilla` 专属极简布局（`VANILLA_SLIM`）与着色器配对

将 `luciora:vanilla` 打造为第一个真正裁剪全部非必要数据的自定义布局实战管线：

1. **`luciora:vanilla` 的 `ExtractionProfile` 声明**：
   - `canvas_mode = LUCIORA_GPU_CANVAS_LDR`；
   - `transparency_model = LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED`；
   - `terrain_layout = LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM`；
   - `preferred_streams = 0u`（**全关**材质表、纯体素 AO、PBR 图集、`MaterialLut`、`Environment`、`TemporalHistory`、`Resident360`）。
2. **`VANILLA_SLIM` 紧凑单跳几何编码（零字典二次跳转）**：
   - 在 `PackSection` 中直接解引原版 `32B 面头 + 128B 烘焙字典`，将面网格偏移与烘焙局部顶点坐标合并，彻底丢弃二级字典结构、烘焙法线、`material_id`、`pbr_flags` 与纯体素 `ao`，并在打包期将 `baseColor * brightness * optionalFabricTint` 预乘合成为最终四角 `RGBA8_UNORM`（消除 VS 内的 `extended` 动态分支与颜色乘法）；
   - 按 `uint4`（16B）对齐编码连续 Quad 记录（保持任意斜面/楼梯/旋转植物模型与大图集 RGSS 亚纹素采样精度）：
     - **基础字段集**：区段内定点量化坐标 `uint16 × 3`（覆盖 `[-2.0, +18.0]` 格外溢范围，步长约 `0.3 mm`）、原版光照阴影范围 `lightmap`（`blockLight8 | skyLight8`，`uint16`）、预乘顶点色 `RGBA8_UNORM` 及图集 UV；
     - **对齐布局定型**：提供 `64 Bytes/Quad`（`4 × uint4`，采用 `float32` 基准 UV + `float16` 角偏移或高精定点 UV，单顶点 1 次 `uint4` 加载）与 `80 Bytes/Quad`（`5 × uint4` SoA-in-Quad，保留四角原生 IEEE `float32 × 2` UV 零量化假设）两档对齐候选，在 W3 单测中以 `8192²` 图集 + RGSS 采样零视觉退化为准绳选定最窄格式；
   - **VS 指令精简**：`ShadeVanillaSlimVertex` 按 `quadIdx = SV_VertexID >> 2` 与 `corner = SV_VertexID & 3` 直接单跳连续读取，省去原版先读面头取 `b.y` 再跨段追逐字典顶点的串行访存延迟。
3. **`luciora:passthrough` 与 `luciora:modern` 配对**：
   - `luciora:passthrough` 绑定 `NATIVE_RAW`（`PackSection` 仅做一次拷贝与 `FaceBuckets` 7 桶分区，维持 `32B+128B` 原版布局）；
   - `luciora:modern` 现阶段先绑定完整材质/PBR/环境流与 `NATIVE_RAW`（或同步预留 `MODERN_CLUSTER_SOA` 枚举入口），待 M3.1 Thin G-Buffer 与 M3.2 CSM 阴影开发时直接在其自有 `PackSection` 中落定剔除 `lightmap` 的热冷双流。
4. **Harness 探针契约感知适配**：
   - 更新 [TranslucencyProbe.java](../../../src/harness/java/dev/luciora/harness/TranslucencyProbe.java)（移除运行期切 `passthrough` 与运行期改 OIT 步骤，改为验证线框原生切换与独立启动配置）、[TerrainAudit.java](../../../src/harness/java/dev/luciora/harness/TerrainAudit.java)、[GeometryAudit.java](../../../src/harness/java/dev/luciora/harness/GeometryAudit.java) 与 [ProbeStats.java](../../../src/harness/java/dev/luciora/harness/ProbeStats.java)，按当前冻结管线的 `ExtractionProfile` 精确核验对应启用项。

---

## 6. 工作包 W4：协同 `RadRay` 解锁 SM 6.5 / Vulkan 1.2 Bindless 与全视距单次间接绘制

### W4.1 上游 `RadRay` 最小正交 Bindless 描述符表扩展

基于 `caps.Features.DescriptorIndexing == true`（D3D12 SM 6.0+ Resource Binding Tier 2/3 与 Vulkan 1.2 Core `descriptor_indexing`），向上游 `RadRay` 提交最小闭环 PR 并更新 [dependencies.lock.json](../../../dependencies.lock.json)：

1. **可变容量 / Partially-Bound Bindless 参数集**：
   - 在 `radray::gpu` 中支持无界 / Partially-Bound 描述符数组绑定（D3D12 独立 `space` 无界 SRV Descriptor Table；Vulkan `VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT` + `VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT` / Runtime Array，按需开启 `UPDATE_AFTER_BIND` 或按双帧槽快照更新）；
   - 支持在同一 Bindless 表中按槽位索引批量写入 `RawBuffer`（`ByteAddressBuffer`）与 `TextureView*`（`Texture2D`），对齐上游 `LuisaCompute` `BindlessArray` 的底层槽位约定；
   - 同步移除本仓 [rhi_pipeline_library.cpp](../../../native/src/program/rhi_pipeline_library.cpp) 中旧路径留下的 Vulkan `RawBuffer Count > 1` 拦截分支。

### W4.2 接通 Luisa 原生 `BindlessArray` 与 `ManagedTerrain` 单次间接提交

1. **编译器与绑定层接线**：
   - 在 [luisa_compiler.h](../../../native/src/shader/luisa_compiler.h)、[luisa_dsl_compile.cpp](../../../native/src/shader/luisa_dsl_compile.cpp)、[luisa_program.cpp](../../../native/src/program/luisa_program.cpp) 与 [luisa_pass.h](../../../native/src/pipeline/luisa_pass.h) 中新增 `LuisaBindlessArrayTag`（`LuisaParamKind::BindlessArray`），直接对接上游 `luisa-compute-dxil-codegen`（`dxil_codegen/bindless.cpp`）与 `luisa-compute-spirv` 已实现的原生 `BindlessVar` 代码生成；
   - 在 [native/tests/luisa_rhi.cpp](../../../native/tests/luisa_rhi.cpp) 补充 `BindlessVar::buffer<uint4>(slot).read(idx)` 与 `BindlessVar::tex2d(slot)` 在非均匀下标下的 DXIL（SM 6.5）与 SPIR-V（Vulkan 1.2）双端验证器单测。
2. **全视距分页地形单次提交收敛**：
   - 在 `WorldRenderer` / `ManagedTerrain` 中将当前世界所有活跃常驻几何页统一登记进世界级 `BindlessArray`（页满新增或释放时更新对应槽位），在 `TerrainHeader` 实例头中写入该区段所属的 `pageBindlessSlot`；
   - 地形 VS 通过 `heapPages.buffer<uint4>(in.PageSlot).read(...)`（自动带 `NonUniformResourceIndex`）跨页无感寻址；
   - **彻底消除 `ManagedTerrain` 按缓冲页切分批次与循环切换 `ShaderParameterSet` 的开销**：`SOLID` 与 `CUTOUT` 全视距无论跨越 25 页还是 60 页，均收敛为**每层单次 `DrawIndexedIndirect`（或 GPU Culling 下的 `DrawIndexedIndirectCount`）**；经典保序 `TRANSLUCENT` 在统一 32-bit 索引页（或 GPU 生成排序索引）下同样消除因顶点跨页导致的批次断裂！

---

## 7. 施工次序与待执行验收门禁

严格遵循 **`W1 → W2 → W3 → W4`** 四个独立可编译、可验证、可回退的增量阶段推进（其中 `W1`～`W3` 对上游 `RadRay` / `LuisaCompute` 保持 **0 改动**，仅 `W4` 包含 1 个经单测验证的 `RadRay` Bindless 最小闭环 PR）：

| 验收维度 | 待执行门禁标准 |
| --- | --- |
| **代码规范与分层边界** | `.clang-format`、`.clang-tidy`、Checkstyle（零通配符导入）、`LayeringTest` 单向包边界与 Python `tools/tests` 全部零警告通过；Native 新增单元严守 `.h`/`.cpp` 1:1 配对、无二段式 `Init`、无非授权 `using namespace`。 |
| **五阶段生命周期与启动锁定（W1）** | `config/luciora.json` 配置未知管线 ID 安全告警并回退 `luciora:vanilla`；`/luciora pipeline list` 准确反映注册表与冻结 `ExtractionProfile`；运行中拨动 `Improved Transparency` 不引发半透明崩溃且保持启动期渲染路径；L3 地形线框在 D3D12 / Vulkan 下由 RHI 原生线框 PSO 正确渲染；`ShaderManager.apply` 完成已注册管线预热，10 项 `ConflictProbe`（含 `hot`）全部通过。 |
| **Release 去校验与按需门控（W2）** | Release 自定义后端运行日志与堆内存确认 `luciora-scene` 未初始化、`luciora:vanilla` 下 `PbrAtlases` / `AtlasMaterialLut` / `GpuMaterialTable` 分配数为 `0`；`-Dluciora.verify=true` 与 `backend=mojang` `nativeTestDebug` / `nativeTestRelease` 全部通过。 |
| **`VANILLA_SLIM` 视觉等价（W3）** | [tools/scene_gate.py](../../../tools/scene_gate.py) 在 D3D12 / Vulkan × `luciora:vanilla`（`VANILLA_SLIM`）与 `luciora:modern` 下对比同源 Mojang 参考图全部满足 RGB `MAE < 3.0`，半透明走动触发 `Index-Only Resort` 画面与驱动验证层 `0` 错误。 |
| **SM 6.5 Bindless 与合批（W4）** | `gpu.luisa_rhi` 新增 Bindless 用例双端校验通过；D3D12 与 Vulkan 验证层开启下跑通 `scene_gate.py` `0` 错误/警告；32 视距 Tideworn 实测 `SOLID` 与 `CUTOUT` 受管地形提交次数收敛至每层 `1` 次间接绘制调用。 |
| **Tideworn 原地基准量化对比** | 在同一 Tideworn 原存档（严禁复制地图，固定同一晴天正午 `commands` 预设）正反序配对复测 `d356715` 基线与新构建：量化归档 `luciora:vanilla` 的主线程帧耗时降幅、地形常驻页显存降幅、GPU 世界阶段耗时降幅及 `terrainCalls` / `bindCalls` 收敛证据。 |
