> - 适用: 执行或评审基于 ABI 32 基线定稿的 SPIR-V IL 零正则 GLSL 转译架构、`POINTS` 点精灵完整契约、RenderPearl 采样维度扩展与第三方 Mod 兼容验收计划
> - 权威: 经用户授权保存的设计对齐与实施计划，不构成当前已实现契约；当前实现见 [架构地图](../../architecture/overview.md)、[Shader pack](../../architecture/shader-pack.md)、[Native runtime](../../architecture/native-runtime.md)、[互操作与加载](../../architecture/interop.md) 与 [Minecraft 接入](../../architecture/minecraft-integration.md)
> - 锚点: `native/radray.lock.json`, `native/include/raynium/bridge.h`, `native/src/shader/shader_pack_compiler.cpp`, `native/src/shader/srp_shader_pack.cpp`, `native/src/session/buffer_pool.cpp`, `native/src/session/resource_uploads.cpp`, `native/src/tape/immediate_pipeline.cpp`, `native/src/tape/immediate_pass.cpp`, `native/src/tape/immediate_draw.cpp`, `native/shaders/vanilla/strokes/strokes.hlsli`, `src/client/java/dev/raynium/client/renderpearl/GlslTranslator.java`, `src/client/java/dev/raynium/client/renderpearl/ShaderProgramCache.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuDeviceBackend.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java`, `src/client/java/dev/raynium/client/renderpearl/ShaderVariantRoutes.java`, `src/client/java/dev/raynium/bridge/SrpShaderInterface.java`

# SPIR-V IL 零正则 GLSL 转译、`POINTS` 点精灵全契约与第三方 Mod 兼容加固计划

- 原记录日期：2026-11-29
- 状态：经两轮架构访谈与源码审校确认的实施计划，归档时尚未实施。
- 基线：MC 26.3、ABI 32 工作树及 [radray.lock.json](../../../native/radray.lock.json) 锁定版上游 `RadRay`。
- 范围：在正式展开 `UniversalRenderer`（URP）特性开发前，先消除外部 GLSL 转译链的全部正则文本缝合与宏展开隐患；在 Java 侧引入无外部依赖的 SPIR-V 二进制 IL 变换层，落地“Vulkan 原生 SPIR-V 直通 + D3D12 经 SPIRV-Cross 纯 API 转 HLSL 编 DXIL”的双轨编译链；通过 `space3` 统一系统常量与 `ByteAddressBuffer` 顶点/索引拉取实现完整 `POINTS`（`gl_PointSize` / `gl_PointCoord` / 任意 `drawIndexed` / 多槽步进）契约；放开 RenderPearl 26.3 API 范围内已具备底层支撑的 `2DArray`、`CubeArray`、整数采样器与深度采样；建立面向视觉特效类与非地形优化类 Mod 的自动化及实机验证门禁。
- 来源：2026-11-29 会话对当前 Workaround 清单的源码核查、实机暴露的 `gl_PointSize` 转译断层分析及用户确认的四项核心架构决策与四项接口细节决策。

---

## 0. 路线背景、兼容边界与现状缺陷定位

### 0.1 路线优先级决策：先打穿兼容基座，再推进正式 URP

当前仓库已完成三层世界分流、C++ `VanillaRenderer` 及 18 个内置 HLSL v2 着色器家族落地，但外部着色器兼容轨主要围绕原版 133 组管线目录构建验证。若跳过兼容加固直接开发正式 URP（HDR 主颜色目标、阴影、PBR/Lit 与 Tonemapping），将在两个层面触发返工：

1. **真实 Mod 着色器语法与绘制调用方式尚未充分冲击兼容轨**：一旦走出原版目录，第三方视觉特效管线会立即触发 `GlslTranslator` 现有正则与硬编码假设（如本次已实测暴露的 `gl_PointSize` 编译失败）。
2. **自定义管线与外部 Mod 叠加契约依赖真实联调输入**：正式 URP 引入 HDR 目标后，外部 Mod 声明为 `RGBA8_UNORM` 的 `RenderPipeline`、轮廓/Gizmo 以及插入 `LevelRenderer.render` 阶段间的外部 `FramePass` 如何共享深度与合成顺序，需先在稳固的兼容基座上通过代表性 Mod 实机验证定界。

### 0.2 第三方 Mod 兼容范围边界

| Mod 类型 | 兼容策略与架构边界 |
| --- | --- |
| **视觉特效类 Mod**（主目标：自定义粒子、光效、屏幕后处理、魔法/科技渲染、HUD/世界锚点特效） | **全力兼容**。保证自定义 `RenderPipeline` 的 GLSL 100% 结构化转译，完整支持点精灵（`POINTS` / `gl_PointSize` / `gl_PointCoord`）、UBO 复杂布局与动态数组、多图层/整数/深度纹理采样，以及 `FrameGraphBuilder` 外部节点与 `PostChain` 协作。 |
| **非地形侵入型优化类 Mod**（逻辑/Tick/AI、内存与模型去重、实体/方块实体可见性剔除、动态消费者合批） | **正交兼容或安全回退**。工作在提取与提交前的剔除/去重类 Mod 天然兼容；改写 `VertexConsumer` 做 CPU 合批的优化 Mod 由现有快轨准入检查自动跳过实例化快轨，保序回退至 `CommandTape` 即时绘制轨。 |
| **侵入地形管线的渲染大修/替代类 Mod**（接管区块编译、地形上传或替换底层图形后端的模组） | **明确互斥，不做硬兼容**。此类模组与 Raynium 争夺同一区块驻留及设备后端所有权，保留清晰的边界说明。 |

### 0.3 现有 `GlslTranslator` 与点图元链路的五类源码缺陷

核查 [GlslTranslator.java](../../../src/client/java/dev/raynium/client/renderpearl/GlslTranslator.java)、[RayniumPrograms.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java)、[RayniumRenderPassBackend.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java) 与 [RayniumGpuDeviceBackend.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuDeviceBackend.java) 确认以下根因：

1. **UBO 成员改写为文件级 `#define` 宏引发标识符污染，且不支持数组**：
   - `GlslTranslator.members`（第 450～488 行）用 `BLOCK` / `MEMBER` 正则抠出 `cbuffer` 成员后，直接发射 `#define <成员名> (asfloat(RawRnBlockN[...]))`。一旦 Mod 着色器内的函数参数、局部变量或结构体字段与任一 UBO 成员同名（如 `time`、`color`、`scale`、`pos`），预处理器宏展开会直接破坏局部语法导致 DXC 编译失败；
   - `MEMBER` 正则仅匹配标量、向量和矩阵，遇到 UBO/PushConstant 内的定长数组或动态下标访问（如 `mat4 bones[joint]`、`vec4 palette[i]`）直接抛 `Unsupported HLSL block member`。
2. **`gl_PointSize` 与 `POINTS` 拓扑的硬编码假设**：
   - 非 `POINTS` 管线未开启 `SPVC_COMPILER_OPTION_HLSL_POINT_SIZE_COMPAT`（第 228 行），导致多拓扑共用 `.vsh` 或普通网格顶点着色器写入 `gl_PointSize` 时被 SPIRV-Cross 直接拒绝，管线降级为 `Pending.NULL`；
   - `POINTS` 展开（第 374～382 行）强行向用户管线注入名为 `"Globals"` 的 UBO 并硬编码读取 `RawRnBlockN[2].xy`。未绑定 Mojang `Globals` 的第三方 `POINTS` 管线在 `RayniumPrograms.resolveResources` 直接抛 `Missing shader resource Globals`；且即便绑定了 `Globals`，渲染到半分辨率离屏附件时使用主窗口 `ScreenSize` 也会算错 NDC 点宽；
   - 未支持片元读取 `gl_PointCoord`；`RayniumRenderPassBackend`（第 252～260 行）拦截 `POINTS` 时未区分 `draw` 与 `drawIndexed`（非顺序索引缓冲会被静默丢弃），`RayniumPrograms`（第 252 行）仅将 `slot == 0` 改为按实例步进。
3. **跨阶段签名、图像与内建语义强耦合 SPIRV-Cross 文本格式**：
   - `VERTEX_OUTPUT`、`PIXEL_INPUT`、`OUTPUT_FIELD`、`LOCATION_FIELD`、`IMAGE` 正则以及 `"gl_FragCoord.w = 1.0 / gl_FragCoord.w;"`、`stage_input.gl_VertexIndex` 字面量替换强绑定当前 LWJGL 内置 SPIRV-Cross 的输出排版，遇到复合插值修饰符（`nointerpolation` / `centroid` / `sample`）或升级 LWJGL 即面临静默错位或编译失败。
4. **Vulkan 目标不必要的跨语言折返**：
   - `shaderc` 已将 GLSL 编译为原生 Vulkan 1.2 SPIR-V，现有流程却将其经 SPIRV-Cross 反编译为 HLSL，再靠正则补齐 `VK_LOCATION` / `VK_BINDING` / `VK_IMAGE_FORMAT` 与 `#ifndef __spirv__` 喂给 DXC 重新编译回 SPIR-V，人为引入 `gl_FragCoord.w` 二次倒数与坐标翻转补丁。
5. **Java 前端封锁了 C++ 已就绪的多图层与整数采样能力**：
   - C++ [resource_uploads.cpp](../../../native/src/session/resource_uploads.cpp) 已实现 `Dim2DArray`、`CubeArray`、`TextureAspect::Depth` 采样视图及逐层上传，但 `RayniumGpuDeviceBackend.createTexture`（第 66 行）拒绝了 `!cube && layers != 1` 与 `CubeArray`，且转译路由仅放行浮点 `sampler2D` / `samplerCube` / `samplerBuffer`。

---

## 1. 支柱一（`P1`）：Java 侧 SPIR-V IL 变换器与双后端分流编译链

### 1.1 总体数据流与职责切分

充分利用 MC 26.3 运行时 LWJGL 已自带 `shaderc`（内含官方 `glslang` AST 前端）与 `spirv-cross`（`spvc`）的事实，在 Java 侧新建高内聚、零外部依赖的二进制 SPIR-V 模块处理包 `dev.raynium.client.renderpearl.spirv`，彻底移除全部正则表达式与字符串修补：

```text
GLSL 根源码 + 递归 include + 管线宏
  │  GlslInputs (shaderc 预处理，精确记录活跃 include 摘要)
  ▼
shaderc_compile_into_spv (Vulkan 1.2 环境，glslang 完成完整语法 AST 解析与常量折叠)
  │  原始 VS / FS SPIR-V 32-bit 指令流
  ▼
SpirvPipelineTransformer (纯 Java 二进制 SPIR-V SSA 指令流读写与结构化 Pass)
  ├─ 1. DeadVaryingPruner        : 比对 VS Output 与 FS Input Location，剥离未消费 Varying
  ├─ 2. ResourceBindingRewriter  : 拆分 OpTypeSampledImage 为独立 Texture/Sampler，分配 Group 2 槽位
  ├─ 3. EntryPointWrapper        : 包装原 @main，结构化消解 gl_PointSize / POINTS 拉取 / gl_PointCoord /
  │                                D3D12 基址 / 驻留地形淡入与逻辑顶点号重建
  └─ 4. RawBlockLoadLowerer      : 按 SPIR-V 类型树 Offset/ArrayStride/MatrixStride 将 UBO 与
                                   PushConstant 读取降级为 uint4 raw[N] 字加载 + OpBitcast
  │
  ├──► [Vulkan 路径] 直接产出变换并自检后的原生 VS / FS SPIR-V 字节码（零 HLSL 往返）
  │
  └──► [D3D12 路径] 注入 D3D12 裁剪空间 Y 翻转与基址补偿的 SPIR-V
         │  LWJGL SPIRV-Cross (仅调用 spvc 官方 API 设置资源名与入口名，零正则、零 #define)
         ▼
       标准 D3D HLSL SM 6.0 源码
         │
         ▼ (连同 Vulkan 原生 .spv 一并经现有 rn_compile_shader_pack 移交 C++)
C++ CompileShaderPack (shader_pack_compiler.cpp)
  ├─ 随包 DXC 仅编译 ShaderTargetMask::DXIL 并解码 DxilShaderArtifactView
  ├─ SpirvReflection 校验并提取预编译 Vulkan .spv 的阶段签名，与 DXIL 合并为 ShaderFamilyLayoutDesc
  └─ 写出标准双目标 .rnsp v2 包 -> 落盘至 .raynium/shader-cache/v4/<key>.zip
```

### 1.2 SPIR-V 二进制模块表示（`SpirvModule`）

SPIR-V 模块遵循 Khronos 标准物理布局（5 字定长头 + 按序排列的指令段，每条指令首字为 `(wordCount << 16) | opcode`）：

- **`SpirvModule`**：将 `IntBuffer` 解析为按段归类的可变指令表（`Capabilities`、`Extensions`、`ExtInstImports`、`MemoryModel`、`EntryPoints`、`ExecutionModes`、`DebugNames`、`Annotations`、`TypesConstantsGlobals`、`Functions`），维护 `bound` ID 分配器，支持类型去重注册、常量构造、装饰符增删及函数基本块指令插入，序列化时按规范顺序写回紧凑 `byte[]` 并执行内部结构自检（ID 上界、SSA 定义先于使用、`OpEntryPoint` 接口完整性）。
- **类型与装饰符索引**：一次性建立 `TypeId -> SpirvType`（`Void`、`Bool`、`Int`、`Float`、`Vector`、`Matrix`、`Image`、`Sampler`、`SampledImage`、`Array`、`Struct`、`Pointer`、`Function`）及成员级 `Offset` / `ArrayStride` / `MatrixStride` / `RowMajor` / `ColMajor` / `BuiltIn` / `Location` / `Component` / `DescriptorSet` / `Binding` 查询表。

### 1.3 四大结构化 IL 变换 Pass 规范

1. **跨阶段死 Varying 剥离（`DeadVaryingPruner`）**：
   - 收集 FS `OpEntryPoint` 引用的全部 `StorageClass::Input` 全局变量，计算其占用的 `(Location, Component)` 槽位集合（考虑 `dvec` / 矩阵 / 数组跨越多个连续 `Location` 的情况）；
   - 遍历 VS `OpEntryPoint` 引用的非 `BuiltIn` `StorageClass::Output` 变量：若其占用的 `Location` 在 FS 中完全未消费，将该变量的 `OpTypePointer` 与 `OpVariable` 存储类改为 `StorageClass::Private`，移除其 `Location`、`Component`、`Flat`、`NoPerspective`、`Centroid`、`Sample` 装饰符，并从 VS `OpEntryPoint` 接口变量列表中剔除。
   - 若结构体 `Output` 块同时含消费与未消费成员，先拆解为独立成员级 `Output`/`Private` 变量再裁剪。

2. **采样器拆分与绑定规范化（`ResourceBindingRewriter`）**：
   - 按 VS $\to$ FS 顺序为活跃外部资源分配稳定的紧凑序号 `index`（同名跨阶段资源共享同一 `index`，校验跨阶段类型兼容）：
     - **UBO（`StorageClass::Uniform` 且带 `Block` 装饰符）**：绑定至 `DescriptorSet = 2, Binding = 2 * index`，调试名设为 `RnBlock<index>`；
     - **Push Constant（`StorageClass::PushConstant`）**：保留单块（最多 128B，受设备 `maxPushBytes` 约束），调试名设为 `RnPush`（D3D12 分支在 `spvc` 中通过 `spvc_compiler_set_decoration` 映射至 `space3, b0` 以匹配 `CompileShaderPack` 的 `"pushConstants": ["RnPush"]` 策略）；
     - **采样图像（`UniformConstant` 的 `OpTypeSampledImage`）**：
       - 若底层 `OpTypeImage` 的 `Dim == Buffer`（`samplerBuffer` / `isamplerBuffer` / `usamplerBuffer`）：将该变量直接替换为底层 `OpTypeImage` 变量，绑定至 `DescriptorSet = 2, Binding = 2 * index`，根据管线 `BindGroupLayout` 声明的 `GpuFormat` 写入精确 SPIR-V `ImageFormat` 操作数（如 `R8i`、`R32ui`、`Rgba16f` 等），并将 `OpImageFetch` 从 `OpSampledImage` 解包改为直接作用于 `OpTypeImage`；
       - 若底层 `OpTypeImage` 为 `2D` / `Cube`（含 `Arrayed = 0/1` 及浮点/有符号/无符号采样类型，或深度采样）：在 IL 中拆分为两个 `UniformConstant` 全局变量——`RnTexture<index>`（`OpTypeImage`，`DescriptorSet = 2, Binding = 2 * index`）与 `RnTexture<index>State`（`OpTypeSampler`，`DescriptorSet = 2, Binding = 2 * index + 1`），将原 `OpLoad %SampledImage %combined` 替换为分别加载图像与采样器后执行 `OpSampledImage`（若存在 `OpImage` 提取裸纹理用于 `OpImageQuerySizeLod` / `OpImageFetch`，直接转发至加载出的 `%image`）。

3. **UBO / PushConstant 原始 `uint4[]` 加载降级（`RawBlockLoadLowerer`）**：
   - 将每个 UBO 与 PushConstant 块的类型统一替换为标准无歧义布局：`struct RnBlockN { uint4 raw[ceil(blockBytes / 16)]; }`（在 SPIR-V 中为带 `ArrayStride = 16` 的 `OpTypeArray(v4uint, words)`，外包 `Offset = 0` 的单成员 `Block` 结构体）。
   - 遍历函数体内所有根指针指向原 UBO / PushConstant 变量的 `OpAccessChain` / `OpInBoundsAccessChain` 及其下游 `OpLoad`（若存在多级 `OpAccessChain` 或 `OpCopyObject` 先沿 SSA 链展开合并）：
     - 静态累加结构体成员的字节 `Offset`，对数组下标 `idx` 生成字节偏移指令 `byteOffset += idx * ArrayStride`（常量下标直接在编译期折叠为字面量常量，动态变量下标发射 `OpIMul` + `OpIAdd`）；
     - 对标量与向量加载：计算 `vecIndex = byteOffset >> 4` 与字内通道偏移 `(byteOffset >> 2) & 3`（常量偏移直接发射 `OpVectorExtractDynamic` / `OpCompositeExtract` / `OpVectorShuffle`，动态偏移通过 `vecIndex` 加载 `v4uint` 后按通道位运算或动态提取），再对目标类型（`float` / `int` / `bool`）执行 `OpBitcast`（`bool` 按非零比较 `OpINotEqual(..., 0u)` 还原）；
     - 对矩阵加载：按 `MatrixStride` 与 `RowMajor` / `ColMajor` 装饰符逐列（SPIR-V 矩阵统一为列向量复合体）加载各向量后执行 `OpCompositeConstruct`（若成员为 `RowMajor`，先加载各行向量再在 SSA 中转置组装为列矩阵）；
     - 对结构体或定长数组整体值加载（如 `MyStruct s = ubo.sub;`）：递归按叶子标量/向量/矩阵加载后用 `OpCompositeConstruct` 组装完整复合值。
   - **收益**：在 Vulkan 与 D3D12 两端共享完全一致的字节级读取语义，100% 支持嵌套结构体与动态数组下标，SPIRV-Cross 反编译出的 HLSL 仅含纯粹的 `RnBlockN.raw[...]` 表达式，彻底杜绝 `#define` 宏冲突。

4. **入口函数包装与内建语义消解（`EntryPointWrapper`）**：
   - 将原入口函数 `main` 移出 `OpEntryPoint` 并重命名为内部函数 `rn_user_main()`，新建外层入口函数 `VSMain` / `PSMain`：
   - **任意拓扑 `gl_PointSize` 兼容**：
     - 非 `POINTS` 管线：若 VS 存在 `BuiltIn PointSize` 输出变量，直接将其转为模块级 `StorageClass::Private` 浮点变量并删去 `BuiltIn` 装饰符，原着色器任意位置的读写均合法保留而对外签名零暴露；
   - **D3D12 专用分支处理**（仅作用于送往 `spvc` 的 D3D12 SPIR-V 副本）：
     - 若非 `POINTS` 管线读取了 `BuiltIn VertexIndex` 或 `BuiltIn InstanceIndex`：在非驻留模式下声明 `RnDrawParams`（`DescriptorSet = 3, Binding = 1`），在外层 `VSMain` 开头读取硬件 `VertexIndex`/`InstanceIndex` 加上 `firstVertex`/`firstInstance` 写入降为 `Private` 的原内建变量，再调用 `rn_user_main()`；
     - 在外层 `VSMain` 末尾（包括 `POINTS` 角点展开之后）对最终 `BuiltIn Position` 执行 `pos.y = -pos.y`；
   - **驻留地形 `vanilla_compat`（`mask = 1`）分支处理**：
     - 将 `ChunkVisibility` 输入属性在 IL 层由 `float` 改为 `uint` 时间戳，注入 `RnTerrainFrame`（`DescriptorSet = 0, Binding = 0`）淡入系数计算；若原着色器读取 `VertexIndex` 或 `InstanceIndex`，注入 `TEXCOORD6`（`uint4 rnDrawIds`）与 `RnOriginalQuads`（`DescriptorSet = 0, Binding = 1`）逻辑顶点重建，完全替代原 `withResidentVisibility` 与 `addBase` 文本拼接。

---

## 2. 支柱二（`P2`）：C++ 混合包组装与磁盘缓存 v4 升级

### 2.1 扩展 `CompileShaderPack` 支持预编译 Vulkan SPIR-V 阶段

遵循“复用现有 `rn_compile_shader_pack` C ABI 入口、保持内置离线包流程不变”的确认设计，扩展 [shader_pack_compiler.cpp](../../../native/src/shader/shader_pack_compiler.cpp)：

1. **描述符扩展协议**：
   - Pass JSON 对象新增可选对象字段 `"spirv"`：
     ```json
     {
       "lightMode": "raynium:immediate",
       "source": "d3d12.hlsl",
       "spirv": {
         "vertex": "vulkan.vs.spv",
         "pixel": "vulkan.fs.spv"
       }
     }
     ```
   - `SamePassShader` 判等同步纳入 `"spirv"` 字段，确保 `raynium:immediate` 与 `raynium:vanilla_compat`（`mask = 0`）继续共享同一编译家族。
2. **新增 `native/include/raynium/shader/spirv_reflection.h` 与 `native/src/shader/spirv_reflection.cpp`（严格 1:1 配对）**：
   - 从 `input.Sources` 查找预编译 `.spv` 字节流，校验非空、4 字节对齐、SPIR-V 魔数 `0x07230203`、阶段执行模型（`Vertex` / `Fragment`）与唯一入口点名；
   - 沿入口函数调用图求可达全局变量闭包，提取：
     - `VertexInputs`（`Semantic = "TEXCOORD"`, `SemanticIndex = Location`, `Location`, `ComponentKind`, `ComponentCount`）；
     - `ActiveBindings`（`(GroupSlot = DescriptorSet, BindingId = Binding)`）及各自对应的资源种类（`CBuffer`、`Texture`、`TypedBuffer`、`ReadOnlyStorageBuffer`、`Sampler`）与缓冲区字节大小；
     - `ActivePushConstants`（块字节大小）。
3. **双目标家族合并与一致性门禁**：
   - 当 Pass 含 `"spirv"` 时，随包 DXC 请求设为 `ShaderTargetMask::DXIL`（仅编译一趟 DXIL），通过 `radray::shader::ReflectShaderFamily` 生成含 `DXIL` 目标接口的初始 `ShaderFamilyLayoutDesc`；
   - 将 `SpirvReflection` 提取出的 `SPIRV` 目标接口填入 `Variants[0].SPIRV`；对仅在 SPIR-V 活跃而 DXIL 因死代码消除未出现（或反之）的绑定项补全 `SharedLayout.Groups` / `PushConstants` 并核查同 `(GroupSlot, BindingId)` 的 `BindingKind` 一致性；
   - 最终调用 `radray::shader::ValidateShaderFamilyLayoutDesc` 做完整性把关，通过后写入 `.rnsp` v2（`WriteSrpShaderPack` 自身已同时校验 `DXBC` 与 `\x03\x02\x23\x07` 魔数及接口合法性）。

### 2.2 缓存目录与版本隔离

- [ShaderProgramCache.java](../../../src/client/java/dev/raynium/client/renderpearl/ShaderProgramCache.java) 磁盘缓存路径由 `.raynium/shader-cache/v3` 切换至 `.raynium/shader-cache/v4`，缓存键策略字符串更新为新 SPIR-V IL 管线版本，天然隔离历史缓存产物。
- 移除 `GlslTranslator.java` 中全部 `Pattern` 正则常量与文本替换辅助方法，精简为驱动 `SpirvPipelineTransformer` 与 `spvc` 官方 C API 的薄协调器。

---

## 3. 支柱三（`P3`）：`space3` 系统参数与完整 `POINTS`（点精灵）执行模型

### 3.1 缓冲 SRV 能力与硬件对齐处理

1. **零拷贝开启缓冲只读资源用途**：
   - 在 [buffer_pool.cpp](../../../native/src/session/buffer_pool.cpp) `BufferPool::Allocate` 中，当缓冲声明 `RN_BUFFER_VERTEX` 或 `RN_BUFFER_INDEX` 时一并附带 `radray::gpu::BufferUse::Resource`（D3D12 常规堆/上传堆 SRV 与 Vulkan `STORAGE_BUFFER_BIT` 均不改变内存域，也不产生额外拷贝）。
2. **跨后端 Storage Buffer 偏移对齐保障**：
   - Vulkan 硬件对 `ReadOnlyStorageBuffer` 切片偏移有 `minStorageBufferOffsetAlignment`（常见为 16～256 字节）约束，而 RenderPearl 传入的 `GpuBufferSlice.offset()` 或索引偏移可能仅按 2/4 字节对齐。
   - 在 `ImmediateDraw` 绑定 `POINTS` 拉取缓冲时，按设备 `storage_offset_alignment` 将 `RDGBufferSlice.Offset` 向下对齐：`alignedOffset = rawOffset & ~(alignment - 1)`，并将余数 `byteDelta = uint32_t(rawOffset - alignedOffset)` 写入本批 `RnDrawParams` 系统常量缓冲，着色器在拉取字节偏移时加上 `byteDelta`，保证双后端驱动校验层零对齐告警。

### 3.2 `Group 3`（`space3`）系统绑定契约

将原仅用于 D3D12 8B 基址补偿的 `RnDrawBases` 扩展为统一的 `Group 3` 绘制系统参数集（普通非 `POINTS` 管线仍仅在 D3D12 且消费 `VertexIndex`/`InstanceIndex` 时按需启用；`POINTS` 管线在双后端启用）：

- **`Group 3, Binding 1` — `RnDrawParams`（256B 对齐动态常量缓冲切片）**：
  ```text
  offset  0: int32   firstVertex        // draw 为 first，drawIndexed 为 baseVertex
  offset  4: uint32  firstInstance      // 起始实例号
  offset  8: float   invTargetWidth     // 1.0f / float(Pass->_width)，取当前 Pass 附件 mip 真实像素宽
  offset 12: float   invTargetHeight    // 1.0f / float(Pass->_height)，取当前 Pass 附件 mip 真实像素高
  offset 16: uint32  indexByteOffset    // 索引切片对齐余数 + firstIndex * indexBytes
  offset 20: uint32  indexStride        // 0 = 非索引 draw, 2 = UINT16, 4 = UINT32
  offset 24: uint32  pointsPerInstance  // 单实例原始点数量 count
  offset 28: uint32  reserved
  offset 32..95: uint32 vertexByteOffsets[16] // 各顶点槽切片对齐余数（仅活跃槽读取）
  ```
  - `RasterPassTargets` 携带当前光栅 Pass 的真实物理目标宽高 `_width`、`_height`（与 `encoder.SetViewport` 完全一致），彻底淘汰对用户 `Globals` UBO 的依赖，同时修正半分辨率/离屏目标上的点精灵像素尺寸。
- **`Group 3, Binding 2` — `RnPointIndices`（`ByteAddressBuffer` / 只读存储缓冲，仅 `POINTS` 管线声明）**：
  - `drawIndexed` 时绑定当前索引缓冲的对齐切片；线性 `draw` 时绑定渲染器持有的 4 字节零占位缓冲。
- **`Group 3, Binding 3 + slot` — `RnPointVertex<slot>`（`ByteAddressBuffer`，仅 `POINTS` 管线为活跃顶点槽声明）**：
  - 编译期已知 `RenderPipeline.getVertexFormatBindings()` 中每个活跃属性所在的 `slot`、`stepRate`（`0` 按点 / `1` 按实例）、槽 `stride`、属性字节 `offset` 与 `GpuFormat`；
  - `SpirvPipelineTransformer` 在外层 `VSMain` 中生成精确拉取与解包指令（使用 SPIR-V 标准扩展指令 `UnpackUnorm4x8`、`UnpackSnorm4x8`、`UnpackUnorm2x16`、`UnpackSnorm2x16`、`UnpackHalf2x16` 及位段提取处理全部 8/16/32 位属性格式）：
    - 硬件绘制调用统一转换为 `Draw(6 * count, instances, 0, 0)`（硬件 IA 顶点布局置空）；
    - `rawVid = SV_VertexID`，`corner = rawVid % 6`，`pointInDraw = rawVid / 6`，`logicalInstance = firstInstance + SV_InstanceID`；
    - 若 `indexStride == 0`：`logicalVertex = firstVertex + int(pointInDraw)`；否则从 `RnPointIndices` 在 `indexByteOffset + pointInDraw * indexStride` 处读取 16 位无符号或 32 位无符号索引，计算 `logicalVertex = int(fetchedIndex) + firstVertex`；
    - 按槽 `stepRate` 选择 `uint(logicalVertex)` 或 `logicalInstance` 乘以槽 `stride` 加上 `vertexByteOffsets[slot] + attrOffset` 拉取各顶点属性并填入原入口输入变量；
    - 调用原 `rn_user_main()` 后，读取 `gl_PointSize`（未写入时默认 `1.0f`），按 6 角点表 `{(-1,-1),(1,-1),(1,1),(1,1),(-1,1),(-1,-1)}` 偏移 `clip.xy += cornerOffset * max(pointSize, 0.0) * float2(invTargetWidth, invTargetHeight) * clip.w`；
    - 若 FS 消费 `gl_PointCoord`，同步在空闲 `Location` 输出 `float2(cornerOffset.x * 0.5 + 0.5, 0.5 - cornerOffset.y * 0.5)`（左上 `(0,0)`、右下 `(1,1)`，严格匹配 Vulkan 与 OpenGL 点精灵纹理坐标方向）。

### 3.3 内置 `DEBUG_POINTS`（`raynium:strokes`）同步收敛

- 更新 [strokes.hlsli](../../../native/shaders/vanilla/strokes/strokes.hlsli) 与 [strokes.shader.json](../../../native/shaders/vanilla/strokes/strokes.shader.json) 中的 `STROKE == POINT` 四个变体（正向与三阶段 OIT），接入同一套 `Group 3` `RnDrawParams` + `RnPointIndices` + `RnPointVertex0` 拉取约定（同时移除 `STROKE == POINT` 对 `Globals` 的绑定要求，由管线路由自动兼容）。
- [RayniumRenderPassBackend.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java) 不再将 `POINTS` 改写为 `instances = count` 或抹除 `indexBuffer`，仅标记点图元绘制并透传真实 `kind`（线性/索引）、`count`、`instances`、`first`、`baseVertex`、`firstInstance` 与顶点/索引绑定，使内置与外部 `POINTS` 共享唯一录制与执行模型。

---

## 4. 支柱四（`P4`）：RenderPearl 26.3 采样器与多图层纹理全维度放开

在不虚设 RenderPearl 26.3 前端无创建入口的 3D 纹理的前提下，打通现有 API 与 C++ `resource_uploads.cpp` 已具备的全部采样维度：

1. **设备层放行 `2DArray` 与 `CubeArray` 纹理创建**：
   - 修改 [RayniumGpuDeviceBackend.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuDeviceBackend.java)：
     - 读取 `NativeDeviceInfo` 已导出的 `max_array_layers`（当前 `bridge.h` `rn_device_info` 第 258 行已包含该字段，补充 Java `NativeDeviceInfo` 读取访问器）；
     - `cube == false` 时允许 `1 <= layers <= maxArrayLayers`；
     - `cube == true` 时允许 `layers >= 6 && layers % 6 == 0 && layers <= maxArrayLayers && w == h`。
2. **绑定校验与转译路由矩阵扩展**：
   - 扩展 `SpirvPipelineTransformer`、[ShaderVariantRoutes.java](../../../src/client/java/dev/raynium/client/renderpearl/ShaderVariantRoutes.java)、[RayniumPrograms.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java) 与 `RayniumRenderPassBackend.writeUniforms` 支持以下全部组合：
     - `sampler2D` / `isampler2D` / `usampler2D`：匹配非 Cube 且 `layers == 1` 的纹理（浮点采样器同时允许绑定颜色浮点/归一化格式与 `D32_FLOAT` / `D24_UNORM_S8_UINT` / `D32_FLOAT_S8_UINT` / `D16_UNORM` 深度纹理；整数采样器严格核对纹理格式为对应 `SINT` / `UINT` 且采样器过滤模式为 `NEAREST`）；
     - `sampler2DArray` / `isampler2DArray` / `usampler2DArray`：匹配非 Cube（支持 `layers >= 1` 的 `Dim2DArray` 视图；注意当 `layers == 1` 的纹理绑定到 `sampler2DArray` 时，`GetSamplingView` 按绑定所需的 `Dim2DArray` 请求视图以兼容单层数组纹理）；
     - `samplerCube` / `isamplerCube` / `usamplerCube`：匹配 `CUBE` 且 `layers == 6` 的纹理；
     - `samplerCubeArray` / `isamplerCubeArray` / `usamplerCubeArray`：匹配 `CUBE` 且 `layers >= 6 && layers % 6 == 0` 的纹理；
     - `samplerBuffer` / `isamplerBuffer` / `usamplerBuffer`：匹配 `UniformType.TEXEL_BUFFER` 及声明的 `GpuFormat`。
   - 为 `rn_world_binding`（48B 定长记录）中的 `sampling` / `format` 标志位预留维度预期位（`2D` / `2DArray` / `Cube` / `CubeArray`），使 `GetSamplingView` 即使面对 `layers == 1` 的 2D 数组纹理或 `layers == 6` 的单元素 CubeArray 纹理也能创建精确匹配的 `TextureDimension` SRV。

---

## 5. 实施里程碑与验收门禁

### 5.1 里程碑拆分（`M1` ～ `M4`）

- **`M1`：Java `spirv` 二进制模块读写器、四大 IL Pass 与纯 JVM 单元测试**
  - 实现 `SpirvModule`、`DeadVaryingPruner`、`ResourceBindingRewriter`、`RawBlockLoadLowerer`、`EntryPointWrapper`；
  - 编写无需 GPU 的纯 JVM 测试套件（`./gradlew test`），覆盖：
    - UBO / PushConstant 嵌套结构体、`std140`/`std430` 矩阵（`mat2`、`mat3`、`mat2x3`、`row_major`）、定长数组与**动态变量下标数组**读取；
    - 局部变量、函数参数、结构体字段与 UBO 成员完全同名的零冲突编译；
    - VS 输出多组未消费 Varying（含数组、`flat int`、`noperspective`、`centroid`）的精确裁剪；
    - 非 `POINTS` 拓扑在分支与子函数中写入 `gl_PointSize` 的消解；
    - `POINTS` 入口拉取指令生成与 `gl_PointCoord` 自动配对插值；
    - 每次变换输出均通过 `SpirvModule` 结构校验与 `spvc` 解析校验。

- **`M2`：C++ 混合 `.rnsp` v2 打包接入、缓存升级至 v4 与正则清零**
  - 实现 `spirv_reflection.h/.cpp` 并扩展 `shader_pack_compiler.cpp` 支持 `"spirv"` 预编译阶段合并；
  - 重写 `GlslTranslator.java` 对接 `SpirvPipelineTransformer`，删除全部正则替换与文本补丁，将 `ShaderProgramCache` 升级至 `.raynium/shader-cache/v4`；
  - 验收：C++ `ctest`、`NativeShaderCompilerTest`、`NativeTerrainOverrideTest`、`NativeFullscreenVariantsTest`、`NativeGeometryVariantsTest`（全部原版管线的内置 HLSL vs 转译 GLSL 双后端像素对照）在 D3D12 与 Vulkan 开启 `rhiValidation=true` 下 100% 通过。

- **`M3`：`space3` 完整 `POINTS` 执行模型与全维度采样器落地 + 合成特效 Mod 测试矩阵**
  - 落地 `BufferPool` SRV 标志、`RnDrawParams`（含真实 Pass 宽高与 Storage Buffer 对齐余数）、`ImmediateDraw` 点拉取绑定、内置 `strokes` 点变体同步，以及 `2DArray` / `CubeArray` / `[iu]sampler*` / 深度纹理采样；
  - 新增 `@Tag("native")` 双后端测试 `NativeModShaderCompatTest`，逐项像素读回断言并要求驱动校验层零错误/零警告：
    1. 非 `POINTS` 管线（`TRIANGLES` / `QUADS`）写入 `gl_PointSize` 正常编译与绘制；
    2. **不声明 `Globals` UBO** 的自定义 `POINTS` 管线，在主目标与半分辨率离屏目标上分别执行线性 `draw`、非顺序 `SHORT`/`INT` `drawIndexed`（如索引 `[5, 2, 7]`）、双槽混合步进（`slot 0` 顶点 + `slot 1` 实例）与多实例绘制，结合动态 `gl_PointSize` 与 `gl_PointCoord` 圆形遮罩裁剪，D3D12 与 Vulkan 读回像素完全一致；
    3. 含动态下标骨骼矩阵数组 `mat4 bones[16]`、嵌套结构体数组及同名局部变量 `time`/`color` 的自定义特效着色器双后端像素一致；
    4. `sampler2DArray`（含 `layers == 1` 与 `layers == 4`）、`samplerCubeArray`（`layers == 12`）、`usampler2D` / `isampler2D` 整数纹素读取，以及读取 `D32_FLOAT` 场景深度附件做软粒子衰减的半透明特效管线双后端像素一致；
    5. 在世界 `FrameGraphBuilder` 阶段间插入读写主颜色与深度的模拟外部 Mod `FramePass` 不断链。

- **`M4`：全量视觉回归、MC 26.3 代表性 Mod 实机联调与当前文档同步**
  - 执行全套自动化门禁：Debug / Release 双配置构建、`ctest`、`./gradlew check nativeTest`、双后端 86 场 `tools/validate_visual.py --enforce-gate` 零回归；
  - **MC 26.3 代表性 Mod 实机联调门禁**：选取当前已发布 MC 26.3 版本的代表性视觉特效类 Mod 与非地形侵入型优化类 Mod 组合装入测试运行目录，在 D3D12 与 Vulkan（均开启 `rhiValidation=true`）下分别测试 `raynium:vanilla` 与 `raynium:test_urp` 模式进档游玩：验证自定义管线编译零异常（无非预期 `Pending.NULL`）、特效画面正常、驱动校验层零报错，且自定义 `VertexConsumer` 合批能平滑回退至动态绘制轨；
  - 实施完成后，按实际落地代码同步更新 [shader-pack.md](../../architecture/shader-pack.md)、[native-runtime.md](../../architecture/native-runtime.md) 与 [interop.md](../../architecture/interop.md)，并执行 `python tools/check_docs.py` 与 `git diff --check`。
