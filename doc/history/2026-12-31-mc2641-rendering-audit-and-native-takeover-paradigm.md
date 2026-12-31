# Minecraft 26.4.1 渲染架构实证调查与全权原生接管范式（防漂移基准规范）

- **记录日期**：2026-12-31
- **目标版本**：Minecraft `26.4.1` / Fabric Loader `0.20.1` / Fabric API `0.169.5+26.4.1` / Java `25` / C++`20`
- **原生技术栈**：`luciora-runtime`（`RadRay` RHI + `LuisaCompute` + 独立 `VMA` + `VK_NV_low_latency2`）
- **文档性质**：架构基石与防认知漂移主规范（完整收录原版源码级数据与调度实证、接管方案红蓝对抗推演、六大核心范式决策、跨语言 ABI 协议及模块化调整指南）

---

## 目录

- **第一卷：Minecraft 26.4.1 原版渲染架构实证基准（数据结构 + 调度算法）**
  - 1.1 三层解耦总体结构
  - 1.2 显存上传三通道与 `TlsfAllocator` 子分配器精确机制
  - 1.3 区块地形 `UberGpuBuffer`：Vertex Pulling 与 Section 内 `BakedQuad` 去重二进制布局
  - 1.4 12 类动态 `FeatureRenderer` 与交错顶点格式全表
  - 1.5 环境几何（天空静态 VBO、云层 3B/面 UTB）与 GPU 内生动态纹理（图集动画、光照贴图、`GuiItemAtlas`）
  - 1.6 全局与逐绘制 `std140` Uniform 缓冲精确布局表
  - 1.7 单帧完整调度链路、`FrameGraphBuilder` 与 5-Subpass OIT 管线
  - 1.8 原版 RenderPearl Vulkan 后端的三大底层硬件约定
- **第二卷：架构演进、红蓝对抗推演与决策权衡记录**
  - 2.1 四级接管切口的演进脉络（L1 → L2 → L3 → L4）
  - 2.2 对抗推演一：截断 `Minecraft.renderFrame` 时不可违背的 6 项隐式主线程契约与死锁闭环
  - 2.3 对抗推演二：2D UI 离屏透明底合成在混合数学上的失效证明
  - 2.4 对抗推演三：Java 细粒度穿插编排 + 借用原版 RHI 面临的 4 堵不可约简硬墙
  - 2.5 `/grill-me` 六大核心分支决策对账表（为什么选当前路、放弃项的代价是什么）
- **第三卷：硬件主权、零显存转发壳 RHI 与加载期静态资产导出规范**
  - 3.1 Java 字节码侵入红线（单点 `MinecraftMixin` + 退役 5 个 `Vulkan*Mixin` + 只读 `@Accessor` / `AccessWidener`）
  - 3.2 `LucioraGpuBackend` 与 `LucioraForwardingGpuDevice` 逐方法转发与空桩（No-op Stub）规范
  - 3.3 C++ `luciora-runtime` 独占 `VkInstance` / `VkDevice` / `VmaAllocator` / `VkSwapchainKHR`（含 HDR10 与 Reflex 状态机）
  - 3.4 加载与 `F3+T` 重载期静态资产导出协议（Bindless PBR 材质库、`BlockStateModel` 原型池、`ModelPart` 刚体骨骼树与静态子 BLAS）
- **第四卷：逐帧 `FramePacket` 语义协议、长尾特效、全周期 UI 原生管线与调整指南**
  - 4.1 自定义 `Minecraft.renderFrame` 标准帧时序与主线程保活序列
  - 4.2 无共享线性堆外 `FramePacket` 内存 ABI 与单线程/双线程演进边界
  - 4.3 体素世界增量同步协议（`LucioraLevelExtractor` 脏监听、`PalettedContainer` 与 `DataLayer` 传输）
  - 4.4 95% 主力动态对象协议（`Model.setupAnim` 骨骼 `TRS` 数组、解析 3D Motion Vector 推导、手持物与粒子流）
  - 4.5 5% 长尾特殊对象纯语义协议与 C++ 原生重实现方案（世界文字、悬链线/抛物线、光束/闪电、`VoxelShape` 选框）
  - 4.6 全周期 2D UI 与界面内 3D 图标原生合成管线（`GuiRenderState` 分层遍历、高速模糊、6 类混合着色器与 HDR Paper-White 映射）
  - 4.7 多 Mod 并存行为矩阵与未来局部决策调整指南

---

## 第一卷：Minecraft 26.4.1 原版渲染架构实证基准（数据结构 + 调度算法）

### 1.1 三层解耦总体结构

核对 `minecraft-clientOnly-26.4.1-sources.jar` 与内置 `assets/minecraft/shaders/` 可确认，26.4.1 已彻底废除早期 OpenGL 全局状态机，演进为严格的三层架构：

1. **高层状态提取与业务渲染器 (`net.minecraft.client.renderer` / `net.minecraft.client.gui.render`)**
   - 核心原则是 **Extract–Render 状态隔离**：在帧前半段的 `GameRenderer.extract()` 中，由 `LevelExtractor` 和 `Gui` 从可变的游戏世界对象（`ClientLevel`、`Entity`、`BlockEntity`、`ParticleEngine`、`Screen`、`Hud`）一次性提取出不可变/帧内独占的数据快照树 `GameRenderState`（下辖 `WindowRenderState`、`OptionsRenderState`、`LightmapRenderState`、`LevelRenderState`、`GuiRenderState`）。
   - 帧后半段的 `GameRenderer.render()` 原则上只消费 `GameRenderState`，通过 `SubmitNodeStorage` → `FeatureRenderDispatcher`（12 类特征渲染器）、`SectionRenderDispatcher`（异步区块编译器）和 `GuiRenderer` 生成 GPU 缓冲与绘制指令。
2. **中层帧图、资源池与着色器反射 (`com.mojang.blaze3d`)**
   - `FrameGraphBuilder` 负责对世界渲染 Pass 做有向无环图（DAG）死节点剔除、拓扑排序，并借助 `CrossFrameResourcePool(3)` 自动按虚拟资源生命周期租借与回收瞬态 `RenderTarget`。
   - `PipelineBuilder` 调 `GlslCompiler` 将资源包内的 `#version 330` GLSL 编译为 SPIR-V（`SPIRVModule`），通过 SPIR-V 反射自动按变量名匹配 `VertexFormatElement` 的 `location` 以及 `BindGroupLayout` 的 `descriptorSet = 0, binding = N`。
   - `UberGpuBuffer<T>` 与 `TlsfAllocator` 提供面向区块网格的显存堆二级子分配。
3. **底层显式 RHI 与图形后端 (`com.mojang.renderpearl`)**
   - `com.mojang.renderpearl.api` 定义了与图形 API 无关的 `GpuBackend`、`GpuDevice`、`GpuSurface`、`CommandEncoder`、`RenderPass`、`GpuBuffer`、`GpuTexture`、`CompiledRenderPipeline`。
   - `com.mojang.renderpearl.frontend.FrontendGpuDevice` 负责参数合法性校验、SPIR-V 静态校验（`PipelineValidator`）与 Tracy GPU 分析打点。
   - `com.mojang.renderpearl.backend.vulkan`（26 个核心类）与 `backend.opengl`（30 个核心类）提供具体实现。其中 Vulkan 后端基于 LWJGL Vulkan + VMA + SDL3 `SDLVulkan`，要求 Vulkan 1.2 核心特性（含 Timeline Semaphore）及 `VK_KHR_synchronization2`。

---

### 1.2 显存上传三通道与 `TlsfAllocator` 子分配器精确机制

原版所有 CPU → GPU 数据传输均收敛在以下三条路径：

#### 通道一：3 重环形映射缓冲 (`MappableRingBuffer` & `DynamicGpuDataStorageMapped`)
- **`MappableRingBuffer`**：内部固定创建 `BUFFER_COUNT = 3` 个 `GpuBuffer`（强制带 `USAGE_MAP_WRITE = 2` 标志）及对应的 `GpuFence[3]`。
- 在 `VulkanGpuBuffer.Direct` 中，凡带 `USAGE_MAP_READ (1) | USAGE_MAP_WRITE (2)` 的缓冲，VMA 分配标志均强制附加 `VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT`（仅写时置 `VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT = 1024`）。
- 帧内调用 `currentBuffer()` 时，若该槽位挂有上轮遗留的 `GpuFence`，先等待对应的 Timeline Semaphore 序号完成；帧内通过 `vmaMapMemory` 直接向映射指针写入数据；帧末调用 `rotate()` 记录当前 `currentSubmitIndex` 对应的 Fence 并推进 `(current + 1) % 3`。
- **`DynamicGpuDataStorageMapped<T>`**：封装在 `MappableRingBuffer` 之上。若 `usage == USAGE_UNIFORM (128)`，单个槽位步长 `blockSize` 向上对齐至硬件 `minUniformBufferOffsetAlignment`（通常 64 B 或 256 B）。支持 `lastData.equals(gpuData)` 连续同值去重（直接返回上一块的 `GpuBufferSlice`），单帧容量不足时按 2 的幂翻倍扩容并将旧环挂入 `oldBuffers` 待帧末释放。

#### 通道二：512 KB 瞬态块分配器 (`VulkanTransientMemory`)
- 服务于 `CommandEncoder.writeToBuffer()`、`writeToTexture()` 以及 `VulkanDevice.createBuffer(..., ByteBuffer data)`。
- 初始化时探测物理设备内存堆：找到容量最大的 `VK_MEMORY_HEAP_DEVICE_LOCAL_BIT` 堆，检查其是否同时具备 `HOST_VISIBLE | HOST_COHERENT`（即开启了 Resizable BAR / Smart Access Memory 的独显，或核显统一内存）：
  - **若 `useDeviceMemoryForMappedGpuStaging == true`（ReBAR 激活）**：`allocateGpuMapped` 直接从 Device-Local 堆按 **512 KB** (`BLOCK_SIZE = 524288` B) 切块并持久化 `vmaMapMemory`，CPU `memCopy` 写入后无需录制缓冲区拷贝指令。
  - **若未激活 ReBAR**：从 Host-Visible 暂存堆与 Device-Local 堆成对分配 `TransferPair`，CPU 写入暂存块，在 `endSubmit()` 时向预先挂在提交队首的 `transientMemory.commandBuffer` 批量录制整块 `vkCmdCopyBuffer` 并补一条全局内存屏障。
- 所有瞬态块在 `submit()` 完成后送入延迟 2 帧的 `DestructionQueue` 安全释放。

#### 通道三：池化暂存拷贝 (`StagedVertexBuffer` 与区块 `StagingBuffer`)
- **`StagedVertexBuffer`**：专供每帧动态重新构建的几何（世界 12 类 `FeatureRenderer`、第一人称手部、2D GUI）。内部维护三个按 **256 KB** (`BUFFER_SIZE_INCREMENT = 262144` B) 向上取整复用的 `GpuBufferPool`：
  - `stagingGpuBufferPool`（`USAGE_MAP_WRITE | USAGE_HINT_CLIENT_STORAGE | USAGE_COPY_SRC = 22`）
  - `vertexBufferPool`（`USAGE_COPY_DST | USAGE_VERTEX = 40`）
  - `indexBufferPool`（`USAGE_COPY_DST | USAGE_INDEX = 72`）
  调用 `upload()` 时，从暂存池取出一块足以容纳 `vertexBufferSize + indexBufferSize` 的缓冲，一次性映射拼入所有 `Draw` 的顶点切片与 CPU 现算的半透明 Quad 排序索引（非排序批次不生成 IBO，直接请求全局 `AutoStorageIndexBuffer`），随后录制最多 2 条 `copyToBuffer` 指令拷入当帧的设备端 VBO / IBO；帧末调用 `endFrame()` 为本帧用过的缓冲绑上 `GpuFence` 放入 `pendingRecycle`，同时直接销毁当帧未被复用的空闲池缓冲防止峰值常驻膨胀。
- **区块 `StagingBuffer`**：`SectionRenderDispatcher` 构造时申请一块最大 **64 MB** (`67,108,864` B，受 `maxTexelBufferElements * 16` 钳制) 的暂存区。在 Vulkan 后端（`writeToBufferIsSlow == false`）下实例化为 `StagingBuffer.Cpu`（64 MB 堆外 `MemoryUtil.memAlloc` 线性缓冲）：后台编译线程加 `copyLock` 调用 `tryAppend` 追加网格字节（满则自旋等待主线程排空），主线程每帧在 `uploadTerrainBuffersToGpu()` 中通过 `encoder.writeToBuffer` 拷入 `UberGpuBuffer` 的 TLSF 分配槽位，全部句柄关闭后写指针归零。

#### `TlsfAllocator` 二级显存分配器位运算细节
- **核心常量**：`FIRST_LEVEL_BIN_COUNT = 32`、`SECOND_LEVEL_BIN_LOG2 = 3`（`SECOND_LEVEL_BIN_COUNT = 8`）、`SMALL_BLOCK_SIZE = 256`、`ALIGN_SIZE = 32`、`MAX_ALLOCATION_SIZE = 512 GB`。
- **分桶映射 (`getLevelIndex(size)`)**：
  - 当 `size < 256` 时：`fl = 0, sl = size / 32`（8 个线性小桶：`0, 32, 64, ..., 224`）；
  - 当 `size >= 256` 时：令 $b = \lfloor \log_2(\text{size}) \rfloor = 63 - \text{numberOfLeadingZeros}(\text{size})$，则 `sl = (int)(size >>> (b - 3)) ^ 8`，`fl = b - 7`。
- **无循环分配 (`allocate(size, align)`)**：
  1. 若 `align` 非 2 的幂或 `align > 32`，额外追加 `align` 字节对齐余量，整体按 32 B 向上对齐为 `alignedSize`；
  2. `mappingSearch(alignedSize)`：当 `alignedSize >= 256` 时加上 `(1L << (fls(alignedSize) - 3)) - 1L` 向上进位到下一个二级子桶边界，确保命中桶内的**任意块**容量均 $\ge \text{alignedSize}$；
  3. 先查当前一级桶的二级位图：`slBitmap = secondLevelBitmap[fl] & (-1 << sl)`；若为 `0`，再查一级位图 `flBitmap = firstLevelBitmap & (-1 << (fl + 1))`（若仍为 `0` 返回 `null` 触发 `UberGpuBuffer` 新建一块 64 MB Heap），用 `numberOfTrailingZeros` 一步算出非空 `(fl, sl)`；
  4. 弹出 `freeLists[fl * 8 + sl]` 表头块，若块剩余容量超过所需槽位大小 `> 256` B（`trimBlock`），切出尾块作为新空闲块插回对应桶；最后按 `align` 计算块内对齐偏移返回 `Allocation`。
- **无循环回收 (`free(allocation)`)**：每个 `Block` 除同桶空闲链表指针（`previousFreeBlock` / `nextFreeBlock`）外，还维护同 Heap 物理地址紧邻的双向指针（`previousPhysicalBlock` / `nextPhysicalBlock`，最低位 `size & 1L` 存空闲标记）。释放时以 `O(1)` 检查前后物理邻居是否空闲，若是则先从各自旧桶摘除并与当前块合并，最后将合并后的大块一次性插回新 `(fl, sl)` 桶。当整张 Heap 仅剩单块大小等于 `totalMemorySize` 的空闲块时（`isCompletelyFree()`），`UberGpuBuffer` 销毁该 `VkBuffer` 释放显存。

---

### 1.3 区块地形 `UberGpuBuffer`：Vertex Pulling 与 Section 内 `BakedQuad` 去重二进制布局

26.4.1 的区块地形彻底放弃了传统逐顶点属性绑定，改为 **`usamplerBuffer` 纹理缓冲拉取（Vertex Pulling）+ Section 级模型面去重**。

#### 容器配置 (`SectionRenderDispatcher`)
每个 `ChunkSectionLayer`（`SOLID`、`CUTOUT`、`TRANSLUCENT`）独立持有一组 `SectionUberBuffers`：
- `vertexBuffer`：`UberGpuBuffer<SectionMesh>`，单堆 `64 MB`，对齐 `16 B`（`GpuFormat.RGBA32_UINT.blockSize()`），`usage = USAGE_UNIFORM_TEXEL_BUFFER (256) | COPY_DST (8) | COPY_SRC (16)`；
- `indexBuffer`：`UberGpuBuffer<SectionMesh>`，单堆 `32 MB`，对齐 `8 B`，`usage = USAGE_INDEX (64) | COPY_DST (8) | COPY_SRC (16)`（仅非 OIT 下的 `TRANSLUCENT` 层写入重排索引）。

#### 单 Section 缓冲内双区二进制结构 (`SectionBufferBuilder` & `PulledFormats` & `terrain.vsh`)
在 `SectionBufferBuilder.build()` 中，先连续写入该区块层的所有**面实例（前半区）**，再在末尾追加去重后的**唯一 `BakedQuad` 几何表（后半区）**。着色器通过 `BufferStartOffsets = ivec2(vertexStartIndex, bakedFaceStartIndex)`（均以 `16 B` 的 `uvec4` texel 为单位）寻址：

| 区域 | 条目步长 | 内部字节偏移 | `uvec4` Texel 映射 | 编码规则与着色器解码公式 |
| :--- | :---: | :---: | :--- | :--- |
| **前半区：逐面实例表**<br>（共 `faceCount` 项，`faceID = gl_VertexIndex >> 2`，`cornerID = gl_VertexIndex & 3`） | **32 B**<br>(`2` texels) | `0..3` | `texel[0].x` (`int`) | **`posPacked`**：方块在 `16×16×16` Section 内的局部浮点偏移 `(x, y, z)`。每轴执行 `(Math.round(f * 15.0f) + 7) & 0xFF`，按 `z << 16 \| y << 8 \| x` 打包进低 24 位；`terrain.vsh` 用 `((c & 0xFF) - 7) / 15.0f` 还原，支持 `[-7/15, 248/15]` 范围的植物随机亚格偏移。 |
| | | `4..7` | `texel[0].y` (`uint`) | **`colorPacked`**：生物群系草叶/水体染色 RGB。注意 Java 侧调用 `MemoryUtil.memPutInt(pointer + 5L, ARGB.toABGR(color))` 跨字节写入：使小端偏移 `5, 6, 7`（即 `texel[0].y` 的高 3 字节 `.yzw`）恰好落入 `R, G, B`，溢出的偏移 `8`（Alpha 字节）紧接着被 `brightnessPacked` 覆写；着色器以 `unpackUnorm(colorPacked).yzw` 提取 RGB。 |
| | | `8..11` | `texel[0].z` (`uint`) | **`brightnessPacked`**：4 个角顶点的平滑 AO × 假方向光（`CardinalLighting`）乘积明暗度，每角占 8 bit `(brightness >> (8 * cornerID)) & 0xFF`。 |
| | | `12..19` | `texel[0].w`, `texel[1].x` (`2×uint`) | **`lightCoordsPacked`**：4 个角顶点的光照贴图坐标 `UV2`，每角 16 bit（低 8 位方块光，高 8 位天空光）。角 `0, 1` 存于 `texel[0].w`，角 `2, 3` 存于 `texel[1].x`。 |
| | | `20..23` | `texel[1].y` (`int`) | **`bakedQuadIndex`**：指向后半区去重 `BakedQuad` 原型表的索引（同一区块内成百上千个同类方块面共享同一原型）。 |
| | | `24..31` | `texel[1].zw` | 保留填充（置空以凑齐 `2 × uvec4 = 32 B`）。 |
| **后半区：去重 `BakedQuad` 表**<br>（共 `uniqueQuads` 项，每项含 4 个角，每角 `32 B`） | **128 B / Quad**<br>(`32 B / Corner` = `2` texels) | `corner*32 + 0..11` | `uintBitsToFloat(bTexel[0].xyz)` | **`BakedQuad.position(corner)`**：模型空间 3D 顶点坐标 `float3 (x, y, z)`（与前半区解出的方块局部坐标相加即得 Section 内坐标）。 |
| | | `corner*32 + 12..19` | `uintBitsToFloat(bTexel[0].w, bTexel[1].x)` | **`BakedQuad.packedUV(corner)`**：方块图集纹理坐标 `float2 (u, v)`。 |
| | | `corner*32 + 20..31` | `bTexel[1].yzw` | 保留填充（12 B 未用）。 |

#### 每帧 MDI 绘制组织 (`LevelRenderer.extractSectionDrawGroups` & `ChunkSectionsToRender.DrawIndirect`)
1. 按 `(vertexUberHeapVkBuffer, customIndexUberHeapVkBuffer, indexType)` 哈希分组合并同一 `UberGpuBuffer` Heap 上的可见区块（非 OIT 半透明层则仅合并相邻同哈希批次以保持从远到近顺序）。
2. **`ChunkSectionInfo` 实例流**：向 `DynamicGpuDataStorageNonMapped`（`USAGE_VERTEX | COPY_DST`）批量写入每个待绘区块层的 **24 Bytes** 实例属性（绑定至 VBO Slot 0，`DefaultVertexFormat.CHUNK_DATA_INSTANCED`，`stepRate = 1`）：
   - `Offset 0..11`：`ivec3 ChunkPosition`（Section 世界方块原点，例如 `(chunkX*16, sectionY*16, chunkZ*16)`）；
   - `Offset 12..15`：`float ChunkVisibility`（区块上传后的时间淡入进度 `0.0..1.0`，16 格内强制置 `1.0`）；
   - `Offset 16..23`：`ivec2 BufferStartOffsets`（`(vertexStartIndex, bakedFaceStartIndex)`）。
3. **MDI 命令流**：向 `DynamicGpuDataStorageMapped`（`USAGE_INDIRECT_PARAMETERS | MAP_WRITE`）写入 **20 Bytes** 标准 `VkDrawIndexedIndirectCommand`：
   - `indexCount = faceCount * 6`，`instanceCount = 1`，`firstIndex = customIBO ? sliceOffset / indexBytes : 0`，`vertexOffset = 0`，**`firstInstance = sectionInfoDataIndex`**（利用 Vulkan `drawIndirectFirstInstance` 特性让每次间接子绘制从 VBO Slot 0 抓取对应的 `ChunkSectionInfo`）。

---

### 1.4 12 类动态 `FeatureRenderer` 与交错顶点格式全表

在 `FeatureRenderDispatcher` 中注册了全部 12 类动态世界特征渲染器：

| `FeatureRenderer` 实现类 | 承载的业务对象 | 提交数据结构 (`SubmitNode`) | 输出顶点格式 (`DefaultVertexFormat`) |
| :--- | :--- | :--- | :--- |
| `ModelFeatureRenderer` | 所有生物、玩家、盔甲、鞘翅、披风、箱子、床、旗帜、潜影盒等骨骼模型及挖掘裂纹叠加 | `RenderType`, `Pose`, `Model<S>`, `state`, `light`, `overlay`, `tint`, `uvMapping`, `decalPose` | `ENTITY` (36 B) / `ENTITY_GLINT_SPECIAL` (44 B) |
| `BlockModelFeatureRenderer` | 非地形独立方块模型（如末影人抱方块、矿车内方块、方块破坏裂纹层） | `Pose`, `RenderType`, `List<BlockStateModelPart>`, `tintLayers`, `light`, `overlay` | `ENTITY` (36 B) / `BLOCK` (28 B) |
| `MovingBlockFeatureRenderer` | 活塞推拉方块与服务端方块瞬态过渡 (`TransientBlock`) | `Matrix4f`, `MovingBlockRenderState`（含生物群系与 `LevelLightEngine` 引用） | `BLOCK` (28 B) |
| `ItemFeatureRenderer` | 地上掉落物、展示框物品、生物/玩家手持物品（含附魔流光） | `Pose`, `ItemDisplayContext`, `light`, `overlay`, `tintLayers`, `List<BakedQuad>`, `FoilType` | `ENTITY` (36 B) |
| `QuadParticleFeatureRenderer` | 所有单四边形广告牌粒子（按图集与固体/半透明分层） | `QuadParticleRenderState`（扁平数组：每粒子 12 `float` + 2 `int`） | `PARTICLE` (28 B) |
| `TextFeatureRenderer` | 告示牌文字、悬浮名字标签（含背景框与发光 8 向描边） | `Matrix4fc`, `Font.DisplayMode`, `light`, `Content` (`Text` / `StandaloneBackground`) | `POSITION_COLOR_TEX_LIGHTMAP` (28 B) |
| `ShadowFeatureRenderer` | 实体脚底贴合方块顶面的投影圆盘黑影 | `Matrix4f`, `radius`, `List<ShadowPiece>` | `ENTITY` (36 B) |
| `FlameFeatureRenderer` | 实体着火时环绕包围盒的火焰精灵序列 | `Pose`, `EntityRenderState`, `Quaternionf` | `ENTITY` (36 B) |
| `LeashFeatureRenderer` | 拴绳 24 段双面悬链线条带 | `Matrix4f`, `LeashState`（起止点、两端方块/天空光、`slack`） | `POSITION_COLOR_LIGHTMAP` (20 B) |
| `ShapeOutlineFeatureRenderer` | 准星指向方块的 `VoxelShape` 黑色/高对比轮廓线 | `Pose`, `VoxelShape`, `RenderType`, `color`, `lineWidth` | `POSITION_COLOR_NORMAL_LINE_WIDTH` (24 B) |
| `GizmoFeatureRenderer` | `F3+B` 碰撞箱、视线向量及各类 `DebugRenderer` 几何基元 | `DrawableGizmoPrimitives.Group`, `CameraRenderState` | `POSITION_COLOR` / `LINE_WIDTH` 等 |
| `CustomFeatureRenderer` | 回调式程序化几何（鱼线、闪电、信标光束、守卫者激光、末地传送门、末影龙死亡光柱等） | `Pose`, `RenderType`, `CustomGeometryRenderer` 闭包 | 依具体 `RenderType` 而定 |

---

### 1.5 环境几何与 GPU 内生动态纹理

1. **云层 (`CloudRenderer`)**：资源重载时将 `textures/environment/clouds.png` 预编码为 `long[] cells`（高 32 位 ARGB 颜色，低 4 位北东南西邻格是否透明）。仅当相机所在的 `12×12` 格云网格坐标 `(cellX, cellZ)`、相对云层高度区间（云上/云中/云下）或云模式（快/高品质）改变时，旋转 `MappableRingBuffer` `utb`（`USAGE_UNIFORM_TEXEL_BUFFER | MAP_WRITE = 258`），以螺旋环序写入每面 **3 Bytes** 的 `CloudFaces` 流；每帧仅更新 48 B `CloudInfo` UBO 传递亚格滚动偏移。
2. **天空 (`SkyRenderer`)**：构造时一次性向 GPU 写入 `starBuffer`（固定种子 `10842L` 生成 1500 个随机星Quad）、`topSkyBuffer`（10 顶点三角扇）、`sunriseBuffer`（18 顶点渐变扇）、`sunBuffer`、`moonBuffer`（8 月相共 32 顶点，通过 `baseVertex = phase * 4` 索引）、`endSkyBuffer`（6 面立方体）与 `endFlashBuffer`。
3. **纹理图集与零 CPU 拷贝帧动画 (`TextureAtlas` & `SpriteContents`)**：
   - 图集创建时带完整 Mip 链并为每一级 Mip 建立单层 `GpuTextureView mipViews[level]`。
   - **静态 Sprite** 在 `uploadInitialContents()` 中先拷入临时小纹理，再用 `ANIMATE_SPRITE_BLIT` 管线对每一级 Mip 开 RenderPass 绘入主图集后立即销毁临时纹理。
   - **动态 Sprite** 在加载期将每个去重后的唯一动画帧拷入常驻小纹理 `frameTexturesByIndex`，并为每级 Mip 预写入 `SpriteAnimationInfo` UBO（含两套矩阵与尺寸信息，单块 144 B `std140` 对齐至硬件 UBO 步长）。在每个逻辑 Tick（`Minecraft.runTick` → `atlasManager.tick()`），仅当帧序号跳变或 `interpolateFrames == true`（熔岩、海晶石等渐变插值贴图）时，对每级 Mip 开 RenderPass 执行 6 顶点绘制（插值进度编码在 `firstVertex = (int)(progress * 1000) << 3` 中送入 `animate_sprite.vsh`），全程无任何运行期 CPU → GPU 像素上传。
4. **光照贴图 (`Lightmap`)**：常驻 `16×16` `RGBA8_UNORM` 纹理；当 `LightmapRenderState.needsUpdate` 为真时，在 `GameRenderer.render()` 入口映射写入 `LightmapInfo` UBO 并绘制 3 顶点全屏三角形（`lightmap.fsh`）在 GPU 合成天空光与方块光二维查找表（UI 阶段则切换为静态 `UiLightmap`）。
5. **UI 常规物品动态图集 (`GuiItemAtlas`)**：`GuiRenderer.prepareItemElements()` 统计当帧 UI 出现的所有非超大物品模型标识，按 `16 * guiScale` 槽位尺寸分配图集并用正交投影预渲染缓存，使背包/快捷栏中几十个复杂的 3D 物品方块退化为单次 2D 合批贴图矩形。

---

### 1.6 全局与逐绘制 `std140` Uniform 缓冲精确布局表

| UBO 绑定名 | 宿主类 | 精确 `std140` 字节偏移与字段类型 | 有效大小 | 更新策略 |
| :--- | :--- | :--- | :---: | :--- |
| `Globals` | `GlobalSettingsUniform` | `0..11`: `ivec3 CameraBlockPos` (`floor(cam)`)<br>`12..15`: `float GlintAlpha`<br>`16..27`: `vec3 CameraOffset` (`floor(cam) - cam`, 值域 `(-1, 0]`)<br>`28..31`: `float GameTime` (`((gameTime % 24000) + partial) / 24000`)<br>`32..39`: `vec2 ScreenSize` (`width, height`)<br>`40..43`: `int MenuBlurRadius`<br>`44..47`: `int UseRgss` (`0` 或 `1`) | **48 B** | 每帧 `GameRenderer.render()` 开头 `writeToBuffer` 更新 1 次 |
| `Projection` | `ProjectionMatrixBuffer` | `0..63`: `mat4 ProjMat`（均已反转 `near/far` 实现 Reverse-Z） | **64 B** | `level`、`3d hud`、`gui`、`PostChain` 各自独立持有一套 `MappableRingBuffer`，投影参数脏时更新 |
| `Fog` | `FogRenderer` | `0..15`: `vec4 FogColor`<br>`16..39`: `float FogEnvironmentalStart`, `FogEnvironmentalEnd`, `FogRenderDistanceStart`, `FogRenderDistanceEnd`, `FogSkyEnd`, `FogCloudsEnd` | **40 B** | 每帧 `renderLevel()` 映射更新 `WORLD` 环；另持静态全 `Float.MAX_VALUE` 的 `NONE` 缓冲 |
| `Lighting` | `Lighting` | `0..11`: `vec3 Light0_Direction` (`12..15` pad)<br>`16..27`: `vec3 Light1_Direction` (`28..31` pad) | **32 B / 槽** | 单缓冲含 5 个按 UBO 对齐的固定槽：`LEVEL`、`ITEMS_FLAT`、`ITEMS_3D`、`ENTITY_IN_UI`、`PLAYER_SKIN` |
| `DynamicTransforms` | `DynamicGpuData` | `0..63`: `mat4 ModelViewMat`<br>`64..127`: `mat4 TextureMat`<br>`128..143`: `vec4 ColorModulator`<br>`144..155`: `vec3 ModelOffset` (`156..159` pad) | **160 B**<br>(对齐步进) | 所有非地形绘制按需在 `MappableRingBuffer` 追加切片（相邻同值自动复用） |
| `TerrainUniform` | `DynamicGpuData` | `0..63`: `mat4 ModelViewMat`（**纯相机旋转矩阵，不含世界平移**）<br>`64..71`: `ivec2 TextureSize`（方块图集宽高） | **72 B**<br>(对齐 80/256 B) | 每帧准备区块绘制时写入 1 次 |
| `ChunkSection` | `DynamicGpuData` | `0..11`: `ivec3 ChunkPosition`<br>`12..15`: `float ChunkVisibility`<br>`16..23`: `ivec2 BufferStartOffsets` | **24 B**<br>(对齐步进) | 仅在不支持 MDI 回退 `DrawSeparate` 时作为逐区块 UBO 使用 |
| `LightmapInfo` | `Lightmap` | `0..23`: 6 个 `float` (`SkyFactor`, `BlockFactor`, `NightVision`, `DarknessScale`, `BossDarkening`, `BrightnessFactor`)<br>`24..31`: pad → `32..95`: 4 个对齐 `vec3` (`BlockLightTint`, `SkyLightColor`, `AmbientColor`, `NightVisionColor`) | **96 B** | 光照状态脏时在 `Lightmap.render()` 映射更新并轮转 |

---

### 1.7 单帧完整调度链路、`FrameGraphBuilder` 与 5-Subpass OIT 管线

#### `Minecraft.renderFrame(boolean advanceGameTime)` 的 5 处触发源
1. `Minecraft.showWindow()` (`advanceGameTime = false`)：窗口首次显示，此时资源包异步重载尚未完成（`isGameLoadFinished() == false`），仅预加载了 3 个基础 GUI 管线以渲染 `LoadingOverlay`。
2. `Minecraft.runTick(boolean)` (`advanceGameTime = !pauseOnly`)：常规主循环每帧入口。
3. `Minecraft.doWorldLoad(...)` (`advanceGameTime = false`)：单人内置服务端启动等待模态循环。
4. `Minecraft.disconnect(...)` (`advanceGameTime = false`)：单人存档退出保存等待模态循环。
5. `Minecraft.setScreenAndShow(Screen)` (`advanceGameTime = false`)：强制立即刷新单帧过渡界面。

#### 世界渲染 `FrameGraphBuilder` 拓扑与 5-Subpass OIT
当 `shouldRenderLevel == true` 时，`LevelRenderer.render()` 按如下顺序构建并执行帧图：
1. **前置动态上传**：将 `LevelRenderState` 提交至 `SubmitNodeStorage`（OIT 开启时所有半透明特征统一归入 `oitTranslucent` 单桶，省去 CPU 排序；关闭时拆为 14 个有序/距离排序子阶段），调用 `featureRenderDispatcher.prepareFrame()` 完成 `StagedVertexBuffer.upload()`，并调用 `prepareChunkRendersIndirect()` 生成地形 MDI 缓冲。
2. **帧图 Pass 拓扑**：
   - `sky` Pass（仅 `improvedFog` 开启时）：将天空渲染至内部池化 `sky` RT (`RGBA8_UNORM`)，供后续地形与雾着色器逐像素采样天空背景色实现无缝天际雾融合；
   - `clouds` Pass（仅 `improvedTransparency` 即 OIT 开启时）：将云层独立渲染至带 `D32_FLOAT` 深度的 `clouds` RT；
   - `main` Pass：
     1. `Water mask` RenderPass（若有船只等水面遮罩）：写入 `water_mask` (`R32_FLOAT`) 供水面片元丢弃船舱内水体；
     2. `Solid`（或经典模式下的 `Main`）RenderPass：清颜色为 `fogColor`、清深度为 `0.0` → MDI 绘制 `SOLID` + `CUTOUT` 地形层 → `featureFrame.executeSolid()` 绘制所有不透明实体/方块实体/粒子 → 若开启 `improvedFog` 则 `blitSky`（否则在地形前先画天空）→ 若未开 OIT 则在同一 Pass 内按序执行 `executeClassicTransparency()`；
     3. **`OIT` 5-Subpass 单一 Vulkan RenderPass (`RenderPassLayouts.OIT`)**（开启 `Improved Transparency` 时）：利用 Vulkan Subpass `INPUT_ATTACHMENT` (`subpassLoad`) 在片元寄存器/Tile 内完成 8 深度桶吸光度加权 OIT，中间附件全部标记 `DontStore`：
        - **Subpass 0 (`Depth Bounds`)**：深度只读测试主深度，第一遍渲染半透明地形、特征、边界、天气与云层 Blit，用混合求取每像素半透明层的最近与最远深度极值写入 `depth_bounds` (`RGBA32_FLOAT`)；
        - **Subpass 1 (`Depth Bounds Cull`)**：全屏三角形读取 `depth_bounds` 剔除与收敛有效深度区间输出至 `depth_bounds_culled` (`RGBA32_FLOAT`)；
        - **Subpass 2 (`Transmittance`)**：第二遍重绘所有半透明几何，按 `depth_bounds_culled` 将片元吸光度 $\text{clamp}(-\ln(T), 0, 4)$ 分配累加进 2 张 `RGBA16_FLOAT` 附件（`Bins0`, `Bins1`，共 **8 个深度切片桶**）；
        - **Subpass 3 (`Accumulate`)**：第三遍重绘所有半透明几何，读取 `Bins0/1` 插值出当前片元前方的累积透射率作为权重，将加权预乘颜色输出至 `accumulate` (`RGBA16_FLOAT`)；
        - **Subpass 4 (`Composite`)**：全屏三角形读取 `accumulate` 与总透射率合成回 `mainRenderTarget` 颜色附件；
     4. `Outline` RenderPass → `See through` RenderPass（透视名牌）→ `Always on top` RenderPass（置顶调试 Gizmo 及 `INTEGRATE_DEPTH`）。
   - `entity_outline` `PostChain`（若有发光实体）。
3. **帧末滞后编译与上传**：注意原版在 `FrameGraphBuilder.execute()` **结束之后**，才调用 `compileSections()` 派发新脏区块任务、调用 `sectionRenderDispatcher.uploadTerrainBuffersToGpu()` 将本帧已编译就绪的区块拷入 `UberGpuBuffer`，并调用 `sectionOcclusionGraph.update()` 更新下一帧使用的遮挡剔除图。

---

### 1.8 原版 RenderPearl Vulkan 后端的三大底层硬件约定

1. **Reverse-Z `[1.0 -> 0.0]` 浮点深度**：`VulkanDevice` 声明 `isZZeroToOne = true` 且全深度目标固定 `D32_FLOAT`；`Projection.getMatrix()` 显式交换 `near = this.zFar; far = this.zNear;` 后调用 JOML `setPerspective(..., zZeroToOne)`，全部深度清屏值为 `0.0`，常规深度测试比较符为 `GREATER` / `GREATER_OR_EQUAL`。
2. **离屏左下角原点与呈现期 Y 翻转**：所有内部渲染 Pass 保持与旧 OpenGL 一致的帧缓冲 Y 轴方向，仅在 `VulkanGpuSurface.blitFromTexture()` 中构造 `dstOffsets = [(0, copyHeight, 0), (copyWidth, 0, 1)]` 通过 `vkCmdBlitImage` 在写入 Swapchain Image 时完成垂直翻转。
3. **常驻 `VK_IMAGE_LAYOUT_GENERAL` 与粗暴全局屏障**：`VulkanGpuTexture` 构造时在 `objectInitCommandBuffer()` 中从 `UNDEFINED (0)` 转换至 `VK_IMAGE_LAYOUT_GENERAL (1)`，此后无论是作为 `COLOR_ATTACHMENT`、`DEPTH_STENCIL_ATTACHMENT`、`INPUT_ATTACHMENT`、`COMBINED_IMAGE_SAMPLER` 还是 `TRANSFER_SRC/DST` 全程维持 `GENERAL` 不变；`VulkanCommandEncoder` 每次结束 RenderPass 或执行任何 Buffer/Texture 写入拷贝后，均无条件插入 `srcStage = ALL_COMMANDS_BIT, srcAccess = MEMORY_READ | MEMORY_WRITE -> dstStage = ALL_COMMANDS_BIT, dstAccess = MEMORY_READ | MEMORY_WRITE` 的全管线重屏障。

---

## 第二卷：架构演进、红蓝对抗推演与决策权衡记录

本卷完整保留从“局部管线嫁接”到“全权原生接管”的全部正反推演链条与否决依据，确保后续迭代无论调整任何子模块，均清楚哪些路径已被源码实证证伪、每项取舍背后的物理约束是什么。

### 2.1 四级接管切口的演进脉络（L1 → L2 → L3 → L4）

按对原版渲染栈的接管深度，共有四个候选切面：

| 层级 | 拦截位置 | 核心思路 | 天花板与致命局限 |
| :--- | :--- | :--- | :--- |
| **L1：帧图 / 后处理注入** | `FrameGraphBuilder` / `applyPostEffects()` | 保留原版全部光栅绘制，仅借用 `mainRenderTarget` 的 Color (`RGBA8`) + Reverse-Z Depth (`D32F`) 跑屏幕空间算法。 | 主颜色缓冲被原版钳制在 8-bit SDR，无世界法线、无 PBR 粗糙度/金属度、无运动矢量、无视锥外几何，无法承载真正的高级光照或光追。 |
| **L2：世界 Pass 替换 + 借用原版 GPU 缓冲** | `LevelRenderer.render()` 中段 | 保留原版 `SectionCompiler` (`UberGpuBuffer`) 与 `FeatureRenderDispatcher` (`StagedVertexBuffer`)，在 C++ 侧跨 FFM 读取原版 `VkBuffer` / `VkImage` 句柄重做世界 Pass。 | 区块数据已被原版有损拍扁（无真实法线与材质 ID，且顶点颜色已混入假方向光 `CardinalLighting`），可见区块集被主视锥遮挡图锁死（无法投射背后光追阴影与反射），仍受双 RHI 共享队列与 `LAYOUT_GENERAL` 掣肘。 |
| **L3：世界场景原生化 + 保留原版外层壳与 UI** | `LevelRenderer.render()` + `SectionCompiler` | 在 C++ VMA 自建区块/实体持久池与 BLAS/TLAS，写回原版 `mainRenderTarget` 后交还原版画手部、UI 并呈现。 | 仍存在 **Java → C++ → Java** 的帧内折返；原版 `VulkanDevice` 依然存活并占用额外显存；最终输出仍经由 `RGBA8_UNORM` `mainRenderTarget` 与原版 `VulkanGpuSurface`，卡死原生 HDR10 直出与帧生成（Frame Gen）后的独立 UI 合成。 |
| **L4：顶层整帧与 RHI 后端单点接管（最终确立方向）** | `MinecraftMixin` (`<init>` + `renderFrame`) | 注入 `LucioraGpuBackend` 零显存转发壳，由 C++ 独占创建 `VkDevice` 与 `VkSwapchainKHR`，全周期接管 3D 世界与 2D UI 后端绘制。 | 控制面最收敛、上限最高；但必须妥善解决下述三轮对抗推演揭示的主线程状态契约、713 个命令式模型资产表达、UI 非结合律混合及跨层生命周期问题。 |

---

### 2.2 对抗推演一：截断 `Minecraft.renderFrame` 时不可违背的隐式契约与死锁闭环

若仅在 `MinecraftMixin` 重定向 `renderFrame(boolean advanceGameTime)` 而不精准维护原版夹带在渲染入口中的状态机，会立即触发以下源码级故障：

1. **`LoadingOverlay` 死锁与全局按键失灵**：
   启动及 `F3+T` 重载资源时，`Minecraft.gui.overlay` 挂载 `LoadingOverlay`。其淡出完成后的卸载动作 `this.minecraft.gui.setOverlay(null)` **仅在 `LoadingOverlay.update(deltaTracker)`（由 `renderFrame` 内的 `gui.update` 触发）中执行**。若漏调 `gui.update()`，`overlay` 永远非空：`Minecraft.tick()` 因判断 `overlay == null` 才调用 `handleKeybinds()` 而屏蔽一切键盘输入，单人进档 `doWorldLoad()` 的 `while (!server.isReady() || gui.overlay() != null)` 循环将永久死锁。
2. **进服“加载地形”硬卡 30 秒超时**：
   `LevelLoadTracker` 在收到服务端区块包后进入 `WaitingForPlayerChunk` 状态，等待 `AtomicBoolean playerSectionReady` 置位（超时阈值 `CLIENT_WAIT_TIMEOUT_MS = 30_000 ms`）。置位回调 `connection.getPlayerCompiledSectionCallback().run()` 原本深藏于 `LevelRenderer.render()` 第 289 行。接管 `renderFrame` 后若不在玩家脚下区块就绪时主动触发该回调，每次进档均会卡死加载页整整 30 秒。
3. **客户端光照、3D 音效方位与高刷拾取停摆**：
   - `ClientLevel.update()`（执行 `pollLightUpdates()` 与 `lightEngine.runLightUpdates()`）**不在 `Minecraft.tick()` 中，唯一调用点在 `renderFrame` 第 1368 行**；
   - `GameRenderer.update(deltaTracker)` 更新 `mainCamera` 插值坐标，而 `runTick` 中的 `soundManager.updateSource(mainCamera)` 依赖该坐标计算 3D 空间音频衰减与声像；
   - `Minecraft.pick(worldPartialTicks)` 在渲染帧率下实时更新 `hitResult` 与 `crosshairPickEntity`，漏调会导致高刷新率下转动视角攻击/挖掘判定滞后至 20 Hz Tick。
4. **`LevelExtractor` ↔ `LevelRenderer` 双向闭环饥饿**：
   不能采取“只调 `LevelExtractor.extract()` 白嫖实体提取，不调 `LevelRenderer.render()`”的半截做法——因为 `LevelExtractor.isEntityVisible()` 强校验 `levelRenderer.isSectionCompiledAndVisible()`（要求 `RenderSection.sectionMesh != UNCOMPILED`），`extractVisibleBlockEntities()` 直接遍历 `levelRenderer.visibleSections()`；而这两者仅在 `LevelRenderer.render()` 末尾更新。单调前者会导致提取出 **0 只生物、0 个常规方块实体**。
5. **只生产不消费的无界集合内存泄漏**：
   - 网络包 `ClientboundBlockUpdatePacket`（`ClientPacketListener:1109`）每次都会向 `LevelExtractor.transientBlockQueue`（无界 `ArrayDeque`）推入 `TransientBlock`；若不排空（或排空转入 `LevelRenderer.transientBlocks` 后不清理），高频红石服挂机必发 JVM OOM；
   - `ClientChunkCache` 每次加载/卸载区块均向 `addedLoadedChunks`、`removedLoadedChunks`、`addedEmptySections`、`removedEmptySections` 四个 `LongSet` 写入坐标，必须每帧调用 `chunkCache.flipUpdateTrackingSets()` 清空。

---

### 2.3 对抗推演二：2D UI 离屏透明底合成在混合数学上的失效证明

曾推演过一种免接触 UI 内部细节的取巧方案：“令 `gameRenderState.shouldRenderLevel = false`、`clearColorOverride = (0,0,0,0)`，调原版 `GameRenderer.render()` 把全套 UI 画在透明黑底 `mainRenderTarget` 上，再将这张 UI 贴图 Alpha 合成到 C++ 渲染的 3D 世界图像上”。

经核查 `GuiPipeline.java` 与 `GuiRenderPipelineVariant.java`，该方案**在光学混合数学上严格不成立**。原版 UI 包含 5 类强依赖目标帧缓冲已存有真实 3D 世界像素 $C_{\text{world}}$ 的**非结合律管线**：

1. **`VIGNETTE`（HUD 常驻四周暗角）**：混合函数为 `srcRGB * ZERO + dstRGB * (1 - srcRGB)`，Alpha 混合为 `srcA * ZERO + dstA * ONE`。若先画在 `(0, 0, 0, 0)` 透明底上，输出恒为 $(0, 0, 0, 0)$，暗角彻底蒸发。
2. **`CROSSHAIR`（常驻屏幕中心准星）与 `INVERT`**：混合函数为 `BlendFunction.INVERT`（`srcRGB * (1 - dstRGB) + dstRGB * (1 - srcRGB)`）。在透明黑底 $(0,0,0)$ 上求值会退化为恒定亮白 `srcRGB`，彻底丧失原版准星在雪地、白云、高亮方块前自动反色变暗的视觉可读性。
3. **`TEXT_HIGHLIGHT`（文本选区）/ `NAUSEA_OVERLAY` / `MOJANG_LOGO`**：采用 `ADDITIVE` 加法混合，在 `dstA = 0` 的透明缓冲上叠加无法生成正确的预乘遮罩 Alpha，后续与 3D 世界合成时会出现色彩发灰或穿透消失。
4. **菜单背景毛玻璃（`blur` `PostChain`）**：`GuiRenderer` 将界面分层为 `BEFORE_BLUR` 与 `AFTER_BLUR`，中间对目标缓冲执行高斯模糊；若底图是透明黑而非 3D 世界，整个模糊背景会退化为死黑。

**确定性结论**：2D UI 的光栅绘制与模糊**必须在已经含有真实 3D 世界像素的目标缓冲（或由同一 C++ 渲染器按正确混合方程连续调度的帧管线）上直接执行**，绝不能靠“原版画透明离屏贴图 + 事后单次 Alpha Over 合成”蒙混过关。

---

### 2.4 对抗推演三：Java 细粒度穿插编排 + 借用原版 RHI 面临的 4 堵不可约简硬墙

即便借助 AI 静态分析完全抹平“手工维护 300 行胶水状态与版本升级比对”的工程成本，并将 Java 侧外部编排细化到方法与接口回调极限，只要仍采取“Java 细粒度劫持原版内部调用 + 借用原版 `VulkanDevice`”的混合形态，就会撞上以下四堵物理与拓扑硬墙：

1. **调用栈展开与第三方切面的拓扑悖论（Unrolling vs. Aspect-Reachability）**：
   假设原版调用链为 `renderFrame -> M1 (GameRenderer.render) -> M2 (LevelRenderer.render) -> M3 (EntityRenderDispatcher.submit)`。为避免给 `M1`、`M2` 打 Mixin 而在 `renderFrame` 中直接细粒度调用 `M3`，等价于将 `M1`、`M2` 从调用栈上展开剥离。此时第三方 Mod 织入在 `M2` 头尾的帧上下文初始化与资源释放切面（如 `WorldRenderEvents.START / END`）被跳过，而织入在内层 `M3` 的切面照常触发，直接引发运行期 `NullPointerException` 或堆外内存泄漏。**结论：对原版世界管线要么完整保留调用栈，要么连 `LevelExtractor` 与 `LevelRenderer` 整条链成对跳过使其静默休眠，绝不可做半截跨层穿插。**
2. **黑盒方法原子性导致的骨骼时空与拓扑信息丢失**：
   不深入改造资产提取方式而仅在 `VertexConsumer` 接口接数据，拿到的已是 `ModelPart.render()` 在 CPU 乘完骨骼矩阵后拍扁的世界/相机空间顶点流——既无逐骨骼上一帧变换矩阵（无法直接算出运动生物、摆动手臂、开合箱盖的精确逐像素 3D Motion Vector，直接卡死 TAA、DLSS/FSR 超分、帧生成以及 SVGF/NRD 光追时空降噪），也无稳定的刚体部件拓扑（条件显隐的盔甲/附魔层会导致帧间顶点数跳变，破坏光追 BLAS `REFIT`）。
3. **HotSpot JIT 巨多态坠崖与双 RHI 屏障/乱序陷阱**：
   - 原版在 `VertexConsumer` 热点循环上已有 `BufferBuilder`、`SheetedDecalTextureGenerator`、`SpriteCoordinateExpander` 等实现，紧贴 HotSpot `TypeProfileWidth = 2` 内联缓存上限；再注入自定义 Java `VertexConsumer` 会使每帧数十万次顶点写入退化为 Megamorphic `itable` 查表并阻断标量替换；
   - 原版 `VulkanCommandEncoder` 采用延迟录制至帧末单次 `submit()` 的机制，且每 Pass 后硬插 `ALL_COMMANDS` 屏障；若与 C++ 独立 `vkQueueSubmit` 细粒度交错，极易发生“C++ 队列先在 GPU 执行、原版前置数据上传后提交”的执行乱序反转，或被高频全局屏障打碎 GPU 占用率。
4. **帧前时空域逃逸**：
   资源包中的 LabPBR 法线（`_n`）、高光/粗糙度/自发光（`_s`）贴图及材质元数据在启动/重载期已被原版忽略丢弃，分立贴图已被拍入 `RGBA8` 图集；仅在 `renderFrame` 域内编排无法挽回已丢失的源头材质语义。

---

### 2.5 `/grill-me` 六大核心分支决策对账表

基于上述对抗推演，通过逐分支决策对齐，最终锁定以下 6 项顶层架构选择：

| 决策维度 | 最终锁定方案 | 被否决的备选项及否决原因 |
| :--- | :--- | :--- |
| **1. 2D UI 接管深度** | **保留原版 `Gui` 前端排版提取（`GuiRenderState`），由 C++ 接管全部 UI 后端光栅绘制、背景模糊与合成** | 否决“原版画 UI”（存在 Java↔C++ 帧内折返、锁死 `RGBA8` SDR、阻塞 HDR10 与插帧后叠 UI）；否决“连 UI 前端排版一起重写”（零 GPU 收益且导致 ModMenu/JEI 等全部第三方 UI Mod 报废）。 |
| **2. 3D 几何与骨骼动画主权** | **全量原生化：加载期一次性导出烘焙好的 `BlockStateModel` 原型与 `ModelPart` 刚体骨骼立方体树到 C++ GPU 持久模板池；运行期每帧 Java 仅传区块调色板与 `Model.setupAnim` 算出的骨骼 `TRS` 矩阵数组** | 否决“长期借用原版 `UberGpuBuffer` / `StagedVertexBuffer`”（丢失 PBR 材质语义、视锥外背面光追几何与精确骨骼运动矢量）；否决“在 C++ 手写 294 种生物动画状态机”（维护成本极高且无法兼容标准模型扩展）。 |
| **3. 5% 长尾特殊对象处理** | **零 CPU 顶点兜底：将世界文字、拴绳/鱼线、光束/闪电、方块选框的纯语义参数传至 C++，在原生管线中全部重实现** | 否决“保留通用 CPU 动态三角形捕获兜底流”（彻底切断对原版 `BufferBuilder` / `VertexConsumer` 顶点拼装路径的依赖，保持 C++ 场景管线与光追材质着色模型的 100% 纯粹统一）。 |
| **4. `VkDevice`、纹理与交换链主权** | **C++ 独占创建 `VkInstance`、`VkDevice`、`VmaAllocator`、`VkSurfaceKHR` 与 `VkSwapchainKHR`（含启动页与主菜单全周期呈现）；原版 `GpuBackend` 替换为零显存像素转发壳** | 否决“借用原版 `VulkanDevice` 与共享原版 `VulkanGpuSurface`”（彻底根除双 RHI 队列同步、原版 VMA 显存占用、`VK_IMAGE_LAYOUT_GENERAL` 妥协与 SDR 交换链格式限制，同时退役全部 5 个 `Vulkan*Mixin`）。 |
| **5. 线程模型与跨界数据协议** | **设计无共享线性堆外 `FramePacket` 整包协议；一期在主线程内同步交接（保极致低输入延迟），预留二期零重构拆出独立 C++ 渲染线程的能力** | 否决“提取过程中细粒度跨 FFM 散碎调用 C++ 改状态”（高频跨界开销且锁死单线程）；否决“一期强上双线程跨帧流水线”（避免在基线建立前引入额外 1 帧流水线延迟与跨线程代次回收复杂度）。 |
| **6. Java 字节码侵入红线** | **控制流严格单点收敛于 `MinecraftMixin`（外加视频设置 UI 项）；跨类私有字段只读访问采用 Fabric `AccessWidener` 或零逻辑 `@Accessor` 接口** | 否决“多类注入控制流 Mixin”（最大化多 Mod 字节码织入兼容性）；否决“纯字符串反射 / `VarHandle` 替代 `@Accessor`”（`@Accessor` 同样零织入冲突，且具备 Loom 编译期类型与映射校验保障）。 |

---

## 第三卷：硬件主权、零显存转发壳 RHI 与加载期静态资产导出规范

### 3.1 Java 字节码侵入红线与 Mixin 清单重构

在新范式下，Java 侧彻底放弃对原版 `RenderPearl` 内部类的修补，字节码修改严格限制在“单点控制流 + 零逻辑只读访问器”范围内：

#### A. 退役移除的旧 Mixin（共 5 个）
由于原版 `VulkanBackend` 不再被加载，以下原本用于向 Mojang `VulkanDevice` 注入扩展与借用句柄的 Mixin 全部移除：
- `VulkanInstanceMixin`、`VulkanFeatureSetsMixin`、`VulkanDeviceMixin`、`VulkanGpuSurfaceMixin`、`VulkanCommandEncoderMixin`。

#### B. 保留并升级的核心控制流 Mixin
1. **`MinecraftMixin`（唯一核心引擎控制切口）**：
   - **`<init>` 切点 1（RHI 后端替换）**：在 `PreferredGraphicsApi.getBackendsToTry()` 返回值处（`@ModifyExpressionValue`）直接返回单元素数组 `new GpuBackend[]{ new LucioraGpuBackend() }`。
   - **`<init>` 切点 2（区块脏事件与瞬态队列接管）**：在 `new LevelExtractor(...)` 构造处（`@ModifyExpressionValue`）包装返回子类 `LucioraLevelExtractor extends LevelExtractor`，重写 `setLevel`、`allChanged`、`blockChanged`、`setBlockDirty`、`setBlocksDirty`、`setSectionDirty`、`setSectionRangeDirty`、`setSectionDirtyWithNeighbors`、`queueTransientBlock`、`onResourceManagerReload`，将世界生命周期与区块脏坐标直接推入 Luciora 增量同步器（同时就地消费或丢弃 `TransientBlock` 防止原版 `transientBlockQueue` 堆积）。
   - **`run` / `showWindow` / `doWorldLoad` / `disconnect` 输入采样切点**：保留 SDL 事件泵前的 Reflex `LUCIORA_INPUT_SAMPLE` 标记与延迟闪光触发钩子（直接下沉调用 C++ 独占 Swapchain 的 Reflex 接口）。
   - **`renderFrame(boolean advanceGameTime)` 总控切点（`@WrapMethod`）**：接管从首帧 `showWindow()`、`LoadingOverlay`、主菜单到世界内游玩的**全部帧调度**（不再回退原版 `GameRenderer.render()`，仅在需要时履行主线程状态保活并驱动 `FramePacket` 发射）。
2. **输入与设置界面轻量 Mixin（非渲染管线类）**：
   - `SDLEventHandlerMixin`（鼠标点击闪光触发器采样）、`OptionsMixin` / `VideoSettingsScreenMixin` / `GuiMixin`（在视频设置界面挂载 Luciora 渲染管线、HDR、Reflex 与基准测试控件）。

#### C. 零冲突只读数据访问白名单（`@Accessor` 或 `luciora.accesswidener`）
仅用于提取被原版标为 `private` 的静态模型结构与 UI 状态树，**严禁在目标类中注入任何业务逻辑或修改原版方法体**：
- `ModelPart`：只读访问 `List<ModelPart.Cube> cubes`、`Map<String, ModelPart> children`（以及 `ModelPart.Cube` 的 `polygons` / `minX..maxZ`）；
- `GuiRenderState`（及内部 `Node`）：只读访问 `strata`、`firstStratumAfterBlur` 及各层节点中的 `elementStates`、`glyphStates`、`itemStates`、`textStates`、`picturesInPictureStates`（或直接通过其公有遍历器 `forEachElement` / `forEachItem` / `forEachText` / `forEachPictureInPicture` 提取）；
- `LevelChunkSection` / `PalettedContainer` / `DataLayer`：只读访问底层压缩位数组（`BitStorage`）与调色板（`Palette`）及 `byte[] data`，实现零逐格虚函数调用的整块内存拷出。

---

### 3.2 `LucioraGpuBackend` 与 `LucioraForwardingGpuDevice` 逐方法规范

`com.mojang.renderpearl.api.device.GpuBackend` 是原版在 `Minecraft.<init>` 中预留的 5 方法顶层硬件接口。通过直接实现 `GpuBackend` 与 `GpuDevice`（无需经过原版 `FrontendGpuDevice` 的 SPIR-V 校验器），可将原版所有资产系统的 GPU 调用无感重定向至 C++：

#### 1. `LucioraGpuBackend` 行为契约
- `getName()`：返回 `"Luciora Native Vulkan"`（F3 调试屏与崩溃报告自动显示该后端名称）。
- `loadLibrary()`：加载 `luciora-runtime` 动态库，并通过 `SDLVulkan.SDL_Vulkan_LoadLibrary(null)` 初始化 SDL Vulkan 平台层。
- `unloadLibrary()`：销毁 C++ 运行时并调用 `SDLVulkan.SDL_Vulkan_UnloadLibrary()`。
- `createWindow(title, width, height, flags)`：调用 `SDLVideo.SDL_CreateWindow(title, width, height, flags | 0x10000000L)`（附加 `SDL_WINDOW_VULKAN` 标志），返回原生 `SDL_Window*` 句柄。
- `createDevice(appName, appVersion, debugOptions)`：跨 FFM 调用 C++ 创建原生 Vulkan 1.3+ 实例、物理设备、逻辑设备与 VMA 分配器，查询真实硬件上限构造 `DeviceInfo`（`isZZeroToOne = true`、`maxTextureSize` 按真实 `maxImageDimension2D` 填报以保证原版 `Stitcher` 图集拼合尺寸正确），返回 `LucioraForwardingGpuDevice`。

#### 2. `LucioraForwardingGpuDevice` 与 `LucioraForwardingCommandEncoder` 行为契约

| 接口方法类别 | 具体方法 | 转发壳精确行为（哪些进 C++、哪些走零显存 Stub） |
| :--- | :--- | :--- |
| **窗口表面** | `createSurface(windowHandle, isIconified, dxgi)` | 忽略 `dxgi`，将 `SDL_Window*` 传给 C++ 创建唯一 `VkSurfaceKHR` 与初始 `VkSwapchainKHR`，返回轻量包装 `LucioraGpuSurface`（维护窗口配置元数据供崩溃报告与全屏状态查询）。 |
| **纹理创建与视图** | `createTexture(label, usage, format, w, h, layers, mips)`<br>`createTextureView(tex, baseMip, mipCount)` | **区分资产纹理与废弃帧缓冲**：<br>- 若 `usage` 仅含 `USAGE_COPY_DST \| USAGE_TEXTURE_BINDING`（或来自静态贴图、图集、字形页、皮肤、地图画）：在 C++ VMA 中分配真实 `VkImage` 并注册进 Bindless 采样表，返回持有 `nativeTexId` 的 `LucioraGpuTexture`；<br>- 若属于被废弃的原版离屏 `RenderTarget`（如 `MainTarget`、`hud3DTarget`、`entityOutlineTarget`、`Lightmap`，带 `USAGE_RENDER_ATTACHMENT` 且非图集）：仅记录宽高格式元数据，**不分配任何真实 `VkImage`（0 Bytes VRAM）**！（注：`TextureAtlas` 虽带 `USAGE_RENDER_ATTACHMENT = 8` 用于原版 GPU 动画 Pass，但通过其标签 `textures/atlas/*.png` 或白名单识别为真实资产纹理，由 C++ 原生管理其 Mip 链与动画更新）。 |
| **像素数据上传** | `encoder.writeToTexture(dst, byteBuf, mip, layer, x, y, w, h)`<br>`encoder.copyBufferToTexture(srcSlice, ...)` | **核心像素截获点**：<br>- `writeToTexture` 直接将 `MemoryUtil.memAddress(byteBuf)`、偏移与矩形范围跨 FFM 交给 C++ Staging 上传队列更新对应 `nativeTexId`（自动覆盖所有普通 PNG 贴图、`TrueTypeGlyphProvider` 新生成的汉字字形子块、`OverlayTexture`、`SkinTextureDownloader` 皮肤、`MapTextureManager` 128×128 地图更新）；<br>- 为兼容 `SpriteContents.AnimatedTexture` 通过 `transientMemory().multiUploadStaging(...)` + `copyBufferToTexture` 上传动画帧的写法，`LucioraTransientMemory` 用轻量堆外 CPU 切片承接 `multiUploadStaging`，在 `copyBufferToTexture` 时直接将对应矩形像素转发给 C++ 动画帧纹理表。 |
| **采样器** | `createSampler(addrU, addrV, min, mag, aniso, maxLod)` | 将采样参数映射为 C++ 侧不可变 Sampler 缓存池索引 `samplerId` 返回。 |
| **缓冲区** | `createBuffer(label, usage, size)`<br>`createBuffer(label, usage, data)` | **零显存空桩 (`NoopGpuBuffer`)**：原版在构造 `GameRenderer` / `SkyRenderer` / `FogRenderer` / `Lighting` 时会创建少量默认 UBO 与天空小 VBO。由于渲染已全由 C++ 接管，此类缓冲**一律不分配 GPU 显存**；仅对带 `USAGE_MAP_WRITE \| USAGE_MAP_READ` 的小缓冲按需分配极小惰性堆外 `ByteBuffer`（防止原版初始化代码调用 `.map()` 时 NPE），其余直接返回仅记录 `size` 与 `usage` 的空对象。 |
| **着色器与管线** | `createSpvModule(...)`<br>`compilePipeline(createInfo)` | **关键防崩细节**：原版启动期 `GameRenderer.preloadUiShader()` 与 `ShaderManager` 加载 `PostChain.createPass()` 时，会断言 `getCompiledPipelineNullable(...) != null`，若返回 `null` 会直接抛出 `IllegalStateException` 或 `ShaderManager.CompilationException` 中止资源加载！因此 `createSpvModule` 与 `compilePipeline` **必须跳过 GLSL/SPIR-V 编译，直接立即返回非空的轻量 `NoopSpvModule` 与 `NoopCompiledRenderPipeline`**（既省去原版数百个 GLSL 编译耗时，又保证原版资源加载状态机 100% 绿灯通过）。 |
| **渲染通道与提交** | `encoder.createRenderPass(...)`<br>`encoder.submit()`<br>`encoder.createFence()` | `createRenderPass` 返回 `NoopRenderPass`（当 `Minecraft.runTick` 前半段触发 `atlasManager.tick()` 试图用原版 RenderPass 画图集动画时，空转静默忽略，因图集动画已改由 C++ 基于导出的帧表在 GPU 原生驱动）；`createFence()` 返回立即可完成 `awaitCompletion() == true` 的 `CompletedGpuFence`。 |

---

### 3.3 C++ `luciora-runtime` 独占 Vulkan 设备与全周期交换链

脱离原版 `VulkanDevice` 束缚后，`luciora-runtime` 在 `RadRay` / `LuisaCompute` 之上建立统一的现代 Vulkan 运行时：

1. **Vulkan 版本与核心特性集**：
   - 目标 API 基线 **Vulkan 1.3**（直接启用核心化的 `synchronization2`、`dynamicRendering`［彻底免去原版繁琐的 `VkRenderPass` / `VkFramebuffer` 组合爆炸］、`maintenance4`、`bufferDeviceAddress`、`timelineSemaphore`、`descriptorIndexing` Update-After-Bind 无绑定描述符表）。
   - 按硬件能力自动探测激活：`VK_KHR_acceleration_structure`、`VK_KHR_ray_tracing_pipeline`、`VK_KHR_ray_query`、`VK_EXT_mesh_shader`、`VK_KHR_present_id`、`VK_NV_low_latency2`、`VK_EXT_hdr_metadata` / 宽色域表面格式。
2. **多队列拓扑**：
   - `Direct (Graphics + Present)` 主队列、`Async Compute` 独立计算队列（用于地形网格生成、Hi-Z 构建、粒子模拟、光追降噪及背景模糊与光栅重叠）、`Transfer (DMA Copy)` 异步传输队列（用于后台流式上传区块调色板、纹理与静态资产模板），三队列间纯粹通过 Vulkan Timeline Semaphore 在 GPU 端同步。
3. **全周期 `VkSwapchainKHR`、色彩空间与原生 Reflex**：
   - **表面格式协商**：SDR 模式下协商 `VK_FORMAT_B8G8R8A8_UNORM` / `SRGB`；开启 HDR 输出时自动协商 `VK_FORMAT_R16G16B16A16_SFLOAT` (`EXTENDED_SRGB_LINEAR` scRGB) 或 `VK_FORMAT_A2B10G10R10_UNORM_PACK32` (`HDR10_ST2084`)。
   - **原生 Reflex 闭环**：原本分散在 Java `ReflexFrameController` 与 `VulkanGpuSurfaceMixin` 中的 `vkSetLatencySleepModeNV`、`vkLatencySleepNV`、`vkSetLatencyMarkerNV`、`VkLatencySubmissionPresentIdNV` (`pNext` 挂载于 `vkQueuePresentKHR`) 与 `vkGetLatencyTimingsNV` 全部内聚进 C++ 交换链呈现器，Java 仅需在 `pollEvents` 前打一次输入采样标记并在帧首调用 `sleep()`。
   - **窗口最小化与尺寸自适应**：当窗口最小化（`width == 0 || height == 0` 或 `SDL_WINDOW_MINIMIZED`）时，C++ 渲染入口优雅跳过 Acquire 与 GPU 录制，仅让 Java 主线程完成保活契约与后台限帧休眠。

---

### 3.4 加载与 `F3+T` 重载期静态资产导出协议

通过实现 Fabric / 原生 `ResourceManagerReloadListener` 并在 `Minecraft.onResourceLoadFinished` 及重载回调末尾挂钩，每次资源包就绪后按确定性顺序向 C++ 重建三张持久资产表（使用自增 `assetGenerationId` 标识资产代次）：

#### 1. Bindless 材质与伴生 PBR 导出 (`MaterialAssetTable`)
- 遍历 `AtlasManager` 管理的全部图集（`blocks`、`items`、`particles`、`celestials`、`gui`、`signs`、`beds`、`chests`、`shulker_boxes`、` armor_trims` 等）及 `TextureManager` 已注册的独立实体贴图：
  - 为每个 `TextureAtlasSprite`（或独立纹理）分配全局稠密 **`uint32_t materialId`**；
  - 导出基础 Albedo `nativeTexId`、精确子区域归一化边界 `(uMin, vMin, uMax, vMax)`、透明度分级（`OPAQUE` / `ALPHA_CUTOUT` 及阈值 / `TRANSLUCENT`）；
  - **动态帧表**：若 `SpriteContents.isAnimated()`，导出所有唯一帧的 `nativeTexId` 数组、`FrameInfo[] { frameIdx, durationTicks }` 以及 `bool interpolateFrames`，由 C++ 在每帧首用单次 Compute Pass 批量更新或插值所有活跃动画材质，零 RenderPass 开销；
  - **LabPBR / 扩展材质伴生贴图**：按每个 Sprite 的原始资源路径 `<namespace>:textures/<path>.png`，在当前激活的 `ResourceManager` 中自动探测同名 `<path>_n.png`（切线空间法线 xy + 视差高度 a / AO）与 `<path>_s.png`（感知光滑度 r、F0/金属度 g、孔隙度/次表面 b、自发光度 a，其中 `a == 255` 按规范视作无自发光），解码并生成 Mipmap 上传至 C++ Bindless 堆，将 `normalTexId` 与 `specularTexId` 填入同一 `MaterialEntry`（未提供 PBR 资源包时回退至默认平坦法线与根据原版方块属性如金属/水/冰/岩浆推导的启发式材质参数）。

#### 2. 方块与物品静态原型导出 (`BlockAndItemPrototypeTable`)
- **状态 ID 扁平映射**：遍历 `Block.BLOCK_STATE_REGISTRY`（`IdMapper<BlockState>`）的全部紧凑整数 `stateId`：
  - 导出方块物理光学属性：`lightEmission` (`0..15`)、`lightBlock` 不透光度、遮挡标记 `isSolidRender`、`FluidState` 类型与高度、随机偏移模式（无 / `XZ` 花草 / `XYZ` 竹子）、染色器类型（草色 / 叶色 / 枯叶色 / 水色 / 红石线亮度色 / 固定无染色）；
  - 调 `ModelManager.getBlockStateModelSet().get(state)` 收集其 `BlockStateModel` 的所有变体部件与 6 向剔除面（`Direction` Culling Mask）+ 非剔除内部面（`null` Direction）：
    - 每个 `BakedQuad` 导出为紧凑 64 Bytes 原型结构：`float3 pos[4]`、预计算几何面法线 `float3 geometricNormal` 与切线 `float4 tangent`（供法线贴图与光追交点着色使用，**彻底剔除原版烘焙进顶点的假方向光 `CardinalLighting`**）、`float2 uv[4]`、`uint32_t materialId`、`int32_t tintIndex`、`uint8_t cullFaceMask`。
- **物品几何原型**：对 `BuiltInRegistries.ITEM` 中使用烘焙四边形模型的物品（含生成式 2D 挤出层模型），按需或懒加载缓存其 `ItemQuads`（固体面列表 + 半透明面列表）为 C++ 静态 `ItemMeshPrototype`，分配 `itemMeshId`。

#### 3. 刚体骨骼立方体树导出 (`SkeletalRigPrototypeTable`)
- 遍历 `EntityModelSet` 及各 `EntityRenderer` / `BlockEntityRenderer` 持有的 `Model<?>` 实例，对每棵根 `ModelPart` 执行**确定性先序深度优先遍历（DFS）**，为每个 `ModelPart` 节点分配从 `0..N-1` 的固定 `boneIndex`：
  - **骨骼拓扑描述符**：`int16_t parentBoneIndex`（根节点为 `-1`）、`PartPose initialPose`（初始锚点与旋转缩放）；
  - **骨骼局部刚体几何**：读取 `ModelPart.cubes` 中的每个 `ModelPart.Cube`（6 个 `Polygon`，24 顶点 / 12 三角形，注意处理 `mirror` 翻转法线），写入 C++ 持久骨骼顶点/索引大缓冲，记录该骨骼的 `{ vertexOffset, indexOffset, indexCount }`。
  - **光追硬件加速优势**：因为 `ModelPart` 内的所有 `Cube` 在骨骼局部坐标系下是**绝对刚体（无顶点级软蒙皮形变，形变仅发生在骨骼间的刚体关节矩阵上）**，C++ 可在资产导入期为每根非空骨骼（或合并的刚体子部件）**一次性预构建高质量静态 `FAST_TRACE` BLAS**！运行期一个包含 12 根骨骼的运动生物在硬件光追中只需在 TLAS 中更新 12 个实例矩阵（或用 Compute Shader 将刚体骨骼快速变换到紧凑缓冲），彻底规避昂贵的每帧动态网格重拓扑与 BLAS 重建。

---

## 第四卷：逐帧 `FramePacket` 语义协议、长尾特效、全周期 UI 原生管线与调整指南

### 4.1 自定义 `Minecraft.renderFrame` 标准帧时序与主线程保活序列

在 `MinecraftMixin` 中通过 `@WrapMethod(method = "renderFrame")` 统一接管全部 5 个帧触发入口（`showWindow`、`runTick`、`doWorldLoad`、`disconnect`、`setScreenAndShow`）。无论当前处于启动红屏加载页、主菜单、进退档模态等待页还是 3D 世界内，均执行统一的 **单向七步标准帧循环**：

1. **窗口状态同步与帧首 Reflex 休眠**：
   - 调用 `window.updateFullscreenIfChanged()`，读取最新帧缓冲像素尺寸 `(fbWidth, fbHeight)` 与最小化标记 `window.isIconified()`；
   - 若窗口未最小化，调用 C++ `luciora_runtime_begin_frame(frameId, fbWidth, fbHeight, vsync, fpsLimit)`：内部按需重建/调整 `VkSwapchainKHR` 并在开启 Reflex 时执行 `vkLatencySleepNV`（随后打 `LUCIORA_SIMULATION_START` 标记）。
2. **主线程时间与非渲染状态机保活（6 项强制契约，缺一不可）**：
   - `deltaTracker.advanceRealTime(Util.getMillis())`；
   - `pauseIfInactive()`（失焦自动暂停检测）；
   - `gui.update(deltaTracker)`（推进 Toast 动画，并在启动/重载资源完毕淡出结束时令 `LoadingOverlay` 执行 `gui.setOverlay(null)`，防止键盘锁死与 `doWorldLoad` 死循环）；
   - 当 `isGameLoadFinished() && advanceGameTime && level != null` 时：
     - 调用 **`level.update()`** 推进客户端光照队列 `runLightUpdates()`；
     - 调用 **`gameRenderer.update(deltaTracker)`** 推进 `mainCamera` 插值位姿（保障 `SoundManager` 3D 音频空间定位准确）；
     - 计算 `worldPartialTicks = deltaTracker.getGameTimeDeltaPartialTick(false)` 并调用 **`pick(worldPartialTicks)`** 更新高刷新率下的 `hitResult` 与 `crosshairPickEntity`；
     - 调用 **`level.getChunkSource().flipUpdateTrackingSets()`** 消费并清空 `ClientChunkCache` 的区块加载/卸载追踪集合；
     - 若 `connection != null`，检查 `connection.getPlayerCompiledSectionCallback()`：一旦 C++ 区块池反馈玩家所在 Section 已完成首次网格/体素构建（或玩家处于建筑高度外/旁观模式），立即执行 `.run()` 通知 `LevelLoadTracker` 关闭“加载地形”界面。
3. **世界语义快照提取（仅当 `shouldRenderLevel == true`）**：
   - **成对跳过原版 `LevelExtractor.extract()` 与 `LevelRenderer.render()`**（令原版世界渲染器与第三方注入其中的钩子保持成对休眠）；
   - 由 Luciora 提取器向当帧 `FramePacket` 线性内存写入：相机与环境参数、当帧脏区块调色板与光照增量、95% 主力骨骼/物品/粒子实例流、以及 5% 长尾特殊对象纯语义参数。
4. **全周期 2D UI 状态树提取（所有帧均执行）**：
   - 更新 `WindowRenderState` 与 `OptionsRenderState`；
   - 调用原版公有方法 `gui.extractRenderState(deltaTracker, shouldRenderLevel, isGameLoadFinished())` 生成完整 `GuiRenderState`（涵盖启动 `LoadingOverlay`、主菜单 `PanoramaRenderState`、游戏内 HUD、暂停菜单、背包以及一切第三方标准 `Screen` Mod）；
   - 将 `GuiRenderState` 序列化进同一 `FramePacket` 的 UI 段，随后调用 `guiRenderState.reset()` 复位。
5. **单次跨界移交与 C++ 全管线执行**：
   - 打 `LUCIORA_SIMULATION_END` / `LUCIORA_RENDER_SUBMIT_START` 标记，调用 `luciora_runtime_submit_and_present(FramePacket*)`；
   - C++ 引擎一次性完成：待传纹理/区块 DMA 提交 → 动态材质帧插值 Compute → 3D 世界完整渲染（光栅 / 硬件光追 / 降噪 / 后处理 / 超分） → 屏幕遮挡与第一人称手部 → 菜单背景模糊 → 2D UI & 3D 背包图标原生绘制与 HDR/SDR 合成 → `vkQueuePresentKHR`。
6. **异步截图回读消费**：
   - 若本帧挂有 `F2` 截图请求或单人存档首次 `64×64` 自动缩略图请求，C++ 在呈现前将帧尾合成结果（或不含 UI 的世界图）拷贝至 Host-Readable 回读缓冲，下一帧 Fence 完成后在 Java `Util.ioPool()` 编码写出 PNG。
7. **帧率限制与遥测统计收尾**：
   - 若未由 Reflex 驱动休眠限帧，则在 `framerateLimit < 260` 时执行限帧器；更新 FPS 计数器与延迟统计环形样本库（`LatencyCollector`）。

---

### 4.2 无共享线性堆外 `FramePacket` 内存 ABI 与双线程演进边界

为同时满足**极致 FFM 零拷贝吞吐**与**未来零重构拆出独立 C++ 渲染线程**的要求，Java → C++ 每帧状态严格封装为自包含的连续线性内存包：

- **分配策略**：C++ 侧预分配 `K` 份（单线程模式 `K = 2`，双线程跨帧流水线模式 `K = 3`）固定基址、可按 2 倍自动扩容的页对齐堆外线性 Arena（默认初始 `16 MB / Slot`），通过 FFM `MemorySegment` 暴露给 Java 写入端。
- **零指针引用原则**：`FramePacket` 内绝不包含任何指向 JVM 堆对象的引用或跨帧易变裸指针；所有变长列表均表示为相对于 `FramePacket` 首地址的 `{ uint32_t byteOffset, uint32_t count, uint32_t stride }` 切片描述符（`PacketSlice`）。

```text
+-----------------------------------------------------------------------+
| FramePacketHeader (固定 256 Bytes, 64B Cache-Line 对齐)               |
| - magic / abiVersion / frameId / assetGenerationId                    |
| - swapchainWidth, swapchainHeight, guiScale, flags (shouldRenderLevel,|
|   hdrEnabled, panoramaActive, blurActive, screenshotRequested...)     |
| - CameraBlockPos (int3) + CameraOffset (float3) + ViewRotMat (mat4)   |
| - ProjMat (mat4) + PrevViewRotMat + PrevProjMat + PrevCameraDelta     |
| - EnvironmentDesc (gameTime, sunAngle, moonPhase, rainLevel, skyColor,|
|   fogColor, fogRanges, cloudColor, cloudHeight, dimensionSkyboxType,  |
|   lightmapParams[skyFactor, blockFactor, nightVision, darkness...])   |
| - PacketSlice 索引表: chunkUpdates, chunkUnloads, skeletalInstances,   |
|   boneMatrices, rigidItems, firstPersonHand, particles, worldTexts,   |
|   ropesAndCurves, beamsAndBolts, lineOutlines, uiStrata, uiDraws,     |
|   ui3dItems, uiPiPModels                                              |
+-----------------------------------------------------------------------+
| Linear Payload Arena (按 16-Byte 对齐紧密顺次排布各变长数据数组)       |
+-----------------------------------------------------------------------+
```

- **单线程 → 双线程平滑切换机制**：
  - **一期（主线程同步低延迟模式）**：Java 主线程在 `Slot[frameId % 2]` 写完 `FramePacket` 后，在同一线程直接调用 `luciora_runtime_submit_and_present(&Slot)`，CPU 侧输入采样到命令提交无跨线程排队延迟。
  - **二期（跨帧双线程高吞吐模式）**：仅需将 `luciora_runtime_submit_and_present` 改为向 C++ 独立渲染线程投递已封口的 `Slot[N]` 信号并立即返回主线程推进 `Frame N+1` 的逻辑与提取；静态资产重载/销毁消息同样附着 `assetGenerationId` 按帧序号排队消费，**上游所有提取器代码无需改动一行**。

---

### 4.3 体素世界增量同步协议（无视锥死角的 C++ 原生区块池）

为彻底解决原版区块池“丢失法线/PBR 材质”以及“主视锥背面区块未进绘制列表导致光追阴影、环境反射与全局光照漏光”的两大顽疾，区块数据在体素层移交 C++：

1. **脏事件捕获 (`LucioraLevelExtractor`)**：
   - `setLevel(null)` / `allChanged()`：向下一份 `FramePacket` 写入 `WORLD_RESET` 标记与新视距 `renderDistance`；
   - 网络区块整列加载（`ClientChunkCache` 新增列）或 `setSectionDirty(sx, sy, sz)`：将打包的 `long sectionNode = SectionPos.asLong(sx, sy, sz)` 记入去重脏集合 `dirtySections`。
2. **邻接完备性门控与整块序列化**：
   - 每帧从 `dirtySections` 按距相机由近及远取出预算内的脏 Section（玩家脚下及玩家亲手修改的 Section 强制当帧提取）；
   - 校验水平四邻Chunk均已加载进 `ClientChunkCache` 后，直接导出该 `16×16×16` `LevelChunkSection` 的紧凑快照：
     - **方块状态体素**：若 `section.hasOnlyAir()`，仅写单字节 `EMPTY` 标记；否则将 `PalettedContainer<BlockState>` 的局部调色板（局部索引 → 全局 `stateId` 映射表）与 4096 格压缩位流（或解包为 `uint16_t[4096]` `stateId`，仅 `8 KB`）直接写入载荷区；
     - **生物群系与染色网格**：导出 `4×4×4` 生物群系草色/叶色/水色 RGB 采样网格（`64 × 4 B = 256 B`，在 C++ 网格化时由 GPU/SIMD 执行三线性平滑染色插值）；
     - **双通道 4-bit 光照页**：从 `LevelLightEngine` 读取该 Section 的 `BLOCK` 与 `SKY` `DataLayer`（若均匀全 `0` 或全 `15` 仅写 `1 B` 常量标记，否则直接 `memCopy` `2048 B` 原始半字节数组）。
3. **C++ 原生体素池、GPU 网格化与全向 BLAS 维护**：
   - C++ 在持久环形三维哈希/滑动窗口体素池（`3D Toroidal Section Table`）中落盘体素与光照数据；
   - 利用 `Async Compute`（或后台 C++ 线程池）对照邻接 Section 体素执行隐藏面剔除、流体坡度顶点高度计算、跨边界平滑顶点 AO，直接生成带真实切线空间与 `materialId` 的紧凑面片写入 C++ VMA TLSF MegaBuffer；
   - **全向加速结构**：视距范围内所有非空 Section 的网格与地形 BLAS 均常驻显存；主光栅通道可用相机视锥 + GPU Hi-Z 深度金字塔做极致间接剔除（`vkCmdDrawIndexedIndirectCount`），而光线追踪 TLAS 则同时包含相机背后与头顶的完整邻近区块，确保阳光阴影、水面反射与多次弹射 GI **零视锥裁剪伪影**。

---

### 4.4 95% 主力动态对象协议与解析级 3D 骨骼运动矢量

1. **骨骼实体与方块实体 (`SkeletalInstanceDesc` + `BoneMatrixStream`)**：
   - Java 遍历世界内可见半径（光追开启时采用以相机为中心的全向球形半径而非窄视锥，确保背后生物能投射阴影）内的 `Entity` 与 `BlockEntity`：
     - 调用原版 `entityRenderDispatcher.extractEntity(entity, partialTicks)` 与对应 `Model.setupAnim(state)`（包括盔甲层、鞘翅层、头部装备等附属子模型）；
     - 按 3.4 节注册的确定性骨骼 DFS 顺序，在 Java 侧或直接导出每根骨骼局部 `PartPose (x, y, z, xRot, yRot, zRot, xScale, yScale, zScale, visible)` 由 C++ SIMD 批量累乘为相对相机原点的模型骨骼矩阵 $M_{i, b}^{(t)} \in \mathbb{R}^{3\times 4}$；
     - 每个实例附带稳定持久键 **`uint64_t stableInstanceKey`**（实体取 `(entityId << 8) | layerSlot`，方块实体取 `BlockPos.asLong()`）以及材质/染色/受伤闪烁（`overlayCoords`）/光照参数与附魔流光类型。
   - **解析级精确 3D Motion Vector 推导（无需双遍 Java 提取）**：
     C++ 持久哈希表自动缓存上一帧每个 `(stableInstanceKey, boneIndex)` 的世界相对矩阵 $M_{i, b}^{(t-1)}$（首帧出现时置 $M^{(t-1)} = M^{(t)}$）。对骨骼局部空间内的任意刚体顶点 $\mathbf{p}_{\text{local}}$，其在当前帧与上一帧的相机空间坐标分别为：
     $$\mathbf{p}_{\text{cam}}^{(t)} = M_{i, b}^{(t)} \mathbf{p}_{\text{local}}, \qquad \mathbf{p}_{\text{cam}}^{(t-1)} = \bigl(M_{i, b}^{(t-1)} + \Delta \mathbf{C}_{t \to t-1}\bigr) \mathbf{p}_{\text{local}}$$
     其中 $\Delta \mathbf{C}_{t \to t-1} = (\text{CameraBlockPos}_{t-1} - \text{CameraBlockPos}_t) + (\text{CameraOffset}_{t-1} - \text{CameraOffset}_t)$ 为整数+亚格双精度对齐的帧间相机位移。再分别左乘 $P^{(t)} R_{\text{view}}^{(t)}$ 与 $P^{(t-1)} R_{\text{view}}^{(t-1)}$，即可在片元/光线命中着色器中算出**亚像素级零误差屏幕与三维空间速度矢量**，完美喂养 TAA、DLSS/FSR/XeSS 超分与 SVGF/NRD 光追降噪器。
2. **刚体物品、移动方块与第一人称手部 (`RigidMeshInstanceDesc`)**：
   - 地上掉落物、展示框物品、活塞移动方块均只需传输 `{ prototypeId, currTransform3x4, stableInstanceKey, lightCoords, overlayCoords, tintColors[3], foilType }`；
   - **第一人称手臂与手持物**：提取 `PlayerRenderState.firstPersonHandsAndItems`，使用手部专属透视 FOV 矩阵（及受击/行走摇晃矩阵）将左右手臂骨骼与手持物品（或双持/单持地图画 `nativeTexId`）作为独立近景层实例送入 `FramePacket`，并附带 `PlayerRenderState` 中的水下贴图、火焰燃烧、方块内窒息贴图与不死图腾激活弹出动画参数，由 C++ 在主世界后、UI 前按独立深度层原生渲染。
3. **四方形粒子流 (`ParticleInstanceDesc`)**：
   - 直接读取 `ParticleEngine`（或 `QuadParticleRenderState`）的活跃粒子数组，每粒子固定 **48 Bytes**：`float3 cameraRelPos`、`float4 quatRotation`、`float scale`、`float4 uvRect`、`uint32_t rgbaColor`、`uint32_t materialAndLight`，由 C++ GPU 实例化或 Billboard Ray-Intersection 着色。

---

### 4.5 5% 长尾特殊对象纯语义协议与 C++ 原生重实现方案

所有不归属 `BlockStateModel` 或 `ModelPart` 的原版长尾对象均**严禁在 Java 侧生成三角形流**，统一提取最小完备语义描述符交由 C++ 原生渲染：

| 长尾类别 | 覆盖的原版对象 | `FramePacket` 语义描述符结构 | C++ 原生重实现算法 |
| :--- | :--- | :--- | :--- |
| **1. 世界空间富文本**<br>(`WorldTextRunDesc`) | 木牌/悬挂告示牌正反面文字、生物/玩家悬浮名牌（含发光 8 向描边与半透明底框） | `mat4 worldToCamPose`、`uint32_t flags`（`seeThrough` / `polygonOffset` / `glowingOutline`）、`uint32_t bgColor`、`uint16_t lightCoords` + 经 `Font.prepareText` 排版产出的紧凑字形列表 `GlyphQuad[] { nativeFontTexId, x0, y0, x1, y1, u0, v0, u1, v1, abgrColor }` | C++ 在世界不透明/半透明及透视层用统一 Instanced SDF/Bitmap Glyph Shader 绘制，发光文字在片元或单遍多偏移实例中直接硬件合成，并可赋予真实自发光辐射度参与局部 GI。 |
| **2. 物理悬链与抛物曲线**<br>(`CurveStripDesc`) | 拴动物的拴绳（`Leash`）、钓鱼竿抛出的鱼线（`FishingHook`） | `uint8_t curveType`（`LEASH` / `FISHING_LINE`）、`float3 startCamRelPos`、`float3 endCamRelPos`、`float thickness`（拴绳 `0.05` / 鱼线像素等宽）、`uint16_t startLight, endLight`、`bool slack` | C++ Vertex / Mesh Shader 按 `gl_VertexIndex` 在 GPU 上实时分段求值二次下垂曲线（精确还原原版 `slack` 分段公式与 `0.7/1.0` 交替编织色，或升级为圆柱体法线着色并写入曲线光追包围盒）。 |
| **3. 程序化能量光束、闪电与传送门**<br>(`ProceduralEffectDesc`) | 信标光柱、守卫者蓄力激光、末影水晶治疗光束、闪电束、末影龙死亡光射线、末地传送门/折跃门 | `uint8_t effectType`、`float3 origin`、`float3 targetOrExtent`、`uint32_t primaryColor`、`float animationTime`、`uint64_t deterministicSeed`（闪电分叉种子）、`uint32_t faceMask`（传送门可见面） | - 光束与闪电：在 C++ GPU 端程序化生成旋转双层棱柱/分叉折线网格，直接作为**真实高亮度体积发光体（Emissive Analytical/Mesh Light）**注入光照与泛光管线；<br>- 末地传送门：在 C++ 片元着色器原生计算 16 层视差星空投影矩阵叠加。 |
| **4. 选框与调试几何基元**<br>(`DebugAndOutlineDesc`) | 准星指向方块的 `VoxelShape` 选框、高对比度双层选框、`F3+B` 实体碰撞箱与各类 `Gizmos` | `LineSegment[] { float3 p0, float3 p1, uint32_t abgrColor, float lineWidth, bool depthTest, bool alwaysOnTop }` 及半透明调试盒 `Box[]` | C++ 使用屏幕空间抗锯齿宽线展开管线（Screen-Space Thick Line Shader）统一批次绘制，天然无视 Vulkan 驱动是否支持硬件 `wideLines`。 |

*(注：原版 `ShadowFeatureRenderer` 的贴地假圆形黑影在开启 C++ 真实阴影/光追阴影时默认关闭丢弃，仅在无阴影极速档位下按需用投射贴花 Decal 原生绘制。)*

---

### 4.6 全周期 2D UI 与界面内 3D 图标原生合成管线

从游戏窗口弹出的第一帧 `LoadingOverlay`（红底 Mojang 徽标与进度条）、主菜单旋转全景图（`PanoramaRenderState`）到世界内 HUD 与背包界面，均由 C++ UI 合成器统一绘制：

1. **`GuiRenderState` 分层扁平化序列化**：
   - 若 `guiRenderState.panoramaRenderState != null`（主菜单背景），在 `FramePacket` 置位全景图标记并传入旋转角 `spin` 与天空盒 `nativeTexId`，由 C++ 先渲染背景立方体贴图。
   - 按 `GuiRenderState` 的层级树 `strata`（每个 `Stratum` 内按 `Node -> Node.up` 从底到顶，精确遵循原版相交包围盒自动抬升层级的拓扑关系）线性导出两段绘制序列：`uiDrawsBeforeBlur`（`0 .. firstStratumAfterBlur - 1`）与 `uiDrawsAfterBlur`（`firstStratumAfterBlur .. end`）：
     - 常规 2D 图元（`BlitRenderState`、`TiledBlitRenderState`、`ColoredRectangleRenderState`、`GlyphRenderState` 及由 `GuiTextRenderState.ensurePrepared()` 展开的字形）统一编码为紧凑 48 Bytes `UiQuadPrim { float2x3 pose2D, float4 rectXY, float4 uvRect, uint32_t abgrColor, uint32_t nativeTexId, uint16_t samplerId, uint8_t blendVariant, uint16_t scissorIdx }`；
     - **界面内 3D 物品 (`GuiItemRenderState`)**：不生成 2D 顶点，而是导出 `{ itemPrototypeId / blockModelRefs, tintColors, foilType, pose2D, slotBounds, scissorIdx, isOversized }`。C++ 内部维护原生 `NativeGuiItemCache` 离屏图集：对当帧首次出现的物品模型键用正交投影 + `ITEMS_3D` / `ITEMS_FLAT` 双平行光在 GPU 快速光栅化进缓存槽，随即转为一条标准预乘纹理 `UiQuadPrim` 合批绘出；
     - **界面画中画模型 (`PictureInPictureRenderState`)**：将背包 3D 玩家小人（`GuiEntityRenderState`，导出其骨骼 `TRS` 数组）、附魔台书本、旗帜预览、F3 性能饼图导出为 `UiPiPViewportDesc`，由 C++ 在独立小视口/Scissor + 深度缓冲上直接调用原生骨骼/几何渲染器绘制。
2. **模糊分界与 6 类混合方程的 SDR / HDR 精确合成**：
   - C++ 先将 `uiDrawsBeforeBlur` 绘制在主画面缓冲（世界帧为已完成色调映射或保持线性 HDR 的 3D 世界画面；纯菜单帧为全景图或 `clearColorOverride` 纯色底）之上；
   - 若 `uiDrawsAfterBlur` 非空且 `menuBlurRadius > 0`，立即在 GPU 上对当前画面执行 **Dual-Kawase / 可分离高斯 Compute Blur**，再继续在其上绘制 `uiDrawsAfterBlur`；
   - **6 类 `GuiRenderPipelineVariant` 原生着色与 HDR Paper-White 适配**：
     - `DEFAULT` / `TEXTURED` / `TEXT`：标准直通 Alpha 混合（HDR 模式下先将 sRGB UI 颜色转换至线性空间并乘以用户可配的 `uiPaperWhiteNits / referenceNits` 比例系数，确保高动态范围画面下白色文字清晰不刺眼）；
     - `TEXTURED_PREMULTIPLIED_ALPHA`（供 3D 物品缓存槽使用）：`ONE, ONE_MINUS_SRC_ALPHA`；
     - `OPAQUE_TEXTURED_BACKGROUND`：关闭混合直接覆写；
     - `VIGNETTE`（暗角）：对目标缓冲 RGB 直接乘 `(1 - clamp(srcRGB, 0, 1))`（在线性 HDR 与 SDR 下均保持自然的光学渐晕变暗，绝不发灰或丢失高光层次）；
     - `CROSSHAIR` / `INVERT`（反色准星）：在感知亮度/色调映射空间对覆盖像素求感知反色（避免在 >1.0 线性 HDR 高光像素上直接算 `1.0 - dst` 产生负值色偏！），保证在刺眼太阳、雪地与漆黑洞穴前准星始终具备最高对比度；
     - `TEXT_HIGHLIGHT` / `NAUSEA_OVERLAY` / `MOJANG_LOGO`：受控饱和加法混合。

---

### 4.7 多 Mod 并存行为矩阵与未来局部决策调整指南

#### A. 第三方 Mod 兼容性与运行表现矩阵

| 第三方 Mod 类型 | 代表性模组举例 | 加载期表现 | 运行期表现与机制解释 |
| :--- | :--- | :---: | :--- |
| **游戏逻辑 / 网络 / 音效 / 性能杂项** | Lithium、FerriteCore、各类玩法与维度数据包 Mod | 零冲突 | **100% 正常生效**（逻辑运行于服务端或客户端 `tick()`，与渲染接管正交）。 |
| **标准 2D 界面与配置交互 Mod** | ModMenu、Cloth Config、JEI / REI（标准列表与槽位）、Jade（HUD 面板模式）、聊天增强 | 零冲突 | **正常显示且可完整交互**（通过 `Screen` / `Hud` → `GuiGraphicsExtractor` 写入 `GuiRenderState`，由 C++ UI 合成器统一绘出，3D 物品槽位走 C++ 原生物品缓存）。 |
| **标准 JSON 模型新方块 / 新物品 Mod** | 绝大多数装饰方块、新矿石武器、生物群系扩展 Mod | 零冲突 | **3D 世界与背包均正常渲染**（加载期烘焙进 `BlockStateModelSet` / `AtlasManager`，随静态资产导出器自动进入 C++ 原型池）。 |
| **基于 `EntityModelSet` / `ModelPart` 的新生物 Mod** | 标准骨骼动物/怪物扩展 Mod | 零冲突 | **骨骼动画正常渲染**（只要其 `EntityRenderer` 走标准 `Model` + `ModelPart` 提交体系，即可被骨骼树导出器与 `TRS` 提取器自动接管）。 |
| **注入原版世界渲染管线的优化或视觉特效 Mod** | 注入 `LevelRenderer`、`SectionCompiler`、`PostChain`、`WorldRenderEvents` 的传统光影/区块渲染/世界内线框叠加 Mod | **零织入冲突**（不会报 `MixinApplyError` 崩在启动期） | **静默休眠（功能不生效但不引发崩溃或泄漏）**：因为 `LevelExtractor.extract` 与 `LevelRenderer.render` 整链成对跳过，其渲染钩子不被调用，也不会触发半截生命周期撕裂。 |
| **底层图形 API / RHI 替换类 Mod** | 同样替换 `GpuBackend`、强行锁回 OpenGL 并强转 `GlDevice`、或同样短路 `Minecraft.renderFrame` 的底层引擎 Mod | 物理互斥 | **唯一不兼容边界**：同一窗口与游戏进程只能有一个主控 `GpuBackend` 与 Swapchain 拥有者，可在启动期检测并给出明确提示。 |

#### B. 模块化弹性调整指南（若未来需局部修正某项决策）

本规范将各子系统按严格契约解耦，未来若实验需求变化，可按以下最小爆炸半径独立调整，不影响其余卷章：

1. **若想从「单线程同步交接」升级为「Java `Frame N+1` ∥ C++ 独立渲染线程 `Frame N`」**：
   - **改动边界**：仅修改 4.1 节第 5 步的跨界调用点（改为投递 `FramePacket` 环形槽位信号）与 C++ 交换链线程亲和度；**第三卷静态资产导出协议与第四卷所有 `FramePacket` 数据结构无需修改**。
2. **若遇到极复杂的第三方科技 Mod 自定义异形机器（不走 `BlockStateModel` 也不走 `ModelPart`，而是手写 `CustomGeometryRenderer` 搓顶点）且希望兼容显示**：
   - **改动边界**：无需推翻 4.4 / 4.5 节的主力纯原生协议，只需在 `FramePacketHeader` 中新增一个**默认关闭、按需对非原版命名空间开启的 `modFallbackMeshSlice`**，仅对 `namespace != "minecraft"` 的未知自定义 `SubmitNode` 收集其少量三角形送入 C++ 通用动态网格通道即可，原版 100% 对象仍走纯原生语义管线。
3. **若想在特定实验分支对比「Luciora 原生管线」与「100% 原版 Vulkan 管线」的绝对帧率/延迟**：
   - **改动边界**：由于原版后端替换点仅在 `MinecraftMixin.<init>` 一行（`PreferredGraphicsApi.getBackendsToTry()`），只需通过一个启动 JVM 参数（如 `-Dluciora.vanillaBackend=true`）放行原版 `VulkanBackend` 并在 `renderFrame` 走 `original.call(advance)`，即可在同一构建产物与同一测试存档下执行严格的 A/B 基准对照。
