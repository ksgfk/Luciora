> - 适用: 回查三层世界渲染的图集导数、线条投影与 S5 复采
> - 权威: 2026-11-29 的实现与实机验证记录，验收标准以计划为准，当前实现见地形渲染、Shader pack 与构建与测试
> - 锚点: `native/shaders/common/mc_atlas.hlsli`, `native/shaders/vanilla/strokes/strokes.hlsli`, `src/harness/java/dev/raynium/harness/validation/VisualValidation.java`, `tools/validation/vanilla-scenes.json`, `tools/validation/vanilla-interactions.json`

# 三层世界渲染图集导数与线条投影复查

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上执行。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [上轮地形线框复采](2026-11-29-three-tier-world-rdg-terrain-wireframe.md)

## D3D12 图集取样

DXIL 反汇编显示地形图集的 `ddx` 和 `ddy` 生成粗导数。隔离采集的世界边界 OIT 图原有 74 个超阈值像素。仅在 `SampleGrad` 使用细导数时剩 51 个，仅在纹素覆盖范围计算中使用时剩 60 个，两处都使用时剩 1 个。正式 DXIL 用同一组细导数计算覆盖范围和采样。正式矩阵的苦力怕后处理、全景导出和三张末影龙场景达到阈值。世界边界经典与 OIT 图各剩同一位置 `(1020, 313)`。信标投影、信标采样和地形投影的单项对照也复现了特殊场景组剩余的两个单像素差分。证据见 `build/s3-depth-atlas-more.log`、`build/s3-depth-atlas-specials.log` 和 `build/s3-depth-atlas-official-summary.log`。[地形渲染](../../architecture/terrain-rendering.md)

## 线条投影与采集输入

碰撞箱对照记录了裁剪和展开前的 1,094 条线，以及实际提交的三组顶点和自动索引范围。原版与 Vulkan 的模型视图矩阵、世界投影、着色器读取的顶点分量、索引范围和提交顺序一致。原版三组起始顶点为奇数，Raynium 为偶数。保持其余阶段字节码并只翻转 Vulkan 线条的展开奇偶性，仍复现红白交点处的 3 个差分像素。证据见 `build/s3-hitbox-active-vertex-bytes.log` 和 `build/s3-hitbox-odd-base.log`。

独立 Vulkan 类路径换用从原版 GLSL 编译的线条顶点阶段，两次交互组均为 18/18，碰撞箱最大通道误差均为 1。只按原版矩阵顺序编译的 HLSL 对照仍剩 3 个像素。合并矩阵顺序与保留端点裁剪深度后，HLSL 对照两次均为 18/18。正式包复现了该候选的全部阶段字节码，正式交互组仍有相同的 3 个差分像素。证据见 `build/s3-hitbox-original-spirv.log`、`build/s3-hitbox-original-spirv-repeat.log`、`build/s3-hitbox-exact-hlsl.log`、`build/s3-hitbox-exact-hlsl-direct-depth.log` 和 `build/s3-hitbox-exact-hlsl-direct-depth-repeat.log`。[Shader pack](../../architecture/shader-pack.md)

世界与交互组的首场关闭自然刷怪并在召唤指定实体前清除已加载的非玩家实体。新采的原版、D3D12 和 Vulkan 在两组记录到相同的相应实体清单。线框对照中，等待 24 帧有序可见区段与索引计数稳定后，原版自身复采仍出现差分。重建遮挡图之后，两次原版 OIT 线框报告了相同的区段快照，仍有 7 个超阈值像素。等待顶点和索引上传及淡入结束的对照中，两次原版经典线框和 OIT 线框分别相差 7 和 70 个超阈值像素。证据见 `build/s3-wire-input-stability.log`、`build/s3-wire-graph-refresh.log` 和 `build/s3-wire-mesh-upload-fade.log`。[构建与测试](../../guide/build-test.md)

## 正式图像矩阵

逐后端核对了 86 张场景图和 37 张声明导出图，比较和 GPU 日志检查均完成。第一次全量复采 D3D12 为 117/123，Vulkan 为 121/123。采用线条矩阵顺序后的发行包只改变 828 个发布阶段条目中的 4 个 Vulkan 线条顶点阶段，管线布局及所有 D3D12 阶段字节码一致。两版 Native DLL 的字节差异只位于内部构建标识和 PE 时间戳。最终矩阵沿用同一 D3D12 全量采集，并重新采集全部 11 个 Vulkan 配置。证据见 `build/s3-depth-atlas-official-summary.log`、`build/s3-line-projection-final-release-identity.log` 和 `build/s3-line-projection-final-summary.log`。

| 后端 | 达标图像 | 未达标图像及超阈值像素数 |
| --- | ---: | --- |
| D3D12 | 117/123 | 经典线框 54,856，OIT 线框 54,918，世界边界经典、世界边界 OIT、伤害叠加、特殊材质各 1 |
| Vulkan | 120/123 | 经典线框 9，OIT 线框 68，调试碰撞箱 3 |

D3D12 比上轮增加 5 张达标图像。最终 Vulkan 的 OIT 线框出现了第一次全量复采没有出现的差分，地形阶段的字节码一致。两个后端仍有图像超出计划的逐图门槛，S5 视觉验收继续进行。

## 最终包测试与原存档采样

110 项 Java 测试、15 项 Python 测试、Debug 与 Release 各 35 项 CTest 通过。带驱动校验的 Debug 与 Release 各 167 项 Native JUnit 和各 30 项 Vulkan surface 用例通过。双后端真实世界探针通过，覆盖经典透明顺序、OIT 船内水体遮罩与三阶段云、7 个局部目标、外部 OIT 消费及主目标替换、`test_urp` 深度叠加，以及地形与 OIT 合成的 GLSL 覆盖。Windows x86_64 Release JAR 完成包结构、Native 文件和默认着色器包一致性校验。证据见 `build/s3-line-projection-final-native-validation.log`、`build/s3-line-projection-final-world-probe.log` 和 `build/s3-line-projection-final-release.log`。

最终包通过目录联接使用 Tideworn 同一原存档，沿用相同的天气、昼夜与航线命令。两场各预热 60 秒、采样至少 240 秒，均关闭 profiler 和 JFR。逐行检查 `frame-slot-memory.csv`。

| 后端 | 采样批次 | 线性溢出调用 | 客户端帧间隔 P50 |
| --- | ---: | ---: | ---: |
| D3D12 | 185,476 | 0 | 1.2219 ms |
| Vulkan | 172,976 | 0 | 1.3156 ms |

证据见 `build/s3-line-projection-final-bench-verified.log`、`build/benchmarks/s3-full/tideworn-d3d12/20261129-095806-747675/` 和 `build/benchmarks/s3-full/tideworn-vulkan/20261129-100330-063629/`。
