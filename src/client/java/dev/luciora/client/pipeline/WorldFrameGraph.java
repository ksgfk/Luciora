package dev.luciora.client.pipeline;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.RenderTargetDescriptor;
import com.mojang.blaze3d.resource.ResourceDescriptor;
import com.mojang.blaze3d.resource.ResourceHandle;
import dev.luciora.client.renderpearl.WorldFrameData;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.function.Supplier;

/** Groups consecutive Minecraft world stages on their actual frame graph. */
public final class WorldFrameGraph {
    public static final int CLEAR = WorldFrameData.CLEAR, SKY = WorldFrameData.SKY, MAIN = WorldFrameData.MAIN;
    public interface Owner {
        WorldFrameGraph luciora$worldGraph();
    }

    private final FrameGraphBuilder graph;
    private WorldViewState view;
    private boolean mainStage;
    private FramePass pass;
    private int passCount;
    private int stages;
    private int lastStage;
    private ResourceHandle<?> main;
    private ArrayList<Runnable> tasks;
    private IdentityHashMap<FrameGraphBuilder.InternalVirtualResource<?>, LocalTarget<?>> candidates;

    private record LocalTarget<T>(FrameGraphBuilder.InternalVirtualResource<T> resource, Supplier<T> create, boolean owned) {
        void open() {
            resource.physicalResource = create.get();
        }

        void close() {
            var target = resource.physicalResource;
            resource.physicalResource = null;
            if (owned && target != null)
                resource.descriptor.free(target);
        }
    }

    public WorldFrameGraph(FrameGraphBuilder graph) {
        this.graph = graph;
    }
    public WorldViewState view() {
        return view;
    }
    public void setView(WorldViewState view) {
        this.view = view;
    }
    public boolean finishesWorld() {
        return mainStage;
    }
    public int stages() {
        return stages;
    }
    public boolean isClearStage() {
        return lastStage == CLEAR;
    }

    public FramePass stage(String name, Supplier<FramePass> create) {
        mainStage = name.equals("main");
        // An intervening external pass may consume the preceding stage's version.
        if (pass == null || graph.passes.size() != passCount) {
            pass = create.get();
            passCount = graph.passes.size();
            main = null;
            tasks = new ArrayList<>(3);
            stages = 0;
        }
        lastStage = switch (name) {
            case "clear" -> CLEAR;
            case "sky" -> SKY;
            case "main" -> MAIN;
            default -> throw new IllegalArgumentException("Unknown world stage " + name);
        };
        stages |= lastStage;
        return pass;
    }

    public <T> ResourceHandle<T> writeMain(FramePass stage, ResourceHandle<T> input, Supplier<ResourceHandle<T>> write) {
        if (stage != pass)
            return write.get();
        if (main == input)
            return input;
        ResourceHandle<T> output = write.get();
        main = output;
        return output;
    }

    public Runnable append(FramePass stage, Runnable task) {
        if (stage != pass)
            return task;
        var stages = tasks;
        stages.add(task);
        return () -> stages.forEach(Runnable::run);
    }

    public void offerLayout(ResourceHandle<RenderTarget> handle, RenderTargetDescriptor descriptor, String name) {
        var color = descriptor.color() == null ? null : descriptor.color().format();
        var depth = descriptor.depth() == null ? null : descriptor.depth().format();
        offerLocal(handle, descriptor, () -> new RenderTarget(name, color, depth) {
            {
                width = descriptor.width();
                height = descriptor.height();
                if (color != null) {
                    var view = new WorldFrameData.StageView(name, color, width, height);
                    colorTexture = view;
                    colorTextureView = view;
                }
                if (depth != null) {
                    var view = new WorldFrameData.StageView(name, depth, width, height);
                    depthTexture = view;
                    depthTextureView = view;
                }
            }
        }, false);
    }

    public <T> void offerLocal(ResourceHandle<T> handle, ResourceDescriptor<T> descriptor, Supplier<T> create) {
        offerLocal(handle, descriptor, create, true);
    }

    private <T> void offerLocal(ResourceHandle<T> handle, ResourceDescriptor<T> descriptor, Supplier<T> create, boolean owned) {
        if (handle instanceof FrameGraphBuilder.Handle<T> version &&
            version.holder instanceof FrameGraphBuilder.InternalVirtualResource<T> resource && resource.descriptor == descriptor) {
            if (candidates == null)
                candidates = new IdentityHashMap<>();
            candidates.put(resource, new LocalTarget<>(resource, create, owned));
        }
    }

    /** Called after Minecraft has culled passes and assigned the first and last surviving users of each resource. */
    public void bindLocalAttachments() {
        var offered = candidates;
        candidates = null;
        if (offered == null || !(pass instanceof FrameGraphBuilder.Pass node))
            return;
        var local = new ArrayList<LocalTarget<?>>();
        for (var it = node.resourcesToAcquire.iterator(); it.hasNext();) {
            var resource = it.next();
            var candidate = offered.get(resource);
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
                    while (opened < local.size())
                        local.get(opened++).open();
                    render.run();
                } finally {
                    while (opened > 0)
                        local.get(--opened).close();
                }
            });
        }
    }
}
