# 桌面管线方向锁定与 M3.0 可扩展基座松绑实施计划

- **制定日期**：2026-12-24
- **代码基线**：Luciora `af2f687`（代码树对应 `4384e24`；[场景 ABI v11](../../../native/include/luciora/bridge.h) + [GPU ABI 77](../../../rhi/include/luciora/gpu.h)）
- **锁定依赖**：[dependencies.lock.json](../../../dependencies.lock.json)（RadRay `57bef5d24e1b2c5b6826273bc1969c24b1b1e902` · LuisaCompute `97b669231ee571858f73f9ef3f3a74a11d54e7a6`）
- **关联记录**：[桌面高保真渲染管线基座就绪度审计与 HPC 数据驱动基础设施思考记录](2026-12-24-desktop-pipeline-readiness-and-hpc-infrastructure-audit.md) · [Pre-M3 经典半透明收官与 `205fa8e` 验收](2026-12-23-managed-translucency-verification.md) · [M3 前基座加固验收](2026-12-23-pre-m3-foundation-hardening-verification.md) · [分层能力解耦、纯原版激进主攻与多模组零信任兼容架构设计记录](2026-12-22-capability-decoupling-and-multimod-compatibility-architecture.md)
- **文档性质**：基于 [12-24 基座就绪度审计](2026-12-24-desktop-pipeline-readiness-and-hpc-infrastructure-audit.md) 开展二次路线重审后定稿的**全局渲染方向基线**与 **M3.0 可扩展基座松绑文件级实施计划**。**归档时尚未实施文中代码变更，所有检查与量化指标均为待执行验收门禁。**

---

## 目录

1. [路线重审与全局方向锁定（Direction Recalibration & Locked Spine）](#1-路线重审与全局方向锁定direction-recalibration--locked-spine)
2. [M3.0 目标边界与五项核心接口契约](#2-m30-目标边界与五项核心接口契约)
3. [工作包 W1：回归 Luisa 原生参数/XIR 指令栈与模块化管线着色器](#3-工作包-w1回归-luisa-原生参数xir-指令栈与模块化管线着色器)
4. [工作包 W2：双端场景扩展契约（ABI v12）与 `Opcode::Scene` TLV 子流协议](#4-工作包-w2双端场景扩展契约abi-v12与-opcodescene-tlv-子流协议)
5. [工作包 W3：管线完全主权模型、有状态会话与几何/PSO 选择脱钩](#5-工作包-w3管线完全主权模型有状态会话与几何pso-选择脱钩)
6. [工作包 W4：管线自定 JSON 热配置透传、真 HDR 色调映射与 AOV 观测闭环](#6-工作包-w4管线自定-json-热配置透传真-hdr-色调映射与-aov-观测闭环)
7. [施工次序与待执行验收门禁](#7-施工次序与待执行验收门禁)

---

## 1. 路线重审与全局方向锁定（Direction Recalibration & Locked Spine）

### 1.1 对前序横向大基建次序的纠偏与源码核实事实

[12-24 审计记录](2026-12-24-desktop-pipeline-readiness-and-hpc-infrastructure-audit.md) 准确盘点了底层短板与桌面 IMR 硬件方向，但其第 5 节建议的“Step 1 一次性补齐全套 XIR 指令集与全局 Bindless → Step 2 管线框架 → Step 3 全量几何重编码与体素/发光体场 → Step 4 最后写管线算子”属于**横向前置铺摊子**：在缺乏真实渲染 Pass 消费端验证的情况下超前扩写编译器和上游 RHI，既拉长无画面产出的空窗期，又容易制造与最终数据布局错位的悬空抽象。

经直接核查锁定上游与本仓源码，真实能力边界如下：

1. **`LuisaCompute` 上游编译器层已具备绝大多数表达能力，且与多 `Descriptor Set` 天然兼容**：
   - 本仓在 [native/luisa/CMakeLists.txt](../../../native/luisa/CMakeLists.txt) 中已关闭 Luisa 自带运行时后端，仅使用 `ast + dsl + xir + dxil_builder` 纯编译器栈；“单绑定组”仅存在于已关闭的 Luisa 运行时后端，**XIR 自身的 `Function::arguments()`（`ResourceArgument` / `ValueArgument`）完全不含任何 Set/Slot 假设**。
   - 上游已原生提供光栅阶段 `RasterStageKernel` / `RasterStageFunction`（支持顶点结构体输入、`LUISA_RASTER_VARYING_INTERPOLATION` 插值修饰与结构体多成员 MRT 返回）、`AllocaOp::SHARED`（LDS）、完整 `ThreadGroupOp`（组内屏障与 Wave 原语）、`TEXTURE2D_WRITE`、`16-bit` 标量及 80+ 项 XIR 优化 Pass；`luisa::dxil::Builder` 亦已原生提供三维 `set_compute_props`、`add_group_shared_global`、`create_barrier`、`create_wave_op`、`create_texture_store`、`TextureGather*` 与 SM 6.6 动态资源句柄。
   - 当前着色器能力受限的根源，在于本仓早期 [xir_rhi_compiler.cpp](../../../rhi/src/shader/xir_rhi_compiler.cpp)、[dsl_rhi_intrinsics.h](../../../rhi/include/luciora/shader/dsl_rhi_intrinsics.h)、[xir_dxil_emitter.cpp](../../../rhi/src/shader/xir_dxil_emitter.cpp) 与 [xir_spirv_emitter.cpp](../../../rhi/src/shader/xir_spirv_emitter.cpp) 采用空参 `Kernel1D<>` + 字符串 `ExternalCallable` 绕开了原生 XIR 参数与指令（同时阻断了 XIR 连续访存合并等原生优化，并引入了单 `Cbuffer/Raw/Storage` 覆盖、`Textures[Slot]` 跨 Set 覆盖、`LoadTex2D` 硬编码 `float4` 与裸字偏移 `Uniform(48)` 等局部高摩擦问题）。
2. **`RadRay` 现有能力已足以支撑整条 M3 主干，全局 Bindless 并非前置阻断项**：
   - `RadRay` 已支持最多 8 附件 MRT、有界描述符数组（`Count > 1`，仅需在需要跨页数组时开启 Vulkan `shaderStorageBufferArrayNonUniformIndexing` 并放开 [rhi_pipeline_library.cpp](../../../rhi/src/shader/rhi_pipeline_library.cpp) 与 [kernel_pass.cpp](../../../rhi/src/pipeline/kernel_pass.cpp) 的 `Count == 1` 限制）、`DrawIndexedIndirectCount` 与 `DispatchIndirect`。

由此确立**工具链与上游演进铁律（按需拉动 / Pull-Only）**：
- **第 1 顺位（本仓按需接线）**：仅当当前里程碑的具体渲染 Pass 实际消费某项能力时，才在本仓发射器中接通 Luisa XIR / `dxil_builder` 已有指令并补齐单测，绝不空写未消费的指令；
- **第 2 顺位（榨干现有 RHI）**：优先复用 `RadRay` 现有的 MRT、描述符数组与间接执行原语；
- **第 3 顺位（触及真边界再提最小闭环 PR）**：仅当具体业务 Pass 真正撞到 `LuisaCompute`（如独立动态 `Sampler` / `SampleCmp` / `Texture2DArray` 希望纳入原生 DSL）或 `RadRay`（如后期跨百种实体贴图合批或引入 `RayQuery`）的硬缺口时，才向上游提交带真实消费端验证的最小正交 PR 并更新 [dependencies.lock.json](../../../dependencies.lock.json)。**M3.0 全程 0 个上游 PR。**

### 1.2 锁定的桌面渲染主干与双轨分工

严格遵循 [AGENTS.md](../../../AGENTS.md) 四条架构守则，砍掉路线摇摆，锁定以下唯一主干：

1. **渲染主干：`不透明 Thin G-Buffer + 屏幕空间统一物理光照 + 分段前向 HDR 半透明 + TAA/TAAU`**：
   - 现阶段**不**采用全局纯 VisBuffer 作为跨源统一表面层：纯 VisBuffer 要求在全屏着色阶段随机拉取全部几何顶点与任意实体贴图，既会在首日倒逼全局 Bindless 改造，又无法在不侵入 Sodium 私有 20B 顶点布局（违背守则二）的前提下统一着色外部地形。
   - 采用 **Thin G-Buffer** 零 Bindless 依赖即可将三条不透明几何源汇入同一物理表面契约：
     - **纯原版 L3 地形**：消费原位精确 `MaterialID`、纯体素 AO 与 `_n`/`_s` 伴生图集写出 G-Buffer；
     - **外部地形（Sodium `VK_INDIRECT`）**：零构网侵入重放既有间接批次，换绑 G-Buffer PSO 通过 `R16_UINT` `AtlasMaterialLut` + `_n`/`_s` 写出同一份 G-Buffer；
     - **可替换刚体实体**：按原批次绑定自身贴图写出同一份 G-Buffer 与精确帧间运动矢量。
   - 屏幕空间光照 Pass 统一解算全部不透明像素写入线性 HDR 目标后切开 Pass，让物理水体、保序半透明与满足 `0A` 证明的第三方模组特效在可读 `SceneDepth` 与不透明底色上前向绘制；遇帧中 `0B` 不兼容绘制则维持整帧 LDR 直通保底。
2. **双轨主次与 HPC 数据结构发力点**：
   - **纯原版 L3 是唯一激进旗舰主场**：后续重度 HPC 几何优化专门瞄准带宽放大 4～5 倍的 **360° 多级太阳阴影与 GPU 剔除**，在 L3 独占入库路径落地 **定长 Cluster + SoA 热冷双流（`GeometryStream` 位置/法线/Cutout UV 热流 vs `ShadingStream` 材质/染色/AO 冷流）**。
   - **外部渲染器（Sodium）与多模组走契约协同与优雅降级**：共享 G-Buffer 光照、物理水体与 TAA/色调映射，在缺少 `CAP_RESIDENT_360_SCENE` 的特性（如主视锥外背光遮挡）上自然降级，两端绝不互相绑架。

### 1.3 纵向闭环里程碑路线（M3.0 → M3.3）与 M4 延后边界

| 阶段 | 纵向交付目标 | 按需拉动的最小底层能力 |
| --- | --- | --- |
| **M3.0（本计划）** | **可扩展基座松绑**（原生 Luisa 参数/XIR 发射、双端 TLV 场景扩展、管线完全主权模型、几何与 PSO 脱钩、管线自定 JSON 热配置）+ `luciora:modern` 分段回放、真 HDR 色调映射与 AOV 调试视图闭环 | 修复本仓发射器 `(Set, Slot)` 多资源映射与 `R16_UINT` 整数纹理读取，接入原生 `Kernel` / `RasterStageKernel` 参数（**0 上游 PR**） |
| **M3.1** | Thin G-Buffer 统一表面（L3 地形 + 可替换刚体 + Sodium `AtlasMaterialLut`）+ 太阳/月亮直接物理光照、LabPBR 法线/高光与天空大气雾 | 按需接通 2D/3D `[numthreads]`、`DISPATCH_ID` 与 `TEXTURE2D_WRITE`（`RWTexture2D`） |
| **M3.2** | 纯原版 L3 360° 常驻阴影视锥开放 + 入库定长 Cluster SoA 热冷双流 + GPU Compute/Hi-Z Culling 驱动多级 CSM 太阳阴影 | 按需接通 `AllocaOp::SHARED`（LDS）、`SYNCHRONIZE_BLOCK`、`WARP_*` 流压缩原语、`Texture2DArray` 与阴影比较采样/Gather |
| **M3.3** | 物理水体（深度吸收/折射/菲涅尔/植物与水波风摆）+ 支持独立 `RenderSize <= DisplaySize` 的 TAA / TAAU 时域累积 | 复用有状态 `WorldPipeline` 跨帧历史纹理、运动矢量与 `ReactiveMask` |
| **M4（明确延后）** | 解析发光体列表 + Froxel/Clustered 点光源高光、`4×4×4` 64-bit 稀疏体素位掩码 DDA 软阴影/防漏光/体素 GI、2D 高度场 Clipmap、刚体全量 SoA Pulling、全局 Bindless 贴图合批、硬件 Inline `RayQuery` 与多队列 Async Compute/Copy | 待 M3 全链路跑通并取得实测硬件剖析基线后，再按实际瓶颈逐项立项与评估上游 PR |

---

## 2. M3.0 目标边界与五项核心接口契约

### 2.1 M3.0 解决的核心问题

Pre-M3 收官代码虽已具备稳固的异步双帧槽、`RDGBuilder` 自动屏障与 `KernelPass` 反射绑定底座，但中间胶水层存在 4 处写死的扩展阻碍（`Opcode::Scene` 384B 定长死字节头、框架越权代建 2 附件画布并写死白名单、绘制前端锁死原版 PSO、内置 DSL 手写裸偏移与发射器单槽覆盖）。

M3.0 一次性松开上述全部扩展关节，固化以下 **5 项核心契约**：

1. **双端同步场景扩展 + `Opcode::Scene` TLV 子流**：新增场景数据同步进入 `bridge.h`（保留 `luciora-scene` 无 GPU 契约校验）与 `CommandTape` `[Tag, Size, Payload]` TLV 子流，后续扩充新数据源不再破坏既有字节偏移。
2. **管线完全主权模型（100% Pipeline-Owned Graph & Data）**：框架彻底退出中间画布创建与附件格式假设，仅提供外部边界（`Mirror`、`MainDepth`、`Display`）、场景数据源与未绑死目标画布的保序 `WorldNode` 列表；所有跨帧状态、帧内 RDG 纹理/缓冲、管线私有数据结构、专属着色器与 RDG Pass 编排 **100% 由管线作者在 `WorldPipeline` 子类中定义和决定**。
3. **几何批次与着色策略（PSO）脱钩**：L3 `ManagedTerrain` 与携带内联语义标签的 `ImmediateDraw` 仅表达几何、实例与源贴图路由，具体绑定哪套管线 PSO 或即时回退原版 GLSL PSO（`L1` 保底）完全交由 `WorldPipeline` 决定。
4. **回归 Luisa 原生 `Kernel` / `RasterStageKernel` 参数与原生 XIR 指令**：用原生参数 + 编译期 `(Set, Slot, Name)` 绑定表与 `LUISA_STRUCT` 彻底取代空参 `Kernel1D<>` 和裸偏移魔法数字，释放 XIR 原生优化 Pass。
5. **管线自定 JSON Schema + 通用透传热配置**：框架不预设具体参数或 AOV 枚举，客户端通过独立管线配置文件与 `/luciora pipeline` 命令将 UTF-8 JSON 原样透传至 `WorldPipeline::Configure(json)`，由各管线用 `yyjson` 自主解析。

### 2.2 明确非目标与硬规则约束

- **非目标**：M3.0 不提前编写 M3.1～M3.3 的 Thin G-Buffer 完整 PBR BRDF、多级太阳阴影、水体折射或 TAA 累积算术；不开启物理 HDR 显示器交换链（`Renderer::_worldHdr` 保持 `false` SDR 上屏）；不修改 `external/LuisaCompute` 或 `external/RadRay`。
- **工程硬规则**（严守 [AGENTS.md](../../../AGENTS.md)）：
  - `luciora-scene`（`native/`）保持零图形 SDK 依赖；Java 严守 `diagnostics → bridge → client` 单向分层与 `src/harness` 物理隔离，禁止通配符导入；
  - Native C++20 严守 `.h` / `.cpp` 同名 1:1 配对（`platform.h` 除外）、头文件自包含、非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`、禁止二段式 `Init`（统一 `static Create(...)` + 局部 RAII）、全仓禁止 `using namespace`；
  - C ABI 状态码仅使用 `LUCIORA_STATUS_OK` / `LUCIORA_STATUS_FAILED`，错误在发现处记录，不可恢复不变量违背记录后 abort。

---

## 3. 工作包 W1：回归 Luisa 原生参数/XIR 指令栈与模块化管线着色器

### W1.1 原生 `Kernel` / `RasterStageKernel` + `(Set, Slot, Name)` 绑定表编译前端

重构 [xir_rhi_compiler.h](../../../rhi/include/luciora/shader/xir_rhi_compiler.h) / [xir_rhi_compiler.cpp](../../../rhi/src/shader/xir_rhi_compiler.cpp) 与 [dsl_rhi_intrinsics.h](../../../rhi/include/luciora/shader/dsl_rhi_intrinsics.h) / [dsl_rhi_intrinsics.cpp](../../../rhi/src/shader/dsl_rhi_intrinsics.cpp)（若拆分新编译辅助单元，严格保持 `.h` / `.cpp` 1:1 配对）：

1. **原生函数翻译与多阶段入口**：
   - 计算阶段直接接收 `luisa::compute::Kernel1D/2D/3D<Args...>`，读取 `KernelFunction::block_size()` 作为真实三维线程组尺寸（消除硬编码 `64, 1, 1`）；
   - 光栅阶段直接接收 `luisa::compute::RasterStageKernel<Ret(In, Args...)>`，通过 `AST2XIRConfig{.raster_stage = xir::RasterStage::VERTEX / FRAGMENT}` 翻译为 `xir::RasterStageFunction`：
     - 顶点输入 `In`、阶段间插值结构体（配合 `LUISA_RASTER_VARYING_INTERPOLATION` 驱动 `Linear` / `LinearNoperspective` / `Constant` 插值模式）与片元返回结构体 `Ret`（单 `float4` 或多成员 `LUISA_STRUCT` 映射 `SV_Target0..N` MRT）均由 `LUISA_STRUCT` 强类型反射推导，彻底消灭裸 `Location` 编号与手写 `r.Input` / `r.Output`。
     - 系统内建语义（`SV_VertexID`、`SV_InstanceID`、`SV_Position` / `FragCoord`、`SV_IsFrontFace`）通过结构体成员属性或原生 `xir::SpecialRegister` 映射。
2. **参数级 `(Set, Slot, Name)` 绑定表**：
   - 为每个 `Kernel` / `RasterStageKernel` 的资源与常量块参数配对编译期 `StageBinding` 描述表（校验参数个数与 `xir::Function::arguments()` 严格 1:1 对齐）：
     - `ValueArgument`（`LUISA_STRUCT` 值结构体）映射为 `(Set, Slot)` `Uniform`（CBuffer）或 `PushConstant`——C++ 主机端直接填充同一 C++ `struct` 上传，着色器端直接按字段名访问，**彻底根除 `r.Uniform(48 + k)` 裸字偏移**；
     - `ResourceArgument`（`ByteBuffer`、`Buffer<T>`、`Image<float>`、`Image<uint>`、`Image<int>`、`Volume<T>`）按读写属性映射为对应 `(Set, Slot)` 的只读 SRV 或可写 UAV（`RWTexture2D` / `RWRawBuffer`）。
3. **上游暂缺 RHI 图形原语的最小强类型过渡封装**：
   - 仅针对上游 XIR 目前未独立建模的**分离式动态 `Sampler` + 采样组合**（`Sample` / `SampleLevel` / `SampleGrad` / `SampleCmp`）与特殊图形纹理（如 `SubpassInput` / `TexelBuffer`），保留强类型句柄包装（内部绑定到自身声明的 `(Set, Slot)` 唯一键，而非裸槽位整数字面量），禁止在业务着色器代码中再出现任何裸槽位数字。

### W1.2 双后端 XIR 发射器多资源映射修复与原生指令降低

升级 [xir_dxil_emitter.cpp](../../../rhi/src/shader/xir_dxil_emitter.cpp) 与 [xir_spirv_emitter.cpp](../../../rhi/src/shader/xir_spirv_emitter.cpp)：

1. **修复资源覆盖缺陷**：
   - 删除单标量成员 `Cbuffer{}`、`Raw{}`、`Storage{}` 以及仅用 `Slot` 做键的 `Textures[Slot]` / `Samplers[Slot]`；
   - 统一改为以 **`xir::Argument*`（原生参数）** 及 **`BindingKey{uint32_t Set, uint32_t Slot}`（扩展采样资源）** 为键的资源表，支持同一着色器阶段任意数量的 CBuffer、多个只读/读写 `ByteBuffer` / `Buffer<T>` 及跨 Set 同 Slot 绑定。
2. **修复整数纹理与扩展原生 XIR 指令降低**：
   - 根据 `Image<T>` / `Binding` 元素标量类型（`float32` / `uint32` / `int32`）选择 DXIL `overload_type`（`F32` / `U32` / `I32`）与 SPIR-V `OpTypeImage` Sampled Type / `OpImageFetch` 返回向量类型，修复 `R16_UINT` `AtlasMaterialLut` 读取字节码校验失配；
   - 接通原生 XIR 指令降低：`ALLOCA`（局部结构体/数组）+ `GEP` + `LOAD` + `STORE`、`RESOURCE_READ`（`BUFFER_READ` / `BYTE_BUFFER_READ` / `TEXTURE2D_READ`）、`RESOURCE_WRITE`（`BUFFER_WRITE` / `BYTE_BUFFER_WRITE` / `TEXTURE2D_WRITE`）、`RESOURCE_QUERY`（`TEXTURE2D_SIZE`）、`ATOMIC`、`RASTER_DISCARD`、`ThreadGroupOp::RASTER_QUAD_DDX/DDY` 以及 `SpecialRegister`（`DISPATCH_ID` / `THREAD_ID` / `BLOCK_ID` / `RASTER_FRONT_FACING`）。
3. **模块化着色器注册与既有内置着色器迁移**：
   - 将 [builtin_output_shaders.cpp](../../../rhi/src/shader/builtin_output_shaders.cpp) 与 [builtin_terrain_shaders.cpp](../../../rhi/src/shader/builtin_terrain_shaders.cpp) 迁移至新强类型原生参数 DSL，验证零魔法偏移且生成的双后端管线与既有画面逐像素一致；
   - 将 `CompileBuiltins` 拆分为框架公共输出着色器与**各 `WorldPipeline` 自主注册的管线专属着色器集**（统一汇总进默认内置 `ProgramSource`，保持启动期单次构建与缓存性能不变，同时隔离管线私有 Shader 命名空间）。
   - 扩充 [rhi/tests/xir_rhi.cpp](../../../rhi/tests/xir_rhi.cpp)：覆盖双 CBuffer + 双只读 `ByteBuffer` 同阶段并存、跨 Set 同 Slot 纹理、`Image<uint>`（`R16_UINT`）整数读取、2D Compute `Image<float>::write`（`RWTexture2D`）与双附件 MRT `RasterStageKernel` 的 DXIL Validator 及 SPIR-V Validator 双向校验。

---

## 4. 工作包 W2：双端场景扩展契约（ABI v12）与 `Opcode::Scene` TLV 子流协议

### W2.1 `bridge.h` 场景 ABI v12：通用扩展表与 `LUCIORA_SCENE_EXT_ENVIRONMENT`

推进 [native/include/luciora/bridge.h](../../../native/include/luciora/bridge.h) 至 **`LUCIORA_ABI_VERSION 12u`**，同步更新 [native/include/luciora/scene/scene_sink.h](../../../native/include/luciora/scene/scene_sink.h)、[native/src/scene/scene_sink.cpp](../../../native/src/scene/scene_sink.cpp)、[NativeBindings.java](../../../src/client/java/dev/luciora/bridge/NativeBindings.java)、[SceneFrameWriter.java](../../../src/client/java/dev/luciora/bridge/SceneFrameWriter.java) 与 [NativeManifest.java](../../../src/client/java/dev/luciora/bridge/NativeManifest.java)：

1. **通用场景扩展切片表（避免未来新增数据源再次改动主帧头结构）**：
   - 新增扩展标签枚举 `luciora_scene_extension_tag` 与通用扩展项描述符 `luciora_scene_extension_desc`：
     - 字段：`uint32_t tag`、`uint32_t flags`、`const void* data`、`uint64_t byte_size`；
     - 在 `luciora_scene_frame_desc` 末尾纳入 `const luciora_scene_extension_desc* extensions` 与 `uint32_t extension_count`（`luciora_abi_info` 同步报告扩展结构尺寸）。
   - `SceneSink` 严格维持 ABI v11 全部既有不变量（单调资源 ID、容量不可变、区段范围与每帧存活核验、累计 `validation_errors` 即时可见），并对 `extensions` 执行同等级严密校验（禁止重复 `tag`、空指针非零长度、未知 `tag` 或尺寸不匹配）。
2. **首期物理环境与时域相机扩展块（`LUCIORA_SCENE_EXT_ENVIRONMENT`）**：
   - 定义 `luciora_environment_desc`（含 `struct_size`）：
     - **天体与大气基态**：`float sun_direction[3]`、`float moon_direction[3]`（世界空间单位向量，无天体维度置零并由标志位区分）、`float sky_base_color[3]`、`float celestial_angle`、`int64_t day_time`、`uint32_t dimension_flags`（是否有天空光、主世界/下界/末地光学特征位）；
     - **天气与相机介质**：`float rain_level`、`float thunder_level`（`[0, 1]`）、`luciora_camera_medium camera_medium`（空气 / 水下 / 岩浆 / 细雪）；
     - **帧间时域相机**：`float unjittered_projection[16]`、`float prev_unjittered_projection[16]`、`float prev_view_rotation[16]`、`float prev_camera_delta[3]`（上一帧相机相对于当帧相机的精确双精度差值转单精度，避免大坐标精度崩塌）、`float jitter_ndc[2]`、`uint32_t has_temporal_history`（进世界首帧、切视角或瞬移帧置 `0`）。
   - 在 [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java) 每帧提取上述精确状态写入 `SceneFrameWriter`；在 `nativeTest*` JUnit 测试中补充 `LUCIORA_SCENE_EXT_ENVIRONMENT` 的合法帧、NaN/Inf 越界向量、非法介质枚举及重复 Tag 负例测试。

### W2.2 `CommandTape` `Opcode::Scene` TLV 子流协议（GPU ABI 78）

推进 [rhi/include/luciora/gpu.h](../../../rhi/include/luciora/gpu.h) 至 **`LUCIORA_GPU_ABI_VERSION 78u`**（同步更新 [rhi/tests/gpu_abi.c](../../../rhi/tests/gpu_abi.c) 与 `client/rhi/NativeManifest.java`）：

- 重构 [CommandTape.java](../../../src/client/java/dev/luciora/client/renderpearl/CommandTape.java) 与 [world_renderer.h](../../../rhi/include/luciora/world/world_renderer.h) / [world_renderer.cpp](../../../rhi/src/world/world_renderer.cpp) 中的 `Opcode::Scene` 编码：
  - 移除 `static_assert(sizeof(Header) == 384)` 死字节内嵌头，改为紧凑固定信封头 `(Opcode, TotalSize, Epoch, Options, NowMs, FadeMs, ChunkCount)` 后接 8 字节对齐的 TLV 子块序列 `[uint32_t Tag, uint32_t PayloadBytes, Payload...]`：
    - `SceneTag::CoreView`（基础视图与 `WorldFrameContext` 图集/材质表句柄）；
    - `SceneTag::ResourceTable`（常驻缓冲句柄映射表）；
    - `SceneTag::SectionDelta`（移除 ID、更新区段描述符、可见区段 ID 列表）；
    - `SceneTag::Environment`（`luciora_environment_desc` 载荷，解析存入 `WorldRenderer::Environment()` 供 `WorldPipeline` 直接读取）。
  - 后续 M3.2 / M4 增加新空间流时仅需追加新 `SceneTag`，既有 Tag 解析器零偏移改动。

---

## 5. 工作包 W3：管线完全主权模型、有状态会话与几何/PSO 选择脱钩

### W3.1 会话级有状态 `WorldPipeline` 实例生命周期

重构 [world_pipeline.h](../../../rhi/include/luciora/world/world_pipeline.h)、[world_pipeline.cpp](../../../rhi/src/world/world_pipeline.cpp) 及独立管线实现单元（如 `vanilla_world_pipeline.{h,cpp}`、`modern_world_pipeline.{h,cpp}`，严守 `.h`/`.cpp` 1:1 配对）：

1. **有状态多态实例替代 `static const` 单例**：
   - 将 `WorldPipeline::Find(id)` 替换为工厂创建机制，由 [Renderer](../../../rhi/include/luciora/session/renderer.h) / [renderer.cpp](../../../rhi/src/session/renderer.cpp) 按管线 ID 持有并管理每会话独立的 `radray::unique_ptr<WorldPipeline>` 实例表（支持在运行前或运行中对指定 `id` 调用 `Configure(json)` 持久化保存于该实例，切换激活管线或窗口尺寸变化时触发实例钩子，随 `Renderer` 析构在 `WaitIdle()` 后由 RAII 安全释放全部跨帧 GPU 资源）。
   - `SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame)` 改为非 `const` 成员方法，允许管线子类自由读写自身持有的跨帧历史纹理、持久缓冲、上一帧状态与私有配置。

### W3.2 100% 管线主权画布与目标解耦的 `WorldNode` 流

彻底消除框架层越权代建中间画布与固定附件白名单：

```mermaid
flowchart LR
    JAVA["Java 前端录制\nCanvasPolicy 核验主目标 0A 安全条件\n(私用离屏 RTT 保持普通 BeginPass)"]
    TAPE["TapeCompiler::Compile\n不创建任何中间画布纹理\n解码为未绑死目标附件的保序 WorldNode 流"]
    PIPE["WorldPipeline::SetupGraph (管线 100% 主权)\n自建任意 RDG 纹理/缓冲 (G-Buffer/HDR/Shadow)\n自排全部 Pass、自选受管几何 PSO 与 0A 落脚点"]
    OUT["回写 Mirror (兼容截图/后处理)\n或直出 Display + UiLayer 合成"]

    JAVA --> TAPE --> PIPE --> OUT
```

1. **废除 `TapeCompiler` 代建画布**：
   - 修改 [command_tape.h](../../../rhi/include/luciora/tape/command_tape.h) / [command_tape.cpp](../../../rhi/src/tape/command_tape.cpp)：`Opcode::BeginCanvas` **不再**在 `TapeCompiler` 中分配 `LocalColor[2]`（`RGBA16F + R8`），也**不再**将主世界绘制烤死在预设附件的单个 `RasterPassPlan` 中；
   - `Opcode::BeginCanvas` 仅作为语义边界标记：“该段绘制原本指向主世界 `(Mirror, MainDepth)`，且已通过前端 [CanvasPolicy.java](../../../src/client/java/dev/luciora/client/renderpearl/CanvasPolicy.java) 四条件机械证明可由管线安全接管”；
   - 穿插在世界阶段中的第三方模组私有离屏 RTT（仍为 `Opcode::BeginPass`）与缓冲/纹理上传操作，作为因果依赖项记录在 `CompiledWorldFrame` 时间线中；若当帧触发 `0B` 否决（前端未打 `BeginCanvas` 补丁），`CompiledWorldFrame::HasClaimableCanvas()` 为 `false`，管线直接调用保底重放将原命令流原样执行在 `Mirror` 上。
2. **管线自主建图与节点消费 API**：
   - `CompiledWorldFrame` 向管线暴露外部边界输入输出（`Mirror`、`MainDepth`、主目标宽高）、`WorldRenderer* Scene`、`Rigid` / `Particles` 实例批次及保序 `std::span<const WorldNode> Nodes`；
   - `WorldGraph` 提供细粒度节点执行辅助原语：
     - 同步指定节点区间之前的非主画布前置副作用（缓冲上传、纹理拷贝、模组私有离屏 RTT Pass）；
     - 在管线自建的任意 RDG Raster Pass 内，按管线指定的 PSO 与全局绑定录制受管几何节点，或将未被替换的 `0A` 绘制重放至管线提供的兼容前向目标。

### W3.3 几何批次与 PSO 选择脱钩（L3 `ManagedTerrain` + 内联 `SemanticTag`）

1. **L3 `ManagedTerrain` 解锁任意附件与自定义管线着色器**：
   - 修改 [world_renderer.h](../../../rhi/include/luciora/world/world_renderer.h) / [world_renderer.cpp](../../../rhi/src/world/world_renderer.cpp)：删除 `WorldRenderer::Terrain` 中写死的“1 附件 `RGBA8` 或 2 附件 `RGBA16F + R8`”格式白名单；
   - 将 `ManagedTerrain` 拆分为**几何准备（`SetupGraph` 视锥裁剪与间接参数生成）**与**按策略录制（`RecordWithPass`）**：管线在自建的任意 RDG Pass（无论 0 颜色附件深度/阴影 Pass、单附件 LDR、双附件 HDR 还是未来 3～4 附件 Thin G-Buffer）中，均可显式传入该管线自有的 `SrpMaterialPass` 与附加资源绑定集来绘制指定地形层。
2. **`Opcode::Domain` 内联紧凑语义标签与 `ImmediateDraw` L1 保底**：
   - 扩展 [DrawCapture.java](../../../src/client/java/dev/luciora/client/world/DrawCapture.java) → [CommandTape.java](../../../src/client/java/dev/luciora/client/renderpearl/CommandTape.java) → C++ `WorldDraw`（`Opcode::Domain`）：
     - 内联下发紧凑语义头：`SemanticKind`（无 / 刚体实例 / 粒子实例 / 外部地形间接批次）、`AlphaMode`（Opaque / Cutout / Translucent）+ `AlphaCutoff`、以及源绘制中 `Albedo` / `Lightmap` / `Overlay` 纹理对应的绑定槽索引；
     - **消除 `CanvasPolicy.java:194` 魔法偏移隐患**：将 `Capabilities` 字段在 `Opcode::Domain` 中的精确写入偏移在录制时显式记录（取代硬编码 `drawOffset - 8`），杜绝协议扩展造成内存错位覆写；
   - [immediate_draw.h](../../../rhi/include/luciora/pipeline/immediate_draw.h) / [immediate_draw.cpp](../../../rhi/src/pipeline/immediate_draw.cpp) 完整保留原始 GLSL `ImmediatePipeline` 及绑定，同时对外暴露已解析的网格页/间接缓冲/源纹理视图访问器：
     - 当 `WorldNode` 具备 `LUCIORA_CAP_SHADER_REPLACEABLE` 且激活管线提供对应 `SemanticKind` 的自定义 PSO 时，直接复用其几何与源纹理绑定执行管线原生着色；
     - 当管线未替换该类别、处于 `0A` 未知模组特效或调试回退时，直接调用原 `ImmediateDraw` 在兼容目标上零成本重放（100% 满足 `L1` 逐绘制即时无损可逆）。

---

## 6. 工作包 W4：管线自定 JSON 热配置透传、真 HDR 色调映射与 AOV 观测闭环

### W4.1 管线自定 JSON Schema 与客户端通用透传通道

1. **启动配置与管线热配置物理隔离**：
   - 保持 [LucioraConfig.java](../../../src/client/java/dev/luciora/client/config/LucioraConfig.java)（`<gameDir>/config/luciora.json`）作为启动期不可变快照不作混杂；
   - 新增独立管线配置文件 `<gameDir>/config/luciora-pipelines.json`（顶层为 `{ "<pipeline_id>": { ... } }` 键值映射，文件不存在时等价于各管线接收 `"{}"` 默认配置）：框架在 `LucioraGpuDevice` 初始化与 `F3+T` 资源重载时读取对应子对象 JSON 字符串，原样调用 [gpu.h](../../../rhi/include/luciora/gpu.h) 已有的 `luciora_gpu_configure_world_renderer(renderer, id, json)`，**Java 与 RHI 框架层不硬编码任何具体管线参数字段或调试枚举**。
2. **游戏内 `/luciora pipeline` 实时调优命令**：
   - 在 [LucioraClientMod.java](../../../src/client/java/dev/luciora/client/LucioraClientMod.java) 扩展客户端命令：
     - `/luciora pipeline reload`：立即重读 `config/luciora-pipelines.json` 并热推送至当前 `Renderer`；
     - `/luciora pipeline config <json>`：将内联 JSON（例如 `{"debugView":"material_id"}` 或 `{"exposureEv":0.5}`）合并/透传至当前激活管线的 `Configure`，下一帧立即生效，非法 JSON 返回拒绝提示且不破坏既有运行状态。

### W4.2 `ModernWorldPipeline` M3.0 闭环验证（真分段、真 HDR 色调映射与自定 AOV）

在不引入重型 PBR 光照算法的前提下，由 `ModernWorldPipeline` 用自身定义的管线数据、专属着色器与 `yyjson` 配置完成端到端新基座验收：

1. **管线自有配置结构（`ModernWorldPipeline` 内部 `yyjson` 解析）**：
   - 定义管线私有配置项：`exposureEv`（默认 `0.0f`）、`tonemap`（`"neutral"` / `"aces"` / `"clamp"`，用于在保持原版等价截图门禁与高动态范围压缩间切换）、`debugView`（`"none"` / `"scene_depth"` / `"material_id"` / `"normal_atlas"` / `"roughness_metallic"` / `"ao"` / `"reactive_mask"` / `"sun_sky"`）。
2. **管线完全主权多阶段 RDG 编排实战**：
   - **Pass 1（不透明世界阶段）**：管线自建线性 `HdrSceneColor`（`RGBA16_FLOAT`）与 `ReactiveMask`（`R8_UNORM`），导入 `MainDepth`（补充 `TextureUse::Resource` 用途），仅录制不透明受管地形（`SOLID` / `CUTOUT`）与 `WORLD_LIT` 不透明节点；
   - **Pass 2（中段深度/材质读取探针或水体前置节点）**：在不透明 Pass 结束后、半透明开始前切开 RDG Pass，验证 `MainDepth` 作为只读 SRV 在半透明前安全采样无屏障冲突；
   - **Pass 3（半透明、粒子与 `0A` 前向叠加阶段）**：继续在 `(HdrSceneColor, ReactiveMask, MainDepth)` 上录制保序 `TRANSLUCENT` 地形、粒子及未替换的 `0A` 模组绘制；
   - **Pass 4（管线专属 HDR 色调映射 / AOV 诊断解析 Pass）**：替代旧的直接截断 `TransferCanvas` 写回——当 `debugView == "none"` 时执行曝光缩放 + 色调映射并编码写回 `Mirror` / `Display`；当激活任一 `debugView` 时，实际读取 `MainDepth`、`Materials`、`NormalAtlas`、`SpecularAtlas`、`MaterialLut`（使用修复后的 `Image<uint>` 整数读取！）与 `Environment` 天体方向输出对应可视化诊断画面，用真实像素证明全部跨层资产与新编译器链路 100% 畅通。

---

## 7. 施工次序与待执行验收门禁

建议严格按 **`W1 → W2 → W3 → W4`** 四个独立可编译、可回退的步骤顺序推进。全部完成后须逐项实测通过以下门禁，方可归档验收记录并转入 **M3.1（Thin G-Buffer 统一表面与直接物理光照）**：

| 门禁维度 | 待执行验收标准 |
| --- | --- |
| **上游隔离与代码规范** | `external/RadRay` 与 `external/LuisaCompute` 工作树干净（0 本地补丁、0 上游 PR）；`.clang-format`、`.clang-tidy`、Checkstyle、Python 工具单测全部零错误通过。 |
| **新编译器栈单测（W1）** | Debug / Release `gpu.xir_rhi` 与 `gpu.spirv_dxil` 全部通过；新增多 CBuffer、多 `ByteBuffer`、跨 Set 同 Slot、`Image<uint>`（`R16_UINT`）整数加载、2D Compute `RWTexture2D` 与双附件 MRT `RasterStageKernel` 用例均通过 DXIL 与 SPIR-V 官方校验器，业务着色器中零裸字偏移魔法数字。 |
| **双端场景 ABI v12 与 TLV 校验（W2）** | 无 GPU 环境下 Gradle `--offline check nativeTestDebug nativeTestRelease` 通过（覆盖 `LUCIORA_SCENE_EXT_ENVIRONMENT` 正负例与累计 `validation_errors` 核验）；`gpu.abi`（v78）与独立发布 JAR 自提取校验（`packageNativeMod verifyNativePackage`）通过。 |
| **原版等价与多模组零信任回归（W3）** | `luciora:passthrough` 与 `luciora:vanilla` 在 D3D12 / Vulkan × 纯原版 L3 / Sodium 下保持既有黄金截图等价（MAE `< 3.0`）；`src/harness` 全部既有钩子/着色器/画布 `0A/0B` 冲突回退夹具 100% 通过。 |
| **管线主权、热重载与 AOV 闭环（W4）** | `luciora:modern` 在双后端验证层开启下运行 `0` 错误/警告；不透明与半透明成功拆分为独立 RDG Pass 且中段正确采样 `MainDepth`；运行中执行 `/luciora pipeline config` 切换曝光、色调映射与全部 AOV 视图（含 `R16_UINT` `MaterialLut` 查表可视化）即时生效无崩溃、无资源泄漏。 |
| **Tideworn 原地基准复测** | 在同一 Tideworn 原存档（固定晴天正午 `commands` 预设，严禁复制地图）对双后端复测：`luciora:vanilla` 帧率与主线程耗时相对 `4384e24` 基线零退化，并采集归档新底座下 `luciora:modern` 的分 Pass GPU 计时基线。 |
