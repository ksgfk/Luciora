> - 适用: 修改 renderer、命令解码、帧槽、呈现与读回
> - 权威: 本文维护 Raynium 对 RadRay runtime 的消费与所有权边界
> - 锚点: `native/src/bridge.cpp`, `native/src/session/render_channel.cpp`, `native/src/session/renderer_frontend.cpp`, `native/src/session/batch_envelope.cpp`, `native/src/session/renderer.cpp`, `native/src/session/surface_submission.cpp`, `native/src/abi/exception.cpp`, `native/src/tape/command_tape.cpp`, `native/src/session/modular_frame_pipeline.cpp`, `native/src/tape/immediate_pass.cpp`, `native/src/scene/terrain_feature.cpp`, `native/src/scene/static_geometry_registry.cpp`, `native/src/scene/world_features.cpp`, `native/radray.lock.json`

# Native runtime

## 设备与所有权

环境通过 RadRay 在渲染线程启动 profiler，由该线程持有启动时创建的 Tracy 线程局部状态。着色器客户端在首次编译时启动 worker，环境销毁取得编译寿命的独占锁，等待在途请求并回收 worker。渲染线程释放设备环境并退出后关闭 profiler。

每个已加载的 bridge 同时只允许一个 Environment，归调用 `rn_init_env` 的前端线程所有。每个环境最多创建一个活动 runtime，每个 runtime 最多创建一个活动 renderer，每个 renderer 同时只接纳一个交换链。runtime 拥有 RHI 设备和 Direct 队列。前端直接创建纹理、缓冲、管线和逻辑时间戳槽。设备资源的待上传数据随下一批提交，待移除的模型网格由下一批或下一次模型网格注册处理。

`Raynium Render` 工作线程创建和销毁 Environment、设备及交换链，处理几何页分配、交换链操作与排空。前端和工作线程通过平台事件唤醒。Windows 在等待期间派发跨线程同步窗口消息，POSIX 使用带令牌谓词的条件变量。当前依赖版本见锁文件。[互操作与加载](interop.md)

## 帧槽、上传与交换链

`rn_submit_frame` 接收命令、传输和实例字节、映射脏区间、地形视图及世界描述符。前端等到通道有空位才复用两个 `BatchEnvelope` 中的一个。`Freeze` 检查批次和每个视图的数组边界，复制视图头、世界描述符与登记数组。借用模式保留负载指针，复制模式另冻结描述符引用的数组和负载。前端处理脏区间、登记截图和查询，为批次分配序号后放入 `RenderChannel` 的单槽队列。工作线程取走指针即腾出队列容量，只有存在前端等待者时才触发进度事件。同步屏障在已入队的批次之后执行。

工作线程在 `BeginFrame` 后准备地形视图，由 `TapeCompiler` 顺序解码命令，校验截图、映射读回和时间戳。编译成功后才向可呈现的交换链获取图像。带有 `RN_BATCH_SKIP_PRESENT` 的批次仍执行离屏图与读回，跳过获取和呈现，发布 `RN_PRESENT_SKIPPED`。Wayland 收到该标记后，后续请求呈现的批次报告 `RN_PRESENT_RECREATE`，直到成功重建交换链。已丢失的表面在跳过时仍报告 `RN_PRESENT_SKIPPED`，请求呈现时报告 `RN_PRESENT_SURFACE_LOST`。

建链和重建使用非零的实际像素尺寸。Win32 在建链、重建和取帧前检查 HWND 的有效性、可见性、最小化状态与客户区尺寸。取得图像后，即使窗口在提交期间隐藏、最小化或缩放，D3D12 和 Vulkan 都在提交成功后调用一次 `Present`。工作线程按取帧与呈现状态报告结果。成功与次优呈现均计入呈现总数，表面丢失报告 `RN_PRESENT_SURFACE_LOST`，设备丢失和其他终态错误进入 renderer 失败路径。

宿主销毁底层窗口或显示连接前须停止提交上屏批次，调用 `rn_flush_renderer` 排空已入队的工作与设备队列，再关闭交换链。窗口和显示句柄在交换链关闭前保持有效。

提交前失败会取消该批登记的截图。`ModularFramePipeline` 向同一个 RDG 注册初始上传、光栅与拷贝、查询解析及可选上屏。获取成功的帧通过 `ImportBackBuffer` 一次导入，上屏绘制复用该句柄。Vulkan 在颜色附件输出阶段等待 acquire。队列提交包含本槽的完成 Fence，离屏批次同样取得提交序号。工作线程在 `RunFrame` 成功并清除输入指针后发布消费和提交水位，再进行呈现。重建失败且设备仍健康时，交换链句柄可继续处理离屏工作并接受后续 resize。此前已经报告的表面丢失状态保留至重建成功。

两个帧槽轮换。槽回收前等待实际完成值，已提交资源由槽或注册表的在途引用持有。前端直接查询硬件 Fence，完成水位以已提交序号及首个待发布读回批次的前一序号为上界。阻塞等待先等目标批提交，再以最多 2 ms 的时间片等待硬件并派发同步窗口消息。查询或映射读回发布后才解除该批的水位上限。工作线程仅在有待采集的查询或映射读回时定时唤醒。关闭等待按有限时间片复查设备丢失状态。

## 失败处理

- C ABI 的状态入口返回 `RN_STATUS_OK` 或 `RN_STATUS_FAILED`。参数、所有者或线程不合要求时可直接拒绝调用。诊断详情由 native 日志提供。
- 提交前端发现无效帧负载，或工作线程在执行批次时发现无效命令或视图，会将 renderer 置于终态。已入队的批次可能在后续等待或排空时才报告错误。设备丢失另置 `RN_SUBMIT_FLAG_DEVICE_LOST`。Java 释放获取状态和在途引用，仍可按所有权顺序关闭资源。
- 窗口暂不可用、交换链需要重建及表面丢失有各自的呈现结果。设备健康时可重新配置表面。若健康设备的 `RunFrame` 提交失败、交换链报告获取成功却没有帧，或 C++ 异常逃逸到 ABI 包装或工作线程边界，native 记录错误并终止进程。

## 即时绘制与地形

内置和外部 `POINTS` 管线以三角形列表绘制，每点展开六个顶点。组 3 的 `RnDrawParams` 记录绘制起点、实例起点、当前附件 mip 的尺寸倒数及各缓冲切片的对齐余数。索引和顶点槽各自使用只读原始缓冲视图。线性绘制使用空索引视图，索引绘制读取实际 16/32 位索引后叠加基址；每个槽按顶点或实例步进。顶点着色器写出的点宽作用于实际目标，片元读取的 `gl_PointCoord` 从左上角起算。此路径接受直接绘制和直接索引绘制。[绘制准备](../../native/src/tape/immediate_draw.cpp) · [点顶点拉取](../../src/client/java/dev/raynium/client/renderpearl/spirv/PointSpriteWrapper.java)

世界外的光栅、传输、读回、查询和上屏由命令带录制。世界节点结束时，Java 在该节点的执行位置写一条 `ExecuteWorld`，引用同批次的世界帧描述符。工作线程为这条锚点调用当前内置的 `ScriptableRenderer`，与前后命令共享同一个 RDG。切换渲染器时，Java 先提交当前批次，工作线程先消费已入队的工作。[锚点解码](../../native/src/tape/command_tape.cpp) · [内置注册表](../../native/src/pipeline/scriptable_renderer.cpp)

驻留地形从世界描述符取得视图索引、图集和光照图采样，以及需要覆盖的地形阶段绑定。刚体模型、粒子和阴影快轨共用一段实例上传，在 `rn_world_instance_batch` 中提供网格 run、实例区间、管线与绑定。动态几何由无附件的 `WorldDrawCollector` 捕获。Native 的 `WorldDrawList` 在编图前按队列建立切片，同一队列中的实例和动态项沿用采集顺序。世界节点的视图在着色器首次请求时创建为 RDG 常量缓冲，供同一节点内的绘制复用。[Java 采集器](../../src/client/java/dev/raynium/client/renderpearl/WorldDrawCollector.java) · [编图输入](../../native/include/raynium/pipeline/world_draw_list.h)

`raynium:vanilla` 编排清屏和天空、不透明、经典透明或三阶段 OIT、轮廓源纹理以及 Gizmo。经典透明依次执行地形前特征、透明地形、地形后特征、云、天气和世界边界。OIT 先处理可选水遮罩和深度范围，写入裁剪后范围及主深度，再处理云深度与可选水遮罩，随后执行透射率和累积。合成采样原始深度范围、透射率及累积颜色，写主颜色和深度。全屏辅助绘制沿用该帧 ShaderManager 提供的管线和反射绑定。独立的置顶 Gizmo 深度经整合写回主深度。[原版编排](../../native/src/pipeline/vanilla_renderer.cpp) · [OIT 编排](../../native/src/pipeline/vanilla_oit_feature.cpp)

`raynium:test_urp` 在主 Pass 使用材质的 `raynium:urp_forward` 模式。原版 GLSL 覆盖使用注册时关联的原版家族及其反射绑定。随后复用主颜色和主深度，将来源为 `CUSTOM` 的几何通过 `ForwardCompatOverlayPass` 绘制。[URP 编排](../../native/src/pipeline/test_urp_renderer.cpp)

`TapeCompiler` 在帧槽内生成 `FrameTapePlan`。`FrameOp` 将不大于指针宽度的平凡载荷（如时间戳索引）直接内联存储，其余操作对象分配在帧槽内；`ImmediateDraw` 与 `ShaderResourceBindings` 在帧槽仅保存 16 B/项的紧凑资源句柄条目并原位借用批次中的 48 B 绑定字节，Push Constant 直接借用批次字节，需要补零时在槽内分配。`RasterPassPlan` 可将全幅清屏折入下一次光栅 Pass 对同一纹理、mip 和层的全幅附件加载操作。中间的纯缓冲写入和缓冲间复制保持原序，允许清屏继续等待合并。纹理传输、读回纹理、时间戳、部分清屏及含模板的深度清屏都会先执行待合并的清屏。上屏全屏绘制以 `DontCare` 加载后备缓冲。编译器根据附件和 render area 建图，并在 Pass 级对 `TerrainVertices`、`TranslucentVertices`、`StaticVertices`、`QuadIndices`、`TranslucentIndices` 几何池读访问及共享实例和间接参数缓冲做单次去重声明。`ImmediateDraw` 保存实际管线、资源切片、纹理视图和绘制参数，在当前图形编码器上绑定并绘制；`ImmediateDraw::Prepare` 与 `ShaderResourceBindings::Prepare` 使用 `RasterProgram` 预计算的 64 位槽位掩码与以栈缓冲为初始存储的 PMR 绑定列表过滤并按 `BindingId` 升序组装参数绑定以命中 RadRay 有序快轨。录制期 `ImmediateDraw` 与 `InstancedGeometryFeature` 共享栈上 `ImmediatePassStateCache` 去重 PSO、Scissor、Stencil、同布局参数组与索引缓冲绑定；`TerrainFeature` 内联回放后立即重置该状态缓存，确保后续绘制完整恢复绑定。

材质管线由 runtime 的 PSO 缓存复用。Vulkan 还使用设备的原生管线缓存；D3D12 直接创建首次遇到的 PSO，后续绘制复用该对象。[管线缓存](../../native/src/shader/srp_shader_library.cpp)

`StaticGeometryRegistry` 在 16 MiB 的顶点页中保存内建四边形和用户网格，通过句柄直接索引。替换和删除的子分配由帧槽保活，槽回收后可释放整张空页。`InstancedGeometryFeature` 将连续同页的多个 run 合并为间接绘制，并按设备上限拆批。单 run 或设备缺少所需间接绘制能力时直接调用 `DrawIndexed`。

命令编译的临时数组使用槽 scratch，收尾时将命令索引和间接参数一次冻结到该槽的计划内存。解码对象、冻结数组和绘制准备数组占用的 PMR 块由 renderer 复用，持有该批对象的帧槽回收时返还。D3D12 的直接绘制基址常量按 256 B 对齐打包到动态缓冲，同一批次复用相同的基址对。对于已处于 `ShaderRead`、仅支持采样及写入且本批无写入的持久纹理，即时绘制、可编程绘制和内置地形直接绑定物理视图，由帧槽保活纹理。待处理上传和命令带中的纹理写操作会把目标纳入正常 RDG 依赖。[帧编译](../../native/src/tape/command_tape.cpp) · [纹理及常量导入](../../native/src/session/resource_uploads.cpp)

世界快轨实例流作为一块借用的 RDG 动态顶点缓冲导入，超过 64 KiB 时使用 `HostOnly`，其余使用 `PreferDevice`，同批 OIT 阶段共用实例偏移。每槽 `StagingBufferPool` 承载复制源与上传，`DynamicBufferArena` 承载管线直读切片。纹理和设备缓冲上传也借用批次字节。纹理与设备缓冲之间的复制需要调整行距时，单个 RDG Copy Pass 负责中间缓冲的逐行重排。写入宿主映射缓冲的内容由读回队列持有副本并按序发布。

## 提交模式与参数

`<gameDir>/config/raynium.json` 中的 `terrainSubmission`（或内存覆盖 `-Draynium.terrain.submission=auto|direct|indirect`）选择驻留地形的提交方式。每个视图从 `TerrainHotSlot` 构建分页绘制参数。Direct 和 Indirect 共用批次及代表命令，OIT 三个阶段共享透明层参数。[区块地形渲染](terrain-rendering.md)

## 映射、时间戳与读回

围栏轮转的瞬态块、可写环缓冲与暂存顶点源直接写入持久映射的上传内存，前端提交批次时刷新映射区间。纯复制源选择系统内存 `HostUpload`。管线直读的轮转缓冲选择 `DeviceUploadWithFallback`，由 RadRay 按可见显存能力和 85% 预算阈值决定物理内存域。RDG 通过 `ImportPersistentOwned` 持有统一的 `GpuBuffer` 至帧槽退役。设备缓冲使用 `DeviceLocal`，GPU 读回暂存使用 `HostReadBack`。瞬态 GPU 块内切片偏移对齐到请求对齐与主机缓存原子大小的最小公倍数。普通可写映射将脏区间冻结为包内字节，再上传至设备缓冲。可写持久映射按缓冲归并相交或相邻的脏区间。持久映射与主机读回缓冲通过 `MemoryUtil` 直接返回原生视图，不再逐次开闭子 `Arena`；瞬态写入视图直接登记脏区间且关闭为空操作。普通可写缓冲保持开放视图跨提交持续追踪脏区间，关闭后已写区间保留到下一次提交。仅无原生映射地址的设备缓冲可写回退路径在映射期使用独立暂存 `Arena`，关闭时通过 `writeBuffer` 提交并释放。设备缓冲和持久写缓冲按用途和准确字节数复用，退役序号已经完成且槽引用释放后才能取得。宿主读回及超过 16 MiB 的缓冲不进入退役池。退役池上限 64 MiB，闲置 120 次提交后淘汰。局部设备缓冲映射只回写所映射切片。GPU 读回完成后，worker 使映射缓存失效并按批次发布。前端在同步点将已完成的行直接复制到仍存活的宿主映射，重叠区间按提交顺序覆盖。尚有宿主发布引用的暂存缓冲在槽重用时另行分配。颜色截图直接复用上游 `radray::AsyncReadbackQueue`（上限 4096 项，单把互斥锁保护跨线程登记、预留、入图、取消与轮询），查询就绪状态不消耗截图且不额外分配临时 `Arena`，就绪后单次失效缓存并逐行解包到调用方目标同时回收暂存缓冲；设备丢失时轮询直接返回失败。

管线释放项通过下一批的资源操作移交工作线程，由安全帧槽退役。不可变管线将解析的 PSO 按深度和全部颜色附件格式缓存。一次建图中的 Draw Base 缓冲索引随栈上的纹理导入表释放。地形和常驻网格的上传收集使用 scratch，准备完成后交给帧槽拥有的列表。逻辑地形编号只为使用它的覆盖生成，RDG 按当前可见范围写入动态上传页。

每个帧槽在申请初始线性缓冲时记录 128 KiB，后续线性溢出和 scratch pool 向上游申请的次数与字节由 `FrameSlot::GetMemoryUsage` 分别计量。槽重用时复位本批计数，scratch 缓存继续复用。`RenderGraphFramePipeline::GetUploadPageUsage` 分别报告 RDG staging 和动态上传页当前各页游标之和与总容量，常规页为 8 MiB。

逻辑查询池与物理槽分离。RDG 在命令位置写入时间戳并保活解析，槽中暂存缓冲在创建时映射。worker 在缓存失效成功后发布结果，只有序号仍与前端逻辑槽匹配的时间戳才能写回。基准显式启用整批 GPU 时间，按入队序号归入对应 Java 帧，全部测量批次都具有 GPU 样本时才追加整帧 GPU 耗时。等待、准备、RDG 与呈现的 CPU 时长独立记录。帧槽退役时确定 GPU 样本是否有效，并按提交顺序发布遥测。
