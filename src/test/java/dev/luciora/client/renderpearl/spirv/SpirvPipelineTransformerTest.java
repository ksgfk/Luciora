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
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConstant;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpDecorate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpEntryPoint;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExecutionMode;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExtInst;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExtInstImport;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFMul;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFOrdGreaterThan;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFOrdLessThan;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFSub;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionCall;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionEnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageFetch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageRead;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLabel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpMemberDecorate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpMemoryModel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpName;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpReturn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSelect;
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
import java.util.HashMap;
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

    private record EvalResult(float[] color, float reactive) {}

    /**
     * Executes the wrapper entry function generated by crumblingOverlay() directly on its SPIR-V SSA IR,
     * mocking the original fragment entry point's Location 0 write with {@code srgbColor}.
     */
    private static EvalResult evaluateCrumblingWrapper(SpirvModule module, float[] srgbColor) {
        int colorVar = module.globals(SpvStorageClassOutput).stream()
            .filter(id -> module.decoration(id, -1, SpvDecorationLocation, -1) == 0)
            .findFirst()
            .orElseThrow();
        int maskVar = module.globals(SpvStorageClassOutput).stream()
            .filter(id -> module.decoration(id, -1, SpvDecorationLocation, -1) == 1)
            .findFirst()
            .orElseThrow();
        var floats = new HashMap<Integer, Float>();
        var bools = new HashMap<Integer, Boolean>();
        var vecs = new HashMap<Integer, float[]>();
        // Extract wrapper function instructions starting at entryId().
        int entryId = module.entryId();
        boolean inWrapper = false;
        boolean sawCall = false;
        float[] storedColor = null;
        Float storedMask = null;
        float[] currentColor = srgbColor.clone();
        for (var inst : module.code) {
            if (inst.op() == SpvOpFunction && inst.get(1) == entryId) {
                inWrapper = true;
                continue;
            }
            if (!inWrapper) {
                continue;
            }
            if (inst.op() == SpvOpFunctionEnd) {
                break;
            }
            switch (inst.op()) {
                case SpvOpFunctionCall -> sawCall = true;
                case SpvOpLoad -> {
                    if (inst.get(2) == colorVar) {
                        vecs.put(inst.get(1), currentColor.clone());
                    }
                }
                case SpvOpCompositeExtract -> floats.put(inst.get(1), vecs.get(inst.get(2))[inst.get(3)]);
                case SpvOpFMul -> floats.put(inst.get(1), resolveFloat(module, floats, inst.get(2)) * resolveFloat(module, floats, inst.get(3)));
                case SpvOpFSub -> floats.put(inst.get(1), resolveFloat(module, floats, inst.get(2)) - resolveFloat(module, floats, inst.get(3)));
                case SpvOpFOrdGreaterThan -> bools.put(inst.get(1), resolveFloat(module, floats, inst.get(2)) > resolveFloat(module, floats, inst.get(3)));
                case SpvOpFOrdLessThan -> bools.put(inst.get(1), resolveFloat(module, floats, inst.get(2)) < resolveFloat(module, floats, inst.get(3)));
                case SpvOpSelect -> floats.put(inst.get(1), bools.get(inst.get(2))
                    ? resolveFloat(module, floats, inst.get(3))
                    : resolveFloat(module, floats, inst.get(4)));
                case SpvOpExtInst -> {
                    int extOp = inst.get(3);
                    float a = resolveFloat(module, floats, inst.get(4));
                    float b = resolveFloat(module, floats, inst.get(5));
                    float value = switch (extOp) {
                        case 26 -> {
                            assertTrue(a > 0.0f && Float.isFinite(a), "Pow base must stay strictly positive: " + a);
                            yield (float) Math.pow(a, b);
                        }
                        case 37 -> Math.min(a, b);
                        case 43 -> {
                            float hi = resolveFloat(module, floats, inst.get(6));
                            yield Math.min(Math.max(a, b), hi);
                        }
                        default -> throw new AssertionError("Unexpected GLSL.std.450 op " + extOp);
                    };
                    floats.put(inst.get(1), value);
                }
                case SpvOpCompositeConstruct -> vecs.put(inst.get(1), new float[] {
                    resolveFloat(module, floats, inst.get(2)),
                    resolveFloat(module, floats, inst.get(3)),
                    resolveFloat(module, floats, inst.get(4)),
                    resolveFloat(module, floats, inst.get(5))
                });
                case SpvOpStore -> {
                    if (inst.get(0) == colorVar) {
                        storedColor = vecs.get(inst.get(1)).clone();
                    } else if (inst.get(0) == maskVar) {
                        storedMask = resolveFloat(module, floats, inst.get(1));
                    }
                }
                default -> {
                    // Label / Return
                }
            }
        }
        assertTrue(sawCall, "Wrapper must invoke original entry point to preserve discard/texture fetch");
        assertNotNull(storedColor);
        assertNotNull(storedMask);
        return new EvalResult(storedColor, storedMask);
    }

    private static float resolveFloat(SpirvModule module, Map<Integer, Float> values, int id) {
        Float computed = values.get(id);
        if (computed != null) {
            return computed;
        }
        var def = module.def(id);
        assertEquals(SpvOpConstant, def.op());
        return Float.intBitsToFloat(def.get(2));
    }

    @Test
    void crumblingOverlayDerivesLosslessNeutralAttenuationAndReactiveMask() {
        // Fragment module WITHOUT pre-existing GLSL.std.450 import and with conditional OpKill (discard).
        Builder fs = new Builder();
        fs.capability(SPV_CAP_SHADER);
        int fVoid = fs.typeVoid();
        int fFn = fs.typeFunc(fVoid);
        int fFloat = fs.typeFloat(32);
        int fVec4 = fs.typeVector(fFloat, 4);
        int fHalf = fs.constant(fFloat, Float.floatToRawIntBits(0.5f));
        int fPtrOut = fs.typePointer(SpvStorageClassOutput, fVec4);
        int fOut = fs.globalVar(fPtrOut, SpvStorageClassOutput);
        fs.decorate(fOut, SpvDecorationLocation, 0);
        int fMain = fs.id();
        fs.entryPoint(SpvExecutionModelFragment, fMain, "PSMain", fOut);
        fs.originUpperLeft(fMain);
        fs.emit(fs.code, SpvOpFunction, fVoid, fMain, 0, fFn);
        fs.emit(fs.code, SpvOpLabel, fs.id());
        int fColor = fs.id();
        fs.emit(fs.code, SpvOpCompositeConstruct, fVec4, fColor, fHalf, fHalf, fHalf, fHalf);
        fs.emit(fs.code, SpvOpStore, fOut, fColor);
        fs.emit(fs.code, SpvOpReturn);
        fs.emit(fs.code, SpvOpFunctionEnd);

        byte[] derivedBytes = SpirvPipelineTransformer.crumblingOverlay(fs.build());
        assertEquals("PSMain", entryName(derivedBytes));
        var derived = parse(derivedBytes);
        assertEquals(2, derived.globals(SpvStorageClassOutput).size());
        assertTrue(derived.globals(SpvStorageClassOutput).stream()
            .anyMatch(id -> derived.decoration(id, -1, SpvDecorationLocation, -1) == 1 && derived.name(id).equals("ReactiveMask")));

        // 1. Neutral grey sRGB 0.5 -> exact lossless M == 1.0, ReactiveMask == 0.25.
        var neutral = evaluateCrumblingWrapper(derived, new float[] {0.5f, 0.5f, 0.5f, 1.0f});
        assertEquals(1.0f, neutral.color()[0]);
        assertEquals(1.0f, neutral.color()[1]);
        assertEquals(1.0f, neutral.color()[2]);
        assertEquals(1.0f, neutral.color()[3]);
        assertEquals(0.25f, neutral.reactive(), 1e-6f);

        // 2. Bright bevel (> 0.5 sRGB) -> clamped to M == 1.0 (no HDR energy gain), ReactiveMask == 0.25.
        var bright = evaluateCrumblingWrapper(derived, new float[] {155f / 255f, 1.0f, 0.75f, 1.0f});
        assertEquals(1.0f, bright.color()[0]);
        assertEquals(1.0f, bright.color()[1]);
        assertEquals(1.0f, bright.color()[2]);
        assertEquals(0.25f, bright.reactive(), 1e-6f);

        // 3. Dark crack (0.25 sRGB) -> M == pow(0.5, 2.2), ReactiveMask == 1 - M.
        var dark = evaluateCrumblingWrapper(derived, new float[] {0.25f, 0.25f, 0.25f, 1.0f});
        float expectedDark = (float) Math.pow(0.5, 2.2);
        assertEquals(expectedDark, dark.color()[0], 1e-6f);
        assertEquals(expectedDark, dark.color()[1], 1e-6f);
        assertEquals(expectedDark, dark.color()[2], 1e-6f);
        assertEquals(1.0f - expectedDark, dark.reactive(), 1e-6f);

        // 4. Pitch-black crack (0.0 sRGB) and negative input -> exact M == 0.0 (no log2(0) NaN!), ReactiveMask == 1.0.
        var black = evaluateCrumblingWrapper(derived, new float[] {0.0f, -0.25f, 0.0f, 1.0f});
        assertEquals(0.0f, black.color()[0]);
        assertEquals(0.0f, black.color()[1]);
        assertEquals(0.0f, black.color()[2]);
        assertEquals(1.0f, black.reactive(), 1e-6f);

        // 5. Colored dark channel -> min(M.r, M.g, M.b) drives ReactiveMask.
        var colored = evaluateCrumblingWrapper(derived, new float[] {0.5f, 0.25f, 0.5f, 1.0f});
        assertEquals(1.0f, colored.color()[0]);
        assertEquals(expectedDark, colored.color()[1], 1e-6f);
        assertEquals(1.0f, colored.color()[2]);
        assertEquals(1.0f - expectedDark, colored.reactive(), 1e-6f);

        // 6. Verify transform() -> crumblingOverlay() chaining preserves OpKill inside the original callee.
        Builder vs2 = new Builder();
        vs2.capability(SPV_CAP_SHADER);
        int v2Void = vs2.typeVoid();
        int v2Fn = vs2.typeFunc(v2Void);
        int v2Float = vs2.typeFloat(32);
        int v2Vec4 = vs2.typeVector(v2Float, 4);
        int v2One = vs2.constant(v2Float, Float.floatToRawIntBits(1.0f));
        int v2PtrOut = vs2.typePointer(SpvStorageClassOutput, v2Vec4);
        int v2Pos = vs2.globalVar(v2PtrOut, SpvStorageClassOutput);
        vs2.decorate(v2Pos, SpvDecorationBuiltIn, SpvBuiltInPosition);
        int v2Main = vs2.id();
        vs2.entryPoint(SpvExecutionModelVertex, v2Main, "main", v2Pos);
        vs2.emit(vs2.code, SpvOpFunction, v2Void, v2Main, 0, v2Fn);
        vs2.emit(vs2.code, SpvOpLabel, vs2.id());
        int v2Val = vs2.id();
        vs2.emit(vs2.code, SpvOpCompositeConstruct, v2Vec4, v2Val, v2One, v2One, v2One, v2One);
        vs2.emit(vs2.code, SpvOpStore, v2Pos, v2Val);
        vs2.emit(vs2.code, SpvOpReturn);
        vs2.emit(vs2.code, SpvOpFunctionEnd);

        Builder fsKill = new Builder();
        fsKill.capability(SPV_CAP_SHADER);
        int kVoid = fsKill.typeVoid();
        int kFn = fsKill.typeFunc(kVoid);
        int kFloat = fsKill.typeFloat(32);
        int kVec4 = fsKill.typeVector(kFloat, 4);
        int kBool = fsKill.id();
        fsKill.emit(fsKill.types, 20, kBool); // OpTypeBool
        int kHalf = fsKill.constant(kFloat, Float.floatToRawIntBits(0.5f));
        int kCut = fsKill.constant(kFloat, Float.floatToRawIntBits(0.1f));
        int kPtrIn = fsKill.typePointer(SpvStorageClassInput, kVec4);
        int kPtrOut = fsKill.typePointer(SpvStorageClassOutput, kVec4);
        int kIn = fsKill.globalVar(kPtrIn, SpvStorageClassInput);
        int kOut = fsKill.globalVar(kPtrOut, SpvStorageClassOutput);
        fsKill.decorate(kIn, SpvDecorationLocation, 0);
        fsKill.decorate(kOut, SpvDecorationLocation, 0);
        int kMain = fsKill.id();
        fsKill.entryPoint(SpvExecutionModelFragment, kMain, "main", kIn, kOut);
        fsKill.originUpperLeft(kMain);
        fsKill.emit(fsKill.code, SpvOpFunction, kVoid, kMain, 0, kFn);
        fsKill.emit(fsKill.code, SpvOpLabel, fsKill.id());
        int kCol = fsKill.id();
        int kAlpha = fsKill.id();
        int kCmp = fsKill.id();
        int kKillLbl = fsKill.id();
        int kKeepLbl = fsKill.id();
        fsKill.emit(fsKill.code, SpvOpLoad, kVec4, kCol, kIn);
        fsKill.emit(fsKill.code, SpvOpCompositeExtract, kFloat, kAlpha, kCol, 3);
        fsKill.emit(fsKill.code, SpvOpFOrdLessThan, kBool, kCmp, kAlpha, kCut);
        fsKill.emit(fsKill.code, 247, kKeepLbl, 0); // OpSelectionMerge
        fsKill.emit(fsKill.code, 250, kCmp, kKillLbl, kKeepLbl); // OpBranchConditional
        fsKill.emit(fsKill.code, SpvOpLabel, kKillLbl);
        fsKill.emit(fsKill.code, 252); // OpKill
        fsKill.emit(fsKill.code, SpvOpLabel, kKeepLbl);
        int kHalfVec = fsKill.id();
        fsKill.emit(fsKill.code, SpvOpCompositeConstruct, kVec4, kHalfVec, kHalf, kHalf, kHalf, kHalf);
        fsKill.emit(fsKill.code, SpvOpStore, kOut, kHalfVec);
        fsKill.emit(fsKill.code, SpvOpReturn);
        fsKill.emit(fsKill.code, SpvOpFunctionEnd);

        var transformed = SpirvPipelineTransformer.transform(vs2.build(), fsKill.build(), Map.of(), List.of(), false, false);
        var chainedVk = parse(SpirvPipelineTransformer.crumblingOverlay(transformed.fragment().vulkan()));
        var chainedDx = parse(SpirvPipelineTransformer.crumblingOverlay(transformed.fragment().d3d()));
        assertTrue(chainedVk.code.stream().anyMatch(i -> i.op() == 252), "Chained Vulkan SPIR-V must preserve original OpKill");
        assertTrue(chainedDx.code.stream().anyMatch(i -> i.op() == 252), "Chained D3D12 SPIR-V must preserve original OpKill");
        var chainedNeutral = evaluateCrumblingWrapper(chainedVk, new float[] {0.5f, 0.5f, 0.5f, 1.0f});
        assertEquals(1.0f, chainedNeutral.color()[0]);
        assertEquals(0.25f, chainedNeutral.reactive(), 1e-6f);

        // 7. Rejects invalid modules (multi-output, non-float4, vertex shader).
        assertThrows(IllegalArgumentException.class, () -> SpirvPipelineTransformer.crumblingOverlay(derivedBytes));

        Builder vs = new Builder();
        vs.capability(SPV_CAP_SHADER);
        int vVoid = vs.typeVoid();
        int vFn = vs.typeFunc(vVoid);
        int vFloat = vs.typeFloat(32);
        int vVec4 = vs.typeVector(vFloat, 4);
        int vPtrOut = vs.typePointer(SpvStorageClassOutput, vVec4);
        int vOut = vs.globalVar(vPtrOut, SpvStorageClassOutput);
        vs.decorate(vOut, SpvDecorationLocation, 0);
        int vMain = vs.id();
        vs.entryPoint(SpvExecutionModelVertex, vMain, "main", vOut);
        vs.emit(vs.code, SpvOpFunction, vVoid, vMain, 0, vFn);
        vs.emit(vs.code, SpvOpLabel, vs.id());
        vs.emit(vs.code, SpvOpReturn);
        vs.emit(vs.code, SpvOpFunctionEnd);
        assertThrows(IllegalArgumentException.class, () -> SpirvPipelineTransformer.crumblingOverlay(vs.build()));
    }
}
