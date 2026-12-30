# `luciora:titan` · Tier 2 实施记录与 `CP-7` 跨会话续接交接单（至 `19d00e3`）

本文承接 [`luciora:titan` 纯桌面级重装光栅与通用计算渲染管线总蓝图](2026-12-27-titan-desktop-pipeline-blueprint.md) 与 [Tier 1 实施计划](2026-12-27-titan-tier1-surface-atmosphere-color-plan.md)，归档 **Tier 2（GPU 驱动遮挡剔除、多尺度阴影、共享 2D 顶视地形高度场与 CORTAO 2D 半球追迹遮蔽）** 的完整技术选型、已完成并合入 `develop` 分支的前七个检查点（`CP-0`～`CP-6`，提交范围 `a382840`～`19d00e3`），以及尚未启动的最后一个检查点 **`CP-7`（热重载配置收口、5 项新增诊断视图与实机全矩阵终验）** 的文件级续接规范。

> **状态声明**：截至归档提交 `19d00e3`，`CP-0`～`CP-6` 已全部通过 Release CMake 5/5 `CTest`（D3D12 + Vulkan 双后端 `validation = true` 离屏 GPU 断言 `Suite 4`～`Suite 10` 零验证层错误/警告）、Gradle `nativeTestDebug nativeTestRelease check`（含 37 项 Python 工具单测与 Checkstyle）及独立子代理逐行对抗性审查；**`CP-7` 尚未开始执行，所有 `CP-7` 实机 `scene_gate.py`、发布包校验与 Tideworn 原地基准跑图均为待执行验收项。**

---

## 1. Tier 2 核心技术选型与已验证的 RHI 契约不变量

### 1.1 算法选型定案（CORTAO + Jimenez 多跳反照率 AO + GTSO）
1. **以 MIT 协议 `CORTAO` 替代蓝图 `4.1` 1D 切片 Visibility Bitmask GTAO/SSIL**：
   - 基于 Daniel Isheden 开源的 [theagentd/CORTAO](https://github.com/theagentd/CORTAO)（v1.0.3，MIT License），将屏幕空间螺旋采样的邻域纹素建模为带视角斜率补偿与正背面自适应法线内推的 **3D 圆形遮挡面元（Circular Surflets）**，在切线半球内通过预计算 `24 × 24 × 16` `R32_UINT`（`36 KiB`）3D 查找表一次性对 **32 条黄金角 Fibonacci 余弦分布射线**做精确球冠求交（`rayBits |= occluderRayBits`），由 `popcount` 与未遮挡射线矢量和直接得出无偏余弦 `AO` 与世界空间真 3D **`BentNormal`**。
   - 彻底消除传统 1D 切片 GTAO 在 Minecraft 草丛、栅栏、树叶等 1 像素高频镂空几何背后的黑晕假影，以及斜视走廊墙面因深度阈值退化造成的视角闪烁。
2. **近场漫反射多次弹射与镜面防漏光分工**：
   - 保持 CORTAO 纯净输出 `AO + 3D BentNormal`（不在螺旋循环内额外散乱读取 HDR 颜色缓冲，避免在 Tier 4 `Surface Cache GI + Radiance Cascades` 落地前引入一次性过渡带宽开销）；
   - 在 `Titan.DeferredLighting` 内使用 **Jimenez 三次多项式反照率多跳 AO**（6 条 FMA 指令补偿白雪/石英/浅色方块暗角二次反弹色泽）、**`BentNormal` 方向性天光采样**、**法线贴图孔径锥微阴影（蓝图 `4.2`）** 与 **球冠立体角解析锥求交 GTSO（蓝图 `4.3`）**。

### 1.2 跨检查点沉淀的 RHI / Luisa DSL 硬性局部不变量
后续会话修改或扩展 `CP-7` 着色器与 RDG Pass 时须严格遵守以下已实测验证的底层不变量：
1. **禁止纹理原子操作**：Luisa DSL 的 `ImageVar<uint>` / `VolumeVar<uint>` 无 `.atomic(...)` 接口，GPU 原子计数/位图/高度列归约统一使用 `BufferVar<uint32_t>::atomic` 或 `Shared<uint32_t>::atomic`。
2. **SM 6.5 / Vulkan 1.2 整数多级 Mip 绑定**：DXIL 目标上限为 SM 6.5/6.6（禁止对 `uint` 纹理调用 SM 6.7 `SampleLevel`），且 RadRay 双后端验证层要求所有 UAV 与单层 SRV 视图 `MipLevelCount == 1u`、读写子资源严格分离；多级整数 Mip 统一拆为 `BaseMipLevel = m, MipLevelCount = 1u` 的独立 `LuisaImage2DTag<uint32_t>` 参数并用 `.read(uint2)` 访问。
3. **跨帧持久资源导入与防裁剪**：传给 `LuisaPass`（`PrepareLuisaBinding`）的外部纹理严禁使用 `FrameTextureImports::ImportSample(...)`（稳态进入 `ShaderRead` 后会返回空句柄），必须使用 `graph.Imports.Import(texPtr)`；管线自持的跨帧 `GpuTexture` / `GpuBuffer` 使用 `graph.Graph.ImportPersistentOwned(...)`，且在当帧任何写入分支后必须调用 `graph.Graph.MarkOutput(handle)` 防止被 RDG 死代码裁剪；状态推进统一走 `PendingState` + `HistoryGuard`（当帧提前退出或走 `0B` 回退时自动 `Invalidate`，仅在尾部 `graph.Emit` 成功后 `CommitState()`）。
4. **含 `Shared<T>` + `sync_block()` 的 Compute 派发对齐**：LuisaCompute 生成的 `Kernel2D` 入口在 `main()` 顶部自动插入 `if (any(dispatch_id() >= dispatch_size())) return;`。任何包含线程组协同 `Shared<T>` 预加载与 `sync_block()` 的 2D 内核（如 `Titan.CortaoFilter`），传给 `AddLuisaComputePass` 的 `dispatchW / dispatchH` **必须向上对齐至 `block_size` 的整数倍**（并在内核内部自行判断 `px < ScreenSize` 后再写回全局纹理），否则在 `1920×1080`（`1080 % 16 == 8`）或 `127×71` / `1×1` 的边缘半满块上会出现高号线程提前退出、LDS 未初始化与非一致屏障。
5. **Compute 与 Raster 屏幕 Y 轴约定**：Mojang `view.projection` 已是 Vulkan Y-down（`ndc.y = -1` 对应顶部 `py = 0`）；光栅 VS 仅在 `target.D3D12` 下翻转 `clip.y = -clip.y` 以抵消 D3D12 硬件视口翻转，**Compute 着色器在双后端均绝不翻转 `ndc.y`**。

---

## 2. 已完成检查点台账（`CP-0` ～ `CP-6`）

| 检查点 | Git 提交 | 核心交付文件与能力摘要 | 已执行验证结果 |
| --- | --- | --- | --- |
| **`CP-0`** | `a382840` | [device_info.h](../../../native/src/abi/device_info.h)/[.cpp](../../../native/src/abi/device_info.cpp)、[visible_scene.h](../../../native/src/core/visible_scene.h)/[.cpp](../../../native/src/core/visible_scene.cpp)、[world_renderer.h](../../../native/src/world/world_renderer.h)/[.cpp](../../../native/src/world/world_renderer.cpp)、[titan_pipeline_shaders.h](../../../native/src/shader/titan_pipeline_shaders.h)：补齐 `DeviceCaps::IndirectDrawCount`、`DirtySectionBox` 零 ABI 改动 `16³` 脏区追踪、360° `TITAN_CLUSTER_SOA` Bindless 预注册与 `PackResidentClusters`，以及 `VolumeVar<uint32_t>::read` / `popcount` / `clz` / 单层 `R32_UINT` / Wave 压紧双端校验。 | Release 5/5 CTest（`visible_scene_test`、`luisa_rhi`、`world_depth` `Suite 4`）+ Gradle `check` 通过。 |
| **`CP-1`** | `91f8f41` | [titan_cull_shaders.h](../../../native/src/shader/titan_cull_shaders.h)/[.cpp](../../../native/src/shader/titan_cull_shaders.cpp)、[titan_cull.h](../../../native/src/world/titan_cull.h)/[.cpp](../../../native/src/world/titan_cull.cpp)：Phase-1 GPU 簇视锥 + 6 朝向桶背面 + 闭区间像素中心亚像素剔除、`DrawIndexedIndirectCount`（含预清零间接槽回退）及奇数尺寸 3-Tap 保守 Reverse-Z `Min` Hi-Z 金字塔。 | 双后端 `Suite 5`（`127×71` / `100×1` / `1×1` 保守深度与逐位等价渲染）+ Gradle `check` 通过。 |
| **`CP-2`** | `1163013` | [titan_cull.cpp](../../../native/src/world/titan_cull.cpp)、[titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp)：双缓冲跨帧 `_hiZHistory[2]`、`Titan.CullP1 -> VisBufferP1 -> EarlyHiZ -> CullP2 -> VisBufferP2 -> FinalHiZ` 当帧零漏块补画闭环及 `HistoryGuard` 失效保护。 | 双后端 7 帧序列 `Suite 6`（稳态 `P2==0`、拆墙当帧补画 `SOLID+CUTOUT`、跨帧位移重投影与 Epoch 重置）通过。 |
| **`CP-3`** | `9063001` | [titan_shadow_shaders.h](../../../native/src/shader/titan_shadow_shaders.h)/[.cpp](../../../native/src/shader/titan_shadow_shaders.cpp)、[titan_vsm.h](../../../native/src/world/titan_vsm.h)/[.cpp](../../../native/src/world/titan_vsm.cpp)：4 级页对齐环绕 VSM（`4096²` `D32_FLOAT` 1024 页静态池 + `2048²` 256 页按需刚体动态池）、单线程组无竞态页分配器、扩展脏盒局部失效、360° 静态簇裁剪重绘与容量钳制内核。 | 双后端 `Suite 7`（5 帧稳态 `0` 静态重绘、拆塔局部重绘、刚体平移阴影更新）、`7b`（双帧 Cutout）、`7c`（纯天空帧）通过。 |
| **`CP-4`** | `a0f8c6f` | [titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp)、[titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp)、[titan_lighting_shaders.h](../../../native/src/shader/titan_lighting_shaders.h)/[.cpp](../../../native/src/shader/titan_lighting_shaders.cpp)：`Titan.ShadowResolve`（`RG8_UNORM` `DirectShadowMask`）、`0.53°` 物理太阳视直径（`0.00925`）跨页无缝 8+12 Tap Vogel PCSS、邻页 Halo 预标记与两阶段优先分配、`0°–8.6°` 极低掠射角平面梯度残差补偿、20 步有限厚度屏幕空间接触微阴影及晨昏日月同屏阴影隔离。 | 双后端 `Suite 8`（`8.1` 接触硬化、`8.2a/b/c` `45°`/`10°`/`3.5°` 日出零摩尔纹+真墙影、`8.3` 接触微阴影防背景假影、`8.4` 端到端亮度、`8.5` 未驻留邻页 Halo、`8.6` 晨昏日月隔离）通过。 |
| **`CP-5`** | `e79f467` | [titan_heightmap.h](../../../native/src/world/titan_heightmap.h)/[.cpp](../../../native/src/world/titan_heightmap.cpp)、[titan_shadow_shaders.cpp](../../../native/src/shader/titan_shadow_shaders.cpp)：双级环绕 2D 顶视地形高度场（`2 × 512 × 512`：近场 `1 m/格` `512² m` + 远场 `2 m/格` `1024² m`，`4.0 MiB` 实心/树冠独立双通道原子缓冲 + `1024×512` `RG16_FLOAT` 持久纹理，静止帧 `0` Pass 开销）与 16 步指数步长 `640 m` 远山地平线高度锥软边长影。 | 双后端 `Suite 9`（`9.1/b/c` `460 m`/`320 m` 远山 `8°` 日出软边长影与静止 0 更新、`9.2` 环绕滚动+拆山顶、`9.3` 近场 `12 m` 拱桥防自阴影、`9.4` Level 1 半格邻区保留、`9.5` Cutout 树冠半透 `0.15`）通过。 |
| **`CP-6`** | `19d00e3` | [titan_ao_shaders.h](../../../native/src/shader/titan_ao_shaders.h)/[.cpp](../../../native/src/shader/titan_ao_shaders.cpp)、[titan_ao.h](../../../native/src/world/titan_ao.h)/[.cpp](../../../native/src/world/titan_ao.cpp)、[titan_lighting_shaders.cpp](../../../native/src/shader/titan_lighting_shaders.cpp)、[titan_world_pipeline.h](../../../native/src/world/titan_world_pipeline.h)/[.cpp](../../../native/src/world/titan_world_pipeline.cpp)、[rhi.cmake](../../../native/cmake/rhi.cmake)、[AGENTS.md](../../../AGENTS.md)：启动期 `24×24×16` `R32_UINT` 32-Ray 余弦球冠 3D LUT、共面 `1/viewZ` 多级 Mip 预通道、`8/12/16` 采样 CORTAO 主通道、`16×16` 对齐 `Shared<uint32_t>` 双边预滤波、运动相机视空间补偿 `2×2` 时域累积、`BentNormal` 天光 + Jimenez 多跳反照率 AO + 孔径锥微阴影 + 锥求交 GTSO，并先行对齐 `"ao"` / `"aoQuality"` / `"aoRadius"` 三个 JSON 配置键。 | 双后端 `Suite 10`（`10.1` 开阔面 `1.000` / `90°` 折痕 `0.494` / `BentNormal` 对齐度 `0.961`、`10.2` 1 像素细条 `0.000` 衰减零黑晕、`10.3` `70°` 掠射墙 `1.000`、`10.4A` 8 帧标准差 `3.2×` 收敛与切帧重置、`10.4B` 纯金属暗角 GTSO `0.0000 vs 0.4843`、`10.4C` 飞行转头时域保持 `conf=0.416`、`10.5` `127×71` 与 `1×1` 视口）通过。 |

---

## 3. 剩余工作完整交接规范：`CP-7`（热配置收口、5 项新增诊断视图与实机全矩阵终验）

新会话接手后只需完成 **`CP-7`** 一个检查点即可达成 `luciora:titan` Tier 2 全量收官。

### 3.1 补齐阴影系列 JSON 热重载配置项（`TitanWorldPipeline::Configure`）
- **现状说明**：`CP-6`（`19d00e3`）已在 [titan_world_pipeline.h](../../../native/src/world/titan_world_pipeline.h) / [titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp) 落地 `"ao"`（`"cortao" | "off"`，默认 `"cortao"`）、`"aoQuality"`（`"low"=8 | "medium"=12 | "high"=16`，默认 `"medium"`）与 `"aoRadius"`（`[0.5, 8.0]`，默认 `2.5`）。
- **待补齐的 5 个阴影配置键**（未知键与越界类型/范围必须严格拒绝并返回 `false`）：
  1. `"shadows"`（`bool`，默认 `true`）：直接光真阴影总开关。置为 `false` 时跳过 `_vsm.Build` 与 `_vsm.ResolveScreenShadows`，`DirectShadowMask` 绑定 `fallbackWhite`，清空 `TitanLightingParams::VsmFlags` 中的直接光阴影有效位（保留 bit `4` `kTitanLightingFlagHasCortao` 不受影响！），使 `Titan.DeferredLighting` 平滑回退至 `skyVis`；注意跳过 `_vsm` 时由 `HistoryGuard` 自动失效缓存，重新开启后首帧干净重建。
  2. `"vsmCascades"`（`int`，范围 `[2, 4]`，默认 `4`）：校验 `yyjson_is_int(val)` 且值在 `[2, 4]`，传入 `TitanVsmSettings::CascadeCount`。
  3. `"pcss"`（`bool`，默认 `true`）：传入 `TitanShadowResolveSettings::EnablePcss`（`false` 时走已实现的 `1.0 * texelSize` 4-Tap 硬边 PCF）。
  4. `"contactShadows"`（`bool`，默认 `true`）：传入 `TitanShadowResolveSettings::EnableContactShadows`。**注意边界**：在非 L3 的 `0A` 模式下（`vsmOut.Active == false && hmapOut.Active == false`），当 `"shadows": true && "contactShadows": true` 且存在活跃天体时，亦应允许 `TitanVsm::ResolveScreenShadows` 以 `EnableVsm = false, EnableHorizonShadows = false, EnableContactShadows = true` 独立运行屏幕空间接触微阴影（为可替换刚体 G-Buffer 表面提供近距接触阴影兜底）。
  5. `"horizonShadows"`（`bool`，默认 `true`）：传入 `TitanShadowResolveSettings::EnableHorizonShadows`；当 `(!_shadows || !_horizonShadows) && _debugView != DebugView::HeightClipmap` 时可跳过当帧 `_heightmap.Build`（由 `HistoryGuard` 同步 `Invalidate()` 以免复开后漏更脏区）。

### 3.2 扩展 5 项 Tier 2 专属真世界诊断视图（`DebugView` `13 → 18` 项）
同步修改 [titan_world_pipeline.h](../../../native/src/world/titan_world_pipeline.h)、[titan_world_pipeline.cpp](../../../native/src/world/titan_world_pipeline.cpp)、[titan_vsm.h](../../../native/src/world/titan_vsm.h)、[titan_vsm.cpp](../../../native/src/world/titan_vsm.cpp)、[titan_post_process.h](../../../native/src/world/titan_post_process.h)、[titan_post_process.cpp](../../../native/src/world/titan_post_process.cpp)、[titan_post_shaders.h](../../../native/src/shader/titan_post_shaders.h)、[titan_post_shaders.cpp](../../../native/src/shader/titan_post_shaders.cpp)：

1. **枚举与 JSON 字符串映射（编号 `13..17`）**：
   - `13` `"direct_shadow"`：读取 `DirectShadowMask.x`（合成直接光可见度 `min(vsmPcss, contact, horizon)`），有效几何表面输出灰度 `float3(vis)`（可辅以接触阴影微色差或纯净灰度），天空像素保持深灰背景以便区分轮廓；
   - `14` `"vsm_pages"`：在 `TitanVsmOutputs` 中顺带导出当帧已构建的 `DirtyPageBitset`（`RDGBufferHandle`，`32 × uint32_t`）及 `PageTable` + `CascadeParamsBuffer`（或将 `InvProj / InvViewRot / TitanVsmParams` 传入 `TitanDisplayResolveParams` / 常量缓冲），对屏幕有效像素反投影至 VSM 光源空间，绘制 4 级 Cascade 伪彩网格框线 + **静态物理页缓存命中 = 绿色、当帧静态重绘页（`dirtyPageBitset` 置位）= 红色、动态刚体叠加页（`dynPlusOne != 0`）= 蓝色** 的实时热力叠显；
   - `15` `"height_clipmap"`：在世界有效像素上按 `HeightClipmap`（`1024 × 512` `RG16_FLOAT`）对应 `(x, z)` 列海拔色阶/顶视遮挡差值着色，并在屏幕角落叠显双级环绕 `HeightClipmap`（左半 Level 0 `512×512 m`、右半 Level 1 `1024×1024 m`，区分 `maxSolidY` 与 `maxCanopyY`）缩略图；
   - `16` `"cortao"`：读取时域稳定后的 `Cortao`（`RGBA8_UNORM`），有效表面显示 `float3(Cortao.z)` 纯净遮蔽灰度图；
   - `17` `"bent_normal"`：对有效表面解码 `Cortao.xy` 八面体世界空间真 3D `BentNormal` 并映射为 `bentWorld * 0.5f + 0.5f` 法线球面色彩图。
2. **占位资源绑定安全**：
   - 当运行于 `0B` 回退、纯天空帧、或用户配置 `"shadows": false` / `"ao": "off"` 时，`TitanPostInputs` 中新增的纹理/缓冲句柄在未生成时必须回退绑定 `1×1` 默认纹理（如 `fallbackWhite` / `fallbackBlack`）与最小 `16 B` 零填充动态缓冲，确保 `Titan.DisplayResolve` 描述符绑定在任何开关组合下 **0 验证层告警**。
   - 同步更新 [luisa_rhi.cpp](../../../native/tests/luisa_rhi.cpp) 中 `TitanDisplayResolveShaderDesc()` 的参数个数断言。

### 3.3 新增单测与双后端离屏 GPU 断言
1. **[PipelineConfigsTest.java](../../../src/test/java/dev/luciora/client/config/PipelineConfigsTest.java)**：补充 `luciora:titan` Tier 2 全部新增 JSON 配置键（`"shadows"` / `"vsmCascades"` / `"pcss"` / `"contactShadows"` / `"horizonShadows"` / `"ao"` / `"aoQuality"` / `"aoRadius"`）及 18 项 `"debugView"` 配置合并与序列化单测。
2. **[world_depth_test.cpp](../../../native/tests/world_depth_test.cpp) 新增 `Suite 11`（D3D12 + Vulkan，`validation = true`）**：
   - 校验 5 个新增阴影 JSON 键的正向热切换与负向非法类型/越界拒绝（例如 `"vsmCascades": 1`、`"vsmCascades": 5`、`"shadows": "yes"` 返回 `false` 且不污染原配置）；
   - 验证 `"shadows": false` 时塔影消失、切回 `"shadows": true` 时塔影恢复且无脏缓存残留；
   - 逐一切换 `"debugView"` 至 `"direct_shadow"`、`"vsm_pages"`（验证首帧重绘呈红色、次帧静止缓存命中翻转为绿色、刚体覆盖页呈蓝色）、`"height_clipmap"`、`"cortao"`、`"bent_normal"`，回读 `Mirror` 像素断言各视图输出非黑、通道语义准确且双后端 0 验证层告警。

### 3.4 本机 `LuisaCompute` 锁校验对齐说明与实机全矩阵终验门禁

> **重要前置提醒（外部仓库锁版本状态）**：
> 本机 `local.properties` 配置 `radraySourceDir=C:/Users/xiaoxs/Desktop/RadRay`（干净指向锁版本 `1f98ddbc39603e7c7fbf1976d3232bba15f4803d`）与 `luisaSourceDir=C:/Users/xiaoxs/Desktop/LuisaCompute`。前序会话核查发现 `C:/Users/xiaoxs/Desktop/LuisaCompute` 当前检出在 `next` 分支 `6c8092581fa82bb2e0173ad992149d434f27d7f4`（比 [dependencies.lock.json](../../../dependencies.lock.json) 锁定的 `2daa6601318d8e26565cac8793fd668341d6ceec` 超前 1 个无关 CUDA 提交），而 `build/rhi/windows-x64-clangcl/Release/` 下已预装好锁定版 `gpu-1f98ddbc...` 与 `luisa-2daa6601...` SDK（因此 CMake 构建与 5 项 CTest 直接针对锁定 SDK 运行通过，但 Gradle 的 `rhiBuildRelease` / `nativeStageRelease` 会校验外部源码树 HEAD 与 `dependencies.lock.json` 完全一致）。
> **执行实机门禁前，请先向用户确认**：是将 `C:/Users/xiaoxs/Desktop/LuisaCompute` 检出回 `2daa6601318d8e26565cac8793fd668341d6ceec`，还是推进 `dependencies.lock.json`（严禁未经用户同意擅自改动仓外目录）。

确认对齐后，按序执行以下全量门禁并记录真实输出数据：

```powershell
# 1) CMake Release 构建 + 全部 5 项 CTest (含 Suite 1..11 双后端 validation=true) + Gradle 全检
python -B -c "import sys; sys.path.insert(0, 'tools'); from pathlib import Path; from host_platform import native_environment, run; root = Path('.').resolve(); env = native_environment('clang-cl'); run(['cmake', '--build', 'build/cmake/windows-x64-clangcl/Release', '--parallel', '12'], root, env); run(['ctest', '--test-dir', 'build/cmake/windows-x64-clangcl/Release', '--output-on-failure', '--no-tests=error'], root, env)"
.\gradlew.bat --offline nativeTestDebug nativeTestRelease rhiBuildRelease check

# 2) 预备 Release 原生运行目录并执行真实 Minecraft 双后端 x Vanilla L3 / Sodium 0A 视觉与冲突回退门禁
.\gradlew.bat --offline writeLaunchSpec nativeStageRelease
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend d3d12 --source vanilla --managed --pipeline titan --terrain-regression --name tier2-titan-dx
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend vulkan --source vanilla --managed --pipeline titan --terrain-regression --name tier2-titan-vk
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend d3d12 --source sodium --managed --pipeline titan --name tier2-titan-sodium-dx
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend vulkan --source sodium --managed --pipeline titan --name tier2-titan-sodium-vk

# 3) luciora:vanilla 黄金参考图零回退校验 (MAE < 3.0) + 发布包无 Profiler / 无 Harness 污染自检
python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend d3d12 --source vanilla --managed --pipeline vanilla --name tier2-vanilla-reg-dx
.\gradlew.bat --offline packageNativeMod verifyNativePackage

# 4) Tideworn 原地同一存档基准采样（严禁复制地图，通过预设 commands 固定天气与昼夜）
```
