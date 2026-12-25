import java.io.IOException;
import java.nio.file.Path;
import java.time.Instant;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.Map;
import java.util.function.Consumer;

import jdk.jfr.consumer.RecordedEvent;
import jdk.jfr.consumer.RecordingFile;

/**
 * Stream the recording twice. Execution samples are inclusive and allocation weights are estimates.
 */
final class AuditSamples {
    private record Window(String name, Instant start, Instant end, long threadId, Totals counts) {
    }

    private static final class Totals {
        long samples;
        long compile;
        long entity;
        long allocated;
        long compileBytes;
        long entityBytes;
        final Map<String, Long> sites = new HashMap<>();
        final Map<String, Long> waitSites = new HashMap<>();

        void nativeSample(RecordedEvent event) {
            if (event.getStackTrace() == null)
                return;
            boolean wait = false;
            for (var frame : event.getStackTrace().getFrames()) {
                if (!frame.isJavaFrame())
                    continue;
                var method = frame.getMethod();
                String owner = method.getType().getName();
                if (owner.endsWith(".NativeRenderer") && method.getName().equals("waitSubmit")) {
                    wait = true;
                } else if (wait && (owner.startsWith("net.") || owner.startsWith("com.mojang."))) {
                    waitSites.merge(owner + "." + method.getName(), 1L, Long::sum);
                    return;
                }
            }
            if (wait)
                waitSites.merge("unresolved", 1L, Long::sum);
        }

        void count(RecordedEvent event, boolean allocation) {
            boolean model = false;
            boolean submit = false;
            String site = "unresolved";
            if (event.getStackTrace() != null) {
                for (var frame : event.getStackTrace().getFrames()) {
                    if (!frame.isJavaFrame())
                        continue;
                    var method = frame.getMethod();
                    String owner = method.getType().getName();
                    if (site.equals("unresolved") && (owner.startsWith("net.") || owner.startsWith("com.mojang.") || owner.startsWith("dev.luciora.")))
                        site = owner + "." + method.getName();
                    model |= owner.endsWith(".ModelPart") && method.getName().equals("compile");
                    submit |= owner.endsWith(".EntityRenderDispatcher") && method.getName().equals("submit");
                }
            }
            if (allocation) {
                long weight = event.getLong("weight");
                allocated += weight;
                sites.merge(site, weight, Long::sum);
                if (model)
                    compileBytes += weight;
                if (submit)
                    entityBytes += weight;
            } else {
                samples++;
                if (model)
                    compile++;
                if (submit)
                    entity++;
            }
        }
    }

    private static void read(Path path, Consumer<RecordedEvent> consumer) throws IOException {
        try (var stream = new RecordingFile(path)) {
            while (stream.hasMoreEvents())
                consumer.accept(stream.readEvent());
        }
    }

    public static void main(String[] args) throws IOException {
        var path = Path.of(args[0]);
        var windows = new ArrayList<Window>();
        read(path, event -> {
            if (event.getEventType().getName().equals("dev.luciora.harness.Window"))
                windows.add(new Window(event.getString("phase"), event.getStartTime(), event.getEndTime(), event.getThread().getJavaThreadId(), new Totals()));
        });
        if (windows.isEmpty())
            throw new IllegalArgumentException("Expected at least one completed benchmark interval");
        read(path, event -> {
            String type = event.getEventType().getName();
            boolean alloc = type.equals("jdk.ObjectAllocationSample");
            boolean nativeCall = type.equals("jdk.NativeMethodSample");
            if (!alloc && !nativeCall && !type.equals("jdk.ExecutionSample"))
                return;
            var thread = alloc ? event.getThread() : event.getThread("sampledThread");
            if (thread == null)
                return;
            // The initial Java thread can retain its launch name in JFR metadata after renaming.
            for (var window : windows) {
                if (thread.getJavaThreadId() == window.threadId && !event.getStartTime().isBefore(window.start) && event.getStartTime().isBefore(window.end)) {
                    if (nativeCall)
                        window.counts.nativeSample(event);
                    else
                        window.counts.count(event, alloc);
                }
            }
        });
        for (var window : windows) {
            var t = window.counts;
            System.out.printf("%s %s %s threadId=%d samples=%d compile=%d entity=%d estimatedBytes=%d compileBytes=%d entityBytes=%d%n", window.name, window.start, window.end, window.threadId, t.samples, t.compile, t.entity, t.allocated, t.compileBytes, t.entityBytes);
            t.waitSites.forEach((site, count) -> System.out.printf("  wait %s %d%n", site, count));
            t.sites.entrySet().stream().sorted(Map.Entry.comparingByValue(Comparator.reverseOrder())).limit(12).forEach(site -> System.out.printf("  %s %d%n", site.getKey(), site.getValue()));
        }
    }
}
