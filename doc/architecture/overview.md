> - 适用: 定位 Raynium 的游戏入口、命令录制与 native 帧调度
> - 权威: 本文维护当前实现地图与文档索引
> - 锚点: `src/client/resources/raynium.client.mixins.json`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuDevice.java`, `src/client/java/dev/raynium/client/world/*.java`, `src/client/java/dev/raynium/client/config/RayniumConfig.java`, `src/client/java/dev/raynium/diagnostics/RayniumTelemetry.java`, `src/harness/resources/fabric.mod.json`, `native/src/session/modular_frame_pipeline.cpp`, `native/src/scene/world_features.cpp`, `native/radray.lock.json`

# Raynium 架构地图

MC 26.3 负责窗口生命周期、世界更新、帧图和资源管理。Raynium 向 RenderPearl 提供 Windows x86-64 的 D3D12、Vulkan 后端和 Linux x86-64 的 Vulkan 后端，将世界节点交给 C++ 编排渲染图。着色器编译与 SPIR-V 导入由独立 RadRay worker 执行。默认资源支持驻留区块和符合准入条件的刚体模型、四边形粒子及实体阴影的实例化绘制。

| 从哪里开始 | 数据流与职责 |
| --- | --- |
| `RayniumConfig`、`RayniumBackendMixin`、`RayniumGpuBackend` | 视频设置保存下次启动的后端，仅选择 Raynium 时加载渲染 Mixin。Raynium 在加载后端时读取配置并初始化环境，随后创建设备和 renderer。原版参考入口仅加载测试模组并优先选择 Vulkan。 |
| `RayniumGpuDevice`、`RayniumWindowSurface`、`RayniumPrograms`、`BuiltinShaderPack` | 从实际设备取得能力，窗口壳采样 SDL 尺寸与可见性。后台准备着色器及内置伴生实例化变体，在设备线程注册每条管线的固定状态。 |
| `FrontendCommandEncoder`、`FrontendRenderPass` | 原版校验和整理绑定。后端将即时绘制、纹理操作、时间戳、世界锚点与上屏写入命令带。驻留地形、常驻实例和动态世界几何通过同批次的结构化描述符提交。 |
| `RetainedTerrain`、`TerrainFeature` | 拦截原版地形暂存写入与二次准备。世界帧描述符持有地形视图，供 C++ 各阶段按页直接或间接绘制。 |
| `WorldDrawCollector`、`VanillaRenderer`、`TestUrpRenderer` | Java 按队列采集世界绘制和附件引用。内置 C++ 渲染器编排世界 RDG，世界外命令带在同一个图中执行。 |
| `RetainedModelManager`、`ModelFastTrack`、`ParticleFastTrack`、`ShadowFastTrack`、`world_features` | 在主世界准备绘制组时检查模型、粒子和阴影的管线来源及伴生变体，执行合格组时录入实例数据。使用改进透明度的阴影组还检查三个 OIT 阶段。[Minecraft 接入](minecraft-integration.md) |
| `RayniumTelemetry`、`ClientFrameEvent`、`TerrainFrameEvent` | 位于 `dev.raynium.diagnostics` 的底层观测设施，承载 JFR 帧事件和零分配遥测回调，供核心层无耦合上报给可选测试驱动。 |
| `RenderChannel`、`TapeCompiler`、`ModularFramePipeline` | 双槽批次默认在渲染线程消费，也支持内联执行。预编译后交给 RadRay 帧图与 `SurfacePresenter`，按 GPU 票据发布读回。 |
| `HarnessClient`、`VisualValidation`、`BenchmarkSession`（`src/harness`） | 独立开发/测试模组通过 `RayniumHarnessBridge` 可选对接核心，在原版或 Raynium 后端采集截图和性能数据。Python 驱动比较各次运行的截图。 |

## 文档索引

| 主题 | 权威入口 |
| --- | --- |
| native 设备会话、所有权、关闭及能力边界 | [Native runtime](native-runtime.md) |
| shader pack、离线编译与资源来源 | [Shader pack](shader-pack.md) |
| 当前 C ABI、FFM、payload 与加载 | [互操作与加载](interop.md) |
| 完整地形数据、纹理上传与绘制 | [地形渲染](terrain-rendering.md) |
| Fabric 生命周期和当前 MC 接入范围 | [Minecraft 接入](minecraft-integration.md) |
| MC 26.3 原版渲染、纹理 API 与源码节点 | [Minecraft 渲染流程](minecraft-rendering.md) |
| 模块分层、配置命名与 Java/C++ 编码规范 | [编码与工程规范](../guide/conventions.md) |
| 依赖、构建、测试、启动、stage 和分发 | [构建与测试](../guide/build-test.md) |
| 工具链、IDEA 与 MC 源码生成 | [开发环境](../guide/dev-environment.md) |
| 文档归属、事实边界、引用和历史规则 | [文档维护](../guide/documentation.md) |
| 历史计划、开发验证与采样记录 | [历史索引](../history/README.md) |
| 项目文档维护流程 | [raynium-doc](../../.agents/skills/raynium-doc/SKILL.md) |
