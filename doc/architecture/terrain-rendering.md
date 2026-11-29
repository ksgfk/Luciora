> - 适用: 修改三层地形采集、native 光栅、上传纹理及其生命周期
> - 权威: 本文记录地形采集、绘制与上传协议；设备与交换链见 native-runtime，通用加载见 interop
> - 锚点: `native/src/session/renderer.cpp`, `native/src/scene/terrain_residency.cpp`, `native/src/scene/terrain_draw.cpp`, `native/src/scene/terrain_feature.cpp`, `native/src/scene/mesh_pass.cpp`, `native/shaders/terrain.hlsl`, `src/client/java/dev/raynium/client/terrain/*.java`, `native/include/raynium/bridge.h`

# 区块地形渲染

原版渲染图决定区块地形的附件、阶段和绘制顺序。Raynium 保留 SOLID、CUTOUT、TRANSLUCENT 的区块几何，复用同一套模型、排序和重载输入。

## 采集与采用

`SectionCompilerMixin` 在 MC `MeshData` 释放前构造 `MeshPayload`，在工作线程计算 AABB，并将顶点写入 `DirectUploadPool` 提供的原生字节序 `DirectByteBuffer`（4 KiB–8 MiB 无锁 2 的幂次桶，上限 64 MiB）。SOLID 按精确轴向平面与双三角形叉积分为六个轴向组和 general 组。CUTOUT 与 TRANSLUCENT 直接块拷贝并保留原始 quad 顺序，维持同一网格内等深度镂空面的覆盖顺序和透明索引的原始顶点地址。
`SectionPayload` 保存同一编译结果中实际生成的各层 `MeshPayload`。顶点在编译返回时采集。待 MC 采用编译结果后，绘制使用各层顶点与索引的就绪掩码。
`RenderSectionIndicesMixin` 将透明 uint16/uint32 索引直接归一为 uint32 并写入 `DirectUploadPool` 提供的 `DirectByteBuffer`，在对应原版上传回调确认采用后发布快照，同时把受影响的 `SectionPayload` 登记到脏索引队列。
透明索引校验使用固定 `vertexCount`，上传后释放并归还顶点缓冲不影响后续排序更新。

`SectionUploadMixin` 在 dispatcher 构造时用 `NoopTerrainStagingBuffer` 替代原版 98 MiB 暂存缓冲。顶点缓冲排出时，`UberBufferDrainMixin` 先释放本轮待替换条目的旧分配，再按暂存表迭代顺序为已采用的条目分配地址、保存 MC 起始顶点并执行原版回调。`TerrainVertexAddresses` 在 CPU 使用 MC 的 TLSF 分配器，沿用各顶点缓冲的堆大小和对齐，每次排出至多回收一个空堆。暂存句柄只记录大小，顶点数据由驻留路径上传。暂存表达到 4096 项后，若连续 120 次排空各至多处理 256 项，会在清理条目后收缩两张哈希表。
`LevelTerrainHookMixin` 在 `LevelRenderer.prepareChunkRenders` 与 `prepareChunkRendersIndirect` 入口返回持有 `LevelRenderer` 和变换的占位 `ChunkSectionsToRender`，跳过原版二次加锁遍历和绘制列表构造。`ChunkSectionsViewOwnerMixin` 首次采集地形时为当前批次准备视图，随后各阶段复用它。外部 `FramePass` 在主场景前提交时，地形仍进入消费它的批次。
`CompiledSectionMeshMixin` 维护层就绪位掩码，`RenderSectionStateMixin` 在 `setSectionMesh` 与 `reset` 时将 `SectionPayload` 与就绪位掩码直接缓存到 `RenderSection` 并将变更区块加入并发脏队列；`LevelTerrainHookMixin`（`clearVisibleSections`）与 `SectionOcclusionGraphMixin`（`addSectionsInFrustum`）推进 `VISIBLE_LIST_VERSION`。

`TerrainCapture` 复用扁平数组并跨连续活跃帧保留热快照；`LevelRenderer` 实例、地形 epoch 和可见列表版本匹配时，采集器按世代和槽号定位变更区块。区块替换和透明索引更新按槽号世代戳去重，每次最多就地处理 `max(256, 可见槽数 / 4)` 个通知。可见区块在空与非空之间切换、脏项超限或快照失效时，在 dispatcher 锁内采集区块状态、原点和上传起点，解锁后筛选上传候选。每个视图独立采样当前时间与淡入时长。时间推进和设置变化均可复用快照。投影包含受伤、摇晃与反胃变换。普通透明保持原版反向 section 顺序；其他层按原版可见遍历顺序送入，由 Native 按页分桶组织。一帧内没有捕获时，下一次 `beginFrame` 释放热快照引用。失效或停用也会清理快照。关闭的 section 进入当前世界的延迟回收队列。退出世界、地形代际失效或停用后端时更换快照、驻留状态和空闲上传池。按旧代际编译的载荷及迟到的归还不会进入新代际的队列或空闲池。

区块首次上传时间与视图时钟相对于 `TerrainCapture` 初始化时的 `Util.getMillis()` 编码。相对毫秒下限取零后加一，原版上传时间为零时保留零哨兵。相对时间达到 `0xffff_fffe` 毫秒时，视图时钟返回零，所有区块全可见。顶点着色器按无符号毫秒差计算进度，起点晚于当前时刻时进度为零，零起点或零时长表示全可见。距离相机 16 方块内免淡入，16 至 32 方块间按距离过渡。

同批的每个视图独占一份 `NativeFrameBuffer`。Java `TerrainResidency` 在 MC 主线程通过空闲栈为暂存/驻留的每个 `MeshPayload` 分配 32 位稠密槽位号 `slotId`（`1..maxSlot`，`0` 保留为空），提交淘汰时回收，未提交的分配在下次准备前自动回滚，epoch 切换时重置。受控地形视图使用原子引用计数固定池化顶点和索引，复用各自的原生段，直至 worker 消费完整个批次。公共 `meshDirect`、`indexDirect` 入口复制外部段，公共 `addView` 批次在入队时复制视图负载。可见项通过复用的 `int[]` 批量写入。每个暂存或驻留的 `SectionPayload` 从独立空闲栈取得一个从 0 起编号的 `instanceSlot`。同一区块的所有材质层共享该实例槽，可见顺序改变或沿用旧区块几何时仍用原槽。实例表逻辑容量由本 epoch 分配过的最大实例槽号加一决定。

## 驻留与顶点释放

`TerrainCapture` 在全量采集可见区块时记下尚未驻留或透明索引已变更的条目。`TerrainResidency` 首次准备同一驻留 epoch 的快照时只检查这些上传候选；epoch 不匹配或再次准备同一快照时重新扫描。当单视图热快照可复用、无遗留超预算候选、无待移除项且上帧已提交时，`TerrainResidency` 仅排空脏透明索引队列，并设置 `RN_FRAME_REUSE_VISIBLE | RN_FRAME_REUSE_INSTANCES`，提交零个实例更新。
Java `TerrainResidency` 保留 3 MiB 软预算，按整个 section 的三层及初始透明索引原子采用。
超预算时仅对候选集合现算平方距离并优先近处，同坐标新版本未采用时回退到旧驻留 section 的完整层集合；首个超大 section 可独自推进。
已驻留透明排序索引更新优先，可突破软预算；只更新索引，不重新上传顶点。
当前可见或回退 section 保持活跃，Native 算出的零面组掩码不触发 Java 回收；待移除列表使用 $O(1)$ swap-pop 清理。

每个视图在录制期创建驻留变更记录，后续同批视图可以沿用槽号。未入队关闭时按逆序恢复驻留项、索引与空闲槽。提交回调请求释放已上传的顶点和索引。对外读取使用独立游标的只读视图，原生帧包持有固定长度的只读段。收到释放请求且最后一次借用结束后，顶点布局数组可以回收。顶点数继续用于校验后续透明索引。底层 direct buffer 仅在同一代际内回池。完整扫描按每个 section 最多三条可见记录、一条实例更新分别预留空间。
尚未选入上传的顶点继续保留。FAILED 不承诺回滚，关闭 renderer 并向上传播，不在原 renderer 重试。
仅交换链 resize 保留 renderer、驻留几何和纹理。
MC 26.3 调用 `LevelRenderer.invalidateCompiledGeometry`、`resetLevelRenderData` 或通过 `LevelExtractor.setLevel(null)` 卸载世界时，Mixin 退役旧地形。创建新的 `RayniumGpuDevice` 也会推进采集 epoch。设备创建本身只使旧载荷失效，区块重新编译由 MC 调度。下次地形准备遇到新 epoch 时重建驻留状态，从新编译的载荷取得顶点。

## Native 分组与保守剔除

`rn_mesh_update.layout` 必须指向预分析布局。Java 的 `MeshPayload` 完成顶点分组。Native 通过 `BuildPreanalyzedTerrainMeshLayout` 校验七组 quad 计数、包围盒及线框组号负载长度，并借用分组后的连续顶点用于上传。
Java 把 SOLID 的非平面、退化和绕序不一致的 quad 放入 general。CUTOUT 与 TRANSLUCENT 整层写入 general，使用一个 submesh。AABB 取实际顶点范围，允许模型超出 section。Native 将非空组映射到紧凑 submesh 位，并保守绘制包含非有限顶点的网格。
共享 Quad 索引由 Native 管理；透明索引归对应 mesh，mesh 删除时同时退役。

多面组布局携带每个原始 quad 的 3 位面组号。Java 的单组布局直接以原 quad 顺序上传。
线框首次绘制时按显式面掩码生成独立索引，在已分组顶点上恢复原始 quad 顺序，保持共享边的覆盖顺序；索引按网格和掩码缓存，不随相机朝向重复上传。
线框使用完整请求面组交给 GPU 背面剔除；CPU 仍可跳过全部面组均不可见的网格。
实心和镂空线框按可见项原序提交，只合并相邻且共用顶点与索引页的绘制，使深度相同的边保持覆盖顺序。
直接使用 D3D12 设备且驱动支持 `RasterizerDesc2` 和窄四边形线时，驻留线框 PSO 复用地形着色器、根布局和深度状态，并启用原生一像素四边形线。Vulkan、RadRay RHI 校验包装设备及缺少相关能力的适配器使用通用线框 PSO。PSO 按着色器资产和创建路径缓存，资产失效时随帧槽退役。[着色器库](../../native/src/shader/srp_shader_library.cpp) · [DirectX 线光栅化规范](https://microsoft.github.io/DirectX-Specs/d3d/VulkanOn12.html)
关闭线框、替换或删除网格、共享索引增长及 epoch 切换时，当前帧槽按需创建一个对象集中持有退役的顶点与索引子分配。网格布局随替换释放。

Native 按视图求逆 projection × view，变换 (0,0,1,0) 得到有效视点偏移。
不可逆、非有限或 abs(w)<=1e-8 时关闭面组剔除。相对相机坐标先做整数减法，保留大世界精度。
单实例的三个轴向边界均落在区块内且相机分量绝对值至多 1.5 时，通过整数坐标差 ≤ −4 或 ≥ 20 直接选取该轴的朝向。其余情况按实际 AABB 及 0.001 容差计算轴向组；general 始终保留。多实例取可见组并集，再与显式请求掩码和有效元素位求交。
计算得到零掩码正常跳过绘制；显式非法掩码失败。Native 寿命与批次规则见[Native runtime](native-runtime.md)。

`TerrainResidency` 通过按 `slotId` 索引的平坦数组（`MeshesBySlot`，上限 `kMaxMeshSlot`）和 64 字节对齐热数组（`_hotSlots`）实现 $O(1)$ 寻址。几何池均开启 `BufferUse::Resource`，实心与镂空层共用 `TerrainVertices`，透明层使用独立的 `TranslucentVertices`。两池页容量取 512 MiB 与设备单缓冲上限的较小值，向下取整为完整的 28 B 顶点。实心与镂空的填充绘制按页内首次可见项的遍历顺序发出批次。共享四边形使用 16 MiB 索引页，透明与线框使用 128 MiB 索引页。帧槽回收后可释放空闲页。

新网格和透明索引的多区间上传按最多 8 MiB 的连续源数据打包。一个 RDG Copy Pass 读取同一暂存切片，依次写入各几何页预分配的区间。旧区间由帧槽保活。帧图在上传之后依赖目标几何页，单一更新仍使用普通缓冲上传。[分组与复制](../../native/src/scene/terrain_residency.cpp)

每个视图按层缓存实例、可见列表、分页代表命令及索引绘制参数。Java 在重扫时分别比对可见项、区块坐标和完整实例（含淡入起点）并维护三组单调版本号：仅可见集变化或发生网格增删时更新 `visible_version`，仅区块坐标或实例池逻辑容量变化时更新 `origins_version`，任一实例坐标、淡入起点或实例池逻辑容量变化时更新 `instances_version`；epoch 重置时三者一并清零。Native 按视图、epoch 和版本复用可见列表及原点相关的面剔除结果。对于轴向分组，Native 在有效视点各轴 ±1 方块内记录可能跨越可见平面的区块及其有效面掩码。视点在盒内移动且触及候选平面时，只复查这些候选。相同视点和未触及平面的位移直接复用绘制参数。有效掩码翻转、离开盒子或几何版本变化会触发重建。线框对多面组使用按请求掩码生成的原序索引。经典透明以排序键为初始顺序，跨页时在八项窗口内仅将投影包围盒与所有被跨越项严格分离的单实例调到同页项旁。包围盒无效或穿过视点时维持原序。发生交换的绘制参数在下个视图重建。OIT 按顶点和索引页合批。

受控地形视图使用 GPU 常驻实例表。Java 首次提交、丢弃批次后的重建及附加视图发送当前可见槽的完整取值，后续主视图仅发送新增或变化的槽。Native 先将更新写入完整 CPU 镜像。重置、GPU 缓冲扩容或更新条目超过逻辑容量的一半时整表上传。其余更新按槽排序，纳入逻辑扩容的尾段，间隔至多 64 B（四个槽）的区间合并，间隙取镜像中的当前值。单个区间直接上传。多个区间打包到同一暂存切片，在一个 RDG Copy Pass 内按目标偏移拷贝。逻辑容量和槽值均无变化的稳态帧只导入常驻缓冲。

完整数组接口的实例与逐层间接参数可从瞬态 RDG 切片晋升。瞬态流超过 64 KiB 时选用 `HostOnly`，其余使用 `PreferDevice`。内容和有效字节数保持相同，且连续两次用于绘制后，视图将数据上传到专属 Device 缓冲。后续命中帧只导入缓冲。没有地形绘制时，未变的实例表保留原缓冲和命中计数。实例表有变化则重新计数，等待恢复绘制后晋升。

首次晋升或扩容时，容量从 4 KiB 起按 2 的幂向上取整，最高到设备缓冲大小上限。再次晋升时可复用已跨过两个帧槽且容量足够的旧分配。上传和绘制只使用有效字节。数据清空时释放分配。容量大于 4 KiB 且用量严格小于容量的四分之一时也释放分配。晋升分配失败时，原缓冲和晋升计数保留，视图准备返回失败，当前 renderer 进入终态。Direct 在相同的批次上逐条调用 `DrawIndexed`。

## 绘制与 OIT

生效的 MULTIDRAW 地形覆盖按层记录到地形视图。Solid 或 Cutout 的覆盖绘制提交可见项请求的全部有效面组；经典透明覆盖按排序键稳定绘制，键相同的区块保持输入顺序，合批仅合并相邻兼容项。层的覆盖状态变化时重新准备命令。帧槽为覆盖复制每批的代表命令，使用实际材质的 PSO 和参数集，复用驻留网格与实例流。[采集入口](../../src/client/java/dev/raynium/client/terrain/WorldTerrainCollector.java) · [面组与透明排序](../../native/src/scene/terrain_residency.cpp) · [地形绘制](../../native/src/scene/terrain_feature.cpp)

`ChunkSectionsViewOwnerMixin` 保存本次地形视图与变换矩阵。`WorldTerrainCollector` 从该宿主读取视图，在普通组与 OIT 的公开绘制入口记录当前层、atlas、lightmap、mip 范围、采样器和各阶段的 OIT 视图。命令引用本批地形视图的索引。专用地形 shader 从 Frame 常量读取图集尺寸和视图时间，相同尺寸的连续绘制复用常量切片。native 在所属 `RasterPassPlan` 内按需对 `TerrainVertices`、`TranslucentVertices`、`QuadIndices` 与 `TranslucentIndices` 执行单次去重池级读依赖声明（`AddPassReadAccess`），不逐命令或逐网格重复声明屏障，同时按层声明间接参数缓冲与实例/常量/纹理访问，按原版附件与 scissor 内联录制。附件加载和清屏合并规则见[Native runtime](native-runtime.md)。

地形顶点着色器输出球形雾距、柱形雾距、颜色、图集坐标和淡入量供光栅化插值。D3D12 的驻留与即时地形共用显式乘加函数，依次应用视图和投影矩阵，再按目标坐标约定调整裁剪空间 Y。Vulkan 驻留地形先组合视图和投影矩阵，即时地形依次应用两者。驻留与即时地形共用图集取样，使用归一化坐标除以单个 texel 的尺寸，以图集坐标导数计算过滤范围。D3D12 使用细粒度屏幕导数计算纹素覆盖范围，并把同一组导数传给图集采样器。

SOLID 与 CUTOUT 使用反向 Z，普通透明按原版可见顺序并使用透明索引。启用改进透明度后，`VanillaOitFeature` 按原版的范围、裁剪、透射率、颜色累积和合成顺序编排附件。OIT 三个几何阶段（范围、透射率、颜色累积）复用同一份 `PreparedMeshPassIndirectDraws` 与第 2 层的间接参数缓冲，只上传一次参数。专用地形程序承担带区块几何的阶段，全屏裁剪与合成经即时绘制路径执行。绘制完地形后，`RasterPassPlan` 立即使 Pass 级 RHI 状态缓存失效，确保下一条即时 draw 按自身状态重新绑定。

## 纹理、ABI 与测试

原版维护并更新图集、光照和采样器。每次准备产生独立的视图描述，输入数据的归池和驻留回调分别使用消费、提交水位。资源重载后新 epoch 重新采集编译产物。[互操作与加载](interop.md#提交布局)

CPU 用例覆盖网格、面组、索引排序和线框跨页提交顺序。双后端原生测试检查 direct/indirect 线框、显式面掩码、缓存与跨页扩容。基准与视觉工具分别通过世界帧计数及实际截图检验游戏路径。[构建与测试](../guide/build-test.md)
