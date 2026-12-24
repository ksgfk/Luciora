# Luciora RHI 回归、双源世界 RDG 最小接管与 M2 架构压力体检路线计划

- **制定日期**：2026-12-21
- **代码基线**：Luciora `8b81184` + ABI v10 工作树（驻留地形增量同步、Sodium 常量标签豁免与 Release 零审计快速路径）
- **目标上游基线**：`external/RadRay` `d6cef48ac9d4fe59ff577d548dba54609be3bd57`（含 D3D12 `D3D12_HEAP_TYPE_GPU_UPLOAD` 上传缓冲 `read -> HostWrite -> read` 冗余屏障折叠、DXC `1.10.2611.radray.4` Schema 12 着色器反射、原生 `TiledPass` 与 RDG Subpass 合并）
- **文档性质**：连接“纯旁路零复制数据提取基座（ABI v10）”与“Native GPU 渲染消费端”的阶段路线、技术排雷与架构证伪计划。**核心原则是前期严格停在 M2（`luciora:vanilla` 等价复现），不提前进入 M3/M4 画质管线开发，先通过全维度实测证伪或确认底座架构是否存在深层瓶颈。**（除已注明来源的 ABI v9/v10 既有实测数据外，本文规划的 M0–M2-Audit 门禁均记为未执行。）

---

## 目录

1. [起点坐标：ABI v10 数据提取基座收官结论与定量事实](#1-起点坐标abi-v10-数据提取基座收官结论与定量事实)
2. [核心工程策略：为什么必须在 M2 踩刹车做“裸架构极限体检”](#2-核心工程策略为什么必须在-m2-踩刹车做裸架构极限体检)
3. [开工前排雷：经字节码与双后端硬件规范核实的五项关键纠偏](#3-开工前排雷经字节码与双后端硬件规范核实的五项关键纠偏)
4. [分步实施路线（M0 → M1 → M2）与职责边界](#4-分步实施路线m0--m1--m2与职责边界)
5. [M2-Audit 架构压力体检关卡与后续分叉决策树](#5-m2-audit-架构压力体检关卡与后续分叉决策树)

---

## 1. 起点坐标：ABI v10 数据提取基座收官结论与定量事实

自 `f7d7f3e` 剥离旧渲染后端包袱以来，工程通过 ABI v1 → v10 完成了 [2026-12-15 数据驱动提取与材质架构蓝图](2026-12-15-data-driven-extraction-and-material-architecture.md) 中**数据生产与跨层契约侧**的全部目标：

1. **双源零几何复制与细粒度材质标签闭环**：
   - **Vanilla（`VANILLA_PACKED`）**：直接利用 MC 26.4 `32B` 面头末尾天然对齐留白 `b.zw`（`+24..+31`）原位写入 `uint16 MaterialID`、伴生 PBR 标志位与剥离假方向光后的四角纯体素 AO；`SOLID` 层原地执行 32B 面头 7 朝向分桶重排并计算子区块紧凑 AABB。
   - **Sodium 0.9.4（`SODIUM_COMPACT`）**：保持 20B 紧凑顶点不变，旁路导出 16B/quad 小端标签（`w0` 材质+PBR+`UNIFORM_TINT`、`w1` 四角纯 AO、`w2/w3` 编码前采集的同色无损 RGB888 或异色四角 RGB565，含半透明 BSP 切分覆写重算）；采用跨 Region 共享的 `32 MiB` TLSF 分页池（`TagHeap`）持久复用堆外暂存上传，并对整层四字全等的区段层启用 `LUCIORA_LAYER_CONSTANT_TAG` 内联豁免（零 `TagHeap` 分配、零上传）。
   - **驻留区段增量协议（ABI v10）与 Release 零审计快速路径**：未变更可见区段每帧仅传 `4B` 稠密 `section_id`（覆盖全部加载、卸载、半透明重排与 Sodium `ArenaAggregator` 动态碎片搬移回调）；默认生产路径通过 Java `static final boolean VERIFY`（HotSpot C2 死代码消除）与 `LUCIORA_FRAME_VALIDATE` 关闭区间碰撞护栏与重度数学复算，测试与 `SceneProbe` 注入 `-Dluciora.verify=true` 保持 100% 严苛审计。
2. **非地形双轨捕获、材质库与伴生 PBR 图集就绪**：
   - 五大渲染域（`WORLD_LIT`、`WORLD_VFX`、`WORLD_UI`、`VIEW_MODEL`、`SCREEN_GUI`）+ 2-bit `TemporalPolicy`（`STABLE`、`REACTIVE`、`POST_TEMPORAL`）；
   - `Semantic Draw`（含相机旋转空间解耦 $R_{\text{view}}^{-1} \cdot \text{ModelViewMat}$、内联流光/溶解槽位、`RigidMeshes` 部件局部网格、双精度相机差值修正的渲染帧 `PoseHistory`、四元数粒子流及 `VERTEX_SLICE` 保序回退）与 `Opaque Draw Closure`（光栅摘要、绑定表、主世界 `Projection` 槽位掩码、OIT 首遍去重）；
   - 四层表面原型材质编译器（热重载与模板导出）及加载期连续化转码 + 物理 Mipmap 的 LabPBR / OldPBR 伴生图集。
3. **本机 Tideworn（视距 32）实测收敛基线（`tideworn-v9` → `tideworn-v10`）**：
   - **Sodium 完整旁路（`luciora-native`）**：零构网稳态额外 Java 堆分配从 `+971 KB/帧` 降至 **`+4.8 KB/帧`**（降幅 `99.5%`），地形提取 P50 从 `1,227 µs` 降至 **`66.5 µs`**，稳态帧率从 `460.3 FPS` 回升至 **`779.2 FPS`**（与参考组 `783.7 FPS` 仅差 `-0.58%`）；45 秒流式飞行额外分配从 `+1.32 MB/帧` 降至 **`+49.4 KB/帧`**，飞行帧率从 `331.7 FPS` 提升至 **`759.8 FPS`**（参考组 `863.3 FPS`），Phase A 主线程额外上传耗时从 `+135.0 ms` 降至 **`+66.3 ms`**。
   - **Vanilla 旁路**：稳态地形提取 P50 从 `726 µs` 降至 **`227 µs`**（Java 组 `169 µs`），飞行提取 P50 从 `1,087 µs` 降至 **`340 µs`**（注：单轮测试暴露出 `SectionGeometry.freed` 在仅释放半透明旧索引缓冲时误拆整区段导致飞行 `submit P50` 升至 `279 µs`，以及 `SceneSink::Query` 延迟发布错误计数的两处补丁项，统一归入 **M0** 收口）。
   - **显存物理基数事实**：视距 32 下 Tideworn 全驻留共 `16,659` 个区段、`24.10M` 面，`16B/quad` 无碎片裸容量下界为 `385.6 MiB`（`12.05 × 32 MiB` 页）；飞行期可见标签页峰值 `15` 页（总有效载荷率 ~75%+），属于 `16B/quad` 定长编码下的健康水位。

---

## 2. 核心工程策略：为什么必须在 M2 踩刹车做“裸架构极限体检”

数据提取层开销压平后，下一步必须接回底层 `external/RadRay`（D3D12 / Vulkan）图形设备（`LucioraGpuDevice`），使游戏分配的所有 `GpuBuffer / GpuTexture` 天然驻留在 RadRay RHI 上，兑现 `luciora_resource_id` 到原生 GPU 资源的零二次拷贝直连。

但**严禁**在接回 RHI 后一头扎进 PBR、级联阴影（CSM）、G-Buffer 与 TAA/DLSS 的大规模着色器与管线开发：
1. **故障归因隔离**：一旦叠加上万行多 Pass 管线与材质着色器，任何帧率回退或 P99 毛刺都很难分清是“RHI 命令胶带/同步慢”、“双源 `ByteAddressBuffer` 顶点与标签寻址慢”、“多 Heap / 标签页断批严重”，还是“光照着色算术重”。
2. **多 Pass 放大效应**：单视角前向渲染下仅占 `0.25 ms` 的 CPU 批次录制或绑定开销，在未来 4 级阴影 + 主视角（5 遍几何）下会被线性放大至 `1.25+ ms` 击穿帧预算。
3. **止损成本最低点**：**M2（`LucioraGpuDevice` + 三段因果 `CommandTape` + Native RDG 1:1 复现 `luciora:vanilla` 画面）**恰好跑通了从 Java → FFM → RadRay RHI → RDG → GPU 光栅化上屏的 100% 真实数据与绑定通路，且着色器代码量极小。在此处彻底停下功能扩张、用合成多视角探针与硬件剖析器做证伪体检，发现任何设计硬伤都能以最小代价直接在底座修正。

---

## 3. 开工前排雷：经字节码与双后端硬件规范核实的五项关键纠偏

以下五项问题已通过反编译 `sodium-mc26.4-0.9.4-fabric` 字节码及核对 D3D12 / Vulkan 硬件规范实锤，M1–M2 设计与实施必须严格遵照执行，不得走未经核实的捷径：

### 3.1 排雷一：Sodium 0.9.4 内部类嗅探会导致静默退回 `OPENGL` 劣质绘制路径
- **字节码事实**：`net.caffeinemc.mods.sodium.client.gpu.device.backend.DrawBackend.chooseBackend()` 强校验 `((GpuDeviceAccessor) device).sodium$getBackend() instanceof com.mojang.renderpearl.backend.vulkan.VulkanDevice`：
  - 当 `LucioraGpuDevice` 接管 RenderPearl 后端时，该 `instanceof` 为 `false`，Sodium 会静默回退至 `DrawBackend.OPENGL`（`GLDrawBatch`），每帧用 3 个 LWJGL 裸指针数组调用 CPU 侧 `RenderPass.multiDrawIndexed(PointerBuffer, IntBuffer, IntBuffer, int)`，彻底丧失 GPU 间接缓冲路径；
  - 即便绕过类型判断，若 `DeviceFeatures.multiDrawDirectInterleaved()` 返回 `true`，Sodium 会选择 `VK_MULTIDRAW`（向 `vkCmdDrawMultiIndexedEXT` 传主机内存 `IntBuffer`），而 **D3D12 不存在主机内存直接 MultiDraw 指令**，RHI 层被迫每次绘制将主机内存重拷进临时 GPU 缓冲，废掉 Sodium 的跨帧批次缓存。
- **锁定方案**：M1 接入 `LucioraGpuDevice` 时，必须通过兼容 Mixin（或能力集控制）强制引导 Sodium 选定 **`DrawBackend.VK_INDIRECT`**（`VKIndirectDrawBatch`），使其统一写入 `MappableRingBuffer` 并调用 `RenderPass.drawIndexedIndirect(GpuBufferSlice, int)`——这是 Vulkan 与 D3D12 唯一共有的标准 20B 硬件间接绘制路径。

### 3.2 排雷二：D3D12 `SV_VertexID` 不含 `BaseVertexLocation`，不可无脑直通 Sodium 20B 间接缓冲查旁路标签
- **字节码与硬件事实**：
  - 反编译 `CompactChunkVertex` 确认其 20B 顶点末尾 `a_LightAndData.w`（字节 `+19`）确实编码了 `sectionIndex (0..255)`；
  - 但反编译 `DefaultChunkRenderer.addSharedIndexedDrawCommands` 与 `VKIndirectDrawBatch` 确认：当某个背向面桶被跳过时，Sodium 发出的后续可见朝向桶子命令为 `firstIndex = 0, vertexOffset (baseVertex) = sectionBaseVertex + K*4, firstInstance = 0`。
  - 在 Vulkan 下，`gl_VertexIndex = vertexOffset + index`，减去该区段起点即可算出当前面在区段内的真实序号 `K + (index >> 2)`；
  - **但在 D3D12 标准 20B `ExecuteIndirect`（`D3D12_DRAW_INDEXED_ARGUMENTS`）下，HLSL 的 `SV_VertexID` 不包含 `BaseVertexLocation`！** 因为共享 Quad 索引缓冲从 `firstIndex = 0` 起算，D3D12 VS 对后续可见桶收到的 `SV_VertexID` 依然是 `0, 1, 2, 3...` 且 `SV_InstanceID = 0`，完全无法获知前面跳过了多少背向面——直读 `TagHeap` 或跨角点读 `GeometryBuffer` 会发生严重的桶间错位！（注：原版 26.4 地形因恒定 `baseVertex = 0`、靠 `firstIndex = startQuad * 6` 切桶且自带 `IA Slot 0 PER_INSTANCE`，双后端 `SV_VertexID` 完全一致，无此问题。）
- **应对方案（区分 D3D12 硬件限制与 RadRay 协同演进边界）**：
  - 首先明确 D3D12 硬件本身的物理限制：即便是支持扩展签名的 D3D12 `ID3D12CommandSignature`，若要在 `ExecuteIndirect` 中向着色器注入 `BaseVertex` 根常量，硬件也要求间接参数缓冲本身是 `24B/28B`（`CONSTANT + DRAW_INDEXED`）步长，无法直接从 Sodium 现成的 20B `VkDrawIndexedIndirectCommand` 缓冲中自动提取 `BaseVertexLocation` 到寄存器；同时 RadRay 当前基线 `d6cef48`（`d3d12_impl.cpp:708`）仅内置了纯 20B `DrawIndexedIndirectSignature`。
  - 因此存在两条正交路径（`d6cef48` 是 M1 起始锁点而非永久冻结，通用 RHI 能力可协同演进上游 RadRay，严禁的仅是在 Luciora 本地穿透封装打未合入私货补丁）：
    - **路径 1（纯 20B 间接命令 + `firstInstance` + `IA Slot 1 PER_INSTANCE` 子绘制头，无需改动 RadRay RHI）**：利用 D3D12（`StartInstanceLocation`）与 Vulkan（`firstInstance`）在硬件 IA `PER_INSTANCE` 拉取上原生一致的特性，`IA Slot 0`（`PER_VERTEX`, 20B）原样绑 Sodium `GeometryBuffer`，在写入/转换 20B 间接子命令时填入 `firstInstance = subDrawIndex`，由 `IA Slot 1`（`PER_INSTANCE`）拉取子绘制头 `{ subDrawBaseVertex, tagPageAndFlags, subDrawTagByteOffset }`（或内联 `constantTag`）。双后端下 `localVertex = (Vulkan ? gl_VertexIndex - subDrawBaseVertex : SV_VertexID)` 均可精确算出标签与四角顶点字节偏移。
    - **路径 2（协同上游 RadRay 演进跨后端 `BaseVertex` 间接绘制原语 + Region 256 槽目录）**：若希望把“跨后端 `SV_BaseVertex` / `[[vk::builtin("BaseVertex")]]` 间接绘制对齐”沉淀为 RadRay RHI 的通用能力（Vulkan 直跑 20B，D3D12 由 RHI/RDG 封装 `CONSTANT + DRAW_INDEXED` 签名与缓冲步长适配），可在上游 RadRay 正交补齐并推进锁文件，Luciora 侧仅需维护 Per-Region 256 槽 `{ sectionBaseVertex, tagPageAndFlags, tagByteOffset }` 目录。M2 初期可先以路径 1 在 `d6cef48` 上快速跑通，视 `M2-Audit` 实测决定是否上收至 RadRay。

### 3.3 排雷三：“最大化复用游戏绘制”与“RDG 分域重排 / 原版性能取舍”的真实边界
- **绝不退回老版纯 C++ 重写原版业务**：非受管域（2D GUI、机制类 `PostChain`、天空、云、天气、World VFX、World UI、未知 Mod `Opaque Draw Closure`）100% 经 `CommandTape` 保序重放，绝不在 C++ 重抄原版视锥连通图、网格管理或特效逻辑。
- **绝不退化为流式原地换 PSO（类 Iris 即时拦截）**：复用游戏算好的可见性与填好的 GPU 缓冲，**不等于**被原版 `LevelRenderer` 提交 `RenderPass` 的扁平时间顺序绑架。世界阶段（阶段 ② `World`）必须先捕获为结构化绘制描述符（零几何复制，仅引用现有 `GpuBuffer` 切片），再由 C++ `WorldRenderer` 在 `radray::RDGBuilder` 内按五大渲染域建立 RDG Pass 分发重放，从第一天起支撑多 Pass 几何消费与时域前/后分流。
- **诚实面对两处不可兼得的侵入性权衡**：
  1. **原版地形 `SOLID` 7 桶剔除 vs 原版自有 Indirect Buffer**：原版 `prepareChunkRendersIndirect` 生成的间接命令不含 `FaceBuckets` 7 桶切分（恒画 `0..N` 全向面，多约 45% 背面 VS）且主线程每帧自带 `~1.63 MB` Java 分配。M2 需支持由 Native 按 ABI v10 驻留表 7 桶可见掩码直接生成地形 MDI（与直接重放原版 Indirect Buffer 可在 M2-Audit 同场实测对比）。
  2. **M2 暂不强行在混合批次中跳过 `ModelPart.compile` 原版写顶点**：原版共享图集 `StagedVertexBuffer.Draw` 常在同一批次内交错混合刚体部件与非刚体回退切片，且半透明批次依赖完整顶点缓冲做 CPU `VertexSorting`。若在 `ModelPart.compile` 盲目跳过写原版顶点，会导致同批后续回退切片偏移错位及半透明排序崩溃。鉴于 `tideworn-v10` 已证明保留原版写顶点时 Sodium 飞行仍达 `760+ FPS`，**M2 保持原版 `BufferBuilder` 正常写顶点以确保 100% 混合/排序回退安全**，仅在 RDG 绘制侧验证 `RIGID_INSTANCES` 实例化渲染路径，待 M2-Audit 用 JFR/Tracy 量化 `ModelPart.compile` 真实占比后再决策是否深度接管 `ModelFeatureRenderer`。

### 3.4 排雷四：全线采用 `ByteAddressBuffer`（淘汰 `StructuredBuffer` / `TexelBuffer`）及其三条硬件铁律
- **明确放弃 DXIL/SPIR-V 改写 IA 注入标签**：硬件 IA 不支持 `PER_QUAD`（每 4 顶点步进 1 次），走 `PER_VERTEX` 会迫使 `16B` 面标签膨胀 4 倍至 `64B/quad`（32 视距下超 `1.5 GiB`），且与 `baseVertex` 绑定死锁后无法跨 Region 共享 `TagHeap` 或豁免 `CONSTANT_TAG`；未知 Mod 走 `Opaque Draw`（默认 `MaterialID = 0`）本就无需修改顶点签名。
- **全线统一 `ByteAddressBuffer` 手算字节偏移解码**：
  - `TagHeap`（`16B/quad`）与原版 `UberGpuBuffer`（`32B` 面头 + `128B` 字典）均天然 16B 对齐，使用 `ByteAddressBuffer.Load4(byteOffset)` 在 NVIDIA（`LDG.E.128`）与 AMD（`buffer_load_dwordx4`）稳定生成单条 128-bit 向量读，同 Quad 4 顶点线程享受硬件 Warp/Wavefront 广播单次 L1 命中，彻底避开 `StructuredBuffer` 隐式步长乘法/拆标量指令及 `TexelBuffer` 的 Vulkan `maxTexelBufferElements` 上限。
- **必须严守的三条硬件/驱动边界**：
  1. **按缓冲用途精确授予 `BufferUse::Resource`**：`LucioraGpuDevice` 仅对**不含** `USAGE_MAP_READ` 的设备端缓冲（带 `USAGE_VERTEX`、`USAGE_INDEX` 或 `USAGE_UNIFORM_TEXEL_BUFFER`）开启底层 Raw SRV / `VK_BUFFER_USAGE_STORAGE_BUFFER_BIT`，严禁给主机回读（Readback）缓冲强挂着色器资源用途以免引发 D3D12/Vulkan 堆类型冲突。
  2. **Sodium `20B` 顶点的 `4B` 对齐边界**：当未来在 VS 中跨角点读取 Sodium `GeometryBuffer` 四角坐标（计算双对角线解析法线 `(p2 - p0) × (p3 - p1)`）时，`corner = 1 (+20)` 与 `corner = 3 (+60)` 仅为 **4 字节对齐而非 8/16 字节对齐**；底层 SPIR-V 绑定必须严格为 4B 元素粒度的 `ByteAddressBuffer`（`RuntimeArray<uint>`），严禁映射为 `uvec2[] / uvec4[]` SSBO 触发 Vulkan 非对齐访问错误。
  3. **跨页标签数组 `g_TagPages[]` 的 `NonUniformResourceIndex` 与空槽保护**：若单次 MDI 内部跨多个 `TagHeap` 物理页，同一 Wavefront 可能同时覆盖不同 `TagPage` 的区段，HLSL 索引必须显式包裹 `g_TagPages[NonUniformResourceIndex(pageIdx)].Load4(...)`（防止 AMD SGPR 标量广播串页闪烁），且定长描述符数组的所有未用空槽必须绑定合法 `16B` Dummy Buffer；同时在 M2-Audit 中对比“调大 `TagHeap` 页尺寸（如 64/128 MiB）+ 按 `(GeometryArena, TagPage)` 分批以彻底消除动态描述符索引”的实测表现。

### 3.5 排雷五：保持 `SceneSink` 无 GPU 独立可测性与三段因果序
- **模块解耦**：`native/src/scene/`（驻留区段表、绘制流与双模式校验器）保持对 `radray::gpu::Device` 零依赖，GPU 渲染层只读消费其状态，永久保留无 GPU 环境下秒级跑完的 `nativeTestDebug / nativeTestRelease` 门禁。
- **因果时间线**：严格维持 `Pre-World Tape`（Lightmap、动态精灵、Sodium `PRE_WORLD` 地形与标签上传、前置 RTT）→ `World RDG` → `Post-World Tape`（**原版 `POST_WORLD` 的 `StagingBuffer → UberGpuBuffer` `CopyBuffer` 必须留在此处**，严禁前移覆写当帧正在读取的区块区间，随后执行机制类 `PostChain` 与 `Screen GUI`）。

---

## 4. 分步实施路线（M0 → M1 → M2）与职责边界

### M0：ABI v10 纯旁路黄金基线封板
1. 收口 `SectionGeometry.freed`（仅当 `vertexBuffer` 释放时才移除驻留层并扣减 `totalFaces`，仅 `indexBuffer` 半透明重排释放时只置 `dirty = true` 保留 `sectionId` 原地更新）与 `SectionGeometry.release()` 跨线程幂等保护。
2. 收口 `SceneSink::Query` 实时回填 `stats->validation_errors = _errors`，移除 `SceneResources` 中的单次布尔补丁并恢复负例即时错误计数断言。
3. 通过全套离线/实机探针门禁，执行 2 轮（12 JVM）Tideworn 正式矩阵确认 Vanilla 飞行 `submit P50` 回落，提交独立 Git 基线 Commit 并同步 `AGENTS.md`。

### M1：接入 `external/RadRay` (`d6cef48`) RHI 与三段式因果 `CommandTape` 纯透传
1. **构建与工程隔离**：将 `external/RadRay` 与锁文件对齐至 `d6cef48ac9d4fe59ff577d548dba54609be3bd57`（直接受益于 D3D12 ReBAR `D3D12_HEAP_TYPE_GPU_UPLOAD` 动态映射页 `read -> HostWrite -> read` 屏障折叠优化，降低 `MappableRingBuffer` / `DynamicTransforms` 轮转屏障开销）；遵循 `AGENTS.md` 与 `external/RadRay/AGENTS.md` 三阶段手工分离原则（依赖恢复、RadRay 构建安装、主工程接入分离，构建绝不自动联网），保持 Native 仅 `Debug`、`Release` 与 `-Pluciora.build.profiler=true` 变体，宿主在加载器锁外管理 Profiler 与 Worker 生命周期。
2. **`LucioraGpuDevice` 与原生句柄合一**：实现 RenderPearl `GpuBackend`（D3D12 + Vulkan，Windows + Linux），使所有游戏缓冲/纹理直接驻留 RadRay 设备并按 3.4 节规则对设备端几何/标签缓冲开放 `ByteAddressBuffer` 能力；引导 Sodium 进入 `DrawBackend.VK_INDIRECT`。
3. **单一反射真源、SPIR-V IL 转译与原生 `TiledPass` 胶带**：
   - C++ 独占 `.lcsp` Schema 12 反射查询（参照 [2026-12-13 计划](archive/2026-12-13-rdg-tiled-pass-and-pipeline-architecture-plan.md) D2/D3），不在 Java/Python 维护重复二进制解析器；
   - 保留 RenderPearl `RenderPassLayout` 多 Subpass 拓扑映射至 `RDGBuilder::AddTiledPass`（配对 `PixelLocalVariant`），单 Subpass 无 Input 走 `AddRasterPass` 保留 UI 自动合并；
   - 此时阶段 ② `World` **仅做 `CommandTape` 原样透传重放**，不启用自定义世界几何替换。
4. **M1 验收与第一次性能隔离门禁**：
   - Windows/Linux 下 D3D12 与 Vulkan 双后端通过单元、驱动校验层与双源 `LucioraSceneProbe` 144 对截图门禁；
   - **立即在 Tideworn 执行 M1 透传基准（对比 `Mojang 原生 Vulkan` vs `RadRay Vulkan 透传` vs `RadRay D3D12 透传`）**，单独量化并消灭 RHI 接管层、环形缓冲映射与 `CommandTape` 提交的底噪，达标后方可进入 M2。

### M2：Native `WorldRenderer` RDG 双源世界接管（`luciora:vanilla` 等价复现）
1. **结构化世界捕获与 RDG 五大域编排**：在 `World` 阶段拦截受管地形与 `Semantic Draw`，连同捕获的 `Opaque Draw Closure` 一并交由 Native `WorldRenderer::SetupGraph(radray::RDGBuilder&)` 按五大渲染域建 Pass 录制（内部瞬态 OIT 缓冲与辅助深度均在 RDG 内按 `PixelLocal | Memoryless` 自建）。
2. **双源 `ByteAddressBuffer` 地形前端与语义实例轨打通**：
   - HLSL 统一基于 `<core/platform.hlsli>` 编写，内置双地形前端：`VanillaPacked`（`ByteAddressBuffer.Load4` 两跳拉取 + 紧凑 AABB/7 桶 MDI，区块参数走 `IA PER_INSTANCE`）与 `SodiumCompact`（IA `20B` + 3.2 节双后端 `BaseVertex` 对齐 + `ByteAddressBuffer` 标签流 / `CONSTANT_TAG` 内联读取）；
   - 打通 `RIGID_INSTANCES`（局部常驻网格 + 192B 实例缓冲）、`PARTICLE_INSTANCES`（56B 四元数粒子缓冲）与 `VERTEX_SLICE` 回退绘制；
   - 激活 GPU 5 阶段 `AddTiledPass` OIT 时的 MC `Improved Transparency` 单遍采集短路，以及 `VIEW_MODEL` 独立投影空间绘制。
3. **M2 功能验收门禁**：Vanilla + Sodium × D3D12 + Vulkan 四象限全部通过 `LucioraSceneProbe` 独立审计与 144 对截图比对（误差 `< 3.0`），D3D12 Debug Layer 与 Vulkan Validation Layer 零报错。**至此立即冻结一切新渲染特性开发，进入 M2-Audit。**

---

## 5. M2-Audit 架构压力体检关卡与后续分叉决策树

在 M2 代码冻结后，通过 **Tideworn 正式多轮矩阵 + `-Pluciora.build.profiler=true`（Tracy CPU + RadRay `FrameAndPasses` GPU 时间戳 + JFR 分配采样）** 执行以下五项证伪实验，形成完整的量化体检报告：

| 体检编号 | 压测实验设计 | 核心证伪问题与量化观测指标 | 暴露瓶颈时的底座修正动作（先修底座，禁入 M3） |
| --- | --- | --- | --- |
| **Audit-1**<br>全链路置换净收益账本 | 同存档对比：`Mojang 原生 (Vanilla/Sodium)` vs `M1 RHI 透传` vs `M2 RDG 接管`（D3D12 & Vulkan） | RDG 接管世界绘制后，稳态（B-1）与流式飞行（B-2）的 Mean FPS、**1% Low FPS（P99 毛刺）**、主线程 CPU 时间与 Java 堆分配是净正向、持平还是亏损？耗时具体落在哪一段？ | 若 `M2` 明显慢于 `M1`，定位是 RDG 建图/屏障推导开销还是描述符集分配；若 `M1` 已慢于原生，回到 RHI 环形映射与提交层消除同步等待。 |
| **Audit-2**<br>合成多视角扩展斜率探针 | 在 Harness 基准开关下，令 M2 RDG 对同帧场景额外执行 $K = 1, 2, 4$ 遍空 PS 纯深度视锥剔除 + MDI 录制 + VS 深度光栅（零光照代码模拟未来多级阴影压力） | 测量 CPU 剔除与 MDI 录制耗时斜率 $\Delta T_{\text{CPU}}/\Delta K$ 及 GPU 顶点拉取斜率 $\Delta T_{\text{GPU}}/\Delta K$：当前“CPU 拼 MDI”能否在 $K=4$ 时将额外 CPU 压在 `< 0.3 ms` 内？ | **若 $\Delta T_{\text{CPU}}/\Delta K$ 斜率陡峭**：直接证伪“多 Pass CPU 拼 MDI”方案，必须在进入 M3 前将 Native 驻留表升级为 **GPU 常驻场景缓冲 + GPU Compute Culling (`DrawIndexedIndirectCount`)**。 |
| **Audit-3**<br>双源 `ByteAddressBuffer` 与标签分批对比 | 利用 `FrameAndPasses` GPU 计时对比：① `VanillaPacked` 两跳拉取（含 `CUTOUT` 未分桶背面开销）；② `SodiumCompact` 跨页 `g_TagPages[NonUniformResourceIndex]` vs 调大页尺寸按 `(Arena, TagPage)` 分批；③ 评估 `firstInstance` 子绘制头开销是否需要上收 RadRay 原生间接 `BaseVertex` 支持 | 检验双后端 GPU VS 耗时、L1/L2 Cache 命中与批次数量，验证跨页动态索引是否存在 Wavefront 分化惩罚，以及 `16B/quad` 带宽是否构成几何瓶颈。 | 按实测胜出者锁定 `TagHeap` 分页大小、分批策略及是否向 RadRay 上游提炼通用 RHI 能力（如 `DrawIndexedIndirectCount` / Bindless / 间接 `BaseVertex`）。 |
| **Audit-4**<br>复杂地图快轨覆盖率与 CPU 烤顶点占比 | 在 Tideworn 统计 `rigidQuads : particleQuads : fallbackQuads : opaqueDraws` 真实比例，并用 Tracy/JFR 采样主线程 `ModelPart.compile` 与实体提交的真实 CPU 占比 | 验证真实复杂建筑与实体场景下刚体快轨命中率是否符合预期，以及保留原版 `ModelPart.compile` CPU 写顶点究竟占整帧多少微秒。 | 若某类高频标准模型意外跌回 `VERTEX_SLICE` 则补齐准入；仅当 JFR/Tracy 证实 `ModelPart.compile` 构成显著主线程瓶颈时，才立项整批接管 `ModelFeatureRenderer` 免烤顶点。 |
| **Audit-5**<br>长时流式飞行显存水位与帧重叠度 | 45 秒高速飞行（~7.5 万区段构网 + Sodium `ArenaAggregator` 动态碎片整理拷贝）下的 Tracy CPU–GPU 时间线与显存/工作集曲线 | 检查主线程录制与 GPU 执行是否保持跨帧并行重叠（有无隐藏 Fence 阻塞），以及围栏轮转池、瞬态缓冲和 `TagHeap` 是否存在显存爬升或碎片尖峰。 | 调整围栏轮转槽位回收水位与暂存池大小类，消除帧中段隐式同步停顿。 |

### 解冻准入条件

**只有当 `M2-Audit` 五项体检全部完成并确认底座无结构性瓶颈（或已就地完成底座修正并复测达标）后**，方可正式立项进入下一阶段的现代可编程管线开发（M3 线性 HDR `SceneColor`、四层 `MaterialTable` + 伴生 PBR 着色、VS 双对角线解析 TBN、CSM 阴影与双阶段半透明；M4 `Projection` 描述符级抖动重定向、`VfxReactiveVariant` `R8 Reactive Mask` 与 TAA/超分闭环）。
