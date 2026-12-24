> - 适用: 回查三层世界渲染的地形线框、场景就绪和剩余像素差分
> - 权威: 记录 2026-11-29 未提交工作树的实现、双后端正式采样和隔离对照
> - 锚点: `native/src/scene/terrain_residency.cpp`, `native/shaders/terrain_common.hlsli`, `native/shaders/common/mc_atlas.hlsli`, `src/harness/java/dev/raynium/harness/validation/VisualValidation.java`, `tools/validation/vanilla-fonts.json`

# 三层世界渲染地形线框与场景就绪复采

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上执行。验收门槛见[三层世界渲染与 Native 模块化计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md)，上轮状态见[折跃门投影与线框复查](2026-11-29-three-tier-world-rdg-gateway-projection.md)。本轮完成地形修正与全量复采，S5 仍有超阈值图像。

## 驻留地形线框

使用独立启动类路径逐项替换驻留着色器。三场对照中，单独改变投影结合顺序或插值字段时，Vulkan 经典线框仍有 139 个超阈值像素。按原版使用图集坐标导数和归一化 texel 尺寸的组合取样后，经典线框降至 15 个。将投影、插值和取样组合，再用逐项提交的 Native 对照，经典与 OIT 线框各剩 7 个。证据见 `build/s3-wire-startup-isolation.log` 和 `build/s3-wire-startup-atlas.log`。

正式 Native 对实心和镂空线框按可见项原序提交，只合并相邻且顶点与索引页相同的绘制。新增 CPU 用例验证 A、B、A、A 四笔绘制分为三个批次并保持先后顺序。正式驻留地形着色器采用组合矩阵和独立插值字段，驻留与即时地形共用图集取样。重新编译默认包后，按发布 Pass 核对了 828 个阶段条目，60 个字节码变化全部归属 `raynium:terrain`，D3D12 与 Vulkan 各 30 个。[地形渲染](../../architecture/terrain-rendering.md)

完整十场隔离采集中，组合候选的 Vulkan 经典线框剩 2 个超阈值像素，OIT 线框逐像素一致。正式包的经典线框逐像素一致，OIT 线框剩 9 个。额外关闭经典透明的跨页重排时，两张线框分别剩 70 和 68 个。该次对照的 OIT 提交策略与正式包一致，采集结果仍出现差异。证据见 `build/s3-wire-candidate-matrix.log`、`build/s3-wire-bytecode-delta.log`、`build/s3-wire-translucent-order.log` 和 `build/s3-wire-final-summary.log`。

## 字体组输入与全量像素矩阵

首次正式 D3D12 字体采集的第一张图缺少平台，487,920 个像素超阈值。现有编译队列检查可在场景网格上传前满足。增加 `requiredSolidTerrain`，场景命令前等待对应区块到达，截图前核对方块 ID、可见分段及实心层网格上传。只添加截图前检查的一次 Vulkan 对照在首场超时。加入命令前检查后重新采集参考、D3D12 和 Vulkan，两个后端的字体组均为 6/6，D3D12 的独立复采也是 6/6。[构建与测试](../../guide/build-test.md)

正式统计按当前全部 11 份场景配置逐图比较 86 张截图和 37 张导出图。字体组使用修正场景就绪条件后的三端新采集，其余十组使用同配置参考图和本轮正式包采集。证据见 `build/validation/s3-wire-official/`、`build/validation/s3-wire-fonts-final/`、`build/s3-wire-fonts-final.log` 和 `build/s3-wire-final-summary.log`。

| 后端 | 最大通道误差不超过 2 的图像 | 超阈值图像 |
| --- | ---: | ---: |
| D3D12 | 112/123 | 11 |
| Vulkan | 121/123 | 2 |

Vulkan 的剩余两张是 OIT 线框和调试碰撞箱，分别有 9 和 3 个超阈值像素。D3D12 两张线框分别有 54,922 和 54,856 个，仍是该后端最大的差分。D3D12 的世界边界经典与 OIT 图各有 74 个。隔离隐藏边界或给边界固定颜色后仍有 74 个，73 个位置与上轮正式差分重合。改用原版地形着色器也剩 74 个。固定地形片元 RGB 后降至 12 个，其中 10 个与上轮正式差分重合。证据见 `build/s3-border-phase-control.log` 和 `build/s3-border-terrain-control.log`。

完整交互组的隔离采集逐项核对了 1,094 条碰撞箱与区块线。参考、D3D12 和 Vulkan 的端点、颜色、宽度、提交顺序、模型视图矩阵和实际上传的世界投影矩阵一致。该对照中 D3D12 在七个红蓝交点有差分，Vulkan 在三个红白交点有差分。依据捕获矩阵和线端点作 CPU 重建，七处红蓝交点的相交图元深度相等，三处红白交点的深度相等或相差一个单精度浮点间隔。证据见 `build/s3-hitbox-line-inputs-full-projection.log` 和 `build/s3-hitbox-depth-analysis.log`。

苦力怕采样对照分别编码并回读实际马赛克采样位置，三端诊断图逐像素一致。可与逐像素读回逐项核对的三处，D3D12 在相同源像素的绿通道已经相差 1，差异位于量化前。证据见 `build/s3-creeper-mosaic-coordinate-analysis.log`。

## 测试、发行包与原存档基准

`python tools/compile_shader_pack.py`、`verifyShaderPack`、`packageNativeMod`、`verifyNativePackage`、110 项 Java 测试、15 项 Python 测试和 Debug、Release 各 35 项 CTest 通过。开启驱动校验后，Debug、Release 各 167 项 native JUnit 和各 30 项 Vulkan surface 用例通过。双后端真实 `LevelRenderer` 探针验证了经典几何提交顺序、三阶段 OIT、七张帧局部目标、外部 OIT 消费和主目标替换、`test_urp` 深度叠加及资源重载。证据见 `build/s3-wire-final-package-refresh.log`、`build/s3-wire-final-ctest-Debug.log`、`build/s3-wire-final-ctest-Release.log`、`build/s3-wire-final-native-validation.log` 和 `build/s3-wire-final-world-probe.log`。

两端在同一 Tideworn v4.1 原存档应用 `tools/benchmarks/tideworn-stress.json` 的天气与昼夜命令。60 秒预热后各采样 240 秒，1920×1080、视距 32、模拟距离 8，关闭 Tracy、JFR 和驱动校验。

| 后端 | 预热后 CSV 批次 | 线性溢出调用总数 | 帧间隔中位数 |
| --- | ---: | ---: | ---: |
| D3D12 | 183,558 | 0 | 1.2321 ms |
| Vulkan | 172,469 | 0 | 1.3183 ms |

证据见 `build/s3-wire-final-bench-verified.log`、`build/benchmarks/s3-full/tideworn-d3d12/20261129-080627-958402/` 和 `build/benchmarks/s3-full/tideworn-vulkan/20261129-081150-648462/`。
