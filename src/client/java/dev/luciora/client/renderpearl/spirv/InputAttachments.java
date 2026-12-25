package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInFragCoord;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBuiltIn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationInputAttachmentIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDim2D;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDimSubpassData;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvImageFormatUnknown;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvImageOperandsLodMask;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConvertFToS;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCopyObject;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImage;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageFetch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageRead;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFloat;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeImage;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeInt;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeSampledImage;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpVectorShuffle;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniformConstant;

import dev.luciora.client.renderpearl.spirv.SpirvModule.Inst;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;
import java.util.TreeMap;

/**
 * A split raster pass reads its input attachments at integer framebuffer coordinates.
 */
final class InputAttachments {
    private InputAttachments() {
    }

    static Map<String, Integer> indices(SpirvModule module) {
        var result = new TreeMap<String, Integer>();
        for (int id : module.globals(SpvStorageClassUniformConstant)) {
            int index = module.decoration(id, -1, SpvDecorationInputAttachmentIndex, -1);
            if (index >= 0)
                result.put(module.name(id), index);
        }
        return Map.copyOf(result);
    }

    static void lower(SpirvModule m) {
        var textures = new HashMap<Integer, Integer>();
        var imageTypes = new HashMap<Integer, Integer>();
        for (int id : m.globals(SpvStorageClassUniformConstant)) {
            if (m.decoration(id, -1, SpvDecorationInputAttachmentIndex, -1) < 0)
                continue;
            var image = m.def(m.pointee(id));
            if (image.op() != SpvOpTypeImage || image.get(2) != SpvDimSubpassData || image.get(5) != 0)
                throw SpirvModule.invalid("unsupported input attachment " + m.name(id) + " (requires a single-sample image)");
            int texture = m.type(SpvOpTypeImage, image.get(1), SpvDim2D, 0, 0, 0, 1, SpvImageFormatUnknown);
            imageTypes.put(image.get(0), texture);
            textures.put(id, texture);
            m.retypeVariable(id, SpvStorageClassUniformConstant, m.type(SpvOpTypeSampledImage, texture));
            m.undecorate(id, SpvDecorationInputAttachmentIndex);
        }
        if (textures.isEmpty())
            return;
        int scalar = m.type(SpvOpTypeFloat, 32), integer = m.type(SpvOpTypeInt, 32, 1);
        int vec4 = m.type(SpvOpTypeVector, scalar, 4), vec2 = m.type(SpvOpTypeVector, scalar, 2);
        int ivec2 = m.type(SpvOpTypeVector, integer, 2);
        int coord = EntryPointWrapper.builtin(m, SpvStorageClassInput, SpvBuiltInFragCoord);
        if (coord == 0) {
            coord = m.variable(SpvStorageClassInput, vec4);
            m.decorate(coord, SpvDecorationBuiltIn, SpvBuiltInFragCoord);
        }
        var body = new ArrayList<Inst>();
        for (var op : m.code) {
            if (op.op() == SpvOpLoad && textures.containsKey(op.get(2))) {
                int type = textures.get(op.get(2));
                int sampled = m.emit(body, SpvOpLoad, m.type(SpvOpTypeSampledImage, type), op.get(2));
                body.add(new Inst(SpvOpImage, type, op.get(1), sampled));
            } else if (op.op() == SpvOpCopyObject && imageTypes.containsKey(op.get(0))) {
                body.add(new Inst(SpvOpCopyObject, imageTypes.get(op.get(0)), op.get(1), op.get(2)));
            } else if (op.op() == SpvOpImageRead && imageTypes.containsKey(m.def(op.get(2)).get(0))) {
                if (op.a().length != 4)
                    throw SpirvModule.invalid("unsupported OpImageRead operands for input attachment");
                int position = m.emit(body, SpvOpLoad, vec4, coord);
                int xy = m.emit(body, SpvOpVectorShuffle, vec2, position, position, 0, 1);
                int pixel = m.emit(body, SpvOpConvertFToS, ivec2, xy);
                body.add(new Inst(SpvOpImageFetch, op.get(0), op.get(1), op.get(2), pixel, SpvImageOperandsLodMask, m.constant(integer, 0)));
            } else {
                body.add(op);
            }
        }
        m.code.clear();
        m.code.addAll(body);
    }
}
