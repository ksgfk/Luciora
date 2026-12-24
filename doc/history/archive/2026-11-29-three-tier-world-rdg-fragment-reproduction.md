> - 适用: 回查三层世界渲染 S5 的线框片元、调试碰撞箱复采和图集导数对照
> - 权威: 2026-11-29 未提交工作树的隔离诊断与发行包复核记录，验收标准以实施计划为准
> - 锚点: `native/shaders/vanilla/strokes/strokes.hlsli`, `native/shaders/common/mc_atlas.hlsli`, `src/harness/java/dev/raynium/harness/validation/VisualValidation.java`, `tools/validation/vanilla-interactions.json`, `tools/validation/vanilla-scenes.json`, `tools/validation/vanilla-specials.json`

# 三层世界渲染线框片元与碰撞箱复采

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上复查。范围为正式矩阵的剩余视觉差分，诊断使用独立着色器包、验证模组类路径和 D3D12 窄线依赖构建。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [上轮线框复查](2026-11-29-three-tier-world-rdg-wireframe-readiness.md)

## D3D12 窄线片元

对稳定的 637 个区块列和 308 个可见区段分别编码区段原点、片元深度、纹理坐标和区段局部坐标。经典和 OIT 两种线框得到相同读回。下表各对数值按 Vulkan、D3D12 窄线的顺序排列。深度使用浮点位模式的低 24 位，纹理坐标按 12 位量化，局部坐标按约 1/16 格量化。

| 像素 | 共同区段原点 | 深度位模式 | 纹理坐标 | 局部坐标 |
| --- | --- | --- | --- | --- |
| `(583, 713)` | `(-16, 64, -112)` | `a91e0b` / `a92b5b` | `(1654, 800)` / `(1657, 825)` | `(1.694, 4.016, 5.020)` / `(1.820, 4.204, 5.020)` |
| `(782, 716)` | `(32, 64, -112)` | `a8e825` / `aa1de8` | `(1658, 827)` / `(1654, 822)` | `(5.835, 3.137, 5.020)` / `(5.710, 4.016, 5.710)` |

第二个像素命中不同地形面。隔离对照分别对 D3D12 地形裁剪坐标施加 `precise`、调整投影矩阵乘法顺序。每个变体仅替换 9 条 D3D12 地形顶点阶段，两个线框场景均保持相同的两个超阈值像素和最大通道误差 16。证据见 `build/s3-wire-fragment-probe.log` 和 `build/s3-wire-fragment-followup.log`。

## Vulkan 碰撞箱复采

原版与 Raynium 在实际提交处均记录到三批线条，顺序为不透明的 4,938 个索引、透明的 96 个索引、`alwaysOnTop` 队列的 48 个索引。三个管线都对 `RGBA8_UNORM` 颜色目标使用 `GREATER_THAN_OR_EQUAL` 深度比较，深度偏置为零。第一批和第三批写深度，第二批使用源 alpha 混合且禁用深度写入。着色器读取的顶点分量、索引范围和绘制顺序一致，绝对起始顶点随进程变化。

运行到调试碰撞箱后，在各进程内按相同场景再采两次，原版与 Raynium Vulkan 的各自三张图逐像素一致。与正式矩阵的各自输出比较，新原版在红蓝线相交处有 7 个超阈值像素，新 Raynium Vulkan 在原先 3 个红白差分点显示白线。新采的原版与 Vulkan 之间仍有 7 个超阈值像素，最大通道误差为 116。证据见 `build/s3-hitbox-pipeline-state.log`。

用 DXC 的 `-Od -Gis` 单独重编 Vulkan 普通线条顶点阶段，并校验 SPIR-V。两次完整交互组使用同一份参考图，均只在调试碰撞箱 `(1069, 146)` 复现 1 个超阈值像素，最大通道误差为 115。证据见 `build/s3-hitbox-unoptimized-hlsl.log` 和 `build/s3-hitbox-unoptimized-hlsl-repeat.log`。

在独立验证模组的暂存顶点上传处为线条批次按两个顶点对齐。一次原版与 Vulkan 配对的三批线条均以偶数顶点开始，对应调试碰撞箱的最大通道误差为 1，超阈值像素为零。原版截图和正式矩阵参考图逐像素一致。证据见 `build/s3-hitbox-even-bases.log`。

同进程继续切换偶数起点、奇数起点和另一组偶数起点。两种渲染器各自的顶点、变换和管线状态一致。两组偶数起点的各自截图逐像素相同。改用奇数起点时，两端都在 `(999, 273)`、`(307, 328)`、`(505, 368)` 出现红白差分，最大通道误差为 253。配对的原版与 Raynium Vulkan 在偶数起点时最大通道误差为 1。证据见 `build/s3-hitbox-base-sweep.log`。

另一轮对照在提交时将顶点缓冲切片提前到对应批次，使着色器收到从零开始的顶点编号。配对最大通道误差为 1，超阈值像素为零。正式验证驱动在含 `debugEntries` 的场景等待截图期间，将原版暂存线条批次按两个顶点对齐。证据见 `build/s3-hitbox-rebased.log`。[构建与测试](../../guide/build-test.md)

## D3D12 图集单轴导数

正式 D3D12 路径的两个方向均使用细导数，特殊场景组有 7/9 张图达到阈值。仅保留横向细导数后为 4/9，三张末影龙图各出现 2 个超阈值像素，特殊材质图由 1 个增至 4 个。仅保留纵向细导数后为 7/9，伤害叠加由 1 个增至 2 个，特殊材质仍有 1 个。两种变体在特殊材质的 `(874, 693)` 均读到 `(215, 200, 143, 255)`。证据见 `build/s3-atlas-axis.log`。

## 正式复采与验证

使用更新后的正式驱动，在原版、D3D12 和 Vulkan 各重新采集完整 18 张交互组截图。两种后端的碰撞箱最大通道误差均为 1，超阈值像素均为零，交互组均为 18/18。其余十组使用同一发行包的既有受控采集。`build/validation/s3-hitbox-aligned-official/matrix.json` 记录全部来源。两端均核对 86 张场景图与 37 张声明导出图。证据见 `build/s3-hitbox-aligned-official.log`。

| 后端 | 达标图像 | 未达标图像 |
| --- | ---: | --- |
| D3D12 | 117/123 | 经典和 OIT 线框各 54,850 个超阈值像素，经典和 OIT 世界边界、伤害叠加与特殊材质各 1 个 |
| Vulkan | 123/123 | 0 |

110 项 Java 测试、287 个 Java 和 C++ 文件格式检查、文档与空白检查通过。Windows x86_64 Release JAR 包结构及哈希校验通过，默认包的 828 个发布阶段条目与此前复核一致。RadRay 锁定检出用于正式矩阵。视觉验证 Mixin 只在配置了视觉验证的进程加载，同一发行包的 Tideworn 原存档跑图沿用已核验数据，D3D12 和 Vulkan 在各自 185,476 与 172,976 个预热后批次均记录零线性溢出。S5 剩余 D3D12 的六张视觉验收图。证据见 `build/s3-hitbox-alignment-harness-build.log`、`build/s3-fragment-reproduction-package-verify.log` 和 `build/s3-line-projection-final-bench-verified.log`。[原存档跑图记录](2026-11-29-three-tier-world-rdg-atlas-derivative.md)
