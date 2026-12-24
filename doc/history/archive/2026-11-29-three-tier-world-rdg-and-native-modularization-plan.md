> - 适用: 执行或评审基于 ABI 30 工作树源码审计定稿的三层世界分流、C++ 独占世界 RDG（`VanillaRenderer`）、`native` 镜像子目录模块化、`<core/platform.hlsli>` 全链路迁移与 M5 视觉/性能闭环计划
> - 权威: 经用户授权保存的架构审查结论与收敛实施计划，收束并替代 [2026-11-28 双轨着色器与管线兼容计划](2026-11-28-cpp-srp-dual-track-shader-and-pipeline-compat-plan.md) 中的未完成项与偏离实现，不构成当前已实现契约；当前实现见 [架构地图](../../architecture/overview.md)、[Native runtime](../../architecture/native-runtime.md)、[Shader pack](../../architecture/shader-pack.md)、[互操作与加载](../../architecture/interop.md) 与 [Minecraft 接入](../../architecture/minecraft-integration.md)
> - 锚点: `native/radray.lock.json`, `native/CMakeLists.txt`, `native/include/raynium/bridge.h`, `native/src/command_tape.cpp`, `native/src/scriptable_renderer.cpp`, `native/src/srp_shader_library.cpp`, `native/src/legacy_shader_programs.cpp`, `gradle/native.gradle`, `tools/compile_shader_pack.py`, `src/client/java/dev/raynium/client/config/RayniumConfig.java`, `src/client/java/dev/raynium/client/renderpearl/GlslTranslator.java`, `src/client/java/dev/raynium/client/renderpearl/ShaderPackResources.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java`, `src/client/java/dev/raynium/client/pipeline/WorldFrameGraph.java`, `src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java`

# 三层世界分流、C++ 独占世界 RDG、`native` 镜像模块化与 `<core/platform.hlsli>` 收敛计划

- 原记录日期：2026-11-29
- 状态：经源码审计与 `/grill-me` 架构访谈确认的重构与验收计划。同日未提交工作树已先行更新 [radray.lock.json](../../../native/radray.lock.json)、检出锁定版上游 `RadRay` 并移除本地帧槽计量补丁；其余架构重构、目录重组、着色器宏迁移、规范清零与实机视觉/性能验收待按本文里程碑执行。
- 范围：清理 ABI 30 工作树遗留的 `CommandTape` Opcode 19～30 重排器、v1 着色器兼容层与超前 Java 扩展注册胶水；落地“三层分流 + C++ 独占世界 RDG”（含原生 C++ `VanillaRenderer` 与带 Forward Compat Overlay Pass 的隔离测试渲染器）；将 `native/` 平铺源码重组为对齐 `RadRay` 的六子域镜像目录；随包提供完整 `shaderlib` 并将全仓 HLSL 迁移至 `#include <core/platform.hlsli>`；清零并发/PMR 缺陷、编码规范违例与格式化偏差，跑通 86 场双后端视觉回归与原存档实机基准。
- 来源：2026-11-28 至 2026-11-29 会话对 ABI 30 工作树的逐层源码审计、用户提出的“三层分流 + C++ 独占世界 RDG”方案及六轮确认决策。

---

## 0. ABI 30 工作树审计结论与用户确认决策

### 0.1 ABI 30 提交源码审计现状

[2026-11-28 双轨着色器与管线兼容计划](2026-11-28-cpp-srp-dual-track-shader-and-pipeline-compat-plan.md) 在上一轮提交中完成了随包 `dxcompiler.dll`（Schema 2）、`.rnsp` v2 六段容器、18 个内置手写 HLSL 家族（覆盖全部 133 组原版着色器输入 / 132 个程序键与 5 条内置 `post_effect` 链）、进程内 LWJGL `Shaderc` + `SPIRV-Cross` + 随包 DXC 转译缓存（`.raynium/shader-cache/v3/`）、`core/terrain` `MULTIDRAW_TERRAIN` 覆盖适配以及 `RN_TEXTURE_FRAME_LOCAL` 帧局部纹理能力。

全仓源码与构建产物审计同时确认了四类必须收敛的结构性问题：

1. **世界管线与 `CommandTape` 职责倒置，未真正落地 C++ `VanillaRenderer`**：
   - C++ 侧并未实现原计划设计的 `VanillaClearAndSkyPass`、`VanillaOpaquePass`、`VanillaOitFeature`、`VanillaEntityOutlineMaskFeature`、`VanillaOverlayGizmoFeature`。[scriptable_renderer.cpp](../../../native/src/scriptable_renderer.cpp) 中的默认 `_vanilla` 只是 `RecordedVanilla = true` 的空标记。
   - Java 侧仍由 MC `LevelRenderer` 逐阶段驱动，通过新增的 Opcode 19～30 将一帧世界渲染切成十余条子流塞进 [command_tape.cpp](../../../native/src/command_tape.cpp)（膨胀至 1064 行），再由 `ScheduleVanillaEvents` / `ScheduleWorldFrame` 二次拼装，并在每次世界绘制上无条件追加 Opcode 24/25 `worldStages` 伴生记录。
   - 该折中设计直接引入了多处缺陷：`Passes[0]` 为 Blit/Compute 时 `ExecuteWorldPipeline` 丢失阶段附件清屏值；激活 `raynium:urp_*` 且开启 OIT 时会将 3 条 OIT 阶段流全部重放到 `mainTarget`（透明几何重复绘制 3 遍，`Outline` 串入主颜色缓冲）；混合非空与空 `LightMode` Pass 时提前刷出非光栅拷贝导致读写乱序；[LevelWorldFeatureScopeMixin.java](../../../src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java) 在执行期延迟读取 `targets.main.get()`，遇后置外部 `FramePass` 替换主目标句柄时会解引用错误版本。
2. **v1 遗产与超前扩展胶水未清理，且 `native/` 全部平铺**：
   - 生产客户端已完全不使用 v1，但代码树新增了 350 行的 [legacy_shader_programs.cpp](../../../native/src/legacy_shader_programs.cpp) 打入正式 `rayniumruntime.dll`，保留了测试资源 v1 `default.rnsp`（3.8 MB）、3 份纯 v1 根 `.hlsl`、`convert_vanilla_shaders.py`、已废弃的 `compile_shader_override.py`、零调用死文件 `index_vanilla_shaders.py` 及零调用的 `NativeRenderer.registerPipeline` 旧重载。
   - `native/include/raynium/`（39 个头）与 `native/src/`（37 个实现）共 76 个文件全部平铺在同一层级，公开 C ABI 与内部实现混放。
3. **HLSL 未遵循 `RadRay` `<core/platform.hlsli>` 规范，且运行期缺少随包 `shaderlib`**：
   - `native/shaders/**`、[GlslTranslator.java](../../../src/client/java/dev/raynium/client/renderpearl/GlslTranslator.java) 与测试内联 HLSL 共计 70 余处直接书写裸 `[[vk::binding]]`、`[[vk::push_constant]]`、`[[vk::image_format]]` 及手写 `#ifdef __spirv__`，且顶点输入未写 `VK_LOCATION`（条件宏裁剪中间属性时 SPIR-V location 会顺移）。
   - [gradle/native.gradle](../../../gradle/native.gradle) 仅随包复制了 `common/per_view.hlsli`，未打包 `external/RadRay/shaderlib/**`，运行期松散 HLSL 与 `GlslTranslator` 无法解析 `<core/platform.hlsli>`。
4. **并发/PMR 隐患、规范偏离与 M4/M5 验收缺口**：
   - `RendererFrontend` 在前端线程直接析构退役的 `ImmediatePipeline`，存在并发销毁底层 RHI 布局的风险；`ImmediateDraw` 将借用短期 `GetScratchMemoryResource()` 的 `DrawBaseBuffers` 跨两帧挂到 `FrameSlot::_objects`；`ImmediatePipeline::Resolve` 在 `Prepare` 热路径逐 draw 查两张 `std::map`；无地形覆盖时 `TerrainResidency` 仍每帧拷贝 `drawIds`。
   - 全仓有 100 个 `.java`/`.h`/`.cpp` 文件未通过 `clang-format --dry-run --Werror`，11 个 Java 文件含通配符 `import`，19 个文件含无冲突内联全限定名，C++ 存在 `std::string` 误用、跨文件方法定义、非 `constexpr` 头文件内联与 MSVC `/W4` `C4456`/`C4457`/`C4996` 告警。
   - 真实 `LevelRenderer.render` 世界路径缺少自动化探针，`build/validation/` 的 86 场双后端视觉回归与原存档实机跑图基准尚未在新架构上执行。

### 0.2 用户明确确认的六项全局决策

1. **采用“三层分流 + C++ 独占世界 RDG”架构**：
   - **第 ① 层（世界外 <5% Draw）**：GUI、图集动画、Lightmap、`PostChain` 及世界前后外部 `FramePass` 走纯 `CommandTape` 直通；砍掉 `CommandTape` 中扭曲的 Opcode 19～30 子流重排器，仅保留单个 `ExecuteWorld` 锚点。
   - **第 ② 层（世界内 95%+ 主力几何）**：常驻地形 `TerrainResidency` 与 `StaticGeometryRegistry` 刚体模型/粒子/阴影实例池脱离 `CommandTape`，作为纯 C++ 结构化场景数据直接供 `ScriptableRenderer` 建图与多趟重用，彻底取消 Opcode 24/25 伴生录制。
   - **第 ③ 层（世界内 ~5% 动态/长尾几何）**：天空、线框、特殊实体与第三方 Mod 动态顶点由 Java 无物理附件 Collector 单次采入 `WorldDrawList`，交由 C++ 按队列消费。C++ `VanillaRenderer` 凭 `rn_world_state` 传入的 5 个已编译全屏辅助管线句柄与按需采集的三阶段 OIT 槽完整编排原版世界 RDG；自定义 PBR/HDR/URP 管线在主光照后通过复用主深度的 Forward Compat Overlay Pass 补画 `Origin == CUSTOM` 的第三方 Mod 动态几何。
2. **彻底清退全部 v1 着色器遗产，并精简超前 Java 扩展 API**：
   - 迁移全部剩余 C++/Java 旧单测至 v2，彻底删除 `legacy_shader_programs`、v1 包与旧转换脚本；首期一并移除过度设计的 Java `WorldPipelines` / `rn_register_world_renderer` 序列化注册口，仅保留 `raynium.json` 的 `renderPipeline`（及 `-Draynium.render.pipeline`）在内置 C++ `VanillaRenderer` 与内置测试隔离管线间切换，C ABI 升级至 **ABI 31**。
3. **`native/` 采用对齐 `RadRay` 的镜像子目录结构，不使用 `runtime` 命名**：
   - 顶层 `native/include/raynium/bridge.h` 仅保留唯一公开 C ABI 头；内部按 `native/include/raynium/{abi,session,shader,tape,scene,pipeline}/*.h` 与 `native/src/{abi,session,shader,tape,scene,pipeline}/*.cpp` 对称镜像，统一使用 `#include <raynium/子域/xxx.h>`。
4. **全链路统一 `<core/platform.hlsli>` 并随包附带完整 `shaderlib`**：
   - 将锁定 `external/RadRay/shaderlib/**` 打入客户端 JAR 作为内置系统尖括号 include 根（计入 v3 缓存键）；`native/shaders/**`、`GlslTranslator` 生成代码与全部测试 HLSL 清零裸 `[[vk::...]]`，统一改用 `VK_BINDING`、`VK_PUSH_CONSTANT`、`VK_IMAGE_FORMAT`，并为顶点输入与跨阶段接口补齐显式 `VK_LOCATION`。
5. **升级上游 `RadRay` 并移除本地帧槽计量补丁**：
   - 更新 `native/radray.lock.json` 至已合入 `FrameSlot::GetMemoryUsage`、`MappedBufferPages::GetUsedBytes` 与 `RenderGraphFramePipeline::GetUploadPageUsage` 的上游提交，检出源码并删除 `native/cmake/radray-frame-memory.{cmake,patch}`（已在同日工作树先行执行）。
6. **一次闭环全部并发/PMR 修复、热路径瘦身、编码规范清零与 M5 实机验收**：
   - 将前端线程管线退役修复、`FrameSlot` scratch 生命周期修正、PSO 按附件格式本地缓存、无覆盖跳过 `drawIds` 拷贝、Java/C++ 规范与 `clang-format` 零违例，以及 86 场双后端视觉回归（`pixelsAbove2 == 0`）和原存档实机跑图基准（预热后 `LinearOverflow == 0`）全部纳入本次计划门禁。

---

## 1. 支柱一（`C1`）：“三层分流 + C++ 独占世界 RDG”与 ABI 31 收敛

### 1.1 三层负载分流与数据通路

```text
Java 渲染线程 (Minecraft 26.3)                                 Raynium Render 工作线程 (Native C++)
───────────────────────────────────────────────────────────    ───────────────────────────────────────────────────────────
① 世界外工作 (<5% Draw: Lightmap / 图集 / PostChain / GUI)
   RayniumCommandEncoderBackend + RayniumRenderPassBackend  ──► TapeCompiler 解码精简 CommandTape (Upload/Copy/RasterPassPlan)
   在 raynium_world 节点位置仅写入单条 ExecuteWorld(nodeIdx) ──► 在同一 RDGBuilder 的精确拓扑位置转交 ScriptableRenderer

② 世界内 95% 主力常驻几何 (脱离 CommandTape)
   TerrainCapture / TerrainResidency 准备区块视图            ──► TerrainResidency 常驻几何池 + 按层分页参数 (Solid/Cutout/Trans)
   ModelFastTrack / ParticleFastTrack / ShadowFastTrack     ──► StaticGeometryRegistry 16 MiB 页 + WorldInstanceBatch 结构化表

③ 世界内 5% 动态/长尾几何 (无物理附件单次采集)
   WorldDrawCollector 录入顶点切片 + 管线 + 绑定 + 队列/来源 ──► WorldDrawList (PMR 不可变有序流，经典透明保留实例↔回退交错序)
```

1. **第 ① 层：精简 `CommandTape` 回归纯命令翻译器**：
   - 移除 `BeginWorldDraws`(19)、`EndWorldDraws`(20)、`ExecuteWorldPipeline`(21)、`SetWorldDrawMetadata`(22)、`SetWorldDrawOrigin`(23)、`WorldDrawAlternative`(24)、`WorldInstancedAlternative`(25)、`BeginWorldFrame`(26)、`ExecuteWorldFrame`(27)、`BindWorldAttachment`(28)、`SetWorldView`(29)、`WorldRenderEvent`(30) 共 **12 个旧世界 Opcode**，以及世界外的 `RetainedTerrain` / `InstancedGeometry` 混合路径（离屏场景单测统一通过提交结构化 `WorldFrameDesc` 驱动）。
   - 新增单一锚点命令 **`Opcode::ExecuteWorld`**（携带 `uint32_t worldFrameIndex`），引用随 `rn_batch_desc` 提交的 `rn_world_frame_desc` 数组项（常规每帧 1 项；若外部 Mod 在 `clear` 与 `main` 之间强插独立 `FramePass` 或显式 `encoder.submit()`，则按实际拆分的 `raynium_world` 节点顺序生成多项）。
   - 世界前后的上传、纹理拷贝、读回、`entity_outline` 等 `PostChain` 光栅 Pass、外部 `FramePass`、3D HUD、GUI 与最终交换链 `OutputPass` 继续原样走 `CommandTape`，与 `ExecuteWorld` 共享同一批次的 `RDGBuilder`。
2. **第 ② 层：纯 C++ 结构化常驻世界数据**：
   - **驻留地形**：`rn_world_frame_desc` 直接关联本次世界节点的 `terrainViewIndex` 与主材质图集/光照图采样描述。C++ `VanillaRenderer` 与自定义管线直接向 `TerrainFeature` 请求任意阶段（`Solid`、`Cutout`、`Translucent`、`Wireframe`、三阶段 `OIT` 或未来 `URP` 阴影/GBuffer），无需通过命令带字节流二次编码。
   - **常驻刚体模型、紧凑粒子与实体阴影实例表**：`ModelFastTrack`、`ParticleFastTrack`、`ShadowFastTrack` 将实例字节直接写入批次 `instance_uploads`，并在结构化表 `WorldInstanceBatch` 中记录 `{Domain(Entity/Particle/Shadow), Queue, OitStageMask, MaterialPipelineHandle, BindingSlice, MeshRunSlice, InstanceOffset, InstanceCount}`。
   - **C++ 原生多模式切换（零伴生命令膨胀）**：原版管线注册时固定所属 `MaterialArchetype`（如 `raynium:entity`、`raynium:particle`、`raynium:entity_shadow`）及家族变体名。C++ `ScriptableRenderer` 在 `UniversalRenderer` 等多趟管线下直接向 `SrpShaderLibrary` 查询同一材质原型下的目标 `LightMode`（如 `raynium:urp_forward`），不再在 Java 侧逐 draw 重复写入多套 48 B 绑定记录。
3. **第 ③ 层：无物理附件 `WorldDrawList` 与保序交错引用**：
   - `WorldDrawCollector`（实现 Mojang `RenderPass`）不绑定物理纹理附件，仅收集天空、云、世界边界、天气、轮廓掩码、Gizmo、即时回退实体/粒子以及第三方 Mod 自定义 `RenderType` 的绘制项。
   - 每条队列（`Sky`、`Opaque`、`TranslucentBeforeTerrain`、`TranslucentAfterTerrain`、`Clouds`、`Weather`、`WorldBorder`、三阶段 `OitFeatures[3]` / `OitWorldBorder[3]` / `OitWeather[3]` / `OitClouds[3]`、`Outline`、`SeeThrough`、`AlwaysOnTop`）在帧槽 PMR 线性内存中生成紧凑有序切片 `OrderedWorldItem`（可引用 `DynamicDraw` 或第 ② 层 `WorldInstanceBatch` 索引），从而在 `canReorder == false` 的经典透明组内严格保持“刚体实例桶 → 即时回退绘制 → 阴影实例 → 刚体实例桶”的原始提交顺序。

### 1.2 C++ `VanillaRenderer` 与自定义管线 Forward Compat Overlay

1. **`rn_world_state` 与世界帧输入契约**：
   - 保留 352 B `PerView` GPU 视图常量布局（最终 `ProjMat`、`ViewRotation`、`InvViewRotation`、相机整块坐标与块内小数偏移、雾、天空、天气与世界边界）。
   - `rn_world_frame_desc` 除 `PerView` 数据、主颜色/主深度目标、可选命名的世界附件表（7 个 OIT 逻辑目标、`alwaysOnTopDepth`、`entityOutlineTarget`）及清屏参数外，显式携带当前 `ShaderManager` 编译就绪的 **5 个全屏辅助管线句柄**：
     1. `blit_depth`（`RenderPipelines.BLIT_DEPTH` / `BLIT_DEPTH_DURING_DEPTH_BOUNDS`）
     2. `blit_depth_bounds`（`RenderPipelines.BLIT_DEPTH_BOUNDS`）
     3. `oit_depth_bounds_cull`（`RenderPipelines.OIT_DEPTH_BOUNDS_CULL`）
     4. `oit_composite`（`RenderPipelines.OIT_COMPOSITE`）
     5. `integrate_depth`（`RenderPipelines.INTEGRATE_DEPTH`）
   - 当客户端资源包覆盖 `core/blit_depth`、`core/oit_depth_bounds_cull`、`core/oit_composite` 或 `core/integrate_depth` 时，这 5 个句柄自动指向经 Track A 转译后的覆盖管线，C++ `VanillaRenderer` 无需硬编码内置着色器即可保持 100% 资源包兼容。
2. **Java 采集按当前激活管线精准分流**：
   - 当激活渲染器为 `raynium:vanilla` 时：若 `use_oit == true`，按 MC 26.3 顺序执行 `OitPipelineSet` 三阶段采集（`DEPTH_BOUNDS`、`TRANSMITTANCE`、`ACCUMULATE`）并填充对应阶段队列，绝不调用经典透明入口；若 `use_oit == false`，仅采集经典透明队列。
   - 当激活渲染器为非原版自定义管线（如内置隔离测试管线 `raynium:test_urp` 及二期 `UniversalRenderer`）时：**Java 侧直接跳过原版三阶段 `executeOit` 与 OIT 瞬态目标准备**，透明特征按单遍前向队列采集，从源头根绝三阶段重复录制与无用 CPU 开销。
   - 修复 [LevelWorldFeatureScopeMixin.java](../../../src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java) 的目标捕获时机：在 `WorldFrameGraph` 建图阶段按每个合并后的 `raynium_world` 节点固定捕获其当刻产出的 `ResourceHandle<RenderTarget>`，执行期从该固定句柄取视图，消除后置或中间外部 `FramePass` 替换 `targets.main` 造成的错位读取。
   - OIT 7 张逻辑目标与 `alwaysOnTopDepth` 继续沿用 `WorldFrameGraph.bindLocalAttachments` + `RN_TEXTURE_FRAME_LOCAL`：无存活外部 `FramePass` 读写时 Java 侧物理分配次数为零，由 C++ `VanillaOitFeature` / `VanillaOverlayGizmoFeature` 在 RDG 内创建瞬态纹理；有外部读写时导入共享 `NativeTexture` 并保留原版寿命。若世界节点内部遭遇非预期的 `encoder.submit()`，直接抛出明确 `IllegalStateException` 拒绝切裂单次世界建图（外部 Pass 在节点外提交不受影响）。
3. **C++ `VanillaRenderer` 完整 RDG 拓扑**：
   - `VanillaClearAndSkyPass`：按节点清屏标志将 `MainColor` 清为 `(fogColor.rgb, 0)`、`MainDepth` 清为 `0.0`，当 `renderSky` 为真时回放 `Sky` 队列。
   - `VanillaOpaquePass`：提交驻留地形 `Solid + Cutout`（或 `Wireframe`）、常驻不透明刚体/粒子实例及 `Opaque` 动态队列（优先匹配覆盖管线的 `vanilla_compat`，否则使用 `vanilla_forward`）。
   - 透明分支（二选一）：
     - `use_oit == false` → `VanillaClassicTranslucentPass`：严守 `TranslucentBeforeTerrain` → 驻留地形 `Translucent` → `TranslucentAfterTerrain` → `Clouds` → `Weather` → `WorldBorder` 顺序。
     - `use_oit == true` → `VanillaOitFeature`：在 C++ RDG 内严格按 MC 26.3 `LevelRenderer.executeOit` 排列读写依赖——可选首次水体遮罩（`blit_depth` + 水遮罩几何写 `TerrainWaterPatchDepth`）→ `DEPTH_BOUNDS`（地形 + 透明特征 + 边界 + 天气写原始 `DepthBounds`）→ 深度范围裁剪（`blit_depth_bounds` 写 `DepthBoundsCulled` + `oit_depth_bounds_cull` 更新 `DepthBoundsCulled` 与 `MainDepth`）→ 可选云深度与云 bounds（`blit_depth` 写 `CloudDepth` + 云几何写 `DepthBoundsCulled`）→ 可选二次水体遮罩 → `TRANSMITTANCE`（采样 `DepthBoundsCulled` 写两张透射率纹理）→ `ACCUMULATE`（采样 `DepthBoundsCulled` 与两张透射率写 `Accumulation`）→ `oit_composite`（采样**原始 `DepthBounds`**、两张透射率与 `Accumulation`，混合写入 `MainColor` 并声明写入 `MainDepth`）。
   - `VanillaEntityOutlineMaskFeature`：当轮廓条件成立且导入了 `entityOutlineTarget` 时清空并回放 `Outline` 队列，交接后续 MC `PostChain`（`minecraft:entity_outline`）。
   - `VanillaOverlayGizmoFeature`：回放仅挂 `MainColor` 的 `SeeThrough`；存在置顶 Gizmo 时清零所用深度（`consistent_depth_gizmos` 为真时使用 `alwaysOnTopDepth` 并随后执行 `integrate_depth` 写回 `MainDepth`，为假时直接使用 `MainDepth`）并回放 `AlwaysOnTop`。
4. **自定义管线基座与 `TestUrpRenderer`（含 Forward Compat Overlay Pass）**：
   - C++ `WorldRendererRegistry` 首期内置两条 `ScriptableRenderer`：
     - `raynium:vanilla`：`VanillaRenderer`。
     - `raynium:test_urp`：供 M3/M4 隔离与跨 Mod 兼容验收的内置自定义渲染器。其主 Pass 仅选择原版家族或原生 HLSL 显式声明的 `raynium:urp_forward`（即使原版 GLSL 被资源包覆盖仍选内置 `urp_forward`，缺少该模式的原版对象跳过）；主 Pass 结束后紧接 **`ForwardCompatOverlayPass`**（复用 `MainDepth` 与当前主颜色目标），将第 ③ 层中 `Origin == CUSTOM` 的第三方 Mod 动态几何按其原绑定与 `vanilla_compat` 模式补画上去。

### 1.3 彻底清退 v1 遗产与超前 Java 扩展 API（升级至 ABI 31）

1. **精简超前扩展注册面**：
   - 删除 Java 包 `dev.raynium.bridge` 中的 `WorldPass`、`WorldDrawPass`、`WorldImagePass`、`FilteringSettings`、`MaterialTag` 及 `dev.raynium.client.pipeline` 中的 `WorldPipelines`、`RenderPassEvent`。
   - 删除 `bridge.h` 中的 `rn_intern_tag`、`rn_register_world_renderer`、`rn_world_renderer_desc`、`rn_world_pass_ref`、`rn_world_draw_pass_desc`、`rn_world_image_pass_desc`、`rn_world_image_input`；保留 `rn_set_active_world_renderer` 供 `RayniumConfig.renderPipeline` 与 `-Draynium.render.pipeline` 切换内置 C++ 渲染器。`MaterialTagTable` 与 `FilteringSettings` 收归 C++ `pipeline/` 内部供内置 `ScriptableRenderer` 使用。
2. **清退全部 v1 着色器与管线兼容代码**：
   - 将 C++ `test_raynium_terrain` 与 Java `NativeShaderPackTest`、`NativeCaptureTest`、`NativeCommandTapeTest`、`NativeSwapchainTest`、`NativeTextureTest`、`NativeWireframeTest`、`VulkanSurfaceFaultTest`、`BenchmarkSessionFinishTest` 全部迁至 v2 `assets/raynium/raynium/shaders/default.rnsp` 与 v2 `rn_renderer_desc` / `rn_pipeline_desc`。
   - 删除 `native/include/raynium/legacy_shader_programs.h`、`native/src/legacy_shader_programs.cpp`，移除 `MeshPassResources::CreateLegacy*`、`OutputPassResources::CreateLegacy`、`ImmediatePipeline::ResolveLegacy`、v1 `ReadShaderPack` / `ShaderProgram` 以及 `rn_create_renderer` / `rn_register_pipeline` 的旧版 v1 结构体兼容分支（合并单一 v2 描述符，ABI 递增至 **31**）。
   - 删除 `src/test/resources/assets/raynium/shaderpacks/{default.rnsp,default.json,terrain-programs.json}`、3 份纯 v1 根着色器 `native/shaders/{output.hlsl,terrain_cutout.hlsl,terrain_translucent.hlsl}`、`tools/convert_vanilla_shaders.py`、`tools/compile_shader_override.py`、`tools/index_vanilla_shaders.py`、`tools/tests/test_vanilla_shaders.py`、`compile_shader_pack.py` 中的 `--legacy` / `--install-tools` 分支，以及零调用的 `NativeRenderer.registerPipeline` 旧方法。

---

## 2. 支柱二（`C2`）：`native/` 对齐 `RadRay` 的镜像子目录模块化

消除扁平目录，按职责与依赖方向划分为 6 个镜像子域（避免使用与上游 `radray/runtime` 重名的 `runtime` 目录）：

```text
native/
  include/
    raynium/
      bridge.h                            # 唯一对外公开 C ABI 契约头
      abi/
        device_info.h
        exception.h
        resource_handles.h
        runtime_handle.h                  # 纯数据薄句柄协议头（在 conventions.md 显式登记免 .cpp）
      shader/
        lazy_shader_compiler.h
        render_program.h
        shader_pack_compiler.h
        srp_shader_library.h
        srp_shader_pack.h
      session/
        batch_envelope.h
        buffer_pool.h
        frame_plan.h                      # 纯模板/平凡数组工具头（已登记免 .cpp）
        frame_readbacks.h
        frame_upload.h
        modular_frame_pipeline.h
        render_channel.h
        render_resources.h
        renderer.h
        renderer_frontend.h
        resource_uploads.h
        surface_submission.h
        timestamp_queries.h
      tape/
        command_tape.h
        immediate_draw.h
        immediate_pass.h
        immediate_pipeline.h
        output_pass.h
        raster_records.h                  # 纯 wire 协议数据头（已登记免 .cpp）
      scene/
        mesh_pass.h
        static_geometry_registry.h
        terrain_draw.h
        terrain_feature.h
        terrain_residency.h
        world_features.h
      pipeline/
        data_driven_blit_pass.h
        frame_blackboard.h
        scriptable_renderer.h
        test_urp_renderer.h
        vanilla_oit_feature.h
        vanilla_renderer.h
        world_draw_list.h
  src/
    bridge.cpp
    abi/       (*.cpp 与 include/raynium/abi/*.h 1:1 配对)
    shader/    (*.cpp 与 include/raynium/shader/*.h 1:1 配对)
    session/   (*.cpp 与 include/raynium/session/*.h 1:1 配对)
    tape/      (*.cpp 与 include/raynium/tape/*.h 1:1 配对)
    scene/     (*.cpp 与 include/raynium/scene/*.h 1:1 配对)
    pipeline/  (*.cpp 与 include/raynium/pipeline/*.h 1:1 配对)
```

- **引用与分层规则**：
  - 内部统一使用尖括号 `#include <raynium/<子域>/xxx.h>`，公开 C ABI 使用 `#include <raynium/bridge.h>`。
  - 依赖方向保持有向无环：`shader` 为纯资产与管线布局层（不依赖 `tape`/`scene`/`pipeline`）；`tape` 与 `scene` 构建于 `shader` 和底层缓冲/纹理句柄之上；`pipeline` 组合 `shader`、`scene` 与 `tape` 的绘制原语构建世界 RDG；`session` 驱动 `ModularFramePipeline` 调度帧循环；`abi` 位于最外层封装 C 导出。
  - 除显式登记在 `doc/guide/conventions.md` 的纯数据/模板头（`runtime_handle.h`、`frame_plan.h`、`raster_records.h`）外，所有头文件与同名 `.cpp` 严格 1:1 配对，禁止跨 `.cpp` 定义其他头文件声明的方法，所有非模板、非 `constexpr`、非 `= default` 方法体一律外提至同名 `.cpp`。

---

## 3. 支柱三（`C3`）：`<core/platform.hlsli>` 全链路迁移与随包 `shaderlib`

### 3.1 随包分发 `shaderlib` 与运行期尖括号解析

1. **构建与打包**：
   - 在 [gradle/native.gradle](../../../gradle/native.gradle) 的 `processClientResources` 中，除 `native/shaders/common/per_view.hlsli` 外，将锁定的 `${radraySource}/shaderlib/**`（含 `core/platform.hlsli`、`core/math.hlsli`、`core/color.hlsli`、`core/frame.hlsli`、`bsdf/*.hlsli`、`lighting/*.hlsli`）打入客户端 JAR 固定内置目录（如 `assets/radray/raynium/shaders/`）。
   - `tools/native.py` 的 `verify` / `package` 成品校验同步检查内置 `radray` `shaderlib` 必需头存在且非空。
2. **Track B（`ShaderPackResources`）与 Track A（`GlslTranslator` / `ShaderProgramCache`）接入**：
   - `ShaderPackResources` 解析无命名空间的尖括号 `#include <path>` 时，优先查找当前命名空间的着色器根，未命中时回退至随包内置 `radray` `shaderlib` 根（显式写 `#include <radray:core/platform.hlsli>` 与标准 `#include <core/platform.hlsli>` 等价）；命中的 `shaderlib` 头内容一并纳入 `sources` 参与 v3 SHA-256 缓存键计算。
   - `ShaderProgramCache` 调用 `compileShaderPack` 编译 `GlslTranslator` 生成的 HLSL 时，将内置 `core/platform.hlsli` 作为虚拟头文件提供给编译器，并将其摘要纳入 Track A 缓存策略。

### 3.2 全仓清零裸 `[[vk::...]]` 与补齐 `VK_LOCATION`

对齐上游 `RadRay` `docs/guide/shader-authoring.md` 硬约束：

1. **清零裸 `[[vk::...]]` 属性**：
   - 在 `native/shaders/**`、`GlslTranslator.java` 生成模板及 `src/test/**` 全部测试 HLSL 中引入 `#include <core/platform.hlsli>`：
     - 普通资源声明统一写 `VK_BINDING(binding, set) <Type> <Name> : register(...);`；
     - 根常量块统一写 `VK_PUSH_CONSTANT ConstantBuffer<...> <Name> : register(...);`（移除手工包裹的 `#ifdef __spirv__`，严禁与 `VK_BINDING` 混写）；
     - 纹素缓冲与可写存储纹理格式声明统一写 `VK_IMAGE_FORMAT("...")`（移除手工包裹的 `#ifdef __spirv__`）。
   - 全仓验收执行 `git grep "vk::" native/ src/ tools/`，确保本仓源码与测试实现零裸 `vk::` 属性残留。
2. **显式 `VK_LOCATION(index)`**：
   - 为 `native/shaders/**` 所有顶点着色器输入结构体、跨阶段插值结构体及 `GlslTranslator` 生成的顶点输入/输出结构体成员补齐显式 `VK_LOCATION(index)`，使 SPIR-V `location` 严格绑定声明序号，不再因条件编译裁剪中间字段而发生顺移；重编 `default.rnsp` 并更新 `srp-programs.json`。
3. **着色器公共头去重与边界修复**：
   - 移除 `terrain_common.hlsli` 与 `oit_common.hlsli` 中的 `#ifdef RESIDENT_SRP` 旧 v1 分支，合并其与 `common/mc_fog_oit.hlsli`、`common/oit_wavelet.hlsli` 中重复的雾效、光照图 UV 及小波透射率采样函数。
   - 修复 `native/shaders/ui/lightmap.hlsl` 在 `peak == 0`（全黑叠加最大黑暗效果）时的 `0.0 / 0.0` `NaN` 风险。
   - 修复 `GlslTranslator.java` 两项边界缺陷：① `members()` 按 `packoffset` 实际组件偏移与 `std140`/`std430` 矩阵步长解包（支持 Push Constants 中的紧凑 `mat2`）；② `shaderc_compiler_initialize()` 与 `shaderc_compile_options_initialize()` 移入 `try` 块内，闭合极端异常下的原生句柄释放路径。

---

## 4. 支柱四（`C4`）：并发/PMR 修复、热路径瘦身与编码规范清零

1. **并发与 `FrameSlot` 内存契约修复**：
   - **`ImmediatePipeline` 工作线程安全退役**：移除 `RendererFrontend` 在前端线程直接 `delete` 或 `_retired.pop_front()` 析构 `ImmediatePipeline` 的路径，改为通过 `PendingResourceOps` 移交 `Raynium Render` 工作线程，在安全帧槽退役（确保 `GpuPipelineLayout` 与 PSO 的最后一次释放始终发生在渲染工作线程）。
   - **`DrawBaseBuffers` 作用域修正**：将 `ImmediateDraw::Import` 中的 `DrawBaseBuffers` 移入单次 `SetupGraph` 栈上 `FrameTextureImports` 作用域（建图返回即释放），不再通过 `graph.GetBlackboard().Emplace` 将持有 `GetScratchMemoryResource()` 的容器挂到跨帧存活的 `FrameSlot::_objects` 上。
   - **消除 `FrameSlot` 128 KiB 线性缓冲扩容浪费**：`TapeCompiler` 的编译期临时向量（`_timestamps`、上传与间接参数收集中间表）统一改用 `slot.GetScratchMemoryResource()` 累积，编译收尾时单次 `FreezeFrameArray` 拷入 `slot.GetMemoryResource()`；地形覆盖的 `LogicalInstance`（`32 B × 活跃可见实例`）按本帧实际可见槽区间或 RDG 动态上传页承载，避免按整张稀疏实例池容量冲破 128 KiB 线性缓冲。
2. **稳态 CPU 热路径瘦身**：
   - **`ImmediatePipeline` 本地 PSO 缓存**：鉴于 v2 `ImmediatePipeline` 的材质版本与光栅固定状态在创建后不可变，在 `ImmediatePipeline` 内用小型内联表按 `(depthFormat, colorFormats)` 缓存已解析的 `radray::gpu::GraphicsPipelineState*`，使稳态帧 `Prepare` 热路径 $O(1)$ 命中，跳过每 draw 对 `SrpShaderLibrary` 两张 `std::map` 的查找与 `GraphicsPsoKey` 比较。
   - **按需传递地形 `drawIds`**：仅当当前客户端资源管理器存在生效的 `core/terrain` 覆盖且读取 `gl_VertexIndex`/`gl_InstanceIndex` 时，`TerrainResidency` 才向 `NativeFrameBuffer` 拷贝 `8 B/层` 的 `drawIds` 并置位 `RN_FRAME_TERRAIN_VISIBLE_IDS`（CPU 侧 `TerrainVertexAddresses` 轻量 TLSF 影子地址继续保持，以支持游戏内 `F3+T` 热切换覆盖包而无需重编全图区块）。
3. **编码规范与编译器告警清零**：
   - **Java**：清零 `src/` 下全部通配符导入（`import ...*;` 与 `import static ...*;`），清零无同名冲突的方法体内联全限定类名，清理 `CommandTape.java` 与 `RayniumRenderPassBackend.java` 等文件中的断行孤立分号。
   - **C++**：将 `native/tools/shader_pack.cpp` 中的 `std::string` 改为 `radray::string`；将含成员函数的内部 `struct` 规范化为 `class` 或自由辅助函数；补齐自包含头文件（如 `<optional>`）；修复 `command_tape.cpp`、`modular_frame_pipeline.cpp` 的 `C4456`/`C4457` 变量遮蔽告警，并将 `shader_pack_compiler.cpp` 的 `std::filesystem::u8path` 替换为 C++20 `char8_t` 路径构造以消除 `C4996`。
   - **统一格式化**：全仓运行根 `.clang-format`，确保 `clang-format --dry-run --Werror` 零违例通过。

---

## 5. 自洽里程碑路线（`S1`～`S5`）与可判定验收标准

下表按依赖顺序推进，双后端均指 Windows D3D12 与 Vulkan：

| 里程碑 | 实施内容 | 独立可判定验收标准 |
| --- | --- | --- |
| **`S1` 上游同步、清退 v1 与 `native` 模块化** | 基于已更新的 `native/radray.lock.json` 校验/重编 Debug `/MTd` 与 Release 依赖；升级至 ABI 31，迁移全部残留 v1 C++/Java 单测至 v2，彻底删除 `legacy_shader_programs`、v1 包/着色器/转换脚本与 Java `WorldPipelines` 注册口；将 `native/` 重组为 `{abi,session,shader,tape,scene,pipeline}` 六子域镜像目录，清零 C++ 非 `constexpr` 头内联与 `/W4` 告警。 | `nativeStageDebug`、`nativeStageRelease`、`packageNativeMod`、`verifyNativePackage` 与 C++ `test_raynium_terrain` 编译及执行零告警通过；正式与测试类路径中不再存在任何 v1 `.rnsp` 或旧转换脚本引用。 |
| **`S2` 随包 `shaderlib` 与 `<core/platform.hlsli>` 迁移** | `gradle/native.gradle` 与 `tools/native.py` 随包打入并校验 `external/RadRay/shaderlib/**`；`ShaderPackResources` 与 `ShaderProgramCache`/`GlslTranslator` 接入系统尖括号 `shaderlib` 解析与缓存键；全仓 HLSL、`GlslTranslator` 及测试 HLSL 迁至 `VK_BINDING`/`VK_PUSH_CONSTANT`/`VK_IMAGE_FORMAT`/`VK_LOCATION`，去重地形/OIT 头并修复 `std430` 矩阵与 `lightmap` 边界，重编 `default.rnsp`。 | `git grep "vk::" native/ src/ tools/` 零裸属性命中；`compile_shader_pack.py` 与 `verifyShaderPack` 通过；隔离进程中资源包松散 HLSL 直接 `#include <core/platform.hlsli>` 与 `#include <core/math.hlsli>` 双后端冷编译及缓存命中读回通过；`std430` `mat2` Push Constant 转译用例双后端读回通过。 |
| **`S3` 三层世界分流、C++ `VanillaRenderer` 与规范收口** | 砍掉 `CommandTape` Opcode 19～30 与伴生 Opcode 24/25，落地单一 `ExecuteWorld` 锚点、第 ② 层结构化常驻世界输入、第 ③ 层无附件 `WorldDrawList`、C++ `VanillaRenderer`（含 5 个全屏辅助管线透传与完整三阶段 OIT RDG）及带 `ForwardCompatOverlayPass` 的内置 `TestUrpRenderer`；合入管线工作线程退役、`DrawBaseBuffers` 作用域、PSO 本地缓存、按需 `drawIds` 与全仓 Java/C++ 规范及 `clang-format` 清零。 | `clang-format --dry-run --Werror` 全仓 0 违例，`src/` 下 `import .*\*;` 0 命中；双后端 `nativeTestDebug`、`nativeTestRelease`、`vulkanSurfaceTestDebug`、`vulkanSurfaceTestRelease` 全部通过（开启驱动校验零错误）。 |
| **`S4` 真实游戏世界流、OIT 与跨 Mod 探针验收** | 编写并运行基于真实 `LevelRenderer.render` 的双后端游戏内自动化探针，覆盖默认冷启动、经典透明交错序、三阶段 OIT（含云与船内水体遮罩）、`RN_TEXTURE_FRAME_LOCAL` 零持久分配、外部 Mod 前/中/后 `FramePass` 共享与主目标句柄替换、资源包覆盖地形与全屏辅助 blit、以及切换 `raynium:test_urp` 时的原版 `urp_forward` 隔离与 `CUSTOM` Mod 动态几何 Overlay 补画。 | 默认资源启动 `shaderc`/`SPIRV-Cross`/`DXC` 调用次数为 0 且 `dxcompiler.dll` 未加载；无外部消费者时 OIT 7 目标 Java 物理分配次数为 0；切换 `raynium:test_urp` 时跳过 `executeOit`，常驻几何按 `urp_forward` 绘制且 `CUSTOM` 动态几何在主深度遮挡下正确叠加。 |
| **`S5` 86 场双后端视觉回归、实机基准与文档同步** | 对 `tools/validation/vanilla-*.json` 全部 11 份配置（86 个场景）采集 `reference`、`d3d12`、`vulkan` 并逐图核对差分；在原存档原地使用预设环境命令运行实机跑图基准并核查 `frame-slot-memory.csv`；按最终落地源码全量同步 `doc/architecture/*` 与 `doc/guide/*`，归档验证与采样记录。 | 86 个场景及全部声明导出图像在 D3D12 与 Vulkan 下均满足 `maximumChannelError <= 2`（`pixelsAbove2 == 0`）且无校验/解码错误；实机跑图预热后采样帧 `linearOverflowCallsPerBatch == 0`；`python tools/check_docs.py` 与 `git diff --check` 零错误通过。 |
