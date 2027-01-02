# Luciora

Luciora 是 Minecraft 26.4.1 的 Fabric 客户端渲染实验模组。当前支持 **Windows x64、SDL Win32 窗口、Vulkan 和 D3D12**。`luciora-runtime` 基于 RadRay 自持图形设备和交换链，在 Minecraft 主线程同步提交 RDG 光栅绘制与呈现。两个后端共用一个 DLL。`FrameScheduler` 使用两个帧槽，`SurfacePresenter` 管理三缓冲交换链，`SurfacePacer` 统一管理帧头呈现节流、Reflex 低延迟睡眠与延迟标记。

**当前绘制加载页、主菜单全景图、设置菜单和延迟面板。** `UiFrameExtractor` 展开原版文字和二维元素，按 GUI 层排序合批，向原生层提交物理像素坐标、裁剪框、纹理和混合模式。菜单模糊按原版分界执行三轮横纵滤波。进入世界后背景随游戏时间渐变，世界几何、常规 HUD、物品模型和画中画暂未接入。建议在测试存档副本中运行 `runSmoke`。

RenderPearl 将 RGBA8/R8 像素资产和纹理视图托管给 `luciora-runtime`。除图集外的原版渲染附件、深度纹理、非 Cube 多层纹理和纯几何缓冲保留元数据，按需提供 CPU 映射。原版截图仍只执行围栏回调，读到的像素为零；验证模式通过独立 RDG 回读托管纹理。

## 帧会话

`FrameOrchestrator` 在采样输入前通过 `luciora_frame_begin` 开帧。每个表面同时只允许一帧；返回成功或超时时均持有帧句柄。关闭 Reflex 且等待预算为零时可请求无步进重绘，帧号为零。

`luciora_frame_submit_ui` 可选，每帧最多成功一次。原生层复制顶点和批次并保留相关纹理、视图，返回后 Java 可立即复用缓冲。`luciora_frame_submit` 同步提交并消费句柄，失败时也会释放帧载荷。隐藏窗口或中途退出时由 `luciora_frame_cancel` 取消。接口见 [frame.h](native/runtime/include/luciora/frame.h) 和 [ui.h](native/runtime/include/luciora/ui.h)。

## 纹理上传与回收

- Java 对象在主线程直接持有设备所属的原生指针。`close()` 幂等，纹理关闭后显式创建的视图仍有效。`faceView` 返回的借用视图随父纹理关闭。
- `writeToTexture` 从 `ByteBuffer` 的当前位置读取，直接缓冲可直接传给 FFM，堆缓冲只为本次上传拷贝所需字节。可写映射始终使用直接缓冲。无初始数据的原版区块几何堆即使带 `COPY_SRC` 也跳过暂存分配，纯传输缓冲保留 `writeToBuffer` 后上传的能力。
- 上传返回前将源矩形拷入紧凑字节块，调用方可立即释放 `NativeImage`。帧首 `SetupGraph` 导入有效纹理并调用 `MarkOutput`；没有存活句柄和视图的挂起上传直接丢弃。RDG 持有资源至帧槽回收。
- Cube 直接存储为六张 `Dim2D` 图像，Java 和 C ABI 使用原始面号，导入单面时使用第 0 层。全景图通过全屏三角形逐像素选面，按 85° 视场角、10° 俯仰角及原版旋转角采样。
- `LucioraGpuSampler` 只记录 Java 端偏好。UI 使用 `ShaderAbiBinder` 的固定采样器，取基础 Mip、U 轴寻址方式和放大过滤，两个轴共用寻址方式。
- 单批紧凑字节和预计对齐后的暂存量各按 32 MiB 控制，最多 4096 条。超预算前复用双帧槽调度器提交独立上传图，超大矩形按行分块。该预算只约束单批，两个槽的缓存页、Java 暂存和图集拼装空间需另计。正常提交不等待 GPU 空闲，复用忙碌帧槽时会等待该槽围栏。
- `AtlasUploader` 按 Mip 提交源图地址、帧位置与原版动画进度。原生层仅快照所需帧，实例化光栅绘制完成图集清零、边角留白和千分位插值。动画更新只覆写变化的含留白子区域。

## 客户端配置

Luciora 只读写游戏目录下的 `config/luciora.json`。Windows 首次启动默认生成 `D3D12`（非 Windows 默认 `VANILLA`）。旧版分散的配置文件不会自动导入。

```json
{
  "version": 1,
  "graphics": {
    "backend": "D3D12"
  },
  "reflex": {
    "mode": "ON",
    "overlay": "OFF",
    "flash": false,
    "pcl": false
  }
}
```

启动前可将 `graphics.backend` 设为 `VANILLA`、`VULKAN` 或 `D3D12`。从视频设置更改图形后端或 `reflex.pcl` 需要重启，其他 Reflex 选项可在运行时生效。手动编辑文件后重启游戏以重新加载。

| `graphics.backend` | 窗口与呈现 | NVIDIA Reflex |
| --- | --- | --- |
| `VANILLA` | 停用 Luciora 原生运行时与渲染 Mixin，由原版 `options.txt` 选择后端 | 不启用 |
| `VULKAN` | SDL Vulkan 窗口、原生 Vulkan 交换链 | `VK_NV_low_latency2` |
| `D3D12` | 普通 SDL Win32 窗口、DXGI 交换链 | NVAPI Reflex |

开发启动可传 `-PlucioraBackend=VANILLA|VULKAN|D3D12`，正式启动器可传 JVM 参数 `-Dluciora.backend=VANILLA|VULKAN|D3D12`（或使用原版 `--graphicsBackend` 强制走原版后端）。启动参数优先于配置文件，覆盖期间锁定后端控件，保留已保存的偏好。移除参数后恢复配置文件选择。后端变更需重启游戏。显式选择的设备初始化失败时会报告该后端的错误。

视频设置中的“图形 API”控件在原版选项后追加 `Luciora Vulkan` 和 `Luciora D3D12`；仅在本次启动选中这两个后端时才开放 Reflex 与延迟监测选项，切回原版选项则在重启后停用 Luciora 的全部运行时系统与渲染 Mixin。

## Reflex 与延迟监测

`luciora.json` 中的 `reflex.mode` 支持 `OFF`、`ON` 和 `ON_BOOST`，`reflex.overlay` 支持 `OFF`、`STATS` 和 `CHART`。

| 选项 | 功能 |
| --- | --- |
| NVIDIA Reflex 低延迟 | 关闭、开启（默认）、开启 + 增强。在兼容交换链上按帧切换，无需重建。增强档在 CPU 受限时保持 GPU 高频，可能增加功耗 |
| 延迟监测面板 | 关闭、数值统计、统计与曲线。进入世界并关闭菜单后显示在右下角 |
| 延迟闪光指示器 | 鼠标左键触发约 80 ms 全屏白色清屏，关闭 Reflex 时也可使用 |
| FrameView / PCL 遥测 | 仅 Windows（不依赖硬件 Reflex 支持）。更改后需重启游戏，改回启动时的值即可撤销重启提示 |

启动需要匹配的原生库。RadRay 检测所选后端的低延迟支持，`OFF` 在兼容交换链上仍调用每帧 Sleep 并保留遥测（由 Minecraft 原版限帧器限帧）。设备不支持（仍分配逻辑帧号以支持 PCL 遥测）、驱动未接管限帧、驱动跳过等待、等待超时或交换链降级时使用 Minecraft 限帧器。降级期间仍可切换档位，兼容交换链就绪后恢复采样。D3D12 的 NVAPI Sleep 是同步调用，非零等待超时不能中断已进入驱动的调用。

“输入至 GPU 完成”计算同一渲染帧的 `GpuRenderEndTimeUs - InputSampleTimeUs`。它从 SDL 采样前开始，止于 GPU 完成，未包含采样前的等待、显示器扫描及像素响应。各阶段可以重叠。每成功呈现 8 帧回收一次驱动时间戳，按原生帧号和表面代次关联，最多保留最近 4096 个帧号。

Windows 的 PCL 遥测提供 PCL Stats ETW 事件和主线程消息采样，供 FrameView 等外部工具使用。测量点击到屏幕发光还需 Reflex Analyzer 或 LDAT 等硬件。

### 历史数据：原版渲染路径下的 RTX 4080 实测

以下数据采自接管前，包含世界渲染负载。Windows 11、i7-13700K、驱动 621.47，Newisle 1.3.1 压力测试存档副本，窗口模式，渲染距离 16，关闭 VSync 和限帧。每种分辨率独立运行三轮，每个模式累计采样 90 秒。表中延迟是输入采样到 GPU 完成的时间，FPS 由相邻 Present 返回的间隔计算。

| 渲染尺寸 | 模式 | P50 / P95 / P99（ms） | 平均 FPS | 1% Low FPS |
| --- | --- | --- | ---: | ---: |
| 2200×1240 | Off | 1.419 / 2.056 / 4.370 | 824.7 | 220.3 |
| | On | 1.381 / 1.869 / 4.174 | 853.1 | 232.5 |
| | On + Boost | 1.394 / 1.783 / 4.237 | 850.9 | 232.8 |
| 5760×3240 | Off | 2.078 / 2.492 / 4.711 | 795.7 | 235.1 |
| | On | 2.075 / 2.535 / 4.695 | 782.0 | 231.2 |
| | On + Boost | 2.061 / 2.458 / 4.635 | 790.6 | 238.7 |
| 7680×4320 | Off | 3.191 / 3.320 / 5.337 | 585.7 | 234.0 |
| | On | 2.927 / 3.567 / 5.451 | 461.7 | 173.1 |
| | On + Boost | 2.936 / 3.976 / 5.530 | 460.9 | 173.8 |

共 576,281 帧，571,781 帧有有效输入到 GPU 时间戳（99.22%）。在这台机器上，逐帧直接查询 `vkGetLatencyTimingsNV` 也能复现每 128 帧少一份报告。8K 下 On 的 P50 降低了 0.264 ms，但 P95 增加了 0.247 ms，平均 FPS 降低约 21%。较低分辨率的中位数变化很小，结果仅代表本机和该场景。未测量外设到屏幕的端到端延迟。

## 构建与启动

需要 JDK 25 和 Gradle/Loom 本地缓存；运行依赖脚本另需 Python 3 与 Git（离线构建 SDK 另需 CMake 3.26+、Ninja 和 C/C++ 工具链）。先按下一节构建原生运行时。双后端验证需要 Vulkan SDK 的验证层和 Windows 可选功能“图形工具”中的 D3D12 调试层。

按需复制 [local.properties.example](local.properties.example) 到 Git 忽略的 `local.properties`，可配置 `proxy`、`gameRunDir`、`harnessRunDir`、`luisaSourceDir`、`radraySourceDir`、`lucioraNativeToolchain` 与 `parallel`。

```powershell
.\gradlew.bat --offline check
.\gradlew.bat --offline build
.\gradlew.bat --offline runClient
.\gradlew.bat --offline runSmoke -PlucioraValidation=true -PlucioraBackend=VULKAN
.\gradlew.bat --offline runSmoke -PlucioraValidation=true -PlucioraBackend=D3D12
```

`check` 会执行 `test`、`checkstyleClient`、`checkstyleHarness`、`checkstyleTest` 和 `verifyProductionJar`（校验正式 JAR 与源码 JAR 不包含 `dev/luciora/harness/**`、`luciora.harness.mixins.json`、JUnit 或测试资源）。

源码目录边界：

- `native/core` 管理设备、着色器绑定与窗口步进；`native/resources` 只依赖 RadRay，按入队顺序处理字节上传与自定义 RDG 任务。`native/runtime` 组合两者并导出分模块 C ABI，图集与 UI 在此层实现。
- C ABI 头文件位于 `native/runtime/include/luciora/`，实现位于 `native/runtime/src/abi/`，布局断言随对应实现维护。
- `src/client/java/dev/luciora/`：`bridge` 负责 FFM 绑定及布局，`config` 和 `latency` 独立于 Minecraft，`rhi` 适配 RenderPearl，`render` 管理设备会话、帧循环和提取器，`gui` 负责设置与 HUD，`bootstrap` 与 `mixin` 负责引导和转发。
- `src/harness/`：仅开发环境加载的独立 Fabric 模组 `luciora_harness`，通过 `LatencyController.PollHook` 挂载冒烟检查，不会打包进发布 JAR。
- `src/test/java/dev/luciora/`：JUnit 自动化测试。

开发运行和测试由 `-Dluciora.runtime` 指向 `luciora-runtime.dll`，依赖库从它的同级目录加载。发布包从 `META-INF/luciora/natives/windows-x64/` 提取到游戏目录 `.luciora/natives/v1/windows-x64/<联合 SHA-256>/`。缓存键包含按加载顺序排列的文件名和各自的 SHA-256；启动时校验并修复缺失、损坏的文件。两种模式均用 Java FFM 按绝对路径依次加载以下文件，无需修改 `PATH` 或进程 DLL 搜索目录。正式启动器建议添加 JVM 参数 `--enable-native-access=ALL-UNNAMED`。

```text
luisa-core.dll → luisa-ext-dxil-builder.dll → luisa-ast.dll → luisa-xir.dll
→ luisa-runtime.dll → luisa-dsl.dll → luciora-shader-codegen.dll → luciora-runtime.dll
```

## SDK 安装与原生工程构建

根目录的 [dependencies.lock.json](dependencies.lock.json) 固定 `RadRay` 与 `LuisaCompute` 的仓库和提交；若在 `local.properties` 中配置了 `radraySourceDir` / `luisaSourceDir`，脚本会直接原地校验本地干净检出，否则回退至 `external/RadRay` 和 `external/LuisaCompute`。

```powershell
python -B tools/dependencies.py restore
python -B tools/dependencies.py install --config Release
python -B tools/native.py --config Release
```

`restore` 校验或拉取锁定源码、递归子模块与 RadRay 第三方源码。`install` 离线构建并安装 RadRay 与 LuisaCompute SDK 到 `build/luciora_sdk/<triplet>/<variant>/`。

`tools/native.py` 使用同一工具链和变体的已安装 SDK，通过 Ninja 构建根目录 CMake 工程。构建目录为 `build/luciora_native/<triplet>/<variant>/`，模块产物保留在其下的 `native/<模块名>/`。例如，Windows 默认工具链的 Release 产物位于 `build/luciora_native/windows-x64-clangcl/Release/native/shader_codegen/`。

切换配置时，`install` 与 `tools/native.py` 使用相同的 `--config`、`--toolchain`、`--profiler` 和 `--no-lto` 选项。Release 默认启用 LTO。

`python -B tools/native.py --only shader_codegen --config Release` 仅需 LuisaCompute SDK。`--only runtime` 同时需要 LuisaCompute 和 RadRay SDK，会自动构建编译器并将全部运行依赖归集到 `native/runtime/`。完整构建后执行 `ctest --test-dir build/luciora_native/windows-x64-clangcl/Release --output-on-failure`，检查计算与光栅编译、双后端离屏绘制和像素回读、运行时 ABI、隐藏 Win32 窗口下的清屏呈现、缩放、挂起恢复和 Reflex 支持或降级路径。

Gradle `jar` 收录对应变体 `native/runtime/` 中的上述 8 个 DLL。先完成原生构建，再运行 `gradlew --offline build`。`-PlucioraNativeVariant=Debug` 可切换开发变体。Windows 上的 `check` 检查正式包的 DLL 清单，并在独立 JVM 中验证生产加载与缓存修复。

### 原生光栅着色器

`luciora-runtime` 在 C++ 中构造 LuisaCompute DSL，调用纯 CPU 的 `luciora-shader-codegen` 同步生成 SPIR-V 或 DXIL。设备、资源、PSO 和 RDG 由 RadRay 管理。开启验证时，运行时初始化会编译一个全屏三角形并检查 PSO 创建。D3D12 验证模式下绕过 PipelineLibrary，避免首次查询未命中产生调试层警告 971；独立缓存测试在正常模式下检查首次与重复创建。

- `ShaderAbiBinder::Compile` 接受普通 `MeshFormat`；仅依赖 `vertex_id` 等系统输入的顶点阶段可以传空网格，使用缓冲区自行读取顶点。视口高度保持正值，逻辑坐标 Y 向下，顶点阶段对裁剪空间 Y 乘一次 `ndcYFlip`（Vulkan `+1`，D3D12 `-1`）。当前 DXIL 光栅编译要求 Shader Model 6.2 或更高。
- `RasterProgram` 可跨帧复用。每次绘制用 `GlobalArgPacker` 按顶点阶段、像素阶段的根参数顺序设置值、缓冲区范围和纹理起始 mip。建图时依次调用 `Upload`、`DeclareResources`，准备时调用 `Prepare`。参数校验失败可修正后重试；开始向 RDG 注册资源后，参数即锁定。
- 录制时调用 `Draw` 或 `DrawIndexed`，传入 RadRay 绘制参数、对象 ID 和需要的顶点流。绑定器先绑定 PSO，再绑定顶点流，并将起始实例及顶点偏移同步写入绘制常量。索引绘制的 `VertexOffset` 支持负值，`FirstIndex` 只选择索引范围。示例见 [双后端离屏测试](native/runtime/tests/test_raster.cpp)。
- 给 `Buffer<T>` 上传只读动态数据时使用 `CreateDynamicStructuredBuffer<T>`，由 RDG 合并元素步长与设备对齐要求。直接调用 `CreateDynamicBuffer` 时须指定 `Alignment = sizeof(T)`，并保证 `SetBuffer` 的偏移与长度均为完整元素的字节数。
- 目前支持显式参数、采样纹理、缓冲区与纹理 UAV、16 槽采样器和 SPIR-V 常量 UBO。绑定器会拒绝隐式 LC 资源捕获、Bindless、打印、加速结构、间接派发缓冲、深度模板格式的 `Image<T>` 和同一纹理参数同时作 SRV/UAV 的情况。读写同一图像时应拆分为多个 RDG Pass。

开发验证请使用独立游戏目录和测试存档副本，游戏会保存存档并变更窗口状态。`runSmoke` 默认使用 `runs/harness`（可通过 `harnessRunDir` 覆盖）和存档 `saves/LucioraTest`（可通过 `-PlucioraWorld=<存档名>` 覆盖），结果写入该目录下的 `luciora-harness.txt`。可附加 `-PlucioraValidation=true` 启用所选后端的驱动验证和 RHI 验证。Harness 使用 Minecraft 离线开发模式，首次启动时自动完成辅助功能引导。测试期间保持窗口前台，避免失焦暂停或增强档自动降级。

- `runSmoke` 检查 SDL 窗口、设备信息和 DXGI 状态，操作视频设置控件，检查 VSync 提示和重启横幅。不传后端覆盖参数时还会切换并恢复保存的图形后端偏好。测试会切换限帧、窗口、VSync 和语言，验证三档遥测、闪光触发和截图围栏，退出世界后打开视频设置，逐级返回主界面，并在退出时恢复配置。
- 启用 `-PlucioraValidation=true` 时，`runSmoke` 在首次进世界和语言重载后回读 GPU 像素，核对各图集缺失纹理的所有 Mip 与留白、测试动画的首帧和插值、位图字形、Overlay 样点和全景图六面。退出时原生层输出存活句柄与上传统计。

## 清理工作区

先结束游戏和构建任务。清理脚本只使用 Python 标准库，`--dry-run` 可以和 `--all` 组合预览。

```powershell
python -B tools/clean.py --dry-run        # 预览日常清理
python -B tools/clean.py                  # 日常清理
python -B tools/clean.py --all --dry-run  # 预览完整清理
python -B tools/clean.py --all            # 完整清理，之后需要重新安装 SDK
```

- `gradlew clean` 清理 `build/` 下的 Java 和原生构建产物，保留 `build/luciora_sdk/` 和 `build/loom-cache/`。
- 日常清理还删除根目录的 `out/`、`logs/`、`crash-reports/`、JVM 崩溃日志和堆转储，以及根目录和 `tools/`、`src/`、`native/` 下的 `__pycache__/`。
- `--all` 额外删除 SDK、Loom 缓存和项目 `.gradle/`。Gradle 下次构建会重新生成项目缓存。若文件被占用，关闭 IDE 并运行 `./gradlew --stop`（Windows 使用 `.\gradlew.bat --stop`）后重试。

两种模式都保留游戏目录、`external/`、`benchmarks/`、`local.properties`、IDE 配置和用户全局 Gradle 缓存。

历史设计记录与归档见 `doc/history/` 及分支 `archive/titan-tier2-vanilla-pre-rewrite-215eb6d`。
