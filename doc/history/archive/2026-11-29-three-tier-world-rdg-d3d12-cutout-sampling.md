> - 适用: 回查三层世界渲染 D3D12 的镂空采样、伤害叠加及窄线覆盖差分
> - 权威: 2026-11-29 未提交工作树的隔离诊断记录，验收门槛以实施计划为准
> - 锚点: `native/shaders/terrain_common.hlsli`, `native/shaders/common/mc_atlas.hlsli`, `native/shaders/vanilla/primitive/primitive.hlsli`, `tools/validation/vanilla-water-mask.json`, `tools/validation/vanilla-specials.json`

# 三层世界渲染 D3D12 镂空采样复查

2026-11-29 在 Windows、Minecraft 26.3 和 GeForce RTX 4080 上执行。本轮复查正式矩阵剩余的 D3D12 视觉差分。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [正式矩阵来源](2026-11-29-three-tier-world-rdg-fragment-reproduction.md)

## 镂空层与图集取样

正式矩阵两张边界图在 `(1020, 313)` 处颜色一致。原版和 Raynium Vulkan 均为 `(44, 54, 40, 255)`，D3D12 为 `(35, 43, 31, 255)`。探针使用 `vanilla-water-mask` 的原边界相机，紧随 OIT 采集追加一次经典采集。探针从屏幕截图行号换算片元坐标，隔离边框覆盖，并输出当前不透明地形层及 16 位量化 alpha。经典与 OIT 读数相同。

| 场景 | 正常裁剪后的层，D3D12 / Vulkan | 探针区域跳过裁剪后的 alpha，D3D12 / Vulkan | RGSS 混合权重的 8 位读数，D3D12 / Vulkan | 近似最近邻分支的 16 位 alpha，D3D12 / Vulkan |
| --- | --- | --- | --- | --- |
| 两张边界 `(1020, 313)` | CUTOUT / CUTOUT | 32780 / 32639 | 113 / 113 | 32239 / 31983 |
| 特殊材质 `(874, 693)` | CUTOUT / SOLID | 32779 / 32765 | 255 / 255 | 30881 / 30827 |

正常裁剪时 Vulkan 边界像素读到下层 CUTOUT，量化 alpha 为 34801。跳过裁剪后两处前景都为 CUTOUT，两端读数分别落在 0.5 的两侧。按边界点读回的混合权重量化值估算，`SampleGrad` 近似最近邻分支的差值可解释大部分最终 alpha 差值。特殊材质点的权重接近 1，主要使用 RGSS 的 `SampleLevel` 结果。证据见 `build/s3-d3d12-pixel-screen.log`。[地形图集取样](../../architecture/terrain-rendering.md)

以正式原版图为参照，D3D12 的 `world-border-oit` 在下列采样变体中均复现原始差分位置。基线的最大通道误差为 11，超阈值像素为 1。证据见 `build/s3-atlas-nearest-variants.log`。

| 近似最近邻分支对照 | 最大通道误差 | 超阈值像素 |
| --- | ---: | ---: |
| 将取样坐标向下取整到 1/256 基础层纹素 | 237 | 553 |
| 将取样坐标四舍五入到 1/256 基础层纹素 | 232 | 23 |
| 用 `floor(x + 0.5)` 计算纹素中心 | 11 | 1 |
| 各向同性放大时显式采样第 0 mip | 34 | 8 |
| 各向同性 RGSS 用显式 LOD 代替 `SampleGrad` | 231 | 362 |
| 仅横向用细导数 | 180 | 37 |
| 仅纵向用细导数 | 230 | 46 |

边界点的原始横向纹素内坐标量化为 D3D12 的 2205 与 Vulkan 的 2223，纵向均为 278。量化范围为 0 到 4095，横向差约为 0.0044 纹素。送入近似最近邻分支的纹素内坐标分别为 `(755, 2237)` 和 `(768, 2237)`。按屏幕导数估计的每轴覆盖范围读回一致，量化前使用 `size / (1 + size)`。特殊材质点的近似最近邻坐标读数为 `(2247, 1849)` 和 `(2249, 1845)`，该点主要由 RGSS 分支着色。证据见 `build/s3-d3d12-texel-fraction.log`、`build/s3-d3d12-atlas-input.log` 和 `build/s3-atlas-explicit-lod-axis.log`。

按 RGSS 采样所用 mip 的实际尺寸将每个取样坐标向下取整到 1/256 纹素时，特殊材质图的超阈值像素由 1 增至 14。按同一粒度四舍五入时仍为 1。两种变体均复现原始坐标 `(874, 693)` 的差分。证据见 `build/s3-atlas-rgss-snap.log`。

## 伤害叠加

在 `(491, 185)` 处，地形探针保留了正式的两端颜色差。单独把 `BEACON` 前向着色器的 RGB 标为绿色并保留片元 alpha，D3D12 与 Vulkan 都读到 `(0, 255, 0, 255)`。证据见 `build/s3-d3d12-beam.log`。

分别把纹理取样红通道、顶点红通道和雾系数写到 RGB，D3D12 读到 `(214, 199, 7)`，Vulkan 读到 `(195, 199, 7)`。原版客户端 JAR 中的 `assets/minecraft/textures/entity/beacon/beacon_beam.png` 同时含红通道为 214 和 195 的纹素。Minecraft 26.3 的 `BeaconRenderer.submitBeaconBeam` 和 `TheEndGatewayRenderer.submit` 共享此路径。证据见 `build/s3-d3d12-beam-terms.log`。[原版源码入口](../../guide/dev-environment.md)

按纹理实际尺寸计算纹素内坐标，D3D12 与 Vulkan 的 12 位读数分别为 `(1, 2783)` 和 `(4095, 2791)`。横向坐标分别贴近 0 和 1。RTX 4080 通过 `D3D12_OPTIONS19` 报告 `PointSamplingAddressesNeverRoundUp = true`。D3D12 的两种隔离对照分别把采样坐标限制在原纹素内和对齐到原纹素中心，完整特殊场景组均复现伤害叠加图的同一个差分点。证据见 `build/s3-d3d12-beam-texel.log`、`build/s3-d3d12-sampling-caps.log` 和 `build/s3-d3d12-beam-point.log`。[DirectX 点采样地址规范](https://microsoft.github.io/DirectX-Specs/d3d/VulkanOn12.html#changing-the-spec-for-point-sampling-address-computations)

分别在光束和地形着色器中用 `EvaluateAttributeSnapped` 在零偏移的像素中心显式计算 UV。两个变体都复现特殊场景组的原有差分。地形变体也复现 OIT 边界的 1 个差分像素。证据见 `build/s3-d3d12-center-evaluation-specials.log` 和 `build/s3-d3d12-center-evaluation-border.log`。

## 窄线覆盖

GeForce RTX 4080 报告 `strictLines = true`，子像素及线条子像素精度均为 8 位。Vulkan 的默认线模式在此设备上使用矩形线规则。Microsoft 的窄四边形线模式提供 1 像素线宽。对照继续使用此前的隔离 D3D12 窄线构建。[Vulkan 线模式](https://docs.vulkan.org/refpages/latest/refpages/source/VkLineRasterizationMode.html) · [DirectX 线光栅化规范](https://microsoft.github.io/DirectX-Specs/d3d/VulkanOn12.html)

在隔离着色器中对 1280×720 的窗口坐标按 1/256 像素取整，再还原裁剪坐标。两种变体都采到 637 个区块列和 308 个可见区段。四舍五入时，两张线框各有 8 个超阈值像素，其中包括窄线基线的两个残点，最大通道误差为 128。向下取整时，两张线框各有 684 个，最大通道误差为 230，其余世界场景也出现新增差分。证据见 `build/s3-wire-projection-grid.log`。

## 正式矩阵复核

按 11 份正式配置逐项读回正好 86 张场景图及 37 张声明导出图，重新计算两个后端的通道误差与超阈值像素，并与报告逐项核对。对复用的八份原版参考，通过配置、捕获清单及全部 PNG 字节定位原始日志。完整核对的 33 份日志均通过解码与 GPU 校验检查。Vulkan 为 123/123，D3D12 为 117/123。D3D12 剩余两张线框各 54,850 个超阈值像素，边界两张、伤害叠加与特殊材质各 1 个。证据见 `build/s3-visual-current-provenance-audit.log`。

本轮工作树变更为此验证记录和索引。正式发行包及锁定 RadRay 用于上述矩阵复核，Windows x86_64 Release JAR 通过 `verifyNativePackage`。S5 仍有六张 D3D12 图待达标。证据见 `build/s3-d3d12-cutout-package-verify.log`。
