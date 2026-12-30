# Luciora

Luciora 是基于 Fabric 的 Minecraft 客户端模组工程骨架（重写起点），保留了 [dependencies.lock.json](dependencies.lock.json) 及其依赖拉取与离线 SDK 安装脚本。

## 构建与启动

需要 JDK 25 和 Gradle/Loom 本地缓存；运行依赖脚本另需 Python 3 与 Git（离线构建 SDK 另需 CMake 3.26+、Ninja 和 C/C++ 工具链）。

按需复制 [local.properties.example](local.properties.example) 到 Git 忽略的 `local.properties`，可配置 `proxy`、`gameRunDir`、`luisaSourceDir`、`radraySourceDir`、`lucioraNativeToolchain` 与 `parallel`。

```powershell
.\gradlew.bat --offline check
.\gradlew.bat --offline build
.\gradlew.bat --offline runClient
```

Linux 使用 `./gradlew`。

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
