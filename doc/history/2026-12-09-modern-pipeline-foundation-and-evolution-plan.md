> - 适用: 查阅与推进 Luciora 现代高性能渲染管线基座重构（Stage 1）、上游 RadRay RHI 协同补强与 Native 统一 GPU Scene 建设（Stage 2）、以及兼容 LabPBR 1.3 的现代混合延迟与时域超分管线建设（Stage 3）的总体架构与分期实施计划
> - 权威: 2026-12-09 初稿，2026-12-10 基于 `110b88e`（ABI 41）与锁定版 RadRay `a56fd023` 经全局架构重审与 `/grill-me` 逐分支对齐修订定稿；归档时尚未实施，当前实现事实以仓库源码与锁文件为准
> - 锚点: `native/include/luciora/bridge.h`, `native/CMakeLists.txt`, `native/include/luciora/shader/srp_shader_library.h`, `native/include/luciora/shader/immediate_pipeline.h`, `native/include/luciora/scene/terrain_residency.h`, `native/include/luciora/pipeline/`, `native/include/luciora/tape/command_tape.h`, `native/include/luciora/session/modular_frame_pipeline.h`, `native/include/luciora/session/renderer.h`, `native/shaders/common/per_view.hlsli`, `native/shaders/common/lc_target.hlsli`, `native/shaders/common/mc_atlas.hlsli`, `src/client/java/dev/luciora/bridge/NativeBindings.java`, `src/client/java/dev/luciora/bridge/NativeRenderer.java`, `src/client/java/dev/luciora/client/config/LucioraConfig.java`, `src/client/java/dev/luciora/client/pipeline/`, `src/client/java/dev/luciora/client/mixin/world/`, `src/client/java/dev/luciora/client/mixin/terrain/`

# 现代化高性能渲染管线基座与三阶段自底向上演进总体计划

## 状态、范围与背景

- 初稿日期：`2026-12-09`；架构重审修订定稿：`2026-12-10`
- 基线提交：Luciora `110b88e`（`LC_ABI_VERSION = 41u`），Stage 1 锁定上游 RadRay `209f371d`（`209f371dfb8eece5ac2841e1bb2a599f3050ca31`），Stage 2 纳入 RadRay RHI 协同升级
- 状态：**架构重审修订定稿归档，归档时尚未实施**。
- 背景与核心症结（含 `2026-12-10` 源码重审暴露的深层断层）：
  1. **无状态全局单例与双份资源常驻**：`scriptable_renderer.cpp` 以 `static const VanillaRenderer` / `TestUrpRenderer` 无状态单例承载世界渲染器，无法持有跨帧历史缓冲、LUT 或自有 PSO；`ModularFramePipeline::Create` 启动时无条件同时预建 `_resources`（`luciora:vanilla_forward`）与 `_urpResources`（`luciora:urp_forward`）两套 `MeshPassResources`。
  2. **构图期与原生 RDG 脱节**：`TapeCompiler::Compile` 在 `FrameScheduler::RunFrame()` 创建 `RDGBuilder` 之前就调用 `ScriptableRenderer::Prepare`，把世界渲染拍平为仅指向外部 `lc_texture*` 的 `WorldRenderPlan { std::span<RasterPassPlan*> Passes }`，架空了 RadRay RDG 原生的瞬态显存别名池（`RDGTransientResourcePool`）、`AddComputePass`、`AddCopyPass` 与自动死 Pass 裁剪。
  3. **绑定布局碰撞、单颜色附件硬锁与非地形投影分裂**：驻留地形 `frame.hlsli` 以 `224B` `Frame` CBuffer 霸占 `(b0, space0)`，与 `common/per_view.hlsli` 冲突；`ImmediatePipeline::ResolveProgram` 硬锁 `PerView` `BufferByteSize <= sizeof(lc_world_state)`（`352B`），且 `ImmediatePipeline::Accepts` 硬锁 `targets.Formats.size() == State.Colors.size()`（恒为 `1`），导致实体/方块实体无法进入 `0` 颜色附件阴影/深度 Pass 与多附件 MRT G-Buffer Pass；同时实体与粒子（`mc_transforms.hlsli`）仍吃 Java 烘焙的无抖动投影矩阵，无法与地形保持 TAA 抖动同步。
  4. **色彩空间、裁剪空间、动态视口与帧边界缺口**：MC 全量贴图以 `RGBA8_UNORM` 上传，缺少线性 HDR 管线下的硬件 `_SRGB` / `_UNORM` 双视图采样与末尾抗色带 OETF 输出契约；`PerView` 未分离 `Jittered` 与 `Unjittered` 矩阵，缺少双后端统一的无 `#ifdef` 屏幕 UV+Depth 重建原语；Java 按 `OutputSize` 录制所有绘制 `scissor`，在 `RenderSize < OutputSize` 时会直接触发 Native 越界校验失败；缺少 `ActiveDepth → OutputDepth` 回写、Tonemap 后原生分辨率锐利调试线框叠画及第一人称手部（`renderItemInHand`）的现代管线归属规划。
  5. **原版顶点物理污染、解析光源缺失与 RHI 多视角/跨贴图合批瓶颈**：原版 `28B/24B` 地形顶点无几何法线/切线，且 Java `BlockModelRenderer` 已将 `0.5/0.6/0.8` 假方向光与 `AmbientOcclusionFace` 平滑顶点 AO 不可逆地乘死在生物群系染色中，同时 ABI 没有任何区块解析点光源通道；Java `TerrainResidency.java` 仅投递主视锥可见块（背后无阴影几何），动态实体缺乏跨帧 `PrevTransform` 物体速度矢量；上游 RadRay（虽已要求 Vulkan 1.2 与 D3D12 SM6.0）尚未暴露 `DrawIndexedIndirectCount` 与 Bindless `Texture2D[]` 描述符数组。

---

## 一、已确认的最终架构决策（`D1`～`D12`）

| 编号 | 决策分支 | 最终定稿结论与客观取舍依据 |
| --- | --- | --- |
| **D1** | **RadRay RHI 阶段化协同演进边界** | **Stage 1** 基于锁定版 RadRay `a56fd023` 落地纯粹 RDG 管线基座与硬契约（零 RHI 变动风险）；**Stage 2** 协同升级 RadRay RHI（依托其既有的 Vulkan 1.2 Core 与 D3D12 SM6.0 基线），补齐 `DrawIndexedIndirectCount`（消除主视角 + 多级 CSM GPU 剔除后的海量 `InstanceCount = 0` 空指令遍历）与 Bindless SRV `Texture2D[]` 描述符数组（打通数百种独立贴图的实体/方块实体跨材质 MDI 合批）。 |
| **D2** | **显式管线主干模型（废除 URP `PassEvent` / `PassInputFlags`）** | 对齐 **UE5 `FDeferredShadingSceneRenderer` / Frostbite** 模型，彻底放弃初稿照搬 Unity URP 历史包袱的 `PassEvent` 排序队列、`WorldRenderPass` 虚类与 `PassInputFlags` 位掩码（避免枚举隐式顺序与 RDG 句柄显式依赖打架）：<br>1. `VanillaWorldRenderer` 保持精简直接的固定序列编排，不做零复用收益的伪 Feature 化拆分；<br>2. `ModernWorldRenderer` 采用从上往下直读的 **显式 C++ 编排主干（Explicit Pipeline Spine）**，按序调用强类型有状态子模块（未启用即 `nullptr` = 0 PSO / 0 显存；后续 Shader Pack JSON 数据驱动后处理链内聚于 `PostProcessModule`），跨模块传递强类型 `RDGTextureHandle` / 黑板条目，未消费上游 Pass 完全交由 `RDGBuilder::Compile()` 自动裁剪。 |
| **D3** | **单活跃实例驻留与一次性 RAII 构造** | `WorldPipelineRegistry` 仅存轻量无状态工厂描述符（用于前端同步校验管线 ID）。运行时严格**仅实例化当前激活的一条 `WorldRenderer` 及其已启用子模块**，全部遵循 `static bool Create(..., radray::unique_ptr<T>& out)` 一次性构造（严禁 `Init()`）；彻底删除 `ModularFramePipeline` 中预分配的双份 `MeshPassResources`。切换管线、重载 Shader Pack 或关闭子模块时，旧实例移交 `FrameSlot` 安全退役释放，**未激活管线与未启用模块保持严格的 0 PSO / 0 显存占用**。 |
| **D4** | **`CommandTape` 预校验与原生 `RDGBuilder` 直连建图分离** | ① `TapeCompiler::Compile` 遇到 `Opcode::ExecuteWorld` 时仅做句柄/范围校验与 `WorldDrawList` 分桶，冻结为只读 `CompiledWorldFrame` 节点，保留 `AcquireFrame` 前的坏输入拦截契约；② `ModularFramePipeline::SetupGraph` 期直连原生 `radray::RDGBuilder` 执行 `WorldRenderer::RecordWorld`，并为每次 `ExecuteWorld` 在 `FrameSlot::GetMemoryResource()` 上创建独立作用域 `WorldBlackboard`（避免同 Batch 多次 `ExecuteWorld` 在全局 `RDGBlackboard` 上发生类型键冲突）；世界绘制遥测顺延至 `RunFrame()` 内录制期累加、提交后汇总。 |
| **D5** | **范式 B 绑定架构（UE5 RDG 反射裁剪 + 语义全局表 + 参数池去重）** | 顺应 RadRay `PipelineLayoutRegistry`（含精确 `ShaderStages` 哈希）与 `TransientParameterSetPool`（全帧 `(BindingGroupLayout*, bindings[])` O(1) 哈希去重及 D3D12 跨帧缓存复用）的原生设计，**不人为在 C++ 篡改反射去钉死超集 `Group 0`**（避免不用 `PerView` 的算子白占 D3D12 64-DWORD RootSignature 预算）：<br>1. DXC 按变体实际活跃绑定与阶段自动裁剪紧凑布局；引擎维护当前视图语义全局资源表 `WorldViewGlobals`（`space0`：扩容版 `PerView` CBuffer + 公共静态语义采样器 + 携带运行时各向异性与 DRS 动态 `MipLodBias` 的 `LcViewMaterialSampler`），由绑定器（`KernelPassBinder` / `TerrainPassProgram` / `WorldDrawBinder`）按反射活跃项自动填入并经 `FrameSlot::AcquireParameterSet` 自动去重为每帧仅 2～3 个极小描述符集；<br>2. **彻底废除 `frame.hlsli` 的 `(b0, space0)` 碰撞**：驻留地形统一切入 `common/per_view.hlsli`（`TerrainFade` 并入 `PerView`，`AtlasSizeAndInverse` 迁入地形 `space2`）；更新 `ImmediatePipeline` `PerView` 大小上限，并**解除 `ImmediatePipeline::Accepts` 单颜色附件硬锁**，支持按 `LightMode`（如 `luciora:shadow_caster`、`luciora:gbuffer`、`luciora:forward_lit`）派生 `0` 颜色附件与多附件 MRT PSO；<br>3. Stage 2 将全局 GPU Scene Buffer 与 Bindless `Texture2D[]` 表同样纳入语义自动绑定。 |
| **D6** | **色彩空间与硬件 `_SRGB` 双视图线性 HDR 契约** | `luciora:modern` 不做第三方 GLSL `CompatOverlay` 兼容（原版与 Mod GLSL 兼容由 `luciora:vanilla` 独占）。依托 RadRay 已具备的 D3D12 `TYPELESS` / Vulkan `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` 视图重解释能力，`luciora:modern` 对漫反射贴图（主图集/实体/粒子/天空）统一解析 **`RGBA8_UNORM_SRGB` `TextureView`**（硬件滤波前 0 ALU 开销精确线性化，消除树叶 Cutout 黑边与 Mip 色偏），对法线（`_n`）、高光（`_s`）、遮罩、Lightmap 等数据贴图保持 `_UNORM` 线性视图；CPU 侧雾色/天空色/染色在线性空间供给；末尾 Tonemap Pass 执行色调映射 + sRGB OETF + 蓝噪声/IGN 抗色带抖动后写入 `RGBA8_UNORM` `OutputColor`（与后续原版 sRGB GUI 合成无缝对齐）。 |
| **D7** | **`ViewHistoryManager`、大坐标零抖动重投影与 `Jittered`/`Unjittered` 分离** | C ABI `lc_world_frame_desc` 新增 `view_id`、`view_epoch` 与 `LC_WORLD_RESET_HISTORY`。Native `ViewHistoryManager` 按 `view_id` 索引托管双缓冲持久 `GpuTexture` / `GpuBuffer`（切维度、重置标志、`BackingSize` 变化自动复位，连续闲置如 `120` 帧自动回收）；CPU 侧以 `int32` 方块差值加双精度残差 $\Delta \mathbf{p}_{\text{prev}-\text{curr}} = (\mathbf{B}_{\text{prev}} - \mathbf{B}_{\text{curr}}) + (\mathbf{F}_{\text{prev}} - \mathbf{F}_{\text{curr}})$ 精确合成 `X = 20,000,000` 处仍具亚毫米精度的 `float32` 相机相对矩阵。**`PerView` 严格分离 `JitteredProj`（光栅化专用，地形/实体/粒子/天空统一切入 `PerView` 确保全屏 TAA 抖动同步）与 `UnjitteredProj` / `UnjitteredInvProj` / `UnjitteredCameraRelativePrevViewProj`（运动矢量、CSM 级联、簇光源网格专用）**，并在 `common/per_view.hlsli` 基于 `lcTargetClip` 前已双后端对齐的顶左 Reverse-Z `rawClip` 封装零 `#ifdef` 的 `UV+Depth ↔ CameraRelativePos` 重建函数。 |
| **D8** | **三维视口动态分辨率（DRS）、Scissor 比例映射与负 `MipLodBias`** | `WorldViewport` 与 `PerView` 同时维护 `RenderSize`（超分前有效视口）、`BackingSize`（瞬态与历史贴图物理尺寸）、`OutputSize`（上屏主目标尺寸）、`RenderToBackingUVScale` 与防双线性越界的 `MaxRenderUV`。固定比例缩放令 `BackingSize == RenderSize` 省显存；帧间自适应 DRS 固定 `BackingSize` 调 `RenderSize` 实现 0 重分配与不断 TAAU 历史。**同步在解码/录制层将 Java 按 `OutputSize` 录制的 `scissor` 按比例映射并钳制至 `RenderSize`**，并向 `LcViewMaterialSampler` 注入负 `MipLodBias = log2(RenderWidth / OutputWidth) - 0.5` 及 `mc_atlas.hlsli` 屏幕导数缩放系数。 |
| **D9** | **Minecraft 帧边界收口（`OutputDepth`、锐利 Gizmo 与 `ViewModel` 手部）** | ① Stage 1 `ModernWorldRenderer` 补齐 `ActiveDepth → OutputDepth` 深度回写（`RenderSize == OutputSize` 直接拷贝，缩放态执行最近邻/Max-Z 深度回写）与 `LC_WORLD_ENTITY_OUTLINE` 遮罩输出，并将 `SeeThrough` / `AlwaysOnTop` 调试线框（F3 碰撞箱/区块边界）置于 **Tonemap 之后按 `OutputSize` 原生分辨率叠画**（避免 TAAU 糊化 1px 细线）；② Stage 2/3 将第一人称手部（`GameRenderer.renderItemInHand`）收编入 `ExecuteWorld` 独立 `ViewModel` 域，在世界屏幕空间 AO/GI 之后、Bloom/Tonemap 之前参与线性 HDR PBR 光照与抗锯齿，彻底消除近景黑边光环与手部原版塑料割裂感。 |
| **D10** | **无污染物理地形顶点契约（`LcTerrainVertex`）与区块解析光源采集** | ① Stage 1 在 `common/lc_terrain_vertex.hlsli` 一次性冻结**剔除原版 `0.5/0.6/0.8` 假方向光与 CPU 平滑顶点 AO** 的纯净物理逻辑结构 `LcTerrainVertex`（含 `position, geometricNormal, tangent, pureTintColor, uv, rawSkyBlockLight, materialFlags`，其中 1 字节原始 `4-bit skyLight + 4-bit blockLight` 为屏幕空间 GI/大气光提供零成本离屏洞穴防漏光遮罩；Stage 1 下 `Standard28`/`Compact24` 先做退化映射）；② Stage 2 在激活 `luciora:modern` 时于区块编译期直接跳过 `AmbientOcclusionFace` 27 邻格查询（提速后台区块编译并杜绝与 GPU GTAO/SSGI 双重压暗），采集干净物理压缩顶点并**同步扫描提取区块解析点光源（火把/灯笼/岩浆等）**；`luciora:vanilla` 完整保留原版 `28B/24B` 路径确保 100% 像素门禁零偏差。 |
| **D11** | **实事求是场景源演进、逐肢体动态速度与 LabPBR 1.3 混合延迟标准** | ① Stage 1 仅剥离 `TerrainResidency` 对 `MeshPassResources` 的反向依赖，**不预造无 360° 几何支撑的空转 CPU `ShadowCascade` 抽象层**；② Stage 2 废除 Java `TerrainResidency.java`，由 Native `GpuWorldScene` 统一托管 360° 区块池、`ModelFastTrack` 稳定实例表（维护跨帧 `PrevTransform` 产出生物逐肢体动态运动矢量，粒子/天气写入 TAA Reactive Mask）与解析点光源表，在 RDG 图内通过 Compute Pass 执行主视角 Two-Phase Hi-Z 与多级 CSM 剔除直出 `IndirectArgs + IndirectCount`；③ Stage 3 原生对齐 **LabPBR 1.3** 社区资源包标准（可选伴随加载 `_n` 法线/材质AO/高度与 `_s` 平滑度/F0/SSS/自发光贴图，无 PBR 资源包时零开销退化）及 `16B/px` 紧凑 `3×MRT + Velocity` G-Buffer（`Albedo+Flags RGBA8`、`OctNormal+Roughness+F0 RGB10A2/RGBA16F`、`Emissive+SkyVis+SSS RGBA8`、`Velocity RG16F` + `Depth D32F`）。 |
| **D12** | **结构化配置热更、RadRay 原生逐 Pass 计时与零开销 `DebugView`** | `bridge.h` 新增通用入口 `lc_configure_world_renderer(renderer, id, config_json)`（ABI 42），Native 内部区分**结构级变更**（启停模块/改档位 -> 按需创建或经 `FrameSlot` 安全退役）与**数值级变更**（曝光/阈值/DRS 参数/`debugView` -> 原地热参更新，不重建 PSO、不断 TAA 历史）。清理 `immediate_pass.cpp` 按名匹配 `"VanillaOpaquePass"` 的硬编码采样，统一接入 `RDGGpuProfilingMode::FrameAndPasses`（常规跑分保持 `FrameOnly`），并在黑板内建默认 0 开销的 `WorldDebugRegistry` + 末尾 `DebugViewPass`。 |

---

## 二、Stage 1 核心模块、ABI 与 Shader 契约规格（本次立即落地）

严格遵守 `AGENTS.md` 硬规则：Native `.h` / `.cpp` 同名 1:1 配对（非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`），禁止 `using namespace`（显式使用 `radray::` 导出类型，无导出项用 `std::`，PMR 用 `std::pmr`），可失败构造统一使用 `static Create(...)`；Java 严守 `diagnostics -> bridge -> client` 单向无通配符导入分层。

### 1. Native 模块结构演进（`luciora_shader` / `luciora_world` / `luciora_tape` / `luciora_session`）

- **`luciora_shader` 层（范式 B 语义反射绑定、多附件解锁与物理顶点配置）**：
  - 新增 `world_view_globals.h` / `world_view_globals.cpp`（`WorldViewGlobals`）：封装当前视图的 `PerView` CBuffer 句柄、公共静态语义采样器（`PointClamp`、`PointRepeat`、`LinearClamp`、`LinearRepeat`、`ShadowCompareGreaterEqual`）与携带当前各向异性及 DRS 动态 `MipLodBias` 的 `LcViewMaterialSampler`，提供面向任意反射变体 `space0` 活跃绑定的自动填充辅助（交由 `FrameSlot::AcquireParameterSet` 自动哈希去重）。
  - 新增 `kernel_pass.h` / `kernel_pass.cpp`（`KernelPassBinder`）：封装基于 `SrpShaderLibrary` 的 Compute Pass（`ComputePsoKey`）与全屏无顶点 Graphics Pass 反射绑定，自动消费 `WorldViewGlobals` 并支持命名 `Texture`（含指定 Mip/Layer 及 `_SRGB`/`_UNORM` 显式格式视图）、`RWTexture` UAV（单级 Mip 写入视图）、`Buffer` / `RWBuffer`、`CBuffer`、`Sampler` 与 `PushConstants`，在构建 `ShaderParameterSet` 前自动向 `RDGComputePassBuilder` / `RDGRasterPassBuilder` 声明精确读写依赖。
  - 新增 `terrain_vertex_profile.h` / `terrain_vertex_profile.cpp`：定义 `TerrainVertexProfileId`（Stage 1 注册 `Standard28` 与 `Compact24`，预留 Stage 2 现代物理压缩 Profile）及 IA 描述符表，移除 `ImmediatePipeline::Resolve` 中的硬编码 `24B` 偏移改写。
  - 修改 `immediate_pipeline.h` / `immediate_pipeline.cpp`：更新 `PerView` CBuffer 尺寸校验至新 `GpuPerViewConstants`；解除 `ImmediatePipeline::Accepts` 与 `Resolve` 对单颜色附件 `State.Colors.size() == 1` 的硬锁，支持按 `LightMode` 附件签名派生 `0` 颜色附件（Depth/Shadow）与多附件 MRT PSO；支持按管线色彩空间策略为漫反射纹理自动选择 `_SRGB` 采样视图。
- **`luciora_world` 层（场景视图解耦与显式主干管线基座，`CMakeLists.txt` 增加 `PRIVATE yyjson::yyjson` 链接）**：
  - **地形与着色解耦**：
    - 修改 `terrain_residency.h/.cpp`、`terrain_draw.h/.cpp` 与 `terrain_feature.h/.cpp`：彻底移除 `MeshPassResources` 参数（线框能力直读 `GpuDeviceCapabilities`），`TerrainDrawBatch` 改持 `TerrainVertexProfileId`，`TerrainView` 废除旧 `256B` `Frame` CBuffer 生成逻辑，统一切入 `WorldViewGlobals`（`PerView`）与 `space2` 图集参数。
    - 新增 `terrain_pass_program.h` / `terrain_pass_program.cpp`：替代并删除 `mesh_pass.h/.cpp`，按 `(Material, LightMode, SurfaceKeyword, VertexProfileId, Wireframe, ColorFormats[], DepthFormat)` 动态解析并缓存地形 PSO，依托范式 B 自动绑定 `WorldViewGlobals (space0)`、模块注入的 `space1` 语义资源及 `space2` 图集（含 `luciora:modern` 下的 `_SRGB` 视图与可选伴随贴图）。
  - **显式主干基座（无 `PassEvent` 排序队列、无 `PassInputFlags`）**：
    - 新增 `world_blackboard.h` / `world_blackboard.cpp`：基于 `std::pmr::memory_resource` 的单次 `ExecuteWorld` 独立作用域强类型容器（`Emplace<T>` / `Get<T>`），定义 `WorldViewport`（含 `OutputSize → RenderSize` Scissor 比例映射函数）、`WorldViewData`、`WorldCoreTargets` 与 `WorldDebugRegistry`。
    - 新增 `view_history.h` / `view_history.cpp`（`ViewHistoryManager`）：管理 `view_id` 历史相机状态、`int32` 方块差值加双精度残差相对重投影矩阵与 `Jittered`/`Unjittered` 矩阵组计算、强类型双缓冲历史资源生命周期与闲置帧淘汰。
    - 新增 `world_renderer.h` / `world_renderer.cpp`：定义有状态 `WorldRenderer` 抽象基类（`RecordWorld(radray::RDGBuilder&, const WorldRecordContext&)`、`ApplyConfig`）与 `WorldPipelineRegistry`（轻量工厂描述符表、单活跃实例驻留、`FrameSlot` 退役回收与两级 JSON 配置热更）。
    - 新增 `debug_view_pass.h` / `debug_view_pass.cpp`：当配置指定 `debugView` 键时，将 `WorldDebugRegistry` 中命中的 RDG 纹理按对应可视化模式（线性 HDR 色彩/Reverse-Z 线性深度/法线/运动矢量放大）输出至 `OutputColor`，借助 `RDGBuilder::Compile()` 自动死 Pass 裁剪跳过下游无用 Pass。
  - **具体世界管线（删除旧 `scriptable_renderer.*`、`world_render_plan`、`test_urp_renderer.*`、`frame_blackboard.*`、`vanilla_renderer.*`）**：
    - 新增 `vanilla_world_renderer.h` / `vanilla_world_renderer.cpp`（注册 ID `"luciora:vanilla"`）：以直接清晰的固定序列编排在原生 `RDGBuilder` 上 100% 像素级复现原版前向、三阶段小波 OIT（`vanilla_oit_feature.h/.cpp` 作为内部过程辅助保留）、实体轮廓与 Gizmo 流程。
    - 新增 `modern_world_renderer.h` / `modern_world_renderer.cpp`（注册 ID `"luciora:modern"`）：最小现代线性 HDR 显式主干骨架，串接：`ViewHistory` 与 `WorldViewGlobals`（含 TAA Jitter / DRS 负 `MipLodBias`）构建 → 瞬态线性 `RGBA16_FLOAT` `ActiveColor` + `D32_FLOAT` `ActiveDepth`（遵循 `RenderSize` / `BackingSize` 解耦与 `Scissor` 比例映射）→ 全几何域共享 `PerView` 的线性 HDR 天空/地形/实体/粒子绘制（漫反射贴图走硬件 `_SRGB` 视图）→ 相机相对速度缓冲 Compute Pass（验证 `Unjittered` 重建与 `ViewHistoryManager` 读写闭环）→ Tonemap + sRGB OETF + 抗色带抖动输出至 `OutputColor` + `ActiveDepth → OutputDepth` 深度回写 → `LC_WORLD_ENTITY_OUTLINE` 遮罩与 `OutputSize` 原生分辨率锐利 Gizmo 叠画 → 可选 `DebugViewPass`。
- **`luciora_tape` 与 `luciora_session` 层**：
  - `command_tape.h/.cpp`：`Opcode::ExecuteWorld` 在 `Compile` 期校验并冻结为只读 `CompiledWorldFrame`（含分桶 `WorldDrawList`）；`Replay` 期直调活跃 `WorldRenderer::RecordWorld`。
  - `modular_frame_pipeline.h/.cpp` 与 `renderer.h/.cpp`：移除 `_resources` 与 `_urpResources`；在 `BeginFrame` 应用 `MaterialChanges` 后驱动 `WorldPipelineRegistry::SyncActive` 完成管线/子模块按需实例化或原地热参更新；支持按 `LC_BATCH_PROFILE_PASSES` 切换 `RDGGpuProfilingMode::FrameAndPasses`；清理 `immediate_pass.cpp` 中按名匹配 `"VanillaOpaquePass"` 的硬编码区域采样。

### 2. Shader 公共头契约（`native/shaders/`）

- **重构 `common/per_view.hlsli`（`space0` 语义全局定义）并清退 `frame.hlsli`**：
  - 严格分离 `JitteredProj`（光栅化裁剪专用）与 `UnjitteredProj`、`UnjitteredInvProj`、`UnjitteredCameraRelativePrevViewProj`（重建/速度/阴影/簇光源专用），增补 `PrevViewRotation`、`PrevCameraRelativeOffset`、`TaaJitterAndPrev`、`RenderSizeAndInv`、`BackingSizeAndInv`、`OutputSizeAndInv`、`RenderToBackingUVScaleAndMaxUV`、`MipBiasAndDerivativeScale`、`TerrainFade`（由原 `frame.hlsli` 并入）与 `FrameIndex`。
  - 内建基于双后端统一顶左 Reverse-Z `rawClip` 约定的 `LcUvDepthToCameraRelativePos` 与 `LcCameraRelativePosToUv` 无 `#ifdef` 数学原语；声明可选语义采样器（`LcPointClampSampler`、`LcLinearClampSampler`、`LcViewMaterialSampler` 等）。
  - 驻留地形与现代世界实体/粒子/天空材质统一 `#include "common/per_view.hlsli"`（地形 `AtlasSizeAndInverse` 移入 `space2`，`mc_atlas.hlsli` 接入 `MipBiasAndDerivativeScale` 修正 DRS 导数）。
- **新增 `common/lc_terrain_vertex.hlsli`**：
  - 一次性冻结纯净物理语义结构 `LcTerrainVertex`（`float3 position`, `float3 geometricNormal`, `float4 tangent`, `float3 pureTintColor`, `float2 uv`, `uint2 rawSkyBlockLight`, `uint materialFlags`，彻底不含假方向光与 CPU 平滑 AO）及 `LcDecodeTerrainVertex(...)`，Stage 1 先承载 `Standard28` 与 `Compact24` 解包。

### 3. C ABI（`LC_ABI_VERSION = 42u`）与 Java 侧改动

- **`native/include/luciora/bridge.h`**：
  - `lc_batch_flags` 新增 `LC_BATCH_PROFILE_PASSES = 4`。
  - `lc_world_frame_flags` 新增 `LC_WORLD_RESET_HISTORY = 8`。
  - `lc_world_frame_desc` 尾部新增 `uint64_t view_id;` 与 `uint64_t view_epoch;`。
  - 新增 `LUCIORA_API lc_status lc_configure_world_renderer(lc_renderer* renderer, const char* id, const char* config_json) LC_NOEXCEPT;`（保留 `lc_set_active_world_renderer` 作为默认空配置便捷入口）。
- **Java 侧（`dev.luciora.bridge` / `dev.luciora.client`）**：
  - `NativeBindings`、`NativeRenderer`、`LucioraGpuDevice` 绑定并暴露 `configureWorldRenderer(String id, String configJson)`，同步更新 `WORLD_FRAME_BYTES` 与 `WorldFrameRecording` 的 `view_id` / `view_epoch` 写入。
  - `LucioraConfig` 新增可选 JSON 对象配置项 `"pipelineSettings"`（默认 `{}`）及系统属性 `-Dluciora.render.pipelineSettings` / `-Dluciora.render.debugView` 覆盖支持。
  - `LevelWorldFeatureScopeMixin` 传入主视图 `viewId = 1`、维度/世界切换 `viewEpoch` 及传送/切视角帧的 `LC_WORLD_RESET_HISTORY`。

---

## 三、三阶段自底向上演进路线图（严禁跨层倒置）

### Stage 1：本次立即执行 —— 纯粹 RDG 管线基座、范式 B 绑定与硬契约收敛（阶段 S1.1～S1.4）

1. **阶段 S1.1：范式 B 语义绑定、解除 `(b0, space0)` 与单附件硬锁、冻结物理 `LcTerrainVertex`**
   - 剥离 `TerrainResidency` 对 `MeshPassResources` 的引用，清退 `frame.hlsli` 并将驻留地形与现代世界材质统一切入扩容版 `common/per_view.hlsli`；
   - 实现 `WorldViewGlobals`、`KernelPassBinder`、`TerrainVertexProfile`、`common/lc_terrain_vertex.hlsli`、动态 `TerrainPassProgram`，解除 `ImmediatePipeline` 单颜色附件硬锁并支持漫反射 `_SRGB` 视图解析，补齐 Native 侧算子、多附件派生与双后端坐标重建单测。
2. **阶段 S1.2：显式管线主干基座、作用域黑板、`ViewHistoryManager` 与三维动态视口**
   - 落地 `WorldBlackboard`、`WorldViewport`（含 `OutputSize → RenderSize` Scissor 比例映射与负 `MipLodBias`）、`ViewHistoryManager`（含大坐标 `int32` 方块差值重投影、`Jittered`/`Unjittered` 矩阵组与闲置淘汰）、`WorldPipelineRegistry` 单活跃实例 + 两级 JSON 配置热更、`DebugViewPass` 及 `FrameAndPasses` GPU 计时；
   - 完成 `TapeCompiler`（`CompiledWorldFrame`）与 `ModularFramePipeline::SetupGraph` 直连 `RDGBuilder` 改造，删除双份预分配 `MeshPassResources` 与 `immediate_pass.cpp` 硬编码剖析。
3. **阶段 S1.3：`luciora:vanilla` 精简迁入新基座并彻底清退旧代码**
   - 实现固定序列编排的 `VanillaWorldRenderer`；
   - 物理删除 `scriptable_renderer.*`、`vanilla_renderer.*`、`test_urp_renderer.*`、`frame_blackboard.*`、`mesh_pass.*`。
4. **阶段 S1.4：`luciora:modern` 最小线性 HDR 骨架落位、ABI 42 对接与全套门禁验收**
   - 实现 `ModernWorldRenderer`（硬件 `_SRGB` 漫反射线性化 + 瞬态 `RGBA16F` HDR + 全几何域 `PerView` 同步投影/抖动 + Render Scale/DRS 视口与 Scissor 映射 + 相机速度 Compute Pass + `ViewHistory` 读写 + Tonemap/sRGB OETF 抖动写 `OutputColor` + `ActiveDepth → OutputDepth` 回写 + `EntityOutline` 与 Tonemap 后 `OutputSize` 锐利 Gizmo 叠画 + `DebugView`），升级 ABI 42 与 Java `LucioraConfig`；
   - 迁移 `NativeWorldPipelineTest` 与 `WorldIntegrationProbe` 至 `luciora:modern`，新增针对“单实例 0 闲置占用、范式 B `TransientParameterSetPool` 跨 Pass 去重、单 Batch 多世界黑板隔离、两级配置热更、大坐标双后端一致性重投影、DRS `< 1.0` Scissor 映射与零贴图重分配、硬件 `_SRGB` 线性采样与 `OutputDepth` 完整性、`DebugView` 下游死 Pass 裁剪”的覆盖测试；
   - **Stage 1 总门禁**：通过 `.clang-format` / `.clang-tidy` / Checkstyle、Windows/Linux 构建、Native C++ 单测、D3D12 & Vulkan `nativeTestDebug`（开启 RHI Validation 零报错）、`tools/validate_visual.py --enforce-gate` 全套原版视觉门禁，以及原地同一存档跑图 benchmark（`tideworn` / `metcalf` / `newisle`）确认 `luciora:vanilla` 帧耗时与显存占用零退化。

### Stage 2：前置必修层 —— RadRay RHI 协同补强与 Native 统一 GPU Scene（在建 G-Buffer / CSM / TAAU 前完成）

1. **阶段 S2.1：上游 RadRay RHI 现代特性补齐**
   - 在 RadRay `GraphicsCommandEncoder`（Vulkan 1.2 `vkCmdDrawIndexedIndirectCount` / D3D12 `ExecuteIndirect` 计数缓冲）补齐 `DrawIndexedIndirectCount` 及校验层/单测；
   - 在 RadRay 绑定布局与着色器反射编译器中补齐有界/无界 Bindless SRV `Texture2D[]` 描述符数组支持，锁定新提交至 `native/radray.lock.json`。
2. **阶段 S2.2：现代无污染区块物理顶点捕获、区块解析点光源提取与 Native 360° 地形驻留**
   - 激活 `luciora:modern` 时在区块编译期直接跳过 `AmbientOcclusionFace` 27 邻格查询，采集无假阴影纯染色、几何法线/切线、精灵 UV 边界/材质标志与 1 字节原始 `sky/blockLight`（离屏洞穴防漏光遮罩），并同步扫描输出区块解析点光源（火把、灯笼、岩浆、发光方块等）；
   - 废除 Java `TerrainResidency.java`，由 Native `GpuWorldScene` 全权接管视距内 360° 全部已编译区块几何池、页碎片整理与解析点光源空间表；依托 `TerrainVertexProfile` 开展 `16B` / `12B` / Programmable Vertex Pulling 多 Pass 带宽对比定型。
3. **阶段 S2.3：动态实体逐肢体速度、`ViewModel` 手部收编、Bindless 合批与 RDG GPU 多视角剔除**
   - 为 `ModelFastTrack` 引入稳定实体/方块实体部件标识，在 Native 维护跨帧 `PrevTransform` 产出精确逐肢体动态物体运动矢量；粒子与天气半透明写入 TAA Reactive Mask；将 `GameRenderer.renderItemInHand` 收编入 `ExecuteWorld` 独立 `ViewModel` 域；
   - 依托 RadRay Bindless `Texture2D[]` 表完成实体与方块实体跨贴图 MDI 合批（消除高频 `bind_calls`）；
   - 在 RDG 图内通过 Compute Pass 基于 `GpuWorldScene` 空间表执行主视角 Two-Phase Hi-Z 遮挡剔除与多级太阳阴影（CSM）视锥剔除，直出 `IndirectArgs + IndirectCount` 缓冲驱动 `DrawIndexedIndirectCount`。

### Stage 3：特性收割层 —— 兼容 LabPBR 1.3 的混合延迟管线与时域超分闭环

- 在已具备干净物理顶点、360° 阴影几何、解析点光源表、全几何统一抖动与精确动态物体速度的 `ModernWorldRenderer` 显式主干上依次接入强类型子模块：
  1. **LabPBR 1.3 材质管线与 `16B/px` 紧凑 `GBuffer`**：支持可选伴随 `_n` / `_s` 贴图（无 PBR 资源包时零开销退化），输出 `Albedo+Flags (RGBA8)`、`OctNormal+Roughness+F0 (RGB10A2/RGBA16F)`、`Emissive+SkyVis+SSS (RGBA8)` 与 `Velocity (RG16F)`；
  2. **`DirectionalShadowModule`（多级 CSM 软阴影）+ `ClusteredLightModule`（Compute 3D 簇解析点光源剔除）+ `DeferredLightingPass`**；
  3. **`HiZModule` + `GtaoModule` / `SsgiModule` / `SsrModule`**（依托 `ViewHistoryManager` 时域降噪与 `skyLight` 离屏洞穴防漏光遮罩）；
  4. **`AtmosphereSkyModule` & 体积云雾 + 半透明 Clustered Forward + `ViewModel` 第一人称手部线性 HDR PBR 着色**；
  5. **`TemporalUpscaleModule`（TAAU + Reactive Mask + 自适应 DRS 目标帧时间闭环）+ `PostProcessModule`（直方图自动曝光、Bloom 链、AgX/ACES 色调映射与抗色带抖动输出）**。
