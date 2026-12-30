# Luciora 纯原版旗舰管线架构瘦身、高层接管与性能优化实施计划

## 目标、基线与顶层架构决策

本计划基于 `f:\mc\Luciora` 当前基线 `96112bd`、RenderDoc 1.47 / NVIDIA Nsight Graphics 2026.4.1 实测诊断、跑图基准（`Tideworn` / `Metcalf City`）以及 OpenCode `gpt-6.3-astra#xhigh` 全链路沙盘推演报告 [pure_vanilla_roadmap_dryrun_astra.md](2026-12-30-titan-pure-vanilla-roadmap-astra-dryrun.md) 制定，确立**彻底剥离第三方模组兼容包袱、转向 Iris 式纯原版高层世界渲染阶段显式接管，并系统解决 CPU / 1% Low 帧、GPU 核心热点与时域物理画面闭环**的完整施工路线。

> [!IMPORTANT]
> **已拍板锁定的五项顶层决策**
> 1. **彻底清退第三方 Mod 兼容与零信任防御体系**：不再考虑 Sodium 等任何外部渲染/地形模组兼容性，彻底删除外部地形 Provider、Sodium UI/后端钩子、无人消费的 [AtlasMaterialLut.java](../../../src/client/java/dev/luciora/client/material/AtlasMaterialLut.java)、ASM 字节码契约审查、Shader 第三方来源溯源、运行期 `L1/L2/L3` 动态降级、`0A ↔ 0B` 逐帧画布否决回退与 [ConflictProbe.java](../../../src/harness/java/dev/luciora/harness/ConflictProbe.java) 合成毒丸测试（开发阶段不在 [fabric.mod.json](../../../src/main/resources/fabric.mod.json) 强制添加 `breaks` 硬拦截），并同步修订 [AGENTS.md](../../../AGENTS.md)。
> 2. **防断层施工次序（先立纯原版高层阶段脊梁，再拆 `0A/0B` 旧壳）**：推演证实当前 `Prelit0A`、`CanvasPolicy` 双目标派生与 `ManagedLayers` 空壳锚点正隐式承接大量纯原版合法非刚体绘制与地形纹理绑定。因此必须**先清退无耦合外围（Sodium / 外部地形 / `AtlasMaterialLut` / 字节码溯源）→ 在 MC 26.4.1 `FrameGraphBuilder` 真实执行期建立纯原版显式阶段协议、无锚点地形描述符与固定 `HDR Forward` 通道 → 验证纯原版全要素贯通后，一次性彻底铲除 `0A/0B`、`CanvasPolicy`、`Prelit0A` 与 `ForwardOrdered0A`**。
> 3. **透明模式策略**：`luciora:titan` 首版在启动期固定锁定**经典有序透明**（同步 `OptionsRenderState`、`GameRenderer.useImprovedTransparency()`、区段打包布局、Native `TransparencyModel` 与视频设置 UI 状态展示，不执行原版 5-Subpass OIT），后续在 Titan 内部演进自有物理水体与透明策略。
> 4. **多管线与校验边界保留**：保留 `Mojang backend`（原版参考 + 可选 `-Dluciora.verify=true` `luciora-scene` 校验，校验绝不改变生产渲染结果）以及 Luciora RHI 下的 `luciora:passthrough`（LDR 原始直通对照）和 `luciora:vanilla`（LDR 有序常驻地形加速）；`luciora:titan` 为固定纯原版 HDR + `TITAN_CLUSTER_SOA` + 高层阶段 RDG 旗舰路径。
> 5. **外部仓库边界与已落地成果继承**：开工前将本机只读的 `F:\cpp\LuisaCompute` 检出回 [dependencies.lock.json](../../../dependencies.lock.json) 锁定的 `63e79e1aa37be42440aef3bfdc78b8e14989a120`（严禁修改 LuisaCompute，发现问题记入台账汇报）；允许按需修改上游 `F:\cpp\RadRay`（当前 `4c451af8`）并推进锁文件。完整保留已落地的 `CP-01` 截帧保护、`CP-02` 零依赖日志 Sink、`CP-03` 异步重载代际管理核心、`CP-04` 物理裂纹衰减公式及 `CP-05` `DirtySectionJournal` + 提交后 `CommitFrameState()` 底座。

```mermaid
flowchart TD
    P0["Phase 0: 环境对齐、AGENTS.md 更新、外围兼容清退与协作线程 Bug 止血"] --> P1["Phase 1: FrameGraph 执行期显式阶段接管、固定 HDR Forward 与彻底铲除 0A/0B"]
    P1 --> P2["Phase 2: CPU 提交、PSO 预热、32-bit 半透明大页、簇延迟物化与锁/GC 削峰"]
    P2 --> P3["Phase 3: DisplayResolve 拆分、RadRay 显存复用、VSM/ShadowResolve 与金字塔削峰"]
    P3 --> P4["Phase 4: 统一时域底座 (TAA+阴影降噪)、洞穴曝光/云/手部、HDR 水体与材质四档预设"]
```

---

## 分阶段文件级实施方案与避坑契约

### Phase 0：环境锁对齐、守则重构、外围兼容清退与现存协作内核止血

#### 0.1 外部依赖对齐、[AGENTS.md](../../../AGENTS.md) 纯原版守则更新与 `FullWorkgroups` 越界早退修复

- **环境对齐**：确认 `F:\cpp\LuisaCompute` 工作树干净后执行 `git checkout 63e79e1aa37be42440aef3bfdc78b8e14989a120`，确保 Gradle 原地依赖提交校验与 `build/rhi` 预装 SDK 100% 一致。
- **更新 [AGENTS.md](../../../AGENTS.md)**：
  - 废除旧“尊重外部渲染器数据所有权”、“下层禁止依赖模组身份”、“无法证明安全时保留原始语义回退 `0B`”兼容守则；
  - 确立**纯原版排他接管、高层渲染阶段显式路由、零逐帧兼容降级**新架构守则；同时完整保留场景 ABI v12 单调资源契约、`platform.h` 平台集中隔离、`src/client` 与 `src/harness` 物理隔离、Java 单向包分层、C++20 `.h`/`.cpp` 1:1 配对 / `static Create` RAII / 零 `<luisa/...>` 跨界泄露 / C ABI 状态码以及原地存档基准等硬规则。
- **先行修复 LuisaCompute 自动越界早退引发的协作线程 Bug（推演 `P0-14`）**：
  - **根因**：LuisaCompute DXIL / SPIR-V 后端在 Kernel 入口前自动生成 `dispatch_id >= dispatch_size` 早退；[luisa_pass.cpp](../../../native/src/pipeline/luisa_pass.cpp) 虽将物理线程组数向上取整，但传入的逻辑 `dispatch_size` 仍为原始宽高，导致 `1920×1080`（`1080 % 16 = 8`）或非 8 倍数窗口下 [titan_post_process.cpp](../../../native/src/world/titan_post_process.cpp) 的 `Titan.LumHistogram`（`16×16`）与 [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp) 的 `Titan.TileClassify`（`8×8`）边缘组部分线程跳过 `Shared` 清零、回写与 `sync_block()`。
  - **修复**：在 [luisa_pass.h](../../../native/src/pipeline/luisa_pass.h) / [luisa_pass.cpp](../../../native/src/pipeline/luisa_pass.cpp) 提供显式整组补齐派发辅助（将逻辑线程数对齐至 `block_size` 整数倍，真实图像尺寸通过参数传入，组内全员执行 `Shared` 初始化与 `sync_block()`、仅有效像素读写图像），立即修正 `LumHistogram` 与 `TileClassify`，并在 [world_depth_test.cpp](../../../native/tests/world_depth_test.cpp) 增加 `1×1`、`7×7`、`17×17`、`1279×719`、`1920×1080` 协作完备性断言。

---

#### 0.2 清退 Sodium、外部地形与无人消费的 `AtlasMaterialLut`（推演 `P0-08` / `P1-01` / `P1-03`）

- **清退 Sodium 与外部地形全链路**：
  - 删除 [SodiumConfigIntegration.java](../../../src/client/java/dev/luciora/client/gui/SodiumConfigIntegration.java)、[SodiumDrawBackendMixin.java](../../../src/client/java/dev/luciora/client/mixin/backend/SodiumDrawBackendMixin.java)、[ExternalRhiProvider.java](../../../src/client/java/dev/luciora/client/terrain/ExternalRhiProvider.java)，收敛 [TerrainSource.java](../../../src/client/java/dev/luciora/client/terrain/TerrainSource.java) 为单一纯原版来源；清理 [ExtendedAtlasFeatureMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/ExtendedAtlasFeatureMixin.java) 的 Sodium 字符串目标与 [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java) 的外部地形分支；
  - 删除 Harness 中的 [SodiumProbe.java](../../../src/harness/java/dev/luciora/harness/SodiumProbe.java) 及 6 个 `Sodium*Mixin/Accessor`；清理 [build.gradle](../../../build.gradle)、`gradle.properties`、`gradle/native.gradle`、[fabric.mod.json](../../../src/main/resources/fabric.mod.json)（移除 `suggests.sodium` 与 `sodium:config_api_user`，不加 `breaks`）以及 [benchmark.py](../../../tools/benchmark.py)、[scene_gate.py](../../../tools/scene_gate.py)、`rhi_audit.py` 及其 Python 单测中的 Sodium 模式。
- **安全清退 `AtlasMaterialLut`（严格保护精确材质表与二进制协议稳定）**：
  - 删除 [AtlasMaterialLut.java](../../../src/client/java/dev/luciora/client/material/AtlasMaterialLut.java) 与 [AtlasMaterialLutTest.java](../../../src/test/java/dev/luciora/client/material/AtlasMaterialLutTest.java)，移除 [PbrAtlases.java](../../../src/client/java/dev/luciora/client/material/PbrAtlases.java) 中的 LUT 构建上传、[LucioraConfig.java](../../../src/client/java/dev/luciora/client/config/LucioraConfig.java) / [VideoSettingsMixin.java](../../../src/client/java/dev/luciora/client/mixin/option/VideoSettingsMixin.java) / 语言文件中的 `materialLut` 项，以及 [ExtractionProfile.java](../../../src/client/java/dev/luciora/diagnostics/ExtractionProfile.java) / [world_pipeline_registry.cpp](../../../native/src/world/world_pipeline_registry.cpp) 中的 `EXTRACT_MATERIAL_LUT` 请求；
  - **防误伤红线**：完整保留精确面头材质 ID、[MaterialTable.java](../../../src/client/java/dev/luciora/client/material/MaterialTable.java)、[GpuMaterialTable.java](../../../src/client/java/dev/luciora/client/renderpearl/GpuMaterialTable.java)、`_n/_s` PBR 伴生图集与动画、流体 UV 材质识别以及大气/Turquin/CORTAO 物理 LUT；同时确认 Fabric API / Indigo 在场时的 `SectionBufferBuilderMixin` 双 `addQuad` 面头写入点完好；
  - **两步式二进制退役（`P0-08`）**：在本步暂不改动 [bridge.h](../../../native/include/luciora/bridge.h)（136B 地形描述符）与 `CommandTape`（368B Scene Core）字节偏移，先将 LUT 槽固定写 `0` 并保持 `SemanticKind` 枚举整数值不前移（退役 `ExternalTerrain = 3`，保留 `ManagedTerrain = 4`、`CrumblingOverlay = 5`），待 Phase 1.1 新阶段协议落地时一次性统一升级 GPU ABI。

---

#### 0.3 分离原版工厂角色与重载代际管理，清退 `TerrainGate` / ASM 审查并锁定透明模式（推演 `P0-06` / `P0-09` / `P0-10` / `P1-02`）

- **重构 [Pipelines.java](../../../src/client/java/dev/luciora/client/world/Pipelines.java)**：
  - 保留 [PipelineFactoryMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/PipelineFactoryMixin.java) 的**原版工厂正向角色语义**（`terrain`、`entity`、`block`、`item`、`particle`、`crumbling`、`beaconBeam`、`text`、`lines`、`worldBorder` 等）与布局/混合/深度元数据识别；
  - 保留 `CP-03` 建立的 `ShaderSource` 异步资源重载代际管理（[SimpleReloadInstanceMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/SimpleReloadInstanceMixin.java)、[ShaderManagerMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/ShaderManagerMixin.java)、[PipelineCacheMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/PipelineCacheMixin.java)、有界预热队列及乱序/失败退休保护），同步递增 [ShaderProgramCache.java](../../../src/client/java/dev/luciora/client/renderpearl/ShaderProgramCache.java) 变体缓存键版本；
  - **彻底删除** [ShaderOrigins.java](../../../src/client/java/dev/luciora/client/world/ShaderOrigins.java) 第三方来源递归审计、[TerrainGate.java](../../../src/client/java/dev/luciora/client/terrain/TerrainGate.java)、[TerrainContract.java](../../../src/client/java/dev/luciora/client/mixin/TerrainContract.java)（及 [TerrainContractTest.java](../../../src/test/java/dev/luciora/client/mixin/TerrainContractTest.java)）的 ASM 字节码警察，以及 [LevelMaterialsMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/LevelMaterialsMixin.java) 的运行期 `veto → allChanged()` 动态降级（仅保留 [SectionOcclusionFix.java](../../../src/client/java/dev/luciora/client/terrain/SectionOcclusionFix.java) 原版遮挡修复、[SectionTicket.java](../../../src/client/java/dev/luciora/client/terrain/SectionTicket.java) 与 [SectionBufferBuilderMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/SectionBufferBuilderMixin.java) `32B/128B` 布局硬断言）。
- **锁定 `Titan` 经典有序透明契约（`P0-06`）**：
  - 启动锁定 `luciora:titan` 时（同步校验 `managedWorld=true` 及 `DescriptorIndexing / IndirectDraw / IndirectFirstInstance` 硬件能力，`P1-04`），将有效透明模式固定为经典有序透明，统一同步 `OptionsRenderState`、`GameRenderer.useImprovedTransparency()`、`GpuWorldScene` 区段 `TITAN_CLUSTER_SOA` 打包、Native `TransparencyModel` 与视频设置界面显示状态（杜绝原版录制 5-Subpass OIT 与 Titan 有序 HDR 错配）。

---

### Phase 1：Iris 式 `FrameGraph` 执行期显式阶段接管、固定 `HDR Forward` 贯通与彻底铲除 `0A/0B`

#### 1.1 `FrameGraph` 真实执行期阶段协议、无空壳锚点 `TerrainStage` 与提交事务边界（推演 `P0-01` / `P0-02` / `P0-07` / `P0-11` / `P0-13` / `P1-05`）

- **在 `FrameGraphBuilder.execute` 真实录制期接管阶段（`P0-01`）**：
  - [LevelRendererMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/LevelRendererMixin.java) 在 `LevelRenderer.render` 仅管理 `WorldFrame` 上下文首尾与 `POST_WORLD` 上传；
  - 真正的 `WorldStage` 作用域（`try/finally`）精确挂载到 `lambda$addMainPass$0` 实际执行的 `executeWaterMask`、`executeSolid`（`OpaqueTerrain` → `SolidFeatures`）、`executeClassicTransparency`（`BeforeTerrainTranslucent` → `OrderedTranslucentTerrain` → `AfterTerrainTranslucent` → `Clouds` → `Weather` → `WorldBorder`）以及 `executeOutline` / `executeSeeThrough` / `executeAlwaysOnTop`；严禁跨 FrameGraph 生命周期持有原版瞬态 `ResourceHandle`。
- **三维正交阶段记录与 GPU ABI 统一升级（`P0-08` / `P0-13` / `P1-05`）**：
  - 将 `Stage`（何时执行）、`Domain`（`WorldLit / WorldVfx / WorldUI / ViewModel / GUI`）与 `Semantic`（`Terrain / Rigid / Particle / Crumbling / Forward*`）彻底解耦（支持同一主 `RenderPass` 内切换 `WorldStage`，不再用 `Semantic == Particle` 反猜透明边界）；推进 `LUCIORA_GPU_ABI_VERSION` 并同步清理 Phase 0.2 保留槽，更新 C/Java/Manifest/Python 全套校验；
  - 结合 `WorldFrame token + 活动阶段 + 真实目标纹理身份/子资源` 认领世界绘制，彻底隔离 `GuiItemAtlas.drawToSlot` 与 `PictureInPictureRenderer.prepare` 等复用 `FeatureRenderDispatcher` 的离屏 RTT（离屏 RTT 保持原生 RenderPearl 执行）；
  - 录制期显式维护原始 Pass ID、上传/拷贝资源读写版本、跨 Pass 默认 Viewport 重置与 GPU `Timestamp` 顺序屏障。
- **零空壳 Draw 锚点的 `TerrainStage` 与辅助资源所有权（`P0-02` / `P0-07`）**：
  - 由 Java 向 `CommandTape` 直接写入自包含的 `TerrainStage` 描述符（显式携带 `Atlas`、`Lightmap`、`NormalAtlas`、`SpecularAtlas`、`MaterialTable`、`WaterMask`、`Sky/Clouds/CloudsDepth`、`Fog`、`Projection`、`Viewport/Scissor`、`Wireframe`），使 Native [world_renderer.cpp](../../../native/src/world/world_renderer.cpp) 在 **0 条原版地形 Draw**（含主视图全空仅屏外投影、或仅有透明层）下完整构建三层受管地形，随后删除 [ManagedLayersMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/ManagedLayersMixin.java) 的空壳锚点保留逻辑与 `previousLayers` 帧间猜测；
  - 在 `Titan` 下明确由 Hillaire 大气接管最终天空输出，同时保留 `WaterMask`（船内防进水裁剪）及仍有原版着色器消费期间的辅助雾纹理有效绑定，并提取原版 `shouldRenderSky` 的浓雾/细雪/岩浆/失明/Boss 雾遮天状态。
- **明确世界提交事务与 `CommitFrameState` 边界（`P0-11`）**：
  - 严格区分 `submitRenderPass()` 与 `CommandEncoder.submit()`：可延迟的内部缓冲刷新与配置热重载统一放在世界帧外执行，显式 CPU Readback / Fence 保持合法即时完成；Native 跨帧历史继续严格在 `plan.Submit(slot.GetQueue())` 成功后 `CommitFrameState()`、失败则 `RollbackFrameState()`。

---

#### 1.2 贯通纯原版固定 `HDR Forward` 绘制矩阵与双路径物理裂纹（推演 `P0-03` / `P0-04` / `P0-05` / `P0-12` / `P1-06` / `P1-07` / `P1-08`）

```mermaid
flowchart LR
    VB["Terrain VisBuffer + Resolve\n& RigidGBuffer"] --> LIT["CORTAO + VSM/ShadowResolve\n+ Titan.DeferredLighting"]
    LIT --> FWO["Fixed HDR ForwardOpaque\n(不可替换实体/传送门/旗帜/盾牌/文字/不透明粒子)"]
    FWO --> CR["Titan.CrumblingOverlay\n(覆盖 solid + breakingOverlay 双来源)"]
    CR --> SNAP["Opaque HdrColor & OpaqueDepth\n只读快照"]
    SNAP --> TR["BeforeTerrain -> Ordered Translucent Terrain\n-> AfterTerrain -> Clouds -> Weather -> WorldBorder"]
    TR --> POST["TAA -> Exposure/Bloom -> DisplayResolve\n-> Outline / Hand (独立深度) / GUI"]
```

- **保留模型网格实例化与顶点恢复契约（`P0-05`）**：保留 [DrawCapture.java](../../../src/client/java/dev/luciora/client/world/DrawCapture.java) 最终绑定捕获与 [ModelCapture.java](../../../src/client/java/dev/luciora/client/world/ModelCapture.java) 网格实例化及 `restoreVertices`（防止未走实例化路径的原版实体读到 `memSet` 零顶点）。
- **编译期确定性生成双目标 HDR 变体（`P0-03` / `P1-07`）**：
  - 废除帧末回写整个命令流的 `CanvasPolicy.applyPatches()`，改为在管线编译/注册期按明确的原版混合与语义类别（`Opaque`、`AlphaCutout`、`StraightAlpha`、`PremultipliedAlpha`、`Additive`、`Lightning`、`Overlay`、`Glint`、`Crumbling`）直接生成匹配 `RGBA16F + R8 Reactive` 的 HDR 变体与 PSO（正确处理预乘 Alpha 解码线性化与特殊混合能量，不再无脑刷 `Reactive = 1`），在阶段录制期一步选定对应 Handle 与抖动投影 UBO。
- **固定 `HDR ForwardOpaque` 与双来源 `Titan.CrumblingOverlay`（`P0-04` / `P0-12` / `P1-06`）**：
  - 无法进入 `Titan.RigidGBuffer` 的纯原版不透明/特殊绘制按原版阶段顺序进入 `DeferredLighting` 后的固定 `HDR ForwardOpaque` 通道（正确写深度与 `ReactiveMask`，不沿用背后地形速度）；
  - 通过 `RenderPipelines.crumbling` 正向工厂角色同时捕获 `SubmitNodeCollection` 分流至 `solid`（普通方块裂纹）与 `breakingOverlay`（带混合特殊模型裂纹）的两路裂纹绘制，在 `ForwardOpaque` 之后、前景透明与快照之前执行物理衰减 \(M = \operatorname{pow}(\operatorname{clamp}(2 C_{\text{sRGB}}, 0, 1), 2.2)\) 与 `Reactive MAX`；
  - 严格保持 `BeforeTerrainTranslucent` → `OrderedTranslucentTerrain` → `AfterTerrainTranslucent` → `Clouds` → `Weather` → `WorldBorder` 原版相对阶段次序；保护世界不透明深度不被 `GameRenderer.render3dHud` 清深度破坏（`P1-08`），完整保留 [output_pass.cpp](../../../native/src/tape/output_pass.cpp) SDR / scRGB / HDR10 与 UI 分层合成。

---

#### 1.3 彻底铲除 `0A/0B`、`CanvasPolicy`、`Prelit0A`、`ForwardOrdered0A` 与 `ConflictProbe`

在 1.1–1.2 纯原版全场景绘制（地形、实体、旗帜/盾牌/传送门/信标/文字、双路裂纹、透明、粒子、Outline、手部、背包离屏 RTT、`F3+T` 重载）验证通过后，一次性彻底删除旧兼容壳：
- **Java 侧**：删除 [CanvasPolicy.java](../../../src/client/java/dev/luciora/client/renderpearl/CanvasPolicy.java)（含 `CanvasVetoReason`、`0A/0B` 统计与帧末 patch list）、[CanvasPolicyTest.java](../../../src/test/java/dev/luciora/client/renderpearl/CanvasPolicyTest.java) 中的否决/伪装对抗用例，以及 `src/harness` 中的 [ConflictProbe.java](../../../src/harness/java/dev/luciora/harness/ConflictProbe.java) 与配套冲突注入 Mixin（将 [MidWorldSubmitTest.java](../../../src/test/java/dev/luciora/client/renderpearl/MidWorldSubmitTest.java) 中的异步重载代际与管线退休单测迁移为纯净的 `ShaderReloadLifecycleTest`）。
- **Native 侧**：从 [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp)、[titan_pipeline_shaders.h](../../../native/src/shader/titan_pipeline_shaders.h)/[.cpp](../../../native/src/shader/titan_pipeline_shaders.cpp)、[titan_lighting_shaders.cpp](../../../native/src/shader/titan_lighting_shaders.cpp) 中删除 `!frame.HasClaimableCanvas()` `0B` 直通分支、`Titan.Prelit0A`（立省 1 张全屏 `RGBA16F` 瞬态纹理）、`Titan.Resolve0AOwnership` Compute Pass、`Titan.ForwardOrdered0A`、`kTitanTilePrelit0A` 及旧透明分界猜测代码；将 `CP-05` 跨帧历史冻结测试的触发条件从临时 `0B` 更新为合法的 `Scene-only / Wireframe / Reload` 非连续帧。

---

### Phase 2：CPU 提交、1% Low 帧、半透明 MDI 与内存/锁瓶颈逐项削峰

> [!TIP]
> 本阶段各项严格独立提交、独立度量，禁止合并成无法归因的大包。

#### 2.1 精细遥测扩展与共享工厂真实 RHI PSO 启动预热（推演 `P2-01` / `P2-02` / `P2-05`）

- 扩展 [gpu.h](../../../native/include/luciora/gpu.h)、[renderer.cpp](../../../native/src/session/renderer.cpp)、[luisa_program.cpp](../../../native/src/program/luisa_program.cpp) 及 Java/Harness 固定偏移遥测：精确区分 Shader 缓存/编译耗时、Graphics/Compute PSO 内存命中/驱动缓存加载/新建耗时、地形 `planned / materialized / uploaded` 字节、逻辑批次数 vs 真实 `DrawIndexedIndirect(Count)` API 调用数、ParameterSet 命中率、FrameSlot/Queue 回压等待，并记录 `CP-01` 截帧工具激活状态。
- 将 `VisBuffer`、`TitanRigidGBuffer` 主力变体、动静态 `VSM`、`CORTAO`、`DeferredLighting`、`PostProcess` 及常用固定 `HDR Forward` 的 PSO Key 构造提取为与生产绘制共用的单一工厂函数，在拥有设备的线程按序完成 `.Graphics(key)` / `.Compute()` 预热（不跨线程无锁并发写 `_graphics/_compute`，避免空批次连续 `WaitIdle()`），消灭进城首次遇实体 `1.73 秒` 冻结。

#### 2.2 有序半透明地形 32-bit 索引归一化与 64 MiB 索引页（推演 `P1-09` / `P1-10`）

- 在受管常驻路径（[TerrainStaging.java](../../../src/client/java/dev/luciora/client/terrain/TerrainStaging.java)、[GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java)、[SectionGeometry.java](../../../src/client/java/dev/luciora/client/terrain/SectionGeometry.java)）中，令**初次打包上传**与**`ResortTransparencyTask` 仅索引重排（`vertices == null`）**共用同一无符号拓宽入口（`UINT16` 经 `Short.toUnsignedInt` 按 native-endian 写为 `UINT32`，保留 `SectionId` 与顶点租约，隔离原版 Raw 路径）；
- 将 `stream == 3` 半透明索引页默认容量从 `16 MiB` 提升至 `64 MiB` 并优化相邻区段页局部性；在 [world_renderer.cpp](../../../native/src/world/world_renderer.cpp) 仅合并**相邻且同页**的有序运行段（严禁跨页重排破坏透明遮挡）、按资源去重 RDG `ReadBuffer` 声明，并补齐 `MaxDrawIndirectCount` 分段保护。

#### 2.3 主视图可见簇两阶段延迟物化与区段级 `Fade` 闭环（推演 `P1-11` / `P1-12`）

- 在 [world_renderer.cpp](../../../native/src/world/world_renderer.cpp) 与 [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp) 将主视图簇准备拆为 **`Stage A`（轻量收集有序区段 ID/内容代次/页指针/簇数并校验 26-bit `ClusterIdPlusOne` 容量与 Bindless 页注册）→ `_visibleClusterBuffer` 缓存命中判定 → `Stage B`（命中直走 `ImportPersistentOwned` 零 CPU 簇物化；未命中才生成并上传，保持 `SOLID/CUTOUT` 单调簇编号）**；
- 解决当前 `VisBuffer` 未消费 `Visibility` 却因 `!allFullyVisible` 击穿整帧缓存的矛盾：将 `fadeStart` 拆为稳定的区段级数据、当前时间作为帧级参数，不在每帧改写 10.7 万条 `TitanClusterInstanceData`，并在开启淡入时同步标记淡入区段 `Reactive`。

#### 2.4 `VisibleScene` `64m×64m` 增量空间网格索引与动态刚体 VSM 批次合并（推演 `P1-13` / `P1-14`）

- 在 [visible_scene.h](../../../native/src/core/visible_scene.h)/[.cpp](../../../native/src/core/visible_scene.cpp) 建立覆盖全量 360° 驻留区段（含屏外投影者）的 `64m×64m` 二维区块柱网格索引：采用数学 `floor` 处理负坐标、按真实 `origin + AABB` 登记全部相交格、仅存 `(SectionId, SlotGeneration)`（绝不存 `_sections` vector 裸指针）、更新时先退旧格再入新格、查询精确 XYZ 过滤去重并恢复确定性 `SectionId` 顺序，以现有线性扫描作为随机差分测试 Oracle 验证通过后再切换；
- 在 [titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp) 将多刚体批次展平为统一元数据缓冲，合并 `VsmMarkRigid` 并在**保留独立全局 `VsmAlloc` 跨组同步屏障**的前提下合并/分块执行有容量上限（遵守 `MaxStorageBufferRange` 与最大 Pair 钳制）的 `VsmCullDynamic`，明确区分“可进 `RigidGBuffer`”与“可投射动态阴影”判定。

#### 2.5 Java 地形锁临界区瘦身、版本化可见性缓存与生产态 GC 治理（推演 `P1-15` / `P1-16` / `P2-03`）

- 在 [GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java) 拆分线程职责：Worker 锁外完成几何打包产出不可变切片，缩小 `dispatcher` 锁临界区至纯票据/生命周期交接（保留入队与消费双次 `sectionNode / slotGeneration / compileGeneration / epoch` 校验，确保 `F3+T` `staging.close()` 等待位于 `dispatcher` 锁外严防互锁）；
- 引入显式 `visibleSetRevision`（可见集重建、Mesh 置换、驻留发布/释放、Epoch 重置均推进版本号）替代脆弱的 `sourceSize == visible.size()` 快速路径，并严格保留屏外驻留页 `SceneResources.residentBuffer` 存活登记；
- 在纯生产运行态（`verify=false`、无 Harness 观察器）独立采样 JFR 分配热点，针对性消除高频临时对象与集合碎片。

#### 2.6 D3D12 `_Global` 动态 Root SRV 与 `TransientParameterPool` 命中优化（推演 `P1-17` / `P2-04`）

- 利用上游 `RadRay` 已支持的 Root Descriptor 基础设施，在 [luisa_program.cpp](../../../native/src/program/luisa_program.cpp) 与 [luisa_pass.cpp](../../../native/src/pipeline/luisa_pass.cpp) 为符合条件的 D3D12 `_Global` 切片接通**稳定缓冲基址 + 每次绑定显式传入 `dynamicOffsets`**（统一基址与偏移数学定义杜绝双加或漏绑，更新绘制绑定状态缓存纳入动态偏移比对，保留 DXIL Compute/Raster `_Global` 逻辑尺寸与 Trailer 边界检查），提高 `ParameterSet` 缓存命中率并实测对比 D3D12 CPU/GPU 帧耗时收益。

---

### Phase 3：GPU 核心热点削峰、显存复用与多级金字塔重构

#### 3.1 独立签名拆分 3 绑 `Titan.DisplayResolve` 与 `Titan.DebugDisplayResolve` + RadRay 分级显存复用（推演 `P1-18` / `P1-19`）

- 在 [titan_post_shaders.cpp](../../../native/src/shader/titan_post_shaders.cpp) 与 [titan_post_process.cpp](../../../native/src/world/titan_post_process.cpp) 物理拆分为两个独立 Shader ID、独立 C++ 绑定签名与独立 RDG 资源声明的程序：生产默认 `Titan.DisplayResolve` 仅声明读取 `HdrColor`、`Bloom`、`ExposureState` 3 项输入（保持尾部 `NotifyTextureMutated` 与 `MarkOutput(mirror/mainDepth)` 完整），使 `VisBuffer`、`GBufferA/B/C`、`Cortao`、`DirectShadowMask` 等 16 项中间资源在光照结束后立即释放逻辑寿命；
- 在 `F:\cpp\RadRay`（`modules/runtime/src/rdg.cpp` 及 D3D12/Vulkan 后端）分两步落地瞬态纹理显存收敛：① 先实现生命周期不重叠且描述符相同瞬态纹理的**帧内物理纹理复用**；② 再按需评估带显式 Aliasing Barrier 与初始化保护的 Placed Resource Heap Aliasing（严格排除 Imported/Persistent、跨帧历史双缓冲、VSM 持久图集与外部输出目标），推进锁文件并以真实 GPU Dedicated 显存峰值验收。

#### 3.2 `Titan.VsmMarkPages` `8×8` `Shared` 双位图归约去重（推演 `P1-20` + `P0-14`）

- 在 [titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp) 启用 `FullWorkgroups` 整组补齐调度，并在 [titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp) `CompileTitanVsmMarkPages` 中使用 256 B `Shared<uint32_t>`（`PrimaryBits[32]` + `HaloBits[32]`）：64 线程协作清零 → `sync_block()` → 有效像素计算主级联、过渡次级联与邻页 Halo 并在各自 `Shared` 位图执行局域 `atomic.fetch_or`（严格保留 Primary 与 Halo 分配优先级）→ `sync_block()` → 仅对非零字向全局 `PageRequestFlags` 发出 `atomic.fetch_or`（绝不用 `write` 覆盖动态刚体标记位）。

#### 3.3 `Titan.ShadowResolve` 扇区候选压缩、专用变体拆分与接触阴影线性步进（推演 `P1-21`）

- 鉴于锁定版 LuisaCompute DXIL 后端会对含资源访问的 `Callable` 强制内联，直接从数据布局与控制流根治寄存器压力：
  1. 在 [titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp) 将 `sectorPrimaryHit[12]` 压为单 `uint32_t` 位掩码，紧凑编码/可逆重算 12 扇区主备 Blocker 候选并缩短临时变量活跃期，在保留 33 基础 Tap + 12 Pullback 有序预算阴影形态与背光植被几何法线翻转修正的前提下消除 432 B/线程动态局部数组；
  2. 将 PCSS / Contact / Horizon 组合拆为按当前激活配置编译的专用 Shader 变体，强化全亮/全暗 Tile 与背光面早退；
  3. 在 `EvaluateContactShadows` 循环外预计算裁剪空间线性起点与步进向量 \(\mathbf{c}(t) = P\mathbf{v}_0 + t(P\mathbf{d})\)，消除每像素 40 次矩阵乘，同时完整保留每步透视除法、视空间米制距离与厚度判定；通过离线编译器寄存器/Spill 统计与实机 GPU 时间双重验证。

#### 3.4 保守奇数边界 `Hi-Z` 多级归约与能量守恒 `Bloom` 合并（推演 `P1-22` / `P1-23`）

- **`BuildP1HiZ` 与 `BuildFinalHiZ` 独立分时序多级合并**：在 [titan_cull_shaders.cpp](../../../native/src/shader/titan_cull_shaders.cpp) / [titan_cull.cpp](../../../native/src/world/titan_cull.cpp) 使用整组补齐调度与带边界 Halo 的 `Shared` 内存，在单 Workgroup 可独立闭合的若干 Mip 层级内合并写出多级 UAV（**严格保留源宽/高为奇数时的第 3 列/行/角 Reverse-Z `min` 保守采样**，像素级对齐逐级参考算法），剩余跨组小层级由尾随 Pass 收口。
- **`Bloom` 滤波感知合并**：在 [titan_post_shaders.cpp](../../../native/src/shader/titan_post_shaders.cpp) / [titan_post_process.cpp](../../../native/src/world/titan_post_process.cpp) 独立处理 `BloomDown`（绝不照搬 `2×2 min`）：保留首层 13-tap Karis 抗闪烁与 Dual-Filter 上采样必需的中间层，仅在提供充足滤波 Halo 的前提下合并小尺寸下采样层，校验常量图能量守恒与微小高亮源无闪烁。

---

### Phase 4：统一时域契约（TAA + 阴影降噪）、物理光照曝光、HDR 水体与材质四档预设

#### 4.1 跨层一致的时域历史契约、时空阴影降噪与 Compute HDR `Titan.TaaResolve`（推演 `P1-24` / `P1-25`）

- **统一 Java-Native 真实历史帧定义（`P1-24`）**：
  - 在 [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java)、[PoseHistory.java](../../../src/client/java/dev/luciora/client/world/PoseHistory.java) 与 [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp) 引入 `worldFrameId / historyGeneration / previousValidFrameId`，确保“上一帧矩阵与姿态”严格对齐“最后一次真实提交成功的世界帧”（消除跳帧、重载、非连续提交时 Java 提取历史与 GPU 历史纹理错位）；
  - 精确在 `GameRenderer` 世界投影上注入 Halton(2,3) 亚像素抖动（无抖动矩阵算 `Velocity`，重投影公式不重复计入抖动，统一 D3D12/Vulkan Y 轴符号，隔离手部/UI/离屏 RTT，无历史对象写 `Reactive`，存取历史乘除 Pre-Exposure 比例，保留首帧 `FOV == 0`/非有限投影保护）。
- **独立置信度双边时空阴影滤波（`P1-25`）**：将 `ShadowResolve` 升级为帧相位推进 `IGN` 采样，在 [titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp) / [titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp) 建立带深度、法线、动态页/新分配脏页拒绝与日月切换/传送重置的时空阴影降噪（防止移动生物在静止地面拖出黑影尾巴，并与 `CommitFrameState` 原子绑定）。
- **物理 HDR `Titan.TaaResolve`**：在半透明完成后、Bloom 与 `DisplayResolve` 前接入双缓冲 `RGBA16F` Compute TAA（3×3 最近不透明深度膨胀速度、Pre-exposed YCoCg 邻域方差裁剪、Karis 亮度加权、`ReactiveMask` 动态提权与可调轻量 RCAS 锐化），终结 1-bit 藤蔓/树叶高频闪烁锯齿。

#### 4.2 洞穴零漏光、多维度辐射校准、暗场曝光曲线与云/手部 HDR 量纲统一（推演 `P1-26` / `P0-07` / `P1-08`）

- **按严格顺序校准洞穴与多维度光照（`P1-26`）**：
  1. 在 `LumHistogram` 整组补齐修复基础上，先在固定手动曝光下用分项调试 AOV 审查无光密闭洞穴与单火把洞穴辐射度；
  2. 同步移除 [titan_lighting_shaders.cpp](../../../native/src/shader/titan_lighting_shaders.cpp) 中漫反射 `skyVis * 0.85f + 0.06f` 与镜面 `skyVis * 0.9f + 0.1f` 两处硬编码天光底值，并阻断封闭室内空气透视内散射 `ap.xyz()` 穿透泄漏；
  3. 独立校准主世界、下界、末地以及水下/岩浆/细雪/失明/Boss 雾介质，最后接入 `AdaptExposure` 暗环境感知 EV 补偿曲线并收紧默认上限，使深洞幽暗、火把通透、洞口过渡自然。
- **云层、天气与 `VIEW_MODEL` 手部 HDR 闭环**：将云层与雨雪辐射亮度对齐当前太阳透射率与天空散射量纲（根治晴天黑灰云）；将世界 HDR 延续至独立手部投影与独立深度作用域的 `VIEW_MODEL` 阶段，使手持物品匹配当前适应曝光与天光色温，且绝不进入世界 VSM 或污染世界深度/TAA 速度。

#### 4.3 基于只读快照的物理 HDR 水体管线（推演 `P1-27`）

- 在 `ForwardOpaque + Crumbling` 完成后生成独立的 `OpaqueHdrColor` 与 `OpaqueDepth` 只读纹理快照（严守 RadRay 渲染附件与采样纹理零冲突读写约束）；
- 通过精确 `primitive material_id` 识别水体（确保含水方块固体与流体各自保持正确材质），在有序半透明阶段实现：程序化微水波法线、非线性深度还原真实几何水深的 Beer-Lambert RGB 光谱吸收与防前景穿透折射、日月 GGX 高光 + VSM 水面受影、Schlick Fresnel `SkyViewLut` + SSR、`WaterMask` 船内裁剪以及单次 Hillaire 3D 空气透视。

#### 4.4 材质 `F0` 物理语义统一、CORTAO 调优、全链路同步风动与全栈四档预设（推演 `P1-28` / `P1-29` / `P2-06`）

- **统一材质物理定义（`P1-28`）**：将 [MaterialDefaults.java](../../../src/client/java/dev/luciora/client/material/MaterialDefaults.java) / [vanilla.json](../../../src/client/resources/assets/luciora/materials/vanilla.json) 的介电 `reflectance` 与 LabPBR/OldPBR 转码后的 `_s.b` 统一为线性介电 `F0`（消除 Shader 内二次 `0.16 * r^2` 压扁至 `0.02` 的分裂，理顺孔隙率/次表面编码并避免体素 AO × 贴图 AO × CORTAO 过度重复叠黑），扩充主力原版方块并加入反照率局部明度对比微粗糙度。
- **CORTAO 凹角与薄植被修正**：调优 [titan_ao_shaders.cpp](../../../native/src/shader/titan_ao_shaders.cpp) 1 格体素凹角厚度衰减与双面植被法线偏置。
- **全链路一致的植被风动（`P1-29`）**：采用独立连续动画时钟（包含 `prevAnimTime`，替代会在 `/time set` 或 24000 tick 回绕跳变的 `day_time % 24000`）与轻量预编码风动参数（不污染普通实心簇纯热流访存），定义单一共享 `DeformPosition` 同步驱动 `VisBuffer VS`、`VisBufferResolve` 重心几何重建、上一帧变形 `Velocity` 与扩张包围盒（首版远距静态 VSM 平滑衰减风幅以保静态页缓存稳定）。
- **全栈同步四档画质预设（`P2-06`）**：在 Java UI（[TitanConfig.java](../../../src/client/java/dev/luciora/client/config/TitanConfig.java) / [TitanSettingsScreen.java](../../../src/client/java/dev/luciora/client/gui/TitanSettingsScreen.java)）、Native JSON 严格解析、Shader 启动预热与时域历史重置规则中同步落地 `Low / Medium / High / Ultra` 四档整体预设。

---

## 验证与回归门禁

1. **静态规范、分层与双后端 GPU 契约测试**：
   - C++20 全量 Release 构建、`clang-format`、`.clang-tidy` 以及 5/5 CTest（`gpu.abi`、`gpu.visible_scene`、`gpu.luisa_rhi`、`gpu.spirv_dxil`、`world_depth_test`，覆盖 D3D12 + Vulkan 验证层开启及 `1×1`、`7×7`、`17×17`、`1279×719`、`1920×1080`、`2560×1440` 非整除边界尺寸）；
   - `./gradlew --offline check test harnessClasses packageNativeMod verifyNativePackage`（0 Checkstyle、[LayeringTest.java](../../../src/test/java/dev/luciora/architecture/LayeringTest.java) 单向分层通过、发布包零 Profiler/零 Harness/零第三方专用残留）。
2. **纯原版全矩阵功能回归（取代旧合成冲突夹具）**：
   - 覆盖 `Mojang backend`、`D3D12/Vulkan × {passthrough, vanilla, titan}`、`verify=false/true`、D3D12 截帧环境以及 SDR/HDR 输出；
   - 逐项核验纯原版 26.4.1 场景要素：新世界首帧、原地静止缓存命中、高速飞行 P1/P2 Hi-Z、半透明旋转 `Index-Only Resort`、水体/玻璃/含水方块/`WaterMask` 船内裁剪、三维度（主世界/下界/末地）、水下/岩浆/细雪/失明遮天、普通方块与特殊模型双路破坏裂纹、旗帜/盾牌/地图/附魔/信标/鱼线/告示牌文字、发光实体 Outline、选框线框、第一人称持物、背包物品图集离屏 RTT、`F3+T` 资源包/LabPBR/OldPBR 重载与窗口任意缩放。
3. **原地同一存档实机基准与截帧终验（严禁复制存档）**：
   - 在 `Tideworn` 与 `Metcalf City` 原存档固定相同预设命令正反序采样，分别报告 CPU/GPU `P50/P95/P99`、首进世界最大停顿、PSO 创建耗时、真实上传字节、真实 MDI 调用数、可见簇命中率、线程锁等待、生产态 GC 分配率与专用显存峰值，并用 RenderDoc / Nsight 实帧复核视觉与 Pass 耗时达标。
