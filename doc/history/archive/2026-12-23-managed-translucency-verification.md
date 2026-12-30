# Pre-M3 经典半透明收官与 `205fa8e` 验收记录

对应[实施计划](2026-12-23-managed-translucency-plan.md)。本文汇总命令带回池解耦（P0，`aea2dec` / `9e77fe6`）、受管经典半透明（P1，`205fa8e` / `7f7ca1d`）、已证伪的紧凑四边形顺序表实验（P2，`6eaa50b`）以及 `205fa8e` 的两轮 Tideworn 双后端验收结果。

配套归档数据：

- [阶段中段飞行与顺序表对照 CSV](2026-12-23-managed-translucency-stages.csv)（`a001472` 基线及 P0 / P1 / P1 复测 / P2 共 12 行，15–30 秒中段窗口、命令带分桶与上传量）
- [`205fa8e` Tideworn 分场与基线明细 CSV](2026-12-23-managed-translucency-verification.csv)（8 场 Luciora 与 4 场历史基线的静止/飞行共 24 行）
- [`205fa8e` 飞行逐秒 FPS 曲线 CSV](2026-12-23-managed-translucency-route.csv)（0–45 秒每秒中位帧率）

原始 JSON、逐帧 CSV、日志与截图仍保留在本机忽略目录 `build/benchmarks/` 与 `build/probes/`。

## 结论与分支处置

- **P0（`aea2dec`，对应原实现提交 `9e77fe6`）通过并合入 `develop`**：按回池后的零基绘制容量保留命令带，记录回收原因与跑图分桶。D3D12 在 `nonMdiDraws` 跨过 `1,040` 的无新区段构建帧阶跃消除，`tapeRefsRejected` 归零。
- **P1（`205fa8e`，对应原实现提交 `7f7ca1d`）通过并合入 `develop`**：场景 ABI 维持 v11，GPU ABI 为 77。按当帧 `WorldPipeline` 透明契约同步准入，半透明专属大页（`64 MiB` 顶点 / `16 MiB` 索引）配合严格保序 MDI 在 D3D12 与 Vulkan 双后端稳定收敛至 **1.000 次/批次**。`205fa8e-fabric-dx-vk-2` 飞行两轮中位数相对历史原版提升 **+88.7%**（D3D12）与 **+83.8%**（Vulkan），相对 `a001472` 提升 **+47.7%** 与 **+20.2%**。
- **P2（`6eaa50b`，GPU ABI 78）证伪，不合入 `develop`**：本地分支 `experiment/managed-quad-order` 已重命名归档为 `archive/managed-quad-order-6eaa50b`（沿用 `archive/legacy-urp-765100c` 归档约定）。P2 在双后端的半透明 GPU 时间分别增加 **+8.17%**（D3D12）与 **+5.08%**（Vulkan），且仍需同时保留原始索引以便当帧无损回放，合计上传量与 CPU 上传时间均上升。
- **P3（跨页 `RawBuffer` 描述符数组）未触发**：P1 在双后端 32 视距 Tideworn 全程已稳定为每批次 1 次半透明 MDI，无需推进跨页描述符数组。

## 测试环境与口径

- 硬件与驱动：i7-13700K · RTX 4080 · NVIDIA 621.47 · Windows x86-64
- 游戏与模组：Minecraft Java 26.4 · Fabric Loader `0.20.1` · Fabric API `0.169.3+26.4` · Sodium `0.9.4+mc26.4`（仅 Sodium 组合安装）
- 上游锁：RadRay `57bef5d24e1b2c5b6826273bc1969c24b1b1e902` · LuisaCompute `97b669231ee571858f73f9ef3f3a74a11d54e7a6`
- 跑图预设：[tideworn.json](../../../tools/benchmarks/tideworn.json)，1920×1080，视距 32，模拟距离 8，关闭垂直同步与 OIT；每场独立 JVM 原地加载 `run/saves/§bTideworn_v4.1 1.20+`，预热前通过预设 `commands` 固定关闭天气与时间推进、晴天、正午、旁观模式与同一起点。
- `p1-final` 与 `205fa8e-fabric-dx-vk-2` 的 `vanilla-*` 场次具有完全相同的 `classes`（`1f553e4c907f4c49c290e1f1f583c6fffa197d689396bf58b25e09e8881579f8`）、`rhiBuildId` 与 `nativeBuildId`。

## P0–P2 阶段中段飞行对照（15–30 秒）

明细见 [阶段对照 CSV](2026-12-23-managed-translucency-stages.csv)。普通绘制按总绘制减地形 MDI 计算；1% Low 取最慢 1% 帧时的均值倒数；回收的 GPU 批次与 Java 帧可能错位。`a001472` 基线与 P0 尚无独立受管半透明 GPU 计时。

| 阶段 | 后端 | 帧数 | FPS | 主线程 ms | GPU ms | P99 ms | 1% Low FPS | 普通绘制 | 绑定 | 半透明 MDI / 批次 | 半透明 GPU μs | 引用拒绝 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `a001472` 基线 | d3d12 | 6,083 | 405.6 | 2.394 | 0.883 | 7.940 | 82.8 | 1,097.64 | 12,998.4 | — | — | — |
| `a001472` 基线 | vulkan | 8,858 | 590.5 | 1.632 | 0.907 | 6.479 | 96.9 | 1,080.78 | 12,823.6 | — | — | — |
| P0（`aea2dec`/`9e77fe6`） | d3d12 | 6,990 | 466.0 | 2.088 | 0.891 | 7.235 | 90.4 | 1,060.54 | 12,564.8 | — | — | 0 |
| P0（`aea2dec`/`9e77fe6`） | vulkan | 7,963 | 531.0 | 1.813 | 0.903 | 6.921 | 94.1 | 1,099.61 | 13,042.6 | — | — | 0 |
| P1 第 1 轮（`7f7ca1d`） | d3d12 | 11,724 | 781.7 | 0.957 | 0.932 | 5.347 | 128.4 | 19.24 | 99.7 | 1.000 | 83.95 | 0 |
| P1 第 1 轮（`7f7ca1d`） | vulkan | 11,813 | 787.6 | 0.956 | 0.969 | 5.169 | 132.9 | 19.15 | 99.1 | 1.000 | 81.73 | 0 |
| P1 第 2 轮（`7f7ca1d`） | d3d12 | 11,322 | 754.8 | 1.016 | 0.936 | 5.734 | 122.3 | 19.44 | 100.3 | 1.000 | 85.39 | 0 |
| P1 第 2 轮（`7f7ca1d`） | vulkan | 11,472 | 764.8 | 1.020 | 0.966 | 5.408 | 124.6 | 19.29 | 99.5 | 1.000 | 80.60 | 0 |
| P1 复测（`205fa8e`/`7f7ca1d`） | d3d12 | 11,322 | 754.8 | 1.067 | 0.926 | 5.681 | 121.3 | 19.36 | 99.7 | 1.000 | 82.89 | 0 |
| P1 复测（`205fa8e`/`7f7ca1d`） | vulkan | 11,038 | 735.9 | 1.074 | 0.961 | 5.556 | 120.5 | 19.51 | 100.3 | 1.000 | 82.38 | 0 |
| P2（`6eaa50b`，ABI 78） | d3d12 | 11,478 | 765.3 | 0.994 | 0.939 | 5.668 | 117.7 | 19.32 | 99.7 | 1.000 | 89.66 | 0 |
| P2（`6eaa50b`，ABI 78） | vulkan | 11,750 | 783.3 | 0.967 | 0.980 | 5.246 | 125.2 | 19.17 | 99.1 | 1.000 | 86.56 | 0 |

P1 前两轮交换后端先后顺序；P1 复测补充了线框支持、管线检查与索引上传计时。P1 复测的整帧 GPU 时间比 P0 分别增加约 `0.035 ms`（D3D12）与 `0.058 ms`（Vulkan）。P2 与 P1 复测在每个后端仅各做一轮配对，不作统计显著性推断。

### 命令带回池分桶（D3D12，无新区段构建帧）

- `a001472` 基线：普通绘制 `1,030–1,034` 中位帧时为 `1.3013 ms`（277 帧），`1,040–1,044` 跳升至 `2.4315 ms`（31 帧）。
- P0（`aea2dec`/`9e77fe6`）：普通绘制 `1,030–1,034` 中位帧时为 `1.2521 ms`（464 帧），`1,040–1,044` 收敛至 `1.3353 ms`（540 帧），`tapeRefsRejected = 0`。

### P2 顺序表与原始索引上传对照（15 秒窗口累计）

顺序表含 4 字节末尾对齐；为保障当帧回放，原始索引仍须同步上传。

| 后端 | 阶段 | 原始索引 MiB | 顺序表 MiB | 合计 MiB | CPU 累计 ms | 半透明 GPU 相对 P1 复测 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| d3d12 | `p1-final` | 108.25 | 0.00 | 108.25 | 183.8 | +0.00% |
| d3d12 | `p2` | 109.24 | 18.25 | 127.49 | 203.7 | +8.17% |
| vulkan | `p1-final` | 107.53 | 0.00 | 107.53 | 175.9 | +0.00% |
| vulkan | `p2` | 107.66 | 17.98 | 125.64 | 204.4 | +5.08% |

## 场景视觉、动态回退与多模组验证

每个后端按 9 个阶段、两个采样时刻、经典与 OIT 两种模式比较 36 对截图，沿用同源原版参考图，要求检查区域平均 RGB 绝对误差（MAE）`< 3`。第 5 阶段包含船、水与多层染色玻璃，第 7 阶段面向海岸。

| 阶段 | 后端 | 截图对数 | 最大 MAE | 第 5 阶段最大 MAE | 第 7 阶段最大 MAE | 原始日志 |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| P1 | d3d12 | 36 | 1.079 | 0.181 | 0.589 | `build/probes/mt-p1-classic/vanilla-screens.log` |
| P1 | vulkan | 36 | 1.277 | 0.186 | 0.362 | `build/probes/mt-p1-vk/vanilla-screens.log` |
| P2 | d3d12 | 36 | 1.192 | 0.189 | 0.461 | `build/probes/mt-p2-d3d12/vanilla-screens.log` |
| P2 | vulkan | 36 | 1.481 | 0.179 | 0.467 | `build/probes/mt-p2-vulkan/vanilla-screens.log` |

- 四组经典模式日志均在 `epoch 2` 输出 `Translucency switches verified in epoch 2`：由 `TranslucencyProbe` 在同一场景纪元内连续 11 帧切换经典、OIT、线框与 `luciora:passthrough`，核对首遍间接绘制记录数。限制：截图在模式稳定后采样，未对切换瞬态的每一帧做逐像素比较。
- P1 双后端 `luciora:modern` 探针完成无错误（`build/probes/mt-p1-modern-dx/`、`build/probes/mt-p1-modern-vk/`，`errors=0`、`L3`）。
- P1 `luciora + Sodium` Vulkan 探针（`build/probes/mt-p1-sodium/`）记录 `Terrain epoch L3=false veto=external terrain owner`、`terrain=ExternalRhiProvider L1`、`errors=0`，受管地形与半透明绘制均为 0。

## `205fa8e` Tideworn 全矩阵验收

原始汇总位于 `build/benchmarks/205fa8e-fabric-dx-vk-2/`；分场与基线明细见 [验收 CSV](2026-12-23-managed-translucency-verification.csv)，逐秒曲线见 [航线 CSV](2026-12-23-managed-translucency-route.csv)。

四个 Luciora 组合使用完整 Fabric API、`luciora:vanilla`（LDR，关闭 profiler 与 driver validation），正反序各测 2 轮（共 8 个独立 JVM），汇总表取两轮中位数。原版与单装 Sodium 基线引用同机 `build/benchmarks/tideworn-m1/audit.json` 两轮历史数据（Mojang Vulkan，未在本次重跑）；上一提交对照引用 `build/benchmarks/a001472-fabric-dx-vk-1/audit.json` 单轮历史数据。

### 静止 15 秒（两轮中位数）

| 组合 | FPS | 相对原版 | 相对同环境 | 相对 `a001472` | 1% Low FPS | 1% Low 相对同环境 | P99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 原版 · Mojang Vulkan | 683.4 | — | — | — | 250.1 | — | 2.51 |
| Sodium · Mojang Vulkan | 779.8 | +14.1% | — | — | 450.6 | — | 1.64 |
| Luciora · D3D12 | 860.4 | +25.9% | +25.9% | -1.8% | 553.2 | +121.2% | 1.51 |
| Luciora · Vulkan | 909.7 | +33.1% | +33.1% | +3.4% | 610.4 | +144.0% | 1.44 |
| Luciora + Sodium · D3D12 | 804.0 | +17.6% | +3.1% | -3.6% | 523.7 | +16.2% | 1.56 |
| Luciora + Sodium · Vulkan | 763.2 | +11.7% | -2.1% | -0.7% | 566.8 | +25.8% | 1.64 |

### 飞行 45 秒（两轮中位数）

| 组合 | FPS | 相对原版 | 相对同环境 | 相对 `a001472` | 1% Low FPS | 1% Low 相对同环境 | P99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 原版 · Mojang Vulkan | 420.3 | — | — | — | 77.6 | — | 7.65 |
| Sodium · Mojang Vulkan | 864.1 | +105.6% | — | — | 190.8 | — | 2.92 |
| Luciora · D3D12 | 793.1 | +88.7% | +88.7% | +47.7% | 113.9 | +46.8% | 5.54 |
| Luciora · Vulkan | 772.5 | +83.8% | +83.8% | +20.2% | 112.9 | +45.5% | 5.66 |
| Luciora + Sodium · D3D12 | 927.9 | +120.8% | +7.4% | -4.1% | 193.7 | +1.5% | 2.97 |
| Luciora + Sodium · Vulkan | 863.3 | +105.4% | -0.1% | -0.6% | 193.3 | +1.3% | 3.02 |

### 本轮分场明细（8 场）

| 会话 | 场景 | FPS | 1% Low FPS | P50 ms | P99 ms | 主线程 ms | GPU ms | 管线注册 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `1-vanilla-vanilla-d3d12` | 静止 | 877.8 | 605.5 | 1.08 | 1.46 | 0.491 | 1.116 | 20.77 |
| `1-vanilla-vanilla-d3d12` | 飞行 | 794.8 | 113.9 | 0.98 | 5.54 | 0.958 | 0.905 | 20.77 |
| `2-vanilla-vanilla-d3d12` | 静止 | 843.0 | 501.0 | 1.13 | 1.55 | 0.513 | 1.160 | 16.44 |
| `2-vanilla-vanilla-d3d12` | 飞行 | 791.5 | 113.8 | 0.99 | 5.55 | 0.938 | 0.907 | 16.44 |
| `1-vanilla-vanilla-vulkan` | 静止 | 925.4 | 586.3 | 1.03 | 1.43 | 0.480 | 1.048 | 12.52 |
| `1-vanilla-vanilla-vulkan` | 飞行 | 776.9 | 114.9 | 1.00 | 5.59 | 0.968 | 0.940 | 12.52 |
| `2-vanilla-vanilla-vulkan` | 静止 | 894.1 | 634.4 | 1.06 | 1.45 | 0.412 | 1.091 | 14.98 |
| `2-vanilla-vanilla-vulkan` | 飞行 | 768.1 | 110.9 | 1.01 | 5.72 | 0.975 | 0.940 | 14.98 |
| `1-sodium-vanilla-d3d12` | 静止 | 804.0 | 500.8 | 1.19 | 1.56 | 0.330 | 1.227 | 13.93 |
| `1-sodium-vanilla-d3d12` | 飞行 | 929.6 | 193.6 | 0.98 | 2.96 | 0.696 | 0.955 | 13.93 |
| `2-sodium-vanilla-d3d12` | 静止 | 804.0 | 546.6 | 1.19 | 1.56 | 0.323 | 1.227 | 13.51 |
| `2-sodium-vanilla-d3d12` | 飞行 | 926.1 | 193.8 | 0.98 | 2.97 | 0.690 | 0.958 | 13.51 |
| `1-sodium-vanilla-vulkan` | 静止 | 764.7 | 545.6 | 1.25 | 1.64 | 0.387 | 1.284 | 11.70 |
| `1-sodium-vanilla-vulkan` | 飞行 | 865.0 | 196.3 | 1.07 | 2.97 | 0.744 | 1.052 | 11.70 |
| `2-sodium-vanilla-vulkan` | 静止 | 761.7 | 588.1 | 1.26 | 1.64 | 0.345 | 1.290 | 13.10 |
| `2-sodium-vanilla-vulkan` | 飞行 | 861.6 | 190.2 | 1.06 | 3.06 | 0.736 | 1.050 | 13.10 |

### 飞行路线分段（0–15 / 15–30 / 30–45 秒）

| 组合 | 0–15 秒 | 15–30 秒 | 30–45 秒 |
| --- | ---: | ---: | ---: |
| 原版 · Mojang Vulkan | 429.4 | 412.6 | 418.8 |
| Sodium · Mojang Vulkan | 884.6 | 876.7 | 831.0 |
| Luciora · D3D12 | 828.2 | 799.3 | 751.8 |
| Luciora · Vulkan | 798.6 | 780.6 | 738.4 |
| Luciora + Sodium · D3D12 | 969.7 | 929.1 | 884.8 |
| Luciora + Sodium · Vulkan | 899.0 | 862.0 | 828.9 |

### 地形提交（中位数）

| 组合 | 场景 | L3 可见区段 | SOLID 索引 | CUTOUT 索引 | 半透明索引 | 半透明 MDI / 子绘制 | 地形 MDI | 主线程 ms | GPU ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Luciora · D3D12 | 静止 | 4,295.0 | 14,920,839 | 16,511,907 | 2,995,065 | 1.0 / 2,237.5 | 22.50 | 0.502 | 1.138 |
| Luciora · D3D12 | 飞行 | 4,522.9 | 14,392,859 | 13,741,951 | 2,745,217 | 1.0 / 2,197.0 | 35.39 | 0.948 | 0.906 |
| Luciora · Vulkan | 静止 | 3,964.0 | 13,612,368 | 15,179,850 | 2,607,471 | 1.0 / 1,990.0 | 21.00 | 0.446 | 1.070 |
| Luciora · Vulkan | 飞行 | 4,528.5 | 14,402,236 | 13,741,668 | 2,746,199 | 1.0 / 2,197.6 | 35.34 | 0.971 | 0.940 |
| Luciora + Sodium · D3D12 | 静止 | — | 15,479,802 | 17,525,610 | — | — | — | 0.326 | 1.227 |
| Luciora + Sodium · D3D12 | 飞行 | — | 13,774,567 | 12,718,044 | — | — | — | 0.693 | 0.957 |
| Luciora + Sodium · Vulkan | 静止 | — | 15,479,802 | 17,525,598 | — | — | — | 0.366 | 1.287 |
| Luciora + Sodium · Vulkan | 飞行 | — | 13,778,777 | 12,729,537 | — | — | — | 0.740 | 1.051 |

### 重建、内存、分配与采样规模

| 组合 | 整场显存采样峰值 MiB | 全视距重建 ms | 静止分配 KiB/帧 | 飞行分配 KiB/帧 | 飞行 GC 次/ms | 静止帧数（合计） | 飞行帧数（合计） |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 原版 · Mojang Vulkan | 1,004.7 | 574.1 | 1,647.0 | 2,195.2 | 35.5 / 570 | 20,504 | 37,826 |
| Sodium · Mojang Vulkan | 3,266.1 | 2,862.7 | 112.3 | 402.2 | 25.0 / 440 | 23,394 | 77,771 |
| Luciora · D3D12 | 957.0 | 664.0 | 90.1 | 366.2 | 23.0 / 350 | 25,813 | 71,384 |
| Luciora · Vulkan | 977.8 | 623.8 | 92.5 | 374.8 | 23.0 / 344 | 27,292 | 69,528 |
| Luciora + Sodium · D3D12 | 3,263.5 | 3,000.4 | 138.6 | 410.4 | 26.5 / 461 | 24,122 | 83,509 |
| Luciora + Sodium · Vulkan | 3,207.3 | 3,029.4 | 128.4 | 420.9 | 25.0 / 432 | 22,897 | 77,700 |

## 检查范围与运行时指纹

- 本机日志记录的 `205fa8e` 最终门禁：Gradle `check`（含 22 项 Python 工具单测与打包结构校验，`build/mt-final-check.log`）、4 项 Release RHI CTest（`gpu.abi`、`gpu.visible_scene`、`gpu.xir_rhi`、`gpu.spirv_dxil`，`build/mt-final-native.log`）通过；`build/mt-tidy.log` 显示对 6 个改动编译单元的 `clang-tidy` 扫描仍会报告既有头文件 `gpu.h` / `visible_scene.h` 的命名规则提示。原 `build/benchmarks/managed-translucency.md` 另记载 Native Debug/Release 测试、`clang-format` 与改动行无新 `clang-tidy` 诊断。
- 运行时指纹（`205fa8e-fabric-dx-vk-2`）：
  - RHI Build ID：`adcc77a39d7f6e9ffabdfa4baefafe843ef1f5868d592d140f84c6c4908833db`
  - Native Build ID：`b14cd6ccbbea194272fbe80f796ebc3353cc8df776720366a0c9fad2a2057c87`
  - `vanilla-d3d12`: `backend=d3d12 pipeline=luciora:vanilla terrain=VanillaTerrainAdapter L3 capabilities=0x670 lit=0x0 vfx=0x0 ui=0x0 hand=0x0 pipelines=118 registerNs=16439900 canvas=LDR passthrough rigidDeferred=0 rigidReplayed=0 veto=none`
  - `vanilla-vulkan`: `backend=vulkan pipeline=luciora:vanilla terrain=VanillaTerrainAdapter L3 capabilities=0x670 lit=0x0 vfx=0x0 ui=0x0 hand=0x0 pipelines=118 registerNs=14978400 canvas=LDR passthrough rigidDeferred=0 rigidReplayed=0 veto=none`
  - `sodium-d3d12`: `backend=d3d12 pipeline=luciora:vanilla terrain=ExternalRhiProvider L1 capabilities=0x41 lit=0x0 vfx=0x0 ui=0x0 hand=0x0 pipelines=118 registerNs=13509600 canvas=LDR passthrough rigidDeferred=0 rigidReplayed=0 veto=external terrain owner`
  - `sodium-vulkan`: `backend=vulkan pipeline=luciora:vanilla terrain=ExternalRhiProvider L1 capabilities=0x41 lit=0x0 vfx=0x0 ui=0x0 hand=0x0 pipelines=118 registerNs=13097000 canvas=LDR passthrough rigidDeferred=0 rigidReplayed=0 veto=external terrain owner`
- 复现命令：`python -B tools/rhi_audit.py --stage build/rhi/windows-x64-clangcl/Release/host/bin --name 205fa8e-fabric-dx-vk-2 --rounds 2 --modes vanilla-d3d12 vanilla-vulkan`。

## 后续观察：`extractNs` 尾部尖峰

`205fa8e-fabric-dx-vk-2` 纯原版 L3 飞行期间，`extractNs` 呈现明显的双峰长尾（两轮均值来自 `build/benchmarks/205fa8e-fabric-dx-vk-2/audit.json`）：

- D3D12：P50 `22.65 µs` · P95 `812.3 µs` · P99 `1,158.05 µs`
- Vulkan：P50 `23.0 µs` · P95 `833.8 µs` · P99 `1,178.35 µs`

对 `1-vanilla-vanilla-d3d12/flight.csv` 按相邻帧 `sections` 与 `builds` 是否变化拆分：即使 `sections` 未变且无新建（`n=32,327`），P95 仍达 `646.5 µs`；当 `sections` 变化（`n=2,668`），P50 已升至 `655.3 µs`、P95 `1,263.0 µs`、P99 `1,606.4 µs`。`GpuWorldScene.visibility()` 在失效重算路径中对全部可见区段执行 `IdentityHashMap.get(geometry)` 是明确热点。后续消除该查表的微优化独立于本验收快照，本文所有性能数据均对应优化前的 `205fa8e` 构建。
