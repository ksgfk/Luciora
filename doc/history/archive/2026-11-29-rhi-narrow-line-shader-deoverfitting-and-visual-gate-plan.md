> - 适用: 执行或评审针对 ABI 31 阶段遗留设计债的 RadRay RHI 窄四边形线收敛、HLSL 去过拟合与跨后端视觉回归门禁修正计划
> - 权威: 经用户授权保存的设计复盘与修正实施计划，归档时尚未实施，不构成当前技术契约；当前实现见 [架构地图](../../architecture/overview.md)、[区块地形渲染](../../architecture/terrain-rendering.md)、[Shader pack](../../architecture/shader-pack.md) 与 [构建与测试](../../guide/build-test.md)
> - 锚点: `native/radray.lock.json`, `native/include/raynium/shader/srp_shader_library.h`, `native/src/shader/srp_shader_library.cpp`, `native/src/scene/mesh_pass.cpp`, `native/src/tape/immediate_pipeline.cpp`, `gradle/native.gradle`, `tools/native.py`, `tools/validate_visual.py`, `tools/tests/test_validate_visual.py`, `native/shaders/common/mc_atlas.hlsli`, `native/shaders/common/mc_terrain_transform.hlsli`, `native/shaders/common/mc_transforms.hlsli`, `native/shaders/common/mc_screenquad.hlsli`, `native/shaders/terrain_common.hlsli`, `native/shaders/vanilla/terrain/minecraft.hlsli`, `native/shaders/vanilla/entity/entity.hlsli`, `native/shaders/vanilla/primitive/primitive.hlsli`, `native/shaders/vanilla/strokes/strokes.hlsli`, `native/shaders/vanilla/environment/environment.hlsli`, `src/test/java/dev/raynium/bridge/NativeWireframeTest.java`

# RHI 窄四边形线收敛、HLSL 去过拟合与跨后端视觉回归门禁修正计划

- 原记录日期：2026-11-29
- 状态：经源码复盘与 `/grill-me` 逐项架构访谈确认的设计修正计划，归档时尚未实施。
- 范围：协同上游 `RadRay` 在 RHI 层正式抽象 `LineRasterizationMode` 并升级锁定依赖，彻底清退 `Raynium` 对 `radray/gpu_impl/backend/d3d12_impl.h` 的跨层穿透与 `TerrainWireframe` 特判；清除 `native/shaders/` 中 5 处为迁就跨 API 单精度舍入而引入的过拟合补丁，将剩余真实后端契约差异收口至随包公共头 `common/rn_target.hlsli`；在 `tools/validate_visual.py` 内建“对称 3×3 邻域极值包络 + 内点零容忍 + 极低边缘抖动上限”门禁；在 `RadRay` 与 `NativeWireframeTest` 补齐含 RHI 校验包装层与 `ImmediatePipeline` 的跨后端线框像素对照单测。
- 来源：2026-11-29 会话对上轮 17 篇实施与视觉复查记录（始于 [三层世界渲染实施记录](2026-11-29-three-tier-world-rdg-implementation.md)，收尾于 [窄四边形线与发行验证](2026-11-29-three-tier-world-rdg-native-narrow-release.md)）及当前已提交 ABI 31 源码树的系统性设计审查，以及与用户的六轮对齐确认。

---

## 0. 设计复盘结论与用户确认决策

### 0.1 上轮实施暴露的三项设计问题

上轮重构的“三层世界分流 + C++ 独占世界 RDG（`VanillaRenderer`）”主架构在 S1–S4 一次成型并稳定通过真实世界探针与 240 秒原存档零线性溢出压测，核心渲染管线架构本身无结构性缺陷。然而 S5 阶段衍生出 16 轮拉锯式排查，集中暴露了以下三处边界与判据设计问题：

1. **RHI 线光栅抽象漏出与跨层破窗（最直接的接口设计债）**：
   - 锁定版 `RadRay` 的 `radray::gpu::PrimitiveState` 仅包含 `PolygonMode::Line` 与 `Conservative`，未抽象线光栅化模式；其 D3D12 实现固定构造旧版 `D3D12_RASTERIZER_DESC`（落入 Bresenham 默认锯齿线），而 Vulkan 在 `strictLines == true` 设备（如 RTX 4080）上使用 1 像素矩形线（窄四边形线），导致同一 RHI 描述符在双后端语义不等价（每张线框产生约 5.5 万像素差异）。
   - 受“不改动锁定版 `RadRay`”约束限制，上轮先耗时 6 轮尝试用 `Conservative Raster + PS Barycentrics + fp64` 软件模拟，因等 UV 异 `w` 边的硬件导数差异及核显缺乏重心坐标支持走入死胡同；最终在 [srp_shader_library.cpp](../../../native/src/shader/srp_shader_library.cpp) 直接 `#include <radray/gpu_impl/backend/d3d12_impl.h>` 并 `dynamic_cast<d3d12::DeviceD3D12*>` 绕过 RHI 创建 `ID3D12PipelineState`。
   - 该绕行是全仓 `native/` 唯一侵入 `radray/gpu_impl/` 的破窗点，且留下了四项隐患：
     1. 启用 `RadRay` RHI 校验包装设备（`Debug` 默认启用 `DeviceValidation`）时，`dynamic_cast` 返回 `nullptr`，静默退回锯齿线；
     2. 绕过了 `PipelineCacheD3D12`（`ID3D12PipelineLibrary1`）序列化存取与 `DeviceD3D12::MarkDeviceLost` 统一故障处理；
     3. 仅覆盖 [mesh_pass.cpp](../../../native/src/scene/mesh_pass.cpp) 驻留地形线框，遗漏了 [immediate_pipeline.cpp](../../../native/src/tape/immediate_pipeline.cpp) 的 `PolygonMode::Line`（如地形覆盖线框或即时线框）；
     4. Vulkan 侧未接入 `VK_EXT_line_rasterization`：在 `strictLines == false` 的适配器（如 Intel UHD 770）上即使驱动支持扩展矩形线也无法启用；同时 [NativeWireframeTest.java](../../../src/test/java/dev/raynium/bridge/NativeWireframeTest.java) 仅做单后端自比，未能提前拦截跨后端线框分叉。

2. **跨 API 绝对零超差门禁倒逼 HLSL 过拟合特定编译器舍入顺序**：
   - 上轮对 `CUTOUT` / `TRANSLUCENT` 保留原始 quad 顺序（[MeshPayload.java](../../../src/client/java/dev/raynium/client/terrain/MeshPayload.java)）、驻留线框保序同页合批、以及图集抗锯齿采用细导数（[mc_atlas.hlsli](../../../native/shaders/common/mc_atlas.hlsli)）属于合理的语义修正。
   - 但由于验收标准要求跨 API（D3D12 DXIL 对比原版 Vulkan SPIR-V）在 `alpha < 0.5` `discard`、`Nearest` 点采样纹素边界、等深线交点等**非连续阶跃函数**处也必须满足全图 `pixelsAbove2 == 0`，上轮被迫在 5 处业务 HLSL 中塞入 `#ifndef __spirv__` 双套公式、`precise` 禁用硬件 FMA 及强行模拟 JOML / SPIR-V 特定加法结合树的代码（[mc_terrain_transform.hlsli](../../../native/shaders/common/mc_terrain_transform.hlsli)、[primitive.hlsli](../../../native/shaders/vanilla/primitive/primitive.hlsli) `BEACON`、[entity.hlsli](../../../native/shaders/vanilla/entity/entity.hlsli)、[strokes.hlsli](../../../native/shaders/vanilla/strokes/strokes.hlsli)、[environment.hlsli](../../../native/shaders/vanilla/environment/environment.hlsli)）。这些补丁污染了平台无关 HLSL 的可维护性，拖慢顶点热路径（禁用 FMA），且换用不同厂商显卡驱动仍可能因 1-ULP 漂移失效。

3. **视觉比对工具缺乏边缘感知与内建门禁，且业务 HLSL 散落平台宏**：
   - [validate_visual.py](../../../tools/validate_visual.py) 仅输出 `pixelsAbove2` 并固定标记 `requires-local-review`，不区分“真实区域/内点着色错误”与“≤1px 亚像素/亚纹素阶跃边缘抖动”，也没有非零退出门禁，导致验收期依赖临时脚本统计。
   - 除上述过拟合补丁外，`native/shaders/` 仍有 9 个文件各自手写 `#ifndef __spirv__` 处理 NDC Y 翻转、`RnDrawBases` 基址补偿与 `SV_Position.w` 倒数语义。

### 0.2 用户明确确认的六项设计决策

1. **协同演进上游 `RadRay` + `Raynium`**：在 `RadRay` RHI 正式补齐窄四边形线能力并更新 `native/radray.lock.json`，彻底删除 `Raynium` 对 `d3d12_impl.h` 的包含与 `dynamic_cast`。
2. **显式线光栅枚举与按能力选择契约**：`RadRay` 新增 `LineRasterizationMode{Default, RectangularNarrow}` 与 `DeviceFeatures::NarrowQuadrilateralLines`；RHI 层拒绝不支持的显式 `RectangularNarrow` 请求（绝不静默篡改状态），D3D12 接入 `CD3DX12_PIPELINE_STATE_STREAM5` + `ID3D12PipelineLibrary1::LoadPipeline` 缓存与设备丢失处理，Vulkan 兼容核心 `strictLines` 与 `VK_EXT_line_rasterization`；`Raynium` 在所有 `PolygonMode::Line` 管线（含 `MeshPassResources` 与 `ImmediatePipeline`）按该能力位统一启用，删除 `TerrainWireframe` 特判。
3. **建立“对称 3×3 邻域包络 + 极低边缘抖动上限”视觉门禁**：`validate_visual.py` 将 `error > 2` 的像素严格拆分为双向均落入对方 3×3 邻域 `[min - 2, max + 2]` 包络的 `edgeJitterPixels`（默认单图上限 `<= 16`）与不满足包络的 `outlierPixels`（硬门禁 `== 0`）；同后端跨版本回归可通过 `--max-edge-jitter 0` 要求 `pixelsAbove2 == 0`。
4. **清零 5 处 HLSL 舍入过拟合补丁并收敛单一目标适配头**：删除全部 `precise` 结合律对齐与双套矩阵分叉；末地传送门/折跃门双后端统一共用 16 层预计算旋转常量表与齐次坐标投影；`mc_atlas.hlsli` 双后端无条件使用 `ddx_fine`/`ddy_fine`；将 Y 翻转、`RnDrawBases` 与 `SV_Position.w` 封装至单一随包公共头 `native/shaders/common/rn_target.hlsli`，实现业务着色器零裸 `__spirv__` 与零 `precise`。
5. **保留 `src/harness` 物理隔离的确定性基座并在 `validate_visual.py` 内建 `--enforce-gate`**：保留 `src/harness` 现有的预热、字形预烘焙、特征批次保序与调试线偶数顶点对齐以确保同后端采样零漂移；`validate_visual.py` 直接输出 `passed` 状态与非零退出门禁。
6. **前移跨后端线框单测防线**：在 `RadRay` `gpu_impl` 测试与 `Raynium` [NativeWireframeTest.java](../../../src/test/java/dev/raynium/bridge/NativeWireframeTest.java)（覆盖 `Debug` RHI 校验包装设备、驻留线框与 `ImmediatePipeline` 线框）加入 D3D12↔Vulkan 窄线逐像素对照。

---

## 1. 支柱一（`R1` + `M1`）：`RadRay` RHI 窄四边形线抽象与 `Raynium` 破窗清退

### 1.1 上游 `RadRay` RHI 与后端设计（`R1`）

1. **`modules/gpu` 公开类型与能力契约**：
   - 在 `radray::gpu`（`modules/gpu/include/radray/gpu/types.h`）新增：
     ```cpp
     enum class LineRasterizationMode : uint8_t {
         Default,
         RectangularNarrow,
     };
     ```
   - `PrimitiveState` 新增字段 `LineRasterizationMode LineRasterization{LineRasterizationMode::Default};`（保持默认构造 `Default` 兼容既有调用方）。
   - `DeviceFeatures` 新增字段 `bool NarrowQuadrilateralLines{false};`。
   - 同步 `modules/runtime` 中 `PsoCache` / `GraphicsPsoKey` 的相等比较与哈希计算，确保 `LineRasterization` 参与 PSO 缓存索引。
   - **失败语义**：当 `desc.Primitive.LineRasterization == LineRasterizationMode::RectangularNarrow` 且 `!GetCapabilities().Features.NarrowQuadrilateralLines` 时，RHI 校验层与原生后端均直接拒绝创建并返回 `nullptr`，禁止静默降级为锯齿线或平行四边形线。

2. **D3D12 后端实现（`modules/gpu_impl/src/d3d12/`）**：
   - **能力探测**：设备初始化时查询 `ID3D12Device2` 与 `D3D12_FEATURE_D3D12_OPTIONS19`；当两者均成功且 `RasterizerDesc2Supported && NarrowQuadrilateralLinesSupported` 为真时，设置 `_capabilities.Features.NarrowQuadrilateralLines = true`（缓存 `ComPtr<ID3D12Device2>` 或按需转换）。
   - **PSO 创建与 `PipelineCacheD3D12` 集成**：
     - `GraphicsLibraryName` 将 `static_cast<uint64_t>(desc.Primitive.LineRasterization)` 纳入 128 位哈希输入，避免同一着色器变体的 `Default` 与 `RectangularNarrow` 管线在 `ID3D12PipelineLibrary1` 内发生名称碰撞。
     - 当 `desc.Primitive.LineRasterization == LineRasterizationMode::Default` 时，沿用现有 `D3D12_GRAPHICS_PIPELINE_STATE_DESC` + `LoadGraphicsPipeline` / `CreateGraphicsPipelineState` 路径，保持对旧驱动的兼容性。
     - 当 `desc.Primitive.LineRasterization == LineRasterizationMode::RectangularNarrow` 时：校验 `_capabilities.Features.NarrowQuadrilateralLines`；从已组装的 `rawPsoDesc` 构造 `CD3DX12_PIPELINE_STATE_STREAM5`，将流内 `CD3DX12_RASTERIZER_DESC2::LineRasterizationMode` 设为 `D3D12_LINE_RASTERIZATION_MODE_QUADRILATERAL_NARROW`；若有 `PipelineCacheD3D12::_library`，通过 `ID3D12PipelineLibrary1::LoadPipeline(name.c_str(), &streamDesc, IID_PPV_ARGS(pso.GetAddressOf()))` 查找并在未命中创建后调用 `StorePipeline`；创建调用 `ID3D12Device2::CreatePipelineState(&streamDesc, ...)`，失败统一走 `MarkDeviceLost(hr, "CreateGraphicsPipelineState")`。

3. **Vulkan 后端与 RHI 校验层实现（`modules/gpu_impl/src/vk/`、`rhi_validation.cpp`）**：
   - **能力探测与扩展启用**：
     - 检查物理设备 `VkPhysicalDeviceLimits::strictLines`；同时探测 `VK_EXT_line_rasterization`（或高版本核心等价结构），若适配器支持该扩展且 `VkPhysicalDeviceLineRasterizationFeaturesEXT::rectangularLines == VK_TRUE`，在创建逻辑设备时启用该扩展及 `rectangularLines` 特性。
     - 当 `limits.strictLines == VK_TRUE` 或已启用 `rectangularLines` 特性时，设置 `_capabilities.Features.NarrowQuadrilateralLines = true`。
   - **PSO 挂接**：当 `desc.Primitive.LineRasterization == LineRasterizationMode::RectangularNarrow` 时，若已启用 `rectangularLines` 特性（覆盖 `strictLines == VK_FALSE` 的核显/独显），向 `VkPipelineRasterizationStateCreateInfo` 头部挂接 `VkPipelineRasterizationLineStateCreateInfoEXT{.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT, .lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_RECTANGULAR_EXT}`；若未启用扩展但 `strictLines == VK_TRUE`，核心规范下的 `lineWidth = 1.0f` 已等价满足 1 像素矩形盒覆盖与透视插值。
   - **RHI 校验包装层**：`DeviceValidation::CreateGraphicsPipelineState` 新增 `ValidEnum(desc.Primitive.LineRasterization)` 检查，并在请求 `RectangularNarrow` 而 `!GetCapabilities().Features.NarrowQuadrilateralLines` 时调用 `_context->Reject("CreateGraphicsPipelineState", "narrow quadrilateral line rasterization is unsupported")`；合法请求完整透传给 `NativeDevice`。

4. **上游单测**：
   - 在 `RadRay` runtime/validation 单测验证 fake 设备在 `NarrowQuadrilateralLines == false` 时拒绝 `RectangularNarrow`、在 `true` 时区分 `PsoCache` 键；
   - 在 `RadRay` `gpu_impl` 双后端测试新增斜向线段与 `PolygonMode::Line` 三角形离屏读回用例，当 D3D12 与 Vulkan 均支持 `NarrowQuadrilateralLines` 时逐像素断言覆盖掩码与插值颜色一致。

### 1.2 `Raynium` 侧收敛与跨后端单测（`M1`）

1. **升级锁文件与清退破窗代码**：
   - 更新 [radray.lock.json](../../../native/radray.lock.json) 至包含 `R1` 的上游提交，按需重建 Debug `/MTd` 与 Release 静态依赖。
   - 从 [srp_shader_library.cpp](../../../native/src/shader/srp_shader_library.cpp) 删除 `#include <directx/d3dx12.h>`、`#include <radray/gpu_impl/backend/d3d12_impl.h>`、`CreateNarrowTerrainWireframe` 与 `SrpShaderLibrary::TerrainWireframe`；从 [srp_shader_library.h](../../../native/include/raynium/shader/srp_shader_library.h) 删除 `TerrainWireframe` 方法与 `GraphicsPipelineKind` 枚举（`_customGraphicsPipelines` 恢复仅服务 `WideVertexInput`）。
   - 全仓验收约束：`git grep "gpu_impl" native/` 结果必须为空。

2. **统一全链路 `PolygonMode::Line` 光栅配置**：
   - 提供统一辅助函数设置线光栅模式：当 `primitive.Poly == radray::gpu::PolygonMode::Line` 且 `device.GetCapabilities().Features.NarrowQuadrilateralLines` 为真时，设置 `primitive.LineRasterization = radray::gpu::LineRasterizationMode::RectangularNarrow`（不支持的适配器保持 `LineRasterizationMode::Default`）。
   - 在 [mesh_pass.cpp](../../../native/src/scene/mesh_pass.cpp)（驻留地形线框，改调标准 `library.Graphics(key)`）与 [immediate_pipeline.cpp](../../../native/src/tape/immediate_pipeline.cpp)（`ImmediatePipeline::Create` 解析 `flags & 2`）两处统一应用，使驻留地形线框、资源包覆盖地形线框与即时线框行为完全一致，且在 `Debug` RHI 校验包装设备下同样生效。

3. **扩充 [NativeWireframeTest.java](../../../src/test/java/dev/raynium/bridge/NativeWireframeTest.java)**：
   - 新增跨后端配对测试：在同一进程依次使用 D3D12 与 Vulkan（覆盖默认开启 RHI 校验包装层的 `nativeTestDebug` 以及 `nativeTestRelease`），对斜向多面区块分别走驻留地形线框（Direct / Indirect）与 `ImmediatePipeline` 线框（`PolygonMode::Line`）渲染至离屏目标，当双后端均具备窄四边形线能力时断言 D3D12 与 Vulkan 读回像素完全一致。

---

## 2. 支柱二（`M2`）：HLSL 去过拟合与 `<common/rn_target.hlsli>` 平台原语收口

### 2.1 清退 5 处针对特定编译器/CPU 舍入的过拟合补丁

保留真正影响渲染语义的两项既有实现（[MeshPayload.java](../../../src/client/java/dev/raynium/client/terrain/MeshPayload.java) 对 `CUTOUT`/`TRANSLUCENT` 原序拷贝、驻留线框按可见序同页相邻合批），删除以下 5 处为凑齐 1-ULP 阶跃边界而引入的代码分叉与 `precise` 限制：

| 位置 | 原过拟合实现 | 修正后统一实现 |
| --- | --- | --- |
| [mc_terrain_transform.hlsli](../../../native/shaders/common/mc_terrain_transform.hlsli)、[terrain_common.hlsli](../../../native/shaders/terrain_common.hlsli)、[minecraft.hlsli](../../../native/shaders/vanilla/terrain/minecraft.hlsli) | D3D12 单独走 `precise mad` 逐列乘加 `mcTerrainMultiply` 分步乘 `View`/`Proj`，Vulkan 走 `mul` 组合矩阵 | 删除 `mc_terrain_transform.hlsli`；双后端共用同一条标准 `mul(...)` 视图投影链 + `rnTargetClip(...)` |
| [primitive.hlsli](../../../native/shaders/vanilla/primitive/primitive.hlsli) | `#if EFFECT == BEACON && !defined(__spirv__)` 用 10 行 `precise` 成对求和单独重算 `viewY` 与 `clipY` | 删除该条件分支，所有 `EFFECT` 统一调用 `mcClipPosition(input.position)` |
| [entity.hlsli](../../../native/shaders/vanilla/entity/entity.hlsli) | 刚体实例化顶点使用 `precise float3 position` 与人工右结合括号模拟 CPU JOML 展开顺序，禁用 GPU FMA | 移除 `precise` 与人工结合括号，恢复标准 `3×4` 行点积/矩阵仿射计算 |
| [strokes.hlsli](../../../native/shaders/vanilla/strokes/strokes.hlsli) | `lineClip` 内按 `#ifdef __spirv__` 拆成转置组合矩阵与视图空间分步缩放两套写法 | 删除 `#ifdef __spirv__` 分叉，双后端统一为视图空间乘 `1 - 1.0 / 256` 再乘 `ProjMat` |
| [environment.hlsli](../../../native/shaders/vanilla/environment/environment.hlsli) | `#ifdef __spirv__` 调运行时 `sincos(radians(...))` + 齐次点积，`#else` 查 `layerRotations[16]` 表 + 非齐次变换 | 双后端统一共用 `layerRotations[16]` 常量表（消除高达 `2,212,640°` 大角度在运行期重复 16 次 SFU `sincos` 及跨硬件范围约简色偏）与同一套齐次坐标组合投影 `xy / projected.z` |

同时在 [mc_atlas.hlsli](../../../native/shaders/common/mc_atlas.hlsli) 移除 `#ifdef __spirv__`，双后端统一无条件使用 `float2 du = ddx_fine(uv), dv = ddy_fine(uv);`（SPIR-V `DerivativeControl` 为 Vulkan 1.0 片元着色器核心隐式能力，此前实测与原版参考逐像素一致）。

### 2.2 新增随包公共头 `native/shaders/common/rn_target.hlsli`

将手写 HLSL 中真正属于跨后端图形 API 契约的 3 项差异集中封装进 `native/shaders/common/rn_target.hlsli`（整个 `native/shaders/` 唯一允许出现 `__spirv__` 条件编译的文件）：

1. **NDC 裁剪空间 Y 轴方向与屏幕投影辅助**：
   - `float4 rnTargetClip(float4 clip)`：SPIR-V 原样返回 `clip`；DXIL 将 `clip.y = -clip.y` 后返回，匹配双后端统一 `FrontFace::CW` 与仅上屏翻行的管线约定。
   - `float4 rnClipToUvProj(float4 rawClip)`：从未经目标 Y 翻转的原始裁剪坐标直接计算 `float4((rawClip.xy + rawClip.ww) * 0.5, rawClip.zw)`，供传送门等屏幕空间投影材质直接消费而无需先翻再翻回。
2. **D3D12 非零起始顶点/实例基址补偿**：
   - `RN_DECLARE_DRAW_BASES`：DXIL 展开为 `cbuffer RnDrawBases : register(b1, space3) { int RnFirstVertex; uint RnFirstInstance; };`，SPIR-V 展开为空。
   - `uint rnApplyVertexBase(uint vertex)` / `uint rnApplyInstanceBase(uint instance)`：DXIL 加上 `uint(RnFirstVertex)` / `RnFirstInstance`，SPIR-V 原样返回。
3. **片元 `SV_Position.w` 裁剪空间 `w` 还原**：
   - `float rnClipW(float4 svPosition)`：SPIR-V 返回 `rcp(svPosition.w)`，DXIL 返回 `svPosition.w`。

同步事项：
- 迁移 [mc_transforms.hlsli](../../../native/shaders/common/mc_transforms.hlsli)、[mc_screenquad.hlsli](../../../native/shaders/common/mc_screenquad.hlsli)、[terrain_common.hlsli](../../../native/shaders/terrain_common.hlsli)、[minecraft.hlsli](../../../native/shaders/vanilla/terrain/minecraft.hlsli)、[animate_sprite.hlsl](../../../native/shaders/ui/animate_sprite.hlsl)、[clouds.hlsli](../../../native/shaders/vanilla/clouds/clouds.hlsli)、[strokes.hlsli](../../../native/shaders/vanilla/strokes/strokes.hlsli)、[primitive.hlsli](../../../native/shaders/vanilla/primitive/primitive.hlsli)、[environment.hlsli](../../../native/shaders/vanilla/environment/environment.hlsli) 改调 `common/rn_target.hlsli`。
- 在 [gradle/native.gradle](../../../gradle/native.gradle) `processClientResources` 与 [native.py](../../../tools/native.py) 包校验中，将 `native/shaders/common/rn_target.hlsli` 与 `per_view.hlsli` 一并打入客户端 JAR 的 `assets/raynium/raynium/shaders/common/`，使外部资源包 Track B 松散 HLSL 可直接 `#include <raynium:common/rn_target.hlsli>` 并自动纳入 `ShaderPackResources` v3 SHA-256 缓存键。
- `GlslTranslator.java` 作为自包含 GLSL→SPIR-V→HLSL 生成器保留其生成代码内的目标适配片段。
- 重编 `default.rnsp`、刷新 `srp-programs.json`，确保全仓 `native/shaders/` 除 `common/rn_target.hlsli` 外零 `__spirv__`、零 `precise`。

---

## 3. 支柱三（`M3`）：对称 3×3 邻域包络视觉门禁与全链路验收

### 3.1 保留 `src/harness` 确定性隔离基座

已物理隔离在 `src/harness`（不进入发布 JAR）的场景就绪与确定性机制完整保留，用于保证**同一后端重复采集零漂移**：
- 场景与资源就绪：`requiredSolidTerrain`、`WireframeTerrainWarmup`、`guiGlyphs`、`clearNotifications`、`disableMobSpawning`、`discardEntities`；
- 实体动画起点固定：`breezeIdleTicks`、`guardianPose`、`phantomFlapTime`；
- 原版非确定性容器/偏移对齐：`stableFeatureBatches`（`VisualValidationFeatureBatchesMixin`）与调试线暂存批次双顶点对齐（`VisualValidationStagedVerticesMixin`）。

### 3.2 `tools/validate_visual.py` 对称 3×3 邻域包络判据与内建门禁

升级 [validate_visual.py](../../../tools/validate_visual.py) 的 `compare()` 与命令行入口：

1. **逐像素三分类算法（含 RGBA 全四通道）**：
   - 设单通道量化误差容差 `channel_tolerance = 2`（对应 8-bit UNORM 的 ±2 LSB 滤波/舍入容差），计算 `delta = |left - right|` 与 `error = max_c delta`：
     - 若 `error(y, x) <= 2`：正常一致像素；
     - 若 `error(y, x) > 2`：执行**双向（对称）3×3 邻域极值包络检查**（图像边缘处取有效裁剪窗口 `max(0, y-1)..min(H, y+2)`、`max(0, x-1)..min(W, x+2)`，可用 NumPy 形态学 3×3 滑动极值向量化实现）：
       - 正向包络：$\forall c \in \{R,G,B,A\},\ \min_{3\times3}(L_c) - 2 \le R_c(y, x) \le \max_{3\times3}(L_c) + 2$；
       - 反向包络：$\forall c \in \{R,G,B,A\},\ \min_{3\times3}(R_c) - 2 \le L_c(y, x) \le \max_{3\times3}(R_c) + 2$。
     - **分类不变量**：正反向包络同时成立则计入 **`edgeJitterPixels`**（表征 `discard` 阈值、点采样纹素边界或等深线交点的 ≤1px 亚像素边界偏移）；任一方向不成立（如整片色偏、4×4 块偏移内部、或孤立单像素亮点凭空消失/冒出）则计入 **`outlierPixels`**。恒满足 `pixelsAbove2 == edgeJitterPixels + outlierPixels`。

2. **报告结构与 `--enforce-gate` 命令行门禁**：
   - CLI 新增参数：
     - `--max-edge-jitter <int>`：单张图像允许的最大 `edgeJitterPixels` 数，默认值为 `16`（同后端跨版本严格比对可传 `--max-edge-jitter 0`，此时等价于 `pixelsAbove2 == 0`）。
     - `--enforce-gate`：比对完成后若任一模式存在未达标图像，向标准错误打印违规模式、图像名、`outlierPixels`、`edgeJitterPixels` 与 `maximumChannelError`，并以退出码 `1` 终止。
   - `differences/report.json` 结构升级：
     - 单图条目包含 `name`、`passed`（`outlierPixels == 0 and edgeJitterPixels <= max_edge_jitter`）、`maximumChannelError`、`maximumRgbaErrors`、`pixelsAbove2`、`edgeJitterPixels`、`outlierPixels`、`tiles`（每个 64×64 超差块同步记录 `max`、`pixelsAbove2`、`edgeJitterPixels`、`outlierPixels`）；
     - 顶层记录 `status`（`"passed"` 或 `"failed"`）、`maxEdgeJitter`、`totalImages`、`passedImages`、`failedImages`（列出未通过图像名）。

3. **Python 单元测试覆盖（[test_validate_visual.py](../../../tools/tests/test_validate_visual.py)）**：
   - 阶跃边界整体平移 1px 的局部边缘像素：验证 `outlierPixels == 0`、`edgeJitterPixels > 0` 且在阈值内 `passed == True`；
   - 单像素亮点消失/新增（单向包络可包住但反向包络失败）：验证 `outlierPixels == 1`、`passed == False`；
   - 区域内部色偏或 4×4 块中心超差：验证 `outlierPixels > 0`、`passed == False`；
   - `edgeJitterPixels` 超出 `--max-edge-jitter` 或 `--max-edge-jitter 0` 严格模式：验证 `passed == False` 且 `--enforce-gate` 返回非零退出码。

---

## 4. 里程碑顺序与独立可判定验收标准

| 里程碑 | 实施内容 | 独立可判定验收标准 |
| --- | --- | --- |
| **`R1` 上游 `RadRay` 窄四边形线 RHI 落地** | 在 `RadRay` 新增 `LineRasterizationMode{Default, RectangularNarrow}` 与 `DeviceFeatures::NarrowQuadrilateralLines`；完成 D3D12 `CD3DX12_PIPELINE_STATE_STREAM5` + `ID3D12PipelineLibrary1::LoadPipeline` + `GraphicsLibraryName`、Vulkan `strictLines` / `VK_EXT_line_rasterization`、RHI `DeviceValidation` 拦截与透传，以及上游 CPU/双后端 GPU 单测。 | `RadRay` Debug/Release 编译零告警；`test_radray_runtime` 与 `gpu_impl` 新增线光栅校验及双后端像素一致测试全部通过。 |
| **`M1` `Raynium` 升级锁文件与清退 `d3d12_impl` 破窗** | 更新 `native/radray.lock.json` 并准备 Debug/Release 依赖；删除 `srp_shader_library` 中的 `d3d12_impl.h`、`CreateNarrowTerrainWireframe` 与 `TerrainWireframe`；在 `MeshPassResources` 与 `ImmediatePipeline` 的 `PolygonMode::Line` 路径统一按 `NarrowQuadrilateralLines` 启用窄四边形线；扩充 `NativeWireframeTest` 跨后端对照。 | `git grep "gpu_impl" native/` 为 0 命中；Debug（含 RHI `DeviceValidation` 包装设备）与 Release 的 CTest、`nativeTestDebug`、`nativeTestRelease`、`vulkanSurfaceTestDebug`、`vulkanSurfaceTestRelease`（开启驱动校验）全部通过，其中 `NativeWireframeTest` 驻留与即时线框双后端像素逐字节一致。 |
| **`M2` HLSL 去过拟合与 `<common/rn_target.hlsli>` 收口** | 删除 `mc_terrain_transform.hlsli` 及 5 处 `precise`/双套公式过拟合补丁，统一传送门常量表与齐次投影、`mc_atlas.hlsli` 无条件细导数；抽离 `native/shaders/common/rn_target.hlsli` 并随包打入 JAR 及 `native.py` 成品校验；重编 `default.rnsp`。 | `native/shaders/` 下除 `common/rn_target.hlsli` 外 `__spirv__` 与 `precise` 均为 0 命中；`compile_shader_pack.py`、`verifyShaderPack`、`packageNativeMod`、`verifyNativePackage` 通过；双后端 `NativeGeometryVariantsTest`、`NativeFullscreenVariantsTest` 与外部松散 HLSL 引用 `<raynium:common/rn_target.hlsli>` 编译读回通过。 |
| **`M3` 对称 3×3 邻域视觉门禁、实机全量验收与文档同步** | 升级 `tools/validate_visual.py` 与 `test_validate_visual.py` 落地对称 3×3 包络统计及 `--enforce-gate`；执行双后端 `test_world_integration.py`、11 份配置（86 场 + 37 张导出图）视觉回归与 Tideworn 原存档基准；按落地源码同步 `doc/architecture/{terrain-rendering,shader-pack}.md` 与 `doc/guide/build-test.md`。 | Python 单测全过；11 组全矩阵在 `validate_visual.py --enforce-gate`（默认 `--max-edge-jitter 16`）下 D3D12 与 Vulkan 均为 123/123 `passed == true`（`outlierPixels == 0`）且无 GPU 校验/解码错误；Tideworn 预热后 `linearOverflowCallsPerBatch == 0`；`clang-format --dry-run --Werror`、`python tools/check_docs.py` 与 `git diff --check` 零错误通过。 |
