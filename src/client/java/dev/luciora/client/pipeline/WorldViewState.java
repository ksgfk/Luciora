package dev.luciora.client.pipeline;

import dev.luciora.client.renderpearl.WorldFrameData;
import dev.luciora.client.world.PartMotion;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import net.minecraft.client.CloudStatus;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.util.ARGB;
import org.joml.Matrix4fc;
import org.joml.Vector4fc;

/** A snapshot for one LevelRenderer invocation, in the constant layout of common/per_view.hlsli. */
public final class WorldViewState implements WorldFrameData {
    private final byte[] bytes = new byte[BYTES];
    private final MemorySegment lights, parts, volume;

    public WorldViewState(Matrix4fc projection, CameraRenderState camera, LevelRenderState level, OptionsRenderState options,
                          Vector4fc clear, boolean sky, boolean oit, boolean waterMask, boolean outline, boolean independentGizmoDepth) {
        var data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        // JOML uses column-major matrices. Absolute element access also works with heap-backed buffers.
        var rotation = camera.viewRotationMatrix;
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row) {
                int offset = 4 * (4 * column + row);
                data.putFloat(offset, projection.get(column, row));
                data.putFloat(64 + offset, rotation.get(column, row));
                data.putFloat(128 + offset, rotation.get(row, column));
            }
        var environment = ((WorldEnvironment.Owner)level).luciora$environment();
        int flags = environment.particleFlags() | (sky ? 1 : 0) | (oit ? 2 : 0) | (waterMask ? 4 : 0) | (outline ? 8 : 0) | (independentGizmoDepth ? 16 : 0) | (options.cloudStatus != CloudStatus.OFF && ARGB.alpha(level.cloudColor) > 0 ? 32 : 0) | (level.renderWireframeTerrain ? 64 : 0);
        var block = camera.blockPos;
        var pos = camera.pos;
        var fog = camera.fogData;
        var skyState = level.skyRenderState;
        var border = level.worldBorderRenderState;
        var weather = level.weatherRenderState;
        data.position(192);
        data.putInt(block.getX()).putInt(block.getY()).putInt(block.getZ()).putInt(flags);
        data.putFloat((float)(pos.x - block.getX())).putFloat((float)(pos.y - block.getY())).putFloat((float)(pos.z - block.getZ())).putFloat(camera.cameraEntityPartialTicks);
        data.putFloat(fog.color.x).putFloat(fog.color.y).putFloat(fog.color.z).putFloat(fog.color.w);
        data.putFloat(fog.environmentalStart).putFloat(fog.environmentalEnd).putFloat(fog.renderDistanceStart).putFloat(fog.renderDistanceEnd);
        data.putFloat(clear.x()).putFloat(clear.y()).putFloat(clear.z()).putFloat(0);
        data.putFloat(skyState.sunAngle).putFloat(skyState.moonAngle).putFloat(skyState.starAngle).putFloat(skyState.rainBrightness);
        data.putFloat(level.cloudHeight).putFloat(weather.intensity).putFloat(skyState.starBrightness).putFloat((float)border.alpha);
        data.putFloat((float)(border.minX - pos.x)).putFloat((float)(border.maxX - pos.x)).putFloat((float)(border.minZ - pos.z)).putFloat((float)(border.maxZ - pos.z));
        data.putInt(level.cloudColor).putInt(border.tint).putInt(options.cloudRange).putInt(weather.radius);
        var color = skyState.skyColor;
        data.putFloat(color == null ? 0 : color.x()).putFloat(color == null ? 0 : color.y()).putFloat(color == null ? 0 : color.z()).putFloat(skyState.endFlashIntensity);
        data.putFloat(fog.skyEnd).putFloat(fog.cloudEnd);
        environment.write(data, level, camera);
        lights = environment.lights();
        volume = environment.volume();
        parts = PartMotion.snapshot();
    }

    @Override
    public MemorySegment parts() {
        return parts;
    }

    @Override
    public MemorySegment volume() {
        return volume;
    }

    @Override
    public MemorySegment lights() {
        return lights;
    }

    @Override
    public void writeTo(MemorySegment destination) {
        destination.copyFrom(MemorySegment.ofArray(bytes));
    }
}
