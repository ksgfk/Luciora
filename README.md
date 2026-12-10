<p align="center">
  <img src="src/main/resources/assets/luciora/icon.png" alt="Luciora 标志" width="160">
</p>

# Luciora

基于 Fabric 的 Minecraft 26.3 客户端模组，包含 Java 25 FFM/C ABI 桥接与使用 RadRay RHI 的 C++20 native 设备会话。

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
| `renderPipeline` | `"luciora:vanilla"` | 在视频设置的「渲染管线」中选择 Vanilla 或 URP，重启游戏生效。 |
| `presentationLatency` | `"auto"` | `"auto"` 随垂直同步开启主动等待，目标为两帧。`"low"` 在后端支持时于输入前等待，目标为一帧。`"off"` 关闭主动呈现等待。 |
| `backBufferCount` | `"auto"` | 默认向 RadRay 请求三张交换链图像，也可填写整数 `2` 或 `3`。驱动决定实际图像数。手动修改此项后重启游戏。 |

设备诊断中的 `Presentation request` 显示 Luciora 请求的设置。支持呈现日志的 RadRay 会在交换链配置生效后输出 `SurfacePresenter: backend=` INFO 行。D3D12 记录同步间隔和撕裂标志，Vulkan 记录实际呈现模式。两者都记录等待机制、主动排队上限和实际图像数。`wait=unavailable` 表示本次请求的 Vulkan 呈现等待不可用，`queueLimit=0` 表示主动等待关闭或不可用。跑图结果 `summary.json` 的 `client.presentationApplied` 取路线开始时最近一次后端日志，有记录才写入。

Luciora 采用 MIT 许可证。
