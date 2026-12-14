<p align="center">
  <img src="src/main/resources/assets/luciora/icon.png" alt="Luciora 标志" width="160">
</p>

# Luciora

基于 Fabric 的 Minecraft 客户端模组，包含 Java 25 FFM/C ABI 桥接与使用 RadRay RHI 的 C++20 native 设备会话。

Windows x86-64 支持 D3D12 和 Vulkan，Linux x86-64 支持 Vulkan（X11 Xlib / Wayland）。

## 快速开始

```powershell
# 1. 准备 RadRay 与 native 依赖（Windows x64 默认 clang-cl）
python tools/fetch_radray.py restore
python external/RadRay/tools/fetch_third_party.py restore
python external/RadRay/tools/fetch_sdks.py restore --only radray_dxc --sdk-dir build/native-dependencies/windows-x86_64/SDKs
python tools/build_dependencies.py --config Release
python tools/build_dependencies.py --config Debug

# 2. 构建、测试与开发启动
.\gradlew.bat build
.\gradlew.bat nativeTestDebug
.\gradlew.bat runClientNative
```

普通 Java `build` 不触发 native 构建；发布单平台 mod JAR 运行 `.\gradlew.bat packageNativeMod`。本机代理、工具链与路径覆盖可复制 `local.properties.example` 为 `local.properties`。

合体包使用两端 `nativeStageRelease` 生成的快照。将 `build/libs/luciora-<版本>.jar` 和两个 stage 目录传给打包脚本，即可在输入 JAR 旁生成 `luciora-<版本>-universal.jar`。

```powershell
python tools/native.py package --input-jar "build/libs/luciora-<版本>.jar" `
    --stage build/native/stage/windows-x86_64/clang-cl/Release `
    --stage build/native/stage/linux-x86_64/gcc/Release
```

## 呈现设置

启用 Luciora 后，可以在 Minecraft 的视频设置中切换「呈现延迟」，更改在后续呈现时生效。垂直同步和帧率上限沿用 Minecraft 设置。游戏目录下的 `config/luciora.json` 支持以下字段。

| 字段 | 默认值 | 可选值与作用 |
| --- | --- | --- |
| `renderPipeline` | `"luciora:vanilla"` | 在视频设置的「渲染管线」中选择 Vanilla 或 URP。游戏显示资源重载进度，加载成功后立即切换。 |
| `worldRenderers` | `{}` | 按管线 ID 配置世界渲染。Vanilla 接受空对象，URP 的选项见下文。 |
| `presentationLatency` | `"auto"` | `"auto"` 随垂直同步开启主动等待，目标为两帧。`"low"` 在后端支持时于输入前等待，目标为一帧。`"off"` 关闭主动呈现等待。 |
| `backBufferCount` | `"auto"` | 默认向 RadRay 请求三张交换链图像，也可填写整数 `2` 或 `3`。驱动决定实际图像数。手动修改此项后重启游戏。 |
| `hdrMode` | `"auto"` | 可选 `"off"`、`"scrgb"`、`"hdr10"`。URP 在系统支持 HDR 时优先选 scRGB，指定 HDR10 时优先选 PQ。首选不可用时试另一种 HDR 格式，最后回退 SDR。Vanilla 始终以 8-bit SDR 呈现。 |
| `hdrPeakNits` | `"auto"` | 取显示器峰值，缺失时取 1000。手动范围 400–4000 nits，滑块步长 50。 |
| `hdrPaperWhiteNits` | `"auto"` | 取系统 SDR 白点，缺失时取 203，并限制在有效峰值内。手动范围 80–500 nits，滑块步长 10。 |
| `hdrUiNits` | `"auto"` | 跟随场景纸白，自动档最高 203 nits。手动范围 80–400 nits，滑块步长 10。 |

在视频设置的「HDR 设置…」中可以直接观察当前输出格式、系统白点和面板峰值。世界内打开该页会保留清晰的游戏背景。四项设置在后续呈现时生效，启动参数 `-Dluciora.presentation.<字段>=<值>` 可分别锁定对应控件。

### URP 画质与实时预览

URP 使用线性 Rec.709 渲染世界和第一人称手部。需要第三方模组自定义 GLSL 世界绘制时，请选择 Vanilla。URP 会跳过缺少对应原生材质 Pass 的绘制。

[URP 数据契约与验证方法](doc/urp.md) 介绍地形材质、光照、流体、运动矢量和时域资源的布局，以及如何在同一存档上复测画质与帧耗时。

在世界内打开视频设置中的 URP 选项，切换预设或拖动滑块即可预览。按住 **P** 临时隐藏面板，松开恢复。「完成」写入配置，「取消」还原打开面板时的参数。预设保留曝光、色调映射和光照强度。配置文件中的同名字段优先于预设，字段顺序不影响结果。

| `preset` | 世界渲染比例 | 每级日月阴影边长 | 局部光源阴影上限 | 彩色透射阴影 |
| --- | ---: | ---: | ---: | --- |
| `high` | 75% | 1024 | 1 | 关 |
| `ultra`（默认参数） | 100% | 1536 | 2 | 开 |
| `cinematic` | 100% | 2048 | 4 | 开 |

局部阴影数量限制的是立方体阴影图的分配。其余光源仍进入集群光照，近场遮挡还使用方块占据数据。日月阴影的四级半径分别为 18、44、96、192 格。主相机之外的区段在可见区段之后逐步准备，投影覆盖受客户端已加载区块和视距限制。

在 `config/luciora.json` 中可以按以下方式降低世界分辨率，同时保留界面原生分辨率。

```json
{
  "renderPipeline": "luciora:urp",
  "worldRenderers": {
    "luciora:urp": {
      "preset": "ultra",
      "renderScale": 0.67,
      "sharpness": 0.48,
      "translucencyMode": "auto",
      "tonemapOperator": "agx",
      "autoExposure": true,
      "exposureEv": 0
    }
  }
}
```

- `renderScale` 同时缩放世界颜色和深度缓冲的宽高。界面提供 50%、67%、75%、85%、100%，配置文件兼容 `0.25` 至 `1.0`。默认开启 `antiAliasing` 与 `temporalAntiAliasing`。缩放时通过 TAAU 重建原生分辨率，`sharpness` 控制重建后的锐化强度，范围 0–1。关闭时域抗锯齿可改用空间抗锯齿。
- `shadowResolution` 可取 `0`、`1024`、`1536`、`2048`。设为 0 会关闭阴影图。`localShadows` 可取 0–4。`coloredShadows`、`contactShadows` 和 `terrainOcclusion` 分别控制彩色透射、接触阴影和基于深度金字塔的地形遮挡剔除。
- `ambientOcclusion`、`indirectLight`、`lightShafts`、`bloom` 分别调整环境光遮蔽、间接光、体积雾和泛光，默认 1，范围 0–2。设为 0 可关闭相应效果。曝光补偿及同一资源布局下的非零强度调整保留时域历史。
- `surfaceReflections` 控制不透明表面的屏幕空间反射。`waterReflections` 控制水面场景反射，`waterRefraction` 独立控制水下景物折射，`waterInteractions` 控制运动引起的涟漪和尾迹。还可以分别开关 `softParticles`、`heatHaze`、`lensEffects`。这些开关默认开启。旧配置若只关闭了 `waterReflections`，升级后仍会折射。将这两项都设成 `false` 可同时关闭。
- `translucencyMode` 默认 `"auto"`，跟随游戏的透明度设置。`"tiled_oit"` 使用分块顺序无关透明，`"sorted_forward"` 使用排序前向透明。
- `tonemapOperator` 控制世界色调映射，默认 `"agx"`，也支持 `"aces"` 和 `"neutral"`。`autoExposure` 默认为 `true`，根据场景亮度直方图逐帧适应。`exposureEv` 默认 `0`，每增加 1 EV，世界亮度在映射前翻倍。AgX 和 ACES 在 HDR 下沿用 SDR 的中间调，并按峰值与纸白之比扩展高光。Neutral 保留线性中间调，按输出范围压缩高光。

资源包可以在方块图集里为同名基础贴图提供 [LabPBR 1.3](https://shaderlabs.org/wiki/LabPBR_Material_Standard) 的 `_n` 和 `_s` 伴随贴图。两者可以单独存在，尺寸分别记录。材质诊断页可以检查法线方向、粗糙度和 F0。没有伴随贴图的网格使用内禀材质路径，保留方块状态、顶点遮蔽、天空光和方块光。

`debugView` 默认 `"off"`。材质与几何视图有 `albedo`、`normal`、`roughnessF0`、`hiZ`、`waterMask`、`waterDepth`。光照视图有 `skyLight`、`blockLight`、`clusteredLights`、`shadows`、`gtao`、`bentNormal`、`ssgi`、`ssr`、`froxels`。时域视图有 `motionVectors`、`reactiveMask`。

### 显示与截图

HDR 输出保留 RGBA8 SDR 镜像，F2、全景图和 Tracy 都可读取。界面独立绘制并按界面亮度合成。打开暂停菜单时，先把 HUD 合入镜像供背景模糊读取，再绘制菜单。自定义 `luciora:output` 的 `OutputSizes` 以实际输出尺寸执行缩放，后续由内置呈现步骤处理显示编码。

设备诊断中的 `Presentation request` 显示 Luciora 请求的设置。支持呈现日志的 RadRay 会在交换链配置生效后输出 `SurfacePresenter: backend=` INFO 行。D3D12 记录同步间隔和撕裂标志，Vulkan 记录实际呈现模式。两者都记录等待机制、主动排队上限和实际图像数。`wait=unavailable` 表示本次请求的 Vulkan 呈现等待不可用，`queueLimit=0` 表示主动等待关闭或不可用。跑图结果 `summary.json` 的 `client.presentationApplied` 取路线开始时最近一次后端日志，有记录才写入。

### HDR 跑图实测（2026-12-10）

使用同一份 Newisle 1.3.1 存档原地测试，固定晴天、正午，视距 32 区块。Windows D3D12、RTX 4080、1920 × 1080、Release，关闭垂直同步与 profiler。每组预热 90 秒后跑同一条 60 秒路线，各采样一次。变更前基线为 Luciora `f06ca54` 与 RadRay `209f371`，基线同样应用了关闭 profiler 所需的地形计数器编译修正。

| 管线与呈现 | 帧间隔 P50 / P95（ms） | GPU 帧耗时 P50 / P95（ms） | 采样专用显存（MiB） |
| --- | ---: | ---: | ---: |
| 变更前 Vanilla SDR | 2.752 / 6.174 | 0.863 / 1.117 | 1595.8 |
| Vanilla SDR | 2.698 / 5.729 | 0.869 / 1.076 | 1595.8 |
| URP SDR | 2.753 / 5.852 | 0.891 / 1.105 | 1595.9 |
| URP scRGB | 2.737 / 5.977 | 0.936 / 1.146 | 1685.1 |

相对 URP SDR，scRGB 的 GPU 帧耗时 P50 增加 0.045 ms，采样专用显存增加 89.3 MiB。该次 scRGB 呈现的场景纸白为 280 nits，面板峰值为 408.76 nits，界面亮度为 203 nits。

同一 RTX 4080 上，固定暗角后的 10 个 Vanilla 场景在 D3D12 和 Vulkan 上共 20 张截图，逐像素复现了变更前 Luciora 的图像。与 Minecraft 原版 Vulkan 参考比较，20 张均通过 `tools/validate_visual.py --enforce-gate`，共有 51 个像素的通道值有差异。Vulkan 最大通道差为 1，D3D12 雨景边缘最大为 21（8-bit）。

Luciora 采用 MIT 许可证。
