package dev.luciora.client.pipeline;

import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.math.Axis;
import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.mixin.world.FirstPersonHandsAccessor;
import dev.luciora.client.mixin.world.LightningBoltAccessor;
import dev.luciora.client.mixin.world.SkyFlashAccessor;
import dev.luciora.client.terrain.AtlasOptics;
import dev.luciora.client.terrain.TerrainMaterials;
import dev.luciora.client.world.PartMotion;
import it.unimi.dsi.fastutil.HashCommon;
import it.unimi.dsi.fastutil.longs.Long2IntOpenHashMap;
import it.unimi.dsi.fastutil.longs.LongSet;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.BitSet;
import java.util.UUID;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.state.level.ChunkLoadingRenderState;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.client.renderer.state.level.PlayerRenderState;
import net.minecraft.core.BlockPos;
import net.minecraft.util.Mth;
import net.minecraft.world.InteractionHand;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.EntityTypes;
import net.minecraft.world.entity.HumanoidArm;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.entity.animal.squid.GlowSquid;
import net.minecraft.world.entity.item.ItemEntity;
import net.minecraft.world.entity.item.PrimedTnt;
import net.minecraft.world.entity.monster.Creeper;
import net.minecraft.world.entity.monster.Guardian;
import net.minecraft.world.entity.monster.warden.Warden;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.ClipContext;
import net.minecraft.world.level.block.entity.BeaconBeamOwner;
import net.minecraft.world.level.block.entity.TheEndGatewayBlockEntity;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.phys.HitResult;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4fc;
import org.joml.Vector3fc;

/** Client-thread index. Only newly loaded and dirty sections visit their block palettes. */
final class LocalLights implements PartMotion.HandSink {
    private static final int DYNAMIC = 1, HELD = 2, LIGHTNING = 16, BEAM = 32;
    private static final int STRIDE = NativeRenderer.WORLD_LIGHT_BYTES;

    // Row-major indices also give deterministic ties when assigning the shadow atlas.
    record Window(int left, int top, int side) {
        int index(int x, int z) {
            int dx = x - left, dz = z - top;
            return (dx | dz) < 0 || dx >= side || dz >= side ? -1 : dz * side + dx;
        }

        void mark(LongSet updates, BitSet dirty) {
            if (updates.isEmpty()) return;
            var it = updates.iterator();
            while (it.hasNext()) {
                long pos = it.nextLong();
                int slot = index(ChunkPos.getX(pos), ChunkPos.getZ(pos));
                if (slot >= 0) dirty.set(slot);
            }
        }
    }

    private static final class Chunk {
        final LevelChunk owner;
        final BlockEmitters[] sections;
        int first, end;

        Chunk(LevelChunk owner) {
            this.owner = owner;
            sections = new BlockEmitters[owner.getSections().length];
        }

        boolean refresh(StaticLights cache, ClientLevel level, LavaFaces lava) {
            first = sections.length;
            end = 0;
            for (int i = 0; i < sections.length; i++) {
                if (sections[i] == null) {
                    sections[i] = BlockEmitters.collect(level, owner, i, lava);
                    if (!sections[i].sources.isEmpty()) cache.invalidate();
                }
                if (!sections[i].sources.isEmpty()) {
                    first = Math.min(first, i);
                    end = i + 1;
                }
            }
            return end > first;
        }
    }

    private record Column(LevelChunk owner, double x, double y, double z) {}

    // The prefix of the upload stores immutable source properties. Only
    // its camera-relative coordinates change between palette updates.
    static final class StaticLights {
        private double[] positions;
        private int size;
        private boolean valid;
        private final ArrayList<Column> columns = new ArrayList<>();

        void invalidate() {
            valid = false;
        }

        void reset() {
            size = 0;
            columns.clear();
            invalidate();
        }

        void add(double x, double y, double z) {
            if (positions == null) positions = new double[256 * 3];
            if (size == positions.length) positions = Arrays.copyOf(positions, Math.multiplyExact(2, size));
            positions[size++] = x;
            positions[size++] = y;
            positions[size++] = z;
        }

        void rebase(ByteBuffer data, Vec3 eye) {
            int offset = 0;
            for (int i = 0; i < size; i += 3) {
                data.putFloat(offset, (float)(positions[i] - eye.x));
                data.putFloat(offset + 4, (float)(positions[i + 1] - eye.y));
                data.putFloat(offset + 8, (float)(positions[i + 2] - eye.z));
                offset += STRIDE;
            }
            data.position(offset);
        }
    }

    private final BitSet dirty = new BitSet();
    private final BitSet active = new BitSet();
    private final StaticLights statics = new StaticLights();
    private Window window;
    private LavaFaces lava;
    private Chunk[] chunks;
    private final BlockPos.MutableBlockPos cursor = new BlockPos.MutableBlockPos();
    private ClientLevel world;
    private TerrainMaterials materials;
    private ByteBuffer data;
    private Long2IntOpenHashMap hands;
    private PoseStack grip;
    private Vec3 eye;
    private float flashX, flashY, flashZ, flashStrength;

    void invalidate(int x, int y, int z) {
        if (window == null) return;
        int layer = y - world.getMinSectionY();
        invalidateSection(window.index(x, z), layer, 0);
        invalidateSection(window.index(x, z), layer - 1, 1 << 2);
        invalidateSection(window.index(x, z), layer + 1, 1 << 3);
        invalidateSection(window.index(x - 1, z), layer, 1);
        invalidateSection(window.index(x + 1, z), layer, 1 << 1);
        invalidateSection(window.index(x, z - 1), layer, 1 << 4);
        invalidateSection(window.index(x, z + 1), layer, 1 << 5);
    }

    private void invalidateSection(int slot, int layer, int dependency) {
        if (slot < 0 || chunks[slot] == null) return;
        var sections = chunks[slot].sections;
        if (layer < 0 || layer >= sections.length) return;
        var current = sections[layer];
        if (current == null || dependency != 0 && (current.boundaryMask & dependency) == 0) return;
        if (!current.sources.isEmpty()) statics.invalidate();
        sections[layer] = null;
        dirty.set(slot);
    }

    private void invalidateColumn(int slot, int dependency) {
        if (slot < 0 || chunks[slot] == null) return;
        for (int i = 0; i < chunks[slot].sections.length; ++i) invalidateSection(slot, i, dependency);
    }

    private void changed(LongSet updates) {
        if (updates.isEmpty()) return;
        window.mark(updates, dirty);
        var it = updates.iterator();
        while (it.hasNext()) {
            long pos = it.nextLong();
            int x = ChunkPos.getX(pos), z = ChunkPos.getZ(pos);
            invalidateColumn(window.index(x - 1, z), 1);
            invalidateColumn(window.index(x + 1, z), 1 << 1);
            invalidateColumn(window.index(x, z - 1), 1 << 4);
            invalidateColumn(window.index(x, z + 1), 1 << 5);
        }
    }

    private void move(int left, int top, int side) {
        var previous = chunks;
        chunks = new Chunk[side * side];
        if (window != null) {
            for (int i = 0; i < chunks.length; ++i) {
                int from = window.index(left + i % side, top + i / side);
                if (from >= 0) chunks[i] = previous[from];
            }
        }
        window = new Window(left, top, side);
        statics.invalidate();
        active.clear();
        dirty.clear();
        dirty.set(0, chunks.length);
    }

    private void update(Camera camera, ChunkLoadingRenderState changes) {
        int radius = Minecraft.getInstance().options.getEffectiveRenderDistance();
        int side = radius * 2 + 1;
        int left = (camera.blockPosition().getX() >> 4) - radius;
        int top = (camera.blockPosition().getZ() >> 4) - radius;
        if (window == null || window.left != left || window.top != top || window.side != side)
            move(left, top, side);
        if (changes.addedLoadedChunks == null || changes.removedLoadedChunks == null) {
            dirty.set(0, chunks.length);
            for (int i = 0; i < chunks.length; ++i) invalidateColumn(i, 0b110011);
        } else {
            // Read only the completed extraction's buffers. The chunk cache is
            // already recording the next frame in the other pair.
            changed(changes.removedLoadedChunks);
            changed(changes.addedLoadedChunks);
        }
        for (int i = dirty.nextSetBit(0); i >= 0; i = dirty.nextSetBit(i + 1)) {
            var owner = world.getChunkSource().getChunk(left + i % side, top + i / side, ChunkStatus.FULL, false);
            if (active.get(i) && chunks[i].owner != owner) statics.invalidate();
            if (owner == null) {
                chunks[i] = null;
                active.clear(i);
            } else {
                if (chunks[i] == null || chunks[i].owner != owner) chunks[i] = new Chunk(owner);
                active.set(i, chunks[i].refresh(statics, world, lava));
            }
        }
        dirty.clear();
    }

    void clear() {
        window = null;
        lava = null;
        chunks = null;
        dirty.clear();
        active.clear();
        world = null;
        materials = null;
        data = null;
        statics.reset();
        statics.positions = null;
        hands = null;
        grip = null;
        eye = null;
    }

    void extract(ClientLevel level, Camera camera, float partialTick, WaterState water, LevelRenderState state) {
        var palette = TerrainMaterials.current();
        if (world != level || materials != palette) {
            clear();
            materials = palette;
            world = level;
            lava = new LavaFaces();
        }
        if (data != null) data.clear();
        if (hands != null) hands.clear();
        eye = camera.position();
        update(camera, state.chunkLoadingRenderState);
        if (statics.valid) {
            if (data != null) statics.rebase(data, eye);
        } else {
            collectStatic(level);
        }
        for (int i = 0; i < statics.columns.size(); ++i) {
            var beam = statics.columns.get(i);
            column(beam.owner(), beam.x(), beam.y(), beam.z(), partialTick);
        }
        flashX = flashZ = 0;
        flashY = 1;
        int flash = ((SkyFlashAccessor)level).luciora$skyFlashTime();
        flashStrength = .24f * Math.clamp(flash - partialTick, 0, 1);
        var self = camera.entity();
        if (!camera.isDetached() && self instanceof LivingEntity living && !living.isSpectator()) {
            var player = self == Minecraft.getInstance().player ? state.playerRenderState : null;
            held(living, camera, player, InteractionHand.MAIN_HAND, partialTick);
            held(living, camera, player, InteractionHand.OFF_HAND, partialTick);
        }
        for (var entity : level.entitiesForRendering()) {
            if (!entity.isAlive() || entity.isSpectator()) continue;
            if ((entity != self || camera.isDetached()) && entity instanceof LivingEntity living) {
                boolean left = living.getMainArm() == HumanoidArm.LEFT;
                carried(living, living.getMainHandItem(), partialTick, left);
                carried(living, living.getOffhandItem(), partialTick, !left);
            }
            entity(entity, partialTick);
            water.observe(entity, eye, partialTick);
        }
    }

    // Quantize in world space. Truncation aliases the cells on opposite sides of zero.
    static int flameSeed(double x, double y, double z) {
        long position = BlockPos.asLong((int)Math.floor(x), (int)Math.floor(y), (int)Math.floor(z));
        return (int)HashCommon.murmurHash3(position) & 65535;
    }

    static int wickSeed(int seed, BlockEmitters.Source source) {
        if (source.share() == 1) return seed;
        // Resolve the relative wick in model texels, independent of the
        // section and entity iteration order.
        int x = Math.round(source.x() * 16) & 15;
        int z = Math.round(source.z() * 16) & 15;
        int y = Math.round(source.y() * 16) & 15;
        return HashCommon.murmurHash3(seed << 12 | y << 8 | z << 4 | x) & 65535;
    }

    // Network entity IDs are session-local. Preserve each hand's sequence
    // across tracking gaps, camera mode changes and world reloads.
    static int flameSeed(UUID owner, int slot) {
        long seed = HashCommon.murmurHash3(owner.getMostSignificantBits()) ^ owner.getLeastSignificantBits();
        return (int)HashCommon.murmurHash3(seed ^ slot) & 65535;
    }

    private void collectStatic(ClientLevel level) {
        statics.reset();
        for (int slot = active.nextSetBit(0); slot >= 0; slot = active.nextSetBit(slot + 1)) {
            var entry = chunks[slot];
            int x = entry.owner.getPos().x() << 4, z = entry.owner.getPos().z() << 4;
            for (int i = entry.first; i < entry.end; ++i) {
                var sources = entry.sections[i].sources;
                int y = (i + level.getMinSectionY()) << 4;
                for (int j = 0, count = sources.size(); j < count; ++j) {
                    var source = sources.get(j);
                    double px = x + (double)source.x(), py = y + (double)source.y(), pz = z + (double)source.z();
                    if (!(source.level() > 0)) continue;
                    statics.add(px, py, pz);
                    int hash = flameSeed(px, py, pz);
                    append(px - eye.x, py - eye.y, pz - eye.z, source.tint(), source.level(), source.flags(), wickSeed(hash, source), source.share(), source.aperture());
                    if ((source.flags() & BlockEmitters.COLUMN) != 0)
                        statics.columns.add(new Column(entry.owner, px, py, pz));
                }
            }
        }
        statics.valid = true;
    }

    private void append(double x, double y, double z, int color, float level, int flags, int seed) {
        append(x, y, z, color, level, flags, seed, 1, 0);
    }

    private void append(double x, double y, double z, int color, float level, int flags, int seed, float share, float aperture) {
        if (!(level > 0)) return;
        float radius = (flags & LIGHTNING) != 0 ? 96 : 1 + Math.min(15, level);
        float flux = level / 15;
        if (aperture > 0) {
            if ((flags & BlockEmitters.FLAME) != 0) flags |= (seed << 12) & NativeRenderer.WORLD_LIGHT_DISK_SEED_MASK;
            write(x, y, z, color, ((flags & BlockEmitters.LAVA) != 0 ? 16 : radius) + aperture, 5 * flux * flux * share, flags, aperture);
            return;
        }
        write(x, y, z, color, radius, 5 * flux * flux * share, flags & ~BlockEmitters.COLUMN, (seed & 65535) * (float)(Math.TAU / 65536));
    }

    private void write(double x, double y, double z, int color, float radius, float intensity, int flags, float phase) {
        if (data == null) data = ByteBuffer.allocate(256 * STRIDE).order(ByteOrder.LITTLE_ENDIAN);
        if (data.remaining() < STRIDE)
            data = ByteBuffer.allocate(Math.multiplyExact(2, data.capacity())).order(ByteOrder.LITTLE_ENDIAN).put(data.flip());
        data.putFloat((float)x).putFloat((float)y).putFloat((float)z).putFloat(radius);
        data.putInt(color).putFloat(intensity).putInt(flags).putFloat(phase);
    }

    private void column(LevelChunk owner, double x, double y, double z, float partialTick) {
        var entity = owner.getBlockEntities().get(cursor.set(x, y, z));
        if (entity instanceof BeaconBeamOwner beacon) {
            var sections = beacon.getBeamSections();
            double bottom = cursor.getY();
            for (int i = 0; i < sections.size(); ++i) {
                var section = sections.get(i);
                double top = i + 1 == sections.size() ? world.getMaxY() + 1 : bottom + section.getHeight();
                beam(x, z, bottom, top, section.getColor() & 0xffffff);
                bottom = top;
            }
        } else if (entity instanceof TheEndGatewayBlockEntity gateway && (gateway.isSpawning() || gateway.isCoolingDown())) {
            boolean spawn = gateway.isSpawning();
            float t = spawn ? gateway.getSpawnPercent(partialTick) : gateway.getCooldownPercent(partialTick);
            double length = Math.sin(t * Math.PI) * (spawn ? world.getMaxY() : 50);
            beam(x, z, y - length, y + length, spawn ? 0xe751ff : 0x961cff);
        }
    }

    private void beam(double x, double z, double from, double to, int color) {
        // Short segments keep the cluster bounds tight. Phase carries the
        // half-length for the analytical line-source integral in clusters.hlsli.
        double end = Math.min(to, world.getMaxY() + 1);
        for (double start = Math.max(from, world.getMinY()); start < end; start += 8) {
            float extent = (float)Math.min(4, (end - start) * .5);
            if (extent > 0)
                write(x - eye.x, start + extent - eye.y, z - eye.z, color, 8 + extent, .52f, BEAM, extent);
        }
    }

    private static int beamAxis(Vec3 delta) {
        double inv = 1 / (Math.abs(delta.x) + Math.abs(delta.y) + Math.abs(delta.z));
        double x = delta.x * inv, y = delta.y * inv;
        if (delta.z < 0) {
            double folded = Math.copySign(1 - Math.abs(y), x);
            y = Math.copySign(1 - Math.abs(x), y);
            x = folded;
        }
        return ((int)Math.round(x * 511) & 1023) << 12 | (int)Math.round(y * 511) << 22;
    }

    /** Camera-relative attack endpoints. Match GuardianRenderer's charged beam in linear light. */
    void attack(Vec3 start, Vec3 end, float charge) {
        double length = start.distanceTo(end);
        if (!(charge > 0 && length > 0 && Double.isFinite(length))) return;
        charge = Math.min(1, charge);
        float energy = charge * charge;
        int warm = (int)(191 * energy);
        int tint = Math.round(255 * AtlasOptics.linear(64 + warm)) << 16
                | Math.round(255 * AtlasOptics.linear(32 + warm)) << 8
                | Math.round(255 * AtlasOptics.linear(128 - (int)(128 * energy)));
        int flags = DYNAMIC | BEAM | NativeRenderer.WORLD_LIGHT_ORIENTED | beamAxis(end.subtract(start));
        int intervals = (int)Math.ceil(length / 8);
        float extent = (float)(.5 * length / intervals);
        // A level-nine source per two metres at full charge.
        float flux = 9 * charge / 15;
        for (int i = 0; i < intervals; ++i) {
            var center = start.lerp(end, (i + .5) / intervals);
            write(center.x, center.y, center.z, tint, 1 + 9 * charge + extent, 2.5f * flux * flux, flags, extent);
        }
    }

    // Project the view-model grip onto a half-block reach. The MC pose is
    // right/up/back, while Camera exposes the left/up/forward world basis.
    static Vec3 heldOffset(Matrix4fc pose, Vector3fc left, Vector3fc up, Vector3fc forward) {
        float x = -pose.m30() * .5f, y = pose.m31() * .5f, z = -pose.m32() * .5f;
        return new Vec3(left.x() * x + up.x() * y + forward.x() * z,
                        left.y() * x + up.y() * y + forward.y() * z,
                        left.z() * x + up.z() * y + forward.z() * z);
    }

    private void held(LivingEntity owner, Camera camera, PlayerRenderState player, InteractionHand hand, float partialTick) {
        var view = player != null && player.avatarRenderState != null ? player.firstPersonHandsAndItems : null;
        boolean main = hand == InteractionHand.MAIN_HAND;
        // While swapping, the equipped stack can differ from the inventory slot.
        var item = view == null ? owner.getItemInHand(hand) : main ? view.mainHandItem : view.offHandItem;
        var lamp = BlockEmitters.item(item);
        if (lamp == null) return;
        var arm = main ? owner.getMainArm() : owner.getMainArm().getOpposite();
        int side = arm == HumanoidArm.RIGHT ? 1 : -1;
        var renderer = (FirstPersonHandsAccessor)Minecraft.getInstance().gameRenderer.firstPersonHandsAndItemsRenderer;
        if (grip == null) grip = new PoseStack();
        grip.setIdentity();
        float equip = 0;
        if (view != null) {
            grip.rotateDegrees(Axis.XP, (view.viewXRot - view.xBob) * .1f);
            grip.rotateDegrees(Axis.YP, (view.viewYRot - view.yBob) * .1f);
            equip = main
                ? view.mainHandSwapScale * (1 - Mth.lerp(partialTick, view.oldMainHandHeight, view.mainHandHeight))
                : view.offHandSwapScale * (1 - Mth.lerp(partialTick, view.oldOffHandHeight, view.offHandHeight));
        }
        renderer.luciora$armPose(grip, arm, equip);
        if (view != null && view.attackHand == hand) {
            var avatar = player.avatarRenderState;
            renderer.luciora$swing(hand, avatar.swingAnimation, grip, avatar.currentSwing, side, arm);
        }
        var d = heldOffset(grip.last().pose(), camera.leftVector(), camera.upVector(), camera.forwardVector());
        // The separate hand depth target can put a grip behind a wall. Keep
        // the emitter on the eye side, including its finite luminous radius.
        var hit = world.clip(new ClipContext(eye, eye.add(d), ClipContext.Block.COLLIDER, ClipContext.Fluid.NONE, owner));
        if (hit.getType() == HitResult.Type.BLOCK) d = d.normalize().scale(Math.max(0, eye.distanceTo(hit.getLocation()) - .12));
        append(d.x, d.y, d.z, lamp.tint(), lamp.level(), lamp.flags() | DYNAMIC | HELD, flameSeed(owner.getUUID(), side > 0 ? 1 : 2));
    }

    private static long handKey(int owner, boolean left) {
        return ((long)owner << 1) | (left ? 1 : 0);
    }

    // Entities outside the caster frustum can still light a visible wall. Use
    // the interpolated body until the animated arm supplies a more precise pose.
    private void carried(LivingEntity owner, ItemStack stack, float partialTick, boolean left) {
        var lamp = BlockEmitters.item(stack);
        if (lamp == null) return;
        double angle = Math.toRadians(owner.getPreciseBodyRotation(partialTick));
        double side = (left ? .5 : -.5) * owner.getBbWidth();
        double front = owner.getBbWidth() * .6;
        var position = owner.getPosition(partialTick);
        double x = position.x - eye.x + side * Math.cos(angle) - front * Math.sin(angle);
        double z = position.z - eye.z + side * Math.sin(angle) + front * Math.cos(angle);
        int id = owner.getId();
        append(x, position.y - eye.y + owner.getEyeHeight() * .64, z, lamp.tint(), lamp.level(),
                lamp.flags() | DYNAMIC | HELD, flameSeed(owner.getUUID(), left ? 2 : 1));
        if (hands == null) hands = new Long2IntOpenHashMap();
        hands.put(handKey(id, left), data.position());
    }

    @Override
    public void position(int entity, boolean left, Matrix4fc pose) {
        // Entity submission precedes WorldViewState's read-only snapshot. Never
        // append here, since a pose can also be submitted for outlines or glint.
        if (hands == null) return;
        int end = hands.get(handKey(entity, left));
        if (end == 0 || !Float.isFinite(pose.m30()) || !Float.isFinite(pose.m31()) || !Float.isFinite(pose.m32())) return;
        data.putFloat(end - STRIDE, pose.m30()).putFloat(end - STRIDE + 4, pose.m31()).putFloat(end - STRIDE + 8, pose.m32());
    }

    private void entity(Entity entity, float partialTick) {
        int tint, flags = DYNAMIC;
        float strength;
        var type = entity.getType();
        var lamp = entity instanceof ItemEntity item ? BlockEmitters.item(item.getItem()) : null;
        if (lamp != null) {
            tint = lamp.tint();
            strength = lamp.level();
            flags |= lamp.flags();
        } else if (entity instanceof GlowSquid squid) {
            tint = 0x1affd6;
            strength = 12 * Math.clamp(1 - squid.getDarkTicksRemaining() / 10f, 0, 1);
        } else if (type == EntityTypes.SPECTRAL_ARROW) {
            tint = 0xffd65c;
            strength = 10;
        } else if (type == EntityTypes.LIGHTNING_BOLT) {
            if (((LightningBoltAccessor)entity).luciora$life() < 0 || Minecraft.getInstance().options.hideLightningFlash().get()) return;
            var strike = entity.getPosition(partialTick).subtract(eye);
            // The channel above the strike supplies the distant directional
            // term. Cluster shading still resolves its near ground contact.
            float energy = (float)(1 / (1 + strike.horizontalDistanceSqr() / (128 * 128)));
            if (energy > flashStrength) {
                var axis = new Vec3(strike.x, Math.max(10, strike.y + 24), strike.z).normalize();
                flashX = (float)axis.x;
                flashY = (float)axis.y;
                flashZ = (float)axis.z;
                flashStrength = energy;
            }
            tint = 0xcbdaff;
            strength = 160;
            flags |= LIGHTNING;
        } else if (entity instanceof PrimedTnt tnt) {
            tint = 0xffc480;
            float fuse = Math.max(0, tnt.getFuse() - partialTick);
            strength = 5 + 10 * (1 - Math.min(1, fuse / 80)) + (tnt.getFuse() / 5 % 2 == 0 ? 8 : 0);
        } else if (entity instanceof Creeper creeper && creeper.getSwelling(partialTick) > 0) {
            tint = 0xeaffcf;
            float swell = creeper.getSwelling(partialTick);
            strength = 28 * swell * swell;
        } else if (entity instanceof Guardian guardian && guardian.hasActiveAttackTarget()) {
            var target = guardian.getActiveAttackTarget();
            if (target == null) return;
            var a = entity.getPosition(partialTick).add(0, entity.getEyeHeight(), 0);
            var b = target.getPosition(partialTick).add(0, target.getBbHeight() * .5, 0);
            attack(a.subtract(eye), b.subtract(eye), guardian.getAttackAnimationScale(partialTick));
            return;
        } else if (entity instanceof Warden warden) {
            tint = BlockEmitters.SOUL;
            strength = 4 + 8 * warden.getHeartAnimation(partialTick);
        } else if (type == EntityTypes.ALLAY || type == EntityTypes.VEX || type == EntityTypes.BREEZE) {
            tint = type == EntityTypes.ALLAY ? 0x39dcff : type == EntityTypes.VEX ? 0x878aff : 0x98ceff;
            strength = 6;
        } else if (entity.isOnFire() || type == EntityTypes.BLAZE || type == EntityTypes.MAGMA_CUBE
                || type == EntityTypes.FIREBALL || type == EntityTypes.SMALL_FIREBALL || type == EntityTypes.DRAGON_FIREBALL) {
            if (type == EntityTypes.DRAGON_FIREBALL) {
                tint = 0xc523ff;
            } else {
                tint = BlockEmitters.TORCH;
                flags |= BlockEmitters.THERMAL;
            }
            strength = type == EntityTypes.FIREBALL ? 20 : 13;
            flags |= BlockEmitters.FLAME;
        } else return;
        var p = entity.getPosition(partialTick).subtract(eye);
        append(p.x, p.y + entity.getBbHeight() * .5, p.z, tint, strength, flags, flameSeed(entity.getUUID(), 0));
    }

    void writeFlash(ByteBuffer data) {
        data.putFloat(flashX).putFloat(flashY).putFloat(flashZ).putFloat(flashStrength);
    }

    MemorySegment snapshot() {
        if (data == null || data.position() == 0) return MemorySegment.NULL;
        return MemorySegment.ofArray(data.array()).asSlice(0, data.position()).asReadOnly();
    }
}
