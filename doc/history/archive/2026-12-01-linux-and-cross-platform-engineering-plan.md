> - 适用: 实施 Raynium Linux x86_64 适配与全链路跨平台工程化重构时的架构契约、阶段划分与双端验收参考
> - 权威: 经用户逐项对齐确认的设计与实施计划，归档时尚未修改源码，不构成当前技术契约；当前实现见 [架构地图](../../architecture/overview.md) 与 [构建与测试](../../guide/build-test.md)
> - 锚点: `build.gradle`, `gradle/native.gradle`, `native/CMakeLists.txt`, `native/CMakePresets.json`, `native/dependencies.json`, `native/radray.lock.json`, `native/include/raynium/bridge.h`, `native/src/bridge.cpp`, `native/src/session/render_channel.cpp`, `native/src/session/render_resources.cpp`, `src/client/java/dev/raynium/bridge/*.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuSurfaceBackend.java`, `tools/native.py`, `tools/build_dependencies.py`, `tools/shader_pack.py`, `tools/benchmark.py`, `tools/validate_visual.py`

# Linux 适配与跨平台工程化迁移计划

## 状态、基线与范围

- **记录日期**：`2026-12-01`
- **当前状态**：**全部架构与工程取舍已与用户逐项对齐定稿，归档时尚未修改代码**；待按本计划完成实施并通过 WSL2 Linux + Windows 双端验证后，再同步更新 `AGENTS.md`、`README.md`、`doc/architecture/` 与 `doc/guide/` 对应当前事实文档。
- **上游基线**：对接 RadRay 2026-12-01 Linux 跨平台工程化基线（精确修订由更新后的 `native/radray.lock.json` 锁定）及 RadRay DXC SDK `1.9.2609.radray.4`。
- **来源**：2026-12-01 当前工作树全量源码审计、RadRay 跨平台基线差异核查、本机 WSL2（`Ubuntu-26.04`，OpenJDK 25、GCC 15、WSLg X11/Wayland、Mesa Vulkan 1.4 `llvmpipe`）实证探测，以及与用户的 8 项工程决策对齐结果。
- **核心工程目标**：
  1. **严守平台抽象单向分层，拒绝散落条件判断**：在 Native C++（`raynium::platform`）、Java（`dev.raynium.bridge.NativePlatform` 与 SDL 表面提取层）、Python（`tools/host_platform.py`）三层分别建立单一职责的宿主平台抽象，彻底消除业务层散落的 `_WIN32`/`__linux__`、`os.name` 字符串拼接与 `if (windows)` 特判；
  2. **C ABI v33 表面同构与无竞态呈现控制**：将交换链描述符升级为与 `radray::gpu::NativeSurfaceHandle` 严格同构的 `{ surface_type, display, window }`，在持有 SDL3 窗口的 Java 层完成 Xlib `Display*` 到 `xcb_connection_t*` 的转换，并通过批次标志 `RN_BATCH_SKIP_PRESENT` 有序传递窗口不可呈现状态；
  3. **JVM `dlopen` 安全的 ELF 构建与静态依赖隔离**：Linux 下 Debug/Release 第三方静态库统一以独立前缀开启 `-fPIC`、`-fno-gnu-unique` 编译，`mimalloc` 关闭全局符号覆盖（`MI_OVERRIDE=OFF`）并启用动态 TLS（`MI_LOCAL_DYNAMIC_TLS=ON`），主库通过隐藏可见性与版本脚本严格只暴露 34 个 `rn_*` C ABI 入口；
  4. **外部源码锁定与多平台分发闭环**：将原本隐式依赖宿主机 `$ENV{VULKAN_SDK}/Source/SPIRV-Reflect` 的反射库纳入锁文件与恢复脚本管理；打通单平台带后缀分发包与双平台合并胖包的构建、许可证收集和完整性校验；
  5. **全链路测试夹具与性能/视觉脚本跨平台化**：统一改造 C++ 单测、Vulkan 故障注入层、跨平台 GPU 队列门控测试库、JUnit `@Tag("native")` 参数化测试，以及 `shader_pack.py`、`test_mod_shader_compat.py`、`benchmark.py`、`validate_visual.py`、`gpu_memory.py`。

---

## 一、现状审计、实证探测结论与用户确认决策

### 1.1 上游 RadRay 基线变更与 WSL2 实证探测结论

1. **RadRay 接口与构建契约变更**：
   - `radray::gpu::SwapChainDescriptor::NativeHandler` 已移除，替换为值语义 POD 结构 `Surface`（`radray::gpu::NativeSurfaceHandle{Type, Display, Handle}`），支持 `Win32`、`X11`（`xcb_connection_t*` + `xcb_window_t`）、`Wayland`（`wl_display*` + `wl_surface*`）与 `Metal`。
   - `radray::gpu::OwnedExternalHandle(uintptr_t)` 构造已替换为显式 `OwnedExternalHandle(BorrowedExternalHandle)`（`BorrowedExternalHandle::Win32(handle)` / `BorrowedExternalHandle::Fd(fd)`）。
   - `RadRay::core` 新增自包含 `<radray/platform.h>`（统一提供 `RADRAY_PLATFORM_WINDOWS`、`RADRAY_PLATFORM_LINUX`、`RADRAY_PLATFORM_POSIX` 等宏）与零分配 RFC 3629 校验函数 `radray::IsValidUtf8(std::string_view)`。
   - `RadRay::gpu_impl` 新增编译期可选开关 `RADRAY_ENABLE_X11` 与 `RADRAY_ENABLE_WAYLAND`（Linux 默认开启，全部关闭时支持纯无头 Vulkan 构建）。

2. **Linux ELF 链接、DXC 伴随库与 WSL2 驱动实证结论**：
   - **DXC 伴随库最小集**：在 WSL2 下实测 `dxc-linux-x64-1.9.2609.radray.4` 中的 `lib/libdxcompiler.so`，其 `DT_NEEDED` 仅依赖系统 `libc.so.6`、`libstdc++.so.6`、`libgcc_s.so.1`、`libm.so.6` 与 `ld-linux-x86-64.so.2`，不包含任何对 `libdxil.so` 的引用；在移除 `libdxil.so` 的独立临时目录中实测 DXIL（`-T vs_6_0`）与 SPIR-V（`-spirv -T vs_6_0`）编译均完整通过。因此 Linux 载荷与 Windows 对称，仅需部署单个伴随库 `libdxcompiler.so`。
   - **`STB_GNU_UNIQUE` 与 `dlclose` 驻留行为**：GCC 默认对内联函数静态局部对象与模板静态成员生成 `STB_GNU_UNIQUE` 绑定，glibc 动态加载器遇到此类符号会将模块标记为不可卸载（`DF_1_NODELETE`）。对自有 `librayniumruntime.so` 及其静态依赖开启 `-fno-gnu-unique` 可确保 `Arena.close()` 真正卸载并重置 `bridge.cpp` 全局单例状态；而预编译的 `libdxcompiler.so` 含有 4 个上游 `STB_GNU_UNIQUE` 符号——实测首次编译前 `dlopen(..., RTLD_LAZY | RTLD_NOLOAD)` 返回空（冷启动按需加载成立），一旦触发在线编译并排空工作线程后，`dlclose` 返回成功但镜像在 glibc 下保持常驻。此外，`RTLD_NOLOAD` 命中已加载模块时会递增引用计数，探测辅助函数必须在非空时立即配对调用 `dlclose`。
   - **WSL2 Vulkan 设备与外部围栏边界**：当前 WSL2 `Ubuntu-26.04` 环境提供 WSLg（`DISPLAY=:0`、`WAYLAND_DISPLAY=wayland-0`）与 Mesa Vulkan 1.4.335 `llvmpipe`（支持 `VK_KHR_swapchain`、`VK_KHR_line_rasterization` 与 Timeline Semaphore，RadRay Vulkan 物理设备枚举已允许 CPU 设备参与功能测试）；但实测 `llvmpipe` 对 Timeline Semaphore 的 `VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT` 特性位返回 `0x0`。因此 Vulkan 在途队列门控由两条互补路径覆盖：`VulkanSurfaceFaultTest`（`libsurface_test.so` 层内原生 Timeline Semaphore 门控，覆盖含 `llvmpipe` 在内的全部驱动）与跨平台 `raynium_queue_gate`（硬件驱动支持 `OpaqueFd` 时验证跨设备 FD 导入，软件设备按能力查询显式跳过）。

### 1.2 用户对齐确认的 8 项核心工程决策

| 决策维度 | 备选方案权衡 | 用户确认方案 |
| --- | --- | --- |
| **1. C ABI 表面与 X11 句柄转换边界** | 若在 C++ 层做 Xlib `Display*` → `xcb_connection_t*` 转换，会导致 C ABI 的 `X11` 表面语义变成 Xlib，与 RadRay `NativeSurfaceHandle` 的 XCB 契约分裂，且迫使 `librayniumruntime.so` 处理 `libX11-xcb` 动态加载 | **Java SDL 层转 XCB**：Java 窗口适配层在 X11 会话下用 FFM 按需调用 `libX11-xcb.so.1` 的 `XGetXCBConnection`，使 `rn_swapchain_desc` 与 `radray::gpu::NativeSurfaceHandle` 严格同构，`librayniumruntime.so` 零 SDL/Xlib 耦合 |
| **2. 窗口可呈现状态（`IsPresentable`）同步** | Wayland `wl_surface*` 无客户端可见性/最小化/零尺寸反查接口；若新增独立 C ABI 函数跨线程改写原子状态，既增加导出入口又存在批次与状态乱序窗口 | **随批次标志传递**：在 `rn_batch_desc.flags` 新增 `RN_BATCH_SKIP_PRESENT`，Java 提交前综合 SDL 窗口隐藏/最小化/零像素尺寸与 `iconified` 置位；worker 照常执行离屏 RDG 并跳过 `AcquireNext`/`Present` 返回 `RN_PRESENT_SKIPPED`（Windows 保留 `HWND` 复核兜底），维持 34 个导出入口 |
| **3. Native 平台层组织与桌面协议开关** | 业务文件内直接堆叠 `#ifdef` 会迅速腐化可维护性；固定强制开启双协议则无法在纯无头容器或单协议环境编译 | **独立 `platform` 层 + 可选协议开关**：新增 `native/{include/raynium,src}/platform/` 1:1 配对封装系统原语，业务代码清零裸 `_WIN32`/`__linux__`；CMake 暴露 `RAYNIUM_ENABLE_X11`/`RAYNIUM_ENABLE_WAYLAND`（Linux 默认全开并透传 RadRay） |
| **4. `SPIRV-Reflect` 源码依赖管理** | `$ENV{VULKAN_SDK}/Source/SPIRV-Reflect` 在 Linux 系统包环境不存在，且不同机器 SDK 版本漂移会改变 `RAYNIUM_BUILD_ID` | **锁文件 + 脚本恢复**：新增 `native/spirv-reflect.lock.json`（对齐 `vulkan-sdk-1.4.363.0`）与恢复脚本拉取至 `external/SPIRV-Reflect`，同时保留 `-DRAYNIUM_SPIRV_REFLECT_SOURCE` 本地覆盖 |
| **5. Linux 工具链与静态依赖构建** | RadRay 自带 `build_third_party.py` 在 Linux 默认不开启 `-fPIC`、不禁用 `STB_GNU_UNIQUE` 且开启 `MI_OVERRIDE=ON`，直接链接进 `.so` 会失败或污染宿主 JVM `malloc` | **默认 `gcc` + 统一独立前缀构建**：Linux 支持 `gcc`/`clang`（默认 `gcc`），Debug 与 Release 统一由 `tools/build_dependencies.py` 构建到独立前缀，注入 `-fPIC`、`-fno-gnu-unique` 及 `mimalloc` 非覆盖动态 TLS 配置，统一校验 `dependency-build.json` |
| **6. Mod 分发包打包形态** | 仅支持单平台或覆盖原文件名不利于双平台构建产物区分与通用发布包组装 | **平台后缀包 + 支持多平台合并**：JAR 内按 `natives/<platform>/` 隔离；单机 `packageNativeMod` 默认产出 `raynium-<version>-<platform>.jar`，同时让 `tools/native.py package/verify` 支持传入多平台 stage 合并生成通用多平台 JAR |
| **7. 测试夹具与自动化脚本范围** | 若只改核心构建而搁置 `queue_gate`、`benchmark.py`、`validate_visual.py`，Linux 将长期缺乏对等回归门禁 | **全链路测试与脚本统一改造**：一次性交付 Java `NativePlatform`、Python `host_platform`、跨平台 `raynium_queue_gate`、`libsurface_test.so` 及跑图/视觉验证/着色器兼容脚本改造 |
| **8. WSL2 环境准备与构建输出位置** | 跨文件系统软链虽可减少 9P I/O，但会引入路径解析特例并偏离真实原位构建路径 | **允许装包 + 原位构建**：实施阶段使用 `wsl -u root apt-get` 安装缺失开发包，源码与 `build/` 保持工作区原位，确保双端路径与脚本行为完全一致 |

---

## 二、分层工程架构设计契约

### 2.1 外部源码锁定与跨平台依赖构建体系

1. **锁文件与离线友好的源码恢复（`native/radray.lock.json`、`native/spirv-reflect.lock.json`、`tools/fetch_radray.py`）**：
   - 更新 `native/radray.lock.json` 至 RadRay 2026-12-01 Linux 跨平台基线提交。
   - 新增 `native/spirv-reflect.lock.json`（`schemaVersion: 1`，记录 KhronosGroup `SPIRV-Reflect` HTTPS 仓库地址与对应 `vulkan-sdk-1.4.363.0` 标签的 40 位提交 ID）。
   - 新增 `tools/fetch_spirv_reflect.py`（或抽离共用 Git 检出校验核心供 `fetch_radray.py` 与 `fetch_spirv_reflect.py` 复用，保持现有 `python tools/fetch_radray.py restore|status` 命令行兼容）：严格沿用“禁止自动联网、拒绝符号链接/联接重定向、保护未提交改动、浅克隆指定提交并校验 Git 对象类型”契约，默认恢复至 `external/SPIRV-Reflect`。
   - `native/CMakeLists.txt` 将 `RAYNIUM_SPIRV_REFLECT_SOURCE` 默认指向 `${RAYNIUM_ROOT}/external/SPIRV-Reflect`（当使用默认托管目录时强制核对 `native/spirv-reflect.lock.json` 的 `HEAD` 一致性；显式传入 `-DRAYNIUM_SPIRV_REFLECT_SOURCE=<path>` 覆盖时输出状态提示并跳过锁校验，与 `RADRAY_SOURCE_DIR` 机制完全对称），彻底移除对 `$ENV{VULKAN_SDK}` 的隐式耦合。
   - `.gitignore` 忽略 `/external/SPIRV-Reflect/`（或统一忽略 `/external/*`）。

2. **依赖配方与 `tools/build_dependencies.py` 跨平台重构（`native/dependencies.json`、`native/cmake/debug-dependency/CMakeLists.txt`）**：
   - `native/dependencies.json` 扩展为显式平台感知结构：
     - 公共包：`fmt`、`magic_enum`、`eigen`、`sigslot`、`stdexec`、`spdlog`、`xxHash`、`yyjson`、`pugixml`、`mimalloc`、`Vulkan-Headers`、`volk`、`VulkanMemoryAllocator`、`googletest`；
     - Windows 专属包（通过 `platformPackages.windows` 声明）：`DirectX-Headers`、`D3D12MemoryAllocator`；
     - 工具链映射按平台划分：`windows` 为 `{"clang-cl": "clang-cl", "msvc": "cl"}`，`linux` 为 `{"gcc": {"c": "gcc", "cxx": "g++"}, "clang": {"c": "clang", "cxx": "clang++"}}`；
     - Linux 公共 CMake 与包选项：`CMAKE_POSITION_INDEPENDENT_CODE=ON`，C/C++ 编译标志附加 `-fno-gnu-unique`；`mimalloc` 在 Linux Debug 与 Release 下统一固定 `MI_OVERRIDE=OFF`、`MI_BUILD_SHARED=OFF`、`MI_BUILD_TESTS=OFF`、`MI_LOCAL_DYNAMIC_TLS=ON`。
   - 构建路径与三元组规范：
     - **Windows**：保持现有语义不变——Debug 使用 `build/native-dependencies/windows-x64-<clangcl|msvc>-mtd`（`/MTd`），Release 调用 RadRay `build_third_party.py` 准备 `windows-x64-<clangcl|msvc>-staticcrt`（`/MT`）。
     - **Linux**：Debug 与 Release **统一**通过自有包装工程（将 `native/cmake/debug-dependency` 重命名或泛化为 `native/cmake/static-dependency`，校验 Linux x86_64、`PIC=ON` 与单配置 Debug/Release）构建至 `build/native-dependencies/linux-x64-<gcc|clang>/<Debug|Release>`，生成并落盘 `dependency-build.json`（记录 `platform`、`crt: "gnu"`、`configuration`、`toolchain`、`radrayCommit`、`pic: true` 与实际 `packages` 列表）。
     - **Tracy 可选依赖（`--profiler` / `--profiler-only`）**：输出路径升级为按平台隔离 `build/native-dependencies/tracy/<platform>/<toolchain>/<Config>`，Linux 下同样注入 `CMAKE_POSITION_INDEPENDENT_CODE=ON` 与 `-fno-gnu-unique`。
   - 并发互斥锁由 `tools/host_platform.py` 统一提供文件锁上下文管理器（Windows 用 `msvcrt.locking`，POSIX 用 `fcntl.flock(LOCK_EX | LOCK_NB)`）。

3. **CMake 主工程与预设矩阵（`native/CMakeLists.txt`、`native/CMakePresets.json`、`native/rayniumruntime.version`）**：
   - **平台与架构门控**：接受 `Windows`（`MSVC` ABI：`clang-cl` / `cl`，`x64`）与 `Linux`（`GNU` / `Clang`，`x86_64`），拒绝其他平台或 32 位构建。
   - **Linux 编译期桌面协议开关**：
     ```cmake
     if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
         option(RAYNIUM_ENABLE_X11 "Enable X11 (XCB) Vulkan WSI support" ON)
         option(RAYNIUM_ENABLE_WAYLAND "Enable Wayland Vulkan WSI support" ON)
     endif()
     ```
     透传设置 `RADRAY_ENABLE_D3D12`（Windows `ON` / Linux `OFF`）、`RADRAY_ENABLE_VULKAN ON`，Linux 下将 `RADRAY_ENABLE_X11` / `RADRAY_ENABLE_WAYLAND` 同步设为 `RAYNIUM_ENABLE_*`。
   - **PIC、符号可见性与版本脚本**：
     - 全局设置 `set(CMAKE_POSITION_INDEPENDENT_CODE ON)`（覆盖 `raynium_spirv_reflect` 与 `add_subdirectory` 引入的 `radraycore`、`radraygpu_impl`、`radrayshader`、`radrayruntime`）。
     - Linux 下为自有静态/动态目标与 RadRay 子目录统一注入 `-fno-gnu-unique`；`rayniumruntime` 设置 `CXX_VISIBILITY_PRESET hidden`、`C_VISIBILITY_PRESET hidden`、`VISIBILITY_INLINES_HIDDEN ON`，并挂载链接器版本脚本 `native/cmake/rayniumruntime.map`：
       ```text
       {
         global:
           rn_*;
         local:
           *;
       };
       ```
       从链接器层面杜绝 `mimalloc`、`fmt`、`spdlog`、`yyjson`、`SPIRV-Reflect` 或 C++ 内联模板符号泄露到宿主 JVM 全局符号表。
     - 编译告警基线：Windows 保持 `/EHsc /W4 /permissive- /Zc:preprocessor /utf-8`；Linux GCC/Clang 启用 `-Wall -Wextra -Wpedantic`（对外部头按 `SYSTEM` 包含隔离告警）。
   - **伴随 DXC 部署与安装规则**：
     - Windows 复制 `${RADRAY_DXC_ROOT}/bin/dxcompiler.dll` 到 `${CMAKE_CURRENT_BINARY_DIR}/bin/dxcompiler.dll`；
     - Linux 复制 `${RADRAY_DXC_ROOT}/lib/libdxcompiler.so` 到 `${CMAKE_CURRENT_BINARY_DIR}/bin/libdxcompiler.so`，`rayniumruntime` 使用 `LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"`；
     - `native/cmake/native-build.json.in` 参数化 `"platform": "@RAYNIUM_PLATFORM@"`（`"windows-x86_64"` 或 `"linux-x86_64"`）与 `"abiVersion": @RAYNIUM_ABI_VERSION@`（`33`），Linux 下 `RAYNIUM_CRT` 设为 `"gnu"`；所有构建开关（含 Linux `RAYNIUM_ENABLE_X11` / `RAYNIUM_ENABLE_WAYLAND`）纳入 `RAYNIUM_BUILD_ID` 哈希输入。
   - **CMake 预设矩阵（`native/CMakePresets.json`）**：
     - 保留既有 4 个 Windows 预设（`win-x64-debug`、`win-x64-release`、`win-x64-debug-msvc`、`win-x64-release-msvc`），加上 `condition` 限定 `hostSystemName == "Windows"`；
     - 新增 4 个对称 Linux 预设（限定 `hostSystemName == "Linux"`）：
       - `linux-x64-debug` / `linux-x64-release`（GCC：`gcc` / `g++`，`binaryDir` 为 `build/native/linux-x64-gcc/<Debug|Release>`）；
       - `linux-x64-debug-clang` / `linux-x64-release-clang`（Clang：`clang` / `clang++`，`binaryDir` 为 `build/native/linux-x64-clang/<Debug|Release>`）。

---

### 2.2 Native C++ 平台隔离层（`raynium::platform`）与 RadRay 接口升级

严格遵守仓库 C++ 规范（1:1 `.h`/`.cpp` 配对、禁止默认构造后 `Init` 二段式初始化、可失败构造走 `static Create`、容器优先显式使用 `radray::*`、业务层零裸平台宏）：

1. **平台宏门控准则**：
   - 纯 C 公开头 `native/include/raynium/bridge.h` 不引入 C++ 头，仅在定义 `RAYNIUM_API` 处判断 `#if defined(_WIN32)`（Windows 用 `__declspec(dllexport/dllimport)`，其余平台用 `__attribute__((visibility("default")))`）。
   - 全部 C++ 头与源文件统一 `#include <radray/platform.h>`：OS 分支只用 `RADRAY_PLATFORM_WINDOWS` / `RADRAY_PLATFORM_LINUX` / `RADRAY_PLATFORM_POSIX`，图形后端与桌面协议分支只用 `RADRAY_ENABLE_D3D12` / `RADRAY_ENABLE_VULKAN` / `RADRAY_ENABLE_X11` / `RADRAY_ENABLE_WAYLAND`。

2. **新增 `native/include/raynium/platform/thread_sync.h` 与 `native/src/platform/thread_sync.cpp`**：
   - 将 `RenderChannel` 所需的两类平台线程设施收敛为 RAII 类型：
     - `void SetCurrentThreadName(std::string_view name) noexcept`：Windows 调用 `SetThreadDescription`（经 `radray::ToWideChar`），Linux 调用 `pthread_setname_np(pthread_self(), truncated15Chars)`。
     - `class ThreadEvent`（通过 `static radray::Nullable<ThreadEvent> Create()` 或 `unique_ptr` 创建）：
       - `void Signal() noexcept`；
       - `void WaitWorker(uint32_t timeoutMs) noexcept`（供 `Raynium Render` 工作线程等待 `Wake` 事件，支持 `kInfiniteTimeout` 与毫秒轮询超时）；
       - `bool WaitFrontend(int64_t timeoutNs) noexcept`（供前端所有者线程等待 `Progress` 事件：Windows 内部执行 `MsgWaitForMultipleObjectsEx(..., QS_SENDMESSAGE, MWMO_INPUTAVAILABLE)` 并在收到跨线程同步窗口消息时执行 `PeekMessageW(..., PM_NOREMOVE | PM_QS_SENDMESSAGE)`；POSIX 内部使用 `std::mutex` + `std::condition_variable` 配合布尔代数/令牌谓词精确超时等待）；
       - `void PumpFrontendMessages() noexcept`（Windows 派发待处理同步 `SendMessage`，POSIX 为空操作）。
   - 重构后的 `native/src/session/render_channel.cpp` 完全移除 `<windows.h>`、`HANDLE` 与 `#pragma warning`，SPSC 邮箱、屏障（`BarrierSlot`）与 `ProgressWaiters` 快路径保持平台无关且行为一致。

3. **新增 `native/include/raynium/platform/native_surface.h` 与 `native/src/platform/native_surface.cpp`**：
   - 负责将 `rn_swapchain_desc` 解析校验为 `radray::gpu::NativeSurfaceHandle` 并提供平台级附加校验：
     - `std::optional<radray::gpu::NativeSurfaceHandle> ResolveNativeSurface(const rn_swapchain_desc& desc) noexcept`：
       - `RN_SURFACE_WIN32`（仅 `RADRAY_PLATFORM_WINDOWS` 下合法）：要求 `desc.display == 0`、`desc.window != 0` 且 `IsWindow(reinterpret_cast<HWND>(desc.window))`，映射为 `{NativeSurfaceType::Win32, nullptr, reinterpret_cast<void*>(desc.window)}`；
       - `RN_SURFACE_X11`（仅 `RADRAY_ENABLE_X11` 下合法）：要求 `desc.display != 0`（`xcb_connection_t*`）且 `desc.window != 0` 且 `desc.window <= UINT32_MAX`（`xcb_window_t` 32 位 XID），映射为 `{NativeSurfaceType::X11, reinterpret_cast<void*>(desc.display), reinterpret_cast<void*>(static_cast<uintptr_t>(desc.window))}`；
       - `RN_SURFACE_WAYLAND`（仅 `RADRAY_ENABLE_WAYLAND` 下合法）：要求 `desc.display != 0`（`wl_display*`）且 `desc.window != 0`（`wl_surface*`），映射为 `{NativeSurfaceType::Wayland, reinterpret_cast<void*>(desc.display), reinterpret_cast<void*>(desc.window)}`；
       - 其他组合统一记录错误日志并返回 `std::nullopt`。
     - `bool ValidateLiveSurface(const radray::gpu::NativeSurfaceHandle& surface) noexcept`：Windows 复核 `IsWindow(hwnd)`，Linux 校验 `surface.IsValid()`。
     - `bool IsPlatformSurfacePresentable(const radray::gpu::NativeSurfaceHandle& surface) noexcept`：Windows 复核 `IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetClientRect(hwnd, &bounds)` 非空（兜底批次入队后窗口被异步最小化）；Linux 返回 `true`（由前端随批次有序传入的 `RN_BATCH_SKIP_PRESENT` 主导）。
   - `native/src/session/render_resources.cpp` 移除 `<Windows.h>`，`Swapchain` 持有 `radray::gpu::NativeSurfaceHandle _surface`（替代原 `uint64_t _hwnd`），`Resize` 校验新描述符解析出的 `NativeSurfaceHandle == _surface`，创建交换链时写入 `.Surface = surface`。

4. **UTF-8 路径校验与平台静态断言净化（`native/src/bridge.cpp`、`native/src/shader/lazy_shader_compiler.cpp`）**：
   - 新增平台路径辅助函数（置于 `platform/`）：校验字符串满足 `radray::IsValidUtf8(text)`、非空、不含内嵌 `'\0'`，且构造出的 `std::filesystem::path`（Windows 经 `ToWideChar`，POSIX 直接由 UTF-8 `string_view` 构造）满足 `is_absolute()`，替换 `bridge.cpp`（`rn_compile_shader_pack` 的 `output_path`/`include_dirs`）与 `lazy_shader_compiler.cpp` 中原本写死的 `radray::ToWideChar` 校验。
   - `bridge.cpp` 编译期断言按平台拆分：
     - 通用：`#if !defined(RADRAY_ENABLE_MIMALLOC)` 报错；
     - MSVC 专属（`#if defined(RADRAY_PLATFORM_WINDOWS)`）：保留 `!defined(_DLL)` 与 `_ITERATOR_DEBUG_LEVEL`（Debug 为 `2`、Release 为 `0`）静态断言。

---

### 2.3 C ABI v33 跨语言契约升级

1. **版本与枚举扩展（`native/include/raynium/bridge.h`）**：
   - `#define RN_ABI_VERSION 33u`（保持 34 个导出 C 函数名与签名不变）。
   - 新增表面类型枚举：
     ```cpp
     enum rn_surface_type : uint32_t {
         RN_SURFACE_WIN32 = 1,
         RN_SURFACE_X11 = 2,
         RN_SURFACE_WAYLAND = 3
     };
     ```
   - 升级 `rn_swapchain_desc`（40 字节，8 字节对齐）：
     ```cpp
     struct rn_swapchain_desc {
         uint32_t struct_size, width, height;
         rn_present_mode present_mode;
         rn_surface_type surface_type;
         uint32_t reserved;
         uint64_t display;
         uint64_t window;
     };
     ```
     在 `bridge.cpp` 更新布局静态断言：`sizeof(rn_swapchain_desc) == 40`、`offsetof(rn_swapchain_desc, surface_type) == 16`、`offsetof(rn_swapchain_desc, display) == 24`、`offsetof(rn_swapchain_desc, window) == 32` 且 `desc.reserved == 0`。
   - 扩展 `rn_batch_flags`：
     ```cpp
     enum rn_batch_flags : uint32_t {
         RN_BATCH_MEASURE = 1,
         RN_BATCH_BORROW_POOLED = 2,
         RN_BATCH_SKIP_PRESENT = 4
     };
     ```
     当 `batch.surface != nullptr` 且 `(batch.flags & RN_BATCH_SKIP_PRESENT) != 0` 时，`Renderer::SubmitFrame` 仍校验 `target->Validate()` 并完整执行该批次的所有离屏上传、世界/即时 RDG、截图与查询，但将 `visible` 视为 `false`（不调用 `AcquireNext`、不导入后备缓冲、不调用 `Present`），最终向前端发布 `RN_PRESENT_SKIPPED`。

2. **构建身份与后端初始化校验（`native/src/bridge.cpp`）**：
   - `rn_query_abi`：
     - `platform` 字段：Windows 写入 `"windows-x86_64"`，Linux 写入 `"linux-x86_64"`；
     - `flags` 字段：bit 0 为 `RAYNIUM_RADRAY_DIRTY`，bit 1（静态 CRT）在 Windows 置 `1`、Linux 置 `0`，bit 2（`mimalloc` 启用）双平台均置 `1`。
   - `rn_init_env`：
     - `RN_BACKEND_D3D12` 仅在 `#ifdef RADRAY_ENABLE_D3D12` 下映射至 `radray::gpu::GpuBackend::D3D12`，未编译 D3D12 的平台（如 Linux）直接记录错误并返回 `RN_STATUS_FAILED`；
     - `RN_BACKEND_VULKAN` 在 `#ifdef RADRAY_ENABLE_VULKAN` 下映射至 `radray::gpu::GpuBackend::Vulkan`。

---

### 2.4 Java 平台抽象、SDL3 多协议表面与客户端选项门控

严格维持 `dev.raynium.diagnostics ← dev.raynium.bridge ← dev.raynium.client.*` 的单向无环包依赖：

1. **新增 `dev.raynium.bridge.NativePlatform`（`bridge` 层唯一宿主平台入口）**：
   - 定义枚举 `WINDOWS_X64("windows-x86_64", "rayniumruntime.dll", "dxcompiler.dll", true, List.of(Backend.D3D12, Backend.VULKAN))` 与 `LINUX_X64("linux-x86_64", "librayniumruntime.so", "libdxcompiler.so", false, List.of(Backend.VULKAN))`。
   - 提供静态探测 `Optional<NativePlatform> detect(String osName, String osArch)` 与 `current()`：
     - `windows*` + `amd64|x86_64` → `WINDOWS_X64`；
     - `linux*` + `amd64|x86_64` → `LINUX_X64`。
   - 统一承载平台专属规则：
     - `boolean validCrt(String configuration, String crt)`：Windows 校验 Debug=`"MTd"` / Release=`"MT"`，Linux 校验 `"gnu"`；
     - `int expectedAbiFlags(boolean radrayDirty)`：`(staticCrt ? 2 : 0) | 4 | (radrayDirty ? 1 : 0)`；
     - `String libraryLookupPath(Path path)`：仅在 `WINDOWS_X64` 附加 `\\?\` / `\\?\UNC\` 长路径前缀，`LINUX_X64` 返回规范化绝对路径字符串；
     - `boolean supportsBackend(NativeEnvironment.Backend backend)`。

2. **加载器、清单与交换链封装升级（`dev.raynium.bridge.*`）**：
   - `NativeLibraryLocator`：通过 `NativePlatform.detect` 定位 `natives/<platform.id()>/native-manifest.json`，提取缓存目录改为 `.raynium/natives/<platform.id()>/<manifest-sha256>/`；平台不支持时返回清晰宿主描述。
   - `NativeManifest`：`ABI_VERSION = 33`，按 `platform` 字段解析对应 `NativePlatform` 并校验主库文件名、伴随编译器文件名与 `crt` 值（允许跨平台解析清单，供工具/单测验证）。
   - `NativeBindings`：`inspect(NativeManifest)` 使用 `platform.expectedAbiFlags(...)` 校验 `rn_abi_info.flags`。
   - 新增不可变值类型 `NativeSurface(Type type, long display, long window, BooleanSupplier presentable)`（`enum Type { WIN32(1), X11(2), WAYLAND(3) }`）：
     - `NativeRenderer.createSwapchain(NativeSurface surface, int width, int height, NativeSwapchain.PresentMode mode)`；
     - `NativeSwapchain` 持有 `NativeSurface`，`descriptor(...)` 编码 40 字节 `rn_swapchain_desc`（`reserved = 0`），暴露 `boolean isPresentable()`；
     - `CommandTape.submit()`（及 `NativeRenderer` 提交入口）在 `surface != null && !surface.isPresentable()` 时向 `rn_batch_desc.flags` 置位 `RN_BATCH_SKIP_PRESENT`。

3. **SDL3 多协议表面提取器（`dev.raynium.client.renderpearl.SdlNativeSurface`）**：
   - 供 `RayniumGpuSurfaceBackend` 与窗口相关 JUnit 测试共用（消除测试自行操作 Win32/SDL 属性的重复代码）：
   - 读取 `SDLVideo.SDL_GetCurrentVideoDriver()` 与 `SDLVideo.SDL_GetWindowProperties(sdlWindow)`：
     - `"windows"`：读取 `SDL_PROP_WINDOW_WIN32_HWND_POINTER`，构造 `NativeSurface(WIN32, 0L, hwnd, presentable)`；
     - `"wayland"`：读取 `SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER` 与 `SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER`，构造 `NativeSurface(WAYLAND, wlDisplay, wlSurface, presentable)`；
     - `"x11"`：读取 `SDL_PROP_WINDOW_X11_DISPLAY_POINTER`（Xlib `Display*`）与 `SDL_PROP_WINDOW_X11_WINDOW_NUMBER`（`xcb_window_t`），通过惰性初始化的 FFM `MethodHandle`（`SymbolLookup.libraryLookup("libX11-xcb.so.1", Arena.global()).find("XGetXCBConnection")`）将 `Display*` 转换为非零 `xcb_connection_t*`，构造 `NativeSurface(X11, xcbConnection, x11Window, presentable)`；
     - 其他视频驱动抛出 `IllegalArgumentException("Unsupported SDL video driver: ...")`。
   - `presentable` 回调统一综合三项条件：
     1. `!iconified.getAsBoolean()`；
     2. `(SDLVideo.SDL_GetWindowFlags(sdlWindow) & (SDLVideo.SDL_WINDOW_HIDDEN | SDLVideo.SDL_WINDOW_MINIMIZED)) == 0`；
     3. `SDLVideo.SDL_GetWindowSizeInPixels(sdlWindow, widthBuf, heightBuf)` 成功且像素宽高均 `> 0`。

4. **Minecraft 图形 API 选项按平台过滤（`PreferredGraphicsApiMixin`、`GraphicsApiSelection`、`UnavailableGraphicsApiMixin`）**：
   - `PreferredGraphicsApiMixin`：依据 `NativePlatform.current()` 支持的后端列表动态追加枚举项——Windows 追加 `RAYNIUM_D3D12` 与 `RAYNIUM_VULKAN`，Linux 仅追加 `RAYNIUM_VULKAN`。
   - `GraphicsApiSelection`：
     - 若 `options.txt` 中保存了当前平台不支持的后端（例如从 Windows 复制了 `"raynium_d3d12"` 到 Linux），`read(...)` 返回 `null` 交由原版默认后端处理，且 `UnavailableGraphicsApiMixin`（或选项修正分支）将其安全重置为 `"default"`，避免解码未知枚举常量报错；
     - 若命令行通过 `--graphicsBackend raynium_d3d12` 在 Linux 上显式强制指定，则直接抛出清晰的 `IllegalStateException` 指明当前平台不支持 D3D12。

---

### 2.5 Gradle、Python `host_platform` 与多平台打包校验

1. **新增 `tools/host_platform.py`（Python 工具链统一平台底座）**：
   - 集中定义 `HostPlatform`（`windows-x86_64` / `linux-x86_64`）：
     - 工具链枚举与默认值：Windows 默认 `clang-cl`（可选 `msvc`），Linux 默认 `gcc`（可选 `clang`）；
     - 构建三元组与 CMake 预设映射：
       - Windows：`windows-x64-<clangcl|msvc>-<mtd|staticcrt>` ↔ `win-x64-<debug|release>[-msvc]`；
       - Linux：`linux-x64-<gcc|clang>` ↔ `linux-x64-<debug|release>[-clang]`；
     - 编译环境准备：Windows 沿用 `vswhere` + `VsDevCmd.bat` 与隐藏控制台，Linux 校验所选编译器、`cmake`、`ninja`、`pkg-config` 在 `PATH` 中可用；
     - 跨平台二进制命名：`runtime_library_name`（`rayniumruntime.dll` / `librayniumruntime.so`）、`compiler_library_name`（`dxcompiler.dll` / `libdxcompiler.so`）、`executable_name`（`.exe` / 无后缀）、`shared_library_name`（`<name>.dll` / `lib<name>.so`）、`gradle_wrapper`（`gradlew.bat` / `./gradlew`）；
     - 跨平台原语：`file_lock(path)`（`msvcrt` vs `fcntl`）、`link_directory(target, link)`（Windows `_winapi.CreateJunction` vs POSIX `os.symlink`）与 `unlink_directory(link)`、`terminate_process_tree(proc)`（Windows `taskkill /T /F` vs POSIX 独立进程组 `start_new_session=True` + `os.killpg`）。

2. **载荷符号审计与多平台分发打包（`tools/native.py`、`build.gradle`、`gradle/native.gradle`）**：
   - **主库与伴随库二进制审计**：
     - Windows：保留 `dumpbin /exports` 与 `dumpbin /dependents` 静态 CRT 及系统 DLL 白名单检查；
     - Linux：
       1. 使用 `nm -D --defined-only librayniumruntime.so` 精确校验动态导出函数集合等于 34 个 `rn_*` 入口（允许链接器标准段符号如 `_edata`/`_end`/`__bss_start` 若出现则按符号类型过滤，严格拒绝任何多余全局函数或数据导出）；
       2. 使用 `readelf -Ws librayniumruntime.so` 断言 `UNIQUE`（`STB_GNU_UNIQUE`）符号数为 `0`，确保 `dlclose` 可卸载性；
       3. 使用 `readelf -d` 解析 `DT_NEEDED`，对照 Linux 系统基础库白名单（`libc.so.6`、`libm.so.6`、`libdl.so.2`、`libpthread.so.0`、`librt.so.1`、`libgcc_s.so.1`、`libstdc++.so.6`、`ld-linux-x86-64.so.2`）严格校验主库与 `libdxcompiler.so` 未引入任何未分类动态库依赖（Vulkan 与 XCB/Wayland 均由 RadRay `volk`/动态加载在运行期解析，主库零桌面库 `DT_NEEDED`！）。
   - **许可证收集**：按目标平台的实际依赖集收集许可证（Windows 包含 `DirectX-Headers` / `D3D12MemoryAllocator`，Linux 仅收集实际参与构建的公共与 Vulkan 依赖库 + `radray_dxc` + `spirv_reflect` + 可选 `tracy`）。
   - **Stage 与多平台 JAR 打包（`package` / `verify`）**：
     - Stage 目录按平台隔离：`build/native/stage/<platform>/<toolchain>/<Config>`；
     - `tools/native.py package`：默认打包当前宿主平台的 Release 快照至 `natives/<platform>/`，同时支持重复传入 `--stage <stage-dir>`（例如在 CI 或本机汇聚 Windows 与 Linux 两个平台的 Release stage 目录）将多个平台的 `natives/<platform>/` 载荷与去重合并后的 `META-INF/licenses/raynium-native/` 一次性打入同一个通用多平台 JAR；
     - `tools/native.py verify`：扫描 JAR 内 `natives/*/native-manifest.json`（至少包含 1 个受支持平台，不允许未知平台目录），逐平台校核 Schema 2 清单、Release 干净源码约束及所有库与许可证的字节长度和 SHA-256；
     - Gradle 任务：`build.gradle` 按宿主 OS 自动选择默认 `rayniumNativeToolchain`（Windows `clang-cl` / Linux `gcc`）与 stage 路径，`packageNativeMod` 默认输出 `build/libs/raynium-<version>-<platform>.jar`。

3. **离线着色器包构建脚本（`tools/shader_pack.py`）**：
   - 使用 `host_platform` 解析 `raynium_shader_pack` 可执行文件路径（Linux 无 `.exe` 后缀）；
   - 运行子进程前，在 Windows 将 `SDKs/radray_dxc/extracted/bin` 注入 `PATH` 前端，在 Linux 将 `SDKs/radray_dxc/extracted/lib` 注入 `LD_LIBRARY_PATH` 前端。

---

### 2.6 全链路测试夹具与性能/视觉脚本跨平台化

1. **C++ 单测与测试动态库（`native/CMakeLists.txt`、`native/tests/*`）**：
   - `test_raynium_terrain`：在 Linux 下使用 GCC/Clang 告警基线编译并注册 CTest；`raynium_mod_shader_compat` CTest 命令在 Linux 下调用 `${RAYNIUM_ROOT}/gradlew`。
   - `native/tests/vulkan_surface_layer.cpp`：将 `extern "C" __declspec(dllexport)` 替换为跨平台导出宏 `RAYNIUM_LAYER_EXPORT`（Windows `__declspec(dllexport)`，Linux `__attribute__((visibility("default")))`）；`tools/native.py vulkan-test-layer` 在 Linux 下调用 `g++`/`clang++` `-std=c++20 -fPIC -fno-gnu-unique -fvisibility=hidden -shared` 产出 `libsurface_test.so`，并在 `surface_test.json` 中写入对应绝对路径。
   - **跨平台队列门控库 `raynium_queue_gate`**（由 `native/tests/d3d12_queue_gate.cpp` 演进为 `native/tests/queue_gate.cpp`，CMake 目标 `raynium_queue_gate`，Gradle 属性统一为 `raynium.test.queue-gate`）：
     - 统一导出 `extern "C" RAYNIUM_GATE_EXPORT int setQueueGate(rn_runtime* runtime, QueueGate** gate, int hold) noexcept`（返回 `0` 表示成功，`> 0` 如 `2` 表示当前软件设备不支持跨设备外部围栏导入，`< 0` 表示执行错误）；
     - **Windows 分支**：更新适配 `OwnedExternalHandle(BorrowedExternalHandle::Win32(handle))`，继续通过共享 D3D12 Fence 同时服务 D3D12 与 Vulkan 后端；
     - **Linux 分支**：通过 `device.CreateExternalResourceExtension()` 查询 `QueryFenceSupport(ExternalFenceHandleType::OpaqueFd)`；若硬件驱动支持导出 Timeline Semaphore FD（如 Mesa RADV/ANV 或 NVIDIA 专有驱动），调用 `CreateExportableFence` 导出 FD，并在按 `DeviceUuid` 匹配的独立 `VkDevice` 上导入后由主机调用 `vkSignalSemaphore` 放行队列；若遇到不支持 `OpaqueFd` Timeline Semaphore 的纯软件光栅器（如 WSL2 `llvmpipe`），返回状态码 `2` 由 JUnit `Assumptions.assumeTrue` 显式标记跳过（Vulkan 在途热重载逻辑在 `llvmpipe` 上已由 `VulkanSurfaceFaultTest` 的 `libsurface_test.so` 层内门控完整覆盖）。

2. **JUnit 测试套件平台化（`src/test/java/**`）**：
   - `NativeTestSupport`：
     - 新增 `static List<NativeEnvironment.Backend> supportedBackends()`（委托 `NativePlatform.current().supportedBackends()`），将全仓 15+ 处 `@EnumSource(NativeEnvironment.Backend.class)` 及硬编码 `Backend.D3D12` 默认环境统一替换为平台支持后端（仅显式测试 D3D12 专属行为或在 Linux 上验证“拒绝 D3D12 初始化”的用例按语义精确断言）；
     - `runIsolated` 按平台解析 `bin/java` 或 `bin/java.exe`；
     - 新增跨平台模块驻留探测辅助方法 `boolean isNativeModuleLoaded(Path modulePath)`：Windows 调用 `kernel32.dll` `GetModuleHandleW`，Linux 调用 `libc` `dlopen(path, RTLD_LAZY | RTLD_NOLOAD)` 并在返回非空句柄时立即调用 `dlclose` 归还引用计数；
     - 在 `NativeShaderCompilerTest`、`NativeShaderResourcesTest` 与 `WorldIntegrationProbe` 中统一使用该辅助方法验证冷启动未加载 `dxcompiler` 及编译后加载状态（卸载后断言在 Windows 校验 `false`，在 Linux 注释说明上游 `libdxcompiler.so` 含 `STB_GNU_UNIQUE` 的 glibc 常驻特性，同时新增对自有 `librayniumruntime.so` 关闭 `NativeEnvironment` 后 `isNativeModuleLoaded == false` 的真实卸载断言！）。
   - `NativeSwapchainTest`：
     - 使用 `SdlNativeSurface` 提取跨平台表面；
     - 将原本强耦合 `user32.dll`（`SetWindowPos`/`GetClientRect`）的“零客户区呈现跳过”子场景改为跨平台路径：Windows 继续验证 `SetWindowPos` 零客户区 OS 兜底，Linux 通过表面可呈现谓词与最小化/隐藏路径共同验证零尺寸及不可呈现窗口返回 `RN_PRESENT_SKIPPED`。

3. **Python 验证与性能采样脚本（`tools/test_mod_shader_compat.py`、`tools/test_shader_origins.py`、`tools/test_world_integration.py`、`tools/benchmark.py`、`tools/validate_visual.py`、`tools/gpu_memory.py`）**：
   - `test_mod_shader_compat.py`：期望的已验证设备集合改为按 `host_platform` 动态确定（Windows 为 `{'D3D12', 'Vulkan'}`，Linux 为 `{'Vulkan'}`）。
   - `test_shader_origins.py` 与 `test_world_integration.py`：默认 `--backends` 改为读取 `host_platform.supported_backends()`（Windows 默认 `['d3d12', 'vulkan']`，Linux 默认 `['vulkan']`），且 `test_shader_origins.py` 内部调用离线 `raynium_shader_pack` 时统一通过 `host_platform` 解析无后缀二进制与 DXC `LD_LIBRARY_PATH`。
   - `benchmark.py` 与 `validate_visual.py`：
     - 默认后端在 Windows 为 `d3d12`、Linux 为 `vulkan`，在 Linux 下配置 `backend=d3d12` 时直接给出清晰校验错误；
     - 存档锁 `locked_world` 改用 `host_platform.file_lock`（Linux 用 `fcntl.flock` 检测运行中的 Minecraft 实例）；
     - 原存档挂载改用 `host_platform.link_directory`（Windows 目录联接，Linux 符号链接，原地共享同一存档、结束后仅移除链接）；
     - Tracy TCP 端口连接探测在 Linux 下解析 `/proc/<pid>/fd` + `/proc/net/tcp`（及 `tcp6`）匹配 `ESTABLISHED`（`01`）套接字远端端口，替代仅限 Windows 的 `iphlpapi.GetExtendedTcpTable`；
     - 子进程启动与超时回收统一走 `host_platform.terminate_process_tree`。
   - `gpu_memory.py`：Windows 保持 PDH `GPU Process Memory` 计数器采样；Linux 下提供无异常降级实现（优先尝试读取 `/sys/class/drm/card*/device/mem_info_vram_used` 或 `/proc/<pid>/fdinfo` DRM `drm-resident-*` 统计，在 WSL2 `llvmpipe` 等无 DRM VRAM 节点环境返回空字典 `{}` 且 `samples = 0`，不阻断跑图采样）。

---

## 三、分阶段实施与双端（WSL2 Linux + Windows）验收路线图

| 阶段 | 范围与涉及文件 | 验收标准 |
| --- | --- | --- |
| **`P1` 环境准备、源码锁升级与静态依赖构建** | WSL2 安装编译/桌面/Vulkan 开发包；更新 `native/radray.lock.json`，新增 `native/spirv-reflect.lock.json` 与 `tools/fetch_spirv_reflect.py`，新增 `tools/host_platform.py`，重构 `native/dependencies.json`、`native/cmake/static-dependency/CMakeLists.txt` 与 `tools/build_dependencies.py`；在 WSL2 恢复 `external/RadRay`（含 `third_party` 与 Linux `radray_dxc`）及 `external/SPIRV-Reflect` | `fetch_radray.py status` 与 `fetch_spirv_reflect.py status` 双端通过；WSL2 下 `gcc`（Debug/Release）与 `clang`（Debug）完成独立前缀静态依赖构建，检查产出的 `.a` 含 PIC 重定位且零 `STB_GNU_UNIQUE` 符号，`dependency-build.json` 校验通过。 |
| **`P2` Native C++ 平台层、C ABI v33 与 CMake 主工程** | 新增 `native/{include/raynium,src}/platform/{thread_sync,native_surface,utf8_path}.{h,cpp}` 与 `native/cmake/rayniumruntime.map`；升级 `bridge.h`（ABI 33）、`bridge.cpp`、`render_channel.cpp`、`render_resources.cpp`、`renderer.cpp`、`lazy_shader_compiler.cpp`、`CMakeLists.txt`、`CMakePresets.json`、`native-build.json.in`、`vulkan_surface_layer.cpp` 与 `queue_gate.cpp` | 全仓 C++ 业务源码清零裸 `_WIN32`/`__linux__`；WSL2 下：① 默认 `X11+Wayland`、② 仅 `X11`、③ 仅 `Wayland`、④ 关闭双协议纯无头四组配置均 `-Wall -Wextra` 零警告编译通过；`test_raynium_terrain` CTest 全绿；`librayniumruntime.so` 经 `nm -D` / `readelf` 核验仅导出 34 个 `rn_*` 符号、零 `STB_GNU_UNIQUE`、零桌面库 `DT_NEEDED`。 |
| **`P3` Java `NativePlatform`、SDL3 多协议表面与图形选项** | 新增 `NativePlatform.java`、`NativeSurface.java`、`SdlNativeSurface.java`；更新 `NativeLibraryLocator.java`、`NativeManifest.java`、`NativeLibrary.java`、`NativeBindings.java`、`NativeEnvironment.java`、`NativeRenderer.java`、`NativeSwapchain.java`、`CommandTape.java`、`RayniumGpuSurfaceBackend.java`、`PreferredGraphicsApiMixin.java`、`GraphicsApiSelection.java` 及 `NativePlatformTest.java`、`GraphicsApiSelectionTest.java` 等非 GPU 单测 | `./gradlew test`（非 GPU 单测，含 `Linux/amd64` 平台准入、清单跨平台解析、图形 API 选项按平台过滤与旧配置回退测试）在 WSL2 与 Windows 下全部通过。 |
| **`P4` Python 工具链、着色器包与多平台打包** | 更新 `tools/native.py`、`tools/shader_pack.py`、`build.gradle`、`gradle/native.gradle`、`local.properties.example` | WSL2 下 `./gradlew generateShaderPack verifyShaderPack testShaderPackTools nativeStageDebug nativeStageRelease packageNativeMod` 全部通过；验证生成的 `raynium-<version>-linux-x86_64.jar` 通过 `native.py verify`，且多平台 stage 合并测试通过。 |
| **`P5` JUnit Native/WSI 测试套件与自动化脚本验收** | 更新 `NativeTestSupport.java`、`NativeSwapchainTest.java`、`NativeShaderCompilerTest.java`、`NativeShaderResourcesTest.java`、`WorldIntegrationProbe.java` 及全部 `@EnumSource` 后端参数化测试；改造 `test_mod_shader_compat.py`、`benchmark.py`、`validate_visual.py`、`gpu_memory.py` | WSL2（WSLg X11 与 Wayland 双会话 + Vulkan Validation Layers）下 `./gradlew vulkanSurfaceTestDebug nativeTestDebug`、`python3 tools/test_mod_shader_compat.py` 与 `python3 tools/test_shader_origins.py` 通过，且验证 `librayniumruntime.so` 关闭环境后可完整 `dlclose` 卸载；Windows 端回归 `win-x64-debug` / `nativeTestDebug`（D3D12 + Vulkan）与 `packageNativeMod` 全绿。 |
| **`P6` 长期事实文档同步与一致性检查** | 按实际落地代码同步 `AGENTS.md`、`README.md`、`doc/architecture/{overview,interop,native-runtime,minecraft-integration}.md`、`doc/guide/{build-test,dev-environment,conventions}.md` | `python tools/check_docs.py`、`git diff --check` 与 `clang-format --dry-run --Werror` 零错误。 |
