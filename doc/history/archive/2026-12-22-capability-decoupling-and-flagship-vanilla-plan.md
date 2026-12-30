# 正交能力解耦、零信任多模组防线与纯原版旗舰 360° GPU 引擎实施计划

- **制定日期**：2026-12-22
- **代码基线**：Luciora `043affa`（场景契约 ABI v10 + LuisaCompute 着色器栈 GPU ABI 74）
- **关联架构设计**：[分层能力解耦、纯原版激进主攻与多模组零信任兼容架构设计记录](2026-12-22-capability-decoupling-and-multimod-compatibility-architecture.md) · [LuisaCompute 着色器栈迁移验收与 Tideworn 逐场归因](2026-12-22-luisa-shader-migration-verification.md)
- **文档性质**：一次性完成整个新底座重塑（编译器收尾、正交能力终局 ABI、零信任多模组防线、清退 Sodium 构网钩子与 `AtlasMaterialLut` 成果复用、纯原版 `L3` 360° 常驻 GPU 几何池与 GPU Compute Culling、以及现代线性 HDR 画布与 `0A/0B` 保底降级接入契约）的端到端实施计划。按三个可独立闭环提交与验收的执行检查点（`Checkpoint 1 → Checkpoint 2 → Checkpoint 3`）编排。**归档时尚未实施代码变更，文中所有门禁指标均记为待执行验收标准。**

---

## 目录

1. [设计守则与全局硬工程约束](#1-设计守则与全局硬工程约束)
2. [一步到位的终局正交能力 ABI 设计（场景 ABI v11 + GPU ABI 75）](#2-一步到位的终局正交能力-abi-设计场景-abi-v11--gpu-abi-75)
3. [Checkpoint 1：编译器收尾、清退 Sodium 构网寄生、`AtlasMaterialLut` 与零信任门禁（`L1 / L2`）](#3-checkpoint-1编译器收尾清退-sodium-构网寄生atlasmateriallut-与零信任门禁l1--l2)
4. [Checkpoint 2：纯原版旗舰路径激进接管（`L3` 360° 常驻 GPU 池 + `RadRay` `DrawIndexedIndirectCount` GPU 剔除）](#4-checkpoint-2纯原版旗舰路径激进接管l3-360-常驻-gpu-池--radray-drawindexedindirectcount-gpu-剔除)
5. [Checkpoint 3：双层线性 HDR 画布与受控画布转接（`0A`）/ 原样零改写直通（`0B`）闭环](#5-checkpoint-3双层线性-hdr-画布与受控画布转接0a-原样零改写直通0b闭环)

---

## 1. 设计守则与全局硬工程约束

### 1.1 必须长期坚守的四条架构设计守则（随 Checkpoint 1 同步写入 [`AGENTS.md`](../../../AGENTS.md)）

1. **纯原版旗舰自由度**：纯原版是 Luciora 的旗舰路径，拥有最大的优化自由度。
2. **外部所有权与成果复用**：外部渲染器（如 Sodium）享有其自身的数据所有权，Luciora 不侵入其私有构网内部，尽可能直接复用其已构建的几何池、可见性与间接绘制批次。
3. **正交能力契约解耦**：下层渲染引擎仅依赖正交的数据能力和物理契约，严禁依赖具体第三方模组身份。
4. **可证安全方可接管（保底零改写准则）**：整套架构显式容许并一等支持**“已知这段绘制必须执行，但无法证明自己能够安全修改它”**的状态；在此状态下，系统必须 **100% 保留其原有绘制语义与行为，并主动放弃一切依赖相关假设的优化**。

### 1.2 代码与上游协同硬约束（遵循 [`AGENTS.md`](../../../AGENTS.md)）

- **上游协同边界**：本地 `LuisaCompute` 保持 [`luisa.lock.json`](../../../native/luisa.lock.json) 干净检出；上游 `RadRay` **不设人为锁死限制**——当推进至 `DrawIndexedIndirectCount` 等通用 RHI 能力需求时，直接在上游 `RadRay` 仓库正交实现、通过测试并推送，随后更新 [`native/radray.lock.json`](../../../native/radray.lock.json) 指向新提交，保持 `external/RadRay` 工作树干净零本地未推送补丁。
- **Native C++20 规范**：严格保持 `.h` / `.cpp` 同名 1:1 配对（纯头 `platform.h` 除外）、头文件自包含、非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`；禁止二段式 `Init` 构造（可失败创建统一使用 `static Create(...)` + 局部 RAII）；全仓（含工具与测试）**严禁 `using namespace`**。
- **Java 25 与模块隔离规范**：严守 `dev.luciora.diagnostics → dev.luciora.bridge → dev.luciora.client` 单向无环依赖，禁止通配符导入；基准测试、视觉探针与合成冲突对抗夹具严格物理隔离在 `src/harness`（绝不打入发布 JAR）。

---

## 2. 一步到位的终局正交能力 ABI 设计（场景 ABI v11 + GPU ABI 75）

为避免在 Checkpoint 1～3 之间反复拆改跨语言协议，在 Checkpoint 1 一次性将 [`native/include/luciora/bridge.h`](../../../native/include/luciora/bridge.h) 升级至 **`LUCIORA_ABI_VERSION 11u`**，将 [`native/rhi/include/luciora/gpu.h`](../../../native/rhi/include/luciora/gpu.h) 升级至 **`LUCIORA_GPU_ABI_VERSION 75u`**：

1. **正交原子能力位掩码（`luciora_capability_flags`，取代顺序阶梯枚举）**：
   - 执行与画布位：
     - `LUCIORA_CAP_DRAW_PASSTHROUGH = 1u << 0`：必须执行但无法证明可安全修改，保留全部原始绘制行为（对应诊断档案 `0B 原样零改写直通`）；
     - `LUCIORA_CAP_SAFE_CANVAS_WRAP = 1u << 1`：已通过 4 项机械证明，允许安全执行输出 `sRGB → Linear` 转换与 `ReactiveMask` 写出（对应诊断档案 `0A 受控画布转接`）；
     - `LUCIORA_CAP_JITTER_REDIRECT = 1u << 2`：已证明绘制绑定了精确匹配当帧 `worldProjection` `(id, offset, size)` 的 UBO 切片，允许安全重定向 TAA 抖动投影；
     - `LUCIORA_CAP_SHADER_REPLACEABLE = 1u << 3`：完整 VS+PS 已通过闭世界纯净指纹核验，允许替换为 Luciora 原生世界/光照着色器；
   - 几何与空间位：
     - `LUCIORA_CAP_VERTEX_POSITION_KNOWN = 1u << 4`：顶点位置编码与世界变换未被未知篡改，允许安全参与几何深度阴影投射；
     - `LUCIORA_CAP_RESIDENT_360_SCENE = 1u << 5`：具备不受主相机视锥裁剪的 Native 360° 常驻几何池与紧凑 AABB，允许执行 GPU Compute Culling；
   - 材质与表面位：
     - `LUCIORA_CAP_ATLAS_MATERIAL_LUT = 1u << 6`：绑定图集具备有效 `R16_UINT` `AtlasMaterialLut` 查表纹理；
     - `LUCIORA_CAP_COMPANION_NORMAL = 1u << 7`：绑定图集具备有效 `_n` 伴生法线图集；
     - `LUCIORA_CAP_COMPANION_SPECULAR = 1u << 8`：绑定图集具备有效 `_s` 伴生高光图集；
     - `LUCIORA_CAP_EXACT_PRIMITIVE_MATERIAL = 1u << 9`：携带原位面头或实例级精确 `MaterialID`；
     - `LUCIORA_CAP_PURE_VOXEL_AO = 1u << 10`：携带剥离假方向暗化与生物群系染色后的四角纯净体素 AO；
   - 时域位：
     - `LUCIORA_CAP_MOTION_HISTORY = 1u << 11`：携带有效渲染帧历史变换 `prevMatrix` 或静态相机相对坐标。
2. **三级可逆接管级别枚举（`luciora_takeover_level`）**：
   - `LUCIORA_TAKEOVER_L1_PER_DRAW = 1`（原始缓冲 100% 在场，逐绘制即时可逆）；
   - `LUCIORA_TAKEOVER_L2_PREP_ELISION = 2`（省略帧内重复 CPU 列表/烤顶点准备，由编译期纯净管线集一票否决保护）；
   - `LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT = 3`（世界纪元排他接管常驻显存池并架空原版上传，仅限进世界与重载点锁定）。
3. **清理与扩展描述符**：
   - 从 `bridge.h` 移除 `LUCIORA_TERRAIN_SODIUM_COMPACT`、`LUCIORA_LAYER_CONSTANT_TAG`、`luciora_terrain_layer_desc::tag_slice`、`constant_tag[4]` 以及统计中的 `tag_heaps`、`constant_tag_layers`；
   - 在 `luciora_terrain_scene_desc` 中新增 `luciora_resource_id material_lut_atlas`、`uint32_t material_lut_width`、`uint32_t material_lut_height`、`uint32_t capability_flags` 与 `luciora_takeover_level takeover_level`；
   - 在 `luciora_semantic_draw_desc` 与 `luciora_opaque_draw_desc` 中各纳入 `uint32_t capability_flags`，使每条非地形/外部地形绘制均携带精确的正交能力位；
   - 保持 `SceneSink`（`native/src/scene/scene_sink.cpp`）对 `radray::gpu::Device` 零依赖，完整保留 ABI v10 确立的资源单调分配、不可变容量、更新期范围核验、每帧存活复查及累计错误即时查询契约。

---

## 3. Checkpoint 1：编译器收尾、清退 Sodium 构网寄生、`AtlasMaterialLut` 与零信任门禁（`L1 / L2`）

### C1.1 Luisa 着色器栈浅层收尾优化
1. **`.lcp` 容器预序列化反射表（缓存升至 `.luciora/shader-cache/v8/`）**：
   - 修改 [`rhi_program.{h,cpp}`](../../../native/rhi/src/shader/rhi_program.cpp)（容器魔数升为 `LPC8`）：在后台线程 `CompileProgram` 完成 `ValidateSpirv` 与 `TranslateDxil`（含 `ValidateDxilContainer`）后，将反射元数据（阶段、入口、顶点 `Location`/标量类型/宽度、绑定槽位/字节数、PushConstant、`UsesD3D12DrawBases`）直接序列化入容器头；
   - 主线程 `LucioraPipeline.register` → [`FrontendResourceRegistry::DecodePack`](../../../native/rhi/src/session/frontend_resource_registry.cpp) → `ReadProgram` 仅做魔数、偏移与边界校验并直接反序列化反射表，**彻底消除主线程对 58 个程序包的重复 `ValidateSpirv` 与 `ValidateDxil` 调用**。
2. **DSL 向量化、精确浮点修饰与缓存槽隔离**：
   - 升级 [`dsl_rhi_intrinsics.{h,cpp}`](../../../native/rhi/include/luciora/shader/dsl_rhi_intrinsics.h)、[`xir_dxil_emitter.cpp`](../../../native/rhi/src/shader/xir_dxil_emitter.cpp)、[`xir_spirv_emitter.cpp`](../../../native/rhi/src/shader/xir_spirv_emitter.cpp)：提供四分量向量纹理采样/加载（单次发射 `SampleGrad` / `SampleLevel` / `TextureLoad` 提取 `float4`）与单条 128-bit `uint4` `LoadRawBuffer4`（`mask = 0xF`），同步更新 [`builtin_output_shaders.cpp`](../../../native/rhi/src/shader/builtin_output_shaders.cpp) 与 [`builtin_terrain_shaders.cpp`](../../../native/rhi/src/shader/builtin_terrain_shaders.cpp)；
   - 为 `RasterStage` 增加 `PreciseMath` 字段，仅在顶点阶段开启 `set_disable_math_refactoring(true)` / `NoContraction`，释放片元阶段 FMA 融合；
   - 将 [`gpu.cpp`](../../../native/rhi/src/gpu.cpp) 中 `CreateBuiltins` 内置包与外部 `.lcp` 包的静态反射缓存槽分离；删除仓库遗留未引用的 `native/rhi/licenses/radray_dxc/`。

### C1.2 清退 15 个 Sodium 构网 Mixin 与 `TagHeap`，落地外部渲染器成果复用（`ExternalRhiProvider`）
1. **删除构网寄生层**：
   - 删除 `src/client/java/dev/luciora/client/mixin/terrain/` 下全部 15 个 `Sodium*` 类及 [`luciora.client.mixins.json`](../../../src/client/resources/luciora.client.mixins.json) 对应注册项；删除 `src/client/java/dev/luciora/client/terrain/sodium/` 整包（`TagHeap`、`CompactTags`、`SodiumBuild`、`RegionSections`、`SodiumTerrainAdapter`）及对应 `TagHeapTest`、`CompactTagsTest` 与 `tools/tag_control.py`；
   - 仅保留后端层的 [`SodiumDrawBackendMixin`](../../../src/client/java/dev/luciora/client/mixin/backend/SodiumDrawBackendMixin.java)（当 `LucioraGpuDevice` 激活时引导 `DrawBackend.VK_INDIRECT`）；
   - 移除 Native RHI 中 `compact` / `compact_pages` 6 个地形变体与 [`world_renderer.cpp`](../../../native/rhi/src/world/world_renderer.cpp) 的跨页标签洗牌逻辑，内置受管地形收敛为纯净 `packed` 路径。
2. **模组无关的世界相位切换与原生批次直通**：
   - 在 [`LevelRendererMixin`](../../../src/client/java/dev/luciora/client/mixin/world/LevelRendererMixin.java) 的 `LevelRenderer.render` 主世界通道入口增加幂等兜底：若外部模组跳过了原版 `extractSectionDrawGroups`，在此处自动触发 `WorldScene.extract()` 完成 `PRE_WORLD → WORLD` 相位切换（无需注入任何外部模组类）；
   - 当检测到外部地形引擎（如 Sodium）或原版未进入受管驻留时，激活 `ExternalRhiProvider`：向 `SceneSink` 提交 `0` 驻留区段 + 完整图集句柄，并在 [`TerrainScopeMixin`](../../../src/client/java/dev/luciora/client/mixin/world/TerrainScopeMixin.java) `Scope.TERRAIN` 作用域内**零重排直通重放外部引擎的原生 `VKIndirectDrawBatch`**（在同画质阶段遵循守则二与守则四，不强行替换 Sodium 自身的区块 Shader，直接拿满原生缓存批次吞吐并立省 `~385 MiB` 显存）。

### C1.3 `AtlasMaterialLut` 图集空间材质烘焙与实验参数化
1. **双时机刷新与确定性共享贴图消歧**：
   - [`PbrAtlases`](../../../src/client/java/dev/luciora/client/material/PbrAtlases.java) 在 `AtlasIds.BLOCKS` 拼接上传时保存各 `TextureAtlasSprite` 的像素矩形 `(x, y, width, height)`；
   - 在 [`MaterialTable.reload`](../../../src/client/java/dev/luciora/client/material/MaterialTable.java)（覆盖进世界 `setLevel`、`F3+T` 资源重载与 `/luciora materials reload`）时遍历当前 `ModelManager` 方块/流体精灵引用，生成或更新 `R16_UINT` `AtlasMaterialLut` GPU 纹理；
   - **共享精灵确定性消歧**：流体精灵与单一材质精灵 1:1 写入精确 `MaterialID`；多状态共用同一精灵且材质不同时（如 `furnace[lit=true]` 与 `lit=false` 共用石头顶面/侧面），优先取 `block.defaultBlockState()` 基础非激活态材质，状态独占精灵（如 `furnace_front_on`、`redstone_lamp_on`、`copper_bulb_lit`）自然获得激活态发光材质，并在诊断日志记录共享消歧项数。
2. **分辨率/网格步长实验参数化**：
   - 支持通过配置参数切换 `AtlasMaterialLut` 生成粒度（`1:1` 主图集 Mip 0 全分辨率 vs 按全部精灵矩形坐标最大公约数 `GCD` 自动降采样网格，遇到奇数偏移/`1×1` 模组精灵自动退回 `1:1`）；
   - 描述符显式携带 `material_lut_width` / `material_lut_height`（着色器亦可通过 `GetDimensions` / `OpImageQuerySizeLod` 动态获取尺寸并按点采样读取），在实机原版与模组图集上对比显存占用、采样边界精度与 GPU 缓存表现后锁定默认档位。

### C1.4 零信任末端门禁、`L1 / L2` 保守准入、`/luciora status` 与对抗测试
1. **启动期 ASM 原子注入组熔断**：
   - 升级 [`TerrainPlugin.java`](../../../src/client/java/dev/luciora/client/mixin/TerrainPlugin.java)：利用只读 ASM `ClassNode` 核验所有非公开注入目标（原版构网注入组、`SodiumDrawBackendMixin` 等）的方法描述符与关键指令特征，并探测是否有第三方 Mixin 触碰了 `LevelRenderer` / `SectionRenderDispatcher` / `ChunkSectionsToRender`。组内任一锚点异常即**整组原子熔断不注入**，记录明确原因。
2. **编译/重载期闭世界管线指纹门禁**：
   - 扩展 [`ShaderOrigins`](../../../src/client/java/dev/luciora/client/world/ShaderOrigins.java) + [`Pipelines`](../../../src/client/java/dev/luciora/client/world/Pipelines.java) 至全部世界与地形管线，校验 `(GLSL 来源包闭世界信任 / 展开后 SPIR-V 归一化摘要, VertexFormat 槽位步长偏移签名, Blend/Depth 状态)`；
   - **修正 [`GlslTranslator.java:81`](../../../src/client/java/dev/luciora/client/renderpearl/GlslTranslator.java) 的 D3D12 零基特判漏洞**：仅当 `ShaderOrigins` 证明 `minecraft:core/terrain` 及其全部 `#moj_import` 源自未经篡改的 `"vanilla"` 包时，才允许启用 `packedMultiDraw` 省略 D3D12 `drawBase` 注入；一旦被资源包/模组覆盖，完整保留 `drawBase` 原始语义。
3. **`L2` 帧准备省略的一票否决保守准入（严格执行守则四）**：
   - 重构 [`WorldScene`](../../../src/client/java/dev/luciora/client/WorldScene.java) 与 [`ManagedLayersMixin`](../../../src/client/java/dev/luciora/client/mixin/terrain/ManagedLayersMixin.java)：首帧与资源重载首帧固定处于观测态不省略；
   - 只要启动期检测到第三方钩子触碰地形提取/绘制调度类，**或** `compilePipeline` 注册过任何消费地形布局（`BLOCK` 顶点/区块绑定）但未通过纯净指纹核验的自定义管线，**直接一票否决关闭该会话的 `L2` 省略**（完整保留每帧原版间接列表构建，绝不用 Native 切片猜测代画未知管线，确保任意时刻动态热切 100% 维持原版行为）。
4. **证据级诊断与合成冲突对抗门禁**：
   - 新增客户端命令 **`/luciora status`** 并在进世界/重载时输出契约诊断报告（展示后端、地形提供器、各域 `LUCIORA_CAP_*` 能力位与档案标签、`L1/L2` 接管状态及任何触发熔断或放弃优化的精确管线/资源包证据）；
   - 在 `src/harness` 新增 4 组合成冲突对抗夹具（① 资源包篡改 `core/terrain` GLSL；② 同字节步长异义 `VertexFormat`/额外 Uniform；③ `Sodium + 地形着色器覆写` 叠加；④ 预注册非纯净地形管线一票否决 `L2` 省略并中途热切）；
   - **Checkpoint 1 验收门禁**：同步更新 `AGENTS.md` 与 `README.md`；Debug/Release 4 项 CTest、clang-format/clang-tidy、Checkstyle、Gradle `check` / `nativeTest*` / 打包校验、Python 单测全过；Windows 双后端 × 双源 **288/288 对截图 MAE `< 3.0`** 且验证层/ABI v11 审计 `0` 错误；Tideworn 配对复测确认 118 管线主线程注册累计耗时回落至 **`< 30 ms`**，Sodium 专用显存峰值下降 **`~350+ MiB`** 且吞吐回升至 M1 原生透传水平。

---

## 4. Checkpoint 2：纯原版旗舰路径激进接管（`L3` 360° 常驻 GPU 池 + `RadRay` `DrawIndexedIndirectCount` GPU 剔除）

### C2.1 上游 `RadRay` 正交补齐 `DrawIndexedIndirectCount` 并推进锁文件
- 在上游 `RadRay` 仓库为 `radray::gpu::Device`、`CommandEncoder` 与 `RDGBuilder` 正交补齐跨后端计数间接绘制原语 **`DrawIndexedIndirectCount`**（D3D12 `ExecuteIndirect` 带 count buffer + Vulkan `vkCmdDrawIndexedIndirectCount`，含设备能力查询 `Features.IndirectDrawCount`、RDG `BufferUse::Indirect` 自动屏障及上游单测），推送至上游后运行 `tools/radray.py install` 并更新 `native/radray.lock.json`。

### C2.2 `L3` 世界纪元排他接管准入与安全退出协议
- `LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT` **严禁在游玩帧间热开启或热回退**：
  - 仅在 `Minecraft.setLevel`（进入新世界纪元）或 `F3+T` 资源重载完成点进行裁决；
  - 必须同时满足两项静态证明方可锁定开启 `L3`：① 启动期 ASM 审计确认无任何第三方模组触碰 `LevelRenderer`、`SectionRenderDispatcher`、`UberGpuBuffer` 或 `ChunkSectionsToRender`；② 当前全部已编译管线与生效资源包中零非纯净地形管线；
  - 任一条件不满足则整场世界保持原版 `UberGpuBuffer` 正常上传（最高仅启用 `L1/L2`）；若玩家在 `L3` 运行中途通过 `F3+T` 换入篡改地形的资源包，在重载加载界面内退出 `L3` 并合法调用 `levelExtractor.allChanged()` 重建原版缓冲，游玩过程零闪黑。

### C2.3 纯原版全层分桶、构网直入 Native 360° 常驻 GPU 池与刚体免空烤
1. **全层分桶与 360° 常驻上传（`CAP_RESIDENT_360_SCENE`）**：
   - 保留原版 `SectionCompiler` 构网前端（100% 兼容常规内容模组与标准 FRAPI/Indigo 几何注入）；
   - 扩展 `SectionGeometry`：为 `CUTOUT` 补齐 7 朝向分桶与紧凑子包围盒，收编 `TRANSLUCENT`；
   - 在 `L3` 锁定有效期内，构网线程产出的区块缓冲（原位携带 `CAP_EXACT_PRIMITIVE_MATERIAL | CAP_PURE_VOXEL_AO`）直接通过围栏安全暂存通道上传至 Native **`GpuWorldScene` 360° 常驻分页几何池**（所有已加载区段无论是否在主相机当前视锥内均常驻在池，仅随区块卸载释放），**彻底跳过原版 `StagingBuffer → UberGpuBuffer` 上传拷贝，并在稳态主线程直接短路 `extractSectionDrawGroups` 遍历**。
2. **纯刚体批次免 CPU 烤顶点**：
   - 在确认实体管线纯净且当前 `RenderType` 批次满足全刚体无回退混排证明时，跳过 `ModelPart.compile` 向原版 `BufferBuilder` 的冗余 CPU 顶点写入，仅更新 `RigidMeshes` 实例流；一旦同一批次出现非标部件则自动退回保留原版写顶点路径。

### C2.4 Native RDG GPU Compute Culling（主视图 + 多视角阴影扩展预备）
- 使用 Luisa C++20 DSL 编写内置 Compute Culling 内核：读取 `GpuWorldScene` 360° 常驻区段表（紧凑 AABB + 7 朝向掩码 + 区段层切片）与可选上一帧深度 Hi-Z 金字塔，对主视图（及 `K = 1..4` 独立视锥探针）在 GPU 上并行执行视锥/朝向/遮挡剔除，按距离分桶（保障 Early-Z 由近及远顺序）直接写出紧凑间接参数与 `DrawIndexedIndirectCount` 计数缓冲。
- **Checkpoint 2 验收门禁**：Debug/Release CTest（新增 `gpu.world_cull` Compute 剔除单测）、静态检查、288 对截图 MAE `< 3.0`、双后端验证层 `0` 错误；专项对抗测试验证① 安装触碰地形类的模拟模组时自动拒绝进入 `L3`、② `L3` 下 `F3+T` 切入篡改地形资源包安全回退原版 `UberGpuBuffer` 零缺块；Tideworn 复测验证纯原版主线程 CPU 与每帧分配显著下降，且 K=4 多视角 GPU 斜率较旧空片元全量绘制显著收敛。

---

## 5. Checkpoint 3：双层线性 HDR 画布与受控画布转接（`0A`）/ 原样零改写直通（`0B`）闭环

### C3.1 双层线性 HDR 主画布（`HdrSceneColor` + `UiLayer`）
- 在 Native RDG 中建立世界阶段瞬态线性 `RGBA16F HdrSceneColor`、`R8_UNORM ReactiveMask` 与共享硬件 `MainDepth`，将 2D `SCREEN_GUI` 隔离至独立 `UiLayer`，由 `OutputPass` 统一执行色调映射、HDR/SDR 显示传输编码与 UI 合成（保持 `MainTarget` 4B/px 截图回读兼容）。

### C3.2 四条件机械准入的受控画布转接（`CAP_SAFE_CANVAS_WRAP`，即 `0A`）
- 对未获 `CAP_SHADER_REPLACEABLE`（必须运行模组自带 Shader）、但**同时通过以下全部 4 项机械证明**的世界绘制，授予 `CAP_SAFE_CANVAS_WRAP`，由 [`SpirvPipelineTransformer`](../../../src/client/java/dev/luciora/client/renderpearl/spirv/SpirvPipelineTransformer.java) 自动派生轻量画布转接变体：
  1. 当前 `RenderPass` 渲染目标确认为主世界颜色+主深度画布（**绝非**模组自建的私有离屏 RTT）；
  2. 片元着色器为标准单颜色 `vec4` 输出（或标准原版 OIT 子通道签名）；
  3. 混合状态仅限 `BLEND_NONE`、`BLEND_ALPHA` 或 `BLEND_ADDITIVE`（排除反色 `ONE_MINUS_DST_COLOR`、乘法等依赖 `[0, 1]` 伽马上界的非线性混合）；
  4. **抖动独立核验（`CAP_JITTER_REDIRECT`）**：仅当某 UBO 绑定的 `(resource_id, byte_offset, byte_size)` 与当帧 `GameRenderer` 主世界 `worldProjection` 切片精确相等时，才将该槽位重定向至带 TAA 亚像素抖动的投影矩阵；否则保持原绑定不动。
- 转接变体保留原始顶点与片元全部核心逻辑，仅在片元出口将颜色做 `sRGB → Linear` 变换写入 `HdrSceneColor`，并向 `ReactiveMask` 写出响应权重防 TAA 拖影。

### C3.3 零语义改写保底直通（`CAP_DRAW_PASSTHROUGH`，即 `0B` —— 守则四终极防线）
- 凡无法同时证明上述 `0A` 条件的绘制，仅置位 `CAP_DRAW_PASSTHROUGH`，**严格禁止对其 SPIR-V 指令、附件签名或投影绑定做任何改写**：
  1. **模组私有离屏 RTT**：100% 独立原样录制与执行；
  2. **画入主目标的末尾特殊混合叠加**（如反色准星或置顶特效）：排入 Tonemap 完成、转回普通 LDR Gamma 画布之后的 `POST_TEMPORAL` 合成阶段原样执行；
  3. **主世界几何中段与主深度强耦合且不可转接的不兼容绘制**：RDG 当帧自动放弃线性 HDR 画布假设，**整帧平滑降级回与原版等价的 LDR Gamma 主画布直通模式**，完整保留模组原有视觉效果，并在 `/luciora status` 中明确记录触发整帧 LDR 保底的具体管线证据。

### C3.4 门禁与后续 M3 / M4 画质特性承接边界
- **Checkpoint 3 验收门禁**：新增 `src/harness` 3 组画布边界对抗夹具（① 模组私有离屏非颜色 RTT 零篡改读回验证；② `ONE_MINUS_DST_COLOR` 反色混合在高亮场景下零负值黑斑验证；③ 主世界中段注入不兼容多附件/特殊混合绘制触发整帧平滑退回 LDR 画布且 `/luciora status` 准确存证验证）；双后端 × 双源 288 对截图 MAE `< 3.0` 且验证层 `0` 错误。
- **后续 M3 / M4 无缝承接**：完成 Checkpoint 1～3 后，后续全部现代光照、PBR 材质、水波折射/反射、树叶风摆、多级 CSM 太阳阴影 + 屏幕空间接触阴影及 TAAU 算子只需纯粹按 `LUCIORA_CAP_*` 原子位消费数据——纯原版旗舰路径享满血 360° 阴影与逐面纯 AO PBR，Sodium 外部引擎享零损耗原生批次复用 + `AtlasMaterialLut` PBR，任意复杂多模组组合均能在可证边界内局部协同或无损退回保底行为。
