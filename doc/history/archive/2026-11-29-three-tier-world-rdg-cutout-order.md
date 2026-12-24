> - 适用: 回查三层世界渲染验收中的等深度镂空地形顺序
> - 权威: 记录 2026-11-29 未提交工作树的实现、像素读回和原存档复测
> - 锚点: `src/client/java/dev/raynium/client/terrain/MeshPayload.java`, `src/test/java/dev/raynium/client/terrain/TerrainResidencyTest.java`, `native/src/scene/terrain_residency.cpp`, `tools/validation/vanilla-water-mask.json`, `tools/benchmarks/tideworn-stress.json`

# 三层世界渲染镂空地形顺序复查

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上实施。来源为[三层世界渲染视觉验收复查](2026-11-29-three-tier-world-rdg-visual-followup.md)及本次未提交工作树。

## 地形背景对照

保持边界相机及测试存档一致，分别强制驻留地形直接和间接提交。OIT 边界场景在两条路径上逐像素一致，对原版仍有 D3D12 75 个和 Vulkan 2 个超阈值像素。移出边界后再关闭云层，经典透明对照的差分掩码保持一致。替换为原版 GLSL 和将投影矩阵先相乘的 HLSL 实验均保留 OIT 对照的差异。经典透明的布局及采集时序仍会改变部分偏差数。证据见 `build/s3-terrain-path-diagnostic.log` 和 `build/s3-terrain-projection-diagnostic.log`。

使用隔离 Java 类保留 CUTOUT 的原始 quad 顺序后，Vulkan 的 OIT 边界场景最大通道误差由 19 降到 1，超阈值像素由 2 降到 0。D3D12 同场从 75 降到 73。将未做阈值剔除的 CUTOUT alpha 编成 16 位读回后，D3D12 在旧版正式路径的 75 个差异像素里查询到 35 个两端均由镂空片元覆盖的像素，其中 22 个采样值落在 0.5 阈值的两侧。该采样仅用于定位剩余差异。证据见 `build/s3-terrain-order-diagnostic.log`、`build/s3-terrain-alpha-diagnostic.log` 和 `build/validation/s3-terrain-projection-diagnostic/alpha/`。

## 实施与验收

`MeshPayload` 对 CUTOUT 和 TRANSLUCENT 计算 AABB，并按原始 quad 顺序写入驻留几何。CUTOUT 保留等深度片元的覆盖顺序。SOLID 继续分成六个轴向组和 general。新增 CPU 用例用多个朝向的镂空 quad 验证单 submesh、原始字节顺序和包围盒标志。同步[区块地形渲染](../../architecture/terrain-rendering.md)。

110 项 Java 单测、`verifyShaderPack`、`packageNativeMod`、`verifyNativePackage` 和双后端真实游戏探针通过。证据见 `build/s3-cutout-package.log` 和 `build/s3-cutout-world-probe.log`。

当前发行版本双后端补采全部 11 组、86 场截图及 37 张声明导出图。世界、特效与船体水遮罩三组重新采集原版，其余 8 组复用内容一致的原版场景配置和图像。`matrix.json` 记录每组参考图来源。Vulkan 普通边界与 OIT 边界均达到最大通道误差 1。D3D12 两场均剩 73 个超阈值像素。交互组两后端均通过全部 18 张图像。

| 后端 | 最大通道误差不超过 2 的图像 | 超阈值图像 |
| --- | ---: | ---: |
| D3D12 | 108/123 | 15 |
| Vulkan | 112/123 | 11 |

证据见 `build/validation/s3-cutout-official/` 和 `build/s3-cutout-visual-summary.log`。S5 全量像素门槛仍未达到，线框和特殊实体场景仍有超阈值差分。

以 `tools/benchmarks/tideworn-stress.json` 原地打开 Tideworn v4.1。两个后端均在预热前应用同一组天气与昼夜命令。60 秒预热后各跑 240 秒，1920×1080、视距 32、模拟距离 8，关闭 Tracy、JFR 和驱动校验。

| 后端 | 预热后 CSV 批次 | 线性溢出调用总数 | 此轮帧间隔中位数 | 前轮帧间隔中位数 |
| --- | ---: | ---: | ---: | ---: |
| D3D12 | 187,567 | 0 | 1.202 ms | 1.111 ms |
| Vulkan | 169,872 | 0 | 1.330 ms | 1.231 ms |

当前采样满足 `linearOverflowCallsPerBatch == 0`。帧间隔列均取单场完整路线。证据见 `build/s3-cutout-bench.log`、`build/benchmarks/s3-full/tideworn-d3d12/20261129-050626-650921/` 和 `build/benchmarks/s3-full/tideworn-vulkan/20261129-051149-306499/`。
