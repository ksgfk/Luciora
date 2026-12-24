> - 适用: 对接上游 RadRay 与 radray_dxc 升级，彻底清理 Raynium 跨平台适配补丁并收敛至 C ABI v34 的架构设计与实施参考
> - 权威: 经用户逐项对齐确认的设计与实施计划，归档时尚未修改源码，不构成当前技术契约；当前实现见 [架构地图](../../architecture/overview.md)、[互操作与加载](../../architecture/interop.md)、[Native runtime](../../architecture/native-runtime.md)、[Shader pack](../../architecture/shader-pack.md) 与 [构建与测试](../../guide/build-test.md)
> - 锚点: `native/CMakeLists.txt`, `native/CMakePresets.json`, `native/dependencies.json`, `native/radray.lock.json`, `native/spirv-reflect.lock.json`, `native/include/raynium/bridge.h`, `native/src/bridge.cpp`, `native/src/platform/shader_compilation.cpp`, `native/src/platform/native_surface.cpp`, `native/src/platform/thread_sync.cpp`, `native/src/platform/utf8_path.cpp`, `native/src/platform/module_allocator.c`, `native/src/abi/runtime_handle.cpp`, `native/src/shader/shader_pack_compiler.cpp`, `native/src/shader/spirv_reflection.cpp`, `native/src/session/render_resources.cpp`, `native/tests/queue_gate.cpp`, `native/tests/vulkan_surface_layer.cpp`, `src/client/java/dev/raynium/bridge/NativePlatform.java`, `src/client/java/dev/raynium/client/renderpearl/SdlNativeSurface.java`, `tools/build_dependencies.py`, `tools/host_platform.py`, `tools/native.py`

# 协同上游 RadRay 的跨平台架构去补丁化收敛计划

## 状态、基线与范围

- **记录日期**：`2026-12-01`
- **当前状态**：**全部上游协同边界与本工程收敛方案已与用户逐项对齐定稿，归档时尚未修改代码**；待上游 RadRay 与 `radray_dxc`（ABI 6）落地更新后，按本计划升级 `native/radray.lock.json` 并完成 Windows + WSL2 Linux 双端验证，随后同步 `AGENTS.md`、`README.md`、`doc/architecture/` 与 `doc/guide/` 当前事实文档。
- **来源**：2026-12-01 对 ABI 33 Linux 适配提交的全量复盘审计，以及与用户的两轮架构取舍对齐结论。
- **核心目标**：
  1. **废除平行第三方构建体系，对齐全动态系统运行库（`/MD` + `/MDd` / `gnu`）**：依托上游统一无全局劫持的静态 `mimalloc`、Linux PIC / 零 `STB_GNU_UNIQUE` 静态包与手动生命周期 `Tracy`，删除本仓复刻的依赖构建工程与构造函数桩文件，Windows 与 Linux 对称使用系统动态运行库；
  2. **切换至 `radray_shader_worker` 子进程编译，彻底清除 `seccomp` 补丁**：主进程（HotSpot JVM）全生命周期不再加载 `dxcompiler`，从根源消除 Linux 下 LLVM 抢占 JVM `SIGSEGV` 信号处理器与 `libdxcompiler.so` 含 `STB_GNU_UNIQUE` 无法卸载的问题；
  3. **清退本仓独立 `SPIRV-Reflect` 锁与手工布局拼装**：切换至 `radray_dxc` ABI 6 内置的预编译 SPIR-V 导入能力（复用内置 `SPIRV-Tools` `IRContext` 与编译器 Schema 10 多阶段合并管线），使 GLSL 转换产出的 SPIR-V 与 HLSL 编译的 DXIL 走同一套 `ReflectShaderFamily` 通道；
  4. **升级 C ABI v34 原生支持 Xlib 表面并收敛交换链状态机**：新增 `RN_SURFACE_XLIB` 对接 SDL3 X11 `Display*`，删除 Java 侧 `libX11-xcb.so.1` 全局 FFM 加载，并将窗口不可呈现跳过与 Wayland 隐藏恢复全部委托给上游 `radray::gpu::SwapChain::SetPresentable(bool)`；
  5. **用 `Fence::Signal` 统一跨平台测试队列门控，极简化 `raynium::platform`**：淘汰约 200 行跨设备外部句柄 `queue_gate`、`RuntimeFenceInterop` 跨库析构跳板及 Vulkan 测试层重复门控，`raynium::platform` 仅保留双线程架构特有的 Win32 窗口线程同步消息泵。

---

## 一、现状补丁复盘与对齐决策映射

| 上轮 Linux 适配中的补丁式实现 | 根本成因 | 对齐确认的收敛方案 |
| --- | --- | --- |
| `native/dependencies.json`、`native/cmake/{static,profiler}-dependency/`、`tools/build_dependencies.py` 自建依赖构建，以及 `module_allocator.c` `__attribute__((constructor))` 与 `bridge.cpp` 裸调 `tracy::*` | 上游原构建假定独立进程 `MI_OVERRIDE=ON`、Windows `-staticcrt` Debug 锁死 `/MT`、Linux 缺 `-fPIC`/`-fno-gnu-unique`/动态 TLS、Tracy 缺手动生命周期 | 上游统一为 `MI_OVERRIDE=OFF` 静态 `mimalloc`（链入动态库时由 `RadRay::core` 自动开启 `mi_option_destroy_on_exit` 释放 2 GiB `page_map` 与 Arena）+ `TRACY_MANUAL_LIFETIME=ON`，Windows 切回 `/MD`（Release）+ `/MDd`（Debug）并移除 `-staticcrt`；Raynium 直接调用上游 `build_third_party.py`，通过 `radray::StartupProfiler`/`ShutdownProfiler` 管理 Profiler 生命周期，删除本地依赖包装工程与 `module_allocator.c`。 |
| `native/src/platform/shader_compilation.cpp` 每次编译起专用线程并挂载手写 x86_64 BPF `seccomp` 过滤器拦截 `SYS_rt_sigaction` | 进程内加载 `libdxcompiler.so` 会注册 LLVM 崩溃信号覆盖 HotSpot `SIGSEGV`，且含 `STB_GNU_UNIQUE` 无法 `dlclose` | 上游构建独立 `radray_shader_worker` 子进程承载 `dxcompiler`，`RadRay::shader::Client` 走长驻管道通信；Raynium 随包分发 worker 与 `dxcompiler`，彻底删除 `shader_compilation.{h,cpp}`。 |
| `native/spirv-reflect.lock.json`、`tools/fetch_spirv_reflect.py`、`native/licenses/spirv_reflect/` 与 `spirv_reflection.{h,cpp}` 手工修改 `ShaderFamilyLayoutDesc` | 上游原编译器仅接受 HLSL 输入，外部 GLSL 转出的标准 SPIR-V 无法生成 Schema 10 元数据产物 | `radray_dxc` 升至 ABI 6，复用内置 `SPIRV-Tools`（`Validator` + `opt::IRContext`）与现有多阶段合并器直接输出标准 Schema 10 `SpirvShaderArtifact`；Raynium 调用 `Client::ImportSpirv` 后统一送入 `ReflectShaderFamily`，删除全部本地 `SPIRV-Reflect` 代码、锁文件与许可证副本。 |
| `SdlNativeSurface.java` 硬编码 `SymbolLookup.libraryLookup("libX11-xcb.so.1", Arena.global())` 调 `XGetXCBConnection`；`native_surface.cpp` 与 `render_resources.cpp` 手写 Win32 客户区检查与 Wayland `_recovery = RN_PRESENT_RECREATE` | 上游仅支持 XCB `NativeSurfaceType::X11`（保留编译期开关），且 D3D12/Vulkan 对不可呈现及 Wayland 隐藏恢复的状态转换未在 RHI 收口 | 上游保留 `X11`（XCB）与 `RADRAY_ENABLE_X11`/`WAYLAND` 开关，新增 `NativeSurfaceType::Xlib` 与 `SwapChain::SetPresentable(bool)`；Raynium 升 ABI 34 新增 `RN_SURFACE_XLIB`，Java SDL X11 直传 `Display* + Window`，C++ 交换链直接转发 `SetPresentable`，删除外层恢复补丁。 |
| `native/tests/queue_gate.cpp` 跨设备原生 D3D12 / Vulkan `OpaqueFd` 导句柄（`llvmpipe` 跳过）、`runtime_handle.{h,cpp}` 私有函数表跳板与 `vulkan_surface_layer.cpp` 重复 `gateGpuBatch` | 上游 `radray::gpu::Fence` 缺少主机侧 `Signal(uint64_t)`，跨库传递含 `radray::string` 的 `ExternalError` 引发异堆释放 | 上游补齐 `Fence::Signal(uint64_t)`；Raynium `queue_gate.cpp` 精简为同设备 `CreateFence` + `Fence::Signal`（同时覆盖 D3D12、硬件 Vulkan 与 `llvmpipe`），删除 `RuntimeFenceInterop` 与层内重复门控；同时用 `radray::Utf8ToPath` 与 `radray::SetCurrentThreadName` 精简 `raynium::platform`。 |

---

## 二、分层详细改造设计

### 2.1 构建系统、Windows `/MD` + `/MDd` 迁移与依赖准备瘦身

1. **待删除的冗余构建资产**：
   - 删除 `native/dependencies.json`；
   - 删除 `native/cmake/static-dependency/CMakeLists.txt` 与 `native/cmake/profiler-dependency/CMakeLists.txt`；
   - 删除 `native/src/platform/module_allocator.c`；
   - 删除 `native/spirv-reflect.lock.json`、`tools/fetch_spirv_reflect.py` 与 `native/licenses/spirv_reflect/`。
2. **统一三元组与 Windows 动态 CRT 契约**：
   - `tools/host_platform.py`：
     - `WINDOWS.crt(config)` 更新为 `'MDd'`（`Debug`）与 `'MD'`（`Release`）；
     - `WINDOWS.triplet(toolchain, config)` 移除 `-mtd` / `-staticcrt` 后缀，统一为 `'windows-x64-clangcl'` 与 `'windows-x64-msvc'`，与 Linux 的 `'linux-x64-gcc'` / `'linux-x64-clang'` 完全对称；
     - 新增 `worker_executable_name` 属性（Windows 为 `'radray_shader_worker.exe'`，Linux 为 `'radray_shader_worker'`）。
   - `tools/build_dependencies.py`：
     - 不再维护自有的 `build_static` / `build_profiler` 包装工程，全平台 Debug/Release（及可选 `--profiler` 包含 `tracy`）统一调用 `external/RadRay/tools/build_third_party.py build --triplet <triplet> --config <Config>` 准备至 RadRay 标准 `SDKs/`（或显式前缀），构建脚本缩减为参数转发与文件锁保护。
   - `native/CMakePresets.json` 与 `native/CMakeLists.txt`：
     - Windows Debug 预设使用 `MultiThreadedDebugDLL`（`/MDd`），Release 预设使用 `MultiThreadedDLL`（`/MD`），传入标准 `RADRAY_DEPENDENCY_TRIPLET`；
     - 移除 `bridge.cpp` 中 `#ifdef _DLL #error` 的静态 CRT 限制，改为校验 Debug 下 `_DEBUG` / `_ITERATOR_DEBUG_LEVEL == 2`、Release 下 `_ITERATOR_DEBUG_LEVEL == 0`；`RAYNIUM_STATIC_CRT` 固定为 `0`（或移除 ABI 静态 CRT 必选断言）；
     - 移除顶层手工追加的 `-fno-gnu-unique`（改由上游 `RadRay` 构建标志内建保障，保留 `tools/native.py` stage 阶段的 `readelf` 零 `UNIQUE` 符号门禁作为结果验证）；
     - 保留 Linux `RAYNIUM_ENABLE_X11` 与 `RAYNIUM_ENABLE_WAYLAND` 选项透传给 `RADRAY_ENABLE_X11` / `RADRAY_ENABLE_WAYLAND`（上游 `RADRAY_ENABLE_X11=ON` 同时启用 XCB 与 Xlib WSI）；
     - 开启 `RADRAY_BUILD_SHADER_WORKER=ON`，编译或安装阶段将 `radray_shader_worker(.exe)` 与 `dxcompiler.dll` / `libdxcompiler.so` 一并归集至输出目录。
   - `tools/native.py`（依赖分类与许可证收集）：
     - Windows `classify_dependencies`：Release 构建允许主库、`radray_shader_worker.exe` 与 `dxcompiler.dll` 导入动态运行库（`vcruntime140.dll`、`vcruntime140_1.dll`、`msvcp140.dll`、`ucrtbase.dll` 及 `api-ms-win-crt-*`），拒绝任何 `*d.dll` 调试运行库混入 Release 包；Debug 构建对应允许 `vcruntime140d.dll`、`vcruntime140_1d.dll`、`msvcp140d.dll`、`ucrtbased.dll`；
     - Linux `classify_dependencies`：同时校验 `librayniumruntime.so`（零 `STB_GNU_UNIQUE`、仅基础系统运行库依赖、严格导出 34 个 `rn_*` 符号）与 `radray_shader_worker` 可执行文件；
     - `collect_licenses` 改为直接从 `external/RadRay/cmake/DependencyCatalog.json` 读取启用组件列表收集许可证（外加 `native/licenses/radray_dxc`），移除 `spirv_reflect`。

### 2.2 C ABI v34、子进程编译接入与 SPIR-V 导入收敛

1. **C ABI 升级至 `RN_ABI_VERSION = 34`（保持 34 个导出函数签名数量不变）**：
   - `native/include/raynium/bridge.h`：
     - `RN_ABI_VERSION` 由 `33u` 升至 `34u`；
     - `rn_surface_type` 枚举扩展 `RN_SURFACE_XLIB`：
       ```c
       typedef enum rn_surface_type {
           RN_SURFACE_WIN32 = 1,
           RN_SURFACE_X11 = 2,      /* XCB: display = xcb_connection_t*, window = xcb_window_t */
           RN_SURFACE_WAYLAND = 3,  /* Wayland: display = wl_display*, window = wl_surface* */
           RN_SURFACE_XLIB = 4      /* Xlib: display = Display*, window = Window */
       } rn_surface_type;
       ```
     - `rn_env_desc`（24 字节大小与对齐不变）：偏移 16 字段重命名为 `const char* compiler_worker_path`（借用 UTF-8 绝对路径，指向随包发布的 `radray_shader_worker` 可执行文件；同目录下放置配套 `dxcompiler.dll` / `libdxcompiler.so`）。
   - 清单与提取（Schema 3 或 `companions` 扩展）：
     - `native-manifest.json` 的 `companions` 同时登记 `radray_shader_worker(.exe)` 与 `dxcompiler.dll` / `libdxcompiler.so`（含 Windows `dxil.dll` / Linux `libdxil.so` 若运行期需要，按实际 `dumpbin`/`readelf` 核定）的相对路径、字节长度与 SHA-256；
     - `NativeLibraryLocator` 首次提取缓存时校验全部伴生文件哈希，并在 Linux 下通过 `Files.setPosixFilePermissions`（或可执行位设置）赋予 `radray_shader_worker` `rwxr-xr-x` 执行权限，随后将 worker 绝对路径传给 `rn_init_env`。
2. **移除 `seccomp` 编译包装并接入子进程 `Client`**：
   - 删除 `native/include/raynium/platform/shader_compilation.h` 与 `native/src/platform/shader_compilation.cpp`；
   - `LazyShaderCompiler` 保存经 `radray::Utf8ToPath` 校验的绝对 worker 路径（及同目录 `dxcompiler` 路径），首次调用 `Get()` 时构造子进程模式的 `radray::shader::Client`；`rn_compile_shader_pack` 直接在调用线程请求 `Client`（管道 I/O 阻塞等待 worker 子进程完成），无需额外新建临时防护线程；`rn_destroy_env` 析构 `shaderCompiler` 即自动关闭管道并回收 worker 子进程。
   - `bridge.cpp` 中环境启停改为：
     - `rn_init_env`：调用 `radray::StartupProfiler()`（失败回滚调用 `radray::ShutdownProfiler()`）；`mimalloc` 卸载回收（`mi_option_destroy_on_exit`）已由 `RadRay::core` 在动态库加载期自动开启，故即便仅加载动态库调用 `rn_get_abi_version` 后直接卸载，或反复加载/卸载测试伴生动态库（`vulkan_surface_layer`、`queue_gate`），也会自动释放 2 GiB `page_map` 与全部 OS Arena；
     - `rn_destroy_env`：工作线程退出后调用 `radray::ShutdownProfiler()`，彻底移除对 `<tracy/Tracy.hpp>` 内部符号的直接调用。
3. **重构 `shader_pack_compiler.cpp` 预编译 SPIR-V 路径**：
   - 删除 `native/include/raynium/shader/spirv_reflection.h` 与 `native/src/shader/spirv_reflection.cpp`；
   - 在 `CompileFamily` 中，当 pass 含有预编译 `"spirv": {"vertex": ..., "pixel": ...}` 时：
     1. HLSL 编译请求仅编译 `ShaderTargetMask::DXIL` 取得 `DxilShaderArtifactView`；
     2. 读取预编译 vertex 与 pixel SPIR-V 字节，调用 `compiler.ImportSpirv(...)` 由子进程 `radray_dxc`（ABI 6）校验并输出标准 Schema 10 `CompileTargetLane`（`ShaderTarget::SPIRV`）；
     3. 用现有 `radray::shader::DecodeSpirvShaderArtifact` 解码为 `SpirvShaderArtifactView` 填入同一个 `ShaderVariantArtifacts` 的 `.SPIRV` 槽位，并将 `lane.Stages` 记入包内；
     4. 一次性调用 `radray::shader::ReflectShaderFamily(reflected, policy)` 完成 DXIL 与 SPIR-V 双车道布局合并、Push Constant 提升与类型校验，删除全部事后手工修补 `ShaderFamilyLayoutDesc` 的代码。

### 2.3 Java 侧 SDL3 表面直连与 Native 交换链瘦身

1. **Java 侧清零 `libX11-xcb.so.1` 动态加载**：
   - `NativeSurface.Type` 新增 `XLIB(4)`（保留 `X11(2)` 对应 XCB 供 C++ 单测或显式 XCB 测试使用）；
   - `SdlNativeSurface.java`：`"x11"` 分支改为直接构造 `new NativeSurface(NativeSurface.Type.XLIB, SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_DISPLAY_POINTER, 0), SDLProperties.SDL_GetNumberProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0), presentable)`，**完整删除私有静态内部类 `X11` 及 `libX11-xcb.so.1` / `XGetXCBConnection` FFM 调用**；
   - `NativePlatform.java`：更新 `validCrt` 为校验 Windows `Debug -> "MDd"`、`Release -> "MD"`，Linux 保持 `"gnu"`，同步更新 `expectedAbiFlags`。
2. **Native 表面与交换链封装极简化**：
   - `native/src/platform/native_surface.cpp`：
     - `ResolveNativeSurface` 新增 `#ifdef RADRAY_ENABLE_X11` 下的 `case RN_SURFACE_XLIB:`，映射为 `radray::gpu::NativeSurfaceHandle{radray::gpu::NativeSurfaceType::Xlib, reinterpret_cast<void*>(desc.display), reinterpret_cast<void*>(desc.window)}`；
     - **删除** `ValidateLiveSurface`、`IsPlatformSurfacePresentable`、`RequiresRecreateAfterHide` 以及 `<windows.h>` 包含。
   - `native/src/session/render_resources.cpp` 与 `renderer.cpp`：
     - `Swapchain` 移除手写状态补丁字段（仅保留表面丢失终态标记或直接透传上游状态），每批在 `AcquireNext` 前调用 `_chain->SetPresentable((batch.flags & RN_BATCH_SKIP_PRESENT) == 0)`，由上游 `SwapChain` 统一返回 `RetryLater`（映射为 `RN_PRESENT_SKIPPED`）、`RequireRecreate`（映射为 `RN_PRESENT_RECREATE`，含 Wayland 隐藏恢复）或 `SurfaceLost`（映射为 `RN_PRESENT_SURFACE_LOST`）。

### 2.4 测试夹具与 `raynium::platform` 收敛

1. **重写 `queue_gate.cpp` 并移除 `RuntimeFenceInterop`**：
   - 删除 `native/include/raynium/abi/runtime_handle.h` 与 `native/src/abi/runtime_handle.cpp` 中的 `ExternalFenceResult` / `RuntimeFenceInterop` 函数表，`rn_runtime` 恢复为纯 `{ Runtime, Renderer, Info }` 结构；
   - `native/tests/queue_gate.cpp` 统一为单一跨平台实现（无 `#ifdef RADRAY_PLATFORM_WINDOWS` 分支、不链接 `d3d12`/`dxgi`/`vulkan`）：持有 `radray::unique_ptr<radray::gpu::Fence>`，`hold == 1` 时调用 `device.CreateFence(0)` 并向队列提交 `WaitFences{fence, 1}`，`hold == 0` 时调用 `fence->Signal(1)` + `queue.Wait()`；
   - `NativeShaderResourcesTest.java` 移除 `"Device cannot export an OpaqueFd timeline semaphore"` 的跳过分支（在 WSL2 `llvmpipe` 上同样实测执行）；
   - `native/tests/vulkan_surface_layer.cpp` 删除专为弥补 `OpaqueFd` 缺失而添加的 `gateGpuBatch` 导出与时间线拦截逻辑。
2. **`raynium::platform` 最终边界**：
   - 删除 `native/include/raynium/platform/utf8_path.h` 与 `native/src/platform/utf8_path.cpp`，全仓调用点改用 `radray::Utf8ToPath`；
   - `native/src/platform/thread_sync.cpp` 移除自实现的 `SetCurrentThreadName`，改调 `radray::SetCurrentThreadName`；保留 `ThreadEvent`（Windows 前端 `MsgWaitForMultipleObjectsEx(..., QS_SENDMESSAGE)` 派发跨线程同步窗口消息，POSIX 条件变量令牌等待），使 `raynium::platform` 只承载真正属于 Raynium 双线程窗口宿主模型的同步职责。

---

## 三、分阶段实施与双端验收路线

| 阶段 | 范围与涉及文件 | 验收标准 |
| --- | --- | --- |
| **`R1` 锁文件升级、构建与 `/MD`+`/MDd` 迁移** | 更新 `native/radray.lock.json`；删除 `dependencies.json`、`static-dependency`、`profiler-dependency`、`module_allocator.c`、`spirv-reflect.lock.json` 与 `fetch_spirv_reflect.py`；更新 `host_platform.py`、`build_dependencies.py`、`CMakeLists.txt`、`CMakePresets.json`、`native.py` 与 `NativePlatform.java` | Windows（`clang-cl`/`msvc`，Debug `/MDd` + Release `/MD`）与 WSL2 Linux（`gcc`/`clang`，Debug + Release）通过 `build_dependencies.py` 与 `nativeStageDebug` / `nativeStageRelease`；Linux 主库零 `STB_GNU_UNIQUE`、零桌面库 `DT_NEEDED`、严格 34 个导出符号。 |
| **`R2` 子进程着色器编译与预编译 SPIR-V 导入切换** | 删除 `shader_compilation.{h,cpp}` 与 `spirv_reflection.{h,cpp}`；升级 ABI 34 `rn_env_desc`、`NativeManifest`、`NativeLibraryLocator`、`LazyShaderCompiler`、`bridge.cpp`、`shader_pack_compiler.cpp`、`gradle/native.gradle` 与 `shader_pack.py` | 双端 `./gradlew generateShaderPack verifyShaderPack testShaderPackTools` 全绿；`NativeShaderCompilerTest` 与 `NativeModShaderCompatTest` 通过，Linux 下验证编译前后 JVM `SIGSEGV` 处理器不变、JVM 进程未加载 `libdxcompiler.so`，且 `librayniumruntime.so` 循环加载/卸载 100+ 次无虚拟内存泄漏。 |
| **`R3` ABI 34 `RN_SURFACE_XLIB`、交换链收敛与 `Fence::Signal` 门控** | 更新 `bridge.h`、`native_surface.cpp`、`render_resources.cpp`、`SdlNativeSurface.java`、`NativeSurface.java`、`NativeSwapchainTest.java`；删除 `RuntimeFenceInterop`，重写跨平台 `queue_gate.cpp` 并清理 `vulkan_surface_layer.cpp` 与 `utf8_path.{h,cpp}` | Windows（D3D12 + Vulkan）与 WSL2 Linux（WSLg X11 与 Wayland 双会话 + Vulkan Validation Layers）下 `./gradlew test vulkanSurfaceTestDebug nativeTestDebug`、`test_raynium_terrain` CTest、`test_mod_shader_compat.py` 与 `test_shader_origins.py` 全部通过（含 `llvmpipe` 下 `reloadsMaterialsWhilePreviousDrawIsHeldOnGpu` 实测通过、X11/Wayland 隐藏与最小化恢复通过）；单平台与双平台合并发行包通过 `native.py verify`。 |
| **`R4` 当前事实文档同步与静态门禁** | 按落地源码同步 `AGENTS.md`、`README.md`、`doc/architecture/{overview,interop,native-runtime,shader-pack}.md` 与 `doc/guide/{build-test,dev-environment,conventions}.md` | `python tools/check_docs.py`、`git diff --check` 与全仓 `clang-format --dry-run --Werror` 零错误。 |
