# `luciora:titan` · Tier 1 实施计划：立名、双前端统一表面层、物理大气与现代色彩科学

本文是 [2026-12-27-titan-desktop-pipeline-blueprint.md](2026-12-27-titan-desktop-pipeline-blueprint.md) 确立桌面重装管线总蓝图后的**第一阶段（Tier 1）文件级实施计划**。归档时尚未执行代码变更，文中列出的所有单测、验证层与跑图门禁均为待执行验收标准。

---

## 1. 阶段目标与工程边界

- **核心交付物**：
  1. 将过渡实验管线 `luciora:modern` 全栈更名为 **`luciora:titan`**（`TitanWorldPipeline`，GPU ABI 82），并按需接通 Luisa `Volume3D` / `RWVolume3D` 三维纹理绑定；
  2. 在 [terrain_packer.h](../../../native/src/core/terrain_packer.h) 一步到位落地无需后续推倒重来的 **`TITAN_CLUSTER_SOA` 64-Quad 定长簇热冷双流打包**（单跳几何热流 + 零 UV 量化损失去重字典 + `< 50 B/Quad` 低显存占用）；
  3. 建成按正交能力自动分流的**双前端汇一表面层**（纯原版 L3 `R32_UINT VisBuffer` 零过绘制 Compute 解析 + 可替换刚体 `Direct G-Buffer` 含部件运动矢量 + 未声明可替换的 `0A` 保底前向汇合）与 **`8×8` Compute Tile 材质位掩码分流**；
  4. 点亮 **Turquin 多散射能量补偿基础分层 PBR**、**Hillaire 四级多重散射物理大气**（含臭氧层晚霞吸收带、`32³` 三维空气透视体、物理日月相与黑体星空及三维度介质参数），以及**跨帧对数亮度直方图自动曝光、能量守恒物理泛光、AgX / TonyMcMapface / Khronos PBR Neutral 现代视图变换与 13 项逐像素真世界表面 AOV**。
- **硬性边界**：
  - `external/LuisaCompute` 与 `external/RadRay` 保持 **0 改动**；
  - `luciora:vanilla` 与 `luciora:passthrough` 的几何布局、按需提取门控与帧率保持 **0 变动**；
  - 严守 [AGENTS.md](../../../AGENTS.md)：C++ 新增单元保持 `.h`/`.cpp` 同名 1:1 配对、无二段式 `Init`（可失败资源统一 `static Create(...)` + 局部 RAII）、除 `native/src/shader/*_shaders.cpp` 等授权单元外禁止 `using namespace`、适配器边界头 `*_shaders.h` 保持零 `<luisa/...>` 依赖；下层渲染逻辑仅消费正交能力位（`LUCIORA_CAP_*`），绝不判断第三方模组身份。

```mermaid
flowchart LR
    subgraph PREP["异步预备 & 大气 LUT (Compute)"]
        TURQ["Turquin 多散射 LUT (32x32)\n+ Transmittance (256x64)\n+ MultiScattering (32x32)"]
        SKYV["Sky-View LUT (192x108)\n+ Aerial Perspective 3D (32x32x32)"]
        TURQ --> SKYV
    end

    subgraph FE["正交能力双前端 -> 唯一统一表面层"]
        VB["L3 地形 (TITAN_CLUSTER_SOA)\n单次 Bindless MDI 写\nR32_UINT VisBuffer + MainDepth"]
        VBR["Titan.VisBufferResolve (Compute)\n0% 过绘制解析重心导数 & TBN\nSampleGrad 写 GBufferA/B/C + Velocity"]
        RIG["可替换刚体 (Rigid + PoseHistory)\nEarly-Z 直写 GBufferA/B/C + Velocity"]
        TILE["Titan.TileClassify (Compute 8x8)\nWaveActiveBitOr 产出 TileMaterialMask"]
        VB --> VBR --> TILE
        RIG --> TILE
    end

    subgraph LIT["分块物理着色、0A/半透明与显示解析"]
        DEFER["Titan.DeferredLighting (Compute)\n按 Tile 材质掩码解算 Slab PBR\n+ 日月天光 + 3D 空气透视 -> HdrColor"]
        FWD0A["0A 未替换不透明 & 保序半透明/粒子\n在 (HdrColor, Reactive, MainDepth) 叠加"]
        POST["直方图自动曝光 + Dual-Filter 物理泛光\n+ AgX / TonyMcMapface / PBR Neutral\n或 13 种真世界像素 AOV -> Mirror"]
        DEFER --> FWD0A --> POST
    end

    SKYV --> DEFER
    TILE --> DEFER
```

---

## 2. 增量施工步骤与文件级变更清单（`Step 0 → Step 5`）

### Step 0：封板 `luciora:vanilla` 与 LuisaCompute `70ab8066b` 基线

1. 将工作树已实测通过的 [dependencies.lock.json](../../../dependencies.lock.json)（对齐 LuisaCompute `70ab8066bdd34ae943710462ec6563130eae50e3`）与 `luciora:titan` 历史设计文档先行独立提交封板，锁定 `luciora:vanilla` 性能基线，确保 Tier 1 代码变更清晰隔离。

---

### Step 1：`luciora:modern` → `luciora:titan` 全栈更名（GPU ABI 82）与 `Volume3D` 接线

#### 1.1 管线重命名与 ABI 对齐
- **C ABI 头与校验**：
  - [gpu.h](../../../native/include/luciora/gpu.h)：推进 `LUCIORA_GPU_ABI_VERSION` `81u → 82u`；将 `LUCIORA_GPU_TERRAIN_LAYOUT_MODERN_CLUSTER_SOA` 更名为 `LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA = 2u`；
  - [bridge.h](../../../native/include/luciora/bridge.h)：在 `luciora_terrain_format` 枚举末尾新增 `LUCIORA_TERRAIN_TITAN_CLUSTER_SOA = 2u`（保持场景 ABI v12 全部结构体尺寸与字段偏移不变）；
  - 同步更新 [gpu_abi.c](../../../native/tests/gpu_abi.c)（校验 `renderers[2].id == "luciora:titan"` 及版本号 `82`）、[NativeManifest.java](../../../src/client/java/dev/luciora/bridge/NativeManifest.java) 与 [ExtractionProfile.java](../../../src/client/java/dev/luciora/diagnostics/ExtractionProfile.java)（`TERRAIN_LAYOUT_TITAN_CLUSTER_SOA`）。
- **Native 管线与着色器单元迁移（严守 `.h`/`.cpp` 1:1 配对）**：
  - 将 [modern_world_pipeline.h](../../../native/src/world/modern_world_pipeline.h) / [modern_world_pipeline.cpp](../../../native/src/world/modern_world_pipeline.cpp) 迁移为 `native/src/world/titan_world_pipeline.{h,cpp}`（`TitanWorldPipeline`）；
  - 将 [modern_pipeline_shaders.h](../../../native/src/shader/modern_pipeline_shaders.h) / [modern_pipeline_shaders.cpp](../../../native/src/shader/modern_pipeline_shaders.cpp) 迁移为 `native/src/shader/titan_pipeline_shaders.{h,cpp}`（着色器 ID 统一迁至 `"luciora:titan/*"`），同步更新 [rhi.cmake](../../../native/cmake/rhi.cmake)、[world_pipeline_registry.cpp](../../../native/src/world/world_pipeline_registry.cpp) 与 [AGENTS.md](../../../AGENTS.md) 中的适配器边界头列表。
- **Java 配置单测与 Python 工具链同步**：
  - 更新 [LucioraConfigTest.java](../../../src/test/java/dev/luciora/client/config/LucioraConfigTest.java) 与 [PipelineConfigsTest.java](../../../src/test/java/dev/luciora/client/config/PipelineConfigsTest.java)；
  - 更新 [rhi_audit.py](../../../tools/rhi_audit.py)、[scene_gate.py](../../../tools/scene_gate.py) 及 [test_benchmark.py](../../../tools/tests/test_benchmark.py)、[test_tooling_guards.py](../../../tools/tests/test_tooling_guards.py)、[test_clean_temp.py](../../../tools/tests/test_clean_temp.py) 中的 `"modern"` 管线标识为 `"titan"`。

#### 1.2 Pull-Only 接通 `Volume3D` / `RWVolume3D` 三维纹理绑定
为支撑 Step 4 的 Hillaire `32×32×32` 三维空气透视体（以及后续 Tier 4–6 的体素锥、体积云、Froxel 雾与 3D 风场），在现有编译器绑定层做最小正交扩展：
- [luisa_compiler.h](../../../native/src/shader/luisa_compiler.h) / [luisa_compiler.cpp](../../../native/src/shader/luisa_compiler.cpp)：新增 `LuisaParamKind::{Volume3D, RWVolume3D}`、`LuisaBindingRole::{Texture3D, RWTexture3D}` 与 `LuisaVolume3DTag<T>` / `LuisaRWVolume3DTag<T>`，递增 `kLuisaCacheFormatVersion`（`3u → 4u`）；
- [luisa_dsl_compile.h](../../../native/src/shader/luisa_dsl_compile.h) / [luisa_dsl_compile.cpp](../../../native/src/shader/luisa_dsl_compile.cpp)：接通 `luisa::compute::Volume<T>` / `VolumeVar<T>` 的只读采样与 `write`；
- [luisa_program.h](../../../native/src/program/luisa_program.h) / [luisa_program.cpp](../../../native/src/program/luisa_program.cpp) 与 [luisa_pass.h](../../../native/src/pipeline/luisa_pass.h) / [luisa_pass.cpp](../../../native/src/pipeline/luisa_pass.cpp)：支持 `TextureDimension::Dim3D` 的 RDG 读写资源声明与 `ShaderParameterSet` 绑定；
- [luisa_rhi.cpp](../../../native/tests/luisa_rhi.cpp)：新增 3D Compute 写入 + 3D 三线性采样内核的 DXIL 与 SPIR-V 双端官方校验器单测。

---

### Step 2：`TITAN_CLUSTER_SOA` 64-Quad 定长簇热冷双流打包

在 [terrain_packer.h](../../../native/src/core/terrain_packer.h) / [terrain_packer.cpp](../../../native/src/core/terrain_packer.cpp) 中实现 `LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA`（零 Java 构网改动，直接复用后台 FFM `PackTerrainLayer` 封口通道）：

#### 2.1 兼顾“单跳几何热流 + 零 UV 精度损失 + 低显存占用”的混合 SoA 区段布局
吸取此前平铺 `80 B/Quad` 导致显存翻倍的教训，采用 **平铺单跳热冷流 + 区段级去重全精度 UV 字典 + 64-Quad 簇表** 的 `16B (uint4)` 对齐四段式连续切片（32 视距均摊总体积仅 **`~49.8 Bytes/Quad`**）：

| 段序 | 名称与步长 | 区段内 `uint4` 偏移 | 精确字段编码（`16B` 对齐） | 访问阶段 |
| --- | --- | --- | --- | --- |
| **段 1** | **`HotGeometryStream`**<br>`32 B/Quad` (`2 × uint4`) | `face_texel_offset`<br>(`= byte_offset / 16`) | 4 个角点各 `8B (uint2)`：低 48 位存合并网格偏移后的 16-bit 定点局部坐标 `(qx, qy, qz)`（范围 `[-8, +24]`，精度 `0.488 mm`）；4 个角点剩余的高 16 位合起来（共 `64 bit`）无损存入 `uint32 dictQuadIndex` 与**剥离了原版假方向 `CardinalLighting (a.z)` 的纯净群系/流体基色 `baseColorRgba8 (a.y)`**。 | `SOLID` VisBuffer VS（**单跳直读，0 字典追逐**）、后续 VSM 阴影 VS、Compute 重心解析 |
| **段 2** | **`ColdShadingStream`**<br>`16 B/Quad` (`1 × uint4`) | `face_texel_offset + 2 * N` | `x`: `(pbr_flags << 16) \| material_id` (`b.z`)；<br>`y`: 四角纯体素 `pure_voxel_ao` (`b.w`, `4 × UNORM8`)；<br>`z, w`: 四角无损 16-bit 平滑光照 `lightmap`（`blockLight8 \| skyLight8`）。 | **仅**在 `VisBufferResolve` Compute 中按最终屏幕可见像素拉取（0% 过绘制） |
| **段 3** | **`UVTintDict`**<br>`48 B/唯一模型面` (`3 × uint4`) | `baked_texel_offset`<br>(`= face_texel_offset + 3 * N`) | 保留区段去重后的四角原生 IEEE `float32 × 2` 图集 UV（`32B`，在 `8192²–16384²` 高清图集上 **0 量化误差**）+ 四角可选 FRAPI `extendedColor` `RGBA8` 染色（`16B`）。典型区段仅约 `1.4 KiB`，常驻 GPU L1 Cache。 | `CUTOUT` Alpha Test 与 `VisBufferResolve` `SampleGrad` |
| **段 4** | **`ClusterTable`**<br>`16 B/Cluster` (`1 × uint4`) | `baked_texel_offset + 3 * dictCount` | 对 `SOLID` / `CUTOUT` 按 7 朝向桶切分为 `<= 64 Quad` 的定长簇：存量化簇 `AABB`（`12B`）与 `(startQuad:20 \| quadCountMinus1:6 \| bucketNormalCone:6)`（`4B`），均摊仅 `0.25 B/Quad`。 | Tier 1 VisBuffer 簇寻址，并为 Tier 2 Hi-Z/VSM GPU 簇剔除直接就位 |

- **半透明零改动兼容**：`LUCIORA_TRANSLUCENT` 层严格保持输入 `0..N-1` 的 Quad 槽位序号不变，天然兼容原版后台线程 `Index-Only Resort`。
- **同步校验与单测**：
  - 更新 [visible_scene.cpp](../../../native/src/core/visible_scene.cpp) `Valid()` 与 [scene_sink.cpp](../../../native/src/scene/scene_sink.cpp) `DecodeLayer()` 精确校验 `LUCIORA_TERRAIN_TITAN_CLUSTER_SOA` 字节尺寸与 `16B` 偏移不变量；
  - 在 [visible_scene_test.cpp](../../../native/tests/visible_scene_test.cpp) 新增 `TITAN_CLUSTER_SOA` 打包/解包精度、纯净去 `brightness` 基色还原、64-Quad 跨桶切分及异常尺寸拒绝单测；
  - 在 [world_pipeline_registry.cpp](../../../native/src/world/world_pipeline_registry.cpp) 将 `"luciora:titan"` 切换至 `LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA`。

---

### Step 3：按正交能力分流的双前端统一表面层与 `8×8` Tile 材质分类

严格依据 `WorldNode` 的正交能力位（零模组身份判断）将场景几何汇入唯一桌面表面契约：

#### 3.1 桌面统一表面缓冲契约（Unified Surface Targets）
由 `TitanWorldPipeline` 在 RDG 内全权创建并持有：
- **`VisBuffer`（`R32_UINT`）**：仅 L3 受管不透明地形使用；清零为 `0u`（未命中 L3 地形），命中像素编码 `((clusterFrameIndex + 1u) << 6u) | (quadInCluster & 63u)`（支持单帧最高 **6,710 万簇**）。
- **`GBufferA`（`RGBA8_UNORM`）**：线性化 `BaseColor / Albedo RGB` + 合成局部遮蔽 `CombinedAO`（纯体素 AO × 贴图 AO）。
- **`GBufferB`（`RGBA16_UINT`）**：`x, y` 存有符号八面体编码的着色世界法线（`16-bit × 2`）；`z` 存有符号八面体几何面法线（`8-bit × 2`，专供后续阴影法线偏移与 GI 探针贴附防漏光）；`w` 存 `PerceptualRoughness (8b) | ReflectanceOrMetallic (8b)`。
- **`GBufferC`（`RGBA16_UINT`）**：`x` 存精确 `MaterialID (16b)`；`y` 存 `Archetype (4b) | SurfaceFlags (4b: ValidSurface / IsMetallic / HasSubsurface / IsFoliage) | SubsurfaceOrPorosity (8b)`；`z` 存 `BlockLight (8b) | SkyLight (8b)`；`w` 存 `FP16 EmissiveScale`。
- **`VelocityBuffer`（`RG16_FLOAT`）**：屏幕 UV 空间精确帧间运动矢量（静态地形由 `Environment` 当帧/上帧相机矩阵与双精度位移差解析求得，刚体部件由 `PoseHistory` 求得）。
- **`TileMaterialMask`（`R32_UINT`，尺寸 `ceil(W/8) × ceil(H/8)`）**：每 `8×8` 像素块的材质与路径位掩码（含 `BIT_SKY`、`BIT_PRELIT_0A`、`BIT_STANDARD_PBR`、`BIT_METALLIC`、`BIT_FOLIAGE_SSS`、`BIT_EMISSIVE`）。

#### 3.2 四路正交几何路由与 Compute 解析
1. **路径 1 —— 纯原版 L3 不透明地形（`ManagedTerrain` `SOLID` / `CUTOUT`，具备 `CAP_RESIDENT_360_SCENE & CAP_SHADER_REPLACEABLE`）**：
   - 扩展 [world_renderer.h](../../../native/src/world/world_renderer.h) / [world_renderer.cpp](../../../native/src/world/world_renderer.cpp) 提供 `TitanClusterInstance`（记录每 64-Quad 活跃簇的相对相机原点、Bindless 页槽、`Hot/Cold/Dict` 偏移与淡入系数）及单次 Bindless MDI **VisBuffer 光栅入口**：
     - `SOLID`：VS 仅单跳读 `HotGeometryStream`，PS 零纹理采样直写 `R32_UINT VisBuffer` + `MainDepth`；
     - `CUTOUT`：PS 仅采样 `BlockAtlas.a`（支持 RGSS 亚纹素裁剪）通过后写 `R32_UINT VisBuffer` + `MainDepth`，被遮挡叶片零法线/高光贴图带宽开销。
   - **`Titan.VisBufferResolve`（Compute Pass，`[numthreads(8, 8, 1)]`）**：
     - 对 `vis != 0` 的存活像素，读取对应簇与 Quad 的 4 个热流角点，投影至裁剪空间并在共享对角线 `c0 → c2`（与 [quad_indices.cpp](../../../native/src/core/quad_indices.cpp) `(0,1,2)/(2,3,0)` 严格一致）两侧求解**透视校正解析重心坐标 `(λ0, λ1, λ2)` 与屏幕空间解析偏导数 `(duv/dx, duv/dy)`**；
     - 用双对角线叉乘 `normalize(cross(p2 - p0, p3 - p1))` 求精确几何面法线，结合 `GpuMaterialTable` 的 `upward_normal_weight` 修正十字草法线，构建解析切线基 TBN；
     - 拉取 `ColdShadingStream` 与 `UVTintDict`，以 `SampleGrad` 采样 `BlockAtlas`、`_n`（LabPBR/OldPBR 切线法线 XY + 贴图 AO）与 `_s`（粗糙度、金属度/`F0`、孔隙/次表面、自发光），合并 `GpuMaterialTable` 回退默认值写出 `GBufferA/B/C`、`VelocityBuffer` 与 `ReactiveMask`。
2. **路径 2 —— 可替换刚体实体（`SemanticKind::Rigid`，具备 `CAP_SHADER_REPLACEABLE & CAP_VERTEX_POSITION_KNOWN`）**：
   - 在 [immediate_draw.h](../../../native/src/pipeline/immediate_draw.h) / [immediate_draw.cpp](../../../native/src/pipeline/immediate_draw.cpp) 增加只读纹理路由访问器（按 `WorldDraw` 记录的 `Atlas` / `Overlay` / `Light` 路由槽提取源纹理句柄与采样器参数，不破坏原始 `Record` 回放能力）；
   - 新增 `native/src/world/titan_rigid_gbuffer.{h,cpp}`：在 `VisBuffer` 光栅完成后，借 `MainDepth`（`GreaterEqual` Early-Z 深度测试与写入）将可替换刚体批次直接光栅化写入 `GBufferA/B/C` + `VelocityBuffer`（利用 `luciora_rigid_instance_desc` 的 `world_rel_matrix` 与 `prev_world_rel_matrix` 输出部件级精确动态运动矢量，并完整保留受击变红/闪烁 `packed_overlay` 与 `alphaCutoff` 语义）。
3. **路径 3 —— 未声明 `CAP_SHADER_REPLACEABLE` 但满足 `0A` 的不透明绘制（含 Sodium `VK_INDIRECT` 外部地形与第三方自定义着色器模组方块/实体）**：
   - 核查 [WorldScene.java](../../../src/client/java/dev/luciora/client/WorldScene.java) 与 [LucioraPipeline.java](../../../src/client/java/dev/luciora/client/renderpearl/LucioraPipeline.java)，外部地形使用其自有顶点着色器解压私有 20B 顶点，正交能力位为 `CAP_SAFE_CANVAS_WRAP`（`0A`）。严守 [AGENTS.md](../../../AGENTS.md) 守则二与守则四（不逆向猜测外部私有构网与 VS 插值槽），保持 `0A` 线性画布包装直接重放至 `(HdrSceneColor, ReactiveMask, MainDepth)`；
   - 由于此类像素 `MainDepth > 0`（Reverse-Z 非天空）且 `GBufferC` 中 `ValidSurface == 0`，后续 `TileClassify` 自动将其识别为 `BIT_PRELIT_0A`：延迟光照阶段保留其原着色辐射度不重复打光，同时按其真实 `MainDepth` 正常叠加 **Hillaire 3D 空气透视大气散射、自动曝光、物理泛光与 AgX 色调映射**。
4. **路径 4 —— `0B` 冲突帧（`!frame.HasClaimableCanvas()`）**：
   - 维持整帧 `Mirror` 原样 LDR 无损直通保底。
5. **`Titan.TileClassify`（Compute Pass，`[numthreads(8, 8, 1)]`）**：
   - 读取 `GBufferC` 与 `MainDepth`，通过 `Shared<uint32_t>` 组内原子或 `warp_active_bit_or` 聚合写出每 Tile 的 `TileMaterialMask`。

---

### Step 4：Turquin 多散射基础分层 PBR 与 Hillaire 四级多重散射物理大气

新增 1:1 配对模块 `native/src/world/titan_atmosphere.{h,cpp}` 与着色器集 `native/src/shader/titan_atmosphere_shaders.{h,cpp}`、`native/src/shader/titan_lighting_shaders.{h,cpp}`：

#### 4.1 Hillaire 行星多重散射大气与多维度介质（EGSR 2020）
- **四级 LUT 与 3D 体积流水线（`TitanWorldPipeline` 持久持有跨帧不变表、RDG 每帧更新动态表）**：
  1. `Transmittance LUT`（`256 × 64`，`RGBA16_FLOAT`）：积分行星大气顶层至任意高度与天顶角的光学厚度（**瑞利分子散射 + 随 `rain_level`/`thunder_level` 动态增厚的米氏气溶胶 + 臭氧层 Chappuis 吸收带**——确保黄昏呈现纯正的金橙与紫罗兰晚霞而非发绿）；仅在大气参数变更时重算；
  2. `Multi-Scattering LUT`（`32 × 32`，`RGBA16_FLOAT`）：各向同性无穷阶大气多重散射传输表，解决单次散射背光天空与地平线过暗问题；
  3. `Sky-View LUT`（`192 × 108`，`RGBA16_FLOAT`，每帧 Compute 更新）：非线性地平线加密经纬参数化，按当帧 `sun_direction` / `moon_direction` 实时积分全天穹辐射率与地球本影（维纳斯带 Belt of Venus）；
  4. `Aerial Perspective 3D Volume`（`32 × 32 × 32`，`RGBA16_FLOAT`，每帧 Compute 写 `LuisaRWVolume3DTag<float>`）：围绕相机积分至最大视距的三维空气内散射与透射率。
- **物理天体与三维度自适应**：
  - **主世界**：天空像素（`MainDepth == 0`）采样 `Sky-View LUT`，叠加具有临边昏暗（Limb Darkening）的物理太阳圆盘、由当帧真实 `sun_direction` 与 `moon_direction` 夹角实时照亮的 **3D 球面月相（含微弱地球反照 Earthshine）** 及随天光亮度自然隐现的黑体色温星空；
  - **下界 / 末地 / 水下岩浆相机介质**：读取 `Environment.dimension_flags` 与 `camera_medium`，无主世界天体时自动切入维度专属各向异性体积散射参数（下界火山灰热黑体辉光、末地深空星云散射、水下/岩浆近距介质吸收），保证全维度零黑屏、零违和。

#### 4.2 Tile 分流 Slab PBR 直接与环境物理光照（`Titan.DeferredLighting` Compute）
- **Turquin 多散射 GGX 能量补偿**：管线初始化时生成 `32 × 32` `RG16_FLOAT` 方向反照率积分 LUT，对金属与电介质粗糙镜面执行多散射能量补偿（消除高粗糙度金属/石材变黑缺陷）。
- **按 `TileMaterialMask` 分支无发散解算**：
  - **直接光**：太阳 + 月亮方向辐射率经 `Transmittance LUT` 大气消光调制后执行能量守恒 GGX + Burley 漫反射；对 `BIT_FOLIAGE_SSS` 材质激活双波瓣叶片逆光薄透射；在 Tier 2 VSM 虚拟阴影落地前，以平滑重映射的 `SkyLight` 作为室外天体遮挡过渡因子；
  - **环境天光与方块局部光**：从 `Sky-View LUT` 实时归约半球天顶/地平球谐环境辐照度（乘以 `CombinedAO` 与粗糙度镜面遮蔽），叠加色温约 `2200 K` 的非线性物理 `BlockLight` 暖火光与材质自发光（`EmissiveScale`）；
  - **三维空气透视融合**：对所有非天空像素（含 `ValidSurface` 与 `BIT_PRELIT_0A`）按相机距离三线性采样 `Aerial Perspective 3D Volume` 合成消光与大气内散射写入 `HdrSceneColor`。

---

### Step 5：直方图自动曝光、能量守恒物理泛光、现代色彩变换与 13 项真世界 AOV

新增 `native/src/world/titan_post_process.{h,cpp}` 与 `native/src/shader/titan_post_shaders.{h,cpp}`：

1. **跨帧对数亮度直方图自动曝光（Auto-Exposure）**：
   - `TitanWorldPipeline` 持久持有跨帧 `ExposureState` 设备缓冲（进新世界或 `has_temporal_history == 0` 首帧立即收敛不闪白/闪黑）；
   - `Titan.LuminanceHistogram`（`16×16` LDS 256 桶对数亮度统计，中心测光加权）+ `Titan.AdaptExposure`（单线程组剔除暗部 10% / 高光极值 2% 后，按帧间真实时间差执行明适应快、暗适应慢的非对称平滑适应；支持配置关闭自动曝光退回固定手动 `exposureEv`）。
2. **能量守恒多级物理泛光（Dual-Filter Physical Bloom）**：
   - 5～6 级 Mip 降采样链（首级采用 13-Tap 双线性 + Karis 亮度加权抑制亚像素高光闪烁 Fireflies）与 `3×3` 帐篷核能量守恒上采样，仅让太阳反射、岩浆、发光矿石与灯芯产生柔和光学光晕（`bloomStrength` 默认 `0.04`，设为 `0` 时 RDG 自动零开销跳过）。
3. **现代显示视图变换（`Titan.DisplayResolve`）与 JSON 热配置扩展**：
   - 在 `<gameDir>/config/luciora-pipelines.json` 的 `"luciora:titan"` 对象下支持 `/luciora pipeline config` 秒级热调：
     - `"viewTransform"`：**`"agx"`（默认，高饱和岩浆/火光/夕阳平滑褪饱和归白无霓虹偏色）**、`"agx_punchy"`、`"tony_mc_mapface"`、**`"pbr_neutral"`（Khronos 2024 标准，1:1 保持原版贴图固有色相）**、`"aces"`、`"clamp"`；
     - `"autoExposure"`（布尔）、`"exposureEv"`（补偿 EV）、`"minEv"` / `"maxEv"`、`"bloomStrength"`、`"atmosphereTurbidity"`；
     - `"debugView"` —— 全部升级为**逐像素真实世界表面与管线内部状态检视**（共 13 项）：
       `"none"` · `"vis_clusters"`（64-Quad 簇伪彩热力图）· `"tile_classification"`（`8×8` Tile 材质路径掩码叠显）· `"albedo"` · `"world_normal"` · `"geometric_normal"` · `"roughness_metallic"` · `"ao"` · `"material_id"` · `"emissive_lightmap"` · `"motion_vectors"` · `"sky_aerial_lut"` · `"exposure_histogram"`。

---

## 3. 待执行验收门禁

| 验收维度 | 待执行检查与通过标准 |
| --- | --- |
| **静态规范与架构边界** | `.clang-format`、`.clang-tidy`、Checkstyle（零通配符导入）、[LayeringTest.java](../../../src/test/java/dev/luciora/architecture/LayeringTest.java) 单向包依赖与 `pytest tools/tests` 全绿；所有新增 Native 模块满足 `.h`/`.cpp` 1:1 配对且适配器边界 `.h` 零 `<luisa/...>` 依赖。 |
| **Native 编译器与打包单测** | Debug / Release CTest `gpu.abi`（v82）、`gpu.visible_scene`（含 `TITAN_CLUSTER_SOA` 正负例与精度）、`gpu.luisa_rhi`（含 `Volume3D/RWVolume3D` 及全部 `luciora:titan/*` 着色器双后端 DXIL/SPIR-V 官方校验器）、`gpu.spirv_dxil` 4/4 全过。 |
| **无 GPU 契约与打包自检** | Gradle `--offline check nativeTestDebug nativeTestRelease` 与发布包验证 `packageNativeMod verifyNativePackage` 通过。 |
| **双后端视觉、回退与验证层门禁** | 开启 D3D12 Debug Layer 与 Vulkan Validation Layer 运行 [scene_gate.py](../../../tools/scene_gate.py)：`0` 验证层错误/警告；`luciora:vanilla` 与 `luciora:passthrough` 保持既有黄金参考图 `MAE < 3.0`；`luciora:titan` 下 [ConflictProbe.java](../../../src/harness/java/dev/luciora/harness/ConflictProbe.java)（10 项含 `hot` 与 `blend` `0B` 回退）、刚体受击/半透明叠加、三维度切换及 `/luciora pipeline config` 切换全部 6 种色彩变换与 13 项世界 AOV 均即时生效无泄漏。 |
| **Tideworn 原地实测审计** | 在同一 [tideworn.json](../../../tools/benchmarks/tideworn.json) 原存档（严禁复制地图，固定同一预设命令）正反序复测：`luciora:vanilla` 对比 LC `70ab8066b` 基线零性能退化；采集并记录 `luciora:titan` Tier 1 在 D3D12 / Vulkan × 纯原版 L3（VisBuffer 路径）与 +Sodium（`0A` 兼容路径）下的分 Pass GPU 耗时与显存峰值基线。 |
