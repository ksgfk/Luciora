package dev.raynium.client.pipeline;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import com.mojang.blaze3d.resource.ResourceHandle;
import com.mojang.blaze3d.resource.ResourceDescriptor;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.function.Supplier;

/** Groups consecutive Minecraft world stages on their actual frame graph. */
public final class WorldFrameGraph {
    public interface Owner {
        WorldFrameGraph raynium$worldGraph();
    }

    private final FrameGraphBuilder graph;
    private WorldViewState view;
    private final RenderPassEvent.Timeline events = new RenderPassEvent.Timeline();
    private boolean mainStage;
    private FramePass pass;
    private int passCount;
    private ResourceHandle<?> main;
    private ArrayList<Runnable> tasks;
    private final IdentityHashMap<FrameGraphBuilder.InternalVirtualResource<?>, LocalTarget<?>> candidates = new IdentityHashMap<>();

    private record LocalTarget<T>(FrameGraphBuilder.InternalVirtualResource<T> resource, Supplier<T> create) {
        void open() {
            resource.physicalResource = create.get();
            resource.descriptor.prepare(resource.physicalResource);
        }

        void close() {
            var target = resource.physicalResource;
            resource.physicalResource = null;
            if (target != null) resource.descriptor.free(target);
        }
    }

    public WorldFrameGraph(FrameGraphBuilder graph) { this.graph = graph; }
    public WorldViewState view() { return view; }
    public void setView(WorldViewState view) { this.view = view; }
    public RenderPassEvent.Timeline events() { return events; }
    public boolean finishesWorld() { return mainStage; }

    public FramePass stage(String name, Supplier<FramePass> create) {
        mainStage = name.equals("main");
        // An intervening external pass may consume the preceding stage's version.
        if (pass == null || graph.passes.size() != passCount) {
            pass = create.get();
            passCount = graph.passes.size();
            main = null;
            tasks = new ArrayList<>(3);
        }
        return pass;
    }

    public <T> ResourceHandle<T> writeMain(FramePass stage, ResourceHandle<T> input, Supplier<ResourceHandle<T>> write) {
        if (stage != pass) return write.get();
        if (main == input) return input;
        ResourceHandle<T> output = write.get();
        main = output;
        return output;
    }

    public Runnable append(FramePass stage, Runnable task) {
        if (stage != pass) return task;
        var stages = tasks;
        stages.add(task);
        return () -> stages.forEach(Runnable::run);
    }

    public <T> void offerLocal(ResourceHandle<T> handle, ResourceDescriptor<T> descriptor, Supplier<T> create) {
        if (handle instanceof FrameGraphBuilder.Handle<T> version &&
            version.holder instanceof FrameGraphBuilder.InternalVirtualResource<T> resource && resource.descriptor == descriptor)
            candidates.put(resource, new LocalTarget<>(resource, create));
    }

    /** Called after Minecraft has culled passes and assigned the first and last surviving users of each resource. */
    public void bindLocalAttachments() {
        if (candidates.isEmpty() || !(pass instanceof FrameGraphBuilder.Pass node)) return;
        var local = new ArrayList<LocalTarget<?>>();
        for (var it = node.resourcesToAcquire.iterator(); it.hasNext();) {
            var resource = it.next();
            var candidate = candidates.get(resource);
            if (candidate != null && node.resourcesToRelease.get(resource.id)) {
                it.remove();
                node.resourcesToRelease.clear(resource.id);
                local.add(candidate);
            }
        }
        if (!local.isEmpty()) {
            var render = node.task;
            node.executes(() -> {
                int opened = 0;
                try {
                    while (opened < local.size()) local.get(opened++).open();
                    render.run();
                } finally {
                    while (opened > 0) local.get(--opened).close();
                }
            });
        }
    }
}
