> - 适用: 回查保守光栅线框的视口裁剪、剩余差分和动态视口输入
> - 权威: 2026-11-29 未提交工作树的隔离捕获对照，正式验收门槛以实施计划为准
> - 锚点: `native/src/scene/mesh_pass.cpp`, `native/src/scene/terrain_feature.cpp`, `native/src/tape/immediate_pass.cpp`, `native/shaders/frame.hlsli`, `tools/validation/vanilla-scenes.json`, `native/radray.lock.json`

# 三层世界渲染线框视口裁剪与插值对照

2026-11-29 在 Windows、Minecraft 26.3 和 GeForce RTX 4080 上执行。使用新地形乘加发行包为底，沿用保守光栅隔离 Native 构建和锁定的 RadRay 源码。正式矩阵为 D3D12 121/123、Vulkan 123/123。两张正式 D3D12 线框各有 54,847 个超阈值像素。隔离对照的起点为量化坐标及双精度线段参数和深度插值变体，每张线框有 553 个超阈值像素。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [发行包与上轮读回](2026-11-29-three-tier-world-rdg-d3d12-terrain-projection.md)

`vulkaninfo` 在 RTX 4080 上报告 `strictLines=true`、`subPixelPrecisionBits=8`、`lineSubPixelPrecisionBits=8`。同机 Intel UHD Graphics 770 报告 `strictLines=false`，两个精度字段也均为 8，且 `nonStrictSinglePixelWideLinesUseParallelogram=true`。本记录中的视觉采集使用 RTX 4080。证据见 `build/s3-wire-vulkan-raster-features.log`。[Vulkan 线段规则](https://docs.vulkan.org/spec/latest/chapters/primsrast.html#primsrast-lines-basic)

## 裁剪和掩码

逐像素分区显示，原保守光栅变体的 283 个 D3D12 独有覆盖像素中，260 个在最右列。移除着色器中的横纵裁剪，仅保留深度裁剪，由视口约束横纵范围后，D3D12 独有覆盖降到 23，最右列的 260 个额外覆盖全部消失。Vulkan 独有覆盖仍为 33。两张线框的读回相同，各为 637 个区块列与 308 个可见区段。

| 覆盖或颜色读回 | 六面裁剪 | 深度裁剪 |
| --- | ---: | ---: |
| 双端覆盖掩码差 | 316 | 56 |
| 单侧覆盖的颜色超差 | 312 | 52 |
| 共同覆盖的颜色超差 | 241 | 206 |
| 颜色超差总数 | 553 | 258 |

深度裁剪后，206 个共同覆盖的颜色超差中，83 个位置的深度位模式低 24 位循环差值绝对值不超过 2，116 个超过 1,024。81 个位置的两端 12 位量化图集坐标一致。深度探针记录浮点位模式的低 24 位。证据见 `build/s3-wire-coverage-partition.log`、`build/s3-wire-covered-ownership.log` 和 `build/s3-wire-near-ownership.log`。[D3D 视口与裁剪规则](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm)

## 插值与投影对照

另在深度裁剪的基础上调整矩形边界计算、视口变换、深度并列处理和透视属性。最高通道误差仍为 252，连续端点计算矩形角的变体为 236。各变体的两张线框计数相同。

| 变体 | 每张超阈值像素 |
| --- | ---: |
| 深度裁剪 | 258 |
| 六面裁剪后忽略横纵裁剪生成的边 | 259 |
| 六面裁剪后使用原三角形的裁剪边 | 260 |
| 双精度矩形边界行列式 | 258 |
| 双精度视口变换 | 257 |
| 倒数和显式乘加的视口变换 | 257 |
| 连续端点计算矩形角 | 298 |
| 双精度计算矩形角 | 260 |
| 双精度舍入到端点网格 | 262 |
| 同一三角形内优先保留先遇到的等深边 | 258 |
| 双精度透视属性 | 258 |
| 使用上一发行包的组合矩阵地形投影 | 258 |

证据见 `build/s3-wire-coverage-capture.log` 和 `build/s3-wire-near-precision-capture.log`。

## 动态视口

在隔离 Native 构建中，`RasterPassPlan::AddTerrainFeature` 从绘制所用的光栅 Pass 取得宽高。`TerrainView::Constants` 将宽高加入常量缓存键，并通过 `TerrainFade.w` 的两个 16 位字段送给原型着色器。该实验复用现有的 Frame 布局。保守光栅和动态视口输入均使用锁定的 RadRay 源码构建。

1280×720 下用动态视口和固定尺寸变体各采集完整世界组，两张线框分别逐像素相同。用 1024×576 重新采集原版参考、动态视口和固定尺寸对照。三次采集的两张线框均为 637 个区块列、308 个可见区段。

| 视口与输入 | 每张超阈值像素 | 每张最大通道误差 |
| --- | ---: | ---: |
| 1280×720，动态视口与固定版本直接比较 | 0 | 0 |
| 1024×576，动态视口与原版参考比较 | 212 | 250 |
| 1024×576，固定 1280×720 输入与原版参考比较 | 114,228 | 253 |

证据见 `build/s3-wire-dynamic-native-build.log`、`build/s3-wire-dynamic-native-stage.log` 和 `build/s3-wire-dynamic-viewport-capture.log`。

另构建隔离 Native 载荷，在 D3D12 保守光栅线框 PSO 中关闭硬件背面裁剪，由片元着色器按窗口坐标有向面积执行同一绕序判断。分别使用连续坐标和量化坐标计算，两个变体的两张线框各有 257 个超阈值像素，并分别与原双精度视口变体逐像素一致。证据见 `build/s3-wire-shader-culling-capture.log` 和 `build/s3-wire-shader-culling-identity.log`。

## 共同覆盖处的颜色读回

对深度裁剪变体记录顶点插值颜色，以及 `sqrt(du * du + dv * dv)` 对应的图集足迹。足迹按 1/256 texel 量化。在已确认深度低位接近且 12 位图集坐标相同的 80 个位置，两端顶点颜色与量化足迹全部相同。在全部 206 个共同覆盖超差处，顶点颜色一致的有 107 个，足迹一致的有 83 个。证据见 `build/s3-wire-near-color-partition.log` 和 `build/s3-wire-shade-analysis.log`。

用量化后矩形的两片三角形为光栅片元重建图集插值。同时替换图集坐标和足迹计算时，每张线框为 260 个超差像素。只改足迹计算时，每张为 259 个。证据见 `build/s3-wire-rect-interpolants-capture.log`。

对纹素内坐标做 12 位分量量化后，上述 80 个位置有 75 个完全一致，其余 5 个至多相差 1 个量化单位。直接输出应用顶点颜色和雾前的图集采样 RGB，80 个位置全部超出 2。原 206 个共同覆盖的超差位置中，200 个位置的图集采样 RGB 超阈值。证据见 `build/s3-wire-subtexel-capture.log` 和 `build/s3-wire-subtexel-analysis.log`。

两端在这 80 个位置均启用 RGSS。按 1/2,048 LOD 单位量化几何平均导数得到的 RGSS LOD，80 个位置全部一致。在只输出 RGSS 混合前的 `SampleGrad` 基础采样值时，80 个位置仍全部超阈值。证据见 `build/s3-wire-sampler-lod-capture.log` 和 `build/s3-wire-sampler-lod-analysis.log`。

直接读取同一片元图集坐标在第 0 级对应的单个纹素，80 个位置中有 79 个的读取值逐通道相同，余下 1 个最大通道误差为 170。此前 206 个共同覆盖超差位置中有 102 个的第 0 级读取值相同。证据见 `build/s3-wire-texelload-capture.log` 和 `build/s3-wire-texelload-analysis.log`。

## 正式矩阵复核

重新核对 Release JAR 中的默认包、Native 载荷及原版参考。全量矩阵逐图复算覆盖 86 张场景图与 37 张导出图，检查 33 份采集日志。D3D12 为 121/123，Vulkan 为 123/123。S5 尚余两张正式 D3D12 线框图。每张仍为 54,847 个超阈值像素。证据见 `build/s3-wire-viewport-authoritative-release-recheck.log` 和 `build/s3-wire-viewport-formal-audit.log`。
