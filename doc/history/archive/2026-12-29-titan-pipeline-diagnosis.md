# Luciora `luciora:titan` 管线全维度诊断报告

基于您本机 `F:\mc\.minecraft\versions\26.4.1-Fabric`（RTX 4080 + i7-13700K，2560×1440，RD=32，`sodium-fabric-0.9.4` + `luciora-0.2.0`）的运行日志、配置与截图，结合 **RenderDoc 1.47**（`Sodium + Titan D3D12` 与 `纯原版 L3 + Titan D3D12` 双场景帧捕获及逐事件 GPU 计数器）、**NVIDIA Nsight Graphics 2026.4.1**（帧捕获、50 轮无垂直同步重放与逐帧 API 流统计）以及仓库基准遥测（`Tideworn` / `Metcalf City`）与全链路源码走查，现将所有定位到的问题按 **5 个维度、22 项具体缺陷** 汇总如下。

> [!IMPORTANT]
> 您在 `.minecraft` 中测试的 **`Sodium + Luciora Titan` 组合目前处于“地形管线被 100% 静默旁路，但后半段 HDR 大气/自动曝光/全屏延迟图仍在空跑并反向破坏画面”的断裂状态**；而即便卸掉 Sodium 跑**纯原版 L3 `luciora:titan`**，管线自身在画面（无 TAA/无阴影降噪、水体/云层 LDR 割裂、洞穴漏光过曝）、GPU 耗时（`ShadowResolve` 巨石内核与 `VsmMarkPages` 全局原子风暴）以及 1% Low 帧（首次遇实体 1.73 秒同步编译卡死、动态阴影 RDG Pass 爆炸、每帧静态簇失效重传）上也存在系统性瓶颈。

---

## 现场与捕获画面对比证据

> **现场与截帧采样快照说明（未随 Git 入库原始大体积 PNG）**：
> 1. **实机现场（`Sodium 0.9.4 + Luciora Titan`，2560×1440，RD=32）**：全地形落入 `Prelit0A` 无任何 VSM 阴影与 CORTAO，远山被原版雾 + Hillaire 3D 空气透视双重洗白，晴天白云变灰黑阴云，牛/猪/鸡等刚体按 `SunIntensity = 10.0` 着色过曝成荧光体；F3 静止仅 `297 FPS`（`p98=150, p99.5=117`），Java 分配率 `247 MiB/s`。
> 2. **RenderDoc 1.47 捕获（`Sodium + Titan D3D12`，Tideworn 峡谷）**：无地形阴影与 AO，叠加强制自动曝光 `+6 EV` 与 HDR 大气内散射后暗部峡谷整体惨白过曝，单帧空跑 37 个全屏延迟 Compute Dispatch。
> 3. **Nsight Graphics 2026.4.1 捕获（纯原版 L3 + `Titan D3D12`，同一 Tideworn 峡谷）**：VSM 阴影与 CORTAO 正常生效，但暴露出 1-bit 藤蔓无 TAA 剧烈锯齿、CORTAO 体素凹角黑斑、无 LabPBR 包时石壁均一粗糙度粉笔感、水体退回原版 LDR 无反射及洞口晴天白云变灰云。

---

## 一、致命架构断层：`Sodium + Titan` 组合静默失效（您直接测到的现场）

### 1. L3 地形被否决后回退机制完全漏检，UI 毫无提示地允许开启“残废版 Titan”
- **根因**：安装 Sodium 后，[TerrainPlugin.java](../../../src/client/java/dev/luciora/client/mixin/TerrainPlugin.java#L59-L64) 调用 `TerrainGate.external("external terrain owner")`，禁用 L3 [GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java#L156-L185)（退回 `ExternalRhiProvider`，提取地形区段数为 `0`）。[LucioraGpuDevice.java](../../../src/client/java/dev/luciora/client/renderpearl/LucioraGpuDevice.java#L356-L369) 原本写了检测 `requiredCapabilities() & exclusiveOnly` 自动回退到 `luciora:vanilla` 的保护代码，但 [world_pipeline_registry.cpp](../../../native/src/world/world_pipeline_registry.cpp#L51-L65) 注册 `luciora:titan` 时把 **`required_capabilities` 写成了 `0u`**（只填了 `preferred_streams`）。
- **后果**：`missing == 0`，既不回退也不打任何警告；[SodiumConfigIntegration.java](../../../src/client/java/dev/luciora/client/gui/SodiumConfigIntegration.java#L102-L125) 在 Sodium 视频设置界面照常显示 `luciora:titan` 已激活并开放 Titan 设置页，完全误导用户以为 Titan 已接管 Sodium 地形。
- **附带历史崩溃确认**：您 `.minecraft\crash-reports\crash-2026-12-29_22.32.16-client.txt` 记录的打开视频设置 `ArrayIndexOutOfBoundsException: Index 3 out of bounds for length 3` 来自旧包扩展 `PreferredGraphicsApi` 枚举越界，当前 22:38 构建的 JAR 已通过 `SodiumConfigIntegration` 修复。

### 2. LDR `Prelit0A` 地形与物理 HDR（`SunIntensity = 10.0`）量纲撕裂，导致四大画面灾难
在 `Sodium + Titan` 下，100% 地形落入 `Titan.Prelit0A`（Sodium 原版顶点光照输出 `[0, 1]` 经 `0A` 解码为 `[0, 1]` 线性 LDR），随后 [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp#L1095-L1125) `Titan.Resolve0AOwnership` 清零地形像素的所有 GBuffer 与 Velocity：
1. **全地形 0 阴影、0 环境光遮蔽（AO）、0 法线/高光 PBR**：`VisBuffer`、`Heightmap`、静态 `VSM` 全部没有任何地形几何输入。
2. **动物/刚体实体变成“核爆荧光体”**：牛、猪、鸡等实体仍满足 [titan_rigid_gbuffer.cpp](../../../native/src/world/titan_rigid_gbuffer.cpp#L75-L98) `IsReplaceableRigidNode` 进入 `Titan.RigidGBuffer`，由 `Titan.DeferredLighting` 按 **`SunIntensity = 10.0` + Hillaire 天空 IBL** 进行物理 HDR 着色，且因静态 VSM 为空永远不被地形遮挡。实体的物理辐射亮度比周围 `[0, 0.35]` 的 LDR 草地高出 **5～10 倍**，在自动曝光迁就暗部 LDR 地形后，鸡和猪直接过曝成死白/荧光粉（见现场图 1、图 2）。
3. **双重雾效 + 10 倍量纲 HDR 大气透视把远景洗成惨白雾墙**：Sodium 地形着色器已经混入了一次原版雾，而 [titan_lighting_shaders.cpp](../../../native/src/shader/titan_lighting_shaders.cpp#L252-L260) 对 `Prelit0A` 像素再次执行 `preLit * ap.w + ap.xyz()`——其中 `ap.xyz()` 是匹配 `SunIntensity = 10.0` 的物理大气散射（亮度 `~1.5–3.0`），直接把 `[0, 0.3]` 的 LDR 远山淹没成一片白墙，32 视距在百格出头就发白糊死。
4. **峡谷/洞穴/夜晚（`/time set night`）自动曝光 64x～256x 拉亮灾难**：原版 Lightmap 在暗处保留非零底色（线性约 `0.02–0.05`），进入 [titan_post_shaders.cpp](../../../native/src/shader/titan_post_shaders.cpp#L276-L300) `AdaptExposure` 后被增益到 `+6 EV`（64 倍）乃至默认 `+8 EV`（256 倍），把原本幽暗的地下峡谷/黑夜地形直接拉成惨白粉笔色（见 RenderDoc 捕获图 3）。

### 3. 空跑整套延迟渲染图 + 2.31 GB D3D12 缓冲膨胀 + ~175 次 `ExecuteIndirect`
- **RenderDoc 实测（`sodium-titan-d3d12_frame7577.rdc`）**：即便 99% 像素 `gbufferC == 0`，每帧仍无条件清零 9 张全屏 RT 并派发 **37 个 Compute Dispatch**（`Resolve0AOwnership`、11 级完全无人读取的 `BuildFinalHiZ`、全屏 `VsmMarkPages`、6 级 `Cortao` 全套 AO、`ShadowResolve`、`DeferredLighting`、9 级 `Bloom`、`LumHistogram`、`DisplayResolve`）。
- **显存与提交开销**：D3D12 缓冲总占用达 **2,310.66 MB**（Sodium `767 MiB` 区块几何池在 RHI 下产生 8 个 `268～300 MB` 级主机镜像/设备缓冲），且 `VK_INDIRECT` 按 Region 拆出 **~175 次 `ExecuteIndirect`（展开 10,978 次子绘制）**。结果 RTX 4080 在 1440p 静止仅 **297 FPS（p98=150, p99.5=117 FPS）**，损失了纯 Sodium 约三分之二的帧率却得到劣化画面。

### 3.5 “太阳有时圆、有时方”的真相：`0A ↔ 0B` 画布逐帧跳变与 `HistoryGuard` 五大缓存连环雪崩
- **为什么会有两种太阳**：
  - **圆太阳（`0A` 模式）**：当帧成功认领 `0A` 线性画布时，[titan_lighting_shaders.cpp](../../../native/src/shader/titan_lighting_shaders.cpp#L238-L250) 在 `depth <= 0` 的天空像素上**丢弃原版天空预通道**，改由 `EvaluateCelestials`（[titan_lighting_shaders.cpp](../../../native/src/shader/titan_lighting_shaders.cpp#L91-L102)）绘制带临边昏暗的**物理圆形太阳**。
  - **方太阳（`0B` 模式）**：一旦当帧 `CanvasPolicy` 否决了 `0A`（`!frame.HasClaimableCanvas()`），[titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp#L676-L686) **整帧直接旁路全部 Titan 管线**，原样直通输出原版 `mirror` 缓冲——原版天空预通道画的那张**方形 `sun.png` 贴图**（连同原版 LDR 天空与无色调映射画面）就原形毕露。
- **游玩中实时触发“圆 ↔ 方”跳变的三大元凶**：
  1. **不兼容混合模式进入视野**（[CanvasPolicy.java](../../../src/client/java/dev/luciora/client/renderpearl/CanvasPolicy.java#L67-L76)）：`0A` 仅允许无混合、`TRANSLUCENT` 与 `ADDITIVE`。当你**左键挖掘方块出现破坏裂纹**（乘法混合 `DST_COLOR * SRC_COLOR`）或遇到特殊混合特效/主画布拷贝时，看着它就是 `0B`（方太阳），停手或移开视线立刻变回 `0A`（圆太阳）。
  2. **新管线首次入镜的异步编译空窗期**（[LucioraPipeline.java](../../../src/client/java/dev/luciora/client/renderpearl/LucioraPipeline.java#L264-L281)）：任何未见过的原版/Sodium 渲染管线首次绘制时，`CompletableFuture.supplyAsync` 异步编译 `0A` SPIR-V 变体期间 `linear()` 返回 `0`，这几帧全部被标记 `"compiling"` 强制退回 `0B`（方太阳闪烁），编译完再跳回 `0A`（圆太阳）。
  3. **世界渲染中途提交 `mid-world submit`**（[CommandTape.java](../../../src/client/java/dev/luciora/client/renderpearl/CommandTape.java#L649-L652)）：Sodium 区块上传/暂存池满等原因在 `Phase.WORLD` 中途触发 `CommandEncoder.submit()` 时，直接调用 `canvas.abort("mid-world submit")`，当帧瞬间掉回 `0B`（方太阳）。
- **致命连锁卡顿（Low 帧雪崩）**：在 [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp#L665-L686) 中，只要掉入 `0B` 一帧，栈上的 `~HistoryGuard()` 析构函数会**瞬间清空全部 5 大跨帧缓存**：**VSM 4096² 静态阴影页表与 360° 簇缓存、2 级高度图、主视角 10 万可见簇缓存、Hi-Z 遮挡金字塔、CORTAO 时域历史**！下一帧切回 `0A`（圆太阳）时，CPU 与 GPU 被迫在同一帧内从零冷启动重收重传并重绘整张静态阴影图集，直接造成剧烈顿卡！
- **日志盲区**：`World canvas 0A/0B` 切换通过 JDK `System.getLogger("Luciora")`（[LucioraDiagnostics.java](../../../src/client/java/dev/luciora/diagnostics/LucioraDiagnostics.java#L6-L13)）输出到控制台 stderr，未接入 Minecraft 的 Log4j2 文件记录器，因此在 `.minecraft\logs\latest.log` 中完全不可见。

---

## 二、纯原版 L3 `luciora:titan` 管线自身的画面与视觉缺陷

即便在无 Sodium 的纯原版旗舰 L3 路径下，RenderDoc / Nsight 捕获与着色器审计也暴露出以下核心画面问题：

### 4. 完全缺失 TAA / 时域抗锯齿与阴影时空降噪（预留管路未闭环，`ReactiveMask` 100% 死写未读）
- **现状**：管线在 [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java#L261-L273) 维护了 `JITTER_NDC` / `UNJITTERED_PROJECTION`，每帧分配并清零 `RG16_FLOAT velocity` 与 `R8_UNORM reactive`，并在 `VisBufferResolve`、`RigidGBuffer`、`Prelit0A`、`Translucent` 全部写入这两张图。但**全局没有任何代码调用 `LucioraGpuDevice.jitter()`（`JITTER_NDC` 永远是 `[0, 0]`）**，[titan_post_process.cpp](../../../native/src/world/titan_post_process.cpp#L51-L315) 中**没有任何 TAA / 时域超分 Pass**，`reactive` 更是**整帧只写不读的 100% 死负载**。
- **画面后果**：
  - 远景体素边缘、高光边缘以及 1-bit Cutout 藤蔓/树叶草丛（尤其 MC 默认 `Filtering: 无` 时）在视角微动时剧烈闪烁、锯齿感极重（见 Nsight 捕获图 4）。
  - [titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp#L2875-L2935) 中的 `SampleVsmShadowPcss`（IGN 随机旋转）、`EvaluateContactShadows`（20 步 IGN 抖动）和 `EvaluateHorizonShadows`（16 步 IGN 抖动）全部是 **1 spp 随机抖动采样且没有任何空域/时域阴影降噪器**，半影边缘与接触阴影存在明显高频颗粒噪点。

### 5. 水体与半透明方块（`Titan.Translucent`）退回纯原版 LDR 着色
- [titan_pipeline_shaders.cpp](../../../native/src/shader/titan_pipeline_shaders.cpp#L868-L908) `CompileTitanTranslucent` 直接复用原版 `ShadeTerrainPixel(..., linear=true)`，完全忽略了 [vanilla.json](../../../src/client/resources/assets/luciora/materials/vanilla.json) 中为 `water` 定义的材质参数：
  - **无太阳/月亮镜面高光、无天空 Fresnel 反射/SSR、水面不接收 VSM 阴影、无水下折射与深度吸收**。
  - 水体以 `~0.08` 的 LDR 线性亮度 Alpha 混合到 HDR `hdrColor` 上；且开启 `improvedFog` 或区块淡入时（[builtin_shader_common.cpp](../../../native/src/shader/builtin_shader_common.cpp#L147-L160)），半透明水体采样原版 LDR `SkySampler`，与 Titan 的 HDR Hillaire 天空产生明显色彩与亮度断层。

### 6. “白昼黑灰云”、粒子与第一人称手部（`VIEW_MODEL`）色彩/曝光割裂
- **白云变乌云**：原版云层（`minecraft:pipeline/clouds`）在 `Titan.Translucent` Pass 中以 LDR `1.0` 亮度 Alpha 混合到亮度约 `3.5` 的 HDR Hillaire 天空上（`0.8 * 1.0 + 0.2 * 3.5 = 1.5 < 3.5`），导致**云层物理亮度只有背后蓝天的一半不到**！经过自动曝光压暗后，大晴天的白云全部变成脏灰色阴云（现场图 1、图 2 与 Nsight 图 4 均复现）。
- **第一人称手部脱节**：手部/手持物品在 `POST_WORLD` 阶段直接用原版 Lightmap 绘制在 Tonemap 后的 LDR `mirror` 上，不参与太阳方向光、VSM 阴影、色温与自动曝光，在明暗交界或夜晚与世界画面脱节。

### 7. 洞穴硬编码 `+0.06` 天空环境光泄漏 + 默认 `+8 EV`（256 倍）自动曝光过曝
- [titan_lighting_shaders.cpp](../../../native/src/shader/titan_lighting_shaders.cpp#L365) 中 `ambientIrr = ... * (skyVis * 0.85f + 0.06f)` 含有无条件的 **`+ 0.06f` 天空色底值**。即使在 `skyLight == 0` 的全封闭深层地底，白昼 `~3.0` 的 HDR 蓝天 LUT 仍会注入 `~0.18` 的蓝灰色辐射，再被自动曝光（默认 [TitanConfig.java](../../../src/client/java/dev/luciora/client/config/TitanConfig.java#L41) `maxEv = +8.0f` = **256 倍增益**！）拉亮，导致全黑洞穴发灰发蓝。

### 8. 无 PBR 资源包时原版材质“粉笔/塑料感”、CORTAO 内角黑斑与风吹死参数
- 石头、泥土、草方块、原木、木板、沙子等绝大多数主力方块均未列入 `vanilla.json`，在 [MaterialDefaults.java](../../../src/client/java/dev/luciora/client/material/MaterialDefaults.java#L65) 统一回退到 `Archetype.STONE (roughness=0.85, reflectance=0.04, porosity=0.3)`，无任何基于纹理明度/色差的微粗糙度变化，导致无 LabPBR 包时石壁和地面呈现单调的哑光粉笔质感（见 Nsight 图 4）。
- CORTAO 在 1 格体素凹角与 Cutout 植被周围存在明显暗斑/光晕。
- `TitanConfig` 与 `vanilla.json` 定义了树叶/草丛的 `wind_mode` 与 `wind_strength`，但 Native 顶点/簇着色器完全未实现风吹顶点偏移。

---

## 三、平均帧率与 GPU 管线瓶颈（RenderDoc + Nsight + 基准量化）

在 RTX 4080 @ 1080p RD=32（`Tideworn` 稳态基准）下：`luciora:vanilla` D3D12 为 **773.4 FPS（GPU `1.26 ms`）**，而 `luciora:titan` Vulkan 跌至 **353.0 FPS（GPU `2.81 ms`）**，`luciora:titan` D3D12 进一步跌至 **259.6 FPS（GPU `3.84 ms`）**；换算到您的 **2560×1440**（像素量 1.78 倍），纯全屏像素 Pass 开销直接放大至 ~6.5 ms+。RenderDoc 与 Nsight 定位到的具体 GPU 热点如下：

| 排名 | GPU 瓶颈点 | RenderDoc / Nsight 实测证据 (RTX 4080, 1080p) | 源码位置与根因 |
| :--- | :--- | :--- | :--- |
| **1** | **`Titan.ShadowResolve` 巨石内核与局部数组 Spill** | RenderDoc D3D12 单次 Dispatch 高达 **`6,679.14 us` (`6.68 ms`)**，占整帧全部 64 个 Compute 总耗时的 **67.3%** | [titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp#L1850-L2330)：`EvaluateCascadePcss` 非 `Callable` 而被**完整内联两次**；每次声明 7 个 `ArrayFloat<12>/ArrayFloat2<12>`（每线程 **432 B 动态索引局部数组**）导致 DXIL 寄存器溢出到 Local Memory；且全亮/全暗像素无早退地固定打满 **33～45 次 Blocker Search + 最多 64 次 PCF + 20 步接触阴影（含 40 次 `4x4` 矩阵乘！）+ 16 步地平线步进** |
| **2** | **`Titan.VsmMarkPages` 全屏数百万线程全局原子碰撞** | RenderDoc D3D12 单次 Dispatch 耗时 **`1,553.82 us` (`1.55 ms`)**（1440p 下约 **`2.76 ms`**） | [titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp#L395-L505)：全屏 207 万（1440p 为 368 万）线程无任何 `Shared` / Wave 归约或只读预检，直接对 4 KB 的 `pageRequestFlags` 中同一批 ~30 个虚拟页执行最多 4 次全局 `atomic.fetch_or`，引发极端 L2 原子串行化 |
| **3** | **CORTAO 全分辨率多趟计算** | RenderDoc 实测 `CortaoMain` `481.9 us` + `CortaoPrepass` `228.9 us` + `CortaoFilter` `150.2 us` + `CortaoTemporal` `28.9 us` ≈ **`0.92 ms`**（1440p 下约 **`1.6 ms`**） | [titan_ao_shaders.cpp](../../../native/src/shader/titan_ao_shaders.cpp)：全分辨率逐像素多方向步进 + 5 次独立单 Mip 降采样 Pass |
| **4** | **逐 Mip 拆碎 RDG Pass 引发屏障与绑定风暴** | Nsight Vulkan 单帧实测：**`65` 次 `vkCmdDispatch`、`21` 个 RenderPass、`228` 道 `vkCmdPipelineBarrier`、`88` 次 `vkUpdateDescriptorSets`、`174` 次 `vkCmdBindDescriptorSets`** | `BuildP1HiZ`（11 级，末尾甚至连发 3 个 `1x1x1` Dispatch）、`BuildFinalHiZ`（11 级）、`CortaoMip`（5 级）、`Bloom`（9 级）共 **36 个 Mip Pass** 未使用 SPD 单 Pass `Shared` 内存归约，每级独立建 RDG Pass、独立分 `_Global` 缓冲并插全屏障 |
| **5** | **`DisplayResolve` 绑死 19 个调试 AOV 阻断显存复用** | RenderDoc 实测 1080p 下同时驻留 6～7 张全屏 `RGBA16F` + 4 张全屏 `R32` 深度链，Titan 专用显存达 **1.68～1.83 GB**（比 Vanilla 多 **700～830 MB**，1440p 多 **>1.1 GB**） | [titan_post_process.cpp](../../../native/src/world/titan_post_process.cpp#L259-L310)：即使 `DebugView == 0`，最后一棒 `DisplayResolve` 也无条件声明读取 `VisBuffer`、`GBufferA/B/C`、`Velocity`、`Cortao`、`DirectShadowMask` 等全部 19 个资源，导致 RDG 无法做任何瞬态 RT 显存复用（Aliasing） |
| **6** | **D3D12 后端比 Vulkan 慢 ~37% 且 Nsight D3D12 捕获崩溃** | 1080p Steady D3D12 **`259.6 FPS`** (`waitNs=1.61ms`) vs Vulkan **`353.0 FPS`** (`waitNs=0.77ms`)；Nsight 捕获 D3D12 立即触发 `0x887a0001` Device Lost | ① [luisa_pass.cpp](../../../native/src/pipeline/luisa_pass.cpp#L91-L115) 所有 Pass 的 `_Global` 均为 `HostOnly` 上传堆 SRV 而非 Root CBV，叠加每帧 ~80 次描述符表拷贝；② DXIL 将 `bdls_buffer_heap` 声明为固定 `1,000,000` 描述符表，而 [luisa_program.cpp](../../../native/src/program/luisa_program.cpp#L613-L650) 仅分配 64 槽位子切片，被 Nsight D3D12 拦截校验直接判定越界 `DXGI_ERROR_INVALID_CALL` |

---

## 四、1% / 0.1% Low 帧暴跌与卡顿根因（CPU / RDG / 内存分配）

在跑图基准中，即使在 RTX 4080 + i7-13700K 上，`luciora:titan` D3D12 飞行阶段的 1% Low 帧在无实体的 `Tideworn` 中已从 `490 FPS` 暴跌至 **`37.3 FPS`（单帧尖峰 `47～218 ms`）**，在含建筑与方块实体的 `Metcalf City` 中更是跌至 **`8.1～10.7 FPS`（单帧最高卡死 `1,730.7 ms`！）**。逐帧 CSV 与源码交叉定位出 5 个直接卡顿源：

### 9. 首次遇到刚体实体/方块实体时在 RHI 线程同步编译 Shader + PSO，硬卡死 `1.73 秒`
- **实测证据**：`Metcalf-D3D12` `flight.csv` 第 `#2877` 帧在进入城区看到首批实体/方块实体时，`rdgNs` 飙到 **`1,730.52 ms`**，主线程 `enqueueNs` 被阻塞 **`1,719.44 ms`**（画面完全冻结 1.73 秒）。
- **源码根因**：[titan_rigid_gbuffer.cpp](../../../native/src/world/titan_rigid_gbuffer.cpp#L146-L158) 在无刚体时直接 `if (entries.empty()) return true;`，启动时**未预热（Prewarm）`TitanRigidGBuffer` 4 个变体及动态 VSM PSO**，导致运行期首次命中时在 RHI 录制线程同步执行 Luisa DSL → XIR → SPIR-V → DXIL → PSO 编译。

### 10. 动态刚体 VSM 按批次 `O(N)` 爆炸式创建微型 RDG Pass，城区 CPU `rdgNs` 每帧高达 `21～41 ms`
- **实测证据**：`Metcalf-D3D12` 中当 `draws` 升至 `1,039～2,078`（箱子、告示牌、展示框、生物等刚体批次）后，即便编译完 PSO，后续每一帧的 CPU `rdgNs` 仍持续高达 **`21.5～41.06 ms`**（纯 CPU 建图就把帧率锁死在 24～45 FPS！）。
- **源码根因**：[titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp#L1219-L1243) 与 [titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp#L1678-L1735) 对**每一个刚体批次**（哪怕只有 1 个实例）都在循环内单独调用 `AddLuisaComputePass` 创建 **`Titan.VsmMarkRigid` + `Titan.VsmCullDynamic` + `1x1x1 Titan.VsmClampDynArgs` 共 3 个独立 RDG Compute Pass + 2 个瞬态 Buffer（`dynPairs`、`dynIndirect`）+ 5 套描述符表**。1,000 个批次 = 每帧 **3,000+ 个单线程组微型 Pass、5,000+ 个 RDG Buffer 与 6,000+ 道屏障**！

### 11. 移动加载区块时 `TitanVsm` 360° 静态簇缓存几乎每帧全量失效，CPU 重复扫盘重传数 MB
- **源码根因**：[titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp#L860-L960) 静态簇缓存命中条件绑定了全局 `sceneDirtyGen == _cachedStaticDirtyGen`。玩家移动/飞行加载区块时几乎每帧都有新编译区段落地（`sceneDirtyGen` 递增），导致缓存每帧失效，CPU 在 576m×576m 大范围内全量重跑 `CollectResidentAabb`、打包数十万静态簇并上传至 `StaticClusters360`（`stagingCapacity` 跳升至 `16.8～25.2 MB`，`rdgNs` 尖峰 `6～8.5+ ms`）；同时 [titan_heightmap.cpp](../../../native/src/world/titan_heightmap.cpp#L395-L470) 又独立做一遍 2D 驻留簇收集与上传。

### 12. 静止帧 CPU 每帧白算 10.7 万条地形簇（~8.94 MB/帧），且 1 个淡入区块即可击穿整帧 GPU 可见簇缓存
- **实测证据**：`audit.json` 显示 `vanilla-titan` 在 100% 静止的 `Steady` 窗口中，`terrainPlanNsMean` 仍每帧消耗 **`0.87 ms`**，`terrainRecordsMean = 107,426`，`terrainUploadMean = 8.94 MB/帧`。
- **源码根因**：虽然 [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp#L781-L895) 命中了 `_visibleClusterBuffer` 缓存（`skipMainUpload = true`），但前置的 [world_renderer.cpp](../../../native/src/world/world_renderer.cpp#L1013) `ManagedTerrain::PackLayers` 仍在 CPU 上每帧遍历全部 4,711 个可见区段打包 10.5 万个 `TitanClusterInstanceData` 再被下游丢弃；且移动时只要视野边缘有**任意 1 个区段**处于 0.75 秒淡入期（`!allFullyVisible`），`_visibleClusterBuffer` 缓存即整体失效，迫使全量 10 万簇每帧重传。

### 13. Java 端粗粒度可见性失效、Worker 锁竞争与 `~247 MiB/s` 高分配率触发 GC 停顿
- **可见性全量重扫**：[GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java#L519) 只要有 1 个后台区段（哪怕在相机背后不可见）上传完成，就调用 `invalidateVisibility()` 迫使主线程遍历全部 ~4,700 个可见区段，`extractNs` 从 `25 us` 涨至 `604～1,426 us`。
- **构网线程锁阻塞与 SOA 打包耗时**：45 秒飞行中，构网 Worker 在 [GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java#L298) `dispatcher.lock()` 上累计等待 **`19.1～20.7 秒`**（`publishWaitNs`），且 `TITAN_CLUSTER_SOA` 打包复制耗时（`4.21 s`）是 `luciora:vanilla`（`0.91 s`）的 **4.6 倍**。
- **高频 GC 抖动**：无论在您静止的 Sodium+Titan 现场（F3 显示 **`Alloc rate: 247MiB/s`**）还是纯原版 Titan 飞行基准（`244.8 MiB/s`，45 秒触发 **23 次 GC、累计停顿 363 ms**，对应 `flight.csv` 中 `31～187 ms` 的主线程 `mainCpuNs` 毛刺），Java 堆高频分配都在持续拖累 1% / 0.1% Low 帧。

---

## 五、其它方向问题清单（配置交互、档位设计、显示与测试门禁）

1. **模组兼容交互与契约声明缺失**：`luciora:titan` 必须在 `required_capabilities` 正确声明其硬依赖能力（或提供针对外部地形的真实 GBuffer 注入能力），并在视频设置 UI 中对不兼容组合给出明确提示/自动禁用，杜绝“静默跑残废管线”。
2. **缺少画质档位（Preset）与昂贵特性分级开关**：目前开启 Titan 即绑定“4 级 VSM + 双内联重型 PCSS + 20 步接触阴影 + 16 步地平线阴影 + 全分辨率 CORTAO + 9 级 Bloom”，缺少高帧率向的轻量软阴影/半分辨率 AO/简化接触阴影档位。
3. **自动曝光默认参数过激**：[TitanConfig.java](../../../src/client/java/dev/luciora/client/config/TitanConfig.java#L40-L41) 默认 `minEv = -6.0f, maxEv = +8.0f`（最高 256 倍亮度放大）不符合沙盒游戏“洞穴与夜晚应当保持幽暗氛围”的直觉，需引入基于天空遮挡/环境光强度的曝光补偿曲线（EV Compensation）并收紧最大增益上限。
4. **自动化验证覆盖盲区**：当前基准与测试套件缺少：① `Sodium + Titan` 组合行为门禁；② 含大量实体/方块实体场景的 `rdgNs` 与首帧 PSO 编译延迟门禁；③ 洞穴/夜晚自动曝光亮度上限视觉检查；④ Nsight D3D12 描述符堆越界回归检查。
