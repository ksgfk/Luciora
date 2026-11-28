package dev.raynium.client.pipeline;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.blaze3d.resource.ResourceDescriptor;
import com.mojang.blaze3d.resource.ResourceHandle;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.function.Supplier;

/** Minecraft world graph for a renderer that exclusively requests URP drawing modes. */
public final class IsolatedWorldGraph extends FrameGraphBuilder {
    private final String renderer;
    private boolean acceptingStages;
    private final List<Dependency> dependencies = new ArrayList<>();

    public IsolatedWorldGraph(String renderer) { this.renderer = renderer; }

    @Override public FramePass addPass(String name) {
        return acceptingStages ? super.addPass(name) : new OmittedPass(this);
    }

    FramePass addForRenderer(String id, String name) {
        return renderer.equals(id) ? super.addPass(name) : new OmittedPass(this);
    }

    public <T> T addMinecraftStages(Supplier<T> create) {
        boolean previous = acceptingStages;
        acceptingStages = true;
        try { return create.get(); } finally { acceptingStages = previous; }
    }

    private record Dependency(FramePass consumer, OmittedPass predecessor) {}

    /** An excluded writer returns the incoming version and can still carry explicit ordering between retained passes. */
    public static final class OmittedPass implements FramePass {
        private final IsolatedWorldGraph graph;
        private final List<FramePass> predecessors = new ArrayList<>();
        private OmittedPass(IsolatedWorldGraph graph) { this.graph = graph; }
        @Override public <T> ResourceHandle<T> createsInternal(String name, ResourceDescriptor<T> descriptor) { return graph.createInternal(name, descriptor); }
        @Override public <T> ResourceHandle<T> readsAndWrites(ResourceHandle<T> input) { return input; }
        @Override public <T> void reads(ResourceHandle<T> input) {}
        @Override public void executes(Runnable callback) {}
        @Override public void disableCulling() {}
        @Override public void requires(FramePass pass) { predecessors.add(pass); }
        public void orderBefore(FramePass consumer) { graph.dependencies.add(new Dependency(consumer, this)); }
    }

    @Override public void execute(GraphicsResourceAllocator allocator, Inspector inspector) {
        // Explicit dependencies may be declared after the consumer has already been added to the graph.
        for (var edge : dependencies) {
            var pending = new ArrayDeque<FramePass>();
            var seen = new HashSet<FramePass>();
            pending.add(edge.predecessor);
            while (!pending.isEmpty()) {
                var pass = pending.removeFirst();
                if (!seen.add(pass)) continue;
                if (pass instanceof OmittedPass omitted) pending.addAll(omitted.predecessors);
                else edge.consumer.requires(pass);
            }
        }
        super.execute(allocator, inspector);
    }
}
