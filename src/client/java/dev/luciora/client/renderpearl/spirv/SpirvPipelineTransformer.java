package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInInstanceIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPointCoord;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPointSize;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInVertexIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBuiltIn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationLocation;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvExecutionModelFragment;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvExecutionModelVertex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeConstruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExtInst;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFAdd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFMul;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFOrdLessThan;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSelect;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFloat;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassOutput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassPushConstant;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniform;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniformConstant;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

public final class SpirvPipelineTransformer {
    public record Attribute(String name, int slot, int stride, boolean perInstance, int offset, String encoding, int bits, int components) {}
    public record Binding(String name, String type, String format) {}
    public record Stage(byte[] vulkan, byte[] d3d, boolean input, boolean output) {}
    public record Program(Stage vertex, Stage fragment, byte[] pixelLocalFragment, Map<Integer, String> attributes, Map<String, Binding> bindings, boolean vertexIndex,
                          boolean instanceIndex, int pushBytes) {}

    private static SpirvModule parse(byte[] bytes) {
        if (bytes.length % 4 != 0)
            throw SpirvModule.invalid("unaligned module size");
        return new SpirvModule(ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).asIntBuffer());
    }
    public static Map<String, Integer> inputAttachments(byte[] fragment) {
        return InputAttachments.indices(parse(fragment));
    }

    public static Program transform(byte[] vertex, byte[] fragment, Map<String, String> texels, List<Attribute> attributes, boolean points,
                                    boolean resident, boolean vanillaTerrain) {
        var vs = parse(vertex);
        var fs = parse(fragment);
        if (vs.model() != SpvExecutionModelVertex || fs.model() != SpvExecutionModelFragment)
            throw SpirvModule.invalid("unexpected shader stage");
        DeadVaryingPruner.run(vs, fs);
        var inputs = InputAttachments.indices(fs);
        var local = inputs.isEmpty() ? null : parse(fs.bytes());
        InputAttachments.lower(fs);
        var resources = new ResourceBindingRewriter(texels, inputs);
        resources.scan(vs);
        resources.scan(fs);
        resources.rewrite(vs);
        resources.rewrite(fs);
        if (local != null)
            resources.rewrite(local);
        var packed = resources.resources.get("TerrainVertexBuffer");
        if (resident && packed != null) {
            for (var module : local == null ? List.of(vs, fs) : List.of(vs, fs, local)) {
                for (int id : module.globals(SpvStorageClassUniformConstant)) {
                    if (module.name(id).equals(packed.alias())) {
                        module.name(id, "LcPackedTerrain");
                        ResourceBindingRewriter.binding(module, id, 0, 2);
                    }
                }
            }
        }
        var names = new LinkedHashMap<Integer, String>();
        int visibility = 0;
        for (int id : vs.globals(SpvStorageClassInput)) {
            int loc = vs.decoration(id, -1, SpvDecorationLocation, -1);
            if (loc >= 0) {
                names.put(loc, vs.name(id));
                if (vs.name(id).equals("ChunkVisibility"))
                    visibility = id;
            }
        }
        int vid = EntryPointWrapper.builtin(vs, SpvStorageClassInput, SpvBuiltInVertexIndex);
        int iid = EntryPointWrapper.builtin(vs, SpvStorageClassInput, SpvBuiltInInstanceIndex);
        int size = EntryPointWrapper.builtin(vs, SpvStorageClassOutput, SpvBuiltInPointSize);
        if (size != 0)
            DeadVaryingPruner.privatize(vs, size);
        int coord = EntryPointWrapper.builtin(fs, SpvStorageClassInput, SpvBuiltInPointCoord), varying = 0;
        if (coord != 0) {
            if (!points)
                throw SpirvModule.invalid("gl_PointCoord requires points");
            int location = DeadVaryingPruner.freeLocation(vs, fs);
            fs.undecorate(coord, SpvDecorationBuiltIn);
            fs.decorate(coord, SpvDecorationLocation, location);
            if (local != null) {
                local.undecorate(coord, SpvDecorationBuiltIn);
                local.decorate(coord, SpvDecorationLocation, location);
            }
            varying = vs.variable(SpvStorageClassOutput, vs.type(SpvOpTypeVector, vs.type(SpvOpTypeFloat, 32), 2));
            vs.decorate(varying, SpvDecorationLocation, location);
        }
        var vk = parse(vs.bytes());
        var dx = parse(vs.bytes());
        wrapVertex(vk, vid, iid, visibility, size, varying, attributes, points, resident, false);
        // Minecraft's packed multi-draw path uses firstIndex / firstInstance and a
        // zero baseVertex. The instance stream is stepped by IA on both backends.
        // Preserve the D3D draw-base adapter for all other vertex layouts.
        boolean packedMultiDraw = vanillaTerrain && !resident && packed != null && visibility != 0
                && names.containsValue("ChunkPosition") && names.containsValue("BufferStartOffsets");
        wrapVertex(dx, packedMultiDraw ? 0 : vid, iid, visibility, size, varying, attributes, points, resident, true);
        wrapFragment(fs);
        if (local != null) {
            wrapFragment(local);
            nameBlocks(local);
        }
        var bindings = new LinkedHashMap<String, Binding>();
        resources.resources.values().forEach(r -> bindings.put(r.alias(), new Binding(r.name(), r.type(), r.format())));
        var vertexStage = stage(vk, dx);
        var fragmentStage = stage(fs, parse(fs.bytes()));
        return new Program(vertexStage, fragmentStage, local == null ? null : local.bytes(), Map.copyOf(names), Map.copyOf(bindings), vid != 0, iid != 0, resources.pushBytes);
    }
    /** Keep the original entry and its kill/return paths. Only successful fragments reach the two stores. */
    public static byte[] canvas(byte[] original) {
        var fs = parse(original);
        var outputs = fs.globals(SpvStorageClassOutput);
        if (fs.model() != SpvExecutionModelFragment || outputs.size() != 1) {
            throw SpirvModule.invalid("canvas requires a single fragment output");
        }
        int color = outputs.getFirst();
        int vector = fs.pointee(color);
        var type = fs.def(vector);
        if (fs.decoration(color, -1, SpvDecorationLocation, -1) != 0 || type.op() != SpvOpTypeVector
                || type.get(2) != 4 || fs.def(type.get(1)).op() != SpvOpTypeFloat || fs.def(type.get(1)).get(1) != 32) {
            throw SpirvModule.invalid("canvas requires location zero float4");
        }
        var pixel = new EntryPointWrapper(fs, "PSMain");
        int mask = fs.variable(SpvStorageClassOutput, pixel.fp);
        fs.decorate(mask, SpvDecorationLocation, 1);
        fs.name(mask, "ReactiveMask");
        pixel.call();
        int input = pixel.load(color);
        int[] channels = new int[4];
        for (int i = 0; i < 4; i++) {
            int v = pixel.op(SpvOpCompositeExtract, pixel.fp, input, i);
            if (i < 3) {
                int low = pixel.op(SpvOpFMul, pixel.fp, v, pixel.f(1f / 12.92f));
                int small = pixel.op(SpvOpFOrdLessThan, pixel.bool, v, pixel.f(0.04045f));
                int base = pixel.op(SpvOpFMul, pixel.fp, pixel.op(SpvOpFAdd, pixel.fp, v, pixel.f(0.055f)), pixel.f(1f / 1.055f));
                int positive = pixel.op(SpvOpSelect, pixel.fp, small, pixel.f(1f), base);
                int high = pixel.op(SpvOpExtInst, pixel.fp, fs.glsl(), 26, positive, pixel.f(2.4f));
                v = pixel.op(SpvOpSelect, pixel.fp, small, low, high);
            }
            channels[i] = v;
        }
        pixel.store(color, pixel.op(SpvOpCompositeConstruct, vector, channels));
        pixel.store(mask, pixel.f(1f));
        pixel.finish(false);
        return fs.bytes();
    }

    private static void wrapFragment(SpirvModule fs) {
        var pixel = new EntryPointWrapper(fs, "PSMain");
        pixel.call();
        pixel.finish(false);
    }
    private static Stage stage(SpirvModule vk, SpirvModule dx) {
        for (int push : dx.globals(SpvStorageClassPushConstant)) {
            DeadVaryingPruner.changeStorage(dx, push, SpvStorageClassUniform);
            ResourceBindingRewriter.binding(dx, push, 3, 0);
        }
        nameBlocks(vk);
        byte[] vulkan = vk.bytes(), d3d = dx.bytes();
        parse(vulkan);
        parse(d3d);
        return new Stage(vulkan, d3d, !dx.globals(SpvStorageClassInput).isEmpty(), !dx.globals(SpvStorageClassOutput).isEmpty());
    }
    private static void nameBlocks(SpirvModule vk) {
        for (int storage : new int[] {SpvStorageClassUniform, SpvStorageClassPushConstant})
            for (int block : vk.globals(storage)) {
                vk.memberName(vk.pointee(block), 0, vk.name(block) + "_raw");
                vk.name(block, vk.name(vk.pointee(block)));
            }
    }
    private static void wrapVertex(SpirvModule m, int vid, int iid, int visibility, int size, int varying, List<Attribute> attributes,
                                   boolean points, boolean resident, boolean dx) {
        var wrapper = new EntryPointWrapper(m, "VSMain");
        if (points) {
            var sprite = new PointSpriteWrapper(wrapper);
            sprite.before(attributes, vid, iid, size);
            wrapper.call();
            sprite.after(varying);
        } else {
            if (resident)
                wrapper.resident(vid, iid, visibility, dx);
            else if (dx) {
                wrapper.drawBase(vid, 0);
                wrapper.drawBase(iid, 1);
            }
            wrapper.call();
        }
        wrapper.finish(dx);
    }
}
