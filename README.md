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

## 外部依赖拉取与离线安装

根目录的 [dependencies.lock.json](dependencies.lock.json) 固定 `RadRay` 与 `LuisaCompute` 的仓库和提交；若在 `local.properties` 中配置了 `radraySourceDir` / `luisaSourceDir`，脚本会直接原地校验本地干净检出，否则回退至 `external/RadRay` 和 `external/LuisaCompute`。

```powershell
python -B -m unittest discover -s tools/tests -v
python -B tools/dependencies.py restore
python -B tools/dependencies.py install --config Release
```

`restore` 校验或拉取锁定源码、递归子模块与 RadRay 第三方源码；`install` 离线构建并安装 RadRay 与 LuisaCompiler SDK 到 `build/rhi/<triplet>/<variant>/`（LuisaCompiler 的 CMake 构建入口保留在 `native/cmake/luisa/` 与 `native/cmake/lto.cmake`）。

历史设计记录与归档见 `doc/history/` 及分支 `archive/titan-tier2-vanilla-pre-rewrite-215eb6d`。
