> - 适用: 回查地形线框的单精度 UV 与导数读回，以及独立线框材质 Pass 的实机验证
> - 权威: 2026-11-29 未提交工作树的隔离实验和正式载荷复核记录，验收门槛以实施计划为准
> - 锚点: `native/shaders/common/mc_atlas.hlsli`, `native/src/scene/mesh_pass.cpp`, `native/src/scene/terrain_feature.cpp`, `native/src/shader/srp_shader_pack.cpp`, `tools/validation/vanilla-scenes.json`, `native/radray.lock.json`

# 三层世界渲染线框导数与独立材质 Pass

2026-11-29 在 Windows、Minecraft 26.3 和 GeForce RTX 4080 上执行。来源为当天未提交工作树、同一套原版 Vulkan 参考和 `tools/validation/vanilla-scenes.json` 世界组。每次捕获经典与 OIT 线框时，均记录 637 个已加载区块列和 308 个可见区段。使用锁定的 RadRay。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [上一轮覆盖与图集读回](2026-11-29-three-tier-world-rdg-wireframe-atlas-hardware.md)

## 透视插值与相邻像素导数

用各 UV 分量的低 24 位与原有 12 位坐标读回恢复单精度位模式。每张有 84 个超差位置，双后端的两轴均可唯一解码。其中 80 个位置的量化 UV 一致，D3D12 重建的线段在图集重映射时有一轴执行 `0/0`。对这 80 个差分轴，Vulkan 相对 D3D12 的单精度末位差值为 0（55 个）、+1（23 个）、+2（1 个）和 −1（1 个）。80 个位置中有 22 个位置两轴的 UV 位模式完全相同。55 个差分轴在相同 UV 位模式下仍得到不同导数，单凭中心像素的 UV 无法解释这些差分。证据见 `build/s3-wire-exact-uv-analysis.log`。

在这 80 个位置选中的 D3D12 重建边上，差分轴的两个端点 UV 都相等，裁剪空间 `w` 都不同。差分轴有 18 个是 U，62 个是 V。按各轴 UV 当前值的浮点间隔量化导数后，D3D12 的 `ddx` 和 `ddy` 在 80 个位置均读为零。Vulkan 在 77 个位置至少一条导数非零，读回值在 −2 到 +2 个间隔之间。两端中心 UV 位模式相同的 55 个位置全部属于这 77 个。证据见 `build/s3-wire-gradient-unit-capture.log` 和 `build/s3-wire-gradient-unit-analysis.log`。

在 Vulkan 保留原栅格和几何，另传递 `noperspective` 的 `(uv/w, 1/w)`。片元着色器分别用插值后的 `1/w` 作除数、用其倒数作乘数，或用 `SV_Position.w` 作除数。三个变体的两张线框输出分别逐像素一致，每张最大通道误差为 87，97 个像素超差，其中 27 个与 D3D12 的 84 个超差位置重合。两个后端的诊断变体直接互比时，每张为 146 个超差像素。证据见 `build/s3-wire-projective-live-capture.log` 和 `build/s3-wire-projective-live-analysis.log`。

保留 Vulkan 的硬件透视插值，仅将图集计算中的隐式导数改为显式细导数或粗导数。细导数在两张线框上均逐像素复现参考。粗导数在每张图改变 760 个像素，14 个超过阈值，最大通道误差为 58，其中 5 个与 D3D12 的 84 个超差位置重合。细导数、粗导数和三个透视恢复变体的其余 8 张世界场景图均达到阈值。

## 深度候选与投影平面

保持单位宽矩形覆盖。改用第一条并列深度边或以双精度比较深度，84 个超差位置均保持原样。先舍入端点深度后恢复 1 个位置、新增 2 个位置。另以双精度斜率构造 UV/W 与 1/W 的平面，用显式单精度乘加在屏幕像素中心计算邻点值。各结果同时适用于两张线框。

| 插值或深度诊断 | 最大通道误差 | 超差像素 | 原有超差恢复 | 新增超差 |
| --- | ---: | ---: | ---: | ---: |
| 隔离线框基线 | 168 | 84 | 0 | 0 |
| 取首条并列深度边 | 168 | 84 | 0 | 0 |
| 双精度比较深度 | 168 | 84 | 0 | 0 |
| 先舍入端点深度 | 168 | 85 | 1 | 2 |
| 相对原点的屏幕坐标平面 | 92 | 277 | 47 | 240 |
| 绝对屏幕坐标平面 | 181 | 295 | 36 | 247 |
| 平面沿边方向标量求值，按细导数邻点 | 106 | 273 | 45 | 234 |
| 平面沿边方向标量求值，按粗导数邻点 | 106 | 273 | 45 | 234 |
| 只在等 UV 且异 w 的轴上替换导数，按屏幕坐标求值 | 106 | 174 | 57 | 147 |
| 只在等 UV 且异 w 的轴上替换导数，按沿边标量求值 | 106 | 273 | 45 | 234 |
| 只在等 UV 且异 w 的轴上替换导数与中心 UV，按屏幕坐标求值 | 92 | 165 | 47 | 128 |

仅修改端点 UV 相同且端点 `w` 不同的轴，仍引入多于恢复数量的超差像素。隔离线框基线保留每张 84 个超差。证据见 `build/s3-wire-last-depth-capture.log`、`build/s3-wire-pixel-plane-capture.log`、`build/s3-wire-flat-plane-capture.log` 和 `build/s3-wire-gradient-unit-analysis.log`。

## 独立线框材质 Pass

在隔离 Native 工作树编译 Release 运行库。通过 `MeshPassResources::Create` 为 D3D12 驻留地形线框查找 `raynium:d3d12_wireframe`。独立 Pass 复用 SOLID 的显式资源布局和顶点输入，绑定由动态视口驱动的单位宽矩形着色器与保守光栅填充 PSO。普通地形仍使用原前向材质。Vulkan 及无独立 Pass 的 D3D12 保留原线框 PSO。

仅在隔离资源目录追加该 Pass。逐条核对 SRP v2 包中的 696 条原阶段记录及字节码、原有家族布局。新增 Pass 共有 12 条记录，其中 D3D12 SOLID 顶点与片元阶段替换为独立线框着色器，其余阶段沿用原字节码。证据见 `build/s3-wire-integrated-pack-proof.log`、`build/s3-wire-integrated-native-build.log` 和 `build/s3-wire-integrated-native-stage.log`。

在仓库根以 `python -u build/s3_wire_integrated_capture.py` 驱动隔离 Release。三个实机对照共享同一 Native 运行库和原版基线。下表的线框统计分别适用于经典与 OIT 线框。

| 资源包与后端 | 其余世界组图像通过 | 线框最大通道误差 | 每张线框超差像素 |
| --- | ---: | ---: | ---: |
| 带独立 Pass，D3D12 | 8/8 | 168 | 84 |
| 带独立 Pass，Vulkan | 8/8 | 0 | 0 |
| 原资源包，D3D12 | 8/8 | 253 | 54,847 |

带独立 Pass 时 D3D12 其余 8 张图的最大通道误差均不超过 2。逐像素复核两张线框，D3D12 独立 Pass 分别复现原 84 像素诊断图，Vulkan 分别复现正式 Vulkan 图，换回原资源包的 D3D12 分别复现正式 D3D12 图。证据见 `build/s3-wire-integrated-capture.log`、`build/s3-wire-integrated-output-audit.log` 和 `build/validation/s3-wire-integrated-pack/` 各后端的 `differences/report.json`。

原型使用 `ps_6_1` 的 `GetAttributeAtVertex`、保守光栅和双精度计算。上一轮设备探针显示 RTX 4080 支持像素着色器重心坐标，Intel UHD 770 的对应能力标志为假。本次仅在 RTX 4080 上运行该 Pass。证据见 `build/s3-d3d12-barycentric-caps.log`。

## 正式载荷复核

从仓库根运行 `python build/s3_terrain_projection_revalidate.py verify` 和 `python build/s3_visual_current_readback_audit.py build/validation/s3-terrain-projection-official 121`。复核当前 Release 着色器与 Native 载荷、11 组正式对照的输入和 33 份游戏日志。正式矩阵包含 86 场与 37 张导出图，D3D12 为 121/123，Vulkan 为 123/123。D3D12 超差仍集中在经典及 OIT 线框，两个最大通道误差均为 253，每张有 54,847 个像素超过 2。锁文件与 RadRay 工作树复核通过。

逐行复核已有正式 Release 的原存档 Tideworn 跑图 `frame-slot-memory.csv`。D3D12 的 186,720 批及 Vulkan 的 169,681 批在预热后均为零 `linearOverflowCalls`，实际采样时长分别为 240.053 秒和 240.054 秒。本轮隔离捕获使用视觉夹具，当前 S5 待通过的门槛仍是两张 D3D12 线框。复核证据见 `build/s3-wire-standalone-pass-benchmark-audit.log`。[正式视觉与原存档记录](2026-11-29-three-tier-world-rdg-d3d12-terrain-projection.md)
