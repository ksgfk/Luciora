package dev.luciora.client.mixin;

import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.terrain.SectionOcclusionFix;
import dev.luciora.client.terrain.TerrainGate;

import java.io.IOException;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

import net.fabricmc.loader.api.FabricLoader;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.spongepowered.asm.mixin.Mixins;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;
import org.spongepowered.asm.service.MixinService;

public final class TerrainPlugin implements IMixinConfigPlugin {
    private final boolean sodium = FabricLoader.getInstance().isModLoaded("sodium");

    private static final Set<String> DISPATCH = Set.of(
        "CompiledSectionMesh",
        "SectionRenderDispatcher",
        "SectionRenderDispatcher$RenderSection",
        "UberGpuBuffer",
        "ChunkSectionsToRender",
        "ChunkSectionsToRender$DrawIndirect",
        "ChunkSectionsToRender$DrawSeparate");
    private static final Set<String> OCCLUSION_TARGETS = Set.of(
        "SectionOcclusionGraph",
        "SectionOcclusionGraph$GraphStorage");
    private final TerrainContract contract = new TerrainContract();
    private boolean vanillaReady;
    private boolean occlusionReady;
    private boolean indirectReady;

    @Override
    public boolean shouldApplyMixin(String targetClassName, String mixinClassName) {
        String name = mixinClassName.substring(mixinClassName.lastIndexOf('.') + 1);
        if (name.equals("PreferredGraphicsApiMixin")) {
            return LucioraConfig.runtimeAvailability().available();
        }
        if (name.equals("ManagedLayersMixin")) {
            return vanillaReady && LucioraConfig.current().managedWorld();
        }
        if (name.startsWith("SectionOcclusion")) {
            return occlusionReady;
        }
        if (name.startsWith("Sodium") || targetClassName.startsWith("net.caffeinemc.")) {
            return indirectReady;
        }
        return vanillaReady || !mixinClassName.contains(".mixin.terrain.") || name.equals("TextureAtlasMixin") || name.equals("SpriteLoaderMixin");
    }

    @Override
    public void onLoad(String mixinPackage) {
        Map<String, ClassNode> nodes = new HashMap<>();
        try {
            if (sodium) {
                TerrainGate.external("external terrain owner");
                check(nodes, "net.caffeinemc.mods.sodium.client.gpu.device.backend.DrawBackend", "chooseBackend", "()Lnet/caffeinemc/mods/sodium/client/gpu/device/backend/DrawBackend;");
                indirectReady = true;
                return;
            }
            check(nodes, "net.minecraft.client.renderer.LevelRenderer", "extractSectionDrawGroups", "(ZLjava/util/List;Ljava/util/Map;)I", "iterator", "values", "vertexBufferFaceSize");
            check(nodes, "net.minecraft.client.renderer.LevelRenderer", "clearVisibleSections", "()V", "clear");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionCompiler", "compile", "(Lnet/minecraft/core/SectionPos;Lnet/minecraft/client/renderer/chunk/RenderSectionRegion;Lcom/mojang/blaze3d/vertex/VertexSorting;Lnet/minecraft/client/renderer/SectionBufferBuilderPack;)Lnet/minecraft/client/renderer/chunk/SectionCompiler$Results;", "getBlockState", "tesselate");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher", "uploadTerrainBuffersToGpu", "()V");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection", "reset", "()V", "getAndSet");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection", "setSectionMesh", "(Lnet/minecraft/client/renderer/chunk/SectionMesh;)Lnet/minecraft/client/renderer/chunk/SectionMesh;", "getAndSet");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection", "checkSectionMesh", "(Lnet/minecraft/client/renderer/chunk/CompiledSectionMesh;)V");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection", "vertexBufferUploadCallback", "(Lnet/minecraft/client/renderer/chunk/CompiledSectionMesh;Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;)V");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection", "indexBufferUploadCallback", "(Lnet/minecraft/client/renderer/chunk/CompiledSectionMesh;Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;Z)V");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection$CompileTask", "doTask", "(Lnet/minecraft/client/renderer/SectionBufferBuilderPack;)Lnet/minecraft/client/renderer/chunk/SectionRenderDispatcher$RenderSection$SectionTask$SectionTaskResult;", "setSectionMesh");
            check(nodes, "com.mojang.blaze3d.vertex.UberGpuBuffer", "freeAllocation", "(Ljava/lang/Object;)V");
            check(nodes, "com.mojang.blaze3d.vertex.SectionBufferBuilder", "<init>", "(Lcom/mojang/blaze3d/vertex/ByteBufferBuilder;Lcom/mojang/renderpearl/api/pipeline/PrimitiveTopology;Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;)V");
            check(nodes, "com.mojang.blaze3d.vertex.SectionBufferBuilder", "addQuad", "(Lnet/minecraft/client/resources/model/geometry/BakedQuad;FFFIIJ)V", "reserve");
            check(nodes, "net.minecraft.client.renderer.block.BlockModelLighter", "prepareQuadAmbientOcclusion", "(Lnet/minecraft/client/renderer/block/BlockAndTintGetter;Lnet/minecraft/world/level/block/state/BlockState;Lnet/minecraft/core/BlockPos;Lnet/minecraft/client/resources/model/geometry/BakedQuad;Lcom/mojang/blaze3d/vertex/QuadInstance;)V", "scaleBrightness");
            check(nodes, "net.minecraft.client.renderer.block.BlockModelLighter", "prepareQuadFlat", "(Lnet/minecraft/client/renderer/block/BlockAndTintGetter;Lnet/minecraft/world/level/block/state/BlockState;Lnet/minecraft/core/BlockPos;ILnet/minecraft/client/resources/model/geometry/BakedQuad;Lcom/mojang/blaze3d/vertex/QuadInstance;)V");
            check(nodes, "net.minecraft.client.renderer.chunk.ChunkSectionsToRender", "renderLayers", "([Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;Lcom/mojang/renderpearl/api/textures/GpuSampler;Lcom/mojang/renderpearl/api/commands/RenderPass;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Lnet/minecraft/client/renderer/chunk/ChunkSectionsToRender$ImprovedFogTextures;ZLnet/minecraft/client/renderer/oit/OitStage;Z)V");
            check(nodes, "net.minecraft.client.renderer.chunk.ChunkSectionsToRender$DrawIndirect", "render", "(Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;Lcom/mojang/renderpearl/api/commands/RenderPass;Lcom/mojang/renderpearl/api/buffers/GpuBuffer;Lcom/mojang/renderpearl/api/pipeline/IndexType;ZZZLnet/minecraft/client/renderer/oit/OitStage;Z)V", "drawIndexedIndirect");
            check(nodes, "net.minecraft.client.renderer.chunk.ChunkSectionsToRender$DrawSeparate", "render", "(Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;Lcom/mojang/renderpearl/api/commands/RenderPass;Lcom/mojang/renderpearl/api/buffers/GpuBuffer;Lcom/mojang/renderpearl/api/pipeline/IndexType;ZZZLnet/minecraft/client/renderer/oit/OitStage;Z)V", "drawMultipleIndexed");
            check(nodes, "net.minecraft.client.renderer.chunk.CompiledSectionMesh", "<init>", "(Lnet/minecraft/client/renderer/chunk/TranslucencyPointOfView;Lnet/minecraft/client/renderer/chunk/SectionCompiler$Results;J)V");
            check(nodes, "net.minecraft.client.renderer.chunk.CompiledSectionMesh", "close", "()V");
            var section = nodes.get("net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection");
            if (section.fields.stream().noneMatch(f -> f.name.equals("uploadedTime") && f.desc.equals("J"))) {
                throw new IllegalStateException("RenderSection.uploadedTime");
            }
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection", "addSectionBuffersToUberBuffer", "(Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;Lnet/minecraft/client/renderer/chunk/CompiledSectionMesh;Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;)Z", "addAllocation");
            check(nodes, "net.minecraft.client.renderer.chunk.SectionRenderDispatcher", "getRenderSectionSlice", "(Lnet/minecraft/client/renderer/chunk/SectionMesh;Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;)Lnet/minecraft/client/renderer/chunk/SectionRenderDispatcher$RenderSectionBufferSlice;");
            check(nodes, "net.minecraft.client.Minecraft", "lambda$reloadResourcePacks$2", "(Ljava/util/concurrent/CompletableFuture;Lnet/minecraft/client/GameLoadCookie;)V", "allChanged");
            contract.capture(nodes);
            TerrainGate.beforeFirstEpoch(contract::verify);
            vanillaReady = true;
            try {
                check(nodes, "net.minecraft.client.renderer.SectionOcclusionGraph", "runUpdates",
                    "(Lnet/minecraft/client/renderer/SectionOcclusionGraph$GraphStorage;Lnet/minecraft/world/phys/Vec3;Ljava/util/Queue;ZLjava/util/function/Consumer;Lit/unimi/dsi/fastutil/longs/LongOpenHashSet;Lit/unimi/dsi/fastutil/longs/LongOpenHashSet;)V",
                    "poll", "addSourceDirection", "get", "put");
                check(nodes, "net.minecraft.client.renderer.SectionOcclusionGraph", "runPartialUpdate",
                    "(Lnet/minecraft/client/renderer/state/level/CameraRenderState;Lit/unimi/dsi/fastutil/longs/LongSet;)V");
                occlusionReady = true;
            } catch (IOException | ClassNotFoundException | RuntimeException failure) {
                SectionOcclusionFix.disable("ASM check failed " + failure);
            }
        } catch (IOException | ClassNotFoundException | RuntimeException failure) {
            TerrainGate.external("ASM group disabled " + failure);
        }
    }

    private static void check(Map<String, ClassNode> nodes, String target, String name, String descriptor, String... calls) throws IOException, ClassNotFoundException {
        var node = nodes.get(target);
        if (node == null) {
            node = MixinService.getService().getBytecodeProvider().getClassNode(target, false);
            nodes.put(target, node);
        }
        for (var method : node.methods) {
            if (!method.name.equals(name) || !method.desc.equals(descriptor)) {
                continue;
            }
            for (String call : calls) {
                boolean found = false;
                for (var instruction : method.instructions) {
                    if (instruction instanceof MethodInsnNode invoke && invoke.name.equals(call)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    throw new IllegalStateException(target + "." + name + " missing " + call);
                }
            }
            return;
        }
        throw new IllegalStateException(target + "." + name + descriptor);
    }

    @Override
    public String getRefMapperConfig() {
        return null;
    }

    @Override
    public void acceptTargets(Set<String> myTargets, Set<String> otherTargets) {
        for (String target : otherTargets) {
            String simple = target.substring(target.lastIndexOf('.') + 1);
            if (OCCLUSION_TARGETS.contains(simple)) {
                boolean identified = false;
                for (var mixin : Mixins.getMixinsForClass(target)) {
                    if (!mixin.getConfig().getMixinPackage().equals("dev.luciora.client.mixin.")) {
                        identified = true;
                        SectionOcclusionFix.disable(mixin.getClassName() + " -> " + target);
                    }
                }
                if (!identified) {
                    SectionOcclusionFix.disable("external mixin -> " + target);
                }
            }
            if (!DISPATCH.contains(simple)) {
                continue;
            }
            boolean identified = false;
            for (var mixin : Mixins.getMixinsForClass(target)) {
                if (!mixin.getConfig().getMixinPackage().equals("dev.luciora.client.mixin.")) {
                    identified = true;
                    TerrainGate.veto(mixin.getClassName() + " -> " + target);
                }
            }
            if (!identified) {
                contract.rejectDispatch(target);
            }
        }
    }

    @Override
    public List<String> getMixins() {
        return null;
    }

    @Override
    public void preApply(String target, ClassNode node, String mixin, IMixinInfo info) {
    }

    @Override
    public void postApply(String target, ClassNode node, String mixin, IMixinInfo info) {
        if (vanillaReady) {
            contract.inspect(target, node);
        }
    }
}
