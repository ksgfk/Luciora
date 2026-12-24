> - 适用: 回查地形线框的图集重映射、零导数和硬件插值对照
> - 权威: 2026-11-29 未提交工作树的隔离捕获与诊断记录，验收门槛以实施计划为准
> - 锚点: `native/shaders/common/mc_atlas.hlsli`, `native/src/session/resource_uploads.cpp`, `native/src/scene/terrain_feature.cpp`, `native/src/scene/mesh_pass.cpp`, `tools/validation/vanilla-scenes.json`, `native/radray.lock.json`

# 三层世界渲染线框图集重映射与硬件插值对照

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上执行。世界组隔离对照沿用原版参考、相同场景配置与锁定版 RadRay。经典与 OIT 线框在各对照中均为 637 个区块列和 308 个可见区段。1280×720 的双精度视口原型每张仍以 257 个超阈值像素为起点。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [视口裁剪与上一轮采样](2026-11-29-three-tier-world-rdg-wireframe-viewport.md)

## 基础采样与 mip

在 Native 地形采集处记录两端实际的线框图集采样描述。两端标志位均为 28，最小化、放大和 mip 过滤均为线性，视图从第 0 级开始，共 5 级。最大 LOD 请求为 1,000，各向异性为 1，图集尺寸为 2048×2048。证据见 `build/s3-wire-sampler-binding-capture.log`。

针对上轮圈定的 80 个共同覆盖、深度低位接近且量化 UV 一致的超差位置，直接查询 Vulkan 的硬件 mip。受限 LOD 全部为 0，未限制的结果按 1/128 量化后介于 −1.40625 和 −0.625。用两轴导数长度的较大值计算 LOD 并调用 `SampleLevel`，两端各自都逐通道复现该组 80 个位置的原 `SampleGrad` 结果。两端直接比较时，80 个位置仍全部超出 2，最高通道误差为 169。

将显式 LOD 应用于 D3D12 隔离彩色输出，按较大导数长度选级时每张为 329 个超差像素，固定第 0 级时每张为 958 个。两个变体均保留双精度视口基线的 257 个超差像素。证据见 `build/s3-wire-hardware-lod-query.log`、`build/s3-wire-analytic-mip-capture.log` 和 `build/s3-wire-analytic-mip-analysis.log`。

## 零导数与图集坐标

读回基础采样前的坐标偏移，80 个位置的主要差分轴均发生变化。逐轴检测显示，D3D12 重建线段在该轴的两条 UV 导数均为零，重映射执行 `0/0`，`saturate` 后移动半个纹素。Vulkan 同一差分轴有 55 个位置分子为零，3 个位置分母为零，读回的除法结果均未标为 NaN。采样坐标的差值中，54 个位置仅在一个轴差半个纹素，19 个位置仅在一个轴差一个纹素，其余为其他差值。两张线框的统计一致。证据见 `build/s3-wire-warp-axis-analysis.log` 和 `build/s3-wire-zero-operand-analysis.log`。[HLSL `saturate` 说明](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/saturate)

在掩码共同覆盖的 199,780 个位置中，D3D12 有 125,725 个位置至少一个轴为 `0/0`，Vulkan 为 40,505，两端同时出现的有 40,493 个。保护零分母并保留原图集坐标后，恢复目标组的 57 个像素，同时新增 259 个超差，每张合计 459 个。零分母与零分子的并列情况取上侧时，恢复 23 个，同时新增 275 个超差，每张合计 509 个。证据见 `build/s3-wire-early-zero-color.log` 和 `build/s3-wire-warp-zero-capture.log`。

改用逐端点加权的 UV 插值时，每张为 435 个超差。改用对 UV/W 和 1/W 执行沿边线的显式乘加再求商时，每张为 315 个。该插值再保护零分母并保留原坐标时为 448 个，并列取上侧时为 459 个。证据见 `build/s3-wire-zero-color-analysis.log` 和 `build/s3-wire-coverage-plane-capture.log`。

## 真游戏覆盖形状

仍按 1/256 像素量化线段的两个端点。取消单位宽矩形四角的二次量化后，两个后端的覆盖掩码在每张图上同为 199,813 个像素，逐像素相同。再以双精度计算线段投影和垂线距离，用同一边界规则直接判断单位宽矩形的覆盖后，掩码仍完全相同。两张线框的 84 个剩余超差位置均为共同覆盖。原图集重映射的 80 个位置全部仍超差，另有 4 个超差位置。证据见 `build/s3-wire-unrounded-coverage.log` 和 `build/s3-wire-analytic-coverage-analysis.log`。

| 覆盖计算 | 每张超阈值像素 | 最大通道误差 |
| --- | ---: | ---: |
| 端点与矩形四角均量化 | 257 | 252 |
| 矩形角的半值向上取整 | 258 | 252 |
| 保留连续的矩形四角 | 139 | 168 |
| 连续四角，使用双精度行列式 | 139 | 168 |
| 以双精度缩放四角，再用双精度行列式 | 86 | 168 |
| 用双精度解析计算覆盖 | 84 | 168 |

半宽增加 1/256 像素的对照中，D3D12 独有覆盖为 273，Vulkan 独有覆盖为 0。半宽缩小 1/256 像素时，Vulkan 独有覆盖为 300，D3D12 独有覆盖为 0。证据见 `build/s3-wire-coverage-plane-capture.log`、`build/s3-wire-coverage-sensitivity.log` 和 `build/s3-wire-analytic-rectangle-capture.log`。

## 顶点展开与硬件插值

在独立的 128×96 RGBA8 Native 测试中，将 8 个三角形的边以顶点着色器展开为单位宽矩形，使用硬件填充。两端均开启 Native 和 RHI 校验，着色器使用 Shader Model 6.0。对照为 Vulkan 原生多边形线模式。测试比较覆盖和按 1/2,048 texel 量化的图集重映射偏移，偏移差计数使用 2 个量化单位门槛。

| 输入与绘制方式 | 共同覆盖 | Vulkan 参考独有 | 对照独有 | 共同覆盖中的偏移超差 |
| --- | ---: | ---: | ---: | ---: |
| 视口内，D3D12 原生多边形线 | 704 | 49 | 7 | 687 |
| 视口内，Vulkan 顶点展开矩形 | 753 | 0 | 0 | 363 |
| 视口内，D3D12 顶点展开矩形 | 753 | 0 | 0 | 424 |
| 视口内，D3D12 顶点展开并手动恢复透视属性 | 753 | 0 | 0 | 449 |
| 含深度裁剪及越过视口的顶点，D3D12 原生多边形线 | 586 | 102 | 5 | 574 |
| 含深度裁剪及越过视口的顶点，Vulkan 顶点展开矩形 | 688 | 0 | 0 | 357 |
| 含深度裁剪及越过视口的顶点，D3D12 顶点展开矩形 | 688 | 0 | 0 | 404 |
| 含深度裁剪及越过视口的顶点，D3D12 展开后手动恢复透视属性 | 688 | 0 | 0 | 436 |

顶点展开通过硬件填充复现了这两组输入的覆盖。偏移差在同一 Vulkan 设备的两个绘制模式间也可复现。证据见 `build/s3-wire-generated-rectangles-probe.log`、`build/s3-wire-generated-rectangles-projective-probe.log` 和 `build/s3-wire-generated-clipped-rectangles-probe.log`。

进一步使用 RGBA32 浮点目标读回完全在视口内的线段样本。735 个只有单条边覆盖的位置中，Vulkan 原生线的线性权重与解析投影的最大差为约 1.76×10⁻⁷，D3D12 矩形为约 6.29×10⁻⁵。在 Vulkan 原生线模式，手动插值的 1/W 与 `SV_Position.w` 在 735 个位置均相同，用插值后的 UV/W 除以 1/W 时，两分量均能精确复现硬件 UV 的位置有 310 个。证据见 `build/s3-wire-native-interpolation-probe.log`、`build/s3-wire-hardware-basis-probe.log` 和 `build/s3-wire-hardware-basis-analysis.log`。

## 最后 84 个位置

解析覆盖变体的 84 个超差位置中，原来的 80 个位置仍保持深度低位接近、量化 UV 一致，D3D12 的重映射仍为 `0/0`。其余 4 个位置的量化 UV 均有变化，其中 3 个深度低 24 位循环差值的绝对值不超过 2，并且 D3D12 的重映射也含 `0/0`。另一个位置的深度低位循环差值为 −68,922。证据见 `build/s3-wire-final-84-capture.log` 和 `build/s3-wire-final-84-analysis.log`。

## 正式矩阵复核

重新核对项目默认着色器包、Release JAR 和原版参考，对 86 个场景和 37 张导出图逐图复算并核对 33 份采集日志。正式矩阵仍为 D3D12 121/123、Vulkan 123/123。两张正式线框仍各有 54,847 个超阈值像素。证据见 `build/s3-wire-atlas-hardware-release-recheck.log` 和 `build/s3-wire-atlas-hardware-formal-audit.log`。
