> - 适用: 查阅与复盘 Luciora 承接上游 RadRay 职责边界清理后，在 `luciora_world` 自主封装专用几何驻留池、切换至轻量 `TerrainDrawBatch` 直接录制与精确 RDG 读取声明的重构计划
> - 权威: 2026-12-08 基于 `9724922` 与上游 RadRay 新基线 `a56fd023` 经 `/grill-me` 边界对齐定稿的实施计划与落地记录；当前实现事实以源码与 `native/radray.lock.json` 为准
> - 锚点: `native/radray.lock.json`, `native/CMakeLists.txt`, `native/include/luciora/scene/geometry_pool.h`, `native/src/scene/geometry_pool.cpp`, `native/include/luciora/scene/terrain_residency.h`, `native/src/scene/terrain_residency.cpp`, `native/include/luciora/scene/terrain_feature.h`, `native/src/scene/terrain_feature.cpp`, `native/include/luciora/scene/static_geometry_registry.h`, `native/src/scene/static_geometry_registry.cpp`, `native/include/luciora/scene/world_features.h`, `native/src/scene/world_features.cpp`, `native/include/luciora/pipeline/immediate_pass.h`, `native/src/pipeline/immediate_pass.cpp`, `native/src/tape/command_tape.cpp`, `native/include/luciora/session/renderer.h`, `native/src/session/renderer.cpp`

# 领域专用几何池封装、轻量 `TerrainDrawBatch` 与精确 RDG 读声明重构计划

## 状态、范围与背景

- 记录日期：`2026-12-08`
- 基线提交：Luciora `9724922`，同步锁定上游 RadRay `develop` 新提交 `a56fd023`（`a56fd023b11d2b8fe7779fb4dbbcf2903088482a`）
- 状态：已完成源码落地、Native 单元测试与双后端 GPU 集成验证；`native/radray.lock.json` 已更新指向 `a56fd023`。
- 背景与上游协同：
  - 首个 Release 发布后，梳理 `RadRay`（通用渲染基础设施）与 `Luciora`（Minecraft 客户端领域运行时）职责边界：上游彻底移除特化的 `geometry_buffer_pool`、7 面多元素 `MeshDrawCommand` 及 CPU Indirect 提交辅助，同时在 `RDGBuilder` 补齐一等 `CopyBuffer` 与基于 `StagingBufferPool` 的多目标区间打包上传 `UploadBuffers`。
  - 下游 `Luciora` 基于 `RadRay::core::BestFitAllocator`、`RadRay::runtime::GpuBuffer` 与新 RDG 传输原语，在 `luciora_world` 内自主封装贴合地形/刚体网格驻留策略的专用几何池与极简批次录制器，消除历史遗留的假 `MeshDrawCommand` 包装与跨层 7 个几何池指针透传。

---

## 一、已确认的架构决策与取舍

| 编号 | 主题 | 已确认结论与理由 |
| --- | --- | --- |
| **L1** | **在 `luciora_world` 封装无 `VertexInput` 耦合的专用几何池** | 新增 1:1 配对的 `geometry_pool.h` / `geometry_pool.cpp`，提供共享 RAII 句柄 `GeometryAllocation` 与两类正交池：`PagedGeometryPool`（稀疏多页槽位倍增、内建 `AllocateMostFilled` / `FindMostFilledPage` 与空页回收，承载不透明/镂空 28B/24B 地形顶点与 24B 静态模型顶点）和 `ElasticGeometryPool`（单页 2x 原地扩容、1/4 高水位缩容、同帧链式 `GeometryRelocation` 合并与超上限溢出，承载半透明顶点、32/16-bit 排序索引与 16-bit 共享 Quad + 镂空过滤索引）；彻底移除池内 `VertexInput` 绑定与顶点/索引池代码重复。 |
| **L2** | **32-bit 共享 Quad 索引退化为单缓冲，池所有权完全内聚** | 32-bit 共享 Quad 索引无任何子分配需求，直接在 `TerrainResidency` 中退化为单个 `IntrusivePtr<GpuBuffer>` + 容量计数，统一通过 `QuadIndexBinding` 向外暴露（16-bit 仍驻留 `_compactQuadPool` 页 0 以便与过滤镂空索引共享绑定）。`TerrainResidency` 改为 `static Create(device, out, config)` 内部创建并持有全部池（生产容量与原 `Renderer::Create` 一致，单测通过 `TerrainPoolConfig` 覆盖），删除 `Renderer` 构造注入的 4 个外部池参数及 `TerrainResidency` / `StaticGeometryRegistry` 对外暴露池引用的 Getter。 |
| **L3** | **几何上传与重定位直连 RDG 一等传输原语** | `ImportGeometryUpload` 将扩容/稀疏页撤离搬移改用 `graph.CopyBuffer(...)`，多目标区间打包上传改用 `graph.UploadBuffers(...)`（走 `StagingBufferPool`），彻底删除临时 `CreateDynamicBuffer(HostOnly)` 与手写分发 `AddCopyPass`。 |
| **L4** | **以轻量 `TerrainDrawBatch` 替换假 `MeshDrawCommand` 与 CPU Indirect 封装** | 在 `TerrainLayerDrawData` 直接维护 `vector<TerrainDrawBatch>`（持有页级 `VertexBuffer` / `IndexBuffer` 强引用、`VertexStride` / `IndexStride`、参数切片与 `HasNonZeroFirstInstance`）及 `vector<DrawIndexedIndirectArguments>`；删除 `PreparedMeshPassIndirectDraws`、`IndirectReps`、`OitIndirectReps`、`FastCommands`、`FastBindings` 与 `BuildFastTerrainCommand`。OIT 三阶段直接共享 `Layers[Translucent]`，`TerrainFeature::Prepare` 按阶段与 stride（28B/24B，含 Vanilla/Wireframe/Compat）直接解析 PSO，`SubmitTerrainDrawBatches` 以紧凑循环直接录制分块 `DrawIndexedIndirect` 或回退 `DrawIndexed`。 |
| **L5** | **按实际绘制批次精确声明 RDG 读取，消除 7 个池指针跨层透传** | `TerrainFeature::Import/Declare` 对本层 `Batches` 实际引用的 `VertexBuffer` / `IndexBuffer` 去重调用 `ImportPersistentOwned` 与 `ReadBuffer`；`InstancedGeometryFeature::Import/Declare` 精确导入并声明实际引用的静态顶点页与共享 Quad 索引缓冲（两类特征均通过 `FrameArray` 保持 `std::is_trivially_destructible_v`）。删除 `TerrainView`、`InstancedGeometryFeature`、`RasterPassPlan` 及 `TapeCompiler::PrepareViews` 中跨层透传的全部 7 个几何池指针与整池 `AddPassReadAccess`。 |

---

## 二、分模块改动清单

1. **几何池与注册表（`luciora_world`）**
   - 新增 `native/include/luciora/scene/geometry_pool.h` 与 `native/src/scene/geometry_pool.cpp` 并加入 `native/CMakeLists.txt` 的 `luciora_world` 静态库。
   - 更新 `static_geometry_registry.h/.cpp` 切换至 `PagedGeometryPool` / `GeometryAllocation`，移除 `VertexPool()` Getter。
2. **地形驻留、上传与绘制提交（`luciora_world`）**
   - 更新 `terrain_residency.h/.cpp`：引入 `TerrainPoolConfig`、`QuadIndexBinding`、`TerrainDrawBatch` 与 `TerrainResidency::Create`；移除 6 个池指针 Getter 与 `MeshDrawCommand` 依赖；迁移 `ImportGeometryUpload` 至 `CopyBuffer` / `UploadBuffers`。
   - 更新 `terrain_feature.h/.cpp`：移除 `TerrainView` 6 个池指针与 `TerrainFeature::Reps`；新增 `SubmitTerrainDrawBatches` 与按批次精确 RDG 导入/声明。
   - 更新 `world_features.h/.cpp`：`InstancedGeometryFeature` 改用 `QuadIndexBinding` 与精确 RDG 导入/声明，移除 `StaticVertexPool()` / `IndexPool()`。
3. **管线与会话层收口（`luciora_world` / `luciora_tape` / `luciora_session`）**
   - 清理 `immediate_pass.h/.cpp` 与 `command_tape.cpp` 中 7 个池指针成员与整池 `AddPassReadAccess`，`RasterPassPlan::Measure` 改读 `layer.Batches`。
   - 精简 `renderer.h/.cpp`，由 `TerrainResidency::Create` 统一构造地形驻留子系统。
4. **锁文件与测试**
   - 更新 `native/radray.lock.json` 指向 RadRay `a56fd023b11d2b8fe7779fb4dbbcf2903088482a`。
   - 更新 `native/tests/test_terrain_draw.cpp` 适配新接口并新增 `GeometryPools` 单元测试（覆盖 `PagedGeometryPool` Most-Filled/空页回收与 `ElasticGeometryPool` 同帧链式扩容/超上限溢出）。

---

## 三、验证记录

- **构建与产物校验（Windows x64 MSVC Debug，`-DRADRAY_SOURCE_DIR=c:/Users/xiaoxs/Desktop/RadRay`）**：
  - `lucioraruntime.dll`、`luciora_queue_gate.dll`、`test_luciora_terrain.exe` 全部编过；`tools/native.py stage` ABI 导出与 DLL 依赖校验通过；`default.lcsp` 着色器包生成与 `tools/shader_pack.py verify` 通过。
- **Native 单元测试（`test_luciora_terrain.exe`）**：**52 / 52 全部通过**（含 `GeometryPools`、D3D12/Vulkan 双后端 `GeometryRelocationGpuTest` 与 `OutputPassTest`、`TerrainResidency`、`TerrainResidencyCache`、`TerrainSubmission`、`InstancedGeometry`、`StaticGeometryRegistry`）。
- **Java/FFM 端到端 GPU 集成测试（`gradlew nativeTestDebug -Dluciora.rhi.validation=true`）**：
  - **172 / 180 通过，1 跳过，8 失败**：全部地形、OIT、实例化几何、Mod 着色器兼容、线框、离屏 RDG 测试（D3D12 + Vulkan）及全部 Vulkan 窗口表面测试均 100% 通过且零 RHI/驱动校验报错；8 项失败均为 D3D12 DXGI 后台会话窗口呈现测试（待前台桌面环境复测）。
