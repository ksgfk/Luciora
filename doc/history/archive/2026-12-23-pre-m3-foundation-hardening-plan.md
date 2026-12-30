# M3 前基座加固、管线契约归位与跨层数据直通实施计划

- **制定日期**：2026-12-23
- **代码基线**：Luciora `cef44f6`（[场景 ABI v11](../../../native/include/luciora/bridge.h) + [GPU ABI 75](../../../native/rhi/include/luciora/gpu.h)，[RadRay `57bef5d`](../../../native/radray.lock.json)，[LuisaCompute `97b6692`](../../../native/luisa.lock.json)）
- **关联背景**：[M3 前阶段性总结与代码基座现状审计](2026-12-23-pre-m3-stage-summary-and-codebase-audit.md) · [正交能力解耦、原版 L3 与双层画布验收](2026-12-23-capability-decoupling-and-flagship-vanilla-verification.md)
- **文档性质**：在正式展开 M3（PBR 光照、风摆、水体分层、多级太阳阴影）与 M4（TAAU）功能开发前，把跨层数据接线、管线主动建图骨架、画布契约归属、常规 Fabric 环境 `L3` 准入以及清理后性能基线彻底做踏实的专项实施计划。**归档时尚未实施代码变更，文中所有检查与指标均为待执行验收门禁。**

---

## 目录

1. [目标定位与明确非目标（Scope & Non-Goals）](#1-目标定位与明确非目标scope--non-goals)
2. [工程硬约束回顾](#2-工程硬约束回顾)
3. [工作包 F1：`a7dab25` / `cef44f6` 封板复验与 Sodium 静止慢帧多轮归因](#3-工作包-f1a7dab25--cef44f6-封板复验与-sodium-静止慢帧多轮归因)
4. [工作包 F2：`LevelRenderer` 方法级字节码准入（解禁完整 Fabric API 下的 `L3`）与 `LucioraConfig` 收口](#4-工作包-f2levelrenderer-方法级字节码准入解禁完整-fabric-api-下的-l3与-lucioraconfig-收口)
5. [工作包 F3：`WorldPipeline` 抽象与画布契约归位（拆分 `luciora:vanilla` 与 `luciora:modern`）](#5-工作包-f3worldpipeline-抽象与画布契约归位拆分-lucioravanilla-与-lucioramodern)
6. [工作包 F4：Scene → RHI 跨层数据直通与多阶段 RDG 主动编排骨架](#6-工作包-f4scene--rhi-跨层数据直通与多阶段-rdg-主动编排骨架)
7. [实施顺序与进入 M3 的总解冻门禁](#7-实施顺序与进入-m3-的总解冻门禁)

---

## 1. 目标定位与明确非目标（Scope & Non-Goals）

### 1.1 核心目标：以“恒等原版画面”跑通 M3 所需的全部承重骨架

本阶段不叠加任何改变视觉语义的新光照公式，使全链路输出继续保持与 Mojang 原版参考画面像素级可比（直接复用既有 288 对 `< 3.0` RGB MAE 截图门禁），集中解决四件事：

1. 验证 `a7dab25`（拆库改名与 Schema 5 打包）+ `cef44f6`（RHI 删减近 7,000 行旧代码）后的全门禁洁净度，并用多轮正反序实验结案 Sodium 静止 1% Low（−20.5%）悬念；
2. 在不违背“零模组身份依赖、可证安全方可接管”守则的前提下，让安装**完整版 `fabric-api`** 的常规纯原版环境无需拆包即可合法锁定 `L3` 360° 常驻几何路径，同时收口 `config/luciora.json`；
3. 建立真正的 C++ `WorldPipeline` 管线边界，把“是否启用线性 `RGBA16F + R8` 画布与 `0A/0B` 转接”从 Java 前端硬编码收归**管线内部契约**，分立零画布损耗的 `luciora:vanilla` 与带双层线性画布的 `luciora:modern` 骨架；
4. 打通 Java / `luciora-scene` 到 `luciora-runtime` RDG 的完整数据桥（`MaterialTable` GPU Buffer、`_n`/`_s` 伴生图集、`AtlasMaterialLut`、结构化刚体/粒子语义批次与 `LUCIORA_CAP_*` 能力掩码），将世界阶段从“顺着 `CommandTape` 被动单遍回放”升级为“`CompiledWorldFrame` 只读快照 + `WorldPipeline::SetupGraph` 多阶段主动建图”。

### 1.2 明确非目标（延后项）

- **不接通物理 HDR 显示交换链**：本阶段保持 [`Renderer::_worldHdr = false`](../../../native/rhi/include/luciora/session/renderer.h)（交换链固定使用 `BT709_G22_8BIT` SDR 呈现，不开发游戏内 HDR 亮度标定 UI）；物理 HDR10 / scRGB 上屏交换链留待现代画质管线后期再行点亮。
- **不编写 M3 / M4 画质算术**：本阶段不在着色器中启用 PBR BRDF、法线贴图凹凸照明、植物风摆顶点位移、水波折射、真实太阳 CSM 阴影采样或 TAAU 时域累积。

---

## 2. 工程硬约束回顾

一切变更严格遵守 [`AGENTS.md`](../../../AGENTS.md)：

- **四条架构守则**：纯原版旗舰自由度；尊重外部渲染器数据所有权并复用其批次；下层引擎（及字节码门禁）仅依赖正交数据能力与物理契约，**严禁硬编码第三方模组类名白名单**；无法证明可安全修改时 100% 保留原始绘制语义并放弃依赖假设的优化。
- **模块与代码规范**：
  - `luciora-scene`（`native/`，ABI v11）保持对 `radray::gpu::Device` 零依赖，保留无 GPU 机器可跑的 `nativeTestDebug` / `nativeTestRelease`；
  - Java 严守 `diagnostics → bridge → client` 单向分层与 `src/harness` 物理隔离，禁止通配符导入；
  - Native C++20 严守 `.h` / `.cpp` 同名 1:1 配对（纯头 `platform.h` 除外）、头文件自包含、非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`、禁止二段式 `Init`（统一 `static Create(...)` + 局部 RAII）、全仓禁止 `using namespace`；
  - C ABI 状态码只用 `LUCIORA_STATUS_OK` / `LUCIORA_STATUS_FAILED`，错误在 native 发现处记录，不可恢复不变量违背记录后 abort。
- **跑图基准铁律**：Tideworn 实机测量必须原地挂载同一存档，**严禁复制地图**；每场预热前通过预设 `commands` 锁定晴天与正午（6000 刻），偶数轮严格反转运行次序。

---

## 3. 工作包 F1：`a7dab25` / `cef44f6` 封板复验与 Sodium 静止慢帧多轮归因

### F1.1 双库重命名与 RHI 瘦身后的全链路构建及自提取验证

1. 按 `local.properties` 默认工具链重新构建 `luciora-scene`（Debug / Release）与 `luciora-runtime`（Debug / Release），执行全部离线检查：
   - Native RHI Debug / Release 5 项 CTest（`gpu.abi`、`gpu.visible_scene`、`gpu.xir_rhi`、`gpu.spirv_dxil`、`gpu.world_cull`）；
   - `.clang-format`、`.clang-tidy`、Checkstyle、Python 17 项工具单测；
   - Gradle `--offline check nativeTestDebug nativeTestRelease packageNativeMod verifyNativePackage`。
2. **打包 JAR 端到端内嵌提取验证**：在**不传** `-Dluciora.native.dir` 与 `-Dluciora.rhi.dir` 的隔离游戏目录下加载 `build/libs/luciora-<版本>-<平台>.jar`，验证 Schema 5 统一 `natives/<platform>/native-manifest.json` 可同时正确校验并提取 `luciora-scene`、`luciora-runtime` 与 Luisa 伴生库至 `.luciora/natives/` 启动进世界。

### F1.2 Sodium 静止 1% Low（−20.5%）正反序多轮归因

针对 [12-23 单轮记录](2026-12-23-capability-decoupling-and-flagship-vanilla-verification.md) 中 Sodium D3D12 飞行追平/微超 M1、唯独 15 秒静止窗口 1% Low 从 `502.0` 降至 `398.9 FPS`（0 次 GC，P99 仅 `1.55 → 1.59 ms`）的现象：

1. 使用 [`tools/rhi_audit.py`](../../../tools/rhi_audit.py) 在 Tideworn 原存档对 `--source sodium` 执行 **D3D12 与 Vulkan 各至少 2 轮（正序 + 反序）** `m1` vs `m2` 配对采样，统一记录逐帧 `frameNs`、GC/安全点日志、后台 `0A` 变体异步编译完成时间戳、主线程封包/同步耗时与已退休 GPU 批次时间戳。
2. 对最慢 1% 帧（约 120 帧）按时间轴逐帧定性：
   - 若多轮中位数下差距消失，确认为单轮系统抢占噪声并归档多轮分布；
   - 若差距稳定复现且集中在预热刚结束后的前数秒，定位是否为 `LucioraPipeline.linear(...)` 后台异步编译完成切入 `0A` 首帧时的驱动 PSO 编译/描述符突刺（若是，将已注册世界管线的 `0A` 画布变体并入进世界预热期或 `Warmup` 队列）；
   - 若分布在稳态全程，进一步结合 `F3` 拆分后的无画布 `luciora:vanilla` 与带画布 `luciora:modern` 隔离 `CanvasPolicy` 命令带扫描与 `TransferCanvas` 的影响并就地消峰。

---

## 4. 工作包 F2：`LevelRenderer` 方法级字节码准入（解禁完整 Fabric API 下的 `L3`）与 `LucioraConfig` 收口

### F2.1 零模组身份耦合的 `LevelRenderer` 方法级字节码门禁

当前 [`TerrainPlugin.java:115-130`](../../../src/client/java/dev/luciora/client/mixin/TerrainPlugin.java) 对巨型聚合类 `LevelRenderer` 采用整类排他检查，导致完整版 `fabric-api` 中仅挂载在世界事件/特效阶段的官方 Mixin 也会触发 `TerrainGate.veto` 封死 `L3` 与 `L2`。

遵循守则三与守则四，**不维护任何第三方模组名或 Mixin 类名字符串白名单**，改为按**物理职责与合并后字节码契约**分级核验：

1. **地形专属核心类保持整类零外部侵入**：
   - 对 `SectionRenderDispatcher`、`SectionRenderDispatcher$RenderSection`、`UberGpuBuffer`、`ChunkSectionsToRender`、`SectionCompiler`、`SectionBufferBuilder`、`CompiledSectionMesh` 继续在 `acceptTargets` 中执行整类排他审计——任何外部 Mixin 触碰上述类即刻触发 `TerrainGate.veto(<mixin> -> <target>)`（注：仅在开发测试类路径出现的 `luciora-harness` 观测器继续由测试开关控制，生产包不含 Harness）。
2. **`LevelRenderer` 改为 `postApply` 方法级字节码结构核验**：
   - 将 `LevelRenderer` 从 `acceptTargets` 盲目整类否决中移出，改在 `TerrainPlugin.postApply`（或目标类最终合并字节码只读探针）中，专门审计 `LevelRenderer` 的**地形调度与可见集核心方法集**（`extractSectionDrawGroups`、`prepareChunkRenders` / `prepareChunkRendersIndirect`、`renderSectionLayer`、`clearVisibleSections`、`compileSections`）：
   - 扫描上述方法的指令流与 Mixin 注入处理器调用（识别非 `luciora$` 前缀的合成 handler 方法调用或关键原版调用缺失）：
     - 若任一地形核心方法被外部 Mixin 注入/重定向/篡改 → 精确记录方法级证据 `TerrainGate.veto("LevelRenderer.<method> modified by <handler>")`，拒绝 `L3` 与 `L2`；
     - 若外部 Mixin（如标准 `fabric-rendering-v1`）仅注入在 `LevelRenderer.renderLevel` 的天空、云、粒子、后期回调等非地形方法上，而地形核心方法字节码 100% 纯净（且 `Pipelines.cleanTerrain()` 通过） → **证明地形数据所有权与上传生命周期未被破坏，合法放行 `L2` 与 `L3`**；该外部钩子在运行期发出的任何绘制调用继续由 `DrawCapture` 与 `CanvasPolicy` `0A/0B` 零信任门禁逐条接住。
3. **正负例双向验证**：
   - **正例**：在默认完整版 `fabric-api` 类路径（**不调用** `vanilla_modules` 拆包）下启动受管纯原版客户端，验证日志输出 `Terrain epoch L3=true` 与 `veto=none`，并通过完整 `LucioraSceneProbe` 审计；
   - **负例**：扩展 `src/harness` 的 `hook` 冲突夹具，分别覆盖“外部钩子触碰 `SectionRenderDispatcher`”与“外部钩子触碰 `LevelRenderer.extractSectionDrawGroups`”，验证两者均 100% 拒绝 `L3/L2` 并在 `/luciora status` 输出精确方法/类证据。

### F2.2 `LucioraConfig`（`<gameDir>/config/luciora.json`）统一收口

扩展 [`LucioraConfig`](../../../src/client/java/dev/luciora/client/config/LucioraConfig.java)（使用纯 Gson 序列化，缺省自动使用安全默认值，非法字段回退并记录诊断；同名 `-Dluciora.*` JVM 系统属性保留最高覆盖优先级以兼容现有 Harness 与 CLI 脚本）：

| 配置键 | 类型与可选值 | 默认值 | 对应现有 JVM 覆盖属性 |
| --- | --- | --- | --- |
| `backend` | `"mojang"` \| `"d3d12"` \| `"vulkan"` | `"mojang"` | `-Dluciora.rhi` |
| `worldPipeline` | `"luciora:vanilla"` \| `"luciora:modern"` | `"luciora:vanilla"` | `-Dluciora.world.pipeline` |
| `managedWorld` | `boolean` | `true`（仅当 `backend != "mojang"` 时生效） | `-Dluciora.world.managed` |
| `materialLut` | `"full"` \| `"gcd"` | `"full"` | `-Dluciora.materialLut` |
| `pbrFormat` | `"labpbr"` \| `"oldpbr"` | `"labpbr"` | `-Dluciora.pbr.format` |
| `presentationLatency` | `"auto"` \| `"low"` \| `"off"` \| `"reflex"` \| `"reflex_boost"` | `"auto"` | `-Dluciora.presentation.latency` |
| `rhiValidation` | `boolean` | `false` | `-Dluciora.rhi.validation` |
| `singleThread` | `boolean` | `false` | `-Dluciora.render.singleThread` |
| `backBufferCount` | `int`（`0` 表示自动） | `0` | — |

---

## 5. 工作包 F3：`WorldPipeline` 抽象与画布契约归位（拆分 `luciora:vanilla` 与 `luciora:modern`）

### F3.1 管线自决画布契约（Pipeline Canvas Contract）

消除 [`WorldScene.java:276`](../../../src/client/java/dev/luciora/client/WorldScene.java) 无条件开启 `CanvasPolicy` 的越位硬编码，改为**由当前激活的 `WorldPipeline` 决定画布模式**：

1. 在 Native RHI `native/rhi/include/luciora/world/` 与 `src/world/` 新增 1:1 配对的管线基座（如 `world_pipeline.{h,cpp}`、`vanilla_world_pipeline.{h,cpp}`、`modern_world_pipeline.{h,cpp}`），激活 `Renderer::SetActiveWorldRenderer` 与 `ConfigureWorldRenderer`：
   - **`luciora:vanilla`（`VanillaWorldPipeline`）**：
     - 画布契约：`CanvasMode::LdrPassthrough`（8-bit 原版 `mainRenderTarget` 直通，不建瞬态 `RGBA16F HdrSceneColor` 或 `R8 ReactiveMask`，不拆 `UiLayer`，零 `TransferCanvas` 往返转换，省去 ~`77 MiB` 画布显存）；
     - 几何能力：在 `managedWorld=true` 时完整启用纯原版 `L3` 360° 常驻池 + `World.Cull` GPU 剔除、刚体/粒子实例化快轨以及外部引擎原生间接批次直通；
     - 定位：**零画布附加税的高速原版等价管线与永久性能对照基线**。
   - **`luciora:modern`（`ModernWorldPipeline`）**：
     - 画布契约：`CanvasMode::LinearHdrReactive`（请求线性 `RGBA16F HdrSceneColor` + `R8_UNORM ReactiveMask` 双层画布与独立 `UiLayer` 合成；本阶段 `_worldHdr` 仍保持 `false`，最终上屏经 `OutputPass` 走 SDR 传输编码）；
     - 降级闭环：当且仅当激活管线请求 `LinearHdrReactive` 时，前端启用 `CanvasPolicy` 执行 `0A` 四条件核验与投影抖动重定向；若玩家开启原版 Tiled OIT 或当帧主世界中段出现 `0B` 冲突绘制，管线当帧自动回退 `LdrPassthrough` 并在 `/luciora status` 输出精确管线与画布状态。
2. `LucioraGpuDevice` 在初始化及切换 `setActiveWorldRenderer` 时同步当前管线的画布契约，`/luciora status` 新增 `pipeline=<id>` 字段。

---

## 6. 工作包 F4：Scene → RHI 跨层数据直通与多阶段 RDG 主动编排骨架

在不破坏 `luciora-scene` 独立无 GPU 架构的前提下，将已提取并验证的场景资产完整桥接进 `luciora-runtime` RDG（如涉及跨 ABI 描述符扩展，同步将 `LUCIORA_GPU_ABI_VERSION` 推进至 `76u` 并更新 `NativeManifest` 与 `gpu.abi` CTest）：

### F4.1 材质表、伴生图集、`AtlasMaterialLut` 与能力位直通 RHI

1. **GPU 常驻材质表（`GpuMaterialTable`）**：
   - 在 [`MaterialTable`](../../../src/client/java/dev/luciora/client/material/MaterialTable.java) 编译或 `/luciora materials reload` 成功后，若当前设备为 `LucioraGpuDevice`，将最多 65,535 项 `luciora_material_desc` 紧凑打包为 16B 对齐的设备端只读 `ByteAddressBuffer`（通过 `Renderer` 资源更新通道上传，旧缓冲随 `FrameSlot` 围栏安全退役；未加载时提供 1 项默认材质保底缓冲）。
2. **世界帧图集与能力集描述符补全**：
   - 扩展 `CommandTape.world(...)` → Native `WorldFrameContext`，除既有地形缓冲映射、区段增量和 `luciora_world_view_desc` 外，完整传入：
     - `block_atlas`、`lightmap`、可选 `normal_atlas`（`_n`）、可选 `specular_atlas`（`_s`）、可选 `material_lut_atlas`（`R16_UINT` 及 `lut_width` / `lut_height`）原生 `luciora_gpu_texture*` 句柄；
     - 地形与各渲染域的 `LUCIORA_CAP_*` 原子能力位掩码及 `luciora_takeover_level`；
   - RHI 侧内置 1×1 默认伴生占位纹理（法线 `(128, 128, 255, 255)`、高光 `(217, 0, 10, 0)`、LUT `0u`），确保任何未携带伴生图集的帧在 RDG 中均绑定合法描述符，零空槽或驱动校验警告。

### F4.2 `CompiledWorldFrame` 两阶段解耦与 `WorldPipeline::SetupGraph` 主动编排

将 `Phase::WORLD` 从“扫到一条命令即被动建 Pass”重构为清晰的两步：

```mermaid
flowchart LR
    TAPE["Pre-World Tape\n(Lightmap / 动态图集 / 前置上传 & RTT)"]
    COMPILE["TapeCompiler::Compile\n解码只读 CompiledWorldFrame\n(五大域分段 + 受管地形 + 结构化刚体/粒子实例 + 0A/0B 闭包)"]
    PIPELINE["WorldPipeline::SetupGraph(RDGBuilder&)\n1. GPU Compute Culling / 前置多视角几何深度 Pass\n2. 主世界渲染阶段 (受管几何 + 保序交错 0A/0B 绘制)\n3. 画布解析 (luciora:modern -> Mirror)"]
    POST["Post-World Tape\n(原版 POST_WORLD 缓冲拷贝 / PostChain / UiLayer & OutputPass)"]

    TAPE --> COMPILE --> PIPELINE --> POST
```

1. **编译期只读快照（`CompiledWorldFrame`）**：
   - `TapeCompiler::Compile` 在 `FrameSlot` 线性内存中一次性校验并生成只读 `CompiledWorldFrame`：
     - 按五大渲染域（`WORLD_LIT`、`WORLD_VFX`、`WORLD_UI`、`VIEW_MODEL`）与绘制全局序保留阶段边界；
     - 显式索引受管地形层（`SOLID` / `CUTOUT` 及驻留透明索引信息）与**结构化实例化批次**（刚体网格页 + 192B 实例切片 + `capability_flags`，粒子 56B 实例切片），使其不再只是不可内省的黑盒 `ImmediateDraw`，而是可被前置深度/阴影 Pass 与主光照 Pass **多次复用消费**的一等公民；
     - 所有不满足受管着色器替换的绘制（含外部引擎原生间接批次、天空天气、未知模组绘制）作为带能力位的 `0A/0B` 闭包节点按原始相对顺序锚定在对应域内。
2. **多阶段主动建图骨架验证（`ModernWorldPipeline::SetupGraph`）**：
   - 在 `ModernWorldPipeline` 中实际跑通多阶段 RDG 编排能力（保持片元输出原版等价线性颜色）：
     - **阶段 A（前置几何预处理与多视角深度验证）**：运行 `World.Cull` Compute Pass；当启用多视角深度探针（`depthViews > 0`）时，前置深度 Pass 同时录制受管地形 **与** 具备 `CAP_VERTEX_POSITION_KNOWN` 的结构化刚体实例深度（验证跨物种多 Pass 几何复用链路）；
     - **阶段 B（主世界双层画布渲染）**：在 `ModernWorldPipeline` 自建的 `RGBA16F HdrSceneColor` + `R8 ReactiveMask` 上，将 `GpuMaterialTable`、`_n`/`_s`（或 1×1 默认纹理）与 `AtlasMaterialLut` 纳入 RDG 读依赖并完成合法绑定校验，按域序执行受管几何与 `0A` 闭包绘制；
     - **阶段 C（画布输出与 `Post-World` 衔接）**：在 `WORLD → POST_WORLD` 边界解析回 `mainRenderTarget` 镜像（兼容截图回读与原版机制类 `PostChain`），最后合成 `UiLayer` 并上屏。

---

## 7. 实施顺序与进入 M3 的总解冻门禁

建议按 **`F1 → F2 → F3 → F4`** 四步独立提交推进，每步均保持可编译、可测、可回退。只有当以下全部门禁实测通过并归档数据后，本计划方可标记收官并正式立项 M3 画质特性开发：

| 门禁类别 | 待执行验收标准 |
| --- | --- |
| **静态检查与单测** | `external/RadRay` 与 `LuisaCompute` 工作树干净零未锁定修改；`.clang-format`、`.clang-tidy`、Checkstyle 零错误/警告；Gradle `--offline check nativeTestDebug nativeTestRelease packageNativeMod verifyNativePackage`、Debug/Release RHI CTest、Python 工具单测全部通过。 |
| **打包自提取闭环** | 平台发布 JAR 在无 `-Dluciora.native.dir` / `-Dluciora.rhi.dir` 的纯净游戏目录中可独立提取 `luciora-scene` + `luciora-runtime` 并按 `config/luciora.json` 选定的后端与管线正常进世界渲染。 |
| **完整 Fabric API `L3` 准入** | 在未拆包的完整版 `fabric-api` 类路径下，纯原版自动锁定 `Terrain epoch L3=true`（`veto=none`）；`hook` 对抗夹具触碰 `SectionRenderDispatcher` 或 `LevelRenderer` 地形核心方法时 100% 拒绝 `L3/L2` 并给出精确证据。 |
| **双管线 × 双后端 × 双源视觉门禁** | `luciora:vanilla`（纯 LDR 直通）与 `luciora:modern`（管线自决线性 `RGBA16F + R8` 画布 + 跨层材质/伴生图集 RDG 绑定）在 D3D12 / Vulkan × Vanilla（完整 Fabric API `L3`） / Sodium 矩阵下通过全部截图比对（逐对 RGB MAE `< 3.0`）及 9 项冲突回退夹具，驱动验证层与场景 ABI v11 审计 `0` 错误。 |
| **Tideworn 性能与慢帧结案** | 原地挂载 Tideworn 存档完成正反序多轮配对：① 明确归因或消除 Sodium 静止 1% Low 回退；② `luciora:vanilla` 确认省去画布转换后的纯粹基线吞吐与显存；③ `luciora:modern` 空载新骨架相对 `71648af` 无显著 CPU/GPU 回归（118 管线主线程注册仍 `< 30 ms`）。 |
