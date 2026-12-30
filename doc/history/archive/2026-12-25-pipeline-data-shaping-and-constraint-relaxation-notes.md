# 图形开发就绪度评估、管线驱动数据塑形与约束放宽决策推演记录

- **归档日期**：2026-12-25
- **代码基线**：Luciora `d356715`（`develop` 分支；[场景 ABI v12](../../../native/include/luciora/bridge.h) + [GPU ABI 80](../../../native/include/luciora/gpu.h)）
- **锁定依赖**：[dependencies.lock.json](../../../dependencies.lock.json)（RadRay `c9a451e0a43aa1d4b2bc533a3911a198836b7085` · LuisaCompute `7b55122b25d32d23705090d9b0e9a0981c540e1c`）
- **配对计划**：[启动锁定自定义管线、管线驱动场景提取塑形与 SM 6.5 Bindless 实施计划](2026-12-25-startup-locked-pipeline-extraction-and-bindless-plan.md)
- **关联记录**：[桌面高保真渲染管线基座就绪度审计与 HPC 数据驱动基础设施思考记录](2026-12-24-desktop-pipeline-readiness-and-hpc-infrastructure-audit.md) · [桌面管线方向锁定与 M3.0 可扩展基座松绑实施计划](2026-12-24-pipeline-direction-and-m3-extensibility-foundation-plan.md) · [Pre-M3 基础加固验收](2026-12-23-pre-m3-foundation-hardening-verification.md) · [M2 性能归因 · Tideworn 飞行](2026-12-22-m2-performance-attribution.md)
- **文档性质**：完整记录从“源码全局走读与图形 Feature 就绪度研判”出发，经历“管线与 MC 流式场景提取强关联设想 → `luciora:vanilla` 极简裁剪构想 → 暂停开展对抗性反向审计与显存/回退账本纠偏 → 四档放宽约束激进方案博弈与源码核查拍板 → 二次排雷并定型启动期锁定五阶段生命周期”的全过程推演快照。**归档时尚未实施对应代码变更。**

---

## 目录

1. [起点：全局代码脉络与图形 Feature 开发就绪度分诊](#1-起点全局代码脉络与图形-feature-开发就绪度分诊)
2. [核心命题：MC 流式构网特殊性与“管线驱动场景数据形状”初版设想](#2-核心命题mc-流式构网特殊性与管线驱动场景数据形状初版设想)
3. [第一次刹车与对抗性反向审计：四处过度迎合盲区与真实账本纠偏](#3-第一次刹车与对抗性反向审计四处过度迎合盲区与真实账本纠偏)
4. [放宽约束的四档激进方案博弈（Level A → Level D）与源码核查拍板](#4-放宽约束的四档激进方案博弈level-a--level-d与源码核查拍板)
5. [第二次严苛审视：启动期全面锁定、双“Pipeline”辨析与四大落地暗雷排雷](#5-第二次严苛审视启动期全面锁定双pipeline辨析与四大落地暗雷排雷)
6. [最终收敛结论摘要](#6-最终收敛结论摘要)

---

## 1. 起点：全局代码脉络与图形 Feature 开发就绪度分诊

### 1.1 双主干代码基线梳理（`d356715`）

围绕新开发者视角的全仓走读确认，当前 `d356715` 代码树由两条严格分层的跨语言（Java 25 FFM ↔ C++20）主干构成：

1. **场景提取与独立校验主干（`luciora-scene`，Scene ABI v12）**：
   - Java 层遵循 `dev.luciora.diagnostics → dev.luciora.bridge → dev.luciora.client` 单向依赖（由 [LayeringTest.java](../../../src/test/java/dev/luciora/architecture/LayeringTest.java) 字节码常量池扫描强制守护，测试与基准驱动物理隔离于 `src/harness`）；
   - [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java) 驱动地形 360° 驻留提取（[GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java)）、非地形语义轨/黑盒轨双轨捕获（[DrawCapture.java](../../../src/client/java/dev/luciora/client/world/DrawCapture.java) · [ModelCapture.java](../../../src/client/java/dev/luciora/client/world/ModelCapture.java)）、四层材质表与 LabPBR/OldPBR 伴生图集同步，可独立交由零图形 SDK 依赖的 `luciora-scene`（[scene_sink.cpp](../../../native/src/scene/scene_sink.cpp)）校验。
2. **自定义 RHI 渲染主干（`luciora-runtime` + `luciora-luisa-rt-adapter`，GPU ABI 80）**：
   - 经 [LucioraBackendMixin.java](../../../src/client/java/dev/luciora/client/mixin/backend/LucioraBackendMixin.java) 挂载 RenderPearl `GpuBackend`，将前端命令录制为堆外 [CommandTape.java](../../../src/client/java/dev/luciora/client/renderpearl/CommandTape.java)；
   - Native 侧已彻底净空早期受限的手写 XIR 发射器，通过 [luisa_compiler.h](../../../native/src/shader/luisa_compiler.h) 与 [luisa_dsl_compile.cpp](../../../native/src/shader/luisa_dsl_compile.cpp) 直接接入上游 `LuisaCompute` 原生 `dxil-codegen` / `spirv` 代码生成栈，由 [Renderer](../../../native/src/session/renderer.h) + [ModularFramePipeline](../../../native/src/session/modular_frame_pipeline.h) 交激活的 [WorldPipeline](../../../native/src/world/world_pipeline.h) 构建 RadRay RDG 提交 D3D12 / Vulkan。

### 1.2 能否进入图形 Feature 开发的源码分诊

对照 `d356715` 真实源码核查，前序阻碍图形开发的**横向框架硬伤已全部打通**：
- 编译器已支持强类型 `LUISA_STRUCT`、`Callable`、结构化 `$switch`/循环、`Image<uint32_t>`（`R16_UINT` 整数纹理读取）、`RWImage2D`/`RWBuffer` 及编译期 `BindLuisaArgs` 签名校验；
- `WorldPipeline` 已是会话级有状态实例（可持久持有 TAA 历史纹理、自动曝光缓冲、Hi-Z 金字塔），[ModernWorldPipeline::SetupGraph](../../../native/src/world/modern_world_pipeline.cpp) 已跑通“自建 `RGBA16F + R8` 画布 → 拆分 `Modern.Opaque` 与 `Modern.Translucent` → 中段将 `MainDepth` 转为只读 SRV 采样（`Modern.MidDepthProbe`）→ `Modern.Resolve` 曝光色调映射 + AOV `debugView` + `yyjson` 热配置”全闭环，且保持 `0A / 0B` 逐帧无损回退；
- 材质表、`AtlasMaterialLut`、PBR `_n`/`_s` 图集、`luciora_environment_desc`（日月方向、天空基色、雨雷、水/岩浆介质、去抖动投影、上一帧相机双精度位移差与 `jitter_ndc`）及刚体 `PoseHistory` 已全链路送达 C++。

同时识别出编写特定图形 Feature 时需顺手接通的 **3 处局部封条**，并据此给出分诊表：
1. **几何节点自定义着色注入差最后一公里**：[world_renderer.cpp](../../../native/src/world/world_renderer.cpp) 中 `ManagedTerrain::Upload` 仍按附件数固定选择内置前向 Shader，`AddGeometryPass` 对具备 `LUCIORA_CAP_SHADER_REPLACEABLE` 的刚体与外部地形仍统一回放原版 GLSL `ImmediateDraw`（仅 [rigid_depth.cpp](../../../native/src/world/rigid_depth.cpp) 演示了换绑 Luisa PSO），`Materials / Normal / Specular / Lut` 尚未在几何光照阶段消费；
2. **360° 驻留池每帧仅向 RHI 导出了主视锥可见子集**：[GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java) 仅将 `page.visible`（主视锥筛剩区段）送入 `VisibleScene`，直接做太阳阴影会导致玩家背后的山体漏影；
3. **内部画布尺寸尚与外部 `Mirror` 1:1 绑定（影响 TAAU 超分），且暂无室内点光源空间列表（M4 范畴）**。

| 就绪等级 | 图形 Feature 范围 | 判定结论 |
| --- | --- | --- |
| **绿灯（零框架改动）** | GTAO/SSAO、SSR、大气天空与深度体积雾、Compute Bloom、自动曝光、色调映射升级、100% 原生分辨率后处理 | 100% 现成，可直接在 `ModernWorldPipeline` 增写 Luisa Pass。 |
| **绿灯（M3.1 主攻）** | Thin G-Buffer 统一表面 + 日月直接物理光照（消费 `MaterialTable` + LabPBR `_n`/`_s`）+ 分段前向 HDR 半透明 | 90% 现成，顺手接通受管地形与可替换刚体/Sodium 的管线侧 G-Buffer PSO 注入即可点亮全套物理材质。 |
| **黄灯（M3.2 / M3.3）** | 多级太阳阴影（CSM）、物理水体折射吸收、TAA / TAAU | 做 CSM 时需向 RHI 开放 360° 非主视锥常驻集；做 TAAU 时需在管线内解耦内部 `RenderSize` 与外部 `Mirror` 尺寸。 |
| **橙灯（M4 延后）** | 室内解析点光源（Clustered/ReSTIR）、3D 稀疏体素位掩码 DDA 软阴影/GI、Inline `RayQuery` | 待 M3 主干跑通并取得 GPU 剖析基线后，再经 TLV 扩展新增构网期空间流。 |

---

## 2. 核心命题：MC 流式构网特殊性与“管线驱动场景数据形状”初版设想

在决定先将**「管线自定义、切换系统与场景数据提取关联」**做扎实的过程中，明确了 Minecraft 与常规离线烘焙引擎的根本差异：

1. **MC 地形并非静态烘焙资产，而是后台多线程（`SectionCompiler`）实时流式产出的动态网格**：
   - 构网线程遍历 `16×16×16` 方块并封口暂存（L1/L2 Cache 正热）是重编码紧凑几何与顺带提取空间语义的唯一低成本窗口，事后在每帧主线程补采或重排会直接击穿 CPU 与 PCIe 带宽；
   - 不同管线对数据形状与数据源的需求互斥，不能互相绑架开销，更不能让 Java 提取代码按具体管线类名写 `if-else`。
2. **初版设想与 `luciora:vanilla` 极简裁剪提议**：
   - 提出由 C++ `WorldPipeline` 反向声明 `ExtractionProfile`（内存布局枚举 + 按需数据源开关），并配合 `Request ↔ Granted` 握手兼容 Sodium；
   - 进一步提出**将 `luciora:vanilla` 直接作为首个实战用例**：把数据结构裁剪至仅含必要字段（例如保留原版 CPU 光照引擎产出的 `lightmap` 阴影衰减范围与烘焙 `brightness`，彻底剔除法线、材质 ID、纯体素 AO、PBR 图集、`AtlasMaterialLut`、`PoseHistory` 与 `Environment`），而未来物理管线则反向剔除原版 `lightmap` 阴影范围与假方向 `brightness`。

---

## 3. 第一次刹车与对抗性反向审计：四处过度迎合盲区与真实账本纠偏

在推进下一步前主动暂停，对上述初版沟通开展对抗性源码复核，揪出了初版讨论中**因顺着直觉附和而算错或低估的 4 个硬核工程事实**：

### 3.1 显存账本纠偏：原版并非 `160 Bytes/Quad`，痛点在「两跳串行访存」而非字典容量

- **初版误判**：顺着“32B 面头 + 128B 烘焙顶点”误称每个 Quad 占 160B、展开成 32～48B 直铺可省 60%～70% 显存。
- **源码真账**（[FaceBuckets.java](../../../src/client/java/dev/luciora/client/terrain/FaceBuckets.java) · [TerrainMaterials.java](../../../src/client/java/dev/luciora/client/terrain/TerrainMaterials.java) · [builtin_terrain_shaders.cpp](../../../native/src/shader/builtin_terrain_shaders.cpp)）：
  - MC 26.4 的 `128B` 段是**区段内去重的 `BakedQuad` 模型字典**（`bytes / 128 <= faces`）。一个含 1,500 个方块面的典型区段，实际体积为 `1500 × 32B + 少量去重模型面 × 128B`，**均摊每 Quad 仅 `~33～36 Bytes`**；且 32B 面头末尾 8 字节（`b.z` 材质/PBR、`b.w` 纯 AO）原本就是 Mojang 为 32B 对齐留空的空闲 padding，寄生写入是**零字节显存膨胀**的。若在保留全部大字段的前提下盲目展开字典，体积反而可能变大。
  - **真正的 GPU 硬件痛点**：原版字典布局迫使 VS 对每个顶点执行**两跳串行依赖访存（Dependent Memory Fetch）**——必须先 `heap.read(face)` 读 2 个 `uint4` 取出 `b.y` 下标，才能计算地址再去 `heap.read(address)` 读 2 个 `uint4`（共 4 次 `uint4` 读取，其中烘焙法线与 `b.zw` 在 `vanilla` 中完全弃用）。只有将单 Quad 本身精简压窄并合并坐标消除二级字典跳转（同时在现代管线中拆出 `8～12B` 纯几何阴影热流），重编码才是真金白银的正收益。

### 3.2 同纪元 `0 ms` 原版回退契约冲突

- **源码事实**：在 L3 下原版 `UberGpuBuffer` 已被架空，[DispatcherMixin.java](../../../src/client/java/dev/luciora/client/mixin/terrain/DispatcherMixin.java) 与 [TranslucencyProbe.java](../../../src/harness/java/dev/luciora/harness/TranslucencyProbe.java) 原先依赖 `Luciora.WorldPage` 与 Mojang `terrain.vsh` 字节格式 100% 一致，以支撑同一纪元当帧切换线框、切换原版 Tiled OIT、切换 `luciora:passthrough`（硬断言 `stats.epoch() == epoch`）。
- **结论**：如果不明确放宽这条限制就去修改 `Luciora.WorldPage` 字节布局，一旦回退原版 `terrain.vsh` 就会直接读出乱码或崩溃。

### 3.3 MC 半透明「仅索引重排（Index-Only Resort）」约束及其 `SV_VertexID >> 2` 解法

- **源码事实**（[SectionGeometry.java](../../../src/client/java/dev/luciora/client/terrain/SectionGeometry.java)）：玩家移动跨越排序阈值时，MC 后台线程对 `TRANSLUCENT` 层**不重跑 `SectionCompiler.compile` 生成顶点**，仅按最初构网时的 Quad 序号 `0..N-1` 重排并上传新的 `IndexBuffer`（索引值 `4 * sortedQuad + corner`）。因此自定义打包器绝不能像重排 `SOLID` 7 朝向桶那样打乱半透明层的 Quad 顺序。
- **关键数学推论**：重新核对 [builtin_terrain_shaders.cpp](../../../native/src/shader/builtin_terrain_shaders.cpp) 第 105 行确认，Indexed Draw 传入 VS 的 `SV_VertexID` 即为 `IndexBuffer` 中的 `4 * q + corner`，故 `SV_VertexID >> 2` 恒等于原始 Quad 下标 `q`。**只要对 `TRANSLUCENT` 层保持 `0..N-1` 的 Quad 数组槽位顺序不变，无论单 Quad 被重编码为多少字节步长或拆为 `Hot[q] + Cold[q]`，原版后台 `Index-Only Resort` 均 100% 天然兼容，无需改动！**

### 3.4 跨语言全栈耦合风险与「FFM 后台直调 C++ `PackSection`」破局

- **风险识别**：`backend=mojang` 本不进入 `GpuWorldScene`（L3），不受自定义 RHI 驻留格式影响；但如果让 Java 代码去实现各管线的专属网格编码器，每次新增一条 C++ `WorldPipeline` 都得跨改 Java Mixin、`SceneFrameWriter`、ABI 头与 C++ 共 5～6 层代码。
- **破局设计**：Java 工作线程 `SectionCompiler` 产出的 `ByteBufferBuilder` 本身就是堆外内存，只需在构网封口处经 FFM 零拷贝调用当前 C++ `WorldPipeline` 注册的无锁纯函数 `PackSection`（可开 AVX2 SIMD）直接重编码写入 [TerrainStaging.java](../../../src/client/java/dev/luciora/client/terrain/TerrainStaging.java) Slab。**管线在自己的 C++ `.cpp` 内成对定义 `PackSection` 与 Luisa Shader，自产自销，新增自定义管线零 Java 构网改动。**

---

## 4. 放宽约束的四档激进方案博弈（Level A → Level D）与源码核查拍板

结合 [Pre-M3 验收](2026-12-23-pre-m3-foundation-hardening-verification.md) 与 [M2 归因](2026-12-22-m2-performance-attribution.md) 在 RTX 3060（1080p、32 视距 Tideworn）上的实测负载（每帧 4,612 可见区段、约 2,800 万索引 / 466 万 Quad、39 个缓冲页；静止纯 GPU 瓶颈 `3.97 ms`，飞行主线程 `4.98 ms` 且最慢 1% 帧中 37% 与 JVM GC 重叠），列出四档放宽约束方案并经源码逐一核实拍板：

| 档位 | 放宽的限制与激进优化内容 | 源码查证事实与最终拍板决策 |
| --- | --- | --- |
| **Level A**<br>*(自定义紧凑驻留布局 + FFM `PackSection`)* | 放弃 L3 `Luciora.WorldPage` 当帧直喂 Mojang `terrain.vsh`；线框由 RHI `PolygonMode::Line` 自绘；由 C++ `PackSection` 按管线打包单跳紧凑格式（如 `vanilla` 专属 `VANILLA_SLIM`、现代管线阴影热流 + 着色冷流）。 | **✅ 拍板采用**。<br>核查 [Pipelines.java](../../../src/client/java/dev/luciora/client/world/Pipelines.java)、[ConflictProbe.java](../../../src/harness/java/dev/luciora/harness/ConflictProbe.java) 与 [LevelMaterialsMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/LevelMaterialsMixin.java) 确认：运行期突发地形冲突仅在极端延迟注册偷读原版地形缓冲的管线（`hot` 对抗夹具）时发生，且现有 `LevelMaterialsMixin` 本就是在下一 `runTick` 调 `epoch(true) + allChanged()` 重建退回 L1。 |
| **Level B**<br>*(解锁 SM 6.5 / Vulkan 1.2 Bindless)* | 允许协同上游 `RadRay` 增加可变容量 / Partially-Bound 描述符表接口，利用已抬升至 SM 6.5 / Vulkan 1.2 的运行线打通全局 `BindlessArray`，将 30+ 页地形循环切集合并为每层单次间接绘制（并为后续 GPU Hi-Z Culling 铺平道路）。 | **✅ 拍板采用（先行打通 Bindless）**。<br>核查本机 `LuisaCompute`（`dxil_codegen/bindless.cpp` / `spirv_codegen`）与 `RadRay` 源码确认：无需 SM 6.6 `ResourceDescriptorHeap`，上游 Luisa Codegen 已现成实现基于 SM 6.5 无界表与 Vulkan Runtime Array 的 `BindlessArray`，`RadRay` 亦已探测并向本仓暴露 `DescriptorIndexing`，仅差 `RadRay` 可变长描述符集与本仓 `LuisaBindlessArrayTag` 最后一步接线。 |
| **Level C**<br>*(C++ 原生多线程体素构网)* | 纯标准方块绕过 Java `SectionCompiler`，直接拷贝 `PalettedContainer` 调色板至 C++ 线程池构网以消除构网侧 JVM GC。 | **❌ 明确排除（暂不考虑）**。<br>需在 C++ 镜像全套方块烘焙模型、流体形态与群系染色表，工程量过大且对 FRAPI 动态模型与连接纹理模组存在显著兼容性风险。 |
| **Level D**<br>*(Release 关闭 `luciora-scene` 双写)* | Release 自定义 RHI 运行态默认关闭 `luciora-scene` 同步镜像校验双写（仅 `-Dluciora.verify=true` 或 `backend=mojang` 验证模式开启）。 | **✅ 拍板采用**。<br>核查 [SceneResources.java](../../../src/client/java/dev/luciora/client/SceneResources.java) 确认：当前发布包因内含 `luciora-scene` 库，在 Release 自定义 RHI 下仍无条件创建 `NativeSceneSink` 并每帧在主线程同步登记资源与双写整帧校验，关停后立省主线程开销且零架构风险。 |

---

## 5. 第二次严苛审视：启动期全面锁定、双“Pipeline”辨析与四大落地暗雷排雷

在汇总全部共识后开展第二次挑刺审视，通过进一步做架构减法封死了所有运行期状态跳变漏洞：

### 5.1 重大减法决策：`WorldPipeline` 与 `Improved Transparency` 统一改为启动期锁定（重启生效）

- **决策内容**：
  1. **切换 Luciora `WorldPipeline` 需修改配置并重启游戏**（废除运行期 `setActiveWorldRenderer` 热切接口与跨管线纪元迁移状态机；单条管线内部的 `luciora-pipelines.json` 参数与 AOV 视图继续保留 `/luciora pipeline reload|config` 秒级热重载）；
  2. **原版 `Improved Transparency`（Tiled OIT）在自定义后端下同样改为重启生效**：在设备初始化时锁死启动期布尔快照并在源头固定 `GameRenderer.useImprovedTransparency()` 返回值，彻底杜绝玩家在运行中拨动设置导致 Mojang 三遍 OIT 着色器半路误读自定义紧凑格式半透明驻留页。

### 5.2 两个同名“Pipeline”的边界辨析与启动期全量预审/提前 JIT

- **概念区分**：Luciora 的 `WorldPipeline`（全局世界管线，由我们锁定在启动期）不同于 Mojang Blaze3D 的 `RenderPipeline`（第三方模组的单个绘制 PSO）。
- **主动收敛手段（`ShaderManager.apply` 提前预审 + JIT 预热）**：
  - 核查 [PipelineFactoryMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/PipelineFactoryMixin.java)、[ShaderManagerMixin.java](../../../src/client/java/dev/luciora/client/mixin/world/ShaderManagerMixin.java) 与 [LucioraPrograms.java](../../../src/client/java/dev/luciora/client/renderpearl/LucioraPrograms.java) 确认：99% 规范模组均在客户端初始化期登记静态 `RenderPipeline`。在资源加载完成的 `ShaderManager.apply` 阶段遍历全部已登记 `RenderPipeline`，**一次性完成 `Pipelines.trusted()` 准入预审与 SPIR-V/DXIL 提前编译落盘**——既将地形冲突判定前置到进世界之前，又顺带消灭了进世界后首次遇到模组方块/实体的编译卡顿；
  - 针对极少数在渲染方法懒分支内动态 `RenderPipeline.builder().build()` 的情况（如 `ConflictProbe` 的 `hot` 用例，不能靠启动期强行触发全 Mod JAR `<clinit>` 穷尽，否则会引发 Fabric 类加载崩溃），保留 `LevelMaterialsMixin` 现有的 10 行帧间 `allChanged()` 退回 L1 兜底，并在触发否决当帧阻断该外来绘制读取私有驻留页，做到 100% 无死角。

### 5.3 四大落地暗雷与五阶段单向加载周期定型

1. **排雷 1（启动加载时序）**：[TerrainPlugin.java](../../../src/client/java/dev/luciora/client/mixin/TerrainPlugin.java)（Mixin 织入期）执行时 Native DLL 尚未加载，绝不能在此阶段查 C++ 管线契约。由此确立单向无环的 **`Phase 0（Mixin 字节码织入）→ Phase 1（LucioraGpuDevice 构造：实例化唯一 WorldPipeline、永久冻结 ExtractionProfile 与 ImprovedTransparency 快照、门控 SceneSink）→ Phase 2（资源加载：按契约构建 PBR/LUT 并全量预审/预热 RenderPipeline）→ Phase 3（setLevel 世界纪元 Request ↔ Granted 准入）→ Phase 4（无跳变稳态构网 FFM PackSection 与帧循环）`** 五阶段加载周期。
2. **排雷 2（OIT 运行期跳变冲突）**：如 5.1 所述，通过源头锁死 `Improved Transparency` 启动期快照彻底根除。
3. **排雷 3（Harness 自动化探针契约耦合，记入施工适配）**：[TranslucencyProbe.java](../../../src/harness/java/dev/luciora/harness/TranslucencyProbe.java) 需移除运行期切 `passthrough` 与运行期切 OIT 步骤；[TerrainAudit.java](../../../src/harness/java/dev/luciora/harness/TerrainAudit.java) 与 `GeometryAudit` 需按当前管线冻结的 `ExtractionProfile` 分支断言（避免在 `luciora:vanilla` 关闭材质面头与历史矩阵后误报）。
4. **排雷 4（Release 关停 `SceneSink` 后的基准遥测断链，记入施工适配）**：查证 [Benchmark.java](../../../src/harness/java/dev/luciora/harness/benchmark/Benchmark.java) 第 143 行与 [BenchmarkTelemetry.java](../../../src/harness/java/dev/luciora/harness/benchmark/BenchmarkTelemetry.java) 第 113 行确认，当前 `nativeMode` 仅按 `luciora.native.dir != null` 判定并强断言 `SceneTelemetry.latest() != null`（而该快照仅在 `sink != null` 时发布）。施工时需将旁路场景基准（`tools/benchmark.py`）与 Release RHI 基准（`tools/rhi_audit.py`）的遥测断言解耦。

---

## 6. 最终收敛结论摘要

经过两轮反向审视与约束重定，架构方向已完全闭环并转化为配对实施计划 [2026-12-25-startup-locked-pipeline-extraction-and-bindless-plan.md](2026-12-25-startup-locked-pipeline-extraction-and-bindless-plan.md) 的 `W1`～`W4` 四个增量工作包：

- **生命周期极简**：`WorldPipeline` 与 `Improved Transparency` 启动期锁定（重启生效），`Phase 0 → Phase 4` 单向冻结，全量已注册 `RenderPipeline` 启动期预审/JIT 预热，运行期仅保留管线 JSON 参数与材质数值热调；
- **提取零死数据**：Release RHI 默认关闭 `luciora-scene` 旁路双写，Java 侧按冻结的 `ExtractionProfile` 整块门控 PBR 图集、`AtlasMaterialLut`、`GpuMaterialTable`、`TerrainMaterials`、`PoseHistory` 与 `Environment`；
- **数据塑形 C++ 闭环**：保留 Java `SectionCompiler` 模组兼容前端，放宽 L3 驻留页原版字节束缚（线框由 RHI 自绘），后台构网封口经 FFM 直调 C++ 管线 `PackSection` 自产自销专属几何布局（保持半透明 `0..N-1` Quad 槽位兼容 `Index-Only Resort`），并以 `luciora:vanilla` 率先落地无字典单跳紧凑格式 `VANILLA_SLIM`；
- **绘制提交扁平化**：协同 `RadRay` 解锁 SM 6.5 / Vulkan 1.2 `BindlessArray`，将全视距多分页地形合并为每层单次间接绘制，为后续正式铺开 M3.1～M3.3 现代高保真图形特性奠定零包袱的高性能底座。
