<p align="center">
  <img src="src/main/resources/assets/luciora/icon.png" alt="Luciora 标志" width="160">
</p>

# Luciora

Luciora 是 Minecraft 26.4 的 Fabric 客户端模组。游戏继续使用 RenderPearl 后端，由原版或可选的 Sodium 0.9.4 负责地形上传和绘制。Java 25 为两种来源提取逐面材质、PBR 标志、纯体素 AO、朝向分桶和区段紧凑包围盒。可选的 C++20 接收器通过 FFM 同步校验场景元数据，无需图形设备。

## 构建与启动

先准备 JDK 25、Python 3 和 Gradle/Loom 所需的本地缓存。Native 构建另需 CMake 3.25+、Ninja 和 C++20 编译器。Windows x86-64 支持 clang-cl 和 MSVC，Linux x86-64 支持 GCC 和 Clang。按需复制 `local.properties.example` 到本机的 `local.properties`，通过 `lucioraNativeToolchain` 选择编译器。

首次在已有 Gradle/Loom 缓存的机器上运行一次 `resolveOptionalMods`。它从 Modrinth 获取 Fabric 版 `mc26.4-0.9.4-fabric`，核对 [build.gradle](build.gradle) 固定的 SHA-512。编译两套适配器都需要这份缓存。之后离线构建，默认的测试和游戏运行类路径不含 Sodium。只有显式传入 `-Dluciora.harness.sodium=true` 才向四个客户端运行任务添加这个模组。发布包仅声明可选依赖，不内嵌 Sodium。

```powershell
.\gradlew.bat resolveOptionalMods
.\gradlew.bat --offline check
.\gradlew.bat --offline nativeTestDebug nativeTestRelease
.\gradlew.bat --offline runClient
.\gradlew.bat --offline runClientNative
.\gradlew.bat --offline packageNativeMod verifyNativePackage
```

Linux 使用 `./gradlew`。`runClient` 可以独立运行 Java 提取器。`runClientNative` 构建并加载 Debug 主库。`nativeTestDebug` 通过 JUnit 和 FFM 校验 ABI、资源存活、切片范围、时序和朝向掩码，可以在无 GPU 的机器上运行。负例会输出预期的 native 诊断。`check` 包含 Java 架构、算法、Checkstyle 和 Python 打包测试。

### 可选的 Luisa 着色器编译器和 RHI

场景接收器仍使用 ABI v10。可选渲染后端使用独立的 GPU ABI 74。准备 CMake 3.26+，在 `local.properties` 中设置 `luisaSourceDir`。按 [LuisaCompute 版本锁](native/luisa.lock.json) 和 [RadRay 版本锁](native/radray.lock.json) 恢复两棵干净的工作树，准备好 Luisa 的递归子模块和 RadRay 的本机 SDK。以下示例使用 Windows x64 的默认 clang-cl 工具链。

```powershell
python -B tools/luisa.py install --config Release
python -B tools/radray.py install --config Release
python -B tools/radray.py build --config Release
```

前两步分别安装本地编译器和 GPU SDK。最后一步消费已安装的包和锁定检出中的运行时源码，并运行四项 CTest。Debug 构建需将三条命令中的配置一起改成 `Debug`。开发时用 JVM 参数 `-Dluciora.rhi=d3d12` 或 `-Dluciora.rhi=vulkan` 选择后端，将 `luciora.rhi.dir` 设为 `build/rhi/windows-x64-clangcl/Release/host/bin` 的绝对路径。

内置输出与地形着色器从 Luisa DSL 生成 XIR，分别发射 DXIL 和 SPIR-V。游戏及模组的 GLSL 先经 shaderc 和 Java 的 SPIR-V 改写，再按后端转换或反射。缓存位于游戏目录的 `.luciora/shader-cache/v7/`。迁移前的程序包不能用于 ABI 74。

## 场景契约

[ABI v10](native/include/luciora/bridge.h) 使用进程内的 64 位资源 ID。0 表示空引用。刚体网格有独立的 32 位 ID。单个接收器顺序处理注册、注销和帧提交。描述符及其嵌套指针只在提交期间有效。FFM 写入器复用可扩展的内存段，传递场景元数据和推送常量。绘制所用的顶点、索引、间接命令与 UBO 仍由原版持有。

C 函数和类型使用 `luciora_` 前缀，如 `luciora_submit_scene_frame` 和 `luciora_scene_frame_desc`。宏和枚举常量使用 `LUCIORA_` 前缀，如 `LUCIORA_STATUS_OK`。原生库只导出全名符号，升级时请同时更新 Java 绑定与原生库。

每个 `world_epoch` 从空驻留表开始。472 字节帧描述符指向 112 字节的地形描述符。接收器先移除卸载的槽位，再按非零 `section_id` 更新新增或变更的区段，最后按当帧可见 ID 计算可见面数、朝向剔除和物理缓冲数。槽位可在同一帧先移除再复用。离开视野的区段仍可驻留。顶点或索引上传、Sodium 分配迁移和淡入时间变化都会使元数据失效。未变更区段每帧只传 4 字节 ID，变更时另传 584 字节描述符。168 字节统计中的 `resident_sections` 是全部有效槽位数，`constant_tag_layers` 只计本帧可见层。原版重排半透明索引时保留顶点和槽位，新索引就绪前只导出可绘制的层。拒帧保留前一成功帧的统计和驻留表。`validation_errors` 在查询时返回累计错误数，包含连续拒帧及资源、材质、网格操作的校验失败。Java 遇到拒帧会记录错误并在新纪元重新同步。

普通运行、Release、Profiler 和 Tideworn 默认关闭 Java 读写区间审计。Release 仍检查帧顺序、描述符大小、数组长度与对齐、槽位有效性及实际访问的资源范围。启动 JVM 时设置 `-Dluciora.verify=true` 可开启区间检查，并通过 `LUCIORA_FRAME_VALIDATE` 启用 Native 矩阵、包围盒、绑定和时序策略等深度校验。Debug 接收器始终执行深度校验。`check` 的 JUnit 测试、两套 Native 测试和 SceneProbe 自动开启验证。下表的保护区间适用于严格模式。

新相机首次更新前，FOV 为零且投影非有限的预热帧会被记录，从相机就绪后开始提交。世界渲染入口开始记录时序。Fabric Loader 检测到 Sodium 后，客户端和 Harness 各自切换地形 Mixin，两条路径共用 SpriteLoader 和 TextureAtlas 的伴生图集逻辑。手持域结束后，`GameRenderer.renderLevel` 每帧同步提交一次。

| 地形来源 | 上传相位 `terrain_upload_phase` | 提取点与保护区间 |
| --- | --- | --- |
| 原版 | 1（POST_WORLD） | 在 `extractSectionDrawGroups` 的分配锁内读取可见网格。世界帧图结束时解除地形保护，首次上传时记录相位。绘制切片保护到提交前。 |
| Sodium | 2（PRE_WORLD） | 在 `prepareChunkRendering` 返回时确认上传完成，遍历当帧 `SortedRenderLists`。几何、索引、标签和绘制切片一直保护到帧结束。 |

`luciora_terrain_layer_desc` 占 176 字节。两种格式的朝向桶都按 +X、−X、+Y、−Y、+Z、−Z、Other 编号。统计中的 Heap 数按本帧实际引用的几何、索引和标签物理缓冲去重。紧凑区段指至少一个轴的跨度小于 16。`culled_faces` 汇总所有层中按相机方位可排除的面，诊断中的比例以 `face_count` 为分母。统计不改变游戏绘制。

- `VANILLA_PACKED` 使用 16 字节对齐的两跳布局，每面一个 32 字节面头，后接共享的 128 字节烘焙四边形。SOLID 原地按桶号连续排列，其他层保持顺序并归入 Other。只有 TRANSLUCENT 带索引，`tag_slice` 必须为空。
- `SODIUM_COMPACT` 保持每面 4 个 20 字节顶点和原始方向暗化。两个纹素偏移为零。非空桶可按任意顺序紧密覆盖几何区间，空桶起点为零。顺序绘制不带索引切片。半透明层仅在 `isLocalIndex` 为真时按实际分配长度导出局部索引，允许 BSP 切分后索引数与面数的六倍不同。使用 `SharedIndexSorter` 的半透明层也按顺序绘制处理，索引切片为空，`index_count = face_count × 6`。
- 原版面头的 `a.y` 保留纯染色，`b.zw` 保存材质、PBR 和纯 AO，`UNIFORM_TINT` 恒为 0。Sodium 保留原始顶点颜色乘光照的结果，非恒定层的 `tag_slice` 按 16 字节对齐，每面一个小端 `RGBA32_UINT` 纹素。顶点序与最终物理顶点段一致。混合朝向时按源缓冲顺序拼接，BSP 子面继承材质、PBR 和纯 AO，在覆写 `writeToIndex` 时按四个当前顶点重新编码染色。

| Sodium 标签 | 含义 |
| --- | --- |
| `w0`，+0 | 对应原版 `b.z`（+24）。低 16 位为材质 ID，高 16 位为标志。标志位 0、1 分别表示法线、高光伴生图，位 2 为 `LUCIORA_FACE_UNIFORM_TINT`。 |
| `w1`，+4 | 对应原版 `b.w`（+28）。从低到高依次为顶点 0..3 的四个 UNORM8 纯体素 AO，默认 `0xFFFFFFFF`。 |
| `w2,w3`，+8 | 在 `ChunkMeshBufferBuilder.push` 编码前取各角点低 24 位。四角同色时置位 2，`w2 = 0x00BBGGRR`，`w3 = 0`。否则清位 2，按顶点顺序从低半字开始打包四个 RGB565，R 在位 0..4、G 在位 5..10、B 在位 11..15，分别舍弃低 3、2、3 位。 |

构网任务固定材质表与图集快照。平滑光照在乘方向光前采集，平面光、自发光和流体保持全亮。直发面按当前维度的方向光系数还原。原版 `a.z`（+8）保持不变。含水方块的流体面独立绑定流体材质。

每个 `RenderRegionManager` 持有一个跨 Region 和渲染层共享的 [TagHeap](src/client/java/dev/luciora/client/terrain/sodium/TagHeap.java)。每页 32 MiB，使用 MC 的 `TlsfAllocator` 按 16 字节对齐分配。构网线程始终保留逐面标签供审计。上传时若整层每个面的四个字完全一致，则设置 `LUCIORA_LAYER_CONSTANT_TAG`，直接在 `constant_tag[4]` 中保存这四个字，清空 `tag_slice` 并释放构网数组。此层不分配标签页，也不触发标签上传。逐面流和原版层的 `constant_tag` 必须全零。非恒定层共享随管理器释放的堆外暂存区，按 2 的幂扩容并跨批复用，页内相邻分配合并为一次 `CommandEncoder.writeToBuffer`。导出切片不含分配器填充。上传后断开构网结果上的标签数组，驻留区段缓存分配引用或内联标签、分桶、面数与包围盒。批末和区域清理后回收空页，重载和退出世界时随管理器关闭整个池。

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

模板在下次编译时作为第四层覆盖生效。编辑后执行 `/luciora materials reload`，聊天栏会显示材质总数。世界已加载且方块状态或流体的材质发生变化时，客户端重编驻留地形区段，更新面头或旁路标签。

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

`ModelPart.compile` 仍向原版写入全部顶点。模型准备早于地形提取，`ModelCapture` 从世界渲染入口开始记账。它把同一 `StagedVertexBuffer.Draw` 已提交的顶点数与当前 `BufferBuilder` 游标相加，在 `getExecuteInfo` 时关联实际缓冲和区间。只有通过语义轨检查的前端绘制会写入实例流。

- `RigidMeshes` 首次注册标准部件时，按原版编译顺序提交每个四边形的四个局部顶点。每个顶点占 32 字节，包含膨胀与镜像后的位置、面法线和精灵展开前的 UV。Native 重算包围盒并复制网格，模型集重载时注销旧 ID。
- 每个刚体实例占 192 字节，包含已合成绘制变换的部件矩阵、历史矩阵、变换后的包围盒与 `uv_rect`（u0、u1、v0、v1）。直连纹理使用全幅，图集精灵使用子矩形，未知 UV 映射回退到 `VERTEX_SLICE`。
- `PoseHistory` 按实体 ID 或方块位置、部件引用、帧内出现顺序配对。上一渲染帧的平移列加上两帧相机整数块和小数偏移的双精度差值。首帧、缺帧、世界重置、无归属或位移超过 16 格时，`has_prev_matrix` 为 0，上一矩阵等于当前矩阵。手持域保留自己的相机空间。
- 连续的完整部件合为一条 `RIGID_INSTANCES`。间隙按源顶点顺序输出零复制 `VERTEX_SLICE`，全局 `sequence` 连续。原版另行排序的绘制保留整段索引排列，同一绘制拆出的包通过 `source_first_vertex` 标记各自覆盖的原始区间。顺序索引路径无需引用索引缓冲。
- `ParticleCapture` 借用每层四边粒子数组，粒子数与实际绘制顶点数匹配时写入每项 56 字节的 `PARTICLE_INSTANCES`。批次包围盒由四元数旋转后的两个半轴投影计算。两种实例流各自按绘制顺序紧密排布，接收器拒绝重复、空洞和未使用的记录。

开启 Improved Transparency 后，原版三遍照常执行。采集器只保留标准几何的首遍，依赖真实输入附件的未知多阶段绘制保留各遍。诊断中的 `stageOne` 和 `skipped` 分别计首遍采集和后续跳过的绘制。图像的最后一个采样视图可以比纹理所有者存活更久，资源登记跟随底层图像寿命。

## 实机验证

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

- 第 1 阶段先等平台区段完成构网，放置石头后确认 SOLID 净增 4 个面再采样。只读解码原版区段面头或 Sodium 紧凑顶点与旁路标签，核对悬空铁块六面的方向亮度和纯 AO、接地凹角、树叶、短草与萤石。Sodium 侧额外核对六面均为无损白色纯染色、蓝色染色玻璃的白色顶点染色及树叶、短草和水的生物群系色。
- 第 2 阶段确认面数恢复，按位置和石头精灵 UV 验证破坏粒子。
- 第 4、5 阶段分别核对同一格石半砖和水面的材质 ID、折射层与染色玻璃的透明表面层。
- 第 9 阶段验证箱子、附魔胸甲和手持剑的材质，核对箱子的精灵子矩形和盔甲架的全幅 UV，检查静止历史矩阵与流光策略。在两次截图之后移动并旋转盔甲架，检查帧间位移。
- 第 10 阶段检查铁块和钻石块掉落物、金块展示实体在同一帧中的三个材质 ID。随后清理测试实体。

Harness 在原版分配锁内独立查询地形切片，或逆序遍历 Sodium 可见列表核对区段、物理缓冲和各层面数，并逐帧核对前端非地形绘制次数、手持绘制、主投影绑定和 OIT 子阶段。前端按原版着色器族独立统计语义绘制的四边形数，逐帧与 Native 按网格拓扑、粒子数和回退索引数计算的总和比较。

日志记录各阶段的帧统计，截图写到 `runs/scene/screenshots/`。`verifySceneScreenshots` 比较两种透明度设置各 18 对截图。加上 `-Dluciora.harness.pbr=true` 后还会将 `scene-pbr` 截图和同源参考图比较，每种地形来源共 72 对。Sodium 截图使用 `sodium-reference`、`sodium-scene`、`sodium-scene-pbr` 等独立前缀。最后一个场景的比较区域包含盔甲和剑。RGB 通道平均绝对误差超过 3（8 位）时检查失败。动态粒子、掉落物、生物和光照会随时间变化，抽帧比较无法保证所有帧像素完全相同。

## Tideworn 旁路基准

关闭正在使用该世界的客户端。以下命令会**原地修改** `run/saves/§bTideworn_v4.1 1.20+` 的游戏规则、天气、时间、玩家模式和位置，并保存游戏。不会复制地图。MC 26.4 会拒绝世界根目录上的 Windows 联接，因此脚本锁定此存档，预检 `session.lock`，把父目录挂载到隔离运行目录的 `saves`，由 MC 持有会话锁。执行命令前验证世界目录身份，客户端退出后解除挂载。

```powershell
.\gradlew.bat --offline writeLaunchSpec nativeStageRelease
python -B tools/benchmark.py --rounds 2
```

脚本验证 Release 清单、哈希和 profiler 关闭状态，按[预设](tools/benchmarks/tideworn.json)直接启动独立 JVM。每个 JVM 只跑一个组合，固定 Vulkan、1920×1080、视距 32、模拟距离 8、无垂直同步、260 无上限档、仅最小化降帧、失焦不暂停和关闭 Improved Transparency。三组依次为仅 Harness 的 `reference`、附加主模组的 `luciora-java`、再加载 Release 库的 `luciora-native`。每组交替原版和 Sodium，偶数轮反转顺序。只有显式传入 `-Dluciora.harness.benchmark=<config.json>` 才启用基准，场景探针优先。

- 执行预设命令，锁定晴天、主世界 6000 刻和旁观者起点。区块数、构网和上传稳定 3 秒后触发一次 `levelExtractor.allChanged()`。重编时间截止到首次排空帧，再确认 2 秒，如有新任务或上传则重新判定。构网按成功返回的区段任务计数，工作线程 CPU 时间由 ThreadMXBean 在构网入口和出口取差，按后台区段和千面归一化。主线程上传时间为相应上传方法的累计耗时，不含 GPU 异步执行。
- 静止 15 秒，遇到构网则重启该窗口。随后沿预设折线按累计距离匀速飞行 45 秒。按相邻主循环结束时间计算帧间隔。1% Low 为最慢 1% 帧平均耗时的倒数，分位数使用最近秩。主线程分配按线程累计字节差计算，MB 为十进制。GC 次数与时间取收集器 MXBean 之和，进程峰值工作集和每 200 ms 采样的私有内存覆盖整个运行。
- 旁路组经 `SceneTelemetry` 读取本帧可见统计，Native 组还逐帧核对接收器和 Java 的区段、面和物理缓冲数。旁路时间取同帧地形提取和帧封包提交两段 CPU 侧耗时之和，含可选同步 FFM 校验。分散在绘制和模型调用中的钩子开销计入整体帧间隔。单项计时不能替代组间的帧耗时差。
- 结果写入 `build/benchmarks/<运行名>/`。每次运行保存配置、日志、原始计数、两段逐帧 CSV 与进程内存，汇总在 `summary.json`、`summary.csv` 和 `report.md`。用 `--name` 指定新目录名，使用相同代码和配置时可指定原名继续中断的矩阵。可用 `--source sodium --mode luciora-native --rounds 1` 单独排查一个组合。

## 打包

`packageNativeMod` 将 Release 主库、清单和本仓库 [LICENSE](LICENSE) 打入平台 JAR，并校验文件哈希。若已生成同工具链的 `Release/host/bin/native-manifest.json`，打包还会核对两份版本锁，收录 RHI、Luisa 动态库及许可证。更新 RHI 后应先重建该目录。打包会拒绝 profiler 和诊断对照构建。

可将两台机器生成的 `nativeStageRelease` 目录一起传给打包工具生成通用包。显式指定场景库目录时，按需用 `--rhi-stage` 传入其中一个平台的 RHI 目录。

```powershell
python tools/native.py package --input-jar "build/libs/luciora-<版本>.jar" `
    --stage build/native/stage/windows-x86_64/clang-cl/Release `
    --stage build/native/stage/linux-x86_64/gcc/Release
```
