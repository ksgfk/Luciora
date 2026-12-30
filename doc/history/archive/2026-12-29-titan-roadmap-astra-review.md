> [!NOTE]
> **独立审查元信息**：由 OpenCode CLI（模型 `dogapi-openai/gpt-6.3-astra#xhigh`，只读 `--agent plan` 模式，会话 `ses_d3d8281b9ffeSClQHCOutvR3zq`）在 `f:\mc\Luciora`（`749fad7`）上完成。审查期间共执行 219 次源码读取、72 次全仓检索与 219 次只读数据核验（含锁定的 RadRay `1f98ddbc`、LuisaCompute `63e79e1a`、Minecraft 26.4.1 字节码、Sodium 0.9.4 着色器与 `benchmarks/` 原始 `flight.csv` / `audit.json`），工作区保持零改动。

# Luciora Titan 下一阶段推进建议：独立工程审查

## 总体结论

**我对这份推进建议的方向给予有条件通过，但不建议按原方案的根因判断、阶段顺序和验收标准直接开工。**

它正确识别了 Titan 当前面临的几类核心问题：旗舰路径不够稳定、首次使用的编译卡顿、CPU 提交成本、阴影 GPU 成本、临时资源占用，以及外部地形渲染器缺乏可靠的物理表面契约。

然而，实际代码和仓库内已有 benchmark 暴露出几个足以改变开发优先级的反例：

1. **D3D12 的百万级 DXIL 资源数组与 4096 个运行时描述符之间，没有被证明存在非法绑定。** RadRay 在这里生成的是 unbounded descriptor range。直接修改绑定 ABI 可能修错层。
2. **Metcalf City 的千次 Draw 高峰，现有数据明确指向有序透明地形批次碎片化。** D3D12 的 174 个高 Draw 样本中，没有一个记录到非零 `gpuRigidQuads`。将其归因于动态刚体 VSM 批次爆炸，缺乏数据支持。
3. **破坏方块裂纹不能通过简单放宽 Canvas 混合白名单解决。** 其原始混合为 `2 × Src × Dst`，当前 Deferred 路径的目标颜色、表面所有权和色彩空间均不满足直接重放条件。
4. **静态历史确实存在不必要的失效，但删除 `HistoryGuard` 会重新引入已经修复过的历史正确性问题。**
5. **当前 RadRay RDG 没有能够自动兑现该方案所预期的通用帧内资源生命周期别名机制。** 精简 `DisplayResolve` 值得提前做，其显存收益需要独立验证。
6. **D3D12 Root CBV、单 Dispatch SPD、时域阴影降噪，都比原方案描述的更接近独立的底层研发项目。** 不适合与当前最迫切的稳定性修复绑定。

我建议将下一阶段的主线修订为：

> **先建立可验证的正确性边界与性能归因能力 → 稳定旗舰路径 → 消除已证实的 CPU 冗余和提交碎片 → 优化主要 GPU 热点 → 建立统一时域与光照契约 → 扩展外部地形能力。**

D3D12 设备丢失问题同步独立调查，作为发布阻断项处理。

---

## 0. 审查范围与证据可信度

本次审查遵循仓库 `AGENTS.md`，全程只读。

核查范围包括：

- Luciora 当前 `749fad7` 修订。
- Java RenderPearl 接入、场景提取、地形接管、Shader 派生、资源生命周期及配置 UI。
- Native C ABI、Command Tape、VisibleScene、WorldRenderer、Titan 全流程。
- Luisa DSL Shader 及 DXIL/SPIR-V 编译和绑定路径。
- `dependencies.lock.json` 锁定的 RadRay `1f98ddbc`。
- 锁定的 LuisaCompute `63e79e1a`。本机 LuisaCompute 工作目录 HEAD 为 `4cc3b450`，因此涉及编译器行为的判断使用锁定提交核查，避免使用错误版本。
- Minecraft 26.4.1 的 `RenderPipelines` 字节码与 crumbling shader。
- Sodium `mc26.4-0.9.4-fabric` 的实际 shader 资源。
- 仓库内已有 benchmark 的 `flight.csv`、`result.json`、`audit.json`、`identity.json` 和客户端日志。

以下结论区分四种证据等级：

| 标记 | 含义 |
|---|---|
| **已证实** | 当前源码或已有原始记录能够直接证明 |
| **部分成立** | 问题存在，但根因、范围或解决办法需要修正 |
| **待验证** | 技术上合理，现有证据不足以确认 |
| **反证** | 与当前实现或已有数据存在实质性冲突 |

本次没有执行构建、游戏实测、GPU Capture 或代码修改。仓库中没有找到足以独立复核所述 GPU Capture、DRED 故障及所有视觉现象的完整原始附件。因此，下文关于这些现象的分析不会冒充已经复现。

---

# 一、事实与架构合规性核查

## 1.1 原建议的关键技术判断逐项裁决

| 原建议涉及的判断 | 裁决 | 独立审查结论 |
|---|---|---|
| Sodium 可以进入 Titan，但无法提供完整 Deferred Terrain | **已证实** | 当前确实允许 L1 外部地形与 Titan 同时存在 |
| 应暂时限制缺乏完整场景能力的 Titan 选择 | **赞成** | 应通过能力契约实施，并区分启动准入与运行期降级 |
| `0B` 会让 Titan 的太阳、阴影和后处理消失 | **部分成立** | 取决于实际执行路径；`0A` 本身也不保证完整 Deferred |
| 裂纹混合是 `0B` 的主要来源 | **待验证** | 混合确实不能直接接管，但已有日志主要显示 `compiling` |
| 只需支持乘法混合即可解决裂纹 | **反证** | 颜色域、目标内容、深度和表面所有权都需要额外处理 |
| `HistoryGuard` 造成静态缓存无意义失效 | **已证实** | 需要分类保留，不能整体移除 |
| Luisa DXIL 声明百万数组、实际只绑定 4096 导致 D3D12 非法访问 | **待验证** | 当前根签名使用 unbounded range，数量差异本身不能证明非法 |
| `_Global` 每次都创建独立 GPU 常量资源 | **反证** | 当前使用 RDG 动态 HostOnly 映射切片 |
| Root CBV 可以低成本直接替换 `_Global` | **反证** | 当前 `_Global` 是 Raw/Structured SRV，涉及编译器和绑定 ABI |
| Metcalf 卡顿主要来自首次刚体阴影编译 | **待验证** | 有懒加载 PSO，但现有 VSM 已提前获取动态程序 |
| 千次 Draw 主要来自动态刚体 VSM | **反证** | 现有原始数据明确显示透明地形 MDI 占绝大部分 |
| 动态 VSM 存在按批次膨胀的 RDG 成本 | **已证实** | 值得优化，但需要重新确定优先级与实际收益 |
| Visible Cluster Cache 命中仍消耗大量 CPU | **已证实** | 主视图缓存检查发生在部分 payload 已物化之后 |
| Heightmap 和静态 VSM 存在重复场景查询成本 | **部分成立** | 已有增量更新和缓存机制，优化应集中在查询、索引及失效粒度 |
| ShadowResolve 存在较高寄存器压力风险 | **已证实风险** | 具体 spill 数和性能占比仍需硬件分析 |
| ShadowResolve 当前相当于 1 spp | **反证** | PCSS 有 33–45 次 blocker 搜索及最多 16 次过滤迭代 |
| DisplayResolve 挂载大量调试资源 | **已证实** | 当前实际绑定 19 个资源 |
| 拆分 DisplayResolve 会自动释放大量帧内显存 | **反证** | 当前 RDG 资源池没有通用帧内生命周期复用能力 |
| Reactive 当前没有有效下游消费者 | **已证实** | 但删除会影响整个 MRT 与 Shader 派生契约 |
| 默认自动曝光会在洞穴中达到 +8 EV | **反证** | 当前默认 histogram 范围使目标曝光理论上限约为 +5.526 EV |
| 未配置的木材等方块都使用石材参数 | **反证** | Java 已存在按标签、类型和音效分类的材质默认规则 |
| 外部地形可通过通用 SPIR-V 改写获得完整 Titan 物理表面 | **高风险假设** | 必须要求正向语义证明或显式生产者契约 |

---

## 1.2 Sodium 与 Titan：问题确实存在，但需要重新定义问题

### 当前的真实接入关系

相关实现：

- `TerrainPlugin.java:62–64`
- `ExternalRhiProvider.java:10–23`
- `SodiumDrawBackendMixin.java:14–19`
- `native/src/world/world_pipeline_registry.cpp:55–67`
- `LucioraGpuDevice.java:350–377`

Sodium 被识别为外部地形所有者后，调用：

```java
TerrainGate.external("external terrain owner");
```

对应的 `ExternalRhiProvider` 不向 Luciora 提供驻留地形几何：

```java
public int capacity(LevelRenderer renderer) {
    return 0;
}

public void extract(LevelRenderer renderer, SceneFrameWriter writer) {
}
```

几何池、可见性和绘制顺序继续由外部生产者管理，RenderPearl 接收原始绘制。这完全符合当前仓库的架构原则。

问题在于 Titan 的注册描述：

```cpp
LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA,
kTitanPreferredStreams,
0u, // required_capabilities
```

`kTitanPreferredStreams` 包含材料、纯体素 AO、PBR Atlas、环境、时域历史、Resident 360 等要求，但 `required_capabilities` 为零。

Java 已经具备检查外部地形缺失能力并回退的机制，只是当前 Titan 根本没有声明强制缺失项。

已有日志也证明这一点：

`benchmarks/2026-12-27-audit-titan-tier1/1-sodium-titan-d3d12/client.log`

其中记录了：

- L1 外部地形；
- `capabilities=0x41`；
- Titan 的线性 Canvas 编译阶段；
- `0B ... terrain_solid compiling` 后进入 `0A`。

因此，这是一项真实的产品准入缺口。

### 我的建议：短期限制，长期分级

短期可以将：

```cpp
LUCIORA_CAP_RESIDENT_360_SCENE
```

设为正式 Titan 旗舰配置的最低场景能力，利用现有注册表和 Java 准入流程回退到 `luciora:vanilla`。

这个方案有三个优点：

- 不要求 C++ 识别 Sodium。
- 可以复用现有 ABI。
- 对未来出现的其他外部地形生产者一视同仁。

但我不建议立即把以下能力全部设为硬性要求：

- `EXACT_PRIMITIVE_MATERIAL`
- `PURE_VOXEL_AO`
- `ATLAS_MATERIAL_LUT`
- PBR Companion Atlas

这些能力分别影响材质质量、AO 质量和资产表现，应该保留独立降级机制。当前将 Resident 360 设为要求，主要是保证现阶段旗舰体验的**临时产品策略**，并不意味着未来所有 Titan 模式都必须拥有完整 360° 地形。

### 必须补上的运行期问题

`native/src/session/renderer.cpp:355–386` 明确禁止再次锁定 World Renderer：

```cpp
if (_worldLocked) {
    ...
    return false;
}
```

Java 同时执行：

```java
ExtractionProfile.freeze(locked);
```

而 L3 的最终成立发生在 `GpuWorldScene.epoch()`，并且运行期可能撤销。

`LevelMaterialsMixin.java:14–37` 已经处理了晚注册管线、运行期 veto 和资源重载引发的所有权变化。

这意味着：

**只修改 Titan 注册表中的 required capabilities，无法覆盖全部实际降级场景。**

正确状态机应当是：

```text
启动：
  请求的 Pipeline
      ↓
  设备能力 + 已知地形生产者能力预检
      ↓
  选择并锁定 Pipeline / Extraction Profile

进入世界或重载：
  验证本 Epoch 的实际地形能力
      ↓
  完整接管 / 当前锁定管线内安全降级

运行期丢失所有权：
  帧边界撤销 L3
      ↓
  重建必要的地形分配
      ↓
  保留原始绘制语义，暂停依赖缺失能力的路径
```

禁止在世界绘制过程中切换 Cluster SoA 和原版顶点布局，也不能尝试通过第二次 `LockWorldRenderer()` 进行恢复。

配置 UI 应明确区分：

- 用户保存的管线；
- 本次启动实际锁定的管线；
- 当前世界的接管等级；
- 当前帧实际使用的渲染路径；
- 降级原因及是否需要重启。

---

## 1.3 `0A`、Deferred、太阳消失之间的关系必须重新梳理

目前 `0A` 和 `0B` 是 Canvas 接管状态，不能直接作为完整 Titan 渲染成功与否的指标。

`native/src/world/titan_world_pipeline.cpp` 实际存在以下路径：

| 路径 | 触发条件 | 实际结果 |
|---|---|---|
| 未接管 Canvas | `!frame.HasClaimableCanvas()` | 原始/Managed 绘制图，LDR |
| `Titan.ForwardOrdered0A` | 原始排序无法安全进行 Deferred 拆分 | 保留顺序的线性 Forward |
| `Titan.Prelit0A` | 某些不透明绘制无法转为 Titan 表面 | 保留预光照颜色 |
| Titan Deferred | 可安全识别的 VisBuffer 或 Rigid GBuffer 表面 | Titan 材质、光照、阴影 |
| `Titan.Translucent` | 可安全拆分的有序透明部分 | 在 HDR 上合成透明内容 |

关键位置：

- `titan_world_pipeline.cpp:698–709`
- `737–760`
- `886–896`
- `1215–1245`
- `1464–1475`

太阳的实际生成位置则在：

`native/src/shader/titan_lighting_shaders.cpp:244–268`

其控制条件为：

```text
SurfaceValid == false
    且 depth <= 0
    且 Overworld
        → EvaluateCelestials()
```

如果没有有效 GBuffer 表面，但深度为正：

```cpp
result = preLit * ap.w + ap.xyz();
```

这条路径不会执行相同的天空生成逻辑。

因此，“太阳消失”的排查至少应包含：

1. Canvas 是否被拒绝。
2. `Titan.DeferredLighting` 是否实际执行。
3. 当前像素的 MainDepth 是否仍为天空深度。
4. GBuffer Surface Valid 是否正确。
5. 维度与相机介质是否正确。
6. 天空、云层、其他背景 Pass 是否修改了深度或覆盖顺序。
7. 环境 TLV、太阳方向及天气数据是否正确。

即使日志一直显示 `0A`，也不能排除上述问题。

### 对验收标准的修正

我反对将“任何情况下 100% 保持 0A”作为核心目标。

仓库现有 `ConflictProbe.java:294` 就明确期望某些外部混合管线触发 `0B`。这是架构安全性的回归测试。

正确验收标准应该是：

- 已支持、经过证明的旗舰场景预热后，`0A` 接管率达到 100%。
- 这些帧中实际进入完整 Deferred 的比例独立统计。
- 一切未经证明安全的外部绘制继续保留 veto 权。
- 所有降级都可以定位到原因，无隐式错误接管。

---

# 二、阶段划分与依赖顺序批判

## 2.1 最大的问题：CPU 卡顿的原始归因与 benchmark 不相符

我重新读取并计算了仓库内已有飞行原始 CSV。

### Metcalf City：最重要的反证

数据来源：

`benchmarks/2026-12-28-audit-titan-tier2-metcalf-city/`

以下取各后端第一轮 Titan 飞行结果：

| 指标 | D3D12 | Vulkan |
|---|---:|---:|
| 飞行采样数 | 3,817 | 3,783 |
| 平均 FPS | 127.19 | 126.07 |
| 1% Low | 10.70 | 8.90 |
| Frame P99 | 27.46 ms | 28.90 ms |
| 最长帧 | 1,730.71 ms | 2,558.05 ms |
| GPU 平均时间 | 2.39 ms | 2.00 ms |
| RDG 平均时间 | 6.52 ms | 6.64 ms |
| `drawCalls >= 1000` 样本 | 174 | 82 |
| 上述样本中 `gpuRigidQuads > 0` | **0** | **0** |
| 上述样本的 Draw 中位数 | 1,098.5 | 1,110 |
| 上述样本的 Terrain MDI 中位数 | 997 | 885.5 |
| 上述样本的 Translucent MDI 中位数 | **995** | **883.5** |

还有一个更直接的数据：

D3D12 这 174 个高 Draw 样本合计：

```text
Draw Calls        = 196,821
Terrain MDI       = 172,858
Translucent MDI   = 172,504
```

透明地形 MDI 占总 Draw 约 **87.6%**，占地形 MDI 约 **99.8%**。

这足以要求重新安排 Phase 1。

### 代码也与该现象一致

`native/src/world/world_renderer.cpp:882–920`：

```cpp
const bool split =
    batches.empty() ||
    (!world._bindless && batches.back().Arena != arena) ||
    batches.back().IndexArena != index ||
    batches.back().IndexStride != stride;
```

实现已经明确规定：

- 透明地形必须保持原始反向绘制顺序。
- Bindless 消除了顶点 Arena 造成的部分切换。
- Index Arena 或 Index Stride 变化仍然会切断批次。
- 禁止直接合并不相邻的透明批次。

随后：

- `world_renderer.cpp:1338–1340` 每个批次声明索引资源读取。
- `1440–1452` 按批次准备 IndexBufferView。
- `1786–1795` 逐批绑定 IndexBuffer 并发出 `DrawIndexedIndirect`。

这是真实存在的 CPU 与 RHI 批次成本来源。

**Phase 1 中应立即增加一个独立任务：有序透明地形 Index Arena 碎片化治理。**

优先调查：

1. 高频切换是由索引页交替，还是 16/32 位索引格式交替造成。
2. 是否可以在几何发布时将透明索引分配到更稳定的连续区域。
3. 是否可对当前有序序列生成统一的索引流，并保留原始 Draw 顺序。
4. 是否可以在 GPU 上重映射已有索引和 `FirstIndex`。
5. 是否可以使用受控的 Vertex Pulling 路径取消部分 IndexBuffer 切换。

先测量这些方案的复制成本、索引带宽、空间开销和透明重排频率。

**绝不能简单按照 Index Arena 全局排序透明绘制。** 当前透明地形还启用了深度写入，错误重排会直接改变水面、玻璃与其他透明体的遮挡关系。

### 但千次 Draw 依旧不足以解释最长卡顿

D3D12 最长 RDG 样本：

```text
sample 2879
rdgNs            = 1730.5244 ms
drawCalls        = 380
terrainMdi       = 367
translucentMdi   = 365
gpuRigidQuads    = 0
terrainPlanNs    = 0.8603 ms
terrainRecordNs  = 0.0494 ms
```

该轮共 65 个 `rdgNs > 20 ms` 的样本，只有 9 个记录到非零刚体 Quad。

D3D12 的最大 `enqueueNs` 出现在前两个采样位置，约为 1719.44 ms，说明存在较明显的跨线程等待或提交回压迹象。

这里需要特别强调统计口径。

`BenchmarkTelemetry.java:236` 已经直接注明：

```java
// Completion belongs to a retired sequence.
// Only compare totals over a window.
```

这些 GPU、RDG 和 Draw 统计来自退休的提交序列，可能与当前 Java 帧错位。

而：

```cpp
result.RdgNs = queueEnd - graphStart;
```

位于 `native/src/session/renderer.cpp:274–279`。

该时间含有建图、准备、录制直至 Queue Submit 完成的区间。不能将全部 `rdgNs` 直接归为 RDG Builder 开销。

当前数据可以证明：

- 高 Draw 主要集中于透明地形。
- 动态刚体不是这些高 Draw 样本的已知来源。
- 最长的秒级卡顿还有其他原因。

无法仅凭当前 CSV 证明具体是哪一次 Shader Compile、PSO Create 或锁等待造成了秒级冻结。

---

## 2.2 Tideworn：不能混用不同版本、不同时间的结果

12 月 28 日 Tideworn 的四轮 Titan `flight.csv` 中，`gpuRigidQuads` 全部为零。

第一轮 D3D12 仍然出现：

- 最长帧 1028.09 ms。
- 1% Low 约 8.92 FPS。
- 平均 RDG 11.74 ms。
- `publishWaitNs` 累计约 27.59 s。
- 当前采样线程的 Java 分配速率约 202 MiB/s。

这再次削弱了动态刚体 VSM 是普遍卡顿主因的判断。

更值得关注的是，12 月 29 日仓库已有另一组结果：

`benchmarks/2026-12-29-audit-titan-tier2-memcheck/`

| 指标 | D3D12 | Vulkan |
|---|---:|---:|
| 稳态 FPS | 259.57 | 353.05 |
| 稳态 1% Low | 205.36 | 240.87 |
| 稳态 GPU | 3.842 ms | 2.810 ms |
| 稳态 RDG | 0.923 ms | 0.771 ms |
| 飞行 FPS | 187.68 | 218.64 |
| 飞行 1% Low | 37.32 | 41.00 |
| 飞行 P99 | 14.91 ms | 13.69 ms |
| 飞行 GPU | 4.453 ms | 3.107 ms |
| 飞行 RDG | 2.908 ms | 2.615 ms |
| 飞行最长帧 | 218.56 ms | 132.23 ms |
| 飞行发布锁累计等待 | 19.11 s | 20.74 s |
| 飞行采样线程分配速率 | 233.45 MiB/s | 235.14 MiB/s |

两个日期的记录具有不同的 `rhiBuildId`，不能混合用来证明当前同一个二进制版本的行为。

另外，12 月 29 日 D3D12 最长帧记录为：

```text
frameNs      = 218.5621 ms
mainCpuNs    = 187.5 ms
extractNs    = 0.844 ms
enqueueNs    = 0.0233 ms
compileNs    = 0
```

这要求把 Java 主线程的其他执行区间也纳入调查，例如世界逻辑、资源更新、实体提取、JVM 编译、GC 和游戏运行时任务。

`BenchmarkCounters.java:161–166` 显示 `mainCpuNs` 和 `allocatedBytes` 是当前线程统计；不能将其直接换算成全 JVM 分配速率。

同理，Worker 累计 20 秒的锁等待，可以来自多个工作线程并发等待，不能直接认定主线程在 45 秒飞行里被阻塞了 20 秒。

### 关于 353 FPS 与 260 FPS 的表述

该差异约为：

- D3D12 FPS 比 Vulkan 低 **26.5%**。
- D3D12 帧时间比 Vulkan 高 **36.0%**。
- 稳态 GPU 差距约为 **1.03 ms**。

如果使用约数 `353 → 260`，对应 26.3% FPS 下降或 35.8% 帧时间增加。

这两个百分比不可混用。

同时，若某个 Capture 显示 6.68 ms 的 GPU 工作时间，其对应吞吐约为 150 FPS，需要先确认它与 260 FPS 实时跑图的分辨率、采集方式、调试开关、重放开销及工作负载是否一致。

否则不能利用两者进行直接的逐 Pass 性能预算分配。

---

## 2.3 内存诊断必须先分清 CPU Private 与 GPU Dedicated

本次从三个已有 `audit.json` 中提取了以下数据，单位 MiB：

| 场景 | 后端 | 进程 Private | GPU Dedicated | GPU Shared |
|---|---|---:|---:|---:|
| 12/28 Metcalf Titan | D3D12 | 41,948 | 2,085 | 194 |
| 12/28 Metcalf Titan | Vulkan | 41,323 | 2,067 | 150 |
| 12/28 Tideworn Titan | D3D12 | 54,860 | 1,667 | 194 |
| 12/28 Tideworn Titan | Vulkan | 55,868 | 1,880 | 213 |
| 12/29 Tideworn Memcheck | D3D12 | 7,339 | 1,604 | 194 |
| 12/29 Tideworn Memcheck | Vulkan | 7,735 | 1,745 | 158 |

这里可以明确得出：

1. 12 月 28 日确实存在严重的历史进程私有内存问题。
2. 12 月 29 日的复测记录已经显著降低。
3. 单凭现有数据无法支持 D3D12 一定比 Vulkan 多占用大量专用显存的推论。
4. 历史高内存现象不能直接归因于 GPU 资源镜像。

当前源码中：

- `frontend_resource_registry.cpp:207–226` 存在条件性的 `ShadowHost`。
- `buffer_pool.cpp` 存在 GPU Buffer Pool。
- RadRay RDG 存在独立临时资源池。
- Java 地形有独立的几何分页和 staging 分配。
- Luisa 有参数组、Shader Artifact 和 PSO 缓存。

这些属于不同的生命周期和存储层。

后续内存优化必须分别统计：

```text
Java heap / Direct memory
Native scratch / linear arena
CPU resource shadow
Staging / Upload / Dynamic arena
Persistent GPU resources
RDG transient resources
Descriptor heap / parameter set pools
Driver committed / dedicated / shared memory
```

否则很容易优化某个只有几十 MiB 的子系统，却把数十 GiB 的历史问题错误地纳入收益预测。

---

## 2.4 原阶段顺序的根本问题

建议将以下依赖关系重新排列：

| 工作项 | 调整建议 | 理由 |
|---|---|---|
| D3D12 Bindless 崩溃排查 | P0 独立并行 | 影响发布，但尚未证明解决方案 |
| 路径遥测、降级原因记录 | 提前至最开始 | 其余所有诊断的前提 |
| Canvas 已知变体预热 | Phase 0 | 已有日志直接证明 `compiling` veto |
| 裂纹接管 | Phase 0 独立验证 | 属于视觉正确性和语义问题 |
| 静态历史选择性保留 | Phase 0 后半段 | 依赖提交状态和脏数据连续性 |
| Shader/PSO 精确归因 | Phase 1 首项 | 必须区分首次出现、缓存缺失和运行期等待 |
| 有序透明地形批次治理 | 提升至 Phase 1 高优先级 | 存在直接原始数据支持 |
| CPU Cluster 延迟物化 | Phase 1 | 当前操作冗余已由源码证实 |
| Dynamic VSM Flatten | 有条件进入 Phase 1 | 真实问题，现有飞行数据优先级不足 |
| DisplayResolve 生产版本 | 提前至 Phase 1/2 | 风险可控、依赖清晰 |
| RDG 帧内显存复用 | 独立项目 | 需要 RadRay 层支持 |
| Root SRV/CBV | 后移、先实验 | 涉及多个编译和绑定层 |
| 时域历史基础契约 | 提前至 GPU 阴影改写之前 | 防止重复开发与错误历史 |
| 外部生产者契约设计 | 现在开始设计 | 防止后续渲染路径完全固化在 L3 |
| 外部生产者实际接管 | 最后独立推进 | 需要严格能力证明 |

---

# 三、深水区技术雷区与实现陷阱预警

## 3.1 D3D12 Bindless：目前不能把百万资源声明认定为崩溃根因

这是我对原方案最重要的底层异议之一。

### 实际编译链路

Titan 的 Luisa DSL 由：

`native/src/compiler/luisa_dsl_compile.cpp`

直接进入 Luisa 的 DXIL 或 SPIR-V 后端。

RenderPearl 原始/派生 Shader 的 D3D12 转译则经过：

`native/src/program/rhi_program.cpp:182`

调用：

```cpp
compiler::TranslateDxil(words)
```

两条编译链路需要分别排查。

修改 `spirv_dxil_translator.cpp` 不能自然修复 Luisa DSL 原生 DXIL 的 Bindless Resource Plan。

### 四层实际约束

锁定版本的 LuisaCompute：

- `src/backends/common/dxil/dxil_codegen/resource_plan.h:146`
- `.../function.cpp:328`

确实存在百万级资源数组声明。

Luciora：

`native/src/program/luisa_program.cpp:584–636`

```cpp
binding.Count = kMaxBindlessDescriptors;

binding.Flags =
    BindingFlag::PartiallyBound |
    BindingFlag::VariableCount;
```

其中：

```cpp
kMaxBindlessDescriptors = 4096
```

实际参数组申请容量为：

```cpp
bit_ceil(max(64, requiredCount))
```

上限 4096，并按 Frame Slot 复用。

RadRay：

`modules/gpu_impl/src/d3d12/d3d12_impl.cpp:1759–1769`

在处理 VariableCount 时实际生成：

```cpp
std::numeric_limits<UINT>::max()
```

作为根签名 descriptor range，并使用 volatile descriptors 标记。

因此需要区分：

| 层次 | 当前含义 |
|---|---|
| DXIL 资源元数据 | 资源数组的声明范围 |
| Root Signature | 无界描述符表范围 |
| Luciora Layout | 应用允许的最大逻辑数量 |
| Parameter Set | 当前实际分配的描述符数量 |
| GPU 可见 Heap | RadRay 维护的物理 Heap |

这些数字具有不同语义。

D3D12 允许 Shader 资源声明与更大的无界根签名范围匹配。实际访问仍然必须落在合法、已初始化且尚未被回收的描述符范围内。

参考：

- [Microsoft：Resource binding in HLSL](https://learn.microsoft.com/en-us/windows/win32/direct3d12/resource-binding-in-hlsl)
- [Microsoft：Hardware support](https://learn.microsoft.com/en-us/windows/win32/direct3d12/hardware-support)
- [Microsoft：Root Signature Version 1.1](https://learn.microsoft.com/en-us/windows/win32/direct3d12/root-signature-version-1-1)

### 真正需要验证的不变量

```text
0 <= shaderIndex
  < liveDescriptorCount
  <= allocatedDescriptorCount
  <= 4096
```

以及：

```text
tableBase + shaderIndex < physicalHeapCapacity
```

同时验证：

- Shader 所访问 Slot 的资源类型。
- Slot Table 与真实 Descriptor Index 的对应关系。
- Raw Buffer 的字节范围。
- 非一致索引访问所需的 NonUniform 语义。
- 描述符是否在 GPU 执行完成前被重写。
- Frame Slot 回收是否严格受完成 Fence 约束。
- Resource Binding Tier 的描述符初始化要求。
- Capture 工具是否正确处理无界表与动态描述符范围。

`world_renderer.cpp:596–658` 已经具备显式 Slot Table，D3D12 与 Vulkan 的 metadata 路径还有区别，这也是重点检查位置。

### 关于 ExecuteCommandLists 崩溃

D3D12 的 `ExecuteCommandLists()` 本身返回 `void`。

RadRay 在 `d3d12_impl.cpp:2611–2612` 附近执行提交后检查设备状态。设备丢失可能由更早的异步 GPU 工作触发。

因此，即使报错栈位于 Queue Submit，也不能据此确定发生错误的具体 Pass。

### 正确的 P0 调查矩阵

| 实验 | 目标 |
|---|---|
| 相同场景普通运行 | 判断是否存在真实设备丢失 |
| D3D12 Debug Layer | 验证 Root Signature、资源状态与提交 |
| GPU-Based Validation | 检测描述符访问与 GPU 端越界 |
| DRED Breadcrumbs / Page Fault | 定位最后执行区域和错误地址 |
| RenderDoc 捕获但不重放 | 区分 Capture 插入问题 |
| 独立重放 | 确认 Replay 特有故障 |
| 固定数组与固定 Layout 实验版本 | 验证无界布局是否参与故障 |
| 强制初始化未使用描述符 | 验证 Tier、非法索引和工具兼容性 |
| 禁用描述符池复用实验 | 验证描述符生命周期 |

如果固定数组实验确实消除故障，应继续缩小变量，确定是：

- Root Signature；
- DXIL Resource Metadata；
- 未初始化范围；
- 描述符重复使用；
- Capture 工具兼容性。

**不建议直接为每个 Parameter Set 分配一百万个描述符，也不建议在没有差分验证的情况下永久修改 LuisaCompute 的全局资源 ABI。**

---

## 3.2 Root CBV：不能通过改变一个 BindingKind 完成

相关实现：

- `native/src/pipeline/luisa_pass.cpp:91–114,158–205`
- `native/src/compiler/luisa_dsl_compile.cpp:291–369`
- `native/src/program/luisa_program.cpp:332–349,408–414`

当前 `_Global` 的实际布局：

| Shader 类型 | D3D12 `_Global` |
|---|---|
| Compute | Structured Buffer SRV |
| Raster | Raw Buffer SRV |
| SPIR-V | Raw Storage Buffer |

其中：

```cpp
out.GlobalIsRawBuffer =
    (kind == LuisaArtifactKind::Raster);
```

D3D12 `_Global` 位于 `t0, space0`，包含 Luisa 计算的值参数布局及附加 Trailer。

其 CPU 端内存来自动态 RDG 分配，随后：

```cpp
auto* mappedBase = ...GetMappedData();
globalDst = mappedBase + globalSlice.Offset;
```

因此存在两项独立问题：

1. `_Global` 是否应该走 Descriptor Table 或 Root Descriptor。
2. 参数数据应该位于 Host Visible 还是 Device Local 内存。

它们需要分别验证。

### 优先实验：Root SRV

RadRay 目前支持：

- Root CBV。
- Root SRV。
- Root UAV。

位置：

- `modules/gpu/src/types.cpp:201–204`
- `d3d12_impl.cpp:3571–3596`

对于当前单个 Raw/Structured Buffer 的 `_Global`，Root SRV 更接近既有 Shader 契约。

第一轮实验建议：

```text
保持 DXIL _Global 的资源类型
保持参数布局及 Trailer
保持数据驻留方式
仅改变符合条件的 D3D12 绑定位置
```

另外需要核实 RadRay Root Descriptor 的 Dynamic Offset 提交路径。当前 Luisa 的 `BindPreparedLuisa()` 主要使用不显式传入动态偏移的参数组绑定，不能只修改 Layout Placement 然后假定 GPUVA 一定被正确提交。

Root SRV 会失去部分描述符提供的范围信息，必须先证明生成的 Shader 访问边界和 Trailer 检查仍然正确。

### 真正的 Root CBV 要求

如果进一步确定 CBV 具有有效收益，至少需要同步处理：

- DXIL `_Global` 从 SRV 转换为 CBV 的 Codegen。
- CBuffer 的布局和读取指令。
- `t0` 与 `b0` 的寄存器冲突和已有 Push Constants。
- 256 字节 GPU 地址对齐。
- 单个常量缓冲区最大可访问范围。
- 每个 `_Global` 切片的 Offset、Stride 和 Padding。
- 64 DWORD Root Signature 成本预算。
- 每个 Root Descriptor 的 2 DWORD 成本。
- 编译 Artifact、反射和 Shader Cache 格式版本。
- Compute、Raster、不同 Shader Model 的兼容性。
- D3D12 与 Vulkan 的差异隔离。

另外，直接把 HostOnly 改成 DeviceLocal，会让现有的映射写入流程失去成立条件，需要新增合法的 staging/copy 或预构建上传机制，并建立正确的 RDG Transfer → Shader Read 依赖。

### 我的判定

Root CBV 可以保留为后续候选优化，但应先完成以下性能分解：

```text
PrepareLuisaBinding CPU 时间
Descriptor 分配与写入次数
Descriptor Table 绑定次数
_Global 每帧有效字节与对齐后字节
GPU 常量读取相关 Stall
Host Visible 与 Device Local 的实际差异
```

没有这些数据之前，不应承诺通过 Root CBV 追回 D3D12 与 Vulkan 的主要性能差距。

---

## 3.3 方块破坏裂纹：真正危险的是 Deferred Resolve 前的目标内容

我检查了 Minecraft 26.4.1 的 `RenderPipelines` 字节码和原始 `rendertype_crumbling.fsh`。

原版 Crumbling 是一个具体且严格的混合契约。

| 状态 | 原版行为 |
|---|---|
| Depth Compare | `GREATER_THAN_OR_EQUAL` |
| Depth Write | 关闭 |
| Depth Bias | `1.0 / 10.0` |
| RGB Src Factor | `DST_COLOR` |
| RGB Dst Factor | `SRC_COLOR` |
| Alpha Src Factor | `ONE` |
| Alpha Dst Factor | `ZERO` |
| Alpha Test | Shader 内存在 `< 0.1` discard |
| 其他行为 | Fog、对应透明模式等 |

由此得到 RGB 混合：

\[
C_{out}=C_sC_d+C_dC_s=2C_sC_d
\]

不能将它直接理解为普通 `Src × Dst`。

### 陷阱一：Gamma 域与 Linear HDR 域不等价

原始目的地是具有 Gamma 颜色语义的 `RGBA8_UNORM`。

设 \(E\) 为 sRGB 编码，\(D\) 为 sRGB 解码，原版近似行为应为：

\[
L_{out}=D\left(\operatorname{clamp}(2E(L_s)E(L_d))\right)
\]

直接在 Linear HDR 上执行：

\[
L_{out}=2L_sL_d
\]

两者不相等。

甚至“中性灰”裂纹值也会发生变化。

假设原版覆盖颜色为 `0.5`，Gamma 域中：

\[
2\times0.5\times C_d=C_d
\]

而解码后 `0.5` 约为 `0.214`，简单在线性域相乘会将目标颜色压到约 42.8%。

这会导致裂纹异常变暗。

### 陷阱二：Prelit 目标里没有底层 Deferred 地形颜色

`titan_world_pipeline.cpp:1225–1241` 创建的 `prelit0AColor` 初始值是：

```cpp
{0.0f, 0.0f, 0.0f, -1024.0f}
```

`titan_pipeline_shaders.cpp:804–810`：

```cpp
$if(c.w > -512.f) {
    preHdr0A.write(...);
    gbufferA.write(...zero...);
    gbufferB.write(...zero...);
    gbufferC.write(...zero...);
    velocity.write(...zero...);
}
```

如果裂纹被错误归入这一目标，在尚未进行 Deferred Lighting 的地形上执行乘法：

```text
裂纹颜色 × 空的目的地颜色 = 黑色
```

同时一旦覆盖 Alpha Sentinel，就可能把底层地形 GBuffer 与 Velocity 一并清空。

这是明确的架构级阻断条件。

### 陷阱三：普通混合绘制会改变 Deferred 分割边界

`LucioraPipeline.java:82–83`：

```java
alphaMode = blended ? 2 : cutout ? 1 : 0;
```

`titan_world_pipeline.cpp:95–97`：

```cpp
return node.AlphaMode == 2u ||
       node.Semantic == SemanticKind::Particle;
```

因此，直接放宽 Canvas 白名单后，裂纹通常还会作为透明边界影响 Deferred 拆分。若其后存在不透明地形，甚至可能触发整个 `ForwardOrdered0A`。

### 合理实现方案

建议仅对白名单内能够证明为原版破坏覆盖层的管线增加专门处理。

#### 路径 A：严格保持原版显示域语义

适用于证明后续操作顺序可以保持的情况。

- 保留裂纹原始采样、discard、深度、偏置和覆盖规则。
- 将其作为专用 Overlay 操作记录。
- 在具有正确目的地颜色的阶段执行。
- 只有证明与中间透明、雾、色调映射及其他操作可交换时，才允许移至 DisplayResolve 之后重放。

#### 路径 B：Titan 专用物理覆盖层

如果允许 Titan 对原版视觉语义进行明确、受控的重新定义：

- 在正确深度下生成裂纹 Mask 或覆盖参数。
- 不接管底层 Surface Ownership。
- 在不透明表面已经完成物理着色之后、相应透明绘制之前应用。
- 写入合理的 Reactive 信息。
- 保留原始覆盖与顺序约束。

这需要独立定义物理裂纹效果的视觉目标，并通过视觉回归确认。

#### 路径 C：无法证明时保留 `0B`

对资源包替换、自定义混合、未知 Shader 和未知排序，继续执行当前的保守回退。

**Phase 0 不应把支持通用乘法混合作为修复裂纹的方案。**

---

## 3.4 HistoryGuard：应该拆分为不同类型的历史管理

`native/src/world/titan_world_pipeline.cpp:668–696` 的 `HistoryGuard` 确实存在过度失效：

```cpp
if (!CullCommitted) Cull.InvalidateHistory();
if (!HmapCommitted) Heightmap.Invalidate();
if (!VsmCommitted) Vsm.InvalidateCache();
if (!AoCommitted) Ao.InvalidateHistory();
if (!VisibleCommitted) Pipeline.InvalidateVisibleClusterCache();
```

当出现非接管帧、Forward Ordered 路径、未构建某个子系统或建图失败时，对应缓存都可能失效。

不过，`InvalidateCache()` 不等于释放全部 GPU 资源。

例如：

`titan_vsm.cpp:409–419`

主要操作是将持久状态标记为无效、清除缓存标志并要求后续清理 Atlas。

### 应当区分四类历史

| 历史类型 | 临时 `0B` 后保留策略 |
|---|---|
| Prev Hi-Z | 默认失效，避免错误剔除 |
| CORTAO、未来 TAA 与时域阴影 | 默认失效，除非完整证明时间与运动连续 |
| 静态 VSM、Heightmap | 允许冻结并在后续验证后恢复 |
| Visible Cluster 与静态 Cluster 缓存 | 允许保留候选数据，重新验证资源身份和所有 Key |
| Exposure | 单独控制时间差、场景切换及恢复策略 |

### 当前代码已经具备的保护不能遗漏

`TitanVsm::Build()` 已经处理：

- Scene Epoch。
- Dirty Generation。
- 静态 360° 能力变化。
- Light Direction Quantization。
- Cascade 数量。
- Reanchor。
- Light-space Z Snap。
- Cutout Atlas 身份和写入版本。
- Atlas Filter、Mip 范围、各向异性和 Extended Color。

相关位置：

- `titan_vsm.cpp:703–720`
- `820–877`
- `1078–1094`
- `titan_shadow_shaders.cpp:300–359`

Heightmap 自身也存在滚动更新和局部脏区域机制：

`titan_heightmap.cpp:299–405`

### 最大陷阱：跳过一帧可能丢掉脏区段列表

`native/src/core/visible_scene.cpp:386–439` 在新的提交中会重新构建 Dirty Sections。

例如：

```text
提交 N：
  静态 VSM 成功构建
  dirtyGeneration = 100

提交 N+1：
  发生区段变化
  dirtyGeneration = 101
  Canvas 退回 0B
  VSM 未消费 DirtySections

提交 N+2：
  没有新的区段更新
  dirtyGeneration = 101
  DirtySections 已为空
```

如果忽略中间状态，下一帧可能直接复用已经过期的阴影页。

现有代码明确检查：

```cpp
dirtyGenDelta > 1u
```

以及：

```cpp
dirtyGenDelta == 1u &&
rawScene->DirtySections().empty()
```

这是专门保护上述场景的逻辑。

仓库已有回归用例：

- `native/tests/world_depth_test.cpp:3698`：0B/失败后的 Hi-Z 历史失效。
- `:5260+`：跳过 VSM 后的 Dirty Generation 丢失。
- `:11798+`：跳过 Heightmap 后的 Dirty Generation 丢失。

不能通过删除保护来换取缓存命中率。

### 我建议的两阶段实现

**第一阶段：只保留经过证明安全的冻结状态。**

要求：

- 正常完成的临时旁路；
- 相同世界、维度、Epoch 和资源所有权；
- 静态资源仍然有效；
- Dirty Generation 可连续解释；
- 继续执行所有现有资源与光照 Key 检查。

只要无法证明，走原有全量失效路径。

**第二阶段：建立有界 Dirty Journal。**

记录：

```text
Generation
Section identity / generation
Old bounds
New bounds
Change type
Affected material / atlas version
```

由 VSM、Heightmap 等消费者各自维护已消费推进位置。

Journal 溢出、代次断裂、资源不可验证时全量重建，不能静默跳过更新。

### 还有一个原建议容易忽略的生命周期问题

`titan_world_pipeline.cpp:1544–1576` 的 CommitState 当前发生在 `SetupGraph()` 成功返回之前。

此时只是成功构建了图，后面的：

- RDG Compile。
- Prepare。
- Command Recording。
- Queue Submit。

仍可能失败。

`TitanPostProcess::Build()` 甚至在建图过程中已经推进 `_hasHistory` 和 `_lastFrameTime`。

如果开始扩大跨帧静态状态保留范围，应同步建立：

```text
Pending State
    ↓
Graph Build / Prepare / Record
    ↓
Successful Queue Submission
    ↓
Commit
```

失败时统一 Rollback 或 Invalidate。

不要求每帧阻塞等待 GPU Fence；在同一队列顺序及资源生命周期已经证明的情况下，可以在成功提交后发布逻辑历史。

---

## 3.5 Dynamic VSM Flatten：技术方向正确，但原模型过于粗糙

当前动态 VSM：

`titan_vsm.cpp:1211–1238`

按刚体分批执行 `Titan.VsmMarkRigid`。

`titan_vsm.cpp:1679–1753`

每个动态子批次分别创建：

- `DynPairs`
- `DynIndirectArgs`
- 初始化上传
- `Titan.VsmCullDynamic`
- `Titan.VsmClampDynArgs`

此设计确实让 RDG 节点数量、资源数量和 Prepare 成本随子批次数量增长。

但需要纠正一个事实：

**目前动态阴影 Raster 已经是一个共享 Raster Pass，内部遍历多个 Entry。**

相关实现：

`titan_vsm.cpp:1796–1895`

其索引缓冲区已经共享 `frame.Scene->Indices()`，各批次仍然可能具有：

- 不同 Mesh Page。
- 不同 Vertex Slice。
- 不同 Instance Slice。
- Solid/Cutout PSO。
- Nearest/Linear Filter。
- 不同 Albedo 纹理及采样范围。
- 不同 Alpha Cutoff。

因此第一版 Flatten 最值得处理的是 Compute 阶段和临时资源，而非强行把所有 Raster 合成一个 Draw。

### 推荐数据布局

```cpp
struct DynamicShadowBatch {
    uint32_t instanceBase;
    uint32_t instanceCount;
    uint32_t pairBase;
    uint32_t pairCapacity;
    uint32_t argsIndex;
    uint32_t indexCount;
    uint32_t flags;
    float alphaCutoff;
};
```

逻辑上组织为：

```text
Instance Data
Batch Metadata
Dispatch Work Items
Shared Pair Buffer
Shared Indirect Args
```

流程：

```text
Batch Metadata Upload
        ↓
Batched MarkRigid
        ↓
统一 VSM Allocation
        ↓
Batched CullDynamic
        ↓
Batched Clamp / Finalize Args
        ↓
现有 Dynamic Raster Pass
```

工作项可以采用预生成的 64 实例 Dispatch Group 到 Batch 的映射，减少每线程查找 Batch 边界的开销。

### 必须保留的索引语义

`titan_shadow_shaders.cpp:1110–1139` 当前行为：

```cpp
pair.X = instIdx;
dynPairs.write(slot, pair);
```

Raster：

```cpp
auto pair = dynPairs.read(in.InstanceId);
auto base = pair.X * 192u;
```

这些索引使用的是当前子批次局部坐标。

Flatten 可以选择两种方案：

- 保持局部 `InstanceId`，通过 Pair Buffer Slice 和 Instance Buffer Slice 传入偏移。
- 采用统一全局 Buffer，在 Shader 中显式加入 `pairBase` 和 `instanceBase`。

不应同时在 `FirstInstance`、Buffer Slice 和 Shader 索引中增加相同的偏移。

建议第一版保留 `FirstInstance=0` 和局部 Pair 索引，降低 D3D12/Vulkan 之间实例语义差异带来的风险。

### 资源容量风险

当前：

```cpp
kTitanVsmMaxDynamicPages = 256
```

每对 Pair 为 16 字节。

按当前最坏情况保障设计：

\[
Bytes=N_{instances}\times256\times16
\]

即每个实例最多约 4 KiB Pair 预算。

| 动态实例数 | 最坏 Pair Buffer |
|---:|---:|
| 1,024 | 4 MiB |
| 10,000 | 39.1 MiB |
| 100,000 | 390.6 MiB |

已有实现专门限制每个子批次最多 1024 个实例，并利用 `MaxStorageBufferRange` 限制资源。

如果直接改成一个全局大 Buffer，可能反而造成：

- 峰值显存恶化；
- Vulkan Storage Buffer Range 超限；
- RDG Buffer Pool 向大尺寸 Bucket 扩张；
- 计算 Dispatch 维度超限；
- 间接参数 Offset 越界。

建议采用**有预算上限的分块 Flatten**，并保留 Pair Overflow 统计、原有容量保护和安全回退。

### 验收要求

与旧路径逐项比对：

- 各 Batch 的间接实例数；
- 动态页面请求集合；
- Pair 集合，允许原子追加顺序不同；
- Cutout 采样效果；
- 动态 Atlas 深度结果；
- 两个后端的最终阴影；
- 超过 1024 个实例和多个资源分块场景。

只有实际基准能够证明其 CPU 收益后，才继续推进 Raster 层面的 GPU-driven 合并。

---

## 3.6 可见 Cluster 缓存：值得立即进行，但要避免缓存错误层次的数据

当前 `ManagedTerrain` 在：

`native/src/world/world_renderer.cpp:957–1035`

已经进行：

- 遍历 Section Layer。
- 枚举 Face Bucket。
- 计算 Cluster 数。
- 分配 Args。
- 分配 Cluster Payload。
- 调用 `EmitTitanClustersForLayer()`。

而 Titan 主视图缓存验证位于：

`titan_world_pipeline.cpp:912–960`

这意味着，哪怕最终 `_visibleClusterBuffer` 命中，也已经消耗了一部分 CPU 打包和临时内存开销。

这是一个比较确定、可落地的优化点。

### 建议拆成三个阶段

```text
1. Selection / Identification
   收集有序 Section、Layer、Mask、Page Mapping 和计数

2. Cache Validation
   判断 GPU Cluster Buffer 是否仍然有效

3. Payload Materialization
   仅在缓存未命中或实际消费者需要时生成
   Cluster / Args / Header
```

当前 Cluster Payload 约 64 字节，Indirect Args 20 字节。必须分别识别消费者对它们的需求。

部分主视图 Deferred 缓存命中可以跳过物化，但以下路径仍可能需要原数据：

- 额外深度视图；
- Forward Ordered；
- `0B` Managed Terrain；
- 非接管的原始 Terrain Pass；
- 其他使用 CPU Args 的路径。

`world_renderer.cpp:1226–1241` 已经存在 `skipMainUpload` 与额外消费者的检查，应在现有语义基础上继续扩展。

### 缓存键的真正约束

当前 Key 已经包含：

- Epoch。
- Dirty Generation。
- 全可见状态。
- Page 顺序、Buffer 地址和容量。
- SectionId。
- Layer、Mask。
- Solid/Cutout Cluster 数。
- Extended Color。

建议进一步引入稳定的资源版本和局部依赖版本。

这里必须区分两个 ID：

- 场景 ABI 的 Resource ID：同一场景单调分配、容量不可变。
- `TerrainResidency` 的 Section ID：允许回收后重用。

`TerrainResidency.java:47–66` 已经明确使用 free list。

缓存仅使用 Section ID，存在同 Epoch 内 ID 被回收和重新分配的风险。需要结合区段代次、Section 内容版本或稳定资源身份。

### 另一个值得先修的疑点：Fade

当前主视图 Cache 要求：

```cpp
allFullyVisible
```

但检查 `titan_pipeline_shaders.cpp` 时，我发现 Forward Terrain 明确使用了 `Visibility`，Deferred VisBuffer/Resolve 对 Cluster Visibility 的消费则没有找到对应的明确逻辑。

应先确认：

1. 当前 Deferred 地形是否真的支持区段 Fade。
2. 若不支持，这是有意设计还是视觉缺陷。
3. 是否应使用 Dither Coverage、颜色混合或其他一致的 Fade 语义。
4. Fade 是否影响 Cutout、深度、Hi-Z 和阴影。

在这一点确定之前，不建议直接新增独立的 GPU Visibility Buffer；很可能会增加一次 GPU 查表，却没有解决真正的渲染问题。

另外，当前：

```cpp
metrics.terrain_upload_bytes +=
    _args.size_bytes() +
    _headers.size_bytes() +
    _titanClusters.size_bytes();
```

位于 `world_renderer.cpp:1103`。

该指标包含计划数据量，即使后续存在跳过上传的优化，也不能将其视为真实的 GPU Transfer Bytes。

建议首先拆分：

```text
plannedBytes
materializedBytes
uploadedBytes
cachedBytes
```

---

## 3.7 静态 VSM 与 Heightmap：共享空间索引方向合理，不能合并物理契约

这部分原建议有价值，但需要避免把两个不同查询问题合成同一个固定范围。

当前：

- VSM 使用 `CollectResidentAabb`。
- Heightmap 使用 `CollectResidentRects2D`。
- 两者共享 `VisibleScene` 的驻留区段来源。

VSM 最大 Cascade 半径为 288 m。

```cpp
kCascadeRadii{16, 48, 128, 288}
```

因此最外层覆盖光空间中约 576 m 的边长。

`titan_vsm.cpp:826–856` 实际上会对光空间体积的八个角进行转换，计算保守世界 AABB。

它还包含光方向和 Z 范围，不能简单替换为固定的世界坐标水平正方形。

Heightmap 则主要针对世界水平范围和高度信息，支持滚动更新。

### 推荐方案

在 `VisibleScene` 维护共享的增量空间索引：

- 区段空间 Bucket 或 Region Grid。
- Epoch 与 Region Version。
- 资源引用。
- Old/New Bounds 更新。
- 稳定区段代次。
- 空间范围内的脏数据记录。

在此之上保留两个查询接口：

```text
QueryResidentAabb(...)
QueryResidentRects2D(...)
```

进一步独立缓存：

```text
VSM 静态候选 Cluster
Heightmap 更新区域
主视图可见 Cluster
```

VSM 当前即使命中静态 Cluster，也仍要进行部分 Run 处理和 `EstimateClusterMaxPages()` 估计。应对该部分单独计时。

不应在没有测量的情况下直接改成全场景单一常驻 GPU Cluster 数组。该设计还需要解决资源迁移、碎片压缩、Bindless Slot 变更和删除同步。

---

## 3.8 ShadowResolve：确实是重要 GPU 优化候选，但需要仔细处理算法退化

### 当前 PCSS 的实际成本

`native/src/shader/titan_shadow_shaders.cpp:1863–1869`

每个接收像素的 PCSS 搜索中存在：

```cpp
ArrayFloat<12> sectorBestScore;
ArrayFloat<12> sectorPullRadius;
ArrayFloat2<12> sectorPullOffset;
ArrayFloat<12> sectorAltScore;
ArrayFloat<12> sectorAltRadius;
ArrayFloat2<12> sectorAltOffset;
ArrayUInt<12> sectorPrimaryHit;
```

逻辑数据量为：

\[
12\times(1+1+2+1+1+2+1)\times4=432\text{ Bytes}
\]

其中还存在动态索引读取。

这确实非常容易引起：

- 编译器寄存器分配压力。
- 无法完整 Scalar Replacement。
- Local Memory Spill。
- Occupancy 下降。
- Shader 指令量增长。

但 432 字节是源码逻辑数据量，不能直接换算成真实 spill 字节或实际寄存器个数。具体数字必须以目标硬件编译产物、ISA 和 Nsight/PIX 数据为准。

当前 PCSS 还包括：

- 33 个基础搜索 Tap。
- 最多 12 个补充 Pullback。
- 最多 16 个过滤迭代。
- Cascade 边界上的第二次条件采样。
- 静态与动态 Atlas 组合。
- Contact Shadow。
- Horizon Shadow。

现有 Shader 已经包含天空、无有效表面、深度无效以及无有效光源的基础提前退出：

`titan_shadow_shaders.cpp:2894–2904`

因此，单纯增加“天空不计算阴影”可能重复实现已有逻辑。

### 优化顺序建议

#### 第一步：减少同时存活的 PCSS 局部状态

优先考虑：

- 分阶段处理扇区候选。
- 缩短数组存活范围。
- 实验较少的候选保存量。
- 使用固定展开或小规模分块替代动态索引。
- 分离较低质量与高质量 Shader 变体。
- 对明确不需要 PCSS 的配置生成精简程序。

必须保留当前多层遮挡物、近远 Blocker、太阳锥角和光泄漏控制的视觉回归。

#### 第二步：改进确定性提前退出

例如：

- 无有效 PBR 表面 Tile。
- 无实际 Shadow Receiver 区域。
- 投影到屏幕的阴影半径极小。
- 已经能够证明最终可见度为零的情况。

但不能简单根据 Tile 中单个像素、一个深度样本或 Cascade 中心值，推断整个 Tile 都不会产生阴影。

#### 第三步：与时域阴影方案一起重新分配采样预算

如果目标是使用较少样本和跨帧重建，需要同时解决：

- 历史运动可靠度；
- 动态遮挡物；
- Depth/Normal 拒绝；
- 静态与动态 VSM 页变化；
- 光方向变化；
- Cascade 切换；
- 阴影半径变化；
- 植被与透明 Cutout 抖动。

当前使用：

```cpp
InterleavedGradientNoise(px)
```

这里的噪声主要由像素坐标生成。仅新增时域累积而不改变采样序列，不能获得预期的独立样本数增长。

### Contact Shadow 的优化也不能过于简化

现有实现：

`titan_shadow_shaders.cpp:2346–2406`

包含：

- 20 步射线。
- 最大约 0.55 m 的搜索距离。
- 表面朝向判断。
- 透视投影。
- 深度逆投影重建。
- 距离相关厚度。
- 掠射角自身平面相交排除。
- 屏幕边界淡出。

可以实验将：

```text
clip(t) = Projection × (origin + t × direction)
```

改写为：

```text
clipOrigin + t × clipDirection
```

减少每步矩阵计算。

但 `clip.w` 的透视除法、正反方向、屏幕边界、自遮挡和厚度规则必须保留。

若引入 Hi-Z 加速，还必须证明 Reverse-Z Min Pyramid 能够为该具体射线查询提供保守边界。现有剔除用 Hi-Z 未必可以直接用作屏幕空间射线穿越结构。

---

## 3.9 VSM MarkPages：可以做局部去重，但不能破坏位语义

`titan_shadow_shaders.cpp:398–508`

单个接收像素在一个 Cascade 上可能执行：

- 一个 Primary Page 原子 OR。
- 最多三个 Halo Page 原子 OR。
- 接近 Cascade 混合区域时，再次标记下一 Cascade。

理论上可能达到八次原子标记。

当前虚拟页数量最多 1024：

```cpp
kTitanVsmMaxVirtualPages = 1024
```

非常适合实验 Workgroup Shared Memory 的局部位集。

建议：

```text
Primary bitset：1024 bits
Halo bitset：1024 bits
```

合计 256 字节 Shared Memory。

执行：

```text
清零局部位集
    ↓
sync_block()
    ↓
每个线程写入本地请求
    ↓
sync_block()
    ↓
按非空位汇总到全局请求
```

需要注意：

- Primary 和 Halo 的优先级语义必须保留。
- Dynamic 请求位不能被覆盖。
- 不得将并发原子写与普通读混用。
- 边界线程即使没有有效像素，也必须参与 Workgroup Barrier。
- 低覆盖率场景需要评估额外同步与 Shared Atomics 是否抵消收益。

当前代码已经专门处理过 PageTable 并发读写问题，不能为了减少原子操作重新引入类似竞态。

---

## 3.10 SPD：真正的困难在跨 Workgroup 的内存可见性

我不建议将 Hi-Z、CORTAO Pyramid 和 Bloom 直接统一改写为单 Dispatch SPD。

原因有两类。

### 第一类：三种 Pyramid 的物理语义不同

#### Hi-Z

`titan_cull_shaders.cpp:507–537`

当前使用 Reverse-Z 的保守最小值归约。

奇数尺寸还显式处理额外的第三列、第三行和角落样本。

这不是普通的 2×2 平均降采样。

例如 `127×71`、`100×1` 场景中，遗漏边界像素可能导致错误遮挡剔除。

已有相关测试位于：

`native/tests/world_depth_test.cpp:2314–2317`

#### CORTAO

包含 Surflet 表示、深度及有效性等特殊归约语义。

不能无条件复用普通颜色 Pyramid 的 Filter。

#### Bloom

当前使用五级降采样和后续上采样。

即使实现单 Dispatch Downsample，仍然需要处理 Upsample、Filter Footprint 及相邻 Workgroup 的边界数据。

### 第二类：Luisa 后端需要具备正确的设备级同步能力

检查锁定 LuisaCompute 版本时，可以看到部分路径支持 `globally_coherent` 属性和 Workgroup Barrier。

但当前可见的：

- DXIL `wave.cpp` 中的 Thread Group Fence；
- SPIR-V 的 Workgroup 作用域 Barrier；

不足以证明一个通用 SPD 所需的跨 Workgroup 发布与获取语义已经成立。

例如：

```text
每组写入局部 Mip
    ↓
原子增加全局 Counter
    ↓
最后一个 Workgroup 读取所有其他组的结果
```

仅仅使用原子 Counter 并不能自动证明前面的纹理写入已经对最后一个 Workgroup 可见。

还需明确：

- 数据写入的 Release 语义。
- 最后消费组的 Acquire 语义。
- UAV/Image 的设备级可见性。
- Counter 的每次 Dispatch 重置。
- 多个 Frame Slot 和并行图执行时的资源隔离。
- Vulkan Memory Scope 与 Memory Semantics。
- D3D12 UAV 跨线程组一致性。
- 不依赖所有 Workgroup 同时驻留的调度假设。

### 我建议的中间方案

先做分段融合：

```text
Dispatch A：
  使用 Shared Memory 生成局部连续若干级 Mip

RDG 显式同步

Dispatch B：
  从上一阶段结果继续生成剩余 Mip
```

对奇数尺寸、跨 Tile Halo 无法在局部精确处理的层级，保留原有安全路径。

该方案可以减少大量单级 Pass 和依赖声明，同时规避跨 Workgroup 的复杂同步要求。

完整单 Dispatch SPD 只应在能够输出并验证两种后端的目标指令和内存语义后推进。

---

## 3.11 DisplayResolve 与显存：这个优化应该提前，但收益需要重新估算

当前：

`native/src/world/titan_post_process.cpp:284–308`

`Titan.DisplayResolve` 绑定了以下 19 个资源：

```text
HdrColor
Bloom
VisBuffer
TileMask
GBufferA
GBufferB
GBufferC
Velocity
SkyViewLut
TransmittanceLut
AerialPerspective
MainDepth
DirectShadowMask
HeightClipmap
Cortao
ExposureState
Histogram
VsmPageTable
VsmDirtyBitset
```

根据：

`titan_post_shaders.cpp:439–469`

常规无 DebugView 的最终显示路径主要需要：

- HDR Color；
- Bloom；
- Exposure State。

另有 16 个额外绑定，其中包含持久资源、Fallback 资源和真正的临时资源。

因此拆分为：

```text
Titan.DisplayResolve
Titan.DebugDisplayResolve
```

是合理且较低风险的优化。

收益可能包括：

- 资源依赖减少。
- Shader 体积减小。
- Descriptor 创建与绑定减少。
- 避免无用调试读取。
- 缩短逻辑资源生命周期。
- 减少部分 Debug 专用数据准备。

### 显存收益的限制

锁定 RadRay 的：

`modules/runtime/src/rdg.cpp:1561,1628–1650,3614–3637`

当前临时资源池主要通过资源描述及 `Used` 状态复用未被当前帧占用的资源。

我没有发现通用的：

```text
分析 RDG Resource 最后一次使用
    ↓
计算不重叠生命周期
    ↓
在同一帧复用物理资源或相同 Heap 范围
```

这一套自动存储别名机制。

所以拆分 DisplayResolve 后，生命周期图确实更合理，但未必马上降低物理显存峰值。

若继续做真正的帧内复用，应在 RadRay 层独立设计，包括：

- Resource First/Last Use。
- GPU Queue Happens-before 关系。
- Heap Memory Requirements。
- 对齐和兼容性。
- Aliasing Barrier。
- 新资源首次使用的完整覆盖或 Clear。
- Persistent、Imported、Readback 和跨帧资源排除。
- Vulkan Image Layout 与别名创建约束。
- 多 Frame Slot 生命周期。

Luciora 可以先完成生产和调试 Pass 分离，无需等待 RadRay 研发完成。

### 资源规模也应使用实际格式计算

以 2560×1440 为例：

| 资源 | 格式 | 单层理论大小 |
|---|---|---:|
| PreHdr0A | RGBA16_FLOAT | 28.13 MiB |
| HdrColor | RGBA16_FLOAT | 28.13 MiB |
| VisBuffer | R32_UINT | 14.06 MiB |
| GBufferA | RGBA8_UNORM | 14.06 MiB |
| GBufferB | RGBA16_UINT | 28.13 MiB |
| GBufferC | RGBA16_UINT | 28.13 MiB |
| Velocity | RG16_FLOAT | 14.06 MiB |
| Reactive | R8_UNORM | 3.52 MiB |
| DirectShadowMask | RG8_UNORM | 7.03 MiB |

此外，当前 VSM 静态 Atlas 为：

- 4096² D32：理论 64 MiB。
- 2048² D32：理论 16 MiB。

动态 Atlas 2048² D32：理论 16 MiB。

虚拟 PageTable 本身只有：

\[
1024\times4=4096\text{ Bytes}
\]

真正需要比较的是物理分配、池高水位、帧槽数量及是否持久化，不能把逻辑资源大小直接求和作为可兑现的显存节省。

### Reactive 是否立即删除？

我建议暂时保留。

当前 Reactive 确实被多个 Shader 写入，尚未发现完整的下游时域消费者，但它已经影响：

- RenderPearl 的派生 Shader。
- Canvas MRT 数量。
- Rigid GBuffer。
- Terrain VisResolve。
- Translucent Overlay。
- Native 的 Pipeline Key。

为了每个 1440p 资源理论 3.52 MiB 而立即拆除整个契约，随后又为 TAA 重建，工程收益不高。

可以先做独立实验版本比较其带宽成本，并在确定时域契约后再决定是否需要可裁剪变体。

---

# 四、遗漏项与盲区补充

## 4.1 首次编译、Shader Cache 和 PSO Cache 必须分别管理

当前 `TitanRigidGBuffer`：

`titan_rigid_gbuffer.cpp:153–166`

确实只有在见到相应 Entry 时才获取最多四种变体：

```text
Solid / Cutout
×
Nearest / Linear
```

但：

`titan_vsm.cpp:485–503`

已经在 `EnsurePrograms()` 中一次性获取了：

- MarkRigid。
- CullDynamic。
- DynamicSolid。
- DynamicCutoutNearest。
- DynamicCutoutLinear。

而 `titan_vsm.cpp:657–662` 表明，只要静态 360 VSM 激活，即使还没有刚体，也可能执行这些程序的获取。

因此“第一只刚体出现时才首次编译全部 VSM 动态 Shader”的判断与当前实现不符。

仍然可能发生卡顿的部分是：

- Graphics PSO 的首次创建；
- 未使用过的 Raster Key；
- 不同深度格式；
- Cutout 过滤变体；
- `0B` 的 Managed Forward Shader；
- RenderPearl 的普通与 Instanced 派生程序；
- 其他游戏及资源包材质。

`luisa_program.cpp:460–500` 的 Graphics Pipeline 创建与 `AcquireProgram()` 是不同阶段。

同时存在：

- Java `.luciora/shader-cache/v8`。
- Luisa `.lcsa` Artifact Cache。
- RadRay 运行时 Pipeline Cache。
- 驱动自身的 Shader/PSO Cache。

当前没有确认 RadRay 已具备项目所需的完整跨进程 PSO 持久化。

### 正确的预热目标

需要按照真实使用 Key 预热：

```text
Shader Variant
+ Vertex Layout
+ Render Target Formats
+ Depth Format
+ Blend State
+ Raster State
+ Filter Mode
+ Pipeline Layout
+ Backend
```

不能仅调用 `Acquire()` 就宣布预热完成。

已有 `ImmediatePipeline::Prewarm()` 也需要注意：

```cpp
if (!_compatible || !_library->IsRegistered(_material))
    return true;
```

返回成功并不总意味着已经真正创建目标 PSO。

预热应有明确的可观测结果：

```text
Artifact Ready
Native Program Ready
Pipeline Layout Ready
Graphics PSO Ready
```

后台编译还要避免与地形构建线程争抢共同线程池，以及资源重载后旧任务错误注册到新一代资源。

---

## 4.2 Java 地形发布与可见性缓存存在值得优先处理的结构性成本

`GpuWorldScene.java:269–299` 显示 Worker 在完成部分数据准备之后需要获取 Dispatcher Lock 检查合法性和发布。

`GpuWorldScene.java:408–428`：

```java
dispatcher.lock();
try {
    retire();
    for (Upload upload; (upload = waiting.poll()) != null; ) {
        ...
        upload(upload);
    }
    retire();
} finally {
    dispatcher.unlock();
}
```

当前 Drain 在同一把锁内消费整个可用队列。

`GpuWorldScene.java:530–545` 又在有效更新之后执行：

```java
invalidateVisibility();
```

与 `RenderSectionMixin.java:211–248` 的发布和 Reset 失效行为结合，可能造成大量可见列表重新生成。

### 建议优化

第一步增加以下统计：

- Worker 获取锁等待分布；
- Render Thread 获取锁等待；
- 每次锁持有时间；
- 每次 Drain 的任务数和字节数；
- 排队任务年龄；
- 真正影响当前可见列表的更新比例；
- 失效原因；
- Stale Upload 比例；
- 可见列表重建时间。

第二步将可分离的工作移出锁：

```text
锁内验证与资源预留
    ↓
锁外执行可安全分离的数据操作
    ↓
锁内再次验证并原子发布
```

但必须保持：

- Dispatcher 生命周期。
- `sectionNode` 身份。
- Slot Generation。
- Compile Generation。
- 当前 Geometry 和 Mesh 身份。
- World Epoch。
- 资源关闭及取消。
- Resort 与顶点重新发布的区别。

在证明所有权之前，不要把现有 GPU 上传和区段发布代码直接移动到 Worker。

可见性缓存也应区分：

```text
区段内容改变
区段可见成员改变
排序改变
顶点/索引页迁移
几何释放
透明 Resort
```

仅凭列表 Size 判断可见性有效依赖现有的外部失效钩子。若优化失效粒度，应保留 `SceneResources.VERIFY` 的全量对照能力。

---

## 4.3 曝光与洞穴问题需要从现有方程出发

当前：

`titan_post_process.cpp:17–19`

```cpp
kMinLogLum = -8.0f;
kMaxLogLum = 12.0f;
```

`titan_post_shaders.cpp:285–286`

```cpp
targetEv = clamp(
    -avgLog + log2(0.18f) + params.ManualExposureEv,
    params.MinEv,
    params.MaxEv);
```

默认：

```text
ManualExposureEv = 0
MinEv = -4
MaxEv = +8
```

因此默认情况下，即使有效平均亮度达到 Histogram 最小范围：

\[
EV_{\max}=8+\log_2(0.18)\approx5.526
\]

对应约 46 倍线性曝光。

所以“洞穴曝光过强”的现象完全可能成立，但默认自动曝光目标无法从上述方程直接达到 +8 EV。

直接修改 `MaxEv` 从 8 到 6，甚至可能在默认场景下完全没有作用。

### 更重要的洞穴亮度来源

`titan_lighting_shaders.cpp:401`

```cpp
ambientIrr = ... * (skyVis * 0.85f + 0.06f);
```

`:446`

```cpp
ambientSpec = ... * (skyVis * 0.9f + 0.1f);
```

即便 `skyVis == 0`，仍然存在非零天空环境项。

此外还有：

- 大气散射 AP；
- Block Light；
- Emissive；
- AO Multi-bounce；
- 天空镜面反射；
- 自动曝光；
- 材质参数；
- 最终 Tone Mapping。

我建议提供下列临时 AOV 及数值读回：

```text
Direct Diffuse
Direct Specular
Ambient Diffuse
Ambient Specular
Block Light
Emission
AP Transmittance
AP In-scattering
Sky Visibility
Histogram Average Log Luminance
Target EV
Adapted EV
```

测试场景应覆盖：

- 完全密闭无光洞穴；
- 单火把洞穴；
- 洞口逆光；
- 夜间室外；
- 日落；
- 雪地；
- 下界；
- 末地；
- 水下。

先确认各分量贡献，再决定处理环境光底值、曝光测光区域或大气散射。

---

## 4.4 材质问题：不要把缺少 JSON 规则等同于缺少正确材质

`MaterialDefaults.java:32–66` 已经提供实际分类，例如：

| 类型 | 当前默认 Roughness |
|---|---:|
| Leaves | 0.75 |
| Cross Plant | 0.8 |
| Metal | 0.35 |
| Glass | 0.1 |
| Amethyst | 0.2 |
| Wood | 0.7 |
| Cloth | 0.95 |
| Stone Fallback | 0.85 |

同时区分了叶片、风、SSS、流体、自发光和多种材质类型。

`MaterialTable.java` 会使用这些默认值构造材料表。

因此，若视觉上木头与石头表现接近，需要检查：

1. Block State 是否被正确归类。
2. 材质 ID 是否正确进入几何 Cold Data。
3. Material Table 是否使用了最新资源包版本。
4. Shader 是否触发了 Material ID 越界回退。
5. PBR Companion 是否覆盖了默认材质。
6. Roughness、F0、Metallic 的通道打包与读取。
7. 材质光照是否因环境镜面或曝光使差异被压缩。

`native/src/shader/titan_pipeline_shaders.cpp:526–593` 已包含 Material ID Clamp 和 PBR Companion 采样逻辑。

增加更多 `vanilla.json` 覆盖有价值，但应在完成上述链路验证之后进行。

---

## 4.5 时域基础设施应该提前设计

当前 Titan 已具备部分必要基础：

- Unjittered Projection。
- 当前与上一帧 View Rotation。
- Previous Camera Delta。
- Velocity Buffer。
- Reactive Buffer。
- CORTAO 时域历史。
- 刚体 Previous Transform。
- Reverse-Z 深度。

但这些还没有形成所有时域消费者都能依赖的统一契约。

### 问题一：Canvas 被拒绝时的 Jitter

`WorldScene.java:503–515` 在提取环境 TLV 之前调用 `device.canvas()`，计算请求的 Jitter。

而 `CanvasPolicy.finish()` 直到世界命令录制完成，才能最终确认是否能够接管。

如果 Canvas 被拒绝，`applyPatches()` 不会执行，投影矩阵保持原始状态。

这时必须防止：

```text
Environment 声明 Jitter 已经发生
实际投影没有应用 Jitter
```

未来 TAA、CORTAO 和其他时域算法都应使用最终实际生效的 Jitter。

建议将：

```text
RequestedJitter
AppliedJitter
```

明确区分，并与 Canvas Patch 成功状态一起确认。

### 问题二：Motion Vector 需要独立的有效性

`titan_pipeline_shaders.cpp:204–215`

Velocity 使用：

```text
currentUnjitteredUv - previousUnjitteredUv
```

`titan_ao_shaders.cpp:642–644`

历史采样：

```cpp
prevUv = curUv - vel + jitterUvDelta;
```

该约定需要在所有消费者中保持一致。

同时，速度为零至少有以下几种可能：

- 真实静止表面。
- 新出现对象。
- 缺失上一帧 Transform。
- Clip W 无效。
- Prelit0A 覆盖后清零。
- 外部地形无法提供运动。
- 历史被重置。

不能将零速度直接当作可靠运动。

应增加独立的运动有效性或历史可信度信息。

### 问题三：透明绘制后，Depth 与 Velocity 可能属于不同表面

当前 `Titan.Translucent` 在 HDR 上继续绘制，并可能写入 MainDepth。

但 Velocity 通常仍代表不透明表面。

现有 `titan_world_pipeline.cpp:1448–1462` 已经注意到部分 Debug AOV 需要不透明深度快照。

TAA 必须明确：

- 使用 Opaque Depth 还是 Final Depth。
- 透明物体是否提供运动。
- 水面折射区域如何拒绝历史。
- 粒子和透明玻璃如何写 Reactive。
- 天空如何根据相机旋转重投影。
- Hand、UI、View Model 是否单独合成。

### 问题四：曝光域与历史域

若历史保存 scene-linear HDR，需要定义 HDR 异常值、裁剪及数值范围。

若使用 Pre-exposure，需要存储上一帧曝光，并在历史重投影时进行曝光比例校正。

否则快速离开洞穴或切换昼夜时会出现明显的曝光拖影。

### 建议先定义统一时域协议

```text
Frame / View identity
World epoch
Applied jitter
Current / previous unjittered matrices
Current / previous camera position
Motion validity
History validity
Depth validity
Reactive / transparency confidence
Exposure scale
Resolution and viewport identity
```

CORTAO、未来 TAA 和 Shadow Denoise 都应该基于同一套定义，避免各自维护不一致的历史规则。

---

## 4.6 水面、植被与视觉升级需要提前考虑跨 Pass 一致性

### 水面

当前透明地形 Shader：

`titan_pipeline_shaders.cpp:870–905`

复用 `ShadeTerrainPixel()`。

`builtin_shader_common.cpp:144–165` 的逻辑会进行原始 Fog、背景颜色和 Visibility 混合，再在需要时解码到 Linear。

这说明当前透明地形还没有完整建立与 Deferred Lighting 一致的物理透明表面管线。

如果引入折射、吸收、SSR 等效果，至少需要：

- 不透明场景颜色快照；
- 不透明深度快照；
- 水面前后表面或厚度估计；
- 水下相机介质；
- 光照与雾仅应用一次；
- 有序透明的遮挡；
- Reactive 和历史拒绝；
- 场景颜色采样与目标写入之间的资源依赖。

不能在同一个普通 Raster Pass 中直接读写同一张 HDR Color，假定所有 API 下都具有合法、确定的 Feedback 行为。

### 植被风

如果加入顶点风动，必须同步影响：

- VisBuffer 顶点位置；
- Cutout 深度；
- Culling 的保守包围盒；
- GBuffer 重建位置；
- 当前与上一帧顶点位置；
- Shadow Caster 顶点位置；
- 静态阴影缓存失效或动态植被阴影策略。

尤其需要避免主视图树叶在动、静态 VSM 树影永久冻结，或主视图更新位置但 Velocity 仍由静态顶点计算。

这类功能需要从设计阶段考虑，不能只在最终 Vertex Shader 添加时间偏移。

---

## 4.7 Sodium、Voxy、Distant Horizons：安全边界必须写得更严格

这是整个长期计划中最容易违反仓库架构守则的一部分。

### Sodium 的真实数据与 Shader 契约比普通 Terrain 更复杂

本次检查了当前固定版本 Sodium JAR 中的：

```text
assets/sodium/shaders/include/chunk_vertex.glsl
assets/sodium/shaders/blocks/block_layer_opaque.vsh
assets/sodium/shaders/blocks/block_layer_opaque.fsh
```

其中包含：

- 压缩的位置表示。
- 20-bit 位置编码。
- UV 量化与偏移修正。
- Region 与 Draw ID。
- 区段 Fade。
- Vertex 阶段的 Lightmap 采样与乘法。
- 插值后的颜色。
- RGSS。
- 自定义 Fog。
- 云层及背景处理。
- 不同透明路径。

因此，“找到最终 Albedo Texture Sample，然后把光照乘法去掉”不能保证得到正确的物理表面。

例如，Vertex Shader 提前执行了：

\[
v_i=C_i L_i
\]

经过插值后：

\[
V=\sum_i w_i C_i L_i
\]

一般情况下：

\[
\sum_i w_i C_iL_i
\neq
\left(\sum_i w_i C_i\right)
\left(\sum_i w_i L_i\right)
\]

所以，Fragment Shader 中查到某个 Lightmap 值后执行除法，无法普遍恢复原始顶点颜色或纯 AO。

### Atlas Material LUT 也只能提供近似信息

`AtlasMaterialLut.java` 已经记录共享 Sprite 的情况。

一个 Sprite 可能对应多个：

- Block State。
- 材质类型。
- Tint。
- 朝向。
- 自定义模型。
- 资源包语义。

因此：

```text
Atlas UV → Material ID
```

不能自动等价于：

```text
Exact Primitive Material
```

这种近似可以作为可选能力使用，但不能伪装成精确材质流。

### 建议定义分层的外部表面契约

| 能力等级 | 可以安全提供的功能 |
|---|---|
| 原始绘制透传 | 维持原生产者绘制、深度、混合及顺序 |
| 已证明的线性颜色输出 | 在满足颜色域与目标契约时进入 HDR 合成 |
| 可靠深度与表面几何 | 部分屏幕空间效果、经过证明的 AP |
| 可靠未光照表面数据 | Titan 物理光照及受限阴影接收 |
| 可验证的可见几何重放 | 有限 Shadow Caster 能力 |
| 完整驻留、更新和资源契约 | 360° 阴影与完整场景级优化 |

具体能力应继续使用正交标志组合，不能将第三方模组名称写入 Native Shader、World Renderer 或 RDG 调度。

### SPIR-V 改写必须采用正向证明

至少需要证明：

- Vertex Position 的来源与投影语义。
- Vertex 到 Fragment 的数据流。
- 原始颜色和 AO 的来源。
- Lightmap、Fog 和色彩空间处理。
- Alpha Test 与 discard。
- 深度写入及 `FragDepth`。
- 导数依赖与采样 LOD。
- Side Effects、Storage 写入、Atomics。
- 输出数量和混合约束。
- 透明及 OIT 的完整行为。

任一关键语义无法证明，应保留原始程序。

### Voxy 与 Distant Horizons 还需要独立解决 LOD 问题

当前代码中没有发现已有的完整 Voxy/DH 专用契约实现，不能直接套用 Sodium 的结论。

远景地形生产者可能拥有独立的：

- 投影矩阵与深度范围；
- LOD 原点和坐标精度；
- 深度编码；
- 遮挡范围；
- 过渡带；
- 低分辨率缓冲；
- 远近景重叠及覆盖规则；
- 几何与材质生命周期。

一个保守方案可以从明确的远景颜色/深度合成能力开始。

如果要让其参与 Titan 物理光照、AO、时域或阴影，必须获得能够转换到世界空间的可靠深度和表面信息。

不能直接对两个独立投影产生的原始 Depth 做 `min/max` 后认定得到正确遮挡。

同样，外部渲染器只提供当前可见几何时，也不能凭空获得相机背后或视锥外的 Shadow Caster。

**这个功能的长期价值很高，但完整支持的前提是生产者能力契约足够丰富。不能通过侵入私有构网或伪造场景所有权来实现。**

---

# 五、最终修订版推进建议

下面是我建议真正用于后续开发的阶段划分。

其中数值门槛属于建议的工程验收目标，尚未通过新一轮实测验证。

---

## Phase 0：正确性、可诊断性与旗舰路径稳定化

优先级：**P0**

### 0.1 建立完整的路径遥测

首个开发任务。

目前 `WorldScene.java:209–215` 只在初始状态或 `0A/0B` 发生切换时输出日志，同一模式中原因发生变化可能不会被记录。

建议增加稳定的原因枚举：

```text
NO_COLOR_DEPTH_PAIR
INCOMPATIBLE_ATTACHMENT
UNSUPPORTED_BLEND
UNSUPPORTED_WRITE_MASK
MAIN_TEXTURE_HAZARD
DISCARDED_DRAW_GROUP
SHADER_COMPILING
SHADER_FAILED
PIPELINE_NOT_READY
MID_WORLD_SUBMIT
TILED_OIT
CAPABILITY_MISSING
UNSAFE_DEFERRED_ORDER
```

并且额外记录：

```text
Java Frame ID
World Epoch
Native Batch Sequence
Frame Slot
Requested / Locked Pipeline
Terrain Takeover Level
Canvas Result
Actual Native Rendering Path
Veto Reason
Pipeline / Shader Identity
```

统计每种状态的：

- 帧数；
- 连续持续时间；
- 首次发生位置；
- 最长持续区间；
- 转换次数。

正常发布版本只输出限频的状态变化和汇总，详细追踪通过 Harness 开启。

`LucioraDiagnostics` 目前使用 `System.getLogger`，不能假定它必然输出到 Minecraft 的 `latest.log`。

建议保持 `diagnostics` 零上层依赖，由客户端安装可选日志 Sink，将消息转交给 SLF4J，同时保留独立的 Harness 数据通道。

**验收标准：**

- 每个被拒绝的 Canvas 均有确定原因。
- Java Canvas 状态与 Native 实际图路径可以按提交序列关联。
- 日志可在游戏正常日志中查阅。
- 不产生逐 Draw 的常态字符串分配。
- 不修改 Scene ABI v12 的资源身份约束。

---

### 0.2 修复 Titan 产品准入及运行期降级

涉及：

```text
native/src/world/world_pipeline_registry.cpp
LucioraGpuDevice.java
GpuWorldScene.java
WorldScene.java
VideoSettingsMixin.java
SodiumConfigIntegration.java
```

执行：

1. 现阶段 Titan 旗舰配置声明最低 Resident 360 场景能力。
2. 已知外部生产者缺失能力时，通过现有锁定前流程回退。
3. 保存用户原始选择。
4. 明确展示实际运行管线与降级原因。
5. 每个 Epoch 校验实际能力。
6. 晚期撤销所有权时走已有帧边界恢复机制。
7. 当前锁定管线内部禁止依赖已撤销的能力继续优化。

**验收矩阵：**

| 场景 | 期望 |
|---|---|
| 纯原版 + 支持设备 | Titan 正常 L3 |
| 外部地形缺失最低能力 | 启动安全回退 `luciora:vanilla` |
| 缺少 Descriptor Indexing | 按现有设备能力逻辑回退 |
| 资源重载后能力变化 | 安全降级，不读取旧布局 |
| 运行期晚注册冲突 | 帧边界撤销接管 |
| 未知第三方地形 | 不依赖身份猜测和私有构网 |

---

### 0.3 消除已知 Canvas 编译导致的非必要 `0B`

当前 `LucioraPipeline.linear()`：

```java
derived = CompletableFuture.supplyAsync(prepared.canvas());
```

在第一次需要使用时才真正启动派生，并且：

```java
if (!derived.isDone()) {
    return 0;
}
```

这已经解释了已有日志中的 `compiling` veto。

建议：

- 在能够确认 Shader Source 和 RenderPipeline 状态的注册阶段，提前发起已知 Canvas 派生。
- 有预算地使用专门的编译执行器。
- 覆盖普通、Instanced、Zero-base 等实际变体。
- 在安全的 Renderer 所属线程执行 Native Material 注册。
- 对已知实际附件组合预热 PSO。
- 为资源重载引入编译 Generation。
- 丢弃已销毁 Pipeline 的迟到任务。
- 区分等待编译、永久不支持和编译失败。

保留 `CanvasPolicy.finish()` 的一次性 Patch 语义：

```text
全部合法且全部准备完成
    → 一次性更新 Pass、Draw、Capability、Projection

任一不满足
    → 保留原始 Tape
```

不要将 Compile Future 改成渲染线程强制 `join()`，否则可能将偶发 `0B` 替换成更明显的冻结。

**验收标准：**

- 已知旗舰测试预设预热后，连续 10,000 个符合接管条件的世界帧中 `SHADER_COMPILING` veto 为零。
- 资源重载不使用上一代 Pipeline Handle。
- 没有新增运行期阻塞等待。
- 已知非法混合仍触发 veto。
- 原有 Canvas 原子 Patch 回归保持成立。

---

### 0.4 单独处理 Mid-world Submit

`CommandTape.java:622–655` 当前行为：

```java
canvas.abort("mid-world submit");
canvas = null;
```

随后生成 `WorldContinuation`，恢复原场景和地形状态。

这是正确的安全措施。

第一次提交一旦真正进入 GPU 队列，后面的 Canvas 分析无法再回滚已经提交的原始绘制。

我的建议：

1. 记录每一次 mid-world submit 的调用原因。
2. 优先消除 Luciora 自身可以安全推迟的提交。
3. 保留外部生产者明确要求、Readback、Fence、资源可见性等强制提交。
4. 强制提交发生后，当前世界后续部分保持一致的降级语义。
5. 防止透明层在 continuation 中重复合成。
6. 不得把半个世界标记为完整可接管 Canvas。

已有：

`src/test/java/dev/luciora/client/renderpearl/MidWorldSubmitTest.java:55+`

直接验证了中途提交后不得继续线性 Patch。该用例应继续保留，并扩展到多次提交及资源释放场景。

---

### 0.5 裂纹专用语义与视觉验证

先增加可重复触发的 Harness 场景：

- 普通石块。
- 木材。
- 金属。
- 发光方块。
- 透明玻璃后的目标。
- 水下破坏。
- 夜间。
- 雾中。
- 多阶段裂纹。
- 资源包替换的裂纹 Shader。

记录每种情形：

```text
Canvas Result
Deferred Split
Depth
Surface Ownership
Underlying GBuffer
Velocity
Reactive
Final Output
```

只有在证明可保持原始语义或明确建立 Titan 专用物理效果之后，才开放相应接管。

**验收标准是无黑块、无地形表面丢失、无深度污染、无错误遮挡、无重复裂纹。**

不能以 `0A` 日志成功代替视觉正确性。

---

### 0.6 静态历史分类保留

第一版只做最保守的安全收益：

- 临时正常旁路允许冻结静态状态。
- Hi-Z 与 CORTAO 遇到不连续帧仍失效。
- 保留现有 Dirty Generation 保护。
- 静态 VSM 恢复时清除动态位并重新验证页映射。
- 资源、维度、所有权、Epoch 变化强制失效。
- 提交失败时禁止发布不完整历史。
- Exposure 使用独立的连续性策略。

新增场景至少包括：

```text
稳定 0A → 0B → 0A，无任何场景变化
稳定 0A → 0B，破坏方块 → 0A
稳定 0A → 连续 0B，多次区段增删 → 0A
稳定 0A → 资源包重载 → 0A
稳定 0A → 光照方向变化 → 0A
稳定 0A → 相机传送 → 0A
稳定 0A → 设备/资源失效 → 重建
```

恢复结果与强制全量重建参考路径进行对比。

---

### 0.D：独立 D3D12 正确性调查

与上述任务并行。

交付物包括：

- 可重复的故障场景。
- 实际根签名及 DXIL 资源表。
- 描述符存活和初始化检查。
- DRED 或验证层证据。
- 仅改变单个变量的差分实验。
- 经验证的最小修复。

在确认真实设备丢失已解决之前，D3D12 不应通过发布稳定性验收；这一调查不必阻塞其他后端和上层的可独立工作。

---

## Phase 1：CPU 提交、卡顿及场景数据效率

优先级：**P1，紧接 Phase 0**

### 1.1 完成精确的卡顿归因

建议在 Native 建立分段 CPU Timing：

```text
TapeDecode
WorldCapture
VisibleSceneApply
TerrainPlan
OpaqueClusterSelection
OpaqueClusterPacking
TranslucentBatchPlanning
VsmStaticQuery
VsmStaticPacking
HeightmapQuery
GraphSetup
RDGCompile
TransientAllocation
PrepareBindings
ShaderArtifactLoad
ShaderCompile
PSOCreate
CommandRecording
QueueSubmit
FenceWait
Present
```

编译和 PSO 事件额外记录：

```text
Program ID
Variant ID
Graphics Key
Backend
Artifact Cache Hit
Runtime Program Cache Hit
PSO Cache Hit
Elapsed Time
Submission Sequence
```

对超过 16.7、33、50、100 ms 的事件保留可回溯的区间记录。

尽量复用现有 Native Batch Telemetry 和命名 Pass 的聚合能力。当前 ABI 中相同名称的 RDG Pass 可能被汇总，需要增加实际调用次数等信息。

如需扩展 C ABI：

- 同步处理 Header、`struct_size`、FFM Layout 和 Native `static_assert`。
- 保持规定的状态码。
- Native 错误详情在发现位置记录。
- Harness 负责 benchmark 及报告生成。

### 1.2 针对实际命中的 Shader/PSO 做预热

优先覆盖：

- Titan VisBuffer 各 Cutout Filter。
- Rigid GBuffer 四个实际变体。
- Dynamic VSM Raster PSO。
- Static VSM Cutout。
- `Titan.Translucent`。
- `0B` 的 Managed Forward。
- RenderPearl 高频原始和线性变体。

分别测试：

1. 冷磁盘缓存。
2. 已有 Artifact Cache。
3. 同进程第二次进入世界。
4. 已有程序但首次创建对应 PSO。
5. 资源包重载。
6. 不同 GPU/Driver 的缓存兼容性。

目标是预热后已知组合不再在关键飞行区间同步编译。

### 1.3 优先处理有序透明地形 MDI 碎片

这项必须加入正式路线图。

具体顺序：

1. 新增 `IndexArenaSwitches`、`IndexStrideSwitches` 和连续批次长度直方图。
2. 统计原始透明顺序及每个批次覆盖的 Section 数。
3. 评估索引页分配策略。
4. 复用重复的 RDG 索引资源声明与解析。
5. 验证统一索引流或 GPU Remap 方案。
6. 在严格保持 Draw 顺序的条件下减少 IndexBuffer Bind 和 MDI 次数。

验证时必须比较原始与新路径的有效索引序列，而不仅是最终 Draw 数。

### 1.4 Visible Cluster 两阶段规划与延迟物化

落地：

- 选择信息和 Payload 分离。
- 缓存验证前移。
- 避免不必要的 Args、Header 和 Cluster 生成。
- 增加局部资源版本。
- 区分真实上传和计划上传。
- 按消费者条件生成 Extra Depth Replay 数据。
- 保持 Forward、0B 和额外视图完整。

稳态验收目标：

- 无变化且已完全可见的 Deferred 场景，主视图 Cluster Payload 重复打包趋近于零。
- GPU Cluster Buffer 命中时没有重复上传。
- 无相关变化的不可见区段更新不导致整个主视图缓存失效。
- 区段更新、释放和 ID 重用下与参考路径完全一致。

### 1.5 Java 发布锁与分配治理

根据 1.1 的测量结果依次处理：

- Drain 锁持有过长。
- 不影响可见列表的更新造成无意义失效。
- 不必要的临时对象和集合。
- 高频可见性列表重建。
- 资源释放与迟到任务。
- 透明 Resort 重复操作。

要求同时观察：

```text
主线程 CPU
Worker CPU
Publish Wait
Drain Wait / Hold
每秒分配量
驻留数量
实际等待上传队列长度
世界加载速度
```

不得通过延迟所有 Upload、减少实际可见内容或增加几何显示延迟来获得表面上的 FPS 改善。

### 1.6 共享空间索引与局部静态缓存

建立 `VisibleScene` 增量区域查询，分别服务 VSM 与 Heightmap，消除无意义全量遍历和全局 Dirty 导致的局部重建。

### 1.7 有条件执行 Dynamic VSM Flatten

建立专门压力场景：

| 场景 | 目的 |
|---|---|
| 无动态刚体 | 测量空路径 |
| 100 个实体 | 普通场景 |
| 1,000 个实体 | 高频提交 |
| 大量不同 Mesh | 几何分散 |
| 大量 Cutout 与不同纹理 | 材质分散 |
| 单 Batch 大量实例 | 容量分块 |
| 大量动态页面覆盖 | Pair 容量与溢出 |

以实测 CPU/RDG 增长曲线决定是否优先推进 Flatten。

不要再用 Metcalf 的上千 Draw 作为这项工作的直接收益证明。

---

## Phase 2：GPU 热点与带宽治理

优先级：**P1–P2**

按照风险与收益依次执行：

1. 拆分普通版与 Debug 版 DisplayResolve。
2. 增加真实 GPU Resource 与 Descriptor 统计。
3. 分解 ShadowResolve 的函数及实际 GPU 时间。
4. PCSS 局部状态和寄存器压力优化。
5. Contact Shadow 投影及确定性提前退出。
6. VSM MarkPages 局部位集去重。
7. 合理减少重复 Tile、Depth、GBuffer 及过渡资源访问。
8. 分段融合 Hi-Z、CORTAO 与 Bloom Pyramid。
9. 对 D3D12 `_Global` 运行 Root SRV、驻留和绑定差分实验。

所有大规模 Shader 修改都应至少同时评估：

- D3D12 与 Vulkan。
- GPU 时间。
- 寄存器使用。
- Spill 与 Local Memory。
- Occupancy。
- 实际显存峰值。
- 视觉误差。
- 运行时 Shader 编译耗时。

没有明确 A/B 收益的复杂方案不进入默认路径。

---

## Phase 3：统一时域、光照与材质质量

优先级：**P2**

建议执行顺序：

```text
统一 Motion / Jitter / History 有效性
        ↓
光照和曝光分项 AOV
        ↓
修正洞穴、夜间、介质与天空能量
        ↓
材质默认规则、PBR 数据验证
        ↓
Shadow Temporal Reconstruction
        ↓
TAA / Reactive / Disocclusion
        ↓
水面、透明、风动及动态表面扩展
```

时域基础协议应在 Phase 2 阴影算法大改之前完成设计，避免先写一套阴影历史、随后又为了 TAA 改写。

---

## Phase 4：外部地形物理表面接入

优先级：**长期独立主线**

建议分为：

### 4A：原始绘制与可证明的颜色契约

- 保留几何所有权。
- 保留可见性和原始批次。
- 正确处理颜色域、雾、背景与后处理。
- 无法证明安全时完整透传。

### 4B：深度与表面能力

- 可转换的深度。
- 正确 Projection。
- World Position。
- Surface Normal。
- 可靠的 Motion / History Validity。
- 可独立验证的 AP 和屏幕空间效果。

### 4C：物理材料与光照

- 明确的未光照 Albedo。
- 独立 AO。
- 材质置信度。
- Lightmap 语义。
- Alpha Test。
- 可靠的 Surface Ownership。
- 可接受的 Shadow Receiver 行为。

### 4D：几何重放与完整阴影能力

仅在生产者明确提供必要的几何、资源生命周期、更新范围和可见性以外的驻留数据时启用。

外部源缺失相应能力时，继续使用较低能力等级。

---

# 六、建议采用的统一验收体系

## 6.1 正确性验收

以下应成为不可放宽的发布门槛：

| 项目 | 验收条件 |
|---|---|
| C ABI | 无非法资源 ID、越界或失效资源访问 |
| GPU API | 无新增 Validation Error、Device Lost |
| Canvas | 不产生部分 Patch、错误 Projection 或重复合成 |
| 外部绘制 | 未证明可修改的命令完全保留语义 |
| History | 传送、维度切换、区段移除、0B 恢复无旧阴影残留 |
| 透明 | 不破坏原始排序与深度关系 |
| 资源重载 | 不复用旧 Shader、纹理和几何句柄 |
| 动态阴影 | 不因 Pair 容量或批次拆分丢失实例 |
| 双后端 | D3D12/Vulkan 均满足各自能力边界 |

已有 Native 测试、CanvasPolicyTest、MidWorldSubmitTest 与 ConflictProbe 应作为基础回归继续保留。

---

## 6.2 性能验收

建议重新建立当前代码版本的基线。

遵守仓库要求，使用同一存档原地运行，使用相同天气、时间、相机和飞行预设，禁止复制地图制造另一套测试世界。

建议每个 Test Case：

- 独立记录冷启动。
- 预热后至少重复五轮。
- 同时报告中位数、最差结果和波动区间。
- 分别报告 Steady 与 Flight。
- 单独记录首次出现实体和首次出现材质。
- 禁用无关调试 Probe。
- 记录完整构建身份、GPU、驱动、后端和设置。

建议的 Phase 1 初步目标：

| 指标 | 建议目标 |
|---|---|
| 已知组合运行期同步编译 | 预热后为零 |
| 已支持旗舰场景 Canvas 编译回退 | 预热后为零 |
| 大于 100 ms 的渲染器自身卡顿 | 消除或逐项给出可复现解释 |
| Flight RDG P99 | 相较同版本基线降低至少 30% |
| 高透明批次场景 MDI | 在保持排序前提下显著降低 |
| Java 高频分配量 | 相较同版本基线降低至少 30% |
| 静止场景重复 Cluster 物化 | 无变化时接近零 |
| Worker Publish 等待 | 明显下降，同时世界加载速度不退化 |
| 1% Low | 重复测试稳定改善 |
| 稳态 GPU 时间 | CPU 优化不得带来显著退化 |

其中最重要的是验收收益与根因具有明确的对应关系。

例如：

- 预热优化必须消除对应 PSO Create 峰值。
- Cluster Cache 优化必须减少实际打包和上传。
- 透明批次优化必须减少 IndexArena 切换。
- VSM Flatten 必须减少对应 RDG 节点和临时分配。
- 显存优化必须降低可观测的物理分配高水位。

不能只凭平均 FPS 上升认定所有目标已经完成。

---

# 七、最终优先级与下一批开发任务

如果现在就要安排下一批开发，我会按以下顺序拆分独立提交：

| 顺序 | 工作内容 | 优先级 |
|---:|---|---|
| 1 | Canvas 原因枚举、实际 Native Path 与提交序列关联 | P0 |
| 2 | Titan 最低能力准入、UI 状态与 Epoch 降级 | P0 |
| 3 | 已知 Canvas Shader 与真实 PSO 非阻塞预热 | P0 |
| 4 | D3D12 DRED、GBV、Bindless 生命周期差分调查 | P0 并行 |
| 5 | Mid-world Submit 原因治理与回归 | P0 |
| 6 | 静态历史选择性冻结、失败回滚与脏数据保护 | P0 |
| 7 | 破坏裂纹专用 Overlay 语义及视觉验证 | P0 |
| 8 | CPU/RDG/Shader/PSO 分段计时 | P1 |
| 9 | 有序透明地形 Index Arena 碎片化治理 | P1 |
| 10 | Visible Cluster 延迟物化与真实上传统计 | P1 |
| 11 | Java 地形发布锁、分配与可见性失效优化 | P1 |
| 12 | 静态 VSM、Heightmap 增量空间索引 | P1 |
| 13 | DisplayResolve 生产与调试版本拆分 | P1 |
| 14 | 动态 VSM 专项压力测试与条件性 Flatten | P1–P2 |
| 15 | ShadowResolve、MarkPages 与分段 Pyramid 优化 | P2 |
| 16 | Root SRV、Root CBV 与 RDG 帧内复用独立实验 | P2–P3 |
| 17 | 统一时域、光照、材质、水面与风动 | P2–P3 |
| 18 | 外部地形物理能力逐级开放 | 长期 |

---

## 最终评语

原建议最值得保留的部分，是继续把纯原版作为拥有完整场景、几何、材质和历史控制权的旗舰路径，同时坚持外部渲染器拥有自己的几何池、可见性与提交语义。

当前最需要纠正的，是在证据不足时过早指定底层根因，并据此安排高成本架构改造。

尤其是这四件事：

- **不要在尚未取得 DRED 和绑定差分证据时重写 Luisa Bindless ABI。**
- **不要为了维持 0A 破坏 Canvas 的安全否决机制。**
- **不要把 Metcalf 的千次透明地形 MDI 误诊为千个动态 VSM 刚体批次。**
- **不要把逻辑资源生命周期缩短直接计入已经兑现的物理显存节省。**

我认为目前最具有确定性投资回报的工作，是 Canvas 预热与稳定性、精确提交归因、有序透明地形批次治理、Cluster 延迟物化，以及 Java 地形发布路径的优化。

完成这些之后，Titan 才具备一个足够稳定、数据可信、能够量化 GPU 算法收益的开发基线。届时再投入 PCSS 重构、时域重建、底层绑定优化和外部物理表面接入，整体返工风险会低得多。

**本次审查没有修改仓库中的任何文件。最终 `git status --short` 仍为空。**
