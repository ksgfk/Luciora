> - 适用: 回查三层世界渲染的线框采集就绪、D3D12 线光栅化和剩余片元差分
> - 权威: 2026-11-29 未提交工作树的实施、诊断和验证记录，验收标准以实施计划为准，当前采集流程见构建与测试
> - 锚点: `src/harness/java/dev/raynium/harness/validation/WireframeTerrainWarmup.java`, `src/harness/java/dev/raynium/harness/validation/VisualValidation.java`, `tools/validation/vanilla-scenes.json`, `native/shaders/common/mc_atlas.hlsli`, `native/shaders/vanilla/strokes/strokes.hlsli`

# 三层世界渲染线框采集就绪与光栅化复查

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上执行。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [上轮图集导数与线条投影复采](2026-11-29-three-tier-world-rdg-atlas-derivative.md)

## 线框就绪

上轮仅等待视野区段稳定、遮挡图重建或网格上传，原版自身仍可复现线框差分。本次对照在固定相机下先临时停用智能遮挡剔除，让更完整的可见区域完成编译、网格上传和淡入，再恢复原设定并重建遮挡图。恢复后等待区块列数量和有序区段绘制列表连续 24 帧稳定。隔离流程的两次原版和两次 Vulkan 截图逐像素一致，两张线框均记录了 637 个区块列和 308 个可见区段。证据见 `build/s3-wire-prebuild-graph.log`。

正式验证驱动加入了该流程，并在采集结束或异常时恢复剔除设置。正式驱动再次对两次原版和两次 Vulkan 采集经典、OIT 线框，四次的对应 PNG 字节一致。正式 D3D12 同样记录了 637 个区块列和 308 个可见区段。证据见 `build/s3-wire-visible-warmup-capture.log`。[构建与测试](../../guide/build-test.md)

## D3D12 光栅化对照

锁定的 RadRay D3D12 路径从采样数推导旧版光栅描述符的线模式。在独立依赖检出中，将线框 PSO 改为使用一像素的窄四边形线模式。设备能力查询与 PSO 创建成功。使用此前的原版参考图时，窄线经典和 OIT 分别剩 9 和 4 个超阈值像素。使用新就绪流程和同一份新参考图时，正式 D3D12 的两张线框各有 54,850 个超阈值像素，窄线对照均只剩同样的两个位置 `(583, 713)` 和 `(782, 716)`，最大通道误差为 16。窄线对照使用隔离构建，正式 JAR 仍按锁文件构建。证据见 `build/s3-narrow-wire-current.log` 和 `build/s3-wire-visible-warmup-capture.log`。[DirectX 线光栅化规范](https://microsoft.github.io/DirectX-Specs/d3d/VulkanOn12.html)

## 片元对照

特殊材质图 `(874, 693)` 处，对镂空片元编码并回读采样 alpha。D3D12 的 16 位量化值为 32,779，Vulkan 为 32,765，对应约 0.50018 和 0.49996。在原本的 0.5 阈值下，D3D12 保留镂空片元，Vulkan 显示底层实心地形。分别约束取样坐标运算精度和按原版混合运算组织 RGSS 后，正式裁剪路径均复现同一个差分。证据见 `build/s3-terrain-pixel-column.log` 和 `build/s3-atlas-alpha-precision.log`。

碰撞箱诊断将不透明红线和白线分别隔离并编码片元深度。三个位置的后端深度差在 0 到 2 个单精度浮点间隔之间。另将 Vulkan 普通线条片元显式写回插值深度，两次完整交互组对照的碰撞箱分别剩 3 和 7 个超阈值像素。正式包使用原有片元入口。证据见 `build/s3-hitbox-fragment-depth.log`、`build/s3-hitbox-explicit-depth.log` 和 `build/s3-hitbox-explicit-depth-repeat.log`。

## 验收状态

本轮正式矩阵使用重新采集的整个世界场景组，以及同一发行包和配置在其余十组的采集结果。两端各核对 86 张场景图和 37 张声明导出图。

| 后端 | 达标图像 | 未达标 |
| --- | ---: | --- |
| D3D12 | 117/123 | 两张线框各 54,850 个超阈值像素，世界边界经典、世界边界 OIT、伤害叠加与特殊材质各 1 |
| Vulkan | 122/123 | 调试碰撞箱 3 个超阈值像素 |

测试模组通过编译，110 项 Java 测试通过。全仓 285 个 Java 和 C++ 文件通过格式校验，Windows x86_64 Release JAR 通过 `verifyNativePackage`，包内着色器、公开阶段字节码与 Native payload 仍与上轮核验一致。本轮改动在视觉验证模组内，原存档跑图沿用上轮同一发行包的已核验记录。证据见 `build/s3-wire-visible-official-summary.log`、`build/s3-wire-visible-warmup-build.log` 和 `build/s3-wire-visible-package-verify.log`。[原存档跑图记录](2026-11-29-three-tier-world-rdg-atlas-derivative.md)
