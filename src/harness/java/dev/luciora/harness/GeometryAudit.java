package dev.luciora.harness;

import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;

import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.SceneTelemetry;

import java.lang.foreign.MemorySegment;

import net.minecraft.client.Minecraft;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.Items;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.phys.Vec3;

/**
 * Inspect the actual ABI records while the frame is still borrowed. Identify fixtures independently by location.
 */
final class GeometryAudit {
    // Independently decode the v9 wire tags.
    private static final int WORLD_LIT = 0;
    private static final int RIGID_INSTANCES = 1;
    private static final int INLINE_GLINT = 2;
    private static final int STABLE = 0;
    private static final int REACTIVE = 1;
    private static int phase;
    private static int stone;
    private static int consecutive;
    private static int stationary;
    private static boolean moving;
    private static boolean moved;
    private static boolean sword;
    private static int atlas;
    private static String atlasDetails;
    private static int taggedDraws;
    private static int taggedInstances;

    private GeometryAudit() {
    }

    static void begin(int next) {
        phase = next;
    }

    static void move() {
        moving = true;
    }

    static void inspect(SceneTelemetry.Geometry stream) {
        var profile = ExtractionProfile.current();
        boolean checkMaterials = profile.materials();
        boolean checkHistory = profile.temporalHistory();
        taggedDraws = countTagged(stream.draws(), stream.drawStride(), 28);
        taggedInstances = countTagged(stream.rigid(), stream.rigidStride(), 4);
        if (phase == 10) {
            if (checkMaterials) {
                inspectAtlas(stream);
            } else {
                atlas = 7;
            }
        }
        if (phase != 2 && phase != 9) {
            return;
        }
        var client = Minecraft.getInstance();
        Vec3 camera = client.gameRenderer.gameRenderState().levelRenderState.cameraRenderState.pos;
        if (phase == 2) {
            countDebris(client, camera, stream.particles(), stream.particleStride());
            return;
        }
        int chest = 0;
        int stand = 0;
        int armor = 0;
        boolean still = true;
        MemorySegment draws = stream.draws();
        MemorySegment rigid = stream.rigid();
        var table = SceneTelemetry.materials();
        int chestId = checkMaterials ? table.block(Block.getId(Blocks.CHEST.defaultBlockState())) : 0;
        int armorId = checkMaterials ? table.equipment("minecraft:diamond") : 0;
        int swordId = checkMaterials ? table.item(Item.getId(Items.DIAMOND_SWORD)) : 0;
        if (!checkMaterials) {
            sword = true;
        }
        for (long d = 0; d < draws.byteSize(); d += stream.drawStride()) {
            if (checkMaterials && draws.get(JAVA_INT, d + 4) == 3 && draws.get(JAVA_INT, d + 28) == swordId && swordId != 0) {
                sword = true;
            }
            if (draws.get(JAVA_INT, d + 4) != WORLD_LIT || draws.get(JAVA_INT, d + 288) != RIGID_INSTANCES) {
                continue;
            }
            int policy = draws.get(JAVA_INT, d + 8);
            boolean glint = (draws.get(JAVA_INT, d + 24) & INLINE_GLINT) != 0;
            int first = draws.get(JAVA_INT, d + 292);
            int end = first + draws.get(JAVA_INT, d + 296);
            for (int i = first; i < end; i++) {
                long p = (long) i * stream.rigidStride();
                double x = camera.x + center(rigid, p, 0);
                double y = camera.y + center(rigid, p, 1);
                double z = camera.z + center(rigid, p, 2);
                if (Math.abs(z - 1.5) > 0.6 || y < 140.9 || y > 143.1 || x < 0 || x > 2.5) {
                    continue;
                }
                boolean history = rigid.get(JAVA_INT, p + 20) == 1;
                if (!checkHistory && history) {
                    throw new IllegalStateException("Unexpected temporal history when disabled by ExtractionProfile");
                }
                float delta = 0;
                for (int j = 0; j < 16; j++) {
                    delta = Math.max(delta, Math.abs(rigid.get(JAVA_FLOAT, p + 24 + 4 * j) - rigid.get(JAVA_FLOAT, p + 88 + 4 * j)));
                }
                int material = rigid.get(JAVA_INT, p + 4);
                if (glint) {
                    if (checkMaterials && (material == 0 || material != armorId)) {
                        throw new IllegalStateException("Diamond armor material " + material + " expected " + armorId);
                    }
                    if (policy != REACTIVE || x < 1) {
                        throw new IllegalStateException("Incorrect enchanted armor policy or position");
                    }
                    armor++;
                } else if (!checkHistory || history && policy == STABLE) {
                    if (x < 1) {
                        if (checkMaterials && (material == 0 || material != chestId)) {
                            throw new IllegalStateException("Chest material " + material + " expected " + chestId);
                        }
                        checkUv(rigid, p, true);
                        chest++;
                    } else {
                        checkUv(rigid, p, false);
                        stand++;
                        moved |= !checkHistory || moving && delta > 0.001F;
                    }
                }
                still &= !checkHistory || history && delta < 1.0e-5F;
            }
        }
        consecutive = still && chest == 3 && stand >= 8 && armor >= 3 ? consecutive + 1 : 0;
        stationary = Math.max(stationary, consecutive);
    }

    private static void checkUv(MemorySegment rigid, long base, boolean chest) {
        float u0 = rigid.get(JAVA_FLOAT, base + 176);
        float u1 = rigid.get(JAVA_FLOAT, base + 180);
        float v0 = rigid.get(JAVA_FLOAT, base + 184);
        float v1 = rigid.get(JAVA_FLOAT, base + 188);
        boolean valid = chest ? 0 <= u0 && u0 < u1 && u1 <= 1 && u1 - u0 < 1 && 0 <= v0 && v0 < v1 && v1 <= 1 && v1 - v0 < 1 : u0 == 0 && u1 == 1 && v0 == 0 && v1 == 1;
        if (!valid) {
            throw new IllegalStateException((chest ? "Chest" : "Armor stand") + " UV " + u0 + ", " + u1 + ", " + v0 + ", " + v1);
        }
    }

    private static int countTagged(MemorySegment stream, int stride, int offset) {
        int count = 0;
        for (long p = 0; p < stream.byteSize(); p += stride) {
            if (stream.get(JAVA_INT, p + offset) != 0) {
                count++;
            }
        }
        return count;
    }

    static boolean matches(SceneTelemetry stats) {
        return taggedDraws == stats.taggedSemanticDraws() && taggedInstances == stats.taggedRigidInstances();
    }

    private static void inspectAtlas(SceneTelemetry.Geometry stream) {
        var table = SceneTelemetry.materials();
        int iron = table.item(Item.getId(Items.IRON_BLOCK));
        int diamond = table.item(Item.getId(Items.DIAMOND_BLOCK));
        int gold = table.block(Block.getId(Blocks.GOLD_BLOCK.defaultBlockState()));
        int seen = 0;
        StringBuilder tags = new StringBuilder();
        var draws = stream.draws();
        for (long d = 0; d < draws.byteSize(); d += stream.drawStride()) {
            if (draws.get(JAVA_INT, d + 4) == WORLD_LIT && draws.get(JAVA_INT, d + 288) == 0) {
                int id = draws.get(JAVA_INT, d + 28);
                tags.append(id).append('/').append(draws.get(JAVA_INT, d + 88)).append(' ');
                if (id != 0) {
                    seen |= id == iron ? 1 : id == diamond ? 2 : id == gold ? 4 : 0;
                }
            }
        }
        if (seen >= atlas && seen != 7) {
            atlasDetails = "expect " + iron + "/" + diamond + "/" + gold + " got material/vertices " + tags;
        }
        atlas = Math.max(atlas, seen);
    }

    private static float center(MemorySegment data, long base, int axis) {
        return (data.get(JAVA_FLOAT, base + 152 + axis * 4) + data.get(JAVA_FLOAT, base + 164 + axis * 4)) * 0.5F;
    }

    private static void countDebris(Minecraft client, Vec3 camera, MemorySegment particles, int stride) {
        var sprite = client.getModelManager().getBlockStateModelSet().getParticleMaterial(Blocks.STONE.defaultBlockState()).sprite();
        int count = 0;
        for (long p = 0; p < particles.byteSize(); p += stride) {
            float u = particles.get(JAVA_FLOAT, p + 32);
            float v = particles.get(JAVA_FLOAT, p + 40);
            if (u >= sprite.getU0() && u <= sprite.getU1() && v >= sprite.getV0() && v <= sprite.getV1() && Math.abs(camera.x + particles.get(JAVA_FLOAT, p) - 0.5) < 1 && Math.abs(camera.y + particles.get(JAVA_FLOAT, p + 4) - 141.5) < 1 && Math.abs(camera.z + particles.get(JAVA_FLOAT, p + 8) - 3.5) < 1) {
                count++;
            }
        }
        stone = Math.max(stone, count);
    }

    static void verify() {
        if (phase == 2 && stone == 0 || phase == 9 && (stationary < 3 || !moved || !sword) || phase == 10 && atlas != 7) {
            throw new IllegalStateException("Missing fixture geometry " + summary() + " " + atlasDetails);
        }
    }

    static String summary() {
        return "stoneParticles=" + stone + " stationaryFrames=" + stationary + " standMotion=" + moved + " handSword=" + sword + " atlasMask=" + atlas;
    }
}
