# Luciora

Luciora 是 Minecraft Fabric 客户端模组，目的是高性能渲染实验室

## 入口

- **Java 25**：客户端代码在 `src/client`，模组资源在 `src/main/resources`。构建与检查由 `build.gradle` 和 `config/checkstyle/` 管理。
- **C++20**：根 `CMakeLists.txt` 统一管理工程选项、依赖查找和子目录。各模块在 `native/<模块名>/CMakeLists.txt` 声明自己的目标、源文件和链接关系。格式与静态检查使用 `.clang-format`、`.clang-tidy`。
- **SDK**：`dependencies.lock.json` 固定 LuisaCompute 和 RadRay 版本。`tools/dependencies.py` 负责恢复源码和离线安装，`tools/host_platform.py` 负责宿主与工具链。本机路径和并行度写入 `local.properties`。

## 编码建议

- **C++ 文件组织**：同一模块内，`.h` 与 `.cpp` 尽量同名、一一对应。类的非内联成员函数优先集中在同一个 `.cpp` 中实现。例如，`ShaderAbiBinder` 在 `shader_binder.h` 中声明，`CompileFullscreen` 等方法在 `shader_binder.cpp` 中实现。纯头文件和独立测试入口可按需例外。

## 硬规则

- git用中文提交
