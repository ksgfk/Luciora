> - 适用: 查阅对接新版 RadRay 显式帧事务 `SurfacePresenter` 的 Raynium 去补丁化、内存与尾延迟瘦身及 C++/Java 单向分层精简计划
> - 权威: 2026-12-04 基于 ABI 36 落地复盘与未提交工作树经逐项访谈定稿的实施计划，归档时尚未实施，不构成当前技术契约；落地后同步更新所属架构与操作指南
> - 锚点: `native/include/raynium/bridge.h`, `native/CMakeLists.txt`, `native/src/session/renderer.cpp`, `native/src/session/renderer_frontend.cpp`, `native/src/session/modular_frame_pipeline.cpp`, `native/src/shader/srp_shader_library.cpp`, `native/src/tape/output_pass.cpp`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuDevice.java`, `src/client/java/dev/raynium/client/renderpearl/CommandTape.java`, `src/client/java/dev/raynium/bridge/NativeSurface.java`

# 对接新版 RadRay 的去补丁化、内存瘦身与单向分层精简计划

## 状态、范围与背景

- 原记录日期：`2026-12-04`
- 状态：已完成逐项设计访谈、构建防回退确认及上游 `SurfacePresenter` 重设计同步，归档时尚未实施；待上游 `RadRay` 同日重设计计划落地并更新 `native/radray.lock.json` 后按本计划执行，实施并通过验收后再同步更新 `doc/architecture/` 与 `doc/guide/`。
- 来源：对 [窗口接管与帧循环重构实施记录](2026-12-04-frameloop-redesign-implementation.md)（ABI 36）的全局架构复盘、当前工作树（含 `native/radray.lock.json`、`src/client/java/dev/raynium/bridge/NativeShaderPack.java` 与 `tools/shader_pack.py` 未提交工具链标识同步改动）的源码审计，以及围绕正交性、单向分层、尾延迟与内存占用的逐项访谈结论。
- 前置上游依赖（`RadRay` 同日演进与重设计基线）：
  1. **低层 `gpu::SwapChain` 去契约极简化（`P1`）**：回退为「公共参数 + 平台专属子 descriptor、仅保留 `Acquire` / `Present`」的薄包装，移除 `rhi_validation` 中跨后端强行统一的交换链与 WSI 信号量状态机；
  2. **`FrameScheduler` 呈现解耦与显式 `SurfaceFrame` 四步事务 `SurfacePresenter`（`P2`–`P4`）**：`FrameScheduler` 与 `RenderGraphFramePipeline` 彻底移除全部窗口虚函数钩子；全新 `SurfacePresenter::Create(device, scheduler, surface)` 对外提供显式 **`AcquireFrame(request) -> SurfaceFrame::ImportToGraph(graph) -> scheduler.RunFrame() -> Present(frame) -> 自包含 Shutdown`** 流程，并在内部按 `Win32+D3D12`（队尾专用围栏根治 `#921`、`DXGI_PRESENT_TEST` 遮挡探测、延迟令牌守恒、原地 `ResizeBuffers` 与免重建切换 VSync）与 `Vulkan (Win32/X11/Wayland)`（`OUT_OF_DATE` 不对称入队与 `presentFence` 追踪、未提交 `acquire` 空批排空、Wayland 抑制连续 `SUBOPTIMAL` 重建）自治实现；
  3. **异步读回池空闲淘汰与几何子分配池指数阶梯扩页**：`AsyncReadbackQueue` 支持 8 帧空闲淘汰与桶上限复用；`VertexBufferPool` / `IndexBufferPool` 支持 `MaxPageVertexCapacity` / `MaxPageIndexCapacity` 按槽指数倍增页容量至上限。

---

## 一、架构问题归因与已确认决策总览

复盘 ABI 36 实施过程中的 8 项落地修正与全仓实现，共识别出 4 处因旧版呈现耦合或双轨历史遗留导致的下游补丁、3 处热路径与同步唤醒缺陷、3 处主存/显存驻留膨胀，以及 C++/Java 双端跨目录循环依赖。经逐项对齐确认以下 9 项收敛决策（`S1`–`S9`）：

| 编号 | 主题 | 已确认结论与取舍理由 |
| --- | --- | --- |
| **S1** | **清退呈现排空补丁，`ModularFramePipeline` 回归纯 RDG 管线** | 对接上游自治 `SurfacePresenter` 后，彻底删除 `ModularFramePipeline::_drainPresentQueue` 字段及其在 `Wait(FrameSlot&)` 中穿透判断 `GpuBackend::D3D12` 调用 `Queue::Wait()` 的补丁，一并删除 `ModularFramePipeline` 中残留的 `_presenter`、`_offscreen`、`SetPresentation` 与 `HasOffscreenWork`；`Renderer::DetachSurface()` 精简为单行 `_presenter.reset()`，由 `SurfacePresenter` 析构/`Shutdown()` 自包含完成关联槽排空、呈现尾等待与交换链释放。 |
| **S2** | **显式 `SurfaceFrame` 单趟帧执行，根除伪造 `Visible` 与双跑 `RunFrame()`** | `Renderer::SubmitFrame` 改为直接驱动显式四步流：① 当本批需要上屏（`tape.HasBlit()` 且表面可见、宽高非零）时，调用 `_presenter->AcquireFrame(request)`（传入宽高、`Vsync`、`AllowTearing`、`ForceRecreate` 与 `100 ms` 等待预算）；若窗口已隐藏则调用 `_presenter->NotifyHidden()`，纯离屏批次不触碰 `_presenter`（彻底消除伪造 `_host.Visible = false`）；② 若未取得 `SurfaceFrame` 且本批无离屏 GPU 工作则直接返回；③ 否则将可选 `SurfaceFrame` 传入构图阶段调用 `ImportToGraph(graph)`，**永远只执行单趟** `_scheduler->RunFrame()`；④ 提交成功后若持有 `SurfaceFrame` 则调用 `_presenter->Present(std::move(frame))` 直接取得干净的布尔呈现结果，不再猜测底层 `SwapChainStatus`，Wayland 重显也不再整对象销毁重建 Presenter。 |
| **S3** | **彻底移除冗余 `CaptureColor` / `rn_poll_capture` 通道（ABI 37）** | 生产环境（Minecraft F2 截图、图集导出、`src/harness` 视觉回归）已 100% 走 RenderPearl 标准 `copyTextureToBuffer`（`FrameReadbacks`），`Opcode 3: CaptureColor` 与 `rn_poll_capture` 在 `src/client`、`src/main`、`src/harness` 中均为零调用。升级 `RN_ABI_VERSION = 37`（导出函数由 `33` 精简至 `32`），连根删除 `rn_poll_capture`、`rn_capture_info`、`rn_batch_desc.captures`、`CommandTape.captureColor`、`Storage.captureIds`，以及 C++ `ModularFramePipeline` 中的 `_readback`、`_readbackMutex`、跨 4 个 RDG 阶段的成员锁 `_captureLock` 与 `_unreservedCaptures` 影子表；JUnit 测试统一改用基于 `copyTextureToBuffer` 的测试辅助读回。 |
| **S4** | **移除构建期 `output_shader.inc` 并缓存 `OutputPass` 状态** | 恢复 C++ 运行库编译与 `.rnsp` 产物构建的正交隔离：删除 `native/CMakeLists.txt` 中现场调用 `raynium_shader_pack` / `radray_shader_worker` 生成 `output.rnsp` 与 `output_shader.inc` 的自定义构建链及 `native/cmake/embed_shader.cmake`。在 `ModularFramePipeline::Create` 校验启动默认包 `_defaults` 的 `raynium:output` 含 `OutputSizes` 布局；当用户资源包重载（`ReplaceShaderPacks`）提供不含 `OutputSizes` 的旧版 `raynium:output` 时，第二趟缩放直接复用永不被覆盖的 `shaders.Builtin("raynium:output")`。同时为 `OutputPass` 引入按 `(ShaderAssetHandle, TextureFormat)` 索引的绑定槽与 PSO 缓存，消除每帧字符串反射查找与 `ColorTargets` 堆分配。 |
| **S5** | **修复同步读回与时间戳标定的线程唤醒尾延迟** | 多线程模式下，当前端等待含读回/查询的批次且 `WaitFence` 已观察到硬件完成、但因 `Readback == true` 需等工作线程执行 `Collect()` 才推进完成水位时，立即调用通道唤醒信号唤醒工作线程，消除工作线程 `2 ms` 休眠轮询带来的 `2 ~ 15.6 ms` 唤醒尾延迟及对 `RayniumGpuDeviceBackend.getTimestampCalibrationOffset()` 时钟偏移标定的污染。 |
| **S6** | **着色器包摘要 $O(1)$ 去重与字节码即用即释** | `SrpPackSource` 改用 32 字节内容摘要进行 $O(1)$ 查重，解码完成后不再驻留完整 `.rnsp` 原始容器字节（消除 `DecodePack` 中全量字节 `std::ranges::equal` 线性扫描）；`SrpShaderLibrary::ResolvePack` 为当前后端生成 `radray::ShaderAsset` 后即刻释放 `SrpPackSource` 中缓存的 DXIL + SPIR-V 双端字节码，砍除主存中的两份冗余常驻拷贝。 |
| **S7** | **常驻几何池接入指数阶梯页容量** | 对接上游阶梯页上限，将 `Renderer::Create` 的几何池由固定大单页（进入含 1 个方块与 1 格水的小存档即提交 `1,184 MiB` 显存）调整为小初始页按槽倍增至原上限：不透明/镂空顶点池 `64 MiB -> 512 MiB`、半透明顶点池 `32 MiB -> 512 MiB`、半透明索引池 `16 MiB -> 128 MiB`、Quad 索引池 `4 MiB -> 16 MiB`、静态模型顶点池 `4 MiB -> 16 MiB`，使小世界起步显存降至约 `120 MiB`，大视距场景平滑扩容至大页。 |
| **S8** | **帧计划线性缓冲收敛与不可见纯退役免空提交** | 移除 `Renderer::_framePlans`（峰值后永不回缩且脱离槽级统计的 `std::pmr::unsynchronized_pool_resource`），改为每帧槽内嵌 `128 KiB` 固定基址缓冲并以直连 `mimalloc`（`std::pmr::new_delete_resource()`）作为溢出上游构造 `monotonic_buffer_resource`，每帧重置即刻归还溢出块并纳入帧度量；同时将纯句柄退役（`RetiredPipelines`、`RemovedModelMeshes`、`MaterialChanges`）与实际 GPU 帧工作解耦，无需上屏且无 GPU 绘制/上传/查询/读回时原地完成退役清理，不发起空 RDG 建图与空队列提交。 |
| **S9** | **C++/Java 单向分层 DAG、CMake 静态目标防回退与规范清理** | ① C++ 下沉帧内上传、帧计划、动态缓冲池、帧读回与时间戳至独立底层模块，归位即时管线与光栅记录边界，消除全部跨目录循环 `#include`；将 `RenderChannel` 抽离为无业务耦合的通用单槽通道；将 `RendererFrontend` 拆分为「前端资源注册表 + 提交进度追踪器 + 会话门面」；外提全部头文件非 `constexpr` 内联函数；CMake 按单向层级拆分内部静态库目标，`rayniumruntime` 仅保留 `bridge.cpp` 导出壳，`test_raynium_terrain` 直接复用内部静态目标。② Java 解除 `client.renderpearl` 对 `terrain`/`world`/`pipeline` 及 `ModelPart` 的反向依赖，`CommandTape.cancelWindowBlit()` 改为原地覆写 `Opcode 0 (Nop)` 免字节搬移，移除 `NativeSurface.presentable` 死字段。 |

---

## 二、分模块详细改造规格

### 1. C ABI v37 与跨语言桥接（`bridge`）

1. **`native/include/raynium/bridge.h` & `native/src/bridge.cpp`**：
   - `RN_ABI_VERSION` 由 `36u` 升级为 `37u`；
   - 删除结构体 `rn_capture_info`；
   - 删除 `rn_batch_desc` 中的 `captures`、`capture_count`、`capture_reserved` 三个字段（同步更新 Java FFM 偏移与结构体总字节数断言）；
   - 删除导出函数 `rn_poll_capture`（导出符号总数由 `33` 变为 `32`）。
2. **Java `dev.raynium.bridge`**：
   - `NativeBindings.java`：更新 `ABI_VERSION = 37`，删除 `pollCapture` `MethodHandle`、布局常量与 `rn_batch_desc` 中的 `captures` 字段偏移；
   - `NativeRenderer.java`：移除 `CaptureInfo` 记录类、`pollCapture(...)` 方法及 `BatchDesc` 中的 `captures` 参数；
   - `NativeSurface.java`：移除全仓零生产读取的 `BooleanSupplier presentable` 组件及对应构造重载，仅保留原生表面类型与句柄数据；同步清理 `SdlNativeSurface.java` 中的 `this::isPresentable` 闭包构造。
3. **Gradle 导出门禁**：
   - 更新构建脚本与 `NativeAbiTest` / stage 校验中的预期 ABI 版本（`37`）和导出符号表（`32` 个 `rn_*` 导出）。

### 2. Native 显式帧事务呈现、帧管线与主存/显存治理

1. **显式 `SurfaceFrame` 接入与 `ModularFramePipeline` 净化（`ModularFramePipeline` & `Renderer`）**：
   - `ModularFramePipeline`：
     - 删除 `_drainPresentQueue`、`_presenter`、`_offscreen`、`SetPresentation`、`HasOffscreenWork`、`_hasCaptures`、`_readbackMutex`、`_readback`、`_unreservedCaptures`、`_captureLock` 及全部 `Capture` 相关方法；
     - `SetTape` 接收本帧待执行的 `TerrainFrame`、`FrameTapePlan` 与可选 `radray::SurfaceFrame*`（在 `SetupGraph` 中若 `surfaceFrame && surfaceFrame->HasImage()` 则调用 `surfaceFrame->ImportToGraph(graph)` 传入 `FrameTapePlan::Replay`）；
     - `Wait(FrameSlot& slot)` 仅保留按槽完成围栏等待，零窗口特判。
   - `Renderer`：
     - `_presenter` 类型改为 `radray::unique_ptr<radray::SurfacePresenter>`（声明在 `_scheduler` 之后，确保析构顺序先于 `_scheduler`）；
     - `AttachSurface` 调用 `radray::SurfacePresenter::Create(_device, *_scheduler, surface)`；`DetachSurface()` 仅执行 `_presenter.reset()`；
     - `SubmitFrame()`：
       1. 将 `pendingWork` 拆分为 `hasOffscreenGpuWork`（离屏命令、世界帧、地形/实例/纹理/缓冲上传、影子写回、时间戳查询、缓冲读回）与 `hasRetirements`（材质变更、管线退役、静态模型移除）；
       2. 当 `wantsPresent`（`tape.HasBlit() && (surface.flags & RN_SURFACE_STATE_VISIBLE) && surface.width && surface.height`）为真时，构造 `radray::SurfaceFrameRequest`（填入 `surface.width`、`surface.height`、`Vsync`、`AllowTearing`、`ForceRecreate = (surface.flags & RN_SURFACE_STATE_RECREATE) != 0`、`WaitTimeoutMs = 100`）调用 `_presenter->AcquireFrame(req)`：若返回 `DeviceLost` 或 `Unsupported` 则转入失败处理；
       3. 当 `!wantsPresent` 且 `_presenter` 存在、同时 `!(surface.flags & RN_SURFACE_STATE_VISIBLE)` 时，调用 `_presenter->NotifyHidden()`；纯离屏批次不调用 `_presenter`；
       4. 若未取得有效 `SurfaceFrame` 且 `!hasOffscreenGpuWork`：原地消化 `hasRetirements` 并直接返回 `true`（零 GPU 提交）；
       5. 否则绑定 `SetTape(frame, tape, activeSurfaceFrame)` 执行**单趟** `_scheduler->RunFrame()`；若返回 `Submitted` 且持有 `activeSurfaceFrame`，调用 `_presenter->Present(std::move(*activeSurfaceFrame))` 更新 `result.Presented`（若中途异常未提交，`SurfaceFrame` 析构自动触发 `AbortFrame` 安全收尾）。
2. **帧计划线性分配器收敛**：
   - 删除 `Renderer::_framePlans`（`std::pmr::unsynchronized_pool_resource`）；
   - 在每帧槽配套资源中持有固定 `alignas(std::max_align_t) std::array<std::byte, 128 * 1024>` 初始缓冲，`TapeCompiler` 以该槽内嵌缓冲和 `std::pmr::new_delete_resource()`（底层走静态 `mimalloc`）初始化 `std::pmr::monotonic_buffer_resource`，并统计初始容量与溢出分配字节数写入 `rn_frame_metrics`，确保峰值帧过后内存立即回落。
3. **内置输出缩放复用与 `OutputPass` 状态缓存**：
   - `native/CMakeLists.txt` 与 `native/src/shader/srp_shader_library.cpp`：删除 `raynium_output_shader` 目标、`output_shader.inc` 生成规则、`cmake/embed_shader.cmake` 及 `SrpShaderLibrary` 中的内嵌字节码加载逻辑；
   - `ModularFramePipeline::Create`：校验 `shaders->Builtin("raynium:output")` 存在且具备 `OutputSizes` 常量布局，否则创建失败；
   - `OutputPass`（以 `SurfaceFrame` 提供的实际像素尺寸作为目标视口/裁剪尺寸）：当活跃材质 `shaders.Find("raynium:output")` 缺少 `OutputSizes` 时，第一趟在源 mip 尺寸执行该覆盖材质，第二趟直接使用 `shaders.Builtin("raynium:output")` 缩放上屏；新增 `OutputPassCache`，以 `(ShaderAssetHandle, radray::gpu::TextureFormat)` 为键缓存 `SceneColor` / `OutputParameters` 绑定槽位、`ParameterSetLayout` 与 `GraphicsPipelineState`，参数上传按实际常量大小与设备 `UniformBufferAlignment` 分配，不再每帧清零固定 256B 或重跑字符串反射。
4. **`SrpPackSource` 摘要判重与字节码释放**：
   - 在解码 `.rnsp` 时计算 32 字节内容摘要存入 `SrpPackSource`，前端包去重表按 `(byteSize, digest)` 查找已存活 `weak_ptr<const SrpPackSource>`，不再保存 `SrpPackSource::Bytes` 原始容器字节；
   - 当运行库为当前设备后端完成全部 `radray::ShaderAsset` 构建后，清空 `SrpPackSource` 内滞留的 DXIL 与 SPIR-V 原始字节数组，仅保留材质元数据、反射路由与 `ShaderAsset` 句柄。
5. **常驻几何池阶梯水位配置**：
   - 在 `Renderer::Create` 中按元素步长换算字节水位，配置五组几何池描述符：
     - `TerrainVertices`（不透明 + 镂空地形顶点）：初始页 `64 MiB`，`MaxPageVertexCapacity` 对应 `512 MiB`；
     - `TranslucentVertices`（半透明地形顶点）：初始页 `32 MiB`，`MaxPageVertexCapacity` 对应 `512 MiB`；
     - `TranslucentIndices`（半透明排序索引）：初始页 `16 MiB`，`MaxPageIndexCapacity` 对应 `128 MiB`；
     - `QuadIndices`（共享四边形索引）：初始页 `4 MiB`，`MaxPageIndexCapacity` 对应 `16 MiB`；
     - `StaticVertices`（常驻模型网格顶点）：初始页 `4 MiB`，`MaxPageVertexCapacity` 对应 `16 MiB`。
6. **同步等待即时唤醒渲染线程**：
   - 在提交进度追踪器的 `Wait(sequence, timeoutNs, out)` 中：当 `WaitFence(ticket, slice)` 返回 `FenceStatus::Completed` 时，若推进硬件水位后 `_completed.load() < sequence`（表明该跨度标记了 `Readback == true`，需等待工作线程 `Collect()` 发布缓冲读回或查询样本），立即调用通道 `WakeWorker()` 唤醒休眠中的渲染线程，随后再进入条件变量等待，确保读回与时间戳校准零轮询睡眠损耗。

### 3. C++ 单向分层 DAG、类职责拆分与 CMake 物理防回退

1. **目录单向依赖拓扑（自底向上严格无环）**：
   - **第 0 层 `abi/` & `platform/`**：C ABI 基础句柄包装、异常边界、设备信息填充、平台线程同步与原生表面转换（仅依赖标准库、系统头与 `RadRay` 基础类型）；
   - **第 1 层 `graph/`（由原 `session/` 下沉的基础设施）**：`frame_plan`、`frame_upload`、`buffer_pool`、`frame_readbacks`、`timestamp_queries`、`resource_uploads`（仅依赖 `abi/` 与 `RadRay::runtime`，**不依赖 `shader/`、`scene/`、`tape/`、`pipeline/`、`session/`**；原 `resource_uploads` 中与着色器包替换相关的结构迁至上层或改为纯数据载体）；
   - **第 2 层 `shader/`**：`srp_shader_pack`、`shader_pack_compiler`、`lazy_shader_compiler`、`srp_shader_library`、`render_program`（依赖 `abi/`、`graph/`、`RadRay::shader`/`runtime`，不反向依赖 `session/`）；
   - **第 3 层 `scene/` & 即时绘制底座**：将跨世界与命令带复用的 `immediate_pipeline`、`immediate_draw`、`raster_records`（含 `RasterPassPlan::Target` 等纯数据结构）置于统一渲染图元层或 `scene/` 下游公共层，使 `scene/`（`static_geometry_registry`、`mesh_pass`、`terrain_residency`、`terrain_draw`、`terrain_feature`、`world_features`）与 `pipeline/`（`frame_blackboard`、`world_draw_list`、`data_driven_blit_pass`、`scriptable_renderer`、`vanilla_renderer`、`vanilla_oit_feature`、`test_urp_renderer`）单向构建在 `shader/` + `graph/` 之上，彻底断开 `frame_blackboard.h -> tape/immediate_pass.h` 与 `immediate_pass.h <-> scene/world_features.h` 的双向环；
   - **第 4 层 `tape/`**：`immediate_pass`、`output_pass`、`command_tape`（单向组合 `graph/`、`shader/`、`scene/`、`pipeline/` 编译并重放帧命令计划）；
   - **第 5 层 `session/`**：
     - `RenderChannel`：改为接受轻量处理器接口或回调闭包（`ConsumeFn` / `IdleCheckFn`），完全移除 `#include <raynium/session/renderer_frontend.h>`，成为可独立单测的纯单槽邮箱/工作线程原语；
     - `FrontendResourceRegistry`：独立承载纹理、缓冲、管线、查询池 `HandleList`、着色器包摘要去重表、材质句柄表及待生效资源变更收集；
     - `SubmissionTracker`：独立承载双跨度 `TicketSpan[2]`、公开序号（`enqueued` / `consumed` / `submitted` / `completed` / `presented`）、围栏等待与即时 `WakeWorker()` 联动、已发布主机缓冲写回队列与遥测环形队列；
     - `ModularFramePipeline`、`Renderer`、`RendererFrontend`：作为顶层会话协调器串联上述正交组件；
   - **第 6 层导出壳 `bridge.cpp`**：独占 `SHARED` 动态库目标 `rayniumruntime`，仅将 `rn_*` C ABI 转发至 `session/` / `shader/`。
2. **CMake 分层内部静态目标（`native/CMakeLists.txt`）**：
   - 按上述层级定义内部静态库目标（如 `raynium_base`、`raynium_graph`、`raynium_shader`、`raynium_world`、`raynium_tape`、`raynium_session`，统一开启 `-fPIC` 与相同编译警告），各目标仅通过 `target_link_libraries` 声明单向 `PUBLIC`/`PRIVATE` 依赖，任何反向 `#include` 或符号引用在构建期直接由链接器拒绝；
   - `rayniumruntime`（`SHARED`）仅编译 `src/bridge.cpp` 并 `PRIVATE` 链接顶层内部静态库（Linux 保留 `cmake/rayniumruntime.map` 限制仅导出 `rn_*`）；
   - `test_raynium_terrain` 直接链接所需内部静态目标与 `GTest::gtest`，删除手工维护的 18 个跨目录 `.cpp` 源文件列表；同步移除 `RAYNIUM_OUTPUT_PATH` 与 `raynium_output_shader` 依赖，保留 `raynium_legacy_output` 用于验证“内置默认包正常 + 资源包覆盖旧版 `raynium:output`”的双趟缩放像素测试。
3. **头文件内联规范清理**：
   - 将 `ModularFramePipeline::GraphStartNs()`、`ModularFramePipeline::QueueEndNs()`、`TapeCompiler::HasBlit()`、`TapeCompiler::HasOffscreenCommands()` 及各头文件中其余非模板、非 `constexpr`、非 `= default` 的函数实现全部外提至对应同名 `.cpp`，严格对齐 `doc/guide/conventions.md`。

### 4. Java 包单向解耦与命令流原地撤回

1. **消除 `client.renderpearl` 双向包环**：
   - `CommandTape.java`：将模型保活集合中的 `net.minecraft.client.model.geom.ModelPart` 引用类型退化为 `Object`（移除对 `net.minecraft.client.model.geom.ModelPart` 的直接导入）；
   - `RayniumGpuDevice.java` 与 `client.renderpearl` 包：梳理其对 `dev.raynium.client.terrain`、`dev.raynium.client.world`、`dev.raynium.client.pipeline` 及 `net.minecraft.client.renderer.LevelRenderer` 的直接字段持有与导入，通过提取窄回调接口或将世界级协调状态上移至 `client.pipeline` / `client.world` 装配层，确保 `client.renderpearl` 作为纯粹的 RenderPearl 后端与命令带编码层单向被上层世界/地形特性消费。
2. **`CommandTape.cancelWindowBlit()` 原地 `Nop` 化**：
   - 在跨语言命令带协议（Java `CommandTape` 与 C++ `command_tape.cpp` 解码器）中定义 `Opcode 0: Nop`（头部 8 字节含 `opcode = 0` 与 8 字节对齐的 `byteLength >= 8`，解码器直接按 `byteLength` 跳过）；
   - `CommandTape.cancelWindowBlit()` 不再调用 `MemorySegment.copy` 搬移 `surfaceCommandOffset + 24` 之后的全部命令字节，而是直接执行 `storage.commands.storage.set(JAVA_INT, surfaceCommandOffset, 0)` 将原 24 字节 `Blit` 记录原地改写为 24 字节 `Nop`，并清空 `surface` 与 `presentation` 引用，实现 $O(1)$ 零拷贝撤回（同时原已 `retain(source)` 的纹理随该批正常消费释放，不影响引用安全）。

---

## 三、分步实施顺序与验收门禁

### 实施顺序

1. **阶段一（上游同步与构建解耦）**：推进 `native/radray.lock.json` 至落地显式帧事务 `SurfacePresenter` 的新版 `RadRay`；移除 `output_shader.inc` 构建链，完成 C++ 子目录单向重组与 CMake 内部静态目标拆分，外提头文件非 `constexpr` 内联函数。
2. **阶段二（ABI 37 与显式帧事务/读回/唤醒去补丁化）**：升级 `RN_ABI_VERSION = 37` 并删除 `CaptureColor` / `rn_poll_capture` 全链路代码；拆分 `RendererFrontend` 与解耦 `RenderChannel`；接入全新 `SurfacePresenter` 四步显式事务流（`AcquireFrame -> ImportToGraph -> 单趟 RunFrame -> Present / 自包含 Detach`）与 `Wait` 即时 `WakeWorker()`。
3. **阶段三（内存/热路径瘦身与 Java 单向解耦）**：落地 `OutputPassCache`、`SrpPackSource` 摘要查重与双端字节码即用即释、几何池阶梯水位配置、每槽 `128 KiB` 帧计划线性缓冲与不可见纯退役免空提交；完成 Java `client.renderpearl` 解环、`Opcode 0 (Nop)` 原地撤回与 `NativeSurface` 清理。
4. **阶段四（全矩阵验证与当前文档同步）**：补齐/迁移单测，跑通双平台全套门禁，同步更新所属当前文档。

### 验收条件（TDD 门禁）

1. **ABI 37 与单向构建门禁**：
   - Windows（Debug/Release）与 Linux（Debug/Release）CMake 配置与构建零警告通过；`nativeStageDebug` / `nativeStageRelease` 校验 ABI `37` 及精确 `32` 个导出符号通过；
   - 验证在底层静态目标（如 `graph/`）尝试反向包含上层头文件时编译失败，确保物理单向 DAG 生效；`rayniumruntime` 编译期间不再启动 `raynium_shader_pack` 或 `radray_shader_worker`。
2. **Native C++ 单元测试（`test_raynium_terrain`）**：
   - `OutputPass` 测试验证：内置默认包含 `OutputSizes` 单趟绘制正确；通过 `ReplaceShaderPacks` 注入旧版 `raynium:output` 覆盖包时，第一趟执行覆盖材质效果、第二趟复用内置 `Builtin("raynium:output")` 正确缩放（覆盖 RGBA8/BGRA8、非零 mip、翻转与非整倍放缩），且稳态连续帧命中 `OutputPassCache`；
   - `RenderChannel` 独立单元测试、提交进度追踪器 `Wait` 即时唤醒测试（断言 GPU 围栏已完成后等待读回不再承受毫秒级睡眠延迟）、不可见纯退役批次零 GPU 提交测试、几何池阶梯初始水位断言（首帧进入含单一方块与水面的最小场景时几何池总容量不超过 `128 MiB`）全部通过。
3. **Java、RHI 校验与窗口故障回归**：
   - 原调用 `pollCapture` 的全部 JUnit 用例迁至标准 `copyTextureToBuffer` 读回辅助后，`gradlew nativeTestDebug nativeTestRelease test verifyShaderPack testShaderPackTools -Draynium.rhi.validation=true` 全量通过且零跳过（含 Vulkan 故障注入层 512 次连续 `VK_TIMEOUT` / `VK_NOT_READY` 伴有常驻离屏工作单趟 `RunFrame` 验证、D3D12 连续 resize 原地 `ResizeBuffers` 与立即解绑零 `#921` 调试层报错、窗口关闭原地 `Opcode 0` 撤回后尾随离屏命令正常执行验证、稳态 64 帧单次 `rn_submit_frame` 与双 `Storage` 身份约束）；
   - Linux 下分别以 `SDL_VIDEO_DRIVER=x11` 与 `SDL_VIDEO_DRIVER=wayland` 通过窗口协议、连续 `SUBOPTIMAL` 稳定性与隐藏重显测试；
   - 静态扫描确认 `dev.raynium.client.renderpearl` 不再导入 `dev.raynium.client.{terrain,world,pipeline}` 或 `ModelPart`。
4. **实机客户端与文档同步门禁**：
   - Windows D3D12 与 Vulkan 启动真实 Minecraft 客户端，验证连续拖拽改变窗口尺寸、最小化恢复、锁屏/切桌面恢复、F11 全屏切换、VSync 开关免重建切换及 F2 截图全部正常且驱动调试层/验证层零错误；
   - 代码与验证全部通过后，同步更新 `doc/architecture/overview.md`、`doc/architecture/interop.md`、`doc/architecture/native-runtime.md`、`doc/architecture/minecraft-integration.md` 及 `doc/guide/build-test.md`，运行 `python tools/check_docs.py` 与 `git diff --check` 零错误。
