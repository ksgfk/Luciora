package dev.luciora.gui;

import com.mojang.serialization.Codec;
import dev.luciora.config.BackendOption;
import dev.luciora.config.LatencyOverlayMode;
import dev.luciora.config.LucioraConfig;
import dev.luciora.config.ReflexMode;
import dev.luciora.latency.LatencyController;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Objects;
import net.minecraft.ChatFormatting;
import net.minecraft.client.Minecraft;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.PreferredGraphicsApi;
import net.minecraft.client.gui.components.CycleButton;
import net.minecraft.client.gui.components.OptionsList;
import net.minecraft.client.gui.components.Tooltip;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import net.minecraft.util.Util;

import static dev.luciora.gui.LucioraTexts.PREFIX;
import static dev.luciora.gui.LucioraTexts.option;

/** Owned by one video settings list, including after a monitor change rebuilds the screen. */
public final class LucioraVideoOptions {
    // The list owns its option callbacks. A closed settings screen must remain collectible.
    private static WeakReference<LucioraVideoOptions> current = new WeakReference<>(null);

    public static boolean restartRequired(LucioraConfig config, boolean vanilla) {
        return config.isRestartRequired() || (!config.graphics().isLucioraActive() && vanilla);
    }

    public static OptionInstance<?>[] install(Minecraft minecraft, OptionsList list, LucioraConfig config, LatencyController latency, OptionInstance<?>[] vanilla) {
        var options = new LucioraVideoOptions(minecraft, list, config, latency);
        current = new WeakReference<>(options);
        return options.displayOptions(vanilla);
    }

    public static void addTelemetry(OptionsList list) {
        var options = current.get();
        if (options != null && options.list == list) options.addTelemetry();
    }

    public static void tick(OptionsList list) {
        var options = current.get();
        if (options != null && options.list == list) options.tick();
    }

    private final Minecraft minecraft;
    private final OptionsList list;
    private final LatencyController reflex;
    private final LucioraConfig config;
    private final PreferredGraphicsApi startupVanilla;
    private final GraphicsApiChoice startupChoice;
    private final OptionInstance<GraphicsApiChoice> backend;
    private final CycleButton<ReflexMode> mode;
    private State previous;

    public enum GraphicsApiChoice {
        VANILLA_DEFAULT(PreferredGraphicsApi.DEFAULT, BackendOption.VANILLA),
        VANILLA_OPENGL(PreferredGraphicsApi.OPENGL, BackendOption.VANILLA),
        VANILLA_VULKAN(PreferredGraphicsApi.VULKAN, BackendOption.VANILLA),
        LUCIORA_VULKAN(null, BackendOption.VULKAN),
        LUCIORA_D3D12(null, BackendOption.D3D12);

        private final PreferredGraphicsApi vanilla;
        private final BackendOption luciora;

        GraphicsApiChoice(PreferredGraphicsApi vanilla, BackendOption luciora) {
            this.vanilla = vanilla;
            this.luciora = luciora;
        }

        public PreferredGraphicsApi vanilla() { return vanilla; }
        public BackendOption luciora() { return luciora; }

        public Component caption() {
            return vanilla != null ? vanilla.caption() : Component.literal(luciora.label());
        }

        public static GraphicsApiChoice from(BackendOption backend, PreferredGraphicsApi vanilla) {
            Objects.requireNonNull(vanilla, "vanilla");
            return switch (Objects.requireNonNull(backend, "backend")) {
                case VULKAN -> LUCIORA_VULKAN;
                case D3D12 -> LUCIORA_D3D12;
                case VANILLA -> switch (vanilla) {
                    case DEFAULT -> VANILLA_DEFAULT;
                    case OPENGL -> VANILLA_OPENGL;
                    case VULKAN -> VANILLA_VULKAN;
                };
            };
        }
    }

    private LucioraVideoOptions(Minecraft minecraft, OptionsList list, LucioraConfig config, LatencyController latency) {
        this.minecraft = minecraft;
        this.list = list;
        this.config = config;
        this.reflex = latency;
        this.startupVanilla = minecraft.options.preferredGraphicsBackendFromStartup;
        var graphics = config.graphics();
        this.startupChoice = GraphicsApiChoice.from(graphics.active(), startupVanilla);
        var currentChoice = GraphicsApiChoice.from(graphics.selected(), minecraft.options.preferredGraphicsBackend().get());
        backend = new OptionInstance<>("options.graphicsApi", this::backendTooltip,
                (caption, value) -> value.caption(), values(GraphicsApiChoice.values()), currentChoice, this::onBackendSelected);
        if (reflex != null) {
            var modeOption = new OptionInstance<>(PREFIX + "mode", this::modeTooltip,
                    (caption, value) -> LucioraTexts.mode(value), values(ReflexMode.values()), config.reflex().mode(), saveOnChange(config.reflex()::setMode));
            list.addBig(modeOption);
            mode = cycleButton(modeOption);
        } else {
            mode = null;
        }
    }

    private OptionInstance<?>[] displayOptions(OptionInstance<?>[] vanilla) {
        // When Luciora is active, each Luciora backend owns its presentation path; otherwise keep vanilla's DXGI toggle.
        boolean hideDxgi = config.graphics().isLucioraActive();
        List<OptionInstance<?>> display = new ArrayList<>(vanilla.length);
        for (var option : vanilla) {
            if (hideDxgi && option == minecraft.options.preferDXGIPresent()) continue;
            display.add(option == minecraft.options.preferredGraphicsBackend() ? backend : option);
        }
        return display.toArray(OptionInstance<?>[]::new);
    }

    private void addTelemetry() {
        cycleButton(backend).active = !config.graphics().overridden();
        if (reflex == null) return;
        var settings = config.reflex();
        list.addHeader(option("header").withStyle(ChatFormatting.UNDERLINE, ChatFormatting.BOLD));
        var overlayOption = new OptionInstance<>(PREFIX + "overlay",
                value -> Tooltip.create(option("overlay." + value.name().toLowerCase(Locale.ROOT) + ".tooltip")),
                (caption, value) -> option("overlay." + value.name().toLowerCase(Locale.ROOT)),
                values(LatencyOverlayMode.values()), settings.overlay(), saveOnChange(settings::setOverlay));
        var flashOption = OptionInstance.createBoolean(PREFIX + "flash", value -> Tooltip.create(option("flash.tooltip")), settings.flash(), saveOnChange(settings::setFlash));
        list.addSmall(overlayOption, flashOption);
        if (Util.getPlatform() == Util.OS.WINDOWS) {
            var pcl = OptionInstance.createBoolean(PREFIX + "pcl", this::pclTooltip, settings.pcl(), saveOnChange(settings::setPcl));
            list.addBig(pcl);
        }
        tick();
    }

    private void onBackendSelected(GraphicsApiChoice value) {
        config.graphics().select(value.luciora());
        config.save();
        PreferredGraphicsApi targetVanilla = value.vanilla() != null ? value.vanilla() : startupVanilla;
        if (minecraft.options.preferredGraphicsBackend().get() != targetVanilla) {
            minecraft.options.preferredGraphicsBackend().set(targetVanilla);
            minecraft.options.save();
        }
    }

    private <T> OptionInstance.ValueUpdateListener<T> saveOnChange(OptionInstance.ValueUpdateListener<T> update) {
        return value -> {
            update.valueChanged(value);
            config.save();
        };
    }

    private static <T extends Enum<T>> OptionInstance.Enum<T> values(T[] constants) {
        List<T> values = List.of(constants);
        return new OptionInstance.Enum<>(values, Codec.stringResolver(Enum::name,
                name -> values.stream().filter(value -> value.name().equals(name)).findFirst().orElse(null)));
    }

    @SuppressWarnings("unchecked") // OptionsList erases the type of the widget created by this cycle option.
    private <T> CycleButton<T> cycleButton(OptionInstance<T> option) {
        return (CycleButton<T>) list.findOption(option);
    }

    private record State(LatencyController.Status status, int error, ReflexMode mode, boolean vsyncHint) {}

    private void tick() {
        if (reflex == null) return;
        State state = new State(reflex.status(), reflex.failureStatus(), reflex.displayedMode(), vsyncHint());
        if (state.equals(previous)) return;
        previous = state;
        // setValue updates the widget and its tooltip without changing the saved preference.
        mode.setValue(state.mode());
        mode.active = reflex.canChangeMode();
    }

    private Tooltip backendTooltip(GraphicsApiChoice value) {
        var graphics = config.graphics();
        if (graphics.overridden()) return Tooltip.create(LucioraTexts.graphics("backend.override"));
        return restartTooltip(LucioraTexts.graphics("backend.tooltip", startupChoice.caption()), value != startupChoice);
    }

    private boolean vsyncHint() {
        Options options = minecraft.options;
        return options.enableVsync().get() && options.framerateLimit().get() == Options.UNLIMITED_FRAMERATE_CUTOFF;
    }

    private Tooltip modeTooltip(ReflexMode value) {
        List<Component> lines = new ArrayList<>();
        var status = reflex.status();
        if (status == LatencyController.Status.READY) {
            lines.add(option("mode.tooltip"));
        } else {
            lines.add(option("status." + status.name().toLowerCase(Locale.ROOT), reflex.failureStatus()).withStyle(ChatFormatting.YELLOW));
        }
        if (reflex.canChangeMode()) {
            lines.add(option("mode." + value.name().toLowerCase(Locale.ROOT) + ".tooltip").withStyle(ChatFormatting.GRAY));
            if (vsyncHint()) lines.add(option("mode.vsync").withStyle(ChatFormatting.YELLOW));
        }
        return Tooltip.create(CommonComponents.joinLines(lines));
    }

    private Tooltip pclTooltip(boolean value) {
        return restartTooltip(option("pcl.tooltip"), value != config.reflex().startupPcl());
    }

    private static Tooltip restartTooltip(Component description, boolean changed) {
        if (!changed) return Tooltip.create(description);
        return Tooltip.create(CommonComponents.joinLines(Component.translatable("options.needsRestart").withStyle(ChatFormatting.RED),
                CommonComponents.EMPTY, description));
    }
}
