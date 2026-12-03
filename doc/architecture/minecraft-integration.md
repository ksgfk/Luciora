> - 适用: 修改后端选择、窗口与表面生命周期、地形切点、世界快轨切点与验证入口
> - 权威: 本文记录 MC 26.3 与 Raynium 的接入点
> - 锚点: `src/client/resources/raynium.client.mixins.json`, `src/harness/resources/raynium-harness.mixins.json`, `src/client/java/dev/raynium/client/mixin/backend/RayniumBackendMixin.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuBackend.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuSurfaceBackend.java`, `src/client/java/dev/raynium/client/world/*.java`

# Minecraft 接入

## 生命周期与入口

MC 26.3 的视频设置使用 `Options.preferredGraphicsBackend()` 创建图形 API 循环按钮。`PreferredGraphicsApiMixin` 在原版枚举的 Codec 初始化前按宿主能力追加选项。Windows 提供 Raynium (D3D12) 和 Raynium (Vulkan)，Linux 提供 Raynium (Vulkan)。按钮沿用原版保存和重启提示，选择写入游戏目录 `options.txt` 的 `preferredGraphicsBackend`，值为 `raynium_d3d12` 或 `raynium_vulkan`。

启动时，`RayniumMixinPlugin` 通过与 native 加载器共用的检查确认 JVM 为受支持的 x86-64 宿主、开发 stage 或模组内的清单可解析，且主库、worker 和 DXC 均存在并符合声明大小。检查通过才注册宿主支持的 Raynium 选项。检查未通过时保留原版枚举，从其他机器复制的 Raynium 偏好在 Minecraft 解码选项前映射为原版默认后端，显式强制 Raynium 则报告所选后端和平台原因。菜单检查只读取包内元数据；加载时再校验完整散列。插件在转换游戏类前读取本次选择，启动参数 `--graphicsBackend` 优先。默认、OpenGL 与原版 Vulkan 仅应用选项扩展，候选后端、探测及回退交给 Minecraft。选中 Raynium 时才应用 backend、terrain、world 三组 Mixin，`RayniumBackendMixin` 提供对应的单个 Raynium 后端。`RayniumGpuBackend.loadLibrary()` 读取游戏目录配置和 JVM 覆盖，定位运行库，检查 native access 和构建身份，再用选定的后端及校验开关初始化环境。`createDevice` 建立 runtime、renderer 和 `RayniumGpuDevice`。游戏随后通过后端创建 SDL 窗口。`createSurface` 通过 `SdlNativeSurface` 借用 SDL 窗口属性。Windows 取 HWND，Wayland 取 display 与 surface，X11 借用 SDL 的 Xlib Display 和窗口编号。正常关闭时依次释放表面、设备、窗口和后端库。

核心模组通过 `ShaderManagerMixin` 接入着色器资源重载。核心 Mixin 按子系统分置在 `dev.raynium.client.mixin.{option,backend,terrain,world}`。原版参考入口 `runClientReference`（以及 `tools/benchmark.py` / `tools/validate_visual.py` 的参考模式）仅挂载独立开发/测试模组 `raynium-harness`（`src/harness`），不把核心 `raynium` 放入类路径，并以 `--graphicsBackend VULKAN` 启动原版后端。[构建与测试](../guide/build-test.md)

## 录制与呈现

GUI、画中画、光照图、动画图集与后处理沿用 MC 的 RenderPass、管线、附件和视图。`RayniumGpuDevice` 提供 `FrontendCommandEncoder`，后端在绘制点保存当前管线、窗口区域、绑定、动态偏移与 Push Constant。实体和天空等世界内绘制在下文所述的世界节点中采集。时间戳、跨资源复制和最终上屏随实际调用位置进入批次。

每个 Raynium 命令编码器持有一个 `RayniumRenderPassBackend`，在相继打开的光栅 Pass 间复用录制器及其绑定存储。Pass 关闭时清除已使用的绑定和裁剪状态。地形与实例化入口读取 `FrontendRenderPass.isClosed` 和 `backend`，核对当前 Pass 仍然打开且使用 Raynium 录制器。

`SdlNativeSurface` 在 SDL 主线程检查 iconified、隐藏、最小化、遮挡和实际像素尺寸。窗口不可呈现，或健康设备的交换链暂时无法创建或重建时，`configure` 保留待应用的配置，前端保持未获取状态，离屏工作和读回继续提交。同帧紧随 `configure` 的获取复用这次尝试的结果，下一帧可以重试。恢复呈现或实际像素尺寸变化时，`RayniumGpuSurfaceBackend` 在帧首应用配置或向 Minecraft 报告需要重配。Wayland 首次建链与隐藏后重显时调用 `SDL_SyncWindow`，重新读取像素尺寸，并在交换链配置成功后清除同步请求。SDL 事件处理同时标记同轮隐藏重显及 Wayland 缩放变化。建链或重建失败后立即同步工作线程进度，设备丢失以 `GpuDeviceLossException` 直接传给 Minecraft。

`WindowMixin` 在 `Window.setMode` 和 `Window.close` 入口排空已排队的上屏工作。SDL 窗口事件更新可见性与配置状态。表面后端在调用 `SDL_SyncWindow` 或关闭交换链前也会排空上屏工作。RenderPearl 的逻辑获取状态可以跨多个离屏提交。只有记录上屏 blit 的批次携带 surface，提交时再次检查窗口状态与配置，必要时将跳过呈现标记交给工作线程。主线程按交换链代数接收工作线程发布的恢复状态，设备终态释放前端获取状态。截图和图集导出调用原版 `copyTextureToBuffer`，在复制完成回调中只读映射目标缓冲并读取像素。

## 地形、世界快轨与帧图

编译、索引采用和区块移除切点位于 `mixin/terrain/`，维护驻留数据；`SectionUploadMixin` 与 `UberBufferDrainMixin` 拦截原版地形 98 MiB `StagingBuffer` 写入与冗余排出。`WorldTerrainCollector` 按普通组或 OIT 阶段采集实际图集、lightmap 和有效的覆盖管线绑定，随世界描述符提交。[区块地形渲染](terrain-rendering.md)

MC 26.3 的 `LevelRenderer.render` 在 Raynium 设备上把连续声明的清屏、可选天空和主场景合并为一个 `raynium_world` 节点。三个回调按原顺序执行，共享一次主目标版本更新。如果 Mod 在两阶段的声明之间添加节点，后一阶段建立新的世界节点，Mod 仍可读写前一阶段的版本。轮廓后处理由原版按 `minecraft:entity_outline` 追加到同一张图。[世界节点](../../src/client/java/dev/raynium/client/pipeline/WorldFrameGraph.java)

世界建图时复制本次渲染的最终投影、视图旋转及其转置，保留受伤晃动和传送门变形。相机位置分成整数方块和块内偏移。清屏色沿用本次传入的雾色 RGB，alpha 为零。天空标志同时检查天空请求、相机雾类型、实体效果和维度 skybox。[世界视图](../../src/client/java/dev/raynium/client/pipeline/WorldViewState.java) · [建图入口](../../src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java)

Java 在帧图声明时为每个世界节点固定主目标的 `ResourceHandle`，执行时获取该版本。节点内的显式 `encoder.submit()` 抛出 `IllegalStateException`。外部 Pass 仍使用原版帧图排序，可在节点间提交。选择 `raynium:test_urp` 时，`GameRenderer.useImprovedTransparency()` 为假，主世界只采集经典透明队列。[节点捕获](../../src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java) · [透明模式切点](../../src/client/java/dev/raynium/client/mixin/world/WorldTransparencyMixin.java)

天空、特效、云、天气、边界和叠加层按原版回调标记队列。启用 OIT 时，透明特效、边界、天气、云各有对应的阶段队列。地形回调将各阶段写入同一份世界地形描述符。[世界队列](../../src/client/java/dev/raynium/client/pipeline/WorldRenderQueue.java)

启用 OIT 时，原版声明深度范围、裁剪后范围、两张透射率、累积颜色、云深度和水遮罩深度七个逻辑目标。可选目标按当帧条件发布新版本。MC 完成裁剪与寿命分配后，若某目标的首次获取和最后释放均落在世界节点，世界回调使用轻量视图，由 native RDG 提供本批的纹理存储和所需的初始清屏。存活的外部读写者共享 MC 分配的物理目标及其原有寿命。启用独立的置顶 Gizmo 深度时也适用该规则。[物理归属判定](../../src/client/java/dev/raynium/client/pipeline/WorldFrameGraph.java) · [世界附件](../../src/client/java/dev/raynium/client/pipeline/WorldFrameTarget.java)

主世界实例化切点位于 `mixin/world/`，在 Raynium 后端按原版提交组录制。

- `LevelWorldFeatureScopeMixin` 在 `LevelRenderer.render` 调用 `FeatureRenderDispatcher.prepareFrame` 期间打开 `WorldModelCaptureScope`。这个作用域决定哪些模型绘制组可被接管。
- 天空、主场景、轮廓源、透视和置顶特效使用世界队列。OIT 的三组回调通过 `OitRenderPassProvider` 采集各自绑定。水遮罩几何采集一次，native 在相应位置复用。世界外后处理和 GUI 沿原命令位置执行。[世界阶段入口](../../src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java) · [OIT 阶段](../../src/client/java/dev/raynium/client/mixin/world/OitWorldPassMixin.java) · [世界编排](native-runtime.md#即时绘制与地形)
- `ModelPartCompileMixin` 在同一世代第二次访问 `ModelPart` 时缓存 24 B/顶点局部几何；`ModelManagerReloadMixin` 在模型重载时清理并退役旧常驻网格。叶节点在可见性检查处处理恒等或纯平移快轨，其余节点沿用原版姿态栈与子节点遍历。常驻编译未接管时，原版直接调用带原始整型参数的 `compile`。GC 队列返回空闲句柄，允许重排的组按准备后的材质值查桶，并按顶点页聚集网格 run。组执行结束后解除扩展引用。实例桶只复用实际容量不超过 256 个实例的桶，最多保留 256 个。分组工作数组由渲染线程共享，持续低使用量或模型重载时回收。
- `ModelFeatureRendererMixin`、`RenderTypeGroupMixin` 与 `RenderTypeFeatureRendererMixin` 在满足纯刚体模型提交条件且目标管线存在实例化变体时，将 `ModelPart` 编码为 80 B/实例流，按原版组顺序提交实例批。覆写 `renderToBuffer`/`compile`、贴花、轮廓、自定义消费者及需要原版顶点流的着色器保序回退至 `StagedVertexBuffer`。
- 内置实体实例顶点着色器按默认 JOML 原版展开的逐次舍入顺序计算局部顶点位置，再进行投影。[实体着色器](../../native/shaders/vanilla/entity/entity.hlsli)
- `QuadParticleRenderStateMixin` 与 `QuadParticleFeatureMixin` 为匹配实例化变体的四边形粒子组跳过 CPU 顶点展开，写入 56 B/粒子的四元数实例流。各组在准备时计算图层资格。同一提交批次的 OIT 阶段复用上传，组执行结束时释放紧凑批次、纹理表和外层组列表。非默认状态或需要原版顶点流的着色器回退至原版路径。
- `ShadowFeatureRendererMixin.buildGroup` 在主世界采集范围内检查普通阴影的 `shadow` 伴生变体。启用改进透明度且绘制组提供 OIT 管线集时，深度范围、透射率和累积颜色三个阶段也须各自具备伴生变体。各项均满足时，`ShadowFastTrack` 使用共享单位四边形，每片阴影录入 56 B 实例；任一必需变体缺失时，整组沿用原版 `buildGroup`。[快轨准入](../../src/client/java/dev/raynium/client/mixin/world/ShadowFeatureRendererMixin.java) · [内置程序](shader-pack.md)

核心 `MinecraftFrameMixin`（`mixin/backend/`）在 `Minecraft.renderFrame` 边界记录 JFR `dev.raynium.ClientFrame` 事件。测试驱动 `raynium-harness` 中的 `BenchmarkMinecraftMixin` 与 `VisualValidationMinecraftMixin`（`src/harness`）由 `HarnessMixinPlugin` 按 `-Draynium.benchmark.config` / `-Draynium.validation.config` 条件加载，在世界帧推进基准或视觉采集并通过 `RayniumHarnessBridge` 读取可选核心遥测。测试模式可冻结时间、相机与动画并采集实际选用的管线；管线身份、视觉证据与离线产物通过覆盖率脚本关联。[Minecraft 渲染流程](minecraft-rendering.md)
