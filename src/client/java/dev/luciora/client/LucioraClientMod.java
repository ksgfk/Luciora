package dev.luciora.client;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.brigadier.arguments.StringArgumentType;
import com.mojang.brigadier.context.CommandContext;
import dev.luciora.client.config.PipelineConfigs;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.material.MaterialTemplates;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.SceneTelemetry;

import java.io.IOException;
import java.nio.file.FileAlreadyExistsException;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.command.v2.ClientCommandRegistrationCallback;
import net.fabricmc.fabric.api.client.command.v2.ClientCommands;
import net.fabricmc.fabric.api.client.command.v2.FabricClientCommandSource;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientLifecycleEvents;
import net.minecraft.network.chat.Component;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraClientMod implements ClientModInitializer {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");

    public static void registerDiagnosticsSink() {
        LucioraDiagnostics.register((warning, message, cause) -> {
            if (warning) {
                if (cause != null) {
                    LOGGER.warn(message, cause);
                } else {
                    LOGGER.warn(message);
                }
            } else if (cause != null) {
                LOGGER.info(message, cause);
            } else {
                LOGGER.info(message);
            }
        });
    }

    @Override
    public void onInitializeClient() {
        registerDiagnosticsSink();
        SceneResources.start();
        SceneTelemetry.contract(WorldScene::status);
        ClientLifecycleEvents.CLIENT_STOPPING.register(client -> SceneResources.stop());
        ClientCommandRegistrationCallback.EVENT.register((dispatcher, _) -> {
            var namespace = ClientCommands.argument("namespace", StringArgumentType.word())
                .suggests((_, builder) -> {
                    MaterialTemplates.namespaces().stream().filter(name -> name.startsWith(builder.getRemainingLowerCase())).forEach(builder::suggest);
                    return builder.buildFuture();
                })
                .executes(context -> export(context, false))
                .then(ClientCommands.literal("overwrite").executes(context -> export(context, true)));
            dispatcher.register(ClientCommands.literal("luciora")
                .then(ClientCommands.literal("status").executes(context -> {
                    context.getSource().sendFeedback(Component.literal(WorldScene.status()));
                    return 1;
                }))
                .then(ClientCommands.literal("pipeline")
                    .then(ClientCommands.literal("list").executes(context -> listPipelines(context.getSource())))
                    .then(ClientCommands.literal("reload").executes(context -> reloadPipelines(context.getSource())))
                    .then(ClientCommands.literal("config").then(ClientCommands.argument("json", StringArgumentType.greedyString()).executes(context -> configurePipeline(context.getSource(), StringArgumentType.getString(context, "json"))))))
                .then(ClientCommands.literal("materials").then(ClientCommands.literal("reload").executes(context -> reload(context.getSource()))).then(ClientCommands.literal("export").then(namespace))));
        });
    }

    private static int listPipelines(FabricClientCommandSource source) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device)) {
            source.sendError(Component.literal("Luciora GPU device is not active"));
            return 0;
        }
        String active = device.worldPipeline();
        var profile = device.extractionProfile();
        var lines = new StringBuilder();
        lines.append("Locked pipeline: ").append(active)
            .append(" [layout=").append(profile.terrainLayoutName())
            .append(", streams=").append(profile.streamSummary())
            .append(", improvedTransparency=").append(device.lockedImprovedTransparency())
            .append("]\nRegistered C++ pipelines:");
        for (var entry : device.registeredWorldPipelines()) {
            lines.append("\n  ").append(entry.id().equals(active) ? "* " : "  ")
                .append(entry.id())
                .append(" (layout=").append(entry.profile().terrainLayoutName())
                .append(", streams=").append(entry.profile().streamSummary()).append(')');
        }
        lines.append("\nChanging the render pipeline in Video Settings or config/luciora.json requires restarting the game.");
        source.sendFeedback(Component.literal(lines.toString()));
        return 1;
    }

    private static int reloadPipelines(FabricClientCommandSource source) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device)) {
            source.sendError(Component.literal("Luciora GPU device is not active"));
            return 0;
        }
        try {
            device.reloadPipelineConfigs();
            source.sendFeedback(Component.literal("Reloaded " + PipelineConfigs.FILE_NAME + " for " + device.worldPipeline()));
            return 1;
        } catch (IOException | RuntimeException failure) {
            source.sendError(Component.literal("Pipeline config reload failed: " + failure.getMessage()));
            return 0;
        }
    }

    private static int configurePipeline(FabricClientCommandSource source, String json) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device)) {
            source.sendError(Component.literal("Luciora GPU device is not active"));
            return 0;
        }
        String id = device.worldPipeline();
        if (device.configureWorldPipeline(id, json, true)) {
            source.sendFeedback(Component.literal("Configured pipeline " + id));
            return 1;
        }
        source.sendError(Component.literal("Rejected pipeline configuration for " + id));
        return 0;
    }

    private static int reload(FabricClientCommandSource source) {
        try {
            boolean refresh = MaterialTable.reloadAndRefresh(source.getClient());
            source.sendFeedback(Component.translatable(refresh ? "luciora.materials.refresh" : "luciora.materials.reload", MaterialTable.current().entries().size()));
            return 1;
        } catch (RuntimeException failure) {
            source.sendError(Component.translatable("luciora.materials.failed", failure.getMessage()));
            return 0;
        }
    }

    private static int export(CommandContext<FabricClientCommandSource> context, boolean overwrite) {
        var source = context.getSource();
        String namespace = StringArgumentType.getString(context, "namespace");
        try {
            var result = MaterialTemplates.export(source.getClient().gameDirectory.toPath(), namespace, overwrite);
            source.sendFeedback(Component.translatable("luciora.materials.export", result.rules(), result.relativePath().toString()));
            return 1;
        } catch (FileAlreadyExistsException exists) {
            source.sendError(Component.translatable("luciora.materials.exists", namespace));
        } catch (IOException | IllegalArgumentException failure) {
            source.sendError(Component.translatable("luciora.materials.failed", failure.getMessage()));
        }
        return 0;
    }
}
