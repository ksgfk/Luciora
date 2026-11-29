> - 适用: 修改 shader 资产、离线编译、容器解析与内置资源加载
> - 权威: 本文维护 Raynium shader pack 格式、来源与寿命；C ABI 布局归互操作文档
> - 锚点: `native/include/raynium/shader/srp_shader_pack.h`, `native/src/shader/srp_shader_pack.cpp`, `native/tools/shader_pack.cpp`, `native/shaders/terrain.hlsl`, `tools/compile_shader_pack.py`, `tools/shader_pack.py`, `src/client/java/dev/raynium/bridge/NativeShaderPack.java`, `src/client/java/dev/raynium/client/renderpearl/BuiltinShaderPack.java`, `native/shaders/vanilla/shadow.shader.json`, `gradle/native.gradle`, `src/client/resources/assets/raynium/shaderpacks/srp-programs.json`

# Shader pack

## 资产与编译

客户端发行包以 `assets/raynium/raynium/shaders/default.rnsp` 收录离线编译的默认 v2 家族包，含下表 18 个命名着色器。`srp-programs.json` 是 Java 运行时的内置程序目录，将 133 组着色器输入对应的 132 个不同程序键映射到材质、Pass、变体和活跃绑定。共享程序的 MC 管线各自保留声明的混合状态和顶点布局。[默认包构建](../guide/build-test.md#生成默认着色器包) · [目录生成](../../tools/vanilla_srp.py)

| 着色器 | 原版程序键 | 接口与用途 |
| --- | ---: | --- |
| [GUI](../../native/shaders/ui/gui.shader.json) | 2 | 对应 `core/gui` 与 `core/position_tex_color`。 |
| [文字](../../native/shaders/ui/text/text.shader.json) | 12 | 彩色与灰度字形覆盖 GUI、世界、透视文字及三个 OIT 阶段。GUI 与世界使用各自的 Pass。 |
| [图集动画](../../native/shaders/ui/animate_sprite.shader.json) | 2 | 拷贝指定 mip 或在两个帧间插值，从顶点编号解码插帧进度。 |
| [光照图](../../native/shaders/ui/lightmap.shader.json) | 1 | 根据天空、方块光、夜视、黑暗与亮度参数生成 16×16 光照图。 |
| [全屏颜色与深度](../../native/shaders/vanilla/oit_fullscreen.shader.json) | 5 | 颜色与深度拷贝、深度整合、OIT 深度范围裁切与最终合成。 |
| [实体](../../native/shaders/vanilla/entity/entity.shader.json) | 27 | `core/entity` 的宏组合按普通、深度范围、透射率和累积颜色分配。每组均有即时顶点与 80 B 刚体实例两个变体。 |
| [物品](../../native/shaders/vanilla/entity/item.shader.json) | 8 | 普通裁切、附魔闪光和使用独立 `UV3` 的特殊闪光，共用实体的光照、叠色和雾计算。 |
| [方块即时绘制](../../native/shaders/vanilla/block/block.shader.json) | 6 | `core/block` 应用 `ModelOffset`，支持不透明、两种 alpha 裁切阈值及三阶段 OIT。 |
| [基础几何](../../native/shaders/vanilla/primitive/primitive.shader.json) | 21 | 普通颜色和纹理、轮廓、水体遮罩、方块破坏、信标光束、闪电、拴绳和附魔闪光。星辰与水体遮罩共用相同源码键，管线各自保留附件和写掩码。 |
| [线与点](../../native/shaders/vanilla/strokes/strokes.shader.json) | 8 | 普通、深度范围、透射率和累积阶段各有线与点变体。线条依据投影与屏幕尺寸展开像素宽度，保留端点的裁剪深度。Vulkan 先合成投影与缩放矩阵，再合成模型视图矩阵。 |
| [MC 地形](../../native/shaders/vanilla/terrain/terrain.shader.json) | 12 | 区段与 MULTIDRAW 输入各对应不透明、裁切、透明三种表面和三阶段 OIT。MULTIDRAW 从实例流读取区块位置与可见度。另有六个专用驻留变体，使用同一 shader ID 和 Pass 掩码 1。 |
| [天空与环境](../../native/shaders/vanilla/environment/environment.shader.json) | 7 | 天空雾、分层的末地传送门与折跃门，以及世界边界的普通和 OIT 阶段。 |
| [云](../../native/shaders/vanilla/clouds/clouds.shader.json) | 4 | 从 `R8_SINT` 纹素缓冲的三个值解码单元格和面标志，根据顶点编号生成每面的四个角。 |
| [全景图](../../native/shaders/ui/panorama.shader.json) | 1 | 以位置向量为方向采样立方体纹理。 |
| [实体阴影](../../native/shaders/vanilla/shadow.shader.json) | 4 | 四个阶段各有即时与实例化变体。56 B 实例记录保存两条边和 UV。 |
| [粒子](../../native/shaders/vanilla/particle.shader.json) | 4 | 四个阶段各有即时与实例化变体。56 B 实例记录保存位置、大小、旋转、UV、颜色与光照。 |
| [后处理](../../native/shaders/post/effects.shader.json) | 8 | 五条内置链共用八种 VS/FS 组合。蜘蛛视角的裁切阶段使用旋转缩放顶点着色器，其余使用全屏三角形。 |
| [上屏](../../native/shaders/ui/output.shader.json) | 0 | 渲染器按 `raynium:output` 名称查找。 |

末地传送门和折跃门在两种后端使用同一组预计算旋转值，在齐次坐标上应用逐层变换后进行投影除法。[环境着色器](../../native/shaders/vanilla/environment/environment.hlsli)


`exportVanillaPipelines` 从锁定的 MC 类导出管线身份，直接读取同一版本客户端 JAR 中的着色器及后处理链。它使用与外部 GLSL 运行时相同的 shaderc include 回调记录各宏组合实际读取的头文件。离线构建器将这些输入对应到手写 HLSL 描述符与 DXC 的双目标反射。发行校验核对原版输入索引和 v2 目录的程序键、包内 Pass 与变体接口。[构建与测试](../guide/build-test.md)

## 加载与所有权

设备创建时，`RayniumGpuBackend` 从模组容器读取 v2 默认包，经 `createRenderer` 传给 `rn_create_renderer`。工作线程固定该包的驻留地形与默认上屏材质。地形使用实际阶段的活跃绑定，视图常量在组 0，OIT 纹理在组 1，图集、光照图与采样器在组 2。注册表中使用原版程序键的管线时，从本轮 `ShaderSource` 的快照中按 shader ID 取包，固定各自的 Pass 和变体。没有关联重载快照的调用方使用当时生效的包组。工作线程按当前后端和变体的反射结果建立 GPU 布局，只包含该变体使用的绑定和 Push Constants。例如，纯色 GUI 使用投影和动态变换，采样 GUI 还使用纹理与采样器。[设备创建](../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuBackend.java) · [管线注册](../../src/client/java/dev/raynium/client/renderpearl/RayniumGpuDevice.java) · [变体布局](../../native/src/shader/srp_shader_library.cpp)

`RayniumPrograms` 用 MC 声明核对 uniform、顶点格式和推送常量容量。对表中使用原版程序键的管线，随包目录给出 MC 属性与资源名，当前 v2 包的后端变体决定实际使用的输入、组号、绑定号和常量大小。同名覆盖包可以移动资源绑定，或只使用目录中一部分输入。后台任务准备 CPU 数据，所属线程的 `finishCompile()` 注册管线。符合原版实例化条件时，另解析伴生变体；覆盖包缺少该变体时使用即时几何。共享程序的管线各自保存顶点布局、深度、剔除及混合状态。原版实体法线使用四分量归一化顶点格式，着色器读取前三个分量。工作线程按原缓冲格式创建 PSO，并核对标量类型和可读取的分量数。[变体接口映射](../../src/client/java/dev/raynium/client/renderpearl/ShaderVariantRoutes.java) · [管线准备](../../src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java)

MC 的一条绘制命令携带一段 Push Constant 数据。v2 光栅管线支持所选变体有零个或一个活跃常量块。存在常量块时，按当前后端反射的块 ID 和字节数写入；生成原版程序目录时也核对双目标的活跃块与大小。[光栅管线解析](../../native/src/tape/immediate_pipeline.cpp) · [离屏常量读回](../../src/test/java/dev/raynium/bridge/NativeShaderResourcesTest.java)

## v2 资源包与松散 HLSL

MC 26.3 的 `ShaderManager.loadConfigs` 返回前，Raynium 从同一资源管理器下生效的 `assets/<namespace>/raynium/shaders/` 读取 `.rnsp` 与 `.shader.json`。快照按 shader ID 索引到提供它的包，与本轮 `ShaderSource` 关联，供必需、可选和懒创建的管线使用。描述符的 `passes[].source` 从该命名空间的着色器根解析。双引号 `#include` 先查源文件所在目录，再查着色器根；尖括号优先查同命名空间的根，再查 `assets/radray/raynium/shaders/` 中的 RadRay 系统头，显式 `namespace:path` 可引用其他命名空间的头。只接受字面量路径。`ShaderPackResources` 以同一次准备读取的源码和递归包含内容编译，按编译策略、两个载荷的摘要、描述符 ID、描述符全文及源码路径和内容计算 v3 缓存键。命中时直接读取包，未命中时原子发布至游戏目录 `.raynium/shader-cache/v3/`。[重载入口](../../src/client/java/dev/raynium/client/renderpearl/ShaderPackReloader.java) · [依赖解析](../../src/client/java/dev/raynium/client/renderpearl/ShaderPackResources.java)

内置 HLSL 和松散着色器共用目标适配头 `<raynium:common/rn_target.hlsli>`。`rnTargetClip` 适配裁剪空间 Y，`rnClipToUvProj` 从原始裁剪坐标生成齐次纹理投影，`rnClipW` 在片元阶段恢复裁剪空间 w。使用起始顶点或实例编号的着色器在文件作用域展开 `RN_DECLARE_DRAW_BASES`，再调用 `rnApplyVertexBase` 或 `rnApplyInstanceBase`。材质描述符在 `tags` 中设置 `"raynium:draw_bases": "d3d12"`，由即时管线绑定 DXIL 的组 3、b1。SPIR-V 直接使用内建编号。传送门与折跃门在两个目标上共用 16 层旋转常量和齐次投影。[目标适配头](../../native/shaders/common/rn_target.hlsli) · [环境材质](../../native/shaders/vanilla/environment/environment.hlsli)

松散世界着色器用 `#include <raynium:common/per_view.hlsli>` 引入随包的 `PerView` 声明。共享 HLSL 头在组 0 的 b0 定义 352 B 布局，包括最终投影、视图旋转、相机分块位置、雾、天空、天气和相对世界边界。组内槽号由反射定位。调用方显式提供同名缓冲时使用该绑定。[HLSL 布局](../../native/shaders/common/per_view.hlsli) · [跨语言布局](interop.md)

v2 使用 80 B 小端包头，包含总长、整包 CRC32、工具链身份和六组段偏移与长度。六段依次存放字符串、shader 记录、Pass、反射家族、按目标和 XXH3-128 去重的阶段字节码，以及家族变体的阶段绑定。读端按目标接口核对阶段。包大小上限为 64 MiB。[C++ 编解码](../../native/src/shader/srp_shader_pack.cpp) · [Python 编解码](../../tools/srp_shader_pack.py)

MC 接受必需管线后，`ShaderManager.apply` 在切换管线缓存前提交当前命令带并发布同一份 v2 快照，实例化资格表随该轮管线切换。失败的必需管线不会触发这次发布。前端按完整字节复用已解码的包。工作线程复用同一包的 `ShaderAsset` 和材质，并在批次解码前切换按名查询的包组。重复的 shader ID 和不兼容的保留上屏接口会被拒绝。旧管线固定注册时的包，资产和失效 PSO 随帧槽退役。上屏查找 `raynium:output` 的 `raynium:immediate` Pass，卸载该 Pass 后使用 renderer 创建时固定的上屏资源。[重载发布点](../../src/client/java/dev/raynium/client/mixin/backend/ShaderManagerMixin.java) · [工作线程资产](../../native/src/shader/srp_shader_library.cpp) · [上屏](../../native/src/tape/output_pass.cpp)

`NativeRenderer.registerMaterial(shaderId)` 返回一个固定到注册时包版本的原型句柄。多个句柄共享该版本的材质与着色器资产。同名包替换或卸载后，旧句柄仍可绘制。关闭句柄后，新录制会被拒绝，已录入的命令带保有引用直至消费或丢弃。[材质句柄](../../src/client/java/dev/raynium/bridge/NativeMaterial.java)

命令带的 `blitMaterial` 向指定纹理第零级绘制全屏三角形。传入 shader ID 时从该批次的包组取材质，传入原型句柄时取固定版本，再按模式、Pass 掩码和家族变体名选程序。光栅参数取实际目标格式并使用默认颜色状态。输入为按名称给出的二维纹理和录制时复制的常量块。建图时依当前变体声明读取，`Prepare` 按反射的组号和绑定号取参数集。模式或变体缺失时跳过该绘制。[命令录制](../../src/client/java/dev/raynium/client/renderpearl/CommandTape.java) · [全屏 Pass](../../native/src/pipeline/data_driven_blit_pass.cpp)

## 原版 GLSL 资源包着色器

MC 26.3 的 `ShaderManager.loadConfigs` 读取生效的着色器、include 和后处理链。Raynium 按实际提供资源的原版 pack 对象记录文件，记录随这次加载返回的 `ShaderSource` 使用。离线索引保存原版静态管线的字段名、各变体经宏预处理实际读取的头文件及源码摘要。运行时从这些静态字段及其 OIT 阶段对象取得静态管线的原版身份。Mod 注册同位置对象或懒创建新对象时，即使能共享内置程序，也使用普通绘制。[离线输入导出](../../src/test/java/dev/raynium/client/renderpearl/ExportVanillaShaderInputs.java) · [资源来源](../../src/client/java/dev/raynium/client/mixin/backend/ShaderManagerMixin.java) · [原版管线判定](../../src/client/java/dev/raynium/client/renderpearl/VanillaShaderInputs.java)

对候选内置程序，逐项核对根源码和活跃 include 的摘要。原版对象只有在这些文件均由原版提供时才有实例化资格。外部包逐字节覆盖活跃头时仍可复用内置程序，该对象按普通路径绘制。未选中的条件分支对该变体没有影响。动态 `PostChain` 阶段在首次编译前关联链 ID、本轮解析的定义和阶段序号，同时核对原版定义摘要及链 JSON 来源。[管线路由](../../src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java) · [后处理阶段](../../src/client/java/dev/raynium/client/mixin/backend/PostChainMixin.java)

即时管线未命中内置程序时，shaderc 用本轮 `ShaderSource` 和宏预处理 VS、FS。v4 缓存键包含根源码及 ID、实际读取的 include、平台头、宏、图元拓扑、纹素缓冲格式、工具链和编译选项，以及 shaderc、SPIRV-Cross、主库和 DXC 的摘要。点图元还将槽号、步进、步长、属性名、格式与偏移计入键。进程内缓存按包字节数计权，单项至少 256，总上限为 16 MiB。同键请求共享加载结果。磁盘缓存位于游戏目录 `.raynium/shader-cache/v4/<键>.zip`，含双目标 v2 包和 GLSL 接口名称映射。[输入预处理](../../src/client/java/dev/raynium/client/renderpearl/GlslInputs.java) · [缓存与原子发布](../../src/client/java/dev/raynium/client/renderpearl/ShaderProgramCache.java)

shaderc 生成 Vulkan 1.2 SPIR-V。Java 按跨阶段位置裁剪输出、拆分图像与采样器，按 SPIR-V 成员偏移、数组和矩阵步长将常量块读取改写为 `uint4[]` 读取。固定数组支持动态下标，行主序和列主序矩阵按修饰符重建。顶点入口负责点展开、地形逻辑编号和目标坐标。Vulkan 直接使用变换后的阶段字节码，D3D12 使用 SPIRV-Cross 生成 HLSL，由随包 DXC 编译为 DXIL。[IL 变换入口](../../src/client/java/dev/raynium/client/renderpearl/spirv/SpirvPipelineTransformer.java) · [常量块读取](../../src/client/java/dev/raynium/client/renderpearl/spirv/RawBlockLoadLowerer.java)

内存编译描述符的 Pass 可在 `spirv.vertex` 和 `spirv.pixel` 中引用源数组内的两个预编译阶段，同时用 `source` 提供 DXIL 的 HLSL 输入。该路径接受单变体，核对唯一入口、执行模型、顶点签名、活跃绑定和推送常量，再合并两个目标的布局。各后端使用各自实际活跃的接口。[混合包编译](../../native/src/shader/shader_pack_compiler.cpp) · [Vulkan 阶段反射](../../native/src/shader/spirv_reflection.cpp)

外部即时程序支持浮点、归一化、有符号整数和无符号整数的 2D、2DArray、Cube、CubeArray 采样以及带声明格式的纹素缓冲；浮点采样器可以读取深度。整数纹理校验分量符号和最近邻过滤。单层二维数组及单元素立方体数组按绑定维度创建视图。地形以外的即时管线准备失败时返回 `CompiledRenderPipeline.Pending.NULL`。[资源路由](../../src/client/java/dev/raynium/client/renderpearl/ShaderVariantRoutes.java) · [绘制绑定](../../src/client/java/dev/raynium/client/renderpearl/RayniumRenderPassBackend.java)

原版地形优先编译生效的覆盖。驻留路径使用通过接口检查的 MULTIDRAW `raynium:vanilla_compat` Pass，绑定该次绘制的 MC uniform 和采样器。16 B 实例包含区块位置与淡入起点，着色器用本视图时间恢复浮点可见度。覆盖读取 `gl_VertexIndex` 或 `gl_InstanceIndex` 时，实例扩展到 32 B，记录 MC 实例号、MC 起始顶点、驻留页内起始顶点和四边形映射偏移。顶点编号按原始四边形及其角点重建，多面组的逆映射通过 `R32_UINT` 缓冲提供。需要额外推送常量的覆盖沿用内置驻留地形。地形覆盖编译或接口准备失败时使用设备创建时固定的 v2 变体，并按设备告警。[进程内转译](../../src/client/java/dev/raynium/client/renderpearl/GlslTranslator.java) · [活跃接口](../../src/client/java/dev/raynium/bridge/SrpShaderInterface.java) · [绘制参数](../../native/src/tape/immediate_draw.cpp)

后处理 JSON、输入和输出连接由 MC 解释，相应光栅 Pass 经同一命令流执行。

外部 GLSL 包的普通绘制同时声明 `raynium:immediate` 和 `raynium:vanilla_compat`（掩码 0）。适配驻留地形的 `vanilla_compat` 使用掩码 1。同一描述符内，源文件、关键词裁剪和推送常量声明相同的 Pass 共享编译家族。原版对象的普通和实例化绘制可在 `raynium:test_urp` 使用原版家族显式声明的 `raynium:urp_forward`。世界几何每项保存一组与所选模式对应的绑定，管线固定到录制时的材质版本。自定义 GLSL 世界几何由兼容叠加 Pass 绘制。[家族编译](../../native/src/shader/shader_pack_compiler.cpp) · [变体准备](../../src/client/java/dev/raynium/client/renderpearl/RayniumPrograms.java) · [世界模式选择](../../native/src/pipeline/scriptable_renderer.cpp)
