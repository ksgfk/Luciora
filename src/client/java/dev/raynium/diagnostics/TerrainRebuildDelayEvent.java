package dev.raynium.diagnostics;

import jdk.jfr.Category;
import jdk.jfr.Event;
import jdk.jfr.EventType;
import jdk.jfr.Label;
import jdk.jfr.Name;
import jdk.jfr.StackTrace;

@Name("dev.raynium.TerrainRebuildDelay")
@Label("Sampled deferred terrain section")
@Category("Raynium")
@StackTrace(false)
public final class TerrainRebuildDelayEvent extends Event {
    private static final EventType TYPE = EventType.getEventType(TerrainRebuildDelayEvent.class);
    public long section;
    public int deferredFrames;
    public boolean admitted;

    public static TerrainRebuildDelayEvent start(long section) {
        if (!TYPE.isEnabled())
            return null;
        var event = new TerrainRebuildDelayEvent();
        event.section = section;
        event.begin();
        return event;
    }
}
