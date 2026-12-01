> - 适用: 恢复依赖、构建、测试、启动与分发 Raynium
> - 权威: 本文维护当前可执行命令、测试覆盖与产物边界；ABI、内容缓存和加载契约归互操作文档，代码与配置规范归编码与工程规范
> - 锚点: `build.gradle`, `gradle/native.gradle`, `gradle.properties`, `local.properties.example`, `native/CMakeLists.txt`, `native/CMakePresets.json`, `native/dependencies.json`, `native/radray.lock.json`, `native/cmake/profiler-dependency/CMakeLists.txt`, `tools/fetch_radray.py`, `tools/build_dependencies.py`, `tools/native.py`, `tools/benchmark.py`, `tools/validate_visual.py`, `src/test/java/dev/raynium/bridge/*.java`

# 构建与测试

以下命令在 Raynium 根目录执行。Java/IDEA 与 `local.properties` 设置见[开发环境](dev-environment.md)，配置命名与分层约束见[编码与工程规范](conventions.md)。
普通 `build` 编译 Java、按需生成默认着色器包、执行常规 JUnit 与 Python 工具测试，生成 Java 模组 JAR。native 运行库通过单独的任务构建。
payload、ABI、缓存和关闭顺序见[互操作与加载](../architecture/interop.md)。

开发、验证与采样的按日期记录见[历史索引](../history/README.md#开发验证与采样记录)。

## Java 构建与运行

```powershell
.\gradlew.bat build
.\gradlew.bat runClient
```

开发游戏目录默认为 `run/`，日志位于其 `logs/latest.log`，可在 `local.properties` 中通过 `gameRunDir` 调整。
选中 Raynium 后端时需要 native payload。普通 `runClient` 不依赖 stage 任务，可使用 `'-Draynium.native.dir=<已有 stage 或快照目录>'` 指定已准备的运行库；未指定时，加载器查找模组自带的 payload。需要一并构建运行库时运行 `runClientNative`。

原版参考入口独立于 native 构建与加载，仅挂载 `raynium-harness`（`src/harness`），类路径不包含核心 `raynium` 模组：

```powershell
.\gradlew.bat runClientReference
```

该入口使用原版渲染并以 `--graphicsBackend VULKAN` 选择后端；检查日志中的 `Using graphics backend`，原版回退不算 Vulkan 对照。
存档、资源包及 options 由游戏目录提供；需要临时进入测试存档或开启原版 Tracy 图像采集时，使用标准 `--args="..."`（如 `--args="--quickPlaySingleplayer validation --tracy"`）。

`tools/benchmark.py` 与 `tools/validate_visual.py` 通过 Gradle 任务 `writeLaunchSpec` 导出 `build/native/launch-spec.json`，由 Python 在独立会话中直接启动 `KnotClient` JVM。参考模式只挂载 `raynium-harness`。Raynium 模式另挂载核心，写入会话的 `<game>/config/raynium.json`，并传入 `-Draynium.native.dir=<stage>`。

视觉驱动通过 `-Draynium.validation.config=<JSON 路径>` 显式开启，不能与 `-Draynium.benchmark.config` 同时使用。参考场景配置见 [vanilla-scenes.json](../../tools/validation/vanilla-scenes.json)，包含平台布置、实体、物品、普通透明/OIT、GUI、重载、线框与雨天。配置中的命令会修改测试存档，须使用专用测试存档。
`VisualValidation` 位于 `src/harness`。参考模式和 Raynium 模式的视觉 runner 都挂载该模组并传入场景配置。服务端命令完成后，驱动设置相机，等待指定帧数、时长和区块编译，再经原版截图入口保存 PNG。可指定 `gameTime`、`animationMillis`、`partialTick`、`rain`/`thunder`、`vignetteBrightness`、`wireframe`、`reload`、`postEffect` 和 `screen`，并支持顶层 `defaults`。视觉模式固定 GUI 鼠标位置及光照闪烁；动画时钟作用于附魔、sprite、世界边界、实体 `tickCount` 及末地水晶，`gameTime` 固定世界年龄与末地闪光状态。维度有默认世界时钟时，服务端将它暂停在同一刻，截图时核对客户端读数并写入 `worldClockTicks`；切换场景或结束验证时恢复该时钟先前的运行状态。产物写入配置目录，包括各场景 PNG、设置和 `visual-result.json`。驱动在场景开始以及命令完成、进入稳定等待时分别重置五分钟超时，验证结束后关闭游戏。测试驱动完成不代表图像差异已获接受。

`requiredSolidTerrain` 可列出 `[x, y, z, 方块 ID]`。驱动在执行场景命令前等待对应区块到达客户端，截图前检查指定方块和所在区块分段的可见性与实心层网格上传。字体组用此检查等待首场平台就绪。

线框场景在固定相机处临时关闭智能遮挡剔除，让视野内可编译的区段完成编译、网格上传和淡入。驱动恢复原先的剔除设置并重建遮挡图，等待区块列数量和有序区段绘制列表连续 24 帧稳定后截图。结果记录 `loadedTerrainColumns` 和 `visibleTerrainSections`。原版参考与 Raynium 使用同一流程。

含 `debugEntries` 的场景在截图前等待期间将暂存线条批次按两个顶点对齐。线条着色器以顶点编号的奇偶性选择扩展方向，原版参考和 Raynium 的线条批次均从偶数顶点开始。
设置 `animationMillis` 的场景在命令和资源重载完成后显式调用一次原版纹理 tick，使冻结世界也应用目标 sprite 帧与插值时刻；正常游戏与性能路线不启用此行为。
设置 `guiGlyphs` 的场景在采集前重置原版字体图集。驱动解析列表中的本地化文本，按 Unicode 码点固定预烘焙顺序。当前暂停菜单和标题全景使用该配置。
[validate_visual.py](../../tools/validate_visual.py) 在模式循环前仅调用一次 Gradle 完成构建并写出 `launch-spec.json`，默认复制视觉夹具存档，运行原版参考和宿主支持的 Raynium 后端，输出原图和放大差分图，并按 64 像素区域统计差异；差分步骤依赖 Pillow 和 NumPy，可用 `--compare-only` 重建差分。指定 `--in-place-world` 时，各会话独立保存世界和玩家元数据，通过 Windows 目录联接或 Linux 符号链接读取原存档的区块、实体和 POI 文件。脚本在会话期间持有原存档的 `session.lock`，并给游戏传入 `-DMC_DEBUG_ENABLED=true -DMC_DEBUG_DONT_SAVE_WORLD=true` 以禁用世界保存。`--tracy-images` 会向游戏传入 `--tracy`。[vanilla-effects.json](../../tools/validation/vanilla-effects.json) 包含特殊材质、内置后处理、屏幕覆盖与维度切换。

水下场景用 `waterVisionTicks` 固定玩家眼睛入水后的适应时间。原版按此输入计算水雾距离，截图结果中的 `waterVision` 记录实际适应值。

联调 Fabric Mod 时可重复传入 `--mod <本地 JAR>`，依赖 JAR 一并传入。`--render-pipeline raynium:vanilla` 或 `--render-pipeline raynium:test_urp` 选择 Raynium 世界模式。[Visuality 场景](../../tools/validation/mod-visuality.json) 在同一相机位采集模型、经过自定义顶点消费者的模型及三种 Mod 粒子，结果记录动态顶点与粒子数。

`python tools/test_mod_shader_compat.py` 在宿主支持的每个后端运行 Debug 合成 Mod 像素测试，并从日志确认各后端均启用了 RHI 与驱动校验。遇到 native 告警或错误时脚本返回失败。原始日志保存在 `build/verification/mod-shader-*/native.log`。
每个对照后端的 `<mode>/differences/report.json` 汇总通过数、失败图名，以及每张图和每个 64×64 超差块的统计。RGBA 任一通道相差超过 2 的像素计入 `pixelsAbove2`。双方中心像素的四个通道都落入对方 3×3 邻域的通道极值范围（含 ±2 容差）时，计为边缘抖动。

如果全图经过上述检查只剩一个离群像素，门禁还会检查它是否符合纹素边界的特征。该像素的 RGB 通道差均须 ≤32，alpha 差须 ≤2，周围八邻域中的像素差均须 ≤2。在以它为中心的 7×7 范围内，两种中心颜色须各自在两张图的同一邻近位置出现，按完整 RGBA 匹配，容差为 ±2，且两图在该位置各通道的差也均须 ≤2。满足条件时，该像素计入 `edgeJitterPixels`，并用其子项 `texelBoundaryPixels` 单独标出。其余离群像素计入 `outlierPixels`。

每张图要求 `outlierPixels == 0` 且 `edgeJitterPixels <= 16`。加入 `--enforce-gate` 后，任一图超限都会在标准错误列出指标并以 1 退出。同后端严格比对可加 `--max-edge-jitter 0`，此时任何通道差超过 2 的像素都会导致失败。

`particles` 显式列出原版 `ParticleOptions` codec 数据、位置、速度及数量；配合 `particleSeed`/`particleTicks`，在场景稳定后通过原版粒子工厂和 tick 生成固定状态，并停用该场景的自动粒子添加与推进。种子覆盖粒子实例、引擎以及 `SpellParticle` 的静态随机源。未指定 `particles` 时保留原版粒子行为。`blockAnimations` 按方块位置设置附魔台 `time`/`flip`/`open`/`rotation` 或折跃门 `age`/`cooldown`，原版渲染器继续提取这些固定输入。`panorama` 和 `textureExports` 调用原版全景截图及纹理导出入口，等待 PNG 写完后推进场景；差分工具同时比较这些导出图像。结果中的 `selectedVanillaPipelines` 记录场景选择过的目录管线，供覆盖核对，不代表每个像素或管线变体已获验收。

[vanilla-interactions.json](../../tools/validation/vanilla-interactions.json) 固定物品使用、图腾激活、调试线、地图和方块裂纹输入。`useItemTicks`/`useItemHand` 设置原版当前物品的使用时刻与手；`activationTicks` 固定图腾激活的 0–39 tick；`debugEntries` 指定原版调试项，`breakingBlock` 指定位置和阶段。`mapPattern` 创建并锁定原版地图保存数据、固定颜色并通过原版更新包交给客户端；`screen=title` 打开标题全景。`clearNotifications` 仅在显式配置的视觉场景中清除异步聊天和 toast，避免它们的实际到达时间干扰世界像素比较。

[vanilla-specials.json](../../tools/validation/vanilla-specials.json) 提供风灵、狼盔甲、纹饰、拴绳、临时方块、闪电及龙的输入。`discardEntities` 在场景命令执行前从测试存档的玩家所在维度移除已加载的非玩家实体，防止冻结世界中的死亡动画延续到下一场。`animationMillis` 同时固定实体 tick 和闪电几何种子。`breezeIdleTicks` 配合 `animationMillis` 固定风灵待机动画的已播放 tick。`guardianPose` 固定守卫者的尾摆和尖刺，`phantomFlapTime` 固定幻翼振翅相位，幻翼自身的火焰由召唤命令中的 `Fire` 指定。`entityHurtTicks`/`dragonDeathTicks` 固定对应提取状态。`visualLightning` 使用原版闪电的仅视觉标志，避免随机点火改变场景光照。`clouds` 选择 `fast`/`fancy`/`off`。`requiredEntities` 在截图时检查客户端实体已到达，结果保存实体类型计数。runner 拒绝 MC 场景解码警告、native abort 和 GPU validation 错误，防止原版将无效输入回退为默认内容后仍通过采集。

世界与交互组的首场用 `disableMobSpawning` 关闭测试世界的自然刷怪，并在召唤场景指定的实体前丢弃已加载的非玩家实体。[世界场景](../../tools/validation/vanilla-scenes.json) · [交互场景](../../tools/validation/vanilla-interactions.json)

特殊实体配置在顶层启用 `stableFeatureBatches`。视觉驱动按批次键的插入顺序遍历原版 `SimpleFeatureRenderPhase` 的分组，使折跃门光束与龙死亡光线重叠时使用固定的经典透明绘制顺序。原版参考、D3D12 和 Vulkan 使用相同的设置。

`tools/validation/create_resource_pack.py` 生成隔离的模型、不同尺寸纹理、插值动画和 bitmap 字体输入；使用其输出的 `options.txt` 时，视觉 runner 同时复制相邻 `resourcepacks`。`--truetype-font <本地字体路径>` 将字体复制到生成的测试包以覆盖灰度字形，`--oversized-gui-item` 将钻石 GUI 模型放大并设置 `oversized_in_gui`，触发原版超尺寸物品绘制；字体文件不加入源码。`--translucent-compass` 修改原版指南针纹理的 alpha，由原版材质分析选择透明特殊闪光变体。
[vanilla-gallery.json](../../tools/validation/vanilla-gallery.json) 的 `screen=gallery` 使用原版提取 API 绘制皮肤、书本、旗帜、图表和物品，`galleryPhase` 固定皮肤旋转与翻书状态，场景包含重复帧和连续资源重载。该夹具按 640×360 GUI 布局使用，1280×720 窗口选 `guiScale=2`，并配合上述超尺寸物品测试包。
视觉驱动从原版画中画 blit 入口记录 `pictureInPictureTypes`，`requiredPictureInPicture` 声明必须出现的类型；缺少类型时失败，缓存命中也记录实际 blit 类型。
[vanilla-fonts.json](../../tools/validation/vanilla-fonts.json) 配合 TrueType 与透明指南针测试包，覆盖世界文字、告示牌、see-through 字形、透明物品、第一人称特殊闪光及反胃覆盖；`options.txt` 中设 `screenEffectScale=0` 以选择原版反胃覆盖路径。
[vanilla-entity-variants.json](../../tools/validation/vanilla-entity-variants.json) 覆盖同队隐身实体的半透明显示、潜影贝深度偏移、画的正反面及移动实心/镂空方块，并分别选择普通透明和 OIT。
[vanilla-translucent-sorting.json](../../tools/validation/vanilla-translucent-sorting.json) 配合资源包生成器的 `--translucent-sorting-items`，通过两个重叠透明 quad 检查物品 atlas 和超尺寸物品的正交排序及全局 OIT 条件；沿用 gallery 的窗口与 GUI 缩放设置。
[vanilla-water-mask.json](../../tools/validation/vanilla-water-mask.json) 覆盖船内水体遮罩的普通透明/OIT 合成和 OIT 世界边界。
[vanilla-outlines.json](../../tools/validation/vanilla-outlines.json) 使用 `highContrastBlockOutline:true` 的 `options.txt`，覆盖实心/透明方块选中框及移动方块的发光轮廓，包含普通透明/OIT；相机对准可拾取的目标方块。
[vanilla-resource-animation.json](../../tools/validation/vanilla-resource-animation.json) 配合生成的模型/纹理测试包，固定两个动画关键帧及中间插值，连续重载两次，并为每个场景导出方块 atlas 的所有 mip。
执行 `.\gradlew.bat exportVanillaPipelines generateShaderPack` 后，`tools/validation/pipeline_coverage.py --minecraft-source <MC 客户端源码目录> --captures <visual-result.json...> --output <构建目录中的 JSON>` 使用导出的管线与后处理链，核对 v2 默认包和程序目录，按材质、LightMode、掩码及变体列出即时、实例化与驻留地形路径。可省略 `--captures` 生成静态清单。报告将采集到的管线选择和视觉审查状态分别保存。

[世界节点探针](../../tools/test_world_integration.py) 在真实 `LevelRenderer.render` 入口运行，默认使用 Release、D3D12 和 Vulkan，并开启驱动校验。探针检查冷启动的编译调用和 DXC 模块。经典透明队列依次接收刚体实例、即时回退、阴影实例和刚体实例。探针还检查船体水遮罩、三个云层 OIT 阶段、七个帧局部 OIT 目标、外部 Pass 的执行顺序与主目标替换和共享透射率，以及 `test_urp` 跳过 OIT 后的 `CUSTOM` 深度测试。它还热重载地形和 OIT 合成着色器并核对读回像素。传入专用测试存档与 `options.txt`。

```powershell
python tools/test_world_integration.py --world <测试存档目录> --options <options.txt>
```

## 显式准备依赖

Native 使用 Java 25、Python 3.10+、Git、CMake 3.25+ 和 Ninja。Python 的 `xxhash` 模块用于校验 v2 着色器字节码。Windows x64 使用 Visual Studio C++ x64 工具链，默认 clang-cl，Release 依赖配方使用 Visual Studio 2026 生成器。Linux x86-64 使用 GCC 或 Clang，并需要 pkg-config、Vulkan 开发文件及所启用的桌面协议开发包。GPU 验收还需要 Vulkan 驱动、校验层和桌面会话。

RadRay 与 SPIRV-Reflect 的版本由 `native/radray.lock.json` 和 `native/spirv-reflect.lock.json` 固定。两份源码位于 `external/`，构建与 IDE 同步均使用已恢复的本地输入。SPIRV-Reflect 随运行库和离线编译器静态链接。显式设置 `-DRAYNIUM_SPIRV_REFLECT_SOURCE=<path>` 可以使用本地源码覆盖。向原构建目录重新配置时传入 `-U RAYNIUM_SPIRV_REFLECT_SOURCE` 可恢复受管目录。

在 Raynium 根目录执行：

```powershell
python tools/fetch_radray.py restore
python tools/fetch_spirv_reflect.py restore
```

版本由 `native/radray.lock.json` 锁定，仓库为 `https://github.com/ksgfk/RadRay.git`，检出到忽略的 `external/RadRay/`。代理按 `--proxy` > `local.properties` 中的 `proxy` > 环境变量 `HTTPS_PROXY`/`HTTP_PROXY`/`ALL_PROXY`（含小写名称）解析。三处均为空时，Git 沿用自身的网络配置。脚本直接管理该检出目录，遇到工作树修改、错误 origin 或非受管目录会停止。已有正确提交时不联网。`python tools/fetch_radray.py status` 只读；更新锁后显式 restore，不执行强制 checkout/reset/clean。

恢复第三方源码和 SDK，再显式构建所需配置的依赖。脚本会为子进程取得 x64 MSVC 环境，普通 PowerShell 也可执行。下载需要代理时，先在当前终端设置代理环境变量。

```powershell
python external/RadRay/tools/fetch_third_party.py restore
python external/RadRay/tools/fetch_sdks.py restore --only radray_dxc --sdk-dir build/native-dependencies/windows-x86_64/SDKs
python tools/build_dependencies.py --config Release
python tools/build_dependencies.py --config Debug
```

Release 依赖用于分发和生成默认着色器包。首次使用 `runClientNative` 时，准备 Release 着色器工具依赖和 Debug 运行时依赖。脚本默认选择 Debug，并使用 8 个并行任务。可用 `--parallel` 调整并行度，使用本地 RadRay 源码覆盖时传入 `--radray-source`。构建本身离线，缺少源码时停止。
Debug 和 Release stage 均收录主库与锁定的 DXC 伴生库。离线工具和游戏内松散 HLSL 编译都使用该编译器。
两种配置按 [Raynium 依赖配置](../../native/dependencies.json) 选择运行时和测试所需的包，包的源码路径、前置依赖和默认选项来自锁定 RadRay 的 catalog。Windows Debug 使用 `/MTd`，SDK 位于 `build/native-dependencies/windows-x64-<clangcl|msvc>-mtd/`。Release 使用 `/MT`，SDK 沿用 RadRay 对应编译器的 `staticcrt` 三元组。两种配置的 mimalloc 行为见[构建身份与 payload](../architecture/interop.md#构建身份与-payload)。

使用 MSVC 时，依赖构建命令传入 `--toolchain msvc`，Gradle 传入 `-PrayniumNativeToolchain=msvc`。默认的 Debug 开发启动需要同一工具链的两套依赖：

```powershell
python tools/build_dependencies.py --config Release --toolchain msvc
python tools/build_dependencies.py --config Debug --toolchain msvc
.\gradlew.bat -PrayniumNativeToolchain=msvc runClientNative
```

也可以在 [本机配置](dev-environment.md#本机配置-localproperties) 中为 Gradle 持久选择工具链。直接调用 `tools/native.py`、`tools/shader_pack.py build` 或 `tools/update_shader_catalog.py` 时，使用对应的 `--toolchain` 参数。

依赖源码或配方升级后，加 `--clean` 清理并重建选定配置的依赖产物。stage 从第三方源码目录收集许可证，需保留源码。

游戏内的外部 GLSL 编译使用 Minecraft 随附的 LWJGL shaderc、SPIRV-Cross 和发行包内的 DXC。开发时运行 native stage 任务即可准备 DXC 载荷。[着色器输入与缓存](../architecture/shader-pack.md#原版-glsl-资源包着色器)

编译器升级后，清理对应工具链和配置的 `build/native/` CMake 输出及旧 stage，再用依赖脚本的 `--clean` 重编相应静态库。
删除前解析并核对目标在构建输出目录内；不删除源码、下载 SDK 或游戏数据。
启用 profiler 的配置按 [Tracy 与整段客户端采样](#tracy-与整段客户端采样) 准备 Tracy SDK。
CMake 子进程使用隐藏控制台，使本地化 MSVC `/showIncludes` 与 Ninja 的依赖扫描使用同一输出代码页。

### Linux 与 WSL2

在 Ubuntu x86-64 安装开发包，并配置 JDK 25。Minecraft 旁白可另外使用系统的 `libflite1`。使用 WSLg 时，从同一 Linux 会话执行 Gradle 和 GPU 测试。Linux 默认使用 GCC，指定 Clang 时同时向依赖脚本传入 `--toolchain clang`、向 Gradle 传入 `-PrayniumNativeToolchain=clang`。

```sh
sudo apt-get install build-essential clang cmake ninja-build git pkg-config libvulkan-dev vulkan-validationlayers mesa-vulkan-drivers libx11-xcb-dev libxcb1-dev libwayland-dev libxkbcommon-dev python3-xxhash
python3 tools/fetch_radray.py restore
python3 tools/fetch_spirv_reflect.py restore
python3 external/RadRay/tools/fetch_third_party.py restore
python3 external/RadRay/tools/fetch_sdks.py restore --only radray_dxc --sdk-dir build/native-dependencies/linux-x86_64/SDKs
python3 tools/build_dependencies.py --config Debug
python3 tools/build_dependencies.py --config Release
./gradlew test verifyShaderPack testShaderPackTools nativeStageDebug nativeStageRelease
```

CMake 可通过 `RADRAY_DXC_ROOT` 指定 SDK。默认先在 `build/native-dependencies/<platform>/SDKs/radray_dxc/extracted` 查找本平台的 DXC，再查找 RadRay 的 `SDKs/radray_dxc/extracted`。平台专用目录允许 Windows 与 WSL 共用同一工作树。Linux 的静态依赖位于 `build/native-dependencies/linux-x64-<gcc|clang>/<Config>/`。可用 `fetch_radray.py status` 和 `fetch_spirv_reflect.py status` 离线核对源码。

```sh
cmake -S native --preset linux-x64-debug -DRAYNIUM_BUILD_TESTS=ON
cmake --build build/native/linux-x64-gcc/Debug --target test_raynium_terrain
ctest --test-dir build/native/linux-x64-gcc/Debug --output-on-failure
SDL_VIDEO_DRIVER=x11 ./gradlew vulkanSurfaceTestDebug nativeTestDebug
SDL_VIDEO_DRIVER=wayland ./gradlew vulkanSurfaceTestDebug nativeTestDebug
python3 tools/test_mod_shader_compat.py
python3 tools/test_shader_origins.py
```

Linux 默认开启 `RAYNIUM_ENABLE_X11` 和 `RAYNIUM_ENABLE_WAYLAND`。需要单协议或无窗口构建时，向 CMake 传入对应的 `-D…=OFF`。使用 `-B <独立构建目录>` 可以同时保留多个配置。X11 运行时由 SDL 适配层按需打开 `libX11-xcb.so.1`。

## 生成默认着色器包

`generateShaderPack` 调用着色器包脚本的 `build` 子命令，使用 Release 依赖及锁定的 RadRay DXC 编译 `native/shaders/`，校验后发布到 `build/generated/shader-pack/` 下的客户端资源路径。首次使用或着色器、头文件、编译工具、SDK、目录等输入变化时生成。JAR、Raynium 开发客户端、使用默认包的测试和验证脚本共用该产物。IDE 同步、Java 编译、资源处理和原版参考客户端启动可单独执行，均无需着色器编译。`verifyShaderPack` 会准备默认包并通过 `verify` 子命令核对双目标接口、原版程序键与驻留地形阶段。发行 JAR 同时收录 `common/per_view.hlsli`、`common/rn_target.hlsli` 和锁定 RadRay 的完整 `shaderlib/`。[着色器包脚本](../../tools/shader_pack.py)

在仓库根运行 `python tools/shader_pack.py build` 可直接生成默认包，用 `python tools/shader_pack.py verify` 可校验已生成的默认包及目录。编译指定描述符时，在 `build` 后传入一个或多个 `--descriptor` 以及 `--output`，可用 `--shader-root` 指定源码和包含目录。

`srp-programs.json` 和 `vanilla-inputs.json` 由 Git 追踪。[目录更新脚本](../../tools/update_shader_catalog.py) 从指定的 Minecraft 管线导出和重新编译的默认包生成这两个文件。从仓库根运行以下命令。使用本地 RadRay 源码覆盖时，向 Python 命令传入同一 `--radray-source`。

```powershell
.\gradlew.bat exportVanillaPipelines
python tools/update_shader_catalog.py build/vanilla
.\gradlew.bat verifyShaderPack
```

在仓库根运行 `python tools/test_shader_origins.py`。脚本使用 Release 着色器工具和 RadRay DXC 生成两份有不同颜色标记的 v2 包，并在独立 Fabric 游戏目录启动 D3D12 与 Vulkan。它依次加载默认资源、两个同路径 ZIP 覆盖，再恢复默认资源。用例检查管线和五条后处理链的来源，执行实体阴影 `prepareFrame` 与三个 OIT 阶段，核对每阶段的绘制次数和即时或实例化路径，并读回必需管线、懒创建管线及按名上屏材质的离屏颜色。`--backends vulkan` 只运行一个后端，游戏日志位于 `build/verification/shader-origins-*/`。[启动脚本](../../tools/test_shader_origins.py)

## 开发启动与 IDEA

完成依赖准备后，在 Raynium 根目录执行：

```powershell
.\gradlew.bat runClientNative
.\gradlew.bat runClientNativeRelease
```

- Debug 任务链：`nativeConfigureDebug → nativeBuildDebug → nativeStageDebug → runClientNative`（`nativeConfigure` / `nativeBuild` / `nativeStage` 为指向 Debug 的轻量别名）。
- Release 任务链：`nativeConfigureRelease → nativeBuildRelease → nativeStageRelease → runClientNativeRelease`。

Windows 脚本沿用已有的 Visual Studio x64 开发环境，在普通终端或 IDEA 中通过 `vswhere` 找到 C++ 安装并读取 `VsDevCmd` 环境，只影响子进程。CMake/Ninja 负责 native 增量编译。

可在 IDEA 中建立调用 `:runClientNative` 的 Gradle 运行配置，或从 Gradle 面板运行同名任务。Loom 为 `client` 与 `clientNative` 声明了 IDE 运行配置。生成配置时执行 `ideaSyncTask`。直接启动 JVM 前，先执行 `generateShaderPack nativeStageDebug`，确保启动类路径包含 `build/generated/shader-pack/`。

后端首次加载时会创建缺失的 `<gameDir>/config/raynium.json`。Gradle 将 `raynium.` 前缀的 JVM 属性透传给游戏，配置的取值与最终读取位置见[编码与工程规范](conventions.md#配置属性与本机环境)。在 PowerShell 中用引号包住整个带点号的 Gradle 属性参数。游戏参数使用 `--args`。

```powershell
.\gradlew.bat runClientNative --args="--graphicsBackend RAYNIUM_VULKAN"
.\gradlew.bat runClientNative --args="--graphicsBackend RAYNIUM_VULKAN" '-Draynium.rhi.validation=true'
.\gradlew.bat runClientNative --args="--quickPlaySingleplayer acceptance"
.\gradlew.bat runClientNativeRelease '-Draynium.terrain.submission=indirect'
```

正式启动器可在视频设置的图形 API 按钮上选择后端，保存后重启客户端。首次安装保留 Minecraft 的图形偏好。启动时可用 `--graphicsBackend RAYNIUM_D3D12` 或 `--graphicsBackend RAYNIUM_VULKAN` 临时指定后端。
`terrainSubmission`（`-Draynium.terrain.submission=auto|direct|indirect`）在 renderer 创建时生效。
`renderPipeline` 选择 `raynium:vanilla`（默认）或 `raynium:test_urp`。可用 `-Draynium.render.pipeline=raynium:test_urp` 覆盖本次启动的选择。[管线注册与作用范围](../architecture/native-runtime.md#即时绘制与地形)
Raynium 后端通过游戏的 RenderPearl 入口创建窗口与设备；原版参考客户端沿用 Vulkan。[Minecraft 接入](../architecture/minecraft-integration.md)

Debug 默认启用 RadRay RHI 检查。`rhiValidation`（`-Draynium.rhi.validation=true`）显式启用 native 驱动诊断，默认 `false`；性能对比应记录配置且固定视点、RT 尺寸和场景。
图形后端加载时通过 `rn_init_env` 准备环境。D3D12 在此创建 factory，并在请求驱动诊断时启用调试层。也可通过 `.\gradlew.bat nativeTestDebug '-Draynium.rhi.validation=true'` 验证。
启动日志中的 `Raynium native loaded from` 报告来源和实际动态库路径，`Native ABI=` 开头的一行记录 ABI、build ID、RadRay 身份、dirty、配置、CRT 与工具链。
Windows 的 Debug CRT 为 MTd、Release 为 MT，Linux 使用 gnu；静态分配器随 bridge 加载与卸载。当前要求 ABI 33，导出清单见 `tools/native.py`。
`Raynium runtime created` 表示设备与队列完成。GUI 和世界的实际显示须通过窗口观察；F2 使用原版文件写入保存 native 主颜色目标，全景入口通过独立尺寸离屏帧输出，纹理导出使用按子资源请求读回。

## 自动跑图与性能采样

`tools/benchmark.py` 先准备每场独立的游戏目录、选项及会话配置，再单次调用 Gradle 执行 `harnessClasses` 和 `writeLaunchSpec`。Raynium 场次在准备时写入核心配置，构建时另执行 `classes`、`clientClasses` 和 `nativeStageRelease`，使用当前平台的 Release 快照。脚本随后直接启动游戏 JVM，通过 Windows 目录联接或 Linux 符号链接打开原存档，由 Minecraft 持有会话锁。游戏保存和场景命令会写回原存档，结束后脚本移除联接。`renderer=vanilla` 要求 `backend=vulkan`。各场均关闭驱动校验，Tracy 和 JFR 的脚本默认值均为关闭。游戏等待指定的 `playerMode`（默认 `spectator`）及实际帧后预热，再沿路线移动。

先按本机实际存档与选项文件调整示例配置。`benchmark.example.json` 显式开启了 JFR，下列主采样命令覆盖该设置。

```powershell
python tools/benchmark.py --config tools/benchmark.example.json --check
python tools/benchmark.py --config tools/benchmark.example.json --no-profiler --no-jfr
python tools/benchmark.py --config tools/benchmark.example.json --profiler --tracy-capture C:/tools/tracy-capture.exe --jfr
```

配置相对路径以配置文件目录为基准；`world` 指向含 `level.dat` 的源存档。`profilerEnabled` 或 `--profiler` 开启独立诊断运行（构建阶段传递 `-Praynium.build.profiler=true`），才要求匹配版本的 `tracyCapture` 并等待采集器连接。`jfrEnabled` 或 `--jfr` 开启 JVM profile JFR（由 Python 直接附加 `-XX:StartFlightRecording=...`）；任一诊断开关开启时 summary 标记为 diagnostic。`--no-profiler --no-jfr` 可覆盖配置中的诊断开关，适用于主采样。
默认视距 32、模拟距离 8、窗口 1280×720、预热 20 秒。脚本用场次配置覆盖 `optionsFile` 中的视距、模拟距离和窗口尺寸，并固定关闭垂直同步，将 `maxFps` 设为 260。`terrainSubmission` 默认 `auto`。`route` 包含秒数、位置和朝向；`commands`、`screen` 和 `oit` 描述测试场景。`playerMode` 默认为 `spectator`，也可选择 `creative` 或 `survival`；GUI 人物预览可使用 `survival`，避免旁观角色的隐藏模型语义。

`tools/validation/create_benchmark_scenes.py --world <存档> --options <选项文件> --output <构建目录>` 为实体密集、粒子与透明密集、GUI/画中画三个场景各生成原版 Vulkan、Raynium Vulkan、Raynium D3D12 三份配置，共九份。请使用测试专用存档，重复布景会清理平台上的方块以及已加载且带有 `raynium_bench` 标签的实体。正式输入使用 1920×1080、32 区块、60 秒预热和 240 秒路线。`--smoke` 将预热与路线缩短到 2/8 秒，仅用于检查驱动和场景，不能作为性能验收结果。

产物位于 `outputDir` 的独立时间目录，包含配置、构建/游戏日志、`client-result.json`、`summary.json`、`frames.csv` 与 `gpu.csv`；native 运行另保存 payload 清单，诊断按开关保存 `session.tracy`/`session.jfr`。脚本检查路线完成和资源关闭；诊断额外检查采集器退出和文件保存。
`frames.csv` 的 native 指标按本世界帧的实际批次汇总，包括上传字节、驻留几何记录与绘制、即时绘制和绑定数。即时绘制含 GUI 和后处理。原版缺少的 native 指标为 -1。`javaPrepareNs` 计量提交前封存瞬态内存的时间，`nativeCallNs` 计量 Java 进入命令带提交到该方法返回的时间。`nativeSyncWaitNs` 汇总同一测量帧内显式等待和轮询 `rn_wait_submit` 的墙钟时间，单位为纳秒。原版帧记为 -1。`renderWallNs` 涵盖整帧渲染。几何池容量和进程显存分别采样。
客户端按实际样本分配每列最多 4096 行的数组块，在路线配置的采样容量内记录测量区间，结束后写文件及计算最近秩 p50/p95/p99。`clientFrameInterval` 包括两次帧入口之间的客户端工作，`renderWall` 是 `renderFrame` 的 CPU 侧墙钟时间；它包含等待，不等于线程忙碌时间。Windows 线程 CPU 计数粒度较粗，只报告总量并保留原始列。native 另返回槽等待、资源准备、RDG RunFrame 和呈现时间；RDG RunFrame 包含建图、准备、录制及提交，不与参考 renderer 的不同职责阶段直接等同。
Raynium 的测量批次另写入 `frame-slot-memory.csv`，每行带 Java 帧号、提交序号和帧槽索引。`linearOverflowCallsPerBatch` 汇总线性溢出申请次数；可按 CSV 的帧号定位峰值。staging 与动态上传页的已用量含对齐填充，容量含槽内保留页。

Raynium 按提交序号将批次计时归入录制该批的 Java 帧，所有批次都返回有效计时后才记入该帧的 GPU 样本。原版参考使用 `TimerQuery` 的已完成结果，并保留实际样本数量。Windows 读取进程计数器，Linux 读取 /proc 中的进程内存，summary 保存各接口提供的进程内存指标；Windows 的 GPU Process Memory 计数器按客户端 PID 汇总适配器的专用、共享和提交量采样峰值，同时保存有效样本数；不可用时记录原因，不用零代替。它们是操作系统进程计数，与 native 几何池预留/已分配容量分别报告。Linux 从 `/proc/<pid>/fdinfo` 的 DRM 客户端记录读取驻留显存。无此接口时有效显存样本数为零。客户端保存区间分配量及 GC 次数/时间。普通游戏帧不开启这些测量。

### 真实跑图环境预设

每组对照必须通过目录联接依次使用同一份原存档。上场结束时的天气和世界时钟会随存档保留，每场都须在 `commands` 中显式指定天气和时刻、关闭自然天气和昼夜推进，再开始预热。新增路线、派生后端配置及重复采样均须保留同一组环境预设。专门测量雨天等场景时，各场统一使用该场景的目标天气。

三张主世界城市地图均固定晴天和 6000 tick（正午）。MC 26.3 使用 `gamerule advance_weather false` 和 `gamerule advance_time false`。重复设置相同规则值或相同绝对时刻会触发命令错误，配置先查询规则、按条件设置，并在主世界时钟偏离 6000 时执行 `time set 6000`。可直接沿用以下配置中的 `commands` 和航线。主采样显式传入 `--no-profiler --no-jfr`。[Metcalf](../../tools/benchmarks/metcalf-stress.json) · [Tideworn](../../tools/benchmarks/tideworn-stress.json) · [Newisle](../../tools/benchmarks/newisle-stress.json)

## Tracy 与整段客户端采样

通过 `--args="--tracy"` 传入原版 `--tracy`，启用 Java Tracy 及图像采集。`--tracyNoImages` 可关闭图像请求。`TracyFrameCapture` 将画面缩小到离屏纹理，用 `copyTextureToBuffer` 读回，复制完成后映射缓冲并向 Tracy 提交像素和帧延迟。参考后端和 Raynium 共用这段游戏代码，最多保留一个在途图像。`validate_visual.py --tracy-images` 可运行同一路径。该选项用于图像诊断，不用于关闭 profiler 的主性能采样。

`-Praynium.build.profiler=true` 是唯一保留的 Native 构建变体开关，启用 native Tracy 标记（默认 `false`）；对应 `tools/native.py configure --profiler` 和 CMake `RAYNIUM_ENABLE_PROFILER`。开关计入构建身份，清单记录 `profilerEnabled`，开启时 stage 包含 Tracy 许可证。
先用 `python external/RadRay/tools/fetch_third_party.py restore --only tracy` 准备源码。基础依赖已就绪时运行
`python tools/build_dependencies.py --config Release --profiler-only`（Debug 使用 `--config Debug`）。需要同时构建基础依赖和 Tracy 时，使用 `--profiler`。
脚本显式离线构建所选平台、工具链和配置的静态 Tracy SDK，位于 `build/native-dependencies/tracy/<platform>/<toolchain>/<配置>/sdk/`。
Tracy 源码或配方升级后，准备命令加 `--clean` 清理并重建所选配置的 build 与 SDK。
当前锁定依赖使用 Tracy 0.15.0，客户端为静态、on-demand、仅 localhost，关闭广播和 crash handler。
专用 SDK 开启 delayed init/manual lifetime：合法环境创建前启动，创建失败时清理，环境销毁后、FFM 卸载运行库前停止并回收线程。
`native/cmake/profiler-dependency/CMakeLists.txt` 显式向 Tracy client 及其导出 target 添加 `TRACY_DELAYED_INIT`；
不能仅传同名 CMake 变量，因为当前第三方 CMake 没有将它声明为编译选项。依赖脚本使用独立的 `build-manual-lifetime/` 构建目录。
它不使用上游默认 SDK 的静态析构退出方式，避免在 Windows loader lock 内等待 Tracy 工作线程。

手动诊断时先启动同版本 `tracy-capture`，再启动 Release + profiler 客户端（自动化整段采样可直接使用上节 `tools/benchmark.py --profiler --jfr`）：

```powershell
tracy-capture.exe -a 127.0.0.1 -o C:/captures/session.tracy
# 另一个终端：
.\gradlew.bat runClientNativeRelease '-Praynium.build.profiler=true' '-Draynium.rhi.validation=false'
```

所有 benchmark 客户端关闭 Java 断言（`-da`）和 LWJGL 的参数与函数指针检查。启动器在子进程环境中禁用 Vulkan 附加层，采样结束后核对客户端记录的 Java Tracy、JFR、LWJGL 和断言状态，以及日志中的实际后端。Raynium 须报告 RHI 和驱动校验均已关闭。
Release 默认关闭 RadRay RHI wrapper 检查；`rhiValidation=false` 关闭 native 驱动诊断。
ABI 参数检查及资源寿命保护始终执行。
该数值覆盖 native 命令的 timestamp 区间，在回收槽时发布，不是 MC 全帧 GPU 耗时，也不是发布时那一帧的即时耗时。

`Raynium.Frame.AcquireNext` 标出取得交换链图像的调用，`Raynium.Frame.Present` 覆盖提交呈现与结果检查。测量批次的统计工作记为 `Raynium.Benchmark.BatchMetrics`，可通过首末标记定位正式路线。
`Raynium.Frame.QueueSubmit` 覆盖队列提交。槽回收时由 `RadRay.RDG.GpuNanoseconds` 发布单批 GPU 时间。`Raynium.Frontend.Freeze` 包含主线程冻结输入与入队，其中 `Raynium.Frontend.QueueCapacity` 记录等待队列腾位的区间。
`Raynium.Terrain.Prepare` 覆盖驻留更新、可见解析及参数构建；`Raynium.Terrain.Sort`、`BuildArguments` 分别记录排序和参数构建，`Raynium.Terrain.Record` 记录几何 pass 的内联录制；没有逐 draw profiling scope。上传字节的复制与生成计入 `RadRay.RDG.FillUploads`。
每次执行 `Raynium packed terrain uploads` 时，`Raynium.Terrain.InstanceCopies.ResolveBuffers` 记录各目标缓冲的解析耗时，`Raynium.Terrain.InstanceCopies.RecordRanges` 记录各目标的 `CopyBufferToBuffer` 循环耗时。该 Pass 承载地形顶点、透明索引和实例更新的多区间拷贝。
同一父区间结束前，`Raynium.Terrain.InstanceCopies.RangeCount` 和 `Raynium.Terrain.InstanceCopies.Bytes` 各采样一次，分别给出合并后的拷贝段数和实际拷贝总字节数（含合并带入的间隙）。可按段数分组、对照字节数比较两端的录制耗时。采样单位是执行的多段拷贝 pass，走单段上传或跳过上传的帧没有该项样本。
锁定 RadRay 的 `CompiledRDG::Record` 按 Upload execution group 记录一个 `RDG UploadBatch` GPU 计时区，逐上传节点保留 CPU zone。D3D12 的光栅 GPU 区间覆盖整个原生 render pass，合并组使用首个 RDG 光栅 pass 名。该上传 GPU 区间包含组内拷贝和重叠写屏障，不包含组入口屏障；完整 native GPU 耗时仍读取上述帧外围 timestamp，不能用上传子区间之和替代。实现来源为 RadRay `modules/runtime/src/rdg.cpp`。
`Raynium.Visible.Solid/Cutout/Translucent` 记录各层输入项；`Raynium.Terrain.<层>.SelectedGroups/Records/Batches` 记录各层选中面组、参数记录及批次。
`Raynium.Terrain.BuiltRecords/BuiltBatches/ArgumentBytes` 统计本帧生效参数总量，`Raynium.Terrain.UploadedArgumentBytes` 仅统计本帧实际上传的间接参数字节（稳态缓存命中时为 0），`OitParameterBuilds` 在有 OIT 透明输入时为 1。
`Raynium.Resident.Meshes`、`Raynium.Uploads.Bytes` 与 `Raynium.Geometry.VertexPages/IndexPages` 记录驻留网格数、上传字节和池保留页数。启用 Tracy 时，定期发布 `Raynium.Geometry.Vertex/IndexReservedBytes`、`Vertex/IndexFreeBytes` 与 `Vertex/IndexAllocatedBytes`；Allocated 为保留容量减空闲量，包含等待退役的区间。这些稀疏样本不能把未发布帧当成零，也不表示最大连续空闲区间。runtime 另提供几何池、上传、槽回收、RDG 编译/屏障/录制区间。
父 CPU 区间包含子区间，不直接相加；GPU 时间线独立读取。
窗口帧数和帧间隔读取 `client-result.json` 与 `frames.csv`。当前提交路径没有逐窗口帧发送 Tracy frame mark；同一窗口帧可以包含多个 native 提交批次。
客户端是 on-demand，因此 native 库加载前、采集器连接前的工作不在 Tracy 中；它也不提供 Java 调用栈。

JFR 采样通过 `tools/benchmark.py --jfr` 或在游戏 JVM 启动时传 `-XX:StartFlightRecording=...` 启用（正常退出时保存，磁盘缓冲上限 1 GiB；超出上限会淘汰较早数据）。
JFR 包含 JVM 执行采样、GC 等事件；`dev.raynium.TerrainFrame` 按实际提交序号汇总批内各视图的采集、驻留准备及 `rn_submit_frame` 的 FFM 时长。该 FFM 区间包含冻结输入和队列回压，工作线程的 RDG 执行与 Present 在 Tracy 中单独计时。`dev.raynium.ClientFrame`（由核心 `MinecraftFrameMixin` 发射）记录每次正常返回的 `Minecraft.renderFrame` 耗时及是否加载世界。
未启用 JFR 事件时不创建逐帧 event。异常退出的未完成帧不会提交该 event；强制结束进程也不保证完成最终文件保存。
完整游戏的 Java 与 native 分析分别读取 JFR 和 Tracy，不能将采样次数直接当作精确函数耗时。

## 发布 mod JAR

准备 Release 静态 CRT 依赖后执行：

```powershell
.\gradlew.bat packageNativeMod
```

该任务依赖普通 Loom `jar`（只打包 `src/main` 与 `src/client`，不含 `src/harness`）与独立的 `nativeStageRelease` 链。MC 26.3 当前使用未混淆的 `net.fabricmc.fabric-loom`，其 Java 产物就是本工程 `jar`；没有调用不存在的 `remapJar`。分发产物为 `build/libs/raynium-<version>-<platform>.jar`，普通 Java JAR 保留。

打包时，`tools/native.py package` 要求 stage 清单中的 RadRay 版本匹配锁文件，拒绝输入 JAR 的签名、重复条目和预留的 native 路径。它先写临时 JAR，再运行与 `verify` 相同的成品校验，成功后才发布。成品校验检查模组 ID、着色器包、重复条目、清单中的干净 Release 和平台 CRT 和关闭 profiler 标志，以及所列动态库与许可证的长度和哈希。锁文件比对在打包阶段执行。
包内容、许可证位置和调试文件边界见[构建身份与 payload](../architecture/interop.md#构建身份与-payload)。

单独检查已经生成的包，不触发构建；与 `packageNativeMod` 联合执行时，校验排在打包之后：

```powershell
.\gradlew.bat verifyNativePackage
```

将对应平台的分发包或双平台合并包放入客户端 mods 目录，并给启动器的游戏 JVM 设置 `--enable-native-access=ALL-UNNAMED`。无开发目录参数时，loader 自动解包并加载内置运行库。Raynium 自身分发许可证仍未选择；当前收集的是 RadRay 与 native 依赖许可证。
Windows 主库使用静态 CRT 和 mimalloc。伴生 DXC 的动态 CRT 导入单独记录，系统与显卡驱动依赖由运行环境提供。

同时具备两个平台的 Release stage 时，可用同一个普通 Java JAR 组装合并包。将下列路径的 `<version>` 替换为工程版本。公共许可证按路径和内容去重，校验覆盖两份平台清单。

```sh
python3 tools/native.py package --input-jar build/libs/raynium-<version>.jar --output-jar build/libs/raynium-<version>-universal.jar --stage build/native/stage/windows-x86_64/clang-cl/Release --stage build/native/stage/linux-x86_64/gcc/Release
python3 tools/native.py verify --input-jar build/libs/raynium-<version>-universal.jar
```

## Java 与 RHI 测试

Java 测试位于 `src/test/java/`，通过 Gradle `Test` 任务使用 JUnit Jupiter 和 JUnit Platform launcher，版本由 `gradle.properties` 固定。测试类路径包含 `client` 与 `harness`。Python 工具测试位于 `tools/tests/`，由 `testShaderPackTools` 准备默认包后执行。已生成默认包时可直接运行 `python -m unittest discover -s tools/tests`。C++ 测试位于 `native/tests/`。

在 Raynium 根目录运行：

```powershell
.\gradlew.bat test
.\gradlew.bat nativeTestDebug
.\gradlew.bat nativeTestDebug '-Draynium.rhi.validation=true'
.\gradlew.bat nativeTestRelease
.\gradlew.bat nativeTestDebug --tests "*.NativeRuntimeTest"
```

`nativeTest` 与 `vulkanSurfaceTest` 作为默认关联 `Debug` 的生命周期别名保留。

| 测试入口 | 核对内容 |
| --- | --- |
| `test` | `RayniumConfig` 严格 JSON 解析与内存覆盖、管线身份、驻留预算/稠密槽位回收与采用、地形占位与捕获、刚体模型矩阵列直读法线基向量/池化分组合批与紧凑粒子堆外直写编码（`WorldFastTrackTest`）、路线、清单与着色器包。 |
| `NativeAbiTest`、`NativeRuntimeTest`、`NativeShaderPackTest` | ABI 拒绝路径、设备与线程所有权、双后端包和退出顺序。 |
| `NativeCommandTapeTest` | 离屏与上屏提交隔离、顺序复制、映射刷新、瞬态切片的缓存原子对齐、深度行距、时间戳、首次部分访问与保活。 |
| `NativeRenderPearlTest` | 从游戏前端编译管线并做离屏读回，验证线程交接、Push Constant 和上传缓冲寿命。GUI 用例卸载家族包后用已注册的纯色与采样变体绘制，逐像素核对颜色调制和透明片元丢弃。[测试源码](../../src/test/java/dev/raynium/bridge/NativeRenderPearlTest.java) |
| `NativeWorldFeaturesTest` | 在 D3D12 和 Vulkan 上检查用户网格注册、同页实例绘制与上传偏移。综合用例读回模型和粒子的颜色，并对普通实例化阴影覆盖的 4×4 区域逐像素检查混合后的 RGB。[测试源码](../../src/test/java/dev/raynium/bridge/NativeWorldFeaturesTest.java) |
| `NativeTerrainOverrideTest` | 在 D3D12 和 Vulkan 的 Direct、Indirect 提交下，用驻留地形覆盖将游戏时间、区块淡入和图集宽度编码到像素。[测试源码](../../src/test/java/dev/raynium/bridge/NativeTerrainOverrideTest.java) |
| `SpirvPipelineTransformerTest` | 无 GPU 的 GLSL 变换测试覆盖嵌套块、矩阵布局、动态索引、跨阶段裁剪、点入口与损坏指令。[测试源码](../../src/test/java/dev/raynium/client/renderpearl/SpirvPipelineTransformerTest.java) |
| `NativeModShaderCompatTest` | 在 D3D12 与 Vulkan 上逐像素核对线性和索引点精灵、双槽与多实例、离屏尺寸、动态骨骼数组，以及数组、整数和深度采样。[测试源码](../../src/test/java/dev/raynium/bridge/NativeModShaderCompatTest.java) |
| `NativeGeometryVariantsTest` | 在 D3D12 与 Vulkan 离屏将 27 组实体、12 组文字、8 组物品、6 组方块、21 组基础几何，8 组线与点、12 组地形，以及天空、世界边界、云和全景图的原版 GLSL 与内置 HLSL 逐像素对照。实体还比较 80 B 刚体实例，透射率阶段比较两张颜色附件，带深度附件的管线还比较深度读回。[测试源码](../../src/test/java/dev/raynium/bridge/NativeGeometryVariantsTest.java) |
| `NativeFullscreenVariantsTest` | 双后端比较深度拷贝、仅深度写入、零深度丢弃、OIT 范围裁切与合成的颜色和深度，并比较 16×16 光照图。[测试源码](../../src/test/java/dev/raynium/bridge/NativeFullscreenVariantsTest.java) |
| `NativeEntityShadowTest` | 两种后端各在同一附件的两侧绘制即时与实例化阴影，读回 RGBA8 普通混合颜色、RGBA32F 深度范围、两张 RGBA16F 透射率系数及 RGBA16F 累积颜色。测试使用已知的深度、吸收率与前景颜色逐通道核对。[测试源码](../../src/test/java/dev/raynium/bridge/NativeEntityShadowTest.java) |
| `NativeTextureTest`、`NativeCaptureTest`、`NativeSwapchainTest` | 子资源、捕获格式及缓冲容量、尺寸变更与窗口状态。 |
| `NativeWireframeTest` | direct/indirect 实际像素、面掩码、双槽退役及跨页几何。 |
| `NativeTerrainFadeTest` | 在 D3D12 和 Vulkan 上读回三层地形颜色及 OIT 各阶段附件，比较淡入中点、完成、关闭、近处豁免与时钟边界的像素。 |
| `vulkanSurfaceTestDebug` / `vulkanSurfaceTestRelease` | 真实 Vulkan 设备上的 WSI 恢复、设备丢失后的表面释放与交换链销毁、两批在途时的紧邻字节与查询槽发布。门控测试在 AcquireNext 暂停时核对冷资源创建、已提交批次的 Fence 等待及后续绘制的像素。 |

`test` 排除 `native` 标签，随标准 `check/build` 运行，使用生成的默认着色器包和 JVM native access。`nativeTestDebug` / `nativeTestRelease` 是标准 Gradle `Test` 任务，只包含 `native` 标签；它们复用 `testClasses`，分别依赖 `nativeStageDebug` + `vulkanSurfaceTestDebug` 与 `nativeStageRelease` + `vulkanSurfaceTestRelease`，在构建/stage 完成后启动测试 JVM。依赖仍须显式准备，Windows 运行 D3D12 与 Vulkan，Linux 运行 Vulkan。设备或运行库缺失会使相应测试失败。

`vulkanSurfaceTestDebug` / `vulkanSurfaceTestRelease` 使用 `buildVulkanSurfaceTestLayer` 构建的 Vulkan 测试层。独立 JVM 通过 `raynium.test.surface-layer` 加载测试层并注入故障。`buildQueueGateDebug` / `buildQueueGateRelease` 构建配套的队列门控库。Windows 使用共享 D3D12 Fence，Linux 在支持 OpaqueFd 的设备间导入时间线信号量。缺少 OpaqueFd 能力时仅跳过该外部句柄场景，层内时间线门控继续验证在途重载。

专用参数及帧上传/录制单元测试是可选 CMake 目标。CTest fixture 通过 Gradle 生成同一份默认包。`raynium_mod_shader_compat` 在真实设备运行 Mod 像素用例。仅执行 C++ 参数与录制用例时，向 CTest 传入 `-E raynium_mod_shader_compat`。已准备匹配 CRT 的 GTest 和默认包编译依赖后，在 x64 开发终端执行：

```powershell
cmake --preset win-x64-debug -S native -DRAYNIUM_BUILD_TESTS=ON
cmake --build build/native/windows-x64-clangcl-mtd/Debug --target test_raynium_terrain --parallel 8
ctest --test-dir build/native/windows-x64-clangcl-mtd/Debug --output-on-failure
```

该目标覆盖网格分组、预分析布局、显式面掩码、线框索引与跨面候选缓存，使用 CPU 设备替身检查内建网格、用户句柄复用、稳态缓冲晋升和 Direct/Indirect 对同一参数表的提交。缓冲池用例检查持久上传导入和映射刷新失败。`SurfaceSubmissionDeathTest` 检查健康设备的队列提交失败时会终止进程。

通用 runtime 测试位于 RadRay 的 `modules/runtime/tests/`，由 `test_radray_runtime` / GTest 注册，
直接链接 `RadRay::runtime`，不包含 MC bridge。在已准备依赖并完成 configure 的 RadRay checkout 执行：

```powershell
python tools/compile_test_shaders.py --build-dir build/windows-x64-msvc/Debug --config Debug
cmake --build --preset win-x64-debug --target test_radray_runtime --parallel 8
ctest --preset win-x64-debug -R 'FrameScheduler|GeometryBufferPool|GeometryUploadGpuTest|MappedBufferPools|RDG|Material' --output-on-failure
```

RadRay standalone 的测试依赖需在该 checkout 显式准备，包括 GTest；runtime 的 CPU 用例使用 fake，`GeometryUploadGpuTest` 需要显式准备 shader fixture 和双后端 GPU。
`nativeTestDebug` / `nativeTestRelease` 只运行 Raynium 的适配、上传与交换链呈现回归，不构建上游 GTest。

native 测试 JVM 使用 Java 25、`--enable-native-access=ALL-UNNAMED` 与指定配置的 stage 路径。仅一个 worker，禁用 JUnit 并行；每个 runtime 的创建和销毁在同一线程，错误线程用例从额外线程调用预期被拒绝的创建、渲染或关闭。GPU/驱动状态不属于普通 Gradle 输入，因此 `nativeTestDebug` / `nativeTestRelease` 每次显式执行，不使用 up-to-date 或构建缓存结果。

JUnit `@TempDir` 管理每个用例的动态库缓存目录。测试 fixture 和 try-with-resources 保证断言失败时也先释放 native runtime 和环境，再卸载运行库，最后清理临时目录。用例无顺序依赖，测试观测与句柄跟踪仅存在于测试源码，不加入生产对象。

`nativeTest*` 按宿主使用 D3D12 或 Vulkan 设备。开启驱动校验时还需要对应诊断组件或 Vulkan 校验层。
`NativeCaptureTest` 提供离屏像素读回断言；其余呈现及 validation 检查覆盖提交与资源合法性。视觉工具从独立原版配置生成相同输入的 PNG 对照，采集和差分保存在输出目录；提交通过不能替代逐项视觉审查。
原生诊断日志与 JUnit 结果一起检查；实际 MC 加载、渲染及生命周期单独运行。

各测试任务使用独立报告与结果目录，互不覆盖：

- `test`：`build/reports/tests/test/index.html`、`build/test-results/test/`
- `nativeTestDebug` / `vulkanSurfaceTestDebug`：`build/reports/tests/nativeTestDebug/index.html`、`build/reports/tests/vulkanSurfaceTestDebug/index.html` 及对应 `build/test-results/<任务名>/`
- `nativeTestRelease` / `vulkanSurfaceTestRelease`：`build/reports/tests/nativeTestRelease/index.html`、`build/reports/tests/vulkanSurfaceTestRelease/index.html` 及对应 `build/test-results/<任务名>/`

IDEA 导入 Gradle 后会识别标准测试源码；native 用例通过 Gradle 的 `nativeTestDebug` / `nativeTestRelease` 运行，以获得构建依赖和 JVM 参数。测试类与 `src/harness` 均不打入普通或 native mod JAR。JUnit 任务不启动游戏，不能替代真实 MC 生命周期或绘制验证。

## 直接使用 CMake

x64 开发终端中也可从 `native/` 执行：

```powershell
cmake --preset win-x64-debug
cmake --build --preset win-x64-debug --parallel 8
cmake --install ../build/native/windows-x64-clangcl-mtd/Debug --component runtime
```

Release 使用 `win-x64-release`。选择 MSVC 时使用 `win-x64-debug-msvc` 或 `win-x64-release-msvc`。

install 复制 bridge、伴生 DXC 和构建元数据。完成直接构建后，可在项目根运行 `python tools/native.py stage --config Debug`，MSVC 构建需追加 `--toolchain msvc`。使用本地源码覆盖时，configure 与 stage 传递相同的源码目录。`local.properties` 的 `radraySourceDir` 会向 Gradle 调度链统一传递该目录。

## 任务与产物边界

`gradle/native.gradle` 调度 `native{Configure,Build,Stage}{Debug,Release}` 和默认包生成。Native 编译的增量判断由 CMake/Ninja 负责。
Debug 的 CMake 目录为 `build/native/windows-x64-<clangcl|msvc>-mtd/Debug/`，Release 为 `build/native/windows-x64-<clangcl|msvc>-staticcrt/Release/`。
Linux 的目录为 `build/native/linux-x64-<gcc|clang>/<Config>/`。动态库与构建元数据在各自 `bin/`，RadRay 静态库位于该配置的 `radray/_build/<Config>/` 子目录。
不要同时向同一配置目录执行 configure/build/stage；构建完成后再执行测试，不并行运行构建与测试。
`nativeTestDebug` 与 `nativeTestRelease` 使用各自独立的报告和结果目录，支持连续验收而无须手工备份报告。
stage 内容布局、库依赖限制与加载缓存见[构建身份与 payload](../architecture/interop.md#构建身份与-payload)。
