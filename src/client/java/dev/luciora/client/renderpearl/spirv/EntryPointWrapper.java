package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPosition;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationArrayStride;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBlock;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBuiltIn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationLocation;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationOffset;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitcast;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFNegate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionCall;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionEnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIAdd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLabel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpReturn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpStore;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeArray;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeBool;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFloat;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeInt;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeStruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVoid;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassOutput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniform;

import dev.luciora.client.renderpearl.spirv.SpirvModule.Inst;

import java.util.ArrayList;
import java.util.List;

final class EntryPointWrapper {
    final SpirvModule m;
    final List<Inst> body = new ArrayList<>();
    final int uint, sint, fp, bool;
    private final int original, wrapper, voidType;
    private int params;

    EntryPointWrapper(SpirvModule module, String entry) {
        m = module;
        uint = m.uint();
        sint = m.type(SpvOpTypeInt, 32, 1);
        fp = m.type(SpvOpTypeFloat, 32);
        bool = m.type(SpvOpTypeBool);
        original = m.entryId();
        wrapper = m.id();
        voidType = m.type(SpvOpTypeVoid);
        int signature = m.type(SpvOpTypeFunction, voidType);
        m.name(original, "luciora_gpu_user_main");
        m.name(wrapper, entry);
        m.entry(wrapper, entry);
        var function = new Inst(SpvOpFunction, voidType, wrapper, 0, signature);
        body.add(function);
        body.add(new Inst(SpvOpLabel, m.id()));
    }

    int op(int opcode, int type, int... args) {
        return m.emit(body, opcode, type, args);
    }

    int u(int value) {
        return m.u32(value);
    }

    int f(float value) {
        return m.constant(fp, Float.floatToRawIntBits(value));
    }

    int load(int variable) {
        return op(SpvOpLoad, m.pointee(variable), variable);
    }

    void store(int variable, int value) {
        body.add(new Inst(SpvOpStore, variable, value));
    }

    int uniform(String name, int set, int binding, int vectors) {
        int words = m.type(SpvOpTypeArray, m.type(SpvOpTypeVector, uint, 4), u(vectors));
        m.decorate(words, SpvDecorationArrayStride, 16);
        int block = m.type(SpvOpTypeStruct, words);
        m.name(block, name);
        m.memberName(block, 0, "raw");
        m.decorate(block, SpvDecorationBlock);
        m.memberDecorate(block, 0, SpvDecorationOffset, 0);
        int id = m.variable(SpvStorageClassUniform, block);
        m.name(id, name + "Instance");
        ResourceBindingRewriter.binding(m, id, set, binding);
        return id;
    }

    int uniformWord(int block, int i) {
        return op(SpvOpLoad, uint, op(SpvOpAccessChain, m.pointer(SpvStorageClassUniform, uint), block, u(0), u(i / 4), u(i % 4)));
    }

    int param(int i) {
        if (params == 0)
            params = uniform("LcDrawParams", 3, 1, 6);
        return uniformWord(params, i);
    }

    int input(int builtin, int type) {
        int id = m.variable(SpvStorageClassInput, type);
        m.decorate(id, SpvDecorationBuiltIn, builtin);
        return id;
    }

    static int builtin(SpirvModule m, int storage, int builtin) {
        return m.globals(storage).stream().filter(id -> m.decoration(id, -1, SpvDecorationBuiltIn, -1) == builtin).findFirst().orElse(0);
    }

    int privatizeInput(int id, int type) {
        int builtin = m.decoration(id, -1, SpvDecorationBuiltIn, -1);
        int location = m.decoration(id, -1, SpvDecorationLocation, -1);
        DeadVaryingPruner.privatize(m, id);
        int replacement = m.variable(SpvStorageClassInput, type);
        if (builtin >= 0)
            m.decorate(replacement, SpvDecorationBuiltIn, builtin);
        else
            m.decorate(replacement, SpvDecorationLocation, location);
        return replacement;
    }

    void drawBase(int id, int word) {
        if (id == 0)
            return;
        int type = m.pointee(id), hw = privatizeInput(id, type);
        store(id, op(SpvOpIAdd, type, load(hw), op(SpvOpBitcast, type, param(word))));
    }

    void call() {
        op(SpvOpFunctionCall, voidType, original);
    }

    void finish(boolean flip) {
        if (flip) {
            int position = builtin(m, SpvStorageClassOutput, SpvBuiltInPosition);
            if (position != 0) {
                int y = op(SpvOpAccessChain, m.pointer(SpvStorageClassOutput, fp), position, u(1));
                store(y, op(SpvOpFNegate, fp, op(SpvOpLoad, fp, y)));
            }
        }
        body.add(new Inst(SpvOpReturn));
        body.add(new Inst(SpvOpFunctionEnd));
        m.code.addAll(body);
    }
}
