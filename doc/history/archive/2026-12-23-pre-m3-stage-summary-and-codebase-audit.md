# M3 前阶段性总结与代码基座现状审计（至 `cef44f6`）

- **归档日期**：2026-12-23
- **代码基线**：Luciora `cef44f6`（`develop` 分支；[场景 ABI v11](../../../native/include/luciora/bridge.h) + [GPU ABI 75](../../../native/rhi/include/luciora/gpu.h)）
- **锁定依赖**：[RadRay `57bef5d`](../../../native/radray.lock.json) · [LuisaCompute `97b6692`](../../../native/luisa.lock.json)
- **文档性质**：连接“底座重塑与旧代码出清收官”与“M3 现代画质管线开发前最后一层基座加固”的阶段性总结与源码现状快照。文中引用的历史测试与性能数据均标注对应提交快照；`a7dab25` 与 `cef44f6` 合入后的全矩阵复验尚未执行，按实记为待验项。

---

## 目录

1. [阶段坐标：从 M2 体检证伪到 `cef44f6` 的五步收敛](#1-阶段坐标从-m2-体检证伪到-cef44f6-的五步收敛)
2. [当前已落地的架构资产与实测账本](#2-当前已落地的架构资产与实测账本)
3. [基于 `cef44f6` 源码的现实水位审计：距铺设 M3 功能还差哪层承重梁](#3-基于-cef44f6-源码的现实水位审计距铺设-m3-功能还差哪层承重梁)
4. [阶段判定与下一步收口边界](#4-阶段判定与下一步收口边界)

---

## 1. 阶段坐标：从 M2 体检证伪到 `cef44f6` 的五步收敛

自 `f7d7f3e` 重启面向 Minecraft 26.4 / RenderPearl 的零复制提取架构以来，工程在 2026-12-21 至 12-23 期间完成了从“旁路提取 → RHI 接回与极限体检 → 编译器换栈 → 正交能力解耦重塑 → 历史遗产出清”的完整底座迭代：

| 演进节点 | 代表提交 | 核心解决的架构矛盾与产出 |
| --- | --- | --- |
| **1. RHI 接回与 M2 压力体检** | `c4312ee` → `200a647` | 接回 RadRay D3D12 / Vulkan RHI 与三段因果 `CommandTape`（[体检记录](2026-12-22-rhi-reintegration-and-m2-architecture-audit.md)）。联合三轮单变量实验（[归因](2026-12-22-m2-performance-attribution.md) / [分层](2026-12-22-m2-terrain-isolation.md) / [顺序](2026-12-22-m2-terrain-order.md)）证伪了“原版与 Sodium 强行双源对称”路线：纯原版受对称旁路束缚未放开上限；Sodium 挂载 15 个构网 Mixin + `385.6+ MiB` `TagHeap` 并在 C++ 按页洗牌合批，破坏了原生 `RenderRegion` 由近及远的 Early-Z 遮挡顺序（保序则使批次数暴增至 `870–4,452`）。 |
| **2. LuisaCompute 双轨着色器栈** | `043affa` | 清退 `dxcompiler`、`radray_shader_worker`、`.hlsl`/`.lcsp` 与 `SPIRV-Cross`（[验收记录](2026-12-22-luisa-shader-migration-verification.md)）。内置着色器切换为 Luisa C++20 DSL → XIR → DXIL / SPIR-V；游戏与模组 GLSL 走 Java `shaderc` + [`SpirvPipelineTransformer`](../../../src/client/java/dev/luciora/client/renderpearl/spirv/SpirvPipelineTransformer.java) → Native 反射/转译 DXIL。58 个着色器冷编译耗时在 D3D12 缩短 47%–52%，在 Vulkan 缩短 74.5%–75.5%。 |
| **3. 正交能力解耦、原版 L3 与受控画布** | `71648af` / `9c28577` | 确立写入 [`AGENTS.md`](../../../AGENTS.md) 的四条长期守则（[设计](2026-12-22-capability-decoupling-and-multimod-compatibility-architecture.md) / [验收](2026-12-23-capability-decoupling-and-flagship-vanilla-verification.md)）。升级场景 ABI v11（12 项 `LUCIORA_CAP_*` + `L1–L3` 接管契约）与 GPU ABI 75；`LPC8` 预存反射将 118 条管线主线程注册压回 `< 30 ms`；彻底删除 15 个 Sodium 构网 Mixin 与 `TagHeap`，改走原生 `VKIndirectDrawBatch` 直通 + `AtlasMaterialLut`；协同上游 RadRay `57bef5d` 补齐 `DrawIndexedIndirectCount`，落地纯原版 `L3` 360° 常驻池与 GPU Compute Culling；落地 `0A/0B` 线性画布守卫、`/luciora status` 与 9 项对抗夹具。 |
| **4. 双动态库重命名与统一清单** | `a7dab25` | 消除场景库与 RHI 运行库同名（原均名 `lucioraruntime`）隐患：拆分为无图形依赖的 **`luciora-scene`**（`native/`）与渲染后端 **`luciora-runtime`**（`native/rhi/`）；发布包合并至单一 `natives/<platform>/`，以 `schemaVersion: 5` 顶层 `native-manifest.json` 统一封装 `scene` 与可选 `runtime`，废除独立 `rhi/<platform>/` 目录。 |
| **5. RHI 历史死代码出清** | `cef44f6` | 删除 M1 接回历史快照时遗留但已停用的 `terrain_residency`（2,312 行）、`terrain_feature`、`terrain_draw`、`mesh_pass`、`world_color`、`world_features`、`urp_lighting`、`world_view_globals` 及 `gpu.h` 废弃世界结构体（净删约 6,600 行），解耦静态网格注册表与受管地形的独立 Quad 索引生成。 |

---

## 2. 当前已落地的架构资产与实测账本

### 2.1 工程边界与双层 Native 隔离

- **Java 单向分层与测试物理隔离**：严守 `dev.luciora.diagnostics → dev.luciora.bridge → dev.luciora.client` 单向无环依赖；基准采样、视觉探针与 9 组合成冲突对抗夹具全部隔离于 `src/harness`（`luciora-harness`），不进入发布 JAR。
- **双库职责清晰**：
  - `luciora-scene`（ABI v11）：零 GPU / 系统图形 SDK 依赖，可在无显卡机器上通过 JUnit + FFM 秒级校验单调资源 ID、不可变容量、切片边界、存活周期、65,535 项材质表、刚体/粒子紧密实例流及正交能力位一致性；
  - `luciora-runtime`（GPU ABI 75）：对接 RenderPearl `GpuBackend`（Windows D3D12/Vulkan、Linux X11/Wayland Vulkan），由专用渲染线程经 `FrameScheduler` + `RDGBuilder` 驱动录制与提交。

### 2.2 上游数据提取与材质准备资产（Java + Scene ABI v11 已完备）

1. **四层表面材质系统**：[`MaterialTable`](../../../src/client/java/dev/luciora/client/material/MaterialTable.java) 按“方块/流体物理属性推导 → 内置 [`vanilla.json`](../../../src/client/resources/assets/luciora/materials/vanilla.json) → 资源包/模组规则 → `config/luciora/materials/*.json` 用户覆盖”四层合并，支持 `/luciora materials export` 与运行时热重载。
2. **伴生 PBR 图集与 `AtlasMaterialLut`**：
   - [`PbrAtlases`](../../../src/client/java/dev/luciora/client/material/PbrAtlases.java) / [`PbrMap`](../../../src/client/java/dev/luciora/client/material/PbrMap.java) 支持 LabPBR 1.3（默认）与 OldPBR 的 `_n` / `_s` 伴生贴图连续域解码、物理重采样、逐级 Mip 生成与独立 `.mcmeta` 动画；
   - [`AtlasMaterialLut`](../../../src/client/java/dev/luciora/client/material/AtlasMaterialLut.java) 生成 `R16_UINT` 图集 UV → `MaterialID` 查找纹理（流体 > 方块默认态确定性消歧），支持全分辨率（`full`）与按精灵坐标最大公约数降采样（`gcd`，原版 16×16 图集由 `8 MiB` 压至 `32 KiB`，遇到 `1×1` 精灵自动回退全分辨率）。
3. **双源差异化地形与非地形双轨捕获**：
   - **纯原版旗舰轨**：32B 面头 `b.zw` 原位携带 `MaterialID`、PBR 标志与剥离假方向暗化后的四角纯体素 AO；`SOLID` 与 `CUTOUT` 均具备 7 朝向分桶与紧凑包围盒；在 `--exclusive` + `-Dluciora.world.managed=true` 下进入 `L3`（[`GpuWorldScene`](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java) 常驻分页池 + [`world_cull.cpp`](../../../native/rhi/src/shader/world_cull.cpp) 视锥/朝向/4 距离段 `DrawIndexedIndirectCount` 剔除 + 纯刚体跳过 `ModelPart.compile`）；
   - **外部地形协同轨（Sodium）**：[`SodiumDrawBackendMixin`](../../../src/client/java/dev/luciora/client/mixin/backend/SodiumDrawBackendMixin.java) 引导 `VK_INDIRECT`，[`ExternalRhiProvider`](../../../src/client/java/dev/luciora/client/terrain/ExternalRhiProvider.java) 提交零驻留区段并 100% 原样直通重放原生缓存间接批次；
   - **非地形双轨**：五大渲染域（`WORLD_LIT` / `WORLD_VFX` / `WORLD_UI` / `VIEW_MODEL` / `SCREEN_GUI`）+ 3 档 `TemporalPolicy`；语义轨覆盖 `RigidMeshes` 局部网格、192B 部件实例（含双精度相机差值修正的 `PoseHistory` 历史矩阵与实例材质）、56B 四元数粒子实例与 `VERTEX_SLICE` 保序回退；黑盒轨保留完整绑定并由接收器独立复算主投影 UBO 槽位掩码。

### 2.3 已归档实测基线摘要（`71648af` 快照，RTX 4080，Windows x64）

完整逐场数据见 [`2026-12-23` 验收报告](2026-12-23-capability-decoupling-and-flagship-vanilla-verification.md) 与 [CSV](2026-12-23-capability-decoupling-and-flagship-vanilla-verification.csv)：

- **正确性与抗冲突门禁**：D3D12 / Vulkan × Vanilla（`L3`） / Sodium 共 **288/288 对截图通过**（最大 RGB MAE `1.550 < 3.0`，累计审计 35,286 帧，场景校验与驱动验证层 `0` 错误）；`reload`、`hook`、`layout`、`hot`、`source`、`sodium-source`、`rtt`、`invert`、`blend` **9 项冲突与回退夹具全部通过**。
- **纯原版 D3D12 旗舰收益（M1 → M2 `L3`）**：静止 FPS `625.1 → 859.2`（**+37.4%**，1% Low `212.8 → 426.7`），飞行 FPS `332.6 → 440.8`（**+32.5%**，飞行 1% Low `65.1 → 65.5` 持平）；主线程 CPU 分别下降 **56.4% / 33.4%**，每帧分配分别下降 **77.9% / 53.2%**，飞行提取中位数从 `173.4 µs` 降至 **`8.4 µs`**；K=4 额外深度通道 GPU 耗时从历史 `3.400 / 2.504 ms` 压至 **`1.385 / 1.236 ms`**。
- **Sodium D3D12 成果复用表现（M1 → M2）**：飞行 FPS `934.5 → 943.1`（**+0.9%**，较清退 `TagHeap` 前的 `783.5 FPS` 提升 **+20.4%**），飞行 1% Low `189.5 → 199.4`（**+5.2%**），`worldGpu` 仅差 `+2.5 µs`（`885.8 → 888.3 µs`）；进程专用显存峰值从旧 M2 的 `3,714.5 MiB` 降至 **`3,281.0 MiB`（直降 433.5 MiB）**。**待复核项**：单轮 15 秒静止窗口（0 次 GC，P99 `1.55 → 1.59 ms`）出现 1% Low 从 `502.0` 降至 `398.9 FPS`（**−20.5%**），尚待正反序多轮采样归因。

---

## 3. 基于 `cef44f6` 源码的现实水位审计：距铺设 M3 功能还差哪层承重梁

尽管重型底层设施（RHI、Luisa 编译器栈、几何池、GPU 剔除、多模组零信任防线、Java 数据提取）均已完备，但逐文件核对 `cef44f6` 代码树确认：**在正式往上铺设 M3（PBR 光照、风摆、水体分层、CSM 太阳阴影）和 M4（TAAU）之前，中间层仍存在 3 处必须先打通的结构性缺口**。

### 3.1 缺口一：`luciora-scene`（数据真源）与 `luciora-runtime`（GPU 渲染器）尚未建立数据桥

- 在 [`SceneResources.java:175-190`](../../../src/client/java/dev/luciora/client/SceneResources.java) 中，Java 提取的 65,535 项 `MaterialTable`、`_n`/`_s` 伴生图集句柄、`AtlasMaterialLut` 句柄、非地形 `SemanticDraw`（刚体实例材质/历史矩阵/包围盒/渲染域）以及逐绘制 `LUCIORA_CAP_*` 能力位，**目前仅单向提交给 `luciora-scene`（`NativeSceneSink`）做正确性校验**，并未同步至实际执行渲染的 `luciora-runtime`。
- [`CommandTape.java:514`](../../../src/client/java/dev/luciora/client/renderpearl/CommandTape.java) 的 `world(...)` 写入命令带的 `Opcode::Scene (26)` 目前只携带地形 `GpuBuffer` 映射表、区段增量/可见列表、`world_view_desc` 与 `depthViews`；[`builtin_terrain_shaders.cpp`](../../../native/rhi/src/shader/builtin_terrain_shaders.cpp) 也仅编译了复现原版光照与雾效的 `luciora:packed` 5 个基础变体，尚未绑定材质表或伴生纹理。

### 3.2 缺口二：RHI 缺少主动编排多阶段 RDG 的 `WorldPipeline` 骨架，且画布决定权倒置在 Java 录制层

1. **管线切换仍为空桩，世界回放仍是单遍被动流**：
   - [`renderer.cpp:311-318`](../../../native/rhi/src/session/renderer.cpp) 中的 `ConfigureWorldRenderer` / `SetActiveWorldRenderer` 仅做 `"luciora:vanilla"` 字符串校验，内部尚无多管线实例或 `WorldPipeline` 抽象；
   - [`FrameTapePlan::Replay`](../../../native/rhi/src/tape/command_tape.cpp) 仍按 Mojang 原版提交 `CommandTape` 的时间顺序单遍遍历并直接建光栅 Pass（受管地形仅作为当前光栅 Pass 内的一个内联 `ManagedTerrain` 算子插入，刚体/粒子实例仅作为绑定了原版 GLSL 片元程序的 `ImmediateDraw` 执行）。
   - 该单遍被动流模型无法直接承载 M3 的跨阶段依赖——例如在主光照 Pass **之前**提取全部受管地形与可投影刚体实例运行多级阴影深度 Pass、由管线统一为具备 `CAP_SHADER_REPLACEABLE` 的地形/刚体/外部批次换绑光照 PSO，或在不透明与水体之间切开 Pass 读取场景颜色与深度。
2. **画布决定权越位前置在前端**：
   - [`WorldScene.java:276`](../../../src/client/java/dev/luciora/client/WorldScene.java) 当前只要检测到 `LucioraGpuDevice`，每帧进入 `WORLD` 相位即无条件启用 [`CanvasPolicy`](../../../src/client/java/dev/luciora/client/renderpearl/CanvasPolicy.java)，在 Java 封包末尾原地将 `BeginPass (12)` 改写为 `BeginCanvas (28)` 并替换双附件（`RGBA16F + R8`）`0A` PSO 句柄。
   - 这导致两点失衡：① 纯原版等价模式白背了 `TransferCanvas` 往返转换与 ~`77 MiB` 瞬态画布显存；② “是否开启线性 HDR + ReactiveMask 画布”本应是具体渲染管线（如 `luciora:vanilla` vs `luciora:modern`）的内部契约决定，而非前端无条件写死。
   - *(注：[`renderer.h:89`](../../../native/rhi/include/luciora/session/renderer.h) 中的物理显示器 HDR 交换链开关 `_worldHdr` 当前恒为 `false`，上屏保持 `BT709_G22_8BIT` SDR 呈现；按阶段节奏决策，物理 HDR 显示交换链与显示设置 UI 明确延后至现代画质管线后期再行点亮，不在 M3 前置阶段处理。)*

### 3.3 缺口三：完整版 Fabric API 触发 `LevelRenderer` 整类否决 `L3/L2`、配置散落及清理后回归待补

1. **常规 Fabric 环境下旗舰 `L3` 被误杀**：
   - [`TerrainPlugin.java:115-130`](../../../src/client/java/dev/luciora/client/mixin/TerrainPlugin.java) 的 `acceptTargets` 当前对 `LevelRenderer` 采取**整类排他策略**：只要发现任何非 `dev.luciora.client.mixin.` 的 Mixin 触碰了 `LevelRenderer`，立即触发 `TerrainGate.veto(...)`，锁死整场会话退回 `L1`。
   - 由于玩家常规必装的完整版 `fabric-api`（如 `fabric-rendering-v1` 世界渲染回调）天然注入 `LevelRenderer` 的非地形锚点，目前只有在测试脚本通过 `vanilla_modules` 剥离完整 Fabric API 子模块（`--exclusive`）时才能开启 `L3`。若不将 `LevelRenderer` 的门禁从“整类一刀切”收细为“地形关键方法字节码核验”，真实玩家环境将无法进入 `L3` 360° 常驻路径。
2. **运行时配置尚未收口**：后端选择（`-Dluciora.rhi`）、受管世界（`-Dluciora.world.managed`）、材质 LUT 粒度（`-Dluciora.materialLut`）与 PBR 格式（`-Dluciora.pbr.format`）仍依赖 JVM 系统属性，尚未统一纳入 [`LucioraConfig`](../../../src/client/java/dev/luciora/client/config/LucioraConfig.java)（`<gameDir>/config/luciora.json`）。
3. **清理提交后的复验缺口**：`a7dab25`（拆库改名 + Schema 5 清单）与 `cef44f6`（RHI 删减近 7,000 行）合入后，尚需补齐一次完整构建、脱离开发目录的打包 JAR 自提取运行验证，以及 Sodium 静止 1% Low 多轮正反序归因实验。

---

## 4. 阶段判定与下一步收口边界

- **总体判定**：项目的**底层重型基建已全部定型，无需再做伤筋动骨的推倒重写**；但在正式铺设 M3 光照/阴影算术前，必须先用一轮**零新增复杂画质算术**的基座加固阶段，把上述 3 处承重层缺口补齐并跑通全量门禁。
- **配套执行计划**：下一步具体工程拆解、代码契约与验收门禁见同日制定的 [《M3 前基座加固、管线契约归位与跨层数据直通实施计划》](2026-12-23-pre-m3-foundation-hardening-plan.md)。
