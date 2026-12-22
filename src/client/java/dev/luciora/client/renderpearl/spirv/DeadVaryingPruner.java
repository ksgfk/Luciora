package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationComponent;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationLocation;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeConstruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCopyObject;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpInBoundsAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpStore;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeArray;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeMatrix;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeStruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassOutput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassPrivate;

import dev.luciora.client.renderpearl.spirv.SpirvModule.Inst;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Set;

final class DeadVaryingPruner {
    static void run(SpirvModule vs, SpirvModule fs) {
        splitBlocks(vs, SpvStorageClassOutput);
        splitBlocks(fs, SpvStorageClassInput);
        Set<Long> consumed = new HashSet<>();
        for (int id : fs.globals(SpvStorageClassInput))
            slots(fs, id, consumed);
        for (int id : vs.globals(SpvStorageClassOutput)) {
            if (vs.decoration(id, -1, SpvDecorationLocation, -1) < 0)
                continue;
            Set<Long> produced = new HashSet<>();
            slots(vs, id, produced);
            if (produced.stream().noneMatch(consumed::contains))
                privatize(vs, id);
        }
    }
    private static int locations(SpirvModule m, int type) {
        var t = m.def(type);
        return switch (t.op()) {
            case SpvOpTypeArray -> Math.multiplyExact(m.def(t.get(2)).get(2), locations(m, t.get(1)));
            case SpvOpTypeMatrix -> Math.multiplyExact(t.get(2), locations(m, t.get(1)));
            case SpvOpTypeStruct -> Arrays.stream(t.a(), 1, t.a().length).map(id -> locations(m, id)).sum();
            case SpvOpTypeVector -> Math.ceilDiv(t.get(2) * Math.max(1, m.def(t.get(1)).get(1) / 32), 4);
            default -> 1;
        };
    }
    private static void slots(SpirvModule m, int id, Set<Long> occupied) {
        int location = m.decoration(id, -1, SpvDecorationLocation, -1);
        if (location >= 0)
            occupy(m, m.pointee(id), location, m.decoration(id, -1, SpvDecorationComponent, 0), occupied);
    }
    private static void occupy(SpirvModule m, int type, int location, int component, Set<Long> occupied) {
        var t = m.def(type);
        if (t.op() == SpvOpTypeMatrix || t.op() == SpvOpTypeArray) {
            int n = t.op() == SpvOpTypeMatrix ? t.get(2) : m.def(t.get(2)).get(2);
            for (int i = 0; i < n; i++)
                occupy(m, t.get(1), location + i * locations(m, t.get(1)), component, occupied);
        } else if (t.op() == SpvOpTypeStruct) {
            for (int j = 1; j < t.a().length; j++) {
                occupy(m, t.get(j), location, component, occupied);
                location += locations(m, t.get(j));
            }
        } else {
            int width = t.op() == SpvOpTypeVector ? t.get(2) * Math.max(1, m.def(t.get(1)).get(1) / 32) : Math.max(1, t.get(1) / 32);
            for (int i = 0; i < width; i++)
                occupied.add((long)location * 4 + component + i);
        }
    }
    static void privatize(SpirvModule m, int id) {
        changeStorage(m, id, SpvStorageClassPrivate);
        for (var d : m.decorations(id, -1))
            m.undecorate(id, d.get(1));
    }
    static int freeLocation(SpirvModule vs, SpirvModule fs) {
        Set<Long> used = new HashSet<>();
        for (int id : vs.globals(SpvStorageClassOutput))
            slots(vs, id, used);
        for (int id : fs.globals(SpvStorageClassInput))
            slots(fs, id, used);
        int location = 0;
        while (used.contains(4L * location) || used.contains(4L * location + 1))
            location++;
        return location;
    }
    static void changeStorage(SpirvModule m, int id, int storage) {
        m.retypeVariable(id, storage, m.pointee(id));
        var pointers = new HashSet<Integer>();
        pointers.add(id);
        for (var i : m.code)
            if ((i.op() == SpvOpAccessChain || i.op() == SpvOpInBoundsAccessChain || i.op() == SpvOpCopyObject) && pointers.contains(i.get(2))) {
                i.a()[0] = m.pointer(storage, m.def(i.get(0)).get(2));
                pointers.add(i.get(1));
            }
    }
    private static void splitBlocks(SpirvModule m, int storage) {
        for (int id : m.globals(storage)) {
            int type = m.pointee(id);
            var t = m.def(type);
            if (t.op() != SpvOpTypeStruct)
                continue;
            int[] members = new int[t.a().length - 1];
            int location = m.decoration(id, -1, SpvDecorationLocation, -1);
            for (int j = 0; j < members.length; j++) {
                int member = m.variable(storage, t.get(j + 1));
                members[j] = member;
                for (var d : m.decorations(id, -1))
                    if (d.get(1) != SpvDecorationLocation)
                        m.decorate(member, d.get(1), Arrays.copyOfRange(d.a(), 2, d.a().length));
                if (location >= 0) {
                    m.decorate(member, SpvDecorationLocation, location);
                    location += locations(m, t.get(j + 1));
                }
                for (var d : m.decorations(type, j))
                    m.decorate(member, d.get(2), Arrays.copyOfRange(d.a(), 3, d.a().length));
            }
            var used = new HashSet<Integer>();
            var body = new ArrayList<Inst>();
            var alias = new HashMap<Integer, Integer>();
            for (var inst : m.code) {
                var a = inst.a();
                switch (inst.op()) {
                    case SpvOpAccessChain, SpvOpInBoundsAccessChain -> {
                        a[2] = alias.getOrDefault(a[2], a[2]);
                        if (a[2] == id) {
                            int member = members[m.def(a[3]).get(2)];
                            used.add(member);
                            if (a.length == 4) {
                                alias.put(a[1], member);
                                m.forgetResult(a[1]);
                            } else
                                body.add(
                                    new Inst(inst.op(), SpirvModule.concat(new int[] {a[0], a[1], member}, Arrays.copyOfRange(a, 4, a.length))));
                            continue;
                        }
                    }
                    case SpvOpLoad -> {
                        a[2] = alias.getOrDefault(a[2], a[2]);
                        if (a[2] == id) {
                            int[] fields = new int[members.length];
                            for (int j = 0; j < fields.length; j++) {
                                used.add(members[j]);
                                fields[j] = m.emit(body, SpvOpLoad, t.get(j + 1), members[j]);
                            }
                            body.add(new Inst(SpvOpCompositeConstruct, SpirvModule.concat(new int[] {type, a[1]}, fields)));
                            continue;
                        }
                    }
                    case SpvOpStore -> {
                        a[0] = alias.getOrDefault(a[0], a[0]);
                        if (a[0] == id) {
                            for (int j = 0; j < members.length; j++) {
                                used.add(members[j]);
                                body.add(new Inst(SpvOpStore, members[j], m.emit(body, SpvOpCompositeExtract, t.get(j + 1), a[1], j)));
                            }
                            continue;
                        }
                    }
                    case SpvOpCopyObject -> {
                        a[2] = alias.getOrDefault(a[2], a[2]);
                        if (a[2] == id) {
                            alias.put(a[1], id);
                            m.forgetResult(a[1]);
                            continue;
                        }
                    }
                    default -> {
                    }
                }
                body.add(inst);
            }
            for (int member : members)
                if (!used.contains(member))
                    m.removeVariable(member);
            m.removeVariable(id);
            m.code.clear();
            m.code.addAll(body);
        }
    }
}
