> - 适用: 查阅窗口接管和帧循环重构的修订原案、数据布局与验收条件
> - 权威: 2026-12-04 用户修订定稿的计划快照。正文保留实施前的状态和判断，落地差异见同日实施记录
> - 锚点: `native/radray.lock.json`, `native/include/raynium/bridge.h`, `src/client/java/dev/raynium/client/renderpearl/RayniumWindowSurface.java`

# Raynium 窗口接管与帧循环全链路重构计划（修订定稿）

> **状态**：已完成全部设计分支对齐（`D1`～`D6`）并合入时序/边界审计修正，待确认后进入代码实施。
> **上游基线**：`native/radray.lock.json` 升级至修订当日锁定的 RadRay 版本（独立 `SwapChainExtension` + `SurfacePresenter` + 三态 `FrameScheduler::RunFrame`）。

---

## 一、已确认的核心架构决策总表

| 编号 | 决策主题 | 定稿结论 |
| --- | --- | --- |
| **D1** | **MC 接入边界与无交换链 ABI** | 保留 `RayniumGpuBackend` + `RayniumGpuDevice` 的 RenderPearl 设备/录制接入，不额外入侵 `Minecraft.renderFrame` 主干；彻底删除 `rn_swapchain`、`NativeSwapchain` 与 `RayniumGpuSurfaceBackend`，新增纯内存窗口状态壳 `RayniumWindowSurface implements GpuSurface`（零原生交换链句柄、零阻塞 `configure`/`acquireNextTexture`/`present`，保留 `submittedBlit` 入队核验守卫）。 |
| **D2** | **底层双执行后端与配置开关** | Native 内部封装双执行策略：默认走**独立渲染线程**（全权包办建链/重建/`WaitForPresent`/`AcquireNext`/构图/录制/`Submit`/`Present`），同时内建 **`RN_ENV_SINGLE_THREAD` 单线程内联模式**（在调用线程直接执行帧消费，且在 `Wait`/`SampleProgress` 中内联推进 `Collect()` 读回发布）；Java 侧同时在 `<gameDir>/config/raynium.json` 新增布尔字段 `"singleThread"`（默认 `false`）并支持 `-Draynium.render.singleThread=true|false` 覆盖。 |
| **D3** | **严格双缓冲 1 帧重叠（2 槽流水线）** | 修复旧 `RenderChannel` 提前释放邮箱容量导致同时存活 3 套 `CommandTape.Storage` 突破池上限的问题：容量在 `RunFrame()` 返回并清除借用输入后（推进 `consumed_sequence` 时）释放；`RayniumCommandEncoderBackend.submit()` 在**回收旧槽后、派发用户回调前**立即安装新 `CommandTape`（安全支持回调重入录制），稳态（非超预算巨帧）严格只存活 **2 套 `Storage` + 2 套 `BatchEnvelope`**。 |
| **D4** | **`SurfacePresenter` 参数、撕裂与防抖缩放** | 启用 `Scaling = Stretch`、`ResizeSettleFrames = 3`、`BackBufferCount = 3`、`QueuedFrameCount = 2`、`PresentWaitTimeoutMs = 100`；VSync 开映射 `Vsync \| Waitable`，VSync 关映射 `AllowTearing \| Waitable`（显式选 `MAILBOX` 则仅 `Waitable`）。`FrameTapePlan::Replay` 传入完整源宽高，`OutputPass` 动态读取后备缓冲实际格式创建 PSO，并在反射确认 `OutputSizes` 成员存在时于常量块偏移 16 写入 `int4(srcW, srcH, dstW, dstH)`（完整兼容旧资源包自定义常量布局），在 3 帧防抖过渡期按比例映射铺满整个后备缓冲。 |
| **D5** | **数据共享与峰值自动回缩** | 严格双槽 CPU 原位借用帧包：Java 在帧包内连续布局 `views`、`worlds`、`captures`、`queries`、`commands`、`uploads`、`instance_uploads`；`dirty_ranges` 在 `rn_submit_frame` 前端同步刷新后立即清空指针；C++ 借用模式下**彻底废除 `BatchEnvelope::Freeze` 的二次内存分配与拷贝**，仅做只读校验，于 `RunFrame()` 返回且清除借用引用后推进 `consumed_sequence` 释放；将 `CommandTape.Stream` 空闲回缩阈值下调至 **`2 MiB`**。 |
| **D6** | **顺带进度返回、固定双跨度序号表与错误分流** | 直接由 `rn_submit_frame` 顺带返回最新进度快照并清理冗余 `pollCompleted()`，常规无读回稳态帧仅 `rn_submit_frame` 1 次 FFM 调用；以固定容量 2 的 `TicketSpan[2]` 映射逻辑 `PacketSequence` 与硬件 `GpuTicket`（`AsyncReadbackQueue` 统一按硬件 `GpuTicket` 判定就绪）；结合 `RunFrame()` 返回值与 `presenter.GetLastStatus()` 精确区分瞬态跳过/离屏补跑与终态错误。 |

---

## 二、全链路时序与职责架构图

```mermaid
sequenceDiagram
    participant MC as "MC 26.3 / Java 主线程"
    participant WS as "RayniumWindowSurface (纯内存壳)"
    participant Exec as "ExecutionSession (渲染线程 或 内联)"
    participant Pipe as "Renderer + ModularFramePipeline + SurfacePresenter"
    participant Sched as "RadRay FrameScheduler"

    Note over MC,Sched: 启动期：Vulkan 下用 1x1 SDL_WINDOW_HIDDEN 探测窗传给 rn_create_runtime 锁定呈现队列族后立即销毁
    MC->>WS: createSurface(sdlWindow, iconified) (仅解析句柄，不绑 Native)
    MC->>WS: 首次 configure(config) -> rn_attach_surface(renderer, &handle)
    loop 每一帧 (Minecraft.renderFrame)
        MC->>WS: configure(按需) / acquireNextTexture()
        Note right of WS: 零 FFM 调用！主线程采样 SDL 像素尺寸、可见性与 VSync
        MC->>MC: Tick + Extract + GameRenderer.render() (录制进双槽帧包 Slot[k])
        opt 窗口可见且宽高非零 (isAcquired == true)
            MC->>WS: blitFromTexture(mainRenderTarget) -> 写入 BlitToSurface(tex, mip)
        end
        MC->>Exec: encoder.submit() -> rn_submit_frame
        Note over MC,Exec: 前端同步刷新 dirty_ranges 并清空其指针；若上一帧未消费完则背压等待；入队返回快照后先回收旧槽、安装新 CommandTape，再触发用户回调
        Exec->>Sched: BeginFrame() (幂等开启/回收当前槽)
        Exec->>Pipe: 校验并编译 TapeCompiler (坏包在取图前直接入终态；ReserveCapture 正常加锁)
        Exec->>Pipe: 配置 SurfacePresenter 宿主状态与离屏开关
        Exec->>Sched: RunFrame() (复用已开启槽 -> 按需 Drain/Recreate -> Acquire -> SetupGraph/Prepare/Record/Submit -> Present)
        alt RunFrame == Skipped 且属瞬态窗口跳过 (RetryLater/RequireRecreate/SurfaceLost)
            opt 本批含必须落地的离屏负载 (命令/上传/地形/读回/查询)
                Exec->>Pipe: 置 Visible=false, HasOffscreenWork=true (保留交换链不销毁)
                Exec->>Sched: 立即复用当前槽补跑一次纯离屏 RunFrame()
            end
        end
        Exec->>Pipe: ClearInput() 结束全部外部输入借用，核对 Presenter 终态错误，推进 consumed/submitted 水位并释放 _busy
    end
    Note over MC,Sched: 关闭期：windowSurface.close() / Window.close -> rn_detach_surface 同步排空并 presenter.Shutdown() -> SDL_DestroyWindow
```

---

## 三、分模块详细改造规格

### 1. C ABI 契约升级（`ABI_VERSION = 36`）

同步更新四处版本常量：[bridge.h](../../../native/include/raynium/bridge.h)、[tools/native.py](../../../tools/native.py)、`NativeBindings.java` 与 [NativeManifest.java](../../../src/client/java/dev/raynium/bridge/NativeManifest.java)。

- **移除项**：
  - 删除不透明句柄 `typedef struct rn_swapchain rn_swapchain;`；
  - 删除导出函数 `rn_create_swapchain`、`rn_resize_swapchain`、`rn_destroy_swapchain`；
  - 删除枚举 `rn_present_outcome`；
  - 从 `rn_batch_desc` 移除 `rn_swapchain* surface`；
  - 从 `rn_wait_result` 移除 `surface_generation`、`surface_recovery_state`、`last_present_outcome`。
- **新增与调整项（总导出函数由 34 个精简为 33 个）**：
  - 新增 `rn_env_flags` 位：`RN_ENV_SINGLE_THREAD = 2u`。
  - 新增通用表面句柄结构 `rn_surface_handle`（24 B）：
    ```c
    typedef struct rn_surface_handle {
        rn_surface_type surface_type; // 0 = 无表面（离屏），1 = Win32，3 = Wayland，4 = Xlib
        uint32_t reserved;
        uint64_t display;
        uint64_t window;
    } rn_surface_handle;
    ```
  - 升级 `rn_runtime_desc`（32 B）：
    ```c
    typedef struct rn_runtime_desc {
        uint32_t struct_size;
        uint32_t reserved;
        rn_surface_handle compatible_surface; // 可选：Vulkan 建设备前探测物理设备与呈现队列族
    } rn_runtime_desc;
    ```
  - 新增表面绑定生命周期入口（解绑幂等）：
    ```c
    RAYNIUM_API rn_status rn_attach_surface(rn_renderer* renderer, const rn_surface_handle* surface) RN_NOEXCEPT;
    RAYNIUM_API rn_status rn_detach_surface(rn_renderer* renderer) RN_NOEXCEPT;
    ```
  - 新增帧级窗口状态描述 `rn_surface_state`（16 B）并内嵌于 `rn_batch_desc`（替代原 8 B `rn_swapchain* surface`，调整 `rn_batch_desc` 静态偏移断言）：
    ```c
    RN_ENUM(rn_surface_state_flags){
        RN_SURFACE_STATE_VISIBLE = 1u,
        RN_SURFACE_STATE_VSYNC = 2u,
        RN_SURFACE_STATE_ALLOW_TEARING = 4u,
        RN_SURFACE_STATE_RECREATE = 8u}; // Wayland 隐藏重显同步后置位一次以强制重建

    typedef struct rn_surface_state {
        uint32_t width;
        uint32_t height;
        uint32_t flags;
        uint32_t reserved;
    } rn_surface_state;
    ```
  - 精简 `rn_wait_result`（40 B）与 `rn_submit_result`（48 B）：
    ```c
    typedef struct rn_wait_result {
        uint64_t consumed_sequence;
        uint64_t submitted_sequence;
        uint64_t completed_sequence;
        uint64_t presented_frames;
        uint32_t flags;
        uint32_t reserved;
    } rn_wait_result;
    ```

---

### 2. Native Session、严格时序与零拷贝借用（`native/`）

1. **双执行后端与内联读回收集（[render_channel.cpp](../../../native/src/session/render_channel.cpp) & [renderer_frontend.cpp](../../../native/src/session/renderer_frontend.cpp)）**：
   - `Threaded` 模式（默认）：保留 `Raynium Render` 线程；新增在途占用标记 `_busy`（`Publish` 置 `true`，`Consume` 退出前由 `MakeScopeGuard` 置 `false` 并 `SignalProgress()`），严格保证渲染线程未结束本轮 `Consume`（无论正常提交、空包跳过还是终态失败）前前端不会覆盖在途帧包。
   - `Inline` 模式（`RN_ENV_SINGLE_THREAD`）：不创建工作线程；`Barrier(task)` 直接执行 `task()`，`Publish(batch)` 直接内联执行 `Consume(batch)`；同时在 `RendererFrontend::SampleProgress()` 与 `RendererFrontend::Wait()`（当硬件 `WaitFence` 返回 `Completed` 时）**内联调用 `Collect()`**，确保无后续 `submit` 的末批时间戳/缓冲读回（如 `getTimestampCalibrationOffset()`）立即完成发布，绝不挂死。
2. **保留 `BeginFrame → 校验解码 → RunFrame` 安全顺序（[renderer.cpp](../../../native/src/session/renderer.cpp) & [modular_frame_pipeline.cpp](../../../native/src/session/modular_frame_pipeline.cpp)）**：
   - 利用 RadRay `RadRay/modules/runtime/src/frame_scheduler.cpp`（第 44 行） 的幂等 `BeginFrame()` 契约（及 `DrainSubmittedCommands()` 第 123 行自动保护已开启当前槽的特性），在 `Renderer::SubmitFrame` 中保持：
     1. `_scheduler->BeginFrame()` 等待回收当前槽，移交退役管线、材质变更与待删模型网格；
     2. 在 `RunFrame()` **之外**执行 `TapeCompiler::PrepareViews` 与 `CompileTape`：非法命令、越界视图或未挂载表面时收到 `BlitToSurface` 均在取图前直接走 `fail()` 将 `renderer` 置入终态（同时取消未提交截图），绝不触发 `FrameScheduler` 的健康设备 `RADRAY_ABORT`；`CompileTape` 内的 `ReserveCapture` 独立获取 `_readbackMutex`，与后续 `RunFrame()` 外围的 `LockReadbacks()` 完全串行无重入死锁。
     3. 配置 `_presenter` 与 `_pipeline` 后调用 `_scheduler->RunFrame()`：`ExtractFrameData` 保持空操作，`SetupGraph` 在 `_presenter && _presenter->HasAcquiredFrame()` 时调用 `_presenter->ImportBackBuffer(graph)`。
3. **精确的呈现状态分流与离屏补跑**：
   - 定义 `hasOffscreenPayload`：本批存在非 `BlitToSurface` 命令、地形视图/网格更新、纹理/缓冲初始上传、宿主缓冲影子写入、材质/模型变更、截图登记或时间戳查询。
   - **纯空包或不可见空包**（无上屏请求且 `!hasOffscreenPayload`）：无需调用 `RunFrame()`，直接走空包完成分支推进序号。
   - **上屏请求批次**（含 `BlitToSurface` 且 `surfaceState` 含 `VISIBLE` 且 `width > 0 && height > 0`）：
     - 若 `surfaceState.flags & RN_SURFACE_STATE_RECREATE`（如 Wayland 隐藏重显），强制触发一次重建标记；
     - 更新 `_presenter->SetConfig(...)`、`_presenter->UpdateHostState({w, h, true})`，置 `_pipeline->SetOffscreenWork(false)`，调用 `const auto run = _scheduler->RunFrame();`；
     - 读取 `const auto surfaceStatus = _presenter->GetLastStatus();`：
       - 若 `run == FrameRunResult::DeviceLost` 或 `surfaceStatus` 为 **`DeviceLost` / `Error` / `Unsupported` / `InvalidArgument`**：若队列已提交（`run == Submitted`）先记录已提交票据（保留已提交事实），随后立即走 `fail()` 进入 `renderer` 终态（完整匹配 `PRESENT_ERROR` / `PREPARE_IMAGE` 等故障测试断言）；
       - 若 `run == FrameRunResult::Skipped`（此时 `surfaceStatus` 必属 `{RetryLater, RequireRecreate, SurfaceLost}` 等瞬态窗口状态）：若 `hasOffscreenPayload == true`，立即置 `_presenter->UpdateHostState({w, h, false})`、`_pipeline->SetOffscreenWork(true)`，复用当前已开启 `FrameSlot` 补跑一次纯离屏 `_scheduler->RunFrame()`；若 `hasOffscreenPayload == false`（纯 `BlitToSurface` 批次遇瞬态 `RetryLater`），直接按无 GPU 提交跳过包处理。
     - 若 `run == FrameRunResult::Submitted` 且 `surfaceStatus` 为 `Success` 或 `Suboptimal`：递增 `presented_frames`。
   - **借用生命周期终点**：上述 `RunFrame()` 完全返回、且调用 `_pipeline->ClearInput()` 清除全部外部输入指针之后，才推进 `consumed_sequence` 并退出 `Consume` 释放 `_busy`（严格遵守 `FrameScheduler::RunFrame` 借用期覆盖 `PresentSubmitted` 返回的契约）。
4. **固定双跨度序号表（`TicketSpan[2]`）与读回口径统一**：
   - 硬件围栏 `_completion` 仅在实际执行 `Queue::Submit` 时递增 `_gpuTicket`（`1, 2, ...`）：
     - `AsyncReadbackQueue`（`MarkSubmitted(_gpuTicket)` 与 `PollCapture(..., _completedGpuTicket)`）、`FrameTimestamps` 与 `FrameReadbacks` **全部统一使用硬件 `_gpuTicket` 口径**，彻底杜绝空包跳过推进公开包序号导致未完成截图误判就绪！
     - 查询池样本 `QueryPoolStorage::Slot` 继续保存公开 `PacketSequence`，在对应 `GpuTicket` 完成且 `Collect()` 失效缓存拷贝 ticks 后才标记 `Available = true`。
   - 因为 `FrameScheduler` 固定为 2 个槽，任意时刻 GPU 在途未完成的 `GpuTicket` **严格不超过 2 个**！`RendererFrontend` 只需用固定数组 `struct TicketSpan { uint64_t GpuTicket; uint64_t MaxPacketSeq; bool HasReadback; }`（容量为 2，零动态分配）：
     - 实际提交 GPU 的包推入或更新当前槽对应的 `TicketSpan{ _gpuTicket, seq, hasReadback }`，推进 `consumed = seq`、`submitted = seq`；
     - 未提交 GPU 的跳过包（纯 `BlitToSurface` 遇 `RetryLater` 或纯空包）：立即推进 `consumed = seq`、`submitted = seq`；若当前无在途未完成 `TicketSpan`（即 `_completedGpuTicket == _lastSubmittedGpuTicket` 且无待发布读回），**直接同步推进 `completed = seq`**；否则原地更新队尾 `_spans.back().MaxPacketSeq = seq`（连续任意多个空包均合并至同一跨度，永不溢出 2 项上限）！
5. **真零拷贝 `BatchEnvelope` 与 `dirty_ranges` 即时消费（[batch_envelope.cpp](../../../native/src/session/batch_envelope.cpp) & [renderer_frontend.cpp](../../../native/src/session/renderer_frontend.cpp)）**：
   - `RendererFrontend::Submit()` 在调用线程同步完成 `desc.dirty_ranges` 的 `FlushMappedRange` 或 `Shadows` 拷贝后，在交给 `BatchEnvelope::Freeze` 前将局部副本的 `dirty_ranges = nullptr; dirty_count = 0;` 清零（移除 `command_tape.cpp` 中冗余的 `dirty_count` 检查），使 Java `NativeRenderer.dirtyRanges` 缓冲仅在 `rn_submit_frame` 调用期内借用，绝不被下一帧提前覆写。
   - `BatchEnvelope::Freeze` 在 `RN_BATCH_BORROW_POOLED` 下不再向 `_arena` 分配或拷贝 `views`、`worlds`、`captures`、`queries`、`commands`、`uploads`、`instance_uploads` 中的任何字节，仅执行只读边界与结构校验。
6. **`OutputPass` 调用点、反射兼容与防抖缩放（[command_tape.cpp](../../../native/src/tape/command_tape.cpp#L708)、[output_pass.cpp](../../../native/src/tape/output_pass.cpp) & [output.hlsl](../../../native/shaders/ui/output.hlsl)）**：
   - 修改 `FrameTapePlan::Replay` 中的 `Blit` 分支：不再传 `std::min(r.Width, desc->Width)`，改为传入完整源尺寸 `(r.Width, r.Height)` 与目标后备缓冲尺寸 `(desc->Width, desc->Height)`。
   - `OutputPassResources::AddPass`：
     - 视口与裁剪框设为完整 `{0, 0, dstWidth, dstHeight}`；
     - PSO 颜色目标格式取 `graph.GetTextureDescriptor(destination)->Format`；
     - 在 `Prepare` 中通过 `FindShaderTypeMember(layout.Types, *entry.TypeIndex, "OutputSizes")` 检查当前挂载的 `raynium:output` 变体是否声明了偏移 16 的 `int4 OutputSizes`：仅当存在该成员（如内置默认包）时写入 `{ srcW, srcH, dstW, dstH }`，否则偏移 `[16..256)` 保持全零，100% 兼容自定义旧资源包。
   - 内置 [output.hlsl](../../../native/shaders/ui/output.hlsl) 在 `OutputSizes.x > 0 && any(OutputSizes.xy != OutputSizes.zw)` 时按 `clamp((pixel * OutputSizes.xy) / OutputSizes.zw, int2(0, 0), OutputSizes.xy - 1)` 映射源坐标（翻转在目标空间计算后或源空间对应翻转），稳态相等尺寸走原路径。

---

### 3. Java Bridge、重入安全与 MC 窗口壳（`src/client/java/`）

1. **`RayniumConfig` 新增 `singleThread`（[RayniumConfig.java](../../../src/client/java/dev/raynium/client/config/RayniumConfig.java)）**：
   - 新增布尔组件 `singleThread`（默认 `false`），兼容无此字段的旧 `raynium.json`，支持 `"singleThread"` JSON 字段与 `-Draynium.render.singleThread=true|false` 覆盖。
2. **Vulkan 隐藏探测窗（[RayniumGpuBackend.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuBackend.java)）**：
   - `createDevice` 在 Vulkan 后端下创建 `1x1` `SDL_WINDOW_HIDDEN` 探测窗（覆盖 Win32、Wayland 与 X11 `Xlib` 探测），传入 `environment.createRuntime(probeSurface)` 后于 `finally` 立即销毁。
3. **`RayniumWindowSurface` 完整生命周期与 `submittedBlit` 守卫**：
   - 直接实现 `GpuSurface`：
     - `supportedPresentModes()` 返回 `List.of(FIFO, IMMEDIATE, MAILBOX)`。
     - `configure(Configuration)`：首次调用执行 `renderer.attachSurface(nativeSurface)`（同一 `renderer` 重复激活第二表面抛 `IllegalStateException`）；记录配置。
     - `isSuboptimal()`：恒返回 `false`。
     - `acquireNextTexture()`：采样窗口可见性与像素尺寸；Wayland 首次或隐藏重显（由 `WindowMixin` 监听 `SDL_EVENT_WINDOW_HIDDEN` / `SHOWN` 标记）执行 `SDL_SyncWindow` 并在重显首帧附带 `RN_SURFACE_STATE_RECREATE`；可见且非零尺寸时置 `acquired = true, blitted = false, submittedBlit = false`。
     - `blitFromTexture(encoder, view)`：校验状态后向 `CommandTape` 录制 `blitToSurface(texture, mip, () -> submittedBlit = true)`，置 `blitted = true`。
     - `present()`：校验 `acquired && blitted && submittedBlit`（若录制了 `blitFromTexture` 却未调用 `encoder.submit()` 就调 `present()`，抛 `IllegalStateException("Blit batch has not submitted")`，防止悬空旧命令带流向后续窗口），随后复位三个标志。
     - `close()`：设备终态时自动释放 `acquired`，否则校验 `!acquired`；若已挂载则调用 `renderer.detachSurface()`（`WindowMixin.close` 同步兜底）。
4. **回调重入安全的严格双槽提交顺序（[RayniumCommandEncoderBackend.java](../../../src/client/java/dev/raynium/client/renderpearl/RayniumCommandEncoderBackend.java) & [NativeRenderer.java](../../../src/client/java/dev/raynium/bridge/NativeRenderer.java)）**：
   - 将 `NativeRenderer` 的进度处理拆分为两步：
     1. **资源槽回收阶段（无外部用户回调）**：在 `enqueueFrame` 返回后，立即根据返回快照中的 `consumed_sequence` 执行已消费 `InFlightBatch.release`（将刚消费完的旧 `CommandTape.Storage` 归还至 `freeStorage`）；
     2. **立即安装新 `CommandTape`**：`RayniumCommandEncoderBackend.submit()` 从 `freeStorage` 取出刚归还的槽位赋值给 `this.tape`（确保编码器已处于可写就绪状态，且全程仅 2 套 `Storage`）；
     3. **派发用户回调阶段**：最后执行 `submitted` / `completed` / `fail` 用户回调——即使回调内重入同一个 `CommandEncoder` 录制并再次 `submit()`，`this.tape` 已就绪且无任何重入冲突；删除原先 `submit()` 末尾多余的 `renderer.pollCompleted()`。
   - `CommandTape.Storage` 内联连续 `viewTable` 流省去 `viewRecords` 拷贝，`CommandTape.Stream` 低用量回缩阈值设为 `2 MiB`。

---

## 四、分阶段实施与带条件验收清单

| 阶段 | 实施内容 | 验收条件 |
| --- | --- | --- |
| **阶段 1：上游锁升级与 Native 呈现闭环重写** | 升级 `native/radray.lock.json`；重写 `RenderChannel`（`_busy` 守卫 + `Inline` 模式及内联 `Collect`）；删除 `raynium::Swapchain` 与 `surface_submission`，落地 `Renderer` / `ModularFramePipeline` 的 `BeginFrame → CompileTape → RunFrame` 流程、`SurfacePresenter` 状态分流与离屏补跑、`TicketSpan[2]` 双轨序号与 `GpuTicket` 读回口径、`BatchEnvelope` 零拷贝与 `dirty_ranges` 即时清零、`OutputPass` 动态格式/`OutputSizes` 反射检查与 `output.hlsl` 缩放；升级 ABI 36 四处常量与导出表。 | Windows Debug/Release 编译与 `tools/native.py stage` 校验 33 个导出符号通过；C++ 原生单测通过，内置着色器包重编验包通过。 |
| **阶段 2：Java Bridge、配置与 `RayniumWindowSurface` 重写** | 删除 `NativeSwapchain.java` 与 `RayniumGpuSurfaceBackend.java`；更新 `NativeManifest` / `NativeBindings` / `NativeEnvironment` / `NativeRuntime` / `NativeRenderer`（拆分槽回收与用户回调）；`RayniumConfig` 新增 `singleThread`；`RayniumGpuBackend` 接入 Vulkan 隐藏探测窗；实现 `RayniumWindowSurface`（含 `submittedBlit` 守卫与 Wayland 重显标记）、精简 `WindowMixin`、落地 `CommandTape` 内联 `viewTable` 与 `2 MiB` 回缩及重入安全的 `submit()`。 | Java 全模块编译零警告；配置解析测试覆盖新旧 `raynium.json` 与 `-Draynium.render.singleThread`。 |
| **阶段 3：测试套件迁移、边界回归与性能条件核验** | 迁移并扩充测试套件：① **输出缩放与兼容**：用四角异色图案 + 非零 mip + 仅含 16B `OutputRegion` 的旧自定义包验证放大、缩小（3 帧防抖期）与停稳重建无裁切/无未初始化边缘；② **序号与故障**：覆盖纯 blit 遇 `RetryLater`、GPU 挂起期间连续提交 >4 个空包后再截图轮询（验证未完成截图绝不早熟）、`PRESENT_ERROR` / `PREPARE_IMAGE` / 坏包前置终态；③ **单线程与重入**：覆盖 `RN_ENV_SINGLE_THREAD` 下末批孤立时间戳等待（`getTimestampCalibrationOffset`）零挂起，以及在 `onCompleted` 回调中用同一 `CommandEncoder` 再次录制提交；④ **平台与稳态指标**：覆盖 Win32（及 Linux 环境下的 X11 探测窗、Wayland 同尺寸隐藏重显），断言在预热后、无挂起读回且单批不超过 `MAX_IDLE_BYTES` 的稳态帧中，每帧仅下调 1 次 `rn_submit_frame` 且 `CommandTape.Storage` 实例数严格不超过 2。 | Windows D3D12 与 Vulkan 全量 `native` / `vulkan-surface-fault` 测试通过；实机客户端验证拖拽缩放、最小化恢复、F11 全屏、VSync 切换与截图正常。 |
| **阶段 4：仓库事实文档同步** | 对照最终落地源码按 `raynium-doc` 同步更新 `doc/architecture/{overview,interop,native-runtime,minecraft-integration}.md` 及配置说明。 | `python tools/check_docs.py` 与 `git diff --check` 零错误。 |

## 归档来源

原文件为用户提供的 Antigravity 计划 `raynium_frameloop_redesign.md`，文件创建于 2026-12-03，修订于 2026-12-04。归档日期为 2026-12-04。归档时将机器路径改为仓库相对路径或上游源码定位，将依赖修订号改为锁文件引用。原方案的 D1 至 D6、时序图、接口和阶段验收保留。执行结果见[实施与验收](2026-12-04-frameloop-redesign-implementation.md)。
