package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInFragCoord;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInInstanceIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPointCoord;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPointSize;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPosition;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInVertexIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBinding;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBlock;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBuiltIn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationDescriptorSet;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationInputAttachmentIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationLocation;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationOffset;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDimSubpassData;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvExecutionModelFragment;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvExecutionModelVertex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvImageFormatUnknown;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCapability;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeConstruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConstant;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpDecorate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpEntryPoint;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExecutionMode;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExtInstImport;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionEnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageFetch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageRead;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLabel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpMemberDecorate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpMemoryModel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpName;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpReturn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpStore;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFloat;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeImage;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeInt;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypePointer;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeStruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVoid;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpVariable;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassOutput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassPrivate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniform;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniformConstant;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

import org.junit.jupiter.api.Test;

final class SpirvPipelineTransformerTest {
    private static final int SPV_MAGIC = 0x07230203;
    private static final int SPV_VERSION = 0x00010300;
    private static final int SPV_CAP_SHADER = 1;
    private static final int SPV_CAP_INPUT_ATTACHMENT = 40;
    private static final int SPV_EXEC_ORIGIN_UPPER_LEFT = 7;

    private static final class Builder {
        private int nextId = 1;
        private final List<Integer> caps = new ArrayList<>();
        private final List<Integer> extImports = new ArrayList<>();
        private final List<Integer> entryPoints = new ArrayList<>();
        private final List<Integer> execModes = new ArrayList<>();
        private final List<Integer> names = new ArrayList<>();
        private final List<Integer> decorations = new ArrayList<>();
        private final List<Integer> types = new ArrayList<>();
        private final List<Integer> code = new ArrayList<>();

        int id() {
            return nextId++;
        }

        void emit(List<Integer> section, int op, int... operands) {
            section.add(((operands.length + 1) << 16) | op);
            for (int operand : operands) {
                section.add(operand);
            }
        }

        void emitString(List<Integer> section, int op, int[] prefix, String text, int... suffix) {
            byte[] utf8 = text.getBytes(StandardCharsets.UTF_8);
            int strWords = (utf8.length + 4) / 4;
            int[] words = new int[prefix.length + strWords + suffix.length];
            System.arraycopy(prefix, 0, words, 0, prefix.length);
            for (int i = 0; i < utf8.length; i++) {
                words[prefix.length + i / 4] |= (utf8[i] & 0xFF) << ((i % 4) * 8);
            }
            System.arraycopy(suffix, 0, words, prefix.length + strWords, suffix.length);
            emit(section, op, words);
        }

        void capability(int cap) {
            emit(caps, SpvOpCapability, cap);
        }

        int extImport(String name) {
            int result = id();
            emitString(extImports, SpvOpExtInstImport, new int[]{result}, name);
            return result;
        }

        void entryPoint(int model, int entryId, String name, int... interfaces) {
            emitString(entryPoints, SpvOpEntryPoint, new int[]{model, entryId}, name, interfaces);
        }

        void originUpperLeft(int entryId) {
            emit(execModes, SpvOpExecutionMode, entryId, SPV_EXEC_ORIGIN_UPPER_LEFT);
        }

        void name(int target, String text) {
            emitString(names, SpvOpName, new int[]{target}, text);
        }

        void decorate(int target, int decoration, int... args) {
            int[] operands = new int[2 + args.length];
            operands[0] = target;
            operands[1] = decoration;
            System.arraycopy(args, 0, operands, 2, args.length);
            emit(decorations, SpvOpDecorate, operands);
        }

        void memberDecorate(int structType, int member, int decoration, int... args) {
            int[] operands = new int[3 + args.length];
            operands[0] = structType;
            operands[1] = member;
            operands[2] = decoration;
            System.arraycopy(args, 0, operands, 3, args.length);
            emit(decorations, SpvOpMemberDecorate, operands);
        }

        int typeVoid() {
            int id = id();
            emit(types, SpvOpTypeVoid, id);
            return id;
        }

        int typeFunc(int ret, int... params) {
            int id = id();
            int[] ops = new int[2 + params.length];
            ops[0] = id;
            ops[1] = ret;
            System.arraycopy(params, 0, ops, 2, params.length);
            emit(types, SpvOpTypeFunction, ops);
            return id;
        }

        int typeFloat(int bits) {
            int id = id();
            emit(types, SpvOpTypeFloat, id, bits);
            return id;
        }

        int typeInt(int bits, int signed) {
            int id = id();
            emit(types, SpvOpTypeInt, id, bits, signed);
            return id;
        }

        int typeVector(int comp, int count) {
            int id = id();
            emit(types, SpvOpTypeVector, id, comp, count);
            return id;
        }

        int typeStruct(int... members) {
            int id = id();
            int[] ops = new int[1 + members.length];
            ops[0] = id;
            System.arraycopy(members, 0, ops, 1, members.length);
            emit(types, SpvOpTypeStruct, ops);
            return id;
        }

        int typeImage(int sampled, int dim, int format) {
            int id = id();
            emit(types, SpvOpTypeImage, id, sampled, dim, 0, 0, 0, dim == SpvDimSubpassData ? 2 : 1, format);
            return id;
        }

        int typePointer(int storage, int pointee) {
            int id = id();
            emit(types, SpvOpTypePointer, id, storage, pointee);
            return id;
        }

        int constant(int type, int value) {
            int id = id();
            emit(types, SpvOpConstant, type, id, value);
            return id;
        }

        int globalVar(int ptrType, int storage) {
            int id = id();
            emit(types, SpvOpVariable, ptrType, id, storage);
            return id;
        }

        byte[] build() {
            List<Integer> words = new ArrayList<>();
            words.add(SPV_MAGIC);
            words.add(SPV_VERSION);
            words.add(0);
            words.add(nextId);
            words.add(0);
            words.addAll(caps);
            words.addAll(extImports);
            emit(words, SpvOpMemoryModel, 0, 1);
            words.addAll(entryPoints);
            words.addAll(execModes);
            words.addAll(names);
            words.addAll(decorations);
            words.addAll(types);
            words.addAll(code);
            ByteBuffer buffer = ByteBuffer.allocate(words.size() * 4).order(ByteOrder.LITTLE_ENDIAN);
            for (int w : words) {
                buffer.putInt(w);
            }
            return buffer.array();
        }
    }

    private static SpirvModule parse(byte[] bytes) {
        return new SpirvModule(ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).asIntBuffer());
    }

    private static String entryName(byte[] spirv) {
        var words = ByteBuffer.wrap(spirv).order(ByteOrder.LITTLE_ENDIAN).asIntBuffer();
        words.position(5);
        while (words.hasRemaining()) {
            int first = words.get();
            int count = first >>> 16;
            int op = first & 0xFFFF;
            int[] args = new int[count - 1];
            words.get(args);
            if (op == SpvOpEntryPoint) {
                var bytes = new byte[(args.length - 2) * 4];
                int length = 0;
                for (int i = 2; i < args.length; i++) {
                    int word = args[i];
                    for (int shift = 0; shift < 32; shift += 8) {
                        byte b = (byte) ((word >>> shift) & 0xFF);
                        if (b == 0) {
                            return new String(bytes, 0, length, StandardCharsets.UTF_8);
                        }
                        bytes[length++] = b;
                    }
                }
                return new String(bytes, 0, length, StandardCharsets.UTF_8);
            }
        }
        throw new AssertionError("Missing OpEntryPoint");
    }

    @Test
    void prunesDeadVaryingLowersRawUboAndWrapsEntryPoints() {
        Builder vs = new Builder();
        vs.capability(SPV_CAP_SHADER);
        int vVoid = vs.typeVoid();
        int vFn = vs.typeFunc(vVoid);
        int vFloat = vs.typeFloat(32);
        int vInt = vs.typeInt(32, 1);
        int vVec4 = vs.typeVector(vFloat, 4);
        int vStruct = vs.typeStruct(vVec4);
        vs.decorate(vStruct, SpvDecorationBlock);
        vs.memberDecorate(vStruct, 0, SpvDecorationOffset, 0);
        int vZero = vs.constant(vInt, 0);
        int vPtrUbo = vs.typePointer(SpvStorageClassUniform, vStruct);
        int vPtrVec4Ubo = vs.typePointer(SpvStorageClassUniform, vVec4);
        int vPtrOut = vs.typePointer(SpvStorageClassOutput, vVec4);
        int vPtrIn = vs.typePointer(SpvStorageClassInput, vInt);
        int vUbo = vs.globalVar(vPtrUbo, SpvStorageClassUniform);
        int vPos = vs.globalVar(vPtrOut, SpvStorageClassOutput);
        int vLive = vs.globalVar(vPtrOut, SpvStorageClassOutput);
        int vDead = vs.globalVar(vPtrOut, SpvStorageClassOutput);
        int vVid = vs.globalVar(vPtrIn, SpvStorageClassInput);
        int vIid = vs.globalVar(vPtrIn, SpvStorageClassInput);
        vs.name(vStruct, "Globals");
        vs.name(vLive, "vColor");
        vs.name(vDead, "vUnused");
        vs.decorate(vUbo, SpvDecorationDescriptorSet, 0);
        vs.decorate(vUbo, SpvDecorationBinding, 0);
        vs.decorate(vPos, SpvDecorationBuiltIn, SpvBuiltInPosition);
        vs.decorate(vLive, SpvDecorationLocation, 0);
        vs.decorate(vDead, SpvDecorationLocation, 1);
        vs.decorate(vVid, SpvDecorationBuiltIn, SpvBuiltInVertexIndex);
        vs.decorate(vIid, SpvDecorationBuiltIn, SpvBuiltInInstanceIndex);
        int vMain = vs.id();
        vs.entryPoint(SpvExecutionModelVertex, vMain, "main", vPos, vLive, vDead, vVid, vIid, vUbo);
        vs.emit(vs.code, SpvOpFunction, vVoid, vMain, 0, vFn);
        vs.emit(vs.code, SpvOpLabel, vs.id());
        int vFieldPtr = vs.id();
        vs.emit(vs.code, SpvOpAccessChain, vPtrVec4Ubo, vFieldPtr, vUbo, vZero);
        int vLoaded = vs.id();
        vs.emit(vs.code, SpvOpLoad, vVec4, vLoaded, vFieldPtr);
        vs.emit(vs.code, SpvOpStore, vPos, vLoaded);
        vs.emit(vs.code, SpvOpStore, vLive, vLoaded);
        vs.emit(vs.code, SpvOpStore, vDead, vLoaded);
        vs.emit(vs.code, SpvOpReturn);
        vs.emit(vs.code, SpvOpFunctionEnd);

        Builder fs = new Builder();
        fs.capability(SPV_CAP_SHADER);
        int fVoid = fs.typeVoid();
        int fFn = fs.typeFunc(fVoid);
        int fFloat = fs.typeFloat(32);
        int fVec4 = fs.typeVector(fFloat, 4);
        int fPtrIn = fs.typePointer(SpvStorageClassInput, fVec4);
        int fPtrOut = fs.typePointer(SpvStorageClassOutput, fVec4);
        int fIn = fs.globalVar(fPtrIn, SpvStorageClassInput);
        int fOut = fs.globalVar(fPtrOut, SpvStorageClassOutput);
        fs.decorate(fIn, SpvDecorationLocation, 0);
        fs.decorate(fOut, SpvDecorationLocation, 0);
        int fMain = fs.id();
        fs.entryPoint(SpvExecutionModelFragment, fMain, "main", fIn, fOut);
        fs.originUpperLeft(fMain);
        fs.emit(fs.code, SpvOpFunction, fVoid, fMain, 0, fFn);
        fs.emit(fs.code, SpvOpLabel, fs.id());
        int fColor = fs.id();
        fs.emit(fs.code, SpvOpLoad, fVec4, fColor, fIn);
        fs.emit(fs.code, SpvOpStore, fOut, fColor);
        fs.emit(fs.code, SpvOpReturn);
        fs.emit(fs.code, SpvOpFunctionEnd);

        var program = SpirvPipelineTransformer.transform(vs.build(), fs.build(), Map.of(), List.of(), false, false);
        assertTrue(program.vertexIndex());
        assertTrue(program.instanceIndex());
        assertTrue(program.bindings().values().stream().anyMatch(b -> b.name().equals("Globals") && b.type().equals("ubo")));

        var vkVs = parse(program.vertex().vulkan());
        var dxVs = parse(program.vertex().d3d());
        assertEquals("VSMain", entryName(program.vertex().vulkan()));
        assertEquals("PSMain", entryName(program.fragment().vulkan()));
        assertTrue(vkVs.globals(SpvStorageClassOutput).stream().noneMatch(id -> vkVs.decoration(id, -1, SpvDecorationLocation, -1) == 1));
        assertTrue(vkVs.globals(SpvStorageClassPrivate).stream().anyMatch(id -> vkVs.name(id).equals("vUnused")));
        assertTrue(vkVs.globals(SpvStorageClassUniform).stream().noneMatch(id -> vkVs.name(vkVs.pointee(id)).equals("LcDrawParams")));
        assertTrue(dxVs.globals(SpvStorageClassUniform).stream().anyMatch(id -> dxVs.name(dxVs.pointee(id)).equals("LcDrawParams")));
    }

    @Test
    void rewritesPointSpritesWithPointCoordVarying() {
        Builder vs = new Builder();
        vs.capability(SPV_CAP_SHADER);
        int vVoid = vs.typeVoid();
        int vFn = vs.typeFunc(vVoid);
        int vFloat = vs.typeFloat(32);
        int vInt = vs.typeInt(32, 1);
        int vVec4 = vs.typeVector(vFloat, 4);
        int vPtrOutVec4 = vs.typePointer(SpvStorageClassOutput, vVec4);
        int vPtrOutFloat = vs.typePointer(SpvStorageClassOutput, vFloat);
        int vPtrInInt = vs.typePointer(SpvStorageClassInput, vInt);
        int vPos = vs.globalVar(vPtrOutVec4, SpvStorageClassOutput);
        int vPointSize = vs.globalVar(vPtrOutFloat, SpvStorageClassOutput);
        int vVid = vs.globalVar(vPtrInInt, SpvStorageClassInput);
        int vOne = vs.constant(vFloat, Float.floatToRawIntBits(1.0f));
        vs.decorate(vPos, SpvDecorationBuiltIn, SpvBuiltInPosition);
        vs.decorate(vPointSize, SpvDecorationBuiltIn, SpvBuiltInPointSize);
        vs.decorate(vVid, SpvDecorationBuiltIn, SpvBuiltInVertexIndex);
        int vMain = vs.id();
        vs.entryPoint(SpvExecutionModelVertex, vMain, "main", vPos, vPointSize, vVid);
        vs.emit(vs.code, SpvOpFunction, vVoid, vMain, 0, vFn);
        vs.emit(vs.code, SpvOpLabel, vs.id());
        int vConstPos = vs.id();
        vs.emit(vs.code, SpvOpCompositeConstruct, vVec4, vConstPos, vOne, vOne, vOne, vOne);
        vs.emit(vs.code, SpvOpStore, vPos, vConstPos);
        vs.emit(vs.code, SpvOpStore, vPointSize, vOne);
        vs.emit(vs.code, SpvOpReturn);
        vs.emit(vs.code, SpvOpFunctionEnd);

        Builder fs = new Builder();
        fs.capability(SPV_CAP_SHADER);
        int fVoid = fs.typeVoid();
        int fFn = fs.typeFunc(fVoid);
        int fFloat = fs.typeFloat(32);
        int fVec2 = fs.typeVector(fFloat, 2);
        int fVec4 = fs.typeVector(fFloat, 4);
        int fOne = fs.constant(fFloat, Float.floatToRawIntBits(1.0f));
        int fPtrInVec2 = fs.typePointer(SpvStorageClassInput, fVec2);
        int fPtrOutVec4 = fs.typePointer(SpvStorageClassOutput, fVec4);
        int fPointCoord = fs.globalVar(fPtrInVec2, SpvStorageClassInput);
        int fOut = fs.globalVar(fPtrOutVec4, SpvStorageClassOutput);
        fs.decorate(fPointCoord, SpvDecorationBuiltIn, SpvBuiltInPointCoord);
        fs.decorate(fOut, SpvDecorationLocation, 0);
        int fMain = fs.id();
        fs.entryPoint(SpvExecutionModelFragment, fMain, "main", fPointCoord, fOut);
        fs.originUpperLeft(fMain);
        fs.emit(fs.code, SpvOpFunction, fVoid, fMain, 0, fFn);
        fs.emit(fs.code, SpvOpLabel, fs.id());
        int fUv = fs.id();
        fs.emit(fs.code, SpvOpLoad, fVec2, fUv, fPointCoord);
        int fOutColor = fs.id();
        fs.emit(fs.code, SpvOpCompositeConstruct, fVec4, fOutColor, fOne, fOne, fOne, fOne);
        fs.emit(fs.code, SpvOpStore, fOut, fOutColor);
        fs.emit(fs.code, SpvOpReturn);
        fs.emit(fs.code, SpvOpFunctionEnd);

        byte[] vsBytes = vs.build();
        byte[] fsBytes = fs.build();
        assertThrows(IllegalArgumentException.class, () -> SpirvPipelineTransformer.transform(vsBytes, fsBytes, Map.of(), List.of(), false, false));

        var program = SpirvPipelineTransformer.transform(vsBytes, fsBytes, Map.of(), List.of(), true, false);
        var transformedFs = parse(program.fragment().vulkan());
        assertTrue(transformedFs.globals(SpvStorageClassInput).stream().anyMatch(id -> transformedFs.decoration(id, -1, SpvDecorationLocation, -1) >= 0));
        assertTrue(transformedFs.globals(SpvStorageClassInput).stream().noneMatch(id -> transformedFs.decoration(id, -1, SpvDecorationBuiltIn, -1) == SpvBuiltInPointCoord));
    }

    @Test
    void lowersInputAttachmentsAndWrapsCanvasWithReactiveMask() {
        Builder vs = new Builder();
        vs.capability(SPV_CAP_SHADER);
        int vVoid = vs.typeVoid();
        int vFn = vs.typeFunc(vVoid);
        int vFloat = vs.typeFloat(32);
        int vVec4 = vs.typeVector(vFloat, 4);
        int vOne = vs.constant(vFloat, Float.floatToRawIntBits(1.0f));
        int vPtrOut = vs.typePointer(SpvStorageClassOutput, vVec4);
        int vPos = vs.globalVar(vPtrOut, SpvStorageClassOutput);
        vs.decorate(vPos, SpvDecorationBuiltIn, SpvBuiltInPosition);
        int vMain = vs.id();
        vs.entryPoint(SpvExecutionModelVertex, vMain, "main", vPos);
        vs.emit(vs.code, SpvOpFunction, vVoid, vMain, 0, vFn);
        vs.emit(vs.code, SpvOpLabel, vs.id());
        int vVal = vs.id();
        vs.emit(vs.code, SpvOpCompositeConstruct, vVec4, vVal, vOne, vOne, vOne, vOne);
        vs.emit(vs.code, SpvOpStore, vPos, vVal);
        vs.emit(vs.code, SpvOpReturn);
        vs.emit(vs.code, SpvOpFunctionEnd);

        Builder fs = new Builder();
        fs.capability(SPV_CAP_SHADER);
        fs.capability(SPV_CAP_INPUT_ATTACHMENT);
        int fVoid = fs.typeVoid();
        int fFn = fs.typeFunc(fVoid);
        int fFloat = fs.typeFloat(32);
        int fInt = fs.typeInt(32, 1);
        int fVec4 = fs.typeVector(fFloat, 4);
        int fIvec2 = fs.typeVector(fInt, 2);
        int fZero = fs.constant(fInt, 0);
        int fSubpassType = fs.typeImage(fFloat, SpvDimSubpassData, SpvImageFormatUnknown);
        int fPtrSubpass = fs.typePointer(SpvStorageClassUniformConstant, fSubpassType);
        int fSubpass = fs.globalVar(fPtrSubpass, SpvStorageClassUniformConstant);
        fs.name(fSubpass, "SceneInput");
        fs.decorate(fSubpass, SpvDecorationDescriptorSet, 0);
        fs.decorate(fSubpass, SpvDecorationBinding, 0);
        fs.decorate(fSubpass, SpvDecorationInputAttachmentIndex, 2);
        int fPtrOut = fs.typePointer(SpvStorageClassOutput, fVec4);
        int fOut = fs.globalVar(fPtrOut, SpvStorageClassOutput);
        fs.decorate(fOut, SpvDecorationLocation, 0);
        int fMain = fs.id();
        fs.entryPoint(SpvExecutionModelFragment, fMain, "main", fSubpass, fOut);
        fs.originUpperLeft(fMain);
        fs.emit(fs.code, SpvOpFunction, fVoid, fMain, 0, fFn);
        fs.emit(fs.code, SpvOpLabel, fs.id());
        int fCoordConst = fs.id();
        fs.emit(fs.code, SpvOpCompositeConstruct, fIvec2, fCoordConst, fZero, fZero);
        int fImg = fs.id();
        fs.emit(fs.code, SpvOpLoad, fSubpassType, fImg, fSubpass);
        int fSample = fs.id();
        fs.emit(fs.code, SpvOpImageRead, fVec4, fSample, fImg, fCoordConst);
        fs.emit(fs.code, SpvOpStore, fOut, fSample);
        fs.emit(fs.code, SpvOpReturn);
        fs.emit(fs.code, SpvOpFunctionEnd);

        byte[] fsBytes = fs.build();
        assertEquals(Map.of("SceneInput", 2), SpirvPipelineTransformer.inputAttachments(fsBytes));
        var program = SpirvPipelineTransformer.transform(vs.build(), fsBytes, Map.of(), List.of(), false, false);
        assertNotNull(program.pixelLocalFragment());
        var lowered = parse(program.fragment().vulkan());
        assertTrue(lowered.code.stream().anyMatch(i -> i.op() == SpvOpImageFetch));
        assertTrue(lowered.globals(SpvStorageClassInput).stream().anyMatch(id -> lowered.decoration(id, -1, SpvDecorationBuiltIn, -1) == SpvBuiltInFragCoord));

        // Standalone canvas() test with GLSL.std.450 import.
        Builder canvasFs = new Builder();
        canvasFs.capability(SPV_CAP_SHADER);
        canvasFs.extImport("GLSL.std.450");
        int cVoid = canvasFs.typeVoid();
        int cFn = canvasFs.typeFunc(cVoid);
        int cFloat = canvasFs.typeFloat(32);
        int cVec4 = canvasFs.typeVector(cFloat, 4);
        int cHalf = canvasFs.constant(cFloat, Float.floatToRawIntBits(0.5f));
        int cPtrOut = canvasFs.typePointer(SpvStorageClassOutput, cVec4);
        int cOut = canvasFs.globalVar(cPtrOut, SpvStorageClassOutput);
        canvasFs.decorate(cOut, SpvDecorationLocation, 0);
        int cMain = canvasFs.id();
        canvasFs.entryPoint(SpvExecutionModelFragment, cMain, "main", cOut);
        canvasFs.originUpperLeft(cMain);
        canvasFs.emit(canvasFs.code, SpvOpFunction, cVoid, cMain, 0, cFn);
        canvasFs.emit(canvasFs.code, SpvOpLabel, canvasFs.id());
        int cColor = canvasFs.id();
        canvasFs.emit(canvasFs.code, SpvOpCompositeConstruct, cVec4, cColor, cHalf, cHalf, cHalf, cHalf);
        canvasFs.emit(canvasFs.code, SpvOpStore, cOut, cColor);
        canvasFs.emit(canvasFs.code, SpvOpReturn);
        canvasFs.emit(canvasFs.code, SpvOpFunctionEnd);

        var canvasModule = parse(SpirvPipelineTransformer.canvas(canvasFs.build()));
        assertTrue(canvasModule.globals(SpvStorageClassOutput).stream().anyMatch(id -> canvasModule.decoration(id, -1, SpvDecorationLocation, -1) == 1 && canvasModule.name(id).equals("ReactiveMask")));
    }
}
