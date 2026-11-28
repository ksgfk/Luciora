> - 适用: 修改后端选择、窗口与表面生命周期、地形切点、世界快轨切点与验证入口
> - 权威: 本文记录 MC 26.3 与 Raynium 的接入点
> - 锚点: `src/client/resources/raynium.client.mixins.json`, `src/harness/resources/raynium-harness.mixins.json`, `src/client/java/dev/raynium/client/mixin/backend/RayniumBackendMixin.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuBackend.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuSurfaceBackend.java`, `src/client/java/dev/raynium/client/world/*.java`

# Minecraft 接入

## 生命周期与入口

`Minecraft` 构造时，`RayniumBackendMixin` 将候选后端替换为一个 `RayniumGpuBackend`，并跳过原版 Vulkan 可用性探测。`RayniumGpuBackend.loadLibrary()` 读取游戏目录配置和 JVM 覆盖，定位 DLL，检查 native access 和构建身份，再用选定的后端及校验开关初始化环境。`createDevice` 建立 runtime、renderer 和 `RayniumGpuDevice`。游戏随后通过后端创建 SDL 窗口。`createSurface` 取得窗口的 HWND，首次 `configure` 创建 native 交换链。正常关闭时依次释放表面、设备、窗口和后端库。

核心模组 `raynium` 的 Fabric 客户端入口注册着色器资源重载监听器，Raynium 设备在重载应用阶段挂载本轮生效的包。核心 Mixin 按子系统分置在 `dev.raynium.client.mixin.{backend,terrain,world}`。原版参考入口 `runClientReference`（以及 `tools/benchmark.py` / `tools/validate_visual.py` 的参考模式）仅挂载独立开发/测试模组 `raynium-harness`（`src/harness`），不把核心 `raynium` 放入类路径，并以 `--graphicsBackend VULKAN` 启动原版后端。[构建与测试](../guide/build-test.md)

## 录制与呈现

MC 的实体、天空、GUI、画中画、光照图、动画图集与后处理继续使用自己的 RenderPass、管线、附件和视图。`RayniumGpuDevice` 提供 `FrontendCommandEncoder`，后端在绘制点保存当前管线、窗口区域、绑定、动态偏移与 Push Constant。时间戳、跨资源复制和最终上屏随实际调用位置进入批次。

每个 Raynium 命令编码器持有一个 `RayniumRenderPassBackend`，在相继打开的光栅 Pass 间复用录制器及其绑定存储。Pass 关闭时清除已使用的绑定和裁剪状态。地形与实例化入口读取 `FrontendRenderPass.isClosed` 和 `backend`，核对当前 Pass 仍然打开且使用 Raynium 录制器。

`acquireNextTexture` 的前端获取状态可以跨多个离屏提交。只有记录上屏 blit 的批次携带 surface。主线程轮询工作线程发布的进度，按交换链代数保存需要重建的状态。后续 configure 排空在途呈现并重建交换链。终态通过共用路径释放前端获取状态。截图和图集导出调用原版 `copyTextureToBuffer`，在复制完成回调中只读映射目标缓冲并读取像素。

## 地形、世界快轨与帧事件

编译、索引采用和区块移除切点位于 `mixin/terrain/`，维护驻留数据；`SectionUploadMixin` 与 `UberBufferDrainMixin` 拦截原版地形 98 MiB `StagingBuffer` 写入与冗余排出，`LevelTerrainHookMixin` 在 `LevelRenderer.prepareChunkRenders[Indirect]` 入口完成视图准备并短路原版扫描。`ChunkSectionsViewOwnerMixin` 将已采集的视图交给 `WorldTerrainCollector`，按普通组或 OIT 阶段在当前 Pass 记录实际图集、lightmap 和采样输入。随后游戏可继续在同一组附件绘制即时几何。[区块地形渲染](terrain-rendering.md)

MC 26.3 的 `LevelRenderer.render` 在 Raynium 设备上把连续声明的清屏、可选天空和主场景合并为一个 `raynium_world` 节点。三个回调按原顺序执行，共享一次主目标版本更新。如果 Mod 在两阶段的声明之间添加节点，后一阶段建立新的世界节点，Mod 仍可读写前一阶段的版本。轮廓后处理由原版按 `minecraft:entity_outline` 追加到同一张图。[世界节点](../../src/client/java/dev/raynium/client/pipeline/WorldFrameGraph.java)

世界建图时复制本次渲染的最终投影、视图旋转及其转置，保留受伤晃动和传送门变形。相机位置分成整数方块和块内偏移。清屏色沿用本次传入的雾色 RGB，alpha 为零。天空标志同时检查天空请求、相机雾类型、实体效果和维度 skybox。[世界视图](../../src/client/java/dev/raynium/client/pipeline/WorldViewState.java) · [建图入口](../../src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java)

世界管线的所有 Draw Pass 都请求 `raynium:urp_*` 时，专用世界帧图省略普通外部 Pass。附属 Mod 可用 `WorldPipelines.addFramePass(graph, rendererId, name)` 加入对应管线。被省略的写入返回传入的资源版本，保留节点之间的显式依赖在执行前解析。原版轮廓链仍由世界调用点添加。[隔离帧图](../../src/client/java/dev/raynium/client/pipeline/IsolatedWorldGraph.java)

天空、地形、特效、云、天气、边界和叠加层按原版回调标记队列。OIT 的地形、透明特效、边界、天气、云按阶段取得独立队列值，扩展 Pass 可通过 `FilteringSettings` 的闭区间选择。[世界队列](../../src/client/java/dev/raynium/client/pipeline/WorldRenderQueue.java)

启用 OIT 时，原版声明深度范围、裁剪后范围、两张透射率、累积颜色、云深度和水遮罩深度七个逻辑目标。可选目标按当帧条件发布新版本。MC 完成裁剪与寿命分配后，若某目标的首次获取和最后释放均落在世界节点，世界回调通过轻量视图录制命令，由 native RDG 提供本批的纹理存储。存活的外部读写者共享 MC 分配的物理目标及其原有寿命。启用独立的置顶 Gizmo 深度时也适用该规则。[物理归属判定](../../src/client/java/dev/raynium/client/pipeline/WorldFrameGraph.java) · [世界附件](../../src/client/java/dev/raynium/client/pipeline/WorldFrameTarget.java)

主世界实例化切点位于 `mixin/world/`，在 Raynium 后端按原版提交组录制。

- `LevelWorldFeatureScopeMixin` 在 `LevelRenderer.render` 调用 `FeatureRenderDispatcher.prepareFrame` 期间打开 `WorldModelCaptureScope`。这个作用域决定哪些模型绘制组可被接管。
- 天空、主场景几何、轮廓源几何、透视与置顶特效的光栅 Pass 通过世界绘制流执行。在 `LevelRenderer.executeOit` 内，地形、云与普通特效通过 `OitRenderPassProvider` 打开的三个阶段也录入世界流，各阶段保留 MC 的附件、默认 Uniform 与回调顺序。深度裁剪、OIT 合成、深度整合、世界外后处理和 GUI 使用原有命令位置。[世界阶段入口](../../src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java) · [OIT 阶段](../../src/client/java/dev/raynium/client/mixin/world/OitWorldPassMixin.java) · [世界绘制与重放](native-runtime.md#即时绘制与地形)
- `ModelPartCompileMixin` 在同一世代第二次访问 `ModelPart` 时缓存 24 B/顶点局部几何；`ModelManagerReloadMixin` 在模型重载时清理并退役旧常驻网格。叶节点在可见性检查处处理恒等或纯平移快轨，其余节点沿用原版姿态栈与子节点遍历。常驻编译未接管时，原版直接调用带原始整型参数的 `compile`。GC 队列返回空闲句柄，允许重排的组按准备后的材质值查桶，并按顶点页聚集网格 run。组执行结束后解除扩展引用。实例桶只复用实际容量不超过 256 个实例的桶，最多保留 256 个。分组工作数组由渲染线程共享，持续低使用量或模型重载时回收。
- `ModelFeatureRendererMixin`、`RenderTypeGroupMixin` 与 `RenderTypeFeatureRendererMixin` 在满足纯刚体模型提交条件且目标管线存在内置伴生实例化变体时，将 `ModelPart` 提交编码为 80 B/实例流并按原版组顺序发出 Opcode 16；遇到覆写 `renderToBuffer`/`compile`、贴花/轮廓/自定义消费者或资源包着色器覆盖时无缝保序回退原版 `StagedVertexBuffer`。
- `QuadParticleRenderStateMixin` 与 `QuadParticleFeatureMixin` 为匹配内置粒子实例化变体的四边形粒子组跳过 CPU 顶点展开，写入 56 B/粒子四元数实例流并经 Opcode 16 合批绘制；各组在准备时计算图层资格。执行时将原版 float/int 数组写入当前命令带。同一命令带的 OIT 阶段复用上传，切换命令带后重传。组执行结束时释放紧凑批次、纹理表和外层组列表。非默认状态或着色器覆盖自动回退原版路径。
- `ShadowFeatureRendererMixin.buildGroup` 在主世界采集范围内检查普通阴影的 `shadow` 伴生变体。启用改进透明度且绘制组提供 OIT 管线集时，深度范围、透射率和累积颜色三个阶段也须各自具备伴生变体。各项均满足时，`ShadowFastTrack` 使用共享单位四边形，每片阴影录入 56 B 实例；任一必需变体缺失时，整组沿用原版 `buildGroup`。[快轨准入](../../src/client/java/dev/raynium/client/mixin/world/ShadowFeatureRendererMixin.java) · [内置程序](shader-pack.md)

核心 `MinecraftFrameMixin`（`mixin/backend/`）在 `Minecraft.renderFrame` 边界记录 JFR `dev.raynium.ClientFrame` 事件。测试驱动 `raynium-harness` 中的 `BenchmarkMinecraftMixin` 与 `VisualValidationMinecraftMixin`（`src/harness`）由 `HarnessMixinPlugin` 按 `-Draynium.benchmark.config` / `-Draynium.validation.config` 条件加载，在世界帧推进基准或视觉采集并通过 `RayniumHarnessBridge` 读取可选核心遥测。测试模式可冻结时间、相机与动画并采集实际选用的管线；管线身份、视觉证据与离线产物通过覆盖率脚本关联。[Minecraft 渲染流程](minecraft-rendering.md)
