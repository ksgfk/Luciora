> - 适用: 查阅 ABI 36 窗口与帧循环落地时发现的问题、处理方式与验收证据
> - 权威: 2026-12-04 未提交工作树上的实施与验证记录。当前接口及寿命契约由架构文档维护
> - 锚点: `native/src/session/renderer.cpp`, `native/src/session/renderer_frontend.cpp`, `native/tests/test_output_pass.cpp`, `src/test/java/dev/raynium/bridge/VulkanSurfaceFaultTest.java`, `src/test/java/dev/raynium/bridge/NativeSurfaceFailureTest.java`

# 窗口接管与帧循环重构实施记录

2026-12-04 实施并归档。来源为用户修订的[原始计划](2026-12-04-frameloop-redesign-plan.md)、本次 Raynium 工作树、锁文件指定的 RadRay 源码及本机构建、测试和真实客户端输出。范围覆盖 D1 至 D6。接口布局见[互操作与加载](../../architecture/interop.md)，提交与呈现见[Native runtime](../../architecture/native-runtime.md)。

## 评审与落地修正

| 位置 | 实施时确认的问题 | 处理与证据 |
| --- | --- | --- |
| 解绑与交换链重建 | Windows D3D12 实机连续改变客户区大小时，调试层报告旧后备缓冲仍被 Direct 队列引用。帧围栏在 RDG 提交时发出，DXGI 可以在此之后追加呈现工作。 | 解绑时排空队列。调度器为重建排空槽时，D3D12 再等待呈现队列尾部，普通槽轮换沿用帧围栏。加入连续 resize、中途不 flush 的窗口回归，并用真实客户端重跑。 |
| D4 的旧包兼容 | 仅保留旧常量布局可以保护自定义字段，但旧输出着色器会按目标像素直接 `Load` 源图。缩放时仍可能裁切或读到边缘外。 | 在源 mip 尺寸执行原材质，再用运行库内嵌的缩放着色器铺满目标。支持 `OutputSizes` 的包只执行一次输出绘制。像素测试分别加载旧启动包和运行时覆盖包，旧材质交换颜色通道，逐像素检查能同时检出丢失的材质效果和错误的缩放。 |
| 截图锁的范围 | 按原方案在整个 `RunFrame` 外持锁会跨过可能阻塞的 Acquire 和 Present。在工作线程暂停、前端查询截图时，前端也会被锁阻塞。 | 编译阶段单独锁定预留操作；只有含截图的帧从 `SetupGraph` 入图到物理提交持锁，标记硬件票据后、呈现前释放。门控覆盖前一批截图与查询在后一批失败时仍可读取。 |
| D6 的完成序号 | 一个硬件提交后可跟任意多个空包。跨度尾部用于公开完成水位，查询槽还需要产生样本的原批次号。另有驱动围栏可在呈现调用返回前完成。 | 固定两个跨度同时记录首尾公开序号及硬件票据。队列已提交而呈现失败时保留票据；公开截图轮询仅使用已发布的 GPU 票据。门控测试先制造公开序号与硬件票据的差距，再阻塞设备队列，连续提交八个空包，核对截图和查询先等待、后随原批发布。 |
| D3、D5 的借用终点 | 终态位可能先于工作线程取消截图和清理当前输入。仅依据终态回收 Java 存储会提前放归借用内存。渲染线程取走邮箱指针时释放容量也可能迫使编码器分配第三套存储。 | 通道保持占用至消费退出，终态快照等待真实消费水位。受控视图直接写入连续表，脏区间在前端消费。编码器按快照回收旧存储、安装新带，再派发可重入回调。 |
| 连续跳过与防抖 | `RunFrame` 瞬态跳过会保留已开启的帧槽。每次重试都向槽追加一个编译器会随重试次数增长；离屏批次把宿主尺寸归零则会重新开始尺寸防抖。 | 在同一帧槽复用编译器位置，离屏帧保留最近的可见尺寸。用 512 次真实 Vulkan 取图超时检查 GPU 提交计数和线性溢出，用可见与离屏交错帧检查第三个稳定可见帧才重建。 |
| Java 表面关闭 | 窗口销毁兜底可能发生在 blit 已录制、尚未入队时。只重置获取标志会把旧上屏命令留给下一次提交。 | 兜底关闭撤销这条 blit，保留它之后的离屏和截图命令，再同步解绑。常规 `present()` 要求对应批次已经入队。窗口对象同时适配 RenderPearl 的前端与后端接口，交换链由 native 持有。 |
| 内联读回和测量 | 最后一个时间戳可能没有后续提交推动发布。上游把 Present 移入 `RunFrame` 后，以返回时刻分拆 CPU 耗时会把呈现等待计入 RDG。 | 内联等待在硬件完成后执行收集，覆盖 `getTimestampCalibrationOffset()` 和同一编码器内的回调重入。仅测量批次在取图后和队列提交后记时。 |

## 验证夹具的修正

- ABI 拒绝测试改用真正的未知环境标志。等待结构的终态位移至偏移 32，上屏测试改为比较累计成功呈现数前后的差值。
- Vulkan 层在真实取图前注入 `VK_TIMEOUT` 和 `VK_NOT_READY`，避免测试自己取得图像并遗留已触发的 acquire 信号量。真实 `VK_SUBOPTIMAL_KHR` 也按已取得图像处理。门控测试中跨线程释放的 FFM 控制句柄使用共享 Arena。
- 客户端验收从游戏内 SDL 属性取得窗口 HWND，核对后向该启动实例发送窗口操作。一次同时强制重编 Java 和启动客户端的补测遇到 Mixin 类暂时缺失；编译完成后单独启动并复测。

## 验证环境与结果

Windows x86-64、clang-cl、Java 25、Minecraft 26.3，使用 NVIDIA GeForce RTX 4080 的 D3D12 和 Vulkan 后端。Linux 使用 WSLg Ubuntu 26.04、GCC 和 Mesa llvmpipe，分别指定 `SDL_VIDEO_DRIVER=x11` 和 `SDL_VIDEO_DRIVER=wayland`。命令从仓库根运行。

| 检查 | 命令或操作 | 观测结果 |
| --- | --- | --- |
| Windows stage 与 ABI | `gradlew.bat nativeStageDebug nativeStageRelease`，由两组 native 测试依赖执行 | 两个 stage 均校验 ABI 36 的 33 个导出及对应 CRT。 |
| Java 与驱动故障 | `gradlew.bat nativeTestDebug nativeTestRelease test verifyShaderPack testShaderPackTools -Draynium.rhi.validation=true` | Debug、Release 各通过 180 个原生适配用例和 34 个 Vulkan 故障层用例，常规 JUnit 通过 130 个，无跳过。另显式重编 client、harness、test Java 源集，无 javac 警告。 |
| Native 与着色器 | 按构建指南启用 `RAYNIUM_BUILD_TESTS=ON`，在 Windows Debug、Release 与 Linux Debug 生成并运行 `test_raynium_terrain` | Windows 两种配置各通过 36 个 C++ 测试，Linux Debug 通过 35 个。输出测试覆盖 RGBA8、BGRA8、非零源 mip、垂直翻转开关、等宽高和非整倍数放缩。默认包重编并通过验包。 |
| 稳态与回调 | `NativeSurfaceFailureTest` 拦截并计数全部 Raynium FFM 入口，跟踪同一编码器的实际存储对象 | 预热后连续 64 个无读回帧共调用 64 次 `rn_submit_frame`，存储身份数不超过 2。内联模式最后一批的时间戳和完成回调重入都能完成。 |
| Linux 窗口协议 | 分别指定 X11 与 Wayland，运行 `nativeTestDebug --tests '*NativeWindowSurfaceTest' --tests '*NativeSurfaceFailureTest' -x vulkanSurfaceTestDebug` | 每个协议通过 5 个用例，无跳过。隐藏 1×1 探测窗在 runtime 创建后销毁，正式窗口可以呈现。Wayland 的同尺寸隐藏重显仅在首个上屏批次携带重建标志。Windows 定向复测也通过，Win32 重显沿用原交换链。 |
| Windows 真实客户端 | 使用 `writeLaunchSpec` 启动两个独立的 Debug Minecraft 实例。在标题界面用鼠标拖动底部右侧边框，随后连续改变同一窗口的客户区，最小化、恢复，以游戏按键处理器触发 F11 两次，再从游戏选项依次关闭和开启 VSync，最后触发 F2 | 两后端的窗口外框均从 980×600 拖至 1106×672，并从窗口态进入 2560×1440 全屏后退回。呈现数继续增长，VSync 对应 IMMEDIATE、FIFO。两轮测试分别生成可解码、含不同颜色的 1182×753 和 942×593 PNG，各客户端正常关闭。 |

Gradle 的 XML 与控制台输出、实际图像及客户端日志保存在本机 `build/`。Windows 全量 Gradle 记录为 `build/native/frameloop-verified-windows.log`，对应 XML 保存在 `build/native/frameloop-windows-results/`。Windows 重显定向复测记录在 `build/native/frameloop-reshow-windows.log`。Linux 协议回归快照位于 `build/native/frameloop-x11-results/`、`build/native/frameloop-wayland-results/`。实机连续缩放记录为 `build/native/frameloop-client-resize.log`。鼠标拖动的通过记录分别在 `build/native/frameloop-real-drag.log`（D3D12）和 `build/native/frameloop-vulkan-drag.log`（Vulkan）。独立游戏目录与 PNG 位于 `build/native/frameloop-client-probe/`。Linux 结果对应 WSLg 软件 Vulkan。Windows 实机验收范围为标题界面的窗口、呈现与截图。
