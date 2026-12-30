# `luciora:titan` 阶段 0 止血实录与“零信任模组兼容架构”全局复盘（`d8ce227` → `96112bd`）

- **复盘日期**：2026-12-30
- **代码范围**：Luciora `d8ce2275648e1eea2da8609234a627fb5eab8fdc` 至 `96112bd52876689ada8c6d4270af29855de50d7e`（重写前归档分支 `archive/titan-tier2-vanilla-pre-rewrite-215eb6d`）
- **锁定依赖**：[dependencies.lock.json](../../../dependencies.lock.json)（RadRay `4c451af8e2ece76f42b6107691f53a78e012c2d4` · LuisaCompute `63e79e1aa37be42440aef3bfdc78b8e14989a120`）
- **关联记录**：[`luciora:titan` 全维度诊断报告](2026-12-29-titan-pipeline-diagnosis.md) · [下一阶段推进建议 Astra 独立工程审查](2026-12-29-titan-roadmap-astra-review.md) · [纯原版旗舰路线全链路暗坑推演](2026-12-30-titan-pure-vanilla-roadmap-astra-dryrun.md) · [纯原版旗舰管线架构瘦身与优化计划](2026-12-30-titan-pure-vanilla-architecture-and-optimization-plan.md)

---

## 一、暂停前已落地的 Phase 0 止血与实证成果（`729f512` ～ `96112bd`）

在暂停旧代码树修复并转入 `4f74e25` 纯原版重写前，已在 `749fad7` 基线上完成五项检查点实证与验证：

1. **D3D12 GBV 实证与截帧 `GPU_UPLOAD` 根因修复（`729f512` + 上游 RadRay `4c451af8` / `bdd5d14`）**：
   - 在 RTX 4080（`FL 12.2, SM 6.8, ReBAR`）上开启 D3D12 Debug Layer 与 GPU-Based Validation（`gbv=1`）实跑 Luisa 原生 `[1000000]` 无界 Bindless 描述符表与 6 组 DXIL 计算派发，达成 `errors=0, criticals=0, unexpectedWarnings=0`，彻底排除“Luisa 百万数组声明导致 D3D12 越界崩溃”的误判；
   - 证实 Nsight D3D12 `0x887a0001` 设备丢失源自捕获拦截器将 `D3D12_HEAP_TYPE_GPU_UPLOAD` 静默降级为 `D3D12_HEAP_TYPE_UPLOAD`，而底层仍按请求堆类型录制状态转换屏障。同步在 Luciora 侧新增 `capture_probe.{h,cpp}` 动态探测保护，并在上游 `RadRay`（`4c451af8`）`DeviceD3D12::CreateBuffer` 中通过 `ID3D12Resource::GetHeapProperties` 回读真实落地堆类型从根源闭环。
2. **零依赖诊断日志桥接与 `0A/0B` 遥测（`e35a387`）**：
   - 在保持 `dev.luciora.diagnostics` 零 SLF4J / MC 依赖的前提下增加函数式 `Sink`，使客户端诊断日志落入 `.minecraft/logs/latest.log`。
3. **有界 `DirtySectionJournal` 与提交后两阶段 `CommitFrameState`（`debc808`）**：
   - 在 `VisibleScene` 引入 `16,384` 容量环形脏区段日志（含 `SceneId + EpochSerial` 防 ABA），将 `TitanWorldPipeline`、`TitanVsm`、`TitanHeightmap`、`TitanAtmosphere`、`TitanPostProcess` 统一改造为四级分类跨帧缓存与 `plan.Submit()` 成功后再 `CommitFrameState()` / 失败 `RollbackFrameState()`，消除单帧跳过即全量清空五大跨帧缓存的雪崩缺陷。
4. **异步重载代际生命周期与 `mid-world submit` 治理（`fdcd6cf`，经 R1–R5 五轮审查）**：
   - 建立独立有界预热队列与 `ShaderSource` 资源重载代际隔离（`Pending → Active / Abandoned`），修复多次 `F3+T` 乱序或部分监听器失败时的悬空管线发布隐患。
5. **物理方块破坏裂纹 `Titan.CrumblingOverlay`（`96112bd`，R1 合入、R2 暴露出 6 个 P1 + 1 个 P2 后叫停）**：
   - 落地感知校准线性衰减公式 \(M = \operatorname{pow}(\operatorname{clamp}(2 C_{\text{sRGB}}, 0, 1), 2.2)\) 与 `ReactiveMask` `MAX` 聚合；但第 2 轮独立审查随即在“扁平 `CommandTape` 跨副作用重定位”边界上再次检出 **6 项 P1**（Mojang `DYNAMIC_PIPELINES_CACHE.computeIfAbsent` 缓存键不含工厂 Lambda 导致外部伪装可过审、裂纹前序不透明绘制的 UBO 被中途 `WriteBufferBytes` 提前覆写、Pass 间 `mainDepth` 清理破坏裂纹遮挡、无裂纹帧因 `DepthWriteEnable` 误入 `ForwardOrdered0A` 抹除天空前景半透明特效、非默认视口下 `VisBuffer` 与裂纹坐标错位、扩展 `SemanticKind = 5` 未递增 `LUCIORA_GPU_ABI_VERSION`）与 **1 项 P2**（独立 `Timestamp` 跨重定位倒序）。正是这组永远堵不完的命令带乱序漏洞，触发了对底层兼容架构的彻底重审。

---

## 二、`d8ce227` → `96112bd` 架构方向复盘：做对了什么，做错了什么

### 2.1 被实践证明完全正确的四个技术方向（新重写轮直接继承）

1. **弃用 RadRay fork DXC 与本仓 5,000+ 行手写后端发射器，全面收归 LuisaCompute 原生 XIR + Codegen（`2042794` / `7ce0de9` / `369568e`）**：
   - 净空手写 SPIR-V `OpPhi`/控制流补丁与重型外部 DXC 依赖，以单一 C++20 强类型 DSL 稳定产出 SM 6.5+ DXIL 与 Vulkan 1.2 SPIR-V，并在编译器适配器边界彻底隔离 `<luisa/...>`。需记录的唯一底层使用约束是：**LuisaCompute 会在 Compute Kernel 入口自动生成 `dispatch_id >= dispatch_size` 早退，凡含 `Shared` + `sync_block()` 的协作内核必须在调度侧将逻辑线程数向上补齐至整 Workgroup**，且 DXIL 对访问资源的 `Callable` 仍会强制内联。
2. **启动期一次性锁定 `WorldPipeline`、按需 `ExtractionProfile` 提取与 Release 关停旁路双写（`d8ce227` → `6ed5fa8`）**：
   - 废除运行期跨管线热切与动态 OIT 跳变状态机，大幅收敛生命周期状态空间。
3. **FFM 无锁直调 C++ `PackSection`（`TITAN_CLUSTER_SOA`）与 SM 6.5 / Vulkan 1.2 `BindlessArray` 全视距单次 MDI（`6ed5fa8` / `12ab242`）**：
   - `~49.8 B/Quad` 四段式混合布局（`32B` 单跳去假方向光几何热流 + `16B` 着色冷流 + 区段去重原生 `float32` UV 字典 + `16B` 64-Quad 簇表）兼顾单跳访存、零 UV 量化损失与低显存，不透明全视距地形收敛至每层 1 次间接绘制。
4. **允许在 `RadRay` 上游直接修根因，不在业务层堆砌绕行补丁（`4c451af8`）**。

---

### 2.2 导致“超级多轮 Bug 修不干净”的总病根与六大错误方向

**一切返工的总根源：为了追求纸面上的“零信任通用多模组兼容”（[2026-12-22 架构设计](2026-12-22-capability-decoupling-and-multimod-compatibility-architecture.md)），设计了一套退到底层 RHI `CommandTape` 盲截、靠 SPIR-V 二进制魔改与运行时启发式反推高层意图、严禁识别模组身份、随时准备逐帧回退 `0A/0B` 或降级 `L1–L3` 的系统——结果既防错了假想敌，连只装一个 Sodium 乃至跑纯原版自己都全面出问题。**

1. **错误一：幻想不签显式表面契约、靠 `Prelit0A` 就能兼容外部地形（`Sodium + Titan` 静默崩坏 + `AtlasMaterialLut` 100% 死资产）**
   - 将 `luciora:titan` 的 `required_capabilities` 设为 `0u`，把烘焙了原版假阴影和原版雾的 `[0, 1]` LDR 外部地形放进 `SunIntensity = 10.0` 的物理 HDR 延迟管线，造成全地形无阴影无 AO、双重雾墙洗白、刚体实体过曝成荧光体、洞穴自动曝光拉亮 64 倍，后台还白跑 37 个全屏延迟 Compute Pass；而专门为外部地形烘焙上传的全分辨率 `R16_UINT` `AtlasMaterialLut` 在整个 `native/src/shader/` 中竟无任何一个着色器读取。
2. **错误二：把高层一目了然的渲染阶段压扁进底层 `CommandTape`，再跨副作用做乱序搬移手术**
   - 在 Minecraft `LevelRenderer` 高层原本语义分明的天空、地形、实体、方块裂纹、水体、半透明、云层与手部，被强行混入低层 RHI 命令带后再试图抽离重排。由于 `CommandTape` 不是完整的数据依赖图，任何跨 `WriteBufferBytes`、`ClearDepth`、`Viewport`、`Timestamp` 与中途 `submit()` 的绘制搬移都会引发组合爆炸（直接造成 `CP-03` 3,900 行审 5 轮、`CP-04` 为一个挖方块裂纹改 26 个文件 3,500+ 行审到 R2 仍剩 6 个 P1）。
3. **错误三：把 `0A ↔ 0B` 逐帧跳变当成无代价安全网，并用 `HistoryGuard` 一刀切自爆五大跨帧缓存**
   - 纯原版玩家正常挖方块、首次遇新管线异步编译或触发中途提交都被自己的零信任门禁打回 `0B`，导致物理圆太阳与原版方太阳闪烁切换，并在 `CP-05` 落地前每跳一次就清空 4096² VSM 页表与高度场引发剧烈顿卡。
4. **错误四：在无时域底座、无阴影降噪器的裸画面上一步硬堆强耦合终极阴影栈（酿成 Tier 2 `CP-4` `4035017` R1–R16 十六轮返工）**
   - 在 `JITTER_NDC` 恒为 0、`ReactiveMask` 只写不读、无 TAA 与时空降噪时，将双级联内联 PCSS（每线程 432 B 局部动态数组导致严重寄存器 Spill）、`Oct8` 球面误差补偿、`0°–8.6°` 掠射角平面梯度残差、20 步接触阴影（40 次矩阵乘）与 16 步双级环绕高度场地平线阴影全塞进单个 `ShadowResolve` 巨石内核（1080p 单次 Dispatch `6.68 ms`，占整帧 Compute 67.3%）。
5. **错误五：用 `64×64` 离屏合成小盒子替代真实城市场景剖析与细分遥测**
   - 掩盖了进城首遇刚体同步编译 RHI PSO 硬卡 `1.73 秒`、城区有序透明地形 16/32-bit 索引与 16 MiB 页乒乓切出 ~1,000 次 MDI（占地形 MDI 99.8%）、静止帧 CPU 每帧白算 10.7 万簇后再查缓存、36 个逐 Mip 拆碎 RDG Pass 以及 `DisplayResolve` 常驻绑死 19 个调试 AOV 等真实规模瓶颈。
6. **错误六：围绕 `ConflictProbe` 10 种假想合成毒丸堆砌单点黑名单补丁，使 `world_depth_test.cpp` 膨胀至 2 万行仍堵不完边界**。

---

## 三、复盘结论与转向 `4f74e25` 纯原版重写的架构铁律

经本轮诊断、复盘与 OpenCode `gpt-6.3-astra#xhigh` 全链路沙盘推演，正式确立新重写轮（[AGENTS.md](../../../AGENTS.md)）的三条核心架构准则：

1. **纯原版独占接管（走 Iris 路线）**：彻底砍掉一切第三方渲染模组兼容层、ASM 字节码警察、Shader 来源溯源与合成冲突夹具；纯原版是唯一渲染路径，自身在 CPU/GPU 上直接做到无需叠装外部优化模组的极致性能（未来若需对接特定头部模组，只做独立显式高层 Adapter，绝不走底层盲猜）。
2. **显式高层渲染阶段路由**：在 `FrameGraphBuilder` 真实执行期按明确阶段（天空、不透明地形、刚体实体、固定 HDR Forward 原版特殊绘制、双路径方块破坏裂纹、水体/有序透明、云/天气/边界、后处理、手部与 GUI）直连原生 RDG，下层只消费显式结构化契约，彻底告别 `CommandTape` 启发式反推与跨副作用乱序搬家。
3. **零逐帧兼容降级 + 严守图形工程因果序**：彻底废除 `0A ↔ 0B` 逐帧回退；先建立干净的高层阶段骨架、细分遥测、全量 PSO 预热与确定性资源生命周期，再依次推进 GPU 核心热点瘦身、统一时域底座（TAA + 阴影时空降噪）以及洞穴曝光、物理 HDR 水体与材质风动闭环。
