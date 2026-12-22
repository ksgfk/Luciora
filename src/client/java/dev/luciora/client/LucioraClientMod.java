package dev.luciora.client;

import java.io.IOException;
import java.nio.file.FileAlreadyExistsException;

import com.mojang.brigadier.arguments.StringArgumentType;
import com.mojang.brigadier.context.CommandContext;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.diagnostics.SceneTelemetry;
import dev.luciora.client.material.MaterialTemplates;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.command.v2.ClientCommandRegistrationCallback;
import net.fabricmc.fabric.api.client.command.v2.ClientCommands;
import net.fabricmc.fabric.api.client.command.v2.FabricClientCommandSource;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientLifecycleEvents;
import net.minecraft.network.chat.Component;

public final class LucioraClientMod implements ClientModInitializer {
    @Override
    public void onInitializeClient() {
        SceneResources.start();
        SceneTelemetry.contract(WorldScene::status);
        ClientLifecycleEvents.CLIENT_STOPPING.register(client -> SceneResources.stop());
        ClientCommandRegistrationCallback.EVENT.register((dispatcher, _) -> {
            var namespace = ClientCommands.argument("namespace", StringArgumentType.word())
                    .suggests((_, builder) -> {
                        MaterialTemplates.namespaces().stream().filter(name -> name.startsWith(builder.getRemainingLowerCase()))
                                .forEach(builder::suggest);
                        return builder.buildFuture();
                    })
                    .executes(context -> export(context, false))
                    .then(ClientCommands.literal("overwrite").executes(context -> export(context, true)));
            dispatcher.register(ClientCommands.literal("luciora")
                    .then(ClientCommands.literal("status").executes(context -> {
                        context.getSource().sendFeedback(Component.literal(WorldScene.status()));
                        return 1;
                    }))
                    .then(ClientCommands.literal("materials")
                    .then(ClientCommands.literal("reload").executes(context -> reload(context.getSource())))
                    .then(ClientCommands.literal("export").then(namespace))));
        });
    }

    private static int reload(FabricClientCommandSource source) {
        try {
            boolean refresh = MaterialTable.reloadAndRefresh(source.getClient());
            source.sendFeedback(Component.translatable(refresh ? "luciora.materials.refresh" : "luciora.materials.reload",
                    MaterialTable.current().entries().size()));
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
