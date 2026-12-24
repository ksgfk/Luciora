# 现代管线第一刀：自己的 SceneColor

> 本文实施时称为 `luciora:modern` 的 HDR 管线现名 URP。当前配置 ID 为 `luciora:urp`，对应的 RDG Pass 为 `UrpLoad` 和 `UrpResolve`。

> 2026-12-10。原方案基于 `110b88e`（ABI 41），文中的旧路径和行号保留写作时的上下文。本次实现移除了 `world_source`，ABI 升为 42。实测基线为 `ad37dd6`。

## 一句话

让 `luciora:modern` 存在。它和 `luciora:vanilla` 只有一个区别：世界内容画进一张**由它自己在 RDG 里声明的 `RGBA16F` SceneColor**，最后由**它自己的一个 Pass** 写回 Java 的主颜色目标。

不加光照，不加抖动，不写新的材质 shader。画面应当和 vanilla 几乎一样。

---

## 为什么先做这个

[2026-12-09 的总体计划](2026-12-09-modern-pipeline-foundation-and-evolution-plan.md)在管线还没写一行时，就预设了延迟光照、TAAU、GPU Scene 的终局，并提前为它铺设了 D1–D12 的基础设施。审查时发现，其中不少契约在早期阶段根本用不上（例如"全几何域 modern shader"在不开抖动、没有光照时没有任何收益）。

现在换路线：**边写管线，边按真实需求补基础设施或重构。**

这一刀是"自建管线"能成立的最小改动。按现有源码，它一定会撞上四堵墙：

| 墙 | 现状 | 为什么必须拆 |
| --- | --- | --- |
| 渲染器没有自己的状态 | `VanillaRenderer` / `TestUrpRenderer` 是 `static const` 单例，接口是 `const` 虚函数（[scriptable_renderer.cpp:9-34](../../../native/src/pipeline/scriptable_renderer.cpp)、[scriptable_renderer.h:35-39](../../../native/include/luciora/pipeline/scriptable_renderer.h)） | modern 至少要缓存自己的 Resolve 管线，以后还要放历史贴图 |
| Pass 只能写 Java 给的纹理 | `RasterPassPlan::Target` 只能装 `lc_world_target`，`Replay` 时用 `imports.Import(lc_texture*)` 导入（[immediate_pass.cpp:191](../../../native/src/pipeline/immediate_pass.cpp)） | SceneColor 是 RDG 瞬态纹理，没有 `lc_texture` |
| 没有"世界帧边界" | 世界内容直接画在 `frame.color` 上，画完就结束 | SceneColor 进来时要有初始内容，出去时要写回 |
| 内置地形 PSO 格式写死 | 驻留地形使用预建的 RGBA8_UNORM PSO | 缓存各阶段及 compact、线框的 PSO 模板，在 RDG Prepare 根据颜色和深度格式选择实例。vanilla 沿用现有预建组合，modern 在 Create 中预热 RGBA16F 组合。 |

总体计划里的其他内容，这一刀**刻意不碰**：
- `PerView` 扩容、`frame.hlsli` 的 `(b0, space0)` 冲突、单颜色附件硬锁；
- 抖动、DRS、`MipLodBias`、历史贴图、`view_id`；
- `_SRGB` 视图、线性化、真正的 Tonemap 曲线；
- 光照、地形顶点格式、GPU Scene、RHI 能力扩展；
- `lc_configure_world_renderer` 配置通道、`DebugView`、逐 Pass 计时；
- 把建图从 Tape Compile 挪到 `SetupGraph`（总体计划 D4）。

它们等到某一刀真正需要时再做。

---

## 做完是什么样子

- 配置 `renderPipeline = "luciora:modern"` 能进游戏，两个后端都能跑。
- 在 RDG 的 Pass 列表里可以看到：世界的各个 Pass 写 `ModernSceneColor`（瞬态），最后一个 `ModernResolve` 写 `OutputColor`。
- `luciora:vanilla` 逐像素不变，benchmark 不退化。
- `test_urp` 和 `luciora:urp_forward` 从仓库里消失。
- 预期 ABI 不变（仍为 41）。唯一可能的例外见下文"`world_source`"一节。

---

## 执行者需要知道的现状

### 世界帧怎么流动

1. Tape Compile 遇到 `ExecuteWorld`，调用 `worldRenderer.Prepare(descriptor, worldContext)`，得到 `WorldRenderPlan { View, Passes }`（[command_tape.cpp:537-553](../../../native/src/tape/command_tape.cpp)）。这一步在 Acquire 之前，失败则拒绝整个 batch。
2. `SetupGraph` 期间，`Replay` 调用 `WorldRenderPlan::BuildGraph`（[command_tape.cpp:693-694](../../../native/src/tape/command_tape.cpp)），后者逐个调用 `RasterPassPlan::Replay`，把 Pass 加进 RDG。
3. PSO 在 RDG 编译后、只为存活 Pass 在 Prepare 回调里创建，失败则 abort。这一点保持不变。

### 天然的接缝

`RasterPassPlan::Attachment` 本来就同时有 `Texture` 和 `Handle` 两个字段，`Replay` 只在 `Texture` 非空时才去 `Import`（[immediate_pass.h](../../../native/include/luciora/pipeline/immediate_pass.h)、[immediate_pass.cpp:191](../../../native/src/pipeline/immediate_pass.cpp)）。让一个 Attachment 改为引用"渲染器声明的本地纹理"，在 `Replay` 前填好 `Handle`，改动面最小。

### 原版管线能直接画进 `RGBA16F`

`ImmediatePipeline::Accepts` 允许世界 Pass 的目标格式和管线原始格式不同，前提是管线有 `_library`；`Resolve` 会按目标格式重新创建 PSO（[immediate_pipeline.cpp:157-200](../../../native/src/shader/immediate_pipeline.cpp)）。所以 vanilla 内容画进 SceneColor **理论上不需要新 shader**。

**需要执行者验证**：是否所有会进入世界 Pass 的管线都有 `_library`。如果有例外，Prepare 会失败，整个 batch 被拒绝。

### Java 侧的 `usesVanillaWorld()` 其实是"是否在用 urp"

`NativeRenderer.setActiveWorldRenderer` 里写的是 `vanillaWorld = id.equals("luciora:vanilla")`（[NativeRenderer.java:265-276](../../../src/client/java/dev/luciora/bridge/NativeRenderer.java)）。只要 id 不是 vanilla，以下行为就会切换：
- [WorldTransparencyMixin](../../../src/client/java/dev/luciora/client/mixin/world/WorldTransparencyMixin.java)：关闭 improved transparency（OIT）；
- [WorldTerrainCollector.java:53-54](../../../src/client/java/dev/luciora/client/terrain/WorldTerrainCollector.java)：关闭驻留地形覆盖；
- [LucioraGpuDevice.java:181](../../../src/client/java/dev/luciora/client/renderpearl/LucioraGpuDevice.java)：不再采集地形 id；
- [LucioraPipeline.java:124](../../../src/client/java/dev/luciora/client/renderpearl/LucioraPipeline.java)、[LucioraRenderPassBackend.java:301-304](../../../src/client/java/dev/luciora/client/renderpearl/LucioraRenderPassBackend.java)：改用 `urpSource`。

modern 要的是"vanilla 内容"，如果这些开关不处理，`luciora:modern` 会被当成 urp。它们都随 urp 一起删除。

### 世界节点不一定清屏

正式游戏里，Java 把 clear、sky、main 合并成一个世界节点（[LevelWorldFeatureScopeMixin.java:100-129](../../../src/client/java/dev/luciora/client/mixin/world/LevelWorldFeatureScopeMixin.java)）。但测试里有不带 `CLEAR`、只带 `MAIN`、画在已有内容上的世界节点，例如 `NativeGeometryVariantsTest:321`、`NativeOutlineChainTest:142`、`NativeWorldFeaturesTest:191`。

所以 modern 必须处理"进来时目标上已有内容"的情况。

---

## 怎么做（建议，执行者可自行调整拆分和顺序）

### 1. 删除 test_urp

这是"没有真实需求的预设管线"，连带着双份 `MeshPassResources`。需要清理的地方：

- **Native**
  - `test_urp_renderer.h/.cpp`；
  - `scriptable_renderer.cpp` 里的 `TestUrp()`、`UsesUrp()`；
  - `ModularFramePipeline` 的 `_urpResources` 和 `Resources()` 里的分支（[modular_frame_pipeline.cpp:28,40](../../../native/src/session/modular_frame_pipeline.cpp)）。
- **着色器**：`native/shaders/vanilla/` 下 entity、terrain、particle、shadow 四个 `.shader.json` 里的 `urp_forward` pass。
- **Java**
  - `LucioraPrograms.prepare` 里构造 urp stage 的整段逻辑（[LucioraPrograms.java:112-152](../../../src/client/java/dev/luciora/client/renderpearl/LucioraPrograms.java)）；
  - `NativeShaderPack.hasUrpForward`；
  - `urpSource` 及其使用者；
  - `usesVanillaWorld()` 及上一节列出的四个调用点。
- **工具**：`tools/shader_pack.py`（约 474-500 行）、`tools/update_shader_catalog.py:28`、`tools/validate_visual.py:297` 的 `--render-pipeline` 选项。
- **测试**：`NativeWorldPipelineTest` 中依赖 test_urp 的用例、`WorldIntegrationProbe:150`。

#### `world_source`

`lc_pipeline_desc.world_source` 与 `ImmediatePipeline::WorldSource` 看上去只服务于 urp stage 管线的注册（[frontend_resource_registry.cpp:152-204](../../../native/src/session/frontend_resource_registry.cpp)、[scriptable_renderer.cpp:83](../../../native/src/pipeline/scriptable_renderer.cpp)）。

- 如果确认没有其他用途，就一并删除。这会改动 C ABI 结构体，需要把 ABI 升到 42。
- 可以放进同一次合入，也可以单独合入；由执行者判断。

`luciora:vanilla_compat` 不要动，它属于 GLSL 翻译路径，与 urp 无关。

### 2. 渲染器变成实例

- 注册表持有当前激活的渲染器实例（`radray::unique_ptr`），用 `static Create(...)` 一次性构造，不用二段式 Init。
- 接口不必再是 `const`。是否顺便改名（例如 `WorldRenderer`），由执行者决定。
- 切换渲染器暂时沿用现在的 `lc_set_active_world_renderer` → `Barrier` 路径，这一刀不重做线程模型。
- 唯一的约束：旧实例持有的 GPU 对象（比如 Resolve PSO），必须等引用它的在途帧完成后才能释放。

### 3. 让 Pass 能写渲染器自己声明的纹理

建议方案：
- `WorldRenderPlan` 带一个很小的"本地纹理描述"列表，记录格式和尺寸。尺寸取 `frame.color` 纹理的完整尺寸，绘制区域仍用 `frame.area`，不做缩放。
- `RasterPassPlan::Target` 可以引用这个列表里的某一项。因为格式在 Prepare 时就已知，`Accepts` / PSO 解析照常在原来的位置工作。
- `BuildGraph` 先对每个本地纹理调用 `graph.CreateTexture(desc)`，再把句柄填进引用它的 Attachment，然后执行原来的 `Replay`。

不建议在这一刀把建图整体挪到 `SetupGraph`（总体计划 D4）。等到"在 Prepare 阶段规划 Pass"真正成为障碍时再做。

### 4. 世界帧边界

- **进入**
  - 带 `CLEAR`：SceneColor 用清屏色清空。`ClearAndSky` 已经会把清屏折叠进第一个 Pass，只需把它的目标换成 SceneColor。
  - 不带 `CLEAR`：插入一个 `ModernLoad` 全屏 Pass，把 `OutputColor` 拷进 SceneColor。格式不同，所以必须是光栅 Pass，不能用 `CopyTexture`。
- **中间**：凡是原来写 `MainColor` 的 Pass，都改写 SceneColor：
  - 不透明；
  - 经典半透明；
  - OIT 合成；
  - SeeThrough 与 AlwaysOnTop Gizmo。

  `EntityOutline` 遮罩写自己的附件，不受影响。Pass 顺序与 vanilla 完全一致。
- **退出**：`ModernResolve` 全屏 Pass，把 SceneColor 写回 `OutputColor`。
  - 这一刀它是**恒等写回**（RGBA 原样写入 UNORM 目标，超出范围由硬件钳制）。这时的内容仍是显示参考空间的颜色，叫它 Tonemap 名不副实。
  - 必须保证它不会被 RDG 当成死 Pass 裁掉，即 `OutputColor` 要作为输出。
- **深度**：继续直接使用 Java 的 `frame.depth`，不做 `OutputDepth` 回写。各种附件（OIT、云深度、Gizmo 深度等）保持导入，不变。

`ModernLoad` / `ModernResolve` 的 shader 放在 `native/shaders/` 下的新目录，走现有的内置 shader 包流程。Native 自有全屏 Pass 可以参考已有的 `OutputPassResources`（[output_pass.h](../../../native/include/luciora/tape/output_pass.h)）和 `DataDrivenBlitPass`。

### 5. 打开开关

- `SetActive("luciora:modern")`；
- `LucioraConfig.renderPipeline` 接受该 id；
- `validate_visual.py --render-pipeline` 增加该选项。

---

## 验收

以下是要执行的检查，不是已经通过的结果。

- vanilla 的默认地形 PSO 数量和创建时机不变，在 Create 时预建，运行时不新增。
- modern 首帧不因地形或边界 Pass 的 PSO 创建出现卡顿。

- 构建通过，现有 Native 与 Java 测试通过；删除 test_urp 后，对应用例删除或改写。
- **vanilla**：
  - `validate_visual.py --enforce-gate` 与改动前的基线逐像素一致，D3D12 与 Vulkan 都要跑；
  - 用同一存档原地跑图，按配置的 `commands` 固定天气与昼夜，benchmark 不退化。
- **modern**：
  - 用 `--render-pipeline luciora:modern` 跑同一套场景，与 vanilla 基线做差分，**如实记录差异**。
  - modern 以功能测试和双后端实机检查为验收标准。记录色阶差异和来源，色阶差异不作为失败条件。
  - 记录 modern 相对 vanilla 的额外开销。带 CLEAR 的节点增加一次全屏 Resolve，无 CLEAR 的节点再增加一次 Load。
- 在 RDG 中确认：SceneColor 是瞬态资源，`ModernResolve` 没有被裁掉。

## 遇到这些情况先停下来讨论

- 如果按格式解析让 vanilla 每帧 CPU 开销在 benchmark 中可测地上升，先讨论缓存方式。
- 除上述内置驻留地形外，有世界管线没有 `_library`，画不进 `RGBA16F`。
- 保留"进入时已有内容"需要改 Java 的世界节点逻辑。
- 删除 `world_source` 牵出的改动超出 urp 范围。
- vanilla 重构后像素门禁不过，且原因不明显。

---

## 本次执行记录

- Debug、Release 构建通过。141 项常规 Java 测试、36 项 Vulkan 表面测试和 53 项 CTest 均通过。Native 集成测试通过 179 项，1 项因本机 D3D12 缺少窄四边形线段能力而跳过。收尾时重新执行了 6 项双后端世界管线测试和 53 项 CTest，均通过。
- `MeshPassResources` 持有一套材质反射结果和各阶段的 PSO 模板。缓存键使用实际颜色附件序列与深度格式。带线框能力的测试设备在 vanilla 创建时建立 10 个地形 PSO，选择 modern 时再建立 7 个 RGBA16F 地形 PSO 和 2 个全屏 PSO。重复选择这些组合时，设备创建计数保持不变。
- RDG 测试编译了带 CLEAR 和仅 MAIN 的部分区域节点。两者都保留最后写入 Java 颜色目标的 `ModernResolve`，仅 MAIN 的图还保留 `ModernLoad`。真实 GPU 读回覆盖了负值、超出 1 的值、半精度舍入和 alpha。
- 在 RTX 3060 上使用 `§bTideworn_v4.1 1.20+` 运行 Release。截图脚本将隔离会话的玩家和出生点定位到测试场景，直接链接指定存档的区域数据。实机探针在 D3D12 和 Vulkan 均通过，覆盖 classic 绘制顺序、云、船的水面遮罩、全部 OIT 阶段、外部附件使用者、替换主目标、modern 自定义覆盖绘制和 GLSL 覆盖。
- 每个后端各采集 10 个 854×480 场景。以改动前同后端的 vanilla 为参考，重构后的 vanilla 和 modern 均通过 10/10。vanilla 的世界及线框场景逐字节相同，整套截图的最大通道误差为 2。旧版重复采集本身也有 1–2 级波动。若以 Minecraft 原版 Vulkan 为参考，重构前的 D3D12 已有第一人称及两张线框图未通过，重构后的 D3D12 仍有两张线框图未通过。
- 与本次 vanilla 比，两个后端在晴天 classic 均有 48,865 / 409,920 个像素相差 1 级；晴天 OIT 均有 46,544 个像素相差 1 级、1 个像素相差 2 级。雨天 OIT 各有 7 个像素相差 2 级。全屏传输按像素坐标执行 `Texture2DArray.Load`，没有滤波或色调映射。
- 另做了 1,024 像素红色渐变的 GPU 读回对照。一次不透明绘制在两个后端的全部像素均与 vanilla 相同。用 alpha 0.37 连画四次后，两个后端均有 308 个红色通道值相差 1，其余相同。vanilla 每次混合都将结果写入 UNORM8，下一次混合使用该量化值。modern 将中间结果写入 FP16，最后才量化为 UNORM8。这项对照复现了混合精度带来的一阶差异；实机场景的两阶误差尚未逐个片元归因。
- 按用户最后确认的范围，已停止跑图性能采样。用户同时运行前台工作，本轮不据此判断 vanilla CPU 开销或 modern GPU 开销。首次按原地跑图流程打开该存档时，Minecraft 26.3 报告一项旧箱中书籍的解码错误；该次样本已作废，游戏正常保存并退出。

## 之后可能的方向（不构成承诺）

下一刀由这一刀做完后的真实情况决定。目前能想到的两个候选：

- **线性化与真正的 Tonemap**：漫反射贴图走 `_SRGB` 视图，SceneColor 里放线性颜色。这会逼出"外来绘制（翻译后的 GLSL）如何进入线性帧"的决策。
- **TAA（不超分）**：抖动在裁剪空间收尾处统一注入：内置 HLSL 经 `lcTargetClip`，翻译后的 GLSL 经 `EntryPointWrapper.finish`。同时需要用深度重建相机速度，并引入历史贴图和 `view_id`。

2026-12-09 的总体计划从此只作为构想池参考，不再作为契约。
