# Luciora

Luciora 是 Minecraft 26.4.1 的 Fabric 客户端渲染实验模组。客户端固定使用 Vulkan 和原生 Vulkan 交换链，关闭 DXGI 呈现。Mojang 管理渲染与呈现，`luciora-runtime` 借用同一设备，使用独立 VMA 和 `VK_NV_low_latency2`。需要能运行原版 Vulkan 后端的显卡及驱动。

## Reflex 与延迟监测

打开 **设置 → 视频设置**。在“显示”中选择 **NVIDIA Reflex 低延迟**，在下方“低延迟与遥测”中配置监测工具。Luciora 将图形 API 锁定为 Vulkan，关闭 DXGI 呈现，保留原版偏好。Reflex 设置单独保存到 `config/luciora-reflex.json`。旧配置的 `"chart": true` 和 `"chart": false` 分别对应 `"overlay": "CHART"` 和 `"overlay": "OFF"`，下次保存时自动迁移。

| 选项 | 功能 |
| --- | --- |
| NVIDIA Reflex 低延迟 | 关闭（默认）、开启、开启 + 增强。切换后按帧生效。增强档在 CPU 受限时保持 GPU 高频，可能增加功耗 |
| 延迟监测面板 | 关闭（仅 F3 显示）、数值统计、统计与曲线。右下角显示实际模式、调度来源、FPS、超时计数、有效样本数和各阶段 P50/P95 |
| 延迟闪光指示器 | 屏幕左侧的光学测试方块在按下鼠标左键时从深灰变白约 80 ms，关闭 Reflex 时也可使用 |
| FrameView / PCL 遥测 | 仅 Windows。更改后需重启游戏，改回启动时的值即可撤销重启提示 |
| 延迟对比基准测试 | 在世界内且 Reflex 交换链已激活时可启动，自动返回游戏。再次打开视频设置可以查看进度或取消 |

支持 `VK_NV_low_latency2` 第 2 版及以上的设备在 Reflex 关闭时仍可采样。原生库缺失或设备不支持时，低延迟选项置灰并显示关闭，悬停可查看原因。当前交换链不兼容时，游戏使用原版限帧；已选档位会在兼容交换链就绪后自动应用。

“输入至 GPU 完成”计算同一渲染帧的 `GpuRenderEndTimeUs - InputSampleTimeUs`。它从 SDL 采样前开始，止于 GPU 完成，未包含采样前的等待、显示器扫描及像素响应。各阶段可以重叠。面板每秒更新 4 次，统计最近 5 秒内同一交换链代次、模式、驱动间隔的样本，最多保留最近 4096 个帧号。报告会延迟返回，空白或 `—` 表示缺少有效时间戳。曲线中绿色为输入至 GPU 完成，黄色为系统队列，蓝色为 GPU，紫色为驱动等待。纵轴按近期 P95 在 5、10、20、40 ms 间自动切换，超出部分截顶。

测试时保持场景和视角稳定，建议关闭 F3、曲线和验证层。预热 10 秒，依次运行 `OFF/ON/ON_BOOST`、反序、正序；每段跳过 4 秒再测 30 秒，末尾预留 2 秒收集报告，约 318 秒。测试期间保持活动帧率，结束时恢复配置模式。暂停菜单、设置和视频设置会暂停计时，返回游戏后再等待 4 秒恢复采样。离开世界、打开其他界面、改变帧率上限或垂直同步、最小化窗口或重建交换链会中止测试。结果写入游戏目录 `benchmarks/reflex-<时间戳>/`：

- `frames.csv` 保存逐帧数据（微秒）、实际调度结果和组别，可分轮复核。无报告的帧仍保留，缺失字段不参与分位数计算。
- `summary.json` 按模式统计有效覆盖率、FPS、最慢 1% 帧的平均帧间隔对应的 FPS、均值和 P50/P95/P99（毫秒）。`SavedMs` 等于 Off 减当前模式，正值表示延迟下降。限帧时 On 使用驱动限帧，Off 使用原版限帧，建议先关闭 VSync 并将帧率设为不限。

Windows 的 PCL 遥测提供 PCL Stats ETW 事件和渲染线程消息采样，供 FrameView 等外部工具使用。测量点击到屏幕发光还需 Reflex Analyzer 或 LDAT 等硬件，将感光区对准左侧方块。Linux 使用驱动时间戳。

### RTX 4080 实测

Windows 11、i7-13700K、驱动 621.47、扩展 Revision 3，Newisle 1.3.1 压力测试存档副本，窗口模式，渲染距离 16，关闭 VSync 和限帧。每种分辨率独立运行三轮，每个模式累计采样 90 秒。表中延迟是输入采样到 GPU 完成的时间，FPS 由相邻 Present 返回的间隔计算。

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

需要 JDK 25 和 Gradle/Loom 本地缓存；运行依赖脚本另需 Python 3 与 Git（离线构建 SDK 另需 CMake 3.26+、Ninja 和 C/C++ 工具链）。

按需复制 [local.properties.example](local.properties.example) 到 Git 忽略的 `local.properties`，可配置 `proxy`、`gameRunDir`、`harnessRunDir`、`luisaSourceDir`、`radraySourceDir`、`lucioraNativeToolchain` 与 `parallel`。

```powershell
.\gradlew.bat --offline check
.\gradlew.bat --offline build
.\gradlew.bat --offline runClient
.\gradlew.bat --offline runSmoke
.\gradlew.bat --offline runBenchmark
```

`check` 会执行 `test`、`checkstyleClient`、`checkstyleHarness`、`checkstyleTest` 和 `verifyProductionJar`（校验正式 JAR 与源码 JAR 不包含 `dev/luciora/harness/**`、`luciora.harness.mixins.json`、JUnit 或测试资源）。

源码目录边界：

- `src/client/java/dev/luciora/`：`diagnostics` 负责延迟采集与统计（`LatencyBenchmark` 保留在此以维持包内访问边界），`bridge` 负责 FFM 原生桥接，`client` 负责正式客户端运行时（含 `gui/ReflexVideoOptions` 和视频设置与开发测试共用的 `benchmark/ReflexBenchmarkController`）。
- `src/harness/`：仅开发环境加载的独立 Fabric 模组 `luciora_harness`，包含 `ReflexSmokeTest` 和 `ReflexBenchmarkRunner`，通过 `ReflexController.PollHook` 挂载；不会被 `runClient` 加载，也不会打包进发布 JAR。
- `src/test/java/dev/luciora/`：JUnit 自动化测试。

Linux 使用 `./gradlew`。开发运行和测试从本机的 `build/luciora_native` 加载动态库。发布包从 `META-INF/luciora/natives/<平台>/` 按内容摘要提取至游戏目录 `.luciora/natives/v1/`。正式启动器建议添加 JVM 参数 `--enable-native-access=ALL-UNNAMED`。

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

仅构建运行时可用 `python -B tools/dependencies.py install --only radray --config Release` 和 `python -B tools/native.py --only runtime --config Release`。安装了 Vulkan SDK 时，CTest 还会测试真实设备借用、失败回滚与无 Reflex 降级。使用 `ctest --test-dir build/luciora_native/windows-x64-clangcl/Release --output-on-failure`，Linux 按本机 triplet 调整路径。

Gradle `jar` 收录构建目录中已有的对应变体。制作双平台包前准备好 `windows-x64-clangcl/Release/native/runtime/luciora-runtime.dll` 和 `linux-x64-gcc/Release/native/runtime/libluciora-runtime.so`，再运行 `gradlew --offline build`。`-PlucioraNativeVariant=Debug` 可切换开发变体。

开发验证请使用独立游戏目录和测试存档副本，游戏会保存存档并变更窗口状态。`runSmoke` 和 `runBenchmark` 默认使用 `runs/harness`（可通过 `harnessRunDir` 覆盖）和存档 `saves/LucioraTest`（可通过 `-PlucioraWorld=<存档名>` 覆盖），结果写入该目录下的 `luciora-harness.txt`。两者互斥，且可附加 `-PlucioraValidation=true` 启用 Vulkan Validation。

- `runSmoke` 操作视频设置控件，检查原版选项锁定、VSync 提示、Windows 重启横幅、基准测试启停和主菜单可用性。测试会切换限帧、窗口、VSync 和语言，抓取设置、面板与闪光方块截图，并在退出时恢复配置。
- `runBenchmark` 等待世界加载，运行约 318 秒的三轮对比测试，导出 CSV 和 JSON 后退出。自动测试期间打开菜单会中止测试。

仍兼容旧启动参数：`-PlucioraSmoke=true` 与 `-PlucioraBenchmark=true` 配合 `runClient` 会切换至对应 Harness 模式并默认使用 `harnessRunDir`（显式传入 `-PgameRunDir=...` 时保留原目录）。两种自动模式仅用于 Loom 开发启动。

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
