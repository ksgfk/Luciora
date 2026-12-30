# Pre-M3 基础加固验收

本次覆盖[加固计划](2026-12-23-pre-m3-foundation-hardening-plan.md)的 F1.1、F2、F3 和 F4。按本次范围暂缓 F1.2，Sodium 仅参加视觉与冲突检查。未作 Sodium 静止慢帧归因，也未据此解除 M3 的全部门禁。

## 后续复验（基于 `f2e233b`）

本节记录移除 `World.Cull` 后的增量验证。下文的发布包哈希、576 对截图和配套 CSV 保留初次验收时的构建与测量口径。

- L3 继续通过 `upserted_sections` 和 `removed_section_ids` 维护 360° 常驻表。主视图按原版 `LevelRenderer.visibleSections()` 的顺序缓存 `visible_section_ids`、面数和实际引用的页。原版清空列表、网格替换、上传迁移、退役和纪元切换均使缓存失效。
- 公共地形回放移除了固定距离分桶、原子计数和 Compute Pass。SOLID 与 CUTOUT 通过 `VisibleScene::Emit` 合并连续的可见朝向范围，每层每个非空页提交一次 `DrawIndexedIndirect`。同页内保持原版相对顺序，索引统计来自实际生成的参数。场景 ABI v11、GPU ABI 76 和 RadRay `57bef5d2` 均未改变。
- 额外深度视角使用主视图候选集。地形 CPU 视锥、地形着色器和刚体深度共用 `DepthView` 的旋转结果。未来需要屏幕外投影物时，由具体世界管线选择额外候选集。
- 已提交的 `ZeroBaseDraws` 仍用于 D3D12 原版和已核验的 Fabric 扩展地形，包括保序的半透明间接批次。着色器契约通过后，封帧时还要核对主机写入范围、映射关闭状态和每条索引间接参数的 `baseVertex`。仅全零批次使用零基址变体，允许非零 `firstIndex` 与 `firstInstance`。证据不足时使用通用管线。绘制组回滚同步撤销候选和画布重写位置。

Release RHI 构建 ID 为 `bdacd7540028eb1c7550698b15bcbac3444a712aabb0b41838438a6d18d553e6`。移除独立剔除着色器后，内置程序从 11 个减至 10 个。Debug 和 Release 均通过当前全部 4 项 CTest，覆盖视角旋转、可见 ID 换序和无需重传的驻留复用。84 项 Java 测试、19 项 Python 测试、Checkstyle、改动文件的 clang-format 与 7 个编译单元的 clang-tidy 均通过。

使用完整 Fabric API、默认资源和两种透明度设置，开启驱动验证，复用初次验收的同源 Mojang 参考图。Vulkan 首次启动遇到本机失效的 Epic Overlay 清单，沿用原验收的空隐式层目录重跑。下表仅计入通过检查的运行，场景和驱动验证错误均为 0。

| 后端与管线 | 截图对数 | 最大 RGB MAE | 接受帧数 | 证据目录（`build/probes/`） |
| --- | ---: | ---: | ---: | --- |
| D3D12 · `luciora:vanilla` | 36 | 1.422 | 4,289 | `uncull-d3d12-vanilla` |
| Vulkan · `luciora:modern` · `--depth 2` | 36 | 1.142 | 4,510 | `uncull-vulkan-modern` |

D3D12 关闭 OIT 的结束帧保有 1,063 个驻留区段，主视图提交 484 个区段和 6 个缓冲页。Vulkan 两场均记录到 `World rigid depth active`。

另用下方同一 Tideworn 存档和预设，在完整 Fabric API、D3D12、`luciora:vanilla`、L3 下跑一轮。静止 3,866 帧和飞行 8,474 帧均通过 Java 与 Native 的可见区段、面数和缓冲页数校验。两窗口的每条采样记录均满足 `terrainRecords = solidRecords + cutoutRecords`，两层索引数均为 6 的整数倍。异步 GPU 统计按窗口取均值。

| 窗口 | FPS | 1% Low | 平均可见区段 | 平均缓冲页 | SOLID 索引/帧 | CUTOUT 索引/帧 | 受管间接调用/帧 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 静止 | 257.7 | 140.2 | 4,129 | 25 | 14,277,942 | 15,993,174 | 21.00 |
| 飞行 | 188.3 | 36.3 | 4,612.3 | 39.2 | 14,401,763 | 13,593,188 | 34.26 |

原始数据在 `build/benchmarks/uncull-tideworn/1-vanilla-vanilla-d3d12/`。该轮包含已提交的零基址优化与上传暂存池，仅用于回归检查，无法据此单独量化移除 `World.Cull` 的帧率收益。

## 环境与实现边界

在 Windows x86-64、RTX 3060、Java 25、Minecraft 26.4 上验证。基于 `cef44f6` 工作树，RadRay `57bef5d2` 与 LuisaCompute `97b66923` 保持锁定且工作树干净。Release RHI 构建 ID 为 `442e25663a5f0d4c2379cd7ccf5d278f83a5341cf87e94e27eb0c0e0333d7763`。场景 ABI 维持 v11，GPU ABI 更新到 76。Vulkan 运行时将隐式层搜索目录指向空目录，避免本机失效的 Epic Overlay 清单影响日志。显式驱动验证保持启用。

- F2 按确认后的准入规则检查合并结果。26.4 的层执行位于 `ChunkSectionsToRender`，该类、调度器、区段、上传缓冲和已编译网格仍作整类排他检查。`LevelRenderer` 比对核心方法的指令与异常区间，仅对本地改写和可证明的非取消式返回发布做归一化。构网扩展按层供应、写入追踪与尾部拷贝契约核验。运行中发现外来地形消费者会撤销省略，在下一帧前按区段重建边界释放独占池。
- F3 两条管线共享几何能力。`luciora:vanilla` 直接使用原版主目标。`luciora:modern` 请求线性 RGBA16F、R8 响应蒙版与独立 UI，遇到 Tiled OIT 或不兼容绘制时逐帧退回 LDR。最终输出仍为 SDR。
- F4 使用 64 字节步长承载 52 字节材质描述符。世界帧显式携带材料、图集、光照、LUT、接管等级与逐绘制能力。管线在帧内只读快照上调度剔除、额外深度视角、保序绘制和镜像解析。现代画布声明并绑定全部输入，尚未启用新的材质光照或阴影算法。

## 构建和发布包

| 检查 | 结果 |
| --- | --- |
| clang-format、clang-tidy、Checkstyle | 112 个原生文件格式检查、56 个编译单元静态检查和 Java 规则通过 |
| Java 与 FFM | 74 项 Java 测试，Debug / Release 各 25 项原生场景测试，无失败或跳过 |
| RHI | 初次验收时 Debug / Release 各 5 项 CTest 全过，包含当时的 `gpu.world_cull`。移除后的 4 项结果见上方复验。 |
| Python | 18 项工具单测通过，含两种管线的正反顺序与画布证据检查 |
| 平台包 | 离线构建、Schema 5 包结构和哈希校验通过。无开发库目录覆盖，载入场景库、运行时和 6 个 Luisa 伴生库 |

首轮发布包探针发现部分审计仍依赖开发目录参数，已统一测试驱动的原生模式判断。最终发布包验证使用空的 `runs/scene-package-async`，测试驱动仅来自独立 Harness。设备和管线由 `config/luciora.json` 指定，未传 `luciora.native.dir`、`luciora.rhi.dir`、后端或管线覆盖。日志确认 D3D12 验证开启、现代管线、完整 Fabric API L3、0A 和场景审计 1,635/1,635。场景库随 FFM 生命周期释放，运行时与伴生库使用内容缓存。测试启动方式见 [README](../../../README.md#打包)。发布包 `luciora-0.1.0-windows-x86_64.jar` 的 SHA-256 为 `8241131c13dd076620f56dbd1c7b483a82a40f102a5aa30fbc3b9298d1b07e9d`。

## 视觉和驱动验证

每组使用同源 Mojang 参考图，普通和 PBR 资源各跑两种透明度设置。每种设置检查 9 个阶段各 2 个时点，共 72 对。逐对要求 8 位 RGB MAE < 3。原版使用完整 Fabric API 并要求 `Terrain epoch L3=true veto=none`。Sodium 保留 `VK_INDIRECT`。最终 576 对逐对通过，最大 MAE 为 1.989。表内共接受 52,617 帧，场景错误和驱动验证错误均为 0。原始截图、每对误差及日志保存在本机 `build/probes/<证据目录>/`。

| 后端 | 地形 | 管线 | 对数 | 最大 MAE | 接受帧数 | 证据目录 |
| --- | --- | --- | ---: | ---: | ---: | --- |
| D3D12 | Vanilla | vanilla | 72 | 1.989 | 3,474 | `final-d3d12-vanilla-vanilla` |
| D3D12 | Vanilla | modern | 72 | 1.857 | 2,890 | `final-d3d12-vanilla-modern` |
| D3D12 | Sodium | vanilla | 72 | 1.600 | 9,344 | `final-d3d12-sodium-vanilla` |
| D3D12 | Sodium | modern | 72 | 1.354 | 7,829 | `final-d3d12-sodium-modern` |
| VULKAN | Vanilla | vanilla | 72 | 1.731 | 4,372 | `final-vulkan-vanilla-vanilla` |
| VULKAN | Vanilla | modern | 72 | 1.346 | 4,378 | `final-vulkan-vanilla-modern` |
| VULKAN | Sodium | vanilla | 72 | 0.954 | 10,025 | `final-vulkan-sodium-vanilla` |
| VULKAN | Sodium | modern | 72 | 1.184 | 10,305 | `final-vulkan-sodium-modern` |
修正取景干扰后的首轮矩阵通过 576 对，最大 MAE 为 2.352。调整注册线程分工后，使用同一批参考图重新验证。上表只统计最终构建。

首次 D3D12 Sodium 现代管线 OIT 取景时，两头牛走进第 7 阶段镜头，两个时点 MAE 为 6.760 和 6.752。专用探针在该地形取景点短时隐藏附近非玩家生物，再采集参考图和两条管线。比较区域、采样时点和阈值保持一致。该处理不作用于 Tideworn。另一次在重新编译 Harness 时启动的 D3D12 原版客户端未能加载 Mixin，重跑该组后统计。D3D12 验证层记录了管线缓存未命中提示 ID 971。此提示与描述符绑定无关。

## 回退和多视角

| 夹具 | 后端 | 检查 |
| --- | --- | --- |
| hook、level-hook | Vulkan | `DispatcherHookMixin` 与 `LevelRenderer.extractSectionDrawGroups` 外部处理器均锁定 L1，保留目标与注入证据 |
| hot、layout | D3D12 | 先授予 L3，热注册或布局改变后撤销，重新进入 L1 |
| reload | Vulkan | 资源包覆写 terrain.fsh 后重建并降至 L1 |
| source、sodium-source | D3D12、Vulkan | 原版与外部间接批次均保留原绘制 |
| rtt、invert、blend | Vulkan、D3D12、D3D12 | 私有 R8 回读、GUI 反色、特殊混合令整帧回退 LDR |

冲突组使用现代管线，共 10 个用例，日志在 `build/probes/accepted-<用例>`。另外设置 `--depth 2`，分别使用 Vulkan PBR 和 D3D12 默认资源验证现代管线的地形与刚体深度。两组日志均出现 `World rigid depth active`，分别接受 1,017 和 746 帧。

## Tideworn 原版性能

D3D12 Release，关闭 profiler 和驱动验证。原地使用同一个 Tideworn 存档，每场预热前执行[同一预设](../../../tools/benchmarks/tideworn.json)中的晴天、正午、旁观者与定位指令。分辨率 1920×1080，视距 32，模拟距离 8，关闭 OIT。每场静止 15 秒，飞行 45 秒，独立 JVM 串行采样。结果见[分场 CSV](2026-12-23-pre-m3-foundation-hardening-verification.csv)。

[历史记录](2026-12-23-capability-decoupling-and-flagship-vanilla-verification.md)使用 RTX 4080。本次从 `71648af` 导出旧代码，在 RTX 3060 上重新构建旧场景库、GPU ABI 75 运行时及客户端。两版使用相同依赖锁、精简原版类路径和 L3，顺序为旧版、直通、现代、现代、直通、旧版。旧版 M2 和新版现代管线均从日志确认实际进入 0A。表内是两场算术平均，专用显存按进程采样。窗口均值以 `windows.csv` 的起止时间筛选 `memory.csv`，全场峰值包含加载与预热。

| 管线 | 窗口 | FPS | 1% Low | 主线程 ms | GPU ms | 窗口显存均值 MiB | 全场峰值 MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 71648af M2 | 静止 | 228.5 | 150.2 | 2.452 | 4.146 | 722.1 | 946.6 |
| luciora:vanilla | 静止 | 238.1 | 154.5 | 2.314 | 3.969 | 690.0 | 946.5 |
| luciora:modern | 静止 | 233.2 | 164.3 | 2.195 | 4.057 | 690.1 | 946.6 |
| 71648af M2 | 飞行 | 149.5 | 29.2 | 5.012 | 3.935 | 918.3 | 946.6 |
| luciora:vanilla | 飞行 | 150.0 | 27.4 | 4.978 | 3.785 | 874.9 | 946.5 |
| luciora:modern | 飞行 | 148.9 | 30.3 | 4.965 | 3.946 | 917.5 | 946.6 |

现代管线相对同机旧版，静止与飞行平均帧率分别变化 +2.0% 和 −0.4%，主线程耗时分别变化 −10.5% 和 −1.0%，GPU 耗时分别变化 −2.2% 和 +0.3%。两次配对未见持续的 CPU 或 GPU 回退，样本量不足以证明统计等价。直通管线飞行 1% Low 比旧版低 6.4%。关闭画布后，飞行窗口的平均专用显存低 42.6 MiB，两条新管线全场峰值均值仅相差 0.08 MiB。没有测到计划中估计的固定 77 MiB 峰值降幅。

118 条管线的主线程注册耗时如下。现代管线两场均低于 30 ms。直通管线首场超出该值，第二场通过，尚不能保证所有启动场景均低于 30 ms。

| 同机运行 | 第一场 ms | 第二场 ms |
| --- | ---: | ---: |
| 71648af M2 | 57.52 | 36.55 |
| luciora:vanilla | 56.39 | 17.68 |
| luciora:modern | 24.87 | 17.75 |

另有完整 Fabric API 下的两轮数据，记录于 CSV 的 `beforeOptimization`。两轮中直通管线平均静止 194.6 FPS、飞行 87.4 FPS，现代管线分别为 176.7 和 85.3 FPS。主线程注册耗时在 34.42 至 82.45 ms 之间。随后把绑定排序、实例槽位映射和原生描述符准备移到着色器编译线程，保留主线程的通道布局查找和设备注册。完整 API 与精简原版的构网实现、类路径和注册实现有差异，不能据此单独归因。
