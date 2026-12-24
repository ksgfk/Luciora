# Luciora 零妥协渲染管线重构计划：接入 RadRay TiledPass、反射单一真源与原生 RDG 世界架构

- **制定日期**：2026-12-13
- **代码基线**：Luciora `eafa965`（`develop`，`LC_ABI_VERSION = 46u`）
- **目标上游版本**：RadRay `5ecb1730b1a657a9dc550e7525de65b297a1974a` + RadRay DXC `1.10.2611.radray.4`（Compiler ABI 6，Metadata Schema 12，`kShaderToolchainIdentity = 0x10a021b`）
- **当前状态**：架构决策已全部对齐定稿，待按切片自底向上执行（本文所有验证门禁在实施前均记为未执行）

---

## 1. 全局症结诊断：为什么现有管线抽象必须推倒重塑

对 `eafa965` 全链路（Java RenderPearl 后端 → FFM `bridge.h` → `CommandTape` → `ScriptableRenderer` → RadRay RDG）与上游 RadRay `5ecb1730` 的交叉审计表明，上一轮通用渲染管线尝试之所以处处受制，是因为在五个关键边界上采用了局部绕路（Workaround）而非正交契约：

1. **前端过早抹杀 Subpass 拓扑，与底层 `TiledPass` 断联**
   - Minecraft 26.4 的 RenderPearl 已原生提供 `RenderPassLayout`、`Subpass`、`compilePipeline(pipeline, subpass, ...)`、`nextSubpass()` 以及 5 阶段 `RenderPassLayouts.OIT`（`Bounds → Cull → Transmittance → Accumulate → Composite`）。
   - 但 `SpirvPipelineTransformer.java` 无条件调用 `InputAttachments.lower(fs)` 将 `subpassInput` 改写为普通 `sampler2D + OpImageFetch`，`CommandTape.nextRasterSubpass` 直接将多 Subpass 强拆为独立的 `BeginPass / EndPass`，`lc_pipeline_desc` 更是完全丢弃了 `RenderPassLayout` 与 `subpassIndex`。这导致底层即便拥有 RadRay `TiledPass`，也拿不到重建 Vulkan `VkRenderPass2` 与 `VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT` 所需的拓扑和未降级着色器。
2. **伪 RDG 中间层 `WorldRenderPlan` 架空了原生 `radray::RDGBuilder`**
   - `TapeCompiler::Compile` 在 `FrameScheduler` 创建 `radray::RDGBuilder` **之前**就调用了 `ScriptableRenderer::Prepare`，产出一个只能装 `std::span<RasterPassPlan*>` 外加一个 `UrpSceneColor*` 特例指针的 `WorldRenderPlan`。
   - 世界渲染器在规划阶段拿不到 `RDGBuilder`，无法直接声明 `AddTiledPass`、`AddComputePass`、`AddCopyPass`，也无法按需创建 `ResourceHint::Memoryless` 瞬态纹理；连 OIT 和水遮罩这类纯世界内部缓冲，都被迫由 Java 端用 `LC_TEXTURE_FRAME_LOCAL` 伪纹理句柄分配后跨 ABI 塞进 `lc_world_frame_desc.attachments[9]`（其中还残留着 26.3 时代的死字段 `blit_depth` 与 `blit_depth_during_depth_bounds`）。
3. **胶带层充斥窥孔篡改与双倍绘制重放**
   - 第一人称手部（`GameRenderer.renderItemInHand`）不在世界帧内，而是在 `wire::Pass.Depth` 的 bit 1 藏暗位（`Depth & 2`），再由 `CommandTape` 事后调用 `RasterPassPlan::RetargetViewModel` 偷换渲染目标；
   - HDR 显示模式下的 UI 分离没有在前端显式分层，而是靠 `CommandTape` 持有 `UrpSceneColor* pending`，通过 `RasterPassPlan::ReplayOverlay` 猜测混合因子（区分暗角衰减、反色准星与普通 HUD），**把每一帧的所有 GUI 绘制指令深拷贝克隆并重放执行整整两遍**。
4. **着色器工具链身份与反射格式在 C++ / Java / Python 三端重复硬编码**
   - C++ `RadRay::shader`、Java `NativeShaderPack.java`（`TOOLCHAIN_IDENTITY = 0x10a0219L` + `SrpShaderInterface.java` 手写 `0x4c535252` 游标解析器）与 Python `tools/shader_pack.py`（`TOOLCHAIN = 0x10a0219` + `family_interfaces` 游标解析器）各自维护了一份二进制反序列化实现。
   - RadRay `5ecb1730` 升级至 DXC `1.10.2611.radray.4`（`0x10a021b`）并在存在 `InputAttachmentIndex` 时输出 **ShaderFamilyLayout Binary Version 2**，导致 Java 与 Python 两套手写 v1 解析器同时失效。
5. **全局绑定冲突、材质状态悬空与双管线兼容包袱纠缠**
   - 常驻地形 `native/shaders/terrain/frame.hlsli` 的 224B `Frame` CBuffer 占用了 `(b0, space0)`，与实体/粒子使用的 `common/per_view.hlsli` `PerView` `(b0, space0)` 正面冲突；
   - `.shader.json` 中的 `"state"` 字段被解析校验后丢弃，`ImmediatePipeline::Accepts` 死锁 `State.Colors.size() == 1`（封死了 0 颜色附件 Depth/Shadow Pass 与多附件 MRT G-Buffer Pass）；
   - 为了在 `luciora:urp` 中勉强兼容外部 GLSL，引入了 `kLinearWorld = 1 << 31` 位掩码污染、`GlslTranslator` 的 `linear / linearResident` 变体（让所有运行时 GLSL 编译开销翻倍）以及 C++ 硬编码的 `{"Sampler0", "Texture0", ...}` 贴图名白名单猜测；
   - `immediate_pass.cpp` 在通用光栅循环里硬编码匹配 `"VanillaOpaquePass"` 与 `"VanillaOit*"` 手插 `WriteTimestamp`，既破坏管线解耦，又与 Vulkan 多 Subpass RenderPass 冲突。

---

## 2. 对齐决策总表（D1–D9）

以下九项核心架构决策已全部锁定，实施过程中严禁退回任何妥协式分支：

| 编号 | 决策域 | 锁定方案 | 明确废除的旧机制 / 妥协 |
| --- | --- | --- | --- |
| **D1** | **工程范围边界** | **基座一次彻底打穿 + 预留自然扩展契约，不写未实现的特性空壳**：本轮完整落地 RadRay `5ecb1730` `TiledPass`、C++ 反射真源、RenderPearl 原生 Subpass 透传、`WorldRenderer` 直连 `radray::RDGBuilder`、统一 `space0 PerView` + 数据驱动材质状态、干净的 `ViewModel`/HDR UI 边界以及零 GLSL 包袱的 `UrpWorldRenderer`；不为尚未实施的 G-Buffer / 阴影 / TAA 预写空壳类。 | 拒绝“先用脏胶水把 `AddTiledPass` 塞进 `WorldRenderPlan`”，也拒绝“脱离当前真实需求堆砌庞大空架子”。 |
| **D2** | **工具链与 `.lcsp` 反射单一真源** | **C++ 独占工具链校验与 `ShaderFamilyLayout` 反序列化**：`lc_abi_info` 动态导出 `radray::shader::kShaderToolchainIdentity`；Java `dev.luciora.bridge` 通过 C ABI 直接查询 `.lcsp` 包内 Shader ID 集合与变体活跃接口；Python 构建/校验脚本通过 `luciora_shader_pack --inspect-json`（内部直接调用 RadRay `WriteShaderFamilyLayoutJson`）读取权威反射 JSON。 | 删除 `NativeShaderPack.TOOLCHAIN_IDENTITY`、删除整份 `SrpShaderInterface.java` 二进制游标解析逻辑、删除 `tools/shader_pack.py` 的 `TOOLCHAIN` 常量与 `family_interfaces` 二进制解析器。 |
| **D3** | **RenderPearl `RenderPassLayout` 与 `TiledPass` 映射** | **统一契约、按拓扑智能分流 + 双变体 `PixelLocalVariant`**：C ABI 引入一等 `lc_pass_layout` 并随 `lc_pipeline_desc` 传递 `(pass_layout, subpass_index)`。含多 Subpass 或 `InputAttachment` 的布局映射为 `radray::gpu::TiledPassLayout` 并录制 `RDGBuilder::AddTiledPass`（`compilePipeline` 期用兼容布局零卡顿预热 PSO，录制期按当帧 Clear 掩码复用执行布局）；单 Subpass 无 Input 布局走轻量 `RDGBuilder::AddRasterPass` 以保留 RDG 连续单目标 UI Pass 自动合并。内置 HLSL（`RR_PIXEL_LOCAL`）与翻译 GLSL（原始 `SubpassData` + `InputAttachments.lower`）统一产出双变体挂载 `GraphicsPsoKey::PixelLocalVariant`。 | 废除前端无条件 `InputAttachments.lower` 单轨降级与 `CommandTape.nextRasterSubpass` 强拆多 Subpass 的做法。 |
| **D4** | **世界内部附件与 OIT 辅助 Shader 归属** | **100% 收归 Native `WorldRenderer` 内部实现**：世界外部跨边界目标仅保留 `color`、`depth` 与可选 `entity_outline`。所有内部中间纹理（OIT 5 张缓冲、`water_mask`、`gizmo_depth`）一律在 `WorldRenderer::RecordWorld` 内通过 `RDGBuilder::CreateTexture` 自建（纯 Tile 内流转的 OIT 缓冲挂 `TextureUse::RenderTarget \| TextureUse::PixelLocal` 与 `ResourceHint::Memoryless`）。OIT 与深度胶水算子（`blit_depth_bounds`、`oit_depth_bounds_cull`、`oit_composite`、`integrate_depth`）全部收归内置 HLSL `KernelPass`，不再支持资源包 GLSL 替换这些内部数学胶水 Pass，同步清理/改写相关旧测试。 | 删除 `lc_world_helpers`、`lc_world_helper_pass`、`LC_TEXTURE_FRAME_LOCAL`、`WorldFrameTarget.java` 及外部 OIT 中间纹理槽位。 |
| **D5** | **双管线定位与 GLSL 兼容边界** | 管线 ID 保持 `"luciora:vanilla"` 与 `"luciora:urp"`。**`luciora:vanilla`** 专职 100% 原版像素对齐与全阶段第三方 Mod/资源包 GLSL 兼容（含自定义绘制进入原生 5 阶段 `AddTiledPass` OIT）；**`luciora:urp` 不做任何 GLSL 兼容**，仅执行具备原生 SRP HLSL Pass（`luciora:urp_*`）的绘制，无对应 URP Pass 的外部自定义 GLSL 绘制直接跳过。 | 删除 `kLinearWorld = 1 << 31` 位掩码、删除 `GlslTranslator` 的 `linear` / `linearResident` 变体与 `decodeDisplayOutput()`（运行时 GLSL 编译量减半）、删除 `ImmediatePipeline::LinearWorldProgram()`。 |
| **D6** | **`ViewModel` 手部与 HDR UI 分层边界** | Java 将 `GameRenderer.renderItemInHand` 显式收编进 `ExecuteWorld` 的 `ViewModel` 阶段（在世界 `SceneColor` 色调映射前绘制）；HDR 显示激活时，Java 在 `Gui` 渲染阶段显式单次导向独立透明 `UiTarget`（每条 UI 绘制只录制执行 1 次；准星直接采样世界 SDR 参考纹理反色，暗角作为世界亮度衰减），最后由会话级 `OutputPass` 一次性合成 `SceneColor + UiTarget`。 | 删除 `wire::Pass.Depth & 2` 暗位、`RasterPassPlan::RetargetViewModel`、`RasterPassPlan::ReplayOverlay`、`OverlayBlend`、`ImmediateDraw::Clone` 以及 `CommandTape` 上的 `UrpSceneColor* pending`。 |
| **D7** | **全局 `space0 PerView` 与数据驱动材质状态** | 清退地形 224B `Frame` `(b0, space0)` 冲突，全场景统一共享 `space0 PerView`（`common/per_view.hlsli`）+ 语义采样器自动注入，地形 `AtlasSize` 迁入 `space2`；顺应 RadRay 原生按变体紧凑反射与 `TransientParameterSetPool` 去重，不强钉固定超集 Group 0。全面兑现 `.shader.json` 的 `"state"`（按 `lightMode` + 目标附件签名动态派生 `0 / 1 / N` 附件 PSO）与显式 `"srgbTextures"` 声明；建立统一的反射驱动 `KernelPass`（通吃全屏光栅、Tiled Stage 与 Compute）。 | 删除 `native/shaders/terrain/frame.hlsli` 的 `space0` 占用、删除 `ImmediatePipeline::Accepts` 单颜色附件死锁、清空 C++ 硬编码 `{"Sampler0", ...}` 贴图名白名单。 |
| **D8** | **`luciora:urp` 全几何域 `PerView` 与视口缩放** | `luciora:urp` 内置地形、实体、方块实体、粒子、天空、第一人称手部一步到位全部从 `space0 PerView` 读取相机、投影与雾参数（内置 `Jittered / Unjittered` 矩阵槽位与 `RenderSize / OutputSize` 视口及 Scissor 比例映射契约），彻底脱离 MC 原版零散 `Projection / Fog` UBO；URP 半透明同步支持线性 HDR 5 阶段 `AddTiledPass` OIT 与排序前向半透明。 | 废除 URP 下内置实体/粒子仍读取 MC 原版 `Projection / Fog` UBO 及固定输出分辨率视口的过渡态。 |
| **D9** | **单实例生命周期、JSON 配置与 RDG 原生计时** | **单实例按需驻留**：`WorldRendererRegistry` 仅通过 `static Create(...)` 实例化当前激活的 `WorldRenderer`（非活跃管线零显存/PSO 占用），切换管线或重载 `.lcsp` 时旧实例随在飞 `FrameSlot` 延迟退役；菜单切换管线摘掉“需重启”限制，拉起 Minecraft 原生 `LoadingOverlay` 进度条异步重载并原子热切换。**通用配置入口**：新增 `lc_configure_world_renderer` JSON 配置通道（`yyjson` 严格校验）。**GPU 计时收敛**：开启采样时启用 RadRay 原生 `RDGGpuProfilingMode::FrameAndPasses` 自动采集所有 Pass 与 TiledSubpass 耗时，`FrameTimestamps` 仅保留前端用户 `GpuQueryPool` 写入。 | 删除 `ModularFramePipeline::Create` 无条件预建全局 `MeshPassResources`、删除 `VideoSettingsMixin` 管线切换强制重启限制、删除 `immediate_pass.cpp` 硬编码 `"VanillaOpaquePass"` / `"VanillaOit*"` 行内时间戳与 `FrameTimestamps::BeginWorldZone / EndWorldZone`。 |

---

## 3. 目标三层正交架构全景

```mermaid
flowchart TD
    subgraph JavaClient["Java 前端 (dev.luciora.client / dev.luciora.bridge)"]
        RP["RenderPearl 26.4 GpuDevice\nRenderPassLayout + Subpass"]
        WFR["WorldFrameRecording\n收集主场景队列 + ViewModel 阶段\n仅绑定外部 Color / Depth / EntityOutline"]
        GUI["Gui / PostChain 录制\nSDR 直写 MainTarget | HDR 单次直写透明 UiTarget"]
        RELOAD["Minecraft LoadingOverlay 异步重载\nShaderPack 编译 + 管线免重启热切换"]
    end

    subgraph TapeAndAssets["C ABI (bridge.h ABI 47) & 通用资产/胶带层"]
        LCSP["C++ 单一真源 LCSP v3 & Schema 12 反射\n主 ShaderFamily + 配对 PixelLocalFamily\n数据驱动 .shader.json (state + srgbTextures)"]
        GLSL["双轨 GLSL 翻译器 (仅服务 UI/PostChain 与 vanilla)\n原始 SubpassData ImportSpirv + Lowered SRV"]
        TAPE["CommandTape 拓扑分流\n单阶段无 Input -> AddRasterPass (保留 UI 自动合并)\n多 Subpass / Input -> AddTiledPass\nExecuteWorld -> CompiledWorldInput (纯数据校验分桶)"]
    end

    subgraph NativeRDG["Native 会话与单实例 WorldRenderer (直连 radray::RDGBuilder)"]
        PV["WorldViewGlobals (space0 PerView + 语义采样器)\n按活跃反射裁剪 + TransientParameterSetPool 去重"]
        KP["统一 KernelPass 绑定器\nFullscreen Raster | Tiled Stage | Compute Pass"]
        VAN["VanillaWorldRenderer (按需驻留)\n100% 原版复现 + 全阶段 Mod GLSL 兼容\n原生 5-Stage AddTiledPass OIT (PixelLocal | Memoryless)\nRDG 瞬态 WaterMask & GizmoDepth"]
        URP["UrpWorldRenderer (按需驻留, yyjson 配置)\n零 GLSL 兼容 | 全几何域 PerView + RenderScale 视口缩放\nRGBA16F SceneColor + 线性 HDR Tiled OIT + ViewModel\nUrpTonemap 输出"]
        OUT["会话级 OutputPass\nSDR 直通 | HDR (scRGB / HDR10 PQ): SceneColor + 单次 UiTarget 合成"]
        SUB["plan.Submit(queue) + FrameAndPasses GPU 剖析"]
    end

    RP --> GUI --> TAPE
    RP --> WFR --> TAPE
    RELOAD --> LCSP
    LCSP --> VAN & URP & TAPE
    GLSL --> TAPE & VAN
    TAPE -->|"SetupGraph(radray::RDGBuilder&)"| VAN & URP & OUT
    PV --> VAN & URP
    KP --> VAN & URP & OUT
    VAN & URP --> OUT --> SUB
```

---

## 4. 上游 RadRay `5ecb1730` 与 DXC `1.10.2611.radray.4` 接入设计

### 4.1 锁文件、SDK 与打包头文件对齐
1. **更新 `native/radray.lock.json`**：将 `commit` 从 `3347ad180978737d057a4f9aa62b14e8f7dcb205` 推进至 `5ecb1730b1a657a9dc550e7525de65b297a1974a`（执行时通过显式离线/受控恢复脚本同步 `external/RadRay` 与 `radray_dxc` `1.10.2611.radray.4` SDK，CMake 与构建任务绝不自动联网下载）。
2. **补齐 RadRay 着色器公共头打包与运行时释放**：
   - `tools/native.py` 的 `RADRAY_SHADER_HEADERS` 新增 `'core/pixel_local'`；
   - `NativeShaderPack.java` 运行时编译资源包 HLSL 的 `scratch` 临时 include 目录改为一次性释放全部已打包的 `RADRAY_SHADER_HEADERS`（含 `core/platform.hlsli`、`core/pixel_local.hlsli`、`core/color.hlsli`、`core/math.hlsli` 等），消除离线 `luciora_shader_pack` 与运行时 `lc_compile_shader_pack` 之间的头文件可见性差异；
   - `native/CMakeLists.txt` 中离线 `.lcsp` 测试夹具的 `DEPENDS` 同步加入 `${RADRAY_SOURCE_DIR}/shaderlib/core/pixel_local.hlsli`。
3. **动态链接伴随库核验**：Windows 端 `dxcompiler.dll`（`1.10.2611.radray.4`）仍内聚签名能力，仅依赖系统 DLL 与动态 CRT，`tools/host_platform.py` 的 `compiler_companions` 保持 Windows `('dxcompiler.dll',)`、Linux `('radray_shader_worker', 'libdxcompiler.so')` 不变。

### 4.2 RadRay RHI / RDG 破坏性变更迁移清单
| 既有调用点 | `3347ad18` 旧接口 | `5ecb1730` 新接口与精确语义 |
| --- | --- | --- |
| `ModularFramePipeline::SubmitFrame`（`modular_frame_pipeline.cpp:179`） | `slot.GetQueue().Submit(plan.Build())` | **`plan.Submit(slot.GetQueue())`**（必须迁移，否则 `BuildVulkan()` 产出的 Vulkan 原生信号量提交计划会被绕过） |
| `FrameTextureImports` / `FrontendResourceRegistry` / `ResourceUploads` / `FrameTimestamps` / `FrameReadbacks` | `gpu::TextureState` / `gpu::TextureStates` / `gpu::BufferState` / `gpu::BufferStates` | **`gpu::TextureSyncState`**（`PipelineStages + AccessMask + TextureLayout`，含 `TextureLayout::PixelLocalRead`）与 **`gpu::BufferSyncState`**；外部持久化纹理导入导出状态与 `radray::GpuTexture::GetSubmittedStates()`（`TextureStateTable`）对齐 |
| 附件与瞬态纹理用途声明 | `TextureUse::RenderTarget \| TextureUse::Resource` | 凡可被 `TiledPass` 作为 `InputAttachment` 读取的纹理（含外部 `lc_texture` 附件与 RDG 内部瞬态纹理）增加 **`TextureUse::PixelLocal`**；纯 Tile 内生灭的瞬态附件不再挂 `TextureUse::Resource`，改为 **`TextureUse::RenderTarget \| TextureUse::PixelLocal`** 并附加 **`ResourceHint::Memoryless`**（D3D12 降级时由 RadRay RDG 自动剥离 `Memoryless` 并补齐 `Resource` 用途） |
| PSO 获取（`PsoCache`） | `AcquireGraphics(const GraphicsPsoKey&)` | 普通 `AddRasterPass` 维持 `AcquireGraphics(key)`；`TiledPass` 内绘制调用 **`AcquireGraphics(key, gpu::TiledStageTarget{layout, stageIndex})`**，其中 `key.PixelLocalVariant` 指向配对的 `SubpassInput` `ShaderAsset` |
| GPU 耗时剖析（`ModularFramePipeline` & `FrameTimestamps`） | `RDGGpuProfilingMode::FrameOnly` + `immediate_pass.cpp` 行内 `BeginWorldZone / EndWorldZone` | 测量批次在开启 Profiler 时直接传 **`RDGGpuProfilingMode::FrameAndPasses`**（平时测帧总耗时保持 `FrameOnly` 或按开关启用 `FrameAndPasses`），在 `OnFrameSlotRetired` 中遍历 `snapshot.Passes` 输出 `RADRAY_PROFILE_PLOT`；彻底删除 `immediate_pass.cpp` 行内时间戳与 `FrameTimestamps` 的 `_zones / _sampleWorld` |

---

## 5. C ABI（`LC_ABI_VERSION = 47u`）与反射单一真源契约

严格遵守 `AGENTS.md` 硬规则：`native/include/luciora/bridge.h` 保持纯 C 兼容、`lc_* / LC_*` 命名、不透明句柄为纯数据薄 `struct`、状态码仅用 `LC_STATUS_OK / LC_STATUS_FAILED`（错误详情在 Native 发现处通过 `RADRAY_ERR_LOG` 记录，绝不跨 ABI 传错误字符串）。`dev.luciora.bridge` 保持对 `dev.luciora.client`、`dev.luciora.harness` 与 `net.minecraft.*` 的零依赖。

### 5.1 工具链身份导出与 C++ 独占 `.lcsp` 反射查询（落地 D2）
1. **`lc_abi_info` 导出工具链身份**：
   ```c
   typedef struct lc_abi_info {
       uint32_t struct_size;
       uint32_t abi_version;
       uint32_t pointer_size;
       uint32_t flags;
       uint64_t shader_toolchain; // 直接写入 radray::shader::kShaderToolchainIdentity
       char build_id[72];
       char radray_commit[48];
       char configuration[16];
       char platform[24];
       char toolchain[64];
   } lc_abi_info;
   ```
   - `sizeof(lc_abi_info)` 从 `240` 更新为 `248`（同步更新 `tools/native.py` `check_manifest` 与 Java `NativeBindings` / `NativeManifest`）。Java 磁盘编译缓存键直接读取 `environment.abiInfo().shaderToolchain()`。
2. **Java 侧 `.lcsp` 校验与变体接口查询 C ABI**：
   - 新增无设备依赖（仅需加载动态库，连 `lc_init_env` 前的离线包读取也可安全调用纯内存校验函数）的两个只读反射查询接口：
     ```c
     typedef struct lc_shader_vertex_attr {
         const char* semantic; // 指向调用方传入的字符串缓冲切片或包内零终止区
         uint32_t semantic_len, index, component, width;
     } lc_shader_vertex_attr;

     typedef struct lc_shader_binding_info {
         const char* name;
         uint32_t name_len, group, slot, kind, count;
     } lc_shader_binding_info;

     typedef struct lc_shader_push_info {
         uint32_t id, bytes;
     } lc_shader_push_info;

     typedef struct lc_shader_interface_query {
         uint32_t struct_size;
         lc_backend backend;
         const void* pack_data;
         uint64_t pack_size;
         const char* shader_id;
         const char* light_mode;
         const char* variant;
         uint64_t keyword_mask;
         // 输出统计与写入区（首次传容量 0 仅填 *_count，二次或预分配栈 Arena 一次取回）
         uint32_t stage_mask, flags; // bit 0: missing_variant; bit 1: d3d12_draw_bases
         uint32_t vertex_capacity, vertex_count;
         lc_shader_vertex_attr* vertices;
         uint32_t binding_capacity, binding_count;
         lc_shader_binding_info* bindings;
         uint32_t push_capacity, push_count;
         lc_shader_push_info* pushes;
     } lc_shader_interface_query;

     // 校验完整 LCSP 容器（Magic、版本、CRC32、kShaderToolchainIdentity、所有 Section 与 FamilyLayout 反序列化）并可选枚举包内 Shader ID。
     LUCIORA_API lc_status lc_inspect_shader_pack(
         const void* pack_data,
         uint64_t pack_size,
         char* out_ids_utf8,
         uint32_t ids_capacity,
         uint32_t* out_ids_bytes,
         uint32_t* out_shader_count) LC_NOEXCEPT;

     // 使用 RadRay ReadShaderFamilyLayoutBinary 查询指定变体在目标后端上的精确活跃接口。
     LUCIORA_API lc_status lc_query_shader_interface(lc_shader_interface_query* query) LC_NOEXCEPT;
     ```
   - `NativeShaderPack.java` 删除 `TOOLCHAIN_IDENTITY` 与手写字节切片逻辑，`readSrp` 与 `shaderIds()` 直接委托 `lc_inspect_shader_pack`；`SrpShaderInterface` 保留纯数据 `record` 定义，删除全部 `0x4c535252` 二进制读取代码，直接由 `lc_query_shader_interface` 填充并缓存。
3. **Python 侧 `luciora_shader_pack --inspect-json`**：
   - 在 `native/tools/shader_pack.cpp` 中增加 `--inspect-json <path.lcsp>` 模式：C++ 调用同一套 `SrpPackSource::Parse`（内部校验 `kShaderToolchainIdentity` 与全部节边界）与 `radray::shader::ReadShaderFamilyLayoutBinary` + `radray::shader::WriteShaderFamilyLayoutJson`，直接向 `stdout` 输出包含 `toolchain`、`shaders`、`passes`（含 `state`、`srgbTextures`、`hasPixelLocalFamily`）以及每个 Family 权威反射 JSON 的文档。
   - `tools/shader_pack.py` 与 `tools/update_shader_catalog.py` 删除 `TOOLCHAIN` 常量与 `Cursor / family_interfaces`，统一调用 `luciora_shader_pack --inspect-json` 完成包体核验与 `srp-programs.json` 生成。

### 5.2 一等 `lc_pass_layout` 与 Subpass PSO 注册 ABI（落地 D3）
```c
typedef struct lc_pass_layout lc_pass_layout;

LC_ENUM(lc_attachment_aspect){
    LC_ASPECT_COLOR = 1u,
    LC_ASPECT_DEPTH = 2u,
    LC_ASPECT_STENCIL = 4u};

typedef struct lc_tiled_attachment_desc {
    lc_pixel_format format;
    uint32_t samples; // 默认 1
} lc_tiled_attachment_desc;

typedef struct lc_tiled_attachment_ref {
    uint32_t attachment; // UINT32_MAX 表示 Unused
    uint32_t aspects;    // lc_attachment_aspect 位掩码，0 表示该格式全 Aspect
    uint32_t read_only;  // DepthStencil 只读标志
    uint32_t reserved;
} lc_tiled_attachment_ref;

typedef struct lc_tiled_stage_desc {
    const lc_tiled_attachment_ref* colors;
    const lc_tiled_attachment_ref* resolves; // 可为 NULL，非 NULL 时长度等于 color_count
    const lc_tiled_attachment_ref* inputs;
    const uint32_t* preserves;
    uint32_t color_count, input_count, preserve_count, view_mask;
    lc_tiled_attachment_ref depth_stencil;
} lc_tiled_stage_desc;

typedef struct lc_pass_layout_desc {
    uint32_t struct_size, flags; // bit 0: has_external_dependencies
    const lc_tiled_attachment_desc* attachments;
    uint32_t attachment_count, stage_count;
    const lc_tiled_stage_desc* stages;
} lc_pass_layout_desc;

LUCIORA_API lc_status lc_create_pass_layout(lc_renderer*, const lc_pass_layout_desc*, lc_pass_layout**) LC_NOEXCEPT;
LUCIORA_API lc_status lc_destroy_pass_layout(lc_renderer*, lc_pass_layout*) LC_NOEXCEPT;
```
- `lc_pipeline_desc` 扩充 Subpass 目标锚点：
  ```c
  typedef struct lc_pipeline_desc {
      uint32_t struct_size, word_count;
      const char* program;
      const uint32_t* words;
      const uint32_t* pixel_local_words; // 可选：翻译后未降级的原始 SubpassData SPIR-V
      uint32_t pixel_local_word_count, subpass_index;
      const void* shader_pack;
      uint64_t shader_pack_size;
      uint64_t material;
      const char* light_mode;
      const char* variant;
      uint64_t keyword_mask;
      lc_pass_layout* pass_layout; // 可为 NULL（单阶段无 InputAttachment 的常规管线）
  } lc_pipeline_desc;
  ```

### 5.3 世界帧 ABI 大瘦身、`ViewModel` 域与管线 JSON 配置（落地 D4 / D6 / D9）
1. **删除项**：
   - 彻底删除 `lc_world_helper_pass`、`lc_world_helpers`、`LC_TEXTURE_FRAME_LOCAL`；
   - 删除 `lc_world_attachment` 枚举（外部只剩 `entity_outline` 一个可选世界输出目标，直接作为 `lc_world_frame_desc.entity_outline` 强类型字段，不再维护 9 槽稀疏数组！）。
2. **精简后的 `lc_world_frame_desc` 与 `ViewModel` 阶段**：
   - `lc_world_instance_domain` 扩充 `LC_WORLD_VIEW_MODEL`（或世界队列定义独立的 `ViewModel` 队列段 + `lc_world_frame_desc.view_model_projection[16]` 独立手部窄 FOV 投影矩阵，因为 Minecraft 第一人称手部使用独立的 FOV / 近裁剪面投影矩阵！）；
   ```c
   typedef struct lc_world_frame_desc {
       uint32_t struct_size, flags; // LC_WORLD_CLEAR | LC_WORLD_SKY | LC_WORLD_MAIN | LC_WORLD_HAS_VIEW_MODEL
       lc_world_rect area;
       lc_world_target color, depth, entity_outline; // entity_outline.texture == NULL 表示未启用轮廓
       const lc_world_state* view;
       float view_model_projection[16]; // LC_WORLD_HAS_VIEW_MODEL 置位时提供手部专用投影矩阵
       const lc_world_terrain* terrain;
       const lc_world_dynamic_draw* draws;
       const lc_world_instance_batch* instances;
       const lc_ordered_world_item* items;
       uint32_t draw_count, instance_count, item_count, reserved;
   } lc_world_frame_desc;
   ```
3. **新增世界管线 JSON 配置入口**：
   ```c
   LUCIORA_API lc_status lc_configure_world_renderer(lc_renderer*, const char* id, const char* json_utf8) LC_NOEXCEPT;
   ```
   - 同步更新 `tools/native.py` 的 `ABI_VERSION = 47`、`abiInfoSize = 248` 与 `expected` 导出符号集合（新增 `lc_inspect_shader_pack`、`lc_query_shader_interface`、`lc_create_pass_layout`、`lc_destroy_pass_layout`、`lc_configure_world_renderer`）。

---

## 6. 双变体 `PixelLocalVariant` 着色器资产与通用 `TiledPass` 通路

### 6.1 为什么必须采用配对双 Family（`Program` + `PixelLocalVariant`）
RadRay `5ecb1730` 的两项硬性不变量决定了不能把 `RR_NATIVE_PIXEL_LOCAL=0` 与 `RR_NATIVE_PIXEL_LOCAL=1` 塞进同一个 `ShaderFamily`：
1. `ReflectShaderFamily`（`shader_reflector.cpp:293-301`）要求同一 Family 内所有变体在同一 `(group, binding)` 上拥有完全一致的 `VulkanBindingDescriptor`（而 `RR_NATIVE_PIXEL_LOCAL=1` 反射为 `ResourceBindType::Texture` + `InputAttachmentIndex = slot`，回退版反射为无 `InputAttachmentIndex` 的 SRV）；
2. `PsoCache::AcquireGraphics(GraphicsPsoKey, TiledStageTarget)` 原生通过 `GraphicsPsoKey::Program`（常规/降级版）与 `GraphicsPsoKey::PixelLocalVariant`（原生 `SubpassInput` 版）在 `TiledPassLayout::IsNativeTiled()` 为真时自动切换到 `PixelLocalVariant`，在 D3D12 或多 Pass 降级时自动使用 `Program`。

### 6.2 LCSP v3 容器演进与 `shader_pack_compiler` 双轨编译
1. **LCSP 容器版本号从 `2` 升为 `3`**：
   - `PassRow` 从 24 字节扩展为 32 字节（8 字节对齐）：
     ```cpp
     struct LcspPassRow {
         uint32_t LightModeNameOffset;
         uint32_t StateJsonOffset;      // 数据驱动状态与 srgbTextures JSON
         uint32_t FamilyIndex;          // 主 Family (RR_NATIVE_PIXEL_LOCAL=0: DXIL + SPIR-V)
         int32_t PixelLocalFamilyIndex; // 配对 Vulkan SubpassInput Family (-1 表示该 Pass 不含 RR_PIXEL_LOCAL)
         uint64_t KeywordMask;
         uint64_t Reserved;
     };
     ```
2. **内置 HLSL 编写规范与自动配对编译**：
   - 所有读取 Tile 局部附件的内置 HLSL（如 `oit_depth_bounds_cull.hlsl`、`oit_composite.hlsl`、`urp_oit_composite.hlsl`）统一包含 `<core/pixel_local.hlsli>`，使用：
     ```hlsl
     RR_PIXEL_LOCAL(0, 0, 2, 0, 2, float4, RawDepthBounds);
     // 片元内读取：
     float4 bounds = RR_PIXEL_LOCAL_LOAD(RawDepthBounds, int2(svPos.xy));
     ```
   - `ShaderPackCompiler` 在编译每个 Pass 时：
     - 先按常规宏编译主 Family（DXIL + SPIR-V，此时 `RR_NATIVE_PIXEL_LOCAL` 默认为 `0`）；
     - 若源码或预处理契约包含 `RR_PIXEL_LOCAL`（或 `.shader.json` Pass 声明 `"pixelLocal": true`），编译器自动使用 `RR_NATIVE_PIXEL_LOCAL=1` 额外编译一个**仅含 SPIR-V Lane** 的 `ShaderFamily`（DXC Schema 12 自动写入 `InputAttachmentIndex`，`WriteShaderFamilyLayoutBinary` 自动输出 Layout Binary v2），并将其索引填入 `PixelLocalFamilyIndex`。
   - `SrpShaderLibrary` 加载 `.lcsp` 时，若 `PixelLocalFamilyIndex >= 0`，直接构建配对 `radray::ShaderAsset` 并挂入 `SrpMaterialPass::PixelLocalShader`。

### 6.3 运行时 GLSL 翻译双轨直通（服务 PostChain 与 `luciora:vanilla` Mod OIT）
1. **砍掉线性世界冗余变体**：`GlslTranslator` 彻底移除 `linear` 与 `linearResident` 编译分支，一个 GLSL 程序不再翻倍编译。
2. **保留原始 `SubpassData` SPIR-V**：
   - 在 `SpirvPipelineTransformer` 中，若片段 SPIR-V 含有 `OpTypeImage ... SubpassData`（`InputAttachments.hasInputAttachments(fs)` 为真）：
     - **原生轨（`pixel_local_words`）**：保留未降级的 `SubpassData`（仅执行 UBO 布局、顶点/片元接口规范化与 Y 翻转等常规修正，**不调用 `InputAttachments.lower`**），随 `lc_pipeline_desc.pixel_local_words` 传入 Native，在 Vulkan 后端通过 `radray::shader::ImportSpirv` 直接生成带 `InputAttachmentIndex` 的 `PixelLocalVariant` `ShaderAsset`；
     - **降级轨（`words`）**：继续执行 `InputAttachments.lower(fs)` 转为 `sampler2D + OpImageFetch`，在 D3D12 经 SPIR-V → HLSL → DXIL（或在 Vulkan 非 Tiled 降级路径下）生成主 `Program`。
   - 这使得第三方 Mod 针对 Minecraft 26.4 `RenderPassLayouts.OIT` 编写的任何带 `subpassInput` 的自定义半透明 GLSL 着色器，在 `luciora:vanilla` + Vulkan 下也能**零降级运行在真正的单个多 Subpass `VkRenderPass2` 内**，而在 D3D12 下由 RadRay `TiledPass` 自动降级为多光栅 Pass + SRV 绑定！

### 6.4 `lc_pass_layout` 缓存模型与 `CommandTape` 拓扑分流
1. **`PassLayoutStorage`（`lc_pass_layout` 内部实现）**：
   - 通过 `static Create(radray::gpu::Device&, const lc_pass_layout_desc&)` 创建：
     - **拓扑判定**：若 `stage_count == 1 && stages[0].input_count == 0 && stages[0].resolve_count == 0`，标记 `IsSimpleSingleStage = true`（无需创建 `gpu::TiledPassLayout`）；否则标记 `IsTiled = true`。
     - **兼容布局（Compatibility Layout）**：创建时立即通过 `TiledPassExtension::CreateTiledPassLayout` 构建一份默认 `LoadAction::Load / StoreAction::Store` 的基准 `radray::shared_ptr<radray::gpu::TiledPassLayout> CompatLayout`。`lc_register_pipeline` 在后台线程预热 PSO 时直接传入 `TiledStageTarget{CompatLayout, subpass_index}`——因为 `TiledStageTarget::operator==` 调用 `CompatibleStage`（Vulkan RenderPass 兼容性与具体帧 `Clear / Load` 无关），运行时无论当帧是否 Clear 都**100% 命中已预热 PSO，零首帧卡顿**！
     - **执行布局缓存（Execution Layout Cache）**：录制帧时根据当帧各附件实际 `(clear_mask, discard_store_mask)` 位掩码，在 `PassLayoutStorage` 的小容量数组/哈希表中按需派生并缓存对应的执行 `TiledPassLayout`。
2. **`CommandTape` 录制与回放分流**：
   - 当 `LucioraRenderPass` 绑定的 `RenderPassLayout` 为 `IsSimpleSingleStage` 时，沿用轻量 `Opcode::BeginPass / EndPass` → `RDGBuilder::AddRasterPass`（确保连续画在同一个 Framebuffer 上的多段 GUI Pass 仍能被 RadRay RDG 自动合并）；
   - 当 `IsTiled` 为真时，`LucioraRenderPass` 录制新增的 `Opcode::BeginTiledPass`（携带 `lc_pass_layout*`、渲染区域与附件列表 + Clear 值）、`Opcode::NextTiledStage`、`Opcode::EndTiledPass`；
   - 回放时调用 `graph.AddTiledPass(name, execLayout, ...)`：对阶段内的绘制指令，凡绑定项为 `Kind::InputAttachment`（槽位 `inputIndex`），在 `Prepare` 阶段直接调用 **`ctx.ResolvePixelLocal(inputIndex)`** 注入 `TransientParameterSetPool`，无需调用方关心底层是 Vulkan `VK_IMAGE_LAYOUT_RENDER_PASS_READ_ONLY` 还是 D3D12 降级后的 SRV！

---

## 7. 全局 `space0 PerView`、数据驱动材质状态与 `KernelPass`

### 7.1 统一 `space0 PerView` 与根除 `(b0, space0)` 冲突（落地 D7 / D8）
1. **清退 `native/shaders/terrain/frame.hlsli` 的 `(b0, space0)`**：
   - 删除 `MeshPassResources` 中手写的 224B `Frame` CBuffer 布局；常驻地形特有的图集宽高与纹素步长迁入 `space2`（归属地形阶段材质参数集）。
2. **扩充权威 `native/shaders/common/per_view.hlsli`（与 C++ `PerViewUniforms` 静态断言 `sizeof` 严格 16 字节对齐校验）**：
   - `space0` 固定承载跨全场景一致的视角级常量与语义全局采样器：
     - `(b0, space0) cbuffer PerView`：
       - `ViewRotation`、`InvViewRotation`、`Projection`（当前生效投影：Vanilla 为原版投影，URP 为可含 TAA Jitter 的主投影）、`UnjitteredProjection`、`InvProjection`、`ViewProj`、`InvViewProj`、`PrevViewProj`；
       - `CameraBlock` (`int4`)、`CameraFraction` (`float4`，`.w = PartialTick`)；
       - `ViewportRect` (`float4`: `RenderWidth, RenderHeight, 1/RenderWidth, 1/RenderHeight`)、`OutputRect` (`float4`: `OutputWidth, OutputHeight, 1/OutputWidth, 1/OutputHeight`)、`JitterOffset` (`float4`: `currX, currY, prevX, prevY`)；
       - `FogColor`、`FogDistances`、`ClearColor`、`SkyAngles`、`Weather`、`RelativeBorder`、`SkyColorFlash`、`PackedColorsAndFlags`（`CloudColor / BorderTint / CloudRange / Flags / FrameIndex`）。
     - `space0` 语义全局采样器（`LinearClampSampler`、`NearestClampSampler`、`LightmapSampler` 等）：仅当某个 Shader 变体实际引用了该寄存器时才出现在其紧凑反射表内。
3. **顺应 RadRay 紧凑反射的 `WorldViewGlobals` 注入器**：
   - 每个世界视角（主视角 + `ViewModel` 手部视角派生份）在 RDG `Prepare` 期仅上传一次 `PerView` 动态 UBO 切片；
   - 绘制绑定时遍历当前变体的 `Group 0` 活跃反射项，按 `(slot)` O(1) 查 `WorldViewGlobals` 表填入 `TransientParameterSetPool`（未引用 `PerView` 的纯屏幕空间 Pass 不产生任何 Group 0 绑定；同一帧内拥有相同 Group 0 活跃子集的成百上千次绘制由 RadRay `TransientParameterSetPool` 自动哈希复用同一个底层 DescriptorSet / RootDescriptor）。

### 7.2 兑现 `.shader.json` `"state"` 与 `"srgbTextures"` 数据驱动契约（落地 D7）
1. **`.shader.json` 完整状态物化**：
   - `ShaderPackCompiler` 校验每个 Pass 的 `"state"` JSON，并在 `SrpShaderLibrary` 加载时解析为强类型 `SrpPassStateTemplate`：
     - `cull`（`none / front / back`）、`polygonMode`（`fill / line`）、`depthTest`（`never / less / equal / lequal / greater / not_equal / gequal / always`）、`depthWrite`（`bool`）、`blend`（支持全附件统一混合或 `attachments[]` 逐 MRT 槽位独立混合与 `colorWriteMask`）；
     - 同时保留“状态覆盖模式”：当内置 Pass 被 RenderPearl `RenderPipeline` 引用时（如 `luciora:vanilla` 走 MC `RenderType` 状态），允许按 `RenderPipeline` 声明的状态派生；当作为管线自主驱动的 `luciora:urp_*` 或内部 `KernelPass` 执行时，直接以 `.shader.json` 的 `"state"` + 当前 RDG Pass / TiledStage 的 `AttachmentSignature`（`0 / 1 / N` 个颜色格式 + 可选深度格式 + MSAA 采样数）从 `PsoCache` 派生 PSO！
   - 彻底解除 `ImmediatePipeline::Accepts` 中 `State.Colors.size() == 1` 的硬编码限制。
2. **显式 `"srgbTextures"` 取代 C++ 硬编码贴图名白名单**：
   - 在 `.shader.json` 的 Shader 级或 Pass 级增加可选字段 `"srgbTextures": ["Sampler0", "AlbedoMap"]`；
   - 编译期校验列表中的每个名称确实是该 Shader 反射出的 `Texture` 绑定，并将布尔掩码烘焙进材质元数据；
   - 绑定纹理视图时，仅当材质元数据标记该槽位为 `srgbTexture`（且底层纹理格式拥有对应的 `_SRGB` 视图，如 `RGBA8_UNORM → RGBA8_UNORM_SRGB`）时才切换为 sRGB 采样视图；
   - **彻底删除 `native/src/scene/world_color.cpp` 与 `immediate_draw.cpp` 中的硬编码 `"Sampler0"` 等字符串匹配表**。

### 7.3 统一 `KernelPass` 执行器
新增 `native/include/luciora/pipeline/kernel_pass.h` 与 `native/src/pipeline/kernel_pass.cpp`（严格 1:1 配对）：
- 封装对内置无顶点输入算子的统一调用，内部基于 `ShaderFamilyDesc` 按名称/槽位绑定 `RDGTextureHandle`、`RDGBufferHandle`、`PixelLocal` 槽位（`ResolvePixelLocal`）、采样器与 PushConstants / 动态 CBuffer：
  1. `KernelPass::AddFullscreenRaster(RDGBuilder&, ...)`：用于独立全屏三角形 Pass（如 `IntegrateDepth`、`UrpTonemap`、`OutputPass`）；
  2. `KernelPass::RecordTiledFullscreenStage(...)`：用于在 `AddTiledPass` 的某个 Stage 内直接录制全屏三角形（如 OIT Stage 1 `DepthBoundsCull` 与 Stage 4 `OitComposite`）；
  3. `KernelPass::AddCompute(RDGBuilder&, dispatchGroups, ...)`：直接调用 `RDGBuilder::AddComputePass` 与 `PsoCache::AcquireCompute`，为后续在 URP 内插入任意 Compute 算子（直方图曝光、Hi-Z、Cluster 剔除、TAAU 等）提供开箱即用的零样板底座。

---

## 8. 直连 `radray::RDGBuilder` 的双世界管线架构与交互闭环

### 8.1 拆除 `WorldRenderPlan`，两阶段职责归位
1. **阶段一：`TapeCompiler::Compile` → 产出纯数据 `CompiledWorldInput`**
   - 不再提前调用渲染器生成伪 `RasterPassPlan` 列表！
   - `TapeCompiler` 遇到 `Opcode::ExecuteWorld` 时，仅执行句柄有效性校验、静态网格/常驻地形引用锚定、绘制项按队列（`Sky`、`Opaque`、`WaterMask`、`Translucent*`、`Clouds`、`Weather`、`Outline`、`Gizmo`、`ViewModel`）排序分桶，冻结为帧线性内存池（`std::pmr::memory_resource`）上的不可变 `CompiledWorldInput`。
2. **阶段二：`ModularFramePipeline::SetupGraph(radray::RDGBuilder& graph, ...)` → 直接调用 `WorldRenderer::RecordWorld`**
   - 新增 `native/include/luciora/pipeline/world_renderer.h` 与 `native/src/pipeline/world_renderer.cpp`（替代并删除旧 `scriptable_renderer.{h,cpp}`、`frame_blackboard.{h,cpp}`），核心虚接口直接面向原生 RDG：
     ```cpp
     class WorldRenderer {
     public:
         virtual ~WorldRenderer() = default;
         virtual std::string_view Id() const noexcept = 0;
         virtual bool SupportsHdrScene() const noexcept = 0;
         virtual bool ApplyConfigJson(std::string_view jsonUtf8) noexcept = 0;
         virtual bool RecordWorld(
             radray::RDGBuilder& graph,
             FrameTextureImports& imports,
             const CompiledWorldInput& input,
             WorldGraphResources& sharedBuffers) = 0;
     };
     ```

### 8.2 单实例按需驻留、在飞槽位退役与免重启进度条切换（落地 D9）
1. **Native 单实例驻留与无阻塞退役**：
   - 删除 `ModularFramePipeline::Create` 中写死的 `MeshPassResources`；每个具体 `WorldRenderer`（`VanillaWorldRenderer`、`UrpWorldRenderer`）通过各自的 `static Create(radray::DeviceContext&, SrpShaderLibrary&, const RendererConfig&)` 在内部自备所需的地形材质绑定与内置 `KernelPass`（任一内置 Shader 缺失则在局部变量作用域内通过 RAII 自动销毁并返回 `false`，绝不产生半初始化对象）。
   - `WorldRendererRegistry` 仅持有一个 `radray::unique_ptr<WorldRenderer> _active` 以及按管线 ID 记忆的最新 JSON 配置快照。
   - 当调用 `lc_set_active_world_renderer` 或 `lc_replace_shader_packs` 时：先用新 `SrpShaderLibrary` 构建新的目标 `WorldRenderer` 实例；成功后将旧 `_active` 推入当前 `FrameSlot` 的延迟释放列表（`RetireOnSlot`），待该槽位的 GPU Fence 退休时自动析构，非活跃管线在运行期**零显存占用、零空闲 PSO 驻留**。
2. **Java 菜单免重启热切换 + 拉起 Minecraft 原生 `LoadingOverlay` 进度条**：
   - 修改 `VideoSettingsMixin.java` 与 `LucioraGpuDevice.java`：移除管线选项上的 `"options.needsRestart"` 提示与 `isRenderPipelineRestartRequired()` 限制！
   - 当玩家在视频设置中切换 `Vanilla ↔ URP`（或触发 `F3+T` 资源重载）时：
     1. 立即持久化 `LucioraConfig.saveRenderPipeline`；
     2. 触发 Minecraft 原生资源/着色器重载流程（`Minecraft.getInstance().reloadResourcePacks()` 或专用轻量 `SimpleReloadInstance` + `LoadingOverlay`），**把 Mojang 原生进度条拉起来**，后台工作线程并行准备当前管线所需的 `.lcsp` / 管线预编译，UI 实时刷新进度条绝不假死；
     3. 在 `apply` 主线程收尾阶段原子执行 `encoder.submit()` → `replaceShaderPacks` → `setActiveWorldRenderer(pipeline)` → `configureWorldRenderer(pipeline, configJson)`，并即时刷新 `device.supportsHdrPipeline()`（切到 `URP` 后视频设置中的 HDR 设置按钮当场解锁可用，无需重启客户端！）。

### 8.3 `VanillaWorldRenderer`：100% 原版复现 + 原生 5 阶段 `Memoryless` Tiled OIT（落地 D3 / D4 / D5）
`VanillaWorldRenderer::RecordWorld` 直接在 `radray::RDGBuilder` 上构建原版渲染图，同时支持 `Classic`（排序半透明）与 `Improved Transparency`（OIT）：
1. **纯 RDG 内部瞬态纹理**：
   - 若存在 `WaterMask` 队列：调用 `graph.CreateTexture("Vanilla.WaterMask", R32_FLOAT, RenderTarget | Resource)`，先录 `WaterMask` 写入 Pass，随后在地形/半透明水体 Pass 中自动将语义 `WaterMaskSampler` 绑定至该 `RDGTextureHandle`（Java 端不再创建或感知 `waterMask` 纹理！）；
   - 若存在 `Gizmo` 队列：调用 `graph.CreateTexture("Vanilla.GizmoDepth", D32_FLOAT, DepthStencilWrite | DepthStencilRead)` 并在需要时通过内置 `IntegrateDepth` `KernelPass` 合并主深度。
2. **原生 5 阶段 `AddTiledPass("Vanilla.Oit", ...)`**：
   - 在 RDG 内创建 5 张瞬态 OIT 缓冲（分辨率等于 `input.Area`）：
     - `rawBounds`（`RGBA16_FLOAT`）、`culledBounds`（`RGBA16_FLOAT`）、`transmittance0`（`RGBA8_UNORM`）、`transmittance1`（`RGBA8_UNORM`）、`accumulation`（`RGBA16_FLOAT`）；
     - 全部声明 **`Usage = RenderTarget | PixelLocal`** 且 **`Hints = ResourceHint::Memoryless`**！
   - 使用预构建的 5-Stage `TiledPassLayout`（附件槽位：`[0]=MainColor, [1]=MainDepth(只读深度测试), [2]=RawBounds, [3]=CulledBounds, [4]=Trans0, [5]=Trans1, [6]=Accum`）单次录制 `graph.AddTiledPass`：
     - **Stage 0 (`Bounds`)**：Clear `RawBounds`，绑定只读 `MainDepth`，录制地形 `OitBounds` + 队列 `OitBounds`（含内置与第三方 Mod 双变体绘制）；
     - **Stage 1 (`DepthBoundsCull`)**：Clear `CulledBounds`，InputAttachment 读取 `RawBounds`（`ResolvePixelLocal(0)`），由内置 `KernelPass` 执行深度范围裁剪与 `BlitDepthBounds`；
     - **Stage 2 (`Transmittance`)**：Clear `Trans0 + Trans1`，InputAttachment 读取 `CulledBounds`，绑定只读 `MainDepth`，录制地形与队列 `OitTransmittance`；
     - **Stage 3 (`Accumulate`)**：Clear `Accum`，InputAttachment 读取 `CulledBounds + Trans0 + Trans1`，绑定只读 `MainDepth`，录制地形与队列 `OitAccumulate`；
     - **Stage 4 (`Composite`)**：Load/Store `MainColor`，InputAttachment 读取 `Trans0 + Trans1 + Accum`，由内置 `KernelPass` 执行 `OitComposite` 混合写回 `MainColor`！
   - 在 Vulkan 上，整套 OIT 作为**单个 5-Subpass `VkRenderPass2`** 一气呵成，5 张中间缓冲全部驻留在片上 Tile 内存并在 Stage 4 结束时 `STORE_OP_DONT_CARE` 丢弃；在 D3D12 上，由 RadRay RDG 自动剥离 `Memoryless` 并降级为 5 个连续 `RasterPass` + 精确 SRV 屏障，一套代码双后端零分叉！

### 8.4 `UrpWorldRenderer`：零 GLSL 包袱、全几何域 `PerView` 与线性 HDR 闭环（落地 D5 / D6 / D7 / D8）
`UrpWorldRenderer`（`native/include/luciora/pipeline/urp_world_renderer.{h,cpp}`）彻底甩开原版 GLSL 兼容包袱，构建干净的物理线性 HDR 主干：
1. **结构化配置（通过 `lc_configure_world_renderer` `yyjson` 解析）**：
   - 首期内置强类型配置项：`renderScale`（`0.25 .. 1.0`，默认 `1.0`）、`translucencyMode`（`"auto" | "tiled_oit" | "sorted_forward"`，`"auto"` 跟随游戏半透明画质开关）、`exposureEv`（默认 `0.0`）、`tonemapOperator`（`"aces" | "agx" | "neutral"`，默认 `"agx"` 或无损扩展线性直通以衔接 HDR 显示器）。
2. **零 GLSL 过滤与全几何域 `space0 PerView`**：
   - 在收集地形、实体、方块实体、粒子、天空、云、天气与第一人称 `ViewModel` 手部绘制时，一律查找材质上的 `luciora:urp_*` Pass（如 `luciora:urp_forward`、`luciora:urp_sky`、`luciora:urp_oit_bounds / transmittance / accumulate`）；若某个动态绘制来自未提供 URP 原生材质的自定义 GLSL（`SelectUrpPass == nullptr`），直接安静跳过，绝不触发任何 GLSL 线性篡改重编！
   - 所有 `luciora:urp_*` 内置 HLSL 着色器统一通过 `.shader.json` 声明 `"srgbTextures"`（漫反射图集与实体贴图硬件自动采样为线性空间），并统一从 `space0 PerView` 读取相机变换、投影矩阵与指数/线性雾参数，不再绑定 MC 的 `Projection` / `Fog` UBO。
3. **原生渲染分辨率缩放（`RenderSize` vs `OutputSize`）**：
   - 内部瞬态主目标 `Urp.SceneColor`（`RGBA16_FLOAT`）与 `Urp.SceneDepth`（`D32_FLOAT`）按 `RenderSize = max(1, round(OutputSize * renderScale))` 在 RDG 内创建；
   - 世界各阶段光栅视口统一设为 `RenderSize`，输入绘制项的 `scissor` 按 `RenderSize / OutputSize` 比例缩放并裁剪至 `RenderSize`；轮廓线目标 `entity_outline`（若启用）在输出分辨率或缩放分辨率写出以供后续轮廓处理。
4. **线性 HDR 半透明（原生 5-Stage `AddTiledPass` OIT / 排序前向）**：
   - 当启用 OIT 时，复用与 `VanillaWorldRenderer` 同构但全链路运行在线性 HDR 辐射度域的 5-Stage `AddTiledPass("Urp.Oit", ...)`（5 张中间缓冲同样 `PixelLocal | Memoryless`），彻底解决高动态范围发光粒子与彩色玻璃叠加的次序伪影。
5. **第一人称手部（`ViewModel`）世界内合流**：
   - 在世界半透明与天气绘制完成后、色调映射**之前**，若 `input.HasViewModel` 为真：
     - 将 `PerView` 切换为基于 `view_model_projection` 派生的手部视角常量块；
     - 在 `Urp.SceneColor` 上以独立瞬态手部深度（或 Clear 后的 `Urp.SceneDepth`）录制 `ViewModel` 队列；
     - 手部火把、附魔光效与武器材质与主世界处于同一线性 HDR 空间，共同接受后续色调映射（在 `VanillaWorldRenderer` 中，`ViewModel` 同样作为世界末尾阶段清深度绘制到 `MainColor`，行为与原版 `renderItemInHand` 严格一致）。
6. **世界输出解析（`Urp.Output`）**：
   - **SDR 显示模式**：`UrpTonemap` `KernelPass` 将 `RenderSize` 的线性 `Urp.SceneColor` 采样（双线性/Lanczos 缩放）并执行曝光 + 色调映射 + sRGB 编码写回 `OutputSize` 的外部 `MainColor`（供后续 GUI 直接叠加与 F2 截图）；
   - **HDR 显示模式（scRGB / HDR10 PQ）**：将 `Urp.SceneColor` 解析并保留在扩展线性帧级 RDG 纹理句柄（同时向 `MainColor` 写出一份色调映射后的 SDR 参考图，供反色准星采样与 F2 截图无损读取！）。

### 8.5 HDR UI 单次绘制分层合成（彻底终结 `ReplayOverlay` 双倍重放，落地 D6）
1. **前端显式单次分流（`src/client/java/dev/luciora/client/mixin/world/` 与 `renderpearl/`）**：
   - 当 `device.isHdrDisplayActive()` 为 `false`（SDR 模式）：`Gui.render` 原样直接画在 `mainRenderTarget` 上，`OutputPass` 单纯将 `mainRenderTarget` 呈现至交换链。
   - 当 `device.isHdrDisplayActive()` 为 `true`（HDR 显示激活）：
     - `LucioraGpuDevice` 维护一张与窗口同尺寸的透明 `RGBA8_UNORM` 离屏目标 `UiTarget`（每帧首次进入 GUI 阶段前以 `(0, 0, 0, 0)` Clear）；
     - 在 `GameRenderer` 执行 HUD / `Gui.render` / `Screen.render` 作用域期间，将针对 `mainRenderTarget` 的 GUI 绘制重定向到 `UiTarget`——**每条 GUI 绘制指令在整帧中只录制 1 次、GPU 只执行 1 次**！
     - **特殊混合元素的精准物理处理（零混合因子猜测）**：
       - **反色准星（`RenderPipelines.CROSSHAIR`）**：在 HDR 分层模式下替换为专用内置 `luciora:hdr_crosshair_ui` Pass，直接读取 `mainRenderTarget`（即上面已写好的世界 SDR 参考图）对应像素计算反色并带覆盖率写入 `UiTarget`，视觉与原版反色准星完全一致且绝不烧穿 HDR 高光；
       - **暗角遮罩（`RenderPipelines.VIGNETTE`）**：不再往透明 `UiTarget` 做无效的零乘混合，而是直接提取暗角强度参数传给最终 `OutputPass`（或以标准 Alpha 黑色遮罩写入 `UiTarget`，在 `OutputPass` 中通过 `scRGB * (1 - ui.a)` 自然完成对 HDR 世界边缘的物理压暗！）。
2. **会话级 `OutputPass` 最终合成**：
   - `OutputPass`（位于 `luciora_tape / luciora_session`）接收世界输出的线性 HDR `SceneColor` RDG 句柄（或 `Vanilla` 在 HDR 显示模式下的 `mainRenderTarget` 提升源）与透明 `UiTarget` RDG 句柄，一次性完成 Paper White 映射、UI Nits 亮度合成与 scRGB / Rec.2020 ST.2084 PQ + 抖动编码写回交换链 BackBuffer。
   - **彻底删除**：`RasterPassPlan::ReplayOverlay`、`RasterPassPlan::RetargetViewModel`、`OverlayBlend` 枚举、`ImmediateDraw::Clone`、`wire::Pass.Depth & 2` 暗位以及 `CommandTape` 中所有对 `UrpSceneColor` 的跨层感知代码。

---

## 9. 自底向上分阶段实施切片（Phased Execution Slices）

为保证工程每一步都可独立编译、独立运行测试并快速定位回归，严禁跨层大爆炸提交，严格按以下 **6 个原子切片** 顺序推进：

```mermaid
flowchart LR
    S1["Slice 1\nRadRay 5ecb1730 + DXC 4\nC++ 反射真源 & FrameAndPasses"] --> S2["Slice 2\nLCSP v3 PixelLocalVariant\nlc_pass_layout & 通用 TiledPass"]
    S2 --> S3["Slice 3\n统一 space0 PerView\n.shader.json state/srgb & KernelPass"]
    S3 --> S4["Slice 4\n直连 RDGBuilder 世界架构\nVanilla 原生 5-Stage Memoryless OIT"]
    S4 --> S5["Slice 5\nViewModel 收编 + HDR 单次 UiTarget\n单实例驻留 & 进度条免重启热切换"]
    S5 --> S6["Slice 6\n零 GLSL 兼容 UrpWorldRenderer\n全几何域 PerView + 视口缩放 + HDR OIT"]
```

### Slice 1：升级 RadRay `5ecb1730`、DXC `1.10.2611.radray.4` 与 C++ 反射真源
- **核心改动**：
  1. 更新 `native/radray.lock.json` 至 `5ecb1730b1a657a9dc550e7525de65b297a1974a`，准备本地 `radray_dxc` `1.10.2611.radray.4` SDK；补齐 `tools/native.py` 与 `NativeShaderPack.java` 的 `core/pixel_local.hlsli` 打包与运行时释放；
  2. 完成 `TextureSyncState` / `BufferSyncState`、`GpuTexture::GetSubmittedStates()` 与 **`plan.Submit(slot.GetQueue())`** 迁移；
  3. `LC_ABI_VERSION` 升至 `47u`：`lc_abi_info` 导出 `shader_toolchain`，实现 `lc_inspect_shader_pack`、`lc_query_shader_interface` 以及 `luciora_shader_pack --inspect-json`；
  4. 删除 `NativeShaderPack.TOOLCHAIN_IDENTITY`、删除 `SrpShaderInterface.java` 的手写二进制解析器、删除 `tools/shader_pack.py` 的 `TOOLCHAIN` 与 `family_interfaces` 二进制解析器；
  5. `ModularFramePipeline` 接入 `RDGGpuProfilingMode::FrameAndPasses`，删除 `immediate_pass.cpp` 硬编码 `"VanillaOpaquePass" / "VanillaOit*"` 行内时间戳与 `FrameTimestamps::BeginWorldZone / EndWorldZone`。
- **切片出口准则**：全工程在 RadRay `5ecb1730` + DXC 4 下编译通过，`tools/tests/test_srp_shader_pack.py`、CTest 与既有 Java Native 桥接测试在 D3D12 与 Vulkan 下通过。

### Slice 2：LCSP v3 双变体 `PixelLocalVariant` 与 RenderPearl 通用 `TiledPass` 透传
- **核心改动**：
  1. 升级 LCSP 容器至 v3（`PassRow` 增加 `PixelLocalFamilyIndex`），`ShaderPackCompiler` 支持 `RR_NATIVE_PIXEL_LOCAL=1` 自动配对编译 SPIR-V `PixelLocalFamily`；
  2. C ABI 落地 `lc_pass_layout`（`lc_create_pass_layout / lc_destroy_pass_layout`）与 `lc_pipeline_desc` 的 `(pass_layout, subpass_index, pixel_local_words)`；
  3. `SpirvPipelineTransformer` 与 `GlslTranslator` 落地未降级 `SubpassData` SPIR-V（`ImportSpirv`）+ `InputAttachments.lower` 双轨产物；
  4. `LucioraRenderPass` 与 `CommandTape` 落地拓扑分流：单阶段无 Input 维持 `AddRasterPass`（保留 UI 自动合并），多 Subpass / InputAttachment 录制 `BeginTiledPass / NextTiledStage / EndTiledPass` → `RDGBuilder::AddTiledPass` + `ctx.ResolvePixelLocal(slot)`。
- **切片出口准则**：`NativeSubpassTest` 在 Vulkan 后端验证真正走入单 `VkRenderPass2` 多 Subpass + `VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT`（零 Validation Error），在 D3D12 后端自动降级为多光栅 Pass 且像素读回完全一致。

### Slice 3：统一 `space0 PerView`、数据驱动 `.shader.json`（`state` + `srgbTextures`）与 `KernelPass`
- **核心改动**：
  1. 扩充 `native/shaders/common/per_view.hlsli`，清退 `native/shaders/terrain/frame.hlsli` 的 `(b0, space0)` 占用（`AtlasSize` 迁入 `space2`），落地 `WorldViewGlobals` 紧凑反射自动注入；
  2. 物化 `.shader.json` 中的 `"state"`（按 `lightMode` + 目标 `AttachmentSignature` 派生 `0 / 1 / N` 颜色附件 PSO，解除 `ImmediatePipeline::Accepts` 单颜色附件锁）与 `"srgbTextures"`（彻底删除 `world_color.cpp` 与 `immediate_draw.cpp` 中的硬编码贴图名字符串白名单）；
  3. 新增 1:1 配对的 `kernel_pass.{h,cpp}`，覆盖全屏光栅、Tiled 全屏 Stage 与 Compute Pass。
- **切片出口准则**：内置地形与实体在统一 `PerView` 下无寄存器冲突，0 附件（纯深度）与 MRT 多附件材质 Pass 单元测试在双后端跑通。

### Slice 4：世界管线直连 `radray::RDGBuilder` 与 `VanillaWorldRenderer` 原生 `Memoryless` Tiled OIT
- **核心改动**：
  1. 拆分 `TapeCompiler` 的 `CompiledWorldInput` 数据校验分桶与 `SetupGraph` 期的 `WorldRenderer::RecordWorld(radray::RDGBuilder&, ...)`，彻底删除 `WorldRenderPlan`、`WorldPassBuilder`、`FrameBlackboard`；
  2. 瘦身 `lc_world_frame_desc`：删除 `lc_world_helpers`、`LC_TEXTURE_FRAME_LOCAL`、`WorldFrameTarget.java` 与全部内部附件 ABI 槽位，外部仅保留 `color`、`depth`、`entity_outline`；
  3. 实现内置 HLSL 版 `blit_depth_bounds`、`oit_depth_bounds_cull`、`oit_composite`、`integrate_depth`（基于 `<core/pixel_local.hlsli>` `RR_PIXEL_LOCAL` 与 `KernelPass`）；
  4. `VanillaWorldRenderer` 在 `RecordWorld` 内通过 `RDGBuilder::CreateTexture` 自建瞬态 `WaterMask`、`GizmoDepth` 以及 5 张 `PixelLocal | Memoryless` OIT 缓冲，通过单次 5-Stage `AddTiledPass("Vanilla.Oit", ...)` 完成原版 OIT 渲染（同时保留第三方 Mod 自定义半透明 GLSL 绘制在 Stage 0/2/3 内的完整兼容）；
  5. 同步改写 `NativeWorldOitTest`、`NativeWorldFrameGraphTest`、`NativeFullscreenVariantsTest`、`OffscreenOitWorld` 等旧测试（移除对内部 helper GLSL 替换和外部 OIT 中间纹理导出的断言，改为端到端验证 OIT 最终合成像素、船体水遮罩裁剪与 Mod 自定义半透明绘制）。
- **切片出口准则**：`luciora:vanilla` 在 D3D12 与 Vulkan（开启 RHI Validation）下通过全部世界与 OIT 集成测试及原版视觉对齐测试。

### Slice 5：`ViewModel` 收编、HDR `UiTarget` 单次绘制分层与进度条免重启管线热切换
- **核心改动**：
  1. Java 将 `GameRenderer.renderItemInHand` 收编进 `ExecuteWorld` 的 `ViewModel` 阶段（携带独立 `view_model_projection`），删除 `wire::Pass.Depth & 2` 与 `RasterPassPlan::RetargetViewModel`；
  2. HDR 显示激活时，Java 将 `Gui` 渲染单次重定向至透明 `UiTarget`（含内置反色准星采样 SDR 参考图与暗角衰减），会话级 `OutputPass` 统一合成 `SceneColor + UiTarget`，彻底删除 `RasterPassPlan::ReplayOverlay`、`OverlayBlend`、`ImmediateDraw::Clone` 与 `CommandTape` 上的 `UrpSceneColor* pending`；
  3. 落地 `WorldRendererRegistry` 单实例按需驻留 + `FrameSlot` 延迟退役 + `lc_configure_world_renderer`（`yyjson` 解析）；
  4. 升级 `VideoSettingsMixin` 与 `LucioraGpuDevice`：移除管线切换重启限制，拉起 Minecraft 原生 `LoadingOverlay` 进度条完成异步着色器准备与免重启原子热切换。
- **切片出口准则**：SDR 与 HDR（scRGB / HDR10）下手部、准星、暗角、GUI 半透明混合、F2 截图以及游戏内视频设置反复热切换 `Vanilla ↔ URP` 均零闪烁、零泄漏、零 Validation Error。

### Slice 6：零 GLSL 包袱的 `UrpWorldRenderer` 全几何域 `PerView`、视口缩放与线性 HDR OIT
- **核心改动**：
  1. 彻底删除 `kLinearWorld = 1 << 31`、`GlslTranslator` 的 `linear / linearResident` 变体与 `decodeDisplayOutput()`、`ImmediatePipeline::LinearWorldProgram()`；
  2. 为 `luciora:urp` 补齐内置地形、实体、方块实体、粒子、天空、云、天气与 `ViewModel` 的原生 SRP HLSL Pass（`luciora:urp_*`，全员读取 `space0 PerView` + `.shader.json` 显式 `"srgbTextures"`，无 URP Pass 的未知自定义 GLSL 绘制直接跳过）；
  3. 在 `UrpWorldRenderer` 中完整跑通 `renderScale`（`RenderSize` 瞬态 `RGBA16F SceneColor + D32F SceneDepth` 与视口/Scissor 比例映射）、线性 HDR 5-Stage `AddTiledPass` `Memoryless` OIT、`ViewModel` 线性 HDR 合流以及 `UrpTonemap` 输出。
- **切片出口准则**：`luciora:urp` 在 `renderScale = 1.0` 与 `renderScale = 0.67`、Classic 与 Tiled OIT、SDR 与 HDR 显示模式下双后端零 Validation Error，运行时 GLSL 编译产物数量确认为单轨减半。

---

## 10. 硬规则合规清单与验证门禁（Verification Gates）

### 10.1 `AGENTS.md` 硬规则逐项自检约束
- **平台隔离**：所有新增 Native 代码统一通过 `<radray/platform.h>` 判断平台，公共头零 Windows SDK 泄漏，不新增散落平台分支。
- **物理源码集与包单向分层**：基准测试与视觉门禁仅限 `src/harness`（绝不混入 `src/main` 或 `src/client`）；`dev.luciora.diagnostics` 零上层依赖，`dev.luciora.bridge` 零 `client / harness / net.minecraft.*` 依赖；Java 严禁通配符导入，核心 Mixin 严格归位 `dev.luciora.client.mixin.{option,backend,terrain,world}`。
- **Native C++ 规范**：所有新增类保持 `.h` 与 `.cpp` 同名 1:1 配对，非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`；可失败创建一律采用 `static Create(...)` + 局部 RAII（严禁二段式 `Init`）；严禁 `using namespace`，显式使用 `radray::` 导出容器与智能指针（无导出项如 `std::span`、`std::string_view`、`std::pmr` 使用 `std::`）。
- **生成产物与离线构建**：LCSP v3 `.lcsp` 仅在 `build/` 或测试临时目录按需生成，绝不提交入 Git；依赖恢复与构建严禁自动联网下载；发布包严禁开启 `-Pluciora.build.profiler=true`。

### 10.2 全量收官验证门禁（当前状态：全部待实施后执行）
1. **格式与静态检查门禁**（待执行）：
   - Native C++ 格式化与静态分析：`.clang-format` 零差异、`.clang-tidy` 零告警；
   - Java 静态规范：Gradle `checkstyleMain`、`checkstyleClient`、`checkstyleHarness`、`checkstyleTest`（`config/checkstyle/`）零违规；
   - 打包完整性校验：`python tools/native.py verify` 通过 ABI 47 导出表、依赖白名单、许可证与 `.lcsp` 校验。
2. **离线工具与 Native CTest 门禁**（待执行）：
   - `python -m unittest discover -s tools/tests`（覆盖 `--inspect-json`、LCSP v3 双 Family 打包与 `srp-programs.json` 目录一致性）；
   - Native `test_luciora_terrain` CTest 全通过。
3. **双后端 RHI Validation GPU 集成测试门禁**（待执行）：
   - 开启 `-Dluciora.rhi.validation=true`，在 Windows **D3D12** 与 **Vulkan**（以及 Linux **Vulkan**）上完整跑通 `nativeTestDebug`，重点覆盖：
     - `NativeSubpassTest`（Vulkan 真多 Subpass + `PixelLocalVariant`，D3D12 自动多 Pass 降级）；
     - 新版 `NativeWorldOitTest`（5 阶段 `Memoryless` Tiled OIT、水遮罩裁剪、`luciora:vanilla` Mod GLSL OIT 兼容）；
     - `NativeWorldPipelineTest`（`Vanilla ↔ URP` 动态切换、JSON 配置注入、`ViewModel` 深度隔离、HDR `UiTarget` 单次分层合成）。
4. **视觉验证与原地同存档 Benchmark 门禁**（待执行）：
   - 运行 `src/harness` 视觉对比门禁，确认 `luciora:vanilla` 原版像素复现无退化、`luciora:urp` 全场景与第一人称手部在 SDR/HDR 及缩放视口下无几何错位或色彩断层；
   - 严格遵循 `AGENTS.md` 原地同存档规则（**严禁复制地图**，每场预热前通过预设 `commands` 固定天气与昼夜），在相同存档上对比重构前后 Vulkan / D3D12 的 OIT 帧耗时、显存峰值（验证 `Memoryless` 省去的 OIT 瞬态带宽/显存）与 GUI 批次 CPU/GPU 开销（验证消除 `ReplayOverlay` 双倍绘制后的收益）。
