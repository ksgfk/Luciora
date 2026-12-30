# LuisaCompute 着色器栈迁移验收与 Tideworn 逐场归因（GPU ABI 74）

提交 `043affa` 完成 Luciora RHI 着色器编译、反射与管线缓存层向 `LuisaCompute` 原生 C++20 编译器栈的迁移，[GPU ABI](../../../native/rhi/include/luciora/gpu.h) 升至 **74**，无图形依赖的[场景接收器契约](../../../native/include/luciora/bridge.h)保持 **ABI v10**。

本记录归档迁移落地的架构边界、Windows 实机功能与 288 对视觉门禁结果、[Tideworn 配对逐场数据](2026-12-22-luisa-shader-migration-verification.csv)，以及针对单轮稳态帧率波动与主线程管线注册耗时增长的源码与遥测复核结论。

---

## 1. 落地范围与上游边界

1. **上游零侵入与三阶段离线构建**：
   - `external/RadRay`（锁定 [`d6cef48`](../../../native/radray.lock.json)）与本地 `LuisaCompute`（锁定 [`97b669231`](../../../native/luisa.lock.json)）工作树及递归子模块均保持干净检出。
   - 新增 [`tools/luisa.py`](../../../tools/luisa.py) 与 `native/luisa/CMakeLists.txt`，离线编译并安装纯编译器子集（`luisa-compute-{core,ast,runtime,dsl,xir,ext-dxil-builder}` 动态库及 `glslang`、`SPIRV-Tools-static`、`SPIRV-Tools-opt` 静态库），与 [`tools/radray.py`](../../../tools/radray.py) `install` / `build` 严格分步隔离。
   - 全仓断联并清退 `RadRay::shader`、`ShaderAsset`、`PipelineLayoutRegistry`、`PsoCache`、`dxcompiler`、`radray_shader_worker`、`luciora_shader_pack`、`default.lcsp`、`native/rhi/shaders/` 全部 `.hlsl` / `.shader.json` 以及 Java 侧 `lwjgl-spvc`（`SPIRV-Cross`）；Minecraft 自身运行类路径仍保留其自带的 `lwjgl-spvc`。
2. **双轨着色器新架构**：
   - **轨 1（内置 C++20 DSL → XIR → 双后端发射）**：[`dsl_rhi_intrinsics.h`](../../../native/rhi/include/luciora/shader/dsl_rhi_intrinsics.h) 基于 `luisa::compute::Type::custom` 与 `ExternalCallable` 定义图形资源与光栅 I/O；[`xir_rhi_compiler.cpp`](../../../native/rhi/src/shader/xir_rhi_compiler.cpp) 运行 AST→XIR、内联、SSA 优化与校验后，分别由 [`xir_dxil_emitter.cpp`](../../../native/rhi/src/shader/xir_dxil_emitter.cpp) 驱动 `luisa::dxil::Builder`（SM 6.5，剥离单阶段根签名、执行容器校验与 Retail Hash）和 [`xir_spirv_emitter.cpp`](../../../native/rhi/src/shader/xir_spirv_emitter.cpp)（经 `reg2mem → restructure_cfg → mem2reg` 恢复结构化控制流，`spv::Builder` 产出 SPIR-V 1.5 并经 `SPIRV-Tools` 优化与校验）生成字节码。内置资产重写为 [`builtin_output_shaders.cpp`](../../../native/rhi/src/shader/builtin_output_shaders.cpp)（3 个 Pass）与 [`builtin_terrain_shaders.cpp`](../../../native/rhi/src/shader/builtin_terrain_shaders.cpp)（`packed` / `compact` / `compact_pages` × `solid` / `cutout` / `depth` 共 9 个变体）。
   - **轨 2（游戏与 Mod GLSL 实时兼容轨）**：Java 侧 `shaderc` + [`SpirvPipelineTransformer.java`](../../../src/client/java/dev/luciora/client/renderpearl/spirv/SpirvPipelineTransformer.java) 产出改写后的 SPIR-V；Vulkan 路径经 [`spirv_reflection.cpp`](../../../native/rhi/src/shader/spirv_reflection.cpp) 校验并提取绑定与顶点 `Location` 直通驱动，D3D12 路径经 [`spirv_dxil_translator.cpp`](../../../native/rhi/src/shader/spirv_dxil_translator.cpp) 转译为通过 `ValidateDxilContainer` 的 DXIL。磁盘缓存目录升至 [`.luciora/shader-cache/v7/`](../../../src/client/java/dev/luciora/client/renderpearl/ShaderProgramCache.java)（ZIP 内封装 `program.lcp` 与 `interface.json`）。
   - **原生程序与管线库**：[`rhi_program.cpp`](../../../native/rhi/src/shader/rhi_program.cpp) 与 [`rhi_pipeline_library.cpp`](../../../native/rhi/src/shader/rhi_pipeline_library.cpp) 直接管理 `radray::gpu::Shader`、结构化去重的 `BindingGroupLayout` / `PipelineLayout`、`GraphicsPipelineState` / `TiledPassLayout::CreatePipeline` / `ComputePipelineState` 及 `FrameSlot` 延迟退役。

---

## 2. 功能、静态检查与 288 对实机视觉门禁

Windows x64 Release 构建 ID 为 `3634d4895a39e710ca06ab350569e437c455eb7a2550b386a86474d0814fc045`（`Clang-22.1.3`，`/MD`，`profilerEnabled=false`），发布包 `build/libs/luciora-0.1.0-windows-x86_64.jar` SHA-256 为 `c4f9b22d9c8d04953f63e5d6267fab233a91d688242247de26dfd8f2f2f31547`。

| 检查层级 | 结果 |
|---|---|
| `external/RadRay`、`LuisaCompute` 工作树洁净度 | 通过（零本地修改、零未锁定子模块漂移） |
| Native CTest（Debug / Release） | 各 4/4 通过（`gpu.abi`、`gpu.visible_scene`、`gpu.xir_rhi`、`gpu.spirv_dxil`） |
| `.clang-format`、`.clang-tidy`、Checkstyle | 通过（`native/` 零 `using namespace`、`.h`/`.cpp` 1:1 配对） |
| Gradle `check`、`nativeTestDebug`、`nativeTestRelease`、`packageNativeMod`、`verifyNativePackage` | 通过（新构建目录与发布包零 `dxcompiler`、零 `radray_shader_worker`、零 `.lcsp`） |
| Python 工具单测（`tools/tests/`） | 17/17 通过 |
| Linux 构建接线 | CMake 与平台伴生库规则已接入，**尚未在 Linux 物理显卡环境实机验证** |

### 实机 288 对截图门禁（阈值严格 `< 3.0` RGB MAE）

每组覆盖普通与 Improved Transparency（OIT）两种透明模式、原始与伴生 PBR 两种材质、9 个场景阶段 × 2 个采样时刻，开启 D3D12 Debug Layer / Vulkan Validation Layer 与 ABI v10 严格审计：

| 后端与地形源 | 截图对数 | 平均 RGB MAE | 最大 RGB MAE | 驱动校验错误 | 场景审计错误 |
|---|---:|---:|---:|---:|---:|
| D3D12 Vanilla | 72 | 0.8088 | 2.281 | 0 | 0 |
| D3D12 Sodium | 72 | 0.3856 | 1.778 | 0 | 0 |
| Vulkan Vanilla | 72 | 0.7295 | 2.082 | 0 | 0 |
| Vulkan Sodium | 72 | 0.3092 | 1.842 | 0 | 0 |

---

## 3. Tideworn 配对基准与逐场遥测深度归因

### 3.1 测量口径与基线边界

- 硬件环境为同一台 Windows x64 主机（RTX 4080），原地挂载同一 `Tideworn` 存档，固定 1920 × 1080、视距 32、模拟距离 8、关闭 OIT、15 秒零构网稳态 + 45 秒固定航线飞行。每次运行使用独立游戏目录与**冷着色器缓存**，每组合单轮配对。
- 迁移前对照组采用本机现存的 `m2p11` 快照（GPU ABI 72，构建 ID `ba051fff...`），当时本机缺少紧邻迁移前的 ABI 73 完整快照——因此 ABI 72 → 74 之间除着色器栈切换外，还包含 `e1d127e`（分层计时计数器）、`e8678d8`（全格式 SOLID 去 `clip`）与 `7c52387`（常驻共享 Quad 索引缓冲，消除每帧重复索引上传）。
- 启动编译计时通过同一临时 Java Agent 在进入世界 `JOIN` 前拦截 `ShaderProgramCache.loadOrCompile`（58 个着色器）与 `LucioraPipeline.register`（118 条管线）。

| 后端与来源 | 首批着色器累计耗时 (s) | 着色器处理窗口 (s) | 管线注册累计耗时 (ms) | 启动至注册完成 (s) | 稳态 FPS | 飞行 FPS |
|---|---:|---:|---:|---:|---:|---:|
| D3D12 Vanilla | 16.45 → 7.94 | 4.20 → 3.64 | 25.95 → 138.68 | 11.87 → 11.25 | 950.12 → 849.10 | 636.50 → 684.98 |
| D3D12 Sodium | 16.27 → 8.57 | 4.19 → 3.67 | 25.81 → 143.05 | 14.12 → 14.52 | 759.98 → 742.24 | 780.07 → 783.53 |
| Vulkan Vanilla | 17.32 → 4.41 | 4.26 → 3.41 | 25.04 → 85.05 | 12.92 → 10.70 | 845.25 → 879.84 | 644.28 → 647.42 |
| Vulkan Sodium | 17.15 → 4.21 | 4.24 → 3.36 | 26.86 → 81.75 | 11.67 → 11.30 | 700.87 → 695.43 | 747.64 → 747.24 |

- **冷启动着色器编译显著提速**：摆脱外部 `radray_shader_worker` IPC 往返与 `SPIRV-Cross → HLSL → DXC` 二次前端解析后，58 个着色器的累计编译时间在 D3D12 上缩短 **47%–52%**，在 Vulkan（SPIR-V 零重编译直通）上缩短 **74.5%–75.5%**；挂钟处理时间窗口全部缩短 `0.52–0.88 秒`。

### 3.2 现象一归因：“D3D12 Vanilla 稳态 FPS -10.6%”系单次启动可见网格规模差异

对比 8 场 `verified.json` 中的实际渲染工作量（完整字段见 [CSV](2026-12-22-luisa-shader-migration-verification.csv)）：

| 场次 | 稳态可见区段 | 稳态可见面数 | 稳态子绘制数 | 稳态 `worldGpu` (µs) | 飞行可见面数 | 飞行地形上传 (KiB) | 飞行 `worldGpu` (µs) |
|---|---:|---:|---:|---:|---:|---:|---:|
| DX Vanilla 迁移前 | 3,904 | 7,716,151 | 14,213 | 981.5 | 7,683,699 | 1,163.8 | 829.7 |
| DX Vanilla 迁移后 | **4,252 (+8.9%)** | **8,514,187 (+10.3%)** | **15,487 (+9.0%)** | **1,088.9 (+10.9%)** | 7,705,583 | 914.4 | 867.5 |
| VK Vanilla 迁移前 | 4,133 | 8,326,738 | 15,049 | 1,075.9 | 7,693,702 | 1,165.0 | 872.2 |
| VK Vanilla 迁移后 | **3,860 (-6.6%)** | **7,785,810 (-6.5%)** | **14,136 (-6.1%)** | **1,012.1 (-5.9%)** | 7,687,830 | 912.0 | 861.9 |
| DX Sodium 迁移前 | 4,497 | 8,958,307 | 8,737 | 1,276.9 | 7,136,146 | 986.0 | 973.4 |
| DX Sodium 迁移后 | 4,497 | 8,958,319 | 8,737 | 1,298.9 (+1.7%) | 7,130,829 | 739.5 | 975.6 (+0.2%) |
| VK Sodium 迁移前 | 4,497 | 8,958,307 | 8,737 | 1,326.0 | 7,135,343 | 986.7 | 1,026.2 |
| VK Sodium 迁移后 | 4,497 | 8,958,319 | 8,737 | 1,314.0 (-0.9%) | 7,135,259 | 739.8 | 1,022.4 (-0.4%) |

- **结论**：原版 `LevelRenderer` 每次冷启动重编稳定后锁定的可见区段数在 `3,860 ～ 4,252` 之间自然波动（此前 [M2 审计记录](2026-12-22-rhi-reintegration-and-m2-architecture-audit.md) 中同一二进制两轮 Vanilla DX 稳态亦在 `867.0 ～ 971.8 FPS` 之间波动）。本次 D3D12 Vanilla 迁移后恰好多锁定了 **10.34% 的可见面**，导致 `worldGpu` 对应增加 **10.94%**；而 Vulkan Vanilla 迁移后恰好少锁定了 **6.5% 的可见面**，`worldGpu` 对应减少 **5.9%**。
- 在**可见几何严格恒定**的窗口（Sodium 稳态固定 `4,497` 区段 / `895.8 万面`；以及 45 秒飞行窗口）中，双后端 `worldGpu` 变化均在 `-0.9% ～ +1.7%` 以内（DX Sodium 稳态新版恰逢 1 次 `41 ms` GC，拉低了单场 1% Low 与均值；DX Vanilla 飞行帧率 `636.5 → 685.0 FPS` 还叠加了 `7c52387` 共享常驻索引省去 `~250 KiB/帧` 上传的净收益）。**新编译器栈生成的着色器运行期 GPU 吞吐与旧栈基本持平。**

### 3.3 现象二归因：“管线注册耗时增至 82–143 ms”源于主线程 `ReadProgram` 重复全量校验

跟踪 `LucioraPipeline.register` → [`FrontendResourceRegistry::RegisterPipeline`](../../../native/rhi/src/session/frontend_resource_registry.cpp) → `DecodePack` → [`ReadProgram`](../../../native/rhi/src/shader/rhi_program.cpp) 调用链确认：
- 旧版 `.lcsp` 容器内含已序列化的反射表，主线程注册仅做轻量结构反序列化（118 条管线合计 `~25–27 ms`）。
- 新版在后台工作线程执行 `CompileProgram` 与 `luciora_gpu_query_shader_interface` 时已完成 SPIR-V 校验、DXIL 生成校验及接口提取；但切回主线程首次解码全部 58 个 `.lcp` 程序包时，`ReadProgram`（`rhi_program.cpp:149-158`）对每个阶段**再次同步调用了 `compiler::ReflectSpirv`（内含 `SPIRV-Tools` 全量 `ValidateSpirv`）**，且在 D3D12 路径**再次调用了 `compiler::ValidateDxil`（`luisa::dxil::Builder::validate` 全量容器与位码校验）**。
- 58 个程序包在主线程的重复 SPIR-V 校验贡献了 Vulkan 侧约 `+55–60 ms` 增量，叠加重复 DXIL 校验贡献了 D3D12 侧额外约 `+55 ms` 增量（合计 `138.7–143.1 ms`）。

---

## 4. 源码复查识别的浅层可优化项

以下各项不影响当前功能正确性或视觉门禁，可作为后续编译器层收尾优化：

1. **消除主线程注册期重复字节码校验**：在 `.lcp` 容器头直接序列化反射元数据，或将已校验解码的 `ProgramSource` 构建前移至后台 `compilePipeline` 准备线程，可将主线程 `registerTotalMs` 压回 `~25 ms` 量级。
2. **DSL 图形采样与缓冲加载向量化**：[`dsl_rhi_intrinsics.h`](../../../native/rhi/include/luciora/shader/dsl_rhi_intrinsics.h) 目前将 `SampleGradTex2D`、`SampleLevelTex2D`、`LoadTex2D` 与 `LoadRawBuffer4` 建模为按通道调用 4 次单标量 `ExternalCallable`（依赖后端 LLVM O3 / `SPIRV-Tools` 对 `ReadOnly` 调用做 CSE 与访存合并）；改为四分量向量返回与单条 128-bit `uint4` `rawBufferLoad` 可减少前端 IR 膨胀并保证向量加载生成。
3. **精细化浮点禁止收缩范围**：[`xir_dxil_emitter.cpp`](../../../native/rhi/src/shader/xir_dxil_emitter.cpp) 当前全局开启 `set_disable_math_refactoring(true)`，[`xir_spirv_emitter.cpp`](../../../native/rhi/src/shader/xir_spirv_emitter.cpp) 对所有浮点加减乘除统一附加 `NoContraction`；后续可收敛为仅修饰顶点阶段精确裁剪坐标变换，放开片元阶段 FMA 融合。
4. **反射缓存槽隔离与遗留许可证清理**：[`gpu.cpp`](../../../native/rhi/src/gpu.cpp) 的 `luciora_gpu_query_shader_interface` 当前让内置包（`CreateBuiltins`）与外部字节包共用单个 `reflectionPack` 静态槽，分离为独立缓存可避免交错查询触发内置着色器重编；仓库 `native/rhi/licenses/radray_dxc/` 下未被打包脚本引用的 2 个旧 DXC 许可证文件可移除。
