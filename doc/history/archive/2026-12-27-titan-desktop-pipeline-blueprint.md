# `luciora:titan` —— 纯桌面级重装光栅与通用计算渲染管线总蓝图

2026 年 12 月 27 日，随着 [dependencies.lock.json](../../../dependencies.lock.json) 对齐至 LuisaCompute `70ab8066bdd34ae943710462ec6563130eae50e3`（消除 Vulkan Bindless 标量读取退化），`luciora:vanilla` 在 `6ed5fa8`（GPU ABI 81 · RadRay `0d016c87`）底座上完成了 [tideworn.json](../../../tools/benchmarks/tideworn.json)（1080p、32 视距、8 模拟距离、原地存档正反序 2 轮共 8 个独立 JVM）的最终性能验收：

| 运行组合（RTX 4080 / i7-13700K，两轮中位数） | 飞行 45s FPS | 相对同源原版 VK | 飞行 1% Low | 飞行 GPU (ms) | 静止 15s FPS | 静止 1% Low | 静止 GPU (ms) | 显存峰值 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 原版 · Mojang VK（基线） | 420.3 | — | 77.6 | — | 683.4 | — | 250.1 | — |
| Vanilla · Luciora DX | **852.5** | +102.8% | 127.3 | 0.940 | **847.7** | 563.2 | 1.160 | 956 MiB |
| Vanilla · Luciora VK | **821.2** | +95.4% | 131.8 | 1.011 | **816.1** | 542.0 | 1.199 | 982 MiB |
| Sodium · Mojang VK（基线） | 864.1 | — | 190.8 | — | 779.8 | — | 450.6 | 3.18–3.28 GiB |
| Vanilla+Sodium · Luciora DX | **930.4** | +7.7% | 193.8 | 0.961 | **802.0** | 597.7 | 1.235 | — |
| Vanilla+Sodium · Luciora VK | **874.9** | +1.3% | 200.2 | 1.048 | **768.0** | 557.0 | 1.278 | — |

这组数据标志着**原版等价管线性能正式达标封板**，前期铺设的跨语言提取门控、启动期锁定生命周期、C++ 构网封口（[terrain_packer.h](../../../native/src/core/terrain_packer.h)）、上游 Luisa 原生代码生成栈以及 SM 6.5 / Vulkan 1.2 全视距单次 Bindless MDI（[world_renderer.h](../../../native/src/world/world_renderer.h)）全部就位。

以此为分水岭，工程重心转向打造一条**彻底抛弃历史包袱与移动端妥协的桌面级重装画质管线**。原有的过渡实验代号 `luciora:modern` 将正式更名为 **`luciora:titan`**（`TitanWorldPipeline`）。本文记录截至目前围绕 `luciora:titan` 确立的硬件宣言、核心架构破局决策、2020–2026 GDC / SIGGRAPH / 3A 纯光栅+Compute 技术全集及由底向上的六级推进路线（下文 `luciora:titan` 各特性均处于蓝图规划态，尚未实施）。

---

## 1. 硬件定调：只为 Desktop 独立显卡而生

`luciora:titan` 的首要设计准则是 **100% 围绕桌面级独立显卡（Immediate Mode Rendering + 重度 Compute 架构，D3D12 SM 6.5+ / Vulkan 1.2+）构建，零移动端 TBDR 迁就**：

- **放弃的移动端束缚**：不考虑片上 Tile Memory 容量上限，不使用受限的 `SubpassInput` 单像素原地绑定，不为了省带宽而把所有材质与光照塞进单个巨型光栅 Uber Pixel Shader 硬扛 VGPR 寄存器溢出。
- **全面榨取的桌面硬件原语**：
  - **高并发通用计算与片上共享内存（LDS 32 KiB+）**：将可见性裁剪、材质解包、分块光照分类、体积积分、流体模拟与时域超分全部迁入 Compute；
  - **Wave / Subgroup 级协同指令**：广泛使用 `WaveActiveBitOr`（Tile 材质掩码聚合）、`WaveBallot` + `WavePrefixSum`（Cluster 流压缩）、`WaveReadLaneFirst`（Clustered 光源标量化遍历）与硬件 `popcount`（位掩码遮蔽积分）；
  - **全局 Bindless 与 SoA 随机拉取**：利用已打通的 `BindlessArray` 与 `ByteAddressBuffer`，将几何热流与着色冷流物理剥离，按存活像素或存活簇按需拉取；
  - **UAV 原子操作与虚拟页表**：支撑虚拟阴影图（VSM）按需页面标记、空间哈希表面缓存分配与微多边形软件光栅；
  - **纯光栅 + Compute 路线**：不强制依赖硬件 RT Core（`RayQuery` / RT Pipeline），通过层次化光栅深度、屏幕空间探针、稀疏体素占用位掩码与级联空间缓存实现全系桌面显卡通用的实时全局光照与软硬阴影。

---

## 2. 三个决定全局上限的架构破局点

在梳理近六年工业界前沿工作并与 Luciora 架构守则（[AGENTS.md](../../../AGENTS.md)）交叉推演后，以下三项核心设计将串联整条 `luciora:titan` 管线：

### 2.1 按正交能力自动切换的「双前端汇一」表面架构（VisBuffer 2.0 + Direct G-Buffer）

一个现实矛盾是：纯原版 L3 常驻池渴望用 **Visibility Buffer 2.0** 彻底消灭复杂材质与视差映射的像素过绘制，但当外部渲染器（如 Sodium 的私有 20B 顶点 `VK_INDIRECT` 批次）介入，或绘制常规刚体实体（`SemanticKind::Rigid`）时，我们既不能侵入外部构网（守则二），也绝不能在 C++ 里写 `if (hasSodium)` 判断模组身份（守则三），更不能把下游 50 多个光照/GI/天气着色器各写两遍。

解法直接取自 **UE5 `Nanite → BasePass / Substrate`** 的工业范式——**前端按场景正交能力分流，中段汇入唯一统一表面层**：

```mermaid
flowchart LR
    subgraph FE["几何可见性前端 (按正交能力自动分流，零模组身份耦合)"]
        L3["具备 CAP_RESIDENT_360_SCENE 的 L3 地形\n(CLUSTER_SOA 64-Quad 定长簇)\n硬件光栅仅写 R32_UINT VisBuffer\n(ClusterID:26 | QuadID:6) + MainDepth"]
        RES["VisBuffer Material Resolve (Compute)\n0% 过绘制拉取 Bindless 冷流\n解析重心导数、LabPBR 与 POM"]
        EXT["外部地形 (ExternalTerrain, AtlasMaterialLut)\n与可替换刚体实体 (Rigid, PoseHistory)\n借 MainDepth Early-Z 直接光栅化"]
        L3 --> RES
    end

    subgraph UNI["唯一桌面统一表面层"]
        GBUF["Unified Slab / G-Buffer\n+ MotionVector + ReactiveMask"]
        TILE["8x8 Compute Tile 材质位掩码\n(WaveActiveBitOr -> MaterialMask)"]
        RES --> GBUF
        EXT --> GBUF
        GBUF --> TILE
    end

    subgraph DOWN["下游 50+ 光照 / GI / 阴影 / 云雾 / 天气 Compute Pass"]
        KERN["按 Tile MaterialMask 分派专精着色微内核\n(标准电介质金属 / SSS 植被冰雪 / 薄膜干涉 / 积水 / Glints)\n下游 100% 共享同一表面契约，零双倍着色器维护"]
    end

    TILE --> KERN
```

- 单簇固定 64 个 Quad，`QuadID` 仅占 `6 bit`，单个 **`R32_UINT`（32-bit VisBuffer）** 即可容纳 `26 bit`（6,710 万个）`ClusterID`，带宽极窄；
- 纯原版 L3 享受 0% 像素着色过绘制与超窄阴影热流；安装 Sodium 时自动退入 `Direct G-Buffer` 路径并 100% 继承下游全部光照、GI、体积云与动态天气效果。

### 2.2 体素世界天然契合的无 RT 全局光照：空间哈希 `Surface Cache` + `64-bit` 体素位掩码 + 屏幕探针

对比各大引擎的非硬件光追 GI 路线：UE5 Lumen 的 *Mesh Cards* 需要为每个静态网格离线生成六向正交投影卡片并打包图集，而在动态流式构网的 Minecraft 中维护 Mesh Cards 既笨重又低效；反观 **Unity 6 的 `Surface Cache GI (SCGI)`**（级联空间哈希表面块缓存）与体素几何简直是天作之合：

1. **级联空间哈希表面块（Spatial-Hash Cascaded Surface Patches）**：围绕相机按近密远疏距离级联，用 `(量化世界坐标, 离散法线朝向桶)` 作为哈希键在 GPU 哈希表中动态分配表面块（Patch），直接缓存该处的反照率、自发光与跨帧累积的多跳辐照度。Minecraft 绝大部分表面天然对齐坐标轴与固定法线桶，**零 UV 展开、零预烘焙**，破坏或放置方块时对应哈希槽即时失效刷新，且射线追踪开销仅与**活跃表面块数**成正比，与 2K/4K 渲染分辨率解耦。
2. **`4×4×4 = 64-bit` 稀疏体素占用位掩码（Zero-BVH Software Raymarch）**：在 L3 构网封口（`PackSection`）时顺带为每个 `4×4×4` 方块砖产出一个 `uint64_t` 占用掩码。整个 32 视距圆柱体仅耗费约 `8–16 MiB` 显存，就能让 Compute Shader 以单指令位运算跳过空砖块，零漏光地完成表面块之间、屏幕探针与表面块之间的高速软件光线步进。
3. **`8×8` 屏幕探针（Screen Probes）+ 近场辐射级联（Radiance Cascades）**：屏幕探针贴附可见像素表面采集最后一次反弹以抹平世界网格颗粒感；近场叠加 Sannikov 的 **Radiance Cascades** 或 **Visibility Bitmask SSIL**，专门捕捉单根火把、末地烛、发光矿石等微小高亮源的锐利近场间接照明。

### 2.3 从《原神》沉玉谷走向纯桌面实时模拟：2.5D 地形浅水气团流体云海

《原神》4.4 沉玉谷的 **全域高度图体积雾（Global Far Fog）** 证明了“云雾随山形地势在低谷蓄积、在山巅消散”能给开放世界带来何等震撼的山水纵深感。受限于手机端算力，沉玉谷采用了静态地形特征预分析与近似流向场；而在 **零移动端包袱的 `luciora:titan`** 上，我们可以直接在 2D 顶视地形高度 Clipmap $B(x, z)$ 上运行实时的 **Compute 2.5D 浅水气团流体模拟（`512²–1024²` 网格，单帧耗时 `< 0.15 ms`）**：

- 实时求解地形底床上的冷湿云雾厚度场 $h(x, z)$ 与水平动量 $(hu, hv)$：清晨或雨后水汽顺山坡滑入河谷、裂谷与盆地汇聚成翻滚的**山涧云海**；当云海蓄满漫过山垭口（Saddle）时，自然形成顺坡倾泻的**瀑布云（Orographic Cloud Spillover）**；
- 全局风场吹动云海撞击孤峰或高塔时，速度场自动绕山分流并在背风坡卷出缓慢旋转的涡流，彻底杜绝传统高度雾生硬穿模切过山体的假象；
- 近处（`0–128 m`）将云海厚度与绕流速度注入 `Froxel` 视锥体积雾（玩家穿鞘翅高速掠过云海表层时甚至能实时划开破雾尾迹），远处（`128 m–32+` 区块）直连空气透视步进并接受远山高度场的日出长影投射。

---

## 3. 2020–2026 前沿光栅与 Compute 可复刻特性全集（12 大子域 · 54 项）

### 3.1 桌面 GPU 驱动几何、可见性与表面解耦

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 1.1 | **Two-Phase Hi-Z GPU 遮挡剔除** | Ubisoft *Assassin's Creed* / Frostbite / UE5 | 首遍重投影上一帧 Hi-Z 深度金字塔裁剪并光栅化主体，生成当帧新 Hi-Z 后对首遍被剔除簇做二次复检补画 + `DrawIndexedIndirectCount`，实现**零单帧延迟漏块**的山体/洞穴遮挡剔除。 |
| 1.2 | **定长 64-Quad Cluster 法线锥与亚像素剔除** | *UE5 Nanite* (SIGGRAPH 2021) / *Call of Duty* | `TerrainPacker` 产出 `CLUSTER_SOA`（`8–12B` 几何热流 + 着色冷流）及每簇包围球/法线锥；Compute Culling 用 `WaveBallot` + LDS 压缩剔除视锥外、背向锥及亚像素微簇。 |
| 1.3 | **双前端汇一（L3 VisBuffer 2.0 + 外部/刚体直写）与 `8×8` Tile 材质分流** | *UE5 Nanite → BasePass / Substrate* (SIGGRAPH 2021–2023) | L3 地形写 `R32_UINT` VisBuffer 后经 Compute 零过绘制解析入统一 G-Buffer；外部地形与刚体借 Early-Z 直写同一 G-Buffer；`WaveActiveBitOr` 汇总 `8×8` Tile `MaterialMask` 分派专精光照微内核。 |
| 1.4 | **Compute 微多边形软件光栅** | *UE5 Nanite* / Frostbite Software Raster | 对远景或高层级虚拟阴影页内 `< 2×2` 像素的微簇，绕过硬件光栅 `2×2` Quad 空转浪费，直接用 Compute 深度原子操作（`InterlockedMax`）高速打点。 |

### 3.2 多尺度下一代光栅阴影

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 2.1 | **虚拟阴影图（VSM）与静态页跨帧缓存** | *UE5 Virtual Shadow Maps* (SIGGRAPH 2021–2023) / idTech | 等效 `16k×16k` 多级 Clipmap 虚拟阴影空间映射至 `128×128` 物理页池；由 `MainDepth` 反投影按需标记可见页，**未发生方块变更的静态区块阴影页跨帧缓存零重绘**，配合 L3 360° 常驻池消除背光漏影与 CSM 级联接缝抖动。 |
| 2.2 | **太阳/月亮真实视张角接触硬化软阴影（PCSS）** | Fernando PCSS / Vogel Disk + IGN + 时空方差滤波 | 按日月 `0.53°` 物理视张角做 Blocker Search 自适应半影半径（树根紧贴锐利、树冠远投柔和），配合时空滤波以每像素 4–8 采样还原平滑半影。 |
| 2.3 | **屏幕空间接触微阴影（Contact Shadows）** | Sony Bend *Days Gone* (GDC) / UE5 | Wave 加速在 `MainDepth` 上沿光线方向步进 `16–32` 步（覆盖 `0.05–0.5 m`），补齐草根、圆石砖缝、火把支架、铁轨等阴影图纹素极限以下的锐利接触遮蔽。 |
| 2.4 | **百区块远景高度场地平线阴影** | *Horizon Forbidden West* / *RDR2* / *Enshrouded* | 在 2D 顶视地形高度 Clipmap 上做高速高度锥步进，让数公里外的高山在日出日落时向整个河谷与雾场投下宏大长影（`< 0.1 ms`）。 |
| 2.5 | **局部光源阴影（VSM 局部页 + `64-bit` 体素位掩码阴影）** | *DOOM Eternal* / *UE5 MegaLights* (SIGGRAPH 2025) | 重点聚光/点光分配 VSM 局部页；海量火把、灯笼、岩浆发光面直接在 `4×4×4` `64-bit` 体素位掩码上做纯软件位运算 DDA 阴影测试，终结“火把穿墙亮”。 |
| 2.6 | **彩色半透明透射阴影** | Beer-Lambert Translucent Shadow Pages | 维护彩色玻璃、冰块与薄树叶的 RGB 透射衰减页，使阳光穿过花窗在室内地面投出斑斓彩影。 |

### 3.3 无硬件 RT 实时全局光照（GI）

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 3.1 | **级联空间哈希表面缓存（Surface Cache GI）** | *Unity 6 Surface Cache GI (SCGI)* / AMD *GI-1.0* | 按距离级联将世界表面离散为 `(量化坐标, 法线朝向桶)` 空间哈希块，零 UV 烘焙缓存反照率与跨帧多跳辐照度，方块破坏/放置即时动态更新，开销与 4K 分辨率解耦。 |
| 3.2 | **双层屏幕探针桥接（Screen Probes + 体素位掩码追踪）** | *UE5 Lumen Software RT* (SIGGRAPH 2022) / *Tiny Glade* | 每 `8×8` 像素贴附可见表面布设八面体屏幕探针：近距走屏幕 Hi-Z，出屏或遇遮挡移交 `64-bit` 体素位掩码步进并读写 3.1 `Surface Cache`，闭合无限跳漫反射反弹。 |
| 3.3 | **分层 / 拆分辐射级联（Radiance Cascades / Split RC）** | Alexander Sannikov (2023–2024) / *Path of Exile 2* | 利用光场空间-角度分辨率对偶性质分段追踪合并，零噪点、零鬼影地捕捉单根末地烛、红石火把、发光矿石等微小高亮源的近场间接光。 |
| 3.4 | **各向异性体素锥粗糙镜面 GI（VCT）** | Crassin et al. / *Enshrouded* | 围绕相机维护 3–4 级 `128³` 各向异性体纹理并由 `Surface Cache` 注入辐射，沿 GGX 反射锥单锥积分，提供稳定的屏外粗糙金属/湿石板镜面间接光。 |
| 3.5 | **多跳天光遮蔽与弯曲法线（Sky Visibility & Bent Normal）** | *Call of Duty* Light Grid (SIGGRAPH 2024) / Frostbite | 联合近场位掩码与中远场体素天光锥求解可见天空方向及地面二次反光，彻底取代原版死板的 `SkyLight` 标量值。 |

### 3.4 环境光遮蔽（AO）、近场色溢与镜面防漏光

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 4.1 | **可见性位掩码 GTAO 与近场色溢（Visibility Bitmask GTAO/SSIL）** | Olivier Therrien et al. (2023) / Intel *XeGTAO* | 以 32 扇区 `uint32_t` 位掩码 + 有限几何厚度替代传统单一最大仰角，单趟 `popcount` 同时算出**薄几何零黑晕 AO**（完美适配草丛、树叶、栅栏）、**近场 1-Bounce 色溢**与 **Bent Normal**。 |
| 4.2 | **法线贴图孔径锥微阴影（Aperture Cone Micro-Shadowing）** | Jorge Jimenez *Call of Duty* (SIGGRAPH 2016–2020) | 将材质贴图烘焙 AO 建模为余弦孔径锥，与 Bent Normal 锥及直射光解析求交，使凹凸砖缝在阴天和侧光下依然立体。 |
| 4.3 | **物理镜面遮蔽（GTSO）** | Jimenez et al. / Frostbite PBR | 由粗糙度反射锥与 Bent Normal 锥求交抑制暗角镜面反射漏光，消除墙根与洞穴角落的“油腻发光边”。 |

### 3.5 大规模直接光照与多边形面光源

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 5.1 | **3D Clustered / Froxel 光源裁剪 + Wave 标量化循环** | Olsson et al. / idTech 7–8 / Frostbite | `16×16×32` 对数深度三维簇并行归类数千动态光源，`WaveReadLaneFirst` 标量化共享光源遍历。 |
| 5.2 | **线性变换余弦多边形面光源（LTC Area Lights）** | Eric Heitz et al. (SIGGRAPH 2016) | 构网封口期将相邻荧石吊顶、海晶灯带、岩浆池面、下界传送门合并为矩形面光源，查 `64×64` $M^{-1}$ LUT 做解析立体角积分，在潮湿石板与金属上拉出真实面状高光。 |
| 5.3 | **随机多光源直接采样（MegaLights / ReSTIR DI 纯 Compute 版）** | *UE5 MegaLights* (SIGGRAPH 2025) / ReSTIR DI | 面对上万发光方块夜景，每像素利用时空水塘重采样仅抽取 1–2 个高贡献候选光源做 `64-bit` 体素位掩码精确阴影测试，将万级带阴影直接光压入恒定帧预算。 |

### 3.6 基于物理的分层材质与高阶微观光学

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 6.1 | **类 Substrate 物质层叠（Slab Layering）与多散射能量补偿** | *UE5 Substrate* (SIGGRAPH 2023) / *OpenPBR* / Turquin (2019) | “基底材质 Slab + 顶层覆盖膜（水膜/清漆/浮尘/积雪）”统一透射吸收模型，兼容社区 LabPBR/OldPBR 与 `MaterialTable`；接入 **Turquin 方向反照率补偿 LUT** 彻底修复粗糙金属/石材能量丢失发黑问题。 |
| 6.2 | **次表面散射（SSS）与双波瓣植被透射** | Burley Diffusion / Jimenez 可分离 SSS / *Horizon* | 屏幕空间深度自适应扩散（冰雪、粘液、蜂蜜、蜡、生物皮肤）+ 树叶/草丛/花瓣/农作物逆光太阳叶脉翠绿透射。 |
| 6.3 | **薄膜干涉虹彩（Thin-Film Iridescence）** | Belcour & Barla (SIGGRAPH 2017) | Airy 反射相位差频域解析积分至 RGB，用于**物理化附魔流光**、紫水晶簇、海晶石、带釉陶瓦与水面微油膜。 |
| 6.4 | **微纤维绒毛逆反射（Charlie / Microflake Sheen）** | Estevez & Kulla (SIGGRAPH 2017) | 赋予羊毛、地毯、苔藓块、菌丝与覆尘表面真实的掠射角柔和天鹅绒边缘反光。 |
| 6.5 | **双层清漆（Clearcoat）与各向异性拉丝金属** | Burley Clearcoat / Anisotropic GGX | 磨制黑石/花岗岩、涂蜡铜块、拉丝铁块与釉面方块的独立双粗糙度高光波瓣。 |
| 6.6 | **离散微表面实时晶粒闪烁（Microfacet Glints）** | Zirr & Kaplanyan (SIGGRAPH 2016) / Deliot & Belcour (2023) | 在像素导数足迹内按二项分布统计数百万微晶面反射概率，让新雪冰晶、沙漠石英砂、紫水晶与深板岩矿脉随视角移动闪烁出物理一致、绝不走样的璀璨星点。 |
| 6.7 | **体素阶梯 / 视差遮蔽映射（POM + 深度偏移 + 自阴影）** | Quadric POM + Voxel-Stepped Relief Mapping | 基于 `_n.a` 高度图做平滑视差或像素风微体素阶梯步进，输出精确像素深度与接触自阴影，并与雨水填平砖缝凹槽无缝联动（可开关）。 |

### 3.7 基于物理的大气散射、天体与夜空光学

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 7.1 | **Hillaire 多重散射行星大气与空气透视系统** | Sébastien Hillaire (EGSR 2020) / *UE5* / *GT7* (GDC 2023) | `Transmittance` + `Multi-Scattering` + 每帧动态 `Sky-View` + `32³` `Aerial Perspective` 四级流水线，完整建模**瑞利散射 + 米氏气溶胶 + 臭氧层 Chappuis 吸收带**（还原纯正紫金晚霞与 32 视距远山空气透视）。 |
| 7.2 | **地球阴影带（维纳斯带）与云山大气遮蔽光束** | Shadowed Sky-View Integration | 将行星曲率本影、体积云影与远山高度场遮蔽接入天空与空气透视积分，呈现日落后东方地平线的粉紫维纳斯带与破云耶稣光。 |
| 7.3 | **物理天体（临边昏暗/真实月相地照）与夜空体积极光** | 天体光度学 + 3D 磁力线幕布极光步进 | 太阳临边昏暗；月亮作为 3D 球体受真实 `sun_direction` 照明呈现连续盈亏与微弱地球反照；黑体色温星表大气闪烁；寒冷群系夜晚在高层大气步进卷曲幕布 SDF 渲染**动态体积极光（Aurora）**并照亮雪原夜空。 |
| 7.4 | **下界与末地物理介质重参数化** | 统一体积传输多维度配置 | 下界启用浓密火山灰米氏散射、热黑体环境辉光与热浪折射；末地启用深空各向异性星云与紫颂微光散射。 |

### 3.8 基于物理的高空体积云（Nubis³ 路线）

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 8.1 | **多尺度天气图云场与 SDF 距离场跳空加速** | Guerrilla *Horizon* **Nubis / Nubis³** (SIGGRAPH 2017–2023) | 2D `Weather Map` 驱动积云/层积云/雷暴砧状积雨云 + 高空卷云层；3D `Perlin-Worley` 基底 + `Curl-Worley` 旋度侵蚀；生成低分辨率 **SDF 距离场**跳过空白天空，完整支持鞘翅冲上云霄**无缝穿云飞行（Fly-Through）**。 |
| 8.2 | **双波瓣相函数与多八度内散射近似** | Magnus Wrenninge / Andrew Schneider *Nubis³* | 双波瓣 HG/Draine 相函数（向阳亮银边）+ 3–4 阶消光递减多重散射八度 + 地面反照率弹射，还原厚云核心洁白蓬松内发光与柔和灰蓝云底。 |
| 8.3 | **云影透射图（CloudShadowMap）与时空上采样** | Frostbite / Decima | 太阳正交指数透射率图同时投射至大地、大气与体积雾；主视线分帧棋盘格步进 + 深度感知时空重建。 |

### 3.9 视锥体积雾、异质雾与沉玉谷式山涧流体云海

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 9.1 | **Froxel 全光源耦合视锥体积雾** | Bart Wronski *AC4* / Frostbite / *Alan Wake 2* | `160×90×128` 对数深度 Froxel 网格 + 4D 时域重投影，统一积分 VSM 太阳阴影、云影、`Surface Cache` 环境光与 **Clustered 数百局部火把/岩浆/传送门点面光源**。 |
| 9.2 | **局部异质雾体积（Local Fog Volumes）** | *UE5.3+ Local Fog Volumes* / *Death Stranding* | 解析/体素化注入沼泽瘴气、瀑布水雾团、繁茂洞穴孢子雾与岩浆热烟。 |
| 9.3 | **沉玉谷式地形山涧云海与实时 2.5D 浅水气团流体模拟** | *《原神》4.4 沉玉谷 Global Far Fog* + **桌面实时 2.5D 浅水方程** | 在顶视地形高度 Clipmap 上实时求解 `512²–1024²` 2.5D 浅水云雾厚度与绕山速度场：低谷自然汇流蓄满翻涌云海、漫过山垭倾泻瀑布云、遇孤峰绕流起涡旋、鞘翅掠过划开尾迹，近接 `Froxel` 远接 `32+` 区块空气透视。 |

### 3.10 全局风场、动态天气与环境表面物理交互

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 10.1 | **全局 3D 旋度风场与实体尾流** | *Ghost of Tsushima* (GDC 2021) / *AC Shadows* (GDC 2025) | 主风向 + 行进阵风波包 + 3D Curl 湍流 + 玩家/爆炸冲量场，**一源同步驱动**体积云、山涧云海、麦浪草海、分层树冠摇曳、旗帜、水面风浪与倾斜雨丝。 |
| 10.2 | **顶视遮挡物理雨水浸润、孔隙变暗与积水涟漪** | Sébastien Lagarde / Insomniac *Spider-Man* / *RDR2* | 顶视 `RainOcclusionMap` 确保屋檐与洞内绝对干燥；露天多孔方块按孔隙率物理变暗并降低粗糙度；平坦凹陷处（优先填满 POM 砖缝）积起镜面水洼，由 2D Compute 波方程模拟雨滴同心圆涟漪与放晴渐干。 |
| 10.3 | **动态积雪覆盖与持久足迹/爆炸形变场** | *RDR2* / *Horizon: Frozen Wilds* / *God of War* | 降雪对露天朝上表面叠加柔滑积雪 Slab（法线圆滑 + SSS + 冰晶 Glints），围绕玩家维护滑动 `R16F` 顶视形变高度图，实时压出带侧光微阴影的玩家/生物脚印与爆炸坑。 |
| 10.4 | **GPU 碰撞飞溅雨雪粒子与雷暴闪电全局照明** | Frostbite Weather / *Forza Horizon 5* | 数万 GPU 雨雪粒子与 `RainOcclusionMap` / `MainDepth` 碰撞派生台阶与水洼飞溅水花，雨丝受路灯前向散射照亮；闪电作为高强动态线段光源瞬间穿透积雨云内部并向地面与体积雾投出锐利长影。 |

### 3.11 物理水体、焦散、反射与高阶无序半透明

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 11.1 | **单层物理水体（SingleLayerWater）与 2D 浅水交互波** | *UE5 SingleLayerWater* / *Sea of Thieves* (JonSWAP FFT) | 水面单遍按真实水深执行 **Beer-Lambert RGB 光谱吸收**与水体内散射浑浊度；多频段 FFT 风浪叠加玩家/船只周围 **Compute 2D 浅水波方程（涉水涟漪与船尾波）** 及岸边白沫；水下无缝切换全反射临界角（Snell's Window）与水下体积介质。 |
| 11.2 | **实时水下折射焦散（Jacobian Caustics）与水下光束** | 波法线雅可比散度投影 + Froxel 水下光柱 | 计算波动水面折射光线在河床上的偏导数雅可比汇聚密度（含轻微色散）并受太阳阴影调制，在浅海珊瑚礁与溪流底投出跃动焦散网纹。 |
| 11.3 | **随机屏幕空间反射（SSSR）+ Surface Cache 屏外无缝兜底** | *AMD FidelityFX SSSR* / Stachowiak / *Tiny Glade* | VNDF 重要性采样 GGX + Hi-Z 层次追踪 + 时空方差降噪；当射线飞出屏幕或被前景遮挡时，**无缝移交 `64-bit` 体素位掩码 + `Surface Cache` 与 `Sky-View LUT` 续追**，彻底根除低头看水面反射整片黑边的顽疾。 |
| 11.4 | **粗糙度感知模糊折射与自适应体素无序半透明（AVBOIT）** | Michał Drobot *Call of Duty* (SIGGRAPH 2025 AVBOIT) | 不透明画布粗糙度 Mip 链实现冰块与磨砂染色玻璃的物理毛玻璃折射；用 **Adaptive Voxel-Based OIT** 解决多层染色玻璃、密集烟雾与天气粒子的半透明排序穿插。 |

### 3.12 物理相机、纯 Compute 时域超分（TSR）与现代色彩科学

| # | 细分特性 / 算法 | GDC / SIGGRAPH / 3A 出处 | 核心桌面机制与 `luciora:titan` 复刻要点 |
| --- | --- | --- | --- |
| 12.1 | **纯 Compute 时域超分重建（TSR-Class Upscaling & AA）** | *UE5 TSR* (SIGGRAPH / GDC) / Decima | 解耦内部 `RenderSize <= DisplaySize`，Halton 抖动、高阶核历史采样、YCoCg 方差裁剪、**亚像素细几何历史保护**（专治草叶、铁栏杆、栅栏与树叶镂空糊化闪烁）及 `ReactiveMask` 联动，跨厂商纯 Compute 零黑盒依赖。 |
| 12.2 | **物理曝光（EV100）亮度直方图与浦肯野夜视效应** | Frostbite Physical Camera + 生理视觉模型 | 256 桶对数亮度直方图剔除极值点并执行非对称明暗瞳孔适应；极暗星夜/洞穴（`< 0.05 lux`）激活**浦肯野效应（Purkinje Shift）**生理青蓝偏移与暗部褪饱和。 |
| 12.3 | **能量守恒多尺度泛光、光圈衍射星芒与可选镜头光学** | Jimenez Dual-Filter Bloom / 光圈衍射核 | 防闪烁降采样 + 帐篷核能量守恒泛光；可选星芒衍射、仰望雨天微水滴、弥散圆景深与动态模糊（全 JSON 可开关）。 |
| 12.4 | **现代视图色彩变换（AgX / TonyMcMapface / PBR Neutral）** | Sobotka **AgX** / Stachowiak **TonyMcMapface** / **Khronos PBR Neutral** | 彻底告别高亮岩浆/火把/晚霞发生霓虹橘红色偏断层的旧版 ACES 拟合：提供 **AgX**（高光平滑褪饱和归白）、**TonyMcMapface** 与 **Khronos PBR Neutral**（忠实保留原版方块固有色相），预留 HDR10/scRGB 交换链。 |

---

## 4. 共享空间场复用表与六级由底向上施工战役

整套 54 项特性之所以能在单一管线内保持清晰内聚而非沦为补丁堆砌，核心在于**“一次构建底层空间场，多系统正交消费”**：

| 底层共享资产（一次性构建/增量维护） | 共同消费该资产的上层图形子系统 |
| --- | --- |
| **`CLUSTER_SOA` 热冷双流 + `R32_UINT` VisBuffer + 统一 Slab/G-Buffer** | Two-Phase Hi-Z 剔除、VSM 虚拟阴影光栅、`8×8` Tile 材质微内核分流、Bitmask GTAO/SSIL、Screen Probes、SSSR、水体深度吸收、TSR |
| **`4×4×4 = 64-bit` 稀疏体素占用位掩码 + 级联空间哈希 `Surface Cache`** | 无 RT 多跳漫反射 GI、体素锥粗糙镜面 GI、成百上千火把/面光源软硬阴影、SSSR 屏外反射无缝兜底 |
| **2D 顶视地形高度与天光遮挡 Clipmap** | 百区块远山日出日落阴影、沉玉谷式 2.5D 浅水山涧云海流体模拟、雨水室内外干湿遮挡、动态积雪覆盖与天光遮蔽 |
| **Hillaire 大气 LUT + `CloudShadowMap` + 全局 3D 旋度风场** | 物理天空、Nubis³ 高空体积云、Froxel 体积雾、山涧云海平流、麦浪与分层树冠风摆、水面波浪、倾斜雨雪粒子 |

按从地基到穹顶的工程因果依赖，全路线划分为 **6 个可独立交付验收的纵向战役（`Tier 1 → Tier 6`）**：

1. **Tier 1 · 管线立名、双前端统一表面地基、物理大气与现代色彩科学**
   - 封板提交 LC `70ab8066b` 锁文件，将 `luciora:modern` 全面更名为 **`luciora:titan`**（`TitanWorldPipeline`）；
   - 落地 `CLUSTER_SOA` 热冷双流打包 + **L3 `R32_UINT VisBuffer` Compute 材质解析 & 外部/刚体直写统一 G-Buffer** + `8×8` Tile 材质位掩码分流 + 真世界像素级 AOV 检视；
   - 点亮类 Substrate 基础层（含 Turquin 多散射能量补偿）、**Hillaire 多重散射物理大气**（含臭氧晚霞、物理日月与黑体星空）以及 **对数直方图自动曝光 + 能量守恒泛光 + AgX / TonyMcMapface / Khronos PBR Neutral** 色彩管线。
2. **Tier 2 · 下一代多尺度光栅阴影与位掩码近场遮蔽**
   - 开放 L3 360° 非主视锥常驻区段集，落地 Two-Phase Hi-Z / Cluster 锥体剔除；
   - 一步到位建成 **VSM 虚拟阴影图（静态区块页跨帧缓存）+ PCSS 物理半影 + 屏幕空间接触微阴影 + 百区块高度场地平线长影**；
   - 落地 **Visibility Bitmask GTAO / SSIL**（薄植物零黑晕 + 近场色溢 + Bent Normal）、法线锥微阴影与 GTSO 镜面防漏光。
3. **Tier 3 · 纯 Compute 时域超分（TSR）与高阶微观材质光学全开**
   - 落地解耦内部渲染分辨率的 **纯 Compute TSR**（含草叶/栅栏细几何保护与 `ReactiveMask`）；
   - 在稳定时域底座上全量解锁 **植被/冰雪 SSS、Belcour 附魔/水晶薄膜干涉、羊毛苔藓 Sheen、清漆/各向异性金属、新雪/石英/矿脉离散微表面闪烁 Glints 与可选体素阶梯 POM**。
4. **Tier 4 · 无硬件 RT 空间哈希 `Surface Cache` 全局光照与万级面光源直接光**
   - 在 L3 构网封口期产出 `4×4×4` `64-bit` 稀疏体素占用位掩码与解析发光面注册表；
   - 落地 **Unity 式级联空间哈希 `Surface Cache` + 屏幕探针桥接 + 近场 Radiance Cascades + 体素锥粗糙镜面 GI**；
   - 落地 3D Clustered 光源裁剪、**LTC 矩形多边形面光源**（荧石带/岩浆池/传送门）与 **MegaLights / ReSTIR DI 随机带阴影多光源直接采样**。
5. **Tier 5 · Nubis³ 高空体积云、沉玉谷式 2.5D 流体山涧云海与水体/反射/AVBOIT**
   - 落地 **Nubis³ 多尺度体积云**（SDF 跳空、多八度内发光、`CloudShadowMap` 云影流淌、鞘翅无缝穿云）；
   - 落地全光源耦合 `Froxel` 体积雾、局部异质雾、夜空体积极光及 **沉玉谷式 2.5D 浅水流体山涧云海模拟**；
   - 落地 **SingleLayerWater**（Beer-Lambert 光谱吸收 + FFT 风浪 + 2D 浅水交互波 + 岸边白沫）、水下雅可比折射焦散、**SSSR（带 `Surface Cache` 屏外无黑边兜底）** 以及毛玻璃粗糙度折射 / **AVBOIT 自适应体素无序半透明**。
6. **Tier 6 · 全局 3D 风场与动态天气世界交互大闭环**
   - 落地 **全局 3D 旋度风场**（一源统驱高空云、山涧云海、草浪树冠、水波与雨雪）；
   - 落地顶视 `RainOcclusionMap` 物理雨水浸润、孔隙变暗、动态水洼与 2D 波方程雨滴涟漪；
   - 落地动态积雪覆盖与持久滑动窗口足迹/爆炸形变高度图、GPU 碰撞飞溅雨雪粒子、穿透体积云与全局阴影的雷暴闪电照明及浦肯野生理夜视效应。
