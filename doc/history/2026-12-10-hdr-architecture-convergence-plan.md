# HDR 呈现底座与双层线性管线架构收敛计划

- 日期：2026-12-10
- 状态：经架构审查与细节对齐定稿，待实施
- 适用范围：上游 `RadRay` WSI 显示能力补强、`Luciora` C ABI 与呈现会话、双层 UI/世界合成图（RDG）、客户端 HDR 设置体系（Phase 1），以及 `luciora:urp` 世界线性化、第一人称手部收编与参数化 Display Mapper（Phase 2）

---

## 一、背景与当前工作区原型诊断

当前未提交工作树（ABI 43 草案）尝试通过“将 `MainTarget` 与 `PostChain` 篡改为扩展非线性 sRGB `RGBA16_FLOAT` + 末级 `OutputPass` 缩放编码”打通 HDR，但整体处于架构边界错位的过渡态，存在以下核心问题：

1. **实机双重 Gamma 发白缺陷**：`LevelWorldFeatureScopeMixin` 无条件向世界节点注入 `LC_WORLD_SRGB_OUTPUT`，触发 `UrpResolve` 执行 `linear_to_srgb`；但当前进入 `UrpSceneColor` 的地形、实体、天空贴图与雾色全部仍是原版 sRGB 编码值，导致实机世界被二次伽马提亮。
2. **混淆 Scene-Referred 与 Display-Referred，缺失峰值亮度滚降（Headroom）**：链路假设场景值高于 `1.0` 即可原样乘白点送显，既没有向 Native 传递显示器峰值亮度 `MaxLuminance`，也没有参数化色调映射滚降（Shoulder Roll-off）。后续一旦产生真实 `> 1.0` 高光，SDR 显示器会在 `1.0` 硬截断，低峰值 HDR 屏（如 400 nit 面板配高纸白）同样会硬削顶过曝。
3. **单画布格式伪装耦合重且无法独立控制 UI 亮度**：
   - 依赖 `MainTargetMixin`、`PostChainMixin`、`FrontendRenderPassMixin`、`ScreenshotMixin` 四个补丁向宿主隐瞒 `MainTarget` 的真实格式；
   - `compositionFormat` 绑死启动管线而非实际 HDR 激活态，导致 SDR 显示器跑 URP 白交双倍合成与模糊带宽，且把纯 SDR 遮罩链 `entity_outline` 的内部缓冲也误升为 `RGBA16_FLOAT`；
   - 世界与 UI 提前混入同一张画布，从根源上无法提供主流 3A 游戏必备的**场景纸白（Game Paper White）与界面亮度（UI Brightness）独立尼特控制**；
   - F2 截图被迫读回 8B/px `RGBA16_FLOAT`（4K 下单帧 66 MB）并在渲染主线程用 CPU 逐像素做半精度软解与 `[0, 1]` 硬截断，且破坏了 `TextureUtil.writeAsPNG` 与异构 `RenderTarget.copyColorFrom` 的原版格式契约。
4. **WSI 呈现层概念倒置与跨平台缺口**：
   - `OutputPass` 根据底层像素格式 `RGB10A2_UNORM` 反猜 HDR10 色彩空间（混淆了像素位宽布局与 `SwapChainFormat` EOTF 语义）；
   - `BT2020_G2084_10BIT` 路径未下发 `HdrMetadataDescriptor`（MaxCLL / Mastering Luminance）；
   - 跨显示器迁移若新旧显示器白点相同，未强制重验新输出对 `scRGB` 的色彩空间支持；`luciora:vanilla` 在 HDR 屏上也无谓开启 64bpp FP16 交换链；
   - 显示探测绑死在 Java SDL 属性上，导致 Linux X11（含 Gamescope）恒被判定无 HDR，Wayland 裸 `wl_surface` 亦存在 SDL 与 Vulkan WSI 争抢色彩管理扩展的风险；
   - 工作树残留了全仓无调用者的 `blitLinearColor` 与 `LC_SURFACE_STATE_LINEAR_SOURCE` 死接口。

---

## 二、已确认的核心架构决策

1. **分两阶段闭环实施（Phase 1 → Phase 2）**
   - **Phase 1（呈现与双层合成底座）**：基于干净基线重做当前工作区的 HDR 接入。完成上游 `RadRay` 跨平台显示探测与 HDR10 元数据、Native WSI 闭环、双层分离合成 RDG、四维 HDR 配置与实时无模糊设置子界面；此阶段世界内部仍走原版着色（消除双重 Gamma），确保 SDR/HDR 下画面基准完全正确。
   - **Phase 2（世界线性化 + 参数化 Display Mapper）**：在稳固的双层底座上，将 `luciora:urp` 漫反射贴图切入硬件 `_SRGB` 采样视图、CPU 环境色转入线性空间、收编第一人称手部（`renderItemInHand`），并在 `UrpResolve` 落地统一消费 `(PaperWhiteNits, PeakNits)` 的参数化 Display Mapper。

2. **双层分离合成（Dual-Layer Bypass，`MainTarget` 永驻 `RGBA8_UNORM`）**
   - 彻底废除 `MainTargetMixin`、`PostChainMixin`、`FrontendRenderPassMixin`、`ScreenshotMixin` 及 `ImmediatePipeline` 的 `floatingComposition` 特判；`MainTarget`、`PostChain`、`TracyFrameCapture` 保持 100% 原版 `RGBA8_UNORM`。
   - **常规游玩帧**：`UrpResolve` 同时向持久 `MainTarget (RGBA8_UNORM)` 写入 SDR 映射世界，并在 RDG 内保留瞬态线性 `HdrWorldColor (RGBA16_FLOAT)`；世界后的 UI / HUD 绘制在正常更新 `MainTarget`（保证持久 SDR 镜像完整）的同时，由 Native RDG 分流至瞬态 `UiLayer (RGBA8_UNORM)`（含对暗角 `VIGNETTE` 逐通道衰减与反色准星 `CROSSHAIR` 的原生适配）；最终在 `OutputPass` 内按独立的 `PaperWhiteNits` 与 `UiNits` 线性合成输出至交换链。
   - **全屏后处理帧优雅降级**：当打开暂停/背包菜单触发背景模糊（`blur` `PostChain`）或开启旁观生物滤镜（`creeper` / `spider` / `invert`）重写 `MainTarget` 时，该帧自动回退为以 `UiNits` 呈现 `MainTarget`，既省去双倍模糊开销，又避免菜单文字背后出现刺眼高光。
   - **零特判截图**：因 F2 截图在下一帧开头的 `pollEvents()` 中直接读取上一帧留下的 `MainTarget`，而持久 `MainTarget` 始终持有完整的 `SDR 世界 + UI` 画面，F2 截图、全景图、存档缩略图与 `TracyFrameCapture` 全部原生 4B/px 直读生效。

3. **协同演进上游 `RadRay` 收口显示探测与元数据**
   - 在 `RadRay` `SurfacePresenter` 统一跨平台 `DisplayDescriptor`（`HdrSupported`、`SdrWhiteLevelNits`、`MaxLuminance`、`MinLuminance`、色域原色），并在 HDR10 模式下自动装配下发 `HdrMetadataDescriptor`。
   - Java 侧不再计算 `hdr_white_scale`，只负责转发 SDL 窗口/显示器变更事件与用户的尼特配置。

4. **管线隔离与主流 3A 四维 HDR 配置体系**
   - **`luciora:vanilla` 严格保持 `BT709_G22_8BIT` 8-bit SDR 交换链**，零额外 RDG Pass、零额外带宽；仅 `luciora:urp` 在 HDR 条件满足时启用 HDR 交换链与双层合成。
   - 提供四项核心实时配置（全部免重启即时生效），收纳进视频设置下的独立二级页面 **「HDR 设置...」（`HdrSettingsScreen`）**：
     1. **HDR 模式（`hdrMode`）**：`auto`（默认，跟随系统，优先 `scRGB` 次选 `HDR10`）| `off` | `scrgb` | `hdr10`；
     2. **峰值亮度（`hdrPeakNits`）**：`auto`（默认读取显示器 `MaxLuminance`，缺失时保底 `1000` nits）或手动 `400 ~ 4000` nits；
     3. **场景纸白（`hdrPaperWhiteNits`）**：`auto`（默认读取系统 SDR 白点，缺失时保底 `203` nits）或手动 `80 ~ 500` nits；
     4. **界面亮度（`hdrUiNits`）**：`auto`（默认跟随有效场景纸白并限制在舒适上限 `203` nits）或手动 `80 ~ 400` nits。
   - 打开 `HdrSettingsScreen` 时（`level != null`），抑制菜单背景模糊与全屏暗色平铺底图，保持实时无模糊 HDR 世界背景，拖动滑块可即时观察场景高光滚降与 HUD 亮度的独立变化。

---

## 三、Phase 1 详细设计：WSI 协同、双层合成与配置体系

### 1. 上游 `RadRay` 补强（`F:\cpp\RadRay`）

1. **完善跨平台 `SurfacePresenter::GetDisplayDesc()`**：
   - **Windows**：复用现有 `IDXGIOutput6::GetDesc1` + `DISPLAYCONFIG_SDR_WHITE_LEVEL` 实现；补充对无效峰值亮度（如桌面未报告或 `MaxLuminance <= SdrWhiteLevelNits`）的清洗规则，确保色域原色与亮度字段可直接用于构造合法的 `HdrMetadataDescriptor`。
   - **Linux（Vulkan WSI + Wayland / X11）**：
     - 结合当前 `VkSurfaceKHR` 枚举的 `VkSurfaceFormatKHR` 判定底层驱动与合成器是否实际暴露 `VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT` 或 `VK_COLOR_SPACE_HDR10_ST2084_EXT`（解决 X11 / Gamescope 下 SDL 属性恒为 `false` 的误判）；
     - 避免在已交由 Vulkan WSI 管理的 `wl_surface` 上重复创建冲突的 Wayland 色彩管理对象；允许宿主将窗口系统已获知的白点/Headroom 提示作为补充输入，但以 WSI 实际可创建的交换链色彩空间为最终准入依据。
2. **跨显示器迁移重校验（`RevalidateSurface`）**：
   - 在 `SurfaceFrameRequest`（或 `ForceRecreate` 轻量分支）中确保：当窗口收到显示器迁移/系统 HDR 切换通知时，即便请求的 `Width`、`Height` 与 `SwapChainFormat` 与上一帧相同，`SurfacePresenter::ConfigureChain` 也会在新输出上重新验证色彩空间支持性（如新显示器不支持 `BT709_G10_16BIT` 则返回 `Unsupported` 触发降级至 `BT2020_G2084_10BIT` 或 `BT709_G22_8BIT`）。
3. **色彩库补充奇对称扩展曲线（`shaderlib/core/color.hlsli`）**：
   - 保留标准 `[0, 1]` 的 `linear_to_srgb` / `srgb_to_linear` 供严格 UNORM 路径使用；新增奇对称扩展函数 `extended_linear_to_srgb` / `extended_srgb_to_linear`（对负值采用 `copysign` 对称映射，杜绝负值落入 `12.92 * c` 线性段放大 12.92 倍），供广色域测试与计算复用。

### 2. C ABI 与 Native 会话层（`bridge.h` / `Renderer`）

1. **清理工作树临时字段，建立正交的呈现配置与状态查询 ABI**：
   - 移除工作树草案中的 `LC_WORLD_SRGB_OUTPUT`、`LC_SURFACE_STATE_LINEAR_SOURCE` 及 `lc_surface_state::hdr_white_scale`。
   - `lc_surface_state_flags` 仅保留事件性的 `LC_SURFACE_STATE_DISPLAY_CHANGED`。
   - 新增呈现策略设置与实时显示状态查询（走现有前端线程校验，热更新零屏障或随帧原子发布）：
     - `lc_hdr_mode`：`LC_HDR_MODE_OFF = 0`、`LC_HDR_MODE_AUTO = 1`、`LC_HDR_MODE_SCRGB = 2`、`LC_HDR_MODE_HDR10 = 3`；
     - `lc_hdr_config`：`hdr_mode`、`peak_nits`（`0` 表示自动）、`paper_white_nits`（`0` 表示自动）、`ui_nits`（`0` 表示自动）；
     - `lc_display_status`：当前实际激活的输出模式（`SDR / SCRGB / HDR10`）、当前显示器是否支持 HDR、系统报告的 `sdr_white_nits` 与 `peak_nits`、以及当前生效的 `effective_paper_white_nits` / `effective_peak_nits` / `effective_ui_nits`。
2. **交换链格式决策与 HDR10 元数据闭环（`Renderer::SubmitFrame`）**：
   - 仅当 **当前活跃世界管线声明支持 HDR（`luciora:urp`）且 `hdr_mode != LC_HDR_MODE_OFF`** 时，才尝试请求 HDR 交换链；`luciora:vanilla` 恒使用 `SwapChainFormat::BT709_G22_8BIT`。
   - 格式回退链：
     - `AUTO` / `SCRGB`：`BT709_G10_16BIT` → `BT2020_G2084_10BIT` → `BT709_G22_8BIT`（`SCRGB` 若首选不可用同样安全回退并记录日志，不使帧循环崩溃）；
     - `HDR10`：`BT2020_G2084_10BIT` → `BT709_G10_16BIT` → `BT709_G22_8BIT`；
     - 显示器或系统 HDR 状态变更时，缓存 DisplayDescriptor 并重置首选格式探测。
   - 当请求格式为 `BT2020_G2084_10BIT` 时，根据 `DisplayDescriptor` 原色与生效的 `effective_peak_nits` / `effective_paper_white_nits` 填充 `SurfaceFrameRequest::HdrMetadata`（含 `MaxMasteringLuminance`、`MaxContentLightLevel = effective_peak_nits`、`MaxFrameAverageLightLevel = effective_paper_white_nits`）。
   - 保证 `WaitPacing` 与 `SubmitFrame` 使用一致的当前生效 `SwapChainFormat`。

### 3. 双层分离合成 RDG 数据流（`UrpRenderer` / `FrameTapePlan` / `OutputPass`）

```mermaid
flowchart LR
  subgraph World["ExecuteWorld (luciora:urp)"]
    SC["UrpSceneColor<br/>(RGBA16F)"] --> RES["UrpResolve"]
    RES -->|"SDR 映射 [0,1]"| MT["MainTarget (RGBA8_UNORM)<br/>持久 SDR 镜像"]
    RES -->|"HDR 线性 [0, Headroom]"| HW["HdrWorldColor (RGBA16F)<br/>RDG 瞬态纹理"]
  end

  subgraph PostWorld["世界后至上屏前的 CommandTape 命令"]
    MT -->|"原样执行全部 UI/轮廓/手部"| MT2["MainTarget 完整 SDR 帧<br/>供 F2 截图 / Tracy / Mod 直读"]
    HW -->|"VIGNETTE (Zero, 1-SrcColor)"| HW2["衰减后 HdrWorldColor"]
    UI["常规 UI / 轮廓 / 准星"] -->|"预乘 RGBA 累积"| UL["UiLayer (RGBA8_UNORM)<br/>RDG 瞬态纹理"]
  end

  subgraph Present["BlitToSurface (OutputPass)"]
    HW2 -->|"× PaperWhiteScale × (1 - UiAlpha)"| OUT["OutputPass<br/>显式消费 SwapChainFormat"]
    UL -->|"× UiWhiteScale"| OUT
    MT2 -.->|"若触发 blur/滤镜全屏重写<br/>自动回退单层呈现"| OUT
    OUT --> BB["SwapChain BackBuffer<br/>SDR / scRGB / HDR10 PQ"]
  end
```

1. **`UrpRenderer` 双出口职责**：
   - 当本帧处于 HDR 双层激活态时，`UrpResolve` 将 `UrpSceneColor` 同时结算至持久 `MainTarget (RGBA8_UNORM)` 与瞬态 `HdrWorldColor (RGBA16_FLOAT)`（Phase 1 下 `HdrWorldColor = srgb_to_linear(UrpSceneColor)`，Phase 2 下由 Display Mapper 一次性产出两份目标）。
   - 当显示器处于 SDR 模式时，不分配 `HdrWorldColor` 与 `UiLayer`（保持严格的 0 额外瞬态纹理开销）。
2. **`FrameTapePlan` 叠加层追踪与优雅降级规则**：
   - `ExecuteWorld` 产出 `(MainTarget, HdrWorldColor)` 后，在 `FrameTapePlan` 上针对该 `MainTarget` 开启一个叠加会话，惰性创建瞬态 `UiLayer (RGBA8_UNORM)`（清零为 `(0, 0, 0, 0)`）：
   - 对后续写入同一 `MainTarget` 的 `RasterPassPlan`：
     - **先行检查是否发生全屏后处理重写**：若某个外部 Pass 将 `MainTarget` 作为输入纹理采样（如 `PostChain("blur")`、`creeper`、`spider`、`invert`）并将结果覆写回 `MainTarget`，或者对 `MainTarget` 执行了全屏 `ClearColor` / `Copy` / `Upload`，则立即终止该叠加会话并标记 `FallbackToSdr = true`。此后直到 `BlitToSurface` 均只执行原版 `MainTarget` 路径，`OutputPass` 以 `UiWhiteScale` 呈现 `MainTarget`。
     - **常规 UI / HUD / 3D HUD / 轮廓叠加**：`MainTarget` 照常执行原 Pass（维持完整 SDR 镜像，且零格式改动）；同时向双层通道同步录制：
       - **逐通道背景衰减绘制**（如 `VIGNETTE`，混合因子为 `Zero, OneMinusSrcColor`）：直接作用在 `HdrWorldColor` 与 `UiLayer` 上（因线性辐射度乘 $(1 - \mathbf{v})$ 与白点缩放严格可交换，无需额外通道即可 100% 保留世界边界红色警告暗角与高光比例）；
       - **背景反色绘制**（如 `CROSSHAIR`，混合因子含 `OneMinusDstColor`）：在 `UiLayer` 上采样已就绪的 `MainTarget` SDR 亮度生成清晰反色准星并写入 `A = coverage`，避免高光下产生负亮度；
       - **标准覆盖与加法绘制**（不透明 UI、`TRANSLUCENT`、`TRANSLUCENT_PREMULTIPLIED_ALPHA`、`ENTITY_OUTLINE_BLIT`、`ADDITIVE`）：直接画入 `UiLayer (RGBA8_UNORM)`。其中对原版仅写 RGB（`WriteMask = 7`、`AlphaBlend = Zero, One`）的 `ENTITY_OUTLINE_BLIT`，在 `UiLayer` 派生状态上补齐 `WriteMask = RGBA` 与 `AlphaBlend = One, OneMinusSrcAlpha`，确保发光轮廓正确写入遮罩覆盖度。
3. **`OutputPass` 合成与精确编码契约（`output_pass.cpp` / `ui/output.hlsl`）**：
   - `OutputPassResources::AddPass` 直接接收 `SwapChainFormat` 与 `HdrPresentationParams { PaperWhiteScale, UiWhiteScale }`，彻底删除按 `target.Format == RGB10A2_UNORM` 猜色彩空间的逻辑。
   - 统一预乘与加法 UI 解码合成公式（同时精确覆盖半透明覆盖与 `A = 0` 纯加法发光）：
     - $\text{norm} = \max\bigl(A_{\text{ui}}, \max(R_{\text{ui}}, G_{\text{ui}}, B_{\text{ui}})\bigr)$
     - $\mathbf{L}_{\text{ui}} = (\text{norm} > 10^{-4} \ ? \ \operatorname{srgb\_to\_linear}(\mathbf{RGB}_{\text{ui}} / \text{norm}) \cdot \text{norm} : \mathbf{0}) \cdot S_{\text{ui}}$
     - $\mathbf{L}_{\text{scRGB}} = \mathbf{L}_{\text{world}} \cdot S_{\text{paper}} \cdot (1 - A_{\text{ui}}) + \mathbf{L}_{\text{ui}}$
   - 末尾编码：
     - `BT709_G22_8BIT`：直接输出 `MainTarget`（原版零改动路径）；
     - `BT709_G10_16BIT`（scRGB）：输出 `float4(L_scRGB, 1.0)`；
     - `BT2020_G2084_10BIT`（HDR10）：经 Rec.709 → Rec.2020 矩阵变换并钳制非负值后，按 `80.0 / 10000.0` 归一化执行 ST.2084 PQ OETF，叠加 10-bit 抗色带三角噪声抖动。
   - **修复自定义 `luciora:output` 着色器包缩放回归**：当挂载了自定义 `luciora:output` 且需要后置显示编码时，若 `custom.OutputSizes == true`，中间纹理尺寸取 `target.Width × target.Height`，保留自定义包的缩放算子语义。

### 4. 客户端配置与「HDR 设置...」子界面（Java 侧）

1. **`LucioraConfig` 与 JVM 属性覆盖**：
   - `<gameDir>/config/luciora.json` 新增四个可选字段（缺省平滑补齐，保持前向兼容）：
     - `"hdrMode"`: `"auto"` | `"off"` | `"scrgb"` | `"hdr10"`（默认 `"auto"`，属性 `-Dluciora.presentation.hdrMode`）
     - `"hdrPeakNits"`: `"auto"` 或整数 `400..4000`（默认 `"auto"`，属性 `-Dluciora.presentation.hdrPeakNits`）
     - `"hdrPaperWhiteNits"`: `"auto"` 或整数 `80..500`（默认 `"auto"`，属性 `-Dluciora.presentation.hdrPaperWhiteNits`）
     - `"hdrUiNits"`: `"auto"` 或整数 `80..400`（默认 `"auto"`，属性 `-Dluciora.presentation.hdrUiNits`）
   - `LucioraWindowSurface` 从 `public` 收回包级私有 `final class`，删除无调用的 `blitLinearColor`。
   - `WindowMixin` 在监听到 `SDL_EVENT_WINDOW_HDR_STATE_CHANGED`、`SDL_EVENT_WINDOW_DISPLAY_CHANGED` 或全屏/显示器模式切换时，标记表面 `DISPLAY_CHANGED` 触发 Native 重新采样 `DisplayDescriptor`。
2. **`HdrSettingsScreen`（`dev.luciora.client.gui` 或现有客户端 UI 包，严守单向依赖）**：
   - 在 `VideoSettingsMixin` 中新增入口按钮 **「HDR 设置...」**（当激活管线为 `luciora:vanilla` 时按钮附带提示“切换至 URP 渲染管线后生效”或只读展示硬件检测信息）。
   - 页面顶部状态栏实时轮询 `lc_display_status` 展示当前状态（例如：`当前输出：scRGB · 系统白点 203 nits · 面板峰值 1000 nits`；若系统未开 HDR 则提示 `系统 HDR 未开启（当前输出：SDR）`）。
   - 四个控件（滑块在最左端槽位提供 `自动 (当前值)` 档位，向右拖动进入步进数值档位）：
     - `HDR 模式`（循环按钮：`自动` / `关闭` / `scRGB (FP16)` / `HDR10 (PQ)`）
     - `峰值亮度`（滑块：`自动` + `400 ~ 4000 cd/m²`，步长 `50`）
     - `场景纸白`（滑块：`自动` + `80 ~ 500 cd/m²`，步长 `10`）
     - `界面亮度`（滑块：`自动` + `80 ~ 400 cd/m²`，步长 `10`）
   - **实时无模糊世界预览**：当 `minecraft.level != null` 时，`HdrSettingsScreen` 覆写 `extractBlurredBackground` 为空操作并仅保留页眉/页脚轻量底栏，不触发 `blur` `PostChain`，使画面保持在双层 HDR 合成路径，玩家拖动滑块时可实时观察背后的世界高光与当前设置面板文字亮度的变化。

---

## 四、Phase 2 详细设计：世界线性化、手部收编与参数化 Display Mapper

在 Phase 1 验收通过后推进，彻底打通 URP 内部真正的线性 HDR 场景颜色：

1. **硬件 `_SRGB` 双视图贴图采样与线性环境输入**：
   - 依托 RadRay 已支持的视图格式重解释能力（D3D12 `TYPELESS` / Vulkan `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`），在 `luciora:urp` 世界 Pass 中对漫反射颜色贴图（主地形图集、实体贴图、粒子图集、天空盒贴图）自动解析 `RGBA8_UNORM_SRGB` `TextureView`，在硬件双线性/各向异性滤波前完成 0 ALU 精确线性化（消除树叶镂空黑边与 Mip 色偏）；
   - 数据型贴图（遮罩、深度、后续法线/高光伴随图）维持 `_UNORM` 线性读取；Lightmap 输出与采样建立明确的线性光照契约；
   - CPU 侧写入 `PerView` 的 `clear_color`、`fog_color`、`sky_color`、`cloud_color` 与生物群系/顶点染色在进入 URP 着色计算时统一处于线性空间。
2. **第一人称手部与近景屏幕特效收编（`ViewModel` 域）**：
   - 拦截 `GameRenderer.render3dHud` 中的第一人称手持物品/手臂（`renderItemInHand`）及第一人称火焰等近景元素，将其并入 `UrpSceneColor` 线性 HDR 世界域（在 `UrpResolve` 之前绘制），与世界共享线性光照、自发光高光与色调映射，消除手部原版塑料感与曝光脱节。
3. **参数化 Display Mapper（统一 SDR 与 HDR 色调映射）**：
   - 在 `UrpResolve` 着色器中实装保色相参数化色调映射算子，输入场景线性颜色 $\mathbf{C}_{\text{scene}} \in [0, +\infty)^3$ 与目标动态范围上限 $H = \max(1.0, \text{EffectivePeakNits} / \text{EffectivePaperWhiteNits})$：
     - **中暗部锚定**：$[0, 1)$ 主体区间保持与纸白 `1.0` 连续对齐，确保常规非发光方块亮度稳定；
     - **高光平滑滚降（Shoulder Roll-off）**：将 $[1, +\infty)$ 渐近压缩至 $[1, H]$，同步处理高光去饱和（防止单通道提前撞顶偏色）；
     - **SDR / HDR 数学统一**：当显示器为 SDR（$H = 1.0$）或导出给持久 `MainTarget (RGBA8_UNORM)` 时，同一套算子代入 $H = 1.0$ 并叠加精确 sRGB OETF 与抗色带抖动；当输出给 `HdrWorldColor (RGBA16_FLOAT)` 时，代入实际显示器 $H > 1.0$ 直出线性 Rec.709 值，从根源上保证 400 nit 屏、1000 nit 屏与 SDR 截图观感一致、绝不硬削顶。
4. **外来自定义 GLSL 绘制与内置后处理边界加固**：
   - 对 `luciora:urp` 世界节点内的 `CUSTOM` / 翻译后 GLSL 覆盖绘制，按显示编码输入自动桥接线性化后再混入 `UrpSceneColor`；
   - 在 `native/shaders/post/effects.hlsl` 中将 `INVERT` 约束在合理区间，确保任何边界条件下不产生异常负辐射度。

---

## 五、当前未提交工作区文件处置对照

实施 Phase 1 时，以当前未提交改动为对照按以下清单清理与改造（保留无关的有效修改 `native/src/scene/terrain_residency.cpp`）：

- **直接删除（废弃的格式伪装补丁）**：
  - `src/client/java/dev/luciora/client/mixin/backend/MainTargetMixin.java`
  - `src/client/java/dev/luciora/client/mixin/backend/FrontendRenderPassMixin.java`
  - `src/client/java/dev/luciora/client/mixin/backend/ScreenshotMixin.java`
- **还原为基线状态（撤除格式篡改与过早的 `SRGB_OUTPUT`）**：
  - `src/client/java/dev/luciora/client/mixin/backend/PostChainMixin.java`
  - `src/client/resources/luciora.client.mixins.json`
  - `src/client/java/dev/luciora/client/mixin/world/LevelWorldFeatureScopeMixin.java`
  - `src/client/java/dev/luciora/client/pipeline/WorldFrameGraph.java`
  - `native/src/shader/immediate_pipeline.cpp`（移除 `floatingComposition`，按需改为双层 `UiLayer` 轮廓遮罩覆盖态辅助）
- **按新架构重写**：
  - 上游 `RadRay`：`surface_presenter.h/.cpp`、`swap_chain_vulkan.cpp`、`shaderlib/core/color.hlsli`（完成后更新 `native/radray.lock.json`）
  - C ABI 与桥接：`bridge.h`、`bridge.cpp`、`NativeManifest.java`、`NativeBindings.java`、`NativeRenderer.java`、`tools/native.py`
  - Native 呈现与双层 RDG：`renderer.h/.cpp`、`batch_envelope.cpp`、`modular_frame_pipeline.cpp`、`command_tape.h/.cpp`、`urp_renderer.h/.cpp`、`output_pass.h/.cpp`、`native/shaders/urp/scene_color.hlsl`、`native/shaders/ui/output.hlsl`
  - Java 表面、配置与设置 UI：`SdlNativeSurface.java`、`LucioraWindowSurface.java`、`LucioraGpuDevice.java`、`LucioraConfig.java`、`VideoSettingsMixin.java`、新增 `HdrSettingsScreen.java` 及 `en_us.json` / `zh_cn.json` 本地化词条
  - 测试与文档：`native/tests/test_output_pass.cpp`、`NativeWindowSurfaceTest.java`、`NativeWorldPipelineTest.java`、`LucioraConfigTest.java`、`README.md`

---

## 六、分步实施顺序与验收门禁

### Phase 1 实施序列

1. **Step 1.1 — 上游 `RadRay` 显示探测、重校验与奇对称色彩函数**
   - 完成 `SurfacePresenter::GetDisplayDesc()` 跨平台补强、显示器迁移色彩空间重校验及 `core/color.hlsli` 扩展函数；通过 `RadRay` 自有单测并更新 `native/radray.lock.json`。
2. **Step 1.2 — 清理单画布补丁，落地新 C ABI 与 Native 交换链策略**
   - 删除 3 个新增 Mixin 并还原 `PostChainMixin` 等格式篡改；落地 `lc_hdr_config` / `lc_display_status` ABI，`Renderer::SubmitFrame` 完成管线感知的格式回退链、`HdrMetadata` 注入与 `WaitPacing` 格式对齐。
3. **Step 1.3 — 落地双层分离合成 RDG 与 `OutputPass` 精确编码**
   - 实现 `UrpResolve` 双出口、`FrameTapePlan` 的 `UiLayer` 分流（含 `VIGNETTE`、`CROSSHAIR`、`ENTITY_OUTLINE_BLIT` 及全屏 `PostChain` 自动回退）与 `OutputPass` 独立 `(PaperWhiteScale, UiWhiteScale)` 合成，修复自定义 `luciora:output` 包缩放尺寸。
4. **Step 1.4 — 落地 `LucioraConfig` 四维配置与 `HdrSettingsScreen` 实时预览**
   - 完成 `luciora.json` 读写校验、系统属性覆盖、视频设置入口与无模糊实时预览二级界面。

### Phase 1 验收门禁

- **静态检查与构建**：`.clang-format`、`.clang-tidy`、Checkstyle、`checkPlatformHeaders`、`verifyShaderPack` 与 Debug/Release 构建全部零告警通过。
- **Native CTest & GPU 读回单测**：
  - 验证 `OutputPass` 在 `SDR`、`scRGB`、`HDR10 PQ` 三种显式 `SwapChainFormat` 下的像素编码精度，以及 `PaperWhiteScale != UiWhiteScale` 时世界像素与半透明/纯加法 UI 像素的独立尼特合成结果；
  - 验证自定义 `luciora:output` 着色器包在 `OutputSizes` 缩放与 HDR 同时开启时的输出分辨率与像素正确性；
  - 验证暗角 `VIGNETTE`（含红边警告非对称通道）、反色准星 `CROSSHAIR`、发光轮廓与全屏 `PostChain` 回退路径的 GPU 读回结果。
- **双后端集成与表面故障注入测试**：`vulkanSurfaceTestDebug/Release` 与 `nativeTestDebug/Release`（D3D12 + Vulkan，开启 RHI Validation 零报错）全绿；覆盖 `auto / off / scrgb / hdr10` 动态热切换与跨显示器迁移模拟。
- **视觉回归门禁**：`tools/validate_visual.py --enforce-gate` 下 `luciora:vanilla` 与原版参考逐像素一致；`luciora:urp` 消除双重 Gamma，F2 截图与 `TracyFrameCapture` 在 4B/px `RGBA8_UNORM` 下无截断、无花屏。

### Phase 2 实施序列与验收门禁

1. **Step 2.1 — `_SRGB` 漫反射视图绑定与 `PerView` 环境色线性化**
2. **Step 2.2 — 第一人称手部（`render3dHud`）收编入 `UrpSceneColor`**
3. **Step 2.3 — `UrpResolve` 参数化 Display Mapper（`Headroom` 滚降 + SDR/HDR 双出口）与 GLSL 覆盖桥接**
4. **Phase 2 验收门禁**：
   - GPU 单测验证场景亮度 `[0, 50.0]` 在 `Headroom = 1.0`（SDR）、`Headroom = 2.0`（400 nit 屏）与 `Headroom = 5.0`（1000 nit 屏）下均单调平滑收敛至 `[0, Headroom]` 且不越界、不偏色；
   - 实机 D3D12 与 Vulkan 验证日出/岩浆/发光方块高光、树叶镂空边缘（无 `_UNORM` 暗边）、第一人称手持光源曝光一致性及 `HdrSettingsScreen` 四项滑块实时响应；
   - 使用原地同一存档固定天气昼夜跑图 benchmark，确认 `luciora:vanilla` 零性能退化，记录 `luciora:urp` 在 SDR 与 HDR 模式下的真实帧耗时与显存增量。
