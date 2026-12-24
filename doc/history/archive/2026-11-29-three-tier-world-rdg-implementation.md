> - 适用: 回查 ABI 31 三层世界渲染、Native 模块化及双后端验证
> - 权威: 记录 2026-11-29 未提交工作树的实施和实测。现行契约见架构与指南
> - 锚点: `native/include/raynium/bridge.h`, `native/src/pipeline/`, `src/client/java/dev/raynium/client/pipeline/`, `tools/test_world_integration.py`, `tools/validation/vanilla-*.json`, `tools/benchmarks/tideworn-stress.json`

# 三层世界渲染与 Native 模块化实施记录

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上实施与验证。验证使用 D3D12 和 Vulkan。来源为本次未提交工作树及[三层世界渲染实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md)。RadRay 精确版本见 `native/radray.lock.json`。日志、图像、差分和 CSV 保存在本机忽略目录 `build/`。

## 实施

- ABI 31 删除 v1 资源与旧世界注册接口。`native/include/raynium` 与 `native/src` 使用 `abi`、`session`、`shader`、`tape`、`scene`、`pipeline` 六个子域。
- Java 的世界外命令沿命令带录制，真实世界节点在实际执行位置写入 `ExecuteWorld`。驻留地形、刚体、阴影与粒子采用结构化描述。动态绘制由 `WorldDrawCollector` 采集。`VanillaRenderer` 在 C++ 编排经典透明和 OIT；`TestUrpRenderer` 选择原版 `urp_forward` 伴生材质，并在主深度上合成 `CUSTOM` 动态几何。材质标签的驻留表随原生着色器库持有，世界筛选由 `pipeline` 执行。
- 外部 Pass 在天空与主世界之间提交时，地形视图在消费它的当前批次首次准备。世界节点捕获当前主目标版本；共享透射率使用真实纹理，无消费者的目标使用帧局部描述符。
- 模组包附带完整 RadRay `shaderlib`。HLSL 统一使用 `<core/platform.hlsli>`，GLSL 转译覆盖 `std430 mat2` 步长。烧制默认包时保留末地传送门旋转角的单精度舍入，D3D12 使用预计算值。隔离着色器实验把 `materials-classic` 的超阈值像素由 429 降到 0，正式默认包复测达到同一结果。
- 工作线程按帧槽退役管线，按全部附件格式解析 PSO。命令与准备数组由 renderer 的 PMR 池提供内存，由帧槽管理寿命。多个几何页的更新共享一次暂存源和复制 Pass。未对齐的 GPU 纹理传输合并逐行拷贝。无写入的持久采样纹理保留物理视图和帧槽引用。诊断构建记录了启动时的逐行建图和跑图期间 RDG 准备缓冲屏障、颜色附件时的线性扩容。

## 验证

Debug 和 Release 各通过 34 项 CTest、167 项原生 JUnit 和 30 项 Vulkan 表面测试。另有 109 项 Java 单测及 15 项 Python 工具测试通过。构建及验包通过，包括离线重编默认 v2 包、检查 JAR 原生载荷与 `shaderlib`。检查结果见 `build/s3-native-ctest-debug-final.log`、`build/s3-native-ctest-release-final.log`、`build/s3-native-gates-after-geometry.log`、`build/s3-final-package.log`、`build/s3-final-python-tests.log`。

两个后端的真实 `LevelRenderer` 探针均通过。默认启动的 `shaderc`、SPIRV-Cross、DXC 调用数为 0，`dxcompiler.dll` 未加载。探针核对经典透明、船体水遮罩、云的三个 OIT 阶段和七个同时使用帧局部存储的 OIT 目标。外部 Pass 包含清理前写入、天空与主世界之间显式提交并替换主目标、主世界后读取共享透射率。`test_urp` 的 `CUSTOM` 叠加通过主深度像素读回，地形逻辑 `drawIds` 和 OIT 合成着色器经 GLSL 热重载后生效。独立阴影来源探针在双后端验证了 v2 覆盖的切换和恢复。证据见 `build/s3-world-probe-latest.log`、`build/s3-shader-origins-latest.log`。

### 图像回归

原版 Vulkan 参考、D3D12、Vulkan 均采集 11 组、86 场截图和 37 张声明导出图。补采实体变体、特殊实体及 D3D12 字体场景。采集通过驱动校验和图像解码检查。

| 后端 | 误差不超过 2 的图像 | 超阈值图像 | 经典线框超阈值像素 | OIT 线框超阈值像素 |
| --- | ---: | ---: | ---: | ---: |
| D3D12 | 106/123 | 17 | 54,971 | 55,033 |
| Vulkan | 107/123 | 16 | 209 | 132 |

船体水遮罩、普通世界和 D3D12 末地传送门专项均满足门槛。其余差异见 `build/s3-visual-summary-merged.log`。两个 Raynium 后端在 `pause-blur` 偏离原版参考的 69 个像素完全重合，两个后端之间全图误差不超过 2。先前专用渲染线程矩阵的 Vulkan 截图也在同样 69 个像素超阈值，其 D3D12 经典和 OIT 线框当时各有 55,124 个超阈值像素。旧矩阵的夹具与本次有差别。特殊实体夹具已禁止自然刷新和掉落物，并固定物品栏及附魔台书本状态。复测的特殊实体仍有超阈值像素。图像和逐图差分见 `build/validation/s3-final-matrix/`、`build/validation/s3-final-retries/`、`build/validation/s3-fonts-isolated/` 和 `build/validation/dedicated-render-thread/clock-matrix/current/`。

使用同一夹具和配置另起原版 Vulkan 进程。两次原版采样中，`pause-blur` 有 69 个像素超阈值，第二次参考和两个 Raynium 后端的误差均不超过 2。两次原版采样的 9 个特殊实体场景中有 8 个出现超阈值像素，每场 56 至 357 个。`debug-hitboxes` 和 `title-panorama` 分别有 3 和 55 个超阈值像素。特效组的全部图像在原版重复采样中达到门槛，其中 Raynium D3D12 的 `post-creeper` 仍有 112 个超阈值像素。本记录的通过数仍使用各组正式对照。重复参考数据见 `build/s3-repeat-reference.log` 和 `build/validation/s3-repeat-reference/`。

隔离 RadRay 构建确认 RTX 4080 支持 `D3D12_LINE_RASTERIZATION_MODE_QUADRILATERAL_NARROW`，并成功用它创建线框 PSO。独立经典线框测试剩 134 个超阈值像素，普通世界为 0。该实验使用独立 checkout 和暂存载荷。证据见 `build/s3-wire-capture.log` 和 `build/validation/s3-narrow-wire/d3d12/differences/report.json`。

### 原存档跑图

以 `tools/benchmarks/tideworn-stress.json` 为两后端共用配置。Tideworn v4.1 通过目录联接原地打开。预热前执行同一组 `commands` 固定晴天和主世界正午。分辨率 1920×1080，视距 32，模拟距离 8，预热 60 秒，路线 240 秒，关闭 Tracy、JFR 和驱动校验。

| 后端 | 预热后 CSV 批次 | 溢出批次 | 线性溢出调用总数 |
| --- | ---: | ---: | ---: |
| D3D12 | 202,363 | 0 | 0 |
| Vulkan | 186,131 | 0 | 0 |

D3D12 与 Vulkan 的 `frame-slot-memory.csv` 分别在 `build/benchmarks/s3-full/tideworn-d3d12/20261129-040300-577567/` 和 `build/benchmarks/s3-full/tideworn-vulkan/20261129-040823-536333/`。同一路线在合并跨页上传前的 D3D12 采样有 4 个扩容批次，合并后的两场满足 `linearOverflowCallsPerBatch == 0`。CSV 计数覆盖 RadRay 帧槽线性缓冲。renderer 的计划 PMR 池独立复用。

## 验收状态

S1–S4 的构建、测试与真实游戏探针通过。S5 的原存档内存检查和文档校验通过。S5 的全量视觉门槛未达到。隔离线框实验验证了 D3D12 栅格化模式的影响，正式载荷仍使用原锁定的干净 RadRay。两次独立原版采样证实部分画面存在基线差异，当前记录保留了全部候选图、正式对照和单独诊断。
