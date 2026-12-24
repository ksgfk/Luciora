> - 适用: 换机接续 Raynium 的 Linux x86_64 适配，复测 WSLg 交换链并完成双端验收
> - 权威: 2026-12-01 原机未提交工作树的交接快照。实施与验证按暂停时的源码、构建产物和日志记录
> - 锚点: `native/include/raynium/bridge.h`, `native/src/platform/`, `src/test/java/dev/raynium/bridge/NativeSwapchainTest.java`, `gradle/native.gradle`, `tools/native.py`, `doc/guide/build-test.md`

# Linux 跨平台实施与换机交接

**记录与归档日期为 2026-12-01。任务已暂停。** 工作目标是让同一份 Raynium 源码支持 Windows x86_64 的 D3D12/Vulkan 和 Linux x86_64 的 Vulkan，覆盖 X11、Wayland、无窗口构建与双平台打包。主要实现已经写入 `develop` 的本地工作树。P5 尚未收口，恢复时先跑 `NativeSwapchainTest`。阶段定义见[原实施计划](2026-12-01-linux-and-cross-platform-engineering-plan.md)。

**换机要带走整个未提交工作树。** 用 `git status --short --untracked-files=all` 核对已修改文件和 `??` 文件，尤其是原计划、本交接、SPIRV-Reflect 锁文件、CMake 版本脚本、平台层源码、Java 表面适配和 Python 工具。普通 `git clone` 或仅复制 `git diff` 会遗漏本地内容。`build/` 保存原机日志、stage 和 JAR，新机器可以从锁文件重新生成依赖与产物。暂停时已停止 Windows 和 WSL 的 Gradle 守护进程，复查未发现本任务的构建、测试或游戏进程。

## 已经实施

| 范围 | 工作树中的内容 |
| --- | --- |
| 源码与依赖 | 锁定 RadRay、SPIRV-Reflect 和 DXC SDK `1.9.2609.radray.4`。Windows 与 Linux 使用各自的 DXC 目录。Linux 的 GCC、Clang 静态依赖按工具链和配置隔离。GCC 加 `-fno-gnu-unique`，Clang 21 按自身产物检查符号。 |
| Native 与 Java | C ABI 升至 v33，保留 34 个 `rn_*` 导出。40 字节交换链描述符承载 Win32、X11/XCB 和 Wayland 借用句柄。线程唤醒、表面校验和 UTF-8 路径移入 `raynium::platform`。Java 根据 SDL 实际驱动取句柄，并以 `RN_BATCH_SKIP_PRESENT` 跳过不可呈现窗口的获取与呈现，同批离屏工作继续执行。 |
| 测试与工具 | 平台后端参数化、Vulkan 故障注入层、跨设备围栏夹具和模块卸载探针已接入。Gradle 与 Python 支持单平台包、合并包、原存档链接及互斥、进程树回收、Tracy 连接探测和 Linux 显存采样降级。 |
| 文档 | 已同步 `AGENTS.md`、README、架构与构建指南。新机器的依赖准备、测试任务和打包参数见[构建与测试](../../guide/build-test.md)，ABI 与加载规则见[互操作与加载](../../architecture/interop.md)。 |

## 已取得的验证结果

原机为 Windows、GeForce RTX 3060，以及 WSL2 `Ubuntu-26.04`、JDK 25、Mesa llvmpipe。下表区分修复前后的轮次。证据文件位于原机忽略目录 `build/logs/`，JUnit 的默认 XML 会被下一次同名任务覆盖。

| 检查 | 实测结果与边界 |
| --- | --- |
| 静态依赖与 Native | Linux GCC Debug/Release、Clang Debug 各检查了 20 个静态归档的 PIC 和 GNU unique 绑定。Clang 的双协议、仅 X11、仅 Wayland、无头四种配置均完成编译，日志零警告。Linux 主库的 34 个导出、零 GNU unique 和无桌面库动态依赖检查通过。公共头也分别经 GCC C11 与 MSVC C11 检查。证据含 `deps-*.log`、`final-wsi-*.log`。 |
| Windows | 普通 JUnit 128 项、Vulkan 故障注入 30 项均通过。Native 176 项中 175 项通过，跨后端窄线对照按设备能力跳过。D3D12、Vulkan 和打包均运行过。该轮早于最后的 DXC 保护与交换链测试调整，之后已重建 Windows Debug/Release。见 `windows-acceptance.log`、`verified-windows-summary.json`、`final-windows-native.log`。 |
| Linux X11 | 最近一次完整执行中，普通 JUnit 127 项有 125 项通过，2 项 Windows 路径用例跳过。故障注入 30 项全过。Native 101 项有 98 项通过、1 项失败、2 项跳过。失败集中在恢复窗口时的交换链重建。跳过项分别需要 OpaqueFd timeline semaphore 和 D3D12 跨后端比较。见 `accept-linux-x11.json`。 |
| Linux Wayland | 独立的 30 项 Vulkan 故障注入已通过。最后一次运行进入 `nativeTestDebug` 后因暂停中断，`accept-linux-wayland.log` 没有最终汇总。 |
| 游戏、像素与 CTest | 真实 Minecraft 着色器来源脚本在 X11 和 Wayland 都验证过默认、蓝色 ZIP、绿色 ZIP 和恢复默认后的路径及像素。修正 DXC 后，4 项 Mod 像素 JUnit 和编译器信号回归通过。独立 C++ GTest 35 项通过。上次完整 CTest 为 36/37，失败项 `raynium_mod_shader_compat` 发生在 DXC 修复前，独立像素脚本和 CTest 仍需对最终工作树重跑。见 `verified-origins.log`、`verified-wayland-origins.log`、`linux-protected-compile.log`、`verified-ctest.log`。 |
| 工具、打包与静态检查 | Python 工具测试两端各 20 项通过。`build/libs/` 中的 `raynium-0.0.1-linux-x86_64.jar`、`raynium-0.0.1-windows-x86_64.jar`、`raynium-0.0.1-universal.jar` 均通过 `native.py verify`，合并时也验证过拒绝重复平台。文档检查、`git diff --check` 和 321 个源码文件的 clang-format 21 检查已通过一轮。 |

## 已定位的问题和最后一次改动

- **跨库释放。** 围栏夹具和主库各自静态链接 mimalloc。llvmpipe 拒绝导出 OpaqueFd 时，早期夹具通过自己的分配器释放了主库生成的 RadRay 错误对象。已将查询、导入和导出封装在主库私有函数表，错误对象在所属模块内析构。软件驱动现在按能力跳过，层内 timeline 门控继续覆盖在途热重载。入口为 `native/src/abi/runtime_handle.cpp` 和 `native/tests/queue_gate.cpp`。
- **Linux 编译与卸载。** 在原机跟踪到 DXC 编译首个着色器时注册 LLVM 文件清理信号处理器，覆盖 HotSpot 的 SIGSEGV 处理器。在线编译已改为专用线程，使用线程局部 seccomp 过滤器阻止 DXC 改写进程信号处理器，回归用例确认编译前后处理器地址一致。另将模块私有 mimalloc 配置为卸载时归还保留地址空间。连续加载、卸载 190 次，进程虚拟内存从约 246 MiB 到 254 MiB，修复前每轮约增长 1 GiB。`NativeModuleProbe` 用成对的 `RTLD_NOLOAD` 和 `dlclose` 验证主库实际卸载。上游 DXC 首次使用后可能继续驻留。见 `native/src/platform/shader_compilation.cpp`、`native/src/platform/module_allocator.c`、`verified-repeated-unload.log`。
- **剩余交换链复测。** 原 X11 断言在窗口恢复后期待 `RN_PRESENTED`（0），实际 `vkAcquireNextImageKHR` 返回 `ErrorOutOfDateKHR`，bridge 正确报告 `RN_PRESENT_RECREATE`（2）。探针另观察到 X11 合成器可能未执行最小化请求，Wayland 在请求恢复后可能仍报告最小化。最新 `NativeSwapchainTest` 改为每轮创建窗口，泵送 SDL 事件，用实际像素尺寸重建交换链并等待呈现。窗口仍报告最小化时验证跳过。独立 JVM 冷启动验证的等待上限已调至 180 秒。**最新交换链调整尚无两种协议的完整通过记录。** 复查起点为 `awaitPresentation`、`sdl-state-x11.log` 和 `sdl-state-wayland.log`。

## 下一台电脑的继续顺序

1. 核对未提交和未跟踪文件已到位，按[Linux 与 WSL2 构建步骤](../../guide/build-test.md#linux-与-wsl2)准备 JDK 25、编译器、Vulkan Validation Layers、WSLg、两个锁定源码及本平台 DXC，构建 GCC Debug/Release 静态依赖。Windows 使用同一指南的 Windows 步骤。Windows 与 WSL 共享源码目录时，将两端的 Gradle 验收串行运行，避免覆盖 `build/classes/` 和 JUnit 报告。
2. 在 Linux 仓库根先单独复测交换链。每种协议检查一次完整退出状态和测试结果。若仍失败，记录 SDL flags、实际像素尺寸及 `rn_present_outcome`，对照恢复和重建分支。

   ```sh
   for driver in x11 wayland; do
     SDL_VIDEO_DRIVER="$driver" ./gradlew -Draynium.rhi.validation=true nativeTestDebug \
       --tests 'dev.raynium.bridge.NativeSwapchainTest' -x vulkanSurfaceTestDebug || exit 1
   done
   ```

3. 复测通过后，执行 Linux 双协议完整门禁。每轮运行后单独留存 `build/test-results/` 的结果，再开始下一轮。

   ```sh
   for driver in x11 wayland; do
     export SDL_VIDEO_DRIVER="$driver"
     ./gradlew -Draynium.rhi.validation=true vulkanSurfaceTestDebug nativeTestDebug || exit 1
     python3 tools/test_mod_shader_compat.py || exit 1
     python3 tools/test_shader_origins.py || exit 1
   done
   cmake -S native --preset linux-x64-debug -DRAYNIUM_BUILD_TESTS=ON
   cmake --build build/native/linux-x64-gcc/Debug --target test_raynium_terrain
   SDL_VIDEO_DRIVER=x11 ctest --test-dir build/native/linux-x64-gcc/Debug --output-on-failure
   ```

4. 在 Windows 对最终工作树运行 `.\gradlew.bat test verifyShaderPack testShaderPackTools nativeTestDebug packageNativeMod verifyNativePackage`。Linux 运行 `./gradlew test verifyShaderPack testShaderPackTools nativeStageDebug nativeStageRelease packageNativeMod verifyNativePackage`。两边 Release stage 齐备后，按[多平台合并包命令](../../guide/build-test.md)重新生成并校验三个发行包。
5. 最后运行 `python tools/check_docs.py`、`git diff --check` 和仓库源码的 `clang-format --dry-run --Werror`。按协议和后端汇总失败、通过及能力跳过，再判定 P5、P6 是否完成。
