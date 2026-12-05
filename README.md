# Raynium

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

Raynium 自身尚未选择分发许可证；收集的上游许可证不替代项目自身授权。
