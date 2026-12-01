> - 适用: 修改 C ABI、FFM、native payload 和加载寿命
> - 权威: 本文维护跨语言、内存所有权与加载契约；操作步骤见构建指南
> - 锚点: `native/include/raynium/bridge.h`, `native/src/bridge.cpp`, `src/client/java/dev/raynium/bridge/*.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuBackend.java`, `tools/native.py`

# 互操作与加载

Java 25 用 FFM 的 `SymbolLookup.libraryLookup` 加载当前平台的运行库。当前 ABI 为 33，共有 34 个导出入口，包含原生着色器编译、挂载、材质原型注册与释放、内置世界渲染器选择、窗口交换链输出、常驻网格及异步像素读回。
设备、帧槽与完成序号见 [Native runtime](native-runtime.md)，操作入口见[构建与测试](../guide/build-test.md)。

## 当前 C ABI

Java 在解析其余导出前调用 `rn_get_abi_version` 核对版本。随后通过 `rn_query_abi` 取得构建身份和布局，将 build ID、指针宽度、编译配置等与清单及 JVM 比对。入口签名以 `bridge.h` 为准，FFM 按固定宽度和 8 字节对齐构建命令记录。设备与资源句柄只在所属 renderer 和所属线程使用。运行时 downcall 按具体签名使用 `invokeExact`。renderer 复用提交、等待、截图查询信息槽和缓冲创建的描述符及输出槽，先取出返回值，再发布完成回调。地形视图和映射脏区间的暂存按需扩缩。
`rn_upsert_model_mesh` 在调用期间复制 24 B/顶点的四边形网格，向 `out_page_id` 写入所在顶点页号。Java 分配从 16 开始的用户句柄，使用 `rn_remove_model_mesh` 退役网格。1 和 2 分别标识内建粒子和阴影单位四边形，3 至 15 保留。

`rn_register_material` 从该 renderer 当前已接受的包组中按 shader ID 注册，返回非零 64 位句柄。前端按调用顺序移交包替换、注册和释放操作。C 调用方在引用该句柄的批次被消费后调用 `rn_destroy_material`。Java 的 `NativeMaterial.close()` 立即关闭录制入口，最后一条引用它的命令带被消费或丢弃时才发出 native 释放。GPU 资产随安全帧槽退役。[材质与包版本](shader-pack.md#v2-资源包与松散-hlsl)

`rn_set_active_world_renderer` 在 `raynium:vanilla` 与 `raynium:test_urp` 之间切换。每个 renderer 各自保存选择，切换按工作线程的批次顺序生效。

`rn_texture_desc.flags` 的 `RN_TEXTURE_FRAME_LOCAL` 要求二维、单层、单 mip 的可渲染附件。该句柄只保存描述符，每个 native 帧图首次引用时各自创建 RDG 纹理。命令带可以读写、采样和复制它，内容仅在该批内有效。立即上传入口要求有持久 GPU 存储的纹理。[纹理实现](../../native/src/session/resource_uploads.cpp)

## 提交布局

| 结构 | x86-64 大小 | 内容 |
| --- | ---: | --- |
| `rn_env_desc` / `rn_shader_pack_compile_desc` / `rn_shader_pack_bytes` | 24 / 48 / 16 B | 环境描述在偏移 16 传入 UTF-8 编译器绝对路径。编译描述借用 JSON、内存源数组、包含目录及输出路径直至调用返回。挂载数组的每项记录包地址和字节数。 |
| `rn_swapchain_desc` | 40 B | 前四项为大小、宽、高与呈现模式。偏移 16、20 为表面类型及须置零的保留字段，偏移 24、32 为 64 位 display、window。Win32 使用零与 HWND，X11 使用 XCB connection 与窗口编号，Wayland 使用 display 与 surface 指针。窗口和连接由调用方持有至交换链关闭。 |
| `rn_renderer_desc` | 24 B | 偏移 8、16 是默认 v2 包的地址与长度。创建时解码并固定驻留地形和上屏材质，输入字节借用至调用返回。 |
| `rn_pipeline_desc` | 80 B | 在偏移 40、48、56、64 传入材质句柄、模式、变体和 Pass 掩码。给定句柄时，管线持有该材质版本的独立引用。句柄为零时，描述符的 `program` 和 `shader_pack` 指定 shader ID 与 v2 包快照。偏移 72 的可选管线句柄提供用于世界 URP 模式的原版材质来源。注册时持有独立材质版本，管线销毁后在安全帧槽退役其资产。 |
| `rn_abi_info` / `rn_device_info` | 240 / 600 B | 构建身份与真实设备的限制、特性和时间戳标定。`flags` 中的 `RN_DEVICE_NARROW_QUADRILATERAL_LINES` 表示设备支持矩形窄线。末尾偏移 592 的 64 位字段 `host_coherent_atom_size` 给出主机缓存同步的原子大小。Java 对超出有符号范围的无符号容量做饱和转换。 |
| `rn_terrain_view_desc` | 328 B | epoch、网格变更、可见项、实例、可见集/实例原点/完整实例三组版本号、相机、变换、雾以及实例槽号数组、逻辑容量、增量基准版本，以及偏移 320、324 的无符号当前时间与淡入时长（毫秒）；支持 `RN_FRAME_REUSE_VISIBLE`/`RN_FRAME_REUSE_INSTANCES` 视图复用标志。批次中可以有多个视图。 |
| `rn_instance` | 16 B | 三个有符号区块原点坐标，偏移 12 的 `uint32_t fade_start_ms` 保存进程相对毫秒编码。零表示全可见。 |
| `rn_mesh_update` / `rn_terrain_mesh_layout` | 32 / 72 B | 网格更新句柄、顶点指针与必填的预分析布局头，包含每组 quad 计数、包围盒及多面组 3 位线框组号。 |
| `rn_batch_desc` | 144 B | 命令、传输字节、实例字节、脏映射区间、视图数组、surface、测量开关，按命令顺序登记的截图编号与时间戳写入，以及世界帧描述符数组。描述符、视图头、世界帧头、脏区间和两组登记项在返回前复制。默认复制负载。设置 `RN_BATCH_BORROW_POOLED` 时，调用方须保持命令、上传数据及视图和世界帧引用的数组和字节地址有效、内容不变，直至 `consumed_sequence` 达到该批序号。 |
| `rn_submit_result` | 56 B | 偏移 0 为本批入队序号，偏移 8 为完整进度快照。 |
| `rn_wait_result` / `rn_query_sample` | 48 / 16 B | 进度快照保存消费、提交、完成水位，累计呈现帧数，交换链代数、恢复态、最近呈现结果与终态位。查询样本保存提交序号与设备 ticks。 |
| `rn_batch_telemetry` | 216 B | 单个测量批次的序号、GPU 样本有效位与耗时、四项 CPU 时间和 160 B 的帧指标。尾部 80 B 按槽记录索引、线性初始分配字节、线性溢出与 scratch 扩容各自的次数和字节，以及 staging 和动态上传页各自的已用字节与容量。`rn_drain_telemetry` 按序弹出记录。 |
| `rn_mapped_range` / `rn_capture_info` | 24 / 32 B | 待刷新缓冲区间、颜色截图的尺寸与紧凑行距。对标记 `RN_BUFFER_FENCE_ROTATED` 的缓冲，调用方须等到最后一次使用该区间的 GPU 批次达到 `completed_sequence`，才能重写同一区间。 |

设置 `RN_FRAME_INSTANCE_POOL` 时，`instances[i]` 写入 `instance_slots[i]`，两数组长度均为 `instance_count`。可见项的 `first_instance` 是表内槽号。每个视图序号在其 epoch 内维护独立表，`instance_base_version = 0` 将逻辑表清零后应用更新，非零值必须匹配该表当前的 `instances_version`。增量可扩容，容量上限为 1,048,576 个槽。`instances_version` 必须非零。普通完整数组调用方将扩展字段置零，继续按连续实例序号绘制。

设置 `RN_FRAME_TERRAIN_VISIBLE_IDS` 时，连续的 24 B 可见项数组后紧跟等长的 8 B `rn_terrain_draw_ids` 数组。每对编号均为 MC 的 `base_vertex` 与 `first_instance`。后者为 `UINT32_MAX` 表示该可见项在本次 MC 遍历没有对应绘制，覆盖路径跳过该项。两段共享同一可见集版本与批次负载寿命。读取绘制编号的层同时设置对应的 `RN_FRAME_TERRAIN_COMPAT_*` 与 `RN_FRAME_TERRAIN_LOGICAL_*` 标志。

`ExecuteWorld`（Opcode 19）共 16 B，命令头后为本批世界帧数组索引及保留字段。锚点与数组一一对应，按索引递增。每条 `rn_world_frame_desc` 为 448 B，包含阶段标志、渲染区域、主颜色与主深度附件、具名附件、全屏辅助绑定，以及指向视图、驻留地形、动态几何、实例批和保序项的描述符切片。

`rn_world_state` 为 352 B。三张矩阵按列存放，随后依次写入相机整块坐标与标志、块内偏移与部分 tick、雾和环境数据。实例批的上传偏移从独立的 `instance_uploads` 起算，绑定和网格 run 分别使用 48 B 和 16 B 条目。[协议布局](../../native/include/raynium/bridge.h) · [Java 写入](../../src/client/java/dev/raynium/client/renderpearl/WorldFrameRecording.java)

v2 材质管线的 48 B `rn_world_binding` 在偏移 25 的 `format` 字节中编码纹理绑定的采样标志。低 6 位保存采样状态，高 2 位按 0 至 3 表示 2D、2DArray、Cube、CubeArray。缓冲绑定使用同一字节保存其原有格式。偏移 28 的 `routing` 编码反射信息。低 16 位是逻辑组号，高 16 位是配对采样器的绑定号加一；高位为零表示该资源无需单独绑定采样器。[Java 编码](../../src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java) · [即时绘制解码](../../native/src/tape/immediate_draw.cpp)

## Java 包装与所有权

创建纹理、缓冲、查询池与管线时取得所属 renderer 的不透明资源指针。Java 将地址写入 64 位字段。无论输入字节采用复制还是借用，调用方都须持有命令和视图引用的资源直至批次消费。`CommandTape` 通过每批的 `tapeId` 和资源戳记去重保活引用，允许先录制、再关闭 Java 资源、最后提交。命令带存储、受控地形视图和外部视图的空闲队列各保留至多两项，每项堆外容量上限为 16 MiB，引用另有槽数上限。录制时逐字段写入协议记录。大于 16 MiB 的流连续 120 次重置时用量低于容量四分之一会释放底层存储，地形帧存储按每次预留量执行相应回收。

批次入队时，Java 将正序号绑定到 Fence，并为该批创建 `InFlightBatch` 接管提交、完成和回收回调列表。`Storage` 获得新的空回调列表。消费水位到达后释放录制存储及资源保活引用，提交水位触发提交回调，完成水位触发读回回调和瞬态资源回收。在途 GPU 对象由 native 持有。可复用的 `PendingSubmit` 在回调重入期间独占提交结果，公开的 `SubmitResult` 保存不可变快照。未入队的批次逆序撤销地形驻留变更。

`rn_wait_submit` 返回真实完成值，支持轮询、限时和无限等待。可读映射与回调按已完成的序号对外发布。提交、等待、查询同步与排空在返回前将已发布的读回字节复制到前端映射。非设备丢失的终态保留最后完整完成批次的查询、截图与只读映射，设备丢失态保留最后完整完成批次的查询与已复制到前端的只读映射（颜色截图随设备丢失失效），关闭仍可释放句柄。`rn_flush_renderer` 排空呈现并返回最近呈现结果。直接关闭健康的 Java renderer 时，它先排空尚未观察到完成的在途批次，在映射仍可读时派发完成回调。

## 构建身份与 payload

`native/CMakeLists.txt` 用独立 binary 目录将锁定 RadRay 作为源码子工程引入，运行库链接上游 `RadRay::runtime` 静态库，另静态链接 `RadRay::shader` decoder；依赖传递到 render/core，导出清单由 tools/native.py 校验。
Windows x86_64 的 Debug 固定 `/MTd`，Release 固定 `/MT`，bridge、RadRay 和所有链接的依赖必须匹配对应配置的 CRT。
Debug 使用 Raynium 显式准备的独立依赖前缀，Release 使用 RadRay 与所选编译器匹配的 `staticcrt` 三元组。clang-cl 与 MSVC 分别保存依赖、CMake 输出与 stage 快照。默认受管源码的版本由锁文件约束，本地覆盖和 dirty 源码可用于开发，分发要求锁定版本的干净源码。
CMake 拒绝不匹配的 CRT/依赖配置，bridge 编译期拒绝动态 CRT并断言 Debug/Release 的 STL iterator 等级分别为 2/0。
Windows 两配置都通过 whole-archive 链接静态 mimalloc，随包编译器 `dxcompiler.dll` 独立于主库。Debug 的 mimalloc 使用 `MI_OVERRIDE=OFF`，
保留显式 `mi_*` 分配，普通 CRT/new/delete 使用 Debug CRT；Release 保留 `MI_OVERRIDE=ON` 静态覆盖。
bridge 不包含重复的 new/delete 替换头。
Native 运行库、工具和测试直接使用锁定 RadRay 的 `radray/types.h` 导出的容器及相关类型。
`radray::string`、`radray::vector`、map/set 及哈希容器通过 `radray::allocator` 使用 `mi_stl_allocator`。
`radray::array`、智能指针及 `make_shared` / `make_unique` 是标准库的重导出，不额外指定 allocator；其动态分配遵循当前 CRT 与静态覆盖配置。
没有对应导出的 `std::span`、`std::string_view`、`std::pair`、`std::tuple` 等类型及标准算法继续使用标准库。
原生辅助库通过 runtime 的私有函数表查询外部围栏能力、导入或导出句柄。RadRay 返回的诊断字符串由创建它的运行库释放，跨模块只传递状态、设备标识和资源句柄。
配置阶段不恢复依赖，发布要求锁定提交的干净 Release 源码。当前未实现 RadRay 安装包消费模式。

Linux x86-64 的 GCC 与 Clang 使用各自的 Debug/Release 静态前缀，配置标记为 `gnu`。静态依赖和 RadRay 使用 PIC，mimalloc 使用局部动态 TLS 并关闭全局分配符号覆盖。GCC 使用 `-fno-gnu-unique`。主库使用隐藏可见性和链接器版本脚本。stage 用 `nm -D` 与 `readelf` 校验全部 34 个 ABI 导出、零 GNU unique 绑定，以及主库和 DXC 的系统库依赖。Windows 对应使用 `dumpbin /exports` 与 `/dependents`，分别检查主库静态 CRT 和 DXC 的动态导入。

Schema 2 的 `files`、`companions`、`licenses` 分别保存主库、DXC、许可证的相对路径、长度与 SHA-256。`rn_query_abi.flags` 的 bit 0 表示 RadRay 有本地修改，bit 1 标识 Windows 静态 CRT，bit 2 标识 mimalloc。build ID 汇总源码、配置、工具链及 Linux 桌面协议开关，清单摘要标识整个快照。

| 平台 | 主库 | 按需加载的编译器 |
| --- | --- | --- |
| `windows-x86_64` | `rayniumruntime.dll` | `dxcompiler.dll` |
| `linux-x86_64` | `librayniumruntime.so` | `libdxcompiler.so` |

`build/native/stage/<platform>/<toolchain>/<Config>/current.json` 指向经过校验的 `<manifest-sha256>/` 快照，其中包含 `native-manifest.json`、两份动态库与 `licenses/`。收集许可证时，如果把工作树的 CRLF 还原为 LF 后与 Git 索引逐字节相同，stage 使用索引中的字节计算长度和摘要。其余文件按工作树原样收录。JAR 按 `natives/<platform>/` 存放清单与二进制，公共许可证位于 `META-INF/licenses/raynium-native/`。Windows 的 PDB 保存在本地构建目录。

## 加载流程

loader 的选择顺序为：显式开发目录 `-Draynium.native.dir=...`，否则读取 mod JAR 中的 payload 并检查平台。开发目录无效时直接报告具体路径，不回退到旧内置版本。

两条来源共用后续流程：

1. 读取 manifest，确认 JVM 架构、ABI 和配置。
2. 对清单原始字节计算 SHA-256，以此确定游戏目录下的 `.raynium/natives/<platform>/<manifest-sha256>/` 和对应文件锁。
3. 持锁校验已有副本。首次加载时，将动态库和清单写入临时目录，核对各文件的大小和摘要后发布。许可证保存在 stage 或 JAR 内。
4. 后端加载阶段检查游戏 JVM native access 权限，使用规范化的绝对路径，Windows 路径转成扩展路径（含 UNC），使用 `SymbolLookup.libraryLookup(String, Arena)` 加载 bridge；保留长路径前缀，避免 Path 重解析后触发 Windows 路径长度限制。
5. 先调用版本入口核对 ABI 33，再用 `rn_query_abi` 检查布局与构建身份。
6. 游戏后端在 `loadLibrary` 中创建环境，`createDevice` 创建 runtime 与 renderer。`createSurface` 从 SDL 窗口取得协议对应的借用句柄，首次配置表面时才创建交换链。

所有内容路径落在 loader 自己的根目录内，只接受对应平台的固定库名并验证大小和哈希。已有损坏缓存直接报错，不覆盖、不删除；暂未实现旧缓存自动清理。

开发也加载内容副本，而不是直接加载 linker 输出目录中的 DLL。Windows 占用已加载 DLL 时，这样仍能重编译新的 bridge；重启客户端后加载新 build。Java 热更新不能替代 native ABI 或 DLL 的重新加载。

### 原生库的依赖搜索与卸载

Windows 主 DLL 使用绝对路径，并不保证其间接依赖会自动从同目录找到。Windows 对依赖 DLL 的搜索和进程已加载模块仍有独立规则。[Windows DLL 搜索顺序](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-search-order)

Windows 主库静态链接 RadRay、CRT 和 mimalloc，系统及驱动提供其余图形依赖。随包 DXC 的动态运行库依赖由 stage 单独检查。
没有 mimalloc/redirect DLL、Fabric preLaunch 分配器加载器或进程级 CRT 重定向。静态分配器随 bridge 加载与卸载；所有 native owner 必须先关闭。

不通过修改进程全局 PATH 或 SetDllDirectory 来影响其他 Minecraft 模组。当前没有为不同模组的同名 DLL 提供版本隔离机制。

`rn_init_env` 保存已校验的编译器绝对路径。`rn_compile_shader_pack` 首次编译时才创建 RadRay 编译客户端；`rn_destroy_env` 等待在途编译后释放模块。预编译包与松散 HLSL 缓存的加载见 [Shader pack](shader-pack.md)。

Linux 的主库可随 FFM Arena 关闭而卸载。主库与测试围栏各自的静态 mimalloc 在模块卸载时归还保留的虚拟地址空间。在线编译在专用线程同步执行。该线程通过 Linux seccomp 保留调用进程的信号处理器，允许 DXC 查询处理器设置。内核拒绝安装过滤器时，本次编译失败并记录 errno。首次编译后，锁定的上游 DXC 含有 GNU unique 符号，glibc 可继续保留其映像。测试使用 `RTLD_NOLOAD` 探测模块，每次命中立即用 `dlclose` 归还探测引用。
