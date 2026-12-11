package dev.luciora.client.mixin.backend;

import com.google.gson.JsonElement;
import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.sugar.Local;
import com.llamalad7.mixinextras.sugar.Share;
import com.llamalad7.mixinextras.sugar.ref.LocalRef;
import com.mojang.blaze3d.pipeline.PipelineBuilder;
import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.ShaderOrigins;
import dev.luciora.client.renderpearl.ShaderPackReloader;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.PostChainConfig;
import net.minecraft.client.renderer.ShaderManager;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.Resource;
import net.minecraft.server.packs.resources.ResourceManager;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(ShaderManager.class)
abstract class ShaderManagerMixin {
    @ModifyArg(method = "loadPostChain", at = @At(value = "INVOKE", target = "Lcom/google/common/collect/ImmutableMap$Builder;put(Ljava/lang/Object;Ljava/lang/Object;)Lcom/google/common/collect/ImmutableMap$Builder;"), index = 1)
    private static Object luciora$postDefinition(Object definition, @Local JsonElement json) {
        ShaderOrigins.recordDefinition((PostChainConfig)definition, json);
        return definition;
    }

    @ModifyExpressionValue(method = "loadConfigs", at = {
        @At(value = "INVOKE", target = "Lnet/minecraft/server/packs/resources/ResourceManager;listResources(Ljava/lang/String;Lnet/minecraft/server/packs/resources/ResourceManager$Selector;)Ljava/util/Map;")
        ,
            @At(value = "INVOKE", target = "Lnet/minecraft/resources/FileToIdConverter;listMatchingResources(Lnet/minecraft/server/packs/resources/ResourceManager;)Ljava/util/Map;")
    }, require = 2)
    private static Map<Identifier, Resource> luciora$resourceOwners(Map<Identifier, Resource> selected, @Share("vanillaFiles") LocalRef<Set<Identifier>> files) {
        if (files.get() == null)
            files.set(new HashSet<>());
        var vanilla = Minecraft.getInstance().getVanillaPackResources();
        selected.forEach((file, resource) -> {
            var pack = resource.source();
            if (pack == vanilla.fullResources() || vanilla.resourceLayers.stream().anyMatch(layer -> layer == pack))
                files.get().add(file);
        });
        return selected;
    }

    @Inject(method = "loadConfigs", at = @At("RETURN"))
    private static void luciora$attachOrigins(ResourceManager manager, CallbackInfoReturnable<ShaderManager.Configs> result,
                                              @Share("vanillaFiles") LocalRef<Set<Identifier>> files) {
        ShaderPackReloader.prepare(result.getReturnValue(), files.get(), manager);
    }

    @Inject(method = "apply", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/ShaderManager$PostChainCache;close()V"))
    private void luciora$publishShaderPacks(PipelineBuilder builder, ShaderManager.PendingResults results, CallbackInfo ci, @Local PipelineCache candidate) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device) {
            try {
                ShaderPackReloader.publish(results.configs(), device);
            } catch (RuntimeException | Error failure) {
                candidate.close();
                throw failure;
            }
        }
    }
}
