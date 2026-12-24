> - 适用: 回查驻留地形窄四边形线、正式发行载荷及三层世界渲染最终验收
> - 权威: 2026-11-29 未提交工作树和实机记录，当前契约见地形渲染文档
> - 锚点: `native/src/scene/mesh_pass.cpp`, `native/src/shader/srp_shader_library.cpp`, `native/radray.lock.json`, `tools/validation/vanilla-scenes.json`, `tools/benchmarks/tideworn-stress.json`

# 三层世界渲染窄四边形线与发行验证

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上执行。来源为当天未提交工作树。构建使用锁定版 RadRay。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [地形渲染](../../architecture/terrain-rendering.md) · [上一轮端点重放](2026-11-29-three-tier-world-rdg-wireframe-endpoint-replay.md)

## 原生线条重放

在同一设备上用实机端点和裁剪空间 `w` 重放三种 D3D12 原生线模式。使用 `D3D12_RASTERIZER_DESC2`、一像素裁剪框及原来的逐次绘制输入。Vulkan 对照采用矩形线规则。D3D12 的位置 `w` 与 Vulkan 字段使用不同表示，因此同时读回线性插值的 `1/w`、`uv/w` 和参数 `t`。[DirectX 线光栅化规范](https://microsoft.github.io/DirectX-Specs/d3d/VulkanOn12.html) · [Vulkan 线模式](https://docs.vulkan.org/refpages/latest/refpages/source/VkLineRasterizationMode.html)

| D3D12 重放 | 覆盖 | 同时匹配中心 UV 与两条细导数 | 线性 `uv/w`、`1/w`、`t` 匹配 |
| --- | ---: | ---: | ---: |
| 窄四边形线列表 | 80/80 | 80/80 | 80、80、80 |
| 宽四边形线列表 | 80/80 | 71/80 | 75、76、71 |
| 默认锯齿线列表 | 67/80 | 1/80 | 1、1、0 |
| 窄线框三角形 | 80/80 | 79/80 | 79、79、79 |

量化端点与量化前端点在 D3D12 窄线列表中得到相同结果。线框三角形补出的第三个顶点用于测试三角形线框拓扑，唯一不匹配的位置读回的线段参数也不同。证据见 `build/s3-wire-native-narrow-replay-probe.log` 和 `build/s3-wire-native-narrow-replay-analysis.log`。

## Raynium 接入

用同一份锁定版 RadRay 编译隔离 Release，由 Raynium 在驻留地形线框上创建窄四边形线的 `ID3D12PipelineState`。沿用正式着色器包和驱动校验。隔离构建的全部 10 张世界组截图达标，经典与 OIT 线框逐像素一致，两张均为 637 个已加载区块列和 308 个可见区段。证据见 `build/s3-wire-native-narrow-pinned-stock.log`。

正式实现由 `MeshPassResources` 为驻留线框请求专用 PSO。着色器库复用当前材质变体、根布局、顶点流、深度及剔除状态。两个 D3D12 能力位和直接后端设备对象满足时，使用窄四边形线状态。通用线框路径覆盖 Vulkan、RHI 校验包装设备和能力不足的适配器。窄线 PSO 与输入拓宽 PSO 分开查找，使用同一按资产失效和帧槽退役的寿命管理。实现见 `native/src/shader/srp_shader_library.cpp` 和 `native/src/scene/mesh_pass.cpp`。

## 正式视觉矩阵

从仓库根执行 `gradlew.bat packageNativeMod verifyNativePackage`。校验发行 JAR、Release 原生快照和清单的运行库与编译器字节。随包的 8 个 `shaderlib` 文件逐字节匹配锁定目录，默认包有 696 条 v2 阶段记录。

用正式 JAR 新采集 11 组的 D3D12 与 Vulkan 图像，继承已验收的原版参考和场景配置。逐图配对 86 个场景与 37 张导出图，两端各通过 123/123，均满足最大通道误差不超过 2 且 `pixelsAbove2 == 0`。经典与 OIT 两张 D3D12 线框也与原版参考逐像素一致。复核 33 份游戏日志和参考图、场景配置、采集清单。证据见 `build/s3-wire-native-narrow-final-visual.log`、`build/s3-wire-native-narrow-final-visual-audit.log` 和 `build/validation/s3-native-narrow-release/matrix.json`。

## 原存档跑图

沿用 `tools/benchmarks/tideworn-stress.json` 的七条预设命令、原 Tideworn v4.1、60 秒预热及 240 秒路线。运行期间分别用目录联接验证 D3D12 和 Vulkan 都打开同一原存档。两场均关闭 Tracy、JFR 和驱动校验，确认使用与视觉矩阵相同的 Release 原生清单。逐行核对采样段的 `frame-slot-memory.csv`。

| 后端 | 预热后批次 | 线性溢出调用 | 正式采样时长 |
| --- | ---: | ---: | ---: |
| D3D12 | 171,437 | 0 | 240.054 秒 |
| Vulkan | 165,439 | 0 | 240.053 秒 |

证据见 `build/s3-wire-native-narrow-final-tideworn.log`、`build/s3-wire-native-narrow-tideworn-link-audit.log` 和 `build/benchmarks/s3-native-narrow-release/matrix.json`。

## 构建与静态门禁

`nativeStageDebug`、`nativeStageRelease`、`packageNativeMod`、`verifyNativePackage`、`verifyShaderPack` 和 Java `test` 通过，Java 报告含 110 项。Debug 和 Release 各编译及运行 `test_raynium_terrain` 35 项通过，编译日志无 MSVC C++ 告警。两份原生 JUnit 报告各含 167 项，无失败与跳过，其中包括跨环境着色器缓存、`std430 mat2` 和驻留线框读回。对仓库 287 个 C++ 和 Java 文件执行 `clang-format --dry-run --Werror`，通过通配符导入和裸 `vk::` 扫描。

显式开启驱动校验后重新运行 `nativeTestDebug`、`nativeTestRelease`、`vulkanSurfaceTestDebug` 和 `vulkanSurfaceTestRelease`。原生 JUnit 各通过 167 项，Vulkan 表面测试各通过 30 项。证据见 `build/s3-wire-native-narrow-final-build-test.log`、`build/s3-wire-native-narrow-ctest-debug.log`、`build/s3-wire-native-narrow-ctest-release.log` 和 `build/s3-wire-native-narrow-final-driver-gates.log`。

## 真实世界探针

当前 Release 的 D3D12 和 Vulkan 均通过 `tools/test_world_integration.py`。默认启动的 shaderc、SPIRV-Cross、DXC 调用数均为 0，`dxcompiler.dll` 未加载。探针核对实例与回退透明绘制的交错提交、三阶段 OIT、云和船体水遮罩，以及七个帧局部 OIT 目标。外部世界节点的主目标替换和透射率共享通过，`test_urp` 的 `CUSTOM` 叠加通过深度读回，地形与 OIT 合成的 GLSL 覆盖通过。证据见 `build/s3-wire-native-narrow-final-world-probe.log`。
