# Luisa 上游无关 ABI 算法全量接入与自研管线级 RHI 绑定 ABI 实施计划

- **制定日期**：2026-12-24
- **代码基线**：Luciora M3.0 工作树（基于 `af2f687`，已落地 [场景 ABI v12](../../../native/include/luciora/bridge.h) + [GPU ABI 78](../../../rhi/include/luciora/gpu.h) 及 14 个内置着色程序）
- **锁定依赖**：[dependencies.lock.json](../../../dependencies.lock.json)（RadRay `57bef5d24e1b2c5b6826273bc1969c24b1b1e902` · LuisaCompute `97b669231ee571858f73f9ef3f3a74a11d54e7a6`）
- **关联记录**：[桌面管线方向锁定与 M3.0 可扩展基座松绑实施计划](2026-12-24-pipeline-direction-and-m3-extensibility-foundation-plan.md) · [桌面高保真渲染管线基座就绪度审计与 HPC 数据驱动基础设施思考记录](2026-12-24-desktop-pipeline-readiness-and-hpc-infrastructure-audit.md) · [LuisaCompute 着色器栈迁移验收与 Tideworn 逐场归因（GPU ABI 74）](2026-12-22-luisa-shader-migration-verification.md)
- **文档性质**：针对 M3.0 收官后本仓着色器编译栈（`luciora_compiler`）仍手写中后端控制流/类型/寻址逻辑及双处分裂资源声明的问题，基于 `external/LuisaCompute`（`97b6692`）源码核查定稿的**编译器收敛与自研管线级 RHI 绑定 ABI 实施计划**。**归档时尚未实施文中代码变更，所有检查与量化指标均为待执行验收门禁。**

---

## 目录

1. [问题背景、源码核查事实与架构决策](#1-问题背景源码核查事实与架构决策)
2. [工作包 W1：`native/luisa` SDK 导出上游后端静态库与头文件](#2-工作包-w1nativeluisa-sdk-导出上游后端静态库与头文件)
3. [工作包 W2：统一外部捕获式 RHI DSL 资源句柄](#3-工作包-w2统一外部捕获式-rhi-dsl-资源句柄)
4. [工作包 W3：仿照 Luisa 的管线级 RHI 绑定 ABI 规划器](#4-工作包-w3仿照-luisa-的管线级-rhi-绑定-abi-规划器)
5. [工作包 W4：全量接入上游 XIR 中端调度与双端 `Callable` 合法化](#5-工作包-w4全量接入上游-xir-中端调度与双端-callable-合法化)
6. [工作包 W5：薄发射层对接上游后端核心算法、内置着色器迁移与验证门禁](#6-工作包-w5薄发射层对接上游后端核心算法内置着色器迁移与验证门禁)

---

## 1. 问题背景、源码核查事实与架构决策

### 1.1 现状痛点与 `LuisaCompute` 上游源码核实

M3.0 的 `W1` 已使本仓着色器回归 `Kernel` / `RasterStageKernel` 原生签名并跑通 14 个内置程序，但审计 [xir_rhi_compiler.cpp](../../../rhi/src/shader/xir_rhi_compiler.cpp)、[dsl_rhi_intrinsics.h](../../../rhi/include/luciora/shader/dsl_rhi_intrinsics.h)、[xir_dxil_emitter.cpp](../../../rhi/src/shader/xir_dxil_emitter.cpp)（1,216 行）与 [xir_spirv_emitter.cpp](../../../rhi/src/shader/xir_spirv_emitter.cpp)（1,318 行）后，仍有四处结构性负担会在 M3.1～M3.3 编写复杂材质、Compute Culling 与水体/TAA 着色器时放大：

1. **大量与绑定 ABI 无关的成熟算法被上游现成实现，却未接入本仓**：
   - 在已链接的 `luisa-compute-xir` 中，[xir_rhi_compiler.cpp](../../../rhi/src/shader/xir_rhi_compiler.cpp) 仅调用了 7 个基础 Pass，未启用上游 `dxil_codegen/normalize.cpp` 与 `spirv_codegen/utils.cpp` 标准调度中的 `create_post_inline_cleanup_pipeline`（含 `sroa`、`defer_local_aggregate_load`、`local_store_forward`、`fuse_consecutive_buffer_reads`、`dead_store_elimination`、`separate_const_offset_from_gep`、`trace_gep`）、`scalarizer`、`promote_ref_arg`、`hoist_constant_array`、`early_return_elimination`、`fix_self_referential`、`reconstruct_ray_query_loop` / `lower_ray_query_to_loop` 及 `UniformityAnalysis`。
   - 在 `external/LuisaCompute/src/backends/common/` 下，上游实际已内置两套**无图形设备/无外部 DXC/无 Vulkan SDK 依赖**的纯静态库 `luisa-compute-dxil-codegen` 与 `luisa-compute-spirv`，只是 [native/luisa/CMakeLists.txt](../../../native/luisa/CMakeLists.txt) 当初仅打包了 `xir` + `dxil-builder` + `glslang`。这两套静态库中包含了一批**与 Luisa `_Global` 运行时绑定 ABI 完全正交的核心规划与优化模块**：
     - **SPIR-V 结构化控制流与 `OpPhi` 规划器**（`lc::spirv::ControlFlowPlan` + `ControlFlowOptimizationPlan`）：完整解决嵌套 `OpSelectionMerge` 旋转、`OpLoopMerge` 单入口/单回边合法性与头块拆分、`SimpleLoop`、`OpSwitch` 落空相邻约束与跳出外层循环的合成 trampoline 块、以及跨合成块的 `DeferredPhi` 转发链。对比之下，本仓 [xir_spirv_emitter.cpp](../../../rhi/src/shader/xir_spirv_emitter.cpp) 目前既不支持 `Switch` / `SimpleLoop` / `Break` / `Continue`，又依赖在 `b.dump(words)` 后裸扫二进制字流回填 `OpPhi`。
     - **SPIR-V 结构化恢复后清理管线与 DXC 对齐不动点优化器**：`create_spirv_codegen_post_restructure_pipeline`（含单次循环降级、非活跃角色块载荷清空、聚合 Spill 恢复与审计）、`legalize_spirv_pointer_arguments`、`validate_spirv_reachable_call_graph`、`plan_spirv_aggregate_indices`、`plan_spirv_{switch,phi,variadic}_instruction`、`plan_spirv_aligned_word_access`、`plan_spirv_typed_buffer_layout`，以及支持 Fragment Quad 收敛保护预设（`raster-quad`）、FMA 收缩与事务验证回滚的 `lc::spirv::optimize_spirv` / `validate_spirv`。
     - **DXIL 类型/常量/聚合寻址规划器与公共 XIR 辅助**：`lc::dxil::DxilTypePlan`（寄存器类型、内存字镜像、保 `-0.0`/`Inf`/`NaN` 载荷的 bit-exact 常量组装）、`dxil_type_layout`、`plan_aggregate_index`、`classify_*` 方言矩阵，以及 `src/backends/common/xir/` 下的 `lc::xir_codegen::promote_read_only_arguments` / `extraction_only`（替代本仓双端手写的 `ImmutableArgAliases`）和 `lc::raster::depth_mode` / `all_paths_write_depth`。
2. **上游唯一无法直接整包调用 `compile_dxil` / `compile_spirv` 的隔阂仅在资源绑定 ABI**：
   - 上游入口将非资源参数打包进单 `t0, space0` `_Global` 缓冲（附带尾部校验字与 SPIR-V 固定 32B PushConstant buffer-bias），并假定全局三堆 Bindless + 枚举编码采样器；而 Luciora / RadRay 采用原版与 RenderPearl 兼容的 `Set 0..3` 显式 `(Set, Slot)` 多 CBuffer、自由 PushConstant、独立 `Sampler` 槽、`TexelBuffer` 与 Vulkan `SubpassInput`。
3. **本仓现有绑定接口存在单 Stage 分裂与双套 DSL 声明摩擦**：
   - 当前 VS 与 PS 各自独立运行 `ResolveStageInterface`，到运行期 [rhi_program.cpp](../../../rhi/src/shader/rhi_program.cpp) `Merge` 才拼合描述符（且 SPIR-V 侧依赖优化后重解析二进制反推 `Stage.Interface`）；
   - DSL 侧分裂为“Kernel 参数列表 + 外部 `.Bindings` 按序号盲对齐”与“外部捕获句柄 + `.ExtraResources` 重复登记”两套写法，增删参数极易错位。

### 1.2 锁定的四项设计决策

1. **零侵入子模块，全量拉入无关绑定 ABI 的中后端算法**：
   - `external/LuisaCompute` 与 `external/RadRay` 保持 **0 行改动**；通过 [native/luisa/CMakeLists.txt](../../../native/luisa/CMakeLists.txt) 将 `luisa-compute-shader-abi`、`luisa-compute-shader-cost`、`luisa-compute-dxil-codegen`、`luisa-compute-spirv` 四个静态库及其头文件装入 `LuisaCompiler` SDK。单条指令到 `dxil::Builder` / `spv::Builder` 的发射由 Luciora 薄发射层直接消费上述上游规划器完成。
2. **仿照 Luisa 自建管线级联合 RHI 绑定 ABI 规划器（`rhi_shader_abi`）**：
   - 对标上游 `lc::shader_abi` + `lc::raster::Plan` + `DxilResourcePlan` / `SpirvBindingPlan`，在编译期一次性联合规划 `Raster (VS + PS)` 与 `Compute`：校验 VS/PS Varying 衔接、合并跨 Stage `(Set, Slot)` 绑定与阶段掩码、基于 XIR 可达闭包推导读写/原子/非均匀索引/特殊寄存器/Quad 保护契约，并由冻结的 ABI Plan **唯一权威产出双端一致的 `compiler::Reflection`**（同时保留单 Stage 编译入口供独立单测使用）。
3. **DSL 资源声明统一收敛为自描述外部捕获句柄**：
   - 废除按参数位置盲对齐的 `.Bindings` 与重复登记的 `.ExtraResources`；所有 CBuffer、PushConstant、ByteBuffer/StructuredBuffer、Image/SampledTexture、Sampler、TexelBuffer、SubpassInput 统一定义为携带 `{Set, Slot, Name, ...}` 的外部句柄，在 shader lambda 或 `lc::Callable` 内直接捕获使用，底层通过 `FunctionBuilder::buffer_binding` / `texture_binding` 保持原生 AST/XIR 资源语义与跨 `lc::Callable` 自动传播。
4. **`lc::Callable` 多函数处理严格对齐上游双端策略**：
   - 不做一刀切强行全内联，而是与上游 `dxil_codegen/normalize.cpp` 及 `spirv_codegen/pointer_legalization.cpp` 完全一致：拒绝递归调用图；对跨资源/TGSM/特殊寄存器/Discard/RHI 外部内建或非标量签名（DXIL）的调用点做有界不动点特化内联 + 常规代价模型内联，合法的纯计算 `CallableFunction` 按后序（callee-before-caller）保留为 Outlined 内部函数发射。

### 1.3 架构与代码硬规则约束

严格遵守 [AGENTS.md](../../../AGENTS.md)：
- **边界与包隔离**：不触碰 [bridge.h](../../../native/include/luciora/bridge.h)（ABI v12）、[gpu.h](../../../rhi/include/luciora/gpu.h)（GPU ABI 78）与 Java 代码；`EASTL`、`vstl` 及 `luisa_codegen` 头文件严格限制在 `luciora_compiler` 静态库的 `.cpp` 私有翻译单元内，绝不泄露至公共头或 `luciora_shader` 上层。
- **C++20 规范**：`rhi/include/luciora/shader/` 与 `rhi/src/shader/` 新增/修改组件严守同名 `.h` / `.cpp` 1:1 配对、头文件自包含、非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`、禁止二段式 `Init`、全仓 Native 代码与测试严禁 `using namespace`。

---

## 2. 工作包 W1：`native/luisa` SDK 导出上游后端静态库与头文件

### 2.1 SDK 构建与安装扩展

1. **[native/luisa/CMakeLists.txt](../../../native/luisa/CMakeLists.txt)**：
   - 在 `add_subdirectory("${ext}/SPIRV-Tools" spv EXCLUDE_FROM_ALL)` 之后增加 `add_subdirectory("${LUISA_SOURCE_DIR}/src/backends/common/spirv" lc_spirv EXCLUDE_FROM_ALL)`（直接复用已构建的 `glslang`、`SPIRV-Tools-opt` 与 `spirv-tools-tables`，无需开启 `LUISA_COMPUTE_ENABLE_VULKAN`）。
   - 将 `luisa-compute-shader-abi`、`luisa-compute-shader-cost`、`luisa-compute-dxil-codegen`、`luisa-compute-spirv` 加入 `archives` 列表导出为静态库（不改变 `shared` 列表，运行期伴随动态库集合保持不变）。
   - 将 `${LUISA_SOURCE_DIR}/src/backends/common/` 下的 `dxil/dxil_codegen`、`spirv/spirv_codegen`、`xir`、`shader_abi`、`shader_cost` 目录头文件（排除 `*_pch.h`）以及顶层 `argument_block_layout.h`、`backend_print_code.h`、`env_flag.h`、`indirect_dispatch_layout.def`、`indirect_dispatch_layout.h`、`raster_pipeline_state.h`、`storage_buffer_metadata.h` 按原始相对层级安装至 `include/luisa_codegen/`，使上游头内部的 `../../shader_abi/*`、`../../xir/*` 等相对包含无需改动即可解析。
2. **[native/luisa/targets.cmake.in](../../../native/luisa/targets.cmake.in)**：
   - 为 `LuisaCompiler::luisa-compute-dxil-codegen` 追加接口包含目录 `${_sdk}/include/luisa_codegen` 与 `${_sdk}/include/luisa_codegen/dxil`；
   - 为 `LuisaCompiler::luisa-compute-spirv` 追加接口包含目录 `${_sdk}/include/luisa_codegen` 与 `${_sdk}/include/luisa_codegen/spirv`；
   - 补齐 `luisa-compute-shader-abi`、`luisa-compute-shader-cost`、`luisa-compute-dxil-codegen`、`luisa-compute-spirv` 的 `INTERFACE` 依赖链。
3. **[rhi/CMakeLists.txt](../../../rhi/CMakeLists.txt)**：
   - 在 `luciora_compiler` 中登记新增源文件 `src/shader/rhi_shader_abi.cpp`，并将 `LuisaCompiler::luisa-compute-dxil-codegen` 与 `LuisaCompiler::luisa-compute-spirv` 以 `PRIVATE` 方式链接至 `luciora_compiler`。
   - `LUCIORA_BUILD_ID` 已将 `native/luisa/CMakeLists.txt` 与 `native/luisa/targets.cmake.in` 纳入哈希输入，构建指纹自动更新。

---

## 3. 工作包 W2：统一外部捕获式 RHI DSL 资源句柄

### 3.1 自描述外部句柄体系（`dsl_rhi_intrinsics.h` / `.cpp`）

重构 [dsl_rhi_intrinsics.h](../../../rhi/include/luciora/shader/dsl_rhi_intrinsics.h) 与 [dsl_rhi_intrinsics.cpp](../../../rhi/src/shader/dsl_rhi_intrinsics.cpp)，以统一的外部捕获句柄替代旧的 `StageBinding` 位置序号配对与 `.ExtraResources`：

| 类别 | DSL 句柄类型 | 声明信息 | 设备端访问接口与底层 AST/XIR 映射 |
| --- | --- | --- | --- |
| **常量块** | `RhiUniform<T>` / `RhiPushConstant<T>` | `{Set, Slot, Name}` | `Load()` / `operator*()` 返回 `lc::Var<T>`；底层经 `FunctionBuilder::buffer_binding(Type::of<lc::Buffer<T>>(), token, tag, sizeof(T))` + 元素 `0` 读取进入 XIR，支持 `extraction_only` 按需字段投影为 CBuffer / PushConstant 加载 |
| **原始字节缓冲** | `RhiByteBuffer` / `RhiRWByteBuffer` | `{Set, Slot, Name, Count=1}` | `Read<T>(byteOffset)`、`Write<T>(byteOffset, val)`、`AtomicAdd/Min/Max/And/Or/Xor/Exchange/CompareExchange`；底层映射 `FunctionBuilder::buffer_binding(Type::of<lc::ByteBuffer>(), token, ...)` |
| **结构/类型缓冲** | `RhiBuffer<T>` / `RhiRWBuffer<T>` | `{Set, Slot, Name, Count=1}` | `Read(idx)`、`Write(idx, val)`、`Atomic(idx)`；底层映射 `FunctionBuilder::buffer_binding(Type::of<lc::Buffer<T>>(), token, ...)` |
| **纹素缓冲** | `RhiTexelBuffer` | `{Set, Slot, Name, Component, Count=1}` | `Load(index)`；底层走 `ExternalCallable("luciora_load_texel")(token, index)` |
| **直接读写图像** | `RhiImage2D<T>` / `RhiRWImage2D<T>` | `{Set, Slot, Name, Count=1}` | `Read(coord)`、`Write(coord, val)`、`Size()`；底层映射 `FunctionBuilder::texture_binding(Type::of<lc::Image<T>>(), token, 0)`，保留 `R16_UINT` / `RGBA16F` / `RGBA8` 原生类型契约 |
| **分离采样纹理与采样器** | `RhiSampledTexture2D` / `RhiSampledTexture2DArray` / `RhiSampledTextureCube` + `RhiSampler` / `RhiComparisonSampler` | `{Set, Slot, Name, Count=1}` | `Sample(smp, uv)`、`SampleLevel(smp, uv, lod)`、`SampleGrad(smp, uv, ddx, ddy)`、`SampleCmp(cmpSmp, uv, layer, ref)`；底层走携带双端注册 Token 的 `luciora_sample*` `ExternalCallable` |
| **Vulkan 子通道输入** | `RhiSubpassInput` | `{Set, Slot, Name, AttachmentIndex}` | `Load()`；底层走 `luciora_load_subpass(token)`（D3D12 路径在 ABI 规划期直接拦截报错） |

### 3.2 跨 `lc::Callable` 自动传播与固定管线占位槽保活

1. **进程内只追加句柄注册表（`RhiBindingRegistry`）**：
   - 每个句柄构造时将完整元数据（`Name`、`Kind`、`Set`、`Slot`、`Count`、`Writable`、`Comparison`、`Shape`、`Component`、`Attachment`、`ValueType`）驻留为唯一非零 `uint32_t` Token（编码进 `BufferBinding::handle` / `TextureBinding::handle` 及 `luciora_*` 常量首参）。
   - 因为 `FunctionBuilder::call(Function custom, ...)` 原生支持将子 `Callable` 的 `bound_arguments()` 自动提升至调用方（直至顶层 `RasterStage` / `Kernel`），在任意外部 `lc::Callable` 或普通 C++ 辅助函数中直接捕获上述句柄均无需手工传参，也无定义先后顺序限制。
2. **显式布局占位槽（`RetainedBindings`）**：
   - 光栅/计算规格结构体仅保留语义控制项（`PreciseMath`、`HasStageInput`、`RetainedBindings`）；像 `luciora:world_canvas` 与 `luciora:modern_resolve` 中为匹配固定管线布局而声明但未在指令中读取的槽位，通过 `RetainedBindings` 显式列出对应句柄即可保活进入 ABI 计划与 `Reflection`。

---

## 4. 工作包 W3：仿照 Luisa 的管线级 RHI 绑定 ABI 规划器

新增 1:1 配对的 `rhi/include/luciora/shader/rhi_shader_abi.h` 与 `rhi/src/shader/rhi_shader_abi.cpp`：

### 4.1 目标无关管线/阶段 ABI 规划（`RhiRasterAbiPlan` / `RhiComputeAbiPlan` / `RhiStageAbiPlan`）

1. **描述符属性与精确 XIR 用法推导（对标 `lc::shader_abi::Property` + `DxilResourcePlan`）**：
   - 从入口 `lc::Function::bound_arguments()`、可达闭包内的 `luciora_*` 外部调用以及 `RetainedBindings` 汇总全部 `RhiProperty`（按 `(Set, Slot)` 排序去重；同阶段或跨 VS/PS 同 `(Set, Slot)` 若出现名称、种类、可写性、元素类型或常量块字节数不一致，立即在编译期失败并给出明确诊断）。
   - 在优化后的 XIR 可达函数与基本块闭包上分析每个绑定的真实访问契约：`Read` / `Write` / `Atomic` / `Volatile`、`NonUniformIndexed`（结合 `lc::xir::UniformityAnalysis` 判定动态描述符数组下标）、以及 `ResourcesMayAlias`（存在 `>= 2` 个可写资源或任一 `Volatile`/原子访问时置位）。
2. **光栅阶段接口与跨阶段 Varying 衔接校验（对标 `lc::raster::Plan` + `<xir/raster_stage.h>`）**：
   - 解析 VS 输入/输出与 PS 输入/输出的 `LUISA_STRUCT` 成员及属性（`SV_Position` / `FragCoord`、`SV_VertexID`、`SV_InstanceID`、`SV_IsFrontFace`、`TEXCOORDn`、`SV_Targetn` 及 `lc::parse_raster_interpolation`）。
   - `PlanRhiRasterAbi` 在编译期逐 Location 核对 PS 每个非内建 Varying 输入是否由 VS 对应 Location 输出覆盖，且标量类型、向量宽度与插值模式兼容；不匹配直接拒绝编译。
   - 复用 `<xir/raster_stage.h>` 的 `lc::raster::depth_mode` 与 `lc::raster::all_paths_write_depth` 校验片元深度写出一致性；同时扫描 `RASTER_QUAD_DDX` / `RASTER_QUAD_DDY` 与隐式 LOD 采样（`luciora_sample2d`、`luciora_sample2d_cmp`）配合分支/`RASTER_DISCARD` 的组合，产出 `HasQuadOperations` 与 `ProtectQuadOperations`。
3. **单一权威 `Reflection` 生成**：
   - `RhiStageAbiPlan::ToReflection()` 直接由冻结的输入顶点属性、块尺寸及绑定表生成 [spirv_reflection.h](../../../rhi/include/luciora/shader/spirv_reflection.h) 的 `Reflection`，彻底消除 D3D12 与 Vulkan 因后端死变量消除差异导致的 `Stage.Interface` 不一致。

### 4.2 目标特化绑定计划（`RhiDxilBindingPlan` / `RhiSpirvBindingPlan`）

- **`RhiDxilBindingPlan`**：冻结最低所需 `luisa::dxil::ShaderModel`（默认 `6.5`，含 64-bit 原子或显式 WaveSize 时升至 `6.6`）、`RootSignatureDesc`（`Push` 映射 `root_constants`，其余映射单区间 Descriptor Table）、按 Location 排序的输入/输出 `SignatureElementDesc`（按需自动补齐 `SV_IsFrontFace` / `SV_InstanceID`）、`DisableMathRefactoring` / `DenormMode` 策略及各绑定的 DXIL 资源描述。
- **`RhiSpirvBindingPlan`**：冻结 `spv::ExecutionModel`、`ExecutionMode`（`OriginUpperLeft`、`LocalSize`、`DepthReplacing` / `DepthGreater` / `DepthLess`）、可达 `BuiltIn` 输入变量、Varying `Location` / `Flat` / `NoPerspective` 修饰符、`(DescriptorSet, Binding)` / `PushConstant` / `InputAttachmentIndex` 变量声明、由 XIR 只读证明驱动的 `NonWritable` 与原子/Volatile 驱动的 `Coherent` 修饰、经 `lc::spirv::plan_spirv_typed_buffer_layout` 校验的缓冲字布局，以及传给 `lc::spirv::optimize_spirv` 的 `SpirvOptimizerOptions`（`protect_quad_operations`、`enable_fast_math`）。

---

## 5. 工作包 W4：全量接入上游 XIR 中端调度与双端 `Callable` 合法化

重写 [xir_rhi_compiler.h](../../../rhi/include/luciora/shader/xir_rhi_compiler.h) 与 [xir_rhi_compiler.cpp](../../../rhi/src/shader/xir_rhi_compiler.cpp)，提供管线级入口 `CompileRasterProgram`、`CompileComputeProgram`（及单阶段兼容入口 `CompileRasterStage`、`CompileComputeStage`），完整对齐上游中端与后端交接管线：

1. **AST → XIR 翻译与前端投影**：
   - `xir::ast_to_xir_translate` + `xir::xir_verify_module`；
   - 对入口函数运行 `<xir/read_only_projection.h>` 的 `lc::xir_codegen::promote_read_only_arguments`；
   - 预扫描片元 Quad 导数（含 `ddx`/`ddy` 与 `luciora_sample2d*` 隐式导数）与分支/`RASTER_DISCARD`，若需保护则配置 `OptimizationPipelineOptions`（`preserve_convergence = true`，关闭 `speculative_execution`、`if_conversion`、`jump_threading`、`loop_unswitch`、`loop_sink`、`loop_predication`、`gvn_hoist`）；
   - 运行 `xir::reconstruct_ray_query_loop_pass_run_on_module` 与 `xir::lower_ray_query_to_loop_pass_run_on_module`。
2. **结构化中端优化与解构**：
   - `xir::create_basic_optimization_pipeline(options).run(m)`；
   - `xir::promote_ref_arg_pass_run_on_module(m)`；
   - 对带指针/资源参数的 `CallableFunction` 运行 `xir::early_return_elimination_pass_run_on_function`；
   - `xir::destructure_cfg_pass_run_on_module(m)`。
3. **双端 `lc::Callable` 合法化（与上游策略 1:1 对齐）**：
   - 校验可达调用图无环（拒绝递归）；
   - **DXIL 分支**：执行有界不动点特化循环（上限 64 轮）——凡参数或返回值非标量、含 `ResourceArgument` / 非纯局部根对象的 `ReferenceArgument`、函数体内读取 `SpecialRegister`、含 `RASTER_DISCARD` / 深度写出、或调用 `luciora_*` 外部资源内建的调用点，统一收集并交由 `xir::inline_call_sites_pass_run_on_module` 内联；随后运行 `xir::inline_pass_run_on_module` 做常规代价驱动内联，存活的合法纯标量/局部指针 `CallableFunction` 保留为 Outlined 内部函数。
   - **SPIR-V 分支**：先将含 `RASTER_DISCARD` 或调用 `luciora_*` / 捕获 CBuffer 伪缓冲的 `Callable` 调用点向上特化内联，再调用上游 `lc::spirv::legalize_spirv_pointer_arguments(m, isRaster)` 与 `xir::inline_pass_run_on_module(m, {.preserve_invocation_convergence = true})`。
4. **SSA 深度优化管线**：
   - `xir::mem2reg_pass_run_on_module` → `xir::unused_callable_removal_pass_run_on_module`；
   - `xir::create_post_inline_cleanup_pipeline(options).run(m)` → `xir::dead_arg_elim_pass_run_on_module` → 二次 `xir::mem2reg_pass_run_on_module` → `xir::hoist_constant_array_pass_run_on_module`；
   - `xir::create_ssa_optimization_pipeline(options).run(m)` → `xir::dead_arg_elim_pass_run_on_module` → `xir::unused_callable_removal_pass_run_on_module` → `xir::simplify_cfg_pass_run_on_module`。
5. **目标交接合法化**：
   - **DXIL 交接**：`xir::scalarizer_pass_run_on_module` → `xir::sroa_pass_run_on_module(m, {.decompose_vectors = true})` → `xir::mem2reg_pass_run_on_module` → `xir::simplify_cfg_pass_run_on_module` → `xir::fix_self_referential_pass_run_on_module` → `xir::xir_verify_module`。
   - **SPIR-V 交接**：`xir::reg2mem_pass_run_on_module` → `xir::restructure_cfg_pass_run_on_module(m, nullptr, {.mutation_mode = IN_PLACE_DISCARDABLE})` → 上游 **`luisa::compute::spirv::create_spirv_codegen_post_restructure_pipeline().run(m)`** → `xir::fix_self_referential_pass_run_on_module` → `lc::spirv::validate_spirv_reachable_call_graph` → `xir::xir_verify_module`。

---

## 6. 工作包 W5：薄发射层对接上游后端核心算法、内置着色器迁移与验证门禁

### 6.1 SPIR-V 薄发射层重构（`xir_spirv_emitter.h` / `.cpp`）

- **结构化控制流与 `OpPhi` 全面托管给 `ControlFlowPlan`**：
  - 移除手写 `Tag::IF` / `Tag::LOOP` 及末尾二进制扫表改写 `OpPhi` 的补丁代码；
  - 对每个待发射函数（按 `validate_spirv_reachable_call_graph` 给出的后序先发射 Outlined `CallableFunction`，再发射 `@main`）构建 `lc::spirv::ControlFlowPlan::create(def)` 与 `lc::spirv::ControlFlowOptimizationPlan::create(def)`；
  - 按 `ControlFlowPlan` 预创建逻辑块、合成块（`SIMPLE_LOOP_HEADER`、`SIMPLE_LOOP_CONTINUE`、`SWITCH_DISPATCH`、`SWITCH_CONTINUE`、`EDGE_TRAMPOLINE`、`DEAD_SELECTION_MERGE`）与 `DeferredPhi` 转发节点（经 `plan_spirv_phi_instruction` 校验字长，在终结指令前解析前驱尾块值并在函数尾与物理前驱集合做双向一致性校验）；
  - 完整支持 `IfInst`、`LoopInst`（含多块 Prepare 头块自动拆分与 `LoopControlMask::Unroll`）、`SimpleLoopInst`、`SwitchInst`（经 `plan_spirv_switch_instruction` 校验并按 `case_operand_order` 发射）、`BreakInst`、`ContinueInst`、`BranchInst`、`ConditionalBranchInst`。
- **寻址、共享内存、线程组与优化器对接**：
  - 接入 `lc::spirv::plan_spirv_aggregate_indices`、`lc::spirv::plan_spirv_aligned_word_access`、`lc::xir_codegen::extraction_only`（CBuffer/PushConstant 零拷贝按需字段加载）与 `lc::xir::UniformityAnalysis`（动态描述符数组 `NonUniformEXT` 修饰）；
  - 补齐 `AllocaOp::SHARED`（`StorageClass::Workgroup` 共享内存及共享原子）、`ThreadGroupOp::SYNCHRONIZE_BLOCK`（`OpControlBarrier`）、`WARP_SIZE` / `WARP_LANE_ID` 及 Subgroup 归约/前缀/广播指令、`RASTER_SET_Z_DEPTH*`、以及完整数学/反三角/双曲/位计数/矩阵转置行列式求逆/外积/`ASSUME` 指令；
  - 发射完毕后统一通过上游 `lc::spirv::validate_spirv` 与 `lc::spirv::optimize_spirv` 完成 Vulkan 1.2 校验与优化。

### 6.2 DXIL 薄发射层重构（`xir_dxil_emitter.h` / `.cpp`）

- **类型、常量与聚合寻址全面对接 `dxil_codegen` 规划器**：
  - 接入 `lc::dxil::DxilTypePlan`（统一 bit-exact 常量发射与局部/共享内存字镜像计算）、`lc::dxil::plan_aggregate_index`（统一 GEP / EXTRACT / INSERT 常量偏移折叠与动态步长校验）、`lc::dxil::classify_*`、`lc::xir_codegen::extraction_only` 及 `lc::xir::UniformityAnalysis`（动态描述符数组 `NonUniformResourceIndex` 标记）。
- **多函数、控制流、TGSM 与 Wave/算术对等补齐**：
  - 按可达后序发射保留的 Outlined `CallableFunction`（`dx::Linkage::Internal`）及 `@main`；
  - 补齐 `IndexedBranchInst`（`B.create_switch`，经 `lc::dxil::is_dxil_switch_selector_type` 校验位宽与符号扩展）；
  - 补齐 `AllocaOp::SHARED`（`add_groupshared` TGSM 共享内存及共享原子）、`ThreadGroupOp::SYNCHRONIZE_BLOCK`（结合 `RhiDxilBindingPlan` 的 UAV 存在性精确生成 TGSM/UAV 栅栏位）、`WARP_SIZE` / `WARP_LANE_ID` 与 `dx.op.wave*` 集体原语、`SV_Depth*` 输出，以及与 SPIR-V 1:1 对等的完整数学/矩阵/位运算指令集。

### 6.3 内置着色器迁移与待执行验收门禁

1. **14 个内置程序全量迁移**：
   - 将 [builtin_output_shaders.cpp](../../../rhi/src/shader/builtin_output_shaders.cpp)（4 个程序）、[builtin_terrain_shaders.cpp](../../../rhi/src/shader/builtin_terrain_shaders.cpp)（8 个程序）、[modern_pipeline_shaders.cpp](../../../rhi/src/shader/modern_pipeline_shaders.cpp)（2 个程序）全部切换至外部捕获 RHI 句柄 + 管线级 `CompileRasterProgram`；保持所有程序的 `Id`、`Mode`、顶点属性布局与 `(Set, Slot, Name)` 反射结果 100% 兼容既有运行期调用方。
2. **编译器与 ABI 单元测试扩充（[rhi/tests/xir_rhi.cpp](../../../rhi/tests/xir_rhi.cpp)）**：
   - 断言全部 14 个内置程序在 D3D12（DXIL）与 Vulkan（SPIR-V）下均通过验证器，且双端 `Stage.Interface`（`Bindings`、`Vertices`、`BlockSize`）逐项严格相等；
   - 新增**复杂结构化控制流测试**：嵌套 `if_` + `switch_`（多 case 共享分支、跳出外层循环、`default`）+ 定长 `for` 循环（触发 `ControlFlowOptimizationPlan` 展开证明）+ 动态 `while` 循环（含 `continue_` / `break_` 与多前驱 `Phi`）；
   - 新增**双模式 `lc::Callable` 测试**：验证纯标量 `NoInline` 子函数在 DXIL/SPIR-V 中保留为 Outlined 内部函数调用，而捕获外部 RHI 句柄或返回向量的 `lc::Callable` 自动跨层传播绑定并完成调用点特化；
   - 新增**Compute 共享内存与线程组测试**：覆盖 `lc::Shared<uint32_t>`、`lc::sync_block()`、共享/缓冲原子及 CBuffer 动态数组下标按需投影；
   - 新增**管线级 ABI 负向拦截测试**：验证 VS/PS Varying Location 或类型不匹配、跨 Stage 同 `(Set, Slot)` 资源定义冲突时在编译期确定性拒绝。
3. **全链路构建与实机门禁（待执行）**：
   - `python -B tools/dependencies.py install --only luisa --config Debug --toolchain clang-cl` 与 `--config Release` 通过，且 `external/LuisaCompute`、`external/RadRay` `git status --short` 为空；
   - `python -B tools/native.py build-rhi --config Debug --toolchain clang-cl` 与 `--config Release` 零警告通过全部 4 项 CTest（`gpu.abi`、`gpu.visible_scene`、`gpu.xir_rhi`、`gpu.spirv_dxil`）；
   - 全仓扫描 `rhi/{include,src,tests}` 与 `native/{include,src}` 零 `using namespace`；
   - `.\gradlew.bat --offline check nativeTestDebug nativeTestRelease packageNativeMod verifyNativePackage` 与 `python -B -m unittest discover -s tools/tests` 全绿通过；
   - 实机运行 [tools/scene_gate.py](../../../tools/scene_gate.py) 覆盖 `luciora:vanilla` 与 `luciora:modern`（D3D12 / Vulkan），确认零驱动验证层错误且画面正常。
