> [!NOTE]
> **独立推演元信息**：由 OpenCode CLI（模型 `dogapi-openai/gpt-6.3-astra#xhigh`，只读 `--agent plan` 模式，全新会话 `ses_d3ac8d81effekSV06H8uSkSoHW`）在 `f:\mc\Luciora`（`96112bd`）上完成。推演期间共执行 548 次源码读取、241 次全仓检索与 301 次只读字节码 / Git 核验（覆盖 Minecraft 26.4.1 客户端字节码、锁定的 RadRay `4c451af8` 与 LuisaCompute `63e79e1a`），工作区 SHA-256 指纹校验零改动（`CLEAN_SHA256_MATCH`）。

# Luciora 纯原版旗舰路线：全路线对抗性架构推演报告

**审查结论先行：这条路线在架构上成立，值得执行。但第一、第二阶段的施工顺序需要调整，否则有较高概率在清退兼容层的同时，误删 Titan 渲染纯原版 Minecraft 所必需的基础设施。**

最重要的发现是，当前代码中存在三类已经相互缠绕的职责：

1. **第三方兼容策略**：Sodium、外部地形所有权、ASM 契约审查、运行期 veto、逐帧降级。这些可以彻底清退。
2. **纯原版渲染语义**：原版特殊混合、非刚体模型、地形绑定、离屏绘制、裂纹、Outline、手部、资源重载。这些必须由新架构明确承接。
3. **GPU 正确性契约**：资源生命周期、命令顺序、内存可见性、提交与历史状态、Shader ABI。这些仍然需要保留，部分还需要加强。

**最危险的施工方式是先删除 0A/0B、CanvasPolicy、DrawCapture、TerrainGate 及相关测试，再开始构建新的高层接管路径。** 这会同时失去现有的绘制执行路径、资源绑定来源，以及判断新路径是否正确的基准。

我的建议是：先建立纯原版固定阶段协议、固定 HDR Forward 路径和独立地形描述符，完成一次能够覆盖全部原版世界绘制的纵向贯通，再彻底拆除旧策略。最终架构不保留第三方兼容，不保留逐帧降级，也不保留合成冲突测试体系。

---

## 一、审查基线与总体研判

### 1.1 实际核查范围

| 对象 | 核查基线 | 状态 |
|---|---|---|
| Luciora | `96112bd52876689ada8c6d4270af29855de50d7e` | 已检查生产、Harness、测试、构建脚本、Native 及 Shader |
| Minecraft / RenderPearl | `26.4.1` | 已直接检查 Gradle 缓存客户端字节码 |
| RadRay | `4c451af8e2ece76f42b6107691f53a78e012c2d4` | 本机 HEAD 与锁文件一致 |
| LuisaCompute | `63e79e1aa37be42440aef3bfdc78b8e14989a120` | 已读取锁定提交的 Git 对象 |
| Java / Native | Java 25、C++20 | 按现有工程契约审查 |

Minecraft 字节码来自：

```text
C:\Users\ksgfk\.gradle\caches\fabric-loom\minecraftMaven\net\minecraft\
minecraft-clientonly-deobf\26.4.1\
minecraft-clientonly-deobf-26.4.1.jar
```

**发现一个施工前环境阻断项：**

- `dependencies.lock.json:6,10` 锁定上述两个依赖版本。
- `local.properties:2` 指向 `F:/cpp/LuisaCompute`。
- 该工作树的 HEAD 实际为 `4cc3b450db860165ccc08b74b6f53948b315a80a`。
- `tools/dependencies.py:49,149-158` 会校验原地依赖源码的提交。

本次审查通过直接读取锁定 Git 对象解决了版本证据问题，没有切换 LuisaCompute 工作树。未来正式构建应使用与锁文件匹配的独立依赖来源，不能把当前 Luisa HEAD 的行为当成锁定版行为。

**本次严格只读：没有修改工作区、RadRay、LuisaCompute、锁文件，没有构建、执行测试、启动游戏或生成反编译文件。** 因此，以下结论区分源码已经证明的行为、指定改造方式会触发的错误，以及仍需 GPU 实测的性能判断。

你给出的 1.73 秒、约 1,000 次 MDI、10.7 万簇、约 245 MiB/s、约 36% 等数字，均作为已有性能背景使用，本次没有重新测量。

### 1.2 路线总体裁决

| 条目 | 裁决 | 关键前置条件 |
|---|---|---|
| 1. Sodium、外部地形、材质 LUT 清退 | **批准** | 同步处理两套 ABI、构建脚本、Harness、配置与资源 |
| 2. TerrainGate、ASM、动态降级、毒丸测试清退 | **批准，分步执行** | 先分离原版布局契约、生命周期和区段正确性机制 |
| 3. 0A/0B、废弃双前端清退 | **批准，有阻断前置项** | 固定 HDR Forward、原版特殊绘制、Shader 变体必须先贯通 |
| 4. 高层阶段直连 Titan RDG | **强烈推荐** | 必须在 FrameGraph 实际执行期接管 |
| 5. PSO 预热与遥测 | **优先执行** | 区分 Shader artifact、PSO、驱动缓存与等待 |
| 6. 32-bit 半透明索引、64 MiB 页 | **批准** | 初次上传、仅索引重排、原版索引类型契约一起处理 |
| 7. 簇延迟物化、淡入 | **高收益候选** | 前移缓存判定，先明确淡入语义 |
| 8. 空间索引、动态刚体 VSM | **批准，拆成两个项目** | 保持屏外驻留、稳定顺序、全局依赖及容量上限 |
| 9. 锁、可见性、GC | **批准，禁止直接去锁** | 先改变所有权和发布协议 |
| 10. D3D12 提交优化 | **批准** | RadRay 已有 Root Descriptor 基础能力，先利用再扩展 |
| 11. DisplayResolve 拆分、Aliasing | **拆分批准** | 前者收益明确；后者涉及 RadRay 物理资源生命周期 |
| 12. VsmMarkPages Shared 双位图 | **批准，有编译器边界陷阱** | 补齐逻辑 dispatch，保留 Primary/Halo/Dynamic 语义 |
| 13. ShadowResolve PCSS 与寄存器优化 | **批准，需实测** | 保留搜索预算、跨页、背光植被及遮挡正确性 |
| 14. Hi-Z / Bloom 合并 | **有条件批准** | 两者不能直接套用相同的多级归约实现 |
| 15. 时域、TAA、阴影 | **批准** | 必须统一上一帧状态与成功提交的定义 |
| 16. 光照、曝光、云、手 | **批准** | 重新定义雾、曝光、手部和显示输出的所有权 |
| 17. 物理 HDR 水体 | **批准，依赖前述架构** | 独立颜色与深度快照、材质识别、透明顺序 |
| 18. 材质、CORTAO、风吹、四档预设 | **批准** | 统一材质物理语义，同步几何、阴影、运动矢量与缓存 |

其中风险最高的三块是：

- **第一阶段清退与第二阶段接管之间的语义断层。**
- **跨 Java、Native、RadRay 的资源和提交生命周期。**
- **LuisaCompute 自动生成的越界线程提前退出，与 Shared / barrier 的冲突。**

第三项已经影响现有代码中的某些路径，不仅是未来优化的风险。

### 1.3 后文路径约定

为使行号便于直接定位，以下使用路径前缀：

| 缩写 | 真实路径 |
|---|---|
| `J/` | `src/client/java/dev/luciora/client/` |
| `B/` | `src/client/java/dev/luciora/bridge/` |
| `D/` | `src/client/java/dev/luciora/diagnostics/` |
| `H/` | `src/harness/java/dev/luciora/harness/` |
| `T/` | `src/test/java/dev/luciora/` |
| `N/` | `native/src/` |
| `R/` | `F:/cpp/RadRay/modules/` |
| `LC/` | `F:/cpp/LuisaCompute/`，以锁定提交 `63e79e1a` 为准 |

Minecraft 方法后的行号来自实际 `LineNumberTable`。标为 **BCI** 的数字是字节码指令偏移，二者严格区分。

---

# 二、P0 必炸阻断

P0 指在相应改造条件成立时，能够从现有契约直接推导出编译失败、协议拒绝、确定性漏绘、资源错误，或无法保证 GPU 正确性的情况。并非表示当前版本已经发生全部这些故障。

## P0-01：高层接管挂在 FrameGraph 构建期，实际绘制时作用域已经消失

**【所属阶段与条目】第一、第二阶段 · 3、4**

### 触发机理与源码证据

Minecraft 26.4.1 的 `LevelRenderer.render` 实际流程如下：

| 原版位置 | 行为 |
|---|---|
| `LevelRenderer.render:191-192` | 确定 Improved Transparency |
| `:205` | `submitFeatures` |
| `:208` | `FeatureRenderDispatcher.prepareFrame` |
| `:257` | `addSkyPass` |
| `:261` | `addCloudsPass` |
| `:268,270` | 准备间接或普通地形绘制 |
| `:273` | `addMainPass` |
| `:279` | 将 Outline PostChain 加入图 |
| `:284` | `FrameGraphBuilder.execute` |
| `:297` | 清理目标集合 |
| `:301` | `PreparedFrame.close` |
| `:304` | `compileSections` |
| `:308-313` | dispatcher 加锁、上传、解锁 |

`LevelRenderer.addMainPass:466` 注册的是后续执行的 Runnable。

真正的绘制出现在 `LevelRenderer.lambda$addMainPass$0`：

```text
477  prepareTranslucents
496  executeWaterMask
499  getImprovedFogTextures
501  创建主 COLOR_DEPTH RenderPass
512  内联 Sky
514  executeSolid
517  blitSky
521  executeClassicTransparency
526  executeOit
529  executeOutline
532  executeSeeThrough
536  executeAlwaysOnTop
```

与此同时，原版 `FrameGraphBuilder.execute:50-73`，以及 BCI `1、77、86、168、190、252`，明确执行：

```text
裁剪 Pass → 解析顺序 → 分配资源生命周期
→ acquire → Runnable.run → release
```

若在 `addMainPass` 的 HEAD/RETURN 设置一个全局 `WORLD_MAIN` 标识，则该标识在真正绘制之前已经退出。

若将原版 FrameGraph 临时目标对象暂存到 Native，等世界结束再使用，则其逻辑资源可能已经释放或复用。

### 正确避坑解法

- `LevelRenderer.render` 负责创建世界帧上下文、提取场景和结束世界。
- `executeSolid`、`executeClassicTransparency`、`executeOutline` 等实际执行方法负责阶段切换。
- 必须包裹 Runnable 或实际调用点的地方使用 `try/finally` 或等价作用域。
- 在有效作用域内，将需要的资源转换成受 Tape 持有的真实资源引用、子资源范围和不可变描述符。
- Native RDG 只消费已经取得所有权或已受生命周期保护的数据。

**禁止让 Native 跨 FrameGraph 生命周期保存原版临时 ResourceHandle。**

---

## P0-02：删除原版地形 draw 后，Titan 会同时失去地形锚点和 Atlas/Lightmap 绑定

**【所属阶段与条目】第一、第二阶段 · 1、2、4**

### 触发机理与源码证据

`J/mixin/terrain/ManagedLayersMixin.java:45-62` 明确保留每层至少一条有效原版 draw：

```java
// Keep one valid draw per managed layer for the original atlas,
// lightmap and pass bindings.
```

Native 依赖这个锚点：

- `N/world/world_renderer.cpp:679-721`
  - 从原版 Draw 读取 `Atlas`、`Light`、`Sky`、`Clouds`、`CloudsDepth`、`Water`。
  - 取得 render area、scissor、extended color。
  - 缺少 Atlas 或 Lightmap 直接失败。
- `N/world/world_renderer.cpp:254-257` 校验 ordered 半透明层是否被执行。
- `N/tape/command_tape.cpp:598-605,730-733`：

```cpp
RADRAY_ERR_LOG("Missing translucent anchor for visible ordered terrain");
return false;
```

- `N/tape/command_tape.cpp:734-753` 的自动补充只覆盖 SOLID/CUTOUT 的额外深度视图，不提供完整主视图和半透明层。

另外，当前：

- `J/WorldScene.java:680-695` 还通过上一帧观察到的 layer、MDI、wireframe、透明模式决定省略哪些 draw。
- `J/mixin/terrain/ManagedLayersMixin.java:26-32` 同时触发可见性缓存失效。

如果直接取消 `extractSectionDrawGroups` 或 `ChunkSectionsToRender.renderLayers`，即使全部区段几何仍然驻留，Native 也可能没有任何执行这些几何的入口。

### 正确避坑解法

引入独立于原版空壳 draw 的地形阶段描述符，至少包含：

```text
TerrainStage
  Layer
  SceneEpoch
  GeometryLayout
  Atlas + Lightmap
  NormalAtlas + SpecularAtlas
  MaterialTable + Version
  Atlas mip range / sampler / anisotropy / RGSS
  ExtendedColor
  WaterMask / Sky / Clouds / CloudsDepth
  Projection / Fog
  RenderArea / Viewport / Scissor
  Ordered / Wireframe
  VisibleSectionRange
```

现有基础可以复用：

- `J/WorldScene.java:716-723`
- `J/renderpearl/CommandTape.java:677-723`
- `N/world/world_renderer.cpp:359-365`

先使 Native 能在**零个原版地形 draw** 的情况下完整构建 SOLID、CUTOUT、TRANSLUCENT，再删除原版锚点机制。

地形层为空、只有透明层、只有 CUTOUT、主视图不可见但屏外驻留仍影响阴影，都必须是合法输入。

---

## P0-03：只删除 CanvasPolicy 和 0A/0B，将使原版 Shader 与 Titan MRT 格式直接不匹配

**【所属阶段与条目】第一、第二阶段 · 3、4**

### 触发机理与源码证据

原版字节码 `RenderPassLayouts.<clinit>:9-13`：

| Layout | 附件 |
|---|---|
| COLOR_ONLY | RGBA8_UNORM |
| DEPTH_ONLY | D32_FLOAT |
| COLOR_DEPTH | RGBA8_UNORM + D32_FLOAT |
| WATER_MASK | R32_FLOAT |

Titan 的颜色输出则是：

- `N/world/titan_world_pipeline.cpp:1029-1036`
  - HDR：`RGBA16_FLOAT`
  - Reactive：`R8_UNORM`
  - VisBuffer：`R32_UINT`
  - Velocity：`RG16_FLOAT`

当前 `CanvasPolicy` 承担了实际转换职责：

- `J/renderpearl/CanvasPolicy.java:465-484`
  - 重定向投影 UBO。
  - 修改 Scene 投影矩阵。
  - 将 Pass opcode 改写为 `28`。
  - 将普通 Pipeline handle 替换成线性变体。
  - 更新能力声明。
- `J/renderpearl/spirv/SpirvPipelineTransformer.java:118-152`
  - 增加 fragment output location 1。
  - 执行分段 sRGB 解码。
  - 写入 ReactiveMask。
- `J/renderpearl/LucioraPipeline.java:469-506`
  - 构建双颜色目标的 PSO 状态。

Native 具有硬约束：

- `N/tape/command_tape.cpp:662-673`
- `N/pipeline/immediate_draw.cpp:41-43`
- `N/program/immediate_pipeline.cpp:118-139`

其中 `ImmediateDraw` 明确执行：

```cpp
if (!_pipeline || !_pipeline->ResolveProgram()
    || !_pipeline->Accepts(targets)) return false;
```

同时 RenderPearl `FrontendRenderPass.setPipeline` BCI `26-80` 会校验已编译 Pipeline 的 subpass 与活动 subpass 是否匹配。

因此，不能直接把原版主附件改成 RGBA16F，也不能仅在 Native 把所有原版 RGBA8 Pipeline 强塞进 Titan 的双 MRT。

### 正确避坑解法

清退 CanvasPolicy 的**逐帧裁决和回写策略**，保留并重构其确定性转换能力：

```text
原版 RenderPipeline
        │
        ├─ 原版目标变体：GUI / RTT / Outline / LDR 管线
        ├─ HDR Forward 变体：Titan 世界绘制
        ├─ HDR Instanced 变体：可实例化世界模型
        └─ HDR Crumbling 变体：物理裂纹
```

要求：

1. 在编译/注册时生成对应变体。
2. 在实际阶段录制时直接选定正确 handle。
3. 将目标格式、例程、写掩码、深度状态、混合及 Reactive 策略纳入 PSO key。
4. 原版 Frontend 保持其合法布局；由 Luciora 的执行协议决定 Native 实际目标。
5. 去掉帧末追溯修改整个命令流的机制。

**最终可以删除 `CanvasPolicy` 类，但其目前承担的 Shader、投影和附件转换职责必须有明确的新归属。**

---

## P0-04：纯原版世界中存在大量无法进入 Titan Rigid GBuffer 的合法绘制

**【所属阶段与条目】第一、第二阶段 · 3、4**

这是整条路线里最容易被低估的阻断项。

### 触发机理与源码证据

`N/world/titan_rigid_gbuffer.cpp:72-90,124-130` 对可替换刚体有严格条件：

- `ClaimedCanvas`
- `WORLD_LIT`
- `SemanticKind::Rigid`
- `AlphaMode < 2`
- 实例数据存在且 stride 正确
- 具备 Shader 替换和已知顶点位置能力
- TriangleList
- Fill
- 无混合
- 全颜色写入
- 深度测试及深度写入开启
- `GreaterEqual`
- 无 stencil、无 depth bias
- 存在有效 mesh 和 atlas

因此，合法原版 draw 有相当一部分不会进入此路径。

当前这些剩余不透明绘制由：

- `N/world/titan_world_pipeline.cpp:1515-1553`

统一送入：

```text
Titan.Prelit0A
Titan.Resolve0AOwnership
```

并使用 `alpha = -1024.0f` 的哨兵判断像素所有权。

后续：

- `N/shader/titan_pipeline_shaders.cpp:799-810,837-838`
- `N/shader/titan_lighting_shaders.cpp:244-268`

会清除被覆盖的 GBuffer/Velocity，并在存在深度但没有合法 GBuffer 时读取 `preHdr0A`。

源码注释虽以 Sodium 等为例，但判断条件实际覆盖**全部未被 VisBuffer 或 Rigid GBuffer 接管的绘制**。

直接删除会导致：

- 原版特殊模型消失。
- 被前景覆盖的地形 GBuffer 继续参与着色。
- 遮挡错误。
- 局部黑洞。
- 错误运动矢量。
- 阴影、AO 历史污染。

### 正确避坑解法

必须建立固定的 **HDR ForwardOpaque / ForwardEffects** 通道。

建议首版采用：

```text
Terrain VisBuffer
→ VisBuffer Resolve
→ Rigid GBuffer
→ AO / Shadow / DeferredLighting
→ ForwardOpaque
→ 最终不透明深度与颜色快照
→ Crumbling
→ Ordered Transparency
```

其中：

- 能明确替换的模型进入 GBuffer。
- 其余原版模型使用保留原始几何和原始 Shader 语义的 HDR Forward 变体。
- 正确执行深度测试、深度写入、blend、discard、bias、viewport、scissor。
- 写入有效 Reactive，或者提供正确速度；不能沿用背后地形的速度。
- 需要参与 AO、屏幕空间阴影的 ForwardOpaque，应增加等价深度预通过及明确的表面所有权。
- 如果首版没有该预通过，应明确其 AO/阴影参与范围，并保证最终深度快照在 ForwardOpaque 完成后生成。

这条固定 Forward 路径属于旗舰架构的正式组成部分，不需要任何运行期降级判定。

---

## P0-05：删除模型观察前端会让部分原版实体直接退化为零顶点

**【所属阶段与条目】第一、第二阶段 · 2、3、4**

### 触发机理与源码证据

`J/world/ModelCapture.java:264-290` 中的 deferred bake 为减少原版顶点生成成本，会执行：

```java
MemoryUtil.memSet(buffer.luciora$buffer().reserve(bytes), 0, bytes);
buffer.luciora$vertices(...);
```

随后记录模型、姿态和延迟烘焙信息。

也就是说，原版顶点计数和偏移仍然合法，但某些顶点内容是零。

当前：

- `J/world/ModelCapture.java:293-305,390-402`
- `J/renderpearl/LucioraRenderPassBackend.java:284-292`

在实例化失败或需要真实顶点路径时，会执行 `restoreVertices`。

此外：

- `J/mixin/backend/RenderPassMixin.java:97-128`
- `J/world/DrawCapture.java:202-246,314-316`

负责捕获已解析的 uniforms、顶点切片、实例化机会和 draw 的实际语义。

特别是 `RenderPassMixin.java:114-118`，观察点位于每条 `drawMultipleIndexed` 的 per-draw uploader 执行之后。

若按照“双前端清理”直接删除这些类，同时没有关闭或替换 deferred bake，原版实体仍可能发出合法 DrawIndexed，但读取的是全零顶点。

### 正确避坑解法

将职责拆开：

| 职责 | 处理 |
|---|---|
| 第三方身份、来源审查、兼容性裁决 | 删除 |
| 最终 draw 绑定和实际顺序捕获 | 迁入统一录制器 |
| 模型 → Mesh → 实例转换 | 保留并直接接入固定阶段 |
| 延迟烘焙的原始顶点恢复 | 保留，直至不存在任何需要恢复的路径 |
| 验证侧描述符生成 | 独立于生产录制，按需启用 |

建议迁移期间先关闭 deferred bake，验证全部原版真实顶点路径，再接入新的实例化录制器，最后重新启用该优化。

---

## P0-06：Improved Transparency 是一套独立的多子通道渲染协议

**【所属阶段与条目】第一、第二阶段 · 3、4；后续条目 17**

### 触发机理与源码证据

Minecraft 26.4.1 已有真正的多子通道 OIT。

`RenderPassLayouts.<clinit>:23-60` 明确存在五个 subpass：

| Subpass | 名称 |
|---|---|
| 0 | Depth Bounds |
| 1 | Depth Bounds Cull |
| 2 | Transmittance |
| 3 | Accumulate |
| 4 | Composite |

但 `OitStage` 枚举只有三个几何阶段：

```text
DEPTH_BOUNDS
TRANSMITTANCE
ACCUMULATE
```

`LevelRenderer.executeOit:627-682`：

- 建立多附件 Pass。
- 使用 `DontStore`、`DontLoadDontStore`。
- 多次执行半透明地形、features、边界、天气、云。
- 显式 `nextSubpass`。
- 执行 Cull 和 Composite 全屏绘制。

现有 Luciora 已经在多个地方耦合此行为：

- `J/mixin/backend/LucioraBackendMixin.java:29-31`
- `J/mixin/world/GameRendererMixin.java:46-51`
- `J/mixin/world/OptionsMixin.java:31-61`
- `J/mixin/option/GraphicsOptionsMixin.java:67-73`
- `J/terrain/GpuWorldScene.java:176,248-250`
- `J/renderpearl/LucioraGpuDevice.java:934-946`

其中，`lockedOit` 为真时，半透明地形会保留 `NATIVE_RAW` 布局，当前 Titan 还会因为 tiled OIT 进入 0B。

如果只删除 `TILED_OIT` veto：

- 原版可能仍然录制五阶段 OIT。
- 地形可能仍为 RAW。
- Titan 可能按 SoA ordered HDR 解析。
- OIT 几何可能被误执行三次。
- Input Attachment 和输出格式无法匹配。

### 正确避坑解法

这里需要明确一次产品决策。

**我建议第一版旗舰路径在启动时固定经典透明，后续由 Titan 自己实现物理水体和需要的透明方案。** 这是本次推演提出的施工选择，尚未获得你的单独确认。

若采用此方案，修改点必须成套完成：

1. 启动时计算 Titan 的有效透明模式。
2. 同步原版 OptionsRenderState。
3. 同步 `GameRenderer.useImprovedTransparency`。
4. 同步区段打包布局。
5. 同步 Native `TransparencyModel`。
6. UI 明确显示 Titan 采用的有效模式，避免永远提示重启或静默错配。
7. `luciora:vanilla`、`luciora:passthrough` 继续维护各自合法的原版透明执行方式。
8. Wireframe 明确使用对应的独立调试路径。

若要求 Titan 首版完整支持 Improved Transparency，则必须将上述五阶段协议重新设计成独立的 HDR OIT RDG 子图，包括所有几何重播及附件生命周期。

**不能保留选项显示开启，实际画面却静默执行另一套透明策略。**

---

## P0-07：纯原版的 Sky、Improved Fog、Clouds、WaterMask 具有真实资源依赖

**【所属阶段与条目】第二阶段 · 4；后续条目 16、17**

### 触发机理与源码证据

原版：

- `LevelRenderer.render:220-240` 分配 `R32_FLOAT` WaterMask、天空、云和透明相关目标。
- `LevelRenderer.lambda$addMainPass$0:493-510`：
  - 有水体遮罩时执行 `executeWaterMask`。
  - 取得 `getImprovedFogTextures`。
  - 将 WaterMask 绑定到主 Pass。
- `LevelRenderer.getImprovedFogTextures` BCI `26-85` 实际读取天空和云资源。
- `ChunkSectionsToRender.renderLayers` BCI `139-179` 将这些资源绑定到 Shader。

Luciora 当前也在真实消费这些资源：

- `J/renderpearl/LucioraPipeline.java:132-135`
- `N/world/world_renderer.cpp:697-720`
- `N/shader/builtin_shader_common.cpp:138-163`

尤其是：

```cpp
if (pz <= waterMask.read(...).x) {
    raster_discard();
}
```

随后还有天空背景、云深度、淡入及雾混合。

而 Titan 自己在：

- `N/shader/titan_lighting_shaders.cpp:244-268,455-459`

执行物理天空和 Aerial Perspective。

直接取消原版 Sky Pass 可能造成未定义采样；保留全部旧 Forward 雾再叠加 Titan 大气，则可能重复施雾。

### 正确避坑解法

建立逐资源所有权：

| 资源或功能 | Titan 首版建议 |
|---|---|
| WaterMask | 保留真实绘制及采样，直至有完全等价替代 |
| 天空最终颜色 | 由 Titan 大气系统负责 |
| 原版 Improved Fog 所需天空 | 在仍有消费者期间保留合法辅助目标 |
| Clouds / CloudsDepth | 保留生产和消费关系，随后整体迁移 |
| Forward 实体及地形雾 | 明确是原版雾还是 Titan 雾，每个像素只执行一次 |
| 浓雾、特殊介质、效果遮天 | 提取原版真实条件供 Titan 使用 |

`LevelRenderer.shouldRenderSky:400-408` 还检查：

- Boss fog。
- Powder snow。
- Lava。
- 实体效果是否遮挡天空。
- Skybox 是否为 NONE。

仅传递维度 ID 和 CameraMedium 不能完全恢复这些语义。

---

## P0-08：地形材质 LUT 删除涉及两套独立二进制协议

**【所属阶段与条目】第一阶段 · 1、2**

### 触发机理与源码证据

目前存在两套独立数据传输路径。

#### 路径 A：Scene ABI v12

- `native/include/luciora/bridge.h:6,146-159,191-217`
- `N/bridge.cpp:60`
- `B/SceneFrameWriter.java:18-19,55-76,132`

主要布局：

```text
Terrain descriptor size = 136 bytes
Material LUT atlas      = +112
Capability flags        = +128
Takeover level          = +132
```

#### 路径 B：GPU Tape Scene Core

- `J/renderpearl/CommandTape.java:677-710`
- `N/world/world_renderer.h:36-39`

对应偏移为：

```text
BlockAtlas      +264
Lightmap        +272
NormalAtlas     +280
SpecularAtlas   +288
MaterialLut     +296
MainDepth       +304
MaterialTable   +312
LutWidth        +320
LutHeight       +324
MaterialCount   +328
Capabilities    +332
Takeover        +336
...
Core payload    368 bytes
```

`J/renderpearl/CommandTape.java:902` 还直接复制 368 字节的 continuation。

校验点：

- `N/scene/scene_sink.cpp:544-565`
- `N/world/world_renderer.cpp:218-239,359`
- `B/NativeBindings.java:82-90`
- `J/rhi/NativeBindings.java:93-125`
- `B/NativeManifest.java:29-32,137-149`
- `tools/native.py:20-23`

当前 GPU ABI 为 82；Scene/GPU ABI 信息结构分别为 76/248 字节。

若只在 C++ 结构体中物理删除字段，Java 将可能把 MainDepth、MaterialTable 等解释成其他资源。

另外，`N/world/world_renderer.h:15-21` 中：

```cpp
ExternalTerrain = 3,
ManagedTerrain = 4,
CrumblingOverlay = 5
```

Java `CommandTape.java:1263-1272` 直接写入相应整数。删除枚举后不能让后续数值自动前移。

### 正确避坑解法

建议两步实施：

**第一步：功能退役。**

- 删除 LUT 的构建、上传、使用、配置、UI。
- 既有二进制槽位置零，改名为保留字段。
- 移除对应能力位的生产和消费。
- 将 ExternalTerrain 的数值 3 退役，保留 4、5 的数值。
- 保持版本匹配与结构校验。

**第二步：协议清理。**

与新的 WorldFrame/Stage 协议一起统一升级 ABI，清理保留槽和旧 takeover 语义，同时更新：

- C ABI 头。
- Java FFM 布局。
- Native 静态断言。
- Tape wire schema。
- Manifest。
- Python 打包校验。
- Native 集成测试。
- Benchmark telemetry 偏移。

不要在不同提交中单侧改变二进制布局。

---

## P0-09：`trusted`、ShaderOrigins 和 TerrainGate 删除会连带破坏原版工厂识别

**【所属阶段与条目】第一阶段 · 1、2、3**

### 触发机理与源码证据

`J/world/Pipelines.java` 当前把几种职责混合在一起：

- `:277-346` Shader 来源和地形 veto。
- `:296-320` 原版实体裂纹工厂、签名与来源。
- `:380` ordered 透明地形的 Shader、布局、WaterMask、Fog 等条件。
- `:489-546` 原版实体材质语义、Rigid 候选与 Pipeline 元数据。

其中 `resolve` 存在：

```java
if (info == null || info.standard || candidate == null
    || !trusted(pipeline, source)) {
    return;
}
```

同时：

- `J/renderpearl/GlslTranslator.java:62-64` 使用 trusted 决定实例化变体生成。
- `J/renderpearl/LucioraPipeline.java:93-130` 使用其判断地形和裂纹。
- `J/renderpearl/LucioraGpuDevice.java:1268-1277` 使用其决定 D3D12 ZeroBase、裂纹、编译变体。

因此，如果机械删除 `trusted()` 调用并统一返回 false，地形、刚体和裂纹识别会一起失效。

若统一返回 true，又可能把原版中语义不同的布局全部作为可替换模型处理。

### 正确避坑解法

保留 `J/mixin/world/PipelineFactoryMixin.java:17-55` 提供的正向工厂语义：

```text
terrain
entity
block
item
particle
entityShadow
crumbling
beaconBeam / text / additiveVisualEffect / lines / worldBorder ...
```

新结构分为：

- 原版工厂角色。
- Vertex Layout。
- Alpha / Blend / Depth 状态。
- 资源绑定契约。
- 是否可实例化。
- 是否可进入 GBuffer。
- 是否为裂纹、特殊效果或普通 Forward。

删除：

- 是否来自第三方。
- Shader/include 来源追溯。
- 外部地形撤销机制。
- 动态 veto 集合。
- 合成目标冲突检测。

另外，`J/renderpearl/ShaderProgramCache.java:75-99` 当前缓存键包含 trusted、zeroBase 及 `linear1-`、`crumbling1-` 前缀。改造时必须更新变体缓存版本，避免复用旧接口的二进制 Shader。

---

## P0-10：F3+T 重载生命周期与 CP-03 耦合过深，整体删除会产生异步悬空资源

**【所属阶段与条目】第一、第二阶段 · 2、3、5**

### 触发机理与源码证据

生产路径：

- `J/mixin/world/SimpleReloadInstanceMixin.java:28-82`
  - 注册整体 reload。
  - 捕获 listener 启动异常和 aggregate completion。
- `J/mixin/world/ShaderManagerMixin.java:41-63,65-103`
  - 注册 ShaderSource。
  - 创建 reload attempt。
  - 绑定异步产生的 Configs。
  - 失败时 abandon 和 retire。
- `:119-158`
  - 激活已应用 ShaderSource。
  - 刷新预热队列。
  - 重载 Pipeline 配置。
- `J/mixin/world/PipelineCacheMixin.java:23-33`
  - PipelineCache 关闭后退休绑定的 ShaderSource。
- `J/renderpearl/LucioraGpuDevice.java:237-256,350-553`
  - 预热任务的 generation、作用域和异步管理。

地形侧：

- `J/mixin/world/LevelMaterialsMixin.java:27-41`
- `J/mixin/world/ModelManagerMixin.java:15-19`
- `J/terrain/GpuWorldScene.java:159-182`
- Minecraft `Minecraft.lambda$reloadResourcePacks$2` BCI `4` 调用 `allChanged()`。

F3+T 并不保证所有异步工作按创建顺序结束。

典型触发：

```text
Reload A 开始
→ Reload B 开始
→ B 先完成并应用
→ A 的部分 Shader 编译随后返回
→ A 的旧任务把结果注册到当前 Pipeline
→ B 的世界数据使用 A 的过期变体
```

另一个触发是 Shader listener 正常完成，其他资源 listener 失败，造成整个 reload 失败，但部分预热资源已经注册。

### 正确避坑解法

必须保留 CP-03 的生命周期核心：

```text
Pending generation
    ├─ Prepare
    ├─ Compile
    ├─ Prewarm
    ├─ Apply → Active
    └─ Cancel / Fail → Retired
```

要求：

- 预热队列有界。
- Worker 只生成可独立持有的结果。
- 最终注册由拥有设备的线程完成。
- 旧 generation 不能向 active generation 迟到发布。
- 无论失败来自 Shader listener、其他 listener、关闭还是队列饱和，都能退休资源。
- Reload 成功后，材质表、PBR atlas、模型网格、驻留区段和 Shader 代际必须一致。
- GpuMaterialTable 等旧资源继续由在途 Tape 和 GPU fence 保护。

可以删除 CP-03 中的来源调查、延迟 veto、兼容性证明，但不能删除异步代际管理。

---

## P0-11：世界中途提交与原版 RenderPass 关闭是完全不同的操作

**【所属阶段与条目】第一、第二阶段 · 3、4；后续条目 9、15**

### 触发机理与源码证据

RenderPearl：

- `FrontendCommandEncoder.submitRenderPass:131` 结束一个 RenderPass。
- `FrontendCommandEncoder.submit:46` 才真正提交 CommandEncoder。

Luciora：

- `J/renderpearl/LucioraCommandEncoderBackend.java:73-105`
  - `prepareMidWorldSubmit`
  - `memory.seal`
  - `enqueue`
  - `reclaimStorage`
  - `freshTape`
  - `publish`
- `:130-148` 的 `submitRenderPass()` 只执行 `tape.endRaster()` 和关闭录制器。

当前中途提交：

- `J/renderpearl/CommandTape.java:847-916`
  - 终止 Canvas。
  - 记录触发原因。
  - 将 ordered flag 分配给正确的 Tape。
  - 复制 Scene Core、环境、资源表和可见区段。
- `:797-807` 禁止在存在读回、fence、timestamp、提交回调等条件时任意延迟 flush。
- `J/renderpearl/LucioraGpuDevice.java:776-825` 的配置重载、更新、保存会请求 `submitExternalFlush`。

原版正常帧末还存在 `Minecraft.renderFrame` BCI `704` 的提交。

本次生产源码搜索中，`requestInternalStagingFlush` 主要看到定义和设备转调，没有发现足以证明日常原版每帧都会触发中途 staging flush 的生产调用。因此可以清理相应模拟对抗逻辑，但不能据此取消全部提交边界。

### 正确避坑解法

引入明确的两级状态：

```text
WorldFrame
    ├─ Recording Segment 0
    ├─ Recording Segment 1
    └─ Final Segment
```

首版可以将 Titan 世界主阶段限定为一次完整提交区间，同时：

- 可延迟的内部 staging flush 在世界边界执行。
- 配置重载放在无活动世界帧时处理。
- 必须即时完成的显式读回、fence、回调具有明确合法边界。
- 禁止将等待 CPU 的读回请求延迟到调用者等待结束之后。
- 若未来需要多 Segment 提交，则显式携带持久资源和世界事务信息。

保留 Native：

- `N/session/modular_frame_pipeline.cpp:165-214`

其中：

```cpp
if (!plan.Submit(slot.GetQueue())) {
    rollback();
    return false;
}
...
_tape->Pipeline->CommitFrameState();
```

**历史状态只能在真实提交成功后发布。** Java enqueue 成功、Tape 封口、RDG 构建完成，都不足以替代这个条件。

---

## P0-12：原版裂纹有两条提交路径，只挂 breakingOverlay 必然漏绘

**【所属阶段与条目】第一、第二阶段 · 3、4，CP-04**

### 触发机理与源码证据

Minecraft 字节码：

#### 路径一：普通方块

`SubmitNodeCollection.submitBreakingBlockModel:312-313`，BCI `15-50`：

- Improved Transparency 开启且相应 boolean 为真时，选择 `DESTROY_TYPES_OIT`。
- 同一 boolean 决定提交到 `breakingOverlay` 或 `solid`。

#### 路径二：实体模型及特殊模型

`SubmitNodeCollection.submitCrumblingOverlay:244-257`，BCI `2-76`：

- 根据 `affectsCrumbling`。
- 根据 `hasBlending`。
- 在 `solid` 和 `breakingOverlay` 之间分流。

`FeatureRenderDispatcher$PreparedFrame.executeTranslucent:161-162` 仅覆盖后一部分裂纹。

这意味着仅在 `executeTranslucent` 的 breakingOverlay phase 接管，普通不透明方块裂纹可能完全丢失。

此外：

- `RenderPipelines.lambda$crumbling$0:556-557` 设置 GE 深度测试、不写深度及原版 depth bias。
- `RenderPipelines.lambda$crumbling$1:560` 采用特殊乘法混合。
- 原版资源 `assets/minecraft/shaders/core/rendertype_crumbling.fsh:19-42` 先执行纹理采样、`alpha < 0.1` discard，并存在雾及 OIT 变体。

Luciora 物理裂纹实现：

- `J/renderpearl/spirv/SpirvPipelineTransformer.java:155-179`
- `J/renderpearl/LucioraPipeline.java:489-506`

定义：

\[
M=\operatorname{pow}(\operatorname{clamp}(2C_{\mathrm{sRGB}},0,1),2.2)
\]

\[
C_{\mathrm{HDR,out}}=C_{\mathrm{HDR,dst}}\cdot M
\]

保持原有 Alpha，Reactive 使用 MAX 聚合。

### 正确避坑解法

- 从 `RenderPipelines.crumbling` 工厂取得明确的裂纹语义。
- 在真实 Draw 执行时捕获普通 `solid` 和 `breakingOverlay` 两条来源。
- 采用专用物理 HDR Crumbling Pass。
- 保留 discard、depth bias、GE、只读深度、Alpha 保持和 Reactive MAX。
- 保留每条裂纹实际使用的矩阵、顶点和纹理版本。
- 将普通不透明表面的裂纹放在不透明光照完成后、前景半透明绘制之前。
- 单独验证玻璃、含水方块、箱子等特殊裂纹，不可无条件将所有裂纹重排至同一位置。

`N/world/world_pipeline.cpp:6-13` 当前原生判定只检查语义、两个颜色目标、深度读写等，建议在新协议中增加明确的裂纹 Pipeline 类型和必要状态校验。

---

## P0-13：直接移除旧顺序检测会让跨 Pass 写入、Viewport 和 Timestamp 被错误重排

**【所属阶段与条目】第一、第二阶段 · 3、4，CP-04**

### 触发机理与源码证据

当前 Titan：

- `N/world/titan_world_pipeline.cpp:96-99` 根据 AlphaMode、Particle 等推测透明分界。
- `:867-970` 检查透明之后的深度写、重复地形、裂纹资源覆盖、Timestamp 冲突。
- `:1082-1189` 恢复 viewport、调整节点顺序、执行副作用。
- `:1790-1815` 分离 Crumbling 和 Translucent。

Native Tape：

- `N/tape/command_tape.cpp:993-1044`

检查非 claimed Pass、tiled Pass、纹理写入及 Buffer 覆盖。

例如：

```text
Pass A：裂纹采样 UBO[0..64)，纹理 X
Upload：覆盖 UBO[0..64) 或纹理 X
Pass B：使用新数据
```

若将全部上传统一前移，再把裂纹统一后移，Pass A 将读到 Pass B 的资源版本。

再例如：

```text
Pass A：设置局部 Viewport
Pass B：新建 RenderPass，未显式设置 Viewport
```

原版 Pass B 需要恢复自己的默认完整 viewport。简单扁平化会继承 Pass A 的局部 viewport。

同理，Timestamp 被改到另一组绘制前后，虽然画面可能正常，GPU 查询的结果已经错误。

### 正确避坑解法

把现有事后推断转换成录制期明确协议：

- 上传、拷贝、读回、查询形成有序命令区间。
- 存在写后读依赖时通过 RDG 资源版本或不可变切片保存原值。
- 保留原始 render area、viewport、scissor 和每个原始 Pass 的重置点。
- Timestamp 保留顺序屏障、不可裁剪语义。
- 对已经明确允许重排的纯几何阶段进行重排。
- 录制期不能满足协议时报告内部错误，不绕回 0A/0B。

相关现有测试应迁移，详见后文 CP-04 裁决。

---

## P0-14：LuisaCompute 自动越界检查会让边缘线程跳过 Shared 初始化与 barrier

**【所属阶段与条目】GPU 优化阶段 · 12、14；后续条目 15、16**

**这是本次审查发现的一个可以独立修复的现存正确性风险。建议正式施工时优先处理。**

### 触发机理与源码证据

锁定 LuisaCompute 提交 `63e79e1a`：

#### DXIL

- `LC/src/backends/common/dxil/dxil_codegen/emit.cpp:270-281`
- `LC/src/backends/common/dxil/dxil_codegen/function.cpp:761-785`

Compute kernel body 前调用：

```cpp
emit_dispatch_bounds_guard();
```

#### SPIR-V

- `LC/src/backends/common/spirv/spirv_codegen/emit.cpp:1319-1380`

在 kernel body 前比较：

```text
dispatch_id.x >= dispatch_size.x
dispatch_id.y >= dispatch_size.y
dispatch_id.z >= dispatch_size.z
```

越界线程跳到 return block。

而 Luciora：

`N/pipeline/luisa_pass.cpp:589-607`

```cpp
groups = {
    CeilDiv(threadsX, block[0]),
    CeilDiv(threadsY, block[1]),
    ...
};
```

虽然物理 Group 数已向上取整，但 push 的逻辑线程数仍是：

```cpp
{threadsX, threadsY, threadsZ, kernelId}
```

所以仅在 DSL kernel 内部写：

```cpp
$if (px.x < width && px.y < height) {
    ...
};
sync_block();
```

无法保证所有物理线程到达 `sync_block()`。

### 已存在的风险一：LumHistogram

- `N/world/titan_post_process.cpp:123-134`
- `N/shader/titan_post_shaders.cpp:201-226`

现有实现：

```text
16×16 threads
Shared<uint32_t> localBins[256]

每线程清理一个 bin
→ barrier
→ 有效像素计数
→ barrier
→ 每线程回写一个 bin
```

提交的逻辑线程尺寸仍为原始 `inputs.Width, inputs.Height`。

以 1920×1080 为例：

```text
1080 % 16 = 8
```

最后一行 Group 只有一半线程进入用户 kernel。

于是边缘 Group 的部分 bin 没有负责它的初始化和回写线程。即使暂时不讨论具体驱动的 barrier 行为，直方图本身也不能保证完整。

### 已存在的风险二：TileClassify

- `N/world/titan_world_pipeline.cpp:1603-1612`
- `N/shader/titan_pipeline_shaders.cpp:823-864`

这里使用 `8×8`、Shared groupMask、两次 `sync_block()`，仍然传原始屏幕宽高。

在非 8 倍数窗口尺寸下存在相同的协作线程完整性问题。

### 未来风险：VsmMarkPages

- `N/world/titan_vsm.cpp:1280-1288`

当前按原始宽高 dispatch。当前版本没有新 Shared 双位图；加入后必须同时改调度。

### 正确避坑解法

直接采用工程已存在的正确范例：

`N/world/titan_ao.cpp:381-395`

```cpp
const uint32_t dispatchW = ((width + 15u) / 16u) * 16u;
const uint32_t dispatchH = ((height + 15u) / 16u) * 16u;
```

实现原则：

```text
传给 Luisa 的逻辑线程数 = 补齐整组后的线程数
传给 Shader 参数的真实图片尺寸 = 原始宽高
所有线程执行 Shared 初始化与 barrier
仅真实像素访问纹理或写输出
```

`N/world/titan_cull.cpp:33-37` 也已有按整组生成线程数的范例。

建议提供显式的 `FullWorkgroups` 调度策略供协作型 kernel 使用，不要全局无差别补齐所有 kernel。

**LuisaCompute 此处是已确认的后端约束。完全可以在 Luciora 侧规避，无需修改 LuisaCompute。**

---

# 三、P1 高危隐蔽错误

## P1-01：Sodium 清退存在大量非显式依赖，且完整 Fabric API 仍可能改变原版执行路径

**【所属阶段与条目】第一阶段 · 1、2**

### 触发机理与源码证据

应同时核查以下清退面：

| 文件 | 清退内容 |
|---|---|
| `build.gradle:11,117,123-124,138-152,209` | Sodium 属性、依赖、运行配置、校验任务、启动参数 |
| `gradle.properties:6` | `sodium_version` |
| `gradle/native.gradle:142,196,222,247` | 启动描述符与 classpath 过滤 |
| `src/main/resources/fabric.mod.json:24-27` | suggests 和 config entrypoint |
| `src/client/resources/luciora.client.mixins.json:3,17` | 旧插件及 Sodium backend Mixin |
| `J/gui/SodiumConfigIntegration.java:29` | Sodium UI 集成 |
| `J/mixin/backend/SodiumDrawBackendMixin.java:12-18` | 后端选择 |
| `J/mixin/world/ExtendedAtlasFeatureMixin.java:14` | 字符串形式的 Sodium Mixin target |
| `J/terrain/TerrainSource.java:11-12` | 外部 Provider 选择 |
| `J/WorldScene.java:93,111-172` | 外部来源、veto、外部语义 |
| `src/harness/resources/luciora-harness.mixins.json:3,11-31` | Harness Sodium 和冲突测试入口 |
| `H/SodiumProbe.java:4-7` | 对 Sodium 类型的直接依赖 |
| `H/mixin/TerrainPlugin.java:46-81` | 旧对抗夹具及 Sodium 判定 |

还有容易漏掉的一层：

- `build.gradle:126-127` 当前依赖完整 Fabric API。
- `J/mixin/terrain/SectionBufferBuilderMixin.java:25-33` 有原版和 Indigo 两个 `addQuad` 写入点。
- `J/mixin/world/AtlasSubmitMixin.java:14-20` 存在 Fabric 扩展提交。
- `J/material/PbrAtlases.java:76,157-170` 使用 SpriteFinder。

即使完全没有 Sodium，当前 Fabric API 的实际加载组合仍可能走 Indigo 的几何写入器。

### 正确避坑解法

- 清退所有 Sodium 引用及外部 Provider。
- 明确最终发行依赖中是否仍含 `fabric-renderer-api-v1` 和 Indigo。
- 如果最终纯原版发行路径排除这些模块，则同步清理对应 FRAPI 代码。
- 如果基础发行依赖仍会启用这些写入点，则必须完成面元数据写入路径的替换后再删除对应 Mixin。

不需要重新建立第三方兼容，也不需要现在给 `fabric.mod.json` 添加 `breaks`。

---

## P1-02：ASM 插件还在控制功能启用与原版遮挡图修复

**【所属阶段与条目】第一阶段 · 2**

### 触发机理与源码证据

`J/mixin/TerrainPlugin.java:41-55` 除了 Sodium 和兼容性，还决定：

- `PreferredGraphicsApiMixin` 是否启用。
- `ManagedLayersMixin` 是否启用。
- `SectionOcclusion*` 是否启用。

`J/mixin/TerrainPlugin.java:59-109,146-189`、`J/mixin/TerrainContract.java:32-69`、`J/terrain/TerrainGate.java:7-56` 才是主要兼容审查和 veto 机制。

而：

- `J/mixin/terrain/SectionOcclusionGraphMixin.java:43-97`
- `J/terrain/SectionOcclusionFix.java:10-30`

维护了已经访问节点获得新方向后的重新传播，以及缺少中间区段时的反向依赖唤醒。

`J/mixin/option/PreferredGraphicsApiMixin.java:21-34` 还修改原版 Graphics API 枚举。

### 正确避坑解法

- 删除全部运行期 ASM 字节码审查与第三方冲突机制。
- 将后端可用性检查改为明确的启动条件。
- 将 ManagedLayers 的有效职责迁入固定地形路径。
- 保留 SectionOcclusionGraph 的原版正确性修复。
- 保留 `SectionBufferBuilderMixin.java:18-22` 的 32/128 字节真实布局断言。

锁定 26.4.1 后，必要 Mixin 的目标缺失应在开发期或启动期直接暴露，不需要重新引入运行时字节码警察。

---

## P1-03：移除 AtlasMaterialLut 时误删 PBR、流体识别和真实材质表

**【所属阶段与条目】第一阶段 · 1；后续条目 17、18**

### 触发机理与源码证据

当前存在三类容易被混淆的数据：

1. `AtlasMaterialLut`：通过 Atlas UV 推断材质。
2. `GpuMaterialTable`：按精确 primitive material ID 查询的 GPU 材质表。
3. `_n/_s` PBR companion atlas：像素级表面参数。

`J/material/PbrAtlases.java:39-76,106-109,125-170,173-195` 同时维护 LUT、PBR companion、sprite flags、流体 UV 查找和动画。

`J/material/MaterialTable.java:95-129` 提供材质快照。

`J/renderpearl/GpuMaterialTable.java:13-34` 使用 64 字节不可变 GPU 材质版本。

`N/world/titan_world_pipeline.cpp:1440-1495` 的 VisBufferResolve 实际绑定：

```text
CombinedClusters
MaterialTable
BlockAtlas
NormalAtlas
SpecularAtlas
```

因此 AtlasMaterialLut 可以清退；精确材质表及 PBR atlas 要保留。

还有配置耦合：

- `J/config/LucioraConfig.java:39,131-175,203,265`
- `J/mixin/option/VideoSettingsMixin.java:55,79,93,102-108,247`
- `J/renderpearl/LucioraGpuDevice.java:1068-1069`
- `src/client/resources/assets/luciora/lang/{en_us,zh_cn}.json:30`
- `D/ExtractionProfile.java:29-53,87,126`
- `N/world/world_pipeline_registry.cpp:10-14`

### 正确避坑解法

完整删除 LUT 专项；保留：

- 精确 primitive material ID。
- `MaterialTable` 和 `GpuMaterialTable`。
- `_n/_s` companion atlas。
- PBR flags。
- 流体缺少 `MaterialInfo` 时的 UV 查找。
- PBR 动画与 mip 生成。
- 物理大气 LUT、BRDF LUT、CORTAO LUT。

最后三类 GPU LUT 与本次 AtlasMaterialLut 清退无关。

---

## P1-04：`luciora:vanilla`、`luciora:passthrough`、`verify=true` 仍是三个独立契约

**【所属阶段与条目】第一、第二阶段 · 1～4**

### 触发机理与源码证据

`N/world/world_pipeline_registry.cpp:28-67`：

| Pipeline | Canvas | 地形格式 | 透明策略 |
|---|---|---|---|
| `luciora:passthrough` | LDR | Native Raw | Passthrough |
| `luciora:vanilla` | LDR | Native Raw | VanillaOrdered |
| `luciora:titan` | Linear Reactive | Titan Cluster SoA | VanillaOrdered |

`N/world/vanilla_world_pipeline.cpp:8-23` 明确拒绝 claimable HDR canvas。

其他隐式耦合：

- `J/config/LucioraConfig.java:46` 默认世界管线仍为 `luciora:vanilla`。
- `:260-265` Mojang backend 会关闭 managedWorld。
- `J/renderpearl/LucioraGpuDevice.java:1097-1119` 启动时还有外部地形和设备不支持引发的 fallback。
- `N/session/renderer.cpp:355-385` 只能锁定一次世界管线。
- `D/ExtractionProfile.java:46-64` 初始 FULL profile 用于 Mojang 提取。
- `J/SceneResources.java:74-104` 在 VERIFY 或 Mojang 模式下启动验证 sink。
- `J/terrain/VanillaTerrainAdapter.java:19-39,69-72` 维护非驻留和验证路径。

若把“纯原版”全局等同于 Titan SoA，就可能导致 LDR 管线、Mojang 验证路径直接失效。

### 正确避坑解法

保留启动期确定的管线边界：

```text
Mojang backend
    └─ 原版执行 + 可选场景验证

Luciora RHI
    ├─ passthrough：LDR 原始语义
    ├─ vanilla：LDR 原版有序地形
    └─ titan：固定 HDR + SoA + Titan RDG
```

- `verify=true` 只增加检查和诊断。
- 生产渲染结果不能依赖 verify 是否开启。
- 明确拒绝不合法的组合，例如首版 Titan 若要求 managedWorld，则不能静默以 `managedWorld=false` 启动残缺路径。
- Titan 所需 DescriptorIndexing、IndirectDraw、IndirectFirstInstance 等能力应在启动时校验，清除外部地形引发的 fallback。
- `N/world/titan_world_pipeline.cpp:972-976` 和 `N/world/world_renderer.cpp:1498-1500` 的硬件契约仍然有效。

---

## P1-05：原版特殊绘制和 RTT 会被高层阶段误认领

**【所属阶段与条目】第二阶段 · 4；后续条目 16**

### 触发机理与源码证据

`FeatureRenderDispatcher.prepareFrameWithContext`：

- BCI `31`：`drainPhases`
- BCI `207`：准备各类 feature
- BCI `292`：上传共享顶点

原版 feature 系统同时被世界和其他场景复用。

以下是本次直接从客户端字节码核实的代表性对象：

| 原版对象 | 字节码证据 | 必须保留的行为 |
|---|---|---|
| 史莱姆外层 | `SlimeOuterLayer.submit` BCI `67,103` | 多层半透明模型 |
| 信标光柱 | `BeaconRenderer.submitBeaconBeam` BCI `139,165,237,271` | 多层光柱及特殊混合 |
| 鱼线与鱼漂 | `FishingHookRenderer.submit` BCI `38,96,112` | 自定义几何、线条 |
| 闪电 | `LightningBoltRenderer.submit` BCI `100,117` | 特殊加色混合 |
| 末地传送门 | `TheEndPortalRenderer.submit` BCI `15` | 专用 Shader 与资源 |
| 末地折跃门 | `TheEndGatewayRenderer.submit` BCI `39,46` | 光柱与传送门效果 |
| 告示牌文字 | `AbstractSignRenderer.submitSignText` BCI `199` | 字体和特殊矩阵 |
| 盾牌 | `ShieldSpecialRenderer.submit` BCI `114,206,240` | 多纹理层 |
| 旗帜 | `BannerRenderer.submitBanner` BCI `98,135,158` | 图案叠加 |
| 附魔物品 | `ItemFeatureRenderer.prepareMainSubmit` BCI `136-197` | Inline glint |
| 地图 | `MapRenderer.submit` BCI `16,185,336` | 动态纹理与图标、文字 |
| 地图纹理更新 | `MapTextureManager$MapInstance.updateTextureIfNeeded` BCI `96` | GPU 上传 |

特别注意：旗帜、地图、皮肤等绘制不应仅凭“动态内容”被当成 RTT。

真正需要隔离的离屏绘制包括：

- `GuiItemAtlas.drawToSlot` BCI `260-293`
- `PictureInPictureRenderer.prepare` BCI `181-241`

这些路径同样可以调用 `FeatureRenderDispatcher.renderAllFeatures`。

### 正确避坑解法

认领条件应同时具备：

```text
当前有效 WorldFrame token
+ 明确执行阶段
+ 当前附件角色
+ 真实 texture identity
+ mip / layer / aspect
+ 原版 Pipeline 语义
```

仅凭 `FeatureRenderDispatcher`、实体类型、颜色附件格式、目标尺寸、当前处于 renderLevel 调用栈，均不足以认领。

离屏 Pass 保持原始 RenderPearl 执行，产生的纹理通过真实资源依赖进入后续世界或 GUI 采样。

---

## P1-06：原版粒子、实体阴影、Shape Outline 和半透明地形存在严格次序

**【所属阶段与条目】第二阶段 · 4；后续条目 17**

### 触发机理与源码证据

原版 `LevelRenderer.executeSolid:591,595`：

```text
OPAQUE terrain
→ solid features
```

`LevelRenderer.executeClassicTransparency`：

| 行号 | 原版实际顺序 |
|---|---|
| `703` | `executeTranslucent` |
| `710` | TRANSLUCENT terrain |
| `713` | `executeTranslucentAfterTerrain` |
| `716` | Clouds |
| `720` | Weather |
| `721` | WorldBorder |

其中 `PreparedFrame.executeTranslucent:150-162` 还包括：

```text
shadows
translucentModels
nameTags
text
translucentCustomGeometry
shapeOutlines
translucentGizmos
translucentBlocksAndItems
breakingOverlay
```

`SubmitNodeCollection.submitQuadParticleGroup:361-362` 会将不同粒子提交到 `solid` 和 `afterTerrain`。

所以在此版本中，没有一个天然的“最终全部粒子 Pass”或“独立天气 FrameGraph Pass”可直接统一替换。

### 正确避坑解法

保留原版阶段相对次序，并在每个阶段内按材质能力选择执行器：

```text
Solid features
→ Translucent features before terrain
→ Ordered translucent terrain
→ Translucent features after terrain
→ Clouds
→ Weather
→ WorldBorder
```

不能按 AlphaMode、是否实例化或是否是 Particle，将所有 draw 再全局排序一次。

---

## P1-07：特殊混合状态无法通过统一 sRGB 转线性包装获得正确结果

**【所属阶段与条目】第二阶段 · 3、4；后续条目 15、16**

### 触发机理与源码证据

`J/renderpearl/CanvasPolicy.java:173-200` 主要接受：

- 无 Blend。
- `TRANSLUCENT`。
- `ADDITIVE`。

并要求全颜色写掩码，裂纹另有特例。

但原版存在：

- `RenderPipelines.lambda$worldBorder$1` BCI `11`：`OVERLAY`。
- `RenderPipelines.lambda$additiveVisualEffect$1` BCI `5`：`LIGHTNING`。
- `RenderPipelines.lambda$sky$0` BCI `268,323`：`OVERLAY`。
- `J/world/Pipelines.java:515-525` 也已能识别 Premultiplied Alpha 和 Lightning 等状态。

如果删掉白名单后所有 Draw 都使用同一 HDR output wrapper：

- 预乘 Alpha 的 RGB 可能被错误解码。
- 乘法混合可能在高亮区域产生错误能量。
- Overlay 可能在 HDR 大于 1 的颜色上产生负值或过曝。
- 普通 `Reactive=1` 会使大面积绘制的 TAA 丧失历史。

### 正确避坑解法

定义有限、明确的原版 HDR 语义类别：

```text
Opaque
AlphaCutout
StraightAlpha
PremultipliedAlpha
Additive
Lightning
Overlay
Glint
Crumbling
DepthOnly / ColorMask
```

每类决定：

- Shader 输出的颜色空间。
- 是否需要解预乘、再线性化和重新预乘。
- Blend 状态。
- 颜色通道写掩码。
- 深度状态。
- Reactive 聚合方式。
- 是否适合进入 TAA。

不要将所有特殊混合简单统一为普通 Alpha Blend。

---

## P1-08：Outline、SeeThrough、AlwaysOnTop 和手部的深度并非同一个生命周期

**【所属阶段与条目】第二阶段 · 4；后续条目 15、16**

### 触发机理与源码证据

原版：

- `LevelRenderer.executeOutline:725-728` 使用独立 COLOR_ONLY 目标。
- `LevelRenderer.executeSeeThrough:561-563` 使用 COLOR_ONLY。
- `LevelRenderer.executeAlwaysOnTop:568-578` 可以使用独立 depth，随后以 DEPTH_ONLY 将其整合。
- `LevelRenderer.render:279` 加入 Outline PostChain。

而 `GameRenderer` 的后续顺序为：

```text
GameRenderer.renderLevel:678    上传世界精确投影
GameRenderer.renderLevel:686    LevelRenderer.render
GameRenderer.renderLevel:688    render3dHud

GameRenderer.render:495         blitEntityOutline
GameRenderer.render:497         applyPostEffects
GameRenderer.render:505         clearDepth
GameRenderer.render:511         GUI
```

`GameRenderer.render3dHud:697-727` 内部还存在：

- hud3DTarget 或 main depth 的选择。
- 深度清零。
- `renderItemInHand`。
- 屏幕效果。
- `renderAllFeatures`。
- 3D 调试准星。
- `integrate3DHudDepth`。

Luciora 当前：

- `J/mixin/world/GameRendererMixin.java:32-56` 分别捕获世界和手部投影。
- `J/WorldScene.java:484-487,527-553` 将 POST_WORLD 和最终 finish 分开。
- `N/tape/command_tape.cpp:610-630` 已明确避免把手部错误当成世界投影者。
- `J/renderpearl/LucioraGpuDevice.java:967-985` 的 UI 分层依赖 `WorldScene.linearFrame()`。
- `J/renderpearl/LucioraPipeline.java:264` 的 UI Blend 识别依赖 `CanvasPolicy.accepts()`。

### 正确避坑解法

建议分成两个可独立验收的版本。

**首版接管：**

- Titan 在原版后续使用主颜色之前生成合法 RGBA8 mirror。
- Outline PostChain、SeeThrough、AlwaysOnTop、手和 GUI 保持各自明确的语义及附件。
- 保护世界不透明深度，不允许 HUD 的清深度反向污染 TAA、Hi-Z、SSR 等历史。

**后续 HDR 手部：**

- 将世界 HDR 颜色延续到ViewModel 合成阶段。
- 使用独立手部投影及深度。
- 世界与手通过深度和作用域显式隔离。
- 手部不进入世界 VSM，不使用普通世界速度重投影。
- 规划一次明确的曝光与 tonemap 边界。
- Outline、原版 PostEffect、截图镜像、GUI、HDR 输出统一处理。

注意 `N/tape/output_pass.cpp:78-106,124-136` 还维护 SDR mirror、scRGB/HDR10 和 UI 的独立合成关系，不应在清理 Canvas 时一起删除。

---

## P1-09：32-bit 半透明索引必须同时改造初次上传和仅索引重排

**【所属阶段与条目】CPU 与提交优化 · 6**

### 触发机理与源码证据

原版：

- `MeshData$SortState.buildSortedIndexBuffer` BCI `18-35` 按原始 `indexType.bytes` 分配和写入。
- `ResortTransparencyTask.doTask` BCI `123,172-178,202` 会生成仅索引更新，顶点参数为 null。
- `LevelRenderer.extractSectionDrawGroups` BCI `252,287,292` 仍按原版索引类型计算偏移。

Luciora：

- `J/mixin/terrain/RenderSectionMixin.java:167-205` 通过 `vertices == null` 区分 resort。
- `J/terrain/GpuWorldScene.java:248-262`：
  - 初次上传走 `stagePacked`。
  - 重排走 `stage(null, indices)`。
- `J/terrain/TerrainStaging.java:115-137,155-172` 两者目前直接复制索引字节。
- `J/terrain/GpuWorldScene.java:382-401` 分配并更新索引页。
- `J/terrain/SectionGeometry.java:205-207` 使用：

```java
(long) draw.indexCount() * draw.indexType().bytes
```

Native：

- `N/core/visible_scene.cpp:776-780`
- `N/world/world_renderer.cpp:906-919`

通过实际字节数和 index count 推导 stride。

如果只有初次上传拓宽，玩家移动引发 resort 后，索引会重新回到 16-bit。若只修改 `indexBytes`，真实字节未拓宽，则会发生几何错乱或读取其他区段的索引。

### 正确避坑解法

建议只在 Titan 自有 resident 数据路径进行标准化：

```text
原版索引类型
    ├─ UINT16 → 无符号拓宽 → UINT32
    └─ UINT32 → 原样复制
```

必须做到：

1. 初次上传和仅索引重排共享同一个转换函数。
2. 按原始类型确认源字节数。
3. 按 `indexCount × 4` 分配目标空间。
4. 明确 native endian。
5. Java 16-bit 必须无符号拓宽，例如 `Short.toUnsignedInt`。
6. resident 描述符记录实际上传类型和实际字节数。
7. Native 使用四字节对齐与 `firstIndex = offset / 4`。
8. 原版仍能访问的 Raw 路径不得错误引用已拓宽的私人索引页。
9. 保留仅索引重排期间的 section ID 和顶点租约。

`J/terrain/SectionGeometry.java:71-88,252-257` 已包含相应租约和重排契约，应继续保留。

---

## P1-10：64 MiB 页不会自动消除透明 MDI，跨非相邻运行段合并会破坏透明顺序

**【所属阶段与条目】CPU 与提交优化 · 6**

### 触发机理与源码证据

`J/terrain/GpuWorldScene.java:126-131`：

```java
int capacity = Math.max(
    minimum,
    stream == 2 ? 64 << 20 : 16 << 20
);
```

实际情况：

- Stream 2：半透明顶点页当前已经是 64 MiB。
- Stream 3：半透明索引页当前仍是 16 MiB。

而 `N/world/world_renderer.cpp:884,906-919`：

- 透明层按原版顺序倒序遍历。
- Bindless 下仍然按照 IndexArena 和 IndexStride 切批。
- 明确禁止连接非相邻运行段。

假设原始顺序是：

```text
IndexPage A → B → A → B
```

即使全部统一成 UINT32，只要物理页面依旧交错，就仍然是四个运行段。

将其重排成：

```text
A → A → B → B
```

将改变透明绘制顺序。

此外，32-bit 索引会使原有 UINT16 的索引数据量翻倍，所以从 16 MiB 页增至 64 MiB 对这部分索引的有效容量改善只有两倍。

### 正确避坑解法

- 先标准化 UINT32。
- 再把 Stream 3 设为 64 MiB 或经过验证的可配置页大小。
- 优化相邻区段的索引页分配局部性。
- 保持原始透明顺序，仅合并相邻且绑定兼容的运行段。
- `N/world/world_renderer.cpp:1339-1346` 中重复的 `ReadBuffer` 可以按资源去重，绘制顺序保持不动。
- `:1787-1795` 对大批次补充 `MaxDrawIndirectCount` 分段，参考 `N/world/titan_world_pipeline.cpp:344-346`。

若希望进一步降低 MDI 数量，可评估按当前透明顺序生成紧凑的 GPU 索引流，但需要衡量额外复制、带宽和同步代价。

---

## P1-11：当前可见簇缓存命中发生得太晚，且缓存键包含淡入和全场景 generation

**【所属阶段与条目】CPU 与提交优化 · 7**

### 触发机理与源码证据

`N/world/world_renderer.cpp:958-1035` 已经执行：

1. 遍历所有 entry。
2. 计算 cluster capacity。
3. 分配 TerrainArgument。
4. 分配 `TitanClusterInstanceData`。
5. 遍历并物化每个簇。

直到：

`N/world/titan_world_pipeline.cpp:1193-1259`

才执行 `visibleCacheHit` 判定。

其条件包括：

- 所有相关区段完全淡入。
- 整个 scene 的 DirtyJournalCursor 相同。
- Solid/Cutout 数量相同。
- ExtendedColor 相同。
- 持久 GPU Buffer 相同。
- 页集合顺序，以及指针和容量相同。
- 有序的 section ID、layer 和 mask 相同。

也就是说，命中已经可以避免部分 GPU 上传，但仍然支付 CPU 构造成本。

`N/shader/titan_pipeline_shaders.h:22-34`：

```cpp
static_assert(sizeof(TitanClusterInstanceData) == 64);
```

以你给出的 10.7 万簇估算：

```text
107,000 × 64 B ≈ 6.53 MiB / 帧
```

再计入每条 20 字节 TerrainArgument，完整物化约为：

```text
107,000 × 84 B ≈ 8.57 MiB / 帧
```

这些是数据结构规模推算，没有证明它们全部产生了真实 CPU→GPU 传输。

### 正确避坑解法

采用两段准备：

```text
Stage A：轻量计划
  收集 section/layer/mask/order/page
  计算 cluster count
  建立稳定缓存键
  检查 Persistent Buffer

Stage B：按需物化
  Hit  → 直接 ImportPersistentOwned
  Miss → 生成簇数据并上传
```

考虑直接在 `RDGUploadSource::Generated` 中向目标上传内存生成簇，避免中间完整数组。

但要保留：

- `N/world/world_renderer.cpp:1227-1262` 中额外深度视图复用主数据的例外。
- `:568-603` 中 `UploadBindless` 之前完成页注册的限制。
- `N/world/titan_world_pipeline.cpp:1282-1327` 中 SOLID/CUTOUT 合并后的全局编号。

缓存键可逐步从整场景 cursor 收紧到真实依赖集合，但必须在正确性测试证明后执行。

---

## P1-12：淡入字段实际没有进入当前 VisBuffer 主路径

**【所属阶段与条目】CPU 与提交优化 · 7；后续条目 15**

### 触发机理与源码证据

`N/world/world_renderer.cpp:996-997` 为簇计算 Visibility。

`N/core/visible_scene.cpp:804-808` 按时间计算淡入权重。

但：

- `N/shader/titan_pipeline_shaders.cpp:303-325,329-379` 的 VisBuffer 几何路径没有使用该 Visibility。
- `:404-419` 的 VisBufferResolve 也未用它计算可见性。
- 真正使用 Visibility 的是 `:284,879,921` 的 Forward 路径。

这造成一个非常值得优先处理的矛盾：

**主 VisBuffer 路径当前未真正应用这一淡入权重，但 CPU 簇缓存仍然要求所有区段完全淡入才能命中。**

另外：

`N/shader/titan_pipeline_shaders.cpp:319,407-408`

可见性 ID 为：

```cpp
(in.ClusterIdPlusOne << 6u) | (quadInCluster & 63u)
```

仅有 26 bit 存放 `ClusterIdPlusOne`，零又是无表面哨兵。

`N/shader/titan_cull_shaders.cpp:453,559-561` 还依赖原始 Cluster ID 的单调顺序解决 P1/P2 同深度覆盖。

### 正确避坑解法

- 明确 Titan 是否继承原版区段淡入视觉语义。
- 若保留，将 `fadeStart` 作为区段级稳定数据，当前时间和 duration 作为帧级参数。
- 不再每帧更新全部簇的 Visibility。
- 在 VisBuffer 或 resolve 阶段采用有明确深度语义的实现。
- 若使用 dither/coverage 淡入，保证深度、AO、TAA 和阴影策略一致。
- 更新淡入期间的 Reactive，避免历史残留。
- 保留全局簇编号单调顺序，并新增对 26-bit 容量的明确校验。

不能简单将 `allFullyVisible` 条件删除后继续复用包含过期 Visibility 的簇数据。

---

## P1-13：64m×64m 空间索引会面临越界几何、负坐标、指针失效及屏外投影者遗漏

**【所属阶段与条目】CPU 与提交优化 · 8；CP-05**

### 触发机理与源码证据

`N/core/visible_scene.cpp:436-452` 中 `_sections` 可以 resize，更新区段时还会记录旧、新两个 AABB。

`CollectResidentAabb:618-645` 当前逐 section 遍历，真实判断：

```text
origin + min_xyz
origin + max_xyz
```

并非只判断区段原点。

`CollectResidentRects2D:647-766` 还用于高度图的脏矩形更新。

下游：

- `N/world/titan_vsm.cpp:887-906,966-980`
- `N/world/titan_heightmap.cpp:452-473`

需要的是**完整驻留场景**，包含当前主相机屏幕之外的 SOLID/CUTOUT。

危险实现包括：

- 网格存 `_sections` 元素裸指针。
- 使用 C++ 整数除法处理负世界坐标。
- 一个区段只按原点放入一个格子。
- 同一跨格区段返回多次。
- 哈希遍历改变输出顺序。
- 局部更新仅移除新 AABB 所在的格子。
- 将 visibleSections 当作全部 shadow caster。

### 正确避坑解法

推荐索引结构：

```text
GridCell(x,z)
    └─ SectionId 列表

ResidentSection
    ├─ Slot generation
    ├─ Exact AABB
    └─ Cell membership
```

要求：

1. 使用数学 floor 计算负坐标所在网格。
2. 索引覆盖全部与实际 AABB 相交的网格。
3. 只持久存 ID 和 generation，不存 vector 元素地址。
4. 更新时先移除旧 membership，再加入新 membership。
5. Query 后执行精确 XYZ 相交判断。
6. 去重，并恢复确定性 section ID 顺序。
7. 删除、替换和 epoch reset 同步更新索引。
8. 保留当前线性查询作为测试 oracle，完成随机差分验证后再移除生产线性扫描。

对于静态 VSM 和高度图，还要保留 `DirtySectionJournal` 的独立历史消费能力。

---

## P1-14：动态刚体 VSM 可以减少 Dispatch，但不能把 Mark、Alloc、Cull 全部压进一个普通 Dispatch

**【所属阶段与条目】CPU 与 GPU 优化 · 8**

### 触发机理与源码证据

现有链路：

```text
VsmMarkPages
→ VsmMarkRigid
→ VsmAlloc
→ VsmCullDynamic
→ Clamp
→ Dynamic Raster
```

证据：

- `N/world/titan_vsm.cpp:1293-1339`
- `:1764-1837`
- `:1881-1958`

`VsmMarkRigid` 在分配之前设置动态请求。

`VsmCullDynamic` 则读取 allocator 生成的 `activeDynamicPages`。

这两者之间具有全局跨 workgroup 依赖，普通 `sync_block()` 只能同步单个工作组。

另有硬上限：

- `N/world/titan_vsm.cpp:30-33`：
  - `1024` instances / sub-batch。
  - `1024 × 256` pairs 上限。
- `N/shader/titan_shadow_shaders.h:17`：
  - `256` dynamic pages。
- `N/world/titan_vsm.cpp:1764-1772` 还受 `MaxStorageBufferRange` 限制。

按 `TitanVsmUint4` 16 字节计算，仅最大 pair 缓冲就约为：

\[
1024\times256\times16=4\text{ MiB}
\]

此外，`N/world/titan_vsm.cpp:334-350` 的 VSM 刚体判定，比 `titan_rigid_gbuffer.cpp:72-90` 的颜色替换条件更宽松。

### 正确避坑解法

- 将多个刚体批次展开为统一的元数据数组。
- 合并多个 `VsmMarkRigid` 工作负载。
- 保留独立 VsmAlloc。
- 合并或分段执行 CullDynamic，保留容量保护。
- 每个 mesh/material batch 保持自己的 indirect 参数、实例起点、索引数量、cutout 和 albedo。
- 分离“可进入 GBuffer”和“可投射动态阴影”两个能力，明确判断依据。
- 所有动态输出计数都应先验证容量，再用于间接绘制。

不能追求 Dispatch 数量最少而破坏跨组顺序依赖。

---

## P1-15：直接清除 dispatcher 锁会破坏区段发布与仅索引重排的原子性

**【所属阶段与条目】CPU 与提交优化 · 9**

### 触发机理与源码证据

原版：

- `LevelRenderer.extractSectionDrawGroups` BCI `23,586,598` 位于 dispatcher 锁保护下。
- `LevelRenderer.render:308-313` 外层已经执行：

```text
dispatcher.lock()
→ uploadTerrainBuffersToGpu()
→ dispatcher.unlock()
```

Luciora：

- `J/mixin/terrain/DispatcherMixin.java:20-29` 调用 `GpuWorldScene.drain`。
- `J/terrain/GpuWorldScene.java:408-426` 又执行 dispatcher.lock。

因此，仅删除 `drain()` 内部的锁，外层锁仍然存在，真实锁竞争可能没有明显改善。

而其他锁还保护：

- `J/mixin/terrain/CompileTaskMixin.java:38-57`：过期编译任务。
- `J/mixin/terrain/RenderSectionMixin.java:101-124`：slot/compile generation。
- `:208-252`：mesh 原子替换、reset、inflight 和可见性失效。
- `J/terrain/GpuWorldScene.java:273-311`：上传发布。
- `:352-405`：页分配、索引替换、回调与更新队列。
- `J/terrain/TerrainStaging.java:231-247`：关闭时等待所有 outstanding slice。

可能的故障：

```text
Worker 获得旧 slot
→ RenderSection.reset
→ 相同 RenderSection 对象被复用
→ 旧 Worker 发布
→ 新区段收到旧几何
```

还有 F3+T 时：

```text
主线程持有 dispatcher 锁并等待 staging.close()
→ Worker 等待 dispatcher 锁以结束 publication
→ 双方互相等待
```

### 正确避坑解法

采用所有权拆分：

| 线程 | 职责 |
|---|---|
| Worker | 拥有原始源数据，完成打包，产生不可变 Upload |
| Render Thread | 拥有 GPU 页、驻留表、回调与可见集发布 |
| Dispatcher 同步区 | 只处理 mesh 生命周期、ticket 验证和必要原版交互 |

先将大块复制、几何分析和准备移出临界区，再考虑减少锁。

遵循：

- 入队前校验。
- 消费时二次校验。
- 使用 slotGeneration、compileGeneration、sectionNode、epoch。
- staging 等待必须在 dispatcher 临界区之外。
- 保留 `T/client/terrain/SectionTicketTest.java:45-95` 的有效契约。

---

## P1-16：可见性缓存的尺寸相等不代表集合相同

**【所属阶段与条目】CPU 与提交优化 · 9**

### 触发机理与源码证据

`J/terrain/GpuWorldScene.java:445-448`：

```java
if (sourceSize == visible.size()
    && singleTranslucent == ordered) {
    return;
}
```

这一快速路径的正确性依赖外部失效调用，包括：

- `J/mixin/terrain/ManagedLayersMixin.java:26-32`。
- `J/mixin/terrain/RenderSectionMixin.java:221-224,246-249`。
- `J/terrain/GpuWorldScene.java:490-519,530-557`。

清退旧 Mixin 或修改 mesh 发布时，如果丢失其中一个有效失效点：

```text
可见集合 A：区段 1、2、3
可见集合 B：区段 2、3、4
size 均等于 3
```

旧的 section 1 可能继续被提交，新的 section 4 不出现。

### 正确避坑解法

- 建立明确的 visible set revision。
- 原版可见集合重建、mesh 置换、resident 发布、release、epoch reset、ordered 改变均推进对应版本。
- 快速路径基于版本和必要参数一致。
- 保留独立验证路径检查实际传出的 ID 流。

`GpuWorldScene.java:549-554` 特别重要：不可见但仍占用空间的页调用 `SceneResources.residentBuffer`，这是 360° VSM 的资源存活机制，不能随可见性缓存简化而删除。

---

## P1-17：D3D12 Root SRV 已有实现，但直接切 Placement 会造成未绑定或地址重复偏移

**【所属阶段与条目】CPU 与提交优化 · 10**

### 触发机理与源码证据

RadRay 当前已经支持 Root Descriptor。

- `R/gpu/src/types.cpp:201-203`

支持：

```text
CBuffer
StructuredBuffer
RWStructuredBuffer
RawBuffer
RWRawBuffer
```

- `R/gpu_impl/src/d3d12/d3d12_impl.cpp:2155-2157`

保存：

```cpp
RootBindings[...] = buffer.GpuAddr + buffer.Range.Offset;
```

- `:3577-3595`

真正绑定时：

```cpp
for (const auto& offset : dynamicOffsets) {
    const auto address =
        set->RootBindings[source->RootIndex] + offset.Offset;
    ...
    SetGraphicsRootShaderResourceView(...);
}
```

- `R/gpu_impl/src/rhi_validation.cpp:975-995`

要求每个动态 binding 有且仅有一个 offset，包括零偏移。

而 Luciora：

- `N/program/luisa_program.cpp:332-349` 对 Group0 当前统一配置为 `Table`。
- `N/pipeline/luisa_pass.cpp:173-205` 已经计算完整 `globalSlice.Offset`。
- `:458-476` 在 `BindPreparedLuisa` 中没有传提供这些动态 offset。
- `N/world/world_renderer.cpp:1790-1792` 只比较 ParameterSet 指针判断是否重复绑定。

若只将 Table 枚举改成 Root：

- 可能没有任何 Root SRV 被绑定。
- 可能基址和 dynamic offset 重复加两次。
- 不同切片共享同一 ParameterSet 时，后一个 draw 被错误跳过重新绑定。

### 正确避坑解法

第一批只针对 Luisa `_Global` 等高频切片：

```text
稳定 GPU Buffer
+ 固定合法 Range
+ 每次绑定传递动态 offset
```

必须统一：

- Buffer 基址、Range.Offset 和动态 offset 的数学定义。
- 动态绑定表。
- 对齐限制。
- Structured stride。
- `BindPreparedLuisa` 接口。
- 按批次手写的绑定路径。
- 状态缓存包含动态 offset。

同时注意：

`N/compiler/luisa_dsl_compile.cpp:290-291,339-369,508-584`

DXIL compute、DXIL raster 和 SPIR-V 对 `_Global`、raw/structured、trailer 的表示不同。

`N/pipeline/luisa_pass.cpp:436-455` 的 bias、logical size、验证信息仍需保留。

D3D12 Root SRV 缺少 descriptor table 中完整的范围表达能力，不能借此删除逻辑边界验证。

**这一项优先改 Luciora 侧，RadRay 已有底层基础能力。必要时再修改 RadRay 并更新锁文件。**

---

## P1-18：DisplayResolve 当前固定绑定 19 个资源，拆分后仍需显式维护最终消费者

**【所属阶段与条目】GPU 优化 · 11**

### 触发机理与源码证据

`N/world/titan_post_process.cpp:306-333` 的 DisplayResolve 绑定：

```text
HDR Color
Bloom
VisBuffer
TileMask
GBuffer A/B/C
Velocity
SkyView LUT
Transmittance LUT
Aerial Volume
Main Depth
Direct Shadow
Height Clipmap
CORTAO
Exposure State
Histogram
VSM Page Table
VSM Dirty Bitset
```

共 19 个资源，另有参数等绑定。

`N/shader/titan_post_shaders.cpp:397-439` 的 Shader signature 也真实包含全部这些输入，并在进入后续显示逻辑之前读取 depth。

正常生产显示逻辑主要位于 `:446-461`：

```text
HDR + Bloom + Exposure → ViewTransform
```

只在 Shader 内做 `if(debug == none)` 不会自动让 Luciora RDG 删除这些资源依赖。

另一个容易遗漏的尾部：

`N/world/titan_world_pipeline.cpp:1878-1889`

会执行：

- PostProcess。
- `NotifyTextureMutated`。
- `MarkOutput(mirror)`。
- `MarkOutput(mainDepth)`。
- 清除旧 display 引用。
- Replay 剩余原版命令。

### 正确避坑解法

真正拆成不同 program 和不同绑定签名：

```text
Titan.DisplayResolve
    HDR
    Bloom
    Exposure

Titan.DebugResolve
    根据 AOV 绑定相应输入
```

至少完成：

- 独立 Shader ID。
- 独立 C++ signature。
- 独立 RDG resource declaration。
- 独立缓存键。
- 最终 mirror 的写版本和输出标记。
- 正确处理 debug view 切换与历史失效。

这样才有可能使 GBuffer、VisBuffer、Shadow、AO 等资源提前结束生命周期。

---

## P1-19：RadRay 当前的资源池和 `AllowsAliasing` 不能直接实现通用纹理 Heap Aliasing

**【所属阶段与条目】GPU 优化 · 11**

### 触发机理与源码证据

RadRay：

- `R/runtime/src/rdg.cpp:1628-1648`

当前 transient texture 分配主要查找：

```cpp
!entry.Used && SameDescriptor(entry.Desc, desc)
```

采用已有物理纹理复用。

- `:2052-2066` 为 persistent resource 建立所有权与最终状态。
- `:2965,3116` 的 `AllowsAliasing` 涉及 tiled pass 附件约束。
- `:3618-3620` 等位置维护资源状态。

D3D12：

- `R/gpu_impl/src/d3d12/d3d12_impl.cpp:2905-2971`

现有同步实现包含状态转换和 UAV 相关处理，不能直接等价为一套通用、跨逻辑资源的 Heap Aliasing 生命周期机制。

直接令两个无重叠 RDG 生命周期的 texture 指向同一块底层显存，可能遗漏：

- Aliasing barrier。
- 第一次使用时的正确初始化。
- 物理资源状态。
- 导入资源和历史资源保存。
- 跨队列先后关系。
- 在途 FrameSlot 生命周期。
- Persistent descriptor/view 的资源身份。

### 正确避坑解法

建议在 RadRay 分三级实施：

1. **先让 DisplayResolve 拆分真正缩短逻辑寿命。**
2. **实现描述符完全相同的帧内物理资源复用。**
3. **再实现不同逻辑资源共享物理 heap 的 placed resource aliasing。**

首版排除：

- Imported/Persistent。
- History 双缓冲。
- VSM persistent atlas。
- 正在读回或输出的资源。
- 外部原版目标。
- 当前存在跨队列未解析依赖的资源。

D3D12 和 Vulkan 分别按对应 API 的内存、同步、初始化要求实现。最终验收使用实际显存峰值和 barrier 成本，不能仅以 RDG 逻辑 Texture 数量减少作为成功标准。

---

## P1-20：VsmMarkPages Shared 双位图容易漏掉 Halo、次级 Cascade 或覆盖动态位

**【所属阶段与条目】GPU 优化 · 12**

### 触发机理与源码证据

`N/shader/titan_shadow_shaders.h:10-17,50-53`：

```text
Max Cascades        = 4
Grid                = 16×16
Virtual Pages       = 1024
Dynamic Pages       = 256

PrimaryStatic       = 1
Dynamic             = 2
HaloStatic          = 4
```

实际标记逻辑：

- `N/shader/titan_shadow_shaders.cpp:401-432`
  - 主页面。
  - X 邻页。
  - Y 邻页。
  - 对角邻页。
- `:465-509`
  - 判断首个覆盖 Cascade。
  - 在过渡带标记下一级 Cascade。
- `:560`
  - 动态刚体对同一请求资源执行 `fetch_or(2u)`。
- `:633-699` 及后续逻辑：
  - Primary 请求优先分配。
  - 动态位另行处理。
  - Halo 使用独立优先级。

如果双位图最终被压成“此页是否需要”的单一布尔状态，会丢失页面分配优先级。

如果最后使用 `write`，还有可能覆盖其他工作组或动态标记写入的位。

### 正确避坑解法

8×8 工作组可以使用：

```text
Shared<uint32_t> PrimaryBits[32]
Shared<uint32_t> HaloBits[32]
```

合计 256 字节 Shared。

推荐顺序：

```text
64 个线程协作清空 64 个 uint
→ sync_block
→ 有效像素计算原始页面、Halo、次级 Cascade
→ Shared atomic OR
→ sync_block
→ 协作遍历非零位图
→ 全局 PageRequestFlags.atomic(page).fetch_or(flags)
```

Dynamic 仍由对应阶段维护，任何写入都必须保留原有位。

同时执行 P0-14 所述的整组补齐，否则部分窗口尺寸下便可能留下未初始化位图。

---

## P1-21：PCSS 搜索包含有序候选预算，单纯删除局部数组将改变阴影形态

**【所属阶段与条目】GPU 优化 · 13**

### 触发机理与源码证据

`N/shader/titan_shadow_shaders.cpp:1863-1877`：

```text
sectorBestScore[12]
sectorPullRadius[12]
sectorPullOffset[12]    float2
sectorAltScore[12]
sectorAltRadius[12]
sectorAltOffset[12]     float2
sectorPrimaryHit[12]
```

按逻辑类型估算：

\[
12\times(4+4+8+4+4+8+4)=432\text{ bytes/thread}
\]

这说明存在很高的寄存器压力及局部内存风险，但是否实际 spill、spill 多少，必须通过最终 Shader 编译结果和 GPU profiler 确定。

当前算法：

- `:1881-1917` 记录最佳和不同半径的备选候选。
- `:1920-1948` 有 33 个基础探测点。
- `:1950-1989` 先执行主候选，再根据已确认 blocker 包络执行备选。
- 主次候选共同受 12 次 pullback 预算限制。

如果改成每个 sector 立即完成主、次候选，预算及 blocker 包络顺序会改变。

其他风险：

- `:2886-2904` 已经有 tile、天空、无光照 early-out。
- `:2930-2939` 背光植被通过翻转几何法线修正自阴影。
- `:2346-2393` 接触阴影按视空间米制距离执行 20 步，并重建场景位置。

### 正确避坑解法

建议按以下顺序实验：

1. `sectorPrimaryHit` 改为位掩码。
2. 压缩候选表示，尽量重建可恢复的方向或 offset。
3. 缩短临时变量活跃范围。
4. 将 PCSS、Contact、Horizon 等编译成必要的专用变体。
5. 评估按 sector 重计算与保存状态的成本差异。
6. 保留 33 个基础 tap 和 12 次总预算的参考结果。
7. 按目标 GPU 统计寄存器数、spill、occupancy、纹理访问和 GPU 时间。

接触阴影可以利用：

\[
clip(t)=P\cdot start+t(P\cdot direction)
\]

减少重复投影矩阵乘法，但不能直接在线性 NDC 空间插值深度，必须保留透视除法、视空间距离和表面重建。

### LuisaCompute 限制

锁定版：

- `LC/src/backends/common/dxil/dxil_codegen/normalize.cpp:381-394,493-496`
- `LC/src/backends/common/spirv/spirv_codegen/optimizer.cpp:149-157,281-287`

DXIL 对资源、Shared、聚合类型和部分特殊寄存器存在强制内联约束；SPIR-V 的优化策略也不同。

把大函数简单包装为 Luisa Callable，不能保证最终生成真正的独立函数，更不能保证消除 spill。

绕行方式是调整 Luciora 的算法数据布局、编译变体和生命周期，无需修改 LuisaCompute。

---

## P1-22：Hi-Z 多级合并会破坏奇数尺寸下的保守遮挡

**【所属阶段与条目】GPU 优化 · 14**

### 触发机理与源码证据

`N/shader/titan_cull_shaders.cpp:501-540`：

- 使用 Reverse-Z 的 `min`。
- 源宽为奇数时，每个输出额外取第三列。
- 源高为奇数时，每个输出额外取第三行。
- 宽高均为奇数时包含额外角像素。

例如源宽度为 5、目标宽度为 2：

```text
输出 0 需要输入 [0,1,2]
输出 1 需要输入 [2,3,4]
```

只做两个互不重叠的 2×2 reduction 会遗漏边缘样本。

同时：

- `N/world/titan_world_pipeline.cpp:1368-1401` 具有 P1 → Early Hi-Z → P2 的严格依赖。
- `N/world/titan_cull.cpp:738-824` 分别构建临时 Early Hi-Z 和持久 Final Hi-Z。

不能将两个时刻的深度金字塔当成同一个可随意合并的资源。

### 正确避坑解法

- 单个 Dispatch 内只合并工作组能够独立完成的若干级。
- 正确处理工作组边界 halo 和奇数源尺寸。
- 每级输出使用明确的 mip UAV 视图。
- 剩余跨组依赖通过后续 RDG Pass 完成。
- 真实尺寸通过参数输入，协作线程补齐整组。
- 先保留原始逐级算法作为像素级参考。

不建议预先承诺对任意窗口、任意 mip 数，都固定压成两个 Dispatch。

---

## P1-23：Bloom 的多级滤波无法直接复用 Hi-Z 的归约优化

**【所属阶段与条目】GPU 优化 · 14**

### 触发机理与源码证据

`N/world/titan_post_process.cpp:160-220` 当前：

- 下采样逐级生成目标。
- 上采样同时读取低一级结果和对应中间级。
- 执行完整 Dual Filter 链。

`N/shader/titan_post_shaders.cpp:310-393`：

- 使用 13-tap 下采样滤波。
- 使用线性采样。
- 首层使用 Karis 类权重。
- 上采样具有独立的单位增益要求。

与 Hi-Z 的 min reduction 相比，Bloom 有更大的滤波足迹、非线性首层、多个中间结果以及双向依赖。

粗暴将其改成 Shared 2×2 平均会造成：

- 单像素发光物体闪烁。
- 远处火把亮度跳变。
- 光晕能量改变。
- 边缘分块。
- 画面曝光和 Bloom 联动变化。

### 正确避坑解法

- 独立评估 BloomDown 与 BloomUp。
- 第一版保留具有 Karis 权重的首层。
- 尝试合并中间两个或少数几个下采样层。
- 在工作组内提供足够滤波 halo。
- 保留需要参与上采样融合的中间层。
- 通过常量图、冲激图、小型高亮物体及移动测试验证能量和稳定性。

---

## P1-24：TAA 的真实历史帧定义目前在 Java 与 Native 之间不完全一致

**【所属阶段与条目】时域与画质阶段 · 15；CP-05**

### 触发机理与源码证据

当前已经有运动矢量和 jitter 基础设施：

- `J/renderpearl/LucioraGpuDevice.java:870-875,934-963` 可请求像素 jitter，转换为：

\[
j_{ndc}=(2x/W,-2y/H)
\]

- 本次生产调用搜索未发现足以证明已有完整 TAA jitter 序列启用的调用。
- `J/renderpearl/CanvasPolicy.java:99-106,465-475` 同步修改实际投影及 Scene 投影。
- `N/shader/titan_pipeline_shaders.cpp:204-215` 使用无抖动投影计算：

\[
v=UV_{current}-UV_{previous}
\]

- `N/world/titan_ao.cpp:427-433`
- `N/shader/titan_ao_shaders.cpp:642-664`

现有 AO 重投影公式是：

\[
UV_{prev}=UV_{cur}-v+
0.5(jitter_{prev}-jitter_{cur})
\]

但 Java：

- `J/WorldScene.java:635-654`

在提取环境时已经更新：

```text
PREV_PROJECTION
PREV_VIEW_ROTATION
prevCamX/Y/Z
hasPrevTemporal
```

`J/world/PoseHistory.java:110-153` 也在 `record/end` 消耗和交换上一帧姿态。

Native：

- `N/world/titan_world_pipeline.cpp:573-660`
- `N/session/modular_frame_pipeline.cpp:178-214`

则在 Queue Submit 成功后才提交历史。

一旦出现跳过世界、失败提交、资源重载、配置断点，Java 侧的上一帧可能与 GPU 历史纹理对应的上一帧不同。

### 正确避坑解法

统一定义：

```text
Previous = 最后一次有效提交、允许连续重投影的世界帧
```

建议引入：

- `worldFrameId`
- `historyGeneration`
- `previousValidFrameId`
- `sceneEpoch`
- `historyResetReason`

方案可以采用有界在途历史快照及提交结果反馈，避免为取得提交确认而每帧等待 GPU。

还必须保证：

1. 精确使用 `GameRenderer` 上传的投影，包含 bobbing、nausea 等变换。
2. Jitter 只作用于世界栅格化所需投影。
3. 运动矢量使用无抖动矩阵。
4. 不在速度和重投影公式中重复加入 jitter。
5. D3D12 Y 翻转与 Vulkan 规则保持一致。
6. 维度、分辨率、大幅 FOV、传送、资源重载、wireframe、非连续提交时清理相关历史。
7. 无合法 previous pose 的对象使用 Reactive 或拒绝历史。
8. UI、手及不参与世界时域的绘制不进入世界 TAA。

`WorldScene.java:508-524` 已有首帧 FOV 为零、投影不有限的保护，必须保留。

---

## P1-25：时域阴影会将移动投影者、页失效和低频遮蔽错误混入历史

**【所属阶段与条目】时域与画质阶段 · 15**

### 触发机理与源码证据

`N/shader/titan_shadow_shaders.cpp:2923-2924` 当前阴影使用固定像素 IGN。

`:2957-2969` 最终遮蔽为：

\[
Shadow=\min(VSM,Contact,Horizon)
\]

并将 combined visibility 和 contact visibility 写入输出。

若直接对最终遮蔽值叠加时域平均：

- 移动玩家向静止地面投下的影子没有可靠的接收面速度信息。
- 投影者已经离开，接收面重投影仍会命中旧阴影。
- VSM 页面刚重新分配时，历史中的有效性不同。
- Contact 的屏幕空间丢失与真实光照变化会混淆。
- 日月切换造成大面积错误暗影残留。

`N/world/titan_vsm.cpp:772-796` 目前已有完整失效来源，包括 journal overflow、维度、光源、cascade、重新锚定等。

### 正确避坑解法

- 为阴影历史保留独立有效性与置信度。
- 结合深度、法线、速度和表面类型。
- 对动态页、脏页、重新分配页降低或拒绝历史。
- Contact 与远景 Horizon 使用适合各自信号的时域策略。
- 日月切换、Cascade 大幅变化、传送时重置。
- 引入逐帧随机采样后再评估有效的采样数削减。
- 时域结果与 VSM 的 pending/commit 机制一同提交。

---

## P1-26：去掉 `+0.06` 无法单独解决洞穴漏光，曝光补偿还有反向调节风险

**【所属阶段与条目】光照与画质阶段 · 16**

### 触发机理与源码证据

`N/shader/titan_lighting_shaders.cpp:395-409`：

```cpp
ambientIrr = ... * (skyVis * 0.85f + 0.06f);
```

但在 `:445-459` 还有：

```cpp
ambientSpec = ... * (skyVis * 0.9f + 0.1f);
blockRad = ...;
emissiveCol = ...;
result = lit * ap.w + ap.xyz();
```

即便消掉漫反射天空环境底值，镜面环境、天空反射、大气散射、BlockLight、发光与自动曝光仍会共同改变洞穴亮度。

不同维度还有特殊处理：

- `J/WorldScene.java:583-633`
- `N/world/titan_atmosphere.cpp:154-194`
- `N/world/titan_vsm.cpp:62-89`
- `N/shader/titan_atmosphere_shaders.cpp:346-387,420-453`

下界和末地没有相同的日月阴影逻辑；dimension flags 为零时，当前大气还有回退主世界的行为。

曝光：

`N/shader/titan_post_shaders.cpp:285-304`

\[
EV_{target}=
-\overline{\log_2 L}+\log_2(0.18)+EV_{manual}
\]

最终使用：

\[
Exposure=2^{EV}
\]

因此当前正 EV 会提高亮度。

`N/world/titan_post_process.cpp:143-146` 已经存在不同的适应速度：

```text
SpeedUp   = 3.0
SpeedDown = 1.1
```

### 正确避坑解法

建议照以下顺序调校：

1. 修正 LumHistogram 协作线程问题。
2. 固定手动曝光进行辐射亮度审查。
3. 检查完全无天光、无火光洞穴。
4. 检查天空漫反射和镜面反射泄漏。
5. 检查 BlockLight 和发光。
6. 检查介质吸收及大气视距。
7. 最后启用自动曝光，校准 EV 上下限、速度、中心权重和暗部排除策略。

下界、末地必须独立调校。不能通过统一降低主世界环境光常数获得所有维度的正确效果。

---

## P1-27：当前 HDR 透明地形仅具备 HDR 输出，并没有完成物理水体材质路径

**【所属阶段与条目】旗舰视觉阶段 · 17**

### 触发机理与源码证据

`N/shader/titan_pipeline_shaders.cpp:241,259-285,870-910`：

- 当前透明顶点 Shader 可以读取冷流。
- 仍使用原版亮度、cardinal shade、Lightmap。
- Pixel Shader 使用 `ShadeTerrainPixel`。
- 主要资源仍是 Atlas、Sky、Clouds、CloudsDepth、WaterMask。
- HDR 输出 Reactive 当前直接使用 Alpha。

`N/world/world_renderer.cpp:1486-1497`：

```text
SrcAlpha / OneMinusSrcAlpha
深度比较 GreaterEqual
深度写入开启
```

这条路径缺少独立的物理水体材质识别、背景 HDR 颜色及水下真实厚度。

此外：

`N/world/titan_world_pipeline.cpp:1773-1787`

现有 opaque depth snapshot 主要依赖 Final Hi-Z 或某些深度调试视图，不保证所有水体路径都拥有所需快照。

RadRay：

`R/gpu_impl/src/rhi_validation.cpp:971-973`

明确拒绝：

```text
shader texture overlaps a render attachment
with conflicting write access
```

所以不能把当前正在写的 `hdrColor` 或深度目标简单绑定回同一个 raster pass 采样。

### 正确避坑解法

建立：

```text
Opaque HDR Color Snapshot
Opaque Depth Snapshot
Water Material / Surface Parameters
WaterMask
Atmosphere / Sky / Shadow
```

建议：

```text
完整不透明几何与光照
→ HDR ForwardOpaque
→ Crumbling
→ Opaque Color/Depth Snapshot
→ 原有透明次序中的水体、玻璃及其他表面
```

水体必须通过真实 primitive material ID、translucency family 识别：

- `J/material/MaterialDefaults.java:22-42`
- `J/mixin/terrain/SectionCompilerMixin.java:37-59`
- `J/terrain/TerrainMaterials.java:79-110`

含水实体保持自身固体材质，流体 tessellation 在独立作用域取得水材质。

物理计算需区分：

- 几何距离与非线性深度。
- 水面至水底的有效厚度。
- 垂直水面与水平水面。
- 屏幕外折射回退。
- 前景几何穿透拒绝。
- 水下相机、水面穿越、WaterMask。
- 玻璃与水的相对顺序。

简单的 opaque snapshot 能够支持第一版折射，但无法完整恢复多层透明表面相互折射，需要明确其适用范围。

---

## P1-28：材质表默认 reflectance 与 PBR 贴图 F0 的物理语义不一致

**【所属阶段与条目】旗舰视觉阶段 · 18**

### 触发机理与源码证据

`J/material/MaterialDefaults.java:42-70` 对石头、木材、玻璃、植物等大量使用：

```java
reflectance = 0.04F
```

`J/material/PbrMap.java:43-61` 已将不同 PBR 格式转码为统一 GPU 表示，其中 `_s` 的 B 存储线性 reflectance。

而：

`N/shader/titan_pipeline_shaders.cpp:589-598`

材质表路径：

```cpp
dielectricF0 =
    clamp(0.16f * reflectance * reflectance, 0.02f, 0.25f);
```

贴图路径：

```cpp
dielectricF0 = clamp(sSample.z, 0.02f, 0.25f);
```

刚体路径 `:748-760` 同样使用二次转换。

按 `0.04` 计算：

\[
0.16\times0.04^2=0.000256
\]

最终被夹到 `0.02`。

而 `_s` 直接提供约 0.04 时则得到约 0.04。

同时：

- `:592,620,752,770` 使用 `max(subsurface, porosity)` 复用一个 GBuffer 通道。
- `:584` 已经合并 voxelAO 与 Normal Map AO。
- `N/shader/titan_lighting_shaders.cpp:411-416` 还会继续结合 CORTAO。

### 正确避坑解法

优先统一物理参数定义。我的建议是将材质表的该字段明确规定为线性介电 F0，避免重复转换；如坚持使用 perceptual reflectance 参数，则要同步修改全部默认材质、配置、规则和测试。

同时：

- 确保 LabPBR、OldPBR 转码后不再二次解码。
- 明确金属、介电的编码语义。
- 单独审查 LabPBR 孔隙率与 SSS 的保留方案。
- 如果需要二者同时工作，不能继续用单一 `max()` 表达完整信息。
- 避免 voxel AO、贴图 AO、CORTAO 和多次遮蔽重复过暗。
- `N/core/terrain_packer.cpp:157-176,203-206` 的 `cold.x[24..31]` 仍被 `titan_pipeline_shaders.cpp:259-265` 的 Forward 路径读取，即使其注释提到 0B，也不能在 0B 清退时直接删除。

---

## P1-29：风吹植被只改 VisBuffer VS 会导致几何、着色、阴影和历史互相撕裂

**【所属阶段与条目】旗舰视觉阶段 · 18；关联条目 7、8、15**

### 触发机理与源码证据

已有材质数据：

- `B/NativeSceneSink.java:96-109`：
  - WindMode：+12
  - WindStrength：+44
  - ReactiveWeight：+48
- `J/material/MaterialDefaults.java:41-46` 已具备叶片和交叉植被的风吹分类。

但几何位置出现在多个独立阶段：

| 路径 | 证据 |
|---|---|
| VisBuffer VS | `N/shader/titan_pipeline_shaders.cpp:303-379` |
| VisBufferResolve 几何重建 | 同文件 `:421-447` |
| Velocity | 同文件 `:625-638` |
| 主相机 P1/P2 剔除 | `N/shader/titan_cull_shaders.cpp:174-190,304-319` |
| VSM 光空间包围盒 | `N/shader/titan_shadow_shaders.cpp:844` |
| VSM 静态顶点 | 同文件 `:929,999` |
| 静态缓存失效 | `N/world/titan_vsm.cpp:772-796,932-953` |

如果只在 VS 加正弦位移：

- Rasterized triangle 已被移动。
- Resolve 仍按静止三角形重建重心坐标。
- PBR UV 导数和法线失真。
- 静态位置得到错误 velocity。
- TAA 拖影。
- 阴影悬浮。
- 风吹超出原始包围盒后突然消失。

另一个数据通路问题：

`N/shader/titan_pipeline_shaders.cpp:307-309` 的 Solid VisBuffer VS 当前仅进行 HotGeometryStream 访问。直接读取完整材质表将改变该高频路径的带宽和缓存行为。

时间也需要处理：

`N/world/titan_world_pipeline.cpp:1742`

```cpp
TimeSeconds = float(env.day_time % 24000) * 0.05f;
```

如果直接将该值作为连续风动画时钟，会在日周期或时间命令改变时跳变。

### 正确避坑解法

定义统一变形函数：

```text
DeformPosition(geometry, wind parameters, world position, animation time)
```

供：

- VisBuffer。
- Resolve 重建。
- 前一帧变形位置。
- 必要的 Forward。
- 阴影投射。

共同使用。

建议：

- 为风吹参数设计轻量预编码，避免破坏所有普通簇的热路径。
- 按最大位移扩张 CPU、GPU 和 VSM 包围盒。
- 使用连续、可暂停且具有上一帧值的独立动画时间。
- 首版可以明确选择静态植被阴影近似，避免每帧大面积失效静态 VSM；若要求同步动态阴影，应建立专门的动态投影策略。
- 风吹不应迫使所有区段每帧重新上传。

---

# 四、P2 顺序与性能陷阱

## P2-01：Shader 预热不会自动覆盖 PSO 预热

**【所属阶段与条目】性能优化 · 5**

### 触发机理与源码证据

`N/program/luisa_program.cpp:701-752` 的 `AcquireProgram` 负责：

- 查找程序缓存。
- 读取磁盘 artifact。
- 必要时编译。
- 创建 LuisaProgramObject。

真正的 Graphics / Compute PSO 仍在：

- `:458-501` 的 `Graphics(key)`。
- `:504-516` 的 `Compute()`。

首次请求时延迟创建。

例如刚体 GBuffer：

`N/world/titan_rigid_gbuffer.cpp:163-171,244-268`

四种 Shader 变体还会继续乘上：

- Cull。
- FrontFace。
- Vertex Layout。
- 五个颜色目标。
- 深度格式和深度状态。

VisBuffer：

`N/world/titan_world_pipeline.cpp:382-418`

分别具有：

- R32_UINT。
- CW。
- Back Cull。
- Wireframe 状态。
- 特殊 Cluster Vertex Input。

VSM：

`N/world/titan_vsm.cpp:1390,1686-1700,1919-1934`

另有深度和 Cutout 采样变体。

RadRay 已经具备：

- `R/gpu_impl/src/d3d12/d3d12_impl.cpp:2230-2237`
- `:2434-2456,2485-2499`

包括 adapter/driver 相关管线缓存及 Load/Create 行为。

### 正确避坑解法

真正的预热覆盖应为：

```text
Shader Artifact
→ Shader Module
→ Pipeline Layout
→ Graphics/Compute PSO
→ 驱动 Pipeline Library
```

将各生产路径所用的 PSO key 构造提取成共享函数，让预热和真实 draw 调用相同工厂，禁止维护第二份手写 PSO 状态。

优先预热：

- 标准 VisBuffer SOLID/CUTOUT。
- 主要刚体 GBuffer 变体。
- VSM Mark、Alloc、Cull、Static、Dynamic、Resolve。
- CORTAO。
- Lighting。
- Histogram、Exposure、Bloom、DisplayResolve。
- 原版固定 HDR Forward 常用变体。

调试 AOV、非常用预设可按配置增量预热。

当前 `_graphics`、`_compute` 和 `_programs` 的懒创建路径没有显示出足够的并发保护，不能直接为所有 PSO 启动多个线程。

另外，`N/session/renderer.cpp:183-198` 的纯预热空批次存在 `WaitIdle()`，要避免把原本的首次卡顿转移成连续的启动同步等待。

---

## P2-02：现有遥测不能精确证明真实 MDI 和真实上传带宽

**【所属阶段与条目】性能优化 · 5、6、7、10**

### 触发机理与源码证据

`N/world/world_renderer.cpp:1085-1104`：

```cpp
metrics.translucent_calls += _batches.size();

metrics.terrain_upload_bytes +=
    _args.size_bytes()
    + _headers.size_bytes()
    + _titanClusters.size_bytes();
```

问题是：

- `_titanClusters` 已物化，并不意味着该帧实际上传。
- 缓存命中时可能直接 import persistent buffer。
- `_batches.size()` 是计划批次数，未必等于最终所有后端真实 API 调用次数。
- 某些路径会拆分为多个间接绘制。

真实 GPU 发射位置包括：

- `N/world/world_renderer.cpp:1795`
- `N/world/titan_world_pipeline.cpp:344-375`
- `N/pipeline/immediate_draw.cpp:456-477`
- `N/world/titan_vsm.cpp:1378,1629,1911`

`H/benchmark/BenchmarkTelemetry.java:236-266` 再从固定偏移读取这些统计。

`N/session/renderer.cpp:274-280` 当前 `WaitNs`、`PrepareNs`、`RdgNs` 等也仍然是较粗的阶段聚合值。

### 正确避坑解法

建议先扩展下列遥测：

| 维度 | 必须区分 |
|---|---|
| Shader | 内存命中、磁盘命中、编译、加载耗时 |
| PSO | 图形/计算、内存命中、驱动加载、真实创建、耗时 |
| Terrain | 候选区段、可见层、候选簇、物化簇 |
| Upload | 计划字节、CPU 打包字节、RDG 实际上传字节、实际消费字节 |
| MDI | 逻辑记录数、批次数、实际 API 调用数、IndirectCount 调用数 |
| 缓存 | Hit、Miss 以及原因 |
| D3D12 | ParameterSet 获取、命中、重写、Root 更新、Table 更新 |
| Wait | Pacing、FrameSlot、Queue Backpressure、GPU Fence、Present |

`native/include/luciora/gpu.h:369-399`、`J/rhi/NativeRenderer.java:192-193` 的遥测 header 和容量是固定布局：

```text
Header = 360 bytes
GPU pass = 48 bytes
Pass capacity = 96
```

扩展时必须同步更新 Java、Native、Manifest、Benchmark 和测试。

**在新遥测完成之前，不能把约 245 MiB/s 全部归因于真实 GPU 上传，也不能将约 1,000 次逻辑批次直接当成确切 D3D12 提交次数。**

---

## P2-03：GC 优化需要先区分生产路径、验证路径和遥测路径

**【所属阶段与条目】性能优化 · 9**

### 触发机理与源码证据

潜在分配点：

- `J/terrain/GpuWorldScene.java:120-145`：TreeMap 空闲范围。
- `:269`：每次发布 Upload。
- `:399`：RenderSectionBufferSlice。
- `:582-609`：观察器使用的数组和映射。
- `J/mixin/backend/RenderPassMixin.java:66-70`：push constant 复制。
- `J/renderpearl/CommandTape.java:902-916`：中途提交快照数组。

但 `GpuWorldScene.java:559-561` 表明部分大型统计分配只在 observer 存在时执行。

现有：

- `J/world/PoseHistory.java:21-89`
- `J/world/Transforms.java:11-51`
- `J/world/DrawCapture.java:30-38`

已经存在较多复用机制。

### 正确避坑解法

分别采样：

1. 生产无验证、无 telemetry。
2. 生产开启 telemetry。
3. `verify=true`。
4. Harness 全量观察。
5. 高频区段流入和原地静止。

优先处理真实热点：

- 区段上传对象生命周期。
- 空闲范围碎片。
- 高频 descriptor/临时数组。
- per-draw uniform 拷贝。
- 反复分配的集合和状态对象。

不建议先把全部对象改成池化或 ThreadLocal。跨线程复用和在途 Frame 生命周期反而容易引入延迟释放与数据污染。

---

## P2-04：RadRay 已经有 ParameterSet 缓存，忽略其键结构会导致优化收益落空

**【所属阶段与条目】性能优化 · 10**

### 触发机理与源码证据

`R/runtime/src/transient_parameter_pool.cpp:78-126` 缓存键包含：

```text
Layout
BindingId
ArrayElement
Resource
Range.Offset
Range.Size
StructureByteStride / Format
Resource Identity
```

并存在当前帧缓存和上一周期复用。

`N/pipeline/luisa_pass.cpp:189-205` 每次 `_Global` 切片都会带入独立的 Offset。

如果只是改用 Root Descriptor，但仍然用每条 draw 的实际切片地址获取 ParameterSet，缓存命中率可能依旧很低。

### 正确避坑解法

先区分：

- 静态布局与纹理绑定。
- 每帧/每批 Buffer。
- 每条 Draw 的变化量。

将高频变化量移入合法的动态 offset 或 push constant，并尽量使 ParameterSet 的资源和范围稳定。

同时完成 P1-17 中提到的动态绑定和状态缓存改造。

---

## P2-05：CP-01 截帧保护会影响性能结论，不能在提交优化中被清理

**【所属阶段与条目】性能优化 · 5、9、10；CP-01**

### 触发机理与源码证据

- `N/platform/capture_probe.cpp:82-97,138-149`
  - 检测 Nsight、RenderDoc、PIX 及环境开关。
- `N/session/modular_frame_pipeline.cpp:153-159`
  - 支持运行时转变后关闭 GPU Upload Heap。
- `R/gpu_impl/src/d3d12/d3d12_impl.cpp:1292-1300,2927`
  - 读取或处理实际 D3D12 heap 属性。

如果在截帧过程中优化并仅观察截帧环境性能，可能测到 HostUpload/HostOnly 路径，而发布版启用了 GPU_UPLOAD。

### 正确避坑解法

- 保留现有 CP-01 保护。
- 保留对真实资源 Heap 属性的判断。
- 将捕获工具状态、GPU_UPLOAD 是否生效写入测量结果。
- 正常性能采集与工具截帧分别执行。
- 不要为了统一数据路径，在捕获环境中强制启用已知有问题的 GPU_UPLOAD。

---

## P2-06：四档预设不能只在 Java UI 新增一个 Ultra

**【所属阶段与条目】旗舰视觉阶段 · 18**

### 触发机理与源码证据

`J/config/TitanConfig.java:38-39,71-73,137-158`：

```java
AO_QUALITIES = List.of("low", "medium", "high");
```

Native：

- `N/world/titan_world_pipeline.cpp:735-746` 只解析这三个值。
- `:1627-1633` 对应 8、12、16 samples。
- `N/shader/titan_ao_shaders.cpp:789-795` 同样按三个专用 Shader 进行选择。

新增第四个档位如果只改 UI，可能发生：

- Native 严格配置解析失败。
- 配置回落默认值。
- 界面显示更高档位，但实际仍使用 16 samples。
- Shader 未预热，切换档位首次严重卡顿。
- AO 历史沿用不同采样配置。

### 正确避坑解法

四档整体画质预设应作为一套配置组合，管理：

- VSM cascade 数和阴影距离。
- PCSS 预算。
- Contact/Horizon。
- CORTAO 采样与分辨率。
- TAA。
- 云质量。
- 水体折射/反射。
- Bloom。
- 风吹和材质细节。

现有 AO 三种 Shader 可以先映射到四档整体预设。如果确实需要第四种 AO kernel，再同时增加 Java、Native 配置、Shader ID、预热及历史失效规则。

---

# 五、推荐的最终世界渲染架构

## 5.1 高层明确接管，统一底层录制

我建议的最终结构如下：

```text
Minecraft 26.4.1
│
├─ GameRenderer
│    ├─ World projection
│    ├─ LevelRenderer
│    ├─ ViewModel / 3D HUD
│    ├─ Entity Outline Composite / PostEffects
│    └─ GUI
│
├─ 原版 FrameGraph 实际执行阶段
│    ├─ Frame context
│    ├─ Terrain
│    ├─ Solid Features
│    ├─ Classic Transparency
│    ├─ Clouds / Weather / Border
│    └─ Outline / Debug
│
└─ Luciora WorldFrame Recorder
     ├─ Scene snapshot
     ├─ Explicit stage records
     ├─ Managed terrain descriptors
     ├─ Mesh / Instance payloads
     ├─ HDR Forward draw records
     └─ Ordered resource operations
               │
               ▼
       统一 CommandTape / FFM
               │
               ▼
       Native WorldFrame Compiler
               │
               ▼
       TitanWorldPipeline
               │
               ▼
             RadRay RDG
               │
               ▼
       D3D12 / Vulkan
```

关键原则：

- 高层决定“这条绘制属于什么阶段”。
- 底层录制器决定“这条绘制实际使用了哪些几何、状态和资源”。
- Titan 决定“该阶段使用哪条物理渲染路径”。

不再使用外部来源、整帧 veto、上一帧猜测、帧末追溯 patch 来决定当前世界的渲染器。

---

## 5.2 Stage、Domain、Semantic 必须是三个独立维度

当前容易把这三个概念混在一起：

- `J/world/DrawPolicy.java:5-44`
- `J/world/DrawCapture.java:197-246`
- `N/world/world_renderer.h:15-34`
- `N/world/titan_world_pipeline.cpp:96-99`

建议显式分开：

| 维度 | 回答的问题 | 示例 |
|---|---|---|
| Stage | 什么时候执行 | Solid、BeforeTerrain、AfterTerrain、Weather |
| Domain | 属于哪个空间或对象域 | WorldLit、WorldVfx、WorldUI、ViewModel、GUI |
| Semantic | 如何解释该绘制 | Terrain、Rigid、Particle、Crumbling、Forward |

例如：

```text
粒子：
    Stage = Solid
    Domain = WorldVfx
    Semantic = Particle

另一组粒子：
    Stage = AfterTerrain
    Domain = WorldVfx
    Semantic = Particle
```

两者 Semantic 相同，执行阶段不同。

原版粒子实际存在这种情况，因此不能再用：

```cpp
node.Semantic == SemanticKind::Particle
```

直接推断透明阶段分界。

---

## 5.3 新 Tape 协议的一个重要限制

当前：

- `J/renderpearl/CommandTape.java:1049-1068` 不允许在 `rasterOpen` 时插入 Phase。
- `N/tape/command_tape.cpp:313-318` 对 Raster 内允许的 opcode 有明确白名单。
- `:580-594` 的 Domain 会参与 Raster 片段拆分。
- `:756` 对结束状态有严格闭合校验。

原版 Classic Transparency 与 Solid 可能共处同一个主 RenderPass。

因此，不能把所有新阶段直接实现成现有 `Phase` opcode。

推荐：

```text
Frame 级别：
    PreWorld
    World
    PostWorld

Raster / Draw 级别：
    Explicit WorldStage
    Domain
    Semantic
    Resource bindings
    Viewport / Scissor
```

可以通过版本化扩展现有 `WorldDraw` 记录，或定义允许 Raster 内使用的专用 Stage 标记实现。

无论选哪种方式，都应维护：

- 原始 Pass ID。
- 命令位置。
- 阶段顺序。
- 资源读写版本。
- 局部 viewport。
- 查询顺序。
- 目标附件描述。

要保留 RenderPearl Frontend 自身的 API 合法性，包括 subpass 检查、生命周期及命令编码器所有权。

---

## 5.4 建议的纯原版特殊绘制路由表

| 绘制类型 | 新架构建议路由 | 关键约束 |
|---|---|---|
| SOLID 地形 | Titan VisBuffer | SoA、稳定 Cluster ID |
| CUTOUT 地形 | Titan VisBuffer Cutout | Alpha cutoff、mip、RGSS |
| 普通可替换实体 | Titan Rigid GBuffer | 完整 Mesh、Pose、材质与深度契约 |
| 不满足刚体条件的实体 | HDR ForwardOpaque | 保留原始顶点与 Shader |
| 多层装甲、附魔 | 对应 HDR Forward 变体 | 原始偏移、特殊混合、Reactive |
| 旗帜、盾牌 | HDR Forward | 图案顺序、纹理版本 |
| 眼睛、发光实体 | HDR ForwardEmissive | 专用混合与发光响应 |
| 告示牌、文字、名称标签 | HDR Forward 或明确世界 UI | 字体、深度与 SeeThrough |
| 鱼线、拴绳、Line | HDR ForwardLines | 原始 topology |
| 信标光柱、闪电 | HDR ForwardEffects | 特殊混合 |
| 末地传送门、折跃门 | 专用原版 Shader 的 HDR 变体 | 真实纹理、矩阵及动画 |
| 实体地面阴影 | 原版阶段中的 Forward | 避免和 VSM 重复加暗 |
| 普通破坏裂纹 | Titan CrumblingOverlay | 深度只读及物理乘法 |
| 特殊模型裂纹 | 同一专用语义、独立资源记录 | 双提交来源 |
| 不透明粒子 | Solid 对应阶段 | 不能统一后移 |
| 透明粒子 | 原版 before/after terrain 阶段 | 保留顺序 |
| 水和玻璃 | Ordered HDR Transparency | 索引顺序、WaterMask、快照 |
| 云 | 独立 Clouds 阶段 | Improved Fog 消费关系 |
| 雨雪 | Weather 阶段 | 原版深度和透明次序 |
| 世界边界 | Border 专用混合 | Overlay |
| 实体 Outline | 独立目标和原版 PostChain | 后续 blit |
| 方块选中轮廓 | ShapeOutlines 所在阶段 | 不等同 Entity Outline |
| SeeThrough | 颜色专用阶段 | 不能强加世界深度 |
| AlwaysOnTop | 独立深度与整合阶段 | 保留原版清深度 |
| Wireframe | 明确调试管线 | 重置不兼容时域历史 |
| 手部、持有物品 | ViewModel | 独立投影与深度 |
| UI Item Atlas | 原始 RTT | 禁止世界认领 |
| Picture-in-Picture | 原始 RTT | 禁止世界认领 |
| GUI | 原始 UI 分层与输出 | 保留 UI 合成和 HDR 显示契约 |

这张表应该成为第一、第二阶段的主要功能验收范围。

---

# 六、CP-01～CP-05 的具体删留裁决

## CP-01：完整保留

保留：

- 截帧工具检测。
- GPU_UPLOAD 动态禁用与环境保护。
- 实际 Heap 类型检查。
- 正确的上传内存状态。
- 运行时切换保护。

证据：

- `N/platform/capture_probe.cpp:82-97,138-149`
- `N/session/modular_frame_pipeline.cpp:153-159`
- `R/gpu_impl/src/d3d12/d3d12_impl.cpp:1292-1300,2927`

该项与第三方 Mod 兼容无关。

## CP-02：删除兼容政策，保留其中的真实正确性约束

按本次路线，清退：

- 第三方地形来源。
- 外部接管冲突。
- ASM 匹配证明。
- 动态撤销。
- 内部等级之间的逐帧转换。
- 对抗性夹具。

独立保留：

- 原版顶点布局契约。
- 指定版本的 Mixin 目标正确性。
- SectionTicket。
- 原版区段遮挡传播修复。
- 资源存活与上传顺序。
- 明确的原版 Pipeline 角色。

重点文件：

- `J/mixin/TerrainPlugin.java:41-109`
- `J/terrain/SectionOcclusionFix.java:10-30`
- `J/mixin/terrain/SectionBufferBuilderMixin.java:18-33`
- `J/mixin/terrain/RenderSectionMixin.java:101-124,208-252`

## CP-03：保留异步生命周期，删除来源审计

| 内容 | 裁决 |
|---|---|
| ShaderOrigins 的第三方来源证明 | 删除 |
| Pipeline 身份和来源冲突 veto | 删除 |
| Pending Terrain Veto | 删除 |
| 原版工厂的具体语义 | 保留 |
| ShaderSource generation | 保留 |
| 有界 Worker 队列 | 保留 |
| 异步任务取消和代际隔离 | 保留 |
| Reload attempt | 保留或等价重构 |
| 重载失败处理 | 保留 |
| Pipeline close 与 Native handle 退休 | 保留 |
| Canvas 逐帧变体裁决 | 删除 |
| HDR Shader 变体预热 | 迁移到正式路径 |

需要迁移的测试集中在：

`T/client/renderpearl/MidWorldSubmitTest.java`

- `:432` 有界异步预热。
- `:560` 退休源任务。
- `:716` 饱和后重载。
- `:780` 缺少实例变体的失败处理。
- `:844` 关闭、失败及队列饱和。
- `:919` apply 前失败。
- `:1040` 乱序加载。
- `:1107` 整体 reload 失败。
- `:1276` bind/fail 交错。
- `:1533` 活跃资源代际。
- `:1702` Worker 异常。

建议迁移成独立的 ShaderReloadLifecycle、PipelinePrewarm 和 PipelineRetirement 测试组，去掉依赖旧 veto 和 LDR fallback 的测试结论。

## CP-04：保留物理裂纹和顺序正确性，删除旧回退结果

核心证据：

`native/tests/world_depth_test.cpp`

| 位置 | 内容 | 裁决 |
|---|---|---|
| `:18369,18999` | 裂纹语义判定 | 保留，更新新阶段协议 |
| `:19075` | HDR、Reactive MAX、只读深度、discard 物理读回 | 完整保留 |
| `:19551` | 不透明几何与裂纹顺序 | 保留实际像素要求 |
| `:19573` | 前景透明遮挡裂纹 | 保留实际像素要求 |
| `:19591-19638` | ForwardOrdered0A fallback | 删除旧路径断言，保留合法顺序问题 |
| `:19848-20050` | UBO、纹理覆盖 | 保留版本与像素正确性 |
| `:20091` | 跨 Pass viewport 恢复 | 保留 |
| `:20158-20203` | Timestamp 顺序 | 保留 |
| `:20231` | Rollback 后不发布错误统计 | 保留 |

同时删除以恶意外部 Shader、伪装 Pipeline、来源冲突等为目的的合成对抗夹具。

不要删除受控的 GPU 数值和资源生命周期测试。它们验证的是真实渲染契约。

## CP-05：完整保留并作为新架构的基础

### 必须保留的机制

`N/core/visible_scene.cpp:413-464,483-576`：

- 旧、新 AABB。
- 完整 generation。
- 环形 journal。
- eviction 后的完整 generation 边界。
- `sceneId + epoch + epochSerial + dirtyGeneration`。
- 空 delta 后仍能追溯未消费修改。

`N/world/titan_world_pipeline.cpp:573-660`：

- Temporal screen caches。
- Static world caches。
- Visible cluster cache。
- Commit 与 Rollback。
- GPU Buffer 重新分配后的失效保护。

`N/session/modular_frame_pipeline.cpp:165-214`：

- 地形索引 pending。
- 提交失败 rollback。
- 成功后提交历史与诊断。

### 需要改变的只是触发来源

旧代码 `N/world/titan_world_pipeline.cpp:839-862` 使用临时 0B 帧触发缓存冻结。

0B 删除后，等价场景依然存在：

- 无世界帧。
- Scene-only submission。
- 跳过世界绘制。
- Wireframe。
- 资源重载。
- 配置变化。
- 提交失败。
- 窗口或渲染目标发生变化。

保留测试：

- `native/tests/world_depth_test.cpp:17764` 多代更新和尾部空 delta。
- `:17785` journal 超过 16,384 条记录。
- `:17822` ABA epoch。
- `:17840` 两阶段提交和失败。
- `:17964` Scene-only 提交。
- `:18021` Wireframe 恢复。
- `:18084` VSM 动态位清理。

将原来的临时 0B 测试条件改造为合法的非连续世界帧或有意跳过的消费者。

---

# 七、第一、第二阶段安全施工顺序

这是我建议正式动工时采用的顺序。每一步都应具有独立的退出条件。

## 第一步：冻结基线和依赖，建立新的验收指标

**涉及条目：1～5**

先完成：

1. 确保正式开发环境使用锁定的 LuisaCompute。
2. 固定当前 RadRay 提交。
3. 记录原版、LDR、Titan 的资源布局与执行阶段。
4. 保存现有原版合法场景的视觉基准和性能数据。
5. 修正上传、间接调用、PSO 创建等遥测口径。
6. 建立真实原版绘制分类清单。
7. 独立修复 P0-14 的 Histogram 与 TileClassify 整组调度问题。

**退出条件：**

- 可以分别解释 CPU 打包、真实上传、实际绘制调用和 GPU 时间。
- 后续每个提交都能与相同基线比较。
- 不再依赖 0A/0B、L3 veto 的日志作为唯一正确性判据。

---

## 第二步：清退 Sodium 和外部地形

**涉及条目：1**

建议处理顺序：

```text
Harness 和启动描述符
→ Sodium Benchmark / Probe
→ Sodium GUI 与 Backend Mixin
→ 外部地形 Provider
→ WorldScene 的 external 分支
→ Java/C++ ExternalTerrain 语义退役
→ Gradle Sodium 依赖及版本
→ Fabric metadata
```

同时修正自动化工具：

- `tools/benchmark.py:21,103`
- `tools/scene_gate.py:37-46,94-112,150-163,231-249`
- `tools/rhi_audit.py:77-91,163-171,191,261`
- `tools/tests/test_benchmark.py:53-74`
- `tools/tests/test_tooling_guards.py:70-81`
- `H/benchmark/Benchmark.java:207-211,314-346`
- `H/benchmark/BenchmarkTelemetry.java:17-50`
- `H/TerrainRegressionProbe.java:751,775`
- `H/ProbeStats.java:92-98,183-196`

`tools/native.py:530` 中禁止打包非目标依赖内容的检查可以概括成发布产物隔离检查，避免继续维护特定第三方运行模式。

**退出条件：**

- 不再存在可启动的 Sodium 模式。
- 不再有外部地形提供方。
- 生产和 Harness 均能脱离 Sodium 编译。
- 发布包及测试运行环境没有第三方专用依赖。
- 原版地形语义保持原状。

---

## 第三步：删除 AtlasMaterialLut，冻结原版材质输入契约

**涉及条目：1、18**

执行：

1. 删除 `AtlasMaterialLut` 本体及专属测试。
2. 删除构建、bake、上传、关闭和 UI。
3. 去掉提取 profile 中的对应请求位。
4. Scene ABI 和 GPU Tape 既有 LUT 槽暂时清零。
5. 保留精确材质表、流体作用域、PBR companion 和动画。
6. 确认纯原版环境的 `SectionBufferBuilder` 实际写入路径。
7. 处理旧配置中的 `materialLut` 字段迁移。

关联测试：

- `T/client/material/AtlasMaterialLutTest.java:7-31` 可删除。
- `T/client/config/LucioraConfigTest.java:39,109-117` 迁移。
- `T/client/config/TitanConfigTest.java:101` 更新 UI 键检查。

**退出条件：**

原版无 PBR、LabPBR、OldPBR 三种资源环境均具有正确的材质 ID、贴图绑定、AO 和流体标记。

---

## 第四步：分离原版工厂语义和资源生命周期，再清退 TerrainGate/ASM

**涉及条目：2、3，CP-03**

执行：

1. 将 `Pipelines` 中的原版工厂识别独立出来。
2. 将 ShaderSource 生命周期与来源证明分开。
3. 将 `GpuWorldScene.epoch` 改为启动 profile 和设备能力驱动。
4. 保留主线程提前确定 ExtendedTerrainColors 的流程。
5. 去掉 `LevelMaterialsMixin.java:14-25` 的逐帧 revoke。
6. 保留 setLevel、成功 reload、disconnect 的 epoch 操作。
7. 分离 SectionOcclusionGraph 修复。
8. 删除 TerrainPlugin 中的 ASM 结构审查和 TerrainContract。
9. 删除 TerrainGate、来源 veto 和外部地形相关状态。
10. 修改生产诊断信息，报告显式 pipeline、layout、epoch 和阶段统计。

**退出条件：**

- 原版地形固定所有权。
- 不再存在动态 L1/L2/L3 升降级逻辑。
- 原版几何布局仍有必要的硬契约校验。
- F3+T 成功、失败、取消、交错均不会泄漏新旧资源。

---

## 第五步：建立新世界帧和阶段协议，迁移地形锚点

**涉及条目：3、4**

这是建议的第一处架构性大提交。

实施：

1. 建立 WorldFrame、FrameId、Epoch、Stage。
2. 在实际执行方法插入阶段作用域。
3. 定义版本化的 Native Stage/Draw 协议。
4. 将 Atlas、Lightmap、WaterMask、Fog 和 sampler 显式传递。
5. 实现无原版 draw 锚点的 ManagedTerrain 构建。
6. 保留区段提取与 `POST_WORLD` 上传的时序。
7. 更新 Native 命令编译、附件协议、资源引用及闭合检查。
8. 将当前清退保留的 ABI 槽统一进行版本升级或正式保留。

迁移期间允许在开发验证分支对新旧结果进行对照，但最终生产路径只有一个，同时不存在运行期自动切换。

**退出条件：**

- 连续多帧无需任何伪地形 Draw 也能正确绘制。
- 主视图为空时屏外阴影依然合法。
- 只有透明层的世界不触发缺少锚点错误。
- 不再根据 `previousLayers`、`previousIndirect` 推测当前帧是否接管。

---

## 第六步：贯通固定 HDR Forward 和特殊原版绘制

**涉及条目：3、4，CP-04**

建议按以下难度递增：

```text
普通无混合 ForwardOpaque
→ Alpha Cutout
→ Straight Alpha
→ 原版粒子
→ Premultiplied Alpha
→ Lightning / Additive
→ Glint / Overlay
→ 自定义几何与线条
→ 专用传送门 Shader
→ 物理 Crumbling
→ Outline / SeeThrough / AlwaysOnTop
→ RTT 隔离
→ HUD / GUI
```

此时完成：

- 新的固定 HDR Shader 和 PSO 注册。
- 新的投影重定向。
- Reactive 和速度所有权。
- 世界资源引用。
- 原始副作用顺序。
- 材质变体识别。
- 原版离屏目标隔离。

**退出条件：**

- 全部必要原版 Draw 被某一个合法执行器消费。
- 不存在未分类后被忽略的世界绘制。
- 不存在无授权全局重排。
- Rigid 无法替换时仍能通过固定 Forward 正常绘制。
- 真实 RTT 不参与 Titan 世界接管。
- 裂纹、玻璃、前景和深度关系通过物理读回。

---

## 第七步：完成透明模式、提交协议和历史状态切换

**涉及条目：3、4、15**

执行：

1. 确认并落实 Titan 首版透明策略。
2. 清理 TILED_OIT 引起的旧逐帧降级。
3. 将 `CommandTape` 的世界事务与 RenderPass 生命周期分离。
4. 将配置重载、预热注册、显式提交纳入明确边界。
5. 保留真实读回、fence、timestamp、回调。
6. 建立 Java 与 Native 的历史有效性协议。
7. 保留 CP-05 的 Pending、Commit、Rollback。
8. 从旧 `linearFrame` 迁移 UI 路由依据。

**退出条件：**

- 正常原版世界帧只发布一次历史状态。
- Scene-only、无世界、调试、失败提交均有定义明确的处理。
- 任何真实读回都不会导致主线程与提交线程互相等待。
- 不依赖 0B 帧恢复任何历史状态。

---

## 第八步：彻底删除旧 0A/0B 和合成对抗体系

**涉及条目：2、3**

到这一步才适合彻底移除：

```text
CanvasVetoReason
CanvasPolicy 的逐帧审查和 patch list
World canvas 0A/0B 状态统计
ForwardOrdered0A
Prelit0A
Resolve0AOwnership
kTitanTilePrelit0A
PreHdr0A 哨兵纹理
旧透明分界推断
资源冲突触发逐帧回退
第三方 Shader 来源审查
旧 ExternalTerrain
合成冲突 Harness
```

重点 Native 文件：

- `N/world/titan_world_pipeline.cpp:464-471,839-970,1029-1067,1114-1190,1515-1553`
- `N/shader/titan_pipeline_shaders.h:15-20,146,173`
- `N/shader/titan_pipeline_shaders.cpp:799-810,837-838`
- `N/shader/titan_lighting_shaders.cpp:244-268`
- `N/tape/command_tape.cpp:660-680,993-1044`

其中跨 Pass 顺序、资源版本与投影职责应已经迁移，不能简单删除有实际原版消费者的函数。

Harness：

- `H/ConflictProbe.java:41,127,294,328,394`
- `H/mixin/TerrainPlugin.java:46-81`
- `H/HarnessClient.java:25`
- `H/SceneProbe.java:85`
- `H/mixin/DrawAuditMixin.java:45`
- `H/mixin/MidWorldSubmitMixin.java:15`

可以清退合成冲突注入。

`T/architecture/LayeringTest.java:26-36` 的生产、Bridge、RenderPearl、RHI、Harness 分层断言仍然保留。

**退出条件：**

- Titan 图中不存在任何 0A/0B 分支。
- 不存在帧末以兼容性为目的的全 Tape 回写。
- 不存在外部来源检测与主动兼容。
- 全部原版世界绘制通过正式阶段路由执行。
- LDR 和验证管线依旧通过其各自契约执行。

---

## 第九步：启动 CPU 与提交优化，严格分项度量

**涉及条目：5～10**

推荐内部顺序：

```text
① 新遥测与真实 PSO 预热
② 32-bit 半透明索引
③ 半透明索引页 64 MiB
④ RDG ReadBuffer 去重与间接调用分段
⑤ 可见簇轻量计划、延迟物化
⑥ 淡入独立数据
⑦ 64m×64m resident 空间索引
⑧ 动态 VSM 批次合并
⑨ 缩小 dispatcher 临界区
⑩ 根据生产分配剖析优化 GC
⑪ D3D12 _Global 动态 Root SRV
⑫ RadRay 进一步提交开销优化
```

**不要把 UINT32、页扩大、缓存改造、锁重构、动态 VSM、Root SRV 合并成一个无法归因的大提交。**

每一项应独立取得正确性和性能结果，再继续下一项。

---

# 八、必须建立的最小回归矩阵

清退全部第三方对抗测试后，原版真实契约需要成为新的验收核心。

## 8.1 管线与后端矩阵

| 组合 | 必须验证 |
|---|---|
| Mojang backend | 原版参考与场景提取 |
| D3D12 + passthrough | LDR 原始执行 |
| D3D12 + vanilla | LDR ordered 地形 |
| D3D12 + Titan | 旗舰主路径 |
| Vulkan + vanilla | 原版语义和非 D3D12 路径 |
| Vulkan + Titan | 跨后端 Shader、绑定与 barrier 正确性 |
| Titan + verify=false | 真实发布行为 |
| Titan + verify=true | 相同世界绘制结果与额外契约检查 |
| D3D12 + 截帧工具 | CP-01 保护及真实资源状态 |
| SDR / scRGB / HDR10 | 输出、UI、镜像与截图 |

## 8.2 原版场景矩阵

| 场景 | 关键验收项 |
|---|---|
| 新世界首帧 | FOV、有限投影、空驻留、首次 Shader |
| 原地静止 | 缓存命中、零不必要区段重建、稳定历史 |
| 高速移动 | Upload、可见版本、P1/P2 Hi-Z |
| 反复传送 | 代际、资源释放、历史失效 |
| 地形重建 | SectionTicket、旧 mesh 拒绝 |
| 旋转透明场景 | 仅索引重排、区段 ID 稳定 |
| 海洋、河流、玻璃建筑 | 水体、透明次序、折射、WaterMask |
| 含水台阶、栅栏 | 固体和流体材质独立 |
| 水下、岩浆、细雪 | 天空遮挡、体积介质、手部 |
| 失明、黑暗、Boss fog | 原版遮天与曝光 |
| 下界 | 无主世界日照及阴影残留 |
| 末地 | 特殊天空、传送门、折跃门 |
| 昼夜交替、雷雨 | 日月切换、VSM、闪电、曝光历史 |
| 密集实体 | 模型实例、非刚体 Forward、动态阴影 |
| 旗帜、盾牌、地图、附魔 | 特殊 Shader、纹理版本和叠加 |
| 信标、鱼线、告示牌、名称标签 | 特殊几何及文字 |
| 普通方块和模型破坏 | 两条裂纹路径、偏移、前景遮挡 |
| 发光实体 Outline | 独立目标、PostChain 与后续合成 |
| Debug、Wireframe、区块边界 | 深度、历史失效、特殊 Pass |
| 第一人称持物、地图、盾牌 | 手部投影和 HUD 深度 |
| 背包、物品图集、画中画 | RTT 隔离 |
| 资源包 F3+T | Shader、Atlas、Material、模型、区段代际 |
| LabPBR / OldPBR 切换 | 转码、贴图动画、材质版本 |
| 窗口缩放 | 资源重建、投影、历史、边缘线程 |

## 8.3 GPU 数值测试必须增加的尺寸

专门覆盖 LuisaCompute 的自动 bounds guard、Shared 和多级归约：

```text
1×1
7×7
8×8
9×9
15×15
16×16
17×17
63×65
1279×719
1366×768
1920×1080
1921×1081
2560×1440
3840×2160
```

必须覆盖：

- Histogram 总权重与 CPU 参考。
- TileClassify 每个 Tile 的完整位掩码。
- VSM 页面请求集合与原算法一致。
- Hi-Z 各级 mip 对比。
- Bloom 常量图能量。
- CORTAO 边缘。
- AO/TAA 历史尺寸切换。

VSM 的物理页分配可能因原子调度顺序不同而不同，验收应比较请求覆盖、有效映射、优先级和最终遮挡结果，不能要求所有物理页编号绝对相同。

## 8.4 性能测量规则

未来真实 benchmark 按工程契约：

- 原地使用同一存档。
- 相同路线。
- 相同区段距离。
- 相同配置预设。
- 每场预热前固定天气与昼夜。
- 区分冷缓存、热缓存。
- 区分生产、验证、Profiler 和截帧环境。

至少报告：

```text
CPU Frame P50 / P95 / P99
GPU Frame P50 / P95 / P99
首次进入世界最大停顿
Shader 编译耗时
PSO 创建耗时
真实上传字节
真实 MDI 调用
可见簇物化数和命中率
Render Thread 锁等待
Worker 锁等待
GC 分配率及暂停
RDG Compile / Prepare / Execute
显存峰值
Descriptor / ParameterSet 命中率
```

后续 PCSS、Shared、Root SRV、Aliasing 的性能收益，都应在这些指标中独立验证。

---

# 九、最终架构决策

## 可以直接拍板的清退内容

- Sodium 的全部专用集成和运行模式。
- 外部地形 Provider。
- 外部所有权探测。
- ASM 兼容性契约分析。
- Shader 第三方来源审计。
- 动态 terrain veto。
- 逐帧兼容降级。
- 合成恶意冲突夹具。
- AtlasMaterialLut。
- 旧 0A/0B 的状态选择、统计和回退机制。

## 必须迁移后才能删除的内容

- CanvasPolicy 的实际 Shader 和 PSO 变体职责。
- Projection jitter 重定向。
- ManagedLayers 保留的地形绑定来源。
- DrawCapture 对最终绘制的资源和实例信息。
- ModelCapture deferred bake 的恢复机制。
- Prelit0A 所承接的纯原版剩余几何。
- 旧裂纹排序处理中的资源与查询正确性。
- UI 与 HDR mirror 的关联。
- 中途提交的真实生命周期保护。

## 必须长久保留的内容

- CP-01 截帧保护。
- SectionTicket 与幂等释放。
- SectionOcclusionGraph 原版修复。
- 驻留资源 ID 与容量契约。
- 仅索引重排保留几何身份。
- CP-03 的异步资源代际管理。
- CP-04 的物理裂纹。
- CP-05 的 DirtySectionJournal。
- 两阶段 `CommitFrameState / RollbackFrameState`。
- 独立原版 GBuffer、Forward、RTT、HUD、GUI 执行语义。
- D3D12/Vulkan 底层物理正确性检查。

---

**最终建议：批准完整五阶段路线，调整第一、第二阶段的依赖关系，把“固定原版世界阶段协议”和“固定 HDR Forward 覆盖”提前到彻底删除 0A/0B 之前。**

整条路线最有价值的架构变化，是让 Titan 对纯原版世界的所有权从启动开始就明确，让每类绘制具有确定的执行阶段和物理语义，让每个 GPU 资源具有确定的生命周期。

完成这一基础后，簇缓存、透明 MDI、空间索引、动态阴影、Root SRV、RDG Aliasing、TAA、物理水体和风吹植被才可以在同一套稳定架构上继续优化，无需重新引入此前已经决定清退的兼容体系。

**本次只读架构推演到此完成。所有性能收益仍需在实际施工后的同档、同存档、同路线 GPU 测量中确认。**
