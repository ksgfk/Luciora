> - 适用: 回查三层世界渲染 D3D12 的保守光栅线框原型及光束顶点对照
> - 权威: 2026-11-29 未提交工作树的线框隔离诊断与光束修复记录，验收门槛以实施计划为准
> - 锚点: `native/src/scene/mesh_pass.cpp`, `native/shaders/terrain_common.hlsli`, `native/shaders/vanilla/primitive/primitive.hlsli`, `native/radray.lock.json`, `tools/validation/vanilla-scenes.json`

# 三层世界渲染 D3D12 保守光栅线框对照

2026-11-29 在 Windows、Minecraft 26.3 和 GeForce RTX 4080 上执行。范围为正式矩阵余下的 D3D12 线框及伤害叠加差分。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [上轮采样复查](2026-11-29-three-tier-world-rdg-d3d12-cutout-sampling.md)

## 保守光栅线框

锁定 RadRay 的 `PrimitiveState` 有保守光栅开关。其 D3D12 图形管线仍构造旧版 `D3D12_RASTERIZER_DESC`，单采样管线的 `MultisampleEnable` 为 false，`AntialiasedLineEnable` 固定为 false。抽象图形管线描述符没有独立的窄四边形线选项，验证层自行持有后端 PSO。DirectX 通过 `D3D12_RASTERIZER_DESC2` 提供显式窄四边形线模式。[DirectX 线光栅化规范](https://microsoft.github.io/DirectX-Specs/d3d/VulkanOn12.html)

单独查询设备能力，RTX 4080 与 Intel UHD Graphics 770 均报告三级保守光栅，RTX 4080 支持像素着色器重心坐标，Intel UHD Graphics 770 未报告该能力。锁定 DXC 生成并校验了含 `GetAttributeAtVertex` 的 SM 6.1 字节码。证据见 `build/s3-d3d12-barycentric-caps.log` 和 `build/s3-d3d12-barycentric-shader.log`。

在 Raynium 的隔离源码副本中，用保守光栅填充为 D3D12 驻留地形线框提供候选片元。像素着色器读回三角形的逐顶点属性，裁剪多边形，在窗口坐标中计算宽一像素的矩形边线，在覆盖片元的边线中选择深度最靠前的一条，再按片元在边线上的投影位置重建透视属性和反向深度。原型按实际捕获的 1280×720 窗口计算。Release 隔离 DLL 使用工作树锁定的 RadRay，运行时保留 GPU 校验。两种原型均完成全世界组采集，经典与 OIT 线框各使用 637 个区块列和 308 个可见区段。[Vulkan 单采样矩形线覆盖与插值](https://docs.vulkan.org/spec/latest/chapters/primsrast.html#primsrast-lines-basic)

| D3D12 线框路径 | 每张线框最大通道误差 | 每张线框超阈值像素 |
| --- | ---: | ---: |
| 正式发行版 | 253 | 54,850 |
| 保守光栅，连续窗口坐标 | 236 | 30,976 |
| 保守光栅，端点四舍五入到 1/256 像素 | 194 | 29,259 |
| 保守光栅，连续窗口坐标及同一边线的显式纹理导数 | 236 | 6,690 |
| 保守光栅，1/256 像素量化及逐片元显式纹理导数 | 191 | 4,742 |
| 保守光栅，1/256 像素量化及从组起点计算纹理导数 | 191 | 4,743 |
| 保守光栅，使用三角形的硬件插值属性 | 236 | 75,750 |
| 保守光栅，矩形角量化、单侧边缘覆盖及逐片元显式导数 | 236 | 5,164 |
| 保守光栅，端点及矩形角量化、单侧边缘覆盖及逐片元显式导数 | 252 | 3,304 |

原型替换了隔离资源包中驻留实心地形的两个 DXIL 阶段，因此统计范围仅为两张线框图。证据见 `build/s3-conservative-wire-build.log`、`build/s3-conservative-wire-capture.log`、`build/s3-conservative-wire-refine.log` 和 `build/s3-conservative-wire-rect-grid.log`。

两端将线框固定输出为标记色并保持遮挡。每张线框 Vulkan 标记 199,813 个像素，连续坐标 D3D12 标记 200,097 个。覆盖掩码相差 358 个像素，其中 Vulkan 独有 37 个，D3D12 独有 321 个。连续坐标原型在两端均覆盖处有 30,608 个颜色差分。对同一条边线的投影位置求组内相邻片元的纹理导数后，这部分降为 6,327 个，总数为 6,690 个。证据见 `build/s3-conservative-wire-gradient-partition.log` 和 `build/s3-conservative-wire-probes.log`。

端点量化后每张的覆盖掩码相差 612 个像素，其中 Vulkan 独有 2 个，D3D12 独有 610 个。显式导数变体在两端均覆盖处仍有 4,126 个颜色差分。证据见 `build/s3-conservative-wire-refined-masks.log`。

## 光束顶点对照

光束使用手动重建的透视属性、按投影位置修正的透视属性和双精度裁剪坐标，各重跑完整特殊场景组。三种变体均复现伤害叠加差分。第一种另增加四张未达标图，第二种 9 张均未达标，第三种另增加三张末影龙未达标图。证据见 `build/s3-d3d12-projective-beam.log`。

对 `(491, 185)` 的不透明光束片元，平坦传递的着色器输入顶点位置和横向 UV 签名一致。对同一顶点的裁剪坐标，在统一 Y 方向后，签名出现差异。证据见 `build/s3-d3d12-beam-owner.log`。

进一步读回 `ModelViewMat` 与 `ProjMat` 的合并签名，两端一致。裁剪坐标 `(x, y, z, w)` 的最低 6 位分别为 D3D12 的 `(37, 8, 39, 10)` 和 Vulkan 的 `(37, 9, 39, 10)`。证据见 `build/s3-d3d12-beam-components.log`。

在隔离包中分别用成对求和、显式乘加计算光束的模型视图 Y 分量和投影 Y 分量。独立复采特殊场景组时，两种方案均通过伤害叠加图，整组各为 8/9，均只剩特殊材质图的原始差分。正式 HLSL 采用带 `precise` 的成对求和方案并重新生成默认包。Release JAR 通过包结构及哈希校验。828 个发布阶段只有四个 D3D12 `EFFECT=BEACON` 顶点阶段发生变化，四条字节码与成对求和隔离包一致，布局和 Vulkan 字节码保持一致。证据见 `build/s3-d3d12-beam-y.log`、`build/s3-beam-y-release-build.log` 和 `build/s3-beam-y-stage-identity.log`。[Shader pack](../../architecture/shader-pack.md)

## 正式复采

D3D12 复采使用光束管线的全部三个配置。特殊场景组为 8/9，唯一剩余差分为 `materials-classic`。特效组为 30/31，唯一剩余差分为 `world-border`。交互组为 18/18。正式特殊场景组再次独立采集，伤害叠加两次均为最大通道误差 1、超阈值像素 0。

发行包比较确认 Native DLL 仅有内部构建标识和 PE 时间戳差异，DXC 伴生 DLL 字节一致。其余八个 D3D12 配置与 Vulkan 全矩阵沿用相同渲染代码的既有受控采集。86 张场景图和 37 张声明导出图中，D3D12 为 118/123，Vulkan 为 123/123。D3D12 仍有两张线框各 54,850 个超阈值像素，经典和 OIT 世界边界与特殊材质各 1 个。证据见 `build/s3-beam-y-official.log` 和 `build/validation/s3-beam-y-official/matrix.json`。

逐图复算正式矩阵，核对 33 份采集日志的 GPU 校验及解码检查。110 项 Java 测试、默认着色器包和 Release JAR 校验通过。双后端真实 `LevelRenderer` 探针覆盖经典透明绘制次序、三阶段 OIT 与船内水体遮罩、局部目标、外部目标替换、`test_urp` 深度叠加及 GLSL 覆盖。证据见 `build/s3-beam-y-formal-audit.log`、`build/s3-beam-y-release-build.log` 和 `build/s3-beam-y-world-probe.log`。

## 原存档基准

使用新 Release 发行包的 Native 快照依次原地打开 Tideworn 同一原存档。沿用 `tools/benchmarks/tideworn-stress.json` 的天气、昼夜命令和航线。每场预热 60 秒并采样至少 240 秒，关闭 profiler 和 JFR。逐行核对 `frame-slot-memory.csv`，各后端的采样批次均为零线性溢出。

| 后端 | 预热后采样批次 | 线性溢出调用 | 客户端帧间隔 P50 |
| --- | ---: | ---: | ---: |
| D3D12 | 182,046 | 0 | 1.2352 ms |
| Vulkan | 169,467 | 0 | 1.3491 ms |

证据见 `build/s3-beam-y-tideworn.log` 和 `build/benchmarks/s3-beam-y-release/matrix.json`。S5 剩余五张 D3D12 视觉图。保守光栅原型留在隔离构建。
