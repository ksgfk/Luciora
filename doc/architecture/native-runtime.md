> - 适用: 修改 renderer、命令解码、帧槽、呈现与读回
> - 权威: 本文维护 Raynium 对 RadRay runtime 的消费与所有权边界
> - 锚点: `native/src/bridge.cpp`, `native/src/render_channel.cpp`, `native/src/renderer_frontend.cpp`, `native/src/batch_envelope.cpp`, `native/src/renderer.cpp`, `native/src/surface_submission.cpp`, `native/src/exception.cpp`, `native/src/command_tape.cpp`, `native/src/modular_frame_pipeline.cpp`, `native/src/immediate_pass.cpp`, `native/src/terrain_feature.cpp`, `native/src/static_geometry_registry.cpp`, `native/src/world_features.cpp`, `native/radray.lock.json`

# Native runtime

## 设备与所有权

每个已加载的 bridge 同时只允许一个 Environment，归调用 `rn_init_env` 的前端线程所有。每个环境最多创建一个活动 runtime，每个 runtime 最多创建一个活动 renderer，每个 renderer 同时只接纳一个交换链。runtime 拥有 RHI 设备和 Direct 队列。前端直接创建纹理、缓冲、管线和逻辑时间戳槽。设备资源的待上传数据随下一批提交，待移除的模型网格由下一批或下一次模型网格注册处理。

`Raynium Render` 工作线程创建和销毁 Environment、设备及交换链，处理几何页分配、交换链操作与排空。前端在等待期间派发 Win32 同步窗口消息。启用 Tracy 时，前端在线程创建前启动 profiler，等待线程退出后关闭 profiler，随后可卸载 DLL。当前依赖版本见锁文件。[互操作与加载](interop.md)

## 帧槽、上传与交换链

`rn_submit_frame` 接收命令、传输和实例字节、映射脏区间及地形视图。前端等到通道有空位才复用两个 `BatchEnvelope` 中的一个。`Freeze` 检查批次和每个视图的数组边界，复制视图头与登记数组。借用模式保留负载指针，复制模式还遍历网格和索引更新并复制其负载。前端处理脏区间、登记截图和查询，为批次分配序号后放入 `RenderChannel` 的单槽队列。工作线程取走指针即腾出队列容量，只有存在前端等待者时才触发进度事件。同步屏障在已入队的批次之后执行。

工作线程在 `BeginFrame` 后准备地形视图，由 `TapeCompiler` 顺序解码命令，校验截图、映射读回和时间戳。编译成功后才向可呈现的交换链获取图像。提交前失败会取消该批登记的截图。`ModularFramePipeline` 向同一个 RDG 注册初始上传、光栅与拷贝、查询解析及可选上屏。获取成功的帧通过 `ImportBackBuffer` 一次导入，上屏绘制复用该句柄。Vulkan 在颜色附件输出阶段等待 acquire。队列提交包含本槽的完成 Fence，离屏批次同样取得提交序号。工作线程在 `RunFrame` 成功并清除输入指针后发布消费和提交水位，再进行呈现。表面丢失时可继续提交离屏工作，下一次有效 resize 在同一交换链上调用 `Recreate`。

两个帧槽轮换。槽回收前等待实际完成值，已提交资源由槽或注册表的在途引用持有。前端直接查询硬件 Fence，完成水位以已提交序号及首个待发布读回批次的前一序号为上界。阻塞等待先等目标批提交，再以最多 2 ms 的时间片等待硬件并派发同步窗口消息。查询或映射读回发布后才解除该批的水位上限。工作线程仅在有待采集的查询或映射读回时定时唤醒。关闭等待按有限时间片复查设备丢失状态。

## 失败处理

- C ABI 的状态入口返回 `RN_STATUS_OK` 或 `RN_STATUS_FAILED`。参数、所有者或线程不合要求时可直接拒绝调用。诊断详情由 native 日志提供。
- 提交前端发现无效帧负载，或工作线程在执行批次时发现无效命令或视图，会将 renderer 置于终态。已入队的批次可能在后续等待或排空时才报告错误。设备丢失另置 `RN_SUBMIT_FLAG_DEVICE_LOST`。Java 释放获取状态和在途引用，仍可按所有权顺序关闭资源。
- 窗口暂不可用、交换链需要重建及表面丢失有各自的呈现结果。设备健康时可重新配置表面。若健康设备的 `RunFrame` 提交失败、交换链报告获取成功却没有帧，或 C++ 异常逃逸到 ABI 包装或工作线程边界，native 记录错误并终止进程。

## 即时绘制与地形

`RayniumGpuDevice.collectWorldDraws` 在回调期间借出一个可复用的 `WorldCollectorRenderPass`。采集时只指定光栅区域，每次打开都重新建立绑定、裁剪和推送常量状态。原版的即时绘制校验、具名 uniform 回放以及实例化快轨均可使用该入口。`WorldDrawStream` 按录制顺序引用本批次的命令字节和实例数据，`CommandTape.executeWorldPipeline` 指定本次附件和过滤条件。同一流可在所在批次内多次执行，每次拥有独立的参数集、PSO 选择和附件状态。选用 v2 材质时，PSO 使用这次执行的颜色格式与深度格式。[采集器](../../src/client/java/dev/raynium/client/renderpearl/WorldCollectorRenderPass.java) · [世界流与过滤](../../native/include/raynium/world_draw_stream.h) · [命令解码](../../native/src/command_tape.cpp)

过滤按包含两端的无符号队列范围、相交的层掩码以及必需和排除标签对执行。绘制标签覆盖材质同键的值，后续绘制沿用最近设置的元数据，直到重新设置或打开另一条流。每次执行只为通过过滤的绘制准备 GPU 资源。MC 帧图调度世界节点及其外部依赖，节点内部由所选 SRP 调度。工作线程按节点保存视图快照，在着色器首次请求时创建 RDG 常量缓冲，同一节点的绘制、全屏和计算 Pass 共享该缓冲。[世界绘制录制](../../src/client/java/dev/raynium/client/renderpearl/CommandTape.java) · [帧图调度](../../native/src/command_tape.cpp)

扩展通过 `WorldPipelines.register` 登记管线，通过 `registerFeature(rendererId, featureId, factory)` 向原版或指定的扩展管线追加 Pass。创建设备时，各工厂在该 renderer 上取得标签 ID 并生成 Pass 列表。`ExecuteWorldPipeline` 将调用方过滤条件与各 Pass 的条件取交集，按事件值升序执行，同值保留注册顺序。自定义 Pass 接管的标签加入所有默认 Pass 的排除表。内置 `raynium:vanilla` 保留按原顺序重放世界阶段的默认 Pass。Java 设备在切换前提交当前命令带。工作线程先消费已入队批次，再处理切换请求。[Java 注册入口](../../src/client/java/dev/raynium/client/pipeline/WorldPipelines.java) · [原生注册表](../../native/src/scriptable_renderer.cpp) · [工作线程调度](../../native/src/render_channel.cpp)

扩展原版管线时，`RenderPassEvent` 提供天空、不透明、透明、OIT 透射率、OIT 累积、轮廓及覆盖层开始前的插入点。`AFTER_WORLD` 在原版世界绘制结束后执行。未开启的阶段在下一个有效边界处理到期的扩展。经典模式在同一个 MC 光栅 Pass 内切换不透明和透明阶段，native 分段重放并在后段加载原附件。一个 MC 帧图共享同一事件进度，外部 Pass 和显式提交切开世界节点时，每个事件只触发一次。图像 Pass 在所在节点访问具名资源，绘制 Pass 可选择该节点采集的几何。[事件定义](../../src/client/java/dev/raynium/client/pipeline/RenderPassEvent.java) · [原版阶段调度](../../native/src/command_tape.cpp)

同一列表可穿插全屏 Blit 与 Compute。每次执行有独立的 `FrameBlackboard`。`raynium:color/0` 等编号和 `raynium:depth` 引用本次附件的 mip 与层。其他名字在首次作为输出时创建与首个颜色附件同尺寸、同格式的二维临时纹理，初值为零。两种 Pass 均按活跃的反射绑定读取具名纹理和常量，写入一个颜色目标。Compute 使用注册时指定的工作组数与可写纹理绑定。若目标缺少 UAV 用途，先将原内容复制到可写纹理，调度后复制回来，以保留未覆盖的像素。D3D12 的 Compute 从所读切片的只读副本采样，以满足后续图形写入期间根描述符表的静态数据约束。Vulkan 直接采样来源切片。[帧内纹理](../../native/src/frame_blackboard.cpp) · [全屏与计算 Pass](../../native/src/data_driven_blit_pass.cpp)

`TapeCompiler` 在帧槽内生成 `FrameTapePlan`。`FrameOp` 将不大于指针宽度的平凡载荷（如时间戳索引）直接内联存储，其余操作对象分配在帧槽内；`ImmediateDraw` 与 `ShaderResourceBindings` 在帧槽仅保存 16 B/项的紧凑资源句柄条目并原位借用命令流中的 48 B 绑定字节，Push Constant 直接借用批次字节，需要补零时在槽内分配。`RasterPassPlan` 可将全幅清屏折入下一次光栅 Pass 对同一纹理、mip 和层的全幅附件加载操作。中间的纯缓冲写入和缓冲间复制保持原序，允许清屏继续等待合并。纹理传输、读回纹理、时间戳、部分清屏及含模板的深度清屏都会先执行待合并的清屏。上屏全屏绘制以 `DontCare` 加载后备缓冲。编译器根据附件和 render area 建图，并在 Pass 级对 `TerrainVertices`、`TranslucentVertices`、`StaticVertices`、`QuadIndices`、`TranslucentIndices` 几何池读访问及共享实例和间接参数缓冲做单次去重声明。`ImmediateDraw` 保存实际管线、资源切片、纹理视图和绘制参数，在当前图形编码器上绑定并绘制；`ImmediateDraw::Prepare` 与 `ShaderResourceBindings::Prepare` 使用 `RasterProgram` 预计算的 64 位槽位掩码与以栈缓冲为初始存储的 PMR 绑定列表过滤并按 `BindingId` 升序组装参数绑定以命中 RadRay 有序快轨。录制期 `ImmediateDraw` 与 `InstancedGeometryFeature` 共享栈上 `ImmediatePassStateCache` 去重 PSO、Scissor、Stencil、同布局参数组与索引缓冲绑定；`TerrainFeature` 内联回放后立即重置该状态缓存，确保后续绘制完整恢复绑定。

`StaticGeometryRegistry` 在 16 MiB 的顶点页中保存内建四边形和用户网格，通过句柄直接索引。替换和删除的子分配由帧槽保活，槽回收后可释放整张空页。`InstancedGeometryFeature` 将连续同页的多个 run 合并为间接绘制，并按设备上限拆批。单 run 或设备缺少所需间接绘制能力时直接调用 `DrawIndexed`。

世界快轨实例流作为一块借用的 RDG 动态顶点缓冲导入，超过 64 KiB 时使用 `HostOnly`，其余使用 `PreferDevice`，同批 OIT 阶段共用实例偏移。每槽 `StagingBufferPool` 承载复制源与上传，`DynamicBufferArena` 承载管线直读切片。纹理和设备缓冲上传也借用批次字节，写入宿主映射缓冲的内容由读回队列持有副本并按序发布。

## 提交模式与参数

`<gameDir>/config/raynium.json` 中的 `terrainSubmission`（或内存覆盖 `-Draynium.terrain.submission=auto|direct|indirect`）选择驻留地形的提交方式。每个视图从 `TerrainHotSlot` 构建分页绘制参数。Direct 和 Indirect 共用批次及代表命令，OIT 三个阶段共享透明层参数。[区块地形渲染](terrain-rendering.md)

## 映射、时间戳与读回

围栏轮转的瞬态块、可写环缓冲与暂存顶点源直接写入持久映射的上传内存，前端提交批次时刷新映射区间。纯复制源选择系统内存 `HostUpload`。管线直读的轮转缓冲选择 `DeviceUploadWithFallback`，由 RadRay 按可见显存能力和 85% 预算阈值决定物理内存域。RDG 通过 `ImportPersistentOwned` 持有统一的 `GpuBuffer` 至帧槽退役。设备缓冲使用 `DeviceLocal`，GPU 读回暂存使用 `HostReadBack`。瞬态 GPU 块内切片偏移对齐到请求对齐与主机缓存原子大小的最小公倍数。普通可写映射将脏区间冻结为包内字节，再上传至设备缓冲。可写持久映射按缓冲归并相交或相邻的脏区间。持久映射与主机读回缓冲通过 `MemoryUtil` 直接返回原生视图，不再逐次开闭子 `Arena`；瞬态写入视图直接登记脏区间且关闭为空操作。普通可写缓冲保持开放视图跨提交持续追踪脏区间，关闭后已写区间保留到下一次提交。仅无原生映射地址的设备缓冲可写回退路径在映射期使用独立暂存 `Arena`，关闭时通过 `writeBuffer` 提交并释放。设备缓冲和持久写缓冲按用途和准确字节数复用，退役序号已经完成且槽引用释放后才能取得。宿主读回及超过 16 MiB 的缓冲不进入退役池。退役池上限 64 MiB，闲置 120 次提交后淘汰。局部设备缓冲映射只回写所映射切片。GPU 读回完成后，worker 使映射缓存失效并按批次发布。前端在同步点将已完成的行直接复制到仍存活的宿主映射，重叠区间按提交顺序覆盖。尚有宿主发布引用的暂存缓冲在槽重用时另行分配。颜色截图直接复用上游 `radray::AsyncReadbackQueue`（上限 4096 项，单把互斥锁保护跨线程登记、预留、入图、取消与轮询），查询就绪状态不消耗截图且不额外分配临时 `Arena`，就绪后单次失效缓存并逐行解包到调用方目标同时回收暂存缓冲；设备丢失时轮询直接返回失败。

每个帧槽在申请初始线性缓冲时记录 128 KiB，后续线性溢出和 scratch pool 向上游申请的次数与字节分别计量。槽重用时复位本批计数，scratch 缓存继续复用。RDG 的 staging 和动态上传页分别报告当前各页游标之和与总容量，常规页为 8 MiB。构建在生成目录内给锁定的 RadRay runtime 应用[帧槽计量补丁](../../native/cmake/radray-frame-memory.patch)。

逻辑查询池与物理槽分离。RDG 在命令位置写入时间戳并保活解析，槽中暂存缓冲在创建时映射。worker 在缓存失效成功后发布结果，只有序号仍与前端逻辑槽匹配的时间戳才能写回。基准显式启用整批 GPU 时间，按入队序号归入对应 Java 帧，全部测量批次都具有 GPU 样本时才追加整帧 GPU 耗时。等待、准备、RDG 与呈现的 CPU 时长独立记录。帧槽退役时确定 GPU 样本是否有效，并按提交顺序发布遥测。
