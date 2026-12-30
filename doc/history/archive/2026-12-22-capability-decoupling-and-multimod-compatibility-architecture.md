# 分层能力解耦、纯原版激进主攻与多模组零信任兼容架构设计记录

- **制定日期**：2026-12-22
- **代码基线**：Luciora `043affa`（场景契约 ABI v10 + LuisaCompute 着色器栈 GPU ABI 74）
- **文档性质**：基于 [M2 架构体检](2026-12-22-rhi-reintegration-and-m2-architecture-audit.md)、三轮地形单变量归因（[性能归因](2026-12-22-m2-performance-attribution.md) / [分层隔离](2026-12-22-m2-terrain-isolation.md) / [分批顺序](2026-12-22-m2-terrain-order.md)）及 Luisa 着色器栈落地后的全局技术路线重审与架构收敛快照。**本文记录长期设计守则与架构契约决策，归档时尚未实施对应代码重构。**

---

## 目录

1. [长期架构设计守则（一切后续设计与实现必须遵守）](#1-长期架构设计守则一切后续设计与实现必须遵守)
2. [路线重审动因：当前“原版与 Sodium 强行双源对称”的两端症结](#2-路线重审动因当前原版与-sodium-强行双源对称的两端症结)
3. [上下层正交解耦契约：原子能力位掩码（`LUCIORA_CAP_*`）与组合档案](#3-上下层正交解耦契约原子能力位掩码luciora_cap_与组合档案)
4. [双轨差异化策略：纯原版激进主攻与外部渲染器成果复用](#4-双轨差异化策略纯原版激进主攻与外部渲染器成果复用)
5. [多模组非传递冲突防御体系：零信任门禁、`Tier 0A/0B` 边界与 `L1–L3` 三级可逆接管](#5-多模组非传递冲突防御体系零信任门禁tier-0a0b-边界与-l1l3-三级可逆接管)
6. [三期演进路线图与优先级校准](#6-三期演进路线图与优先级校准)

---

## 1. 长期架构设计守则（一切后续设计与实现必须遵守）

以下四条守则是 Luciora 处理性能上限、第三方模组生态与上下层边界的最高准则，后续所有阶段计划、ABI 演进与渲染管线设计均不得违背：

1. **守则一（纯原版旗舰路径自由度）**：
   **纯原版是 Luciora 的旗舰路径，拥有最大的优化自由度。** 在无外部地形/渲染替换模组介入的纯原版环境（含常规方块/世界生成模组及标准构网前端 FRAPI）下，Luciora 可深度接管几何驻留、分桶剔除与 GPU 驱动流水线，最大化压榨硬件上限，使纯原版玩家无需叠装外部渲染优化模组。
2. **守则二（外部所有权尊重与成果复用）**：
   **外部渲染器享有其自身的数据所有权，Luciora 尽可能复用其成果。** 当检测到 Sodium 等接管构网、显存池与批次调度的外部渲染器时，绝不侵入其私有构网字节码争抢数据所有权，亦不在其已缓存好的可见性与间接绘制批次之上推倒重算，而是直接借力复用其现成成果。
3. **守则三（数据能力解耦，零模组身份依赖）**：
   **下层渲染引擎依赖数据能力和契约，避免依赖具体模组身份。** Native RDG 与着色器层严禁针对特定第三方模组名称编写分支逻辑；下层仅检验输入携带的正交原子数据能力位并按契约渲染。
4. **守则四（可证安全方可接管 · 保底零改写准则）**：
   **整套架构必须一等支持这样一种状态：“我们知道这段绘制必须执行，但我们无法证明自己能够安全地修改它。”**
   在此状态下，系统**必须完整保留该绘制原有的语义与行为，并主动放弃一切依赖相关假设的优化或画布改写**。能够明确知道自己什么时候**不应接管**，是这套兼容架构真正成熟的标志。

---

## 2. 路线重审动因：当前“原版与 Sodium 强行双源对称”的两端症结

在 M0 → M2 阶段，工程曾将原版（`VANILLA_PACKED`）与 Sodium 0.9.4（`SODIUM_COMPACT`）置于强行对称的地位：两端均采集逐面细标签送入同一套 C++ [`WorldRenderer` / `ManagedTerrain`](../../../native/rhi/src/world/world_renderer.cpp) 每帧在 CPU 上重拼 MDI，并以“接管后吞吐不低于透传”作为解冻 M3 的统一门槛。

经实测复盘，这种强行对称同时违背了守则一、二、三，在两端造成了方向相反的结构性代价：

### 2.1 纯原版端：过度保守，未兑现旗舰主场上限
- 仅凭 [`ManagedLayersMixin`](../../../src/client/java/dev/luciora/client/mixin/terrain/ManagedLayersMixin.java) 省去已接管 `SOLID` / `CUTOUT` 层的原版绘制组重复构造，RTX 4080 上 Vanilla 飞行帧率已从原生 `420.3 FPS` 提升至 **`685–698 FPS`（+66%）**，证实旗舰路径潜力巨大。
- 但受对称旁路模型束缚，纯原版仍留有显著包袱：① 主线程每帧仍有 `~735–745 KB` 分配（`extractSectionDrawGroups` 占主导），主线程 CPU 比 Sodium 高约 `0.5 ms`；② `CUTOUT` 未做 7 朝向分桶（多约 45% 背面 VS），`TRANSLUCENT` 未收编；③ Native 仅收到主视锥可见集，缺少 **360° GPU 常驻几何场**（`Audit-2` 实测 4 遍空片元深度已占 GPU `2.50–4.19 ms`，且存在视锥外太阳阴影漏影隐患）；④ 刚体模型仍在 CPU 空跑 `ModelPart.compile` 写顶点。

### 2.2 Sodium 端：过度侵入私有构网器，且陷入“双倍准备 + 洗牌破序”悖论
- **违背外部所有权（15 个构网内部 Mixin）**：为在 Sodium 私有 20B 顶点外外挂 `16B/quad` 标签并剥离方向暗化，挂载了 15 个深入构网器、平滑光照、流体切分与半透明 BSP 的 Mixin——既对 Sodium 内部重构极度脆弱，又主动与同样注入构网器的第三方模组制造了字节码冲突面。
- **违背成果复用（重算与破序亏损）**：Sodium 已按相机曼哈顿距离由近及远排好 `RenderRegion` 并跨帧缓存好 `VKIndirectDrawBatch`（M1 透传在 RTX 4080 上飞行达 `843.5 FPS`）。M2 丢弃其现成批次，在 C++ `ManagedTerrain` 每帧重扫 4,000+ 区段并按跨 Region 混分的 `(GeometryArena, TagPage)` 洗牌合批——**洗牌打乱了 Early-Z 遮挡顺序（GPU 耗时增加 `450–600 µs`），强行保序则使批次数从 `~96` 暴增至 `870–4,452`（CPU 录制翻倍）**。用这一结构性“旁路兼容税”冻结主干 M3 演进属于主次倒置。

---

## 3. 上下层正交解耦契约：原子能力位掩码（`LUCIORA_CAP_*`）与组合档案

渲染能力在真实场景中并非一维线性递增关系（例如：刚体实体拥有常驻网格、精确材质与运动历史，却没有纯净体素 AO；被资源包替换了片元颜色的地形失去了主视图 Shader 替换权，但顶点坐标依然已知；外部地形拥有图集材质 LUT，却未必附带 `_n/_s` 伴生贴图或 360° 常驻几何）。

因此，**底层 C ABI（`bridge.h` / `gpu.h`）与 Java/C++ 运行时彻底废除顺序阶梯耦合，统一采用相互正交的独立原子能力位（`LUCIORA_CAP_*`）**；每个 RDG Pass 与着色器仅检查自身所需的原子位掩码：

### 3.1 独立原子能力位定义

| 维度 | 原子能力位 | 物理契约含义（仅当可被严格证明时置位） |
|---|---|---|
| **执行与画布** | `CAP_DRAW_PASSTHROUGH` | 绘制必须执行，但**无法证明可安全修改任何着色/投影/附件语义**；必须 100% 保留原始绘制行为（守则四保底态）。 |
| | `CAP_SAFE_CANVAS_WRAP` | 已证明绘制目标为主画布、标准单颜色/OIT 输出且混合模式兼容线性空间（见 §5.3），允许安全套用输出线性化与 `ReactiveMask` 写出。 |
| | `CAP_JITTER_REDIRECT` | 已证明某 UBO 绑定切片与当帧主世界 `worldProjection` `(id, offset, size)` 精确一致，允许安全重定向 TAA 亚像素抖动矩阵。 |
| | `CAP_SHADER_REPLACEABLE` | 完整 VS+PS 已通过闭世界纯净指纹核验（无未知模组/资源包篡改），允许替换为 Luciora 原生 G-Buffer / 光照着色器。 |
| **几何与空间** | `CAP_VERTEX_POSITION_KNOWN` | 顶点位置布局、步长与世界变换语义已证明未被篡改（即便片元不可替换，仍允许在需要时安全用作几何深度 `ShadowCaster`）。 |
| | `CAP_RESIDENT_360_SCENE` | 拥有不受主相机视锥裁剪的 360° 常驻 GPU 几何池与紧凑 AABB，允许执行 RDG GPU Compute Culling 与无漏影多级太阳阴影。 |
| **材质与表面** | `CAP_ATLAS_MATERIAL_LUT` | 当前绑定图集具备配套 `R16_UINT` UV → `MaterialID` 查表纹理（`AtlasMaterialLut`）。 |
| | `CAP_COMPANION_NORMAL` | 当前绑定图集具备有效 `_n` 切线法线/Direct AO/高度伴生纹理。 |
| | `CAP_COMPANION_SPECULAR` | 当前绑定图集具备有效 `_s` 粗糙度/金属度/F0/自发光伴生纹理。 |
| | `CAP_EXACT_PRIMITIVE_MATERIAL` | 携带原位面头或实例级精确 `MaterialID`。 |
| | `CAP_PURE_VOXEL_AO` | 携带剥离假方向暗化与生物群系染色后的四角纯净体素 AO。 |
| **时域运动** | `CAP_MOTION_HISTORY` | 携带已配对的上一渲染帧变换 `prevMatrix` 或静态相机相对坐标，允许写出精确运动矢量参与 `STABLE` 时域累积。 |

### 3.2 常见能力组合的诊断档案别名（`Tier` 仅作文档与 `/luciora status` 展示标签）

为便于阅读与诊断汇报，保留 `Tier` 作为常见原子位组合的**可读档案名（Profile Label）**，代码内部禁止用 `tier >= N` 做判断：
- **`Tier 0B`（原样保底态）**：仅 `CAP_DRAW_PASSTHROUGH`（零语义改写，必要时隔离执行或触发整帧 LDR 画布降级）；
- **`Tier 0A`（受控画布包装态）**：`CAP_SAFE_CANVAS_WRAP`（+ 可选 `CAP_JITTER_REDIRECT`），保留原始顶点/片元主逻辑但安全融入线性 HDR 与 TAA 画布；
- **`Tier 1`（外部引擎零侵入协同态）**：`CAP_SHADER_REPLACEABLE | CAP_VERTEX_POSITION_KNOWN | CAP_ATLAS_MATERIAL_LUT`（+ 可选伴生 PBR 与 `CAP_MOTION_HISTORY`），直接复用外部间接批次；
- **`Tier 2`（精确表面语义态）**：在 `Tier 1` 基础上具备 `CAP_EXACT_PRIMITIVE_MATERIAL`（地形另具 `CAP_PURE_VOXEL_AO`）；
- **`Tier 3`（旗舰全常驻 GPU 驱动态）**：同时具备 `CAP_RESIDENT_360_SCENE` + `Tier 2` 精确表面能力。

---

## 4. 双轨差异化策略：纯原版激进主攻与外部渲染器成果复用

### 4.1 纯原版旗舰路径（`NativeVanillaProvider`）：最大自由度推进 `CAP_RESIDENT_360_SCENE`
- 遵循**守则一**，在确认无外部地形模组介入（见 §5.4 `L3` 准入条件）时：
  1. 保留 `SectionCompiler` 前端（100% 兼容常规方块模组与标准 FRAPI/Indigo 几何注入）；
  2. 补齐 `CUTOUT` 7 朝向分桶与 `TRANSLUCENT` 收编，构网产物携带原位 `CAP_EXACT_PRIMITIVE_MATERIAL | CAP_PURE_VOXEL_AO` 直入 Native **360° GPU 常驻池**，省去原版 `UberGpuBuffer` 冗余拷贝与主线程 `extractSectionDrawGroups` 遍历；
  3. 协同上游 `RadRay` 正交补齐通用 RHI 能力（如 `DrawIndexedIndirectCount` 等，直接推送上游并更新 `radray.lock.json`），在 RDG 前端以 GPU Compute Culling 一次喂饱主视图与 360° 多级 CSM 太阳阴影；
  4. 在满足 `L2` 准入时对纯刚体批次直接省略 CPU `ModelPart.compile` 空烤顶点。

### 4.2 外部地形引擎路径（`ExternalRhiProvider`）：彻底清退构网寄生，走 `AtlasMaterialLut` + 原生批次复用
- 遵循**守则二**，**彻底删除侵入 Sodium 构网内部的 15 个 Mixin 与 385.6 MiB `TagHeap`（`SODIUM_COMPACT`）**：
  1. **100% 尊重并复用 Sodium 既有成果**：仅保留经字节码探针保护的 `VK_INDIRECT` 后端能力引导，直接重放 Sodium 跨帧缓存的 `VKIndirectDrawBatch`（完整保留其由近及远的 Early-Z 遮挡顺序、零 CPU 重拼开销，立省 `~385 MiB` 显存）；
  2. **`AtlasMaterialLut` 零构网侵入恢复材质语义**：核对 [`vanilla.json`](../../../src/client/resources/assets/luciora/materials/vanilla.json) 可知，95%+ 光学与动态材质区分（水 vs 染色玻璃、树叶/草风摆、金属氧化阶段、矿石、发光块及红石灯/熔炉/铜灯点亮前后的独立精灵）在方块图集中天然对应不同 `TextureAtlasSprite`。在 `MaterialTable.reload` 时结合图集精灵矩形烘焙一张 `R16_UINT` `AtlasMaterialLut`（`128 KiB ～ 2 MiB`）：独占精灵映射精确状态材质，多状态共享精灵取 `defaultBlockState()` 基础材质；着色器以 `uv` 点采样取 `MaterialID`，并由几何面法线逆除原版固定方向暗化常数（`1.0 / 0.8 / 0.6 / 0.5`）。
  3. **在无需自定义光照替换的等价原版画质阶段（`luciora:vanilla`）**：遵循守则二与守则四，甚至无需替换 Sodium 自身的区块着色器，直接零改写重放其原生批次即可获满血帧率；仅当启用现代光照管线（M3）且 Sodium 管线通过闭世界纯净指纹核验（具备 `CAP_SHADER_REPLACEABLE`）时，才绑定消费 `AtlasMaterialLut` + `_n`/`_s` 的光照着色器。

---

## 5. 多模组非传递冲突防御体系：零信任门禁、`Tier 0A/0B` 边界与 `L1–L3` 三级可逆接管

针对 `Luciora + Sodium + Mod A / 未知 Mod X` 组合下的非传递冲突与“步长相同但字段语义已变”风险，摒弃对未知 `Mod X` 失明且呈 $O(N^2)$ 膨胀的“按模组名写 `ModAAdapter`”方案，建立以下五层确定性防线：

```mermaid
flowchart TD
    BOOT["1. 启动期 ASM 字节码只读探针\n(非公开钩子按原子注入组整组熔断)"]
    GATE["2. 编译/重载期 末端产物零信任指纹门禁\n(校验最终展开 SPIR-V 哈希 + VertexFormat + 光栅状态)"]
    LEVELS["3. L1 / L2 / L3 三级可逆接管裁决\n(无法证明排他安全时主动放弃省略优化)"]

    BOOT --> GATE --> LEVELS

    LEVELS -->|"满足 L3 排他证明 (纯原版旗舰)"| P_T3["NativeVanillaProvider\n360° 常驻池 + 精确面头材质/纯 AO"]
    LEVELS -->|"外部引擎且指纹纯净"| P_T1["ExternalRhiProvider\n复用原生批次 + AtlasMaterialLut"]
    LEVELS -->|"指纹失配，但满足 4 项画布安全证明"| P_0A["Tier 0A: 受控安全画布包装\n(主画布线性化 + ReactiveMask + 匹配时抖动重定向)"]
    LEVELS -->|"无法证明可安全修改 (离屏/特殊混合/深度耦合)"| P_0B["Tier 0B: 100% 零语义改写直通\n(保留全部原始行为，必要时整帧降级 LDR 画布)"]
```

### 5.1 启动期 ASM 原子注入组熔断（拦截类加载崩溃）
- 在 [`TerrainPlugin`](../../../src/client/java/dev/luciora/client/mixin/TerrainPlugin.java) `shouldApplyMixin` 中使用只读 ASM `ClassNode` 核验目标方法描述符与锚点指令（绝不触发类早加载）。凡触及非公开类的钩子均归入原子注入组：组内任一锚点被其他 Coremod/Mixin 改写或缺失时，**整组归零不注入**，记录明确降级证据并退回标准 RHI 路径。

### 5.2 编译/重载期闭世界末端产物指纹门禁（拦截运行期静默语义损坏）
- 将 [`ShaderOrigins`](../../../src/client/java/dev/luciora/client/world/ShaderOrigins.java) + [`Pipelines`](../../../src/client/java/dev/luciora/client/world/Pipelines.java) 闭世界验证扩展至全部地形、世界管线以及 [`GlslTranslator`](../../../src/client/java/dev/luciora/client/renderpearl/GlslTranslator.java) 的 D3D12 零基顶点特判（仅当确证 `core/terrain.vsh` 源自未经篡改的 `"vanilla"` 包时才跳过 `drawBase` 适配）。
- 核验最终送入 `compilePipeline` 的 `(GLSL 来源包闭世界信任 / 展开后 SPIR-V 归一化哈希, VertexFormat 槽位步长偏移签名, Blend/Depth 状态)`：一旦**任何已知或未知模组、资源包**改动了着色器或顶点定义，立即撤回 `CAP_SHADER_REPLACEABLE`（及视情况撤回 `CAP_VERTEX_POSITION_KNOWN`），绝不强行解释未知顶点位。

### 5.3 严守守则四：区分 `Tier 0A`（可证安全包装）与 `Tier 0B`（零改写保底态）
未知 Shader 可能自建离屏非颜色 RTT（ID/法线/遮罩）、自带 Tone Mapping、使用特殊投影矩阵，或依赖 `[0, 1]` Gamma 空间上界的特殊混合（如反色 `ONE_MINUS_DST_COLOR` 在线性 HDR `> 1.0` 下会产生负值黑斑）。**严禁对所有未知绘制无条件注入 `sRGB → Linear`、投影抖动或 MRT 输出**：

1. **`Tier 0A`（受控画布包装 `CAP_SAFE_CANVAS_WRAP`）必须同时通过 4 项机械证明**：
   - ① 当前 `RenderPass` 目标确认为主世界 `mainRenderTarget`（颜色+主深度），**绝非**模组私有离屏 RTT；
   - ② 片元输出为标准单颜色 `vec4`（或标准原版 OIT 子通道）；
   - ③ 混合模式仅限 `BLEND_NONE`、`BLEND_ALPHA` 或 `BLEND_ADDITIVE`（排除反色、乘法等非线性空间敏感混合）；
   - ④ **投影抖动（`CAP_JITTER_REDIRECT`）独立证明**：仅当该绘制绑定的 UBO 切片与当帧 `GameRenderer` 主世界 `worldProjection` 的 `(resource_id, byte_offset, byte_size)` **精确相等**时才重定向抖动矩阵；否则绝不注入抖动。
2. **`Tier 0B`（零语义改写直通 `CAP_DRAW_PASSTHROUGH` —— 守则四的直接体现）**：
   - 凡无法通过上述任一证明的绘制，**100% 运行原始未改写 SPIR-V、原始附件与原始绑定**：
     - 模组私有离屏 RTT：原样独立执行，零干预；
     - 画入主目标的末尾特殊混合叠加（如置顶 UI/准星特效）：在 Tonemap 之后的 LDR Gamma 合成阶段原样执行；
     - **主世界几何中段不可后移的不兼容绘制**（例如某模组在主深度耦合阶段使用了不兼容混合或自定义多附件替换世界绘制）：遵循守则四，系统**主动放弃当帧线性 HDR 画布假设，整帧平滑退回与 M1 等价的 LDR Gamma 主画布直通模式**——完整保留模组原有视觉行为，绝不硬套线性化造成画面损坏。

### 5.4 按“可逆代价”划分 `L1 / L2 / L3` 三级接管契约（封死当帧漏块与空池漏洞）
不同优化的回退代价截然不同，单一帧级租约无法防止“帧首已跳过数据准备，帧中才遇到热切未知管线导致第 $N$ 帧缺数据”或“架空原版显存池后无法即时恢复”。因此将接管操作严格划分为三级：

| 级别 | 涵盖的优化动作 | 开启前置证明与无损回退边界 |
|---|---|---|
| **L1：即时无损可逆**<br>*(Per-Draw)* | RHI 侧着色器选择（受管 PSO vs `0A/0B` 原始 PSO）、外部引擎原生批次直通、保留原版写顶点的实例替换 | **原始顶点与间接缓冲当帧 100% 在场**。录制期任意时刻遇到未知管线均可当场切回原始 PSO 重放，**第 $N$ 帧零丢块、零延迟**。 |
| **L2：帧内 CPU 准备省略**<br>*(Per-Frame Prep Elision)* | Phase 1 `ManagedLayersMixin` 跳过主线程每帧构建原版间接列表；Phase 2 跳过纯刚体 `ModelPart.compile` | **严格保守准入（无法证明无热切可能时直接放弃此优化）**：<br>1. RenderPearl 中任何管线绑定前必先经 `compilePipeline` 注册。只要设备中**编译注册过任何消费地形布局（`BLOCK` 顶点/区块绑定）但未通过纯净指纹的自定义管线**（如热成像/扫描模组预注册管线），或检测到第三方 Mixin 触碰 `ChunkSectionsToRender`，**直接禁止启用 L2 省略**（保持每帧完整构建原版间接列表，任何帧动态热切均 100% 原样可用）；<br>2. 首帧与每次资源重载首帧固定处于观测态不省略。 |
| **L3：常驻几何显存排他接管**<br>*(World-Epoch Exclusive)* | Phase 2 纯原版构网直入 Native 360° GPU 池、架空原版 `UberGpuBuffer` 上传 | **严禁在游玩帧间乐观切换或热回退**（因架空后原版池无驻留数据，中途回退需 `allChanged()` 重编会导致数秒闪黑）：<br>仅在**进入世界（`setLevel`）或 `F3+T` 资源重载点**，同时证明 ① 启动期 ASM 审计确认无任何第三方模组注入 `LevelRenderer` / `SectionRenderDispatcher` / `ChunkSectionsToRender`，且 ② 当前全部已注册管线与资源包中零非纯净地形管线时，才为该世界纪元锁定开启 L3；否则整场世界保留原版 `UberGpuBuffer`（最高只使用 L1/L2）。运行中若玩家通过 `F3+T` 换入篡改地形的资源包，在重载加载界面内合法触发 `allChanged()` 退出 L3。 |

### 5.5 证据级兼容性诊断报告与 `src/harness` 对抗测试
- 世界加载与资源重载后自动在日志及 `/luciora status` 输出结构化契约快照：明确列出各子系统当前激活的原子能力位（及对应 `Tier` 档案名）、`L1/L2/L3` 接管级别，以及**放弃某项优化或降级至 `Tier 0B` 的精确证据**（具体管线 ID、来源包、失配指纹或 ASM 熔断锚点）。
- 在 `src/harness`（遵循 `AGENTS.md` 物理隔离）内建合成冲突对抗夹具：覆盖地形 Shader 覆写、同步长异义顶点/额外 Uniform、`Sodium + 地形 Shader 篡改` 叠加、预注册未知地形管线阻断 `L2` 省略、以及特殊混合/离屏 RTT 触发 `Tier 0B` 零改写保护。

---

## 6. 三期演进路线图与优先级校准

正式解除“Sodium 旁路标签税必须归零”对后续管线的冻结绑定，按以下三期推进：

1. **Phase 1（近期执行：上下层能力解耦、清退构网寄生与零信任多模组防线）**：
   - W1：`.lcp` 预序列化反射消除主线程重复校验（注册耗时压回 `< 30 ms`）、内置 DSL 向量化与精确浮点收缩范围、反射缓存槽隔离及旧许可证文件清理；
   - W2–W3：场景 ABI v10→v11 / GPU ABI 74→75，彻底删除 15 个 Sodium 构网 Mixin 与 `TagHeap`，落地 `AtlasMaterialLut` 烘焙与 `ExternalRhiProvider` 原生批次直通复用；
   - W4–W5：落地 ASM 原子注入组熔断、闭世界管线指纹门禁（含修正 `GlslTranslator` `core/terrain` 零基特判）、`L1/L2` 保守准入机制、`/luciora status` 诊断报告、`src/harness` 对抗夹具及 288 对截图与 Tideworn 复测门禁。
2. **Phase 2（纯原版旗舰主场激进接管：`L3` + `CAP_RESIDENT_360_SCENE`）**：
   - 按需直接推进上游 `RadRay`（如 `DrawIndexedIndirectCount`）并更新锁文件；在 `L3` 先验排他证明下落地纯原版全层分桶、构网直入 Native 360° 常驻 GPU 池、架空原版 `UberGpuBuffer` 与主线程 `extractSectionDrawGroups`，接入 RDG GPU Compute Culling 与纯刚体免 CPU 烤顶点。
3. **Phase 3（M3 / M4 现代可编程画质管线与 `Tier 0A / 0B` 画布闭环）**：
   - 落地线性 HDR `HdrSceneColor` + `UiLayer` 与 Display Mapper，实现 `Tier 0A` 受控安全包装与 `Tier 0B` 零改写直通/整帧 LDR 降级闭环；基于 `LUCIORA_CAP_*` 原子位推进四层 `MaterialTable` + LabPBR / `AtlasMaterialLut` 着色、水体/风摆、360° CSM 阴影 + 屏幕空间接触阴影及 TAAU。
