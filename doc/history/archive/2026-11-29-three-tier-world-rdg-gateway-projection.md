> - 适用: 回查三层世界渲染的折跃门像素修正和剩余线框差分
> - 权威: 记录 2026-11-29 未提交工作树的实现、双后端正式采样和隔离对照
> - 锚点: `native/shaders/vanilla/environment/environment.hlsli`, `native/shaders/terrain_common.hlsli`, `src/client/java/dev/raynium/client/renderpearl/BuiltinShaderPack.java`, `tools/validation/vanilla-specials.json`

# 三层世界渲染折跃门投影与线框复查

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上执行。验收门槛见[三层世界渲染与 Native 模块化计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md)，上轮状态见[实例顶点精度复查](2026-11-29-three-tier-world-rdg-instance-precision.md)。S5 仍有超阈值图像。

## 末地传送门和折跃门

特殊实体组剩余的五张 Vulkan 失败图均指向 `(496, 366)`。粒子即时路径复现了两端全部原有差分。`materials-classic` 的折跃门样本在原版为 `(16, 25, 41)`，Vulkan 内置着色器为 `(24, 36, 56)`。替换原版折跃门 GLSL 后该点恢复到 `(16, 25, 41)`。纯色着色器对照下两边该点读回相同，确认覆盖一致。证据见 `build/s3-specials-particle-path.log` 和 `build/s3-specials-gateway-control.log`。

只改变顶点投影的隔离版本仍有原来的五个差分。按齐次坐标组合每层仿射变换再除以 W 后，隔离包的 9 张特殊实体图全部达标。将此片元计算用于正式 Vulkan 默认包。编译前后按 shader ID、Pass、变体、阶段和后端核对了 828 项字节码，只有 Vulkan 末地传送门与折跃门的 `PSMain` 两项改变。证据见 `build/s3-gateway-vertex-control.log`、`build/s3-gateway-affine-control.log`、`build/s3-gateway-final-bytecode-delta.log` 和[环境着色器包说明](../../architecture/shader-pack.md)。

## 线框与其余差分

将线框改成全请求面组后，Vulkan 经典线框仍有 139 个超阈值像素。仅换成按区块提交顺序组织线框批次时，经典和 OIT 分别为 124 和 126 个。使用原版 GLSL 覆盖线框阶段，同时让实心区块保留原始顶点顺序的隔离实验，经典线框逐像素一致，OIT 仍有 18 个超阈值像素。证据见 `build/s3-wire-draw-policy.log` 和 `build/s3-wire-shader-stages.log`。

设备创建时从类路径读取内置包并固定驻留地形管线。此前以资源包替换 HLSL 的实验覆盖的是重载路径。改用独立启动类路径后，投影计算、跨阶段字段和图集取样的组合实验使 Vulkan 经典与 OIT 线框分别剩 15 和 22 个超阈值像素。再保留实心区块原始顶点顺序后，两场各剩 9 个。这些线框对照沿用独立三场夹具和参考，正式统计取完整矩阵。证据见 `build/s3-wire-varyings-control.log` 和 `build/s3-wire-startup-shader.log`。

调试碰撞箱的隔离采集记录了 1,094 条线。原版、D3D12 和 Vulkan 的线端点、颜色、宽度、提交顺序与模型视图矩阵完全一致。两端仍在相同的三个红白线交点和原版有差分。苦力怕后处理的中间读回确认，七处超阈值马赛克的样本在量化前已经出现绿色通道差异。跳过马赛克取样的逐像素输入对照在对应块坐标处三端一致。证据见 `build/s3-hitbox-line-inputs.log`、`build/s3-creeper-input-control.log` 和 `build/s3-creeper-pixel-input-control.log`。

## 正式矩阵和原存档基准

正式包完整补采双后端 11 组，逐图比较 86 场截图和 37 张导出图。原版输入沿用场景配置一致的参考采集。Vulkan 特殊实体组 9/9，特效组 31/31。D3D12 特殊实体组 4/9。D3D12 调试碰撞箱图出现了此前 Vulkan 样本也出现过的同三个交点。Vulkan 的剩余三张分别为两张线框和一张调试碰撞箱。证据见 `build/validation/s3-gateway-official/` 和 `build/s3-gateway-official-summary.log`。

| 后端 | 最大通道误差不超过 2 的图像 | 超阈值图像 |
| --- | ---: | ---: |
| D3D12 | 111/123 | 12 |
| Vulkan | 120/123 | 3 |

双后端真实游戏探针、110 项 Java 测试、15 项 Python 测试、Debug 和 Release 各 34 项 CTest、默认包和 Windows x64 发行包校验通过。证据见 `build/s3-gateway-world-probe.log`、`build/s3-gateway-final-package.log` 和 `build/s3-gateway-ctest-Debug.log`、`build/s3-gateway-ctest-Release.log`。

在同一 Tideworn v4.1 原存档上，两端预热前应用 `tools/benchmarks/tideworn-stress.json` 中的同一组天气与昼夜命令。60 秒预热后各采样 240 秒，1920×1080、视距 32、模拟距离 8，关闭 Tracy、JFR 和驱动校验。

| 后端 | 预热后 CSV 批次 | 线性溢出调用总数 | 帧间隔中位数 |
| --- | ---: | ---: | ---: |
| D3D12 | 186,728 | 0 | 1.2135 ms |
| Vulkan | 175,229 | 0 | 1.3176 ms |

证据见 `build/s3-gateway-official-bench.log`、`build/benchmarks/s3-full/tideworn-d3d12/20261129-070421-160090/` 和 `build/benchmarks/s3-full/tideworn-vulkan/20261129-070943-936745/`。
