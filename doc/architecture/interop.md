> - 适用: 修改 C ABI、FFM、native payload 和加载寿命
> - 权威: 本文维护跨语言、内存所有权与加载契约；操作步骤见构建指南
> - 锚点: `native/include/raynium/bridge.h`, `native/src/bridge.cpp`, `src/client/java/dev/raynium/bridge/*.java`, `src/client/java/dev/raynium/client/renderpearl/RayniumGpuBackend.java`, `tools/native.py`

# 互操作与加载

Java 25 用 FFM 的 `SymbolLookup.libraryLookup` 加载 `rayniumruntime.dll`。当前 ABI 为 30，共有 36 个导出入口，包含原生着色器编译、挂载、材质原型注册与释放、世界管线注册与选择、窗口交换链输出、常驻网格及异步像素读回。
设备、帧槽与完成序号见 [Native runtime](native-runtime.md)，操作入口见[构建与测试](../guide/build-test.md)。

## 当前 C ABI

Java 在解析其余导出前调用 `rn_get_abi_version` 核对版本。随后通过 `rn_query_abi` 取得构建身份和布局，将 build ID、指针宽度、编译配置等与清单及 JVM 比对。入口签名以 `bridge.h` 为准，FFM 按固定宽度和 8 字节对齐构建命令记录。设备与资源句柄只在所属 renderer 和所属线程使用。运行时 downcall 按具体签名使用 `invokeExact`。renderer 复用提交、等待、截图查询信息槽和缓冲创建的描述符及输出槽，先取出返回值，再发布完成回调。地形视图和映射脏区间的暂存按需扩缩。
`rn_upsert_model_mesh` 在调用期间复制 24 B/顶点的四边形网格，向 `out_page_id` 写入所在顶点页号。Java 分配从 16 开始的用户句柄，使用 `rn_remove_model_mesh` 退役网格。1 和 2 分别标识内建粒子和阴影单位四边形，3 至 15 保留。

`rn_register_material` 从该 renderer 当前已接受的包组中按 shader ID 注册，返回非零 64 位句柄。前端按调用顺序移交包替换、注册和释放操作。C 调用方在引用该句柄的批次被消费后调用 `rn_destroy_material`。Java 的 `NativeMaterial.close()` 立即关闭录制入口，最后一条引用它的命令带被消费或丢弃时才发出 native 释放。GPU 资产随安全帧槽退役。[材质与包版本](shader-pack.md#v2-资源包与松散-hlsl)

`rn_intern_tag` 在渲染工作线程上将 UTF-8 文本登记到 shader 包使用的同一张 `MaterialTagTable`。键和值均可登记，区分大小写。非零的 32 位 ID 仅属于创建它的 renderer，在资源包重载后保持有效。

`rn_register_world_renderer` 在工作线程上复制完整的 Pass 表，成功后才能通过 `rn_set_active_world_renderer` 按 ID 切换。每个 renderer 各自持有注册表。切换按工作线程的批次顺序生效，Java 设备入口在切换前提交当前命令带。

`rn_texture_desc.flags` 的 `RN_TEXTURE_FRAME_LOCAL` 要求二维、单层、单 mip 的可渲染附件。该句柄只保存描述符，每个 native 帧图首次引用时各自创建 RDG 纹理。命令带可以读写、采样和复制它，内容仅在该批内有效。立即上传入口要求有持久 GPU 存储的纹理。[纹理实现](../../native/src/resource_uploads.cpp)

## 提交布局

| 结构 | Windows x64 大小 | 内容 |
| --- | ---: | --- |
| `rn_world_renderer_desc` / `rn_world_pass_ref` | 32 / 16 B | 注册描述含 ID、Pass 数量、数组地址和步长。数组项保存种类（0 Draw、1 Blit、2 Compute）和描述符地址。调用方也可传 24 B 的注册描述，此时数组元素是连续的 Draw 描述符。 |
| `rn_world_draw_pass_desc` | 48 B | LightMode、事件值、默认 Pass 标志、队列区间、层掩码和标签数。偏移 40 指向连续的必需、排除、接管标签对，每对 8 B。 |
| `rn_world_image_pass_desc` / `rn_world_image_input` | 80 / 32 B | Blit 和 Compute 共享事件值、shader ID、LightMode、变体、关键词掩码、输出纹理名和输入数组。每个输入以反射绑定名指定纹理名或常量字节。Compute 另指定输出绑定名及三个方向的工作组数量。工作线程在注册返回前复制字符串、数组和常量。 |
| `rn_env_desc` / `rn_shader_pack_compile_desc` / `rn_shader_pack_bytes` | 24 / 48 / 16 B | 环境描述在偏移 16 传入 UTF-8 编译器绝对路径。编译描述借用 JSON、内存源数组、包含目录及输出路径直至调用返回。挂载数组的每项记录包地址和字节数。 |
| `rn_renderer_desc` / `rn_renderer_srp_desc` | 24 / 40 B | `rn_create_renderer` 按 `struct_size` 区分两种布局。扩展结构在偏移 24、32 传入初始 v2 包的指针和字节数。基础结构的包地址和长度同时为零时，地形与默认上屏均从初始 v2 包取材质。显式提供 v1 包时走兼容创建入口。包字节只借用至调用返回。 |
| `rn_pipeline_desc` / `rn_material_pipeline_desc` | 40 / 72 B | 扩展结构在偏移 40、48、56、64 传入材质句柄、模式、变体和 Pass 掩码。给定句柄时，管线持有该材质版本的独立引用。句柄为零时，基础结构的 `program` 和 `shader_pack` 指定 shader ID 与 v2 包快照。两种形式均可在首次绘制前注册，管线销毁后在安全帧槽退役其资产。 |
| `rn_abi_info` / `rn_device_info` | 240 / 600 B | 构建身份与真实设备的限制、特性和时间戳标定。末尾偏移 592 的 64 位字段 `host_coherent_atom_size` 给出主机缓存同步的原子大小。Java 对超出有符号范围的无符号容量做饱和转换。 |
| `rn_terrain_view_desc` | 344 B | epoch、网格变更、可见项、实例、可见集/实例原点/完整实例三组版本号、相机、变换、雾以及实例槽号数组、逻辑容量、增量基准版本，以及偏移 336、340 的无符号当前时间与淡入时长（毫秒）；支持 `RN_FRAME_REUSE_VISIBLE`/`RN_FRAME_REUSE_INSTANCES` 视图复用标志。批次中可以有多个视图。 |
| `rn_instance` | 16 B | 三个有符号区块原点坐标，偏移 12 的 `uint32_t fade_start_ms` 保存进程相对毫秒编码。零表示全可见。 |
| `rn_mesh_update` / `rn_terrain_mesh_layout` | 32 / 72 B | 网格更新句柄、顶点指针与必填的预分析布局头，包含每组 quad 计数、包围盒及多面组 3 位线框组号。 |
| `rn_batch_desc` | 128 B | 命令、传输字节、实例字节、脏映射区间、视图数组、surface、测量开关，以及按命令顺序登记的截图编号与时间戳写入。描述符、视图头、脏区间和两组登记项在返回前复制。默认复制负载。设置 `RN_BATCH_BORROW_POOLED` 时，调用方须保持命令、上传数据及视图引用的数组和字节地址有效、内容不变，直至 `consumed_sequence` 达到该批序号。 |
| `rn_submit_result` | 56 B | 偏移 0 为本批入队序号，偏移 8 为完整进度快照。 |
| `rn_wait_result` / `rn_query_sample` | 48 / 16 B | 进度快照保存消费、提交、完成水位，累计呈现帧数，交换链代数、恢复态、最近呈现结果与终态位。查询样本保存提交序号与设备 ticks。 |
| `rn_batch_telemetry` | 232 B | 单个测量批次的序号、GPU 样本有效位与耗时、四项 CPU 时间和 176 B 的帧指标。尾部 80 B 按槽记录索引、线性初始分配字节、线性溢出与 scratch 扩容各自的次数和字节，以及 staging 和动态上传页各自的已用字节与容量。`rn_drain_telemetry` 按序弹出记录。 |
| `rn_mapped_range` / `rn_capture_info` | 24 / 32 B | 待刷新缓冲区间、颜色截图的尺寸与紧凑行距。对标记 `RN_BUFFER_FENCE_ROTATED` 的缓冲，调用方须等到最后一次使用该区间的 GPU 批次达到 `completed_sequence`，才能重写同一区间。 |

设置 `RN_FRAME_INSTANCE_POOL` 时，`instances[i]` 写入 `instance_slots[i]`，两数组长度均为 `instance_count`。可见项的 `first_instance` 是表内槽号。每个视图序号在其 epoch 内维护独立表，`instance_base_version = 0` 将逻辑表清零后应用更新，非零值必须匹配该表当前的 `instances_version`。增量可扩容，容量上限为 1,048,576 个槽。`instances_version` 必须非零。普通完整数组调用方将扩展字段置零，继续按连续实例序号绘制。

设置 `RN_FRAME_TERRAIN_VISIBLE_IDS` 时，连续的 24 B 可见项数组后紧跟等长的 8 B `rn_terrain_draw_ids` 数组。每对编号均为 MC 的 `base_vertex` 与 `first_instance`。后者为 `UINT32_MAX` 表示该可见项在本次 MC 遍历没有对应绘制，覆盖路径跳过该项。两段共享同一可见集版本与批次负载寿命。读取绘制编号的层同时设置对应的 `RN_FRAME_TERRAIN_COMPAT_*` 与 `RN_FRAME_TERRAIN_LOGICAL_*` 标志。

`commands` 中的 Opcode 16（`InstancedGeometry`）携带 64 B 命令头、48 B/项的绑定、16 B/run 的网格与实例区间，以及按 8 字节对齐的 Push Constant。实例偏移从独立的 `instance_uploads` 起算。地形之外的纹理与缓冲传输使用 `uploads`。原生解码核对槽 1 的实例步长和实例区间。

世界流命令在同一批次内引用数据。Opcode 19 和 20 包围采集段。Opcode 22 携带队列、层掩码和随后各 8 B 的标签键值对。Opcode 23 更新后续绘制的来源。Opcode 24 和 25 紧随对应的普通或实例化绘制，保存同一几何在原版家族 URP Pass 下的管线与反射绑定。Opcode 21 依次保存光栅附件、必需标签、排除标签及 24 B 尾部。尾部六个无符号 32 位字段依次为流序号、队列下界、队列上界、层掩码、必需标签数和排除标签数。一个批次可多次执行已关闭的采集段。[命令解码](../../native/src/command_tape.cpp)

Opcode 26 打开世界节点并指定主附件，28 按角色登记该节点的附加附件，27 结束节点并调度所选管线。可选的 Opcode 29 由 8 B 命令头和 352 B 的 `rn_world_state` 组成，每个节点至多写一次。三张矩阵按列存放，随后依次写入相机整块坐标与标志、块内偏移与部分 tick、雾和环境数据。[协议布局](../../native/include/raynium/bridge.h) · [Java 写入](../../src/client/java/dev/raynium/client/pipeline/WorldViewState.java)

Opcode 30 占 16 B，在命令头后用两个 `int32` 给出本次处理的事件值闭区间。已扩展的原版节点先写空区间 `[1, 0]`，随后在对应 MC 回调处发出有效区间。记录可出现在节点顶层或几何采集流内。后者将同一附件上的绘制分成前后两段，扩展 Pass 在两段之间执行。[事件与节点重放](native-runtime.md#即时绘制与地形)

v2 材质管线的 48 B 绑定记录在偏移 28 处编码反射信息。低 16 位是逻辑组号，高 16 位是配对采样器的绑定号加一；高位为零表示该资源无需单独绑定采样器。[Java 编码](../../src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java) · [即时绘制解码](../../native/src/immediate_draw.cpp)

## Java 包装与所有权

创建纹理、缓冲、查询池与管线时取得所属 renderer 的不透明资源指针。Java 将地址写入 64 位字段。无论输入字节采用复制还是借用，调用方都须持有命令和视图引用的资源直至批次消费。`CommandTape` 通过每批的 `tapeId` 和资源戳记去重保活引用，允许先录制、再关闭 Java 资源、最后提交。命令带存储、受控地形视图和外部视图的空闲队列各保留至多两项，每项堆外容量上限为 16 MiB，引用另有槽数上限。录制时逐字段写入协议记录。大于 16 MiB 的流连续 120 次重置时用量低于容量四分之一会释放底层存储，地形帧存储按每次预留量执行相应回收。

批次入队时，Java 将正序号绑定到 Fence，并为该批创建 `InFlightBatch` 接管提交、完成和回收回调列表。`Storage` 获得新的空回调列表。消费水位到达后释放录制存储及资源保活引用，提交水位触发提交回调，完成水位触发读回回调和瞬态资源回收。在途 GPU 对象由 native 持有。可复用的 `PendingSubmit` 在回调重入期间独占提交结果，公开的 `SubmitResult` 保存不可变快照。未入队的批次逆序撤销地形驻留变更。

`rn_wait_submit` 返回真实完成值，支持轮询、限时和无限等待。可读映射与回调按已完成的序号对外发布。提交、等待、查询同步与排空在返回前将已发布的读回字节复制到前端映射。非设备丢失的终态保留最后完整完成批次的查询、截图与只读映射，设备丢失态保留最后完整完成批次的查询与已复制到前端的只读映射（颜色截图随设备丢失失效），关闭仍可释放句柄。`rn_flush_renderer` 排空呈现并返回最近呈现结果。直接关闭健康的 Java renderer 时，它先排空尚未观察到完成的在途批次，在映射仍可读时派发完成回调。

## 构建身份与 payload

`native/CMakeLists.txt` 用独立 binary 目录将锁定 RadRay 作为源码子工程引入，DLL 链接上游 `RadRay::runtime` 静态库，另静态链接 `RadRay::shader` decoder；依赖传递到 render/core，导出清单由 tools/native.py 校验。
Windows x86_64 的 Debug 固定 `/MTd`，Release 固定 `/MT`，bridge、RadRay 和所有链接的依赖必须匹配对应配置的 CRT。
Debug 使用 Raynium 显式准备的独立依赖前缀，Release 使用 RadRay 的 `windows-x64-msvc-staticcrt` 三元组。默认受管源码的版本由锁文件约束，本地覆盖和 dirty 源码可用于开发；分发要求锁定版本的干净源码。
CMake 拒绝不匹配的 CRT/依赖配置，bridge 编译期拒绝动态 CRT并断言 Debug/Release 的 STL iterator 等级分别为 2/0。
两配置都通过 whole-archive 链接静态 mimalloc，随包编译器 `dxcompiler.dll` 独立于主库。Debug 的 mimalloc 使用 `MI_OVERRIDE=OFF`，
保留显式 `mi_*` 分配，普通 CRT/new/delete 使用 Debug CRT；Release 保留 `MI_OVERRIDE=ON` 静态覆盖。
bridge 不包含重复的 new/delete 替换头。
Native 运行库、工具和测试直接使用锁定 RadRay 的 `radray/types.h` 导出的容器及相关类型。
`radray::string`、`radray::vector`、map/set 及哈希容器通过 `radray::allocator` 使用 `mi_stl_allocator`。
`radray::array`、智能指针及 `make_shared` / `make_unique` 是标准库的重导出，不额外指定 allocator；其动态分配遵循当前 CRT 与静态覆盖配置。
没有对应导出的 `std::span`、`std::string_view`、`std::pair`、`std::tuple` 等类型及标准算法继续使用标准库。
配置阶段不恢复依赖，发布要求锁定提交的干净 Release 源码。当前未实现 RadRay 安装包消费模式。

stage 使用 `dumpbin /exports` 核对主库导出，使用 `/dependents` 分别检查两项载荷。主库要求静态 CRT；伴生编译器允许其声明的 Windows 动态 CRT 导入。stage 收集两者的许可证和依赖信息，验证完整快照后发布 `current.json`。
Schema 2 清单的 `files` 保存 `rayniumruntime.dll`，`companions` 保存 `dxcompiler.dll`。每项均记录相对路径、大小与 SHA-256。清单还记录平台、布局、构建配置、工具链、RadRay 构建身份与许可证。
身份 flags 中 bit 0 表示 RadRay 工作树有改动，bit 1（static CRT）和 bit 2（mimalloc）描述主库。loader 接受 Debug/MTd 或 Release/MT 快照。
build ID 来自 native/RadRay（含 `modules/runtime/`）源码及配置/工具链指纹；DLL SHA-256 标识实际二进制，manifest SHA-256 标识内容快照，三者用途不同。
哈希用于一致性检查，不等于来源认证。

```text
build/native/stage/windows-x86_64/<Debug|Release>/
  current.json
  <manifest-sha256>/
    native-manifest.json
    rayniumruntime.dll
    dxcompiler.dll
    licenses/<dependency>/...
```

JAR 中 DLL/manifest 位于 `natives/windows-x86_64/`，许可证位于 `META-INF/licenses/raynium-native/`。
不打包 PDB、import/static lib、SDK 全目录或本机绝对路径配置；PDB 保存在本地构建目录。
平台匹配依据 JVM 的 OS/架构，当前接受 Windows 的 `amd64/x86_64`。

## 加载流程

loader 的选择顺序为：显式开发目录 `-Draynium.native.dir=...`，否则读取 mod JAR 中的 payload 并检查平台。开发目录无效时直接报告具体路径，不回退到旧内置版本。

两条来源共用后续流程：

1. 读取 manifest，确认 JVM 架构、ABI 和配置。
2. 对清单原始字节计算 SHA-256，以此确定游戏目录下的 `.raynium/natives/windows-x86_64/<manifest-sha256>/` 和对应文件锁。
3. 持锁校验已有副本。首次加载时，将 DLL 和清单写入临时目录，核对 DLL 大小、DLL 与清单的摘要后发布。许可证保存在 stage 或 JAR 内。
4. 后端加载阶段检查游戏 JVM native access 权限，将规范化的绝对路径转换为 Windows 扩展路径（含 UNC），使用 `SymbolLookup.libraryLookup(String, Arena)` 加载 bridge；保留长路径前缀，避免 Path 重解析后触发 Windows 路径长度限制。
5. 先调用版本入口核对 ABI 30，再用 `rn_query_abi` 检查布局与构建身份。
6. 游戏后端在 `loadLibrary` 中创建环境，`createDevice` 创建 runtime 与 renderer。`createSurface` 从 SDL 窗口取得 HWND，首次配置表面时才创建交换链。

所有内容路径落在 loader 自己的根目录内，只接受固定 DLL 文件名并验证大小和哈希。已有损坏缓存直接报错，不覆盖、不删除；暂未实现旧缓存自动清理。

开发也加载内容副本，而不是直接加载 linker 输出目录中的 DLL。Windows 占用已加载 DLL 时，这样仍能重编译新的 bridge；重启客户端后加载新 build。Java 热更新不能替代 native ABI 或 DLL 的重新加载。

### DLL 的依赖搜索

主 DLL 使用绝对路径，并不保证其间接依赖会自动从同目录找到。Windows 对依赖 DLL 的搜索和进程已加载模块仍有独立规则。[Windows DLL 搜索顺序](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-search-order)

主库静态链接 RadRay、CRT 和 mimalloc，系统及驱动提供其余图形依赖。随包 DXC 的动态运行库依赖由 stage 单独检查。
没有 mimalloc/redirect DLL、Fabric preLaunch 分配器加载器或进程级 CRT 重定向。静态分配器随 bridge 加载与卸载；所有 native owner 必须先关闭。

不通过修改进程全局 PATH 或 SetDllDirectory 来影响其他 Minecraft 模组。当前没有为不同模组的同名 DLL 提供版本隔离机制。

`rn_init_env` 保存已校验的编译器绝对路径。`rn_compile_shader_pack` 首次编译时才创建 RadRay 编译客户端；`rn_destroy_env` 等待在途编译后释放模块。预编译包与松散 HLSL 缓存的加载见 [Shader pack](shader-pack.md)。
