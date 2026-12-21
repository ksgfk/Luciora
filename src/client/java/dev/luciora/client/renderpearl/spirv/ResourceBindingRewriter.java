package dev.luciora.client.renderpearl.spirv;

import static org.lwjgl.util.spvc.Spv.SpvCapabilityStorageImageExtendedFormats;
import static org.lwjgl.util.spvc.Spv.SpvDecorationArrayStride;
import static org.lwjgl.util.spvc.Spv.SpvDecorationBinding;
import static org.lwjgl.util.spvc.Spv.SpvDecorationDescriptorSet;
import static org.lwjgl.util.spvc.Spv.SpvDecorationMatrixStride;
import static org.lwjgl.util.spvc.Spv.SpvDecorationOffset;
import static org.lwjgl.util.spvc.Spv.SpvDecorationRowMajor;
import static org.lwjgl.util.spvc.Spv.SpvDim2D;
import static org.lwjgl.util.spvc.Spv.SpvDimBuffer;
import static org.lwjgl.util.spvc.Spv.SpvDimCube;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR16;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR16Snorm;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR16f;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR16i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR16ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR32f;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR32i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR32ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR8;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR8Snorm;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR8i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR8ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg16;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg16Snorm;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg16f;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg16i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg16ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg32f;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg32i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg32ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg8;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg8Snorm;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg8i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRg8ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba16;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba16Snorm;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba16f;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba16i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba16ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba32f;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba32i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba32ui;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba8;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba8Snorm;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba8i;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatRgba8ui;
import static org.lwjgl.util.spvc.Spv.SpvOpCopyObject;
import static org.lwjgl.util.spvc.Spv.SpvOpImage;
import static org.lwjgl.util.spvc.Spv.SpvOpLoad;
import static org.lwjgl.util.spvc.Spv.SpvOpSampledImage;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeArray;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeFloat;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeImage;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeMatrix;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeSampledImage;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeSampler;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeStruct;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeVector;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassPushConstant;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassUniform;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassUniformConstant;

import dev.luciora.client.renderpearl.spirv.SpirvModule.Inst;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;

final class ResourceBindingRewriter {
    record Resource(String name, String type, String format, int index, int bytes, String layout) {
        String alias() {
            return (type.equals("ubo") ? "LcBlock" : "LcTexture") + index;
        }
    }
    private record Image(int image, int sampler, int imageType) {}
    final Map<String, Resource> resources = new LinkedHashMap<>();
    int pushBytes;
    private final Map<String, String> formats;
    private final Map<String, Integer> inputs;

    ResourceBindingRewriter(Map<String, String> formats, Map<String, Integer> inputs) {
        this.formats = formats;
        this.inputs = inputs;
    }

    private static String signature(SpirvModule m, int id) {
        var t = m.def(id);
        return switch (t.op()) {
            case SpvOpTypeStruct -> {
                var s = new StringBuilder("{");
                for (int j = 1; j < t.a().length; j++) {
                    s.append(m.decoration(id, j - 1, SpvDecorationOffset, -1))
                        .append('/')
                        .append(m.decoration(id, j - 1, SpvDecorationMatrixStride, 0))
                        .append('/')
                        .append(m.decoration(id, j - 1, SpvDecorationRowMajor, 0))
                        .append(signature(m, t.get(j)));
                }
                yield s.append('}').toString();
            }
            case SpvOpTypeArray ->
                "a" + m.def(t.get(2)).get(2) + "/" + m.decoration(id, -1, SpvDecorationArrayStride, 0) + signature(m, t.get(1));
            case SpvOpTypeVector, SpvOpTypeMatrix -> t.op() + "x" + t.get(2) + signature(m, t.get(1));
            default -> t.op() + Arrays.toString(Arrays.copyOfRange(t.a(), 1, t.a().length));
        };
    }
    void scan(SpirvModule m) {
        var raw = new RawBlockLoadLowerer(m);
        for (int id : m.globals(SpvStorageClassUniform)) {
            int type = m.pointee(id);
            String name = m.name(type);
            register(name, "ubo", null, raw.bytes(type), signature(m, type));
        }
        for (int id : m.globals(SpvStorageClassPushConstant))
            pushBytes = Math.max(pushBytes, raw.bytes(m.pointee(id)));
        if (pushBytes > 128)
            throw SpirvModule.invalid("push constants exceed 128 bytes");
        for (int id : m.globals(SpvStorageClassUniformConstant)) {
            var sampled = m.def(m.pointee(id));
            if (sampled.op() != SpvOpTypeSampledImage)
                throw SpirvModule.invalid("expected a combined image sampler");
            var image = m.def(sampled.get(1));
            var scalar = m.def(image.get(1));
            String prefix = scalar.op() == SpvOpTypeFloat ? "" : scalar.get(2) == 0 ? "u"
                                                                                    : "i";
            String dim = switch (image.get(2)) {
                case SpvDimBuffer -> "Buffer";
                case SpvDim2D -> "2D";
                case SpvDimCube -> "Cube";
                default -> throw SpirvModule.invalid("unsupported image dimension");
            };
            if (image.get(3) == 1 || image.get(5) != 0)
                throw SpirvModule.invalid("unsupported comparison or multisample sampler");
            String name = m.name(id), format = null;
            if (dim.equals("Buffer")) {
                format = formats.get(name);
                if (format == null)
                    throw SpirvModule.invalid("missing texel format for " + name);
                imageFormat(prefix, format);
            }
            register(name, prefix + "sampler" + dim + (image.get(4) == 0 ? "" : "Array"), format, 0, "");
        }
    }
    private void register(String name, String type, String format, int bytes, String layout) {
        var old = resources.get(name);
        var value = new Resource(name, type, format, old == null ? resources.size() : old.index, bytes, layout);
        if (name.isEmpty() || old != null && !old.equals(value))
            throw SpirvModule.invalid("incompatible resource " + name);
        resources.put(name, value);
    }
    private static int imageFormat(String prefix, String format) {
        String scalar = format.endsWith("_UINT") ? "u" : format.endsWith("_SINT") ? "i"
                                                                                  : "";
        if (!scalar.equals(prefix))
            throw SpirvModule.invalid("incompatible texel format " + format);
        return switch (format) {
            case "R8_SINT" -> SpvImageFormatR8i;
            case "R8_UINT" -> SpvImageFormatR8ui;
            case "R8_SNORM" -> SpvImageFormatR8Snorm;
            case "R8_UNORM" -> SpvImageFormatR8;
            case "R16_SINT" -> SpvImageFormatR16i;
            case "R16_UINT" -> SpvImageFormatR16ui;
            case "R16_SNORM" -> SpvImageFormatR16Snorm;
            case "R16_UNORM" -> SpvImageFormatR16;
            case "R16_FLOAT" -> SpvImageFormatR16f;
            case "R32_SINT" -> SpvImageFormatR32i;
            case "R32_UINT" -> SpvImageFormatR32ui;
            case "R32_FLOAT" -> SpvImageFormatR32f;
            case "RG8_SINT" -> SpvImageFormatRg8i;
            case "RG8_UINT" -> SpvImageFormatRg8ui;
            case "RG8_SNORM" -> SpvImageFormatRg8Snorm;
            case "RG8_UNORM" -> SpvImageFormatRg8;
            case "RG16_SINT" -> SpvImageFormatRg16i;
            case "RG16_UINT" -> SpvImageFormatRg16ui;
            case "RG16_SNORM" -> SpvImageFormatRg16Snorm;
            case "RG16_UNORM" -> SpvImageFormatRg16;
            case "RG16_FLOAT" -> SpvImageFormatRg16f;
            case "RG32_SINT" -> SpvImageFormatRg32i;
            case "RG32_UINT" -> SpvImageFormatRg32ui;
            case "RG32_FLOAT" -> SpvImageFormatRg32f;
            case "RGBA8_SINT" -> SpvImageFormatRgba8i;
            case "RGBA8_UINT" -> SpvImageFormatRgba8ui;
            case "RGBA8_SNORM" -> SpvImageFormatRgba8Snorm;
            case "RGBA8_UNORM" -> SpvImageFormatRgba8;
            case "RGBA16_SINT" -> SpvImageFormatRgba16i;
            case "RGBA16_UINT" -> SpvImageFormatRgba16ui;
            case "RGBA16_SNORM" -> SpvImageFormatRgba16Snorm;
            case "RGBA16_UNORM" -> SpvImageFormatRgba16;
            case "RGBA16_FLOAT" -> SpvImageFormatRgba16f;
            case "RGBA32_SINT" -> SpvImageFormatRgba32i;
            case "RGBA32_UINT" -> SpvImageFormatRgba32ui;
            case "RGBA32_FLOAT" -> SpvImageFormatRgba32f;
            default -> throw SpirvModule.invalid("unsupported texel format " + format);
        };
    }
    static void binding(SpirvModule m, int id, int group, int slot) {
        m.decorate(id, SpvDecorationDescriptorSet, group);
        m.decorate(id, SpvDecorationBinding, slot);
    }
    void rewrite(SpirvModule m) {
        var raw = new RawBlockLoadLowerer(m);
        for (int id : m.globals(SpvStorageClassUniform)) {
            var r = resources.get(m.name(m.pointee(id)));
            raw.block(id, r.alias(), r.bytes);
            binding(m, id, 2, r.index * 2);
        }
        for (int id : m.globals(SpvStorageClassPushConstant))
            raw.block(id, "LcPush", pushBytes);
        raw.run();
        var images = new HashMap<Integer, Image>();
        for (int id : m.globals(SpvStorageClassUniformConstant)) {
            var r = resources.get(m.name(id));
            // InputAttachments.lower validated the same variable in the sampled lane.
            if (m.def(m.pointee(id)).op() == SpvOpTypeImage) {
                m.name(id, r.alias());
                binding(m, id, 2, r.index * 2);
                continue;
            }
            int imageType = m.def(m.pointee(id)).get(1);
            int sampler = 0;
            if (r.format != null) {
                var image = m.def(imageType);
                var args = Arrays.copyOfRange(image.a(), 1, image.a().length);
                args[6] = imageFormat(r.type.substring(0, r.type.indexOf("sampler")), r.format);
                imageType = m.type(SpvOpTypeImage, args);
                if (args[6] != SpvImageFormatRgba32f && args[6] != SpvImageFormatRgba32i && args[6] != SpvImageFormatRgba32ui)
                    m.capability(SpvCapabilityStorageImageExtendedFormats);
            } else if (!inputs.containsKey(r.name)) {
                sampler = m.variable(SpvStorageClassUniformConstant, m.type(SpvOpTypeSampler));
                m.name(sampler, r.alias() + "State");
                binding(m, sampler, 2, r.index * 2 + 1);
            }
            m.retypeVariable(id, SpvStorageClassUniformConstant, imageType);
            m.name(id, r.alias());
            binding(m, id, 2, r.index * 2);
            images.put(id, new Image(id, sampler, imageType));
        }
        var body = new ArrayList<Inst>();
        var loaded = new HashMap<Integer, Integer>();
        for (var i : m.code) {
            if (i.op() == SpvOpLoad && images.containsKey(i.get(2))) {
                var image = images.get(i.get(2));
                int texture = m.emit(body, SpvOpLoad, image.imageType, image.image);
                loaded.put(i.get(1), texture);
                if (image.sampler != 0) {
                    int state = m.emit(body, SpvOpLoad, m.type(SpvOpTypeSampler), image.sampler);
                    body.add(new Inst(SpvOpSampledImage, i.get(0), i.get(1), texture, state));
                } else
                    m.forgetResult(i.get(1));
            } else if (i.op() == SpvOpImage && loaded.containsKey(i.get(2))) {
                int texture = loaded.get(i.get(2));
                body.add(new Inst(SpvOpCopyObject, m.def(texture).get(0), i.get(1), texture));
            } else
                body.add(i);
        }
        m.code.clear();
        m.code.addAll(body);
    }
}
