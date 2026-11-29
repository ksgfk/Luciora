> - 适用: 回查地形线框选中边的端点、片元组插值和 Vulkan 重放
> - 权威: 2026-11-29 未提交工作树的隔离诊断、实机采集和像素读回，验收门槛以实施计划为准
> - 锚点: `native/shaders/terrain_common.hlsli`, `native/shaders/common/mc_atlas.hlsli`, `native/src/scene/mesh_pass.cpp`, `tools/validation/vanilla-scenes.json`, `native/radray.lock.json`

# 三层世界渲染线框端点与片元组重放

2026-11-29 于 Windows、Minecraft 26.3 和 GeForce RTX 4080 上执行。沿用锁定版 RadRay、同一世界组夹具和原版 Vulkan 参考。对前一轮 D3D12 隔离线框每张剩余 84 个超差位置，取其中量化 UV 一致且 D3D12 有一轴发生 `0/0` 的 80 个位置继续读回。[实施计划](2026-11-29-three-tier-world-rdg-and-native-modularization-plan.md) · [独立线框 Pass 验证](2026-11-29-three-tier-world-rdg-wireframe-standalone-pass.md)

## 线段端点与投影

D3D12 分次输出被选中边的两个端点的屏幕位置、裁剪空间 `w` 和片元中心的线段投影参数 `t`。截图保留 24 位 RGB 信息，端点 `w` 的高 8 位另行编码。按渲染目标的坐标方向翻转截图行后，使用量化端点重算 `t`。每张 80 个位置中有 35 个参数与原片元位模式相同，73 个相差不超过 1 个单精度末位，80 个均相差不超过 2 个末位，且 8 位量化读回全部吻合。片元中心到选中边的垂线距离为约 0.002 到 0.499 像素。

两张线框的统计一致。测得端点 `w` 为 7.798 到 15.872，量化后屏幕线长为 6.005 到 63.441 像素。数据通过 `python -u build/s3_conservative_wire.py capture` 的 `edgeword` 诊断获取，计算见 `python -u build/s3_wire_endpoint_replay.py`。证据见 `build/s3-wire-edge-word-capture.log` 和 `build/s3-wire-endpoint-replay.log`。

## Vulkan 片元组

在原 Vulkan 线条上读回 `SV_Position.w` 的单精度位模式。使用细导数恢复同一 2×2 片元组中水平和垂直相邻片元的 `w` 与 UV，避免把不同线条恰好覆盖的最终截图像素当作邻片元。保持 D3D12 的量化端点，先以双精度重建 `1/w` 平面，再取其单精度值。每张的中心差值按末位计数为 0（5 个）、+1（44 个）、+2（30 个）和 +3（1 个）。80 个位置中有 39 个的三处 `w` 样本误差完全相同。重建 `w` 的邻点步长与实测值的差异均不超过一个末位，且水平和垂直分别有 57 个和 50 个完全相同。

Vulkan 读回确认原世界组在两个后端都按相反方向映射截图行。对 80 个位置的差分轴，精确位模式证明 77 个位置的水平或垂直邻点 UV 至少改变一个末位，幅度最多两个末位。以量化端点重放 UV/W 和 1/W 的平面时，所测公式中最多有 7 个位置在三处都匹配实测 UV。直接用实测的 Vulkan `SV_Position.w` 作除数，最多有 4 个位置三处都匹配。证据见 `build/s3-wire-quad-witness-capture.log` 和 `build/s3-wire-endpoint-replay.log`。

另外采集量化前的位置，用相对于量化位置的浮点位模式差进行无损读回。在这 80 个位置，两个端点的两轴均落入编码范围。用量化前的端点重建平面，中心 `1/w` 最大误差增至 131 个末位，80 个位置中有 11 个相差不超过 2 个末位。

实机 Vulkan 另外传递 `noperspective` 的 `(uv/w, 1/w)`。其中 `1/w` 在 80 个位置与 `SV_Position.w` 逐位相同。用另一分量作分子直接求商，61 个位置复现原透视 UV，5 个小一个末位，14 个大一个末位。证据见 `build/s3-wire-projective-split-capture.log` 和 `build/s3-wire-endpoint-replay.log`。

## 独立光栅重放

在 `build/validation/s3-wire-dynamic-viewport/raynium/wire-rectangle-probe/` 生成并编译重放着色器。端点数据来自实机读回，重放视口同为 1280×720。每次绘制以单像素裁剪框选中样本，使用显式 push constant 指定端点基址。线列表直接使用两个端点和对应 `w`，矩形由两个三角形组成，宽度为一个像素。读回为 RGBA32_FLOAT。D3D12 的位置 `w` 取倒数后与 Vulkan 值对照。

Vulkan 线列表使用量化前或量化后的端点，均在 80 个位置复现游戏内原生线条的中心 UV、两条细导数和 `1/w` 位模式。用相同的量化端点在 D3D12 默认线列表上覆盖到 67 个位置，只有 1 个位置的 UV 与两条细导数同时匹配。直接在着色器里以 GPU 倒数配合实测线段参数重建，Vulkan 线列表分别只有 5 个 `1/w` 与 43 个中心 UV 匹配。

矩形两端均覆盖全部 80 个位置，且两个后端在每个变体上均逐位匹配彼此的中心 UV 与两条细导数。与原生 Vulkan 线条的统计如下。

| 矩形顶点属性 | 中心 UV 匹配位置 | UV 与两条细导数同时匹配 | Vulkan `1/w` 最大末位误差 | D3D12 `1/w` 最大末位误差 |
| --- | ---: | ---: | ---: | ---: |
| 直接沿用线段端点属性 | 29 | 4 | 62 | 63 |
| 按角点量化后在线段上的投影重建 `w` | 34 | 4 | 2 | 3 |
| 重建 `w` 并维持端点 `uv / w` 的投影平面 | 30 | 4 | 2 | 3 |
| 重建 `w` 并维持端点 `uv * (1 / w)` 的投影平面 | 33 | 5 | 2 | 3 |

复算角点 `w` 降低了分母误差。仅改变角点的 UV 权重，对逐位复现整组 UV 的改善有限。运行 `python -u build/s3_wire_game_edge_replay.py prepare`、隔离 Release 的 `s3_wire_rectangle_probe --gtest_filter=RectangleProbe.GameEdgeLineReplay` 和 `python -u build/s3_wire_game_edge_replay.py compare`。证据见 `build/s3-wire-game-edge-replay-aligned-probe.log` 及 `build/s3-wire-game-edge-replay-aligned-analysis.log`。

## 正式 Release 复核

用已有正式矩阵核对 Release 载荷、11 组输入和 33 份游戏日志。86 场与 37 张导出图的结果为 D3D12 121/123、Vulkan 123/123。D3D12 两张线框最大通道误差为 253，各有 54,847 个像素超过 2。以上端点重放与矩形对照属于隔离诊断。S5 仍待通过两张正式 D3D12 线框。[正式视觉与原存档记录](2026-11-29-three-tier-world-rdg-d3d12-terrain-projection.md)
