package dev.luciora.harness;

import java.util.List;

import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.Screenshot;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.GameType;
import net.minecraft.world.level.LevelSettings;
import net.minecraft.world.level.WorldDataConfiguration;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.levelgen.WorldOptions;
import net.minecraft.world.level.levelgen.presets.WorldPresets;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/** Opt-in integration fixture. Never issue commands in a user's current world. */
final class SceneProbe {
    private static final Logger LOGGER = LoggerFactory.getLogger("SceneProbe");
    private static final String WORLD = "LucioraSceneProbe";
    private static final BlockPos TARGET = new BlockPos(0, 141, 3);
    static final boolean SODIUM = FabricLoader.getInstance().isModLoaded("sodium");
    static final boolean PBR = Boolean.getBoolean("luciora.harness.pbr");
    private static final boolean OIT = Boolean.getBoolean("luciora.harness.oit");
    private static final boolean TRANSLUCENCY = Boolean.getBoolean("luciora.harness.translucency");
    private static final String CLEAR_BOAT = "kill @e[type=oak_boat,tag=luciora_probe]";
    private static final String CLEAR_DISPLAY = "kill @e[type=block_display,tag=luciora_probe]";
    private static final String CLEAR_STAND = "kill @e[type=armor_stand,tag=luciora_probe]";
    private static final String CLEAR_DROPS = "execute positioned 0 141 3 run kill @e[type=minecraft:item,distance=..5]";
    private static final List<String> COMMANDS = List.of("weather clear", "time set noon", CLEAR_STAND, CLEAR_DISPLAY, CLEAR_DROPS, CLEAR_BOAT,
            "item replace entity @a weapon.mainhand with air",
            "fill -5 140 -4 5 140 8 minecraft:smooth_stone", "fill -5 141 -4 5 145 8 minecraft:air",
            "setblock 3 143 5 iron_block", "setblock 4 141 7 oak_leaves[persistent=true]",
            "setblock 4 140 2 dirt", "setblock 4 141 2 short_grass", "setblock 2 141 7 glowstone",
            "tp @a 0.5 141 -2.5 0 15");
    private final String mode = !FabricLoader.getInstance().isModLoaded("luciora") ? "reference"
            : HarnessMode.NATIVE ? "scene" : "java";
    private int ticks;
    private boolean opened;
    private boolean reloaded;
    private int phase = -1;
    private int platformQuads;
    private int stable;
    private long previous;
    private volatile boolean pending;

    void tick(Minecraft client) {
        if (!Boolean.getBoolean("luciora.verify")) {
            throw new IllegalStateException("Scene probe requires -Dluciora.verify=true");
        }
        if (++ticks > 3600) {
            throw new IllegalStateException("Scene probe timeout at phase " + phase);
        }
        if (!opened) {
            if (!client.isGameLoadFinished() || client.gui.overlay() != null || client.gui.screen() == null) {
                return;
            }
            if (PBR && mode.equals("scene") && !reloaded) {
                reloaded = true;
                client.reloadResourcePacks();
                return;
            }
            opened = true;
            client.options.pauseOnLostFocus = false;
            client.options.renderDistance().set(12);
            client.options.improvedTransparency().set(OIT);
            client.options.ambientOcclusion().set(true);
            if (client.getLevelSource().levelExists(WORLD)) {
                client.createWorldOpenFlows().openWorld(WORLD, client::stop);
            } else {
                var settings = new LevelSettings(WORLD, GameType.CREATIVE, LevelSettings.DifficultySettings.DEFAULT,
                        true, WorldDataConfiguration.DEFAULT);
                client.createWorldOpenFlows().createFreshLevel(WORLD, settings, new WorldOptions(86420L, false, false),
                        WorldPresets::createNormalWorldDimensions, client.gui.screen());
            }
            return;
        }
        var server = client.getSingleplayerServer();
        if (server == null || client.player == null || client.level == null || client.gui.screen() != null || pending) {
            return;
        }
        if (!WORLD.equals(server.getWorldData().getLevelName())) {
            throw new IllegalStateException("Refusing scene probe outside fixture world");
        }
        if (phase < 0) {
            commands(client, COMMANDS);
            return;
        }
        if (System.getProperty("luciora.harness.conflict") != null && ConflictProbe.tick(client, phase)) {
            return;
        }
        if (client.mouseHandler.isMouseGrabbed()) {
            client.mouseHandler.releaseMouse();
        }
        int coastYaw = TRANSLUCENCY ? 205 : 125;
        client.player.setYRot(phase == 7 ? coastYaw : phase >= 3 && phase <= 5 ? 19 : 0);
        client.player.setXRot(phase == 7 ? 5 : phase == 8 ? 50 : phase == 9 ? 19 : 15);
        client.player.setOldRot();
        boolean validate = mode.equals("scene");
        if (validate) {
            long frame = ProbeStats.readyFrame(phase);
            if (frame == 0 || frame == previous) {
                return;
            }
            previous = frame;
        }
        var state = client.level.getBlockState(TARGET);
        // The initial teleport can overlap a compile of the old platform. Wait for its mesh before editing.
        if (phase == 0) {
            int quads = solidQuads(client);
            if (client.player.getZ() < 0 && client.level.getBlockState(TARGET.below()).is(Blocks.SMOOTH_STONE)
                    && state.isAir() && quads > 0 && quads == platformQuads) {
                if (++stable == 10) {
                    commands(client, List.of("setblock 0 141 3 minecraft:stone"));
                }
            } else {
                stable = 0;
            }
            platformQuads = quads;
            return;
        }
        boolean ready = switch (phase) {
            // Five exposed stone faces replace the one covered top face.
            case 1 -> state.is(Blocks.STONE) && solidQuads(client) == platformQuads + 4;
            case 2 -> state.isAir() && solidQuads(client) == platformQuads;
            case 3 -> state.is(Blocks.GLASS) && client.player.getX() > 1;
            case 4 -> state.is(Blocks.STONE_SLAB) && !state.getFluidState().isEmpty();
            case 5 -> state.is(Blocks.STAINED_GLASS.blue());
            case 6 -> state.isAir();
            case 7 -> client.player.getZ() > 80;
            case 8 -> client.player.getZ() < 0;
            case 9 -> client.level.getBlockState(new BlockPos(0, 141, 1)).is(Blocks.CHEST)
                    && !client.player.getMainHandItem().isEmpty();
            case 10 -> state.isAir() && client.player.getMainHandItem().isEmpty();
            default -> client.player.getZ() > 80;
        };
        if (!ready) {
            stable = 0;
            return;
        }
        stable++;
        if (TRANSLUCENCY && validate && !OIT && phase == 5 && stable == 3) {
            TranslucencyProbe.start();
        }
        if (phase <= 9 && (stable == 15 || stable == 26)) {
            String name = (SODIUM ? "sodium-" : "") + mode + (PBR ? "-pbr" : "") + (OIT ? "-oit" : "") + "-" + phase + "-" + stable + ".png";
            Screenshot.grab(client.gameDirectory, name, client.gameRenderer.mainRenderTarget(), 1,
                    message -> LOGGER.info("{}", message.getString()));
        }
        // Exercise motion after both visual samples to keep the reference and native screenshots comparable.
        if (phase == 9 && stable == 27) {
            if (validate) {
                GeometryAudit.move();
            }
            execute(client, List.of("tp @e[type=armor_stand,tag=luciora_probe] 1.8 141 1.5 125 0"));
        }
        if (stable < 35) {
            return;
        }
        if (validate) {
            PbrAudit.verify();
            if (!SODIUM) {
                TerrainAudit.verify();
            }
            GeometryAudit.verify();
        }
        LOGGER.info("mode={} phase={} block={} {}", mode, phase, state, validate ? ProbeStats.summary() : "");
        switch (phase) {
            case 1 -> commands(client, List.of("setblock 0 141 3 air destroy", CLEAR_DROPS));
            case 2 -> commands(client, List.of("tp @a 2.5 141 -2.5 19 15", "setblock 0 141 3 glass"));
            case 3 -> commands(client, List.of("fill -1 141 2 1 141 4 glass", "setblock 0 141 3 stone_slab[waterlogged=true]"));
            case 4 -> commands(client, TRANSLUCENCY ? List.of("fill -1 141 2 1 141 4 air",
                    "fill -3 141 1 3 141 6 glass", "fill -2 141 2 2 141 5 water",
                    "fill -2 141 1 2 142 1 orange_stained_glass", "fill -2 141 5 2 142 5 cyan_stained_glass",
                    "setblock 0 141 3 blue_stained_glass", "summon oak_boat 1.6 142 3.5 {Tags:[\"luciora_probe\"]}")
                    : List.of("fill -1 141 2 1 141 4 air", "setblock 0 141 3 blue_stained_glass"));
            case 5 -> commands(client, TRANSLUCENCY ? List.of(CLEAR_BOAT, "fill -3 141 1 3 142 6 air", CLEAR_DROPS,
                    "tp @a 0.5 141 -2.5 0 15") : List.of("setblock 0 141 3 air", "tp @a 0.5 141 -2.5 0 15"));
            // Keep wandering mobs out of the terrain comparison in this dedicated probe world.
            case 6 -> commands(client, List.of("tp @a -56.5 63 86.5 " + coastYaw + " 5",
                    "execute positioned -56.5 63 86.5 run effect give @e[type=!minecraft:player,distance=..24] minecraft:invisibility 10 0 true"));
            case 7 -> commands(client, List.of("tp @a 0.5 141 -2.5 0 50"));
            case 8 -> commands(client, List.of("tp @a 0.5 141 -2.5 0 19", "setblock 0 141 1 chest[facing=north]",
                    "summon armor_stand 1.6 141 1.5 {Tags:[\"luciora_probe\"],Rotation:[180f,0f]}",
                    "item replace entity @e[type=armor_stand,tag=luciora_probe] armor.chest with diamond_chestplate[enchantments={protection:1}]",
                    "item replace entity @a weapon.mainhand with diamond_sword"));
            case 9 -> commands(client, List.of(CLEAR_STAND, CLEAR_DROPS, "item replace entity @a weapon.mainhand with air",
                    "setblock 0 141 1 air",
                    "summon block_display 0 141 3 {Tags:[\"luciora_probe\"],block_state:\"minecraft:gold_block\"}",
                    "summon item -0.6 141 2 {Item:{id:\"minecraft:iron_block\",count:1},PickupDelay:32767s}",
                    "summon item 1.6 141 2 {Item:{id:\"minecraft:diamond_block\",count:1},PickupDelay:32767s}"));
            case 10 -> commands(client, List.of(CLEAR_DISPLAY, CLEAR_DROPS, "tp @a -56.5 63 86.5 0 15"));
            default -> {
                if (validate && Boolean.getBoolean("luciora.world.managed")) {
                    LOGGER.info("Scene contract {}", ProbeStats.contract());
                    LOGGER.info("Retired world draws {}", ProbeStats.verifyRetired());
                }
                LOGGER.info("Scene probe complete {} {}", mode, validate ? ProbeStats.summary() : "");
                client.stop();
            }
        }
    }

    private static int solidQuads(Minecraft client) {
        if (SODIUM) {
            return SodiumProbe.solidQuads();
        }
        var area = client.levelRenderer.viewArea();
        var section = area == null ? null : area.getRenderSectionAt(TARGET);
        if (section == null || section.hasCompileTaskScheduled()) {
            return 0;
        }
        var draw = section.getSectionMesh().getSectionDraw(ChunkSectionLayer.SOLID);
        return draw == null ? 0 : draw.indexCount() / 6;
    }

    private void commands(Minecraft client, List<String> commands) {
        phase++;
        stable = 0;
        if (mode.equals("scene")) {
            if (!SODIUM) {
                TerrainAudit.begin(phase);
            }
            GeometryAudit.begin(phase);
        }
        execute(client, commands);
    }

    private void execute(Minecraft client, List<String> commands) {
        var server = client.getSingleplayerServer();
        pending = true;
        server.execute(() -> {
            if (commands == COMMANDS) {
                // The platform crosses four chunks and the world spawn may be outside simulation distance.
                for (int x = -1; x <= 0; x++) {
                    for (int z = -1; z <= 0; z++) {
                        server.overworld().getChunk(x, z);
                    }
                }
            }
            var source = server.createCommandSourceStack().withSuppressedOutput();
            for (String command : commands) {
                server.getCommands().performPrefixedCommand(source, command);
            }
            pending = false;
        });
    }
}
