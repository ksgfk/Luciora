# Raynium

基于 Fabric 的 Minecraft 客户端模组，包含 Java FFM/C ABI 桥接与使用 RadRay RHI 的 native 设备会话。

Raynium 将 RenderPearl 命令按批录制，通过 FFM 交给 RadRay 执行。Windows x86-64 支持 D3D12 和 Vulkan，Linux x86-64 支持 Vulkan，可通过 X11（SDL Xlib）或 Wayland 呈现。区块地形在原版光栅 Pass 内按页直接或间接绘制。默认包为主世界刚体模型、四边形粒子及实体圆形阴影提供实例化变体。GUI、光照和后处理继续使用游戏的管线与附件。
已实现的适配、资源包支持、截图与生命周期边界见[架构地图](doc/architecture/overview.md)和[Minecraft 接入](doc/architecture/minecraft-integration.md)。

## 开发入口

| 任务 | 文档 |
| --- | --- |
| 工具链、IDEA、阅读 Minecraft 源码 | [开发环境](doc/guide/dev-environment.md) |
| 依赖、构建、全部测试、开发启动与打包 | [构建与测试](doc/guide/build-test.md) |
| 模块分层、配置命名、编码与格式化规范 | [编码与工程规范](doc/guide/conventions.md) |
| 架构、当前进度与完整文档索引 | [架构地图](doc/architecture/overview.md) |
| 历史计划、开发验证与采样记录 | [历史索引](doc/history/README.md) |
| 仓库约束与文档工作流程 | [AGENTS](AGENTS.md)、[文档维护](doc/guide/documentation.md) |

使用仓库 Gradle Wrapper；native 依赖需要显式准备，普通 Java build 不触发 native 构建。
分发包包含对应平台的 Release 运行库、DXC、上游许可证及离线生成的内置 shader pack。单平台包和合并包的构建命令见[构建与测试](doc/guide/build-test.md#发布-mod-jar)。

Raynium 自身尚未选择分发许可证；收集的上游许可证不替代项目自身授权。
