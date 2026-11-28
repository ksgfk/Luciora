package dev.raynium.client.pipeline;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.blaze3d.resource.ResourceDescriptor;
import com.mojang.blaze3d.resource.ResourceHandle;
import java.util.ArrayList;
import java.util.List;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;

class WorldFrameGraphTest {
    @ParameterizedTest
    @ValueSource(booleans = {false, true})
    void onlyOptedInWorldPassesPublishVersionsInAnIsolatedRenderer(boolean isolated) {
        FrameGraphBuilder graph = isolated ? new IsolatedWorldGraph("fixture:urp") : new FrameGraphBuilder();
        var main = graph.importExternal("main", new int[1]);
        var out = graph.importExternal("readback", new int[1]);
        var order = new ArrayList<String>();
        var before = graph.addPass("unregistered before");
        var initial = before.readsAndWrites(main);
        before.disableCulling();
        before.executes(() -> { order.add("before"); initial.get()[0] = 99; });
        var world = isolated ? ((IsolatedWorldGraph)graph).addMinecraftStages(() -> graph.addPass("raynium_world")) : graph.addPass("raynium_world");
        var produced = world.readsAndWrites(initial);
        world.executes(() -> { order.add("world"); produced.get()[0] += 2; });
        var skipped = WorldPipelines.addFramePass(graph, "fixture:other", "wrong renderer");
        var late = skipped.readsAndWrites(produced);
        skipped.executes(() -> { order.add("wrong"); late.get()[0] *= 3; });
        var after = WorldPipelines.addFramePass(graph, "fixture:urp", "registered after");
        after.reads(late);
        var copied = after.readsAndWrites(out);
        var prerequisite = WorldPipelines.addFramePass(graph, "fixture:urp", "explicit dependency");
        prerequisite.executes(() -> order.add("dependency"));
        if (skipped instanceof IsolatedWorldGraph.OmittedPass omitted) omitted.orderBefore(after);
        else after.requires(skipped);
        skipped.requires(prerequisite);
        after.executes(() -> { order.add("after"); copied.get()[0] = late.get()[0]; });
        graph.execute(GraphicsResourceAllocator.UNPOOLED);
        assertEquals(isolated ? 2 : 303, copied.get()[0]);
        if (isolated) {
            assertSame(main, initial);
            assertSame(produced, late);
        }
        assertEquals(isolated ? List.of("world", "dependency", "after") : List.of("before", "world", "dependency", "wrong", "after"), order);
    }

    private static FramePass stage(WorldFrameGraph world, FrameGraphBuilder graph) {
        return world.stage("main", () -> graph.addPass("raynium_world"));
    }

    private static <T> ResourceHandle<T> main(WorldFrameGraph world, FramePass stage, ResourceHandle<T> input) {
        return world.writeMain(stage, input, () -> stage.readsAndWrites(input));
    }

    @ParameterizedTest
    @ValueSource(booleans = {false, true})
    void worldPublishesOneMainVersionAndPreservesExternalPassOrder(boolean withSky) {
        var graph = new FrameGraphBuilder();
        var world = new WorldFrameGraph(graph);
        var actual = new ArrayList<String>();
        var main = graph.importExternal("main", new int[1]);
        var sink = graph.importExternal("result", new int[1]);
        var pre = graph.addPass("pre");
        var previous = pre.readsAndWrites(main);
        pre.executes(() -> previous.get()[0] = 1);
        var clear = stage(world, graph);
        var cleared = main(world, clear, previous);
        clear.executes(world.append(clear, () -> { assertEquals(1, cleared.get()[0]); cleared.get()[0] = 2; actual.add("clear"); }));
        if (withSky) {
            var sky = stage(world, graph);
            assertSame(clear, sky);
            assertSame(cleared, main(world, sky, cleared));
            sky.executes(world.append(sky, () -> { assertEquals(2, cleared.get()[0]); cleared.get()[0] = 3; actual.add("sky"); }));
        }
        var geometry = stage(world, graph);
        assertSame(clear, geometry);
        var drawn = main(world, geometry, cleared);
        assertSame(cleared, drawn);
        geometry.executes(world.append(geometry, () -> { assertEquals(withSky ? 3 : 2, drawn.get()[0]); drawn.get()[0] = 4; actual.add("main"); }));
        var post = graph.addPass("post");
        post.reads(drawn);
        var result = post.readsAndWrites(sink);
        post.executes(() -> result.get()[0] = drawn.get()[0]);
        var orphan = graph.addPass("unused");
        orphan.reads(drawn);
        orphan.executes(() -> { throw new AssertionError("Culled consumer executed"); });
        graph.execute(GraphicsResourceAllocator.UNPOOLED, new FrameGraphBuilder.Inspector() {
            @Override public void beforeExecutePass(String name) { actual.add(name); }
        });
        assertEquals(4, result.get()[0]);
        assertEquals(withSky ? List.of("pre", "raynium_world", "clear", "sky", "main", "post")
                             : List.of("pre", "raynium_world", "clear", "main", "post"), actual);
    }

    @ParameterizedTest
    @ValueSource(booleans = {false, true})
    void preservesIntermediateVersionForAnInterleavedExternalPass(boolean writesMain) {
        var graph = new FrameGraphBuilder();
        var world = new WorldFrameGraph(graph);
        var main = graph.importExternal("main", new int[1]);
        var sink = graph.importExternal("result", new int[1]);
        var clear = stage(world, graph);
        var cleared = main(world, clear, main);
        clear.executes(world.append(clear, () -> cleared.get()[0] = 2));
        var mod = graph.addPass("mod");
        mod.reads(cleared);
        var shared = writesMain ? mod.readsAndWrites(cleared) : cleared;
        var result = mod.readsAndWrites(sink);
        mod.executes(() -> { result.get()[0] = shared.get()[0]; if (writesMain) shared.get()[0] = 3; });
        var geometry = stage(world, graph);
        var drawn = main(world, geometry, shared);
        geometry.executes(world.append(geometry, () -> drawn.get()[0] *= 10));
        graph.execute(GraphicsResourceAllocator.UNPOOLED);
        assertEquals(2, result.get()[0]);
        assertEquals(writesMain ? 30 : 20, drawn.get()[0]);
    }

    private enum Consumer { NONE, CULLED, AFTER, BEFORE_AND_AFTER }

    @ParameterizedTest
    @ValueSource(ints = {0, 1, 2, 3})
    void onlySurvivingExternalUsersAcquirePhysicalOitTargets(int optionalDepths) {
        for (var consumer : Consumer.values()) {
            var graph = new FrameGraphBuilder();
            var world = new WorldFrameGraph(graph);
            var main = graph.importExternal("main", new int[1]);
            var result = graph.importExternal("readback", new int[1]);
            int[] local = new int[7], physical = new int[7], released = new int[7];
            var targets = new ArrayList<ResourceHandle<int[]>>();
            for (int i = 0; i < 7; ++i) {
                final int id = i;
                var desc = new ResourceDescriptor<int[]>() {
                    public int[] allocate() { ++physical[id]; return new int[2]; }
                    public void prepare(int[] value) { value[0] = -1; }
                    public void free(int[] value) { ++released[id]; }
                };
                var handle = graph.createInternal("oit" + i, desc);
                world.offerLocal(handle, desc, () -> { ++local[id]; return new int[2]; });
                targets.add(handle);
            }
            var before = graph.addPass("before");
            before.disableCulling();
            if (consumer == Consumer.BEFORE_AND_AFTER) {
                var shared = before.readsAndWrites(targets.get(0));
                targets.set(0, shared);
                before.executes(() -> shared.get()[0] = 5);
            }
            var node = stage(world, graph);
            node.requires(before);
            var drawn = main(world, node, main);
            for (int i = 0; i < 7; ++i)
                if (i < 5 || (optionalDepths & 1 << (i - 5)) != 0) targets.set(i, node.readsAndWrites(targets.get(i)));
            node.executes(world.append(node, () -> {
                drawn.get()[0] = 2;
                for (int i = 0; i < targets.size(); ++i) {
                    if (i >= 5 && (optionalDepths & 1 << (i - 5)) == 0) continue;
                    var data = targets.get(i).get();
                    assertEquals(i == 0 && consumer == Consumer.BEFORE_AND_AFTER ? 5 : -1, data[0]);
                    data[1] = 3;
                }
            }));
            if (consumer != Consumer.NONE) {
                var after = graph.addPass("after");
                after.reads(drawn);
                after.reads(targets.get(0));
                if (consumer != Consumer.CULLED) {
                    var read = after.readsAndWrites(result);
                    after.executes(() -> read.get()[0] = drawn.get()[0] + targets.get(0).get()[1]);
                } else after.executes(() -> { throw new AssertionError("Culled reader executed"); });
            }
            var acquired = new ArrayList<String>();
            graph.execute(GraphicsResourceAllocator.UNPOOLED, new FrameGraphBuilder.Inspector() {
                @Override public void beforeExecutePass(String name) {
                    if (name.equals("before")) world.bindLocalAttachments();
                }
                @Override public void acquireResource(String name) { acquired.add(name); }
            });
            boolean shared = consumer == Consumer.AFTER || consumer == Consumer.BEFORE_AND_AFTER;
            assertEquals(shared ? 5 : 0, result.get()[0]);
            assertEquals(shared ? List.of("oit0") : List.of(), acquired);
            for (int i = 0; i < 7; ++i) {
                int used = i < 5 || (optionalDepths & 1 << (i - 5)) != 0 ? 1 : 0;
                assertEquals(i == 0 && shared ? 1 : 0, physical[i]);
                assertEquals(used - physical[i], local[i]);
                assertEquals(used, released[i]);
                assertThrows(NullPointerException.class, targets.get(i)::get);
            }
        }
    }
}
