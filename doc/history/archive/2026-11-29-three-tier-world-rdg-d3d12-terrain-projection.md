> - 适用: 回查三层世界渲染 D3D12 的地形投影修正与线框深度、图集坐标对照
> - 权威: 2026-11-29 未提交工作树的发行包复核与隔离实验记录，验收标准以实施计划为准
> - 锚点: `native/shaders/common/mc_terrain_transform.hlsli`, `native/shaders/terrain_common.hlsli`, `native/shaders/vanilla/terrain/minecraft.hlsli`, `tools/validation/vanilla-effects.json`, `tools/validation/vanilla-scenes.json`, `native/radray.lock.json`

# 三层世界渲染 D3D12 地形投影与线框读回

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上复查。起点为 D3D12 118/123、Vulkan 123/123 的正式矩阵。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [上轮光束与线框对照](2026-11-29-three-tier-world-rdg-d3d12-conservative-wire.md)

## 地形投影

在隔离包中比较先组合矩阵再成对求和、逐矩阵成对求和、先计算相机相对原点和逐矩阵显式乘加。先组合矩阵和先计算相机相对原点两种对照均保留 `world-border-oit` 的 1 个超阈值像素。逐矩阵成对求和使 `materials-classic` 及两张世界边界图达标，但 `post-creeper` 新增 32 个超阈值像素，最大通道误差为 16。仅在即时镂空变体使用成对求和时，`materials-classic` 的原差分点消失，该图另有 110 个超阈值像素，最大通道误差为 29。证据见 `build/s3-terrain-paired-border.log`、`build/s3-terrain-paired-specials.log`、`build/s3-terrain-paired-effects.log` 和 `build/s3-terrain-paired-material-repeat.log`。

逐矩阵显式乘加的隔离包通过特效、特殊场景和水体遮罩配置的全部 43 张图，包含 31 张场景图和 12 张导出图。`world-border`、`world-border-oit`、`materials-classic` 的最大通道误差依次为 0、1、1，超阈值像素均为零。`post-creeper` 逐像素一致。证据见 `build/s3-terrain-fused-effects.log`、`build/s3-terrain-fused-specials.log` 和 `build/s3-terrain-paired-border.log`。

正式驻留与即时地形顶点着色器共用该乘加函数。Release JAR、构建资源路径和源资源路径的默认包字节一致。828 个发布阶段只有 21 个 D3D12 地形顶点阶段改变，与隔离包的阶段字节一致。Vulkan 阶段、管线布局和 DXC 伴生 DLL 字节相同。Native DLL 差异限于构建标识与 PE 时间戳。110 项 Java 测试、默认包和 Release JAR 校验通过。证据见 `build/s3-terrain-projection-release-build.log` 和 `build/s3-terrain-projection-stage-identity.log`。[地形着色器](../../architecture/terrain-rendering.md#绘制与-oit)

## 保守光栅线框读回

沿用上一轮的保守光栅、端点和矩形角量化、显式导数隔离原型。两端各完成全世界组采集，经典与 OIT 线框均复现 637 个区块列与 308 个可见区段。逐图分别导出固定颜色的覆盖掩码、片元深度浮点位模式低 24 位和 12 位量化图集坐标。两张线框得到相同计数。

Vulkan 和 D3D12 分别标记 199,813 和 200,063 个像素。覆盖掩码相差 316 个像素，Vulkan 独有 33 个，D3D12 独有 283 个。原型每张 3,304 个颜色超差中，2,986 个位于共同覆盖处，312 个位于单侧覆盖处，6 个两端均无标记。

在 2,986 个共同覆盖的颜色超差处，2,686 个位置的深度低 24 位循环差值绝对值不超过 2，其中 2,374 个位置至少一个图集坐标分量相差超过 8 个量化单位。以 Vulkan 减 D3D12 计算，2,463 个颜色超差处的深度低位差值为 −1。深度探针只读回位模式的低 24 位。证据见 `build/s3-wire-layer-probes.log`、`build/s3-wire-layer-analysis.log` 和 `build/s3-wire-layer-correlation.log`。

在颜色达标的共同覆盖处也有 78,634 个位置读到深度低位差值 −1。对于颜色超差且深度低位差值为 −1 的位置，最常见的图集坐标差为 `(−32, 0)` 或 `(+32, 0)`，共 1,513 个。在捕获的 2048×2048 图集上，这约为横向 16 texel。这个对照支持继续区分深度并列时的片元选择与同一片元的插值误差。证据见 `build/s3-wire-layer-depth-clusters.log`。

## 正式复采

新 Release 重新采集全部 11 组 D3D12 配置。依据布局和字节码对照，Vulkan 沿用此前的受控采集，两者均与同一组原版参考图比较。对 86 张场景图和 37 张声明导出图逐图复算，检查 33 份采集日志，无 GPU 校验或解码错误。证据见 `build/validation/s3-terrain-projection-official/matrix.json`、`build/s3-terrain-projection-official.log` 和 `build/s3-terrain-projection-formal-audit.log`。

| 后端 | 达标图像 | 未达标图像 |
| --- | ---: | --- |
| D3D12 | 121/123 | `wireframe-classic` 和 `wireframe-oit` 各 54,847 个超阈值像素，最大通道误差均为 253 |
| Vulkan | 123/123 | 0 |

与上一发行包相比，每张 D3D12 线框图有 15 个像素恢复到阈值内，12 个像素新增超差。正式矩阵使用锁定的 RadRay。证据见 `build/s3-terrain-projection-wire-delta.log`。

窄四边形线的隔离 Native 构建用新地形包重采世界组。经典与 OIT 线框仍为 637 个区块列和 308 个可见区段，分别有 9 和 77 个超阈值像素，最大通道误差分别为 80 和 199。其余 8 张世界组截图均达标。证据见 `build/s3-terrain-projection-narrow-wire.log`。

双后端真实 `LevelRenderer` 探针均通过。检查覆盖经典透明交错顺序、OIT 三阶段云和船内水体遮罩、7 个局部 OIT 目标、外部 OIT 消费者、主目标替换、`test_urp` 深度叠加和 GLSL 地形及 OIT 合成覆盖。证据见 `build/s3-terrain-projection-world-probe.log`。

## 发行包地形投影下的保守光栅对照

以新地形包为底，逐项改变隔离线框的插值运算。每个隔离包仅替换驻留实心地形的两个 DXIL 阶段。两张线框在各对照中均为 637 个区块列和 308 个可见区段，各行的统计对两张图相同。

| 插值变体 | 每张线框超阈值像素 | 最大通道误差 |
| --- | ---: | ---: |
| 单精度基线 | 3,362 | 252 |
| 单精度显式加权求和 | 5,827 | 252 |
| 深度位模式最低位置零 | 1,926 | 252 |
| 图集插值使用连续屏幕坐标 | 3,397 | 252 |
| 深度插值使用连续屏幕坐标 | 4,925 | 252 |
| 图集和深度插值均使用连续屏幕坐标 | 4,917 | 252 |
| 量化屏幕坐标和双精度深度插值 | 820 | 252 |
| 连续屏幕坐标和双精度深度插值 | 3,412 | 252 |
| 量化屏幕坐标和双精度线段参数及深度插值 | 553 | 252 |
| 量化屏幕坐标和带舍入补偿的单精度深度插值 | 821 | 252 |

单精度舍入补偿与仅用双精度计算深度的变体，每张图共有 817 个超阈值像素。双精度独有 3 个，单精度补偿独有 4 个。证据见 `build/s3-wire-projection-refinements.log`、`build/s3-wire-precise-depth-captures.log` 和 `build/s3-wire-double-compensated-depth-compare.log`。

覆盖掩码对照确认两个双精度变体的两端覆盖差均为 316 个像素。每张图均有 312 个单侧覆盖像素超差。仅双精度深度插值时，共同覆盖处还有 508 个超差像素。进一步使用双精度线段参数后，同处余下 241 个。两端均无标记的区域没有超阈值像素。证据见 `build/s3-wire-double-depth-mask.log` 与 `build/s3-wire-double-parameter-mask.log`。

## 原存档基准

使用同一 Release Native 载荷依次原地打开 Tideworn 原存档。两端使用 `tools/benchmarks/tideworn-stress.json` 的天气和昼夜预设及同一路线，各预热 60 秒、采样至少 240 秒，关闭 profiler 与 JFR。逐行核对 `frame-slot-memory.csv`，各采样批次均记录零线性溢出调用。

| 后端 | 预热后采样批次 | 线性溢出调用 | 客户端帧间隔 P50 |
| --- | ---: | ---: | ---: |
| D3D12 | 186,720 | 0 | 1.2074 ms |
| Vulkan | 169,681 | 0 | 1.3445 ms |

证据见 `build/s3-terrain-projection-tideworn.log`、`build/s3-terrain-projection-benchmark-inputs.log`、`build/s3-terrain-projection-benchmark-audit.log` 和 `build/benchmarks/s3-terrain-projection-release/matrix.json`。

S5 尚余两张正式 D3D12 线框图。保守光栅与窄四边形线结果来自隔离构建。
