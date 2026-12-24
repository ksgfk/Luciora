> - 适用: 执行或评审基于 ABI 27 工程基线重拟并经源码审校修订的 Raynium C++ SRP 渲染管线基座、随包 DXC 双轨着色器系统（纯 HLSL `.rnsp` v2 + 原版资源包/Mod `RenderPipeline` 兼容）及首期 `VanillaRenderer` 实施计划
> - 权威: 经用户授权保存并按同日源码审校修订的架构设计与实施计划，替代 [2026-11-24 旧版 SRP 计划](2026-11-24-cpp-srp-and-hlsl-shader-system-plan.md) 中已失效的工程前提与外部管线策略，不构成当前已实现契约；当前实现见 [架构地图](../../architecture/overview.md)、[Shader pack](../../architecture/shader-pack.md)、[Native runtime](../../architecture/native-runtime.md)、[互操作与加载](../../architecture/interop.md) 与 [Minecraft 接入](../../architecture/minecraft-integration.md)
> - 锚点: `native/radray.lock.json`, `native/CMakeLists.txt`, `native/include/raynium/bridge.h`, `native/src/bridge.cpp`, `native/include/raynium/renderer_frontend.h`, `native/include/raynium/modular_frame_pipeline.h`, `native/include/raynium/command_tape.h`, `native/include/raynium/immediate_pass.h`, `native/include/raynium/immediate_draw.h`, `native/include/raynium/terrain_feature.h`, `native/include/raynium/world_features.h`, `native/include/raynium/shader_pack.h`, `tools/native.py`, `src/client/java/dev/raynium/bridge/NativeBindings.java`, `src/client/java/dev/raynium/bridge/NativeLibraryLocator.java`, `src/client/java/dev/raynium/client/config/RayniumConfig.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuDevice.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java`, `src/client/java/dev/raynium/client/renderpearl/CommandTape.java`, `src/client/java/dev/raynium/client/mixin/terrain/LevelTerrainHookMixin.java`, `src/client/java/dev/raynium/client/mixin/terrain/TerrainAnchorMixin.java`, `src/client/java/dev/raynium/client/mixin/world/LevelWorldFeatureScopeMixin.java`

# C++ SRP 渲染管线基座、随包 DXC 双轨着色器系统与原版/Mod 管线兼容实施计划

- 原记录日期：2026-11-28
- 修订基线（2026-11-28，含未提交工作树）。计划从 ABI 27 起步。ABI 28 工作树随包提供 Schema 2 清单与 DXC。两个同名包分处不同目录：`shaderpacks/default.rnsp` 是 v1 程序包，`raynium/shaders/default.rnsp` 是 v2 家族包，均以 `assets/raynium/` 为根。v2 包含上屏和实体阴影；其余原版程序继续使用 v1。松散 HLSL 与外部 GLSL 的磁盘缓存分别位于 `shader-cache/v3/` 和 `shader-cache/v2/`。[包格式与加载](../../architecture/shader-pack.md) · [外部 GLSL 缓存](../../../src/client/java/dev/raynium/client/renderpearl/ShaderProgramCache.java)
- 计划范围：在 RadRay 帧图上构建 C++ `VanillaRenderer`。默认资源使用离线编译的原版 HLSL，客户端资源包覆盖与 Mod 自定义 `RenderPipeline` 走兼容路径。首期覆盖驻留地形、三阶段 OIT、数据驱动 `PostChain` 及世界前后的外部 `FramePass`。`UniversalRenderer` 的阴影与 PBR/HDR Pass 留至二期。
- 来源：2026-11-28 会话架构访谈（`/grill-me`）、ABI 27 工作树与 `native/radray.lock.json` 锁定的 RadRay。下文 MC 类和方法按本项目 Fabric 环境生成的 26.3 客户端源码核对。[Minecraft 源码生成入口](../../guide/dev-environment.md)
- M1 验证进度（双后端均指 D3D12 与 Vulkan）：隔离 JVM 从发行 JAR 提取原生载荷和上屏包，从独立 ZIP 读取松散 HLSL 与两层 include，覆盖冷编译及下一进程命中缓存。双后端均已读回同批两套视图常量、同一家族两种变体的预期像素。提交前卸载包并关闭同名材质的两代句柄，旧、新、旧三个绘制依次读回红、蓝、红。另一个用例阻住 GPU 队列，在新批已提交时确认旧批 fence 尚未完成，放行后分别读回旧色与新色。依据为本机 `build/native/srp-m1-material-final.log` 及对应 Debug、Release 专项报告。完整里程碑条件见第 5.1 节。[材质与 D3D12 在途用例](../../../src/test/java/dev/raynium/bridge/NativeShaderResourcesTest.java) · [Vulkan 在途用例](../../../src/test/java/dev/raynium/bridge/VulkanSurfaceFaultTest.java)
- M2 的来源判定已接入。`vanilla-inputs.json` 列出 133 个静态字段、133 个着色器输入组合、87 份源码及头文件摘要和 5 条后处理链定义指纹。输入组合对应 132 个程序键，其中 4 个阴影键由 `srp-programs.json` 映射到 v2。双后端游戏探针检查了默认资源、逐字节相同的 ZIP 覆盖及还原时的管线身份、活跃 include 和后处理阶段来源。历史运行依据为本机 `build/native/srp-origins-post-game.log`。[原版输入索引](../../../src/client/resources/assets/raynium/shaderpacks/vanilla-inputs.json) · [游戏探针](../../../src/test/java/dev/raynium/client/renderpearl/ShaderOriginsGameProbe.java)
- M2 的实体阴影家族已有普通、深度范围、透射率、累积颜色四个 Pass，每个 Pass 都提供即时和 56 B 实例化变体。Debug、Release 的 `NativeWorldFeaturesTest` 在 D3D12 和 Vulkan 上读回了普通实例化阴影的预期 RGB。依据为本机 `build/native/srp-shadow-geometry.log`。三阶段 OIT 的附件像素、游戏内整组回退和连续重载仍按第 5.1 节验收。其余原版家族和外部 GLSL 的进程内转译仍属 M2。[阴影描述符](../../../native/shaders/vanilla/shadow.shader.json) · [双后端离屏用例](../../../src/test/java/dev/raynium/bridge/NativeWorldFeaturesTest.java)

---

## 0. 工程演进背景、旧计划失效点与用户确认决策

### 0.1 相对 2026-11-24 计划的工程变化与兼容目标

[2026-11-24 旧版 SRP 计划](2026-11-24-cpp-srp-and-hlsl-shader-system-plan.md) 以 ABI 22 为基线。下列前三项说明 ABI 27 的工程前提和 M1 已接入的部分，第四项说明本计划新增的产品目标。

1. **专用渲染线程与资产创建边界（ABI 23～27）**：
   ABI 27 基线的 `RendererFrontend::RegisterPipeline` 在前端线程直接调用 `ImmediatePipeline::Create`。前端持有两个 `BatchEnvelope`，`RenderChannel` 通过单槽 SPSC 邮箱向 `Raynium Render` 工作线程移交批次。v2 路径通过 `PendingResourceOps` 在批次边界移交资源包，工作线程负责创建资产，RDG `Prepare` 时取得布局和 PSO。旧即时管线的迁移列入 M2。[前端批次槽](../../../native/include/raynium/renderer_frontend.h) · [单槽邮箱](../../../native/src/render_channel.cpp)
2. **直连不透明句柄与 `FrameSlot` PMR 单遍平凡 `FrameTapePlan`（ABI 25～27）**：
   ABI 27 已清退旧版堆分配 `ImmediatePass`、双端资源哈希表和 `RayniumRenderPassBackend.Lease`。当前 [TapeCompiler](../../../native/include/raynium/command_tape.h) 使用 `FrameSlot::GetMemoryResource()` 单遍生成平凡可析构的 `FrameTapePlan` 与 `RasterPassPlan`。每个帧槽的单调缓冲初始容量为 **128 KiB**，耗尽后向上游申请内存。`ModularFramePipeline` 传入的 **8 MiB** 用于 RDG 上传页。两项容量分别计量。[FrameSlot](../../../external/RadRay/modules/runtime/include/radray/runtime/frame_slot.h) · [RenderGraphFramePipeline](../../../external/RadRay/modules/runtime/src/render_graph_pipeline.cpp) · [ModularFramePipeline](../../../native/src/modular_frame_pipeline.cpp)

   [ImmediateDraw](../../../native/include/raynium/immediate_draw.h) 原位借用 `BatchEnvelope` 内的 48 B 绑定记录与 Push Constant 字节。[RayniumRenderPassBackend.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java) 采用单实例复位直录。新 SRP 基座延续这一设计。
3. **模块物理隔离、严格配置与 C++ 工程规范（ABI 27）**：
   游戏内管线导出、基准和视觉采集驱动位于 `src/harness`，Java 测试位于 `src/test`，生产 `src/client` 不包含这些驱动；`<gameDir>/config/raynium.json` 由 [RayniumConfig.java](../../../src/client/java/dev/raynium/client/config/RayniumConfig.java) 纯 Gson 严格校验；核心 Mixin 按 `{backend,terrain,world}` 分包；C++ 按规范配对 `.h`/`.cpp`（纯模板、协议头例外），使用`rn_*` 薄纯数据 `struct`、禁用 `using namespace` 与禁用二段式 `Init`。
4. **核心产品目标升级：全面兼容客户端资源包与第三方 Mod 自定义管线**：
   旧计划剥离 `ModelViewStack` 主相机旋转、放弃外部 GLSL 并把轮廓后处理写死在 C++，与此次确定的兼容目标冲突。MC 26.3 的 `ShaderManager` 从客户端资源管理器读取 `assets/<namespace>/shaders/` 和 `post_effect/`。服务端数据包可改变同步到客户端的世界状态，着色器和后处理链仍由客户端资源包解析。

### 0.2 用户明确确认的九项全局架构决策

以下九项是原访谈记录归于用户确认的目标。下文的类名、文件布局、阶段拆分和验收用例是落实这些目标的设计。

1. **内置 HLSL 与外部 GLSL 的职责划分**：**全量原版内置纯 HLSL（`.rnsp` v2）+ 外部 GLSL 运行时兼容兜底**。M2 将把所有原版管线（世界、地形、实体/粒子/阴影及其实例化伴生变体、天空环境、OIT、`PostChain` 全部内置阶段、GUI、上屏）的着色器用手写 HLSL 2021 离线编译进 `default.rnsp`，使默认资源启动时无需运行 shaderc、SPIRV-Cross 或 DXC。来源判定和编译输入匹配分别决定快轨资格与产物复用，规则见第 1.4 节。
2. **运行时编译工具链与分发策略**：**随包分发锁定的 RadRay `dxcompiler.dll`**。发行包提供主库和 `dxcompiler.dll`。第 1.1 节按实际分发文件验证双目标编译。M2 将复用 MC 26.3 自带的 `lwjgl-shaderc` + `lwjgl-spvc`（SPIRV-Cross）在进程内将外部 GLSL 编译并反射转译为 HLSL SM 6.0，再交由 C++ `radray::shader::Client` 调用随包 DXC 统一编译为 SM 6.x DXIL / SPIR-V 并走同一套 `ShaderAsset` 家族反射，结果落盘缓存；移除客户端运行时对外部 Python / `glslangValidator` / `spirv-cross` CLI 的依赖，并移除 `-Draynium.shader.tools-dir`。
3. **伴生编译器的 CRT 与分发**。主库 `rayniumruntime.dll` 使用静态 CRT（Debug `/MTd`、Release `/MT`）与静态 `mimalloc`。M1 通过 Schema 2 清单和 ABI 28 把已校验的 `dxcompiler.dll` 绝对路径交给 native。编译器按需加载，其动态 CRT 导入单独分类，并在支持的 Windows x64 游戏 JVM 上验证首次编译。分发物收录 DXC 许可证及第三方声明。
4. **驻留地形与快轨的覆盖兼容策略**：**在 `VanillaRenderer` 下支持符合契约的 `core/terrain` 覆盖与快轨自动回退**。实体/粒子/阴影遇资源包覆盖或 Mod 自定义管线时自动关闭实例化快轨、保序回退原版即时顶点绘制；驻留地形针对符合 MC 26.3 `MULTIDRAW_TERRAIN_SNIPPET` 契约的资源包 `core/terrain` 覆盖，补齐标准 `Globals`/`Fog`/`Projection`/`TerrainUniform` UBO 与 `ChunkVisibility` 淡入适配，对覆盖变体按第 1.3 节保守提交面组，以复用 `TerrainResidency` 28 B 几何池（在启用 `MULTIDRAW_TERRAIN` 的配置下编译失败或接口不兼容时，告警一次并回退内置纯 HLSL 地形）。
5. **`VanillaRenderer` 与 `UniversalRenderer`（URP）的管线隔离边界**。原版对象保留所属家族已声明的 `raynium:urp_*` 实现。资源包覆盖该对象的 GLSL 时，`VanillaRenderer` 在世界内选 `raynium:vanilla_compat`，世界外即时绘制选 `raynium:immediate`；测试 URP 世界只选该对象声明的内置 URP Pass，缺少所请求模式时跳过绘制。第三方 GLSL 管线即使复用原版字节，也只取得兼容与即时模式，URP 世界在查询 PSO 前跳过。原生 HLSL 扩展可按描述符显式提供自己的 `urp_*`。来源判定与动态 `PostChain` 阶段见第 1.4 节。
6. **世界控制流、`PostChain` 与 Mod `FramePass` 协同**。主世界几何（`clear + sky + main`）与 OIT 由 C++ `ScriptableRenderer` 编排。`entity_outline` 等后处理保留 MC `PostChain`，按请求的资源 ID 解析链定义。`VanillaRenderer` 保留世界前后外部 `FramePass` 的拓扑顺序。同一提交批次的命令进入同一张 RDG，外部回调显式提交时保留批次边界。`clear/sky/main` 作为一个世界节点执行。
7. **原生 HLSL 生态扩展形式**：**预编译 `.rnsp` v2 + 支持松散 `.shader.json` / `.hlsl` 运行时编译缓存**。内置资产离线编译进 `default.rnsp`；同时利用随包 `dxcompiler.dll`，允许附属 Mod 或高级资源包既可挂载预编译扩展 `.rnsp` v2，也可直接提供原生 `.shader.json` + `.hlsl` 由运行期编译并写入本地缓存。
8. **首期 SRP 扩展接口层级**：**首期落地 C++ 参数化 Pass 原语 + 精简 Java 注册 API + `raynium.json` 管线选择项**；纯资源包 JSON 声明式编排自定义管线拓扑留待二期与 `UniversalRenderer` 一并定型。
9. **分期路线**：**首期聚焦 C++ SRP 基座 + 随包 DXC 双轨着色器系统 + 完整 `VanillaRenderer`（含资源包/Mod 兼容与管线切换配置口）**，并在原生与集成测试中通过最小非原版测试管线验证 `LightMode` 严格隔离；二期平行建设 `UniversalRenderer` 具体阴影与 PBR/HDR Pass。

> 第 1～5 节是上述决策的实施设计。C++ 可失败构造遵循 `static Create(...)` 和局部 RAII，优先使用 `radray/types.h` 导出类型并显式写 `radray::`。C ABI 保持 `rn_*` 薄结构和 `RN_STATUS_OK` / `RN_STATUS_FAILED` 两种状态。[编码与工程规范](../../guide/conventions.md)

---

## 1. 支柱一（`P1`）：随包 DXC 载荷与双轨统一着色器系统

### 1.1 `native-manifest.json` Schema 2、`rn_env_desc` ABI 演进与伴生 DXC 懒加载

为在不污染宿主进程全局 DLL 搜索顺序的前提下随包提供锁定的 RadRay DXC：

1. **Stage 与 Manifest 扩展（`schemaVersion = 2`）**：
   - ABI 27 的 Schema 1 只收录主库。Schema 2 的 `files[0]` 仍是 `rayniumruntime.dll`，`companions` 收录从 `RADRAY_DXC_ROOT/bin/` 复制的 `dxcompiler.dll`。两项都记录相对路径、大小与 SHA-256。分发验收在没有单独放置 `dxil.dll` 的快照上实际编译 DXIL 和 SPIR-V。
   - `dumpbin /dependents` 对主库和伴生库分别检查。主库要求静态 CRT。编译器额外放行 `VCRUNTIME140.dll`、`VCRUNTIME140_1.dll`、`MSVCP140.dll` 和 `api-ms-win-crt-*`，其余导入按系统库清单分类。[打包依赖检查](../../../tools/native.py)
   - DXC 的 `LICENSE.TXT`、`ThirdPartyNotices.txt` 在 stage 中位于 `licenses/radray_dxc/`，在发行 JAR 中位于 `META-INF/licenses/raynium-native/radray_dxc/`。
2. **C ABI 版本递增与按需懒加载寿命**：
   - Windows x64 的 `rn_env_desc` 从 12 B 扩至 24 B。原三个 32 位字段占偏移 0～11，UTF-8 路径指针位于偏移 16，按 8 B 对齐。Java 传入的字符串只借用至 `rn_init_env` 返回。[C ABI](../../../native/include/raynium/bridge.h) · [native 布局断言](../../../native/src/bridge.cpp) · [Java 环境初始化](../../../src/client/java/dev/raynium/bridge/NativeEnvironment.java)
   - `NativeLibraryLocator` 在 `.raynium/natives/windows-x86_64/<manifest-sha256>/` 持锁提取并校验两项载荷。`NativeLibrary` 用 `SymbolLookup.libraryLookup` 加载主库。`rn_init_env` 复制同一快照中编译器的绝对路径，供环境存续期间使用。[快照提取](../../../src/client/java/dev/raynium/bridge/NativeLibraryLocator.java) · [主库加载](../../../src/client/java/dev/raynium/bridge/NativeLibrary.java)
   - 内置包和 v3 缓存命中的目标路径仍有快照校验和资产读取开销，Raynium 在这两条路径上无需加载 DXC。未命中时 `LazyShaderCompiler` 用绝对路径构造 `radray::shader::Client`。销毁环境先等待在途编译结束，再释放本环境持有的模块引用。用例在隔离进程中按完整路径观察模块寿命。[编译器加载](../../../native/src/lazy_shader_compiler.cpp)

### 1.2 全量原版纯 HLSL 2021 源码分层与 `.rnsp` v2 容器

下列目录树列出 M2 的目标布局。当前离线构建已把 `ui/output.shader.json` 与 `vanilla/shadow.shader.json` 合入 v2 `default.rnsp`，并从包内双目标反射生成阴影映射 `srp-programs.json`。后续家族沿用同一包；待剩余程序及其调用方迁移后，再移除 v1 默认包。离线构建可引用锁定的 `external/RadRay/shaderlib` 头文件。松散 HLSL 在游戏内的头文件搜索规则见第 1.3 节。[离线构建](../../../tools/compile_shader_pack.py) · [原版管线映射](../../../tools/vanilla_srp.py) · [发行包校验](../../../tools/native.py)

**首次启动与重载。** 游戏创建设备时已把内置 v2 包交给 renderer，并为阴影家族登记材质句柄。MC 26.3 的 `ShaderManager.reload` 在等待重载屏障前完成必需与可选管线的 `finishCompile`。`ShaderPackReloader` 在屏障后、`Client.SHADERS` 之后替换包组。当前 `RayniumPrograms` 持有启动时登记的阴影句柄，按名上屏则查询该批挂载的包组。M2 还需让新编译的管线取得同轮资源准备结果与材质版本，旧批保留原版本。`finishCompile` 不能等待屏障后的替换。每轮有效包组内只允许一个 `raynium:output`。[设备创建](../../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuBackend.java) · [材质注册](../../../src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java) · [重载顺序](../../../src/client/java/dev/raynium/client/renderpearl/ShaderPackReloader.java) · [MC 源码入口](../../guide/dev-environment.md#阅读-minecraft-源码)

```text
native/shaders/
  common/
    per_view.hlsli            # Group 0 (space0 / set 0) 视图常量（含 ViewRotation / InvViewRotation / Proj）与光照图契约
    geometry_domain.hlsli     # 即时单流 / 28B 区块+16B 实例 / 24B 刚体+80B 实例 / 56B 粒子 / 56B 阴影统一解码
    fog.hlsli                 # 原版球面/柱面双距离雾与区块淡入公共函数
  vanilla/
    terrain.shader.json       # LightMode: vanilla_forward, oit_bounds, oit_transmittance, oit_accumulate, wireframe
    terrain_forward.hlsl
    terrain_oit.hlsl
    entity.shader.json        # 覆盖 core/entity, item, armor, glint, energy_swirl, beacon, breeze_wind 等变体 + 刚体实例化
    entity_forward.hlsl
    entity_oit.hlsl
    particle.shader.json      # 即时粒子 + 56B 四元数实例化粒子（含经典透明与 OIT 阶段）
    particle_forward.hlsl
    particle_oit.hlsl
    shadow.shader.json        # 实体圆形阴影片（即时 + 56B 实例化，正式补齐默认包变体以激活 ShadowFastTrack）
    shadow.hlsl
    sky_environment.shader.json # 天空、日月星辰、霞光、云层（含 CloudFaces 纹素缓冲与 OIT）、雨雪、世界边界、末地传送门
    primitive.shader.json     # 通用位置颜色/纹理、线条、方块选中框、实体轮廓掩码、SeeThrough、AlwaysOnTop、IntegrateDepth
    oit_fullscreen.shader.json  # 深度 blit、bounds blit / 裁剪与 OIT 合成的原版全屏管线
  post/
    post_effects.shader.json  # post/ 下 1 个 VS 与 8 个 FS，按 5 条内置链实际引用的 VS/FS 配对编译，含 core/screenquad VS
  ui/
    gui.shader.json           # GUI 元素、普通/阴影/透视位图与灰度字体、Lightmap 生成、图集动画插值、画中画与全景图
    output.shader.json        # 交换链最终上屏（行翻转与色彩输出）
```

**`.rnsp` v2 定长包头（80 B，版本字段为 2）**
- 包采用小端编码，上限 64 MiB。六段均非空，起始偏移按 8 B 对齐，区间位于包头之后且互不重叠。
  - `0..3`：ASCII 魔数 `"RNSP"`；`4..7`：`version = 2`；`8..11`：`totalBytes`；`12..15`：覆盖整包的 IEEE `wholePackCrc32`（计算时 `12..15` 置零）；
  - `16..23` 为 `toolchainIdentity`，须匹配 `radray::shader::kShaderToolchainIdentity`。`24..27` 为 `flags`，`28..31` 为 `reserved`，本版均为零。
  - `32..79` 依次存放 `StringPool`、`ShaderRecords`、`PassRecords`、`FamilyRecords`、`BytecodePool`、`StageBindingRecords` 的六对 `(uint32 offset, uint32 byteLength)`，均为相对包首的偏移和段字节数。Shader 记录引用默认标签和 Pass 切片，Pass 引用 `lightMode`、状态、家族及关键词掩码，家族保存 `WriteShaderFamilyLayoutBinary` 产物。
  - 对 `CompileTargetLane::Stages` 的每个阶段原始字节计算 `XXH3_128bits`，以 `(target, digest)` 去重，命中时比较完整字节。阶段绑定记录 `(familyIndex, variantIndex, stage, entryNameOffset, bytecodeIndex)`，目标取自所指字节码。读包时校验字节码的目标标记与摘要，并核对每个家族变体、每个目标的阶段绑定集合是否与包内反射记录的阶段掩码一致。[C++ 编解码](../../../native/src/srp_shader_pack.cpp) · [Python 编解码](../../../tools/srp_shader_pack.py)
- **按更新频率组织资源**。以下是 M2 的绑定约定。参数集按目标变体反射出的 `(GroupSlot, BindingId)` 填写。逻辑绑定号取自家族布局，纹理和采样器分别查找，录制端不能由寄存器编号推算。[家族反射](../../../external/RadRay/modules/shader/src/shader_reflector.cpp) · [现有 Blit 绑定](../../../native/src/data_driven_blit_pass.cpp)
  - `Group 0`（`PerView`）由当前世界 `ViewContext` 提供。仅在同一 `FrameSlot` 的同一次使用、同一视图和相同绑定内容内，才可按目标 `BindingGroupLayout*` 复用参数集。切换视图或改变缓冲切片时重新取集。世界外即时 Pass 沿用实际绘制绑定。
  - `Group 1`（`space1` / `set 1`，`PerPass`）：RDG Pass 级瞬态纹理/缓冲（如 OIT 的 `DepthBounds`、`Transmittance0/1`、`Accumulation` 及未来 URP 阴影图/GBuffer）；
  - `Group 2`（`space2` / `set 2`，`PerMaterial`）：材质纹理、动态采样器、纹素缓冲（如 `CloudFaces`）以及逐绘制 UBO 切片（如 `DynamicTransforms`、`Projection`、`Fog`、`Globals`、`PostChain` 配置 UBO）；
  - `PerDraw` 包含内联 Push Constants、实例化 `Stream 1` 及 DXIL 兼容 VS 按需使用的 `DrawBases`。v1 的用户 Push Constants 占 `b0, space2`，`DrawBases` 占 `b0, space3`，后者另映射至逻辑组 2。M2 将 `space2` 用于材质资源，包装器生成 HLSL 时须先为材质 UBO、用户根常量与 `DrawBases` 分配互不冲突的位置。录制端再按反射区分参数集、根常量和顶点流，仅给使用 `DrawBases` 的目标变体提供起点。间接绘制逐条从 GPU 参数缓冲取值。[v1 包装代码](../../../tools/convert_vanilla_shaders.py) · [v1 布局映射](../../../native/src/render_program.cpp)

### 1.3 运行时双输入编译管线与精确缓存身份（`.raynium/shader-cache/v3/`）

目标是让外部 GLSL 与松散 HLSL 在缓存未命中时均经 `rn_compile_shader_pack` 生成 v2 包，并原子发布至 `<gameDir>/.raynium/shader-cache/v3/`。修订时只有轨道 B 已接到此目录。Java 读预编译包或缓存时检查包长、包头身份和整包 CRC；前端在 `rn_replace_shader_packs` 解码段表、家族和阶段绑定，工作线程随后创建当前后端的 GPU 资产。[Java 读包](../../../src/client/java/dev/raynium/bridge/NativeShaderPack.java) · [前端挂载](../../../native/src/renderer_frontend.cpp) · [C++ 读包](../../../native/src/srp_shader_pack.cpp)

两条轨道都以明确的字段边界编码编译输入，再求 SHA-256。公共输入包括包格式与绑定布局版本、`kShaderToolchainIdentity`、分发清单中的 `dxcompiler.dll` SHA-256、目标集合、着色器模型和实际 DXC 选项。查缓存时可以直接读取清单摘要，保持 DXC 懒加载。

1. **轨道 A 的 M2 目标是在进程内转译外部或被覆盖的 GLSL**。MC 26.3 的 `PostChainConfig` 从 `post_effect/*.json` 读取阶段的 VS/FS、输入、输出目标和 Uniform。`PostChain.createPass` 使用 `POST_PROCESSING_SNIPPET`、按输入和 Uniform 建立的绑定布局及 `ColorTargetState.DEFAULT` 构建管线。逐阶段匹配其实际 VS/FS，只有编译输入或活跃接口需要新产物时才转译。仅改变链的连接关系即可复用已有着色器。
   - **线程与等待**。`ShaderManager.compilePipelines` 把 CPU 编译交给 `taskExecutor`，在 `reloadExecutor` 调用 `Pending.finishCompile`。帧内 `PipelineCache.get(pipeline)` 未命中时，在调用线程对 `device.compilePipeline(...)` 的结果执行 `join().finishCompile()`，调用线程可能等待，编译本身不访问 GPU 设备。缓存命中重新使用包和接口数据。编译失败沿用 MC 对必需、可选及懒创建管线的处理。
   - **离线索引与缓存键。** 在公共输入上加入本轮 VS/FS 根源码及入口、实际读入的 include 内容、排序的 `ShaderDefines`、实际生效的 `RENDERPEARL_*` 宏、shaderc/SPIRV-Cross 版本和选项、转译器及包装器版本、适配模式和规范排序的 `(纹素缓冲名, GpuFormat)`。宏的有无也参与编码。为默认资源离线记录每种支持的宏组合实际读取的根文件和头文件摘要、家族变体和接口。启动时只需核对这些已知输入及管线声明，即可选择手写 HLSL 产物。对于索引以外的输入，由本轮 `ShaderSource` 解析依赖，按完整键查磁盘缓存，未命中才转译并生成 v2 包。缓存保存各目标阶段的活跃内建输入及 `DrawBases` 布局。
   - **转译流水线**：
     1. **GLSL → SPIR-V**：调用 MC 26.3 自带的 `org.lwjgl.util.shaderc.Shaderc`（配置 `#include` 解析器读取当前 `ShaderSource`，注入 `ShaderDefines` 与 `RENDERPEARL_*` 宏）在内存中生成 VS/FS SPIR-V；
     2. **反射与 HLSL SM 6.0 生成**。以 `SPVC_BACKEND_HLSL` 提取活跃输入，按阶段对齐 VS 输出和 FS 输入。常规 MC 逐绘制资源映射至 `Group 2`，OIT 阶段提供的纹理按第 4.1 节解析。DXIL 路径按实际活跃的 `gl_VertexIndex` / `gl_InstanceIndex` 分别补入 `firstVertex`（索引绘制用 `baseVertex`）和 `firstInstance`。直接绘制从命令取值，间接绘制逐条从实参缓冲取值。SPIR-V 路径使用原生索引语义。VS 的裁剪 Y 和 FS 的 `gl_FragCoord.w` 分别按目标处理。[现有转译器](../../../tools/convert_vanilla_shaders.py) · [直接与间接绘制的起点处理](../../../native/src/immediate_draw.cpp)
     3. **`core/terrain` 覆盖**。支持 MC 26.3 `MULTIDRAW_TERRAIN_SNIPPET`。`Stream 0` 为 28 B `DefaultVertexFormat.BLOCK`，含 `Position`、`Color`、`UV0`、`UV2`。`Stream 1` 提供 `ChunkPosition` 和 `ChunkVisibility`。包装器从 16 B `rn_instance` 的 `fade_start_ms` 还原可见度。`TerrainView` 按实际名称提供 `Globals`、`Fog`、`Projection`、`TerrainUniform` 和采样器 `Sampler0`、`Sampler2`。各阶段只绑定反射确认活跃的槽位。`TerrainUniform` 的名称来自 `BindGroupLayouts.TERRAIN_INFO` 和 `ChunkSectionsToRender` 的绑定调用。Raynium 的 Direct / Indirect 是 native 提交方式，两者都需适配这份实例输入。MC 26.3 的 `ChunkSectionsToRender.DrawIndirect` 使用 multidraw 管线，`DrawSeparate` 则使用非 multidraw 管线并逐 draw 绑定 `ChunkSection` UBO。对照覆盖效果时须指明参考端使用的着色器分支。

        对通过接口校验的覆盖，Solid/Cutout 提交可见区块中请求的全部有效面组，绕过基于原始朝向的 `Crossing.Capture` 和对应缓存。经典透明保留原版提交顺序，跳过使用原始投影包围盒的 `GroupDisjointClassicItems` 跨页重排。覆盖若读取 `gl_VertexIndex` 或 `gl_InstanceIndex`，适配器还需在顶点重排和跨页后重建原 draw 可见的编号。以 MC multidraw 为参考时，这包括顶点切片的 `baseVertex` 和该帧的 `sectionInfoDataIndex`。驻留页偏移和持久实例槽各有自己的编号。管线或包切换时重建相关绘制参数。在启用 `MULTIDRAW_TERRAIN` 的配置下编译失败或活跃接口不兼容时，告警一次并回退内置地形 HLSL。[地形面组、跨页重排与缓存](../../../native/src/terrain_residency.cpp) · [驻留网格与实例槽](../../architecture/terrain-rendering.md)
     4. **RadRay DXC 双目标编译**。`rn_compile_shader_pack` 通过 `LazyShaderCompiler` 取得编译客户端；`CompileShaderPack` 对源执行 `DiscoverSourceContract`，逐变体编译 DXIL / SPIR-V，再由 `ReflectShaderFamily` 生成家族布局并写出 v2 包。[HLSL 编译实现](../../../native/src/shader_pack_compiler.cpp)
2. **轨道 B：附属 Mod 与高级资源包松散 `.shader.json` + `.hlsl` 编译**：
   - 重载取 `assets/<namespace>/raynium/shaders/` 下每个逻辑路径的生效资源。同路径覆盖由资源管理器决定；不同路径的包若声明相同 shader ID，前端拒绝整组替换。当前实现支持字面量 `#include`。双引号路径先查当前文件目录，再查该命名空间的着色器根；尖括号路径从根查找，显式命名空间可引用其他包提供的头。根源和递归发现的头固定到本轮重载，编译时读同一份内容。[松散资源解析](../../../src/client/java/dev/raynium/client/renderpearl/ShaderPackResources.java)
   - 当前 v3 键逐项编码工具链身份、编译策略、清单中的 DXC 与主库摘要、描述符逻辑 ID 与全文，以及按逻辑 ID 排序的源文件 ID 和内容，再求 SHA-256。策略包含包与布局版本、目标和编译选项。字面量扫描会收集条件分支中的头，未激活分支也可能使缓存失效。未命中时，在独立临时目录中准备头文件并编译。发布遇到并发写入冲突时，仅在已发布文件与临时文件逐字节相同时接受已有结果。[缓存与快照](../../../src/client/java/dev/raynium/client/renderpearl/ShaderPackResources.java) · [原子发布](../../../src/client/java/dev/raynium/bridge/NativeShaderPack.java) · [缓存键用例](../../../src/test/java/dev/raynium/client/renderpearl/ShaderPackResourcesTest.java)

### 1.4 统一 `SrpShaderLibrary`、管线来源身份解耦与 `LightMode` 隔离

工作线程持有 `SrpShaderLibrary` 及其 `AssetManager`、`PipelineLayoutRegistry`、`PsoCache`、`MaterialTagTable`。选择分两步。先用 shader ID、`LightMode` 和 Pass 的 `keywordMask` 查找 Pass，同一 shader 中后两项的组合须唯一。再按家族变体名取得 `variantIndex`。参数化 Blit 用该索引读取活跃反射接口并设置 `GraphicsPsoKey::Variant`，找不到模式或变体时跳过绘制。上屏使用 `raynium:output` 的 `raynium:immediate`、掩码 0 和 `Default` 变体。已迁移的阴影管线以实际 `RenderPipeline` 的顶点布局、深度、剔除和混合状态构建 PSO。M3 将模式选择用于世界绘制。[材质查找](../../../native/src/srp_shader_library.cpp) · [参数化 Blit](../../../native/src/data_driven_blit_pass.cpp) · [上屏 Pass](../../../native/src/output_pass.cpp)

**来源身份决定可注册的 `LightMode`，编译输入与接口决定可共享的着色器家族。**
M2 已将来源判定接到 Java 即时路径，四项阴影程序可按 v2 目录注册。其他原版家族的迁移及 M3 的世界 Pass 选择仍待实施。

- **原版对象与源码。** `VanillaShaderInputs` 按离线列出的静态字段取对象引用，`OitPipelineSet` 逐阶段登记。`ShaderManagerMixin` 将生效根文件、include 和链 JSON 是否来自原版包的记录关联到本轮 `ShaderSource`。`RayniumPrograms.prepare` 核对候选程序的根文件和活跃 include 摘要。只有 `VANILLA`、带伴生程序且拓扑为 `QUADS` 的候选才尝试挂接快轨。逐字节相同的外部覆盖可复用命中的内置程序；原版对象归为 `OVERRIDDEN_VANILLA`。Mod 注册或懒创建的新对象归为 `CUSTOM`。[身份表与匹配](../../../src/client/java/dev/raynium/client/renderpearl/VanillaShaderInputs.java) · [重载来源](../../../src/client/java/dev/raynium/client/mixin/backend/ShaderManagerMixin.java) · [管线准备](../../../src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java)
- **动态后处理阶段。** `PostChainMixin` 在 `createPass` 构造管线后、首次请求编译前登记链 ID、本轮定义对象与阶段序号。原版阶段还须命中离线定义指纹，且该轮生效的链 JSON 来自原版。外部包即使逐字节复制 `minecraft:entity_outline`，新链的阶段也归为 `CUSTOM`。如果链仍是原版，仅它引用的活跃 GLSL 被覆盖，阶段归为 `OVERRIDDEN_VANILLA`。[阶段关联](../../../src/client/java/dev/raynium/client/mixin/backend/PostChainMixin.java) · [定义与来源核对](../../../src/client/java/dev/raynium/client/renderpearl/ShaderOrigins.java)
- **v2 的复用条件。** `default.rnsp` 复用还须命中第 1.3 节的完整输入，并通过活跃资源类型、纹素格式和顶点输入校验。现有 v1 路径遇到活跃纹素格式不符会拒绝该候选。M2 应在此继续选择或编译所需产物，例如 `CloudFaces` 的 `R8_SINT` 和 `R32_SINT` 分别需要匹配 `r8i` 与 `r32i` 的 SPIR-V 声明。PSO 的固定状态仍来自实际 `RenderPipeline` 对象。

下表是 M2～M3 的目标路由。每个对象仅登记家族实际提供的 Pass。OIT 先选取该阶段的管线对象，再按来源选择模式。动态后处理的阶段沿用发起该次绘制的即时路径。

| `RenderPipeline` 来源与源码状态 | 注册至 `MaterialArchetype` 的 `LightMode` 集合 | 实例化伴生原型 | `VanillaRenderer` 行为 | `UniversalRenderer`（URP）行为 |
| --- | --- | --- | --- | --- |
| **原版对象，源码未覆盖** | 按家族登记 `immediate`、`vanilla_forward`、对应的 `oit_*` 及已有的 `urp_*` | 对可实例化的几何按快轨准入条件挂接伴生变体 | 世界内选该阶段的内置 Pass，合格几何可走快轨 | 世界内仅选已声明的 `urp_*`，缺失时跳过。世界外可选 `immediate` |
| **原版对象，活跃 GLSL 被覆盖** | 保留家族已有的 `urp_*`，对覆盖程序登记 `vanilla_compat`、`immediate` | 受影响的实体、粒子或阴影组保序回退。地形见第 1.3 节 | 世界内选实际阶段的 `vanilla_compat`。无效的地形覆盖回退内置地形 | 世界内仅选已有的内置 `urp_*`，缺失时跳过。世界外可选覆盖的 `immediate` |
| **自定义 GLSL 对象**（Mod 管线、外部链定义生成的阶段） | 只授予适用的 `vanilla_compat`、`immediate`，完整输入匹配时可共享底层 `ShaderAsset` | 使用普通绘制 | 世界几何按阶段选 `vanilla_compat`。后处理和 GUI 选 `immediate` | 世界几何在查询 PSO 前跳过。世界外 GUI 选 `immediate` |
| **附属 Mod / 高级资源包原生 HLSL（`.rnsp` 或松散 `.hlsl`）** | 按 `.shader.json` 显式声明的 `lightMode` 注册（可含 `vanilla_*` 与 `urp_*`） | 按 `.shader.json` 关键词声明支持 | 匹配声明的 `vanilla_*` 或自定义 Feature `LightMode` | 匹配声明的 `urp_*` 或自定义 Feature `LightMode` |

---

## 2. 支柱二（`P2`）：零破坏双轨坐标系、三层场景输入与开放标签协议

### 2.1 兼容外部 GLSL 的双轨坐标系与跨 Pass 深度一致性契约

为消除旧计划剥离 `ModelViewStack` 主相机旋转对外部 GLSL 管线的破坏，同时严谨处理浮点精度：

1. **Java 侧完整保留原版 `ModelViewStack`**：
   `LevelRenderer.render` 照常执行 `modelViewStack.mul(cameraState.viewRotationMatrix)`。外部 GLSL 读取该次 draw 最终绑定的 `DynamicTransforms.ModelViewMat` 与 `Projection.ProjMat`，包括 Mod 显式替换的 UBO 切片。[原版默认绑定与接入边界](../../architecture/minecraft-integration.md)
2. **主相机、专用顶点路径与跨 Pass 深度比较**
   - 驻留地形按区块与相机的整数差加局部坐标、减相机小数偏移得到相机相对位置。刚体先以 80 B 实例中的姿态行变换本地顶点，粒子用四元数和缩放展开角点，阴影用原点与两条边重建四边形。各变体在重建原版 VS 的 `Position` 后应用对应视图与投影，保留该 draw 的变换顺序。[地形变换](../../../native/shaders/terrain_common.hlsli) · [实例输入基线](../../../tools/convert_vanilla_shaders.py)
   - 对于绑定了 `DynamicTransforms` 的 `IMMEDIATE` 即时回退网格：
      - 在 `VanillaRenderer` 中，普通即时 VS 按 `mul(ProjMat, mul(ModelViewMat, float4(pos, 1)))` 计算。使用默认世界投影时可从 `PerView` 取等价常量，显式重绑则使用该次 draw 的切片。专用 VS 保留自己的运算顺序，例如 `core/rendertype_lines.vsh` 先对端点应用 `VIEW_SCALE` 再投影，随后按屏幕尺寸、线宽与顶点编号展开。
     - 在未来 `UniversalRenderer`（`urp_*` 世界空间光照或光源阴影视角）中，才使用 `PerView.InvViewRotation = transpose(ViewRotation)` 将视图空间位置/法线变换回相机相对世界空间参与光照与阴影投影；
   - **深度一致性的验收范围**。同一后端上，复用同一内置 VS 字节码、输入和变换常量的 Pass 可比较逐位相同的裁剪空间深度。比较深度附件时，两趟还须使用相同深度格式、初值、视口、覆盖、样本和深度写入条件，并验证实际写入了几何。Mod 的 `OitPipelineSet` 可为各阶段选择不同 VS、参数或绘制项，逐阶段与原版同一阶段的结果对照。

### 2.2 三层场景输入与开放式 `MaterialTagTable` 过滤协议

1. **M3～M4 的三层世界输入设计**
   - **第 1 层（`rn_world_state`）**。从 `LevelRenderState` 与相机、天空、天气和边界子状态读取环境求值结果、相机整数块坐标与小数偏移、视图旋转及其逆、云层与线框选项。`Projection` 在 `GameRenderer.renderLevel` 将最终矩阵交给 `ProjectionMatrixBuffer.getBuffer` 时捕获，此时已叠加行走、受伤晃动以及传送门或反胃变换。另取 `LevelRenderer.render` 的 `fogColor` 入参供主颜色清屏。雾和光照取本帧实际绑定的世界雾及 `Lighting.Entry.LEVEL` 状态。`use_oit` 取 `GameRenderer.useImprovedTransparency()`，`has_water_mask` 取 `PreparedFrame.hasAnyWaterMask()`，云和轮廓沿用 `LevelRenderer` 的当帧判定，`consistent_depth_gizmos` 结合 `consistentDepthRequired` 入参与置顶 Gizmo 的存在性求值。[最终投影采集点](../../../src/client/java/dev/raynium/client/mixin/terrain/TerrainProjectionMixin.java)
   - **第 2 层（常驻几何与实例化图元）**：`TerrainResidency` 多视图驻留区块槽位池与 `StaticGeometryRegistry` + 相机相对世界实例流（刚体模型、四边形粒子、圆形实体阴影）；
   - **第 3 层（世界动态流与世界外命令）**。世界内动态网格（含即时回退、环境网格及 Mod `SubmitNode` 绘制）录入携带标签的 `WorldDynamicDraw`。世界外的光栅绘制进入 `RasterPassPlan`。`Lightmap`、图集动画、3D 手持物、后处理、GUI 及世界前后置外部 `FramePass` 发出的复制、上传、读回和光栅操作按各自类型进入同一 `FrameTapePlan`。[命令带操作类型](../../../native/include/raynium/command_tape.h)
2. **开放式三维过滤（`FilteringSettings`）**：
   `FilteringSettings` 按队列范围、`renderingLayerMask`、`requiredTags` 与 `excludedTags` 过滤。`ClaimHandledTags` 让自定义 Feature 声明接管的标签，默认 Pass 跳过相应绘制。每个标签为键值对，例如 `(raynium:domain, raynium:terrain)`。包和注册描述保存字符串。`rn_intern_tag` 在渲染器注册阶段经工作线程串行操作 `MaterialTagTable`，返回的 32 位 ID 仅在该表存续期间有效。绘制热路径使用已驻留 ID。[上游标签契约](../../../external/RadRay/modules/runtime/include/radray/runtime/material_tag.h)

---

## 3. 支柱三（`P3`）：适配 SPSC 渲染线程与 `FrameSlot` PMR 的 C++ SRP 基座

### 3.1 前端分配薄句柄，工作线程物化与退役

M1 已实现包组替换和固定到注册版本的材质句柄。下图描述 v2 材质在一次正常提交中的寿命。M2 已将实体阴影的即时与伴生管线接入 v2 材质句柄。下面的时序以直接录入材质句柄的 Blit 为例。

```text
资源准备线程         读取 v2 预编译包或缓存。松散 HLSL 未命中时编译并发布缓存包
Java 前端线程        replaceShaderPacks / registerMaterial / close，已录制的命令带保留材质引用
                     提交时冻结命令带，移交 PendingResourceOps 中有序的挂载、注册、释放操作
Raynium Render       BeginFrame 后应用资源操作，将失效资产与 PSO 交给当前活动帧槽，再解码命令
                     SetupGraph → Prepare → Record → 提交，发布 consumed_sequence 与 submitted_sequence
Java 前端线程        观察到批次已消费，释放录制引用。已关闭材质的最后一个引用触发 native 释放请求
帧槽回收             对应 GPU 提交完成后，释放登记在该槽的退役对象
```

- **句柄与在途批次**。`rn_register_material` 按 shader ID 返回属于该 renderer 的非零 64 位句柄，前端记录注册时的包版本。Java `NativeMaterial.close()` 立即拒绝新的绘制引用。已录制引用在命令带被消费或丢弃时释放。最后一个引用释放后才请求 `rn_destroy_material`。直接使用 C ABI 的调用方须等所有引用该句柄的批次被消费后再销毁。按名绘制使用该批次挂载的材质，按句柄绘制使用注册时的版本。[前端注册](../../../native/src/renderer_frontend.cpp) · [Java 句柄](../../../src/client/java/dev/raynium/bridge/NativeMaterial.java) · [命令带](../../../src/client/java/dev/raynium/client/renderpearl/CommandTape.java)
- **重载生效点**。`RayniumGpuDevice.replaceShaderPacks` 先提交正在录制的命令，再请求替换，保留按名绘制的批次边界。直接使用 C ABI 时由调用方安排这一顺序。前端检查重复 shader ID 和保留上屏 Pass 的默认变体接口，校验成功后接收整组。工作线程在下一批解码前创建 GPU 资产，成功后切换组。若创建失败且设备仍可用，按名查找继续使用旧组，针对失败版本注册的句柄跳过绘制。[Java 提交边界](../../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuDevice.java) · [材质版本与失败处理](../../../native/src/srp_shader_library.cpp)
- **GPU 退役**。工作线程串行更新资产、布局和 PSO。最后一个使用旧版本的批次完成 CPU 录制后才能使其资产失效，在可登记对象的活动帧槽中调用 `PsoCache::RetireInvalidated(slot)`，该槽的完成时间须覆盖旧版本最后一次 GPU 使用。批次已消费只允许复用 CPU 输入，GPU 所有者随 fence 完成后回收。结束渲染器时排空已提交工作和待退役对象。[上游 PSO 退役契约](../../../external/RadRay/modules/runtime/include/radray/runtime/pso_cache.h)

### 3.2 `FrameSlot` PMR 平凡可析构 `FrameTapePlan` 与保序不可变 `WorldDrawStream`

1. **在提交批次内串联 `ExecuteWorldPipeline`**
   M3 保留 `FrameTapePlan` 的平凡析构约束，新增 `ExecuteWorldPipeline` 操作，引用同一 `FrameSlot` 中的 `WorldFramePlan`。`ModularFramePipeline::SetupGraph` 按批次建图。以下是同一游戏帧中的录制顺序，连续录入同一批次的部分共用一个 `RDGBuilder`。
   - 世界前上传、离屏 `Lightmap`、图集动画及世界前（`before clear`）外部 `FramePass`；
   - `ExecuteWorldPipeline`：构建 `FrameBlackboard`，调用当前激活 `ScriptableRenderer::SetupWorldGraph(graph, slot, blackboard)` 生成世界 RDG 子图；
   - 世界锚点之后，按 MC 帧图的依赖顺序录制 `entityOutlineChain` 及其前后的外部 `FramePass`，再接 `render3dHud`、截图拷贝、`blitEntityOutline`、`applyPostEffects`、`GuiRenderer` 与交换链 `OutputPass`。
   - 外部 `FramePass` 关闭当前光栅 Pass 后可调用 `CommandEncoder.submit()`，并等待该批的 fence。此前命令须能完成，后续命令进入下一批。跨批共享的目标保留同一底层纹理，各批分别导入；RDG 句柄只在创建它的图中使用。[提交入口](../../../src/client/java/dev/raynium/client/renderpearl/RayniumCommandEncoderBackend.java) · [批次 fence](../../../src/client/java/dev/raynium/client/renderpearl/BatchSubmission.java)
2. **不可变交错保序 `WorldDrawStream` + 每 Pass 独立 `PassDrawState`**：
   - `WorldDrawStream` 在 `TapeCompiler` 解码期构建于帧槽，按只读方式借用批次的 48 B 绑定记录、Push Constants 和实例字节。所有 CPU 读取或上传拷贝均须在发布该批 `consumed_sequence` 前结束。之后 GPU 使用的缓冲、参数集与布局由槽或资源所有者保活。
   - 通过统一的 `std::span<const OrderedWorldDrawRef> OrderedItems` 严格保留同一队列内“实例化批次 → 即时回退绘制 → Mod 自定义绘制 → 实例化批次”的原始提交顺序；
   - 每个 `ScriptableRenderPass` 在 `slot.GetMemoryResource()` 中为自己的 `RendererList` 分配 `PassDrawState`。在建图期声明实际资源读写，在 `Prepare` 为目标 PSO 解析反射要求的参数组（含按需的 `DrawBases`），在该次光栅编码器内共享栈上 `ImmediatePassStateCache` 去重录制。

### 3.3 SRP 组件、`RayniumConfig` 管线配置与首期附属 Mod 扩展口

1. **配置扩展**：
   [RayniumConfig.java](../../../src/client/java/dev/raynium/client/config/RayniumConfig.java) 将在 `<gameDir>/config/raynium.json` 新增第四个受控字段 `"renderPipeline"`（字符串，默认 `"raynium:vanilla"`，严格校验命名空间标识符格式），支持 `-Draynium.render.pipeline=<id>` 本次进程覆盖，在创建或切换世界管线时传给 Native `Renderer::SetActiveWorldRenderer`。
2. **C++ SRP 核心类与首期 Java 扩展 API**：
   - M3 将实现 `ScriptableRenderer`、`ScriptableRenderPass`、`ScriptableRendererFeature`、`RenderPassEvent` 与标签接管，以及参数化 Draw、Blit、Compute 三类 Pass。当前 `DataDrivenBlitPass` 已用于 M1 离屏验证，支持单颜色附件、默认固定状态、按名绑定纹理和常量缓冲。完整的世界 Pass 接口仍属 M3。[已有 Blit 实现](../../../native/src/data_driven_blit_pass.cpp)
   - Java 侧在 `dev.raynium.client.pipeline` 提供精简公开注册表，供附属 Mod 挂载扩展 `.rnsp` / 松散 `.shader.json`、驻留自定义 `MaterialTag` 并注册参数化 `RendererFeature` 或管线标识（纯资源包 JSON 声明式管线拓扑留待二期与 `UniversalRenderer` 一并定型）。

---

## 4. 支柱四（`P4`）：MC 26.3 世界采集、数据驱动 `PostChain` 与 `VanillaRenderer`

### 4.1 无 `Lease` 单实例 `RayniumDrawSink` 与完备三阶段 OIT 采集

对齐当前前端架构与 MC 26.3 `PreparedRenderType` / `OitPipelineSet` 真实源码契约：

1. **可复用的绘制接收口 `RayniumDrawSink`**
   - 定义内部接口 `RayniumDrawSink`（承载管线选择、Uniform 槽位写入、PushConstants、Scissor、顶点/索引缓冲、常规/多段/间接 `draw` 以及 `instancedGeometry`）；
   - 当前 `RayniumRenderPassBackend` 同时承接世界内外的即时绘制。M4 接管世界后，它继续向 `RasterPassPlan` 录制世界外的绘制，并与计划新增的单实例可复位 **`WorldCollectorRenderPass`**（实现 Mojang `RenderPass` + `RayniumDrawSink`，不绑定物理附件，携带当前 `RenderQueue`、OIT 阶段槽与动态 `MaterialTag` 向 `CommandTape` 世界流段直录记录）共同实现 `RayniumDrawSink`。每次打开采集 Pass 都复位管线、绑定、裁剪和 Push Constants，再应用本次默认状态。采集器仅在该次 Pass 回调内借用。
   - [RayniumGpuDevice.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuDevice.java) 现有 `recorder(pass)` 只识别包装 `RayniumRenderPassBackend` 的 `FrontendRenderPass`。M4 须同时接入 collector，使快轨取得与普通绘制相同的阶段、绑定及命令带。`SkyRenderer.render` 自行取附件并创建 Pass，`CloudRenderer.renderOit` 经 `OitRenderPassProvider` 创建 Pass。为这两个调用点提供采集专用入口，在取物理视图、构造 `RenderPassDescriptor` 之前，给绘制主体传入对应队列及阶段的 `WorldCollectorRenderPass`。采集入口保留原版可见条件、雾、默认 Uniform 和管线选择。经典云直接使用已有的 `render(cloudStatus, pass)`。OIT 云在 `DEPTH_BOUNDS` 先录入 `BLIT_DEPTH_DURING_DEPTH_BOUNDS`，以 `MainDepth` 作为 `InSampler`，再录云几何。采集期间以语义标记表示这些附件，执行时按第 4.3 节解析。
2. **经典半透明与 OIT 分支精确采集（消除 10 字段别名重复且完整保留 Mod 三阶段 `OitPipelineSet`）**：
   - 按原版回调顺序采集可选 `Sky`、`SolidFeatures`、当前透明分支，然后采集可选 `Outline`、`SeeThrough` 和 `AlwaysOnTop`。每个队列保留自己的录制顺序。
   - **当 `use_oit == false`（经典模式）**：按序采集 `TranslucentBeforeTerrain`、`TranslucentAfterTerrain`、`Clouds`、`Weather`、`WorldBorder`；
   - **当 `use_oit == true`（OIT 模式）**：
     - 绝不调用 `executeTranslucent` / `executeTranslucentAfterTerrain`（避免 `SubmitNodeCollection` 10 字段别名至同一 `oitTranslucent` 造成的跨模式重复）；
     - `OitPipelineSet` 为 `DEPTH_BOUNDS`、`TRANSMITTANCE`、`ACCUMULATE` 分别提供管线。按原版顺序逐阶段调用 `featureFrame.executeOit(stage, pass)` 及世界边界、天气和云绘制，保留 `FeatureRenderer.executeGroup` 对阶段的分支、专用 Uniform 及实际绘制序列。已准备且内容相同的 `StagedVertexBuffer` 切片、快轨 `uploadOffset` 和地形 `PreparedMeshPassIndirectDraws` 可跨阶段复用。Mod 按阶段产生的新数据随该阶段记录。
     - `WorldCollectorRenderPass` 按 `OitRenderPassProvider` 的语义预填绑定。`TRANSMITTANCE` 预填 `DepthBoundsSampler`，`ACCUMULATE` 再预填 `Coeff0/1`。保留每次 draw 最终生效的绑定，Mod 显式重绑的纹理按实参记录。C++ 在建图时将阶段标记或显式重绑映射到实际资源，为每次绘制声明活跃纹理的读取；`Prepare` 再解析对应视图，按该阶段反射的活跃槽位填入参数集。`hasAnyWaterMask()` 为真时保留原版两次遮罩执行位置，共享稳定几何，分别记录两次回调的绘制与绑定。

### 4.2 MC `FrameGraphBuilder` 与 `LevelRenderer` 的世界节点、OIT 目标和地形宿主

1. **原子世界子图替换、前置准备迁移与 `ChunkSectionsViewOwnerMixin` 保留**：
   - 保留 `LevelRenderer.render` 中的 `repositionCamera`、`modelViewStack.mul(viewRotationMatrix)`、`submitFeatures`、`prepareFrame`、`prepareChunkRenders[Indirect]` 及尾部的 `compileSections` / `uploadTerrainBuffersToGpu`；
   - 从 [TerrainAnchorMixin.java](../../../src/client/java/dev/raynium/client/mixin/terrain/TerrainAnchorMixin.java) 移除向光栅 Pass 注入 `TerrainAnchor` 的切点，将宿主部分改名为 `ChunkSectionsViewOwnerMixin`。在 `RetainedTerrain.ViewOwner` 现有 setter 旁增加本次 `TerrainView` 的读取接口，供 `RayniumWorldCollector` 从同一个 `ChunkSectionsToRender` 获取 [LevelTerrainHookMixin.java](../../../src/client/java/dev/raynium/client/mixin/terrain/LevelTerrainHookMixin.java) 写入的视图。
   - 将 `clear`、`sky`、`main` 合并为 `raynium_world`。建图时读写 `targets.main`，并按原版条件发布 `entityOutline`、OIT 和 `alwaysOnTopDepth` 的句柄版本。世界回调先记录清屏与可选天空，在进入原 `main` 的位置设置 `terrainFog`、按需重建 `chunkLayerSampler`、调用 `prepareTranslucents()`（含云、边界、天气准备与 `resizeAllAutoStorageIndexBuffers()`），再调用 `lighting().setupFor(Lighting.Entry.LEVEL)`，采集剩余世界绘制并向命令带发出 `ExecuteWorldPipeline`。
2. **OIT 句柄版本与物理纹理寿命**
   - **建图时发布句柄。** MC 26.3 的 `LevelRenderer.render` 在开启 OIT 时调用 `createInternal` 声明 **7 个逻辑目标**，包括 `depthBounds`、`depthBoundsCulled`、两张 `transmittance`、`accumulate`、`oitCloudDepth` 和 `oitTerrainWithWaterPatchDepth`。合并节点沿用 `addMainPass` 的 `readsAndWrites`，把前五项的新版本写回 `targets`。当 `cloudStatus != OFF` 且云色 alpha 大于零时使云深度参与世界节点读写，当 `hasAnyWaterMask()` 为真时使水遮罩深度参与读写。对相应可选目标执行 `readsAndWrites` 并写回新版本。其余已声明的可选目标保留原始版本。外部 Pass 在建图位置取得当时的版本，原有的读写与显式依赖决定先后。
   - **排序后决定物理归属。** `FrameGraphBuilder.execute` 先裁剪并排序，再由 `assignResourceLifetimes` 按 `requiredResourceIds` 安排 acquire/release。计划在此按底层资源 ID 查找存活的外部读写者。世界节点按上项条件声明 5～7 个目标。`CloudRenderer.renderOit` 还会检查云纹理及 `quadCount`，只有通过该检查才录入云的深度 blit 与几何。仅世界使用的目标由 C++ RDG 分配瞬态纹理，过滤它在 Java 的物理获取，保留逻辑版本及 Pass 依赖。与外部 Pass 共享的目标按下一项导入，每个目标只分配一次。
   - **有外部使用时共享物理纹理。** 对该目标保留原版完整寿命区间。世界节点参与读写时，Java 纹理最迟在该节点执行前可用。将同一 `NativeTexture` 导入 `FrameBlackboard`，用于世界和 Mod 的对应操作，保留原版初值、清理及版本顺序。命令带和 RDG 持有提交所需的资源引用直至安全退役。若外部 Pass 独自使用本帧未启用的可选深度目标，仍沿用该 Pass 的 Java 资源寿命。
   - 条件成立时，`alwaysOnTopDepth` 按相同规则发布并共享。它属于 Gizmo 的独立深度目标，单独计数。
3. **数据驱动 `entity_outline` 后处理与世界前后置外部 `FramePass` 边界**：
   - 建图时，`LevelRenderer.render` 在添加世界节点后按当帧轮廓条件调用 `ShaderManager.getPostChain`，传入固定 ID `minecraft:entity_outline` 与 `LevelTargetBundle.OUTLINE_TARGETS`。取得有效链时，`addToFrame` 当场追加后处理节点。执行帧图时，`VanillaEntityOutlineMaskFeature` 先清空并绘制导入的 `entityOutlineTarget`，链中的消费者随后读取掩码。客户端资源包或模组通过 `assets/minecraft/post_effect/entity_outline.json` 覆盖该链，链内可以引用其他命名空间的资源。其他 ID 的链由请求该 ID 的调用点加载。保留 `levelRenderer.render`、`render3dHud`、`tryTakeScreenshotIfNeeded`、`blitEntityOutline`、`applyPostEffects` 的调用顺序。
   - `VanillaRenderer` 支持在世界节点前（`before clear`）或后（`after main`，含轮廓链前后）注入的外部 `FramePass`。按 MC 帧图的裁剪及拓扑运行其 `executes(Runnable)`，逐条保留回调实际产生的光栅、上传、复制、读回等命令，以及显式依赖要求的顺序。一个回调可以只复制纹理，也可以产生多个操作。世界节点内部的插入点使用第 3.3 节 `RenderPassEvent`。只请求 URP 的测试管线在建图时排除未注册的外部世界 Pass，并使保留的消费者读取实际生产者发布的版本。世界外 GUI 按即时路径执行。

### 4.3 `VanillaRenderer` 内置 Pass 与 Feature 拓扑

1. **常驻主干 Pass**：
   - `VanillaClearAndSkyPass` 在首个世界光栅 Pass 将 `MainColor` 清为 `(fogColor.x, fogColor.y, fogColor.z, 0)`，将 `MainDepth` 清为 `0.0`，随后绘制未被 Feature 接管的 `Sky` 流。禁用天空时仍执行这两项清除，与 MC 26.3 `LevelRenderer.render` 的 `clear` 节点一致。
   - `VanillaOpaquePass`：绘制驻留地形 `Solid + Cutout`（或线框）与 `SolidFeatures` 流（优先匹配 `vanilla_compat`，回退 `vanilla_forward`）；
   - `VanillaClassicTranslucentPass`（`use_oit == false`）：严守原版顺序绘制 `TranslucentBeforeTerrain` → 驻留地形 `Translucent` → `TranslucentAfterTerrain` → `Clouds` → `Weather` → `WorldBorder`。
2. **三项内置 `ScriptableRendererFeature`**：
   - `VanillaOitFeature` 按第 4.2 节取得 `DepthBounds`、`DepthBoundsCulled`（`RGBA32F`）、两张 `Transmittance` 和 `Accumulation`（`RGBA16F`），以及条件启用的 `TerrainWaterPatchDepth`、`CloudDepth`（`D32F`）。按 MC 26.3 `LevelRenderer.executeOit` 排列以下读写依赖。

     1. 仅供世界使用的瞬态目标由 RDG 按描述符初始化一次。原始 `DepthBounds` 取 `DEPTH_BOUNDS_CLEAR_COLOR`，两张透射率和累积颜色清零。共享目标在 Java 取得物理纹理时已由 `RenderTargetDescriptor.prepare` 初始化，世界 Pass 加载其最新内容，保留前置外部 Pass 的写入。有水遮罩时，`executeOitWaterMask` 用 `BLIT_DEPTH` 全屏绘制采样 `MainDepth`、写入 `TerrainWaterPatchDepth`，随后在同一深度附件绘制遮罩。地形在该条件下使用补丁深度。`DEPTH_BOUNDS` 依次绘制地形、透明 Feature、世界边界与天气，写入原始 `DepthBounds`。
     2. `executeDepthBoundsCull` 先以 `BLIT_DEPTH_BOUNDS` 采样原始 bounds 并写 `DepthBoundsCulled`，再以 `OIT_DEPTH_BOUNDS_CULL` 采样原始 bounds 并更新裁剪结果和 `MainDepth`。有云绘制时，在以 `CloudDepth` 为深度附件的 Pass 内先执行 `BLIT_DEPTH_DURING_DEPTH_BOUNDS`，再向 `DepthBoundsCulled` 绘制云。有水遮罩时在此再次执行 `executeOitWaterMask`，供后续地形阶段使用。
     3. `TRANSMITTANCE` 和 `ACCUMULATE` 各自重放该阶段的地形、透明 Feature、边界、天气和可见云。默认 `DepthBoundsSampler` 读取 `DepthBoundsCulled`，累积阶段另读两张透射率纹理。`OIT_COMPOSITE` 读取**原始 `DepthBounds`**、透射率及累积颜色，向 `MainColor` 作预乘透明混合。原版 `core/oit_composite.fsh` 对保留的片元把原始 bounds 的蓝通道写入 `gl_FragDepth`；建图时也须声明 `MainDepth` 写入。上述全屏绘制均按第 1.4 节解析实际管线，资源包覆盖的 blit 和合成着色器照常执行。
   - `VanillaEntityOutlineMaskFeature`：当 `featureFrame.hasAnyOutline()` 与 `levelRenderState.shouldShowEntityOutlines` 同时成立时清空并向导入的 `entityOutlineTarget` 绘制 `Outline` 掩码流，交接后续 MC `PostChain`；
   - `VanillaOverlayGizmoFeature` 的 `SeeThrough` 只挂主颜色。存在置顶 Gizmo 时，`AlwaysOnTop` 将所用深度附件清为 `0.0`。`consistent_depth_gizmos` 为假时直接使用 `MainDepth`，为真时使用 `alwaysOnTopDepth`，随后以 `INTEGRATE_DEPTH` 全屏绘制将其有效深度写回 `MainDepth`。

---

## 5. 自洽里程碑路线（`M1`～`M5`）与可判定验收标准

M1 至 M5 按下表顺序验收。M1 用离屏绘制验证变体、视图和资产寿命，M2 沿用现有地形入口验证覆盖，M3 用构造的世界流验证选择和重放，M4 接入 MC 世界采集。M1 提前使用的 Blit 只覆盖第 3.3 节列出的子集。下表均为验收条件，双后端指 Vulkan 与 D3D12。

| 里程碑 | 实施内容 | 独立可判定验收标准 |
| --- | --- | --- |
| **`M1` 伴生 DXC、v2 编译与资产注册** | 交付 ABI 28、Schema 2、按绝对路径懒加载的 `rn_compile_shader_pack`，以及能读写六段 v2 包的 Python/C++ 工具。实现资源包挂载、Track B 的 v3 缓存和第 3.1 节的 `SrpShaderLibrary` 生命周期。 | `nativeStageDebug`、`nativeStageRelease` 与 `packageNativeMod` 均校验载荷和许可证。通过下列 M1 用例，覆盖冷编译、命中缓存、损坏包拒绝、双后端注册退役及多视图绑定。 |
| **`M2` 原版 HLSL、GLSL 转译与旧管线迁移** | 编写 `native/shaders/` 家族和 `.shader.json`，覆盖全部 9 个 `post/` 着色器及 56 B 阴影实例化变体。将 v1 原版输入索引迁至 v2 `default.rnsp` 的家族、Pass 与变体，落地第 1.3～1.4 节的路由、地形适配及缓存。将 `ImmediateDraw`、`InstancedGeometryFeature`、`TerrainFeature`、`OutputPass` 迁至 `SrpShaderLibrary` 后，清退 `render_program`、`immediate_pipeline`、`mesh_pass`、`output_pass` 中的旧实现，并移除客户端对 `compile_shader_override.py`、`convert_vanilla_shaders.py` 和 `-Draynium.shader.tools-dir` 的依赖。原版 v2 包、索引的离线再生成和发行包校验均须切至新工具链。 | 遍历全部原版管线与 5 条内置 `post_effect/*.json` 的阶段引用。在全新 JVM 中使用默认资源，确认首次 `finishCompile` 可解析内置家族，原版各阶段的 shaderc、SPIRV-Cross 与 DXC 编译调用次数均为零，随包 DXC 保持未加载。启动及重载后各核对一遍 `raynium:output` 的唯一性和上屏像素。再按第 5.1 节核对实体阴影普通及三阶段 OIT 绘制。资源包和 Mod 变体通过下列 M2 专项用例。 |
| **`M3` PMR 世界绘制流、管线选择与隔离** | 实现 `ExecuteWorldPipeline`、不可变 `WorldDrawStream`、每 Pass 独立的 `PassDrawState` 与 `RendererList`，以及 `FrameBlackboard`、`FilteringSettings`（含 `ClaimHandledTags` / `excludedTags`）、SRP 类与参数化 Draw/Blit/Compute Pass。接入 Java 扩展注册、`RayniumConfig.renderPipeline` 和 `-Draynium.render.pipeline`。 | 双后端在两个 `LightMode` / 颜色附件格式下重放“实例化 A → 即时回退 B → 实例化 C”，核对顺序。按第 2.1 节的相同深度条件比较实际写入的像素。使用 `TestUrpIsolationRenderer` 完成下列 M3 来源与 GUI 隔离用例。 |
| **`M4` 世界采集、帧图混合编排与 `VanillaRenderer`** | 实现天空和云的 collector 入口、三阶段 OIT 流、`TerrainView` 读写接口和合并世界节点。迁移原版帧准备，接入有效世界投影、Gizmo 深度及数据驱动轮廓链，按第 4.2～4.3 节实现虚拟资源版本、物理导入与阶段顺序。 | 完成下列 M4 场景。逐阶段同时核对命令顺序、资源读写与原版参考像素，并检查两种后端的校验输出。 |
| **`M5` 视觉回归、基准与文档同步** | 对 `tools/validation/vanilla-*.json` 逐份运行 `validate_visual.py`，每份使用独立输出目录并采集 `reference`、`d3d12`、`vulkan`。本次核对为 11 份、86 个场景，每个 Raynium 后端各与同一原版参考比较 86 场。另执行 Java、原生及资源包/Mod 专项，在主世界与密集场景采集 CPU、RDG、显存、OIT 纹理和帧槽分配数据。 | 截图及声明导出齐全，双后端均无校验或解码错误。每张截图和声明导出的图均须满足 `maximumChannelError <= 2`，等价于 `pixelsAbove2 == 0`。任一图超限，该场景即未通过。用 64×64 瓦片定位差异，修复后重采并比较。`validate_visual.py` 会写出差异报告；门槛须从报告逐图判定。PMR 按下文单列，文档通过 `python tools/check_docs.py` 与 `git diff --check`。 |

### 5.1 专项验收用例

**M1 · 编译包、缓存与在途资源**

- 在隔离进程中从发行 JAR 提取主库及 DXC，挂载其中的预编译包，按完整路径检查随包 DXC 尚未加载。再从独立的归档资源包读取 `.shader.json`、根 HLSL 与两层 include，冷编译时检查双目标输出、原子发布及环境关闭后模块释放。新 JVM 以相同输入命中 v3 缓存时 DXC 应保持未加载。分别只改变 `lightMode`、传递头内容、打包策略版本或编译器摘要核对缓存键。编译失败时应保留原有效包。
- C++ 写包后由 Python 解码，再由 Python 写包并交给 C++ 校验。设置三个关键词变体，用 `stripRules` 裁去一个，确认裁去的变体没有阶段绑定。用剩余两个共享 VS、PS 不同的变体，分别核对 DXIL 和 SPIR-V 的池索引与阶段绑定，再用两个后端各自绘制两种变体并读回不同的预期颜色。分别修改 CRC、工具链身份、段偏移以制造重叠、阶段引用以制造目标不匹配。除 CRC 用例外重算整包 CRC，C++ 和 Python 读端均须拒绝这四类样本。Java 的包头及 CRC 检查之后，结构与反射接口校验由 native 挂载入口完成。
- 双后端各验三种寿命。① 同批注册并绘制，提交前关闭材质原型，检查旧绘制像素并确认关闭后的新引用被拒绝。② 旧绘制录入后、提交前请求替换，两代分别绘制到独立目标并读回旧色与新色。③ 保持旧批 GPU 工作在途，确认新批已提交且旧 fence 此时仍未完成，再放行 GPU，核对两代像素与后端校验输出。另在同一批内用相同 `Group 0` 布局绑定两套不同视图常量，读回各自像素并覆盖帧槽复用。模式或变体缺失时，目标保留预先写入的颜色。

**M2 · 编译与驻留几何**

- 在空缓存启动和后续两轮重载中，分别检查必需管线的 `finishCompile` 与懒创建管线。让同一 GLSL 覆盖在两轮中依次输出可区分的颜色。两种管线都须读回本轮颜色，默认上屏仍能按唯一的 `raynium:output` 绘制。
- 单独覆盖 `assets/raynium/raynium/shaders/default.rnsp`，保留 `raynium:output` 与 `raynium:entity_shadow` 的 ID 和绑定接口，使两轮包各自输出不同的标记色；GLSL 输入保持原样。每轮从新建的阴影管线与按名上屏分别取样，并核对替换前已录制的阴影仍输出旧色。这样能检出阴影继续引用启动版本、上屏却已切到新版本的情况。
- 在两个后端分别核对 `ENTITY_SHADOW` 和 `OIT_ENTITY_SHADOW` 的 `DEPTH_BOUNDS`、`TRANSMITTANCE`、`ACCUMULATE`。从发行 v2 包解析各项的即时与 56 B 实例化布局，绘制同一片阴影，将普通颜色、bounds、两张透射率和累积颜色逐阶段与对应参考像素比较。另从游戏 `ShadowFeatureRenderer.buildGroup` 观察默认资源命中 `ShadowFastTrack`。开启 OIT，只覆盖其中一个活跃阶段时应整组回退原版绘制，其他阶段仍各执行一次。[快轨准入](../../../src/client/java/dev/raynium/client/mixin/world/ShadowFeatureRendererMixin.java) · [现有普通阴影离屏用例](../../../src/test/java/dev/raynium/bridge/NativeWorldFeaturesTest.java)
- 以原版 `core/clouds` 创建两个 Mod 管线。完整输入与活跃接口相同的对象共享内置 `ShaderAsset`，仍保留自己的固定状态。另一对象只把 `CloudFaces` 从 `R8_SINT` 改为 `R32_SINT`，应选取独立产物，并用两种格式各自的已知数据验证采样值。以已走外部编译的变体为基准，保持 GLSL 和 `ShaderDefines` 不变，分别改变一项有效 `RENDERPEARL_*` 宏和包装器版本，重启后均应重编。相同输入再次启动应命中磁盘缓存。
- 以资源包覆盖顶点着色器 `core/animate_sprite`，保留编号解码并触发转译。MC 26.3 的 `SpriteContents.AnimationState.drawToAtlas` 用 `draw(6, 1, frameProgressAsInt << 3, 0)` 把插帧进度编码进 `firstVertex`。在非零进度与原版对照图集像素。另建显式声明材质 UBO 与 Push Constants 的 Mod 测试管线，分别执行非索引、索引及对应的间接绘制。非索引使用非零 `firstVertex`，索引使用非零 `vertexOffset`，实例绘制使用非零 `firstInstance`。让 UBO、Push Constants 和着色器观察到的绘制编号分别影响不同颜色通道，在双后端核对读回值。[MC 26.3 源码生成入口](../../guide/dev-environment.md)
- 固定原版参考端使用 multidraw 着色器分支，然后分别用 Raynium Direct 与 Indirect 运行两种覆盖。第一种读取 `Globals.GameTime`，第二种在区块内把背面翻到正面。核对 `TerrainUniform`、动画和可见面像素。另令两个原本屏幕范围分离的透明项在覆盖 VS 下重叠，按原序比较混合结果。对读取绘制编号的覆盖，在参考与驻留路径使用同一组已知的逻辑 `baseVertex`、`firstInstance` 和原始索引，并令驻留网格重排、跨页。由着色器把观察到的编号编码到读回值。还原资源包后核对绘制参数已失效。对编译失败或实例接口不兼容的样本，检查单次告警及内置地形回退。

**M3 · 来源与深度**

- 用实际调用 `RenderPipelines.register` 注册的 Mod 管线和帧内懒创建的管线分别复用原版 GLSL。将其录入 M3 构造的同一份 `WorldDrawStream`，在 Vanilla 测试 Pass 中读回两者的像素，在只请求 `raynium:urp_forward` 的测试 Pass 中确认两者均跳过。另在世界流之外录制 `raynium:immediate`，读回 GUI 像素。为一个原版对象的测试家族显式提供 `raynium:urp_forward`，再用资源包覆盖该对象的 GLSL，核对测试世界仍绘制内置 URP 颜色。另取缺少此模式的家族，核对目标保留预置颜色。再用内容与原版逐字节相同的外部 include 覆盖实体着色器依赖，核对产物复用、Vanilla 世界回退即时绘制和 URP 选择内置程序可同时成立。
- 同一后端复用同一内置 VS 和输入，在等价的深度附件、清屏与写入条件下比较两次绘制。先断言目标像素已被写入且深度异于清屏值，再逐位比较。

**M4 · 世界采集与外部帧图**

- 让内置几何与读取原版 `Projection` UBO 的资源包几何共享一条可识别边，在受伤晃动和传送门变形时与原版对照边的位置。另检查粗线宽、端点展开与屏幕覆盖。启用天空、云、天气和世界边界，核对天空仅在世界清屏后绘制一次，且云的深度 blit 先于对应云几何。关闭天空，在清屏后、几何绘制前读回一个像素，核对雾色 RGB、零 alpha 和反向深度初值。
- 挂载三阶段 Mod `OitPipelineSet`。让 `DEPTH_BOUNDS` 裁掉 `Sampler2`，`ACCUMULATE` 使用 `Sampler2` 和自定义 Uniform，并让回调按阶段改变绘制项。逐阶段与原版比对像素及顺序，检查共享的已准备几何仅上传一次。在同帧有云和船内水遮罩的场景，选取裁剪会更新 `MainDepth` 的像素，分别读回两次深度补丁，核对后两阶段采样裁剪后的 bounds、最终合成采样原始 bounds，以及船内遮挡结果。对最终合成分别选取有覆盖和被丢弃的片元，核对主颜色及 `MainDepth`。另用资源包覆盖 `core/blit_depth.fsh` 写可识别的深度，在云或水遮罩绘制前读回目标，确认走了覆盖着色器。
- 开启 OIT，按云与水遮罩开关覆盖四种组合。建图时均可取得 7 个有效逻辑句柄。无存活的外部 Pass 读写这些目标时，用 `FrameGraphBuilder.Inspector.acquireResource` 确认这 7 项的 Java 物理获取次数为零。后置 Mod Pass 声明读取世界写出的 `targets.main` 和 `targets.depthBounds`，并声明写入导入的外部读回目标，以保证该 Pass 在裁剪后仍存活。回调只发纹理复制命令。验证世界先写、Mod 后读、对应 OIT 纹理只获取一次，并比较两个目标的已知像素。再用被裁剪的消费者确认不会触发 Java 物理获取。
- 让前置 Mod Pass 写入一张共享透射率纹理的已知像素，选择无透明几何覆盖的位置。后置 Pass 复制该像素，显式提交并等待该批 fence，随后继续录制一次读取。与原版对照两次读回值，验证世界节点加载前置写入，以及跨批导入仍指向同一张纹理。
- 用 `assets/minecraft/post_effect/entity_outline.json` 覆盖内置轮廓链，使有轮廓像素呈现可识别颜色。在世界前、后及轮廓链前后设置带明确依赖的外部 Pass，核对复制与光栅操作的相对顺序、手持物遮挡与截图时机。仅在其他命名空间提供同名链时，原版调用点仍应选择 `minecraft:entity_outline`。

**M5 · 帧槽内存**

- `FrameSlot` 的线性分配器和临时 `scratch` pool 共享上游。按帧槽及分配来源分别计量线性初始 128 KiB、线性缓冲溢出和 `scratch` 扩容，独立记录 RDG 的 8 MiB 上传页用量。常规预热后要求采样帧的**线性溢出申请**为零。用超出初始容量的测试帧验证能检出线性溢出，再单独触发 `scratch` 扩容，确认不会误判。真实 benchmark 在各场景原存档上原地重复，每场预热前用同组 `commands` 固定天气与昼夜，逐场景记录结果与异常帧。[帧槽分配实现](../../../external/RadRay/modules/runtime/src/frame_slot.cpp) · [真实跑图环境预设](../../guide/build-test.md#真实跑图环境预设)
