# Luciora

基于 Fabric 的 Minecraft 26.4 客户端模组（Java 25 FFM + C++20 Native，RadRay RHI：Windows D3D12/Vulkan，Linux Vulkan）。格式化、C++ 静态检查与 Java 静态检查分别以 `.clang-format`、`.clang-tidy`、`config/checkstyle/` 为准。

## 硬规则

- 平台差异集中在 C++ 的 `luciora::platform`、Java 的 `NativePlatform` 与 `SdlNativeSurface`，以及 Python 的 `tools/host_platform.py`。SDL 的 X11 路径直接借用 Xlib 表面。通用线程命名、UTF-8 路径与围栏信号使用 RadRay 接口。
- Native 源码、工具、测试和 C ABI 头统一使用 `radray/platform.h` 判断平台与编译器。`<windows.h>` 只通过 `radray/win32_headers.h` 引入，该包装头须排在 Windows/DirectX SDK 头之前。Win32 字符串和窗口 API 显式调用 `*W` 版本。公共头保持与 Windows SDK 隔离。
- 物理源码集隔离生产与测试驱动：`src/main` + `src/client`（`luciora`）不包含 benchmark、视觉验证或原版管线目录导出代码；`src/harness`（`luciora-harness`）仅用于参考运行、自动化脚本与测试，不进入任何发布 JAR。
- Java 包单向分层：`dev.luciora.diagnostics` 零上层及 MC/RenderPearl 依赖；`dev.luciora.bridge` 不依赖 `dev.luciora.client`、`dev.luciora.harness` 或 `net.minecraft.*`。
- Java 禁止通配符导入，代码体内消除无歧义冗余全限定类名（仅同名冲突保留限定名）；核心 Mixin 分置 `dev.luciora.client.mixin.{option,backend,terrain,world}`，Harness Mixin 新增成员使用 `lucioraHarness$` 前缀、Accessor 以 `*Accessor` 命名。
- Native C++ `.h` 与 `.cpp` 保持同名 1:1 配对（`bridge.h`、`runtime_handle.h`、`frame_plan.h`、`raster_records.h` 为纯头）；头文件自包含，非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`。
- Native C++ 禁止默认构造后再调 `Init` / `Initialize` 的二段式构造；可失败创建使用 `static Create(...)`，准备完全部资源后交付有效对象，失败由局部 RAII 清理。
- Native（含工具与测试）禁止 `using namespace`，优先直接使用 `radray/types.h` 导出容器、字符串、数组与智能指针（显式写 `radray::`），不为导出类型新增本地别名；没有对应导出的类型使用 `std::`。
- `native/include/luciora/bridge.h` 保持 C 兼容与 `lc_*` / `LC_*` 命名；不透明句柄实现保持纯数据薄 `struct`；C ABI 状态码只用 `LC_STATUS_OK` / `LC_STATUS_FAILED`，错误详情在 native 发现处记录而不跨层传错误字符串，不可恢复错误记录后 abort。
- `.lcsp` 是生成产物，Git 只追踪着色器源码、描述符、目录和工具；按需生成到 `build/`，测试夹具使用构建目录或临时目录。
- 本机配置存放在 Git 忽略的 `local.properties`（模板 `local.properties.example`）；依赖恢复、构建与主工程分离，不自动联网下载；Native 构建变体只保留 `-Pluciora.build.profiler=true`，发布包禁止开启 profiler。
- 真实 Minecraft 跑图 benchmark 必须原地使用同一存档，禁止复制地图；每场预热前通过配置的 `commands` 固定天气与昼夜，跨后端、跨版本与重复采样沿用同一预设。
- 注释写 API 契约与局部不变量；实现事实以源码、配置和锁文件为准，不把未执行的检查写成通过。
