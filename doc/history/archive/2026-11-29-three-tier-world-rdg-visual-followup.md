> - 适用: 回查三层世界渲染验收后的特殊实体夹具及后处理像素复查
> - 权威: 记录 2026-11-29 未提交工作树上的夹具调整和实测，不定义渲染契约
> - 锚点: `src/harness/java/dev/raynium/harness/validation/VisualValidation.java`, `tools/validation/vanilla-specials.json`, `native/shaders/post/effects.hlsl`

# 三层世界渲染视觉验收复查

2026-11-29 于 Windows、Minecraft 26.3、GeForce RTX 4080 上继续核对 S5。执行起点见[三层世界渲染与 Native 模块化实施记录](2026-11-29-three-tier-world-rdg-implementation.md)。以下结果来自两套独立原版 Vulkan 参考和 D3D12、Vulkan 正式载荷。模型与着色器实验的产物在本机 `build/`。

## 风灵待机夹具

26.3 的 `BreezeRenderer.extractRenderState` 从实体内部的 `AnimationState` 复制待机动画状态。原版风灵在客户端 tick 时设置起点。只固定 `entity.tickCount` 仍允许动画的起点随实体到达客户端的时序变化。特殊实体场景配置 `breezeIdleTicks`，在 `VisualValidation` 中按固定的 `animationMillis` 设定待机动画起点，取原版风灵待机动作的第 10 tick。

完整重跑 9 个特殊实体场景并增加一次独立原版参考。原版测试的 `rare-materials` 超阈值数从 281 降到 48。正式对照下 D3D12 从 322 降到 63，Vulkan 从 262 降到 26。检查矩形 `x=432..479, y=352..431` 内的风灵像素，新的 D3D12、Vulkan 与两次原版截图均未超阈值。9 个场景仍各有超阈值项。证据见 `build/validation/s3-fixed-breeze/`、`build/validation/s3-fixed-breeze-repeat/` 和 `build/s3-fixed-breeze-repeat.log`。

## 苦力怕后处理

正式 `post-creeper` 对照的 112 个超阈值像素分布在七个 4×4 马赛克块。隔离资源包分别输出色彩卷积纹理和马赛克取样值，两组输出的最大通道差均为 2。取样坐标相对整数边界的符号探针全图一致。量化会把亮度边界附近的小幅通道差放大到下一档。原版 GLSL 覆盖和禁止部分浮点收缩的 `precise` 覆盖各复现 112 个超阈值像素。整数取样在两后端之间的差分为零，与正式原版比较时有 133,986 个像素超阈值。证据见 `build/s3-creeper-diagnostic.log`、`build/s3-creeper-variant.log` 和 `build/validation/s3-creeper-diagnostic/`。

## GUI 复查

原版字体图集在字形首次使用时分配纹理坐标。单独重载资源包后，两次原版暂停菜单仍有 22 个像素超阈值。暂停菜单和标题全景增加 `guiGlyphs`，在采集前重置原版图集并按 Unicode 码点预烘焙本地化字形。暂停菜单使用驱动已有的 `clearNotifications` 固定画面的通知状态。

重跑完整的 10 个世界场景和 18 个交互场景。`pause-blur` 在 D3D12 和 Vulkan 上的最大通道误差分别为 1 和 0。`title-panorama` 两个后端都为 0。两次独立原版采样的这两个场景均逐像素一致。证据见 `build/validation/s3-fixed-gui/`、`build/s3-fixed-gui-repeat.log` 和 `build/s3-gui-reload.log`。

使用补采后的 11 组正式对照，共计每后端 86 场截图及 37 张导出图。D3D12 有 107 张达到门槛，Vulkan 有 109 张达到门槛。各组差分见 `build/s3-visual-summary-followup.log`。

## 世界边界对照

在船体水遮罩夹具中保留原边界相机，补采经典透明和把边界移出可见范围的对照。两张经典透明画面的 Raynium 对原版超阈值掩码逐像素重合，D3D12 为 87 个像素，Vulkan 为 921 个像素。OIT 下的 75 个 D3D12 超阈值像素和 2 个 Vulkan 超阈值像素也分别出现在对应的移出边界对照中。替换为原版世界边界 GLSL 后，OIT 的超阈值数仍为 75 和 2。结果把已观测差异的排查范围缩到背景世界。证据见 `build/s3-border-diagnostic.log` 和 `build/validation/s3-border-diagnostic/`。

当前状态仍是 S5 全量视觉门槛未达到。本文沿用正式对照统计，保留独立参考与诊断图像作为复查材料。
