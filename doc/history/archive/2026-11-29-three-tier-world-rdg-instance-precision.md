> - 适用: 回查三层世界渲染的特殊实体夹具、实例顶点精度和真实游戏探针
> - 权威: 记录 2026-11-29 未提交工作树上的实施、隔离实验与双后端正式采样
> - 锚点: `tools/validation/vanilla-specials.json`, `src/harness/java/dev/raynium/harness/validation/VisualValidation.java`, `native/shaders/vanilla/entity/entity.hlsli`, `src/test/java/dev/raynium/worldprobe/WorldIntegrationProbe.java`

# 三层世界渲染特殊实体与实例顶点精度复查

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上执行。验收门槛沿用[三层世界渲染与 Native 模块化计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md)，前一轮结果见[镂空地形顺序复查](2026-11-29-three-tier-world-rdg-cutout-order.md)。当前仍有图像超出 S5 门槛。

## 特殊实体参考与实例化对照

旧夹具下，两次独立原版 Vulkan 采集的罕见材质场景相差 130 个超阈值像素。对照关闭夹具粒子后，双后端与原版的主要差分仍然存在。读取 `LevelRenderer.submitFeatures` 的实际输入，确认守卫者尾摆和尖刺状态及幻翼振翅相位在各进程间有变化。冻结世界中的 `/kill` 还让上一场实体的死亡动画进入下一场。修正后，夹具在场景命令前直接移除已加载的非玩家实体，在提取阶段固定守卫者和幻翼姿态，并通过召唤 NBT 固定幻翼火焰。原有粒子及特殊材质场景继续采集。证据见 `build/s3-specials-particle-control.log` 和 `build/s3-specials-inputs-comparison.log`。

固定实体输入后，两次原版采集的经典龙死亡场景仍有 219 个像素差异，集中在折跃门光束和死亡光线的重叠处。罕见材质中的狼盔甲区域也出现 17 个超阈值像素。特殊实体配置启用 `stableFeatureBatches`，按插入顺序遍历原版 `SimpleFeatureRenderPhase` 的批次键。此后两次独立原版采集的 9 张图都逐像素一致。证据见 `build/s3-specials-fire-pixels.log`、`build/s3-fixed-specials-fire-repeat.log` 和 `build/s3-fixed-specials-batches-repeat.log`。

隔离实验强制实体使用即时几何时，D3D12 的两张罕见材质和两张闪电场景达标，Vulkan 的受伤叠加场景也达标。实体实例顶点着色器改用 `precise` 计算，按默认 JOML 展开时相同的顺序执行乘法和逐次加法。离线包复现即时路径的改善，随后用正式默认包复采，D3D12 和 Vulkan 的特殊实体组各有 4/9 张达标。剩余 D3D12 的 5 张每张有 2 至 3 个超阈值像素，Vulkan 的 5 张每张有 1 个。证据见 `build/s3-specials-immediate-control.log`、`build/s3-model-transform-control.log` 和[实体实例化说明](../../architecture/minecraft-integration.md)。

## 真实游戏与正式像素矩阵

在真实 `LevelRenderer` 探针中经原版提交器依次加入刚体实例、带 UV 映射的即时回退、阴影实例和刚体实例，并核对经典透明队列中的实际录制顺序。测试船在切换至 OIT 时放置。两后端均通过新增顺序检查、默认资源冷启动零编译、三个云层 OIT 阶段、船体水遮罩、七个帧局部目标、外部 Pass、`test_urp` 深度叠加和 GLSL 热重载检查。证据见 `build/s3-precise-model-world-probe-retry.log` 和 `build/verification/world-probe-kvsya591/`。

正式默认包重新采集 11 组、每后端 86 场截图及 37 张声明导出图。特殊实体组使用新夹具的独立原版参考，其余组复用场景配置一致的原版参考。各组参考来源随矩阵保存。

| 后端 | 最大通道误差不超过 2 的图像 | 超阈值图像 |
| --- | ---: | ---: |
| D3D12 | 112/123 | 11 |
| Vulkan | 115/123 | 8 |

D3D12 两张正式线框图分别有 55,029 和 54,971 个超阈值像素。两张世界边界图各有 73 个，苦力怕后处理有 112 个，首张全景导出有 1 个。Vulkan 两张正式线框图分别有 200 和 207 个。该后端的调试碰撞箱图另有 3 个红白线交叠像素，在此轮以前的一个独立采集中也出现过。证据见 `build/validation/s3-precise-model-official/` 和 `build/s3-precise-model-visual-summary.log`。

隔离线框测试重采三场参考。Vulkan 经典线框在直接和间接提交中均有 139 个超阈值像素。原版 GLSL 资源包覆盖将经典和 OIT 线框分别降到 22 和 33 个。叠加实心 quad 原序的诊断类后，经典线框降到 7 个，OIT 线框有 84 个。单独改变投影矩阵乘法结合顺序或图集采样算式仍保留差异。上述诊断使用独立资源包或类路径。证据见 `build/s3-wire-order-control.log`、`build/s3-wire-shader-control.log`、`build/s3-wire-resident-control.log` 和 `build/s3-wire-combined-control.log`。

## 构建、测试与原存档基准

110 项 Java 单测和 15 项 Python 单测通过。Debug、Release 各自通过 34 项 CTest、167 项原生 JUnit 和 30 项 Vulkan surface 用例。正式默认包与 Windows x64 发行 JAR 校验通过。证据见 `build/s3-precise-model-package.log` 和 `build/s3-precise-model-native-tests.log`。

两后端原地打开 `tools/benchmarks/tideworn-stress.json` 指定的 Tideworn v4.1 原存档，预热前应用同一组天气与昼夜命令。各运行 60 秒预热及 240 秒采样，1920×1080、视距 32、模拟距离 8，关闭 Tracy、JFR 和驱动校验。

| 后端 | 预热后 CSV 批次 | 线性溢出调用总数 | 帧间隔中位数 |
| --- | ---: | ---: | ---: |
| D3D12 | 182,971 | 0 | 1.2255 ms |
| Vulkan | 171,215 | 0 | 1.3174 ms |

两场采样的每批线性溢出均为零。证据见 `build/s3-precise-model-bench.log`、`build/benchmarks/s3-full/tideworn-d3d12/20261129-061640-185749/` 和 `build/benchmarks/s3-full/tideworn-vulkan/20261129-062203-029968/`。
