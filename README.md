<p align="center">
  <img src="src/main/resources/assets/luciora/icon.png" alt="Luciora 标志" width="160">
</p>

# Luciora

Luciora 是 Minecraft 26.4 的 Fabric 客户端模组。游戏继续使用原版 RenderPearl 后端。Java 25 在区块构网时初始化面头的最后 8 字节，原地重排 SOLID 面头并计算各层共用的紧凑包围盒。原版继续负责上传和绘制。可选的 C++20 接收器通过 FFM 同步校验场景元数据，无需图形设备。

## 构建与启动

先准备 JDK 25、Python 3 和 Gradle/Loom 所需的本地缓存。Native 构建另需 CMake 3.25+、Ninja 和 C++20 编译器。Windows x86-64 支持 clang-cl 和 MSVC，Linux x86-64 支持 GCC 和 Clang。按需复制 `local.properties.example` 到本机的 `local.properties`，通过 `lucioraNativeToolchain` 选择编译器。

```powershell
.\gradlew.bat --offline check
.\gradlew.bat --offline nativeTestDebug
.\gradlew.bat --offline runClient
.\gradlew.bat --offline runClientNative
.\gradlew.bat --offline packageNativeMod verifyNativePackage
```

Linux 使用 `./gradlew`。`runClient` 可以独立运行 Java 提取器。`runClientNative` 构建并加载 Debug 主库。`nativeTestDebug` 通过 JUnit 和 FFM 校验 ABI、资源存活、切片范围、时序和朝向掩码，可以在无 GPU 的机器上运行。负例会输出预期的 native 诊断。`check` 包含 Java 架构、算法、Checkstyle 和 Python 打包测试。

## 场景契约

[ABI v3](native/include/luciora/bridge.h) 使用进程内的 64 位资源 ID。0 表示空引用。单个接收器顺序处理注册、注销和帧提交。描述符及其嵌套指针只在提交期间有效。FFM 写入器复用可扩展的内存段，传递场景元数据和推送常量。顶点、索引、间接命令与 UBO 仍由原版持有。

C 函数和类型使用 `luciora_` 前缀，如 `luciora_submit_scene_frame` 和 `luciora_scene_frame_desc`。宏和枚举常量使用 `LUCIORA_` 前缀，如 `LUCIORA_STATUS_OK`。原生库只导出全名符号，升级时请同时更新 Java 绑定与原生库。

- 新相机首次更新前，FOV 为零且投影非有限的预热帧会被记录，从相机就绪后开始提交。世界渲染入口开始记录时序。两条原版地形绘制路径共用 `extractSectionDrawGroups`。提取器在上传回调中记录当前物理 Heap、偏移和有效数据长度，在释放时撤销记录。每帧在原版分配锁内读取可见网格的驻留信息。
- MC 26.4 先执行世界帧图，再上传地形，最后绘制第一人称手持物。守卫在世界帧图结束时解除地形区间保护，在首次地形上传入口记录时间标记，继续保护双轨绘制的缓冲切片。手持域结束后，`GameRenderer.renderLevel` 每帧同步提交一次。原版顺序索引缓冲可能在半透明准备阶段扩容，黑盒轨在封包时解析当前缓冲和索引步长。
- 统计中的 Heap 数只包含本帧引用的物理缓冲。紧凑区段指至少一个轴的跨度小于 16。剔除比例为按相机方位可排除的 SOLID 面数除以该层总面数，原版仍然绘制全部桶。非轴对齐和退化面归入 Other。CUTOUT 和 TRANSLUCENT 保持原始顺序。
- 面头 `b.zw` 当前清零。刚体历史姿态、紧凑粒子、材质和纯 AO 留给后续阶段。

### 非地形绘制

`FrontendRenderPass` 在每次绘制时提供当前管线、顶点槽、索引和实际生效的绑定。两条轨道通过 `sequence` 保存全局顺序。地形和屏幕 GUI 不进入绘制数组。

| 渲染域 | 记录内容 | 时域策略 |
| --- | --- | --- |
| `WORLD_LIT` | 原版受管实体、方块、物品、粒子和实体阴影 | `REACTIVE` |
| `WORLD_VFX` | 天空、天气、独立特效、未知管线和被改写的着色器 | `REACTIVE` |
| `WORLD_UI` | 瞄准选框和轮廓、穿墙文本、置顶调试图形 | 轮廓用 `REACTIVE`，穿墙和置顶用 `POST_TEMPORAL` |
| `VIEW_MODEL` | 独立 HUD 投影下的手持物和 3D HUD | `POST_TEMPORAL`，内联流光用 `REACTIVE` |
| `SCREEN_GUI` | 仅作边界标记 | 场景内计数为零 |

语义轨要求原版工厂对象、对应投影切片及可追溯的 CPU 变换。重载时递归检查着色器和引用文件的资源来源。主世界变换按列主序计算 `inverse(viewRotation) × ModelViewMat × translate(ModelOffset)`。手持域保留自己的相机空间。黑盒轨记录管线与采样器标识、光栅摘要、矩形、几何和绑定。接收器依据资源 ID、偏移和长度独立重算主投影 UBO 槽位掩码。

开启 Improved Transparency 后，原版三遍照常执行。采集器只保留标准几何的首遍，依赖真实输入附件的未知多阶段绘制保留各遍。诊断中的 `stageOne` 和 `skipped` 分别计首遍采集和后续跳过的绘制。图像的最后一个采样视图可以比纹理所有者存活更久，资源登记跟随底层图像寿命。

## 实机验证

以下命令按顺序运行。仅显式传入 `-Dluciora.harness.scene=true` 时，测试使用 `runs/scene/saves/LucioraSceneProbe` 专用存档。第一次创建，以后原地复用。探针会改变该测试世界的时间、天气、玩家位置和测试方块，运行完自动退出。普通启动不加载探针。Harness 不进入发布包。

```powershell
foreach ($oit in 'false', 'true') {
    .\gradlew.bat --offline runClientReference "-Dluciora.harness.scene=true" "-Dluciora.harness.oit=$oit"
    .\gradlew.bat --offline runClientNative "-Dluciora.harness.scene=true" "-Dluciora.harness.oit=$oit"
}
.\gradlew.bat --offline verifySceneScreenshots
.\gradlew.bat --offline runClient "-Dluciora.harness.scene=true"
```

参考运行只加载 Harness。专用存档会替换主手物品、生成和清理带测试标签的附魔盔甲架。路线覆盖加载、移动、破坏、玻璃、含水台阶、自然地形，以及瞄准箱子时的选框、盔甲流光和手持剑。Harness 在分配锁内独立查询地形切片，并逐帧核对原版前端绘制次数、手持绘制、主投影绑定和 OIT 子阶段。日志记录各阶段的帧统计，截图写到 `runs/scene/screenshots/`。`verifySceneScreenshots` 比较两种透明度设置各 18 对截图。最后一个场景的比较区域包含盔甲和剑。RGB 通道平均绝对误差超过 3（8 位）时检查失败。动态粒子、掉落物、生物和光照会随时间变化，抽帧比较无法保证所有帧像素完全相同。

## 打包

`packageNativeMod` 将 Release 主库、清单和本仓库 [LICENSE](LICENSE) 打入平台 JAR，并校验文件哈希。可将两台机器生成的 `nativeStageRelease` 目录一起传给打包工具生成通用包。

```powershell
python tools/native.py package --input-jar "build/libs/luciora-<版本>.jar" `
    --stage build/native/stage/windows-x86_64/clang-cl/Release `
    --stage build/native/stage/linux-x86_64/gcc/Release
```
