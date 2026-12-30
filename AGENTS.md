# Luciora

基于 Fabric 的 Minecraft 26.4.1 客户端模组。Java 25 提取场景，可选 FFM 调用无图形依赖的 C++20 场景接收器与经 RenderPearl 接入 LuisaCompute 与 RadRay 的 D3D12 / Vulkan RHI 运行时（统一收归 `native/`）。C/C++ 格式化与静态检查分别以 `.clang-format`、`.clang-tidy` 为准；Java 静态检查以 `config/checkstyle/` 为准（`.clang-format` 禁用 Java 格式化）。

## 架构守则

- 纯原版独占接管：纯原版是唯一渲染路径，Luciora 对地形构网、区段可见性、几何与材质提取及世界帧管线拥有完整所有权与最大优化自由度；不维护第三方渲染器兼容层。
- 显式高层渲染阶段路由：在高层渲染阶段（世界地形、刚体实体、粒子、天空、半透明、方块破坏裂纹等）显式路由语义与数据流，下层渲染引擎只消费显式契约与结构化数据，不靠运行时启发式反推绘制意图。
- 零逐帧兼容降级：启动锁定的世界管线按确定性路径执行，禁止逐帧静默降级或回退到兼容路径；未满足的前置契约在启动或边界校验时显式失败并记录原因。

## 硬规则

- 场景 ABI v12 的资源 ID 在同一场景内单调分配，容量不可变。区段更新时校验范围，每帧复查存活。仅索引重排保留区段 ID，顶点释放才移除驻留层。查询必须即时反映累计校验错误。
- 平台差异集中在 C++ 的 `luciora/platform.h`、Java 的 `NativePlatform` 和 Python 的 `tools/host_platform.py`。
- Native 源码（`native/`）、工具、测试和 C ABI 头统一使用 `luciora/platform.h` 判断平台与编译器。公共头保持与系统 SDK 隔离。
- 物理源码集隔离生产与测试驱动：`src/main` + `src/client`（`luciora`）不包含 benchmark、视觉验证或原版管线目录导出代码；`src/harness`（`luciora-harness`）仅用于参考运行、自动化脚本与测试，不进入任何发布 JAR。
- Java 包单向分层：`dev.luciora.diagnostics` 零上层及 MC/RenderPearl 依赖；`dev.luciora.bridge` 不依赖 `dev.luciora.client`、`dev.luciora.harness`、`net.minecraft.*` 或 `com.mojang.renderpearl.*`。
- Java 禁止通配符导入，代码体内消除无歧义冗余全限定类名（仅同名冲突保留限定名）；核心 Mixin 分置 `dev.luciora.client.mixin.{backend,terrain,world}`（准入插件与契约位于 `dev.luciora.client.mixin`），Harness Mixin 新增成员使用 `lucioraHarness$` 前缀、Accessor 以 `*Accessor` 命名。
- Native C++ `.h` 与 `.cpp` 保持同名 1:1 配对（`platform.h` 为纯头）；头文件自包含，非模板/非 `constexpr`/非 `= default` 实现外提至 `.cpp`。
- Native C++ 禁止默认构造后再调 `Init` / `Initialize` 的二段式构造；可失败创建使用 `static Create(...)`，准备完全部资源后交付有效对象，失败由局部 RAII 清理。
- Native（含工具与测试）禁止 `using namespace`，直接使用标准库 `std::` 类型。仅 `luciora_shaders` 私有 Luisa DSL 着色器实现文件（`native/src/shader/*_shaders.cpp`、`native/src/shader/builtin_shader_common.{h,cpp}` 与 `native/tests/luisa_rhi.cpp`）允许局部 `using namespace luisa::compute;` 与 `<luisa/dsl/sugar.h>` 语法糖宏；纯编译器边界头 `native/src/compiler/{luisa_compiler,spirv_dxil_translator,spirv_reflection}.h`、着色器边界头 `native/src/shader/{builtin_output_shaders,builtin_terrain_shaders,titan_pipeline_shaders,titan_cull_shaders,titan_shadow_shaders,titan_atmosphere_shaders,titan_ao_shaders,titan_lighting_shaders,titan_post_shaders}.h` 及整个 `luciora_rhi` 目标保持零 `<luisa/...>` 依赖。
- `native/include/luciora/bridge.h` 与 `native/include/luciora/gpu.h` 保持 C 兼容及 `luciora_*` / `LUCIORA_*` 命名；不透明句柄实现保持纯数据薄 `struct`；C ABI 状态码只用 `LUCIORA_STATUS_OK` / `LUCIORA_STATUS_FAILED`，错误详情在 native 发现处记录而不跨层传错误字符串，不可恢复错误记录后 abort。
- 本机配置存放在 Git 忽略的 `local.properties`（模板 `local.properties.example`）；依赖恢复、构建与主工程分离；Native 构建变体只保留 `-Pluciora.build.profiler=true`，发布包禁止开启 profiler。
- 真实 Minecraft 跑图 benchmark 必须原地使用同一存档，禁止复制地图；每场预热前通过配置的 `commands` 固定天气与昼夜，跨后端、跨版本与重复采样沿用同一预设。
- 注释写 API 契约与局部不变量；实现事实以源码、配置和锁文件为准，不把未执行的检查写成通过。
