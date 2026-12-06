package dev.luciora.bridge;

import dev.luciora.client.renderpearl.CommandTape;
import java.io.File;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.reflect.Proxy;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.concurrent.TimeUnit;
import org.slf4j.Logger;
/** Owns raw C ABI handles so assertion failures cannot unload a DLL with live runtimes. */
public final class NativeTestSupport implements AutoCloseable {
    public static List<NativeEnvironment.Backend> supportedBackends() {
        return NativePlatform.current().supportedBackends();
    }

    /** Executes a test that needs process-local Minecraft or native state. */
    static void runIsolated(Class<?> main, Path directory, String name, List<String> args, boolean selectNativeDirectory) throws Exception {
        var paths = new LinkedHashSet<String>();
        for (var loader = main.getClassLoader(); loader != null; loader = loader.getParent()) {
            if (loader instanceof URLClassLoader urls) {
                for (var url : urls.getURLs())
                    if (url.getProtocol().equals("file"))
                        paths.add(Path.of(url.toURI()).toString());
            }
        }
        paths.add(System.getProperty("java.class.path"));
        Path arguments = directory.resolve("child.args"), output = directory.resolve(name + ".log");
        Files.writeString(arguments, "-classpath\n\"" + String.join(File.pathSeparator, paths).replace('\\', '/') + "\"\n");
        var command = new ArrayList<>(List.of(Path.of(System.getProperty("java.home"), "bin", NativePlatform.current() == NativePlatform.WINDOWS_X64 ? "java.exe" : "java").toString(),
                                              "--enable-native-access=ALL-UNNAMED", "-Dluciora.rhi.validation=" + validation()));
        if (selectNativeDirectory)
            command.add("-Dluciora.native.dir=" + System.getProperty("luciora.native.dir"));
        command.add("@" + arguments);
        command.add(main.getName());
        command.addAll(args);
        var child = new ProcessBuilder(command).redirectErrorStream(true).redirectOutput(output.toFile()).start();
        try {
            if (!child.waitFor(180, TimeUnit.SECONDS))
                throw new AssertionError(name + " timed out");
            if (child.exitValue() != 0)
                throw new AssertionError(new String(Files.readAllBytes(output), StandardCharsets.UTF_8));
        } finally {
            if (child.isAlive())
                child.destroyForcibly().waitFor();
        }
    }

    static boolean validation() {
        return Boolean.getBoolean("luciora.rhi.validation");
    }

    static NativeRenderer.SubmissionMode submissionMode() {
        return NativeRenderer.SubmissionMode.fromProperty(System.getProperty("luciora.terrain.submission", "auto"));
    }

    static MemorySegment handle(NativeRenderer renderer) throws ReflectiveOperationException {
        return (MemorySegment)MethodHandles.privateLookupIn(NativeRenderer.class, MethodHandles.lookup())
            .findVarHandle(NativeRenderer.class, "handle", MemorySegment.class)
            .get(renderer);
    }

    static NativeShaderPack shaders() {
        try (var input = NativeTestSupport.class.getResourceAsStream("/" + NativeShaderPack.DEFAULT_SRP)) {
            if (input == null)
                throw new IllegalStateException("Missing test shader pack");
            return NativeShaderPack.read(input);
        } catch (IOException failure) {
            throw new UncheckedIOException(failure);
        }
    }
    static final int[] SOLID_COLOR = {64, 128, 191, 0};
    static TerrainFixture solidFrame(long sequence) {
        var frame = new TerrainFixture();
        frame.outputSequence = sequence;
        frame.fogColor = new float[] {.25f, .5f, .75f, 1};

        return frame;
    }
    static boolean blit(NativeRenderer renderer, NativeWindowSurfaceTest.Output chain) {
        long before = renderer.flush().presented();
        try (var texture = renderer.createTexture(16, 16, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var tape = new CommandTape(renderer)) {
            tape.clearColor(new CommandTape.Region(texture, 0, 0, 0, 0, 16, 16), 1, 0, 0, 1);
            tape.blitToSurface(texture, 0, chain.state());
            tape.submit();
            return renderer.flush().presented() > before;
        }
    }
    private final Arena arena = Arena.ofConfined();
    private final List<MemorySegment> runtimes = new ArrayList<>();
    private final MethodHandle create;
    private final MethodHandle query;
    private final MethodHandle initEnv;
    private final MethodHandle destroyEnv;
    private boolean ownsEnvironment;
    private final MethodHandle destroy;
    private final MethodHandle createRenderer;
    final MemorySegment envDesc;
    final MemorySegment desc;
    final MemorySegment output;
    final MemorySegment info;

    NativeTestSupport(Path gameDirectory) throws IOException {
        try {
            var payload = locate(gameDirectory);
            var symbols = SymbolLookup.libraryLookup(payload.libraryPath(), arena);
            new NativeBindings(symbols).inspect(payload.manifest());
            var linker = Linker.nativeLinker();
            initEnv = linker.downcallHandle(symbols.find("lc_init_env").orElseThrow(),
                                            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
            destroyEnv = linker.downcallHandle(symbols.find("lc_destroy_env").orElseThrow(),
                                               FunctionDescriptor.of(ValueLayout.JAVA_INT));
            query = linker.downcallHandle(symbols.find("lc_query_abi").orElseThrow(),
                                          FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
            create = linker.downcallHandle(symbols.find("lc_create_runtime").orElseThrow(),
                                           FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.ADDRESS));
            destroy = linker.downcallHandle(symbols.find("lc_destroy_runtime").orElseThrow(),
                                            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
            createRenderer = linker.downcallHandle(symbols.find("lc_create_renderer").orElseThrow(),
                                                   FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.ADDRESS));
            envDesc = arena.allocate(24, 8);
            envDesc.set(ValueLayout.JAVA_INT, 0, 24);
            envDesc.set(ValueLayout.ADDRESS, 16, arena.allocateFrom(NativePlatform.current().libraryLookupPath(payload.workerPath())));
            envDesc.set(ValueLayout.JAVA_INT, 4, supportedBackends().getFirst().nativeValue());
            envDesc.set(ValueLayout.JAVA_INT, 8, Boolean.getBoolean("luciora.rhi.validation") ? 1 : 0);
            desc = arena.allocate(32, 8);
            desc.set(ValueLayout.JAVA_INT, 0, 32);
            output = arena.allocate(ValueLayout.ADDRESS);
            info = arena.allocate(240, 4);
        } catch (IOException | RuntimeException | Error failure) {
            arena.close();
            throw failure;
        }
    }

    static NativeLibraryLocator.Payload locate(Path gameDirectory) throws IOException {
        String directory = System.getProperty("luciora.native.dir");
        if (directory == null || directory.isBlank()) {
            throw new IllegalStateException("Run the Gradle nativeTest task to prepare and select the native payload");
        }
        if (!NativeTestSupport.class.getModule().isNativeAccessEnabled()) {
            throw new IllegalStateException("The test JVM requires --enable-native-access=ALL-UNNAMED; use nativeTest");
        }
        return new NativeLibraryLocator(gameDirectory, null).locate().orElseThrow();
    }

    static Logger recordingLogger(List<String> events) {
        return (Logger)Proxy.newProxyInstance(Logger.class.getClassLoader(), new Class<?>[] {Logger.class},
                                              (proxy, method, values) -> {
                                                  if (method.getReturnType() == boolean.class)
                                                      return true;
                                                  if (method.getName().equals("getName"))
                                                      return "native-test";
                                                  if (method.getName().equals("info"))
                                                      events.add((String)values[0]);
                                                  return null;
                                              });
    }

    int query(MemorySegment info, int capacity) throws Throwable {
        return (int)query.invokeExact(info, capacity);
    }

    int createRenderer(MemorySegment runtime, MemorySegment descriptor, MemorySegment out) throws Throwable {
        return (int)createRenderer.invokeExact(runtime, descriptor, out);
    }

    int initEnv(MemorySegment descriptor) throws Throwable {
        int status = (int)initEnv.invokeExact(descriptor);
        if (status == 0)
            ownsEnvironment = true;
        return status;
    }

    int destroyEnv() throws Throwable {
        int status = (int)destroyEnv.invokeExact();
        if (status == 0)
            ownsEnvironment = false;
        return status;
    }

    int create(MemorySegment descriptor, MemorySegment out) throws Throwable {
        int status = (int)create.invokeExact(descriptor, out);
        if (status == 0 && !out.equals(MemorySegment.NULL)) {
            MemorySegment handle = out.get(ValueLayout.ADDRESS, 0);
            if (!handle.equals(MemorySegment.NULL))
                runtimes.add(handle);
        }
        return status;
    }

    void destroy(MemorySegment handle) {
        try {
            if ((int)destroy.invokeExact(handle) != 0)
                throw new IllegalStateException("Runtime destruction failed");
            runtimes.remove(handle);
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Cannot invoke lc_destroy_runtime", failure);
        }
    }

    @Override
    public void close() {
        while (!runtimes.isEmpty())
            destroy(runtimes.getLast());
        if (ownsEnvironment) {
            try {
                int status = destroyEnv();
                if (status != 0)
                    throw new IllegalStateException("lc_destroy_env failed, status=" + status);
            } catch (RuntimeException | Error failure) {
                throw failure;
            } catch (Throwable failure) {
                throw new IllegalStateException("Cannot destroy test environment", failure);
            }
        }
        arena.close();
    }
}
