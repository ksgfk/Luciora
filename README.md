<p align="center">
  <img src="src/main/resources/assets/luciora/icon.png" alt="Luciora 标志" width="160">
</p>

# Luciora

Luciora 是 Minecraft 26.4.1 的 Fabric 客户端模组。Java 25 提取场景，C++20 接收器可独立校验元数据。可选的 D3D12 / Vulkan 后端经 RenderPearl 接收游戏命令，使用 LuisaCompute 编译内置着色器，由 RadRay 录制和提交绘制。原版区段可交给 Luciora 管理，外部地形保留自己的构网、可见性、着色器和批次顺序。

## 构建与启动

先准备 JDK 25、Python 3 和 Gradle/Loom 所需的本地缓存。Native 构建另需 CMake 3.25+、Ninja 和支持 C11 与 C++20 的工具链。Windows x86-64 支持 clang-cl 和 MSVC，Linux x86-64 支持 GCC 和 Clang。按需复制 `local.properties.example` 到本机的 `local.properties`，通过 `lucioraNativeToolchain` 选择编译器。

首次在已有 Gradle/Loom 缓存的机器上运行一次 `resolveOptionalMods`。它从 Modrinth 获取 Fabric 版 `mc26.4-0.9.4-fabric`，核对 [build.gradle](build.gradle) 固定的 SHA-512。编译后端选择钩子与测试驱动需要这份缓存。之后离线构建，默认的测试和游戏运行类路径不含 Sodium。只有显式传入 `-Dluciora.harness.sodium=true` 才向四个客户端运行任务添加这个模组。发布包仅声明可选依赖，不内嵌 Sodium。

```powershell
.\gradlew.bat resolveOptionalMods
.\gradlew.bat --offline check
.\gradlew.bat --offline nativeTestDebug nativeTestRelease
.\gradlew.bat --offline runClient
.\gradlew.bat --offline runClientNative
.\gradlew.bat --offline packageNativeMod verifyNativePackage
```

Linux 使用 `./gradlew`。`runClient` 可以独立运行 Java 提取器。`runClientNative` 构建并加载 Debug 主库。`nativeTestDebug` 通过 JUnit 和 FFM 校验 ABI、资源存活、切片范围、时序和朝向掩码，可以在无 GPU 的机器上运行。负例会输出预期的 native 诊断。`check` 包含 Java 架构、算法、Checkstyle 和 Python 打包测试。

### CMake 工程

在 IDE 中打开仓库根目录。[顶层 CMakeLists.txt](CMakeLists.txt) 和 [构建预设](CMakePresets.json) 统一管理 `native/` 下的 `luciora-scene` 和 `luciora-runtime`。默认只构建场景库，无需图形 SDK。安装下节的两个 SDK 后，在 x64 开发者 PowerShell 中从仓库根目录执行以下命令即可构建两个库并运行 RHI 测试。

```powershell
cmake --preset win-x64-release -DLUCIORA_BUILD_RHI=ON
cmake --build --preset win-x64-release --parallel 8
ctest --test-dir build/cmake/windows-x64-clangcl/Release --output-on-failure
```

同一构建目录下的 `native/bin` 保存全部动态库及其统一的 `native-build.json` 构建清单。重新配置时传入 `-DLUCIORA_BUILD_RHI=OFF` 可关闭后端。Gradle 的 `nativeBuildDebug` 和 `nativeBuildRelease` 使用独立的场景库缓存，不会改动完整工程的配置。

### 可选的 Luisa 着色器编译器和 RHI

准备 Git 和 CMake 3.26+。根目录的 [dependencies.lock.json](dependencies.lock.json) 统一固定 RadRay 和 LuisaCompute 的仓库与提交。以下示例使用 Windows x64 的默认 clang-cl 工具链。

```powershell
python -B tools/dependencies.py restore
python -B tools/dependencies.py install --config Release
.\gradlew.bat --offline rhiBuildRelease
```

1. `restore` 核验或恢复 RadRay 与 LuisaCompute 源码、Luisa 递归子模块以及 RadRay 第三方源码。只有这一步可能联网。在 `local.properties` 设置 `luisaSourceDir` 和/或 `radraySourceDir` 后，构建与脚本直接原地使用对应本机 Git 仓库（并复用本机 RadRay 的 `SDKs/` 预编译包），不再复制到 `external/`，但要求本机仓库工作树干净且精确位于锁文件固定提交与子模块；未设置时才回退至 `external/LuisaCompute` 和 `external/RadRay`。
2. `install` 离线构建并安装两个 SDK 到 Luciora 自身的 `build/rhi/<triplet>/<variant>/`（不污染源码树）。前两步都支持 `--only radray` 或 `--only luisa`。切换 Debug 配置只需重新安装对应的 SDK 并执行 `rhiBuildDebug`。
3. `rhiBuildRelease` 也可用 `python -B tools/native.py build-rhi --config Release` 执行。它构建全部库、运行四项 CTest、审查导出符号与动态依赖白名单，并将 `luciora-scene`、`luciora-runtime`、有序伴生库、许可证及统一的 `native-manifest.json`（Schema v6）原子写入 `build/native/stage/windows-x86_64/clang-cl/Release/`。

开发时用 JVM 参数 `-Dluciora.rhi=d3d12` 或 `-Dluciora.rhi=vulkan` 选择后端，将 `luciora.native.dir` 设为对应 stage 目录的绝对路径。

内置输出、受管地形与现代管线着色器直接使用上游 LuisaCompute 原生代码生成（`luisa-compute-dxil-codegen` / `luisa-compute-spirv`），按强类型签名懒编译并将原生字节码缓存于游戏目录的 `.luciora/shader-cache/luisa/`。游戏及模组的外部 GLSL 先经 shaderc 和 Java 的 SPIR-V 改写，再按后端转换或反射，缓存位于 `.luciora/shader-cache/v8/`。LPC8 容器保存各阶段入口、顶点输入、绑定和推送常量反射。编译时验证字节码，加载时检查容器结构与边界。

## 启动配置

游戏启动时读取一次 `config/luciora.json`。缺省使用下表默认值，非法值单独回退并记录诊断。JVM 系统属性覆盖文件。开发目录参数与测试开关仍由命令行提供。

| 键 | 默认值 | 可选值 | JVM 属性 |
| --- | --- | --- | --- |
| backend | mojang | mojang、d3d12、vulkan | luciora.rhi |
| worldPipeline | luciora:vanilla | luciora:vanilla、luciora:modern、luciora:passthrough | luciora.world.pipeline |
| managedWorld | true | 布尔，仅自定义后端生效 | luciora.world.managed |
| materialLut | full | full、gcd | luciora.materialLut |
| pbrFormat | labpbr | labpbr、oldpbr | luciora.pbr.format |
| presentationLatency | auto | auto、low、off、reflex、reflex_boost | luciora.presentation.latency |
| rhiValidation | false | 布尔 | luciora.rhi.validation |
| singleThread | false | 布尔 | luciora.render.singleThread |
| backBufferCount | 0 | 0 自动、2、3 | — |

自定义后端另按管线标识符从 `config/luciora-pipelines.json` 读取每条管线的 JSON 对象，非法结构或越界字段会拒绝整份更新并保留先前配置。运行时按 `F3+T` 重载资源时会同步重读 `config/luciora-pipelines.json` 并应用到当前管线（非法配置告警并保持原配置），也可通过 `/luciora pipeline reload` 重新加载文件，或通过 `/luciora pipeline config <json>` 向当前管线合并 JSON 补丁（传入 `{}` 恢复默认值）。`luciora:vanilla` 与 `luciora:passthrough` 仅接受 `{}`；`luciora:modern` 支持 `exposureEv`（`-16` 至 `16`，默认 `0`）、`tonemap`（`neutral`、`aces`、`clamp`）和 `debugView`（`none`、`scene_depth`、`material_id`、`normal_atlas`、`roughness_metallic`、`ao`、`reactive_mask`、`sun_sky`）。

## 场景契约

[场景 ABI v12](native/include/luciora/bridge.h) 与 [GPU ABI 80](native/include/luciora/gpu.h) 分别管理场景校验和设备提交。资源 ID 为单调分配的 64 位非零整数，容量在注册后固定。区段更新时核对范围，每帧复查存活。索引重排期间保留顶点与区段 ID，顶点释放时移除对应层。拒帧保留前一成功帧，查询立即反映累计错误。每个世界纪元从空表开始。

帧、地形、区段、层描述符分别占 488、136、464、136 字节；扩展头与环境扩展块分别占 24、288 字节，携带维度与相机介质、日月方向、天空基色、雨雷强度以及去抖动投影和上一帧相机位姿历史。原版面头携带材质、PBR 标志和四角 AO。SOLID 和 CUTOUT 按 +X、−X、+Y、−Y、+Z、−Z、其他七个方向分桶，半透明层保留原版排序索引。世界结束后提交地形上传，手持域结束后提交场景。

| 接管级别 | 准入和行为 |
| --- | --- |
| L1 | 保留完整原版缓冲和列表。逐条核对工厂对象、着色器依赖、顶点布局与光栅状态。 |
| L2 | 首帧及重载首帧先观测。已确认可接管的实体层和裁剪层保留首个有效绘制以取得原绑定。第三方调度注入或未知地形管线会否决省略。 |
| L3 | 进入世界或重载时授予，发现冲突时撤销。所有已上传区段进入按层隔离的分页缓冲。构网线程准备暂存数据，渲染线程通过命令带上传，原版回调完成网格发布。可见集和常驻几何稳定后，经典半透明的管线和绑定满足当帧检查时，每层仅保留首个有有效切片的区段作为绑定来源。切换 OIT、线框或透明直通模式时，原版当帧恢复完整的半透明列表。 |

运行时用 `/luciora status` 查看后端、管线、画布、地形提供器、域能力、注册耗时和否决证据。完整 Fabric API 可在构网扩展与只读返回观察器满足字节码契约时进入 L3。调度与缓冲所有权类仍排除全部外部注入。地形核心方法被改写、构网写入未经跟踪或校验不可用时，停用 L3 和 L2。运行中注册不兼容管线会立即阻止后续准备省略，在下一帧前重建原版调度器。

L3 通过区段增量维护 360° 常驻几何。主视图的 `visible_section_ids` 沿用原版 `LevelRenderer.visibleSections()` 经视锥和洞穴遮挡筛选后的顺序，仅提交可见区段引用的缓冲页。转身本身无需重新上传已驻留几何。受管 SOLID 和 CUTOUT 在 CPU 上合并同一区段内相邻的可见朝向范围，每层每个非空页按原版相对顺序提交一次 `DrawIndexedIndirect`。经典半透明按可见列表逆序提交，只有相邻的顶点页、索引页与索引位宽均相同才会合批。顶点页和索引页默认分别为 64 MiB 和 16 MiB。`luciora:passthrough` 使用原版 LDR 画布及完整半透明回放，保留不透明层接管。公共层已移除 `World.Cull` 和固定距离分桶，额外剔除策略由具体 `WorldPipeline` 决定。

外部地形通过 `ExternalRhiProvider` 提交零驻留区段和完整图集。进入世界图之前确认 PRE_WORLD 上传相位。Sodium 只在 Luciora 后端选择 `VK_INDIRECT`，原始间接绘制直接执行。资源包改写地形 GLSL 后保留 D3D12 绘制基址。可识别的 Fabric 顶点颜色扩展仅在源码摘要一致时允许等价的受管着色器。

D3D12 的 `ZeroBaseDraws` 在画布选择及主机写入结束后复核原版和已核验的 Fabric 扩展地形批次。仅当主机写入完整覆盖间接参数、映射已关闭且每条 `baseVertex` 都为零时，才切换到零基址变体。`firstIndex` 和 `firstInstance` 可非零。其余批次保留通用管线，绘制回滚会一并丢弃对应候选。

`AtlasMaterialLut` 使用 R16_UINT，遍历加权变体和当前状态选中的多部件模型。共享精灵优先采用流体材质，其次是方块默认状态，同级取较小的材质 ID。进世界、资源重载和材质重载均重建查找表。默认逐纹素生成，`-Dluciora.materialLut=gcd` 使用全图尺寸和所有精灵矩形的最大公约数。步长为 1 时自动使用全分辨率。

`luciora:vanilla` 保持原版 LDR 目标，跳过画布转换和 UI 分层。两条管线都可复用受管区段、刚体与粒子实例，或保留外部间接批次。RHI 先编译带全局顺序、域与能力的帧快照，再由管线安排剔除、几何、画布和后续原版命令。现代管线可在主绘制前将受管地形与位置已知的刚体写入同组多视角深度目标。

`luciora:modern` 使用线性画布，Tiled OIT 和不兼容绘制会触发整帧 LDR 回退。世界主颜色与深度配对且片元输出、混合状态均可证明兼容时，0A 变体写线性 RGBA16F 和 R8 响应蒙版，在不透明与半透明几何之间插入主深度采样，最终按管线配置执行曝光色调映射或 AOV 调试输出。`LucioraGpuDevice.jitter` 接收下一帧的亚像素偏移。仅完全匹配主投影资源 ID、偏移和长度的槽位在 0A 提交时重定向。默认偏移为零。变体尚未就绪或主目标出现不兼容绘制时，保留原始命令和 LDR 画布。私有离屏目标维持原有附件及着色器。标准透明 GUI 使用独立的 `UiLayer` 合成，反色等依赖目标颜色的绘制保留在显示转换后的主目标上。主目标回读仍为 4 字节每像素。

### 材质与覆盖

资源重载和进入世界时，材质编译器按以下顺序逐字段合并。未写出的参数沿用前一层的值。

1. 方块状态、流体、标签、碰撞形状、发光度与方块音效提供基础参数。
2. [内置库](src/client/resources/assets/luciora/materials/vanilla.json) 校准原版方块、工具和装备。钻石采用 `amethyst` 晶体原型并独立设置反射率与粗糙度。
3. 模组或资源包在 `assets/<namespace>/luciora/materials/*.json` 中提供规则，按资源包优先级从低到高加载。同一包内按资源标识符排序，同名文件依次合并。
4. 游戏目录下的 `config/luciora/materials/*.json` 按文件名排序，优先级最高。

每个 JSON 文件是规则数组。选择器 `blocks`、`fluids`、`items`、`entities` 和 `equipment` 接受标识符数组，省略命名空间时使用 `minecraft`。`equipment` 使用装备资产 ID。下例只修改铁块的粗糙度与钻石装备的反射率。

```json
[
  {"blocks": ["minecraft:iron_block"], "roughness": 0.24},
  {"equipment": ["minecraft:diamond"], "reflectance": 0.18}
]
```

连续参数与枚举见 [ABI 描述符](native/include/luciora/bridge.h)。`emission` 与 `wind_strength` 为有限非负数，其他连续参数在 0 到 1 之间。非法文件整份跳过并记录诊断。相同参数共享 ID，0 保留给默认材质。方块状态按 `Block.getId` 直接读取只读数组。材质表最多 65,535 项，编译后通过 `luciora_set_material_table` 一次性同步，接收器验证后才替换旧表。

`/luciora materials export <namespace>` 按注册表生成 `config/luciora/materials/<namespace>.json`。命名空间支持 Tab 补全，覆盖已有文件需追加 `overwrite`。模板按第一层默认参数归并方块、流体、非方块物品与实体，字符串 `comment` 仅作提示。方块取默认状态，亮度随状态变化时省略 `emission`。

模板在下次编译时作为第四层覆盖生效。编辑后执行 `/luciora materials reload`，聊天栏会显示材质总数。世界已加载且方块状态或流体的材质发生变化时，客户端重编驻留地形区段，更新原版面头和图集查找表。

### PBR 伴生图集

方块图集重载时，Luciora 查找同路径的 `_n.png` 和 `_s.png`。两类贴图独立按需分配，未命中的句柄为 0。每帧携带主图集的宽、高和含第 0 层的 Mip 数。Native 逐帧核对纹理存活，`pbr_atlas_flags` 使用与面头高半字相同的位定义。伴生图集沿用主图集的 UV 和边距，原版绘制保持不变。

默认采用 [LabPBR 1.3](https://shaderlabs.org/wiki/LabPBR_Material_Standard)。两种格式共用后缀，使用 [OldPBR](https://shaders.properties/current/how-to/pbr_standards/) 资源包时给客户端传入 `-Dluciora.pbr.format=oldpbr`。这个选项作用于全部伴生图。

| RGBA8_UNORM | R | G | B | A | 无贴图时的值 |
| --- | --- | --- | --- | --- | --- |
| 法线 | 切线空间 X | 切线空间 Y | Direct AO | 高度 | `128, 128, 255, 255` |
| 高光 | 感知粗糙度 | 金属度 | 标量 F0 | 自发光 | `217, 0, 10, 0` |

[转码器](src/client/java/dev/luciora/client/material/PbrMap.java) 在原分辨率解码每帧，再按主 Sprite 单帧大小重采样并逐级生成 Mip。法线按三维向量重归一化，AO 与高度分别取均值，粗糙度取均方根。LabPBR 高光图的 Alpha 255 映射为零，0 到 254 线性扩展到 0 到 255。金属编号 230 到 237 使用标准复折射率计算法向反射率并取 Rec.709 亮度，其他金属使用 1 作为着色前的标量。OldPBR 法线先归一化 XYZ，AO 为 1，高光图的绿色和蓝色分别提供金属度与自发光，F0 默认为 10/255。

每张伴生图只读取自己的 `.png.mcmeta` 动画段，支持自定义顺序、帧时长和插值。静态伴生图只上传一次。资源重载会关闭旧伴生纹理，非法帧尺寸或索引会使相应贴图被跳过并记录诊断。

### 非地形绘制

`FrontendRenderPass` 在每次绘制时提供当前管线、顶点槽、索引和实际生效的绑定。两条轨道通过 `sequence` 保存全局顺序。地形和屏幕 GUI 不进入绘制数组。

| 渲染域 | 记录内容 | 时域策略 |
| --- | --- | --- |
| `WORLD_LIT` | 原版受管实体、方块、物品、粒子和实体阴影 | 无内联流光、材质 `reactive_weight` 均为 0 且全批历史有效的刚体用 `STABLE`，其余用 `REACTIVE` |
| `WORLD_VFX` | 天空、天气、独立特效、未知管线和被改写的着色器 | `REACTIVE` |
| `WORLD_UI` | 瞄准选框和轮廓、穿墙文本、置顶调试图形 | 轮廓用 `REACTIVE`，穿墙和置顶用 `POST_TEMPORAL` |
| `VIEW_MODEL` | 独立 HUD 投影下的手持物和 3D HUD | `POST_TEMPORAL`，内联流光或 `reactive_weight > 0` 时用 `REACTIVE` |
| `SCREEN_GUI` | 仅作边界标记 | 场景内计数为零 |

语义轨要求原版工厂对象、对应投影切片及可追溯的 CPU 变换。重载时递归检查着色器和引用文件的资源来源。主世界变换按列主序计算 `inverse(viewRotation) × ModelViewMat × translate(ModelOffset)`。手持域保留自己的相机空间。黑盒轨记录管线与采样器标识、光栅摘要、矩形、几何和绑定。接收器依据资源 ID、偏移和长度独立重算主投影 UBO 槽位掩码。

#### 刚体、粒子与回退切片

方块实体与实体的模型提交保留各自材质，手持物品和盔甲按对应物品或装备资产覆盖。同一图集绘制内，刚体逐实例绑定材质，回退切片按材质变化拆分。`tagged_semantic_draws` 和 `tagged_rigid_instances` 分别统计非零的绘制与实例材质 ID。

L3 下，纯净实体管线的无排序标准刚体批次可以跳过 `ModelPart.compile` 顶点计算。保留原版槽位和索引范围，在遇到混排或需要原绘制的消费者时，按保留的姿态补写对应前缀。状态中的 `rigidDeferred` 和 `rigidReplayed` 分别累计延迟与补写的部件数。其他路径保留原版顶点。

模型准备早于地形提取，`ModelCapture` 从世界渲染入口开始记账。它把同一 `StagedVertexBuffer.Draw` 已提交的顶点数与当前 `BufferBuilder` 游标相加，在 `getExecuteInfo` 时关联实际缓冲和区间。只有通过语义轨检查的前端绘制会写入实例流。

- `RigidMeshes` 首次注册标准部件时，按原版编译顺序提交每个四边形的四个局部顶点。每个顶点占 32 字节，包含膨胀与镜像后的位置、面法线和精灵展开前的 UV。Native 重算包围盒并复制网格，模型集重载时注销旧 ID。
- 每个刚体实例占 192 字节，包含已合成绘制变换的部件矩阵、历史矩阵、变换后的包围盒与 `uv_rect`（u0、u1、v0、v1）。直连纹理使用全幅，图集精灵使用子矩形，未知 UV 映射回退到 `VERTEX_SLICE`。
- `PoseHistory` 按实体 ID 或方块位置、部件引用、帧内出现顺序配对。上一渲染帧的平移列加上两帧相机整数块和小数偏移的双精度差值。首帧、缺帧、世界重置、无归属或位移超过 16 格时，`has_prev_matrix` 为 0，上一矩阵等于当前矩阵。手持域保留自己的相机空间。
- 连续的完整部件合为一条 `RIGID_INSTANCES`。间隙按源顶点顺序输出零复制 `VERTEX_SLICE`，全局 `sequence` 连续。原版另行排序的绘制保留整段索引排列，同一绘制拆出的包通过 `source_first_vertex` 标记各自覆盖的原始区间。顺序索引路径无需引用索引缓冲。
- `ParticleCapture` 借用每层四边粒子数组，粒子数与实际绘制顶点数匹配时写入每项 56 字节的 `PARTICLE_INSTANCES`。批次包围盒由四元数旋转后的两个半轴投影计算。两种实例流各自按绘制顺序紧密排布，接收器拒绝重复、空洞和未使用的记录。

开启 Improved Transparency 后，原版三遍照常执行。采集器只保留标准几何的首遍，依赖真实输入附件的未知多阶段绘制保留各遍。诊断中的 `stageOne` 和 `skipped` 分别计首遍采集和后续跳过的绘制。图像的最后一个采样视图可以比纹理所有者存活更久，资源登记跟随底层图像寿命。

## 实机验证

双管线截图、冲突回退和发布包验证见 [Pre-M3 验收记录](doc/history/2026-12-23-pre-m3-foundation-hardening-verification.md)，跑图数据见 [Tideworn 逐场 CSV](doc/history/2026-12-23-pre-m3-foundation-hardening-verification.csv)。

以下命令按顺序运行。仅显式传入 `-Dluciora.harness.scene=true` 时，测试使用 `runs/scene/saves/LucioraSceneProbe` 专用存档。第一次创建，以后原地复用。探针会改变该测试世界的时间、天气、玩家位置和测试方块，运行完自动退出。普通启动不加载探针。Harness 不进入发布包。

```powershell
foreach ($source in 'vanilla', 'sodium') {
    $mods = @()
    if ($source -eq 'sodium') { $mods += '-Dluciora.harness.sodium=true' }
    foreach ($oit in 'false', 'true') {
        $probe = @('-Dluciora.harness.scene=true', "-Dluciora.harness.oit=$oit") + $mods
        .\gradlew.bat --offline runClientReference @probe
        .\gradlew.bat --offline runClientNative @probe
        .\gradlew.bat --offline runClientNative @probe "-Dluciora.harness.pbr=true"
    }
    .\gradlew.bat --offline verifySceneScreenshots @mods "-Dluciora.harness.pbr=true"
    .\gradlew.bat --offline runClient @mods "-Dluciora.harness.scene=true"
}
```

默认模式检查没有分配伴生纹理，两个句柄和标志均为 0。启用 `luciora.harness.pbr` 后，Harness 加载[微型测试包](src/harness/resources/resourcepacks/pbr)，进世界前重载一次资源，检查旧纹理关闭、各 Mip 上传区域、底色、静态写入次数和水面帧序。逐面检查铁块为 3、萤石为 2、静水表面为 1，石头、半砖和玻璃旁的水侧面均为 0。

参考运行不加载 Luciora，只加载 Harness 和选定的地形来源。专用存档会替换主手物品、生成和清理带测试标签的附魔盔甲架。路线覆盖加载、移动、破坏、玻璃、含水台阶、自然地形，以及瞄准箱子时的选框、盔甲流光和手持剑。

- 第 1 阶段先等平台区段完成构网，放置石头后确认 SOLID 净增 4 个面再采样。原版探针检查区段面头、方向亮度、AO 和材质。外部地形检查原生间接批次与零驻留契约。
- 第 2 阶段确认面数恢复，按位置和石头精灵 UV 验证破坏粒子。
- 第 4、5 阶段分别核对同一格石半砖和水面的材质 ID、折射层与染色玻璃的透明表面层。
- 第 9 阶段验证箱子、附魔胸甲和手持剑的材质，核对箱子的精灵子矩形和盔甲架的全幅 UV，检查静止历史矩阵与流光策略。在两次截图之后移动并旋转盔甲架，检查帧间位移。
- 第 10 阶段检查铁块和钻石块掉落物、金块展示实体在同一帧中的三个材质 ID。随后清理测试实体。

Harness 在原版分配锁内独立查询地形切片，或在外部地形下核对零驻留区段，并逐帧核对前端非地形绘制次数、手持绘制、主投影绑定和 OIT 子阶段。前端按原版着色器族独立统计语义绘制的四边形数，逐帧与 Native 按网格拓扑、粒子数和回退索引数计算的总和比较。

日志记录各阶段的帧统计，截图写到 `runs/scene/screenshots/`。`verifySceneScreenshots` 比较两种透明度设置各 18 对截图。加上 `-Dluciora.harness.pbr=true` 后还会将 `scene-pbr` 截图和同源参考图比较，每种地形来源共 72 对。Sodium 截图使用 `sodium-reference`、`sodium-scene`、`sodium-scene-pbr` 等独立前缀。最后一个场景的比较区域包含盔甲和剑。RGB 通道平均绝对误差达到 3（8 位）时检查失败。动态粒子、掉落物、生物和光照会随时间变化，抽帧比较无法保证所有帧像素完全相同。

先执行 `.\gradlew.bat --offline writeLaunchSpec nativeStageDebug` 准备启动规格与 Debug 场景库，再用 `python -B tools/scene_gate.py --stage build/native/stage/windows-x86_64/clang-cl/Release --backend d3d12 --source vanilla --managed --pipeline modern --name modern-d3d12` 检查完整 Fabric API 的 L3。替换 `--pipeline vanilla`、`--backend vulkan` 或 `--source sodium` 可覆盖其他组合。`--exclusive` 可另外验证精简后的原版类路径。`--lut gcd` 切换实验网格。`--single native --depth 2` 在原版现代管线中进一步要求实录刚体深度。

同一条原版场景命令加 `--translucency` 可对比经典与 OIT 各 18 对截图。第 5 阶段在多层染色玻璃之间放置水池和船，第 7 阶段从海岸观察远景水面和天空。经典模式下，测试驱动在连续帧切换 OIT、线框和 `luciora:passthrough`，按首遍间接绘制的记录数检查单锚点及完整回放，要求场景纪元保持不变。

冲突夹具在同一命令中增加 `--single native --conflict <用例>` 并使用独立的 `--name`。使用完整 Fabric API 和现代管线。除 `sodium-source` 使用 `--source sodium` 外，其他用例使用 `--source vanilla`。

| 用例 | 验证内容 |
| --- | --- |
| `source`、`sodium-source` | 地形资源包覆写与外部间接批次 |
| `layout`、`hot`、`hook`、`level-hook` | 同步长异义布局、预注册后热切、调度类与地形核心方法注入 |
| `reload` | 切入资源包时退出 L3 并通过原版重建 |
| `rtt`、`invert`、`blend` | 私有 R8 读回、高亮 GUI 反色读回、世界中段特殊混合触发整帧 LDR 回退 |

准备好 `writeLaunchSpec` 与 `nativeStageRelease` 后，用 `python -B tools/rhi_audit.py --stage build/native/stage/windows-x86_64/clang-cl/Release --rounds 2 --source vanilla --modes vanilla-d3d12 modern-d3d12` 在完整 Fabric API 下正反序配对。额外深度视角使用 `--modes modern-d3d12 --depth 4`。传统旁路对照保留 `m1-d3d12` 与 `m2-d3d12`。

原版管线的 `terrain-flight.json` 记录飞行中段 15–30 秒的帧率、CPU、GPU、半透明批次及命令带回池结果。`translucentMdiPerBatch` 按已回收的 GPU 批次统计。索引与顺序表的上传字节数、渲染线程处理时间按窗口累计。绘制次数分桶使用全程飞行中未发生区段构建的帧。空闲命令带最多保留 1,024 个待复核零基绘制槽，额外容量在回池时释放，堆外流仍受 16 MiB 总上限约束。

只测地形重建时加 `--rebuild-only`，按下方 Tideworn 预设原地跑图，确认排空后跳过静止和飞行。每轮 `verified.json` 的 `burst` 记录重建墙钟时间 `rebuildWallMs` 和主线程累计上传时间 `uploadMs`。L3 另计暂存分配与复制（`stageReserveNs`、`stageCopyNs`）、发布与消费等待调度锁（`publishWaitNs`、`drainWaitNs`）、驻留写入（`residentWriteNs`）和暂存释放（`stageReleaseNs`）。生产者耗时跨线程累加，不能与主线程耗时相加推算墙钟时间。用 `stagePooled / stageCount` 查看命中率，`stagePoolBytes` 为纪元内已分配的池容量，`stagePeakBytes` 和 `stageLiveBytes` 分别是窗口峰值和结束时尚未归还的数据字节数，`arenaCloses` 统计窗口内共享 Arena 的关闭次数。

## Tideworn 旁路基准

关闭正在使用该世界的客户端。以下命令会**原地修改** `run/saves/§bTideworn_v4.1 1.20+` 的游戏规则、天气、时间、玩家模式和位置，并保存游戏。不会复制地图。MC 26.4.1 会拒绝世界根目录上的 Windows 联接，因此脚本锁定此存档，预检 `session.lock`，把父目录挂载到隔离运行目录的 `saves`，由 MC 持有会话锁。执行命令前验证世界目录身份，客户端退出后解除挂载。

```powershell
.\gradlew.bat --offline writeLaunchSpec nativeStageRelease
python -B tools/benchmark.py --rounds 2
```

脚本验证 Release 清单、哈希和 profiler 关闭状态，按[预设](tools/benchmarks/tideworn.json)直接启动独立 JVM。每个 JVM 只跑一个组合，固定 Vulkan、1920×1080、视距 32、模拟距离 8、无垂直同步、260 无上限档、仅最小化降帧、失焦不暂停和关闭 Improved Transparency。三组依次为仅 Harness 的 `reference`、附加主模组的 `luciora-java`、再加载 Release 库的 `luciora-native`。每组交替原版和 Sodium，偶数轮反转顺序。只有显式传入 `-Dluciora.harness.benchmark=<config.json>` 才启用基准，场景探针优先。

- 执行预设命令，锁定晴天、主世界 6000 刻和旁观者起点。区块数、构网和上传稳定 3 秒后触发一次 `levelExtractor.allChanged()`。重编时间截止到首次排空帧，再确认 2 秒，如有新任务或上传则重新判定。构网按成功返回的区段任务计数，工作线程 CPU 时间由 ThreadMXBean 在构网入口和出口取差，按后台区段和千面归一化。主线程上传时间为相应上传方法的累计耗时，不含 GPU 异步执行。
- 静止 15 秒，遇到构网则重启该窗口。随后沿预设折线按累计距离匀速飞行 45 秒。按相邻主循环结束时间计算帧间隔。1% Low 为最慢 1% 帧平均耗时的倒数，分位数使用最近秩。主线程分配按线程累计字节差计算，MB 为十进制。GC 次数与时间取收集器 MXBean 之和，进程峰值工作集和每 200 ms 采样的私有内存覆盖整个运行。
- 旁路组经 `SceneTelemetry` 读取本帧可见统计，Native 组还逐帧核对接收器和 Java 的区段、面和物理缓冲数。旁路时间取同帧地形提取和帧封包提交两段 CPU 侧耗时之和，含可选同步 FFM 校验。分散在绘制和模型调用中的钩子开销计入整体帧间隔。单项计时不能替代组间的帧耗时差。
- 结果写入顶层 `benchmarks/<YYYY-MM-DD>-<类型>-<slug>/`（Git 忽略，与 `build/` 隔离，不受 `gradlew clean` 影响），目录名统一小写 kebab-case，类型取 `bypass`（旁路基准）、`audit`（常规 RHI 审计）、`trace`（带 Tracy/JFR 抓帧）或 `abba`（ABBA 对照）。传入简短 `--name <slug>` 时自动补全当日日期与类型，传入完整规范名可继续中断的矩阵。每次运行保存配置、日志、原始计数、两段逐帧 CSV、进程内存与可选 `.tracy`/`.jfr` 抓帧，汇总在 `summary.json`、`summary.csv` 和 `report.md`；会话验证成功后自动清理临时 `game/` 沙箱（失败时保留现场，传入 `--keep-sandbox` 可强制保留）。定稿的里程碑报告与汇总 CSV 归档至 `doc/history/`。可用 `--source sodium --mode luciora-native --rounds 1` 单独排查一个组合。

## 打包

发布包自提取可用 `python -B tools/scene_gate.py --package build/libs/luciora-<版本>-windows-x86_64.jar --backend d3d12 --pipeline modern --managed --source vanilla --single native --fixture scene-package-check --name package-check`。每次使用全新的 `--fixture`。测试仅通过游戏配置选设备和管线，校验平台包、运行时伴生库、场景接收器和进世界截图。

`packageNativeMod` 直接打包已验证的 Release Stage 快照（Schema v6）、对应许可证并校验文件哈希。若已执行 `rhiBuildRelease`，同一快照中会包含 `components.runtime`、有序伴生库与 RHI 许可证，打包时依据 `dependencies.lock.json` 核对两个依赖提交。更新 RHI 后应先重建 `rhiBuildRelease`。打包会拒绝 profiler、非 Release、脏依赖以及夹带未知字段的构建。

可将两台机器生成的 `Release` Stage 目录一起传给打包工具生成通用包：

```powershell
python tools/native.py package --input-jar "build/libs/luciora-<版本>.jar" `
    --stage build/native/stage/windows-x86_64/clang-cl/Release `
    --stage build/native/stage/linux-x86_64/gcc/Release
```
