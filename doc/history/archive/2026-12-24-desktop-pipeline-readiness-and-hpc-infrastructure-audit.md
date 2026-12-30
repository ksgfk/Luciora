# 桌面高保真渲染管线基座就绪度审计与 HPC 数据驱动基础设施思考记录

- **归档日期**：2026-12-24
- **代码基线**：Luciora `4384e24`（`develop` 分支；[场景 ABI v11](../../../native/include/luciora/bridge.h) + [GPU ABI 77](../../../rhi/include/luciora/gpu.h)）
- **锁定依赖**：[dependencies.lock.json](../../../dependencies.lock.json)（RadRay `57bef5d24e1b2c5b6826273bc1969c24b1b1e902` · LuisaCompute `97b669231ee571858f73f9ef3f3a74a11d54e7a6`）
- **关联记录**：[Pre-M3 基础加固验收](2026-12-23-pre-m3-foundation-hardening-verification.md) · [Pre-M3 经典半透明收官与 `205fa8e` 验收](2026-12-23-managed-translucency-verification.md) · [分层能力解耦、纯原版激进主攻与多模组零信任兼容架构设计记录](2026-12-22-capability-decoupling-and-multimod-compatibility-architecture.md)
- **文档性质**：连接“Pre-M3 底座收官（`4384e24`）”与下一阶段“面向桌面平台的高质量、高保真、高性能自定义渲染管线”之间的全局工程盘点、源码级就绪度审计与 HPC（高性能计算）数据驱动基础设施规划记录。**归档时尚未实施文中规划的新代码变更，所有新增基建项均作为后续设计输入。**

---

## 目录

1. [工程现状盘点（至 `4384e24`）](#1-工程现状盘点至-4384e24)
2. [自定义管线开发就绪度源码审计：能力矩阵与 6 处阻断短板](#2-自定义管线开发就绪度源码审计能力矩阵与-6-处阻断短板)
3. [战略锚定：桌面平台定位与 HPC 数据结构优先原则](#3-战略锚定桌面平台定位与-hpc-数据结构优先原则)
4. [面向桌面高保真高性能管线的基础设施补充蓝图](#4-面向桌面高保真高性能管线的基础设施补充蓝图)
5. [建议的基建施工次序](#5-建议的基建施工次序)

---

## 1. 工程现状盘点（至 `4384e24`）

### 1.1 已落地的核心架构与工程资产

经过 2026-12-21 至 12-24 的密集收敛，工程已完成 Pre-M3 阶段的全部基础加固与经典半透明收官：

1. **双动态库解耦与顶层工程统一**：
   - 原生层清晰拆分为零图形 SDK 依赖的场景契约校验库 **`luciora-scene`**（`native/`，场景 ABI v11，支持无显卡环境运行 JUnit + FFM 校验）与双后端渲染运行时 **`luciora-runtime`**（`rhi/`，GPU ABI 77，Windows D3D12/Vulkan 与 Linux Vulkan）。
   - `rhi/` 已提至仓库根目录（`5175c8f`），由顶层 [CMakeLists.txt](../../../CMakeLists.txt)、[CMakePresets.json](../../../CMakePresets.json)、[dependencies.lock.json](../../../dependencies.lock.json) 及 [tools/dependencies.py](../../../tools/dependencies.py) 统一管理，发布包采用 Schema 5 清单自提取。
   - Java 层严守 `dev.luciora.diagnostics → dev.luciora.bridge → dev.luciora.client` 单向无环依赖，测试与跑图驱动物理隔离于 `src/harness`（`luciora-harness`）。
2. **正交能力解耦、多模组零信任防线与双轨地形策略**：
   - 废除一维阶梯耦合，确立 12 项正交原子能力位（`LUCIORA_CAP_*`）与 `L1 / L2 / L3` 三级可逆接管契约。
   - [TerrainContract.java](../../../src/client/java/dev/luciora/client/mixin/TerrainContract.java) 通过核心方法字节码与构网扩展核验解禁了**完整版 Fabric API** 环境下的纯原版 `L3`。
   - **纯原版旗舰轨（L3）**：`SOLID`、`CUTOUT` 与经典 `TRANSLUCENT` 全三层均已进入 [GpuWorldScene.java](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java) 常驻分页池（`64 MiB` 顶点页 / `16 MiB` 索引页）；经典半透明按当帧 [WorldPipeline](../../../rhi/include/luciora/world/world_pipeline.h) 透明契约同步准入，双后端稳定收敛至 `1.000` 次保序 MDI/批次，并在切换 OIT、线框或 `luciora:passthrough` 时支持同纪元当帧无损回退（`205fa8e`）。`4384e24` 进一步在 `SectionGeometry` 引入渲染线程直连 `entry` 引用，消除了可见集失效重算时的 `IdentityHashMap` 查表热点。
   - **外部地形协同轨（Sodium）**：彻底清退原 15 个 Sodium 构网内部 Mixin 与 `385+ MiB` `TagHeap`，由 `ExternalRhiProvider` 原样直通重放 `VK_INDIRECT` 批次，配合 `R16_UINT` `AtlasMaterialLut` 恢复图集材质映射。
3. **LuisaCompute 双轨着色器栈与初版 `WorldPipeline` 骨架**：
   - 内置着色器采用 Luisa C++20 DSL → XIR → DXIL / SPIR-V；外部 GLSL 经 `shaderc` + `SpirvPipelineTransformer` 改写后由 Native 反射/转译 DXIL 并序列化为 `.luciora/shader-cache/v8/`（`LPC8` 容器），118 条管线主线程注册耗时稳定在 `11.7–20.8 ms`。
   - 启动配置已收口至 `config/luciora.json`（[LucioraConfig.java](../../../src/client/java/dev/luciora/client/config/LucioraConfig.java)）；RHI 已建立 `luciora:vanilla`（LDR 直通）、`luciora:modern`（`0A` 线性 `RGBA16F + R8 ReactiveMask` 画布，不兼容绘制自动整帧 `0B` LDR 降级）与 `luciora:passthrough` 三条管线入口。

### 1.2 实测基线与当前留存微项

- **质量与性能水位**：Pre-M3 双后端 × 双地形源 × 双管线 **576/576 对**截图、半透明 **36 对 × 4 组**截图、11 帧连续透明模式热切、10 项冲突回退夹具及独立发布包自提取门禁全部通过（场景与驱动验证 `0` 错误）。在 RTX 4080、1080p、32 视距 Tideworn 完整 Fabric API 基准（`205fa8e`）下，纯原版 L3 飞行中位帧率达 **793.1 FPS**（D3D12，较原版 `+88.7%`）/ **772.5 FPS**（Vulkan，`+83.8%`）；`Luciora + Sodium` 飞行达 **927.9 FPS**（D3D12，较单装 Sodium `+7.4%`）/ **863.3 FPS**（Vulkan，持平）。
- **留存细节**：① `4384e24` 合入 `SectionGeometry.entry` 直连后尚未单独补跑 Tideworn 采集新的 `extractNs` 分位数曲线；② 物理显示器 HDR 交换链（`Renderer::_worldHdr`）按计划保持 `false`（统一 SDR 上屏）；③ `gpu.h` / `visible_scene.h` 仍有少量存量 `clang-tidy` 命名提示。

---

## 2. 自定义管线开发就绪度源码审计：能力矩阵与 6 处阻断短板

当前架构中 `WorldPipeline::Find` 与 `CompileBuiltins` 均为 C++ 编译期内建机制，自定义管线开发指在 `rhi/` 中使用 C++20 与 Luisa DSL 构建新的 `WorldPipeline`。经逐文件核查源码，**底层执行底座（异步双帧槽、`RDGBuilder` 自动屏障、`KernelPass`、多模组安全回退网与前端材质/PBR 提取）已无需返工，但中间层与 XIR 发射器仍存在 6 处硬性阻断或半成品接口**：

### 2.1 分项就绪度评估

| 管线基础设施维度 | 源码现状判定 | 对复杂自定义管线的阻断度 |
| --- | --- | --- |
| RDG 自动屏障、瞬态资源、专用渲染线程双帧槽与 Pass 级 GPU 计时 | 已完备（`ModularFramePipeline` + `RDGBuilder`） | 无阻碍 |
| 全屏光栅 Pass、独立 `UiLayer` 合成与 `0A/0B` 安全画布回退 | 已完备（`KernelPass`、`CanvasPolicy`、`OutputPass`） | 无阻碍 |
| Luisa XIR 发射器多资源绑定、整数纹理读取与通用 2D Compute | **极窄子集，含覆盖与类型缺陷** | **高（写首个正式 PBR / Compute Pass 即触发）** |
| `WorldPipeline` 实例状态（跨帧历史资源）与运行时 JSON 配置 | **无状态 `const` 单例，`Configure` 为空桩** | **高（TAA / 自动曝光 / Hi-Z 历史无法落脚）** |
| 不透明/半透明中途切开 Pass（读取深度/场景色）与 G-Buffer MRT | **仅按粗块 `RasterPassPlan` 回放，画布固定 2 附件** | **中高（折射、SSAO、软粒子与延迟管线受阻）** |
| 刚体、粒子与外部地形（Sodium）换绑自定义光照 PSO | **`ImmediateDraw` 写死绑定原版 GLSL PSO，语义包未进命令带** | **高（否则新光照仅作用于原版 L3 地形）** |
| 360° 常驻几何向阴影视锥开放 | **每帧仅导入主视图可见页，裁剪限于主视锥子集** | **中高（背光方向视锥外遮挡物漏影）** |
| 世界级天体、环境、介质与帧间时域相机参数 | **仅传当前相机矩阵与雾参数** | **中高（缺少物理照明与运动矢量重建输入）** |

### 2.2 六处具体源码短板定位

1. **Luisa XIR 发射器的单槽位覆盖缺陷与极窄指令子集**（[xir_dxil_emitter.cpp](../../../rhi/src/shader/xir_dxil_emitter.cpp) · [xir_spirv_emitter.cpp](../../../rhi/src/shader/xir_spirv_emitter.cpp)）：
   - **单 Buffer 覆盖**：两个发射器的 `Writer` 均只维护单个标量成员 `Cbuffer{}`、`Raw{}`、`Storage{}`（`xir_dxil_emitter.cpp:27`、`xir_spirv_emitter.cpp:35`）。同一 Shader Stage 一旦声明超过 1 个 Uniform Buffer 或超过 1 个只读 `ByteAddressBuffer`（例如同时读取地形顶点 `Heap` 与 `Materials` 材质表），后声明的资源会直接覆盖前一个（`LoadRawBuffer4` 首参数当前仅在描述符数组 `Pages == true` 时充当数组下标，并非绑定槽位）。
   - **跨 Set 同 Slot 覆盖**：`Textures[b.Slot]` 与 `Samplers[b.Slot]` 仅以 `Slot`（不含 `Set`）作为键（`xir_dxil_emitter.cpp:89, 104`），不同绑定组使用相同槽位号会互相覆盖。
   - **`R16_UINT` 整数纹理读取类型失配**：虽然声明阶段支持 `UnsignedImage = true`，但 `LoadTex2D` 在 DXIL（`xir_dxil_emitter.cpp:256`）和 SPIR-V（`xir_spirv_emitter.cpp:274`）中硬编码返回 `float4`。此前 `luciora:world_canvas`（[builtin_output_shaders.cpp:78-84](../../../rhi/src/shader/builtin_output_shaders.cpp)）仅声明了 `MaterialLut` 而未调用 `LoadTex2D(6u, ...)`，一旦实际读取 `R16_UINT` 查找表即触发双后端字节码校验失败。
   - **缺少 `RWTexture` 与通用 Compute**：不支持 `RWTexture2D`（UAV 图像写入）；Compute 固定硬编码 `[numthreads(64, 1, 1)]`（`xir_dxil_emitter.cpp:32`、`xir_spirv_emitter.cpp:317`），`DispatchIndex` 仅返回 1D 索引，无 `groupshared` 共享内存与组内同步屏障。
2. **`WorldPipeline` 为无状态 `const` 单例**（[world_pipeline.cpp:118-130](../../../rhi/src/world/world_pipeline.cpp)）：
   - `WorldPipeline::Find` 返回函数内 `static const` 对象，`SetupGraph(...) const` 为只读方法，`Configure(json)` 仅 `return json == "{}"`，`Renderer` 只持有 `const WorldPipeline*`。管线无法按会话持有 TAA 历史纹理、自动曝光缓冲、Hi-Z 金字塔或上一帧相机状态，也无分辨率变更/销毁清理钩子。
3. **粗粒度 `RasterPassPlan` 回放与非地形/外部批次 PSO 锁死**：
   - `TapeCompiler::Compile`（[command_tape.cpp:573-584](../../../rhi/src/tape/command_tape.cpp)）仅在 `Domain` 切换时分割 `RasterPassPlan`，`WorldGraph.Emit(first, end)` 只能整块回放顶层命令，无法在“不透明几何结束、半透明开始前”切开 RDG Pass 采样 `SceneDepth` / `HdrSceneColor`；`BeginCanvas`（`command_tape.cpp:660-667`）硬编码 `RGBA16F + R8` 双颜色附件，不支持 G-Buffer 多附件扩展。
   - `ManagedTerrain::Prepare`（[world_renderer.cpp:493-584](../../../rhi/src/world/world_renderer.cpp)）写死查找 `"luciora:packed*"`，尚未绑定 `WorldFrameContext` 中的 `Materials`、`Normal`、`Specular`、`Lut`（这四项目前仅在 `world_pipeline.cpp:47-68` 的 `World.Canvas` 全屏拷贝 Pass 中做句柄冒烟绑定）。
   - 刚体实例、粒子与外部地形（Sodium `VK_INDIRECT`）全部走 [ImmediateDraw](../../../rhi/src/pipeline/immediate_draw.cpp) 绑定原版 GLSL 编译出的 `ImmediatePipeline`（[InstanceShader.java](../../../src/client/java/dev/luciora/client/renderpearl/InstanceShader.java) 仅改写 VS 顶点输入，PS 仍为原版 GLSL 并忽略了 192B 实例中的 `material_id` 与 `prev_world_rel_matrix`）；[DrawCapture.java](../../../src/client/java/dev/luciora/client/world/DrawCapture.java) 提取的 `luciora_semantic_draw_desc` 仅发往 `luciora-scene` 校验，未进入 `CommandTape`，导致自定义管线无法为实体与外部地形替换原生光照 PSO。
4. **360° 常驻几何尚未向阴影视锥开放**：
   - [GpuWorldScene.java:399-408](../../../src/client/java/dev/luciora/client/terrain/GpuWorldScene.java) 每帧仅将**主视图可见区段引用的分页缓冲**放入 `Opcode::Scene` 的 `resources` 表；[VisibleScene](../../../rhi/include/luciora/world/visible_scene.h) 仅对外暴露主视锥 `Layers()`；`ManagedTerrain::Cull`（`world_renderer.cpp:313-350`）仅对主视锥及原版洞穴图筛剩的子集做二次裁剪；`DepthTarget`（`world_renderer.cpp:465`）未声明 `TextureUse::Resource`。直接用于太阳阴影会导致视锥外遮挡物漏影。
5. **物理环境与时域相机上下文缺失**：
   - `luciora_world_view_desc`（[bridge.h:76-87](../../../native/include/luciora/bridge.h)）仅包含当前帧相机变换、方块坐标与雾参数，缺少太阳/月亮方向、天体辐射与天空基色、昼夜时间、雨雪湿润度、维度光照属性、相机水下/岩浆介质状态，以及上一帧相机位置、未抖动投影矩阵与当帧亚像素 `jitter` 偏移。
6. **画布分辨率硬绑定与 SDR 回写截断**：
   - `HdrSceneColor` 尺寸固定等于 Mojang 主目标尺寸，不支持 `RenderSize < DisplaySize` 的动态分辨率/TAAU 超分；`ModernWorldPipeline::SetupGraph`（`world_pipeline.cpp:107`）末尾经 `TransferCanvas` 将线性画布直接编码写回 `RGBA8_UNORM` `mirror`，在 `_worldHdr == false` 时上屏直接读取已被 8-bit `[0, 1]` 截断的 `mirror`，缺少显式 HDR Tone Mapping 接入位。

---

## 3. 战略锚定：桌面平台定位与 HPC 数据结构优先原则

下一阶段的大目标明确为：**专为桌面平台构建高质量、高保真、高性能自定义渲染管线**。围绕这一目标确立两条底层指导思想：

1. **渲染管线 = 数据源 + 基础数据结构 + 图形算法（HPC / Data-Oriented Design 思维）**：
   - 高性能 GPU 管线的吞吐上限、L1/L2 Cache 命中率、显存带宽效率与线程束利用率（Occupancy），在**数据源采集内容与最底层内存字节布局（SoA vs AoS、位压缩、空间局部性、寻址跳数）**阶段即已决定。不能只在上游遗留的面向逐 DrawCall 即时提交的数据结构上叠写复杂 Shader，而必须像 HPC 算子设计一样，从最基础的数据结构出发消除间接跳转与冷热数据混排，并补齐物理光照必需的空间数据源。
2. **彻底锚定桌面 GPU 微架构（IMR），剥离移动 TBDR 思维包袱**：
   - 移动平台（TBDR、依赖 Tile Memory / Subpass Input 省带宽、规避全局随机访存与重型 Compute）与桌面平台（IMR 独显/高性能核显、高达 20:1～40:1 的算存比、128B Cache Line、32/64-wide Wave 协同与片上 LDS、庞大 L2 缓存、全局 Bindless 描述符堆、GPU-Driven 间接执行、异步传输/计算队列及普及的硬件 Inline `RayQuery`）的最佳工作模式截然不同。
   - 现代自定义管线不再受 `TiledRasterPlan` / Subpass 架构束缚，全力贴近桌面硬件的合并访存、Wave 级归约、零绑定切换 MDI 与 Compute/RayQuery 混合流水线。

---

## 4. 面向桌面高保真高性能管线的基础设施补充蓝图

结合上述定位，对照 `Luciora`、`external/RadRay` 与 `external/LuisaCompute` 现有代码，规划以下四层前置基建补充：

### 4.1 数据源层（Data Sources）：从“仅提取表面三角面”扩展至“光源场 + 3D 体素场 + 环境场”

1. **解析发光体数据源（Analytical Block & Entity Emitters）**：
   - **必要性**：原版 1D 标量 `blockLight` 无入射方向 $\mathbf{L}$、无光源光谱色温、无物理距离衰减，导致室内与洞穴场景下 LabPBR 法线贴图 `_n` 与高光贴图 `_s` 无法产生任何方向性镜面高光（$\mathbf{N}\cdot\mathbf{H}$）和凹凸光影。
   - **采集设计**：在 `SectionCompiler` 构网扫描 `16×16×16` 方块并查询 `MaterialTable` 时（零额外方块遍历开销），顺带提取 `emission > 0` 的发光体素/合并发光簇列表（紧凑 `8–16 B/emitter`：局部位置/半径 + `MaterialID`/辐射强度），配合每帧动态发光实体与手持光源增量上传 GPU，驱动 **Froxel / Clustered Light Grid** 或 **ReSTIR DI**。
2. **紧凑 3D 稀疏体素场（Sparse Voxel Brick Pool / Clipmap）**：
   - **天然优势**：无需像传统引擎那样耗费 GPU 算力对三角网重体素化，Minecraft 客户端 `LevelChunkSection` 原生持有 `16×16×16` `PalettedContainer<BlockState>`。
   - **HPC 布局**：向 GPU 增量同步两层紧凑体素数据：
     - **64-bit 砖块占用位掩码**：每 `4×4×4`（64 格）仅用 **1 个 `uint64_t`（8 Bytes）** 记录不透明遮挡占用（单个 `16×16×16` 区段仅 **512 Bytes**）。在桌面 GPU L1/L2 Cache 中通过位指令（`tzcnt` / `firstbitlow`）执行 **Hierarchical Bitmask DDA 步进**，不依赖硬件光追即可在全系桌面显卡上高速完成**点光源接触软阴影、洞穴防漏光、体积光遮挡（Godrays）、屏幕外反射（SSR Fallback）与体素 AO**；
     - **材质/辐射度砖块层**：按需存储简化反照率、自发光与介质类型（水体、染色玻璃、植被），支撑体素全局光照（Voxel GI / 世界辐射度缓存）与彩色透射。
3. **2D 环绕高度场（Heightmap Clipmap）与完整物理环境帧包**：
   - 直接复用客户端区块现成的 `MOTION_BLOCKING` / `WORLD_SURFACE` 高度图，增量同步环绕相机的紧凑 `R16_SINT` 2D Clipmap，零额外深度渲染即可驱动**雨天露天淋湿遮挡（屋檐下干燥 vs 露天按 `porosity` 湿润积水）、远景体积云影与海拔高度雾**；同时补齐天体方向、维度属性、昼夜/雨雪强度、相机介质及帧间相机位移/Jitter 数据包。

### 4.2 基础数据结构与内存层次（HPC / Cache-Line 视角）：热冷分离与零二次跳转

1. **L3 地形几何入库重编码：告别原版 `160 Bytes/Quad` 与跨区双重随机寻址**：
   - **现有瓶颈**：[FaceBuckets.java:12-13](../../../src/client/java/dev/luciora/client/terrain/FaceBuckets.java) 与 [builtin_terrain_shaders.cpp:25-33](../../../rhi/src/shader/builtin_terrain_shaders.cpp) 沿用了原版 `32B 面头 + 128B (4×32B) 烘焙顶点 = 160 Bytes/Quad` 混合字典；VS 每顶点须先读面头取索引，再跨段跳转读烘焙顶点（Shadow/Depth Pass 每顶点跨两段读取 64B，85%+ 带宽被冷字段浪费）。
   - **重构方向**：利用 L3 架空原版缓冲池的排他自由度，在 [TerrainStaging.java](../../../src/client/java/dev/luciora/client/terrain/TerrainStaging.java) 入库期重编码为**定长 Cluster（如 64 或 128 Quads/Cluster，消除区段面数极度不均导致的 GPU Wave 负载倾斜）+ SoA 热冷双流**：
     - **几何热流（Geometry Stream，`~16 Bytes/Quad`）**：量化区段内局部坐标、3-bit 朝向/法线编码及 Cutout 紧凑 UV。**CSM 阴影与 Depth Pre-pass 仅线性顺序读取该热流，带宽直降 85%–90%，零二次跳转**；
     - **表面冷流（Shading Stream，`~24–32 Bytes/Quad`）**：完整 UV、染色、`MaterialID` + PBR 标志、四角纯体素 AO 与光照；
     - **面向桌面 Visibility Buffer（VisBuffer）扩展**：定长 Cluster + 稳定 Quad 寻址天然支持 **64-bit VisBuffer（光栅仅写出 `uint2(ClusterID, QuadID)`，着色阶段仅对屏幕可见像素拉取 Shading Stream 解算 PBR 与伴生图集，实现复杂材质零 Overdraw）**。
2. **刚体实例流重编码：告别 `192 Bytes/Instance` AoS 胖结构体 IA 拉取**：
   - **现有瓶颈**：`luciora_rigid_instance_desc`（192B AoS，含两个 `float4x4` 及仅剔除使用的 `AABB`）直接作为 IA Vertex Slot 1 步进（[rigid_depth.cpp:52-57](../../../rhi/src/world/rigid_depth.cpp)），深度/阴影阶段 75% 缓存行带宽被冷字段稀释，且仍由 CPU 循环逐批提交 `DrawIndexed`。
   - **重构方向**：仿射矩阵压为 `float3x4`（48B）；废除固定功能 IA 实例步进，拆分为 `BoundsStream`（24B，GPU Culling 读）、`PoseStream`（48B，变换热流）、`MotionStream`（48B，仅运动实例/速度阶段读）与 `ShadingStream` 四条独立 SoA `ByteAddressBuffer`（Programmable Pulling），并统一收拢至 GPU-Driven 间接绘制。

### 4.3 桌面 GPU 硬件最佳工作模式原语（协同 RadRay 与 Luisa XIR）

1. **全局 Bindless 描述符架构（SM 6.6 Dynamic Resources / Vulkan `DESCRIPTOR_INDEXING`）**：
   - 在上游 `RadRay`（当前 `BindingDescriptor` 仍为传统定长槽位）与 XIR 发射器中引入全局 Bindless Buffer Table 与 Bindless Texture2D Table：
     - 将全视距所有 64 MiB 地形几何页收敛为**单次零绑定切换的 `DrawIndexedIndirectCount`**（消除当前 `world_renderer.cpp:600` 的按页切参数集循环）；
     - 将不同贴图的刚体实体通过 `albedoTexIndex` 跨纹理合批，彻底消除桌面 GPU 前端的状态切换泡沫。
2. **面向 HPC Compute 的 XIR 发射器指令集补齐**：
   - 修复多绑定 `(Set, Slot)` 资源映射表与 `R16_UINT` 整数 `LoadTex2D`；
   - 补齐可配置 2D/3D `[numthreads(X, Y, Z)]` 与 `DispatchThreadID` / `GroupThreadID` / `GroupID`；
   - 补齐片上 **`groupshared`（LDS 共享内存）+ 组内同步屏障** 以及 **Wave / Subgroup Intrinsics**（`WaveActiveBallot`、`WavePrefixCountBits`、`WaveActiveSum/Min/Max`、`WaveReadLaneFirst`），支撑 Wave 级剔除流压缩（32/64 线程合并单次原子加）、**SPD 单遍连降 12 级 Hi-Z / Bloom Mip 链**及屏幕 Tile 光照/射线分块分类；
   - 补齐 `RWTexture2D` / `RWTexture2DArray` / `RWTexture3D`、`Gather4` 及 `fp16` / `uint16_t` 紧凑算术（降低 VGPR 寄存器占用，提升 Wave Occupancy）。
3. **两阶段 GPU-Driven Hi-Z 遮挡剔除、`DispatchIndirect` 与异步多队列重叠**：
   - 基于定长 Cluster 建立 **Two-Phase GPU Hi-Z Occlusion Culling**，一次在 GPU 端完成主视图地表遮挡剔除与 360° 全常驻池的多级 CSM 阴影剔除，配合 `DispatchIndirect` 按需派发有效 Tile 计算；
   - 启用 `RadRay` 底层已具备的 `QueueType::Copy` 与 `QueueType::Compute`（`external/RadRay/modules/gpu/include/radray/gpu/types.h:220`）：用 **Async Copy** 承载高速飞行时的海量区块/体素页后台 DMA 上传，用 **Async Compute** 在 CSM 深度光栅（ROP 瓶颈、ALU 闲置）期间并行重叠 Froxel 光源剔除、体积雾积分与大气 LUT 更新。
4. **硬件 Inline `RayQuery`（DXR 1.1 / `VK_KHR_ray_query`）战略预留**：
   - 桌面主流独显/核显已全系标配硬件 `RayQuery`。在 `RadRay` 规划 `BLAS / TLAS` 与 Inline `RayQuery` 扩展（无需重型 RT Pipeline / SBT），与 3D 体素场形成**“近场精细非体素几何（实体/船/楼梯/近处水体反射与接触阴影）用 `RayQuery` + 中远场用 3D 体素 DDA/辐射度缓存”**的桌面混合架构。

### 4.4 HPC 研发观测与快迭代基础设施

1. **内建 AOV / Debug View 诊断输出通道**：在管线基座预留调试视图切换（`MaterialID` 伪彩、世界法线、粗糙度/金属度/F0/孔隙度、纯体素 AO、Motion Vector、`ReactiveMask`、Hi-Z Mip、Cluster 密度/Overdraw 热力图、Tile 光源计数热力图）。
2. **基于 `yyjson` 的管线参数秒级热重载**：复用 [rhi/cmake/dependencies.cmake:37](../../../rhi/cmake/dependencies.cmake) 已链接的 `yyjson`，接通有状态 `WorldPipeline::Configure(json)` 与 `/luciora pipeline reload`，支持曝光、级联阴影切分、风摆、水体吸收、TAA 权重等连续参数免重启实时调优。
3. **硬件级剖析对齐**：完善 RDG 全量瞬态/持久资源的语义化 `SetDebugName` 与 Pass `PushDebugGroup`，配合 RenderDoc / PIX / Nsight / RGP 定量审查核心 Kernel 的 VGPR 寄存器压力、Occupancy 与 L1/L2 Cache Hit Rate。

---

## 5. 建议的基建施工次序

为避免后续开发高保真管线算子时反复拆改底层 ABI 与几何池，建议按以下四步自底向上推进：

1. **Step 1（着色器编译器与 Bindless 底座）**：升级 Luisa XIR 发射器至完整桌面 Graphics/Compute 指令集（多槽位 `(Set, Slot)` 资源表、`R16_UINT` 整数纹理加载、`RWTexture2D/Array/3D`、多维线程组、LDS `groupshared` + Barrier、Wave Intrinsics、`Gather4`、`fp16`），并协同上游 `RadRay` 评估落地全局 Bindless 描述符表。
2. **Step 2（有状态管线会话、细粒度分段回放与观测闭环）**：将 `WorldPipeline` 升级为每 `Renderer` 会话持有的有状态实例（承载跨帧历史资源、DRS/TAAU 独立渲染分辨率、`yyjson` 参数热重载与 AOV Debug View），支持在 `WorldNode` 级切分不透明/半透明 Pass 及多附件 G-Buffer，并为具备 `CAP_SHADER_REPLACEABLE` 的刚体、粒子与纯净外部地形打通管线侧原生 PSO 替换通道。
3. **Step 3（HPC 几何内存重编码与空间数据源补齐）**：在 L3 入库侧落地地形 **定长 Cluster + Position 热流 / Shading 冷流（SoA）** 与刚体 **SoA Programmable Pulling**；在提取侧补齐**天体/天气/时域相机物理包**、**区块与动态发光体列表（Analytical Emitters）**、**2D 高度场 Clipmap** 及**紧凑 3D 稀疏体素位掩码/辐射度池**，同时向阴影视锥开放全量 360° 常驻几何页。
4. **Step 4（桌面高保真渲染管线算子铺开）**：在稳固的数据源与 HPC 硬件底座上，按模块渐进组装 **VisBuffer / 混合延迟 LabPBR 着色**、**Two-Phase Hi-Z + 360° CSM 太阳阴影**、**Clustered 点光源高光 + 体素 DDA / Inline `RayQuery` 软阴影与 GI**、**物理水体折射吸收与透明合成**，以及 **TAAU + 物理 HDR 显示呈现**。
